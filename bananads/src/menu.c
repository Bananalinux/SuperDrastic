// menu.c: BananaDS's in-game menu: SuperDrastic's (its src/menu.c, the same pages, layout and sounds), in BananaOS's
// colours, driven by BananaDS's KMS frontend through menu.h's bmenu_host instead of DraStic's SDL calls. L3 (or F on
// its own) opens it; the game, its sound and its clock stand still while it is up.
//
// Bottom panel: six tiles (Resume, Save, Load, Quick settings, Restart game, Quit game) over a Brightness row (both
// panels' backlights, as Quick settings has it: down from the tiles, left / right or L / R to change), then a page for
// each; X (or its pill in the footer) lists the hotkeys, as the frontend reads them (bmenu_host's hotkey).
// Top panel: the game's last frame, dimmed, under a card with the game, this session's play time and the last save;
// while a save slot is picked, that slot's picture instead. D-pad and touch work; A picks, B goes back, L3 or START
// closes it.
//
// Saves and loads are BananaDS's savestates (slots 1-8), their pictures the .pic BananaDS writes beside each one. A
// load first keeps the current game in slot 9, so a wrong slot never costs progress ("Undo last load", Y on the Load
// page). A slot's picture shows both screens, top over bottom (a .pic with the top one alone: that one, one screen
// wide).
#define _GNU_SOURCE
#include <dirent.h>
#include <glob.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <ctype.h>
#include <errno.h>
#include <spawn.h>
#include <sys/wait.h>
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/stb_truetype.h"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO_WRITE
#include "third_party/stb_image.h"
#include "lang.h"
#include "menu.h"
#include "ra.h"

static bmenu_host H;
static void mlog(const char *fmt, ...) {
    char b[512]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    if (H.log) H.log(H.ctx, b);
}
static void boost(int ms) { if (H.boost) H.boost(H.ctx, ms); }

static long long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }

/* ---------- colours: ROCKNIXDS Pixel's dark theme through BananaOS's palette (BananaLinux tools/banana-palette.sh:
 * blue-greys turned warm charcoal, the blue accents banana yellow); the teal card stays, as banana-ui's ---------- */
#define C_BG      0x191820
#define C_DOT     0x25232b
#define C_PANEL   0x211f26
#define C_BORDER  0x4a443f
#define C_LIGHT   0xf1ede2
#define C_GREY    0xa39d8e
#define C_BLUE    0xf0b429      /* the selected tile's plate: banana yellow (dark text on it, C_ONSEL) */
#define C_CYAN    0xffe68a      /* the accent text: light banana */
#define C_DARK    0x17161c
#define C_ONSEL   0x17161c      /* text and icons on the yellow plate */
#define C_ONSELSUB 0x3a2e14
#define C_RED     0xa3283a
#define C_REDL    0xff8a96
#define C_REDDIM  0x6b2a33
#define C_TEAL    0x1f4645
#define C_TEALDOT 0x27524f
#define C_TEALTXT 0xa9c3c2
#define C_TEALLN  0x4c6a69
#define C_LINE    0x3a3540
#define C_PILLBG  0x2e2b33      /* a secondary pill's inside */
#define C_BODY    0xd5cfc2      /* body text in dialogs */
#define C_DIM     0x6b6559      /* an empty slot's number and date */
#define C_EMPTY0  0x1a191f      /* an empty slot's hatching */
#define C_EMPTY1  0x24222a
#define C_NOPIC   0x38333b

/* ---------- drawing: XRGB8888 canvases in ordinary memory, copied to the panel's buffer when done ---------- */
typedef struct { uint32_t *px; int w, h; float s; } canvas;   /* s: panel width / 640 (layouts are made at 640x480) */
#define S(v) ((int)lroundf((v) * c->s))

static int clip_x0 = -1, clip_x1 = -1;   /* a marquee's box (text_raw): only these columns drawn; -1: no clip */
static inline void blendpx(canvas *c, int x, int y, uint32_t rgb, float a) {
    if ((unsigned)x >= (unsigned)c->w || (unsigned)y >= (unsigned)c->h || a <= 0.0f) return;
    if (clip_x0 >= 0 && (x < clip_x0 || x >= clip_x1)) return;
    uint32_t *d = c->px + (size_t)y * c->w + x;
    if (a >= 1.0f) { *d = rgb; return; }
    uint32_t o = *d; float ia = 1.0f - a;
    uint32_t r = (uint32_t)(((rgb >> 16) & 255) * a + ((o >> 16) & 255) * ia + 0.5f);
    uint32_t g = (uint32_t)(((rgb >> 8) & 255) * a + ((o >> 8) & 255) * ia + 0.5f);
    uint32_t b = (uint32_t)((rgb & 255) * a + (o & 255) * ia + 0.5f);
    *d = r << 16 | g << 8 | b;
}
static void fill(canvas *c, int x0, int y0, int x1, int y1, uint32_t rgb, float a) {
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > c->w) x1 = c->w; if (y1 > c->h) y1 = c->h;
    for (int y = y0; y < y1; y++) {
        if (a >= 1.0f) { uint32_t *d = c->px + (size_t)y * c->w; for (int x = x0; x < x1; x++) d[x] = rgb; }
        else for (int x = x0; x < x1; x++) blendpx(c, x, y, rgb, a);
    }
}
/* the theme's dotted background: a dot every `step` px (6 at 640 wide) */
static void dots(canvas *c, int x0, int y0, int x1, int y1, uint32_t bg, uint32_t dot) {
    fill(c, x0, y0, x1, y1, bg, 1.0f);
    int step = S(6), d = S(1) < 1 ? 1 : S(1);
    for (int y = y0 + step / 2; y + d <= y1; y += step) for (int x = x0 + step / 2; x + d <= x1; x += step) fill(c, x, y, x + d, y + d, dot, 1.0f);
}
/* coverage of a rounded rectangle at a pixel centre: signed distance, antialiased over one pixel */
static float rr_cov(float px, float py, float x0, float y0, float x1, float y1, float rad) {
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, hx = (x1 - x0) * 0.5f - rad, hy = (y1 - y0) * 0.5f - rad;
    float dx = fabsf(px - cx) - hx, dy = fabsf(py - cy) - hy;
    float ox = dx > 0 ? dx : 0, oy = dy > 0 ? dy : 0;
    float dd = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(dx, dy), 0.0f) - rad;
    return fminf(fmaxf(0.5f - dd, 0.0f), 1.0f);
}
static void rrect(canvas *c, int x0, int y0, int x1, int y1, float rad, uint32_t rgb, float a) {
    int r = (int)ceilf(rad) + 1;
    for (int y = y0; y < y1; y++) {
        int edge_y = y < y0 + r || y >= y1 - r;
        if (!edge_y) { fill(c, x0, y, x1, y + 1, rgb, a); continue; }
        for (int x = x0; x < x1; x++) {
            if (x >= x0 + r && x < x1 - r) { blendpx(c, x, y, rgb, a); continue; }
            float cov = rr_cov(x + 0.5f, y + 0.5f, (float)x0, (float)y0, (float)x1, (float)y1, rad);
            if (cov > 0) blendpx(c, x, y, rgb, cov * a);
        }
    }
}
/* a filled, bordered rounded box (the theme's cards and buttons) */
static void box(canvas *c, int x0, int y0, int x1, int y1, float rad, int bw, uint32_t border, uint32_t inside) {
    rrect(c, x0, y0, x1, y1, rad, border, 1.0f);
    rrect(c, x0 + bw, y0 + bw, x1 - bw, y1 - bw, fmaxf(rad - bw, 1.0f), inside, 1.0f);
}
static void dotbox(canvas *c, int x0, int y0, int x1, int y1, float rad, int bw, uint32_t border, uint32_t bg, uint32_t dot) {
    box(c, x0, y0, x1, y1, rad, bw, border, bg);
    int step = S(6), d = S(1) < 1 ? 1 : S(1), in = bw + (int)(rad * 0.3f);
    for (int y = y0 + in + step / 2; y + d <= y1 - in; y += step)
        for (int x = x0 + in + step / 2; x + d <= x1 - in; x += step) fill(c, x, y, x + d, y + d, dot, 1.0f);
}

/* pixel art: rows of '#' scaled by an integer factor */
static void bitmap(canvas *c, const char *const *rows, int n, int x, int y, int k, uint32_t rgb) {
    for (int r = 0; r < n; r++) for (int col = 0; rows[r][col]; col++)
        if (rows[r][col] == '#') fill(c, x + col * k, y + r * k, x + (col + 1) * k, y + (r + 1) * k, rgb, 1.0f);
}
static const char *const IC_PLAY[12] = { "............", "...#........", "...##.......", "...###......", "...####.....", "...#####....",
    "...######...", "...#####....", "...####.....", "...###......", "...##.......", "...#........" };
static const char *const IC_SAVE[12] = { "##########..", "#..#####.##.", "#..#####..##", "#..#####...#", "#..........#", "#..........#",
    "#.########.#", "#.#......#.#", "#.#......#.#", "#.#......#.#", "#.########.#", "############" };
static const char *const IC_LOAD[12] = { "............", ".####.......", "#....#......", "#.....######", "#..........#", "#....##....#",
    "#....##....#", "#..######..#", "#...####...#", "#....##....#", "#..........#", "############" };
static const char *const IC_SLIDERS[12] = { "............", "..##........", "############", "..##........", "............", "........##..",
    "############", "........##..", "............", ".....##.....", "############", ".....##....." };
static const char *const IC_LIST[12] = { "............", "##.#########", "##.#########", "............", "............", "##.#########",
    "##.#########", "............", "............", "##.#########", "##.#########", "............" };
static const char *const IC_EXIT[12] = { "######......", "#....#......", "#....#...#..", "#....#...##.", "#....#######", "#....#######",
    "#....#...##.", "#....#...#..", "#....#......", "#....#......", "######......", "............" };
static const char *const IC_VOL[12] = { "............", ".....#......", "....##...#..", "...###....#.", "####.#..#..#", "#..#.#...#.#",
    "#..#.#...#.#", "####.#..#..#", "...###....#.", "....##...#..", ".....#......", "............" };
static const char *const IC_SUN[12] = { ".....##.....", ".#...##...#.", "..#......#..", "....####....", "...######...", "##.######.##",
    "##.######.##", "...######...", "....####....", "..#......#..", ".#...##...#.", ".....##....." };
static const char *const IC_MIC[12] = { "....####....", "...######...", "...######...", "...######...", "...######...", ".#.######.#.",
    ".#..####..#.", "..#......#..", "...######...", ".....##.....", ".....##.....", "...######..." };
/* the slot numbers' 5x7 face (the same shapes as ROCKNIXDS's Pixelify Sans after its issue #34 fix) */
static const char *const DIG[10][7] = {
    { ".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###." }, { "..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###." },
    { ".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####" }, { "#####", "...#.", "..#..", "...#.", "....#", "#...#", ".###." },
    { "...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#." }, { "#####", "#....", "####.", "....#", "....#", "#...#", ".###." },
    { "..##.", ".#...", "#....", "####.", "#...#", "#...#", ".###." }, { "#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..." },
    { ".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###." }, { ".###.", "#...#", "#...#", ".####", "....#", "...#.", ".##.." } };

/* ---------- text (stb_truetype) ---------- */
typedef struct { stbtt_fontinfo f; unsigned char *data; int ok; float asc; } font;   /* asc: per pixel of size */
static font F_MED, F_REG;
/* A translation's characters that Pixelify lacks (Chinese) come from Fusion Pixel 12px, a pixel font: drawn at a whole
 * multiple of its 12 px in the panel's pixels, at whole-pixel positions, so it stays sharp (lang.h) */
static font F_CJK;
/* a font file mapped, not copied: only the pages its glyphs are drawn from are read, and the kernel may drop them again
 * (the CJK font is 7 MB; a game's name needs a few kB of it) */
static int font_load(font *F, const char *const *paths, int n) {
    for (int i = 0; i < n && !F->ok; i++) {
        if (!paths[i]) continue;
        int fd = open(paths[i], O_RDONLY | O_CLOEXEC); if (fd < 0) continue;
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 0) {
            void *m = mmap(0, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
            unsigned char *d = m == MAP_FAILED ? 0 : m;
            if (d && stbtt_InitFont(&F->f, d, stbtt_GetFontOffsetForIndex(d, 0))) {
                int a, de, lg; stbtt_GetFontVMetrics(&F->f, &a, &de, &lg);
                F->data = d; F->ok = 1; F->asc = (float)a / (a - de);
                mlog("[menu] font %s\n", paths[i]);
            } else if (d) munmap(d, (size_t)st.st_size);
        }
        close(fd);
    }
    return F->ok;
}
/* the CJK pixel font, read once: up front for a translation that needs it, else the first time a character the menu
 * font lacks is drawn (a game's name in Korean, Japanese or Chinese with BananaOS in English, BananaLinux #349) */
static pthread_once_t cjk_once = PTHREAD_ONCE_INIT;
static void cjk_load(void) {
    const char *const cjk[] = { getenv("BANANADS_MENU_FONT_CJK"), "/usr/share/banana/rnds/fonts/fusion-pixel-12px-proportional-zh_hans.ttf" };
    if (!font_load(&F_CJK, cjk, 2)) mlog("[menu] no CJK font\n");
}
static int cjk_ready(void) { pthread_once(&cjk_once, cjk_load); return F_CJK.ok; }
static int utf8_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    int cp = *p++, extra = 0;
    if (cp >= 0xF0) { cp &= 7; extra = 3; } else if (cp >= 0xE0) { cp &= 15; extra = 2; } else if (cp >= 0xC0) { cp &= 31; extra = 1; }
    while (extra-- && (*p & 0xC0) == 0x80) cp = cp << 6 | (*p++ & 63);
    *s = (const char *)p;
    return cp;
}
/* the font a character is drawn from, and its scale: F's, or the pixel font's at k x 12 px for one F lacks */
static font *glyph_font(font *F, int cp, float px, float *sc) {
    if (cp >= 0x80 && !stbtt_FindGlyphIndex(&F->f, cp) && cjk_ready() && stbtt_FindGlyphIndex(&F_CJK.f, cp)) {
        int k = (int)lroundf(px / 12.0f); if (k < 1) k = 1;
        *sc = stbtt_ScaleForMappingEmToPixels(&F_CJK.f, 12.0f * k);
        return &F_CJK;
    }
    *sc = stbtt_ScaleForPixelHeight(&F->f, px);
    return F;
}
static float text_w_raw(font *F, const char *t, float px, int max_cp) {
    if (!F->ok) return 0;
    float w = 0; int prev = 0, n = 0; font *pf = 0;
    for (const char *s = t; *s && n < max_cp; n++) {
        int cp = utf8_next(&s), adv, lsb; float sc;
        font *g = glyph_font(F, cp, px, &sc);
        if (g == &F_CJK) w = ceilf(w);   /* (whole pixels) */
        stbtt_GetCodepointHMetrics(&g->f, cp, &adv, &lsb);
        if (prev && g == pf) w += stbtt_GetCodepointKernAdvance(&g->f, prev, cp) * sc;
        w += adv * sc; prev = cp; pf = g;
    }
    return w;
}
/* a label too long for its box, on the picked item (mq_pick set around the call): it scrolls instead of ending in
 * "...": 1.5 s still, 36 px/s (at 640 wide) to its end, 1.5 s still, back. The same timing as BananaOS's menu
 * (rnds::marqueeOffset). The loop redraws while one moves (mq_moving) and when its pause ends (mq_wake_at) */
static int mq_pick, text_raw_mq, mq_moving;
static long long mq_t0, mq_wake_at;
static char mq_key[200];
static long long mq_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000; }
static float mq_offset(const char *t, float overflow, float mq_scale) {
    long long now = mq_now();
    if (strncmp(mq_key, t, sizeof mq_key - 1)) { snprintf(mq_key, sizeof mq_key, "%s", t); mq_t0 = now; }
    const double pause = 1500, speed = 36.0 * mq_scale, run = overflow / speed * 1000, cycle = pause + run + pause;
    double e = fmod((double)(now - mq_t0), cycle);
    if (e < pause) { long long w = now + (long long)(pause - e); if (!mq_wake_at || w < mq_wake_at) mq_wake_at = w; return 0; }
    e -= pause;
    if (e < run) { mq_moving = 1; return (float)(e / 1000 * speed); }
    { long long w = now + (long long)(pause - (e - run)); if (!mq_wake_at || w < mq_wake_at) mq_wake_at = w; }
    return overflow;
}
/* text whose box starts at y (top), aligned left (0), centred (1) or right (2) on x; cut with "..." past maxw. As
 * given: text() and text_w() are the ones that translate */
static void text_raw(canvas *c, font *F, const char *t, float x, float y, float px, uint32_t rgb, float maxw, int align) {
    if (!F->ok || !*t) return;
    int n = 0; for (const char *s = t; *s; n++) utf8_next(&s);
    int keep = n, dots3 = 0;
    float w = text_w_raw(F, t, px, n);
    if (maxw > 0 && w > maxw && mq_pick) {   /* the picked item's label: it scrolls in its box (BananaOS's marquee) */
        float bx = align == 1 ? x - maxw / 2 : align == 2 ? x - maxw : x;
        float off = mq_offset(t, w - maxw, c->s);
        clip_x0 = (int)lroundf(bx); clip_x1 = (int)lroundf(bx + maxw);
        text_raw_mq = 1;
        int sp = mq_pick; mq_pick = 0;
        text_raw(c, F, t, bx - off, y, px, rgb, 0, 0);
        mq_pick = sp; clip_x0 = clip_x1 = -1; text_raw_mq = 0;
        return;
    }
    if (maxw > 0 && w > maxw) {
        float dw = text_w_raw(F, "...", px, 3);
        while (keep > 0 && text_w_raw(F, t, px, keep) + dw > maxw) keep--;
        dots3 = 1; w = text_w_raw(F, t, px, keep) + dw;
    }
    if (align == 1) x -= w / 2; else if (align == 2) x -= w;
    float pen = x;
    int base = (int)lroundf(y + F->asc * px);
    static unsigned char gb[256 * 256];
    int prev = 0; const char *s = t; font *pf = 0;
    for (int i = 0; i < keep + (dots3 ? 3 : 0); i++) {
        int cp = i < keep ? utf8_next(&s) : '.';
        float sc; font *g = glyph_font(F, cp, px, &sc);
        int cjk = g == &F_CJK;
        if (cjk) pen = ceilf(pen);
        if (prev && g == pf) pen += stbtt_GetCodepointKernAdvance(&g->f, prev, cp) * sc;
        int adv, lsb; stbtt_GetCodepointHMetrics(&g->f, cp, &adv, &lsb);
        int x0, y0, x1, y1; float fx = cjk ? 0 : pen - floorf(pen);
        stbtt_GetCodepointBitmapBoxSubpixel(&g->f, cp, sc, sc, fx, 0, &x0, &y0, &x1, &y1);
        int gw = x1 - x0, gh = y1 - y0;
        if (gw > 0 && gh > 0 && gw <= 256 && gh <= 256) {
            stbtt_MakeCodepointBitmapSubpixel(&g->f, gb, gw, gh, gw, sc, sc, fx, 0, cp);
            int ox = (int)floorf(pen) + x0, oy = base + y0;
            for (int yy = 0; yy < gh; yy++) for (int xx = 0; xx < gw; xx++) {
                int v = gb[yy * gw + xx];
                if (cjk) v = v >= 128 ? 255 : 0;   /* a pixel font: on or off */
                if (v) blendpx(c, ox + xx, oy + yy, rgb, v / 255.0f);
            }
        }
        pen += adv * sc; prev = cp; pf = g;
    }
}
/* the menu's own words, in the chosen language (lang.h); a game's name, an achievement's, a cheat's: text_raw */
static float text_w(font *F, const char *t, float px, int max_cp) { return text_w_raw(F, lang_tr(t), px, max_cp); }
static void text(canvas *c, font *F, const char *t, float x, float y, float px, uint32_t rgb, float maxw, int align) {
    text_raw(c, F, lang_tr(t), x, y, px, rgb, maxw, align);
}
/* split t into at most two lines that fit maxw (the second cut with "..." if needed); returns the line count. tr: t is
 * the menu's own text (translated first: whole, never in pieces). A line breaks at a space, or between two Chinese
 * characters (not before a closing mark nor after an opening one) */
static int wrap2(font *F, const char *t, float px, float maxw, char *l1, char *l2, size_t n, int tr) {
    if (tr) t = lang_tr(t);
    l1[0] = l2[0] = 0;
    if (text_w_raw(F, t, px, 1 << 20) <= maxw) { snprintf(l1, n, "%s", t); lang_keep(l1); return 1; }
    const char *best = 0; int skip = 0, prev = 0;
    for (const char *p = t; *p;) {
        const char *at = p; int cp = utf8_next(&p);
        int brk = cp == ' ' ? 1 : lang_break_between(prev, cp) ? 2 : 0;
        prev = cp;
        if (!brk) continue;
        char tmp[256]; size_t k = (size_t)(at - t); if (k >= sizeof tmp) break;
        memcpy(tmp, t, k); tmp[k] = 0;
        if (text_w_raw(F, tmp, px, 1 << 20) <= maxw) { best = at; skip = brk == 1; } else break;
    }
    if (!best) { snprintf(l1, n, "%s", t); lang_keep(l1); return 1; }
    snprintf(l1, n, "%.*s", (int)(best - t), t); snprintf(l2, n, "%s", best + skip);
    lang_keep(l1); lang_keep(l2);   /* (pieces of a line looked up already: drawn as they are) */
    return 2;
}

/* ---------- the game, its saves ---------- */
#define NSLOT 8
typedef struct { int used; time_t mt; uint16_t *pic; int pic_rows, pic_tried; } slot;   /* pic_rows: 384 both screens, 192 the top */
static slot SL[NSLOT];
static char rom[512], gbase[256], gtitle[200], ggenre[100];
static int undo_ok;                 /* the undo file holds the game from before this session's last menu load */
static long long session_t0;
static int last_slot = -1;          /* the slot this session saved to or loaded last */

static void game_info(void) {
    FILE *f;
    snprintf(rom, sizeof rom, "%s", H.rom ? H.rom : "");
    const char *fn = strrchr(rom, '/'); fn = fn ? fn + 1 : rom;
    snprintf(gbase, sizeof gbase, "%s", fn);
    char *dot = strrchr(gbase, '.'); if (dot) *dot = 0;
    /* the name ES shows: <name> of the gamelist entry whose <path> is this file */
    char gl[600]; snprintf(gl, sizeof gl, "%.*s/gamelist.xml", (int)(fn - rom > 0 ? fn - rom - 1 : 0), rom);
    if ((f = fopen(gl, "rb"))) {
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        char *x = sz > 0 && sz < (64 << 20) ? malloc((size_t)sz + 1) : 0;
        if (x && fread(x, 1, (size_t)sz, f) == (size_t)sz) {
            x[sz] = 0;
            char want[600]; snprintf(want, sizeof want, "<path>./%s</path>", fn);
            char *p = strstr(x, want);
            if (p) {
                char *end = strstr(p, "</game>"); if (end) *end = 0;
                char *a = strstr(p, "<name>"), *b = a ? strstr(a, "</name>") : 0;
                if (a && b) snprintf(gtitle, sizeof gtitle, "%.*s", (int)(b - a - 6), a + 6);
                a = strstr(p, "<genre>"); b = a ? strstr(a, "</genre>") : 0;
                if (a && b) snprintf(ggenre, sizeof ggenre, "%.*s", (int)(b - a - 7), a + 7);
            }
        }
        free(x); fclose(f);
    }
    if (!gtitle[0]) {               /* the file name without its "(USA)"-style tags */
        snprintf(gtitle, sizeof gtitle, "%s", gbase);
        char *p = strstr(gtitle, " ("); if (p && p != gtitle) *p = 0;
    }
    /* &amp; and friends, as ES writes them */
    const char *ent[][2] = { { "&amp;", "&" }, { "&apos;", "'" }, { "&quot;", "\"" }, { "&lt;", "<" }, { "&gt;", ">" } };
    for (char *t = gtitle; *t; t++) for (int k = 0; k < 5; k++) if (!strncmp(t, ent[k][0], strlen(ent[k][0]))) {
        size_t el = strlen(ent[k][0]); *t = ent[k][1][0]; memmove(t + 1, t + el, strlen(t + el) + 1);
    }
    mlog("[menu] game '%s' (%s)\n", gtitle, gbase);
}
static void slot_path(int n, char *out, size_t sz) { H.state_file(H.ctx, n + 1, out, (int)sz); }
const char *bmenu_game(void) { if (!gbase[0]) game_info(); return gtitle; }

/* a savestate's picture: BananaDS's <state>.pic beside it, both screens 256x384 XRGB8888 (top over bottom), as RGB565
 * (what draw_pic takes): *rows 384, or 192 for a picture of the top screen alone; or 0 */
static uint16_t *read_pic(const char *path, int *rows) {
    char pp[760]; snprintf(pp, sizeof pp, "%s.pic", path);
    FILE *f = fopen(pp, "rb"); if (!f) return 0;
    uint32_t *in = malloc(256 * 384 * 4); uint16_t *out = 0;
    size_t got = in ? fread(in, 4, 256 * 384, f) : 0;
    int n = got == 256 * 384 ? 384 : got >= 256 * 192 ? 192 : 0;
    if (n && (out = malloc((size_t)256 * n * 2)))
        for (int i = 0; i < 256 * n; i++) {
            uint32_t p = in[i];
            out[i] = (uint16_t)(((p >> 19) & 31) << 11 | ((p >> 10) & 63) << 5 | ((p >> 3) & 31));
        }
    *rows = n;
    free(in); fclose(f);
    return out;
}
static void scan_slots(int pics) {
    for (int n = 0; n < NSLOT; n++) {
        char p[700]; slot_path(n, p, sizeof p); struct stat st;
        int used = !stat(p, &st) && st.st_size > 0;
        if (!used || st.st_mtime != SL[n].mt) { free(SL[n].pic); SL[n].pic = 0; SL[n].pic_tried = 0; }
        SL[n].used = used; SL[n].mt = used ? st.st_mtime : 0;
        if (pics && used && !SL[n].pic_tried) { SL[n].pic_tried = 1; SL[n].pic = read_pic(p, &SL[n].pic_rows); }
    }
}
static int newest_slot(void) {
    int b = -1; for (int n = 0; n < NSLOT; n++) if (SL[n].used && (b < 0 || SL[n].mt > SL[b].mt)) b = n;
    return b;
}
static void when_text(time_t t, char *out, size_t n) {
    time_t now = time(0); struct tm a, b; localtime_r(&t, &a); localtime_r(&now, &b);
    char hm[16]; strftime(hm, sizeof hm, "%H:%M", &a);
    long days = (long)(mktime(&(struct tm){ .tm_year = b.tm_year, .tm_mon = b.tm_mon, .tm_mday = b.tm_mday, .tm_isdst = -1 }) -
                       mktime(&(struct tm){ .tm_year = a.tm_year, .tm_mon = a.tm_mon, .tm_mday = a.tm_mday, .tm_isdst = -1 })) / 86400;
    if (days == 0) snprintf(out, n, "Today %s", hm);
    else if (days == 1) snprintf(out, n, "Yesterday %s", hm);
    else { char d[16]; strftime(d, sizeof d, lang_active() ? "%m/%d" : "%b %e", &a); snprintf(out, n, "%s %s", d, hm); }   /* (no month name in another language) */
}

/* ---------- settings: volume and brightness, as BananaLinux keeps them ----------
 * The volume through BananaLinux's own script (/usr/libexec/banana/volume get|set: the card and control bananad names,
 * the RG DS Plus's amplifiers' table, the ear's curve, playback only), as the volume keys and Settings do; bananad is
 * poked to store it. Before, amixer on the named control: the Plus's "PCM" doesn't exist (its amplifiers are "Left
 * PCM"/"Right PCM", so nothing changed), and on the RG DS it set the microphone's level too and read another percent
 * than the keys'. While the menu's settings are open the level is read again twice a second, so the keys show.
 * The backlights: each panel its own (backlight1 the top, backlight0 the bottom); the row moves both by the same step,
 * shows their middle, and "<top> <bottom>" in thousandths goes to /data/banana/backlight for bananad to restore at
 * boot (before, the first backlight's raw value went there, which bananad read as thousandths). */
static const char *BLN[2] = { "backlight1", "backlight0" };   /* top, bottom */
static int bl_read(const char *path) { FILE *f = fopen(path, "r"); int v = -1; if (f) { if (fscanf(f, "%d", &v) != 1) v = -1; fclose(f); } return v; }
static int bl_pm(int i) {            /* a panel's level now, thousandths of its maximum (-1: none) */
    char p[96]; snprintf(p, sizeof p, "/sys/class/backlight/%s/max_brightness", BLN[i]); int mx = bl_read(p);
    snprintf(p, sizeof p, "/sys/class/backlight/%s/brightness", BLN[i]); int v = bl_read(p);
    return mx > 0 && v >= 0 ? v * 1000 / mx : -1;
}
static void bl_set_pm(int i, int pm) {
    char p[96]; snprintf(p, sizeof p, "/sys/class/backlight/%s/max_brightness", BLN[i]); int mx = bl_read(p);
    if (mx <= 0) return;
    int v = mx * pm / 1000; if (v < 1) v = 1;
    snprintf(p, sizeof p, "/sys/class/backlight/%s/brightness", BLN[i]);
    FILE *f = fopen(p, "w"); if (f) { fprintf(f, "%d\n", v); fclose(f); }
}
static int volume_get(void) {         /* -1: the script gave no level (the refresh then keeps what is shown) */
    FILE *p = popen("/usr/libexec/banana/volume get 2>/dev/null", "r"); if (!p) return -1;
    int v = -1; if (fscanf(p, "%d", &v) != 1) v = -1;
    pclose(p);
    return v < 0 ? -1 : v > 100 ? 100 : v;
}
static int bl_base[2] = { -1, -1 }, bl_base_avg = 80;   /* the levels when the settings opened, and their middle in % */
static int brightness_get(void) {
    int n = 0, sum = 0;
    for (int i = 0; i < 2; i++) { bl_base[i] = bl_pm(i); if (bl_base[i] > 0) { sum += bl_base[i]; n++; } }
    bl_base_avg = n ? (sum / n + 5) / 10 : 80;
    return bl_base_avg;
}
static int vol, bri, bri_changed;
static long long vol_set_at;                               /* the menu's own change: no reading back for a moment */
static pthread_mutex_t wm = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t wc = PTHREAD_COND_INITIALIZER;
static int w_vol = -1, w_bri = -1, w_read = 0;
static volatile int vol_read = -1;                         /* the level read by the worker, for the menu to show */
static void *worker(void *a) {       /* the volume script and the saved brightness: off the menu's thread */
    (void)a;
    for (;;) {
        pthread_mutex_lock(&wm);
        while (w_vol < 0 && w_bri < 0 && !w_read) pthread_cond_wait(&wc, &wm);
        int v = w_vol, b = w_bri, r = w_read; w_vol = w_bri = -1; w_read = 0;
        pthread_mutex_unlock(&wm);
        char cmd[96];
        if (v >= 0) {
            snprintf(cmd, sizeof cmd, "/usr/libexec/banana/volume set %d >/dev/null 2>&1", v); if (system(cmd)) {}
            if (system("killall -HUP bananad >/dev/null 2>&1")) {}   /* it stores the level across reboots */
        }
        if (b >= 0) {
            int t = bl_pm(0), u = bl_pm(1);
            FILE *f = fopen("/data/banana/backlight", "w"); if (f) { fprintf(f, "%d %d\n", t > 0 ? t : u, u > 0 ? u : t); fclose(f); }
        }
        if (r && v < 0) vol_read = volume_get();
    }
    return 0;
}
static void want_ex(int v, int b, int r) {
    static int started;
    pthread_mutex_lock(&wm);
    if (!started) { pthread_t t; if (!pthread_create(&t, 0, worker, 0)) { pthread_detach(t); pthread_setname_np(t, "bds-menu"); started = 1; } }
    if (v >= 0) w_vol = v; if (b >= 0) w_bri = b; if (r) w_read = 1;
    pthread_cond_signal(&wc); pthread_mutex_unlock(&wm);
}
static void want(int v, int b) { if (v >= 0) vol_set_at = now_ms(); want_ex(v, b, 0); }
static void backlight(int pct) {     /* at once, both panels moved by the row's step from where they were; saved at close */
    int d = (pct - bl_base_avg) * 10;
    for (int i = 0; i < 2; i++) {
        if (bl_base[i] <= 0) continue;
        int v = bl_base[i] + d; v = v < 50 ? 50 : v > 1000 ? 1000 : v;
        bl_set_pm(i, v);
    }
}
static long long bri_set_at;
static int bri_set(int v) {          /* 1 if it changed */
    v = v < 5 ? 5 : v > 100 ? 100 : v;
    if (v == bri) return 0;
    bri = v; backlight(bri); bri_changed = 1; bri_set_at = now_ms();
    return 1;
}
/* the brightness changed in this menu, into /data/banana/backlight ("<top> <bottom>" in thousandths, bananad's file)
 * as the menu closes, on this thread: a quit from the menu follows at once */
static void bri_save_now(void) {
    if (!bri_changed) return;
    bri_changed = 0;
    int t = bl_pm(0), u = bl_pm(1);
    if (t <= 0 && u <= 0) return;
    FILE *f = fopen("/data/banana/backlight", "w");
    if (f) { fprintf(f, "%d %d\n", t > 0 ? t : u, u > 0 ? u : t); fflush(f); fsync(fileno(f)); fclose(f); }
}

/* ---------- sounds: the theme's WAVs ---------- */
enum { SND_MOVE, SND_SELECT, SND_BACK, SND_N };
static int snd_ok[SND_N];
static void load_wav(int id, const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) return;
    uint8_t h[12]; int16_t *pcm = 0; int ch = 0, rate = 0, bits = 0; uint32_t n = 0;
    if (fread(h, 1, 12, f) == 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) {
        uint8_t ck[8];
        while (fread(ck, 1, 8, f) == 8) {
            uint32_t len = ck[4] | ck[5] << 8 | ck[6] << 16 | (uint32_t)ck[7] << 24;
            if (!memcmp(ck, "fmt ", 4)) {
                uint8_t fm[40]; size_t k = len < sizeof fm ? len : sizeof fm;
                if (fread(fm, 1, k, f) != k) break;
                if (len > k) fseek(f, (long)(len - k), SEEK_CUR);
                ch = fm[2] | fm[3] << 8; rate = fm[4] | fm[5] << 8 | fm[6] << 16 | fm[7] << 24; bits = fm[14] | fm[15] << 8;
            } else if (!memcmp(ck, "data", 4) && bits == 16 && ch > 0 && len < (8u << 20)) {
                pcm = malloc(len); if (pcm && fread(pcm, 1, len, f) == len) n = len / 2 / (uint32_t)ch;
                break;
            } else fseek(f, (long)(len + (len & 1)), SEEK_CUR);
        }
    }
    fclose(f);
    if (n && H.sound_load) { H.sound_load(H.ctx, id, pcm, (int)n, rate, ch); snd_ok[id] = 1; }
    free(pcm);
}
/* BananaOS's Settings > Menu sounds off: none here either (issue #229; read at every opening, lang.c) */
static int snd_on = 1;
static void play(int id) { if (snd_on && snd_ok[id] && H.sound_play) H.sound_play(H.ctx, id); }

/* ---------- state ---------- */
enum { SC_MAIN, SC_SAVE, SC_LOAD, SC_SET, SC_QUIT, SC_OVERWRITE, SC_BUSY, SC_MIC, SC_RESTART, SC_CHEAT, SC_QUIT_NOSAVE, SC_KEYS,
       SC_ASK, SC_ASKKEY, SC_ASKANS, SC_ASKPINS, SC_ASKPIN };   /* Ask: its start page, its keyboard, the answer, the game's
                                                                 * pinned answers, one of them */
static int enabled = -1, inited, open_, scr, sel_main, sel_slot, sel_set, dirty_top, dirty_bot;
#define MAIN_BRI 6                                /* sel_main: the main page's Brightness row, under the tiles */
static int main_col;                              /* the tiles' column the d-pad came down from (back up to it) */
static char busy_msg[96];

static uint32_t *bgtop;                         /* the game's top frame, dimmed (panel size) */
static canvas CV[2];
static int pw[2], ph[2];

/* rows of Quick settings that exist on this setup */
enum { ROW_VOL, ROW_BRI, ROW_MIC, ROW_CHEAT, ROW_OPT = 100 };   /* ROW_OPT + i: the emulator's option i (bmenu_host's opt_*) */
static int rows[8], nrows;
#define CHEAT_ROWS 7                            /* the Cheats page's rows on screen at once */
static int sel_cheat, top_cheat;
static void make_rows(void) {
    nrows = 0; rows[nrows++] = ROW_VOL; rows[nrows++] = ROW_BRI; rows[nrows++] = ROW_MIC;
    if (H.cheat_count) rows[nrows++] = ROW_CHEAT;
    int n = H.opt_count ? H.opt_count(H.ctx) : 0;
    for (int i = 0; i < n && nrows < 8; i++) rows[nrows++] = ROW_OPT + i;
}

static int fonts_ready(void) {   /* the menu's and the pop-ups' fonts, loaded once */
    const char *const med[] = { getenv("BANANADS_MENU_FONT"), "/usr/share/banana/rnds/fonts/PixelifySans-Medium.ttf",
        "/storage/.config/emulationstation/themes/rocknixds-pixel-dark/rnds/fonts/PixelifySans-Medium.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf" };
    const char *const reg[] = { "/usr/share/banana/rnds/fonts/PixelifySans-Regular.ttf", getenv("BANANADS_MENU_FONT"),
        "/storage/.config/emulationstation/themes/rocknixds-pixel-dark/rnds/fonts/PixelifySans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf" };
    static int lang_done;
    if (!lang_done) {   /* the language (BananaLinux's settings.conf), and the pixel font for its characters */
        lang_done = 1;
        if (lang_init("bananads")) {
            cjk_ready();
            mlog("[menu] language %s, translated by %s\n", lang_name(), lang_by());
        }
    }
    return font_load(&F_MED, med, 5) && font_load(&F_REG, reg, 5);
}
static int setup(void) {
    if (inited) return inited > 0;
    inited = -1;
    for (int i = 0; i < 2; i++) {
        uint32_t *px; int pitch;
        if (H.canvas(H.ctx, i, &px, &pitch, &pw[i], &ph[i]) < 0) { mlog("[menu] no panel buffers\n"); return 0; }
        CV[i].w = pw[i]; CV[i].h = ph[i]; CV[i].s = pw[i] / 640.0f;
        if (!(CV[i].px = malloc((size_t)pw[i] * ph[i] * 4))) return 0;
    }
    if (!(bgtop = malloc((size_t)pw[0] * ph[0] * 4))) return 0;
    if (!fonts_ready()) { mlog("[menu] no font\n"); return 0; }
    const char *snd[SND_N] = { "scroll.wav", "select.wav", "back.wav" };
    for (int k = 0; k < SND_N; k++) {
        char p[300]; const char *dir = getenv("BANANADS_MENU_SOUNDS");   /* (another folder: tests) */
        p[0] = 0; if (dir && *dir) snprintf(p, sizeof p, "%s/%s", dir, snd[k]);
        if (!p[0] || access(p, R_OK)) snprintf(p, sizeof p, "/usr/share/banana/rnds/sounds/%s", snd[k]);
        if (access(p, R_OK)) snprintf(p, sizeof p, "/storage/.config/emulationstation/themes/rocknixds-pixel-dark/rnds/sounds/%s", snd[k]);
        load_wav(k, p);
    }
    inited = 1;
    return 1;
}

/* ---------- top panel ---------- */
static void grab_background(void) {
    canvas *c = &CV[0];
    if (H.grab_top(H.ctx, bgtop, pw[0] * 4, pw[0], ph[0])) {
        for (size_t i = 0, n = (size_t)pw[0] * ph[0]; i < n; i++) {   /* the game, at a third of its brightness */
            uint32_t p = bgtop[i];
            bgtop[i] = ((p >> 16 & 255) * 85 / 256) << 16 | ((p >> 8 & 255) * 85 / 256) << 8 | (p & 255) * 85 / 256;
        }
    } else {
        canvas t = { bgtop, pw[0], ph[0], c->s }; dots(&t, 0, 0, pw[0], ph[0], C_BG, C_DOT);
    }
}
static void status_bar(canvas *c) {
    int chg = 0, pct = H.battery ? H.battery(H.ctx, &chg) : -1;
    float x = S(22);
    if (pct >= 0) {
        char b[16]; snprintf(b, sizeof b, "%d%%", pct);
        text_raw(c, &F_MED, b, x, S(12), S(18), C_LIGHT, 0, 0);
        x += text_w(&F_MED, b, S(18), 99) + S(10);
        int bx = (int)x, by = S(15), bw = S(26), bh = S(14);           /* the battery, outlined, filled to its level */
        fill(c, bx, by, bx + bw, by + bh, pct <= 15 && !chg ? C_REDL : C_LIGHT, 1.0f);
        fill(c, bx + S(2), by + S(2), bx + bw - S(2), by + bh - S(2), C_DARK, 1.0f);
        fill(c, bx + bw, by + S(4), bx + bw + S(3), by + bh - S(4), C_LIGHT, 1.0f);
        int lv = (bw - S(6)) * (pct > 100 ? 100 : pct) / 100;
        fill(c, bx + S(3), by + S(3), bx + S(3) + lv, by + bh - S(3), chg ? C_BLUE : pct <= 15 ? C_REDL : C_LIGHT, 1.0f);
        if (chg) {      /* on the charger: the level in banana yellow and banana-ui's bolt over it (RndsUI.cpp's BOLT), light
                         * with a dark edge left and right so it reads over the level and over the empty part alike (#35) */
            static const int BOLT[8][2] = { { 4, 2 }, { 3, 2 }, { 2, 2 }, { 1, 5 }, { 3, 2 }, { 2, 2 }, { 1, 2 }, { 0, 2 } };   /* x, length per row */
            for (int r = 0; r < 8; r++) {
                int y0 = by + S(3 + r), y1 = by + S(4 + r), x0 = bx + S(8 + BOLT[r][0]);
                fill(c, x0 - S(1), y0, x0 + S(BOLT[r][1] + 1), y1, C_DARK, 1.0f);
                fill(c, x0, y0, x0 + S(BOLT[r][1]), y1, C_LIGHT, 1.0f);
            }
        }
    }
    char tm[32]; time_t t = time(0); struct tm lt; localtime_r(&t, &lt); strftime(tm, sizeof tm, "%m/%d %H:%M", &lt);
    text_raw(c, &F_MED, tm, c->w - S(22), S(12), S(18), C_LIGHT, 0, 2);
}
/* an RGB565 256x192 picture into a rectangle (nearest) */
static void draw_pic(canvas *c, const uint16_t *pic, int rows, int x0, int y0, int w, int h) {
    for (int y = 0; y < h; y++) {
        if (y0 + y < 0 || y0 + y >= c->h) continue;
        const uint16_t *row = pic + (size_t)(y * rows / h) * 256; uint32_t *d = c->px + (size_t)(y0 + y) * c->w;
        for (int x = 0; x < w; x++) {
            if (x0 + x < 0 || x0 + x >= c->w) continue;
            uint16_t p = row[x * 256 / w];
            uint32_t r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
            d[x0 + x] = (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
        }
    }
}
static void hatch(canvas *c, int x0, int y0, int x1, int y1, uint32_t a, uint32_t b) {   /* an empty slot */
    int k = S(6) > 1 ? S(6) : 2;
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) blendpx(c, x, y, ((x + y) / k) & 1 ? a : b, 1.0f);
}
/* RetroAchievements (ra.c): the progress and the latest unlocks with their badges; without a game that has
 * achievements the card is laid out without them */
#define NREC 3
static ra_recent_t REC[NREC]; static int nrec, ra_has; static unsigned ra_un, ra_tot;
static uint8_t *rec_img[NREC]; static int rec_w[NREC], rec_h[NREC];
static void load_recent(void) {
    for (int i = 0; i < NREC; i++) { if (rec_img[i]) stbi_image_free(rec_img[i]); rec_img[i] = 0; }
    ra_has = ra_progress(&ra_un, &ra_tot) && ra_tot;
    nrec = ra_has ? ra_recent(REC, NREC) : 0;
    for (int i = 0; i < nrec; i++) { int ch; rec_img[i] = stbi_load(REC[i].badge, &rec_w[i], &rec_h[i], &ch, 4); }
}
/* an RGBA image (straight alpha) scaled bilinearly into a size x size square with rounded corners */
static void draw_img(canvas *c, const uint8_t *img, int iw, int ih, int x0, int y0, int size, float rad) {
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            float cov = rr_cov(x + 0.5f, y + 0.5f, 0, 0, (float)size, (float)size, rad);
            if (cov <= 0) continue;
            float sx = (x + 0.5f) * iw / size - 0.5f, sy = (y + 0.5f) * ih / size - 0.5f;
            int ix = (int)floorf(sx), iy = (int)floorf(sy); float fx = sx - ix, fy = sy - iy;
            float acc[4] = { 0, 0, 0, 0 };
            for (int k = 0; k < 4; k++) {
                int xx = ix + (k & 1), yy = iy + (k >> 1);
                if (xx < 0) xx = 0; if (yy < 0) yy = 0; if (xx >= iw) xx = iw - 1; if (yy >= ih) yy = ih - 1;
                float w = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                const uint8_t *p = img + (yy * iw + xx) * 4; float a = p[3] / 255.0f;
                acc[0] += p[0] * a * w; acc[1] += p[1] * a * w; acc[2] += p[2] * a * w; acc[3] += a * w;
            }
            if (acc[3] <= 0) continue;
            uint32_t rgb = (uint32_t)(acc[0] / acc[3]) << 16 | (uint32_t)(acc[1] / acc[3]) << 8 | (uint32_t)(acc[2] / acc[3]);
            blendpx(c, x0 + x, y0 + y, rgb, acc[3] * cov);
        }
}
static void fmt_dur(long long ms, char *o, size_t n) {
    long m = (long)(ms / 60000);
    snprintf(o, n, "%ldh %02ldm", m / 60, m % 60);
}
static void draw_top(void) {
    canvas *c = &CV[0];
    memcpy(c->px, bgtop, (size_t)pw[0] * ph[0] * 4);
    status_bar(c);
    int x0 = S(24), y0 = S(48), x1 = c->w - S(24), y1 = c->h - S(22);
    dotbox(c, x0, y0, x1, y1, S(16), S(3) < 2 ? 2 : S(3), C_LIGHT, C_TEAL, C_TEALDOT);
    int L = S(52);
    if (scr == SC_SAVE || scr == SC_LOAD || (scr == SC_OVERWRITE)) {
        /* the slot's two screens, top over bottom, on the left; its number, date and what A does beside them */
        slot *s = &SL[sel_slot];
        int ph_ = S(348), pw_ = ph_ * 2 / 3, px = x0 + S(30), py = (y0 + y1 - ph_) / 2;
        box(c, px - S(3), py - S(3), px + pw_ + S(3), py + ph_ + S(3), S(6), S(3), C_LIGHT, C_DARK);
        if (s->used && s->pic && s->pic_rows == 384) draw_pic(c, s->pic, 384, px, py, pw_, ph_);
        else if (s->used && s->pic) {               /* a picture of the top screen alone: that one, the bottom left blank */
            draw_pic(c, s->pic, 192, px, py, pw_, ph_ / 2);
            fill(c, px, py + ph_ / 2, px + pw_, py + ph_, C_PANEL, 1.0f);
        } else if (s->used) {
            fill(c, px, py, px + pw_, py + ph_, C_PANEL, 1.0f);
            char l1[200], l2[200]; int n = wrap2(&F_REG, "No picture in this save", S(18), pw_ - S(20), l1, l2, sizeof l1, 1);
            text(c, &F_REG, l1, px + pw_ / 2.0f, py + ph_ / 2 - S(n > 1 ? 22 : 10), S(18), C_GREY, 0, 1);
            if (n > 1) text(c, &F_REG, l2, px + pw_ / 2.0f, py + ph_ / 2 + S(2), S(18), C_GREY, 0, 1);
        } else { hatch(c, px, py, px + pw_, py + ph_, C_EMPTY0, C_EMPTY1); text(c, &F_MED, "Empty slot", px + pw_ / 2.0f, py + ph_ / 2 - S(12), S(22), C_GREY, pw_ - S(12), 1); }
        int ix = px + pw_ + S(30), iw = x1 - S(28) - ix, iy = py + S(6);
        char t[48]; snprintf(t, sizeof t, "Slot %d", sel_slot + 1);
        text(c, &F_MED, t, ix, iy, S(28), C_LIGHT, iw, 0); iy += S(40);
        if (s->used) { char w[48]; when_text(s->mt, w, sizeof w); text(c, &F_REG, w, ix, iy, S(18), C_TEALTXT, iw, 0); iy += S(30); }
        fill(c, ix, iy, x1 - S(28), iy + S(2), C_TEALLN, 1.0f); iy += S(16);
        const char *hint = scr == SC_LOAD ? (s->used ? "A: load this save. You can undo it after." : "Nothing saved here yet")
                                          : (s->used ? "A: save here (replaces this save)" : "A: save here");
        char l1[200], l2[200]; int n = wrap2(&F_REG, hint, S(17), iw, l1, l2, sizeof l1, 1);
        text(c, &F_REG, l1, ix, iy, S(17), C_TEALTXT, iw, 0);
        if (n > 1) text(c, &F_REG, l2, ix, iy + S(24), S(17), C_TEALTXT, iw, 0);
    } else {
        /* PAUSED pill, the game, its genre */
        int cw = x1 - L - S(28);
        const char *paused = lang_active() ? "Paused" : "PAUSED";   /* (the translator's line is "Paused") */
        float pwid = text_w(&F_MED, paused, S(14), 99) + S(18);
        rrect(c, L, S(68), L + (int)pwid, S(68) + S(24), S(4), C_LIGHT, 1.0f);
        text(c, &F_MED, paused, L + S(9), S(71), S(14), C_DARK, 0, 0);
        int y = ra_has ? S(102) : S(126);           /* without achievements the rest sits lower, centred */
        char l1[200], l2[200]; int n = wrap2(&F_MED, gtitle, S(28), cw, l1, l2, sizeof l1, 0);
        text(c, &F_MED, l1, L, y, S(28), C_LIGHT, cw, 0); y += S(34);
        if (n > 1) { text(c, &F_MED, l2, L, y, S(28), C_LIGHT, cw, 0); y += S(34); }
        if (ggenre[0]) { text_raw(c, &F_REG, ggenre, L, y, S(16), C_TEALTXT, cw, 0); y += S(26); }
        y += S(6);
        fill(c, L, y, x1 - S(28), y + S(2), C_TEALLN, 1.0f);
        y += S(14);
        /* this session, the last save */
        char v[48];
        fmt_dur(now_ms() - session_t0, v, sizeof v);
        text_raw(c, &F_MED, v, L, y, S(22), C_LIGHT, 0, 0);
        text(c, &F_REG, "THIS SESSION", L, y + S(28), S(13), C_TEALTXT, 0, 0);
        int nb = newest_slot(), cx = L + S(200);
        if (nb >= 0) {
            snprintf(v, sizeof v, "Slot %d", nb + 1); text(c, &F_MED, v, cx, y, S(22), C_LIGHT, 0, 0);
            char w[48]; when_text(SL[nb].mt, w, sizeof w);
            char lab[80]; snprintf(lab, sizeof lab, "LAST SAVE  %s", w);
            text(c, &F_REG, lab, cx, y + S(28), S(13), C_TEALTXT, x1 - cx - S(28), 0);
        } else {
            text(c, &F_MED, "None yet", cx, y, S(22), C_LIGHT, 0, 0);
            text(c, &F_REG, "LAST SAVE", cx, y + S(28), S(13), C_TEALTXT, 0, 0);
        }
        y += S(56);
        /* without achievements: BananaDS's buttons, so they are found */
        if (!ra_has) {
            fill(c, L, y, x1 - S(28), y + S(2), C_TEALLN, 1.0f);
            y += S(16);
            text(c, &F_MED, "BUTTONS", L, y, S(14), C_TEALTXT, 0, 0);
            y += S(28);
            static const char *const keys[][2] = { { "F / L3", "this menu" }, { "F + R", "save to slot 1" },
                                                   { "F + L", "load slot 1" }, { "F + START", "save your spot and quit" } };
            for (int i = 0; i < 4 && y + S(24) <= y1 - S(12); i++, y += S(30)) {
                float kw = text_w(&F_MED, keys[i][0], S(15), 99) + S(14);
                rrect(c, L, y - S(3), L + (int)kw, y + S(21), S(4), C_LIGHT, 1.0f);
                text(c, &F_MED, keys[i][0], L + S(7), y, S(15), C_DARK, 0, 0);
                text(c, &F_REG, keys[i][1], L + S(132), y + S(1), S(16), C_LIGHT, cw - S(132), 0);
            }
        }
        /* RetroAchievements: progress, then the latest unlocks with their badges */
        if (ra_has) {
            text(c, &F_MED, "LATEST ACHIEVEMENTS", L, y, S(14), C_TEALTXT, 0, 0);
            snprintf(v, sizeof v, "%u / %u", ra_un, ra_tot);
            text_raw(c, &F_MED, v, x1 - S(28), y, S(14), C_TEALTXT, 0, 2);
            int bx0 = L, bx1 = x1 - S(28), bb = y + S(22);
            fill(c, bx0, bb, bx1, bb + S(10), C_LIGHT, 1.0f);
            fill(c, bx0 + S(2), bb + S(2), bx1 - S(2), bb + S(8), C_DARK, 1.0f);
            int fw = (int)((long long)(bx1 - bx0 - S(4)) * ra_un / ra_tot);
            if (ra_un && fw < S(2)) fw = S(2);
            fill(c, bx0 + S(2), bb + S(2), bx0 + S(2) + fw, bb + S(8), 0x4fb3b0, 1.0f);
            y = bb + S(20);
            int rh = S(52), bs = S(42);
            if (!nrec) text(c, &F_REG, "None unlocked yet. Good luck!", L, y + S(8), S(16), C_TEALTXT, cw, 0);
            for (int i = 0; i < nrec && y + rh <= y1 - S(10); i++, y += rh) {
                ra_recent_t *r = &REC[i];
                box(c, L, y, L + bs, y + bs, S(6), S(2) < 1 ? 1 : S(2), C_LIGHT, C_DARK);
                if (rec_img[i]) draw_img(c, rec_img[i], rec_w[i], rec_h[i], L + S(2), y + S(2), bs - 2 * S(2), S(4));
                int tx = L + bs + S(14), tw = x1 - S(28) - tx;
                char w[48]; when_text((time_t)r->when, w, sizeof w);
                float ww = text_w(&F_REG, w, S(13), 99);
                text_raw(c, &F_MED, r->title, tx, y + S(2), S(17), C_LIGHT, tw - ww - S(12), 0);
                text(c, &F_REG, w, x1 - S(28), y + S(5), S(13), C_TEALTXT, 0, 2);
                text_raw(c, &F_REG, r->desc, tx, y + S(24), S(14), C_TEALTXT, tw, 0);
            }
        }
    }
}

/* ---------- bottom panel ---------- */
typedef struct { int x0, y0, x1, y1; } rect;
static rect R_TILE[6], R_SLOT[NSLOT], R_ROW[8], R_BAR[8], R_FOOT_L, R_FOOT_R, R_HEAD_B, R_DLG_B, R_DLG_A, R_DLG_X, R_UNDO, R_MBRI, R_MBRI_BAR, R_KEYS,
    R_ASKP, R_PX, R_PY, R_ANS;   /* Ask: the main page's pill; an Ask page's X and Y pills, its answer's text */
static int in_rect(rect r, int x, int y) { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; }

static void keycap(canvas *c, int x, int y, int sz, const char *k) {   /* the theme's light square with a button letter */
    rrect(c, x, y, x + sz, y + sz, S(5), C_LIGHT, 1.0f);
    text_raw(c, &F_MED, k, x + sz / 2.0f, y + (sz - sz * 0.62f) / 2 - S(1), sz * 0.62f, C_DARK, 0, 1);
}
/* a footer/dialog pill: [key] label; returns its rect */
static rect pill(canvas *c, int x, int y, int right, const char *k, const char *label, uint32_t border, uint32_t txt, uint32_t bg) {
    int h = S(40), ks = S(24), pad = S(10);
    float lw = text_w(&F_MED, label, S(18), 99);
    int w = pad + ks + S(10) + (int)lw + pad + S(4);
    if (right) x -= w;
    box(c, x, y, x + w, y + h, S(10), S(3) < 2 ? 2 : S(3), border, bg);
    keycap(c, x + pad, y + (h - ks) / 2, ks, k);
    text(c, &F_MED, label, x + pad + ks + S(10), y + (h - S(18)) / 2.0f - S(1), S(18), txt, 0, 0);
    return (rect){ x, y, x + w, y + h };
}
static const char *const IC_RESTART[12] = { "............", "....####.#..", "...#....##..", "..#....###..", ".#..........", ".#..........",
    ".#..........", ".#........#.", "..#......#..", "...#....#...", "....####....", "............" };
static const char *tile_label[6] = { "Resume", "Save", "Load", "Quick settings", "Restart game", "Quit game" };
static const char *const *tile_icon[6] = { IC_PLAY, IC_SAVE, IC_LOAD, IC_SLIDERS, IC_RESTART, IC_EXIT };

/* the Hotkeys page's rows, from the frontend when it opens */
#define NKEYS 12
static struct { const char *keys, *what; } KEYS[NKEYS];
static int nkeys;
static void make_keys(void) {
    nkeys = 0;
    if (H.hotkey) while (nkeys < NKEYS && H.hotkey(H.ctx, nkeys, &KEYS[nkeys].keys, &KEYS[nkeys].what)) nkeys++;
}

static void draw_header(canvas *c, const char *h, const char *sub, int sub_page) {
    int x = S(20);
    if (sub_page) { keycap(c, x, S(16), S(26), "B"); R_HEAD_B = (rect){ x - S(6), S(8), x + S(34), S(50) }; x += S(38); }
    else R_HEAD_B = (rect){ 0, 0, 0, 0 };
    text(c, &F_MED, h, x, S(16), S(22), C_LIGHT, 0, 0);
    float hw = text_w(&F_MED, h, S(22), 99), sw = sub && *sub ? text_w(&F_REG, sub, S(16), 99) : 0;
    if (sw > S(300)) sw = S(300);
    int lx0 = x + (int)hw + S(14), lx1 = c->w - S(20) - (sw > 0 ? (int)sw + S(14) : 0);
    if (lx1 > lx0) fill(c, lx0, S(27), lx1, S(30), C_LINE, 1.0f);
    if (sub && *sub) { mq_pick = 1; text(c, &F_REG, sub, c->w - S(20), S(19), S(16), C_GREY, S(300), 2); mq_pick = 0; }
}
static void bar(canvas *c, int x, int y, int v, int sel) {      /* 10 segments, the theme's progress look */
    for (int k = 0; k < 10; k++) fill(c, x + k * S(15), y, x + k * S(15) + S(11), y + S(20), k < (v + 5) / 10 ? (sel ? C_ONSEL : C_CYAN) : (sel ? 0xc9921f : C_LINE), 1.0f);
}
/* a Volume / Brightness row (Quick settings, and Brightness under the main page's tiles): its icon, its name, the bar
 * and the percent; *bar_r: where a tap sets the level */
static void level_row(canvas *c, int x0, int y, int x1, int rh, int sel, const char *const *ic, const char *lab, int val, rect *bar_r) {
    int bw = S(3) < 2 ? 2 : S(3);
    box(c, x0, y, x1, y + rh, S(10), bw, sel ? C_LIGHT : C_LINE, sel ? C_BLUE : C_PANEL);
    int k = S(2) < 2 ? 2 : S(2);
    bitmap(c, ic, 12, x0 + S(16), y + (rh - 12 * k) / 2, k, sel ? C_ONSEL : C_LIGHT);
    text(c, &F_MED, lab, x0 + S(56), y + (rh - S(20)) / 2.0f - S(1), S(20), sel ? C_ONSEL : C_LIGHT, 0, 0);
    int bx = x1 - S(110) - S(146);
    bar(c, bx, y + (rh - S(20)) / 2, val, sel);
    *bar_r = (rect){ bx - S(8), y, bx + S(150), y + rh };
    char v[16]; snprintf(v, sizeof v, "%d%%", val);
    text_raw(c, &F_MED, v, x1 - S(18), y + (rh - S(20)) / 2.0f - S(1), S(20), sel ? C_ONSEL : C_CYAN, 0, 2);
}
static int bar_value(rect b, int px, canvas *c) {   /* a tap on a row's bar: its level, in steps of 5 */
    int v = (px - b.x0 - S(8)) * 100 / S(146); v = (v + 2) / 5 * 5;
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
/* a question over the page: B no, A yes; with alt, a second row under them: X alt, in red (Quit without saving) */
static void dialog3(canvas *c, const char *title, const char *body, const char *no, const char *yes, int danger, const char *alt) {
    fill(c, 0, 0, c->w, c->h, C_DARK, 0.65f);
    int w = S(460), h = alt ? S(260) : S(210), x0 = (c->w - w) / 2, y0 = alt ? S(100) : S(120);
    box(c, x0, y0, x0 + w, y0 + h, S(14), S(3), C_LIGHT, C_DARK);
    text(c, &F_MED, title, x0 + S(26), y0 + S(22), S(24), C_LIGHT, w - S(52), 0);
    char l1[200], l2[200]; int n = wrap2(&F_REG, body, S(17), w - S(52), l1, l2, sizeof l1, 1);
    text(c, &F_REG, l1, x0 + S(26), y0 + S(66), S(17), C_BODY, w - S(52), 0);
    if (n > 1) text(c, &F_REG, l2, x0 + S(26), y0 + S(90), S(17), C_BODY, w - S(52), 0);
    int by = y0 + h - (alt ? S(110) : S(60));
    R_DLG_A = pill(c, x0 + w - S(24), by, 1, "A", yes, danger ? C_REDL : C_LIGHT, danger ? C_LIGHT : C_ONSEL, danger ? C_RED : C_BLUE);
    R_DLG_B = pill(c, R_DLG_A.x0 - S(12), by, 1, "B", no, C_GREY, C_LIGHT, C_PILLBG);
    R_DLG_X = alt ? pill(c, x0 + w - S(24), by + S(50), 1, "X", alt, C_REDDIM, C_REDL, C_DARK) : (rect){ 0, 0, 0, 0 };
}
static void dialog(canvas *c, const char *title, const char *body, const char *no, const char *yes, int danger) {
    dialog3(c, title, body, no, yes, danger, 0);
}
/* ---------- Ask: questions about the game ("where do I go next?"), answered by a language model with the player's own
 * key, as on BananaOS's game panel (its docs/ASK.md). BananaOS's banana-ask does the asking, with the card's
 * banana/hints.conf; without it, or without that file, there is no Ask. Y (or its pill in the footer) on the main page.
 * A question goes with the game's two screens (bmenu_host's ask_shot) and banana-ask keeps the conversation between
 * questions, so Reply and More follow on from the answer. The game stays paused while the menu waits; closing the menu
 * meanwhile lets the answer come in all the same ("The last answer") ---------- */
#define ASK_DIR "/run/banana/ask-ds"
#define ASK_ROWS 9                       /* the start page: 5 questions, Type, Screenshot, Pinned answers, The last answer */
#define ASK_NKEY 44                     /* 40 characters, Shift, Space, Delete, Ask */
static const struct { const char *label, *ask; } ASK_PRESETS[5] = {
    { "Where do I go next?", "Where should I go next? A nudge in the right direction, not a full walkthrough." },
    { "How do I beat this boss?", "How do I beat the boss or enemy I'm fighting?" },
    { "How do I solve this puzzle?", "How do I solve the puzzle I'm stuck on? Start with a hint." },
    { "Where's the item I need?", "Where do I find the item, key or ability I need to get further?" },
    { "Controls and moves", "What are the controls, and the moves or special attacks of the character I'm playing?" },
};
static const char *const ASK_MORE = "Tell me more: the full answer, step by step. Spoilers are fine.";
static const char *const ASK_KEYS[4] = { "1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.?" };
static int ask_on = -1;                 /* banana-ask there and hints.conf usable (-1: not looked at yet) */
static char ask_bin[256], ask_dir[256];   /* banana-ask; the conversation's folder (BANANADS_ASK_DIR: the tests) */
static int ask_shot_on = 1, ask_new = 1, ask_sel, ask_have, ask_follow, ask_key, ask_shift;
static int ask_top, ask_rows, ask_per = 1;   /* the answer's first row shown, its rows, the rows a screen holds (as last drawn) */
/* a drag on the answer's text moves it as far as the finger goes (BananaOS's reader's way); one that moved is no tap */
static int ask_drag_y = -1, ask_drag_top, ask_dragging;
static char ask_text[300];              /* the keyboard's question */
static pthread_mutex_t ask_mu = PTHREAD_MUTEX_INITIALIZER;
static int ask_state, ask_drawn;        /* 0 nothing asked, 1 asking, 2 answered, 3 failed (ask_mu); the one last drawn */
static char ask_q[400], ask_label[160], ask_out[12000];   /* the question as sent, as shown; the answer or why none */
static int ask_q_new;                   /* the question started a conversation (Retry asks it the same way) */
static char ask_topic[160];             /* the conversation's first question as shown (a follow-up's pin is named after it) */
static int ask_gen, ask_pinned_gen = -1; /* answers come in (ask_mu); the one pinned already */
/* the game's pinned answers (pins_load, below) */
#define ASK_MAXPINS 64
typedef struct { char id[48], title[160]; char *text; long long when; } apin;
static apin PINS[ASK_MAXPINS];
static int npins, ask_pin = -1, ask_psel, ask_ptop;   /* how many; the one shown; the list's pick and its first row */
static char pin_dir[700];
static void pins_load(void);
static long long ask_t0, ask_tick_at;

/* argv's program, its output into out; its exit status, -1 if it didn't run */
static int ask_run(char *const argv[], char *out, size_t n) {
    extern char **environ;
    int fd[2]; out[0] = 0;
    if (pipe(fd)) return -1;
    posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 1); posix_spawn_file_actions_addclose(&fa, fd[0]);
    pid_t pid; int r = posix_spawn(&pid, argv[0], &fa, 0, argv, environ);
    posix_spawn_file_actions_destroy(&fa); close(fd[1]);
    if (r) { close(fd[0]); return -1; }
    size_t k = 0; char b[1024]; ssize_t got;
    while ((got = read(fd[0], b, sizeof b)) != 0) {
        if (got < 0) { if (errno == EINTR) continue; break; }
        size_t m = (size_t)got; if (k + m > n - 1) m = n - 1 - k;
        memcpy(out + k, b, m); k += m;
    }
    out[k] = 0; close(fd[0]);
    while (k && (out[k - 1] == '\n' || out[k - 1] == ' ')) out[--k] = 0;
    int st = 0; while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) && WEXITSTATUS(st) != 127 ? WEXITSTATUS(st) : -1;
}
/* once a game: banana-ask there (BANANADS_ASK names another, the tests) and hints.conf with a key in it */
static void ask_check(void) {
    if (ask_on >= 0) return;
    const char *e = getenv("BANANADS_ASK");
    snprintf(ask_bin, sizeof ask_bin, "%s", e && *e ? e : "/usr/bin/banana-ask");
    e = getenv("BANANADS_ASK_DIR");
    snprintf(ask_dir, sizeof ask_dir, "%s", e && *e ? e : ASK_DIR);
    ask_on = 0;
    if (access(ask_bin, X_OK)) return;
    char out[300], *argv[] = { ask_bin, (char *)"check", 0 };
    ask_on = ask_run(argv, out, sizeof out) == 0;
    if (ask_on && strstr(out, "screenshot=off")) ask_shot_on = 0;
    if (ask_on) pins_load();   /* (this game's pinned answers, from the card: no Wi-Fi needed to read them) */
    mlog("[menu] Ask: %s\n", out[0] ? out : "banana-ask said nothing");
}
static struct { char *argv[20]; char png[300]; } AQ;
static void *ask_worker(void *a) {
    (void)a;
    static char out[sizeof ask_out];
    int st = ask_run(AQ.argv, out, sizeof out);
    if (AQ.png[0]) unlink(AQ.png);   /* (taken for the question, not by the player) */
    pthread_mutex_lock(&ask_mu);
    if (st == 0 && out[0]) { snprintf(ask_out, sizeof ask_out, "%s", out); ask_state = 2; ask_gen++; }
    else { snprintf(ask_out, sizeof ask_out, "%s", st > 0 && out[0] ? out : "Ask couldn't run (banana-ask)."); ask_state = 3; }
    pthread_mutex_unlock(&ask_mu);
    mlog("[menu] Ask: %s after %lld ms\n", st == 0 ? "answered" : "no answer", now_ms() - ask_t0);
    return 0;
}
static int ask_busy(void) { pthread_mutex_lock(&ask_mu); int b = ask_state == 1; pthread_mutex_unlock(&ask_mu); return b; }
/* a question: fresh starts a new conversation (the game's first one always does); label is what the page shows of it */
static void ask_send(const char *q, const char *label, int fresh) {
    if (ask_busy() || !*q) { play(SND_BACK); return; }
    snprintf(ask_q, sizeof ask_q, "%s", q); snprintf(ask_label, sizeof ask_label, "%s", label);
    ask_q_new = fresh || ask_new;
    if (ask_q_new || !ask_topic[0]) snprintf(ask_topic, sizeof ask_topic, "%s", label);
    mkdir("/run/banana", 0755); mkdir(ask_dir, 0700);
    AQ.png[0] = 0;
    if (ask_shot_on && H.ask_shot) {
        snprintf(AQ.png, sizeof AQ.png, "%s/shot.png", ask_dir);
        if (H.ask_shot(H.ctx, AQ.png)) AQ.png[0] = 0;
    }
    int n = 0;
    AQ.argv[n++] = ask_bin; AQ.argv[n++] = (char *)"ask"; AQ.argv[n++] = (char *)"--dir"; AQ.argv[n++] = ask_dir;
    if (ask_q_new) AQ.argv[n++] = (char *)"--new";
    if (AQ.png[0]) { AQ.argv[n++] = (char *)"--png"; AQ.argv[n++] = AQ.png; }
    AQ.argv[n++] = (char *)"--game"; AQ.argv[n++] = gtitle;
    AQ.argv[n++] = (char *)"--system"; AQ.argv[n++] = (char *)"Nintendo DS";
    AQ.argv[n++] = (char *)"--rom"; AQ.argv[n++] = rom;
    AQ.argv[n++] = ask_q; AQ.argv[n] = 0;
    pthread_mutex_lock(&ask_mu); ask_state = 1; ask_out[0] = 0; pthread_mutex_unlock(&ask_mu);
    ask_new = 0; ask_have = 1; ask_top = 0; ask_t0 = ask_tick_at = now_ms();
    pthread_t t;
    if (pthread_create(&t, 0, ask_worker, 0)) {
        pthread_mutex_lock(&ask_mu); ask_state = 3; snprintf(ask_out, sizeof ask_out, "Ask couldn't start."); pthread_mutex_unlock(&ask_mu);
    } else pthread_detach(t);
    mlog("[menu] Ask: \"%.40s\"%s%s\n", label, ask_q_new ? ", a new conversation" : "", AQ.png[0] ? ", with the screens" : "");
    scr = SC_ASKANS; play(SND_SELECT); dirty_bot = 1;
}
static void ask_open(void) {
    if (ask_on != 1) return;
    scr = SC_ASK; ask_sel = 0; play(SND_SELECT); dirty_bot = 1;
}
static int ask_nrows(void) { return ask_have ? ASK_ROWS : ASK_ROWS - 1; }
static void ask_keyboard(int follow) { ask_follow = follow; ask_text[0] = 0; ask_key = 11; ask_shift = 1; scr = SC_ASKKEY; play(SND_SELECT); dirty_bot = 1; }
static void ask_pick(void) {            /* A on the start page */
    if (ask_sel < 5) ask_send(ASK_PRESETS[ask_sel].ask, ASK_PRESETS[ask_sel].label, 1);
    else if (ask_sel == 5) ask_keyboard(0);
    else if (ask_sel == 6) { ask_shot_on = !ask_shot_on; play(SND_MOVE); dirty_bot = 1; }
    else if (ask_sel == 7) { if (npins) { scr = SC_ASKPINS; ask_psel = ask_ptop = 0; play(SND_SELECT); dirty_bot = 1; } else play(SND_BACK); }
    else { scr = SC_ASKANS; play(SND_SELECT); dirty_bot = 1; }
}
/* the keyboard's key k typed: a character, Shift, Space, Delete or Ask */
static void ask_type(int k) {
    size_t n = strlen(ask_text);
    if (k < 40) {
        char ch = ASK_KEYS[k / 10][k % 10];
        if (ask_shift && ch >= 'a' && ch <= 'z') ch -= 32;
        if (n + 1 < sizeof ask_text) { ask_text[n] = ch; ask_text[n + 1] = 0; }
        ask_shift = 0;
    } else if (k == 40) ask_shift = !ask_shift;
    else if (k == 41) { if (n && ask_text[n - 1] != ' ' && n + 1 < sizeof ask_text) { ask_text[n] = ' '; ask_text[n + 1] = 0; } }
    else if (k == 42) { if (n) ask_text[n - 1] = 0; if (!ask_text[0]) ask_shift = 1; }
    else if (k == 43) { if (ask_text[0]) ask_send(ask_text, ask_text, !ask_follow); else play(SND_BACK); return; }
    play(SND_MOVE); dirty_bot = 1;
}
static void ask_more(void) {            /* X on the answer: the full answer, or the question again after a failure */
    if (ask_busy() || !ask_have) return;
    pthread_mutex_lock(&ask_mu); int st = ask_state; pthread_mutex_unlock(&ask_mu);
    if (st == 3) { char q[sizeof ask_q], l[sizeof ask_label]; snprintf(q, sizeof q, "%s", ask_q); snprintf(l, sizeof l, "%s", ask_label); ask_send(q, l, ask_q_new); }
    else ask_send(ASK_MORE, "Tell me more", 0);
}
/* the keyboard's rows: 10 keys each, then Shift (2 wide), Space (4), Delete (2), Ask (2) */
static void ask_key_rect(int k, int x0, int x1, int y0, int *rx0, int *ry0, int *rx1, int *ry1, canvas *c) {
    int gap = S(6), kh = S(46), uw = (x1 - x0 - 9 * gap) / 10, r = k < 40 ? k / 10 : 4, col, span = 1;
    if (k < 40) col = k % 10; else { static const int at[4] = { 0, 2, 6, 8 }, w[4] = { 2, 4, 2, 2 }; col = at[k - 40]; span = w[k - 40]; }
    *rx0 = x0 + col * (uw + gap); *rx1 = *rx0 + span * uw + (span - 1) * gap;
    *ry0 = y0 + r * (kh + gap); *ry1 = *ry0 + kh;
}
static rect R_KEY[ASK_NKEY];
static void ask_key_nav(int dx, int dy) {
    int k = ask_key, r = k < 40 ? k / 10 : 4, col = k < 40 ? k % 10 : (int[]){ 0, 2, 6, 8 }[k - 40];
    if (dx) {
        if (r < 4) col = (col + dx + 10) % 10;
        else { int i = k - 40; i = (i + dx + 4) % 4; ask_key = 40 + i; play(SND_MOVE); dirty_bot = 1; return; }
    }
    if (dy) { r += dy; if (r < 0) r = 4; if (r > 4) r = 0; }
    if (r < 4) ask_key = r * 10 + col;
    else ask_key = col < 2 ? 40 : col < 6 ? 41 : col < 8 ? 42 : 43;
    play(SND_MOVE); dirty_bot = 1;
}
/* the answer in lines that fit maxw: each line's start and length in t; returns the count */
static int ask_wrap(font *F, const char *t, float px, float maxw, int *st, int *ln, int max) {
    int n = 0; const char *p = t;
    char tmp[600];
    while (*p && n < max) {
        const char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
        const char *ls = p;
        if (ls == e) { st[n] = (int)(ls - t); ln[n++] = 0; p = *e ? e + 1 : e; continue; }   /* an empty line: a gap */
        while (ls < e && n < max) {
            const char *best = 0, *q = ls;
            while (q <= e) {
                const char *w = q; while (w < e && *w != ' ') w++;   /* the next word's end */
                size_t k = (size_t)(w - ls); if (k >= sizeof tmp) break;
                memcpy(tmp, ls, k); tmp[k] = 0;
                if (text_w_raw(F, tmp, px, 1 << 20) > maxw) break;
                best = w; if (w >= e) break; q = w + 1;
            }
            if (!best) {   /* a word longer than the line: as much of it as fits */
                const char *w = ls; int cps = 0; while (w < e) { const char *s2 = w; utf8_next(&s2); cps++;
                    size_t k = (size_t)(s2 - ls); if (k >= sizeof tmp) break; memcpy(tmp, ls, k); tmp[k] = 0;
                    if (cps > 1 && text_w_raw(F, tmp, px, 1 << 20) > maxw) break; w = s2; }
                best = w > ls ? w : e;
            }
            st[n] = (int)(ls - t); ln[n++] = (int)(best - ls);
            ls = best; while (ls < e && *ls == ' ') ls++;
        }
        p = *e ? e + 1 : e;
    }
    return n;
}
/* ---- pinned answers: the ones the player keeps for this game, read again with no Wi-Fi. The same files as BananaOS's
 * game panel (its hint.h): <data>/ask/<system>/<the game's file without its extension>/<time>-<n>.txt, the title on the
 * first line, a blank line, the answer. <data> is settings.conf's folder (BANANA_SETTINGS), /data/banana on the
 * handheld */
static void pins_dir(void) {
    const char *conf = getenv("BANANA_SETTINGS"), *sl = conf && *conf ? strrchr(conf, '/') : 0;
    char data[400];
    if (sl) snprintf(data, sizeof data, "%.*s", (int)(sl - conf), conf); else snprintf(data, sizeof data, "/data/banana");
    char stem[256]; const char *fn = strrchr(rom, '/'); snprintf(stem, sizeof stem, "%s", fn ? fn + 1 : rom);
    char *dot = strrchr(stem, '.'); if (dot && dot != stem) *dot = 0;
    for (char *q = stem; *q; q++) if (*q == '\\' || (unsigned char)*q < 32) *q = '_';
    const char *st = stem; while (*st == '.' || *st == ' ') st++;
    snprintf(pin_dir, sizeof pin_dir, "%s/ask/Nintendo DS/%s", data, *st ? st : "game");
}
static int pin_cmp(const void *a, const void *b) { return strcmp(((const apin *)b)->id, ((const apin *)a)->id); }   /* the newest first */
static void pins_load(void) {
    for (int i = 0; i < npins; i++) free(PINS[i].text);
    npins = 0;
    if (!pin_dir[0]) pins_dir();
    DIR *d = opendir(pin_dir); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && npins < ASK_MAXPINS) {
        size_t n = strlen(e->d_name);
        if (n < 5 || n >= sizeof PINS[0].id || e->d_name[0] == '.' || strcmp(e->d_name + n - 4, ".txt")) continue;
        char path[800]; snprintf(path, sizeof path, "%s/%s", pin_dir, e->d_name);
        FILE *f = fopen(path, "rb"); if (!f) continue;
        char *buf = malloc(sizeof ask_out); size_t k = buf ? fread(buf, 1, sizeof ask_out - 1, f) : 0; fclose(f);
        if (!buf) continue;
        buf[k] = 0;
        char *nl = strchr(buf, '\n'), *body = nl ? nl + 1 : buf + k;
        if (nl) *nl = 0;
        while (*body == '\n') body++;
        size_t bl = strlen(body); while (bl && (body[bl - 1] == '\n' || body[bl - 1] == ' ')) body[--bl] = 0;
        if (!*body) { free(buf); continue; }
        apin *p = &PINS[npins++];
        snprintf(p->id, sizeof p->id, "%s", e->d_name);
        snprintf(p->title, sizeof p->title, "%s", buf);
        p->text = strdup(body);
        free(buf);
        struct stat stt; p->when = stat(path, &stt) == 0 ? (long long)stt.st_mtime : 0;
    }
    closedir(d);
    qsort(PINS, (size_t)npins, sizeof PINS[0], pin_cmp);
}
static int pin_save(const char *title, const char *text) {
    if (!pin_dir[0]) pins_dir();
    for (char *q = strchr(pin_dir + 1, '/'); ; q = strchr(q + 1, '/')) {   /* (the folders one by one) */
        if (q) *q = 0;
        mkdir(pin_dir, 0755);
        if (!q) break;
        *q = '/';
    }
    char stamp[32]; time_t t = time(0); struct tm lt; localtime_r(&t, &lt); strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &lt);
    char path[800], tmp[820]; struct stat stt;
    for (int n = 1; n < 100; n++) { snprintf(path, sizeof path, "%s/%s-%02d.txt", pin_dir, stamp, n); if (stat(path, &stt)) break; }
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb"); if (!f) return 0;
    for (const char *q = title; *q; q++) fputc(*q == '\n' || *q == '\r' ? ' ' : *q, f);
    fprintf(f, "\n\n%s\n", text);
    int ok = fclose(f) == 0 && rename(tmp, path) == 0;
    if (!ok) unlink(tmp);
    return ok;
}
/* Y on the answer: kept for this game, named after the conversation's first question (a follow-up's after that and
 * its own: "Sub-Zero's moves: fatalities") */
static void ask_pin_answer(void) {
    pthread_mutex_lock(&ask_mu); int st = ask_state, gen = ask_gen; char *t = st == 2 ? strdup(ask_out) : 0; pthread_mutex_unlock(&ask_mu);
    if (!t) return;
    if (gen == ask_pinned_gen) { free(t); return; }
    char title[400];
    if (!ask_topic[0] || !strcmp(ask_topic, ask_label)) snprintf(title, sizeof title, "%s", ask_label);
    else if (!strcmp(ask_label, "Tell me more")) snprintf(title, sizeof title, "%s (more)", ask_topic);
    else {   /* ("Sub-Zero's moves: fatalities", "Where do I go next? And then?") */
        size_t tl = strlen(ask_topic); int q = tl && strchr("?!.", ask_topic[tl - 1]);
        snprintf(title, sizeof title, "%s%s%s", ask_topic, q ? " " : ": ", ask_label);
    }
    if (pin_save(title, t)) { ask_pinned_gen = gen; pins_load(); play(SND_SELECT); mlog("[menu] Ask: pinned \"%s\" (%d for this game)\n", title, npins); }
    else { play(SND_BACK); mlog("[menu] Ask: couldn't pin in %s\n", pin_dir); }
    free(t); dirty_bot = 1;
}
static void ask_unpin(void) {   /* Y on a pin: its file goes; the list again (the start page when it was the last) */
    if (ask_pin < 0 || ask_pin >= npins) return;
    char path[800]; snprintf(path, sizeof path, "%s/%s", pin_dir, PINS[ask_pin].id);
    mlog("[menu] Ask: unpinned \"%s\"\n", PINS[ask_pin].title);
    unlink(path); pins_load();
    ask_pin = -1; scr = npins ? SC_ASKPINS : SC_ASK;
    if (ask_psel >= npins) ask_psel = npins ? npins - 1 : 0;
    play(SND_BACK); dirty_bot = 1;
}

/* ---- a move list's line, as the model is asked to write one ("Ice Ball: 236+[FP]", "Jump: [A]"): the name, then
 * directions (numpad digits, as the character faces right), buttons (drawn in a box with the game's own name) and bits
 * of text, and a short name in capitals beside a plus as a button too ("236+P"). The same rules as BananaOS's
 * hint.cpp parseMove; any other line is an ordinary one */
typedef struct { char kind, text[20]; } mpart;   /* 'd' a direction, 'b' a button, 't' text */
typedef struct { char name[64]; mpart part[24]; int n; } mline;
static int mword_count(const char *t) { int w = 0; for (int i = 0; t[i]; i++) if (((t[i] | 32) >= 'a' && (t[i] | 32) <= 'z') && (i == 0 || !(((t[i - 1] | 32) >= 'a' && (t[i - 1] | 32) <= 'z')))) w++; return w; }
static int parse_move(const char *line, int len, mline *m) {
    char l[200]; if (len >= (int)sizeof l) return 0;
    memcpy(l, line, (size_t)len); l[len] = 0;
    const char *p = l; while (*p == ' ' || *p == '\t') p++;
    if ((p[0] == '-' || p[0] == '*') && p[1] == ' ') p += 2;
    else if (!strncmp(p, "\xe2\x80\xa2 ", 4)) p += 4;
    const char *colon = strstr(p, ": ");
    if (!colon || colon == p || colon - p > 60 || colon - p >= (int)sizeof m->name) return 0;
    for (const char *q = p; q < colon; q++) if (*q == '[') return 0;
    const char *in = colon + 2; size_t inl = strlen(in);
    if (!inl || inl > 80) return 0;
    m->n = 0; int buttons = 0, dirs = 0, words = 0;
    char text[64]; int tl = 0;
#define MFLUSH() do { if (tl) { if (m->n >= 24) return 0; text[tl] = 0; m->part[m->n].kind = 't'; snprintf(m->part[m->n].text, sizeof m->part[0].text, "%s", text); m->n++; words += mword_count(text); tl = 0; } } while (0)
    for (size_t i = 0; i < inl;) {
        char ch = in[i];
        if (ch == '[') {
            const char *e = strchr(in + i, ']');
            if (!e || e == in + i + 1 || e - (in + i) > 17) return 0;
            MFLUSH();
            if (m->n >= 24) return 0;
            m->part[m->n].kind = 'b'; snprintf(m->part[m->n].text, sizeof m->part[0].text, "%.*s", (int)(e - in - i - 1), in + i + 1); m->n++;
            buttons++; i = (size_t)(e - in) + 1;
        } else if (ch >= '0' && ch <= '9') {
            size_t e = i; while (e < inl && in[e] >= '0' && in[e] <= '9') e++;
            int after = i > 0 && (((in[i - 1] | 32) >= 'a' && (in[i - 1] | 32) <= 'z'));
            int run = (int)(e - i), zero = memchr(in + i, '0', (size_t)run) != 0;
            if (after || zero) { for (size_t k = i; k < e; k++) if (tl < (int)sizeof text - 1) text[tl++] = in[k]; }   /* a count ("x3"), a full circle ("360") */
            else { MFLUSH(); for (size_t k = i; k < e; k++) { if (m->n >= 24) return 0; m->part[m->n].kind = 'd'; m->part[m->n].text[0] = in[k]; m->part[m->n].text[1] = 0; m->n++; dirs++; } }
            i = e;
        } else if (ch == '+') {
            /* a button written without its brackets beside a plus ("236+P", "A+B"): a short name in capitals, as a model
             * writes its own shorthand for a group of buttons ("P" for either punch) */
            int tb = tl; while (tb > 0 && text[tb - 1] >= 'A' && text[tb - 1] <= 'Z') tb--;
            if (tl - tb >= 1 && tl - tb <= 3 && (tb == 0 || strchr(" ,(/", text[tb - 1]))) {
                char w[8]; int wl = tl - tb; memcpy(w, text + tb, (size_t)wl); w[wl] = 0;
                tl = tb; MFLUSH();
                if (m->n >= 24) return 0;
                m->part[m->n].kind = 'b'; snprintf(m->part[m->n].text, sizeof m->part[0].text, "%s", w); m->n++; buttons++;
            }
            if (tl < (int)sizeof text - 1) text[tl++] = '+'; else return 0;
            size_t e = ++i; while (e < inl && in[e] >= 'A' && in[e] <= 'Z') e++;
            if (e > i && e - i <= 3 && (e == inl || strchr(" ,+)/", in[e]))) {
                MFLUSH();
                if (m->n >= 24) return 0;
                m->part[m->n].kind = 'b'; snprintf(m->part[m->n].text, sizeof m->part[0].text, "%.*s", (int)(e - i), in + i); m->n++; buttons++;
                i = e;
            }
        } else { if (tl < (int)sizeof text - 1) text[tl++] = ch; else return 0; i++; }
    }
    MFLUSH();
#undef MFLUSH
    if (!(buttons > 0 ? words <= 6 : dirs >= 2 && words <= 2)) return 0;
    snprintf(m->name, sizeof m->name, "%.*s", (int)(colon - p), p);
    return 1;
}
/* an ordinary line of an answer with inputs inside its words ("Kuuha Dan might use 2146 instead of 214", "about
 * 214+[B] or [D] while jumping"): its parts, words and spaces apart (the line wraps between them); 0 when nothing in it
 * is an input. moves: the answer has move rows (only then is a run of digits an input). BananaOS's hint.cpp
 * inlineMoves's rules */
static int inline_moves(const char *in, int len, int moves, mpart *out, int max) {
    int n = 0, inputs = 0, tl = 0; char text[20];
#define IPUT(k, s, l) do { if (n >= max) return 0; out[n].kind = (k); snprintf(out[n].text, sizeof out[0].text, "%.*s", (int)(l), (s)); n++; } while (0)
#define IFLUSH() do { if (tl) { IPUT('t', text, tl); tl = 0; } } while (0)
    for (int i = 0; i < len;) {
        char ch = in[i];
        if (ch == '[') {   /* a button in brackets */
            const char *e = memchr(in + i, ']', (size_t)(len - i)), *o = i + 1 < len ? memchr(in + i + 1, '[', (size_t)(len - i - 1)) : 0;
            if (e && e > in + i + 1 && e - (in + i) <= 17 && (!o || o > e)) { IFLUSH(); IPUT('b', in + i + 1, e - in - i - 1); inputs++; i = (int)(e - in) + 1; continue; }
        }
        /* a motion: three digits or more (1-9), or two right before a plus or a button; not one in a word ("3rd",
         * "x3"), nor one with a 0 */
        if (moves && ch >= '1' && ch <= '9' && (i == 0 || !isalnum((unsigned char)in[i - 1]))) {
            int e = i; while (e < len && isdigit((unsigned char)in[e])) e++;
            int run = e - i, zero = memchr(in + i, '0', (size_t)run) != 0, input = e < len && (in[e] == '+' || in[e] == '[');
            if ((e == len || !isalpha((unsigned char)in[e])) && !zero && (run >= 3 || (run == 2 && input))) {
                IFLUSH(); for (int k = i; k < e; k++) IPUT('d', in + k, 1); inputs++; i = e; continue;
            }
            for (int k = i; k < e; k++) { if (tl >= (int)sizeof text - 1) IFLUSH(); text[tl++] = in[k]; }
            i = e; continue;
        }
        if (ch == '+' && !tl && n && out[n - 1].kind != 't') {   /* after an input, a button without brackets ("214+P") */
            int e = i + 1; while (e < len && in[e] >= 'A' && in[e] <= 'Z') e++;
            if (e > i + 1 && e - i - 1 <= 3 && (e == len || strchr(" ,+)/.", in[e]))) { IPUT('t', "+", 1); IPUT('b', in + i + 1, e - i - 1); i = e; continue; }
        }
        if (tl && (ch == ' ') != (text[tl - 1] == ' ')) IFLUSH();
        if (tl >= (int)sizeof text - 1) IFLUSH();
        text[tl++] = ch; i++;
    }
    IFLUSH();
#undef IPUT
#undef IFLUSH
    return inputs ? n : 0;
}
static float ipart_w(canvas *c, const mpart *pt) {   /* a part's width in a line of text */
    if (pt->kind == 'd') return S(16);
    if (pt->kind == 'b') return text_w_raw(&F_MED, pt->text, S(15), 99) + S(15);
    return text_w_raw(&F_REG, pt->text, S(18), 99);
}
typedef struct { mpart part[48]; int n; } iline;   /* a wrapped row of a line with inputs inside it */

/* the arrows, 7x7: right and down-right as drawn, the others turned a quarter at a time; 5 is no direction (a ring) */
static char ARW[10][7][8];
static const char *ARWP[10][7];
static void arrows_make(void) {
    static int made; if (made) return; made = 1;
    static const char *const RIGHT[7] = { "...#...", "....#..", ".....#.", "#######", ".....#.", "....#..", "...#..." };
    static const char *const DR[7] = { "#......", ".#.....", "..#...#", "...#..#", "....#.#", ".....##", "..#####" };
    static const char *const RING[7] = { ".......", "..###..", ".#...#.", ".#...#.", ".#...#.", "..###..", "......." };
    for (int d = 1; d <= 9; d++) {
        const char *const *b = d == 5 ? RING : (d == 6 || d == 2 || d == 4 || d == 8) ? RIGHT : DR;
        int turns = d == 2 || d == 1 ? 1 : d == 4 || d == 7 ? 2 : d == 8 || d == 9 ? 3 : 0;
        for (int r = 0; r < 7; r++) {
            for (int q = 0; q < 7; q++) { int sr = r, sc = q; for (int t = 0; t < turns; t++) { int nr = 6 - sc, nc = sr; sr = nr; sc = nc; } ARW[d][r][q] = b[sr][sc]; }
            ARW[d][r][7] = 0; ARWP[d][r] = ARW[d][r];
        }
    }
}
/* a move's input drawn from x (draw 0: only measured); its width */
static float move_input(canvas *c, const mline *m, float x, int top, int draw) {
    float w = 0; int k = S(2) < 1 ? 1 : S(2), bw = S(2) < 1 ? 1 : S(2);
    for (int i = 0; i < m->n; i++) {
        const mpart *pt = &m->part[i];
        if (pt->kind == 'd') { if (draw) bitmap(c, ARWP[pt->text[0] - '0'], 7, (int)(x + w), top + S(6), k, C_LIGHT); w += S(16); }
        else if (pt->kind == 'b') {
            float tw = text_w_raw(&F_MED, pt->text, S(15), 99), bwid = tw + S(12);
            if (draw) { box(c, (int)(x + w), top + S(1), (int)(x + w + bwid), top + S(24), S(5), bw, C_CYAN, C_PANEL);
                        text_raw(c, &F_MED, pt->text, x + w + S(6), top + S(4), S(15), C_LIGHT, 0, 0); }
            w += bwid + S(3);
        } else { float tw = text_w_raw(&F_REG, pt->text, S(16), 99); if (draw) text_raw(c, &F_REG, pt->text, x + w, top + S(3), S(16), C_GREY, 0, 0); w += tw; }
    }
    return w;
}
static rect R_AROW[ASK_ROWS > 7 ? ASK_ROWS : 7];

static void draw_ask(canvas *c, int s, int gx0, int gx1, int gy0, int gy1) {
    int bw = S(3) < 2 ? 2 : S(3);
    pthread_mutex_lock(&ask_mu); int st = ask_state; pthread_mutex_unlock(&ask_mu);
    ask_drawn = st;
    if (s == SC_ASK) {
        draw_header(c, "Ask", gtitle, 1);
        int nr = ask_nrows(), rh = S(32), gap = S(5), y = gy0;
        for (int r = 0; r < nr; r++, y += rh + gap) {
            int sel = r == ask_sel, dim = r == 7 && !npins;
            R_AROW[r] = (rect){ gx0, y, gx1, y + rh };
            box(c, gx0, y, gx1, y + rh, S(10), bw, sel ? C_LIGHT : C_LINE, sel ? C_BLUE : C_PANEL);
            const char *lab = r < 5 ? ASK_PRESETS[r].label : r == 5 ? "Type a question..." : r == 6 ? "Screenshot" : r == 7 ? "Pinned answers" : "The last answer";
            mq_pick = sel; text(c, &F_MED, lab, gx0 + S(16), y + (rh - S(18)) / 2.0f - S(1), S(18), sel ? C_ONSEL : dim ? C_DIM : C_LIGHT, gx1 - gx0 - S(140), 0); mq_pick = 0;
            char right[24] = "";
            if (r == 6) snprintf(right, sizeof right, "%s", ask_shot_on ? "On" : "Off");
            else if (r == 7 && npins) snprintf(right, sizeof right, "%d", npins);
            else if (r == 8 && st == 1) snprintf(right, sizeof right, "asking...");
            if (*right) text(c, &F_MED, right, gx1 - S(16), y + (rh - S(18)) / 2.0f - S(1), S(18), sel ? C_ONSEL : C_CYAN, 0, 2);
        }
    } else if (s == SC_ASKPINS) {
        /* the game's pinned answers: each one's name and the day it was pinned, the newest first */
        draw_header(c, "Pinned answers", gtitle, 1);
        int rh = S(40), gap = S(6), per = 7, y = gy0;
        if (ask_psel < ask_ptop) ask_ptop = ask_psel;
        if (ask_psel >= ask_ptop + per) ask_ptop = ask_psel - per + 1;
        for (int k = 0; k < per && ask_ptop + k < npins; k++, y += rh + gap) {
            int i = ask_ptop + k, sel = i == ask_psel;
            R_AROW[k] = (rect){ gx0, y, gx1, y + rh };
            box(c, gx0, y, gx1, y + rh, S(10), bw, sel ? C_LIGHT : C_LINE, sel ? C_BLUE : C_PANEL);
            char when[32] = ""; time_t tt = (time_t)PINS[i].when; struct tm lt;
            if (PINS[i].when && localtime_r(&tt, &lt)) strftime(when, sizeof when, "%Y-%m-%d", &lt);
            float ww = text_w_raw(&F_REG, when, S(14), 99);
            mq_pick = sel; text_raw(c, &F_MED, PINS[i].title, gx0 + S(16), y + (rh - S(18)) / 2.0f - S(1), S(18), sel ? C_ONSEL : C_LIGHT, gx1 - gx0 - S(48) - ww, 0); mq_pick = 0;
            text_raw(c, &F_REG, when, gx1 - S(14), y + (rh - S(14)) / 2.0f, S(14), sel ? C_ONSELSUB : C_GREY, 0, 2);
        }
        for (int k = npins - ask_ptop < per ? npins - ask_ptop : per; k < 7; k++) R_AROW[k] = (rect){ 0, 0, 0, 0 };
    } else if (s == SC_ASKKEY) {
        draw_header(c, "Ask", ask_follow ? "a reply to the answer" : "your question", 1);
        int fh = S(48);
        box(c, gx0, gy0, gx1, gy0 + fh, S(10), bw, C_LIGHT, C_DARK);
        float px = S(19), maxw = gx1 - gx0 - S(32);
        if (!ask_text[0]) text(c, &F_REG, "Type with the keys below, then Ask", gx0 + S(16), gy0 + (fh - px) / 2 - S(1), px, C_DIM, maxw, 0);
        else {
            char shown[sizeof ask_text + 2]; snprintf(shown, sizeof shown, "%s_", ask_text);
            const char *p = shown;   /* the end of it, when it's longer than the field */
            while (*p && text_w_raw(&F_REG, p, px, 1 << 20) > maxw) utf8_next(&p);
            text_raw(c, &F_REG, p, gx0 + S(16), gy0 + (fh - px) / 2 - S(1), px, C_LIGHT, 0, 0);
        }
        int ky0 = gy0 + fh + S(12);
        for (int k = 0; k < ASK_NKEY; k++) {
            int x0, y0, x1, y1; ask_key_rect(k, gx0, gx1, ky0, &x0, &y0, &x1, &y1, c);
            R_KEY[k] = (rect){ x0, y0, x1, y1 };
            int sel = k == ask_key, on = k == 40 && ask_shift;
            box(c, x0, y0, x1, y1, S(8), bw, sel ? C_LIGHT : on ? C_CYAN : C_LINE, sel ? C_BLUE : k == 43 ? C_TEAL : C_PANEL);
            char l[8] = ""; const char *lab = l;
            if (k < 40) { l[0] = ASK_KEYS[k / 10][k % 10]; if (ask_shift && l[0] >= 'a' && l[0] <= 'z') l[0] -= 32; l[1] = 0; }
            else lab = k == 40 ? "Shift" : k == 41 ? "Space" : k == 42 ? "Delete" : "Ask";
            uint32_t fg = sel ? C_ONSEL : k == 43 ? C_LIGHT : C_LIGHT;
            if (k < 40) text_raw(c, &F_MED, lab, (x0 + x1) / 2.0f, y0 + (y1 - y0 - S(20)) / 2.0f - S(1), S(20), fg, 0, 1);
            else text(c, &F_MED, lab, (x0 + x1) / 2.0f, y0 + (y1 - y0 - S(18)) / 2.0f - S(1), S(18), fg, x1 - x0 - S(8), 1);
        }
    } else {
        int pin = s == SC_ASKPIN && ask_pin >= 0 && ask_pin < npins;
        if (pin) st = 2;
        draw_header(c, pin ? "Pinned" : "Ask", pin ? PINS[ask_pin].title : ask_label, 1);
        R_ANS = (rect){ gx0, gy0, gx1, gy1 };
        box(c, gx0, gy0, gx1, gy1, S(12), bw, C_LINE, C_PANEL);
        if (st == 1) {
            char sec[48]; snprintf(sec, sizeof sec, "%lld s", (now_ms() - ask_t0) / 1000);
            text(c, &F_MED, "Asking...", c->w / 2.0f, gy0 + S(110), S(26), C_LIGHT, 0, 1);
            text_raw(c, &F_MED, sec, c->w / 2.0f, gy0 + S(152), S(22), C_CYAN, 0, 1);
            text(c, &F_REG, "The game stays paused. B goes back; the answer comes in all the same.", c->w / 2.0f, gy0 + S(204), S(15), C_GREY, gx1 - gx0 - S(40), 1);
            ask_rows = 0;
            return;
        }
        /* the answer's rows: its lines wrapped, and a move list's line as a row of its own (the name, its input at the
         * right; a name too long for both: the input on the row under it) */
        static int rs[400], rl[400], rm[400], rpart[400];   /* a row: its text (start, length) or its move and part */
        static mline moves[120]; int nm = 0, n = 0;
        static char t[sizeof ask_out];
        if (pin) snprintf(t, sizeof t, "%s", PINS[ask_pin].text);
        else { pthread_mutex_lock(&ask_mu); snprintf(t, sizeof t, "%s", ask_out); pthread_mutex_unlock(&ask_mu); }
        float px = S(18), wmax = gx1 - gx0 - S(32); int lh = S(26), top = gy0 + S(14), per = (gy1 - S(30) - top) / lh;
        arrows_make();
        static iline il[120]; int ni = 0;
        int has_moves = 0;   /* (an answer with move rows: only there is a run of digits in a sentence an input) */
        for (const char *p = t; st == 2 && !has_moves;) {
            const char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
            mline tmp; has_moves = parse_move(p, (int)(e - p), &tmp);
            if (!*e) break;
            p = e + 1;
        }
        for (const char *p = t; n < 400;) {
            const char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
            if (st == 2 && nm < 120 && parse_move(p, (int)(e - p), &moves[nm])) {
                float nw = text_w_raw(&F_MED, moves[nm].name, S(18), 99), iw = move_input(c, &moves[nm], 0, 0, 0);
                if (nw + S(16) + iw <= wmax) { rm[n] = nm; rpart[n++] = 1; }
                else { rm[n] = nm; rpart[n++] = 2; if (n < 400) { rm[n] = nm; rpart[n++] = 3; } }
                nm++;
            } else {
                static mpart ip[96];
                int np = st == 2 && ni < 120 ? inline_moves(p, (int)(e - p), has_moves, ip, 96) : 0;
                if (np) {
                    il[ni].n = 0;   /* inputs inside the words: wrapped a word at a time, an input and what is joined to it whole */
                    float x = 0; int row = ni;
                    for (int j = 0; j < np && ni < 120;) {
                        int sp = ip[j].kind == 't' && ip[j].text[0] == ' ', k = j + 1; float w = ipart_w(c, &ip[j]);
                        if (!sp) while (k < np && !(ip[k].kind == 't' && ip[k].text[0] == ' ')) w += ipart_w(c, &ip[k++]);
                        if (sp && x == 0) { j = k; continue; }   /* (no space at a row's start) */
                        if (!sp && x > 0 && x + w > wmax) { if (n < 400) { rm[n] = row; rpart[n++] = 4; } row = ++ni; if (ni >= 120) break; il[ni].n = 0; x = 0; }
                        for (; j < k; j++) if (il[row].n < 48) il[row].part[il[row].n++] = ip[j];
                        x += w;
                    }
                    if (ni < 120 && n < 400) { rm[n] = row; rpart[n++] = 4; ni++; }
                } else {
                    static char para[2000]; static int ls[200], ll[200];
                    int pl = (int)(e - p) < (int)sizeof para - 1 ? (int)(e - p) : (int)sizeof para - 1;
                    memcpy(para, p, (size_t)pl); para[pl] = 0;
                    int k = pl ? ask_wrap(&F_REG, para, px, wmax, ls, ll, 200) : 0;
                    if (!k) { rs[n] = (int)(p - t); rl[n] = 0; rpart[n] = 0; rm[n++] = -1; }
                    for (int j = 0; j < k && n < 400; j++) { rs[n] = (int)(p - t) + ls[j]; rl[n] = ll[j]; rpart[n] = 0; rm[n++] = -1; }
                }
            }
            if (!*e) break;
            p = e + 1;
        }
        if (st == 3) { text(c, &F_MED, "No answer", gx0 + S(16), top, S(19), C_REDL, 0, 0); top += lh + S(4); per--; }
        if (per < 1) per = 1;
        ask_rows = n; ask_per = per;
        if (ask_top > n - per) ask_top = n - per;
        if (ask_top < 0) ask_top = 0;
        for (int i = ask_top, k = 0; i < n && k < per; i++, k++) {
            int y = top + k * lh;
            if (rpart[i] == 4) {   /* a line with inputs inside it */
                float x = gx0 + S(16); int ak = S(2) < 1 ? 1 : S(2);
                for (int j = 0; j < il[rm[i]].n; j++) {
                    const mpart *pt = &il[rm[i]].part[j];
                    if (pt->kind == 'd') bitmap(c, ARWP[pt->text[0] - '0'], 7, (int)x, y + S(6), ak, C_LIGHT);
                    else if (pt->kind == 'b') {
                        float bwid = text_w_raw(&F_MED, pt->text, S(15), 99) + S(12);
                        box(c, (int)x, y + S(1), (int)(x + bwid), y + S(24), S(5), S(2) < 1 ? 1 : S(2), C_CYAN, C_PANEL);
                        text_raw(c, &F_MED, pt->text, x + S(6), y + S(4), S(15), C_LIGHT, 0, 0);
                    } else text_raw(c, &F_REG, pt->text, x, y, S(18), C_LIGHT, 0, 0);
                    x += ipart_w(c, pt);
                }
                continue;
            }
            if (rm[i] >= 0) {
                const mline *mv = &moves[rm[i]];
                if (rpart[i] != 3) text_raw(c, &F_MED, mv->name, gx0 + S(16), y, S(18), C_LIGHT, wmax, 0);
                if (rpart[i] != 2) move_input(c, mv, gx1 - S(16) - move_input(c, mv, 0, 0, 0), y, 1);
                continue;
            }
            char line[600]; int m = rl[i] < (int)sizeof line - 1 ? rl[i] : (int)sizeof line - 1;
            memcpy(line, t + rs[i], (size_t)m); line[m] = 0;
            int sites = !strncmp(line, "Sites: ", 7) || !strncmp(line, "From: ", 6);
            text_raw(c, &F_REG, line, gx0 + S(16), y, px, st == 3 ? C_BODY : sites ? C_GREY : C_LIGHT, 0, 0);
        }
        if (n > per) {   /* where it is: pages of a screen each, the last when its end shows */
            int pages = (n + per - 1) / per, at = ask_top + per >= n ? pages : ask_top / per + 1;
            char pg[40]; snprintf(pg, sizeof pg, "%d / %d", at, pages);
            text_raw(c, &F_REG, pg, gx1 - S(14), gy1 - S(26), S(14), C_GREY, 0, 2);
            text(c, &F_REG, "drag, or up / down", gx0 + S(16), gy1 - S(26), S(14), C_GREY, 0, 0);
        }
    }
}
/* the loop's look at the question in flight: the seconds while it waits, the answer when it comes */
static void ask_tick(void) {
    if (scr != SC_ASK && scr != SC_ASKANS) return;
    pthread_mutex_lock(&ask_mu); int st = ask_state; pthread_mutex_unlock(&ask_mu);
    if (st != ask_drawn) { dirty_bot = 1; if (st >= 2 && scr == SC_ASKANS) play(SND_SELECT); }
    else if (st == 1 && scr == SC_ASKANS && now_ms() - ask_tick_at >= 1000) { ask_tick_at = now_ms(); dirty_bot = 1; }
}

static void draw_bottom(void) {
    canvas *c = &CV[1];
    dots(c, 0, 0, c->w, c->h, C_BG, C_DOT);
    int gx0 = S(20), gx1 = c->w - S(20), gy0 = S(58), gy1 = S(404), bw = S(3) < 2 ? 2 : S(3);
    int s = scr == SC_OVERWRITE ? SC_SAVE : (scr == SC_QUIT || scr == SC_RESTART || scr == SC_QUIT_NOSAVE) ? SC_MAIN : scr;
    if (scr == SC_BUSY) {
        draw_header(c, "Please wait", "", 0);
        int w = S(420), h = S(150), x0 = (c->w - w) / 2, y0 = S(150);
        box(c, x0, y0, x0 + w, y0 + h, S(14), bw, C_LIGHT, C_DARK);
        text(c, &F_MED, busy_msg, c->w / 2.0f, y0 + S(40), S(24), C_LIGHT, w - S(40), 1);
        text(c, &F_REG, "One moment...", c->w / 2.0f, y0 + S(86), S(17), C_GREY, 0, 1);
        return;
    }
    if (s == SC_ASK || s == SC_ASKKEY || s == SC_ASKANS || s == SC_ASKPINS || s == SC_ASKPIN) draw_ask(c, s, gx0, gx1, gy0, gy1);
    else if (s == SC_MAIN) {
        char sub[120]; snprintf(sub, sizeof sub, "%s", gtitle);
        draw_header(c, "Paused", sub, 0);
        int rh = S(54), gap = S(12), ty1 = gy1 - rh - S(10), tw = (gx1 - gx0 - 2 * gap) / 3, th = (ty1 - gy0 - gap) / 2;
        int nb = newest_slot();
        for (int i = 0; i < 6; i++) {
            int x = gx0 + (i % 3) * (tw + gap), y = gy0 + (i / 3) * (th + gap), sel = i == sel_main, red = i == 5;
            R_TILE[i] = (rect){ x, y, x + tw, y + th };
            uint32_t bd = sel ? (red ? C_REDL : C_LIGHT) : (red ? C_REDDIM : C_BORDER), bg = sel ? (red ? C_RED : C_BLUE) : C_PANEL;
            uint32_t fg = sel ? (red ? 0xffffff : C_ONSEL) : (red ? C_REDL : C_LIGHT), sub2 = sel ? (red ? 0xffd6dc : C_ONSELSUB) : (red ? 0xc98a92 : C_GREY);
            box(c, x, y, x + tw, y + th, S(14), bw, bd, bg);
            int k = S(4) < 2 ? 2 : S(4), cy = y + (th - S(108)) / 2;   /* icon, name and hint, centred in the tile */
            bitmap(c, tile_icon[i], 12, x + (tw - 12 * k) / 2, cy, k, fg);
            mq_pick = sel; text(c, &F_MED, tile_label[i], x + tw / 2.0f, cy + S(60), S(20), fg, tw - S(16), 1); mq_pick = 0;
            char h[64] = "";
            switch (i) {
            case 0: snprintf(h, sizeof h, "or press F / L3"); break;
            case 1: snprintf(h, sizeof h, "%d slots", NSLOT); break;
            case 2: if (nb >= 0) snprintf(h, sizeof h, "last: slot %d", nb + 1); else snprintf(h, sizeof h, "no saves yet"); break;
            case 3: snprintf(h, sizeof h, H.opt_count && H.opt_count(H.ctx) ? "volume, shader, effects" : "volume, brightness"); break;
            case 4: snprintf(h, sizeof h, "from the title screen"); break;
            case 5: snprintf(h, sizeof h, H.resume_on ? "keeps your spot" : "back to the menu"); break;
            }
            text(c, &F_REG, h, x + tw / 2.0f, cy + S(92), S(14), sub2, tw - S(16), 1);
        }
        R_MBRI = (rect){ gx0, gy1 - rh, gx1, gy1 };
        level_row(c, gx0, gy1 - rh, gx1, rh, sel_main == MAIN_BRI, IC_SUN, "Brightness", bri, &R_MBRI_BAR);
    } else if (s == SC_SAVE || s == SC_LOAD) {
        char sub[48]; snprintf(sub, sizeof sub, "Slot %d of %d", sel_slot + 1, NSLOT);
        draw_header(c, s == SC_SAVE ? "Save" : "Load", sub, 1);
        int gap = S(10), cw = (gx1 - gx0 - 3 * gap) / 4, ch = (gy1 - gy0 - gap) / 2, nb = newest_slot();
        for (int n = 0; n < NSLOT; n++) {
            slot *sl = &SL[n];
            int x = gx0 + (n % 4) * (cw + gap), y = gy0 + (n / 4) * (ch + gap), sel = n == sel_slot, dim = s == SC_LOAD && !sl->used;
            R_SLOT[n] = (rect){ x, y, x + cw, y + ch };
            box(c, x, y, x + cw, y + ch, S(10), bw, sel ? C_LIGHT : dim ? C_LINE : C_BORDER, sel ? C_BLUE : dim ? C_EMPTY0 : C_PANEL);
            int k = S(3) < 2 ? 2 : S(3);
            bitmap(c, DIG[(n + 1) % 10], 7, x + S(10), y + S(10), k, dim ? C_DIM : sel ? C_ONSEL : C_LIGHT);
            const char *tag = n == nb ? "LAST" : "";
            if (*tag) text(c, &F_MED, tag, x + cw - S(10), y + S(10), S(13), sel ? C_ONSEL : C_CYAN, 0, 2);
            /* both screens, top over bottom (2:3), centred; a picture of the top screen alone: that one, card-wide (4:3) */
            int ty0 = y + S(36), tth = ch - S(36) - S(28), ttw = tth * 2 / 3, tx0 = x + (cw - ttw) / 2, tx1 = tx0 + ttw;
            if (sl->used && sl->pic && sl->pic_rows == 384) draw_pic(c, sl->pic, 384, tx0, ty0, ttw, tth);
            else if (sl->used && sl->pic) {
                int ow = cw - S(16), oh = ow * 3 / 4, oy = ty0 + (tth - oh) / 2;
                draw_pic(c, sl->pic, 192, x + S(8), oy, ow, oh);
            } else if (sl->used) fill(c, tx0, ty0, tx1, ty0 + tth, C_NOPIC, 1.0f);
            else hatch(c, tx0, ty0, tx1, ty0 + tth, dim ? C_EMPTY0 : C_EMPTY0, dim ? C_EMPTY0 : C_EMPTY1);
            char w[48]; if (sl->used) when_text(sl->mt, w, sizeof w); else snprintf(w, sizeof w, "Empty");
            text(c, &F_REG, w, x + cw / 2.0f, ty0 + tth + S(7), S(13), dim ? C_DIM : sel ? C_ONSEL : C_BODY, cw - S(12), 1);
        }
    } else if (s == SC_SET) {
        draw_header(c, "Quick settings", "changes apply at once", 1);
        int y = gy0, rh = nrows > 6 ? S(38) : nrows > 3 ? S(48) : S(54), gap = nrows > 6 ? S(5) : nrows > 3 ? S(6) : S(10);
        for (int r = 0; r < nrows; r++) {
            int sel = r == sel_set, id = rows[r];
            R_ROW[r] = (rect){ gx0, y, gx1, y + rh }; R_BAR[r] = (rect){ 0, 0, 0, 0 };
            if (id == ROW_VOL || id == ROW_BRI) {
                level_row(c, gx0, y, gx1, rh, sel, id == ROW_VOL ? IC_VOL : IC_SUN, id == ROW_VOL ? "Volume" : "Brightness",
                          id == ROW_VOL ? vol : bri, &R_BAR[r]);
                y += rh + gap; continue;
            }
            box(c, gx0, y, gx1, y + rh, S(10), bw, sel ? C_LIGHT : C_LINE, sel ? C_BLUE : C_PANEL);
            const char *const *ic = id == ROW_MIC ? IC_MIC : IC_SLIDERS;
            int k = S(2) < 2 ? 2 : S(2);
            bitmap(c, ic, 12, gx0 + S(16), y + (rh - 12 * k) / 2, k, sel ? C_ONSEL : C_LIGHT);
            const char *lab = id == ROW_MIC ? "Microphone" : id == ROW_CHEAT ? "Cheats" : H.opt_label(H.ctx, id - ROW_OPT);
            text(c, &F_MED, lab, gx0 + S(56), y + (rh - S(20)) / 2.0f - S(1), S(20), sel ? C_ONSEL : C_LIGHT, 0, 0);
            char v[32] = "";
            if (id == ROW_MIC) snprintf(v, sizeof v, "Test / blow");
            else if (id == ROW_CHEAT) {
                int n = H.cheat_count(H.ctx), on = 0;
                for (int i = 0; i < n; i++) on += H.cheat_get(H.ctx, i) != 0;
                if (n) snprintf(v, sizeof v, "%d of %d on", on, n); else snprintf(v, sizeof v, "None found");
            }
            else { snprintf(v, sizeof v, "< %s >", lang_tr(H.opt_value_name(H.ctx, id - ROW_OPT, H.opt_get(H.ctx, id - ROW_OPT)))); lang_keep(v); }
            text(c, &F_MED, v, gx1 - S(18), y + (rh - S(20)) / 2.0f - S(1), S(20), sel ? C_ONSEL : C_CYAN, 0, 2);
            y += rh + gap;
        }
        const char *help = "";
        switch (rows[sel_set]) {
        case ROW_VOL: help = "Left / right to change, or tap the bar"; break;
        case ROW_BRI: help = "Left / right to change, both screens"; break;
        case ROW_MIC: help = "A live meter of the mic, and a blow for games that ask for one"; break;
        case ROW_CHEAT: help = "Action Replay codes for this game: A to see them"; break;
        default: help = "Left / right to change: it applies at once, and stays for the next game"; break;
        }
        text(c, &F_REG, help, gx0 + S(4), y + S(6), S(16), C_GREY, gx1 - gx0, 0);
    }
    else if (s == SC_CHEAT) {
        int n = H.cheat_count(H.ctx), on = 0;
        for (int i = 0; i < n; i++) on += H.cheat_get(H.ctx, i) != 0;
        char sub[48]; if (n) snprintf(sub, sizeof sub, "%d of %d on", on, n); else sub[0] = 0;
        draw_header(c, "Cheats", sub, 1);
        if (!n) {
            const char *l[] = { "No cheats for this game yet.", "",
                "In RetroArch: Online Updater > Update Cheats", "(BananaDS finds the game's file there),",
                "or put a melonDS .mch file in", "/data/bananads/cheats/ named after the game." };
            for (int i = 0; i < 6; i++)
                text(c, i ? &F_REG : &F_MED, l[i], gx0 + S(8), gy0 + S(16) + i * S(30), i ? S(17) : S(21), i ? C_BODY : C_LIGHT, gx1 - gx0 - S(16), 0);
        } else {
            int rh = S(38), gap = S(5), vis = CHEAT_ROWS;
            if (sel_cheat >= n) sel_cheat = n - 1;
            if (sel_cheat < top_cheat) top_cheat = sel_cheat;
            if (sel_cheat >= top_cheat + vis) top_cheat = sel_cheat - vis + 1;
            int y = gy0;
            for (int r = 0; r < vis; r++) {
                int i = top_cheat + r;
                R_ROW[r] = (rect){ 0, 0, 0, 0 };
                if (i >= n) break;
                int sel = i == sel_cheat, o = H.cheat_get(H.ctx, i) != 0;
                R_ROW[r] = (rect){ gx0, y, gx1, y + rh };
                box(c, gx0, y, gx1, y + rh, S(10), bw, sel ? C_LIGHT : C_LINE, sel ? C_BLUE : C_PANEL);
                int pw = S(58), px1 = gx1 - S(12), py0 = y + S(8), py1 = y + rh - S(8);
                rrect(c, px1 - pw, py0, px1, py1, (float)S(6), o ? (sel ? C_ONSEL : C_CYAN) : C_LINE, 1.0f);
                text(c, &F_MED, o ? "On" : "Off", px1 - pw / 2.0f, py0 + S(2), S(17), o ? (sel ? C_CYAN : C_DARK) : C_LIGHT, 0, 1);
                text_raw(c, &F_REG, H.cheat_name(H.ctx, i), gx0 + S(16), y + (rh - S(18)) / 2.0f - S(1), S(18),
                     sel ? C_ONSEL : C_LIGHT, gx1 - gx0 - pw - S(44), 0);
                y += rh + gap;
            }
            if (n > vis) {   /* where in the list: a thin bar at the right edge */
                int ty0 = gy0, ty1 = gy0 + vis * (rh + gap) - gap, th = (ty1 - ty0) * vis / n; if (th < S(12)) th = S(12);
                int t0 = ty0 + (int)((long long)(ty1 - ty0 - th) * top_cheat / (n - vis));
                fill(c, gx1 + S(6), t0, gx1 + S(10), t0 + th, C_GREY, 1.0f);
            }
            text(c, &F_REG, "Up / down to pick, L / R a page; some games need a restart for a code to work", gx0 + S(4), y + S(4), S(15), C_GREY, gx1 - gx0, 0);
        }
    }
    else if (s == SC_KEYS) {
        draw_header(c, "Hotkeys", "while you play", 1);
        int rh = nkeys > 8 ? S(34) : S(38), y = gy0 + S(4), kx = gx0 + S(8), dx = gx0 + S(196);
        for (int i = 0; i < nkeys; i++, y += rh) {
            if (i) fill(c, gx0, y - S(4), gx1, y - S(3), C_LINE, 1.0f);
            float kw = text_w_raw(&F_MED, KEYS[i].keys, S(16), 99) + S(16);   /* the theme's light key pill, as the top panel's */
            rrect(c, kx, y + S(2), kx + (int)kw, y + rh - S(10), S(4), C_LIGHT, 1.0f);
            text_raw(c, &F_MED, KEYS[i].keys, kx + S(8), y + (rh - S(8) - S(16)) / 2.0f, S(16), C_DARK, 0, 0);
            text(c, &F_REG, KEYS[i].what, dx, y + S(4), S(17), C_LIGHT, gx1 - dx, 0);
        }
    }
    else if (s == SC_MIC) {
        draw_header(c, "Microphone", "", 1);
        float lv = 0, fl = 0, th = 0; int st = H.mic_meter ? H.mic_meter(H.ctx, &lv, &fl, &th) : -1;
        /* above the room's noise floor, like the mic's own test: a blow counts past floor + threshold (medium when
         * ES has the mic off) */
        float line = th > 0 ? th : 0.15f;
        lv = lv > fl ? lv - fl : 0;
        int heard = st == 1 && lv > line;
        /* the bar: the room's own flicker (a little above its average) counts as silence; up at once, down slowly */
        #define QUIET 0.015f
        static float shown;
        float v = lv > QUIET ? lv - QUIET : 0;
        shown = v > shown ? v : shown * 0.8f;
        int x0 = gx0, x1 = gx1, y0 = gy0, y1 = S(276);
        box(c, x0, y0, x1, y1, S(14), bw, heard ? C_CYAN : C_BORDER, C_PANEL);
        text(c, &F_MED, "Blow on the mic", x0 + S(22), y0 + S(18), S(22), C_LIGHT, 0, 0);
        const char *stt = st < 0 ? "No microphone found" : st == 0 ? "Starting..." : heard ? "Heard!" : "Listening";
        float sw = text_w(&F_MED, stt, S(17), 99) + S(24);
        rrect(c, x1 - S(20) - (int)sw, y0 + S(16), x1 - S(20), y0 + S(16) + S(30), S(6), heard ? C_CYAN : C_LINE, 1.0f);
        text(c, &F_MED, stt, x1 - S(20) - sw / 2, y0 + S(21), S(17), heard ? C_DARK : C_LIGHT, 0, 1);
        /* the meter: 24 segments on a square-root scale (a quiet room still moves it), the line, the recent peak */
        #define MAPV(v) (sqrtf(fminf(fmaxf((v) / 0.4f, 0.0f), 1.0f)))   /* square root: small sounds still show */
        int mx0 = x0 + S(22), mx1 = x1 - S(22), my0 = y0 + S(72), my1 = my0 + S(56), nseg = 24, gap = S(4);
        float segw = (float)(mx1 - mx0 - (nseg - 1) * gap) / nseg;
        int lit = (int)lroundf(MAPV(shown) * nseg);
        float lpos = MAPV(line - QUIET) * nseg;
        for (int k = 0; k < nseg; k++) {
            int sx = mx0 + (int)(k * (segw + gap)), ex = mx0 + (int)(k * (segw + gap) + segw);
            uint32_t col = k < lit ? (k + 0.5f >= lpos ? C_CYAN : C_LIGHT) : C_LINE;
            fill(c, sx, my0, ex, my1, col, 1.0f);
        }
        int lx = mx0 + (int)(lpos * (segw + gap)) - gap / 2;
        fill(c, lx - S(2), my0 - S(10), lx + S(2), my1 + S(10), C_REDL, 1.0f);
        #undef MAPV
        #undef QUIET
        char l1[200], l2[200], msg[240];
        if (th > 0) snprintf(msg, sizeof msg, "The game hears a word or a blow past the red line (sensitivity: %s).",
                             th < 0.035f ? "high" : th < 0.1f ? "medium" : "low");
        else snprintf(msg, sizeof msg, "The microphone's gate is off, so the game hears everything it picks up.");
        int n = wrap2(&F_REG, msg, S(16), x1 - x0 - S(44), l1, l2, sizeof l1, 1);
        text(c, &F_REG, l1, x0 + S(22), my1 + S(26), S(16), C_BODY, x1 - x0 - S(44), 0);
        if (n > 1) text(c, &F_REG, l2, x0 + S(22), my1 + S(50), S(16), C_BODY, x1 - x0 - S(44), 0);
        text(c, &F_REG, "A: blow for 3 s, for when the real mic isn't picked up", gx0 + S(4), y1 + S(16), S(16), C_GREY, gx1 - gx0, 0);
    }
    /* footer */
    int fy = c->h - S(56);
    const char *bl = s == SC_MAIN ? "Resume" : "Back", *al = "Select", *mid = "";
    if (s == SC_SAVE) al = "Save"; else if (s == SC_LOAD) al = "Load";
    else if (s == SC_SET) al = rows[sel_set] == ROW_MIC || rows[sel_set] == ROW_CHEAT ? "Open" : "OK";
    else if (s == SC_CHEAT) al = H.cheat_count(H.ctx) ? (H.cheat_get(H.ctx, sel_cheat) ? "Turn off" : "Turn on") : "Back";
    else if (s == SC_MIC) al = "Blow for 3 s";
    else if (s == SC_KEYS) al = "OK";
    else if (s == SC_ASK) al = ask_sel < 5 ? "Ask" : ask_sel == 5 ? "Type" : ask_sel == 6 ? "Switch" : "Show";
    else if (s == SC_ASKPINS) al = "Open";
    else if (s == SC_ASKPIN) al = "Back";
    else if (s == SC_ASKKEY) al = "Type";
    else if (s == SC_ASKANS) al = ask_drawn == 3 ? "Back" : "Reply";
    if (s == SC_MAIN) mid = "D-pad or tap";
    else if (s == SC_ASKKEY) mid = "START asks";
    /* the translator, where the menu's language shows (the file's translated-by: "简体中文 · Majirefy") */
    char credit[160];
    if (s == SC_SET && lang_active() && *lang_by()) {
        snprintf(credit, sizeof credit, "%s · %s", lang_name(), lang_by()); lang_keep(credit); mid = credit;
    }
    R_FOOT_L = pill(c, S(20), fy, 0, "B", bl, C_LIGHT, C_LIGHT, C_DARK);
    R_FOOT_R = pill(c, c->w - S(20), fy, 1, "A", al, C_CYAN, C_CYAN, C_DARK);
    R_UNDO = R_KEYS = R_ASKP = R_PX = R_PY = (rect){ 0, 0, 0, 0 };
    if (s == SC_LOAD && undo_ok) R_UNDO = pill(c, R_FOOT_R.x0 - S(12), fy, 1, "Y", "Undo last load", C_GREY, C_LIGHT, C_PILLBG);
    else {
        /* the main page: Hotkeys, Ask and Select, left to right; an Ask page's own pills */
        int right = R_FOOT_R.x0;
        if (s == SC_MAIN && ask_on == 1) { R_ASKP = pill(c, right - S(12), fy, 1, "Y", "Ask", C_GREY, C_LIGHT, C_PILLBG); right = R_ASKP.x0; }
        int keys = s == SC_MAIN && H.hotkey;
        if (keys) { R_KEYS = pill(c, right - S(12), fy, 1, "X", "Hotkeys", C_GREY, C_LIGHT, C_PILLBG); right = R_KEYS.x0; }
        if (s == SC_ASKKEY) { R_PY = pill(c, right - S(12), fy, 1, "Y", "Delete", C_GREY, C_LIGHT, C_PILLBG); right = R_PY.x0; }
        if (s == SC_ASKANS && ask_drawn >= 2) { R_PX = pill(c, right - S(12), fy, 1, "X", ask_drawn == 3 ? "Retry" : "More", C_GREY, C_LIGHT, C_PILLBG); right = R_PX.x0; }
        if (s == SC_ASKANS && ask_drawn == 2) {   /* Pin: kept for this game (once: "Pinned" after) */
            int done = ask_pinned_gen == ask_gen;
            R_PY = pill(c, right - S(12), fy, 1, "Y", done ? "Pinned" : "Pin", done ? C_LINE : C_GREY, done ? C_DIM : C_LIGHT, C_PILLBG); right = R_PY.x0;
        }
        if (s == SC_ASKPIN) { R_PY = pill(c, right - S(12), fy, 1, "Y", "Unpin", C_GREY, C_LIGHT, C_PILLBG); right = R_PY.x0; }
        /* (the hint between the pills, when there's room for it) */
        if (*mid && text_w(&F_REG, mid, S(15), 99) + S(16) <= right - R_FOOT_L.x1)
            text(c, &F_REG, mid, (R_FOOT_L.x1 + right) / 2.0f, fy + S(11), S(15), C_GREY, 0, 1);
    }
    if (scr == SC_OVERWRITE) {
        char t[64]; snprintf(t, sizeof t, "Replace slot %d?", sel_slot + 1);
        char w[48]; when_text(SL[sel_slot].mt, w, sizeof w);
        char b[160]; snprintf(b, sizeof b, "The save from %s will be replaced by this one.", w);
        dialog(c, t, b, "Cancel", "Replace", 0);
    } else if (scr == SC_QUIT && H.resume_on && H.quit_nosave)   /* saving the spot first; quitting without it, under it */
        dialog3(c, "Quit to the menu?", "Your spot is saved. Next time the game picks up right here.", "Keep playing",
                "Save and quit", 0, "Quit without saving");
    else if (scr == SC_QUIT)
        dialog(c, "Quit to the menu?", H.resume_on ? "Your spot is saved. Next time the game picks up right here."
                                                   : "Anything since your last save will be lost.", "Keep playing", "Quit", 1);
    else if (scr == SC_QUIT_NOSAVE)
        dialog(c, "Quit without saving?", "Anything since your last save will be lost.", "Cancel", "Quit", 1);
    else if (scr == SC_RESTART)
        dialog(c, "Restart the game?", "Back to the title screen. Anything since your last save will be lost.",
               "Keep playing", "Restart", 1);
}

static void show(int i) {
    uint32_t *px; int pitch, w, h;
    int k = H.canvas(H.ctx, i, &px, &pitch, &w, &h);
    if (k < 0) return;
    for (int y = 0; y < h; y++) memcpy((char *)px + (size_t)y * pitch, CV[i].px + (size_t)y * w, (size_t)w * 4);
    H.show(H.ctx, i, k);
}
static void redraw(void) {
    if (!dirty_bot && (mq_moving || (mq_wake_at && mq_now() >= mq_wake_at))) dirty_bot = 1;   /* a marquee's next step */
    if (dirty_top) { draw_top(); show(0); dirty_top = 0; }
    if (dirty_bot) { mq_moving = 0; mq_wake_at = 0; draw_bottom(); show(1); dirty_bot = 0; }
}

/* ---------- actions ---------- */
static void close_menu(void) { open_ = 0; }
static void busy(const char *msg) {
    snprintf(busy_msg, sizeof busy_msg, "%s", msg); scr = SC_BUSY; dirty_bot = 1; redraw();
}
static void do_save(int n) {
    char m[64]; snprintf(m, sizeof m, "Saving to slot %d", n + 1);
    busy(m);
    if (H.save(H.ctx, n + 1) == 0) last_slot = n;
    else mlog("[menu] slot %d couldn't be saved\n", n + 1);
    play(SND_SELECT); close_menu();
}
static void do_load(int n) {
    busy(n < 0 ? "Undoing the load" : "Loading");
    int ok;
    if (n < 0) ok = H.load(H.ctx, BM_UNDO_SLOT) == 0;
    else {
        /* the game as it is now goes to the undo slot first: a wrong slot never costs progress */
        int kept = H.save(H.ctx, BM_UNDO_SLOT) == 0;
        ok = H.load(H.ctx, n + 1) == 0;
        if (ok) last_slot = n;
        undo_ok = ok && kept;
    }
    if (n < 0 && ok) undo_ok = 0;
    if (!ok) mlog("[menu] %s couldn't be loaded\n", n < 0 ? "the undo slot" : "the slot");
    play(SND_SELECT); close_menu();
}
static void back(void);
static void activate(void) {
    switch (scr) {
    case SC_MAIN:
        switch (sel_main) {
        case 0: play(SND_BACK); close_menu(); break;
        case 1: case 2: {
            scan_slots(1);
            int nb = newest_slot();
            scr = sel_main == 1 ? SC_SAVE : SC_LOAD;
            sel_slot = last_slot >= 0 ? last_slot : nb >= 0 ? nb : 0;
            play(SND_SELECT); dirty_top = dirty_bot = 1; break;
        }
        case 3: scr = SC_SET; sel_set = 0; vol = volume_get(); if (vol < 0) vol = 50; bri = brightness_get();
                play(SND_SELECT); dirty_top = dirty_bot = 1; break;
        case 4: scr = SC_RESTART; play(SND_SELECT); dirty_bot = 1; break;
        case 5: scr = SC_QUIT; play(SND_SELECT); dirty_bot = 1; break;
        case MAIN_BRI: play(SND_SELECT); break;   /* (left / right change it) */
        }
        break;
    case SC_SAVE: if (SL[sel_slot].used) { scr = SC_OVERWRITE; play(SND_SELECT); dirty_bot = 1; } else do_save(sel_slot); break;
    case SC_OVERWRITE: do_save(sel_slot); break;
    case SC_LOAD: if (SL[sel_slot].used) do_load(sel_slot); else play(SND_BACK); break;
    case SC_SET:
        if (rows[sel_set] == ROW_MIC) { scr = SC_MIC; play(SND_SELECT); dirty_bot = 1; }
        else if (rows[sel_set] == ROW_CHEAT) { scr = SC_CHEAT; sel_cheat = top_cheat = 0; play(SND_SELECT); dirty_bot = 1; }
        else play(SND_SELECT);
        break;
    case SC_CHEAT:
        if (!H.cheat_count(H.ctx)) { back(); break; }
        H.cheat_set(H.ctx, sel_cheat, !H.cheat_get(H.ctx, sel_cheat)); play(SND_SELECT); dirty_bot = 1;
        break;
    case SC_MIC:
        /* the game has to run to hear it: back to the game, with a pop-up for as long as it blows */
        play(SND_SELECT); if (H.blow) H.blow(H.ctx, 3000); close_menu();
        break;
    case SC_QUIT:
        play(SND_SELECT);
        if (H.resume_on) busy("Saving your spot");
        close_menu(); H.quit(H.ctx);
        break;
    case SC_RESTART:
        play(SND_SELECT); busy("Restarting"); H.restart(H.ctx); undo_ok = 0; close_menu();
        break;
    case SC_QUIT_NOSAVE:
        play(SND_SELECT); close_menu(); H.quit_nosave(H.ctx);
        break;
    case SC_KEYS: play(SND_BACK); scr = SC_MAIN; dirty_bot = 1; break;
    case SC_ASK: ask_pick(); break;
    case SC_ASKKEY: ask_type(ask_key); break;
    case SC_ASKPINS: if (ask_psel < npins) { ask_pin = ask_psel; ask_top = 0; scr = SC_ASKPIN; play(SND_SELECT); dirty_bot = 1; } break;
    case SC_ASKPIN: play(SND_BACK); scr = SC_ASKPINS; dirty_bot = 1; break;
    case SC_ASKANS:   /* Reply: a question that follows on from the answer (after a failure: back to the start page) */
        if (ask_busy()) break;
        if (ask_drawn == 3 || !ask_have) { play(SND_BACK); scr = SC_ASK; dirty_bot = 1; } else ask_keyboard(1);
        break;
    }
}
static void keys_open(void) { if (!H.hotkey) return; make_keys(); scr = SC_KEYS; play(SND_SELECT); dirty_bot = 1; }
static void quit_nosave_ask(void) {             /* X on the quit question: Quit without saving, asked again */
    if (scr != SC_QUIT || !H.resume_on || !H.quit_nosave) return;
    scr = SC_QUIT_NOSAVE; play(SND_SELECT); dirty_bot = 1;
}
static void back(void) {
    play(SND_BACK);
    switch (scr) {
    case SC_MAIN: close_menu(); break;
    case SC_OVERWRITE: scr = SC_SAVE; dirty_bot = 1; break;
    case SC_QUIT: case SC_RESTART: scr = SC_MAIN; dirty_bot = 1; break;
    case SC_QUIT_NOSAVE: scr = SC_QUIT; dirty_bot = 1; break;
    case SC_MIC: case SC_CHEAT: scr = SC_SET; dirty_bot = 1; break;
    case SC_ASKKEY: scr = ask_follow ? SC_ASKANS : SC_ASK; dirty_bot = 1; break;
    case SC_ASKANS: case SC_ASKPINS: scr = SC_ASK; dirty_bot = 1; break;
    case SC_ASKPIN: scr = SC_ASKPINS; dirty_bot = 1; break;
    default: scr = SC_MAIN; dirty_top = dirty_bot = 1; break;
    }
}
static void adjust(int d) {                     /* left/right on a Quick settings row */
    int id = rows[sel_set];
    if (id == ROW_VOL) { int v = vol + d * 5; v = v < 0 ? 0 : v > 100 ? 100 : v; if (v != vol) { vol = v; want(vol, -1); play(SND_MOVE); dirty_bot = 1; } }
    else if (id == ROW_BRI) { if (bri_set(bri + d * 5)) { play(SND_MOVE); dirty_bot = 1; } }
    else if (id >= ROW_OPT) {                   /* an emulator option: the next value, round the list */
        int i = id - ROW_OPT, n = H.opt_values(H.ctx, i);
        if (n > 1) { int v = (H.opt_get(H.ctx, i) + d + n) % n; H.opt_set(H.ctx, i, v); play(SND_MOVE); dirty_bot = 1; }
    }
}
static void adjust_main_bri(int d) { if (bri_set(bri + d * 5)) { play(SND_MOVE); dirty_bot = 1; } }
static void nav(int dx, int dy) {
    int moved = 0;
    if (scr == SC_MAIN) {
        if (sel_main == MAIN_BRI) {               /* the Brightness row: left / right change it, up is the tiles */
            if (dx) { adjust_main_bri(dx); return; }
            if (dy < 0) { sel_main = 3 + main_col; moved = 1; }
        } else {
            int c = sel_main % 3, r = sel_main / 3;
            if (dx) { int n = c + dx; if (n >= 0 && n < 3) { c = n; moved = 1; } }
            if (dy) { int n = r + dy; if (n >= 0 && n < 2) { r = n; moved = 1; } else if (n == 2) { main_col = c; sel_main = MAIN_BRI; moved = 1; } }
            if (sel_main != MAIN_BRI) sel_main = r * 3 + c;
        }
    } else if (scr == SC_SAVE || scr == SC_LOAD) {
        int c = sel_slot % 4, r = sel_slot / 4;
        if (dx) { int n = c + dx; if (n >= 0 && n < 4) { c = n; moved = 1; } else if (n == 4 && r == 0) { c = 0; r = 1; moved = 1; } else if (n < 0 && r == 1) { c = 3; r = 0; moved = 1; } }
        if (dy) { int n = r + dy; if (n >= 0 && n < 2) { r = n; moved = 1; } }
        sel_slot = r * 4 + c;
        if (moved) dirty_top = 1;
    } else if (scr == SC_SET) {
        if (dy) { int n = sel_set + dy; if (n >= 0 && n < nrows) { sel_set = n; moved = 1; } }
        if (dx) { adjust(dx); return; }
    } else if (scr == SC_ASK) {
        if (dy) { int n = ask_sel + dy; if (n >= 0 && n < ask_nrows()) { ask_sel = n; moved = 1; } }
        if (dx && ask_sel == 6) { ask_shot_on = !ask_shot_on; moved = 1; }
    } else if (scr == SC_ASKKEY) { ask_key_nav(dx, dy); return;
    } else if (scr == SC_ASKPINS) {
        if (dy) { int n = ask_psel + dy; if (n >= 0 && n < npins) { ask_psel = n; moved = 1; } }
    } else if (scr == SC_ASKANS || scr == SC_ASKPIN) {   /* up / down (or left / right): a screen of the answer */
        int n = ask_top + (dy + dx) * ask_per, last = ask_rows - ask_per > 0 ? ask_rows - ask_per : 0;
        if (n > last) n = last;
        if (n < 0) n = 0;
        if (n != ask_top) { ask_top = n; moved = 1; }
    } else if (scr == SC_CHEAT) {
        int n = H.cheat_count(H.ctx), m = sel_cheat + dy + dx * CHEAT_ROWS;
        if (m < 0) m = 0; if (m > n - 1) m = n - 1;
        if (n && m != sel_cheat) { sel_cheat = m; moved = 1; }
    }
    if (moved) { play(SND_MOVE); dirty_bot = 1; }
}
static void tap(int px, int py) {               /* a touch-down on the bottom panel, in panel pixels */
    if (scr == SC_OVERWRITE || scr == SC_QUIT || scr == SC_RESTART || scr == SC_QUIT_NOSAVE) {
        if (in_rect(R_DLG_A, px, py)) activate(); else if (in_rect(R_DLG_B, px, py)) back();
        else if (scr == SC_QUIT && in_rect(R_DLG_X, px, py)) quit_nosave_ask();
        return;
    }
    if (scr == SC_BUSY) return;
    if (in_rect(R_HEAD_B, px, py) || in_rect(R_FOOT_L, px, py)) { back(); return; }
    if (in_rect(R_FOOT_R, px, py)) { activate(); return; }
    if (scr == SC_LOAD && undo_ok && in_rect(R_UNDO, px, py)) { do_load(-1); return; }
    if (scr == SC_ASK) {
        for (int r = 0; r < ask_nrows(); r++) if (in_rect(R_AROW[r], px, py)) { ask_sel = r; dirty_bot = 1; ask_pick(); return; }
    } else if (scr == SC_ASKPINS) {
        for (int k = 0; k < 7; k++) if (in_rect(R_AROW[k], px, py)) { ask_psel = ask_ptop + k; activate(); return; }
    } else if (scr == SC_ASKKEY) {
        if (in_rect(R_PY, px, py)) { ask_type(42); return; }
        for (int k = 0; k < ASK_NKEY; k++) if (in_rect(R_KEY[k], px, py)) { ask_key = k; ask_type(k); return; }
    } else if (scr == SC_ASKANS || scr == SC_ASKPIN) {
        if (scr == SC_ASKANS && in_rect(R_PX, px, py)) { ask_more(); return; }
        if (in_rect(R_PY, px, py)) { if (scr == SC_ASKPIN) ask_unpin(); else ask_pin_answer(); return; }
        /* the text: a drag may start (a tap, once lifted without one, turns a screen: up in its top half, down below) */
        if (in_rect(R_ANS, px, py)) { ask_drag_y = py; ask_drag_top = ask_top; ask_dragging = 0; }
        return;
    }
    if (scr == SC_MAIN) {
        for (int i = 0; i < 6; i++) if (in_rect(R_TILE[i], px, py)) { sel_main = i; dirty_bot = 1; activate(); return; }
        if (in_rect(R_KEYS, px, py)) { keys_open(); return; }
        if (in_rect(R_ASKP, px, py)) { ask_open(); return; }
        if (in_rect(R_MBRI, px, py)) {
            if (sel_main != MAIN_BRI) { if (sel_main >= 3) main_col = sel_main - 3; sel_main = MAIN_BRI; }
            if (in_rect(R_MBRI_BAR, px, py)) bri_set(bar_value(R_MBRI_BAR, px, &CV[1]));
            play(SND_MOVE); dirty_bot = 1; return;
        }
    }
    else if (scr == SC_SAVE || scr == SC_LOAD) {
        for (int n = 0; n < NSLOT; n++) if (in_rect(R_SLOT[n], px, py)) {
            if (n == sel_slot) activate();       /* a second tap picks it: the first one shows it on the top screen */
            else { sel_slot = n; play(SND_MOVE); dirty_top = dirty_bot = 1; }
            return;
        }
    } else if (scr == SC_SET) {
        for (int r = 0; r < nrows; r++) if (in_rect(R_ROW[r], px, py)) {
            if (sel_set != r) { sel_set = r; dirty_bot = 1; }
            int id = rows[r];
            if ((id == ROW_VOL || id == ROW_BRI) && in_rect(R_BAR[r], px, py)) {
                int v = bar_value(R_BAR[r], px, &CV[1]);
                if (id == ROW_VOL) { vol = v; want(vol, -1); } else bri_set(v);
                play(SND_MOVE); dirty_bot = 1;
            } else if (id == ROW_MIC) activate();
            else if (id == ROW_CHEAT) activate();
            else if (id >= ROW_OPT) { sel_set = r; adjust(1); }
            else play(SND_MOVE);
            return;
        }
    } else if (scr == SC_CHEAT) {
        for (int r = 0; r < CHEAT_ROWS; r++) if (in_rect(R_ROW[r], px, py)) { sel_cheat = top_cheat + r; activate(); return; }
    }
}

/* ---------- input: the host's events (the pad, the bottom touchscreen) ---------- */
static int held_dir, rep_dx, rep_dy; static long long rep_next;
static void dir_press(int dx, int dy) { nav(dx, dy); held_dir = 1; rep_dx = dx; rep_dy = dy; rep_next = now_ms() + 380; }
/* the finger moving on the answer's text: the text follows it, a row for every row's height it went (past a little way,
 * so a shaky tap stays a tap); lifted: the end of the drag, or a tap on the text after all */
static void touch_move(int py) {
    if ((scr != SC_ASKANS && scr != SC_ASKPIN) || ask_drag_y < 0) return;
    canvas *c = &CV[1];   /* (S(): the bottom panel's scale) */
    int dy = ask_drag_y - py, lh = S(26) < 1 ? 1 : S(26);
    if (!ask_dragging && abs(dy) < S(12)) return;
    ask_dragging = 1;
    int n = ask_drag_top + (int)lroundf((float)dy / lh), last = ask_rows - ask_per > 0 ? ask_rows - ask_per : 0;
    if (n > last) n = last;
    if (n < 0) n = 0;
    if (n != ask_top) { ask_top = n; dirty_bot = 1; }
}
static void touch_up(int py) {
    if ((scr == SC_ASKANS || scr == SC_ASKPIN) && ask_drag_y >= 0 && !ask_dragging) nav(0, py < (R_ANS.y0 + R_ANS.y1) / 2 ? -1 : 1);
    ask_drag_y = -1; ask_dragging = 0;
}
static void handle(const bmenu_ev *e) {
    if (e->kind == BM_EV_TOUCH) { if (scr != SC_BUSY) { boost(400); tap(e->x, e->y); } return; }
    if (e->kind == BM_EV_MOVE) { touch_move(e->y); return; }
    if (e->kind == BM_EV_UP) { touch_up(e->y); return; }
    int b = e->key;
    if (!e->down) { if (b == BM_UP || b == BM_DOWN || b == BM_LEFT || b == BM_RIGHT) held_dir = 0; return; }
    boost(400);
    if (scr == SC_BUSY) return;
    if (b == BM_START && scr == SC_ASKKEY) ask_type(43);   /* (the keyboard's START asks) */
    else if (b == BM_MENU || b == BM_START) { play(SND_BACK); close_menu(); }
    else if (b == BM_A) activate();
    else if (b == BM_B) back();
    else if (b == BM_Y && scr == SC_LOAD && undo_ok) do_load(-1);
    else if (b == BM_X && scr == SC_QUIT) quit_nosave_ask();
    else if (b == BM_X && scr == SC_MAIN) keys_open();
    else if (b == BM_Y && scr == SC_MAIN) ask_open();
    else if (b == BM_Y && scr == SC_ASKKEY) ask_type(42);
    else if (b == BM_X && scr == SC_ASKKEY) ask_type(41);
    else if (b == BM_L && scr == SC_ASKKEY) ask_type(40);
    else if (b == BM_X && scr == SC_ASKANS) ask_more();
    else if (b == BM_Y && scr == SC_ASKANS) ask_pin_answer();
    else if (b == BM_Y && scr == SC_ASKPIN) ask_unpin();
    else if ((b == BM_L || b == BM_R) && (scr == SC_ASKANS || scr == SC_ASKPIN)) nav(b == BM_L ? -1 : 1, 0);
    else if (b == BM_UP) dir_press(0, -1); else if (b == BM_DOWN) dir_press(0, 1);
    else if (b == BM_LEFT) dir_press(-1, 0); else if (b == BM_RIGHT) dir_press(1, 0);
    else if (b == BM_L && scr == SC_SET) adjust(-1); else if (b == BM_R && scr == SC_SET) adjust(1);
    else if (b == BM_L && scr == SC_MAIN) adjust_main_bri(-1); else if (b == BM_R && scr == SC_MAIN) adjust_main_bri(1);
    else if (b == BM_L && scr == SC_CHEAT) nav(-1, 0); else if (b == BM_R && scr == SC_CHEAT) nav(1, 0);
}

void bmenu_init(const bmenu_host *h) { H = *h; }
void bmenu_session_start(void) { session_t0 = now_ms(); }

int bmenu_run(int start) {
    if (!setup()) return 0;
    snd_on = banana_menu_sounds();
    if (!gbase[0]) game_info();
    ask_check();
    mlog("[menu] open\n");
    boost(800);
    open_ = 1; scr = SC_MAIN; sel_main = 0; held_dir = 0;
    bri_changed = 0; make_rows(); main_col = 0;
    bri = brightness_get();         /* the main page's Brightness row */
    scan_slots(0);
    load_recent();
    grab_background();
    dirty_top = dirty_bot = 1;
    play(SND_SELECT);
    if (start) { sel_main = start == 1 ? 1 : start == 2 ? 2 : start == 3 ? 3 : 5; activate(); }
    long long clock_t0 = now_ms();
    { bmenu_ev e; while (H.poll(H.ctx, &e)) {} }   /* the press that opened it */
    while (open_) {
        bmenu_ev e;
        while (open_ && H.poll(H.ctx, &e)) handle(&e);
        if (open_ && held_dir && now_ms() >= rep_next) { nav(rep_dx, rep_dy); rep_next = now_ms() + 110; }
        { static long long mt; if (scr == SC_MIC && now_ms() - mt >= 33) { mt = now_ms(); dirty_bot = 1; } }   /* the meter moves */
        { static long long vt; if (scr == SC_SET && now_ms() - vt >= 500) { vt = now_ms(); want_ex(-1, -1, 1); }   /* the volume keys' */
          int r = vol_read; if (r >= 0) { vol_read = -1; if (scr == SC_SET && r != vol && now_ms() - vol_set_at > 1500) { vol = r; dirty_bot = 1; } } }
        /* the brightness, as bananad's F + volume may have moved it (a step of its own: 3 or more off) */
        { static long long bt; if ((scr == SC_MAIN || scr == SC_SET) && now_ms() - bt >= 500 && now_ms() - bri_set_at > 1500) {
            bt = now_ms(); int n = 0, sum = 0;
            for (int i = 0; i < 2; i++) { int v = bl_pm(i); if (v > 0) { sum += v; n++; } }
            int b = n ? (sum / n + 5) / 10 : bri;
            if (b - bri >= 3 || bri - b >= 3) { bri = brightness_get(); dirty_bot = 1; } } }
        /* a charger plugged in or out while the menu is open: the bolt within a second, not at the clock's next redraw */
        { static long long ct; static int chg_was = -1; if (now_ms() - ct >= 1000 && H.battery) { ct = now_ms(); int ch = 0; H.battery(H.ctx, &ch);
            if (chg_was >= 0 && ch != chg_was) dirty_top = 1; chg_was = ch; } }
        if (now_ms() - clock_t0 >= 15000) { clock_t0 = now_ms(); if (scr == SC_MAIN || scr == SC_SET || scr == SC_QUIT || scr == SC_QUIT_NOSAVE) dirty_top = 1; }   /* the clock */
        /* RetroAchievements finishes its login and the game's lookup 10-15 s after a start: a menu opened before that
         * had no achievements on its top screen until it was opened again. Looked at twice a second while open. */
        { static long long rt; if (now_ms() - rt >= 500) { rt = now_ms(); unsigned u = 0, t = 0; int has = ra_progress(&u, &t) && t;
            if (has != ra_has || (has && u != ra_un)) { load_recent(); dirty_top = 1; } } }
        if (open_) ask_tick();
        if (open_) redraw();
        usleep(8000);
    }
    bri_save_now();
    mlog("[menu] closed\n");
    return 1;
}

/* ---------- pop-ups over the game: ROCKNIXDS's (SuperDrastic's ui.c), in BananaOS's colours ----------
 * The frontend calls bmenu_overlay with the top panel's finished picture (over the shader's output when there is one), on
 * the presenter's thread. As in ROCKNIXDS a
 * strip 72 rows tall at 640 wide runs along the top of the top screen and slides in and out: an achievement's card
 * across it (its badge in a light frame, or a tile in the accent colour with a star or an "i"; the first line in the
 * accent colour, the second in light text), or the volume / brightness pill in its middle (a speaker or a sun, the
 * menu's 10-segment bar, the percent) for 1.5 s after a key, over a pop-up. bananad writes the keys' level to
 * /run/banana/osd. A picture is drawn once, over black and over white (its colour and coverage), then only blended
 * each frame. */
#define OV_SLIDE_MS 160
static const char *const PX_STAR[9] = { "....#....", "...###...", "#########", ".#######.", "..#####..", "..##.##..", ".##...##.", "##.....##", "........." };
static const char *const PX_INFO[9] = { "...###...", "..#####..", "..##.##..", "....##...", "...##....", "...##....", ".........", "...##....", "...##...." };
static const char *const PX_MUTE[12] = { "............", ".....#......", "....##......", "...###.#...#", "####.#..#.#.", "#..#.#...#..",
    "#..#.#...#..", "####.#..#.#.", "...###.#...#", "....##......", ".....#......", "............" };
typedef struct { uint32_t *rgb; uint8_t *a; int w, h, x, y; } ovpic;   /* a picture with coverage, where it goes */
static ovpic OP, OV;                                   /* the pop-up's card, the volume / brightness pill */
static int op_on, ov_on, ov_kind, ov_pct = -1, ov_built_pct = -2, ov_built_kind = -1, ov_for_w;
static long long op_from, op_until, ov_from, ov_until, osd_mt, osd_check;
static char op_l1[128], op_l2[160], op_badge[600]; static uint32_t op_accent;
static ovpic OF;                                       /* the FPS counter */
static int of_val = -1, of_ff, of_built = -2, of_built_ff = -1, of_for_w, of_game = -1, of_built_game = -2;

/* draw f twice (over black and over white) into a w x h picture with coverage */
static int ov_make(ovpic *o, int w, int h, int x, int y, float sc, void (*f)(canvas *)) {
    uint32_t *black = malloc((size_t)w * h * 4), *white = malloc((size_t)w * h * 4);
    free(o->rgb); free(o->a);
    o->rgb = malloc((size_t)w * h * 4); o->a = malloc((size_t)w * h);
    if (!black || !white || !o->rgb || !o->a) { free(black); free(white); o->w = 0; return 0; }
    for (int i = 0; i < w * h; i++) { black[i] = 0; white[i] = 0xffffff; }
    canvas cb = { black, w, h, sc }, cw = { white, w, h, sc };
    f(&cb); f(&cw);
    for (int i = 0; i < w * h; i++) {
        uint32_t b = black[i], k = white[i];
        int a = 255 - (int)(((k >> 8) & 255) - ((b >> 8) & 255));
        if (a < 0) a = 0; if (a > 255) a = 255;
        o->a[i] = (uint8_t)a;
        uint32_t r = 0, g = 0, bl = 0;
        if (a) { r = ((b >> 16) & 255) * 255 / a; g = ((b >> 8) & 255) * 255 / a; bl = (b & 255) * 255 / a; }
        o->rgb[i] = (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (bl > 255 ? 255 : bl);
    }
    free(black); free(white);
    o->w = w; o->h = h; o->x = x; o->y = y;
    return 1;
}
/* ROCKNIXDS's card: a light border, the panel inside with the theme's dots */
static void ov_card(canvas *c, int x0, int y0, int x1, int y1) {
    int bw = S(2) < 2 ? 2 : S(2);
    dotbox(c, x0, y0, x1, y1, (float)S(10), bw, C_LIGHT, C_PANEL, C_DOT);
}
/* text whose baseline is at y (ui.c's draw_text) */
static void ov_text(canvas *c, font *F, const char *t, float x, float base, float px, uint32_t rgb, float maxw) {
    text(c, F, t, x, base - F->asc * px, px, rgb, maxw, 0);
}
static void ov_text_raw(canvas *c, font *F, const char *t, float x, float base, float px, uint32_t rgb, float maxw) {
    text_raw(c, F, t, x, base - F->asc * px, px, rgb, maxw, 0);
}
static void ov_draw_popup(canvas *c) {
    int x0 = S(8), y0 = S(4), x1 = c->w - S(8), y1 = c->h - S(4), h = y1 - y0, bs = h - S(16), tx;
    ov_card(c, x0, y0, x1, y1);
    int iw = 0, ih = 0, ch;
    uint8_t *img = *op_badge ? stbi_load(op_badge, &iw, &ih, &ch, 4) : 0;
    if (img) {   /* the badge in a light frame */
        int bw = S(2) < 2 ? 2 : S(2);
        rrect(c, x0 + S(8), y0 + S(8), x0 + S(8) + bs, y0 + S(8) + bs, (float)S(6), C_LIGHT, 1.0f);
        draw_img(c, img, iw, ih, x0 + S(8) + bw, y0 + S(8) + bw, bs - 2 * bw, (float)S(4));
        stbi_image_free(img);
    } else {     /* no badge: a tile in the accent colour, a star for an unlock, else an "i" */
        rrect(c, x0 + S(8), y0 + S(8), x0 + S(8) + bs, y0 + S(8) + bs, (float)S(6), op_accent, 1.0f);
        int k = bs / 14 > 0 ? bs / 14 : 1;
        bitmap(c, op_accent == 0xffd84a ? PX_STAR : PX_INFO, 9, x0 + S(8) + (bs - 9 * k) / 2, y0 + S(8) + (bs - 9 * k) / 2, k, 0x12181f);
    }
    tx = x0 + S(8) + bs + S(12);
    float maxw = (float)(x1 - S(14) - tx);
    ov_text(c, &F_MED, op_l1, (float)tx, (float)(y0 + S(26)), (float)S(17), op_accent, maxw);
    ov_text(c, &F_REG, op_l2, (float)tx, (float)(y0 + S(52)), (float)S(20), C_LIGHT, maxw);
}
static void ov_draw_level(canvas *c) {   /* the pill's own picture: c is exactly the pill */
    int x0 = 0, y0 = 0, x1 = c->w, y1 = c->h, cy = (y0 + y1) / 2;
    ov_card(c, x0, y0, x1, y1);
    int k = S(2) < 2 ? 2 : S(2);
    const char *const *ic = ov_kind ? IC_SUN : ov_pct <= 0 ? PX_MUTE : IC_VOL;
    bitmap(c, ic, 12, x0 + S(14), cy - 6 * k, k, !ov_kind && ov_pct <= 0 ? C_REDL : C_LIGHT);
    char t[8]; snprintf(t, sizeof t, "%d%%", ov_pct);
    float tw = text_w_raw(&F_MED, t, (float)S(19), 8);
    ov_text_raw(c, &F_MED, t, (float)(x1 - S(14)) - tw, (float)(y0 + S(28)), (float)S(19), C_CYAN, tw + 2);
    int bx0 = x0 + S(14) + 12 * k + S(12), bx1 = x1 - S(14) - (int)ceilf(text_w_raw(&F_MED, "100%", (float)S(19), 8)) - S(10);
    float seg = (bx1 - bx0) / 10.0f; int gap = S(3) < 2 ? 2 : S(3);
    for (int i = 0; i < 10; i++) {
        int sx = bx0 + (int)(i * seg), ex = bx0 + (int)((i + 1) * seg) - gap;
        fill(c, sx, cy - S(8), ex, cy + S(8), i < (ov_pct + 5) / 10 ? C_CYAN : C_LINE, 1.0f);
    }
}
static void ov_draw_fps(canvas *c) {   /* the counter's own picture: c is exactly its card */
    ov_card(c, 0, 0, c->w, c->h);
    /* the game's own rate when it draws 3D and runs slower than the emulator (a heavy scene: the DS's frames come
     * every other one); the emulator's, which is also the 2D games' */
    char t[40];
    if (of_game >= 0 && of_val - of_game >= 15)
        snprintf(t, sizeof t, "%d.%d FPS  emu %d", of_game / 10, of_game % 10, (of_val + 5) / 10);
    else snprintf(t, sizeof t, "%d.%d FPS", of_val / 10, of_val % 10);
    ov_text_raw(c, &F_MED, t, (float)S(12), (float)S(23), (float)S(17), C_CYAN, (float)(c->w - S(20)));
    if (of_ff) {
        char f[16]; if (of_ff == 99) snprintf(f, sizeof f, ">> Max"); else snprintf(f, sizeof f, ">> %dx", of_ff);
        float fw = text_w_raw(&F_MED, f, (float)S(17), 16);
        ov_text_raw(c, &F_MED, f, (float)(c->w - S(12)) - fw, (float)S(23), (float)S(17), C_LIGHT, fw + 2);
    }
}
void bmenu_fps(int fps_x10, int ff) { of_val = fps_x10; of_ff = ff; }
void bmenu_fps_game(int fps_x10) { of_game = fps_x10; }
static pthread_mutex_t own_mu = PTHREAD_MUTEX_INITIALIZER;   /* the frontend's pop-up, waiting for its turn */
static char own_l1[128], own_l2[160]; static int own_ms;
void bmenu_popup(const char *line1, const char *line2, int ms) {
    pthread_mutex_lock(&own_mu);
    snprintf(own_l1, sizeof own_l1, "%s", line1); snprintf(own_l2, sizeof own_l2, "%s", line2); own_ms = ms;
    pthread_mutex_unlock(&own_mu);
}
static int own_take(void) {   /* the frontend's pop-up into the pop-up card's lines, if one is waiting */
    int ms = 0;
    pthread_mutex_lock(&own_mu);
    if (own_ms > 0) {
        snprintf(op_l1, sizeof op_l1, "%s", own_l1); snprintf(op_l2, sizeof op_l2, "%s", own_l2);
        op_badge[0] = 0; op_accent = C_CYAN; ms = own_ms; own_ms = 0;
    }
    pthread_mutex_unlock(&own_mu);
    return ms;
}
/* the keys' level, from bananad (a file written in the last 2 s, newer than the last one seen) */
static void ov_osd(long long t) {
    if (t < osd_check) return;
    osd_check = t + 100;
    struct stat st;
    if (stat("/run/banana/osd", &st)) return;
    long long mt = (long long)st.st_mtim.tv_sec * 1000 + st.st_mtim.tv_nsec / 1000000;
    if (mt == osd_mt) return;
    osd_mt = mt;
    if (time(0) - st.st_mtim.tv_sec > 2) return;
    FILE *f = fopen("/run/banana/osd", "r");
    if (!f) return;
    char what[32]; int pct;
    if (fscanf(f, "%31s %d", what, &pct) == 2 && pct >= 0) {
        ov_kind = !strcmp(what, "brightness");
        ov_pct = pct > 100 ? 100 : pct;
        if (!ov_on) ov_from = t;
        ov_on = 1; ov_until = t + 1500;
    }
    fclose(f);
}
/* blended over the frame, slid up by off rows */
static void ov_blit(const ovpic *o, uint32_t *px, int pitch, int fh, int off) {
    for (int y = 0; y < o->h; y++) {
        int dy = o->y + y - off;
        if (dy < 0 || dy >= fh) continue;
        uint32_t *d = px + (size_t)dy * pitch + o->x;
        const uint32_t *s = o->rgb + (size_t)y * o->w;
        const uint8_t *a = o->a + (size_t)y * o->w;
        for (int x = 0; x < o->w; x++) {
            int k = a[x];
            if (!k) continue;
            if (k == 255) { d[x] = s[x]; continue; }
            uint32_t q = d[x], n = s[x];
            uint32_t r = (((n >> 16) & 255) * k + ((q >> 16) & 255) * (255 - k)) / 255;
            uint32_t g = (((n >> 8) & 255) * k + ((q >> 8) & 255) * (255 - k)) / 255;
            uint32_t b = ((n & 255) * k + (q & 255) * (255 - k)) / 255;
            d[x] = r << 16 | g << 8 | b;
        }
    }
}
/* how far a strip is slid up (rows): in over OV_SLIDE_MS from `from`, out over the last OV_SLIDE_MS before `until` */
static int ov_slide(long long t, long long from, long long until, int rows) {
    long long in = t - from, out = until - t, m = in < out ? in : out;
    if (m >= OV_SLIDE_MS) return 0;
    if (m < 0) m = 0;
    float e = (float)m / OV_SLIDE_MS; e = 1 - (1 - e) * (1 - e);
    return (int)((1 - e) * rows + 0.5f);
}
/* the rows bmenu_overlay can draw into (the strip; the FPS counter and the pill sit inside it) */
int bmenu_overlay_rows(int w, int h) {
    int strip = (int)lroundf(72 * (w / 640.0f));
    return strip > h ? h : strip;
}
/* px NULL: nothing drawn, only whether something would be (the pop-ups' state moves on as with a picture) */
int bmenu_overlay(uint32_t *px, int pitch, int w, int h) {
    int drew = 0;
    long long t = now_ms();
    float sc = w / 640.0f;
    int strip = (int)lroundf(72 * sc);
    if (strip > h) strip = h;
    if (!fonts_ready()) return 0;
    if (of_val >= 0) {   /* the FPS counter, under the pop-ups and the pill */
        if (of_val != of_built || of_ff != of_built_ff || w != of_for_w || of_game != of_built_game) {
            canvas probe = { 0, w, strip, sc }, *c = &probe;
            int wide = of_game >= 0 && of_val - of_game >= 15;   /* "30.0 FPS  emu 60" */
            if (!ov_make(&OF, of_ff ? S(210) + (wide ? S(70) : 0) : wide ? S(188) : S(118), S(34), S(6), S(6), sc, ov_draw_fps)) of_val = -1;
            of_built = of_val; of_built_ff = of_ff; of_for_w = w; of_built_game = of_game;
        }
        if (of_val >= 0) { if (px) ov_blit(&OF, px, pitch, h, 0); drew = 1; }
    }
    if (w != ov_for_w) { ov_for_w = w; ov_built_pct = -2; if (op_on && !ov_make(&OP, w, strip, 0, 0, sc, ov_draw_popup)) op_on = 0; }
    ov_osd(t);
    if (ov_on && t >= ov_until) ov_on = 0;
    if (op_on && t >= op_until) op_on = 0;
    if (!op_on) {
        int ms = own_take();
        if (ms > 0 && ov_make(&OP, w, strip, 0, 0, sc, ov_draw_popup)) { op_on = 1; op_from = t; op_until = t + ms; }
    }
    if (!op_on) {
        int ms;
        if (ra_popup_take(op_l1, sizeof op_l1, op_l2, sizeof op_l2, op_badge, sizeof op_badge, &op_accent, &ms) &&
            ov_make(&OP, w, strip, 0, 0, sc, ov_draw_popup)) { op_on = 1; op_from = t; op_until = t + ms; }
    }
    if (ov_on) {   /* the pill over everything, as in ROCKNIXDS */
        if (ov_pct != ov_built_pct || ov_kind != ov_built_kind) {
            canvas probe = { 0, w, strip, sc }, *c = &probe;
            int pw = S(310), ph = S(42);
            if (!ov_make(&OV, pw, ph, (w - pw) / 2, S(4), sc, ov_draw_level)) { ov_on = 0; return drew; }
            ov_built_pct = ov_pct; ov_built_kind = ov_kind;
        }
        if (px) ov_blit(&OV, px, pitch, h, ov_slide(t, ov_from, ov_until, OV.y + OV.h));
        return 1;
    }
    if (op_on) { if (px) ov_blit(&OP, px, pitch, h, ov_slide(t, op_from, op_until, strip)); drew = 1; }
    return drew;
}

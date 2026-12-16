// menu_ask_test.c: Ask in the in-game menu (BananaOS's banana-ask, docs/ASK.md there). The menu with a host of its own
// and a stand-in banana-ask (a shell script that answers and writes down what it was asked): no Y pill without
// banana-ask; with it, Y between Hotkeys and Select, a preset question with the game's screens and a new conversation,
// the seconds while it waits, the answer in pages, More, a typed reply that carries on the conversation, and B back
// through the pages. Pictures of each page go to $MENU_ASK_OUT (default /tmp/menu-ask) as PNGs.
// Builds src/menu.c into the test (its functions are static). Fonts: $BANANA_RNDS_FONTS (BananaLinux's
// ui/assets/rnds/fonts), else /usr/share/banana/rnds/fonts; exits 77 (skipped) without them.
#include "menu.c"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_ASSERT(x)
#include "third_party/stb_image_write.h"

// ra.c, as stubs
int ra_progress(unsigned* unlocked, unsigned* total) { *unlocked = *total = 0; return 0; }
int ra_recent(ra_recent_t* out, int max) { (void)out; (void)max; return 0; }
int ra_popup_take(char* l1, int n1, char* l2, int n2, char* badge, int nb, uint32_t* accent, int* ms)
{
    (void)l1; (void)n1; (void)l2; (void)n2; (void)badge; (void)nb; (void)accent; (void)ms; return 0;
}

static int fails;
static void check(int ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static const char* outdir;
static char workdir[256];
static uint32_t panel[2][2][640 * 480];   // two buffers a panel
static uint32_t shown[2][640 * 480];
static int h_canvas(void* c, int p, uint32_t** px, int* pitch, int* w, int* h)
{
    (void)c; static int k[2]; k[p] ^= 1;
    *px = panel[p][k[p]]; *pitch = 640 * 4; *w = 640; *h = 480; return k[p];
}
static void h_show(void* c, int p, int k) { (void)c; memcpy(shown[p], panel[p][k], sizeof shown[p]); }
static int h_grab_top(void* c, uint32_t* dst, int pitch, int w, int h)
{
    (void)c;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) ((uint32_t*)((char*)dst + (size_t)y * pitch))[x] = (x / 32 + y / 32) % 2 ? 0x3060a0 : 0x80c040;
    return 1;
}
static void h_state_file(void* c, int slot, char* out, int n) { (void)c; snprintf(out, (size_t)n, "%s/slot%d.mst", workdir, slot); }
static int h_hotkey(void* c, int i, const char** keys, const char** what) { (void)c; if (i) return 0; *keys = "F + R"; *what = "Save state"; return 1; }
static int shots_taken;
static int h_ask_shot(void* c, const char* path)
{
    (void)c; shots_taken++;
    static uint8_t rgb[256 * 384 * 3];
    for (int i = 0; i < 256 * 384; i++) { rgb[i * 3] = (uint8_t)i; rgb[i * 3 + 1] = 0x80; rgb[i * 3 + 2] = 0x40; }
    return stbi_write_png(path, 256, 384, 3, rgb, 256 * 3) ? 0 : -1;
}
static void h_log(void* c, const char* line) { (void)c; fputs(line, stderr); }

// the script: events, waits and checks, run by the host's poll
static int step;
static long long wait_until;
static void save(const char* name)
{
    char p[512]; snprintf(p, sizeof p, "%s/%s.png", outdir, name);
    static uint8_t rgb[640 * 480 * 3];
    for (int i = 0; i < 640 * 480; i++) { uint32_t v = shown[1][i]; rgb[i * 3] = v >> 16; rgb[i * 3 + 1] = v >> 8; rgb[i * 3 + 2] = v; }
    stbi_write_png(p, 640, 480, 3, rgb, 640 * 3);
}
static char* slurp(const char* p)
{
    static char b[8192]; b[0] = 0;
    FILE* f = fopen(p, "rb"); if (!f) return b;
    size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f); return b;
}
static int ask_now(void) { pthread_mutex_lock(&ask_mu); int s = ask_state; pthread_mutex_unlock(&ask_mu); return s; }
static int key_ev(bmenu_ev* e, int k) { e->kind = BM_EV_KEY; e->key = k; e->down = 1; return 1; }
static int tap_ev(bmenu_ev* e, rect r) { e->kind = BM_EV_TOUCH; e->x = (r.x0 + r.x1) / 2; e->y = (r.y0 + r.y1) / 2; return 1; }
static int key_of(char ch) { for (int k = 0; k < 40; k++) if (ASK_KEYS[k / 10][k % 10] == ch) return k; return 41; }

static int h_poll(void* c, bmenu_ev* e)
{
    (void)c;
    if (wait_until && now_ms() < wait_until) return 0;
    wait_until = 0;
    // (one event a call, after the page it follows was drawn: redraw runs between polls)
    if (dirty_bot || dirty_top) return 0;
    char p[512];
    switch (step++) {
    case 0:
        save("ask-main");
        check(ask_on == 1, "banana-ask's check says Ask can be used");
        check(R_ASKP.x1 > R_ASKP.x0, "the main page has the Y Ask pill");
        check(R_KEYS.x1 <= R_ASKP.x0 && R_ASKP.x1 <= R_FOOT_R.x0, "Ask's pill is between Hotkeys and Select");
        return key_ev(e, BM_Y);
    case 1:
        save("ask-start");
        check(scr == SC_ASK, "Y opens Ask's start page");
        return key_ev(e, BM_A);   // "Where do I go next?"
    case 2:
        save("ask-asking");
        check(scr == SC_ASKANS && ask_now() == 1, "a preset is asked, the page waits for it");
        wait_until = now_ms() + 1500; return 0;
    case 3:
        if (ask_now() == 1) { step--; wait_until = now_ms() + 100; return 0; }
        save("ask-answer");
        check(ask_now() == 2, "the answer came");
        check(ask_rows > ask_per, "a long answer is more than a screen");
        snprintf(p, sizeof p, "%s/args-1.txt", workdir);
        { const char* a = slurp(p);
          check(strstr(a, "--new") && strstr(a, "--png") && strstr(a, "--game\nAsk Quest\n") && strstr(a, "--system\nNintendo DS\n"),
                "the first question: a new conversation, the game's screens, its name and system");
          check(strstr(a, "Where should I go next?") != 0, "the preset's question went"); }
        check(shots_taken == 1, "the screens were taken for it");
        snprintf(p, sizeof p, "%s/conv/shot.png", workdir);
        check(access(p, F_OK) != 0, "the picture was deleted after the question");
        return key_ev(e, BM_DOWN);
    case 4: {
        // down a screen; then a drag on the text (it follows the finger), and a tap on it lifted without moving (a screen)
        static int sub, before;
        int x = (R_ANS.x0 + R_ANS.x1) / 2, y = R_ANS.y0 + 60;
        switch (sub++) {
        case 0:
            save("ask-answer-2");
            check(ask_rows > ask_per && ask_top > 0, "down shows the answer's next screen");
            before = ask_top;
            step--; e->kind = BM_EV_TOUCH; e->x = x; e->y = y; return 1;
        case 1: step--; e->kind = BM_EV_MOVE; e->x = x; e->y = y + 4; return 1;   // (a wobble: no scroll yet)
        case 2:
            check(ask_top == before, "a few pixels' wobble doesn't scroll");
            step--; e->kind = BM_EV_MOVE; e->x = x; e->y = y + 140; return 1;
        case 3: step--; e->kind = BM_EV_UP; e->x = x; e->y = y + 140; return 1;
        case 4:
            check(ask_top < before && ask_top == (before - 5 > 0 ? before - 5 : 0), "a drag down moves the text down as far as the finger went");
            save("ask-dragged");
            before = ask_top;
            step--; e->kind = BM_EV_TOUCH; e->x = x; e->y = R_ANS.y1 - 40; return 1;
        case 5: step--; e->kind = BM_EV_UP; e->x = x; e->y = R_ANS.y1 - 40; return 1;
        default:
            check(ask_top > before, "a tap on the text's lower half, lifted without a drag, turns a screen");
            return key_ev(e, BM_X);   // More
        }
    }
    case 5:
        if (ask_now() == 1) { step--; wait_until = now_ms() + 100; return 0; }
        snprintf(p, sizeof p, "%s/args-2.txt", workdir);
        { const char* a = slurp(p);
          check(!strstr(a, "--new") && strstr(a, "Tell me more"), "More follows on from the answer"); }
        return key_ev(e, BM_A);   // Reply
    case 6:
        check(scr == SC_ASKKEY && ask_follow, "Reply opens the keyboard for a follow-up");
        return tap_ev(e, R_KEY[key_of('a')]);
    case 7: return tap_ev(e, R_KEY[key_of('n')]);
    case 8: return tap_ev(e, R_KEY[key_of('d')]);
    case 9: return tap_ev(e, R_KEY[key_of('?')]);
    case 10:
        save("ask-keys");
        check(!strcmp(ask_text, "And?"), "taps type the reply, the first letter upper case");
        return key_ev(e, BM_START);   // START asks
    case 11:
        if (ask_now() == 1) { step--; wait_until = now_ms() + 100; return 0; }
        snprintf(p, sizeof p, "%s/args-3.txt", workdir);
        { const char* a = slurp(p);
          check(!strstr(a, "--new") && strstr(a, "\nAnd?\n"), "the typed reply carries on the conversation"); }
        save("ask-moves");
        check(R_PY.x1 > R_PY.x0, "the answer has a Y Pin pill");
        return key_ev(e, BM_Y);   // Pin
    case 12: {
        check(npins == 1 && !strcmp(PINS[0].title, "Where do I go next? And?"), "Y pinned it, named after the conversation and the reply");
        check(npins == 1 && strstr(PINS[0].text, "Ice Ball: 236+[FP]") != 0, "the pin holds the answer as it came");
        snprintf(p, sizeof p, "%s/ask/Nintendo DS/Ask Quest (USA)", workdir);
        check(!strcmp(pin_dir, p), "pins in <data>/ask/Nintendo DS/<the game's file without its extension>");
        mline m; const char* l = "Slide: 4+[LP]+[BP]+[BK]";
        check(parse_move(l, (int)strlen(l), &m) && m.n == 7 && m.part[0].kind == 'd' && m.part[1].kind == 't' && m.part[2].kind == 'b' && !strcmp(m.name, "Slide"), "a move's line read: a direction, buttons");
        l = "Tip: you need 2 keys to open the gate in the castle";
        check(!parse_move(l, (int)strlen(l), &m), "a sentence with a number is not a move");
        l = "- Aoi Hana (3-hit rush): 214+P, three times in a row";   // (a KOF '98 answer's own shorthand, unbracketed)
        check(parse_move(l, (int)strlen(l), &m) && !strcmp(m.name, "Aoi Hana (3-hit rush)") && m.n == 6 && m.part[2].kind == 'd' &&
              m.part[4].kind == 'b' && !strcmp(m.part[4].text, "P") && m.part[5].kind == 't', "a button without brackets after a plus, words after it");
        {   // inputs inside a sentence (an Andy Bogard answer's notes), only in an answer with move rows
            mpart ip[64]; const char* q = "- Genei Shiranui is an air move, about 214+[B] or [D] while jumping.";
            int np = inline_moves(q, (int)strlen(q), 1, ip, 64), d = 0, b = 0;
            for (int j = 0; j < np; j++) { d += ip[j].kind == 'd'; b += ip[j].kind == 'b'; }
            check(np > 0 && d == 3 && b == 2, "a motion and buttons inside a sentence");
            q = "- Kuuha Dan might use 2146 instead of 214.";
            np = inline_moves(q, (int)strlen(q), 1, ip, 64); d = 0;
            for (int j = 0; j < np; j++) d += ip[j].kind == 'd';
            check(d == 7, "two motions inside a sentence");
            check(!inline_moves(q, (int)strlen(q), 0, ip, 64), "an answer with no move rows: numbers stay numbers");
            q = "Beat 12 enemies in the 3rd stage, 360 times over.";
            check(!inline_moves(q, (int)strlen(q), 1, ip, 64), "two digits alone, 3rd, 360: no input");
        }
        l = "Dodge: A+B";
        check(parse_move(l, (int)strlen(l), &m) && m.n == 3 && m.part[0].kind == 'b' && m.part[2].kind == 'b', "A+B: both buttons");
        return key_ev(e, BM_B);
    }
    case 13:
        check(scr == SC_ASK && ask_nrows() == ASK_ROWS, "B: the start page, with Pinned answers and The last answer");
        save("ask-start-last");
        return tap_ev(e, R_AROW[7]);   // Pinned answers
    case 14:
        save("ask-pins");
        check(scr == SC_ASKPINS, "Pinned answers lists the game's pins");
        return key_ev(e, BM_A);
    case 15:
        save("ask-pin");
        check(scr == SC_ASKPIN && ask_pin == 0, "A opens the pin, from the card (no banana-ask run)");
        return key_ev(e, BM_Y);   // Unpin
    case 16:
        snprintf(p, sizeof p, "%s/ask/Nintendo DS/Ask Quest (USA)", workdir);
        { int left = 0; DIR* d = opendir(p); struct dirent* de; while (d && (de = readdir(d))) if (strstr(de->d_name, ".txt")) left++; if (d) closedir(d);
          check(npins == 0 && left == 0 && scr == SC_ASK, "Y unpinned it: the file gone, back on the start page"); }
        return key_ev(e, BM_B);
    case 17:
        check(scr == SC_MAIN, "B from the start page: the main page");
        return key_ev(e, BM_START);
    default:
        return 0;
    }
}

int main(void)
{
    const char* dir = getenv("BANANA_RNDS_FONTS");
    if (!dir || !*dir) dir = "/usr/share/banana/rnds/fonts";
    char med[512], reg[512];
    snprintf(med, sizeof med, "%s/PixelifySans-Medium.ttf", dir);
    snprintf(reg, sizeof reg, "%s/PixelifySans-Regular.ttf", dir);
    if (access(med, R_OK) || access(reg, R_OK)) { printf("skip: no fonts in %s\n", dir); return 77; }
    setenv("BANANADS_MENU_FONT", med, 1);
    setenv("BANANA_LANGUAGE", "en", 1);
    setenv("BANANA_LANG_DIR", "/nonexistent", 1);
    outdir = getenv("MENU_ASK_OUT"); if (!outdir || !*outdir) outdir = "/tmp/menu-ask";
    mkdir(outdir, 0755);
    snprintf(workdir, sizeof workdir, "%s/work", outdir);
    mkdir(workdir, 0755);

    // the stand-in banana-ask: "check" says yes; "ask" writes its arguments down, one a line, and answers at length
    char fake[512], conv[512];
    snprintf(fake, sizeof fake, "%s/banana-ask", workdir);
    snprintf(conv, sizeof conv, "%s/conv", workdir);
    FILE* f = fopen(fake, "w");
    fprintf(f, "#!/bin/sh\n"
               "[ \"$1\" = check ] && { echo 'ok anthropic test-model screenshot=on'; exit 0; }\n"
               "n=$(( $(ls '%s'/args-*.txt 2>/dev/null | wc -l) + 1 ))\n"
               "for a in \"$@\"; do printf '%%s\\n' \"$a\"; done > '%s'/args-$n.txt\n"
               "sleep 1\n"
               "echo 'Head north out of the village, past the windmill, and cross the old stone bridge over the river.'\n"
               "echo 'Ice Ball: 236+[FP]'; echo 'Slide: 4+[LP]+[BP]+[BK]'; echo 'Charge: 4 (hold), 6+[P]'; echo 'Dash: 66'\n"
               "echo '- Genei Shiranui is an air move, about 214+[B] or [D] while jumping, a long line that has to wrap.'\n"
               "echo\n"
               "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14; do echo \"Step $i: keep going along the road until something happens.\"; done\n"
               "echo 'Sites: example.com'\n", workdir, workdir);
    fclose(f);
    chmod(fake, 0755);
    char rm[600]; snprintf(rm, sizeof rm, "rm -f '%s'/args-*.txt", workdir);
    if (system(rm)) {}
    setenv("BANANADS_ASK_DIR", conv, 1);
    char settings[600]; snprintf(settings, sizeof settings, "%s/settings.conf", workdir);
    setenv("BANANA_SETTINGS", settings, 1);   // (the pins beside it: <work>/ask/...)
    char rmp[700]; snprintf(rmp, sizeof rmp, "rm -rf '%s/ask'", workdir);
    if (system(rmp)) {}

    // without banana-ask: no Ask
    setenv("BANANADS_ASK", "/nonexistent/banana-ask", 1);
    bmenu_host h = {0};
    h.rom = "/roms/nds/Ask Quest (USA).nds";
    h.canvas = h_canvas; h.show = h_show; h.grab_top = h_grab_top; h.poll = h_poll; h.state_file = h_state_file;
    h.hotkey = h_hotkey; h.log = h_log; h.ask_shot = h_ask_shot;
    bmenu_init(&h);
    ask_check();
    check(ask_on == 0, "no banana-ask: no Ask");
    ask_on = -1;
    setenv("BANANADS_ASK", fake, 1);

    step = 0;
    check(bmenu_run(0) == 1, "the menu ran");
    check(step >= 18, "the whole script ran");
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}

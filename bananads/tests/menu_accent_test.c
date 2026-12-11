// menu_accent_test.c: the in-game menu and its pop-ups in BananaOS's accent colour (Settings > Accent colour, Text on
// accent, and a user theme's own shade). Before, they were banana yellow whatever the player had picked: a blue accent
// left BananaDS's selected tiles and its volume pill yellow while the rest of the handheld was blue.
// Builds src/menu.c into the test (its functions are static); writes its settings.conf and theme files under
// $TMPDIR (or /tmp).
#include "menu.c"

// ra.c, as stubs
int ra_progress(unsigned* unlocked, unsigned* total) { *unlocked = *total = 0; return 0; }
int ra_recent(ra_recent_t* out, int max) { (void)out; (void)max; return 0; }
int ra_popup_take(char* l1, int n1, char* l2, int n2, char* badge, int nb, uint32_t* accent, int* ms)
{
    (void)l1; (void)n1; (void)l2; (void)n2; (void)badge; (void)nb; (void)accent; (void)ms; return 0;
}

static int fails;
static void check(int ok, const char* what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static char dir[256], conf[300];
static void write_file(const char* path, const char* text) { FILE* f = fopen(path, "w"); fputs(text, f); fclose(f); }
// the menu's colours as a fresh start has them, then settings.conf (and themes) read again
static void load(const char* settings)
{
    ac_base = 0xf0b429; ac_light = 0xffe68a; ac_on = 0x17161c; ac_onsub = 0x3a2e14; ac_barlow = 0xc9921f;
    if (settings) write_file(conf, settings); else remove(conf);
    accent_load();
}
// the selected row's plate, drawn: the colour in its middle
static uint32_t plate(void)
{
    static uint32_t px[640 * 120];
    canvas c = { px, 640, 120, 1.0f };
    memset(px, 0, sizeof px);
    rect r;
    level_row(&c, 20, 20, 620, 74, 1, IC_SUN, "Brightness", 50, &r);
    return px[(20 + 37) * 640 + 30] & 0xffffff;
}

int main(void)
{
    const char* t = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/menu-accent-%d", t && *t ? t : "/tmp", (int)getpid());
    mkdir(dir, 0755);
    char themes[300]; snprintf(themes, sizeof themes, "%s/themes", dir); mkdir(themes, 0755);
    snprintf(conf, sizeof conf, "%s/settings.conf", dir);
    setenv("BANANA_SETTINGS", conf, 1);

    load(0);
    check(ac_base == 0xf0b429 && plate() == 0xf0b429, "no settings.conf: banana yellow, as before");
    check(ac_on == 0x17161c && ac_onsub == 0x3a2e14 && ac_light == 0xffe68a, "no settings.conf: the yellow's own shades");

    load("theme = dark\naccent = yellow\naccent_text = auto\n");
    check(ac_base == 0xf0b429 && ac_onsub == 0x3a2e14 && ac_barlow == 0xc9921f, "yellow picked: exactly the yellow as before");

    load("theme = dark\naccent = blue\naccent_text = auto\n");
    check(ac_base == 0x4a9fe0 && plate() == 0x4a9fe0, "blue picked: the selected plate is Banana's blue");
    check(ac_light == 0xb7e1ff, "blue picked: the accent text is the blue's light shade");
    check(ac_on == 0x17161c, "blue, Text on accent auto: dark text (it reads better on that blue)");
    check(ac_onsub != ac_on && contrast(ac_onsub, ac_base) >= 4.5f, "blue: the plate's second line reads");

    load("theme = dark\naccent = blue\naccent_text = light\n");
    check(ac_on == 0xffffff, "Text on accent light: white text on the plate");

    // a user theme with its own accent, in the comments and nesting banana-ui's themes have
    char p[400]; snprintf(p, sizeof p, "%s/ocean.json", themes);
    write_file(p, "{\n  // Ocean: a user theme\n  \"name\": \"Ocean\",\n  /* its palette */\n  \"base\": \"dark\",\n"
                  "  \"accent\": \"#3cc6e8\",\n  \"colors\": { \"ink\": \"#e0f4ff\", \"list\": [1, \"#123\", { \"x\": 2 }] }\n}\n");
    load("theme = user:ocean\naccent = blue\n");
    check(ac_base == 0x3cc6e8 && plate() == 0x3cc6e8, "a user theme's own accent (Ocean's #3cc6e8)");
    check(ac_light == cmix(0x3cc6e8, 0xffffff, 0.6f), "its light shade worked out as banana-ui does");

    write_file(p, "{ \"base\": \"dark\", \"accents\": { \"green\": \"#30d158\", \"blue\": \"#0a84ff\" } }\n");
    load("theme = user:ocean\naccent = blue\n");
    check(ac_base == 0x0a84ff, "a theme's own shade of the picked accent (accents.blue)");
    load("theme = user:ocean\naccent = red\n");
    check(ac_base == 0xe8574d, "an accent the theme has no shade of: Banana's own");

    write_file(p, "{ \"accent\": { \"base\": \"#ff00aa\", \"light\": \"#ffccee\" } }\n");
    load("theme = user:ocean\naccent = yellow\n");
    check(ac_base == 0xff00aa && ac_light == 0xffccee, "accent.base and accent.light");

    load("theme = user:missing\naccent = purple\n");
    check(ac_base == 0xa07ae6, "a theme that isn't there: the picked accent");

    char rm[400]; snprintf(rm, sizeof rm, "rm -rf '%s'", dir);
    if (system(rm)) {}
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}

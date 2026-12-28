// The menu: Pocket Native's, with this game's settings. FN (or the left stick's
// button and ZR) opens it and the game stands still meanwhile. The settings are
// the environment's names, kept in <save folder>/settings.txt; one saved there
// goes before one the start script gives. The font is Pocket Native's too,
// menu.font next to image.bin (M PLUS, OFL).
#include "runtime.h"
#include "screen.h"
#include "panel.h"
#include <dirent.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { W = 640, H = 480, X0 = 120, Y0 = 16, X1 = 520, Y1 = 464, ROW = 19, SEEN = 17, BIG = 0, SMALL = 1 };
enum { PANEL = 0x0d1420, EDGE = 0x286ed2, HEADER = 0x12284c, HIGHLIGHT = 0x18407c, TEXT = 0xe6eef8, DIM = 0x8298b6, ACCENT = 0x5aaaff, WARNING = 0xffc45a, LINE = 0x203048 };
enum { K_UP = 544, K_DOWN, K_LEFT, K_RIGHT, K_A = 305, K_B = 304, K_X = 307, K_L3 = 317, K_ZR = 313, K_FN = 708, K_HOME = 316, K_PAUSE = 119 };

// --- settings ---

typedef struct { const char *name, *label, *help; const char *values[6], *shown[6]; bool restart; } Setting;   // the first value is the usual one
static char smaller[2][16], sizes[3][16] = {"Full", "85 %", "70 %"};   // of the screen there is, see screen_fit
static const Setting settings[] = {
    {"DYNRES", "Resolution", "Rendering resolution. Auto lowers it when needed.", {"auto", "1", smaller[0], smaller[1]}, {"Auto", sizes[0], sizes[1], sizes[2]}, false},
    {"TALL", "Aspect ratio", "Fill uses the whole screen.", {"full", "1"}, {"Fill", "16:9"}, true},
    {"FRAME_CAP", "Frame cap", "Limits the frame rate. Lower saves battery.", {"60", "50", "40", "30"}, {"60 fps", "50 fps", "40 fps", "30 fps"}, false},
    {"INTERPOLATE", "Frame interpolation", "Smoother motion. Adds slight input lag.", {"0", "1"}, {"Off", "On"}, false},
    {"STEPS_MOST", "Frame skip", "Skips frames to maintain game speed.", {"4", "6"}, {"Off", "On"}, false},
    {"TEX_MAX", "Textures", "Texture quality. Lower uses less memory.", {"1024", "512", "256"}, {"High", "Medium", "Low"}, true},
    {"SHADOWS", "Shadows", "Shadow quality.", {"2", "1", "0"}, {"High", "Low", "Off"}, false},
    {"LIGHTS_EVERY", "Lighting", "Lighting quality.", {"4", "2", "1", "8"}, {"Medium", "High", "Ultra", "Low"}, false},
    {"SPOTS", "Dynamic lights", "Light from karts, sparks and headlights.", {"1", "0"}, {"On", "Off"}, false},
    {"GLOW", "Bloom", "Glow around bright lights.", {"1", "0"}, {"On", "Off"}, false},
    {"REFLECTIONS", "Reflections", "Reflection resolution.", {"1", "0.5", "0.25", "0"}, {"Full", "Half", "Quarter", "Off"}, false},
    {"SHINE", "Reflection strength", "Brightness of reflections.", {"1", "0.5"}, {"100 %", "50 %"}, false},
    {"PARTICLES", "Particles", "Track effects such as snow and confetti. Applies from the next race.", {"0", "1"}, {"Off", "On"}, false},
    {"BACKGROUND", "Crowd", "Spectators and Lakitu.", {"1", "0"}, {"On", "Off"}, false},
    {"KART_EVERY", "Distant kart AI", "Update rate of distant computer karts.", {"2", "1", "3"}, {"Medium", "High", "Low"}, false},
    {"RACERS", "Racers", "Number of karts. Fewer improves performance. Applies from the next race.", {"12", "10", "8", "6", "4"}, {"12", "10", "8", "6", "4"}, false},
    {"VOLUME", "Volume", "Game volume.", {"100", "80", "60", "40", "20", "0"}, {"100 %", "80 %", "60 %", "40 %", "20 %", "Off"}, false},
    {"SHOW_FPS", "Show FPS", "Shows the frame rate in the bottom right.", {"0", "1"}, {"Off", "On"}, false},
#ifdef __ANDROID__
    {"SHOW_TEMPERATURE", "Show temperature", "Shows the battery temperature in the bottom right.", {"0", "1"}, {"Off", "On"}, false},
#else
    {"SHOW_TEMPERATURE", "Show temperature", "Shows the temperature in the bottom right.", {"0", "1"}, {"Off", "On"}, false},
#endif
    {"SHOW_BATTERY", "Show battery", "Shows the battery level in the bottom left.", {"0", "1"}, {"Off", "On"}, false},
    {"SHOW_CLOCK", "Show clock", "Shows the time in the bottom left.", {"0", "1"}, {"Off", "On"}, false},
    // only with two screens, see buttons_at
#ifdef __ANDROID__
    {"BOTTOM", "Bottom screen", "Shows the GamePad screen.", {"0", "1"}, {"Off", "GamePad"}, true},
#else
    {"BOTTOM", "Bottom screen", "Shows the GamePad screen. Lowers performance slightly.", {"0", "3"}, {"Off", "GamePad"}, true},
#endif
    {"STRETCH", "Fill the display", "Stretches the GamePad screen to fill its display.", {"0", "1"}, {"Off", "Bottom screen"}, false},
    {"SCREENS_SWAPPED", "Layout", "Swapped shows the game on the bottom screen.", {"0", "1"}, {"Standard", "Swapped"}, true},
};
enum { SETTINGS = sizeof settings / sizeof *settings, FOR_TWO = 3 };
static int buttons_at = SETTINGS - FOR_TWO;    // the last row, which leads to the buttons
static char file[600]; static int chosen[SETTINGS]; static bool kept[SETTINGS];   // kept: in the file
static void apply(int i) { if (setenv(settings[i].name, settings[i].values[chosen[i]], 1)) perror("setenv"); }
static void settings_save(void) {
    char part[610]; snprintf(part, sizeof part, "%s.new", file);
    FILE *f = fopen(part, "w");
    if (!f) { perror(part); return; }
    for (int i = 0; i < SETTINGS; i++) if (kept[i]) fprintf(f, "%s=%s\n", settings[i].name, settings[i].values[chosen[i]]);
    for (int i = 0; i < PAD_KEYS; i++) { const char *word, *key; if (pad_word(i, &word, &key)) fprintf(f, "KEY_%s=%s\n", word, key); }
    if (fclose(f) || rename(part, file)) perror(file);
}
// SCALE and TALL for the screen there is, never above its own size, and the smaller sizes in its shape. On 640x480
// that is SCALE=0.5 TALL=1.33333 with 85 and 70 %, which the RG DS was measured with. Bigger screens go down to 640 across.
//   SCREEN_SIZE=<width>x<height>   stands in for the real one, for tests
static u32 screen_width, screen_height;        // 0: not known
static float full_tall = 4.f / 3;
static void screen_fit(void) {                 // before the settings are read
    const char *stands = getenv("SCREEN_SIZE"), *own = getenv("SCALE"); float step[3] = {1, 0.85f, 0.7f}; char s[32];
    if (!(stands ? sscanf(stands, "%ux%u", &screen_width, &screen_height) == 2 : getenv("PANEL") && panel_look(&screen_width, &screen_height)) || !screen_width || !screen_height) screen_width = screen_height = 0;
    if (screen_width) {
        float scale = fminf((float)screen_width / 1280, (float)screen_height / 720);
        full_tall = fmaxf((float)screen_height * 16 / ((float)screen_width * 9), 1);
        if (own && atof(own) > 0 && atof(own) < scale) scale = (float)atof(own);
        snprintf(s, sizeof s, "%.5g", scale); setenv("SCALE", s, 1);
        step[2] = fmaxf(fminf(0.5f / scale, 0.7f), 0.35f); step[1] = (1 + step[2]) / 2;
        snprintf(s, sizeof s, "%.3g,%.3g", step[1], step[2]); setenv("SMALLER", s, 1);
    } else if (getenv("PANEL") && !own) setenv("SCALE", "0.5", 1);
    for (int i = 0; i < 2; i++) snprintf(smaller[i], sizeof *smaller, "%.3g", step[i + 1]);
}
static void screen_shape(void) {               // after, as they say whether it has bars
    const char *v = getenv("TALL"); char s[32];
    // 1.33333 is what full was called before
    if (v ? !strcmp(v, "full") || !strcmp(v, "1.33333") : screen_width || getenv("PANEL")) { snprintf(s, sizeof s, "%.5f", full_tall); setenv("TALL", s, 1); }
    if (!screen_width) { if (getenv("PANEL")) fprintf(stderr, "screen: size not known, taken as 640x480\n"); return; }
    const float scale = (float)atof(getenv("SCALE")), tall = getenv("TALL") ? (float)atof(getenv("TALL")) : 1;
    for (int i = 0; i < 3; i++) {
        const float step = i ? (float)atof(smaller[i - 1]) : 1;
        snprintf(sizes[i], sizeof *sizes, "%ux%u", (u32)((float)(u32)(1280 * scale + 0.5f) * step + 0.5f), (u32)((float)(u32)(720 * scale * tall + 0.5f) * step + 0.5f));
    }
    fprintf(stderr, "screen: %ux%u, pictures of %s, %s or %s\n", screen_width, screen_height, sizes[0], sizes[1], sizes[2]);
}

// --- drawing ---

typedef struct { u16 x, y, w, h; s16 left, top; u16 advance; } Glyph;
static struct { u32 count, *codes; Glyph *glyphs; int ascent; } faces[2]; static u8 *atlas; static u32 atlas_width;
static u32 below[W * H], canvas[W * H];
static u16 half(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static void font_load(const char *image) {
    char path[600]; const char *slash = strrchr(image, '/');
    snprintf(path, sizeof path, "%.*smenu.font", slash ? (int)(slash + 1 - image) : 0, image);
    FILE *f = fopen(path, "rb"); long size = 0;
    if (f) { fseek(f, 0, SEEK_END); size = ftell(f); rewind(f); }
    u8 *d = size > 10 ? malloc((size_t)size) : NULL;
    if (!d || fread(d, 1, (size_t)size, f) != (size_t)size || memcmp(d, "PNF1", 4)) { fprintf(stderr, "menu: no font %s\n", path); free(d); if (f) fclose(f); return; }
    fclose(f);
    const u32 width = half(d + 4), height = half(d + 6), count = half(d + 8); const u8 *p = d + 10, *end = d + size;
    for (u32 k = 0; k < count && p + 8 <= end; k++) {
        const u32 n = half(p + 6); if (k < 2) faces[k].ascent = half(p + 4); p += 8;
        if (p + n * 18 > end) return;
        u32 *codes = malloc(n * 4); Glyph *g = malloc(n * sizeof *g);
        for (u32 i = 0; i < n; i++, p += 18) { memcpy(&codes[i], p, 4); g[i] = (Glyph){half(p + 4), half(p + 6), half(p + 8), half(p + 10), (s16)half(p + 12), (s16)half(p + 14), half(p + 16)}; }
        if (k < 2) { faces[k].count = n; faces[k].codes = codes; faces[k].glyphs = g; }
    }
    if (p + width * height <= end) { atlas = (u8 *)(uintptr_t)p; atlas_width = width; }
}
static void fill(int x0, int y0, int x1, int y1, u32 color) {
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) canvas[y * W + x] = 255u << 24 | (color & 255) << 16 | (color & 0xff00) | color >> 16;
}
static void outline(int x0, int y0, int x1, int y1, int by, u32 color) { fill(x0, y0, x1, y0 + by, color); fill(x0, y1 - by, x1, y1, color); fill(x0, y0, x0 + by, y1, color); fill(x1 - by, y0, x1, y1, color); }
static u32 letter(const char **s) {            // UTF-8, up to three bytes
    const u8 *p = (const u8 *)*s; u32 c = *p++;
    if (c >= 0xe0 && p[0] && p[1]) { c = (c & 15) << 12 | (p[0] & 63u) << 6 | (p[1] & 63u); p += 2; } else if (c >= 0xc0 && p[0]) c = (c & 31) << 6 | (*p++ & 63u);
    *s = (const char *)p; return c;
}
static const Glyph *glyph(int face, u32 code) { for (u32 i = 0; i < faces[face].count; i++) if (faces[face].codes[i] == code) return &faces[face].glyphs[i]; return NULL; }
static int measure(int face, const char *s) { int w = 0; while (*s) { const Glyph *g = glyph(face, letter(&s)); if (g) w += g->advance; } return w; }
static void text_on(u32 *to, int width, int height, int face, const char *s, int x, int y, u32 color) {
    const u32 rgb = (color & 255) << 16 | (color & 0xff00) | color >> 16;
    y += faces[face].ascent;                   // from the top of the text to its foot
    while (*s && atlas) {
        const Glyph *g = glyph(face, letter(&s)); if (!g) continue;
        for (int v = 0; v < g->h; v++) for (int u = 0; u < g->w; u++) {
            const int px = x + g->left + u, py = y + g->top + v; if (px < 0 || py < 0 || px >= width || py >= height) continue;
            const u32 a = atlas[(u32)(g->y + v) * atlas_width + (u32)(g->x + u)], was = to[py * width + px]; u32 now = (255 * a + (was >> 24) * (255 - a)) / 255 << 24;
            for (int k = 0; k < 24; k += 8) now |= ((rgb >> k & 255) * a + (was >> k & 255) * (255 - a)) / 255 << k;
            to[py * width + px] = now;
        }
        x += g->advance;
    }
}
static void text(int face, const char *s, int x, int y, u32 color, bool right) { text_on(canvas, W, H, face, s, right ? x - measure(face, s) : x, y, color); }

// --- pages ---

enum { RESUME, TO_SAVE, TO_LOAD, TO_SETTINGS, RESTART, QUIT, MAIN_ROWS };
enum { SAVE = MAIN_ROWS, LOAD, SLOTS = 3 };    // pages, besides the first and the settings
static bool open_now, in_settings, in_buttons, asks, sure; static int cursor, slots;   // slots: SAVE or LOAD while that page is open
static char slot_file[SLOTS][640], slot_says[SLOTS][40], notice[120]; static bool slot_good[SLOTS];
static char **start_words;
static const char *const main_rows[] = {"Resume", "Save state", "Load state", "Settings", "Restart", "Quit"};
static const char *const main_help[] = {"Return to the game.", "Save to a slot.", "Load from a slot.", "Graphics, game and audio settings.", "Restart the game.", "Quit the game."};
static void draw(void);
static void card_wait(void) {                  // for a state that is still being written
    strcpy(notice, "Finishing the last save..."); draw();
    const char *bad = state_settle(); snprintf(notice, sizeof notice, "%s", bad ? bad : "");
}
static void slots_look(void) {                 // what each slot holds
    card_wait();
    for (int i = 0; i < SLOTS; i++) {
        struct stat st; const char *why = state_problem(slot_file[i]);
        slot_good[i] = !why; snprintf(slot_says[i], sizeof slot_says[i], "%s", why ? why : "");
        if (!why && !stat(slot_file[i], &st)) { struct tm t; localtime_r(&st.st_mtime, &t); strftime(slot_says[i], sizeof slot_says[i], "%b %e, %H:%M", &t); }
    }
}
static const char *slot_help(void) {
    if (*notice) return notice;
    if (sure) return slots == SAVE ? "The existing save state will be overwritten." : "Unsaved progress will be lost, including newer records.";
    return slots == SAVE ? "Save states only work with this version of MK8 Redux." : "Restarts the game and loads the save state.";
}
static int rows_now(void) { return in_buttons ? PAD_KEYS + 1 : in_settings ? buttons_at + 1 : slots ? SLOTS : MAIN_ROWS; }
static const char *settings_help(void) {
    if (in_buttons) return cursor == PAD_KEYS ? "Restore the default mapping." : asks ? "Press a button or move a stick. B or FN cancels." : "Menu buttons can't be changed.";
    return cursor == buttons_at ? "Button mapping." : settings[cursor].help;
}
static void draw(void) {
    memcpy(canvas, below, sizeof canvas);
    fill(X0, Y0, X1, Y1, PANEL); fill(X0 + 2, Y0 + 2, X1 - 2, Y0 + 30, HEADER); outline(X0, Y0, X1, Y1, 2, EDGE);
    text(BIG, in_buttons ? "Controls" : in_settings ? "Settings" : slots ? main_rows[slots == SAVE ? TO_SAVE : TO_LOAD] : "MK8 Redux", X0 + 14, Y0 + 7, TEXT, false);
    text(SMALL, "Paused", X1 - 14, Y0 + 9, DIM, true);
    const int rows = rows_now();
    const int first = in_settings && !in_buttons && cursor >= SEEN ? cursor - SEEN + 1 : 0, end = in_settings && !in_buttons && rows > first + SEEN ? first + SEEN : rows;
    if (end - first < rows) fill(X1 - 7, Y0 + 44 + first * SEEN * ROW / rows, X1 - 4, Y0 + 44 + end * SEEN * ROW / rows, EDGE);   // where in the list
    for (int i = first; i < end; i++) {
        const int y = Y0 + (in_buttons ? 38 : 44) + (i - first) * ROW; const bool on = i == cursor;
        if (on) fill(X0 + 8, y, X1 - 8, y + ROW, HIGHLIGHT);
        if (slots) {
            char name[16]; snprintf(name, sizeof name, "Slot %d", i + 1);
            const bool ask = on && sure;
            text(BIG, ask ? slots == SAVE ? "Overwrite?" : "Load?" : name, X0 + 22, y, ask ? WARNING : slots == LOAD && !slot_good[i] ? DIM : TEXT, false);
            text(ask ? SMALL : BIG, ask ? "A  confirm" : slot_says[i], X1 - 18, ask ? y + 2 : y, ask ? WARNING : slot_good[i] ? ACCENT : DIM, true); continue;
        }
        if (on && sure) { text(BIG, i == QUIT ? "Quit? Race progress is lost" : "Restart? Race progress is lost", X0 + 22, y, WARNING, false); text(SMALL, "A  confirm", X1 - 18, y + 2, WARNING, true); continue; }
        if (in_buttons) {
            const char *key = NULL, *of = i < PAD_KEYS ? pad_shown(i, &key) : "Reset to defaults"; const bool wait = on && asks;
            char ask[60]; snprintf(ask, sizeof ask, "Press a button: %s", of);
            text(BIG, wait ? ask : of, X0 + 22, y, wait ? WARNING : TEXT, false);
            if (key && !wait) text(BIG, key, X1 - 18, y, on ? TEXT : ACCENT, true);
            continue;
        }
        if (in_settings && i == buttons_at) { text(BIG, "Controls", X0 + 22, y, TEXT, false); text(BIG, "→", X1 - 18, y, ACCENT, true); continue; }
        text(BIG, in_settings ? settings[i].label : main_rows[i], X0 + 22, y, TEXT, false);
        if (in_settings) text(BIG, settings[i].shown[chosen[i]], X1 - 18, y, on ? TEXT : ACCENT, true);
        else if (i == TO_SETTINGS || i == TO_SAVE || i == TO_LOAD) text(BIG, "→", X1 - 18, y, ACCENT, true);
    }
    const int top = Y1 - 66;
    fill(X0 + 10, top, X1 - 10, top + 1, LINE);
    char help[240]; snprintf(help, sizeof help, "%s%s", in_settings ? settings_help() : *notice || slots ? slot_help() : main_help[cursor], in_settings && !in_buttons && cursor < buttons_at && settings[cursor].restart ? " Requires a restart." : "");
    char *line = help;
    for (int n = 0; n < 2 && *line; n++) {     // two lines, broken between words
        char *cut = line + strlen(line), was = 0;
        while (measure(SMALL, line) > X1 - X0 - 28) { if (was) *cut = was; do cut--; while (cut > line && *cut != ' '); if (cut == line) break; was = ' '; *cut = 0; }
        text(SMALL, line, X0 + 14, top + 6 + n * 16, DIM, false);
        line = was ? cut + 1 : cut;
    }
    fill(X0 + 10, Y1 - 27, X1 - 10, Y1 - 26, LINE);
    text(SMALL, in_buttons ? "A  Change    X  Clear    B  Back" : "A  Select    B  Back", X0 + 14, Y1 - 21, DIM, false);
    if (in_settings) text(SMALL, "Left/Right  Change", X1 - 14, Y1 - 21, DIM, true);
    screen_picture(canvas, W, H);
}
const u32 *prepare_picture(u32 done, u32 all) {
    if (!atlas) return NULL;
    char says[40]; snprintf(says, sizeof says, "%u %%", all ? done * 100 / all : 100);
    for (u32 i = 0; i < W * H; i++) canvas[i] = 255u << 24;
    fill(X0, 170, X1, 310, HEADER); outline(X0, 170, X1, 310, 2, EDGE);
    text(BIG, "Preparing shaders", X0 + 20, 186, TEXT, false); text(BIG, says, X1 - 20, 186, ACCENT, true);
    fill(X0 + 20, 222, X1 - 20, 234, LINE); fill(X0 + 20, 222, X0 + 20 + (int)((u64)(X1 - X0 - 40) * done / (all ? all : 1)), 234, ACCENT);
    text(SMALL, "This only happens on first launch and after", X0 + 20, 250, DIM, false);
    text(SMALL, "updates. It reduces stutter in races.", X0 + 20, 270, DIM, false);
    return canvas;
}
static bool menu_open(void) {
    if (!atlas) return false;
    if (!world_stop()) { fprintf(stderr, "menu: the game didn't stop\n"); return false; }
    u32 w, h, *p = screen_grab(&w, &h);
    if (!p) { world_go(); return false; }
    const u32 tall = W * h / w < H ? W * h / w : H, from = (H - tall) / 2;
    for (u32 y = 0; y < H; y++) for (u32 x = 0; x < W; x++) {   // the game's last picture, darker
        const u32 c = y < from || y >= from + tall ? 0 : p[(y - from) * h / tall * w + x * w / W];
        below[y * W + x] = 255u << 24 | ((c >> 16 & 255) * 105 / 255) << 16 | ((c >> 8 & 255) * 105 / 255) << 8 | (c & 255) * 105 / 255;
    }
    free(p);
    open_now = true; in_settings = in_buttons = asks = sure = false; cursor = slots = 0; *notice = 0;
    draw();
    return true;
}
static void menu_close(void) { open_now = false; world_go(); }
static void change(int by) {
    int n = 0; while (n < 6 && settings[cursor].values[n]) n++;
    chosen[cursor] = (chosen[cursor] + by + n) % n; kept[cursor] = true;
    settings_save();
    if (settings[cursor].restart) return;
    apply(cursor); native_settings(); sound_settings(); screen_settings();
}
// a row of the buttons' page. The next one pressed goes there; with left and right also B, which cancels, and none.
static void button_use(u32 code) {
    if (asks) { if (code == K_B || pad_bind(cursor, code)) asks = false; if (asks || code == K_B) return; }
    else if (cursor == PAD_KEYS) { if (code != K_A) return; pad_defaults(); }
    else if (code == K_A) { asks = true; return; }
    else if (code == K_X) pad_clear(cursor);
    else if (code == K_LEFT || code == K_RIGHT) pad_step(cursor, code == K_LEFT ? -1 : 1);
    else return;
    settings_save();
}
static void restart(void) {
    card_wait();
    // What the file holds was put in the environment, which the new one inherits.
    execv("/proc/self/exe", start_words); perror("menu: restart"); exit(1);
}
static void slot_use(void) {
    if (slots == LOAD) {
        if (!slot_good[cursor]) return;
        if (!sure) { sure = true; return; }
        setenv("LOAD_STATE", slot_file[cursor], 1); restart();
    }
    if (!sure && strcmp(slot_says[cursor], "Empty")) { sure = true; return; }
    sure = false; strcpy(notice, "Saving..."); draw();
    const char *why = state_save(slot_file[cursor]);
    snprintf(slot_says[cursor], sizeof slot_says[cursor], "%s", why ? "Not saved" : "Just now"); slot_good[cursor] = !why;
    snprintf(notice, sizeof notice, "%s", why ? why : "Saved. Writing to the SD card, don't power off yet.");
}
bool menu_key(u32 code, bool down) {
    static bool l3, zr;
    if (code == K_PAUSE) { if (down && !open_now) menu_open(); return true; }   // the app went to the background
    if (code == K_L3) l3 = down;
    if (code == K_ZR) zr = down;
    if (!open_now) return down && (code == K_FN || code == K_HOME || (l3 && zr)) && menu_open();
    if (!down) return true;
    const int rows = rows_now();
    *notice = 0;
    if (asks && (code == K_FN || code == K_HOME)) asks = false;
    else if (asks) button_use(code);
    else if (code == K_UP || code == K_DOWN) { cursor = (cursor + (code == K_UP ? rows - 1 : 1)) % rows; sure = false; }
    else if (code == K_FN || code == K_HOME) { menu_close(); return true; }
    else if (code == K_B) { if (sure) sure = false; else if (in_buttons) { in_buttons = false; cursor = buttons_at; } else if (in_settings) { in_settings = false; cursor = TO_SETTINGS; } else if (slots) { cursor = slots == SAVE ? TO_SAVE : TO_LOAD; slots = 0; } else { menu_close(); return true; } }
    else if (in_buttons) button_use(code);
    else if (in_settings && cursor == buttons_at) { if (code != K_A && code != K_RIGHT) return true; in_buttons = true; cursor = 0; }
    else if (in_settings) { if (code == K_LEFT) change(-1); else if (code == K_RIGHT || code == K_A) change(1); else return true; }
    else if (code != K_A) return true;
    else if (slots) slot_use();
    else if (cursor == TO_SAVE || cursor == TO_LOAD) { slots = cursor == TO_SAVE ? SAVE : LOAD; cursor = 0; slots_look(); }
    else if (cursor == RESUME) { menu_close(); return true; }
    else if (cursor == TO_SETTINGS) { in_settings = true; cursor = 0; }
    else if (!sure) sure = true;
    else if (cursor == QUIT) { card_wait(); fprintf(stderr, "menu: quit\n"); _exit(0); }
    else restart();
    draw();
    return true;
}

// --- the bottom corners ---

// As Pocket Native has them (Status in menu.rs): the frame rate and the temperature at the right, the battery and the
// time at the left, for a screen of 640x480.
#ifdef __ANDROID__
int app_battery(void);                         // android/app.c: a thousand times the percentage plus tenths of a degree, or -1
#endif
static int number_in(const char *path) { FILE *f = fopen(path, "r"); int n = -1; if (f) { if (fscanf(f, "%d", &n) != 1) n = -1; fclose(f); } return n; }
static int battery_level(void) {
#ifdef __ANDROID__
    const int b = app_battery(); return b < 0 ? -1 : b / 1000;
#endif
    static char path[300]; static bool looked;
    if (!looked) {                             // named another way on some handhelds
        looked = true; DIR *d = opendir("/sys/class/power_supply");
        for (struct dirent *e; d && !*path && (e = readdir(d));) {
            char s[16] = ""; snprintf(path, sizeof path, "/sys/class/power_supply/%.200s/type", e->d_name);
            FILE *f = fopen(path, "r"); if (f) { if (fscanf(f, "%15s", s) != 1) *s = 0; fclose(f); }
            if (strcmp(s, "Battery")) *path = 0; else snprintf(path, sizeof path, "/sys/class/power_supply/%.200s/capacity", e->d_name);
        }
        if (d) closedir(d);
    }
    return *path ? number_in(path) : -1;
}
static int temperature(void) {                 // the chip's; apps on Android only get the battery's
#ifdef __ANDROID__
    const int b = app_battery(); return b < 0 ? -1 : b % 1000 / 10;
#endif
    const int n = number_in("/sys/class/thermal/thermal_zone0/temp"); return n < 0 ? -1 : n / 1000;
}
enum { SW = 320, SH = 24, BACKING = 160 };
// White on see-through black; the colors are already multiplied by how much is seen.
static void status_text(u32 *to, u32 width, const char *s, int x, u32 color) { text_on(to, (int)width, SH, BIG, s, x, 3, color); }
static void status_box(u32 *to, u32 width, float x0, float y0, float x1, float y1, u32 color) {
    const u32 c = 255u << 24 | (color & 255) << 16 | (color & 0xff00) | color >> 16;
    for (u32 y = (u32)y0; y < SH && (float)y < y1; y++) for (u32 x = (u32)x0; x < width && (float)x < x1; x++) to[y * width + x] = c;
}
static void *status(void *unused) {
    (void)unused; extern u32 screen_frames(void), screen_between(void), game_steps;
    static u32 pixels[2][2][SW * SH]; char was_said[2][64] = {"", ""}; u32 turn[2] = {0, 0};
    double since = lag_clock();
    for (u32 was = screen_frames(), made = screen_between(), steps = game_steps;;) {
        usleep(1000000);
        const double now = lag_clock(), s = (now - since) / 1000; since = now;
        const u32 f = screen_frames(), m = screen_between(), g = game_steps;
        const int fps = (int)((f - was) / s + 0.5), all = (int)((f - was + m - made) / s + 0.5), speed = (int)((g - steps) / s / 0.5994 + 0.5);
        was = f; made = m; steps = g;
        if (open_now) continue;
        char said[2][64] = {"", ""}; int level = -1;
        if (setting_on("SHOW_FPS")) {
            char *p = said[0] + sprintf(said[0], setting_on("INTERPOLATE") ? "%d/%d fps" : "%d fps", fps, all);
            if (speed < 97 || speed > 103) sprintf(p, " · %d%%", speed);
        }
        const int warm = setting_on("SHOW_TEMPERATURE") ? temperature() : -1;
        if (warm >= 0) sprintf(said[0] + strlen(said[0]), "%s%d°C", *said[0] ? " · " : "", warm);
        if (setting_on("SHOW_BATTERY") && (level = battery_level()) >= 0) sprintf(said[1], "%d%%", level);
        if (setting_on("SHOW_CLOCK")) {
            const time_t t = time(NULL); struct tm at; localtime_r(&t, &at);
            sprintf(said[1] + strlen(said[1]), "%s%d:%02d %s", *said[1] ? "   " : "", (at.tm_hour + 11) % 12 + 1, at.tm_min, at.tm_hour < 12 ? "AM" : "PM");
        }
        for (int i = 0; i < 2; i++) {
            if (!strcmp(said[i], was_said[i])) continue;
            strcpy(was_said[i], said[i]);
            if (!*said[i]) { screen_corner(i, NULL, 0, 0); continue; }
            u32 *to = pixels[i][turn[i] ^= 1]; const int x = level >= 0 && i ? 36 : 6;
            const u32 width = (u32)(x + measure(BIG, said[i]) + 6) < SW ? (u32)(x + measure(BIG, said[i]) + 6) : SW;
            for (u32 k = 0; k < width * SH; k++) to[k] = (u32)BACKING << 24;
            if (x > 6) {
                const u32 c = level <= 15 ? WARNING : TEXT;
                status_box(to, width, 6, 7, 28, 18, c);
                for (u32 y = 9; y < 16; y++) for (u32 k = 8; k < 26; k++) to[y * width + k] = (u32)BACKING << 24;
                status_box(to, width, 28, 10, 30, 14, c); status_box(to, width, 9, 10, 9 + 16.f * (float)(level > 100 ? 100 : level) / 100, 15, c);
            }
            status_text(to, width, said[i], x, TEXT);
            screen_corner(i, to, width, SH);
        }
    }
    return NULL;
}

void settings_load(const char *image, const char *save) {
    font_load(image);
    snprintf(file, sizeof file, "%s/settings.txt", save);
    for (int i = 0; i < SLOTS; i++) snprintf(slot_file[i], sizeof slot_file[i], "%s/slot%d.state", save, i + 1);
    screen_fit(); if (panel_two || getenv("BOTTOM")) buttons_at = SETTINGS;
#ifdef __ANDROID__
    if (buttons_at == SETTINGS) buttons_at = SETTINGS - 2;   // Android fits the picture, and the screens stay as they are
#endif
    // the cap's name when there were only 60 and 30
    if (getenv("HALF_RATE") && !getenv("FRAME_CAP")) setenv("FRAME_CAP", setting_on("HALF_RATE") ? "30" : "60", 1);
    for (int i = 0; i < SETTINGS; i++) {       // what the start script says, else the usual
        const char *v = getenv(settings[i].name);
        for (int k = 0; v && k < 6 && settings[i].values[k]; k++) if (!strcmp(v, settings[i].values[k])) chosen[i] = k;
    }
    FILE *f = fopen(file, "r");
    for (char line[200]; f && fgets(line, sizeof line, f);) {
        char *value = strchr(line, '='); if (!value) continue;
        *value++ = 0; value[strcspn(value, "\r\n")] = 0;
        const char *name = line;
        if (!strncmp(name, "KEY_", 4)) { pad_load(name + 4, value); continue; }
        if (!strcmp(name, "HALF_RATE")) { name = "FRAME_CAP"; value = strcmp(value, "0") ? "30" : "60"; }   // saved by an older version
        if (!strcmp(name, "TALL") && !strcmp(value, "1.33333")) value = "full";
        for (int i = 0; i < SETTINGS; i++) if (!strcmp(name, settings[i].name))
            for (int k = 0; k < 6 && settings[i].values[k]; k++) if (!strcmp(value, settings[i].values[k])) { chosen[i] = k; kept[i] = true; apply(i); }
    }
    if (f) fclose(f);
    screen_shape();
    pthread_t t; if (atlas && !pthread_create(&t, NULL, status, NULL)) pthread_detach(t);
}
void menu_words(char **argv) { start_words = argv; }

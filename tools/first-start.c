// first-start <program...>: gets the player's own Mario Kart 8 ready on the handheld, with a bar, then becomes the
// program. When everything is there already it does so at once. play.sh starts the game through it, in its folder.
// The look, the words and the battery rule are Pocket Native's (manage.rs, menu.rs), the screen and the buttons the game's.
// What it makes is all in game/: content, written.bin and image.bin by mk8-redux, and spirv.pack beside it by makeshaders.
// It can be stopped at any point and goes on from there. The player's own file is only read.
//   first-start -pc <game>   the same on a PC, without a screen: writes how far it is to stdout. TOOLS=<folder> has the
//                            PC's mk8-redux and makeshaders. The current folder is the handheld's
//   PICTURES=<folder>        for tests: each new screen goes there as a .ppm instead of to the panel
//   POWER=<folder>           for tests, stands in for /sys/class/power_supply
#define _GNU_SOURCE
#include "../runtime/panel.c"
#include "../runtime/pad.c"
#include <dirent.h>
#include <ftw.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

// --- the calls into the other programs: all that is known here of them ---

static const char *tools;                      // the PC's, or NULL for those in the folder
static const char *tool(const char *name) { static char path[2][PATH_MAX]; static int n; char *p = path[n ^= 1]; snprintf(p, PATH_MAX, "%s/%s", tools ? tools : "engine", name); return p; }
#define LIST(archive)  {tool("mk8-redux"), "list", archive, NULL}
#define SETUP(game)    {tool("mk8-redux"), "setup", game, "game", NULL}
#define SHADERS        {tool("makeshaders"), tools ? "-small" : "-progress", "-progress", "engine/spirv.list", "game/image.bin", "game/content", "shaders/spirv.pack", NULL}
enum { SHADER_ROOM = 900 };                    // MB that spirv.pack and the driver's cache take

// --- drawing, as in menu.c ---

enum { W = 640, H = 480, BIG = 0, SMALL = 1 };
enum { BACK = 0x0d1420, HEADER = 0x12284c, TEXT = 0xe6eef8, DIM = 0x8298b6, WARNING = 0xffc45a, LINE = 0x203048 };
typedef struct { u16 x, y, w, h; s16 left, top; u16 advance; } Glyph;
static struct { u32 count, *codes; Glyph *glyphs; int ascent; } faces[2]; static const u8 *atlas; static u32 atlas_width;
static u32 canvas[W * H], shown[W * H];
static Panel screen; static u8 *pixels[2]; static bool on_panel; static const char *pictures;
static u16 half(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static void font_load(void) {
    FILE *f = fopen("engine/menu.font", "rb"); long size = 0;
    if (f) { fseek(f, 0, SEEK_END); size = ftell(f); rewind(f); }
    u8 *d = size > 10 ? malloc((size_t)size) : NULL;
    if (!d || fread(d, 1, (size_t)size, f) != (size_t)size || memcmp(d, "PNF1", 4)) { fprintf(stderr, "first start: no font engine/menu.font\n"); free(d); if (f) fclose(f); return; }
    fclose(f);
    const u32 width = half(d + 4), height = half(d + 6), count = half(d + 8); const u8 *p = d + 10, *end = d + size;
    for (u32 k = 0; k < count && p + 8 <= end; k++) {
        const u32 n = half(p + 6); if (k < 2) faces[k].ascent = half(p + 4); p += 8;
        if (p + n * 18 > end) return;
        u32 *codes = malloc(n * 4); Glyph *g = malloc(n * sizeof *g);
        for (u32 i = 0; i < n; i++, p += 18) { memcpy(&codes[i], p, 4); g[i] = (Glyph){half(p + 4), half(p + 6), half(p + 8), half(p + 10), (s16)half(p + 12), (s16)half(p + 14), half(p + 16)}; }
        if (k < 2) { faces[k].count = n; faces[k].codes = codes; faces[k].glyphs = g; }
    }
    if (p + width * height <= end) { atlas = p; atlas_width = width; }
}
static u32 rgb(u32 c) { return 255u << 24 | (c & 255) << 16 | (c & 0xff00) | c >> 16; }
static void fill(int x0, int y0, int x1, int y1, u32 color) { for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) canvas[y * W + x] = rgb(color); }
static u32 letter(const char **s) {            // UTF-8, up to three bytes
    const u8 *p = (const u8 *)*s; u32 c = *p++;
    if (c >= 0xe0 && p[0] && p[1]) { c = (c & 15) << 12 | (p[0] & 63u) << 6 | (p[1] & 63u); p += 2; } else if (c >= 0xc0 && p[0]) c = (c & 31) << 6 | (*p++ & 63u);
    *s = (const char *)p; return c;
}
static const Glyph *glyph(int face, u32 code) { for (u32 i = 0; i < faces[face].count; i++) if (faces[face].codes[i] == code) return &faces[face].glyphs[i]; return NULL; }
static int measure(int face, const char *s) { int w = 0; while (*s) { const Glyph *g = glyph(face, letter(&s)); if (g) w += g->advance; } return w; }
static void text(int face, const char *s, int x, int y, u32 color) {
    const u32 c = rgb(color);
    y += faces[face].ascent;
    while (*s && atlas) {
        const Glyph *g = glyph(face, letter(&s)); if (!g) continue;
        for (int v = 0; v < g->h; v++) for (int u = 0; u < g->w; u++) {
            const int px = x + g->left + u, py = y + g->top + v; if (px < 0 || py < 0 || px >= W || py >= H) continue;
            const u32 a = atlas[(u32)(g->y + v) * atlas_width + (u32)(g->x + u)], was = canvas[py * W + px]; u32 now = 255u << 24;
            for (int k = 0; k < 24; k += 8) now |= ((c >> k & 255) * a + (was >> k & 255) * (255 - a)) / 255 << k;
            canvas[py * W + px] = now;
        }
        x += g->advance;
    }
}
static void middle(int face, const char *s, int y, u32 color) { text(face, s, (W - measure(face, s)) / 2, y, color); }
// The canvas as large as fits, turned to how the panel is mounted.
static void to_panel(u8 *to) {
    const u32 wide = screen.turn & 1 ? screen.height : screen.width, tall = screen.turn & 1 ? screen.width : screen.height;
    const u32 w = wide * H < tall * W ? wide : tall * W / H, h = w * H / W, left = (wide - w) / 2, top = (tall - h) / 2;
    for (u32 py = 0; py < screen.height; py++) {
        u32 *row = (u32 *)(void *)(to + py * screen.pitch);
        for (u32 px = 0; px < screen.width; px++) {
            const u32 x = screen.turn == 0 ? px : screen.turn == 1 ? py : screen.turn == 2 ? wide - 1 - px : wide - 1 - py;
            const u32 y = screen.turn == 0 ? py : screen.turn == 1 ? tall - 1 - px : screen.turn == 2 ? tall - 1 - py : px;
            row[px] = x < left || y < top || x >= left + w || y >= top + h ? rgb(BACK) : canvas[(y - top) * H / h * W + (x - left) * W / w];
        }
    }
}
static void present(void) {
    static bool any;
    if (any && !memcmp(canvas, shown, sizeof canvas)) return;
    any = true; memcpy(shown, canvas, sizeof canvas);
    if (pictures) {
        static int n; char path[PATH_MAX]; snprintf(path, sizeof path, "%s/%03d.ppm", pictures, n++);
        FILE *f = fopen(path, "wb"); if (!f) return;
        fprintf(f, "P6\n%d %d\n255\n", W, H);
        for (int i = 0; i < W * H; i++) fwrite(&canvas[i], 1, 3, f);
        fclose(f);
    }
    if (!on_panel) return;
    static int next;
    panel_settle(); to_panel(pixels[next]); panel_show(next); next ^= 1;
}
static void screen_open(void) {
    font_load();
    if (pictures || tools) return;
    if (!panel_open(&screen)) return;
    for (int i = 0; i < 2; i++) {
        if (screen.fd[i] < 0) { pixels[i] = screen.at[i] = malloc(screen.size); continue; }
        struct drm_mode_map_dumb m = {.handle = handles[i]};
        void *p = ask(DRM_IOCTL_MODE_MAP_DUMB, &m) ? mmap(NULL, screen.size, PROT_READ | PROT_WRITE, MAP_SHARED, card, (off_t)m.offset) : MAP_FAILED;
        if (p == MAP_FAILED) { fail("can't draw on the screen"); return; }
        pixels[i] = p;
    }
    on_panel = true;
}
static void page(void) { fill(0, 0, W, H, BACK); fill(0, 0, W, 44, HEADER); text(BIG, "MK8 Redux", 20, 10, TEXT); }

// --- the buttons; pad.c calls these ---

enum { PAD_A = 305, PAD_B = 304, PAD_X = 307 };
static u32 pressed; static pid_t child;
bool menu_key(u32 code, bool down) { if (down) __atomic_store_n(&pressed, code, __ATOMIC_RELAXED); return true; }
static void child_end(void) { const pid_t c = __atomic_load_n(&child, __ATOMIC_RELAXED); if (c > 0) kill(-c, SIGKILL); }
const char *state_settle(void) { child_end(); return NULL; }   // FN and Start end this too
static u32 key_take(void) { return __atomic_exchange_n(&pressed, 0, __ATOMIC_RELAXED); }
static void keys_start(void) { float unused[4]; if (!tools) pad_read(unused); }

// --- small things ---

static bool there(const char *path) { return !access(path, F_OK); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static const char *base(const char *path) { const char *s = strrchr(path, '/'); return s ? s + 1 : path; }
// The battery's percentage while nothing charges it, or 100.
static int draining(void) {
    const char *dir = getenv("POWER") ? getenv("POWER") : "/sys/class/power_supply"; char path[PATH_MAX], what[64]; int left = 100;
    DIR *d = opendir(dir); if (!d) return left;
    for (struct dirent *e; (e = readdir(d));) {
        if (*e->d_name == '.') continue;
        snprintf(path, sizeof path, "%s/%s/type", dir, e->d_name); if (!starts(file_read(path, what, sizeof what), "Battery")) continue;
        snprintf(path, sizeof path, "%s/%s/status", dir, e->d_name); if (!starts(file_read(path, what, sizeof what), "Discharging")) break;
        snprintf(path, sizeof path, "%s/%s/capacity", dir, e->d_name); if (*file_read(path, what, sizeof what)) left = atoi(what);
        break;
    }
    closedir(d);
    return left;
}
enum { STARTS = 20, STOPS = 8 };
// What the programs in the folder are, from the package's list of sums: made anew when they changed.
static void stamp(char *out, size_t room, const char *a, const char *b) {
    static char all[1 << 15]; size_t n = 0; *out = 0;
    file_read("engine/engine.sha256", all, sizeof all);
    for (char *line = strtok(all, "\n"); line; line = strtok(NULL, "\n")) if (strlen(line) > 66 && (!strcmp(line + 66, a) || !strcmp(line + 66, b))) n += (size_t)snprintf(out + n, n < room ? room - n : 0, "%.16s", line);
}
static bool made(const char *what, const char *a, const char *b) {
    char is[80], was[80], path[64]; stamp(is, sizeof is, a, b); snprintf(path, sizeof path, "game/%s.from", what);
    return there(path) && !strcmp(is, file_read(path, was, sizeof was));
}
static void made_note(const char *what, const char *a, const char *b) {
    char is[80], path[64], part[70]; stamp(is, sizeof is, a, b); snprintf(path, sizeof path, "game/%s.from", what); snprintf(part, sizeof part, "%s.part", path);
    FILE *f = fopen(part, "w"); if (!f) { perror(part); return; }
    fputs(is, f); fflush(f); fsync(fileno(f)); fclose(f);
    if (rename(part, path)) perror(path);
}
static bool code_there(void) { return there("game/image.bin") && there("game/written.bin") && there("game/content") && made("code", "mk8-redux", ""); }
// A PC's come without the list. Those of a list that didn't change stay.
static bool shaders_there(void) { return !there("engine/spirv.list") || (there("shaders/spirv.pack") && made("shaders", "makeshaders", "spirv.list")); }

// --- how far it is ---

static struct { int number; const char *name, *unit; u64 done, all; double from; u64 then; } step;
static void step_begin(int number, const char *name, const char *unit) {
    if (step.name == name) return;
    step.number = number; step.name = name; step.unit = unit; step.done = step.all = step.then = 0; step.from = 0;
    if (tools) { printf("== %s\n", name); fflush(stdout); }
}
static void step_count(u64 done, u64 all) {
    if (tools && (done != step.done || all != step.all)) { printf("%s %llu of %llu\n", step.name, (unsigned long long)done, (unsigned long long)all); fflush(stdout); }
    step.done = done; step.all = all;
    if (!step.from && done) { step.from = now(); step.then = done; }
}
static void step_draw(void) {
    char line[100], under[100]; const double since = now() - step.from; const float part = step.all ? (float)step.done / (float)step.all : 0;
    if (step.all && step.unit) snprintf(line, sizeof line, "%s %llu of %llu%s", step.name, (unsigned long long)step.done, (unsigned long long)step.all, step.unit);
    else if (step.all) snprintf(line, sizeof line, "%s %u %%", step.name, (u32)(part * 100)); else snprintf(line, sizeof line, "%s", step.name);
    int n = step.number ? snprintf(under, sizeof under, "Step %d of 3", step.number) : 0; *(under + n) = 0;
    if (step.from && step.done > step.then && step.done < step.all && since >= 3) {
        const u32 left = (u32)(since * (double)(step.all - step.done) / (double)(step.done - step.then)) + 1;
        snprintf(under + n, sizeof under - (size_t)n, left >= 60 ? "%sbout %u min left" : "%sbout %u s left", n ? ", a" : "A", left >= 60 ? (left + 59) / 60 : left);
    }
    page();
    middle(BIG, step.number ? "Installing Mario Kart 8" : "Updating MK8 Redux", H / 2 - 40, TEXT);
    fill(W / 5, H / 2, W * 4 / 5, H / 2 + 10, LINE); fill(W / 5, H / 2, W / 5 + (int)((float)(W * 3 / 5) * (part > 1 ? 1 : part)), H / 2 + 10, TEXT);
    middle(SMALL, line, H / 2 + 22, DIM); middle(SMALL, under, H / 2 + 44, DIM); if (step.number) middle(SMALL, "This only happens once. Progress is saved if you cancel.", H / 2 + 80, DIM); middle(SMALL, "B  Cancel", H / 2 + 112, TEXT);
    present();
}

// --- running a program ---

enum { STOPPED = -1, FLAT = -2, CROWDED = -3 };   // by the player, for the battery, for want of room
static int ending;                             // set by a line's reader, to end the program
static void (*tick)(void);
static int run(const char *const *what, void (*take)(char *line), bool visible) {
    int ends[2]; if (pipe2(ends, O_CLOEXEC)) return 127 << 8;
    const pid_t own = getpid(), p = fork();
    if (!p) {
        setpgid(0, 0); prctl(PR_SET_PDEATHSIG, SIGKILL); if (getppid() != own) _exit(1);
        // should memory run out, this goes and not the system
        const int f = open("/proc/self/oom_score_adj", O_WRONLY); if (f >= 0) { if (write(f, "1000", 4) < 0) {} close(f); }
        dup2(ends[1], 1); dup2(ends[1], 2);
        execv(what[0], (char *const *)(uintptr_t)what);
        printf("%s: %s\n", what[0], strerror(errno)); fflush(stdout); _exit(127);
    }
    close(ends[1]);
    if (p < 0) { perror("first start"); close(ends[0]); return 127 << 8; }
    setpgid(p, p); __atomic_store_n(&child, p, __ATOMIC_RELAXED);
    static char line[4096]; size_t have = 0; int why = 0; double looked = 0; ending = 0;
    for (;;) {
        struct pollfd f = {ends[0], POLLIN, 0};
        if (poll(&f, 1, 100) > 0) {
            const ssize_t got = read(ends[0], line + have, sizeof line - 1 - have);
            if (got <= 0) break;
            have += (size_t)got; line[have] = 0;
            for (char *end; (end = strchr(line, '\n')) || have == sizeof line - 1;) {
                if (end) *end = 0;
                take(line);
                if (!end) { have = 0; break; }
                have -= (size_t)(end + 1 - line); memmove(line, end + 1, have + 1);
            }
        }
        if (now() - looked > 0.2) { looked = now(); if (tick) tick(); if (visible) step_draw(); if (!tools && draining() < STOPS) why = FLAT; }
        if (visible && key_take() == PAD_B) why = STOPPED;
        if (ending) why = ending;
        if (why) { child_end(); break; }
    }
    if (have) { line[have] = 0; take(line); }
    int status = 0; while (waitpid(p, &status, 0) < 0 && errno == EINTR);
    __atomic_store_n(&child, 0, __ATOMIC_RELAXED); close(ends[0]);
    return why ? why : status;
}

// --- finding the game ---

enum { GAMES = 32 };
static char games[GAMES][PATH_MAX]; static int games_n;
static bool game_there(const char *folder) { char p[PATH_MAX]; return snprintf(p, sizeof p, "%s/code/Turbo.rpx", folder) < (int)sizeof p && there(p); }
static void game_add(const char *path) {
    static char full[PATH_MAX]; if (!realpath(path, full)) return;
    for (int i = 0; i < games_n; i++) if (!strcmp(games[i], full)) return;
    if (games_n < GAMES) strcpy(games[games_n++], full);
}
// Archives and folders with code/Turbo.rpx in them.
static void look(const char *folder, int depth) {
    if (game_there(folder)) { game_add(folder); return; }
    DIR *d = opendir(folder); if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        char path[PATH_MAX]; struct stat s; const char *dot = strrchr(e->d_name, '.');
        if (*e->d_name == '.' || snprintf(path, sizeof path, "%s/%s", folder, e->d_name) >= (int)sizeof path || stat(path, &s)) continue;
        if (S_ISREG(s.st_mode) && dot && !strcasecmp(dot, ".wua")) game_add(path);
        else if (S_ISDIR(s.st_mode) && depth && strcmp(path, "./game")) look(path, depth - 1);
    }
    closedir(d);
}
static bool listed, broken;
static void list_line(char *line) { if (strstr(line, "/code/Turbo.rpx")) listed = true; else if (strstr(line, "damaged") || strstr(line, "being copied")) { broken = true; fprintf(stderr, "%s\n", line); } }
static void find(void) {                       // the places Pocket Native looks in, with the Wii U's names
    games_n = 0; broken = false;
    look("roms", 2); look(".", 2); look("..", 1); look("../../wiiu", 2); look("../../wii-u", 2);
    int kept = 0;
    for (int i = 0; i < games_n; i++) {
        struct stat s; listed = stat(games[i], &s) || S_ISDIR(s.st_mode);
        if (!listed) { const char *const what[] = LIST(games[i]); run(what, list_line, false); }
        fprintf(stderr, "first start: %s%s\n", games[i], listed ? "" : ": not Mario Kart 8");
        if (listed) memmove(games[kept++], games[i], PATH_MAX);
    }
    games_n = kept;
}

// --- the steps ---

static char problem[1024]; static u64 archive_size; static bool shader_room;
static u64 child_read(void) {                  // bytes the program has read so far
    char path[64], what[512]; snprintf(path, sizeof path, "/proc/%d/io", (int)child); const char *r = strstr(file_read(path, what, sizeof what), "rchar: ");
    return r ? strtoull(r + 7, NULL, 10) : 0;
}
static void setup_tick(void) { if (step.number == 1 && archive_size) { const u64 r = child_read(); if (r) step_count((r < archive_size ? r : archive_size) / 1000000, archive_size / 1000000); } }
static void setup_line(char *line) {
    unsigned long long a, b, c; char what[16];
    if (sscanf(line, "code %llu of %llu", &a, &b) == 2) { if (step.number == 1 && !archive_size) step_count(a, b); return; }   // else the bar is the archive's
    if (!tools || !strstr(line, " of ")) fprintf(stderr, "setup: %s\n", line);
    if (sscanf(line, "%llu files to %15s %llu MB; %llu MB free", &a, what, &b, &c) == 4) {
        if (shader_room && b <= c && c - b < SHADER_ROOM) { snprintf(problem, sizeof problem, "not enough room: %llu MB", SHADER_ROOM - (c - b)); ending = CROWDED; }
    } else if (!strcmp(line, "checking the archive")) step.name = "Checking the game";
    else if (sscanf(line, "%llu of %llu MB", &a, &b) == 2) { step_begin(2, "Unpacking", " MB"); step_count(a, b); }
    else if (*line) snprintf(problem, sizeof problem, "%s", line);
}
static void shader_line(char *line) {
    unsigned long long a, b; char more;
    if (sscanf(line, "%llu %llu%c", &a, &b, &more) == 2) step_count(a, b);
    else { fprintf(stderr, "shaders: %s\n", line); if (*line) snprintf(problem, sizeof problem, "%s", line); }
}
static bool sums_bad; static void sum_line(char *line) { char *end = strstr(line, ": FAILED"); if (end) { *end = 0; sums_bad = true; snprintf(problem, sizeof problem, "%s", line); fprintf(stderr, "first start: %s is damaged\n", line); } }

// --- what went wrong ---

typedef struct { const char *title; char line[3][160]; bool version, other, skips; } Fault;
static void said(Fault *f, const char *title, const char *a, const char *b, const char *c) { f->title = title; snprintf(f->line[0], 160, "%s", a); snprintf(f->line[1], 160, "%s", b); snprintf(f->line[2], 160, "%s", c); }
static void fault_of(Fault *f, int status, const char *game) {
    const char *p = problem, *room = strstr(p, "not enough room: "); char name[160], more[60];
    #define HAS(s) strstr(p, s)
    snprintf(name, sizeof name, "%s", base(game));
    *f = (Fault){0};
    if (room) { snprintf(more, sizeof more, "%d MB more required.", atoi(room + 17)); said(f, "Not enough storage space", more, "Free up space on the SD card and try again.", ""); }
    else if (status == FLAT) said(f, "Battery too low", "Charge the device and start MK8 Redux again.", "Installation will resume.", "");
    else if (HAS("No space left") || HAS("os error 28")) said(f, "SD card full", "Free up space and try again.", "", "");
    else if (HAS("Read-only file system") || HAS("os error 30")) said(f, "SD card is read-only", "The file system may be damaged. Check the card on a PC.", "", "");
    else if ((WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL) || HAS("os error 12") || HAS("not enough memory")) said(f, "Not enough memory", "Restart the device and start MK8 Redux again.", "Installation will resume.", "");
    else if (HAS("isn't the version")) { said(f, "Unsupported game version", "Requires the US version without updates.", "Found:", name); f->version = true; }
    else if (HAS("another game's files")) { said(f, "Different game file found", "Existing installed files will be deleted", "and replaced with:", name); f->other = true; }
    else if (HAS("damaged") || HAS("incomplete") || HAS("isn't whole") || HAS("isn't complete") || HAS("being copied")) said(f, "Game file is damaged", "Copy it to the SD card again.", name, "");
    else said(f, "Installation failed", p, "See mk8rlog.txt in the MK8 Redux folder.", "");
    #undef HAS
}
// Shows it until a button; false: the player is done.
static u32 fault_show(const Fault *f, const char *hint) {
    fprintf(stderr, "first start: %s. %s %s %s\n", f->title, f->line[0], f->line[1], f->line[2]);
    if (tools) { printf("== failed %s. %s %s %s\n", f->title, f->line[0], f->line[1], f->line[2]); fflush(stdout); return PAD_B; }
    page(); middle(BIG, f->title, 150, WARNING);
    for (int i = 0; i < 3; i++) {              // cut where it's too long
        char s[164]; snprintf(s, sizeof s, "%s", f->line[i]);
        size_t n = strlen(s); while (measure(SMALL, s) > W - 40 && n > 3) { n--; while (n > 3 && (s[n] & 0xc0) == 0x80) n--; strcpy(s + n, "..."); }
        middle(SMALL, s, 192 + i * 22, TEXT);
    }
    middle(SMALL, hint, H - 60, DIM); present();
    if (!on_panel && !pictures) return PAD_B;   // nobody sees it
    key_take();
    for (;;) { const u32 k = key_take(); if (k == PAD_A || k == PAD_B || k == PAD_X) return k; usleep(50000); }
}
static int remove_one(const char *path, const struct stat *s, int kind, struct FTW *at) { (void)s; (void)kind; (void)at; return remove(path); }

// --- all of it ---

// A newer MK8 Redux that engine/update.sh found on an earlier start. True: it's in place, and the next start is its.
static void update_line(char *line) { unsigned long long a, b; if (sscanf(line, "%llu %llu", &a, &b) == 2) step_count(a, b); else snprintf(problem, sizeof problem, "%s", line); }
static bool update_offer(void) {
    char new[40], skip[40], have[40], s[80]; Fault f = {0};
    new[strcspn(file_read(".update/version", new, sizeof new), "\n")] = skip[strcspn(file_read(".update/skip", skip, sizeof skip), "\n")] = have[strcspn(file_read("engine/VERSION", have, sizeof have), "\n")] = 0;
    if (!*new || !strcmp(new, skip) || !strcmp(new, have)) return false;
    screen_open(); keys_start();
    snprintf(s, sizeof s, "MK8 Redux %s is available", new); said(&f, s, "Your game, saves and settings are kept.", "", "");
    const u32 k = fault_show(&f, "A  Update     B  Not now     X  Skip this version");
    if (k == PAD_X) { FILE *o = fopen(".update/skip", "w"); if (o) { fprintf(o, "%s\n", new); fclose(o); } }
    if (k != PAD_A) return false;
    for (;;) {
        const char *const what[] = {"/bin/sh", "engine/update.sh", "fetch", NULL};
        *problem = 0; step.name = NULL; step_begin(0, "Downloading update", " MB");
        const int status = run(what, update_line, true);
        if (status == STOPPED) return false;
        if (!status && !rename("engine", ".update/old")) {
            if (!rename(".update/new/MK8 Redux/engine", "engine")) break;
            snprintf(problem, sizeof problem, "%s", strerror(errno)); rename(".update/old", "engine");
        }
        fault_of(&f, status, ""); if (!strcmp(f.title, "Installation failed") || !strcmp(f.title, "Game file is damaged")) said(&f, "Update failed", problem, "", "");
        if (fault_show(&f, "A  Retry     B  Play") != PAD_A) return false;
    }
    if (there("../MK8 Redux.sh")) rename(".update/new/MK8 Redux.sh", "../MK8 Redux.sh");
    remove(".update/version"); sync();
    said(&f, "Update installed", "Open MK8 Redux again to start the new version.", "", ""); fault_show(&f, "A  OK");
    return true;
}
typedef enum { ALL_SET, AGAIN, QUIT } Went;
static Went code_make(const char *given) {
    if (given) { games_n = 0; game_add(given); }
    else if (there("game/Turbo.rpx") && there("game/image.bin")) { games_n = 0; game_add("game"); }   // an update: from the copy setup keeps
    else { page(); middle(BIG, "Searching for game...", H / 2 - 40, TEXT); present(); find(); }
    Fault f = {0};
    if (!games_n) {
        if (broken) { snprintf(problem, sizeof problem, "damaged"); fault_of(&f, 0, "The .wua file may be incomplete."); }
        else if (there("game/content")) said(&f, "Update requires the game file", "Copy Mario Kart 8 (.wua or dumped folder)", "to MK8 Redux/roms again.", "");
        else said(&f, "Game not found", "Copy Mario Kart 8 (.wua or dumped folder)", "to MK8 Redux/roms on the SD card.", "Requires the US Wii U version without updates.");
        return fault_show(&f, "A  Retry     B  Quit") == PAD_A ? AGAIN : QUIT;
    }
    struct statvfs v; if (!there("shaders/spirv.pack") && !statvfs(".", &v)) shader_room = there("engine/spirv.list");
    for (int i = 0; i < games_n; i++) {
        struct stat s; const char *const what[] = SETUP(games[i]); *problem = 0;
        // it checks an archive it hasn't seen, and reads all of it for that
        archive_size = !stat(games[i], &s) && S_ISREG(s.st_mode) && !there("game/archive") ? (u64)s.st_size : 0;
        step.name = NULL; step_begin(1, "Recompiling", NULL); tick = setup_tick;
        const int status = run(what, setup_line, true); tick = NULL;
        if (!status) { made_note("code", "mk8-redux", ""); return ALL_SET; }
        if (status == STOPPED) { fprintf(stderr, "first start: stopped\n"); return QUIT; }
        fault_of(&f, status, games[i]);
        if (!f.version) break;                 // the next one may be right
        remove("game/Turbo.rpx");              // if it was the copy: look for the game itself next time
    }
    const u32 k = fault_show(&f, f.other ? "A  Replace     B  Quit" : "A  Retry     B  Quit");
    if (k == PAD_A && f.other) {
        page(); middle(BIG, "Deleting files...", H / 2 - 40, TEXT); present();
        nftw("game/content", remove_one, 16, FTW_DEPTH | FTW_PHYS); remove("game/image.bin"); remove("game/written.bin"); remove("game/archive"); remove("shaders/spirv.pack");
    }
    return k == PAD_A ? AGAIN : QUIT;
}
static Went shaders_make(void) {
    const char *const what[] = SHADERS; Fault f;
    *problem = 0; step.name = NULL; step_begin(3, "Building shaders", "");
    remove("shaders/spirv.pack");                      // so that one that is there is whole and of this list
    const int status = run(what, shader_line, true);
    if (there("shaders/spirv.pack")) {                 // without a few the game makes those as it meets them
        if (status) fprintf(stderr, "first start: some shaders are missing\n");
        made_note("shaders", "makeshaders", "spirv.list"); return ALL_SET;
    }
    remove("shaders/spirv.pack.part");
    if (status == STOPPED) { fprintf(stderr, "first start: stopped\n"); return QUIT; }
    fault_of(&f, status, "");
    if (!strcmp(f.title, "Game file is damaged")) said(&f, "Shader build failed", problem, "", "");
    const u32 k = fault_show(&f, "A  Retry     X  Skip (more stutter)     B  Quit");
    return k == PAD_X ? ALL_SET : k == PAD_A ? AGAIN : QUIT;
}
int main(int argc, char **argv) {
    const char *given = NULL;
    if (argc == 3 && !strcmp(argv[1], "-pc")) { given = argv[2]; tools = getenv("TOOLS") ? getenv("TOOLS") : "."; }
    else if (argc < 2) { fprintf(stderr, "first-start <program...> | -pc <game>\n"); return 2; }
    pictures = getenv("PICTURES");
    setvbuf(stderr, NULL, _IOLBF, 0); atexit(child_end); signal(SIGPIPE, SIG_IGN);
    mkdir("game", 0755); mkdir("shaders", 0755);
    if (!tools && update_offer()) return 0;
    bool code = code_there(), shaders = shaders_there();
    if (!code || !shaders) {
        if (!on_panel) screen_open();
        keys_start();
        for (int k; !tools && (k = draining()) < STARTS;) {
            Fault f = {0}; char s[60]; snprintf(s, sizeof s, "Battery level: %d %%", k); said(&f, "Battery too low", s, "At least 20 % or a charger is required.", "");
            if (fault_show(&f, "A  Retry     B  Quit") != PAD_A) return 0;
        }
        // a copy onto the card that was cut short
        const char *const sums[] = {"/bin/sh", "-c", "cd engine; [ ! -f engine.sha256 ] || ! command -v sha256sum > /dev/null || sha256sum -c engine.sha256 2>&1", NULL};
        if (!tools) { page(); middle(BIG, "Checking MK8 Redux...", H / 2 - 40, TEXT); present(); run(sums, sum_line, false); }
        if (sums_bad) { Fault f = {0}; said(&f, "MK8 Redux is damaged", "Copy the MK8 Redux folder to the SD card again.", "Damaged or missing:", problem); fault_show(&f, "B  Quit"); return 1; }
        while (!code) { const Went w = code_make(given); if (w == QUIT) return tools ? 1 : 0; code = w == ALL_SET; }
        while (!shaders) { const Went w = shaders_make(); if (w == QUIT) return tools ? 1 : 0; shaders = w == ALL_SET; }
        if (tools) printf("== done\n");
    }
    if (tools) return 0;
    fflush(NULL); execvp(argv[1], argv + 1);
    perror(argv[1]); return 127;
}

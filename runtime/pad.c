// The handheld's buttons and sticks as the GamePad's, from evdev. Which device is
// the pad, how each handheld numbers its buttons and which axes its sticks are on
// is Pocket Native's (input.rs); all are turned into the numbers of Anbernic's
// RK3566 handhelds here.
//   PAD=<path>   reads this device (or a pipe with its events) instead
// FN, or the left stick and ZR together, opens the menu (menu.c).
// FN or the left stick's button with Start ends the game, and so does Select with
// it, with the menu open too. All go by the handheld's own buttons, whatever the menu has put on them.
#include "runtime.h"
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <math.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <unistd.h>
bool setting_on(const char *name) { const char *v = getenv(name); return v && *v && strcmp(v, "0"); }

static u32 buttons;
static float sticks[4];                        // left x and y, right x and y; up is 1

// --- which key presses what ---

// a stick pushed past halfway is a key too: left stick right, left, up, down, then the right one's
enum { SELECT = 314, START = 315, L2 = 312, R2 = 313, FN = 708, PUSHED = 0x1000 };
static const struct { u16 code; const char *word, *shown; } names[] = {
    {305, "A", "A"}, {304, "B", "B"}, {307, "X", "X"}, {308, "Y", "Y"}, {310, "L1", "L1"}, {311, "R1", "R1"}, {L2, "L2", "L2"}, {R2, "R2", "R2"},
    {317, "L3", "L3"}, {318, "R3", "R3"}, {SELECT, "Select", "Select"}, {START, "Start", "Start"},
    {544, "Up", "D-pad ↑"}, {545, "Down", "D-pad ↓"}, {546, "Left", "D-pad ←"}, {547, "Right", "D-pad →"},
    {PUSHED + 2, "LeftStickUp", "Left stick ↑"}, {PUSHED + 3, "LeftStickDown", "Left stick ↓"}, {PUSHED + 1, "LeftStickLeft", "Left stick ←"}, {PUSHED, "LeftStickRight", "Left stick →"},
    {PUSHED + 6, "RightStickUp", "Right stick ↑"}, {PUSHED + 7, "RightStickDown", "Right stick ↓"}, {PUSHED + 5, "RightStickLeft", "Right stick ←"}, {PUSHED + 4, "RightStickRight", "Right stick →"},
    {0, "Off", "Off"}};
enum { NAMES = sizeof names / sizeof *names };
static const struct { u16 code; u32 button; const char *word, *shown; } keys[] = {
    {305, 0x8000, "A", "A"}, {304, 0x4000, "B", "B"}, {307, 0x2000, "X", "X"}, {308, 0x1000, "Y", "Y"},   // where the console has them
    {310, 0x20, "L", "L"}, {311, 0x10, "R", "R"}, {L2, 0x80, "ZL", "ZL"}, {R2, 0x40, "ZR", "ZR"},
    {START, 8, "PLUS", "+"}, {SELECT, 4, "MINUS", "-"}, {317, 0x40000, "L3", "Left stick click"}, {318, 0x20000, "R3", "Right stick click"},
    {544, 0x200, "UP", "D-pad ↑"}, {545, 0x100, "DOWN", "D-pad ↓"}, {546, 0x800, "LEFT", "D-pad ←"}, {547, 0x400, "RIGHT", "D-pad →"}};
_Static_assert(sizeof keys / sizeof *keys == PAD_KEYS, "the menu has a row for each");
// 0: as above, so that a handheld's usual ones need no lines in the settings.
static struct { bool set; u16 code; } bound[PAD_KEYS];
static int name_of(u32 code) { for (int i = 0; i < NAMES; i++) if (names[i].code == code) return i; return -1; }
static u16 key_for(int i) { return bound[i].set ? bound[i].code : keys[i].code; }
const char *pad_shown(int i, const char **key) { *key = names[name_of(key_for(i))].shown; return keys[i].shown; }
bool pad_bind(int i, u32 code) { if (name_of(code) < 0) return false; bound[i].set = code != keys[i].code; bound[i].code = (u16)code; return true; }
void pad_step(int i, int by) { pad_bind(i, names[(name_of(key_for(i)) + by + NAMES) % NAMES].code); }
void pad_clear(int i) { pad_bind(i, key_for(i) ? 0 : keys[i].code); }
void pad_defaults(void) { memset(bound, 0, sizeof bound); }
bool pad_word(int i, const char **word, const char **key) { *word = keys[i].word; *key = names[name_of(key_for(i))].word; return bound[i].set; }
void pad_load(const char *word, const char *key) {
    for (int i = 0; i < PAD_KEYS; i++) if (!strcmp(word, keys[i].word)) for (int k = 0; k < NAMES; k++) if (!strcmp(key, names[k].word)) pad_bind(i, names[k].code);
}

// --- which pad it is ---

typedef enum { USUAL, H700, OSH_PB, RK3562, MUOS, MIYOO } Kind;
static const char *const kinds[] = {"the usual way", "as on Anbernic's H700 handhelds", "as on the RG351P/M's OSH PB controller", "as on the RK3562 handhelds", "as on muOS", "as on the Miyoo Flip and TrimUI's handhelds"};
typedef struct { char path[40], name[80]; Kind kind; bool r2; } Found;

// whether a mask as /proc/bus/input/devices gives it, words in hex with the highest first, has the bit.
static bool has_bit(const char *mask, u32 bit) {
    const u32 bits = 8 * sizeof(long); const char *end = mask + strcspn(mask, "\n");
    for (u32 word = 0;; word++) {
        while (end > mask && end[-1] == ' ') end--;
        if (end == mask) return false;
        while (end > mask && end[-1] != ' ') end--;
        if (word == bit / bits) return strtoull(end, NULL, 16) >> bit % bits & 1;
    }
}
static bool starts(const char *s, const char *with) { return !strncmp(s, with, strlen(with)); }
// the pad in /proc/bus/input/devices' text.
static bool pad_among(const char *text, Found *best) {
    int most = 0;
    for (const char *at = text, *next; *at; at = next) {
        char block[4096]; const char *end = strstr(at, "\n\n"); const size_t n = end ? (size_t)(end - at) : strlen(at);
        next = end ? end + 2 : at + n;
        snprintf(block, sizeof block, "\n%.*s", (int)n, at);
        const char *name = strstr(block, "\nN: Name=\""), *event = strstr(block, "\nH: Handlers="), *mask = strstr(block, "\nB: KEY="), *vendor = strstr(block, " Vendor=");
        if (event) { event += 13; const char *line = event + strcspn(event, "\n"); event = strstr(event, "event"); if (event > line) event = NULL; }
        if (!name || !event) continue;
        Found f = {0}; name += 10; mask = mask ? mask + 8 : "";
        snprintf(f.name, sizeof f.name, "%.*s", (int)strcspn(name, "\"\n"), name); snprintf(f.path, sizeof f.path, "/dev/input/event%d", atoi(event + 5));
        const bool muos = !strcmp(f.name, "muOS-Keys");
        f.r2 = !*mask || has_bit(mask, R2);
        // muOS-Keys: on its release the kernel's, numbered as on the H700, and from the next one a pad muOS makes itself
        if (muos && vendor && starts(vendor + 8, "756d")) f.kind = MUOS;
        else if (muos || !strcmp(f.name, "Deeplay-keys") || !strcmp(f.name, "ANBERNIC-keys") || (starts(f.name, "Anbernic RG") && !strstr(f.name, "ARC"))) f.kind = H700;
        else if (!strcmp(f.name, "OpenSimHardware OSH PB Controller")) f.kind = OSH_PB;
        else if (!strcmp(f.name, "rk3562-joystick")) f.kind = RK3562;
        else if (starts(f.name, "MIYOO Player") || starts(f.name, "TRIMUI Player")) f.kind = MIYOO;
        const bool named = f.kind || strstr(f.name, "Gamepad") || strstr(f.name, "Controller") || strstr(f.name, "oypad") || !strcmp(f.name, "play_joystick");
        // a pad's other halves, ROCKNIX's "OSH PB Controller Keyboard" say, and touch controllers last
        const bool half = strstr(f.name, "Keyboard") || strstr(f.name, "Mouse") || (*mask && !has_bit(mask, BTN_SOUTH));
        // muOS hides the pad it reads behind its own. One of no name we know has A and B all the same.
        const int rank = muos ? 4 : named && !half ? 3 : has_bit(mask, BTN_SOUTH) && has_bit(mask, BTN_EAST) ? 2 : named ? 1 : 0;
        if (rank > most) { most = rank; *best = f; }
    }
    return most;
}
// a button as the RK3566 handhelds number it, A on the right.
static u16 button_of(Kind kind, u16 code) {
    static const u16 h700[] = {305, 304, 308, 307, 310, 311, SELECT, START, FN, 317, L2, R2, 318};   // 304 to 316
    static const u16 osh[] = {305, 304, 307, 308, 310, 311, START, SELECT, 317, 318, L2, R2};
    if (kind == H700 && code >= 304 && code <= 316) return h700[code - 304];
    if (kind == OSH_PB && code >= 304 && code <= 315) return osh[code - 304];
    if (kind == MUOS && (code == 304 || code == 305)) return 609 - code;
    if (kind == RK3562 && code == 704) return FN;
    if (code >= 704 && code <= 707) return (u16[]){SELECT, START, 317, 318}[code - 704];   // the R36S's
    return code;
}
// which of the sticks' four each of axes 0 to 5 is, -1 for none; has: those the pad has. True: the triggers are on ABS_Z and ABS_RZ.
static bool axes_of(const Found *f, const bool has[6], const bool from_zero[6], bool one_stick, s8 to[6]) {
    const bool right = has[ABS_RX] && has[ABS_RY], z = has[ABS_Z] && has[ABS_RZ];
    memcpy(to, (s8[]){0, 1, -1, 2, 3, -1}, 6);
    if (f->kind == H700 || f->kind == OSH_PB) memcpy(to, (s8[]){-1, -1, 0, 1, 2, 3}, 6);
    // ArkOS's driver for the RK3566 has the right stick there, ROCKNIX's not
    else if (f->kind == USUAL && z && !has[ABS_RX] && !has[ABS_RY]) memcpy(to, (s8[]){0, 1, 2, -1, -1, 3}, 6);
    // the RG40XXV's seems to lack one: the sticks in the order it has them
    if (f->kind == H700 && !(right && z)) {
        s8 n = 0; int all = 0; for (int i = 0; i < 6; i++) all += has[i];
        if (all >= 2) for (int i = 0; i < 6; i++) to[i] = has[i] && n < 4 ? n++ : -1;
    }
    if (one_stick) to[3] = to[4] = -1;
    // the RG52 Mini has no button for R2, only its triggers' axes (Pocket Native's #131), and the X55's come as both
    return f->kind == MIYOO || (z && ((f->kind == RK3562 && !f->r2) || (f->kind == USUAL && right && from_zero[ABS_Z] && from_zero[ABS_RZ])));
}
static char *file_read(const char *path, char *text, size_t room) {
    const int f = open(path, O_RDONLY | O_CLOEXEC); size_t n = 0;
    for (ssize_t got; f >= 0 && n < room - 1 && (got = read(f, text + n, room - 1 - n)) > 0; n += (size_t)got);
    if (f >= 0) close(f);
    text[n] = 0; return text;
}

// --- reading it ---

static bool gate;                              // the Miyoo Flip's stick falls short in its corners, see pad_read
static void press(u16 code, bool down) {
    static bool with[3], start;
    if (code == START) start = down; else if (code == FN) with[0] = down; else if (code == 317) with[1] = down; else if (code == SELECT) with[2] = down;
    if (start && (with[0] || with[1] || with[2])) { fprintf(stderr, "pad: Start and %s, the end\n", with[0] ? "FN" : with[1] ? "L3" : "Select"); state_settle(); exit(0); }
    if (menu_key(code, down)) { __atomic_store_n(&buttons, 0, __ATOMIC_RELAXED); return; }
    u32 now = buttons;
    for (int i = 0; i < PAD_KEYS; i++) if (key_for(i) == code) now = down ? now | keys[i].button : now & ~keys[i].button;
    __atomic_store_n(&buttons, now, __ATOMIC_RELAXED);
}
// a trigger or a stick's side, which move many times for one press.
static void edge(bool *was, u16 code, bool down) { if (*was != down) { *was = down; press(code, down); } }

static void pad_play(int f, const Found *pad) {
    struct input_absinfo range[6]; bool has[6], from_zero[6], trigger[2] = {0}, hat[4] = {0}, side[4][2] = {{0}};
    float reach[4][2];                         // the RG DS's sticks stop short of their range, by side
    s8 to[6]; static char text[4096];
    for (int i = 0; i < 6; i++) {
        has[i] = ioctl(f, EVIOCGABS((u32)i), &range[i]) >= 0 && range[i].maximum > range[i].minimum;
        if (!has[i]) range[i] = (struct input_absinfo){.minimum = -1000, .maximum = 1000};
        from_zero[i] = has[i] && range[i].minimum >= 0;
    }
    for (int i = 0; i < 4; i++) reach[i][0] = reach[i][1] = 0.7f;
    // its driver gives the RG DS Plus a second stick that isn't there, and drifts
    file_read("/proc/device-tree/compatible", text, sizeof text);
    bool one_stick = false; for (const char *s = text; *s; s += strlen(s) + 1) one_stick |= !strcmp(s, "anbernic,rg-ds-plus");
    const bool triggers = axes_of(pad, has, from_zero, one_stick, to);
    gate = pad->kind == MIYOO;
    fprintf(stderr, "pad: ready, numbered %s, sticks on axes", kinds[pad->kind]);
    for (int k = 0; k < 4; k++) for (int i = 0; i < 6; i++) if (to[i] == k) fprintf(stderr, " %d%s", i, has[i] ? "" : "?");
    fprintf(stderr, "%s\n", triggers ? ", L2 and R2 on 2 and 5 too" : "");
    for (struct input_event e; read(f, &e, sizeof e) == sizeof e;) {
        if (e.type == EV_KEY) { if (e.value != 2) press(button_of(pad->kind, e.code), e.value); }
        else if (e.type != EV_ABS) continue;
        else if (e.code == ABS_HAT0X || e.code == ABS_HAT0Y) {   // the d-pad of many
            const int k = e.code == ABS_HAT0X ? 2 : 0;
            edge(&hat[k], (u16)(544 + k), e.value < 0); edge(&hat[k + 1], (u16)(545 + k), e.value > 0);
        } else if (e.code < 6 && triggers && (e.code == ABS_Z || e.code == ABS_RZ)) {
            const struct input_absinfo *r = &range[e.code];
            edge(&trigger[e.code == ABS_RZ], e.code == ABS_Z ? L2 : R2, e.value > (has[e.code] ? r->minimum + (r->maximum - r->minimum) / 2 : 127));
        } else if (e.code < 6 && to[e.code] >= 0) {
            const int i = to[e.code]; const struct input_absinfo *r = &range[e.code];
            float v = (2.f * (float)e.value - (float)r->minimum - (float)r->maximum) / (float)(r->maximum - r->minimum), size = fabsf(v);
            float *most = &reach[i][v > 0];
            if (size > *most) *most = size;
            if (!gate || i > 1) v = size < 0.08f ? 0 : v / *most;
            if ((i & 1) != (pad->kind == OSH_PB && i < 2)) v = -v;   // its left stick is the wrong way round
            __atomic_store(&sticks[i], &v, __ATOMIC_RELAXED);
            for (int k = 0; k < 2; k++) edge(&side[i][k], (u16)(PUSHED + i * 2 + k), k ? v < -0.5f : v > 0.5f);
        }
    }
    // it went away: nothing stays held
    static const float still = 0;
    for (int i = 0; i < 4; i++) __atomic_store(&sticks[i], &still, __ATOMIC_RELAXED);
    for (int k = 0; k < 2; k++) edge(&trigger[k], k ? R2 : L2, false);
    press(SELECT, false); press(START, false); press(317, false);
    __atomic_store_n(&buttons, 0, __ATOMIC_RELAXED);
}
static void *pad_thread(void *unused) {
    (void)unused; static char text[1 << 16];
    if (getenv("PAD")) {
        const int f = open(getenv("PAD"), O_RDONLY);
        if (f < 0) perror("pad"); else pad_play(f, &(Found){.r2 = true});
        fprintf(stderr, "pad: gone\n"); return NULL;
    }
    for (bool said = false;; sleep(2)) {       // it may come later, or come back
        Found pad; int f = -1;
        if (pad_among(file_read("/proc/bus/input/devices", text, sizeof text), &pad) && (f = open(pad.path, O_RDONLY | O_CLOEXEC)) >= 0) {
            fprintf(stderr, "pad: %s, %s\n", pad.name, pad.path);
            pad_play(f, &pad); close(f); said = false;
            fprintf(stderr, "pad: gone\n");
        } else if (!said) {
            said = true; fprintf(stderr, "pad: none found among");
            for (char *n = text; (n = strstr(n, "N: Name=")); n += 8) fprintf(stderr, " %.*s", (int)strcspn(n + 8, "\n"), n + 8);
            fprintf(stderr, "\n");
        }
    }
    return NULL;
}
// The lower panel's touch screen, as Pocket Native finds it (input.rs): TOUCH_BOTTOM or BANANA_TOUCH says where it is,
// else the RG DS's, and TOUCH_TOP the upper one's for when the screens are swapped; TOUCH_FLIP=x, y or xy mirrors it.
static u32 finger;                             // bit 31: down; x of 1280 above y of 720, on the GamePad's picture
bool pad_touch(u32 *x, u32 *y) { const u32 now = __atomic_load_n(&finger, __ATOMIC_RELAXED); *x = now >> 16 & 0x7fff; *y = now & 0xffff; return now >> 31; }
void pad_touched(bool down, u32 x, u32 y) { __atomic_store_n(&finger, down ? 1u << 31 | x << 16 | y : finger & 0x7fffffff, __ATOMIC_RELAXED); }   // from android/app.c
static void *touch_thread(void *unused) {
    (void)unused; const char *where = setting_on("SCREENS_SWAPPED") ? getenv("TOUCH_TOP") ? getenv("TOUCH_TOP") : "fe5c0000.i2c" : getenv("TOUCH_BOTTOM") ? getenv("TOUCH_BOTTOM") : getenv("BANANA_TOUCH") ? getenv("BANANA_TOUCH") : "fe5e0000.i2c", *flip = getenv("TOUCH_FLIP") ? getenv("TOUCH_FLIP") : "";
    int f = -1; struct input_absinfo rx, ry; char path[64], real[PATH_MAX];
    for (int i = 0; i < 32 && f < 0; i++) {
        snprintf(path, sizeof path, "/sys/class/input/event%d/device", i); if (!realpath(path, real) || !strstr(real, where)) continue;
        snprintf(path, sizeof path, "/dev/input/event%d", i); f = open(path, O_RDONLY | O_CLOEXEC);
        if (f >= 0 && (ioctl(f, EVIOCGABS(ABS_MT_POSITION_X), &rx) < 0 || ioctl(f, EVIOCGABS(ABS_MT_POSITION_Y), &ry) < 0 || rx.maximum <= rx.minimum || ry.maximum <= ry.minimum)) { close(f); f = -1; }
    }
    if (f < 0) { fprintf(stderr, "touch: none\n"); return NULL; }
    fprintf(stderr, "touch: %s, %d by %d\n", path, rx.maximum, ry.maximum);
    int slot = 0, x = 0, y = 0; bool down = false;   // the first finger's only: the game takes one
    for (struct input_event e; read(f, &e, sizeof e) == sizeof e;) {
        if (e.type == EV_ABS && e.code == ABS_MT_SLOT) slot = e.value;
        else if (e.type == EV_ABS && !slot && e.code == ABS_MT_TRACKING_ID) down = e.value >= 0;
        else if (e.type == EV_ABS && !slot && e.code == ABS_MT_POSITION_X) x = e.value;
        else if (e.type == EV_ABS && !slot && e.code == ABS_MT_POSITION_Y) y = e.value;
        else if (e.type == EV_SYN && e.code == SYN_REPORT) {
            const int fx = strchr(flip, 'x') ? rx.minimum + rx.maximum - x : x, fy = strchr(flip, 'y') ? ry.minimum + ry.maximum - y : y;
            const int at = (fx - rx.minimum) * 1280 / (rx.maximum - rx.minimum + 1), down_by = fy - ry.minimum, tall = ry.maximum - ry.minimum + 1;
            const int of = setting_on("STRETCH") ? down_by * 720 / tall : down_by * 960 / tall - 120;   // else 16:9 in the middle of 4:3
            __atomic_store_n(&finger, down && of >= 0 && of < 720 ? 1u << 31 | (u32)at << 16 | (u32)of : finger & 0x7fffffff, __ATOMIC_RELAXED);
        }
    }
    return NULL;
}
static void pad_start(void) { pthread_t t; if (!pthread_create(&t, NULL, pad_thread, NULL)) pthread_detach(t);
#ifndef __ANDROID__
    if (setting_on("BOTTOM") && !pthread_create(&t, NULL, touch_thread, NULL)) pthread_detach(t);
#else
    (void)touch_thread;
#endif
}
// What is held, with the sticks as buttons too, as the console adds them.
u32 pad_read(float out[4]) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, pad_start);
    u32 held = __atomic_load_n(&buttons, __ATOMIC_RELAXED);
    for (int i = 0; i < 4; i++) __atomic_load(&sticks[i], &out[i], __ATOMIC_RELAXED);
    if (gate) {
        // the reach on the whole push, and a full one held for a few pictures: at its
        // gate the stick reads 0.89 one way, 1.2 another, and dips to 0.6 now and then
        static int hold; const float size = sqrtf(out[0] * out[0] + out[1] * out[1]); float push = size / 0.78f;
        if (push >= 1) hold = 8; else if (size >= 0.6f && hold > 0) { hold--; push = 1; } else hold = 0;
        const float k = size < 0.08f ? 0 : fminf(push, 1) / size;
        out[0] *= k; out[1] *= k;
    }
    static const u32 side[4][2] = {{0x40000000, 0x20000000}, {0x08000000, 0x10000000}, {0x04000000, 0x02000000}, {0x00800000, 0x01000000}};
    for (int i = 0; i < 4; i++) if (fabsf(out[i]) > 0.5f) held |= side[i][out[i] > 0];
    return held;
}

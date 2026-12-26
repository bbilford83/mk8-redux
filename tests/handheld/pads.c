// The pad's part of pad.c, with devices as handhelds list them, and the keys the menu puts on buttons.
#include "../../runtime/pad.c"
bool menu_key(u32 code, bool down) { (void)code; (void)down; return false; }
const char *state_settle(void) { return NULL; }

static int bad;
#define IS(what, is, want) do { const long a_ = (long)(is), b_ = (long)(want); if (a_ != b_) { bad++; printf("FAIL %s: %s is %ld, not %ld\n", what, #is, a_, b_); } } while (0)
enum { NO = -1 };
// keys: as the kernel's mask, from the numbers
static char *device(char *to, const char *name, const char *vendor, int event, const int *keys_, int n) {
    unsigned long long words[12] = {0}; for (int i = 0; i < n; i++) words[keys_[i] / 64] |= 1ull << keys_[i] % 64;
    to += sprintf(to, "I: Bus=0019 Vendor=%s Product=0001 Version=0100\nN: Name=\"%s\"\nP: Phys=\nH: Handlers=js0 event%d \nB: PROP=0\n", vendor, name, event);
    if (n) { to += sprintf(to, "B: KEY="); for (int i = 11; i >= 0; i--) to += sprintf(to, "%llx ", words[i]); to[-1] = '\n'; }
    return to + sprintf(to, "\n");
}
#define KEYS(...) (const int[]){__VA_ARGS__}, sizeof (int[]){__VA_ARGS__} / sizeof(int)
#define NONE NULL, 0
static void axes(const char *what, const Found *f, const char *has, bool zero, bool one, const s8 want[6], bool triggers) {
    bool h[6], z[6]; s8 to[6]; for (int i = 0; i < 6; i++) { h[i] = has[i] == '1'; z[i] = h[i] && zero && (i == 2 || i == 5); }
    IS(what, axes_of(f, h, z, one, to), triggers);
    for (int i = 0; i < 6; i++) if (to[i] != want[i]) { bad++; printf("FAIL %s: axis %d is %d, not %d\n", what, i, to[i], want[i]); }
}

int main(void) {
    static char text[1 << 16]; char *t; Found f;
    // the RG DS under BananaOS
    t = device(text, "rk805 pwrkey", "0000", 0, KEYS(116)); device(t, "retrogame_joypad", "484b", 3, KEYS(304, 305, 307, 308, 310, 311, 312, 313, 314, 315, 316, 317, 318, 544, 545, 546, 547));
    IS("RG DS", pad_among(text, &f), 1); IS("RG DS", strcmp(f.path, "/dev/input/event3"), 0); IS("RG DS", f.kind, USUAL);
    IS("RG DS", button_of(f.kind, 314), SELECT); IS("RG DS", button_of(f.kind, 305), 305); IS("RG DS", button_of(f.kind, 316), 316);
    axes("RG DS", &f, "110110", false, false, (s8[]){0, 1, -1, 2, 3, -1}, false);
    axes("RG DS Plus", &f, "110110", false, true, (s8[]){0, 1, -1, -1, -1, -1}, false);
    axes("RG353 under ArkOS", &f, "111001", false, false, (s8[]){0, 1, 2, -1, -1, 3}, false);
    axes("X55 under ROCKNIX", &f, "111111", true, false, (s8[]){0, 1, -1, 2, 3, -1}, true);
    // the R36S, and a clone as it lists itself
    device(text, "GO-Super Gamepad", "0001", 2, KEYS(304, 305, 307, 308, 310, 311, 312, 313, 544, 545, 546, 547, 704, 705, 706, 707, 708));
    IS("R36S", pad_among(text, &f), 1); IS("R36S", f.kind, USUAL);
    IS("R36S", button_of(f.kind, 704), SELECT); IS("R36S", button_of(f.kind, 705), START); IS("R36S", button_of(f.kind, 706), 317); IS("R36S", button_of(f.kind, 707), 318); IS("R36S", button_of(f.kind, 708), FN);
    axes("R36S", &f, "110110", false, false, (s8[]){0, 1, -1, 2, 3, -1}, false);
    t = device(text, "adc-keys", "0001", 3, NONE); t = device(t, "play_joystick", "0001", 4, NONE); device(t, "zed_keyboard", "0001", 5, NONE);
    IS("a clone", pad_among(text, &f), 1); IS("a clone", strcmp(f.name, "play_joystick"), 0);
    // an RG351P, the keyboard half first
    t = device(text, "OpenSimHardware OSH PB Controller Keyboard", "1209", 1, NONE); device(t, "OpenSimHardware OSH PB Controller", "1209", 3, NONE);
    IS("RG351P", pad_among(text, &f), 1); IS("RG351P", strcmp(f.path, "/dev/input/event3"), 0); IS("RG351P", f.kind, OSH_PB);
    IS("RG351P", button_of(f.kind, 310), START); IS("RG351P", button_of(f.kind, 314), L2);
    axes("RG351P", &f, "001111", false, false, (s8[]){-1, -1, 0, 1, 2, 3}, false);
    // an H700, whole and short of an axis
    device(text, "ANBERNIC-keys", "0001", 1, KEYS(304, 305, 306, 307, 308, 309, 310, 311, 312, 313, 314, 315, 316));
    IS("H700", pad_among(text, &f), 1); IS("H700", f.kind, H700); IS("H700", button_of(f.kind, 304), 305); IS("H700", button_of(f.kind, 306), 308); IS("H700", button_of(f.kind, 312), FN); IS("H700", button_of(f.kind, 315), R2);
    axes("H700", &f, "001111", false, false, (s8[]){-1, -1, 0, 1, 2, 3}, false);
    axes("RG40XXV", &f, "000110", false, false, (s8[]){-1, -1, -1, 0, 1, -1}, false);
    // the two kinds of muOS's, in front of the pad it hides
    t = device(text, "ANBERNIC-keys", "0001", 1, KEYS(304, 305)); device(t, "muOS-Keys", "756d", 7, KEYS(304, 305, 314, 315));
    IS("muOS", pad_among(text, &f), 1); IS("muOS", f.kind, MUOS); IS("muOS", button_of(f.kind, 304), 305); IS("muOS", button_of(f.kind, 314), SELECT);
    device(text, "muOS-Keys", "0001", 7, NONE); IS("muOS of now", pad_among(text, &f), 1); IS("muOS of now", f.kind, H700);
    // the RG52 Mini: no button for R2
    device(text, "rk3562-joystick", "0001", 5, KEYS(304, 305, 314, 315, 704));
    IS("RG52 Mini", pad_among(text, &f), 1); IS("RG52 Mini", f.kind, RK3562); IS("RG52 Mini", button_of(f.kind, 704), FN);
    axes("RG52 Mini", &f, "111111", true, false, (s8[]){0, 1, -1, 2, 3, -1}, true);
    // TrimUI's, before the other pad it lists
    t = device(text, "TRIMUI Player1", "045e", 4, KEYS(304, 305)); device(t, "Microsoft X-Box 360 pad", "045e", 5, KEYS(304, 305, 307, 308));
    IS("TrimUI", pad_among(text, &f), 1); IS("TrimUI", f.kind, MIYOO);
    axes("TrimUI", &f, "111111", false, false, (s8[]){0, 1, -1, 2, 3, -1}, true);
    // one nobody has heard of, behind a touch controller
    t = device(text, "Goodix Touch Controller", "0416", 1, KEYS(330)); t = device(t, "gpio-keys", "0001", 2, KEYS(114, 115)); device(t, "acme handheld buttons", "0001", 6, KEYS(304, 305, 307, 308, 314, 315));
    IS("unknown", pad_among(text, &f), 1); IS("unknown", strcmp(f.path, "/dev/input/event6"), 0); IS("unknown", f.kind, USUAL);
    device(text, "gpio-keys", "0001", 2, KEYS(114, 115)); IS("none", pad_among(text, &f), 0);

    // the keys: on another button, off and back, and as the settings keep them
    const char *word, *key;
    IS("usual", pad_word(0, &word, &key), 0);
    IS("bind", pad_bind(7, 318), 1); IS("bind", pad_bind(7, FN), 0); IS("bind", pad_word(7, &word, &key), 1); IS("bind", strcmp(word, "ZR") | strcmp(key, "R3"), 0);
    press(318, true); IS("bound", buttons, 0x40 | 0x20000); press(318, false); IS("bound", buttons, 0); press(R2, true); IS("bound", buttons, 0); press(R2, false);
    pad_load("A", "LeftStickUp"); press(PUSHED + 2, true); IS("a stick", buttons, 0x8000); press(PUSHED + 2, false);
    pad_clear(0); IS("off", pad_word(0, &word, &key), 1); IS("off", strcmp(key, "Off"), 0); pad_clear(0); IS("back", pad_word(0, &word, &key), 0);
    pad_load("A", "nonsense"); IS("nonsense", pad_word(0, &word, &key), 0);
    pad_step(0, 1); pad_word(0, &word, &key); IS("step", strcmp(key, "B"), 0); pad_step(0, -2); pad_word(0, &word, &key); IS("step", strcmp(key, "Off"), 0);
    pad_defaults(); for (int i = 0; i < PAD_KEYS; i++) IS("defaults", pad_word(i, &word, &key), 0);
    puts(bad ? "pads: FAILED" : "pads: all right");
    return bad != 0;
}

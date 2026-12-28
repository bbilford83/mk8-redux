// The handheld's own screen through the kernel (KMS), without a desktop: a few
// plain buffers the renderer copies its pictures into, shown at the next refresh.
// Which panel, mode and way up it is goes as in Pocket Native (display.rs).
//   BANANA_TOP=<connector>   the top panel, as BananaOS names it; else DSI-2, the RG DS's, else the first there is
// A kernel without KMS (Allwinner's, as under muOS and Knulli) has only /dev/fb0. There panel_show copies the picture.
//   PANEL_FB=1   that way in any case, for tests
//   PANEL_ROTATE=0, 90, 180 or 270   turns the picture clockwise, for a panel that doesn't say how it is mounted
#include "panel.h"
#include "runtime.h"
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/fb.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static int card = -1;
static u32 crtc, connector, turn, frames[PANEL_ALL], handles[PANEL_ALL];
static struct drm_mode_modeinfo mode;
bool panel_two;
static bool lit, waiting, kms;                 // kms: a card has connectors, even if nothing is on them yet
static u32 flips, last_flip, held[4]; static uint64_t flipped_at;   // held: pictures that were up for 1, 2, 3 and more refreshes; at: microseconds

#define TO(p) ((__u64)(uintptr_t)(p))
static bool ask(unsigned long what, void *with) { int r; do r = ioctl(card, what, with); while (r && errno == EINTR); return !r; }
static bool fail(const char *what) { fprintf(stderr, "panel: %s: %s\n", what, strerror(errno)); return false; }

static double hertz(const struct drm_mode_modeinfo *m) { return m->htotal && m->vtotal ? m->clock * 1000. / (m->htotal * m->vtotal) : m->vrefresh ? m->vrefresh : 60; }
// a connector's name as the kernel gives it in /sys/class/drm, DSI-1.
static bool name_put(char *out, size_t room, u32 kind, u32 number) {   // whether it's built in
    static const char *const kinds[] = {[1] = "VGA", [7] = "LVDS", [10] = "DP", [11] = "HDMI-A", [14] = "eDP", [15] = "Virtual", [16] = "DSI", [17] = "DPI"};
    snprintf(out, room, "%s-%u", kind < sizeof kinds / sizeof *kinds && kinds[kind] ? kinds[kind] : "Unknown", number);
    return kind == 7 || kind == 14 || kind == 16 || kind == 17;
}
// quarter turns clockwise, by what the kernel says of how it's mounted; one that is taller than wide and says nothing lies on its side.
static u32 turn_of(u32 width, u32 height) {
    if (getenv("PANEL_ROTATE")) return (u32)atoi(getenv("PANEL_ROTATE")) / 90 & 3;
    u32 props[64]; __u64 values[64];
    struct drm_mode_obj_get_properties o = {.props_ptr = TO(props), .prop_values_ptr = TO(values), .count_props = 64, .obj_id = connector, .obj_type = DRM_MODE_OBJECT_CONNECTOR};
    if (ask(DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &o) && o.count_props <= 64) for (u32 i = 0; i < o.count_props; i++) {
        struct drm_mode_get_property p = {.prop_id = props[i]};
        if (ask(DRM_IOCTL_MODE_GETPROPERTY, &p) && !strcmp(p.name, "panel orientation") && values[i] >= 1 && values[i] <= 3) return (u32[]){0, 2, 3, 1}[values[i]];   // upside down, left side up, right side up
    }
    return height > width;
}
// The game on the lower of two panels and the GamePad on the upper one, as Pocket Native's "Swapped".
static bool swapped(void) { return setting_on("BOTTOM") && setting_on("SCREENS_SWAPPED"); }
// The panel by its name, else a built in one, else any, and a CRTC no other panel is on.
static bool panel_find(void) {
    const char *top = getenv("BANANA_TOP") ? getenv("BANANA_TOP") : "DSI-2"; char name[32] = "";
    u32 crtcs[16], connectors[16], taken = 0, possible = 0, on_now[16] = {0}, size[16] = {0}, best = 0, best_at = 0;
    struct drm_mode_card_res r = {.crtc_id_ptr = TO(crtcs), .connector_id_ptr = TO(connectors), .count_crtcs = 16, .count_connectors = 16};
    if (!ask(DRM_IOCTL_MODE_GETRESOURCES, &r) || r.count_crtcs > 16 || r.count_connectors > 16) return false;
    kms |= r.count_connectors > 0;
    connector = crtc = 0;
    for (u32 i = 0; i < r.count_connectors; i++) {
        u32 encoders[8]; struct drm_mode_modeinfo modes[32];
        struct drm_mode_get_connector c = {.connector_id = connectors[i], .encoders_ptr = TO(encoders), .modes_ptr = TO(modes), .count_encoders = 8, .count_modes = 32};
        if (!ask(DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1 || !c.count_modes || c.count_modes > 32 || c.count_encoders > 8) continue;
        char its[32]; const bool inside = name_put(its, sizeof its, c.connector_type, c.connector_type_id);
        struct drm_mode_get_encoder on = {.encoder_id = c.encoder_id};
        if (c.encoder_id && ask(DRM_IOCTL_MODE_GETENCODER, &on)) on_now[i] = on.crtc_id;
        const bool first = !strcmp(its, top); const u32 rank = first || inside ? 2 + (first != swapped()) : 1;
        size[i] = modes[0].hdisplay << 16 | modes[0].vdisplay;
        if (rank <= best) continue;
        best = rank; best_at = i; connector = c.connector_id; strcpy(name, its); possible = 0;
        const struct drm_mode_modeinfo *usual = modes;
        for (u32 k = 0; k < c.count_modes; k++) if (modes[k].type & DRM_MODE_TYPE_PREFERRED) { usual = &modes[k]; break; }
        mode = *usual;                         // or the one of its size nearest 60 Hz: ROCKNIX gives the R36S 80 Hz first
        for (u32 k = 0; k < c.count_modes; k++) if (modes[k].hdisplay == usual->hdisplay && modes[k].vdisplay == usual->vdisplay && fabs(hertz(&modes[k]) - 60) < fabs(hertz(&mode) - 60) - 0.01) mode = modes[k];
        for (u32 k = 0; k < c.count_encoders; k++) { struct drm_mode_get_encoder e = {.encoder_id = encoders[k]}; if (ask(DRM_IOCTL_MODE_GETENCODER, &e)) possible |= e.possible_crtcs; }
    }
    panel_two = false; for (u32 i = 0; i < r.count_connectors; i++) panel_two |= connector && i != best_at && size[i] == size[best_at];
    panel_two &= !getenv("PANEL_SINGLE");
    if (connector) crtc = on_now[best_at];
    for (u32 i = 0; i < r.count_connectors; i++) for (u32 k = 0; k < r.count_crtcs; k++) if (i != best_at && on_now[i] && on_now[i] == crtcs[k]) taken |= 1u << k;
    for (u32 k = 0; k < r.count_crtcs && connector && !crtc; k++) if (possible & ~taken & 1u << k) crtc = crtcs[k];
    if (!connector || !crtc) return false;
    turn = turn_of(mode.hdisplay, mode.vdisplay);
    static bool said; if (!said) fprintf(stderr, "panel: %s, %ux%u at %.2f Hz%s\n", name, mode.hdisplay, mode.vdisplay, hertz(&mode), (const char *[]){"", ", turned clockwise", ", upside down", ", turned counterclockwise"}[turn]);
    said = true;
    return true;
}
// The card with a screen on it: the GPU may be another one, and come first.
static bool card_find(void) {
    for (int i = 0; i < 4 && card < 0 && !getenv("PANEL_FB"); i++) {
        char path[32]; snprintf(path, sizeof path, "/dev/dri/card%d", i);
        if ((card = open(path, O_RDWR | O_CLOEXEC)) >= 0 && !panel_find()) { close(card); card = -1; }
    }
    return card >= 0;
}
// /dev/fb0: two pages where it has room for them, one is shown while the other is written.
static struct { int file; uint8_t *memory; struct fb_var_screeninfo v; u32 line, page; bool two; } fb = {.file = -1};
static bool fb_find(void) {
    struct fb_fix_screeninfo f;
    if (kms) return false;
    if ((fb.file = open("/dev/fb0", O_RDWR | O_CLOEXEC)) < 0) return fail("/dev/fb0");
    if (ioctl(fb.file, FBIOGET_VSCREENINFO, &fb.v) || ioctl(fb.file, FBIOGET_FSCREENINFO, &f)) { fail("/dev/fb0"); close(fb.file); fb.file = -1; return false; }
    const struct fb_var_screeninfo *v = &fb.v;
    static bool said; if (!said) fprintf(stderr, "panel: /dev/fb0 (%.16s), %ux%u of %ux%u, %u bits, red at %u, %u bytes a row, %u in all\n", f.id, v->xres, v->yres, v->xres_virtual, v->yres_virtual, v->bits_per_pixel, v->red.offset, f.line_length, f.smem_len);
    said = true;
    if (v->bits_per_pixel != 32 || !v->xres || !v->yres || f.line_length < v->xres * 4 || (uint64_t)f.line_length * v->yres > f.smem_len) { fprintf(stderr, "panel: a screen of this kind isn't supported\n"); close(fb.file); fb.file = -1; return false; }
    fb.line = f.line_length; fb.two = v->yres_virtual >= 2 * v->yres && (uint64_t)f.line_length * v->yres * 2 <= f.smem_len;
    fb.page = fb.two && v->yoffset >= v->yres;
    mode = (struct drm_mode_modeinfo){.hdisplay = (__u16)v->xres, .vdisplay = (__u16)v->yres, .vrefresh = 60};
    turn = turn_of(v->xres, v->yres);
    return true;
}
static bool fb_open(Panel *p) {
    if (!fb_find()) return false;
    fb.memory = mmap(NULL, (size_t)fb.line * fb.v.yres * (1 + fb.two), PROT_READ | PROT_WRITE, MAP_SHARED, fb.file, 0);
    if (fb.memory == MAP_FAILED) return fail("can't draw on /dev/fb0");
    p->width = fb.v.xres; p->height = fb.v.yres; p->turn = turn; p->hertz = 60;
    for (int i = 0; i < PANEL_BUFFERS; i++) if (!panel_buffer_open(p, i)) return false;
    return true;
}
static uint8_t **shared;                       // the Panel's at
static uint64_t micros(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000; }
static void fb_show(int i) {
    // Some drivers wait for the refresh as they turn the page, some don't. So only where the last picture just went up.
    u32 zero = 0; if (micros() - flipped_at < 12000) ioctl(fb.file, FBIO_WAITFORVSYNC, &zero);
    if (fb.two) fb.page ^= 1;
    const uint64_t begun = micros();
    const bool swap = fb.v.red.offset == 16; const u32 width = fb.v.xres;
    for (u32 y = 0; y < fb.v.yres; y++) {
        const u32 *from = (const u32 *)(const void *)(shared[i] + (size_t)y * width * 4); u32 *to = (u32 *)(void *)(fb.memory + (size_t)(fb.page * fb.v.yres + y) * fb.line);
        if (swap) for (u32 x = 0; x < width; x++) { const u32 c = from[x]; to[x] = 255u << 24 | (c & 255) << 16 | (c & 0xff00) | (c >> 16 & 255); }
        else for (u32 x = 0; x < width; x++) to[x] = from[x] | 255u << 24;
    }
    static uint64_t copying; copying += micros() - begun;
    if (++flips % 600 == 0) { fprintf(stderr, "panel: copying took %.1f ms a picture\n", (double)copying / 600e3); copying = 0; }
    fb.v.yoffset = fb.page * fb.v.yres;
    if (fb.two && ioctl(fb.file, FBIOPAN_DISPLAY, &fb.v)) { fail("can't turn the page"); fb.two = false; fb.page ^= 1; fb_show(i); return; }   // onto the one that is up, then
    flipped_at = micros();
}

bool panel_look(u32 *width, u32 *height) {
    if (!card_find() && fb_find()) { close(fb.file); fb.file = -1; } else if (card < 0) { fprintf(stderr, "panel: no screen found yet\n"); return false; }
    *width = turn & 1 ? mode.vdisplay : mode.hdisplay; *height = turn & 1 ? mode.hdisplay : mode.vdisplay;
    if (card >= 0) close(card);
    card = -1;                                 // whoever has it open first owns the screen, and the shaders' process wants it next
    return true;
}

bool panel_buffer_open(Panel *p, int i) {
    if (fb.file >= 0) { p->fd[i] = -1; p->pitch = p->width * 4; p->size = (uint64_t)p->pitch * p->height; shared = p->at; return true; }
    struct drm_mode_create_dumb d = {.width = p->width, .height = p->height, .bpp = 32};
    if (!ask(DRM_IOCTL_MODE_CREATE_DUMB, &d)) return fail("no buffer");
    struct drm_mode_fb_cmd2 f = {.width = p->width, .height = p->height, .pixel_format = DRM_FORMAT_XBGR8888, .handles = {d.handle}, .pitches = {d.pitch}};
    if (!ask(DRM_IOCTL_MODE_ADDFB2, &f)) return fail("no framebuffer");
    struct drm_prime_handle h = {.handle = d.handle, .flags = DRM_CLOEXEC | DRM_RDWR};
    if (!ask(DRM_IOCTL_PRIME_HANDLE_TO_FD, &h)) return fail("can't share a buffer");
    frames[i] = f.fb_id; handles[i] = d.handle; p->fd[i] = h.fd; p->pitch = d.pitch; p->size = d.size;
    return true;
}
void panel_buffer_close(int i) {
    if (fb.file >= 0) return;
    struct drm_mode_destroy_dumb d = {.handle = handles[i]};
    ask(DRM_IOCTL_MODE_RMFB, &frames[i]); ask(DRM_IOCTL_MODE_DESTROY_DUMB, &d);
}
// The other panel of a dual-screen handheld, all of it as in Pocket Native (display.rs): one of the same size, on the CRTC
// it is on unless the first has that, in its own mode. PANEL_SINGLE=1 keeps to one.
static u32 second, second_crtc; static struct drm_mode_modeinfo second_mode;
// BananaOS's port launcher turns the bottom panel's light off for a port, and leaves /run/banana/panel-off for it to go
// off again after a wake-up.
static void light_panels(void) {
    if (access("/run/banana", F_OK) && !getenv("BANANA_TOP")) return;
    if (unlink("/run/banana/panel-off") && errno != ENOENT) fail("/run/banana/panel-off");
    glob_t g; if (glob("/sys/class/backlight/*/bl_power", 0, NULL, &g)) return;
    for (size_t i = 0; i < g.gl_pathc; i++) { const int f = open(g.gl_pathv[i], O_WRONLY | O_CLOEXEC); if (f < 0 || write(f, "0", 1) != 1) fail(g.gl_pathv[i]); if (f >= 0) close(f); }
    globfree(&g);
}
bool panel_second(void) {
    u32 crtcs[16], connectors[16];
    struct drm_mode_card_res r = {.crtc_id_ptr = TO(crtcs), .connector_id_ptr = TO(connectors), .count_crtcs = 16, .count_connectors = 16};
    if (card < 0 || fb.file >= 0 || getenv("PANEL_SINGLE") || !ask(DRM_IOCTL_MODE_GETRESOURCES, &r) || r.count_crtcs > 16 || r.count_connectors > 16) return false;
    for (u32 i = 0; i < r.count_connectors && !second_crtc; i++) {
        u32 encoders[8], possible = 0; struct drm_mode_modeinfo modes[32]; char its[32];
        struct drm_mode_get_connector c = {.connector_id = connectors[i], .encoders_ptr = TO(encoders), .modes_ptr = TO(modes), .count_encoders = 8, .count_modes = 32};
        if (connectors[i] == connector || !ask(DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1 || !c.count_modes || c.count_modes > 32 || c.count_encoders > 8) continue;
        if (modes[0].hdisplay != mode.hdisplay || modes[0].vdisplay != mode.vdisplay) continue;
        struct drm_mode_get_encoder on = {.encoder_id = c.encoder_id};
        if (c.encoder_id && ask(DRM_IOCTL_MODE_GETENCODER, &on) && on.crtc_id != crtc) second_crtc = on.crtc_id;
        for (u32 k = 0; k < c.count_encoders; k++) { struct drm_mode_get_encoder e = {.encoder_id = encoders[k]}; if (ask(DRM_IOCTL_MODE_GETENCODER, &e)) possible |= e.possible_crtcs; }
        for (u32 n = 0; n < r.count_crtcs && !second_crtc; n++) if (possible >> n & 1 && crtcs[n] != crtc) second_crtc = crtcs[n];
        if (!second_crtc) continue;
        second = connectors[i]; second_mode = modes[0]; name_put(its, sizeof its, c.connector_type, c.connector_type_id);
        fprintf(stderr, "panel: %s under it at %.2f Hz\n", its, hertz(&second_mode)); light_panels();
    }
    return second_crtc;
}
void panel_second_show(int i) {
    static bool on; static u32 failed;
    struct drm_mode_crtc_page_flip f = {.crtc_id = second_crtc, .fb_id = frames[i]};
    if (on && ask(DRM_IOCTL_MODE_PAGE_FLIP, &f)) return;
    const int why = errno;
    struct drm_mode_crtc c = {.set_connectors_ptr = TO(&second), .count_connectors = 1, .crtc_id = second_crtc, .fb_id = frames[i], .mode_valid = 1, .mode = second_mode};
    const bool set = ask(DRM_IOCTL_MODE_SETCRTC, &c);
    // a panel that never takes a flip leaves this the only way on, the log says why
    if ((on || !set) && ++failed % 600 == 1) fprintf(stderr, "panel: the lower one's flip failed %u times, last %s, set there instead: %d\n", failed, strerror(on ? why : errno), set);
    on |= set;
}
bool panel_open(Panel *p) {
    if (!card_find() && fb_open(p)) return true;
    if (card < 0 && (card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC)) < 0) return fail("/dev/dri/card0");
    // The menu lets go of the screen a moment after it starts a game.
    // Only busy is worth waiting for: ArkOS's kernel turns the call away where the screen is ours already, as the first to open it.
    for (int i = 0; ioctl(card, DRM_IOCTL_SET_MASTER, 0) && errno == EBUSY; i++) { if (i == 300) { fprintf(stderr, "panel: something else has the screen: start the game from the handheld's menu\n"); return false; } usleep(10000); }
    if (!panel_find()) { fprintf(stderr, "panel: no screen is connected\n"); return false; }
    if (swapped()) light_panels();
    p->width = mode.hdisplay; p->height = mode.vdisplay; p->turn = turn; p->hertz = hertz(&mode);
    for (int i = 0; i < PANEL_BUFFERS; i++) if (!panel_buffer_open(p, i)) return false;
    return true;
}
// Until the picture asked for last is up.
void panel_settle(void) {
    struct pollfd f = {card, POLLIN, 0};
    while (waiting) {
        if (poll(&f, 1, 100) <= 0) { waiting = false; break; }
        char events[256]; ssize_t n = read(card, events, sizeof events);
        for (ssize_t at = 0; at + (ssize_t)sizeof(struct drm_event) <= n;) {
            struct drm_event e; memcpy(&e, events + at, sizeof e);
            struct drm_event_vblank v;
            if (e.type == DRM_EVENT_FLIP_COMPLETE && e.length >= sizeof v && at + (ssize_t)sizeof v <= n) {
                memcpy(&v, events + at, sizeof v); waiting = false;
                const u32 up = v.sequence - last_flip;
                if (last_flip && up) held[up > 4 ? 3 : up - 1]++;
                last_flip = v.sequence; flipped_at = v.tv_sec * 1000000ull + v.tv_usec;
                if (++flips % 300 == 0) { fprintf(stderr, "panel: pictures up for 1/2/3/4+ refreshes: %u/%u/%u/%u\n", held[0], held[1], held[2], held[3]); memset(held, 0, sizeof held); }
            }
            if (e.length < sizeof e) break;
            at += e.length;
        }
    }
}
u32 panel_next(void) {
    if (!flipped_at) return 1;
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    const double since = (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3 + 500 - (double)flipped_at;   // asked for later than that before a refresh, it would miss it
    return since < 0 ? 1 : (u32)(since * hertz(&mode) / 1e6) + 1;
}
// Two steps at most: one that is late anyway goes up when it can.
void panel_hold(u32 steps) {
    if (steps < 2 || !flipped_at) return;
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    const double period = 1e6 / hertz(&mode), left = (double)flipped_at + 2 * 1001000 / 60. - period + 1000 - ((double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3);
    if (left > 0 && left < 4 * period) usleep((useconds_t)left);
}
void panel_show(int i) {
    if (fb.file >= 0) { fb_show(i); return; }
    static bool said;
    if (!lit) {
        struct drm_mode_crtc c = {.set_connectors_ptr = TO(&connector), .count_connectors = 1, .crtc_id = crtc, .fb_id = frames[i], .mode_valid = 1, .mode = mode};
        lit = ask(DRM_IOCTL_MODE_SETCRTC, &c);
        if (!lit && !said) { said = true; fail("can't light it"); }
        return;
    }
    struct drm_mode_crtc_page_flip f = {.crtc_id = crtc, .fb_id = frames[i], .flags = DRM_MODE_PAGE_FLIP_EVENT};
    waiting = ask(DRM_IOCTL_MODE_PAGE_FLIP, &f);
    if (!waiting && !said) { said = true; fail("can't flip"); }
}

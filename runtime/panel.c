// The handheld's own screen through the kernel (KMS), without a desktop: a few
// plain buffers the renderer copies its pictures into, shown at the next refresh.
// Which panel, mode and way up it is goes as in Pocket Native (display.rs).
//   BANANA_TOP=<connector>   the top panel, as BananaOS names it; else DSI-2, the RG DS's, else the first there is
//   PANEL_ROTATE=0, 90, 180 or 270   turns the picture clockwise, for a panel that doesn't say how it is mounted
#include "panel.h"
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int card = -1;
static u32 crtc, connector, turn, frames[PANEL_ALL], handles[PANEL_ALL];
static struct drm_mode_modeinfo mode;
static bool lit, waiting;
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
// The panel by its name, else a built in one, else any, and a CRTC no other panel is on.
static bool panel_find(void) {
    const char *top = getenv("BANANA_TOP") ? getenv("BANANA_TOP") : "DSI-2"; char name[32] = "";
    u32 crtcs[16], connectors[16], taken = 0, possible = 0, on_now[16] = {0}, best = 0, best_at = 0;
    struct drm_mode_card_res r = {.crtc_id_ptr = TO(crtcs), .connector_id_ptr = TO(connectors), .count_crtcs = 16, .count_connectors = 16};
    if (!ask(DRM_IOCTL_MODE_GETRESOURCES, &r) || r.count_crtcs > 16 || r.count_connectors > 16) return false;
    connector = crtc = 0;
    for (u32 i = 0; i < r.count_connectors; i++) {
        u32 encoders[8]; struct drm_mode_modeinfo modes[32];
        struct drm_mode_get_connector c = {.connector_id = connectors[i], .encoders_ptr = TO(encoders), .modes_ptr = TO(modes), .count_encoders = 8, .count_modes = 32};
        if (!ask(DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1 || !c.count_modes || c.count_modes > 32 || c.count_encoders > 8) continue;
        char its[32]; const bool inside = name_put(its, sizeof its, c.connector_type, c.connector_type_id);
        struct drm_mode_get_encoder on = {.encoder_id = c.encoder_id};
        if (c.encoder_id && ask(DRM_IOCTL_MODE_GETENCODER, &on)) on_now[i] = on.crtc_id;
        const u32 rank = !strcmp(its, top) ? 3 : inside ? 2 : 1;
        if (rank <= best) continue;
        best = rank; best_at = i; connector = c.connector_id; strcpy(name, its); possible = 0;
        const struct drm_mode_modeinfo *usual = modes;
        for (u32 k = 0; k < c.count_modes; k++) if (modes[k].type & DRM_MODE_TYPE_PREFERRED) { usual = &modes[k]; break; }
        mode = *usual;                         // or the one of its size nearest 60 Hz: ROCKNIX gives the R36S 80 Hz first
        for (u32 k = 0; k < c.count_modes; k++) if (modes[k].hdisplay == usual->hdisplay && modes[k].vdisplay == usual->vdisplay && fabs(hertz(&modes[k]) - 60) < fabs(hertz(&mode) - 60) - 0.01) mode = modes[k];
        for (u32 k = 0; k < c.count_encoders; k++) { struct drm_mode_get_encoder e = {.encoder_id = encoders[k]}; if (ask(DRM_IOCTL_MODE_GETENCODER, &e)) possible |= e.possible_crtcs; }
    }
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
    for (int i = 0; i < 4 && card < 0; i++) {
        char path[32]; snprintf(path, sizeof path, "/dev/dri/card%d", i);
        if ((card = open(path, O_RDWR | O_CLOEXEC)) >= 0 && !panel_find()) { close(card); card = -1; }
    }
    return card >= 0;
}
bool panel_look(u32 *width, u32 *height) {
    if (!card_find()) { fprintf(stderr, "panel: no screen found yet\n"); return false; }
    *width = turn & 1 ? mode.vdisplay : mode.hdisplay; *height = turn & 1 ? mode.hdisplay : mode.vdisplay;
    return true;
}

bool panel_buffer_open(Panel *p, int i) {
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
    struct drm_mode_destroy_dumb d = {.handle = handles[i]};
    ask(DRM_IOCTL_MODE_RMFB, &frames[i]); ask(DRM_IOCTL_MODE_DESTROY_DUMB, &d);
}
bool panel_open(Panel *p) {
    if (!card_find() && (card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC)) < 0) return fail("/dev/dri/card0");
    // The menu lets go of the screen a moment after it starts a game.
    // Only busy is worth waiting for: ArkOS's kernel turns the call away where the screen is ours already, as the first to open it.
    for (int i = 0; ioctl(card, DRM_IOCTL_SET_MASTER, 0) && errno == EBUSY; i++) { if (i == 300) { fprintf(stderr, "panel: something else has the screen: start the game from the handheld's menu\n"); return false; } usleep(10000); }
    if (!panel_find()) { fprintf(stderr, "panel: no screen is connected\n"); return false; }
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

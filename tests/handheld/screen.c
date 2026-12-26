// Stands in for a handheld's screens on a PC (LD_PRELOAD), so that panel.c and the Vulkan renderer run as they do there.
//   gcc -O1 -shared -fPIC tests/handheld/screen.c -lgbm -pthread -o build/fake-screen.so
//   LD_PRELOAD=$PWD/build/fake-screen.so PANEL=1 VULKAN=libvulkan.so.1 SPIRV=build/spirv build/x64/mk8 build/gen/image.bin build/content <save>
//   PANELS=<name>:<w>x<h>@<Hz>[/<Hz>...][:<orientation>],...   the connected ones, the preferred mode first; orientation as the kernel's 0 to 3
//   CARD=1            the screens are on card1, card0 is a GPU without any
//   TAKEN=n           somebody else has them for the first n tries
//   PANEL_SHOT=<file>:<n>   the n-th picture that is up, as a .ppm, the way the panel gets it
//   PANEL_SHOT=<name>:<n>-<m>   all from the n-th to the m-th, as <name>-<number>-<buffer>.ppm; buffers above 5 hold made pictures
// Never touches the PC's own screens: the pictures' memory comes from the first render node.
#define _GNU_SOURCE
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
enum { MOST = 4, BOS = 64 };
static struct { char name[16]; int kind, number, modes, hz[4], w, h, way; } panels[MOST];
static int count, screen = -1, empty = -1, events, refused;
static struct gbm_device *gpu; static struct gbm_bo *bos[BOS]; static int made = 1;
static unsigned lit_crtc, up, next_up, shows; static int rate = 60; static bool asked;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void shot(struct gbm_bo *b) {
    static int at = -1, to; static char path[300]; const char *e = getenv("PANEL_SHOT"), *c = e ? strrchr(e, ':') : NULL;
    if (at < 0) { at = c ? atoi(c + 1) : 0; to = c && strchr(c, '-') ? atoi(strchr(c, '-') + 1) : 0; if (c) snprintf(path, sizeof path, "%.*s", (int)(c - e), e); }
    if (!at || (int)shows < at || (int)shows > (to ? to : at)) return;
    if (to) snprintf(path, sizeof path, "%.*s-%05u-%u.ppm", (int)(c - e), e, shows, up);
    const unsigned w = gbm_bo_get_width(b), h = gbm_bo_get_height(b); unsigned pitch; void *map = NULL;
    const unsigned char *p = gbm_bo_map(b, 0, 0, w, h, GBM_BO_TRANSFER_READ, &pitch, &map); FILE *f = p ? fopen(path, "wb") : NULL;
    if (!f) { fprintf(stderr, "fake: no shot\n"); return; }
    fprintf(f, "P6 %u %u 255\n", w, h);
    static unsigned char row[3 * 8192];
    for (unsigned y = 0; y < h; y++) { for (unsigned x = 0; x < w; x++) memcpy(row + x * 3, p + y * pitch + x * 4, 3); fwrite(row, 3, w, f); }
    fclose(f); gbm_bo_unmap(b, map); if (!to) fprintf(stderr, "fake: shot %s\n", path);
}
static void *refresh(void *unused) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); (void)unused;
    for (unsigned n = 1;; n++) {
        t.tv_nsec += 1000000000 / rate; if (t.tv_nsec >= 1000000000) { t.tv_nsec -= 1000000000; t.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL);
        pthread_mutex_lock(&lock); const bool flip = asked; if (flip) { up = next_up; asked = false; } pthread_mutex_unlock(&lock);
        if (!flip) continue;
        shows++; shot(bos[up]);
        const struct drm_event_vblank v = {{DRM_EVENT_FLIP_COMPLETE, sizeof v}, 0, (unsigned)t.tv_sec, (unsigned)(t.tv_nsec / 1000), n, lit_crtc};
        if (write(events, &v, sizeof v) != sizeof v) perror("fake");
    }
    return NULL;
}
static void begin(void) {
    char text[300]; snprintf(text, sizeof text, "%s", getenv("PANELS") ? getenv("PANELS") : "DSI-2:640x480@60");
    static const struct { const char *name; int kind; } kinds[] = {{"HDMI-A-", 11}, {"DSI-", 16}, {"DPI-", 17}, {"eDP-", 14}};
    for (char *s, *rest = text; (s = strsep(&rest, ",")) && count < MOST; count++) {
        char *size = strchr(s, ':'), *way, *hz; if (!size) break;
        *size++ = 0; snprintf(panels[count].name, sizeof panels[count].name, "%s", s);
        for (int i = 0; i < 4; i++) if (!strncmp(s, kinds[i].name, strlen(kinds[i].name))) { panels[count].kind = kinds[i].kind; panels[count].number = atoi(s + strlen(kinds[i].name)); }
        if ((way = strchr(size, ':'))) { *way++ = 0; panels[count].way = atoi(way); }
        hz = strchr(size, '@'); if (!hz) break;
        *hz++ = 0; sscanf(size, "%dx%d", &panels[count].w, &panels[count].h);
        for (char *one; (one = strsep(&hz, "/")) && panels[count].modes < 4;) panels[count].hz[panels[count].modes++] = atoi(one);
    }
}
static int opened(const char *path) {
    int two[2]; const int at = getenv("CARD") ? atoi(getenv("CARD")) : 0, n = path[13] - '0';
    if (n > at) { errno = ENOENT; return -1; }
    if (pipe2(two, O_CLOEXEC)) return -1;
    if (n < at) { empty = two[0]; return empty; }
    screen = two[0]; events = two[1]; if (!count) begin();
    return screen;
}
static int fake(unsigned long what, void *with) {
#define IS(name) if (what == name)
    IS(DRM_IOCTL_SET_MASTER) { if (refused < (getenv("TAKEN") ? atoi(getenv("TAKEN")) : 0)) { refused++; errno = EBUSY; return -1; } return 0; }
    IS(DRM_IOCTL_MODE_GETRESOURCES) {
        struct drm_mode_card_res *r = with; unsigned *c = (void *)(uintptr_t)r->crtc_id_ptr, *k = (void *)(uintptr_t)r->connector_id_ptr;
        for (int i = 0; i < 2 && c && i < (int)r->count_crtcs; i++) c[i] = 50 + (unsigned)i;
        for (int i = 0; i < count && k && i < (int)r->count_connectors; i++) k[i] = 100 + (unsigned)i;
        r->count_crtcs = 2; r->count_connectors = (unsigned)count; return 0;
    }
    IS(DRM_IOCTL_MODE_GETCONNECTOR) {
        struct drm_mode_get_connector *c = with; const int p = (int)c->connector_id - 100; struct drm_mode_modeinfo *m = (void *)(uintptr_t)c->modes_ptr;
        for (int i = 0; i < panels[p].modes && i < (int)c->count_modes; i++) {
            m[i] = (struct drm_mode_modeinfo){.hdisplay = (unsigned short)panels[p].w, .vdisplay = (unsigned short)panels[p].h, .htotal = (unsigned short)(panels[p].w + 100), .vtotal = (unsigned short)(panels[p].h + 20), .vrefresh = (unsigned)panels[p].hz[i], .type = i ? 0 : DRM_MODE_TYPE_PREFERRED};
            m[i].clock = m[i].htotal * m[i].vtotal * m[i].vrefresh / 1000;
        }
        if (c->count_encoders) *(unsigned *)(uintptr_t)c->encoders_ptr = 200 + (unsigned)p;
        c->count_modes = (unsigned)panels[p].modes; c->count_encoders = 1; c->encoder_id = 0; c->connection = 1; c->connector_type = (unsigned)panels[p].kind; c->connector_type_id = (unsigned)panels[p].number; return 0;
    }
    IS(DRM_IOCTL_MODE_GETENCODER) { ((struct drm_mode_get_encoder *)with)->crtc_id = 0; ((struct drm_mode_get_encoder *)with)->possible_crtcs = 3; return 0; }
    IS(DRM_IOCTL_MODE_OBJ_GETPROPERTIES) { struct drm_mode_obj_get_properties *o = with; *(unsigned *)(uintptr_t)o->props_ptr = 7; *(unsigned long long *)(uintptr_t)o->prop_values_ptr = (unsigned long long)panels[o->obj_id - 100].way; o->count_props = 1; return 0; }
    IS(DRM_IOCTL_MODE_GETPROPERTY) { strcpy(((struct drm_mode_get_property *)with)->name, "panel orientation"); return 0; }
    IS(DRM_IOCTL_MODE_CREATE_DUMB) {
        struct drm_mode_create_dumb *d = with;
        if (!gpu) gpu = gbm_create_device(open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC));
        struct gbm_bo *b = gpu ? gbm_bo_create(gpu, d->width, d->height, GBM_FORMAT_XBGR8888, GBM_BO_USE_LINEAR) : NULL;
        int at = 1; while (at < made && bos[at]) at++;
        if (!b || at == BOS) { errno = ENOMEM; return -1; }
        if (at == made) made++;
        bos[at] = b; d->handle = (unsigned)at; d->pitch = gbm_bo_get_stride(b); d->size = (unsigned long long)d->pitch * d->height; return 0;
    }
    IS(DRM_IOCTL_MODE_RMFB) return 0;
    IS(DRM_IOCTL_MODE_DESTROY_DUMB) {
        const unsigned h = ((struct drm_mode_destroy_dumb *)with)->handle;
        pthread_mutex_lock(&lock); if (h == up || (asked && h == next_up)) fprintf(stderr, "fake: buffer %u is still in use, bad display\n", h); gbm_bo_destroy(bos[h]); bos[h] = NULL; pthread_mutex_unlock(&lock);
        fprintf(stderr, "fake: buffer %u given back\n", h); return 0;
    }
    IS(DRM_IOCTL_MODE_ADDFB2) { struct drm_mode_fb_cmd2 *f = with; f->fb_id = f->handles[0]; return 0; }
    IS(DRM_IOCTL_PRIME_HANDLE_TO_FD) { struct drm_prime_handle *h = with; h->fd = gbm_bo_get_fd(bos[h->handle]); return h->fd < 0 ? -1 : 0; }
    IS(DRM_IOCTL_MODE_SETCRTC) {
        const struct drm_mode_crtc *c = with; const unsigned p = *(unsigned *)(uintptr_t)c->set_connectors_ptr - 100;
        lit_crtc = c->crtc_id; up = c->fb_id; rate = (int)c->mode.vrefresh; fprintf(stderr, "fake: %s lit at %d Hz by crtc %u\n", panels[p].name, rate, c->crtc_id);
        pthread_t t; return pthread_create(&t, NULL, refresh, NULL);
    }
    IS(DRM_IOCTL_MODE_PAGE_FLIP) {
        const struct drm_mode_crtc_page_flip *f = with; int r = 0;
        pthread_mutex_lock(&lock); if (asked) { errno = EBUSY; r = -1; } else { next_up = f->fb_id; asked = true; } pthread_mutex_unlock(&lock); return r;
    }
    errno = EINVAL; return -1;
}
int ioctl(int fd, unsigned long what, ...) {
    va_list l; va_start(l, what); void *with = va_arg(l, void *); va_end(l);
    if (fd >= 0 && fd == screen) return fake(what, with);
    if (fd >= 0 && fd == empty) { if (what == DRM_IOCTL_MODE_GETRESOURCES) memset(with, 0, sizeof(struct drm_mode_card_res)); return 0; }
    return (int)syscall(SYS_ioctl, fd, what, with);
}
static int open_as(const char *path, int flags, unsigned mode) { return !strncmp(path, "/dev/dri/card", 13) ? opened(path) : (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode); }
int open(const char *path, int flags, ...) { va_list l; va_start(l, flags); const unsigned mode = va_arg(l, unsigned); va_end(l); return open_as(path, flags, mode); }
int open64(const char *path, int flags, ...) { va_list l; va_start(l, flags); const unsigned mode = va_arg(l, unsigned); va_end(l); return open_as(path, flags, mode); }

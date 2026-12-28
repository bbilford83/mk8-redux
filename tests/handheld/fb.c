// Stands in for /dev/fb0 on a handheld without KMS (LD_PRELOAD), for panel.c. There are no cards then.
//   gcc -O1 -shared -fPIC tests/handheld/fb.c -o build/fake-fb.so
//   FB=<w>x<h>   its size; FB_PAGES=1 for no second page (2); FB_RED=0 for red first (16)
//   FB_STUCK=1   turning the page fails; the shot is of page 0 at the end
//   FB_SHOT=<file>   what is shown after each picture, as a .ppm
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/ioctl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
static int fb = -1; static unsigned w, h, pages, red, line;
static int number(const char *name, int usual) { return getenv(name) ? atoi(getenv(name)) : usual; }
static int opened(void) {
    if (!getenv("FB") || sscanf(getenv("FB"), "%ux%u", &w, &h) != 2) { errno = ENOENT; return -1; }
    pages = (unsigned)number("FB_PAGES", 2); red = (unsigned)number("FB_RED", 16); line = w * 4 + 64;   // rows longer than the picture
    fb = memfd_create("fb", MFD_CLOEXEC); return ftruncate(fb, (off_t)line * h * pages) ? -1 : fb;
}
static void shot(unsigned top) {
    FILE *f = getenv("FB_SHOT") ? fopen(getenv("FB_SHOT"), "wb") : NULL; if (!f) return;
    unsigned char *p = mmap(NULL, (size_t)line * h * pages, PROT_READ, MAP_SHARED, fb, 0); unsigned clear = 0;
    fprintf(f, "P6 %u %u 255\n", w, h);
    for (unsigned y = top; y < top + h; y++) for (unsigned x = 0; x < w; x++) { unsigned c; memcpy(&c, p + (size_t)y * line + x * 4, 4); clear += c >> 24 != 255; fputc(c >> red & 255, f); fputc(c >> 8 & 255, f); fputc(c >> (16 - red) & 255, f); }
    fclose(f); munmap(p, (size_t)line * h * pages); fprintf(stderr, "fake: picture at row %u, %u pixels see-through\n", top, clear);
}
__attribute__((destructor)) static void last(void) { if (fb >= 0 && getenv("FB_STUCK")) shot(0); }
int ioctl(int fd, unsigned long what, ...) {
    va_list l; va_start(l, what); void *with = va_arg(l, void *); va_end(l);
    if (fd < 0 || fd != fb) return (int)syscall(SYS_ioctl, fd, what, with);
    if (what == FBIOGET_VSCREENINFO) { *(struct fb_var_screeninfo *)with = (struct fb_var_screeninfo){.xres = w, .yres = h, .xres_virtual = w, .yres_virtual = h * pages, .bits_per_pixel = 32, .red = {red, 8, 0}, .green = {8, 8, 0}, .blue = {16 - red, 8, 0}}; return 0; }
    if (what == FBIOGET_FSCREENINFO) { *(struct fb_fix_screeninfo *)with = (struct fb_fix_screeninfo){.id = "fake", .smem_len = line * h * pages, .line_length = line}; return 0; }
    if (what == FBIOPAN_DISPLAY && getenv("FB_STUCK")) { errno = EINVAL; return -1; }
    if (what == FBIOPAN_DISPLAY) { shot(((struct fb_var_screeninfo *)with)->yoffset); return 0; }
    if (what == FBIO_WAITFORVSYNC) return usleep(8000);
    errno = EINVAL; return -1;
}
static int open_as(const char *path, int flags, unsigned mode) { if (!strncmp(path, "/dev/dri/", 9)) { errno = ENOENT; return -1; } return !strcmp(path, "/dev/fb0") ? opened() : (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode); }
int open(const char *path, int flags, ...) { va_list l; va_start(l, flags); const unsigned mode = va_arg(l, unsigned); va_end(l); return open_as(path, flags, mode); }
int open64(const char *path, int flags, ...) { va_list l; va_start(l, flags); const unsigned mode = va_arg(l, unsigned); va_end(l); return open_as(path, flags, mode); }

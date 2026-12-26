// gpucount <seconds> [node]: the Mali-G52's own counters, over everything that runs on it, as millions a second.
// Needs panfrost's unstable_ioctls (echo Y > /sys/module/panfrost/parameters/unstable_ioctls, and N after).
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include "g52_counters.h"
struct enable { uint32_t enable, set; };
struct dump { uint64_t to; };
#define ENABLE _IOW('d', 0x40 + 0x06, struct enable)
#define DUMP _IOW('d', 0x40 + 0x07, struct dump)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
int main(int argc, char **argv) {
    const int seconds = argc > 1 ? atoi(argv[1]) : 5, fd = open(argc > 2 ? argv[2] : "/dev/dri/renderD128", O_RDWR);
    if (fd < 0) { perror("open"); return 1; }
    if (ioctl(fd, ENABLE, &(struct enable){1, 0})) { perror("enable"); return 1; }
    static uint32_t v[64 * 64]; static uint64_t sum[4][64]; struct dump d = {(uint64_t)(uintptr_t)v};
    if (ioctl(fd, DUMP, &d)) { perror("dump"); return 1; }      // from here on
    const double start = now();
    for (int s = 0; s < seconds * 2; s++) {                     // twice a second: they have 32 bits
        nanosleep(&(struct timespec){0, 500000000}, NULL);
        memset(v, 0, sizeof v);
        if (ioctl(fd, DUMP, &d)) { perror("dump"); break; }
        for (int b = 0; b < 4; b++) for (int i = 4; i < 64; i++) sum[b][i] += v[b * 64 + i];   // one L2, one core
    }
    const double took = now() - start;
    ioctl(fd, ENABLE, &(struct enable){0, 0});
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) printf("%u %-28s %10.3f\n", names[i].block, names[i].name, (double)sum[names[i].block][names[i].at] / took / 1e6);
    return 0;
}

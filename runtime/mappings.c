// Mesa's Panfrost driver (Mali on Linux) unmaps every temporary GPU buffer when
// a pass is done with it and maps it again for the next: some 160 times a frame,
// each with its page faults. These stand in front of libc's calls for the
// driver and keep a buffer mapped until it is really closed. (The linker exports
// them by itself, as libc has functions of the same names.)
#if defined(__aarch64__) && !defined(__ANDROID__)
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

enum { GEM_CLOSE = 0x40086409, TO_FD = 0xc00c642d, FROM_FD = 0xc00c642e, PANFROST_SUBMIT = 0x40, PANFROST_MMAP_BO = 0xc0106443, BUFFERS = 1 << 14 };
// By handle, which the kernel gives out from 1 up.
static struct { uint64_t offset; void *at; size_t size; int fd; bool idle; } buffers[BUFFERS];
static uint32_t highest;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

// Every pass PanVK sends names all the memory of its frame, some 270 buffers,
// and the kernel looks at each: 28 ms a frame on the RG DS. It only needs to
// know the ones other programs use too. The renderer waits for a frame's fence
// before it gives anything of it back, so ours are safe unnamed. Not so with
// OpenGL's driver, which asks the kernel whether a buffer is still in use.
bool buffers_unnamed;
static bool shared[BUFFERS];
static int submit(int fd, unsigned long request, void *p) {
    struct { uint64_t jc, in; uint32_t in_count, out; uint64_t handles; uint32_t count, needs; uint64_t newer[3]; } a;
    memcpy(&a, p, request >> 16 & 0x3fff);
    const uint32_t *all = (const uint32_t *)(uintptr_t)a.handles; uint32_t keep[64], n = 0;
    for (uint32_t i = 0; i < a.count; i++) if (all[i] >= BUFFERS || shared[all[i]]) { if (n == 64) return (int)syscall(SYS_ioctl, fd, request, p); keep[n++] = all[i]; }
    a.handles = (uintptr_t)keep; a.count = n;
    return (int)syscall(SYS_ioctl, fd, request, &a);
}
static void drop(uint32_t handle) {
    if (buffers[handle].at && buffers[handle].idle) syscall(SYS_munmap, buffers[handle].at, buffers[handle].size);
    memset(&buffers[handle], 0, sizeof buffers[handle]);
}
int ioctl(int fd, unsigned long request, ...) {
    va_list list;
    va_start(list, request);
    void *p = va_arg(list, void *);
    va_end(list);
    if ((uint32_t)request == GEM_CLOSE && *(uint32_t *)p < BUFFERS) {
        uint32_t handle = *(uint32_t *)p;
        pthread_mutex_lock(&lock);
        if (buffers[handle].fd == fd) drop(handle);       // before the handle and offset can be given out again
        shared[handle] = false;
        pthread_mutex_unlock(&lock);
    }
    if (buffers_unnamed && (request >> 8 & 255) == 'd' && (request & 255) == PANFROST_SUBMIT && (request >> 16 & 0x3fff) >= 40 && (request >> 16 & 0x3fff) <= 64) return submit(fd, request, p);
    int result = (int)syscall(SYS_ioctl, fd, request, p);
    if (((uint32_t)request == TO_FD || (uint32_t)request == FROM_FD) && !result && *(uint32_t *)p < BUFFERS) shared[*(uint32_t *)p] = true;
    if ((uint32_t)request == PANFROST_MMAP_BO && !result) {
        const struct { uint32_t handle, flags; uint64_t offset; } *b = p;
        if (b->handle < BUFFERS) {
            pthread_mutex_lock(&lock);
            // The kernel may throw away the content of a buffer nobody needs and give
            // its offset to another one, long before the first is closed.
            for (uint32_t i = 1; i < highest; i++) if (i != b->handle && buffers[i].offset == b->offset && buffers[i].fd == fd) drop(i);
            if (buffers[b->handle].offset != b->offset || buffers[b->handle].fd != fd) { drop(b->handle); buffers[b->handle].offset = b->offset; buffers[b->handle].fd = fd; }
            if (b->handle >= highest) highest = b->handle + 1;
            pthread_mutex_unlock(&lock);
        }
    }
    return result;
}
void *mmap64(void *at, size_t size, int protection, int flags, int fd, off64_t offset) {
    uint32_t handle = 0;
    if (fd >= 0 && offset && highest) {
        pthread_mutex_lock(&lock);
        for (uint32_t i = 1; i < highest; i++) if (buffers[i].offset == (uint64_t)offset && buffers[i].fd == fd) { handle = i; break; }
        if (handle && buffers[handle].at && buffers[handle].idle && buffers[handle].size == size) {
            buffers[handle].idle = false;
            at = buffers[handle].at;
            pthread_mutex_unlock(&lock);
            return at;
        }
        pthread_mutex_unlock(&lock);
    }
    void *result = (void *)syscall(SYS_mmap, at, size, protection, flags, fd, offset);
    if (handle && result != MAP_FAILED) {
        pthread_mutex_lock(&lock);
        if (!buffers[handle].at) { buffers[handle].at = result; buffers[handle].size = size; buffers[handle].idle = false; }
        pthread_mutex_unlock(&lock);
    }
    return result;
}
int munmap(void *at, size_t size) {
    if (highest) {
        pthread_mutex_lock(&lock);
        for (uint32_t i = 1; i < highest; i++) if (buffers[i].at == at && buffers[i].size == size) {
            buffers[i].idle = true;
            pthread_mutex_unlock(&lock);
            return 0;
        }
        pthread_mutex_unlock(&lock);
    }
    return (int)syscall(SYS_munmap, at, size);
}
#else
typedef int nothing_to_do;
#endif

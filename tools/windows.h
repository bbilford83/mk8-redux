// What tools/makeshaders.c uses of a Unix, for the kit on Windows.
#pragma once
#define __USE_MINGW_ANSI_STDIO 1                // Windows' own printf rounds some numbers another way: other texts, other names
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define UNUSED __attribute__((unused))
#define O_CLOEXEC O_BINARY
#define _SC_NPROCESSORS_ONLN 0
#define CLOCK_MONOTONIC 0
static UNUSED void clock_gettime(int what, struct timespec *t) { const ULONGLONG now = GetTickCount64(); (void)what; t->tv_sec = (time_t)(now / 1000); t->tv_nsec = (long)(now % 1000 * 1000000); }
static UNUSED long sysconf(int what) { (void)what; return (long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS); }
static UNUSED char *stpcpy(char *to, const char *from) { const size_t n = strlen(from); memcpy(to, from, n + 1); return to + n; }
#define rename(from, to) (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) ? 0 : (errno = EIO, -1))
static UNUSED ssize_t pwrite(int file, const void *from, size_t n, long long at) {
    OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)}; DWORD done;
    if (WriteFile((HANDLE)_get_osfhandle(file), from, (DWORD)n, &done, &o)) return done;
    errno = GetLastError() == ERROR_DISK_FULL ? ENOSPC : EIO; return -1;
}

typedef SRWLOCK pthread_mutex_t; typedef HANDLE pthread_t;
#define PTHREAD_MUTEX_INITIALIZER SRWLOCK_INIT
#define pthread_mutex_lock AcquireSRWLockExclusive
#define pthread_mutex_unlock ReleaseSRWLockExclusive
typedef struct { void *(*run)(void *); void *with; } ThreadStart;
static UNUSED unsigned __stdcall thread_run(void *p) { const ThreadStart s = *(ThreadStart *)p; free(p); s.run(s.with); return 0; }
static UNUSED int pthread_create(pthread_t *t, const void *how, void *(*run)(void *), void *with) {
    ThreadStart *s = malloc(sizeof *s); (void)how; if (!s) return ENOMEM;
    *s = (ThreadStart){run, with}; *t = (HANDLE)_beginthreadex(NULL, 8 << 20, thread_run, s, 0, NULL);   // a Linux thread's stack; Windows gives 1 MB
    if (!*t) free(s);
    return *t ? 0 : EAGAIN;
}
static UNUSED void pthread_join(pthread_t t, void **unused) { (void)unused; WaitForSingleObject(t, INFINITE); CloseHandle(t); }

// A file "mapped" is read whole.
enum { PROT_READ = 1, MAP_PRIVATE = 2 };
#define MAP_FAILED ((void *)-1)
static UNUSED void *mmap(void *at, size_t size, int may, int how, int file, long long from) {
    char *p = malloc(size); size_t done = 0; (void)at; (void)may; (void)how; (void)from;
    while (p && done < size) { const int n = read(file, p + done, (unsigned)(size - done)); if (n <= 0) { free(p); p = NULL; } else done += (size_t)n; }
    return p ? p : MAP_FAILED;
}
static UNUSED void munmap(void *p, size_t size) { (void)size; free(p); }

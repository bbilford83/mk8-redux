// The Makefile puts this before each file of the runtime on Android: what an app does in another way. See app.c.
#pragma once
#define _GNU_SOURCE
#define VK_USE_PLATFORM_ANDROID_KHR
#include <malloc.h>
#include <stdlib.h>
#include <unistd.h>
#define malloc_trim(n) mallopt(M_PURGE, 0)
// The game is a library in the app's process: ending goes through its activity, and so does starting again.
void app_exit(int code) __attribute__((noreturn));
int app_execv(const char *path, char *const *words);
const char *app_program(void);
#define exit app_exit
#define _exit app_exit
#define execv app_execv
#define THIS_FILE app_program()                  // the file the program is in
#define SOUND_LIBRARY "libmk8.so"              // app.c has the few functions sound.c wants of ALSA

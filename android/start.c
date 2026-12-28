// libstart.so, which Game.java loads: it loads the game's library, always at the same place in memory. A saved state
// holds addresses in the program and is only good there.
#define _GNU_SOURCE
#include <android/dlext.h>
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <sys/mman.h>

#define PLACE ((void *)0x2800000000)           // after the guest's memory and stacks, see memory.c and state.c
enum { ROOM = 256 << 20 };
jint JNI_OnLoad(JavaVM *vm, void *unused) {
    (void)unused; JNIEnv *env;
    if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6)) return JNI_ERR;
    const android_dlextinfo how = {.flags = ANDROID_DLEXT_RESERVED_ADDRESS, .reserved_addr = PLACE, .reserved_size = ROOM};
    void *room = mmap(PLACE, ROOM, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    void *game = room == PLACE ? android_dlopen_ext("libmk8.so", RTLD_NOW, &how) : NULL;
    if (!game && room != PLACE) game = dlopen("libmk8.so", RTLD_NOW);   // plays, but saved states won't load the next time
    jint (*load)(JavaVM *, JNIEnv *) = game ? (jint (*)(JavaVM *, JNIEnv *))dlsym(game, "app_load") : NULL;
    if (!load) { __android_log_print(ANDROID_LOG_ERROR, "mk8", "%s", dlerror()); return JNI_ERR; }
    return load(vm, env);
}

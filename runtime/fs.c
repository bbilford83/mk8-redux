// The game's files, from its unpacked folders, and its saves.
#include "runtime.h"
#include "pager.h"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

enum { FS_END = -2, FS_NOT_FOUND = -6, FS_ERROR = -0x400, DIRECTORY = 0x80000000 };
static const char *content_dir, *save_dir;
typedef struct { FILE *file; DIR *dir; char path[512]; bool writes; long at; } Open;   // at: in a state, the place in the file, or the names read
KEPT static Open open_files[512];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void fs_init(const char *content, const char *save) { content_dir = content; save_dir = save; mkdir(save, 0755);
    char common[512]; if (snprintf(common, sizeof common, "%s/common", save) < (int)sizeof common) mkdir(common, 0755);
}

bool host_path(char *out, size_t size, const char *path) {
    while (*path == '/') path++;
    const char *root = NULL;
    if (!strncmp(path, "vol/content", 11)) { root = content_dir; path += 11; }
    else if (!strncmp(path, "vol/save", 8)) { root = save_dir; path += 8; }
    else if (strncmp(path, "vol/", 4)) { root = content_dir; path = path - 1; if (*path != '/') path++; }
    if (!root || strstr(path, "..")) return false;
    return snprintf(out, size, "%s/%s", root, path) < (int)size;
}
static u32 take_slot(FILE *f, DIR *d, const char *path, bool writes) {
    pthread_mutex_lock(&lock);
    u32 i = 1;
    while (i < 512 && (open_files[i].file || open_files[i].dir)) i++;
    if (i < 512) { open_files[i].file = f; open_files[i].dir = d; open_files[i].writes = writes; open_files[i].at = 0; snprintf(open_files[i].path, 512, "%s", path); }
    pthread_mutex_unlock(&lock);
    return i < 512 ? i : 0;
}
void files_note(void) { for (int i = 0; i < 512; i++) if (open_files[i].file) { fflush(open_files[i].file); open_files[i].at = ftell(open_files[i].file); } }
void files_again(void) {                       // one that's gone reads as an error
    for (Open *o = open_files; o < open_files + 512; o++) {
        if (o->file) { o->file = fopen(o->path, o->writes ? "r+b" : "rb"); if (o->file) fseek(o->file, o->at, SEEK_SET); else perror(o->path); }
        if (o->dir) { o->dir = opendir(o->path); for (long n = 0; o->dir && n < o->at; n++) readdir(o->dir); }
    }
    movie_again();
}
static Open *slot(u32 h) { static Open none; return h && h < 512 ? &open_files[h] : &none; }

// The game's save goes to a file beside it, which takes its place when whole: a power cut leaves the
// old one. And its checksum is made from what was written: the game sometimes changes a byte after
// making it (1 in 4 new saves here), and would throw such a save away at the next start.
static bool save_new(const char *path) { size_t n = strlen(path); return n > 16 && !strcmp(path + n - 16, "userdata.dat.new"); }
static void save_done(const char *path) {
    static u8 all[1 << 16];
    char real[512];
    FILE *f = fopen(path, "r+b");
    size_t n = f ? fread(all, 1, sizeof all, f) : 0;
    bool good = n > 0x48 && n < sizeof all && !memcmp(all, "CTUS", 4) && n == ((size_t)all[8] << 24 | all[9] << 16 | all[10] << 8 | all[11]);
    u32 sum = ~0u;
    for (size_t i = 0x48; good && i < n; i++) { sum ^= all[i]; for (int k = 0; k < 8; k++) sum = sum >> 1 ^ (sum & 1 ? 0xedb88320 : 0); }
    u8 be[4] = {~sum >> 24, ~sum >> 16, ~sum >> 8, ~sum};
    good = good && !fseek(f, 0x38, SEEK_SET) && fwrite(be, 4, 1, f) == 1 && !fflush(f) && !fsync(fileno(f));
    if (f) fclose(f);
    snprintf(real, sizeof real, "%.*s", (int)strlen(path) - 4, path);
    if (!good || rename(path, real)) fprintf(stderr, "save: %s wasn't written whole, the old one stays\n", real);
}
static s32 open_file(u8 *m, const char *guest, const char *mode, u32 out) {
    char path[512];
    struct stat s;
    if (!host_path(path, sizeof path, guest)) return FS_NOT_FOUND;
    bool writes = mode[0] != 'r' || strchr(mode, '+');
    if (writes && strncmp(path, save_dir, strlen(save_dir))) return FS_ERROR;
    if (!writes && (stat(path, &s) || S_ISDIR(s.st_mode))) { if (verbose) fprintf(stderr, "no file %s\n", guest); return FS_NOT_FOUND; }
    size_t n = strlen(path);
    if (mode[0] == 'w' && n > 12 && n + 5 < sizeof path && !strcmp(path + n - 12, "userdata.dat")) strcpy(path + n, ".new");
    FILE *f = fopen(path, mode);
    if (!f) return FS_NOT_FOUND;
    if (verbose) fprintf(stderr, "open %s\n", guest);
    S32(out, take_slot(f, NULL, path, writes));
    return 0;
}
static void put_stat(u8 *m, u32 out, const struct stat *s) {
    memset(m + out, 0, 0x64);
    S32(out, S_ISDIR(s->st_mode) ? DIRECTORY : 0);
    S32(out + 4, 0x666);
    S32(out + 0x10, (u32)s->st_size);
    S32(out + 0x14, (u32)s->st_size);
}
static s32 get_stat(u8 *m, const char *guest, u32 out) {
    char path[512];
    struct stat s;
    if (!host_path(path, sizeof path, guest) || stat(path, &s)) return FS_NOT_FOUND;
    put_stat(m, out, &s);
    return 0;
}
static s32 open_dir(u8 *m, const char *guest, u32 out) {
    char path[512];
    DIR *d = host_path(path, sizeof path, guest) ? opendir(path) : NULL;
    if (!d) return FS_NOT_FOUND;
    S32(out, take_slot(NULL, d, path, false));
    return 0;
}

// Without PARTICLES=1 a course's decorations made of particles aren't there: confetti, snow, mist,
// spray, fireworks, butterflies. A course's own effects are in course.ptcl, by name: 28 bytes each
// from 0x50 (name, user data, how many emitters). Those left out get no emitters as the file is read,
// so nothing of them is worked out either. Item boxes, coins and hazards stay, and so does common.ptcl:
// sparks, boosts and items.
static u32 word(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void effects_thin(const Open *o, u8 *to, u64 from, u64 size) {
    static const char *const looks[] = {"Tb_Env_", "Tb_Cs_", "Tb_Obj_Butterfly", "Tb_Obj_FcHanabi", "Tb_Obj_64RrHanabi", "Tb_Obj_Hanabi", "Tb_Obj_Fireworks", "Tb_Obj_Chimney", "Tb_Obj_Insect"};
    const size_t n = strlen(o->path); u8 head[0x50];
    if (n < 12 || strcmp(o->path + n - 12, "/course.ptcl") || from >= 0x10000 || setting_on("PARTICLES")) return;
    const int f = fileno(o->file);
    if (pread(f, head, sizeof head, 0) != sizeof head || memcmp(head, "EFTF\0\0\0\x41", 8)) return;   // version 65
    for (u32 i = 0, sets = word(head + 8); i < sets && i < 256; i++) {
        const u64 at = 0x50 + i * 28ull; u8 set[4]; char name[32] = "";
        if (at + 12 > from + size || at + 8 < from) continue;
        if (pread(f, set, 4, (off_t)at) != 4 || pread(f, name, sizeof name - 1, (off_t)word(head + 16) + word(set)) <= 0) return;
        for (size_t k = 0; k < sizeof looks / sizeof *looks; k++) if (!strncmp(name, looks[k], strlen(looks[k]))) memset(to + (at + 8 - from), 0, 4);
    }
}
#define ZERO(name) FN(name) { (void)m; RET(0); }
ZERO(coreinit_FSInit) ZERO(coreinit_FSShutdown) ZERO(coreinit_FSAddClient) ZERO(coreinit_FSDelClient) ZERO(coreinit_FSInitCmdBlock)
ZERO(coreinit_FSSetCmdPriority) ZERO(coreinit_FSSetStateChangeNotification) ZERO(coreinit_FSGetLastError) ZERO(coreinit_FSFlushQuota)
ZERO(coreinit_FSGetLastErrorCodeForViewer)
FN(coreinit_FSOpenFile) { RET(open_file(m, STR(A(2)), STR(A(3)), A(4))); }
FN(coreinit_FSCloseFile) { (void)m; Open *o = slot(A(2)); if (o->file && !fclose(o->file) && o->writes && save_new(o->path)) save_done(o->path); o->file = NULL; RET(0); }
FN(coreinit_FSReadFile) {
    Open *o = slot(A(5));
    if (!o->file) RET(FS_ERROR);
    const long from = ftell(o->file);
    size_t n = A(3) ? file_read(m + A(2), A(3), A(4), o->file) : 0;
    effects_thin(o, m + A(2), (u64)from, (u64)n * A(3));
    memory_written(A(2), A(3) * A(4));
    RET(n);
}
FN(coreinit_FSReadFileWithPos) {
    Open *o = slot(A(6));
    if (!o->file || fseek(o->file, (long)A(5), SEEK_SET)) RET(FS_ERROR);
    const long from = ftell(o->file);
    size_t n = A(3) ? file_read(m + A(2), A(3), A(4), o->file) : 0;
    effects_thin(o, m + A(2), (u64)from, (u64)n * A(3));
    memory_written(A(2), A(3) * A(4));
    RET(n);
}
FN(coreinit_FSWriteFile) {
    Open *o = slot(A(5));
    if (!o->file) RET(FS_ERROR);
    RET(A(3) ? file_write(m + A(2), A(3), A(4), o->file) : 0);
}
FN(coreinit_FSSetPosFile) { (void)m; Open *o = slot(A(2)); RET(o->file && !fseek(o->file, (long)A(3), SEEK_SET) ? 0 : FS_ERROR); }
FN(coreinit_FSGetStat) { RET(get_stat(m, STR(A(2)), A(3))); }
FN(coreinit_FSGetStatFile) {
    struct stat s;
    Open *o = slot(A(2));
    if (!o->file || fstat(fileno(o->file), &s)) RET(FS_ERROR);
    put_stat(m, A(3), &s);
    RET(0);
}
FN(coreinit_FSOpenDir) { RET(open_dir(m, STR(A(2)), A(3))); }
FN(coreinit_FSReadDir) {
    Open *o = slot(A(2));
    u32 out = A(3);
    if (!o->dir) RET(FS_ERROR);
    for (struct dirent *e; (e = readdir(o->dir));) {
        o->at++;
        char path[800];
        struct stat s;
        // Without a save of its own the game deletes all it finds in its folder: not the menu's files.
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "settings.txt") || !strcmp(e->d_name, "common") || !strcmp(e->d_name, "userdata.dat.new") || strstr(e->d_name, ".state")) continue;
        snprintf(path, sizeof path, "%s/%s", o->path, e->d_name);
        if (stat(path, &s)) continue;
        put_stat(m, out, &s);
        snprintf((char *)m + out + 0x64, 256, "%s", e->d_name);
        RET(0);
    }
    RET(FS_END);
}
FN(coreinit_FSCloseDir) { (void)m; Open *o = slot(A(2)); if (o->dir) closedir(o->dir); o->dir = NULL; RET(0); }
FN(coreinit_FSGetCwd) { snprintf((char *)m + A(2), A(3), "/vol/content/"); RET(0); }

static const char *save_path(char *out, size_t size, const u8 *m, u32 slot_number, u32 path) {
    // 255 is what all users share. At its start the game clears each folder of what doesn't belong in it: with both in one, that was the save itself.
    snprintf(out, size, "/vol/save/%s%s", (slot_number & 255) == 255 ? "common/" : "", (const char *)m + path);
    return out;
}
ZERO(nn_save_SAVEInit) ZERO(nn_save_SAVEShutdown) ZERO(nn_save_SAVEInitSaveDir) ZERO(nn_save_SAVEFlushQuota)
FN(nn_save_SAVEGetFreeSpaceSize) { S32(A(3), 0); S32(A(3) + 4, 64 << 20); RET(0); }
FN(nn_save_SAVEOpenFile) { char p[300]; RET(open_file(m, save_path(p, sizeof p, m, A(2), A(3)), STR(A(4)), A(5))); }
FN(nn_save_SAVEGetStat) { char p[300]; RET(get_stat(m, save_path(p, sizeof p, m, A(2), A(3)), A(4))); }
FN(nn_save_SAVEOpenDir) { char p[300]; RET(open_dir(m, save_path(p, sizeof p, m, A(2), A(3)), A(4))); }
FN(nn_save_SAVERemove) {
    char p[300], path[512];
    RET(host_path(path, sizeof path, save_path(p, sizeof p, m, A(2), A(3))) && !unlink(path) ? 0 : FS_NOT_FOUND);
}

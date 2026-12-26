// The menus' movie. The console's player decodes H.264; here tools/movie.py has
// made pictures of it beforehand, <movie>.bc1, and this shows the right one. The
// game asks for the time and jumps back itself at the end of each menu entry's
// part. Without that file the panel is black.
#include "runtime.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

KEPT static struct { int file; u32 width, height, fps, pictures; double from, since; char path[600]; } movie = {.file = -1};
void movie_again(void) { if (movie.file >= 0) movie.file = open(movie.path, O_RDONLY); }   // after a state is loaded
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static double seconds(void) { return (double)ticks() / TICKS; }
static double at(void) { double t = movie.from + seconds() - movie.since, end = movie.fps ? (double)movie.pictures / movie.fps : 0; return end > 0 && t >= end ? end : t; }

FN(runtime_movie_open) {                       // the player, a URL
    char path[600]; const char *url = STR(A(1));
    if (!strncmp(url, "file://", 7)) url += 7;
    pthread_mutex_lock(&lock);
    if (movie.file >= 0) close(movie.file);
    movie.file = -1; movie.width = movie.height = movie.fps = movie.pictures = 0; movie.from = 0; movie.since = seconds();
    if (host_path(path, sizeof path - 4, url)) {
        u32 head[4]; strcat(path, ".bc1");
        const int f = open(path, O_RDONLY); const off_t size = f < 0 ? 0 : lseek(f, 0, SEEK_END);
        if (f >= 0 && pread(f, head, 16, 0) == 16 && !memcmp(head, "BC1M", 4) && head[1] && head[2] && head[3] && !(head[1] % 4) && !(head[2] % 4) && head[1] <= 512 && head[2] <= 512) {
            movie.width = head[1]; movie.height = head[2]; movie.fps = head[3]; movie.pictures = (u32)((size - 16) / (head[1] * head[2] / 2)); movie.file = f; strcpy(movie.path, path);
        } else { fprintf(stderr, "no movie %s\n", path); if (f >= 0) close(f); }
    }
    pthread_mutex_unlock(&lock);
    RET(0);
}
FN(runtime_movie_seek) { (void)m; pthread_mutex_lock(&lock); movie.from = c->f[1][0]; movie.since = seconds(); pthread_mutex_unlock(&lock); RET(0); }
FN(runtime_movie_time) { (void)m; pthread_mutex_lock(&lock); c->f[1][0] = c->f[1][1] = (float)at(); pthread_mutex_unlock(&lock); }
FN(runtime_movie_close) { (void)m; pthread_mutex_lock(&lock); if (movie.file >= 0) close(movie.file); movie.file = -1; pthread_mutex_unlock(&lock); RET(0); }
FN(mvplayer_Draw__6MVViewFv) {                 // onto the color buffer that is set
    static u32 words[512 * 512 / 8];           // one core draws
    pthread_mutex_lock(&lock);
    const u32 bytes = movie.width * movie.height / 2, last = movie.pictures ? movie.pictures - 1 : 0, now = (u32)(at() * movie.fps), n = now < last ? now : last;
    const bool have = movie.file >= 0 && movie.pictures && pread(movie.file, words, bytes, 16 + (off_t)n * bytes) == (ssize_t)bytes;
    gx2_picture(c, m, have ? movie.width : 0, have ? movie.height : 0, words);
    pthread_mutex_unlock(&lock);
}

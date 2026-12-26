// A flat grid with a seam down the middle, and a ball: what must stay, stays.
#include "../../runtime/simplify.h"
#include <assert.h>
#include <stdio.h>
enum { N = 33 };
static double area(const uint32_t *i, uint32_t n, const float *p) { double s = 0, v[3]; for (uint32_t k = 0; k < n; k += 3) { across(p + i[k] * 3, p + i[k + 1] * 3, p + i[k + 2] * 3, v); s += sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) / 2; } return s; }
int main(void) {
    static float p[2 * N * N * 3]; static uint32_t t[N * N * 6]; uint32_t n = 0;
    // left and right halves have vertices of their own along x = 16
    for (int side = 0; side < 2; side++) for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { float *v = p + (side * N * N + y * N + x) * 3; v[0] = (float)x; v[1] = (float)y; v[2] = 0; }
    for (int y = 0; y < N - 1; y++) for (int x = 0; x < N - 1; x++) { uint32_t b = (uint32_t)((x >= 16) * N * N + y * N + x), q[6] = {b, b + 1, b + N, b + 1, b + N + 1, b + N}; memcpy(t + n, q, sizeof q); n += 6; }
    uint32_t left = simplify(t, n, p, 2 * N * N, 0, 0.001f, false);
    printf("flat grid: %u triangles to %u\n", n / 3, left / 3);
    assert(left / 3 < 20 && fabs(area(t, left, p) - 32 * 32) < 0.01);
    for (uint32_t k = 0; k < left; k += 3) {     // no triangle crosses the seam or turned over
        bool right = t[k] >= N * N; double v[3];
        for (int c = 0; c < 3; c++) assert((t[k + c] >= N * N) == right && (right ? p[t[k + c] * 3] >= 16 : p[t[k + c] * 3] <= 16));
        across(p + t[k] * 3, p + t[k + 1] * 3, p + t[k + 2] * 3, v); assert(v[2] > 0);
    }
    n = 0;                                        // a ball, joined at its back by a seam
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { double a = (x % (N - 1)) * 2 * M_PI / (N - 1), b = y * M_PI / (N - 1), r = y % (N - 1) ? sin(b) : 0; float *v = p + (y * N + x) * 3; v[0] = (float)(cos(a) * r); v[1] = (float)(sin(a) * r); v[2] = (float)cos(b); }
    for (int y = 0; y < N - 1; y++) for (int x = 0; x < N - 1; x++) { uint32_t b = (uint32_t)(y * N + x), q[6] = {b, b + N, b + 1, b + 1, b + N, b + N + 1}; memcpy(t + n, q, sizeof q); n += 6; }
    double was = area(t, n, p); uint32_t real = 0; for (uint32_t k = 0; k < n; k += 3) { double v[3]; across(p + t[k] * 3, p + t[k + 1] * 3, p + t[k + 2] * 3, v); real += v[0] != 0 || v[1] != 0 || v[2] != 0; }
    left = simplify(t, n, p, N * N, 0.25f, 0.05f, false);
    printf("ball: %u triangles to %u, area %.3f to %.3f\n", real, left / 3, was, area(t, left, p));
    assert(left / 3 < real * 4 / 10 && area(t, left, p) > was * 0.93 && area(t, left, p) < was * 1.01);
    return 0;
}

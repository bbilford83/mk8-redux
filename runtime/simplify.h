// Fewer triangles for a mesh: edges are collapsed onto one of their two ends,
// the one that moves the surface least first (quadric error metric). Only
// vertices that exist are used, so everything else they carry stays right.
// Vertices at the same place with other normals or texture places form a seam;
// its sides only move together, and open edges only along themselves.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { double a[10], weight; } Quadric;   // xx xy xz xw yy yz yw zz zw ww
static void quadric_add(Quadric *q, const double n[3], double d, double w) {
    const double p[4] = {n[0], n[1], n[2], d}; int k = 0;
    for (int i = 0; i < 4; i++) for (int j = i; j < 4; j++) q->a[k++] += p[i] * p[j] * w;
    q->weight += w;
}
static double quadric_at(const Quadric *a, const Quadric *b, const float *v) {
    const double p[4] = {v[0], v[1], v[2], 1}; double e = 0, w = a->weight + b->weight; int k = 0;
    for (int i = 0; i < 4; i++) for (int j = i; j < 4; j++, k++) e += (a->a[k] + b->a[k]) * p[i] * p[j] * (i == j ? 1 : 2);
    return w > 0 && e > 0 ? e / w : 0;         // about a distance, squared
}
static void across(const float *a, const float *b, const float *c, double n[3]) {
    double x[3], y[3];
    for (int i = 0; i < 3; i++) { x[i] = (double)b[i] - a[i]; y[i] = (double)c[i] - a[i]; }
    n[0] = x[1] * y[2] - x[2] * y[1]; n[1] = x[2] * y[0] - x[0] * y[2]; n[2] = x[0] * y[1] - x[1] * y[0];
}

typedef struct { float cost; uint32_t from, to, stamp; } Collapse;
typedef struct {
    uint32_t *tri, *place, *next, *first, *stamp;   // next: corner after this one at the same place
    float *where, *size; Quadric *q; uint8_t *locked;   // size: 1 / that of the connected piece, squared
    Collapse *heap; uint32_t heaped, room;
} Mesh;
static void heap_push(Mesh *m, Collapse c) {
    if (m->heaped == m->room) m->heap = realloc(m->heap, (m->room = m->room ? m->room * 2 : 1024) * sizeof c);
    uint32_t i = m->heaped++;
    for (; i && m->heap[(i - 1) / 2].cost > c.cost; i = (i - 1) / 2) m->heap[i] = m->heap[(i - 1) / 2];
    m->heap[i] = c;
}
static Collapse heap_pop(Mesh *m) {
    Collapse top = m->heap[0], c = m->heap[--m->heaped]; uint32_t i = 0;
    for (uint32_t k; (k = i * 2 + 1) < m->heaped; i = k) {
        if (k + 1 < m->heaped && m->heap[k + 1].cost < m->heap[k].cost) k++;
        if (m->heap[k].cost >= c.cost) break;
        m->heap[i] = m->heap[k];
    }
    m->heap[i] = c;
    return top;
}
enum { NONE = 0xffffffffu };
#define CORNERS(m, c, p) for (uint32_t c = (m)->first[p]; c != NONE; c = (m)->next[c]) if ((m)->tri[c] != NONE)
static uint32_t corner(const Mesh *m, uint32_t c, int k) { return m->place[m->tri[c / 3 * 3 + (c + k) % 3]]; }
static void offer(Mesh *m, uint32_t a, uint32_t b) {
    if (!m->locked[a]) heap_push(m, (Collapse){(float)quadric_at(&m->q[a], &m->q[b], m->where + b * 3) * m->size[a], a, b, m->stamp[a] + m->stamp[b]});
}
// Which vertex each of a place's becomes; false if the collapse would tear,
// fold or turn something over.
static bool collapse_fits(const Mesh *m, uint32_t a, uint32_t b, uint32_t pairs[8][2], uint32_t *n) {
    uint32_t shared = 0, open = 0, ring_a = 0, common = 0; bool edge_open = true;
    *n = 0;
    uint32_t sides[2] = {0, 0};
    CORNERS(m, c, a) {
        uint32_t x = corner(m, c, 1), y = corner(m, c, 2);
        ring_a++;
        bool out = true, in = true;              // has the edge a-x a partner, and y-a
        CORNERS(m, d, a) { if (corner(m, d, 2) == x) out = false; if (corner(m, d, 1) == y) in = false; }
        open += out; open += in;
        if (x != b && y != b) continue;
        shared++; sides[y == b]++;
        uint32_t va = m->tri[c], vb = m->tri[c / 3 * 3 + (c + (x == b ? 1 : 2)) % 3], k = 0;
        while (k < *n && pairs[k][0] != va) k++;
        if (k < *n) { if (pairs[k][1] != vb) return false; continue; }
        if (*n == 8) return false;
        pairs[k][0] = va; pairs[k][1] = vb; ++*n;
    }
    edge_open = sides[0] + sides[1] == 1;
    if (!shared || shared > 2 || sides[0] > 1 || sides[1] > 1 || open > 2 || (open && !edge_open)) return false;
    CORNERS(m, c, a) {
        uint32_t x = corner(m, c, 1), y = corner(m, c, 2), k = 0;
        while (k < *n && pairs[k][0] != m->tri[c]) k++;
        if (k == *n) return false;                // a side of the seam without a partner
        if (x == b || y == b) continue;
        for (int s = 1; s < 3; s++) { uint32_t near = corner(m, c, s); CORNERS(m, d, b) if (corner(m, d, 1) == near || corner(m, d, 2) == near) { common++; break; } }
        double was[3], is[3];
        across(m->where + a * 3, m->where + x * 3, m->where + y * 3, was); across(m->where + b * 3, m->where + x * 3, m->where + y * 3, is);
        double dot = was[0] * is[0] + was[1] * is[1] + was[2] * is[2], size = sqrt((was[0] * was[0] + was[1] * was[1] + was[2] * was[2]) * (is[0] * is[0] + is[1] * is[1] + is[2] * is[2]));
        if (size > 0 ? dot < 0.3 * size : is[0] == 0 && is[1] == 0 && is[2] == 0 && (was[0] != 0 || was[1] != 0 || was[2] != 0)) return false;
    }
    // Both ends may only share the neighbours of the triangles that go.
    return common <= shared;
}
static uint32_t place_hash(const float *v) { uint32_t w[3], h = 2166136261u; for (int i = 0; i < 3; i++) { float f = v[i] + 0.0f; memcpy(&w[i], &f, 4); h = (h ^ w[i]) * 0x9e3779b1u; h ^= h >> 15; } return h; }

// Leaves about `keep` of the triangles of index[n], unless the surface would
// move by more than `error` of the size of the connected piece it is part of:
// a sign or a line on the road is often a small part of a big mesh. With
// `absolute` the error is a distance instead; a gap at an open edge is no wider than that. at: three numbers per vertex.
// Returns how many indices are left.
static uint32_t simplify(uint32_t *index, uint32_t n, const float *at, uint32_t vertices, float keep, float error, bool absolute) {
    uint32_t size = 1; while (size < vertices * 2) size *= 2;
    uint32_t *table = malloc(size * 4), places = 0, left = n / 3, want = (uint32_t)((float)(n / 3) * keep);
    memset(table, 0xff, size * 4);
    Mesh m = {.tri = index, .place = malloc(vertices * 4), .next = malloc(n * 4), .where = malloc(vertices * 12)};
    for (uint32_t v = 0; v < vertices; v++) {
        uint32_t h = place_hash(at + v * 3) & (size - 1);
        while (table[h] != NONE && memcmp(m.where + table[h] * 3, at + v * 3, 12)) h = (h + 1) & (size - 1);
        if (table[h] == NONE) { table[h] = places; memcpy(m.where + places * 3, at + v * 3, 12); places++; }
        m.place[v] = table[h];
    }
    m.first = malloc(places * 4); memset(m.first, 0xff, places * 4);
    m.stamp = calloc(places, 4); m.q = calloc(places, sizeof *m.q); m.locked = calloc(places, 1);
    for (uint32_t k = 0; k < n / 3 * 3; k += 3) {
        uint32_t a = m.place[index[k]], b = m.place[index[k + 1]], c = m.place[index[k + 2]];
        if (a == b || b == c || a == c) { index[k] = index[k + 1] = index[k + 2] = NONE; left--; continue; }
        for (uint32_t j = k; j < k + 3; j++) { m.next[j] = m.first[m.place[index[j]]]; m.first[m.place[index[j]]] = j; }
        double v[3]; across(m.where + a * 3, m.where + b * 3, m.where + c * 3, v);
        double s = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); if (s == 0) continue;
        for (int i = 0; i < 3; i++) v[i] /= s;
        double d = -(v[0] * m.where[a * 3] + v[1] * m.where[a * 3 + 1] + v[2] * m.where[a * 3 + 2]);
        quadric_add(&m.q[a], v, d, s); quadric_add(&m.q[b], v, d, s); quadric_add(&m.q[c], v, d, s);
    }
    for (uint32_t p = 0; p < places; p++) CORNERS(&m, c, p) {
        // The edge from here to the next corner: open, a seam, or shared by too many?
        uint32_t x = corner(&m, c, 1), twins = 0, same = 0; bool seam = false;
        CORNERS(&m, d, p) { if (corner(&m, d, 1) == x) same++; if (corner(&m, d, 2) == x) { twins++; seam |= index[d] != index[c] || index[d / 3 * 3 + (d + 2) % 3] != index[c / 3 * 3 + (c + 1) % 3]; } }
        if (same > 1 || twins > 1) m.locked[p] = m.locked[x] = 1;
        if (!twins || seam) {                    // a wall on the edge holds it in place
            const float *a = m.where + p * 3, *b = m.where + x * 3; double f[3], e[3], w[3];
            across(a, b, m.where + corner(&m, c, 2) * 3, f);
            for (int i = 0; i < 3; i++) e[i] = (double)b[i] - a[i];
            w[0] = e[1] * f[2] - e[2] * f[1]; w[1] = e[2] * f[0] - e[0] * f[2]; w[2] = e[0] * f[1] - e[1] * f[0];
            double s = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]), l = e[0] * e[0] + e[1] * e[1] + e[2] * e[2]; if (s == 0) continue;
            for (int i = 0; i < 3; i++) w[i] /= s;
            double d = -(w[0] * a[0] + w[1] * a[1] + w[2] * a[2]);
            quadric_add(&m.q[p], w, d, l * 4); quadric_add(&m.q[x], w, d, l * 4);
        }
    }
    // The connected pieces, and their sizes.
    uint32_t *root = malloc(places * 4); float *box = malloc(places * 24);
    for (uint32_t p = 0; p < places; p++) { root[p] = p; for (int i = 0; i < 3; i++) box[p * 6 + i] = box[p * 6 + 3 + i] = m.where[p * 3 + i]; }
    for (uint32_t k = 0; k < n; k++) if (index[k] != NONE) {
        uint32_t a = m.place[index[k]], b = corner(&m, k, 1);
        while (root[a] != a) a = root[a] = root[root[a]];
        while (root[b] != b) b = root[b] = root[root[b]];
        if (a == b) continue;
        root[b] = a;
        for (int i = 0; i < 3; i++) { if (box[b * 6 + i] < box[a * 6 + i]) box[a * 6 + i] = box[b * 6 + i]; if (box[b * 6 + 3 + i] > box[a * 6 + 3 + i]) box[a * 6 + 3 + i] = box[b * 6 + 3 + i]; }
    }
    m.size = malloc(places * 4);
    for (uint32_t p = 0; p < places; p++) {
        uint32_t a = p; while (root[a] != a) a = root[a];
        float most = 0; for (int i = 0; i < 3; i++) if (box[a * 6 + 3 + i] - box[a * 6 + i] > most) most = box[a * 6 + 3 + i] - box[a * 6 + i];
        m.size[p] = absolute ? 1 : most > 0 ? 1 / (most * most) : 0;
    }
    free(root); free(box);
    for (uint32_t k = 0; k < n; k++) if (index[k] != NONE) { offer(&m, m.place[index[k]], corner(&m, k, 1)); offer(&m, m.place[index[k]], corner(&m, k, 2)); }
    float most = error * error;
    while (m.heaped && left > want) {
        Collapse c = heap_pop(&m);
        if (c.cost > most) break;
        uint32_t pairs[8][2], k, a = c.from, b = c.to;
        if (c.stamp != m.stamp[a] + m.stamp[b] || m.first[a] == NONE || m.first[b] == NONE || !collapse_fits(&m, a, b, pairs, &k)) continue;
        uint32_t last = NONE;
        for (uint32_t d = m.first[a], next; d != NONE; d = next) {
            next = m.next[d];
            if (index[d] == NONE) continue;
            if (corner(&m, d, 1) == b || corner(&m, d, 2) == b) { uint32_t t = d / 3 * 3; index[t] = index[t + 1] = index[t + 2] = NONE; left--; continue; }
            for (uint32_t j = 0; j < k; j++) if (pairs[j][0] == index[d]) { index[d] = pairs[j][1]; break; }
            m.next[d] = last; last = d;
        }
        for (uint32_t d = last, next; d != NONE; d = next) { next = m.next[d]; m.next[d] = m.first[b]; m.first[b] = d; }
        m.first[a] = NONE;
        for (int i = 0; i < 10; i++) m.q[b].a[i] += m.q[a].a[i];
        m.q[b].weight += m.q[a].weight; m.stamp[b]++; m.stamp[a]++;
        CORNERS(&m, d, b) for (int s = 1; s < 3; s++) { uint32_t x = corner(&m, d, s); offer(&m, b, x); offer(&m, x, b); }
    }
    uint32_t out = 0;
    for (uint32_t k = 0; k < n / 3 * 3; k++) if (index[k] != NONE) index[out++] = index[k];
    free(table); free(m.place); free(m.next); free(m.where); free(m.size); free(m.first); free(m.stamp); free(m.q); free(m.locked); free(m.heap);
    return out;
}

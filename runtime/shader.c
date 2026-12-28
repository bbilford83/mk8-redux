// Turns the console's shader programs (R700 machine code) into GLSL ES 3.10.
// Registers are floats; integer instructions go through their bits. Each group
// of up to five instructions reads everything before it writes, as the GPU
// does. A branch is a mask per nesting level: a0 is always true.
#include "shader.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *s; size_t n, size; } Text;
static void add(Text *t, const char *f, ...) {
    va_list v;
    for (;;) {
        va_start(v, f);
        int n = vsnprintf(t->s + t->n, t->size - t->n, f, v);
        va_end(v);
        if (t->n + (size_t)n < t->size) { t->n += (size_t)n; return; }
        t->size = (t->size + (size_t)n) * 2 + 256;
        t->s = realloc(t->s, t->size);
        if (!t->s) { perror("realloc"); exit(1); }
    }
}

typedef struct {
    const u32 *code; u32 words;               // little endian, as the GPU reads it
    bool pixel;
    Shader *out;
    Text body;
    int depth, max_depth, groups;
    u32 bank[2], bank_at[2];                  // the uniform blocks a clause locks
    const u32 *literal;
    bool indexed;                              // some register is addressed through AR
    bool failed;
    // Where a cube's direction went: CUBE makes face coordinates of it, and the lookup would only turn them
    // back. of: the group of the CUBE; part: 0 1 its face coordinates, 2 the major axis, 3 the face,
    // 4 one over the axis, 5 6 the coordinates ready for the lookup.
    struct Trace { char name[24]; int of, part; } trace[64]; u32 traces;
    Text cubes;                                // the directions, declared before main: clauses are blocks of their own
} Translation;

static const char XYZW[] = "xyzw";
static u32 bits(u32 v, int at, int n) { return v >> at & ((1u << n) - 1); }
#define FAIL(t, ...) do { if (!(t)->failed) { fprintf(stderr, "shader: " __VA_ARGS__); fputc('\n', stderr); } (t)->failed = true; } while (0)

static void reg(char *o, Translation *t, u32 gpr, bool rel, u32 chan, const char *index) {
    if (gpr >= t->out->gprs) t->out->gprs = gpr + 1;
    if (t->indexed) { if (rel) sprintf(o, "R[%u+%s].%c", gpr, index, XYZW[chan]); else sprintf(o, "R[%u].%c", gpr, XYZW[chan]); }
    else sprintf(o, "R%u.%c", gpr, XYZW[chan]);
}
static const char *index_name(u32 mode) { return mode == 4 ? "AL" : mode == 0 ? "AR.x" : mode == 1 ? "AR.y" : mode == 2 ? "AR.z" : "AR.w"; }

// One operand as a float expression.
static void source(char *o, Translation *t, u32 sel, bool rel, u32 chan, bool neg, bool abs, u32 mode) {
    char v[128];
    const char *index = index_name(mode);
    if (sel < 128) reg(v, t, sel, rel, chan, index);
    else if (sel < 192) {
        u32 k = (sel - 128) >> 5, at = t->bank_at[k] * 16 + ((sel - 128) & 31), b = t->bank[k];
        t->out->blocks |= 1u << b;
        if (rel) { t->out->block_size[b] = 4096; sprintf(v, "B%u.v[%u+%s].%c", b, at, index, XYZW[chan]); }
        else { if (at >= t->out->block_size[b]) t->out->block_size[b] = at + 1; sprintf(v, "B%u.v[%u].%c", b, at, XYZW[chan]); }
    } else if (sel >= 256) {
        u32 at = sel - 256;
        if (rel) { t->out->constants = 256; sprintf(v, "C.v[%u+%s].%c", at, index, XYZW[chan]); }
        else { if (at >= t->out->constants) t->out->constants = at + 1; sprintf(v, "C.v[%u].%c", at, XYZW[chan]); }
    } else switch (sel) {
        case 248: strcpy(v, "0.0"); break;
        case 249: strcpy(v, "1.0"); break;
        case 250: strcpy(v, "intBitsToFloat(1)"); break;
        case 251: strcpy(v, "intBitsToFloat(-1)"); break;
        case 252: strcpy(v, "0.5"); break;
        case 253: {
            u32 l = t->literal[chan];
            float f; memcpy(&f, &l, 4);
            if ((l >> 23 & 255) == 255 || ((l >> 23 & 255) == 0 && l << 1)) sprintf(v, "uintBitsToFloat(%uu)", l);
            else { sprintf(v, "%.9g", (double)f); if (!strpbrk(v, ".e")) strcat(v, ".0"); if (v[0] == '-') { memmove(v + 1, v, strlen(v) + 1); v[0] = '('; strcat(v, ")"); } }
            break;
        }
        case 254: sprintf(v, "pv.%c", XYZW[chan]); break;
        case 255: strcpy(v, "ps"); break;
        default: FAIL(t, "operand %u", sel); strcpy(v, "0.0");
    }
    sprintf(o, "%s%s%s%s", neg ? "(-" : "", abs ? "abs(" : "", v, abs ? ")" : "");
    if (neg) strcat(o, ")");
}

// The expression of a two-operand instruction; NULL if it isn't known.
static const char *expression(u32 op) {
    switch (op) {
    case 0x00: return "(%s+%s)";
    case 0x01: case 0x02: return "(%s*%s)";
    case 0x03: case 0x05: return "max(%s,%s)";
    case 0x04: case 0x06: return "min(%s,%s)";
    case 0x08: return "float(%s==%s)"; case 0x09: return "float(%s>%s)"; case 0x0a: return "float(%s>=%s)"; case 0x0b: return "float(%s!=%s)";
    case 0x0c: return "BOOL(%s==%s)"; case 0x0d: return "BOOL(%s>%s)"; case 0x0e: return "BOOL(%s>=%s)"; case 0x0f: return "BOOL(%s!=%s)";
    case 0x10: return "fract(%s)"; case 0x11: return "trunc(%s)"; case 0x12: return "ceil(%s)"; case 0x13: return "roundEven(%s)"; case 0x14: return "floor(%s)";
    case 0x19: return "%s";
    case 0x30: return "F(I(%s)&I(%s))"; case 0x31: return "F(I(%s)|I(%s))"; case 0x32: return "F(I(%s)^I(%s))"; case 0x33: return "F(~I(%s))";
    case 0x34: return "F(I(%s)+I(%s))"; case 0x35: return "F(I(%s)-I(%s))"; case 0x36: return "F(max(I(%s),I(%s)))"; case 0x37: return "F(min(I(%s),I(%s)))";
    case 0x38: return "FU(max(U(%s),U(%s)))"; case 0x39: return "FU(min(U(%s),U(%s)))";
    case 0x3a: return "BOOL(I(%s)==I(%s))"; case 0x3b: return "BOOL(I(%s)>I(%s))"; case 0x3c: return "BOOL(I(%s)>=I(%s))"; case 0x3d: return "BOOL(I(%s)!=I(%s))";
    case 0x3e: return "BOOL(U(%s)>U(%s))"; case 0x3f: return "BOOL(U(%s)>=U(%s))";
    case 0x61: return "exp2(%s)"; case 0x62: case 0x63: return "LOG(%s)";
    case 0x64: case 0x65: case 0x66: return "RCP(%s)";
    case 0x67: case 0x68: case 0x69: return "RSQ(%s)";
    case 0x6a: return "sqrt(%s)";
    case 0x6b: return "F(int(%s))"; case 0x6c: return "float(I(%s))"; case 0x6d: return "float(U(%s))"; case 0x79: return "FU(uint(max(%s,0.0)))";
    case 0x6e: return "sin(%s*6.2831853)"; case 0x6f: return "cos(%s*6.2831853)";
    case 0x70: return "F(I(%s)>>(I(%s)&31))"; case 0x71: return "FU(U(%s)>>(U(%s)&31u))"; case 0x72: return "F(I(%s)<<(I(%s)&31))";
    case 0x73: case 0x75: return "F(I(%s)*I(%s))";
    }
    return NULL;
}
static const char *predicate(u32 op) {         // also the KILL instructions
    switch (op) {
    case 0x20: case 0x28: case 0x2c: return "%s==%s"; case 0x21: case 0x29: case 0x2d: return "%s>%s";
    case 0x22: case 0x2a: case 0x2e: return "%s>=%s"; case 0x23: case 0x2b: case 0x2f: return "%s!=%s";
    case 0x42: return "I(%s)==I(%s)"; case 0x43: return "I(%s)>I(%s)"; case 0x44: return "I(%s)>=I(%s)"; case 0x45: return "I(%s)!=I(%s)";
    case 0x46: return "I(%s)==I(%s)"; case 0x47: return "I(%s)>I(%s)"; case 0x48: return "I(%s)>=I(%s)"; case 0x49: return "I(%s)!=I(%s)";
    }
    return NULL;
}

static struct Trace *traced(Translation *t, const char *name) { for (u32 i = 0; i < t->traces; i++) if (!strcmp(t->trace[i].name, name)) return &t->trace[i]; return NULL; }
static void trace_set(Translation *t, const char *name, struct Trace v) {   // v.part < 0: something else is in it now
    struct Trace *e = traced(t, name);
    if (v.part < 0) { if (e) *e = t->trace[--t->traces]; return; }
    if (t->indexed || strlen(name) >= sizeof v.name || (!e && t->traces == 64)) { if (e) *e = t->trace[--t->traces]; return; }
    strcpy(v.name, name); if (!e) e = &t->trace[t->traces++];
    *e = v;
}
// What an instruction makes of what is traced; e is its text.
static struct Trace trace_of(Translation *t, const char *e, bool three, u32 op, const char *s0, const char *s1, const char *s2) {
    const struct Trace none = {.part = -1}, *a = traced(t, s0), *b = traced(t, s1); char r[24];
    if (three) {
        if ((op != 0x10 && op != 0x14) || strcmp(s2, "1.5") || !a || !b) return none;
        if (a->part == 4) { const struct Trace *x = a; a = b; b = x; }
        return a->part < 2 && b->part == 4 && a->of == b->of ? (struct Trace){.of = a->of, .part = 5 + a->part} : none;
    }
    if (op == 0x19 || ((op == 1 || op == 2) && !strcmp(s1, "1.0")) || (!op && !strcmp(s1, "0.0"))) return a ? *a : none;
    if (!strncmp(e, "RCP(abs(", 8)) {
        snprintf(r, sizeof r, "%s", e + 8); r[strcspn(r, ")")] = 0;
        if ((a = traced(t, r)) && a->part == 2) return (struct Trace){.of = a->of, .part = 4};
    }
    return none;
}

bool cube_arrays;
// How many words of literals follow a group of n instructions.
static u32 literal_words(const u32 *group, int n) {
    u32 used = 0;
    for (int i = 0; i < n; i++) {
        u32 a = group[i * 2], b = group[i * 2 + 1];
        if (bits(a, 0, 9) == 253) used |= 1u << bits(a, 10, 2);
        if (bits(a, 13, 9) == 253) used |= 1u << bits(a, 23, 2);
        if (bits(b, 15, 3) && bits(b, 0, 9) == 253) used |= 1u << bits(b, 10, 2);
    }
    return used > 3 ? 4 : used ? 2 : 0;
}

// Runs of up to five instructions that start together.
static void alu_clause(Translation *t, u32 at, u32 count) {
    const u32 *w = t->code + at * 2, *end = w + count * 2;
    if (at * 2 + count * 2 > t->words) { FAIL(t, "clause outside the program"); return; }
    while (w < end) {
        const u32 *group = w;
        int n = 0;
        for (bool last = false; !last; w += 2, n++) {
            if (w >= end || n == 5) { FAIL(t, "instruction group without an end"); return; }
            last = w[0] >> 31;
        }
        t->literal = w;
        w += literal_words(group, n);

        // Results first, into new variables; then the writes.
        Text writes = {0}; add(&writes, "");
        Text *o = &t->body;
        int g = t->groups++;
        bool used[4] = {0}, dot_done = false;
        struct { char name[2][64]; struct Trace v; } later[5]; int laters = 0;
        char mask[64] = "";
        for (int i = 0; i < n; i++) {
            u32 a = group[i * 2], b = group[i * 2 + 1], chan = bits(b, 29, 2), mode = bits(a, 26, 3);
            bool three = bits(b, 15, 3) != 0;
            u32 op = three ? bits(b, 13, 5) : bits(b, 7, 11);
            bool scalar = used[chan] || (!three && op >= 0x61 && op <= 0x79 && (op < 0x70 || op > 0x72)) || (i == 4);
            char s0[128], s1[128], s2[128] = "", e[512];
            source(s0, t, bits(a, 0, 9), bits(a, 9, 1), bits(a, 10, 2), bits(a, 12, 1), !three && bits(b, 0, 1), mode);
            source(s1, t, bits(a, 13, 9), bits(a, 22, 1), bits(a, 23, 2), bits(a, 25, 1), !three && bits(b, 1, 1), mode);
            if (three) source(s2, t, bits(b, 0, 9), bits(b, 9, 1), bits(b, 10, 2), bits(b, 12, 1), false, mode);
            bool write = three || bits(b, 4, 1);
            if (!scalar) used[chan] = true;
            if (!three && op == 0x1a) continue;
            const char *scale = "";
            if (three) {
                static const char *const by[] = {"", "*2.0", "*4.0", "*0.5"};
                switch (op) {
                case 0x0c: case 0x0d: case 0x0e: case 0x0f: sprintf(e, "LIT(%s,%s,%s)%s", s0, s1, s2, by[op & 3]); break;
                case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: sprintf(e, "(%s*%s+%s)%s", s0, s1, s2, by[op & 3]); break;
                case 0x18: sprintf(e, "(%s==0.0?%s:%s)", s0, s1, s2); break;
                case 0x19: sprintf(e, "(%s>0.0?%s:%s)", s0, s1, s2); break;
                case 0x1a: sprintf(e, "(%s>=0.0?%s:%s)", s0, s1, s2); break;
                case 0x1c: sprintf(e, "(I(%s)==0?%s:%s)", s0, s1, s2); break;
                case 0x1d: sprintf(e, "(I(%s)>0?%s:%s)", s0, s1, s2); break;
                case 0x1e: sprintf(e, "(I(%s)>=0?%s:%s)", s0, s1, s2); break;
                default: FAIL(t, "three-operand instruction %02x", op); strcpy(e, "0.0");
                }
            } else {
                static const char *const by[] = {"", "*2.0", "*4.0", "*0.5"};
                scale = by[bits(b, 5, 2)];
                const char *p;
                if (op == 0x50 || op == 0x51 || op == 0x53) {
                    // The four slots together; every one of them holds the result.
                    if (!dot_done) {
                        char p0[4][128], p1[4][128];
                        for (int k = 0; k < 4; k++) strcpy(p0[k], "0.0"), strcpy(p1[k], "0.0");
                        for (int j = 0; j < n; j++) {
                            u32 x = group[j * 2], y = group[j * 2 + 1], k = bits(y, 29, 2);
                            if (bits(y, 15, 3) || bits(y, 7, 11) != op) continue;
                            source(p0[k], t, bits(x, 0, 9), bits(x, 9, 1), bits(x, 10, 2), bits(x, 12, 1), bits(y, 0, 1), bits(x, 26, 3));
                            source(p1[k], t, bits(x, 13, 9), bits(x, 22, 1), bits(x, 23, 2), bits(x, 25, 1), bits(y, 1, 1), bits(x, 26, 3));
                        }
                        if (op == 0x53) add(o, "float d%d=max(max(%s,%s),max(%s,%s));\n", g, p0[0], p0[1], p0[2], p0[3]);
                        else add(o, "float d%d=dot(vec4(%s,%s,%s,%s),vec4(%s,%s,%s,%s));\n", g, p0[0], p0[1], p0[2], p0[3], p1[0], p1[1], p1[2], p1[3]);
                        dot_done = true;
                    }
                    sprintf(e, "d%d", g);
                } else if (op == 0x52) {       // CUBE: face coordinates, made for a sample that follows
                    if (!dot_done) {
                        char v[4][128];
                        for (int k = 0; k < 4; k++) strcpy(v[k], "0.0");
                        for (int j = 0; j < n; j++) {
                            u32 x = group[j * 2], y = group[j * 2 + 1];
                            if (!bits(y, 15, 3) && bits(y, 7, 11) == op) source(v[bits(y, 29, 2)], t, bits(x, 0, 9), bits(x, 9, 1), bits(x, 10, 2), bits(x, 12, 1), bits(y, 0, 1), bits(x, 26, 3));
                        }
                        // The first operands are z, z, x, y.
                        add(o, "vec4 q%d=CUBE(cd%d=vec3(%s,%s,%s));\n", g, g, v[2], v[3], v[0]);
                        add(&t->cubes, "vec3 cd%d;\n", g);
                        dot_done = true;
                    }
                    sprintf(e, "q%d.%c", g, XYZW[chan]);
                } else if (op == 0x15 || op == 0x16 || op == 0x18 || op == 0x60) {
                    if (op == 0x18 || op == 0x60) sprintf(e, "I(%s)", s0);
                    else if (op == 0x16) sprintf(e, "int(clamp(floor(%s),-256.0,255.0))", s0);
                    else sprintf(e, "int(clamp(floor(%s+0.5),-256.0,255.0))", s0);
                    add(&writes, "AR.%c=n%d%d;\n", XYZW[chan], g, i);
                    add(o, "int n%d%d=%s;\n", g, i, e);
                    continue;
                } else if ((p = predicate(op))) {
                    char test[400]; sprintf(test, p, s0, s1);
                    if ((op >= 0x2c && op <= 0x2f) || op >= 0x46) { add(&writes, "if(k%d%d)discard;\n", g, i); add(o, "bool k%d%d=%s;\n", g, i, test); t->out->discards = true; strcpy(e, "0.0"); }
                    else {
                        add(o, "bool k%d%d=%s;\n", g, i, test);
                        if (bits(b, 2, 1)) sprintf(mask, "a%d=a%d&&k%d%d;P=k%d%d;\n", t->depth, t->depth, g, i, g, i);
                        sprintf(e, op >= 0x42 ? "BOOL(k%d%d)" : "float(k%d%d)", g, i);
                    }
                } else if ((p = expression(op))) sprintf(e, p, s0, s1);
                else { FAIL(t, "two-operand instruction %02x", op); strcpy(e, "0.0"); }
            }
            bool clamp = b >> 31;
            struct Trace now = clamp || *scale ? (struct Trace){.part = -1} : !three && op == 0x52 ? (struct Trace){.of = g, .part = (int)chan} : trace_of(t, e, three, op, s0, s1, s2);
            later[laters].name[0][0] = 0; later[laters].v = now;
            sprintf(later[laters].name[1], scalar ? "ps" : "pv.%c", XYZW[chan]);
            char name[24];
            if (scalar) sprintf(name, "s%d", g); else sprintf(name, "v%d%c", g, XYZW[chan]);
            add(o, "float %s=%s%s%s%s;\n", name, clamp ? "clamp(" : "", e, scale, clamp ? ",0.0,1.0)" : "");
            if (write) {
                char d[64]; reg(d, t, bits(b, 21, 7), bits(b, 28, 1), chan, index_name(mode));
                add(&writes, "%s=%s;\n", d, name);
                strcpy(later[laters].name[0], d);
            }
            laters++;
            if (scalar) add(&writes, "ps=%s;\n", name); else add(&writes, "pv.%c=%s;\n", XYZW[chan], name);
        }
        add(o, "%s%s", writes.s, mask);
        for (int i = 0; i < laters; i++) for (int k = 0; k < 2; k++) if (later[i].name[k][0]) trace_set(t, later[i].name[k], later[i].v);
        if (*mask) t->traces = 0;
        free(writes.s);
    }
}

static const char *swizzle(char *o, const char *v, const u32 sel[4]) {
    char *p = o + sprintf(o, "vec4(");
    for (int i = 0; i < 4; i++) p += sel[i] < 4 ? sprintf(p, "%s.%c%s", v, XYZW[sel[i]], i < 3 ? "," : ")") : sprintf(p, "%s%s", sel[i] == 5 ? "1.0" : "0.0", i < 3 ? "," : ")");
    return o;
}
static void whole(char *o, Translation *t, u32 gpr) {
    if (gpr >= t->out->gprs) t->out->gprs = gpr + 1;
    sprintf(o, t->indexed ? "R[%u]" : "R%u", gpr);
}
static void store(Translation *t, u32 gpr, const u32 sel[4], const char *value) {
    char d[24]; whole(d, t, gpr);
    add(&t->body, "{vec4 f=%s;\n", value);
    for (int i = 0; i < 4; i++) {
        char part[32]; sprintf(part, "%s.%c", d, XYZW[i]);
        if (sel[i] < 6) trace_set(t, part, (struct Trace){.part = -1});
        if (sel[i] < 4) add(&t->body, "%s.%c=f.%c;", d, XYZW[i], XYZW[sel[i]]);
        else if (sel[i] < 6) add(&t->body, "%s.%c=%s;", d, XYZW[i], sel[i] == 5 ? "1.0" : "0.0");
    }
    add(&t->body, "}\n");
}

static void fetch_clause(Translation *t, u32 at, u32 count, const ShaderKey *key) {
    if (at * 2 + count * 4 > t->words) { FAIL(t, "fetch outside the program"); return; }
    for (u32 i = 0; i < count; i++) {
        const u32 *w = t->code + at * 2 + i * 4;
        u32 op = bits(w[0], 0, 5), id = bits(w[0], 8, 8), gpr = bits(w[0], 16, 7);
        u32 to = bits(w[1], 0, 7), sel[4], from[4];
        for (int k = 0; k < 4; k++) sel[k] = bits(w[1], 9 + k * 3, 3), from[k] = bits(w[2], 20 + k * 3, 3);
        char r[24], s[128], v[400], c[200];
        whole(r, t, gpr);
        if (op == 0 || op == 1) {              // a uniform block read by index, for long arrays
            if (id < 128 || id >= 144) { FAIL(t, "vertex fetch from %u", id); return; }
            u32 b = id - 128;
            t->out->blocks |= 1u << b; t->out->block_size[b] = 4096;
            sprintf(v, "B%u.v[I(%s.%c)+%u]", b, r, XYZW[bits(w[0], 24, 2)], bits(w[2], 0, 16) / 16);
            store(t, to, sel, v);
            continue;
        }
        if (op == 11) { swizzle(s, r, from); add(&t->body, "gh=%s;\n", s); continue; }
        if (op == 14) { swizzle(s, r, from); add(&t->body, "gi=%s.x;\n", s); continue; }   // which cube of an array
        if (op == 12) { swizzle(s, r, from); add(&t->body, "gv=%s;\n", s); continue; }
        if (id >= 16) { FAIL(t, "texture %u", id); return; }
        u32 sampler = bits(w[2], 15, 5);
        int dim = key->dim[id];                // 1: 2D, 2: 3D, 3: cube, 5: 2D array
        if (dim == 9) { store(t, to, sel, "vec4(0.0)"); continue; }   // reflections are off
        t->out->textures |= 1u << id;
        t->out->sampler[id] = (u8)sampler;
        swizzle(s, r, from);
        int ox = (int)(bits(w[2], 0, 5) << 27) >> 28, oy = (int)(bits(w[2], 5, 5) << 27) >> 28;
        if (op >= 0x18) t->out->compares |= 1u << id;
        add(&t->body, "{vec4 q=%s;\n", s);
char way[32] = "UNCUBE(q.xyz)", at_cube[64];
        const struct Trace *c0 = NULL, *c1 = NULL, *c2 = NULL;
        if (from[0] < 4 && from[1] < 4 && from[2] < 4) {
            char part[3][32]; for (int k = 0; k < 3; k++) sprintf(part[k], "%s.%c", r, XYZW[from[k]]);
            c0 = traced(t, part[0]); c1 = traced(t, part[1]); c2 = traced(t, part[2]);
        }
        if (cube_arrays && c0 && c1 && c2 && c0->part == 6 && c1->part == 5 && c2->part == 3 && c0->of == c1->of && c1->of == c2->of) sprintf(way, "cd%d", c0->of);
        sprintf(at_cube, dim == 8 ? "vec4(%s,floor(gi+0.5))" : "%s", way);
        const char *where = dim == 8 && !cube_arrays ? "vec3(q.xy-1.0,float((int(q.z+0.5)&7)+6*int(gi+0.5)))" : dim == 3 || dim == 8 ? at_cube : dim == 1 || dim == 0 ? "q.xy" : "q.xyz";
        char offset[48] = "";
        if ((ox || oy) && dim != 3 && dim != 8) sprintf(offset, dim == 2 ? ",ivec3(%d,%d,0)" : ",ivec2(%d,%d)", ox, oy);
        const char *o = *offset ? "Offset" : "";
        double bias = ((int)(bits(w[1], 21, 7) << 25) >> 25) / 16.0;
        sprintf(c, "T%u,%s", id, where);
        switch (op) {
        case 0x03: sprintf(v, "texelFetch(T%u,%s,I(q.w))", id, dim == 1 || dim == 0 ? "ivec2(I(q.x),I(q.y))" : "ivec3(I(q.x),I(q.y),I(q.z))"); break;
        case 0x04: sprintf(v, "vec4(F(textureSize(T%u,0).x),F(textureSize(T%u,0).y),F(1),F(1))", id, id); break;
        case 0x10: if (t->pixel) sprintf(v, bias ? "texture%s(%s%s,%g)" : "texture%s(%s%s)", o, c, offset, bias); else sprintf(v, "textureLod%s(%s,0.0%s)", o, c, offset); break;
        case 0x11: sprintf(v, "textureLod%s(%s,q.w%s)", o, c, offset); break;
        case 0x12: if (t->pixel) sprintf(v, "texture%s(%s%s,q.w)", o, c, offset); else sprintf(v, "textureLod%s(%s,q.w%s)", o, c, offset); break;
        case 0x13: sprintf(v, "textureLod%s(%s,0.0%s)", o, c, offset); break;
        case 0x14: case 0x15: case 0x16: case 0x17: sprintf(v, dim == 3 || dim == 2 || (dim == 8 && cube_arrays) ? "textureGrad%s(%s,gh.xyz,gv.xyz%s)" : "textureGrad%s(%s,gh.xy,gv.xy%s)", o, c, offset); break;
        case 0x0f: sprintf(v, "textureGather%s(%s%s)", o, c, offset); break;
        case 0x18: case 0x19: case 0x1a: case 0x1b:
            if (dim == 5) sprintf(v, "vec4(textureGrad%s(T%u,vec4(q.xyz,q.w),vec2(0.0),vec2(0.0)%s))", o, id, offset);
            else if (dim == 3) sprintf(v, "vec4(texture(T%u,vec4(%s,q.w)))", id, way);
            else sprintf(v, "vec4(textureLod%s(T%u,vec3(q.xy,q.w),0.0%s))", o, id, offset);
            break;
        default: FAIL(t, "texture instruction %02x", op); strcpy(v, "vec4(0.0)");
        }
        store(t, to, sel, v);
        add(&t->body, "}\n");
    }
}

static void export(Translation *t, u32 a, u32 b, const ShaderKey *key) {
    u32 base = bits(a, 0, 13), type = bits(a, 13, 2), gpr = bits(a, 15, 7), burst = bits(b, 17, 4) + 1, sel[4];
    for (int k = 0; k < 4; k++) sel[k] = bits(b, k * 3, 3);
    for (u32 i = 0; i < burst; i++) {
        char r[24], s[160];
        whole(r, t, gpr + i); swizzle(s, r, sel);
        if (t->pixel) {
            if (type) { FAIL(t, "pixel export type %u", type); return; }
            if (base + i == 61) { add(&t->body, "gl_FragDepth=%s.x;\n", r); t->out->writes_depth = true; }
            else if (base + i < 8) {
                t->out->targets |= 1u << (base + i);
                if (!(base + i) && key->alpha_test) {
                    static const char *const not[] = {"true", ">=", "!=", ">", "<=", "==", "<"};
                    if (key->alpha_test == 1) add(&t->body, "discard;\n");
                    else if (key->alpha_test < 8) add(&t->body, "if((%s).w%sK.alpha)discard;\n", s, not[key->alpha_test - 1]);
                    t->out->discards = true;
                }
                add(&t->body, key->raw && !(base + i) ? "o%u=floatBitsToUint(%s);\n" : "o%u=%s;\n", base + i, s);
            }
        } else if (type == 1) {
            if (base + i == 60) add(&t->body, "gl_Position=%s;\n", s);
            else if (base + i == 61) add(&t->body, "gl_PointSize=%s.x;\n", r);
        } else if (type == 2) { t->out->params |= 1u << (base + i); add(&t->body, "p%u=%s;\n", base + i, s); }
    }
}

static void masked(Translation *t, bool open) { if (t->depth) add(&t->body, open ? "if(a%d){\n" : "}\n", t->depth); }
static void push(Translation *t) {
    t->depth++;
    if (t->depth > t->max_depth) t->max_depth = t->depth;
    add(&t->body, "a%d=a%d;\n", t->depth, t->depth - 1);
}
static void pop(Translation *t, u32 n) { if ((int)n > t->depth) FAIL(t, "too many pops"); else t->depth -= (int)n; }

static void flow(Translation *t, const ShaderKey *key) {
    for (u32 at = 0; at * 2 + 1 < t->words; at++) {
        u32 a = t->code[at * 2], b = t->code[at * 2 + 1];
        if (b >> 29 & 1) {
            u32 op = bits(b, 26, 4);
            t->bank[0] = bits(a, 22, 4); t->bank[1] = bits(a, 26, 4);
            t->bank_at[0] = bits(b, 2, 8); t->bank_at[1] = bits(b, 10, 8);
            if (op == 9) { push(t); t->traces = 0; }
            masked(t, true);
            alu_clause(t, bits(a, 0, 22), bits(b, 18, 7) + 1);
            if (op == 14 || op == 13) t->traces = 0;
            if (op == 14) add(&t->body, "if(!P)break;\n"); else if (op == 13) add(&t->body, "if(!P)continue;\n");
            if (op == 14 || op == 13) { masked(t, false); continue; }
            masked(t, false);
            if (op != 8) t->traces = 0;            // other pixels from here on
            if (op == 10) pop(t, 1); else if (op == 11) pop(t, 2);
            else if (op == 15) { if (!t->depth) FAIL(t, "else without a push"); add(&t->body, "a%d=a%d&&!a%d;\n", t->depth, t->depth - 1, t->depth); }
            continue;                          // an ALU clause can't end the program
        }
        u32 op = bits(b, 23, 7), count = bits(b, 10, 3) + (bits(b, 19, 1) << 3) + 1, pops = bits(b, 0, 3);
        if (op >= 4 && op <= 14) t->traces = 0;
        switch (op) {
        case 0: case 10: break;                // a jump only skips what the masks skip anyway
        case 1: case 2: case 3: masked(t, true); fetch_clause(t, a, count, key); masked(t, false); break;
        case 4: case 6: case 7:
            add(&t->body, "for(int l%u=0;l%u<4096;l%u++){\n", at, at, at); break;
        case 5: add(&t->body, "}\n"); pop(t, pops); break;
        case 8: add(&t->body, "if(a%d)continue;\n", t->depth); break;
        case 9: add(&t->body, "if(a%d)break;\n", t->depth); break;
        case 11: push(t); break;
        case 13: if (t->depth)           // its pop count is for when it jumps
            add(&t->body, "a%d=a%d&&!a%d;\n", t->depth, t->depth - 1, t->depth); break;
        case 14: pop(t, pops); break;
        case 19: break;                        // the vertex fetch, done before main starts
        case 20: return;
        case 24: add(&t->body, "if(a%d)discard;\n", t->depth); break;
        case 32: case 33: case 34: case 35: t->out->streams = true; break;
        case 39: case 40: masked(t, true); export(t, a, b, key); masked(t, false); break;
        default: FAIL(t, "control instruction %u", op); return;
        }
        if (t->failed || b >> 21 & 1) return;
    }
    FAIL(t, "program without an end");
}

static const char COMMON[] =
    "#version 310 es\nprecision highp float;\nprecision highp int;\n"
    // One text for both: Vulkan's compilers define VULKAN, and want every place
    // spelled out. Uniform blocks: 0 ours, 1 + stage * 17 + block, the registers last.
    "#ifdef VULKAN\n#define UB(n) set=0,binding=n,\n#define TX(n) layout(set=1,binding=n)\n#define LP(n) layout(location=n)\n"
    "#define VERTEX gl_VertexIndex\n#define INSTANCE gl_InstanceIndex\n"
    "#else\n#define UB(n)\n#define TX(n)\n#define LP(n)\n#define VERTEX gl_VertexID\n#define INSTANCE gl_InstanceID\n#endif\n"
    "#define I(x) floatBitsToInt(x)\n#define U(x) floatBitsToUint(x)\n#define F(x) intBitsToFloat(x)\n#define FU(x) uintBitsToFloat(x)\n"
    "#define BOOL(x) ((x)?intBitsToFloat(-1):0.0)\n"
    "float RCP(float x){return x==0.0?1e18:1.0/x;}\nfloat RSQ(float x){return x<=0.0?1e18:inversesqrt(x);}\nfloat LOG(float x){return x<=0.0?-127.0:log2(x);}\n"
    "float LIT(float a,float b,float c){return b<=0.0||c<=0.0||a<-1e37?-3.4e38:a*b;}\n"
    "layout(UB(0) std140) uniform KB{vec4 view;vec4 depth;float alpha;}K;\n";
// The GPU's own cube steps: face coordinates from 1 to 2, the face and the major axis.
static const char CUBES[] =
    "vec4 CUBE(vec3 d){vec3 a=abs(d);\n"
    "if(a.z>=a.x&&a.z>=a.y)return vec4(-d.y,d.z<0.0?-d.x:d.x,2.0*d.z,d.z<0.0?5.0:4.0);\n"
    "if(a.y>=a.x)return vec4(d.y<0.0?-d.z:d.z,d.x,2.0*d.y,d.y<0.0?3.0:2.0);\n"
    "return vec4(-d.y,d.x<0.0?d.z:-d.z,2.0*d.x,d.x<0.0?1.0:0.0);}\n"
    "vec3 UNCUBE(vec3 q){float s=q.x*2.0-3.0,u=q.y*2.0-3.0;int f=int(q.z+0.5)&7;\n"
    "return f==0?vec3(1.0,-u,-s):f==1?vec3(-1.0,-u,s):f==2?vec3(s,1.0,u):f==3?vec3(s,-1.0,-u):f==4?vec3(s,-u,1.0):vec3(-s,-u,-1.0);}\n";

static void declare(Text *o, const Translation *t, const ShaderKey *key) {
    const Shader *s = t->out;
    char stage = t->pixel ? 'P' : 'V';
    bool cubes = false; for (int i = 0; i < 16; i++) cubes |= (s->textures >> i & 1) && cube_arrays && key->dim[i] == 8;
    const int first = (int)(strchr(COMMON, '\n') - COMMON) + 1;
    add(o, "%.*s%s%s%s", first, COMMON, cubes ? "#extension GL_EXT_texture_cube_map_array : require\n" : "", COMMON + first, CUBES);
    for (int b = 0; b < 16; b++) if (s->blocks >> b & 1) add(o, "layout(UB(%d) std140) uniform %cB%d{vec4 v[%u];}B%d;\n", 1 + t->pixel * 17 + b, stage, b, s->block_size[b] > 1024 ? 1024u : s->block_size[b], b);
    if (s->constants) add(o, "layout(UB(%d) std140) uniform %cC{vec4 v[%u];}C;\n", 1 + t->pixel * 17 + 16, stage, s->constants);
    for (int i = 0; i < 16; i++) if (s->textures >> i & 1) {
        static const char *const kinds[] = {"2D", "2D", "3D", "Cube", "2D", "2DArray", "2D", "2D", "CubeArray"};
        bool shadow = s->compares >> i & 1;
        add(o, "TX(%d) uniform highp sampler%s%s %cT%d;\n#define T%d %cT%d\n", t->pixel ? i : 16 + i, key->dim[i] == 8 && !cube_arrays ? "2DArray" : kinds[key->dim[i] > 8 ? 1 : key->dim[i]], shadow ? "Shadow" : "", stage, i, i, stage, i);
    }
    add(o, "vec4 pv,gh,gv;float ps,gi;ivec4 AR;int AL;bool P;\n");
    add(o, "%s", t->cubes.s);
    if (t->indexed) add(o, "vec4 R[%u];\n", s->gprs); else for (u32 i = 0; i < s->gprs; i++) add(o, "vec4 R%u;\n", i);
}

// Then all of them are declared as an array.
static bool indexes_registers(const Translation *t) {
    for (u32 at = 0; at * 2 + 1 < t->words; at++) {
        u32 a = t->code[at * 2], b = t->code[at * 2 + 1];
        if (b >> 29 & 1) {
            u32 first = bits(a, 0, 22), count = bits(b, 18, 7) + 1;
            if ((first + count) * 2 > t->words) return false;
            const u32 *w = t->code + first * 2, *end = w + count * 2, *group = w;
            while (w < end) {
                if ((bits(w[0], 9, 1) && bits(w[0], 0, 9) < 128) || (bits(w[0], 22, 1) && bits(w[0], 13, 9) < 128) || bits(w[1], 28, 1) ||
                    (bits(w[1], 15, 3) && bits(w[1], 9, 1) && bits(w[1], 0, 9) < 128)) return true;
                bool last = w[0] >> 31;
                w += 2;
                if (last) { w += literal_words(group, (int)(w - group) / 2); group = w; }
            }
        } else if (b >> 21 & 1) break;
    }
    return false;
}

u32 shader_textures(const void *code, u32 bytes) {
    const u32 *c = code;
    u32 found = 0;
    for (u32 at = 0; at * 8 + 8 <= bytes; at++) {
        u32 a = c[at * 2], b = c[at * 2 + 1], op = bits(b, 23, 7);
        if (b >> 29 & 1) continue;             // arithmetic
        if (op == 1) for (u32 i = 0, n = bits(b, 10, 3) + (bits(b, 19, 1) << 3) + 1; i < n && a * 8 + i * 16 + 16 <= bytes; i++) {
            u32 w = c[a * 2 + i * 4], id = bits(w, 8, 8);
            if (id < 16 && bits(w, 0, 5) != 14) found |= 1u << id;
        }
        if (b >> 21 & 1) break;
    }
    return found;
}

// regs: the shader's register values, in guest order, as GX2 keeps them.
static u32 be(const u32 *p) { return __builtin_bswap32(*p); }

static const u32 BLOOM_FIRST = 0x97661638;     // the sum of its code
bool shader_translate(const void *code, u32 bytes, const u32 *regs, bool pixel, const ShaderKey *key, Shader *out) {
    memset(out, 0, sizeof *out);
    Translation t = {.code = code, .words = bytes / 4, .pixel = pixel, .out = out};
    t.indexed = indexes_registers(&t);
    add(&t.body, ""); add(&t.cubes, "");
    flow(&t, key);
    if (t.failed) { free(t.body.s); free(t.cubes.s); return false; }

    Text o = {0}; add(&o, "");
    if (pixel) {
        u32 inputs = be(regs + 4), control = be(regs + 2), control1 = be(regs + 3);
        if (inputs > 32) inputs = 32;
        if (inputs > out->gprs) out->gprs = inputs;
        u32 at = bits(control, 10, 5), face = bits(control1, 12, 5);
        if (bits(control, 8, 1) && at >= out->gprs) out->gprs = at + 1;
        if (bits(control1, 8, 1) && face >= out->gprs) out->gprs = face + 1;
        declare(&o, &t, key);
        Text start = {0}; add(&start, "");
        for (u32 i = 0; i < inputs; i++) {
            u32 k = be(regs + 5 + i), semantic = bits(k, 0, 8);
            char r[24]; whole(r, &t, i);
            int param = -1;
            for (int p = 0; p < 32; p++) if (key->semantic[p] == semantic) { param = p; break; }
            if (param < 0 || !(key->params >> param & 1)) { add(&start, "%s=vec4(%s,%s);\n", r, bits(k, 8, 2) >= 2 ? "1.0,1.0,1.0" : "0.0,0.0,0.0", bits(k, 8, 2) & 1 ? "1.0" : "0.0"); continue; }
            if (!(out->params >> param & 1)) add(&o, "LP(%d) %sin vec4 p%d;\n", param, bits(k, 10, 1) ? "flat " : "", param);
            out->params |= 1u << param;
            if (bits(k, 10, 1)) out->flat |= 1u << param;
            add(&start, "%s=p%d;\n", r, param);
        }
        if (bits(control, 8, 1)) { char r[24]; whole(r, &t, at); add(&start, "%s=vec4(gl_FragCoord.xy*K.view.xy,gl_FragCoord.z,1.0/gl_FragCoord.w);\n", r); }
        if (bits(control1, 8, 1)) { char r[24]; whole(r, &t, face); add(&start, "%s.%c=gl_FrontFacing?1.0:-1.0;\n", r, XYZW[bits(control1, 9, 2)]); }
        for (int i = 0; i < 8; i++) if (out->targets >> i & 1) add(&o, "layout(location=%d) out %svec4 o%d;\n", i, key->raw && !i ? "u" : "", i);
        add(&o, "void main(){\n%s", start.s);
        free(start.s);
    } else {
        // Each attribute is an input at its place in the fetch shader.
        u32 semantics = be(regs + 16);
        if (semantics > 32) semantics = 32;
        if (semantics + 1 > out->gprs) out->gprs = semantics + 1;
        declare(&o, &t, key);
        for (u32 i = 0; i < key->attributes; i++) add(&o, "layout(location=%u) in %svec4 i%u;\n", i, key->attribute[i].kind == 1 ? "u" : key->attribute[i].kind == 2 ? "i" : "", i);
        for (int i = 0; i < 32; i++) if (out->params >> i & 1) add(&o, "LP(%d) %sout vec4 p%d;\n", i, key->flat >> i & 1 ? "flat " : "", i);
        // Several passes draw the same things and compare depths for equality.
        add(&o, "invariant gl_Position;\nvoid main(){\n");
        char r0[24]; whole(r0, &t, 0);
        add(&o, "%s=vec4(F(VERTEX),0.0,0.0,F(INSTANCE));\n", r0);
        for (u32 s = 0; s < semantics; s++)
            for (u32 i = 0; i < key->attributes; i++) if (key->attribute[i].semantic == bits(be(regs + 17 + s), 0, 8)) {
                char r[24], v[96], n[16]; whole(r, &t, s + 1);
                sprintf(n, "i%u", i);
                if (key->attribute[i].kind) sprintf(n, "j%u", i), add(&o, "vec4 j%u=%s(i%u);\n", i, key->attribute[i].kind == 1 ? "uintBitsToFloat" : "intBitsToFloat", i);
                u32 sel[4]; for (int k = 0; k < 4; k++) sel[k] = key->attribute[i].sel[k];
                add(&o, "%s=%s;\n", r, swizzle(v, n, sel));
            }
    }
    add(&o, "bool a0=true");
    for (int i = 1; i <= t.max_depth; i++) add(&o, ",a%d=true", i);
    u32 sum = 0; for (u32 i = 0; i < bytes / 4; i++) sum = sum * 31 + be((const u32 *)code + i);
    add(&o, ";\n%s", t.body.s);
    // The first pass of the bloom. On Mali now and then a pixel of the scene has
    // a red that is no number; the blurs after this made that a rectangle without
    // red, 440 of 640 pixels wide. False for infinity and NaN: those become 0.
    if (pixel && sum == BLOOM_FIRST) add(&o, "o0=vec4(o0.x<6e4?o0.x:0.0,o0.y<6e4?o0.y:0.0,o0.z<6e4?o0.z:0.0,o0.w);\n");
    // The console's rows run down and its depth from 0 to 1 unless told otherwise.
    if (!pixel) add(&o, "gl_Position.y=-gl_Position.y;\ngl_Position.z=gl_Position.z*K.depth.x-gl_Position.w*K.depth.y;\n"
        "#ifdef VULKAN\ngl_Position.z=(gl_Position.z+gl_Position.w)*0.5;\n%s#endif\n", strstr(t.body.s, "gl_PointSize") ? "" : "gl_PointSize=1.0;\n");
    add(&o, "}\n");
    out->numbered = !pixel && t.indexed;
    for (const char *at = t.body.s; !pixel && (at = strstr(at, "R0")); at += 2) {
        if (isalnum((unsigned char)at[2]) || (at > t.body.s && (isalnum((unsigned char)at[-1]) || at[-1] == '_')) || (at[2] == '.' && at[3] != 'x')) continue;
        out->numbered |= !(at[2] == '.' && at[4] == '=' && at[5] != '=');   // written first: ours is gone
        break;
    }
    free(t.body.s); free(t.cubes.s);
    out->text = o.s;
    if (!pixel) {
        out->semantics = 0;
        for (int i = 0; i < 32; i++) out->semantic[i] = (u8)(be(regs + 4 + i / 4) >> (i % 4 * 8));
        for (int i = 0; i < 32; i++) if (!(out->params >> i & 1)) out->semantic[i] = 255;
    }
    return true;
}

// --- fewer outputs ---

// Mali writes every output of a vertex to memory, 16 bytes each, and waits on
// that more than on arithmetic. So the parts the pixel shader reads are packed
// into as few outputs as they fit in, and the others aren't sent.

// Which parts of register r (its value on entry) the code reads before it has
// surely written them. A write inside an if or a loop doesn't count as sure.
static u32 parts_read(const char *code, const char *r) {
    const size_t n = strlen(r);
    u32 read = 0, written = 0, coming = 0, depth = 0, sure = 0; const char *until = NULL;   // sure: blocks without a condition, a bit each
    for (const char *c = code; *c; c++) {
        if (c == until) { written |= coming; until = NULL; }
        if (*c == '{') {
            const char *line = c; while (line > code && line[-1] != '\n') line--;
            if (++depth > 31) return 15;
            sure = (sure & ~(1u << depth)) | (u32)(strncmp(line, "if(", 3) && strncmp(line, "for(", 4)) << depth;
        } else if (*c == '}') { if (depth) depth--; }
        if (strncmp(c, r, n) || isalnum((unsigned char)c[n]) || c[n] == '_' || (c > code && (isalnum((unsigned char)c[-1]) || c[-1] == '_' || c[-1] == '.'))) continue;
        const char *e = c + n; u32 parts = 0;
        if (*e == '.') for (e++; isalpha((unsigned char)*e); e++) { const char *at = strchr("xyzw", *e); parts |= at ? 1u << (at - "xyzw") : 15; }
        else { read |= 15 & ~written; continue; }
        const bool starts = c == code || strchr("\n;{}", c[-1]);
        if (!starts || *e != '=' || e[1] == '=') { read |= parts & ~written; continue; }
        const u32 all = ((2u << depth) - 1) & ~1u;   // the blocks we are in
        if ((sure & all) == all) { coming = parts; until = strchr(e, ';'); }   // what it is made of comes first
    }
    return read;
}
static const char *after(const char *text, const char *what) { const char *at = strstr(text, what); return at ? at + strlen(what) : NULL; }
bool shaders_join(const Shader *vertex, const Shader *pixel, char *joined[2]) {
    const char *vmain = after(vertex->text, "void main(){\n"), *pmain = after(pixel->text, "void main(){\n");
    if (!vmain || !pmain || strstr(pixel->text, "vec4 R[")) return false;
    u32 parts[32] = {0};
    for (int i = 0; i < 32; i++) if (pixel->params >> i & 1) {
        char line[16]; sprintf(line, "=p%d;\n", i);
        for (const char *at = pmain; (at = strstr(at, line)); at++) {   // "R5=p3;"
            const char *from = at; while (from > pmain && from[-1] != '\n') from--;
            char r[16]; if (at - from >= (long)sizeof r) return false;
            memcpy(r, from, (size_t)(at - from)); r[at - from] = 0;
            parts[i] |= parts_read(at + strlen(line), r);
        }
    }
    struct { u32 n; bool flat; u8 param[4], part[4]; } slot[32]; u32 slots = 0;
    static const int sizes[] = {4, 2, 3, 1};   // pairs start at a slot's x or z, others may go on in the next slot
    for (int flat = 0; flat < 2; flat++)
        for (int z = 0; z < 4; z++) for (int i = 0; i < 32; i++) if (__builtin_popcount(parts[i]) == sizes[z] && (int)(pixel->flat >> i & 1) == flat)
            for (int k = 0; k < 4; k++) if (parts[i] >> k & 1) {
                if (!slots || slot[slots - 1].n == 4 || slot[slots - 1].flat != flat) { slot[slots].n = 0; slot[slots++].flat = flat; }
                const u32 s = slots - 1;
                slot[s].param[slot[s].n] = (u8)i; slot[s].part[slot[s].n++] = (u8)k;
            }
    static const char *const type[] = {"", "float", "vec2", "vec3", "vec4"};
    for (int stage = 0; stage < 2; stage++) {
        Text o = {0}; add(&o, "");
        const char *main = stage ? pmain : vmain;
        for (const char *line = stage ? pixel->text : vertex->text, *end; *line; line = end) {
            end = strchr(line, '\n'); end = end ? end + 1 : line + strlen(line);
            const char *p = line < main && !strncmp(line, "LP(", 3) ? strstr(line, " vec4 p") : NULL;
            if (!stage && !strcmp(line, "}\n")) for (u32 s = 0; s < slots; s++) {   // the end of the vertex shader
                add(&o, "q%u=%s(", s, type[slot[s].n]);
                for (u32 k = 0; k < slot[s].n; k++) add(&o, "%sp%d.%c", k ? "," : "", slot[s].param[k], XYZW[slot[s].part[k]]);
                add(&o, ");\n");
            }
            if (!strncmp(line, "gl_PointSize=1.0;\n", 18)) continue;   // 1 without it too
            if (p && p < end) add(&o, "%.*s", (int)(end - p - 1), p + 1); else add(&o, "%.*s", (int)(end - line), line);
            if (end != main) continue;
            for (int i = 0; stage && i < 32; i++) if (pixel->params >> i & 1) {
                add(&o, "p%d=vec4(", i);
                for (int k = 0; k < 4; k++) {
                    char from[8] = "0.0";
                    for (u32 s = 0; s < slots; s++) for (u32 j = 0; j < slot[s].n; j++) if (slot[s].param[j] == i && slot[s].part[j] == k) sprintf(from, slot[s].n > 1 ? "q%u.%c" : "q%u", s, XYZW[j]);
                    add(&o, "%s%s", k ? "," : "", from);
                }
                add(&o, ");\n");
            }
        }
        // The new inputs or outputs go before main, and before the vertex shader's "invariant".
        Text whole = {0}; add(&whole, "");
        const char *split = strstr(o.s, stage ? "void main(){\n" : "invariant gl_Position;\n");
        add(&whole, "%.*s", (int)(split - o.s), o.s);
        for (u32 s = 0; s < slots; s++) add(&whole, "LP(%u) %s%s %s q%u;\n", s, slot[s].flat ? "flat " : "", stage ? "in" : "out", type[slot[s].n], s);
        add(&whole, "%s", split);
        free(o.s); joined[stage] = whole.s;
    }
    return true;
}

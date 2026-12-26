// What translated code is written in. Guest memory is big-endian.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

#define INLINE static inline __attribute__((always_inline))

typedef struct Ctx {
    u32 r[32];
    u32 lr, ctr;
    u8 cr[8];          // LT 8, GT 4, EQ 2, SO 1
    u32 ca;
    u32 reserved, reserved_value;
    u32 spins;
    double f[32][2];
    void *thread;      // the runtime's
    u32 core;          // what OSGetCoreId says
} Ctx;

typedef void Fn(Ctx *restrict c, u8 *m);
// Only the registers are a thread's own: memory must not be restrict, other threads write it.
#define FN(name) void name(Ctx *restrict c, u8 *m)

Fn *lookup(u32 address);                       // never null: ends the game on a bad address
void unsupported(Ctx *c, u32 at, u32 word);
void trap(Ctx *c);
void spinning(Ctx *c);                         // lets other threads have the core
// In loops that wait for memory to change: read it again each time round.
#define SPIN() do { __asm__ volatile("" ::: "memory"); if (!(++c->spins & 1023)) spinning(c); } while (0)

#define R(n) c->r[n]
#define F0(n) c->f[n][0]
#define F1(n) c->f[n][1]
#define CR(n) c->cr[n]
#define LR c->lr
#define CTR c->ctr
#define CA c->ca
#define CALL(name) name(c, m)
#ifdef CALL_PROFILE                            // make calls: which function each indirect call reached
void call_note(u32 site, u32 to);
#define CALLR(a) (call_note(LR, a), lookup(a)(c, m))
#define CALLR_IS(at, name, a) CALLR(a)
#define CALLR_IS2(at, name, at2, name2, a) CALLR(a)
#else
#define CALLR(a) lookup(a)(c, m)
#endif
// An indirect call that a race showed mostly goes to one function.
#ifndef CALLR_IS
#define CALLR_IS(at, name, a) do { u32 to_ = (a); if (__builtin_expect(to_ == (at), 1)) name(c, m); else lookup(to_)(c, m); } while (0)
#define CALLR_IS2(at, name, at2, name2, a) do { const u32 to_ = (a); if (to_ == (at)) name(c, m); else if (to_ == (at2)) name2(c, m); else lookup(to_)(c, m); } while (0)
#endif
#define TAIL(name) do { name(c, m); return; } while (0)
#define TAILR(a) do { lookup(a)(c, m); return; } while (0)
#define UNSUPPORTED(at, w) unsupported(c, at, w)

#define CRBIT(n) ((CR((n) >> 2) >> (3 - ((n) & 3))) & 1)
#define SETCR(n, v) do { int b = 3 - ((n) & 3); \
    CR((n) >> 2) = (u8)((CR((n) >> 2) & ~(1 << b)) | ((v) & 1) << b); } while (0)
#define CMPS(f, x, y) do { s32 p = (s32)(x), q = (s32)(y); CR(f) = p < q ? 8 : p > q ? 4 : 2; } while (0)
#define CMPU(f, x, y) do { u32 p = (x), q = (y); CR(f) = p < q ? 8 : p > q ? 4 : 2; } while (0)
#define FCMP(f, x, y) do { double p = (x), q = (y); CR(f) = p < q ? 8 : p > q ? 4 : p == q ? 2 : 1; } while (0)
#define REC(v) CMPS(0, v, 0)

INLINE u32 ROTL(u32 v, u32 n) { return v << (n & 31) | v >> (-n & 31); }
INLINE u32 CLZ(u32 v) { return v ? (u32)__builtin_clz(v) : 32; }
INLINE u32 DIVU(u32 a, u32 b) { return b ? a / b : 0; }
INLINE u32 DIVS(u32 a, u32 b) {
    if (b == 0 || (a == 0x80000000u && b == 0xffffffffu)) return (s32)a < 0 ? 0xffffffffu : 0;
    return (u32)((s32)a / (s32)b);
}
INLINE u32 addc_(u32 *ca, u32 a, u32 b, u32 in) {
    u64 v = (u64)a + b + in;
    *ca = (u32)(v >> 32);
    return (u32)v;
}
#define ADDC(a, b, in) addc_(&CA, a, b, in)
#define SUBC(a, b, in) addc_(&CA, ~(a), b, in)
INLINE u32 sraw_(u32 *ca, u32 v, u32 n) {
    if (n > 31) { *ca = v >> 31; return (u32)((s32)v >> 31); }
    *ca = (s32)v < 0 && (v & ((1u << n) - 1)) != 0;
    return (u32)((s32)v >> n);
}
#define SRAW(v, n) sraw_(&CA, v, n)
INLINE u32 mfcr_(const u8 *cr) {
    u32 v = 0;
    for (int i = 0; i < 8; i++) v = v << 4 | cr[i];
    return v;
}
#define MFCR() mfcr_(&CR(0))
#define MTCRF(mask, v) do { for (int i = 0; i < 8; i++) if ((mask) & 0x80 >> i) CR(i) = (v) >> (28 - i * 4) & 15; } while (0)
#define TRAPW(to, a, b) do { u32 p = (a), q = (b); \
    if (((to) & 16 && (s32)p < (s32)q) || ((to) & 8 && (s32)p > (s32)q) || ((to) & 4 && p == q) || \
        ((to) & 2 && p < q) || ((to) & 1 && p > q)) trap(c); } while (0)

// memcpy keeps these free of aliasing and alignment trouble; each is one or two instructions.
typedef u64 EA;
#define AT(r, offset) ((EA)(r) + (EA)(s64)(offset))
#define ACCESS(T, name, swap) \
    INLINE T get_##name(const u8 *m, EA a) { T v; memcpy(&v, m + a, sizeof v); return swap(v); } \
    INLINE void put_##name(u8 *m, EA a, T v) { v = swap(v); memcpy(m + a, &v, sizeof v); }
#define KEEP(v) (v)
ACCESS(u8, 8, KEEP) ACCESS(u16, 16, __builtin_bswap16) ACCESS(u32, 32, __builtin_bswap32) ACCESS(u64, 64, __builtin_bswap64)
ACCESS(u16, 16r, KEEP) ACCESS(u32, 32r, KEEP)
#define L8(a) ((u32)get_8(m, a))
#define L16(a) ((u32)get_16(m, a))
#define L16S(a) ((u32)(s32)(s16)get_16(m, a))
#define L32(a) get_32(m, a)
#define L16R(a) ((u32)get_16r(m, a))
#define L32R(a) get_32r(m, a)
#define S8(a, v) put_8(m, a, (u8)(v))
#define S16(a, v) put_16(m, a, (u16)(v))
#define S32(a, v) put_32(m, a, v)
#define S16R(a, v) put_16r(m, a, (u16)(v))
#define S32R(a, v) put_32r(m, a, v)
#define DCBZ(a) memset(m + ((a) & ~31u), 0, 32)
#define SYNC() __atomic_thread_fence(__ATOMIC_SEQ_CST)

INLINE u64 BITS(double v) { u64 b; memcpy(&b, &v, 8); return b; }
INLINE double FROMBITS(u64 b) { double v; memcpy(&v, &b, 8); return v; }
// The processor's own conversions: only a signalling NaN changes (to a quiet
// one), and the game always rounds to single before it stores one.
INLINE double lfs_(u32 b) { float v; memcpy(&v, &b, 4); return v; }
INLINE u32 stfs_(double v) { float f = (float)v; u32 b; memcpy(&b, &f, 4); return b; }
#define LFS(a) lfs_(get_32(m, a))
#define STFS(a, v) put_32(m, a, stfs_(v))
#define LFD(a) FROMBITS(get_64(m, a))
#define STFD(a, v) put_64(m, a, BITS(v))
#define SINGLE(v) ((double)(float)(v))
#define FABS(v) __builtin_fabs(v)
#define FMADD(a, b, d) __builtin_fma(a, b, d)
#define FMSUB(a, b, d) __builtin_fma(a, b, -(d))
#define RSQRT(v) (1.0 / __builtin_sqrt(v))     // the console's is an estimate good to 1/4096
INLINE double fctiw_(double v) {
    s32 i = v != v ? INT32_MIN : v >= 2147483647.0 ? INT32_MAX : v <= -2147483648.0 ? INT32_MIN : (s32)v;
    return FROMBITS(0xfff8000000000000ull | (u32)i);
}
#define FCTIWZ(v) fctiw_(v)
#define FCTIW(v) fctiw_(__builtin_nearbyint(v))

INLINE s32 clamp_(double v, s32 lo, s32 hi) { return v != v ? 0 : v <= lo ? lo : v >= hi ? hi : (s32)v; }
#define PL_F(a) LFS(a)
#define PL_U8(a) ((double)get_8(m, a))
#define PL_U16(a) ((double)get_16(m, a))
#define PL_I8(a) ((double)(s8)get_8(m, a))
#define PL_I16(a) ((double)(s16)get_16(m, a))
#define PS_F(a, v) STFS(a, v)
#define PS_U8(a, v) S8(a, clamp_(v, 0, 255))
#define PS_U16(a, v) S16(a, clamp_(v, 0, 65535))
#define PS_I8(a, v) S8(a, clamp_(v, -128, 127))
#define PS_I16(a, v) S16(a, clamp_(v, -32768, 32767))

INLINE u32 lwarx_(Ctx *c, u8 *m, u32 a) {
    u32 raw = __atomic_load_n((u32 *)(m + a), __ATOMIC_ACQUIRE);
    c->reserved = a; c->reserved_value = raw;
    return __builtin_bswap32(raw);
}
INLINE u8 stwcx_(Ctx *c, u8 *m, u32 a, u32 v) {
    u32 raw = c->reserved_value;
    int ok = c->reserved == a && __atomic_compare_exchange_n((u32 *)(m + a), &raw, __builtin_bswap32(v), 0,
                                                            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    c->reserved = 1;   // no word has this address
    return ok ? 2 : 0;
}
#define LWARX(a) lwarx_(c, m, a)
#define STWCX(a, v) (CR(0) = stwcx_(c, m, a, v))

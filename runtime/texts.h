// The texts of shaders and their names: what render_vk.c gives glslangValidator, and tools/makeshaders.c without a game.
#pragma once
#include "shader.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAYBE __attribute__((unused))

// A shader's name is this of its text, from 21.
static MAYBE u64_t hash(const void *p, size_t n, u64_t h) {
    const u8 *b = p;
    for (; n >= 8; n -= 8, b += 8) { u64_t v; memcpy(&v, b, 8); h = (h ^ v) * 0x9e3779b97f4a7c15u; h ^= h >> 32; }
    for (; n; n--) h = (h ^ *b++) * 0x100000001b3u;
    return h;
}

// --- ours ---

static MAYBE const char flat_vertex[] = "#version 450\nlayout(push_constant) uniform P{vec4 at,by;};\nlayout(location=0) out vec2 t;\nvoid main(){vec2 p=vec2(gl_VertexIndex*2&2,gl_VertexIndex&2);gl_Position=vec4(p*2.-1.,0,1);t=at.xy+p.x*by.xy+p.y*by.zw;}\n";
static MAYBE const char flat_as_is[] = "#version 450\nlayout(binding=0) uniform sampler2D s;\nlayout(location=0) in vec2 t;\nlayout(location=0) out vec4 c;\nvoid main(){c=texture(s,t);}\n";
enum { KEEPS, LIGHT, MOVES, CUTS, MIXES, BETWEENS };   // pictures in between: see render_vk.c
static MAYBE const char *const between_text[BETWEENS] = {
    flat_as_is,
    // the mean of 4x4 pixels: four times one of 2x2 the sampler makes
    "#version 450\nlayout(binding=0) uniform sampler2D s;\nlayout(location=0) out vec4 c;\nvoid main(){vec2 at=floor(gl_FragCoord.xy)*4.+1.,by=1./vec2(textureSize(s,0));float l=0.;"
    "for(int i=0;i<4;i++)l+=dot(textureLod(s,(at+vec2(i&1,i>>1)*2.)*by,0.).rgb,vec3(.299,.587,.114));c=vec4(l*.25);}\n",
    // the step each way from halfway, up to 4 of these pixels, that fits best; standing still wins a tie. x and y so that 0 comes out exact; z: how badly it fits
    "#version 450\nlayout(binding=0) uniform sampler2D earlier;\nlayout(binding=1) uniform sampler2D newer;\nlayout(location=0) out vec4 c;\nvoid main(){ivec2 size=textureSize(earlier,0)-1,from=ivec2(gl_FragCoord.xy)*4,go=ivec2(0);float best=1e9;"
    "for(int dy=-4;dy<=4;dy++)for(int dx=-4;dx<=4;dx++){ivec2 d=ivec2(dx,dy);float cost=.02*float(abs(dx)+abs(dy));"
    "for(int y=0;y<4;y++)for(int x=0;x<4;x++){ivec2 at=from+ivec2(x,y);cost+=abs(texelFetch(earlier,clamp(at-d,ivec2(0),size),0).r-texelFetch(newer,clamp(at+d,ivec2(0),size),0).r);}"
    "if(cost<best){best=cost;go=d;}}"
    "best/=16.;c=vec4(vec2(best<.025?go+4:ivec2(4))*28./255.,min(best*4.,1.),1.);}\n",
    // z: 1 where nearly nothing fits, a cut. Fast turns come to .05 on average, a cut to .27
    "#version 450\nlayout(binding=0) uniform sampler2D s;\nlayout(location=0) out vec4 c;\nvoid main(){float sum=0.;for(int y=0;y<6;y++)for(int x=0;x<8;x++)sum+=textureLod(s,(vec2(x,y)+.5)/vec2(8,6),0.).z;"
    "c=vec4(texelFetch(s,ivec2(gl_FragCoord.xy),0).xy,sum/48.>.4?1.:0.,1.);}\n",
    // after a cut the newer one; where the two disagree the block's movement isn't this pixel's: a mix in place ghosts there rather than tears
    // what's the same in both stood still, like most of the race's numbers, whatever its block does
    "#version 450\nlayout(push_constant) uniform P{layout(offset=32) float along;};\nlayout(binding=0) uniform sampler2D earlier;\nlayout(binding=1) uniform sampler2D newer;\nlayout(binding=2) uniform sampler2D motion;\nlayout(location=0) in vec2 t;\nlayout(location=0) out vec4 c;\n"
    "void main(){vec2 size=vec2(textureSize(earlier,0));vec3 m=textureLod(motion,t*size/(vec2(textureSize(motion,0))*16.),0.).xyz;vec3 whole=textureLod(newer,t,0.).rgb;if(m.z>.5){c=vec4(whole,1);return;}"
    "vec2 d=(m.xy*(255./28.)-4.)*8./size;vec3 a=textureLod(earlier,t-along*d,0.).rgb,b=textureLod(newer,t+(1.-along)*d,0.).rgb;"
    "vec3 was=textureLod(earlier,t,0.).rgb;c=vec4(mix(mix(was,whole,along),mix(a,b,along),(1.-smoothstep(.08,.25,length(a-b)))*smoothstep(.02,.06,length(was-whole))),1);}\n"};

// --- the game's ---

static MAYBE u32 block_bytes(const Shader *s, int i) { return i == 16 ? s->constants * 16 : (s->block_size[i] > 1024 ? 1024 : s->block_size[i]) * 16; }
// Mali reads uniform blocks with a load per vector, and most shaders wait on
// those loads. The driver keeps push constants in fast registers, so a shader's
// fixed reads of its blocks (Bn.v[k], C.v[k]; up to 32 vectors) come from a
// pushed block instead, gathered at each draw from the blocks already in the
// ring. The pixel shader's start at 0, the vertex shader's at 32 vectors, so
// each shader has one pushed form whatever it is paired with.
static MAYBE const char *pushed(const char *text, const Shader *const shader[2], u32 base, u8 *from, u8 *at, u32 *count, u32 *ringed, char *out, size_t room) {
    const char *body = strstr(text, "void main(){");
    *count = *ringed = 0;
    if (!body || strlen(text) + 96 > room) return text;
    char names[35][8] = {{0}};                  // block name by binding, from "layout(UB(19) std140) uniform PB1{vec4 v[36];}B1;"
    for (const char *d = text; (d = strstr(d, "layout(UB(")) && d < body; d++) {
        int n = atoi(d + 10); const char *e = strchr(d, '}'), *f = e ? strchr(e, ';') : NULL;
        if (n > 0 && n < 35 && f && f - e - 1 < 8) memcpy(names[n], e + 1, (size_t)(f - e - 1));
    }
    u32 n = 0; char *o = out;
    o += sprintf(o, "%.*slayout(push_constant) uniform PUB{", (int)(body - text), text);
    if (base) o += sprintf(o, "layout(offset=%u) ", base * 16);
    char *size = o + 7; o = stpcpy(o, "vec4 u[32];}PU;\n");
    for (const char *t = body; *t;) {
        const char *v = strstr(t, ".v[");
        if (!v) { o = stpcpy(o, t); break; }
        const char *a = v; while (a > t && (isalnum((unsigned char)a[-1]) || a[-1] == '_')) a--;
        int b = 0; for (int i = 1; i < 35 && !b; i++) if (names[i][0] && (size_t)(v - a) == strlen(names[i]) && !memcmp(a, names[i], (size_t)(v - a))) b = i;
        char *end; long k = strtol(v + 3, &end, 10);
        const int stage = b > 17, slot = (b - 1) % 17; const Shader *s = shader[stage];
        u8 want = b && end > v + 3 && *end == ']' && k >= 0 && k < 255 ? (u8)(k * 16 < (long)block_bytes(s, slot) ? k : 255) : 0;
        u32 j = 0; while (b && j < n && !(from[j] == b && at[j] == want)) j++;
        if (!b || end == v + 3 || *end != ']' || k < 0 || k >= 255 || (j == n && n == 32)) {   // a computed index, or no room: the block as it is
            *ringed |= b ? 1u << slot : ~0u;
            memcpy(o, t, (size_t)(v + 3 - t)); o += v + 3 - t; t = v + 3; continue;
        }
        if (j == n) { from[n] = (u8)b; at[n++] = want; }
        memcpy(o, t, (size_t)(a - t)); o += a - t; o += sprintf(o, "PU.u[%u]", j); t = end + 1;
    }
    if (!n) return text;
    size[0] = n >= 10 ? (char)('0' + n / 10) : ' '; size[1] = (char)('0' + n % 10);   // u[NN]
    *count = n;
    return out;
}
// The vertex shader for joined draws: the model's matrix, the one block of three
// vectors, becomes MANY of them, and each vertex says which is its own. A draw
// that wasn't joined after all says it as its first instance instead.
enum { MANY = 64, ID_AT = 15 };
static MAYBE bool many_text(const char *text, u32 block, char *out, size_t room) {
    char name[16], decl[48], id_at[32]; sprintf(name, "B%u.v[", block);
    sprintf(decl, "uniform VB%u{vec4 v[3];}", block); sprintf(id_at, "layout(location=%u) in ", ID_AT);
    const char *d = strstr(text, decl), *body = strstr(text, "invariant gl_Position;\nvoid main(){\n");
    if (!d || !body || d > body || strstr(text, id_at) || strlen(text) * 2 + 256 > room) return false;
    char *o = out + sprintf(out, "%.*suniform VB%u{vec4 v[%u];}%.*s%suint ID;\ninvariant gl_Position;\nvoid main(){\nint D=(int(ID)+gl_InstanceIndex)*3;\n",
                            (int)(d - text), text, block, 3 * MANY, (int)(body - d - (long)strlen(decl)), d + strlen(decl), id_at);
    for (const char *t = strchr(body, '{') + 2; *t;) {
        if (!strncmp(t, name, strlen(name)) && !isalnum((unsigned char)t[-1])) {
            t += strlen(name); if (!isdigit((unsigned char)*t)) return false;
            o = stpcpy(stpcpy(o, name), "D+");
        } else if (!strncmp(t, "F(INSTANCE)", 11)) { o = stpcpy(o, "0.0"); t += 11; }
        else *o++ = *t++;
    }
    *o = 0;
    return true;
}

// What fades out is drawn with one more line, which drops what can't be seen. Which things do is up to the race, so
// each pixel shader is made in both forms, though a race may only meet one. The other one of text; NULL: it has none.
static MAYBE char *fading(const char *text) {   // the caller frees it
    static const char start[] = "if((", end[] = ").w<=K.alpha)discard;\n";
    if (!strstr(text, "float alpha;}K;")) return NULL;
    for (const char *line = text; line; line = strchr(line, '\n'), line += line != NULL) {
        if (strncmp(line, "o0=vec4(", 8)) continue;
        const char *stop = strchr(line, '\n'), *before = NULL;
        if (!stop || stop[-2] != ')' || stop[-1] != ';') continue;
        const size_t n = (size_t)(stop - 1 - (line + 3)), more = strlen(start) + n + strlen(end), all = strlen(text), at = (size_t)(line - text);
        if (at >= more && !strncmp(line - more, start, 4) && !strncmp(line - more + 4, line + 3, n) && !strncmp(line - strlen(end), end, strlen(end))) before = line - more;
        if (!before && strstr(text, "K.alpha")) return NULL;
        char *o = malloc(all + more + 1);
        if (before) { memcpy(o, text, at - more); strcpy(o + at - more, line); }
        else sprintf(o, "%.*s%s%.*s%s%s", (int)at, text, start, (int)n, line + 3, end, line);
        return o;
    }
    return NULL;
}

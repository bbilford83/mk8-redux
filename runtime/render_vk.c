// The GPU side in Vulkan 1.3. What costs on the handhelds' Mali is the CPU time
// of a draw and the number of passes. So a clear becomes the way the next pass
// loads, a pass only starts with its first draw, uniforms are one buffer with
// moving offsets, and memory comes in few big blocks.
#define VK_NO_PROTOTYPES
#define _GNU_SOURCE
#include <sched.h>
#include <unistd.h>
#include "screen.h"
#include "simplify.h"
#include <time.h>
#include <vulkan/vulkan.h>
#include <stdbool.h>
#include <stdint.h>
typedef struct View { struct View *next; uint32_t key[6], serial; VkImageView view; } View;
typedef struct {
    VkImage image; VkFormat format; VkImageAspectFlags aspect;
    uint32_t block, at;                        // its memory
    View *views;
    struct Clear { uint32_t what, level, layer; VkClearValue color, depth; } clears[4];   // not done yet; what: 1 depth, 2 stencil, 4 color
    uint32_t pass, scene;                                 // the picture it was last drawn into
} Name;
typedef struct Linked { struct Linked *many; uint32_t own; VkPipelineLayout layout; VkDescriptorSetLayout sets[2]; VkDescriptorSet uniforms; VkShaderModule modules[2]; uint32_t serial, n; uint8_t binding[35], push_n, push_from[32], push_at[32], vpush_n, vpush_base, vpush_from[32], vpush_at[32]; uint32_t ringed[2]; uint64_t form[2]; uint8_t form_n[2]; } Linked;   // ringed: the blocks each stage still reads from the ring, 16: its constants; many: for joined draws, each with its own content of vertex block own - 1; form: the texts with everything pushed, as on the handhelds, by hash, vertex first
static double clock_ms(void);
bool setting_on(const char *name);
#include "guest_gpu.h"
#include "state.h"
#include "panel.h"
#include <ctype.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define FUNCTIONS(F) F(DestroyShaderModule) F(CmdPushConstants) F(CreateQueryPool) F(CmdWriteTimestamp) F(CmdResetQueryPool) F(CmdBeginQuery) F(CmdEndQuery) F(GetQueryPoolResults) F(GetDeviceQueue) F(CreateImage) F(DestroyImage) F(GetImageMemoryRequirements) F(GetImageSubresourceLayout) F(AllocateMemory) F(BindImageMemory) F(CreateImageView) F(DestroyImageView) \
    F(CreateBuffer) F(GetBufferMemoryRequirements) F(BindBufferMemory) F(MapMemory) F(CreateShaderModule) F(CreatePipelineLayout) F(CreateGraphicsPipelines) F(CreatePipelineCache) \
    F(CreateCommandPool) F(DestroyCommandPool) F(ResetCommandPool) F(AllocateCommandBuffers) F(BeginCommandBuffer) F(EndCommandBuffer) F(CmdBeginRendering) F(CmdEndRendering) F(CmdBindPipeline) \
    F(CmdBindDescriptorSets) F(CmdBindVertexBuffers) F(CmdBindIndexBuffer) F(CmdDrawIndexed) F(CmdCopyImageToBuffer) F(CmdFillBuffer) F(CmdCopyBufferToImage) F(CmdCopyImage) F(CmdBlitImage) \
    F(CmdClearColorImage) F(CmdClearDepthStencilImage) F(CmdPipelineBarrier) F(CmdSetViewport) F(CmdSetScissor) F(CmdSetDepthBias) F(CmdSetBlendConstants) F(CmdSetStencilReference) \
    F(CmdSetStencilCompareMask) F(CmdSetStencilWriteMask) F(QueueSubmit) F(CreateFence) F(GetFenceStatus) F(WaitForFences) F(ResetFences) F(CreateDescriptorSetLayout) F(CreateDescriptorPool) F(ResetDescriptorPool) \
    F(AllocateDescriptorSets) F(FreeDescriptorSets) F(UpdateDescriptorSets) F(CreateSampler) F(DestroyBuffer) F(FreeMemory) \
    F(DestroyPipeline) F(DestroyPipelineCache) F(GetPipelineCacheData) F(DestroyPipelineLayout) F(DestroyDescriptorSetLayout)
#define F(n) static PFN_vk##n vk##n;
FUNCTIONS(F)
#undef F
static void (*set_index_range)(VkCommandBuffer, u32, u32);   // of Pocket Native's Mali driver: saves it reading the indices
static VkInstance instance; static PFN_vkDestroyInstance instance_end;
static VkDevice device;
static VkQueue queue;
static VkPhysicalDeviceMemoryProperties memories;
static VkFormat depth_stencil;                 // for the 24 bit format some GPUs lack
static VkPipelineCache pipeline_cache;
static u32 serials;
static void check(VkResult r, const char *what) { if (r) { fprintf(stderr, "render: Vulkan error %d: %s\n", r, what); exit(1); } }
#define CHECK(x) check(x, #x)
#include "passes.h"

// --- frames ---

// Frames take turns: what one records with and writes to, the GPU is done with. With two, a long picture on
// the GPU keeps the drawing thread, and the game behind it, from starting the next. TURNS=3 lets them go on: no gain measured on the RG DS.
enum { TURNS = 3 };
static u32 turns_used = 2;
static u32 RING = 12 << 20, STAGING = 16 << 20;   // less where memory is short
typedef struct { VkCommandPool pool; VkCommandBuffer loads, draws; VkFence fence; bool sent, loading; u32 ring, wides, staged, shown, fed; uint64_t end; double at, made; } Turn;   // end: where its notes do; shown: its number at the panel; at: when the GPU got it; made: when its pool was
static Turn turns[TURNS], *turn = turns;
static struct { VkDescriptorPool pool; bool used; } own_sets[TURNS];   // see own_set
static struct { VkBuffer buffer; u8 *memory; } ring, staging, zeros;
static u32 uniform_align, ring_most, flushes, passes;
static uint64_t covered;                       // pixels of the areas passes drew to
static uint64_t fed_all, shaded, triangles;                        // vertices the GPU was given
static bool pack_vertices = true;              // NO_PACK=1 turns it off, to compare
static struct { VkPipeline pipeline; const Linked *program; VkDescriptorSet textures; VkBuffer indices; VkIndexType type; const struct Packed *packed; u32 base, stencil[2]; bool part, stenciled; } bound;   // part: only as many vertices as that draw needed; stenciled: stencil[] is set
static struct { Target t[9]; bool set, active, looks; } pass;
static bool unseen, unseen_by_vertices, unseen_copies;   // writes later reads must wait for

static u32 memory_type(u32 of, VkMemoryPropertyFlags want) {
    for (u32 i = 0; i < memories.memoryTypeCount; i++) if (of >> i & 1 && (memories.memoryTypes[i].propertyFlags & want) == want) return i;
    return want ? memory_type(of, 0) : 0;
}
static VkDeviceMemory made_memory;             // of the last buffer made
static VkBuffer buffer_make(u32 size, VkBufferUsageFlags use, VkMemoryPropertyFlags want, u8 **at) {
    VkBufferCreateInfo c = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    VkBuffer b; CHECK(vkCreateBuffer(device, &c, NULL, &b));
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(device, b, &r);
    VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = memory_type(r.memoryTypeBits, want)};
    VkDeviceMemory memory; CHECK(vkAllocateMemory(device, &a, NULL, &memory));
    CHECK(vkBindBufferMemory(device, b, memory, 0)); CHECK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)at));
    made_memory = memory;
    return b;
}
enum { SEEN = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT };

static void barrier(VkCommandBuffer c, VkPipelineStageFlags from, VkAccessFlags wrote, VkPipelineStageFlags to, VkAccessFlags reads) {
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = wrote, .dstAccessMask = reads};
    vkCmdPipelineBarrier(c, from, to, 0, 1, &b, 0, NULL, 0, NULL);
}
static void pass_end(void) { joined_draw(); if (pass.active) { vkCmdEndRendering(turn->draws); pass.active = false; unseen = unseen_by_vertices = true; } }
// Lets what comes next see what was drawn and copied; vertices and copies also wait if they read it.
static u32 pass_number, vertices_saw;          // counts passes and copies; the last one vertices waited for
static void settle(bool wide) {
    if (!(wide ? unseen_by_vertices : unseen)) return;
    const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, out = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkAccessFlags wrote = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, reads = wrote | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    barrier(turn->draws, tests | out | (unseen_copies ? VK_PIPELINE_STAGE_TRANSFER_BIT : 0), wrote | (unseen_copies ? VK_ACCESS_TRANSFER_WRITE_BIT : 0),
            tests | out | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | (wide ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT : 0), reads | (wide ? VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT : 0));
    unseen = false;
    if (wide) { unseen_by_vertices = unseen_copies = false; vertices_saw = pass_number; }
}
static void copied(void) { unseen = unseen_by_vertices = unseen_copies = true; }

// --- what nobody sees ---

// The GPU counts the pixels of the shapes native.c asks about (things.h), a few hundred
// a picture. PanVK ends the pass after every count, which took the RG DS from 77 to 165 ms
// a frame; with scripts/panvk-counts.patch and PANVK_FREE_COUNTS=1 a count costs next to nothing.
enum { COUNTS = 2048 };
static struct { VkQueryPool pool; u32 n; Shape *of[COUNTS]; u32 at[COUNTS]; bool check[COUNTS]; } counts[TURNS];
static u32 picture = 1;
// Where memory is short a turn ends after so many vertices, as the driver keeps some 45 bytes for each until the turn is done.
// The first pictures of Mount Wario have 5 million: after one with more than a million the next are cut smaller, others not at all.
static u32 fed_most = 1000000;
static void picture_fed(void) {
    static u64_t was; const u64_t now = fed_all; fed_most = now - was > 1000000 ? 300000 : 1000000; was = now;
}
// Only what goes into the scene itself says whether a shape shows; one that also goes elsewhere always does.
static bool shape_asks(void) {
    if (!shape || !(shape_word & SHAPE_ASK)) return false;
    if (view.width > 320 && (view.writes & 255) == 2) return false;                 // the first pass: the second decides
    const bool shadow = !(view.writes & 255) && view.t[8].image && view.t[8].image->s.width == view.t[8].image->s.height;
    if (view.width > 320 && !(view.writes & 255) && !shadow) return false;
    if (view.width > 320 && (shadow || view.writes & 1) && !(S.depth_control & 1) && counts[turn - turns].n < COUNTS) return true;
    shape->forced = picture;
    return false;
}
static void counts_read(int i) {
    static u32 pixels[COUNTS];
    const u32 n = counts[i].n; counts[i].n = 0;
    if (!n) return;
    CHECK(vkGetQueryPoolResults(device, counts[i].pool, 0, n, sizeof pixels, pixels, 4, VK_QUERY_RESULT_WAIT_BIT));
    if (getenv("HIDE_CHECK")) {                                                      // TEST
        static u32 told, pictures_, things_, big, worst, sum; static Shape nobody; u32 lost = 0;
        for (u32 q = 0; q < n; q++) if (counts[i].check[q]) { things_++; if (pixels[q]) { lost++; sum += pixels[q]; if (pixels[q] > 50) big++; if (pixels[q] > worst) worst = pixels[q]; } counts[i].of[q] = &nobody; }
        pictures_++; told += lost;
        if (pictures_ % 300 == 0) { fprintf(stderr, "HIDE_CHECK: %u draws left out, %u had pixels, %u over 50, worst %u, %.1f pixels a picture\n", things_, told, big, worst, sum / 300.0); told = things_ = big = worst = sum = 0; }
    }
    for (u32 q = 0; q < n; q++) counts[i].of[q]->pixels = counts[i].of[q]->forced >= counts[i].at[q];
    for (u32 q = 0; q < n; q++) counts[i].of[q]->pixels |= pixels[q];
    u32 again = 0, back = 0;
    for (u32 q = 0; q < n; q++) if (counts[i].of[q]->pixels != ~0u) {               // once each
        Shape *s = counts[i].of[q];
        if (s->hidden >= 2) { again++; back += s->pixels != 0; }
        __atomic_store_n(&s->hidden, s->pixels ? 0 : s->hidden + 1, __ATOMIC_RELAXED); s->pixels = ~0u;
    }
    if (again >= 8 && back * 4 > again) for (u32 k = 0; k < SHAPES; k++) __atomic_store_n(&shapes[k].hidden, 0, __ATOMIC_RELAXED);   // another view
}

// The driver takes over a third of the drawing thread's time, and sending a
// frame some 12 ms more on the RG DS. So a thread of its own, the player, does
// both: vkCmd... are ours, which note the call in a queue, and the player makes
// the calls in the same order. NO_PLAYER=1 leaves only the sending to it.
typedef struct { void (*play)(const void *); u32 size, pad; } Note;   // what the call needs follows
enum { QUEUE = 4 << 20, BATCH = 16 << 10 };
static u8 *notes;
static uint64_t noted, shown, played;          // bytes so far: written, given to the player, done by it
static bool player_waits;
static pthread_mutex_t play_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t play_more = PTHREAD_COND_INITIALIZER, play_done = PTHREAD_COND_INITIALIZER;
static uint64_t note_batch = BATCH;            // TEST: NOTE_BATCH=<KiB>
static void notes_give(void) {
    __atomic_store_n(&shown, noted, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&player_waits, __ATOMIC_SEQ_CST)) { pthread_mutex_lock(&play_lock); pthread_cond_signal(&play_more); pthread_mutex_unlock(&play_lock); }
}
static void played_wait(uint64_t to) {         // until the player has done so much
    if (__atomic_load_n(&played, __ATOMIC_ACQUIRE) >= to) return;
    pthread_mutex_lock(&play_lock); while (__atomic_load_n(&played, __ATOMIC_ACQUIRE) < to) pthread_cond_wait(&play_done, &play_lock); pthread_mutex_unlock(&play_lock);
}
static void *note(void (*play)(const void *), size_t size) {
    size = (sizeof(Note) + size + 15) & ~(size_t)15;
    u32 at = (u32)(noted % QUEUE), skip = at + size > QUEUE ? QUEUE - at : 0;   // the end is too short: nothing there
    if (noted + skip + size > __atomic_load_n(&played, __ATOMIC_ACQUIRE) + QUEUE) { notes_give(); played_wait(noted + skip + size - QUEUE); }
    if (skip) { *(Note *)(notes + at) = (Note){NULL, skip, 0}; noted += skip; at = 0; }
    Note *n = (Note *)(notes + at); *n = (Note){play, (u32)size, 0};
    return n + 1;
}
static void noted_one(void *body) { noted += ((Note *)body - 1)->size; if (noted - shown > note_batch) notes_give(); }
static void *player(void *unused) {
    (void)unused; prctl(PR_SET_NAME, "player");
    if (getenv("NOTE_BATCH")) note_batch = (uint64_t)atoi(getenv("NOTE_BATCH")) << 10;
    for (uint64_t at = 0;;) {
        uint64_t to = __atomic_load_n(&shown, __ATOMIC_ACQUIRE);
        if (at == to) {
            pthread_mutex_lock(&play_lock); __atomic_store_n(&player_waits, true, __ATOMIC_SEQ_CST);
            while ((to = __atomic_load_n(&shown, __ATOMIC_SEQ_CST)) == at) pthread_cond_wait(&play_more, &play_lock);
            __atomic_store_n(&player_waits, false, __ATOMIC_SEQ_CST); pthread_mutex_unlock(&play_lock);
        }
        while (at < to) { const Note *n = (const Note *)(notes + at % QUEUE); if (n->play) n->play(n + 1); at += n->size; }
        pthread_mutex_lock(&play_lock); __atomic_store_n(&played, at, __ATOMIC_RELEASE); pthread_cond_broadcast(&play_done); pthread_mutex_unlock(&play_lock);
    }
    return NULL;
}
// How long the GPU really worked, for Resolution's Auto: on a phone the fence says when Android took the picture before.
#ifdef __ANDROID__
static VkQueryPool clocks; static double clock_tick;   // two of each turn: its start and its end; clock_tick: in ms
static void clocks_open(float period) {
    const VkQueryPoolCreateInfo c = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * TURNS};
    if (period > 0 && !vkCreateQueryPool(device, &c, NULL, &clocks)) clock_tick = period / 1e6;
}
static float clocks_read(const Turn *turn, float other) {
    static uint64_t last; uint64_t at[2];
    if (!clock_tick || vkGetQueryPoolResults(device, clocks, (u32)(turn - turns) * 2, 2, sizeof at, at, 8, VK_QUERY_RESULT_64_BIT)) return other;
    const uint64_t from = at[0] > last ? at[0] : last; last = at[1];
    return at[1] > from ? (float)((double)(at[1] - from) * clock_tick) : 0;
}
#endif
typedef struct { Turn *turn; bool loading; } Send;
static void play_send(const void *q) {
    const Send *a = q; const VkCommandBuffer both[] = {a->turn->loads, a->turn->draws};
#ifdef __ANDROID__
    if (clock_tick) vkCmdWriteTimestamp(both[1], VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, clocks, (u32)(a->turn - turns) * 2 + 1);
#endif
    CHECK(vkEndCommandBuffer(both[0])); CHECK(vkEndCommandBuffer(both[1]));
    const VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = a->loading ? 2 : 1, .pCommandBuffers = a->loading ? both : both + 1};
    a->turn->at = lag_clock(); CHECK(vkQueueSubmit(queue, 1, &s, a->turn->fence));
}

// NOTED(name, parameters, fields, what notes them, the call): a call with nothing to follow.
#define NOTED(f, params, fields, set, call) \
    static PFN_vk##f do_##f; typedef struct { fields } N##f; \
    static void play_##f(const void *q) { const N##f *a = q; do_##f call; } \
    static VKAPI_ATTR void VKAPI_CALL note_##f params { N##f *a = note(play_##f, sizeof *a); *a = (N##f) set; noted_one(a); }
#define ARG(...) __VA_ARGS__
NOTED(CmdEndRendering, (VkCommandBuffer c), ARG(VkCommandBuffer c;), {c}, (a->c))
NOTED(CmdBindPipeline, (VkCommandBuffer c, VkPipelineBindPoint b, VkPipeline p), ARG(VkCommandBuffer c; VkPipelineBindPoint b; VkPipeline p;), ARG({c, b, p}), (a->c, a->b, a->p))
NOTED(CmdBindIndexBuffer, (VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkIndexType t), ARG(VkCommandBuffer c; VkBuffer b; VkDeviceSize o; VkIndexType t;), ARG({c, b, o, t}), (a->c, a->b, a->o, a->t))
NOTED(CmdDrawIndexed, (VkCommandBuffer c, uint32_t n, uint32_t i, uint32_t f, int32_t v, uint32_t s), ARG(VkCommandBuffer c; uint32_t n, i, f; int32_t v; uint32_t s;), ARG({c, n, i, f, v, s}), (a->c, a->n, a->i, a->f, a->v, a->s))
NOTED(CmdSetDepthBias, (VkCommandBuffer c, float x, float y, float z), ARG(VkCommandBuffer c; float x, y, z;), ARG({c, x, y, z}), (a->c, a->x, a->y, a->z))
NOTED(CmdSetBlendConstants, (VkCommandBuffer c, const float v[4]), ARG(VkCommandBuffer c; float v[4];), ARG({c, {v[0], v[1], v[2], v[3]}}), (a->c, a->v))
NOTED(CmdSetStencilReference, (VkCommandBuffer c, VkStencilFaceFlags f, uint32_t v), ARG(VkCommandBuffer c; VkStencilFaceFlags f; uint32_t v;), ARG({c, f, v}), (a->c, a->f, a->v))
NOTED(CmdSetStencilCompareMask, (VkCommandBuffer c, VkStencilFaceFlags f, uint32_t v), ARG(VkCommandBuffer c; VkStencilFaceFlags f; uint32_t v;), ARG({c, f, v}), (a->c, a->f, a->v))
NOTED(CmdSetStencilWriteMask, (VkCommandBuffer c, VkStencilFaceFlags f, uint32_t v), ARG(VkCommandBuffer c; VkStencilFaceFlags f; uint32_t v;), ARG({c, f, v}), (a->c, a->f, a->v))
NOTED(CmdResetQueryPool, (VkCommandBuffer c, VkQueryPool p, uint32_t f, uint32_t n), ARG(VkCommandBuffer c; VkQueryPool p; uint32_t f, n;), ARG({c, p, f, n}), (a->c, a->p, a->f, a->n))
NOTED(CmdBeginQuery, (VkCommandBuffer c, VkQueryPool p, uint32_t q, VkQueryControlFlags f), ARG(VkCommandBuffer c; VkQueryPool p; uint32_t q; VkQueryControlFlags f;), ARG({c, p, q, f}), (a->c, a->p, a->q, a->f))
NOTED(CmdEndQuery, (VkCommandBuffer c, VkQueryPool p, uint32_t q), ARG(VkCommandBuffer c; VkQueryPool p; uint32_t q;), ARG({c, p, q}), (a->c, a->p, a->q))
// One of each is all we ever pass to these.
NOTED(CmdSetViewport, (VkCommandBuffer c, uint32_t f, uint32_t n, const VkViewport *v), ARG(VkCommandBuffer c; uint32_t f, n; VkViewport v;), ARG({c, f, n, *v}), (a->c, a->f, a->n, &a->v))
NOTED(CmdSetScissor, (VkCommandBuffer c, uint32_t f, uint32_t n, const VkRect2D *v), ARG(VkCommandBuffer c; uint32_t f, n; VkRect2D v;), ARG({c, f, n, *v}), (a->c, a->f, a->n, &a->v))
NOTED(CmdCopyImageToBuffer, (VkCommandBuffer c, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *v), ARG(VkCommandBuffer c; VkImage i; VkImageLayout l; VkBuffer b; uint32_t n; VkBufferImageCopy v;), ARG({c, i, l, b, n, *v}), (a->c, a->i, a->l, a->b, a->n, &a->v))
NOTED(CmdFillBuffer, (VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t v), ARG(VkCommandBuffer c; VkBuffer b; VkDeviceSize o, n; uint32_t v;), ARG({c, b, o, n, v}), (a->c, a->b, a->o, a->n, a->v))
NOTED(CmdCopyBufferToImage, (VkCommandBuffer c, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *v), ARG(VkCommandBuffer c; VkBuffer b; VkImage i; VkImageLayout l; uint32_t n; VkBufferImageCopy v;), ARG({c, b, i, l, n, *v}), (a->c, a->b, a->i, a->l, a->n, &a->v))
NOTED(CmdCopyImage, (VkCommandBuffer c, VkImage i, VkImageLayout l, VkImage j, VkImageLayout k, uint32_t n, const VkImageCopy *v), ARG(VkCommandBuffer c; VkImage i; VkImageLayout l; VkImage j; VkImageLayout k; uint32_t n; VkImageCopy v;), ARG({c, i, l, j, k, n, *v}), (a->c, a->i, a->l, a->j, a->k, a->n, &a->v))
NOTED(CmdBlitImage, (VkCommandBuffer c, VkImage i, VkImageLayout l, VkImage j, VkImageLayout k, uint32_t n, const VkImageBlit *v, VkFilter f), ARG(VkCommandBuffer c; VkImage i; VkImageLayout l; VkImage j; VkImageLayout k; uint32_t n; VkImageBlit v; VkFilter f;), ARG({c, i, l, j, k, n, *v, f}), (a->c, a->i, a->l, a->j, a->k, a->n, &a->v, a->f))
NOTED(CmdClearColorImage, (VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearColorValue *x, uint32_t n, const VkImageSubresourceRange *v), ARG(VkCommandBuffer c; VkImage i; VkImageLayout l; VkClearColorValue x; uint32_t n; VkImageSubresourceRange v;), ARG({c, i, l, *x, n, *v}), (a->c, a->i, a->l, &a->x, a->n, &a->v))
NOTED(CmdClearDepthStencilImage, (VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearDepthStencilValue *x, uint32_t n, const VkImageSubresourceRange *v), ARG(VkCommandBuffer c; VkImage i; VkImageLayout l; VkClearDepthStencilValue x; uint32_t n; VkImageSubresourceRange v;), ARG({c, i, l, *x, n, *v}), (a->c, a->i, a->l, &a->x, a->n, &a->v))
// These have more behind them.
static PFN_vkCmdPipelineBarrier do_CmdPipelineBarrier;
typedef struct { VkCommandBuffer c; VkPipelineStageFlags from, to; bool memory, image; VkMemoryBarrier m; VkImageMemoryBarrier i; } NBarrier;
static void play_CmdPipelineBarrier(const void *q) { const NBarrier *a = q; do_CmdPipelineBarrier(a->c, a->from, a->to, 0, a->memory, &a->m, 0, NULL, a->image, &a->i); }
static VKAPI_ATTR void VKAPI_CALL note_CmdPipelineBarrier(VkCommandBuffer c, VkPipelineStageFlags from, VkPipelineStageFlags to, VkDependencyFlags d, uint32_t nm, const VkMemoryBarrier *mb, uint32_t nb, const VkBufferMemoryBarrier *bb, uint32_t ni, const VkImageMemoryBarrier *ib) {
    (void)d; (void)nb; (void)bb;               // never any
    NBarrier *a = note(play_CmdPipelineBarrier, sizeof *a); a->c = c; a->from = from; a->to = to; a->memory = nm; a->image = ni; if (nm) a->m = *mb; if (ni) a->i = *ib; noted_one(a);
}
static PFN_vkCmdPushConstants do_CmdPushConstants;
typedef struct { VkCommandBuffer c; VkPipelineLayout l; VkShaderStageFlags s; u32 at, size, v[]; } NPush;
static void play_CmdPushConstants(const void *q) { const NPush *a = q; do_CmdPushConstants(a->c, a->l, a->s, a->at, a->size, a->v); }
static VKAPI_ATTR void VKAPI_CALL note_CmdPushConstants(VkCommandBuffer c, VkPipelineLayout l, VkShaderStageFlags s, uint32_t at, uint32_t size, const void *v) {
    NPush *a = note(play_CmdPushConstants, sizeof *a + size); a->c = c; a->l = l; a->s = s; a->at = at; a->size = size; memcpy(a->v, v, size); noted_one(a);
}
static PFN_vkCmdBindDescriptorSets do_CmdBindDescriptorSets;
typedef struct { VkCommandBuffer c; VkPipelineLayout l; u32 first, n, offsets; VkDescriptorSet sets[2]; u32 at[]; } NSets;
static void play_CmdBindDescriptorSets(const void *q) { const NSets *a = q; do_CmdBindDescriptorSets(a->c, VK_PIPELINE_BIND_POINT_GRAPHICS, a->l, a->first, a->n, a->sets, a->offsets, a->at); }
static VKAPI_ATTR void VKAPI_CALL note_CmdBindDescriptorSets(VkCommandBuffer c, VkPipelineBindPoint b, VkPipelineLayout l, uint32_t first, uint32_t n, const VkDescriptorSet *sets, uint32_t offsets, const uint32_t *at) {
    (void)b;
    NSets *a = note(play_CmdBindDescriptorSets, sizeof *a + offsets * 4); a->c = c; a->l = l; a->first = first; a->n = n; a->offsets = offsets; memcpy(a->sets, sets, n * sizeof *sets); memcpy(a->at, at, offsets * 4); noted_one(a);
}
static PFN_vkCmdBindVertexBuffers do_CmdBindVertexBuffers;
typedef struct { VkCommandBuffer c; u32 first, n; VkDeviceSize v[]; } NVertices;   // the offsets, then the buffers
static void play_CmdBindVertexBuffers(const void *q) { const NVertices *a = q; do_CmdBindVertexBuffers(a->c, a->first, a->n, (const VkBuffer *)(a->v + a->n), a->v); }
static VKAPI_ATTR void VKAPI_CALL note_CmdBindVertexBuffers(VkCommandBuffer c, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *at) {
    NVertices *a = note(play_CmdBindVertexBuffers, sizeof *a + n * 16); a->c = c; a->first = first; a->n = n; for (u32 i = 0; i < n; i++) { a->v[i] = at[i]; ((VkBuffer *)a->v)[n + i] = b[i]; } noted_one(a);
}
static PFN_vkCmdBeginRendering do_CmdBeginRendering;
typedef struct { VkCommandBuffer c; VkRenderingInfo r; bool depth, stencil; VkRenderingAttachmentInfo a[10]; } NRendering;
static void play_CmdBeginRendering(const void *q) {
    const NRendering *a = q; VkRenderingInfo r = a->r; r.pColorAttachments = a->a; r.pDepthAttachment = a->depth ? &a->a[8] : NULL; r.pStencilAttachment = a->stencil ? &a->a[9] : NULL;
    do_CmdBeginRendering(a->c, &r);
}
static VKAPI_ATTR void VKAPI_CALL note_CmdBeginRendering(VkCommandBuffer c, const VkRenderingInfo *r) {
    NRendering *a = note(play_CmdBeginRendering, sizeof *a); a->c = c; a->r = *r; a->depth = r->pDepthAttachment; a->stencil = r->pStencilAttachment;
    memcpy(a->a, r->pColorAttachments, r->colorAttachmentCount * sizeof *a->a); if (a->depth) a->a[8] = *r->pDepthAttachment; if (a->stencil) a->a[9] = *r->pStencilAttachment; noted_one(a);
}
static void (*do_index_range)(VkCommandBuffer, u32, u32);
typedef struct { VkCommandBuffer c; u32 low, high; } NRange;
static void play_index_range(const void *q) { const NRange *a = q; do_index_range(a->c, a->low, a->high); }
static void note_index_range(VkCommandBuffer c, u32 low, u32 high) { NRange *a = note(play_index_range, sizeof *a); *a = (NRange){c, low, high}; noted_one(a); }
#define ALL_NOTED(F) F(CmdEndRendering) F(CmdBindPipeline) F(CmdBindIndexBuffer) F(CmdDrawIndexed) F(CmdSetDepthBias) F(CmdSetBlendConstants) F(CmdSetStencilReference) F(CmdSetStencilCompareMask) F(CmdSetStencilWriteMask) \
    F(CmdResetQueryPool) F(CmdBeginQuery) F(CmdEndQuery) F(CmdSetViewport) F(CmdSetScissor) F(CmdCopyImageToBuffer) F(CmdFillBuffer) F(CmdCopyBufferToImage) F(CmdCopyImage) F(CmdBlitImage) F(CmdClearColorImage) F(CmdClearDepthStencilImage) \
    F(CmdPipelineBarrier) F(CmdPushConstants) F(CmdBindDescriptorSets) F(CmdBindVertexBuffers) F(CmdBeginRendering)
static bool player_start(void) {
    notes = aligned_alloc(16, QUEUE);
    if (!getenv("NO_PLAYER")) {
#define F(f) do_##f = vk##f; vk##f = note_##f;
        ALL_NOTED(F)
#undef F
        if (set_index_range) { do_index_range = set_index_range; set_index_range = note_index_range; }
    }
    pthread_t t; return notes && !pthread_create(&t, NULL, player, NULL);
}

enum { LONGEST = 4 };                          // refreshes between two pictures that others are made between; after more it's no movement
// On the handheld's own screen: the presenter waits for a picture to be drawn
// and shows it, so the drawing thread can go on.
static struct {
    Panel p; bool on; Image image; VkBuffer buffers[PANEL_ALL]; VkImage direct[PANEL_ALL]; VkDeviceMemory memory[PANEL_ALL][2]; PFN_vkGetMemoryFdPropertiesKHR fds;   // fds: get's function for their memory's type
    u32 given, done; struct { Turn *turn; uint64_t end; u32 buffer; double lag[LAG_POINTS]; bool between; int bottom; u32 makes; uint8_t made[LONGEST - 1]; } of[TURNS];   // made: buffers with pictures between the one before and this one
    pthread_mutex_t lock; pthread_cond_t more;
} panel = {.lock = PTHREAD_MUTEX_INITIALIZER, .more = PTHREAD_COND_INITIALIZER};
static float gpu_ms;                           // what the last picture kept the GPU busy
static void presented(u32 n) { pthread_mutex_lock(&panel.lock); panel.done = n + 1; pthread_cond_broadcast(&panel.more); pthread_mutex_unlock(&panel.lock); }
static bool panel_behind(u32 n) {              // whether the picture after it is drawn already
    if (__atomic_load_n(&panel.given, __ATOMIC_ACQUIRE) <= n + 1) return false;
    pthread_mutex_lock(&panel.lock); const Turn *t = panel.of[(n + 1) % TURNS].turn; const uint64_t end = panel.of[(n + 1) % TURNS].end; pthread_mutex_unlock(&panel.lock);
    return __atomic_load_n(&played, __ATOMIC_ACQUIRE) >= end && vkGetFenceStatus(device, t->fence) == VK_SUCCESS;
}
// The pictures made between go up one refresh each, and the real one right after, so it's late by less than a
// picture. If it's too late for them they are left out, once: if the next one is late as well, the GPU
// always ends so near its time, and everything goes up one refresh later from then on.
static u32 between_shown; uint32_t screen_between(void) { return __atomic_load_n(&between_shown, __ATOMIC_RELAXED); }
static void made_show(u32 n, const uint8_t *made, u32 makes) {
    static bool was_late; static u32 real, up, out;
    const u32 next = panel_next(); const bool late = next > makes;
    u32 k = late && was_late ? 1 : next; if (panel_behind(n)) k = makes + 1;
    was_late = late;
    out += k > makes ? makes : k - 1;
    for (; k <= makes; k++, up++, __atomic_add_fetch(&between_shown, 1, __ATOMIC_RELAXED)) { panel_show(made[k - 1]); panel_settle(); }
    if (++real % 150 == 0) { fprintf(stderr, "panel: %u pictures made between showed, %u left out\n", up, out); up = out = 0; }
}
static void *presenter(void *unused) {
    (void)unused; prctl(PR_SET_NAME, "presenter"); double free_at = 0;
    for (u32 n = 0;; n++) {
        pthread_mutex_lock(&panel.lock); while (panel.given == n) pthread_cond_wait(&panel.more, &panel.lock); pthread_mutex_unlock(&panel.lock);
        u32 buffer = panel.of[n % TURNS].buffer; double at[LAG_POINTS]; memcpy(at, panel.of[n % TURNS].lag, sizeof at);
        const Turn *t = panel.of[n % TURNS].turn; const bool between = panel.of[n % TURNS].between; const u32 makes = panel.of[n % TURNS].makes; uint8_t made[LONGEST - 1]; memcpy(made, panel.of[n % TURNS].made, sizeof made);
        played_wait(panel.of[n % TURNS].end); CHECK(vkWaitForFences(device, 1, &t->fence, 1, ~0ull));
        const double end_at = lag_clock(); float ms = (float)(end_at - (t->at > free_at ? t->at : free_at)); free_at = end_at;
#ifdef __ANDROID__
        ms = clocks_read(t, ms);
#endif
        __atomic_store(&gpu_ms, &ms, __ATOMIC_RELAXED);
        const bool early = between && turns_used < TURNS;   // with two turns nobody draws to a buffer yet that is still up, and the made ones shouldn't keep the drawing thread
        if (early) presented(n);
        if (panel.on && panel.of[n % TURNS].bottom >= 0) panel_second_show(panel.of[n % TURNS].bottom);
        if (panel.on) panel_settle();
        if (!early) presented(n);
        const double drawn = lag_clock();
        if (makes) made_show(n, made, makes);
        else if (panel.on && __atomic_load_n(&panel.given, __ATOMIC_RELAXED) == n + 1) panel_hold((u32)at[LAG_STEPS]);   // not with another one waiting
        if (panel.on) panel_show((int)buffer);
        static int lag = -1; if (lag < 0) lag = getenv("LAG") != NULL;
        if (lag) {
            static double sum[6]; static u32 many; const double end = lag_clock();
            sum[0] += at[LAG_SENT] - at[LAG_READ]; sum[1] += at[LAG_DRAWN] - at[LAG_SENT]; sum[2] += drawn - at[LAG_DRAWN]; sum[3] += end - drawn; sum[4] += end - at[LAG_READ];
            if (++many == 150) { fprintf(stderr, "LAG %.1f ms: game %.1f, waiting and drawing %.1f, player and GPU %.1f, panel %.1f\n", sum[4] / many, sum[0] / many, sum[1] / many, sum[2] / many, sum[3] / many); memset(sum, 0, sizeof sum); many = 0; }
        }
    }
    return NULL;
}
// The turn's fence and its place in the list are free again. By then the picture
// three before it is off the screen too, so its buffer can be drawn to.
static void presented_wait(const Turn *t) {
    if (!t->shown) return;
    pthread_mutex_lock(&panel.lock); while (panel.done < t->shown) pthread_cond_wait(&panel.more, &panel.lock); pthread_mutex_unlock(&panel.lock);
}

static u32 family;
static void turn_pool(Turn *t) {
    const VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family}; CHECK(vkCreateCommandPool(device, &pc, NULL, &t->pool));
    const VkCommandBufferAllocateInfo a = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = t->pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 2};
    VkCommandBuffer two[2]; CHECK(vkAllocateCommandBuffers(device, &a, two)); t->loads = two[0]; t->draws = two[1]; t->made = lag_clock();
}
// The driver never gives back what a pool once took, and a course being loaded draws more than any picture of the race.
// So where memory is short the pools are made anew every second until the race begins.
static bool pool_old(const Turn *t) {
    static u32 loads; static double asked = -1e6; const u32 n = __atomic_load_n(&course_loads, __ATOMIC_ACQUIRE); const double now = lag_clock();
    if (n != loads) { loads = n; asked = now; }
    return pager_on && now - asked < 45e3 && now - t->made > 1e3;
}
static void turn_begin(void) {
    int t = (int)(turn - turns);
    presented_wait(turn);
    if (turn->sent) { played_wait(turn->end); CHECK(vkWaitForFences(device, 1, &turn->fence, 1, ~0ull)); CHECK(vkResetFences(device, 1, &turn->fence)); 
        if (pool_old(turn)) { vkDestroyCommandPool(device, turn->pool, NULL); turn_pool(turn); } else CHECK(vkResetCommandPool(device, turn->pool, 0));
        turn->sent = false; }
    VkCommandBufferBeginInfo b = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(turn->loads, &b)); CHECK(vkBeginCommandBuffer(turn->draws, &b));
#ifdef __ANDROID__
    if (clock_tick) { (do_CmdResetQueryPool ? do_CmdResetQueryPool : vkCmdResetQueryPool)(turn->draws, clocks, (u32)t * 2, 2); vkCmdWriteTimestamp(turn->draws, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, clocks, (u32)t * 2); }
#endif
    if (shapes_every) { counts_read(t); vkCmdResetQueryPool(turn->draws, counts[t].pool, 0, COUNTS); }
    turn->ring = turn->wides = turn->staged = turn->fed = 0; turn->loading = false;
    memset(&bound, 0, sizeof bound);
    if (own_sets[t].used) { CHECK(vkResetDescriptorPool(device, own_sets[t].pool, 0)); own_sets[t].used = false; }
    memset(blocks, 0, sizeof blocks);          // they are in the ring of the turn before
    changed = ALL; blocks_changed[0] = blocks_changed[1] = 0x1ffff;
}
static void turn_send(void) {
    pass_end();
    if (turn->ring > ring_most) ring_most = turn->ring;
    if (turn->loading) barrier(turn->loads, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    Send *a = note(play_send, sizeof *a); *a = (Send){turn, turn->loading}; noted_one(a); notes_give();
    turn->end = noted;
    turn->sent = true;
}
// Everything so far, done, and the same turn from its start.
static void flush(void) { turn_send(); turn_begin(); frame++; flushes++; }

// Blocks read with a computed index get the full 16 KiB, zeros after their few
// hundred bytes. They have places of their own at the ring's end, where most of
// the zeros are still there from the picture before.
enum { WIDE = 16384, WIDES = 128 };
static u8 *ring_open(u32 size, u32 *at) {
    if (steady && size == WIDE && turn->wides < WIDES) {
        static u32 left[TURNS][WIDES]; const u32 t = (u32)(turn - turns), n = turn->wides++;
        if (!left[t][n]) left[t][n] = WIDE;    // never used
        ring_left = &left[t][n]; *at = (t + 1) * RING - (n + 1) * WIDE;
        return ring.memory + *at;
    }
    turn->ring = (turn->ring + uniform_align - 1) & ~(uniform_align - 1);
    if (turn->ring + size > RING - WIDES * WIDE) { fprintf(stderr, "render: one draw with %u bytes of uniforms\n", size); exit(1); }
    *at = (u32)(turn - turns) * RING + turn->ring; turn->ring += size;
    return ring.memory + *at;
}
static void ring_close(void) {}
// TEST: PASSES=n sends every n-th picture's passes one by one and says what each kept the GPU busy, vertices and pixels.
static struct { int every, fd; u32 frame, of, draws; u64_t shaded, triangles, was[2]; u64_t key; Target t[9]; } timing = {.every = -1};
static void timing_read(u64_t to[2]) {
    static char path[64], text[4096]; to[0] = to[1] = 0;
    if (!*path) for (int i = 3; i < 200; i++) {
        snprintf(path, sizeof path, "/proc/self/fdinfo/%d", i); FILE *f = fopen(path, "r"); if (!f) continue;
        size_t n = fread(text, 1, sizeof text - 1, f); text[n] = 0; fclose(f); if (strstr(text, "drm-engine-fragment")) break;
    }
    FILE *f = fopen(path, "r"); if (!f) return;
    size_t n = fread(text, 1, sizeof text - 1, f); text[n] = 0; fclose(f);
    const char *v = strstr(text, "drm-engine-vertex-tiler:"), *p = strstr(text, "drm-engine-fragment:");
    if (v) to[0] = strtoull(v + 24, NULL, 10);
    if (p) to[1] = strtoull(p + 20, NULL, 10);
}
static void timing_cut(void) {
    if (timing.every < 0) timing.every = getenv("PASSES") ? atoi(getenv("PASSES")) : 0;
    if (!timing.every || (frame % (u32)timing.every && timing.frame != frame)) return;
    const Target *t = timing.t; char what[256] = ""; int at = 0;
    for (int i = 0; i < 9; i++) if (t[i].image) at += snprintf(what + at, sizeof what - (size_t)at, " %d:%x/%d@%ux%u.%u.%u", i, t[i].image->s.image, t[i].image->name.format, t[i].image->width, t[i].image->height, t[i].level, t[i].layer);
    turn_send(); turn_begin();
    u64_t now[2]; timing_read(now);
    if (timing.frame == frame) fprintf(stderr, "PASS %u %u %.3f %.3f draws %u vertices %llu triangles %llu key %llx%s\n", frame, timing.of++, (double)(now[0] - timing.was[0]) / 1e6, (double)(now[1] - timing.was[1]) / 1e6, timing.draws, (unsigned long long)(shaded - timing.shaded), (unsigned long long)(triangles - timing.triangles), (unsigned long long)timing.key, what);
    else timing.of = 0;
    timing.frame = frame; timing.draws = 0; timing.shaded = shaded; timing.triangles = triangles; memcpy(timing.was, now, sizeof now); memcpy(timing.t, pass.t, sizeof timing.t);
}

static struct { VkBuffer buffer; VkDeviceMemory bound; u8 *memory; u32 size; } chunks[1024];
static u32 chunk_count = 1;                    // 0 is none
static u32 chunk_make(int arena, u32 size) {
    u32 n = 1; while (n < chunk_count && chunks[n].buffer) n++;
    if (n == 1024) { fprintf(stderr, "render: out of buffers\n"); exit(1); }
    // The GPU reads a little past the last vertex: with nothing behind it that's a fault.
    chunks[n].buffer = buffer_make(size + 4096, arena ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, SEEN, &chunks[n].memory); chunks[n].bound = made_memory; chunks[n].size = size;
    if (n == chunk_count) chunk_count++;
    return n;
}
static void chunk_free(u32 n) { vkDestroyBuffer(device, chunks[n].buffer, NULL); vkFreeMemory(device, chunks[n].bound, NULL); chunks[n].buffer = VK_NULL_HANDLE; }
static u8 *place_map(int arena, Place p, u32 size) { (void)arena; (void)size; return chunks[p.buffer].memory + p.offset; }
static void place_close(int arena) { (void)arena; }

// --- images ---

// Image memory, in blocks with a list of what is taken, in order.
enum { BLOCK = 32 << 20, POOLS = 1024 };
typedef struct Taken { struct Taken *next; u32 at, end; } Taken;
static struct { VkDeviceMemory memory; Taken *taken; u32 size, type; } pool[POOLS];
static void image_memory(VkImage image, u32 *block, u32 *at) {
    VkMemoryRequirements r; vkGetImageMemoryRequirements(device, image, &r);
    u32 type = memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), size = (u32)r.size, align = (u32)r.alignment;
    u32 spare = POOLS;
    for (u32 b = 0; b <= POOLS; b++) {
        if (b == POOLS) {                        // none has room
            if ((b = spare) == POOLS) break;
            VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = size > (pager_on ? BLOCK / 32 : BLOCK) ? size : pager_on ? BLOCK / 32 : BLOCK, .memoryTypeIndex = type};
            CHECK(vkAllocateMemory(device, &a, NULL, &pool[b].memory)); pool[b].size = (u32)a.allocationSize; pool[b].type = type;
        } else if (!pool[b].memory) { if (spare == POOLS) spare = b; continue; }
        if (pool[b].type != type) continue;
        Taken **t = &pool[b].taken;
        for (u32 from = 0;; t = &(*t)->next) {
            if ((*t ? (*t)->at : pool[b].size) >= from + size) {
                Taken *n = malloc(sizeof *n); *n = (Taken){*t, from, from + size}; *t = n;
                *block = b; *at = from;
                CHECK(vkBindImageMemory(device, image, pool[b].memory, from));
                return;
            }
            if (!*t) break;
            from = ((*t)->end + align - 1) / align * align;
        }
    }
    fprintf(stderr, "render: out of image memory\n"); exit(1);
}
static u32 pool_taken(void) { u32 n = 0; for (int b = 0; b < POOLS; b++) for (const Taken *t = pool[b].taken; t; t = t->next) n += (t->end - t->at) >> 10; return n >> 10; }
static VkFormat format_of(GLenum internal) {
    switch (internal) {
    case GL_R8: return VK_FORMAT_R8_UNORM; case GL_RG8: return VK_FORMAT_R8G8_UNORM; case GL_RGBA8: return VK_FORMAT_R8G8B8A8_UNORM; case GL_SRGB8_ALPHA8: return VK_FORMAT_R8G8B8A8_SRGB;
    case GL_R8_SNORM: return VK_FORMAT_R8_SNORM; case GL_RG8_SNORM: return VK_FORMAT_R8G8_SNORM; case GL_RGBA8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
    case GL_RGB565: return VK_FORMAT_R5G6B5_UNORM_PACK16; case GL_RGB5_A1: return VK_FORMAT_R5G5B5A1_UNORM_PACK16; case GL_RGBA4: return VK_FORMAT_R4G4B4A4_UNORM_PACK16;
    case GL_R16F: return VK_FORMAT_R16_SFLOAT; case GL_RG16F: return VK_FORMAT_R16G16_SFLOAT; case GL_RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 0x822C: return VK_FORMAT_R16G16_UNORM;
    case GL_R32F: return VK_FORMAT_R32_SFLOAT; case GL_RG32F: return VK_FORMAT_R32G32_SFLOAT; case GL_RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case GL_RGBA32UI: return VK_FORMAT_R32G32B32A32_UINT; case GL_R11F_G11F_B10F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32; case GL_RGB10_A2: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case GL_DEPTH_COMPONENT16: return VK_FORMAT_D16_UNORM; case GL_DEPTH24_STENCIL8: return depth_stencil; case GL_DEPTH32F_STENCIL8: return VK_FORMAT_D32_SFLOAT_S8_UINT; case GL_DEPTH_COMPONENT32F: return VK_FORMAT_D32_SFLOAT;
    case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK; case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: return VK_FORMAT_BC2_UNORM_BLOCK; case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT: return VK_FORMAT_BC2_SRGB_BLOCK;
    case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: return VK_FORMAT_BC3_UNORM_BLOCK; case GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT: return VK_FORMAT_BC3_SRGB_BLOCK;
    case GL_COMPRESSED_RED_RGTC1_EXT: return VK_FORMAT_BC4_UNORM_BLOCK; case GL_COMPRESSED_SIGNED_RED_RGTC1_EXT: return VK_FORMAT_BC4_SNORM_BLOCK;
    case GL_COMPRESSED_RED_GREEN_RGTC2_EXT: return VK_FORMAT_BC5_UNORM_BLOCK; case GL_COMPRESSED_SIGNED_RED_GREEN_RGTC2_EXT: return VK_FORMAT_BC5_SNORM_BLOCK;
    }
    return VK_FORMAT_R8G8B8A8_UNORM;
}
static VkCommandBuffer loads(void) {
    if (!turn->loading) barrier(turn->loads, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    turn->loading = true;
    return turn->loads;
}
static bool image_plain;                       // the next is also looked at as plain numbers, see view_plain
static void image_create(Image *i, u32 levels) {
    Name *n = &i->name; memset(n, 0, sizeof *n);
    bool depth = i->internal == GL_DEPTH_COMPONENT16 || i->internal == GL_DEPTH24_STENCIL8 || i->internal == GL_DEPTH32F_STENCIL8 || i->internal == GL_DEPTH_COMPONENT32F, volume = i->target == GL_TEXTURE_3D;
    n->format = format_of(i->internal);
    n->aspect = !depth ? VK_IMAGE_ASPECT_COLOR_BIT : i->internal == GL_DEPTH24_STENCIL8 || i->internal == GL_DEPTH32F_STENCIL8 ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    u32 layers = volume || i->target == GL_TEXTURE_2D ? 1 : i->target == GL_TEXTURE_CUBE_MAP ? 6 : i->layers;
    VkImageCreateInfo c = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = i->target == GL_TEXTURE_CUBE_MAP || (i->target == GL_TEXTURE_2D_ARRAY && layers >= 6 && i->width == i->height) ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : volume && i->drawn ? VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT : image_plain ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
        .imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D, .format = n->format, .extent = {i->width, i->height, volume ? i->layers : 1}, .mipLevels = levels, .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : i->drawn ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0)};
    CHECK(vkCreateImage(device, &c, NULL, &n->image));
    image_memory(n->image, &n->block, &n->at);
    const VkImageSubresourceRange all = {n->aspect, 0, levels, 0, layers};
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = n->image, .subresourceRange = all};
    vkCmdPipelineBarrier(loads(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    const VkClearColorValue black = {0}; const VkClearDepthStencilValue near = {0};
    if (depth) vkCmdClearDepthStencilImage(turn->loads, n->image, VK_IMAGE_LAYOUT_GENERAL, &near, 1, &all);
    else if (i->drawn || i->missing) vkCmdClearColorImage(turn->loads, n->image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
}
static void image_upload(Image *i, u32 level, u32 z, u32 width, u32 height, u32 bytes, const u8 *p) {
    const u32 tall = format_blocks(i->s.format) && !unpacked(i) ? 4 : 1, rows = (height + tall - 1) / tall, row = bytes / rows;
    const bool volume = i->target == GL_TEXTURE_3D;
    for (u32 done = 0, n; done < rows; done += n) {   // big ones in strips
        n = STAGING / 2 / row; if (n > rows - done) n = rows - done;
        turn->staged = (turn->staged + 63) & ~63u;
        if (turn->staged + n * row > STAGING) flush();
        u32 at = (u32)(turn - turns) * STAGING + turn->staged; turn->staged += n * row;
        memcpy(staging.memory + at, p + done * row, n * row);
        VkBufferImageCopy c = {.bufferOffset = at, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, volume ? 0 : z, 1}, .imageOffset = {0, (int32_t)(done * tall), volume ? (int32_t)z : 0}, .imageExtent = {width, done + n < rows ? n * tall : height - done * tall, 1}};
        vkCmdCopyBufferToImage(loads(), staging.buffer, i->name.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
}

// What the GPU may still use goes once its frames are over.
typedef struct Old { struct Old *next; Name name; u32 since; VkBuffer buffer; VkDeviceMemory memory; } Old;   // an image, or a buffer
static Old *old_images;
static void image_destroy(Image *i) {
    if (!i->name.image) return;
    for (int k = 0; k < 9; k++) if (pass.t[k].image == i) { pass_end(); pass.set = false; memset(pass.t, 0, sizeof pass.t); }
    for (int k = 0; k < 9; k++) if (view.t[k].image == i) { memset(view.t, 0, sizeof view.t); changed |= TARGETS; }
    Old *o = malloc(sizeof *o); *o = (Old){.next = old_images, .name = i->name, .since = frame}; old_images = o;
}
typedef struct Set { struct Set *next; u64_t key; VkDescriptorSet set; VkDescriptorPool pool; u32 used; } LINE Set;
static Set *last_set;                          // of the last draw; none once it or a view it knows is freed
static void old_free(void) {
    for (Old **at = &old_images, *o; (o = *at);) {
        if (frame - o->since <= TURNS + 1) { at = &o->next; continue; }
        if (o->buffer) { vkDestroyBuffer(device, o->buffer, NULL); vkFreeMemory(device, o->memory, NULL); *at = o->next; free(o); continue; }
        for (View *v = o->name.views, *next; v; v = next) { next = v->next; vkDestroyImageView(device, v->view, NULL); free(v); }
        vkDestroyImage(device, o->name.image, NULL);
        for (Taken **t = &pool[o->name.block].taken; *t; t = &(*t)->next) if ((*t)->at == o->name.at) { Taken *gone = *t; *t = gone->next; free(gone); break; }
        if (pager_on && !pool[o->name.block].taken) { vkFreeMemory(device, pool[o->name.block].memory, NULL); pool[o->name.block].memory = VK_NULL_HANDLE; pool[o->name.block].size = 0; }
        *at = o->next; free(o); last_set = NULL;
    }
}
static const View *view_get(Name *n, VkImageViewType type, u32 level, u32 levels, u32 layer, u32 layers, u32 select, VkImageAspectFlags aspect) {
    const u32 key[6] = {(u32)type | aspect << 8, level, levels, layer, layers, select};
    for (const View *v = n->views; v; v = v->next) if (!memcmp(v->key, key, sizeof key)) return v;
    static const VkComponentSwizzle from[] = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ZERO};
    VkImageViewCreateInfo c = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = n->image, .viewType = type, .format = n->format,
        .components = {from[select >> 24 & 7], from[select >> 16 & 7], from[select >> 8 & 7], from[select & 7]}, .subresourceRange = {aspect, level, levels, layer, layers}};
    View *v = lines(sizeof *v); memcpy(v->key, key, sizeof key); v->serial = ++serials; v->next = n->views; n->views = v;
    CHECK(vkCreateImageView(device, &c, NULL, &v->view));
    return v;
}
enum { AS_IS = 0x00010203 };                   // each channel from its own
static VkImageView plain_make(VkImage image) {
    const VkImageViewCreateInfo c = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView v; CHECK(vkCreateImageView(device, &c, NULL, &v)); return v;
}
static VkImageView view_plain(Name *n) {       // the screen's own values, not made into light first
    for (const View *v = n->views; v; v = v->next) if (v->key[0] == ~0u) return v->view;
    View *v = lines(sizeof *v); memset(v, 0, sizeof *v); v->key[0] = ~0u; v->serial = ++serials; v->next = n->views; n->views = v;
    return v->view = plain_make(n->image);
}

// --- passes ---

static struct Clear *clear_of(const Image *i, u32 level, u32 layer) {
    for (int k = 0; k < 4; k++) { struct Clear *c = (struct Clear *)&i->name.clears[k]; if (c->what && c->level == level && c->layer == layer) return c; }
    return NULL;
}
static VkRenderingAttachmentInfo attachment(const Target *t, bool stencil) {
    Name *n = (Name *)&t->image->name;
    const struct Clear *c = clear_of(t->image, t->level, t->layer);
    bool depth = !(n->aspect & VK_IMAGE_ASPECT_COLOR_BIT), clear = c && c->what & (depth ? stencil ? 2 : 1 : 4);
    return (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view_get(n, VK_IMAGE_VIEW_TYPE_2D, t->level, 1, t->layer, 1, AS_IS, n->aspect)->view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue = !c ? (VkClearValue){0} : depth ? c->depth : c->color};
}
// What a pass's first draw says about it. Loading a target's old contents and writing it back costs
// memory traffic, most of what the GPU's pixels cost: no need where all is drawn over, or for depth only looked at.
static int noload = 7;                         // TEST: 1 drawn over by one triangle, 2 the scene's colors and normals, new each picture (not the finished picture: with depth too at times, but not all of it), 4 depth not written; 8: magenta instead of black
static struct { bool over, looks; } first;
static void pass_begin(const Target t[9], u32 width, u32 height, bool wide) {
    settle(wide);
    pass_number++; for (u32 i = 0; i < 9; i++) if (t[i].image) ((Image *)t[i].image)->name.pass = pass_number;
    VkRenderingAttachmentInfo a[10]; u32 n = 0;
    for (u32 i = 0; i < 8; i++) if (t[i].image) { a[i] = attachment(&t[i], false); n = i + 1; } else a[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingInfo r = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {width, height}}, .layerCount = 1, .colorAttachmentCount = n, .pColorAttachments = a};
    if (t[8].image) {
        a[8] = attachment(&t[8], false); r.pDepthAttachment = &a[8];
        if (t[8].image->name.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) { a[9] = attachment(&t[8], true); r.pStencilAttachment = &a[9]; }
    }
    const VkClearValue blank = {.color.float32 = {noload & 8 ? 1 : 0, 0, noload & 8 ? 1 : 0, noload & 8 ? 1 : 0}};
    for (u32 i = 0; i < 8; i++) if (t[i].image && a[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD) {
        Image *g = (Image *)t[i].image; const bool scene = (i || g->name.format == VK_FORMAT_B10G11R11_UFLOAT_PACK32) && t[8].image && g->s.width == 1280 && g->s.height == 720 && g->layers == 1 && g->name.scene != pictures;
        if ((noload & 1 && first.over && !t[8].image) || (noload & 2 && scene)) { a[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; a[i].clearValue = blank; }
    }
    for (u32 i = 0; i < 8; i++) if (t[i].image) ((Image *)t[i].image)->name.scene = pictures;
    pass.looks = noload & 4 && first.looks && t[8].image && a[8].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD;
    if (pass.looks) a[8].storeOp = a[9].storeOp = VK_ATTACHMENT_STORE_OP_NONE;
    first.over = first.looks = false;
    for (u32 i = 0; i < 9; i++) if (t[i].image) { struct Clear *done = clear_of(t[i].image, t[i].level, t[i].layer); if (done) done->what = 0; }
    vkCmdBeginRendering(turn->draws, &r); passes++; covered += (uint64_t)width * height;
}
// A clear nothing has drawn onto yet, for those who want to read the image.
static void clear_now(Image *i) {
    for (int k = 0; k < 4; k++) {
        if (!i->name.clears[k].what) continue;
        const struct Clear c = i->name.clears[k];
        pass_end();
        Target t[9] = {{0}}; t[i->name.aspect & VK_IMAGE_ASPECT_COLOR_BIT ? 0 : 8] = (Target){i, c.level, c.layer};
        pass_begin(t, at_least(i->width >> c.level, 1), at_least(i->height >> c.level, 1), false);
        pass.active = true; pass_end();
    }
}
static bool pass_open(void) { return pass.set; }
static void pass_set(const Target t[9]) {
    if (pass.set && !memcmp(pass.t, t, sizeof pass.t)) return;
    pass_end(); memcpy(pass.t, t, sizeof pass.t); pass.set = true;
}
static void target_clear(Image *i, u32 level, u32 layer, const float *rgba, float z, u32 stencil, u32 what) {
    Name *n = &i->name;
    changed |= TARGETS;
    for (int k = 0; k < 9; k++) if (pass.t[k].image == i) pass_end();
    struct Clear *c = clear_of(i, level, layer);
    for (int k = 0; k < 4 && !c; k++) if (!n->clears[k].what) c = &n->clears[k];
    if (!c) { clear_now(i); c = n->clears; }
    c->level = level; c->layer = layer;
    if (rgba) { c->what = 4; memcpy(c->color.color.float32, rgba, 16); return; }
    if (!(n->aspect & VK_IMAGE_ASPECT_STENCIL_BIT)) what &= 1;
    if (what & 1) c->depth.depthStencil.depth = z < 0 ? 0 : z > 1 ? 1 : z;
    if (what & 2) c->depth.depthStencil.stencil = stencil;
    c->what |= what;
}
static void image_copy(const Image *a, u32 la, u32 za, Image *b, u32 lb, u32 zb) {
    changed |= TARGETS;
    // A copy is a compute job to PanVK, which waits for all pixels, and all later vertices for it; a blit is a draw.
    static int draws = -1; if (draws < 0) draws = getenv("COPY_DRAWS") ? atoi(getenv("COPY_DRAWS")) : 0;
    const bool drawn = draws && a->drawn && b->drawn && a->target != GL_TEXTURE_3D && b->target != GL_TEXTURE_3D;
    clear_now((Image *)a); clear_now(b); pass_end(); settle(!drawn); b->name.scene = pictures; b->name.pass = ++pass_number;
    bool volume_a = a->target == GL_TEXTURE_3D, volume_b = b->target == GL_TEXTURE_3D;
    u32 w = at_least(a->width >> la, 1), h = at_least(a->height >> la, 1), tw = at_least(b->width >> lb, 1), th = at_least(b->height >> lb, 1);
    const VkImageSubresourceLayers from = {a->name.aspect, la, volume_a ? 0 : za, 1}, to = {b->name.aspect, lb, volume_b ? 0 : zb, 1};
    const int32_t fz = volume_a ? (int32_t)za : 0, tz = volume_b ? (int32_t)zb : 0;
    if (!drawn && a->name.format == b->name.format && w == tw && h == th) {
        VkImageCopy c = {from, {0, 0, fz}, to, {0, 0, tz}, {w, h, 1}};
        vkCmdCopyImage(turn->draws, a->name.image, VK_IMAGE_LAYOUT_GENERAL, b->name.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    } else if (from.aspectMask == to.aspectMask && (from.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT || (drawn && a->name.format == b->name.format && w == tw && h == th))) {
        VkImageBlit c = {from, {{0, 0, fz}, {(int32_t)w, (int32_t)h, fz + 1}}, to, {{0, 0, tz}, {(int32_t)tw, (int32_t)th, tz + 1}}};
        vkCmdBlitImage(turn->draws, a->name.image, VK_IMAGE_LAYOUT_GENERAL, b->name.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c, VK_FILTER_NEAREST);
    } else { static bool said; if (!said) fprintf(stderr, "render: can't copy format %x to %x at another size\n", a->s.format, b->s.format); said = true; }
    copied();
}
static void shot_copy(const Image *d, bool make) {
    if (make) { image_destroy(&shot.i); image_create(&shot.i, 1); }
    u32 was = changed; image_copy(d, 0, 0, &shot.i, 0, 0); changed = was;
}

// --- programs ---

// SPIR-V, made ahead on the PC and kept as files by the hash of the GLSL. Where
// glslangValidator is at hand it makes what is missing.
static void output_move(u32 *code, u32 words, u32 to) {   // output 0 of a pixel shader's SPIR-V to another location
    u32 id = 0;
    for (int pass = 0; pass < 2; pass++) for (u32 i = 5; i < words && code[i] >> 16; i += code[i] >> 16) {
        const u32 op = code[i] & 0xffff;
        if (!pass && op == 59 && code[i + 3] == 3 && !id) id = code[i + 2];                  // OpVariable, Output
        if (pass && op == 71 && code[i + 1] == id && code[i + 2] == 30) code[i + 3] = to;   // OpDecorate, Location
    }
}
static u32 output_to;                          // for the next pixel shader
// All of them in one file, <folder>.pack (tools/pack.py): a card gives every small file 128 KB. The index is sorted by hash.
static struct { uint64_t hash; u32 at, size; } *pack; static u32 pack_count; static int pack_file = -1;
static void pack_open(void) {
    char path[600]; u32 head[2];
    if (pack_file >= 0) close(pack_file);
    free(pack); pack = NULL; pack_count = 0;
    snprintf(path, sizeof path, "%s.pack", getenv("SPIRV") ? getenv("SPIRV") : "spirv");
    pack_file = open(path, O_RDONLY | O_CLOEXEC);
    if (pack_file < 0 || read(pack_file, head, 8) != 8 || head[0] != 0x4b505653 || head[1] > 1 << 20) return;
    const size_t size = head[1] * sizeof *pack;
    pack = malloc(size);
    if (pack && read(pack_file, pack, size) == (ssize_t)size) { pack_count = head[1]; can_wait = pack_count > 0; }
}
static u32 pack_find(uint64_t h) {                   // pack_count: it isn't there
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, pack_open);
    u32 a = 0, b = pack_count;
    while (a < b) { u32 i = (a + b) / 2; if (pack[i].hash < h) a = i + 1; else b = i; }
    return a < pack_count && pack[a].hash == h ? a : pack_count;
}
static u32 *packed(uint64_t h, u32 *size) {          // the caller frees it
    const u32 a = pack_find(h);
    if (a == pack_count) return NULL;
    u32 *code = malloc(pack[a].size); *size = pack[a].size;
    if (code && pread(pack_file, code, *size, pack[a].at) != (ssize_t)*size) { free(code); code = NULL; }
    return code;
}
static VkShaderModule module_of(u32 *code, u32 size, u32 to) {   // to: where a pixel shader's output 0 goes
    VkShaderModule module = VK_NULL_HANDLE; const VkShaderModuleCreateInfo c = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code};
    if (to) output_move(code, size / 4, to);
    CHECK(vkCreateShaderModule(device, &c, NULL, &module));
    return module;
}
static struct { uint64_t hash; pid_t pid; char part[640], path[600]; } making[2];   // shaders under way beside the game
static bool making_end(int i, bool wait) {
    int status = 1;
    if (!making[i].pid || (waitpid(making[i].pid, &status, wait ? 0 : WNOHANG) == 0 && !wait)) return false;
    making[i].pid = 0; shaders_ended++;
    if (status || rename(making[i].part, making[i].path)) can_wait = false;   // the next try waits, and says what is wrong
    return true;
}
static void shaders_look(void) { for (int i = 0; i < 2; i++) making_end(i, false); }
static VkShaderModule module_make(const char *text, bool pixel, bool try) {   // try: there is another way without it
    const char *folder = getenv("SPIRV") ? getenv("SPIRV") : "spirv";
    char path[600], source[600];
    const uint64_t h = hash(text, strlen(text), 21); u32 size;
    u32 *code = packed(h, &size);
    snprintf(path, sizeof path, "%s/%016llx.spv", folder, (unsigned long long)h);
    if (!code) for (int i = 0; i < 2; i++) if (making[i].pid && making[i].hash == h) {
        if (!making_end(i, !leave_out)) { link_waits = true; return VK_NULL_HANDLE; }
    }
    FILE *f = code ? NULL : fopen(path, "rb");
    static bool no_compiler;
    if (!code && !f && try && no_compiler) { fprintf(stderr, "render: without %s\n", path); return VK_NULL_HANDLE; }
    if (!code && !f) {
        mkdir(folder, 0755);
        snprintf(source, sizeof source, "%.*s.%s", (int)strlen(path) - 4, path, pixel ? "frag" : "vert");
        if ((f = fopen(source, "wb"))) { fputs(text, f); fclose(f); }
        extern char **environ; pid_t p; int status = 1;
        char part[sizeof path + 16]; snprintf(part, sizeof part, "%s.%d", path, (int)getpid());   // another run may be reading it
        char *const run[] = {"glslangValidator", "-V", "--quiet", "-o", part, source, NULL};
        if (leave_out && !no_compiler) {
            int i = 0; while (i < 2 && making[i].pid) i++;
            link_waits = true;
            if (i == 2) return VK_NULL_HANDLE;   // later
            if (!posix_spawnp(&p, run[0], NULL, NULL, run, environ)) {
                setpriority(PRIO_PROCESS, (id_t)p, 10); making[i].pid = p; making[i].hash = h;
                strcpy(making[i].part, part); strcpy(making[i].path, path);
                fprintf(stderr, "render: making %s beside the game\n", source);
                return VK_NULL_HANDLE;
            }
            link_waits = false; no_compiler = true;
        } else if (!posix_spawnp(&p, run[0], NULL, NULL, run, environ)) waitpid(p, &status, 0); else no_compiler = true;
        if (status || rename(part, path) || !(f = fopen(path, "rb"))) { fprintf(stderr, "render: no SPIR-V for %s\n", source); return VK_NULL_HANDLE; }
    }
    if (f) {
        fseek(f, 0, SEEK_END); size = (u32)ftell(f); rewind(f);
        code = malloc(size);
        if (fread(code, 1, size, f) != size) size = 0;
        fclose(f);
    }
    const VkShaderModule module = size ? module_of(code, size, pixel ? output_to : 0) : VK_NULL_HANDLE;
    free(code);
    return module;
}

typedef struct Pool { struct Pool *next; VkDescriptorPool pool; } Pool;
static Pool *pools;
static VkDescriptorSet set_make(VkDescriptorSetLayout layout, VkDescriptorPool *from) {
    VkDescriptorSet s;
    for (bool fresh = false;; fresh = true) {
        for (Pool *p = pools; p; p = p->next) {   // older ones have room again after a trim
            VkDescriptorSetAllocateInfo a = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = p->pool, .descriptorSetCount = 1, .pSetLayouts = &layout};
            VkResult r = vkAllocateDescriptorSets(device, &a, &s);
            if (!r) { *from = p->pool; return s; }
            if (fresh) check(r, "descriptor set");
        }
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024}};
        VkDescriptorPoolCreateInfo c = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, .maxSets = 1024, .poolSizeCount = 2, .pPoolSizes = sizes};
        Pool *p = malloc(sizeof *p); p->next = pools; CHECK(vkCreateDescriptorPool(device, &c, NULL, &p->pool)); pools = p;
    }
}
enum { OUR_BLOCK = 48 };
static u32 push_most, dynamic_most;            // vec4s and blocks of uniforms, from the device
// A module from the pushed text if it is used and has SPIR-V, otherwise from the
// text as it was. The PC also makes SPIR-V for what its own driver can't push.
static VkShaderModule push_module(const char *text, const char *as_pushed, bool pixel, bool try, bool use, u8 *count) {
    if (as_pushed != text) {
        VkShaderModule m = module_make(as_pushed, pixel, try || use);
        if (m && use) return m;
        if (m) vkDestroyShaderModule(device, m, NULL);
    }
    *count = 0;
    return module_make(text, pixel, try);
}
static bool modules_make(Linked *l, const Program *p, const char *vertex, const char *pixel, bool try) {
    static char pixel_out[1 << 20], vertex_out[1 << 20]; u32 np = 0, nv = 0;
    const bool push = !getenv("NO_PUSH");
    output_to = p->output_to; const Shader *const both[2] = {&p->vertex, &p->pixel};
    const char *pt = push ? pushed(pixel, both, 0, l->push_from, l->push_at, &np, &l->ringed[1], pixel_out, sizeof pixel_out) : pixel;
    const char *vt = push ? pushed(vertex, both, 32, l->vpush_from, l->vpush_at, &nv, &l->ringed[0], vertex_out, sizeof vertex_out) : vertex;
    l->push_n = (u8)np; l->vpush_n = (u8)nv; l->vpush_base = 32;
    l->form[0] = hash(vt, strlen(vt), 21); l->form[1] = hash(pt, strlen(pt), 21); l->form_n[0] = (u8)nv; l->form_n[1] = (u8)np;
    if (!(l->modules[0] = push_module(vertex, vt, false, try, 32 + nv <= push_most, &l->vpush_n))) return false;
    if ((l->modules[1] = push_module(pixel, pt, true, try, np <= push_most, &l->push_n))) {
        if (!l->vpush_n) l->ringed[0] = ~0u;
        if (!l->push_n) l->ringed[1] = ~0u;
        return true;
    }
    vkDestroyShaderModule(device, l->modules[0], NULL);
    return false;
}
static bool join;                              // shaders_join; NO_JOIN=1 turns it off
static bool join_draws;                        // JOIN=1, see "joined draws"
static bool link_layout(const Program *p, Linked *l);
static void program_many(Program *p, const char *vertex) {   // vertex: the text p->name was made from
    static char text[1 << 20], out[1 << 20]; u32 own = 0, n = 0;
    for (u32 b = 16; b--;) if (p->vertex.blocks >> b & 1 && p->vertex.block_size[b] == 3) own = b + 1;
    p->name.own = own;
    if (!own || p->vertex.numbered || !many_text(vertex, own - 1, text, sizeof text)) return;
    Linked *l = malloc(sizeof *l); *l = p->name; l->serial = ++serials; l->n = l->vpush_n = 0;   // the pixel shader is the same
    const char *as_pushed = getenv("NO_PUSH") ? text : pushed(text, (const Shader *const[2]){&p->vertex, &p->pixel}, 32, l->vpush_from, l->vpush_at, &n, &l->ringed[0], out, sizeof out);
    l->vpush_n = l->form_n[0] = (u8)n; l->form[0] = hash(as_pushed, strlen(as_pushed), 21);
    l->modules[0] = push_module(text, as_pushed, false, true, 32 + n <= push_most, &l->vpush_n);   // where its SPIR-V is missing only draws with the same matrix are joined
    if (!l->vpush_n) l->ringed[0] = ~0u;
    if (l->modules[0] && link_layout(p, l)) p->name.many = l; else free(l);
}
// Where memory is short a shader's SPIR-V, 46 KB of it, doesn't stay for further pipelines: pipeline_get reads it again.
static void module_drop(Linked *l, int k) {
    if ((k ? l->push_n : l->vpush_n) != l->form_n[k] || pack_find(l->form[k]) == pack_count) return;   // it's another form's, or not from the pack
    vkDestroyShaderModule(device, l->modules[k], NULL); l->modules[k] = VK_NULL_HANDLE;
}
static bool program_link(Program *p) {
    Linked *l = &p->name;
    l->serial = ++serials;
    char *few[2] = {NULL, NULL}; bool made = false;
    if (join && shaders_join(&p->vertex, &p->pixel, few)) made = modules_make(l, p, few[0], few[1], true);   // where its SPIR-V is missing it's drawn as before
    const bool good = (made || (!link_waits && modules_make(l, p, p->vertex.text, p->pixel.text, false))) && link_layout(p, l);
    if (good && join_draws) program_many(p, made ? few[0] : p->vertex.text);
    free(few[0]); free(few[1]);
    if (good && pager_on) { module_drop(l, 0); module_drop(l, 1); if (l->many) { module_drop(l->many, 0); l->many->modules[1] = l->modules[1]; } }
    return good;
}
// uniforms: a bit for each block, 0 ours, then 17 of the vertex shader and 17 of the pixel shader. textures: the pixel shader's in the low half.
static VkPipelineLayout layout_make(uint64_t uniforms, u32 textures, u32 vpush_n, u32 push_n, VkDescriptorSetLayout *sets) {
    VkDescriptorSetLayoutBinding b[2][35]; u32 n[2] = {0, 0};
    const VkDescriptorType kind = (u32)__builtin_popcountll(uniforms) > dynamic_most ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    for (u32 i = 0; i < 35; i++) if (uniforms >> i & 1) b[0][n[0]++] = (VkDescriptorSetLayoutBinding){i, kind, 1, !i ? VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT : i > 17 ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, NULL};
    for (u32 i = 0; i < 32; i++) if (textures >> i & 1) b[1][n[1]++] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, i < 16 ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, NULL};
    for (int i = 0; i < 2; i++) {
        const VkDescriptorSetLayoutCreateInfo c = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = n[i], .pBindings = b[i]};
        CHECK(vkCreateDescriptorSetLayout(device, &c, NULL, &sets[i]));
    }
    VkPushConstantRange ranges[2]; u32 nr = 0;
    if (push_n) ranges[nr++] = (VkPushConstantRange){VK_SHADER_STAGE_FRAGMENT_BIT, 0, push_n * 16};
    if (vpush_n) ranges[nr++] = (VkPushConstantRange){VK_SHADER_STAGE_VERTEX_BIT, 32 * 16, vpush_n * 16};
    const VkPipelineLayoutCreateInfo c = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 2, .pSetLayouts = sets, .pushConstantRangeCount = nr, .pPushConstantRanges = ranges};
    VkPipelineLayout layout; CHECK(vkCreatePipelineLayout(device, &c, NULL, &layout));
    return layout;
}
static VkDescriptorBufferInfo block_info(const Program *p, const Linked *l, u32 i, u32 at) {
    return (VkDescriptorBufferInfo){ring.buffer, at, !i ? OUR_BLOCK : i == l->own ? 48 * MANY : (u32)block_bytes(i > 17 ? &p->pixel : &p->vertex, (int)(i - 1) % 17)};
}
// More blocks than the driver moves with a set (phones, 39 of 6290 pipelines): then each draw gets a set of its own, from its turn's pool.
static VkDescriptorSet own_set(const Program *p, const Linked *l, const u32 *at) {
    const u32 t = (u32)(turn - turns); VkDescriptorSet to; VkDescriptorBufferInfo info[16]; VkWriteDescriptorSet write[16];
    if (!own_sets[t].pool) {
        const VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096 * 10}; const VkDescriptorPoolCreateInfo c = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4096, .poolSizeCount = 1, .pPoolSizes = &size};
        CHECK(vkCreateDescriptorPool(device, &c, NULL, &own_sets[t].pool));
    }
    const VkDescriptorSetAllocateInfo a = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = own_sets[t].pool, .descriptorSetCount = 1, .pSetLayouts = &l->sets[0]};
    CHECK(vkAllocateDescriptorSets(device, &a, &to)); own_sets[t].used = true;
    for (u32 i = 0; i < l->n; i++) { info[i] = block_info(p, l, l->binding[i], at[i]); write[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = to, .dstBinding = l->binding[i], .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &info[i]}; }
    vkUpdateDescriptorSets(device, l->n, write, 0, NULL);
    return to;
}
static u32 textures_of(const Program *p) { return (p->pixel.textures & 0xffff) | p->vertex.textures << 16; }
static bool link_layout(const Program *p, Linked *l) {
    VkDescriptorBufferInfo info[35]; VkWriteDescriptorSet write[35]; uint64_t uniforms = 0;
    for (int i = 0; i < 35; i++) {
        const int stage = i > 17, at = (i - 1) % 17; const Shader *s = stage ? &p->pixel : &p->vertex;
        if (i && !(at == 16 ? s->constants : s->blocks >> at & 1)) continue;
        u32 n = l->n++;
        l->binding[n] = (u8)i;
        uniforms |= 1ull << i;
        info[n] = block_info(p, l, (u32)i, 0);
    }
    if (l->n > 16) { fprintf(stderr, "render: a program with %u uniform blocks\n", l->n); return false; }
    l->layout = layout_make(uniforms, textures_of(p), l->vpush_n, l->push_n, l->sets);
    if (l->n > dynamic_most) return true;
    VkDescriptorPool from; l->uniforms = set_make(l->sets[0], &from);
    for (u32 i = 0; i < l->n; i++) write[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = l->uniforms, .dstBinding = l->binding[i], .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &info[i]};
    vkUpdateDescriptorSets(device, l->n, write, 0, NULL);
    return true;
}

// --- textures ---

typedef struct Sampler { struct Sampler *next; u32 a, b, kind, serial; VkSampler sampler; } Sampler;
static Sampler *sampler_table[256];
static const Sampler *sampler_get(const u32 *w, bool compare, bool mips, bool filter, bool averaged) {
    u32 a = be(w), b = be(w + 1), kind = (u32)compare << 1 | mips | (u32)filter << 2 | (u32)averaged << 3;
    Sampler **head = &sampler_table[(a * 0x9e3779b1u ^ b * 31 ^ kind) >> 24], *s;
    for (s = *head; s; s = s->next) if (s->a == a && s->b == b && s->kind == kind) return s;
    static const VkSamplerAddressMode wrap[] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    u32 mip = !mips ? 0 : averaged ? 2 : filter ? part(a, 17, 2) : part(a, 17, 2) ? 1 : 0, border = part(a, 22, 2);
    VkSamplerCreateInfo c = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = filter && part(a, 9, 3) & 1, .minFilter = filter && part(a, 12, 3) & 1, .mipmapMode = mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = wrap[part(a, 0, 3)], .addressModeV = wrap[part(a, 3, 3)], .addressModeW = wrap[part(a, 6, 3)], .compareEnable = compare, .compareOp = (VkCompareOp)part(a, 26, 3),
        .minLod = mip ? (float)part(b, 0, 10) / 64 : 0, .maxLod = mip ? (float)part(b, 10, 10) / 64 : 0.25f,   // a quarter: only the top level, but with the filter for far away
        .borderColor = border == 2 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : border == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK};
    // TEST: FILTER=1 takes the nearer of two mip levels instead of both, which costs the GPU one lookup less; BIAS=x: smaller ones sooner
    static int one = -1; static float sooner; if (one < 0) { one = getenv("FILTER") ? atoi(getenv("FILTER")) : 0; sooner = getenv("BIAS") ? (float)atof(getenv("BIAS")) : 0; }
    { static u32 both, all; all++; both += c.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR && c.maxLod > c.minLod; if (one >= 0 && getenv("VERBOSE")) fprintf(stderr, "samplers %u, both mips %u, aniso %g, bias %g\n", all, both, (double)c.maxAnisotropy, (double)c.mipLodBias); }
    if (one) c.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (c.maxLod > 0.25f) c.mipLodBias += sooner;
    if (c.maxLod < c.minLod) c.maxLod = c.minLod;
    s = malloc(sizeof *s); *s = (Sampler){*head, a, b, kind, ++serials, VK_NULL_HANDLE}; *head = s;
    CHECK(vkCreateSampler(device, &c, NULL, &s->sampler));
    return s;
}

// The menus' backgrounds are patterns that repeat, with one level and thin lines or dots: drawn at half their size they miss
// every other texel, and twinkle as they move. They get the smaller levels, averaged; larger than life nothing changes.
// Text and icons don't repeat, and the 3D scene has a depth test. The specks are one pattern over itself, seen where both
// have a dot (the smaller of the two): of averages that would be the average, ten times too much, so theirs are squared.
static u8 averages(const Program *p, const Image *i, u32 unit, const u32 *sampler) {
    const u32 f = i->s.format;
    if (S.depth_control & 2 || i->drawn || i->target != GL_TEXTURE_2D || i->s.mips > 1 || i->s.width < 64 || i->s.height < 64 || i->missing || is_depth(&i->s) || (f != 1 && f != 7 && f != 0x1a && f != 0x34 && f != 0x35)) return 0;
    for (u32 left = p->pixel.textures & ~(1u << unit); left; left &= left - 1) { const int k = __builtin_ctz(left); if (S.has_texture[1][k] && !memcmp(S.textures[1][k].w, S.textures[1][unit].w, TEXTURE * 4)) return 2; }
    return !(be(sampler) & 63);
}
static void image_average(Image *i, u8 how) {
    image_destroy(i); i->averaged = how; if (i->s.format > 0x33) i->internal = i->s.format == 0x34 ? GL_R8 : GL_RG8;
    image_create(i, bits_of(i->width > i->height ? i->width : i->height)); image_load(i); epoch++;
}

static Set sets[4096];                          // the first of each list; free while it has no set
static Image blank[2];                         // black, and as a depth texture, where the game has set none
static const Image *vertex_image[16];           // what the vertex stage reads
static VkDescriptorSet textures_get(const Program *p) {
    static u32 looked[2][16], compares[2], sampler_of[2][16], of_program;
    static struct { const View *view; const Sampler *sampler; u32 ids[2]; } at[32];
    Set *last = last_set;
    bool same = of_program == p->name.serial && last;
    for (int stage = 0; stage < 2; stage++) {
        const Shader *s = stage ? &p->pixel : &p->vertex;
        for (u32 left = s->textures; left; left &= left - 1) {
            int i = __builtin_ctz(left);
            bool compare = s->compares >> i & 1;
            if (!(units_changed[stage] >> i & 1) && looked[stage][i] == epoch && (compares[stage] >> i & 1) == compare && sampler_of[stage][i] == s->sampler[i]) continue;
            const u32 *w = S.textures[stage][i].w;
            Surface t; surface_read(&t, w);
            Image *image = &blank[compare];
            u32 sel = 0x04040405, first = 0, levels = 1, layer = 0; bool flat = false;   // as OpenGL: 0, 0, 0, 1
            if (S.has_texture[stage][i] && t.image && t.width) {
                image = texture_get(&t);
                const u8 how = stage ? averages(p, image, (u32)i, S.samplers[1][s->sampler[i] & 15]) : 0; if (how > image->averaged) image_average(image, how);
                if (image->drawn) clear_now(image);      // only those have any
                if (shot.on && !shot.direct && image == shot.of) image = &shot.i;
                sel = be(w + 33); first = be(w + 29); levels = at_least(be(w + 30), 1);
                flat = target_of(&t) == GL_TEXTURE_2D && image->target != GL_TEXTURE_3D;   // also one side of a cube
                if (flat && image->target != GL_TEXTURE_2D) { layer = be(w + 31); if (layer >= image->layers) layer = 0; }
            }
            const u32 own = levels_of(&image->s) - image->drop, side = bits_of(image->width > image->height ? image->width : image->height), most = image->averaged || own > side ? side : own;
            if (image->averaged) levels = most;
            first = first > image->drop ? first - image->drop : 0;
            if (first >= most) first = most - 1;
            bool mips = levels > 1;
            if (levels > most - first) levels = most - first;
            VkImageViewType type = flat ? VK_IMAGE_VIEW_TYPE_2D : image->target == GL_TEXTURE_3D ? VK_IMAGE_VIEW_TYPE_3D : image->target == GL_TEXTURE_CUBE_MAP ? VK_IMAGE_VIEW_TYPE_CUBE : image->target == GL_TEXTURE_2D_ARRAY ? (cube_arrays && t.dim == 3 && image->layers >= 6 && image->width == image->height ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_2D_ARRAY) : VK_IMAGE_VIEW_TYPE_2D;
            const View *v = view_get(&image->name, type, first, levels, layer, type == VK_IMAGE_VIEW_TYPE_CUBE ? 6 : type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY ? image->layers / 6 * 6 : type == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? image->layers : 1, sel & 0x07070707, image->name.aspect & ~(VkImageAspectFlags)VK_IMAGE_ASPECT_STENCIL_BIT);
            const Sampler *q = sampler_get(S.samplers[stage][s->sampler[i] & 15], compare, mips, is_depth(&image->s) ? compare : true, image->averaged != 0);
            static int note = -1; if (note < 0) note = getenv("TEXLOG") != NULL;   // TEST
            if (note && image->drawn && pictures > 3000) { static struct { u64_t key; u32 unit, image; } seen[4096]; static u32 many; u32 k = 0; while (k < many && !(seen[k].key == p->key && seen[k].unit == (u32)(stage * 16 + i) && seen[k].image == image->s.image)) k++;
                if (k == many && many < 4096) { seen[many].key = p->key; seen[many].unit = (u32)(stage * 16 + i); seen[many++].image = image->s.image; const u32 a = be(S.samplers[stage][s->sampler[i] & 15]);
                    fprintf(stderr, "TEX %016llx stage %d unit %d: %08x format %x depth %d %ux%u x%u levels %u filter %u compare %d -> %ux%u writes %x format %x\n", (unsigned long long)p->key, stage, i, image->s.image, image->s.format, is_depth(&image->s), image->width, image->height, image->layers, levels, part(a, 9, 3), compare, view.width, view.height, view.writes, view.t[0].image ? view.t[0].image->s.format : 0); } }
            int unit = stage ? i : 16 + i;
            // By its number: the address of a freed view goes to a new one.
            if (at[unit].ids[0] != v->serial || at[unit].sampler != q) { at[unit].view = v; at[unit].sampler = q; at[unit].ids[0] = v->serial; at[unit].ids[1] = q->serial; same = false; count.binds++; }
            if (!stage) vertex_image[i] = image;
            looked[stage][i] = epoch; sampler_of[stage][i] = s->sampler[i];
            compares[stage] = (compares[stage] & ~(1u << i)) | (u32)compare << i;
            units_changed[stage] &= ~(1u << i);
        }
    }
    if (same) { last->used = frame; return last->set; }
    of_program = p->name.serial;
    u32 used = p->pixel.textures | p->vertex.textures << 16, n = 0, ids[65]; ids[0] = p->name.serial;
    for (u32 left = used; left; left &= left - 1) { int i = __builtin_ctz(left); ids[++n] = at[i].ids[0]; ids[++n] = at[i].ids[1]; }
    u64_t key = hash(ids, (n + 1) * 4, 31);
    Set *head = &sets[key & 4095];
    for (last = head; last; last = last->next) if (last->key == key && last->set) { last->used = frame; last_set = last; return last->set; }
    last = head;
    if (head->set) { last = lines(sizeof *last); last->next = head->next; head->next = last; }
    last->key = key; last->used = frame; last_set = last;
    last->set = set_make(p->name.sets[1], &last->pool);
    VkDescriptorImageInfo info[32]; VkWriteDescriptorSet write[32]; n = 0;
    for (u32 left = used; left; left &= left - 1, n++) {
        int i = __builtin_ctz(left);
        info[n] = (VkDescriptorImageInfo){at[i].sampler->sampler, at[i].view->view, VK_IMAGE_LAYOUT_GENERAL};
        write[n] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = last->set, .dstBinding = (u32)i, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &info[n]};
    }
    vkUpdateDescriptorSets(device, n, write, 0, NULL);
    return last->set;
}
static void joined_free(void);
static void gpu_trim(void) {
    joined_free();
    last_set = NULL;
    for (int k = 0; k < 4096; k++) for (Set *head = &sets[k], *s = head, *before = NULL, *next; s; s = next) {
        next = s->next;
        if (!s->set || frame - s->used <= 600) { before = s; continue; }
        CHECK(vkFreeDescriptorSets(device, s->pool, 1, &s->set)); units_changed[0] = units_changed[1] = 0xffff;
        if (s == head) { *head = (Set){.next = next}; before = head; } else { before->next = next; free(s); }
    }
}

// --- pipelines ---

static VkFormat attribute_format(const Attribute *a) {
    static const u8 bases[64] = {[1] = 9, [7] = 16, [0x1a] = 37, [0x19] = 64, [0x1b] = 64, [5] = 70, [0xf] = 77, [0x1f] = 91,   // each with six kinds in this order
                                 [6] = 76, [0x10] = 83, [0x20] = 97, [0xe] = 100, [0x1e] = 103, [0x30] = 106, [0x23] = 109};
    u32 f = a->format & 63, sign = a->kind >> 2 & 1;
    if (f == 0xd || f == 0x1d || f == 0x2f || f == 0x22) return (a->kind & 3) == 1 ? (VkFormat)((f == 0xd ? 98 : f == 0x1d ? 101 : f == 0x2f ? 104 : 107) + sign) : VK_FORMAT_UNDEFINED;
    if (!bases[f]) return VK_FORMAT_UNDEFINED;
    bool floats = f == 6 || f == 0x10 || f == 0x20 || f == 0xe || f == 0x1e || f == 0x30 || f == 0x23;
    return (VkFormat)(bases[f] + (floats ? 0 : ((a->kind & 3) == 1 ? 4 : a->kind & 2 ? 2 : 0) + sign));
}
static void inputs_read(Combination *c) {
    const Layout *l = &c->layout; Inputs *in = &c->in; u32 have = 1 << 16;
    for (u32 left = c->buffers; left; left &= left - 1) { const Buffer *b = &S.attributes[__builtin_ctz(left)]; if (b->at && b->size) have |= left & -left; }
    if (c->have == have) return;
    c->have = have; in->n = 0;
    for (u32 i = 0; i < l->n; i++) {
        const Attribute *a = &l->a[i]; const Buffer *b = &S.attributes[a->buffer];
        u32 buffer = attribute_format(a) && b->at && b->size ? a->buffer : 16, swap = buffer < 16 ? a->swap : 0, k = 0;   // 16: zeros
        while (k < in->n && !(in->from[k].buffer == buffer && in->from[k].swap == swap && in->from[k].divisor == a->divisor)) k++;
        if (k == in->n) { in->from[k].buffer = buffer; in->from[k].swap = swap; in->from[k].divisor = a->divisor; in->n++; }
        in->of[i] = (u8)k;
    }
}
typedef struct { u32 formats[9], blend[8], masks, depth, polygon; u64_t state, program, layout; u32 topology, strides[32]; } PipelineKey;   // state: the hash of what is before it, which most draws share with the last
typedef struct Pipeline { struct Pipeline *next; u64_t key; VkPipeline pipeline; } __attribute__((aligned(32))) Pipeline;   // key: its hash
static Pipeline pipelines[4096];                // the first of each list
static VkStencilOpState stencil_ops(u32 d, int at) { return (VkStencilOpState){.compareOp = (VkCompareOp)part(d, at, 3), .failOp = (VkStencilOp)part(d, at + 3, 3), .passOp = (VkStencilOp)part(d, at + 6, 3), .depthFailOp = (VkStencilOp)part(d, at + 9, 3)}; }
// All that a pipeline is made from, on the PC as on a handheld. RECIPES=<file>: each new one is added there, for shaders_prepare.
typedef struct {
    uint64_t form[2], uniforms; u32 textures;
    u32 formats[9], blend[8], masks, depth, polygon, topology, inputs, n;
    struct { u32 stride, instance; } from[32]; struct { u32 of, format, offset; } a[32];
    u8 form_n[2], output_to, many, targets, stencil, zero[2];
} Recipe;
_Static_assert(sizeof(Recipe) == 768, "tools/pack.py goes by this");
static bool clamps;
// PIPELINES=<file>: what the driver made of the shaders is kept there for the next start, where the driver itself keeps
// little or nothing (Android). It is written when the menu opens, with the game stopped.
static u32 pipelines_new;
static void pipelines_start(void) {
    VkPipelineCacheCreateInfo c = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO}; struct stat s; void *d = NULL;
    FILE *f = getenv("PIPELINES") ? fopen(getenv("PIPELINES"), "rb") : NULL;
    if (f && !fstat(fileno(f), &s) && (d = malloc((size_t)s.st_size + 1)) && fread(d, 1, (size_t)s.st_size, f) == (size_t)s.st_size) { c.initialDataSize = (size_t)s.st_size; c.pInitialData = d; }   // another driver's is ignored by it
    if (vkCreatePipelineCache(device, &c, NULL, &pipeline_cache)) { c.initialDataSize = 0; CHECK(vkCreatePipelineCache(device, &c, NULL, &pipeline_cache)); }
    if (f) fclose(f);
    free(d);
}
static void pipelines_keep(void) {
    const char *path = getenv("PIPELINES"); char part[600]; size_t n = 0; void *d;
    if (!path || !pipelines_new || vkGetPipelineCacheData(device, pipeline_cache, &n, NULL) || !(d = malloc(n + 1))) return;
    snprintf(part, sizeof part, "%s.new", path);
    FILE *f = vkGetPipelineCacheData(device, pipeline_cache, &n, d) ? NULL : fopen(part, "wb"); const bool good = f && fwrite(d, 1, n, f) == n;
    if (f && !fclose(f) && good && !rename(part, path)) { fprintf(stderr, "render: %u new pipelines kept, %zu KB in all\n", pipelines_new, n >> 10); pipelines_new = 0; }
    free(d);
}
static VkPipeline pipeline_make(const Recipe *r, const VkShaderModule *modules, VkPipelineLayout layout, VkPipelineCache cache) {
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = modules[0], .pName = "main"},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = modules[1], .pName = "main"}};
    VkVertexInputBindingDescription bindings[33]; VkVertexInputAttributeDescription attributes[33];
    for (u32 i = 0; i < r->inputs; i++) bindings[i] = (VkVertexInputBindingDescription){i, r->from[i].stride, r->from[i].instance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
    for (u32 i = 0; i < r->n; i++) attributes[i] = (VkVertexInputAttributeDescription){i, r->a[i].of, (VkFormat)r->a[i].format, r->a[i].offset};
    bindings[r->inputs] = (VkVertexInputBindingDescription){r->inputs, 1, VK_VERTEX_INPUT_RATE_VERTEX}; attributes[r->n] = (VkVertexInputAttributeDescription){ID_AT, r->inputs, VK_FORMAT_R8_UINT, 0};
    VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = r->inputs + r->many, .pVertexBindingDescriptions = bindings, .vertexAttributeDescriptionCount = r->n + r->many, .pVertexAttributeDescriptions = attributes};
    VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = (VkPrimitiveTopology)r->topology};
    VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    // The shaders turn y around, and with it which side is the front.
    VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .cullMode = r->polygon & 3, .frontFace = r->polygon >> 2 & 1 ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE, .depthBiasEnable = r->polygon >> 3, .lineWidth = 1};
    // Shadows: the game turns clipping off for them, and what is nearer to the light than its view still casts one.
    raster.depthClampEnable = clamps && !r->masks && !r->targets && r->depth & 4;
    VkPipelineMultisampleStateCreateInfo samples = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    u32 d = r->depth;
    VkPipelineDepthStencilStateCreateInfo depth = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = d >> 1 & 1, .depthWriteEnable = d >> 2 & 1, .depthCompareOp = (VkCompareOp)part(d, 4, 3), .stencilTestEnable = d & 1};
    if (d & 1) { depth.front = stencil_ops(d, 8); depth.back = stencil_ops(d, d >> 7 & 1 ? 20 : 8); }
    static const VkBlendFactor factors[32] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_CONSTANT_COLOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA};
    static const VkBlendOp combine[] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD};
    VkPipelineColorBlendAttachmentState blends[8];
    for (u32 i = 0; i < r->targets; i++) {
        u32 b = r->blend[i], a = b >> 29 & 1 ? b >> 16 : b;
        blends[i] = (VkPipelineColorBlendAttachmentState){b >> 31, factors[part(b, 0, 5)], factors[part(b, 8, 5)], combine[part(b, 5, 3)], factors[part(a, 0, 5)], factors[part(a, 8, 5)], combine[part(a, 5, 3)], r->masks >> (i * 4) & 15};
    }
    VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = r->targets, .pAttachments = blends};
    static const VkDynamicState moving[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};
    VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = sizeof moving / sizeof *moving, .pDynamicStates = moving};
    VkPipelineRenderingCreateInfo into = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = r->targets, .pColorAttachmentFormats = (const VkFormat *)r->formats, .depthAttachmentFormat = (VkFormat)r->formats[8], .stencilAttachmentFormat = r->stencil ? (VkFormat)r->formats[8] : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo c = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &into, .stageCount = 2, .pStages = stages, .pVertexInputState = &vertex, .pInputAssemblyState = &assembly, .pViewportState = &viewport, .pRasterizationState = &raster,
        .pMultisampleState = &samples, .pDepthStencilState = &depth, .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = layout};
    VkPipeline pipeline; CHECK(vkCreateGraphicsPipelines(device, cache, 1, &c, NULL, &pipeline));
    return pipeline;
}
static VkPipeline pipeline_get(const Combination *k, const Linked *p, const Inputs *in, u32 mode) {
    const Layout *l = &k->layout; const bool many = p != &k->program->name;
    static const VkPrimitiveTopology topologies[32] = {[1] = VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
        [0x12] = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP, [0x13] = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, [0x14] = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    static PipelineKey key; static u32 targets; static bool stencil;
    if (changed & (TARGETS | DEPTH | POLYGON | BLEND)) {
        key = (PipelineKey){.depth = S.depth_control & 0x76, .polygon = (S.polygon & 7) | (S.polygon >> 11 & 3 ? 8 : 0)};
        bool on = part(S.color_control, 4, 3) == 0;
        targets = 0;
        for (u32 i = 0; i < 8; i++) if (pass.t[i].image) {
            key.formats[i] = pass.t[i].image->name.format; targets = i + 1;
            u32 w = on && view.writes >> i & 1 ? S.masks >> (i * 4) & 15 : 0;
            key.masks |= w << (i * 4);
            if (w && S.color_control >> (8 + i) & 1) key.blend[i] = S.blend[i] | 3u << 30;   // two bits, as hash() can miss the top ones of neighbours
        }
        stencil = false;
        if (pass.t[8].image) { key.formats[8] = pass.t[8].image->name.format; stencil = pass.t[8].image->name.aspect & VK_IMAGE_ASPECT_STENCIL_BIT; } else key.depth = 0;
        if (stencil && S.depth_control & 1) key.depth |= S.depth_control & ~0x76u;
        key.state = hash(&key, offsetof(PipelineKey, state), 13);
    }
    key.program = k->program->key; key.layout = many ? ~k->key : k->key; key.topology = topologies[mode];
    for (u32 i = 0; i < in->n; i++) key.strides[i] = in->from[i].buffer < 16 ? S.attributes[in->from[i].buffer].stride : 0;
    const u64_t h = hash(&key.state, offsetof(PipelineKey, strides) - offsetof(PipelineKey, state) + in->n * 4, 13);
    Pipeline *q = &pipelines[h & 4095];
    for (;; q = q->next) if (q->key == h && q->pipeline) return q->pipeline; else if (!q->next) break;
    if (q->pipeline) q = q->next = lines(sizeof *q);
    q->key = h;
    Recipe r = {.form = {p->form[0], p->form[1]}, .uniforms = 0, .textures = textures_of(k->program), .masks = key.masks, .depth = key.depth, .polygon = key.polygon, .topology = key.topology, .inputs = in->n, .n = l->n,
                .form_n = {p->form_n[0], p->form_n[1]}, .output_to = (u8)k->program->output_to, .many = many, .targets = (u8)targets, .stencil = stencil};
    memcpy(r.formats, key.formats, sizeof r.formats); memcpy(r.blend, key.blend, sizeof r.blend);
    for (u32 i = 0; i < p->n; i++) r.uniforms |= 1ull << p->binding[i];
    for (u32 i = 0; i < in->n; i++) { r.from[i].stride = key.strides[i]; r.from[i].instance = in->from[i].divisor != 0; }
    for (u32 i = 0; i < l->n; i++) {
        const bool real = in->from[in->of[i]].buffer < 16;
        r.a[i].of = in->of[i]; r.a[i].offset = real ? l->a[i].offset : 0;
        r.a[i].format = real ? attribute_format(&l->a[i]) : (l->a[i].kind & 3) == 1 && l->a[i].format != 0xe ? l->a[i].kind & 4 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
    }
    static int to = -2; if (to == -2) { const char *f = getenv("RECIPES"); to = f ? open(f, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644) : -1; }
    if (to >= 0 && write(to, &r, sizeof r) != sizeof r) perror("RECIPES");
    pipelines_new++;
    VkShaderModule modules[2];
    for (int i = 0; i < 2; i++) if (!(modules[i] = p->modules[i])) {
        u32 size, *code = packed(r.form[i], &size); if (!code) { fprintf(stderr, "render: spirv.pack can't be read\n"); exit(1); }
        modules[i] = module_of(code, size, i ? r.output_to : 0); free(code);
    }
    q->pipeline = pipeline_make(&r, modules, p->layout, pipeline_cache);
    for (int i = 0; i < 2; i++) if (!p->modules[i]) vkDestroyShaderModule(device, modules[i], NULL);
    return q->pipeline;
}

// --- drawing ---

// POLY=0.5 leaves about half the triangles of every model, as far as that moves
// no surface by more than POLY_ERROR of the model's size. A test so far: the
// work is done when a model is first drawn. All passes share the result, or
// their depths wouldn't match.
static float poly = 1, poly_error = 0.01f, far_pixels;
static struct { u32 meshes, from, to; double ms; } poly_count;
static float half_float(u32 h) { u32 e = h >> 10 & 31, f = h & 1023; float v = e == 31 ? 65504 : e ? ldexpf((float)(f | 1024), (int)e - 25) : ldexpf((float)f, -24); return h & 0x8000 ? -v : v; }
// Where a list's vertices are, three numbers each from i->low on; NULL if that can't be read.
static float *places_read(const Indices *i, const Layout *l, u32 base, const Attribute **which) {
    const Attribute *a = NULL;
    for (u32 n = 0; n < l->n; n++) if (!l->a[n].location && !l->a[n].divisor) a = &l->a[n];
    if (!a || (!((a->format & 63) == 0x30 && a->swap == 2) && !((a->format & 63) == 0x20 && a->swap == 1))) return NULL;
    const Buffer *g = &S.attributes[a->buffer];
    bool full = (a->format & 63) == 0x30;
    u32 range = i->high - i->low + 1, each = full ? 12 : 6;
    if (!g->at || !g->stride || (u64_t)(i->high + base) * g->stride + a->offset + each > g->size || range > 1 << 20) return NULL;
    float *at = malloc(range * 12);
    for (u32 v = 0; v < range; v++) for (u32 c = 0; c < 3; c++) {
        const u8 *from = m + g->at + (v + i->low + base) * g->stride + a->offset; float x;
        if (full) { u32 w; memcpy(&w, from + c * 4, 4); w = __builtin_bswap32(w); memcpy(&x, &w, 4); } else { uint16_t w; memcpy(&w, from + c * 2, 2); x = half_float(__builtin_bswap16(w)); }
        at[v * 3 + c] = isfinite(x) ? x : 0;
    }
    if (which) *which = a;
    return at;
}
static double clock_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static void indices_simplify(Indices *i, const Layout *l, u32 mode, u32 base) {
    i->simple = true;
    if ((mode != 4 && mode != 0x13) || i->type == ~0u || i->out < 192) return;
    double began = clock_ms(); float *at = places_read(i, l, base, NULL); if (!at) return;
    bool wide = i->gl == GL_UNSIGNED_INT;
    u32 *index = malloc(i->out * 4); u8 *to = chunks[i->place.buffer].memory + i->place.offset, *p = built.of == i ? built.p : to;
    for (u32 k = 0; k < i->out; k++) index[k] = (wide ? ((const u32 *)p)[k] : ((const uint16_t *)p)[k]) - i->low;
    u32 left = simplify(index, i->out, at, i->high - i->low + 1, poly, poly_error, false), low = ~0u, high = 0;
    poly_count.meshes++; poly_count.from += i->out / 3; poly_count.to += left / 3;
    if (left) {
        for (u32 k = 0; k < left; k++) { u32 v = index[k] + i->low; if (wide) ((u32 *)p)[k] = v; else ((uint16_t *)p)[k] = (uint16_t)v; if (v < low) low = v; if (v > high) high = v; }
        i->out = left; i->low = low; i->high = high;
        if (p != to) memcpy(to, p, left * (wide ? 4 : 2));   // built stays what the GPU has
    }
    free(at); free(index);
    poly_count.ms += clock_ms() - began;
}

// Draws often use few vertices spread over a long range, and the GPU runs the
// vertex shader for the whole range. Those get their own buffers with just the
// vertices they use. What the game keeps rewriting is left alone.
typedef struct Pack { struct Pack *next; u32 at, size, swap, stride, base, loads; Place place; } Pack;
typedef struct Packed { u32 n, *ids; Place indices; Pack *packs; } Packed;
static Packed nothing_to_pack;
static void packed_free(struct Packed *p) {
    if (p == &nothing_to_pack) return;
    if (bound.packed == p) changed |= VERTICES;
    for (Pack *v = p->packs, *next; v; v = next) { next = v->next; place_free(0, v->place); free(v); }
    place_free(1, p->indices); free(p->ids); free(p);
}
static Packed *packed_make(const Indices *i) {
    u32 range = i->high - i->low + 1;
    bool wide = i->gl == GL_UNSIGNED_INT;
    if (i->type == ~0u || !i->out || range < 128 || range > 1 << 20) return &nothing_to_pack;
    u32 *number = calloc(range, 4), n = 0;
    const u8 *from = chunks[i->place.buffer].memory + i->place.offset;
    if (steady) { if (built.of != i) { u32 size = i->out * (wide ? 4 : 2); memcpy(built_open(size), from, size); built.of = i; } from = built.p; }
    #define INDEX(k) ((wide ? ((const u32 *)from)[k] : ((const uint16_t *)from)[k]) - i->low)
    for (u32 k = 0; k < i->out; k++) number[INDEX(k)] = 1;
    for (u32 v = 0; v < range; v++) n += number[v];
    if (n > range / 8 * 7) { free(number); return &nothing_to_pack; }
    Packed *p = calloc(1, sizeof *p);
    p->ids = malloc(n * 4);
    for (u32 v = 0; v < range; v++) if (number[v]) { p->ids[p->n] = v + i->low; number[v] = p->n++; }
    u8 *to = place_open(1, i->out * (wide ? 4 : 2), &p->indices);
    for (u32 k = 0; k < i->out; k++) if (wide) ((u32 *)to)[k] = number[INDEX(k)]; else ((uint16_t *)to)[k] = (uint16_t)number[INDEX(k)];
    #undef INDEX
    free(number);
    return p;
}
// What a buffer was loaded with, for the CPU to read: the guest's memory if that
// is still the same by its hash, else out of the GPU's, which is slow.
static const u8 *vertices_back(const Vertices *v) {
    static struct { u32 at, size, swap, room; u64_t content; u8 *p; } copy;
    if (copy.p && copy.at == v->at && copy.size == v->size && copy.swap == v->swap && copy.content == v->content) return copy.p;
    if (v->size > copy.room) { free(copy.p); copy.p = malloc(copy.room = v->size); }
    copy.at = v->at; copy.size = v->size; copy.swap = v->swap; copy.content = v->content;
    memcpy(copy.p, m + v->at, v->size);
    if (hash(copy.p, v->size, 3) != v->content) memcpy(copy.p, chunks[v->place.buffer].memory + v->place.offset, v->size);
    else if (v->swap == 2) swap32((u32 *)copy.p, (const u32 *)copy.p, v->size / 4);
    else if (v->swap == 1) swap16((uint16_t *)copy.p, (const uint16_t *)copy.p, v->size / 2);
    return copy.p;
}
// A buffer with just those vertices; NULL if it can't be or isn't worth it.
static const Pack *pack_get(Packed *p, const Vertices *v, u32 stride, u32 base) {
    if (v->loads > 2 && frame - v->loaded < 120) return NULL;
    if (!stride || stride & (v->swap == 2 ? 3 : v->swap)) return NULL;
    Pack *k = p->packs;
    while (k && !(k->at == v->at && k->size == v->size && k->swap == v->swap && k->stride == stride && k->base == base)) k = k->next;
    if (k && k->loads == v->loads) return k;
    if (k) place_free(0, k->place); else { k = lines(sizeof *k); *k = (Pack){.next = p->packs, .at = v->at, .size = v->size, .swap = v->swap, .stride = stride, .base = base}; p->packs = k; }
    k->loads = v->loads;
    u8 *to = place_open(0, p->n * stride, &k->place);
    const u8 *from = steady && v->size / 8 < p->n * stride ? vertices_back(v) : chunks[v->place.buffer].memory + v->place.offset;   // a few out of many: as they are
    for (u32 n = 0; n < p->n; n++, to += stride) {
        u64_t at = (u64_t)(p->ids[n] + base) * stride;
        u32 have = at >= v->size ? 0 : v->size - at < stride ? (u32)(v->size - at) : stride;
        memcpy(to, from + at, have); memset(to + have, 0, stride - have);
    }
    count.buffers++;
    return k;
}

// Has the GPU drawn to a texture its vertices read since vertices last waited for pixels? Waiting for nothing
// ends the pass and keeps the GPU's two halves from working at once.
static bool vertices_wait(const Program *p) {
    if (!p->vertex.textures || !unseen_by_vertices) return false;
    static int always = -1; if (always < 0) always = getenv("VERTEX_WAIT") ? atoi(getenv("VERTEX_WAIT")) : 0;
    if (always == 1) return true;              // TEST: as it was
    // 2: the scene's depth, copied while it is drawn, may be the last picture's to vertices: they only ask it how much of a light is hidden.
    for (u32 left = p->vertex.textures; left; left &= left - 1) { const Image *i = vertex_image[__builtin_ctz(left)]; if (always == 2 && i == &shot.i) continue; if (!i || i->name.pass > vertices_saw) return true; }
    return false;
}
// --- joined draws ---

// Half of a race's draws differ from the one before only in their part of a mesh,
// their buffers or the model's matrix: the crowd, the track's pieces, wheels and
// axles in the shadow and depth passes. Those become one draw of a mesh made of
// all of them, in their order, which is kept for as long as the same ones follow
// each other. JOIN=1 turns it on. The first draw sets the state and waits; those
// that fit are added to it, and whatever else comes next has it drawn first: the
// next draw_now and the end of the pass, which all that isn't a draw begins with.
// Draws whose pixels are counted belong to one shape and stay by themselves.
enum { SMALL = 3000, TOGETHER = 4000, STREAMS = 8, LEARNED = 4096 };   // SMALL, TOGETHER: indices of one, of all
typedef struct { const Indices *i; u32 base; Buffer from[STREAMS]; } Piece;
static struct {
    const Combination *k; const Linked *l; Inputs in; u64_t head;
    u32 n, total, own_ring, depth, stencil[2]; u8 *own; bool rebind;
    Buffer blocks[2][16]; Piece piece[MANY];
} pending;
static u64_t joins_with_own[LEARNED];          // first draws whose followers had other matrices the last time
static struct { u32 joined, issued, meshes, late; double ms; } join_count;   // late: put off to another picture
static void mesh_draw(const Combination *k, const Inputs *in, const Buffer *attributes, const Indices *i, u32 mode, u32 base, u32 instances, u32 number, bool rebind, bool ask);

static void own_copy(u32 at, u32 block) { memcpy(pending.own + 48 * at, m + S.blocks[0][block].at, 48); }
static void piece_set(u32 at, const Indices *i, u32 base) {
    Piece *q = &pending.piece[at]; q->i = i; q->base = base;
    for (u32 n = 0; n < pending.in.n; n++) q->from[n] = S.attributes[pending.in.from[n].buffer];
}
static bool fits(const Indices *i, u32 base) { return i->out && i->out < SMALL && i->high < 1 << 16 && base < 1 << 16 && base + i->high < 1 << 16; }
// 0 if nothing may join this draw, else what to know it by in the next picture.
static u64_t joinable(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances) {
    const Program *p = k->program; const Inputs *in = &k->in; const Layout *l = &k->layout;
    if (!join_draws || (far_pixels > 0 && !shapes_every) || poly < 1 || mode != 4 || instances != 1 || i->type == ~0u || p->vertex.numbered || !in->n || in->n > STREAMS || !fits(i, base)) return 0;
    for (u32 n = 0; n < in->n; n++) {
        if (in->from[n].buffer == 16 || in->from[n].divisor) return 0;
        const u32 stride = S.attributes[in->from[n].buffer].stride;
        if (!stride || stride & (in->from[n].swap == 2 ? 3 : in->from[n].swap)) return 0;
    }
    for (u32 n = 0; n < l->n; n++) if (l->a[n].offset >= S.attributes[l->a[n].buffer].stride) return 0;   // it reads the next vertex's
    if (p->name.many) { const Buffer *g = &S.blocks[0][p->name.own - 1]; if (!g->at || g->size < 48) return 0; }
    const u64_t of[] = {p->key, (u64_t)i->at << 32 | i->n, (u64_t)(uintptr_t)pass.t[8].image, pass.t[8].layer};
    return hash(of, sizeof of, 17) | 1;
}
static bool draw_join(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances) {
    // Models bring their own copies of a shader, which are one program here.
    if (!pending.n || (k != pending.k && (k->program != pending.k->program || k->key != pending.k->key))) return false;
    if (mode != 4 || instances != 1 || i->type == ~0u || pending.n == MANY || !fits(i, base) || pending.total + i->out > TOGETHER || changed & ~(u32)(PROGRAM | VERTICES | DEPTH)) return false;
    if (changed & DEPTH && (S.depth_control != pending.depth || memcmp(S.stencil, pending.stencil, sizeof S.stencil))) return false;   // draw() changes it too
    if (shape_asks()) return false;
    const Program *p = k->program; const u32 own = p->name.own;
    for (int st = 0; st < 2; st++) {
        const Shader *s = st ? &p->pixel : &p->vertex;
        if (units_changed[st] & s->textures || (s->constants && blocks_changed[st] >> 16 & 1)) return false;
        for (u32 left = s->blocks & blocks_changed[st] & 0xffff; left; left &= left - 1) {
            const int b = __builtin_ctz(left); const Buffer *g = &S.blocks[st][b], *h = &pending.blocks[st][b];
            if ((g->at == h->at && g->size == h->size) || (!st && own == (u32)b + 1)) continue;
            const u32 most = block_bytes(s, b), size = g->size < most ? g->size : most;
            if (!g->at || !h->at || size != (h->size < most ? h->size : most) || memcmp(m + g->at, m + h->at, size)) return false;
        }
    }
    for (u32 q = 0; q < pending.in.n; q++) { const Buffer *g = &S.attributes[pending.in.from[q].buffer]; if (!g->at || !g->size || g->stride != pending.piece[0].from[q].stride) return false; }
    if (own) {
        const Buffer *g = &S.blocks[0][own - 1], *h = &pending.blocks[0][own - 1];
        if (!g->at || !h->at || g->size < 48 || h->size < 48) return false;
        if (pending.l != &p->name) own_copy(pending.n, own - 1);
        else if (g->at != h->at && memcmp(m + g->at, m + h->at, 48)) { joins_with_own[pending.head % LEARNED] = pending.head; return false; }
    }
    piece_set(pending.n++, i, base); pending.total += i->out; join_count.joined++;
    return true;
}

typedef struct Joined { struct Joined *next; u64_t key; u32 seen, n, out; Place streams[STREAMS], ids, indices; } Joined;   // out: 0 until it is made
static Joined *joined[4096];
// The mesh of all that waits; NULL if it isn't there yet. Known by its content,
// so it can't be out of date. Made when it is asked for in a second picture, and
// only so much in one.
static const Joined *joined_get(void) {
    const Inputs *in = &pending.in;
    static const Vertices *of_stream[MANY][STREAMS];
    u64_t of[2 + STREAMS * 2], key = in->n;
    for (u32 q = 0; q < pending.n; q++) {
        const Piece *w = &pending.piece[q];
        of[0] = w->i->content; of[1] = (u64_t)w->base << 32 | w->i->type << 16 | w->i->out;
        for (u32 n = 0; n < in->n; n++) {
            const Buffer *g = &w->from[n]; const Vertices *v = of_stream[q][n] = vertices_get(g->at, g->size, in->from[n].swap, ((u64_t)w->i->high + w->base + 1) * g->stride);
            if (v->loads > 2 && frame - v->loaded < 120) return NULL;       // the game keeps rewriting it
            of[2 + 2 * n] = v->content; of[3 + 2 * n] = (u64_t)g->stride << 32 | v->size | (u64_t)in->from[n].swap << 60;
        }
        key = hash(of, (2 + 2 * in->n) * 8, key);
    }
    Joined **head = &joined[key & 4095], *j;
    for (j = *head; j && j->key != key; j = j->next) {}
    if (!j) { j = calloc(1, sizeof *j); *j = (Joined){.next = *head, .key = key, .seen = frame}; *head = j; return NULL; }
    if (j->out) { j->seen = frame; return j; }
    static u32 busy_frame; static double busy;
    if (busy_frame != frame) { busy_frame = frame; busy = 0; }
    if (j->seen == frame) return NULL;
    j->seen = frame;
    if (busy > 2) { join_count.late++; return NULL; }
    const double began = clock_ms();
    static u32 stamp[1 << 16], stamps; static uint16_t number[1 << 16], ids[TOGETHER], index[TOGETHER]; static u8 of_piece[TOGETHER];
    u32 count_ = 0, out = 0, first_id[MANY + 1];
    for (u32 q = 0; q < pending.n; q++) {
        const Piece *w = &pending.piece[q]; const Indices *i = w->i; const bool wide = i->gl == GL_UNSIGNED_INT;
        static u32 plain[SMALL]; memcpy(plain, chunks[i->place.buffer].memory + i->place.offset, i->out * (wide ? 4 : 2));   // slow to read, so once
        stamps++; first_id[q] = count_;
        for (u32 k = 0; k < i->out; k++) {
            const u32 v = wide ? plain[k] : ((const uint16_t *)plain)[k];
            if (stamp[v] != stamps) { stamp[v] = stamps; number[v] = (uint16_t)count_; ids[count_] = (uint16_t)(v + w->base); of_piece[count_++] = (u8)q; }
            index[out++] = number[v];
        }
    }
    first_id[pending.n] = count_;
    for (u32 n = 0; n < in->n; n++) {
        const u32 stride = pending.piece[0].from[n].stride;
        u8 *to = place_open(0, count_ * stride, &j->streams[n]);
        for (u32 q = 0; q < pending.n; q++) {
            const Vertices *v = of_stream[q][n];
            const u8 *from = v->size <= 1 << 17 ? vertices_back(v) : chunks[v->place.buffer].memory + v->place.offset;   // a few out of many: as they are
            for (u32 k = first_id[q]; k < first_id[q + 1]; k++, to += stride) {
                const u32 at = ids[k] * stride, have = at >= v->size ? 0 : v->size - at < stride ? v->size - at : stride;
                memcpy(to, from + at, have); memset(to + have, 0, stride - have);
            }
        }
    }
    memcpy(place_open(0, count_, &j->ids), of_piece, count_);
    memcpy(place_open(1, out * 2, &j->indices), index, out * 2);
    j->n = count_; j->out = out;
    join_count.meshes++; busy += clock_ms() - began; join_count.ms += clock_ms() - began;
    return j;
}
static void joined_free(void) {
    for (int k = 0; k < 4096; k++) for (Joined **at = &joined[k], *j; (j = *at);) if (frame - j->seen > 120) {
        *at = j->next;
        if (j->out) { for (u32 n = 0; n < STREAMS; n++) place_free(0, j->streams[n]); place_free(0, j->ids); place_free(1, j->indices); }
        free(j);
    } else at = &j->next;
}
static void joined_draw(void) {
    const u32 n = pending.n;
    if (!n) return;
    const Joined *j = n > 1 ? joined_get() : NULL;
    const bool many = pending.l != &pending.k->program->name;
    pending.n = 0;
    if (many && turn->ring == pending.own_ring) turn->ring -= 48 * (MANY - n);   // the rest wasn't needed
    if (many && n == 1) joins_with_own[pending.head % LEARNED] = 0;
    if (!j) {
        Buffer attributes[16];
        for (u32 q = 0; q < n; q++) {
            const Piece *w = &pending.piece[q];
            for (u32 k = 0; k < pending.in.n; k++) attributes[pending.in.from[k].buffer] = w->from[k];
            mesh_draw(pending.k, &pending.in, attributes, w->i, 4, w->base, 1, many ? q : 0, q ? memcmp(w->from, w[-1].from, pending.in.n * sizeof *w->from) != 0 : pending.rebind, false);
        }
        return;
    }
    VkCommandBuffer c = turn->draws; VkBuffer b[STREAMS + 1]; VkDeviceSize at[STREAMS + 1]; const u32 streams = pending.in.n;
    for (u32 k = 0; k <= streams; k++) { const Place *from = k < streams ? &j->streams[k] : &j->ids; b[k] = chunks[from->buffer].buffer; at[k] = from->offset; }
    vkCmdBindVertexBuffers(c, 0, streams + many, b, at);
    static const Packed ours; bound.packed = &ours;                         // the next draw binds its own
    const VkBuffer indices_ = chunks[j->indices.buffer].buffer;
    if (indices_ != bound.indices || bound.type != VK_INDEX_TYPE_UINT16) vkCmdBindIndexBuffer(c, bound.indices = indices_, 0, bound.type = VK_INDEX_TYPE_UINT16);
    timing.draws++; shaded += j->n; turn->fed += j->n; fed_all += j->n; triangles += j->out / 3;
    if (set_index_range) set_index_range(c, 0, j->n - 1);
    vkCmdDrawIndexed(c, j->out, 1, j->indices.offset >> 1, 0, 0); join_count.issued++;
}

static void draw_now(const Combination *k, const Indices *i, u32 mode, u32 base, u32 instances) {
    const Program *p = k->program;
    joined_draw();
    if (turn->ring + (1 << 20) > RING - WIDES * WIDE || (pager_on && turn->fed > fed_most)) flush();
    VkDescriptorSet textures = textures_get(p);       // may end the pass, or the turn
    const bool waits = vertices_wait(p); if (waits) pass_end();
    const bool writes = depth_written();
    if (pass.active && (pass.looks ? writes : shot.on && shot.direct && reads(p, shot.of))) pass_end();
    if (!pass.active) {
        first.looks = !writes;
        first.over = mode == 4 && i->n == 3 && !(S.depth_control & 3) && !(S.color_control >> 8 & 255) && !p->pixel.discards && !(S.alpha_control & 8) && instances == 1
            && S.viewport[0] <= 0 && S.viewport[1] <= 0 && S.viewport[2] * view.k >= (float)view.width - 0.5f && S.viewport[3] * view.ky >= (float)view.height - 0.5f
            && !S.scissor[0] && !S.scissor[1] && (float)S.scissor[2] * view.k >= (float)view.width - 0.5f && (float)S.scissor[3] * view.ky >= (float)view.height - 0.5f;
        for (u32 t = 0; t < 8; t++) if (pass.t[t].image && (S.masks >> (t * 4) & 15) != 15) first.over = false;
        timing_cut();
        // A clear of a bigger area than is drawn to is a pass of its own.
        for (int t = 0; t < 9; t++) if (pass.t[t].image) {
            Image *image = (Image *)pass.t[t].image;
            if (clear_of(image, pass.t[t].level, pass.t[t].layer) && (at_least(image->width >> pass.t[t].level, 1) != view.width || at_least(image->height >> pass.t[t].level, 1) != view.height)) clear_now(image);
        }
        pass_begin(pass.t, view.width, view.height, waits);
        pass.active = true;
    }
    VkCommandBuffer c = turn->draws;
    static u32 last_mode;
    if (changed & (PROGRAM | VERTICES)) inputs_read((Combination *)k);
    const Inputs *in = &k->in;
    const bool ask = shape_asks(); const u64_t head = ask ? 0 : joinable(k, i, mode, base, instances);
    const Linked *l = head && p->name.many && joins_with_own[head % LEARNED] == head ? p->name.many : &p->name;
    const bool other = bound.program != l, rebind = other || changed & (PROGRAM | VERTICES); const u32 own = l == p->name.many ? l->own : 0;
    if (other) blocks_changed[0] = blocks_changed[1] = 0x1ffff;   // between a program's two forms; otherwise draw() did it
    if (changed & (PROGRAM | VERTICES | TARGETS | DEPTH | POLYGON | BLEND) || mode != last_mode || other) {
        VkPipeline q = pipeline_get(k, l, in, mode);
        if (q != bound.pipeline) vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, bound.pipeline = q);
        last_mode = mode;
    }
    if (changed & VIEW) {
        float f = view.k, fy = view.ky, w = (float)(int)(S.viewport[2] * f + 0.5f), h = (float)(int)(S.viewport[3] * fy + 0.5f);
        VkViewport v = {(float)(int)(S.viewport[0] * f), (float)(int)(S.viewport[1] * fy), w < 1 ? 1 : w, h < 1 ? 1 : h, S.viewport[4], S.viewport[5]};
        vkCmdSetViewport(c, 0, 1, &v);
        u32 sw = (u32)((float)S.scissor[2] * f + 0.5f), sh = (u32)((float)S.scissor[3] * fy + 0.5f);
        VkRect2D s = {{(int32_t)((float)S.scissor[0] * f), (int32_t)((float)S.scissor[1] * fy)}, {sw > view.width ? view.width : sw, sh > view.height ? view.height : sh}};
        vkCmdSetScissor(c, 0, 1, &s);
    }
    if (changed & DEPTH) {
        u32 b = S.depth_control >> 7 & 1 ? S.stencil[1] : S.stencil[0], a = S.stencil[0];
        // The depth test changes 100 to 180 times a picture, these values hardly ever.
        if (bound.stenciled && a == bound.stencil[0] && b == bound.stencil[1]) {}
        else if (a == b) { vkCmdSetStencilReference(c, 3, part(a, 0, 8)); vkCmdSetStencilCompareMask(c, 3, part(a, 8, 8)); vkCmdSetStencilWriteMask(c, 3, part(a, 16, 8)); }
        else for (u32 f = 1; f < 3; f++) { u32 s = f == 1 ? a : b; vkCmdSetStencilReference(c, f, part(s, 0, 8)); vkCmdSetStencilCompareMask(c, f, part(s, 8, 8)); vkCmdSetStencilWriteMask(c, f, part(s, 16, 8)); }
        bound.stenciled = true; bound.stencil[0] = a; bound.stencil[1] = b;
    }
    if (changed & POLYGON) vkCmdSetDepthBias(c, S.offset[1], 0, S.offset[0] / 16);
    if (changed & BLEND) vkCmdSetBlendConstants(c, S.blend_color);
    static u32 offsets[35];
    bool moved = other, fresh = moved;   // moved: what is bound; fresh: what is pushed
    if (changed & OURS) {
        const struct { float view[4], depth[4], alpha, pad[3]; } ours = {{1 / view.k, 1 / view.ky, 0, 0}, {1, 0, 0, 0}, S.alpha, {0}};
        _Static_assert(sizeof ours == OUR_BLOCK, "the shaders' KB");
        offsets[0] = uniform_copy((const u32 *)&ours, sizeof ours, sizeof ours, false); moved = true;
    }
    for (int stage = 0; stage < 2; stage++) {
        const Shader *s = stage ? &p->pixel : &p->vertex;
        for (u32 left = s->blocks & blocks_changed[stage]; left; left &= left - 1) {
            int n = __builtin_ctz(left);
            fresh = true;
            if (!stage && own == (u32)n + 1) continue;
            if (!(l->ringed[stage] >> n & 1)) { offsets[1 + stage * 17 + n] = 0; continue; }
            const Buffer *b = &S.blocks[stage][n];
            offsets[1 + stage * 17 + n] = block_get(b->at, b->size, block_bytes(s, n))->offset; moved = true;
        }
        if (s->constants && blocks_changed[stage] >> 16 & 1) {
            fresh = true;
            if (!(l->ringed[stage] >> 16 & 1)) offsets[1 + stage * 17 + 16] = 0;
            else { offsets[1 + stage * 17 + 16] = uniform_copy(S.constants[stage][0], sizeof S.constants[stage], s->constants * 16, true); moved = true; }
        }
        blocks_changed[stage] &= ~(s->blocks | 1u << 16);
    }
    if (own) { pending.own = ring_open(48 * MANY, &offsets[own]); pending.own_ring = turn->ring; own_copy(0, own - 1); moved = true; }
    if (moved || textures != bound.textures) {
        u32 at[16]; for (u32 n = 0; n < l->n; n++) at[n] = offsets[l->binding[n]];
        const bool dynamic = l->n <= dynamic_most, only = !moved;
        const VkDescriptorSet both[] = {dynamic || only ? l->uniforms : own_set(p, l, at), textures};
        vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, l->layout, only, other || textures != bound.textures ? 2 - only : 1, both + only, only || !dynamic ? 0 : l->n, at);
        bound.textures = textures;
    }
    for (int stage = 0; stage < 2; stage++) {
        const u32 n = stage ? l->push_n : l->vpush_n;
        if (!n || (steady && !fresh)) continue;       // the same program, blocks and constants
        const u8 *from = stage ? l->push_from : l->vpush_from, *at = stage ? l->push_at : l->vpush_at;
        static u32 last[2][32 * 4]; u32 now[32 * 4];
        for (u32 j = 0; j < n; j++) {         // from where the ring's copies came: reading the ring back is slow
            const u32 b = from[j], k = at[j], st = b > 17, slot = (b - 1) % 17, off = 16 * k; u32 *to = now + 4 * j;
            if (k == 255) memset(to, 0, 16);
            else if (slot == 16) swap32(to, S.constants[st][k], 4);
            else {
                const Buffer *g = &S.blocks[st][slot]; u32 have = !g->at || off >= g->size ? 0 : g->size - off < 16 ? g->size - off : 16;
                if (have == 16) { memcpy(to, m + g->at + off, 16); continue; }   // two instructions instead of a call
                memcpy(to, m + g->at + off, have); memset((u8 *)to + have, 0, 16 - have);
            }
        }
        if (other || memcmp(last[stage], now, n * 16)) {
            vkCmdPushConstants(c, l->layout, stage ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, stage ? 0 : l->vpush_base * 16u, n * 16, now);
            memcpy(last[stage], now, n * 16);
        }
    }
    bound.program = l;
    if (head) {
        pending.k = k; pending.l = l; pending.in = *in; pending.head = head; pending.rebind = rebind; pending.depth = S.depth_control; pending.total = i->out; pending.n = 1;
        memcpy(pending.stencil, S.stencil, sizeof S.stencil); memcpy(pending.blocks, S.blocks, sizeof S.blocks); piece_set(0, i, base);
        return;
    }
    mesh_draw(k, in, S.attributes, i, mode, base, instances, 0, rebind, ask);
}
static void mesh_draw(const Combination *k, const Inputs *in, const Buffer *attributes, const Indices *i, u32 mode, u32 base, u32 instances, u32 number, bool rebind, bool ask) {
    const Program *p = k->program; VkCommandBuffer c = turn->draws; const bool many = bound.program != &p->name;
    if (poly < 1 && !i->simple) indices_simplify((Indices *)i, &k->layout, mode, base);
    Packed *packed = NULL; const Pack *pack[32];
    if (pack_vertices && mode != 6 && mode != 0x14 && !p->vertex.numbered) {   // strips may hold restarts
        if (!i->packed) ((Indices *)i)->packed = packed_make(i);
        if (i->packed->n) packed = i->packed;
    }
    if (rebind || bound.part || packed != bound.packed || (packed && base != bound.base)) {
        const Vertices *v[32] = {0};
        bound.part = false;
        for (u32 n = 0; n < in->n; n++) if (in->from[n].buffer != 16) {
            const Buffer *g = &attributes[in->from[n].buffer]; const u32 every = in->from[n].divisor;
            const u64_t last = every ? (instances - 1) / every : (u64_t)i->high + base;   // a base below 0 is a big number: all of it
            v[n] = vertices_get(g->at, g->size, in->from[n].swap, g->stride ? (last + 1) * g->stride + 256 : g->size);   // 256: attributes may start past the stride
            bound.part |= v[n]->size != g->size;
        }
        for (u32 n = 0; n < in->n && packed; n++) if (v[n] && !in->from[n].divisor && !(pack[n] = pack_get(packed, v[n], attributes[in->from[n].buffer].stride, base))) packed = NULL;
        VkBuffer b[33]; VkDeviceSize at[33];
        for (u32 n = 0; n < in->n; n++) {
            if (!v[n]) { b[n] = zeros.buffer; at[n] = 0; continue; }
            Place place = packed && !in->from[n].divisor ? pack[n]->place : v[n]->place;
            b[n] = chunks[place.buffer].buffer; at[n] = place.offset;
        }
        b[in->n] = zeros.buffer; at[in->n] = 0;
        if (in->n + many) vkCmdBindVertexBuffers(c, 0, in->n + many, b, at);
        bound.packed = packed; bound.base = base;
    }
    Place place = packed ? packed->indices : i->place;
    bool wide = i->gl == GL_UNSIGNED_INT;
    VkBuffer indices = chunks[place.buffer].buffer;
    if (indices != bound.indices || (VkIndexType)wide != bound.type) vkCmdBindIndexBuffer(c, bound.indices = indices, 0, bound.type = wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    u32 low = packed ? 0 : i->low, high = packed ? packed->n - 1 : i->high;
    timing.draws++; timing.key = p->key;
    shaded += (u64_t)(high - low + 1) * instances; turn->fed += (high - low + 1) * instances; fed_all += (u64_t)(high - low + 1) * instances; triangles += (u64_t)(i->out / 3) * instances;
    if (set_index_range) set_index_range(c, low, high);
    if (packed) base = 0;
    int t = (int)(turn - turns); u32 q = counts[t].n;
    if (ask) { counts[t].of[q] = shape; counts[t].at[q] = picture; counts[t].check[q] = shape_word & SHAPE_CHECK; counts[t].n++; vkCmdBeginQuery(c, counts[t].pool, q, shape_word & SHAPE_CHECK ? VK_QUERY_CONTROL_PRECISE_BIT : 0); }
    vkCmdDrawIndexed(c, i->out, instances, place.offset >> (wide ? 2 : 1), (int32_t)base, number); join_count.issued++;
    if (ask) vkCmdEndQuery(c, counts[t].pool, q);
}

// --- scenery ---

// A track's pieces reach from under the kart to the horizon. They are cut into
// chunks; those outside the view are left out, and the far ones have fewer
// triangles, so that no surface moves by more than FAR pixels (0: all of it off).
// Scenery is what reads nothing but the camera when only its depth (and normals, target 1) is drawn:
// that pass decides, and the colors after it do the same, or depths would differ.
enum { SIZES = 3 };
static u32 piece = 400;                         // TEST: PIECE, triangles
static const float level_error[SIZES] = {1, 4, 16};   // units; a kart is about 20 long
typedef struct { float lo[3], hi[3]; u32 level; bool shown; Indices *of[SIZES + 1]; } Chunk;
#ifndef SCHED_IDLE
#define SCHED_IDLE 5                    // Linux; hidden without _GNU_SOURCE
#endif
// The models are made by a thread that only gets time nobody else wants; the piece is drawn whole until they are there.
typedef struct { float lo[3], hi[3]; u32 n[SIZES + 1], *index[SIZES + 1]; } Cut;      // index NULL: as the size before
typedef struct Job { struct Job *next; u32 *index, n, low, span, cuts; float *at; Cut *cut; int state; } Job;
enum { JOB_WAITS, JOB_DONE, JOB_DROPPED };
typedef struct Scenery { u32 n, base, at, loads, swap, size, frame, width, height; float eye[3]; Chunk *chunk; Job *job; } Scenery;
static Scenery no_scenery;
static struct { u32 pieces, chunks, from, to[SIZES]; double ms; } far_count;
static void job_free(Job *j) {
    for (u32 n = 0; n < j->cuts; n++) for (int l = 0; l <= SIZES; l++) free(j->cut[n].index[l]);
    free(j->cut); free(j->index); free(j->at); free(j);
}
static void scenery_free(struct Scenery *s) {
    if (s == &no_scenery) return;
    for (u32 n = 0; n < s->n; n++) for (int l = SIZES; l >= 0; l--) {
        Indices *i = s->chunk[n].of[l];
        if (l && i == s->chunk[n].of[l - 1]) continue;
        place_free(1, i->place); if (i->packed) packed_free(i->packed);
        free(i);
    }
    if (s->job && __atomic_exchange_n(&s->job->state, JOB_DROPPED, __ATOMIC_ACQ_REL) == JOB_DONE) job_free(s->job);   // else its thread does
    free(s->chunk); free(s);
}
static Indices *indices_of(const Indices *like, const u32 *index, u32 n) {
    bool wide = like->gl == GL_UNSIGNED_INT;
    Indices *i = lines(sizeof *i); *i = (Indices){.type = like->type, .gl = like->gl, .out = n, .low = ~0u, .simple = true};
    void *p = place_open(1, n * (wide ? 4 : 2), &i->place);
    for (u32 k = 0; k < n; k++) {
        u32 v = index[k]; if (wide) ((u32 *)p)[k] = v; else ((uint16_t *)p)[k] = (uint16_t)v;
        if (v < i->low) i->low = v;
        if (v > i->high) i->high = v;
    }
    place_close(1);
    return i;
}
static const float *sort_at; static int sort_axis;
static int by_place(const void *a, const void *b) {
    const u32 *x = a, *y = b; float p = 0, q = 0;
    for (int k = 0; k < 3; k++) { p += sort_at[x[k] * 3 + sort_axis]; q += sort_at[y[k] * 3 + sort_axis]; }
    return (p > q) - (p < q);
}
static void chunks_cut(Job *j, u32 *index, u32 n, const float *at, u32 *local) {
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (u32 k = 0; k < n; k++) for (int c = 0; c < 3; c++) { float x = at[index[k] * 3 + c]; if (x < lo[c]) lo[c] = x; if (x > hi[c]) hi[c] = x; }
    int axis = 0; for (int c = 1; c < 3; c++) if (hi[c] - lo[c] > hi[axis] - lo[axis]) axis = c;
    if (n / 6 > piece && hi[axis] - lo[axis] > 200) {
        sort_at = at; sort_axis = axis; qsort(index, n / 3, 12, by_place);
        u32 half = n / 6 * 3; chunks_cut(j, index, half, at, local); chunks_cut(j, index + half, n - half, at, local);
        return;
    }
    j->cut = realloc(j->cut, (j->cuts + 1) * sizeof *j->cut);
    Cut *c = &j->cut[j->cuts++]; *c = (Cut){0}; memcpy(c->lo, lo, 12); memcpy(c->hi, hi, 12);
    // The chunk's own vertices, for the simplifier.
    u32 *own = malloc(n * 4), *ids = malloc(n * 4), *out = malloc(n * 4), count_ = 0; float *where = malloc(n * 12);
    for (u32 k = 0; k < n; k++) { u32 v = index[k]; if (local[v] >= count_ || ids[local[v]] != v) { local[v] = count_; ids[count_] = v; memcpy(where + count_ * 3, at + v * 3, 12); count_++; } own[k] = local[v]; }
    for (u32 k = 0; k < n; k++) out[k] = index[k] + j->low;
    c->n[0] = n; c->index[0] = out;
    for (u32 l = 1, left = n; l <= SIZES; l++) {
        u32 this_one = simplify(own, left, where, count_, 0, level_error[l - 1], true);
        if (!this_one) break;                       // nothing would be left: as the size before from here on
        if (this_one <= left / 8 * 7) { c->n[l] = this_one; c->index[l] = malloc(this_one * 4); for (u32 k = 0; k < this_one; k++) c->index[l][k] = ids[own[k]] + j->low; }
        left = this_one;
    }
    free(own); free(ids); free(where);
}
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t job_there = PTHREAD_COND_INITIALIZER;
static Job *job_first, **job_last = &job_first;
static void *job_thread(void *unused) {
    (void)unused; const struct sched_param none = {0}; pthread_setschedparam(pthread_self(), SCHED_IDLE, &none);
    for (;;) {
        pthread_mutex_lock(&job_lock); while (!job_first) pthread_cond_wait(&job_there, &job_lock);
        Job *j = job_first; if (!(job_first = j->next)) job_last = &job_first;
        pthread_mutex_unlock(&job_lock);
        if (__atomic_load_n(&j->state, __ATOMIC_ACQUIRE) == JOB_WAITS) { u32 *local = calloc(j->span, 4); chunks_cut(j, j->index, j->n, j->at, local); free(local); }
        if (__atomic_exchange_n(&j->state, JOB_DONE, __ATOMIC_ACQ_REL) == JOB_DROPPED) job_free(j);
    }
    return NULL;
}
static void job_start(Job *j) {
    static bool runs; if (!runs) { pthread_t t; runs = !pthread_create(&t, NULL, job_thread, NULL); if (!runs) fprintf(stderr, "render: no thread for the scenery\n"); }
    pthread_mutex_lock(&job_lock); *job_last = j; job_last = &j->next; pthread_cond_signal(&job_there); pthread_mutex_unlock(&job_lock);
}
static void job_finish(Scenery *s, const Indices *like) {     // what it made, to where the GPU sees it
    Job *j = s->job; s->job = NULL; s->n = j->cuts; s->chunk = calloc(j->cuts, sizeof *s->chunk); far_count.pieces++;
    for (u32 n = 0; n < s->n; n++) {
        Chunk *c = &s->chunk[n]; const Cut *k = &j->cut[n]; c->shown = true; memcpy(c->lo, k->lo, 12); memcpy(c->hi, k->hi, 12); u32 left = 0;
        for (int l = 0; l <= SIZES; l++) {
            if (k->index[l]) left = k->n[l];
            c->of[l] = k->index[l] ? indices_of(like, k->index[l], left) : c->of[l - 1];
            if (l) far_count.to[l - 1] += left / 3; else far_count.from += left / 3;
        }
        far_count.chunks++;
    }
    job_free(j);
}
static int scenery_draw(const Combination *k, const Indices *of, u32 mode, u32 base, u32 instances) {
    if (far_pixels <= 0 || shapes_every || poly < 1 || mode != 4 || instances != 1 || of->type == ~0u || of->out < 96 || !view.t[8].image) return -1;
    Indices *i = (Indices *)of; Scenery *s = i->scenery;
    const bool decides = k->program->vertex.blocks == 2 && !(view.writes & 0xfd), wide_view = view.width * 9 == (u32)((float)view.height * 16 / tall + 0.5f);
    if (s == &no_scenery || (!s && !decides)) return -1;
    float e[14][4];
    if (decides) {
        // The camera: its view (rows 0-2), view and projection (3-6), and where it is (last of 11-13).
        const Buffer *b = &S.blocks[0][1];
        if (!b->at || b->size < sizeof e) return -1;
        memcpy(e, m + b->at, sizeof e);
        for (int r = 0; r < 3; r++) if (!(fabsf(e[r][0] * e[11][3] + e[r][1] * e[12][3] + e[r][2] * e[13][3] + e[r][3]) < 1)) return -1;
    }
    static u32 busy_frame; static double busy;        // reading and handing over cost the drawing thread, so a little a frame
    if (!s) {
        if (busy_frame != frame) { busy_frame = frame; busy = 0; }
        if (busy > 2) return -1;
        double began = clock_ms(); const Attribute *a; float *at = places_read(i, &k->layout, base, &a);
        if (!at) { i->scenery = &no_scenery; return -1; }
        const Buffer *g = &S.attributes[a->buffer]; const Vertices *v = vertices_get(g->at, g->size, a->swap, g->size);
        s = i->scenery = calloc(1, sizeof *s); *s = (Scenery){.base = base, .at = g->at, .size = g->size, .swap = a->swap, .loads = v->loads};
        bool wide = i->gl == GL_UNSIGNED_INT; const u8 *p = chunks[i->place.buffer].memory + i->place.offset;
        u32 n = i->out / 3 * 3, *index = malloc(n * 4);
        for (u32 q = 0; q < n; q++) index[q] = (wide ? ((const u32 *)p)[q] : ((const uint16_t *)p)[q]) - i->low;
        s->job = calloc(1, sizeof *s->job); *s->job = (Job){.index = index, .n = n, .low = i->low, .span = i->high - i->low + 1, .at = at}; job_start(s->job);
        busy += clock_ms() - began; far_count.ms += clock_ms() - began;
    }
    if (s->base != base) return -1;
    if (vertices_get(s->at, s->size, s->swap, s->size)->loads != s->loads) {    // other vertices by now
        scenery_free(s); i->scenery = i->loads++ > 4 ? &no_scenery : NULL;
        return -1;
    }
    if (s->job) {
        if (busy_frame != frame) { busy_frame = frame; busy = 0; }
        if (!decides || __atomic_load_n(&s->job->state, __ATOMIC_ACQUIRE) != JOB_DONE || busy > 2) return -1;
        double began = clock_ms(); job_finish(s, of); busy += clock_ms() - began; far_count.ms += clock_ms() - began;
    }
    const bool same = s->frame == frame && s->width == view.width && s->height == view.height;
    if (decides && wide_view) {
        const float eye[3] = {e[11][3], e[12][3], e[13][3]};
        if (same && memcmp(eye, s->eye, 12)) return -1;       // a second camera in one frame
        float scale = sqrtf(e[3][0] * e[3][0] + e[3][1] * e[3][1] + e[3][2] * e[3][2]) * (float)view.width / 2;
        for (u32 n = 0; n < s->n; n++) {
            Chunk *c = &s->chunk[n]; float d = 0;
            for (int x = 0; x < 3; x++) { float o = eye[x] < c->lo[x] ? c->lo[x] - eye[x] : eye[x] > c->hi[x] ? eye[x] - c->hi[x] : 0; d += o * o; }
            float units = far_pixels * sqrtf(d) / scale;
            for (c->level = 0; c->level < SIZES && units >= level_error[c->level]; c->level++) {}
        }
        s->frame = frame; s->width = view.width; s->height = view.height; memcpy(s->eye, eye, 12);
    } else if (!decides && !same) return -1;
    int parts = 0;
    for (u32 n = 0; n < s->n; n++) {
        Chunk *c = &s->chunk[n]; bool shown = c->shown;
        if (decides) {
            int out[5] = {0};
            for (int q = 0; q < 8; q++) {
                const float at[3] = {q & 1 ? c->hi[0] : c->lo[0], q & 2 ? c->hi[1] : c->lo[1], q & 4 ? c->hi[2] : c->lo[2]}; float x[4];
                for (int r = 0; r < 4; r++) x[r] = e[3 + r][0] * at[0] + e[3 + r][1] * at[1] + e[3 + r][2] * at[2] + e[3 + r][3];
                out[0] += x[0] > x[3]; out[1] += x[0] < -x[3]; out[2] += x[1] > x[3]; out[3] += x[1] < -x[3]; out[4] += x[3] <= 0;
            }
            shown = out[0] < 8 && out[1] < 8 && out[2] < 8 && out[3] < 8 && out[4] < 8;
            if (wide_view) c->shown = shown;
        }
        if (!shown) continue;
        draw_now(k, c->of[c->level], mode, base, 1); changed = 0; parts++;
    }
    return parts;
}

// --- the rest of a renderer ---

// Which size the scene's next picture has. DYNRES=0.7 (or 0.85) keeps it there;
// DYNRES=auto goes a step down once pictures keep the GPU busy nearly as long as
// one is on the screen, and up again once the bigger size would clearly fit too.
// Down is quick and up is slow, slower still if the last try didn't hold.
static bool steps_auto;
static u32 step_wanted, step_changes, step_pictures[STEPS]; static float step_load;   // the last three for the statistics
static float picture_ms;
static void step_choose(void) {
    static u32 since, patience = 60, tries; static float load;
    const bool full = frame < full_until;
    float ms; __atomic_load(&gpu_ms, &ms, __ATOMIC_RELAXED); step_load += ms;
    if (steps_auto) {
        float grows = step_wanted ? 0.4f + 0.6f * powf(step_size[step_wanted - 1] / step_size[step_wanted], 2) : 1;   // about 0.6 of the work is the scene's pixels
        load += fminf(ms - load, 10) / 8; since++;   // one slow picture, say of new shaders, is no reason
        const u32 was = step_wanted;
        if (full) { step_wanted = since = 0; }
        else if (load > 0.9f * picture_ms && step_wanted < STEPS - 1 && since >= 15) {
            step_wanted++; load /= 0.4f + 0.6f * powf(step_size[was] / step_size[was + 1], 2);
            patience = tries && since < 150 ? (patience < 480 ? patience * 2 : 480) : 60; tries = 0;
        } else if (step_wanted && load * grows < 0.78f * picture_ms && since >= patience) { step_wanted--; load *= grows; tries = 1; }
        if (step_wanted != was) { since = 0; step_changes++; }
    }
    step = full ? 0 : step_wanted; step_pictures[step]++;
}
// Compressed blocks the GPU made, to where the game reads them as a texture. Only
// while a course loads, so waiting for the GPU doesn't matter.
static void blocks_back(void) {
    static VkBuffer buffer; static u8 *memory; enum { ROOM = 1 << 20 };
    blocks_due = false;
    if (!buffer) buffer = buffer_make(ROOM, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SEEN, &memory);
    for (int k = 0; k < 1024; k++) for (Image *i = images[k]; i; i = i->next) for (; i->back; i->back &= i->back - 1) {
        const u32 l = (u32)__builtin_ctz(i->back), w = at_least(i->width >> l, 1), h = at_least(i->height >> l, 1), slice = w * h * 16, n = i->target == GL_TEXTURE_CUBE_MAP ? 6 : i->layers;
        if (slice * n > ROOM) { fprintf(stderr, "render: blocks of %ux%u stay on the GPU\n", w, h); continue; }
        clear_now(i); pass_end(); settle(true);
        VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, n}, .imageExtent = {w, h, 1}};
        vkCmdCopyImageToBuffer(turn->draws, i->name.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &c);
        barrier(turn->draws, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        flush();
        for (u32 z = 0; z < n; z++) if (!surface_tile(m, &i->s, l, z, memory + z * slice)) fprintf(stderr, "render: can't write back tile mode %u\n", i->s.tile);
        memory_written(i->s.image, i->bytes);
    }
}
static void vk_finish(void) { if (stepping) step_choose(); flush(); picture++; for (u32 i = 0; i < turns_used; i++) if (turns[i].sent) CHECK(vkWaitForFences(device, 1, &turns[i].fence, 1, ~0ull)); old_free(); }
// The same memory as a picture in plain rows, for the GPU to draw into (panel_draw). fd < 0: a test's, of its own. Null if its rows don't fit.
static u8 *panel_seen[2][PANEL_BUFFERS], *panel_made;       // TEST: what was copied, and drawn
static VkFormat panel_format;                  // what the first ones were made as; later ones are the same
static VkImage panel_image(int fd, uint64_t size, u32 types, bool plain) {   // plain: as image_plain
    const VkExternalMemoryImageCreateInfo e = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkFormat format = plain ? panel_format : tv_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; panel_format = format;
    const VkImageCreateInfo c = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, fd < 0 ? NULL : &e, .flags = plain ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0, .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {panel.p.width, panel.p.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_LINEAR, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    VkImage i; if (vkCreateImage(device, &c, NULL, &i)) return VK_NULL_HANDLE;
    const VkImageSubresource first = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}; VkSubresourceLayout l; vkGetImageSubresourceLayout(device, i, &first, &l);
    VkMemoryRequirements q; vkGetImageMemoryRequirements(device, i, &q);
    const int own = fd < 0 ? -1 : fcntl(fd, F_DUPFD_CLOEXEC, 0);        // the import takes it
    const VkImportMemoryFdInfoKHR in = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = own};
    VkDeviceMemory memory;
    if (l.offset || l.rowPitch != panel.p.pitch || (fd >= 0 && q.size > size) || !(q.memoryTypeBits & types)) { fprintf(stderr, "panel: rows of %u, not %u: copies\n", (u32)l.rowPitch, panel.p.pitch); if (own >= 0) close(own); vkDestroyImage(device, i, NULL); return VK_NULL_HANDLE; }
    const VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, fd < 0 ? NULL : &in, .allocationSize = fd < 0 ? q.size : size, .memoryTypeIndex = memory_type(q.memoryTypeBits & types, fd < 0 ? SEEN : 0)};
    if (vkAllocateMemory(device, &a, NULL, &memory)) { if (own >= 0) close(own); vkDestroyImage(device, i, NULL); return VK_NULL_HANDLE; }
    CHECK(vkBindImageMemory(device, i, memory, 0)); if (fd < 0) CHECK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&panel_made));
    made_memory = memory;
    return i;
}
#ifdef __ANDROID__
#include "panel_android.h"
#endif
// The screen's buffers as Vulkan's. Without a dma-buf they are our own memory, which panel_show copies.
static void panel_buffer(int i, bool plain) {
#ifdef __ANDROID__
    u8 *none; (void)plain; hardware_open(i); panel.buffers[i] = buffer_make(4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SEEN, &none); panel.memory[i][1] = made_memory; return;   // the buffer only says that it's made
#endif
    if (panel.p.fd[i] < 0) {
        if (!panel.p.turn && !getenv("PANEL_COPIES") && (panel.direct[i] = panel_image(-1, 0, ~0u, plain))) { panel.p.at[i] = panel_made; panel.memory[i][1] = made_memory; }
        else { panel.buffers[i] = buffer_make(panel.p.pitch * panel.p.height, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SEEN, &panel.p.at[i]); panel.memory[i][0] = made_memory; }
        return;
    }
    const VkExternalMemoryBufferCreateInfo e = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkBufferCreateInfo c = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &e, .size = (u64_t)panel.p.pitch * panel.p.height, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    CHECK(vkCreateBuffer(device, &c, NULL, &panel.buffers[i]));
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(device, panel.buffers[i], &r);
    VkMemoryFdPropertiesKHR f = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR}; CHECK(panel.fds(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, panel.p.fd[i], &f));
    const int at_first = fcntl(panel.p.fd[i], F_DUPFD_CLOEXEC, 0);   // the import takes the other
    const VkImportMemoryFdInfoKHR in = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = panel.p.fd[i]};
    const VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &in, .allocationSize = panel.p.size, .memoryTypeIndex = memory_type(r.memoryTypeBits & f.memoryTypeBits, 0)};
    CHECK(vkAllocateMemory(device, &a, NULL, &panel.memory[i][0])); CHECK(vkBindBufferMemory(device, panel.buffers[i], panel.memory[i][0], 0));
    made_memory = VK_NULL_HANDLE; panel.direct[i] = getenv("PANEL_COPIES") ? VK_NULL_HANDLE : panel_image(at_first, panel.p.size, f.memoryTypeBits, plain); close(at_first);
    panel.memory[i][1] = panel.direct[i] ? made_memory : VK_NULL_HANDLE;
}
static bool panel_start(PFN_vkGetMemoryFdPropertiesKHR fds) {
    panel.fds = fds;
#ifndef __ANDROID__
    if (!fds) return false;
#endif
    if (!panel_open(&panel.p)) return false;
    return panel.on = true;
}
// Draws one triangle over an area with f; at and by say where in the picture, t, its top left is, a step right and a step down.
static VkPipeline flat_make(VkPipelineLayout layout, VkShaderModule f, VkFormat format, bool over) {   // over: what is there, by alpha
    static VkShaderModule v;
    if (!v) v = module_make(flat_vertex, false, false);
    if (!v || !f) return VK_NULL_HANDLE;
    const VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = v, .pName = "main"}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = f, .pName = "main"}};
    const VkPipelineVertexInputStateCreateInfo vertex = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
    const VkPipelineMultisampleStateCreateInfo samples = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineColorBlendAttachmentState all = {.blendEnable = over, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .colorWriteMask = 15}; const VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &all};
    const VkDynamicState moving[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; const VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = moving};
    const VkPipelineRenderingCreateInfo into = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &format};
    const VkGraphicsPipelineCreateInfo c = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &into, .stageCount = 2, .pStages = stages, .pVertexInputState = &vertex, .pInputAssemblyState = &assembly, .pViewportState = &viewport, .pRasterizationState = &raster,
        .pMultisampleState = &samples, .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = layout};
    VkPipeline pipeline; CHECK(vkCreateGraphicsPipelines(device, pipeline_cache, 1, &c, NULL, &pipeline));
    return pipeline;
}
// Where that is on the panel for a part x, y, w, h of a picture of wide by tall, as the player sees it, and the part's place there.
static const float *panel_way(u32 x, u32 y, u32 w, u32 h, u32 wide, u32 tall, VkRect2D *to) {
    static const float ways[4][8] = {{0, 0, 0, 0, 1, 0, 0, 1}, {0, 1, 0, 0, 0, -1, 1, 0}, {1, 1, 0, 0, -1, 0, 0, -1}, {1, 0, 0, 0, 0, 1, -1, 0}};
    const u32 way = panel.p.turn;
    *to = way == 0 ? (VkRect2D){{(int32_t)x, (int32_t)y}, {w, h}} : way == 1 ? (VkRect2D){{(int32_t)(tall - y - h), (int32_t)x}, {h, w}} : way == 2 ? (VkRect2D){{(int32_t)(wide - x - w), (int32_t)(tall - y - h)}, {w, h}} : (VkRect2D){{(int32_t)y, (int32_t)(wide - x - w)}, {h, w}};
    return ways[way];
}
// --- pictures in between ---

// INTERPOLATE=1: when the game's pictures are two to four steps apart, one is made for each step between, as in
// Pocket Native (between.rs): blocks of 16 pixels are looked for in both pictures, a quarter their size, and what
// moved is drawn part of the way. Where no movement explains a pixel it's a mix of the two. It goes with the
// newer picture's commands, and the presenter shows it before that one (made_show).
static struct {
    bool wanted, on, bad, kept; u32 newer, makes, last; uint8_t made[LONGEST - 1];   // kept: the picture before this one is there; last: its number at the panel, plus one
    Image pictures[2], lumas[2], motion, checked;   // the last two pictures, their brightness, the blocks' movement
    VkDescriptorSetLayout set; VkPipelineLayout layout; VkSampler samplers[2]; VkBuffer corners; VkDescriptorSet of[TURNS][BETWEENS]; VkPipeline pipelines[BETWEENS]; VkFormat format;
    bool open[PANEL_ALL]; u32 used[PANEL_ALL];     // buffers for them; used: the picture they were made with
} between;
// The picture in the middle of the screen, as wide as fits, black around it.
static struct { const u32 *pixels; u32 width, height; bool fresh; Image image; } in_corner[2];   // the bottom right and left
static Image menu;
static Image *own_picture(Image *i, const u32 *pixels, u32 width, u32 height) {
    const GLenum format = tv_srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8;
    if (i->width != width || i->height != height || i->internal != format) {
        if (i->width) image_destroy(i);
        *i = (Image){.s = screen->s, .layers = 1, .target = GL_TEXTURE_2D, .internal = format, .width = width, .height = height, .select = ~0u, .first = ~0u, .count = ~0u, .drawn = true};
        image_create(i, 1);
    }
    image_upload(i, 0, 0, width, height, width * height * 4, (const u8 *)pixels);
    return i;
}
static void panel_part(const Image *from, VkImage to, u32 x, u32 y, u32 w, u32 h) {
    const VkImageSubresourceLayers all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const VkImageBlit c = {all, {{0, 0, 0}, {(int32_t)from->width, (int32_t)from->height, 1}}, all, {{(int32_t)x, (int32_t)y, 0}, {(int32_t)(x + w), (int32_t)(y + h), 1}}};
    vkCmdBlitImage(turn->draws, from->name.image, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &c, VK_FILTER_NEAREST); copied();
}
// Drawn straight into the screen's memory. Copies are compute jobs to PanVK: they wait for all pixels, and the next
// picture's vertices for them, which cost 1.4 ms a picture and 7 ms of lag. A blit is a draw there, so waiting as for one is enough.
static void between_blend(VkImageView to, u32 x, u32 y, u32 wide, u32 tall, float along);
static VkImageView panel_views[PANEL_ALL], corner_views[PANEL_ALL];   // of the made ones, to draw to; and of any with something in a corner
static u32 panel_unused = ~0u, panel_bars;     // buffers never drawn to or with something in their bars, a bit each; and the same for copies
static void panel_black(u32 buffer) {          // the first time
    const VkImage to = panel.direct[buffer];
    if (panel_unused >> buffer & 1) {
        panel_unused &= ~(1u << buffer);
        const VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = to, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(turn->draws, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        const VkClearColorValue black = {{0, 0, 0, 1}}; vkCmdClearColorImage(turn->draws, to, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &b.subresourceRange); copied(); settle(true);
    }
}
static bool corners_any(void);
static void corners_lay(VkImageView onto, VkFormat format, VkExtent2D whole, u32 x, u32 y, u32 wide, u32 tall);
static void panel_draw(u32 buffer, float along) {   // along: 0, or how far from the last picture to this one
    const VkImage to = panel.direct[buffer];
    const u32 w = panel.p.width, h = panel.p.height, high = w * screen->height / screen->width, tall = high < h ? high : h, wide = high < h ? w : h * screen->width / screen->height, x = (w - wide) / 2, y = (h - tall) / 2;
    static u32 was_wide, was_tall;
    if (was_wide != wide || was_tall != tall) { was_wide = wide; was_tall = tall; panel_unused = ~0u; }
    clear_now(screen); pass_end(); settle(false);
    panel_black(buffer);
    if (along > 0) between_blend(panel_views[buffer], x, y, wide, tall, along); else panel_part(screen, to, x, y, wide, tall);
    if (corners_any()) {
        if (!corner_views[buffer]) { const VkImageViewCreateInfo c = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = to, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = panel_format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}}; CHECK(vkCreateImageView(device, &c, NULL, &corner_views[buffer])); }
        corners_lay(corner_views[buffer], panel_format, (VkExtent2D){w, h}, x, y, wide, tall);
    }
    barrier(turn->draws, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
}
// For a panel mounted on its side or upside down: a blit can't turn a picture, so it is drawn into the one that is
// copied over. And for the corners (slot 1 and 2) on any. x, y, w and h: where, as the player sees it, on a picture of wide by tall.
static void panel_lay(const Image *from, u32 slot, VkImageView onto, VkFormat format, VkExtent2D whole, u32 x, u32 y, u32 w, u32 h, u32 wide, u32 tall) {
    static VkDescriptorSetLayout set; static VkPipelineLayout layout; static VkPipeline pipelines[2]; static VkSampler samplers[2]; static VkBuffer corners;
    static VkDescriptorSet of[TURNS][3]; static VkFormat made[2]; static bool bad; const bool over = slot;
    if (bad) return;
    if (!set) {
        const VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        const VkDescriptorSetLayoutCreateInfo sc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b}; CHECK(vkCreateDescriptorSetLayout(device, &sc, NULL, &set));
        const VkPushConstantRange range = {VK_SHADER_STAGE_VERTEX_BIT, 0, 32};
        const VkPipelineLayoutCreateInfo lc = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set, .pushConstantRangeCount = 1, .pPushConstantRanges = &range}; CHECK(vkCreatePipelineLayout(device, &lc, NULL, &layout));
        for (int i = 0; i < 2; i++) { const VkFilter how = i ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; const VkSamplerCreateInfo c = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .magFilter = how, .minFilter = how}; CHECK(vkCreateSampler(device, &c, NULL, &samplers[i])); }
        VkDescriptorPool pool; for (int i = 0; i < TURNS; i++) for (int k = 0; k < 3; k++) of[i][k] = set_make(set, &pool);
        u8 *at; corners = buffer_make(8, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, SEEN, &at); memcpy(at, (uint16_t[]){0, 1, 2}, 6);
    }
    if (made[over] != format) {                      // the first picture may come before the game says which kind the screen's is
        static VkShaderModule f; if (!f) f = module_make(flat_as_is, true, false);
        if (!(pipelines[over] = flat_make(layout, f, format, over))) { bad = true; fprintf(stderr, "panel: the picture can't be turned without glslangValidator\n"); return; }
        made[over] = format;
    }
    const VkDescriptorSet mine = of[turn - turns][slot];   // the GPU is done with this turn's
    const VkDescriptorImageInfo info = {samplers[over], view_get(&((Image *)from)->name, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1, AS_IS, VK_IMAGE_ASPECT_COLOR_BIT)->view, VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = mine, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &info}; vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    VkRect2D to; const float *way = panel_way(x, y, w, h, wide, tall, &to);
    const VkViewport area = {(float)to.offset.x, (float)to.offset.y, (float)to.extent.width, (float)to.extent.height, 0, 1};
    clear_now((Image *)from); pass_end(); settle(false);
    const VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = onto, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = slot ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    const VkRenderingInfo r = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, whole}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
    vkCmdBeginRendering(turn->draws, &r); vkCmdBindPipeline(turn->draws, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[over]); vkCmdSetViewport(turn->draws, 0, 1, &area); vkCmdSetScissor(turn->draws, 0, 1, &to);
    vkCmdBindDescriptorSets(turn->draws, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &mine, 0, NULL); vkCmdPushConstants(turn->draws, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, way);
    vkCmdBindIndexBuffer(turn->draws, corners, 0, VK_INDEX_TYPE_UINT16); vkCmdDrawIndexed(turn->draws, 3, 1, 0, 0, 0); vkCmdEndRendering(turn->draws);
    unseen = unseen_by_vertices = true; memset(&bound, 0, sizeof bound); changed = ALL;
    settle(true);
}
#define PANEL_IMAGE view_get(&panel.image.name, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1, AS_IS, VK_IMAGE_ASPECT_COLOR_BIT)->view, panel.image.name.format, (VkExtent2D){panel.image.width, panel.image.height}
static bool corners_any(void) { return (in_corner[0].pixels || in_corner[1].pixels) && screen != &menu; }
static void corners_lay(VkImageView onto, VkFormat format, VkExtent2D whole, u32 x, u32 y, u32 wide, u32 tall) {
    const bool side = panel.p.turn & 1; const float s = fminf((float)(side ? panel.p.height : panel.p.width) / 640, (float)(side ? panel.p.width : panel.p.height) / 480);
    for (u32 i = 0; i < 2; i++) if (in_corner[i].pixels) {
        const u32 w = (u32)((float)in_corner[i].width * s + 0.5f), h = (u32)((float)in_corner[i].height * s + 0.5f), off = (u32)(8 * s + 0.5f);
        if (w + off > wide || h + off > tall) continue;
        if (in_corner[i].fresh) {
            u32 *p = (u32 *)(uintptr_t)in_corner[i].pixels;   // light is mixed there, not the values: as dark as if they were
            if (tv_srgb) for (u32 k = 0; k < in_corner[i].width * in_corner[i].height; k++) p[k] = (p[k] & 0xffffff) | (u32)(255.5f - 255 * powf(1 - (float)(p[k] >> 24) / 255, 2.2f)) << 24;
            own_picture(&in_corner[i].image, p, in_corner[i].width, in_corner[i].height); in_corner[i].fresh = false; settle(true);
        }
        panel_lay(&in_corner[i].image, i + 1, onto, format, whole, i ? x + off : x + wide - w - off, y + tall - h - off, w, h, wide, tall);
    }
}
static bool panel_twice;                       // TEST
static void panel_copy(u32 buffer, float along) {
    if (panel.direct[buffer] && !panel_twice && !panel.p.turn) { panel_draw(buffer, along); return; }
    const bool side = panel.p.turn & 1;
    const u32 w = side ? panel.p.height : panel.p.width, h = side ? panel.p.width : panel.p.height, high = w * screen->height / screen->width, tall = high < h ? high : h, wide = high < h ? w : h * screen->width / screen->height, across = side ? tall : wide, down = side ? wide : tall;
    static bool plain;
    if (panel.image.width && (panel.image.width != across || panel.image.height != down || plain != between.on)) { image_destroy(&panel.image); panel.image.width = 0; panel_bars = ~0u; }
    if (!panel.image.width) { panel.image = (Image){.s = screen->s, .width = across, .height = down, .layers = 1, .target = GL_TEXTURE_2D, .internal = tv_srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, .drawn = true}; image_plain = plain = between.on; image_create(&panel.image, 1); image_plain = false; }
    if (along > 0) { between_blend(view_plain(&panel.image.name), 0, 0, wide, tall, along); settle(true); }
    else if (panel.p.turn) panel_lay(screen, 0, PANEL_IMAGE, 0, 0, wide, tall, wide, tall); else { image_copy(screen, 0, 0, &panel.image, 0, 0); settle(true); }
    if (corners_any()) corners_lay(PANEL_IMAGE, 0, 0, wide, tall);
#ifdef __ANDROID__
    hardware_copy(buffer, &panel.image); return;
#endif
    if (panel_bars >> buffer & 1) {
        panel_bars &= ~(1u << buffer);
        vkCmdFillBuffer(turn->draws, panel.buffers[buffer], 0, VK_WHOLE_SIZE, 0);
        barrier(turn->draws, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    }
    const VkBufferImageCopy c = {.bufferOffset = (panel.p.height - panel.image.height) / 2 * panel.p.pitch + (panel.p.width - panel.image.width) / 2 * 4, .bufferRowLength = panel.p.pitch / 4, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {panel.image.width, panel.image.height, 1}};
    vkCmdCopyImageToBuffer(turn->draws, panel.image.name.image, VK_IMAGE_LAYOUT_GENERAL, panel.buffers[buffer], 1, &c);
    barrier(turn->draws, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT);
}
static u32 step_refreshes(void) {              // how many a step of the game is, or 0
#ifdef __ANDROID__
    const double hertz = panel_rate();
#else
    const double hertz = panel.p.hertz;
#endif
    const u32 n = (u32)(hertz / 60 + 0.5); return n >= 1 && n <= 2 && fabs(hertz - 60 * n) <= 3 * n ? n : 0;
}
static bool between_ready(void) {              // what draws them; the shaders also without a panel, so that tools/shaders.py meets them
    static VkShaderModule f[BETWEENS];
    for (int i = 0; i < BETWEENS; i++) if (!f[i] && !(f[i] = module_make(between_text[i], true, false))) { fprintf(stderr, "panel: no pictures in between without glslangValidator\n"); return false; }
    if (!panel.on) { fprintf(stderr, "panel: pictures in between need the handheld's own screen\n"); return false; }
    if (!step_refreshes()) { fprintf(stderr, "panel: no pictures in between, the screen isn't at 60 or 120 Hz\n"); return false; }
    if (!between.set) {
        VkDescriptorSetLayoutBinding b[3]; for (u32 i = 0; i < 3; i++) b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        const VkDescriptorSetLayoutCreateInfo sc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = b}; CHECK(vkCreateDescriptorSetLayout(device, &sc, NULL, &between.set));
        const VkPushConstantRange range = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 36};
        const VkPipelineLayoutCreateInfo lc = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &between.set, .pushConstantRangeCount = 1, .pPushConstantRanges = &range}; CHECK(vkCreatePipelineLayout(device, &lc, NULL, &between.layout));
        for (int i = 0; i < 2; i++) { const VkFilter how = i ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; const VkSamplerCreateInfo c = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = how, .minFilter = how, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE}; CHECK(vkCreateSampler(device, &c, NULL, &between.samplers[i])); }
        VkDescriptorPool pool; for (int i = 0; i < TURNS; i++) for (int k = 0; k < BETWEENS; k++) between.of[i][k] = set_make(between.set, &pool);
        u8 *at; between.corners = buffer_make(8, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, SEEN, &at); memcpy(at, (uint16_t[]){0, 1, 2}, 6);
    }
    if (!between.format) between.format = panel.direct[0] && !panel.p.turn ? panel_format : tv_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    for (int i = 0; i < BETWEENS; i++) if (!between.pipelines[i] && !(between.pipelines[i] = flat_make(between.layout, f[i], i == KEEPS ? between.format : i == LIGHT ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8B8A8_UNORM, false))) return false;
    return true;
}
// from: what it reads, none if that was said for this picture already.
static void between_draw(int what, VkImageView to, const VkRect2D *area, const float way[8], float along, u32 n, const VkImageView *from) {
    const VkDescriptorSet mine = between.of[turn - turns][what];   // the GPU is done with this turn's
    VkDescriptorImageInfo info[3]; for (u32 i = 0; i < n; i++) info[i] = (VkDescriptorImageInfo){between.samplers[what != KEEPS], from[i], VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = mine, .descriptorCount = n, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = info}; if (n) vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    float push[9]; memcpy(push, way, 32); push[8] = along;
    const VkViewport port = {(float)area->offset.x, (float)area->offset.y, (float)area->extent.width, (float)area->extent.height, 0, 1};
    pass_end(); settle(false);
    const VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = to, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    const VkRenderingInfo r = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = *area, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
    vkCmdBeginRendering(turn->draws, &r); vkCmdBindPipeline(turn->draws, VK_PIPELINE_BIND_POINT_GRAPHICS, between.pipelines[what]); vkCmdSetViewport(turn->draws, 0, 1, &port); vkCmdSetScissor(turn->draws, 0, 1, area);
    vkCmdBindDescriptorSets(turn->draws, VK_PIPELINE_BIND_POINT_GRAPHICS, between.layout, 0, 1, &mine, 0, NULL); vkCmdPushConstants(turn->draws, between.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 36, push);
    vkCmdBindIndexBuffer(turn->draws, between.corners, 0, VK_INDEX_TYPE_UINT16); vkCmdDrawIndexed(turn->draws, 3, 1, 0, 0, 0); vkCmdEndRendering(turn->draws);
    unseen = unseen_by_vertices = true; memset(&bound, 0, sizeof bound); changed = ALL;
}
static void between_blend(VkImageView to, u32 x, u32 y, u32 wide, u32 tall, float along) {
    const VkImageView from[3] = {view_plain(&between.pictures[!between.newer].name), view_plain(&between.pictures[between.newer].name), view_plain(&between.checked.name)};
    VkRect2D area; const float *way = panel_way(x, y, wide, tall, wide, tall, &area);
    between_draw(MIXES, to, &area, way, along, between.makes ? 0 : 3, from);
}
static void between_image(Image *i, bool plain, GLenum internal, u32 width, u32 height) {
    image_destroy(i); *i = (Image){.s = screen->s, .layers = 1, .target = GL_TEXTURE_2D, .internal = internal, .width = width, .height = height, .drawn = true};
    image_plain = plain; image_create(i, 1); image_plain = false;
}
static void between_end(void) {                // gives everything back, once nothing of it can be on the screen or its way there
    Image *const all[] = {&between.pictures[0], &between.pictures[1], &between.lumas[0], &between.lumas[1], &between.motion, &between.checked};
    for (int i = 0; i < 6; i++) { image_destroy(all[i]); *all[i] = (Image){0}; }
    for (int i = PANEL_BUFFERS; i < BOTTOM_FIRST; i++) if (between.open[i]) {
        if (panel.direct[i]) { vkDestroyImageView(device, panel_views[i], NULL); vkDestroyImageView(device, corner_views[i], NULL); corner_views[i] = VK_NULL_HANDLE; vkDestroyImage(device, panel.direct[i], NULL); vkFreeMemory(device, panel.memory[i][1], NULL); }
        vkDestroyBuffer(device, panel.buffers[i], NULL); vkFreeMemory(device, panel.memory[i][0], NULL); panel.buffers[i] = VK_NULL_HANDLE; panel.memory[i][0] = VK_NULL_HANDLE; panel_buffer_close(i);
#ifdef __ANDROID__
        hardware_close(i); vkFreeMemory(device, panel.memory[i][1], NULL);
#endif
        between.open[i] = false; panel_unused |= 1u << i; panel_bars |= 1u << i;
    }
    between.on = false;
}
// A buffer nobody needs any more: the last three pictures' may be drawn to, wait or be up. They are made as they are needed, four at a cap of 30.
static int between_buffer(void) {
    int none = 0;
    for (int i = PANEL_BUFFERS; i < BOTTOM_FIRST; i++) { if (!between.open[i]) { if (!none) none = i; } else if (panel.given + 1 - between.used[i] > turns_used + 1) { between.used[i] = panel.given + 1; return i; } }
    if (!none) return 0;
    if (!panel_buffer_open(&panel.p, none)) { between.bad = true; return 0; }
    panel_buffer(none, true); if (panel.direct[none]) panel_views[none] = plain_make(panel.direct[none]);
    between.open[none] = true; between.used[none] = panel.given + 1;
    return none;
}
// After this picture was drawn to the panel's buffer.
static void between_make(bool shows) {
    between.makes = 0;
    if (between.wanted && !between.on && !between.bad) {
        if (!between_ready()) between.bad = true; else { between.on = true; between.kept = false; }
        between.last = panel.given; if (between.on) return;   // the copies' picture is made anew first
    }
    if (!between.on || !shows) return;
    if (!between.wanted || between.bad) { between.kept = false; if (panel.given - between.last > TURNS + 1) between_end(); return; }
    const u32 steps = (u32)lag_now[LAG_STEPS]; const bool side = panel.p.turn & 1; between.last = panel.given;
    if (screen == &menu) { between.kept = false; return; }
    const u32 w = side ? panel.p.height : panel.p.width, h = side ? panel.p.width : panel.p.height, high = w * screen->height / screen->width, tall = high < h ? high : h, wide = high < h ? w : h * screen->width / screen->height;   // as panel_copy
    if (between.pictures[0].width != wide || between.pictures[0].height != tall) {
        for (int i = 0; i < 2; i++) { between_image(&between.pictures[i], true, between.format == VK_FORMAT_R8G8B8A8_SRGB ? GL_SRGB8_ALPHA8 : GL_RGBA8, wide, tall); between_image(&between.lumas[i], false, GL_R8, wide / 4, tall / 4); }
        between_image(&between.motion, false, GL_RGBA8, (wide + 15) / 16, (tall + 15) / 16); between_image(&between.checked, false, GL_RGBA8, (wide + 15) / 16, (tall + 15) / 16);
        between.kept = false;
    }
    static const float whole[8] = {0, 0, 0, 0, 1, 0, 0, 1};
    #define SEEN_AS(i) view_get(&(i).name, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1, AS_IS, VK_IMAGE_ASPECT_COLOR_BIT)->view
    #define ALL_OF(i) &(VkRect2D){{0, 0}, {(i).width, (i).height}}
    const u32 this_one = between.newer = !between.newer;
    between_draw(KEEPS, SEEN_AS(between.pictures[this_one]), ALL_OF(between.pictures[this_one]), whole, 0, 1, &(VkImageView){SEEN_AS(*screen)});
    between_draw(LIGHT, SEEN_AS(between.lumas[this_one]), ALL_OF(between.lumas[this_one]), whole, 0, 1, &(VkImageView){view_plain(&between.pictures[this_one].name)});
    const bool kept = between.kept; between.kept = true;
    const u32 parts = steps * step_refreshes();
    if (!kept || parts < 2 || parts > LONGEST) return;
    int buffers[LONGEST - 1]; for (u32 k = 0; k < parts - 1; k++) if (!(buffers[k] = between_buffer())) return;
    between_draw(MOVES, SEEN_AS(between.motion), ALL_OF(between.motion), whole, 0, 2, (VkImageView[]){SEEN_AS(between.lumas[!this_one]), SEEN_AS(between.lumas[this_one])});
    between_draw(CUTS, SEEN_AS(between.checked), ALL_OF(between.checked), whole, 0, 1, &(VkImageView){SEEN_AS(between.motion)});
    for (u32 k = 0; k < parts - 1; k++) { panel_copy((u32)buffers[k], (float)(k + 1) / (float)parts); between.made[between.makes++] = (uint8_t)buffers[k]; }
    #undef SEEN_AS
    #undef ALL_OF
}
// --- pictures put away ---

static u32 texel_bytes(GLenum f) {
    switch (f) {
    case GL_R8: case GL_R8_SNORM: return 1;
    case GL_RG8: case GL_RG8_SNORM: case GL_RGB565: case GL_RGB5_A1: case GL_RGBA4: case GL_R16F: case GL_DEPTH_COMPONENT16: return 2;
    case GL_RGBA16F: case GL_RG32F: return 8; case GL_RGBA32F: case GL_RGBA32UI: return 16;
    }
    return 4;
}

// Where memory is short, pictures that were drawn but not used for ten seconds are packed
// into the program's own memory, a little a frame, and come back when they're wanted.
typedef struct { u32 level, z, y; } Cursor;
enum { PARK = 512 << 10, PARK_PIECES = 64 };
static struct { Image *i; Cursor at; VkBuffer buffer; u8 *seen, *data; u32 used, sent, size, bytes, next; } park;
static u32 parked_images; static u64_t parked_bytes, parked_from;
// The next copies of an image, tight, as many as fit; false when there is nothing left.
static u32 park_pieces(const Image *i, Cursor *at, VkBufferImageCopy *c, u32 *bytes) {
    u32 n = 0, levels = levels_of(&i->s); while (levels > 1 && !((i->width > i->height ? i->width : i->height) >> (levels - 1))) levels--;
    const bool volume = i->target == GL_TEXTURE_3D; const u32 texel = texel_bytes(i->internal);
    for (*bytes = 0; at->level < levels && n < PARK_PIECES;) {
        const u32 w = at_least(i->width >> at->level, 1), h = at_least(i->height >> at->level, 1), slices = volume ? at_least(i->layers >> at->level, 1) : i->target == GL_TEXTURE_CUBE_MAP ? 6 : i->target == GL_TEXTURE_2D ? 1 : i->layers;
        u32 rows = (PARK - *bytes) / (w * texel); if (rows > h - at->y) rows = h - at->y;
        if (!rows) break;
        c[n++] = (VkBufferImageCopy){.bufferOffset = *bytes, .imageSubresource = {is_depth(&i->s) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, at->level, volume ? 0 : at->z, 1}, .imageOffset = {0, (int32_t)at->y, volume ? (int32_t)at->z : 0}, .imageExtent = {w, rows, 1}};
        *bytes = (*bytes + w * rows * texel + 15) & ~15u;
        if ((at->y += rows) == h) { at->y = 0; if (++at->z == slices) { at->z = 0; at->level++; } }
    }
    return n;
}
static void image_wanted(Image *i) {           // of guest_gpu.h
    if (park.i == i) { free(park.data); park.data = NULL; park.i = NULL; }
    if (!i->parked) return;
    u8 *data = i->parked, *p = data; i->parked = NULL; parked_images--; parked_bytes -= i->parked_size; parked_from -= i->parked_of;
    u32 levels = levels_of(&i->s); while (levels > 1 && !((i->width > i->height ? i->width : i->height) >> (levels - 1))) levels--;
    image_create(i, levels);
    u8 *seen, *plain = malloc(PARK); VkBuffer b = buffer_make(i->parked_of, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SEEN, &seen);
    Old *o = malloc(sizeof *o); *o = (Old){.next = old_images, .since = frame, .buffer = b, .memory = made_memory}; old_images = o;
    VkBufferImageCopy c[PARK_PIECES]; Cursor at = {0}; u32 bytes, from = 0;
    for (u32 n; (n = park_pieces(i, &at, c, &bytes)); from += bytes) {
        for (u32 k = 0; k < bytes; k += UNIT) { u32 size; memcpy(&size, p, 4); if (!lz_unpack(p + 4, size, plain + k, bytes - k < UNIT ? bytes - k : UNIT)) { fprintf(stderr, "render: a packed picture is damaged\n"); exit(1); } p += 4 + size; }
        memcpy(seen + from, plain, bytes);
        for (u32 k = 0; k < n; k++) { c[k].bufferOffset += from; vkCmdCopyBufferToImage(loads(), b, i->name.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c[k]); }   // the player knows single ones
    }
    free(plain); free(data); epoch++;
}
static void image_gone(Image *i) {             // of guest_gpu.h
    if (park.i == i) { free(park.data); park.data = NULL; park.i = NULL; }
    if (i->parked) { free(i->parked); i->parked = NULL; parked_images--; parked_bytes -= i->parked_size; parked_from -= i->parked_of; }
}
static void park_step(void) {
    static u8 plain[PARK], out[UNIT + UNIT / 255 + 32];
    if (!park.i) {
        if (frame < park.next) return;         // nothing there the last time
        for (int k = 0; k < 1024; k++) for (Image *i = images[k]; i; i = i->next)   // the biggest first
            if (i->drawn && !i->parked && !i->missing && !i->sizes && !i->tv && !i->back && i != screen && i != shot.of && i->name.image && frame - i->used > 120 && frame - i->found > 120 && (!park.i || i->bytes > park.i->bytes)) park.i = i;
        if (!park.i) park.next = frame + 30;
        if (!park.i) return;
        if (!park.buffer) park.buffer = buffer_make(PARK, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SEEN, &park.seen);
        park.at = (Cursor){0}; park.used = park.size = park.bytes = 0; clear_now(park.i);
    } else {
        if (frame - park.sent <= TURNS) return;
        memcpy(plain, park.seen, park.used);
        for (u32 k = 0; k < park.used; k += UNIT) {
            const u32 size = lz_pack(plain + k, park.used - k < UNIT ? park.used - k : UNIT, out); u8 *more = realloc(park.data, park.size + 4 + size);
            if (!more) { free(park.data); park.data = NULL; park.i = NULL; return; }
            park.data = more; memcpy(more + park.size, &size, 4); memcpy(more + park.size + 4, out, size); park.size += 4 + size;
        }
        park.bytes += park.used;
    }
    VkBufferImageCopy c[PARK_PIECES]; const u32 n = park_pieces(park.i, &park.at, c, &park.used);
    if (!n) {
        Image *i = park.i;
        image_destroy(i); memset(&i->name, 0, sizeof i->name); epoch++;
        i->parked = park.data; i->parked_size = park.size; i->parked_of = park.bytes; parked_images++; parked_bytes += park.size; parked_from += park.bytes;
        park.data = NULL; park.i = NULL;
        return;
    }
    settle(true);
    for (u32 k = 0; k < n; k++) vkCmdCopyImageToBuffer(turn->draws, park.i->name.image, VK_IMAGE_LAYOUT_GENERAL, park.buffer, 1, &c[k]);
    barrier(turn->draws, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    park.sent = frame;
}
// The GamePad's picture for the lower screen, or -1: there is no new one.
#ifdef __ANDROID__
#define LOWER_CAN true
#define LOWER_MADE(i) hardware[i]
#else
#define LOWER_CAN panel.direct[0]
#define LOWER_MADE(i) panel.direct[i]
#endif
static u8 *bottom_seen[BOTTOM_BUFFERS];        // TEST: without a screen
static int bottom_draw(void) {
    static u32 next; static int ready;         // -1: there's no such screen
    if (!bottom_every || !bottom_fresh || ready < 0) return -1;
    bottom_fresh = false;
    if (!ready) {
        ready = panel.on ? LOWER_CAN && !panel.p.turn && panel_second() ? 1 : -1 : panel.p.width ? 1 : -1;
        for (int i = BOTTOM_FIRST; i < PANEL_ALL && ready > 0; i++) {
            if (!panel.on) { panel.direct[i] = panel_image(-1, 0, ~0u, false); bottom_seen[i - BOTTOM_FIRST] = panel_made; }
            else if (panel_buffer_open(&panel.p, i)) panel_buffer(i, false);
            if (!LOWER_MADE(i)) ready = -1;
        }
        fprintf(stderr, "lower screen: %s\n", ready > 0 ? "on" : "none"); if (ready < 0) { bottom_every = 0; return -1; }
    }
    const u32 buffer = BOTTOM_FIRST + next++ % BOTTOM_BUFFERS, w = panel.p.width, tall = setting_on("STRETCH") ? panel.p.height : w * bottom->height / bottom->width, y = (panel.p.height - tall) / 2;
    // The menus draw their 16:9 in the middle of a view as tall as the TV's: only that part is shown.
    const u32 empty = bottom_menu && screen ? bottom->height * (screen->height * 16 - screen->width * 9) / (screen->height * 32) : 0;
    clear_now(bottom); pass_end(); settle(false);
#ifdef __ANDROID__                             // by way of a picture of our own, as the upper screen's
    static Image lower;
    if (!lower.width) { lower = (Image){.s = bottom->s, .width = w, .height = tall, .layers = 1, .target = GL_TEXTURE_2D, .internal = tv_srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, .drawn = true}; image_create(&lower, 1); }
    const VkImage to = lower.name.image; const u32 top = 0;
#else
    panel_black(buffer);
    const VkImage to = panel.direct[buffer]; const u32 top = y;
#endif
    const VkImageSubresourceLayers all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const VkImageBlit c = {all, {{0, (int32_t)empty, 0}, {(int32_t)bottom->width, (int32_t)(bottom->height - empty), 1}}, all, {{0, (int32_t)top, 0}, {(int32_t)w, (int32_t)(top + tall), 1}}};
    vkCmdBlitImage(turn->draws, bottom->name.image, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &c, VK_FILTER_LINEAR); copied();
#ifdef __ANDROID__
    (void)y; settle(true); hardware_copy(buffer, &lower);
#endif
    barrier(turn->draws, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
    static int every = -1; if (every < 0) every = getenv("BOTTOM_SHOT") ? 40 : 0;   // TEST
    if (every && !panel.on && next % (u32)every == 0) {
        vk_finish(); char path[256]; snprintf(path, sizeof path, "%s-%u.ppm", getenv("BOTTOM_SHOT"), next); FILE *f = fopen(path, "wb");
        if (f) { fprintf(f, "P6 %u %u 255\n", w, panel.p.height); for (u32 k = 0; k < w * panel.p.height; k++) fwrite(bottom_seen[buffer - BOTTOM_FIRST] + 4 * k, 1, 3, f); fclose(f); }
    }
    return (int)buffer;
}
static void vk_show(int width, int height) {
    (void)width; (void)height;
    if (blocks_due) blocks_back();
    if (pager_on) { pass_end(); park_step(); }
    bool shows = panel.on && screen;
    // Only now has the game said how its numbers are meant: it sets one format as it starts, and soon after another.
    if (shows && !panel.buffers[0] && !panel.direct[0]) for (int i = 0; i < PANEL_BUFFERS; i++) panel_buffer(i, false);
    static int like = -1; if (like < 0) like = getenv("PANEL_LIKE") && !panel.on ? atoi(getenv("PANEL_LIKE")) : 0;   // TEST: the copies for the RG DS's screen, to buffers nobody shows
    if (like && screen) {
        if (!panel.buffers[0]) {
            panel.p.width = 640; panel.p.height = 480; panel.p.pitch = 2560;
            for (int i = 0; i < PANEL_BUFFERS; i++) { panel.buffers[i] = buffer_make(2560 * 480, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SEEN, &panel_seen[0][i]); if (like > 1) panel.direct[i] = panel_image(-1, 0, ~0u, false); panel_seen[1][i] = panel_made; }
            fprintf(stderr, "PANEL_LIKE: %s\n", panel.direct[0] ? "drawn" : "copied");
        }
        panel_copy(panel.given % PANEL_BUFFERS, 0);
        // 3: both ways, and every 100th picture compared
        static u32 n, at; if (like == 3 && panel.direct[0]) {
            at = panel.given % PANEL_BUFFERS; panel_twice = true; panel_copy(at, 0); panel_twice = false;
            if (++n % 100 == 0) {
                vk_finish(); u32 other = 0, lit = 0, most = 0;
                for (u32 k = 0; k < 2560 * 480; k++) if (k % 4 < 3) { const int d = abs(panel_seen[0][at][k] - panel_seen[1][at][k]); other += d != 0; lit += panel_seen[0][at][k] > 8; if ((u32)d > most) most = (u32)d; }
                fprintf(stderr, "PANEL_LIKE: picture %u: %u of %u bytes differ, by %u at most; %u lit\n", n, other, 640 * 480 * 3, most, lit);
            }
        }
    }
    if (shows) panel_copy(panel.given % PANEL_BUFFERS, 0);
#ifdef __ANDROID__
    static int fast = -1; if (shows && fast != between.wanted) panel_fast(fast = between.wanted);
#endif
    if (between.wanted || between.on) between_make(shows);
    const int lower = bottom_draw();
    turn_send(); picture++; picture_fed();
    if (shows || steps_auto) {
        pthread_mutex_lock(&panel.lock);
        panel.of[panel.given % TURNS].turn = turn; panel.of[panel.given % TURNS].end = turn->end; panel.of[panel.given % TURNS].buffer = panel.given % PANEL_BUFFERS; memcpy(panel.of[panel.given % TURNS].lag, lag_now, sizeof lag_now);
        panel.of[panel.given % TURNS].between = between.on; panel.of[panel.given % TURNS].bottom = lower; panel.of[panel.given % TURNS].makes = between.makes; memcpy(panel.of[panel.given % TURNS].made, between.made, sizeof between.made);
        turn->shown = ++panel.given; pthread_cond_broadcast(&panel.more);
        pthread_mutex_unlock(&panel.lock);
    }
    turn = turns + ((u32)(turn - turns) + 1) % turns_used;
}
// The next picture's start waits for the GPU, so it is apart from the end of the last.
static void vk_begin(void) { if (stepping) step_choose(); turn_begin(); old_free(); }
static void vk_picture(const u32 *pixels, u32 width, u32 height) {   // stays the screen until the game's next
    if (screen != &menu) pipelines_keep();
    if (screen) { screen = own_picture(&menu, pixels, width, height); epoch++; }
}
static void vk_corner(int left, const u32 *pixels, u32 width, u32 height) { in_corner[left].pixels = pixels; in_corner[left].width = width; in_corner[left].height = height; in_corner[left].fresh = true; }
static void vk_settings(void) {
    const char *how = getenv("DYNRES");
    bottom_every = getenv("BOTTOM") ? (u32)atoi(getenv("BOTTOM")) : 0;
    lights_every = getenv("LIGHTS_EVERY") ? at_least((u32)atoi(getenv("LIGHTS_EVERY")), 1) : 1;
    shadows = getenv("SHADOWS") ? (u32)atoi(getenv("SHADOWS")) : 2; glow = !getenv("GLOW") || setting_on("GLOW");
    glow_every = getenv("GLOW_EVERY") ? at_least((u32)atoi(getenv("GLOW_EVERY")), 1) : 1;
    between.wanted = setting_on("INTERPOLATE"); reflections_set();
    if (getenv("NOLOAD")) noload = atoi(getenv("NOLOAD"));
    can_look = noload & 4;
    if (getenv("SPOTS")) spots = atoi(getenv("SPOTS")) != 0;
    far_pixels = getenv("FAR") ? (float)atof(getenv("FAR")) : 0; if (getenv("PIECE")) piece = (u32)atoi(getenv("PIECE"));
    const int cap = getenv("FRAME_CAP") ? atoi(getenv("FRAME_CAP")) : 60; picture_ms = 1001.f / (float)(cap < 30 ? 30 : cap > 60 ? 60 : cap);
    if (!stepping || !how) return;             // started without the other sizes
    steps_auto = !strcmp(how, "auto"); step_wanted = 0;
    while (!steps_auto && step_wanted < STEPS - 1 && (float)atof(how) < step_size[step_wanted] - 0.01f) step_wanted++;
}
static u32 *vk_read(u32 *width, u32 *height) {
    if (!screen) return NULL;
    static Image into; static VkBuffer buffer; static u8 *memory;
    if (into.width != screen->width || into.height != screen->height) {
        into = (Image){.s = screen->s, .width = screen->width, .height = screen->height, .layers = 1, .target = GL_TEXTURE_2D, .internal = GL_RGB10_A2, .drawn = true};
        image_create(&into, 1);
        buffer = buffer_make(screen->width * screen->height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SEEN, &memory);
    }
    u32 bytes = screen->width * screen->height * 4;
    image_copy(screen, 0, 0, &into, 0, 0); settle(true);
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {screen->width, screen->height, 1}};
    vkCmdCopyImageToBuffer(turn->draws, into.name.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &c);
    barrier(turn->draws, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    flush();
    u32 *p = malloc(bytes); memcpy(p, memory, bytes);
    *width = screen->width; *height = screen->height;
    return p;
}
// To or from a state: every picture that was drawn, as some are drawn only once and
// guest memory never has them, and the GPU's registers. Not stencils: each frame clears them.
typedef struct { Surface s; u32 width, height, step, age; bool sizes, tv; } Kept;
// They go through one buffer, as many at a time as it holds: a wait for the GPU each.
// Packing works on a copy, as reading the GPU's own memory byte by byte is slow.
static struct { VkBuffer buffer; u8 *seen, *memory; u32 used, n; struct { Image *i; VkBufferImageCopy c; bool fits; } of[512]; } parts;
static bool parts_go(bool save) {
    if (!parts.n) return true;
    if (!save) { if (!state_get(parts.memory, parts.used)) return false; memcpy(parts.seen, parts.memory, parts.used); }
    for (u32 k = 0; k < parts.n; k++) {
        Image *i = parts.of[k].i;
        if (save) { clear_now(i); pass_end(); settle(true); vkCmdCopyImageToBuffer(turn->draws, i->name.image, VK_IMAGE_LAYOUT_GENERAL, parts.buffer, 1, &parts.of[k].c); }
        else if (parts.of[k].fits) vkCmdCopyBufferToImage(loads(), parts.buffer, i->name.image, VK_IMAGE_LAYOUT_GENERAL, 1, &parts.of[k].c);
    }
    if (save) barrier(turn->draws, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    flush();
    const u32 used = parts.used; parts.used = parts.n = 0;
    if (save) memcpy(parts.memory, parts.seen, used);
    return !save || state_put(parts.memory, used);
}
static bool vk_state(bool save) {
    enum { ROOM = 1 << 25, MOST = 4096 }; u32 n = 0;
    parts.buffer = buffer_make(ROOM, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SEEN, &parts.seen); const VkDeviceMemory parts_memory = made_memory;
    parts.memory = malloc(ROOM);
    Kept *kept = calloc(MOST, sizeof *kept); Image **list = calloc(MOST, sizeof *list);
    bool good = kept && list && parts.memory;
    if (good && save) for (int k = 0; k < 1024; k++) for (Image *i = images[k]; i; i = i->next) if (i->drawn && !i->missing) {
        if (i->parked) image_wanted(i);
        if (n == MOST) { good = false; break; }
        list[n] = i; kept[n++] = (Kept){.s = i->s, .width = i->width, .height = i->height, .step = i->step, .age = i->age, .sizes = i->sizes, .tv = i->tv};
    }
    if (good) good = save ? state_put(&n, 4) && state_put(kept, n * sizeof *kept) : state_get(&n, 4) && n <= MOST && state_get(kept, n * sizeof *kept);
    for (u32 q = 0; good && q < n; q++) {
        const Kept k = kept[q]; Image *i = list[q];
        if (!save) {                           // at another size, after a setting changed, only its place is kept
            i = image_make(&k.s, k.s.format & 63, true); i->tv = k.tv; i->age = k.age; if (now < k.age) now = k.age;
            if (i->sizes && k.sizes && k.step < STEPS) image_step(i, k.step, false);
        }
        const bool fits = i->width == k.width && i->height == k.height, volume = i->target == GL_TEXTURE_3D;
        u32 levels = levels_of(&k.s); while (levels > 1 && !((k.width > k.height ? k.width : k.height) >> (levels - 1))) levels--;
        for (u32 l = 0; good && l < levels; l++) {
            const u32 w = at_least(k.width >> l, 1), h = at_least(k.height >> l, 1), slices = volume ? at_least(i->layers >> l, 1) : i->target == GL_TEXTURE_CUBE_MAP ? 6 : i->target == GL_TEXTURE_2D ? 1 : i->layers;
            const u32 bytes = (w * h * texel_bytes(i->internal) + 63) & ~63u;
            if (bytes > ROOM) good = false;
            for (u32 z = 0; good && z < slices; z++) {
                if (parts.n == 512 || parts.used + bytes > ROOM) good = parts_go(save);
                parts.of[parts.n].i = i; parts.of[parts.n].fits = fits;
                parts.of[parts.n++].c = (VkBufferImageCopy){.bufferOffset = parts.used, .imageSubresource = {is_depth(&i->s) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, l, volume ? 0 : z, 1}, .imageOffset = {0, 0, volume ? (int32_t)z : 0}, .imageExtent = {w, h, 1}};
                parts.used += bytes;
            }
        }
    }
    if (good) good = parts_go(save);
    vkDestroyBuffer(device, parts.buffer, NULL); vkFreeMemory(device, parts_memory, NULL); parts.buffer = VK_NULL_HANDLE;
    parts.used = parts.n = 0; free(kept); free(list); free(parts.memory);
    if (!save) { changed = ALL; epoch++; }
    return good;
}
static void vk_keep(void) {}                    // captures are made with OpenGL

static const char *vk_init(u8 *guest, float size) {
    // Pocket Native's PanVK leaves IDVS off on Bifrost; here it draws right, and a third faster per vertex.
    if ((join = !getenv("NO_JOIN"))) setenv("PANVK_FORCE_IDVS", "1", 0);
    const char *path = getenv("VULKAN") ? getenv("VULKAN") : "libvulkan.so.1";
    void *library = dlopen(path, RTLD_NOW);
    if (!library) { fprintf(stderr, "render: %s\n", dlerror()); return NULL; }
    // A driver by itself, or the loader.
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)dlsym(library, "vk_icdGetInstanceProcAddr");
    VkResult (*negotiate)(u32 *) = (VkResult (*)(u32 *))dlsym(library, "vk_icdNegotiateLoaderICDInterfaceVersion");
    if (!get) get = (PFN_vkGetInstanceProcAddr)dlsym(library, "vkGetInstanceProcAddr");
    u32 version = 5, n = 1; if (negotiate) negotiate(&version);
    PFN_vkCreateInstance create = get ? (PFN_vkCreateInstance)get(NULL, "vkCreateInstance") : NULL;
    const VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    if (!create || create(&ic, NULL, &instance)) return NULL;
    instance_end = (PFN_vkDestroyInstance)get(instance, "vkDestroyInstance");
#define GET(f) PFN_##f f = (PFN_##f)get(instance, #f)
    GET(vkEnumeratePhysicalDevices); GET(vkGetPhysicalDeviceProperties); GET(vkGetPhysicalDeviceFeatures2); GET(vkGetPhysicalDeviceMemoryProperties); GET(vkGetPhysicalDeviceFormatProperties);
    GET(vkGetPhysicalDeviceQueueFamilyProperties); GET(vkCreateDevice); GET(vkGetDeviceProcAddr);
#undef GET
    VkPhysicalDevice gpu; vkEnumeratePhysicalDevices(instance, &n, &gpu);
    if (!n) { fprintf(stderr, "render: %s has no GPU it knows here\n", path); return NULL; }
    static VkPhysicalDeviceProperties about; vkGetPhysicalDeviceProperties(gpu, &about);
    push_most = about.limits.maxPushConstantsSize / 16;
#ifdef __ANDROID__
    const float tick = about.limits.timestampComputeAndGraphics ? about.limits.timestampPeriod : 0;
#endif
    if (getenv("OLD_VULKAN")) { about.apiVersion = VK_API_VERSION_1_1; push_most = about.limits.maxDescriptorSetUniformBuffersDynamic = 8; }   // TEST: the least a phone's driver has
    const bool old = about.apiVersion < VK_API_VERSION_1_3; dynamic_most = about.limits.maxDescriptorSetUniformBuffersDynamic < 16 ? about.limits.maxDescriptorSetUniformBuffersDynamic : 16;
    if (about.apiVersion < VK_API_VERSION_1_1 || dynamic_most < 8) { fprintf(stderr, "render: %s isn't enough\n", about.deviceName); return NULL; }
    VkQueueFamilyProperties families[16]; n = 16; vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, families);
    while (family < n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    VkPhysicalDeviceFeatures2 have = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; vkGetPhysicalDeviceFeatures2(gpu, &have);
    const bool blocks_ok = have.features.textureCompressionBC && !getenv("NO_BLOCKS");
    VkPhysicalDeviceVulkan13Features want13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = 1};
    VkPhysicalDeviceFeatures2 want = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, old ? NULL : &want13, {.imageCubeArray = have.features.imageCubeArray, .independentBlend = have.features.independentBlend, .fullDrawIndexUint32 = have.features.fullDrawIndexUint32, .depthClamp = have.features.depthClamp, .textureCompressionBC = blocks_ok}};
    clamps = have.features.depthClamp && !getenv("NO_CLAMP");   // TEST
    cube_arrays = have.features.imageCubeArray && !getenv("NO_CUBES");   // NO_CUBES: TEST
    const float one = 1;
    const VkDeviceQueueCreateInfo qc = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &one};
#ifdef __ANDROID__
    const char *const *shared = hardware_wants; hardware_family = family; hardware_get = vkGetDeviceProcAddr;
#else
    static const char *const shared[] = {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf"};
#endif
    const VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &want, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc, .enabledExtensionCount = getenv("PANEL") ? 2 : 0, .ppEnabledExtensionNames = shared};
    if (vkCreateDevice(gpu, &dc, NULL, &device)) return NULL;
#define F(f) if (!(vk##f = (PFN_vk##f)vkGetDeviceProcAddr(device, "vk" #f)) && !(old && strstr(#f, "Rendering"))) { fprintf(stderr, "render: no vk" #f "\n"); return NULL; }
    FUNCTIONS(F)
#undef F
    if (old && !passes_start(vkGetDeviceProcAddr)) return NULL;
#ifdef __ANDROID__
    clocks_open(tick);
#endif
    set_index_range = (void (*)(VkCommandBuffer, u32, u32))vkGetDeviceProcAddr(device, "vkCmdSetIndexRangePN");
    vkGetDeviceQueue(device, family, 0, &queue);
    vkGetPhysicalDeviceMemoryProperties(gpu, &memories);
    VkFormatProperties f; vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_D24_UNORM_S8_UINT, &f);
    depth_stencil = f.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
    uniform_align = about.limits.minUniformBufferOffsetAlignment < 16 ? 16 : (u32)about.limits.minUniformBufferOffsetAlignment;

    state_init(guest, size);
    pack_vertices = !getenv("NO_PACK"); join_draws = getenv("JOIN") && atoi(getenv("JOIN"));
    if (getenv("HIDE")) shapes_every = (u32)atoi(getenv("HIDE"));
    if (getenv("POLY")) poly = (float)atof(getenv("POLY"));
    if (getenv("POLY_ERROR")) poly_error = (float)atof(getenv("POLY_ERROR"));
    have_blocks = have_rgtc = blocks_ok; have_float_filter = true;
    pipelines_start();
    if (pager_on) { RING = 6 << 20; STAGING = 4 << 20; }
    if (getenv("TURNS")) turns_used = atoi(getenv("TURNS")) == 3 ? 3 : 2;
    ring.buffer = buffer_make(turns_used * RING, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, SEEN, &ring.memory);
    staging.buffer = buffer_make(turns_used * STAGING, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SEEN, &staging.memory);
    const u32 zeros_size = join_draws ? 1 << 16 : 64;   // as many IDs as a joined draw may have vertices
    zeros.buffer = buffer_make(zeros_size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, SEEN, &zeros.memory); memset(zeros.memory, 0, zeros_size);
    if (!player_start()) return NULL;
    stepping = getenv("DYNRES") != NULL; vk_settings();
    if (getenv("PANEL") && !panel_start((PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(device, "vkGetMemoryFdPropertiesKHR"))) return NULL;
    pthread_t t; if ((panel.on || steps_auto) && pthread_create(&t, NULL, presenter, NULL)) return NULL;
    for (int i = 0; i < TURNS; i++) {
        turn_pool(&turns[i]);
        const VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; CHECK(vkCreateFence(device, &fc, NULL, &turns[i].fence));
        const VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = COUNTS}; CHECK(vkCreateQueryPool(device, &qi, NULL, &counts[i].pool));
    }
    turn_begin();
    for (int i = 0; i < 2; i++) {
        blank[i] = (Image){.s = {.dim = 1, .width = 1, .height = 1, .mips = 1, .use = i ? 4 : 0}, .width = 1, .height = 1, .layers = 1, .target = GL_TEXTURE_2D, .internal = i ? GL_DEPTH_COMPONENT16 : GL_RGBA8, .drawn = true};
        image_create(&blank[i], 1);
    }
#if defined(__aarch64__) && !defined(__ANDROID__)
    extern bool buffers_unnamed; buffers_unnamed = !strncmp(about.deviceName, "PanVK", 5);
#endif
    return about.deviceName;
}
static void vk_stats(char *out, size_t size) {
    render_stats(out, size);
    size_t n = strlen(out);
    snprintf(out + n, size - n, ", shapes: %u recorded, %u hidden, %u first passes left out, %u counted", shapes_said[0], shapes_said[1], shapes_said[2], shapes_said[3]); memset(shapes_said, 0, sizeof shapes_said);
    n = strlen(out);
    snprintf(out + n, size - n, ", %u passes, %u flushes, %.1f MB of uniforms at most, %llu thousand vertices, %llu thousand triangles", passes, flushes, ring_most / 1048576.0, (unsigned long long)shaded / 1000, (unsigned long long)triangles / 1000);
    passes = flushes = 0; shaded = triangles = 0;
    n = strlen(out);
    u64_t held = 0; for (u32 b = 0; b < POOLS; b++) held += pool[b].size;
    n = strlen(out); snprintf(out + n, size - n, ", %.0f MB for images", held / 1048576.0);
    { u32 chunk = 0, whole = 0, spare = 0; for (u32 c = 1; c < chunk_count; c++) if (chunks[c].buffer) { whole += chunks[c].size >> 10; chunk++; } for (int a = 0; a < 2; a++) for (u32 c = 0; c < 128; c++) for (const Free *x = arenas[a].first[c]; x; x = x->next) spare += class_size(c); for (u32 c = 1; c < 1024; c++) if (holed[c].is) spare += CHUNK - holed[c].live; n = strlen(out); snprintf(out + n, size - n, ", %u MB of vertices in %u buffers with %u MB of it free", whole >> 10, chunk, spare >> 20); }
    if (pager_on) { n = strlen(out); snprintf(out + n, size - n, ", %u of it taken, %u pictures of %u MB put away in %u", pool_taken(), parked_images, (u32)(parked_from >> 20), (u32)(parked_bytes >> 20)); }
    n = strlen(out);
    if (poly_count.meshes) snprintf(out + n, size - n, ", %u models made simpler: %u triangles to %u in %.0f ms", poly_count.meshes, poly_count.from, poly_count.to, poly_count.ms);
    memset(&poly_count, 0, sizeof poly_count);
    n = strlen(out);
    if (getenv("JOIN")) snprintf(out + n, size - n, ", %u draws joined to others, %u given to the GPU, %u joined meshes made in %.0f ms, %u put off", join_count.joined, join_count.issued, join_count.meshes, join_count.ms, join_count.late);
    memset(&join_count, 0, sizeof join_count);
    if (far_count.pieces) n = n < (int)size ? (int)strlen(out) : n, snprintf(out + n, size - (size_t)n, ", %u scenery pieces in %u chunks: %u triangles, %u %u %u, %.0f ms", far_count.pieces, far_count.chunks, far_count.from, far_count.to[0], far_count.to[1], far_count.to[2], far_count.ms);
    memset(&far_count, 0, sizeof far_count);
    n = strlen(out); snprintf(out + n, size - n, ", %llu thousand pixels in passes", (unsigned long long)covered / 1000); covered = 0;
    n = strlen(out); if (stepping) snprintf(out + n, size - n, ", scene at full size %u, smaller %u, smallest %u, %u changes, GPU busy %.1f ms", step_pictures[0], step_pictures[1], step_pictures[2], step_changes, step_load / 300);
    memset(step_pictures, 0, sizeof step_pictures); step_changes = 0; step_load = 0;
}
// Every pipeline a race on the PC needed is made once ahead, which fills the driver's cache. Otherwise each course stutters
// the first time, up to seconds at a time. In a process of its own, see main. make: what makes the pack first, or NULL.
static struct { Recipe *r; u32 n, next, done; } ahead;
static void *ahead_make(void *unused) {
    VkPipelineCache cache = VK_NULL_HANDLE; u32 made = 0;
    for (u32 i; (i = __atomic_fetch_add(&ahead.next, 1, __ATOMIC_RELAXED)) < ahead.n; __atomic_add_fetch(&ahead.done, 1, __ATOMIC_RELAXED)) {
        const Recipe *r = &ahead.r[i]; u32 size[2], *code[2] = {packed(r->form[0], &size[0]), packed(r->form[1], &size[1])};
        if (code[0] && code[1]) {
            if (!(made++ % 64)) {                 // it holds all that was made with it
                const VkPipelineCacheCreateInfo c = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
                if (cache) vkDestroyPipelineCache(device, cache, NULL);
                CHECK(vkCreatePipelineCache(device, &c, NULL, &cache));
            }
            VkDescriptorSetLayout sets_[2]; const VkShaderModule modules[2] = {module_of(code[0], size[0], 0), module_of(code[1], size[1], r->output_to)};
            const VkPipelineLayout layout = layout_make(r->uniforms, r->textures, r->form_n[0], r->form_n[1], sets_);
            vkDestroyPipeline(device, pipeline_make(r, modules, layout, cache), NULL);
            vkDestroyPipelineLayout(device, layout, NULL);
            for (int k = 0; k < 2; k++) { vkDestroyDescriptorSetLayout(device, sets_[k], NULL); vkDestroyShaderModule(device, modules[k], NULL); }
        }
        free(code[0]); free(code[1]);
    }
    return unused;
}
static void prepare_show(const u32 *p) { if (p) vk_picture(p, 640, 480); vk_show(640, 480); vk_begin(); }
// The SPIR-V itself from the game's files, where no PC made it: beside the pack is a list of where each shader is, and
// makeshaders does the rest. more: how many pipelines come after it, for the bar.
static bool pack_make(char *const *make, u32 more, const u32 *(*picture_of)(u32 done, u32 all)) {
    extern char **environ; int to[2]; pid_t p; int status = 1;
    if (pipe2(to, O_CLOEXEC)) return false;
    posix_spawn_file_actions_t files; posix_spawn_file_actions_init(&files); posix_spawn_file_actions_adddup2(&files, to[1], 1);
    const double from = lag_clock(); const int bad = posix_spawnp(&p, make[0], &files, NULL, make, environ);
    posix_spawn_file_actions_destroy(&files); close(to[1]);
    if (bad) { close(to[0]); fprintf(stderr, "shaders: no %s\n", make[0]); return false; }
    FILE *f = fdopen(to[0], "r"); char line[200]; u32 done, all;
    while (f && fgets(line, sizeof line, f)) if (sscanf(line, "%u %u", &done, &all) == 2) prepare_show(picture_of(done, all + more)); else fprintf(stderr, "shaders: %s", line);
    if (f) fclose(f);
    waitpid(p, &status, 0);
    fprintf(stderr, "shaders: made from the game's files in %.0f s (%x)\n", (lag_clock() - from) / 1e3, (unsigned)status);
    pack_open();
    return pack_count > 0;
}
bool shaders_prepare(u8 *guest, const char *recipes, char *const *make, const u32 *(*picture_of)(u32 done, u32 all)) {
    FILE *f = fopen(recipes, "rb"); struct stat about;
    if (!f || fstat(fileno(f), &about) || !(ahead.r = malloc((size_t)about.st_size + 1))) return false;
    ahead.n = (u32)(fread(ahead.r, 1, (size_t)about.st_size, f) / sizeof(Recipe)); fclose(f);
    if (!vk_init(guest, 1)) return false;
    screen = &blank[0];
    if (make && !pack_make(make, ahead.n, picture_of)) return false;
    const double from = lag_clock(); pthread_t t[4]; const u32 before = make ? pack_count : 0;
    for (int i = 0; i < 4; i++) if (pthread_create(&t[i], NULL, ahead_make, NULL)) return false;
    for (u32 done = 0; done < ahead.n; usleep(200000)) {
        done = __atomic_load_n(&ahead.done, __ATOMIC_RELAXED);
        prepare_show(picture_of(before + done, before + ahead.n));
    }
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    vk_finish();
    fprintf(stderr, "shaders: %u pipelines made ahead in %.0f s\n", ahead.n, (lag_clock() - from) / 1e3);
    instance_end(instance, NULL);          // the driver writes the last ones to its cache here
    return true;
}
const Renderer render_vk = {vk_init, render_command, vk_show, vk_read, vk_keep, vk_finish, vk_stats, vk_picture, vk_settings, vk_corner, vk_state, vk_begin};

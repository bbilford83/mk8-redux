// For drivers without dynamic rendering, as many phones' are: the calls render_vk.c makes for it, done with
// render passes and framebuffers. All images stay in the general layout and barriers are the renderer's, as before.
#pragma once
typedef struct { VkFormat format[9]; uint8_t load[9], store[9], stencil_load, stencil_store; } PassForm;   // 0: none there; 8: the depth
typedef struct PassMade { struct PassMade *next; PassForm form; VkRenderPass pass; } PassMade;
typedef struct Frame { struct Frame *next; VkRenderPass pass; VkImageView views[9]; u32 n, width, height, layers; VkFramebuffer buffer; } Frame;
typedef struct Seen { struct Seen *next; VkImageView view; VkFormat format; } Seen;
static PassMade *passes_made; static Frame *frames_of[256]; static Seen *views_seen[1024];
static pthread_mutex_t passes_lock = PTHREAD_MUTEX_INITIALIZER;   // the player starts passes, other threads make views and pipelines
static PFN_vkCreateRenderPass create_pass; static PFN_vkCreateFramebuffer create_frame; static PFN_vkDestroyFramebuffer destroy_frame;
static PFN_vkCmdBeginRenderPass begin_pass; static PFN_vkCmdEndRenderPass end_pass;
static PFN_vkCreateImageView view_create; static PFN_vkDestroyImageView view_destroy; static PFN_vkCreateGraphicsPipelines pipelines_create;

static Seen **seen_at(VkImageView v) { return &views_seen[(uint64_t)(uintptr_t)v * 0x9e3779b97f4a7c15u >> 54]; }
static VKAPI_ATTR VkResult VKAPI_CALL passes_view(VkDevice d, const VkImageViewCreateInfo *c, const VkAllocationCallbacks *a, VkImageView *out) {
    const VkResult r = view_create(d, c, a, out); Seen *s = r ? NULL : malloc(sizeof *s);
    if (s) { pthread_mutex_lock(&passes_lock); Seen **l = seen_at(*out); *s = (Seen){*l, *out, c->format}; *l = s; pthread_mutex_unlock(&passes_lock); }
    return r;
}
static VKAPI_ATTR void VKAPI_CALL passes_view_end(VkDevice d, VkImageView v, const VkAllocationCallbacks *a) {
    pthread_mutex_lock(&passes_lock);
    for (Seen **l = seen_at(v), *s; (s = *l); l = &s->next) if (s->view == v) { *l = s->next; free(s); break; }
    for (u32 i = 0; i < 256; i++) for (Frame **l = &frames_of[i], *f; (f = *l);) {
        bool uses = false; for (u32 k = 0; k < f->n; k++) uses |= f->views[k] == v;
        if (uses) { *l = f->next; destroy_frame(d, f->buffer, NULL); free(f); } else l = &f->next;
    }
    pthread_mutex_unlock(&passes_lock);
    view_destroy(d, v, a);
}
// With the lock.
static VkRenderPass pass_of(const PassForm *form) {
    for (PassMade *p = passes_made; p; p = p->next) if (!memcmp(&p->form, form, sizeof *form)) return p->pass;
    VkAttachmentDescription all[9]; VkAttachmentReference colors[8], depth; u32 n = 0, many = 0;
    for (u32 i = 0; i < 9; i++) {
        VkAttachmentReference *to = i < 8 ? &colors[i] : &depth; *to = (VkAttachmentReference){VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_GENERAL};
        if (!form->format[i]) continue;
        #define STORE(s) ((s) ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE)
        all[n] = (VkAttachmentDescription){.format = form->format[i], .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = (VkAttachmentLoadOp)form->load[i], .storeOp = STORE(form->store[i]),
            .stencilLoadOp = i < 8 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : (VkAttachmentLoadOp)form->stencil_load, .stencilStoreOp = STORE(i < 8 || form->stencil_store), .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL};
        #undef STORE
        to->attachment = n++; if (i < 8) many = i + 1;
    }
    const VkSubpassDescription sub = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = many, .pColorAttachments = colors, .pDepthStencilAttachment = &depth};
    const VkRenderPassCreateInfo c = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = n, .pAttachments = all, .subpassCount = 1, .pSubpasses = &sub};
    PassMade *p = malloc(sizeof *p); *p = (PassMade){passes_made, *form, VK_NULL_HANDLE};
    CHECK(create_pass(device, &c, NULL, &p->pass));
    return (passes_made = p)->pass;
}
static VKAPI_ATTR VkResult VKAPI_CALL passes_pipelines(VkDevice d, VkPipelineCache cache, uint32_t n, const VkGraphicsPipelineCreateInfo *c, const VkAllocationCallbacks *a, VkPipeline *out) {
    const VkPipelineRenderingCreateInfo *into = c->pNext; VkGraphicsPipelineCreateInfo own = *c;   // one at a time is all we ever make
    PassForm form; memset(&form, 0, sizeof form);
    for (u32 i = 0; i < into->colorAttachmentCount; i++) form.format[i] = into->pColorAttachmentFormats[i];
    form.format[8] = into->depthAttachmentFormat;   // how it loads and stores makes no difference to a pipeline
    pthread_mutex_lock(&passes_lock); own.pNext = NULL; own.renderPass = pass_of(&form); pthread_mutex_unlock(&passes_lock);
    return pipelines_create(d, cache, n, &own, a, out);
}
static VKAPI_ATTR void VKAPI_CALL passes_begin(VkCommandBuffer b, const VkRenderingInfo *r) {
    PassForm form; memset(&form, 0, sizeof form); VkClearValue clear[9];
    Frame want = {.width = (u32)r->renderArea.offset.x + r->renderArea.extent.width, .height = (u32)r->renderArea.offset.y + r->renderArea.extent.height, .layers = r->layerCount};
    pthread_mutex_lock(&passes_lock);
    for (u32 i = 0; i < 9; i++) {
        const VkRenderingAttachmentInfo *a = i == 8 ? r->pDepthAttachment ? r->pDepthAttachment : r->pStencilAttachment : i < r->colorAttachmentCount ? &r->pColorAttachments[i] : NULL;
        if (!a || !a->imageView) continue;
        for (const Seen *s = *seen_at(a->imageView); s; s = s->next) if (s->view == a->imageView) form.format[i] = s->format;
        form.load[i] = (uint8_t)a->loadOp; form.store[i] = a->storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE;
        clear[want.n] = a->clearValue; want.views[want.n] = a->imageView;
        if (i == 8) {
            const VkRenderingAttachmentInfo *s = r->pStencilAttachment; form.stencil_load = s ? (uint8_t)s->loadOp : VK_ATTACHMENT_LOAD_OP_LOAD; form.stencil_store = s && s->storeOp == VK_ATTACHMENT_STORE_OP_DONT_CARE;
            if (s) clear[want.n].depthStencil.stencil = s->clearValue.depthStencil.stencil;
        }
        want.n++;
    }
    want.pass = pass_of(&form);
    u32 at = want.n; for (u32 i = 0; i < want.n; i++) at = at * 31 + (u32)((uint64_t)(uintptr_t)want.views[i] * 0x9e3779b97f4a7c15u >> 32);
    Frame *f = frames_of[at >> 24];
    while (f && (f->pass != want.pass || f->n != want.n || memcmp(f->views, want.views, sizeof f->views) || f->width != want.width || f->height != want.height || f->layers != want.layers)) f = f->next;
    if (!f) {
        const VkFramebufferCreateInfo c = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = want.pass, .attachmentCount = want.n, .pAttachments = want.views, .width = want.width, .height = want.height, .layers = want.layers};
        CHECK(create_frame(device, &c, NULL, &want.buffer));
        f = malloc(sizeof *f); *f = want; f->next = frames_of[at >> 24]; frames_of[at >> 24] = f;
    }
    const VkRenderPassBeginInfo i = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = f->pass, .framebuffer = f->buffer, .renderArea = r->renderArea, .clearValueCount = want.n, .pClearValues = clear};
    pthread_mutex_unlock(&passes_lock);
    begin_pass(b, &i, VK_SUBPASS_CONTENTS_INLINE);
}
static VKAPI_ATTR void VKAPI_CALL passes_end(VkCommandBuffer b) { end_pass(b); }
static bool passes_start(PFN_vkGetDeviceProcAddr get) {
    #define TAKE(to, f) (to = (PFN_vk##f)get(device, "vk" #f))
    if (!TAKE(create_pass, CreateRenderPass) || !TAKE(create_frame, CreateFramebuffer) || !TAKE(destroy_frame, DestroyFramebuffer) || !TAKE(begin_pass, CmdBeginRenderPass) || !TAKE(end_pass, CmdEndRenderPass)) return false;
    #undef TAKE
    view_create = vkCreateImageView; vkCreateImageView = passes_view; view_destroy = vkDestroyImageView; vkDestroyImageView = passes_view_end;
    pipelines_create = vkCreateGraphicsPipelines; vkCreateGraphicsPipelines = passes_pipelines; vkCmdBeginRendering = passes_begin; vkCmdEndRendering = passes_end;
    return true;
}

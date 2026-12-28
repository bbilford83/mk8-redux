// Android's hardware buffers as the screen's (android/app.c). render_vk.c draws the whole picture into one of its own,
// which is then copied into the buffer: this one's format can't be chosen, nor how it's laid out.
#pragma once
#include <android/hardware_buffer.h>
AHardwareBuffer *panel_hardware(int buffer);
double panel_rate(void);                       // as it is now
void panel_fast(bool on);                      // 120 Hz where the screen has it, for pictures in between
static const char *const hardware_wants[] = {"VK_ANDROID_external_memory_android_hardware_buffer", "VK_EXT_queue_family_foreign"};
static VkImage hardware[PANEL_ALL];
static u32 hardware_family; static PFN_vkGetDeviceProcAddr hardware_get;   // from vk_init
static void hardware_open(int i) {
    static PFN_vkGetAndroidHardwareBufferPropertiesANDROID about;
    if (!about) about = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)hardware_get(device, "vkGetAndroidHardwareBufferPropertiesANDROID");
    AHardwareBuffer *const b = panel_hardware(i);
    VkAndroidHardwareBufferPropertiesANDROID p = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID}; CHECK(about(device, b, &p));
    const VkExternalMemoryImageCreateInfo e = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    const VkImageCreateInfo c = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &e, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {panel.p.width, panel.p.height, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    CHECK(vkCreateImage(device, &c, NULL, &hardware[i]));
    const VkImportAndroidHardwareBufferInfoANDROID in = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .buffer = b};
    const VkMemoryDedicatedAllocateInfo own = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &in, .image = hardware[i]};
    const VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &own, .allocationSize = p.allocationSize, .memoryTypeIndex = memory_type(p.memoryTypeBits, 0)};
    CHECK(vkAllocateMemory(device, &a, NULL, &panel.memory[i][0])); CHECK(vkBindImageMemory(device, hardware[i], panel.memory[i][0], 0));
}
static void hardware_close(int i) { vkDestroyImage(device, hardware[i], NULL); hardware[i] = VK_NULL_HANDLE; }
static void hardware_barrier(VkImage i, VkAccessFlags wrote, VkImageLayout was, VkAccessFlags next, u32 from, u32 to) {
    const VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = wrote, .dstAccessMask = next, .oldLayout = was, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = from, .dstQueueFamilyIndex = to, .image = i, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(turn->draws, VK_PIPELINE_STAGE_TRANSFER_BIT, next ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
// The values stay as they are, also where the picture's format says they are sRGB: a copy converts nothing.
static void hardware_copy(u32 buffer, const Image *from) {
    const VkImage to = hardware[buffer]; const int32_t x = (int32_t)(panel.p.width - from->width) / 2, y = (int32_t)(panel.p.height - from->height) / 2;
    hardware_barrier(to, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_ACCESS_TRANSFER_WRITE_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    if (x || y) {                              // the bars: nothing of the last picture is kept
        const VkClearColorValue black = {{0, 0, 0, 1}}; const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(turn->draws, to, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
        hardware_barrier(to, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);
    }
    const VkImageCopy c = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {x, y, 0}, {from->width, from->height, 1}};
    vkCmdCopyImage(turn->draws, from->name.image, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    hardware_barrier(to, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, 0, hardware_family, VK_QUEUE_FAMILY_FOREIGN_EXT);
}

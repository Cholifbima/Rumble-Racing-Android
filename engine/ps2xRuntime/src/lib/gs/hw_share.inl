#include "../pace_log.h"
// local: see runtime/gs/hw_share.h. Included by gs_hw_backend.inl on Android.
#include "runtime/gs/hw_share.h"
#include <vulkan/vulkan_core.h>
#include "Graphics/GraphicsEngineVulkan/interface/RenderDeviceVk.h"
#include "Graphics/GraphicsEngineVulkan/interface/DeviceContextVk.h"
#include "Graphics/GraphicsEngineVulkan/interface/CommandQueueVk.h"
#include <android/hardware_buffer.h>
#include <vulkan/vulkan_android.h>
#include <dlfcn.h>
#include <deque>
#include <mutex>
#include <thread>
namespace hw_share
{
// Pictures wait here in order. The display takes one per refresh, so a picture that finishes a little
// early or late still gets its own refresh: "latest wins" showed only 56 of 60 of them.
namespace { std::mutex g_mutex; Frame g_current; int g_before = -1; std::function<uint64_t()> g_done; std::deque<std::pair<Frame, uint64_t>> g_queue; uint64_t g_sent = 0; }
void submit(const Frame &f, uint64_t serial) { inUse = true; std::lock_guard lock(g_mutex); g_sent = serial; g_queue.emplace_back(f, serial); }
void setDone(std::function<uint64_t()> done) { std::lock_guard lock(g_mutex); g_done = std::move(done); g_queue.clear(); if (!g_done) inUse = false; }
void withdraw() { inUse = false; std::lock_guard lock(g_mutex); g_queue.clear(); g_current = {}; }
bool stalled()
{
    // A thread stuck in the driver may hold the lock: that is a stall too.
    std::unique_lock lock(g_mutex, std::defer_lock);
    for (int i = 0; !lock.try_lock(); ++i) { if (i == 40) return true; std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
    return g_done && g_done() < g_sent;
}
bool writable(int slot)
{
    std::lock_guard lock(g_mutex);
    for (const auto &q : g_queue) if (q.first.slot == slot) return false;
    return slot != g_current.slot && slot != g_before;
}
bool look()
{
    std::lock_guard lock(g_mutex);
    if (g_queue.empty() || !g_done) return false;
    const uint64_t done = g_done(); const int64_t now = rr_lag::now();
    for (auto &q : g_queue)
    {
        if (q.second > done || q.first.ready) continue;
        q.first.ready = now;
        static rr_lag::Usual usual; const int64_t took = now - q.first.vsync;
        if (q.first.vsync && took > 0 && took < 45000000) rr_lag::needed = usual.add(took) + 1500000;
    }
    return g_queue.front().second <= done;
}
bool expected() { std::lock_guard lock(g_mutex); return !g_queue.empty(); }
bool latest(Frame &f)
{
    std::lock_guard lock(g_mutex);
    if (!g_queue.empty() && g_done)
    {
        const uint64_t done = g_done();
        size_t ready = 0;
        while (ready < g_queue.size() && g_queue[ready].second <= done) ++ready;
        for (; ready > 2; --ready) g_queue.pop_front(); // at most one picture stays waiting
        // ... and not for long: one that waits through 20 refreshes is a spare that only makes every picture a refresh older.
        static int spare = 0; spare = ready > 1 ? spare + 1 : 0;
        if (rr_lag::quick() && spare >= 20) { g_queue.pop_front(); --ready; spare = 0; }
        if (ready)
        {
            g_before = g_current.slot; g_current = g_queue.front().first;
            g_queue.pop_front();
            pace::note('p', (long long)shown.fetch_add(1, std::memory_order_relaxed));
        }
    }
    f = g_current;
    return g_current.slot >= 0;
}
// Allocate a shareable image and wrap it as a Diligent texture. Null on any failure.
static RefCntAutoPtr<ITexture> createShared(IRenderDevice *device, uint32_t w, uint32_t h, AHardwareBuffer *&buffer, VkImage &madeImage, VkDeviceMemory &madeMemory)
{
    madeImage = VK_NULL_HANDLE; madeMemory = VK_NULL_HANDLE;
    RefCntAutoPtr<ITexture> texture;
    RefCntAutoPtr<IRenderDeviceVk> vk(device, IID_RenderDeviceVk);
    if (!vk) return texture;
    static void *lib = dlopen("libvulkan.so", RTLD_NOW);
    const auto instanceProc = lib ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr")) : nullptr;
    if (!instanceProc) return texture;
    const auto deviceProc = reinterpret_cast<PFN_vkGetDeviceProcAddr>(instanceProc(vk->GetVkInstance(), "vkGetDeviceProcAddr"));
    const VkDevice d = vk->GetVkDevice();
#define RR_VK(name) const auto name = reinterpret_cast<PFN_##name>(deviceProc(d, #name)); if (!name) return texture;
    RR_VK(vkGetAndroidHardwareBufferPropertiesANDROID) RR_VK(vkCreateImage) RR_VK(vkAllocateMemory) RR_VK(vkBindImageMemory) RR_VK(vkDestroyImage)
#undef RR_VK
    AHardwareBuffer_Desc desc{};
    desc.width = w; desc.height = h; desc.layers = 1; desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;
    if (AHardwareBuffer_allocate(&desc, &buffer)) { buffer = nullptr; return texture; }
    VkAndroidHardwareBufferPropertiesANDROID props{VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkImage image = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE;
    VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM; ci.extent = {w, h, 1}; ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    bool ok = vkGetAndroidHardwareBufferPropertiesANDROID(d, buffer, &props) == VK_SUCCESS && props.memoryTypeBits &&
        vkCreateImage(d, &ci, nullptr, &image) == VK_SUCCESS;
    if (ok)
    {
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, image, VK_NULL_HANDLE};
        VkImportAndroidHardwareBufferInfoANDROID import{VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &dedicated, buffer};
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import, props.allocationSize, uint32_t(__builtin_ctz(props.memoryTypeBits))};
        ok = vkAllocateMemory(d, &ai, nullptr, &memory) == VK_SUCCESS && vkBindImageMemory(d, image, memory, 0) == VK_SUCCESS;
        // Diligent does not destroy an image it did not make: destroyShared frees both once the GPU is done (#204: 11 a race leaked).
        if (ok)
        {
            madeImage = image; madeMemory = memory;
            TextureDesc t; t.Name = "HW GS shared frame"; t.Type = RESOURCE_DIM_TEX_2D; t.Width = w; t.Height = h;
            t.Format = TEX_FORMAT_RGBA8_UNORM; t.Usage = USAGE_DEFAULT; t.BindFlags = BIND_SHADER_RESOURCE | BIND_RENDER_TARGET;
            vk->CreateTextureFromVulkanImage(image, t, RESOURCE_STATE_UNDEFINED, &texture);
        }
        else vkDestroyImage(d, image, nullptr);
    }
    if (!texture) { AHardwareBuffer_release(buffer); buffer = nullptr; }
    return texture;
}
// Free an image createShared made, and the memory that holds its shared buffer. Only after the GPU stopped using it.
static void destroyShared(IRenderDevice *device, VkImage image, VkDeviceMemory memory)
{
    RefCntAutoPtr<IRenderDeviceVk> vk(device, IID_RenderDeviceVk);
    if (!vk) return;
    const VkDevice d = vk->GetVkDevice();
    static void *lib = dlopen("libvulkan.so", RTLD_NOW);
    const auto proc = lib ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(lib, "vkGetDeviceProcAddr")) : nullptr;
    if (!proc) return;
    static const auto destroyImage = reinterpret_cast<PFN_vkDestroyImage>(proc(d, "vkDestroyImage"));
    static const auto freeMemory = reinterpret_cast<PFN_vkFreeMemory>(proc(d, "vkFreeMemory"));
    if (image && destroyImage) destroyImage(d, image, nullptr);
    if (memory && freeMemory) freeMemory(d, memory, nullptr);
}
// Hand a finished picture to the display's GL. Adreno shows it without this; the Vulkan rules want it,
// and compressed pictures on Mali or PowerVR may need it. The next copy starts from discarded contents.
static void release(IRenderDevice *device, IDeviceContext *context, ITexture *texture)
{
    static const bool off = [] { const char *v = std::getenv("PS2_HW_FOREIGN"); return v && *v == '0'; }();
    if (off) return;
    RefCntAutoPtr<IRenderDeviceVk> vk(device, IID_RenderDeviceVk);
    RefCntAutoPtr<IDeviceContextVk> list(context, IID_DeviceContextVk);
    if (!vk || !list) return;
    static PFN_vkCmdPipelineBarrier barrier = nullptr;
    static uint32_t family = ~0u;
    if (!barrier)
    {
        void *lib = dlopen("libvulkan.so", RTLD_NOW);
        const auto proc = lib ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(dlsym(lib, "vkGetDeviceProcAddr")) : nullptr;
        if (proc) barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(proc(vk->GetVkDevice(), "vkCmdPipelineBarrier"));
        RefCntAutoPtr<ICommandQueueVk> queue(context->LockCommandQueue(), IID_CommandQueueVk);
        if (queue) family = queue->GetQueueFamilyIndex();
        context->UnlockCommandQueue();
    }
    if (!barrier || family == ~0u) return;
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = family; b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    b.image = reinterpret_cast<VkImage>(texture->GetNativeHandle());
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier(list->GetVkCommandBuffer(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    texture->SetState(RESOURCE_STATE_UNDEFINED);
}
}

// Video memory accounting for pusu-game, off unless preloaded:
//   cc -shared -fPIC -O2 checks/vram_trace.c -o vram_trace.so -ldl -lpthread
//   LD_PRELOAD=$PWD/vram_trace.so PUSU_VRAM_TRACE=trace.txt pusu-game ...
// Logs every vkAllocateMemory/vkFreeMemory with size, memory type and the image or buffer bound into it
// (extent, format, usage, FidelityFX debug name, caller addresses), every descriptor pool and swapchain with
// the process VRAM the kernel charged for it (DRM fdinfo before/after), and a once-a-second MARK line with
// the process VRAM/GTT. Covers the game's direct calls and FidelityFX's vkGetDeviceProcAddr table.
// checks/fsr_vram.py turns the log into a table per resource.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <vulkan/vulkan.h>
#include <dirent.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static FILE* out;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_ulong presents;
static struct timespec start;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)(t.tv_sec - start.tv_sec) + (double)(t.tv_nsec - start.tv_nsec) * 1e-9;
}
// What each pool really hands out: descriptors per type summed over vkAllocateDescriptorSets since the
// pool's creation or last reset (frees are not subtracted, so this is the peak for pools that only grow).
enum { TYPES = 11, LAYOUTS = 8192, POOLS = 512 };
typedef struct { uint64_t handle; uint32_t count[TYPES]; } Layout;
typedef struct { uint64_t handle; uint64_t sets; uint64_t count[TYPES]; int dirty; } PoolUse;
static Layout layouts[LAYOUTS];
static PoolUse uses[POOLS];
static PoolUse* use_of(uint64_t pool) {
    for (int i = 0; i < POOLS; ++i)
        if (uses[i].handle == pool) return &uses[i];
    return NULL;
}
static void pool_report(PoolUse* u) {
    fprintf(out, "POOLUSE %.3f pool=%#llx sets=%llu used=", now(), (unsigned long long)u->handle, (unsigned long long)u->sets);
    for (int t = 0, first = 1; t < TYPES; ++t)
        if (u->count[t]) { fprintf(out, "%s%d:%llu", first ? "" : ",", t, (unsigned long long)u->count[t]); first = 0; }
    fprintf(out, "\n");
    u->dirty = 0;
}
// This process's DRM fdinfo totals in KiB, summed over distinct client ids (each fd of one client repeats them).
static void fdinfo(long long* vram, long long* gtt) {
    *vram = *gtt = 0;
    DIR* dir = opendir("/proc/self/fdinfo");
    if (!dir) return;
    char seen[16][32];
    int clients = 0;
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.') continue;
        char path[64];
        snprintf(path, sizeof path, "/proc/self/fdinfo/%s", entry->d_name);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        char line[256], client[32] = "";
        long long v = 0, g = 0;
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "drm-client-id:", 14)) snprintf(client, sizeof client, "%s", line + 14);
            else if (!strncmp(line, "drm-memory-vram:", 16)) v = atoll(line + 16);
            else if (!strncmp(line, "drm-memory-gtt:", 15)) g = atoll(line + 15);
        }
        fclose(f);
        if (!client[0]) continue;
        int known = 0;
        for (int i = 0; i < clients; ++i) known |= !strcmp(seen[i], client);
        if (known || clients == 16) continue;
        snprintf(seen[clients++], 32, "%s", client);
        *vram += v;
        *gtt += g;
    }
    closedir(dir);
}
static void* marks(void* unused) {
    (void)unused;
    for (;;) {
        long long v, g;
        fdinfo(&v, &g);
        pthread_mutex_lock(&lock);
        fprintf(out, "MARK %.3f presents=%lu vram_kib=%lld gtt_kib=%lld\n", now(), atomic_load(&presents), v, g);
        for (int i = 0; i < POOLS; ++i)
            if (uses[i].handle && uses[i].dirty) pool_report(&uses[i]);
        fflush(out);
        pthread_mutex_unlock(&lock);
        sleep(1);
    }
    return NULL;
}
__attribute__((constructor)) static void open_trace(void) {
    const char* path = getenv("PUSU_VRAM_TRACE");
    if (!path || !*path) return;
    out = fopen(path, "w");
    if (!out) return;
    clock_gettime(CLOCK_MONOTONIC, &start);
    // Caller addresses are written as module+offset; record where each module sits.
    fprintf(out, "START pid=%d\n", getpid());
    pthread_t thread;
    pthread_create(&thread, NULL, marks, NULL);
    pthread_detach(thread);
}

#define REAL(name) static PFN_##name real_##name; if (!real_##name) real_##name = (PFN_##name)dlsym(RTLD_NEXT, #name)

// Pending image/buffer descriptions, keyed by handle, written when bound to memory.
typedef struct { uint64_t handle; char text[256]; } Pending;
static Pending pending[4096];
static void remember(uint64_t handle, const char* text) {
    pthread_mutex_lock(&lock);
    Pending* slot = &pending[(handle >> 4) % 4096];
    slot->handle = handle;
    snprintf(slot->text, sizeof slot->text, "%s", text);
    pthread_mutex_unlock(&lock);
}
static void callers(char* text, size_t size) {
    void* frames[8];
    int n = backtrace(frames, 8);
    size_t used = 0;
    text[0] = 0;
    for (int i = 2; i < n && used + 48 < size; ++i) {
        Dl_info info;
        if (dladdr(frames[i], &info) && info.dli_fname) {
            const char* base = strrchr(info.dli_fname, '/');
            used += snprintf(text + used, size - used, "%s%s+0x%lx", used ? "," : "", base ? base + 1 : info.dli_fname,
                             (unsigned long)((char*)frames[i] - (char*)info.dli_fbase));
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo* info,
                                                const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory) {
    REAL(vkAllocateMemory);
    VkResult result = real_vkAllocateMemory(device, info, callbacks, memory);
    if (out && result == VK_SUCCESS) {
        char where[400];
        callers(where, sizeof where);
        pthread_mutex_lock(&lock);
        fprintf(out, "ALLOC %.3f mem=%#llx size=%llu type=%u callers=%s\n", now(), (unsigned long long)*memory,
                (unsigned long long)info->allocationSize, info->memoryTypeIndex, where);
        pthread_mutex_unlock(&lock);
    }
    return result;
}
VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* callbacks) {
    REAL(vkFreeMemory);
    if (out && memory) {
        pthread_mutex_lock(&lock);
        fprintf(out, "FREE %.3f mem=%#llx\n", now(), (unsigned long long)memory);
        pthread_mutex_unlock(&lock);
    }
    real_vkFreeMemory(device, memory, callbacks);
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo* info,
                                             const VkAllocationCallbacks* callbacks, VkImage* image) {
    REAL(vkCreateImage);
    VkResult result = real_vkCreateImage(device, info, callbacks, image);
    if (out && result == VK_SUCCESS) {
        char text[256];
        snprintf(text, sizeof text, "image=%#llx extent=%ux%ux%u format=%d usage=%#x mips=%u layers=%u samples=%d",
                 (unsigned long long)*image, info->extent.width, info->extent.height, info->extent.depth, info->format,
                 info->usage, info->mipLevels, info->arrayLayers, info->samples);
        remember((uint64_t)*image, text);
    }
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice device, const VkBufferCreateInfo* info,
                                              const VkAllocationCallbacks* callbacks, VkBuffer* buffer) {
    REAL(vkCreateBuffer);
    VkResult result = real_vkCreateBuffer(device, info, callbacks, buffer);
    if (out && result == VK_SUCCESS) {
        char text[256];
        snprintf(text, sizeof text, "buffer=%#llx bytes=%llu usage=%#x", (unsigned long long)*buffer,
                 (unsigned long long)info->size, info->usage);
        remember((uint64_t)*buffer, text);
    }
    return result;
}
static void bound(uint64_t handle, VkDeviceMemory memory, VkDeviceSize offset) {
    if (!out) return;
    pthread_mutex_lock(&lock);
    Pending* slot = &pending[(handle >> 4) % 4096];
    fprintf(out, "BIND %.3f mem=%#llx offset=%llu %s\n", now(), (unsigned long long)memory, (unsigned long long)offset,
            slot->handle == handle ? slot->text : "unknown");
    pthread_mutex_unlock(&lock);
}
VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset) {
    REAL(vkBindImageMemory);
    VkResult result = real_vkBindImageMemory(device, image, memory, offset);
    if (result == VK_SUCCESS) bound((uint64_t)image, memory, offset);
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset) {
    REAL(vkBindBufferMemory);
    VkResult result = real_vkBindBufferMemory(device, buffer, memory, offset);
    if (result == VK_SUCCESS) bound((uint64_t)buffer, memory, offset);
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo* info,
                                                      const VkAllocationCallbacks* callbacks, VkDescriptorPool* pool) {
    REAL(vkCreateDescriptorPool);
    long long before = 0, after = 0, g;
    if (out) fdinfo(&before, &g);
    VkResult result = real_vkCreateDescriptorPool(device, info, callbacks, pool);
    if (out && result == VK_SUCCESS) {
        fdinfo(&after, &g);
        char where[400], sizes[256];
        callers(where, sizeof where);
        size_t used = 0;
        sizes[0] = 0;
        for (uint32_t i = 0; i < info->poolSizeCount && used + 32 < sizeof sizes; ++i)
            used += snprintf(sizes + used, sizeof sizes - used, "%s%d:%u", i ? "," : "", info->pPoolSizes[i].type,
                             info->pPoolSizes[i].descriptorCount);
        pthread_mutex_lock(&lock);
        fprintf(out, "POOL %.3f pool=%#llx vram_delta_kib=%lld max_sets=%u flags=%#x sizes=%s callers=%s\n", now(),
                (unsigned long long)*pool, after - before, info->maxSets, info->flags, sizes, where);
        PoolUse* u = use_of(0);
        if (u) {
            memset(u, 0, sizeof *u);
            u->handle = (uint64_t)*pool;
        }
        pthread_mutex_unlock(&lock);
    }
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo* info,
                                                           const VkAllocationCallbacks* callbacks, VkDescriptorSetLayout* layout) {
    REAL(vkCreateDescriptorSetLayout);
    VkResult result = real_vkCreateDescriptorSetLayout(device, info, callbacks, layout);
    if (out && result == VK_SUCCESS) {
        pthread_mutex_lock(&lock);
        Layout* slot = &layouts[((uint64_t)*layout >> 4) % LAYOUTS];
        memset(slot, 0, sizeof *slot);
        slot->handle = (uint64_t)*layout;
        for (uint32_t i = 0; i < info->bindingCount; ++i)
            if ((uint32_t)info->pBindings[i].descriptorType < TYPES)
                slot->count[info->pBindings[i].descriptorType] += info->pBindings[i].descriptorCount;
        pthread_mutex_unlock(&lock);
    }
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* sets) {
    REAL(vkAllocateDescriptorSets);
    VkResult result = real_vkAllocateDescriptorSets(device, info, sets);
    if (out && result == VK_SUCCESS) {
        pthread_mutex_lock(&lock);
        PoolUse* u = use_of((uint64_t)info->descriptorPool);
        if (u) {
            u->sets += info->descriptorSetCount;
            for (uint32_t i = 0; i < info->descriptorSetCount; ++i) {
                Layout* l = &layouts[((uint64_t)info->pSetLayouts[i] >> 4) % LAYOUTS];
                if (l->handle == (uint64_t)info->pSetLayouts[i])
                    for (int t = 0; t < TYPES; ++t) u->count[t] += l->count[t];
            }
            u->dirty = 1;
        }
        pthread_mutex_unlock(&lock);
    }
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkResetDescriptorPool(VkDevice device, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags) {
    REAL(vkResetDescriptorPool);
    if (out) {
        pthread_mutex_lock(&lock);
        PoolUse* u = use_of((uint64_t)pool);
        if (u) {
            if (u->dirty) pool_report(u);
            u->sets = 0;
            memset(u->count, 0, sizeof u->count);
        }
        pthread_mutex_unlock(&lock);
    }
    return real_vkResetDescriptorPool(device, pool, flags);
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDescriptorPool(VkDevice device, VkDescriptorPool pool, const VkAllocationCallbacks* callbacks) {
    REAL(vkDestroyDescriptorPool);
    if (out && pool) {
        pthread_mutex_lock(&lock);
        PoolUse* u = use_of((uint64_t)pool);
        if (u) {
            if (u->dirty) pool_report(u);
            u->handle = 0;
        }
        fprintf(out, "POOLFREE %.3f pool=%#llx\n", now(), (unsigned long long)pool);
        pthread_mutex_unlock(&lock);
    }
    real_vkDestroyDescriptorPool(device, pool, callbacks);
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                                    const VkAllocationCallbacks* callbacks, VkSwapchainKHR* swapchain) {
    REAL(vkCreateSwapchainKHR);
    long long before = 0, after = 0, g;
    if (out) fdinfo(&before, &g);
    VkResult result = real_vkCreateSwapchainKHR(device, info, callbacks, swapchain);
    if (out && result == VK_SUCCESS) {
        fdinfo(&after, &g);
        pthread_mutex_lock(&lock);
        fprintf(out, "SWAPCHAIN %.3f swapchain=%#llx extent=%ux%u format=%d min_images=%u present_mode=%d vram_delta_kib=%lld\n",
                now(), (unsigned long long)*swapchain, info->imageExtent.width, info->imageExtent.height,
                info->imageFormat, info->minImageCount, info->presentMode, after - before);
        pthread_mutex_unlock(&lock);
    }
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR swapchain, uint32_t* count, VkImage* images) {
    REAL(vkGetSwapchainImagesKHR);
    VkResult result = real_vkGetSwapchainImagesKHR(device, swapchain, count, images);
    if (out && images && result >= VK_SUCCESS) {
        pthread_mutex_lock(&lock);
        fprintf(out, "SWAPIMAGES %.3f swapchain=%#llx count=%u\n", now(), (unsigned long long)swapchain, *count);
        pthread_mutex_unlock(&lock);
    }
    return result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
    REAL(vkQueuePresentKHR);
    atomic_fetch_add(&presents, 1);
    return real_vkQueuePresentKHR(queue, info);
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                              const VkAllocationCallbacks* callbacks, VkDevice* device) {
    REAL(vkCreateDevice);
    VkResult result = real_vkCreateDevice(physical, info, callbacks, device);
    if (out && result == VK_SUCCESS) {
        VkPhysicalDeviceMemoryProperties memory;
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        pthread_mutex_lock(&lock);
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            fprintf(out, "TYPE %u flags=%#x heap=%u heap_flags=%#x heap_mib=%llu\n", i, memory.memoryTypes[i].propertyFlags,
                    memory.memoryTypes[i].heapIndex, memory.memoryHeaps[memory.memoryTypes[i].heapIndex].flags,
                    (unsigned long long)(memory.memoryHeaps[memory.memoryTypes[i].heapIndex].size >> 20));
        pthread_mutex_unlock(&lock);
    }
    return result;
}
static PFN_vkSetDebugUtilsObjectNameEXT real_name;
static VKAPI_ATTR VkResult VKAPI_CALL set_name(VkDevice device, const VkDebugUtilsObjectNameInfoEXT* info) {
    if (out && info->pObjectName) {
        pthread_mutex_lock(&lock);
        fprintf(out, "NAME %.3f object=%#llx type=%d name=%s\n", now(), (unsigned long long)info->objectHandle,
                info->objectType, info->pObjectName);
        pthread_mutex_unlock(&lock);
    }
    return real_name ? real_name(device, info) : VK_SUCCESS;
}
// FidelityFX resolves its table through vkGetDeviceProcAddr: hand it the recording versions.
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name) {
    REAL(vkGetDeviceProcAddr);
    if (out) {
#define HOOK(fn) if (!strcmp(name, #fn)) return (PFN_vkVoidFunction)fn
        HOOK(vkAllocateMemory); HOOK(vkFreeMemory); HOOK(vkCreateImage); HOOK(vkCreateBuffer);
        HOOK(vkBindImageMemory); HOOK(vkBindBufferMemory); HOOK(vkCreateDescriptorPool);
        HOOK(vkDestroyDescriptorPool); HOOK(vkCreateSwapchainKHR); HOOK(vkGetSwapchainImagesKHR);
        HOOK(vkQueuePresentKHR); HOOK(vkCreateDescriptorSetLayout); HOOK(vkAllocateDescriptorSets);
        HOOK(vkResetDescriptorPool);
#undef HOOK
        if (!strcmp(name, "vkSetDebugUtilsObjectNameEXT")) {
            real_name = (PFN_vkSetDebugUtilsObjectNameEXT)real_vkGetDeviceProcAddr(device, name);
            return (PFN_vkVoidFunction)set_name;
        }
    }
    return real_vkGetDeviceProcAddr(device, name);
}

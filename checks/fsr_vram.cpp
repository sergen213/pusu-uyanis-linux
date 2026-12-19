// FSR video memory bound without a window (docs/FSR.md "Video memory"). Creates AMD's upscaler alone and with
// optical flow and frame interpolation for the Performance preset at 1920x1080 and 3840x2160 output, and fails
// when this process's device-local heap usage (VK_EXT_memory_budget) grows by more than AMD documents for that
// output plus 32 MiB. AMD's figures (FSR 3.1 manual, Radeon RX 7900 XTX, DirectX 12, Performance) cover the
// effects' images; the 32 MiB covers what Vulkan adds on top: the backend's descriptor pool (2 MiB with the
// pool sized for the built effects), compiled shaders and allocation rounding. With AMD's original pool RADV
// reserved 1000 MiB (upscaling) or 2000 MiB (frame generation) more, so that regression fails every case.
// Exit 77 (skipped) without a Vulkan device that supports FSR frame generation and the memory budget query.
#include "fsr_vk.hpp"
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {
struct Case { VkExtent2D display; bool generate; double documented_mb; };
// Upscaler and frame generation columns of AMD's memory table, Performance preset.
constexpr Case cases[]{
    {{1920, 1080}, false, 63.72}, {{1920, 1080}, true, 63.72 + 56.72},
    {{3840, 2160}, false, 237.26}, {{3840, 2160}, true, 237.26 + 189.88},
};
constexpr double slack_mib = 32;

bool has_extension(VkPhysicalDevice physical, const char* name) {
    std::uint32_t count{};
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> list(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data());
    for (const auto& e : list)
        if (!std::strcmp(e.extensionName, name)) return true;
    return false;
}
double device_local_mib(VkPhysicalDevice physical) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &budget};
    vkGetPhysicalDeviceMemoryProperties2(physical, &properties);
    VkDeviceSize used{};
    for (std::uint32_t i = 0; i < properties.memoryProperties.memoryHeapCount; ++i)
        if (properties.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) used += budget.heapUsage[i];
    return double(used) / (1 << 20);
}
}

int main() {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &app;
    VkInstance instance{};
    if (vkCreateInstance(&instance_info, nullptr, &instance) != VK_SUCCESS) {
        std::puts("skipped: no Vulkan instance");
        return 77;
    }
    std::uint32_t count{};
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    VkPhysicalDevice physical{};
    std::uint32_t family{};
    for (auto candidate : devices) {
        if (!pusu::Fsr3Upscaler::frame_generation_supported(candidate, VK_FORMAT_R8G8B8A8_UNORM, nullptr) ||
            !has_extension(candidate, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
            continue;
        std::uint32_t families{};
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, nullptr);
        std::vector<VkQueueFamilyProperties> list(families);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, list.data());
        for (std::uint32_t i = 0; i < families && !physical; ++i)
            if ((list[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
                physical = candidate;
                family = i;
            }
        if (physical) break;
    }
    if (!physical) {
        std::puts("skipped: no Vulkan device with FSR frame generation and VK_EXT_memory_budget");
        vkDestroyInstance(instance, nullptr);
        return 77;
    }
    const float priority = 1;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkPhysicalDeviceFeatures features{};
    pusu::Fsr3Upscaler::enable_features(physical, features);
    const char* extension = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue;
    device_info.pEnabledFeatures = &features;
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = &extension;
    VkDevice device{};
    if (vkCreateDevice(physical, &device_info, nullptr, &device) != VK_SUCCESS) {
        vkDestroyInstance(instance, nullptr);
        throw std::runtime_error("Cannot create the Vulkan device");
    }
    int failures = 0;
    try {
        for (const auto& c : cases) {
            const auto render = pusu::Fsr3Upscaler::render_extent(c.display, "performance");
            const double before = device_local_mib(physical);
            double grown;
            {
                pusu::Fsr3Upscaler fsr(physical, device, render, c.display, true,
                                       c.generate ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_UNDEFINED);
                if (fsr.generates() != c.generate) throw std::runtime_error("FSR frame generation state differs");
                grown = device_local_mib(physical) - before;
            }
            const double bound = c.documented_mb * 1e6 / (1 << 20) + slack_mib;
            const bool ok = grown <= bound;
            failures += !ok;
            std::printf("%s %ux%u %s: %.1f MiB of video memory, bound %.1f MiB\n", ok ? "ok" : "FAIL", c.display.width,
                        c.display.height, c.generate ? "upscaling + frame generation" : "upscaling", grown, bound);
        }
    } catch (...) {
        vkDestroyDevice(device, nullptr);
        vkDestroyInstance(instance, nullptr);
        throw;
    }
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    return failures ? 1 : 0;
}

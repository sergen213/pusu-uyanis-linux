#pragma once
#include <vulkan/vulkan.h>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

namespace pusu {
class Fsr3Upscaler {
public:
    static VkExtent2D render_extent(VkExtent2D display, std::string_view quality);
    static bool supported(VkPhysicalDevice,const char** why);
    static bool frame_generation_supported(VkPhysicalDevice,VkFormat,const char** why);
    static void enable_features(VkPhysicalDevice,VkPhysicalDeviceFeatures&);
    Fsr3Upscaler(VkPhysicalDevice,VkDevice,VkExtent2D render,VkExtent2D display,bool hdr,
                 VkFormat generation_format=VK_FORMAT_UNDEFINED);
    ~Fsr3Upscaler();
    VkExtent2D render() const {return render_;}
    bool generates() const;
    std::array<float,2> jitter(std::uint64_t frame) const;
    struct Image { VkImage image; VkFormat format; VkExtent2D extent; VkImageUsageFlags usage; };
    // Sampled layout on entry and return. Motion is previous UV minus current UV.
    struct Dispatch {
        VkCommandBuffer command;
        Image color,depth,motion,reactive,output;
        std::array<float,2> jitter;
        float frame_ms,sharpness,near_plane,far_plane,fov_y;
        bool reset;
    };
    void dispatch(const Dispatch&);
    // HUD-free SDR source stays in sampled layout. Output stays in GENERAL.
    struct Interpolation {
        VkCommandBuffer command;
        Image source,output;
        float frame_ms,near_plane,far_plane,fov_y;
        bool reset;
        std::uint64_t frame;
        std::function<void()> after_flow;
    };
    void interpolate(const Interpolation&);
private:
    struct Context;
    std::unique_ptr<Context> context_;
    VkExtent2D render_,display_;
};
}

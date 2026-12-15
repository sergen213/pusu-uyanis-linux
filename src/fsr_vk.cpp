#include "fsr_vk.hpp"
#include "settings.hpp"
#include <algorithm>
#include <stdexcept>

#ifndef PUSU_FSR3
namespace pusu {
namespace { constexpr auto unavailable="AMD FSR 3.1.6 disabled at build time (DXC required)"; }
struct Fsr3Upscaler::Context {};
VkExtent2D Fsr3Upscaler::render_extent(VkExtent2D,std::string_view){throw std::runtime_error(unavailable);}
bool Fsr3Upscaler::supported(VkPhysicalDevice,const char** why) { if(why)*why=unavailable;return false; }
bool Fsr3Upscaler::frame_generation_supported(VkPhysicalDevice p,VkFormat,const char** why) {return supported(p,why);}
void Fsr3Upscaler::enable_features(VkPhysicalDevice,VkPhysicalDeviceFeatures&) {}
Fsr3Upscaler::Fsr3Upscaler(VkPhysicalDevice,VkDevice,VkExtent2D,VkExtent2D,bool,VkFormat){throw std::runtime_error(unavailable);}
Fsr3Upscaler::~Fsr3Upscaler()=default;
std::array<float,2> Fsr3Upscaler::jitter(std::uint64_t) const {throw std::runtime_error(unavailable);}
void Fsr3Upscaler::dispatch(const Dispatch&) {throw std::runtime_error(unavailable);}
void Fsr3Upscaler::interpolate(const Interpolation&) {throw std::runtime_error(unavailable);}
bool Fsr3Upscaler::generates() const {return false;}
}
#else
#include <backend/vk/ffx_vk.h>
#include <upscalers/fsr3/internal/ffx_fsr3upscaler_shaderblobs.h>
#include <framegeneration/fsr3/internal/ffx_frameinterpolation_shaderblobs.h>
#include <framegeneration/fsr3/internal/ffx_opticalflow_shaderblobs.h>
#include <vector>

namespace {
#include "fsr_shaders.hpp"

template<typename Pass, size_t N>
FfxErrorCode select_shader(const FfxShaderBlob (&table)[N],Pass id,FfxShaderBlob* out) {
    if(static_cast<size_t>(id)>=N||!out)return static_cast<FfxErrorCode>(FFX_ERROR_INVALID_ARGUMENT);
    *out=table[id];
    return FFX_OK;
}
}
FfxErrorCode fsr3UpscalerGetPermutationBlobByIndex(FfxFsr3UpscalerPass pass,uint32_t options,FfxShaderBlob* out) {
    // HDR_COLOR_INPUT is bit 1. ACCUMULATE_SHARPEN has its own table entry.
    return select_shader((options&2)?fsr3upscaler1:fsr3upscaler0,pass,out);
}
FfxErrorCode frameInterpolationGetPermutationBlobByIndex(FfxFrameInterpolationPass pass,uint32_t,FfxShaderBlob* out) {
    return select_shader(frameinterpolation0,pass,out);
}
FfxErrorCode opticalflowGetPermutationBlobByIndex(FfxOpticalflowPass pass,uint32_t,FfxShaderBlob* out) {
    return select_shader(opticalflow0,pass,out);
}

namespace pusu {
namespace {
void check(FfxErrorCode error,const char* action) {
    if(error!=FFX_OK)throw std::runtime_error(std::string("FSR 3.1.6 ")+action+" failed ("+std::to_string(error)+")");
}
FfxApiDimensions2D dimensions(VkExtent2D extent) { return {extent.width,extent.height}; }
FfxApiResource image(Fsr3Upscaler::Image view,FfxApiResourceState state=FFX_API_RESOURCE_STATE_COMPUTE_READ) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType=VK_IMAGE_TYPE_2D;
    info.extent={view.extent.width,view.extent.height,1};
    info.arrayLayers=info.mipLevels=1;
    info.format=view.format;
    info.usage=view.usage;
    return ffxGetResourceVK(view.image,ffxGetImageResourceDescriptionVK(view.image,info),nullptr,state);
}
// SDK dispatches restore input layouts. Shared depth, flow and color cross SDK
// effect contexts on this queue, including the copy of the previous SDR image.
void publish(VkCommandBuffer cmd) {
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0,1,&barrier,0,nullptr,0,nullptr);
}
}
VkExtent2D Fsr3Upscaler::render_extent(VkExtent2D display,std::string_view quality) {
    const auto mode=std::ranges::find(fsr_modes,quality)-fsr_modes.begin();
    VkExtent2D size{};
    check(ffxFsr3UpscalerGetRenderResolutionFromQualityMode(&size.width,&size.height,
        display.width,display.height,static_cast<FfxApiUpscaleQualityMode>(mode)),"quality preset");
    return {std::max(1u,size.width),std::max(1u,size.height)};
}
bool Fsr3Upscaler::supported(VkPhysicalDevice p,const char** why) {
    VkPhysicalDeviceFeatures f{};
    vkGetPhysicalDeviceFeatures(p,&f);
    const char* reason=!f.shaderStorageImageReadWithoutFormat||!f.shaderStorageImageWriteWithoutFormat?
        "FSR requires formatless storage image loads and stores":nullptr;
    if(why)*why=reason;
    return !reason;
}
bool Fsr3Upscaler::frame_generation_supported(VkPhysicalDevice p,VkFormat format,const char** why) {
    if(!supported(p,why))return false;
    VkPhysicalDeviceSubgroupProperties subgroup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&subgroup};
    vkGetPhysicalDeviceProperties2(p,&properties);
    VkFormatProperties formats{};
    vkGetPhysicalDeviceFormatProperties(p,format,&formats);
    constexpr auto required=VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    const char* reason=!(subgroup.supportedStages&VK_SHADER_STAGE_COMPUTE_BIT)||
        !(subgroup.supportedOperations&VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)?"FSR optical flow needs subgroup arithmetic":
        (formats.optimalTilingFeatures&required)!=required?"FSR interpolation format unavailable":nullptr;
    if(why)*why=reason;
    return !reason;
}
void Fsr3Upscaler::enable_features(VkPhysicalDevice p,VkPhysicalDeviceFeatures& f) {
    if(supported(p,nullptr))f.shaderStorageImageReadWithoutFormat=f.shaderStorageImageWriteWithoutFormat=VK_TRUE;
}

struct Fsr3Upscaler::Context {
    std::vector<unsigned char> storage;
    FfxInterface api{};
    uint32_t owner{};
    bool shared{},up{},flow{},interpolation{};
    uint64_t previous{};
    bool valid{};
    alignas(16) FfxFsr3UpscalerContext upscale{};
    alignas(16) FfxOpticalflowContext optical{};
    alignas(16) FfxFrameInterpolationContext generate{};
    enum Slot {depth,motion,reconstructed,vectors,scene_change,count};
    FfxResourceInternal resources[count]{};
    unsigned created{};
    void allocate(Slot slot,const FfxCreateResourceDescription& desc) {
        check(api.fpCreateResource(&api,&desc,owner,&resources[slot]),"shared allocation");
        ++created;
    }
    FfxApiResource resource(Slot slot) {return api.fpGetResource(&api,resources[slot]);}
    ~Context() {
        if(interpolation)ffxFrameInterpolationContextDestroy(&generate);
        if(flow)ffxOpticalflowContextDestroy(&optical);
        if(up)ffxFsr3UpscalerContextDestroy(&upscale);
        while(created)api.fpDestroyResource(&api,resources[--created],owner);
        if(shared)api.fpDestroyBackendContext(&api,owner);
    }
};

Fsr3Upscaler::Fsr3Upscaler(VkPhysicalDevice p,VkDevice device,VkExtent2D render,VkExtent2D display,bool hdr,VkFormat format)
    :context_(std::make_unique<Context>()),render_(render),display_(display) {
    auto& c=*context_;
    const bool generate=format!=VK_FORMAT_UNDEFINED;
    const char* reason=nullptr;
    if(!(generate?frame_generation_supported(p,format,&reason):supported(p,&reason)))throw std::runtime_error(reason);
    const size_t contexts=generate?4:2;
    c.storage.resize(ffxGetScratchMemorySizeVK(p,contexts));
    VkDeviceContext vk{device,p,vkGetDeviceProcAddr};
    check(ffxGetInterfaceVK(&c.api,ffxGetDeviceVK(&vk),c.storage.data(),c.storage.size(),contexts),"Vulkan interface");
    check(c.api.fpCreateBackendContext(&c.api,FFX_EFFECT_SHAREDAPIBACKEND,nullptr,&c.owner),"shared context");
    c.shared=true;
    FfxFsr3UpscalerContextDescription desc{};
    desc.flags=FFX_FSR3UPSCALER_ENABLE_DEPTH_INFINITE;
    if(hdr)desc.flags|=FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE;
    desc.maxRenderSize=dimensions(render);
    desc.maxUpscaleSize=dimensions(display);
    desc.backendInterface=c.api;
    check(ffxFsr3UpscalerContextCreate(&c.upscale,&desc),"upscaler creation");
    c.up=true;
    FfxFsr3UpscalerSharedResourceDescriptions outputs{};
    check(ffxFsr3UpscalerGetSharedResourceDescriptions(&c.upscale,&outputs),"shared depth/motion");
    c.allocate(Context::depth,outputs.dilatedDepth);
    c.allocate(Context::motion,outputs.dilatedMotionVectors);
    c.allocate(Context::reconstructed,outputs.reconstructedPrevNearestDepth);
    if(!generate)return;
    FfxOpticalflowContextDescription optical{};
    optical.resolution=dimensions(display);
    optical.backendInterface=c.api;
    check(ffxOpticalflowContextCreate(&c.optical,&optical),"optical flow creation");
    c.flow=true;
    FfxOpticalflowSharedResourceDescriptions flow{};
    check(ffxOpticalflowGetSharedResourceDescriptions(&c.optical,&flow),"shared optical flow");
    c.allocate(Context::vectors,flow.opticalFlowVector);
    c.allocate(Context::scene_change,flow.opticalFlowSCD);
    FfxFrameInterpolationContextDescription middle{};
    middle.flags=FFX_FRAMEINTERPOLATION_ENABLE_DEPTH_INFINITE;
    middle.maxRenderSize=dimensions(render);
    middle.displaySize=dimensions(display);
    middle.backBufferFormat=middle.previousInterpolationSourceFormat=ffxGetSurfaceFormatVK(format);
    middle.backendInterface=c.api;
    check(ffxFrameInterpolationContextCreate(&c.generate,&middle),"frame interpolation creation");
    c.interpolation=true;
}
Fsr3Upscaler::~Fsr3Upscaler()=default;
bool Fsr3Upscaler::generates() const {return context_->interpolation;}
std::array<float,2> Fsr3Upscaler::jitter(std::uint64_t frame) const {
    int phases=ffxFsr3UpscalerGetJitterPhaseCount(render_.width,display_.width);
    if(phases<=0)throw std::runtime_error("Invalid FSR jitter phase count");
    std::array<float,2> offset;
    check(ffxFsr3UpscalerGetJitterOffset(&offset[0],&offset[1],frame%phases,phases),"jitter");
    return offset;
}
void Fsr3Upscaler::dispatch(const Dispatch& frame) {
    auto& c=*context_;
    FfxFsr3UpscalerDispatchDescription d{};
    d.commandList=ffxGetCommandListVK(frame.command);
    d.color=image(frame.color);
    d.depth=image(frame.depth);
    d.motionVectors=image(frame.motion);
    d.reactive=image(frame.reactive);
    d.output=image(frame.output);
    d.dilatedDepth=c.resource(Context::depth);
    d.dilatedMotionVectors=c.resource(Context::motion);
    d.reconstructedPrevNearestDepth=c.resource(Context::reconstructed);
    d.jitterOffset={frame.jitter[0],frame.jitter[1]};
    d.motionVectorScale={float(render_.width),float(render_.height)};
    d.renderSize=dimensions(render_);
    d.upscaleSize=dimensions(display_);
    d.enableSharpening=frame.sharpness>0;
    d.sharpness=frame.sharpness;
    d.frameTimeDelta=frame.frame_ms;
    d.preExposure=1;
    d.reset=frame.reset;
    d.cameraNear=frame.near_plane;
    d.cameraFar=frame.far_plane;
    d.cameraFovAngleVertical=frame.fov_y;
    d.viewSpaceToMetersFactor=1;
    publish(frame.command);
    check(ffxFsr3UpscalerContextDispatch(&c.upscale,&d),"upscale");
    publish(frame.command);
    if(frame.reset)c.valid=false;
}
void Fsr3Upscaler::interpolate(const Interpolation& frame) {
    auto& c=*context_;
    if(!generates())throw std::runtime_error("FSR interpolation context disabled");
    FfxOpticalflowDispatchDescription flow{};
    flow.commandList=ffxGetCommandListVK(frame.command);
    flow.color=image(frame.source);
    flow.opticalFlowVector=c.resource(Context::vectors);
    flow.opticalFlowSCD=c.resource(Context::scene_change);
    flow.reset=frame.reset||!c.valid||frame.frame!=c.previous+1;
    flow.backbufferTransferFunction=FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
    flow.minMaxLuminance={0,1};
    publish(frame.command);
    check(ffxOpticalflowContextDispatch(&c.optical,&flow),"optical flow");
    publish(frame.command);
    if(frame.after_flow)frame.after_flow();
    FfxFrameInterpolationDispatchDescription d{};
    d.commandList=flow.commandList;
    d.displaySize=dimensions(display_);
    d.renderSize=dimensions(render_);
    d.currentBackBuffer=flow.color;
    d.output=image(frame.output,FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.interpolationRect={0,0,int(display_.width),int(display_.height)};
    // Refresh after optical flow consumed the first-use undefined flags.
    d.opticalFlowVector=c.resource(Context::vectors);
    d.opticalFlowSceneChangeDetection=c.resource(Context::scene_change);
    d.opticalFlowBlockSize=8;
    d.opticalFlowScale={1.f/display_.width,1.f/display_.height};
    d.cameraNear=frame.near_plane;
    d.cameraFar=frame.far_plane;
    d.cameraFovAngleVertical=frame.fov_y;
    d.viewSpaceToMetersFactor=1;
    d.frameTimeDelta=frame.frame_ms;
    d.reset=flow.reset;
    d.backBufferTransferFunction=FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
    d.minMaxLuminance[1]=1;
    d.frameID=frame.frame;
    d.dilatedDepth=c.resource(Context::depth);
    d.dilatedMotionVectors=c.resource(Context::motion);
    d.reconstructedPrevDepth=c.resource(Context::reconstructed);
    check(ffxFrameInterpolationDispatch(&c.generate,&d),"frame interpolation");
    publish(frame.command);
    c.valid=true;
    c.previous=frame.frame;
}
}
#endif

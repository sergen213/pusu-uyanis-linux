#include "renderer_vulkan_private.hpp"
#include "loading_trace.hpp"
#include <SDL.h>
#include <SDL_vulkan.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <locale>
#include <stdexcept>
#include <string>
#include <thread>

namespace pusu {
namespace {
using namespace vk_detail;
void checked(VkResult result,const char* operation) {
    if(result==VK_SUCCESS)return;
    const char* reason=result==VK_ERROR_DEVICE_LOST?"device lost":result==VK_ERROR_SURFACE_LOST_KHR?"surface lost":nullptr;
    throw std::runtime_error(std::string("Vulkan ")+operation+": "+(reason?reason:std::to_string(result)));
}
VkDeviceSize aligned(VkDeviceSize value,VkDeviceSize alignment) {
    alignment=std::max<VkDeviceSize>(alignment,1);
    const auto remainder=value%alignment;
    if(!remainder)return value;
    const auto extra=alignment-remainder;
    if(value>std::numeric_limits<VkDeviceSize>::max()-extra)throw std::runtime_error("Vulkan upload alignment overflow");
    return value+extra;
}
VkInstance make_instance(SDL_Window* window) {
    if(!window)throw std::runtime_error("Vulkan requires an SDL Vulkan window");
    unsigned count{};
    if(!SDL_Vulkan_GetInstanceExtensions(window,&count,nullptr))throw std::runtime_error(SDL_GetError());
    std::vector<const char*> extensions(count);
    if(!SDL_Vulkan_GetInstanceExtensions(window,&count,extensions.data()))throw std::runtime_error(SDL_GetError());
    std::uint32_t version=VK_API_VERSION_1_0;
    const auto enumerate=reinterpret_cast<PFN_vkEnumerateInstanceVersion>(vkGetInstanceProcAddr(nullptr,"vkEnumerateInstanceVersion"));
    if(enumerate)checked(enumerate(&version),"query loader version");
    if(version<VK_API_VERSION_1_2)throw std::runtime_error("Vulkan 1.2 loader required");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName="Pusu: Uyanış";app.applicationVersion=VK_MAKE_VERSION(1,0,0);app.pEngineName="Pusu native";app.apiVersion=VK_API_VERSION_1_2;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};info.pApplicationInfo=&app;
    info.enabledExtensionCount=count;info.ppEnabledExtensionNames=extensions.data();
    VkInstance result{};checked(vkCreateInstance(&info,nullptr,&result),"create instance");return result;
}
struct Candidate {
    std::uint32_t timestamp_bits{};
    bool memory_budget{};
    VkPhysicalDevice physical{};VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceFeatures features{};std::uint32_t graphics{},present{};
    VkFormat depth{VK_FORMAT_UNDEFINED};bool rays{};
    VulkanCapabilities caps;
};
std::vector<VkPresentModeKHR> surface_modes(VkPhysicalDevice physical,VkSurfaceKHR surface) {
    std::uint32_t count{};checked(vkGetPhysicalDeviceSurfacePresentModesKHR(physical,surface,&count,nullptr),"query present modes");
    std::vector<VkPresentModeKHR> modes(count);checked(vkGetPhysicalDeviceSurfacePresentModesKHR(physical,surface,&count,modes.data()),"query present modes");modes.resize(count);return modes;
}
std::vector<VkSurfaceFormatKHR> surface_formats(VkPhysicalDevice physical,VkSurfaceKHR surface) {
    std::uint32_t count{};checked(vkGetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&count,nullptr),"query surface formats");
    std::vector<VkSurfaceFormatKHR> formats(count);checked(vkGetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&count,formats.data()),"query surface formats");formats.resize(count);return formats;
}
VkSurfaceFormatKHR choose_format(VkPhysicalDevice physical,VkSurfaceKHR surface) {
    const auto formats=surface_formats(physical,surface);
    constexpr VkFormat choices[]{VK_FORMAT_B8G8R8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_B8G8R8A8_SRGB,VK_FORMAT_R8G8B8A8_SRGB};
    for(const auto wanted:choices)for(const auto& format:formats)
        if(format.colorSpace==VK_COLOR_SPACE_SRGB_NONLINEAR_KHR&&(format.format==wanted||format.format==VK_FORMAT_UNDEFINED))return {wanted,format.colorSpace};
    throw std::runtime_error("Vulkan surface has no supported SDR RGBA8 SRGB_NONLINEAR format");
}
bool format_support(VkPhysicalDevice physical,VkFormat format,VkFormatFeatureFlags flags) {
    VkFormatProperties properties{};vkGetPhysicalDeviceFormatProperties(physical,format,&properties);
    return (properties.optimalTilingFeatures&flags)==flags;
}
Candidate select_device(VkInstance instance,VkSurfaceKHR surface) {
    std::uint32_t count{};checked(vkEnumeratePhysicalDevices(instance,&count,nullptr),"enumerate physical devices");
    std::vector<VkPhysicalDevice> devices(count);checked(vkEnumeratePhysicalDevices(instance,&count,devices.data()),"enumerate physical devices");
    Candidate best;int best_score=-1;
    for(const auto physical:devices) {
        Candidate current;current.physical=physical;vkGetPhysicalDeviceProperties(physical,&current.properties);
        if(current.properties.apiVersion<VK_API_VERSION_1_2)continue;
        std::uint32_t extension_count{};checked(vkEnumerateDeviceExtensionProperties(physical,nullptr,&extension_count,nullptr),"query device extensions");
        std::vector<VkExtensionProperties> extensions(extension_count);
        checked(vkEnumerateDeviceExtensionProperties(physical,nullptr,&extension_count,extensions.data()),"query device extensions");
        const auto has=[&](const char* name){return std::any_of(extensions.begin(),extensions.end(),[&](const auto& ext){return std::strcmp(ext.extensionName,name)==0;});};
        if(!has(VK_KHR_SWAPCHAIN_EXTENSION_NAME))continue;
        const bool ray_extensions=has(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME)&&has(VK_KHR_RAY_QUERY_EXTENSION_NAME)&&has(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        VkPhysicalDeviceRayQueryFeaturesKHR ray{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
        VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};features.pNext=&features12;
        if(ray_extensions){features12.pNext=&acceleration;acceleration.pNext=&ray;}
        vkGetPhysicalDeviceFeatures2(physical,&features);current.features=features.features;
        const auto& limits=current.properties.limits;
        if(!features12.descriptorIndexing||!features12.bufferDeviceAddress||!features12.runtimeDescriptorArray||!features12.shaderSampledImageArrayNonUniformIndexing||!features12.descriptorBindingPartiallyBound||!features.features.shaderInt64||!features.features.shaderSampledImageArrayDynamicIndexing)continue;
        if(limits.maxPerStageDescriptorSamplers<19||limits.maxDescriptorSetSamplers<19||limits.maxPerStageDescriptorSampledImages<4||limits.maxDescriptorSetSampledImages<4||limits.maxPerStageDescriptorStorageBuffers<6||limits.maxDescriptorSetStorageBuffers<6||limits.maxPerStageDescriptorUniformBuffers<1||limits.maxPerStageResources<30)continue;
        std::uint32_t family_count{};vkGetPhysicalDeviceQueueFamilyProperties(physical,&family_count,nullptr);
        std::vector<VkQueueFamilyProperties> families(family_count);vkGetPhysicalDeviceQueueFamilyProperties(physical,&family_count,families.data());
        current.graphics=invalid_id;current.present=invalid_id;
        for(std::uint32_t i=0;i<family_count;++i) {
            if(!families[i].queueCount)continue;
            VkBool32 present{};checked(vkGetPhysicalDeviceSurfaceSupportKHR(physical,i,surface,&present),"query queue presentation");
            const bool graphics=(families[i].queueFlags&VK_QUEUE_GRAPHICS_BIT)!=0;
            if(graphics&&present){current.graphics=i;current.present=i;break;}
            if(graphics&&current.graphics==invalid_id)current.graphics=i;
            if(present&&current.present==invalid_id)current.present=i;
        }
        if(current.graphics==invalid_id||current.present==invalid_id)continue;
        current.timestamp_bits=families[current.graphics].timestampValidBits;
        current.memory_budget=has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        VkSurfaceCapabilitiesKHR surface_caps{};checked(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical,surface,&surface_caps),"query surface capabilities");
        if(!(surface_caps.supportedUsageFlags&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))continue;
        const auto formats=surface_formats(physical,surface);
        if(std::none_of(formats.begin(),formats.end(),[](const auto& f){return f.colorSpace==VK_COLOR_SPACE_SRGB_NONLINEAR_KHR&&(f.format==VK_FORMAT_UNDEFINED||f.format==VK_FORMAT_B8G8R8A8_UNORM||f.format==VK_FORMAT_R8G8B8A8_UNORM||f.format==VK_FORMAT_B8G8R8A8_SRGB||f.format==VK_FORMAT_R8G8B8A8_SRGB);}))continue;
        const auto modes=surface_modes(physical,surface);if(modes.empty())continue;
        constexpr auto color_flags=VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if(!format_support(physical,VK_FORMAT_R16G16B16A16_SFLOAT,color_flags)||!format_support(physical,VK_FORMAT_R8G8B8A8_UNORM,color_flags))continue;
        for(const auto depth:{VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT})if(format_support(physical,depth,VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)){current.depth=depth;break;}
        if(current.depth==VK_FORMAT_UNDEFINED)continue;
        VkImageFormatProperties color_properties{},depth_properties{};
        if(vkGetPhysicalDeviceImageFormatProperties(physical,VK_FORMAT_R16G16B16A16_SFLOAT,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,0,&color_properties)!=VK_SUCCESS||vkGetPhysicalDeviceImageFormatProperties(physical,current.depth,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,0,&depth_properties)!=VK_SUCCESS)continue;
        const auto sample_counts=color_properties.sampleCounts&depth_properties.sampleCounts&limits.framebufferColorSampleCounts&limits.framebufferDepthSampleCounts&limits.framebufferStencilSampleCounts;
        if(!(sample_counts&VK_SAMPLE_COUNT_1_BIT))continue;
        current.rays=ray_extensions&&acceleration.accelerationStructure&&ray.rayQuery&&(families[current.graphics].queueFlags&VK_QUEUE_COMPUTE_BIT)&&limits.maxPerStageResources>=31;
        if(current.rays) {
            VkPhysicalDeviceAccelerationStructurePropertiesKHR as{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
            VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};properties.pNext=&as;vkGetPhysicalDeviceProperties2(physical,&properties);
            current.rays=as.maxPerStageDescriptorAccelerationStructures>=1&&as.maxDescriptorSetAccelerationStructures>=1&&as.maxGeometryCount&&as.maxPrimitiveCount&&as.maxInstanceCount;
        }
        auto& caps=current.caps;caps.available=true;caps.hardware_ray_tracing=current.rays;caps.ray_shadows=current.rays;caps.ray_reflections=current.rays;caps.ray_area_lights=caps.ray_contacts=caps.ray_gi=caps.ray_ao=current.rays;
        VkImageFormatProperties ao_format{};
        caps.temporal_upscale=vkGetPhysicalDeviceImageFormatProperties(physical,
            VK_FORMAT_R32G32B32A32_SFLOAT,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,0,&ao_format)==VK_SUCCESS;
        caps.ray_ao_filter=current.rays&&caps.temporal_upscale;
        const char* reason{};
        constexpr auto guide=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
        caps.fsr_upscale=(families[current.graphics].queueFlags&VK_QUEUE_COMPUTE_BIT)&&
            current.features.independentBlend&&limits.maxColorAttachments>=2&&
            format_support(physical,VK_FORMAT_R16G16_SFLOAT,guide)&&
            format_support(physical,VK_FORMAT_R8_UNORM,guide|VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)&&
            format_support(physical,VK_FORMAT_D32_SFLOAT,VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)&&
            format_support(physical,VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)&&
            Fsr3Upscaler::supported(physical,&reason);
        caps.fsr_frame_generation=caps.fsr_upscale&&Fsr3Upscaler::frame_generation_supported(physical,VK_FORMAT_R8G8B8A8_UNORM,&reason);
        caps.bloom=true;caps.gamma=true;caps.hdr_tonemapping=true;caps.vsync=std::find(modes.begin(),modes.end(),VK_PRESENT_MODE_FIFO_KHR)!=modes.end();
        caps.msaa_values.push_back(0);
        for(const int samples:{2,4,8,16})if(sample_counts&static_cast<VkSampleCountFlagBits>(samples))caps.msaa_values.push_back(samples);
        caps.max_msaa=caps.msaa_values.back();caps.msaa=caps.max_msaa>0;caps.anisotropy_values.push_back(1);
        if(features.features.samplerAnisotropy)for(const int value:{2,4,8,16})if(float(value)<=limits.maxSamplerAnisotropy)caps.anisotropy_values.push_back(value);
        caps.max_anisotropy=caps.anisotropy_values.back();caps.anisotropy=caps.anisotropy_values.size()>1;
        for(const auto mode:modes)switch(mode){case VK_PRESENT_MODE_FIFO_KHR:caps.present_modes.emplace_back("fifo");break;case VK_PRESENT_MODE_IMMEDIATE_KHR:caps.present_modes.emplace_back("immediate");break;case VK_PRESENT_MODE_MAILBOX_KHR:caps.present_modes.emplace_back("mailbox");break;case VK_PRESENT_MODE_FIFO_RELAXED_KHR:caps.present_modes.emplace_back("fifo_relaxed");break;default:break;}
        switch(current.properties.vendorID){case 0x1002:caps.vendor="AMD";break;case 0x10de:caps.vendor="NVIDIA";break;case 0x8086:caps.vendor="Intel";break;default:caps.vendor="PCI vendor "+std::to_string(current.properties.vendorID);break;}
        caps.renderer=current.properties.deviceName;const auto version=current.properties.apiVersion;
        caps.version="Vulkan "+std::to_string(VK_VERSION_MAJOR(version))+"."+std::to_string(VK_VERSION_MINOR(version))+"."+std::to_string(VK_VERSION_PATCH(version))+"; driver "+std::to_string(current.properties.driverVersion);
        // Query and construction deliberately use this one preference, independent of saved settings.
        const int score=(current.rays?1000:0)+(current.properties.deviceType==VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU?100:current.properties.deviceType==VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU?50:0);
        if(score>best_score){best=std::move(current);best_score=score;}
    }
    if(!best.physical)throw std::runtime_error("No presentable Vulkan 1.2 device supports the native descriptor/BDA/float-target baseline (including 19 samplers)");
    return best;
}
}

VulkanCapabilities query_vulkan_capabilities(SDL_Window* window) {
    VkInstance instance{};VkSurfaceKHR surface{};VulkanCapabilities caps;
    try {
        instance=make_instance(window);
        if(!SDL_Vulkan_CreateSurface(window,instance,&surface))throw std::runtime_error(SDL_GetError());
        caps=select_device(instance,surface).caps;
    }catch(const std::exception& error){caps={};caps.error=error.what();}
    if(surface)vkDestroySurfaceKHR(instance,surface,nullptr);
    if(instance)vkDestroyInstance(instance,nullptr);
    return caps;
}

// Metadata belongs to the primary submission's fence slot, even when its image
// is an interpolated midpoint and the native present uses the other slot.
struct VulkanRenderer::State::GpuCsv {
    using Clock=std::chrono::steady_clock;
    static constexpr unsigned query_count=6;
    // Host intervals belong to the primary submission, even when an
    // interpolated presentation advances the current slot before finish().
    enum CpuStage { loop, retire, resources, acquire, geometry, acceleration, upload,
                    guide, world, post, submit, before_present, present, stage_count };
    using Marks=std::array<Clock::time_point,stage_count>;
    Marks marks{};
    struct Row {
        std::uint64_t serial{},generation{},native{};
        double frame_ms{};
        VkDeviceSize vram{};
        VkExtent2D internal{},output{};
        std::array<int,26> features{};
        Marks cpu{};
        double loop_ms{};
    };
    std::array<Row,std::tuple_size_v<decltype(State::frames)>> rows{};
    std::ofstream file;
    bool memory_budget{};
    Clock::time_point last_present{};
    std::uint64_t last_generation{};

    GpuCsv(const char* path,bool budget):file(path),memory_budget(budget) {
        file.imbue(std::locale::classic());
        file<<std::fixed<<"native,submission,generation,frame_ms,gpu_main_ms,as_ms,setup_ms,guide_ms,world_ms,post_ms,"
            "vram_mib,internal_width,internal_height,output_width,output_height,replay,generated,fsr,msaa,vsync,"
            "rt,quality,debug,samples,shadows,ao,gi,bounce2,contacts,ao_filter,gi_filter,reflections,sun,area_lights,"
            "volume,hdr,sky,auto_exposure,bloom,guide,temporal_upscale,"
            "cpu_loop_ms,cpu_retire_ms,cpu_resources_ms,cpu_acquire_ms,cpu_geometry_ms,cpu_as_ms,"
            "cpu_upload_ms,cpu_guide_ms,cpu_world_ms,cpu_post_ms,cpu_submit_ms,cpu_before_present_ms,cpu_present_ms\n";
    }
    void submitted(const State& s,const RenderScene& scene) {
        auto& row=rows[s.frame_index];
        const auto& gpu=s.gpu_frame;
        const auto& cfg=s.settings;
        const auto flags=s.rt_enabled?gpu.flags[1]:0u;
        const bool physical=s.rt_enabled&&cfg.rt_quality>0;
        const int debug=physical?cfg.rt_debug:0;
        row={s.frames[s.frame_index].serial,scene.generation,0,0,0,s.scene_target.extent,s.extent,
             {s.timing,s.generated_pending,s.fsr_active,int(s.samples),cfg.vsync,s.rt_enabled,
              s.rt_enabled?cfg.rt_quality:0,debug,physical?cfg.rt_samples:0,
              bool(flags&1u),bool(flags&2u),bool(flags&4u),bool(flags&64u),bool(flags&8u),bool(flags&32u),
              s.rt_enabled&&gpu.ao[3],s.rt_enabled&&gpu.flags[2],s.rt_enabled&&gpu.flags[3],
              s.rt_enabled&&cfg.ray_area_lights,physical&&gpu.optics[3]>0,cfg.hdr_tonemapping,
              physical&&gpu.optics[2]>0,physical&&cfg.hdr_tonemapping&&cfg.auto_exposure&&!debug,
              cfg.bloom&&!debug,bool(flags&32u)||s.store_scene,s.store_scene&&!debug},marks};
        if(memory_budget) {
            VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
            VkPhysicalDeviceMemoryProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
            props.pNext=&budget;
            vkGetPhysicalDeviceMemoryProperties2(s.physical,&props);
            for(unsigned i=0;i<props.memoryProperties.memoryHeapCount;++i)
                if(props.memoryProperties.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)row.vram+=budget.heapUsage[i];
        }
    }
    void presented(const State& s,unsigned primary,bool ok,Clock::time_point start) {
        auto& row=rows[primary];
        if(!ok||!row.serial||row.native||row.serial!=s.frames[primary].serial) {
            last_present={};
            return;
        }
        row.native=s.frame_counts.native;
        const auto now=Clock::now();
        row.cpu[before_present]=start;
        row.cpu[present]=now;
        if(last_present!=Clock::time_point{}&&last_generation==row.generation) {
            row.frame_ms=std::chrono::duration<double,std::milli>(now-last_present).count();
            row.loop_ms=std::chrono::duration<double,std::milli>(row.cpu[loop]-last_present).count();
        }
        last_present=now;
        last_generation=row.generation;
    }
    // Called only after the usual slot fence or shutdown wait. No query waits.
    VkResult collect(const State& s,unsigned slot,double& total) {
        auto& row=rows[slot];
        std::uint64_t ticks[query_count]{};
        const auto result=vkGetQueryPoolResults(s.device,s.frames[slot].timestamps,0,query_count,sizeof ticks,ticks,
                                                sizeof ticks[0],VK_QUERY_RESULT_64_BIT);
        if(result!=VK_SUCCESS)return result;
        auto ms=[&](unsigned from,unsigned to){
            return double((ticks[to]-ticks[from])&s.timestamp_mask)*s.properties.limits.timestampPeriod/1e6;
        };
        total=ms(0,query_count-1);
        file<<row.native<<','<<row.serial<<','<<row.generation<<',';
        if(row.frame_ms>0)file<<row.frame_ms;
        file<<','<<total;
        for(unsigned i=1;i<query_count;++i)file<<','<<ms(i-1,i);
        file<<',';
        if(memory_budget)file<<double(row.vram)/1048576.0;
        file<<','<<row.internal.width<<','<<row.internal.height<<','<<row.output.width<<','<<row.output.height;
        for(int feature:row.features)file<<','<<feature;
        file<<',';
        if(row.frame_ms>0)file<<row.loop_ms;
        for(unsigned i=1;i<stage_count;++i)
            file<<','<<std::chrono::duration<double,std::milli>(row.cpu[i]-row.cpu[i-1]).count();
        file<<'\n';
        row={};
        return result;
    }
};

VulkanRenderer::State::State(SDL_Window* win,AssetStore& store,MaterialLibrary& library,const Settings& config)
    :window(win),assets(store),materials(library),settings(config) {
    try {
        initialize_device();validate_settings(settings);
        pipeline_cache.initialize(device,properties);
        samples=settings.msaa?static_cast<VkSampleCountFlagBits>(settings.msaa):VK_SAMPLE_COUNT_1_BIT;
        initialize_raster();initialize_quality();initialize_ray_tracing();
        int width{},height{};SDL_Vulkan_GetDrawableSize(window,&width,&height);resize(width,height);recreate_swapchain();resources_dirty=true;
    }catch(...) {
        if(device)vkDeviceWaitIdle(device);
        destroy_ray_tracing();destroy_raster();destroy_quality();destroy_device();throw;
    }
}
VulkanRenderer::State::~State() {
    if(shown.thread.joinable()) {
        {std::lock_guard lock(shown.mutex);shown.stop=true;}
        shown.signal.notify_all();
        shown.thread.join();
    }
    if(hold.thread.joinable()) {
        {std::lock_guard lock(hold.mutex);hold.stop=true;}
        hold.signal.notify_all();
        hold.thread.join();
    }
    if(pacer.joinable()) {
        {std::lock_guard lock(pacer_mutex);pacer_stop=true;}
        pacer_signal.notify_all();
        pacer.join(); // A pending native image is presented first.
    }
    // Device loss cannot prevent releasing host-side ownership.
    if(device&&vkDeviceWaitIdle(device)==VK_SUCCESS) {
        if(gpu_csv) {
            for(unsigned i=0;i<frames.size();++i) {
                const auto slot=unsigned((frame_index+i)%frames.size());
                double total{};
                if(gpu_csv->rows[slot].native&&gpu_csv->collect(*this,slot,total)!=VK_SUCCESS)
                    std::fprintf(stderr,"PUSU_GPU_CSV: failed to read final timestamps\n");
            }
            gpu_csv->file.close();
            if(!gpu_csv->file)std::fprintf(stderr,"PUSU_GPU_CSV: failed writing timing data\n");
        }
        pipeline_cache.save(device,properties);
        const auto first=present_dumps[0].seq<present_dumps[1].seq?0u:1u;
        collect_present_dump(first);collect_present_dump(first^1u);
    }
    for(auto& dump:present_dumps){destroy_image(dump.image);destroy_buffer(dump.buffer);}
    destroy_ray_tracing();destroy_raster();destroy_quality();destroy_device();
}
void VulkanRenderer::State::initialize_device() {
    instance=make_instance(window);
    if(!SDL_Vulkan_CreateSurface(window,instance,&surface))throw std::runtime_error(SDL_GetError());
    auto selected=select_device(instance,surface);physical=selected.physical;properties=selected.properties;
    graphics_family=selected.graphics;present_family=selected.present;depth_format=selected.depth;
    if(selected.timestamp_bits)timestamp_mask=UINT64_MAX>>(64-selected.timestamp_bits);
    if(const auto* csv=std::getenv("PUSU_GPU_CSV");csv&&*csv) {
        if(!timestamp_mask)std::fprintf(stderr,"PUSU_GPU_CSV: timestamps unavailable on graphics queue\n");
        else {
            gpu_csv=std::make_unique<GpuCsv>(csv,selected.memory_budget);
            if(!gpu_csv->file) {
                std::fprintf(stderr,"PUSU_GPU_CSV: cannot open %s\n",csv);
                gpu_csv.reset();
            }
        }
    }
    capabilities=std::move(selected.caps);rt_supported=selected.rays;rt_enabled=settings.ray_tracing;
    validate_settings(settings);vkGetPhysicalDeviceMemoryProperties(physical,&memory_properties);
    const float priority=1;
    {
        // A compute family that can present carries the presentation keepalive's repeats.
        std::uint32_t count{};vkGetPhysicalDeviceQueueFamilyProperties(physical,&count,nullptr);
        std::vector<VkQueueFamilyProperties> families(count);vkGetPhysicalDeviceQueueFamilyProperties(physical,&count,families.data());
        for(std::uint32_t i=0;i<count&&hold_family==invalid_id;++i) {
            VkBool32 present{};
            if(i!=graphics_family&&families[i].queueCount&&(families[i].queueFlags&VK_QUEUE_COMPUTE_BIT)&&
               vkGetPhysicalDeviceSurfaceSupportKHR(physical,i,surface,&present)==VK_SUCCESS&&present)hold_family=i;
        }
    }
    std::vector<VkDeviceQueueCreateInfo> queues;
    for(const auto family:{graphics_family,present_family,hold_family}) {
        if(family==invalid_id||std::any_of(queues.begin(),queues.end(),[&](const auto& q){return q.queueFamilyIndex==family;}))continue;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};queue.queueFamilyIndex=family;queue.queueCount=1;queue.pQueuePriorities=&priority;
        queues.push_back(queue);
    }
    std::vector<const char*> extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDeviceRayQueryFeaturesKHR rays{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    features12.descriptorIndexing=VK_TRUE;features12.bufferDeviceAddress=VK_TRUE;features12.runtimeDescriptorArray=VK_TRUE;
    features12.shaderSampledImageArrayNonUniformIndexing=VK_TRUE;features12.descriptorBindingPartiallyBound=VK_TRUE;
    features12.timelineSemaphore=VK_TRUE; // core in Vulkan 1.2
    if(rt_enabled) {
        extensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);extensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);extensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        features12.pNext=&acceleration;acceleration.accelerationStructure=VK_TRUE;acceleration.pNext=&rays;rays.rayQuery=VK_TRUE;
        VkPhysicalDeviceProperties2 queried{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};queried.pNext=&acceleration_properties;vkGetPhysicalDeviceProperties2(physical,&queried);
    }
    VkPhysicalDeviceFeatures enabled{};enabled.samplerAnisotropy=selected.features.samplerAnisotropy;enabled.shaderInt64=VK_TRUE;enabled.shaderSampledImageArrayDynamicIndexing=VK_TRUE;enabled.textureCompressionBC=selected.features.textureCompressionBC;
    if(capabilities.fsr_upscale) {
        enabled.independentBlend=VK_TRUE;
        Fsr3Upscaler::enable_features(physical,enabled);
    }
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};info.pNext=&features12;info.pEnabledFeatures=&enabled;
    // Present ids and waits, when the device has both: the keepalive paces repeats on display
    // feedback; PUSU_LOADING_LOG also traces display times.
    VkPhysicalDevicePresentIdFeaturesKHR present_id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR present_wait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    {
        std::uint32_t count{};vkEnumerateDeviceExtensionProperties(physical,nullptr,&count,nullptr);
        std::vector<VkExtensionProperties> available(count);vkEnumerateDeviceExtensionProperties(physical,nullptr,&count,available.data());
        const auto has=[&](const char* name){return std::any_of(available.begin(),available.end(),[&](const auto& e){return std::strcmp(e.extensionName,name)==0;});};
        VkPhysicalDevicePresentWaitFeaturesKHR wait_supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
        VkPhysicalDevicePresentIdFeaturesKHR id_supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};id_supported.pNext=&wait_supported;
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};query.pNext=&id_supported;
        if(has(VK_KHR_PRESENT_ID_EXTENSION_NAME)&&has(VK_KHR_PRESENT_WAIT_EXTENSION_NAME)) {
            vkGetPhysicalDeviceFeatures2(physical,&query);
            if(id_supported.presentId&&wait_supported.presentWait) {
                extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
                present_id.presentId=VK_TRUE;present_wait.presentWait=VK_TRUE;
                present_id.pNext=&present_wait;present_wait.pNext=&features12;info.pNext=&present_id;
                present_ids=true;
            }
        }
    }
    info.queueCreateInfoCount=std::uint32_t(queues.size());info.pQueueCreateInfos=queues.data();info.enabledExtensionCount=static_cast<std::uint32_t>(extensions.size());info.ppEnabledExtensionNames=extensions.data();
    checked(vkCreateDevice(physical,&info,nullptr,&device),"create logical device");
    if(present_ids) {
        wait_for_present=reinterpret_cast<PFN_vkWaitForPresentKHR>(vkGetDeviceProcAddr(device,"vkWaitForPresentKHR"));
        present_ids=wait_for_present!=nullptr;
        shown.enabled=present_ids&&loading_trace_enabled();
        if(shown.enabled)shown.thread=std::thread([this]{shown_loop();});
    }
    vkGetDeviceQueue(device,graphics_family,0,&graphics_queue);vkGetDeviceQueue(device,present_family,0,&present_queue);
    hold_queue=graphics_queue;
    if(hold_separate()) {
        vkGetDeviceQueue(device,hold_family,0,&hold_queue);
        VkSemaphoreTypeCreateInfo timeline{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};timeline.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};semaphore.pNext=&timeline;
        checked(vkCreateSemaphore(device,&semaphore,nullptr,&hold_copied_timeline),"create keepalive timeline");
        checked(vkCreateSemaphore(device,&semaphore,nullptr,&hold_read_timeline),"create keepalive timeline");
    }
    if(rt_enabled) {
        create_acceleration=reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(vkGetDeviceProcAddr(device,"vkCreateAccelerationStructureKHR"));
        destroy_acceleration=reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(vkGetDeviceProcAddr(device,"vkDestroyAccelerationStructureKHR"));
        acceleration_build_sizes=reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(vkGetDeviceProcAddr(device,"vkGetAccelerationStructureBuildSizesKHR"));
        cmd_build_acceleration=reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(vkGetDeviceProcAddr(device,"vkCmdBuildAccelerationStructuresKHR"));
        acceleration_address=reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(vkGetDeviceProcAddr(device,"vkGetAccelerationStructureDeviceAddressKHR"));
        if(!create_acceleration||!destroy_acceleration||!acceleration_build_sizes||!cmd_build_acceleration||!acceleration_address)throw std::runtime_error("Vulkan ray-query device lacks required AS entrypoints");
    }
    for(auto& frame:frames) {
        VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};fence.flags=VK_FENCE_CREATE_SIGNALED_BIT;checked(vkCreateFence(device,&fence,nullptr,&frame.fence),"create frame fence");
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};checked(vkCreateSemaphore(device,&semaphore,nullptr,&frame.acquired),"create acquire semaphore");
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pool.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;pool.queueFamilyIndex=graphics_family;
        checked(vkCreateCommandPool(device,&pool,nullptr,&frame.pool),"create frame command pool");
        VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};commands.commandPool=frame.pool;commands.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;commands.commandBufferCount=1;
        checked(vkAllocateCommandBuffers(device,&commands,&frame.command),"allocate frame command");
        // Pools are slot-owned and reset only after that slot's submission fence.
        const auto image_limit=std::min(properties.limits.maxDescriptorSetSampledImages,properties.limits.maxPerStageDescriptorSampledImages);
        // World, filtered receiver, generated UI and native UI each bind two image arrays.
        const auto material_sets=capabilities.fsr_frame_generation?4u:3u;
        const std::array<VkDescriptorPoolSize,6> sizes{{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,256},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2048},{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,std::max(4096u,std::min(8192u,image_limit)*material_sets)},{VK_DESCRIPTOR_TYPE_SAMPLER,4864},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,768},{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,256}}};
        VkDescriptorPoolCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};descriptors.maxSets=256;
        descriptors.poolSizeCount=rt_enabled?6:5;descriptors.pPoolSizes=sizes.data();checked(vkCreateDescriptorPool(device,&descriptors,nullptr,&frame.descriptors),"create frame descriptor pool");
    }
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pool.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;pool.queueFamilyIndex=graphics_family;
    checked(vkCreateCommandPool(device,&pool,nullptr,&immediate_pool),"create upload command pool");
    VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};commands.commandPool=immediate_pool;commands.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;commands.commandBufferCount=1;
    checked(vkAllocateCommandBuffers(device,&commands,&immediate_command),"allocate upload command");
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};fence.flags=VK_FENCE_CREATE_SIGNALED_BIT;checked(vkCreateFence(device,&fence,nullptr,&immediate_fence),"create upload fence");
}
void VulkanRenderer::State::destroy_device() noexcept {
    if(device) {
        if(pipeline_cache.handle)vkDestroyPipelineCache(device,pipeline_cache.handle,nullptr);
        destroy_swapchain();
        destroy_buffer(immediate_staging);
        for(auto& frame:frames) {
            for(auto& block:frame.uploads)destroy_buffer(block.buffer);
            for(auto& table:frame.scene_tables)destroy_buffer(table.buffer);
            for(auto& buffer:frame.retired_buffers)destroy_buffer(buffer);
            for(auto& image:frame.retired_images)destroy_image(image);
            for(auto as:frame.retired_acceleration)if(as&&destroy_acceleration)destroy_acceleration(device,as,nullptr);
            for(auto pipeline:frame.retired_pipelines)if(pipeline)vkDestroyPipeline(device,pipeline,nullptr);
            if(frame.descriptors)vkDestroyDescriptorPool(device,frame.descriptors,nullptr);
            if(frame.pool)vkDestroyCommandPool(device,frame.pool,nullptr);
            if(frame.acquired)vkDestroySemaphore(device,frame.acquired,nullptr);
            if(frame.fence)vkDestroyFence(device,frame.fence,nullptr);
            if(frame.timestamps)vkDestroyQueryPool(device,frame.timestamps,nullptr);
            frame={};
        }
        if(immediate_pool)vkDestroyCommandPool(device,immediate_pool,nullptr);
        if(immediate_fence)vkDestroyFence(device,immediate_fence,nullptr);
        for(auto fence:hold.fences)if(fence)vkDestroyFence(device,fence,nullptr);
        if(hold_copied_timeline)vkDestroySemaphore(device,hold_copied_timeline,nullptr);
        if(hold_read_timeline)vkDestroySemaphore(device,hold_read_timeline,nullptr);
        hold_copied_timeline=hold_read_timeline={};
        for(auto semaphore:hold.acquired)if(semaphore)vkDestroySemaphore(device,semaphore,nullptr);
        if(hold.pool)vkDestroyCommandPool(device,hold.pool,nullptr);
        hold.fences={};hold.acquired={};hold.commands={};hold.pool={};
        vkDestroyDevice(device,nullptr);device={};
    }
    if(surface)vkDestroySurfaceKHR(instance,surface,nullptr);
    if(instance)vkDestroyInstance(instance,nullptr);
    surface={};instance={};
}
void VulkanRenderer::State::validate_settings(const Settings& config) const {
    validate_lighting(config);
    validate_fsr(config);
    if(config.fsr_upscale&&!capabilities.fsr_upscale)throw std::runtime_error("FSR upscaling unavailable in this Vulkan build or on this GPU");
    if(config.fsr_frame_generation&&!capabilities.fsr_frame_generation)throw std::runtime_error("FSR frame generation unavailable on this device");
    if(config.render_scale<50||config.render_scale>100)throw std::runtime_error("Vulkan render scale must be 50 to 100 percent");
    const auto contains=[](const auto& values,int value){return std::find(values.begin(),values.end(),value)!=values.end();};
    if(!contains(capabilities.msaa_values,config.msaa))throw std::runtime_error("Requested Vulkan MSAA count is not supported by this device's float color/depth formats");
    if(!contains(capabilities.anisotropy_values,config.anisotropy))throw std::runtime_error("Requested Vulkan anisotropy is not supported by this device");
    if(config.render_scale<100&&config.temporal_upscale&&!capabilities.temporal_upscale)
        throw std::runtime_error("Temporal upscaling requires a sampled FP32 receiver target");
    if(config.ray_tracing&&config.ray_ao&&config.ray_ao_filter&&!capabilities.ray_ao_filter)
        throw std::runtime_error("Vulkan device does not support the temporal AO receiver format");
    if(config.ray_tracing&&!rt_supported)throw std::runtime_error("Requested Vulkan hardware ray queries are unavailable on the selected presentable device");
    if(!config.vsync&&std::none_of(capabilities.present_modes.begin(),capabilities.present_modes.end(),[](const auto& mode){return mode=="immediate"||mode=="mailbox"||mode=="fifo_relaxed";}))throw std::runtime_error("Vulkan VSync-off requested but no non-FIFO present mode is available");
    const auto finite_range=[](float value,float low,float high){return std::isfinite(value)&&value>=low&&value<=high;};
    if(!finite_range(config.gamma,0.25f,4.0f)||!finite_range(config.exposure_ev,-8,8)||!finite_range(config.virtual_light_azimuth,0,360)||!finite_range(config.virtual_light_elevation,-90,90)||!finite_range(config.virtual_light_red,0,1)||!finite_range(config.virtual_light_green,0,1)||!finite_range(config.virtual_light_blue,0,1)||!finite_range(config.virtual_light_strength,0,16))throw std::runtime_error("Vulkan color/light settings are nonfinite or out of range");
}
void VulkanRenderer::State::wait_idle() {
    if(!device)return;
    flush_paced();
    {
        const auto t0=std::chrono::steady_clock::now();
        std::scoped_lock queues(queue_mutex,hold_queue_mutex); // Device idle waits need every queue externally synchronized.
        const auto t1=std::chrono::steady_clock::now();
        checked(vkDeviceWaitIdle(device),"wait idle");
        if(loading_trace_enabled()){const auto t2=std::chrono::steady_clock::now();if(trace_ms(t0,t2)>=1)loading_trace("lock wait_idle wait=%.2f held=%.2f",trace_ms(t0,t1),trace_ms(t1,t2));}
    }
    for(auto& frame:frames)if(frame.submitted){completed_serial=std::max(completed_serial,frame.serial);frame.submitted=false;}
}
void VulkanRenderer::State::tag_present(VkPresentInfoKHR& info,PresentTag& tag) {
    if(!present_ids)return;
    tag.id=last_present_id=++next_present_id;
    tag.info.pNext=info.pNext;tag.info.swapchainCount=1;tag.info.pPresentIds=&tag.id;info.pNext=&tag.info;
}
// Keepalive thread, display-rate repeats: waits until the presentation before the newest one (any
// thread's) is on screen, so two stay queued ahead of the display: a repeat queued now is shown a
// refresh after the newest, and display feedback that arrives up to a refresh late (a busy
// compositor sends it late) still leaves the next refresh an image. Waits are "id or later", so
// an id from an earlier swapchain is covered by the newest one. False when nothing qualified
// within `limit`.
bool VulkanRenderer::State::wait_displayed(std::chrono::nanoseconds limit) {
    const auto end=std::chrono::steady_clock::now()+limit;
    for(;;) {
        VkSwapchainKHR chain;std::uint64_t id;
        {std::lock_guard lock(swapchain_mutex);chain=swapchain;id=last_present_id;}
        if(!chain||!id)return false;
        const auto left=end-std::chrono::steady_clock::now();
        if(left.count()<=0)return false;
        const auto result=id<2?VK_SUCCESS:wait_for_present(device,chain,id-1,std::uint64_t(std::min<std::chrono::nanoseconds>(left,std::chrono::milliseconds(20)).count()));
        if(result!=VK_SUCCESS&&result!=VK_SUBOPTIMAL_KHR&&result!=VK_TIMEOUT)return false;
        {
            std::lock_guard lock(swapchain_mutex);
            if(result!=VK_TIMEOUT&&chain==swapchain&&id==last_present_id)return true; // nothing newer queued meanwhile
        }
        std::lock_guard lock(hold.mutex);
        if(hold.stop||!hold.valid||!hold.max_gap.count())return false;
    }
}
void VulkanRenderer::State::note_shown(VkSwapchainKHR chain,const PresentTag& tag,char kind,std::uint64_t gpu_value) {
    if(!shown.enabled||!tag.id)return;
    {std::lock_guard lock(shown.mutex);shown.queue.emplace_back(chain,tag.id,kind,gpu_value,std::chrono::steady_clock::now());}
    shown.signal.notify_all();
}
void VulkanRenderer::State::forget_shown(VkSwapchainKHR chain) noexcept {
    if(!shown.enabled||!chain)return;
    std::unique_lock lock(shown.mutex);
    std::erase_if(shown.queue,[&](const auto& item){return std::get<0>(item)==chain;});
    shown.signal.wait(lock,[&]{return shown.waiting!=chain;}); // waits are 20 ms slices
}
void VulkanRenderer::State::shown_loop() {
    std::unique_lock lock(shown.mutex);
    for(;;) {
        shown.signal.wait(lock,[&]{return shown.stop||!shown.queue.empty();});
        if(shown.stop)return;
        const auto [chain,id,kind,gpu_value,called]=shown.queue.front();
        shown.waiting=chain;
        lock.unlock();
        // A repeat's copy signals hold_read_timeline: its GPU completion time (it cannot show before).
        auto gpu_done=called;
        if(gpu_value) {
            VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};wait.semaphoreCount=1;wait.pSemaphores=&hold_read_timeline;wait.pValues=&gpu_value;
            if(vkWaitSemaphores(device,&wait,200'000'000)==VK_SUCCESS)gpu_done=std::chrono::steady_clock::now();
        }
        VkResult result=VK_TIMEOUT;
        for(int slice=0;slice<50&&result==VK_TIMEOUT;++slice) {
            result=wait_for_present(device,chain,id,20'000'000);
            if(result==VK_TIMEOUT){std::lock_guard check(shown.mutex);if(shown.stop||shown.queue.empty()||std::get<1>(shown.queue.front())!=id)break;}
        }
        if(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR) {
            static thread_local ThreadSched previous{};
            const auto sched=thread_sched();
            const auto now=std::chrono::steady_clock::now();
            loading_trace("shown id=%llu kind=%c call_to_gpu=%.2f call_to_shown=%.2f runq=%.2f",static_cast<unsigned long long>(id),kind,
                          trace_ms(called,gpu_done),trace_ms(called,now),sched.wait_ms-previous.wait_ms);
            previous=sched;
        }
        lock.lock();
        if(!shown.queue.empty()&&std::get<1>(shown.queue.front())==id)shown.queue.pop_front();
        shown.waiting={};
        shown.signal.notify_all();
    }
}
void VulkanRenderer::State::destroy_swapchain() noexcept {
    if(!device)return;
    forget_shown(swapchain);
    pause_hold();wait_hold_submissions();destroy_image(hold.image);hold.valid=false;
    wait_paced(); // The pacing thread holds no swapchain image or handle after this.
    for(auto& image:swap_images) {
        if(image.framebuffer)vkDestroyFramebuffer(device,image.framebuffer,nullptr);
        if(image.view)vkDestroyImageView(device,image.view,nullptr);
        if(image.complete)vkDestroySemaphore(device,image.complete,nullptr);
    }
    swap_images.clear();if(swapchain)vkDestroySwapchainKHR(device,swapchain,nullptr);swapchain={};extent={};acquired=false;frame_rendered=false;
    {std::lock_guard lock(swapchain_mutex);last_present_id=0;}
}
void VulkanRenderer::State::recreate_swapchain() {
    if(acquired)throw std::runtime_error("Vulkan cannot recreate an acquired frame before presentation");
    int width{},height{};SDL_Vulkan_GetDrawableSize(window,&width,&height);
    if(width<=0||height<=0){requested_extent={};recreate_pending=true;return;}
    requested_extent={static_cast<std::uint32_t>(width),static_cast<std::uint32_t>(height)};
    VkSurfaceCapabilitiesKHR caps{};checked(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical,surface,&caps),"query resized surface");
    auto target=caps.currentExtent;
    if(target.width==std::numeric_limits<std::uint32_t>::max())target={std::clamp(requested_extent.width,caps.minImageExtent.width,caps.maxImageExtent.width),std::clamp(requested_extent.height,caps.minImageExtent.height,caps.maxImageExtent.height)};
    if(!target.width||!target.height){recreate_pending=true;return;}
    const auto format=choose_format(physical,surface);const auto modes=surface_modes(physical,surface);
    VkPresentModeKHR mode=VK_PRESENT_MODE_FIFO_KHR;
    if(!settings.vsync) {
        bool found=false;
        for(const auto wanted:{VK_PRESENT_MODE_MAILBOX_KHR,VK_PRESENT_MODE_IMMEDIATE_KHR,VK_PRESENT_MODE_FIFO_RELAXED_KHR})if(std::find(modes.begin(),modes.end(),wanted)!=modes.end()){mode=wanted;found=true;break;}
        if(!found)throw std::runtime_error("Vulkan VSync-off has no available presentation mode");
    }else if(std::find(modes.begin(),modes.end(),mode)==modes.end())throw std::runtime_error("Vulkan FIFO presentation is unavailable");
    wait_idle();destroy_targets();destroy_swapchain();
    std::uint32_t image_count=caps.minImageCount;
    if(image_count<std::numeric_limits<std::uint32_t>::max())++image_count;
    if(caps.maxImageCount)image_count=std::min(image_count,caps.maxImageCount);
    VkCompositeAlphaFlagBitsKHR composite=VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for(const auto flag:{VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR})if(caps.supportedCompositeAlpha&flag){composite=flag;break;}
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};info.surface=surface;info.minImageCount=image_count;info.imageFormat=format.format;info.imageColorSpace=format.colorSpace;info.imageExtent=target;
    // The loading hold copies the loading picture out of and back into swapchain images.
    constexpr VkImageUsageFlags hold_usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    hold_supported=(caps.supportedUsageFlags&hold_usage)==hold_usage&&graphics_family==present_family;
    info.imageArrayLayers=1;info.imageUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|(hold_supported?hold_usage:0);info.imageSharingMode=VK_SHARING_MODE_EXCLUSIVE;
    const std::uint32_t shared[]{graphics_family,hold_family};
    if(hold_supported&&hold_separate()){info.imageSharingMode=VK_SHARING_MODE_CONCURRENT;info.queueFamilyIndexCount=2;info.pQueueFamilyIndices=shared;}info.preTransform=caps.currentTransform;info.compositeAlpha=composite;info.presentMode=mode;info.clipped=VK_TRUE;
    checked(vkCreateSwapchainKHR(device,&info,nullptr,&swapchain),"create swapchain");swap_format=format.format;color_space=format.colorSpace;present_mode=mode;extent=target;
    std::uint32_t count{};checked(vkGetSwapchainImagesKHR(device,swapchain,&count,nullptr),"query swapchain images");std::vector<VkImage> handles(count);
    checked(vkGetSwapchainImagesKHR(device,swapchain,&count,handles.data()),"query swapchain images");swap_images.resize(count);
    swap_dump_seq.assign(count,0);
    loading_trace("swapchain create %ux%u images=%u mode=%d",target.width,target.height,count,int(mode));
    for(std::size_t i=0;i<count;++i) {
        auto& image=swap_images[i];image.handle=handles[i];
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};view.image=image.handle;view.viewType=VK_IMAGE_VIEW_TYPE_2D;view.format=swap_format;view.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        checked(vkCreateImageView(device,&view,nullptr,&image.view),"create swapchain view");
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};checked(vkCreateSemaphore(device,&semaphore,nullptr,&image.complete),"create image presentation semaphore");
    }
    create_targets(extent,samples);recreate_pending=false;
}
void VulkanRenderer::State::resize(int width,int height) {
    const VkExtent2D next{static_cast<std::uint32_t>(std::max(width,0)),static_cast<std::uint32_t>(std::max(height,0))};
    if(next.width!=requested_extent.width||next.height!=requested_extent.height){requested_extent=next;recreate_pending=true;}
}
void VulkanRenderer::State::apply_settings(const Settings& config) {
    validate_settings(config);
    if(config.ray_tracing!=rt_enabled)throw std::runtime_error("Changing Vulkan hardware ray-query device enablement requires a new launch");
    const bool targets=config.msaa!=settings.msaa||config.vsync!=settings.vsync||
        needs_receiver(config)!=needs_receiver(settings)||
        (config.render_scale<100&&config.temporal_upscale!=settings.temporal_upscale)||
        (config.fsr_upscale&&config.fsr_quality!=settings.fsr_quality)||
        config.fsr_upscale!=settings.fsr_upscale||config.fsr_frame_generation!=settings.fsr_frame_generation||
        (config.fsr_upscale&&config.hdr_tonemapping!=settings.hdr_tonemapping)||
        config.render_scale!=settings.render_scale||
        config.rt_max_height!=settings.rt_max_height||
        (config.rt_max_height&&bool(config.rt_quality)!=bool(settings.rt_quality))||
        (config.render_scale<100&&config.hdr_tonemapping!=settings.hdr_tonemapping);
    const bool resources=config.anisotropy!=settings.anisotropy;
    const bool history_changed=config.hdr_tonemapping!=settings.hdr_tonemapping;
    if(acquired)throw std::runtime_error("Vulkan settings must be applied before frame acquisition");
    const bool lighting_changed=rt_enabled&&(
        config.rt_quality!=settings.rt_quality||config.rt_debug!=settings.rt_debug||
        config.rt_samples!=settings.rt_samples||config.rt_radius!=settings.rt_radius||
        config.sun_angle!=settings.sun_angle||config.sky_strength!=settings.sky_strength||
        config.rt_volume!=settings.rt_volume||
        config.ray_shadows!=settings.ray_shadows||config.ray_reflections!=settings.ray_reflections||
        config.ray_ao!=settings.ray_ao||config.ray_contacts!=settings.ray_contacts||
        config.ray_area_lights!=settings.ray_area_lights||config.ray_gi!=settings.ray_gi||
        config.ray_caster_shadows!=settings.ray_caster_shadows||config.ray_dynamic_lights!=settings.ray_dynamic_lights||
        config.lighting_bounce!=settings.lighting_bounce||
        (config.ray_gi&&config.ray_gi_second_bounce!=settings.ray_gi_second_bounce)||
        (config.ray_gi&&config.ray_ao&&config.ray_ao_filter&&config.ray_gi_filter!=settings.ray_gi_filter)||
        config.virtual_light_enabled!=settings.virtual_light_enabled||
        (config.virtual_light_enabled&&(config.virtual_light_azimuth!=settings.virtual_light_azimuth||
            config.virtual_light_elevation!=settings.virtual_light_elevation||
            config.virtual_light_strength!=settings.virtual_light_strength||
            config.virtual_light_red!=settings.virtual_light_red||config.virtual_light_green!=settings.virtual_light_green||
            config.virtual_light_blue!=settings.virtual_light_blue)));
    if(resources||history_changed||lighting_changed||config.reference_fov!=settings.reference_fov)ao_history.valid=fsr_valid=false;
    if(bool(config.rt_quality)!=bool(settings.rt_quality)||(config.rt_quality==5)!=(settings.rt_quality==5)||
       config.virtual_light_enabled!=settings.virtual_light_enabled||config.ray_area_lights!=settings.ray_area_lights)
        ray_pipelines_ready=false;
    // Optical flow sees post-processed color. Upscaling and AO operate before these adjustments.
    if(config.reference_fov!=settings.reference_fov||config.auto_exposure!=settings.auto_exposure)exposure.valid=false;
    if(config.fsr_frame_generation&&(config.gamma!=settings.gamma||config.bloom!=settings.bloom||config.auto_exposure!=settings.auto_exposure||
       (config.hdr_tonemapping&&config.exposure_ev!=settings.exposure_ev)))fsr_color_changed=true;
    if(resources)wait_idle();
    settings=config;samples=config.msaa?static_cast<VkSampleCountFlagBits>(config.msaa):VK_SAMPLE_COUNT_1_BIT;
    if(resources)refresh_samplers();
    if(targets)recreate_pending=true;
    if(history_changed&&!targets)reset_history();
}
void VulkanRenderer::State::apply_original_options(const OriginalGraphicsOptions& options) {
    if(options==original)return;
    ao_history.valid=fsr_valid=false;
    if(acquired)throw std::runtime_error("Original graphics options must be applied before Vulkan frame acquisition");
    // Divisors/filter interpretation remains the original shared policy, not a new Vk-only enum.
    if(options.texture_divisor<1||options.lightmap_divisor<1||options.reflection_divisor<1||options.motion_blur_size<1||options.motion_blur_frames<2||options.motion_blur_frames>10)
        throw std::runtime_error("Invalid original graphics options");
    const bool resources=original.texture_divisor!=options.texture_divisor||original.lightmap_divisor!=options.lightmap_divisor||
        original.reflection_divisor!=options.reflection_divisor||original.texture_compression!=options.texture_compression||
        original.lightmap_compression!=options.lightmap_compression||original.reflection_compression!=options.reflection_compression||
        (effective_texture_filter(original.reflection_filter,true)>=2)!=(effective_texture_filter(options.reflection_filter,true)>=2);
    const bool sampler_change=original.texture_filter!=options.texture_filter||original.lightmap_filter!=options.lightmap_filter||original.reflection_filter!=options.reflection_filter;
    const bool history_change=original.motion_blur!=options.motion_blur||original.motion_blur_size!=options.motion_blur_size||original.motion_blur_frames!=options.motion_blur_frames;
    if(resources||sampler_change||history_change)wait_idle();
    if(resources){
        // Resource replacement is not a scene transition: retain the committed BSP identity/path.
        const auto* committed_level=level;const auto committed_generation=generation;
        destroy_ray_tracing();destroy_raster();level=committed_level;generation=committed_generation;
    }
    original=options;
    if(resources){initialize_raster();resources_dirty=true;reflections_pending=true;}
    else if(sampler_change)refresh_samplers();
    if(history_change)reset_history();
}
void VulkanRenderer::State::service_window() {
    const auto now=SDL_GetTicks();
    if(now-window_service_tick<50)return;
    window_service_tick=now;
    // Pump native window/WM protocol only. The main loop retains Quit/input ownership;
    // never dispatch game actions or loading presents from an upload/recording batch.
    SDL_PumpEvents();
}
void VulkanRenderer::State::retire_frame(FrameSlot& frame) {
    if(frame.recording)throw std::runtime_error("Vulkan cannot retire a recording frame");
    if(frame.submitted){checked(vkWaitForFences(device,1,&frame.fence,VK_TRUE,UINT64_MAX),"wait reusable frame");completed_serial=std::max(completed_serial,frame.serial);frame.submitted=false;}
    const auto slot=unsigned(&frame-frames.data());
    collect_present_dump(slot);
    if(gpu_csv&&gpu_csv->rows[slot].native) {
        double total{};
        checked(gpu_csv->collect(*this,slot,total),"read completed GPU pass timestamps");
        if(frame.timed)gpu_times.push_back(total);
        frame.timed=false;
    }else if(frame.timed) {
        std::uint64_t ticks[2]{};
        checked(vkGetQueryPoolResults(device,frame.timestamps,0,2,sizeof ticks,ticks,sizeof ticks[0],
                                     VK_QUERY_RESULT_64_BIT),"read completed GPU timestamps");
        gpu_times.push_back(double((ticks[1]-ticks[0])&timestamp_mask)*properties.limits.timestampPeriod/1e6);
        frame.timed=false;
    }
    for(auto as:frame.retired_acceleration)if(as&&destroy_acceleration)destroy_acceleration(device,as,nullptr);
    for(auto& buffer:frame.retired_buffers)destroy_buffer(buffer);
    for(auto& image:frame.retired_images)destroy_image(image);
    for(auto pipeline:frame.retired_pipelines)if(pipeline)vkDestroyPipeline(device,pipeline,nullptr);
    frame.retired_acceleration.clear();frame.retired_buffers.clear();frame.retired_images.clear();frame.retired_pipelines.clear();
    for(auto& upload:frame.uploads)upload.used=0;
    checked(vkResetCommandPool(device,frame.pool,0),"reset frame command pool");
    checked(vkResetDescriptorPool(device,frame.descriptors,0),"reset frame descriptor pool");
}
bool VulkanRenderer::State::begin_frame(bool continuation) {
    if(acquired)throw std::runtime_error("Vulkan previous frame has not been presented");
    {std::lock_guard lock(hold.mutex);take_hold_result();}
    if(immediate_recording)throw std::runtime_error("Vulkan loading callback crossed an unfinished upload batch");
    presented=false;frame_rendered=false;
    int width{},height{};SDL_Vulkan_GetDrawableSize(window,&width,&height);resize(width,height);
    if(width<=0||height<=0)return false;
    if(continuation&&(recreate_pending||!swapchain))return false;
    if(recreate_pending||!swapchain)recreate_swapchain();
    if(!swapchain||!extent.width||!extent.height)return false;
    auto& frame=frames[frame_index];retire_frame(frame);
    const auto result=acquire_image(frame.acquired);
    if(result==VK_ERROR_OUT_OF_DATE_KHR){recreate_pending=true;return false;}
    if(result!=VK_SUBOPTIMAL_KHR)checked(result,"acquire image");else recreate_pending=true;
    auto& image=swap_images.at(image_index);
    if(image.in_flight&&image.in_flight!=frame.fence)checked(wait_shared_fence(image.in_flight),"wait swapchain image");
    acquired=true;return true;
}
VkResult VulkanRenderer::State::acquire_image(VkSemaphore signal) {
    // The swapchain is externally synchronized, and the pacing and keepalive threads may present
    // on it meanwhile, so the acquire holds swapchain_mutex like every present.
    // Only main posts pacing jobs: with none pending nothing else can want the lock, and the
    // acquire may block on the display as usual. With one pending, a blocked acquire would hold
    // back that present, so poll without waiting and give the lock up between attempts. The
    // job finishing ends the poll at once.
    for(;;) {
        bool pending;
        {
            std::lock_guard lock(pacer_mutex);
            pending=paced.pending||hold_running; // the keepalive thread may want to present too
        }
        VkResult result;
        {
            const auto t0=std::chrono::steady_clock::now();
            std::lock_guard lock(swapchain_mutex);
            const auto t1=std::chrono::steady_clock::now();
            result=vkAcquireNextImageKHR(device,swapchain,pending?0:UINT64_MAX,signal,VK_NULL_HANDLE,&image_index);
            if(loading_trace_enabled()){const auto t2=std::chrono::steady_clock::now();if(trace_ms(t0,t2)>=1)loading_trace("lock main-acquire pending=%d result=%d wait=%.2f held=%.2f",int(pending),int(result),trace_ms(t0,t1),trace_ms(t1,t2));}
        }
        if(!pending||(result!=VK_NOT_READY&&result!=VK_TIMEOUT))return result;
        std::unique_lock lock(pacer_mutex);
        pacer_signal.wait_for(lock,std::chrono::microseconds(250),[&]{return !paced.pending;});
    }
}
void VulkanRenderer::State::submit_frame() {
    auto& frame=frames[frame_index];
    if(!acquired||!frame.recording)throw std::runtime_error("Vulkan frame submission has no acquired recording");
    checked(vkEndCommandBuffer(frame.command),"end frame command");frame.recording=false;
    const VkPipelineStageFlags wait_stage=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT;
    const auto complete=swap_images.at(image_index).complete;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.waitSemaphoreCount=1;submit.pWaitSemaphores=&frame.acquired;submit.pWaitDstStageMask=&wait_stage;submit.commandBufferCount=1;submit.pCommandBuffers=&frame.command;submit.signalSemaphoreCount=1;submit.pSignalSemaphores=&complete;
    // Keepalive on its own queue: this frame's copy into hold.image waits for the repeats still
    // reading it, and signals the value a repeat of this image waits for.
    const VkSemaphore waits[]{frame.acquired,hold_read_timeline},signals[]{complete,hold_copied_timeline};
    const VkPipelineStageFlags wait_stages[]{wait_stage,VK_PIPELINE_STAGE_TRANSFER_BIT};
    std::uint64_t wait_values[]{0,0},signal_values[]{0,0};
    VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    const bool hold_ordered=std::exchange(hold_copy_recorded,false)&&hold_separate();
    if(hold_ordered) {
        timeline.waitSemaphoreValueCount=2;timeline.pWaitSemaphoreValues=wait_values;timeline.signalSemaphoreValueCount=2;timeline.pSignalSemaphoreValues=signal_values;
        submit.pNext=&timeline;submit.waitSemaphoreCount=2;submit.pWaitSemaphores=waits;submit.pWaitDstStageMask=wait_stages;submit.signalSemaphoreCount=2;submit.pSignalSemaphores=signals;
    }
    {
        const auto t0=std::chrono::steady_clock::now();
        // With a copy into hold.image, hold_queue_mutex too: no repeat is submitted between reading
        // hold_read_value and this submission (it would read hold.image unordered with this write);
        // repeats submitted later wait for hold_copied_value (see present_hold).
        std::unique_lock queue(queue_mutex,std::defer_lock),hold_queue(hold_queue_mutex,std::defer_lock);
        if(hold_ordered)std::lock(queue,hold_queue);else queue.lock();
        // Never reset on rejected/out-of-date acquisition: only a real submit consumes the fence.
        // Under queue_mutex: the keepalive thread checks frame fences under it (wait_shared_fence).
        checked(vkResetFences(device,1,&frame.fence),"reset submitting frame fence");
        if(hold_ordered){wait_values[1]=hold_read_value.load();signal_values[1]=++hold_copied_value;}
        const auto t1=std::chrono::steady_clock::now();
        checked(vkQueueSubmit(graphics_queue,1,&submit,frame.fence),"submit frame");
        if(loading_trace_enabled()){const auto t2=std::chrono::steady_clock::now();if(trace_ms(t0,t2)>=1)loading_trace("lock main-submit wait=%.2f held=%.2f",trace_ms(t0,t1),trace_ms(t1,t2));}
    }
    frame.submitted=true;frame.serial=++submission_serial;swap_images[image_index].in_flight=frame.fence;frame_rendered=true;
}
bool VulkanRenderer::State::present() {
    paced_native=paced_ready={};
    flush_paced(); // The previous native image goes first.
    const auto primary=frame_index;
    const auto start=gpu_csv?GpuCsv::Clock::now():GpuCsv::Clock::time_point{};
    generated_presented={};
    auto finish=[&](bool ok) {
        if(gpu_csv)gpu_csv->presented(*this,primary,ok,start);
        return ok;
    };
    if(!generated_pending) {
        const bool ok=present_one();
        if(ok&&capture_mode==CaptureMode::ordinary)++frame_counts.native;
        if(!ok)fsr_valid=false;
        if(ok)note_present(hold_copied,hold_gap,hold_copied_value,hold_display);
        return finish(ok);
    }
    generated_pending=false;
    // Each presentation owns its own acquire semaphore and swapchain image.
    // Only the second one advances game history and the native frame counter.
    if(!present_one()){fsr_valid=false;return finish(false);}
    note_present(std::nullopt,{});
    generated_presented=std::chrono::steady_clock::now();
    ++frame_counts.generated;
    if(!begin_frame(true)){fsr_valid=false;frames[primary].timed=false;return finish(false);}
    auto& frame=frames[frame_index];
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    checked(vkBeginCommandBuffer(frame.command,&begin),"begin native presentation");
    frame.recording=true;
    record_output_to_swapchain(frame.command);
    submit_frame();
    // The pacing thread presents it once the pair is finished, half a native interval after the midpoint.
    present_one(frames[frame_index].fence);
    ++frame_counts.native;
    return finish(true);
}
void VulkanRenderer::State::wait_paced() noexcept {
    std::unique_lock lock(pacer_mutex);
    pacer_signal.wait(lock,[&]{return !paced.pending;});
}
void VulkanRenderer::State::flush_paced() {
    std::unique_lock lock(pacer_mutex);
    pacer_signal.wait(lock,[&]{return !paced.pending;});
    const auto result=std::exchange(paced.result,VK_SUCCESS);
    if(paced.queued!=std::chrono::steady_clock::time_point{}) {
        paced_native=std::exchange(paced.queued,{});
        paced_ready=std::exchange(paced.ready,{});
    }
    lock.unlock();
    if(result==VK_ERROR_OUT_OF_DATE_KHR){recreate_pending=true;ao_history.valid=false;fsr_valid=false;return;}
    if(result==VK_SUBOPTIMAL_KHR)recreate_pending=true;
    else checked(result,"present paced image");
}
void VulkanRenderer::State::pacer_loop() {
    using Clock=std::chrono::steady_clock;
    std::unique_lock lock(pacer_mutex);
    for(;;) {
        pacer_signal.wait(lock,[&]{return pacer_stop||paced.pending;});
        if(!paced.pending)return;
        const auto job=paced;
        lock.unlock();
        auto result=vkWaitForFences(device,1,&job.done,VK_TRUE,UINT64_MAX);
        // The midpoint is ready to show; space the native image by half the interval between pairs.
        const auto ready=Clock::now();
        if(result==VK_SUCCESS) {
            const double since=std::chrono::duration<double,std::milli>(ready-pacer_previous).count();
            if(pacer_previous==Clock::time_point{}||since>250)pacer_period_ms=0; // a stall or a fresh start
            else pacer_period_ms=pacer_period_ms>0?pacer_period_ms*.9+std::min(since,pacer_period_ms*1.5)*.1:since;
            pacer_previous=ready;
            if(pacer_period_ms>0)std::this_thread::sleep_until(ready+std::chrono::duration<double,std::milli>(pacer_period_ms*.5));
            VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};info.waitSemaphoreCount=1;info.pWaitSemaphores=&job.wait;
            info.swapchainCount=1;info.pSwapchains=&job.swapchain;info.pImageIndices=&job.image;
            PresentTag tag;
            std::scoped_lock lock(queue_mutex,swapchain_mutex);
            tag_present(info,tag);
            result=vkQueuePresentKHR(present_queue,&info);
            if(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR)note_shown(job.swapchain,tag,'p');
        }
        if(loading_trace_enabled())loading_trace("present paced image=%u seq=%u result=%d",job.image,job.image<swap_dump_seq.size()?swap_dump_seq[job.image]:0u,int(result));
        const auto queued=Clock::now();
        lock.lock();
        if(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR)note_present(job.keep,job.gap,job.copy_value,job.display);
        paced.pending=false;paced.result=result;paced.ready=ready;paced.queued=queued;
        pacer_signal.notify_all();
    }
}
void VulkanRenderer::State::ensure_hold_objects() {
    if(!hold.pool) {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pool.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;pool.queueFamilyIndex=hold_separate()?hold_family:graphics_family;
        checked(vkCreateCommandPool(device,&pool,nullptr,&hold.pool),"create loading hold command pool");
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};allocate.commandPool=hold.pool;allocate.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate.commandBufferCount=std::uint32_t(hold.commands.size());
        checked(vkAllocateCommandBuffers(device,&allocate,hold.commands.data()),"allocate loading hold commands");
        for(std::size_t i=0;i<hold.fences.size();++i) {
            VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};checked(vkCreateFence(device,&fence,nullptr,&hold.fences[i]),"create loading hold fence");
            VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};checked(vkCreateSemaphore(device,&semaphore,nullptr,&hold.acquired[i]),"create loading hold semaphore");
        }
    }
    if(!hold.thread.joinable())hold.thread=std::thread([this]{hold_loop();});
}
// Any path's presentation (main, pacing thread): the keepalive deadline restarts from it. `copied`:
// whether the presented image was copied into hold.image (then repeats use `gap`), or nullopt when
// the image is an interpolated one whose native successor follows (keep the current hold state).
void VulkanRenderer::State::note_present(std::optional<bool> copied,std::chrono::nanoseconds gap,std::uint64_t copy_value,bool display) noexcept {
    {
        std::lock_guard lock(hold.mutex);
        hold.last=std::chrono::steady_clock::now();++hold.presents;
        if(copied){hold.valid=*copied;hold.max_gap=*copied?gap:std::chrono::nanoseconds{};hold.display=*copied&&display;if(*copied)hold.copy_value=copy_value;}
        hold_running=hold.valid&&hold.max_gap.count()>0;
    }
    hold.signal.notify_all();
}
void VulkanRenderer::State::record_hold_copy(VkCommandBuffer cmd) {
    ensure_hold_objects();
    if(hold.image.extent.width!=extent.width||hold.image.extent.height!=extent.height||hold.image.format!=swap_format) {
        pause_hold();wait_hold_submissions();destroy_image(hold.image);
        // create_image always makes a view, which needs a viewable usage.
        const std::uint32_t shared[]{graphics_family,hold_family};
        hold.image=create_image(extent,swap_format,VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,
                                VK_SAMPLE_COUNT_1_BIT,1,1,false,hold_separate()?std::span<const std::uint32_t>(shared):std::span<const std::uint32_t>{});
    }
    hold_copy_recorded=true;
    auto& image=swap_images.at(image_index);
    VkImageMemoryBarrier swap{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};swap.srcQueueFamilyIndex=swap.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    swap.image=image.handle;swap.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    swap.oldLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;swap.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    swap.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;swap.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&swap);
    // Earlier hold copies read the previous picture: the transfer stage orders them before this write.
    transition_image(cmd,hold.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageCopy copy{};copy.srcSubresource=copy.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.extent={extent.width,extent.height,1};
    vkCmdCopyImage(cmd,image.handle,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,hold.image.handle,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
    transition_image(cmd,hold.image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT);
    swap.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;swap.newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;swap.srcAccessMask=0;swap.dstAccessMask=0;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0,0,nullptr,0,nullptr,1,&swap);
    std::lock_guard lock(hold.mutex);hold.source_seq=image_index<swap_dump_seq.size()?swap_dump_seq[image_index]:0u;
}
// Stops repeats until the next presentation that copies its image (hold.image is about to change).
void VulkanRenderer::State::pause_hold() noexcept {
    std::unique_lock lock(hold.mutex);
    hold.valid=false;hold.max_gap={};hold_running=false;
    hold.signal.wait(lock,[&]{return !hold.busy;});
    take_hold_result();
}
void VulkanRenderer::State::take_hold_result() noexcept {
    if(hold.result==VK_ERROR_OUT_OF_DATE_KHR||hold.result==VK_SUBOPTIMAL_KHR)recreate_pending=true;
    else if(hold.result!=VK_SUCCESS)loading_trace("presentation keepalive stopped: result %d",int(hold.result));
    hold.result=VK_SUCCESS;
}
// A swapchain image's last fence may belong to the other thread (a main frame fence for the
// keepalive thread, a repeat's fence for the main thread), which resets and resubmits it under its
// queue's mutex. Fences are externally synchronized for reset and submit: check it under that
// mutex instead of blocking in vkWaitForFences beside them. Such waits are short (the image has
// been through the display since).
VkResult VulkanRenderer::State::wait_shared_fence(VkFence fence) {
    const bool repeat=std::find(hold.fences.begin(),hold.fences.end(),fence)!=hold.fences.end();
    std::mutex& owner=repeat&&hold_separate()?hold_queue_mutex:queue_mutex;
    for(;;) {
        VkResult status;
        {std::lock_guard lock(owner);status=vkGetFenceStatus(device,fence);}
        if(status!=VK_NOT_READY)return status;
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
}
void VulkanRenderer::State::wait_hold_submissions() noexcept {
    for(std::size_t i=0;i<hold.fences.size();++i)if(hold.submitted[i]) {
        vkWaitForFences(device,1,&hold.fences[i],VK_TRUE,UINT64_MAX);hold.submitted[i]=false;
    }
}
void VulkanRenderer::State::hold_loop() {
    using Clock=std::chrono::steady_clock;
    std::unique_lock lock(hold.mutex);
    for(;;) {
        hold.busy=false;hold.signal.notify_all();
        hold.signal.wait(lock,[&]{return hold.stop||(hold.valid&&hold.max_gap.count()>0);});
        if(hold.stop)return;
        // Display rate: repeat as soon as the presentation before the newest (any thread) is on
        // screen (see wait_displayed: two stay queued ahead). A clock at the nominal rate
        // drifts against the display (wake-up and presentation costs, rounded refresh rates) and,
        // with nothing queued, misses a refresh whenever it slides past the compositor's deadline.
        // Without display feedback within a few refreshes (hidden window) the clock below takes over.
        bool displayed=false;
        if(hold.display&&present_ids) {
            const auto gap=hold.max_gap;
            hold.busy=true;lock.unlock();
            displayed=wait_displayed(gap*4);
            lock.lock();
            if(hold.stop||!hold.valid||!hold.max_gap.count())continue;
        }
        // A presentation is queued before its image is rendered; it reaches the display when the
        // GPU finishes it. Date the deadline from then: wait for the copy taken at its end.
        if(!displayed&&hold_separate()&&hold.dated!=hold.presents&&hold.copy_value) {
            const auto seen=hold.presents;const auto value=hold.copy_value;
            hold.busy=true;lock.unlock();
            VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};wait.semaphoreCount=1;wait.pSemaphores=&hold_copied_timeline;wait.pValues=&value;
            const auto dating=Clock::now();
            const auto waited=vkWaitSemaphores(device,&wait,250'000'000);
            if(loading_trace_enabled())loading_trace("hold dated wait=%.2f result=%d since_last=%.2f",trace_ms(dating,Clock::now()),int(waited),trace_ms(hold.last,Clock::now()));
            lock.lock();hold.busy=false;hold.signal.notify_all();
            if(hold.presents==seen) {
                hold.dated=seen;
                if(waited==VK_SUCCESS)hold.last=std::max(hold.last,Clock::now());
            }
            continue;
        }
        // Otherwise repeat when no presentation came within max_gap of the last one (ours included).
        const auto due=displayed?Clock::now():hold.last+hold.max_gap;
        if(!displayed) {
            const auto seen=hold.presents;
            if(hold.signal.wait_until(lock,due,[&]{return hold.stop||!hold.valid||!hold.max_gap.count()||hold.presents!=seen;}))continue;
        }
        hold.diag_due=due;hold.diag_woke=Clock::now();
        hold.busy=true;
        const auto copy_value=hold.copy_value;
        lock.unlock();
        VkResult result;
        try{result=present_hold(copy_value);}catch(const std::exception& error){loading_trace("presentation keepalive: %s",error.what());result=VK_ERROR_UNKNOWN;}
        lock.lock();
        // The clock's next deadline counts from this one's due time, not from when the repeat went
        // out (no slow drift behind the display); after a stall longer than max_gap from now.
        if(result==VK_SUCCESS){const auto now=Clock::now();hold.last=now-due<hold.max_gap?due:now;hold.dated=++hold.presents;}
        else if(result==VK_NOT_READY||result==VK_TIMEOUT) { // no free image (or a paced image) yet: retry in 1 ms
            hold.last=Clock::now()-hold.max_gap+std::chrono::milliseconds(1);
            if(displayed)hold.signal.wait_for(lock,std::chrono::milliseconds(1),[&]{return hold.stop;});
        }
        else{hold.result=result;hold.max_gap={};hold_running=false;}
    }
}
VkResult VulkanRenderer::State::present_hold(std::uint64_t copy_value) {
    using Clock=std::chrono::steady_clock;
    const bool diag=loading_trace_enabled();
    Clock::time_point t_fence{},t_lock_a{},t_acquire{},t_inflight{},t_record{},t_lock_q{},t_submit{},t_present{};
    const auto t_enter=Clock::now();
    {
        // A native image waiting for its paced presentation is newer than anything to repeat.
        std::lock_guard lock(pacer_mutex);
        if(paced.pending){if(diag)loading_trace("hold skip paced-pending late=%.2f",trace_ms(hold.diag_due,t_enter));return VK_NOT_READY;}
    }
    const auto slot=hold.next;
    if(hold.submitted[slot]) {
        if(const auto waited=vkWaitForFences(device,1,&hold.fences[slot],VK_TRUE,UINT64_MAX);waited!=VK_SUCCESS)return waited;
        hold.submitted[slot]=false;
    }
    t_fence=Clock::now();
    std::uint32_t index{};VkResult result;
    {
        // Not queue_mutex: polling for a free image must not hold back the loader's submissions.
        std::lock_guard lock(swapchain_mutex);
        t_lock_a=Clock::now();
        result=vkAcquireNextImageKHR(device,swapchain,0,hold.acquired[slot],VK_NULL_HANDLE,&index);
    }
    t_acquire=Clock::now();
    if(result==VK_NOT_READY||result==VK_TIMEOUT||result<0) {
        if(diag)loading_trace("hold no-image result=%d late=%.2f fence=%.2f lock=%.2f acquire=%.2f",int(result),trace_ms(hold.diag_due,hold.diag_woke),
                              trace_ms(t_enter,t_fence),trace_ms(t_fence,t_lock_a),trace_ms(t_lock_a,t_acquire));
        return result;
    }
    const bool suboptimal=result==VK_SUBOPTIMAL_KHR;
    auto& image=swap_images[index];
    if(image.in_flight)if(const auto waited=wait_shared_fence(image.in_flight);waited!=VK_SUCCESS)return waited;
    t_inflight=Clock::now();
    const auto cmd=hold.commands[slot];
    checked(vkResetCommandBuffer(cmd,0),"reset loading hold command");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    checked(vkBeginCommandBuffer(cmd,&begin),"begin loading hold command");
    VkImageMemoryBarrier barriers[2]{};
    for(auto& b:barriers){b.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};}
    // The main thread's copy into the held picture: earlier in queue order, or (own queue) waited for below.
    barriers[0].image=hold.image.handle;barriers[0].oldLayout=barriers[0].newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barriers[0].srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barriers[0].dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    // The whole image is overwritten; the transfer stage waits for the acquire semaphore.
    barriers[1].image=image.handle;barriers[1].oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;barriers[1].newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barriers[1].dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,2,barriers);
    VkImageCopy copy{};copy.srcSubresource=copy.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.extent={hold.image.extent.width,hold.image.extent.height,1};
    vkCmdCopyImage(cmd,hold.image.handle,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,image.handle,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
    barriers[1].oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;barriers[1].newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barriers[1].srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barriers[1].dstAccessMask=0;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0,0,nullptr,0,nullptr,1,&barriers[1]);
    checked(vkEndCommandBuffer(cmd),"end loading hold command");
    t_record=Clock::now();
    const VkPipelineStageFlags wait_stage=VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.waitSemaphoreCount=1;submit.pWaitSemaphores=&hold.acquired[slot];submit.pWaitDstStageMask=&wait_stage;
    submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;submit.signalSemaphoreCount=1;submit.pSignalSemaphores=&image.complete;
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};present.waitSemaphoreCount=1;present.pWaitSemaphores=&image.complete;
    present.swapchainCount=1;present.pSwapchains=&swapchain;present.pImageIndices=&index;
    if(hold_separate()) {
        const VkSemaphore waits[]{hold.acquired[slot],hold_copied_timeline},signals[]{image.complete,hold_read_timeline};
        const VkPipelineStageFlags stages[]{VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT};
        std::uint64_t wait_values[]{0,copy_value},signal_values[]{0,hold_read_value.load()+1};
        VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        timeline.waitSemaphoreValueCount=2;timeline.pWaitSemaphoreValues=wait_values;timeline.signalSemaphoreValueCount=2;timeline.pSignalSemaphoreValues=signal_values;
        submit.pNext=&timeline;submit.waitSemaphoreCount=2;submit.pWaitSemaphores=waits;submit.pWaitDstStageMask=stages;submit.signalSemaphoreCount=2;submit.pSignalSemaphores=signals;
        std::scoped_lock lock(hold_queue_mutex,swapchain_mutex);
        t_lock_q=Clock::now();
        checked(vkResetFences(device,1,&hold.fences[slot]),"reset loading hold fence"); // under its queue's lock (wait_shared_fence)
        // A main frame submitted since the repeated image was presented has copied a newer picture
        // into hold.image (its layout transitions and copy write it): read after that copy, never
        // beside it. Its picture is the one main presents next. hold_copied_value only changes under
        // hold_queue_mutex.
        wait_values[1]=std::max(copy_value,hold_copied_value);
        result=vkQueueSubmit(hold_queue,1,&submit,hold.fences[slot]);
        t_submit=Clock::now();
        hold.submitted[slot]=result==VK_SUCCESS;
        if(result==VK_SUCCESS)hold_read_value=signal_values[1];
        // The main thread acquires this image again only under swapchain_mutex, after these writes.
        image.layout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;image.in_flight=hold.fences[slot];
        PresentTag tag;tag_present(present,tag);
        if(result==VK_SUCCESS)result=vkQueuePresentKHR(hold_queue,&present);
        if(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR)note_shown(swapchain,tag,'h',signal_values[1]);
        t_present=Clock::now();
    } else {
        std::scoped_lock lock(queue_mutex,swapchain_mutex);
        t_lock_q=Clock::now();
        checked(vkResetFences(device,1,&hold.fences[slot]),"reset loading hold fence");
        result=vkQueueSubmit(graphics_queue,1,&submit,hold.fences[slot]);
        t_submit=Clock::now();
        hold.submitted[slot]=result==VK_SUCCESS;
        image.layout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;image.in_flight=hold.fences[slot];
        PresentTag tag;tag_present(present,tag);
        if(result==VK_SUCCESS)result=vkQueuePresentKHR(present_queue,&present);
        if(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR)note_shown(swapchain,tag,'h');
        t_present=Clock::now();
    }
    hold.next=(slot+1)%std::uint32_t(hold.commands.size());
    if(diag) {
        const auto sched=thread_sched();
        loading_trace("present hold image=%u seq=%u result=%d late=%.2f fence=%.2f lock=%.2f acquire=%.2f inflight=%.2f record=%.2f qlock=%.2f submit=%.2f present=%.2f run=%.2f runq=%.2f",
                      index,hold.source_seq,int(result),trace_ms(hold.diag_due,hold.diag_woke),trace_ms(t_enter,t_fence),trace_ms(t_fence,t_lock_a),
                      trace_ms(t_lock_a,t_acquire),trace_ms(t_acquire,t_inflight),trace_ms(t_inflight,t_record),trace_ms(t_record,t_lock_q),
                      trace_ms(t_lock_q,t_submit),trace_ms(t_submit,t_present),sched.run_ms-hold.diag_sched.run_ms,sched.wait_ms-hold.diag_sched.wait_ms);
        hold.diag_sched=sched;
    }
    return result==VK_SUCCESS&&suboptimal?VK_SUBOPTIMAL_KHR:result;
}
bool VulkanRenderer::State::present_one(VkFence paced_after) {
    if(!acquired||!frame_rendered)return false;
    const auto complete=swap_images[image_index].complete;
    if(paced_after) {
        {
            std::lock_guard lock(pacer_mutex);
            paced=PacedPresent{swapchain,image_index,complete,paced_after,true};paced.keep=hold_copied;paced.gap=hold_gap;paced.display=hold_display;paced.copy_value=hold_copied_value;
            if(!pacer.joinable())pacer=std::thread([this]{pacer_loop();});
        }
        pacer_signal.notify_all();
        acquired=false;frame_rendered=false;frame_index=(frame_index+1)%static_cast<std::uint32_t>(frames.size());
        presented=true;return true;
    }
    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};info.waitSemaphoreCount=1;info.pWaitSemaphores=&complete;info.swapchainCount=1;info.pSwapchains=&swapchain;info.pImageIndices=&image_index;
    VkResult result;
    {
        PresentTag tag;
        const auto t0=std::chrono::steady_clock::now();
        std::scoped_lock lock(queue_mutex,swapchain_mutex);
        const auto t1=std::chrono::steady_clock::now();
        tag_present(info,tag);
        result=vkQueuePresentKHR(present_queue,&info);
        if(result==VK_SUCCESS||result==VK_SUBOPTIMAL_KHR)note_shown(swapchain,tag,'d');
        if(loading_trace_enabled()){const auto t2=std::chrono::steady_clock::now();if(trace_ms(t0,t2)>=1)loading_trace("lock main-present wait=%.2f held=%.2f",trace_ms(t0,t1),trace_ms(t1,t2));}
    }
    if(loading_trace_enabled())loading_trace("present direct image=%u seq=%u result=%d",image_index,image_index<swap_dump_seq.size()?swap_dump_seq[image_index]:0u,int(result));
    // The replay records intervals only for frames that reached presentation.
    if(result==VK_ERROR_OUT_OF_DATE_KHR){frames[frame_index].timed=false;ao_history.valid=false;}
    acquired=false;frame_rendered=false;frame_index=(frame_index+1)%static_cast<std::uint32_t>(frames.size());
    if(result==VK_ERROR_OUT_OF_DATE_KHR){recreate_pending=true;presented=false;return false;}
    if(result==VK_SUBOPTIMAL_KHR)recreate_pending=true;else checked(result,"present image");
    presented=true;return true;
}
VkCommandBuffer VulkanRenderer::State::begin_commands() {
    if(immediate_recording||frames[frame_index].recording)throw std::runtime_error("Vulkan nested command/upload batch is forbidden");
    service_window();
    auto& frame=frames[frame_index];
    // Captures/uploads share owned ranges, not a recording render pass or borrowed decoder storage.
    if(frame.submitted){checked(vkWaitForFences(device,1,&frame.fence,VK_TRUE,UINT64_MAX),"wait upload slot");completed_serial=std::max(completed_serial,frame.serial);frame.submitted=false;}
    checked(vkWaitForFences(device,1,&immediate_fence,VK_TRUE,UINT64_MAX),"wait upload command");
    checked(vkResetCommandPool(device,immediate_pool,0),"reset upload command pool");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    checked(vkBeginCommandBuffer(immediate_command,&begin),"begin upload command");immediate_recording=true;return immediate_command;
}
void VulkanRenderer::State::finish_commands(VkCommandBuffer command,bool wait) {
    if(!immediate_recording||command!=immediate_command)throw std::runtime_error("Vulkan command batch ownership mismatch");
    checked(vkEndCommandBuffer(command),"end upload command");immediate_recording=false;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.commandBufferCount=1;submit.pCommandBuffers=&command;
    checked(vkResetFences(device,1,&immediate_fence),"reset upload fence");
    {
        const auto t0=std::chrono::steady_clock::now();
        std::lock_guard queue(queue_mutex);
        const auto t1=std::chrono::steady_clock::now();
        checked(vkQueueSubmit(graphics_queue,1,&submit,immediate_fence),"submit upload command");
        if(loading_trace_enabled()){const auto t2=std::chrono::steady_clock::now();if(trace_ms(t0,t2)>=1)loading_trace("lock upload-submit wait=%.2f held=%.2f",trace_ms(t0,t1),trace_ms(t1,t2));}
    }
    // All non-frame batches are synchronous: callbacks may mutate/free their source immediately.
    (void)wait;checked(vkWaitForFences(device,1,&immediate_fence,VK_TRUE,UINT64_MAX),"finish upload command");
}
std::uint32_t VulkanRenderer::State::memory_type(std::uint32_t bits,VkMemoryPropertyFlags required,VkMemoryPropertyFlags preferred) const {
    std::uint32_t fallback=invalid_id;
    for(std::uint32_t i=0;i<memory_properties.memoryTypeCount;++i)if((bits&(1u<<i))&&(memory_properties.memoryTypes[i].propertyFlags&required)==required) {
        if((memory_properties.memoryTypes[i].propertyFlags&preferred)==preferred)return i;
        if(fallback==invalid_id)fallback=i;
    }
    if(fallback!=invalid_id)return fallback;
    throw std::runtime_error("Vulkan device has no compatible memory type");
}
Buffer VulkanRenderer::State::create_buffer(VkDeviceSize size,VkBufferUsageFlags usage,VkMemoryPropertyFlags flags,bool address) {
    if(!size)throw std::runtime_error("Vulkan zero-size buffer allocation");
    Buffer result;result.size=size;
    try {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};info.size=size;info.usage=usage|(address?VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT:0);info.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        checked(vkCreateBuffer(device,&info,nullptr,&result.handle),"create buffer");VkMemoryRequirements requirements{};vkGetBufferMemoryRequirements(device,result.handle,&requirements);result.allocation_size=requirements.size;
        const auto fallback=memory_type(requirements.memoryTypeBits,flags,(flags&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)?VK_MEMORY_PROPERTY_HOST_COHERENT_BIT:0);
        auto type=fallback;
        // Secondary rays revisit scattered frame tables. Prefer coherent mapped
        // VRAM on a full-size heap, not a small host-visible BAR aperture.
        if(rt_enabled&&settings.rt_quality&&(flags&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)&&(usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
            constexpr auto local=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            const auto candidate=memory_type(requirements.memoryTypeBits,flags,local);
            const auto& memory=memory_properties.memoryTypes[candidate];
            if((memory.propertyFlags&local)==local&&memory_properties.memoryHeaps[memory.heapIndex].size>=1024ull*1024*1024)
                type=candidate;
        }
        VkMemoryAllocateFlagsInfo allocation_flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};allocation_flags.flags=VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};allocation.allocationSize=requirements.size;allocation.memoryTypeIndex=type;if(address)allocation.pNext=&allocation_flags;
        auto status=vkAllocateMemory(device,&allocation,nullptr,&result.memory);
        if(status==VK_ERROR_OUT_OF_DEVICE_MEMORY&&type!=fallback) {
            allocation.memoryTypeIndex=fallback;
            status=vkAllocateMemory(device,&allocation,nullptr,&result.memory);
        }
        checked(status,"allocate buffer memory");
        result.coherent=(memory_properties.memoryTypes[allocation.memoryTypeIndex].propertyFlags&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)!=0;
        checked(vkBindBufferMemory(device,result.handle,result.memory,0),"bind buffer memory");
        if(flags&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)checked(vkMapMemory(device,result.memory,0,VK_WHOLE_SIZE,0,&result.mapped),"map buffer memory");
        if(address){VkBufferDeviceAddressInfo query{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};query.buffer=result.handle;result.address=vkGetBufferDeviceAddress(device,&query);if(!result.address)throw std::runtime_error("Vulkan buffer device address is zero");}
        return result;
    }catch(...){destroy_buffer(result);throw;}
}
void VulkanRenderer::State::destroy_buffer(Buffer& buffer) noexcept {
    if(!device)return;
    if(buffer.mapped)vkUnmapMemory(device,buffer.memory);
    if(buffer.handle)vkDestroyBuffer(device,buffer.handle,nullptr);
    if(buffer.memory)vkFreeMemory(device,buffer.memory,nullptr);
    buffer={};
}
BufferRange VulkanRenderer::State::upload_bytes(std::span<const std::byte> bytes,VkDeviceSize alignment,VkBufferUsageFlags usage) {
    if(bytes.empty())throw std::runtime_error("Vulkan empty upload range");
    auto& frame=frames[frame_index];
    // A synchronous loading present may advance the slot during preparation.
    // Never reset ranges/descriptors belonging to an acquired or recording batch.
    if(frame.submitted&&!acquired&&!immediate_recording)retire_frame(frame);
    if(frame.submitted)throw std::runtime_error("Vulkan upload attempts to overwrite an in-flight frame slot");
    if(usage&VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)alignment=std::max(alignment,properties.limits.minUniformBufferOffsetAlignment);
    if(usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)alignment=std::max(alignment,properties.limits.minStorageBufferOffsetAlignment);
    alignment=std::max<VkDeviceSize>(alignment,16);
    const auto size=static_cast<VkDeviceSize>(bytes.size());
    for(auto& block:frame.uploads) {
        const auto offset=aligned(block.used,alignment);
        if(offset>block.buffer.size||size>block.buffer.size-offset)continue;
        std::memcpy(static_cast<std::byte*>(block.buffer.mapped)+offset,bytes.data(),bytes.size());flush_buffer(block.buffer,offset,size);block.used=offset+size;
        return {block.buffer.handle,offset,size,block.buffer.address+offset};
    }
    constexpr VkDeviceSize minimum=4*1024*1024;
    VkDeviceSize capacity=std::max(minimum,aligned(size,alignment));
    if(!frame.uploads.empty()&&frame.uploads.back().buffer.size<=std::numeric_limits<VkDeviceSize>::max()/2)capacity=std::max(capacity,frame.uploads.back().buffer.size*2);
    VkBufferUsageFlags all=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if(rt_enabled)all|=VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    UploadBlock block;block.buffer=create_buffer(capacity,all|usage,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,true);
    try{frame.uploads.push_back(block);}catch(...){destroy_buffer(block.buffer);throw;}
    auto& owned=frame.uploads.back();std::memcpy(owned.buffer.mapped,bytes.data(),bytes.size());flush_buffer(owned.buffer,0,size);owned.used=size;
    return {owned.buffer.handle,0,size,owned.buffer.address};
}
void VulkanRenderer::State::flush_buffer(const Buffer& buffer,VkDeviceSize offset,VkDeviceSize size) {
    if(offset>buffer.size||size>buffer.size-offset)throw std::runtime_error("Vulkan mapped flush exceeds buffer range");
    if(buffer.coherent||!size)return;
    const auto atom=properties.limits.nonCoherentAtomSize;const auto first=offset-offset%atom;
    const auto end=std::min(aligned(offset+size,atom),buffer.allocation_size);
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};range.memory=buffer.memory;range.offset=first;range.size=end-first;
    checked(vkFlushMappedMemoryRanges(device,1,&range),"flush noncoherent upload");
}
Image VulkanRenderer::State::create_image(VkExtent2D size,VkFormat format,VkImageUsageFlags usage,VkSampleCountFlagBits count,std::uint32_t layers,std::uint32_t mips,bool cube,std::span<const std::uint32_t> shared_families) {
    if(!size.width||!size.height||!layers||!mips||(cube&&(layers!=6||size.width!=size.height)))throw std::runtime_error("Invalid Vulkan image extent/layers/mips");
    Image result;result.format=format;result.extent=size;result.layers=layers;result.mip_levels=mips;result.samples=count;
    try {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};info.flags=cube?VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT:0;info.imageType=VK_IMAGE_TYPE_2D;info.format=format;info.extent={size.width,size.height,1};info.mipLevels=mips;info.arrayLayers=layers;info.samples=count;info.tiling=VK_IMAGE_TILING_OPTIMAL;info.usage=usage;info.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        if(shared_families.size()>1){info.sharingMode=VK_SHARING_MODE_CONCURRENT;info.queueFamilyIndexCount=std::uint32_t(shared_families.size());info.pQueueFamilyIndices=shared_families.data();}
        checked(vkCreateImage(device,&info,nullptr,&result.handle),"create image");VkMemoryRequirements requirements{};vkGetImageMemoryRequirements(device,result.handle,&requirements);
        VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};allocation.allocationSize=requirements.size;allocation.memoryTypeIndex=memory_type(requirements.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        checked(vkAllocateMemory(device,&allocation,nullptr,&result.memory),"allocate image memory");checked(vkBindImageMemory(device,result.handle,result.memory,0),"bind image memory");
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};view.image=result.handle;view.format=format;view.viewType=cube?VK_IMAGE_VIEW_TYPE_CUBE:layers>1?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D;
        VkImageAspectFlags aspect=VK_IMAGE_ASPECT_COLOR_BIT;
        if(format==VK_FORMAT_D24_UNORM_S8_UINT||format==VK_FORMAT_D32_SFLOAT_S8_UINT)aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        else if(format==VK_FORMAT_D32_SFLOAT||format==VK_FORMAT_D16_UNORM)aspect=VK_IMAGE_ASPECT_DEPTH_BIT;
        view.subresourceRange={aspect,0,mips,0,layers};checked(vkCreateImageView(device,&view,nullptr,&result.view),"create image view");return result;
    }catch(...){destroy_image(result);throw;}
}
void VulkanRenderer::State::destroy_image(Image& image) noexcept {
    if(!device)return;
    if(image.view)vkDestroyImageView(device,image.view,nullptr);
    if(image.handle)vkDestroyImage(device,image.handle,nullptr);
    if(image.memory)vkFreeMemory(device,image.memory,nullptr);
    image={};
}
void VulkanRenderer::State::transition_image(VkCommandBuffer command,Image& image,VkImageLayout layout,VkPipelineStageFlags source_stage,VkAccessFlags source_access,VkPipelineStageFlags destination_stage,VkAccessFlags destination_access) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};barrier.oldLayout=image.layout;barrier.newLayout=layout;barrier.srcAccessMask=source_access;barrier.dstAccessMask=destination_access;barrier.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;barrier.image=image.handle;
    VkImageAspectFlags aspect=VK_IMAGE_ASPECT_COLOR_BIT;
    if(image.format==VK_FORMAT_D24_UNORM_S8_UINT||image.format==VK_FORMAT_D32_SFLOAT_S8_UINT)aspect=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
    else if(image.format==VK_FORMAT_D32_SFLOAT||image.format==VK_FORMAT_D16_UNORM)aspect=VK_IMAGE_ASPECT_DEPTH_BIT;
    barrier.subresourceRange={aspect,0,image.mip_levels,0,image.layers};
    if(image.layout==VK_IMAGE_LAYOUT_UNDEFINED){barrier.srcAccessMask=0;source_stage=VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;}
    vkCmdPipelineBarrier(command,source_stage,destination_stage,0,0,nullptr,0,nullptr,1,&barrier);image.layout=layout;
}
void VulkanRenderer::State::readback(std::span<std::uint8_t> rgba,std::size_t row_pitch,bool ao,bool generated) {
    if(!acquired||!frame_rendered)throw std::runtime_error("Vulkan readback requires a rendered frame before present");
    if(ao&&!ao_history.valid)throw std::runtime_error("No temporal AO receiver for this frame");
    if(generated&&!generated_pending)throw std::runtime_error("No interpolated frame available");
    auto& image=ao?ao_history.targets[ao_history.write^1u].color:generated?fsr_generated_target.color:output_target.color;
    const auto size=ao?scene_target.extent:extent;
    if(image.format!=(ao?VK_FORMAT_R32G32B32A32_SFLOAT:VK_FORMAT_R8G8B8A8_UNORM)||
       image.extent.width!=size.width||image.extent.height!=size.height)
        throw std::runtime_error("Vulkan readback target format or size mismatch");
    const auto width=static_cast<std::size_t>(size.width),height=static_cast<std::size_t>(size.height);
    const std::size_t pixel_bytes=ao?16:4;
    if(width>std::numeric_limits<std::size_t>::max()/pixel_bytes)throw std::runtime_error("Vulkan readback width overflow");
    const auto row=width*pixel_bytes;
    if(!height||row_pitch<row||(height-1&&row_pitch>(std::numeric_limits<std::size_t>::max()-row)/(height-1)))throw std::runtime_error("Vulkan readback row pitch overflow or undersized pitch");
    const auto required=(height-1)*row_pitch+row;
    if(rgba.size()<required||height>std::numeric_limits<std::size_t>::max()/row)throw std::runtime_error("Vulkan readback output span is too small");
    Buffer staging=create_buffer(row*height,VK_BUFFER_USAGE_TRANSFER_DST_BIT,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    try {
        const auto command=begin_commands();const auto previous=image.layout;
        transition_image(command,image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferImageCopy copy{};copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={size.width,size.height,1};vkCmdCopyImageToBuffer(command,image.handle,image.layout,staging.handle,1,&copy);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;host.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;host.buffer=staging.handle;host.size=VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
        transition_image(command,image,previous,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_ACCESS_TRANSFER_READ_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT);finish_commands(command,true);
        if(!staging.coherent){VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};range.memory=staging.memory;range.size=VK_WHOLE_SIZE;checked(vkInvalidateMappedMemoryRanges(device,1,&range),"invalidate SDR readback");}
        for(std::size_t y=0;y<height;++y)std::memcpy(rgba.data()+y*row_pitch,static_cast<const std::uint8_t*>(staging.mapped)+y*row,row);
    }catch(...){destroy_buffer(staging);throw;}
    destroy_buffer(staging);
}
bool VulkanRenderer::State::camera_continuous() const {
    const auto& old=ao_history.camera;
    const auto delta=camera.position-old.position;
    // A roll changes screen orientation without changing the forward axis.
    auto aligned_axis=[&](int row) {
        auto axis=[row](const Matrix& m) { return normalized(Vec3{m[row],m[row+4],m[row+8]}); };
        return dot(axis(camera.view),axis(old.view))>0.8660254f;
    };
    // Reject cuts beyond two hull widths, 30 degrees, projection changes or long time gaps.
    return tick_milliseconds-ao_history.tick<=500&&
        camera.reference_fov_degrees==old.reference_fov_degrees&&camera.near_plane==old.near_plane&&
        delta.x*delta.x+delta.y*delta.y+delta.z*delta.z<44.0f*44.0f&&aligned_axis(2)&&aligned_axis(1);
}
void VulkanRenderer::State::render(const RenderScene& scene,std::span<const InterfaceQuad> quads) {
    if(acquired||immediate_recording)throw std::runtime_error("Vulkan render called across an unfinished frame/upload");
    capture_mode=CaptureMode::ordinary;
    const bool detailed=gpu_csv&&scene.level&&(scene.gameplay_frame||timing);
    auto mark=[&](GpuCsv::CpuStage stage) {
        if(detailed)gpu_csv->marks[stage]=GpuCsv::Clock::now();
    };
    mark(GpuCsv::loop);
    // Internal preparation owns the same retired upload/descriptor slot as explicit prepare().
    retire_frame(frames[frame_index]);
    mark(GpuCsv::retire);
    prepare_resources(scene,quads);resources_dirty=false;
    // Republish replacement cube images synchronously, before acquiring/recording ordinary sampling.
    if(scene.level&&original.reflections&&reflections_pending&&!reflection_path.empty()){LoadingTraceScope trace_scope{"vk render-time cube resources",0};prepare_cube_resources(scene,reflection_path);}
    mark(GpuCsv::resources);
    if(!begin_frame()){ao_history.valid=fsr_valid=false;return;}
    mark(GpuCsv::acquire);
    fsr_active=false;
    prepare_frame_geometry(scene);
    prepare_fsr(scene);
    prepare_water(scene); // water hook
    mark(GpuCsv::geometry);
    if(rt_enabled) {
        {LoadingTraceScope trace_scope{"vk prepare_acceleration",20};prepare_acceleration(scene);}
        update_ray_parameters(scene);
        gpu_frame.ao[3]=(gpu_frame.flags[1]&(32u|4u))==(32u|4u)&&settings.ray_gi_filter;
        if(scene.level&&!ray_pipelines_ready)warm_ray_pipelines();
    }
    auto& frame=frames[frame_index];VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    checked(vkBeginCommandBuffer(frame.command,&begin),"begin frame command");frame.recording=true;
    mark(GpuCsv::acceleration);
    const unsigned queries=detailed?GpuCsv::query_count:2;
    if(timing||detailed) {
        if(!frame.timestamps) {
            VkQueryPoolCreateInfo pool{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            pool.queryType=VK_QUERY_TYPE_TIMESTAMP;
            pool.queryCount=gpu_csv?GpuCsv::query_count:2;
            checked(vkCreateQueryPool(device,&pool,nullptr,&frame.timestamps),"create GPU timestamp pool");
        }
        vkCmdResetQueryPool(frame.command,frame.timestamps,0,queries);
        vkCmdWriteTimestamp(frame.command,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,frame.timestamps,0);
    }
    auto stamp=[&](unsigned index){
        vkCmdWriteTimestamp(frame.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,frame.timestamps,index);
    };
    if(rt_enabled)record_acceleration(frame.command);
    if(detailed)stamp(1);
    upload_material_tables(frame.command);
    record_water_field(frame.command); // water hook
    if(fsr_active)record_fsr_inputs(frame.command,scene);
    if(detailed)stamp(2);
    mark(GpuCsv::upload);
    const bool filter=(gpu_frame.flags[1]&32u)!=0;
    store_scene=previous_scene.framebuffer&&scene.level&&!(original.motion_blur&&scene.player_effect);
    const bool receiver_pass=filter||store_scene;
    if(receiver_pass) {
        // The receiver and scene use distinct descriptor sets. Never sample an active attachment.
        auto& receiver=ao_history.targets[ao_history.write];
        begin_target(frame.command,receiver,{});
        record_world_entities(frame.command,scene,CaptureMode::ordinary);
        end_target(frame.command,receiver);
        if(filter)bind_material_tables(receiver.color.view);
    }
    if(detailed)stamp(3);
    mark(GpuCsv::guide);
    begin_target(frame.command,scene_target,scene.clear_color);
    record_world_entities(frame.command,scene,CaptureMode::ordinary);record_history_consume(frame.command,scene);
    if(detailed)stamp(4);
    mark(GpuCsv::world);
    record_post(frame.command,quads);
    end_target(frame.command,output_target);
    if(store_scene)record_scene_history(frame.command);
    record_output_to_swapchain(frame.command);
    if(timing||detailed)stamp(queries-1);
    mark(GpuCsv::post);
    submit_frame();
    mark(GpuCsv::submit);
    frame.timed=timing;
    if(detailed)gpu_csv->submitted(*this,scene);
    fsr_valid=fsr_active;
    if(fsr_active) {
        ++fsr_index;
        ++frame_counts.upscaled;
    }
    previous_scene_valid=store_scene;
    ao_history.valid=receiver_pass;
    if(receiver_pass||fsr_active||exposure.valid||gpu_frame.transport[0]) {
        if(receiver_pass)ao_history.write^=1u;
        ao_history.camera=camera;
        ao_history.projection=view_projection;
        ao_history.tick=tick_milliseconds;
        if(receiver_pass||fsr_active)ao_history.phase=gpu_frame.ao[2];
    }
    if(fsr_active)commit_fsr_inputs();
}
void VulkanRenderer::State::render_loading(std::span<const InterfaceQuad> quads) {
    if(acquired||immediate_recording)throw std::runtime_error("Vulkan loading render called across an unfinished frame/upload");
    ao_history.valid=false;
    store_scene=previous_scene_valid=false;
    fsr_valid=fsr_active=generated_pending=false;
    capture_mode=CaptureMode::loading;
    // Game has already destroyed the outgoing Level at precommit progress callbacks.
    // Retire the upload slot, admit only UI, and leave world identity/dirty state untouched.
    retire_frame(frames[frame_index]);prepare_interface_resources(quads);
    if(!begin_frame())return;
    prepare_frame_tables();
    auto& frame=frames[frame_index];VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    checked(vkBeginCommandBuffer(frame.command,&begin),"begin loading command");frame.recording=true;upload_material_tables(frame.command);
    begin_target(frame.command,scene_target,{0,0,0,1});
    record_post(frame.command,quads);
    end_target(frame.command,output_target);record_output_to_swapchain(frame.command);submit_frame();
}

bool VulkanRenderer::State::render_held_frame() {
    if(acquired||immediate_recording)throw std::runtime_error("Vulkan held frame called across an unfinished frame/upload");
    if(!output_holds_frame)return false;
    // output_target is only sampled again; histories stay as the last game frame left them.
    if(generated_pending)return false;
    capture_mode=CaptureMode::loading;
    // A swapchain rebuild would discard output_target: then the frame is gone.
    int width{},height{};SDL_Vulkan_GetDrawableSize(window,&width,&height);resize(width,height);
    if(recreate_pending||!swapchain)return false;
    retire_frame(frames[frame_index]);
    if(!begin_frame())return false;
    auto& frame=frames[frame_index];VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    checked(vkBeginCommandBuffer(frame.command,&begin),"begin held frame command");frame.recording=true;
    record_output_to_swapchain(frame.command);submit_frame();
    return true;
}
VulkanRenderer::VulkanRenderer(SDL_Window* window,AssetStore& assets,MaterialLibrary& materials,const Settings& settings)
    :state_(std::make_unique<State>(window,assets,materials,settings)){}
VulkanRenderer::~VulkanRenderer()=default;
const VulkanCapabilities& VulkanRenderer::capabilities() const noexcept { return state_->capabilities; }
void VulkanRenderer::resize(int width,int height){state_->resize(width,height);}
void VulkanRenderer::apply_settings(const Settings& settings){state_->apply_settings(settings);}
void VulkanRenderer::apply_original_options(const OriginalGraphicsOptions& options){state_->apply_original_options(options);}
void VulkanRenderer::prepare(const RenderScene& scene,std::span<const InterfaceQuad> quads) {
    auto& state=*state_;if(state.acquired||state.immediate_recording)throw std::runtime_error("Vulkan prepare called across an unfinished frame/upload");
    state.retire_frame(state.frames[state.frame_index]);state.prepare_resources(scene,quads);state.resources_dirty=false;
    if(scene.level&&state.original.reflections&&state.reflections_pending&&!state.reflection_path.empty())state.prepare_cube_resources(scene,state.reflection_path);
}
void VulkanRenderer::prepare_level(const Level& level,std::uint64_t generation,LevelProgress progress,void* context) {
    auto& state=*state_;if(state.acquired||state.immediate_recording)throw std::runtime_error("Vulkan level callback crossed an unfinished frame/upload");
    state.wait_idle();state.retire_frame(state.frames[state.frame_index]);state.prepare_level_resources(level,generation,progress,context);
}
void VulkanRenderer::prepare_reflections(const RenderScene& scene,std::string_view path) {
    auto& state=*state_;if(state.acquired||state.immediate_recording)throw std::runtime_error("Vulkan reflection preparation crossed an unfinished frame/upload");
    state.wait_idle();state.retire_frame(state.frames[state.frame_index]);state.prepare_cube_resources(scene,path);
}
void VulkanRenderer::render(const RenderScene& scene,std::span<const InterfaceQuad> quads){state_->render(scene,quads);}
void VulkanRenderer::render_loading(std::span<const InterfaceQuad> quads){state_->render_loading(quads);}
bool VulkanRenderer::render_held_frame(){return state_->render_held_frame();}
void VulkanRenderer::set_present_keepalive(std::chrono::nanoseconds max_gap,bool display_rate){state_->keepalive=max_gap;state_->keepalive_display=display_rate;}
void VulkanRenderer::preload(std::span<const Material* const> materials,std::span<const InterfaceQuad> quads,std::span<const Mesh* const> meshes) {
    auto& state=*state_;if(state.acquired||state.immediate_recording)throw std::runtime_error("Vulkan preload crossed an unfinished frame/upload");
    state.retire_frame(state.frames[state.frame_index]);state.preload(materials,quads,meshes);
}
void VulkanRenderer::prepare_loading(std::span<const InterfaceQuad> quads) {
    auto& state=*state_;if(state.acquired||state.immediate_recording)throw std::runtime_error("Vulkan loading preparation crossed an unfinished frame/upload");
    state.retire_frame(state.frames[state.frame_index]);state.prepare_interface_resources(quads);
}
void VulkanRenderer::readback(std::span<std::uint8_t> rgba,std::size_t pitch){state_->readback(rgba,pitch);}
void VulkanRenderer::readback_ao(std::span<float> guide) {
    state_->readback({reinterpret_cast<std::uint8_t*>(guide.data()),guide.size_bytes()},
                     std::size_t(state_->scene_target.extent.width)*4*sizeof(float),true);
}
VulkanRenderer::FrameCounts VulkanRenderer::frame_counts() const noexcept{return state_->frame_counts;}
std::int64_t VulkanRenderer::generated_present_ns() const noexcept {
    const auto at=state_->generated_presented;
    return at==decltype(at){}?0:std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
}
std::int64_t VulkanRenderer::paced_native_present_ns() const noexcept {
    const auto at=state_->paced_native;
    return at==decltype(at){}?0:std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
}
std::int64_t VulkanRenderer::paced_midpoint_ready_ns() const noexcept {
    const auto at=state_->paced_ready;
    return at==decltype(at){}?0:std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
}
void VulkanRenderer::readback_generated(std::span<std::uint8_t> rgba,std::size_t pitch){state_->readback(rgba,pitch,false,true);}
bool VulkanRenderer::present(){return state_->present();}
bool VulkanRenderer::frame_ready() const noexcept{return state_->acquired&&state_->frame_rendered;}
VulkanRenderer::LevelLighting VulkanRenderer::level_lighting() const noexcept {
    const auto& c=state_->light_counts;
    LevelLighting result{c[0],c[1],c[2],c[3],state_->level_sun.has_value(),state_->light_floor.flat,state_->light_floor.value,{}};
    const auto& rows=state_->gpu_lights;
    for(std::size_t k=0;k<result.lamps.size()&&k<c[2]&&6+3*k+2<rows.size();++k) {
        const auto &a=rows[6+3*k],&b=rows[6+3*k+1],&r=rows[6+3*k+2];
        result.lamps[k]={a[0],a[1],a[2],a[3],b[3],r[0],r[2]};
    }
    return result;
}
void VulkanRenderer::scene_size(int& width,int& height) const noexcept {
    width=int(state_->scene_target.extent.width);
    height=int(state_->scene_target.extent.height);
}
void VulkanRenderer::set_gpu_timing(bool enabled) noexcept{state_->timing=enabled&&state_->timestamp_mask;}
void VulkanRenderer::restart_history() noexcept{state_->ao_history.valid=state_->fsr_valid=false;state_->fsr_index=0;}
std::vector<double> VulkanRenderer::take_gpu_times(){return std::move(state_->gpu_times);}
void VulkanRenderer::after_present(const RenderScene& scene,std::span<const InterfaceQuad> quads) {
    auto& state=*state_;if(!state.presented)return;
    if(state.capture_mode==CaptureMode::ordinary)state.record_history_after_present(scene,quads);
    state.presented=false;
}
} // namespace pusu

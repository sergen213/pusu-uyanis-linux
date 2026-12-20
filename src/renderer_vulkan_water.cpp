// Enhanced water (settings water_quality=1): the Vulkan side of docs/WATER.md.
// The scene pass is split once the opaque world and the characters are drawn. Its colour and depth are copied, the
// pass resumes, and each authored liquid surface is drawn once by shaders/vulkan/water.glsl in place of its original
// pass stack. Particles follow, so splashes still draw over the water. Nothing here runs in a view without water.
#include "renderer_vulkan_private.hpp"
#include "renderer_vulkan_water_shaders.hpp"
#include "water.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <stdexcept>

namespace pusu {
namespace {
using namespace vk_detail;
void checked(VkResult result,const char* operation) {
    if(result!=VK_SUCCESS)throw std::runtime_error(std::string(operation)+" failed ("+std::to_string(result)+")");
}
constexpr unsigned body_limit=8,lattice_samples=36;
struct GpuWaterBody { std::array<float,4> flow{},shape{0,0,1,1},lattice{},extra{}; };
// shaders/vulkan/water.glsl `Water`, std140.
struct GpuWater {
    std::array<float,4> ray_x{},ray_y{},ray_z{},screen{},clock{},ripple{},ripple_info{},detail{};
    std::array<GpuWaterBody,body_limit> bodies{};
    std::array<std::array<float,4>,2*lattice_samples*body_limit> lights{};
};
static_assert(sizeof(GpuWater)==8*16+body_limit*64+576*16);
// water_caustics.vert kCells / kMargin.
constexpr std::uint32_t caustic_size=512,caustic_levels=5,caustic_cells=256,caustic_margin=32;
constexpr std::uint32_t caustic_vertices=6u*(caustic_cells+2*caustic_margin)*(caustic_cells+2*caustic_margin);
// water_noise.frag: the calm-surface noise tile and its full mip chain.
constexpr std::uint32_t noise_size=256,noise_levels=9;
// water_field.comp buffers.
struct KickBuffer { std::uint32_t count{},pad[3]{};water_field::Kick kicks[water_field::max_kicks]; };
struct BodyBuffer { std::uint32_t count{},pad[3]{};water_field::Body bodies[water_field::max_bodies]; };
struct SheetBuffer { std::uint32_t count{},pad[3]{};water_field::SheetRect sheets[water_field::max_sheets]; };
static_assert(sizeof(KickBuffer)==16+16*water_field::max_kicks&&sizeof(BodyBuffer)==16+32*water_field::max_bodies&&
              sizeof(SheetBuffer)==16+16*water_field::max_sheets);
constexpr VkDeviceSize field_cells=VkDeviceSize(water_field::cells)*water_field::cells;
constexpr std::uint32_t field_threads=256;
// Workgroups of a pass: one per line for the transforms, one per 16 x 16 tile (or 256 wave numbers) otherwise.
constexpr std::uint32_t field_groups(int pass) {
    return pass==1||pass==2||pass==4||pass==5?std::uint32_t(water_field::cells):std::uint32_t(field_cells/field_threads);
}
float srgb_linear(float value) {
    // Light-grid values run to four times white; keep the overbright part linear.
    const float base=std::clamp(value,0.0f,1.0f);
    return (base<=0.04045f?base/12.92f:std::pow((base+0.055f)/1.055f,2.4f))*std::max(value,1.0f);
}
VkRenderPass scene_pass(VkDevice device,VkFormat color,VkFormat depth,VkSampleCountFlagBits samples,bool resume) {
    // Attachment order and formats of the quality targets (colour, depth, resolve), so their framebuffers and
    // pipelines stay compatible. The first half keeps depth, the second half loads what the first drew.
    const bool resolve=samples!=VK_SAMPLE_COUNT_1_BIT;
    std::array<VkAttachmentDescription,3> attachments{};
    attachments[0].format=color;attachments[0].samples=samples;
    attachments[0].loadOp=resume?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_CLEAR;attachments[0].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;attachments[0].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout=attachments[0].finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[1].format=depth;attachments[1].samples=samples;
    attachments[1].loadOp=resume?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[1].storeOp=resume?VK_ATTACHMENT_STORE_OP_DONT_CARE:VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].stencilLoadOp=resume?VK_ATTACHMENT_LOAD_OP_DONT_CARE:VK_ATTACHMENT_LOAD_OP_CLEAR;attachments[1].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout=attachments[1].finalLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[2]=attachments[0];attachments[2].samples=VK_SAMPLE_COUNT_1_BIT;attachments[2].loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    const VkAttachmentReference color_ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},depth_ref{1,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
        resolve_ref{2,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};subpass.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount=1;subpass.pColorAttachments=&color_ref;subpass.pDepthStencilAttachment=&depth_ref;
    if(resolve)subpass.pResolveAttachments=&resolve_ref;
    std::array<VkSubpassDependency,2> dependencies{};
    dependencies[0].srcSubpass=VK_SUBPASS_EXTERNAL;dependencies[0].dstSubpass=0;
    dependencies[0].srcStageMask=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[0].dstStageMask=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT|VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[0].srcAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    // Dependencies are part of render-pass compatibility: keep them exactly as the quality targets declare them.
    dependencies[0].dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass=0;dependencies[1].dstSubpass=VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask=dependencies[0].dstStageMask;dependencies[1].dstStageMask=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[1].srcAccessMask=dependencies[0].dstAccessMask;dependencies[1].dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};info.attachmentCount=resolve?3:2;info.pAttachments=attachments.data();
    info.subpassCount=1;info.pSubpasses=&subpass;info.dependencyCount=2;info.pDependencies=dependencies.data();
    VkRenderPass result{};checked(vkCreateRenderPass(device,&info,nullptr,&result),"Creating water scene pass");return result;
}
VkRenderPass color_pass(VkDevice device,std::span<const VkFormat> formats,bool clear) {
    std::array<VkAttachmentDescription,2> attachments{};std::array<VkAttachmentReference,2> references{};
    for(std::size_t i=0;i<formats.size();++i) {
        auto& a=attachments[i];a.format=formats[i];a.samples=VK_SAMPLE_COUNT_1_BIT;
        a.loadOp=clear?VK_ATTACHMENT_LOAD_OP_CLEAR:VK_ATTACHMENT_LOAD_OP_DONT_CARE;a.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
        a.initialLayout=a.finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        references[i]={std::uint32_t(i),VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    }
    VkSubpassDescription subpass{};subpass.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount=std::uint32_t(formats.size());subpass.pColorAttachments=references.data();
    std::array<VkSubpassDependency,2> dependencies{};
    dependencies[0].srcSubpass=VK_SUBPASS_EXTERNAL;dependencies[0].dstSubpass=0;
    dependencies[0].srcStageMask=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;dependencies[0].dstStageMask=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].srcAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    dependencies[0].dstAccessMask=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass=0;dependencies[1].dstSubpass=VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;dependencies[1].dstStageMask=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    dependencies[1].srcAccessMask=dependencies[0].dstAccessMask;dependencies[1].dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};info.attachmentCount=std::uint32_t(formats.size());info.pAttachments=attachments.data();
    info.subpassCount=1;info.pSubpasses=&subpass;info.dependencyCount=2;info.pDependencies=dependencies.data();
    VkRenderPass result{};checked(vkCreateRenderPass(device,&info,nullptr,&result),"Creating water colour pass");return result;
}
struct ScreenPipeline {
    VkShaderModule vertex{},fragment{};VkPipelineLayout layout{};VkRenderPass pass{};
    std::uint32_t attachments{1};bool additive{};
};
VkPipeline screen_pipeline(VkDevice device,VkPipelineCache cache,const ScreenPipeline& s) {
    std::array<VkPipelineShaderStageCreateInfo,2> stages{};
    for(auto& stage:stages){stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;stage.pName="main";}
    stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT;stages[0].module=s.vertex;
    stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;stages[1].module=s.fragment;
    VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};assembly.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};viewport.viewportCount=viewport.scissorCount=1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};raster.polygonMode=VK_POLYGON_MODE_FILL;
    raster.cullMode=VK_CULL_MODE_NONE;raster.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;raster.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};multisample.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    std::array<VkPipelineColorBlendAttachmentState,2> blends{};
    for(auto& blend:blends) {
        blend.colorWriteMask=15;blend.blendEnable=s.additive;
        blend.srcColorBlendFactor=blend.dstColorBlendFactor=blend.srcAlphaBlendFactor=blend.dstAlphaBlendFactor=VK_BLEND_FACTOR_ONE;
        blend.colorBlendOp=blend.alphaBlendOp=VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo color{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};color.attachmentCount=s.attachments;color.pAttachments=blends.data();
    const VkDynamicState dynamic_states[]{VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};dynamic.dynamicStateCount=2;dynamic.pDynamicStates=dynamic_states;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};info.stageCount=2;info.pStages=stages.data();
    info.pVertexInputState=&vertex;info.pInputAssemblyState=&assembly;info.pViewportState=&viewport;info.pRasterizationState=&raster;
    info.pMultisampleState=&multisample;info.pDepthStencilState=&depth;info.pColorBlendState=&color;info.pDynamicState=&dynamic;
    info.layout=s.layout;info.renderPass=s.pass;
    VkPipeline result{};checked(vkCreateGraphicsPipelines(device,cache,1,&info,nullptr,&result),"Creating water screen pipeline");return result;
}
void full_viewport(VkCommandBuffer command,VkExtent2D extent) {
    const VkViewport value{0,float(extent.height),float(extent.width),-float(extent.height),0,1};const VkRect2D scissor{{0,0},extent};
    vkCmdSetViewport(command,0,1,&value);vkCmdSetScissor(command,0,1,&scissor);
}
} // namespace

struct VulkanRenderer::State::Water {
    // Raster lifetime.
    VkShaderModule copy{},copy_msaa{},caustics_vertex{},caustics_fragment{},field_compute{},noise_fragment{};
    VkDescriptorSetLayout copy_descriptors{},field_descriptors{};
    VkPipelineLayout copy_layout{},caustics_layout{},field_layout{};
    VkDescriptorPool pool{};std::array<VkDescriptorSet,4> field_sets{}; // per frame slot: main field, detail field
    VkPipeline field_pipeline{},caustics_pipeline{},noise_pipeline{};
    VkRenderPass caustics_pass{},noise_pass{};VkFramebuffer caustics_framebuffer{},noise_framebuffer{};VkImageView caustics_base{},noise_base{};
    VkSampler linear{},nearest{},tile{},noise_sampler{};
    Image caustics,field,noise;Buffer state,work,mask;
    Image detail_field;Buffer detail_state,detail_work,detail_mask; // water_field::detail_*: the fine ripples
    bool field_ready{};int debug_view{};
    // Target lifetime.
    Image copy_color,copy_depth;VkRenderPass copy_pass{},scene_store{},scene_resume{};
    VkFramebuffer copy_framebuffer{};VkPipeline copy_pipeline{};VkImageView scene_depth{};
    // Level lifetime.
    std::uint64_t generation{std::numeric_limits<std::uint64_t>::max()};std::size_t world_count{std::numeric_limits<std::size_t>::max()};
    std::vector<std::int8_t> material_slot;
    std::array<WaterKind,body_limit> kinds{};
    std::vector<water_field::Sheet> surfaces;
    unsigned bodies{};GpuWater gpu;
    // Frame.
    std::vector<std::uint32_t> surfaces_deferred,above_deferred,late_deferred;
    bool expected{};
    float highest_surface{}; // the highest visible water this frame; the camera is above it when above_ready
    bool above_ready{};
    bool caustics_wanted{}; // a visible flowing body: still water's bed light comes from the wave field alone, the sea's from none
    water_field::Stepper stepper;std::optional<water_field::Frame> step;
    double caustics_time{-1.0e9};
    int slot(std::uint32_t material) const noexcept { return material<material_slot.size()?material_slot[material]:-1; }
};

void VulkanRenderer::State::initialize_water() {
    destroy_water();
    water=new Water;auto& w=*water;
    try {
        auto module=[&](auto& words){VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};info.codeSize=words.size()*sizeof(std::uint32_t);info.pCode=words.data();
            VkShaderModule result{};checked(vkCreateShaderModule(device,&info,nullptr,&result),"Create water shader");return result;};
        water_fragment=module(vk_shaders::water_fragment_spv);
        if(rt_enabled)water_ray_fragment=module(vk_shaders::water_ray_fragment_spv);
        w.copy=module(vk_shaders::water_copy_fragment_spv);w.copy_msaa=module(vk_shaders::water_copy_msaa_fragment_spv);
        w.caustics_vertex=module(vk_shaders::water_caustics_vertex_spv);w.caustics_fragment=module(vk_shaders::water_caustics_fragment_spv);
        w.field_compute=module(vk_shaders::water_field_compute_spv);w.noise_fragment=module(vk_shaders::water_noise_fragment_spv);
        if(const char* view=std::getenv("PUSU_WATER_DEBUG"))w.debug_view=std::atoi(view);
        auto layout=[&](std::span<const VkDescriptorSetLayoutBinding> bindings,const char* name) {
            VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            info.bindingCount=std::uint32_t(bindings.size());info.pBindings=bindings.data();
            VkDescriptorSetLayout result{};checked(vkCreateDescriptorSetLayout(device,&info,nullptr,&result),name);return result;
        };
        // Set 1 of the material layout: frame block, scene colour, scene depth, wave field, caustic tile, noise tile,
        // detail field.
        std::array<VkDescriptorSetLayoutBinding,7> draw{};
        for(std::uint32_t i=0;i<draw.size();++i){draw[i].binding=i;draw[i].descriptorCount=1;draw[i].stageFlags=VK_SHADER_STAGE_FRAGMENT_BIT;
            draw[i].descriptorType=i?VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;}
        water_descriptors=layout(draw,"Create water draw descriptors");
        std::array<VkDescriptorSetLayoutBinding,2> copy{};
        for(std::uint32_t i=0;i<copy.size();++i){copy[i].binding=i;copy[i].descriptorCount=1;copy[i].stageFlags=VK_SHADER_STAGE_FRAGMENT_BIT;
            copy[i].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;}
        w.copy_descriptors=layout(copy,"Create water copy descriptors");
        std::array<VkDescriptorSetLayoutBinding,7> field{};
        for(std::uint32_t i=0;i<field.size();++i){field[i].binding=i;field[i].descriptorCount=1;field[i].stageFlags=VK_SHADER_STAGE_COMPUTE_BIT;
            field[i].descriptorType=i==4?VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;}
        w.field_descriptors=layout(field,"Create water field descriptors");
        auto pipeline_layout=[&](const VkDescriptorSetLayout* set,VkShaderStageFlags stages,std::uint32_t push_size,const char* name) {
            const VkPushConstantRange push{stages,0,push_size};
            VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            info.setLayoutCount=set?1:0;info.pSetLayouts=set;info.pushConstantRangeCount=1;info.pPushConstantRanges=&push;
            VkPipelineLayout result{};checked(vkCreatePipelineLayout(device,&info,nullptr,&result),name);return result;
        };
        w.copy_layout=pipeline_layout(&w.copy_descriptors,VK_SHADER_STAGE_FRAGMENT_BIT,sizeof(float),"Create water copy layout");
        w.caustics_layout=pipeline_layout(nullptr,VK_SHADER_STAGE_VERTEX_BIT,sizeof(float),"Create water caustics layout");
        w.field_layout=pipeline_layout(&w.field_descriptors,VK_SHADER_STAGE_COMPUTE_BIT,sizeof(water_field::Push),"Create water field layout");
        const std::array<VkDescriptorPoolSize,2> sizes{{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,24},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,4}}};
        VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};pool.maxSets=4;pool.poolSizeCount=2;pool.pPoolSizes=sizes.data();
        checked(vkCreateDescriptorPool(device,&pool,nullptr,&w.pool),"Create water field pool");
        const std::array<VkDescriptorSetLayout,4> layouts{w.field_descriptors,w.field_descriptors,w.field_descriptors,w.field_descriptors};
        VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};allocation.descriptorPool=w.pool;
        allocation.descriptorSetCount=4;allocation.pSetLayouts=layouts.data();
        checked(vkAllocateDescriptorSets(device,&allocation,w.field_sets.data()),"Allocate water field sets");
        VkComputePipelineCreateInfo compute{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        compute.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;compute.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;
        compute.stage.module=w.field_compute;compute.stage.pName="main";compute.layout=w.field_layout;
        checked(vkCreateComputePipelines(device,pipeline_cache.handle,1,&compute,nullptr,&w.field_pipeline),"Create water field pipeline");
        VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};sampler.magFilter=sampler.minFilter=VK_FILTER_LINEAR;
        sampler.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;sampler.addressModeU=sampler.addressModeV=sampler.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        checked(vkCreateSampler(device,&sampler,nullptr,&w.linear),"Create water sampler");
        sampler.magFilter=sampler.minFilter=VK_FILTER_NEAREST;
        checked(vkCreateSampler(device,&sampler,nullptr,&w.nearest),"Create water depth sampler");
        sampler.magFilter=sampler.minFilter=VK_FILTER_LINEAR;sampler.mipmapMode=VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sampler.addressModeU=sampler.addressModeV=sampler.addressModeW=VK_SAMPLER_ADDRESS_MODE_REPEAT;sampler.maxLod=float(caustic_levels-1);
        checked(vkCreateSampler(device,&sampler,nullptr,&w.tile),"Create water caustic sampler");
        sampler.maxLod=float(noise_levels-1);
        checked(vkCreateSampler(device,&sampler,nullptr,&w.noise_sampler),"Create water noise sampler");
        // The caustic tile: one channel, a short mip chain made by blits.
        w.caustics=create_image({caustic_size,caustic_size},VK_FORMAT_R16_SFLOAT,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_SAMPLE_COUNT_1_BIT,1,caustic_levels);
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};view.image=w.caustics.handle;view.viewType=VK_IMAGE_VIEW_TYPE_2D;
        view.format=VK_FORMAT_R16_SFLOAT;view.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
        checked(vkCreateImageView(device,&view,nullptr,&w.caustics_base),"Create water caustic view");
        const VkFormat tile_format=VK_FORMAT_R16_SFLOAT;
        w.caustics_pass=color_pass(device,std::span(&tile_format,1),true);
        VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};framebuffer.renderPass=w.caustics_pass;
        framebuffer.attachmentCount=1;framebuffer.pAttachments=&w.caustics_base;framebuffer.width=framebuffer.height=caustic_size;framebuffer.layers=1;
        checked(vkCreateFramebuffer(device,&framebuffer,nullptr,&w.caustics_framebuffer),"Create water caustic framebuffer");
        w.caustics_pipeline=screen_pipeline(device,pipeline_cache.handle,{w.caustics_vertex,w.caustics_fragment,w.caustics_layout,w.caustics_pass,1,true});
        // The noise tile: drawn on the first water frame, then only sampled.
        w.noise=create_image({noise_size,noise_size},VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_SAMPLE_COUNT_1_BIT,1,noise_levels);
        view.image=w.noise.handle;view.format=VK_FORMAT_R16G16B16A16_SFLOAT;
        checked(vkCreateImageView(device,&view,nullptr,&w.noise_base),"Create water noise view");
        const VkFormat noise_format=VK_FORMAT_R16G16B16A16_SFLOAT;
        w.noise_pass=color_pass(device,std::span(&noise_format,1),false);
        framebuffer.renderPass=w.noise_pass;framebuffer.pAttachments=&w.noise_base;framebuffer.width=framebuffer.height=noise_size;
        checked(vkCreateFramebuffer(device,&framebuffer,nullptr,&w.noise_framebuffer),"Create water noise framebuffer");
        w.noise_pipeline=screen_pipeline(device,pipeline_cache.handle,{shaders.fullscreen_vertex,w.noise_fragment,w.copy_layout,w.noise_pass,1,false});
        // The wave field: its image for the surface shader, height/velocity state and the transform work area.
        w.field=create_image({std::uint32_t(water_field::cells),std::uint32_t(water_field::cells)},VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
        w.state=create_buffer(field_cells*16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        w.work=create_buffer(field_cells*8,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        w.mask=create_buffer(field_cells*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        w.detail_field=create_image({std::uint32_t(water_field::cells),std::uint32_t(water_field::cells)},VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
        w.detail_state=create_buffer(field_cells*16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        w.detail_work=create_buffer(field_cells*8,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        w.detail_mask=create_buffer(field_cells*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        // A resource rebuild keeps the targets; give them back their water companions.
        create_water_targets();
    } catch(...) {destroy_water();throw;}
}
void VulkanRenderer::State::destroy_water() noexcept {
    destroy_water_targets();
    water_scene_pass={};
    if(!water)return;
    auto& w=*water;
    if(device) {
        for(auto* module:{&water_fragment,&water_ray_fragment,&w.copy,&w.copy_msaa,&w.caustics_vertex,&w.caustics_fragment,&w.field_compute,&w.noise_fragment})
            if(*module){vkDestroyShaderModule(device,*module,nullptr);*module={};}
        for(auto* pipeline:{&w.field_pipeline,&w.caustics_pipeline,&w.noise_pipeline})if(*pipeline)vkDestroyPipeline(device,*pipeline,nullptr);
        for(auto* framebuffer:{&w.caustics_framebuffer,&w.noise_framebuffer})if(*framebuffer)vkDestroyFramebuffer(device,*framebuffer,nullptr);
        for(auto* pass:{&w.caustics_pass,&w.noise_pass})if(*pass)vkDestroyRenderPass(device,*pass,nullptr);
        for(auto* view:{&w.caustics_base,&w.noise_base})if(*view)vkDestroyImageView(device,*view,nullptr);
        destroy_image(w.caustics);destroy_image(w.field);destroy_image(w.noise);destroy_buffer(w.state);destroy_buffer(w.work);destroy_buffer(w.mask);
        destroy_image(w.detail_field);destroy_buffer(w.detail_state);destroy_buffer(w.detail_work);destroy_buffer(w.detail_mask);
        for(auto* sampler:{&w.linear,&w.nearest,&w.tile,&w.noise_sampler})if(*sampler)vkDestroySampler(device,*sampler,nullptr);
        if(w.pool)vkDestroyDescriptorPool(device,w.pool,nullptr);
        for(auto* layout:{&w.copy_layout,&w.caustics_layout,&w.field_layout})if(*layout)vkDestroyPipelineLayout(device,*layout,nullptr);
        for(auto* layout:{&water_descriptors,&w.copy_descriptors,&w.field_descriptors})if(*layout){vkDestroyDescriptorSetLayout(device,*layout,nullptr);*layout={};}
    }
    delete water;water=nullptr;
}
void VulkanRenderer::State::create_water_targets() {
    destroy_water_targets();
    if(!water||!scene_target.framebuffer||!scene_target.depth.handle)return;
    auto& w=*water;const auto size=scene_target.extent;
    w.copy_color=create_image(size,scene_target.color.format,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
    w.copy_depth=create_image(size,VK_FORMAT_R32_SFLOAT,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT);
    const std::array formats{scene_target.color.format,VK_FORMAT_R32_SFLOAT};
    w.copy_pass=color_pass(device,formats,false);
    const std::array views{w.copy_color.view,w.copy_depth.view};
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};framebuffer.renderPass=w.copy_pass;
    framebuffer.attachmentCount=2;framebuffer.pAttachments=views.data();framebuffer.width=size.width;framebuffer.height=size.height;framebuffer.layers=1;
    checked(vkCreateFramebuffer(device,&framebuffer,nullptr,&w.copy_framebuffer),"Create water copy framebuffer");
    const bool msaa=scene_target.samples!=VK_SAMPLE_COUNT_1_BIT;
    w.copy_pipeline=screen_pipeline(device,pipeline_cache.handle,{shaders.fullscreen_vertex,msaa?w.copy_msaa:w.copy,w.copy_layout,w.copy_pass,2,false});
    w.scene_store=scene_pass(device,scene_target.color.format,depth_format,scene_target.samples,false);
    w.scene_resume=scene_pass(device,scene_target.color.format,depth_format,scene_target.samples,true);
    // Sampling needs the depth aspect alone; the attachment view may also carry stencil.
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};view.image=scene_target.depth.handle;view.viewType=VK_IMAGE_VIEW_TYPE_2D;
    view.format=depth_format;view.subresourceRange={VK_IMAGE_ASPECT_DEPTH_BIT,0,1,0,1};
    checked(vkCreateImageView(device,&view,nullptr,&w.scene_depth),"Create water depth view");
}
void VulkanRenderer::State::destroy_water_targets() noexcept {
    water_scene_pass={};
    if(!water||!device)return;
    auto& w=*water;
    if(w.copy_pipeline)vkDestroyPipeline(device,w.copy_pipeline,nullptr);
    if(w.copy_framebuffer)vkDestroyFramebuffer(device,w.copy_framebuffer,nullptr);
    for(auto* pass:{&w.copy_pass,&w.scene_store,&w.scene_resume})if(*pass){vkDestroyRenderPass(device,*pass,nullptr);*pass={};}
    if(w.scene_depth)vkDestroyImageView(device,w.scene_depth,nullptr);
    destroy_image(w.copy_color);destroy_image(w.copy_depth);
    w.copy_pipeline={};w.copy_framebuffer={};w.scene_depth={};
}
bool VulkanRenderer::State::water_instance(std::uint32_t instance_id) const noexcept {
    if(!water||!settings.water_quality||instance_id>=prepared_instances.size())return false;
    const auto& i=prepared_instances[instance_id];
    return i.world&&water->slot(i.material)>=0;
}
void VulkanRenderer::State::prepare_water(const RenderScene& scene) {
    water_scene_pass={};
    if(!water)return;
    auto& w=*water;
    w.surfaces_deferred.clear();w.above_deferred.clear();w.late_deferred.clear();w.expected=false;w.above_ready=false;w.step.reset();
    if(!settings.water_quality||!scene.level||!level||capture_mode!=CaptureMode::ordinary||!w.copy_framebuffer){w.stepper.reset();return;}
    if(w.generation!=generation||w.world_count!=world_geometry.size()) {
        // Per level: which admitted materials are water, one body per material with its drift and baked light,
        // and every horizontal liquid surface the wave field may ride on.
        w.generation=generation;w.world_count=world_geometry.size();
        w.material_slot.assign(pass_materials.size(),-1);w.surfaces.clear();w.bodies=0;w.gpu={};w.stepper.reset();w.field_ready=false;
        std::array<Bounds,body_limit> bounds{};std::array<WaterLook,body_limit> looks{};
        std::vector<std::int8_t> seen(pass_materials.size(),0);
        for(const auto id:world_geometry) {
            const auto& g=geometry[id];
            if(g.material>=pass_materials.size()||g.final_pose.empty())continue;
            if(!seen[g.material]) {
                seen[g.material]=1;
                const auto& m=pass_materials[g.material];
                const auto look=water_look(m.name,m.passes);
                if(look.kind!=WaterKind::none&&w.bodies<body_limit) {
                    const auto slot=w.bodies++;
                    w.material_slot[g.material]=std::int8_t(slot);looks[slot]=look;bounds[slot]=g.bounds;w.kinds[slot]=look.kind;
                    // The authored scroll is in texture units: carry it to the world through this surface's mapping.
                    Vec3 drift{};
                    const auto& pose=g.rest_pose.empty()?g.final_pose:g.rest_pose;
                    const auto index=[&](std::size_t k){return g.index_type==VK_INDEX_TYPE_UINT16?std::uint32_t(g.indices16.at(k)):g.indices32.at(k);};
                    const auto count=g.index_type==VK_INDEX_TYPE_UINT16?g.indices16.size():g.indices32.size();
                    for(std::size_t k=0;k+2<count&&(look.scroll.x!=0||look.scroll.y!=0);k+=g.primitive==Primitive::triangle_strip?1:3) {
                        const auto &a=pose.at(index(k)),&b=pose.at(index(k+1)),&c=pose.at(index(k+2));
                        const Vec2 d1{b.uv.x-a.uv.x,b.uv.y-a.uv.y},d2{c.uv.x-a.uv.x,c.uv.y-a.uv.y};
                        const float det=d1.x*d2.y-d2.x*d1.y;
                        if(std::abs(det)<1.0e-9f)continue;
                        const Vec3 e1=b.position-a.position,e2=c.position-a.position;
                        const Vec3 du=(e1*d2.y-e2*d1.y)/det,dv=(e2*d1.x-e1*d2.x)/det;
                        drift=du*look.scroll.x+dv*look.scroll.y;
                        break;
                    }
                    auto& body=w.gpu.bodies[slot];
                    body.flow={drift.x,drift.y,float(look.kind),look.ripple};
                    body.shape={look.swell,0,1,1};
                }
            }
            const int slot=w.slot(g.material);
            if(slot<0)continue;
            auto& all=bounds[slot];
            all.minimum={std::min(all.minimum.x,g.bounds.minimum.x),std::min(all.minimum.y,g.bounds.minimum.y),std::min(all.minimum.z,g.bounds.minimum.z)};
            all.maximum={std::max(all.maximum.x,g.bounds.maximum.x),std::max(all.maximum.y,g.bounds.maximum.y),std::max(all.maximum.z,g.bounds.maximum.z)};
            // Authored wave deformation heaves a level surface by a few units at most; anything taller is a slope.
            if(g.bounds.maximum.z-g.bounds.minimum.z<=8.0f)w.surfaces.push_back({g.bounds});
            if(w.debug_view>=8)std::fprintf(stderr,"Water geometry %u slot %d %s bounds %.0f %.0f %.0f .. %.0f %.0f %.0f\n",id,slot,
                                            g.bounds.maximum.z-g.bounds.minimum.z<=8.0f?"sheet":"slope",g.bounds.minimum.x,g.bounds.minimum.y,
                                            g.bounds.minimum.z,g.bounds.maximum.x,g.bounds.maximum.y,g.bounds.maximum.z);
        }
        for(unsigned slot=0;slot<w.bodies;++slot) {
            // Baked light over the body: a small lattice of light-grid samples a little above the surface.
            auto& body=w.gpu.bodies[slot];const auto& b=bounds[slot];
            if(w.debug_view)std::fprintf(stderr,"Water body %u kind %d bounds %.0f %.0f %.0f .. %.0f %.0f %.0f\n",slot,int(looks[slot].kind),
                                         b.minimum.x,b.minimum.y,b.minimum.z,b.maximum.x,b.maximum.y,b.maximum.z);
            const float sx=std::max(b.maximum.x-b.minimum.x,1.0f),sy=std::max(b.maximum.y-b.minimum.y,1.0f);
            unsigned nx=unsigned(std::clamp(std::lround(std::sqrt(float(lattice_samples)*sx/sy)),1l,long(lattice_samples)));
            unsigned ny=std::max(1u,lattice_samples/nx);
            body.shape[1]=b.maximum.z;body.shape[2]=float(nx);body.shape[3]=float(ny);
            body.lattice={b.minimum.x,b.minimum.y,1.0f/sx,1.0f/sy};body.extra[0]=float(slot*lattice_samples);
            for(unsigned y=0;y<ny;++y)for(unsigned x=0;x<nx;++x) {
                const Vec3 point{b.minimum.x+sx*(nx>1?float(x)/float(nx-1):0.5f),b.minimum.y+sy*(ny>1?float(y)/float(ny-1):0.5f),b.maximum.z+20.0f};
                const auto light=grid_sample(level->light_grid,level->bounds.minimum,point);
                const std::array<float,3> directed{srgb_linear(light.directed.x*4/255),srgb_linear(light.directed.y*4/255),srgb_linear(light.directed.z*4/255)};
                const std::array<float,3> ambient{srgb_linear(light.ambient.x*4/255),srgb_linear(light.ambient.y*4/255),srgb_linear(light.ambient.z*4/255)};
                const auto luminance=[](const std::array<float,3>& c){return 0.2126f*c[0]+0.7152f*c[1]+0.0722f*c[2];};
                const auto at=2*(slot*lattice_samples+y*nx+x);
                // Without a grid every sample is unlit: no glint and no caustics from baked light.
                const float strength=level->light_grid.samples.empty()?0.0f:luminance(directed);
                w.gpu.lights[at]={light.direction.x*strength,light.direction.y*strength,light.direction.z*strength,strength};
                w.gpu.lights[at+1]={directed[0],directed[1],directed[2],level->light_grid.samples.empty()?1.0f:luminance(ambient)};
            }
        }
    }
    if(!w.bodies)return;
    w.highest_surface=-std::numeric_limits<float>::infinity();
    w.caustics_wanted=false;
    for(const auto& i:prepared_instances)if(i.world&&i.visible&&w.slot(i.material)>=0) {
        w.expected=true;w.highest_surface=std::max(w.highest_surface,geometry[i.geometry].bounds.maximum.z);
        w.caustics_wanted|=w.kinds[w.slot(i.material)]==WaterKind::flowing;
    }
    // A view without water costs nothing: no split, no copy, no field step.
    if(!w.expected){w.stepper.skip(scene.water_events);return;}
    // frame0's third column is the camera's backward axis.
    const Vec2 look{-scene.camera.frame0[8],-scene.camera.frame0[9]};
    w.step=w.stepper.frame(scene.time_seconds,scene.camera.position,w.surfaces,scene.water_events,scene.water_waders,look);
    if(w.debug_view>=8)std::fprintf(stderr,"Water field t %.3f %s reset %d shift %d %d rest %.1f kicks %zu bodies %zu sheets %zu\n",
                                    scene.time_seconds,w.step?"run":"rest",w.step?w.step->push.cfg[3]:0,w.step?w.step->push.cfg[1]:0,
                                    w.step?w.step->push.cfg[2]:0,w.stepper.rest_z(),w.step?w.step->kicks.size():0,
                                    w.step?w.step->bodies.size():0,w.step?w.step->sheets.size():0);
    w.above_ready=scene.camera.position.z>w.highest_surface;
    // Keep depth when the first half of the scene pass ends; the pipelines stay compatible.
    if(w.expected)water_scene_pass=w.scene_store;
}
void VulkanRenderer::State::record_water_field(VkCommandBuffer command) {
    if(!water||!water->step||active_target)return;
    auto& w=*water;
    std::array<water_field::Push,2> push{w.step->push,w.step->detail};
    // A paused clock with nothing new holds the fields as they are.
    if(push[0].par[0]<=0&&!(push[0].cfg[3]&1)&&w.step->kicks.empty()&&w.step->detail_kicks.empty()&&w.field_ready)return;
    auto bodies=std::make_unique<BodyBuffer>();auto sheets=std::make_unique<SheetBuffer>();
    sheets->count=std::uint32_t(w.step->sheets.size());std::copy(w.step->sheets.begin(),w.step->sheets.end(),sheets->sheets);
    bodies->count=std::uint32_t(w.step->bodies.size());std::copy(w.step->bodies.begin(),w.step->bodies.end(),bodies->bodies);
    const auto body_range=upload_bytes(std::as_bytes(std::span(bodies.get(),1)),16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    const auto sheet_range=upload_bytes(std::as_bytes(std::span(sheets.get(),1)),16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    // The main field and the detail field: same passes, same bodies and sheets, their own kicks, state and image.
    const std::array<std::span<const water_field::Kick>,2> kick_lists{w.step->kicks,w.step->detail_kicks};
    const std::array<Buffer*,2> states{&w.state,&w.detail_state},works{&w.work,&w.detail_work},masks{&w.mask,&w.detail_mask};
    const std::array<Image*,2> images_out{&w.field,&w.detail_field};
    std::array<VkDescriptorSet,2> sets{};
    for(int f=0;f<2;++f) {
        auto kicks=std::make_unique<KickBuffer>();
        kicks->count=std::uint32_t(kick_lists[f].size());std::copy(kick_lists[f].begin(),kick_lists[f].end(),kicks->kicks);
        const auto kick_range=upload_bytes(std::as_bytes(std::span(kicks.get(),1)),16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        sets[f]=w.field_sets[2*frame_index+f];
        const std::array<VkDescriptorBufferInfo,6> buffers{{{states[f]->handle,0,VK_WHOLE_SIZE},{works[f]->handle,0,VK_WHOLE_SIZE},
            {kick_range.buffer,kick_range.offset,kick_range.size},{body_range.buffer,body_range.offset,body_range.size},
            {sheet_range.buffer,sheet_range.offset,sheet_range.size},{masks[f]->handle,0,VK_WHOLE_SIZE}}};
        const VkDescriptorImageInfo image{{},images_out[f]->view,VK_IMAGE_LAYOUT_GENERAL};
        std::array<VkWriteDescriptorSet,7> writes{};
        for(std::uint32_t i=0;i<writes.size();++i) {
            auto& write=writes[i];write.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;write.dstSet=sets[f];write.dstBinding=i;write.descriptorCount=1;
            if(i!=4){write.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;write.pBufferInfo=&buffers[i<4?i:i-1];}
            else{write.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;write.pImageInfo=&image;}
        }
        vkUpdateDescriptorSets(device,std::uint32_t(writes.size()),writes.data(),0,nullptr);
        transition_image(command,*images_out[f],VK_IMAGE_LAYOUT_GENERAL,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT);
    }
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,w.field_pipeline);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
    // The first pass also follows the previous frame's writes and this frame's uploads.
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    barrier.srcAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
    for(int pass=0;pass<7;++pass) {
        // The two fields share nothing written: one barrier per pass covers both, and their dispatches can overlap.
        for(int f=0;f<2;++f) {
            push[f].cfg[0]=pass;
            vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,w.field_layout,0,1,&sets[f],0,nullptr);
            vkCmdPushConstants(command,w.field_layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(push[f]),&push[f]);
            vkCmdDispatch(command,field_groups(pass),1,1);
        }
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    }
    for(auto* image:images_out)
        transition_image(command,*image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
    w.field_ready=true;
}
bool VulkanRenderer::State::defer_water(std::uint32_t instance_id) {
    if(!water||!water->expected||active_target!=&scene_target||capture_mode!=CaptureMode::ordinary)return false;
    const auto& i=prepared_instances[instance_id];
    if(i.world) {
        if(water->slot(i.material)>=0) {
            water->surfaces_deferred.push_back(instance_id);
            return true;
        }
        // A blended surface that writes no depth would be covered by the water drawn after it. Wholly above every
        // visible water, with the camera above too, it can only lie in front of the water: draw it after. Anything
        // reaching lower stays in place, so the water refracts it.
        const auto& g=geometry[i.geometry];
        if(!water->above_ready||!i.pass_count||g.sky||g.bounds.minimum.z<water->highest_surface)return false;
        const auto& first=gpu_passes[i.first_pass];
        if(!(first.modes[2]&32u)||(first.blend[2]&2u))return false;
        water->above_deferred.push_back(instance_id);
        return true;
    }
    // Particles keep their place after the world and the characters, now also after the water.
    if(!i.particle)return false;
    water->late_deferred.push_back(instance_id);
    return true;
}
void VulkanRenderer::State::record_water(VkCommandBuffer command) {
    if(!water||active_target!=&scene_target||capture_mode!=CaptureMode::ordinary)return;
    auto& w=*water;
    if(!w.surfaces_deferred.empty()) {
        constexpr auto all=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        constexpr auto colors=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto any=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        constexpr auto color_access=VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        end_target(command,scene_target);
        auto& scene_color=scene_target.samples==VK_SAMPLE_COUNT_1_BIT?scene_target.color:scene_target.resolve;
        auto& frame=frames[frame_index];
        auto allocate=[&](VkDescriptorSetLayout layout) {
            VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};allocation.descriptorPool=frame.descriptors;
            allocation.descriptorSetCount=1;allocation.pSetLayouts=&layout;VkDescriptorSet set{};
            checked(vkAllocateDescriptorSets(device,&allocation,&set),"Allocate water descriptors");return set;
        };
        // A tile drawn into its base level, then its mips by blits, ready for the fragment shader.
        auto draw_tile=[&](Image& image,VkRenderPass pass,VkFramebuffer framebuffer,std::uint32_t size,std::uint32_t levels,auto&& record) {
            transition_image(command,image,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,all,any,colors,color_access);
            VkClearValue clear{};
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};begin.renderPass=pass;begin.framebuffer=framebuffer;
            begin.renderArea={{0,0},{size,size}};begin.clearValueCount=1;begin.pClearValues=&clear;
            vkCmdBeginRenderPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
            const VkViewport viewport{0,0,float(size),float(size),0,1};
            vkCmdSetViewport(command,0,1,&viewport);vkCmdSetScissor(command,0,1,&begin.renderArea);
            record();
            vkCmdEndRenderPass(command);
            auto level_barrier=[&](std::uint32_t mip,VkImageLayout from,VkImageLayout to,VkPipelineStageFlags source_stage,VkAccessFlags source,
                                   VkPipelineStageFlags destination_stage,VkAccessFlags destination) {
                VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};barrier.oldLayout=from;barrier.newLayout=to;
                barrier.srcAccessMask=source;barrier.dstAccessMask=destination;barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                barrier.image=image.handle;barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,mip,1,0,1};
                vkCmdPipelineBarrier(command,source_stage,destination_stage,0,0,nullptr,0,nullptr,1,&barrier);
            };
            constexpr auto transfer=VK_PIPELINE_STAGE_TRANSFER_BIT;constexpr auto fragment=VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            for(std::uint32_t mip=1;mip<levels;++mip) {
                level_barrier(mip-1,mip==1?VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              mip==1?colors:transfer,mip==1?VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT:VK_ACCESS_TRANSFER_WRITE_BIT,transfer,VK_ACCESS_TRANSFER_READ_BIT);
                level_barrier(mip,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,all,any,transfer,VK_ACCESS_TRANSFER_WRITE_BIT);
                VkImageBlit blit{};blit.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,mip-1,0,1};blit.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,mip,0,1};
                blit.srcOffsets[1]={std::int32_t(size>>(mip-1)),std::int32_t(size>>(mip-1)),1};
                blit.dstOffsets[1]={std::int32_t(size>>mip),std::int32_t(size>>mip),1};
                vkCmdBlitImage(command,image.handle,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,image.handle,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_LINEAR);
                level_barrier(mip-1,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,transfer,VK_ACCESS_TRANSFER_READ_BIT,fragment,VK_ACCESS_SHADER_READ_BIT);
            }
            level_barrier(levels-1,levels==1?VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                          levels==1?colors:transfer,levels==1?VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT:VK_ACCESS_TRANSFER_WRITE_BIT,fragment,VK_ACCESS_SHADER_READ_BIT);
            image.layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        };
        if((w.caustics_wanted&&std::abs(seconds-w.caustics_time)>=1.0/60)||w.caustics.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            // The caustic tile: forward-mapped light, then its mips. The pattern drifts slowly, so sixty updates a
            // second of scene time are enough at any frame rate; a paused scene keeps its tile.
            w.caustics_time=seconds;
            draw_tile(w.caustics,w.caustics_pass,w.caustics_framebuffer,caustic_size,caustic_levels,[&] {
                vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,w.caustics_pipeline);
                // The waves never repeat exactly; wrap the clock where single precision would start to coarsen them.
                const float time=float(std::fmod(seconds,2048.0));
                vkCmdPushConstants(command,w.caustics_layout,VK_SHADER_STAGE_VERTEX_BIT,0,sizeof(time),&time);
                vkCmdDraw(command,caustic_vertices,1,0,0);
            });
        }
        if(w.noise.layout!=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
            draw_tile(w.noise,w.noise_pass,w.noise_framebuffer,noise_size,noise_levels,[&] {
                vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,w.noise_pipeline);
                const float size=float(noise_size);
                vkCmdPushConstants(command,w.copy_layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(size),&size);
                vkCmdDraw(command,3,1,0,0);
            });
        // Copy the scene behind the water: resolved colour as it is, depth as view depth in world units.
        transition_image(command,scene_target.depth,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,tests,VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
        for(auto* image:{&w.copy_color,&w.copy_depth})transition_image(command,*image,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,all,any,colors,color_access);
        {
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};begin.renderPass=w.copy_pass;begin.framebuffer=w.copy_framebuffer;
            begin.renderArea={{0,0},scene_target.extent};
            vkCmdBeginRenderPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);
            full_viewport(command,scene_target.extent);
            const auto set=allocate(w.copy_descriptors);
            const VkDescriptorImageInfo infos[]{{w.nearest,scene_color.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                {w.nearest,w.scene_depth,VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL}};
            std::array<VkWriteDescriptorSet,2> writes{};
            for(std::uint32_t i=0;i<writes.size();++i){auto& write=writes[i];write.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;write.dstSet=set;write.dstBinding=i;
                write.descriptorCount=1;write.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;write.pImageInfo=&infos[i];}
            vkUpdateDescriptorSets(device,std::uint32_t(writes.size()),writes.data(),0,nullptr);
            vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,w.copy_pipeline);
            vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_GRAPHICS,w.copy_layout,0,1,&set,0,nullptr);
            const float near_plane=camera.near_plane;
            vkCmdPushConstants(command,w.copy_layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(near_plane),&near_plane);
            vkCmdDraw(command,3,1,0,0);
            vkCmdEndRenderPass(command);
        }
        for(auto* image:{&w.copy_color,&w.copy_depth})transition_image(command,*image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,colors,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
        // Resume the scene pass on what the first half drew.
        transition_image(command,scene_target.color,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,all,any,colors,color_access);
        if(scene_target.resolve.handle)transition_image(command,scene_target.resolve,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,all,any,colors,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        transition_image(command,scene_target.depth,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,all,any,tests,
                         VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};begin.renderPass=w.scene_resume;begin.framebuffer=scene_target.framebuffer;
        begin.renderArea={{0,0},scene_target.extent};
        vkCmdBeginRenderPass(command,&begin,VK_SUBPASS_CONTENTS_INLINE);active_target=&scene_target;full_viewport(command,scene_target.extent);

        // This frame's block: the view rays that turn a pixel and a view depth back into a world point.
        auto* gpu=&w.gpu;
        const auto unproject=inverse(gpu_frame.view_projection);
        const auto point=[&](float x,float y) {
            // A point one unit of view depth away: clip w = 1, and z from the scene projection's (w - 2 near).
            const std::array<float,4> clip{x,y,1.0f-2.0f*camera.near_plane,1.0f};
            std::array<float,4> world{};
            for(unsigned row=0;row<4;++row)for(unsigned col=0;col<4;++col)world[row]+=unproject[col*4+row]*clip[col];
            return Vec3{world[0]/world[3],world[1]/world[3],world[2]/world[3]};
        };
        const Vec3 centre=point(0,0),right=point(1,0)-centre,upward=point(0,1)-centre,forward=centre-camera.position;
        gpu->ray_x={right.x,right.y,right.z,0};gpu->ray_y={upward.x,upward.y,upward.z,0};gpu->ray_z={forward.x,forward.y,forward.z,0};
        const auto size=scene_target.extent;
        gpu->screen={float(size.width),float(size.height),1.0f/size.width,1.0f/size.height};
        gpu->clock={float(seconds),1.0f,float(w.debug_view),0};
        const bool rippled=w.field_ready&&w.stepper.active();
        const auto origin=w.stepper.origin();
        gpu->ripple={origin.x,origin.y,water_field::cell_size,w.stepper.rest_z()};
        gpu->ripple_info={float(water_field::cells),rippled?1.0f:0.0f,24.0f,0};
        const auto detail_origin=w.stepper.detail_origin();
        gpu->detail={detail_origin.x,detail_origin.y,water_field::detail_cell_size,rippled?1.0f:0.0f};
        const auto block=upload_bytes(std::as_bytes(std::span(gpu,1)),properties.limits.minUniformBufferOffsetAlignment,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        const auto set=allocate(water_descriptors);
        const VkDescriptorBufferInfo buffer{block.buffer,block.offset,block.size};
        const VkDescriptorImageInfo infos[]{{w.linear,w.copy_color.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {w.nearest,w.copy_depth.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {w.linear,rippled?w.field.view:images.at(0).image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {w.tile,w.caustics.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {w.noise_sampler,w.noise.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            {w.linear,rippled?w.detail_field.view:images.at(0).image.view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        std::array<VkWriteDescriptorSet,7> writes{};
        for(std::uint32_t i=0;i<writes.size();++i){auto& write=writes[i];write.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;write.dstSet=set;write.dstBinding=i;write.descriptorCount=1;
            if(i){write.descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;write.pImageInfo=&infos[i-1];}
            else{write.descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;write.pBufferInfo=&buffer;}}
        vkUpdateDescriptorSets(device,std::uint32_t(writes.size()),writes.data(),0,nullptr);
        const VkDescriptorSet sets[]{active_material_set,set};
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_GRAPHICS,material_layout,0,2,sets,0,nullptr);
        for(const auto id:w.surfaces_deferred) {
            const auto& i=prepared_instances[id];auto& g=geometry[i.geometry];
            if(!g.index_count||!i.pass_count)continue;
            const auto& first=gpu_passes[i.first_pass];
            // One draw replaces the authored stack: opaque over the copied scene, depth tested, never written.
            PipelineKey key;
            key.render_pass=scene_target.render_pass;key.samples=scene_target.samples;key.primitive=g.primitive;
            key.cull=MaterialCull(first.blend[3]);key.depth_test=true;key.hdr=gpu_frame.flags[0];
            key.rays=rt_enabled;key.polygon_offset=first.parameters[0];key.water=true;
            // Pools and streams lie flat: their waves are the shader's. The authored vertex wave would only open
            // cracks between the patch strips (the well's water shows them as lines). The sea keeps its heave.
            auto vertices=g.final_vertices;
            if(w.kinds[w.slot(i.material)]!=WaterKind::sea&&g.dynamic&&!g.rest_pose.empty())
                vertices=upload_bytes(std::as_bytes(std::span(g.rest_pose)),4,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            vkCmdBindVertexBuffers(command,0,1,&vertices.buffer,&vertices.offset);
            vkCmdBindIndexBuffer(command,g.index_range.buffer,g.index_range.offset,g.index_type);
            vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_GRAPHICS,material_pipeline(key));
            const DrawPush draw{id,i.first_pass,64u,std::uint32_t(w.slot(i.material))};
            vkCmdPushConstants(command,material_layout,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,0,sizeof(draw),&draw);
            vkCmdDrawIndexed(command,g.index_count,1,0,0,0);
            g.last_submission=submission_serial+1;
        }
    }
    if(w.debug_view>=8&&!w.surfaces_deferred.empty())
        std::fprintf(stderr,"Water frame surfaces %zu above %zu late %zu\n",w.surfaces_deferred.size(),w.above_deferred.size(),w.late_deferred.size());
    for(const auto id:w.above_deferred)draw_instance(command,id);
    for(const auto id:w.late_deferred)draw_instance(command,id);
    w.surfaces_deferred.clear();w.above_deferred.clear();w.late_deferred.clear();
}
} // namespace pusu

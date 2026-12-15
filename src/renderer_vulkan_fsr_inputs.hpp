#pragma once

// Included by renderer_vulkan_raster.cpp. The input pass uses the same prepared
// meshes, material alpha coverage, culling and depth policy as the color pass.
namespace pusu {
void VulkanRenderer::State::create_fsr_inputs(VkExtent2D world) {
    auto& target=fsr_inputs_target;
    target.extent=world;
    constexpr auto sampled=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    constexpr auto color=sampled|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    try {
        target.color=create_image(world,VK_FORMAT_R16G16_SFLOAT,color);
        fsr_reactive=create_image(world,VK_FORMAT_R8_UNORM,color);
        target.depth=create_image(world,VK_FORMAT_D32_SFLOAT,sampled|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        const std::array formats{target.color.format,fsr_reactive.format,target.depth.format};
        std::array<VkAttachmentDescription,3> attachments{};
        for(unsigned i=0;i<attachments.size();++i) {
            auto& a=attachments[i];
            a.format=formats[i];a.samples=VK_SAMPLE_COUNT_1_BIT;
            a.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;a.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
            a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;
            a.initialLayout=a.finalLayout=i==2?VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        const VkAttachmentReference colors[]={{0,attachments[0].initialLayout},{1,attachments[1].initialLayout}};
        const VkAttachmentReference depth{2,attachments[2].initialLayout};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount=2;subpass.pColorAttachments=colors;subpass.pDepthStencilAttachment=&depth;
        VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        pass.attachmentCount=3;pass.pAttachments=attachments.data();pass.subpassCount=1;pass.pSubpasses=&subpass;
        checked(vkCreateRenderPass(device,&pass,nullptr,&target.render_pass),"Create FSR input pass");
        const VkImageView views[]{target.color.view,fsr_reactive.view,target.depth.view};
        VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        info.renderPass=target.render_pass;info.attachmentCount=3;info.pAttachments=views;
        info.width=world.width;info.height=world.height;info.layers=1;
        checked(vkCreateFramebuffer(device,&info,nullptr,&target.framebuffer),"Create FSR input framebuffer");
    } catch(...) {destroy_fsr_inputs();throw;}
}

void VulkanRenderer::State::destroy_fsr_inputs() noexcept {
    auto& target=fsr_inputs_target;
    if(target.framebuffer)vkDestroyFramebuffer(device,target.framebuffer,nullptr);
    if(target.render_pass)vkDestroyRenderPass(device,target.render_pass,nullptr);
    destroy_image(target.color);destroy_image(fsr_reactive);destroy_image(target.depth);
    target={};fsr_active=false;fsr_motion={};
}

void VulkanRenderer::State::prepare_fsr_inputs(std::array<float,2> jitter,bool reset) {
    const auto size=fsr_inputs_target.extent;
    if(!size.width||!size.height||!std::isfinite(jitter[0])||!std::isfinite(jitter[1]))
        throw std::runtime_error("Missing FSR input target or invalid jitter");
    fsr_active=true;
    auto& motion=fsr_motion;
    // Interpolated presentations advance submission_serial without advancing scene motion.
    const bool continuous=!reset&&motion.serial&&motion.serial==fsr_index&&motion.generation==generation;
    motion.projection=view_projection;
    if(!continuous) {
        motion.previous_projection=view_projection;
        motion.previous.clear();
        ao_history.valid=false;
    }
    // The Vulkan viewport has negative height. The SDK jitter is in render pixels, Y down.
    motion.clip_jitter={2*jitter[0]/size.width,-2*jitter[1]/size.height};
    for(unsigned col=0;col<16;col+=4) {
        view_projection[col]+=motion.clip_jitter[0]*view_projection[col+3];
        view_projection[col+1]+=motion.clip_jitter[1]*view_projection[col+3];
    }
    gpu_frame.view_projection=view_projection;
    // game_scene assigns one stable lighting ID per model part. Keep the last
    // submitted world-space skin, never a pointer into a retired frame slot.
    static_assert(sizeof(Vec3)==3*sizeof(float));
    motion.positions.assign(prepared_instances.size(),0);
    motion.current.clear();
    for(std::size_t k=0;k<prepared_instances.size();++k) {
        const auto& instance=prepared_instances[k];
        if(instance.world||instance.particle||!instance.lighting_id)continue;
        const auto& g=geometry.at(instance.geometry);
        if(g.final_pose.empty()||g.final_pose.size()!=g.vertex_count)continue;
        auto& pose=motion.current[instance.lighting_id];
        if(!pose.positions.empty())continue;
        pose.geometry=instance.geometry;pose.topology=g.topology_signature;
        pose.positions.reserve(g.final_pose.size());
        for(const auto& v:g.final_pose)pose.positions.push_back(transform_point(instance.model,v.position));
        const auto old=motion.previous.find(instance.lighting_id);
        if(old==motion.previous.end()||old->second.geometry!=pose.geometry||old->second.topology!=pose.topology||
           old->second.positions.size()!=pose.positions.size())continue;
        motion.positions[k]=upload_bytes(std::as_bytes(std::span(old->second.positions)),16,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT).address;
    }
}

void VulkanRenderer::State::commit_fsr_inputs() {
    auto& motion=fsr_motion;
    motion.previous.swap(motion.current);
    motion.serial=fsr_index;motion.generation=generation;
    motion.previous_projection=motion.projection;
    view_projection=gpu_frame.view_projection=motion.projection;
}

void VulkanRenderer::State::record_fsr_inputs(VkCommandBuffer cmd,const RenderScene& scene) {
    auto& target=fsr_inputs_target;
    if(active_target||!fsr_active||!target.framebuffer)throw std::logic_error("FSR input pass outside a prepared frame");
    constexpr auto colors=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    constexpr auto tests=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    constexpr auto rw=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    for(auto* image:{&target.color,&fsr_reactive})
        transition_image(cmd,*image,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,rw,
                         colors,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    transition_image(cmd,target.depth,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,rw,
                     tests,VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    std::array<VkClearValue,3> clear{};
    clear[2].depthStencil={1,0};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass=target.render_pass;begin.framebuffer=target.framebuffer;begin.renderArea={{0,0},target.extent};
    begin.clearValueCount=3;begin.pClearValues=clear.data();
    vkCmdBeginRenderPass(cmd,&begin,VK_SUBPASS_CONTENTS_INLINE);
    active_target=&target;
    const auto [width,height]=target.extent;
    VkViewport viewport{0,float(height),float(width),-float(height),0,1};
    vkCmdSetViewport(cmd,0,1,&viewport);vkCmdSetScissor(cmd,0,1,&begin.renderArea);
    record_world_entities(cmd,scene,vk_detail::CaptureMode::ordinary);
    vkCmdEndRenderPass(cmd);active_target=nullptr;
    for(auto* image:{&target.color,&fsr_reactive})
        transition_image(cmd,*image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,colors,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
    transition_image(cmd,target.depth,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,tests,VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT);
}
} // namespace pusu

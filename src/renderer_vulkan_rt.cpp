#include "renderer_vulkan_private.hpp"
#include "physical_lights.hpp"
#include "scene_math.hpp"
#include "resources.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <numbers>
#include <stdexcept>

namespace pusu {
namespace {
using namespace vk_detail;
void ray_check(VkResult result,const char* operation) {
    if(result!=VK_SUCCESS)throw std::runtime_error(std::string(operation)+" failed (VkResult "+std::to_string(result)+")");
}
bool finite(Vec3 p) { return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z); }
bool finite_attributes(const RenderVertex& v) {
    return finite(v.normal)&&std::isfinite(v.uv.x)&&std::isfinite(v.uv.y)&&
           std::isfinite(v.light_uv.x)&&std::isfinite(v.light_uv.y)&&
           std::all_of(v.color.begin(),v.color.end(),[](float f){return std::isfinite(f);});
}
double determinant(const Matrix& m) {
    return double(m[0])*(double(m[5])*m[10]-double(m[9])*m[6])-
           double(m[4])*(double(m[1])*m[10]-double(m[9])*m[2])+
           double(m[8])*(double(m[1])*m[6]-double(m[5])*m[2]);
}
bool valid_transform(const Matrix& m) {
    if(!std::all_of(m.begin(),m.end(),[](float f){return std::isfinite(f);})||
       m[3]!=0||m[7]!=0||m[11]!=0||m[15]!=1)return false;
    const double d=determinant(m);
    if(!std::isfinite(d)||d==0)return false;
    // Reject transforms whose inverse cannot be represented by the AS float ABI.
    for(unsigned row=0;row<3;++row) {
        double translation=0;
        for(unsigned col=0;col<3;++col) {
            const unsigned r0=(col+1)%3,r1=(col+2)%3,c0=(row+1)%3,c1=(row+2)%3;
            const double value=(double(m[c0*4+r0])*m[c1*4+r1]-double(m[c1*4+r0])*m[c0*4+r1])/d;
            if(!std::isfinite(value)||std::abs(value)>std::numeric_limits<float>::max())return false;
            translation+=value*m[12+col];
        }
        if(!std::isfinite(translation)||std::abs(translation)>std::numeric_limits<float>::max())return false;
    }
    return true;
}
bool degenerate(Vec3 a,Vec3 b,Vec3 c) {
    const double x=double(b.x)-a.x,y=double(b.y)-a.y,z=double(b.z)-a.z;
    const double u=double(c.x)-a.x,v=double(c.y)-a.y,w=double(c.z)-a.z;
    const double nx=y*w-z*v,ny=z*u-x*w,nz=x*v-y*u;
    return nx==0&&ny==0&&nz==0;
}
void hash_word(std::uint64_t& h,std::uint32_t word) { h=(h^word)*1099511628211ull; }
VkDeviceAddress scratch_address(const Buffer& buffer,VkDeviceSize alignment) {
    return (buffer.address+alignment-1)&~VkDeviceAddress(alignment-1);
}
// Bound both command staging and device scratch when a level first admits thousands of BLAS.
constexpr unsigned batch_limit=128;
constexpr VkDeviceSize scratch_budget=64ull<<20;
VkAccelerationStructureGeometryKHR triangle_geometry(const Acceleration& acceleration) {
    VkAccelerationStructureGeometryKHR out{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    out.geometryType=VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    // Opacity belongs to the current instance, not to cached mesh geometry.
    auto& triangle=out.geometry.triangles;
    triangle.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    triangle.vertexFormat=VK_FORMAT_R32G32B32_SFLOAT;
    triangle.vertexData.deviceAddress=acceleration.vertex_range.address;
    triangle.vertexStride=sizeof(RenderVertex);
    triangle.maxVertex=acceleration.vertex_count-1;
    triangle.indexType=VK_INDEX_TYPE_UINT32;
    triangle.indexData.deviceAddress=acceleration.indices.address;
    return out;
}
VkAccelerationStructureBuildGeometryInfoKHR build_info(VkAccelerationStructureTypeKHR type,
                                                       const Acceleration& acceleration,
                                                       const VkAccelerationStructureGeometryKHR& geometry) {
    VkAccelerationStructureBuildGeometryInfoKHR out{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    out.type=type;
    out.flags=VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR|VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    out.mode=acceleration.update_pending?VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR:VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    out.srcAccelerationStructure=acceleration.update_pending?acceleration.handle:VK_NULL_HANDLE;
    out.dstAccelerationStructure=acceleration.handle;
    out.geometryCount=1;out.pGeometries=&geometry;
    return out;
}
}

void VulkanRenderer::State::initialize_ray_tracing() {
    if(!settings.ray_tracing)return;
    if(!rt_supported||!rt_enabled)throw std::runtime_error("Vulkan hardware accelerationStructure/rayQuery/bufferDeviceAddress unavailable or not enabled");
    create_acceleration=reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(vkGetDeviceProcAddr(device,"vkCreateAccelerationStructureKHR"));
    destroy_acceleration=reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(vkGetDeviceProcAddr(device,"vkDestroyAccelerationStructureKHR"));
    acceleration_build_sizes=reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(vkGetDeviceProcAddr(device,"vkGetAccelerationStructureBuildSizesKHR"));
    cmd_build_acceleration=reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(vkGetDeviceProcAddr(device,"vkCmdBuildAccelerationStructuresKHR"));
    acceleration_address=reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(vkGetDeviceProcAddr(device,"vkGetAccelerationStructureDeviceAddressKHR"));
    if(!create_acceleration||!destroy_acceleration||!acceleration_build_sizes||!cmd_build_acceleration||!acceleration_address)
        throw std::runtime_error("Vulkan enabled RT device lacks required acceleration-structure entrypoints");
    VkFormatProperties format{};vkGetPhysicalDeviceFormatProperties(physical,VK_FORMAT_R32G32B32_SFLOAT,&format);
    if(!(format.bufferFeatures&VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR))
        throw std::runtime_error("Vulkan device cannot build AS from actual RGB32F raster positions");
}

void VulkanRenderer::State::destroy_ray_tracing() noexcept {
    // Lifecycle drains the device first. Each AS and every writable input is slot-owned.
    for(unsigned slot=0;slot<frames.size();++slot) {
        auto release=[&](Acceleration& acceleration) {
            if(acceleration.handle&&destroy_acceleration)destroy_acceleration(device,acceleration.handle,nullptr);
            acceleration.handle=VK_NULL_HANDLE;acceleration.storage={};acceleration.indices={};
        };
        for(auto& acceleration:blas[slot])release(acceleration);
        blas[slot].clear();blas_keys[slot].clear();release(tlas[slot]);destroy_buffer(tlas_instances[slot]);ray_build_instances[slot].clear();
        release(object_tlas[slot]);destroy_buffer(object_tlas_instances[slot]);object_build_instances[slot].clear();
        destroy_buffer(acceleration_scratch[slot]);
        for(auto* arena:{&acceleration_storage[slot],&acceleration_indices[slot]}) {
            for(auto& block:arena->blocks)destroy_buffer(block.buffer);
            arena->blocks.clear();arena->available.clear();
        }
    }
    gpu_ray_instances.clear();
}

vk_detail::Coverage VulkanRenderer::State::classify_coverage(const vk_detail::PassMaterial& material) const {
    Coverage out;out.cull=material.cull;
    if(material.sky!=MaterialSky::none||material.polygon_offset!=0) {
        out.exclusion="sky or polygon-offset overlay";return out;
    }
    for(const auto& deform:material.deforms)if(deform.kind!=MaterialDeformKind::wave) {
        out.exclusion="camera-dependent autosprite";return out;
    }
    bool establishing=false,cutout=false;
    for(std::uint32_t index=0;index<material.passes.size();++index) {
        const auto& pass=material.passes[index];
        if(pass.blend||!pass.depth_test||!pass.depth_write)continue;
        if(pass.depth_function==MaterialDepthFunc::equal&&!establishing)continue;
        out.pass_ordinals.push_back(index);
        establishing|=pass.depth_function==MaterialDepthFunc::lequal;
        cutout|=pass.alpha_test.has_value();
    }
    if(!establishing) {out.pass_ordinals.clear();out.exclusion="no non-overlay unblended LEQUAL depth coverage";return out;}
    out.kind=out.pass_ordinals.size()>1?Coverage::Kind::stack:(cutout?Coverage::Kind::cutout:Coverage::Kind::opaque);
    return out;
}

void VulkanRenderer::State::prepare_acceleration(const RenderScene& scene) {
    ray_coverage={};
    if(!settings.ray_tracing||capture_mode!=CaptureMode::ordinary)return;
    if(!create_acceleration)throw std::runtime_error("Hardware ray query requested without an enabled RT device");
    auto& structures=blas[frame_index];auto& instances_to_build=ray_build_instances[frame_index];
    auto& top=tlas[frame_index];
    bool unchanged=top.handle&&!top.needs_build;
    // This slot's fence was waited by begin_frame. No other slot owns these handles.
    auto& storage_arena=acceleration_storage[frame_index];
    auto& index_arena=acceleration_indices[frame_index];
    auto recycle=[](AccelerationArena& arena,BufferRange& range) {
        if(range.buffer)arena.available.push_back(range);
        range={};
    };
    auto reserve=[&](AccelerationArena& arena,BufferRange& range,VkDeviceSize bytes,bool storage) {
        if(range.size>=bytes)return;
        const VkDeviceSize alignment=storage?256:16;
        VkDeviceSize capacity=alignment;
        while(capacity<bytes) {
            if(capacity>std::numeric_limits<VkDeviceSize>::max()/2)throw std::runtime_error("Vulkan AS arena range size overflow");
            capacity*=2;
        }
        // ponytail: whole power-of-two ranges, not split/coalesced. Retention is
        // bounded by size-class high-water marks and reset at generation teardown.
        auto best=arena.available.end();
        for(auto it=arena.available.begin();it!=arena.available.end();++it)
            if(it->size>=capacity&&(best==arena.available.end()||it->size<best->size))best=it;
        BufferRange next;
        if(best!=arena.available.end()) {
            next=*best;arena.available.erase(best);
        } else {
            auto block=std::find_if(arena.blocks.begin(),arena.blocks.end(),[&](const UploadBlock& b) {
                return capacity<=b.buffer.size-b.used;
            });
            if(block==arena.blocks.end()) {
                const VkDeviceSize chunk=std::max<VkDeviceSize>(4*1024*1024,capacity);
                const auto usage=storage?VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR:
                                         VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
                const auto memory=storage?VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT:
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
                UploadBlock owned;owned.buffer=create_buffer(chunk,usage,memory,true);
                try{arena.blocks.push_back(owned);}catch(...){destroy_buffer(owned.buffer);throw;}
                block=std::prev(arena.blocks.end());
            }
            if(block->buffer.address>std::numeric_limits<VkDeviceAddress>::max()-block->used||
               capacity>std::numeric_limits<VkDeviceAddress>::max()-block->buffer.address-block->used)
                throw std::runtime_error("Vulkan AS arena device address overflow");
            next={block->buffer.handle,block->used,capacity,block->buffer.address+block->used};
            block->used+=capacity;
        }
        recycle(arena,range);range=next;
    };
    auto release=[&](Acceleration& acceleration) {
        if(acceleration.handle)destroy_acceleration(device,acceleration.handle,nullptr);
        acceleration.handle=VK_NULL_HANDLE;
        recycle(storage_arena,acceleration.storage);recycle(index_arena,acceleration.indices);
    };
    // A structure follows its geometry (the k-th instance of it this frame), not its place in
    // the instance list: a muzzle flash or debris model that appears or vanishes shifts every
    // later instance, which otherwise re-admitted and rebuilt all of their BLAS each shot.
    // Every frame: no allocation, and nothing moves while the instance list keeps its geometry order.
    {
        auto& keys=blas_keys[frame_index];
        auto& next_keys=blas_next_keys;next_keys.resize(prepared_instances.size());
        blas_occurrences.resize(geometry.size(),0);
        for(std::uint32_t k=0;k<prepared_instances.size();++k) {
            const auto geometry_id=prepared_instances[k].geometry;
            next_keys[k]=std::uint64_t(geometry_id)<<32|blas_occurrences[geometry_id]++;
        }
        for(const auto& instance:prepared_instances)blas_occurrences[instance.geometry]=0;
        if(next_keys!=keys||structures.size()!=keys.size()) {
            auto& previous=blas_previous;previous.clear();previous.reserve(keys.size());
            for(std::uint32_t k=0;k<keys.size()&&k<structures.size();++k)previous.emplace(keys[k],k);
            auto& next=blas_next;next.clear();next.resize(prepared_instances.size());
            for(std::uint32_t k=0;k<prepared_instances.size();++k)
                if(const auto found=previous.find(next_keys[k]);found!=previous.end()) {
                    next[k]=std::move(structures[found->second]);previous.erase(found);
                }
            for(const auto& [key,index]:previous)release(structures[index]);
            for(std::size_t k=keys.size();k<structures.size();++k)release(structures[k]);
            structures.swap(next);next.clear();keys.swap(next_keys);
        }
    }
    auto grow=[&](Buffer& buffer,VkDeviceSize bytes,VkBufferUsageFlags usage,VkMemoryPropertyFlags memory) {
        bytes=std::max<VkDeviceSize>(bytes,16);
        if(buffer.size>=bytes)return;
        VkDeviceSize capacity=std::max<VkDeviceSize>(buffer.size,4096);
        while(capacity<bytes) {
            if(capacity>std::numeric_limits<VkDeviceSize>::max()/2) {capacity=bytes;break;}
            capacity*=2;
        }
        destroy_buffer(buffer);buffer=create_buffer(capacity,usage,memory,true);
    };
    const auto alignment=std::max<VkDeviceSize>(acceleration_properties.minAccelerationStructureScratchOffsetAlignment,1);
    VkDeviceSize used=0,peak=0;
    unsigned pending=0;
    auto allocate=[&](Acceleration& acceleration,VkAccelerationStructureTypeKHR type,
                      VkAccelerationStructureGeometryKHR& geometry,std::uint32_t count,bool update) {
        // Refits preserve the build layout and counts, including maxVertex.
        acceleration.update_pending=update;
        VkDeviceSize required=acceleration.update_scratch;
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        if(!update) {
            auto info=build_info(type,acceleration,geometry);
            acceleration_build_sizes(device,VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,&info,&count,&sizes);
            acceleration.update_scratch=sizes.updateScratchSize;
            required=sizes.buildScratchSize;
        }
        if(!update&&(!acceleration.handle||acceleration.storage.size<sizes.accelerationStructureSize)) {
            if(acceleration.handle)destroy_acceleration(device,acceleration.handle,nullptr);
            acceleration.handle=VK_NULL_HANDLE;
            reserve(storage_arena,acceleration.storage,sizes.accelerationStructureSize,true);
            VkAccelerationStructureCreateInfoKHR create{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
            create.buffer=acceleration.storage.buffer;create.offset=acceleration.storage.offset;
            create.size=acceleration.storage.size;create.type=type;
            ray_check(create_acceleration(device,&create,nullptr,&acceleration.handle),"vkCreateAccelerationStructureKHR");
            VkAccelerationStructureDeviceAddressInfoKHR address{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
            address.accelerationStructure=acceleration.handle;acceleration.address=acceleration_address(device,&address);
            if(!acceleration.address)throw std::runtime_error("Vulkan AS returned zero device address");
        }
        required=std::max<VkDeviceSize>(1,required);
        if(required>std::numeric_limits<VkDeviceSize>::max()-(alignment-1))throw std::runtime_error("Vulkan AS scratch size overflow");
        const auto padded=(required+alignment-1)&~(alignment-1);
        if(type==VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR||pending==batch_limit||
           used>=scratch_budget||padded>scratch_budget-used) {
            used=0;
            pending=0;
        }
        // Zero starts a new batch. An oversized individual build runs alone.
        acceleration.scratch_offset=used;
        used+=padded;
        ++pending;
        peak=std::max(peak,used);
        acceleration.needs_build=true;
    };
    for(std::uint32_t instance_id=0;instance_id<prepared_instances.size();++instance_id) {
        service_window();
        auto& acceleration=structures[instance_id];acceleration.needs_build=false;
        const auto& instance=prepared_instances[instance_id];
        if(instance.geometry>=geometry.size()||instance_id>=gpu_instances.size())throw std::runtime_error("Vulkan RT instance/geometry table mismatch");
        auto& draw=geometry[instance.geometry];
        // Shared immutable PM geometry cannot carry per-instance material policy.
        // Current coverage already classifies this instance's sky/overlay/deforms.
        if(!instance.visible||instance.interface||
           instance.coverage==invalid_id||instance.coverage>=coverage.size()||coverage[instance.coverage].kind==Coverage::Kind::excluded||
           gpu_coverage.at(instance.coverage).passes[1]==0) {
            ++ray_coverage.excluded_geometry;continue;
        }
        const bool same_model=acceleration.admission_valid&&acceleration.admission_model==instance.model;
        if(!same_model&&!valid_transform(instance.model)) {++ray_coverage.invalid_instances;continue;}
        const auto vertex_bytes=VkDeviceSize(draw.vertex_count)*sizeof(RenderVertex);
        if(draw.vertex_count!=draw.final_pose.size()||!draw.final_vertices.address||draw.vertex_count==0||
           draw.final_vertices.size<vertex_bytes||draw.final_vertices.address>std::numeric_limits<VkDeviceAddress>::max()-vertex_bytes)
            throw std::runtime_error("Vulkan RT requires complete actual raster final pose and bounded device address");
        const auto triangle_base=gpu_instances[instance_id].ranges[3];
        const auto triangle_end=instance_id+1<gpu_instances.size()?gpu_instances[instance_id+1].ranges[3]:gpu_triangles.size();
        if(triangle_base>triangle_end||triangle_end>gpu_triangles.size())throw std::runtime_error("Vulkan RT original triangle range mismatch");
        // Only ray candidates need a pose key. Hash the complete vertex bytes
        // (including hit attributes) in bulk; this cache never leaves the process.
        if(draw.dynamic||!draw.payload_signature) {
            const auto bytes=std::as_bytes(std::span(draw.final_pose));
            draw.payload_signature=std::hash<std::string_view>{}(
                {reinterpret_cast<const char*>(bytes.data()),bytes.size()});
        }
        // Admitted ordinals are relative to this instance's range: earlier instances may move it.
        const bool cached=same_model&&acceleration.generation==scene.generation&&
                          acceleration.geometry==instance.geometry&&
                          acceleration.vertex_count==draw.vertex_count&&acceleration.index_count==draw.index_count&&
                          acceleration.primitive==draw.primitive&&acceleration.index_type==draw.index_type&&
                          acceleration.source_payload==draw.payload_signature&&acceleration.source_topology==draw.topology_signature;
        std::uint64_t topology=acceleration.topology_signature,positions=acceleration.vertex_signature;
        if(!cached) {
            acceleration.admission_valid=false;
            acceleration.admitted_to_original.clear();
            acceleration.rejected_nonfinite=acceleration.rejected_degenerate=acceleration.unsupported_attributes=0;
            const float limit=std::numeric_limits<float>::max();
            acceleration.admitted_bounds={{limit,limit,limit},{-limit,-limit,-limit}};
            topology=positions=1469598103934665603ull;
            for(std::size_t ordinal=triangle_base;ordinal<triangle_end;++ordinal) {
                const auto& triangle=gpu_triangles[ordinal];
                if(triangle.vertices[3]!=instance_id)throw std::runtime_error("Vulkan RT original triangle owner mismatch");
                const auto a=triangle.vertices[0],b=triangle.vertices[1],c=triangle.vertices[2];
                if(a>=draw.vertex_count||b>=draw.vertex_count||c>=draw.vertex_count)throw std::runtime_error("Vulkan RT triangle outside admitted raster vertices");
                const Vec3 pa=draw.final_pose[a].position,pb=draw.final_pose[b].position,pc=draw.final_pose[c].position;
                const Vec3 wa=transform_point(instance.model,pa),wb=transform_point(instance.model,pb),wc=transform_point(instance.model,pc);
                if(!finite(pa)||!finite(pb)||!finite(pc)||!finite(wa)||!finite(wb)||!finite(wc)) {
                    ++acceleration.rejected_nonfinite;continue;
                }
                if(a==b||a==c||b==c||degenerate(pa,pb,pc)||degenerate(wa,wb,wc)) {++acceleration.rejected_degenerate;continue;}
                if(!finite_attributes(draw.final_pose[a])||!finite_attributes(draw.final_pose[b])||!finite_attributes(draw.final_pose[c]))
                    ++acceleration.unsupported_attributes;
                if(ordinal>std::numeric_limits<std::uint32_t>::max())throw std::runtime_error("Vulkan RT original triangle map exceeds uint32");
                acceleration.admitted_to_original.push_back(static_cast<std::uint32_t>(ordinal-triangle_base));
                for(const auto p:{wa,wb,wc}) {
                    auto& bounds=acceleration.admitted_bounds;
                    bounds.minimum.x=std::min(bounds.minimum.x,p.x);bounds.minimum.y=std::min(bounds.minimum.y,p.y);bounds.minimum.z=std::min(bounds.minimum.z,p.z);
                    bounds.maximum.x=std::max(bounds.maximum.x,p.x);bounds.maximum.y=std::max(bounds.maximum.y,p.y);bounds.maximum.z=std::max(bounds.maximum.z,p.z);
                }
                for(const auto vertex:{a,b,c}) {
                    hash_word(topology,vertex);
                    const Vec3 p=draw.final_pose[vertex].position;
                    hash_word(positions,std::bit_cast<std::uint32_t>(p.x));hash_word(positions,std::bit_cast<std::uint32_t>(p.y));hash_word(positions,std::bit_cast<std::uint32_t>(p.z));
                }
            }
            acceleration.source_payload=draw.payload_signature;acceleration.source_topology=draw.topology_signature;
            acceleration.index_count=draw.index_count;acceleration.primitive=draw.primitive;acceleration.index_type=draw.index_type;
            acceleration.generation=scene.generation;
            acceleration.admission_model=instance.model;acceleration.admission_valid=true;
        }
        ray_coverage.nonfinite_triangles+=acceleration.rejected_nonfinite;
        ray_coverage.degenerate_triangles+=acceleration.rejected_degenerate;
        ray_coverage.unsupported_hit_attributes+=acceleration.unsupported_attributes;
        const auto count=acceleration.admitted_to_original.size();
        if(!count) {
            acceleration.geometry=instance.geometry;acceleration.vertex_count=draw.vertex_count;acceleration.primitive_count=0;
            acceleration.topology_signature=topology;acceleration.vertex_signature=positions;
            continue;
        }
        if(count>acceleration_properties.maxPrimitiveCount||count>std::numeric_limits<std::uint32_t>::max())
            throw std::runtime_error("Vulkan actual raster BLAS exceeds device maxPrimitiveCount");
        const bool same_topology=acceleration.handle&&acceleration.topology_signature==topology&&
                                 acceleration.vertex_count==draw.vertex_count&&acceleration.primitive_count==count;
        acceleration.vertex_range=draw.final_vertices;
        acceleration.vertex_count=draw.vertex_count;acceleration.geometry=instance.geometry;
        if(!same_topology||acceleration.vertex_signature!=positions) {
            if(!same_topology) {
                constexpr auto triangle_bytes=3*sizeof(std::uint32_t);
                reserve(index_arena,acceleration.indices,count*triangle_bytes,false);
                const auto block=std::find_if(index_arena.blocks.begin(),index_arena.blocks.end(),[&](const UploadBlock& b) {
                    return b.buffer.handle==acceleration.indices.buffer;
                });
                if(block==index_arena.blocks.end())throw std::runtime_error("Vulkan AS index range has no slot-owned chunk");
                // Only rebuilds need indices. Refit and rigid motion reuse the slot's range.
                auto* dst=static_cast<std::byte*>(block->buffer.mapped)+acceleration.indices.offset;
                for(const auto original:acceleration.admitted_to_original) {
                    std::memcpy(dst,gpu_triangles[triangle_base+original].vertices.data(),triangle_bytes);
                    dst+=triangle_bytes;
                }
            }
            auto triangles_geometry=triangle_geometry(acceleration);
            allocate(acceleration,VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,triangles_geometry,static_cast<std::uint32_t>(count),same_topology);
        }
        acceleration.topology_signature=topology;acceleration.vertex_signature=positions;
        acceleration.primitive_count=static_cast<std::uint32_t>(count);
        if(gpu_ray_instances.size()>=0x1000000||gpu_ray_instances.size()>=acceleration_properties.maxInstanceCount)
            throw std::runtime_error("Vulkan TLAS instance count exceeds device or customIndex limits");
        // Admission visits original ordinals in order. Close holes in this
        // frame's hit table only after the BLAS has consumed the original indices.
        // Even on a cached pose, the table was freshly expanded for this frame.
        const auto& admitted=acceleration.admitted_to_original;
        const auto first=triangle_base+admitted.front();
        if(admitted.back()-admitted.front()!=count-1) {
            for(std::size_t k=1;k<count;++k)
                if(first+k!=triangle_base+admitted[k])gpu_triangles[first+k]=gpu_triangles[triangle_base+admitted[k]];
        }
        GpuRayInstance record;record.mapping={instance_id,first,static_cast<std::uint32_t>(count),0};
        VkAccelerationStructureInstanceKHR build{};
        for(unsigned row=0;row<3;++row)for(unsigned col=0;col<4;++col)build.transform.matrix[row][col]=instance.model[col*4+row];
        build.instanceCustomIndex=static_cast<std::uint32_t>(gpu_ray_instances.size());
        // Full-scene rays keep mask 0xff. Contact rays only see skinned instances.
        const bool skinned=!instance.world&&!instance.particle&&instance.frame_ordinal<scene.objects.size()&&
            !scene.objects[instance.frame_ordinal].bones.empty();
        // Rigid placed objects (props, doors) are mask 4: with the skinned mask
        // they are everything the bake never saw. The level itself stays 1.
        build.mask=skinned?2u:(!instance.world&&!instance.particle?4u:1u);
        // All traversal requests back-face culling. For an opaque front-cull
        // material invert facing once more. Masked stacks keep the original
        // front-face bit for shader coverage and reject faces there instead.
        const auto& policy=coverage[instance.coverage];
        const bool opaque=policy.unconditional_depth&&!acceleration.unsupported_attributes;
        build.flags=opaque?VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR:VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
        if(!opaque||policy.cull==MaterialCull::none)
            build.flags|=VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        // AS facing is object-space; original CW raster faces are world-space.
        if((determinant(instance.model)>0)!=(opaque&&policy.cull==MaterialCull::front))
            build.flags|=VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR;
        build.accelerationStructureReference=acceleration.address;
        const auto index=gpu_ray_instances.size();
        // An in-place BLAS refit can change bounds without changing its address.
        unchanged=unchanged&&!acceleration.needs_build&&index<instances_to_build.size()&&
                  std::memcmp(&instances_to_build[index],&build,sizeof(build))==0;
        if(index==instances_to_build.size())instances_to_build.push_back(build);
        else if(!unchanged)instances_to_build[index]=build;
        gpu_ray_instances.push_back(record);
        ray_coverage.admitted_triangles+=count;
    }
    instances_to_build.resize(gpu_ray_instances.size());
    if(unchanged&&top.primitive_count==instances_to_build.size())return;
    const auto bytes=std::as_bytes(std::span(instances_to_build));
    grow(tlas_instances[frame_index],bytes.size(),VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if(!bytes.empty()) {std::memcpy(tlas_instances[frame_index].mapped,bytes.data(),bytes.size());flush_buffer(tlas_instances[frame_index],0,bytes.size());}
    VkAccelerationStructureGeometryKHR instance_geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    instance_geometry.geometryType=VK_GEOMETRY_TYPE_INSTANCES_KHR;
    instance_geometry.geometry.instances.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    instance_geometry.geometry.instances.data.deviceAddress=tlas_instances[frame_index].address;
    const auto count=static_cast<std::uint32_t>(instances_to_build.size());
    allocate(top,VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,instance_geometry,count,top.handle&&top.primitive_count==count);
    // The same instances and custom indices, without the level.
    auto& objects=object_tlas[frame_index];
    auto& object_instances=object_build_instances[frame_index];
    object_instances.clear();
    for(const auto& build:instances_to_build)if(build.mask&6u)object_instances.push_back(build);
    const auto object_bytes=std::as_bytes(std::span(object_instances));
    grow(object_tlas_instances[frame_index],object_bytes.size(),VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if(!object_bytes.empty()) {std::memcpy(object_tlas_instances[frame_index].mapped,object_bytes.data(),object_bytes.size());flush_buffer(object_tlas_instances[frame_index],0,object_bytes.size());}
    VkAccelerationStructureGeometryKHR object_geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    object_geometry.geometryType=VK_GEOMETRY_TYPE_INSTANCES_KHR;
    object_geometry.geometry.instances.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    object_geometry.geometry.instances.data.deviceAddress=object_tlas_instances[frame_index].address;
    const auto object_count=static_cast<std::uint32_t>(object_instances.size());
    allocate(objects,VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,object_geometry,object_count,false);
    objects.primitive_count=object_count;
    if(peak>std::numeric_limits<VkDeviceSize>::max()-(alignment-1))throw std::runtime_error("Vulkan batch scratch size overflow");
    grow(acceleration_scratch[frame_index],peak+alignment-1,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    top.primitive_count=count;
}

void VulkanRenderer::State::record_acceleration(VkCommandBuffer command) {
    if(!settings.ray_tracing||capture_mode!=CaptureMode::ordinary)return;
    auto& top=tlas[frame_index];
    if(!top.handle)throw std::runtime_error("Vulkan RT TLAS was not prepared for the current frame");
    if(!top.needs_build)return;
    VkMemoryBarrier inputs{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    inputs.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT|
                         VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR|VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    // Vertex/index/instance inputs use SHADER_READ; the structures use AS access.
    inputs.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR|VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_HOST_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT|
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,0,1,&inputs,0,nullptr,0,nullptr);
    const auto alignment=std::max<VkDeviceSize>(acceleration_properties.minAccelerationStructureScratchOffsetAlignment,1);
    const auto scratch=scratch_address(acceleration_scratch[frame_index],alignment);
    VkMemoryBarrier scratch_reuse{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    scratch_reuse.srcAccessMask=VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR|VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    scratch_reuse.dstAccessMask=scratch_reuse.srcAccessMask;
    std::array<VkAccelerationStructureGeometryKHR,batch_limit> shapes;
    std::array<VkAccelerationStructureBuildGeometryInfoKHR,batch_limit> builds;
    std::array<VkAccelerationStructureBuildRangeInfoKHR,batch_limit> ranges{};
    std::array<const VkAccelerationStructureBuildRangeInfoKHR*,batch_limit> pointers;
    unsigned pending=0;
    auto flush=[&] {
        if(!pending)return;
        cmd_build_acceleration(command,pending,builds.data(),pointers.data());
        pending=0;
        // The next batch reuses scratch. The final barrier also publishes BLAS writes to TLAS.
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,0,1,&scratch_reuse,0,nullptr,0,nullptr);
    };
    for(auto& acceleration:blas[frame_index]) {
        service_window();
        if(!acceleration.needs_build)continue;
        if(!acceleration.scratch_offset)flush();
        shapes.at(pending)=triangle_geometry(acceleration);
        builds[pending]=build_info(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,acceleration,shapes[pending]);
        builds[pending].scratchData.deviceAddress=scratch+acceleration.scratch_offset;
        ranges[pending].primitiveCount=acceleration.primitive_count;
        pointers[pending]=&ranges[pending];
        ++pending;
        acceleration.needs_build=false;
    }
    flush();
    VkMemoryBarrier built{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    built.srcAccessMask=VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;built.dstAccessMask=VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    VkAccelerationStructureGeometryKHR instance_geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    instance_geometry.geometryType=VK_GEOMETRY_TYPE_INSTANCES_KHR;
    instance_geometry.geometry.instances.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    instance_geometry.geometry.instances.data.deviceAddress=tlas_instances[frame_index].address;
    auto info=build_info(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,top,instance_geometry);
    info.scratchData.deviceAddress=scratch;
    VkAccelerationStructureBuildRangeInfoKHR range{};range.primitiveCount=top.primitive_count;
    const VkAccelerationStructureBuildRangeInfoKHR* top_range=&range;
    cmd_build_acceleration(command,1,&info,&top_range);top.needs_build=false;
    auto& objects=object_tlas[frame_index];
    if(objects.handle&&objects.needs_build) {
        // Both top levels build from scratch offset zero, one after the other.
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,0,1,&scratch_reuse,0,nullptr,0,nullptr);
        VkAccelerationStructureGeometryKHR object_geometry{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        object_geometry.geometryType=VK_GEOMETRY_TYPE_INSTANCES_KHR;
        object_geometry.geometry.instances.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        object_geometry.geometry.instances.data.deviceAddress=object_tlas_instances[frame_index].address;
        auto object_info=build_info(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,objects,object_geometry);
        object_info.scratchData.deviceAddress=scratch;
        VkAccelerationStructureBuildRangeInfoKHR object_range{};object_range.primitiveCount=objects.primitive_count;
        const VkAccelerationStructureBuildRangeInfoKHR* object_ranges=&object_range;
        cmd_build_acceleration(command,1,&object_info,&object_ranges);objects.needs_build=false;
    }
    vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,1,&built,0,nullptr,0,nullptr);
}

namespace {
enum class EffectLight { none, flash, fire, spark };
// Authored sprites that depict light. The original draws them as glow only.
EffectLight effect_light(std::string_view material) {
    std::string lower(material);
    for(auto& c:lower)c=char(std::tolower(static_cast<unsigned char>(c)));
    const auto has=[&](std::string_view word){return lower.find(word)!=std::string::npos;};
    if(has("smoke")||has("duman")||has("steam")||has("dust"))return EffectLight::none;
    if(has("particle_light")||has("lensflare")||has("explo")||has("patla"))return EffectLight::flash;
    if(has("fire")||has("flame")||has("alev")||has("ates"))return EffectLight::fire;
    if(has("spark")||has("particle_arc"))return EffectLight::spark;
    return EffectLight::none;
}
}
// Header, recovered lamps near the camera, then effect lights. Layout: baked_light.glsl.
void VulkanRenderer::State::update_level_lights(const RenderScene& scene) {
    gpu_lights.assign(6,{});
    light_counts[1]=light_counts[2]=light_counts[3]=0;
    if(capture_mode!=CaptureMode::ordinary||!scene.level||scene.level!=level||!settings.ray_tracing||
       !settings.rt_quality||!light_grid_buffer.handle)return;
    const auto& grid=scene.level->light_grid;
    const Vec3 origin=level_lights::grid_origin(grid);
    gpu_lights[0]={origin.x,origin.y,origin.z,light_floor.value};
    gpu_lights[1]={float(grid.spacing[0]),float(grid.spacing[1]),float(grid.spacing[2]),settings.ray_gi?settings.lighting_bounce:0.f};
    gpu_lights[2]={float(grid.dimensions[0]),float(grid.dimensions[1]),float(grid.dimensions[2]),light_floor.flat?1.f:0.f};
    if(level_sun)gpu_lights[3]={level_sun->direction.x,level_sun->direction.y,level_sun->direction.z,1.f};
    const Vec3 eye=finite(scene.camera.position)?scene.camera.position:Vec3{};
    struct Listed { float score;const Lamp* lamp; };
    std::vector<Listed> listed;
    const auto range_of=[](const Lamp& lamp){return std::clamp(std::sqrt(lamp.fit.intensity/0.03f),96.f,640.f);};
    const auto consider=[&](const Lamp& lamp) {
        const float distance=length(lamp.position-eye);
        if(distance>range_of(lamp)+1400)return;
        listed.push_back({lamp.fit.intensity/std::max(distance*distance,64.f*64.f),&lamp});
    };
    if(settings.ray_area_lights) {
        for(const auto& lamp:level_lamps)consider(lamp);
        for(const auto& instance:prepared_instances) {
            if(instance.world||instance.particle||instance.interface||!lamp_candidate(instance.material))continue;
            if(instance.frame_ordinal<scene.objects.size()&&!scene.objects[instance.frame_ordinal].bones.empty())continue;
            const Vec3 middle=(instance.part_bounds.minimum+instance.part_bounds.maximum)*0.5f;
            const Vec3 center=transform_point(instance.model,middle);
            if(!finite(center))continue;
            const auto cell=[](float v){return std::uint64_t(std::int64_t(std::floor(v/8))&0x1fffff);};
            const auto key=cell(center.x)|cell(center.y)<<21|cell(center.z)<<42;
            if(object_lamps.size()>8192)object_lamps.clear();
            const auto [slot,fresh]=object_lamps.try_emplace(key);
            if(fresh)
                if(const auto fit=level_lights::fit_light(*scene.level,center))
                {
                    const float size=length(instance.part_bounds.maximum-instance.part_bounds.minimum);
                    // The cage and housing around the lit face are separate parts of the same fixture.
                    slot->second=Lamp{center,std::clamp(size*0.25f,2.f,16.f),std::clamp(size+8,20.f,72.f),*fit};
                }
            if(slot->second){consider(*slot->second);++light_counts[1];}
        }
    }
    std::sort(listed.begin(),listed.end(),[](const Listed& a,const Listed& b){return a.score>b.score;});
    std::vector<const Lamp*> kept;
    for(const auto& entry:listed) {
        if(kept.size()==40)break;
        // A lamp object and the lit face inside it are the same baked light.
        if(std::any_of(kept.begin(),kept.end(),[&](const Lamp* other){return length(other->position-entry.lamp->position)<40;}))continue;
        kept.push_back(entry.lamp);
    }
    for(const auto* lamp:kept) {
        gpu_lights.push_back({lamp->position.x,lamp->position.y,lamp->position.z,lamp->radius});
        gpu_lights.push_back({lamp->fit.color.r,lamp->fit.color.g,lamp->fit.color.b,lamp->fit.intensity});
        gpu_lights.push_back({range_of(*lamp),0,lamp->clearance,0});
    }
    light_counts[2]=unsigned(kept.size());
    struct Effect { Vec3 position{};std::array<float,3> color{};float weight{},intensity{}; };
    std::vector<Effect> effects;
    if(settings.ray_dynamic_lights) {
        for(const auto& p:scene.particles) {
            const auto kind=effect_light(p.material);
            if(kind==EffectLight::none)continue;
            // An oversize sprite is one triangle around the same square.
            const Vec3 place=p.triangle?(p.triangle_positions[0]+p.triangle_positions[1]+p.triangle_positions[2])/3.f:p.position;
            if(!finite(place))continue;
            const float brightness=std::max(0.f,p.color[3])*(0.2126f*p.color[0]+0.7152f*p.color[1]+0.0722f*p.color[2]);
            const float extent=p.triangle?0.25f*length(cross(p.triangle_positions[1]-p.triangle_positions[0],p.triangle_positions[2]-p.triangle_positions[0])):p.size.x*p.size.y;
            const float area=std::clamp(extent,0.f,300.f*300.f);
            // Scene-linear light times squared distance: a full muzzle flash
            // reaches a wall 100 units away about as strongly as direct light.
            const float gain=kind==EffectLight::flash?8.f:kind==EffectLight::fire?1.2f:2.f;
            const float intensity=gain*brightness*area;
            if(!(intensity>1))continue;
            auto target=std::find_if(effects.begin(),effects.end(),[&](const Effect& e){return length(e.position/std::max(e.weight,1e-6f)-place)<56;});
            if(target==effects.end()){effects.emplace_back();target=effects.end()-1;}
            target->position=target->position+place*intensity;target->weight+=intensity;
            target->intensity+=intensity;
            for(unsigned k=0;k<3;++k)target->color[k]+=p.color[k]*intensity;
        }
        for(auto& e:effects) {
            e.position=e.position/e.weight;
            e.intensity=std::min(e.intensity,22000.f);
            const float peak=std::max({e.color[0],e.color[1],e.color[2],1e-6f});
            // The sprites are near white; real flame and powder light is warm.
            e.color={e.color[0]/peak,0.74f*e.color[1]/peak,0.42f*e.color[2]/peak};
        }
        std::sort(effects.begin(),effects.end(),[&](const Effect& a,const Effect& b) {
            const float da=length(a.position-eye),db=length(b.position-eye);
            return a.intensity/std::max(da*da,4096.f)>b.intensity/std::max(db*db,4096.f);
        });
        if(effects.size()>6)effects.resize(6);
        for(const auto& e:effects) {
            gpu_lights.push_back({e.position.x,e.position.y,e.position.z,6.f});
            gpu_lights.push_back({e.color[0],e.color[1],e.color[2],e.intensity});
            // Clearance: the weapon and hand holding a flash do not shadow it.
            gpu_lights.push_back({std::clamp(std::sqrt(e.intensity/0.02f),96.f,700.f),1,14,0});
        }
    }
    light_counts[3]=unsigned(effects.size());
    const unsigned switches=(settings.ray_shadows&&settings.ray_caster_shadows?1u:0u)|(settings.ray_area_lights?2u:0u)|
        (settings.ray_dynamic_lights?4u:0u);
    const float rays=settings.rt_quality<=1?1.f:settings.rt_quality==2?2.f:settings.rt_quality==3?4.f:settings.rt_quality==4?6.f:1.f;
    gpu_lights[4]={float(kept.size()),float(effects.size()),float(switches),rays};
    // Shadow edges keep one fixed pattern per pixel: nothing downstream
    // averages frames, so a moving pattern would shimmer. Only the offline
    // reference accumulates and wants a new phase per sample.
    gpu_lights[5]={settings.rt_quality==5?float(double(submission_serial%64u)*0.6180339887):0.f,0,0,0};
}

void VulkanRenderer::State::update_ray_parameters(const RenderScene& scene) {
    const bool ordinary=capture_mode==CaptureMode::ordinary;
    gpu_frame.flags[1]=ordinary&&settings.ray_tracing
        ? (settings.ray_shadows?1u:0u) | (scene.level&&settings.ray_ao?2u:0u) | (scene.level&&settings.ray_gi?4u:0u) | (scene.level&&settings.ray_contacts?8u:0u) : 0u;
    if((gpu_frame.flags[1]&4u)&&settings.ray_gi_second_bounce)gpu_frame.flags[1]|=64u;
    // Physical bounce needs the accumulated gather even with occlusion off: the
    // unfiltered fallback shoots the same few fixed directions from every pixel
    // and projects pinhole images of nearby characters onto walls and floors.
    if(((gpu_frame.flags[1]&2u)||(settings.rt_quality&&(gpu_frame.flags[1]&4u)))&&settings.ray_ao_filter) {
        if(images.size()>=image_descriptor_capacity)
            throw std::runtime_error("Temporal AO needs one additional sampled image descriptor");
        const bool valid=receiver_history_valid();
        // A frozen simulation seen from a frozen camera (pause, same-pose
        // captures) must repeat its last image exactly: the physical receiver
        // then keeps its stored estimate instead of adding a new sample.
        const bool still=valid&&settings.rt_quality&&ao_history.tick==tick_milliseconds&&
            ao_history.projection==view_projection;
        gpu_frame.ao_previous_projection=ao_history.projection;
        // Each new frame takes the next ray pattern; a repeated frozen frame
        // reuses the pattern of the frame it repeats, also for direct traces.
        gpu_frame.ao={std::uint32_t(images.size()),valid?(still?3u:1u):0u,valid?ao_history.phase+(still?0u:1u):0u,0u};
        gpu_frame.flags[1]|=32u;
    }
    // The physical path recovers lamps from the bake instead (update_level_lights):
    // adding a panel's direct light again would light the room twice.
    if(ordinary&&scene.level&&settings.ray_tracing&&settings.ray_area_lights&&!settings.rt_quality)gpu_frame.area_lights=area_lights;
    if(ordinary&&scene.level&&settings.ray_tracing&&settings.rt_quality) {
        if(settings.ray_area_lights)append_physical_lights(gpu_frame.area_lights,scene);
        gpu_frame.transport={unsigned(settings.rt_quality),unsigned(settings.rt_debug),
                             unsigned(settings.rt_samples),std::uint32_t(submission_serial)};
        gpu_frame.optics={settings.rt_radius,settings.sun_angle*std::numbers::pi_v<float>/180,
                          (sky_radii[0]>0||sky_radii[1]>0)?settings.sky_strength:0.f,settings.rt_volume?1.f:0.f};
        if(!(gpu_frame.flags[1]&32u))
            gpu_frame.ao_previous_projection=submission_serial&&camera_continuous()?ao_history.projection:view_projection;
        else if(!gpu_frame.ao[1])gpu_frame.ao_previous_projection=view_projection;
    }
    gpu_frame.flags[2]=ordinary&&settings.ray_tracing&&settings.ray_reflections&&original.reflections;
    gpu_frame.flags[3]=ordinary&&scene.level&&settings.virtual_light_enabled&&settings.ray_tracing;
    const float azimuth=settings.virtual_light_azimuth*std::numbers::pi_v<float>/180;
    const float elevation=settings.virtual_light_elevation*std::numbers::pi_v<float>/180;
    gpu_frame.light_direction={std::cos(azimuth)*std::cos(elevation),std::sin(azimuth)*std::cos(elevation),std::sin(elevation),1};
    gpu_frame.light_color={settings.virtual_light_red,settings.virtual_light_green,settings.virtual_light_blue,settings.virtual_light_strength};
    // An invalid borrowed camera is not allowed to poison otherwise finite AS
    // bounds; its reflection incident is rejected in the shader, raster unchanged.
    Vec3 minimum=finite(scene.camera.position)?scene.camera.position:Vec3{},maximum=minimum;
    for(const auto& ray_instance:gpu_ray_instances) {
        const auto& bounds=blas[frame_index][ray_instance.mapping[0]].admitted_bounds;
        minimum.x=std::min(minimum.x,bounds.minimum.x);minimum.y=std::min(minimum.y,bounds.minimum.y);minimum.z=std::min(minimum.z,bounds.minimum.z);
        maximum.x=std::max(maximum.x,bounds.maximum.x);maximum.y=std::max(maximum.y,bounds.maximum.y);maximum.z=std::max(maximum.z,bounds.maximum.z);
    }
    const double dx=double(maximum.x)-minimum.x,dy=double(maximum.y)-minimum.y,dz=double(maximum.z)-minimum.z;
    const double extent=std::max(1.0,std::sqrt(dx*dx+dy*dy+dz*dz)*1.01);
    if(!std::isfinite(extent)||extent>std::numeric_limits<float>::max())throw std::runtime_error("Vulkan RT admitted world exceeds finite ray extent");
    gpu_frame.light_direction[3]=static_cast<float>(extent);
    // Local float ULP offset is added in the shader; this is the absolute floor only.
    gpu_frame.quality[3]=0.0001f;
    update_level_lights(scene);
}
} // namespace pusu

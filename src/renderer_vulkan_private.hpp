#pragma once

#include "renderer_vulkan.hpp"
#include "fsr_vk.hpp"
#include <chrono>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <tuple>
#include <optional>
#include <mutex>
#include <thread>
#include "renderer_vulkan_cache.hpp"
#include "renderer_shared.hpp"
#include "renderer_cube_cache.hpp"
#include "level_lights.hpp"
#include "present_dump.hpp"
#include "loading_trace.hpp"
#include <vulkan/vulkan.h>
#include <cstddef>
#include <limits>
#include <unordered_map>

namespace pusu::vk_detail {
inline constexpr std::uint32_t invalid_id=std::numeric_limits<std::uint32_t>::max();
enum class CaptureMode : std::uint32_t { ordinary, cube, history, loading };
struct Buffer {
    VkBuffer handle{};VkDeviceMemory memory{};VkDeviceSize size{},allocation_size{};
    void* mapped{};VkDeviceAddress address{};bool coherent{};
};
struct BufferRange { VkBuffer buffer{};VkDeviceSize offset{},size{};VkDeviceAddress address{}; };
struct Image {
    VkImage handle{};VkDeviceMemory memory{};VkImageView view{};
    VkFormat format{VK_FORMAT_UNDEFINED};VkExtent2D extent{};
    std::uint32_t mip_levels{1},layers{1};VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
};
struct Target {
    Image color,resolve,depth;VkRenderPass render_pass{};VkFramebuffer framebuffer{};
    VkExtent2D extent{};VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
};
struct UploadBlock { Buffer buffer;VkDeviceSize used{}; };
struct SceneTable {
    Buffer buffer;
    std::unique_ptr<std::byte[]> previous;
    std::size_t valid{};
};
struct FrameSlot {
    VkQueryPool timestamps{};
    bool timed{};
    VkFence fence{};VkSemaphore acquired{};
    VkCommandPool pool{};VkCommandBuffer command{};
    VkDescriptorPool descriptors{};
    std::vector<UploadBlock> uploads;
    std::array<SceneTable,13> scene_tables; // indexed by material descriptor binding
    std::vector<Buffer> retired_buffers;
    std::vector<Image> retired_images;
    std::vector<VkAccelerationStructureKHR> retired_acceleration;
    std::vector<VkPipeline> retired_pipelines;
    std::uint64_t serial{};bool submitted{},recording{};
};
struct SwapImage {
    VkImage handle{};VkImageView view{};VkImageLayout layout{VK_IMAGE_LAYOUT_UNDEFINED};
    VkFence in_flight{};VkFramebuffer framebuffer{};
    VkSemaphore complete{}; // presentation semaphore reuse follows acquisition of this image, not only frame fence
};
// std430 raw-word vertex storage avoids vec3 padding: fourteen float DWORDs.
static_assert(sizeof(RenderVertex)==56);
static_assert(offsetof(RenderVertex,position)==0&&offsetof(RenderVertex,uv)==12&&
              offsetof(RenderVertex,light_uv)==20&&offsetof(RenderVertex,normal)==28&&offsetof(RenderVertex,color)==40);
// Every shader table member is a mat4/vec4/uvec4, never a compiler enum/bool.
struct alignas(16) GpuPass {
    Matrix tc_matrix{render_identity};
    std::array<float,4> constant_color{1,1,1,1};
    std::array<std::uint32_t,4> binding{}; // image ID, sampler ID, cube flag, tcGen (0 base/1 LM/2 env/3 cube)
    std::array<std::uint32_t,4> modes{}; // RGB (0 constant/1 vertex/3 entity), alpha (0 none/1 GT0/2 LT128/3 GE128/4 EQ0), flags, source mode
    std::array<std::uint32_t,4> blend{}; // MaterialBlendFactor source/dest, depth (test bit0/write bit1/equal bit2), MaterialCull
    std::array<float,4> parameters{}; // polygon offset/ray LOD, or font cell sample bounds when flag64
    std::array<float,4> pbr{};
};
// Pass flags: UI=1, legacy UV clamp=2, fog=4, eligible RT cube=8,
// new-light base contribution=16. Original cube-option/capture exclusion omits the draw entirely.
// UI font-cell sample bounds=64; no world/RT pass sets this flag.
struct alignas(16) GpuInstance {
    Matrix model{render_identity};
    std::array<float,12> normal_matrix{}; // three padded columns (inverse transpose), .w=0
    std::array<float,4> entity_color{1,1,1,1};
    std::array<std::uint32_t,4> ranges{}; // first pass/count, reserved zero, expanded original triangle base
    std::array<std::uint32_t,4> metadata{}; // geometry ID, coverage ID, lightmap image ID, flags
};
struct alignas(16) GpuTriangle {
    std::array<std::uint32_t,4> vertices{}; // local vertex IDs a,b,c; instance ID
    std::array<std::uint32_t,4> source{}; // original primitive ordinal, vertex stride in words, low/high vertex BDA
};
struct alignas(16) GpuRayInstance {
    std::array<std::uint32_t,4> mapping{}; // prepared instance ID, first BLAS-ordered triangle, count, reserved
};
struct alignas(16) GpuCoverage {
    std::array<std::uint32_t,4> passes{}; // first coverage-pass table index/count, MaterialCull, classification
};
struct alignas(16) GpuAreaLight {
    std::array<float,4> center_area{},normal{},color{},axis_u{},axis_v{};
};
// Five visible emissive windows in the largest retail set.
using AreaLights=std::array<GpuAreaLight,8>;
struct alignas(16) GpuFrame {
    Matrix view{render_identity},view_projection{render_identity};
    std::array<float,4> camera_time{},fog_color{},fog_parameters{}; // fog start/end/density/mode
    std::array<float,4> light_direction{},light_color{}; // direction.xyz/ray extent; RGB/strength
    std::array<float,4> quality{}; // half raster height, subpixel step, reserved, scale-aware ray epsilon
    std::array<std::uint32_t,4> flags{}; // HDR, visibility mask, reflections, enhanced light
    AreaLights area_lights{};
    Matrix ao_previous_projection{render_identity};
    std::array<std::uint32_t,4> ao{}; // image index, history valid, phase, reserved
    std::array<std::uint32_t,4> transport{};
    std::array<float,4> optics{};
};
struct DrawPush { std::uint32_t instance{},pass{},flags{},history_layer{}; };
struct FsrInputPush {
    DrawPush draw{};
    Matrix previous_projection{};
    std::array<float,2> clip_jitter{};
    VkDeviceAddress previous_positions{};
};
static_assert(sizeof(FsrInputPush)==96&&offsetof(FsrInputPush,previous_positions)==88);
struct FsrPose {
    std::uint32_t geometry{};
    std::uint64_t topology{};
    std::vector<Vec3> positions;
};
static_assert(sizeof(GpuPass)==160&&sizeof(GpuInstance)==160&&sizeof(GpuTriangle)==32&&
              sizeof(GpuRayInstance)==16&&sizeof(GpuCoverage)==16&&sizeof(GpuAreaLight)==80&&sizeof(GpuFrame)==992&&sizeof(DrawPush)==16);
struct GeometryIdentity {
    std::uint64_t generation{},object{},geometry_generation{},pose_revision{};
    std::uint32_t part{},surface{invalid_id};bool transient{};
    bool operator==(const GeometryIdentity&) const=default;
};
struct DrawGeometry {
    GeometryIdentity identity;
    Primitive primitive{Primitive::triangles};VkIndexType index_type{VK_INDEX_TYPE_UINT16};
    Buffer vertices,indices;BufferRange final_vertices,index_range;
    // Backend-owned CPU final pose/deform output; AS sees the same bytes as raster.
    std::vector<RenderVertex> rest_pose,final_pose,scratch;
    std::vector<std::uint16_t> indices16;
    std::vector<std::uint32_t> indices32;
    std::uint32_t vertex_count{},index_count{},material{},instance{},coverage{invalid_id};
    std::uint32_t last_seen{};
    Bounds bounds{};bool dynamic{},camera_dependent{},world{},sky{},overlay{};
    std::uint64_t topology_signature{},payload_signature{},last_submission{};
    // Immutable object meshes: the uploaded contents, the last prepare that saw the mesh,
    // and whether it has since left the scene (kept for reuse, see prepare_resources).
    std::uint64_t content_signature{},present_revision{};bool absent{};
};
struct PassMaterial {
    std::array<float,4> pbr{};
    std::vector<MaterialPass> passes; // owned finalized original stack, not reparsed/depth-refinalized
    std::vector<std::uint32_t> image_ids;
    std::vector<std::vector<std::uint32_t>> animation_ids;
    std::vector<MaterialDeform> deforms;
    MaterialCull cull{MaterialCull::back};MaterialLightGrid lightgrid{MaterialLightGrid::off};
    MaterialSort sort{MaterialSort::opaque};MaterialSky sky{MaterialSky::none};
    float polygon_offset{},surface_light{};bool mipmaps{},picmip{},compression{},fog{};
    std::string name;std::uint64_t signature{},prepared_revision{};
};
struct PreparedInstance {
    std::uint32_t geometry{},material{},first_pass{},pass_count{},coverage{invalid_id};
    Matrix model{render_identity};std::array<float,4> color{1,1,1,1};
    std::int32_t lightmap_selector{-1};std::uint32_t lightmap{invalid_id};
    std::uint64_t lighting_id{};std::uint32_t frame_ordinal{};
    Bounds root_bounds{},part_bounds{};Matrix culling_transform{render_identity};
    bool has_root{},has_culling{},culling_enabled{},frustum_cull{},visible{},world{},particle{},interface{};
    bool skinned{};
};
struct ObjectLighting {
    const Mesh* mesh{};std::uint64_t geometry_generation{},prepared{},pose_revision{};
    std::vector<Vec3> positions,normals;
    std::vector<std::array<std::uint8_t,4>> colors;
    Vec3 origin{};Matrix transform{};MaterialLightGrid mode{MaterialLightGrid::off};bool valid{};
};
struct ImageResource {
    Image image;std::string name;MaterialTextureKind kind{MaterialTextureKind::none};
    bool mipmaps{},picmip{},compression{},capture{},center_set{},font{};
    Vec3 center{};std::uint64_t signature{},last_submission{};
    std::uint64_t used_generation{}; // Last scene generation that admitted or looked up this texture.
    std::uint64_t cube_bytes{}; // Signature of the cached six faces last uploaded whole (0: captured or none).
    std::unique_ptr<VideoTexture> video;std::vector<std::uint8_t> pixels;
    double timestamp{-std::numeric_limits<double>::infinity()};
};
struct Coverage {
    enum class Kind : std::uint32_t { excluded,opaque,cutout,stack };
    Kind kind{Kind::excluded};
    bool unconditional_depth{};
    std::vector<std::uint32_t> pass_ordinals;
    MaterialCull cull{MaterialCull::back};std::string exclusion;
};
struct PipelineKey {
    VkRenderPass render_pass{};VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    Primitive primitive{Primitive::triangles};MaterialCull cull{MaterialCull::back};
    MaterialBlendFactor source{MaterialBlendFactor::one},destination{MaterialBlendFactor::zero};
    bool blend{},depth_test{},depth_write{},equal{},interface{},hdr{},rays{},fsr_input{},physical{},early{},guide{},depth_only{},indirect_only{};
    bool water{}; // enhanced water surface: shaders/vulkan/water.glsl
    float polygon_offset{};
    bool operator==(const PipelineKey&) const=default;
};
struct PipelineRecord { PipelineKey key;VkPipeline pipeline{}; };
// Persistent AS ranges belong to one fence-retired slot, not its resettable uploads.
struct AccelerationArena {
    std::vector<UploadBlock> blocks;
    std::vector<BufferRange> available;
};
struct Acceleration {
    VkDeviceSize scratch_offset{},update_scratch{};
    VkAccelerationStructureKHR handle{};BufferRange storage,indices;
    BufferRange vertex_range;VkDeviceAddress address{};std::vector<std::uint32_t> admitted_to_original;
    std::uint64_t topology_signature{},vertex_signature{};
    Bounds admitted_bounds{};Matrix admission_model{render_identity};
    std::uint64_t source_payload{},source_topology{},generation{},rejected_nonfinite{},rejected_degenerate{},unsupported_attributes{};
    std::uint32_t index_count{};Primitive primitive{};VkIndexType index_type{};
    std::uint32_t geometry{},primitive_count{},vertex_count{};bool admission_valid{},needs_build{},update_pending{};
};
struct RayCoverageStats {
    std::uint64_t admitted_triangles{},nonfinite_triangles{},degenerate_triangles{},invalid_instances{},
                  excluded_geometry{},unsupported_hit_attributes{};
};
struct History {
    Image image;Target target,display_target;VkImageView layer_view{};
    std::uint32_t side{},write{},warmup{},order{},tick{};std::uint64_t effect_serial{};
};
struct ShaderModules {
    VkShaderModule physical{},opaque{},guide{};
    VkShaderModule fsr_inputs_vertex{},fsr_inputs_fragment{};
    VkShaderModule material_vertex{},material_fragment{},material_ray_fragment{},fullscreen_vertex{},post_fragment{},history_fragment{};
};
} // namespace pusu::vk_detail

namespace pusu {
struct VulkanRenderer::State {
    using LevelProgress=Renderer::LevelProgress;
    SDL_Window* window{};AssetStore& assets;MaterialLibrary& materials;Settings settings;
    OriginalGraphicsOptions original;VulkanCapabilities capabilities;
    VkInstance instance{};VkSurfaceKHR surface{};VkPhysicalDevice physical{};VkDevice device{};
    vk_detail::PipelineCache pipeline_cache;
    VkPhysicalDeviceProperties properties{};VkPhysicalDeviceMemoryProperties memory_properties{};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR acceleration_properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    std::uint32_t graphics_family{},present_family{};VkQueue graphics_queue{},present_queue{};
    VkSwapchainKHR swapchain{};VkFormat swap_format{VK_FORMAT_UNDEFINED},depth_format{VK_FORMAT_UNDEFINED};
    VkColorSpaceKHR color_space{VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};VkPresentModeKHR present_mode{VK_PRESENT_MODE_FIFO_KHR};
    VkExtent2D extent{},requested_extent{};VkSampleCountFlagBits samples{VK_SAMPLE_COUNT_1_BIT};
    std::vector<vk_detail::SwapImage> swap_images;
    std::array<vk_detail::FrameSlot,2> frames;
    // Diagnostic (PUSU_PRESENT_DUMP): a thumbnail of each swapchain composition, read when its slot retires.
    struct PresentDumpSlot { vk_detail::Image image; vk_detail::Buffer buffer; std::uint32_t seq{}; PresentKind kind{}; bool pending{}; };
    std::array<PresentDumpSlot,2> present_dumps;
    std::vector<std::uint32_t> swap_dump_seq;
    void record_present_dump(VkCommandBuffer,vk_detail::Image& source);
    void collect_present_dump(unsigned slot);
    std::uint64_t timestamp_mask{};
    struct GpuCsv;
    std::unique_ptr<GpuCsv> gpu_csv;
    bool timing{};
    std::vector<double> gpu_times;
    VkCommandPool immediate_pool{};VkCommandBuffer immediate_command{};VkFence immediate_fence{};
    bool immediate_recording{};
    std::uint32_t frame_index{},image_index{};std::uint64_t submission_serial{},completed_serial{};
    bool recreate_pending{},acquired{},frame_rendered{},presented{},resources_dirty{},rt_supported{},rt_enabled{},preparing_level{};
    std::uint32_t window_service_tick{};
    vk_detail::CaptureMode capture_mode{vk_detail::CaptureMode::ordinary};
    vk_detail::Target scene_target,composition_target,output_target,blur_targets[2],cube_target;
    std::unique_ptr<Fsr3Upscaler> fsr;
    vk_detail::Image fsr_output,fsr_interpolated;
    vk_detail::Target fsr_hudless,fsr_generated_target;
    std::array<float,2> fsr_offset{};
    bool fsr_reset{},fsr_valid{},generated_pending{},fsr_color_changed{};
    std::uint64_t fsr_index{},fsr_generation{};
    float fsr_frame_ms{},fsr_fov{};
    std::chrono::steady_clock::time_point fsr_clock{},generated_presented{};
    // Frame generation pacing. The interpolated midpoint is presented as soon as it is submitted;
    // the native image that follows is handed to a pacing thread, which waits until the GPU has
    // finished the pair and presents it half a native interval later. FIFO alone would show the
    // two images on consecutive refreshes whenever the game renders below half the refresh rate.
    // Rendering of the next frame continues meanwhile; the main thread waits only before its next
    // presentation (flush_paced), so presentation order is kept. queue_mutex serialises every
    // queue submission, presentation, swapchain image acquire and device idle wait: the queues
    // (which may be one queue) and the swapchain need external synchronization. Swapchain
    // creation and destruction run only after the pacing thread is idle (flush_paced/wait_paced).
    struct PacedPresent {
        VkSwapchainKHR swapchain{};std::uint32_t image{};VkSemaphore wait{};VkFence done{};
        bool pending{};VkResult result{VK_SUCCESS};std::chrono::steady_clock::time_point ready{},queued{};
        bool keep{},display{};std::chrono::nanoseconds gap{};std::uint64_t copy_value{}; // presentation keepalive of this image
    };
    std::mutex queue_mutex,pacer_mutex;
    std::mutex swapchain_mutex; // every acquire and present (presents take queue_mutex too)
    std::mutex hold_queue_mutex; // the keepalive's own queue (device idle waits take it too)
    std::condition_variable pacer_signal;
    std::thread pacer;
    PacedPresent paced;
    bool pacer_stop{};
    double pacer_period_ms{}; // smoothed native interval, from GPU completion of each pair (pacing thread only)
    std::chrono::steady_clock::time_point pacer_previous{},paced_native{},paced_ready{};
    void flush_paced();void pacer_loop();
    // VK_KHR_present_id/present_wait (when the device has both): every presentation carries an id,
    // allocated under swapchain_mutex right before its vkQueuePresentKHR so ids rise in presentation
    // order; last_present_id is the newest on `swapchain`. The keepalive paces repeats on them.
    bool present_ids{};PFN_vkWaitForPresentKHR wait_for_present{};
    std::uint64_t next_present_id{},last_present_id{}; // swapchain_mutex
    // Diagnostic (PUSU_LOADING_LOG): a waiter thread traces "shown id=N kind=K" when
    // vkWaitForPresentKHR reports it on screen.
    struct PresentWaiter {
        bool enabled{};
        std::thread thread;std::mutex mutex;std::condition_variable signal;bool stop{};
        // chain, id, kind, hold_read_timeline value the image's copy signals (0: none), present call time
        std::deque<std::tuple<VkSwapchainKHR,std::uint64_t,char,std::uint64_t,std::chrono::steady_clock::time_point>> queue;VkSwapchainKHR waiting{};
    } shown;
    struct PresentTag { VkPresentIdKHR info{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};std::uint64_t id{}; };
    void tag_present(VkPresentInfoKHR&,PresentTag&);         // under swapchain_mutex, before vkQueuePresentKHR
    bool wait_displayed(std::chrono::nanoseconds limit);     // keepalive thread: the one before the newest on screen
    void note_shown(VkSwapchainKHR,const PresentTag&,char kind,std::uint64_t gpu_value=0); // after a successful one
    void forget_shown(VkSwapchainKHR) noexcept;               // before that swapchain is destroyed
    void shown_loop();
    // Presentation keepalive. With adaptive sync (KWin turns VRR on for fullscreen windows) a refresh
    // rate below the panel's range (48 Hz on the owner's) shows as brightness flicker. Loads present
    // their picture only at progress steps and then block for seconds; slow gameplay can sit at the
    // floor. With `keepalive` > 0, record_output_to_swapchain copies each composed (non-interpolated)
    // image into hold.image, and whenever no presentation (main, pacing thread or this one) follows
    // within max_gap of the last, this thread presents that copy again. It runs beside the main
    // thread's next frame: it touches only swapchain images it acquired, its own command buffers,
    // fences and semaphores and hold.image; queue work and the swap image state it hands back are
    // under queue_mutex. Repeats never overtake a native image waiting for its paced presentation.
    struct LoadingHold {
        std::thread thread;std::mutex mutex;std::condition_variable signal;
        bool busy{},stop{};
        VkResult result{VK_SUCCESS};
        vk_detail::Image image;bool valid{};
        std::chrono::nanoseconds max_gap{};std::chrono::steady_clock::time_point last{};std::uint64_t presents{};
        bool display{}; // max_gap is the display refresh: repeat on display feedback (present_ids), not a clock
        std::uint64_t copy_value{}; // hold_copied_timeline value the held image needs
        std::uint64_t dated{};      // `presents` whose deadline is already dated from GPU completion
        VkCommandPool pool{};
        std::array<VkCommandBuffer,3> commands{};std::array<VkFence,3> fences{};std::array<VkSemaphore,3> acquired{};
        std::array<bool,3> submitted{};unsigned next{};
        std::uint32_t source_seq{}; // diagnostic: PUSU_PRESENT_DUMP sequence of the held picture
        // Diagnostic (PUSU_LOADING_LOG): when the repeat was due and when the thread woke for it.
        std::chrono::steady_clock::time_point diag_due{},diag_woke{};ThreadSched diag_sched{};
    } hold;
    bool hold_supported{};
    // Keepalive queue: a compute family that can present, so repeats run beside long graphics work
    // (uploads, cube capture, a slow frame). Swapchain and hold.image are then shared concurrently;
    // timeline semaphores order the copies: main's copy into hold.image signals hold_copied_value,
    // a repeat waits for the value of the image it repeats and signals hold_read_value, and main's
    // next copy waits for every repeat issued so far. Without such a family repeats use the graphics
    // queue and need neither.
    std::uint32_t hold_family{vk_detail::invalid_id};VkQueue hold_queue{};
    VkSemaphore hold_copied_timeline{},hold_read_timeline{};
    std::uint64_t hold_copied_value{};std::atomic<std::uint64_t> hold_read_value{};
    bool hold_copy_recorded{}; // the recording frame copies into hold.image (submit_frame signals it)
    bool hold_separate() const noexcept { return hold_family!=vk_detail::invalid_id&&hold_family!=graphics_family; }
    bool output_holds_frame{}; // output_target still holds the last composed native image
    bool render_held_frame();
    std::chrono::nanoseconds keepalive{},hold_gap{}; // requested; in effect for the last composed image
    bool keepalive_display{},hold_display{};         // same, display_rate
    bool hold_copied{};                              // the last composed image was copied to hold.image
    std::atomic<bool> hold_running{};
    void ensure_hold_objects();void note_present(std::optional<bool> copied,std::chrono::nanoseconds gap,std::uint64_t copy_value=0,bool display=false) noexcept;
    void pause_hold() noexcept;void take_hold_result() noexcept;void wait_hold_submissions() noexcept;void hold_loop();VkResult present_hold(std::uint64_t copy_value);
    void record_hold_copy(VkCommandBuffer);
    VkResult wait_shared_fence(VkFence); // another thread's fence on a swapchain image
    FrameCounts frame_counts{};
    void prepare_fsr(const RenderScene&);
    void record_fsr(VkCommandBuffer);
    void record_interpolation(VkCommandBuffer,std::span<const InterfaceQuad>);
    bool present_one(VkFence paced_after=VK_NULL_HANDLE);
    void wait_paced() noexcept;
    VkResult acquire_image(VkSemaphore signal);
    vk_detail::Target* active_target{};
    vk_detail::Target fsr_inputs_target;
    vk_detail::Image fsr_reactive;
    bool fsr_active{};
    struct FsrMotion {
        Matrix projection{},previous_projection{};
        std::uint64_t serial{},generation{};
        std::unordered_map<std::uint64_t,vk_detail::FsrPose> previous,current;
        std::vector<VkDeviceAddress> positions;
        std::array<float,2> clip_jitter{};
    } fsr_motion;
    void create_fsr_inputs(VkExtent2D world);
    void destroy_fsr_inputs() noexcept;
    void prepare_fsr_inputs(std::array<float,2> jitter,bool reset);
    void record_fsr_inputs(VkCommandBuffer,const RenderScene&);
    void commit_fsr_inputs();
    vk_detail::History history;
    struct AoHistory {
        vk_detail::Target targets[2];
        RenderCamera camera;
        Matrix projection{render_identity};
        std::uint32_t write{},phase{},tick{};
        bool valid{};
    } ao_history;
    vk_detail::Target previous_scene;
    bool store_scene{},previous_scene_valid{};
    void record_scene_history(VkCommandBuffer);
    bool camera_continuous() const;
    bool receiver_history_valid() const { return ao_history.valid&&camera_continuous(); }
    // The filtered receiver (ao_history) serves filtered AO and, with a physical lighting
    // quality, the bounce gather even with occlusion off (update_ray_parameters flag 32).
    // live settings hook: one test for target creation and for live setting changes.
    bool needs_receiver(const Settings& s) const { return rt_enabled&&s.ray_ao_filter&&(s.ray_ao||(s.rt_quality&&s.ray_gi)); }
    VkRenderPass output_render_pass{};VkSampler post_sampler{},history_sampler{},guide_sampler{};
    struct ExposureHistory {
        vk_detail::Target meter,stops[2];
        std::uint64_t generation{};
        std::uint32_t current{},tick{};
        bool valid{};
    } exposure;
    VkPipelineLayout material_layout{},post_layout{};
    VkDescriptorSetLayout material_descriptors{},post_descriptors{};
    vk_detail::ShaderModules shaders;
    std::vector<vk_detail::PipelineRecord> pipelines;
    bool ray_pipelines_ready{};
    VkPipeline post_pipeline{},history_pipeline{},blur_pipeline{},swap_pipeline{};
    std::array<VkSampler,18> samplers{};VkSampler font_sampler{};
    std::uint32_t image_descriptor_capacity{},raster_frame_ordinal{};
    CubeCachePublisher cube_publisher; // Background private cube cache writes.
    std::vector<vk_detail::ImageResource> images;
    std::vector<VkDescriptorImageInfo> descriptor_images_2d,descriptor_images_cube;
    vk_detail::Buffer immediate_staging;
    std::vector<std::uint8_t> image_upload_pixels,image_upload_encoded;
    std::vector<VkBufferImageCopy> image_upload_regions;
    std::unordered_map<std::string,std::uint32_t,RenderNameHash,RenderNameEqual> image_names,font_atlases;
    std::unordered_map<std::string,std::array<std::uint32_t,2>,ShaderNameHash,ShaderNameEqual> named_material_ids;
    std::unordered_map<const Material*,std::uint32_t> material_ids;
    std::unordered_map<const Mesh*,std::uint32_t> mesh_ids;
    std::unordered_map<std::uint64_t,std::vector<vk_detail::ObjectLighting>> object_lighting;
    std::vector<vk_detail::ObjectLighting> transient_lighting;
    std::vector<vk_detail::PassMaterial> pass_materials;
    std::vector<vk_detail::Coverage> material_coverage;
    std::vector<vk_detail::DrawGeometry> geometry;
    std::vector<std::uint32_t> dynamic_geometry_ids;
    std::vector<RenderVertex> world_vertices;vk_detail::Buffer world_vertex_buffer;
    vk_detail::Buffer world_index_buffer,patch_index_buffer;
    vk_detail::Buffer interface_index_buffer,particle_triangle_index_buffer;
    std::vector<std::uint32_t> interface_geometry;
    std::vector<vk_detail::PreparedInstance> prepared_instances;
    std::vector<vk_detail::Coverage> coverage;
    std::vector<std::uint32_t> capture_images,lightmap_images,world_order,world_geometry;
    std::vector<CullingBounds> world_bounds;
    std::vector<unsigned> leaf_culls,node_culls;
    std::vector<std::int32_t> node_parents,leaf_parents;
    std::vector<std::uint32_t> surface_stamps,node_stamps,leaf_stamps;
    std::array<Vec3,2> sky_centers{};std::array<float,2> sky_radii{};
    const Level* level{};std::uint64_t generation{std::numeric_limits<std::uint64_t>::max()},prepare_revision{},pose_revision{};
    std::string reflection_path;bool reflections_pending{};int capture_display_height{1};
    RenderCamera camera;RenderFog fog;double seconds{};std::uint32_t tick_milliseconds{},frame_stamp{};
    Matrix view_projection{render_identity};ModelFrustum frustum;
    std::vector<vk_detail::GpuPass> gpu_passes;
    std::vector<vk_detail::GpuInstance> gpu_instances;
    std::vector<vk_detail::GpuTriangle> gpu_triangles;
    std::vector<vk_detail::GpuRayInstance> gpu_ray_instances;
    std::vector<vk_detail::GpuCoverage> gpu_coverage;
    std::vector<std::uint32_t> coverage_passes;
    vk_detail::GpuFrame gpu_frame;
    vk_detail::AreaLights area_lights{};
    vk_detail::BufferRange frame_range,passes_range,instances_range,ray_instances_range,triangles_range,coverage_range,coverage_passes_range;
    // Light recovered from the level's bake (binding 11: packed light grid,
    // binding 12: header + lamps + effect lights rebuilt every frame).
    // clearance: rays toward the lamp stop short of its own fixture.
    struct Lamp { Vec3 position;float radius{},clearance{};level_lights::Fit fit; };
    vk_detail::Buffer light_grid_buffer;
    vk_detail::BufferRange lights_range;
    std::vector<std::array<float,4>> gpu_lights;
    std::vector<Lamp> level_lamps;
    std::unordered_map<std::uint64_t,std::optional<Lamp>> object_lamps;
    level_lights::Floor light_floor;
    std::optional<level_lights::Sun> level_sun;
    std::array<unsigned,4> light_counts{}; // level lamps, object lamps, listed this frame, effect lights
    void prepare_level_lights(const Level&);
    bool lamp_candidate(std::uint32_t material) const;
    void update_level_lights(const RenderScene&);
    VkDescriptorSet active_material_set{};
    std::array<std::vector<vk_detail::Acceleration>,2> blas;
    // Per BLAS: geometry id << 32 | which instance of that geometry (see prepare_acceleration).
    std::array<std::vector<std::uint64_t>,2> blas_keys;
    // prepare_acceleration's reused scratch for the BLAS remap (no per-frame allocation).
    std::vector<std::uint64_t> blas_next_keys;
    std::vector<std::uint32_t> blas_occurrences; // per geometry id, zero between frames
    std::unordered_map<std::uint64_t,std::uint32_t> blas_previous;
    std::vector<vk_detail::Acceleration> blas_next;
    std::array<vk_detail::Acceleration,2> tlas;
    std::array<vk_detail::Buffer,2> tlas_instances;
    // Characters and props only (binding 13): object-shadow rays never walk the level.
    std::array<vk_detail::Acceleration,2> object_tlas;
    std::array<vk_detail::Buffer,2> object_tlas_instances;
    std::array<std::vector<VkAccelerationStructureInstanceKHR>,2> object_build_instances;
    std::array<vk_detail::Buffer,2> acceleration_scratch;
    std::array<vk_detail::AccelerationArena,2> acceleration_storage,acceleration_indices;
    std::array<std::vector<VkAccelerationStructureInstanceKHR>,2> ray_build_instances;
    vk_detail::RayCoverageStats ray_coverage;
    PFN_vkCreateAccelerationStructureKHR create_acceleration{};
    PFN_vkDestroyAccelerationStructureKHR destroy_acceleration{};
    PFN_vkGetAccelerationStructureBuildSizesKHR acceleration_build_sizes{};
    PFN_vkCmdBuildAccelerationStructuresKHR cmd_build_acceleration{};
    PFN_vkGetAccelerationStructureDeviceAddressKHR acceleration_address{};

    // Lifecycle owner: all queue submission, frame-slot reuse, memory ownership and public forwards.
    State(SDL_Window*,AssetStore&,MaterialLibrary&,const Settings&);
    ~State();
    void initialize_device();void destroy_device() noexcept;
    void recreate_swapchain();void destroy_swapchain() noexcept;
    void validate_settings(const Settings&) const;
    void resize(int,int);void apply_settings(const Settings&);void apply_original_options(const OriginalGraphicsOptions&);
    bool begin_frame(bool continuation=false);void submit_frame();bool present();void wait_idle();
    void retire_frame(vk_detail::FrameSlot&);
    void service_window();
    VkCommandBuffer begin_commands();void finish_commands(VkCommandBuffer,bool wait);
    std::uint32_t memory_type(std::uint32_t bits,VkMemoryPropertyFlags required,VkMemoryPropertyFlags preferred=0) const;
    vk_detail::Buffer create_buffer(VkDeviceSize,VkBufferUsageFlags,VkMemoryPropertyFlags,bool address=false);
    void destroy_buffer(vk_detail::Buffer&) noexcept;
    vk_detail::BufferRange upload_bytes(std::span<const std::byte>,VkDeviceSize alignment,VkBufferUsageFlags);
    void flush_buffer(const vk_detail::Buffer&,VkDeviceSize offset,VkDeviceSize size);
    vk_detail::Image create_image(VkExtent2D,VkFormat,VkImageUsageFlags,VkSampleCountFlagBits=VK_SAMPLE_COUNT_1_BIT,
                                 std::uint32_t layers=1,std::uint32_t mip_levels=1,bool cube=false,
                                 std::span<const std::uint32_t> shared_families={});
    void destroy_image(vk_detail::Image&) noexcept;
    void transition_image(VkCommandBuffer,vk_detail::Image&,VkImageLayout,VkPipelineStageFlags,VkAccessFlags,VkPipelineStageFlags,VkAccessFlags);
    void readback(std::span<std::uint8_t>,std::size_t row_pitch,bool ao=false,bool generated=false);
    void render(const RenderScene&,std::span<const InterfaceQuad>);void render_loading(std::span<const InterfaceQuad>);

    // Raster owner: source admission and owned final geometry/material tables for every submitted view.
    void initialize_raster();void destroy_raster() noexcept;void refresh_samplers();
    void begin_generation(std::uint64_t,const Level*);
    void retain_named_textures(bool retain);
    void prepare_resources(const RenderScene&,std::span<const InterfaceQuad>);
    void prepare_interface_resources(std::span<const InterfaceQuad>);
    void preload(std::span<const Material* const>,std::span<const InterfaceQuad>,std::span<const Mesh* const>);
    // A scene mesh's draw geometry: CPU copy, and device buffers unless it is generated geometry.
    void admit_mesh(vk_detail::DrawGeometry&,const Mesh&,std::uint64_t geometry_generation);
    struct Predecoded { SurfacePtr surface{nullptr,SDL_FreeSurface}; DecodedLayout layout; };
    std::unordered_map<std::string,Predecoded> predecoded; // preload's worker-decoded images, consumed by admit_texture
    void prepare_level_resources(const Level&,std::uint64_t,LevelProgress,void*);
    void mark_world_visibility();
    void prepare_frame_geometry(const RenderScene&);
    void prepare_frame_tables();
    void record_world_entities(VkCommandBuffer,const RenderScene&,vk_detail::CaptureMode);
    void record_interface(VkCommandBuffer,std::span<const InterfaceQuad>,bool capture_only=false);
    void upload_material_tables(VkCommandBuffer);
    void bind_material_tables(VkImageView ao);
    std::uint32_t admit_material(const Material&);
    std::uint32_t admit_image(const MaterialTexture&,const Material&);
    std::uint32_t admit_texture(std::string_view,bool picmip,bool compression,bool font=false);
    void upload_image(vk_detail::ImageResource&,std::span<const std::uint8_t>,std::uint32_t components,std::uint32_t layer=0);
    void update_video(std::uint32_t image_id);
    void warm_ray_pipelines();
    VkPipeline create_material_pipeline(const vk_detail::PipelineKey&) const;
    VkPipeline material_pipeline(const vk_detail::PipelineKey&);
    void draw_instance(VkCommandBuffer,std::uint32_t instance_id,bool interface=false);

    // Quality owner: target/render-pass contracts, captures and display composition, never submits borrowed state.
    void initialize_quality();void destroy_quality() noexcept;
    void create_targets(VkExtent2D,VkSampleCountFlagBits);void destroy_targets() noexcept;
    void begin_target(VkCommandBuffer,vk_detail::Target&,std::array<float,4> clear,bool clear_depth=true);
    void end_target(VkCommandBuffer,vk_detail::Target&);
    void record_post(VkCommandBuffer,std::span<const InterfaceQuad>);void record_output_to_swapchain(VkCommandBuffer);
    void prepare_cube_resources(const RenderScene&,std::string_view bsp_path);
    void reset_history();void record_history_consume(VkCommandBuffer,const RenderScene&);
    void record_history_after_present(const RenderScene&,std::span<const InterfaceQuad>);

    // Water owner (renderer_vulkan_water.cpp): enhanced liquid surfaces, their scene copy and wave field.
    struct Water;Water* water{};
    VkDescriptorSetLayout water_descriptors{};VkShaderModule water_fragment{},water_ray_fragment{};
    VkRenderPass water_scene_pass{}; // this frame's scene pass keeps depth for the water split
    void initialize_water();void destroy_water() noexcept;
    void create_water_targets();void destroy_water_targets() noexcept;
    void prepare_water(const RenderScene&);void record_water_field(VkCommandBuffer);
    bool water_instance(std::uint32_t instance_id) const noexcept;
    bool defer_water(std::uint32_t instance_id);void record_water(VkCommandBuffer);
    // RT owner: AS-only input admission, owned primitive maps, candidate coverage and hardware queries.
    void initialize_ray_tracing();void destroy_ray_tracing() noexcept;
    void prepare_acceleration(const RenderScene&);void record_acceleration(VkCommandBuffer);
    void update_ray_parameters(const RenderScene&);
    vk_detail::Coverage classify_coverage(const vk_detail::PassMaterial&) const;
};
} // namespace pusu

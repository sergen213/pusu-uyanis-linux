#pragma once

#include "renderer.hpp"
#include <string>
#include <vector>

struct SDL_Window;
namespace pusu {
struct VulkanCapabilities {
    bool available{},hardware_ray_tracing{},msaa{},anisotropy{},bloom{},gamma{},vsync{};
    bool ray_shadows{},ray_reflections{},ray_ao{}, ray_gi{}, ray_contacts{}, ray_area_lights{}, ray_ao_filter{},hdr_tonemapping{},temporal_upscale{},fsr_upscale{},fsr_frame_generation{};
    int max_msaa{},max_anisotropy{1};
    std::vector<int> msaa_values,anisotropy_values;
    std::vector<std::string> present_modes;
    std::string vendor,renderer,version,error;
};
VulkanCapabilities query_vulkan_capabilities(SDL_Window* window);
// Concrete Vulkan 1.2 backend; never creates a GL context or falls back to GL.
// The SDL Vulkan window must outlive this renderer. Scene/UI inputs are borrowed
// only for each synchronous call; submitted buffers/descriptors are backend-owned.
class VulkanRenderer {
public:
    using LevelProgress=Renderer::LevelProgress;
    VulkanRenderer(SDL_Window*,AssetStore&,MaterialLibrary&,const Settings&);
    ~VulkanRenderer();
    const VulkanCapabilities& capabilities() const noexcept;
    VulkanRenderer(const VulkanRenderer&)=delete;
    VulkanRenderer& operator=(const VulkanRenderer&)=delete;
    void resize(int drawable_width,int drawable_height);
    void apply_settings(const Settings&);
    void apply_original_options(const OriginalGraphicsOptions&);
    void prepare(const RenderScene&,std::span<const InterfaceQuad>);
    // Progress may synchronously render/present loading and advance the frame slot.
    // Following preparation uploads reacquire that slot's fence before mapped writes.
    void prepare_level(const Level&,std::uint64_t generation,LevelProgress,void*);
    void prepare_reflections(const RenderScene&,std::string_view bsp_path);
    void render(const RenderScene&,std::span<const InterfaceQuad> = {});
    void render_loading(std::span<const InterfaceQuad>);
    // Loads the loading picture's textures without drawing (the loading hold keeps presenting).
    void prepare_loading(std::span<const InterfaceQuad>);
    // Loads everything these materials and interface quads need now (under the loading picture),
    // and uploads these meshes, so play never decodes a texture or uploads a model on first use.
    void preload(std::span<const Material* const>,std::span<const InterfaceQuad>,std::span<const Mesh* const> meshes={});
    // A load that keeps the last game frame on screen (private checkpoints): composes that frame
    // again for present(), which then holds it like a loading picture. False if it is gone.
    bool render_held_frame();
    // Presentation keepalive (adaptive-sync floor): images composed after this call are copied, and
    // while no newer presentation follows within max_gap the last one is presented again, from a
    // renderer thread, every max_gap. 0 turns it off (no copies, no repeats). `display_rate`: max_gap
    // is the display's refresh interval; then (with VK_KHR_present_wait) each repeat follows the
    // display of the previous presentation instead of a clock, so it never falls behind the display.
    void set_present_keepalive(std::chrono::nanoseconds max_gap,bool display_rate=false);
    // An acquire skipped by resize/minimize has no screenshot/presentation to consume.
    bool frame_ready() const noexcept;
    // Light recovered from the current level's bake for the physical path.
    struct LevelLighting {
        unsigned level_lamps{},object_lamps{},listed_lamps{},effect_lights{};
        bool sun{},flat_floor{};
        float floor{};
        // The first listed lamps of the last frame: position, radius, intensity, range, clearance.
        std::array<std::array<float,7>,8> lamps{};
    };
    LevelLighting level_lighting() const noexcept;
    struct FrameCounts {
        std::uint64_t upscaled{}, native{}, generated{};
        std::uint64_t warmed_ray_pipelines{}, lazy_ray_pipelines{};
        std::uint64_t fsr_starts{}, fsr_discontinuities{}, fsr_timeouts{}, fsr_color_resets{};
    };
    FrameCounts frame_counts() const noexcept;
    // When the last present() queued an interpolated midpoint: steady_clock nanoseconds after its queue call, else 0.
    std::int64_t generated_present_ns() const noexcept;
    // With frame generation the native image is presented later by a pacing thread. After present():
    // steady_clock nanoseconds when the previous frame's native image was queued, else 0.
    std::int64_t paced_native_present_ns() const noexcept;
    // ...and when the GPU had finished that pair, i.e. when its midpoint could first be shown.
    std::int64_t paced_midpoint_ready_ns() const noexcept;
    // Read the interpolated presentation with current HUD before present.
    void readback_generated(std::span<std::uint8_t> rgba,std::size_t row_pitch);
    void scene_size(int& width, int& height) const noexcept;
    // Self-test only. Read completed submissions without waiting on the current frame.
    void set_gpu_timing(bool enabled) noexcept;
    // Live settings checks: restart temporal filters as a lighting change does, so a
    // fresh start and a live change can be compared with equally long histories (and
    // the FSR jitter sequence from its start, as when FSR is switched on).
    void restart_history() noexcept;
    std::vector<double> take_gpu_times();
    // Copy the final SDR output before present, RGBA8/top-left; explicit transfer wait.
    void readback(std::span<std::uint8_t> rgba,std::size_t row_pitch);
    // Synchronous diagnostic readback at scene_size, four floats per pixel.
    void readback_ao(std::span<float> guide);
    // False on a skipped/out-of-date frame; only success permits after_present.
    bool present();
    void after_present(const RenderScene&,std::span<const InterfaceQuad> = {});
private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace pusu

#include "gamepad.hpp"
#include "game.hpp"
#include "interface.hpp"
#include "live_settings.hpp"
#include "update_client.hpp"
#include "media.hpp"
#include "renderer.hpp"
#include "renderer_shared.hpp"
#include "renderer_vulkan.hpp"
#include "resources.hpp"
#include "settings.hpp"
#include "loading_trace.hpp"
#include "present_dump.hpp"
#include <GL/glew.h>
#include <SDL.h>
#include <SDL_image.h>
#include <SDL_vulkan.h>
#include <limits>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <sys/stat.h>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <locale>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <vector>
#include <fcntl.h>
#ifdef _WIN32 // platform: Win32 file, folder and process calls
#include "platform.hpp"
#include "importer.hpp"
#else
#include <sys/file.h>
#endif
#include <unistd.h>

#ifdef _WIN32 // platform: ask hybrid-GPU laptops (NVIDIA Optimus, AMD PowerXpress) for the discrete GPU
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace {
struct Options {
    std::filesystem::path data{pusu::user_data_directory() / "data"};
    std::filesystem::path settings{pusu::user_settings_file()};
    std::filesystem::path report, live_script;
    std::string renderer, chapter, updated, update_failed;
    bool list{}, capabilities{}, help{}, version{};
#ifdef _WIN32 // platform: the portable ZIP imports the original game itself
    std::filesystem::path import, import_destination;
#endif
};
Options options(int argc, char** argv) {
    Options result;
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument(argv[i]);
        auto value = [&]() -> std::string_view {
            if (++i == argc || std::string_view(argv[i]).starts_with("--"))
                throw std::runtime_error("Missing value for " + std::string(argument));
            return argv[i];
        };
        if (argument == "--data") result.data = value();
        else if (argument == "--settings") result.settings = value();
        else if (argument == "--renderer") result.renderer = value();
        else if (argument == "--chapter") {
            if (!result.chapter.empty()) throw std::runtime_error("Duplicate --chapter");
            result.chapter = pusu::Game::chapter_level(value());
        }
        else if (argument == "--self-test") {
            if (!result.report.empty()) throw std::runtime_error("Duplicate --self-test");
            result.report = value();
            if (result.report.empty()) throw std::runtime_error("Missing self-test report path");
        }
        else if (argument == "--live-script") result.live_script = value();
        // Set by the installer after an in-game update, see docs/IN_GAME_SETTINGS.md §6.
        else if (argument == "--updated") result.updated = value();
        else if (argument == "--update-failed") result.update_failed = value();
        else if (argument == "--version") result.version = true;
        else if (argument == "--list-renderers") result.list = true;
        else if (argument == "--capabilities") result.capabilities = true;
        else if (argument == "--help" || argument == "-h") result.help = true;
#ifdef _WIN32 // platform: portable ZIP import
        else if (argument == "--import") result.import = std::filesystem::path(pusu::platform::wide(value()));
        else if (argument == "--destination") result.import_destination = std::filesystem::path(pusu::platform::wide(value()));
#endif
        else throw std::runtime_error("Unknown argument: " + std::string(argument));
    }
    if (int(result.list) + int(result.capabilities) + int(result.help) +
        int(!result.report.empty() || !result.chapter.empty()) > 1 ||
        (!result.report.empty() && !result.chapter.empty() && result.chapter!=pusu::Game::chapter_level("2") &&
         result.chapter!=pusu::Game::chapter_level("14")))
        throw std::runtime_error("Only chapters 2 and 14 support --self-test. Other launch modes are exclusive.");
    if (!result.live_script.empty() && !result.report.empty())
        throw std::runtime_error("--live-script cannot be combined with --self-test.");
    return result;
}
void isolate_chapter(const std::string& chapter) {
#ifdef _WIN32 // platform: private temporary profile
    const auto root = pusu::platform::make_temporary_directory(
        std::filesystem::absolute(std::filesystem::temp_directory_path() / "pusu-chapter-")).string();
    for (const char* name : {"XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"})
        pusu::platform::set_environment(name, root);
#else
    auto root = std::filesystem::absolute(std::filesystem::temp_directory_path() / "pusu-chapter-XXXXXX").string();
    if (!::mkdtemp(root.data()) || ::setenv("XDG_DATA_HOME", root.c_str(), 1) ||
        ::setenv("XDG_CONFIG_HOME", root.c_str(), 1) || ::setenv("XDG_CACHE_HOME", root.c_str(), 1))
        throw std::runtime_error("Cannot isolate chapter profile");
#endif
    std::cerr << "Diagnostic chapter " << chapter << " (excluded from campaign progress). Private profile: "
              << root << '\n';
}
std::string json_string(std::string_view text) {
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(text.size() + 2);
    result.push_back('"');
    for (unsigned char ch : text) {
        if (ch == '"' || ch == '\\') { result.push_back('\\'); result.push_back(char(ch)); }
        else if (ch < 32) {
            result += "\\u00";
            result.push_back(hex[ch >> 4]); result.push_back(hex[ch & 15]);
        } else result.push_back(char(ch));
    }
    result.push_back('"');
    return result;
}
class Window {
public:
    Window(const pusu::Settings& settings, bool hidden):display_(settings.display_index),vulkan_(settings.renderer=="vulkan") {
        initialize(settings,hidden);
        // GLX on some X servers has no swap control. Retry before creating renderer resources.
        if (!vulkan_ && !SDL_GetHint(SDL_HINT_VIDEO_X11_FORCE_EGL) &&
            SDL_strcmp(SDL_GetCurrentVideoDriver(),"x11")==0 &&
            SDL_GL_SetSwapInterval(SDL_GL_GetSwapInterval())!=0) {
            release();
            if (!SDL_SetHint(SDL_HINT_VIDEO_X11_FORCE_EGL,"1"))
                throw std::runtime_error("Cannot select EGL after X11 swap control failure");
            std::cerr << "X11 swap control unavailable, retrying OpenGL with EGL\n";
            initialize(settings,hidden);
        }
    }
private:
    void initialize(const pusu::Settings& settings, bool hidden) {
        if (SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0)
            throw std::runtime_error(std::string("SDL initialization: ") + SDL_GetError());
        initialized_ = true;
        try {
            if (!vulkan_) {
            attribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
            attribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
            attribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
            attribute(SDL_GL_DOUBLEBUFFER, 1);
            attribute(SDL_GL_DEPTH_SIZE, 24);
            attribute(SDL_GL_STENCIL_SIZE, 8);
            // The renderer owns its MSAA/HDR framebuffer and explicit resolve.
            attribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
            }
            Uint32 flags = (vulkan_?SDL_WINDOW_VULKAN:SDL_WINDOW_OPENGL) | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE;
            flags |= hidden ? SDL_WINDOW_HIDDEN : SDL_WINDOW_SHOWN;
            int position = SDL_WINDOWPOS_CENTERED;
            if (!hidden && settings.display_index >= 0) {
                if (settings.display_index >= SDL_GetNumVideoDisplays())
                    throw std::runtime_error("Saved display unavailable. Select Automatic in AYARLAR > GELİŞMİŞ > Ekran.");
                position = SDL_WINDOWPOS_CENTERED_DISPLAY(settings.display_index);
            }
            if (settings.fullscreen && !settings.refresh_hz && !hidden) flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
            window_ = SDL_CreateWindow("Pusu: Uyanış", position, position,
                                      hidden ? 640 : settings.width, hidden ? 480 : settings.height, flags);
            if (!window_) throw std::runtime_error(std::string("SDL window: ") + SDL_GetError());
            if (!hidden && settings.fullscreen && settings.refresh_hz) set_fullscreen(settings);
            if (!vulkan_) {
            context_ = SDL_GL_CreateContext(window_);
            if (!context_) throw std::runtime_error(std::string("OpenGL 3.3 context: ") + SDL_GetError());
            glewExperimental = GL_TRUE;
            const GLenum result = glewInit();
            // EGL has a current OpenGL context but no GLX display. Keep the core version check below.
            if (result != GLEW_OK && result != GLEW_ERROR_NO_GLX_DISPLAY)
                throw std::runtime_error(std::string("GLEW: ") + reinterpret_cast<const char*>(glewGetErrorString(result)));
            // GLEW may probe legacy extension enumeration in a core context.
            while (glGetError() != GL_NO_ERROR) {}
            if (!GLEW_VERSION_3_3) throw std::runtime_error("OpenGL 3.3 is unavailable on this display");
            }
        } catch (...) { release(); throw; }
    }
public:
    ~Window() { release(); }
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    SDL_Window* get() const noexcept { return window_; }
    bool vulkan() const noexcept { return vulkan_; }
    void drawable_size(int& width,int& height) const {
        if(vulkan_)SDL_Vulkan_GetDrawableSize(window_,&width,&height);
        else SDL_GL_GetDrawableSize(window_,&width,&height);
    }
    // In-game settings: a renderer change moves to a new window (live settings hook).
    void swap(Window& other) noexcept {
        std::swap(window_,other.window_);std::swap(context_,other.context_);std::swap(initialized_,other.initialized_);
        std::swap(applied_,other.applied_);std::swap(fullscreen_,other.fullscreen_);std::swap(vsync_,other.vsync_);
        std::swap(vulkan_,other.vulkan_);std::swap(width_,other.width_);std::swap(height_,other.height_);
        std::swap(refresh_,other.refresh_);std::swap(display_,other.display_);
    }
    void make_current() const { if(context_)SDL_GL_MakeCurrent(window_,context_); }
    SDL_GLContext context() const noexcept { return context_; }
    void apply(const pusu::Settings& settings) {
        if (applied_ && display_ != settings.display_index) {
            // In-game display choice: leave fullscreen, move, then fullscreen again below.
            if (fullscreen_ && SDL_SetWindowFullscreen(window_, 0) != 0)
                throw std::runtime_error(std::string("Fullscreen window: ") + SDL_GetError());
            fullscreen_ = false; refresh_ = 0;
            const int count = SDL_GetNumVideoDisplays();
            const int display = settings.display_index >= 0 && settings.display_index < count ? settings.display_index : 0;
            SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
            display_ = settings.display_index;
        }
        if (fullscreen_ != settings.fullscreen || (settings.fullscreen && refresh_ != settings.refresh_hz))
            set_fullscreen(settings);
        if (!settings.fullscreen && (!applied_ || width_ != settings.width || height_ != settings.height))
            SDL_SetWindowSize(window_, settings.width, settings.height);
        if (!vulkan_ && (!applied_ || vsync_ != settings.vsync)) {
            if (SDL_GL_SetSwapInterval(settings.vsync ? 1 : 0) != 0 ||
                SDL_GL_GetSwapInterval() != (settings.vsync ? 1 : 0))
                throw std::runtime_error(std::string("OpenGL display does not support requested VSync: ") + SDL_GetError());
            vsync_ = settings.vsync;
        }
        width_ = settings.width; height_ = settings.height; applied_ = true;
    }
private:
    SDL_Window* window_{};
    SDL_GLContext context_{};
    int display_{-1};
    bool initialized_{}, applied_{}, fullscreen_{}, vsync_{},vulkan_{};
    int width_{}, height_{}, refresh_{};
    void set_fullscreen(const pusu::Settings& settings) {
        Uint32 flags = settings.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0;
        if (settings.fullscreen && settings.refresh_hz) {
            const int display = SDL_GetWindowDisplayIndex(window_);
            if (display < 0 || (settings.display_index >= 0 && display != settings.display_index))
                throw std::runtime_error("Cannot select the requested fullscreen display.");
            const int count = SDL_GetNumDisplayModes(display);
            SDL_DisplayMode mode{};
            int i = 0;
            for (; i < count; ++i)
                if (SDL_GetDisplayMode(display, i, &mode) == 0 && mode.w == settings.width &&
                    mode.h == settings.height && mode.refresh_rate == settings.refresh_hz) break;
            if (i >= count)
                throw std::runtime_error("Requested resolution and refresh unavailable. Select Kenarlıksız in AYARLAR > GELİŞMİŞ > Ekran.");
            if (SDL_SetWindowDisplayMode(window_, &mode) != 0)
                throw std::runtime_error(std::string("Fullscreen mode: ") + SDL_GetError());
            flags = SDL_WINDOW_FULLSCREEN;
        }
        if (SDL_SetWindowFullscreen(window_, flags) != 0)
            throw std::runtime_error(std::string("Fullscreen window: ") + SDL_GetError());
        fullscreen_ = settings.fullscreen;
        refresh_ = settings.refresh_hz;
    }
    static void attribute(SDL_GLattr name, int value) {
        if (SDL_GL_SetAttribute(name, value) != 0)
            throw std::runtime_error(std::string("SDL OpenGL attribute: ") + SDL_GetError());
    }
    void release() noexcept {
        if (context_) { SDL_GL_DeleteContext(context_); context_ = nullptr; }
        if (window_) { SDL_DestroyWindow(window_); window_ = nullptr; }
        if (initialized_) { SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER); initialized_ = false; }
    }
};
pusu::VulkanCapabilities opengl_capabilities(SDL_Window* window) {
    pusu::VulkanCapabilities result;
    GLint maximum{};glGetIntegerv(GL_MAX_SAMPLES,&maximum);result.max_msaa=std::max(0,maximum);
    result.msaa_values.push_back(0);
    if(GLEW_VERSION_4_2||GLEW_ARB_internalformat_query) {
        auto values=[](GLenum format){
            GLint count{};glGetInternalformativ(GL_RENDERBUFFER,format,GL_NUM_SAMPLE_COUNTS,1,&count);
            if(count<0||count>64)throw std::runtime_error("Invalid OpenGL format sample-count report");
            std::vector<GLint> values(std::size_t(count),0);
            if(count)glGetInternalformativ(GL_RENDERBUFFER,format,GL_SAMPLES,count,values.data());
            return values;
        };
        auto color=values(GL_RGBA16F),depth=values(GL_DEPTH24_STENCIL8);
        for(int sample:{2,4,8,16})
            if(std::find(color.begin(),color.end(),sample)!=color.end()&&std::find(depth.begin(),depth.end(),sample)!=depth.end())
                result.msaa_values.push_back(sample);
    } else {
        // GL3.3 without internalformat-query: verify actual storage, including driver round-up.
        GLint previous{};glGetIntegerv(GL_RENDERBUFFER_BINDING,&previous);
        GLuint probe{};glGenRenderbuffers(1,&probe);glBindRenderbuffer(GL_RENDERBUFFER,probe);
        for(int sample:{2,4,8,16})if(sample<=maximum) {
            bool supported=true;
            for(GLenum format:{GLenum(GL_RGBA16F),GLenum(GL_DEPTH24_STENCIL8)}) {
                glRenderbufferStorageMultisample(GL_RENDERBUFFER,sample,format,1,1);
                if(glGetError()!=GL_NO_ERROR){supported=false;continue;}
                GLint actual{};glGetRenderbufferParameteriv(GL_RENDERBUFFER,GL_RENDERBUFFER_SAMPLES,&actual);
                if(actual!=sample)supported=false;
            }
            if(supported)result.msaa_values.push_back(sample);
        }
        glBindRenderbuffer(GL_RENDERBUFFER,GLuint(previous));glDeleteRenderbuffers(1,&probe);
    }
    if(glGetError()!=GL_NO_ERROR)throw std::runtime_error("Cannot query actual OpenGL color/depth sample formats");
    GLfloat anisotropy=1;
    if(GLEW_EXT_texture_filter_anisotropic)glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT,&anisotropy);
    result.max_anisotropy=std::max(1,int(anisotropy));
    for(int value:{1,2,4,8,16})if(value<=result.max_anisotropy)result.anisotropy_values.push_back(value);
    const int previous_interval=SDL_GL_GetSwapInterval();
    if(SDL_GL_SetSwapInterval(1)==0&&SDL_GL_GetSwapInterval()==1)result.present_modes.emplace_back("fifo");
    if(SDL_GL_SetSwapInterval(0)==0&&SDL_GL_GetSwapInterval()==0)result.present_modes.emplace_back("immediate");
    if(SDL_GL_SetSwapInterval(previous_interval)!=0)throw std::runtime_error("Cannot restore OpenGL presentation interval after capability query");
    if(result.present_modes.empty())throw std::runtime_error("Display exposes no selectable OpenGL presentation interval");
    if(SDL_GL_GetCurrentWindow()!=window)throw std::runtime_error("OpenGL capability query requires its current SDL window");
    auto text=[](GLenum name){auto* value=glGetString(name);return value?std::string(reinterpret_cast<const char*>(value)):std::string{};};
    result.vendor=text(GL_VENDOR);result.renderer=text(GL_RENDERER);result.version=text(GL_VERSION);
    result.msaa=result.msaa_values.size()>1;result.anisotropy=result.anisotropy_values.size()>1;
    result.vsync=std::find(result.present_modes.begin(),result.present_modes.end(),"fifo")!=result.present_modes.end();
    result.bloom=result.gamma=result.available=true;
    return result;
}
// OpenGL presentation keepalive, the counterpart of VulkanRenderer's (see renderer_vulkan_private.hpp):
// with adaptive sync a refresh rate below the display's range flickers, and a synchronous load swaps
// its picture only at progress steps and then blocks. After a swap with a keepalive, a second context,
// shared with the game's and current on its own thread with the window, swaps a copy of that image
// every max_gap until the main thread draws again. Meanwhile the game's context stays current on the
// main thread with a hidden 1x1 window (a context without any surface is not usable through SDL
// here): level loading only uploads and renders offscreen. pause() returns the window to the main
// thread before anything draws to it or swaps.
class GlLoadingHold {
public:
    GlLoadingHold(SDL_Window* window,SDL_GLContext game,bool vsync):window_(window),game_(game),vsync_(vsync) {
        // SDL keeps one swap interval for its GL contexts: context creation resets it.
        struct Restore { bool vsync; ~Restore(){ SDL_GL_SetSwapInterval(vsync?1:0); } } restore{vsync};
        SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT,1);
        context_=SDL_GL_CreateContext(window_); // also makes it current here
        SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT,0);
        if(SDL_GL_MakeCurrent(window_,game_)!=0)throw std::runtime_error(std::string("OpenGL loading hold: ")+SDL_GetError());
        if(!context_){pusu::loading_trace("gl loading hold unavailable: %s",SDL_GetError());return;}
        park_=SDL_CreateWindow("",SDL_WINDOWPOS_UNDEFINED,SDL_WINDOWPOS_UNDEFINED,1,1,SDL_WINDOW_OPENGL|SDL_WINDOW_HIDDEN);
        if(!park_||!park_usable()){
            pusu::loading_trace("gl loading hold unavailable: %s",SDL_GetError());
            SDL_GL_MakeCurrent(window_,game_);SDL_GL_DeleteContext(context_);context_={};
            if(park_)SDL_DestroyWindow(park_);park_={};return;
        }
        SDL_GL_MakeCurrent(window_,game_);
        thread_=std::thread([this]{loop();});
    }
    // The game's context must work on the parked window: offscreen framebuffers complete.
    bool park_usable() {
        if(SDL_GL_MakeCurrent(park_,game_)!=0)return false;
        GLuint texture{},fbo{};glGenTextures(1,&texture);glBindTexture(GL_TEXTURE_2D,texture);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,4,4,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
        GLint previous{};glGetIntegerv(GL_FRAMEBUFFER_BINDING,&previous);
        glGenFramebuffers(1,&fbo);glBindFramebuffer(GL_FRAMEBUFFER,fbo);glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture,0);
        const bool complete=glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER,GLuint(previous));glDeleteFramebuffers(1,&fbo);glDeleteTextures(1,&texture);
        return complete;
    }
    ~GlLoadingHold() {
        pause();
        if(thread_.joinable()){{std::lock_guard lock(mutex_);stop_=true;}signal_.notify_all();thread_.join();}
        if(fence_)glDeleteSync(fence_);
        if(texture_)glDeleteTextures(1,&texture_);
        if(fbo_)glDeleteFramebuffers(1,&fbo_);
        if(context_)SDL_GL_DeleteContext(context_);
        SDL_GL_MakeCurrent(window_,game_);
        if(park_)SDL_DestroyWindow(park_);
    }
    GlLoadingHold(const GlLoadingHold&)=delete;GlLoadingHold& operator=(const GlLoadingHold&)=delete;
    bool available() const noexcept { return context_!=nullptr; }
    // Main thread, window current, before the swap: keep a copy of the back buffer.
    void capture(int width,int height) {
        if(!context_)return;
        GLint read{},draw{};glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
        const GLboolean scissor=glIsEnabled(GL_SCISSOR_TEST);
        if(!texture_||width!=width_||height!=height_) {
            if(!texture_)glGenTextures(1,&texture_);
            glBindTexture(GL_TEXTURE_2D,texture_);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            if(!fbo_)glGenFramebuffers(1,&fbo_);
            glBindFramebuffer(GL_FRAMEBUFFER,fbo_);glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture_,0);
            width_=width;height_=height;resized_=true;
        }
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER,0);glReadBuffer(GL_BACK);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbo_);
        glBlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER,GLuint(read));glBindFramebuffer(GL_DRAW_FRAMEBUFFER,GLuint(draw));
        if(scissor)glEnable(GL_SCISSOR_TEST);
        // The hold context waits for the copy on the GPU (sync objects are shared); the swap flushes it.
        if(fence_)glDeleteSync(fence_);
        fence_=glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
        valid_=true;
    }
    // Main thread: the frame on screen was not copied.
    void forget() noexcept { valid_=false; }
    bool holding() { std::lock_guard lock(mutex_); return held_; }
    // Main thread, after the swap (or with the copy of the frame on screen): hand the window over.
    // Swaps run every max_gap with swap interval 0, paced by the clock: the compositor shows the
    // newest image at each refresh (swap-interval pacing followed its frame callbacks late under load).
    void start(bool vsync,std::chrono::nanoseconds max_gap) {
        if(!context_||!valid_)return;
        glFlush();
        if(SDL_GL_MakeCurrent(park_,game_)!=0){pusu::loading_trace("gl loading hold: %s",SDL_GetError());SDL_GL_MakeCurrent(window_,game_);return;}
        {std::lock_guard lock(mutex_);vsync_=vsync;interval_=max_gap;active_=true;held_=true;}
        signal_.notify_all();
    }
    // Main thread: take the window back.
    void pause() {
        std::unique_lock lock(mutex_);
        if(!held_)return;
        active_=false;
        signal_.wait(lock,[&]{return !busy_;});
        held_=false;
        const bool vsync=vsync_;
        lock.unlock();
        SDL_GL_MakeCurrent(window_,game_);
        SDL_GL_SetSwapInterval(vsync?1:0); // the hold swaps with interval 0 on the same surface
    }
private:
    void loop() {
        using Clock=std::chrono::steady_clock;
        GLuint fbo{};
        for(;;) {
            std::unique_lock lock(mutex_);
            busy_=false;signal_.notify_all();
            signal_.wait(lock,[&]{return stop_||active_;});
            if(stop_)break;
            busy_=true;
            const auto interval=interval_;const int width=width_,height=height_;const bool resized=std::exchange(resized_,false);
            const GLsync fence=fence_;
            lock.unlock();
            if(SDL_GL_MakeCurrent(window_,context_)!=0){pusu::loading_trace("gl loading hold: %s",SDL_GetError());std::lock_guard l(mutex_);active_=false;continue;}
            SDL_GL_SetSwapInterval(0); // paced by the clock (see start)
            // Framebuffer objects are not shared between contexts: attach the shared copy here.
            if(!fbo||resized){if(!fbo)glGenFramebuffers(1,&fbo);glBindFramebuffer(GL_READ_FRAMEBUFFER,fbo);glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture_,0);}
            glWaitSync(fence,0,GL_TIMEOUT_IGNORED);
            auto due=Clock::now()+interval;
            for(;;) {
                {
                    std::unique_lock wait(mutex_);
                    signal_.wait_until(wait,due,[&]{return !active_||stop_;});
                    if(!active_||stop_)break;
                }
                const auto woke=Clock::now();
                int drawable_width{},drawable_height{};SDL_GL_GetDrawableSize(window_,&drawable_width,&drawable_height);
                glBindFramebuffer(GL_READ_FRAMEBUFFER,fbo);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);
                glBlitFramebuffer(0,0,width,height,0,0,drawable_width,drawable_height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
                const auto blitted=Clock::now();
                SDL_GL_SwapWindow(window_);
                if(pusu::loading_trace_enabled()) {
                    static thread_local pusu::ThreadSched previous{};
                    const auto sched=pusu::thread_sched();const auto swapped=Clock::now();
                    pusu::loading_trace("present hold gl late=%.2f blit=%.2f swap=%.2f run=%.2f runq=%.2f",pusu::trace_ms(due,woke),pusu::trace_ms(woke,blitted),
                                        pusu::trace_ms(blitted,swapped),sched.run_ms-previous.run_ms,sched.wait_ms-previous.wait_ms);
                    previous=sched;
                }
                due=std::max(due+interval,Clock::now()-interval);
            }
            SDL_GL_MakeCurrent(nullptr,nullptr); // release the window for the main thread
        }
        // Stopping: the main thread owns the window again and the parked window is free.
        if(fbo&&SDL_GL_MakeCurrent(park_,context_)==0){glDeleteFramebuffers(1,&fbo);SDL_GL_MakeCurrent(nullptr,nullptr);}
    }
    SDL_Window* window_;SDL_GLContext game_,context_{};SDL_Window* park_{};
    std::thread thread_;std::mutex mutex_;std::condition_variable signal_;
    bool active_{},busy_{},stop_{},held_{},vsync_{},valid_{},resized_{};
    std::chrono::nanoseconds interval_{};
    GLuint texture_{},fbo_{};int width_{},height_{};
    GLsync fence_{};
};
// Concrete two-case dispatch only; window/context/backend lifetime stays explicit.
class RendererDispatch {
public:
    RendererDispatch(Window& window,pusu::AssetStore& assets,pusu::MaterialLibrary& materials,const pusu::Settings& settings):window_(window) {
        if(window.vulkan())vulkan_.emplace(window.get(),assets,materials,settings);
        else {capabilities_=opengl_capabilities(window.get());validate_gl(settings);gl_.emplace(assets,materials,settings);gl_vsync_=settings.vsync;}
    }
    // Loading work and per-frame state (prepare*, settings, size) runs while the OpenGL loading hold owns
    // the window: none of it touches the default framebuffer. Drawing and swapping take the window back.
    void take_window(){
        if(!gl_hold_||!gl_hold_->holding())return;
        // Let queued offscreen work (level uploads) finish while the keepalive still presents:
        // drawing to the window would otherwise wait for it with nothing on screen refreshed.
        glFinish();
        gl_hold_->pause();
    }
    void resize(int width,int height){if(vulkan_)vulkan_->resize(width,height);else gl_->resize(width,height);}
    void apply_settings(const pusu::Settings& settings){
        if((settings.renderer=="vulkan")!=window_.vulkan())throw std::runtime_error("Renderer changes require a new launch");
        if(vulkan_)vulkan_->apply_settings(settings);else{validate_gl(settings);gl_->apply_settings(settings);gl_vsync_=settings.vsync;}
    }
    void apply_original_options(const pusu::OriginalGraphicsOptions& options){if(vulkan_)vulkan_->apply_original_options(options);else gl_->apply_original_options(options);}
    void prepare(const pusu::RenderScene& scene,std::span<const pusu::InterfaceQuad> quads){if(vulkan_)vulkan_->prepare(scene,quads);else gl_->prepare(scene,quads);}
    void prepare_level(const pusu::Level& level,std::uint64_t generation,pusu::Renderer::LevelProgress progress,void* context){if(vulkan_)vulkan_->prepare_level(level,generation,progress,context);else gl_->prepare_level(level,generation,progress,context);}
    void prepare_reflections(const pusu::RenderScene& scene,std::string_view bsp){if(vulkan_)vulkan_->prepare_reflections(scene,bsp);else gl_->prepare_reflections(scene,bsp);}
    void render(const pusu::RenderScene& scene,std::span<const pusu::InterfaceQuad> quads){take_window();if(vulkan_)vulkan_->render(scene,quads);else gl_->render(scene,quads);}
    void render_loading(std::span<const pusu::InterfaceQuad> quads){take_window();if(vulkan_)vulkan_->render_loading(quads);else gl_->render_loading(quads);}
    void prepare_loading(std::span<const pusu::InterfaceQuad> quads){if(vulkan_)vulkan_->prepare_loading(quads);else gl_->prepare_loading(quads);}
    // OpenGL buffers its uploads without waiting for the GPU: it takes no meshes.
    void preload(std::span<const pusu::Material* const> materials,std::span<const pusu::InterfaceQuad> quads,std::span<const pusu::Mesh* const> meshes){if(vulkan_)vulkan_->preload(materials,quads,meshes);else gl_->preload(materials,quads);}
    bool present(bool loading=false){
        take_window();
        if(vulkan_)return vulkan_->present();
        if(pusu::present_dump_enabled())dump_gl(loading);
        // A copy for the keepalive, or for a queued load that keeps this frame (private checkpoints).
        int width{},height{};SDL_GL_GetDrawableSize(window_.get(),&width,&height);
        const bool copy=(gl_keepalive_.count()>0||gl_keep_copy_)&&width>0&&height>0;
        if(copy&&!gl_hold_)gl_hold_.emplace(window_.get(),window_.context(),gl_vsync_);
        if(copy)gl_hold_->capture(width,height);else if(gl_hold_)gl_hold_->forget();
        SDL_GL_SwapWindow(window_.get());
        if(pusu::loading_trace_enabled())pusu::loading_trace("present gl");
        if(copy&&gl_keepalive_.count()>0)gl_hold_->start(gl_vsync_,gl_keepalive_);
        return true;
    }
    // Presentation keepalive (adaptive-sync floor), see VulkanRenderer::set_present_keepalive.
    // OpenGL repeats only while the main thread is not drawing: the window is current in one thread.
    void set_present_keepalive(std::chrono::nanoseconds max_gap,bool display_rate=false){if(vulkan_)vulkan_->set_present_keepalive(max_gap,display_rate);else gl_keepalive_=max_gap;}
    // OpenGL: copy the next presented frames although no keepalive runs (a queued load may hold them).
    void keep_presented_copy(bool keep){gl_keep_copy_=keep;}
    int display_refresh_hz() const {
        SDL_DisplayMode mode{};const int display=SDL_GetWindowDisplayIndex(window_.get());
        return display>=0&&SDL_GetCurrentDisplayMode(display,&mode)==0&&mode.refresh_rate>0?mode.refresh_rate:60;
    }
    // A frame-rate cap (adaptive-sync steady rate) also paces the loading picture; 0 = none.
    void set_present_rate_cap(int hz){present_rate_cap_=hz;}
    int loading_present_hz() const {const int refresh=display_refresh_hz();return present_rate_cap_>0?std::min(present_rate_cap_,refresh):refresh;}
    // A load that keeps the last game frame on screen: present that frame again under the keepalive.
    void hold_frame(){
        take_window();
        if(vulkan_){if(vulkan_->render_held_frame())vulkan_->present();return;}
        if(gl_hold_&&gl_keepalive_.count()>0)gl_hold_->start(gl_vsync_,gl_keepalive_);
    }
    // Diagnostic (PUSU_PRESENT_DUMP): thumbnail of the back buffer about to be swapped.
    void dump_gl(bool loading){
        int width{},height{};SDL_GL_GetDrawableSize(window_.get(),&width,&height);
        if(width<=0||height<=0)return;
        constexpr GLsizei w=pusu::present_dump_width,h=pusu::present_dump_height;
        GLint read{},draw{},pack{};glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING,&pack);
        const GLboolean scissor=glIsEnabled(GL_SCISSOR_TEST);
        if(!dump_fbo_) {
            glGenRenderbuffers(1,&dump_rb_);glBindRenderbuffer(GL_RENDERBUFFER,dump_rb_);glRenderbufferStorage(GL_RENDERBUFFER,GL_RGBA8,w,h);
            glGenFramebuffers(1,&dump_fbo_);glBindFramebuffer(GL_FRAMEBUFFER,dump_fbo_);glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_RENDERBUFFER,dump_rb_);
        }
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER,0);glReadBuffer(GL_BACK);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,dump_fbo_);
        glBlitFramebuffer(0,0,width,height,0,0,w,h,GL_COLOR_BUFFER_BIT,GL_LINEAR);
        glBindFramebuffer(GL_READ_FRAMEBUFFER,dump_fbo_);glBindBuffer(GL_PIXEL_PACK_BUFFER,0);glPixelStorei(GL_PACK_ALIGNMENT,4);
        std::vector<std::uint8_t> pixels(std::size_t(w)*h*4);
        glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER,GLuint(read));glBindFramebuffer(GL_DRAW_FRAMEBUFFER,GLuint(draw));glBindBuffer(GL_PIXEL_PACK_BUFFER,GLuint(pack));
        if(scissor)glEnable(GL_SCISSOR_TEST);
        const auto seq=pusu::present_dump_next();
        pusu::loading_trace("dump record seq=%u gl drawable=%dx%d",seq,width,height);
        pusu::present_dump_write(seq,loading?pusu::PresentKind::loading:pusu::PresentKind::native,pixels.data(),std::size_t(w)*4,true);
    }
    void after_present(const pusu::RenderScene& scene,std::span<const pusu::InterfaceQuad> quads){take_window();if(vulkan_)vulkan_->after_present(scene,quads);else gl_->after_present(scene,quads);}
    pusu::VulkanRenderer* vulkan() noexcept{return vulkan_?&*vulkan_:nullptr;}
    const pusu::VulkanCapabilities& hardware() const { return vulkan_ ? vulkan_->capabilities() : capabilities_; }
    // In-game settings: a new backend for `next` (another renderer in a new window,
    // or the same renderer rebuilt for the ray-query device or the UI textures).
    // Returns `next` fitted to the new backend's capabilities. On failure the
    // previous backend and window stay in use and the error is rethrown.
    pusu::Settings rebuild(pusu::Settings next,const pusu::Settings& current,pusu::AssetStore& assets,pusu::MaterialLibrary& materials){
        gl_hold_.reset(); // its context shares the outgoing backend's objects
        const bool vulkan=next.renderer=="vulkan";
        if(vulkan!=window_.vulkan()) {
            Window fresh(next,false);
            try {
                if(vulkan){
                    pusu::fit_capabilities(next,pusu::query_vulkan_capabilities(fresh.get()));
                    vulkan_.emplace(fresh.get(),assets,materials,next);
                } else {
                    auto capabilities=opengl_capabilities(fresh.get());
                    pusu::fit_capabilities(next,capabilities);
                    std::swap(capabilities_,capabilities);
                    try{validate_gl(next);gl_.emplace(assets,materials,next);}
                    catch(...){std::swap(capabilities_,capabilities);throw;}
                }
            } catch(...) {
                if(vulkan)vulkan_.reset();else gl_.reset();
                window_.make_current();
                throw;
            }
            // The old backend goes first, while its window (and GL context) still exist.
            if(vulkan)gl_.reset();else vulkan_.reset();
            window_.swap(fresh);
            SDL_RaiseWindow(window_.get());
            return next;
        }
        const auto create=[&](const pusu::Settings& settings){
            if(vulkan)vulkan_.emplace(window_.get(),assets,materials,settings);
            else{validate_gl(settings);gl_.emplace(assets,materials,settings);}
        };
        if(vulkan){
            vulkan_.reset();
            // The ray-query device is chosen at creation: ask the device itself first.
            pusu::fit_capabilities(next,pusu::query_vulkan_capabilities(window_.get()));
        } else {gl_.reset();pusu::fit_capabilities(next,capabilities_);}
        try{create(next);}
        catch(...){if(vulkan)vulkan_.reset();else gl_.reset();create(current);throw;}
        return next;
    }
private:
    Window& window_;std::optional<pusu::Renderer> gl_;std::optional<pusu::VulkanRenderer> vulkan_;pusu::VulkanCapabilities capabilities_;
    GLuint dump_fbo_{},dump_rb_{};
    bool gl_vsync_{},gl_keep_copy_{};
    int present_rate_cap_{};
    std::chrono::nanoseconds gl_keepalive_{};
    std::optional<GlLoadingHold> gl_hold_; // last member: stops before the renderer goes
    void validate_gl(const pusu::Settings& settings)const{
        if(std::find(capabilities_.msaa_values.begin(),capabilities_.msaa_values.end(),settings.msaa)==capabilities_.msaa_values.end())
            throw std::runtime_error("Requested OpenGL MSAA is unsupported for the actual color/depth formats; select a supported value or Off");
        if(std::find(capabilities_.anisotropy_values.begin(),capabilities_.anisotropy_values.end(),settings.anisotropy)==capabilities_.anisotropy_values.end())
            throw std::runtime_error("Requested OpenGL anisotropy is unsupported; select a supported value or 1");
        const std::string_view mode=settings.vsync?"fifo":"immediate";
        if(std::find(capabilities_.present_modes.begin(),capabilities_.present_modes.end(),mode)==capabilities_.present_modes.end())
            throw std::runtime_error("Requested OpenGL VSync selection is unsupported on this display");
    }
};
pusu::MousePoint menu_mouse(const Window& window, const SDL_Event& event) {
    int x{}, y{}, width{}, height{}, drawable_width{}, drawable_height{};
    SDL_GetMouseState(&x, &y);
    SDL_GetWindowSize(window.get(), &width, &height);
    window.drawable_size(drawable_width,drawable_height);
    return pusu::event_mouse(event,x,y,width,height,drawable_width,drawable_height);
}
std::filesystem::path screenshot(const Window& window,pusu::VulkanRenderer* vulkan) {
    int width{}, height{};
    window.drawable_size(width,height);
    if (width <= 0 || height <= 0) return {};
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)>;
    Surface image(SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_RGBA32), SDL_FreeSurface);
    if (!image) throw std::runtime_error(std::string("Screenshot surface: ") + SDL_GetError());
    if(vulkan) {
        vulkan->readback(std::span(static_cast<std::uint8_t*>(image->pixels),std::size_t(image->pitch)*height),std::size_t(image->pitch));
    } else {
    GLint alignment{}, row_length{}, read_buffer{}, read_framebuffer{}, pack_buffer{};
    glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
    glGetIntegerv(GL_READ_BUFFER, &read_buffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_framebuffer);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, image->pitch / 4);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, image->pixels);
    glPixelStorei(GL_PACK_ALIGNMENT, alignment);
    glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, GLuint(pack_buffer));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read_framebuffer));
    glReadBuffer(GLenum(read_buffer));
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) throw std::runtime_error("OpenGL screenshot readback failed: " + std::to_string(error));
    std::vector<std::uint8_t> row(std::size_t(image->pitch));
    auto* pixels = static_cast<std::uint8_t*>(image->pixels);
    for (int y = 0; y < height / 2; ++y) {
        auto* a = pixels + std::size_t(y) * image->pitch;
        auto* b = pixels + std::size_t(height - y - 1) * image->pitch;
        std::copy_n(a, image->pitch, row.data());
        std::copy_n(b, image->pitch, a);
        std::copy_n(row.data(), image->pitch, b);
    }
    }
    const auto directory = pusu::user_data_directory() / "screenshots";
    std::filesystem::create_directories(directory);
    const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto path = directory / ("pusu-" + std::to_string(timestamp) + ".png");
#ifdef _WIN32 // platform: SDL takes UTF-8 file names
    if (IMG_SavePNG(image.get(), path.string().c_str()) != 0)
#else
    if (IMG_SavePNG(image.get(), path.c_str()) != 0)
#endif
        throw std::runtime_error(std::string("Saving screenshot: ") + IMG_GetError());
    std::cerr << "Screenshot: " << path << '\n';
    return path;
}
// Developer diagnostics for camera smoothness, off unless the variables are set.
// PUSU_FRAME_LOG=<csv>: one row per presented image (an interpolated midpoint gets its own row).
// PUSU_CAMERA_DRIVE="yaw=<mouse counts/s> pitch=<counts/s> turn=<s> still=<s> walk=<s> hz=<frame cap, 0 none>
// settle=<frames>": once the player is controllable for <settle> frames, feed whole mouse counts at a constant
// rate (a real mouse reports integers) for <turn> seconds (swing=<s>: the yaw rate follows a cosine of that
// period, turning back and forth around the start), then give no input for <still> seconds (phase 3),
// then hold forward for <walk> seconds and quit.
// PUSU_FRAME_DUMP=<dir>: while the drive runs, write every presented image (the interpolated midpoint first,
// as it is shown) as <dir>/<seq>_<g|n>_p<phase>.ppm, box-downsampled by PUSU_FRAME_DUMP_SCALE (default 1).
struct CameraProbe {
    using Clock = std::chrono::steady_clock;
    std::FILE* log{};
    double yaw_rate{}, pitch_rate{}, cap_hz{}, turn{4}, still{}, walk{4}, swing{};
    bool drive{}, driving{};
    int phase{};
    int settle{90}, controllable{};
    double carry{}, carry_y{};
    Clock::time_point origin{Clock::now()}, began{}, cap_next{}, last{};
    std::array<double, 2> cpu_ms{}; // media.update, game.update of the frame being presented
    struct Row { double yaw{}, pitch{}; pusu::Vec3 camera{}, player{}; bool valid{}; } previous;
    CameraProbe() {
        if (const char* path = std::getenv("PUSU_FRAME_LOG"); path && *path) {
            log = std::fopen(path, "w");
            if (!log) throw std::runtime_error("PUSU_FRAME_LOG: cannot open " + std::string(path));
            // A 4 KiB stdio buffer wrote every few dozen rows; on a busy (SMR) disk such a write blocked the
            // loop for 0.2-0.9 s and showed up as a game stall. Write rarely instead.
            std::setvbuf(log, nullptr, _IOFBF, 8 << 20);
            std::fputs("t_ms,kind,interval_ms,elapsed_ms,tick_ms,ticks,mouse_in_x,mouse_used_x,yaw_deg,pitch_deg,"
                       "cam_x,cam_y,cam_z,player_x,player_y,player_z,phase,media_ms,update_ms\n", log);
        }
        if (const char* spec = std::getenv("PUSU_CAMERA_DRIVE"); spec && *spec) {
            std::istringstream in(spec);
            in.imbue(std::locale::classic());
            for (std::string item; in >> item;) {
                const auto eq = item.find('=');
                if (eq == std::string::npos) throw std::runtime_error("PUSU_CAMERA_DRIVE: expected key=value: " + item);
                const auto key = item.substr(0, eq);
                const double value = std::stod(item.substr(eq + 1));
                if (key == "yaw") yaw_rate = value;
                else if (key == "pitch") pitch_rate = value;
                else if (key == "still") still = value;
                else if (key == "swing") swing = value;
                else if (key == "turn") turn = value;
                else if (key == "walk") walk = value;
                else if (key == "hz") cap_hz = value;
                else if (key == "settle") settle = int(value);
                else throw std::runtime_error("PUSU_CAMERA_DRIVE: unknown key " + key);
            }
            drive = true;
        }
    }
    ~CameraProbe() { if (log) std::fclose(log); }
    CameraProbe(const CameraProbe&) = delete;
    CameraProbe& operator=(const CameraProbe&) = delete;
    // Before Game::update: returns false when the drive has finished and the game should close.
    bool feed(const pusu::Game& game, pusu::GameInput& input, double elapsed) {
        if (!drive) return true;
        const bool ready = game.controlled_player() != nullptr;
        controllable = ready ? controllable + 1 : 0;
        if (!driving && controllable > settle) { driving = true; began = Clock::now(); }
        if (!driving) return true;
        const double t = std::chrono::duration<double>(Clock::now() - began).count();
        if (!ready || t > turn + still + walk) return false;
        phase = t < turn ? 1 : t < turn + still ? 3 : 2;
        if (phase == 1) {
            carry += yaw_rate * elapsed * (swing > 0 ? std::cos(2 * M_PI * t / swing) : 1.0);
            carry_y += pitch_rate * elapsed;
            const double whole = std::floor(carry), whole_y = std::floor(carry_y);
            carry -= whole;
            carry_y -= whole_y;
            input.mouse_x += float(whole);
            input.mouse_y += float(whole_y);
        } else if (phase == 2) input.forward_down = true;
        return true;
    }
    static double ms(Clock::time_point at, Clock::time_point origin) {
        return std::chrono::duration<double, std::milli>(at - origin).count();
    }
    struct Line { double elapsed{}, mouse_in{}, mouse_used{}; std::uint32_t tick{}; unsigned ticks{}; int phase{};
                  std::array<double, 2> cpu{}; Row r; };
    // A frame-generation pair: the pacing thread presents its native image after present() returns.
    std::optional<Line> held, held_midpoint;
    std::int64_t held_midpoint_queued{};
    void row(Clock::time_point at, const char* kind, const Line& l) {
        const double interval = last == Clock::time_point{} ? 0 : ms(at, last);
        last = at;
        std::fprintf(log, "%.4f,%s,%.4f,%.4f,%u,%u,%.1f,%.1f,%.6f,%.6f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%d,%.3f,%.3f\n",
                     ms(at, origin), kind, interval, l.elapsed * 1000, l.tick, l.ticks, l.mouse_in, l.mouse_used,
                     l.r.yaw, l.r.pitch, l.r.camera.x, l.r.camera.y, l.r.camera.z, l.r.player.x, l.r.player.y,
                     l.r.player.z, l.phase, l.cpu[0], l.cpu[1]);
    }
    static Clock::time_point at_ns(std::int64_t ns) { return Clock::time_point(std::chrono::nanoseconds(ns)); }
    // After a successful present. generated_ns: queue time of this frame's interpolated midpoint, or 0
    // (its native image is then presented later). For the previous pair, ready_ns is when the GPU had
    // finished it (the midpoint shows from then) and paced_ns when its native image was queued.
    void presented(const pusu::Game& game, const pusu::RenderScene& scene, double elapsed, double mouse_in,
                   std::int64_t generated_ns, std::int64_t ready_ns, std::int64_t paced_ns) {
        if (!log) return;
        const auto now = Clock::now();
        if (held_midpoint && paced_ns) row(at_ns(std::max(ready_ns, held_midpoint_queued)), "generated", *held_midpoint);
        if (held && paced_ns) row(at_ns(paced_ns), "native", *held);
        held.reset();
        held_midpoint.reset();
        Row r;
        const auto& f = scene.camera.frame0;
        // The view looks along -column two of the logical camera basis.
        r.yaw = std::atan2(-double(f[9]), -double(f[8])) * 180 / M_PI;
        r.pitch = std::asin(std::clamp(-double(f[10]), -1.0, 1.0)) * 180 / M_PI;
        r.camera = scene.camera.position;
        const auto& probe = game.update_probe();
        r.player = probe.player;
        r.valid = true;
        Line line{elapsed, mouse_in, probe.mouse.x, scene.tick_milliseconds, probe.movement_ticks,
                  driving ? phase : 0, cpu_ms, r};
        if (generated_ns && previous.valid) {
            // FSR presents the halfway image between the previous and this native frame first.
            Row mid;
            double d = r.yaw - previous.yaw;
            d -= 360 * std::round(d / 360);
            mid.yaw = previous.yaw + d / 2;
            mid.pitch = (previous.pitch + r.pitch) / 2;
            mid.camera = (previous.camera + r.camera) * .5f;
            mid.player = (previous.player + r.player) * .5f;
            held_midpoint = line;
            held_midpoint->r = mid;
            held_midpoint_queued = generated_ns;
        }
        if (generated_ns) held = line;
        else row(now, "native", line);
        previous = r;
    }
    // Emulates a display refresh by holding the loop to <hz> without vsync.
    void pace() {
        if (cap_hz <= 0) return;
        const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / cap_hz));
        const auto now = Clock::now();
        if (cap_next == Clock::time_point{} || now > cap_next + period) cap_next = now;
        std::this_thread::sleep_until(cap_next);
        cap_next += period;
    }
};

struct FrameDump {
    std::filesystem::path directory;
    int scale{1};
    std::uint64_t sequence{};
    std::vector<std::uint8_t> rgba;
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> lights{nullptr, std::fclose};
    FrameDump() {
        if (const char* path = std::getenv("PUSU_FRAME_DUMP"); path && *path) {
            directory = path;
            std::filesystem::create_directories(directory);
        }
        if (const char* s = std::getenv("PUSU_FRAME_DUMP_SCALE"); s && *s) scale = std::max(1, std::atoi(s));
    }
    explicit operator bool() const { return !directory.empty(); }
    void write(int width, int height, char kind, int phase) {
        const int w = width / scale, h = height / scale;
        std::vector<std::uint8_t> rgb(std::size_t(w) * h * 3);
        std::vector<unsigned> sums(std::size_t(w) * 3);
        const unsigned area = unsigned(scale * scale);
        for (int y = 0; y < h; ++y) {
            std::fill(sums.begin(), sums.end(), 0u);
            for (int j = 0; j < scale; ++j) {
                const auto* row = rgba.data() + std::size_t(y * scale + j) * width * 4;
                for (int x = 0; x < w * scale; ++x) {
                    auto* s = sums.data() + std::size_t(x / scale) * 3;
                    s[0] += row[x * 4]; s[1] += row[x * 4 + 1]; s[2] += row[x * 4 + 2];
                }
            }
            auto* out = rgb.data() + std::size_t(y) * w * 3;
            for (std::size_t k = 0; k < sums.size(); ++k) out[k] = std::uint8_t(sums[k] / area);
        }
        char name[64];
        std::snprintf(name, sizeof name, "%05llu_%c_p%d.ppm", static_cast<unsigned long long>(sequence++), kind, phase);
        std::ofstream out(directory / name, std::ios::binary);
        out << "P6\n" << w << ' ' << h << "\n255\n";
        out.write(reinterpret_cast<const char*>(rgb.data()), std::streamsize(rgb.size()));
    }
    // Before present(): the images this present() shows, in display order.
    void capture(const Window& window, pusu::VulkanRenderer* vulkan, int phase, const pusu::RenderScene& scene) {
        int width{}, height{};
        window.drawable_size(width, height);
        if (width <= 0 || height <= 0) return;
        rgba.resize(std::size_t(width) * height * 4);
        const std::span<std::uint8_t> span(rgba);
        if (vulkan) {
            if (!vulkan->frame_ready()) return;
            if (!lights) lights.reset(std::fopen((directory / "lights.txt").string().c_str(), "w"));
            if (lights) {
                const auto l = vulkan->level_lighting();
                std::fprintf(lights.get(), "%llu level=%u object=%u listed=%u effects=%u", static_cast<unsigned long long>(sequence),
                             l.level_lamps, l.object_lamps, l.listed_lamps, l.effect_lights);
                for (unsigned k = 0; k < l.listed_lamps && k < l.lamps.size(); ++k)
                    std::fprintf(lights.get(), " [%.0f,%.0f,%.0f r%.0f i%.0f R%.0f c%.0f]", l.lamps[k][0], l.lamps[k][1],
                                 l.lamps[k][2], l.lamps[k][3], l.lamps[k][4], l.lamps[k][5], l.lamps[k][6]);
                std::fprintf(lights.get(), " particles=%zu", scene.particles.size());
                for (const auto& p : scene.particles)
                    std::fprintf(lights.get(), " {%.*s %.0f,%.0f,%.0f s%.0fx%.0f t%d a%.2f}", int(p.material.size()), p.material.data(),
                                 p.position.x, p.position.y, p.position.z, p.size.x, p.size.y, int(p.triangle), p.color[3]);
                std::fputc('\n', lights.get());
            }
            try {
                vulkan->readback_generated(span, std::size_t(width) * 4);
                write(width, height, 'g', phase);
            } catch (const std::runtime_error&) {} // no midpoint this frame
            vulkan->readback(span, std::size_t(width) * 4);
        } else {
            GLint alignment{}, row_length{}, read_buffer{}, read_framebuffer{}, pack_buffer{};
            glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
            glGetIntegerv(GL_PACK_ROW_LENGTH, &row_length);
            glGetIntegerv(GL_READ_BUFFER, &read_buffer);
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_framebuffer);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glReadBuffer(GL_BACK);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glPixelStorei(GL_PACK_ROW_LENGTH, 0);
            glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            glPixelStorei(GL_PACK_ALIGNMENT, alignment);
            glPixelStorei(GL_PACK_ROW_LENGTH, row_length);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, GLuint(pack_buffer));
            glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read_framebuffer));
            glReadBuffer(GLenum(read_buffer));
            const std::size_t row = std::size_t(width) * 4;
            for (int y = 0; y < height / 2; ++y) {
                auto* a = rgba.data() + std::size_t(y) * row;
                std::swap_ranges(a, a + row, rgba.data() + std::size_t(height - y - 1) * row);
            }
        }
        write(width, height, 'n', phase);
    }
};

// Frame-rate cap ("Kare sınırı", settings frame_rate_cap). With adaptive sync a panel shows each image
// until the next one; a frame rate swinging across the panel's floor (48 Hz on the owner's monitor:
// ~47 fps at the Mahzen lamp) flickers in brightness, a steady rate does not - the driver's own frame
// multiplication handles a steady rate below the floor. Each native frame is presented on a fixed
// clock: sleep to just before its slot, then wait out the rest precisely. With frame generation this
// caps the rendered rate; the generated midpoints fall in between. A frame later than its slot goes at
// once and the clock restarts from it.
struct FrameCap {
    using Clock = std::chrono::steady_clock;
    Clock::time_point next{};
    void wait(int hz) {
        if (hz <= 0) { next = {}; return; }
        const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hz));
        const auto now = Clock::now();
        if (next == Clock::time_point{} || now > next + period / 2) next = now;
        // The scheduler may oversleep by up to a millisecond or so: sleep short, then yield to the slot.
        const auto margin = std::chrono::microseconds(1500);
        if (next - now > margin) std::this_thread::sleep_until(next - margin);
        while (Clock::now() < next) std::this_thread::yield();
        next += period;
    }
};
// PUSU_STALL_LOG=<ms>: print where the time went in every main-loop pass longer than <ms>.
struct StallTrace {
    using Clock = std::chrono::steady_clock;
    double threshold{};
    Clock::time_point start{};
    std::vector<std::pair<const char*, Clock::time_point>> marks;
    StallTrace() {
        if (const char* value = std::getenv("PUSU_STALL_LOG"); value && *value) threshold = std::stod(value);
    }
    void begin() { if (threshold > 0) { start = Clock::now(); marks.clear(); } }
    void mark(const char* name) { if (threshold > 0) marks.emplace_back(name, Clock::now()); }
    void finish() {
        if (threshold <= 0 || start == Clock::time_point{}) return;
        const auto end = Clock::now();
        if (std::chrono::duration<double, std::milli>(end - start).count() < threshold) return;
        std::fprintf(stderr, "Stall %.1f ms:", std::chrono::duration<double, std::milli>(end - start).count());
        auto last = start;
        for (const auto& [name, at] : marks) {
            std::fprintf(stderr, " %s=%.1f", name, std::chrono::duration<double, std::milli>(at - last).count());
            last = at;
        }
        std::fprintf(stderr, " rest=%.1f\n", std::chrono::duration<double, std::milli>(end - last).count());
    }
};

// Observe live gameplay. A report is complete only after window teardown.
struct SelfTest {
    using Clock = std::chrono::steady_clock;
    Clock::time_point start{Clock::now()}, last{}, moving{};
    Clock::time_point loop_exit{}, game_released{}, platform_released{};
    std::unique_ptr<FILE, int(*)(FILE*)> file{nullptr, std::fclose};
    std::string renderer, device, driver, level;
    std::filesystem::path capture;
    bool fsr_upscale{}, fsr_frame_generation{};
    pusu::VulkanRenderer::FrameCounts counts{};
    std::vector<double> times, gpu_times;
    struct Cue {
        std::string_view path;
        std::uint64_t id{};
        std::uint32_t tick{};
        double first{}, furthest{};
    };
    std::vector<Cue> cues{
        {"sound/demo/ilk_animasyon_nato.ogg"},
        {"sound/demo/ilk_animasyon_taksi.ogg"},
        {"sound/dialog/fatih/fatih-GAIN_01.ogg"},
        {"sound/music_1.ogg"}
    };
    void observe_audio(const pusu::Media& media, std::uint32_t tick) {
        for (const auto& sound : media.snapshot().sounds) {
            // Both authored outdoor shot variants can be selected by the game.
            constexpr auto alternate="sound/gun/outdoor/gun_pistol_desert/shoot (1).ogg";
            if(harabe && !cues.front().id && sound.path==alternate)cues.front().path=alternate;
            for (auto& cue : cues) {
                if (sound.path != cue.path) continue;
                if (!cue.id) {
                    cue.id=sound.id;
                    cue.tick=tick;
                    cue.first=sound.seconds;
                }
                if (cue.id==sound.id) cue.furthest=std::max(cue.furthest,sound.seconds);
            }
        }
    }
    pusu::Vec3 before{}, after{}, camera_before{}, camera_after{};
    std::size_t sounds{}, animated{};
    std::optional<std::uint32_t> door02, door04;
    pusu::Game::MovementTrace movement;
    std::uint32_t walk_start_tick{},walk_end_tick{};
    std::optional<std::uint32_t> first_update_tick;
    int width{}, height{}, internal_width{}, internal_height{}, msaa{};
    bool rays{}, ray_ao{}, ray_gi{}, ray_gi_second_bounce{}, ray_gi_filter{}, ray_contacts{}, ray_area_lights{}, ray_ao_filter{}, temporal_upscale{}, menu{}, intro{}, walking{}, paused{}, resumed{};
    bool ray_caster_shadows{}, ray_dynamic_lights{};
    enum class Restore { idle, pause, select, load, done } restore{};
    std::uint64_t walk_generation{}, restored_generation{};
    double restore_distance{}, checkpoint_error{}, checkpoint_ms{};
    double menu_ms{}, load_ms{}, control_ms{};
    double elapsed() const { return std::chrono::duration<double,std::milli>(Clock::now()-start).count(); }

    void open(const std::filesystem::path& path) {
#ifdef _WIN32 // platform: wide-path fopen, private profile beside the report
        file.reset(::_wfopen(path.c_str(), L"wx"));
        if (!file) throw std::runtime_error("Self-test requires a new writable report file");
        auto data = std::filesystem::absolute(path).string() + ".data";
        if (!std::filesystem::create_directory(data))
            throw std::runtime_error("Cannot isolate self-test profile beside report");
        pusu::platform::set_environment("XDG_DATA_HOME", data);
        pusu::platform::set_environment("XDG_CONFIG_HOME", data);
#else
        file.reset(std::fopen(path.c_str(), "wx"));
        if (!file) throw std::runtime_error("Self-test requires a new writable report file");
        auto data = std::filesystem::absolute(path).string() + ".data";
        if (::mkdir(data.c_str(),0700) || ::setenv("XDG_DATA_HOME",data.c_str(),1) ||
            ::setenv("XDG_CONFIG_HOME",data.c_str(),1))
            throw std::runtime_error("Cannot isolate self-test profile beside report");
#endif
    }
    static void push(SDL_Event event) {
        if (SDL_PushEvent(&event)!=1) throw std::runtime_error("SDL rejected self-test input");
    }
    static void press_key(SDL_Scancode code) {
        SDL_Event event{};
        event.key.keysym.scancode=code;
        event.type=SDL_KEYDOWN;
        event.key.state=SDL_PRESSED;
        push(event);
        event.type=SDL_KEYUP;
        event.key.state=SDL_RELEASED;
        push(event);
    }
    // Repeat the imported Harabe controller test at its original simulation cadence.
    bool harabe{}, walked{}, reloading{};
    bool hold_fire{}; // Capture probes hold the trigger without a pointer device.
    int hud_checks{};
    int sample{-1}, magazine{}, reserve{}, spent{-1}, reload_start{-1}, refilled{-1}, changed_poses{};
    int initial_magazine{}, initial_reserve{}, shot_magazine{}, shot_reserve{};
    std::uint32_t shot_motion{}, reload_motion{}, shot_tick{}, reload_tick{};
    std::vector<pusu::Matrix> previous_pose;
    static constexpr int last_sample=274;
    void harabe_input(const pusu::Interface& ui, std::span<Uint8> keys, Uint32& buttons) const {
        const auto hold=[&](std::string_view action) {
            const auto key=ui.binding(action);
            if(key!=SDL_SCANCODE_UNKNOWN) { keys[key]=1; return; }
            for(Uint32 mask=1;mask;mask<<=1)
                if(ui.action_down(action,{},mask)) { buttons|=mask; return; }
            throw std::runtime_error("Unbound Harabe action: "+std::string(action));
        };
        if(sample>=33 && sample<52)hold("walk");
        if(sample>=36 && sample<49)hold("forward");
        if(sample>=118 && sample<124)hold("fire");
        if(sample>=152 && sample<159)hold("reload");
    }
    void observe_harabe(const pusu::Game& game,const pusu::Interface& ui,const pusu::Media& media) {
        level=game.level_name();
        if(level!="surlar_2")throw std::runtime_error("Harabe replay left surlar_2");
        if(!load_ms)load_ms=elapsed();
        const auto* actor=game.controlled_player();
        if(!actor) {
            if(sample>=0)throw std::runtime_error("Lost control during Harabe replay");
            return;
        }
        if(actor->weapon!=pusu::WeaponKind::magnum)throw std::runtime_error("Unexpected Harabe starting slot");
        const auto& weapon=actor->weapons.at(static_cast<std::size_t>(actor->weapon));
        magazine=weapon.magazine;
        reserve=actor->ammunition.at(3);
        if(sample<0) {
            control_ms=elapsed();
            before=actor->position;
            camera_before=game.view().position;
            initial_magazine=magazine;
            initial_reserve=reserve;
            if(magazine!=8 || reserve!=22)throw std::runtime_error("Unexpected Harabe starting inventory");
        }
        after=actor->position;
        camera_after=game.view().position;
        const auto tick=game.frame().tick_milliseconds;
        if(sample>=118) {
            observe_audio(media,tick);
            const auto shot=game.controlled_animation(4);
            const auto reload=game.controlled_animation(2);
            if(shot.clip=="object/anim/pa/fatih/pistol/shoot_forward.pa")
                shot_motion=std::max(shot_motion,shot.sample_tick);
            if(reload.clip=="object/anim/pa/fatih/pistol/reload.pa")
                reload_motion=std::max(reload_motion,reload.sample_tick);
        }
        if(sample==45)walked=actor->movement_walk && after.x<before.x;
        if(magazine==7 && spent<0) { spent=sample; shot_tick=tick; }
        if(weapon.reload_remaining>0 && reload_start<0) { reload_start=sample; reload_tick=tick; }
        if(spent>=0 && magazine==8 && refilled<0)refilled=sample;
        reloading=weapon.reload_remaining>0;
        const auto pose=game.controlled_pose();
        if(!pose.empty()) {
            for(const auto& matrix:pose)
                for(float v:matrix)if(!std::isfinite(v))throw std::runtime_error("Nonfinite Harabe pose");
            if(previous_pose.size()==pose.size() && !std::equal(pose.begin(),pose.end(),previous_pose.begin()))
                ++changed_poses;
            previous_pose.assign(pose.begin(),pose.end());
        }
        if(sample==144) {
            shot_magazine=magazine;
            shot_reserve=reserve;
            if(magazine!=7 || reserve!=22)throw std::runtime_error("Harabe shot did not spend exactly one round");
        }
        if(sample==117 || sample==144 || sample==last_sample) {
            const std::string_view digits=sample==117 ? "8/22" : sample==144 ? "7/22" : "8/21";
            auto quads=ui.draw_data();
            while(!quads.empty() && quads.front().shader!="weapon_panel_gun_pistol_desert")
                quads=quads.subspan(1);
            if(quads.size()<=digits.size())throw std::runtime_error("Missing Harabe ammunition panel");
            for(std::size_t i=0;i<digits.size();++i)
                if(!ui.matches_glyph(quads[i+1],digits[i]))
                    throw std::runtime_error("Wrong Harabe HUD glyph at update "+std::to_string(sample));
            ++hud_checks;
        }
        ++sample;
    }
    bool finale{}, movie{}, turned{}, father_scene{}, final_walk{}, credits_done{};
    std::optional<float> first_scroll;
    float scroll_delta{};
    static constexpr std::array<std::string_view,5> route{
        "bitis_demosu_helikopter","beyaz_odaya_gecis_2013","beyaz_oda_2013","bitis_demosu_2013","end_game"};
    std::vector<std::uint32_t> entries;

    void start_finale() {
        finale=true;
        cues={{"sound/demo/fatihin_yakalanisi.ogg"},{"sound/demo/fatihin_sorgulanmasi.ogg"},
               {"sound/demo/beyaz_odaya_gecis.ogg"},{"sound/demo/bitis_demosu.ogg"}};
    }
    std::string_view finale_action(const pusu::Game& game) {
        if(game.level_name()!=route[2])return {};
        const auto* player=game.controlled_player();
        if(!player)return {};
        // Align with the final corridor. The father sequence turns the player toward the exit.
        if(father_scene){final_walk=true;return "forward";}
        if(player->position.x>=50)turned=true;
        return turned?"left":"forward";
    }
    void present_finale(const pusu::Game& game,const pusu::RenderScene& scene,
                        const pusu::Interface& ui,const pusu::Media& media) {
        if(!load_ms && scene.level)load_ms=elapsed();
        if(game.level_name()!=level){
            level=game.level_name();
            if(entries.size()>=route.size() || level!=route[entries.size()])
                throw std::runtime_error("Unexpected finale transition to "+level);
            entries.push_back(scene.tick_milliseconds);
        }
        observe_audio(media,scene.tick_milliseconds);
        if(level==route[0] && !movie)
            movie=std::ranges::any_of(ui.draw_data(),[](const auto& q){
                return q.full_viewport && q.shader=="textures/3te_white_room/shd_dm_islemi_3";
            });
        if(!control_ms && level==route[2] && game.controlled_player())control_ms=elapsed();
        if(level==route[2] && turned && !game.controlled_player())father_scene=true;
        if(level==route.back() && game.menu_visible() && !ui.draw_data().empty()){
            if(auto offset=ui.credits_scroll()){
                if(!first_scroll)first_scroll=offset;
                scroll_delta=*first_scroll-*offset;
            }
        }
    }
    void presented(pusu::Game& game, const pusu::RenderScene& scene,
                   const pusu::Interface& ui, const pusu::Media& media) {
        if(harabe)return;
        if(finale)return present_finale(game,scene,ui,media);
        const auto now=Clock::now();
        if (!menu) {
            if (!game.menu_visible() || ui.draw_data().empty()) throw std::runtime_error("Missing main menu");
            menu=true;
            menu_ms=elapsed();
            press_key(SDL_SCANCODE_N);
            return;
        }
        level=game.level_name();
        if (level!="surlar_1") throw std::runtime_error("New Game did not enter surlar_1");
        if (!load_ms && scene.level) load_ms=elapsed();
        if (scene.level && capture.empty()) observe_audio(media,scene.tick_milliseconds);
        if (!walking) {
            if (!scene.level || !scene.gameplay_frame) return;
            const auto* player=game.controlled_player();
            if (!player) { intro=true; return; }
            if (!intro || ui.draw_data().empty()) throw std::runtime_error("Missing intro or gameplay interface");
            if (!control_ms) {
                control_ms=elapsed();
                door02=game.paused_keyframe_ms("int_door_02");
                door04=game.paused_keyframe_ms("int_door_04");
            }
            // ilk_save is scheduled after control returns. Stay still until it commits.
            if (game.retry_checkpoint()!="surlar_1_0") return;
            checkpoint_ms=elapsed();
            before=player->position;
            camera_before=scene.camera.position;
            sounds=media.snapshot().sounds.size();
            animated=std::count_if(scene.objects.begin(),scene.objects.end(),
                [](const auto& object) { return object.visible && !object.bones.empty(); });
            game.begin_movement_trace();
            walk_start_tick=scene.tick_milliseconds;
            walking=true;
            moving=last=Clock::now();
        } else if (capture.empty()) {
            const auto* player=game.controlled_player();
            if (!player) throw std::runtime_error("Lost control during movement");
            after=player->position;
            camera_after=scene.camera.position;
            times.push_back(std::chrono::duration<double,std::milli>(now-last).count());
            last=now;
        } else if (!paused) {
            if (!game.menu_visible()) throw std::runtime_error("Escape failed to pause");
            paused=true;
            press_key(SDL_SCANCODE_ESCAPE);
        } else if (!resumed) {
            if (!game.controlled_player()) throw std::runtime_error("Escape failed to resume");
            resumed=true;
            walk_generation=scene.generation;
            press_key(SDL_SCANCODE_ESCAPE);
            restore=Restore::pause;
        } else if (restore==Restore::pause) {
            if (!game.menu_visible()) throw std::runtime_error("Cannot pause to load checkpoint");
            press_key(SDL_SCANCODE_L);
            restore=Restore::select;
        } else if (restore==Restore::select) {
            if (!game.menu_visible() || ui.selected_item("oyun_yukle","list_oyun_yukle_checkpoint")!=0)
                throw std::runtime_error("Opening checkpoint unavailable in Load Game");
            press_key(SDL_SCANCODE_RETURN);
            restore=Restore::load;
        } else if (restore==Restore::load) {
            restored_generation=scene.generation;
            if (game.menu_visible() || restored_generation<=walk_generation)
                throw std::runtime_error("Load Game failed to replace the walked scene");
            const auto* player=game.controlled_player();
            if (!player || !scene.gameplay_frame || ui.draw_data().empty()) return;
            const auto pos=player->position;
            restore_distance=std::hypot(pos.x-after.x,pos.y-after.y,pos.z-after.z);
            if (!std::isfinite(restore_distance) || restore_distance<=0)
                throw std::runtime_error("Load Game failed to move the player back to the checkpoint");
            checkpoint_error=std::hypot(pos.x-before.x,pos.y-before.y,pos.z-before.z);
            if (!std::isfinite(checkpoint_error) || checkpoint_error>=restore_distance)
                throw std::runtime_error("Restored player is not closer to the saved position");
            restore=Restore::done;
        }
    }
    bool finish(std::string error) {
        const bool shutdown=loop_exit>=start && game_released>=loop_exit && platform_released>=game_released;
        if(error.empty() && !shutdown)error="Missing normal shutdown measurements";
        const auto displacement=[](pusu::Vec3 a, pusu::Vec3 b) {
            return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z);
        };
        const auto distance=displacement(before,after), camera=displacement(camera_before,camera_after);
        if(harabe) {
            if(error.empty() && (capture.empty() || sample<=last_sample || !walked || !(distance>0) ||
                !std::isfinite(distance) || !(camera>0) || !std::isfinite(camera)))
                error="Incomplete Harabe movement or capture";
            if(error.empty() && (!changed_poses || !shot_motion || !reload_motion || hud_checks!=3))
                error="Missing Harabe player animation or HUD";
            if(error.empty() && (spent!=118 || reload_start!=152 || refilled!=212 ||
                magazine!=8 || reserve!=21 || reloading))error="Harabe shot or reload sequence failed";
            if(error.empty() && (cues[0].tick!=shot_tick || cues[1].tick!=reload_tick))
                error="Harabe audio started outside its gameplay update";
        } else if(finale){
            if(error.empty() && (!credits_done || !movie || !final_walk || entries.size()!=route.size()))
                error="Incomplete chapter 14 replay or missing fullscreen movie";
        } else {
            if (error.empty() && (!resumed || restore!=Restore::done || times.empty() || !std::isfinite(distance) || distance<=0 ||
                                  !std::isfinite(camera) || camera<=0))
                error="Incomplete replay or missing player or camera displacement";
            if (error.empty() && (door02.value_or(0)<1000 || door04.value_or(0)<1000))
                error="Opening door animation missed the scripted one-second pause";
            if (error.empty() && (movement.obstacle!="int_door_04" || !movement.first_contact ||
                                  movement.steps<=movement.first_contact || !(movement.travelled>=0 &&
                                  movement.travelled<movement.requested)))
                error="Missing opening door collision during forward movement";
        }
        for (const auto& cue : cues)
            if (error.empty() && (!cue.id || cue.furthest<=cue.first))
                error="No observed mixer progress for "+std::string(cue.path);
        if (finale && error.empty()) {
            // son_animason_basla (+2 s) schedules the sound (+3 s) before buhar (+4 s).
            const auto offset=cues.back().tick-entries[3];
            if(offset<5000 || offset>=6000)
                error="Final sound outside scripted window at "+std::to_string(offset)+" ms";
        }
        std::ostringstream json;
        json << R"({"id":)" << json_string(harabe?"harabe_walk_reload":finale?"chapter_14_credits":"new_game_walk_pause") << R"(,"engine_commit":)" << json_string(PUSU_REVISION)
             << R"(,"renderer":)" << json_string(renderer) << R"(,"hardware":{"gpu":)" << json_string(device)
             << R"(,"driver":)" << json_string(driver) << R"(,"cpu_count":)" << SDL_GetCPUCount()
             << R"(},"width":)" << width << R"(,"height":)" << height << R"(,"msaa":)" << msaa
             << R"(,"internal_width":)" << internal_width << R"(,"internal_height":)" << internal_height
             << std::boolalpha << R"(,"ray_tracing":)" << rays << R"(,"ray_ao":)" << ray_ao << R"(,"ray_gi":)" << ray_gi
             << R"(,"ray_contacts":)" << ray_contacts
             << R"(,"ray_gi_second_bounce":)" << ray_gi_second_bounce
             << R"(,"ray_gi_filter":)" << ray_gi_filter
             << R"(,"ray_area_lights":)" << ray_area_lights
             << R"(,"ray_caster_shadows":)" << ray_caster_shadows
             << R"(,"ray_dynamic_lights":)" << ray_dynamic_lights
             << R"(,"ray_ao_filter":)" << ray_ao_filter
             << R"(,"temporal_upscale":)" << temporal_upscale
             << R"(,"fsr_upscale":)" << fsr_upscale
             << R"(,"fsr_frame_generation":)" << fsr_frame_generation
             << R"(,"fsr_dispatches":)" << counts.upscaled
             << R"(,"fsr_starts":)" << counts.fsr_starts
             << R"(,"fsr_discontinuities":)" << counts.fsr_discontinuities
             << R"(,"fsr_timeouts":)" << counts.fsr_timeouts
             << R"(,"fsr_color_resets":)" << counts.fsr_color_resets
             << R"(,"vulkan_native_presentations":)" << counts.native
             << R"(,"generated_presentations":)" << counts.generated
             << R"(,"passed":)" << error.empty();
        if(harabe){
            json << R"(,"expected":"Harabe walk, camera, animated player, HUD, magazine 8 to 7 to 8 and reserve 22 to 21")"
                 << R"(,"observed":{"level":)" << json_string(level) << R"(,"updates":)" << sample
                 << R"(,"walked":)" << walked << R"(,"distance":)" << (std::isfinite(distance)?std::to_string(distance):"null")
                 << R"(,"camera_distance":)" << (std::isfinite(camera)?std::to_string(camera):"null")
                 << R"(,"pose_changes":)" << changed_poses << R"(,"hud_checks":)" << hud_checks
                 << R"(,"shot_clip_ms":)" << shot_motion << R"(,"reload_clip_ms":)" << reload_motion
                 << R"(,"initial_magazine":)" << initial_magazine << R"(,"initial_reserve":)" << initial_reserve
                 << R"(,"shot_magazine":)" << shot_magazine << R"(,"shot_reserve":)" << shot_reserve
                 << R"(,"shot_tick":)" << shot_tick << R"(,"reload_tick":)" << reload_tick
                 << R"(,"shot_update":)" << spent << R"(,"reload_update":)" << reload_start
                 << R"(,"refill_update":)" << refilled << R"(,"magazine":)" << magazine
                 << R"(,"reserve":)" << reserve << R"(,"reloading":)" << reloading;
        } else if(finale){
            json << R"(,"expected":"Chapter 14 movie, four advancing sounds, white room input, final scene and scrolling credits")"
                 << R"(,"observed":{"level":)" << json_string(level) << R"(,"movie":)" << movie
                 << R"(,"turned":)" << turned << R"(,"father_scene":)" << father_scene
                 << R"(,"final_walk":)" << final_walk << R"(,"credits_scroll":)" << scroll_delta
                 << R"(,"transitions":[)";
            for(std::size_t i=0;i<entries.size();++i)
                json << (i?",":"") << R"({"level":)" << json_string(route[i]) << R"(,"tick":)" << entries[i] << "}";
            json << "]";
        } else {
            json << R"(,"expected":"New Game, surlar_1 intro, player and camera movement, movement clock, door collision, paused doors 02 and 04, pause and resume, reload opening checkpoint, advancing demo, Fatih and music audio")"
             << R"(,"observed":{"menu":)" << menu << R"(,"level":)" << json_string(level)
             << R"(,"intro":)" << intro << R"(,"controlled":)" << walking << R"(,"paused":)" << paused
             << R"(,"resumed":)" << resumed << R"(,"distance":)" << (std::isfinite(distance)?std::to_string(distance):"null")
             << R"(,"movement":{"steps":)" << movement.steps << R"(,"first_contact":)" << movement.first_contact
             << R"(,"start_tick":)" << walk_start_tick << R"(,"first_update_tick":)" << first_update_tick.value_or(0)
             << R"(,"end_tick":)" << walk_end_tick
             << R"(,"tick":)" << movement.contact_tick << R"(,"obstacle":)" << json_string(movement.obstacle)
             << R"(,"requested":)" << movement.requested << R"(,"travelled":)" << movement.travelled << "}"
             << R"(,"checkpoint_ms":)" << checkpoint_ms
             << R"(,"checkpoint_error":)" << (std::isfinite(checkpoint_error)?std::to_string(checkpoint_error):"null")
             << R"(,"checkpoint_restored":)" << (restore==Restore::done)
             << R"(,"walk_generation":)" << walk_generation << R"(,"restored_generation":)" << restored_generation
             << R"(,"restore_distance":)" << (std::isfinite(restore_distance)?std::to_string(restore_distance):"null")
             << R"(,"camera_distance":)" << (std::isfinite(camera)?std::to_string(camera):"null")
             << R"(,"playing_sounds":)" << sounds << R"(,"visible_skinned_objects":)" << animated
             << R"(,"door02_pause_ms":)" << (door02 ? std::to_string(*door02) : "null")
             << R"(,"door04_pause_ms":)" << (door04 ? std::to_string(*door04) : "null");
        }
        json << R"(,"audio":[)";
        for (const auto& cue : cues)
            json << (&cue==cues.data() ? "" : ",") << R"({"path":)" << json_string(cue.path)
                 << R"(,"id":)" << cue.id << R"(,"first_tick":)" << cue.tick
                 << R"(,"first_seconds":)" << cue.first << R"(,"furthest_seconds":)" << cue.furthest << "}";
        json << R"(]},"menu_ms":)" << menu_ms << R"(,"first_level_present_ms":)" << load_ms
             << R"(,"control_ms":)" << control_ms << R"(,"total_ms":)" << elapsed()
             << R"(,"shutdown":)";
        if(shutdown) {
            const auto us=[](auto duration){return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();};
            const auto game_us=us(game_released-loop_exit);
            const auto total_us=us(platform_released-loop_exit);
            json << R"({"game_us":)" << game_us << R"(,"platform_us":)" << total_us-game_us
                 << R"(,"total_us":)" << total_us << "}";
        } else json << "null";
        json << R"(,"failure":)" << json_string(error) << R"(,"evidence":[)";
        if (!capture.empty()) json << json_string(capture.string());
        json << R"(],"frame_ms":[)";
        for (std::size_t i=0;i<times.size();++i) json << (i?",":"") << times[i];
        json << R"(],"gpu_frame_ms":[)";
        for (std::size_t i=0;i<gpu_times.size();++i) json << (i?",":"") << gpu_times[i];
        json << "]}\n";
        const auto data=json.str();
        const bool written=std::fwrite(data.data(),1,data.size(),file.get())==data.size();
        if (std::fclose(file.release()) || !written) throw std::runtime_error("Cannot write self-test report");
        return error.empty();
    }
};
// Open the backend for the saved settings. Interactive starts fall back to settings
// that work (docs/IN_GAME_SETTINGS.md "Start-up"): first the same renderer limited to
// what the device supports, then the other renderer. Notes explain it on the menu.
void open_renderer(std::optional<RendererDispatch>& renderer, Window& window, pusu::AssetStore& assets,
                   pusu::MaterialLibrary& materials, pusu::Settings& settings, bool fallback, std::vector<std::string>& notes) {
    std::string failure;
    try { renderer.emplace(window, assets, materials, settings); return; }
    catch (const std::exception& error) { if (!fallback) throw; failure = error.what(); }
    std::cerr << "pusu-game: saved settings failed (" << failure << "), trying working settings\n";
    try {
        auto fitted = settings;
        if (pusu::fit_capabilities(fitted, window.vulkan() ? pusu::query_vulkan_capabilities(window.get()) : opengl_capabilities(window.get()))) {
            renderer.emplace(window, assets, materials, fitted);
            settings = fitted;
            notes.push_back("Kaydedilen bazı görüntü ayarları bu ekran kartında çalışmadığı için kapatıldı.");
            return;
        }
    } catch (const std::exception& error) { std::cerr << "pusu-game: " << error.what() << '\n'; }
    auto other = settings;
    other.renderer = window.vulkan() ? "opengl" : "vulkan";
    if (other.renderer == "opengl") other.fsr_upscale = other.fsr_frame_generation = false;
    Window fresh(other, false);
    window.swap(fresh);
    try {
        pusu::fit_capabilities(other, window.vulkan() ? pusu::query_vulkan_capabilities(window.get()) : opengl_capabilities(window.get()));
        renderer.emplace(window, assets, materials, other);
        notes.push_back(settings.renderer == "vulkan" ? "Vulkan açılamadı, OpenGL ile başlatıldı." : "OpenGL açılamadı, Vulkan ile başlatıldı.");
        settings = other;
    } catch (...) {
        window.swap(fresh);
        window.make_current();
        throw;
    }
}
// Live-script measurements only: this process's GPU memory as the kernel's DRM fdinfo
// reports it (Linux; one entry per DRM client), and its resident memory.
std::string process_memory() {
    std::map<std::string, std::array<long long, 2>> clients; // client id -> vram, gtt KiB
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fdinfo", error)) {
        std::ifstream info(entry.path());
        std::string line, client;
        std::array<long long, 2> sizes{};
        while (std::getline(info, line)) {
            const auto value = [&](std::string_view key) -> std::optional<long long> {
                if (!line.starts_with(key)) return std::nullopt;
                return std::atoll(line.c_str() + key.size());
            };
            if (line.starts_with("drm-client-id:")) client = line.substr(14);
            else if (auto v = value("drm-memory-vram:")) sizes[0] = *v;
            else if (auto v = value("drm-memory-gtt:")) sizes[1] = *v;
        }
        if (!client.empty()) clients[client] = sizes;
    }
    long long vram{}, gtt{};
    for (const auto& [id, sizes] : clients) { vram += sizes[0]; gtt += sizes[1]; }
    long long rss{};
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);)
        if (line.starts_with("VmRSS:")) rss = std::atoll(line.c_str() + 6);
    std::ostringstream out;
    out << "vram " << vram / 1024 << " MiB, gtt " << gtt / 1024 << " MiB, rss " << rss / 1024 << " MiB, drm clients " << clients.size();
    return out.str();
}
// --live-script: drives settings changes, captures and saves at fixed frames for
// checks/live_settings.py. The simulation then advances a fixed 1/30 s per frame.
// "pad BUTTON down|up" presses a button of an SDL virtual gamepad (needs gamepad=1), whose events
// reach the game through the same queue and Gamepad as a real one.
struct VirtualPad {
    SDL_Joystick* device{};
    int index{-1};
    void set(const std::string& name, bool down) {
        if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER)) throw std::runtime_error("Live script pad needs gamepad=1");
        const auto button = SDL_GameControllerGetButtonFromString(name.c_str());
        if (button == SDL_CONTROLLER_BUTTON_INVALID) throw std::runtime_error("Unknown gamepad button " + name);
        if (!device) {
            index = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
            device = index >= 0 ? SDL_JoystickOpen(index) : nullptr;
            if (!device) throw std::runtime_error(std::string("Virtual gamepad: ") + SDL_GetError());
        }
        if (SDL_JoystickSetVirtualButton(device, button, down) != 0)
            throw std::runtime_error(std::string("Virtual gamepad button: ") + SDL_GetError());
    }
    ~VirtualPad() {
        if (!device) return;
        SDL_JoystickClose(device);
        SDL_JoystickDetachVirtual(index);
    }
};
struct LiveScript {
    struct Step { std::uint64_t frame{}; std::string command, key, value; };
    std::vector<Step> steps;
    std::filesystem::path directory;
    static LiveScript read(const std::filesystem::path& file) {
        LiveScript script;
        script.directory = std::filesystem::absolute(file).parent_path();
        std::istringstream text([&] {
            std::ifstream in(file);
            if (!in) throw std::runtime_error("Cannot read live settings script " + file.string());
            return std::string(std::istreambuf_iterator<char>(in), {});
        }());
        std::string line;
        while (std::getline(text, line)) {
            std::istringstream words(line);
            Step step;
            if (!(words >> step.frame >> step.command)) continue;
            words >> step.key >> step.value;
            if (step.command != "set" && step.command != "shot" && step.command != "save" && step.command != "quit" &&
                step.command != "menu" && step.command != "reset" && step.command != "press" && step.command != "await" &&
                step.command != "memory" && step.command != "key" && step.command != "slowest" &&
                step.command != "hold" && step.command != "release" && step.command != "pad")
                throw std::runtime_error("Unknown live settings script command " + step.command);
            script.steps.push_back(std::move(step));
        }
        return script;
    }
};
int game_loop(Window& window, pusu::AssetStore& assets, pusu::MaterialLibrary& materials,
              pusu::Settings& settings, const std::filesystem::path& settings_file, SelfTest* test,
              std::string_view chapter, const std::filesystem::path& ui_pack, const LiveScript* script,
              std::vector<std::string> notes, pusu::UpdateClient& updates, bool& install) {
    pusu::Interface interface(assets, settings, materials);
    interface.set_settings_file(settings_file);
    pusu::Media media(assets, settings);
    interface.set_media(media);
    pusu::Game game(assets, materials, settings, interface, media);
    std::optional<pusu::LiveSettings> live;
    interface.set_action_handler([&](const pusu::MenuAction& action) {
        if (!live || !live->action(action)) game.action(action);
    });
    std::optional<RendererDispatch> renderer_storage;
    open_renderer(renderer_storage, window, assets, materials, settings, !test && !script, notes);
    auto& renderer = *renderer_storage;
    // In-game settings pages; they also save the original menu's settings rows.
    std::error_code pack_error;
    live.emplace(settings, interface, settings_file, std::filesystem::is_regular_file(ui_pack / "font/fonts.lst", pack_error));
    live->set_backend(renderer.hardware());
    live->set_updates(updates);
    {
        std::string joined;
        for (const auto& note : notes) joined += (joined.empty() ? "" : "\n") + note;
        if (!joined.empty()) live->notice(joined);
    }
    if (test) {
        test->device=renderer.hardware().renderer;
        test->driver=renderer.hardware().version;
    }
    int drawable_width{}, drawable_height{};
    bool display_changed=true;
    const auto refresh_game_size = [&] {
        window.drawable_size(drawable_width,drawable_height);
        if (drawable_width > 0 && drawable_height > 0) {
            game.resize(unsigned(drawable_width), unsigned(drawable_height));
            interface.set_drawable_size(unsigned(drawable_width), unsigned(drawable_height));
            if(display_changed){
                const int display=SDL_GetWindowDisplayIndex(window.get());
                SDL_DisplayMode mode{};
                const bool known=display>=0&&SDL_GetCurrentDisplayMode(display,&mode)==0&&mode.w>0;
                interface.set_display_width(known?unsigned(mode.w):unsigned(drawable_width));
                display_changed=false;
            }
        }
    };
    bool prepared{};
    Uint64 previous{};
    struct LoadingContext {
        Window& window; RendererDispatch& renderer; pusu::Interface& interface;
        pusu::Settings& settings; pusu::MaterialLibrary& materials; bool& prepared; pusu::Game& game;
        Uint64& previous;
        pusu::Game::LoadingPresenter present{};
        Uint32 last_service_tick{};
        bool finished{}; // A load completed; its first game frame has not been presented yet.
        std::optional<Uint64> started; // Wall clock at the load's first (0) loading present.
        void service_window() {
            const Uint32 now=SDL_GetTicks();
            if(now-last_service_tick>=50) {
                pusu::service_loading_events();
                last_service_tick=SDL_GetTicks();
            }
        }
        ~LoadingContext() { game.set_loading_presenter(nullptr, nullptr); }
    } loading{window, renderer, interface, settings, materials, prepared, game, previous};
    loading.present = +[](void* context, std::string_view shader, float progress) {
        auto& state = *static_cast<LoadingContext*>(context);
        // Synchronous loading still owns the native window. Service WM/display
        // messages without consuming input or reentering Game/menu actions.
        pusu::service_loading_events();
        state.last_service_tick=SDL_GetTicks();
        int width{}, height{};
        state.window.drawable_size(width,height);
        if (width <= 0 || height <= 0) return;
        // 0042f65f: a private (`_`) save load draws nothing; 004297f0 only swaps, so the last game
        // frame stays on screen. Keep it: no clear and no new picture, only that frame presented
        // again at the display rate (the loading hold).
        const bool keep_frame = shader.empty() && state.game.loading_keeps_frame();
        // The load blocks between progress steps: keep the display at its refresh rate (or the frame
        // cap) meanwhile; not faster: a full swapchain queue would leave the next frame no image.
        const int loading_hz=state.renderer.loading_present_hz();
        state.renderer.set_present_keepalive(std::chrono::nanoseconds(1'000'000'000/loading_hz),loading_hz==state.renderer.display_refresh_hz());
        const auto quads = state.interface.loading_quads(shader, progress, width, height);
        const auto draws = shader.empty() ? std::span<const pusu::InterfaceQuad>{} : std::span<const pusu::InterfaceQuad>(quads);
        if (pusu::loading_trace_enabled()) {
            int points_width{}, points_height{};
            SDL_GetWindowSize(state.window.get(), &points_width, &points_height);
            pusu::loading_trace("present loading shader='%.*s' progress=%.3f quads=%zu drawable=%dx%d window=%dx%d",
                int(shader.size()), shader.data(), progress, draws.size(), width, height, points_width, points_height);
        }
        if (!keep_frame) {
            // Actual 004297f0 presentation constructs these shaders; renderer preload does not.
            for(const auto& quad:draws)state.materials.construct(quad.shader,0,0,false);
            state.renderer.apply_settings(state.settings);
            state.renderer.apply_original_options(state.interface.graphics_options());
            state.renderer.resize(width, height);
            // The picture's textures can take a second to decode: keep the frame on screen
            // presented meanwhile (the previous picture, or the last game/menu frame).
            if (progress == 0.f) state.renderer.hold_frame();
            state.renderer.prepare_loading(draws);
            state.renderer.render_loading(draws);
            state.renderer.present(true);
        } else {
            state.renderer.hold_frame();
        }
        // First-render callbacks start after loading. Don't charge them the
        // preceding synchronous load on the next simulation update.
        if (progress==0.f && !state.started) state.started=SDL_GetPerformanceCounter();
        if (progress==1.f) {
            state.previous=SDL_GetPerformanceCounter();
            state.finished=true;
            // 0042fa6a/0042f19e start the loader's 0.5 s fade from black against the frame clock
            // before the load; the first frame after it measures the whole load. A load longer
            // than the fade shows no black frame, a shorter one only the remaining part.
            if (state.started)
                state.interface.advance_fade(float(double(state.previous-*state.started)/double(SDL_GetPerformanceFrequency())));
            state.started.reset();
            // The original reads mouse buttons as immediate DirectInput state: a click made
            // and released during the load never reaches the game. Its keyboard is buffered
            // (DIPROP_BUFFERSIZE 10), so queued key events stay.
            SDL_PumpEvents();
            SDL_FlushEvents(SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP);
        }
        state.prepared = false;
    };
    game.set_loading_presenter(&loading, loading.present,
        +[](void* context, const pusu::Level& level, std::uint64_t generation, std::string_view shader) {
            struct ProgressContext { LoadingContext& loading; std::string_view shader; };
            ProgressContext progress{*static_cast<LoadingContext*>(context), shader};
            pusu::loading_trace("level_preparer begin generation=%llu", static_cast<unsigned long long>(generation));
            progress.loading.renderer.prepare_level(level, generation,
                +[](void* context, float value) {
                    auto& progress = *static_cast<ProgressContext*>(context);
                    progress.loading.present(&progress.loading, progress.shader, value);
                }, &progress);
            pusu::loading_trace("level_preparer end");
        },
        +[](void* context, const pusu::RenderScene& scene, std::string_view bsp_path) {
            auto& state = *static_cast<LoadingContext*>(context);
            // Load/on_start can invalidate previous UI shader views. The normal update
            // rebuilds and prepares current UI before rendering; reflections need only the scene.
            pusu::loading_trace("scene_preparer begin generation=%llu", static_cast<unsigned long long>(scene.generation));
            state.renderer.prepare(scene, {});
            pusu::loading_trace("scene_preparer prepared");
            // Everything play can show later (the level's constructed materials: effects, decals, props;
            // every HUD panel, hit mask, crosshair, scope and font; the models effects spawn) loads now,
            // under the picture.
            const auto preload = state.game.preload();
            state.renderer.preload(preload.materials, state.interface.preload_quads(), preload.meshes);
            state.game.preload_sounds();
            pusu::loading_trace("scene_preparer preloaded");
            state.renderer.prepare_reflections(scene, bsp_path);
            pusu::loading_trace("scene_preparer end");
        },
        +[](void* context) {
            static_cast<LoadingContext*>(context)->service_window();
        });
    refresh_game_size();
    game.boot();
    if (!chapter.empty()) game.start_chapter(chapter);
    window.apply(settings);
    // The original interface renders its authored cursor; do not overlay an OS arrow.
    SDL_ShowCursor(SDL_DISABLE);
    std::optional<pusu::Gamepad> gamepad;
    if (!test && settings.gamepad) gamepad.emplace();
    VirtualPad virtual_pad; // Live script "pad"; detached before the Gamepad closes.
    // Opt-in developer controls never change the profile saved by the menus.
    const char* keys_env=std::getenv("PUSU_LIGHTING_KEYS");
    const bool light_keys=renderer.vulkan()&&settings.ray_tracing&&settings.rt_quality&&
                          keys_env&&std::string_view(keys_env)=="1";
    std::optional<pusu::Settings> lighting;
    bool capture_screen{};
    bool relative{}, closing{}, focused{true}, minimized{};
    std::uint64_t interface_revision{};
    pusu::OriginalGraphicsOptions graphics_options;
    CameraProbe camera_probe;
    FrameDump frame_dump;
    // Live settings: the last settings the window and renderer accepted, and the
    // rebuild for a renderer, ray-query device or UI asset change.
    pusu::Settings applied = settings;
    const auto rebuild_renderer = [&](pusu::Settings next) {
        const auto before = settings;
        const bool ui_changed = next.enhanced_ui != before.enhanced_ui;
        live->flush(); // settings.ini is complete before the device goes away (it is re-read if the rebuild crashes).
        if (relative) { SDL_SetRelativeMouseMode(SDL_FALSE); relative = false; }
        try {
            if (ui_changed) {
                if (next.enhanced_ui) { if (!assets.use_enhanced_ui(ui_pack)) throw std::runtime_error("Enhanced UI pack unavailable or incomplete"); }
                else assets.use_original_ui();
                interface.reload_ui();
            }
            const auto accepted = renderer.rebuild(next, before, assets, materials);
            settings = accepted;
            applied = accepted;
            renderer.apply_original_options(interface.graphics_options());
            display_changed = true;
            refresh_game_size();
            if (drawable_width > 0 && drawable_height > 0) renderer.resize(drawable_width, drawable_height);
            game.reprepare_renderer();
            prepared = false;
            live->set_backend(renderer.hardware());
            live->rebuild_finished(accepted, accepted != next);
        } catch (const std::exception& error) {
            if (ui_changed) {
                if (before.enhanced_ui) assets.use_enhanced_ui(ui_pack); else assets.use_original_ui();
                interface.reload_ui();
            }
            live->rebuild_failed(error.what());
        }
    };
    std::uint64_t script_frame{};
    std::size_t script_step{};
    std::deque<std::string> script_shots;
    // Live-script timings: wall time from a settings change to its first presented frame,
    // and the average frame time over the 60 frames before and after.
    struct SwitchTiming { std::string label; Uint64 start{}; double before_ms{}; bool presented{}; double first_ms{}; int after{}; double after_ms{}; std::vector<double> frames; };
    std::optional<SwitchTiming> timing;
    std::deque<double> recent_ms;
    double slowest_ms = 0; // Live scripts: slowest frame since the last "slowest" command.
    std::set<std::string> held_actions; // Live scripts: game actions held down ("hold"/"release").
    Uint64 frame_counter = SDL_GetPerformanceCounter();
    previous = SDL_GetPerformanceCounter();
    const auto frequency = SDL_GetPerformanceFrequency();
    if (!frequency) throw std::runtime_error("SDL performance timer has no frequency");
    StallTrace stall;
    FrameCap frame_cap;
    while (!closing && !game.wants_quit()) {
        stall.finish();
        stall.begin();
        if (test && test->elapsed()>(test->finale?660000:300000)) throw std::runtime_error("Self-test timed out");
        pusu::GameInput input;
        bool pause{};
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) { closing = true; if (script) std::cerr << "Live script: quit event\n"; }
            // A window replaced by a renderer switch may still report its last events.
            if (event.type == SDL_WINDOWEVENT && event.window.windowID != SDL_GetWindowID(window.get())) continue;
            if (event.type == SDL_WINDOWEVENT) {
                if (event.window.event == SDL_WINDOWEVENT_CLOSE) { closing = true; if (script) std::cerr << "Live script: window closed\n"; }
                if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) { focused = false; capture_screen = false; }
                if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) focused = true;
                if (event.window.event == SDL_WINDOWEVENT_MINIMIZED) minimized = true;
                if (event.window.event == SDL_WINDOWEVENT_RESTORED) minimized = false;
                if (event.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED ||
                    event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) display_changed = true;
            }
            if(light_keys&&focused&&!minimized&&(event.type==SDL_KEYDOWN||event.type==SDL_KEYUP)) {
                const auto key=event.key.keysym.scancode;
                if(key>=SDL_SCANCODE_F1&&key<=SDL_SCANCODE_F12) {
                    if(event.type==SDL_KEYUP||event.key.repeat)continue;
                    if(key==SDL_SCANCODE_F12) {
                        lighting.reset();
                        std::cerr<<"Lighting: profile restored\n";
                        continue;
                    }
                    if(!lighting)lighting=settings;
                    auto& cfg=*lighting;
                    if(key==SDL_SCANCODE_F1) {
                        cfg.rt_debug=(cfg.rt_debug+1)%22;
                        std::cerr<<"Lighting: rt_debug="<<cfg.rt_debug<<'\n';
                    } else {
                        const auto toggle=[](bool& flag,const char* name) {
                            flag=!flag;
                            std::cerr<<"Lighting: "<<name<<'='<<flag<<'\n';
                        };
                        switch(key) {
                        case SDL_SCANCODE_F2: toggle(cfg.virtual_light_enabled,"sun"); break;
                        case SDL_SCANCODE_F3: toggle(cfg.ray_shadows,"shadows"); break;
                        case SDL_SCANCODE_F4: toggle(cfg.ray_ao,"AO"); break;
                        case SDL_SCANCODE_F5: toggle(cfg.ray_gi,"GI"); break;
                        case SDL_SCANCODE_F6: toggle(cfg.ray_gi_second_bounce,"continuations"); break;
                        case SDL_SCANCODE_F7: toggle(cfg.ray_reflections,"reflections"); break;
                        case SDL_SCANCODE_F8: toggle(cfg.ray_area_lights,"local lights"); break;
                        case SDL_SCANCODE_F9: toggle(cfg.ray_gi_filter,"GI filter"); break;
                        case SDL_SCANCODE_F10: toggle(cfg.rt_volume,"volume"); break;
                        case SDL_SCANCODE_F11: toggle(cfg.auto_exposure,"meter"); break;
                        default: break;
                        }
                    }
                    continue;
                }
            }
            if (gamepad) gamepad->event(event);
            if (event.type == SDL_CONTROLLERBUTTONDOWN || event.type == SDL_CONTROLLERBUTTONUP) {
                if (!focused || minimized || !gamepad || !gamepad->accepts(event)) continue;
                if (event.type == SDL_CONTROLLERBUTTONUP && event.cbutton.button == SDL_CONTROLLER_BUTTON_START) {
                    event = {};
                    event.type = SDL_KEYUP;
                    event.key.keysym.scancode = SDL_SCANCODE_ESCAPE;
                }
            }
            const auto mouse = menu_mouse(window, event);
            const bool consumed = interface.input(event, mouse.point, mouse.outside, mouse.off_screen);
            if (focused && !minimized && !consumed) {
                // A short press and release can arrive in the same event pump.
                if (!test && interface.action_pressed("screenshot", event)) capture_screen = true;
                if (event.type == SDL_MOUSEMOTION && relative) {
                    input.mouse_x += float(event.motion.xrel);
                    input.mouse_y += float(event.motion.yrel);
                }
                // 004576a0 and 0045d760 dispatch Escape on release, in separate game/menu routes.
                if (event.type == SDL_KEYUP && event.key.keysym.scancode == SDL_SCANCODE_ESCAPE)
                    pause = true;
                if (interface.retry_released(event)) input.retry = true;
                // Diagnostic (PUSU_LOADING_QUEUE="name image checkpoint;..."): each F10 queues the next
                // entry exactly as the load_level / load_level_without_image / checkpoint_load hosts do.
                if (event.type == SDL_KEYUP && event.key.keysym.scancode == SDL_SCANCODE_F10)
                    if (const char* queue = std::getenv("PUSU_LOADING_QUEUE"); queue && *queue) {
                        static std::size_t next{};
                        std::istringstream entries(queue);
                        std::string entry;
                        for (std::size_t i = 0; std::getline(entries, entry, ';'); ++i) if (i == next) {
                            std::istringstream words(entry);
                            std::string name; int image{}, checkpoint{};
                            if (words >> name >> image >> checkpoint) game.debug_queue_level(name, image, checkpoint);
                        }
                        ++next;
                    }
            }
        }
        if (closing || game.wants_quit()) break;
        stall.mark("events");
        const auto now = SDL_GetPerformanceCounter();
        // PUSU_SCRIPT_STEP=<s>: a live script's fixed frame step (default one 30 Hz tick); 1/120 renders four
        // frames per game tick, as a fast display does, independent of how fast this machine draws. 0: wall clock.
        static const double fixed_step = [] {
            const char* value = std::getenv("PUSU_SCRIPT_STEP");
            return value && *value ? std::stod(value) : 1.0 / 30;
        }();
        const double elapsed = script && fixed_step > 0 ? fixed_step : double(now - previous) / double(frequency);
        if (script) {
            const double frame_ms = double(now - frame_counter) * 1000.0 / double(frequency);
            frame_counter = now;
            slowest_ms = std::max(slowest_ms, frame_ms);
            if (timing && timing->presented && ++timing->after <= 60) { timing->after_ms += frame_ms; timing->frames.push_back(frame_ms); }
            if (timing && timing->after == 60) {
                auto sorted = timing->frames;
                std::sort(sorted.begin(), sorted.end());
                std::cerr << "Live switch " << timing->label << ": first frame after " << timing->first_ms << " ms; frame time before "
                          << timing->before_ms << " ms, after " << timing->after_ms / 60 << " ms (median " << sorted[30] << ", slowest "
                          << sorted.back() << "); " << process_memory() << '\n';
                timing.reset();
            }
            if (!timing) { recent_ms.push_back(frame_ms); if (recent_ms.size() > 60) recent_ms.pop_front(); }
        }
        live->update(float(elapsed));
        previous = now;
        const bool active = focused && !minimized;
        const bool wants_relative = active && interface.wants_relative_mouse();
        if (wants_relative != relative) {
            if (SDL_SetRelativeMouseMode(wants_relative ? SDL_TRUE : SDL_FALSE) != 0)
                throw std::runtime_error(std::string("Relative mouse input: ") + SDL_GetError());
            relative = wants_relative;
            input.mouse_x = input.mouse_y = 0;
        }
        if (script && active) {
            for (; script_step < script->steps.size() && script->steps[script_step].frame <= script_frame; ++script_step) {
                const auto& step = script->steps[script_step];
                // "await update": hold the script (frames still count) until the update worker is idle.
                if (step.command == "await" && updates.busy()) break;
                std::cerr << "Live script frame " << script_frame << ": " << step.command << ' ' << step.key << ' ' << step.value << '\n';
                if (step.command == "quit") closing = true;
                else if (step.command == "shot") script_shots.push_back(step.key);
                else if (step.command == "save") game.save(script->directory / (step.key + ".sav"));
                else if (step.command == "menu") interface.show_menu(step.key);
                else if (step.command == "memory") std::cerr << "Live memory " << step.key << ": " << process_memory() << '\n';
                else if (step.command == "slowest") {
                    std::cerr << "Live slowest " << step.key << ": " << slowest_ms << " ms; retry checkpoint '" << game.retry_checkpoint() << "'\n";
                    slowest_ms = 0;
                }
                else if (step.command == "hold") held_actions.insert(step.key);
                else if (step.command == "release") held_actions.erase(step.key);
                else if (step.command == "key") { // Press and release a key (SDL scancode name), as the player would.
                    const auto code = SDL_GetScancodeFromName(step.key.c_str());
                    if (code == SDL_SCANCODE_UNKNOWN) throw std::runtime_error("Unknown key " + step.key);
                    SelfTest::press_key(code);
                }
                else if (step.command == "press") { if (!live->action({step.key, {}, -1})) game.action({step.key, {}, -1}); }
                else if (step.command == "await") {}
                else if (step.command == "pad") virtual_pad.set(step.key, step.value == "down");
                else if (step.command == "reset") { if (auto* vulkan = renderer.vulkan()) vulkan->restart_history(); }
                else {
                    std::string error;
                    if (!timing) {
                        double sum{};
                        for (double ms : recent_ms) sum += ms;
                        timing = SwitchTiming{{}, SDL_GetPerformanceCounter(), recent_ms.empty() ? 0 : sum / double(recent_ms.size())};
                    }
                    timing->label += (timing->label.empty() ? "" : " ") + step.key + "=" + step.value;
                    if (!live->set(step.key, step.value, &error)) throw std::runtime_error("Live script refused " + step.key + "=" + step.value + ": " + error);
                }
            }
            ++script_frame;
            if (closing) break;
        }
        stall.mark("script");
        if (auto next = live->take_rebuild()) rebuild_renderer(std::move(*next));
        if (live->install_requested()) { live->flush(); install = true; break; } // The new version reads settings.ini.
        game.switch_ragdolls(settings.ragdolls);
        if (!test && settings.gamepad != gamepad.has_value()) {
            if (settings.gamepad) gamepad.emplace(); else gamepad.reset();
        }
        if (!active) {
            capture_screen = false;
            media.update(float(elapsed));
            SDL_Delay(10);
            continue;
        }
        if (!interface.captures_input()) {
            int count{};
            const Uint8* keys = SDL_GetKeyboardState(&count);
            std::array<Uint8,SDL_NUM_SCANCODES> replay{};
            Uint32 buttons = test ? 0 : SDL_GetMouseState(nullptr, nullptr);
            if(test && test->harabe)test->harabe_input(interface,replay,buttons);
            else if(test && test->finale){
                const auto action=test->finale_action(game);
                if(!action.empty()){
                    const auto key=interface.binding(action);
                    if(key==SDL_SCANCODE_UNKNOWN)throw std::runtime_error("Missing finale movement binding");
                    replay.at(key)=1;
                }
            } else if (test && test->walking && test->capture.empty()) {
                const auto forward=interface.binding("forward");
                if (forward==SDL_SCANCODE_UNKNOWN) throw std::runtime_error("No forward key");
                replay.at(forward)=1;
            }
            if (!test && !held_actions.empty()) { // Live script: keys held like a player would.
                std::copy_n(keys, std::min<std::size_t>(std::size_t(count), replay.size()), replay.begin());
                for (const auto& action : held_actions) {
                    if (const auto key = interface.binding(action); key != SDL_SCANCODE_UNKNOWN) replay.at(key) = 1;
                    buttons |= interface.mouse_binding(action); // e.g. fire on the left button
                }
            }
            const auto keyboard=test || !held_actions.empty() ? std::span<const Uint8>(replay) : std::span<const Uint8>(keys, std::size_t(count));
            const auto down = [&](std::string_view action) { return interface.action_down(action, keyboard, buttons); };
            input.forward_down = down("forward"); input.backward_down = down("back");
            input.right_down = down("right"); input.left_down = down("left");
            input.fire = down("fire") || (test && test->hold_fire); input.crouch = down("crouch"); input.walk = down("walk");
            // Gameplay owns each original action's edge, repeat and toggle semantics.
            input.use = down("use"); input.jump = down("jump");
            input.reload = down("reload"); input.change_weapon = down("next_weapon");
            input.drop_weapon = down("drop_weapon"); input.aim = down("aim");
            input.pistol = down("weapon_1"); input.rifle = down("weapon_2");
            if (gamepad) gamepad->poll(input);
        } else capture_screen = false;
        input.pause = pause;
        stall.mark("input");
        if (pusu::loading_trace_enabled()) pusu::loading_trace("frame input"); // input-to-screen latency
        refresh_game_size();
        // Completion callbacks may replace scene/UI storage; finish them before borrowing draw data.
        const auto media_start = CameraProbe::Clock::now();
        media.update(float(elapsed));
        stall.mark("media");
        const bool harabe=test && test->harabe;
        // Match check_gamepad from the first chapter update, including clock initialization.
        const float simulation_step=harabe ? (test->level.empty() ? 0.f : 1.f/30) : float(elapsed);
        if (!camera_probe.feed(game, input, elapsed)) closing = true;
        const double probe_mouse = input.mouse_x;
        const auto update_start = CameraProbe::Clock::now();
        game.update(simulation_step, input);
        stall.mark("update");
        camera_probe.cpu_ms = {CameraProbe::ms(update_start, media_start),
                               CameraProbe::ms(CameraProbe::Clock::now(), update_start)};
        if(harabe)test->observe_harabe(game,interface,media);
        media.apply_settings();
        // A change the window or renderer refuses restores the last accepted settings.
        try {
            if (settings.vsync != applied.vsync) renderer.take_window(); // swap interval: needs the window current
            window.apply(settings);
            renderer.apply_settings(lighting?*lighting:settings);
            applied = settings;
        } catch (const std::exception& error) {
            if (settings == applied) throw;
            settings = applied;
            window.apply(settings);
            renderer.apply_settings(lighting?*lighting:settings);
            live->rejected(error.what());
        }
        const auto& original_options = interface.graphics_options();
        const bool graphics_changed = original_options != graphics_options;
        renderer.apply_original_options(original_options);
        refresh_game_size();
        if (drawable_width <= 0 || drawable_height <= 0) continue;
        renderer.resize(drawable_width, drawable_height);
        stall.mark("settings");
        const auto scene = game.frame();
        stall.mark("frame");
        // Simulation includes the update following the checkpoint and the capture update.
        if(test && test->walking && test->capture.empty()) {
            if(!test->first_update_tick)test->first_update_tick=scene.tick_milliseconds;
            test->walk_end_tick=scene.tick_milliseconds;
        }
        const bool scene_changed = game.scene_changed();
        const auto revision = interface.resource_revision();
        // Vulkan admits the current scene and UI in render(), after retiring its frame slot.
        if (!renderer.vulkan() && (!prepared || scene_changed || graphics_changed || revision != interface_revision)) {
            renderer.prepare(scene, interface.draw_data());
            prepared = true;
            interface_revision = revision;
            graphics_options = original_options;
        }
        const bool end_walk=test && test->walking && test->capture.empty() &&
            test->last-test->moving>=std::chrono::seconds(3);
        if(test && renderer.vulkan())
            renderer.vulkan()->set_gpu_timing(test->walking && test->capture.empty() && !end_walk);
        const auto trace_render_start = CameraProbe::Clock::now();
        // Presentation keepalive is for loads only: off in play (no copies, no repeats). A queued
        // load may keep this frame on screen (private checkpoints): OpenGL keeps a copy then.
        renderer.set_present_keepalive(std::chrono::nanoseconds{0});
        renderer.keep_presented_copy(game.load_pending());
        renderer.render(scene, interface.draw_data());
        const double trace_render_ms = CameraProbe::ms(CameraProbe::Clock::now(), trace_render_start);
        stall.mark("render");
        if (!script_shots.empty() && (!renderer.vulkan() || renderer.vulkan()->frame_ready())) {
            const auto shot = screenshot(window, renderer.vulkan());
            std::filesystem::copy_file(shot, script->directory / (script_shots.front() + ".png"), std::filesystem::copy_options::overwrite_existing);
            std::filesystem::remove(shot);
            script_shots.pop_front();
        }
        if (capture_screen && (!renderer.vulkan() || renderer.vulkan()->frame_ready())) {
            screenshot(window, renderer.vulkan());
            capture_screen = false;
        }
        std::filesystem::path evidence;
        if ((end_walk || (harabe && test->sample>SelfTest::last_sample) || (test && test->finale && test->scroll_delta>=60)) && (!renderer.vulkan() || renderer.vulkan()->frame_ready()))
            evidence=screenshot(window,renderer.vulkan());
        // Keep the dimensions of the evidence frame across pause and checkpoint reload.
        if(test && test->capture.empty()) {
            test->width=drawable_width;
            test->height=drawable_height;
            if(auto* vk=renderer.vulkan())vk->scene_size(test->internal_width,test->internal_height);
            else { test->internal_width=drawable_width; test->internal_height=drawable_height; }
        }
        if (frame_dump && camera_probe.driving) frame_dump.capture(window, renderer.vulkan(), camera_probe.phase, scene);
        stall.mark("capture");
        renderer.set_present_rate_cap(settings.frame_rate_cap); // loads repeat their picture at the cap too
        frame_cap.wait(settings.frame_rate_cap);
        const bool presented = renderer.present();
        stall.mark("present");
        // 0042f3f0/0042edf0 restart the frame clock when loading ends. Our first frame after a
        // load can still be long (Vulkan pipelines and acceleration structures for the new scene,
        // drawn while the last loading picture stays on screen); that is loading too, so the next
        // update must not run the game forward by it.
        if (loading.finished && presented) {
            loading.finished = false;
            previous = SDL_GetPerformanceCounter();
        }
        if (pusu::loading_trace_enabled()) {
            // Every frame for 3 s after a scene generation change, otherwise one per second.
            static std::uint64_t trace_generation{};
            static CameraProbe::Clock::time_point trace_changed{}, trace_last{};
            const auto now = CameraProbe::Clock::now();
            if (scene.generation != trace_generation) { trace_generation = scene.generation; trace_changed = now; }
            if (now - trace_changed < std::chrono::seconds(3) || now - trace_last >= std::chrono::seconds(1)) {
                trace_last = now;
                const auto ui = interface.snapshot();
                pusu::loading_trace("frame %s level=%d generation=%llu tick=%u menu=%d quads=%zu fade=%.2f elapsed_ms=%.1f render_ms=%.1f presented=%d",
                    interface.menu_visible() ? "menu" : "game", scene.level != nullptr,
                    static_cast<unsigned long long>(scene.generation), scene.tick_milliseconds,
                    int(interface.menu_visible()), interface.draw_data().size(), ui.fading ? ui.fade_alpha : 0.f,
                    elapsed * 1000, trace_render_ms, int(presented));
            }
        }
        if (presented)
            camera_probe.presented(game, scene, elapsed, probe_mouse,
                                   renderer.vulkan() ? renderer.vulkan()->generated_present_ns() : 0,
                                   renderer.vulkan() ? renderer.vulkan()->paced_midpoint_ready_ns() : 0,
                                   renderer.vulkan() ? renderer.vulkan()->paced_native_present_ns() : 0);
        stall.mark("frame_log");
        camera_probe.pace();
        if (presented) {
            if (timing && !timing->presented) {
                timing->first_ms = double(SDL_GetPerformanceCounter() - timing->start) * 1000.0 / double(frequency);
                timing->presented = true;
            }
            if(test && renderer.vulkan())test->counts=renderer.vulkan()->frame_counts();
            interface.console_presented(scene.tick_milliseconds);
            stall.mark("probe");
            renderer.after_present(scene, interface.draw_data());
            stall.mark("after_present");
            if (test) {
                test->presented(game,scene,interface,media);
                if((test->finale || harabe) && !evidence.empty()){
                    test->capture=std::move(evidence);
                    test->credits_done=test->finale;
                    break;
                }
                if (!evidence.empty()) {
                    test->movement=game.end_movement_trace();
                    test->times.pop_back(); // Exclude synchronous readback and PNG encoding.
                    test->capture=std::move(evidence);
                    SelfTest::press_key(SDL_SCANCODE_ESCAPE);
                }
                if (test->restore==SelfTest::Restore::done) break;
            }
        }
    }
    if(test)test->loop_exit=SelfTest::Clock::now();
    if(test && renderer.vulkan())test->gpu_times=renderer.vulkan()->take_gpu_times();
    if (relative) SDL_SetRelativeMouseMode(SDL_FALSE);
    SDL_ShowCursor(SDL_ENABLE);
    live->flush(); // Quit: the last change reaches settings.ini before the game exits.
    game.finish_save_writes(); // checkpoint-save: quit waits for the last checkpoint file.
    return 0;
}
void capabilities() {
    auto emit=[](std::string_view name,const pusu::VulkanCapabilities& c){
        auto boolean=[](bool value){return value?"true":"false";};
        std::cout<<"{\"name\":"<<json_string(name)<<",\"available\":"<<boolean(c.available);
        if(!c.available)std::cout<<",\"error\":"<<json_string(c.error);
        std::cout<<",\"features\":{\"hardware_ray_tracing\":"<<boolean(c.hardware_ray_tracing)
            <<",\"msaa\":"<<boolean(c.msaa)<<",\"anisotropy\":"<<boolean(c.anisotropy)
            <<",\"bloom\":"<<boolean(c.bloom)<<",\"gamma\":"<<boolean(c.gamma)<<",\"vsync\":"<<boolean(c.vsync)
            <<",\"ray_shadows\":"<<boolean(c.ray_shadows)<<",\"ray_reflections\":"<<boolean(c.ray_reflections)
            <<",\"ray_ao\":"<<boolean(c.ray_ao)
            <<",\"ray_gi\":"<<boolean(c.ray_gi)
            <<",\"ray_contacts\":"<<boolean(c.ray_contacts)
            <<",\"ray_area_lights\":"<<boolean(c.ray_area_lights)
            <<",\"ray_ao_filter\":"<<boolean(c.ray_ao_filter)
            <<",\"temporal_upscale\":"<<boolean(c.temporal_upscale)
            <<",\"fsr_upscale\":"<<boolean(c.fsr_upscale)
            <<",\"fsr_frame_generation\":"<<boolean(c.fsr_frame_generation)
            <<",\"hdr_tonemapping\":"<<boolean(c.hdr_tonemapping)<<"},\"hardware\":{\"vendor\":"<<json_string(c.vendor)
            <<",\"renderer\":"<<json_string(c.renderer)<<",\"version\":"<<json_string(c.version)
            <<",\"max_msaa\":"<<c.max_msaa<<",\"max_anisotropy\":"<<c.max_anisotropy;
        auto values=[](std::string_view name,const std::vector<int>& values){
            std::cout<<",\""<<name<<"\":[";
            for(std::size_t i=0;i<values.size();++i){if(i)std::cout<<',';std::cout<<values[i];}
            std::cout<<']';
        };
        values("msaa_values",c.msaa_values);values("anisotropy_values",c.anisotropy_values);
        std::cout<<",\"present_modes\":[";
        for(std::size_t i=0;i<c.present_modes.size();++i){if(i)std::cout<<',';std::cout<<json_string(c.present_modes[i]);}
        std::cout<<"]}}";
    };
    std::cout<<"{\"renderers\":[";
    bool first=true;
    for(std::string_view name:{"opengl","vulkan"}) {
        pusu::VulkanCapabilities result;
        try {
            pusu::Settings settings;settings.renderer=name;
            Window window(settings,true);
            result=window.vulkan()?pusu::query_vulkan_capabilities(window.get()):opengl_capabilities(window.get());
        } catch(const std::exception& error){result={};result.error=error.what();}
        if(!first)std::cout<<',';first=false;emit(name,result);
    }
    std::cout<<"]}\n";
}
class Images {
public:
    Images() {
        constexpr int formats = IMG_INIT_JPG | IMG_INIT_PNG;
        const int initialized = IMG_Init(formats);
        if ((initialized & formats) != formats) {
            const std::string error = IMG_GetError();
            IMG_Quit();
            throw std::runtime_error("SDL image decoding: " + error);
        }
    }
    ~Images() { IMG_Quit(); }
    Images(const Images&) = delete;
    Images& operator=(const Images&) = delete;
};
class InstalledActivity {
public:
    explicit InstalledActivity(const std::filesystem::path& root) {
        if (!std::filesystem::exists(std::filesystem::symlink_status(root / ".pusu-native-owned"))) return;
        // ponytail: match the importer's parent-wide lock; split by root if parallel installs matter.
#ifdef _WIN32 // platform: Windows cannot lock a directory; a lock file in the installation stands in for it
        fd_ = pusu::platform::open_file(root / ".pusu-native-activity.lock", _O_RDWR | _O_CREAT);
        if (fd_ < 0 || !pusu::platform::try_lock(fd_, false)) {
#else
        fd_ = ::open(root.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (fd_ < 0 || ::flock(fd_, LOCK_SH | LOCK_NB)) {
#endif
            if (fd_ >= 0) ::close(fd_);
            fd_ = -1;
            throw std::runtime_error("Native installation update is in progress or its activity lock is unavailable");
        }
    }
    ~InstalledActivity() { if (fd_ >= 0) ::close(fd_); }
    InstalledActivity(const InstalledActivity&) = delete;
    InstalledActivity& operator=(const InstalledActivity&) = delete;
private:
    int fd_{-1};
};
} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32 // platform: a GUI exe started from a command prompt prints --help/--version there
    const bool console = pusu::platform::attach_parent_console();
#endif
    SelfTest test;
    try {
        const auto request = options(argc, argv);
        if (!request.renderer.empty() && request.renderer != "opengl" && request.renderer != "vulkan")
            throw std::runtime_error("Unsupported requested renderer '" + request.renderer +
                                     "'; implemented backends are opengl and vulkan");
        if (request.help) {
            std::cout <<
                "Usage: pusu-game [--data DIR] [--settings FILE] [--renderer opengl|vulkan]\n"
                "       pusu-game --chapter ID [--data DIR] [--settings FILE] [--renderer opengl|vulkan]\n"
                "       pusu-game --self-test NEW.json [--chapter 2|14] [--data DIR] [--settings FILE] [--renderer opengl|vulkan]\n"
                "       pusu-game --list-renderers\n"
                "       pusu-game --capabilities\n"
                "       pusu-game --version\n\n"
                "--data DIR        Original game data extracted by the native installer.\n"
                "--settings FILE   Native key=value settings (missing file uses defaults).\n"
                "--chapter ID      Test chapter 1..14 or a native ID in a fresh temporary profile.\n"
                "                  Saves stay there and do not count toward campaign progress.\n"
                "--list-renderers  Implemented backend names without opening a window.\n"
                "--capabilities    JSON with actual OpenGL/Vulkan display/device capabilities.\n"
                "--version         Print the game version.\n\n"
                "All settings and updates are in the menus: AYARLAR > GELIŞMIŞ and YENI SÜRÜM.\n"
                "Menu input follows the authored controls. Escape pauses/resumes play.\n"
                "Controls and save/load are available in the original menus.\n"
                "Windows are resizable/high-DPI; fullscreen uses the desktop unless refresh_hz is set.\n"
                "Vulkan requires a presentable Vulkan 1.2 descriptor-indexing/BDA device.\n"
                "Unsupported saved MSAA, anisotropy, VSync or ray-query requests fail explicitly.\n"
                "Disable ray_tracing explicitly on devices without hardware ray queries.\n"
                "HDR tone mapping outputs SDR, not HDR10; virtual lighting is opt-in.\n"
                "With rt_quality 0, ray shadows affect only the enabled virtual light.\n"
                "With rt_quality 1-5, characters, objects and level lights also cast ray shadows.\n"
                "Original baked lighting is kept in both cases.\n";
            return 0;
        }
        if (request.list) { std::cout << "opengl\nvulkan\n"; return 0; }
        if (request.version) { std::cout << "pusu-game " PUSU_VERSION "\n"; return 0; }
#ifdef _WIN32 // platform: portable ZIP: import the original game into the default data folder
        if (!request.import.empty()) {
            const auto destination = request.import_destination.empty() ? pusu::user_data_directory() / "data"
                                                                         : request.import_destination;
            std::cout << "Importing " << request.import.string() << " into " << destination.string() << '\n';
            int shown = -1;
            pusu::extract_source(request.import, destination, [&](double fraction, std::string_view message) {
                const int percent = int(std::clamp(fraction, 0.0, 1.0) * 100);
                if (percent != shown) { shown = percent; std::cout << percent << "% " << message << std::endl; }
            });
            std::cout << "Done. " << (request.import_destination.empty() ? "Start pusu-game.exe to play.\n"
                : "Start pusu-game.exe --data \"" + destination.string() + "\" to play.\n");
            return 0;
        }
#endif
#ifdef _WIN32 // platform: GetModuleFileNameW
        const auto runtime_root = std::filesystem::canonical(pusu::platform::executable_path()).parent_path().parent_path();
#else
        const auto runtime_root = std::filesystem::canonical("/proc/self/exe").parent_path().parent_path();
#endif
        const InstalledActivity activity(runtime_root);
        if (request.capabilities) { capabilities(); return 0; }
        if (!request.report.empty()) {
            test.open(request.report);
            if(request.chapter==pusu::Game::chapter_level("2")) {
                test.harabe=true;
                test.cues={{"sound/gun/outdoor/gun_pistol_desert/shoot.ogg"},
                           {"sound/gun/outdoor/gun_pistol_desert/reload.ogg"}};
            } else if(!request.chapter.empty())test.start_finale();
        }
        // Without a launcher, interactive starts must open with settings that work.
        const bool interactive = !test.file && request.chapter.empty() && request.live_script.empty();
        std::vector<std::string> notes;
        pusu::Settings settings;
        try { settings = pusu::read_settings(request.settings); }
        catch (const std::exception& error) {
            if (!interactive) throw;
            const auto message = std::string("Ayar dosyası okunamadı:\n") + error.what();
            const SDL_MessageBoxButtonData buttons[]{
                {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Varsayılanlarla başlat"},
                {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Çık"}};
            const SDL_MessageBoxData box{SDL_MESSAGEBOX_ERROR, nullptr, "Pusu: Uyanış", message.c_str(), 2, buttons, nullptr};
            int choice = 0;
            if (SDL_ShowMessageBox(&box, &choice) != 0 || choice != 1) throw;
            std::error_code ignored;
            std::filesystem::rename(request.settings, request.settings.string() + ".bad", ignored);
            notes.push_back("Ayar dosyası bozuktu; varsayılan ayarlarla başlatıldı.");
        }
        if (!request.updated.empty()) {
            std::string_view tag = request.updated;
            if (tag.starts_with('v')) tag.remove_prefix(1);
            if (tag.ends_with("-linux")) tag.remove_suffix(6);
            std::cerr << "pusu-game " PUSU_VERSION ": started after an update to " << tag << '\n';
            notes.push_back("Pusu " + std::string(tag) + " sürümüne güncellendi.");
        }
        if (!request.update_failed.empty()) {
            std::cerr << "pusu-game " PUSU_VERSION ": update failed: " << request.update_failed << '\n';
            notes.push_back("Güncelleme yapılmadı.\n" + pusu::update_failure_text(request.update_failed));
        }
        if (!request.renderer.empty()) settings.renderer = request.renderer;
        if (settings.renderer != "opengl" && settings.renderer != "vulkan")
            throw std::runtime_error("Unsupported requested renderer '" + settings.renderer +
                                     "'; implemented backends are opengl and vulkan");
        try { pusu::validate_fsr(settings); }
        catch (const std::exception&) {
            if (!interactive) throw;
            settings.fsr_upscale = settings.fsr_frame_generation = false;
            notes.push_back("FSR ayarları geçersizdi; FSR kapatıldı.");
        }
        test.fsr_upscale=settings.fsr_upscale;
        test.fsr_frame_generation=settings.fsr_frame_generation;
        test.renderer=settings.renderer;
        test.rays=settings.renderer=="vulkan" && settings.ray_tracing;
        test.ray_ao=test.rays && settings.ray_ao;
        test.ray_gi=test.rays && settings.ray_gi;
        test.ray_gi_second_bounce=test.ray_gi && settings.ray_gi_second_bounce;
        test.ray_gi_filter=test.ray_gi && test.ray_ao && settings.ray_ao_filter && settings.ray_gi_filter;
        test.ray_contacts=test.rays && settings.ray_contacts;
        test.ray_area_lights=test.rays && settings.ray_area_lights;
        // Both belong to the physical pipeline; the legacy path ignores them.
        test.ray_caster_shadows=test.rays && settings.rt_quality && settings.ray_caster_shadows;
        test.ray_dynamic_lights=test.rays && settings.rt_quality && settings.ray_dynamic_lights;
        test.ray_ao_filter=test.ray_ao && settings.ray_ao_filter;
        test.temporal_upscale=settings.renderer=="vulkan" && settings.render_scale<100 && settings.temporal_upscale;
        test.msaa=settings.msaa;
        // In-game update: only an owned installation updates itself (a test profile never does).
        const bool owned = std::filesystem::exists(std::filesystem::symlink_status(runtime_root / ".pusu-native-owned"));
        pusu::UpdateClient updates(owned && !test.file && request.chapter.empty() ? runtime_root : std::filesystem::path{});
        bool install = false;
        {
            pusu::AssetStore assets(request.data);
            if (settings.enhanced_ui && !assets.use_enhanced_ui(runtime_root / "share/pusu/enhanced-ui"))
                std::cerr << "Enhanced UI pack unavailable or incomplete; using original UI.\n";
            if (test.file && !test.finale && !test.harabe && settings.restore_opening_dialogue) {
                constexpr auto authored = "sound/dialog/indoor_small/mafya-GAIN_04.ogg";
                constexpr auto corrected = "sound/dialog/bot/indoor_small/mafya-GAIN_04.ogg";
                test.cues.insert(test.cues.begin()+2, SelfTest::Cue{assets.contains(authored) ? authored : corrected});
            }
            if (!test.file && !request.chapter.empty()) isolate_chapter(request.chapter);
            pusu::MaterialLibrary materials(assets);
            const auto open_window = [&] {
                try { return std::make_unique<Window>(settings, false); }
                catch (const std::exception& error) {
                    if (!interactive) throw;
                    std::cerr << "pusu-game: " << error.what() << ", opening a plain window\n";
                }
                // A missing display or fullscreen mode: a centred window on the first display.
                settings.display_index = -1; settings.refresh_hz = 0; settings.fullscreen = false;
                try {
                    auto window = std::make_unique<Window>(settings, false);
                    notes.push_back("Kaydedilen ekran bulunamadı; pencere kipinde başlatıldı.");
                    return window;
                } catch (const std::exception& error) { std::cerr << "pusu-game: " << error.what() << '\n'; }
                settings.renderer = settings.renderer == "vulkan" ? "opengl" : "vulkan";
                settings.fsr_upscale = settings.fsr_frame_generation = false;
                notes.push_back(settings.renderer == "opengl" ? "Vulkan açılamadı, OpenGL ile başlatıldı." : "OpenGL açılamadı, Vulkan ile başlatıldı.");
                return std::make_unique<Window>(settings, false);
            };
            const auto window = open_window();
            Images images;
            const bool isolated = test.file || !request.chapter.empty();
            const auto script = request.live_script.empty() ? std::optional<LiveScript>() : LiveScript::read(request.live_script);
            game_loop(*window, assets, materials, settings, isolated ? pusu::user_settings_file() : request.settings,
                      test.file ? &test : nullptr, request.chapter, runtime_root / "share/pusu/enhanced-ui",
                      script ? &*script : nullptr, std::move(notes), updates, install);
            if(test.file)test.game_released=SelfTest::Clock::now();
        }
        if (install) {
            // Window, renderer and audio are closed; the activity lock closes with exec.
            auto runtime = updates.take_runtime();
            const auto release = updates.release();
            if (!runtime || !release) throw std::runtime_error("Update install requested without a verified download");
            std::cerr << "pusu-game " PUSU_VERSION ": installing " << release->tag << '\n';
            pusu::install_and_restart(*runtime, *release, runtime_root, std::filesystem::absolute(request.data),
                                      std::filesystem::absolute(request.settings));
        }
        if(test.file)test.platform_released=SelfTest::Clock::now();
        if(test.file && test.fsr_upscale && !test.counts.upscaled)
            throw std::runtime_error("No FSR upscale dispatch during self-test");
        if(test.file && test.fsr_frame_generation && !test.counts.generated)
            throw std::runtime_error("No generated presentation during self-test");
        return !test.file || test.finish({}) ? 0 : 1;
    } catch (const pusu::LoadQuit&) {
        if (!test.file) return 0;
        try { test.finish("Quit during loading"); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; }
        return 1;
    } catch (const std::exception& error) {
        if (test.file) {
            try { test.finish(error.what()); }
            catch (const std::exception& write_error) { std::cerr << write_error.what() << '\n'; }
        }
        std::cerr << "pusu-game: " << error.what() << '\n';
#ifdef _WIN32 // platform: started from Explorer there is no console to read the reason in
        if (!test.file && !console) {
            std::error_code missing;
            const bool no_data = !std::filesystem::exists(pusu::user_data_directory() / "data" / "font", missing);
            pusu::platform::message_box("Pusu: Uyanış", no_data ?
                "Pusu needs the original game data.\n\nRun the Pusu setup program, or open a command prompt in this folder and run one of:\n\n"
                "  pusu-game.exe --import \"D:\\\"   (the original disc)\n"
                "  pusu-game.exe --import \"C:\\Program Files (x86)\\Pusu\"   (installed original game)\n"
                "  pusu-game.exe --import Pusu.zip   (a ZIP of the game or disc files)\n\n"
                "Details: " + std::string(error.what()) : std::string(error.what()), true);
        }
#endif
        return 1;
    }
}

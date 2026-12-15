#include "game.hpp"
#include "resources.hpp"
#include <SDL.h>
#include <SDL_mixer.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <iostream>
#include <stdexcept>

using namespace pusu;

namespace pusu { void check_stream_restore(const AssetStore&); }

// Observe the actual SDL_mixer channel as soon as playback starts. Checking only
// the final MediaSnapshot misses a setter running after the first possible mix.
static int initial_gain = -1, channel = -1;
#ifdef Mix_PlayChannel
// SDL_mixer before 2.6 expands Mix_PlayChannel into Mix_PlayChannelTimed.
extern "C" int __real_Mix_PlayChannelTimed(int, Mix_Chunk*, int, int);
extern "C" int __wrap_Mix_PlayChannelTimed(int index, Mix_Chunk* chunk, int loops, int ticks) {
    channel = __real_Mix_PlayChannelTimed(index, chunk, loops, ticks);
#else
extern "C" int __real_Mix_PlayChannel(int, Mix_Chunk*, int);
extern "C" int __wrap_Mix_PlayChannel(int index, Mix_Chunk* chunk, int loops) {
    channel = __real_Mix_PlayChannel(index, chunk, loops);
#endif
    initial_gain = channel < 0 ? -1 : Mix_Volume(channel, -1);
    return channel;
}

// Count actual stereo PCM after all channel effects, including gain and pause.
// A running cursor alone cannot distinguish a decoded stream from silence.
struct Output {
    std::atomic<unsigned> frames{}, left{}, right{};
    std::array<Sint16,8192> pcm{};
    bool resume{};
    explicit Output(bool resume_playback=false) : resume(resume_playback) {}
    static void SDLCALL observe(void* data, Uint8* bytes, int length) {
        auto& out=*static_cast<Output*>(data);
        auto* pcm=reinterpret_cast<const Sint16*>(bytes);
        unsigned l=0,r=0;
        for(int i=0;i+1<length/2;i+=2){
            l+=pcm[i]!=0;
            r+=pcm[i+1]!=0;
        }
        const auto offset=out.frames.load()*2;
        // The device can mix a paused buffer between hook installation and resume.
        if(out.resume && !offset && !l && !r)return;
        if(offset<out.pcm.size())
            std::copy_n(pcm,std::min<std::size_t>(length/2,out.pcm.size()-offset),out.pcm.begin()+offset);
        out.left+=l;
        out.right+=r;
        out.frames+=length/4;
    }
    void check(Media& media, bool silent) {
        Mix_SetPostMix(observe,this);
        struct Detach { ~Detach(){ Mix_SetPostMix(nullptr,nullptr); } } detach;
        if(resume)media.pause_game(false);
        for(int i=0;i<400;++i) {
            SDL_Delay(5);
            media.update(0.005f);
            if(frames>=4096 && (silent || (left && right))) break;
        }
        std::cout<<" output_frames="<<frames<<" left_nonzero="<<left<<" right_nonzero="<<right<<'\n';
        if(frames<4096 || (silent ? left || right : !left || !right))
            throw std::runtime_error(silent?"PCM during pause":"Missing stereo PCM");
    }
};

static void check_pause(Media& media, std::string_view path, bool stream) {
    auto cursor=[&] {
        const auto state=media.snapshot();
        if(state.sounds.size()!=1 || state.sounds.front().path!=path || state.sounds.front().stream!=stream)
            throw std::runtime_error("Unexpected audio source during output check");
        return state.sounds.front().seconds;
    };
    std::cout<<path<<'\n';
    Output{}.check(media,false);
    media.pause_game(true);
    const auto paused=cursor();
    auto saved=media.snapshot();
    Output{}.check(media,true);
    if(cursor()!=paused)throw std::runtime_error("Paused playhead advanced");
    Output uninterrupted(true);
    uninterrupted.check(media,false);
    if(cursor()<=paused)throw std::runtime_error("Resumed playhead stalled");
    media.pause_game(true);
    media.restore_state(saved);
    if(cursor()!=paused)throw std::runtime_error("Restored playhead changed");
    Output restored(true);
    restored.check(media,false);
    if(restored.pcm!=uninterrupted.pcm)throw std::runtime_error("Restored PCM differs from uninterrupted playback");
    if(stream) {
        media.pause_game(true);
        // A real mixer boundary whose double-precision seconds round just above the frame.
        saved.sounds.front().seconds=13312.0/44100;
        media.restore_state(saved);
        std::cout<<"requested=13312 restored="<<cursor()*44100<<'\n';
        if(cursor()!=saved.sounds.front().seconds)throw std::runtime_error("Stream restore skipped a frame");
        Output boundary(true);
        boundary.check(media,false);
        media.pause_game(true);
        saved.sounds.front().seconds=13312.25/44100;
        media.restore_state(saved);
        if(cursor()!=13313.0/44100)throw std::runtime_error("Fractional seek rounded backward");
        Output fractional(true);
        fractional.check(media,false);
        if(!std::equal(boundary.pcm.begin()+2,boundary.pcm.end(),fractional.pcm.begin()))
            throw std::runtime_error("Restored music PCM did not shift by exactly one stereo frame");
    }
}

int main(int argc, char** argv) try {
    if (argc != 2) throw std::runtime_error("Expected an imported asset directory");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_TIMER))
        throw std::runtime_error(SDL_GetError());
    struct Quit { ~Quit() { SDL_Quit(); } } quit;
    AssetStore assets(argv[1]);
    Settings settings;
    settings.master_volume = settings.sfx_volume = 1;
    MaterialLibrary materials(assets);
    Interface ui(assets, settings, materials);
    Media media(assets, settings);
    ui.set_media(media);
    Game game(assets, materials, settings, ui, media);
    game.create_sound_sources("askeri_us_1");
    media.stop_music();
    bool passed = true;
    struct Cue { const char* name; Vec3 position; int minimum, volume; bool stream; };
    for (const auto& cue : {
        Cue{"hidrolik_kapi_acilmasi_1", {-4292,844,-1800}, 75, 50, false},
        Cue{"sifon_su_2", {-4422,1700,-1857}, 20, 255, true}
    }) {
        // Place the listener 400 units from each authored emitter.
        media.listener({cue.position.x, cue.position.y, cue.position.z - 400}, {0,0,1}, {0,1,0});
        initial_gain = channel = -1;
        game.host_named_sound(cue.name, 2);
        if (channel < 0 || !Mix_Playing(channel))
            throw std::runtime_error("Expected a live mixer channel");
        const int settled = Mix_Volume(channel, -1);
        const int expected = MIX_MAX_VOLUME * cue.volume * cue.minimum / (255 * 400);
        for (int i = 0; i < 40; ++i) {
            SDL_Delay(5);
            media.update(0.005f);
            const auto state = media.snapshot();
            if (state.sounds.size() == 1 && state.sounds[0].seconds > 0) break;
        }
        const auto state = media.snapshot();
        if (state.sounds.size() != 1 || state.sounds[0].seconds <= 0 ||
            state.sounds[0].stream != cue.stream || !state.sounds[0].spatial ||
            state.sounds[0].min_distance != cue.minimum)
            throw std::runtime_error("Expected one advancing 3D cue matching the asset record");
        std::cout << cue.name << " expected=" << expected << " start=" << initial_gain
                  << " settled=" << settled << " played_s=" << state.sounds[0].seconds << '\n';
        passed &= initial_gain == expected && settled == expected;
        game.host_stop_sound(cue.name);
    }
    media.pause_game(false);
    game.create_sound_sources("surlar_1");
    game.host_named_sound("ilk_fatih_konusmasi",3);
    check_pause(media,"sound/dialog/fatih/fatih-GAIN_01.ogg",false);
    game.host_stop_sound("ilk_fatih_konusmasi");
    game.host_named_sound("ilk_mafya_konusmasi",3);
    if(!media.snapshot().sounds.empty())throw std::runtime_error("Original cue unexpectedly resolved");
    game.sounds_.clear();
    settings.restore_opening_dialogue=true;
    game.create_sound_sources("surlar_1");
    game.host_named_sound("ilk_mafya_konusmasi",3);
    check_pause(media,"sound/dialog/bot/indoor_small/mafya-GAIN_04.ogg",false);
    game.host_stop_sound("ilk_mafya_konusmasi");
    game.host_music("music_1.ogg");
    check_pause(media,"sound/music_1.ogg",true);
    game.host_stop_music();
    check_stream_restore(assets);
    return passed ? 0 : 1;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 2;
}

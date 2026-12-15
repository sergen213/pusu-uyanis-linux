#include "display_catalog.hpp"

#ifdef PUSU_SDL3_DISPLAYS
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <memory>
#endif

namespace pusu {

std::vector<DisplayInfo> display_catalog() {
    std::vector<DisplayInfo> displays;
#ifdef PUSU_SDL3_DISPLAYS
    struct Cleanup {
        ~Cleanup() { SDL_Quit(); }
    } cleanup;
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return {};
    std::unique_ptr<SDL_DisplayID[], decltype(&SDL_free)> ids(SDL_GetDisplays(nullptr), SDL_free);
    if (!ids) return {};
    const auto hz = [](const SDL_DisplayMode& mode) {
        return static_cast<int>(std::lround(mode.refresh_rate));
    };
    for (int i = 0; ids[i]; ++i) {
        const auto id = ids[i];
        const auto* current = SDL_GetCurrentDisplayMode(id);
        // A partial list would silently shift display indices after a hot unplug.
        if (!current || current->w <= 0 || current->h <= 0) return {};
        const auto* name = SDL_GetDisplayName(id);
        auto& display = displays.emplace_back(name ? name : "", current->w, current->h, hz(*current));
        std::unique_ptr<SDL_DisplayMode*[], decltype(&SDL_free)> modes(
            SDL_GetFullscreenDisplayModes(id, nullptr), SDL_free);
        if (!modes) continue;
        for (int j = 0; modes[j]; ++j) {
            const auto& mode = *modes[j];
            if (mode.w <= 0 || mode.h <= 0) continue;
            const DisplayMode candidate{mode.w, mode.h, hz(mode)};
            if (std::ranges::find(display.modes, candidate) == display.modes.end())
                display.modes.push_back(candidate);
        }
    }
#endif
    return displays;
}

} // namespace pusu

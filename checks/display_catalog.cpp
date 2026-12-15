#include "display_catalog.hpp"

#include <cstdlib>
#include <iostream>

int main() {
    if (::setenv("SDL_VIDEO_DRIVER", "pusu-unavailable", 1) ||
        !pusu::display_catalog().empty()) return 1;
    if (::setenv("SDL_VIDEO_DRIVER", "dummy", 1)) return 1;
    const auto displays = pusu::display_catalog();
#ifdef PUSU_SDL3_DISPLAYS
    if (displays.size() != 1 || displays.front().width <= 0 ||
        displays.front().height <= 0 || displays.front().refresh_hz < 0) {
        std::cerr << "SDL3 dummy display enumeration failed\n";
        return 1;
    }
#else
    if (!displays.empty()) return 1;
#endif
}

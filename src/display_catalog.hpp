#pragma once

#include <string>
#include <vector>

namespace pusu {

struct DisplayMode {
    int width{}, height{}, refresh_hz{}; // Zero Hz means the driver did not specify a rate.
    bool operator==(const DisplayMode&) const = default;
};

struct DisplayInfo {
    std::string name;
    int width{}, height{}, refresh_hz{};
    std::vector<DisplayMode> modes;
};

// Launcher main thread, before GTK initialization. The launcher owns SDL3 here.
std::vector<DisplayInfo> display_catalog();

} // namespace pusu

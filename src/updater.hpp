#pragma once
#include "importer.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace pusu {
using ReleaseVersion = std::array<std::uint64_t, 3>;
struct Release {
    std::string tag, url, sha256;
    std::uint64_t size{};
    ReleaseVersion version{};
};
ReleaseVersion release_version(std::string_view tag);
ReleaseVersion current_release_version();
Release parse_release(std::string_view json);
Release latest_release();
void verify_update_image(const std::filesystem::path& image, const Release& release);
struct UpdateRuntime {
    std::filesystem::path workspace, directory;
    ~UpdateRuntime();
};
std::unique_ptr<UpdateRuntime> download_runtime(const Release& release, const ImportProgress& progress = {});
// Throws only before commit; success execs the new launcher, restart failure exits.
[[noreturn]] void apply_release_and_restart(const Release& release, const std::filesystem::path& destination,
    const std::filesystem::path& data, const std::filesystem::path& settings,
    const ImportProgress& progress = {});
}

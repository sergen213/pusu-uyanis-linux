#pragma once
#include "importer.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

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
    void keep() noexcept; // Hand the workspace to another process; the destructor leaves it.
};
// Download, size and SHA256 check, and extraction of the verified release into a private
// workspace. A progress callback that throws cancels the download.
std::unique_ptr<UpdateRuntime> download_runtime(const Release& release, const ImportProgress& progress = {});
// Replace this process with a program (one place for the OS-specific call). Throws on failure.
[[noreturn]] void replace_process(const std::filesystem::path& program, const std::vector<std::string>& arguments);
// Replace this process with the downloaded release's installer, which installs it into
// `root` and starts the installed game. Throws only if the installer cannot be started.
[[noreturn]] void install_and_restart(UpdateRuntime& runtime, const Release& release, const std::filesystem::path& root,
                                      const std::filesystem::path& data, const std::filesystem::path& settings);
}

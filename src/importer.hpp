#pragma once

#include <filesystem>
#include <functional>
#include <string_view>

namespace pusu {

using ImportProgress = std::function<void(double fraction, std::string_view message)>;
struct InstallRequest {
    std::filesystem::path source;
    std::filesystem::path destination;
    std::filesystem::path runtime_directory; // Native distribution: bin siblings, lib/, share/.
    std::filesystem::path applications_directory;
    std::filesystem::path desktop_directory; // Empty disables the optional desktop copy.
};

// Both operations publish only after complete validated extraction. Existing
// unrelated destinations are refused; owned reinstall must preserve user data.
// Settings and shortcut directories stay outside the owned root, including
// descendants whose names start with ".." without being the parent component.
void extract_source(const std::filesystem::path& source,
                    const std::filesystem::path& destination,
                    const ImportProgress& progress = {});
void install_source(const InstallRequest& request, const ImportProgress& progress = {});
// Last successful install, earlier applications shortcut, then XDG default.
// Returns an empty path if no owned native installation passes startup checks.
std::filesystem::path find_installation();
// Media-free replacement of an intact owned native installation. Retains owned
// nonruntime data and unowned user inodes; leaves settings and shortcuts alone.
// Releases must supply an owned share/pusu/activity-lock-version binding the
// activity-lock protocol to the game SHA256. Verified old protocol cohorts use
// the parent lock; legacy cohorts require a fail-closed executable-identity scan.
// The 0.98 progress callback is prepublication: all runtime source reads have
// finished, so the caller may release its source tree there. Callback failure
// leaves the old root intact; later publication failures use atomic rollback.
// No callbacks follow successful commit; the caller must immediately exec the
// installed game rather than continue using the replaced runtime. Shortcuts that
// started the launcher of releases up to 0.2.1 are rewritten to start the game.
void update_runtime(const std::filesystem::path& destination,
                    const std::filesystem::path& runtime_directory,
                    const ImportProgress& progress = {});
std::filesystem::path executable_directory();

} // namespace pusu

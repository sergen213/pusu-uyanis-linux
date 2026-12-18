#pragma once
// In-game update (docs/IN_GAME_SETTINGS.md §6): check and download on a worker thread,
// while the game stays playable. Installing replaces the game with the new release's
// installer (updater.hpp install_and_restart), which starts the new game.
#include "updater.hpp"

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace pusu {
// Plain Turkish for the menu, from an update error's technical text (which also goes to stderr).
std::string update_failure_text(std::string_view technical);

class UpdateClient {
public:
    enum class Stage { idle, checking, checked, downloading, ready, failed };
    struct View {
        Stage stage{Stage::idle};
        std::string latest;  // Tag of the latest stable release, once known.
        bool newer{};        // The latest release is newer than this game.
        double fraction{};   // Download progress, 0..1.
        std::string message; // Plain words for the menu (failure reason or progress).
    };
    // `root`: the owned installation this game runs from; empty if it is not installed.
    explicit UpdateClient(std::filesystem::path root);
    ~UpdateClient();
    UpdateClient(const UpdateClient&) = delete;
    UpdateClient& operator=(const UpdateClient&) = delete;
    bool installed() const noexcept { return !root_.empty(); }
    const std::filesystem::path& root() const noexcept { return root_; }
    bool busy() const;
    void check();
    void download();
    View view() const;
    // After `ready`: the verified, extracted release for install_and_restart.
    std::unique_ptr<UpdateRuntime> take_runtime();
    std::optional<Release> release() const;
private:
    std::filesystem::path root_;
    mutable std::mutex mutex_;
    View view_;
    std::optional<Release> release_;
    std::unique_ptr<UpdateRuntime> runtime_;
    std::atomic<bool> cancel_{};
    std::thread worker_;
    void start(void (UpdateClient::*job)());
    void run_check();
    void run_download();
    void fail(const std::exception& error);
};
} // namespace pusu

#pragma once
// Saves settings.ini on a background thread so a slow disk never stalls a frame.
// The write itself is write_settings (temporary file, fsync, rename, directory
// fsync). Changes made while a write is running are coalesced: only the newest
// settings are written next, so the file always ends with the last value saved.
#include "settings.hpp"
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace pusu {

class SettingsSaver {
public:
    using Write = std::function<void(const std::filesystem::path&, const Settings&)>;
    // `write` defaults to write_settings; checks pass a slowed one.
    explicit SettingsSaver(std::filesystem::path file, Write write = {});
    // Waits for the pending write (quit must not lose the last change).
    ~SettingsSaver();
    SettingsSaver(const SettingsSaver&) = delete;
    SettingsSaver& operator=(const SettingsSaver&) = delete;

    // Queue `settings`; replaces anything queued but not yet started. Never blocks on I/O.
    void save(const Settings& settings);
    // Block until everything queued so far is on disk (or failed).
    void flush();
    // The newest write failure since the last call, if any.
    std::optional<std::string> take_error();
    bool pending() const;
    // Completed write attempts (checks).
    std::size_t writes() const;

private:
    void run();

    std::filesystem::path file_;
    Write write_;
    mutable std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::optional<Settings> next_;
    bool writing_{}, stop_{};
    std::size_t writes_{};
    std::optional<std::string> error_;
    std::thread worker_;
};

} // namespace pusu

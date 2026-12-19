#include "settings_saver.hpp"
#include <utility>

namespace pusu {

SettingsSaver::SettingsSaver(std::filesystem::path file, Write write)
    : file_(std::move(file)), write_(write ? std::move(write) : Write(write_settings)), worker_([this] { run(); }) {}

SettingsSaver::~SettingsSaver() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_one();
    worker_.join(); // run() writes what is still queued before it returns.
}

void SettingsSaver::save(const Settings& settings) {
    {
        std::lock_guard lock(mutex_);
        next_ = settings;
    }
    wake_.notify_one();
}

void SettingsSaver::flush() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return !next_ && !writing_; });
}

std::optional<std::string> SettingsSaver::take_error() {
    std::lock_guard lock(mutex_);
    return std::exchange(error_, std::nullopt);
}

bool SettingsSaver::pending() const {
    std::lock_guard lock(mutex_);
    return next_ || writing_;
}

std::size_t SettingsSaver::writes() const {
    std::lock_guard lock(mutex_);
    return writes_;
}

void SettingsSaver::run() {
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return next_ || stop_; });
        if (!next_) return; // Stopping with nothing queued.
        const Settings settings = std::move(*next_);
        next_.reset();
        writing_ = true;
        lock.unlock();
        std::optional<std::string> failure;
        try { write_(file_, settings); }
        catch (const std::exception& error) { failure = error.what(); }
        lock.lock();
        writing_ = false;
        ++writes_;
        if (failure) error_ = std::move(failure);
        if (!next_) idle_.notify_all();
    }
}

} // namespace pusu

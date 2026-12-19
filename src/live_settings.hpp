#pragma once
// In-game settings (docs/IN_GAME_SETTINGS.md): the added GELİŞMİŞ pages in the
// original menu style, and the one place that changes the running Settings.
#include "settings.hpp"
#include "settings_saver.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pusu {
class Interface;
struct MenuAction;
struct VulkanCapabilities;
class UpdateClient;

// UTF-8 to the menu fonts' Windows-1254 bytes. Unknown characters become '?'.
std::string cp1254(std::string_view utf8);
// Lower the requests a backend cannot honour (sample counts, VSync, FSR, ray
// queries). Vulkan-only preferences stay as they are on OpenGL, except FSR,
// which settings validation forbids there. Returns true if anything changed.
bool fit_capabilities(Settings& settings, const VulkanCapabilities& backend);

class LiveSettings {
public:
    // `live` is the object the game applies every frame. `file` is settings.ini, saved
    // in the background (`write` replaces write_settings in checks).
    LiveSettings(Settings& live, Interface& ui, std::filesystem::path file, bool ui_pack,
                 SettingsSaver::Write write = {});
    LiveSettings(const LiveSettings&) = delete;
    LiveSettings& operator=(const LiveSettings&) = delete;
    // Capabilities of the renderer now in use (after start and every rebuild).
    void set_backend(const VulkanCapabilities& backend);
    // Menu actions of the added rows, tabs, presets and the keep prompt.
    // Returns true when the action belongs only to these pages.
    bool action(const MenuAction& action);
    // Keep-prompt countdown, in real seconds.
    void update(float seconds);
    // A change that needs a new renderer, window or UI asset set, if one is waiting.
    std::optional<Settings> take_rebuild();
    // Outcome of take_rebuild(): `applied` is what the new backend accepted.
    void rebuild_finished(const Settings& applied, bool adjusted);
    void rebuild_failed(std::string_view reason);
    // The renderer refused live settings; the caller restored the last good ones.
    void rejected(std::string_view reason);
    // Change one settings.ini key (or "preset" = orijinal|gelismis|isin) through
    // the same path as a menu row. Display changes are kept without asking.
    bool set(std::string_view key, std::string_view value, std::string* error = nullptr);
    // YENİ SÜRÜM page: in-game update. The game installs once install_requested().
    void set_updates(UpdateClient& updates);
    bool install_requested() const noexcept { return install_; }
    // One plain line on the main menu, e.g. a start-up fallback.
    void notice(std::string_view utf8);
    const Settings& saved() const noexcept { return saved_; }
    // Wait until settings.ini holds every saved change (before a renderer rebuild,
    // an update restart, a re-read, and on quit).
    void flush();
    bool save_pending() const { return saver_->pending(); }
    std::size_t settings_writes() const { return saver_->writes(); }
    bool prompt_open() const noexcept { return prompt_.has_value(); }

    struct Row {
        std::string page, name, label, help;
        float y{};
        std::function<std::vector<std::string>(const Settings&)> labels;
        std::function<int(const Settings&)> index;
        std::function<void(Settings&, int)> apply;
        std::function<std::string(const Settings&)> off; // Reason the row is disabled.
        bool display{};
    };
    const std::vector<Row>& rows() const noexcept { return rows_; }

private:
    Settings& live_;
    Interface& ui_;
    std::filesystem::path file_;
    bool ui_pack_{};
    Settings saved_;     // Last settings queued for settings.ini.
    bool on_disk_{};     // settings.ini exists or a write of it is queued.
    std::unique_ptr<SettingsSaver> saver_;
    std::vector<Row> rows_;
    const VulkanCapabilities* backend_{};
    std::optional<Settings> rebuild_;
    struct Prompt { Settings before; std::string page; float left{}; int shown{-1}; };
    std::optional<Prompt> prompt_;
    std::string status_;
    UpdateClient* updates_{};
    bool install_{};
    void refresh_update();

    void build_rows();
    void build_pages();
    void refresh();
    void status(std::string_view utf8);
    void persist();
    void saver_errors();
    bool commit(Settings candidate, bool ask);
    void close_prompt(bool keep);
    void preset(Settings& candidate, std::string_view name) const;
};
} // namespace pusu

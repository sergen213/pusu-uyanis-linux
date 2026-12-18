#include "importer.hpp"

#include <libmsi.h>
#include <glib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <dlfcn.h>
#include <utility>
#include <openssl/evp.h>
#include <cerrno>
#include <array>
#include <memory>
#include <cassert>
#include <cstdint>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

struct PrivateDirectory {
    fs::path root;
    PrivateDirectory() {
        auto pattern = (fs::temp_directory_path() / "pusu-importer-boundary-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');
        const auto created = ::mkdtemp(buffer.data());
        if (!created) throw std::runtime_error("mkdtemp failed");
        root = created;
    }
    ~PrivateDirectory() {
        std::error_code error;
        fs::remove_all(root, error); // Only this executable's private mkdtemp tree.
    }
};

static void put(const fs::path& path, const std::string& bytes) {
    std::ofstream stream(path, std::ios::binary);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!stream) throw std::runtime_error("cannot write private fixture");
}

// Include directories, contents, and symlink targets: rejection may not publish
// output, erase a sentinel, alter a link, or leave staging debris anywhere here.
static std::map<std::string, std::string> snapshot(const fs::path& root) {
    std::map<std::string, std::string> result;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const auto key = entry.path().lexically_relative(root).generic_string();
        const auto status = entry.symlink_status();
        if (fs::is_symlink(status)) {
            result.emplace(key, "link:" + fs::read_symlink(entry.path()).generic_string());
        } else if (fs::is_directory(status)) {
            result.emplace(key, "directory");
        } else if (fs::is_regular_file(status)) {
            std::ifstream stream(entry.path(), std::ios::binary);
            if (!stream) throw std::runtime_error("cannot read private fixture");
            std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
            if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1)
                throw std::runtime_error("cannot initialize snapshot SHA256");
            std::array<char, 64 * 1024> buffer;
            std::uintmax_t size = 0;
            while (stream) {
                stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                const auto count = stream.gcount();
                if (count > 0) {
                    size += static_cast<std::uintmax_t>(count);
                    if (EVP_DigestUpdate(hash.get(), buffer.data(), static_cast<std::size_t>(count)) != 1)
                        throw std::runtime_error("cannot update snapshot SHA256");
                }
            }
            if (!stream.eof() || stream.bad()) throw std::runtime_error("cannot read complete private fixture");
            std::array<unsigned char, EVP_MAX_MD_SIZE> digest;
            unsigned int digest_size = 0;
            if (EVP_DigestFinal_ex(hash.get(), digest.data(), &digest_size) != 1)
                throw std::runtime_error("cannot finalize snapshot SHA256");
            result.emplace(key, "file:" + std::to_string(size) + ":" +
                                std::string(reinterpret_cast<const char*>(digest.data()), digest_size));
        } else {
            throw std::runtime_error("unexpected private fixture entry");
        }
    }
    return result;
}
static void reserve_msi_filename(const fs::path& msi, const char* reserved) {
    GError* error = nullptr;
    const auto checked = [&](bool success) {
        if (success && !error) return;
        const std::string message = error ? error->message : "native MSI operation failed";
        g_clear_error(&error);
        throw std::runtime_error(message);
    };
    const auto release = [](auto* object) { if (object) g_object_unref(object); };
    std::unique_ptr<LibmsiDatabase, decltype(release)> database(
        libmsi_database_new(msi.c_str(), LIBMSI_DB_FLAGS_TRANSACT, nullptr, &error), release);
    checked(database != nullptr);
    std::unique_ptr<LibmsiQuery, decltype(release)> select(
        libmsi_query_new(database.get(), "SELECT `File`, `FileName` FROM `File`", &error), release);
    checked(select != nullptr);
    checked(libmsi_query_execute(select.get(), nullptr, &error));
    std::string file_key;
    for (;;) {
        std::unique_ptr<LibmsiRecord, decltype(release)> record(libmsi_query_fetch(select.get(), &error), release);
        checked(error == nullptr);
        if (!record) break;
        std::unique_ptr<gchar, decltype(&g_free)> name(libmsi_record_get_string(record.get(), 2), g_free);
        if (!name) throw std::runtime_error("missing MSI filename");
        std::string long_name = name.get();
        const auto separator = long_name.find('|');
        if (separator != std::string::npos) long_name.erase(0, separator + 1);
        if (long_name == "langs.txt" || long_name == "langt.txt") {
            std::unique_ptr<gchar, decltype(&g_free)> key(libmsi_record_get_string(record.get(), 1), g_free);
            if (!key) throw std::runtime_error("missing MSI file key");
            file_key = key.get();
            break;
        }
    }
    if (file_key.empty()) throw std::runtime_error("genuine MSI lacks reserved-name fixture candidate");
    checked(libmsi_query_close(select.get(), &error));
    std::unique_ptr<LibmsiQuery, decltype(release)> update(
        libmsi_query_new(database.get(), "UPDATE `File` SET `FileName` = ? WHERE `File` = ?", &error), release);
    checked(update != nullptr);
    std::unique_ptr<LibmsiRecord, decltype(release)> values(libmsi_record_new(2), release);
    checked(values != nullptr);
    checked(libmsi_record_set_string(values.get(), 1, reserved));
    checked(libmsi_record_set_string(values.get(), 2, file_key.c_str()));
    checked(libmsi_query_execute(update.get(), values.get(), &error));
    checked(libmsi_query_close(update.get(), &error));
    checked(libmsi_database_commit(database.get(), &error));
}

static auto file_identity(const fs::path& path) {
    struct stat status {};
    if (::stat(path.c_str(), &status)) throw std::runtime_error("cannot stat private fixture");
    return std::pair{status.st_dev, status.st_ino};
}

static void own_fixture(const fs::path& root) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string manifest = "PUSU-NATIVE-INSTALL-1\n";
    for (const auto& [name, fingerprint] : snapshot(root)) {
        if (!fingerprint.starts_with("file:")) continue;
        for (unsigned char byte : fingerprint.substr(fingerprint.size() - 32)) {
            manifest += hex[byte >> 4];
            manifest += hex[byte & 15];
        }
        manifest += '\t' + name + '\n';
    }
    put(root / ".pusu-native-owned", manifest);
}

static void activity_fixture_marker(const fs::path& root) {
    static constexpr char hex[] = "0123456789abcdef";
    const auto game = snapshot(root / "bin").at("pusu-game");
    std::string marker = "PUSU-NATIVE-ACTIVITY-LOCK-1\n";
    for (unsigned char byte : game.substr(game.size() - 32)) {
        marker += hex[byte >> 4];
        marker += hex[byte & 15];
    }
    put(root / "share/pusu/activity-lock-version", marker + '\n');
}

static void installation_discovery(const fs::path& root) {
    const auto standard = root / "data/pusu";
    const auto custom = root / "Pusu: Uyanış 100%";
    const auto record = root / "config/pusu/install-root";
    assert(pusu::find_installation().empty());
    fs::create_directories(standard / "bin");
    fs::copy_file("/proc/self/exe", standard / "bin/pusu-game");
    for (const auto* directory : {"font", "galeri", "interface", "level", "material", "object",
                                  "particle", "script", "scshot", "sound", "textures"})
        fs::create_directories(standard / "data" / directory);
    for (const auto* asset : {"font/console.fnt", "font/fonts.lst", "interface/interface.txt",
                              "interface/menu_ana_sayfa.txt", "script/common.shader"})
        put(standard / "data" / asset, "original content");
    assert(pusu::find_installation().empty()); // Not an installer-owned tree.
    own_fixture(standard);
    assert(pusu::find_installation() == standard);
    fs::create_directories(record.parent_path());
    put(record, "PUSU-NATIVE-LOCATION-1\n" + custom.string() + "\n");
    assert(pusu::find_installation() == standard); // Stale record must not mask the default.
    fs::rename(standard, custom);
    put(record, "PUSU-NATIVE-LOCATION-1\n");
    assert(pusu::find_installation().empty());
    put(record, "PUSU-NATIVE-LOCATION-1\n" + custom.string() + "\n");
    assert(pusu::find_installation() == custom);
    const auto font = custom / "data/font/console.fnt";
    fs::rename(font, custom / "old-font");
    assert(pusu::find_installation().empty());
    fs::create_symlink(custom / "old-font", font);
    assert(pusu::find_installation().empty());
    fs::remove(font);
    put(font, "damaged");
    assert(pusu::find_installation().empty());
    fs::rename(custom / "old-font", font);
    fs::remove(custom / "bin/pusu-game");
    assert(pusu::find_installation().empty());
    fs::remove(record);
    fs::remove_all(custom);
}

static void runtime_updates(const fs::path& root) {
    const auto installed = root / "update-install";
    const auto runtime = root / "update-runtime";
    for (const auto& directory : {installed, runtime}) {
        for (const auto* child : {"bin", "lib", "share/pusu", "data/font"})
            fs::create_directories(directory / child);
        // Real native ELF fixtures, not synthetic headers or a substitute updater.
        fs::copy_file("/proc/self/exe", directory / "bin/pusu-game");
        put(directory / "lib/runtime-data", "old runtime bytes");
        put(directory / "share/pusu/pusu.svg", "<svg/>");
    }
    // The installed runtime is a 0.2.1-style one, with the settings launcher the update drops.
    fs::copy_file("/proc/self/exe", installed / "bin/pusu-launcher");
    put(installed / "data/font/console.fnt", "original retained asset");
    put(installed / "original-notice.txt", "original retained notice");
    put(installed / "share/pusu/removed-file", "obsolete owned runtime");
    fs::create_directories(installed / "share/pusu/obsolete/nested");
    put(installed / "share/pusu/obsolete/nested/asset", "obsolete owned subtree");
    activity_fixture_marker(installed);
    own_fixture(installed);
    fs::create_directories(installed / "data/fo"); // Prefix of font, no owned descendants.
    fs::create_directories(installed / "data/font/empty-user-dir");
    put(installed / "data/save.psv", "user save bytes");
    put(installed / "settings.ini", "user settings inside root");
    const auto settings = root / "config/update-settings.ini";
    const auto shortcut = root / "applications/update.desktop";
    put(settings, "external user settings");
    put(shortcut, "external shortcut");
    const auto settings_before = snapshot(root / "config");
    const auto shortcuts_before = snapshot(root / "applications");
    const auto save_inode = file_identity(installed / "data/save.psv");
    const auto settings_inode = file_identity(installed / "settings.ini");
    const auto external_settings_inode = file_identity(settings);
    const auto shortcut_inode = file_identity(shortcut);
    const auto asset_time = fs::file_time_type::clock::now() - std::chrono::hours(72);
    fs::last_write_time(installed / "data/font/console.fnt", asset_time);
    fs::last_write_time(installed / "original-notice.txt", asset_time);
    const auto retained_before = snapshot(installed);
    const auto asset_before = snapshot(installed / "data");
    put(runtime / "lib/runtime-data", "new runtime bytes");
    put(runtime / "share/pusu/added-file", "new owned runtime");
    {
        std::ofstream changed(runtime / "bin/pusu-game", std::ios::binary | std::ios::app);
        changed << "new release ELF trailing data";
        if (!changed) throw std::runtime_error("cannot extend real ELF fixture");
    }
    activity_fixture_marker(runtime);
    const auto before_bin = snapshot(installed / "bin");
    // An older bundle left an empty source directory below its owned SDL3 notices.
    const auto legacy = root / "legacy-case";
    fs::copy(runtime, legacy, fs::copy_options::recursive);
    put(legacy / "data/font/console.fnt", "original retained asset");
    fs::create_directories(legacy / "share/licenses/sdl3/source");
    put(legacy / "share/licenses/sdl3/NOTICE.txt", "previous notice");
    own_fixture(legacy);
    put(legacy / "share/licenses/sdl3/local.txt", "user notes");
    const auto notes = file_identity(legacy / "share/licenses/sdl3/local.txt");
    fs::create_directories(runtime / "share/licenses/SDL3");
    put(runtime / "share/licenses/SDL3/NOTICE.txt", "current notice");
    put(runtime / "share/licenses/SDL3/LOCAL.txt", "conflicting release bytes");
    const auto before_case = snapshot(legacy);
    bool case_refused = false;
    try { pusu::update_runtime(legacy, runtime); }
    catch (const std::exception&) { case_refused = true; }
    assert(case_refused && snapshot(legacy) == before_case);
    fs::remove(runtime / "share/licenses/SDL3/LOCAL.txt");
    pusu::update_runtime(legacy, runtime);
    assert(!fs::exists(legacy / "share/licenses/sdl3"));
    assert(fs::is_empty(legacy / "share/licenses/SDL3/source"));
    assert(file_identity(legacy / "share/licenses/SDL3/local.txt") == notes);
    fs::remove_all(legacy);
    fs::remove_all(runtime / "share/licenses");
    pusu::update_runtime(installed, runtime);
    assert(snapshot(installed / "bin") == snapshot(runtime / "bin"));
    assert(snapshot(installed / "bin") != before_bin);
    assert(snapshot(installed / "lib") == snapshot(runtime / "lib"));
    assert(snapshot(installed / "share") == snapshot(runtime / "share"));
    assert(!fs::exists(installed / "share/pusu/removed-file"));
    assert(!fs::exists(installed / "share/pusu/obsolete"));
    assert(fs::is_directory(installed / "data/fo"));
    assert(fs::is_directory(installed / "data/font/empty-user-dir"));
    assert(snapshot(installed / "data") == asset_before);
    assert(fs::last_write_time(installed / "data/font/console.fnt") == asset_time);
    assert(fs::hard_link_count(installed / "data/font/console.fnt") == 1);
    assert(fs::last_write_time(installed / "original-notice.txt") == asset_time);
    const auto retained_after = snapshot(installed);
    for (const auto* name : {"original-notice.txt", "settings.ini"})
        assert(retained_after.at(name) == retained_before.at(name));
    std::ifstream manifest_stream(installed / ".pusu-native-owned", std::ios::binary);
    const std::string manifest(std::istreambuf_iterator<char>(manifest_stream), {});
    for (const auto* name : {"data/font/console.fnt", "original-notice.txt", "lib/runtime-data",
                             "share/pusu/added-file", "bin/pusu-game"})
        assert(manifest.find('\t' + std::string(name) + '\n') != std::string::npos);
    for (const auto* name : {"data/save.psv", "settings.ini", "share/pusu/removed-file", "bin/pusu-launcher"})
        assert(manifest.find('\t' + std::string(name) + '\n') == std::string::npos);
    assert(file_identity(installed / "data/save.psv") == save_inode);
    assert(file_identity(installed / "settings.ini") == settings_inode);
    assert(snapshot(root / "config") == settings_before);
    assert(snapshot(root / "applications") == shortcuts_before);
    assert(file_identity(settings) == external_settings_inode);
    assert(file_identity(shortcut) == shortcut_inode);
    const auto expected_owned = snapshot(installed);
    // A second update revalidates every retained owned entry and inventory.
    pusu::update_runtime(installed, runtime);
    assert(snapshot(installed) == expected_owned);

    const auto reject_update = [&] {
        const auto before = snapshot(root);
        const auto old_root = file_identity(installed);
        bool rejected = false;
        try { pusu::update_runtime(installed, runtime); }
        catch (const std::exception&) { rejected = true; }
        assert(rejected);
        assert(snapshot(root) == before);
        assert(file_identity(installed) == old_root);
    };
    // Shortcut paths stay unchanged, so an icon format switch must not commit.
    fs::remove(runtime / "share/pusu/pusu.svg");
    put(runtime / "share/pusu/pusu.png", "replacement PNG icon");
    reject_update(); // Existing SVG path cannot be replaced by a PNG-only runtime.
    fs::remove(runtime / "share/pusu/pusu.png");
    put(runtime / "share/pusu/pusu.svg", "<svg/>");
    const auto png_install = root / "update-png-install";
    fs::copy(installed, png_install, fs::copy_options::recursive);
    fs::remove(png_install / ".pusu-native-owned");
    fs::remove(png_install / "share/pusu/pusu.svg");
    put(png_install / "share/pusu/pusu.png", "existing PNG icon");
    own_fixture(png_install);
    const auto before_icon_update = snapshot(root);
    const auto png_root_inode = file_identity(png_install);
    bool icon_rejected = false;
    try { pusu::update_runtime(png_install, runtime); }
    catch (const std::exception&) { icon_rejected = true; }
    assert(icon_rejected); // Existing PNG path cannot be replaced by an SVG-only runtime.
    assert(snapshot(root) == before_icon_update);
    assert(file_identity(png_install) == png_root_inode);
    fs::remove_all(png_install);
    put(runtime / "share/pusu/activity-lock-version",
        "PUSU-NATIVE-ACTIVITY-LOCK-1\n" + std::string(64, '0') + "\n");
    reject_update(); // A stale new marker cannot assert game lock safety.
    activity_fixture_marker(runtime);
    fs::remove(runtime / "share/pusu/activity-lock-version");
    reject_update(); // A release cannot remove the activity-lock protocol.
    activity_fixture_marker(runtime);
    const auto protocol_install = root / "update-protocol-install";
    fs::copy(installed, protocol_install, fs::copy_options::recursive);
    fs::remove(protocol_install / ".pusu-native-owned");
    put(protocol_install / "share/pusu/activity-lock-version",
        "PUSU-NATIVE-ACTIVITY-LOCK-1\n" + std::string(64, '0') + "\n");
    own_fixture(protocol_install);
    const auto protocol_before = snapshot(root);
    const auto protocol_inode = file_identity(protocol_install);
    std::string protocol_error;
    try { pusu::update_runtime(protocol_install, runtime); }
    catch (const std::exception& error) { protocol_error = error.what(); }
    assert(protocol_error.find("does not match the owned game") != std::string::npos);
    assert(snapshot(root) == protocol_before);
    assert(file_identity(protocol_install) == protocol_inode);
    fs::remove_all(protocol_install);
    put(installed / "share/pusu/user-file", "unowned runtime user bytes");
    put(runtime / "share/pusu/user-file", "conflicting release bytes");
    reject_update();
    fs::remove(runtime / "share/pusu/user-file");
    const auto old_game = root / "held-game";
    fs::rename(installed / "bin/pusu-game", old_game);
    reject_update();
    fs::rename(old_game, installed / "bin/pusu-game");
    fs::copy_file(installed / "bin/pusu-game", old_game);
    put(installed / "bin/pusu-game", "damaged owned executable");
    reject_update();
    fs::remove(installed / "bin/pusu-game");
    fs::rename(old_game, installed / "bin/pusu-game");
    fs::rename(installed / "data/font/console.fnt", root / "held-asset");
    reject_update();
    fs::rename(root / "held-asset", installed / "data/font/console.fnt");
    // The copied check ELF loses its original $ORIGIN/../lib cohort. Use the
    // actual loaded libmsi directory, not a colon-split absolute search path.
    Dl_info msi_dependency{};
    if (!::dladdr(::dlsym(RTLD_DEFAULT, "libmsi_database_new"), &msi_dependency) ||
        !msi_dependency.dli_fname)
        throw std::runtime_error("cannot resolve the actual native importer dependency directory");
    const auto dependency_directory = fs::canonical(msi_dependency.dli_fname).parent_path();

    const auto check_active_game = [&](const fs::path& target, bool legacy) {
        int ready[2];
        if (::pipe(ready)) throw std::runtime_error("cannot create child readiness pipe");
        const auto child = ::fork();
        if (child < 0) throw std::runtime_error("cannot fork owned game fixture");
        if (!child) {
            ::close(ready[0]);
            if (::chdir(dependency_directory.c_str()) || ::setenv("LD_LIBRARY_PATH", ".", 1))
                ::_exit(126);
            const auto fd = std::to_string(ready[1]);
            ::execl((target / "bin/pusu-game").c_str(), "pusu-game", "--hold-runtime", fd.c_str(), nullptr);
            ::_exit(127);
        }
        ::close(ready[1]);
        struct Child {
            pid_t pid;
            ~Child() {
                ::kill(pid, SIGKILL);
                while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
            }
        } held{child};
        char byte{};
        assert(::read(ready[0], &byte, 1) == 1 && byte == 'R');
        ::close(ready[0]);
        const auto before = snapshot(root);
        const auto target_inode = file_identity(target);
        std::string failure;
        try { pusu::update_runtime(target, runtime); }
        catch (const std::exception& error) { failure = error.what(); }
        assert(!failure.empty());
        if (legacy)
            assert(failure.find("running (PID " + std::to_string(child) + ")") != std::string::npos);
        else
            assert(failure.find("Installation parent is locked") != std::string::npos);
        assert(snapshot(root) == before);
        assert(file_identity(target) == target_inode);
    };
    check_active_game(installed, false); // Actual stable-parent LOCK_SH excludes the updater.
    const auto legacy_install = root / "update-legacy-install";
    fs::copy(installed, legacy_install, fs::copy_options::recursive);
    fs::remove(legacy_install / ".pusu-native-owned");
    fs::remove(legacy_install / "share/pusu/activity-lock-version");
    own_fixture(legacy_install);
    check_active_game(legacy_install, true); // Actual game inode wins over unrelated /proc ambiguity.
    fs::remove_all(legacy_install);

    const auto prior = snapshot(installed);
    const auto prior_identity = file_identity(installed);
    bool changed = false;
    std::string error;
    try {
        pusu::update_runtime(installed, runtime, [&](double fraction, std::string_view) {
            if (fraction != 0.99) return;
            put(root / "new-save", "post-publication user bytes");
            fs::rename(root / "new-save", installed / "data/save.psv");
            changed = true;
        });
    } catch (const std::exception& failure) { error = failure.what(); }
    assert(changed && !error.empty());
    assert(file_identity(installed) == prior_identity);
    assert(snapshot(installed) == prior);
    fs::path recovery;
    for (const auto& entry : fs::directory_iterator(root)) {
        if (!entry.path().filename().string().starts_with(".pusu-stage")) continue;
        assert(recovery.empty());
        recovery = entry.path();
    }
    assert(!recovery.empty() && error.find(recovery.string()) != std::string::npos);
    std::ifstream saved(recovery / "data/save.psv", std::ios::binary);
    assert(std::string(std::istreambuf_iterator<char>(saved), {}) == "post-publication user bytes");
    assert(snapshot(root / "config") == settings_before);
    assert(snapshot(root / "applications") == shortcuts_before);
    fs::remove_all(recovery);
}


int main(int argc, char** argv) try {
#ifdef NDEBUG
#error Compile this assert-based check without NDEBUG (or pass -UNDEBUG).
#endif
    if (argc == 3 && std::string_view(argv[1]) == "--hold-runtime") {
        const int fd = std::stoi(argv[2]);
        const auto root = fs::canonical("/proc/self/exe").parent_path().parent_path();
        const bool locked = fs::exists(root / "share/pusu/activity-lock-version");
        const int activity = locked ?
            ::open(root.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW) : -1;
        if (locked && (activity < 0 || ::flock(activity, LOCK_SH | LOCK_NB))) return 4;
        if (::write(fd, "R", 1) != 1) return 3;
        ::close(fd);
        for (;;) ::pause();
    }
    if (argc != 1 && argc != 3 && argc != 4) {
        std::cerr << "Usage: importer-boundary-check [REAL_SOURCE REAL_RUNTIME [REAL_MSI]]\n";
        return 2;
    }
    PrivateDirectory private_directory;
    const auto& root = private_directory.root;
    for (const auto* name : {"home", "config", "data", "cache", "runtime", "applications", "desktop", "existing", "outside", "source-directory"})
        fs::create_directory(root / name);
    // Prevent even incidental settings access from touching the real home.
    for (const auto& [name, directory] : std::map<std::string, std::string>{
             {"HOME", "home"}, {"XDG_CONFIG_HOME", "config"},
             {"XDG_DATA_HOME", "data"}, {"XDG_CACHE_HOME", "cache"}}) {
        if (::setenv(name.c_str(), (root / directory).c_str(), 1) != 0)
            throw std::runtime_error("cannot isolate environment");
    }
    put(root / "existing" / "unrelated-sentinel", std::string("unrelated destination contents") + '\0' + "remain intact");
    put(root / "outside" / "unrelated-sentinel", "symlink target must remain intact");
    put(root / "malformed.iso", std::string(4096, '\0'));
    put(root / "malformed.cue", "THIS IS NOT A CUE SHEET\n");
    put(root / "outside.bin", std::string(4096, '\0'));
    put(root / "unsafe.cue", "FILE \"../outside.bin\" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n");
    fs::create_symlink(root / "malformed.iso", root / "source-link.iso");
    fs::create_directory_symlink(root / "source-directory", root / "source-directory-link");
    fs::create_directory_symlink(root / "outside", root / "destination-link");

    const auto reject = [&](const fs::path& source, const fs::path& destination, bool install) {
        const auto before = snapshot(root);
        bool rejected = false;
        try {
            if (install) {
                pusu::install_source({source, destination, root / "runtime",
                                      root / "applications", root / "desktop"});
            } else {
                pusu::extract_source(source, destination);
            }
        } catch (const std::exception&) {
            rejected = true;
        }
        if (!rejected) std::cerr << "Unexpected acceptance: " << source << " -> " << destination
                                 << (install ? " (install)\n" : " (extract)\n");
        assert(rejected);
        assert(snapshot(root) == before);
    };

    for (const bool install : {false, true}) {
        for (const auto* name : {"missing.iso", "malformed.iso", "malformed.cue", "unsafe.cue",
                                 "source-link.iso", "source-directory-link"}) {
            reject(root / name, root / "unpublished", install);
            assert(!fs::exists(root / "unpublished"));
            reject(root / name, root / "existing", install);
        }
        // Unsafe destination itself and an unsafe ancestor must never be followed.
        reject(root / "source-directory", root / "destination-link", install);
        reject(root / "source-directory", root / "destination-link" / "unpublished", install);
        assert(!fs::exists(root / "outside" / "unpublished"));
        // A destination which is a regular file must also remain byte-for-byte intact.
        reject(root / "source-directory", root / "existing" / "unrelated-sentinel", install);
    }
    installation_discovery(root);
    fs::create_directories(root / "updates/config");
    fs::create_directory(root / "updates/applications");
    runtime_updates(root / "updates");
    if (argc >= 3) {
        const auto source = fs::absolute(argv[1]);
        const auto runtime = fs::absolute(argv[2]);
        const auto extracted = root / "real-extracted";
        pusu::extract_source(source, extracted);
        assert(fs::file_size(extracted / "font" / "console.fnt") == 1376);
        for (const auto& entry : fs::recursive_directory_iterator(extracted)) {
            assert(entry.path().filename() != "Pusu.exe");
            assert(entry.path().filename() != "Engine.dll");
        }
        std::size_t asset_files = 0;
        std::map<std::string, std::size_t> extensions;
        for (const auto& entry : fs::recursive_directory_iterator(extracted)) {
            if (!entry.is_regular_file()) continue;
            const auto relative = entry.path().lexically_relative(extracted);
            if (*relative.begin() == ".pusu-media-notices" || relative == ".pusu-native-owned") continue;
            ++asset_files;
            auto extension = entry.path().extension().string();
            for (auto& character : extension)
                if (character >= 'A' && character <= 'Z') character += 'a' - 'A';
            ++extensions[extension];
        }
        assert(asset_files == 9486);
        for (const auto& [extension, count] : std::map<std::string, std::size_t>{
                 {".pl", 20}, {".pcs", 30}, {".pm", 2544}, {".po", 1375},
                 {".pa", 360}, {".pka", 228}, {".ogg", 1542}, {".avi", 10},
                 {".pa---", 1}, {".pa1", 1}, {".pka-camra_circle", 1}, {".pka-", 1}, {"", 18}})
            assert(extensions[extension] == count);
        const auto shader_times = [](const fs::path& directory) {
            std::map<std::string, fs::file_time_type> times;
            for (const auto& entry : fs::recursive_directory_iterator(directory)) {
                if (!entry.is_regular_file()) continue;
                auto extension = entry.path().extension().string();
                for (auto& character : extension)
                    if (character >= 'A' && character <= 'Z') character += 'a' - 'A';
                if (extension == ".shader")
                    times.emplace(entry.path().lexically_relative(directory).generic_string(),
                                  entry.last_write_time());
            }
            return times;
        };
        const auto extracted_shader_times = shader_times(extracted);
        assert(!extracted_shader_times.empty());
        assert(extracted_shader_times.at("script/obj_covered_objects_02.shader") -
                   extracted_shader_times.at("script/3te_stock_machine.shader") ==
               std::chrono::seconds(2));
        const auto before_race = snapshot(root);
        const auto raced_destination = root / "appearing-destination";
        bool destination_appeared = false;
        bool race_rejected = false;
        std::map<std::string, std::string> raced_contents;
        try {
            pusu::extract_source(source, raced_destination, [&](double fraction, std::string_view) {
                if (fraction != 0.35 || destination_appeared) return;
                fs::create_directory(raced_destination);
                put(raced_destination / "unrelated-sentinel", "concurrent unrelated destination");
                raced_contents = snapshot(raced_destination);
                destination_appeared = true;
            });
        } catch (const std::exception&) {
            race_rejected = true;
        }
        assert(destination_appeared);
        assert(race_rejected);
        assert(snapshot(raced_destination) == raced_contents);
        fs::remove_all(raced_destination); // Only this callback's private fixture.
        assert(snapshot(root) == before_race);
        struct CabinetProgressCancellation final : std::runtime_error {
            CabinetProgressCancellation() : std::runtime_error("distinctive CAB callback cancellation") {}
        };
        const auto before_cancel = snapshot(root);
        bool cabinet_callback_reached = false;
        bool exact_cancellation_recovered = false;
        try {
            pusu::extract_source(source, root / "cancelled-extraction",
                                 [&](double fraction, std::string_view) {
                if (fraction > 0.35 && fraction < 0.9) {
                    cabinet_callback_reached = true;
                    throw CabinetProgressCancellation{};
                }
            });
        } catch (const CabinetProgressCancellation& error) {
            exact_cancellation_recovered =
                std::string(error.what()) == "distinctive CAB callback cancellation";
        }
        assert(cabinet_callback_reached);
        assert(exact_cancellation_recovered);
        assert(!fs::exists(root / "cancelled-extraction"));
        assert(snapshot(root) == before_cancel);
        const auto installed = root / "Pusu: Uyanış % $ \" ` \\ installed";
        const pusu::InstallRequest request{source, installed, runtime,
                                          root / "applications", root / "desktop"};
        pusu::install_source(request);
        assert(fs::is_regular_file(installed / "bin" / "pusu-game"));
        assert(!fs::exists(installed / "bin" / "pusu-launcher"));
        assert(fs::is_directory(installed / "lib"));
        assert(fs::is_directory(installed / "share"));
        assert(fs::file_size(installed / "data" / "font" / "console.fnt") == 1376);
        const auto runtime_bin = fs::is_regular_file(runtime / "pusu-game") ? runtime : runtime / "bin";
        const auto runtime_lib = fs::is_directory(runtime / "lib") ? runtime / "lib" : runtime_bin.parent_path() / "lib";
        const auto runtime_share = fs::is_directory(runtime / "share") ? runtime / "share" : runtime_bin.parent_path() / "share";
        assert(snapshot(installed / "lib") == snapshot(runtime_lib));
        assert(snapshot(installed / "share") == snapshot(runtime_share));
        const auto application_file = root / "applications" / "pusu-native.desktop";
        std::unique_ptr<GKeyFile, decltype(&g_key_file_free)> desktop_entry(g_key_file_new(), g_key_file_free);
        GError* desktop_error = nullptr;
        assert(g_key_file_load_from_file(desktop_entry.get(), application_file.c_str(), G_KEY_FILE_NONE, &desktop_error));
        assert(!desktop_error);
        std::unique_ptr<gchar, decltype(&g_free)> command(
            g_key_file_get_string(desktop_entry.get(), "Desktop Entry", "Exec", &desktop_error), g_free);
        assert(command && !desktop_error);
        gint argument_count = 0;
        gchar** arguments = nullptr;
        assert(g_shell_parse_argv(command.get(), &argument_count, &arguments, &desktop_error));
        std::unique_ptr<gchar*, decltype(&g_strfreev)> owned_arguments(arguments, g_strfreev);
        assert(!desktop_error && argument_count == 5);
        // Desktop Exec expands %% to a literal % after key-file and argv decoding.
        const auto escaped_percent = [](const fs::path& path) {
            std::string value;
            for (char character : path.string()) {
                value += character;
                if (character == '%') value += '%';
            }
            return value;
        };
        assert(arguments[0] == escaped_percent(installed / "bin/pusu-game"));
        assert(std::string(arguments[1]) == "--data");
        assert(arguments[2] == escaped_percent(installed / "data"));
        assert(std::string(arguments[3]) == "--settings");
        assert(std::string(arguments[4]) == (root / "config/pusu/settings.ini").string());
        std::unique_ptr<gchar, decltype(&g_free)> desktop_icon(
            g_key_file_get_string(desktop_entry.get(), "Desktop Entry", "Icon", &desktop_error), g_free);
        assert(desktop_icon && !desktop_error);
        assert(fs::is_regular_file(desktop_icon.get()));
        assert(snapshot(root / "applications") == snapshot(root / "desktop"));
        assert(!fs::exists(root / "config/pusu/settings.ini"));
        assert(pusu::find_installation() == installed); // Nonstandard shortcut directory.
        const auto record = root / "config/pusu/install-root";
        const auto legacy = root / "data/applications/pusu-native.desktop";
        fs::create_directories(legacy.parent_path());
        fs::rename(record, root / "saved-record");
        assert(pusu::find_installation().empty());
        fs::copy_file(application_file, legacy);
        assert(pusu::find_installation() == installed);
        put(legacy, "[Desktop Entry]\nX-Pusu-Native-Owned=true\nExec=/bin/false\nIcon=" +
                    std::string(desktop_icon.get()) + "\n");
        assert(pusu::find_installation().empty());
        fs::remove(legacy);
        fs::rename(root / "saved-record", record);
        // "..name" is a descendant component, not the ".." parent component.
        for (unsigned inside = 0; inside < 3; ++inside) {
            auto unsafe_request = request;
            if (inside == 2) {
                assert(::setenv("XDG_CONFIG_HOME", (installed / "..config").c_str(), 1) == 0);
            } else if (inside == 1) {
                unsafe_request.applications_directory = installed / "..applications";
            } else {
                unsafe_request.desktop_directory = installed / "..desktop";
            }
            const auto before_containment = snapshot(root);
            bool containment_rejected = false;
            try { pusu::install_source(unsafe_request); }
            catch (const std::exception&) { containment_rejected = true; }
            assert(containment_rejected);
            assert(snapshot(root) == before_containment);
            assert(::setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1) == 0);
        }
        auto extracted_assets = snapshot(extracted);
        extracted_assets.erase(".pusu-native-owned");
        assert(extracted_assets == snapshot(installed / "data"));
        assert(shader_times(installed / "data") == extracted_shader_times);
        put(installed / "data" / "unknown-save.sav", std::string("saved") + '\0' + "game");
        put(installed / "unknown-settings.ini", "unknown settings bytes\n");
        const auto old_time = fs::file_time_type::clock::now() - std::chrono::hours(48);
        fs::last_write_time(installed / "data" / "unknown-save.sav", old_time);
        fs::last_write_time(installed / "unknown-settings.ini", old_time - std::chrono::hours(1));
        const auto save_time = fs::last_write_time(installed / "data" / "unknown-save.sav");
        const auto settings_time = fs::last_write_time(installed / "unknown-settings.ini");
        const auto identity = [](const fs::path& path) {
            struct stat status {};
            if (::stat(path.c_str(), &status) != 0) throw std::runtime_error("cannot stat private fixture");
            return std::pair{status.st_dev, status.st_ino};
        };
        const auto save_identity = identity(installed / "data" / "unknown-save.sav");
        const auto settings_identity = identity(installed / "unknown-settings.ini");
        auto saved_install = snapshot(installed);
        saved_install.erase(".pusu-native-owned");
        pusu::install_source(request);
        auto reinstalled = snapshot(installed);
        reinstalled.erase(".pusu-native-owned");
        assert(reinstalled == saved_install);
        assert(shader_times(installed / "data") == extracted_shader_times);
        assert(fs::last_write_time(installed / "data" / "unknown-save.sav") == save_time);
        assert(fs::last_write_time(installed / "unknown-settings.ini") == settings_time);
        assert(identity(installed / "data" / "unknown-save.sav") == save_identity);
        assert(identity(installed / "unknown-settings.ini") == settings_identity);
        std::fstream live_save(installed / "data" / "unknown-save.sav",
                               std::ios::binary | std::ios::in | std::ios::out | std::ios::app);
        if (!live_save) throw std::runtime_error("cannot hold private save open");
        bool live_append = false;
        std::map<std::string, std::string> expected_live_install;
        pusu::install_source(request, [&](double fraction, std::string_view) {
            if (fraction != 0.98 || live_append) return;
            live_save << "appended through original open handle";
            live_save.flush();
            if (!live_save) throw std::runtime_error("cannot append private save");
            expected_live_install = snapshot(installed);
            expected_live_install.erase(".pusu-native-owned");
            live_append = true;
        });
        assert(live_append);
        auto live_install = snapshot(installed);
        live_install.erase(".pusu-native-owned");
        assert(live_install == expected_live_install);
        assert(identity(installed / "data" / "unknown-save.sav") == save_identity);
        assert(identity(installed / "unknown-settings.ini") == settings_identity);
        assert(fs::last_write_time(installed / "unknown-settings.ini") == settings_time);
        assert(shader_times(installed / "data") == extracted_shader_times);
        live_save.close();
        const auto copied_runtime = root / "extended-runtime";
        fs::copy(runtime, copied_runtime, fs::copy_options::recursive | fs::copy_options::copy_symlinks);
        fs::create_directories(copied_runtime / "share" / "pusu" / "new-assets");
        put(copied_runtime / "share" / "pusu" / "new-assets" / "actualfile", "genuine runtime extension");
        auto extended_request = request;
        extended_request.runtime_directory = copied_runtime;
        pusu::install_source(extended_request);
        assert(fs::is_regular_file(installed / "share" / "pusu" / "new-assets" / "actualfile"));
        assert(identity(installed / "data" / "unknown-save.sav") == save_identity);
        assert(identity(installed / "unknown-settings.ini") == settings_identity);
        const auto before_runtime_assets = snapshot(installed / "data");
        const auto before_runtime_apps = snapshot(root / "applications");
        const auto before_runtime_desktop = snapshot(root / "desktop");
        const auto before_runtime_config = snapshot(root / "config");
        pusu::update_runtime(installed, runtime);
        assert(snapshot(installed / "data") == before_runtime_assets);
        assert(shader_times(installed / "data") == extracted_shader_times);
        assert(snapshot(installed / "lib") == snapshot(runtime_lib));
        assert(snapshot(installed / "share") == snapshot(runtime_share));
        assert(!fs::exists(installed / "share/pusu/new-assets/actualfile"));
        assert(identity(installed / "data/unknown-save.sav") == save_identity);
        assert(identity(installed / "unknown-settings.ini") == settings_identity);
        assert(snapshot(root / "applications") == before_runtime_apps);
        assert(snapshot(root / "desktop") == before_runtime_desktop);
        assert(snapshot(root / "config") == before_runtime_config);
        {
            // A 0.2.1 menu entry started the removed settings launcher: the update makes it start the game.
            std::ifstream current_stream(root / "applications/pusu-native.desktop", std::ios::binary);
            const std::string current(std::istreambuf_iterator<char>(current_stream), {});
            auto legacy = current;
            const auto swap = [&](std::string_view from, std::string_view to) {
                const auto at = legacy.find(from);
                assert(at != std::string::npos);
                legacy.replace(at, from.size(), to);
            };
            swap("Comment=Native Pusu game\n", "Comment=Native Pusu game and graphics settings\n");
            swap("/bin/pusu-game\"", "/bin/pusu-launcher\"");
            const auto menu_entry = fs::path(std::getenv("XDG_DATA_HOME")) / "applications/pusu-native.desktop";
            const auto read = [&] {
                std::ifstream stream(menu_entry, std::ios::binary);
                return std::string(std::istreambuf_iterator<char>(stream), {});
            };
            // An entry the user edited is left alone.
            put(menu_entry, legacy + "# edited by the user\n");
            pusu::update_runtime(installed, runtime);
            assert(read() == legacy + "# edited by the user\n");
            put(menu_entry, legacy);
            pusu::update_runtime(installed, runtime);
            assert(read() == current);
            fs::remove(menu_entry);
        }
        const auto recovery_directory = [&](const std::string& message) {
            fs::path recovery;
            for (const auto& entry : fs::directory_iterator(root)) {
                if (!entry.is_directory() || !entry.path().filename().string().starts_with(".pusu-stage")) continue;
                assert(recovery.empty());
                recovery = entry.path();
            }
            assert(!recovery.empty());
            assert(message.find(recovery.string()) != std::string::npos);
            return recovery;
        };
        const auto before_checkpoint = snapshot(root);
        const auto checkpoint_install = snapshot(installed);
        const auto checkpoint_identity = identity(installed);
        bool checkpoint_written = false;
        std::string checkpoint_error;
        try {
            pusu::install_source(request, [&](double fraction, std::string_view) {
                assert(fs::is_directory(installed));
                if (fraction != 0.99 || checkpoint_written) return;
                assert(identity(installed) != checkpoint_identity);
                put(root / "replacement-save", "new live save bytes");
                fs::rename(root / "replacement-save", installed / "data" / "unknown-save.sav");
                put(installed / "data" / "new-checkpoint.sav", "new live checkpoint bytes");
                checkpoint_written = true;
            });
        } catch (const std::exception& error) {
            checkpoint_error = error.what();
        }
        assert(checkpoint_written);
        assert(!checkpoint_error.empty());
        assert(identity(installed) == checkpoint_identity);
        assert(snapshot(installed) == checkpoint_install);
        const auto checkpoint_recovery = recovery_directory(checkpoint_error);
        const auto recovered_files = snapshot(checkpoint_recovery / "data");
        const auto expected_recovery = root / "expected-recovery";
        fs::create_directory(expected_recovery);
        put(expected_recovery / "unknown-save.sav", "new live save bytes");
        put(expected_recovery / "new-checkpoint.sav", "new live checkpoint bytes");
        for (const auto& [name, fingerprint] : snapshot(expected_recovery))
            assert(recovered_files.at(name) == fingerprint);
        fs::remove_all(expected_recovery);
        fs::remove_all(checkpoint_recovery); // Only named recovery inside our private root.
        assert(snapshot(root) == before_checkpoint);
        const auto before_root_swap = snapshot(root);
        const auto prior_root_contents = snapshot(installed);
        const auto prior_root_identity = identity(installed);
        const auto swapped_new_root = root / "swapped-new-root";
        bool root_swapped = false;
        std::string root_swap_error;
        std::map<std::string, std::string> unrelated_root_contents;
        try {
            pusu::install_source(request, [&](double fraction, std::string_view) {
                if (fraction != 0.99 || root_swapped) return;
                assert(identity(installed) != prior_root_identity);
                put(installed / "data" / "swap-checkpoint.sav", "checkpoint in displaced new root");
                fs::rename(installed, swapped_new_root);
                fs::create_directory(installed);
                put(installed / "unrelated-sentinel", "unrelated concurrent root");
                unrelated_root_contents = snapshot(installed);
                root_swapped = true;
            });
        } catch (const std::exception& error) {
            root_swap_error = error.what();
        }
        assert(root_swapped);
        assert(!root_swap_error.empty());
        assert(snapshot(installed) == unrelated_root_contents);
        const auto old_root_recovery = recovery_directory(root_swap_error);
        assert(identity(old_root_recovery) == prior_root_identity);
        assert(snapshot(old_root_recovery) == prior_root_contents);
        std::ifstream checkpoint_stream(swapped_new_root / "data" / "swap-checkpoint.sav", std::ios::binary);
        if (!checkpoint_stream) throw std::runtime_error("missing displaced checkpoint");
        assert(std::string(std::istreambuf_iterator<char>(checkpoint_stream), {}) ==
               "checkpoint in displaced new root");
        checkpoint_stream.close();
        fs::remove_all(installed); // Only the unrelated root created by this callback.
        fs::rename(old_root_recovery, installed);
        fs::remove_all(swapped_new_root); // Only this callback's displaced staged tree.
        assert(snapshot(root) == before_root_swap);

        const auto reject_install = [&] {
            const auto before = snapshot(root);
            bool rejected = false;
            try {
                pusu::install_source(request);
            } catch (const std::exception&) {
                rejected = true;
            }
            assert(rejected);
            assert(snapshot(root) == before);
        };
        // A foreign desktop file must block publication, including reinstall.
        const auto desktop_file = root / "desktop" / "pusu-native.desktop";
        std::ifstream desktop_stream(desktop_file, std::ios::binary);
        if (!desktop_stream) throw std::runtime_error("missing installed desktop file");
        const std::string owned_desktop(std::istreambuf_iterator<char>(desktop_stream), {});
        desktop_stream.close();
        put(desktop_file, "[Desktop Entry]\nName=Unrelated application\n");
        reject_install();
        put(desktop_file, owned_desktop);
        // Inject a real filesystem failure after destination state is captured.
        // The progress observer alters only our private desktop fixture; the
        // installer's actual rename/publication path must roll itself back.
        const auto before_fault = snapshot(root);
        const auto prior_install = snapshot(installed);
        const auto prior_applications = snapshot(root / "applications");
        const auto stashed_desktop = root / "rollback-original.desktop";
        bool fault_injected = false;
        bool publication_rejected = false;
        std::string publication_error;
        try {
            pusu::install_source(request, [&](double fraction, std::string_view) {
                if (fraction != 0.99 || fault_injected) return;
                fs::rename(desktop_file, stashed_desktop);
                fs::create_directory(desktop_file);
                put(desktop_file / "block-rename", "private rollback fault");
                fault_injected = true;
            });
        } catch (const std::exception& error) {
            publication_error = error.what();
            publication_rejected = true;
        }
        assert(fault_injected);
        assert(publication_rejected);
        assert(snapshot(installed) == prior_install);
        assert(snapshot(root / "applications") == prior_applications);
        assert(fs::is_directory(desktop_file));
        fs::remove_all(desktop_file); // Only the directory created by this fault.
        fs::rename(stashed_desktop, desktop_file);
        const auto desktop_recovery = recovery_directory(publication_error);
        assert(fs::is_regular_file(desktop_recovery / "data" / "font" / "console.fnt"));
        fs::remove_all(desktop_recovery);
        assert(snapshot(root) == before_fault);
        // Altering an owned extracted asset must refuse reinstall, not overwrite it.
        put(installed / "data" / "font" / "console.fnt", "user-modified owned font\n");
        reject_install();
        if (argc == 4) {
            const auto genuine_msi = fs::absolute(argv[3]);
            for (const auto* reserved : {".pusu-native-owned", ".PUSU-NATIVE-OWNED"}) {
                const auto fixture = root / (std::string("reserved-msi-") + reserved);
                fs::create_directory(fixture);
                fs::copy_file(genuine_msi, fixture / "Pusu.msi");
                fs::copy_file(genuine_msi.parent_path() / "Data1.cab", fixture / "Data1.cab");
                reserve_msi_filename(fixture / "Pusu.msi", reserved);
                const auto before_reserved = snapshot(root);
                bool reserved_rejected = false;
                bool cabinet_decoding_started = false;
                try {
                    pusu::extract_source(fixture / "Pusu.msi", root / "reserved-unpublished",
                                         [&](double fraction, std::string_view) {
                        if (fraction > 0.35 && fraction < 0.9) cabinet_decoding_started = true;
                    });
                } catch (const std::exception&) {
                    reserved_rejected = true;
                }
                assert(reserved_rejected);
                assert(!cabinet_decoding_started);
                assert(snapshot(root) == before_reserved);
                assert(!fs::exists(root / "reserved-unpublished"));
            }
        }
    }
    std::cout << "Importer boundary checks passed\n";
} catch (const std::exception& error) {
    // Unwind PrivateDirectory even if a real media import fails.
    std::cerr << "Importer check failed: " << error.what() << '\n';
    return 1;
}

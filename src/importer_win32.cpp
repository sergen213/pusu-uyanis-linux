// Windows installation, discovery, update and uninstall for the shared import core
// (importer.cpp extracts and validates; this file publishes). docs/WINDOWS_PORT.md section 5.
//
// Publication: Windows has no renameat2 exchange and cannot rename a folder whose files are
// open, so owned files are swapped one by one under a journal: old owned files move into
// <root>\.pusu-swap-backup, new ones move in from a same-volume stage, then the manifest is
// written. Any failure, or an interrupted swap found on the next run, moves the old files back.
#include "importer.hpp"
#include "importer_detail.hpp"
#include "platform.hpp"
#include "settings.hpp"

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace pusu {
using namespace import_detail;
namespace fs = std::filesystem;
namespace {
constexpr const wchar_t* original_product = L"{31A10036-E12D-4613-A723-206C27354400}";
constexpr const wchar_t* original_component = L"{0B81C9EE-6F14-4ABE-A775-65091974418F}"; // Pusu.exe key path
constexpr const wchar_t* uninstall_key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PusuUyanisNative";
constexpr const wchar_t* shortcut_name = L"Pusu Uyan\u0131\u015f.lnk";
constexpr std::string_view journal_name = ".pusu-swap-journal";
constexpr std::string_view backup_name = ".pusu-swap-backup";
constexpr std::string_view lock_name = ".pusu-native-activity.lock";
constexpr std::string_view journal_header = "PUSU-NATIVE-SWAP-1\n";
constexpr std::array boot_files{"bin/pusu-game.exe", "data/font/console.fnt", "data/font/fonts.lst",
                                "data/interface/interface.txt", "data/interface/menu_ana_sayfa.txt",
                                "data/script/common.shader"};

// A same-volume private folder that is removed again unless released.
struct Scratch {
    fs::path path;
    Scratch(const fs::path& parent, std::string_view prefix) : path(platform::make_temporary_directory(parent / prefix)) {}
    ~Scratch() { if (!path.empty()) { std::error_code ignored; fs::remove_all(path, ignored); } }
    Scratch(const Scratch&) = delete;
};

// The game holds this lock file (inside the installation, so a portable folder stays
// self-contained) shared while it runs (game_main.cpp InstalledActivity); installing, updating
// and uninstalling take it exclusively.
class ActivityLock {
public:
    explicit ActivityLock(const fs::path& root) {
        fs::create_directories(root);
        fd_ = platform::open_file(root / lock_name, _O_RDWR | _O_CREAT);
        if (fd_ < 0 || !platform::try_lock(fd_, true)) {
            if (fd_ >= 0) ::_close(fd_);
            fail("Pusu is running from this folder, or another installation is in progress; close it and try again");
        }
    }
    ~ActivityLock() { ::_close(fd_); }
    ActivityLock(const ActivityLock&) = delete;
private:
    int fd_{-1};
};

void pe_binary(const fs::path& path) {
    regular(path);
    std::ifstream in(path, std::ios::binary);
    std::array<unsigned char, 64> header{};
    if (!in.read(reinterpret_cast<char*>(header.data()), header.size()) || header[0] != 'M' || header[1] != 'Z')
        fail("Packaged program is not a Windows executable: " + path.string());
    const std::uint32_t offset = header[60] | header[61] << 8 | header[62] << 16 | std::uint32_t(header[63]) << 24;
    std::array<unsigned char, 6> pe{};
    in.seekg(offset);
    if (!in.read(reinterpret_cast<char*>(pe.data()), pe.size()) || std::memcmp(pe.data(), "PE\0\0", 4) ||
        pe[4] != 0x64 || pe[5] != 0x86)
        fail("Packaged program is not a 64-bit Windows executable: " + path.string());
}

struct Runtime {
    fs::path bin, share;
    explicit Runtime(const fs::path& requested) {
        const auto runtime = checked_absolute(requested);
        bin = fs::is_regular_file(runtime / "pusu-game.exe") ? runtime : runtime / "bin";
        share = bin.parent_path() / "share";
        for (const auto* program : {"pusu-game.exe", "pusu-installer.exe"}) pe_binary(bin / program);
        if (!fs::is_regular_file(share / "pusu" / "activity-lock-version"))
            fail("Packaged runtime lacks its game activity lock marker");
    }
    // Copies the runtime into stage\bin and stage\share.
    void copy(const fs::path& stage) const {
        copy_tree(bin, stage / "bin");
        copy_tree(share, stage / "share");
    }
};

// Same file-system path, compared as Windows does (case-insensitive, UTF-16).
bool same_path(const fs::path& a, const fs::path& b) {
    const auto x = a.lexically_normal().native(), y = b.lexically_normal().native();
    return !x.empty() && CompareStringOrdinal(x.c_str(), int(x.size()), y.c_str(), int(y.size()), TRUE) == CSTR_EQUAL;
}

bool runtime_file(std::string_view name) { return name.starts_with("bin/") || name.starts_with("share/"); }

// Windows refuses paths of 260 characters or more unless long paths are turned on (Windows 10 1607+ policy and
// our manifest's longPathAware). Check before anything is copied: the staging folder beside the destination
// (.pusu-stage-XXXXXXXXXXXXXXXX) and the destination itself must both hold the longest file.
void require_short_paths(const fs::path& root, std::size_t inside) {
    using Enabled = BOOLEAN(WINAPI*)();
    if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (const auto enabled = reinterpret_cast<Enabled>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlAreLongPathsEnabled"))))
            if (enabled()) return;
    const std::size_t parent = root.parent_path().native().size();
    const std::size_t longest = std::max(root.native().size(), parent + 1 + 28) + 1 + inside;
    if (longest > 259)
        fail("This folder path is too long for Windows: the longest game file would need " + std::to_string(longest) +
             " characters, and Windows allows 259 unless long paths are turned on. Choose a shorter folder, for example "
             "C:\\Games\\Pusu.");
}

fs::path checked_destination(const fs::path& requested) {
    const auto path = checked_absolute(requested);
    if (!path.has_relative_path()) fail("Choose a folder for Pusu, not a whole drive");
    std::vector<fs::path> reserved{platform::desktop_folder(), platform::local_app_data()};
    for (const auto* variable : {L"SystemRoot", L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432",
                                 L"ProgramData", L"USERPROFILE", L"APPDATA", L"LOCALAPPDATA", L"PUBLIC"})
        if (const wchar_t* value = _wgetenv(variable); value && *value) reserved.emplace_back(value);
    for (const auto& folder : reserved)
        if (!folder.empty() && lower(fs::absolute(folder).lexically_normal().string()) == lower(path.string()))
            fail("Choose a folder of its own for Pusu, not " + path.string());
    return path;
}

void write_atomic(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    platform::replace_file(path, text);
}

// Interrupted swap (power loss, crash): move the old files back and drop the half-new ones.
void rollback_swap(const fs::path& root) {
    const auto journal = root / journal_name, backup = root / backup_name;
    if (!fs::exists(journal)) return;
    std::istringstream in(read_text(journal, 64 << 20));
    std::string line;
    if (!std::getline(in, line) || line + '\n' != journal_header) fail("Unreadable installation journal: " + journal.string());
    // Old files all move to the backup before any new file moves in. So a new name present in
    // the backup, or one the old installation did not have, is a file from the stage; an old
    // name not yet in the backup is still the old file. Names were checked against the
    // player's own files before the swap began.
    std::set<std::string> old_names;
    std::vector<std::string> new_names;
    while (std::getline(in, line)) {
        if (line.starts_with("old\t")) old_names.insert(relative_name(line.substr(4)).generic_string());
        else if (line.starts_with("new\t")) new_names.push_back(relative_name(line.substr(4)).generic_string());
        else fail("Unreadable installation journal: " + journal.string());
    }
    for (const auto& name : new_names) {
        const auto path = root / name;
        if (fs::is_regular_file(fs::symlink_status(path)) && (fs::exists(backup / name) || !old_names.contains(name)))
            fs::remove(path);
    }
    std::error_code ignored;
    if (!fs::exists(backup / manifest_name)) fs::remove(root / manifest_name, ignored); // A half-written new one.
    if (fs::is_directory(backup)) {
        std::vector<fs::path> files;
        for (const auto& entry : fs::recursive_directory_iterator(backup))
            if (entry.is_regular_file()) files.push_back(entry.path().lexically_relative(backup));
        for (const auto& name : files) {
            const auto target = root / name;
            std::error_code ignored;
            if (fs::exists(target)) fs::remove(target);
            fs::create_directories(target.parent_path());
            platform::move_path(backup / name, target);
        }
        fs::remove_all(backup);
    }
    fs::remove(journal);
}

// Replaces the owned files `old_files` of `root` by `new_files` from `stage` (same volume) and
// writes `manifest`. Files the player added are never touched; a new file colliding with one fails.
void swap_owned(const fs::path& root, const fs::path& stage, const Owned& old_files, const Owned& new_files,
                const Owned& manifest, const ImportProgress& progress, double from, double to) {
    const auto journal = root / journal_name, backup = root / backup_name;
    if (fs::exists(journal) || fs::exists(backup)) fail("An earlier installation step was not finished; run the installer again");
    for (const auto& [name, hash] : new_files)
        if (!old_files.contains(name) && fs::exists(fs::symlink_status(root / relative_name(name))))
            fail("A file you added collides with Pusu's files: " + (root / name).string());
    fs::create_directories(root);
    std::string text(journal_header);
    for (const auto& [name, hash] : old_files) text += "old\t" + name + '\n';
    for (const auto& [name, hash] : new_files) text += "new\t" + name + '\n';
    write_atomic(journal, text);
    try {
        fs::create_directories(backup);
        std::size_t done = 0;
        const double steps = double(old_files.size() + new_files.size() + 1);
        const auto step = [&](std::string_view message) {
            if (!(++done % 128)) report(progress, from + (to - from) * double(done) / steps, message);
        };
        for (const auto& [name, hash] : old_files) {
            const auto source = root / relative_name(name);
            if (fs::exists(fs::symlink_status(source))) {
                fs::create_directories((backup / name).parent_path());
                platform::move_path(source, backup / name);
            }
            step("Setting the previous files aside");
        }
        if (fs::exists(root / manifest_name)) platform::move_path(root / manifest_name, backup / manifest_name);
        // Checks only: PUSU_TEST_SWAP_FAIL_AFTER=N fails after N new files moved in (rollback test).
        const char* fail_after = std::getenv("PUSU_TEST_SWAP_FAIL_AFTER");
        std::size_t moved = 0;
        for (const auto& [name, hash] : new_files) {
            if (fail_after && moved++ == std::size_t(std::strtoul(fail_after, nullptr, 10)))
                fail("Test failure in the middle of the swap (PUSU_TEST_SWAP_FAIL_AFTER)");
            const auto target = root / relative_name(name);
            if (fs::exists(fs::symlink_status(target))) fail("A file appeared during installation: " + target.string());
            fs::create_directories(target.parent_path());
            platform::move_path(stage / name, target);
            step("Moving the new files into place");
        }
        seal(root, manifest);
    } catch (...) {
        try { rollback_swap(root); }
        catch (const std::exception& error) {
            fail(std::string("Installation failed and could not be undone completely (") + error.what() +
                 "); the previous files are in " + backup.string());
        }
        throw;
    }
    fs::remove(journal);
    std::error_code ignored;
    fs::remove_all(backup, ignored);
    // Folders the old layout used and the new one does not.
    std::vector<fs::path> folders;
    for (const auto& [name, hash] : old_files)
        for (auto parent = fs::path(name).parent_path(); !parent.empty(); parent = parent.parent_path()) folders.push_back(parent);
    std::sort(folders.begin(), folders.end(), [](const auto& a, const auto& b) { return a.native().size() > b.native().size(); });
    for (const auto& folder : folders) if (fs::is_directory(root / folder) && fs::is_empty(root / folder, ignored)) fs::remove(root / folder, ignored);
}

// Owned installation: manifest plus every owned file present (hash-checked when `verify`).
Owned owned_installation(const fs::path& root, bool verify, const ImportProgress& progress = {}) {
    rollback_swap(root);
    auto owned = read_manifest(root);
    std::size_t done = 0;
    for (const auto& [name, hash] : owned) {
        const auto path = checked_absolute(root / name);
        regular(path);
        if (verify && digest(path) != hash) fail("A Pusu file was changed; move it out of the folder and try again: " + name);
        if (verify && !(++done % 256)) report(progress, 0.02, "Checking the existing installation");
    }
    return owned;
}

std::wstring registry_string(HKEY root, const wchar_t* key, const wchar_t* name, REGSAM view = 0) {
    wchar_t buffer[2048]{};
    DWORD size = sizeof buffer - sizeof(wchar_t);
    // RRF_RT_REG_SZ also returns REG_EXPAND_SZ values, expanded (RRF_RT_REG_EXPAND_SZ alone needs RRF_NOEXPAND).
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ | (view == KEY_WOW64_32KEY ? RRF_SUBKEY_WOW6432KEY :
                     view == KEY_WOW64_64KEY ? RRF_SUBKEY_WOW6464KEY : 0), nullptr, buffer, &size) != ERROR_SUCCESS)
        return {};
    return buffer;
}

fs::path settings_directory() { return checked_absolute(user_settings_file().parent_path()); }

fs::path recorded_installation() {
    const auto path = settings_directory() / "install-root";
    if (!fs::exists(path)) return {};
    auto text = read_text(path, 8192);
    if (!text.starts_with(location_header) || !text.ends_with('\n')) return {};
    text.pop_back();
    return fs::path(platform::wide(text.substr(location_header.size())));
}

bool launchable(const fs::path& root) {
    if (root.empty() || !root.is_absolute() || !fs::is_directory(root)) return false;
    rollback_swap(root);
    const auto owned = read_manifest(root);
    for (const auto* directory : asset_directories)
        if (!fs::is_directory(checked_absolute(root / "data" / directory))) return false;
    for (const auto* name : boot_files) {
        const auto it = owned.find(name);
        if (it == owned.end()) return false;
        const auto file = checked_absolute(root / name);
        if (it->first.starts_with("bin/")) pe_binary(file);
        const auto size = fs::file_size(file);
        if (!size || size > (256U << 20) || digest(file) != it->second) return false;
    }
    return true;
}

// COM shortcut (.lnk) to the installed game.
struct Com {
    HRESULT result;
    Com() : result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
    ~Com() { if (SUCCEEDED(result)) CoUninitialize(); }
};
template<class T> struct ComPointer {
    T* value{};
    ~ComPointer() { if (value) value->Release(); }
};
void check(HRESULT result, const std::string& what) {
    if (FAILED(result)) fail(what + " (HRESULT 0x" + [&] { std::ostringstream s; s << std::hex << unsigned(result); return s.str(); }() + ")");
}
fs::path shortcut_target(const fs::path& link) {
    Com com;
    ComPointer<IShellLinkW> shell;
    ComPointer<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&shell.value))) ||
        FAILED(shell.value->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file.value))) ||
        FAILED(file.value->Load(link.c_str(), STGM_READ)))
        return {};
    wchar_t target[MAX_PATH * 4]{};
    if (FAILED(shell.value->GetPath(target, int(std::size(target)), nullptr, SLGP_RAWPATH))) return {};
    return target;
}
void create_shortcut(const fs::path& link, const fs::path& root) {
    if (fs::exists(fs::symlink_status(link))) {
        const auto target = shortcut_target(link);
        if (!same_path(target.filename(), L"pusu-game.exe"))
            fail("Refusing to replace an unrelated shortcut: " + link.string());
    }
    Com com;
    ComPointer<IShellLinkW> shell;
    ComPointer<IPersistFile> file;
    check(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&shell.value)),
          "Cannot create a shortcut");
    const auto game = root / "bin" / "pusu-game.exe";
    const std::wstring arguments = L"--data \"" + (root / "data").native() + L"\"";
    check(shell.value->SetPath(game.c_str()), "Cannot set the shortcut target");
    check(shell.value->SetArguments(arguments.c_str()), "Cannot set the shortcut arguments");
    check(shell.value->SetWorkingDirectory((root / "bin").c_str()), "Cannot set the shortcut folder");
    check(shell.value->SetIconLocation(game.c_str(), 0), "Cannot set the shortcut icon");
    check(shell.value->SetDescription(L"Pusu: Uyan\u0131\u015f"), "Cannot set the shortcut description");
    check(shell.value->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file.value)), "Cannot save the shortcut");
    fs::create_directories(link.parent_path());
    check(file.value->Save(link.c_str(), TRUE), "Cannot save the shortcut " + link.string());
}

void set_value(HKEY key, const wchar_t* name, const std::wstring& value) {
    if (RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                       DWORD((value.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
        fail("Cannot write the uninstall entry");
}
void set_value(HKEY key, const wchar_t* name, DWORD value) {
    if (RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof value) != ERROR_SUCCESS)
        fail("Cannot write the uninstall entry");
}
// "Apps & features" entry for this user (no administrator rights needed).
void register_uninstall(const fs::path& root, const Owned& owned) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, uninstall_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        fail("Cannot create the uninstall entry");
    std::uint64_t bytes = 0;
    for (const auto& [name, hash] : owned) { std::error_code ignored; bytes += fs::file_size(root / name, ignored); }
    const auto installer = root / "bin" / "pusu-installer.exe";
    try {
        set_value(key, L"DisplayName", L"Pusu: Uyan\u0131\u015f");
        set_value(key, L"DisplayVersion", platform::wide(PUSU_VERSION));
        set_value(key, L"Publisher", L"Pusu native port");
        set_value(key, L"InstallLocation", root.native());
        set_value(key, L"DisplayIcon", (root / "bin" / "pusu-game.exe").native());
        set_value(key, L"UninstallString", L"\"" + installer.native() + L"\" --uninstall \"" + root.native() + L"\"");
        set_value(key, L"NoModify", DWORD(1));
        set_value(key, L"NoRepair", DWORD(1));
        set_value(key, L"EstimatedSize", DWORD(bytes / 1024));
    } catch (...) { RegCloseKey(key); throw; }
    RegCloseKey(key);
}

std::vector<fs::path> shortcut_folders() { return {platform::start_menu_programs(), platform::desktop_folder()}; }
} // namespace

std::vector<fs::path> find_original_games() {
    std::vector<fs::path> candidates;
    // Windows Installer: the folder of the original game's key file (Pusu.exe), then its install location.
    if (const HMODULE msi = LoadLibraryW(L"msi.dll")) {
        using ComponentPath = INT(WINAPI*)(LPCWSTR, LPCWSTR, LPWSTR, LPDWORD);
        using ProductInfo = UINT(WINAPI*)(LPCWSTR, LPCWSTR, LPWSTR, LPDWORD);
        if (const auto component_path = reinterpret_cast<ComponentPath>(reinterpret_cast<void*>(GetProcAddress(msi, "MsiGetComponentPathW")))) {
            wchar_t path[MAX_PATH * 4]{};
            DWORD size = DWORD(std::size(path));
            const INT state = component_path(original_product, original_component, path, &size);
            if (state == 3 /* INSTALLSTATE_LOCAL */ && *path) candidates.push_back(fs::path(path).parent_path());
        }
        if (const auto product_info = reinterpret_cast<ProductInfo>(reinterpret_cast<void*>(GetProcAddress(msi, "MsiGetProductInfoW")))) {
            wchar_t path[MAX_PATH * 4]{};
            DWORD size = DWORD(std::size(path));
            if (product_info(original_product, L"InstallLocation", path, &size) == ERROR_SUCCESS && *path) candidates.emplace_back(path);
        }
        FreeLibrary(msi);
    }
    const std::wstring key = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + original_product;
    for (const auto view : {REGSAM(KEY_WOW64_32KEY), REGSAM(KEY_WOW64_64KEY)})
        if (auto location = registry_string(HKEY_LOCAL_MACHINE, key.c_str(), L"InstallLocation", view); !location.empty())
            candidates.emplace_back(location);
    if (auto location = registry_string(HKEY_CURRENT_USER, key.c_str(), L"InstallLocation"); !location.empty()) candidates.emplace_back(location);
    for (const auto* variable : {L"ProgramFiles(x86)", L"ProgramW6432", L"ProgramFiles"})
        if (const wchar_t* value = _wgetenv(variable); value && *value) candidates.push_back(fs::path(value) / L"Pusu");
    std::vector<fs::path> found;
    std::set<std::string> seen;
    for (auto& candidate : candidates) {
        std::error_code error;
        auto path = fs::absolute(candidate, error).lexically_normal();
        if (!error && path.has_relative_path() && path.filename().empty()) path = path.parent_path(); // "...\Pusu\"
        if (error || !original_game_folder(path) || !seen.insert(lower(platform::narrow(path.native()))).second) continue;
        found.push_back(path);
    }
    return found;
}

fs::path find_installation() {
    std::vector<fs::path> candidates;
    try { candidates.push_back(recorded_installation()); } catch (const std::exception&) {}
    if (auto location = registry_string(HKEY_CURRENT_USER, uninstall_key, L"InstallLocation"); !location.empty())
        candidates.emplace_back(location);
    try { candidates.push_back(platform::local_app_data() / L"Programs" / L"Pusu Uyan\u0131\u015f"); } catch (const std::exception&) {}
    for (const auto& root : candidates) {
        try { if (launchable(root)) return root; }
        catch (const std::runtime_error&) {} // Stale or unsafe records must not hide other installations.
    }
    return {};
}

fs::path executable_directory() { return platform::executable_path().parent_path(); }

void extract_source(const fs::path& source, const fs::path& destination, const ImportProgress& progress) {
    const auto root = checked_destination(destination);
    require_short_paths(root, longest_asset_path());
    if (fs::exists(fs::symlink_status(root)) && !(fs::is_directory(root) && fs::is_empty(root)))
        fail("Extraction needs a new or empty folder: " + root.string());
    const auto parent = root.parent_path();
    fs::create_directories(parent);
    Scratch stage(parent, ".pusu-stage-"), scratch(parent, ".pusu-scratch-");
    extract_into(source, stage.path, scratch.path, progress);
    const auto owned = inventory(stage.path);
    report(progress, 0.97, "Publishing the imported game data");
    swap_owned(root, stage.path, {}, owned, owned, progress, 0.97, 0.995);
    report(progress, 1.0, "Original assets extracted");
}

void install_source(const InstallRequest& request, const ImportProgress& progress) {
    const auto root = checked_destination(request.destination);
    const auto parent = root.parent_path();
    require_short_paths(root, 5 + longest_asset_path()); // data\...
    if (fs::exists(fs::symlink_status(root))) {
        if (!fs::is_directory(fs::symlink_status(root))) fail("The installation folder is a file: " + root.string());
        if (!fs::exists(root / manifest_name) && !fs::exists(root / journal_name))
            for (const auto& entry : fs::directory_iterator(root))
                if (entry.path().filename() != fs::path(lock_name))
                    fail("The folder is not empty and holds no Pusu installation; choose a new or empty folder: " + root.string());
    }
    ActivityLock lock(root);
    rollback_swap(root);
    Owned old_owned;
    if (fs::exists(root / manifest_name)) old_owned = owned_installation(root, true, progress);
    const Runtime runtime(request.runtime_directory);
    const auto settings = settings_directory();
    for (const auto& outside : {settings, user_data_directory()}) {
        const auto relative = outside.lexically_relative(root);
        if (!relative.empty() && *relative.begin() != "..") fail("Install Pusu outside its settings and save folder: " + outside.string());
    }
    Scratch stage(parent, ".pusu-stage-"), scratch(parent, ".pusu-scratch-");
    extract_into(request.source, stage.path / "data", scratch.path, progress);
    report(progress, 0.95, "Copying the game program");
    runtime.copy(stage.path);
    const auto owned = inventory(stage.path);
    report(progress, 0.97, "Publishing the installation");
    swap_owned(root, stage.path, old_owned, owned, owned, progress, 0.97, 0.99);
    write_atomic(settings / "install-root", std::string(location_header) + platform::narrow(root.native()) + '\n');
    if (!request.applications_directory.empty()) create_shortcut(checked_absolute(request.applications_directory) / shortcut_name, root);
    if (!request.desktop_directory.empty()) create_shortcut(checked_absolute(request.desktop_directory) / shortcut_name, root);
    register_uninstall(root, owned);
    report(progress, 1.0, "Pusu is installed");
}

void update_runtime(const fs::path& destination, const fs::path& runtime_directory, const ImportProgress& progress) {
    const auto root = checked_absolute(destination);
    if (!fs::is_directory(root)) fail("Runtime update needs an existing Pusu folder");
    ActivityLock lock(root);
    const auto old_owned = owned_installation(root, false);
    if (!old_owned.contains("bin/pusu-game.exe")) fail("The Pusu folder has no owned game program");
    for (const auto& [name, hash] : old_owned)
        if (runtime_file(name) && digest(root / name) != hash) fail("A Pusu program file was changed; reinstall instead of updating: " + name);
    const Runtime runtime(runtime_directory);
    Scratch stage(root.parent_path(), ".pusu-stage-");
    report(progress, 0.3, "Copying the new game program");
    runtime.copy(stage.path);
    const auto new_runtime = inventory(stage.path);
    Owned old_runtime, manifest = new_runtime;
    for (const auto& [name, hash] : old_owned) {
        if (runtime_file(name)) old_runtime.emplace(name, hash);
        else manifest.emplace(name, hash);
    }
    report(progress, 0.6, "Replacing the game program");
    swap_owned(root, stage.path, old_runtime, new_runtime, manifest, progress, 0.6, 0.98);
    // An installed copy (not the portable ZIP) shows the new version in "Apps & features".
    if (const auto location = registry_string(HKEY_CURRENT_USER, uninstall_key, L"InstallLocation");
        same_path(location, root))
        register_uninstall(root, manifest);
}

void uninstall(const fs::path& requested, const ImportProgress& progress) {
    const auto root = checked_absolute(requested);
    auto lock = std::make_unique<ActivityLock>(root);
    const auto owned = owned_installation(root, false);
    const auto self = platform::executable_path();
    std::vector<fs::path> later;
    std::size_t done = 0;
    for (const auto& [name, hash] : owned) {
        const auto path = root / relative_name(name);
        // The running uninstaller and its libraries cannot delete themselves.
        if (!DeleteFileW(path.c_str())) later.push_back(path);
        if (!(++done % 256)) report(progress, 0.9 * double(done) / double(owned.size()), "Removing Pusu files");
    }
    std::error_code ignored;
    fs::remove(root / manifest_name, ignored);
    std::vector<fs::path> folders;
    for (const auto& [name, hash] : owned)
        for (auto parent = fs::path(name).parent_path(); !parent.empty(); parent = parent.parent_path()) folders.push_back(root / parent);
    std::sort(folders.begin(), folders.end(), [](const auto& a, const auto& b) { return a.native().size() > b.native().size(); });
    folders.erase(std::unique(folders.begin(), folders.end()), folders.end());
    for (const auto& folder : folders) if (fs::is_directory(folder) && fs::is_empty(folder, ignored)) fs::remove(folder, ignored);
    const auto game = root / "bin" / "pusu-game.exe";
    for (const auto& folder : shortcut_folders()) {
        const auto link = folder / shortcut_name;
        if (fs::exists(link) && same_path(shortcut_target(link), game)) fs::remove(link, ignored);
    }
    if (const auto location = registry_string(HKEY_CURRENT_USER, uninstall_key, L"InstallLocation");
        same_path(location, root))
    {
        RegDeleteTreeW(HKEY_CURRENT_USER, uninstall_key); // Values and subkeys only,
        RegDeleteKeyW(HKEY_CURRENT_USER, uninstall_key);  // then the key itself.
    }
    try { if (same_path(recorded_installation(), root)) fs::remove(settings_directory() / "install-root", ignored); }
    catch (const std::exception&) {}
    lock.reset();
    fs::remove(root / lock_name, ignored);
    report(progress, 1.0, "Pusu is uninstalled; saves and settings were kept");
    if (!later.empty()) {
        folders.push_back(root);
        platform::remove_after_exit(later, {}, folders);
    } else if (fs::is_empty(root, ignored)) fs::remove(root, ignored);
}

} // namespace pusu

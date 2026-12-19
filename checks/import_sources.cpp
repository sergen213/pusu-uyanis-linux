// Installed-game and ZIP import sources (importer.cpp): an installed original game is accepted
// only when every genuine file matches; a changed or missing file, or a ZIP holding no game,
// is refused without publishing anything. Usage: check_import_sources IMPORTED_DATA
// (an imported data folder, e.g. PUSU_ASSET_ROOT: it holds every genuine original file).
#include "importer.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

namespace fs = std::filesystem;

namespace {
std::map<std::string, std::string> manifest(const fs::path& root) {
    std::ifstream in(root / ".pusu-native-owned");
    std::string line;
    std::getline(in, line);
    assert(line == "PUSU-NATIVE-INSTALL-1");
    std::map<std::string, std::string> files;
    while (std::getline(in, line)) {
        const auto name = line.substr(65);
        if (!name.starts_with(".pusu-media-notices/")) files.emplace(name, line.substr(0, 64));
    }
    return files;
}
bool refused(const fs::path& source, const fs::path& destination) {
    try { pusu::extract_source(source, destination); }
    catch (const std::exception& error) {
        std::cerr << "refused as expected: " << error.what() << '\n';
        return !fs::exists(destination);
    }
    return false;
}
void write_zip(const fs::path& zip, const std::string& name, const std::string& text) {
    archive* a = archive_write_new();
    assert(archive_write_set_format_zip(a) == ARCHIVE_OK && archive_write_open_filename(a, zip.c_str()) == ARCHIVE_OK);
    archive_entry* entry = archive_entry_new();
    archive_entry_set_pathname(entry, name.c_str());
    archive_entry_set_size(entry, la_int64_t(text.size()));
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0644);
    assert(archive_write_header(a, entry) == ARCHIVE_OK);
    assert(archive_write_data(a, text.data(), text.size()) == la_ssize_t(text.size()));
    archive_entry_free(entry);
    assert(archive_write_close(a) == ARCHIVE_OK);
    archive_write_free(a);
}
} // namespace

int main(int argc, char** argv) try {
#ifdef NDEBUG
#error Compile this assert-based check without NDEBUG (or pass -UNDEBUG).
#endif
    if (argc != 2) { std::cerr << "Usage: check_import_sources IMPORTED_DATA\n"; return 2; }
    const fs::path assets = fs::absolute(argv[1]);
    const char* home = std::getenv("HOME");
    assert(home && *home);
    // Same file system as the assets, so the installed-game stand-in is made of hard links.
    const auto root = fs::path(home) / "import-sources";
    fs::remove_all(root);
    fs::create_directories(root);
    const auto game = root / "Program Files (x86)" / "Pusu";
    for (const auto& entry : fs::recursive_directory_iterator(assets)) {
        const auto target = game / entry.path().lexically_relative(assets);
        fs::create_directories(entry.is_directory() ? target : target.parent_path());
        if (!entry.is_directory()) fs::create_hard_link(entry.path(), target);
    }
    // The original game's own programs and saves sit beside the assets and are ignored.
    std::ofstream(game / "Pusu.exe") << "MZ original program, never copied";
    fs::create_directories(game / "save");
    std::ofstream(game / "save" / "slot0.sav") << "player save";

    const auto imported = root / "imported";
    pusu::extract_source(game, imported);
    assert(manifest(imported) == manifest(assets));
    assert(!fs::exists(imported / "Pusu.exe") && !fs::exists(imported / "save"));
    fs::remove_all(imported);

    // One changed byte in one file: refused, nothing published.
    fs::remove(game / "font" / "fonts.lst");
    {
        std::ifstream original(assets / "font" / "fonts.lst", std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(original)), {});
        bytes[0] ^= 1;
        std::ofstream(game / "font" / "fonts.lst", std::ios::binary) << bytes;
    }
    assert(refused(game, root / "changed"));
    fs::remove(game / "font" / "fonts.lst");
    fs::create_hard_link(assets / "font" / "fonts.lst", game / "font" / "fonts.lst");

    // One missing file: refused.
    fs::remove(game / "langs.txt");
    assert(refused(game, root / "missing"));

    // A ZIP holding neither a disc image nor an installed game: refused.
    write_zip(root / "other.zip", "readme.txt", "not a game");
    assert(refused(root / "other.zip", root / "from-zip"));
    // A ZIP that escapes its folder: refused.
    write_zip(root / "escape.zip", "../escape.txt", "outside");
    assert(refused(root / "escape.zip", root / "from-escape"));
    assert(!fs::exists(root.parent_path() / "escape.txt"));

    fs::remove_all(root);
    std::cout << "import sources: installed game accepted, changed/missing/foreign sources refused\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "check_import_sources: " << error.what() << '\n';
    return 1;
}

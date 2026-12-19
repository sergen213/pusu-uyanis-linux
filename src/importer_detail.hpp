#pragma once
// Internals of the import core (importer.cpp) shared with the Windows publication code
// (importer_win32.cpp). Not a public interface.
#include "importer.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace pusu::import_detail {

inline constexpr std::uint64_t max_file = 2ULL << 30, max_total = 32ULL << 30;
inline constexpr std::string_view manifest_name = ".pusu-native-owned";
inline constexpr std::string_view manifest_header = "PUSU-NATIVE-INSTALL-1";
inline constexpr std::string_view location_header = "PUSU-NATIVE-LOCATION-1\n";
inline constexpr std::array asset_directories{"font", "galeri", "interface", "level", "material", "object",
                                              "particle", "script", "scshot", "sound", "textures"};

// Relative path -> SHA-256 of every installation-owned file (the .pusu-native-owned manifest).
using Owned = std::map<std::string, std::string>;

[[noreturn]] void fail(const std::string& message);
std::string lower(std::string s);
void report(const ImportProgress& cb, double value, std::string_view message);
std::filesystem::path relative_name(std::string s);
std::filesystem::path checked_absolute(const std::filesystem::path& input);
void regular(const std::filesystem::path& p);
std::string read_text(const std::filesystem::path& p, std::uint64_t limit);
void write_text(const std::filesystem::path& p, const std::string& text, bool executable);
void copy_runtime_file(const std::filesystem::path& source, const std::filesystem::path& destination, bool executable = false);
void copy_tree(const std::filesystem::path& source, const std::filesystem::path& destination);
std::string digest(const std::filesystem::path& p);
Owned read_manifest(const std::filesystem::path& destination);
Owned inventory(const std::filesystem::path& root);
void seal(const std::filesystem::path& root, const Owned& files);
// Length of the longest relative path of an imported original file (data/ not included).
std::size_t longest_asset_path();
// Quick look for an installed original game (no genuine-file check).
bool original_game_folder(const std::filesystem::path& folder);
// Any supported source (disc image, MSI, ZIP, installed game folder) -> validated assets in `output`.
void extract_into(const std::filesystem::path& requested, const std::filesystem::path& output,
                  const std::filesystem::path& scratch, const ImportProgress& cb);

} // namespace pusu::import_detail

#pragma once
// Win32 replacements for the POSIX calls the game uses on Linux (docs/WINDOWS_PORT.md).
// Only Windows builds include this header; call sites keep their Linux code unchanged under #else.
// Paths cross as std::filesystem::path (UTF-16 on Windows); libstdc++ converts char strings as UTF-8.
#ifdef _WIN32
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pusu::platform {

// The per-user Pusu folder for an XDG variable name: the variable's absolute value + "pusu" when set (tests and
// Wine isolation), else XDG_CONFIG_HOME -> %APPDATA%\pusu, XDG_DATA_HOME -> %LOCALAPPDATA%\pusu,
// XDG_CACHE_HOME -> %LOCALAPPDATA%\pusu\cache.
std::filesystem::path pusu_directory(std::string_view xdg_variable);
std::filesystem::path executable_path();
// GUI-subsystem programs have no console. When started from a command prompt and stdout/stderr are not
// already redirected, attach to that prompt so --help, --version and log lines print there.
void attach_parent_console();
void set_environment(const char* name, const std::filesystem::path& value);
void unset_environment(const char* name);
// Creates a new private directory "<prefix><random>" and returns it.
std::filesystem::path make_temporary_directory(const std::filesystem::path& prefix);

enum class ReadResult { ok, missing, not_regular, too_large };
// Reads a whole regular file (reparse points refused) of at most `limit` bytes; I/O errors throw.
ReadResult read_file_into(const std::filesystem::path& path, std::uint64_t limit,
                          const std::function<char*(std::size_t)>& allocate);
template<class Buffer>
ReadResult read_file(const std::filesystem::path& path, std::uint64_t limit, Buffer& out) {
    return read_file_into(path, limit, [&](std::size_t size) {
        out.resize(size);
        return reinterpret_cast<char*>(out.data());
    });
}
// Writes bytes + trailing to a new file beside `path`, flushes it and moves it over `path`
// (MoveFileExW REPLACE_EXISTING | WRITE_THROUGH). An existing non-regular target is refused.
void replace_file(const std::filesystem::path& path, std::string_view bytes, std::string_view trailing = {});
// Existing directory that is not a reparse point (symlink or junction).
bool is_plain_directory(const std::filesystem::path& path);
// Existing regular file that is not a reparse point.
bool is_plain_file(const std::filesystem::path& path);
// Non-blocking LockFileEx on a CRT descriptor; false when another process holds a conflicting lock.
bool try_lock(int descriptor, bool exclusive);
// _wopen with O_BINARY | O_NOINHERIT; returns -1 and sets errno on failure.
int open_file(const std::filesystem::path& path, int flags);
// Flushes a CRT descriptor to disk.
void sync(int descriptor);
// Last-write time of a CRT descriptor's file (100 ns units since 1601), and setting it to now.
std::uint64_t write_time(int descriptor);
void touch(int descriptor);

} // namespace pusu::platform
#endif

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
// False when the output goes nowhere (started from Explorer or a shortcut).
bool attach_parent_console();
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
// Sets a file's last-write time from Unix seconds and nanoseconds.
void set_write_time(const std::filesystem::path& path, std::int64_t seconds, long nanos);
// Moves a file or folder on the same volume; never replaces an existing target. Retries briefly
// while a virus scanner holds the source; throws with the Windows reason otherwise.
void move_path(const std::filesystem::path& from, const std::filesystem::path& to);
// Known user folders (created if absent).
std::filesystem::path start_menu_programs();
std::filesystem::path desktop_folder();
std::filesystem::path local_app_data();
// UTF-8 <-> UTF-16.
std::wstring wide(std::string_view utf8);
std::string narrow(std::wstring_view utf16);
// Starts a program with arguments quoted for CommandLineToArgvW; does not wait.
void start_process(const std::filesystem::path& program, const std::vector<std::string>& arguments);
std::uint32_t process_id();
// Waits until a process has exited (true) or the time runs out (false). A process that no
// longer exists counts as exited.
bool wait_for_exit(std::uint32_t process, unsigned milliseconds);
// After this process exits, a hidden command prompt deletes these files, then removes these
// folders: `trees` with everything in them, `folders` only if empty (in the given order).
void remove_after_exit(const std::vector<std::filesystem::path>& files,
                       const std::vector<std::filesystem::path>& trees,
                       const std::vector<std::filesystem::path>& folders);
// A message box (error icon when `error`), for programs without a console.
void message_box(const std::string& title, const std::string& text, bool error);

} // namespace pusu::platform
#endif

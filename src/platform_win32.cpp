#include "platform.hpp"

#include <windows.h>
#include <shlobj.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ios>
#include <random>
#include <stdexcept>
#include <system_error>

namespace pusu::platform {
namespace fs = std::filesystem;
namespace {
[[noreturn]] void fail(DWORD error, const std::string& what) {
    throw std::system_error(int(error), std::system_category(), what);
}
struct Handle {
    HANDLE value{INVALID_HANDLE_VALUE};
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
fs::path known_folder(REFKNOWNFOLDERID id) {
    PWSTR text{};
    const HRESULT result = SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &text);
    if (FAILED(result)) {
        CoTaskMemFree(text);
        throw std::runtime_error("Cannot find the Windows user folder");
    }
    fs::path folder(text);
    CoTaskMemFree(text);
    return folder;
}
DWORD attributes(const fs::path& path) { return GetFileAttributesW(path.c_str()); }
} // namespace

fs::path pusu_directory(std::string_view xdg_variable) {
    const std::wstring name(xdg_variable.begin(), xdg_variable.end());
    if (const wchar_t* value = _wgetenv(name.c_str()); value && *value) {
        fs::path root(value);
        if (!root.is_absolute()) throw std::runtime_error(std::string(xdg_variable) + " must be an absolute path");
        return root / "pusu";
    }
    if (xdg_variable == "XDG_CONFIG_HOME") return known_folder(FOLDERID_RoamingAppData) / "pusu";
    if (xdg_variable == "XDG_DATA_HOME") return known_folder(FOLDERID_LocalAppData) / "pusu";
    if (xdg_variable == "XDG_CACHE_HOME") return known_folder(FOLDERID_LocalAppData) / "pusu" / "cache";
    throw std::invalid_argument("Unknown user folder " + std::string(xdg_variable));
}

fs::path executable_path() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), DWORD(buffer.size()));
        if (!length) fail(GetLastError(), "Cannot locate the running executable");
        if (length < buffer.size()) { buffer.resize(length); return fs::path(buffer); }
        if (buffer.size() >= 32768) throw std::runtime_error("Executable path is too long");
        buffer.resize(buffer.size() * 2);
    }
}

void attach_parent_console() {
    const auto redirected = [](DWORD which) {
        const HANDLE handle = GetStdHandle(which);
        return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
    };
    if (redirected(STD_OUTPUT_HANDLE) || redirected(STD_ERROR_HANDLE) || !AttachConsole(ATTACH_PARENT_PROCESS)) return;
    FILE* ignored{};
    freopen_s(&ignored, "CONOUT$", "w", stdout);
    freopen_s(&ignored, "CONOUT$", "w", stderr);
    std::ios::sync_with_stdio(true);
    // The prompt has already printed its next prompt line; start on a fresh line.
    std::fputs("\n", stdout);
    std::fflush(stdout);
}

void set_environment(const char* name, const fs::path& value) {
    const std::string narrow(name);
    if (_wputenv_s(std::wstring(narrow.begin(), narrow.end()).c_str(), value.c_str()))
        throw std::runtime_error("Cannot set " + narrow);
}

void unset_environment(const char* name) {
    const std::string narrow(name);
    if (_wputenv_s(std::wstring(narrow.begin(), narrow.end()).c_str(), L""))
        throw std::runtime_error("Cannot unset " + narrow);
}

fs::path make_temporary_directory(const fs::path& prefix) {
    std::random_device random;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        wchar_t suffix[17];
        swprintf(suffix, 17, L"%08x%08x", unsigned(random()), unsigned(random()));
        fs::path candidate = prefix;
        candidate += suffix;
        if (CreateDirectoryW(candidate.c_str(), nullptr)) return candidate;
        if (GetLastError() != ERROR_ALREADY_EXISTS) fail(GetLastError(), "Cannot create a temporary directory");
    }
    throw std::runtime_error("No free temporary directory name");
}

ReadResult read_file_into(const fs::path& path, std::uint64_t limit,
                          const std::function<char*(std::size_t)>& allocate) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (file.value == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return ReadResult::missing;
        const DWORD kind = attributes(path);
        if (kind != INVALID_FILE_ATTRIBUTES && (kind & FILE_ATTRIBUTE_DIRECTORY)) return ReadResult::not_regular;
        fail(error, "Cannot open " + path.string());
    }
    FILE_ATTRIBUTE_TAG_INFO tag{};
    if (!GetFileInformationByHandleEx(file.value, FileAttributeTagInfo, &tag, sizeof tag))
        fail(GetLastError(), "Cannot inspect " + path.string());
    if ((tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        GetFileType(file.value) != FILE_TYPE_DISK) return ReadResult::not_regular;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size)) fail(GetLastError(), "Cannot size " + path.string());
    if (size.QuadPart < 0 || std::uint64_t(size.QuadPart) > limit) return ReadResult::too_large;
    char* data = allocate(std::size_t(size.QuadPart));
    std::uint64_t consumed = 0;
    while (consumed < std::uint64_t(size.QuadPart)) {
        const DWORD chunk = DWORD(std::min<std::uint64_t>(std::uint64_t(size.QuadPart) - consumed, 1u << 30));
        DWORD count = 0;
        if (!ReadFile(file.value, data + consumed, chunk, &count, nullptr)) fail(GetLastError(), "Cannot read " + path.string());
        if (!count) throw std::runtime_error("File changed while reading: " + path.string());
        consumed += count;
    }
    char extra;
    DWORD count = 0;
    if (!ReadFile(file.value, &extra, 1, &count, nullptr)) fail(GetLastError(), "Cannot read " + path.string());
    if (count) throw std::runtime_error("File changed while reading: " + path.string());
    return ReadResult::ok;
}

void replace_file(const fs::path& path, std::string_view bytes, std::string_view trailing) {
    const DWORD existing = attributes(path);
    if (existing != INVALID_FILE_ATTRIBUTES &&
        (existing & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        throw std::runtime_error("Refusing to replace a non-regular file: " + path.string());
    const fs::path directory = path.has_parent_path() ? path.parent_path() : fs::path(".");
    fs::path temporary;
    HANDLE created = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 100 && created == INVALID_HANDLE_VALUE; ++attempt) {
        temporary = directory / (path.filename().wstring() + L".tmp-" + std::to_wstring(GetCurrentProcessId()) +
                                 L"-" + std::to_wstring(attempt));
        created = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (created == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS)
            fail(GetLastError(), "Cannot create a temporary file beside " + path.string());
    }
    if (created == INVALID_HANDLE_VALUE) throw std::runtime_error("No free temporary name beside " + path.string());
    bool published = false;
    try {
        {
            Handle file(created);
            for (auto chunk : {bytes, trailing}) {
                while (!chunk.empty()) {
                    const DWORD size = DWORD(std::min<std::size_t>(chunk.size(), 1u << 30));
                    DWORD written = 0;
                    if (!WriteFile(file.value, chunk.data(), size, &written, nullptr) || !written)
                        fail(GetLastError(), "Cannot write " + temporary.string());
                    chunk.remove_prefix(written);
                }
            }
            if (!FlushFileBuffers(file.value)) fail(GetLastError(), "Cannot flush " + temporary.string());
        }
        // A virus scanner or indexer may hold the old file open for a moment after the game's
        // background save writer closed it: retry those two errors for up to about 2 s.
        for (unsigned attempt = 0;; ++attempt) {
            if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) break;
            const DWORD error = GetLastError();
            if (attempt >= 40 || (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED))
                fail(error, "Cannot publish " + path.string());
            Sleep(50);
        }
        published = true;
    } catch (...) {
        if (!published) DeleteFileW(temporary.c_str());
        throw;
    }
}

bool is_plain_directory(const fs::path& path) {
    const DWORD kind = attributes(path);
    return kind != INVALID_FILE_ATTRIBUTES && (kind & FILE_ATTRIBUTE_DIRECTORY) && !(kind & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool is_plain_file(const fs::path& path) {
    const DWORD kind = attributes(path);
    return kind != INVALID_FILE_ATTRIBUTES && !(kind & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

bool try_lock(int descriptor, bool exclusive) {
    const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(descriptor));
    if (handle == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot lock an invalid descriptor");
    // Lock one byte far past the data: Windows byte-range locks are mandatory, so locking the data itself would
    // block readers of the ownership stamp.
    OVERLAPPED range{};
    range.Offset = 0xffffffffu;
    range.OffsetHigh = 0x7fffffffu;
    if (LockFileEx(handle, LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0), 0, 1, 0, &range))
        return true;
    if (GetLastError() == ERROR_LOCK_VIOLATION || GetLastError() == ERROR_IO_PENDING) return false;
    fail(GetLastError(), "Cannot lock file");
}

int open_file(const fs::path& path, int flags) {
    return _wopen(path.c_str(), flags | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
}

void sync(int descriptor) {
    if (_commit(descriptor)) throw std::system_error(errno, std::generic_category(), "Cannot flush file");
}

std::uint64_t write_time(int descriptor) {
    FILETIME written{};
    if (!GetFileTime(reinterpret_cast<HANDLE>(_get_osfhandle(descriptor)), nullptr, nullptr, &written))
        fail(GetLastError(), "Cannot read a file time");
    return (std::uint64_t(written.dwHighDateTime) << 32) | written.dwLowDateTime;
}

void touch(int descriptor) {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    if (!SetFileTime(reinterpret_cast<HANDLE>(_get_osfhandle(descriptor)), nullptr, nullptr, &now))
        fail(GetLastError(), "Cannot set a file time");
}

} // namespace pusu::platform

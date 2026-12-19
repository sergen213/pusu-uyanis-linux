#include "updater.hpp"
#include <curl/curl.h>
#include <json-c/json.h>
#include <openssl/evp.h>
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <vector>
#include <sys/stat.h>
#ifdef _WIN32 // platform: Win32 file calls; no fork/exec/waitpid
#include "platform.hpp"
#include <archive.h>
#include <archive_entry.h>
#include <array>
#include <cctype>
#include <fstream>
#include <set>
#else
#include <sys/wait.h>
#endif
#include <thread>
#include <unistd.h>

namespace pusu {
namespace {
namespace fs = std::filesystem;
#ifdef _WIN32 // platform: the portable ZIP Pusu-Windows-VERSION-x64.zip of the same release is the update payload
std::string asset_name(const ReleaseVersion& version) {
    return "Pusu-Windows-" + std::to_string(version[0]) + "." + std::to_string(version[1]) + "." +
           std::to_string(version[2]) + "-x64.zip";
}
#else
std::string asset_name(const ReleaseVersion&) { return "Pusu-Uyanis-Linux-x86_64.AppImage"; }
#endif
constexpr std::string_view repository_url = "https://github.com/sergen213/pusu-uyanis-linux/releases/download/";
constexpr std::string_view metadata_url = "https://api.github.com/repos/sergen213/pusu-uyanis-linux/releases/latest";
// Update checks only: PUSU_UPDATE_TEST_SERVER=http://127.0.0.1:PORT serves the release
// metadata at /releases/latest and assets at /download/TAG/ASSET. Loopback only; the
// size and SHA256 checks stay exactly as for GitHub.
struct TestServer { std::string base, port; };
const std::optional<TestServer>& test_server() {
    static const auto server = []() -> std::optional<TestServer> {
        const char* value = std::getenv("PUSU_UPDATE_TEST_SERVER");
        if (!value || !*value) return std::nullopt;
        const std::string_view text(value);
        constexpr std::string_view prefix = "http://127.0.0.1:";
        const auto port = text.substr(std::min(text.size(), prefix.size()));
        if (!text.starts_with(prefix) || port.empty() || port.size() > 5 ||
            !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; }))
            throw std::runtime_error("PUSU_UPDATE_TEST_SERVER must be http://127.0.0.1:PORT");
        return TestServer{std::string(text), std::string(port)};
    }();
    return server;
}
std::string download_base() { return test_server() ? test_server()->base + "/download/" : std::string(repository_url); }
constexpr std::uint64_t max_image = 2ULL * 1024 * 1024 * 1024;
constexpr std::size_t max_metadata = 1024 * 1024;
struct Descriptor {
    int value;
    explicit Descriptor(int fd) : value(fd) {}
    ~Descriptor() { if (value >= 0) close(value); }
};
void report(const ImportProgress& progress, double fraction, std::string_view message) {
    if (progress) progress(fraction, message);
}
json_object* member(json_object* object, const char* name, json_type type) {
    json_object* value = nullptr;
    if (!object || !json_object_object_get_ex(object, name, &value) || !json_object_is_type(value, type))
        throw std::runtime_error(std::string("Invalid GitHub release field: ") + name);
    return value;
}
std::string text(json_object* value) {
    std::string result(json_object_get_string(value), json_object_get_string_len(value));
    if (result.find('\0') != std::string::npos) throw std::runtime_error("NUL byte in GitHub release field.");
    return result;
}
void validate_url(const std::string& url, bool metadata) {
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> parsed(curl_url(), curl_url_cleanup);
    if (!parsed || curl_url_set(parsed.get(), CURLUPART_URL, url.c_str(), 0) != CURLUE_OK)
        throw std::runtime_error("Invalid GitHub HTTPS URL.");
    auto part = [&](CURLUPart which) {
        char* raw = nullptr;
        const auto status = curl_url_get(parsed.get(), which, &raw, 0);
        std::unique_ptr<char, decltype(&curl_free)> owned(raw, curl_free);
        return status == CURLUE_OK ? std::string(raw) : std::string{};
    };
    const auto host = part(CURLUPART_HOST), port = part(CURLUPART_PORT);
    if (const auto& server = test_server()) {
        if (part(CURLUPART_SCHEME) != "http" || host != "127.0.0.1" || port != server->port ||
            !part(CURLUPART_USER).empty() || !part(CURLUPART_PASSWORD).empty() || !part(CURLUPART_FRAGMENT).empty())
            throw std::runtime_error("Update URL is outside the loopback test server.");
        return;
    }
    if (part(CURLUPART_SCHEME) != "https" || (!port.empty() && port != "443") ||
        !part(CURLUPART_USER).empty() || !part(CURLUPART_PASSWORD).empty() || !part(CURLUPART_FRAGMENT).empty() ||
        (metadata ? host != "api.github.com" :
            host != "github.com" && host != "release-assets.githubusercontent.com" && host != "objects.githubusercontent.com"))
        throw std::runtime_error("Update URL or redirect is outside the allowed GitHub HTTPS hosts.");
}
struct Sink {
    std::string metadata;
    int fd{-1};
    std::uint64_t count{}, maximum{};
    bool failed{};
    int error{}; // errno of a failed write, e.g. ENOSPC.
    const ImportProgress* progress{};
};
std::size_t receive(char* bytes, std::size_t size, std::size_t count, void* context) noexcept {
    auto& sink = *static_cast<Sink*>(context);
    try {
        if (size && count > std::numeric_limits<std::size_t>::max() / size) return 0;
        const auto length = size * count;
        if (length > sink.maximum - sink.count) { sink.failed = true; return 0; }
        if (sink.fd < 0) sink.metadata.append(bytes, length);
        else {
            std::size_t offset = 0;
            while (offset < length) {
                const auto written = write(sink.fd, bytes + offset, length - offset);
                if (written < 0 && errno == EINTR) continue;
                if (written <= 0) { sink.error = written < 0 ? errno : EIO; sink.failed = true; return 0; }
                offset += static_cast<std::size_t>(written);
            }
        }
        sink.count += length;
        if (sink.progress) {
            const auto message = "Downloading verified release: " + std::to_string(sink.count / (1024 * 1024)) +
                " / " + std::to_string(sink.maximum / (1024 * 1024)) + " MiB";
            report(*sink.progress, .05 + .55 * static_cast<double>(sink.count) / sink.maximum, message);
        }
        return length;
    } catch (...) { sink.failed = true; return 0; }
}
void transfer(std::string url, Sink& sink, bool metadata) {
    static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (initialized != CURLE_OK) throw std::runtime_error("Cannot initialize libcurl.");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(metadata ? 60 : 1200);
    for (int redirects = 0; redirects <= 5; ++redirects) {
        validate_url(url, metadata);
        sink.count = 0;
        sink.metadata.clear();
        if (sink.fd >= 0 && (ftruncate(sink.fd, 0) || lseek(sink.fd, 0, SEEK_SET) < 0))
            throw std::runtime_error("Cannot reset update download file.");
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
        if (!curl) throw std::runtime_error("Cannot create HTTPS transfer.");
        char diagnostic[CURL_ERROR_SIZE]{};
        auto option = [&](CURLoption key, auto value) {
            if (curl_easy_setopt(curl.get(), key, value) != CURLE_OK)
                throw std::runtime_error("Cannot configure secure HTTPS transfer.");
        };
        const auto remaining = std::chrono::duration_cast<std::chrono::seconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) throw std::runtime_error("GitHub update transfer timed out.");
        option(CURLOPT_URL, url.c_str());
        option(CURLOPT_PROTOCOLS_STR, test_server() ? "http" : "https");
        option(CURLOPT_REDIR_PROTOCOLS_STR, test_server() ? "http" : "https");
        option(CURLOPT_FOLLOWLOCATION, 0L);
        option(CURLOPT_SSL_VERIFYPEER, 1L);
        option(CURLOPT_SSL_VERIFYHOST, 2L);
        option(CURLOPT_PROXY_SSL_VERIFYPEER, 1L);
        option(CURLOPT_PROXY_SSL_VERIFYHOST, 2L);
        // Keep libcurl's host trust policy when available; packaged Arch defaults
        // may name a CA file absent on Debian/Fedora. Never disable verification.
        const char* default_ca = nullptr;
        std::error_code ca_error;
        if (curl_easy_getinfo(curl.get(), CURLINFO_CAINFO, &default_ca) == CURLE_OK &&
            default_ca && !fs::is_regular_file(default_ca, ca_error)) {
            for (const char* candidate : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                    "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"}) {
                ca_error.clear();
                if (fs::is_regular_file(candidate, ca_error)) { option(CURLOPT_CAINFO, candidate); break; }
            }
        }
        option(CURLOPT_NETRC, static_cast<long>(CURL_NETRC_IGNORED));
        option(CURLOPT_USERAGENT, "Pusu-Native-Updater/" PUSU_VERSION);
        option(CURLOPT_NOSIGNAL, 1L);
        option(CURLOPT_CONNECTTIMEOUT, 20L);
        option(CURLOPT_TIMEOUT, static_cast<long>(remaining));
        option(CURLOPT_LOW_SPEED_LIMIT, 1024L);
        option(CURLOPT_LOW_SPEED_TIME, 30L);
        option(CURLOPT_ERRORBUFFER, diagnostic);
        option(CURLOPT_WRITEFUNCTION, &receive);
        option(CURLOPT_WRITEDATA, &sink);
        const auto result = curl_easy_perform(curl.get());
        if (sink.error) throw std::system_error(sink.error, std::generic_category(), "Cannot write update download");
        if (sink.failed) throw std::runtime_error("Update response exceeded its declared bound or the download was cancelled.");
        if (result != CURLE_OK)
            throw std::runtime_error(std::string("GitHub HTTPS transfer failed: ") + (diagnostic[0] ? diagnostic : curl_easy_strerror(result)));
        long status = 0;
        if (curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK)
            throw std::runtime_error("Cannot read GitHub HTTPS response status.");
        if (status == 200) return;
        if (!metadata && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
            char* redirected = nullptr;
            if (curl_easy_getinfo(curl.get(), CURLINFO_REDIRECT_URL, &redirected) != CURLE_OK || !redirected)
                throw std::runtime_error("GitHub download redirect has no valid target.");
            url = redirected;
            continue;
        }
        throw std::runtime_error("GitHub update request returned HTTP " + std::to_string(status) +
            (status == 403 || status == 429 ? " (anonymous API rate limit or access restriction)." : "."));
    }
    throw std::runtime_error("Too many GitHub download redirects.");
}
#ifndef _WIN32 // platform: AppImage extraction is Linux-only
void extract_image(const fs::path& image, const fs::path& workspace) {
    Descriptor null(open("/dev/null", O_WRONLY | O_CLOEXEC));
    int pipe[2];
    if (null.value < 0 || pipe2(pipe, O_CLOEXEC)) throw std::runtime_error("Cannot open extraction output sinks.");
    Descriptor input(pipe[0]), output(pipe[1]);
    if (fcntl(input.value, F_SETFL, O_NONBLOCK) < 0) throw std::runtime_error("Cannot configure extraction diagnostics.");
    std::string diagnostic;
    diagnostic.reserve(16384);
    const pid_t child = fork();
    if (child < 0) throw std::runtime_error("Cannot start verified AppImage extraction.");
    if (child == 0) {
        if (chdir(workspace.c_str()) || dup2(null.value, STDOUT_FILENO) < 0 || dup2(output.value, STDERR_FILENO) < 0) _exit(126);
        execl(image.c_str(), image.c_str(), "--appimage-extract", static_cast<char*>(nullptr));
        _exit(127);
    }
    close(output.value);
    output.value = -1;
    auto drain = [&] {
        char bytes[4096];
        for (int i = 0; i < 16; ++i) {
            const auto count = read(input.value, bytes, sizeof bytes);
            if (count <= 0) break;
            const auto retained = std::min<std::size_t>(static_cast<std::size_t>(count), 16384 - diagnostic.size());
            diagnostic.append(bytes, retained);
        }
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    int status = 0;
    for (;;) {
        drain();
        const auto waited = waitpid(child, &status, WNOHANG);
        if (waited == child) { drain(); break; }
        if (waited < 0 && errno != EINTR) {
            kill(child, SIGKILL);
            while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
            throw std::runtime_error("Cannot wait for verified AppImage extraction.");
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(child, SIGKILL);
            while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
            drain();
            throw std::runtime_error("Verified AppImage extraction timed out.\n" + diagnostic);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("Verified AppImage extraction failed (wait status " + std::to_string(status) + ").\n" + diagnostic);
}
#endif
} // namespace

ReleaseVersion release_version(std::string_view tag) {
    if (!tag.starts_with('v') || !tag.ends_with("-linux")) throw std::runtime_error("Expected a stable vMAJOR.MINOR.PATCH-linux release tag.");
    tag.remove_prefix(1);
    tag.remove_suffix(6);
    ReleaseVersion result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto dot = tag.find('.');
        const auto component = tag.substr(0, dot);
        if (component.empty() || (component.size() > 1 && component.front() == '0')) throw std::runtime_error("Invalid stable release version.");
        const auto parsed = std::from_chars(component.data(), component.data() + component.size(), result[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != component.data() + component.size() ||
            (i < 2 ? dot == std::string_view::npos : dot != std::string_view::npos))
            throw std::runtime_error("Invalid stable release version.");
        if (i < 2) tag.remove_prefix(dot + 1);
    }
    return result;
}
ReleaseVersion current_release_version() { return release_version("v" PUSU_VERSION "-linux"); }
Release parse_release(std::string_view json) {
    if (json.empty() || json.size() > max_metadata || json.find('\0') != std::string_view::npos)
        throw std::runtime_error("Invalid or oversized GitHub release metadata.");
    std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new(), json_tokener_free);
    if (!parser) throw std::runtime_error("Cannot create release JSON parser.");
    json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    std::unique_ptr<json_object, decltype(&json_object_put)> root(
        json_tokener_parse_ex(parser.get(), json.data(), static_cast<int>(json.size())), json_object_put);
    if (!root || json_tokener_get_error(parser.get()) != json_tokener_success || !json_object_is_type(root.get(), json_type_object))
        throw std::runtime_error("Invalid GitHub release JSON.");
    for (std::size_t i = json_tokener_get_parse_end(parser.get()); i < json.size(); ++i)
        if (json[i] != ' ' && json[i] != '\r' && json[i] != '\n' && json[i] != '\t') throw std::runtime_error("Trailing data in release JSON.");
    if (json_object_get_boolean(member(root.get(), "draft", json_type_boolean)) ||
        json_object_get_boolean(member(root.get(), "prerelease", json_type_boolean)))
        throw std::runtime_error("GitHub returned a draft or prerelease; only stable releases are supported.");
    Release result;
    result.tag = text(member(root.get(), "tag_name", json_type_string));
    result.version = release_version(result.tag);
    auto* assets = member(root.get(), "assets", json_type_array);
    bool found = false;
    if (json_object_array_length(assets) > 1000) throw std::runtime_error("Too many GitHub release assets.");
    for (std::size_t i = 0; i < json_object_array_length(assets); ++i) {
        auto* asset = json_object_array_get_idx(assets, i);
        if (text(member(asset, "name", json_type_string)) != asset_name(result.version)) continue;
        if (found) throw std::runtime_error("Duplicate native AppImage release asset.");
        found = true;
        const auto size = json_object_get_int64(member(asset, "size", json_type_int));
        if (size <= 0 || static_cast<std::uint64_t>(size) > max_image) throw std::runtime_error("Invalid release AppImage size.");
        result.size = static_cast<std::uint64_t>(size);
        if (text(member(asset, "state", json_type_string)) != "uploaded") throw std::runtime_error("Release AppImage is not fully uploaded.");
        result.sha256 = text(member(asset, "digest", json_type_string));
        if (!result.sha256.starts_with("sha256:") || result.sha256.size() != 71 ||
            !std::all_of(result.sha256.begin() + 7, result.sha256.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
            throw std::runtime_error("Release AppImage has no valid GitHub SHA256 digest.");
        result.sha256.erase(0, 7);
        result.url = text(member(asset, "browser_download_url", json_type_string));
        if (result.url != download_base() + result.tag + "/" + asset_name(result.version))
            throw std::runtime_error("Release AppImage URL does not match the fixed public repository, tag and asset.");
        validate_url(result.url, false);
    }
    if (!found) throw std::runtime_error("Stable GitHub release has no native x86_64 AppImage asset.");
    return result;
}
Release latest_release() {
    Sink sink;
    sink.maximum = max_metadata;
    transfer(test_server() ? test_server()->base + "/releases/latest" : std::string(metadata_url), sink, true);
    return parse_release(sink.metadata);
}
void verify_update_image(const fs::path& image, const Release& release) {
#ifdef _WIN32 // platform: no O_NOFOLLOW or st_nlink; is_plain_file refuses reparse points
    std::error_code size_error;
    const auto size = platform::is_plain_file(image) ? fs::file_size(image, size_error) : 0;
    Descriptor file(platform::open_file(image, _O_RDONLY));
    if (file.value < 0 || size_error || size != release.size)
        throw std::runtime_error("Downloaded AppImage size or regular-file identity does not match the GitHub release.");
#else
    Descriptor file(open(image.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    struct stat info{};
    if (file.value < 0 || fstat(file.value, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) != release.size)
        throw std::runtime_error("Downloaded AppImage size or regular-file identity does not match the GitHub release.");
#endif
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1) throw std::runtime_error("Cannot initialize update SHA256.");
    char buffer[65536];
    for (;;) {
        const auto count = read(file.value, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) throw std::runtime_error("Cannot read downloaded AppImage.");
        if (count == 0) break;
        if (EVP_DigestUpdate(hash.get(), buffer, static_cast<std::size_t>(count)) != 1) throw std::runtime_error("Cannot hash downloaded AppImage.");
    }
    unsigned char bytes[EVP_MAX_MD_SIZE];
    unsigned int length{};
    if (EVP_DigestFinal_ex(hash.get(), bytes, &length) != 1 || length != 32) throw std::runtime_error("Cannot finish update SHA256.");
    constexpr char hex[] = "0123456789abcdef";
    std::string actual(64, '0');
    for (unsigned int i = 0; i < length; ++i) { actual[2 * i] = hex[bytes[i] >> 4]; actual[2 * i + 1] = hex[bytes[i] & 15]; }
    if (actual != release.sha256) throw std::runtime_error("Downloaded AppImage SHA256 does not match GitHub; nothing was executed or installed.");
}
UpdateRuntime::~UpdateRuntime() {
    std::error_code ignored;
    if (!workspace.empty()) fs::remove_all(workspace, ignored);
}
#ifdef _WIN32 // platform: Windows update = verified ZIP, unpacked runtime, installer swaps it in after the game exits
namespace {
// The release ZIP holds one top folder with bin\, share\ and the runtime manifest. Only bin\ and
// share\ are unpacked; names are checked component by component and links or special entries refused.
void extract_release_zip(const fs::path& zip, const fs::path& runtime) {
    std::unique_ptr<archive, decltype(&archive_read_free)> a(archive_read_new(), archive_read_free);
    if (!a || archive_read_support_format_zip(a.get()) != ARCHIVE_OK ||
        archive_read_open_filename_w(a.get(), zip.c_str(), 65536) != ARCHIVE_OK)
        throw std::runtime_error("Cannot open the verified release ZIP.");
    archive_entry* entry = nullptr;
    std::set<std::string> seen;
    std::uint64_t total = 0;
    unsigned count = 0;
    int status;
    while ((status = archive_read_next_header(a.get(), &entry)) == ARCHIVE_OK) {
        if (++count > 20000) throw std::runtime_error("Release ZIP has too many entries.");
        const char* raw = archive_entry_pathname_utf8(entry);
        if (!raw) raw = archive_entry_pathname(entry);
        const auto type = archive_entry_filetype(entry);
        if (!raw || archive_entry_symlink(entry) || archive_entry_hardlink(entry) || (type != AE_IFREG && type != AE_IFDIR))
            throw std::runtime_error("Release ZIP has a link or special entry.");
        std::string name(raw);
        std::replace(name.begin(), name.end(), '\\', '/');
        while (!name.empty() && name.back() == '/') name.pop_back();
        // Strip the single top folder.
        const auto slash = name.find('/');
        const std::string inner = slash == std::string::npos ? std::string() : name.substr(slash + 1);
        fs::path relative;
        std::size_t start = 0;
        while (!inner.empty() && start <= inner.size()) {
            const auto end = std::min(inner.find('/', start), inner.size());
            const auto part = inner.substr(start, end - start);
            if (part.empty() || part == "." || part == ".." || part.size() > 255 || part.back() == '.' || part.back() == ' ' ||
                part.find_first_of(":*?\"<>|") != std::string::npos ||
                std::any_of(part.begin(), part.end(), [](unsigned char c) { return c < 32; }))
                throw std::runtime_error("Release ZIP has an unsafe path: " + name);
            relative /= fs::path(platform::wide(part));
            start = end + 1;
        }
        const auto top = relative.empty() ? std::string() : relative.begin()->string();
        if (type != AE_IFREG || (top != "bin" && top != "share")) { archive_read_data_skip(a.get()); continue; }
        std::string folded = relative.generic_string();
        std::transform(folded.begin(), folded.end(), folded.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (!seen.insert(folded).second) throw std::runtime_error("Release ZIP has a duplicate file: " + name);
        const auto size = archive_entry_size(entry);
        if (size < 0 || std::uint64_t(size) > max_image - total) throw std::runtime_error("Release ZIP is too large.");
        total += std::uint64_t(size);
        const auto target = runtime / relative;
        fs::create_directories(target.parent_path());
        std::ofstream out(target, std::ios::binary);
        std::array<char, 65536> buffer{};
        std::uint64_t written = 0;
        for (;;) {
            const auto n = archive_read_data(a.get(), buffer.data(), buffer.size());
            if (n < 0) throw std::runtime_error("Release ZIP data is damaged: " + name);
            if (n == 0) break;
            written += std::uint64_t(n);
            if (written > std::uint64_t(size)) throw std::runtime_error("Release ZIP entry exceeds its size: " + name);
            out.write(buffer.data(), n);
        }
        out.close();
        if (!out || written != std::uint64_t(size)) throw std::runtime_error("Cannot unpack " + name);
    }
    if (status != ARCHIVE_EOF) throw std::runtime_error("Release ZIP is damaged.");
}
} // namespace
std::unique_ptr<UpdateRuntime> download_runtime(const Release& release, const ImportProgress& progress) {
    auto runtime = std::make_unique<UpdateRuntime>();
    runtime->workspace = platform::make_temporary_directory(fs::temp_directory_path() / "pusu-update-");
    const auto image = runtime->workspace / "release.zip";
    {
        Descriptor file(platform::open_file(image, _O_WRONLY | _O_CREAT | _O_EXCL));
        if (file.value < 0) throw std::runtime_error("Cannot create private update download.");
        report(progress, .05, "Downloading stable release from GitHub…");
        Sink sink;
        sink.fd = file.value;
        sink.maximum = release.size;
        sink.progress = &progress;
        transfer(release.url, sink, false);
        if (sink.count != release.size) throw std::runtime_error("Incomplete GitHub release download; nothing was installed.");
        platform::sync(file.value);
    }
    report(progress, .62, "Verifying complete release size and SHA256…");
    verify_update_image(image, release);
    report(progress, .66, "Unpacking verified release…");
    runtime->directory = runtime->workspace / "runtime";
    extract_release_zip(image, runtime->directory);
    for (const auto* name : {"pusu-game.exe", "pusu-installer.exe"})
        if (!platform::is_plain_file(runtime->directory / "bin" / name))
            throw std::runtime_error("Verified release is missing a Windows program.");
    if (!platform::is_plain_file(runtime->directory / "share" / "pusu" / "activity-lock-version"))
        throw std::runtime_error("Verified release is missing its runtime layout.");
    std::error_code ignored;
    fs::remove(image, ignored);
    return runtime;
}
void UpdateRuntime::keep() noexcept { workspace.clear(); }
// Windows cannot replace a running program: start the new release's installer, which waits for
// this process to exit, swaps the runtime in and starts the new game; then exit (saves still being
// written finish in the static checkpoint writer's destructor).
[[noreturn]] void install_and_restart(UpdateRuntime& runtime, const Release& release, const fs::path& root,
                                      const fs::path& data, const fs::path& settings) {
    const auto installer = runtime.directory / "bin" / "pusu-installer.exe";
    try {
        platform::start_process(installer, {"--finish-update", "--destination", root.string(), "--data", data.string(),
                                            "--settings", settings.string(), "--workspace", runtime.workspace.string(),
                                            "--version", release.tag, "--wait-pid", std::to_string(platform::process_id())});
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(runtime.workspace, ignored);
        runtime.keep();
        throw;
    }
    runtime.keep(); // The installer owns and removes the workspace from here on.
    std::fflush(nullptr);
    std::exit(0);
}
#else
std::unique_ptr<UpdateRuntime> download_runtime(const Release& release, const ImportProgress& progress) {
    auto runtime = std::make_unique<UpdateRuntime>();
    char directory[] = "/tmp/pusu-update-XXXXXX";
    const char* made = mkdtemp(directory);
    if (!made) throw std::runtime_error("Cannot create private short-path update workspace.");
    runtime->workspace = made;
    const auto image = runtime->workspace / "release.AppImage";
    Descriptor file(open(image.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (file.value < 0) throw std::runtime_error("Cannot create private update image.");
    report(progress, .05, "Downloading stable release from GitHub…");
    Sink sink;
    sink.fd = file.value;
    sink.maximum = release.size;
    sink.progress = &progress;
    transfer(release.url, sink, false);
    if (sink.count != release.size) throw std::runtime_error("Incomplete GitHub AppImage download; nothing was installed.");
    report(progress, .62, "Verifying complete AppImage size and SHA256…");
    verify_update_image(image, release);
    if (fchmod(file.value, 0700)) throw std::runtime_error("Cannot permit verified release extraction.");
    // Close the writable image before executing it (otherwise Linux rejects ETXTBSY).
    if (close(file.value)) { file.value = -1; throw std::runtime_error("Cannot close verified update image."); }
    file.value = -1;
    report(progress, .66, "Extracting verified release runtime (not launching its installer)…");
    extract_image(image, runtime->workspace);
    runtime->directory = runtime->workspace / "squashfs-root/usr";
    for (const auto& path : {runtime->workspace / "squashfs-root", runtime->directory,
            runtime->directory / "bin", runtime->directory / "lib", runtime->directory / "share"})
        if (fs::symlink_status(path).type() != fs::file_type::directory) throw std::runtime_error("Verified release is missing its native runtime layout.");
    for (auto name : {"pusu-game", "pusu-installer"}) {
        const auto binary = runtime->directory / "bin" / name;
        if (fs::symlink_status(binary).type() != fs::file_type::regular || access(binary.c_str(), X_OK))
            throw std::runtime_error("Verified release is missing an executable native runtime binary.");
    }
    return runtime;
}
void UpdateRuntime::keep() noexcept { workspace.clear(); }
[[noreturn]] void replace_process(const fs::path& program, const std::vector<std::string>& arguments) {
    std::vector<std::string> owned{program.string()};
    owned.insert(owned.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& argument : owned) argv.push_back(argument.data());
    argv.push_back(nullptr);
    execv(program.c_str(), argv.data());
    throw std::system_error(errno, std::generic_category(), "Cannot start " + program.string());
}
[[noreturn]] void install_and_restart(UpdateRuntime& runtime, const Release& release, const fs::path& root,
                                      const fs::path& data, const fs::path& settings) {
    const auto installer = runtime.directory / "bin/pusu-installer";
    const auto workspace = runtime.workspace;
    // The new release's installer owns and removes the workspace from here on.
    runtime.keep();
    try {
        replace_process(installer, {"--finish-update", "--destination", root.string(), "--data", data.string(),
                                    "--settings", settings.string(), "--workspace", workspace.string(),
                                    "--version", release.tag});
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(workspace, ignored);
        throw;
    }
}
#endif
}

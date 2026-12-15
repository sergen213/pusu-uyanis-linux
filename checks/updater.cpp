#include "updater.hpp"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <unistd.h>

namespace fs = std::filesystem;
template<class F> void rejects(F action) {
    bool failed = false;
    try { action(); } catch (const std::exception&) { failed = true; }
    assert(failed);
}

int main(int argc, char** argv) {
#ifdef NDEBUG
#error "Updater checks require assertions"
#endif
    using namespace pusu;
    if (argc == 2 && std::string_view(argv[1]) == "--download-latest") {
        const auto release = latest_release();
        auto runtime = download_runtime(release, [](double value, std::string_view message) {
            std::cout << value << ' ' << message << '\n';
        });
        std::cout << release.tag << ' ' << release.size << ' ' << release.sha256 << '\n';
        assert(fs::is_regular_file(runtime->directory / "bin/pusu-game"));
        assert(fs::is_regular_file(runtime->directory / "bin/pusu-launcher"));
        return 0;
    }
    if (argc == 5 && std::string_view(argv[1]) == "--apply-latest") {
        // Explicit real-release integration check, never a production downgrade switch.
        apply_release_and_restart(latest_release(), fs::absolute(argv[2]), fs::absolute(argv[3]), fs::absolute(argv[4]));
        return 1;
    }
    assert(argc == 1);
    assert(release_version("v0.10.0-linux") > release_version("v0.9.99-linux"));
    assert(release_version("v1.0.0-linux") > release_version("v0.99.99-linux"));
    assert(release_version("v0.1.2-linux") == release_version("v0.1.2-linux"));
    for (auto tag : {"0.1.2", "v0.1.2", "v01.1.2-linux", "v0.1.2.3-linux", "v0.1.-2-linux", "v0.1.2-linux-rc", "v18446744073709551616.1.2-linux"})
        rejects([&] { (void)release_version(tag); });
    const std::string valid = R"({"tag_name":"v0.1.1-linux","draft":false,"prerelease":false,"assets":[{"name":"Pusu-Uyanis-Linux-x86_64.AppImage","size":3,"state":"uploaded","digest":"sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad","browser_download_url":"https://github.com/sergen213/pusu-uyanis-linux/releases/download/v0.1.1-linux/Pusu-Uyanis-Linux-x86_64.AppImage"}]})";
    const auto parsed = parse_release(valid);
    assert(parsed.tag == "v0.1.1-linux" && parsed.size == 3);
    for (auto pair : {std::pair{"\"draft\":false", "\"draft\":true"}, {"\"prerelease\":false", "\"prerelease\":true"}, {"\"size\":3", "\"size\":\"3\""}, {"\"size\":3", "\"size\":0"}, {"\"size\":3", "\"size\":2147483649"}, {"sha256:", "sha512:"}, {"https://github.com/", "http://github.com/"}, {"https://github.com/", "https://github.com.evil/"}, {"\"state\":\"uploaded\"", "\"state\":\"new\""}}) {
        auto bad = valid;
        bad.replace(bad.find(pair.first), std::string_view(pair.first).size(), pair.second);
        rejects([&] { (void)parse_release(bad); });
    }
    rejects([&] { (void)parse_release(valid + " false"); });
    rejects([&] { (void)parse_release(valid + std::string(1, '\0')); });
    auto duplicate = valid;
    const auto begin = duplicate.find("{\"name\"");
    const auto end = duplicate.rfind('}');
    duplicate.insert(end - 1, "," + valid.substr(begin, valid.rfind('}') - begin - 1));
    rejects([&] { (void)parse_release(duplicate); });
    char temp[] = "/tmp/pusu-check-update-XXXXXX";
    const auto* made = mkdtemp(temp);
    assert(made);
    const fs::path directory(made), image = directory / "image";
    { std::ofstream out(image, std::ios::binary); out << "abc"; }
    verify_update_image(image, parsed);
    { std::ofstream out(image, std::ios::binary); out << "abd"; }
    rejects([&] { verify_update_image(image, parsed); });
    { std::ofstream out(image, std::ios::binary); out << "ab"; }
    rejects([&] { verify_update_image(image, parsed); });
    fs::create_symlink(image, directory / "link");
    rejects([&] { verify_update_image(directory / "link", parsed); });
    fs::remove_all(directory);
}

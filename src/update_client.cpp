#include "update_client.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace pusu {
namespace {
bool has(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }
std::string version_of(std::string_view tag) {
    if (tag.starts_with('v')) tag.remove_prefix(1);
    if (tag.ends_with("-linux")) tag.remove_suffix(6);
    return std::string(tag);
}
}

std::string update_failure_text(std::string_view t) {
    if (has(t, "No space left") || has(t, "Disk quota"))
        return "Diskte yeterli boş yer yok. Yer açıp tekrar deneyin.";
    if (has(t, "SHA256") || has(t, "size or regular-file identity"))
        return "İndirilen dosya doğrulanamadı (bozuk ya da değiştirilmiş). Hiçbir şey kurulmadı.";
    if (has(t, "transfer closed") || has(t, "bytes missing") || has(t, "Incomplete") || has(t, "Partial") || has(t, "partial"))
        return "İndirme yarıda kesildi. Tekrar deneyin.";
    if (has(t, "cancelled")) return "İndirme durduruldu.";
    if (has(t, "transfer failed") || has(t, "HTTP") || has(t, "timed out") || has(t, "resolve") || has(t, "connect"))
        return "Sunucuya bağlanılamadı. İnternet bağlantınızı denetleyip tekrar deneyin.";
    if (has(t, "locked") || has(t, "in progress") || has(t, "running") || has(t, "identity changed") || has(t, "refused"))
        return "Oyun dosyaları kullanımda: başka bir Pusu penceresi açık olabilir. Onu kapatıp tekrar deneyin.";
    return "Güncelleme yapılamadı. Ayrıntılar oyunun hata çıktısında.";
}

UpdateClient::UpdateClient(std::filesystem::path root) : root_(std::move(root)) {
    if (!installed()) view_.message = "Güncelleme yalnız kurulu oyunda yapılabilir.";
}

UpdateClient::~UpdateClient() {
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
}

bool UpdateClient::busy() const {
    std::lock_guard lock(mutex_);
    return view_.stage == Stage::checking || view_.stage == Stage::downloading;
}

void UpdateClient::start(void (UpdateClient::*job)()) {
    if (worker_.joinable()) worker_.join(); // The previous job has finished (not busy).
    cancel_ = false;
    worker_ = std::thread([this, job] { (this->*job)(); });
}

void UpdateClient::check() {
    if (!installed() || busy()) return;
    {
        std::lock_guard lock(mutex_);
        view_ = {Stage::checking, view_.latest, false, 0, "Son sürüm denetleniyor..."};
        release_.reset();
        runtime_.reset();
    }
    start(&UpdateClient::run_check);
}

void UpdateClient::download() {
    {
        std::lock_guard lock(mutex_);
        if (!installed() || !release_ || !view_.newer || view_.stage != Stage::checked) return;
        view_.stage = Stage::downloading;
        view_.fraction = 0;
        view_.message = "İndiriliyor...";
    }
    start(&UpdateClient::run_download);
}

void UpdateClient::fail(const std::exception& error) {
    std::cerr << "Update failed: " << error.what() << '\n';
    std::lock_guard lock(mutex_);
    view_.stage = Stage::failed;
    view_.message = update_failure_text(error.what());
    runtime_.reset();
}

void UpdateClient::run_check() {
    try {
        auto release = latest_release();
        const bool newer = release.version > current_release_version();
        std::lock_guard lock(mutex_);
        view_ = {Stage::checked, release.tag, newer, 0,
                 newer ? "Yeni sürüm " + version_of(release.tag) + " indirilebilir."
                       : std::string("Oyununuz güncel.")};
        release_ = std::move(release);
    } catch (const std::exception& error) { fail(error); }
}

void UpdateClient::run_download() {
    try {
        Release release;
        { std::lock_guard lock(mutex_); release = *release_; }
        const double megabytes = static_cast<double>(release.size) / (1024 * 1024);
        auto runtime = download_runtime(release, [&](double fraction, std::string_view) {
            if (cancel_) throw std::runtime_error("Update download cancelled");
            std::lock_guard lock(mutex_);
            view_.fraction = std::clamp(fraction, 0.0, 1.0);
            if (fraction < .62) {
                const auto done = std::lround(megabytes * std::clamp((fraction - .05) / .55, 0.0, 1.0));
                view_.message = "İndiriliyor... " + std::to_string(done) + " / " + std::to_string(std::lround(megabytes)) + " MB";
            } else view_.message = "Dosya doğrulanıyor (boyut ve SHA256)...";
        });
        std::lock_guard lock(mutex_);
        runtime_ = std::move(runtime);
        view_.stage = Stage::ready;
        view_.fraction = 1;
        view_.message = "İndirildi ve doğrulandı. Kurmak için KUR VE AÇ'ı seçin.";
    } catch (const std::exception& error) { fail(error); }
}

UpdateClient::View UpdateClient::view() const {
    std::lock_guard lock(mutex_);
    return view_;
}

std::unique_ptr<UpdateRuntime> UpdateClient::take_runtime() {
    std::lock_guard lock(mutex_);
    return std::move(runtime_);
}

std::optional<Release> UpdateClient::release() const {
    std::lock_guard lock(mutex_);
    return release_;
}
} // namespace pusu

// Drives the in-game update client (src/update_client.cpp) without a window, for
// checks/update_flow.py: check, then download when newer. Prints the outcome:
//   checked newer=N latest=TAG
//   result STAGE <plain menu message>
//   workspace=DIR installer=0|1      (only when the download is ready)
// Point it at a test release with PUSU_UPDATE_TEST_SERVER=http://127.0.0.1:PORT.
#include "update_client.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>

int main() {
    using Stage = pusu::UpdateClient::Stage;
    static constexpr const char* names[]{"idle", "checking", "checked", "downloading", "ready", "failed"};
    // The root is only the install target; checking and downloading never touch it.
    pusu::UpdateClient client(std::filesystem::temp_directory_path() / "pusu-update-check-root");
    const auto settle = [&] {
        while (client.busy()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return client.view();
    };
    client.check();
    auto view = settle();
    if (view.stage == Stage::checked) {
        std::cout << "checked newer=" << view.newer << " latest=" << view.latest << '\n';
        if (view.newer) {
            client.download();
            view = settle();
        }
    }
    std::cout << "result " << names[static_cast<int>(view.stage)] << ' ' << view.message << '\n';
    if (view.stage == Stage::ready) {
        const auto runtime = client.take_runtime();
        std::cout << "workspace=" << runtime->workspace.string() << " installer="
                  << std::filesystem::is_regular_file(runtime->directory / "bin/pusu-installer") << '\n';
    }
    return 0;
}

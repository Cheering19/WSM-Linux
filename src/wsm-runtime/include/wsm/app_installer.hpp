#pragma once
// AppInstaller — installs .dmg, .pkg/.mpkg, .zip, .tar(.gz) or .app inside macOS and creates XDG shortcuts.
#include "wsm/app_registry.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/window_streamer.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wsm::runtime {

struct InstallStatus {
    uint64_t job = 0;
    bool running = false;
    bool done = false;
    bool ok = false;
    bool opens = true;
    int percent = 0;
    std::string stage;
    std::string error;
    std::string file;
    std::vector<std::string> app_ids, app_names;
};

class AppInstaller {
public:
    AppInstaller(std::string wsm_root, RuntimeHost& runtime, WindowStreamer& streamer,
                 AppRegistry& registry, std::mutex& registry_mu);
    ~AppInstaller();

    uint64_t start(const std::string& path, bool open_after = true);
    uint64_t start_builtin(const std::string& guest_app_path, bool open_after = true);
    InstallStatus status() const;
    bool busy() const { return busy_.load(); }
    std::string status_json() const;

private:
    void run(uint64_t job, std::string path, bool open_after, bool builtin);
    void set(int percent, const std::string& stage);
    void fail(const std::string& error);

    std::string root_;
    RuntimeHost& runtime_;
    WindowStreamer& streamer_;
    AppRegistry& registry_;
    std::mutex& registry_mu_;

    mutable std::mutex mu_;
    InstallStatus st_;
    std::atomic<bool> busy_{false};
    std::atomic<uint64_t> next_job_{1};
    std::thread worker_;
};

bool png_to_ico(const std::string& png_path, const std::string& ico_path);

} // namespace wsm::runtime

#pragma once
// WebDavServer — Linux host directories shared safely with the macOS runtime (mounted at ~/Linux).
//
// A WebDAV (class 1+2) server on 127.0.0.1. Inside the runtime QEMU's user network reaches
// the host's loopback at 10.0.2.2, and macOS mounts the share with mount_webdav at ~/Linux
// (~/Linux/Home, ~/Linux/Shared, ~/Linux/Mounts). Every request must carry a 32-hex random token
// as the first path segment. macOS AppleDouble ("._*") and .DS_Store files are absorbed in memory
// so they never litter Linux directories, and sensitive host dot-directories (.ssh, .gnupg, etc.)
// are hidden and blocked.
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace wsm::runtime {

class WebDavServer {
public:
    WebDavServer(uint16_t port, std::string token);
    ~WebDavServer();

    bool start(std::string& err);
    void stop();
    void set_enabled(bool on) { enabled_.store(on); }
    bool enabled() const { return enabled_.load(); }
    std::string guest_url() const { return "http://10.0.2.2:" + std::to_string(port_) + "/" + token_ + "/"; }

private:
    void accept_loop();
    void serve(int sock);

    uint16_t port_;
    std::string token_;
    int listen_ = -1;
    std::atomic<bool> running_{false}, enabled_{true};
    std::atomic<int> clients_{0};
    std::thread acceptor_;
};

} // namespace wsm::runtime

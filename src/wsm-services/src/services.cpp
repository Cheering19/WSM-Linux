#include "wsm/services.hpp"
#include "wsm/paths.hpp"

#include <pulse/simple.h>
#include <pulse/error.h>
#include <wayland-client.h>

extern "C" {
#include "ext-data-control-v1-client-protocol.h"
}

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wsm::services {

namespace {

bool run_wl_copy(const std::string& text) {
    int pipefd[2]{-1, -1};
    if (::pipe2(pipefd, O_CLOEXEC) != 0) return false;
    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        ::dup2(pipefd[0], STDIN_FILENO);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        int dn = ::open("/dev/null", O_WRONLY);
        if (dn >= 0) { ::dup2(dn, STDOUT_FILENO); ::dup2(dn, STDERR_FILENO); ::close(dn); }
        ::execlp("wl-copy", "wl-copy", "--type", "text/plain;charset=utf-8", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(pipefd[0]);
    const char* p = text.data();
    size_t rem = text.size();
    while (rem > 0) {
        ssize_t n = ::write(pipefd[1], p, rem);
        if (n <= 0) break;
        p += n;
        rem -= static_cast<size_t>(n);
    }
    ::close(pipefd[1]);
    int st = 0;
    ::waitpid(pid, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

std::string run_wl_paste() {
    int pipefd[2]{-1, -1};
    if (::pipe2(pipefd, O_CLOEXEC) != 0) return {};
    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return {};
    }
    if (pid == 0) {
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        int dn = ::open("/dev/null", O_RDWR);
        if (dn >= 0) { ::dup2(dn, STDIN_FILENO); ::dup2(dn, STDERR_FILENO); ::close(dn); }
        ::execlp("wl-paste", "wl-paste", "--no-newline", "--type", "text/plain", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(pipefd[1]);
    std::string out;
    char buf[4096];
    ssize_t n = 0;
    while ((n = ::read(pipefd[0], buf, sizeof(buf))) > 0) {
        if (out.size() < 1024 * 1024) out.append(buf, static_cast<size_t>(n));
    }
    ::close(pipefd[0]);
    int st = 0;
    ::waitpid(pid, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return {};
    return out;
}

} // namespace

// ============================================================================
// ClipboardBridge (Wayland ext-data-control-v1 + wl-clipboard fallback)
// ============================================================================
struct ClipboardBridge::Impl {
    TextCallback on_change;
    std::atomic<bool> running{false};
    int wakeup_fd = -1;
    std::thread thread;

    mutable std::mutex clip_mu;
    std::string last_text;
    std::string pending_set_text;
    bool has_pending_set = false;

    // Wayland ext-data-control objects
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_seat* seat = nullptr;
    ext_data_control_manager_v1* dc_mgr = nullptr;
    ext_data_control_device_v1* dc_dev = nullptr;
    ext_data_control_source_v1* dc_src = nullptr;
    ext_data_control_offer_v1* cur_offer = nullptr;
    bool cur_offer_has_text = false;
    std::string cur_offer_mime;
    std::string offered_text;

    static void on_offer_mime(void* data, ext_data_control_offer_v1*, const char* mime_type) {
        auto* self = static_cast<Impl*>(data);
        if (!mime_type) return;
        if (std::strcmp(mime_type, "text/plain;charset=utf-8") == 0) {
            self->cur_offer_has_text = true;
            self->cur_offer_mime = mime_type;
        } else if (!self->cur_offer_has_text && std::strcmp(mime_type, "text/plain") == 0) {
            self->cur_offer_has_text = true;
            self->cur_offer_mime = mime_type;
        } else if (!self->cur_offer_has_text && std::strcmp(mime_type, "UTF8_STRING") == 0) {
            self->cur_offer_has_text = true;
            self->cur_offer_mime = mime_type;
        }
    }
    static constexpr ext_data_control_offer_v1_listener kOfferListener = { on_offer_mime };

    static void on_dc_data_offer(void* data, ext_data_control_device_v1*, ext_data_control_offer_v1* id) {
        auto* self = static_cast<Impl*>(data);
        if (self->cur_offer) {
            ext_data_control_offer_v1_destroy(self->cur_offer);
        }
        self->cur_offer = id;
        self->cur_offer_has_text = false;
        self->cur_offer_mime.clear();
        if (id) ext_data_control_offer_v1_add_listener(id, &kOfferListener, self);
    }

    static void on_dc_selection(void* data, ext_data_control_device_v1*, ext_data_control_offer_v1* id) {
        auto* self = static_cast<Impl*>(data);
        if (!id || id != self->cur_offer || !self->cur_offer_has_text) return;

        int fds[2]{-1, -1};
        if (::pipe2(fds, O_CLOEXEC) != 0) return;
        ext_data_control_offer_v1_receive(id, self->cur_offer_mime.c_str(), fds[1]);
        wl_display_flush(self->display);
        ::close(fds[1]);

        // Read clipboard stream with short poll timeout so a stalled client never blocks us
        std::string text;
        struct pollfd pfd{fds[0], POLLIN, 0};
        char buf[4096];
        while (::poll(&pfd, 1, 250) > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
            ssize_t n = ::read(fds[0], buf, sizeof(buf));
            if (n <= 0) break;
            if (text.size() < 1024 * 1024) text.append(buf, static_cast<size_t>(n));
        }
        ::close(fds[0]);

        if (!text.empty()) {
            bool changed = false;
            {
                std::lock_guard<std::mutex> lk(self->clip_mu);
                if (text != self->last_text) {
                    self->last_text = text;
                    changed = true;
                }
            }
            if (changed && self->on_change) self->on_change(text);
        }
    }

    static void on_dc_finished(void*, ext_data_control_device_v1*) {}
    static void on_dc_primary(void* data, ext_data_control_device_v1*, ext_data_control_offer_v1* id) {
        // Every offer (regular or primary selection) is announced through data_offer first, so
        // the primary offer is usually cur_offer. Forget it before destroying it; otherwise the
        // next data_offer destroys the dangling proxy again (use-after-free in wl_proxy_marshal).
        auto* self = static_cast<Impl*>(data);
        if (!id) return;
        if (id == self->cur_offer) {
            self->cur_offer = nullptr;
            self->cur_offer_has_text = false;
            self->cur_offer_mime.clear();
        }
        ext_data_control_offer_v1_destroy(id);
    }
    static constexpr ext_data_control_device_v1_listener kDeviceListener = {
        on_dc_data_offer, on_dc_selection, on_dc_finished, on_dc_primary
    };

    static void on_src_send(void* data, ext_data_control_source_v1*, const char*, int32_t fd) {
        auto* self = static_cast<Impl*>(data);
        std::string copy;
        {
            std::lock_guard<std::mutex> lk(self->clip_mu);
            copy = self->offered_text;
        }
        if (fd >= 0) {
            const char* p = copy.data();
            size_t rem = copy.size();
            while (rem > 0) {
                ssize_t n = ::write(fd, p, rem);
                if (n <= 0) break;
                p += n;
                rem -= static_cast<size_t>(n);
            }
            ::close(fd);
        }
    }
    static void on_src_cancelled(void* data, ext_data_control_source_v1* src) {
        auto* self = static_cast<Impl*>(data);
        if (self->dc_src == src) self->dc_src = nullptr;
        ext_data_control_source_v1_destroy(src);
    }
    static constexpr ext_data_control_source_v1_listener kSourceListener = {
        on_src_send, on_src_cancelled
    };

    static void on_reg_global(void* data, wl_registry* reg, uint32_t name, const char* iface, uint32_t ver) {
        auto* self = static_cast<Impl*>(data);
        if (std::strcmp(iface, wl_seat_interface.name) == 0 && !self->seat) {
            self->seat = static_cast<wl_seat*>(wl_registry_bind(reg, name, &wl_seat_interface, std::min(ver, 4u)));
        } else if (std::strcmp(iface, ext_data_control_manager_v1_interface.name) == 0) {
            self->dc_mgr = static_cast<ext_data_control_manager_v1*>(
                wl_registry_bind(reg, name, &ext_data_control_manager_v1_interface, 1u));
        }
    }
    static void on_reg_remove(void*, wl_registry*, uint32_t) {}
    static constexpr wl_registry_listener kRegListener = { on_reg_global, on_reg_remove };
};

ClipboardBridge::ClipboardBridge() : impl_(std::make_unique<Impl>()) {}
ClipboardBridge::~ClipboardBridge() { stop(); }

bool ClipboardBridge::start(TextCallback on_host_clipboard_change) {
    if (impl_->running.load()) return true;
    impl_->on_change = std::move(on_host_clipboard_change);
    impl_->wakeup_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    std::atomic<bool> ready{false};

    impl_->thread = std::thread([this, &ready]() {
        impl_->display = wl_display_connect(nullptr);
        bool have_ext_dc = false;
        if (impl_->display) {
            impl_->registry = wl_display_get_registry(impl_->display);
            wl_registry_add_listener(impl_->registry, &Impl::kRegListener, impl_.get());
            wl_display_roundtrip(impl_->display);
            if (impl_->dc_mgr && impl_->seat) {
                impl_->dc_dev = ext_data_control_manager_v1_get_data_device(impl_->dc_mgr, impl_->seat);
                ext_data_control_device_v1_add_listener(impl_->dc_dev, &Impl::kDeviceListener, impl_.get());
                wl_display_roundtrip(impl_->display);
                have_ext_dc = true;
            }
        }

        impl_->running.store(true);
        ready.store(true);

        while (impl_->running.load()) {
            if (have_ext_dc) {
                while (wl_display_prepare_read(impl_->display) != 0) {
                    wl_display_dispatch_pending(impl_->display);
                }
                wl_display_flush(impl_->display);
                struct pollfd fds[2]{};
                fds[0].fd = wl_display_get_fd(impl_->display);
                fds[0].events = POLLIN;
                fds[1].fd = impl_->wakeup_fd;
                fds[1].events = POLLIN;
                int pr = ::poll(fds, 2, 500);
                if (pr > 0 && (fds[0].revents & POLLIN)) {
                    wl_display_read_events(impl_->display);
                    wl_display_dispatch_pending(impl_->display);
                } else {
                    wl_display_cancel_read(impl_->display);
                }
                if (pr > 0 && (fds[1].revents & POLLIN)) {
                    uint64_t v = 0;
                    ssize_t r = ::read(impl_->wakeup_fd, &v, sizeof(v));
                    (void)r;
                }

                std::string to_offer;
                bool do_offer = false;
                {
                    std::lock_guard<std::mutex> lk(impl_->clip_mu);
                    if (impl_->has_pending_set) {
                        to_offer = impl_->pending_set_text;
                        impl_->offered_text = to_offer;
                        impl_->has_pending_set = false;
                        do_offer = true;
                    }
                }
                if (do_offer && impl_->running.load()) {
                    if (impl_->dc_src) {
                        ext_data_control_source_v1_destroy(impl_->dc_src);
                        impl_->dc_src = nullptr;
                    }
                    impl_->dc_src = ext_data_control_manager_v1_create_data_source(impl_->dc_mgr);
                    ext_data_control_source_v1_add_listener(impl_->dc_src, &Impl::kSourceListener, impl_.get());
                    ext_data_control_source_v1_offer(impl_->dc_src, "text/plain;charset=utf-8");
                    ext_data_control_source_v1_offer(impl_->dc_src, "text/plain");
                    ext_data_control_source_v1_offer(impl_->dc_src, "UTF8_STRING");
                    ext_data_control_device_v1_set_selection(impl_->dc_dev, impl_->dc_src);
                    wl_display_flush(impl_->display);
                }
            } else {
                // Fallback polling via wl-paste when ext-data-control-v1 is unavailable
                struct pollfd pfd{impl_->wakeup_fd, POLLIN, 0};
                if (::poll(&pfd, 1, 1000) > 0) {
                    uint64_t v = 0;
                    ssize_t r = ::read(impl_->wakeup_fd, &v, sizeof(v));
                    (void)r;
                }
                if (!impl_->running.load()) break;
                std::string cur = run_wl_paste();
                if (!cur.empty()) {
                    bool changed = false;
                    {
                        std::lock_guard<std::mutex> lk(impl_->clip_mu);
                        if (cur != impl_->last_text) {
                            impl_->last_text = cur;
                            changed = true;
                        }
                    }
                    if (changed && impl_->on_change) impl_->on_change(cur);
                }
            }
        }

        if (impl_->cur_offer) { ext_data_control_offer_v1_destroy(impl_->cur_offer); impl_->cur_offer = nullptr; }
        if (impl_->dc_src) { ext_data_control_source_v1_destroy(impl_->dc_src); impl_->dc_src = nullptr; }
        if (impl_->dc_dev) { ext_data_control_device_v1_destroy(impl_->dc_dev); impl_->dc_dev = nullptr; }
        if (impl_->dc_mgr) { ext_data_control_manager_v1_destroy(impl_->dc_mgr); impl_->dc_mgr = nullptr; }
        if (impl_->seat) { wl_seat_destroy(impl_->seat); impl_->seat = nullptr; }
        if (impl_->registry) { wl_registry_destroy(impl_->registry); impl_->registry = nullptr; }
        if (impl_->display) { wl_display_disconnect(impl_->display); impl_->display = nullptr; }
    });

    while (!ready.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

void ClipboardBridge::stop() {
    if (!impl_->running.exchange(false)) return;
    if (impl_->wakeup_fd >= 0) {
        uint64_t one = 1;
        ssize_t r = ::write(impl_->wakeup_fd, &one, sizeof(one));
        (void)r;
    }
    if (impl_->thread.joinable()) impl_->thread.join();
    if (impl_->wakeup_fd >= 0) {
        ::close(impl_->wakeup_fd);
        impl_->wakeup_fd = -1;
    }
}

bool ClipboardBridge::set_host_text(const std::string& utf8_text) {
    {
        std::lock_guard<std::mutex> lk(impl_->clip_mu);
        impl_->last_text = utf8_text;
        impl_->pending_set_text = utf8_text;
        impl_->has_pending_set = true;
    }
    if (impl_->running.load() && impl_->dc_dev && impl_->wakeup_fd >= 0) {
        uint64_t one = 1;
        ssize_t r = ::write(impl_->wakeup_fd, &one, sizeof(one));
        (void)r;
        return true;
    }
    return run_wl_copy(utf8_text);
}

std::string ClipboardBridge::get_host_text() const {
    {
        std::lock_guard<std::mutex> lk(impl_->clip_mu);
        if (!impl_->last_text.empty()) return impl_->last_text;
    }
    return run_wl_paste();
}

// ============================================================================
// AudioBridge (PipeWire / PulseAudio low-latency float32 PCM stream)
// ============================================================================
struct AudioBridge::Impl {
    bool initialized = false;
    uint32_t sample_rate = 48000;
    uint16_t channels = 2;
    std::string device_name;
    pa_simple* stream = nullptr;
    std::mutex mutex;
};

AudioBridge::AudioBridge() : impl_(std::make_unique<Impl>()) {}
AudioBridge::~AudioBridge() { shutdown(); }

bool AudioBridge::initialize(uint32_t sample_rate, uint16_t channels) {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    if (impl_->initialized) return true;

    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_FLOAT32LE;
    ss.rate = sample_rate ? sample_rate : 48000;
    ss.channels = static_cast<uint8_t>(channels ? channels : 2);

    // 20 ms low-latency target buffer
    pa_buffer_attr attr{};
    uint32_t bytes_20ms = (ss.rate / 50u) * ss.channels * sizeof(float);
    attr.maxlength = bytes_20ms * 4u;
    attr.tlength = bytes_20ms;
    attr.prebuf = static_cast<uint32_t>(-1);
    attr.minreq = static_cast<uint32_t>(-1);
    attr.fragsize = static_cast<uint32_t>(-1);

    int err = 0;
    impl_->stream = pa_simple_new(
        nullptr,
        "WSML",
        PA_STREAM_PLAYBACK,
        nullptr,
        "macOS Audio Bridge",
        &ss,
        nullptr,
        &attr,
        &err
    );
    if (!impl_->stream) {
        return false;
    }

    impl_->sample_rate = ss.rate;
    impl_->channels = ss.channels;
    impl_->device_name = "PipeWire / PulseAudio Default Sink (" + std::to_string(ss.rate) + " Hz)";
    impl_->initialized = true;
    return true;
}

void AudioBridge::shutdown() {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    if (impl_->stream) {
        pa_simple_free(impl_->stream);
        impl_->stream = nullptr;
    }
    impl_->initialized = false;
}

bool AudioBridge::write_float_pcm(const float* interleaved_samples, uint32_t frame_count) {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    if (!impl_->initialized || !impl_->stream || !interleaved_samples || frame_count == 0) return false;
    size_t bytes = static_cast<size_t>(frame_count) * impl_->channels * sizeof(float);
    int err = 0;
    return pa_simple_write(impl_->stream, interleaved_samples, bytes, &err) == 0;
}

std::string AudioBridge::device_name() const { return impl_->device_name; }
bool AudioBridge::is_initialized() const noexcept { return impl_->initialized; }

// ============================================================================
// SharedFolderManager
// ============================================================================
bool SharedFolderManager::add_mapping(const SharedFolderMapping& mapping, std::string& err) {
    if (mapping.id.empty() || mapping.host_path.empty()) {
        err = "Mapping id and host_path are required.";
        return false;
    }
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(mapping.host_path, ec);
    if (ec) {
        err = "Invalid host_path: " + ec.message();
        return false;
    }
    std::string s = canon.string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();

    // Security policy: never allow mapping the entire root filesystem or sensitive system/secret directories
    std::string home = core::home_dir();
    if (s == "/" || s == "/etc" || s == "/proc" || s == "/sys" || s == "/dev" || s == "/boot" || s == "/root" ||
        s == (home + "/.ssh") || s == (home + "/.gnupg") || s == "C:\\" || s == "c:\\") {
        err = "Mapping sensitive system or root directory '" + s + "' is disallowed by WSML security policy.";
        return false;
    }
    for (const auto& m : mappings_) {
        if (m.id == mapping.id) {
            err = "Duplicate mapping id: " + mapping.id;
            return false;
        }
    }
    SharedFolderMapping clean = mapping;
    clean.host_path = s;
    mappings_.push_back(std::move(clean));
    return true;
}

bool SharedFolderManager::remove_mapping(const std::string& id) {
    for (auto it = mappings_.begin(); it != mappings_.end(); ++it) {
        if (it->id == id) {
            mappings_.erase(it);
            return true;
        }
    }
    return false;
}

std::vector<SharedFolderMapping> SharedFolderManager::list() const { return mappings_; }

bool SharedFolderManager::resolve_safe_host_path(const std::string& mapping_id,
                                                 const std::string& rel_path,
                                                 std::string& out_path) const {
    for (const auto& m : mappings_) {
        if (m.id != mapping_id) continue;
        std::error_code ec;
        auto base = std::filesystem::weakly_canonical(m.host_path, ec);
        if (ec) return false;
        auto combined = std::filesystem::weakly_canonical(base / rel_path, ec);
        if (ec) return false;
        std::string b = base.string();
        std::string c = combined.string();
        if (c == b || (c.size() > b.size() && c.compare(0, b.size(), b) == 0 && c[b.size()] == '/')) {
            out_path = c;
            return true;
        }
        return false;
    }
    return false;
}

} // namespace wsm::services

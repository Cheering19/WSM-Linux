#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>
#include <sys/stat.h>

namespace wsm::core {

inline std::string env_str(const char* name) {
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : std::string{};
}

inline std::string home_dir() {
    std::string h = env_str("HOME");
    return h.empty() ? "/tmp" : h;
}

inline std::string xdg_config_home() {
    std::string c = env_str("XDG_CONFIG_HOME");
    if (!c.empty() && c.front() == '/') return c;
    return home_dir() + "/.config";
}

inline std::string xdg_data_home() {
    std::string d = env_str("XDG_DATA_HOME");
    if (!d.empty() && d.front() == '/') return d;
    return home_dir() + "/.local/share";
}

inline std::string exe_path() {
    char buf[4096] = {};
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        return std::string(buf, static_cast<size_t>(n));
    }
    return {};
}

inline std::string exe_dir() {
    std::string p = exe_path();
    if (p.empty()) return ".";
    return std::filesystem::path(p).parent_path().string();
}

// Read-only shipped bundle root (AppImage $APPDIR/usr/share/wsml or source checkout root).
inline std::string resolve_bundle_root() {
    namespace fs = std::filesystem;

    std::string ov = env_str("WSML_BUNDLE_ROOT");
    if (!ov.empty() && fs::exists(ov)) return ov;

    std::string appdir = env_str("APPDIR");
    if (!appdir.empty()) {
        fs::path share = fs::path(appdir) / "usr" / "share" / "wsml";
        if (fs::exists(share)) return share.string();
    }

    std::string ep = exe_path();
    if (!ep.empty()) {
        fs::path p = fs::path(ep).parent_path();
        // Installed layout: <prefix>/bin/wsmld -> <prefix>/share/wsml
        if (fs::exists(p.parent_path() / "share" / "wsml" / "ui")) {
            return (p.parent_path() / "share" / "wsml").string();
        }
        for (int up = 0; up < 5; ++up) {
            if (fs::exists(p / "src" / "wsm-manager") || fs::exists(p / "ui")) {
                return p.string();
            }
            if (!p.has_parent_path() || p == p.parent_path()) break;
            p = p.parent_path();
        }
    }
    return xdg_data_home() + "/wsml";
}

// Mutable user runtime/storage root (holds VMs, disks, SSH keys, apps.json, icons, logs).
// Priority:
//   1. $WSML_ROOT or $WSM_ROOT environment variable
//   2. $XDG_CONFIG_HOME/wsml/root.txt (user-selected storage directory)
//   3. Local development checkout if not running inside an AppImage and runtime/reims-ctl exists there
//   4. $XDG_DATA_HOME/wsml (~/.local/share/wsml)
inline std::string resolve_wsm_root() {
    namespace fs = std::filesystem;

    for (const char* k : {"WSML_ROOT", "WSM_ROOT"}) {
        std::string v = env_str(k);
        if (!v.empty()) {
            while (v.size() > 1 && v.back() == '/') v.pop_back();
            return v;
        }
    }

    fs::path cfg = fs::path(xdg_config_home()) / "wsml" / "root.txt";
    if (fs::exists(cfg)) {
        std::ifstream f(cfg);
        std::string line;
        if (std::getline(f, line) && !line.empty()) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ' || line.back() == '/')) {
                if (line.size() == 1 && line.back() == '/') break;
                line.pop_back();
            }
            if (!line.empty()) return line;
        }
    }

    // In a source checkout (outside AppImage), if runtime/reims-ctl already exists in the repo, use it
    if (env_str("APPIMAGE").empty() && env_str("APPDIR").empty()) {
        std::string ep = exe_path();
        if (!ep.empty()) {
            fs::path p = fs::path(ep).parent_path();
            for (int up = 0; up < 5; ++up) {
                if (fs::exists(p / "CMakeLists.txt") && fs::exists(p / "runtime" / "reims-ctl")) {
                    std::error_code ec;
                    fs::path canon = fs::weakly_canonical(p, ec);
                    return ec ? p.string() : canon.string();
                }
                if (!p.has_parent_path() || p == p.parent_path()) break;
                p = p.parent_path();
            }
        }
    }

    return (fs::path(xdg_data_home()) / "wsml").string();
}

inline bool save_wsm_root(const std::string& new_root) {
    namespace fs = std::filesystem;
    fs::path dir = fs::path(xdg_config_home()) / "wsml";
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::ofstream f(dir / "root.txt", std::ios::trunc);
    if (!f) return false;
    f << new_root << "\n";
    return true;
}

inline std::string resolve_ui_dir() {
    namespace fs = std::filesystem;
    std::string b = resolve_bundle_root();
    if (fs::exists(b + "/ui/index.html")) return b + "/ui";
    if (fs::exists(b + "/src/wsm-manager/index.html")) return b + "/src/wsm-manager";
    std::string r = resolve_wsm_root();
    if (fs::exists(r + "/ui/index.html")) return r + "/ui";
    return r + "/src/wsm-manager";
}

inline std::string resolve_guest_script(const std::string& rel_under_wsm_guest) {
    namespace fs = std::filesystem;
    std::string b = resolve_bundle_root();
    for (const auto& cand : {
        b + "/guest/" + rel_under_wsm_guest,
        b + "/src/wsm-guest/" + rel_under_wsm_guest,
        resolve_wsm_root() + "/src/wsm-guest/" + rel_under_wsm_guest
    }) {
        if (fs::exists(cand)) return cand;
    }
    return b + "/guest/" + rel_under_wsm_guest;
}

inline std::string resolve_internal_bin(const std::string& name) {
    namespace fs = std::filesystem;
    std::string ed = exe_dir();
    std::string b = resolve_bundle_root();
    std::string r = resolve_wsm_root();
    std::string appdir = env_str("APPDIR");

    std::vector<std::string> candidates;
    if (!ed.empty()) candidates.push_back(ed + "/" + name);
    if (!appdir.empty()) candidates.push_back(appdir + "/usr/bin/" + name);
    candidates.push_back(b + "/bin/" + name);
    candidates.push_back(b + "/cache/cargo/bin/" + name);
    candidates.push_back(r + "/cache/cargo/bin/" + name);
    candidates.push_back(home_dir() + "/.cargo/bin/" + name);

    for (const auto& c : candidates) {
        if (::access(c.c_str(), X_OK) == 0) return c;
    }
    return ed + "/" + name;
}

inline std::string resolve_bundled_qemu_dir() {
    namespace fs = std::filesystem;
    std::string appdir = env_str("APPDIR");
    if (!appdir.empty() && fs::exists(appdir + "/usr/share/wsml/reims-ctl/qemu/current")) {
        return appdir + "/usr/share/wsml/reims-ctl/qemu/current";
    }
    std::string b = resolve_bundle_root();
    if (fs::exists(b + "/reims-ctl/qemu/current")) return b + "/reims-ctl/qemu/current";
    if (fs::exists(b + "/runtime/reims-ctl/qemu/current")) return b + "/runtime/reims-ctl/qemu/current";
    return resolve_wsm_root() + "/runtime/reims-ctl/qemu/current";
}

// Short runtime directory guaranteed to fit AF_UNIX sun_path (<= 107 bytes on Linux).
inline std::string resolve_runtime_sock_dir() {
    namespace fs = std::filesystem;
    std::string xdg_rt = env_str("XDG_RUNTIME_DIR");
    std::string dir = (!xdg_rt.empty() && xdg_rt.front() == '/' && xdg_rt.size() < 64)
        ? (xdg_rt + "/wsml")
        : ("/tmp/wsml-" + std::to_string(::getuid()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    ::chmod(dir.c_str(), 0700);
    return dir;
}

// Exact match for reims-ctl's vm::qmp_socket_in on Linux.
inline std::string resolve_reims_qmp_socket(const std::string& vm_dir, const std::string& vm_name = "wsm-default") {
    std::string own = vm_dir + "/qmp.sock";
    if (own.size() < 100) return own;

    std::string xdg_rt = env_str("XDG_RUNTIME_DIR");
    std::string tmp = env_str("TMPDIR");
    std::string runtime = (!xdg_rt.empty() && xdg_rt.front() == '/')
        ? (xdg_rt + "/reims-ctl")
        : ((tmp.empty() ? "/tmp" : tmp) + "/reims-ctl-" + std::to_string(::getuid()));
    std::string short_rt = "/tmp/reims-ctl-" + std::to_string(::getuid());

    constexpr size_t kSocketMax = 103;
    std::string named = runtime + "/" + vm_name + ".qmp";
    if (named.size() <= kSocketMax) return named;

    uint64_t h = 0xcbf29ce484222325ULL;
    for (unsigned char b : vm_name) {
        h = (h ^ static_cast<uint64_t>(b)) * 0x0100000001b3ULL;
    }
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
    std::string hashed = runtime + "/" + hex + ".qmp";
    if (hashed.size() <= kSocketMax) return hashed;
    return short_rt + "/" + hex + ".qmp";
}

// Auto-tunes guest vCPUs & RAM dynamically for Linux hosts (8 GB to 128+ GB)
inline void compute_recommended_guest_resources(uint32_t& out_vcpus, uint32_t& out_ram_mb) {
    long nprocs = ::sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t threads = nprocs > 0 ? static_cast<uint32_t>(nprocs) : 4;
    out_vcpus = (threads >= 24) ? 8 : (threads >= 12 ? 6 : (threads >= 8 ? 4 : 2));

    uint64_t total_mb = 8192;
    std::ifstream meminfo("/proc/meminfo");
    std::string key;
    uint64_t val_kb = 0;
    while (meminfo >> key >> val_kb) {
        if (key == "MemTotal:") {
            total_mb = val_kb / 1024ULL;
            break;
        }
        std::string rest;
        std::getline(meminfo, rest);
    }

    // Use ~25-33% of host RAM, clamped to [4096 MB, 16384 MB]
    uint64_t target = (total_mb / 3ULL / 1024ULL) * 1024ULL;
    if (target < 4096) target = 4096;
    if (target > 16384) target = 16384;
    out_ram_mb = static_cast<uint32_t>(target);
}

} // namespace wsm::core

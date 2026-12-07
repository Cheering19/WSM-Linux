#include "wsm/uninstaller.hpp"
#include "wsm/paths.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;

namespace wsm::runtime {
namespace {

fs::path norm(const std::string& p) {
    fs::path n = fs::path(p).lexically_normal();
    std::string s = n.string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return fs::path(s);
}

bool is_link(const fs::path& p) {
    std::error_code ec;
    return fs::is_symlink(fs::symlink_status(p, ec));
}

bool present(const fs::path& p) {
    std::error_code ec;
    return fs::symlink_status(p, ec).type() != fs::file_type::not_found && !ec;
}

// Allocated bytes, not apparent size: qcow2 disks are sparse. Never follows symlinks.
uint64_t allocated_bytes(const fs::path& p) {
    struct stat st{};
    if (::lstat(p.c_str(), &st) != 0) return 0;
    uint64_t total = static_cast<uint64_t>(st.st_blocks) * 512;
    if (!S_ISDIR(st.st_mode)) return total;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (::lstat(it->path().c_str(), &st) == 0) total += static_cast<uint64_t>(st.st_blocks) * 512;
    }
    return total;
}

bool dir_has_files(const fs::path& p) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_directory(ec)) return true;
    }
    return false;
}

std::string json_esc(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; std::snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
                else o.push_back(static_cast<char>(c));
        }
    }
    return o;
}

const char* kind_name(UninstallKind k) {
    switch (k) {
        case UninstallKind::RootItem: return "storage";
        case UninstallKind::DesktopFile: return "desktop";
        case UninstallKind::MimeDefaults: return "mime-defaults";
        case UninstallKind::ConfigItem: return "config";
    }
    return "storage";
}

// The directory an item must sit inside; used both when planning and again before removal.
fs::path base_for(const UninstallEnv& env, const UninstallItem& it) {
    switch (it.kind) {
        case UninstallKind::RootItem: return norm(env.root);
        case UninstallKind::DesktopFile: return norm(env.xdg_data_home);
        case UninstallKind::MimeDefaults:
        case UninstallKind::ConfigItem:
            // The runtime socket dir lives under $XDG_RUNTIME_DIR or /tmp, not under ~/.config.
            if (!env.runtime_sock_dir.empty() && norm(it.path) == norm(env.runtime_sock_dir))
                return norm(env.runtime_sock_dir).parent_path();
            return norm(env.xdg_config_home);
    }
    return norm(env.root);
}

void run_tool(const std::vector<std::string>& args) {
    pid_t pid = ::fork();
    if (pid < 0) return;
    if (pid == 0) {
        int dn = ::open("/dev/null", O_RDWR);
        if (dn >= 0) { ::dup2(dn, 0); ::dup2(dn, 1); ::dup2(dn, 2); ::close(dn); }
        std::vector<char*> a;
        for (const auto& s : args) a.push_back(const_cast<char*>(s.c_str()));
        a.push_back(nullptr);
        ::execvp(a[0], a.data());
        ::_exit(127);
    }
    int st = 0;
    for (int i = 0; i < 100; ++i) {  // at most 10 s; a stuck cache refresh must not block removal
        if (::waitpid(pid, &st, WNOHANG) == pid) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &st, 0);
}

bool write_file_atomically(const fs::path& target, const std::string& text) {
    struct stat st{};
    mode_t mode = (::stat(target.c_str(), &st) == 0) ? (st.st_mode & 07777) : 0644;
    fs::path tmp = target;
    tmp += ".wsml-uninstall.tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o) return false;
        o << text;
        if (!o.flush()) return false;
    }
    ::chmod(tmp.c_str(), mode);
    std::error_code ec;
    fs::rename(tmp, target, ec);
    if (ec) { fs::remove(tmp, ec); return false; }
    return true;
}

} // namespace

UninstallEnv UninstallEnv::current() {
    UninstallEnv e;
    e.root = core::resolve_wsm_root();
    e.home = core::home_dir();
    e.xdg_data_home = core::xdg_data_home();
    e.xdg_config_home = core::xdg_config_home();
    // Same location as core::resolve_runtime_sock_dir(), computed without creating it.
    std::string rt = core::env_str("XDG_RUNTIME_DIR");
    e.runtime_sock_dir = (!rt.empty() && rt.front() == '/' && rt.size() < 64)
        ? (rt + "/wsml") : ("/tmp/wsml-" + std::to_string(::getuid()));
    return e;
}

bool uninstall_root_is_sane(const std::string& root, const std::string& home, std::string& why) {
    if (root.empty() || root.front() != '/') { why = "the storage location is not an absolute path"; return false; }
    fs::path r = norm(root), h = norm(home);
    int depth = 0;
    for (const auto& c : r.relative_path()) { (void)c; ++depth; }
    if (depth < 2) { why = "the storage location (" + r.string() + ") is a top-level folder"; return false; }
    if (r == h) { why = "the storage location is your home folder"; return false; }
    auto rel = h.lexically_relative(r);
    if (!rel.empty() && rel.native().rfind("..", 0) != 0) {
        why = "the storage location (" + r.string() + ") contains your home folder"; return false;
    }
    return true;
}

bool uninstall_target_is_safe(const std::string& base, const std::string& target, std::string& why) {
    if (base.empty() || base.front() != '/' || target.empty() || target.front() != '/') {
        why = "not an absolute path"; return false;
    }
    fs::path b = norm(base), t = norm(target);
    fs::path rel = t.lexically_relative(b);
    if (rel.empty() || rel == ".") { why = "would remove the folder itself"; return false; }
    for (const auto& c : rel) {
        if (c == ".." || c == ".") { why = "outside " + b.string(); return false; }
    }
    // Components strictly between base and target must be real directories, never symlinks:
    // a symlinked runtime/ could otherwise point removal anywhere on the machine.
    fs::path cur = b;
    auto last = std::prev(rel.end());
    for (auto it = rel.begin(); it != last; ++it) {
        cur /= *it;
        if (is_link(cur)) { why = cur.string() + " is a symbolic link"; return false; }
    }
    return true;
}

std::string strip_mimeapps_entries(const std::string& text, const std::string& desktop_id) {
    std::istringstream in(text);
    std::ostringstream out;
    std::string line;
    bool trailing_nl = !text.empty() && text.back() == '\n';
    bool first = true;
    auto emit = [&](const std::string& l) { if (!first) out << '\n'; out << l; first = false; };
    while (std::getline(in, line)) {
        auto eq = line.find('=');
        bool is_entry = eq != std::string::npos && !line.empty() && line[0] != '#' && line[0] != '[';
        if (!is_entry || line.find(desktop_id) == std::string::npos) { emit(line); continue; }
        std::string key = line.substr(0, eq + 1), val = line.substr(eq + 1);
        bool had_trailing = !val.empty() && val.back() == ';';
        std::vector<std::string> keep;
        std::stringstream vs(val);
        for (std::string part; std::getline(vs, part, ';');) {
            if (!part.empty() && part != desktop_id) keep.push_back(part);
        }
        if (keep.empty()) continue;  // the association only pointed at WSML: drop the line
        std::string joined;
        for (size_t i = 0; i < keep.size(); ++i) joined += (i ? ";" : "") + keep[i];
        if (had_trailing) joined += ";";
        emit(key + joined);
    }
    std::string s = out.str();
    if (trailing_nl) s += '\n';
    return s;
}

UninstallPlan plan_uninstall(const UninstallEnv& env, const UninstallOptions& opts) {
    UninstallPlan plan;
    fs::path root = norm(env.root);
    plan.root = root.string();
    std::string why;
    if (!uninstall_root_is_sane(env.root, env.home, why)) {
        plan.error = "WSML won't remove files automatically because " + why + ".";
        return plan;
    }
    std::error_code ec;
    plan.default_root = root == norm(env.xdg_data_home) / "wsml";
    plan.source_checkout = fs::exists(root / "CMakeLists.txt", ec) && fs::exists(root / "src" / "wsm-runtime", ec);

    auto add = [&](UninstallKind kind, const fs::path& p, const std::string& label, bool optional = false,
                   bool selected = true) {
        if (!present(p)) return;
        UninstallItem it;
        it.path = p.string();
        it.label = label;
        it.kind = kind;
        it.optional = optional;
        it.selected = selected;
        std::string w;
        if (!uninstall_target_is_safe(base_for(env, it).string(), it.path, w)) {
            plan.kept.push_back(it.path + " (kept: " + w + ")");
            return;
        }
        it.bytes = kind == UninstallKind::MimeDefaults ? 0 : allocated_bytes(p);
        if (it.selected) plan.total_bytes += it.bytes;
        plan.items.push_back(std::move(it));
    };

    // ---- inside the storage root (explicit allowlist) ----
    const fs::path rc = root / "runtime" / "reims-ctl";
    add(UninstallKind::RootItem, rc / "vms", "macOS virtual machine (system disk, firmware and settings)");
    add(UninstallKind::RootItem, rc / "installers", "Downloaded macOS installer", true, opts.remove_installer);
    add(UninstallKind::RootItem, root / "runtime" / "reims-ctl-config", "Runtime manager settings");
    add(UninstallKind::RootItem, root / "runtime" / "config", "WSML settings, runtime sign-in key and password");
    add(UninstallKind::RootItem, root / "runtime" / "apps", "Installed Mac app records and icons");
    add(UninstallKind::RootItem, root / "runtime" / "templates", "Saved runtime templates");
    add(UninstallKind::RootItem, root / "runtime" / "storage", "Runtime storage data");
    add(UninstallKind::RootItem, root / "runtime" / "shared", "Runtime shared data");
    for (const char* c : {"tmp", "webkitgtk", "reims-util", "mesa_shader_cache", "nvidia", "radv_builtin_shaders"})
        add(UninstallKind::RootItem, root / "cache" / c, "Temporary files and caches");
    for (const char* l : {"provision.log", "runtime.log"})
        add(UninstallKind::RootItem, root / "logs" / l, "Setup and runtime logs");

    // Build outputs: part of an installed WSML's data, but of the developer's tree in a checkout.
    const std::vector<std::pair<fs::path, std::string>> build_outputs = {
        {rc / "qemu", "QEMU runtime"},
        {rc / "prebuilt", "Runtime boot files"},  // staged by build-reims-linux.sh, packaged into the AppImage
        {rc / "ambrosia", "Apple-silicon app translator"},
        {rc / "install.toml", "Runtime install record"},
        {root / "cache" / "reims-ctl", "Runtime build cache"},
    };
    for (const auto& [p, label] : build_outputs) {
        if (plan.source_checkout) {
            if (present(p)) plan.kept.push_back(p.string() + " (kept: build output of this source checkout)");
        } else {
            add(UninstallKind::RootItem, p, label);
        }
    }

    // The shared folder may hold the user's own files.
    const fs::path shared = root / "fs";
    if (present(shared)) {
        if (fs::is_directory(fs::symlink_status(shared, ec)) && !dir_has_files(shared)) {
            add(UninstallKind::RootItem, shared, "Shared folder (empty)");
        } else {
            add(UninstallKind::RootItem, shared, "Shared folder, including any files you put there", true,
                opts.remove_shared_folder);
        }
    }

    // Report anything else in WSML's folders instead of guessing about it.
    std::set<std::string> known;
    for (const auto& it : plan.items) known.insert(it.path);
    for (const auto& [p, l] : build_outputs) { (void)l; known.insert(p.string()); }
    known.insert((root / "logs" / "build-reims.log").string());
    for (const char* c : {"cargo", "pip", "tools"}) known.insert((root / "cache" / c).string());
    for (const fs::path& dir : {root / "runtime", rc, root / "cache", root / "logs"}) {
        if (!fs::is_directory(fs::symlink_status(dir, ec))) continue;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            std::string p = e.path().string();
            if (known.count(p) || p == rc.string()) continue;
            plan.kept.push_back(p + " (kept: not a file WSML's runtime creates)");
        }
    }
    if (plan.source_checkout) {
        for (const char* c : {"cargo", "pip", "tools"})
            if (present(root / "cache" / c)) plan.kept.push_back((root / "cache" / c).string() + " (kept: build output of this source checkout)");
        if (present(root / "logs" / "build-reims.log"))
            plan.kept.push_back((root / "logs" / "build-reims.log").string() + " (kept: build log of this source checkout)");
    }

    // ---- desktop integration ----
    const fs::path data = norm(env.xdg_data_home);
    const fs::path apps = data / "applications", icons = data / "icons" / "hicolor" / "256x256" / "apps";
    add(UninstallKind::DesktopFile, apps / "wsml.desktop", "WSML launcher entry");
    add(UninstallKind::DesktopFile, apps / "wsml-installer.desktop", "Opener for .dmg and .pkg files");
    add(UninstallKind::DesktopFile, apps / "wsml-desktop.desktop", "macOS desktop launcher");
    add(UninstallKind::DesktopFile, icons / "wsml.png", "WSML icon");
    add(UninstallKind::DesktopFile, data / "mime" / "packages" / "wsml-macos.xml", "macOS file types (.dmg, .pkg)");
    for (const fs::path& dir : {apps, icons}) {
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            std::string fn = e.path().filename().string();
            if (fn.rfind("wsml.app.", 0) != 0) continue;
            if (!(fn.size() > 8 && (fn.compare(fn.size() - 8, 8, ".desktop") == 0 ||
                                    fn.compare(fn.size() - 4, 4, ".png") == 0))) continue;
            auto st = e.symlink_status(ec);
            if (fs::is_directory(st)) continue;
            add(UninstallKind::DesktopFile, e.path(),
                dir == apps ? "Mac app launcher entry" : "Mac app icon");
        }
    }

    // ---- user configuration ----
    const fs::path cfg = norm(env.xdg_config_home);
    add(UninstallKind::ConfigItem, cfg / "autostart" / "wsml-warm.desktop", "Background start at login");
    add(UninstallKind::ConfigItem, cfg / "wsml" / "root.txt", "Storage location setting");
    {
        std::ifstream f(cfg / "mimeapps.list", std::ios::binary);
        std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (t.find("wsml-installer.desktop") != std::string::npos)
            add(UninstallKind::MimeDefaults, cfg / "mimeapps.list", "WSML as default app for .dmg and .pkg files");
    }
    if (!env.runtime_sock_dir.empty())
        add(UninstallKind::ConfigItem, norm(env.runtime_sock_dir), "Temporary runtime sockets");
    return plan;
}

UninstallResult execute_uninstall(const UninstallEnv& env, const UninstallPlan& plan,
                                  const std::function<void(const std::string&)>& progress) {
    UninstallResult r;
    r.kept = plan.kept;
    std::string why;
    if (!plan.error.empty() || !uninstall_root_is_sane(env.root, env.home, why) || norm(env.root) != norm(plan.root)) {
        r.failed.push_back(plan.error.empty() ? ("storage location check failed: " + why) : plan.error);
        return r;
    }
    bool desktop_changed = false, mime_changed = false;
    for (const auto& it : plan.items) {
        if (!it.selected) {
            r.kept.push_back(it.path + " (kept: you chose to keep it)");
            continue;
        }
        if (!uninstall_target_is_safe(base_for(env, it).string(), it.path, why)) {
            r.failed.push_back(it.path + ": " + why);
            continue;
        }
        if (progress) progress(it.label);
        std::error_code ec;
        if (it.kind == UninstallKind::MimeDefaults) {
            std::ifstream f(it.path, std::ios::binary);
            std::string t((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            f.close();
            if (write_file_atomically(it.path, strip_mimeapps_entries(t, "wsml-installer.desktop")))
                r.removed.push_back(it.path + " (WSML entries removed)");
            else
                r.failed.push_back(it.path + ": couldn't be rewritten");
            continue;
        }
        if (is_link(it.path)) fs::remove(it.path, ec);      // the link only, never its target
        else fs::remove_all(it.path, ec);                        // does not follow nested symlinks
        if (ec || present(it.path)) {
            r.failed.push_back(it.path + ": " + (ec ? ec.message() : std::string("still present")));
            continue;
        }
        r.removed.push_back(it.path);
        r.freed_bytes += it.bytes;
        if (it.kind == UninstallKind::DesktopFile) {
            desktop_changed = true;
            if (it.path.find("/mime/packages/") != std::string::npos) mime_changed = true;
        }
    }

    // Containers WSML created, removed only when nothing is left in them.
    const fs::path root = norm(env.root);
    std::vector<fs::path> containers = {root / "runtime" / "reims-ctl", root / "runtime", root / "cache",
                                        root / "logs", root / "fs", norm(env.xdg_config_home) / "wsml"};
    if (plan.default_root) containers.push_back(root);
    for (const auto& d : containers) {
        std::error_code ec;
        if (!fs::is_directory(fs::symlink_status(d, ec)) || !fs::is_empty(d, ec)) continue;
        if (fs::remove(d, ec)) r.removed.push_back(d.string() + " (empty folder)");
    }
    if (plan.default_root && present(root)) r.kept.push_back(root.string() + " (kept: not empty)");

    if (desktop_changed) run_tool({"update-desktop-database", (norm(env.xdg_data_home) / "applications").string()});
    if (mime_changed) run_tool({"update-mime-database", (norm(env.xdg_data_home) / "mime").string()});
    r.ok = r.failed.empty();
    return r;
}

std::string uninstall_plan_to_json(const UninstallPlan& p) {
    std::ostringstream o;
    o << "{\"root\":\"" << json_esc(p.root) << "\",\"default_root\":" << (p.default_root ? "true" : "false")
      << ",\"source_checkout\":" << (p.source_checkout ? "true" : "false")
      << ",\"total_bytes\":" << p.total_bytes << ",\"error\":\"" << json_esc(p.error) << "\",\"items\":[";
    for (size_t i = 0; i < p.items.size(); ++i) {
        const auto& it = p.items[i];
        o << (i ? "," : "") << "{\"path\":\"" << json_esc(it.path) << "\",\"label\":\"" << json_esc(it.label)
          << "\",\"kind\":\"" << kind_name(it.kind) << "\",\"bytes\":" << it.bytes
          << ",\"optional\":" << (it.optional ? "true" : "false")
          << ",\"selected\":" << (it.selected ? "true" : "false") << "}";
    }
    o << "],\"kept\":[";
    for (size_t i = 0; i < p.kept.size(); ++i) o << (i ? "," : "") << "\"" << json_esc(p.kept[i]) << "\"";
    o << "]}";
    return o.str();
}

std::string uninstall_result_to_json(const UninstallResult& r) {
    auto arr = [](const std::vector<std::string>& v) {
        std::string s = "[";
        for (size_t i = 0; i < v.size(); ++i) s += (i ? ",\"" : "\"") + json_esc(v[i]) + "\"";
        return s + "]";
    };
    std::ostringstream o;
    o << "{\"ok\":" << (r.ok ? "true" : "false") << ",\"freed_bytes\":" << r.freed_bytes
      << ",\"removed\":" << arr(r.removed) << ",\"failed\":" << arr(r.failed) << ",\"kept\":" << arr(r.kept) << "}";
    return o.str();
}

} // namespace wsm::runtime

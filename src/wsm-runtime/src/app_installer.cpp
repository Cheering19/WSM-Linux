#include "wsm/app_installer.hpp"
#include "wsm/paths.hpp"
#include "wsm/shell_integration.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace wsm::runtime {

namespace fs = std::filesystem;

namespace {

std::string jesc(const std::string& s) {
    std::string o;
    for (char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': break;
            case '\t': o += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) break;
                o += c;
        }
    }
    return o;
}

std::string safe_remote_name(const std::string& name) {
    std::string o;
    for (char c : name) {
        o += (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_') ? c : '_';
    }
    return o.empty() ? std::string("package") : o;
}

std::vector<std::string> split(const std::string& s, char d) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == d) { out.push_back(cur); cur.clear(); }
        else cur += c;
    }
    out.push_back(cur);
    return out;
}

int run_tar_pack(const std::string& out_tar, const std::string& parent_dir, const std::string& folder_name) {
    pid_t p = ::fork();
    if (p < 0) return -1;
    if (p == 0) {
        int dn = ::open("/dev/null", O_RDWR);
        if (dn >= 0) { ::dup2(dn, STDIN_FILENO); ::dup2(dn, STDOUT_FILENO); ::dup2(dn, STDERR_FILENO); ::close(dn); }
        ::execlp("tar", "tar", "-cf", out_tar.c_str(), "-C", parent_dir.c_str(), folder_name.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    int st = 0;
    ::waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

} // namespace

bool png_to_ico(const std::string& png_path, const std::string& ico_path) {
    std::ifstream in(png_path, std::ios::binary);
    if (!in) return false;
    std::string png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (png.size() < 24 || png.compare(1, 3, "PNG") != 0) return false;
    auto u32 = [](uint32_t v, std::string& o) { for (int i = 0; i < 4; ++i) o += static_cast<char>((v >> (8 * i)) & 0xFF); };
    auto u16 = [](uint16_t v, std::string& o) { o += static_cast<char>(v & 0xFF); o += static_cast<char>(v >> 8); };
    std::string ico;
    u16(0, ico); u16(1, ico); u16(1, ico);
    ico += '\0'; ico += '\0'; ico += '\0'; ico += '\0';
    u16(1, ico); u16(32, ico);
    u32(static_cast<uint32_t>(png.size()), ico);
    u32(22, ico);
    ico += png;
    fs::create_directories(fs::path(ico_path).parent_path());
    std::ofstream out(ico_path, std::ios::binary | std::ios::trunc);
    out.write(ico.data(), static_cast<std::streamsize>(ico.size()));
    return static_cast<bool>(out);
}

AppInstaller::AppInstaller(std::string wsm_root, RuntimeHost& runtime, WindowStreamer& streamer,
                           AppRegistry& registry, std::mutex& registry_mu)
    : root_(std::move(wsm_root)), runtime_(runtime), streamer_(streamer), registry_(registry), registry_mu_(registry_mu) {}

AppInstaller::~AppInstaller() {
    if (worker_.joinable()) worker_.join();
}

uint64_t AppInstaller::start(const std::string& raw, bool open_after) {
    if (busy_.exchange(true)) return 0;
    std::string path = raw;
    while (!path.empty() && (path.back() == '\r' || path.back() == '\n' || path.back() == ' ' || path.back() == '"')) path.pop_back();
    while (!path.empty() && (path.front() == '"' || path.front() == ' ')) path.erase(0, 1);
    if (path.rfind("file://", 0) == 0) path = path.substr(7);

    uint64_t job = next_job_.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_ = InstallStatus{};
        st_.job = job;
        st_.running = true;
        st_.file = fs::path(path).filename().string();
        st_.stage = "Getting ready";
        st_.opens = open_after;
    }
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread(&AppInstaller::run, this, job, path, open_after, false);
    return job;
}

uint64_t AppInstaller::start_builtin(const std::string& a, bool open_after) {
    bool ok = a.size() > 18 && a.compare(a.size() - 4, 4, ".app") == 0 && a.find("..") == std::string::npos &&
              (a.rfind("/Applications/", 0) == 0 || a.rfind("/System/Applications/", 0) == 0);
    for (char c : a) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || std::strchr("/ .-_+&(),", c)) || c == 0) ok = false;
    }
    if (!ok || busy_.exchange(true)) return 0;
    uint64_t job = next_job_.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_ = InstallStatus{};
        st_.job = job;
        st_.running = true;
        st_.file = fs::path(a).filename().string();
        st_.stage = "Getting ready";
        st_.opens = open_after;
    }
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread(&AppInstaller::run, this, job, a, open_after, true);
    return job;
}

InstallStatus AppInstaller::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return st_;
}

std::string AppInstaller::status_json() const {
    InstallStatus s = status();
    std::ostringstream o;
    o << "{\"job\":" << s.job << ",\"running\":" << (s.running ? "true" : "false")
      << ",\"done\":" << (s.done ? "true" : "false") << ",\"ok\":" << (s.ok ? "true" : "false")
      << ",\"percent\":" << s.percent << ",\"stage\":\"" << jesc(s.stage) << "\",\"error\":\"" << jesc(s.error)
      << "\",\"file\":\"" << jesc(s.file) << "\",\"opens\":" << (s.opens ? "true" : "false") << ",\"apps\":[";
    for (size_t i = 0; i < s.app_ids.size(); ++i) {
        o << (i ? "," : "") << "{\"id\":\"" << jesc(s.app_ids[i]) << "\",\"name\":\"" << jesc(s.app_names[i]) << "\"}";
    }
    o << "]}";
    return o.str();
}

void AppInstaller::set(int percent, const std::string& stage) {
    std::lock_guard<std::mutex> lk(mu_);
    st_.percent = percent;
    st_.stage = stage;
}

void AppInstaller::fail(const std::string& error) {
    std::lock_guard<std::mutex> lk(mu_);
    st_.running = false;
    st_.done = true;
    st_.ok = false;
    st_.error = error;
}

void AppInstaller::run(uint64_t, std::string path, bool open_after, bool builtin) {
    struct Release { std::atomic<bool>& b; ~Release() { b.store(false); } } release{busy_};
    std::error_code ec;
    if (!builtin && (path.empty() || !fs::exists(path, ec))) {
        fail("That file couldn't be found. It may have been moved.");
        return;
    }

    set(5, "Starting the macOS runtime");
    std::string err;
    const bool was_running = runtime_.status().state == RtState::Running;
    if (!runtime_.ensure_running(err)) {
        fail("The macOS runtime couldn't start: " + err);
        return;
    }
    if (!was_running || !streamer_.watching()) streamer_.kick();
    bool up = false;
    for (int i = 0; i < 120 && !up; ++i) {
        up = streamer_.guest_exec("true", nullptr, 15000) == 0;
        if (!up) std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    if (!up) {
        fail("The macOS runtime didn't respond. Try again in a minute.");
        return;
    }

    const std::string inbox = "Library/Caches/WSM/inbox";
    streamer_.guest_exec("mkdir -p ~/" + inbox + " ~/Library/Caches/WSM/icons", nullptr, 20000);
    std::string install_sh = core::resolve_guest_script("agent/wsm-install.sh");
    if (!streamer_.copy_to_guest(install_sh, "Library/Caches/WSM/wsm-install.sh")) {
        fail("The installer helper couldn't be copied into the macOS runtime.");
        return;
    }

    std::string install_cmd;
    if (builtin) {
        set(45, "Adding " + fs::path(path).stem().string());
        install_cmd = "zsh ~/Library/Caches/WSM/wsm-install.sh --builtin '" + path + "' ~/Library/Caches/WSM/icons";
    } else {
        set(20, "Copying " + fs::path(path).filename().string());
        std::string local = path, remote_name;
        std::string tmp_pack;
        if (fs::is_directory(path, ec)) {
            fs::path p(path);
            fs::create_directories(root_ + "/cache/tmp", ec);
            auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
            tmp_pack = root_ + "/cache/tmp/wsml-pack-" + std::to_string(ticks) + ".tar";
            if (run_tar_pack(tmp_pack, p.parent_path().string(), p.filename().string()) != 0) {
                fail("The app folder couldn't be packed for copying.");
                return;
            }
            local = tmp_pack;
            remote_name = safe_remote_name(p.filename().string()) + ".tar";
        } else {
            remote_name = safe_remote_name(fs::path(path).filename().string());
        }
        bool copied = streamer_.copy_to_guest(local, inbox + "/" + remote_name);
        if (!tmp_pack.empty()) fs::remove(tmp_pack, ec);
        if (!copied) {
            fail("The file couldn't be copied into the macOS runtime.");
            return;
        }

        set(45, "Installing");
        install_cmd = "zsh ~/Library/Caches/WSM/wsm-install.sh ~/" + inbox + "/" + remote_name + " ~/Library/Caches/WSM/icons; "
                      "rc=$?; rm -f ~/" + inbox + "/" + remote_name + "; exit $rc";
    }

    struct Found { std::string id, name, ver, app, png; };
    std::vector<Found> found;
    std::string last_error;
    int rc = streamer_.guest_exec(
        install_cmd,
        nullptr, 30 * 60 * 1000,
        [&](const std::string& line) {
            if (line.rfind("STAGE ", 0) == 0) set(60, line.substr(6));
            else if (line.rfind("ERROR ", 0) == 0) last_error = line.substr(6);
            else if (line.rfind("APP ", 0) == 0) {
                auto f = split(line.substr(4), '\t');
                if (f.size() >= 5 && !f[0].empty()) found.push_back({f[0], f[1], f[2], f[3], f[4]});
            }
        });
    if (rc != 0 || found.empty()) {
        std::string why = last_error.empty() ? "the installer stopped unexpectedly" : last_error;
        fail(std::string(builtin ? "Couldn't add " : "Couldn't install ") + fs::path(path).stem().string() + ": " + why + ".");
        return;
    }

    set(85, "Adding to Linux application launcher");
    std::vector<std::string> ids, names;
    for (auto& a : found) {
        std::string png = root_ + "/runtime/apps/icons/" + a.id + ".png";
        std::string ico = root_ + "/runtime/apps/icons/" + a.id + ".ico";
        fs::create_directories(root_ + "/runtime/apps/icons", ec);
        if (streamer_.copy_from_guest(a.png, png)) png_to_ico(png, ico);

        AppBundleInfo info;
        info.id = a.id;
        info.name = a.name;
        info.version = a.ver;
        info.bundle_path = a.app;
        info.executable_path = a.app;
        info.icon_path = fs::exists(png, ec) ? png : std::string();
        info.arch = BinaryArch::Universal;
        {
            std::lock_guard<std::mutex> lk(registry_mu_);
            registry_.upsert(info);
            registry_.save();
        }
        std::string desktop_out;
        create_app_start_menu_shortcut(a.name, a.id, fs::exists(png, ec) ? png : std::string(), desktop_out);
        ids.push_back(a.id);
        names.push_back(a.name);
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_.app_ids = ids;
        st_.app_names = names;
    }

    if (open_after) {
        set(95, "Opening " + names.front());
        std::string lerr;
        streamer_.launch_app(ids.front(), lerr);
    }
    std::lock_guard<std::mutex> lk(mu_);
    st_.percent = 100;
    st_.stage = names.size() == 1 ? (names.front() + (builtin ? " is ready" : " is installed"))
                                  : (std::to_string(names.size()) + " apps installed");
    st_.running = false;
    st_.done = true;
    st_.ok = true;
}

} // namespace wsm::runtime

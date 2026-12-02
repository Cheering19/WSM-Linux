#include "wsm/paths.hpp"
#include "wsm/app_registry.hpp"

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace wsm::runtime {

namespace {

uint32_t bswap32(uint32_t v) noexcept {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::string extract_plist_string(const std::string& xml, const std::string& key) {
    std::string needle = "<key>" + key + "</key>";
    auto pos = xml.find(needle);
    if (pos == std::string::npos) return {};
    auto s_open = xml.find("<string>", pos + needle.size());
    if (s_open == std::string::npos) return {};
    auto s_close = xml.find("</string>", s_open + 8);
    if (s_close == std::string::npos) return {};
    return xml.substr(s_open + 8, s_close - (s_open + 8));
}

int run_argv_timeout(const std::vector<std::string>& args, uint32_t timeout_ms) {
    if (args.empty()) return -1;
    pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int dn = ::open("/dev/null", O_RDWR);
        if (dn >= 0) {
            ::dup2(dn, STDIN_FILENO);
            ::dup2(dn, STDOUT_FILENO);
            ::dup2(dn, STDERR_FILENO);
            ::close(dn);
        }
        std::vector<char*> cargs;
        for (const auto& s : args) cargs.push_back(const_cast<char*>(s.c_str()));
        cargs.push_back(nullptr);
        ::execvp(cargs[0], cargs.data());
        ::_exit(127);
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int st = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        pid_t r = ::waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &st, 0);
    return 124;
}

} // namespace

BinaryArch inspect_macho_architecture(const std::string& file_path) {
    std::ifstream f(file_path, std::ios::binary);
    if (!f) return BinaryArch::Unknown;

    uint32_t magic = 0;
    f.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    if (!f) return BinaryArch::Unknown;

    constexpr uint32_t CPU_TYPE_X86_64 = 0x01000007u;
    constexpr uint32_t CPU_TYPE_ARM64  = 0x0100000Cu;

    if (magic == 0xFEEDFACFu) {
        uint32_t cputype = 0;
        f.read(reinterpret_cast<char*>(&cputype), sizeof(cputype));
        if (cputype == CPU_TYPE_X86_64) return BinaryArch::X86_64;
        if (cputype == CPU_TYPE_ARM64)  return BinaryArch::Arm64;
        return BinaryArch::Unknown;
    }

    if (magic == 0xCAFEBABEu || magic == 0xBEBAFECA) {
        bool swap = (magic == 0xBEBAFECA);
        uint32_t nfat = 0;
        f.read(reinterpret_cast<char*>(&nfat), sizeof(nfat));
        if (swap) nfat = bswap32(nfat);
        if (nfat > 16) return BinaryArch::Unknown;

        bool has_x64 = false;
        bool has_arm64 = false;
        for (uint32_t i = 0; i < nfat; ++i) {
            uint32_t arch_hdr[5] = {};
            f.read(reinterpret_cast<char*>(arch_hdr), sizeof(arch_hdr));
            if (!f) break;
            uint32_t cputype = swap ? bswap32(arch_hdr[0]) : arch_hdr[0];
            if (cputype == CPU_TYPE_X86_64) has_x64 = true;
            if (cputype == CPU_TYPE_ARM64)  has_arm64 = true;
        }
        if (has_x64 && has_arm64) return BinaryArch::Universal;
        if (has_x64) return BinaryArch::X86_64;
        if (has_arm64) return BinaryArch::Arm64;
    }
    return BinaryArch::Unknown;
}

std::string arch_to_string(BinaryArch a) {
    switch (a) {
        case BinaryArch::X86_64:    return "x86_64";
        case BinaryArch::Arm64:     return "arm64";
        case BinaryArch::Universal: return "universal (x86_64+arm64)";
        default:                    return "unknown";
    }
}

bool inspect_macos_app(const std::string& path, AppBundleInfo& out, std::string& err) {
    namespace fs = std::filesystem;
    if (!fs::exists(path)) {
        err = "Path does not exist: " + path;
        return false;
    }

    out = AppBundleInfo{};
    out.bundle_path = fs::weakly_canonical(path).string();

    if (fs::is_directory(path)) {
        fs::path plist = fs::path(path) / "Contents" / "Info.plist";
        if (!fs::exists(plist)) {
            err = "Not a valid .app bundle (missing Contents/Info.plist)";
            return false;
        }
        std::ifstream pf(plist, std::ios::binary);
        std::ostringstream ss;
        ss << pf.rdbuf();
        std::string xml = ss.str();

        out.id = extract_plist_string(xml, "CFBundleIdentifier");
        out.name = extract_plist_string(xml, "CFBundleDisplayName");
        if (out.name.empty()) out.name = extract_plist_string(xml, "CFBundleName");
        if (out.name.empty()) out.name = fs::path(path).stem().string();
        if (out.id.empty()) out.id = "local.wsml." + out.name;

        out.version = extract_plist_string(xml, "CFBundleShortVersionString");
        out.min_macos = extract_plist_string(xml, "LSMinimumSystemVersion");

        std::string exec_name = extract_plist_string(xml, "CFBundleExecutable");
        if (!exec_name.empty()) {
            fs::path exec_p = fs::path(path) / "Contents" / "MacOS" / exec_name;
            out.executable_path = exec_p.string();
            out.arch = inspect_macho_architecture(out.executable_path);
        }

        if (out.executable_path.empty() || out.arch == BinaryArch::Unknown) {
            std::error_code ec;
            fs::path macos_dir = fs::path(path) / "Contents" / "MacOS";
            if (fs::is_directory(macos_dir, ec)) {
                for (const auto& entry : fs::directory_iterator(macos_dir, ec)) {
                    if (!entry.is_regular_file(ec)) continue;
                    BinaryArch a = inspect_macho_architecture(entry.path().string());
                    if (a != BinaryArch::Unknown) {
                        out.executable_path = entry.path().string();
                        out.arch = a;
                        break;
                    }
                }
            }
        }

        std::string icon_name = extract_plist_string(xml, "CFBundleIconFile");
        if (!icon_name.empty()) {
            if (icon_name.find('.') == std::string::npos) icon_name += ".icns";
            fs::path icon_p = fs::path(path) / "Contents" / "Resources" / icon_name;
            if (fs::exists(icon_p)) out.icon_path = icon_p.string();
        }
        if (out.icon_path.empty()) {
            std::error_code ec;
            fs::path res_dir = fs::path(path) / "Contents" / "Resources";
            if (fs::is_directory(res_dir, ec)) {
                for (const auto& entry : fs::directory_iterator(res_dir, ec)) {
                    if (entry.is_regular_file(ec) && entry.path().extension() == ".icns") {
                        out.icon_path = entry.path().string();
                        break;
                    }
                }
            }
        }
    } else {
        out.name = fs::path(path).filename().string();
        out.id = "local.macho." + out.name;
        out.executable_path = out.bundle_path;
        out.arch = inspect_macho_architecture(out.executable_path);
        if (out.arch == BinaryArch::Unknown) {
            err = "File is not a recognized Mach-O executable or .app bundle.";
            return false;
        }
    }

    out.requires_arm64_translation = (out.arch == BinaryArch::Arm64);
    return true;
}

AppRegistry::AppRegistry(std::string storage_file) : storage_file_(std::move(storage_file)) {}

bool AppRegistry::load() {
    apps_.clear();
    std::ifstream f(storage_file_);
    if (!f) return true;
    std::string line;
    AppBundleInfo cur{};
    bool in_obj = false;
    auto extract_val = [](const std::string& l) -> std::string {
        auto colon = l.find(':');
        if (colon == std::string::npos) return {};
        auto q1 = l.find('"', colon + 1);
        if (q1 == std::string::npos) return {};
        auto q2 = l.rfind('"');
        if (q2 == std::string::npos || q2 <= q1) return {};
        return l.substr(q1 + 1, q2 - q1 - 1);
    };
    while (std::getline(f, line)) {
        if (line.find('{') != std::string::npos) { cur = AppBundleInfo{}; in_obj = true; }
        else if (line.find('}') != std::string::npos && in_obj) {
            if (!cur.id.empty()) apps_.push_back(cur);
            in_obj = false;
        } else if (in_obj) {
            if (line.find("\"id\"") != std::string::npos) cur.id = extract_val(line);
            else if (line.find("\"name\"") != std::string::npos) cur.name = extract_val(line);
            else if (line.find("\"version\"") != std::string::npos) cur.version = extract_val(line);
            else if (line.find("\"min_macos\"") != std::string::npos) cur.min_macos = extract_val(line);
            else if (line.find("\"bundle_path\"") != std::string::npos) cur.bundle_path = extract_val(line);
            else if (line.find("\"executable_path\"") != std::string::npos) cur.executable_path = extract_val(line);
            else if (line.find("\"icon_path\"") != std::string::npos) cur.icon_path = extract_val(line);
            else if (line.find("\"arch\"") != std::string::npos) {
                std::string a = extract_val(line);
                if (a == "x86_64") cur.arch = BinaryArch::X86_64;
                else if (a == "arm64") cur.arch = BinaryArch::Arm64;
                else if (a.find("universal") != std::string::npos) cur.arch = BinaryArch::Universal;
                cur.requires_arm64_translation = (cur.arch == BinaryArch::Arm64);
            }
        }
    }
    return true;
}

bool AppRegistry::save() const {
    std::filesystem::create_directories(std::filesystem::path(storage_file_).parent_path());
    std::ofstream f(storage_file_, std::ios::trunc);
    if (!f) return false;
    f << to_json();
    return true;
}

bool AppRegistry::register_app(const std::string& raw_path, AppBundleInfo& out, std::string& err) {
    namespace fs = std::filesystem;
    std::string path = raw_path;
    while (!path.empty() && (path.front() == ' ' || path.front() == '"' || path.front() == '\r' || path.front() == '\n')) path.erase(path.begin());
    while (!path.empty() && (path.back() == ' ' || path.back() == '"' || path.back() == '\r' || path.back() == '\n')) path.pop_back();

    if (!fs::exists(path)) {
        err = "File or directory does not exist: " + path;
        return false;
    }

    std::string target_path = path;

    auto run_extract = [](const std::string& archive, const fs::path& out_dir) -> int {
        std::error_code ec;
        fs::create_directories(out_dir, ec);
        int rc = run_argv_timeout({"7z", "x", "-y", "-o" + out_dir.string(), archive}, 120000);
        if (rc == 127) {
            rc = run_argv_timeout({"bsdtar", "-xf", archive, "-C", out_dir.string()}, 120000);
        }
        return rc;
    };

    auto find_best_app_bundle = [](const fs::path& root, std::string& found_path) -> bool {
        std::error_code ec;
        size_t best_depth = 9999;
        bool found = false;
        for (const auto& entry : fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_directory(ec)) continue;
            if (entry.path().extension() != ".app") continue;
            std::string s = entry.path().string();
            if (s.find("__MACOSX") != std::string::npos) continue;
            if (s.find("/Contents/Frameworks/") != std::string::npos) continue;
            if (s.find("/Contents/Library/") != std::string::npos) continue;
            if (!fs::exists(entry.path() / "Contents" / "Info.plist", ec)) continue;
            if (!fs::exists(entry.path() / "Contents" / "MacOS", ec)) continue;

            size_t depth = static_cast<size_t>(std::distance(entry.path().begin(), entry.path().end()));
            if (depth < best_depth) {
                best_depth = depth;
                found_path = s;
                found = true;
            }
        }
        return found;
    };

    auto is_nested_container = [](const fs::path& p) -> bool {
        std::string name = p.filename().string();
        std::string ext = p.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "Payload" || name == "Payload~") return true;
        if (ext == ".apfs" || ext == ".hfs" || ext == ".hfsx" || ext == ".dmg" ||
            ext == ".pkg" || ext == ".mpkg" || ext == ".xar" || ext == ".cpio" ||
            ext == ".zip" || ext == ".tar" || ext == ".gz" || ext == ".tgz" ||
            ext == ".xz" || ext == ".bz2" || ext == ".img" || ext == ".iso") {
            return true;
        }
        std::ifstream f(p, std::ios::binary);
        if (!f) return false;
        uint8_t mag[8] = {};
        f.read(reinterpret_cast<char*>(mag), sizeof(mag));
        if (f.gcount() >= 4) {
            if (std::memcmp(mag, "xar!", 4) == 0) return true;
            if (mag[0] == 0x1F && mag[1] == 0x8B) return true;
            if (mag[0] == 'P' && mag[1] == 'K' && mag[2] == 0x03 && mag[3] == 0x04) return true;
            if (std::memcmp(mag, "070701", 6) == 0 || std::memcmp(mag, "070707", 6) == 0) return true;
        }
        return false;
    };

    if (fs::is_regular_file(path)) {
        std::error_code copy_ec;
        std::string stage_apps = wsm::core::resolve_wsm_root() + "/fs/Applications";
        fs::create_directories(stage_apps, copy_ec);
        fs::copy_file(path, fs::path(stage_apps) / fs::path(path).filename(),
                      fs::copy_options::overwrite_existing, copy_ec);

        if (is_nested_container(path)) {
            std::string stem = fs::path(path).stem().string();
            fs::path extract_dir = fs::path(wsm::core::resolve_wsm_root() + "/runtime/apps/extracted") / stem;
            std::error_code ec;
            fs::remove_all(extract_dir, ec);

            int rc = run_extract(path, extract_dir);
            if (rc == 127) {
                err = "Neither 7z nor bsdtar was found on PATH.";
                return false;
            }
            if (rc >= 2 && fs::is_empty(extract_dir, ec)) {
                err = "Failed to extract archive (code " + std::to_string(rc) + ")";
                return false;
            }

            bool found_app = find_best_app_bundle(extract_dir, target_path);
            std::vector<fs::path> processed;
            for (int depth = 0; depth < 4 && !found_app; ++depth) {
                std::vector<fs::path> next_containers;
                for (const auto& entry : fs::recursive_directory_iterator(extract_dir, fs::directory_options::skip_permission_denied, ec)) {
                    if (!entry.is_regular_file(ec)) continue;
                    if (std::find(processed.begin(), processed.end(), entry.path()) != processed.end()) continue;
                    if (is_nested_container(entry.path())) {
                        next_containers.push_back(entry.path());
                    }
                }
                if (next_containers.empty()) break;

                for (size_t i = 0; i < next_containers.size() && !found_app; ++i) {
                    processed.push_back(next_containers[i]);
                    fs::path stage_dir = extract_dir / ("_stage_" + std::to_string(depth) + "_" + std::to_string(i));
                    run_extract(next_containers[i].string(), stage_dir);
                    if (find_best_app_bundle(stage_dir, target_path)) {
                        found_app = true;
                        break;
                    }
                }
            }

            if (!found_app) {
                err = "No valid macOS .app bundle found inside extracted package (staged original in ~/Linux/Shared/Applications for native installation).";
                return false;
            }
        }
    }

    if (!inspect_macos_app(target_path, out, err)) return false;
    apps_.erase(std::remove_if(apps_.begin(), apps_.end(),
                               [&](const AppBundleInfo& a) { return a.id == out.id; }),
                apps_.end());
    apps_.push_back(out);
    return save();
}

bool AppRegistry::remove_app(const std::string& id) {
    auto prev = apps_.size();
    apps_.erase(std::remove_if(apps_.begin(), apps_.end(),
                               [&](const AppBundleInfo& a) { return a.id == id; }),
                apps_.end());
    if (apps_.size() == prev) return false;
    return save();
}

void AppRegistry::upsert(const AppBundleInfo& info) {
    for (auto& a : apps_) {
        if (a.id == info.id) { a = info; return; }
    }
    apps_.push_back(info);
}

std::vector<AppBundleInfo> AppRegistry::list() const { return apps_; }

bool AppRegistry::find(const std::string& id, AppBundleInfo& out) const {
    for (const auto& a : apps_) {
        if (a.id == id) { out = a; return true; }
    }
    return false;
}

std::string AppRegistry::to_json() const {
    std::ostringstream oss;
    oss << "[\n";
    for (size_t i = 0; i < apps_.size(); ++i) {
        const auto& a = apps_[i];
        oss << "  {\n"
            << "    \"id\": \"" << json_escape(a.id) << "\",\n"
            << "    \"name\": \"" << json_escape(a.name) << "\",\n"
            << "    \"version\": \"" << json_escape(a.version) << "\",\n"
            << "    \"min_macos\": \"" << json_escape(a.min_macos) << "\",\n"
            << "    \"bundle_path\": \"" << json_escape(a.bundle_path) << "\",\n"
            << "    \"executable_path\": \"" << json_escape(a.executable_path) << "\",\n"
            << "    \"icon_path\": \"" << json_escape(a.icon_path) << "\",\n"
            << "    \"arch\": \"" << arch_to_string(a.arch) << "\",\n"
            << "    \"requires_arm64_translation\": " << (a.requires_arm64_translation ? "true" : "false") << "\n"
            << "  }" << (i + 1 < apps_.size() ? "," : "") << "\n";
    }
    oss << "]\n";
    return oss.str();
}

} // namespace wsm::runtime

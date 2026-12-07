#include "wsm/shell_integration.hpp"
#include "wsm/paths.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <vector>

namespace wsm::runtime {

namespace {

uint32_t read_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

bool extract_best_icns_png_bytes(const std::string& icns_path, std::vector<uint8_t>& best_png) {
    std::ifstream f(icns_path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (data.size() < 8 || std::memcmp(data.data(), "icns", 4) != 0) return false;

    const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    best_png.clear();
    int best_rank = -1;

    size_t pos = 8;
    while (pos + 8 <= data.size()) {
        const char* tag = reinterpret_cast<const char*>(data.data() + pos);
        uint32_t len = read_be32(data.data() + pos + 4);
        if (len < 8 || pos + len > data.size()) break;

        size_t payload_len = len - 8;
        const uint8_t* payload = data.data() + pos + 8;
        if (payload_len >= 8 && std::memcmp(payload, png_sig, 8) == 0) {
            int rank = 0;
            if (std::memcmp(tag, "ic08", 4) == 0) rank = 4;      // 256x256
            else if (std::memcmp(tag, "ic09", 4) == 0) rank = 3; // 512x512
            else if (std::memcmp(tag, "ic07", 4) == 0) rank = 2; // 128x128
            else if (std::memcmp(tag, "ic10", 4) == 0) rank = 1; // 1024x1024
            if (rank > best_rank) {
                best_rank = rank;
                best_png.assign(payload, payload + payload_len);
            }
        }
        pos += len;
    }
    return !best_png.empty();
}

constexpr std::string_view kMacAppIdPrefix = "wsml.app.";

std::filesystem::path desktop_icons_dir(const std::string& data_home) {
    return std::filesystem::path(data_home) / "icons" / "hicolor" / "256x256" / "apps";
}

std::string sanitize_desktop_val(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c != '\r' && c != '\n') out.push_back(c);
    }
    return out;
}

void run_quiet_bg(const std::vector<std::string>& args) {
    if (args.empty()) return;
    pid_t pid = ::fork();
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
        ::_exit(0);
    } else if (pid > 0) {
        int st = 0;
        ::waitpid(pid, &st, 0);
    }
}

std::string resolve_launcher_exec_prefix() {
    std::string launcher = core::env_str("WSML_DESKTOP_LAUNCHER");
    if (!launcher.empty() && ::access(launcher.c_str(), X_OK) == 0) {
        return "\"" + launcher + "\" --launch";
    }
    std::string appimage = core::env_str("APPIMAGE");
    if (!appimage.empty() && ::access(appimage.c_str(), X_OK) == 0) {
        return "\"" + appimage + "\" --launch";
    }
    std::string bin = core::resolve_internal_bin("wsmllaunch");
    return "\"" + bin + "\"";
}

} // namespace

std::string mac_app_desktop_id(const std::string& bundle_id) {
    if (bundle_id.empty()) return "wsml.app";
    std::string app_id(kMacAppIdPrefix);
    for (unsigned char c : bundle_id) {
        app_id += std::isalnum(c) || c == '.' || c == '-' || c == '_' ? static_cast<char>(c) : '_';
    }
    return app_id;
}

std::string mac_app_icon_path(const std::string& runtime_root, const std::string& bundle_id) {
    if (bundle_id.empty()) return {};
    namespace fs = std::filesystem;
    const std::string app_id = mac_app_desktop_id(bundle_id);
    const fs::path png = fs::path(runtime_root) / "runtime" / "apps" / "icons" / (app_id.substr(kMacAppIdPrefix.size()) + ".png");
    std::error_code ec;
    if (fs::is_regular_file(png, ec)) return png.string();
    const auto desktop_png = desktop_icons_dir(core::xdg_data_home()) / (app_id + ".png");
    if (fs::is_regular_file(desktop_png, ec)) return desktop_png.string();
    return {};
}

bool extract_icns_png(const std::string& icns_path, const std::string& png_out_path) {
    std::vector<uint8_t> best_png;
    if (!extract_best_icns_png_bytes(icns_path, best_png)) return false;
    std::filesystem::create_directories(std::filesystem::path(png_out_path).parent_path());
    std::ofstream out(png_out_path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(best_png.data()), static_cast<std::streamsize>(best_png.size()));
    return out.good();
}

bool convert_icns_to_ico(const std::string& icns_path, const std::string& ico_out_path) {
    std::vector<uint8_t> best_png;
    if (!extract_best_icns_png_bytes(icns_path, best_png)) return false;

    std::filesystem::create_directories(std::filesystem::path(ico_out_path).parent_path());
    std::ofstream out(ico_out_path, std::ios::binary | std::ios::trunc);
    if (!out) return false;

    uint8_t hdr[22] = {};
    hdr[2] = 1;
    hdr[4] = 1;
    hdr[6] = 0;
    hdr[7] = 0;
    hdr[10] = 1;
    hdr[12] = 32;
    uint32_t png_sz = static_cast<uint32_t>(best_png.size());
    uint32_t offset = 22;
    std::memcpy(hdr + 14, &png_sz, 4);
    std::memcpy(hdr + 18, &offset, 4);

    out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    out.write(reinterpret_cast<const char*>(best_png.data()), static_cast<std::streamsize>(best_png.size()));
    return out.good();
}

bool create_app_start_menu_shortcut(const std::string& app_name,
                                    const std::string& bundle_id,
                                    const std::string& icon_path,
                                    std::string& out_desktop_path,
                                    bool only_if_missing) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (bundle_id.empty()) return false;
    const std::string wm_class = mac_app_desktop_id(bundle_id);
    const std::string data_home = core::xdg_data_home();
    const fs::path apps_dir = fs::path(data_home) / "applications";
    const fs::path icons_dir = desktop_icons_dir(data_home);
    const fs::path desktop_file = apps_dir / (wm_class + ".desktop");
    const fs::path dest_png = icons_dir / (wm_class + ".png");
    if (only_if_missing && fs::is_regular_file(desktop_file, ec) &&
        (icon_path.empty() || fs::is_regular_file(dest_png, ec))) {
        out_desktop_path = desktop_file.string();
        return true;
    }
    fs::create_directories(apps_dir, ec);
    fs::create_directories(icons_dir, ec);

    if (!icon_path.empty() && fs::is_regular_file(icon_path, ec) &&
        !fs::equivalent(icon_path, dest_png, ec)) {
        std::ifstream f(icon_path, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        const std::string png_sig("\x89PNG\r\n\x1a\n", 8);
        size_t p = bytes.find(png_sig);
        if (p != std::string::npos) {
            std::ofstream pf(dest_png, std::ios::binary | std::ios::trunc);
            pf.write(bytes.data() + p, static_cast<std::streamsize>(bytes.size() - p));
        } else if (fs::path(icon_path).extension() == ".icns") {
            extract_icns_png(icon_path, dest_png.string());
        }
    }
    const std::string installed_icon = fs::is_regular_file(dest_png, ec) ? dest_png.string() : wm_class;

    std::ofstream df(desktop_file, std::ios::trunc);
    if (!df) return false;

    std::string clean_name = sanitize_desktop_val(app_name.empty() ? bundle_id : app_name);
    df << "[Desktop Entry]\n"
       << "Type=Application\n"
       << "Version=1.0\n"
       << "Name=" << clean_name << "\n"
       << "Comment=" << clean_name << " (macOS via WSML)\n"
       << "Exec=" << resolve_launcher_exec_prefix() << " \"" << sanitize_desktop_val(bundle_id) << "\"\n"
       << "Icon=" << installed_icon << "\n"
       << "Terminal=false\n"
       << "Categories=Utility;X-WSML;\n"
       << "StartupWMClass=" << wm_class << "\n"
       << "StartupNotify=false\n";
    df.close();
    if (!df) return false;
    ::chmod(desktop_file.c_str(), 0755);

    out_desktop_path = desktop_file.string();
    run_quiet_bg({"update-desktop-database", apps_dir.string()});
    return true;
}

void remove_app_shortcuts(const std::string& app_name_or_bundle_id) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (app_name_or_bundle_id.empty()) return;
    const std::string app_id = mac_app_desktop_id(app_name_or_bundle_id);
    const std::string data_home = core::xdg_data_home();
    const fs::path apps_dir = fs::path(data_home) / "applications";
    const fs::path icons_dir = desktop_icons_dir(data_home);

    fs::remove(apps_dir / (app_id + ".desktop"), ec);
    fs::remove(icons_dir / (app_id + ".png"), ec);

    // Also scan by Name= in case caller passed display name (e.g. "Safari")
    if (fs::is_directory(apps_dir, ec)) {
        for (const auto& entry : fs::directory_iterator(apps_dir, ec)) {
            std::string fn = entry.path().filename().string();
            if (fn.rfind("wsml.app.", 0) != 0) continue;
            std::ifstream f(entry.path());
            std::string line;
            while (std::getline(f, line)) {
                if (line == "Name=" + app_name_or_bundle_id) {
                    f.close();
                    std::string stem = entry.path().stem().string();
                    fs::remove(entry.path(), ec);
                    fs::remove(icons_dir / (stem + ".png"), ec);
                    break;
                }
            }
        }
    }
    run_quiet_bg({"update-desktop-database", apps_dir.string()});
}

bool register_linux_shell_associations(const std::string& launcher_exe_path, std::string& err) {
    namespace fs = std::filesystem;
    std::error_code ec;

    fs::path mime_pkg_dir = fs::path(core::xdg_data_home()) / "mime" / "packages";
    fs::path apps_dir = fs::path(core::xdg_data_home()) / "applications";
    fs::path icons_dir = fs::path(core::xdg_data_home()) / "icons" / "hicolor" / "256x256" / "apps";
    fs::create_directories(mime_pkg_dir, ec);
    fs::create_directories(apps_dir, ec);
    fs::create_directories(icons_dir, ec);

    // Copy WSML brand icon into hicolor theme
    std::string brand_png = core::resolve_bundle_root() + "/assets/brand/wsm-256.png";
    if (!fs::exists(brand_png, ec)) brand_png = core::resolve_ui_dir() + "/wsm.png";
    if (fs::exists(brand_png, ec)) {
        fs::copy_file(brand_png, icons_dir / "wsml.png", fs::copy_options::overwrite_existing, ec);
    }

    fs::path mime_xml = mime_pkg_dir / "wsml-macos.xml";
    std::ofstream mf(mime_xml, std::ios::trunc);
    if (!mf) {
        err = "Failed to write " + mime_xml.string();
        return false;
    }
    mf << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
       << "<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n"
       << "  <mime-type type=\"application/x-apple-diskimage\">\n"
       << "    <comment>macOS Disk Image (WSML)</comment>\n"
       << "    <glob pattern=\"*.dmg\"/>\n"
       << "  </mime-type>\n"
       << "  <mime-type type=\"application/x-apple-installer-package\">\n"
       << "    <comment>macOS Installer Package (WSML)</comment>\n"
       << "    <glob pattern=\"*.pkg\"/>\n"
       << "    <glob pattern=\"*.mpkg\"/>\n"
       << "  </mime-type>\n"
       << "</mime-info>\n";
    mf.close();

    std::string appimage = core::env_str("APPIMAGE");
    std::string install_cmd = (!appimage.empty() && ::access(appimage.c_str(), X_OK) == 0)
        ? ("\"" + appimage + "\" --install %f")
        : ("\"" + launcher_exe_path + "\" --install %f");
    std::string manager_cmd = (!appimage.empty() && ::access(appimage.c_str(), X_OK) == 0)
        ? ("\"" + appimage + "\"")
        : ("\"" + core::resolve_internal_bin("wsml-manager") + "\"");

    fs::path inst_desktop = apps_dir / "wsml-installer.desktop";
    std::ofstream idf(inst_desktop, std::ios::trunc);
    if (!idf) {
        err = "Failed to write " + inst_desktop.string();
        return false;
    }
    idf << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Name=Install macOS App (WSML)\n"
        << "Exec=" << install_cmd << "\n"
        << "Icon=" << (icons_dir / "wsml.png").string() << "\n"
        << "Terminal=false\n"
        << "NoDisplay=true\n"
        << "MimeType=application/x-apple-diskimage;application/x-apple-installer-package;\n";
    idf.close();
    ::chmod(inst_desktop.c_str(), 0755);

    fs::path desktop_file = apps_dir / "wsml-desktop.desktop";
    std::ofstream desktop(desktop_file, std::ios::trunc);
    if (!desktop) {
        err = "Failed to write " + desktop_file.string();
        return false;
    }
    const std::string desktop_bin = (!appimage.empty() && ::access(appimage.c_str(), X_OK) == 0)
        ? appimage : launcher_exe_path;
    desktop << "[Desktop Entry]\n"
            << "Type=Application\n"
            << "Name=macOS Desktop (WSML)\n"
            << "Name[it]=Desktop macOS (WSML)\n"
            << "Exec=\"" << desktop_bin << "\" --desktop --fullscreen\n"
            << "Icon=computer\n"
            << "Terminal=false\n"
            << "Categories=System;Emulator;\n"
            << "StartupWMClass=wsml-desktop\n";
    desktop.close();

    fs::path mgr_desktop = apps_dir / "wsml.desktop";
    std::ofstream mdf(mgr_desktop, std::ios::trunc);
    if (mdf) {
        mdf << "[Desktop Entry]\n"
            << "Type=Application\n"
            << "Version=1.0\n"
            << "Name=WSML\n"
            << "GenericName=Subsystem for macOS on Linux\n"
            << "Comment=Run macOS applications seamlessly on Linux & Hyprland\n"
            << "Exec=" << manager_cmd << "\n"
            << "Icon=" << (icons_dir / "wsml.png").string() << "\n"
            << "Terminal=false\n"
            << "Categories=System;Emulator;\n"
            << "StartupWMClass=wsml\n";
        mdf.close();
        ::chmod(mgr_desktop.c_str(), 0755);
    }

    run_quiet_bg({"update-mime-database", (fs::path(core::xdg_data_home()) / "mime").string()});
    run_quiet_bg({"update-desktop-database", apps_dir.string()});
    run_quiet_bg({"xdg-mime", "default", "wsml-installer.desktop",
                  "application/x-apple-diskimage", "application/x-apple-installer-package"});
    return true;
}

} // namespace wsm::runtime

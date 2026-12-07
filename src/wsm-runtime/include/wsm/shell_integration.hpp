#pragma once
#include <string>

namespace wsm::runtime {

// Extracts the highest-resolution PNG chunk from an Apple .icns file into a standalone .png file.
bool extract_icns_png(const std::string& icns_path, const std::string& png_out_path);

// Extracts the highest-resolution PNG chunk from an Apple .icns file into a PNG-in-ICO container.
bool convert_icns_to_ico(const std::string& icns_path, const std::string& ico_out_path);

// Shared by Wayland toplevels, desktop entries and their installed icons.
std::string mac_app_desktop_id(const std::string& bundle_id);
std::string mac_app_icon_path(const std::string& runtime_root, const std::string& bundle_id);

// Creates an XDG .desktop launcher entry (~/.local/share/applications/wsml.app.<bundle_id>.desktop)
// and installs its PNG icon in ~/.local/share/icons/hicolor/256x256/apps/ so the Mac app appears
// in Omarchy / Hyprland app launchers (Super+Space) with its own Wayland StartupWMClass.
bool create_app_start_menu_shortcut(const std::string& app_name,
                                    const std::string& bundle_id,
                                    const std::string& icon_path,
                                    std::string& out_desktop_path,
                                    bool only_if_missing = false);

void remove_app_shortcuts(const std::string& app_name_or_bundle_id);

// Registers XDG MIME types and .desktop handlers for .dmg, .pkg, .mpkg, plus WSML Manager entry.
bool register_linux_shell_associations(const std::string& launcher_exe_path, std::string& err);

inline bool register_windows_shell_associations(const std::string& launcher_exe_path, std::string& err) {
    return register_linux_shell_associations(launcher_exe_path, err);
}

} // namespace wsm::runtime

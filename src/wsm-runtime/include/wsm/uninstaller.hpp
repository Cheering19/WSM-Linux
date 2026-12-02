#pragma once
// Clean removal of WSML's macOS support from this Linux machine.
//
// Safety model:
//   * Only an explicit allowlist of paths WSML itself creates is ever removed. Nothing is chosen
//     by globbing the storage root, and the root directory itself is never removed unless it is
//     the default ~/.local/share/wsml and is empty afterwards.
//   * Every target is checked lexically to sit strictly inside its base directory, and no
//     component between the base and the target may be a symlink (a symlinked target itself is
//     removed as a link, never followed).
//   * In a source checkout, build outputs (reims-ctl/QEMU builds, cargo/pip/tool caches, build
//     logs) are kept, so uninstalling never breaks the developer's tree.
//   * The shared folder can hold the user's own files; it is kept unless the caller opts in.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace wsm::runtime {

struct UninstallOptions {
    bool remove_installer = true;      // the downloaded macOS installer image (~20 GB)
    bool remove_shared_folder = false; // <root>/fs, which may hold the user's own files
};

enum class UninstallKind { RootItem, DesktopFile, MimeDefaults, ConfigItem };

struct UninstallItem {
    std::string path;    // absolute
    std::string label;   // human description shown before removal
    UninstallKind kind = UninstallKind::RootItem;
    uint64_t bytes = 0;  // allocated size on disk
    bool optional = false;  // controlled by an UninstallOptions flag
    bool selected = true;   // will be removed with the given options
};

struct UninstallPlan {
    std::string root;               // WSML storage root
    bool default_root = false;      // root is $XDG_DATA_HOME/wsml
    bool source_checkout = false;   // root is a WSML source tree (build outputs are kept)
    std::vector<UninstallItem> items;
    std::vector<std::string> kept;  // things left in place, with the reason
    uint64_t total_bytes = 0;       // selected items only
    std::string error;              // non-empty: the root failed validation, nothing may run
};

struct UninstallResult {
    bool ok = false;
    std::vector<std::string> removed, failed, kept;
    uint64_t freed_bytes = 0;
};

// Resolves the user-level directories once, so tests can point everything at a sandbox.
struct UninstallEnv {
    std::string root, home, xdg_data_home, xdg_config_home, runtime_sock_dir;
    static UninstallEnv current();
};

UninstallPlan plan_uninstall(const UninstallEnv& env, const UninstallOptions& opts);

// Re-validates every selected item and removes it. The macOS runtime must already be stopped.
// progress(step_label) is called before each removal.
UninstallResult execute_uninstall(const UninstallEnv& env, const UninstallPlan& plan,
                                  const std::function<void(const std::string&)>& progress = {});

// Exposed for tests. True when `target` is strictly inside `base` (lexically) and no existing
// component strictly between them is a symlink.
bool uninstall_target_is_safe(const std::string& base, const std::string& target, std::string& why);
// Removes references to `desktop_id` from a mimeapps.list text; returns the edited text.
std::string strip_mimeapps_entries(const std::string& text, const std::string& desktop_id);
// Rejects roots that must never be treated as WSML storage (/, $HOME, top-level dirs, relative).
bool uninstall_root_is_sane(const std::string& root, const std::string& home, std::string& why);

std::string uninstall_plan_to_json(const UninstallPlan& plan);
std::string uninstall_result_to_json(const UninstallResult& r);

} // namespace wsm::runtime

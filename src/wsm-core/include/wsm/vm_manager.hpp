#pragma once
#include "wsm/paths.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace wsm::core {

enum class VmState {
    NotInstalled,
    Stopped,
    Starting,
    Booting,
    WaitingForGuest,
    Ready,
    Paused,
    Stopping,
    Crashed,
};

struct VmConfig {
    std::string name = "wsm-default";
    std::string qemu_binary = wsm::core::resolve_bundled_qemu_dir() + "/bin/qemu-system-x86_64";
    std::string ovmf_code_path = wsm::core::resolve_wsm_root() + "/runtime/reims-ctl/vms/wsm-default/OVMF_CODE.fd";
    std::string ovmf_vars_path = wsm::core::resolve_wsm_root() + "/runtime/reims-ctl/vms/wsm-default/OVMF_VARS.fd";
    std::string opencore_disk = wsm::core::resolve_wsm_root() + "/runtime/reims-ctl/vms/wsm-default/opencore.qcow2";
    std::string system_disk = wsm::core::resolve_wsm_root() + "/runtime/reims-ctl/vms/wsm-default/disk.qcow2";
    std::string reims_rom_path = wsm::core::resolve_wsm_root() + "/runtime/reims-ctl/prebuilt/ReimsGraphics.rom";
    std::string shared_dir = wsm::core::resolve_wsm_root() + "/fs";
    std::string log_dir = wsm::core::resolve_wsm_root() + "/logs";

    uint32_t vcpus = 6;
    uint32_t ram_mb = 8192;
    uint32_t display_width = 2560;
    uint32_t display_height = 1440;
    bool headless = true; // REIMS_VGPU_WINDOW=0 for rootless mode
    bool enable_reims_vgpu = true;
    bool enable_kvm = true;

    uint16_t qmp_port = 4444;
    uint16_t agent_port = 4445;
    uint16_t ssh_forward_port = 2222;
    std::string smc_osk = "ourhardworkbythesewordsguardedpleasedontsteal(c)AppleComputerInc";
};

struct VmStatus {
    VmState state = VmState::Stopped;
    uint32_t pid = 0;
    uint32_t last_exit_code = 0;
    uint64_t uptime_ms = 0;
    bool qmp_reachable = false;
    std::string last_error;
    std::string qemu_log_path;
    std::string qemu_cmdline;
};

class VmManager {
public:
    VmManager() = default;
    ~VmManager();

    VmManager(const VmManager&) = delete;
    VmManager& operator=(const VmManager&) = delete;

    std::string build_qemu_command(const VmConfig& cfg) const;

    bool start(const VmConfig& cfg, std::string& err);
    bool stop_graceful(uint32_t timeout_ms = 10000);
    bool force_terminate();
    bool save_snapshot(const std::string& tag, std::string& err);
    bool load_snapshot(const std::string& tag, std::string& err);
    bool send_qmp_command(const std::string& json_cmd, std::string& response) const;

    std::string read_qemu_log_tail(size_t max_lines = 40) const;
    VmStatus status(bool guest_agent_connected = false) const;

private:
    VmConfig config_{};
    mutable VmState state_ = VmState::Stopped;
    mutable int pid_ = 0;
    mutable uint32_t last_exit_code_ = 0;
    uint64_t start_tick_ms_ = 0;
    mutable std::string last_error_;
    std::string last_cmdline_;
    std::string qemu_log_path_;
};

} // namespace wsm::core

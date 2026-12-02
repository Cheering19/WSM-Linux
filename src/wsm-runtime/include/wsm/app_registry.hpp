#pragma once
#include "wsm/paths.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace wsm::runtime {

enum class BinaryArch {
    Unknown,
    X86_64,
    Arm64,
    Universal,
};

struct AppBundleInfo {
    std::string id;
    std::string name;
    std::string version;
    std::string min_macos;
    std::string bundle_path;
    std::string executable_path;
    std::string icon_path;
    BinaryArch arch = BinaryArch::Unknown;
    bool requires_arm64_translation = false;
};

BinaryArch inspect_macho_architecture(const std::string& file_path);
std::string arch_to_string(BinaryArch a);
bool inspect_macos_app(const std::string& path, AppBundleInfo& out, std::string& err);

class AppRegistry {
public:
    explicit AppRegistry(std::string storage_file = wsm::core::resolve_wsm_root() + "/runtime/config/apps.json");

    bool load();
    bool save() const;

    bool register_app(const std::string& path, AppBundleInfo& out, std::string& err);
    bool remove_app(const std::string& id);
    void upsert(const AppBundleInfo& info);
    std::vector<AppBundleInfo> list() const;
    bool find(const std::string& id, AppBundleInfo& out) const;
    std::string to_json() const;

private:
    std::string storage_file_;
    std::vector<AppBundleInfo> apps_;
};

} // namespace wsm::runtime

#include "vex/Module/PackageResolver.h"
#include <algorithm>
#include <filesystem>

namespace vex {
namespace fs = std::filesystem;

void PackageResolver::addRegistryPath(std::string_view path) {
    const fs::path canonical = fs::weakly_canonical(fs::path(path));
    const std::string value = canonical.string();
    if (std::find(registryPaths_.begin(), registryPaths_.end(), value) == registryPaths_.end())
        registryPaths_.push_back(value);
}

std::string PackageResolver::locatePackage(std::string_view name,
                                           std::string_view version) {
    const std::string package(name);
    const std::string requested(version);
    for (const auto& registry : registryPaths_) {
        const fs::path root(registry);
        std::vector<fs::path> candidates;
        if (!requested.empty()) {
            candidates.push_back(root / package / requested);
            candidates.push_back(root / (package + "@" + requested));
        }
        candidates.push_back(root / package);
        for (const auto& candidate : candidates) {
            std::error_code ec;
            if (fs::is_directory(candidate, ec)) return fs::weakly_canonical(candidate).string();
        }
    }
    return {};
}

std::vector<ResolvedPackage> PackageResolver::resolve(const ModuleManifest& manifest) {
    std::vector<ResolvedPackage> result;
    std::unordered_map<std::string, std::string> versions;
    for (const auto& dependency : manifest.dependencies) {
        const std::string version = dependency.version;
        const std::string root = dependency.path.empty()
            ? locatePackage(dependency.name, version) : dependency.path;
        if (root.empty()) {
            if (!dependency.optional)
                diags_.emitSimple(DiagID::SEMA_ModuleNotFound, SourceLocation::invalid(),
                    "cannot resolve package '" + dependency.name + "'" +
                    (version.empty() ? std::string{} : " version " + version));
            continue;
        }
        auto it = versions.find(dependency.name);
        if (it != versions.end() && it->second != version) {
            diags_.emitSimple(DiagID::SEMA_ModuleConflict, SourceLocation::invalid(),
                "conflicting versions requested for package '" + dependency.name + "'");
            continue;
        }
        versions[dependency.name] = version;
        result.push_back({dependency.name, version, root});
    }
    std::sort(result.begin(), result.end(), [](const ResolvedPackage& a, const ResolvedPackage& b) {
        return a.name < b.name;
    });
    return result;
}
} // namespace vex

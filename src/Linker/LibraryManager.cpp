#include "vex/Linker/LibraryManager.h"
#include <filesystem>
namespace vex {
std::string LibraryManager::resolve(std::string_view libName) const {
    namespace fs = std::filesystem;
    const std::string name(libName);
    const bool explicitPath = name.find('/') != std::string::npos ||
        name.find('\\') != std::string::npos || name.find('.') != std::string::npos;
    const std::vector<std::string> candidates = explicitPath
        ? std::vector<std::string>{name}
        : std::vector<std::string>{"lib" + name + ".a", "lib" + name + ".so",
                                   "lib" + name + ".dylib", name + ".lib",
                                   name + ".dll", "lib" + name + ".vxa",
                                   "lib" + name + ".vxd"};
    for (const auto& root : paths_) {
        for (const auto& candidate : candidates) {
            fs::path p = explicitPath ? fs::path(candidate) : fs::path(root) / candidate;
            if (fs::exists(p) && fs::is_regular_file(p))
                return fs::weakly_canonical(p).string();
        }
    }
    return {};
}
std::string LibraryManager::resolveModule(std::string_view modName) const {
    namespace fs = std::filesystem;
    std::string name(modName);
    for (const auto& root : paths_) {
        fs::path p = fs::path(root) / name;
        if (p.extension() != ".vxl") p += ".vxl";
        if (fs::exists(p) && fs::is_regular_file(p)) return fs::weakly_canonical(p).string();
    }
    return {};
}
} // namespace vex

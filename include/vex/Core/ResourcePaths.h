#pragma once

#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace vex::resources {

inline std::filesystem::path installRoot(const char* argv0, void* mainAddress) {
    const std::string executable =
        llvm::sys::fs::getMainExecutable(argv0, mainAddress);
    if (executable.empty())
        return {};

    const std::filesystem::path path =
        std::filesystem::weakly_canonical(executable);
    const std::filesystem::path directory = path.parent_path();

    // Installed layout: <prefix>/bin/<tool>. Build-tree layout: <build>/<tool>.
    return directory.filename() == "bin" ? directory.parent_path() : directory;
}

inline std::filesystem::path resolve(
    const std::filesystem::path& root,
    const char* relativePath) {
    if (const char* overrideDir = std::getenv("VEX_RESOURCE_DIR")) {
        if (*overrideDir != '\0')
            return std::filesystem::path(overrideDir) / relativePath;
    }
    return root / relativePath;
}

inline bool requireFile(const std::filesystem::path& path, const char* label) {
    if (std::filesystem::is_regular_file(path))
        return true;
    llvm::errs() << "vex: required " << label << " not found: "
                 << path.string()
                 << "\nSet VEX_RESOURCE_DIR or install the complete VEX distribution.\n";
    return false;
}

} // namespace vex::resources

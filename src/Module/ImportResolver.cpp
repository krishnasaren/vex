#include "vex/Module/ImportResolver.h"
#include <filesystem>

namespace vex {

std::filesystem::path ImportResolver::findProjectRoot(const std::filesystem::path& startDir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    auto search = [&](const fs::path& from) -> fs::path {
        for (fs::path dir = fs::weakly_canonical(from, ec); !dir.empty(); dir = dir.parent_path()) {
            if (fs::exists(dir / "vex.toml", ec) || fs::exists(dir / "vexbuild.toml", ec))
                return dir;
            if (dir == dir.parent_path()) break;
        }
        return {};
    };
    // Nearest project above the source file, else the project the compiler runs in.
    if (auto root = search(startDir); !root.empty()) return root;
    if (auto root = search(fs::current_path(ec)); !root.empty()) return root;
    return startDir;
}

void ImportResolver::addSearchPath(std::string_view path) {
    searchPaths_.emplace_back(path);
}

void ImportResolver::addStdlibPath(std::string_view path) {
    stdlibPaths_.emplace_back(path);
}

std::string ImportResolver::importPathToFilePath(std::string_view importPath) {
    std::string path(importPath);
    while (path.find("::") != std::string::npos)
        path.replace(path.find("::"), 2, "/");
    return path;
}

std::string ImportResolver::tryPath(std::string_view dir, std::string_view modPath) {
    namespace fs = std::filesystem;
    const fs::path base = fs::path(dir) / fs::path(modPath);
    for (const char* extension : {".vex", ".vxl"}) {
        const fs::path candidate = base.string() + extension;
        if (fs::exists(candidate) && fs::is_regular_file(candidate))
            return fs::weakly_canonical(candidate).string();
    }
    return {};
}

std::string ImportResolver::resolve(std::string_view importPath,
                                    std::string_view fromFile,
                                    SourceLocation loc) {
    const std::string key(importPath);
    if (const auto it = cache_.find(key); it != cache_.end()) return it->second;
    const std::string modulePath = importPathToFilePath(importPath);

    namespace fs = std::filesystem;

    auto remember = [&](std::string path) {
        cache_[key] = path;
        return path;
    };

    // `std::...` is a reserved standard-library namespace.  It is never
    // resolved relative to the importing file: first use <stdlib>/std/...,
    // then allow a project-installed package at <packages>/std/....
    const bool isStdlibImport = key == "std" ||
        key.rfind("std::", 0) == 0;
    if (isStdlibImport) {
        for (const auto& root : stdlibPaths_) {
            if (auto path = tryPath((fs::path(root) / "std").string(),
                                    key == "std" ? "" : modulePath.substr(4));
                !path.empty())
                return remember(std::move(path));
        }
        for (const auto& root : searchPaths_) {
            if (auto path = tryPath(root, modulePath); !path.empty())
                return remember(std::move(path));
        }
    } else {
        // Project-local imports are relative to the importing file first,
        // followed by the project/package search roots.
        const fs::path importer(fromFile);
        if (auto path = tryPath(importer.parent_path().string(), modulePath);
            !path.empty())
            return remember(std::move(path));

        for (const auto& root : searchPaths_) {
            if (auto path = tryPath(root, modulePath); !path.empty())
                return remember(std::move(path));
        }
        for (const auto& root : stdlibPaths_) {
            if (auto path = tryPath(root, modulePath); !path.empty())
                return remember(std::move(path));
        }
    }

    diags_.report(DiagID::SEMA_ModuleNotFound, loc,
                  "cannot resolve imported module '" + key + "'");
    return {};
}

bool ImportResolver::isCached(std::string_view importPath) const {
    return cache_.find(std::string(importPath)) != cache_.end();
}

} // namespace vex

#pragma once
// include/vex/Module/ModuleManifest.h

// vex/Module/ModuleManifest.h — Parsed vexbuild.toml project manifest
#include <string>
#include <vector>
#include <unordered_map>

namespace vex {

struct ManifestDependency {
    std::string name;
    std::string version;
    std::string path;
    bool optional = false;
};

struct ManifestBuild {
    std::string entry;
    // Explicit compilation roots. Imports are resolved from these roots, but
    // unrelated .vex files are never selected implicitly by vexb.
    std::vector<std::string> scripts;
    std::string output;
    std::string type = "executable";
    std::string target = "host";
    std::string sysroot = ".";
    std::string buildDir = "build";
    std::string optimization = "O0";
    bool debugInfo = false;
    bool strip = false;
    bool lto = false;
    bool polly = false;
    // VEX applications are standalone by default: bundle the VEX runtime,
    // CRT and system libraries into the executable. Dynamic linking remains
    // an explicit opt-in via static_executable = false.
    bool staticLink = true;
};

struct ModuleManifest {
    std::string name;
    std::string version;
    std::string description;
    std::string author;
    std::string license;
    std::string entryPoint;
    std::string edition;

    ManifestBuild build;
    bool useRuntime = true;

    std::vector<ManifestDependency> devDependencies;
    std::vector<ManifestDependency> dependencies;
    std::unordered_map<std::string, std::string> metadata;
};

} // namespace vex

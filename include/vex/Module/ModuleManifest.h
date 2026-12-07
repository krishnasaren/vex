#pragma once
// include/vex/Module/ModuleManifest.h



// vex/Module/ModuleManifest.h  — Parsed vex.toml project manifest
#include <string>
#include <vector>
#include <unordered_map>

namespace vex {

struct ManifestDependency {
    std::string name;
    std::string version;
    std::string path;   // local path override
    bool        optional = false;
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
    // Produce standalone executable files unless explicitly disabled.
    bool staticLink = true;
};

struct ModuleManifest {
    std::string name;
    std::string version;
    std::string description;
    std::string author;
    std::string license;
    std::string entryPoint;   // default: "src/main.vex"
    std::string edition;      // language edition "2024"

    ManifestBuild build;
    bool useRuntime = true;

    std::vector<ManifestDependency>         dependencies;
    std::vector<ManifestDependency>         devDependencies;
    std::unordered_map<std::string,std::string> metadata;
};
} // namespace vex

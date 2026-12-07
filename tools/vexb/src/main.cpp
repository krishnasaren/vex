#include "vex/Build/BuildDriver.h"
#include "vex/Core/ToolchainPaths.h"
#include <iostream>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace fs = std::filesystem;

static int initProject(const fs::path& root) {
    std::error_code ec;
    fs::create_directories(root / "src", ec);
    if (ec) { std::cerr << "vexb: error: " << ec.message() << '\n'; return 1; }
    const fs::path manifest = root / "vexbuild.toml";
    if (fs::exists(manifest, ec)) {
        std::cerr << "vexb: error: manifest already exists: " << manifest << '\n';
        return 1;
    }
    std::ofstream out(manifest);
    if (!out) { std::cerr << "vexb: error: cannot create " << manifest << '\n'; return 1; }
    out << "[project]\n"
       "name = \"app\"\n"
       "version = \"0.1.0\"\n\n"
       "[build]\n"
       "type = \"executable\"\n"
       "entry = \"src/main.vex\"\n"
       "scripts = [\"src/main.vex\"]\n"
       "output = \"build/bin/app\"\n"
       "build_dir = \"build\"\n";
    std::ofstream source(root / "src" / "main.vex");
    if (!source) { std::cerr << "vexb: error: cannot create src/main.vex\n"; return 1; }
    source << "fn main() {\n}\n";
    std::cout << "vexb: initialized " << root << '\n';
    return 0;
}

static int cleanProject(const fs::path& config) {
    const fs::path root = fs::absolute(config).parent_path();
    std::error_code ec;
    for (const auto& name : {"build", "dist", ".vex-cache"}) {
        const fs::path target = root / name;
        if (fs::exists(target, ec)) fs::remove_all(target, ec);
        if (ec) { std::cerr << "vexb: error: cannot clean " << target << ": " << ec.message() << '\n'; return 1; }
    }
    std::cout << "vexb: cleaned " << root << '\n';
    return 0;
}

int main(int argc, char** argv) {
    bool verbose = false;
    std::string config;
    std::string resourceDir;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            std::cout << "Usage:\n"
                         "  vexb --conf <vexbuild.toml> [--resource-dir <dir>] [--verbose]\n"
                         "  vexb build [--conf <vexbuild.toml>] [--resource-dir <dir>] [--verbose]\n"
                         "  vexb init [project-dir]\n"
                         "  vexb new <project-dir>\n"
                         "  vexb clean [--conf <vexbuild.toml>]\n";
            return 0;
        }
        if (arg == "--verbose") { verbose = true; continue; }
        if (arg == "--resource-dir" && i + 1 < argc) {
            resourceDir = argv[++i];
            continue;
        }
        if (arg.starts_with("--resource-dir=") && arg.size() > 15) {
            resourceDir = std::string(arg.substr(15));
            continue;
        }
        if (arg == "--conf" && i + 1 < argc) { config = argv[++i]; continue; }
        if (arg.starts_with("--conf=") && arg.size() > 7) {
            config = std::string(arg.substr(7));
            continue;
        }
        if (arg == "build") continue;
        if (arg == "init" || arg == "new") {
            const fs::path root = i + 1 < argc && argv[i + 1][0] != '-'
                ? fs::path(argv[++i]) : fs::current_path();
            return initProject(root);
        }
        if (arg == "clean") {
            if (config.empty()) config = "vexbuild.toml";
            return cleanProject(config);
        }
        std::cerr << "vexb: error: unknown option or command '" << arg << "'\n";
        return 2;
    }
    if (config.empty()) {
        std::cerr << "vexb: error: --conf <vexbuild.toml> is required\n";
        return 2;
    }
    if (resourceDir.empty()) {
        const fs::path executable = vex::toolchain::executablePath(argv[0]);
        resourceDir = vex::toolchain::resourceRoot(executable).string();
    } else {
        std::error_code ec;
        resourceDir = fs::weakly_canonical(fs::absolute(resourceDir), ec).string();
    }
    return vex::BuildDriver::run(config, verbose, resourceDir);
}

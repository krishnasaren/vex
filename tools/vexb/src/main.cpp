#include "vex/Build/BuildDriver.h"
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    bool verbose = false;
    std::string config;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: vexb --conf <vexbuild.toml> [--verbose]\n";
            return 0;
        }
        if (arg == "--verbose") { verbose = true; continue; }
        if (arg == "--conf" && i + 1 < argc) { config = argv[++i]; continue; }
        if (arg.starts_with("--conf=") && arg.size() > 7) {
            config = std::string(arg.substr(7));
            continue;
        }
        std::cerr << "vexb: error: only --conf <vexbuild.toml> and --verbose are supported\n";
        return 2;
    }
    if (config.empty()) {
        std::cerr << "vexb: error: --conf <vexbuild.toml> is required\n";
        return 2;
    }
    return vex::BuildDriver::run(config, verbose);
}

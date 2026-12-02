#include "vex/Linker/VexLinker.h"
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    vex::LinkerOptions options;
    options.target = "x86_64-unknown-linux-gnu";
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "-o" && i + 1 < argc) { options.outputPath = argv[++i]; continue; }
        if (arg == "--shared") { options.shared = true; continue; }
        if (arg == "--static") { options.static_ = true; continue; }
        if (arg == "-pie") { options.pie = true; continue; }
        if (arg == "-v" || arg == "--verbose") { options.verbose = true; continue; }
        if (arg.starts_with("-L") && arg.size() > 2) { options.libraryPaths.emplace_back(arg.substr(2)); continue; }
        if (arg.starts_with("-l") && arg.size() > 2) { options.libraries.emplace_back(arg.substr(2)); continue; }
        if (arg == "--target" && i + 1 < argc) { options.target = argv[++i]; continue; }
        if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: vexl objects... -o output [--shared|--static]\n";
            return 0;
        }
        if (!arg.empty() && arg.front() == '-') options.extraFlags.emplace_back(arg);
        else options.inputObjects.emplace_back(arg);
    }
    if (options.outputPath.empty() || options.inputObjects.empty()) {
        std::cerr << "vexl: error: input objects and -o output are required\n";
        return 2;
    }
    vex::NullDiagnosticConsumer consumer;
    vex::DiagnosticEngine diagnostics(consumer);
    vex::VexLinker linker(diagnostics);
    return linker.link(options) ? 0 : 1;
}

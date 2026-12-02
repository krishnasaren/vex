
// src/Driver/Options.cpp
// VEX Compiler — Command-line option parser

#include "vex/Driver/Options.h"

#include <cstdio>
#include <string>
#include <string_view>

namespace vex {
namespace {

void printHelp(const char* program) {
    std::fprintf(stdout,
        "VEX Compiler v1.0.0 (Language 4.0 | LLVM 18)\n\n"
        "Usage:\n"
        "  %s [options] <input.vex> ...\n\n"

        "General options:\n"
        "  -h, --help             Display this help\n"
        "  --version              Display compiler version\n"
        "  --verbose              Verbose compiler output\n\n"

        "Compilation:\n"
        "  -c                     Compile to object files only\n"
        "  --check                Semantic analysis only\n"
        "  --dump-ast             Print AST\n"
        "  --dump-ir              Print VEX IR and LLVM IR\n"
        "  --verify-ir            Verify generated LLVM IR\n\n"

        "Output:\n"
        "  -o <file>              Specify output file\n"
        "  --emit-vexir           Emit VEX IR\n"
        "  --emit-llvm            Emit LLVM IR\n"
        "  --emit-bc              Emit LLVM bitcode\n"
        "  -S                     Emit assembly\n"
        "  -shared                Build shared library\n\n"

        "Linking:\n"
        "  -static                Force static executable linking\n"
        "  -nostdlib              Omit the VEX runtime and platform libraries\n"
        "  --no-runtime           Omit the VEX runtime and platform libraries\n\n"

        "Optimization:\n"
        "  -O0                    No optimization\n"
        "  -O1                    Basic optimization\n"
        "  -O2                    Standard optimization\n"
        "  -O3                    Aggressive optimization\n"
        "  -Os                    Optimize for size\n"
        "  -Oz                    Aggressive size optimization\n"
        "  --lto                  Enable link-time optimization\n"
        "  --polly                Enable LLVM Polly\n\n"

        "Debugging:\n"
        "  -g                     Generate debug information\n\n"

        "Target:\n"
        "  --target <triple>      Specify target triple\n\n"

        "Include and library paths:\n"
        "  -I <dir>               Add include directory\n"
        "  -L <dir>               Add library search directory\n"
        "  -l <name>              Link library\n\n"

        "Warnings:\n"
        "  -Werror                Treat warnings as errors\n"
        "  -w                     Suppress warnings\n"
        "  --no-color             Disable colored diagnostics\n\n"

        "Diagnostics:\n"
        "  --show-timings         Display compilation timings\n\n"

        "Sanitizers:\n"
        "  --sanitize=address     AddressSanitizer\n"
        "  --sanitize=undefined   UndefinedBehaviorSanitizer\n"
        "  --sanitize=thread      ThreadSanitizer\n"
        "  --sanitize=memory      MemorySanitizer\n\n"

        "Examples:\n"
        "  %s hello.vex\n"
        "  %s hello.vex -o hello\n"
        "  %s -c hello.vex\n"
        "  %s --emit-llvm hello.vex\n"
        "  %s --check hello.vex\n"
        "  %s -O2 -g hello.vex -o hello\n"
        "  %s -Iinclude -Llib -lmylib hello.vex\n",
        program, program, program, program, program,
        program, program, program);
}

void printVersion() {
    std::fprintf(stdout,
        "vexc 1.0.0\n"
        "VEX Language 4.0\n"
        "LLVM Backend 18\n");
}

bool getValue(
    int& index,
    int argc,
    const char* const* argv,
    std::string_view option,
    std::string_view& value,
    int& exitCode
) {
    if (index + 1 >= argc || argv[index + 1][0] == '\0') {
        std::fprintf(stderr,
            "vexc: error: option '%.*s' requires an argument\n",
            static_cast<int>(option.size()), option.data());

        exitCode = 1;
        return false;
    }

    value = argv[++index];
    return true;
}

} // anonymous namespace


DriverOptions parseOptions(
    int argc,
    const char* const* argv,
    bool& shouldExit,
    int& exitCode
) {
    DriverOptions opts;

    shouldExit = false;
    exitCode = 0;

    bool positionalOnly = false;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);

        if (positionalOnly) {
            opts.inputFiles.emplace_back(arg);
            continue;
        }

        if (arg == "--") {
            positionalOnly = true;
            continue;
        }

        // ---------------------------------------------------------
        // General
        // ---------------------------------------------------------

        if (arg == "--help" || arg == "-h") {
            printHelp(argv[0]);
            shouldExit = true;
            return opts;
        }

        if (arg == "--version") {
            printVersion();
            shouldExit = true;
            return opts;
        }

        if (arg == "--verbose") {
            opts.verbose = true;
            continue;
        }

        // ---------------------------------------------------------
        // Output
        // ---------------------------------------------------------

        if (arg == "-o") {
            std::string_view value;

            if (!getValue(i, argc, argv, arg, value, exitCode)) {
                shouldExit = true;
                return opts;
            }

            opts.outputFile = std::string(value);
            continue;
        }

        if (arg.starts_with("-o") && arg.size() > 2) {
            opts.outputFile = std::string(arg.substr(2));
            continue;
        }

        // ---------------------------------------------------------
        // Optimization
        // ---------------------------------------------------------

        if (arg == "-O0") {
            opts.optLevel = 0;
            continue;
        }

        if (arg == "-O1") {
            opts.optLevel = 1;
            continue;
        }

        if (arg == "-O2") {
            opts.optLevel = 2;
            continue;
        }

        if (arg == "-O3") {
            opts.optLevel = 3;
            continue;
        }

        if (arg == "-Os") {
            opts.optLevel = 2;
            continue;
        }

        if (arg == "-Oz") {
            opts.optLevel = 2;
            continue;
        }

        // ---------------------------------------------------------
        // Debug
        // ---------------------------------------------------------

        if (arg == "-g") {
            opts.emitDebugInfo = true;
            continue;
        }

        // ---------------------------------------------------------
        // Target
        // ---------------------------------------------------------

        if (arg == "--target" || arg.starts_with("--target=")) {
            std::string_view value;

            if (arg == "--target") {
                if (!getValue(i, argc, argv, arg, value, exitCode)) {
                    shouldExit = true;
                    return opts;
                }
            } else {
                value = arg.substr(9);

                if (value.empty()) {
                    std::fprintf(stderr,
                        "vexc: error: --target requires a target triple\n");
                    exitCode = 1;
                    shouldExit = true;
                    return opts;
                }
            }

            opts.target = std::string(value);
            continue;
        }

        // ---------------------------------------------------------
        // Output modes
        // ---------------------------------------------------------

        if (arg == "--emit-llvm") {
            opts.outputKind = OutputKind::LLVMIR;
            continue;
        }

        if (arg == "--emit-bc") {
            opts.outputKind = OutputKind::LLVMBC;
            continue;
        }

        if (arg == "--emit-vexir") {
            opts.outputKind = OutputKind::VexIR;
            continue;
        }

        if (arg == "-S") {
            opts.outputKind = OutputKind::Assembly;
            continue;
        }

        if (arg == "-c") {
            opts.outputKind = OutputKind::ObjectFile;
            continue;
        }

        // ---------------------------------------------------------
        // Pipeline
        // ---------------------------------------------------------

        if (arg == "--check") {
            opts.stopAfter = PipelineStage::Sema;
            continue;
        }

        // ---------------------------------------------------------
        // Diagnostics
        // ---------------------------------------------------------

        if (arg == "--dump-ast") {
            opts.dumpAST = true;
            continue;
        }

        if (arg == "--dump-ir") {
            opts.dumpIR = true;
            continue;
        }

        if (arg == "--verify-ir") {
            opts.verifyIR = true;
            continue;
        }

        if (arg == "--no-color") {
            opts.colorDiags = false;
            continue;
        }

        if (arg == "--show-timings") {
            opts.showTimings = true;
            continue;
        }

        if (arg == "-w") {
            opts.quietDiags = true;
            continue;
        }

        if (arg == "-Werror") {
            opts.warningsAsErrors = true;
            continue;
        }

        // ---------------------------------------------------------
        // Linking
        // ---------------------------------------------------------

        if (arg == "-shared") {
            opts.outputKind = OutputKind::SharedLibrary;
            continue;
        }

        if (arg == "-static") {
            opts.staticLink = true;
            continue;
        }

        if (arg == "-nostdlib" || arg == "--no-runtime") {
            opts.useRuntime = false;
            continue;
        }

        if (arg == "--lto") {
            opts.enableLTO = true;
            continue;
        }

        if (arg == "--polly") {
            opts.enablePolly = true;
            continue;
        }

        // ---------------------------------------------------------
        // Include and library paths
        // Supports both -Ipath and -I path
        // ---------------------------------------------------------

        if (arg == "-I" || arg == "-L" || arg == "-l") {
            std::string_view value;

            if (!getValue(i, argc, argv, arg, value, exitCode)) {
                shouldExit = true;
                return opts;
            }

            if (arg == "-I")
                opts.includePaths.emplace_back(value);
            else if (arg == "-L")
                opts.libraryPaths.emplace_back(value);
            else
                opts.libraries.emplace_back(value);

            continue;
        }

        if (arg.starts_with("-I") && arg.size() > 2) {
            opts.includePaths.emplace_back(arg.substr(2));
            continue;
        }

        if (arg.starts_with("-L") && arg.size() > 2) {
            opts.libraryPaths.emplace_back(arg.substr(2));
            continue;
        }

        if (arg.starts_with("-l") && arg.size() > 2) {
            opts.libraries.emplace_back(arg.substr(2));
            continue;
        }

        // ---------------------------------------------------------
        // Sanitizers
        // ---------------------------------------------------------

        constexpr std::string_view sanitizerPrefix = "--sanitize=";

        if (arg.starts_with(sanitizerPrefix)) {
            auto sanitizer = arg.substr(sanitizerPrefix.size());

            if (sanitizer == "address")
                opts.asan = true;
            else if (sanitizer == "undefined")
                opts.ubsan = true;
            else if (sanitizer == "thread")
                opts.tsan = true;
            else if (sanitizer == "memory")
                opts.msan = true;
            else {
                std::fprintf(stderr,
                    "vexc: error: unknown sanitizer '%.*s'\n",
                    static_cast<int>(sanitizer.size()),
                    sanitizer.data());

                exitCode = 1;
                shouldExit = true;
                return opts;
            }

            continue;
        }

        // ---------------------------------------------------------
        // Input files
        // ---------------------------------------------------------

        if (!arg.empty() && arg.front() != '-') {
            opts.inputFiles.emplace_back(arg);
            continue;
        }

        // ---------------------------------------------------------
        // Unknown option
        // ---------------------------------------------------------

        std::fprintf(stderr,
            "vexc: error: unknown option '%.*s'\n",
            static_cast<int>(arg.size()), arg.data());

        exitCode = 1;
        shouldExit = true;
        return opts;
    }

    return opts;
}

} // namespace vex

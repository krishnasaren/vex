
// src/Driver/Options.cpp
// VEX Compiler — Command-line option parser

#include "vex/Driver/Options.h"
#include "vex/Core/Version.h"
#include "llvm/TargetParser/Host.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace vex {
namespace {

void printHelp(const char* program) {
    std::fprintf(stdout,
        "VEX Compiler v1.0.0 (Language 4.0 | LLVM %.*s)\n\n"
        "Usage:\n"
        "  %s [options] <input.vex> ...\n\n"

        "General options:\n"
        "  -h, --help             Display this help\n"
        "  --version              Display compiler version\n"
        "  -v, --verbose          Verbose compiler output\n"
        "  -###                   Print the planned pipeline without running it\n\n"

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
        "  -shared, --shared-lib  Build shared library\n"
        "  --static-lib           Build a static archive from object inputs\n"
        "  --link-only            Link existing objects without compiling VEX\n\n"

        "Linking:\n"
        "  -static                Force static executable linking\n"
        "  -pie / -no-pie         Enable / disable position-independent executable\n"
        "  -rdynamic              Export executable symbols to the dynamic symbol table\n"
        "  -s, --strip-all        Strip all symbols at link time\n"
        "  --sysroot <dir>        Set the target sysroot\n"
        "  -Wl,<arg>[,<arg>...]   Pass native linker arguments to in-process LLD\n"
        "  -nostdlib              Omit the VEX runtime and platform libraries\n"
        "  -nostartfiles          Omit VEX CRT/startup objects\n"
        "  -nodefaultlibs         Omit default platform libraries\n"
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
        "  -ferror-limit=<N>      Stop after N errors (0 = unlimited, default 20)\n"
        "  -D <NAME[=value]>      Define a compile-time variable (#NAME, #if)\n"
        "  -w                     Suppress warnings\n"
        "  --no-color             Disable colored diagnostics\n\n"

        "Diagnostics:\n"
        "  --show-timings         Display compilation timings\n\n"

        "Sanitizers:\n"
        "  --sanitize=address     AddressSanitizer\n"
        "  --sanitize=undefined   UndefinedBehaviorSanitizer\n"
        "  --sanitize=thread      ThreadSanitizer\n"
        "  --sanitize=memory      MemorySanitizer\n\n"

        "Inspection:\n"
        "  -dumpversion           Print the VEX language version\n"
        "  -dumpmachine           Print the selected target triple\n"
        "  -print-search-dirs     Print VEX search directories\n"
        "  -print-prog-name=NAME  Print the in-process tool name\n"
        "  -print-file-name=NAME  Print a resolved runtime/toolchain file\n\n"

        "Examples:\n"
        "  %s hello.vex\n"
        "  %s hello.vex -o hello\n"
        "  %s -c hello.vex\n"
        "  %s --emit-llvm hello.vex\n"
        "  %s --check hello.vex\n"
        "  %s -O2 -g hello.vex -o hello\n"
        "  %s -Iinclude -Llib -lmylib hello.vex\n",
        static_cast<int>(VEX_TARGET_LLVM_VERSION.size()), VEX_TARGET_LLVM_VERSION.data(),
        program, program, program, program, program,
        program, program, program);
}

void printVersion() {
    std::fprintf(stdout,
        "vexc %.*s\n"
        "VEX Language %.*s\n"
        "LLVM Backend %.*s\n",
        static_cast<int>(VEX_VERSION_STRING.size()), VEX_VERSION_STRING.data(),
        static_cast<int>(VEX_LANGUAGE_VERSION.size()), VEX_LANGUAGE_VERSION.data(),
        static_cast<int>(VEX_TARGET_LLVM_VERSION.size()), VEX_TARGET_LLVM_VERSION.data());
}

void appendWlFlags(std::string_view payload, std::vector<std::string>& out) {
    size_t start = 0;
    while (start <= payload.size()) {
        const size_t comma = payload.find(',', start);
        const size_t end = comma == std::string_view::npos ? payload.size() : comma;
        if (end > start) out.emplace_back(payload.substr(start, end - start));
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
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

        if (arg == "--verbose" || arg == "-v") {
            opts.verbose = true;
            continue;
        }

        if (arg == "-###") {
            opts.dryRun = true;
            opts.verbose = true;
            continue;
        }

        if (arg == "-dumpversion") {
            std::fprintf(stdout, "1.0.0\n");
            shouldExit = true;
            continue;
        }

        if (arg == "-dumpmachine") {
            std::fprintf(stdout, "%s\n", opts.target.empty()
                ? llvm::sys::getDefaultTargetTriple().c_str() : opts.target.c_str());
            shouldExit = true;
            continue;
        }

        if (arg == "-print-search-dirs") {
            std::fprintf(stdout, "programs: <in-process>\nlibraries: <sysroot>/lib\nmodules: ./stdlib:./packages\n");
            shouldExit = true;
            continue;
        }

        if (arg.starts_with("-print-prog-name=")) {
            std::fprintf(stdout, "<in-process:%.*s>\n",
                         static_cast<int>(arg.size() - 17), arg.data() + 17);
            shouldExit = true;
            continue;
        }

        if (arg.starts_with("-print-file-name=")) {
            std::fprintf(stdout, "<sysroot>/lib/%.*s\n",
                         static_cast<int>(arg.size() - 17), arg.data() + 17);
            shouldExit = true;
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

        if (arg == "-g0") {
            opts.emitDebugInfo = false;
            continue;
        }

        if (arg == "-g1" || arg == "-g2" || arg == "-g3" || arg == "-ggdb") {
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

        if (arg == "--sysroot" || arg.starts_with("--sysroot=")) {
            std::string_view value;
            if (arg == "--sysroot") {
                if (!getValue(i, argc, argv, arg, value, exitCode)) {
                    shouldExit = true;
                    return opts;
                }
            } else {
                value = arg.substr(10);
            }
            if (value.empty()) {
                std::fprintf(stderr, "vexc: error: --sysroot requires a directory\n");
                exitCode = 1;
                shouldExit = true;
                return opts;
            }
            opts.sysroot = std::string(value);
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

        if (arg == "-fsyntax-only") {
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

        if (arg == "-D" || (arg.size() > 2 && arg.rfind("-D", 0) == 0)) {
            std::string def;
            if (arg == "-D") {
                std::string_view value;
                if (!getValue(i, argc, argv, arg, value, exitCode)) {
                    shouldExit = true;
                    return opts;
                }
                def = std::string(value);
            } else {
                def = std::string(arg.substr(2));
            }
            opts.defines.push_back(std::move(def));
            continue;
        }

        if (arg.rfind("-ferror-limit=", 0) == 0) {
            const std::string num(arg.substr(14));
            opts.errorLimit = static_cast<uint32_t>(std::strtoul(num.c_str(), nullptr, 10));
            continue;
        }

        if (arg == "-Werror") {
            opts.warningsAsErrors = true;
            continue;
        }

        if (arg == "-Wall" || arg == "-Wextra" || arg == "-Wpedantic" ||
            arg == "-pedantic" || arg == "-pedantic-errors" ||
            arg == "-fdiagnostics-show-option") {
            // These are accepted as driver policy switches. VEX diagnostics
            // already use the compiler's structured diagnostic engine.
            continue;
        }

        if (arg == "-fdiagnostics-color=always") {
            opts.colorDiags = true;
            continue;
        }

        if (arg == "-fdiagnostics-color=never") {
            opts.colorDiags = false;
            continue;
        }

        // ---------------------------------------------------------
        // Linking
        // ---------------------------------------------------------

        if (arg == "-shared" || arg == "--shared-lib") {
            opts.outputKind = OutputKind::SharedLibrary;
            continue;
        }

        if (arg == "--static-lib") {
            opts.outputKind = OutputKind::StaticLibrary;
            continue;
        }

        if (arg == "--dynamic") {
            opts.staticLink = false;
            continue;
        }

        if (arg == "--link-only") {
            opts.linkOnly = true;
            continue;
        }

        if (arg == "-static") {
            opts.staticLink = true;
            continue;
        }

        if (arg == "-static-pie") {
            opts.staticLink = true;
            opts.pie = true;
            continue;
        }

        if (arg == "-pthread") {
            opts.libraries.emplace_back("pthread");
            continue;
        }

        if (arg == "-fPIE" || arg == "-fpie") {
            opts.pie = true;
            continue;
        }

        if (arg == "-fno-pie") {
            opts.pie = false;
            continue;
        }

        if (arg == "-fPIC" || arg == "-fpic") {
            // VEX object emission already uses LLVM's PIC relocation model.
            continue;
        }

        if (arg == "-pie") {
            opts.pie = true;
            continue;
        }

        if (arg == "-no-pie") {
            opts.pie = false;
            continue;
        }

        if (arg == "-rdynamic") {
            opts.exportDynamic = true;
            continue;
        }

        if (arg == "-s" || arg == "--strip-all") {
            opts.strip = true;
            opts.linkerFlags.emplace_back("--strip-all");
            continue;
        }

        if (arg == "-nostartfiles") {
            opts.noStartFiles = true;
            continue;
        }

        if (arg == "-nodefaultlibs") {
            opts.noDefaultLibs = true;
            continue;
        }

        if (arg == "-fuse-ld=lld") {
            opts.linker = "lld";
            continue;
        }

        if (arg.starts_with("-fuse-ld=")) {
            std::fprintf(stderr,
                "vexc: error: only -fuse-ld=lld is supported; VEX links through LLD in-process\n");
            exitCode = 1;
            shouldExit = true;
            return opts;
        }

        if (arg.starts_with("-Wl,")) {
            appendWlFlags(arg.substr(4), opts.linkerFlags);
            continue;
        }

        if (arg == "-Wl") {
            std::string_view value;
            if (!getValue(i, argc, argv, arg, value, exitCode)) {
                shouldExit = true;
                return opts;
            }
            appendWlFlags(value, opts.linkerFlags);
            continue;
        }

        if (arg == "-z") {
            std::string_view value;
            if (!getValue(i, argc, argv, arg, value, exitCode)) {
                shouldExit = true;
                return opts;
            }
            opts.linkerFlags.emplace_back("-z");
            opts.linkerFlags.emplace_back(value);
            continue;
        }

        if (arg == "--gc-sections") {
            opts.gcSections = true;
            continue;
        }

        if (arg == "--no-gc-sections") {
            opts.gcSections = false;
            continue;
        }

        if (arg == "--no-undefined") {
            opts.noUndefined = true;
            continue;
        }

        if (arg == "-rpath" || arg == "-soname" || arg == "--entry") {
            std::string_view value;
            if (!getValue(i, argc, argv, arg, value, exitCode)) {
                shouldExit = true;
                return opts;
            }
            if (arg == "-rpath") opts.rpath = std::string(value);
            else if (arg == "-soname") opts.soname = std::string(value);
            else opts.entryPoint = std::string(value);
            continue;
        }

        if (arg.starts_with("-rpath=")) {
            opts.rpath = std::string(arg.substr(7));
            continue;
        }

        if (arg.starts_with("-soname=")) {
            opts.soname = std::string(arg.substr(8));
            continue;
        }

        if (arg.starts_with("-e") && arg.size() > 2) {
            opts.entryPoint = std::string(arg.substr(2));
            continue;
        }

        if (arg == "-nostdlib") {
            opts.useRuntime = false;
            opts.noStartFiles = true;
            opts.noDefaultLibs = true;
            continue;
        }

        if (arg == "--no-runtime") {
            opts.useRuntime = false;
            continue;
        }

        if (arg == "--lto") {
            opts.enableLTO = true;
            continue;
        }

        if (arg == "-flto" || arg == "-flto=auto") {
            opts.enableLTO = true;
            continue;
        }

        if (arg == "-fno-lto") {
            opts.enableLTO = false;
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

        if (arg.starts_with("-fsanitize=")) {
            auto values = arg.substr(11);
            size_t start = 0;
            while (start <= values.size()) {
                size_t comma = values.find(',', start);
                size_t end = comma == std::string_view::npos ? values.size() : comma;
                auto one = values.substr(start, end - start);
                if (one == "address") opts.asan = true;
                else if (one == "undefined") opts.ubsan = true;
                else if (one == "thread") opts.tsan = true;
                else if (one == "memory") opts.msan = true;
                else {
                    std::fprintf(stderr, "vexc: error: unknown sanitizer '%.*s'\n",
                        static_cast<int>(one.size()), one.data());
                    exitCode = 1;
                    shouldExit = true;
                    return opts;
                }
                if (comma == std::string_view::npos) break;
                start = comma + 1;
            }
            continue;
        }

        if (arg == "-fno-sanitize=all") {
            opts.asan = opts.ubsan = opts.tsan = opts.msan = false;
            continue;
        }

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

    if (opts.dryRun) {
        std::fprintf(stdout,
            "vexc: frontend (lex/parse/sema/IR/LLVM) runs in-process\n"
            "vexc: linker: LLD in-process\n");
        for (const auto& input : opts.inputFiles)
            std::fprintf(stdout, "vexc: input: %s\n", input.c_str());
    }
    return opts;
}

} // namespace vex

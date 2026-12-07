#include <sys/types.h>
#if defined(_WIN32)
using uid_t = unsigned int;
using gid_t = unsigned int;
using nlink_t = unsigned int;
#endif
#include "vex/Linker/VexLinker.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Support/Error.h"
#include "llvm/TargetParser/Host.h"
#include <iostream>
#include <string_view>
#include <utility>
#include <vector>

static void appendWlFlags(std::string_view payload,
                          std::vector<std::string>& out) {
    size_t start = 0;
    while (start <= payload.size()) {
        const size_t comma = payload.find(',', start);
        const size_t end = comma == std::string_view::npos ? payload.size() : comma;
        if (end > start) out.emplace_back(payload.substr(start, end - start));
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
}

static int createArchive(const std::vector<std::string>& objects,
                         const std::string& output) {
    std::vector<llvm::NewArchiveMember> members;
    for (const auto& object : objects) {
        auto member = llvm::NewArchiveMember::getFile(object, true);
        if (!member) {
            std::cerr << "vexl: error: cannot read archive member " << object
                      << ": " << llvm::toString(member.takeError()) << '\n';
            return 1;
        }
        members.push_back(std::move(*member));
    }
    auto error = llvm::writeArchive(
    output, members,
    llvm::SymtabWritingMode::NormalSymtab,
    llvm::object::Archive::K_GNU,
    /*Deterministic=*/true,
    /*Thin=*/false);
    if (error) {
        std::cerr << "vexl: error: cannot create static archive " << output
                  << ": " << llvm::toString(std::move(error)) << '\n';
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    vex::LinkerOptions options;
    options.target = llvm::sys::getDefaultTargetTriple();
    bool archiveMode = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "-o" && i + 1 < argc) { options.outputPath = argv[++i]; continue; }
        if (arg.starts_with("-o") && arg.size() > 2) { options.outputPath = std::string(arg.substr(2)); continue; }
        if (arg == "--shared") { options.shared = true; continue; }
        if (arg == "--static") { options.static_ = true; continue; }
        if (arg == "--archive" || arg == "--static-lib") {
            archiveMode = true;
            continue;
        }
        if (arg == "-pie") { options.pie = true; continue; }
        if (arg == "-no-pie") { options.pie = false; continue; }
        if (arg == "-v" || arg == "--verbose") { options.verbose = true; continue; }
        if (arg == "--version") { std::cout << "vexl 1.0.0 (LLD in-process)\n"; return 0; }
        if ((arg == "-L" || arg == "-l") && i + 1 < argc) {
            if (arg == "-L") options.libraryPaths.emplace_back(argv[++i]);
            else options.libraries.emplace_back(argv[++i]);
            continue;
        }
        if (arg.starts_with("-L") && arg.size() > 2) { options.libraryPaths.emplace_back(arg.substr(2)); continue; }
        if (arg.starts_with("-l") && arg.size() > 2) { options.libraries.emplace_back(arg.substr(2)); continue; }
        if (arg == "--target" && i + 1 < argc) { options.target = argv[++i]; continue; }
        if (arg.starts_with("--target=")) { options.target = std::string(arg.substr(9)); continue; }
        if (arg == "--sysroot" && i + 1 < argc) { options.sysroot = argv[++i]; continue; }
        if (arg.starts_with("--sysroot=")) { options.sysroot = std::string(arg.substr(10)); continue; }
        if (arg == "-rpath" && i + 1 < argc) { options.rpath = argv[++i]; continue; }
        if (arg.starts_with("-rpath=")) { options.rpath = std::string(arg.substr(7)); continue; }
        if (arg == "-soname" && i + 1 < argc) { options.soname = argv[++i]; continue; }
        if (arg.starts_with("-soname=")) { options.soname = std::string(arg.substr(8)); continue; }
        if (arg == "-e" && i + 1 < argc) { options.entryPoint = argv[++i]; continue; }
        if (arg.starts_with("-e") && arg.size() > 2) { options.entryPoint = std::string(arg.substr(2)); continue; }
        if (arg.starts_with("-Wl,")) { appendWlFlags(arg.substr(4), options.extraFlags); continue; }
        if (arg == "-z" && i + 1 < argc) {
            options.extraFlags.emplace_back("-z");
            options.extraFlags.emplace_back(argv[++i]);
            continue;
        }
        if (arg == "--gc-sections" || arg == "--no-gc-sections" ||
            arg == "--no-undefined" || arg == "--export-dynamic" ||
            arg == "--start-group" || arg == "--end-group" ||
            arg == "--whole-archive" || arg == "--no-whole-archive" ||
            arg == "--as-needed" || arg == "--no-as-needed" ||
            arg == "--build-id" || arg == "--strip-all") {
            options.extraFlags.emplace_back(arg);
            continue;
        }
        if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: vexl [options] objects... -o output\n"
                         "       vexl --archive objects... -o libname.a\n\n"
                         "Options: --shared --static --archive --static-lib\n"
                         "         --target=<triple> --sysroot=<dir> -L<dir> -l<name>\n"
                         "         -pie -no-pie -rpath <path> -soname <name> -e <symbol>\n"
                         "         -Wl,<arg>,... --gc-sections --no-undefined --start-group\n";
            return 0;
        }
        if (!arg.empty() && arg.front() == '-') options.extraFlags.emplace_back(arg);
        else options.inputObjects.emplace_back(arg);
    }
    if (options.outputPath.empty() || options.inputObjects.empty()) {
        std::cerr << "vexl: error: input objects and -o output are required\n";
        return 2;
    }
    if (archiveMode)
        return createArchive(options.inputObjects, options.outputPath);
    vex::NullDiagnosticConsumer consumer;
    vex::DiagnosticEngine diagnostics(consumer);
    vex::VexLinker linker(diagnostics);
    return linker.link(options) ? 0 : 1;
}

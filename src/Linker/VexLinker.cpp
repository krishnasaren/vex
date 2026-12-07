
#include "vex/Linker/VexLinker.h"

#include "lld/Common/Driver.h"
#include "llvm/Support/raw_ostream.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(VEX_LLD_HAS_ELF)
LLD_HAS_DRIVER(elf);
#endif
#if defined(VEX_LLD_HAS_COFF)
LLD_HAS_DRIVER(coff);
#endif
#if defined(VEX_LLD_HAS_MACHO)
LLD_HAS_DRIVER(macho);
#endif
#if defined(VEX_LLD_HAS_MINGW)
LLD_HAS_DRIVER(mingw);
#endif
#if defined(VEX_LLD_HAS_WASM)
LLD_HAS_DRIVER(wasm);
#endif

namespace vex {
namespace {

bool contains(std::string_view value, std::string_view part) {
    return value.find(part) != std::string_view::npos;
}

} // namespace

std::string VexLinker::flavorForTriple(std::string_view triple) {
    // Match the more specific Windows ABI before generic Windows.
    if (contains(triple, "windows-msvc") ||
        contains(triple, "pc-windows-msvc") ||
        contains(triple, "msvc")) {
        return "coff";
    }

    if (contains(triple, "mingw") ||
        contains(triple, "windows-gnu")) {
        return "mingw";
    }

    if (contains(triple, "darwin") ||
        contains(triple, "apple")) {
        return "darwin";
    }

    if (contains(triple, "wasm")) {
        return "wasm";
    }

    if (contains(triple, "linux") ||
        contains(triple, "freebsd") ||
        contains(triple, "netbsd") ||
        contains(triple, "openbsd") ||
        contains(triple, "dragonfly")) {
        return "elf";
    }

    // Do not silently route an unknown platform to ELF.
    return {};
}

std::vector<std::string>
VexLinker::buildArgs(const LinkerOptions& opts) {
    std::vector<std::string> args;
    args.emplace_back("vexl");

    args.emplace_back("-o");
    args.emplace_back(opts.outputPath);

    if (opts.shared)
        args.emplace_back("--shared");

    if (opts.static_)
        args.emplace_back("--static");

    if (!opts.sysroot.empty())
        args.emplace_back("--sysroot=" + opts.sysroot);

    if (opts.pie)
        args.emplace_back("-pie");

    if (opts.lto)
        args.emplace_back("--lto-O2");

    if (!opts.soname.empty()) {
        args.emplace_back("-soname");
        args.emplace_back(opts.soname);
    }

    if (!opts.rpath.empty()) {
        args.emplace_back("-rpath");
        args.emplace_back(opts.rpath);
    }

    if (!opts.entryPoint.empty()) {
        args.emplace_back("-e");
        args.emplace_back(opts.entryPoint);
    }

    for (const auto& path : opts.libraryPaths)
        args.emplace_back("-L" + path);

    if (!opts.startupObjects.empty()) {
        for (const auto& startup : opts.startupObjects)
            args.emplace_back(startup);
    }

    for (const auto& object : opts.inputObjects)
        args.emplace_back(object);

    for (const auto& library : opts.libraries)
        args.emplace_back("-l" + library);

    args.insert(args.end(),
                opts.extraFlags.begin(),
                opts.extraFlags.end());

    return args;
}

bool VexLinker::link(const LinkerOptions& opts) {
    if (opts.outputPath.empty()) {
        llvm::errs() << "vexl: error: output path is empty\n";
        return false;
    }

    if (opts.inputObjects.empty()) {
        llvm::errs() << "vexl: error: no input objects were provided\n";
        return false;
    }

    if (opts.shared && opts.static_) {
        llvm::errs()
            << "vexl: error: shared and static output modes conflict\n";
        return false;
    }

    std::string flavor =
        opts.flavor.empty() ? flavorForTriple(opts.target) : opts.flavor;
    if (flavor == "lld-elf") flavor = "elf";
    else if (flavor == "lld-coff") flavor = "coff";
    else if (flavor == "lld-mingw") flavor = "mingw";
    else if (flavor == "lld-macho") flavor = "darwin";
    else if (flavor == "lld-wasm") flavor = "wasm";

    if (flavor.empty()) {
        llvm::errs()
            << "vexl: error: unsupported or unrecognized target triple: "
            << opts.target << '\n';
        return false;
    }

    std::vector<lld::DriverDef> drivers;
#if defined(VEX_LLD_HAS_ELF)
    drivers.push_back({lld::Gnu, &lld::elf::link});
#endif
#if defined(VEX_LLD_HAS_MINGW)
    drivers.push_back({lld::MinGW, &lld::mingw::link});
#endif
#if defined(VEX_LLD_HAS_MACHO)
    drivers.push_back({lld::Darwin, &lld::macho::link});
#endif
#if defined(VEX_LLD_HAS_WASM)
    drivers.push_back({lld::Wasm, &lld::wasm::link});
#endif
#if defined(VEX_LLD_HAS_COFF)
    drivers.push_back({lld::WinLink, &lld::coff::link});
#endif

    const char* programName = nullptr;
    bool backendAvailable = false;

    if (flavor == "elf") {
        programName = "ld.lld";
#if defined(VEX_LLD_HAS_ELF)
        backendAvailable = true;
#endif
    } else if (flavor == "mingw") {
        programName = "ld.lld";
#if defined(VEX_LLD_HAS_MINGW)
        backendAvailable = true;
#endif
    } else if (flavor == "coff") {
        programName = "lld-link";
#if defined(VEX_LLD_HAS_COFF)
        backendAvailable = true;
#endif
    } else if (flavor == "darwin") {
        programName = "ld64.lld";
#if defined(VEX_LLD_HAS_MACHO)
        backendAvailable = true;
#endif
    } else if (flavor == "wasm") {
        programName = "wasm-ld";
#if defined(VEX_LLD_HAS_WASM)
        backendAvailable = true;
#endif
    } else {
        llvm::errs()
            << "vexl: error: unsupported LLD flavor: "
            << flavor << '\n';
        return false;
    }

    if (!backendAvailable) {
        llvm::errs()
            << "vexl: error: this VEX build does not include the LLD backend for '"
            << flavor << "'; rebuild with the matching LLD component library\n";
        return false;
    }

    std::vector<std::string> strings = buildArgs(opts);
    strings.front() = programName;

    std::vector<const char*> args;
    args.reserve(strings.size());

    for (const auto& argument : strings)
        args.push_back(argument.c_str());

    // MinGW has a distinct driver entry point even though its executable
    // name is ld.lld. Dispatch directly so it cannot be mistaken for ELF.
    if (flavor == "mingw") {
#if defined(VEX_LLD_HAS_MINGW)
        const bool success = lld::mingw::link(
            args, llvm::outs(), llvm::errs(),
            /*exitEarly=*/false, /*disableOutput=*/false);
        if (opts.verbose)
            llvm::errs() << "vexl: selected LLD flavor: mingw\n";
        return success;
#else
        return false;
#endif
    }

    const lld::Result result =
        lld::lldMain(args, llvm::outs(), llvm::errs(), drivers);

    if (opts.verbose) {
        llvm::errs()
            << "vexl: selected LLD flavor: " << flavor
            << ", return code: " << result.retCode << '\n';
    }

    return result.retCode == 0;
}

} // namespace vex

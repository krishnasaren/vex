
#include "vex/Linker/VexLinker.h"

#include "lld/Common/Driver.h"
#include "llvm/Support/raw_ostream.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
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
        contains(triple, "openbsd")) {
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

    // A dynamically linked ELF executable must name its runtime loader.
    // Unlike clang, vexl calls LLD directly, so the compiler-driver default
    // is not inferred for us. Static executables deliberately have no PT_INTERP.
    if (!opts.shared && !opts.static_ && flavorForTriple(opts.target) == "elf" &&
        contains(opts.target, "linux")) {
        bool interpreterSupplied = false;
        for (const auto& flag : opts.extraFlags) {
            if (flag == "--dynamic-linker" ||
                flag.rfind("--dynamic-linker=", 0) == 0 ||
                flag == "-dynamic-linker") {
                interpreterSupplied = true;
                break;
            }
        }
        if (!interpreterSupplied) {
            const std::string arch = opts.target.substr(0, opts.target.find('-'));
            const bool musl = contains(opts.target, "musl");
            std::string interpreter;
            if (musl) {
                if (arch == "x86_64") interpreter = "/lib/ld-musl-x86_64.so.1";
                else if (arch == "aarch64") interpreter = "/lib/ld-musl-aarch64.so.1";
                else if (arch == "riscv64") interpreter = "/lib/ld-musl-riscv64.so.1";
                else if (arch == "arm" || arch == "armv7") interpreter = "/lib/ld-musl-armhf.so.1";
            } else {
                if (arch == "x86_64") interpreter = "/lib64/ld-linux-x86-64.so.2";
                else if (arch == "aarch64") interpreter = "/lib/ld-linux-aarch64.so.1";
                else if (arch == "i386" || arch == "i686") interpreter = "/lib/ld-linux.so.2";
                else if (arch == "riscv64") interpreter = "/lib/ld-linux-riscv64-lp64d.so.1";
                else if (arch == "arm" || arch == "armv7") interpreter = "/lib/ld-linux-armhf.so.3";
            }
            if (interpreter.empty()) {
                llvm::errs() << "vexl: error: no default dynamic loader is known for target "
                             << opts.target << "; pass --dynamic-linker explicitly or use static linking\n";
                return {};
            }
            args.emplace_back("--dynamic-linker=" + interpreter);
        }
    }

    if (opts.pie)
        args.emplace_back("-pie");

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

    // LLD's GNU driver does not reliably infer Debian/Ubuntu multiarch
    // library directories when called through lldMain (unlike a compiler
    // driver). Add the target's sysroot library directories explicitly so
    // ordinary system libraries such as libc, libm and libdl resolve.
    for (const auto& path : opts.libraryPaths)
        args.emplace_back("-L" + path);

    if (flavorForTriple(opts.target) == "elf") {
        namespace fs = std::filesystem;
        const fs::path root = opts.sysroot.empty() ? fs::path("/") : fs::path(opts.sysroot);
        const std::string arch = opts.target.substr(0, opts.target.find('-'));
        const std::string multiarch = arch + "-linux-gnu";
        const std::vector<fs::path> defaults = {
            root / "lib" / multiarch,
            root / "usr" / "lib" / multiarch,
            root / "lib64",
            root / "usr" / "lib64",
            root / "lib",
            root / "usr" / "lib"
        };
        for (const auto& directory : defaults) {
            std::error_code ec;
            if (fs::is_directory(directory, ec))
                args.emplace_back("-L" + directory.string());
        }
    }

    const std::string selectedFlavor =
        opts.flavor.empty() ? flavorForTriple(opts.target) : opts.flavor;
    if (opts.useVexRuntime && selectedFlavor == "elf") {
        // Weak CRT references do not pull members from a static archive.
        // Force the runtime initialization object into the final executable.
        args.emplace_back("-u");
        args.emplace_back("vex_rt_init");
    }

    if (!opts.startupObjects.empty()) {
        const std::string flavor =
            opts.flavor.empty() ? flavorForTriple(opts.target) : opts.flavor;
        // Startup is supplied as an archive. The ELF entry symbol is not an
        // ordinary undefined reference, so explicitly force its extraction.
        if (flavor == "elf") {
            args.emplace_back("-u");
            args.emplace_back("_start");
        }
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

    if (opts.lto) {
        llvm::errs() << "vexl: error: LTO is not available until VEX emits LTO-capable bitcode objects\n";
        return false;
    }

    if (opts.shared && opts.static_) {
        llvm::errs()
            << "vexl: error: shared and static output modes conflict\n";
        return false;
    }

    if (opts.static_) {
        for (const auto& flag : opts.extraFlags) {
            if (flag == "-Bdynamic" || flag == "--dynamic" || flag == "-dynamic") {
                llvm::errs() << "vexl: error: dynamic linker mode conflicts with static executable mode\n";
                return false;
            }
        }
    }

    const std::string flavor =
        opts.flavor.empty() ? flavorForTriple(opts.target) : opts.flavor;

    if (flavor.empty()) {
        llvm::errs()
            << "vexl: error: unsupported or unrecognized target triple: "
            << opts.target << '\n';
        return false;
    }

    // The current VEX argument translator and packaged CRT/sysroot contract
    // are ELF/Linux-specific. A linked LLD driver alone does not make another
    // platform's ABI or startup-file handling production-ready.
    if (flavor != "elf") {
        llvm::errs() << "vexl: error: target flavor '" << flavor
                     << "' is not enabled by this VEX release; ELF/Linux is supported\n";
        return false;
    }

    lld::DriverDef drivers[] = {
#if defined(VEX_LLD_HAS_ELF)
        {lld::Gnu, &lld::elf::link},
#endif
#if defined(VEX_LLD_HAS_MINGW)
        {lld::MinGW, &lld::mingw::link},
#endif
#if defined(VEX_LLD_HAS_MACHO)
        {lld::Darwin, &lld::macho::link},
#endif
#if defined(VEX_LLD_HAS_WASM)
        {lld::Wasm, &lld::wasm::link},
#endif
#if defined(VEX_LLD_HAS_COFF)
        {lld::WinLink, &lld::coff::link},
#endif
    };

    const char* programName = nullptr;

    if (flavor == "elf") {
#if defined(VEX_LLD_HAS_ELF)
        programName = "ld.lld";
#else
        programName = nullptr;
#endif
    } else if (flavor == "mingw") {
#if defined(VEX_LLD_HAS_MINGW)
        programName = "ld.lld";
#endif
    } else if (flavor == "coff") {
#if defined(VEX_LLD_HAS_COFF)
        programName = "lld-link";
#endif
    } else if (flavor == "darwin") {
#if defined(VEX_LLD_HAS_MACHO)
        programName = "ld64.lld";
#endif
    } else if (flavor == "wasm") {
#if defined(VEX_LLD_HAS_WASM)
        programName = "wasm-ld";
#endif
    } else {
        llvm::errs()
            << "vexl: error: unsupported LLD flavor: "
            << flavor << '\n';
        return false;
    }

    if (!programName) {
        llvm::errs() << "vexl: error: LLD backend '" << flavor
                     << "' is not included in this VEX build\n";
        return false;
    }

    std::vector<std::string> strings = buildArgs(opts);
    if (strings.empty()) {
        llvm::errs() << "vexl: error: failed to construct linker arguments\n";
        return false;
    }
    strings.front() = programName;
    if (opts.verbose) {
    llvm::errs() << "vexl: final LLD arguments:\n";
    for (size_t i = 0; i < strings.size(); ++i) {
        llvm::errs() << "  [" << i << "] " << strings[i] << '\n';
        }
    }

    std::vector<const char*> args;
    args.reserve(strings.size());

    for (const auto& argument : strings)
        args.push_back(argument.c_str());

    const lld::Result result =
        lld::lldMain(args, llvm::outs(), llvm::errs(), drivers);

    if (opts.verbose) {
        llvm::errs()
            << "vexl: selected LLD flavor: " << flavor
            << ", return code: " << result.retCode << '\n';
    }

    if (!result.canRunAgain) {
        llvm::errs()
            << "vexl: fatal: LLD reported that its internal state is unsafe for another link operation\n";
        return false;
    }

    return result.retCode == 0;
}

} // namespace vex

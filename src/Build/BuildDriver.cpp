#include "vex/Build/BuildDriver.h"

#include "vex/Core/VexContext.h"
#include "vex/Core/DiagnosticConsumer.h"
#include "vex/Driver/Driver.h"
#include "vex/Linker/VexLinker.h"
#include "vex/Module/TomlParser.h"
#include "vex/Core/ResourcePaths.h"

#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Support/Error.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <iterator>
#include <utility>

namespace vex {
namespace fs = std::filesystem;

static bool readFile(const fs::path& path, std::string& contents) {
    std::ifstream file(path);
    if (!file)
        return false;

    contents.assign(
        std::istreambuf_iterator<char>(file),
        std::istreambuf_iterator<char>()
    );

    return true;
}

static bool writeStaticArchive(const fs::path& output,
                               const std::vector<std::string>& objects) {
    std::vector<llvm::NewArchiveMember> members;
    members.reserve(objects.size());

    for (const auto& object : objects) {
        auto member = llvm::NewArchiveMember::getFile(object, true);
        if (!member) {
            std::cerr << "vexb: cannot read archive member " << object
                      << ": " << llvm::toString(member.takeError()) << '\n';
            return false;
        }
        members.push_back(std::move(*member));
    }

    auto error = llvm::writeArchive(
        output.string(), members,
        llvm::SymtabWritingMode::NormalSymtab,
        llvm::object::Archive::K_GNU,
        /*Deterministic=*/true,
        /*Thin=*/false);
    if (error) {
        std::cerr << "vexb: cannot create static archive " << output
                  << ": " << llvm::toString(std::move(error)) << '\n';
        return false;
    }
    return true;
}

int BuildDriver::run(const std::string& manifestPath, bool verbose,
                      const std::string& resourceRootString) {
    const fs::path resourceRoot(resourceRootString);
    const fs::path manifestFile = fs::absolute(manifestPath);
    const fs::path projectRoot = manifestFile.parent_path();

    // 1. Read manifest.
    std::string source;

    if (!readFile(manifestFile, source)) {
        std::cerr << "vexb: cannot open manifest: "
                  << manifestFile << '\n';
        return 1;
    }

    // 2. Parse TOML.
    auto parsed = TomlParser::parse(source, manifestFile.string());

    if (!parsed) {
        std::cerr << "vexb: manifest error: "
                  << parsed.error().message << '\n';
        return 1;
    }

    ModuleManifest manifest = parsed.take();

    // 3. Resolve build paths.
    const fs::path buildDir =
        projectRoot / manifest.build.buildDir;

    const fs::path objectDir = buildDir / "obj";

    const fs::path outputPath =
        projectRoot / manifest.build.output;

    std::error_code ec;

    fs::create_directories(objectDir, ec);

    if (ec) {
        std::cerr << "vexb: cannot create build directory: "
                  << ec.message() << '\n';
        return 1;
    }

    if (!outputPath.parent_path().empty())
        fs::create_directories(outputPath.parent_path(), ec);

    if (ec) {
        std::cerr << "vexb: cannot create output directory: "
                  << ec.message() << '\n';
        return 1;
    }

    // 4. Validate build type and select source files.
    const bool isStaticLibrary = manifest.build.type == "static";
    const bool isSharedLibrary = manifest.build.type == "shared";
    const bool isExecutable = manifest.build.type == "executable";
    if (!isStaticLibrary && !isSharedLibrary && !isExecutable) {
        std::cerr << "vexb: unsupported build type: "
                  << manifest.build.type << '\n';
        return 1;
    }
    if (!isExecutable && manifest.build.scripts.empty()) {
        std::cerr << "vexb: library builds require one or more build.scripts entries\n";
        return 1;
    }
    if (isSharedLibrary && manifest.useRuntime) {
        std::cerr << "vexb: shared libraries must set [runtime] use_runtime = false; "
                     "link the VEX runtime once from the final executable\n";
        return 1;
    }
    if (manifest.build.lto) {
        std::cerr << "vexb: LTO is not available until VEX emits LTO-capable bitcode objects\n";
        return 1;
    }
    if (!isExecutable && manifest.build.staticLink) {
        std::cerr << "vexb: static_executable is valid only for executable output\n";
        return 1;
    }

    std::vector<std::string> sources;
    if (!manifest.build.scripts.empty()) {
        for (const auto& script : manifest.build.scripts)
            sources.push_back((projectRoot / script).string());
    } else if (!manifest.build.entry.empty()) {
        sources.push_back((projectRoot / manifest.build.entry).string());
    } else {
        std::cerr << "vexb: no source files configured\n";
        return 1;
    }

    for (const auto& file : sources) {
        if (!fs::is_regular_file(file)) {
            std::cerr << "vexb: source file not found: "
                      << file << '\n';
            return 1;
        }
    }

    // 5. Configure compiler.
    SourceManager diagnosticSources;
    TextDiagnosticConsumer consumer(diagnosticSources, true);

    const std::string hostTriple = llvm::sys::getDefaultTargetTriple();
    const std::string requestedTriple =
        manifest.build.target.empty() || manifest.build.target == "host"
            ? hostTriple : manifest.build.target;
    const std::string targetTriple = llvm::Triple::normalize(requestedTriple);
    const llvm::Triple targetInfo(targetTriple);
    const llvm::Triple hostInfo(llvm::Triple::normalize(hostTriple));

    // This distribution currently ships a host-matched VEX CRT/runtime and
    // Compiler-RT archive. Vendor spelling may differ, but architecture, OS,
    // and ABI environment must match before any object or runtime is linked.
    if (!isStaticLibrary &&
        (targetInfo.getArch() != hostInfo.getArch() ||
         targetInfo.getOS() != hostInfo.getOS() ||
         targetInfo.getEnvironment() != hostInfo.getEnvironment())) {
        std::cerr << "vexb: target '" << targetTriple
                  << "' is not provisioned by this installation; host target is '"
                  << hostTriple << "'. Install matching sysroot, CRT, VEX runtime, "
                     "and Compiler-RT before cross-linking.\n";
        return 1;
    }

    CompilerOptions compilerOptions;
    compilerOptions.targetTriple = targetTriple;
    compilerOptions.outputKind =
        CompilerOptions::OutputKind::ObjectFile;

    compilerOptions.projectRoot = projectRoot.string();
    compilerOptions.stdlibPath = (resourceRoot / "std").string();
    compilerOptions.enablePolly = manifest.build.polly;

    compilerOptions.emitDebugInfo = manifest.build.debugInfo;

    if (manifest.build.optimization == "O1")
        compilerOptions.optLevel = CompilerOptions::OptLevel::O1;
    else if (manifest.build.optimization == "O2")
        compilerOptions.optLevel = CompilerOptions::OptLevel::O2;
    else if (manifest.build.optimization == "O3")
        compilerOptions.optLevel = CompilerOptions::OptLevel::O3;
    else if (manifest.build.optimization == "Os")
        compilerOptions.optLevel = CompilerOptions::OptLevel::Os;

    VexContext context(consumer, compilerOptions);
    consumer.setSrcMgr(context.srcMgr());

    Driver compiler(context);

    // 6. Compile each source into a separate object file.
    std::vector<std::string> objectFiles;

    for (size_t i = 0; i < sources.size(); ++i) {
        const fs::path sourcePath(sources[i]);

        const fs::path objectBase =
            objectDir / (sourcePath.stem().string() +
                         "_" + std::to_string(i));

        context.opts().outputPath = objectBase.string();

        if (verbose) {
            std::cout << "Compiling " << sources[i] << '\n';
        }

        if (!compiler.compileFile(sources[i]) ||
            context.hasErrors()) {
            std::cerr << "vexb: compilation failed: "
                      << sources[i] << '\n';
            return 1;
        }

        objectFiles.push_back(objectBase.string() + ".o");
    }

    // Static libraries are deterministic archives of compiled object files.
    if (isStaticLibrary) {
        if (!writeStaticArchive(outputPath, objectFiles)) return 1;
        std::cout << "vexb: archive created: " << outputPath << '\n';
        return 0;
    }

    // 7. Configure the existing in-process linker.
    LinkerOptions linkerOptions;
    linkerOptions.outputPath = outputPath.string();
    linkerOptions.target = targetTriple;
    linkerOptions.shared = isSharedLibrary;
    linkerOptions.static_ = isExecutable && manifest.build.staticLink;

    linkerOptions.sysroot = manifest.build.sysroot == "."
        ? "" : (projectRoot / manifest.build.sysroot).lexically_normal().string();
    if (!linkerOptions.sysroot.empty() && !fs::is_directory(linkerOptions.sysroot)) {
        std::cerr << "vexb: sysroot directory not found: "
                  << linkerOptions.sysroot << '\n';
        return 1;
    }

    linkerOptions.inputObjects = objectFiles;
    linkerOptions.lto = false;
    linkerOptions.verbose = verbose;
    linkerOptions.libraries = {"c", "m", "pthread", "dl"};
    if (manifest.build.strip)
        linkerOptions.extraFlags.emplace_back("--strip-all");

    linkerOptions.useVexRuntime = isExecutable && manifest.useRuntime;

    if (isExecutable) {
#ifdef VEX_DEFAULT_STARTUP_ARCHIVE
        const auto startup = resources::resolve(resourceRoot, VEX_DEFAULT_STARTUP_ARCHIVE);
        if (!resources::requireFile(startup, "VEX startup archive")) return 1;
        linkerOptions.startupObjects.emplace_back(startup.string());
#endif
#ifdef VEX_DEFAULT_RUNTIME_ARCHIVE
        if (manifest.useRuntime) {
            const auto runtime = resources::resolve(resourceRoot, VEX_DEFAULT_RUNTIME_ARCHIVE);
            if (!resources::requireFile(runtime, "VEX runtime archive")) return 1;
            linkerOptions.inputObjects.emplace_back(runtime.string());
        }
#endif
#ifdef VEX_DEFAULT_LIBUNWIND_ARCHIVE
        if (manifest.build.staticLink) {
            const auto unwind = resources::resolve(resourceRoot, VEX_DEFAULT_LIBUNWIND_ARCHIVE);
            if (!resources::requireFile(unwind, "LLVM libunwind archive")) return 1;
            linkerOptions.libraryPaths.emplace_back(unwind.parent_path().string());
            linkerOptions.libraries.emplace_back("unwind");
        }
#endif
    }

#ifdef VEX_DEFAULT_COMPILER_RT_BUILTINS
    const auto builtins = resources::resolve(resourceRoot, VEX_DEFAULT_COMPILER_RT_BUILTINS);
    if (!resources::requireFile(builtins, "Compiler-RT builtins archive")) return 1;
    linkerOptions.inputObjects.emplace_back(builtins.string());
#endif

    // 8. Link using libvexlinker.
    VexLinker linker(context.diags());

    if (verbose)
        std::cout << "Linking " << outputPath << '\n';

    if (!linker.link(linkerOptions)) {
        std::cerr << "vexb: linking failed\n";
        return 1;
    }

    std::cout << "vexb: build successful: "
              << outputPath << '\n';

    return 0;
}

} // namespace vex

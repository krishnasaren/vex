#include "vex/Build/BuildDriver.h"

#include "vex/Core/VexContext.h"
#include "vex/Core/ToolchainPaths.h"
#include "vex/Core/DiagnosticConsumer.h"
#include "vex/Driver/Driver.h"
#include "vex/Linker/VexLinker.h"
#include "vex/Module/TomlParser.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <iterator>
#include "llvm/TargetParser/Host.h"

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

int BuildDriver::run(const std::string& manifestPath, bool verbose,
                      const std::string& resourceDir) {
    const fs::path manifestFile = fs::absolute(manifestPath);
    const fs::path projectRoot = manifestFile.parent_path();
    const fs::path toolchainRoot = resourceDir.empty()
        ? fs::path{} : fs::weakly_canonical(fs::absolute(resourceDir));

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

    if (manifest.build.type != "shared" &&
        manifest.build.type != "executable") {
        std::cerr << "vexb: unsupported build type: "
                  << manifest.build.type << '\n';
        return 1;
    }
    if (!manifest.build.useRuntime &&
        manifest.build.type == "executable") {
        std::cerr << "vexb: executable builds without the VEX runtime require "
                     "custom startup objects, which vexbuild.toml does not yet expose\n";
        return 1;
    }

    // 3. Resolve build paths.
    const fs::path buildDir =
        projectRoot / manifest.build.buildDir;

    const fs::path objectDir = buildDir / "obj";

    const fs::path outputPath = projectRoot /
        (manifest.build.output.empty()
            ? (manifest.build.buildDir + "/bin/" + manifest.name)
            : manifest.build.output);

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

    // 4. Select source files.
    std::vector<std::string> sources;

    if (!manifest.build.scripts.empty()) {
        for (const auto& script : manifest.build.scripts)
            sources.push_back((projectRoot / script).string());
    } else if (!manifest.build.entry.empty()) {
        sources.push_back(
            (projectRoot / manifest.build.entry).string()
        );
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

    CompilerOptions compilerOptions;
    compilerOptions.outputKind =
        CompilerOptions::OutputKind::ObjectFile;

    compilerOptions.projectRoot = projectRoot.string();
    compilerOptions.targetTriple =
        manifest.build.target.empty() || manifest.build.target == "host"
            ? llvm::sys::getDefaultTargetTriple() : manifest.build.target;
    compilerOptions.sysroot = manifest.build.sysroot == "."
        ? "" : (projectRoot / manifest.build.sysroot).string();
    compilerOptions.stdlibPath = toolchainRoot.empty()
        ? (projectRoot / "stdlib").string() : (toolchainRoot / "std").string();
    compilerOptions.enablePolly = manifest.build.enablePolly;
    compilerOptions.noRuntime = !manifest.build.useRuntime;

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

    // 7. Configure the existing in-process linker.
    LinkerOptions linkerOptions;

    linkerOptions.outputPath = outputPath.string();
    linkerOptions.target = compilerOptions.targetTriple;
    linkerOptions.sysroot = compilerOptions.sysroot;

    linkerOptions.inputObjects = objectFiles;
    linkerOptions.static_ = manifest.build.staticLink;
    linkerOptions.lto = manifest.build.lto;
    linkerOptions.verbose = verbose;

    if (manifest.build.type == "shared") {
        linkerOptions.shared = true;
        linkerOptions.static_ = false;
    }

    if (manifest.build.useRuntime) {
        if (toolchainRoot.empty()) {
            std::cerr << "vexb: cannot locate installed VEX runtime resources; "
                         "set --resource-dir to the VEX distribution root\n";
            return 1;
        }
        const fs::path runtime = toolchain::runtimeArchive(toolchainRoot, linkerOptions.target);
        const fs::path builtins = toolchain::compilerRTArchive(
            toolchainRoot, linkerOptions.target);
        if (runtime.empty() || builtins.empty()) {
            std::cerr << "vexb: runtime or matching Compiler-RT builtins are missing "
                         "for target " << linkerOptions.target << '\n';
            return 1;
        }
        linkerOptions.inputObjects.emplace_back(runtime.string());
        linkerOptions.inputObjects.emplace_back(builtins.string());

        if (!linkerOptions.shared) {
            const fs::path startup = toolchain::startupArchive(toolchainRoot, linkerOptions.target);
            if (startup.empty()) {
                std::cerr << "vexb: no VEX CRT/startup archive is available for target "
                          << linkerOptions.target << '\n';
                return 1;
            }
            linkerOptions.startupObjects.emplace_back(startup.string());
        }

        linkerOptions.libraries = {"c", "m", "pthread", "dl"};
    }

    if (manifest.build.strip)
        linkerOptions.extraFlags.emplace_back("--strip-all");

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

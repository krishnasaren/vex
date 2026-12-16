
// src/Driver/main.cpp
// VEX Compiler — Main driver and compilation pipeline
#include <sys/types.h>
#if defined(_WIN32)
using uid_t = unsigned int;
using gid_t = unsigned int;
using nlink_t = unsigned int;
#endif

#include "vex/Core/VexContext.h"
#include "vex/Core/DiagnosticConsumer.h"
#include "vex/Core/MemoryBuffer.h"
#include "vex/Core/Version.h"

#include "vex/AST/ASTContext.h"
#include "vex/AST/ASTDumper.h"

#include "vex/Lexer/Lexer.h"
#include "vex/Parser/Parser.h"
#include "vex/Sema/Sema.h"
#include "vex/Sema/DecoratorProcessor.h"

#include "vex/IR/IRGen.h"
#include "vex/IR/VexIR.h"

#include "vex/CodeGen/CodeGen.h"
#include "vex/Driver/Options.h"
#include "vex/Linker/VexLinker.h"
#include "vex/Linker/LinkerOptions.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Support/Error.h"
#include "vex/Module/ImportResolver.h"
#include "vex/Core/FileManager.h"
#include "vex/Core/ResourcePaths.h"

#include "llvm/Support/raw_ostream.h"
#include "llvm/IR/Verifier.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_set>
#include <unordered_map>
#include <filesystem>
#include <utility>
#include <iostream>

namespace fs = std::filesystem;

using namespace vex;


// ============================================================
// Version
// ============================================================

static void printVersion() {
    std::fprintf(stdout,
        "VEX Compiler v%s\n"
        "VEX Language v%s\n"
        "LLVM Backend v%s\n",
        std::string(VEX_VERSION_STRING).c_str(),
        std::string(VEX_LANGUAGE_VERSION).c_str(),
        std::string(VEX_TARGET_LLVM_VERSION).c_str());
}


// ============================================================
// Driver configuration
// ============================================================

struct CompilationJob {
    DriverOptions options;
    CompilerOptions compilerOptions;
};

struct CompilationSession {
    ASTContext astContext;
    std::unordered_map<std::string, ModuleDecl*> moduleCache;
};

// The command-line driver has its own output pipeline, so it must load the
// import graph before semantic analysis just like Driver.cpp does.  Without
// this, `import std::io` parses syntactically but io.println is never added to
// the root module's declaration set.
static ModuleDecl* parseImportedModule(VexContext& context,
                                       const std::string& path,
                                       ASTContext& astContext) {
    auto buffer = MemoryBuffer::fromFile(path);
    if (!buffer) {
        std::fprintf(stderr, "vexc: error: cannot open imported module '%s'\n",
                     path.c_str());
        return nullptr;
    }
    FileID fileID = context.srcMgr().addBuffer(std::move(buffer), path);
    const MemoryBuffer* source = context.srcMgr().getBuffer(fileID);
    if (!source) return nullptr;

    Lexer lexer(*source, fileID, context.srcMgr(), context.diags());
    auto tokens = lexer.lexAll();
    if (context.diags().hasErrors()) return nullptr;
    ComptimeEnv::global().configure(context.opts());
    Parser parser(std::move(tokens), astContext, context.srcMgr(), context.diags());
    auto* module = parser.parseModule(fs::path(path).stem().string());
    if (!module || context.diags().hasErrors()) return nullptr;
    Sema importedSema(context, astContext);
    DecoratorProcessor decorators(importedSema.context());
    if (!decorators.run(module)) return nullptr;
    module->filePath = astContext.intern(fs::weakly_canonical(fs::path(path)).string());
    return module;
}

static std::string importNameForCLI(const ImportDecl* importDecl) {
    std::string name;
    for (size_t i = 0; i < importDecl->pathSegments.size(); ++i) {
        if (i) name += "::";
        name += importDecl->pathSegments[i];
    }
    return name;
}

static bool loadImportsForCLI(VexContext& context, ModuleDecl* module,
                              ASTContext& astContext, ImportResolver& resolver,
                              std::unordered_set<std::string>& active,
                              std::unordered_set<std::string>& loaded,
                              std::unordered_map<std::string, ModuleDecl*>& cache) {
    if (!module) return false;
    const std::string moduleFile(module->filePath);
    if (!active.insert(moduleFile).second) {
        context.diags().emitSimple(DiagID::SEMA_CircularImport,
            module->location(), "circular import involving '" + moduleFile + "'");
        return false;
    }

    for (auto* importDecl : module->imports) {
        const std::string name = importNameForCLI(importDecl);
        const std::string path = resolver.resolve(name, moduleFile,
                                                   importDecl->location());
        if (path.empty()) { active.erase(moduleFile); return false; }
        importDecl->resolvedPath = astContext.intern(path);
        auto cached = cache.find(path);
        if (cached != cache.end()) {
            importDecl->resolvedModule = cached->second;
            continue;
        }

        auto* imported = parseImportedModule(context, path, astContext);
        if (!imported || !loadImportsForCLI(context, imported, astContext,
                                             resolver, active, loaded, cache)) {
            active.erase(moduleFile);
            return false;
        }
        cache.emplace(path, imported);
        // Keep module boundaries intact.  Name resolution uses this cached
        // module reference; imported declarations are not copied into the
        // importing module and are not emitted into its object file.
        importDecl->resolvedModule = imported;
    }
    active.erase(moduleFile);
    return !context.diags().hasErrors();
}


// ============================================================
// Link object files
// ============================================================

static int linkObjects(
    const std::vector<std::string>& objectFiles,
    const DriverOptions& options,
    const std::string& outputFile,
    const fs::path& resourceRoot
) {
    if (objectFiles.empty()) {
        std::fprintf(stderr,
            "vexc: error: no object files to link\n");
        return 1;
    }

    if (options.outputKind == OutputKind::StaticLibrary) {
        std::vector<llvm::NewArchiveMember> members;
        for (const auto& object : objectFiles) {
            auto member = llvm::NewArchiveMember::getFile(object, true);
            if (!member) {
                std::fprintf(stderr,
                    "vexc: error: cannot read archive member '%s': %s\n",
                    object.c_str(),
                    llvm::toString(member.takeError()).c_str());
                return 1;
            }
            members.push_back(std::move(*member));
        }
        auto error = llvm::writeArchive(
            outputFile, members,
            llvm::SymtabWritingMode::NormalSymtab,
            llvm::object::Archive::K_GNU,
            /*Deterministic=*/true,
            /*Thin=*/false);
        if (error) {
            std::fprintf(stderr,
                "vexc: error: cannot create static archive '%s': %s\n",
                outputFile.c_str(), llvm::toString(std::move(error)).c_str());
            return 1;
        }
        return 0;
    }

    NullDiagnosticConsumer consumer;
    DiagnosticEngine diagnostics(consumer);
    VexLinker linker(diagnostics);
    LinkerOptions linkerOptions;
    linkerOptions.outputPath = outputFile;
    linkerOptions.shared = options.outputKind == OutputKind::SharedLibrary;

    const std::string hostTriple = llvm::sys::getDefaultTargetTriple();
    const std::string requestedTriple =
        options.target.empty() ? hostTriple : options.target;
    linkerOptions.target = llvm::Triple::normalize(requestedTriple);

    const llvm::Triple targetInfo(linkerOptions.target);
    const llvm::Triple hostInfo(llvm::Triple::normalize(hostTriple));
    if (!linkerOptions.shared &&
        (targetInfo.getArch() != hostInfo.getArch() ||
         targetInfo.getOS() != hostInfo.getOS() ||
         targetInfo.getEnvironment() != hostInfo.getEnvironment()) &&
        (!options.noStartFiles || options.useRuntime || !options.noDefaultLibs)) {
        std::fprintf(stderr,
            "vexc: error: target '%s' has no matching bundled CRT/runtime/Compiler-RT; "
            "use a target-matched sysroot and provide all startup and system inputs, "
            "or compile with -c\n",
            linkerOptions.target.c_str());
        return 1;
    }
    linkerOptions.sysroot = options.sysroot;
    linkerOptions.inputObjects = objectFiles;
    linkerOptions.libraryPaths = options.libraryPaths;
    linkerOptions.libraries = options.libraries;
    // Keep system libraries dynamically linked by default. The VEX runtime,
    // CRT startup archive and Compiler-RT builtins are bundled static inputs;
    // this does not require a fully static glibc link. Honour -static only
    // when the caller explicitly requests it.
    linkerOptions.static_ = !linkerOptions.shared && options.staticLink;
    linkerOptions.lto = options.enableLTO;
    linkerOptions.useVexRuntime = !linkerOptions.shared && options.useRuntime;
    linkerOptions.verbose = options.verbose;
    linkerOptions.pie = options.pie;
    linkerOptions.soname = options.soname;
    linkerOptions.rpath = options.rpath;
    linkerOptions.entryPoint = options.entryPoint;
    linkerOptions.extraFlags = options.linkerFlags;
    if (options.exportDynamic)
        linkerOptions.extraFlags.emplace_back("--export-dynamic");
    if (options.gcSections)
        linkerOptions.extraFlags.emplace_back("--gc-sections");
    if (options.noUndefined)
        linkerOptions.extraFlags.emplace_back("--no-undefined");

    if (!linkerOptions.shared) {
#ifdef VEX_DEFAULT_RUNTIME_ARCHIVE
        if (options.useRuntime) {
            const auto path = resources::resolve(resourceRoot, VEX_DEFAULT_RUNTIME_ARCHIVE);
            if (!resources::requireFile(path, "VEX runtime archive")) return 1;
            linkerOptions.inputObjects.emplace_back(path.string());
        }
#endif
#ifdef VEX_DEFAULT_COMPILER_RT_BUILTINS
        if (!options.noDefaultLibs) {
            const auto path = resources::resolve(resourceRoot, VEX_DEFAULT_COMPILER_RT_BUILTINS);
            if (!resources::requireFile(path, "Compiler-RT builtins archive")) return 1;
            linkerOptions.inputObjects.emplace_back(path.string());
        }
#endif
#ifdef VEX_DEFAULT_STARTUP_ARCHIVE
        if (!options.noStartFiles) {
            const auto path = resources::resolve(resourceRoot, VEX_DEFAULT_STARTUP_ARCHIVE);
            if (!resources::requireFile(path, "VEX startup archive")) return 1;
            linkerOptions.startupObjects.emplace_back(path.string());
        }
#endif
        if (!options.noDefaultLibs) {
            linkerOptions.libraries.emplace_back("c");
            linkerOptions.libraries.emplace_back("m");
            linkerOptions.libraries.emplace_back("pthread");
            linkerOptions.libraries.emplace_back("dl");
#ifdef VEX_DEFAULT_LIBUNWIND_ARCHIVE
            if (linkerOptions.static_) {
                const auto unwind = resources::resolve(resourceRoot, VEX_DEFAULT_LIBUNWIND_ARCHIVE);
                if (!resources::requireFile(unwind, "LLVM libunwind archive")) return 1;
                linkerOptions.libraryPaths.emplace_back(unwind.parent_path().string());
                linkerOptions.libraries.emplace_back("unwind");
            }
#endif
        }
    }
    return linker.link(linkerOptions) ? 0 : 1;
}


// ============================================================
// Generate output filename
// ============================================================

static std::string getOutputPath(
    const DriverOptions& options,
    const std::string& input,
    const std::string& extension
) {
    if (!options.outputFile.empty())
        return options.outputFile;

    fs::path path(input);

    return path.stem().string() + extension;
}


// ============================================================
// Compile one VEX source file
// ============================================================

static int compileFile(
    const std::string& inputFile,
    const DriverOptions& options,
    VexContext& context,
    CompilationSession& session,
    std::string& objectFile
) {
    // --------------------------------------------------------
    // Phase 1: Load source
    // --------------------------------------------------------

    if (options.verbose) {
        std::fprintf(stderr,
            "vexc: compiling '%s'\n",
            inputFile.c_str());
    }

    const std::string canonical = fs::weakly_canonical(fs::path(inputFile)).string();
    ModuleDecl* module = nullptr;
    auto cachedModule = session.moduleCache.find(canonical);
    if (cachedModule != session.moduleCache.end()) {
        module = cachedModule->second;
    } else {
        auto buffer = MemoryBuffer::fromFile(inputFile);
        if (!buffer) {
            std::fprintf(stderr, "vexc: error: cannot open '%s'\n", inputFile.c_str());
            return 1;
        }
        FileID fileID = context.srcMgr().addBuffer(std::move(buffer), inputFile);
        const MemoryBuffer* source = context.srcMgr().getBuffer(fileID);
        if (!source) return 1;
        Lexer lexer(*source, fileID, context.srcMgr(), context.diags());
        auto tokens = lexer.lexAll();
        if (context.diags().hasErrors()) return 1;
        ComptimeEnv::global().configure(context.opts());
        Parser parser(std::move(tokens), session.astContext,
                      context.srcMgr(), context.diags());
        module = parser.parseModule(fs::path(inputFile).stem().string());
        if (!module || context.diags().hasErrors()) return 1;
        module->filePath = session.astContext.intern(canonical);
        session.moduleCache.emplace(canonical, module);
    }

    // Resolve and parse imports before Sema.  The previous CLI pipeline
    // skipped this step, so `import std::io` was accepted by the parser but
    // the imported println declaration never reached name/type checking.
    {
        FileManager fileManager;
        ImportResolver resolver(context.diags(), fileManager);
        fs::path root = context.opts().projectRoot.empty()
            ? ImportResolver::findProjectRoot(fs::absolute(fs::path(inputFile)).parent_path())
            : fs::path(context.opts().projectRoot);
        root = fs::weakly_canonical(root);
        resolver.addStdlibPath((root / "stdlib").string());
        if (!context.opts().stdlibPath.empty())
            resolver.addStdlibPath(context.opts().stdlibPath);
        resolver.addSearchPath((root / "packages").string());
        resolver.addSearchPath(root.string());
        std::unordered_set<std::string> active;
        std::unordered_set<std::string> loaded;
        loaded.insert(std::string(module->filePath));
        session.moduleCache.emplace(std::string(module->filePath), module);
        if (!loadImportsForCLI(context, module, session.astContext, resolver,
                               active, loaded, session.moduleCache))
            return 1;
    }


    // --------------------------------------------------------
    // AST dump
    // --------------------------------------------------------

    if (options.dumpAST) {
        ASTDumper dumper(
            context.srcMgr(),
            stdout,
            options.colorDiags
        );

        dumper.dump(module);
        return 0;
    }


    // --------------------------------------------------------
    // Phase 4: Semantic analysis
    // --------------------------------------------------------

    if (options.verbose)
        std::fprintf(stderr, "vexc: semantic analysis\n");

    Sema sema(context, session.astContext);

    sema.run(module);

    if (context.diags().hasErrors())
        return 1;

    if (options.stopAfter == PipelineStage::Sema) {
        std::fprintf(stdout,
            "vexc: %s: OK\n",
            inputFile.c_str());
        return 0;
    }


    // --------------------------------------------------------
    // Phase 5: VEX IR generation
    // --------------------------------------------------------

    if (options.verbose)
        std::fprintf(stderr, "vexc: generating VEX IR\n");

    IRGen irgen(context.diags());

    auto irModule = irgen.generate(module);
    const std::string moduleName(module->name);

    if (!irModule) {
        std::fprintf(stderr,
            "vexc: error: IR generation failed for '%s'\n",
            inputFile.c_str());
        return 1;
    }

    if (options.dumpIR) {
        std::fprintf(stderr,
            "\n; ===== VEX IR: %s =====\n",
            moduleName.c_str());

        irModule->dump(std::cerr);
    }

    if (options.stopAfter == PipelineStage::IRGen)
        return 0;


    // --------------------------------------------------------
    // VEX IR output
    // --------------------------------------------------------

    if (options.outputKind == OutputKind::VexIR) {
        irModule->dump(std::cout);
        std::cout.flush();
        return 0;
    }


    // --------------------------------------------------------
    // Phase 6: LLVM code generation
    // --------------------------------------------------------

    if (options.verbose)
        std::fprintf(stderr, "vexc: generating LLVM IR\n");

    CodeGen codegen(context.diags(), options);

    auto llvmModule = codegen.lower(*irModule);

    if (!llvmModule) {
        std::fprintf(stderr,
            "vexc: error: LLVM code generation failed for '%s'\n",
            inputFile.c_str());
        return 1;
    }

    // --------------------------------------------------------
    // Verify LLVM IR
    // --------------------------------------------------------

    if (options.verifyIR) {
        if (llvm::verifyModule(*llvmModule, &llvm::errs())) {
            std::fprintf(stderr,
                "vexc: error: LLVM IR verification failed\n");
            return 1;
        }
    }

    if (options.dumpIR) {
        std::fprintf(stderr,
            "\n; ===== LLVM IR: %s =====\n",
            moduleName.c_str());

        llvmModule->print(llvm::outs(), nullptr);
        llvm::outs().flush();
    }


    // --------------------------------------------------------
    // Phase 7: Output generation
    // --------------------------------------------------------

    if (options.outputKind == OutputKind::LLVMIR) {
        std::string output =
            getOutputPath(options, inputFile, ".ll");

        return codegen.emitLLVMIR(*llvmModule, output) ? 0 : 1;
    }

    if (options.outputKind == OutputKind::LLVMBC) {
        std::string output =
            getOutputPath(options, inputFile, ".bc");

        return codegen.emitBitcode(*llvmModule, output) ? 0 : 1;
    }

    if (options.outputKind == OutputKind::Assembly) {
        std::string output =
            getOutputPath(options, inputFile, ".s");

        return codegen.emitAssembly(*llvmModule, output) ? 0 : 1;
    }

    // --------------------------------------------------------
    // Object generation
    // --------------------------------------------------------

    if (options.outputKind == OutputKind::ObjectFile) {
        objectFile = getOutputPath(
            options,
            inputFile,
            ".o"
        );

        if (options.verbose) {
            std::fprintf(stderr,
                "vexc: generating object: %s\n",
                objectFile.c_str());
        }

        return codegen.emitObjectFile(
            *llvmModule,
            objectFile
        ) ? 0 : 1;
    }


    // --------------------------------------------------------
    // Default: Generate object for final linking
    // --------------------------------------------------------

    objectFile = inputFile + ".vex.tmp.o";

    if (options.verbose) {
        std::fprintf(stderr,
            "vexc: generating temporary object: %s\n",
            objectFile.c_str());
    }

    return codegen.emitObjectFile(
        *llvmModule,
        objectFile
    ) ? 0 : 1;
}


// ============================================================
// Main
// ============================================================

static int vexResourceAnchor() { return 0; }

int main(int argc, char** argv) {
    const auto resourceRoot = resources::installRoot(
        argv[0], reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(&vexResourceAnchor)));
    if (resourceRoot.empty()) {
        std::fprintf(stderr, "vexc: error: cannot determine executable installation directory\n");
        return 1;
    }
    // --------------------------------------------------------
    // Phase 0: Parse arguments
    // --------------------------------------------------------

    CompilationJob job;
    job.compilerOptions.stdlibPath = (resourceRoot / "std").string();

    bool shouldExit = false;
    int exitCode = 0;

    DriverOptions& options = job.options;

    options = parseOptions(
        argc,
        const_cast<const char* const*>(argv),
        shouldExit,
        exitCode
    );

    if (shouldExit)
        return exitCode;

    // Pass driver warning configuration to compiler context.
    job.compilerOptions.warningsAsErrors =
        options.warningsAsErrors;
    job.compilerOptions.errorLimit = options.errorLimit;
    job.compilerOptions.defines    = options.defines;


    // --------------------------------------------------------
    // Validate inputs
    // --------------------------------------------------------

    if (options.linkOnly) {
        if (options.inputFiles.empty() || options.outputFile.empty()) {
            std::fprintf(stderr,
                "vexc: error: --link-only requires object inputs and -o output\n");
            return 1;
        }
        return linkObjects(options.inputFiles, options, options.outputFile, resourceRoot);
    }

    if (options.inputFiles.empty()) {
        if (fs::exists("main.vex")) {
            options.inputFiles.emplace_back("main.vex");
        } else {
            std::fprintf(stderr,
                "vexc: error: no input files\n"
                "Try 'vexc --help' for usage information.\n");
            return 1;
        }
    }

    if (options.outputKind == OutputKind::ObjectFile &&
        options.inputFiles.size() > 1 &&
        !options.outputFile.empty()) {
        std::fprintf(stderr,
            "vexc: error: cannot use one -o output file "
            "with multiple -c inputs\n");
        return 1;
    }

    const bool singleOutput =
        options.outputKind == OutputKind::LLVMIR ||
        options.outputKind == OutputKind::LLVMBC ||
        options.outputKind == OutputKind::Assembly ||
        options.outputKind == OutputKind::VexIR;

    if (singleOutput &&
        options.inputFiles.size() > 1 &&
        !options.outputFile.empty()) {
        std::fprintf(stderr,
            "vexc: error: one output file cannot represent "
            "multiple input files in this output mode\n");
        return 1;
    }


    // --------------------------------------------------------
    // Initialize diagnostics and compiler context
    // --------------------------------------------------------

    static SourceManager temporarySourceManager;

    TextDiagnosticConsumer consumer(
        temporarySourceManager,
        options.colorDiags
    );

    VexContext context(
        consumer,
        job.compilerOptions
    );

    consumer.setSrcMgr(context.srcMgr());


    // --------------------------------------------------------
    // Compile all input files
    // --------------------------------------------------------

    CompilationSession session;
    std::vector<std::string> objectFiles;

    int result = 0;

    for (const auto& input : options.inputFiles) {
        std::string objectFile;

        int status = compileFile(
            input,
            options,
            context,
            session,
            objectFile
        );

        if (status != 0) {
            result = status;
            break;
        }

        if (options.outputKind != OutputKind::ObjectFile &&
            options.outputKind != OutputKind::LLVMIR &&
            options.outputKind != OutputKind::LLVMBC &&
            options.outputKind != OutputKind::Assembly &&
            options.outputKind != OutputKind::VexIR &&
            options.stopAfter != PipelineStage::Sema &&
            options.stopAfter != PipelineStage::IRGen &&
            !options.dumpAST) {
            objectFiles.emplace_back(objectFile);
        }

        if (context.diags().shouldAbort()) {
            result = 1;
            break;
        }
    }


    // --------------------------------------------------------
    // Final linking
    // --------------------------------------------------------

    if (result == 0 && !objectFiles.empty()) {
        std::string output;

        if (!options.outputFile.empty()) {
            output = options.outputFile;
        } else {
            output = fs::path(options.inputFiles.front())
                         .stem()
                         .string();

            if (options.outputKind == OutputKind::SharedLibrary)
                output = "lib" + output + ".so";
            else if (options.outputKind == OutputKind::StaticLibrary)
                output = "lib" + output + ".a";
        }

        if (options.verbose) {
            std::fprintf(stderr,
                "vexc: final link: %s\n",
                output.c_str());
        }

        result = linkObjects(
            objectFiles,
            options,
            output,
            resourceRoot
        );

        // Remove temporary object files.
        for (const auto& object : objectFiles) {
            std::error_code ec;
            fs::remove(object, ec);
        }
    }


    // --------------------------------------------------------
    // Finish diagnostics
    // --------------------------------------------------------

    consumer.finish();

    return result;
}

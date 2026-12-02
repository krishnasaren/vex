
// src/Driver/main.cpp
// VEX Compiler — Main driver and compilation pipeline

#include "vex/Core/VexContext.h"
#include "vex/Core/DiagnosticConsumer.h"
#include "vex/Core/MemoryBuffer.h"
#include "vex/Core/Version.h"

#include "vex/AST/ASTContext.h"
#include "vex/AST/ASTDumper.h"

#include "vex/Lexer/Lexer.h"
#include "vex/Parser/Parser.h"
#include "vex/Sema/Sema.h"

#include "vex/IR/IRGen.h"
#include "vex/IR/VexIR.h"

#include "vex/CodeGen/CodeGen.h"
#include "vex/Driver/Options.h"
#include "vex/Linker/VexLinker.h"
#include "vex/Linker/LinkerOptions.h"
#include "vex/Module/ImportResolver.h"
#include "vex/Core/FileManager.h"

#include "llvm/Support/raw_ostream.h"
#include "llvm/IR/Verifier.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <string>
#include <string_view>
#include <vector>
#include <unordered_set>
#include <filesystem>
#include <utility>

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
    Parser parser(std::move(tokens), astContext, context.srcMgr(), context.diags());
    auto* module = parser.parseModule(fs::path(path).stem().string());
    if (!module || context.diags().hasErrors()) return nullptr;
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
                              std::unordered_set<std::string>& loaded) {
    if (!module) return false;
    const std::string moduleFile(module->filePath);
    if (!active.insert(moduleFile).second) {
        context.diags().emitSimple(DiagID::SEMA_CircularImport,
            module->location(), "circular import involving '" + moduleFile + "'");
        return false;
    }

    std::vector<DeclNode*> importedDecls;
    for (auto* importDecl : module->imports) {
        const std::string name = importNameForCLI(importDecl);
        const std::string path = resolver.resolve(name, moduleFile,
                                                   importDecl->location());
        if (path.empty()) { active.erase(moduleFile); return false; }
        importDecl->resolvedPath = astContext.intern(path);
        if (!loaded.insert(path).second) continue;

        auto* imported = parseImportedModule(context, path, astContext);
        if (!imported || !loadImportsForCLI(context, imported, astContext,
                                             resolver, active, loaded)) {
            active.erase(moduleFile);
            return false;
        }
        importedDecls.insert(importedDecls.end(), imported->decls.begin(),
                             imported->decls.end());
    }
    module->decls.insert(module->decls.begin(), importedDecls.begin(),
                         importedDecls.end());
    active.erase(moduleFile);
    return !context.diags().hasErrors();
}


// ============================================================
// Link object files
// ============================================================

static int linkObjects(
    const std::vector<std::string>& objectFiles,
    const DriverOptions& options,
    const std::string& outputFile
) {
    if (objectFiles.empty()) {
        std::fprintf(stderr,
            "vexc: error: no object files to link\n");
        return 1;
    }

    NullDiagnosticConsumer consumer;
    DiagnosticEngine diagnostics(consumer);
    VexLinker linker(diagnostics);
    LinkerOptions linkerOptions;
    linkerOptions.outputPath = outputFile;
    linkerOptions.target = options.target.empty() ? "x86_64-unknown-linux-gnu" : options.target;
    linkerOptions.inputObjects = objectFiles;
    linkerOptions.libraryPaths = options.libraryPaths;
    linkerOptions.libraries = options.libraries;
    linkerOptions.shared = options.outputKind == OutputKind::SharedLibrary;
    // Executables are standalone by default. Libraries retain their selected
    // shared/static output mode, while an explicit -static also applies to a
    // non-shared executable link.
    linkerOptions.static_ = !linkerOptions.shared &&
                            (options.staticLink ||
                             options.outputKind == OutputKind::Executable);
    linkerOptions.lto = options.enableLTO;
    linkerOptions.verbose = options.verbose;

    if (!linkerOptions.shared && options.useRuntime) {
#ifdef VEX_DEFAULT_RUNTIME_ARCHIVE
        linkerOptions.inputObjects.emplace_back(VEX_DEFAULT_RUNTIME_ARCHIVE);
#endif
#ifdef VEX_DEFAULT_COMPILER_RT_BUILTINS
        linkerOptions.inputObjects.emplace_back(VEX_DEFAULT_COMPILER_RT_BUILTINS);
#endif
#ifdef VEX_DEFAULT_STARTUP_ARCHIVE
        linkerOptions.startupObjects.emplace_back(VEX_DEFAULT_STARTUP_ARCHIVE);
#endif

        // The runtime uses the normal C/POSIX APIs. With --static these names
        // resolve to static archives when the target sysroot provides them.
        linkerOptions.libraries.emplace_back("c");
        linkerOptions.libraries.emplace_back("m");
        linkerOptions.libraries.emplace_back("pthread");
        linkerOptions.libraries.emplace_back("dl");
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

    auto buffer = MemoryBuffer::fromFile(inputFile);

    if (!buffer) {
        std::fprintf(stderr,
            "vexc: error: cannot open '%s'\n",
            inputFile.c_str());
        return 1;
    }

    FileID fileID = context.srcMgr().addBuffer(
        std::move(buffer),
        inputFile
    );

    const MemoryBuffer* source =
        context.srcMgr().getBuffer(fileID);

    if (!source)
        return 1;


    // --------------------------------------------------------
    // Phase 2: Lexical analysis
    // --------------------------------------------------------

    Lexer lexer(
        *source,
        fileID,
        context.srcMgr(),
        context.diags()
    );

    auto tokens = lexer.lexAll();

    if (context.diags().hasErrors())
        return 1;


    // --------------------------------------------------------
    // Phase 3: Parsing
    // --------------------------------------------------------

    ASTContext astContext;

    std::string moduleName =
        fs::path(inputFile).stem().string();

    Parser parser(
        std::move(tokens),
        astContext,
        context.srcMgr(),
        context.diags()
    );

    ModuleDecl* module =
        parser.parseModule(moduleName);

    if (!module || context.diags().hasErrors())
        return 1;

    // Resolve and parse imports before Sema.  The previous CLI pipeline
    // skipped this step, so `import std::io` was accepted by the parser but
    // the imported println declaration never reached name/type checking.
    module->filePath = astContext.intern(fs::weakly_canonical(fs::path(inputFile)).string());
    {
        FileManager fileManager;
        ImportResolver resolver(context.diags(), fileManager);
        fs::path root = context.opts().projectRoot.empty()
            ? fs::absolute(fs::path(inputFile)).parent_path()
            : fs::path(context.opts().projectRoot);
        root = fs::weakly_canonical(root);
        const fs::path stdlib = context.opts().stdlibPath.empty()
            ? root / "stdlib" : fs::path(context.opts().stdlibPath);
        resolver.addStdlibPath(stdlib.string());
        resolver.addSearchPath((root / "packages").string());
        resolver.addSearchPath(root.string());
        std::unordered_set<std::string> active;
        std::unordered_set<std::string> loaded;
        loaded.insert(std::string(module->filePath));
        if (!loadImportsForCLI(context, module, astContext, resolver,
                               active, loaded))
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

    Sema sema(context, astContext);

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

        irModule->dump(llvm::errs());
    }

    if (options.stopAfter == PipelineStage::IRGen)
        return 0;


    // --------------------------------------------------------
    // VEX IR output
    // --------------------------------------------------------

    if (options.outputKind == OutputKind::VexIR) {
        irModule->dump(llvm::outs());
        llvm::outs().flush();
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

int main(int argc, char** argv) {
    // --------------------------------------------------------
    // Phase 0: Parse arguments
    // --------------------------------------------------------

    CompilationJob job;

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


    // --------------------------------------------------------
    // Validate inputs
    // --------------------------------------------------------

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

    std::vector<std::string> objectFiles;

    int result = 0;

    for (const auto& input : options.inputFiles) {
        std::string objectFile;

        int status = compileFile(
            input,
            options,
            context,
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
        }

        if (options.verbose) {
            std::fprintf(stderr,
                "vexc: final link: %s\n",
                output.c_str());
        }

        result = linkObjects(
            objectFiles,
            options,
            output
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

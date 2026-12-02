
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

#include "llvm/Support/raw_ostream.h"
#include "llvm/IR/Verifier.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <string>
#include <string_view>
#include <vector>
#include <filesystem>

#include <unistd.h>
#include <sys/wait.h>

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
    linkerOptions.static_ = options.staticLink;
    linkerOptions.lto = options.enableLTO;
    linkerOptions.verbose = options.verbose;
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

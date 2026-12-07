
#include "vex/Core/VexContext.h"
#include "vex/Core/MemoryBuffer.h"
#include "vex/Core/DiagnosticConsumer.h"

#include "vex/AST/ASTContext.h"
#include "vex/Lexer/Lexer.h"
#include "vex/Parser/Parser.h"
#include "vex/Sema/Sema.h"
#include "vex/IR/IRGen.h"
#include "vex/CodeGen/CodeGen.h"
#include "vex/Driver/Options.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

extern "C" int LLVMFuzzerTestOneInput(
    const uint8_t* data,
    size_t size
) {
    if (size > 65536)
        return 0;

    vex::NullDiagnosticConsumer diagnostics;
    vex::VexContext context(diagnostics);

    std::string source(
        reinterpret_cast<const char*>(data),
        size
    );

    auto buffer = vex::MemoryBuffer::fromString(
        std::move(source),
        "<codegen-fuzz>"
    );

    vex::FileID fileID = context.srcMgr().addBuffer(
        std::move(buffer),
        "<codegen-fuzz>"
    );

    const vex::MemoryBuffer* input =
        context.srcMgr().getBuffer(fileID);

    if (!input)
        return 0;

    // Lexer
    vex::Lexer lexer(
        *input,
        fileID,
        context.srcMgr(),
        context.diags()
    );

    auto tokens = lexer.lexAll();

    // Parser
    vex::ASTContext astContext;

    vex::Parser parser(
        std::move(tokens),
        astContext,
        context.srcMgr(),
        context.diags()
    );

    vex::ModuleDecl* module = parser.parseModule("fuzz");

    if (!module)
        return 0;

    // Semantic analysis
    vex::Sema sema(context, astContext);

    if (!sema.run(module))
        return 0;

    // VEX IR generation
    vex::IRGen irgen(context.diags());

    auto vexIR = irgen.generate(module);

    if (!vexIR)
        return 0;

    // LLVM code generation
    vex::DriverOptions options;
    options.optLevel = 0;

    vex::CodeGen codegen(
        context.diags(),
        options
    );

    auto llvmModule = codegen.lower(*vexIR);

    (void)llvmModule;

    return 0;
}

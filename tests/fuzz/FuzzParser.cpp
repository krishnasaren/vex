
#include "vex/Core/VexContext.h"
#include "vex/Core/MemoryBuffer.h"
#include "vex/Core/DiagnosticConsumer.h"

#include "vex/AST/ASTContext.h"
#include "vex/Lexer/Lexer.h"
#include "vex/Parser/Parser.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

extern "C" int LLVMFuzzerTestOneInput(
    const uint8_t* data,
    size_t size
) {
    // Ignore empty input.
    if (size == 0)
        return 0;

    // Discard diagnostics during fuzzing.
    vex::NullDiagnosticConsumer diagnostics;

    vex::VexContext context(diagnostics);

    // Create an in-memory source buffer.
    std::string source(
        reinterpret_cast<const char*>(data),
        size
    );

    auto buffer = vex::MemoryBuffer::fromString(
        std::move(source),
        "<fuzz>"
    );

    // Register the source.
    vex::FileID fileID = context.srcMgr().addBuffer(
        std::move(buffer),
        "<fuzz>"
    );

    const vex::MemoryBuffer* input =
        context.srcMgr().getBuffer(fileID);

    if (!input)
        return 0;

    // Lexical analysis.
    vex::Lexer lexer(
        *input,
        fileID,
        context.srcMgr(),
        context.diags()
    );

    auto tokens = lexer.lexAll();

    // Parsing.
    vex::ASTContext astContext;

    vex::Parser parser(
        std::move(tokens),
        astContext,
        context.srcMgr(),
        context.diags()
    );

    (void)parser.parseModule("fuzz");

    return 0;
}

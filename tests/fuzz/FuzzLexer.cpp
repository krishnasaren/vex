
#include "vex/Core/VexContext.h"
#include "vex/Core/MemoryBuffer.h"
#include "vex/Core/DiagnosticConsumer.h"
#include "vex/Lexer/Lexer.h"

#include <cstddef>
#include <cstdint>
#include <string>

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
        "<lexer-fuzz>"
    );

    vex::FileID fileID = context.srcMgr().addBuffer(
        std::move(buffer),
        "<lexer-fuzz>"
    );

    const vex::MemoryBuffer* input =
        context.srcMgr().getBuffer(fileID);

    if (!input)
        return 0;

    vex::Lexer lexer(
        *input,
        fileID,
        context.srcMgr(),
        context.diags()
    );

    auto tokens = lexer.lexAll();

    // Force token storage to be exercised.
    (void)tokens.size();

    return 0;
}

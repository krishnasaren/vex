#pragma once
// include/vex/CodeGen/Gen.h — typed AST -> LLVM IR.

#include "vex/Core/DiagnosticEngine.h"
#include "vex/Driver/Options.h"
#include "vex/Sema/Checker.h"

namespace llvm { class Module; }

namespace vex {
class SourceManager;
}

namespace vex::gen {

// Lowers every module of `program` into `module` (whole-program compilation) and defines the
// C entry point `main`. The module must already carry its target triple and data layout.
bool generateProgram(llvm::Module& module, sema::Program& program, DiagnosticEngine& diags,
                     const SourceManager& sources, const DriverOptions& options);

} // namespace vex::gen

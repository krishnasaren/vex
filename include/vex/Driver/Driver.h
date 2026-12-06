#pragma once
// include/vex/Driver/Driver.h

#pragma once
// ============================================================================
// vex/Driver/Driver.h
// Orchestrates the full compilation pipeline:
//   Source → Lex → Parse → Sema → IRGen → LLVM → Link
// ============================================================================

#include "vex/Core/VexContext.h"
#include "vex/AST/ASTContext.h"
#include "vex/AST/Decl.h"
#include <string>
#include <vector>
#include <unordered_map>

namespace vex {

class Driver {
public:
    explicit Driver(VexContext& ctx);

    // Compile a list of source files to the configured output
    bool compile(const std::vector<std::string>& inputFiles);

    // Compile a single file; returns false on error
    bool compileFile(const std::string& path);

    // Perform parse+sema only (--check mode)
    bool checkFile(const std::string& path);

    // Dump AST to stdout (--dump-ast)
    bool dumpAST(const std::string& path);

    // Dump LLVM IR to stdout (--dump-ir)
    bool dumpIR(const std::string& path);

    // Canonical source paths discovered while resolving the current session.
    std::vector<std::string> resolvedModulePaths() const;

private:
    VexContext& ctx_;
    // One session cache: imported modules are parsed once and reused by all
    // explicit roots compiled by this Driver instance.
    ASTContext astContext_;
    std::unordered_map<std::string, ModuleDecl*> moduleCache_;
};

} // namespace vex

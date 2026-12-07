
#pragma once

#include "vex/Optimizer/OptLevel.h"

#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"

#include <string_view>

namespace vex {

class PassPipeline {
public:
    static bool run(
        llvm::Module& module,
        OptLevel level,
        bool enablePolly = false,
        bool enablePGO = false,
        std::string_view pgoProfile = "");

    static bool runFunctionPasses(
        llvm::Module& module,
        OptLevel level);

    static bool runLTOPasses(
        llvm::Module& module,
        OptLevel level);

private:
    static llvm::OptimizationLevel toLLVMLevel(OptLevel level);

    static void registerPollyPasses(llvm::PassBuilder& builder);
};

} // namespace vex

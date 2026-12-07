#pragma once

#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"

namespace vex {

class PollyIntegration {
public:
    static bool isAvailable();

    // Adds VEX-controlled Polly execution to LLVM's optimization pipeline.
    static void registerPasses(llvm::PassBuilder& builder);

    // Runs Polly directly on a module. Returns false when Polly is unavailable.
    static bool run(llvm::Module& module);
};

} // namespace vex

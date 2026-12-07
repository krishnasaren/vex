
#pragma once

#include "llvm/IR/Module.h"
#include "llvm/Passes/PassBuilder.h"

namespace vex {

class PollyIntegration {
public:
    static bool isAvailable();

    static bool registerPasses(llvm::PassBuilder& builder);

    static bool run(llvm::Module& module);
};

} // namespace vex

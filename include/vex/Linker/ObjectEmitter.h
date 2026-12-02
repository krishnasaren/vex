#pragma once

#include "vex/Driver/Options.h"
#include "vex/Core/DiagnosticEngine.h"
#include "llvm/IR/Module.h"
#include <memory>
#include <string_view>

namespace llvm { class TargetMachine; }

namespace vex {
class ObjectEmitter {
public:
    ObjectEmitter(DiagnosticEngine& diags, const DriverOptions& opts)
        : diags_(diags), opts_(opts) {}
    bool emit(llvm::Module& mod, std::string_view outputPath);
private:
    DiagnosticEngine& diags_;
    const DriverOptions& opts_;
    bool setupTargetMachine(llvm::Module& mod,
                             std::unique_ptr<llvm::TargetMachine>& tm);
};
} // namespace vex

#include "vex/Optimizer/Optimizer.h"
#include "vex/Optimizer/PassPipeline.h"

namespace vex {
OptLevel Optimizer::effectiveLevel() const {
    if (opts_.optLevel <= 0) return OptLevel::O0;
    if (opts_.optLevel == 1) return OptLevel::O1;
    if (opts_.optLevel == 2) return OptLevel::O2;
    return OptLevel::O3;
}
bool Optimizer::run(llvm::Module& mod) {
    return PassPipeline::run(mod, effectiveLevel(), opts_.enablePolly,
                             opts_.enablePGO, opts_.pgoProfile);
}
} // namespace vex

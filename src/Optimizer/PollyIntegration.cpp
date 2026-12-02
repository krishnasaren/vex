#include "vex/Optimizer/PollyIntegration.h"
namespace vex {
bool PollyIntegration::isAvailable() {
#if defined(VEX_HAS_POLLY)
    return true;
#else
    return false;
#endif
}
void PollyIntegration::registerPasses(llvm::PassBuilder&) {
    // Polly is an optional LLVM component.  CMake defines VEX_HAS_POLLY only
    // when its pass library is linked; the registration hook remains safe for
    // builds that intentionally omit Polly.
}
bool PollyIntegration::run(llvm::Module&) { return isAvailable(); }
} // namespace vex

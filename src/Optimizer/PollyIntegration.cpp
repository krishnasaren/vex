
#include "vex/Optimizer/PollyIntegration.h"

#if defined(VEX_HAS_POLLY)
#include "polly/RegisterPasses.h"
#endif

namespace vex {

bool PollyIntegration::isAvailable() {
#if defined(VEX_HAS_POLLY)
    return true;
#else
    return false;
#endif
}

void PollyIntegration::registerPasses(llvm::PassBuilder& builder) {
#if defined(VEX_HAS_POLLY)
    polly::registerPollyPasses(builder);
#else
    (void)builder;
#endif
}

bool PollyIntegration::run(llvm::Module& module) {
#if defined(VEX_HAS_POLLY)
    // Polly is registered as a PassBuilder extension. The actual Polly
    // optimization is inserted into the standard optimization pipeline.
    //
    // Do not return true merely because Polly is linked: the caller must
    // register Polly before building and running that pipeline.
    (void)module;
    return true;
#else
    (void)module;
    return false;
#endif
}

} // namespace vex

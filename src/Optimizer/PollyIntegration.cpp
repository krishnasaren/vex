#include "vex/Optimizer/PollyIntegration.h"
#include "vex/Optimizer/PassPipeline.h"

#if defined(VEX_HAS_POLLY)
#include "polly/RegisterPasses.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"
#endif

#include <mutex>

namespace vex {

bool PollyIntegration::isAvailable() {
#if defined(VEX_HAS_POLLY)
    return true;
#else
    return false;
#endif
}

bool PollyIntegration::registerPasses(llvm::PassBuilder& builder) {
#if defined(VEX_HAS_POLLY)
    // Polly's LLVM 22 registration code uses the PassInstrumentationCallbacks
    // pointer unconditionally while registering pass names. Fail clearly if a
    // caller supplies a PassBuilder without instrumentation callbacks.
    if (!builder.getPassInstrumentationCallbacks()) {
        llvm::errs() << "vexc: Polly requires PassInstrumentationCallbacks\\n";
        return false;
    }

    // Polly's PassBuilder extension is inert until its global -polly option is
    // enabled. VEX owns argument parsing, so set the registered LLVM option
    // explicitly. Re-check on every pipeline construction because in-process
    // LLD may reset LLVM command-line option occurrences after a link.
    static std::mutex optionMutex;
    std::lock_guard<std::mutex> lock(optionMutex);

    auto& options = llvm::cl::getRegisteredOptions();
    const auto found = options.find("polly");
    if (found == options.end()) {
        llvm::errs() << "vexc: Polly is linked but its -polly option is unavailable\n";
        return false;
    }

    if (found->second->getNumOccurrences() == 0 &&
        found->second->addOccurrence(0, "polly", "true")) {
        llvm::errs() << "vexc: failed to enable Polly's optimization option\n";
        return false;
    }

    polly::registerPollyPasses(builder);
    return true;
#else
    (void)builder;
    return false;
#endif
}

bool PollyIntegration::run(llvm::Module& module) {
#if defined(VEX_HAS_POLLY)
    return PassPipeline::run(module, OptLevel::O3, true, false, {});
#else
    (void)module;
    return false;
#endif
}

} // namespace vex

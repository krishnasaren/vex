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
    // Polly's PassBuilder extension is deliberately inert unless its global
    // -polly option is enabled. VEX owns its CLI parser, so enable the option
    // through LLVM's registered-option API instead of pretending that merely
    // registering Polly makes it execute.
    static std::once_flag enableOnce;
    static bool enabled = false;
    std::call_once(enableOnce, [] {
        auto& options = llvm::cl::getRegisteredOptions();
        const auto found = options.find("polly");
        if (found == options.end()) {
            llvm::errs() << "vexc: Polly is linked but its -polly option is unavailable\n";
            return;
        }
        if (found->second->getNumOccurrences() == 0 &&
            found->second->addOccurrence(0, "polly", "true")) {
            llvm::errs() << "vexc: failed to enable Polly's optimization option\n";
        }
    });
    polly::registerPollyPasses(builder);
#else
    (void)builder;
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

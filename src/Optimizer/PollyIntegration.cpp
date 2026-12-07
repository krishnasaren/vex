#include "vex/Optimizer/PollyIntegration.h"

#if defined(VEX_HAS_POLLY)
#include "polly/Pass/PhaseManager.h"
#include "polly/Pass/PollyFunctionPass.h"
#include "llvm/IR/PassManager.h"
#include <utility>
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
    // Polly's upstream registerPollyPasses() only registers parser callbacks
    // and extension points gated by Polly's private -polly command-line flag.
    // VEX has its own --polly option, so insert Polly explicitly instead of
    // relying on LLVM's global command-line state.
    builder.registerVectorizerStartEPCallback(
        [](llvm::ModulePassManager& modulePassManager,
           llvm::OptimizationLevel level) {
            if (!level.isOptimizingForSpeed())
                return;

            polly::PollyPassOptions options;
            options.enableEnd2End();
            options.enableDefaultOpts();

            llvm::FunctionPassManager functionPassManager;
            functionPassManager.addPass(
                polly::PollyFunctionPass(std::move(options)));

            modulePassManager.addPass(
                llvm::createModuleToFunctionPassAdaptor(
                    std::move(functionPassManager)));
        });
#else
    (void)builder;
#endif
}

bool PollyIntegration::run(llvm::Module& module) {
#if defined(VEX_HAS_POLLY)
    llvm::PassBuilder builder;
    llvm::LoopAnalysisManager loopAnalysisManager;
    llvm::FunctionAnalysisManager functionAnalysisManager;
    llvm::CGSCCAnalysisManager cgsccAnalysisManager;
    llvm::ModuleAnalysisManager moduleAnalysisManager;

    builder.registerModuleAnalyses(moduleAnalysisManager);
    builder.registerCGSCCAnalyses(cgsccAnalysisManager);
    builder.registerFunctionAnalyses(functionAnalysisManager);
    builder.registerLoopAnalyses(loopAnalysisManager);
    builder.crossRegisterProxies(
        loopAnalysisManager,
        functionAnalysisManager,
        cgsccAnalysisManager,
        moduleAnalysisManager);

    polly::PollyPassOptions options;
    options.enableEnd2End();
    options.enableDefaultOpts();

    llvm::FunctionPassManager functionPassManager;
    functionPassManager.addPass(
        polly::PollyFunctionPass(std::move(options)));

    llvm::ModulePassManager modulePassManager;
    modulePassManager.addPass(
        llvm::createModuleToFunctionPassAdaptor(
            std::move(functionPassManager)));
    modulePassManager.run(module, moduleAnalysisManager);
    return true;
#else
    (void)module;
    return false;
#endif
}

} // namespace vex

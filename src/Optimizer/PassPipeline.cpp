
#include "vex/Optimizer/PassPipeline.h"
#include "vex/Optimizer/PollyIntegration.h"

#include "llvm/Analysis/CGSCCPassManager.h"
#include "llvm/Analysis/LoopAnalysisManager.h"
#include "llvm/IR/PassInstrumentation.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"

#include <optional>

namespace vex {

llvm::OptimizationLevel PassPipeline::toLLVMLevel(OptLevel level) {
    switch (level) {
    case OptLevel::O1:
        return llvm::OptimizationLevel::O1;
    case OptLevel::O2:
        return llvm::OptimizationLevel::O2;
    case OptLevel::O3:
        return llvm::OptimizationLevel::O3;
    case OptLevel::Os:
        return llvm::OptimizationLevel::Os;
    case OptLevel::Oz:
        return llvm::OptimizationLevel::Oz;
    case OptLevel::O0:
    default:
        return llvm::OptimizationLevel::O0;
    }
}

bool PassPipeline::run(
    llvm::Module& module,
    OptLevel level,
    bool enablePolly,
    bool enablePGO,
    std::string_view pgoProfile) {

    // PGO is not wired into this pipeline yet. Do not silently report a
    // successful optimized build when the caller explicitly requested it.
    if (enablePGO) {
        (void)pgoProfile;
        return false;
    }

    // Polly's LLVM 22 PassBuilder extension registers pass names through
    // PB.getPassInstrumentationCallbacks(). A default-constructed builder
    // has no callbacks, so Polly dereferences a null pointer during setup.
    // Keep the callbacks alive for the entire PassBuilder lifetime.
    llvm::PassInstrumentationCallbacks passInstrumentationCallbacks;
    llvm::PassBuilder builder(
        /*TM=*/nullptr,
        /*PTO=*/llvm::PipelineTuningOptions(),
        /*PGOOpt=*/std::nullopt,
        &passInstrumentationCallbacks);

    if (enablePolly) {
        if (!PollyIntegration::isAvailable() ||
            !PollyIntegration::registerPasses(builder))
            return false;
    }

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

    llvm::ModulePassManager pipeline =
        builder.buildPerModuleDefaultPipeline(toLLVMLevel(level));

    pipeline.run(module, moduleAnalysisManager);

    return true;
}

bool PassPipeline::runFunctionPasses(
    llvm::Module& module,
    OptLevel level) {
    return run(module, level, false, false, {});
}

bool PassPipeline::runLTOPasses(
    llvm::Module& module,
    OptLevel level) {
    return run(module, level, false, false, {});
}

} // namespace vex

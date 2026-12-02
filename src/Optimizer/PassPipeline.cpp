#include "vex/Optimizer/PassPipeline.h"
#include "vex/Optimizer/PollyIntegration.h"
#include "llvm/IR/PassManager.h"

namespace vex {
llvm::OptimizationLevel PassPipeline::toLLVMLevel(OptLevel level) {
    switch (level) {
    case OptLevel::O1: return llvm::OptimizationLevel::O1;
    case OptLevel::O2: return llvm::OptimizationLevel::O2;
    case OptLevel::O3: return llvm::OptimizationLevel::O3;
    case OptLevel::Os: return llvm::OptimizationLevel::Os;
    case OptLevel::Oz: return llvm::OptimizationLevel::Oz;
    default: return llvm::OptimizationLevel::O0;
    }
}
bool PassPipeline::run(llvm::Module& mod, OptLevel level, bool enablePolly,
                       bool enablePGO, std::string_view pgoProfile) {
    (void)enablePGO; (void)pgoProfile;
    if (level == OptLevel::O0) return false;
    llvm::PassBuilder pb;
    llvm::LoopAnalysisManager lam;
    llvm::FunctionAnalysisManager fam;
    llvm::CGSCCAnalysisManager cgam;
    llvm::ModuleAnalysisManager mam;
    pb.registerModuleAnalyses(mam); pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam); pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    auto mpm = pb.buildPerModuleDefaultPipeline(toLLVMLevel(level));
    mpm.run(mod, mam);
    if (enablePolly && PollyIntegration::isAvailable()) PollyIntegration::run(mod);
    return true;
}
bool PassPipeline::runFunctionPasses(llvm::Module& mod, OptLevel level) {
    return run(mod, level, false, false, {});
}
bool PassPipeline::runLTOPasses(llvm::Module& mod, OptLevel level) {
    return run(mod, level, false, false, {});
}
void PassPipeline::registerPollyPasses(llvm::PassBuilder&) {}
} // namespace vex

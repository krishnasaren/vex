#include "vex/CodeGen/TailCallOptimizer.h"
#include "llvm/IR/Instructions.h"

namespace vex {

bool TailCallOptimizer::isSelfRecursiveTailCall(llvm::CallInst* call,
                                                 llvm::Function* fn) {
    return call && fn && call->getCalledFunction() == fn &&
           call->getNextNode() && llvm::isa<llvm::ReturnInst>(call->getNextNode());
}

bool TailCallOptimizer::isEligible(llvm::CallInst* call) {
    if (!call || call->isMustTailCall()) return false;
    auto* fn = call->getFunction();
    if (!fn || call->getType()->isTokenTy()) return false;
    return isSelfRecursiveTailCall(call, fn);
}

void TailCallOptimizer::markTailCall(llvm::CallInst* call) {
    call->setTailCallKind(llvm::CallInst::TCK_MustTail);
}

bool TailCallOptimizer::run(llvm::Module& mod) {
    bool changed = false;
    for (llvm::Function& fn : mod) {
        for (llvm::BasicBlock& block : fn) {
            for (auto it = block.begin(); it != block.end(); ++it) {
                auto* call = llvm::dyn_cast<llvm::CallInst>(&*it);
                if (isEligible(call)) {
                    markTailCall(call);
                    changed = true;
                }
            }
        }
    }
    return changed;
}

} // namespace vex

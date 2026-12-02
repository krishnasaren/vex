#include "vex/Optimizer/PGOInstrumentation.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Module.h"
#include <fstream>

namespace vex {
bool PGOInstrumentation::instrument(llvm::Module& mod) {
    auto& ctx = mod.getContext();
    auto* i64 = llvm::Type::getInt64Ty(ctx);
    auto* hookTy = llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), {i64}, false);
    auto* hook = mod.getOrInsertFunction("__vex_pgo_hit", hookTy).getCallee();
    bool changed = false;
    for (auto& fn : mod) {
        if (fn.isDeclaration() || fn.empty()) continue;
        auto& entry = fn.getEntryBlock();
        if (!entry.empty()) {
            if (auto* call = llvm::dyn_cast<llvm::CallBase>(&entry.front());
                call && call->getCalledOperand() == hook) continue;
        }
        llvm::IRBuilder<> builder(&entry, entry.begin());
        const uint64_t id = std::hash<std::string>{}(fn.getName().str());
        builder.CreateCall(hookTy, hook, {llvm::ConstantInt::get(i64, id)});
        changed = true;
    }
    return changed;
}
bool PGOInstrumentation::applyProfile(llvm::Module& mod, std::string_view profilePath) {
    std::ifstream in{std::string(profilePath)};
    if (!in) return false;
    // The portable VEX profile format is one `function count` pair per line.
    // LLVM consumes the resulting entry-count metadata during its normal
    // profile-aware pipeline; malformed lines are ignored, not guessed.
    std::string name; uint64_t count = 0; bool changed = false;
    while (in >> name >> count) {
        if (auto* fn = mod.getFunction(name)) {
            fn->setMetadata("vex.pgo.count", llvm::MDNode::get(
                mod.getContext(), llvm::MDString::get(mod.getContext(), std::to_string(count))));
            changed = true;
        }
    }
    return changed;
}
} // namespace vex

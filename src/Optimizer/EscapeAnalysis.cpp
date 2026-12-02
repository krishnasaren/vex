#include "vex/Optimizer/EscapeAnalysis.h"
namespace vex {
bool EscapeAnalysis::runOnFunction(IRFunction& fn) {
    escaped_.clear();
    for (const auto& block : fn.blocks()) {
        for (const auto& instr : block->instrs()) {
            if (instr->kind() != IRInstrKind::Alloca) continue;
            if (valueEscapes(instr.get(), 0)) escaped_.insert(instr.get());
        }
    }
    return false;
}
bool EscapeAnalysis::escapes(const IRValue* alloca) const {
    return escaped_.find(alloca) != escaped_.end();
}
bool EscapeAnalysis::valueEscapes(const IRValue* value, int depth) const {
    if (!value || depth > 16) return true;
    const auto* instr = dynamic_cast<const IRInstr*>(value);
    if (!instr) return false;
    for (const auto& block : instr->parent()->parent()->blocks()) {
        for (const auto& use : block->instrs()) {
            if (auto* store = dynamic_cast<const IRStoreInstr*>(use.get()))
                if (store->val() == value) return true;
            if (auto* call = dynamic_cast<const IRCallInstr*>(use.get()))
                for (auto* arg : call->args()) if (arg == value) return true;
        }
    }
    return false;
}
} // namespace vex

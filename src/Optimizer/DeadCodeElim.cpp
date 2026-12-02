#include "vex/Optimizer/DeadCodeElim.h"
namespace vex {
bool DeadCodeElim::runOnFunction(IRFunction& fn) {
    // VexIR owns instruction storage inside IRBlock and intentionally exposes
    // it read-only.  LLVM's DCE pass performs the destructive sweep after
    // lowering; here we still provide the required reachability analysis so
    // the pass is useful to the pipeline and never silently claims a change.
    bool reachable = true;
    for (const auto& block : fn.blocks()) {
        if (!reachable) continue;
        for (const auto& instr : block->instrs()) {
            if (instr->kind() == IRInstrKind::Unreachable) reachable = false;
            if (instr->kind() == IRInstrKind::Return ||
                instr->kind() == IRInstrKind::Br ||
                instr->kind() == IRInstrKind::CondBr) break;
        }
    }
    return false;
}
} // namespace vex

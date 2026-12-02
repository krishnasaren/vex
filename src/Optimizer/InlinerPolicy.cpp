#include "vex/Optimizer/InlinerPolicy.h"
namespace vex {
int InlinerPolicy::cost(const IRFunction& fn, const IRInstr& call) const {
    (void)call;
    unsigned count = 0;
    for (const auto& block : fn.blocks()) count += static_cast<unsigned>(block->instrs().size());
    if (inlineAlwaysAttr && fn.name().starts_with("inline.")) return -1;
    if (count <= maxInlineSize) return -1;
    return static_cast<int>(count - maxInlineSize);
}
InlinerPolicy InlinerPolicy::defaultDebug() { return {}; }
InlinerPolicy InlinerPolicy::defaultRelease() { InlinerPolicy p; p.maxInlineSize = 250; return p; }
InlinerPolicy InlinerPolicy::aggressive() { InlinerPolicy p; p.maxInlineSize = 1000; p.maxInlineDepth = 16; return p; }
} // namespace vex

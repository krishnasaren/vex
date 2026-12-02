#include "vex/IR/IRVerifier.h"
namespace vex {
bool IRVerifier::verify(const IRModule& mod) {
    ok_ = true;
    for (auto& fn : mod.functions())
        if (!verifyFunction(*fn)) return false;
    return ok_;
}
bool IRVerifier::verifyFunction(const IRFunction& fn) {
    if (fn.blocks().empty()) {
        error("function has no basic blocks");
        return false;
    }
    for (auto& blk : fn.blocks())
        if (!verifyBlock(*blk)) return false;
    return ok_;
}
bool IRVerifier::verifyBlock(const IRBlock& blk) {
    bool sawTerminator = false;
    for (const auto& instr : blk.instrs()) {
        if (!instr || !verifyInstr(*instr)) return false;
        const auto k = instr->kind();
        const bool terminator = k == IRInstrKind::Return || k == IRInstrKind::Br ||
                                k == IRInstrKind::CondBr || k == IRInstrKind::Unreachable;
        if (sawTerminator) { error("instruction follows block terminator", instr.get()); return false; }
        if (terminator) sawTerminator = true;
    }
    if (!sawTerminator) { error("basic block has no terminator"); return false; }
    return ok_;
}
bool IRVerifier::verifyInstr(const IRInstr& instr) {
    if (!checkOperandTypes(instr)) return false;
    if (instr.kind() == IRInstrKind::Phi &&
        (!instr.parent() || !checkPhiPredecessors(instr, *instr.parent()))) return false;
    return ok_;
}
void IRVerifier::error(std::string_view msg, const IRInstr*) {
    fprintf(stderr, "IR verification error: %.*s\n", (int)msg.size(), msg.data());
    ok_ = false;
}
bool IRVerifier::checkTerminator(const IRBlock& blk) { return blk.hasTerminator(); }
bool IRVerifier::checkPhiPredecessors(const IRInstr& instr, const IRBlock&) {
    const auto& phi = static_cast<const IRPhiInstr&>(instr);
    if (phi.incoming().empty()) { error("phi has no incoming values", &instr); return false; }
    for (const auto& [value, block] : phi.incoming()) {
        if (!value || !block) { error("phi has a null incoming edge", &instr); return false; }
    }
    return true;
}
bool IRVerifier::checkOperandTypes(const IRInstr& instr) {
    auto require = [&](bool condition, std::string_view message) {
        if (!condition) error(message, &instr);
        return condition;
    };
    switch (instr.kind()) {
    case IRInstrKind::Return:
        return require(!static_cast<const IRReturnInstr&>(instr).value() ||
                       static_cast<const IRReturnInstr&>(instr).value()->kind() != IRValueKind::Block,
                       "return has invalid value");
    case IRInstrKind::Br:
        return require(static_cast<const IRBrInstr&>(instr).target() != nullptr, "branch has no target");
    case IRInstrKind::CondBr: {
        const auto& b = static_cast<const IRCondBrInstr&>(instr);
        return require(b.cond() && b.thenBB() && b.elseBB(), "conditional branch has a null operand");
    }
    case IRInstrKind::Store: {
        const auto& s = static_cast<const IRStoreInstr&>(instr);
        return require(s.ptr() && s.val(), "store has a null operand");
    }
    case IRInstrKind::Load:
        return require(static_cast<const IRLoadInstr&>(instr).ptr() != nullptr, "load has no pointer");
    case IRInstrKind::Call: {
        const auto& c = static_cast<const IRCallInstr&>(instr);
        return require(c.hasNamedCallee() ? !c.calleeName().empty() : c.calleeVal() != nullptr,
                       "call has no callee");
    }
    case IRInstrKind::BinOp: {
        const auto& b = static_cast<const IRBinOpInstr&>(instr);
        return require(b.lhs() && b.rhs(), "binary operation has a null operand");
    }
    case IRInstrKind::UnaryOp:
        return require(static_cast<const IRUnaryOpInstr&>(instr).operand() != nullptr,
                       "unary operation has no operand");
    case IRInstrKind::Cmp: {
        const auto& c = static_cast<const IRCmpInstr&>(instr);
        return require(c.lhs() && c.rhs(), "comparison has a null operand");
    }
    default: return true;
    }
}
}

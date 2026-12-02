#include "vex/IR/IRDumper.h"
#include <iomanip>

namespace vex {

void IRDumper::dump(const IRModule& mod) {
    out_ << "; VexIR Module: " << mod.name() << "\n\n";
    for (const auto& global : mod.globals()) {
        out_ << "global " << global->debugName() << "\n";
    }
    if (!mod.globals().empty()) out_ << "\n";
    for (const auto& fn : mod.functions()) dump(*fn);
}

void IRDumper::dump(const IRFunction& fn) {
    out_ << "fn " << fn.name() << "(";
    for (size_t i = 0; i < fn.params().size(); ++i) {
        if (i) out_ << ", ";
        out_ << fn.params()[i]->debugName();
    }
    out_ << ") {\n";
    for (const auto& block : fn.blocks()) dump(*block);
    out_ << "}\n\n";
}

void IRDumper::dump(const IRBlock& blk) {
    out_ << blk.label() << ":\n";
    for (const auto& instr : blk.instrs()) dump(*instr);
}

void IRDumper::dump(const IRInstr& instr) {
    out_ << "  ";
    instr.dump(out_);
}

void IRDumper::dump(const IRValue& val) { out_ << val.debugName(); }

void IRDumper::dump(const IRType& ty) { out_ << ty.toString(); }

std::string IRDumper::nameOf(const IRValue* value) {
    if (!value) return "<null>";
    auto it = names_.find(value);
    if (it != names_.end()) return it->second;
    auto name = value->debugName();
    names_.emplace(value, name);
    return name;
}

std::string IRDumper::typeStr(const IRType* type) {
    return type ? type->toString() : "<unknown>";
}

} // namespace vex
#include "vex/IR/IRDumper.h"
namespace vex {}

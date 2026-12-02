#include "vex/CodeGen/AtomicEmitter.h"
#include <algorithm>

namespace vex {

llvm::Value* AtomicEmitter::emitAtomicLoad(llvm::Value* ptr,
                                           llvm::AtomicOrdering order) {
    // LLVM 17 uses opaque pointers, so the pointee type is not recoverable
    // from `ptr`.  AtomicEmitter currently has no typed-load call sites; keep
    // this legacy entry point well-formed and use the byte representation as
    // its conservative fallback. Typed users should pass through IRBuilder.
    if (!ptr || !ptr->getType()->isPointerTy()) return nullptr;
    auto* load = builder_.CreateLoad(llvm::Type::getInt8Ty(builder_.getContext()), ptr);
    load->setAtomic(order);
    return load;
}

void AtomicEmitter::emitAtomicStore(llvm::Value* ptr, llvm::Value* val,
                                    llvm::AtomicOrdering order) {
    auto* store = builder_.CreateStore(val, ptr);
    store->setAtomic(order);
}

llvm::Value* AtomicEmitter::emitAtomicRMW(llvm::AtomicRMWInst::BinOp op,
                                          llvm::Value* ptr, llvm::Value* val,
                                          llvm::AtomicOrdering order) {
    return builder_.CreateAtomicRMW(op, ptr, val, llvm::MaybeAlign(), order);
}

llvm::Value* AtomicEmitter::emitCmpXchg(llvm::Value* ptr, llvm::Value* cmp,
                                        llvm::Value* newVal,
                                        llvm::AtomicOrdering success,
                                        llvm::AtomicOrdering failure) {
    return builder_.CreateAtomicCmpXchg(ptr, cmp, newVal, llvm::MaybeAlign(),
                                         success, failure);
}

void AtomicEmitter::emitFence(llvm::AtomicOrdering order) {
    builder_.CreateFence(order);
}

llvm::AtomicOrdering AtomicEmitter::orderFromString(std::string_view s) {
    if (s == "relaxed") return llvm::AtomicOrdering::Monotonic;
    if (s == "acquire") return llvm::AtomicOrdering::Acquire;
    if (s == "release") return llvm::AtomicOrdering::Release;
    if (s == "acq_rel" || s == "acquire_release")
        return llvm::AtomicOrdering::AcquireRelease;
    if (s == "seq_cst" || s == "sequentially_consistent")
        return llvm::AtomicOrdering::SequentiallyConsistent;
    return llvm::AtomicOrdering::SequentiallyConsistent;
}

} // namespace vex

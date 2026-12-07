#include "vex/CodeGen/IntrinsicEmitter.h"

namespace vex {

llvm::Value* IntrinsicEmitter::emit(llvm::Intrinsic::ID id,
                                    std::vector<llvm::Value*> args,
                                    std::string_view name) {
    std::vector<llvm::Type*> types;
    types.reserve(args.size());
    for (auto* arg : args) types.push_back(arg->getType());
    llvm::Function* fn = llvm::Intrinsic::getOrInsertDeclaration(&mod_, id, types);
    auto* call = builder_.CreateCall(fn, args);
    if (!name.empty()) call->setName(llvm::StringRef(name.data(), name.size()));
    return call;
}

llvm::Value* IntrinsicEmitter::emitMemCpy(llvm::Value* dst, llvm::Value* src,
                                          llvm::Value* len, unsigned align) {
    builder_.CreateMemCpy(dst, llvm::Align(align), src, llvm::Align(align), len);
    return dst;
}

llvm::Value* IntrinsicEmitter::emitMemSet(llvm::Value* ptr, llvm::Value* val,
                                          llvm::Value* len, unsigned align) {
    builder_.CreateMemSet(ptr, val, len, llvm::Align(align));
    return ptr;
}

llvm::Value* IntrinsicEmitter::emitMathSqrt(llvm::Value* x) { return emit(llvm::Intrinsic::sqrt, {x}); }
llvm::Value* IntrinsicEmitter::emitMathAbs(llvm::Value* x) { return emit(llvm::Intrinsic::fabs, {x}); }
llvm::Value* IntrinsicEmitter::emitMathPow(llvm::Value* base, llvm::Value* exp) { return emit(llvm::Intrinsic::pow, {base, exp}); }
llvm::Value* IntrinsicEmitter::emitMathFloor(llvm::Value* x) { return emit(llvm::Intrinsic::floor, {x}); }
llvm::Value* IntrinsicEmitter::emitMathCeil(llvm::Value* x) { return emit(llvm::Intrinsic::ceil, {x}); }
llvm::Value* IntrinsicEmitter::emitBitReverse(llvm::Value* x) { return emit(llvm::Intrinsic::bitreverse, {x}); }
llvm::Value* IntrinsicEmitter::emitPopCount(llvm::Value* x) { return emit(llvm::Intrinsic::ctpop, {x}); }
llvm::Value* IntrinsicEmitter::emitCLZ(llvm::Value* x, bool undef) {
    auto* flag = llvm::ConstantInt::get(llvm::Type::getInt1Ty(mod_.getContext()), undef);
    return emit(llvm::Intrinsic::ctlz, {x, flag});
}
llvm::Value* IntrinsicEmitter::emitCTZ(llvm::Value* x, bool undef) {
    auto* flag = llvm::ConstantInt::get(llvm::Type::getInt1Ty(mod_.getContext()), undef);
    return emit(llvm::Intrinsic::cttz, {x, flag});
}
llvm::Value* IntrinsicEmitter::emitSAddOverflow(llvm::Value* a, llvm::Value* b) { return emit(llvm::Intrinsic::sadd_with_overflow, {a, b}); }
llvm::Value* IntrinsicEmitter::emitSSubOverflow(llvm::Value* a, llvm::Value* b) { return emit(llvm::Intrinsic::ssub_with_overflow, {a, b}); }
llvm::Value* IntrinsicEmitter::emitSMulOverflow(llvm::Value* a, llvm::Value* b) { return emit(llvm::Intrinsic::smul_with_overflow, {a, b}); }

} // namespace vex

#include "vex/CodeGen/SIMDEmitter.h"

namespace vex {

llvm::Value* SIMDEmitter::emitSplat(llvm::Value* scalar, unsigned lanes) {
    auto* vecTy = llvm::FixedVectorType::get(scalar->getType(), lanes);
    return builder_.CreateVectorSplat(lanes, scalar);
}
llvm::Value* SIMDEmitter::emitVectorAdd(llvm::Value* a, llvm::Value* b) { return builder_.CreateAdd(a, b); }
llvm::Value* SIMDEmitter::emitVectorSub(llvm::Value* a, llvm::Value* b) { return builder_.CreateSub(a, b); }
llvm::Value* SIMDEmitter::emitVectorMul(llvm::Value* a, llvm::Value* b) { return builder_.CreateMul(a, b); }
llvm::Value* SIMDEmitter::emitVectorDiv(llvm::Value* a, llvm::Value* b) {
    return a->getType()->getScalarType()->isFloatingPointTy()
        ? builder_.CreateFDiv(a, b) : builder_.CreateUDiv(a, b);
}
llvm::Value* SIMDEmitter::emitHorizontalSum(llvm::Value* v) {
    auto* vecTy = llvm::cast<llvm::VectorType>(v->getType());
    unsigned lanes = vecTy->getElementCount().getKnownMinValue();
    llvm::Value* result = builder_.CreateExtractElement(
        v, llvm::ConstantInt::get(llvm::Type::getInt32Ty(v->getContext()), 0));
    for (unsigned i = 1; i < lanes; ++i) {
        auto* idx = llvm::ConstantInt::get(llvm::Type::getInt32Ty(v->getContext()), i);
        auto* elem = builder_.CreateExtractElement(v, idx);
        result = result->getType()->isFloatingPointTy()
            ? builder_.CreateFAdd(result, elem) : builder_.CreateAdd(result, elem);
    }
    return result;
}
llvm::Value* SIMDEmitter::emitShuffle(llvm::Value* a, llvm::Value* b,
                                       std::vector<int> mask) {
    llvm::SmallVector<int, 16> indices(mask.begin(), mask.end());
    return builder_.CreateShuffleVector(a, b, indices);
}
llvm::Value* SIMDEmitter::emitExtractElement(llvm::Value* v, unsigned idx) {
    return builder_.CreateExtractElement(v, llvm::ConstantInt::get(
        llvm::Type::getInt32Ty(v->getContext()), idx));
}
llvm::Value* SIMDEmitter::emitInsertElement(llvm::Value* v, llvm::Value* elem,
                                            unsigned idx) {
    return builder_.CreateInsertElement(v, elem, llvm::ConstantInt::get(
        llvm::Type::getInt32Ty(v->getContext()), idx));
}

} // namespace vex

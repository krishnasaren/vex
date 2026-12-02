#include "vex/CodeGen/ConstantEmitter.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"

namespace vex {

llvm::Constant* ConstantEmitter::emit(const ComptimeValue& val, llvm::Type* ty) {
    if (val.isInt()) return emitInt(val.asInt(), ty && ty->isIntegerTy()
        ? ty->getIntegerBitWidth() : 64);
    if (val.isFloat()) return emitFloat(val.asFloat(), ty && ty->isFloatTy() ? 32 : 64);
    if (val.isBool()) return emitBool(val.asBool());
    if (val.isString()) return emitString(val.asString());
    if (val.isArray()) {
        llvm::Type* elemTy = ty && ty->isArrayTy() ? ty->getArrayElementType()
                                                   : llvm::Type::getInt64Ty(mod_.getContext());
        return emitArray(std::get<ComptimeValue::ArrayVal>(val.data), elemTy);
    }
    return ty ? emitZeroInit(ty) : nullptr;
}

llvm::Constant* ConstantEmitter::emitInt(int64_t v, unsigned bits, bool isSigned) {
    return llvm::ConstantInt::get(llvm::Type::getIntNTy(mod_.getContext(), bits),
                                  static_cast<uint64_t>(v), isSigned);
}
llvm::Constant* ConstantEmitter::emitFloat(double v, unsigned bits) {
    llvm::Type* ty = bits == 32 ? llvm::Type::getFloatTy(mod_.getContext())
                                : llvm::Type::getDoubleTy(mod_.getContext());
    return llvm::ConstantFP::get(ty, v);
}
llvm::Constant* ConstantEmitter::emitBool(bool v) {
    return llvm::ConstantInt::get(llvm::Type::getInt1Ty(mod_.getContext()), v);
}
llvm::Constant* ConstantEmitter::emitString(std::string_view s) {
    return llvm::ConstantDataArray::getString(
        mod_.getContext(), llvm::StringRef(s.data(), s.size()), true);
}
llvm::Constant* ConstantEmitter::emitNull(llvm::PointerType* ty) {
    return llvm::ConstantPointerNull::get(ty);
}
llvm::Constant* ConstantEmitter::emitArray(const std::vector<ComptimeValue>& elems,
                                           llvm::Type* elemTy) {
    std::vector<llvm::Constant*> values;
    values.reserve(elems.size());
    for (const auto& elem : elems) values.push_back(emit(elem, elemTy));
    return llvm::ConstantArray::get(llvm::ArrayType::get(elemTy, values.size()), values);
}
llvm::Constant* ConstantEmitter::emitZeroInit(llvm::Type* ty) {
    return llvm::Constant::getNullValue(ty);
}

} // namespace vex

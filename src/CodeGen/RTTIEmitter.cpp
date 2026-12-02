#include "vex/CodeGen/RTTIEmitter.h"
#include "vex/AST/Type.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include <functional>
#include <string>

namespace vex {

static std::string typeName(TypeNode* ty) {
    if (!ty) return "void";
    if (ty->is(ASTNodeKind::NamedType))
        return std::string(static_cast<NamedType*>(ty)->name);
    return "vex.type." + std::to_string(static_cast<unsigned>(ty->kind()));
}

llvm::Constant* RTTIEmitter::emitTypeName(TypeNode* ty) {
    const std::string name = typeName(ty);
    return llvm::ConstantDataArray::getString(
        mod_.getContext(), llvm::StringRef(name), true);
}

llvm::GlobalVariable* RTTIEmitter::emitTypeId(TypeNode* ty) {
    const std::string name = typeName(ty);
    const std::string globalName = "__vex_typeid_" +
                                   std::to_string(std::hash<std::string>{}(name));
    if (auto* existing = mod_.getGlobalVariable(globalName)) return existing;
    auto* value = llvm::ConstantInt::get(llvm::Type::getInt64Ty(mod_.getContext()),
                                         std::hash<std::string>{}(name));
    auto* global = new llvm::GlobalVariable(
        mod_, value->getType(), true, llvm::GlobalValue::InternalLinkage,
        value, globalName);
    return global;
}

llvm::Constant* RTTIEmitter::emitSizeOf(llvm::Type* ty) {
    return llvm::ConstantInt::get(llvm::Type::getInt64Ty(mod_.getContext()),
                                  mod_.getDataLayout().getTypeAllocSize(ty));
}

llvm::Constant* RTTIEmitter::emitAlignOf(llvm::Type* ty) {
    return llvm::ConstantInt::get(llvm::Type::getInt64Ty(mod_.getContext()),
                                  mod_.getDataLayout().getABITypeAlign(ty).value());
}

llvm::GlobalVariable* RTTIEmitter::getTypeInfo(TypeNode* ty) {
    void* key = ty;
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;

    auto* name = emitTypeName(ty);
    auto* nameGlobal = new llvm::GlobalVariable(
        mod_, name->getType(), true, llvm::GlobalValue::PrivateLinkage,
        name, "__vex_typename");
    auto* namePtr = llvm::ConstantExpr::getPointerCast(nameGlobal,
        llvm::PointerType::getUnqual(mod_.getContext()));
    auto* infoTy = llvm::StructType::get(
        mod_.getContext(), {llvm::Type::getInt64Ty(mod_.getContext()),
                            namePtr->getType(), llvm::Type::getInt64Ty(mod_.getContext()),
                            llvm::Type::getInt64Ty(mod_.getContext())});
    auto* typeIdGlobal = emitTypeId(ty);
    auto* init = llvm::ConstantStruct::get(infoTy, {
        typeIdGlobal->getInitializer(),
        namePtr, llvm::ConstantInt::get(llvm::Type::getInt64Ty(mod_.getContext()), 0),
        llvm::ConstantInt::get(llvm::Type::getInt64Ty(mod_.getContext()), 0)});
    auto* global = new llvm::GlobalVariable(
        mod_, infoTy, true, llvm::GlobalValue::InternalLinkage, init,
        "__vex_type_info_" + std::to_string(reinterpret_cast<uintptr_t>(ty)));
    cache_[key] = global;
    return global;
}

} // namespace vex

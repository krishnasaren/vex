#include "vex/CodeGen/LLVMDebugInfo.h"
#include "vex/CodeGen/LLVMTypeMapper.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/IR/Function.h"
#include "llvm/ADT/SmallVector.h"

namespace vex {

LLVMDebugInfoEmitter::LLVMDebugInfoEmitter(llvm::Module& mod,
                                           LLVMTypeMapper& typeMap,
                                           std::string_view producer)
    : builder_(mod), typeMap_(typeMap) {
    file_ = builder_.createFile("<vex>", ".");
    cu_ = builder_.createCompileUnit(llvm::dwarf::DW_LANG_C, file_,
                                     llvm::StringRef(producer.data(), producer.size()),
                                     false, "", 0);
}

void LLVMDebugInfoEmitter::finalize() { builder_.finalize(); }

llvm::DIFile* LLVMDebugInfoEmitter::createFile(std::string_view filename,
                                               std::string_view dir) {
    file_ = builder_.createFile(
        llvm::StringRef(filename.data(), filename.size()),
        llvm::StringRef(dir.data(), dir.size()));
    return file_;
}

llvm::DISubprogram* LLVMDebugInfoEmitter::createFunction(FnDecl* fn,
                                                         llvm::Function* llvmFn) {
    if (!fn || !llvmFn || !cu_) return nullptr;
    auto* voidTy = builder_.createBasicType("void", 0, llvm::dwarf::DW_ATE_address);
    llvm::SmallVector<llvm::Metadata*, 1> types;
    types.push_back(voidTy);
    auto* subTy = builder_.createSubroutineType(builder_.getOrCreateTypeArray(types));
    auto* sub = builder_.createFunction(
        cu_, llvm::StringRef(fn->name.data(), fn->name.size()),
        llvm::StringRef(fn->name.data(), fn->name.size()), file_,
        fn->location().line(), subTy, fn->location().line(),
        llvm::DINode::FlagPrototyped,
        llvm::DISubprogram::SPFlagDefinition);
    llvmFn->setSubprogram(sub);
    return sub;
}

llvm::DIType* LLVMDebugInfoEmitter::mapBuiltinType(std::string_view name) {
    if (name == "void")
        return builder_.createBasicType("void", 0, llvm::dwarf::DW_ATE_address);
    unsigned bits = name == "bool" ? 1 :
                    (name == "i8" || name == "u8" ? 8 :
                     (name == "i16" || name == "u16" ? 16 :
                      (name == "i32" || name == "u32" ? 32 : 64)));
    auto encoding = name == "bool" ? llvm::dwarf::DW_ATE_boolean
                                    : llvm::dwarf::DW_ATE_signed;
    return builder_.createBasicType(llvm::StringRef(name.data(), name.size()),
                                    bits, encoding);
}

llvm::DIType* LLVMDebugInfoEmitter::createType(TypeNode* ty) {
    if (!ty) return mapBuiltinType("void");
    if (ty->is(ASTNodeKind::NamedType))
        return mapBuiltinType(static_cast<NamedType*>(ty)->name);
    return builder_.createBasicType("vex.type", 0, llvm::dwarf::DW_ATE_address);
}

llvm::DILocalVariable* LLVMDebugInfoEmitter::createLocalVar(
    std::string_view name, TypeNode* ty, unsigned line, llvm::DIScope* scope) {
    if (!scope) scope = cu_;
    return builder_.createAutoVariable(
        scope, llvm::StringRef(name.data(), name.size()), file_, line,
        createType(ty), true);
}

void LLVMDebugInfoEmitter::setLocation(llvm::IRBuilder<>& b,
                                       SourceLocation loc,
                                       llvm::DIScope* scope) {
    if (!loc.isValid() || !scope) return;
    b.SetCurrentDebugLocation(llvm::DILocation::get(
        b.getContext(), loc.line(), loc.col(), scope));
}

} // namespace vex

#include "vex/CodeGen/ABI.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include <memory>

namespace vex {

static ABIArgInfo classify(llvm::Type* ty) {
    ABIArgInfo info;
    if (!ty || ty->isVoidTy()) {
        info.kind = ABIArgKind::Ignore;
        return info;
    }
    if (ty->isIntegerTy() || ty->isPointerTy() || ty->isFloatingPointTy()) {
        info.kind = ABIArgKind::Direct;
        info.inReg = ty->isIntegerTy() && ty->getIntegerBitWidth() <= 64;
        return info;
    }
    // Keep aggregates indirect until a target-specific ABI classifies them.
    info.kind = ABIArgKind::Indirect;
    info.align = 8;
    return info;
}

ABIArgInfo SysVx86_64ABI::classifyReturnType(llvm::Type* ty) const { return classify(ty); }
ABIArgInfo SysVx86_64ABI::classifyArgType(llvm::Type* ty) const { return classify(ty); }
ABIArgInfo Win64ABI::classifyReturnType(llvm::Type* ty) const { return classify(ty); }
ABIArgInfo Win64ABI::classifyArgType(llvm::Type* ty) const { return classify(ty); }
ABIArgInfo AAPCS64ABI::classifyReturnType(llvm::Type* ty) const { return classify(ty); }
ABIArgInfo AAPCS64ABI::classifyArgType(llvm::Type* ty) const { return classify(ty); }
ABIArgInfo WasmABI::classifyReturnType(llvm::Type* ty) const { return classify(ty); }
ABIArgInfo WasmABI::classifyArgType(llvm::Type* ty) const { return classify(ty); }

template <typename T>
static llvm::FunctionType* applySimpleABI(llvm::FunctionType* ft,
                                           std::vector<ABIArgInfo>& infos) {
    (void)sizeof(T);
    infos.clear();
    for (llvm::Type* arg : ft->params()) infos.push_back(classify(arg));
    return ft;
}

llvm::FunctionType* SysVx86_64ABI::applyABI(llvm::FunctionType* ft,
                                             std::vector<ABIArgInfo>& infos) const {
    return applySimpleABI<SysVx86_64ABI>(ft, infos);
}
llvm::FunctionType* Win64ABI::applyABI(llvm::FunctionType* ft,
                                        std::vector<ABIArgInfo>& infos) const {
    return applySimpleABI<Win64ABI>(ft, infos);
}
llvm::FunctionType* AAPCS64ABI::applyABI(llvm::FunctionType* ft,
                                          std::vector<ABIArgInfo>& infos) const {
    return applySimpleABI<AAPCS64ABI>(ft, infos);
}
llvm::FunctionType* WasmABI::applyABI(llvm::FunctionType* ft,
                                       std::vector<ABIArgInfo>& infos) const {
    return applySimpleABI<WasmABI>(ft, infos);
}

std::unique_ptr<ABIInfo> createABIForTriple(std::string_view triple) {
    if (triple.find("wasm") != std::string_view::npos)
        return std::make_unique<WasmABI>();
    if (triple.find("aarch64") != std::string_view::npos ||
        triple.find("arm64") != std::string_view::npos)
        return std::make_unique<AAPCS64ABI>();
    if (triple.find("windows") != std::string_view::npos ||
        triple.find("mingw") != std::string_view::npos)
        return std::make_unique<Win64ABI>();
    return std::make_unique<SysVx86_64ABI>();
}

} // namespace vex

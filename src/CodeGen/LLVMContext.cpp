#include "vex/CodeGen/LLVMContext.h"

namespace vex {

LLVMContextWrapper::LLVMContextWrapper()
    : ctx_(std::make_unique<llvm::LLVMContext>()) {}

LLVMContextWrapper::~LLVMContextWrapper() = default;

std::unique_ptr<llvm::Module> LLVMContextWrapper::createModule(
    std::string_view name, std::string_view triple) {
    auto module = std::make_unique<llvm::Module>(
        llvm::StringRef(name.data(), name.size()), *ctx_);
    module->setTargetTriple(llvm::StringRef(triple.data(), triple.size()));
    return module;
}

} // namespace vex

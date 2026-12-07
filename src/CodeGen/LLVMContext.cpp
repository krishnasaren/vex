
#include "vex/CodeGen/LLVMContext.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/TargetParser/Triple.h"

#include <memory>
#include <string>

namespace vex {

LLVMContextWrapper::LLVMContextWrapper()
    : ctx_(std::make_unique<llvm::LLVMContext>()) {}

LLVMContextWrapper::~LLVMContextWrapper() = default;

std::unique_ptr<llvm::Module> LLVMContextWrapper::createModule(
    std::string_view name,
    std::string_view triple) {

    auto module = std::make_unique<llvm::Module>(
        llvm::StringRef(name.data(), name.size()),
        *ctx_
    );

    if (!triple.empty()) {
        module->setTargetTriple(
            llvm::Triple(std::string(triple))
        );
    }

    return module;
}

} // namespace vex

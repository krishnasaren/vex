
#include "vex/Linker/ObjectEmitter.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/IR/LegacyPassManager.h"

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>

namespace vex {
namespace {

void initializeLLVMTargets() {
    static std::once_flag initializationFlag;

    std::call_once(initializationFlag, [] {
        llvm::InitializeAllTargetInfos();
        llvm::InitializeAllTargets();
        llvm::InitializeAllTargetMCs();
        llvm::InitializeAllAsmPrinters();
        llvm::InitializeAllAsmParsers();
    });
}

} // namespace

bool ObjectEmitter::setupTargetMachine(
    llvm::Module& mod,
    std::unique_ptr<llvm::TargetMachine>& tm) {

    initializeLLVMTargets();

    std::string targetTriple;

    if (!mod.getTargetTriple().empty()) {
        targetTriple = mod.getTargetTriple().str();
    } else if (!opts_.target.empty()) {
        targetTriple = opts_.target;
    } else {
        targetTriple = llvm::sys::getDefaultTargetTriple();
    }

    llvm::Triple triple(targetTriple);

    std::string error;
    const llvm::Target* target =
        llvm::TargetRegistry::lookupTarget(triple, error);

    if (!target) {
        llvm::errs()
            << "vex: error: cannot initialize target '"
            << targetTriple << "': " << error << '\n';
        return false;
    }

    llvm::TargetOptions targetOptions;

    tm.reset(target->createTargetMachine(
        triple,
        "generic",
        "",
        targetOptions,
        llvm::Reloc::PIC_,
        std::nullopt,
        llvm::CodeGenOptLevel::Default
    ));

    if (!tm) {
        llvm::errs()
            << "vex: error: target machine creation failed for '"
            << targetTriple << "'\n";
        return false;
    }

    mod.setTargetTriple(tm->getTargetTriple());
    mod.setDataLayout(tm->createDataLayout());

    return true;
}

bool ObjectEmitter::emit(
    llvm::Module& mod,
    std::string_view outputPath) {

    if (outputPath.empty()) {
        llvm::errs() << "vex: error: object output path is empty\n";
        return false;
    }

    std::unique_ptr<llvm::TargetMachine> targetMachine;

    if (!setupTargetMachine(mod, targetMachine))
        return false;

    std::error_code error;

    llvm::raw_fd_ostream output(
        std::string(outputPath),
        error,
        llvm::sys::fs::OF_None
    );

    if (error) {
        llvm::errs()
            << "vex: error: cannot create object file '"
            << outputPath << "': " << error.message() << '\n';
        return false;
    }

    llvm::legacy::PassManager passes;

    if (targetMachine->addPassesToEmitFile(
            passes,
            output,
            nullptr,
            llvm::CodeGenFileType::ObjectFile)) {
        llvm::errs()
            << "vex: error: target cannot emit object files\n";
        return false;
    }

    passes.run(mod);
    output.flush();

    if (output.has_error()) {
        llvm::errs()
            << "vex: error: writing object file failed: "
            << outputPath << '\n';
        return false;
    }

    return true;
}

} // namespace vex

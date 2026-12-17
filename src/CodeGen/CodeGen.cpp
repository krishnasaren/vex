
#include "vex/CodeGen/CodeGen.h"
#include "vex/CodeGen/Gen.h"
#include "vex/CodeGen/LLVMEmitter.h"
#include "vex/Optimizer/PassPipeline.h"
#include "vex/Optimizer/OptLevel.h"

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IR/PassManager.h"
#include "llvm/IR/LegacyPassManager.h"

#include "llvm/Analysis/CGSCCPassManager.h"
#include "llvm/Analysis/LoopAnalysisManager.h"

#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"

#include "llvm/Target/TargetMachine.h"
#include "llvm/Target/TargetOptions.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Bitcode/BitcodeWriter.h"

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace vex {

std::unique_ptr<llvm::Module> CodeGen::lower(IRModule& vexMod) {
    llvmCtx_ = std::make_unique<llvm::LLVMContext>();

    auto module = std::make_unique<llvm::Module>(
        vexMod.name(), *llvmCtx_);

    const std::string targetTriple =
        opts_.target.empty()
            ? llvm::sys::getDefaultTargetTriple()
            : opts_.target;

    module->setTargetTriple(llvm::Triple(targetTriple));

    LLVMEmitter emitter(*module, diags_, opts_);

    if (!emitter.emit(vexMod))
        return nullptr;

    if (opts_.enablePolly && opts_.optLevel == 0) {
        llvm::errs() << "vexc: Polly requires optimization level O1 or higher\n";
        return nullptr;
    }
    if ((opts_.optLevel > 0 || opts_.enablePGO) &&
        !runOptPipeline(*module, opts_.optLevel))
        return nullptr;

    if (llvm::verifyModule(*module, &llvm::errs()))
        return nullptr;

    return module;
}

static std::unique_ptr<llvm::TargetMachine> createTargetMachine(const std::string& targetTriple, int optimizationLevel);

std::unique_ptr<llvm::Module> CodeGen::lowerProgram(sema::Program& program, const SourceManager& sources,
                                                    std::string_view moduleName) {
    llvmCtx_ = std::make_unique<llvm::LLVMContext>();
    auto module = std::make_unique<llvm::Module>(std::string(moduleName), *llvmCtx_);

    const std::string targetTriple =
        opts_.target.empty() ? llvm::sys::getDefaultTargetTriple() : opts_.target;
    module->setTargetTriple(llvm::Triple(targetTriple));

    // The generator needs sizes and alignments, so the data layout must be known up front.
    auto machine = createTargetMachine(targetTriple, opts_.optLevel);
    if (!machine) return nullptr;
    module->setDataLayout(machine->createDataLayout());

    if (!gen::generateProgram(*module, program, diags_, sources, opts_))
        return nullptr;

    if (opts_.enablePolly && opts_.optLevel == 0) {
        llvm::errs() << "vexc: Polly requires optimization level O1 or higher\n";
        return nullptr;
    }
    if (opts_.dumpIR) module->print(llvm::errs(), nullptr);   // shown even when verification fails
    if (llvm::verifyModule(*module, &llvm::errs()))
        return nullptr;
    if ((opts_.optLevel > 0 || opts_.enablePGO) && !runOptPipeline(*module, opts_.optLevel))
        return nullptr;
    if (llvm::verifyModule(*module, &llvm::errs()))
        return nullptr;
    return module;
}

bool CodeGen::runOptPipeline(llvm::Module& mod, int level) {
    OptLevel optimizationLevel = OptLevel::O0;

    switch (level) {
    case 1:
        optimizationLevel = OptLevel::O1;
        break;
    case 2:
        optimizationLevel = OptLevel::O2;
        break;
    case 3:
        optimizationLevel = OptLevel::O3;
        break;
    default:
        optimizationLevel = OptLevel::O0;
        break;
    }

    return PassPipeline::run(
        mod,
        optimizationLevel,
        opts_.enablePolly,
        opts_.enablePGO,
        opts_.pgoProfile);
}

static void initializeTargets() {
    static std::once_flag flag;

    std::call_once(flag, [] {
        llvm::InitializeAllTargetInfos();
        llvm::InitializeAllTargets();
        llvm::InitializeAllTargetMCs();
        llvm::InitializeAllAsmPrinters();
        llvm::InitializeAllAsmParsers();
    });
}

static llvm::CodeGenOptLevel getCodeGenOptLevel(int level) {
    switch (level) {
        case 0:
            return llvm::CodeGenOptLevel::None;
        case 1:
            return llvm::CodeGenOptLevel::Less;
        case 2:
            return llvm::CodeGenOptLevel::Default;
        default:
            return llvm::CodeGenOptLevel::Aggressive;
    }
}

static std::unique_ptr<llvm::TargetMachine> createTargetMachine(
    const std::string& targetTriple,
    int optimizationLevel) {

    initializeTargets();

    llvm::Triple triple(targetTriple);
    std::string error;

    const llvm::Target* target =
        llvm::TargetRegistry::lookupTarget(triple, error);

    if (!target) {
        llvm::errs() << "vexc: target lookup failed: "
                     << error << '\n';
        return nullptr;
    }

    llvm::TargetOptions options;

    return std::unique_ptr<llvm::TargetMachine>(
        target->createTargetMachine(
            triple,
            "generic",
            "",
            options,
            llvm::Reloc::PIC_,
            std::nullopt,
            getCodeGenOptLevel(optimizationLevel)
        )
    );
}

static std::unique_ptr<llvm::TargetMachine> createTargetMachineForModule(
    llvm::Module& module,
    int optimizationLevel) {

    std::string triple = module.getTargetTriple().str();

    if (triple.empty())
        triple = llvm::sys::getDefaultTargetTriple();

    auto targetMachine =
        createTargetMachine(triple, optimizationLevel);

    if (!targetMachine)
        return nullptr;

    module.setTargetTriple(targetMachine->getTargetTriple());
    module.setDataLayout(targetMachine->createDataLayout());

    return targetMachine;
}

bool CodeGen::emitObjectFile(
    llvm::Module& mod,
    std::string_view path) {

    auto targetMachine =
        createTargetMachineForModule(mod, opts_.optLevel);

    if (!targetMachine)
        return false;

    std::error_code ec;

    llvm::raw_fd_ostream out(
        std::string(path),
        ec,
        llvm::sys::fs::OF_None
    );

    if (ec) {
        llvm::errs() << "vexc: cannot create object file: "
                     << ec.message() << '\n';
        return false;
    }

    llvm::legacy::PassManager passes;

    if (targetMachine->addPassesToEmitFile(
            passes,
            out,
            nullptr,
            llvm::CodeGenFileType::ObjectFile)) {
        llvm::errs() << "vexc: target cannot emit object files\n";
        return false;
    }

    passes.run(mod);
    out.flush();

    return !out.has_error();
}

bool CodeGen::emitAssembly(
    llvm::Module& mod,
    std::string_view path) {

    auto targetMachine =
        createTargetMachineForModule(mod, opts_.optLevel);

    if (!targetMachine)
        return false;

    std::error_code ec;

    llvm::raw_fd_ostream out(
        std::string(path),
        ec,
        llvm::sys::fs::OF_None
    );

    if (ec) {
        llvm::errs() << "vexc: cannot create assembly file: "
                     << ec.message() << '\n';
        return false;
    }

    llvm::legacy::PassManager passes;

    if (targetMachine->addPassesToEmitFile(
            passes,
            out,
            nullptr,
            llvm::CodeGenFileType::AssemblyFile)) {
        llvm::errs() << "vexc: target cannot emit assembly\n";
        return false;
    }

    passes.run(mod);
    out.flush();

    return !out.has_error();
}

bool CodeGen::emitLLVMIR(
    llvm::Module& mod,
    std::string_view path) {

    std::error_code ec;

    llvm::raw_fd_ostream out(
        std::string(path),
        ec,
        llvm::sys::fs::OF_Text
    );

    if (ec)
        return false;

    mod.print(out, nullptr);
    out.flush();

    return !out.has_error();
}

bool CodeGen::emitBitcode(
    llvm::Module& mod,
    std::string_view path) {

    std::error_code ec;

    llvm::raw_fd_ostream out(
        std::string(path),
        ec,
        llvm::sys::fs::OF_None
    );

    if (ec)
        return false;

    llvm::WriteBitcodeToFile(mod, out);
    out.flush();

    return !out.has_error();
}

} // namespace vex


#include "vex/CodeGen/CodeGen.h"
#include "vex/CodeGen/LLVMEmitter.h"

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

    if (opts_.optLevel > 0)
        runOptPipeline(*module, opts_.optLevel);

    if (llvm::verifyModule(*module, &llvm::errs()))
        return nullptr;

    return module;
}

void CodeGen::runOptPipeline(llvm::Module& mod, int level) {
    llvm::PassBuilder pb;

    llvm::LoopAnalysisManager lam;
    llvm::FunctionAnalysisManager fam;
    llvm::CGSCCAnalysisManager cgam;
    llvm::ModuleAnalysisManager mam;

    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);

    pb.crossRegisterProxies(lam, fam, cgam, mam);

    llvm::OptimizationLevel optLevel;

    switch (level) {
        case 1:
            optLevel = llvm::OptimizationLevel::O1;
            break;
        case 2:
            optLevel = llvm::OptimizationLevel::O2;
            break;
        case 3:
            optLevel = llvm::OptimizationLevel::O3;
            break;
        default:
            optLevel = llvm::OptimizationLevel::O0;
            break;
    }

    auto pipeline = pb.buildPerModuleDefaultPipeline(optLevel);
    pipeline.run(mod, mam);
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

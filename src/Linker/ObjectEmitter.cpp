#include "vex/Linker/ObjectEmitter.h"
#include <sys/types.h>
#if defined(_WIN32)
using uid_t = unsigned int;
using gid_t = unsigned int;
using nlink_t = unsigned int;
#endif
#include "llvm/IR/LLVMContext.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/IR/LegacyPassManager.h"
#include <memory>
namespace vex {
bool ObjectEmitter::setupTargetMachine(llvm::Module& mod,
                                       std::unique_ptr<llvm::TargetMachine>& tm) {
    static bool initialized = false;
    if (!initialized) {
        llvm::InitializeAllTargetInfos(); llvm::InitializeAllTargets();
        llvm::InitializeAllTargetMCs(); llvm::InitializeAllAsmPrinters();
        llvm::InitializeAllAsmParsers(); initialized = true;
    }
    const std::string triple = mod.getTargetTriple().empty()
        ? (opts_.target.empty() ? llvm::sys::getDefaultTargetTriple() : opts_.target)
        : mod.getTargetTriple();
    std::string error;
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple, error);
    if (!target) return false;
    llvm::TargetOptions options;
    tm.reset(target->createTargetMachine(triple, "generic", "", options,
                                         llvm::Reloc::PIC_, {},
                                         llvm::CodeGenOpt::Default));
    if (!tm) return false;
    mod.setTargetTriple(triple); mod.setDataLayout(tm->createDataLayout());
    return true;
}
bool ObjectEmitter::emit(llvm::Module& mod, std::string_view outputPath) {
    std::unique_ptr<llvm::TargetMachine> tm;
    if (!setupTargetMachine(mod, tm)) return false;
    std::error_code ec;
    llvm::raw_fd_ostream out(std::string(outputPath), ec, llvm::sys::fs::OF_None);
    if (ec) return false;
    llvm::legacy::PassManager passes;
    if (tm->addPassesToEmitFile(passes, out, nullptr, llvm::CGFT_ObjectFile))
        return false;
    passes.run(mod); out.flush(); return !ec;
}
} // namespace vex

#include "vex/Optimizer/LTOManager.h"
#include <sys/types.h>
#if defined(_WIN32)
using uid_t = unsigned int;
using gid_t = unsigned int;
using nlink_t = unsigned int;
#endif
#include "llvm/IR/Module.h"
#include "llvm/Linker/Linker.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/FileSystem.h"

namespace vex {
void LTOManager::addModule(std::unique_ptr<llvm::Module> mod) {
    if (mod) modules_.push_back(std::move(mod));
}
std::unique_ptr<llvm::Module> LTOManager::run() {
    if (modules_.empty()) return nullptr;
    auto result = std::move(modules_.front());
    modules_.erase(modules_.begin());
    llvm::Linker linker(*result);
    while (!modules_.empty()) {
        auto next = std::move(modules_.front()); modules_.erase(modules_.begin());
        if (linker.linkInModule(std::move(next))) return nullptr;
    }
    return result;
}
bool LTOManager::writeThinLTOIndex(std::string_view path) {
    std::error_code ec;
    llvm::raw_fd_ostream out(std::string(path), ec, llvm::sys::fs::OF_Text);
    if (ec) return false;
    out << "# VEX ThinLTO module index\n";
    for (const auto& mod : modules_) if (mod) out << mod->getModuleIdentifier() << '\n';
    return true;
}
} // namespace vex

#include "vex/Driver/TargetInfo.h"

#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

namespace vex {

TargetInfo::TargetInfo(std::string_view triple) {
    parse(triple);
}

TargetInfo TargetInfo::host() {
    return TargetInfo(llvm::sys::getDefaultTargetTriple());
}

TargetInfo TargetInfo::wasm() {
    return TargetInfo("wasm32-unknown-unknown");
}

void TargetInfo::parse(std::string_view triple) {
    std::string value(triple);
    if (value.empty() || value == "host")
        value = llvm::sys::getDefaultTargetTriple();

    triple_ = llvm::Triple::normalize(value);
    const llvm::Triple parsed(triple_);
    arch_ = parsed.getArchName().str();
    vendor_ = parsed.getVendorName().str();
    os_ = parsed.getOSName().str();
    cpu_ = arch_;
}

} // namespace vex

#include "vex/CodeGen/SpecRegistry.h"

namespace vex {
void SpecRegistry::registerFn(std::string mangledName, FnDecl* decl) {
    fnMap_[std::move(mangledName)] = decl;
}
FnDecl* SpecRegistry::lookupFn(std::string_view name) const {
    auto it = fnMap_.find(std::string(name));
    return it == fnMap_.end() ? nullptr : it->second;
}
void SpecRegistry::registerStruct(std::string mangledName, StructDecl* decl) {
    stMap_[std::move(mangledName)] = decl;
}
StructDecl* SpecRegistry::lookupStruct(std::string_view name) const {
    auto it = stMap_.find(std::string(name));
    return it == stMap_.end() ? nullptr : it->second;
}
} // namespace vex

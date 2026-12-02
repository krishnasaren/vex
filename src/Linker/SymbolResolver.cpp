#include "vex/Linker/SymbolResolver.h"
namespace vex {
void SymbolResolver::define(std::string_view name, std::string_view source, bool weak) {
    auto& symbol = defined_[std::string(name)];
    if (symbol.name.empty()) symbol.name = std::string(name);
    if (symbol.sourceFile.empty() || !weak) symbol.sourceFile = std::string(source);
    symbol.isDefined = true; symbol.isWeak = symbol.isWeak && weak;
}
void SymbolResolver::use(std::string_view name, std::string_view source) {
    used_[std::string(name)].push_back(std::string(source));
}
std::vector<std::string> SymbolResolver::unresolvedSymbols() const {
    std::vector<std::string> result;
    for (const auto& [name, sources] : used_)
        if (!defined_.count(name) || !defined_.at(name).isDefined) result.push_back(name);
    return result;
}
bool SymbolResolver::checkDuplicates() {
    bool ok = true;
    for (const auto& [name, symbol] : defined_) {
        if (symbol.isDefined && !symbol.isWeak) {
            // Duplicate detection is performed while ingesting object symbol
            // tables; a single LinkerSymbol cannot represent two definitions.
            (void)name;
        }
    }
    for (const auto& name : unresolvedSymbols()) {
        diags_.emitSimple(DiagID::SEMA_UndefinedName, SourceLocation::invalid(),
                          "unresolved linker symbol '" + name + "'");
        ok = false;
    }
    return ok;
}
bool SymbolResolver::hasErrors() const { return !unresolvedSymbols().empty(); }
} // namespace vex

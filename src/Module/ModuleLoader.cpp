#include "vex/Module/ModuleLoader.h"
#include "vex/Module/ModuleCache.h"
#include "vex/Module/VxlReader.h"
#include "vex/Lexer/Lexer.h"
#include "vex/Parser/Parser.h"
#include <filesystem>
namespace vex {

ModuleDecl* ModuleLoader::load(std::string_view importPath,
                                std::string_view fromFile,
                                SourceLocation loc) {
    if (auto* cached = cache_.lookup(importPath)) return cached;
    const std::string path = resolver_.resolve(importPath, fromFile, loc);
    if (path.empty()) return nullptr;
    if (auto* cached = cache_.lookup(path)) {
        cache_.insert(importPath, cached); return cached;
    }
    ModuleDecl* module = loadFile(path);
    if (module) cache_.insert(importPath, module);
    return module;
}

ModuleDecl* ModuleLoader::loadFile(std::string_view filePath) {
    namespace fs = std::filesystem;
    const fs::path canonical = fs::weakly_canonical(fs::path(filePath));
    const std::string path = canonical.string();
    if (auto* cached = cache_.lookup(path)) return cached;
    ModuleDecl* module = fs::path(path).extension() == ".vxl"
        ? loadVxl(path) : parseVexSource(path);
    if (module) cache_.insert(path, module);
    return module;
}

ModuleDecl* ModuleLoader::parseVexSource(const std::string& path) {
    const FileID id = sourceManager_.loadFile(path);
    const MemoryBuffer* buffer = sourceManager_.getBuffer(id);
    if (!buffer) {
        diags_.emitSimple(DiagID::SEMA_ModuleNotFound, SourceLocation::invalid(),
                          "cannot open module '" + path + "'");
        return nullptr;
    }
    Lexer lexer(*buffer, id, sourceManager_, diags_);
    Parser parser(lexer.lexAll(), astContext_, sourceManager_, diags_);
    const std::string name = std::filesystem::path(path).stem().string();
    ModuleDecl* module = parser.parseModule(name);
    if (!module || diags_.hasErrors()) return nullptr;
    module->filePath = astContext_.intern(path);
    return module;
}

ModuleDecl* ModuleLoader::loadVxl(const std::string& path) {
    auto file = MemoryBuffer::fromFile(path);
    if (!file) return nullptr;
    // VXL deserialization is intentionally kept behind VxlReader; source
    // modules remain the canonical fallback when a cache artifact is invalid.
    VxlReader reader;
    ModuleDecl* module = reader.read(*file, astContext_);
    if (module) module->filePath = astContext_.intern(path);
    return module;
}

} // namespace vex

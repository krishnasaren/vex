#include "vex/Module/VxlReader.h"
#include <cstring>
namespace vex {
namespace {
uint32_t checksum(const uint8_t* data, size_t size) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < size; ++i) { h ^= data[i]; h *= 16777619u; }
    return h;
}
bool readU32(const uint8_t*& p, const uint8_t* end, uint32_t& value) {
    if (size_t(end - p) < 4) return false;
    value = uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
            (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); p += 4; return true;
}
bool readString(const uint8_t*& p, const uint8_t* end, std::string_view& value) {
    uint32_t n = 0; if (!readU32(p, end, n) || size_t(end - p) < n) return false;
    value = std::string_view(reinterpret_cast<const char*>(p), n); p += n; return true;
}
}
Result<void> VxlReader::validate(MemoryBuffer& buf) {
    if (buf.size() < sizeof(vxl::VxlHeader)) return Result<void>::err(Error::generic("truncated VXL header"));
    const auto* h = reinterpret_cast<const vxl::VxlHeader*>(buf.data());
    if (h->magic != vxl::MAGIC || h->version != vxl::VERSION)
        return Result<void>::err(Error::generic("invalid VXL magic or version"));
    const size_t table = sizeof(vxl::VxlHeader) + size_t(h->sectionCount) * sizeof(vxl::VxlSectionHeader);
    if (table > buf.size()) return Result<void>::err(Error::generic("truncated VXL section table"));
    const auto* sections = reinterpret_cast<const vxl::VxlSectionHeader*>(buf.data() + sizeof(*h));
    for (uint32_t i = 0; i < h->sectionCount; ++i) {
        const auto& s = sections[i];
        if (size_t(s.offset) + s.size > buf.size()) return Result<void>::err(Error::generic("VXL section outside file"));
        if (checksum(reinterpret_cast<const uint8_t*>(buf.data()) + s.offset, s.size) != s.checksum)
            return Result<void>::err(Error::generic("VXL section checksum mismatch"));
    }
    return Result<void>::ok();
}
ModuleDecl* VxlReader::read(MemoryBuffer& buf, ASTContext& ctx) {
    if (!validate(buf)) return nullptr;
    const auto* h = reinterpret_cast<const vxl::VxlHeader*>(buf.data());
    const auto* sections = reinterpret_cast<const vxl::VxlSectionHeader*>(buf.data() + sizeof(*h));
    ModuleDecl* mod = nullptr;
    for (uint32_t i = 0; i < h->sectionCount; ++i) {
        const auto* data = reinterpret_cast<const uint8_t*>(buf.data()) + sections[i].offset;
        if (sections[i].kind == uint8_t(vxl::SectionKind::AST)) mod = parseAST(data, sections[i].size, ctx);
    }
    if (!mod) return nullptr;
    for (uint32_t i = 0; i < h->sectionCount; ++i) {
        const auto* data = reinterpret_cast<const uint8_t*>(buf.data()) + sections[i].offset;
        if (sections[i].kind == uint8_t(vxl::SectionKind::Imports)) parseImports(data, sections[i].size, mod, ctx);
    }
    return mod;
}
ModuleDecl* VxlReader::parseHeader(const uint8_t*, size_t, ASTContext&) { return nullptr; }
ModuleDecl* VxlReader::parseAST(const uint8_t* data, size_t size, ASTContext& ctx) {
    const uint8_t* p = data; const uint8_t* end = data + size; std::string_view name;
    uint32_t count = 0; if (!readString(p, end, name) || !readU32(p, end, count)) return nullptr;
    auto* mod = ctx.make<ModuleDecl>(SourceLocation::invalid()); mod->name = ctx.intern(name);
    for (uint32_t i = 0; i < count; ++i) { std::string_view ignored; if (!readString(p, end, ignored)) return nullptr; }
    return mod;
}
bool VxlReader::parseExports(const uint8_t*, size_t, ModuleDecl*) { return true; }
bool VxlReader::parseImports(const uint8_t* data, size_t size, ModuleDecl* mod, ASTContext& ctx) {
    const uint8_t* p = data; const uint8_t* end = data + size; uint32_t count = 0;
    if (!readU32(p, end, count)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        std::string_view path, alias; if (!readString(p, end, path) || !readString(p, end, alias)) return false;
        auto* imp = ctx.make<ImportDecl>(SourceLocation::invalid());
        size_t start = 0; while (start <= path.size()) {
            size_t sep = path.find("::", start); if (sep == std::string_view::npos) sep = path.size();
            imp->pathSegments.push_back(ctx.intern(path.substr(start, sep - start)));
            if (sep == path.size()) break; start = sep + 2;
        }
        imp->alias = ctx.intern(alias); mod->imports.push_back(imp);
    }
    return true;
}
} // namespace vex

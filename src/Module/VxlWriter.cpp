#include "vex/Module/VxlWriter.h"
#include <fstream>
#include <chrono>
#include <cstring>
namespace vex {
namespace {
uint32_t checksum(const uint8_t* data, size_t size) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < size; ++i) { h ^= data[i]; h *= 16777619u; }
    return h;
}
}
void VxlWriter::writeUInt32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(uint8_t(v)); out.push_back(uint8_t(v >> 8));
    out.push_back(uint8_t(v >> 16)); out.push_back(uint8_t(v >> 24));
}
void VxlWriter::writeString(std::vector<uint8_t>& out, std::string_view s) {
    writeUInt32(out, static_cast<uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}
void VxlWriter::writeHeader(ModuleDecl*, std::vector<uint8_t>&) {}
void VxlWriter::writeAST(ModuleDecl* mod, std::vector<uint8_t>& out) {
    writeString(out, mod ? mod->name : std::string_view{});
    writeUInt32(out, mod ? static_cast<uint32_t>(mod->decls.size()) : 0);
    if (!mod) return;
    for (DeclNode* decl : mod->decls) {
        std::string_view name;
        if (decl->isa<FnDecl>()) name = decl->as<FnDecl>()->name;
        else if (decl->isa<StructDecl>()) name = decl->as<StructDecl>()->name;
        else if (decl->isa<ClassDecl>()) name = decl->as<ClassDecl>()->name;
        else if (decl->isa<EnumDecl>()) name = decl->as<EnumDecl>()->name;
        else if (decl->isa<TraitDecl>()) name = decl->as<TraitDecl>()->name;
        writeString(out, name);
    }
}
void VxlWriter::writeExports(ModuleDecl* mod, std::vector<uint8_t>& out) {
    writeUInt32(out, mod ? static_cast<uint32_t>(mod->decls.size()) : 0);
    if (!mod) return;
    for (DeclNode* decl : mod->decls) {
        std::string_view name;
        if (decl->isa<FnDecl>()) name = decl->as<FnDecl>()->name;
        else if (decl->isa<StructDecl>()) name = decl->as<StructDecl>()->name;
        else if (decl->isa<ClassDecl>()) name = decl->as<ClassDecl>()->name;
        else if (decl->isa<EnumDecl>()) name = decl->as<EnumDecl>()->name;
        else if (decl->isa<TraitDecl>()) name = decl->as<TraitDecl>()->name;
        writeString(out, name);
    }
}
void VxlWriter::writeImports(ModuleDecl* mod, std::vector<uint8_t>& out) {
    writeUInt32(out, mod ? static_cast<uint32_t>(mod->imports.size()) : 0);
    if (!mod) return;
    for (ImportDecl* imp : mod->imports) {
        std::string path;
        for (size_t i = 0; i < imp->pathSegments.size(); ++i) {
            if (i) path += "::"; path += imp->pathSegments[i];
        }
        writeString(out, path); writeString(out, imp->alias);
    }
}
std::vector<uint8_t> VxlWriter::write(ModuleDecl* mod) {
    std::vector<std::vector<uint8_t>> payloads;
    std::vector<vxl::SectionKind> kinds;
    auto add = [&](vxl::SectionKind kind, auto fn) {
        payloads.emplace_back(); fn(payloads.back()); kinds.push_back(kind);
    };
    add(vxl::SectionKind::AST, [&](auto& b) { writeAST(mod, b); });
    add(vxl::SectionKind::Exports, [&](auto& b) { writeExports(mod, b); });
    add(vxl::SectionKind::Imports, [&](auto& b) { writeImports(mod, b); });
    const size_t headerSize = sizeof(vxl::VxlHeader) +
        payloads.size() * sizeof(vxl::VxlSectionHeader);
    std::vector<uint8_t> result(headerSize, 0);
    vxl::VxlHeader header{vxl::MAGIC, vxl::VERSION, 0,
        static_cast<uint32_t>(payloads.size()), 0,
        static_cast<uint64_t>(std::chrono::system_clock::to_time_t(
            std::chrono::system_clock::now()))};
    std::memcpy(result.data(), &header, sizeof(header));
    uint32_t offset = static_cast<uint32_t>(headerSize);
    for (size_t i = 0; i < payloads.size(); ++i) {
        vxl::VxlSectionHeader section{static_cast<uint8_t>(kinds[i]), offset,
            static_cast<uint32_t>(payloads[i].size()),
            checksum(payloads[i].data(), payloads[i].size())};
        std::memcpy(result.data() + sizeof(header) + i * sizeof(section),
                    &section, sizeof(section));
        result.insert(result.end(), payloads[i].begin(), payloads[i].end());
        offset += section.size;
    }
    return result;
}
Result<void> VxlWriter::writeTo(ModuleDecl* mod, std::string_view path) {
    const auto bytes = write(mod);
    std::ofstream out(std::string(path), std::ios::binary | std::ios::trunc);
    if (!out) return Result<void>::err(Error::io("cannot create VXL file"));
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) return Result<void>::err(Error::io("cannot write VXL file"));
    return Result<void>::ok();
}
} // namespace vex

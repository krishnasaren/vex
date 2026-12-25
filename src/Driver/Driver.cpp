// src/Driver/Driver.cpp — Main compilation pipeline
#include "vex/Driver/Driver.h"
#include "vex/AST/ASTContext.h"
#include "vex/IR/VexIR.h"
#include "vex/Core/MemoryBuffer.h"
#include "vex/Lexer/Lexer.h"
#include "vex/Parser/Parser.h"
#include "vex/Sema/Sema.h"
#include "vex/Sema/DecoratorProcessor.h"
#include "vex/AST/ASTDumper.h"
#include "vex/IR/IRGen.h"
#include "vex/CodeGen/CodeGen.h"
#include "vex/Module/ImportResolver.h"
#include "vex/Core/FileManager.h"
#include "llvm/Support/raw_ostream.h"
#include <filesystem>
#include <iostream>
#include <cstdio>
#include <unordered_set>
#include <unordered_map>
#include <algorithm>
#include <utility>
#include <sys/types.h>
#if defined(_WIN32)
using uid_t = unsigned int;
using gid_t = unsigned int;
using nlink_t = unsigned int;
#endif

namespace vex {

Driver::Driver(VexContext& ctx) : ctx_(ctx) {}

std::vector<std::string> Driver::resolvedModulePaths() const {
    std::vector<std::string> paths;
    paths.reserve(moduleCache_.size());
    for (const auto& entry : moduleCache_) paths.push_back(entry.first);
    std::sort(paths.begin(), paths.end());
    return paths;
}

bool Driver::compile(const std::vector<std::string>& inputFiles) {
    bool ok = true;
    for (const auto& path : inputFiles) {
        if (!compileFile(path)) ok = false;
        if (ctx_.diags().shouldAbort()) break;
    }
    return ok;
}

static ModuleDecl* parseFile(VexContext& vctx, const std::string& path,
                              ASTContext& astCtx, std::string& moduleName) {
    auto buf = MemoryBuffer::fromFile(path);
    if (!buf) { fprintf(stderr, "vexc: cannot open '%s'\n", path.c_str()); return nullptr; }
    FileID fid = vctx.srcMgr().addBuffer(std::move(buf), path);
    const MemoryBuffer* mbuf = vctx.srcMgr().getBuffer(fid);
    if (!mbuf) return nullptr;
    Lexer lexer(*mbuf, fid, vctx.srcMgr(), vctx.diags());
    auto tokens = lexer.lexAll();
    if (vctx.diags().hasErrors()) return nullptr;
    moduleName = std::filesystem::path(path).stem().string();
    ComptimeEnv::global().configure(vctx.opts());
    Parser parser(std::move(tokens), astCtx, vctx.srcMgr(), vctx.diags());
    ModuleDecl* mod = parser.parseModule(moduleName);
    if (vctx.diags().hasErrors() || !mod) return nullptr;
    Sema importedSema(vctx, astCtx);
    DecoratorProcessor decorators(importedSema.context());
    if (!decorators.run(mod)) return nullptr;
    mod->filePath = astCtx.intern(
        std::filesystem::weakly_canonical(std::filesystem::path(path)).string());
    return mod;
}

static std::string importName(const ImportDecl* importDecl) {
    std::string result;
    for (size_t i = 0; i < importDecl->pathSegments.size(); ++i) {
        if (i) result += "::";
        result += importDecl->pathSegments[i];
    }
    return result;
}

static void configureImportSearchPaths(VexContext& vctx,
                                       const std::string& inputPath,
                                       ImportResolver& resolver) {
    namespace fs = std::filesystem;
    fs::path root = vctx.opts().projectRoot.empty()
        ? ImportResolver::findProjectRoot(fs::absolute(fs::path(inputPath)).parent_path())
        : fs::path(vctx.opts().projectRoot);
    root = fs::weakly_canonical(root);

    // Search project-local modules first, then the installed distribution
    // standard library. This keeps project overrides possible while making
    // the extracted VEX release self-contained.
    const fs::path projectStdlib = root / "stdlib";
    resolver.addStdlibPath(projectStdlib.string());
    if (!vctx.opts().stdlibPath.empty()) {
        const fs::path installedStdlib = fs::path(vctx.opts().stdlibPath);
        if (installedStdlib != projectStdlib)
            resolver.addStdlibPath(installedStdlib.string());
    }
    resolver.addSearchPath((root / "packages").string());
    resolver.addSearchPath(root.string());
}

static bool loadImports(VexContext& vctx, ModuleDecl* module,
                        ASTContext& astCtx, ImportResolver& resolver,
                        std::unordered_set<std::string>& active,
                        std::unordered_set<std::string>& loaded,
                        std::unordered_map<std::string, ModuleDecl*>& cache) {
    if (!module) return false;
    const std::string moduleFile(module->filePath);
    if (!active.insert(moduleFile).second) {
        vctx.diags().emitSimple(
            DiagID::SEMA_CircularImport, module->location(),
            "circular import involving '" + moduleFile + "'");
        return false;
    }

    for (ImportDecl* importDecl : module->imports) {
        const std::string name = importName(importDecl);
        const std::string path = resolver.resolve(name, moduleFile,
                                                  importDecl->location());
        if (path.empty()) {
            active.erase(moduleFile);
            return false;
        }
        importDecl->resolvedPath = astCtx.intern(path);

        if (active.find(path) != active.end()) {
            vctx.diags().emitSimple(
                DiagID::SEMA_CircularImport, importDecl->location(),
                "circular import involving '" + path + "'");
            active.erase(moduleFile);
            return false;
        }
        auto cached = cache.find(path);
        if (cached != cache.end()) {
            importDecl->resolvedModule = cached->second;
            continue;
        }

        std::string importedName;
        ModuleDecl* imported = parseFile(vctx, path, astCtx, importedName);
        if (!imported || !loadImports(vctx, imported, astCtx, resolver,
                                      active, loaded, cache)) {
            active.erase(moduleFile);
            return false;
        }
        cache.emplace(path, imported);

        // Imports are semantic module references, never textual inclusion.
        // The importer sees the imported module through resolvedModule; the
        // The imported module remains interface-only; only an explicitly
        // requested root enters semantic/code-generation output stages.
        importDecl->resolvedModule = imported;
    }
    active.erase(moduleFile);
    return !vctx.diags().hasErrors();
}

static ModuleDecl* parseCompilationUnit(VexContext& vctx,
                                        const std::string& path,
                                        ASTContext& astCtx,
                                        std::unordered_map<std::string, ModuleDecl*>& cache) {
    const std::string canonical = std::filesystem::weakly_canonical(
        std::filesystem::path(path)).string();
    auto existing = cache.find(canonical);
    if (existing != cache.end()) return existing->second;
    std::string moduleName;
    ModuleDecl* root = parseFile(vctx, path, astCtx, moduleName);
    if (!root) return nullptr;

    FileManager fileManager;
    ImportResolver resolver(vctx.diags(), fileManager);
    // The resolver only uses FileManager for its public ownership contract;
    // source parsing is performed through VexContext's SourceManager.
    configureImportSearchPaths(vctx, path, resolver);

    std::unordered_set<std::string> active;
    std::unordered_set<std::string> loaded;
    loaded.insert(std::string(root->filePath));
    cache.emplace(std::string(root->filePath), root);
    if (!loadImports(vctx, root, astCtx, resolver, active, loaded, cache))
        return nullptr;
    return root;
}

// Map CompilerOptions → DriverOptions for CodeGen
static DriverOptions toDriverOptions(const CompilerOptions& co) {
    DriverOptions d;
    d.target   = co.targetTriple.empty() ? co.targetString() : co.targetTriple;
    d.enablePolly = co.enablePolly;
    switch (co.optLevel) {
    case CompilerOptions::OptLevel::O0: d.optLevel = 0; break;
    case CompilerOptions::OptLevel::O1: d.optLevel = 1; break;
    case CompilerOptions::OptLevel::O2: d.optLevel = 2; break;
    case CompilerOptions::OptLevel::O3: d.optLevel = 3; break;
    case CompilerOptions::OptLevel::Os: d.optLevel = 2; break;
    }
    d.emitDebugInfo = co.emitDebugInfo;
    return d;
}

bool Driver::compileFile(const std::string& path) {
    ModuleDecl* mod = parseCompilationUnit(ctx_, path, astContext_, moduleCache_);
    if (!mod) return false;
    const std::string moduleName(mod->name);

    // Semantic analysis
    Sema sema(ctx_, astContext_);
    if (!sema.run(mod) && ctx_.diags().hasErrors()) return false;

    // IRGen
    IRGen irgen(ctx_.diags());
    auto irMod = irgen.generate(mod);
    if (!irMod) return false;

    // Lower to LLVM
    DriverOptions dopts = toDriverOptions(ctx_.opts());
    dopts.outputFile = ctx_.opts().outputPath.empty()
                       ? moduleName : ctx_.opts().outputPath;
    CodeGen cg(ctx_.diags(), dopts);
    auto llvmMod = cg.lower(*irMod);
    if (!llvmMod) return false;

    std::string outBase = dopts.outputFile;

    using OK = CompilerOptions::OutputKind;
    switch (ctx_.opts().outputKind) {
    case OK::LLVMAssembly:
        return cg.emitLLVMIR(*llvmMod, outBase + ".ll");
    case OK::LLVMBitcode:
        return cg.emitBitcode(*llvmMod, outBase + ".bc");
    case OK::ObjectFile:
        return cg.emitObjectFile(*llvmMod, outBase + ".o");
    case OK::VxlLibrary:
        irMod->dump(std::cout);
        return true;
    default:
        // Executable or SharedLib: compile to .o
        return cg.emitObjectFile(*llvmMod, outBase + ".o");
    }
}

bool Driver::checkFile(const std::string& path) {
    ModuleDecl* mod = parseCompilationUnit(ctx_, path, astContext_, moduleCache_);
    if (!mod) return false;
    Sema sema(ctx_, astContext_);
    sema.run(mod);
    bool ok = !ctx_.diags().hasErrors();
    fprintf(stdout, "vexc: %s — %s\n", path.c_str(), ok ? "OK" : "FAILED");
    return ok;
}

bool Driver::dumpAST(const std::string& path) {
    ModuleDecl* mod = parseCompilationUnit(ctx_, path, astContext_, moduleCache_);
    if (!mod) return false;
    ASTDumper dumper(ctx_.srcMgr(), stdout, /*color=*/true);
    dumper.dump(mod);
    return true;
}

bool Driver::dumpIR(const std::string& path) {
    ModuleDecl* mod = parseCompilationUnit(ctx_, path, astContext_, moduleCache_);
    if (!mod) return false;
    IRGen irgen(ctx_.diags());
    auto irMod = irgen.generate(mod);
    if (!irMod) return false;
    irMod->dump(std::cout);
    DriverOptions dopts = toDriverOptions(ctx_.opts());
    CodeGen cg(ctx_.diags(), dopts);
    auto llvmMod = cg.lower(*irMod);
    if (llvmMod) {
        fprintf(stdout, "\n; ── LLVM IR ──────────────────────────────────\n");
        llvmMod->print(llvm::outs(), nullptr);
    }
    return true;
}

} // namespace vex

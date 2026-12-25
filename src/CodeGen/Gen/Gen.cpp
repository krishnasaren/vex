// src/CodeGen/Gen/Gen.cpp
//
// Code generation: typed AST (sema::Program) -> LLVM IR.
//
// Ownership model implemented here:
//   * Every value of a type that needs destruction is an *owned* value (+1).  Variables
//     own their value and drop it at scope exit; a per-variable drop flag records whether
//     it still holds one (it is cleared by a move).
//   * `str` is reference counted: copying a place retains, dropping releases.
//   * Lists, maps, sets, owning pointers and anything containing them are move-only:
//     reading such a place by value moves out of the variable.
//   * Values read only to be inspected (operands, receivers, interpolations) are
//     *borrowed*: no retain is emitted, and an owned temporary that produced them is
//     dropped at the end of the enclosing statement.
//
#include "vex/CodeGen/Gen.h"

#include "vex/Core/SourceManager.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>

#include <algorithm>
#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace vex::gen {

using namespace vex::sema;

namespace {

struct Val {
    llvm::Value* v = nullptr;    // null for void
    bool owned = false;          // caller holds a +1 it must consume or drop
};

class Gen {
public:
    Gen(llvm::Module& m, Program& p, DiagnosticEngine& d, const SourceManager& sm, const DriverOptions& o)
        : C(m.getContext()), M(m), B(m.getContext()), P(p), diags_(d), srcMgr_(sm), opts_(o),
          DL(m.getDataLayout()) {}

private:
    llvm::LLVMContext& C;
    llvm::Module& M;
    llvm::IRBuilder<> B;
    Program& P;
    DiagnosticEngine& diags_;
    const SourceManager& srcMgr_;
    const DriverOptions& opts_;
    llvm::DataLayout DL;
    bool failed_ = false;

    // ── diagnostics ───────────────────────────────────────────────────────────
    void fail(SourceLocation loc, const std::string& msg) {
        failed_ = true;
        diags_.report(DiagID::TYPE_Unsupported, loc, "codegen: " + msg);
    }

    bool debugChecks() const { return opts_.optLevel == 0; }

    // ── LLVM type helpers ─────────────────────────────────────────────────────
    llvm::PointerType* ptrTy() { return llvm::PointerType::getUnqual(C); }
    llvm::IntegerType* i1() { return llvm::Type::getInt1Ty(C); }
    llvm::IntegerType* i8() { return llvm::Type::getInt8Ty(C); }
    llvm::IntegerType* i32() { return llvm::Type::getInt32Ty(C); }
    llvm::IntegerType* i64() { return llvm::Type::getInt64Ty(C); }
    llvm::ConstantInt* ci64(uint64_t v) { return llvm::ConstantInt::get(i64(), v); }
    llvm::ConstantInt* ci32(uint64_t v) { return llvm::ConstantInt::get(i32(), v); }
    llvm::ConstantInt* cbool(bool v) { return llvm::ConstantInt::get(i1(), v ? 1 : 0); }

    llvm::StructType* strTy_ = nullptr;     // { ptr, i64 }
    llvm::StructType* listTy_ = nullptr;    // { ptr, i64 len, i64 cap, i64 elem_size }  (== VexVec)
    llvm::StructType* fnTy_ = nullptr;      // { ptr code, ptr env }
    std::unordered_map<const Type*, llvm::Type*> tcache_;

    // ── layouts ───────────────────────────────────────────────────────────────
    struct EnumLayout {
        llvm::StructType* ty = nullptr;                 // { i32 tag, [W x i64] }
        std::vector<llvm::StructType*> variant;         // payload struct per variant
        uint64_t words = 0;
    };
    std::unordered_map<const Type*, EnumLayout> enumLayouts_;

    static bool isPointerLike(const Type* t) {
        switch (t->kind) {
        case TypeKind::Ptr: case TypeKind::Ref: case TypeKind::Owned: case TypeKind::Shared:
        case TypeKind::Class: case TypeKind::Map: case TypeKind::Set: case TypeKind::Null:
            return true;
        default: return false;
        }
    }

    // Is this enum a plain integer (no payloads)?
    bool isScalarEnum(const Type* t) {
        AggInfo* a = aggOf(t);
        return a && a->isConstEnumLike();
    }

    AggInfo* aggOf(const Type* t) {
        for (auto* a : P.types_) if (a->type == t) return a;
        return nullptr;
    }

    llvm::Type* lty(const Type* t) {
        auto it = tcache_.find(t);
        if (it != tcache_.end()) return it->second;
        llvm::Type* r = buildType(t);
        tcache_[t] = r;
        return r;
    }

    llvm::Type* buildType(const Type* t) {
        switch (t->kind) {
        case TypeKind::Void: case TypeKind::Never: return llvm::Type::getVoidTy(C);
        case TypeKind::Null: return ptrTy();
        case TypeKind::Bool: return i1();
        case TypeKind::Int:  return llvm::Type::getIntNTy(C, t->bits);
        case TypeKind::Float: return t->bits == 32 ? llvm::Type::getFloatTy(C) : llvm::Type::getDoubleTy(C);
        case TypeKind::Char: return i32();
        case TypeKind::Str:  return strTy_;
        case TypeKind::Any:  return llvm::StructType::get(C, {ptrTy(), ptrTy()});
        case TypeKind::Ptr: case TypeKind::Ref: case TypeKind::Owned: case TypeKind::Shared:
        case TypeKind::Class: case TypeKind::Map: case TypeKind::Set:
            return ptrTy();
        case TypeKind::Optional: {
            if (isPointerLike(t->elem)) return ptrTy();
            return llvm::StructType::get(C, {i1(), lty(t->elem)});
        }
        case TypeKind::Array: return llvm::ArrayType::get(lty(t->elem), t->count);
        case TypeKind::Slice: return llvm::StructType::get(C, {ptrTy(), i64()});
        case TypeKind::List:  return listTy_;
        case TypeKind::Tuple: {
            std::vector<llvm::Type*> el;
            for (auto* e : t->elems) el.push_back(lty(e));
            return llvm::StructType::get(C, el);
        }
        case TypeKind::Fn: return fnTy_;
        case TypeKind::Struct: {
            auto* st = llvm::StructType::create(C, "S." + std::string(t->name));
            tcache_[t] = st;                         // allow (pointer) recursion
            AggInfo* a = aggOf(t);
            std::vector<llvm::Type*> el;
            if (a) {
                if (a->isUnion) {
                    uint64_t size = 1, align = 1;
                    for (auto& f : a->fields) {
                        llvm::Type* ft = lty(f.type);
                        size = std::max<uint64_t>(size, DL.getTypeAllocSize(ft));
                        align = std::max<uint64_t>(align, DL.getABITypeAlign(ft).value());
                    }
                    size = (size + align - 1) / align * align;
                    el.push_back(llvm::ArrayType::get(llvm::IntegerType::get(C, (unsigned)(align * 8)), size / align));
                } else {
                    for (auto& f : a->fields) el.push_back(lty(f.type));
                }
            }
            if (el.empty()) el.push_back(i8());       // empty structs still occupy a byte
            st->setBody(el);
            return st;
        }
        case TypeKind::Enum: {
            if (isScalarEnum(t)) {
                AggInfo* a = aggOf(t);
                return lty(a->enumBase ? a->enumBase : P.types.intTy(32, true));
            }
            return enumLayout(t).ty;
        }
        case TypeKind::Param: case TypeKind::Error: return i8();
        }
        return i8();
    }

    EnumLayout& enumLayout(const Type* t) {
        auto it = enumLayouts_.find(t);
        if (it != enumLayouts_.end()) return it->second;
        EnumLayout L;
        AggInfo* a = aggOf(t);
        uint64_t maxBytes = 0;
        for (auto& v : a->variants) {
            std::vector<llvm::Type*> el;
            for (auto* p : v.payload) el.push_back(lty(p));
            auto* vs = llvm::StructType::get(C, el);
            L.variant.push_back(vs);
            maxBytes = std::max<uint64_t>(maxBytes, el.empty() ? 0 : DL.getTypeAllocSize(vs));
        }
        L.words = std::max<uint64_t>(1, (maxBytes + 7) / 8);
        L.ty = llvm::StructType::create(C, {i32(), llvm::ArrayType::get(i64(), L.words)}, "E." + std::string(t->name));
        return enumLayouts_[t] = L;
    }

    uint64_t sizeOf(const Type* t) {
        llvm::Type* l = lty(t);
        if (l->isVoidTy()) return 0;
        return DL.getTypeAllocSize(l).getFixedValue();
    }
    uint64_t alignOf(const Type* t) {
        llvm::Type* l = lty(t);
        if (l->isVoidTy()) return 1;
        return DL.getABITypeAlign(l).value();
    }

    // ── ownership classification ──────────────────────────────────────────────
    std::unordered_map<const Type*, int> dropCache_, moveCache_, retainCache_;

    bool needsDropT(const Type* t) { return needsDrop(t); }

    bool moveOnly(const Type* t) { return isMoveOnly(t); }

    bool needsRetain(const Type* t) {
        auto it = retainCache_.find(t);
        if (it != retainCache_.end()) return it->second;
        retainCache_[t] = 0;
        bool r = false;
        switch (t->kind) {
        case TypeKind::Str: case TypeKind::Shared: case TypeKind::Class: case TypeKind::Fn: r = true; break;
        case TypeKind::Optional: case TypeKind::Array: r = needsRetain(t->elem); break;
        case TypeKind::Tuple: for (auto* e : t->elems) r = r || needsRetain(e); break;
        case TypeKind::Struct: case TypeKind::Enum:
            for (auto* m : t->memberTypes) r = r || needsRetain(m);
            break;
        default: break;
        }
        retainCache_[t] = r;
        return r;
    }

    // ── source locations for runtime panics ───────────────────────────────────
    std::unordered_map<std::string, llvm::GlobalVariable*> cstrs_;

    llvm::Constant* cstr(const std::string& s) {
        auto it = cstrs_.find(s);
        if (it != cstrs_.end()) return it->second;
        auto* init = llvm::ConstantDataArray::getString(C, s, true);
        auto* g = new llvm::GlobalVariable(M, init->getType(), true, llvm::GlobalValue::PrivateLinkage, init, ".str");
        g->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        cstrs_[s] = g;
        return g;
    }

    llvm::Value* locFile(SourceLocation loc) {
        return cstr(std::string(srcMgr_.getFilePath(loc)));
    }
    llvm::Value* locLine(SourceLocation loc) { return ci32(loc.line()); }

    // ── string literals ───────────────────────────────────────────────────────
    // Layout: { i64 refcount = IMMORTAL, i64 cap = 0, [N+1 x i8] bytes } — the header the
    // runtime expects in front of every non-empty str payload.
    std::map<std::string, llvm::Constant*> strLits_;

    llvm::Constant* strConst(std::string_view text) {
        std::string key(text);
        auto it = strLits_.find(key);
        if (it != strLits_.end()) return it->second;
        llvm::Constant* result;
        if (text.empty()) {
            result = llvm::ConstantStruct::get(strTy_, {llvm::ConstantPointerNull::get(ptrTy()), ci64(0)});
        } else {
            auto* bytes = llvm::ConstantDataArray::getString(C, text, true);
            auto* hdrTy = llvm::StructType::get(C, {i64(), i64(), bytes->getType()});
            auto* init = llvm::ConstantStruct::get(hdrTy, {ci64(~0ULL), ci64(0), bytes});
            auto* g = new llvm::GlobalVariable(M, hdrTy, true, llvm::GlobalValue::PrivateLinkage, init, ".strlit");
            g->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
            g->setAlignment(llvm::Align(8));
            llvm::Constant* idx[] = {ci32(0), ci32(2), ci32(0)};
            auto* p = llvm::ConstantExpr::getInBoundsGetElementPtr(hdrTy, g, idx);
            result = llvm::ConstantStruct::get(strTy_, {p, ci64(text.size())});
        }
        strLits_[key] = result;
        return result;
    }

    // ── runtime functions ─────────────────────────────────────────────────────
    llvm::FunctionCallee rt(const char* name, llvm::Type* ret, std::vector<llvm::Type*> params, bool noreturn = false) {
        if (auto* f = M.getFunction(name)) return {f->getFunctionType(), f};
        auto* ft = llvm::FunctionType::get(ret, params, false);
        auto* f = llvm::Function::Create(ft, llvm::Function::ExternalLinkage, name, M);
        if (noreturn) f->addFnAttr(llvm::Attribute::NoReturn);
        return {ft, f};
    }

    // Calls a runtime function whose C prototype takes a VexStr by value (SysV: two scalars).
    llvm::Value* callStr(const char* name, llvm::Type* ret, std::vector<llvm::Value*> prefix, llvm::Value* str,
                         std::vector<llvm::Value*> suffix = {}) {
        std::vector<llvm::Type*> pts;
        std::vector<llvm::Value*> args;
        for (auto* v : prefix) { pts.push_back(v->getType()); args.push_back(v); }
        pts.push_back(ptrTy()); pts.push_back(i64());
        args.push_back(B.CreateExtractValue(str, 0));
        args.push_back(B.CreateExtractValue(str, 1));
        for (auto* v : suffix) { pts.push_back(v->getType()); args.push_back(v); }
        return B.CreateCall(rt(name, ret, pts), args);
    }

    void panicAt(SourceLocation loc, const std::string& msg) {
        auto* m = cstr(msg);
        B.CreateCall(rt("vex_panic", llvm::Type::getVoidTy(C), {ptrTy(), i64(), ptrTy(), i32()}, true),
                     {m, ci64(msg.size()), locFile(loc), locLine(loc)});
        B.CreateUnreachable();
    }

    // ── function bookkeeping ──────────────────────────────────────────────────
    struct Cleanup {
        enum Kind { Drop, Defer } kind = Drop;
        const Type* ty = nullptr;
        llvm::Value* slot = nullptr;
        llvm::Value* flag = nullptr;
        ExprNode* deferred = nullptr;
    };
    struct Scope { std::vector<Cleanup> cleanups; };
    struct LoopInfo {
        std::string_view label;
        llvm::BasicBlock* breakBB = nullptr;
        llvm::BasicBlock* contBB = nullptr;
        size_t scopeDepth = 0;
        size_t tempMark = 0;
    };
    struct Temp { llvm::Value* v; const Type* ty; };

    struct FnState {
        llvm::Function* fn = nullptr;
        Entity* ent = nullptr;
        const Type* retTy = nullptr;
        std::unordered_map<const Entity*, llvm::Value*> slots;
        std::unordered_map<const Entity*, llvm::Value*> flags;
        std::vector<Scope> scopes;
        std::vector<LoopInfo> loops;
        std::vector<Temp> temps;
        llvm::Value* selfPtr = nullptr;
    };
    FnState* fs_ = nullptr;

    std::unordered_map<Entity*, llvm::Function*> fns_;
    std::unordered_map<Entity*, llvm::GlobalVariable*> globals_;

    llvm::AllocaInst* entryAlloca(llvm::Type* t, const char* name = "") {
        llvm::BasicBlock& entry = fs_->fn->getEntryBlock();
        llvm::IRBuilder<> eb(&entry, entry.getFirstInsertionPt());
        return eb.CreateAlloca(t, nullptr, name);
    }

    // After a terminator, further code goes to a fresh (unreachable) block.
    void ensureInsertPoint() {
        if (B.GetInsertBlock()->getTerminator())
            B.SetInsertPoint(llvm::BasicBlock::Create(C, "dead", fs_->fn));
    }
    bool terminated() { return B.GetInsertBlock()->getTerminator() != nullptr; }

    llvm::BasicBlock* newBB(const char* name) { return llvm::BasicBlock::Create(C, name, fs_->fn); }
    void branchTo(llvm::BasicBlock* bb) { if (!terminated()) B.CreateBr(bb); }

    // ═══════════════════════════════════════════════════════════════════════════
    // Function prototypes
    // ═══════════════════════════════════════════════════════════════════════════

    // Extern (C ABI) functions lower `str` to two scalar arguments, exactly as clang does
    // for a 16-byte { char*, size_t } struct on SysV x86-64 / AAPCS64.
    void externParamTypes(const Type* t, std::vector<llvm::Type*>& out) {
        if (t->isStr()) { out.push_back(ptrTy()); out.push_back(i64()); return; }
        if (t->kind == TypeKind::Optional && isPointerLike(t->elem)) { out.push_back(ptrTy()); return; }
        out.push_back(lty(t));
    }

    llvm::Function* fnFor(Entity* e) {
        auto it = fns_.find(e);
        if (it != fns_.end()) return it->second;

        const Type* ft = e->type;
        std::vector<llvm::Type*> params;
        llvm::Type* ret = llvm::Type::getVoidTy(C);
        llvm::Function::LinkageTypes link = llvm::Function::InternalLinkage;

        if (e->isExtern) {
            for (auto* p : ft->elems) externParamTypes(p, params);
            if (ft->ret && !ft->ret->isVoid() && !ft->ret->isNever()) ret = lty(ft->ret);
            link = llvm::Function::ExternalLinkage;
        } else {
            if (e->isInit) params.push_back(ptrTy());           // out-parameter: the object under construction
            for (auto* p : ft->elems) params.push_back(lty(p));
            if (!e->isInit && ft->ret && !ft->ret->isVoid() && !ft->ret->isNever()) ret = lty(ft->ret);
        }
        auto* fty = llvm::FunctionType::get(ret, params, false);
        llvm::Function* f = M.getFunction(e->linkName);
        if (!f) f = llvm::Function::Create(fty, link, e->linkName, M);
        if (ft->ret && ft->ret->isNever()) f->addFnAttr(llvm::Attribute::NoReturn);
        fns_[e] = f;
        return f;
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Memory helpers
    // ═══════════════════════════════════════════════════════════════════════════

    llvm::Value* spill(llvm::Value* v, const char* name = "tmp") {
        llvm::AllocaInst* a = entryAlloca(v->getType(), name);
        B.CreateStore(v, a);
        return a;
    }
    llvm::Value* loadFrom(llvm::Value* ptr, const Type* t) { return B.CreateLoad(lty(t), ptr); }

    // ═══════════════════════════════════════════════════════════════════════════
    // Drop and retain glue
    // ═══════════════════════════════════════════════════════════════════════════

    std::unordered_map<const Type*, llvm::Function*> dropFns_, retainFns_;
    unsigned glueCounter_ = 0;

    template <typename F>
    llvm::Function* makeGlue(const char* prefix, const Type* t, F&& body) {
        auto* fty = llvm::FunctionType::get(llvm::Type::getVoidTy(C), {ptrTy()}, false);
        auto* f = llvm::Function::Create(fty, llvm::Function::InternalLinkage,
                                         std::string(prefix) + std::to_string(glueCounter_++) + "." + t->toString(), &M);
        auto saveBB = B.GetInsertBlock();
        auto savePt = B.GetInsertPoint();
        FnState* savedFs = fs_;
        FnState st;
        st.fn = f;
        fs_ = &st;
        auto* entry = llvm::BasicBlock::Create(C, "entry", f);
        B.SetInsertPoint(entry);
        body(f->getArg(0));
        if (!terminated()) B.CreateRetVoid();
        fs_ = savedFs;
        if (saveBB) B.SetInsertPoint(saveBB, savePt);
        return f;
    }

    // for (i = 0; i < n; ++i) body(i)
    void loop(llvm::Value* n, const std::function<void(llvm::Value*)>& body) {
        auto* head = newBB("loop.head");
        auto* bodyBB = newBB("loop.body");
        auto* done = newBB("loop.done");
        auto* idx = entryAlloca(i64(), "i");
        B.CreateStore(ci64(0), idx);
        B.CreateBr(head);
        B.SetInsertPoint(head);
        auto* i = B.CreateLoad(i64(), idx);
        B.CreateCondBr(B.CreateICmpULT(i, n), bodyBB, done);
        B.SetInsertPoint(bodyBB);
        body(i);
        if (!terminated()) {
            B.CreateStore(B.CreateAdd(i, ci64(1)), idx);
            B.CreateBr(head);
        }
        B.SetInsertPoint(done);
    }

    llvm::Value* fieldPtr(llvm::Value* base, const Type* structTy, unsigned idx) {
        return B.CreateStructGEP(lty(structTy), base, idx);
    }

    // Visits the payload fields of enum variant `v` stored at `enumPtr`.
    llvm::Value* variantFieldPtr(llvm::Value* enumPtr, const Type* enumTy, size_t variant, size_t field) {
        EnumLayout& L = enumLayout(enumTy);
        llvm::Value* payload = B.CreateStructGEP(L.ty, enumPtr, 1);
        return B.CreateStructGEP(L.variant[variant], payload, (unsigned)field);
    }

    void dropAt(llvm::Value* ptr, const Type* t) {
        if (!needsDropT(t)) return;
        if (t->isStr()) {
            llvm::Value* s = B.CreateLoad(strTy_, ptr);
            callStr("vex_str_release", llvm::Type::getVoidTy(C), {}, s);
            return;
        }
        B.CreateCall(dropFn(t), {ptr});
    }

    llvm::Function* dropFn(const Type* t) {
        auto it = dropFns_.find(t);
        if (it != dropFns_.end()) return it->second;
        // Reserve the slot first so recursive types terminate.
        auto* fty = llvm::FunctionType::get(llvm::Type::getVoidTy(C), {ptrTy()}, false);
        llvm::Function* decl = llvm::Function::Create(fty, llvm::Function::InternalLinkage,
                                                      "vex.drop." + std::to_string(glueCounter_++), &M);
        dropFns_[t] = decl;
        auto saveBB = B.GetInsertBlock();
        auto savePt = B.GetInsertPoint();
        FnState* savedFs = fs_;
        FnState st; st.fn = decl; fs_ = &st;
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", decl));
        genDropBody(decl->getArg(0), t);
        if (!terminated()) B.CreateRetVoid();
        fs_ = savedFs;
        if (saveBB) B.SetInsertPoint(saveBB, savePt);
        return decl;
    }

    void genDropBody(llvm::Value* p, const Type* t) {
        switch (t->kind) {
        case TypeKind::List: {
            llvm::Value* len = B.CreateLoad(i64(), B.CreateStructGEP(listTy_, p, 1));
            if (needsDropT(t->elem)) {
                llvm::Value* data = B.CreateLoad(ptrTy(), B.CreateStructGEP(listTy_, p, 0));
                uint64_t esz = sizeOf(t->elem);
                loop(len, [&](llvm::Value* i) {
                    llvm::Value* ep = B.CreateGEP(i8(), data, B.CreateMul(i, ci64(esz)));
                    dropAt(ep, t->elem);
                });
            }
            B.CreateCall(rt("vex_vec_free", llvm::Type::getVoidTy(C), {ptrTy()}), {p});
            break;
        }
        case TypeKind::Struct: {
            AggInfo* a = aggOf(t);
            if (a && a->deinit) B.CreateCall(fnFor(a->deinit), {p});
            if (a && !a->isUnion)
                for (auto& f : a->fields)
                    if (needsDropT(f.type)) dropAt(fieldPtr(p, t, f.index), f.type);
            break;
        }
        case TypeKind::Tuple: {
            for (size_t i = 0; i < t->elems.size(); ++i)
                if (needsDropT(t->elems[i])) dropAt(B.CreateStructGEP(lty(t), p, (unsigned)i), t->elems[i]);
            break;
        }
        case TypeKind::Array: {
            uint64_t esz = sizeOf(t->elem);
            loop(ci64(t->count), [&](llvm::Value* i) {
                dropAt(B.CreateGEP(i8(), p, B.CreateMul(i, ci64(esz))), t->elem);
            });
            break;
        }
        case TypeKind::Optional: {
            if (isPointerLike(t->elem)) {
                llvm::Value* v = B.CreateLoad(ptrTy(), p);
                auto* some = newBB("opt.some"); auto* done = newBB("opt.done");
                B.CreateCondBr(B.CreateIsNotNull(v), some, done);
                B.SetInsertPoint(some);
                genDropOptionalPtr(p, t->elem);
                B.CreateBr(done);
                B.SetInsertPoint(done);
            } else {
                llvm::Value* tag = B.CreateLoad(i1(), B.CreateStructGEP(lty(t), p, 0));
                auto* some = newBB("opt.some"); auto* done = newBB("opt.done");
                B.CreateCondBr(tag, some, done);
                B.SetInsertPoint(some);
                dropAt(B.CreateStructGEP(lty(t), p, 1), t->elem);
                B.CreateBr(done);
                B.SetInsertPoint(done);
            }
            break;
        }
        case TypeKind::Enum: {
            AggInfo* a = aggOf(t);
            if (!a || a->isConstEnumLike()) break;
            EnumLayout& L = enumLayout(t);
            llvm::Value* tag = B.CreateLoad(i32(), B.CreateStructGEP(L.ty, p, 0));
            auto* done = newBB("enum.done");
            auto* sw = B.CreateSwitch(tag, done, (unsigned)a->variants.size());
            for (size_t v = 0; v < a->variants.size(); ++v) {
                bool any = false;
                for (auto* pt : a->variants[v].payload) any = any || needsDropT(pt);
                if (!any) continue;
                auto* bb = newBB("enum.v");
                sw->addCase(ci32(v), bb);
                B.SetInsertPoint(bb);
                for (size_t f = 0; f < a->variants[v].payload.size(); ++f)
                    if (needsDropT(a->variants[v].payload[f]))
                        dropAt(variantFieldPtr(p, t, v, f), a->variants[v].payload[f]);
                B.CreateBr(done);
            }
            B.SetInsertPoint(done);
            break;
        }
        case TypeKind::Fn: {
            llvm::Value* env = B.CreateLoad(ptrTy(), B.CreateStructGEP(fnTy_, p, 1));
            B.CreateCall(rt("vex_closure_release", llvm::Type::getVoidTy(C), {ptrTy()}), {env});
            break;
        }
        case TypeKind::Map: case TypeKind::Set:
            dropTable(p, t);
            break;
        case TypeKind::Owned: {
            llvm::Value* obj = B.CreateLoad(ptrTy(), p);
            dropAt(obj, t->elem);
            B.CreateCall(rt("vex_free", llvm::Type::getVoidTy(C), {ptrTy(), i64(), i64()}),
                         {obj, ci64(sizeOf(t->elem)), ci64(alignOf(t->elem))});
            break;
        }
        default:
            break;
        }
    }

    // `Some(owned pointer)` payload of a pointer-like optional.
    void genDropOptionalPtr(llvm::Value* slot, const Type* inner) {
        if (inner->kind == TypeKind::Owned) {
            llvm::Value* obj = B.CreateLoad(ptrTy(), slot);
            dropAt(obj, inner->elem);
            B.CreateCall(rt("vex_free", llvm::Type::getVoidTy(C), {ptrTy(), i64(), i64()}),
                         {obj, ci64(sizeOf(inner->elem)), ci64(alignOf(inner->elem))});
        }
    }

    void retainAt(llvm::Value* ptr, const Type* t) {
        if (!needsRetain(t)) return;
        if (t->isStr()) {
            llvm::Value* s = B.CreateLoad(strTy_, ptr);
            callStr("vex_str_retain", llvm::Type::getVoidTy(C), {}, s);
            return;
        }
        B.CreateCall(retainFn(t), {ptr});
    }

    llvm::Function* retainFn(const Type* t) {
        auto it = retainFns_.find(t);
        if (it != retainFns_.end()) return it->second;
        auto* fty = llvm::FunctionType::get(llvm::Type::getVoidTy(C), {ptrTy()}, false);
        llvm::Function* decl = llvm::Function::Create(fty, llvm::Function::InternalLinkage,
                                                      "vex.retain." + std::to_string(glueCounter_++), &M);
        retainFns_[t] = decl;
        auto saveBB = B.GetInsertBlock();
        auto savePt = B.GetInsertPoint();
        FnState* savedFs = fs_;
        FnState st; st.fn = decl; fs_ = &st;
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", decl));
        llvm::Value* p = decl->getArg(0);
        switch (t->kind) {
        case TypeKind::Struct: {
            AggInfo* a = aggOf(t);
            if (a && !a->isUnion)
                for (auto& f : a->fields) if (needsRetain(f.type)) retainAt(fieldPtr(p, t, f.index), f.type);
            break;
        }
        case TypeKind::Fn: {
            llvm::Value* env = B.CreateLoad(ptrTy(), B.CreateStructGEP(fnTy_, p, 1));
            B.CreateCall(rt("vex_closure_retain", llvm::Type::getVoidTy(C), {ptrTy()}), {env});
            break;
        }
        case TypeKind::Tuple:
            for (size_t i = 0; i < t->elems.size(); ++i)
                if (needsRetain(t->elems[i])) retainAt(B.CreateStructGEP(lty(t), p, (unsigned)i), t->elems[i]);
            break;
        case TypeKind::Array: {
            uint64_t esz = sizeOf(t->elem);
            loop(ci64(t->count), [&](llvm::Value* i) { retainAt(B.CreateGEP(i8(), p, B.CreateMul(i, ci64(esz))), t->elem); });
            break;
        }
        case TypeKind::Optional: {
            if (!isPointerLike(t->elem)) {
                llvm::Value* tag = B.CreateLoad(i1(), B.CreateStructGEP(lty(t), p, 0));
                auto* some = newBB("opt.some"); auto* done = newBB("opt.done");
                B.CreateCondBr(tag, some, done);
                B.SetInsertPoint(some);
                retainAt(B.CreateStructGEP(lty(t), p, 1), t->elem);
                B.CreateBr(done);
                B.SetInsertPoint(done);
            }
            break;
        }
        case TypeKind::Enum: {
            AggInfo* a = aggOf(t);
            if (!a || a->isConstEnumLike()) break;
            EnumLayout& L = enumLayout(t);
            llvm::Value* tag = B.CreateLoad(i32(), B.CreateStructGEP(L.ty, p, 0));
            auto* done = newBB("enum.done");
            auto* sw = B.CreateSwitch(tag, done, (unsigned)a->variants.size());
            for (size_t v = 0; v < a->variants.size(); ++v) {
                bool any = false;
                for (auto* pt : a->variants[v].payload) any = any || needsRetain(pt);
                if (!any) continue;
                auto* bb = newBB("enum.v");
                sw->addCase(ci32(v), bb);
                B.SetInsertPoint(bb);
                for (size_t f = 0; f < a->variants[v].payload.size(); ++f)
                    if (needsRetain(a->variants[v].payload[f]))
                        retainAt(variantFieldPtr(p, t, v, f), a->variants[v].payload[f]);
                B.CreateBr(done);
            }
            B.SetInsertPoint(done);
            break;
        }
        default: break;
        }
        if (!terminated()) B.CreateRetVoid();
        fs_ = savedFs;
        if (saveBB) B.SetInsertPoint(saveBB, savePt);
        return decl;
    }

    void dropVal(llvm::Value* v, const Type* t) {
        if (!needsDropT(t) || terminated()) return;
        if (t->isStr()) { callStr("vex_str_release", llvm::Type::getVoidTy(C), {}, v); return; }
        dropAt(spill(v, "drop"), t);
    }

    llvm::Value* retainVal(llvm::Value* v, const Type* t) {
        if (!needsRetain(t)) return v;
        if (t->isStr()) { callStr("vex_str_retain", llvm::Type::getVoidTy(C), {}, v); return v; }
        retainAt(spill(v, "retain"), t);
        return v;
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Scopes, temporaries, cleanups
    // ═══════════════════════════════════════════════════════════════════════════

    void pushScope() { fs_->scopes.emplace_back(); }

    void emitCleanup(const Cleanup& c) {
        if (terminated()) return;
        if (c.kind == Cleanup::Drop) {
            auto* run = newBB("drop.run");
            auto* skip = newBB("drop.skip");
            B.CreateCondBr(B.CreateLoad(i1(), c.flag), run, skip);
            B.SetInsertPoint(run);
            dropAt(c.slot, c.ty);
            B.CreateStore(cbool(false), c.flag);
            B.CreateBr(skip);
            B.SetInsertPoint(skip);
        } else {
            size_t mark = fs_->temps.size();
            genEffect(c.deferred);
            flushTemps(mark);
        }
    }

    void emitScopeCleanups(Scope& s) {
        for (size_t i = s.cleanups.size(); i-- > 0;) emitCleanup(s.cleanups[i]);
    }

    void popScope() {
        emitScopeCleanups(fs_->scopes.back());
        fs_->scopes.pop_back();
    }

    // Runs the cleanups of every scope at depth >= `depth` without leaving them.
    void emitCleanupsDownTo(size_t depth) {
        for (size_t s = fs_->scopes.size(); s-- > depth;) emitScopeCleanups(fs_->scopes[s]);
    }

    // Variable storage: an alloca plus (for types that need destruction) a drop flag.
    llvm::Value* declareSlot(Entity* e, bool registerDrop = true) {
        llvm::AllocaInst* slot = entryAlloca(lty(e->type), std::string(e->name).c_str());
        fs_->slots[e] = slot;
        if (registerDrop && needsDropT(e->type) && !e->isBorrowedBinding) {
            llvm::AllocaInst* flag = entryAlloca(i1(), "live");
            llvm::IRBuilder<> init(flag->getParent(), std::next(flag->getIterator()));
            init.CreateStore(cbool(false), flag);       // not live until the variable is initialised
            fs_->flags[e] = flag;
            Cleanup c; c.kind = Cleanup::Drop; c.ty = e->type; c.slot = slot; c.flag = flag;
            fs_->scopes.back().cleanups.push_back(c);
        }
        return slot;
    }

    void markLive(Entity* e) {
        auto it = fs_->flags.find(e);
        if (it != fs_->flags.end()) B.CreateStore(cbool(true), it->second);
    }
    void markMoved(Entity* e) {
        auto it = fs_->flags.find(e);
        if (it != fs_->flags.end()) B.CreateStore(cbool(false), it->second);
    }

    // A borrowed value produced by an owned temporary is destroyed at the end of the statement.
    Val borrowed(Val v, const Type* t) {
        if (v.owned && v.v && needsDropT(t)) fs_->temps.push_back({v.v, t});
        v.owned = false;
        return v;
    }

    void flushTemps(size_t mark) {
        while (fs_->temps.size() > mark) {
            Temp t = fs_->temps.back();
            fs_->temps.pop_back();
            dropVal(t.v, t.ty);
        }
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Optionals and enums
    // ═══════════════════════════════════════════════════════════════════════════

    llvm::Value* optNone(const Type* optTy) {
        return llvm::Constant::getNullValue(lty(optTy));
    }
    llvm::Value* optSome(llvm::Value* v, const Type* optTy) {
        if (isPointerLike(optTy->elem)) return v;
        llvm::Value* r = llvm::Constant::getNullValue(lty(optTy));
        r = B.CreateInsertValue(r, cbool(true), 0);
        return B.CreateInsertValue(r, v, 1);
    }
    llvm::Value* optIsSome(llvm::Value* v, const Type* optTy) {
        if (isPointerLike(optTy->elem)) return B.CreateIsNotNull(v);
        return B.CreateExtractValue(v, 0);
    }
    llvm::Value* optPayload(llvm::Value* v, const Type* optTy) {
        if (isPointerLike(optTy->elem)) return v;
        return B.CreateExtractValue(v, 1);
    }

    llvm::Value* enumUnit(const Type* t, uint32_t variant) {
        AggInfo* a = aggOf(t);
        if (a->isConstEnumLike() && isScalarEnum(t)) {
            return llvm::ConstantInt::get(lty(t), (uint64_t)a->variants[variant].value, true);
        }
        EnumLayout& L = enumLayout(t);
        llvm::Value* r = llvm::Constant::getNullValue(L.ty);
        return B.CreateInsertValue(r, ci32(variant), 0);
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Constants
    // ═══════════════════════════════════════════════════════════════════════════

    llvm::Constant* foldConst(ExprNode* e) {
        if (!e) return nullptr;
        switch (e->kind()) {
        case ASTNodeKind::IntLitExpr:
            if (e->sem.type && e->sem.type->isInt())
                return llvm::ConstantInt::get(lty(e->sem.type), e->as<IntLitExpr>()->value);
            return nullptr;
        case ASTNodeKind::FloatLitExpr:
            if (e->sem.type && e->sem.type->isFloat())
                return llvm::ConstantFP::get(lty(e->sem.type), e->as<FloatLitExpr>()->value);
            return nullptr;
        case ASTNodeKind::BoolLitExpr: return cbool(e->as<BoolLitExpr>()->value);
        case ASTNodeKind::CharLitExpr: return ci32(e->as<CharLitExpr>()->codepoint);
        case ASTNodeKind::StringLitExpr: return strConst(e->as<StringLitExpr>()->value);
        case ASTNodeKind::CoerceExpr: {
            auto* c = e->as<CoerceExpr>();
            llvm::Constant* in = foldConst(c->inner);
            if (!in || !c->inner->sem.type || !e->sem.type) return nullptr;
            const Type *from = c->inner->sem.type, *to = e->sem.type;
            if (from->isInt() && to->isInt())
                return llvm::ConstantInt::get(lty(to), llvm::cast<llvm::ConstantInt>(in)->getValue().sextOrTrunc(to->bits).getZExtValue() &
                                                           (to->bits >= 64 ? ~0ULL : ((1ULL << to->bits) - 1)));
            if (from->isFloat() && to->isFloat())
                return llvm::ConstantFP::get(lty(to), llvm::cast<llvm::ConstantFP>(in)->getValueAPF().convertToDouble());
            return nullptr;
        }
        case ASTNodeKind::UnaryExpr: {
            auto* u = e->as<UnaryExpr>();
            if (u->op != TokenKind::Minus) return nullptr;
            if (u->operand->is(ASTNodeKind::IntLitExpr) && e->sem.type && e->sem.type->isInt())
                return llvm::ConstantInt::get(lty(e->sem.type), (uint64_t)(-(int64_t)u->operand->as<IntLitExpr>()->value), true);
            if (u->operand->is(ASTNodeKind::FloatLitExpr) && e->sem.type && e->sem.type->isFloat())
                return llvm::ConstantFP::get(lty(e->sem.type), -u->operand->as<FloatLitExpr>()->value);
            return nullptr;
        }
        default: return nullptr;
        }
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Places
    // ═══════════════════════════════════════════════════════════════════════════

    llvm::GlobalVariable* globalFor(Entity* e) {
        auto it = globals_.find(e);
        if (it != globals_.end()) return it->second;
        llvm::Type* t = lty(e->type);
        auto* g = new llvm::GlobalVariable(M, t, false, llvm::GlobalValue::InternalLinkage,
                                           llvm::Constant::getNullValue(t), e->linkName);
        globals_[e] = g;
        return g;
    }

    llvm::Value* slotOf(Entity* e, SourceLocation loc) {
        auto it = fs_->slots.find(e);
        if (it == fs_->slots.end()) {
            fail(loc, "no storage for '" + std::string(e->name) + "'");
            return llvm::UndefValue::get(ptrTy());
        }
        return it->second;
    }

    static const Type* derefOf(const Type* t) {
        while (t && (t->kind == TypeKind::Ref || t->kind == TypeKind::Owned || t->kind == TypeKind::Shared)) t = t->elem;
        return t;
    }
    static bool isPtrToAgg(const Type* t) {
        return t->kind == TypeKind::Ref || t->kind == TypeKind::Owned || t->kind == TypeKind::Shared ||
               t->kind == TypeKind::Class || t->kind == TypeKind::Ptr;
    }

    // Address of the aggregate an expression denotes: a pointer-typed value yields its target;
    // a place yields its own storage; an rvalue is spilled to a temporary.
    llvm::Value* aggregateAddr(ExprNode* base) {
        const Type* bt = base->sem.type;
        if (isPtrToAgg(bt)) {
            llvm::Value* p = expr(base, false).v;
            // `&&T` / `^&T` chains: keep loading until we reach the aggregate itself
            const Type* inner = bt->elem;
            while (inner && isPtrToAgg(inner)) { p = B.CreateLoad(ptrTy(), p); inner = inner->elem; }
            return p;
        }
        if (isPlace(base)) return addr(base);
        Val v = expr(base, false);
        return spill(v.v, "agg");
    }

    bool isPlace(ExprNode* e) {
        switch (e->kind()) {
        case ASTNodeKind::IdentExpr: {
            auto k = (Res)e->sem.kind;
            return k == Res::Local || k == Res::Global || k == Res::ConstVal;
        }
        case ASTNodeKind::SelfExpr: return true;
        case ASTNodeKind::MemberExpr: {
            auto k = (Res)e->sem.kind;
            return k == Res::Field || k == Res::TupleField;
        }
        case ASTNodeKind::IndexExpr: {
            const Type* bt = derefOf(e->as<IndexExpr>()->base->sem.type);
            return bt && (bt->kind == TypeKind::Array || bt->kind == TypeKind::List || bt->kind == TypeKind::Ptr ||
                          bt->kind == TypeKind::Slice);
        }
        case ASTNodeKind::UnaryExpr: return e->as<UnaryExpr>()->op == TokenKind::Star;
        default: return false;
        }
    }

    llvm::Value* boundsChecked(llvm::Value* idx, llvm::Value* len, SourceLocation loc) {
        if (!debugChecks()) return idx;
        auto* ok = newBB("idx.ok");
        auto* bad = newBB("idx.oob");
        B.CreateCondBr(B.CreateICmpULT(idx, len), ok, bad);
        B.SetInsertPoint(bad);
        B.CreateCall(rt("vex_panic_oob", llvm::Type::getVoidTy(C), {i64(), i64(), ptrTy(), i32()}, true),
                     {idx, len, locFile(loc), locLine(loc)});
        B.CreateUnreachable();
        B.SetInsertPoint(ok);
        return idx;
    }

    llvm::Value* asIndex(ExprNode* ie) {
        Val v = expr(ie, false);
        const Type* t = ie->sem.type;
        return B.CreateIntCast(v.v, i64(), t->isInt() && t->isSigned);
    }

    llvm::Value* addr(ExprNode* e) {
        switch (e->kind()) {
        case ASTNodeKind::IdentExpr: {
            auto* en = e->sem.entity;
            switch ((Res)e->sem.kind) {
            case Res::Local: return slotOf(en, e->location());
            case Res::Global: case Res::ConstVal: return globalFor(en);
            default: break;
            }
            break;
        }
        case ASTNodeKind::SelfExpr:
            return slotOf(e->sem.entity, e->location());
        case ASTNodeKind::MemberExpr: {
            auto* m = e->as<MemberExpr>();
            const Type* bt = derefOf(m->base->sem.type);
            llvm::Value* base = aggregateAddr(m->base);
            if (e->sem.kind == (uint8_t)Res::TupleField) return B.CreateStructGEP(lty(bt), base, e->sem.index);
            if (e->sem.kind == (uint8_t)Res::Field) {
                AggInfo* a = aggOf(bt);
                if (a && a->isUnion) return base;
                return B.CreateStructGEP(lty(bt), base, e->sem.index);
            }
            break;
        }
        case ASTNodeKind::IndexExpr: {
            auto* ix = e->as<IndexExpr>();
            const Type* bt = derefOf(ix->base->sem.type);
            llvm::Value* i = asIndex(ix->index);
            if (bt->kind == TypeKind::Array) {
                llvm::Value* base = aggregateAddr(ix->base);
                i = boundsChecked(i, ci64(bt->count), e->location());
                return B.CreateInBoundsGEP(lty(bt), base, {ci64(0), i});
            }
            if (bt->kind == TypeKind::List) {
                llvm::Value* base = aggregateAddr(ix->base);
                llvm::Value* len = B.CreateLoad(i64(), B.CreateStructGEP(listTy_, base, 1));
                i = boundsChecked(i, len, e->location());
                llvm::Value* data = B.CreateLoad(ptrTy(), B.CreateStructGEP(listTy_, base, 0));
                return B.CreateInBoundsGEP(lty(bt->elem), data, {i});
            }
            if (bt->kind == TypeKind::Ptr) {
                llvm::Value* p = expr(ix->base, false).v;
                return B.CreateInBoundsGEP(lty(bt->elem), p, {i});
            }
            break;
        }
        case ASTNodeKind::UnaryExpr: {
            auto* u = e->as<UnaryExpr>();
            if (u->op == TokenKind::Star) return expr(u->operand, false).v;
            break;
        }
        default: break;
        }
        // not a place: evaluate and spill
        Val v = expr(e, false);
        if (!v.v) return llvm::UndefValue::get(ptrTy());
        return spill(v.v, "rv");
    }

    // Reads a place. `wantOwned` asks for a +1 value: Copy types are just loaded, ARC types are
    // retained, move-only types are moved out of their (local) variable.
    Val readPlace(ExprNode* e, bool wantOwned) {
        const Type* t = e->sem.type;
        llvm::Value* p = addr(e);
        Val r;
        r.v = loadFrom(p, t);
        if (!wantOwned || !needsDropT(t)) return r;
        if (moveOnly(t)) {
            Entity* root = (e->kind() == ASTNodeKind::IdentExpr || e->kind() == ASTNodeKind::SelfExpr) ? e->sem.entity : nullptr;
            if (root && fs_->flags.count(root)) markMoved(root);
            else if (!root) fail(e->location(), "cannot move a non-Copy value out of a field, element or reference; clone it or borrow it");
            r.owned = true;
            return r;
        }
        retainVal(r.v, t);
        r.owned = true;
        return r;
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Expressions
    // ═══════════════════════════════════════════════════════════════════════════

    Val expr(ExprNode* e, bool wantOwned) {
        Val v = exprRaw(e, wantOwned);
        if (!wantOwned && v.owned && v.v) {
            if (!llvm::isa<llvm::Constant>(v.v)) v = borrowed(v, e->sem.type);
            else v.owned = false;
        }
        return v;
    }

    // Evaluates for side effects only.
    void genEffect(ExprNode* e) {
        Val v = exprRaw(e, true);
        if (v.owned && v.v && e->sem.type) dropVal(v.v, e->sem.type);
    }

    llvm::Value* toBool(llvm::Value* v) {
        if (v->getType() == i1()) return v;
        return B.CreateICmpNE(v, llvm::Constant::getNullValue(v->getType()));
    }

    Val exprRaw(ExprNode* e, bool wantOwned) {
        const Type* t = e->sem.type;
        switch (e->kind()) {
        case ASTNodeKind::IntLitExpr: case ASTNodeKind::FloatLitExpr: case ASTNodeKind::BoolLitExpr:
        case ASTNodeKind::CharLitExpr: {
            llvm::Constant* c = foldConst(e);
            if (!c) { fail(e->location(), "literal"); return {}; }
            return {c, false};
        }
        case ASTNodeKind::StringLitExpr: case ASTNodeKind::MultilineStrExpr: {
            std::string_view sv = e->is(ASTNodeKind::StringLitExpr) ? e->as<StringLitExpr>()->value
                                                                     : e->as<MultilineStrExpr>()->value;
            return {strConst(sv), true};
        }
        case ASTNodeKind::NullLitExpr:
            if (t->isOptional()) return {optNone(t), false};
            return {llvm::ConstantPointerNull::get(ptrTy()), false};
        case ASTNodeKind::FmtStringExpr: return genFmtString(e->as<FmtStringExpr>());
        case ASTNodeKind::IdentExpr: return genIdent(e, wantOwned);
        case ASTNodeKind::SelfExpr:  return readPlace(e, wantOwned);
        case ASTNodeKind::TupleExpr: {
            auto* te = e->as<TupleExpr>();
            llvm::Value* agg = llvm::UndefValue::get(lty(t));
            for (size_t i = 0; i < te->elements.size(); ++i)
                agg = B.CreateInsertValue(agg, expr(te->elements[i], true).v, (unsigned)i);
            return {agg, true};
        }
        case ASTNodeKind::StructLitExpr: return genStructLit(e->as<StructLitExpr>());
        case ASTNodeKind::UnaryExpr:  return genUnary(e, e->as<UnaryExpr>(), wantOwned);
        case ASTNodeKind::BinaryExpr: return genBinary(e, e->as<BinaryExpr>());
        case ASTNodeKind::AssignExpr: genAssign(e->as<AssignExpr>()); return {};
        case ASTNodeKind::CallExpr:   return genCall(e, e->as<CallExpr>());
        case ASTNodeKind::MemberExpr: return genMember(e, e->as<MemberExpr>(), wantOwned);
        case ASTNodeKind::IndexExpr:  return genIndex(e, e->as<IndexExpr>(), wantOwned);
        case ASTNodeKind::CastExpr:   return genCast(e->as<CastExpr>());
        case ASTNodeKind::CoerceExpr: return genCoerce(e->as<CoerceExpr>(), wantOwned);
        case ASTNodeKind::IfExpr:     return genIfExpr(e->as<IfExpr>());
        case ASTNodeKind::MatchExpr:  return genMatchExpr(e, e->as<MatchExpr>());
        case ASTNodeKind::BlockExpr:  return genBlockValue(e->as<BlockExpr>()->block, t);
        case ASTNodeKind::ComptimeExpr: return exprRaw(e->as<ComptimeExpr>()->inner, wantOwned);
        case ASTNodeKind::UnsafeExpr:   return exprRaw(e->as<UnsafeExpr>()->inner, wantOwned);
        case ASTNodeKind::TypeQueryExpr: {
            auto* q = e->as<TypeQueryExpr>();
            const Type* qt = q->type ? q->type->kind() == ASTNodeKind::NamedType ? nullptr : nullptr : nullptr;
            (void)qt;
            fail(e->location(), "sizeof/alignof/typeid are not implemented in this build");
            return {};
        }
        case ASTNodeKind::ImplicitMemberExpr:
            return {enumUnit(t, e->sem.index), false};
        case ASTNodeKind::LambdaExpr:       return genLambda(e, e->as<LambdaExpr>());
        case ASTNodeKind::ErrorPropExpr:    return genErrorProp(e, e->as<ErrorPropExpr>());
        case ASTNodeKind::NullCoalesceExpr: return genNullCoalesce(e, e->as<NullCoalesceExpr>());
        case ASTNodeKind::SafeCallExpr:     return genSafeCall(e, e->as<SafeCallExpr>());
        case ASTNodeKind::ListExpr:
            return genListLit(e->as<ListExpr>());
        case ASTNodeKind::MapExpr:
            return genMapLit(e->as<MapExpr>());
        case ASTNodeKind::SetExpr:
            return genSetLit(e->as<SetExpr>());
        default:
            fail(e->location(), "this expression form");
            return {};
        }
    }

    Val genIdent(ExprNode* e, bool wantOwned) {
        switch ((Res)e->sem.kind) {
        case Res::Local: case Res::Global:
            return readPlace(e, wantOwned);
        case Res::ConstVal: {
            Entity* en = e->sem.entity;
            if (llvm::Constant* c = foldConst(en->constValue)) return {c, true};
            return readPlace(e, wantOwned);
        }
        case Res::FnRef: return {fatFn(e->sem.entity), false};
        case Res::UnitVariant: return {enumUnit(e->sem.type, e->sem.index), false};
        default:
            fail(e->location(), "name is not a value");
            return {};
        }
    }

    // A function value is { code, env }; plain functions get a thunk that ignores `env`.
    std::unordered_map<Entity*, llvm::Value*> fatFns_;
    llvm::Value* fatFn(Entity* fe) {
        auto it = fatFns_.find(fe);
        if (it != fatFns_.end()) return it->second;
        llvm::Function* target = fnFor(fe);
        std::vector<llvm::Type*> pts{ptrTy()};
        for (auto* p : target->getFunctionType()->params()) pts.push_back(p);
        auto* thunkTy = llvm::FunctionType::get(target->getReturnType(), pts, false);
        auto* th = llvm::Function::Create(thunkTy, llvm::Function::InternalLinkage, "vex.thunk." + fe->linkName, &M);
        auto saveBB = B.GetInsertBlock();
        auto savePt = B.GetInsertPoint();
        FnState* savedFs = fs_;
        FnState st; st.fn = th; fs_ = &st;
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", th));
        std::vector<llvm::Value*> args;
        for (unsigned i = 1; i < th->arg_size(); ++i) args.push_back(th->getArg(i));
        llvm::Value* r = B.CreateCall(target, args);
        if (target->getReturnType()->isVoidTy()) B.CreateRetVoid(); else B.CreateRet(r);
        fs_ = savedFs;
        if (saveBB) B.SetInsertPoint(saveBB, savePt);
        llvm::Value* v = llvm::ConstantStruct::get(fnTy_, {th, llvm::ConstantPointerNull::get(ptrTy())});
        return fatFns_[fe] = v;
    }

    // ── formatted strings ─────────────────────────────────────────────────────

    Val genFmtString(FmtStringExpr* f) {
        std::vector<llvm::Value*> parts;
        std::vector<llvm::Value*> toRelease;
        size_t mark = fs_->temps.size();
        for (auto& seg : f->segments) {
            if (seg.kind == FmtSegment::Kind::Text) {
                if (!seg.text.empty()) parts.push_back(strConst(seg.text));
                continue;
            }
            if (!seg.expr) continue;
            const Type* t = seg.expr->sem.type;
            llvm::Value* v = expr(seg.expr, false).v;
            llvm::Constant* spec = strConst(seg.fmtSpec);
            llvm::Value* s = nullptr;
            const bool plain = seg.fmtSpec.empty();
            switch (t->kind) {
            case TypeKind::Int:
                if (t->bits > 64) { fail(seg.expr->location(), "formatting 128-bit integers"); break; }
                if (t->isSigned)
                    s = callStr("vex_fmt_i64", strTy_, {B.CreateSExtOrTrunc(v, i64())}, spec);
                else
                    s = callStr("vex_fmt_u64", strTy_, {B.CreateZExtOrTrunc(v, i64())}, spec);
                break;
            case TypeKind::Float:
                s = callStr("vex_fmt_f64", strTy_, {B.CreateFPExt(v, llvm::Type::getDoubleTy(C))}, spec);
                break;
            case TypeKind::Bool:
                s = callStr("vex_fmt_bool", strTy_, {B.CreateZExt(v, i8())}, spec);
                break;
            case TypeKind::Char:
                s = callStr("vex_fmt_char", strTy_, {v}, spec);
                break;
            case TypeKind::Str:
                if (plain) { parts.push_back(v); continue; }
                s = callStr("vex_fmt_str", strTy_, {}, v, {});
                break;
            default:
                fail(seg.expr->location(), "formatting a value of type " + t->toString());
                break;
            }
            if (!s) continue;
            parts.push_back(s);
            toRelease.push_back(s);
        }
        llvm::Value* result;
        if (parts.empty()) {
            result = strConst("");
        } else {
            llvm::Value* arr = entryAlloca(llvm::ArrayType::get(strTy_, parts.size()), "fmt.parts");
            for (size_t i = 0; i < parts.size(); ++i)
                B.CreateStore(parts[i], B.CreateConstInBoundsGEP2_32(llvm::ArrayType::get(strTy_, parts.size()), arr, 0, (unsigned)i));
            result = B.CreateCall(rt("vex_str_concat_n", strTy_, {ptrTy(), i64()}), {arr, ci64(parts.size())});
        }
        for (auto* s : toRelease) callStr("vex_str_release", llvm::Type::getVoidTy(C), {}, s);
        flushTemps(mark);
        return {result, true};
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Aggregates
    // ═══════════════════════════════════════════════════════════════════════════

    Val genStructLit(StructLitExpr* s) {
        const Type* t = s->sem.type;
        AggInfo* a = aggOf(t);
        llvm::Value* slot = entryAlloca(lty(t), "lit");
        B.CreateStore(zeroOf(t), slot);
        llvm::Value* spread = nullptr;
        if (s->spreadFrom) spread = spill(expr(s->spreadFrom, false).v, "spread");
        std::vector<bool> given(a->fields.size(), false);
        for (auto& f : s->fields) {
            const FieldInfo* fi = a->field(f.name);
            if (!fi) continue;
            given[fi->index] = true;
            llvm::Value* v = expr(f.value, true).v;
            B.CreateStore(v, a->isUnion ? slot : fieldPtr(slot, t, fi->index));
        }
        for (auto& fi : a->fields) {
            if (given[fi.index]) continue;
            llvm::Value* dst = a->isUnion ? slot : fieldPtr(slot, t, fi.index);
            if (spread) {
                llvm::Value* src = fieldPtr(spread, t, fi.index);
                if (moveOnly(fi.type) && needsDropT(fi.type)) {
                    fail(s->location(), "struct update '..' cannot copy the move-only field '" + std::string(fi.name) + "'");
                    continue;
                }
                B.CreateStore(loadFrom(src, fi.type), dst);
                retainAt(dst, fi.type);
            } else if (fi.defaultValue) {
                B.CreateStore(expr(fi.defaultValue, true).v, dst);
            }
        }
        return {loadFrom(slot, t), true};
    }

    Val genListLit(ListExpr* l) {
        const Type* t = l->sem.type;
        if (t->kind == TypeKind::Array) {
            llvm::Value* agg = llvm::UndefValue::get(lty(t));
            for (size_t i = 0; i < l->elements.size(); ++i)
                agg = B.CreateInsertValue(agg, expr(l->elements[i], true).v, (unsigned)i);
            return {agg, true};
        }
        if (t->kind != TypeKind::List) { fail(l->location(), "list literal of type " + t->toString()); return {}; }
        // dynamic list: initialise in place, reserve, push each element
        llvm::Value* slot = entryAlloca(listTy_, "list");
        B.CreateStore(zeroOf(t), slot);
        if (!l->elements.empty())
            B.CreateCall(rt("vex_list_reserve", llvm::Type::getVoidTy(C), {ptrTy(), i64()}), {slot, ci64(l->elements.size())});
        for (auto* el : l->elements) {
            llvm::Value* ev = expr(el, true).v;
            B.CreateCall(rt("vex_vec_push", llvm::Type::getVoidTy(C), {ptrTy(), ptrTy()}), {slot, spill(ev, "elem")});
        }
        return {B.CreateLoad(listTy_, slot), true};
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Arithmetic
    // ═══════════════════════════════════════════════════════════════════════════

    void panicOverflow(SourceLocation loc) {
        B.CreateCall(rt("vex_panic_overflow", llvm::Type::getVoidTy(C), {ptrTy(), i32()}, true), {locFile(loc), locLine(loc)});
        B.CreateUnreachable();
    }

    llvm::Value* checkedOp(llvm::Intrinsic::ID id, llvm::Value* l, llvm::Value* r, SourceLocation loc) {
        llvm::Value* res = B.CreateBinaryIntrinsic(id, l, r);
        llvm::Value* ovf = B.CreateExtractValue(res, 1);
        auto* ok = newBB("ovf.ok");
        auto* bad = newBB("ovf.panic");
        B.CreateCondBr(ovf, bad, ok);
        B.SetInsertPoint(bad);
        panicOverflow(loc);
        B.SetInsertPoint(ok);
        return B.CreateExtractValue(res, 0);
    }

    llvm::Value* arith(TokenKind op, llvm::Value* l, llvm::Value* r, const Type* t, SourceLocation loc) {
        if (t->isFloat()) {
            switch (op) {
            case TokenKind::Plus: return B.CreateFAdd(l, r);
            case TokenKind::Minus: return B.CreateFSub(l, r);
            case TokenKind::Star: return B.CreateFMul(l, r);
            case TokenKind::Slash: return B.CreateFDiv(l, r);
            case TokenKind::Percent: return B.CreateFRem(l, r);
            default: break;
            }
            fail(loc, "float operator"); return l;
        }
        const bool sgn = t->isInt() ? t->isSigned : false;
        const bool chk = debugChecks() && t->isInt();
        using I = llvm::Intrinsic::ID;
        switch (op) {
        case TokenKind::Plus:
            return chk ? checkedOp(sgn ? llvm::Intrinsic::sadd_with_overflow : llvm::Intrinsic::uadd_with_overflow, l, r, loc) : B.CreateAdd(l, r);
        case TokenKind::Minus:
            return chk ? checkedOp(sgn ? llvm::Intrinsic::ssub_with_overflow : llvm::Intrinsic::usub_with_overflow, l, r, loc) : B.CreateSub(l, r);
        case TokenKind::Star:
            return chk ? checkedOp(sgn ? llvm::Intrinsic::smul_with_overflow : llvm::Intrinsic::umul_with_overflow, l, r, loc) : B.CreateMul(l, r);
        case TokenKind::Slash: case TokenKind::Percent: {
            auto* zero = B.CreateICmpEQ(r, llvm::ConstantInt::get(r->getType(), 0));
            auto* ok = newBB("div.ok"); auto* bad = newBB("div.zero");
            B.CreateCondBr(zero, bad, ok);
            B.SetInsertPoint(bad);
            panicAt(loc, op == TokenKind::Slash ? "division by zero" : "remainder by zero");
            B.SetInsertPoint(ok);
            if (sgn && debugChecks()) {
                unsigned bits = l->getType()->getIntegerBitWidth();
                auto* isMin = B.CreateICmpEQ(l, llvm::ConstantInt::get(l->getType(), llvm::APInt::getSignedMinValue(bits)));
                auto* isNeg1 = B.CreateICmpEQ(r, llvm::ConstantInt::getSigned(r->getType(), -1));
                auto* o2 = newBB("div.ovf.ok"); auto* b2 = newBB("div.ovf");
                B.CreateCondBr(B.CreateAnd(isMin, isNeg1), b2, o2);
                B.SetInsertPoint(b2);
                panicOverflow(loc);
                B.SetInsertPoint(o2);
            }
            if (op == TokenKind::Slash) return sgn ? B.CreateSDiv(l, r) : B.CreateUDiv(l, r);
            return sgn ? B.CreateSRem(l, r) : B.CreateURem(l, r);
        }
        case TokenKind::Amp: return B.CreateAnd(l, r);
        case TokenKind::Pipe: return B.CreateOr(l, r);
        case TokenKind::Caret: return B.CreateXor(l, r);
        case TokenKind::LShift: case TokenKind::RShift: {
            unsigned bits = l->getType()->getIntegerBitWidth();
            if (debugChecks()) {
                auto* tooBig = B.CreateICmpUGE(r, llvm::ConstantInt::get(r->getType(), bits));
                auto* ok = newBB("shl.ok"); auto* bad = newBB("shl.big");
                B.CreateCondBr(tooBig, bad, ok);
                B.SetInsertPoint(bad);
                panicAt(loc, "shift amount is too large");
                B.SetInsertPoint(ok);
            }
            if (op == TokenKind::LShift) return B.CreateShl(l, r);
            return sgn ? B.CreateAShr(l, r) : B.CreateLShr(l, r);
        }
        default: break;
        }
        (void)sizeof(I);
        fail(loc, "arithmetic operator");
        return l;
    }

    llvm::Value* compare(TokenKind op, llvm::Value* l, llvm::Value* r, const Type* t) {
        if (t->isFloat()) {
            switch (op) {
            case TokenKind::Eq: return B.CreateFCmpOEQ(l, r);
            case TokenKind::NotEq: return B.CreateFCmpUNE(l, r);
            case TokenKind::Less: return B.CreateFCmpOLT(l, r);
            case TokenKind::LessEq: return B.CreateFCmpOLE(l, r);
            case TokenKind::Greater: return B.CreateFCmpOGT(l, r);
            default: return B.CreateFCmpOGE(l, r);
            }
        }
        if (t->isStr() && op != TokenKind::Eq && op != TokenKind::NotEq) {
            llvm::Value* cmp = callStr("vex_str_cmp", i32(), {}, l, {B.CreateExtractValue(r, 0), B.CreateExtractValue(r, 1)});
            llvm::Value* zero = ci32(0);
            switch (op) {
            case TokenKind::Less: return B.CreateICmpSLT(cmp, zero);
            case TokenKind::LessEq: return B.CreateICmpSLE(cmp, zero);
            case TokenKind::Greater: return B.CreateICmpSGT(cmp, zero);
            default: return B.CreateICmpSGE(cmp, zero);
            }
        }
        if (t->isStr()) {
            llvm::Value* eq = callStr("vex_str_eq", i1(), {}, l, {B.CreateExtractValue(r, 0), B.CreateExtractValue(r, 1)});
            return op == TokenKind::NotEq ? B.CreateNot(eq) : eq;
        }
        bool sgn = (t->isInt() && t->isSigned) || (t->kind == TypeKind::Enum && isScalarEnum(t));
        switch (op) {
        case TokenKind::Eq: return B.CreateICmpEQ(l, r);
        case TokenKind::NotEq: return B.CreateICmpNE(l, r);
        case TokenKind::Less: return sgn ? B.CreateICmpSLT(l, r) : B.CreateICmpULT(l, r);
        case TokenKind::LessEq: return sgn ? B.CreateICmpSLE(l, r) : B.CreateICmpULE(l, r);
        case TokenKind::Greater: return sgn ? B.CreateICmpSGT(l, r) : B.CreateICmpUGT(l, r);
        default: return sgn ? B.CreateICmpSGE(l, r) : B.CreateICmpUGE(l, r);
        }
    }

    Val genBinary(ExprNode* e, BinaryExpr* b) {
        const TokenKind op = b->op;
        if (op == TokenKind::AmpAmp || op == TokenKind::PipePipe || op == TokenKind::KW_and || op == TokenKind::KW_or) {
            const bool isAnd = op == TokenKind::AmpAmp || op == TokenKind::KW_and;
            llvm::Value* l = toBool(expr(b->left, false).v);
            llvm::BasicBlock* lhsEnd = B.GetInsertBlock();
            auto* rhsBB = newBB(isAnd ? "and.rhs" : "or.rhs");
            auto* done = newBB(isAnd ? "and.done" : "or.done");
            if (isAnd) B.CreateCondBr(l, rhsBB, done); else B.CreateCondBr(l, done, rhsBB);
            B.SetInsertPoint(rhsBB);
            size_t mark = fs_->temps.size();
            llvm::Value* r = toBool(expr(b->right, false).v);
            flushTemps(mark);
            llvm::BasicBlock* rhsEnd = B.GetInsertBlock();
            B.CreateBr(done);
            B.SetInsertPoint(done);
            auto* phi = B.CreatePHI(i1(), 2);
            phi->addIncoming(isAnd ? cbool(false) : cbool(true), lhsEnd);
            phi->addIncoming(r, rhsEnd);
            return {phi, false};
        }

        const Type* lt = b->left->sem.type;
        // x == null / x != null
        if ((op == TokenKind::Eq || op == TokenKind::NotEq) &&
            (lt->isOptional() || b->right->sem.type->isOptional()) &&
            (lt->kind == TypeKind::Null || b->right->sem.type->kind == TypeKind::Null)) {
            ExprNode* opt = lt->isOptional() ? b->left : b->right;
            llvm::Value* v = expr(opt, false).v;
            llvm::Value* some = optIsSome(v, opt->sem.type);
            return {op == TokenKind::Eq ? B.CreateNot(some) : some, false};
        }

        llvm::Value* l = expr(b->left, false).v;
        llvm::Value* r = expr(b->right, false).v;
        switch (op) {
        case TokenKind::Eq: case TokenKind::NotEq: case TokenKind::Less: case TokenKind::LessEq:
        case TokenKind::Greater: case TokenKind::GreaterEq:
            return {compare(op, l, r, lt), false};
        default: break;
        }
        if (op == TokenKind::Plus && lt->isStr()) {
            llvm::Value* res = callStr("vex_str_concat2", strTy_, {}, l, {B.CreateExtractValue(r, 0), B.CreateExtractValue(r, 1)});
            return {res, true};
        }
        return {arith(op, l, r, e->sem.type, e->location()), false};
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Unary, assignment
    // ═══════════════════════════════════════════════════════════════════════════

    Val genUnary(ExprNode* e, UnaryExpr* u, bool wantOwned) {
        if (llvm::Constant* c = foldConst(e)) return {c, false};
        const Type* t = e->sem.type;
        switch (u->op) {
        case TokenKind::Minus: {
            llvm::Value* v = expr(u->operand, false).v;
            if (t->isFloat()) return {B.CreateFNeg(v), false};
            if (debugChecks() && t->isSigned) return {checkedOp(llvm::Intrinsic::ssub_with_overflow, llvm::ConstantInt::get(v->getType(), 0), v, e->location()), false};
            return {B.CreateNeg(v), false};
        }
        case TokenKind::Plus: return {expr(u->operand, false).v, false};
        case TokenKind::Bang: case TokenKind::KW_not: return {B.CreateNot(toBool(expr(u->operand, false).v)), false};
        case TokenKind::Tilde: return {B.CreateNot(expr(u->operand, false).v), false};
        case TokenKind::Amp:
            if (isPlace(u->operand)) return {addr(u->operand), false};
            return {spill(expr(u->operand, false).v, "ref"), false};
        case TokenKind::Star: return readPlace(e, wantOwned);
        case TokenKind::PlusPlus: case TokenKind::MinusMinus: {
            llvm::Value* p = addr(u->operand);
            llvm::Value* old = B.CreateLoad(lty(t), p);
            llvm::Value* one = llvm::ConstantInt::get(old->getType(), 1);
            llvm::Value* nw = arith(u->op == TokenKind::PlusPlus ? TokenKind::Plus : TokenKind::Minus, old, one, t, e->location());
            B.CreateStore(nw, p);
            return {u->isPostfix ? old : nw, false};
        }
        case TokenKind::KW_move: case TokenKind::KW_copy:
            return exprRaw(u->operand, true);
        default:
            fail(e->location(), "unary operator");
            return {};
        }
    }

    void storeInto(llvm::Value* dst, llvm::Value* v, const Type* t, ExprNode* targetExpr) {
        // The new value is owned; the old one is destroyed first (if the variable holds one).
        if (needsDropT(t)) {
            Entity* root = (targetExpr->kind() == ASTNodeKind::IdentExpr || targetExpr->kind() == ASTNodeKind::SelfExpr)
                               ? targetExpr->sem.entity : nullptr;
            if (root && fs_->flags.count(root)) {
                auto* run = newBB("assign.drop"); auto* go = newBB("assign.store");
                B.CreateCondBr(B.CreateLoad(i1(), fs_->flags[root]), run, go);
                B.SetInsertPoint(run);
                dropAt(dst, t);
                B.CreateBr(go);
                B.SetInsertPoint(go);
                B.CreateStore(v, dst);
                markLive(root);
                return;
            }
            dropAt(dst, t);
        }
        B.CreateStore(v, dst);
    }

    void genAssign(AssignExpr* a) {
        if (a->target->is(ASTNodeKind::TupleExpr)) {
            auto* tt = a->target->as<TupleExpr>();
            auto* vt = a->value->as<TupleExpr>();
            std::vector<llvm::Value*> vals;
            for (auto* v : vt->elements) vals.push_back(expr(v, true).v);
            for (size_t i = 0; i < tt->elements.size(); ++i)
                storeInto(addr(tt->elements[i]), vals[i], tt->elements[i]->sem.type, tt->elements[i]);
            return;
        }
        if (isMapIndex(a->target)) { genMapAssign(a); return; }
        const Type* t = a->target->sem.type;
        if (a->op == TokenKind::Assign) {
            llvm::Value* v = expr(a->value, true).v;
            storeInto(addr(a->target), v, t, a->target);
            return;
        }
        llvm::Value* p = addr(a->target);
        llvm::Value* old = B.CreateLoad(lty(t), p);
        llvm::Value* rhs = expr(a->value, false).v;
        llvm::Value* nv;
        if (a->op == TokenKind::PlusAssign && t->isStr()) {
            nv = callStr("vex_str_concat2", strTy_, {}, old, {B.CreateExtractValue(rhs, 0), B.CreateExtractValue(rhs, 1)});
            callStr("vex_str_release", llvm::Type::getVoidTy(C), {}, old);
            B.CreateStore(nv, p);
            return;
        }
        TokenKind bop;
        switch (a->op) {
        case TokenKind::PlusAssign: bop = TokenKind::Plus; break;
        case TokenKind::MinusAssign: bop = TokenKind::Minus; break;
        case TokenKind::StarAssign: bop = TokenKind::Star; break;
        case TokenKind::SlashAssign: bop = TokenKind::Slash; break;
        case TokenKind::PercentAssign: bop = TokenKind::Percent; break;
        case TokenKind::AmpAssign: bop = TokenKind::Amp; break;
        case TokenKind::PipeAssign: bop = TokenKind::Pipe; break;
        case TokenKind::CaretAssign: bop = TokenKind::Caret; break;
        case TokenKind::LShiftAssign: bop = TokenKind::LShift; break;
        case TokenKind::RShiftAssign: bop = TokenKind::RShift; break;
        default: fail(a->location(), "compound assignment operator"); return;
        }
        nv = arith(bop, old, rhs, t, a->location());
        B.CreateStore(nv, p);
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Member / index / conversions
    // ═══════════════════════════════════════════════════════════════════════════

    Val genMember(ExprNode* e, MemberExpr* m, bool wantOwned) {
        (void)m;
        switch ((Res)e->sem.kind) {
        case Res::Field: case Res::TupleField: return readPlace(e, wantOwned);
        case Res::UnitVariant: return {enumUnit(e->sem.type, e->sem.index), false};
        case Res::FnRef: return {fatFn(e->sem.entity), false};
        case Res::ConstVal: {
            Entity* en = e->sem.entity;
            if (llvm::Constant* c = foldConst(en->constValue)) return {c, true};
            return {loadFrom(globalFor(en), e->sem.type), false};
        }
        case Res::Global: return {loadFrom(globalFor(e->sem.entity), e->sem.type), false};
        default: fail(e->location(), "member expression"); return {};
        }
    }

    Val genIndex(ExprNode* e, IndexExpr* ix, bool wantOwned) {
        const Type* bt = derefOf(ix->base->sem.type);
        if (bt->kind == TypeKind::Map) return genMapIndex(e, ix);
        if (bt->isStr()) {
            llvm::Value* s = expr(ix->base, false).v;
            llvm::Value* i = asIndex(ix->index);
            llvm::Value* len = B.CreateExtractValue(s, 1);
            i = boundsChecked(i, len, e->location());
            llvm::Value* p = B.CreateInBoundsGEP(i8(), B.CreateExtractValue(s, 0), {i});
            return {B.CreateLoad(i8(), p), false};
        }
        return readPlace(e, wantOwned);
    }

    llvm::Value* convert(llvm::Value* v, const Type* from, const Type* to) {
        if (from == to) return v;
        auto isIntLike = [&](const Type* t) { return t->isInt() || t->kind == TypeKind::Char || t->isBool() ||
                                                    (t->kind == TypeKind::Enum && isScalarEnum(t)); };
        auto isSignedT = [&](const Type* t) { return (t->isInt() && t->isSigned) || (t->kind == TypeKind::Enum); };
        if (isIntLike(from) && isIntLike(to)) {
            llvm::Type* tt = lty(to);
            if (v->getType() == tt) return v;
            if (tt->getIntegerBitWidth() < v->getType()->getIntegerBitWidth()) return B.CreateTrunc(v, tt);
            return isSignedT(from) ? B.CreateSExt(v, tt) : B.CreateZExt(v, tt);
        }
        if (isIntLike(from) && to->isFloat())
            return isSignedT(from) ? B.CreateSIToFP(v, lty(to)) : B.CreateUIToFP(v, lty(to));
        if (from->isFloat() && isIntLike(to)) {
            auto id = isSignedT(to) ? llvm::Intrinsic::fptosi_sat : llvm::Intrinsic::fptoui_sat;
            return B.CreateIntrinsic(id, {lty(to), v->getType()}, {v});
        }
        if (from->isFloat() && to->isFloat())
            return from->bits < to->bits ? B.CreateFPExt(v, lty(to)) : B.CreateFPTrunc(v, lty(to));
        if ((from->kind == TypeKind::Ptr || from->kind == TypeKind::Ref) && to->kind == TypeKind::Ptr) return v;
        if (from->kind == TypeKind::Ptr && to->isInt()) return B.CreatePtrToInt(v, lty(to));
        if (from->isInt() && to->kind == TypeKind::Ptr) return B.CreateIntToPtr(v, lty(to));
        return v;
    }

    Val genCast(CastExpr* c) {
        Val v = expr(c->expr, false);
        return {convert(v.v, c->expr->sem.type, c->sem.type), false};
    }

    Val genCoerce(CoerceExpr* c, bool wantOwned) {
        const Type* from = c->inner->sem.type;
        const Type* to = c->sem.type;
        if (from->isNever()) {
            exprRaw(c->inner, true);
            ensureInsertPoint();
            llvm::Type* lt = lty(to);
            return {lt->isVoidTy() ? nullptr : llvm::UndefValue::get(lt), false};
        }
        if (to->isOptional()) {
            if (from->kind == TypeKind::Null) { exprRaw(c->inner, false); return {optNone(to), false}; }
            if (from == to->elem) {
                Val iv = exprRaw(c->inner, wantOwned);
                return {optSome(iv.v, to), iv.owned};
            }
        }
        Val iv = exprRaw(c->inner, wantOwned);
        if (from->isInt() && to->isInt())
            return {from->isSigned ? B.CreateSExt(iv.v, lty(to)) : B.CreateZExt(iv.v, lty(to)), false};
        if (from->isFloat() && to->isFloat()) return {B.CreateFPExt(iv.v, lty(to)), false};
        return iv;   // &mut T -> &T and friends share a representation
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // if / blocks as expressions
    // ═══════════════════════════════════════════════════════════════════════════

    Val genIfExpr(IfExpr* i) {
        const Type* t = i->sem.type;
        const bool hasValue = !t->isVoid() && !t->isNever() && i->elseBranch;
        if (i->ifLetPattern) {
            llvm::Value* slot = hasValue ? entryAlloca(lty(t), "iflet.val") : nullptr;
            auto* done = newBB("iflet.end");
            auto* elseBB = newBB("iflet.else");
            genIfLet(i->condition, i->ifLetPattern, elseBB, done, [&]() {
                size_t mk = fs_->temps.size();
                Val v = exprRaw(i->thenBranch, true);
                if (hasValue && v.v && !terminated()) B.CreateStore(v.v, slot);
                else if (v.owned && v.v && i->thenBranch->sem.type) dropVal(v.v, i->thenBranch->sem.type);
                flushTemps(mk);
            });
            B.SetInsertPoint(elseBB);
            if (i->elseBranch) {
                size_t mk = fs_->temps.size();
                Val v = exprRaw(i->elseBranch, true);
                if (hasValue && v.v && !terminated()) B.CreateStore(v.v, slot);
                else if (v.owned && v.v && i->elseBranch->sem.type) dropVal(v.v, i->elseBranch->sem.type);
                flushTemps(mk);
            }
            branchTo(done);
            B.SetInsertPoint(done);
            if (!hasValue) return {};
            return {B.CreateLoad(lty(t), slot), true};
        }
        size_t condMark = fs_->temps.size();
        llvm::Value* cond = toBool(expr(i->condition, false).v);
        flushTemps(condMark);             // temporaries of the condition die before the branch
        auto* thenBB = newBB("if.then");
        auto* elseBB = i->elseBranch ? newBB("if.else") : nullptr;
        auto* doneBB = newBB("if.end");
        B.CreateCondBr(cond, thenBB, elseBB ? elseBB : doneBB);
        llvm::Value* slot = hasValue ? entryAlloca(lty(t), "if.val") : nullptr;

        auto branch = [&](ExprNode* br) {
            size_t mark = fs_->temps.size();
            Val v = exprRaw(br, true);
            if (hasValue && v.v && !terminated()) B.CreateStore(v.v, slot);
            else if (v.owned && v.v && br->sem.type) dropVal(v.v, br->sem.type);
            flushTemps(mark);
            branchTo(doneBB);
        };
        B.SetInsertPoint(thenBB);
        branch(i->thenBranch);
        if (elseBB) { B.SetInsertPoint(elseBB); branch(i->elseBranch); }
        B.SetInsertPoint(doneBB);
        if (!hasValue) return {};
        return {B.CreateLoad(lty(t), slot), true};
    }

    Val genBlockValue(BlockStmt* b, const Type* t) {
        pushScope();
        for (auto* s : b->stmts) genStmt(s);
        Val v;
        size_t mark = fs_->temps.size();
        if (b->trailingExpr && !terminated()) {
            v = exprRaw(b->trailingExpr, true);
            if (t && (t->isVoid() || t->isNever()) && v.owned && v.v) { dropVal(v.v, b->trailingExpr->sem.type); v = {}; }
        }
        flushTemps(mark);
        popScope();
        if (t && (t->isVoid() || t->isNever())) return {};
        return v;
    }


    // ═══════════════════════════════════════════════════════════════════════════
    // Zero values and compiler-known methods
    // ═══════════════════════════════════════════════════════════════════════════

    // The value of a type before initialisation (RULE SI2). Lists carry their element size
    // from the start so `push` works on a freshly declared list.
    llvm::Constant* zeroOf(const Type* t) {
        llvm::Type* lt = lty(t);
        switch (t->kind) {
        case TypeKind::List:
            return llvm::ConstantStruct::get(listTy_, {llvm::ConstantPointerNull::get(ptrTy()), ci64(0), ci64(0), ci64(sizeOf(t->elem))});
        case TypeKind::Struct: {
            AggInfo* a = aggOf(t);
            if (!a || a->isUnion || a->fields.empty()) return llvm::Constant::getNullValue(lt);
            std::vector<llvm::Constant*> el;
            for (auto& f : a->fields) el.push_back(zeroOf(f.type));
            return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(lt), el);
        }
        case TypeKind::Tuple: {
            std::vector<llvm::Constant*> el;
            for (auto* e : t->elems) el.push_back(zeroOf(e));
            return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(lt), el);
        }
        case TypeKind::Array: {
            std::vector<llvm::Constant*> el(t->count, zeroOf(t->elem));
            return llvm::ConstantArray::get(llvm::cast<llvm::ArrayType>(lt), el);
        }
        default:
            return llvm::Constant::getNullValue(lt);
        }
    }

    llvm::Value* listLen(llvm::Value* lp) { return B.CreateLoad(i64(), B.CreateStructGEP(listTy_, lp, 1)); }
    llvm::Value* listData(llvm::Value* lp) { return B.CreateLoad(ptrTy(), B.CreateStructGEP(listTy_, lp, 0)); }

    llvm::Value* splitStrArg(llvm::Value* s, std::vector<llvm::Value*>& out) {
        out.push_back(B.CreateExtractValue(s, 0));
        out.push_back(B.CreateExtractValue(s, 1));
        return s;
    }

    // Calls a runtime function taking only `str` arguments (each split into two scalars).
    llvm::Value* callStrN(const char* name, llvm::Type* ret, std::vector<llvm::Value*> strs, std::vector<llvm::Value*> extra = {}) {
        std::vector<llvm::Type*> pts;
        std::vector<llvm::Value*> args;
        for (auto* s : strs) { splitStrArg(s, args); pts.push_back(ptrTy()); pts.push_back(i64()); }
        for (auto* x : extra) { args.push_back(x); pts.push_back(x->getType()); }
        return B.CreateCall(rt(name, ret, pts), args);
    }

    // A list element copied out of the list: retained when it is reference counted.
    llvm::Value* copyElem(llvm::Value* ep, const Type* el, SourceLocation loc) {
        llvm::Value* v = loadFrom(ep, el);
        if (needsDropT(el)) {
            if (moveOnly(el)) fail(loc, "cannot copy a non-Copy list element; use 'remove'/'pop' to take it out");
            else retainVal(v, el);
        }
        return v;
    }

    Val genBuiltin(ExprNode* e, CallExpr* c) {
        const Bi id = (Bi)e->sem.index;
        if (id == Bi::Panic || id == Bi::Assert) return genBuiltinFn(e, c, id);
        auto* m = c->callee->as<MemberExpr>();
        if (id >= Bi::OptUnwrap && id <= Bi::ResErr) return genOptResBuiltin(e, c, m, id);
        if (id >= Bi::MapLen && id <= Bi::SetClear) return genMapSetBuiltin(e, c, m, id);
        const Type* rt_ = e->sem.type;
        const Type* recvTy = derefOf(m->base->sem.type);
        auto borrow = [&](size_t i) { return expr(c->args[i].value, false).v; };
        auto owned = [&](size_t i) { return expr(c->args[i].value, true).v; };
        auto recvStr = [&]() -> llvm::Value* {
            if (isPtrToAgg(m->base->sem.type)) return loadFrom(aggregateAddr(m->base), recvTy);
            return expr(m->base, false).v;
        };
        const SourceLocation loc = e->location();

        switch (id) {
        // ── str ──────────────────────────────────────────────────────────────
        case Bi::StrLen: return {B.CreateExtractValue(recvStr(), 1), false};
        case Bi::StrIsEmpty: return {B.CreateICmpEQ(B.CreateExtractValue(recvStr(), 1), ci64(0)), false};
        case Bi::StrContains:   { auto s = recvStr(); return {callStrN("vex_str_contains", i1(), {s, borrow(0)}), false}; }
        case Bi::StrStartsWith: { auto s = recvStr(); return {callStrN("vex_str_starts_with", i1(), {s, borrow(0)}), false}; }
        case Bi::StrEndsWith:   { auto s = recvStr(); return {callStrN("vex_str_ends_with", i1(), {s, borrow(0)}), false}; }
        case Bi::StrIndexOf: {
            auto s = recvStr();
            llvm::Value* r = callStrN("vex_str_index_of", i64(), {s, borrow(0)});
            llvm::Value* some = B.CreateICmpSGE(r, ci64(0));
            llvm::Value* o = llvm::Constant::getNullValue(lty(rt_));
            o = B.CreateInsertValue(o, some, 0);
            return {B.CreateInsertValue(o, r, 1), false};
        }
        case Bi::StrTrim:      return {callStrN("vex_str_trim", strTy_, {recvStr()}), true};
        case Bi::StrTrimStart: return {callStrN("vex_str_trim_start", strTy_, {recvStr()}), true};
        case Bi::StrTrimEnd:   return {callStrN("vex_str_trim_end", strTy_, {recvStr()}), true};
        case Bi::StrUpper:     return {callStrN("vex_str_upper", strTy_, {recvStr()}), true};
        case Bi::StrLower:     return {callStrN("vex_str_lower", strTy_, {recvStr()}), true};
        case Bi::StrRepeat:    { auto s = recvStr(); return {callStrN("vex_str_repeat", strTy_, {s}, {borrow(0)}), true}; }
        case Bi::StrReplace:   { auto s = recvStr(); auto a = borrow(0); auto b = borrow(1); return {callStrN("vex_str_replace", strTy_, {s, a, b}), true}; }
        case Bi::StrCharCount: return {callStrN("vex_str_char_count", i64(), {recvStr()}), false};
        case Bi::StrClone: { auto s = recvStr(); retainVal(s, recvTy); return {s, true}; }
        case Bi::StrSplit: {
            auto s = recvStr();
            auto sep = borrow(0);
            llvm::Value* out = entryAlloca(listTy_, "split");
            std::vector<llvm::Value*> args{out};
            splitStrArg(s, args); splitStrArg(sep, args);
            B.CreateCall(rt("vex_str_split", llvm::Type::getVoidTy(C), {ptrTy(), ptrTy(), i64(), ptrTy(), i64()}), args);
            return {B.CreateLoad(listTy_, out), true};
        }

        // ── arrays ───────────────────────────────────────────────────────────
        case Bi::ArrayLen: return {ci64(recvTy->count), false};

        // ── lists ────────────────────────────────────────────────────────────
        default: break;
        }

        llvm::Value* lp = aggregateAddr(m->base);
        const Type* el = recvTy->elem;
        const uint64_t esz = el ? sizeOf(el) : 0;
        auto elemPtr = [&](llvm::Value* idx) { return B.CreateGEP(i8(), listData(lp), B.CreateMul(idx, ci64(esz))); };
        auto outOfRange = [&](llvm::Value* bad, const char* msg) {
            auto* ok = newBB("list.ok"); auto* oob = newBB("list.oob");
            B.CreateCondBr(bad, oob, ok);
            B.SetInsertPoint(oob);
            panicAt(loc, msg);
            B.SetInsertPoint(ok);
        };

        switch (id) {
        case Bi::ListLen: return {listLen(lp), false};
        case Bi::ListIsEmpty: return {B.CreateICmpEQ(listLen(lp), ci64(0)), false};
        case Bi::ListPush: {
            llvm::Value* v = owned(0);
            B.CreateCall(rt("vex_vec_push", llvm::Type::getVoidTy(C), {ptrTy(), ptrTy()}), {lp, spill(v, "elem")});
            return {};
        }
        case Bi::ListPop: {
            llvm::Value* len = listLen(lp);
            llvm::Value* slot = entryAlloca(lty(rt_), "pop");
            B.CreateStore(optNone(rt_), slot);
            auto* some = newBB("pop.some"); auto* done = newBB("pop.done");
            B.CreateCondBr(B.CreateICmpNE(len, ci64(0)), some, done);
            B.SetInsertPoint(some);
            llvm::Value* last = B.CreateSub(len, ci64(1));
            llvm::Value* v = loadFrom(elemPtr(last), el);
            B.CreateStore(last, B.CreateStructGEP(listTy_, lp, 1));
            B.CreateStore(optSome(v, rt_), slot);
            B.CreateBr(done);
            B.SetInsertPoint(done);
            return {B.CreateLoad(lty(rt_), slot), needsDropT(rt_)};
        }
        case Bi::ListClear: {
            if (needsDropT(el)) {
                llvm::Value* len = listLen(lp);
                loop(len, [&](llvm::Value* i) { dropAt(elemPtr(i), el); });
            }
            B.CreateStore(ci64(0), B.CreateStructGEP(listTy_, lp, 1));
            return {};
        }
        case Bi::ListClone: {
            llvm::Value* out = entryAlloca(listTy_, "clone");
            B.CreateStore(zeroOf(recvTy), out);
            llvm::Value* len = listLen(lp);
            B.CreateCall(rt("vex_list_reserve", llvm::Type::getVoidTy(C), {ptrTy(), i64()}), {out, len});
            llvm::Value* src = listData(lp);
            llvm::Value* dst = B.CreateLoad(ptrTy(), B.CreateStructGEP(listTy_, out, 0));
            loop(len, [&](llvm::Value* i) {
                llvm::Value* off = B.CreateMul(i, ci64(esz));
                llvm::Value* d = B.CreateGEP(i8(), dst, off);
                B.CreateStore(loadFrom(B.CreateGEP(i8(), src, off), el), d);
                retainAt(d, el);
            });
            B.CreateStore(len, B.CreateStructGEP(listTy_, out, 1));
            return {B.CreateLoad(listTy_, out), true};
        }
        case Bi::ListInsert: {
            llvm::Value* idx = borrow(0);
            llvm::Value* v = owned(1);
            outOfRange(B.CreateICmpUGT(idx, listLen(lp)), "insert index out of range");
            B.CreateCall(rt("vex_vec_insert", llvm::Type::getVoidTy(C), {ptrTy(), i64(), ptrTy()}), {lp, idx, spill(v, "elem")});
            return {};
        }
        case Bi::ListRemove: {
            llvm::Value* idx = borrow(0);
            outOfRange(B.CreateICmpUGE(idx, listLen(lp)), "remove index out of range");
            llvm::Value* v = loadFrom(elemPtr(idx), el);
            B.CreateCall(rt("vex_vec_remove", llvm::Type::getVoidTy(C), {ptrTy(), i64()}), {lp, idx});
            return {v, needsDropT(el)};
        }
        case Bi::ListReserve:
            B.CreateCall(rt("vex_list_reserve", llvm::Type::getVoidTy(C), {ptrTy(), i64()}), {lp, borrow(0)});
            return {};
        case Bi::ListGet: case Bi::ListFirst: case Bi::ListLast: {
            llvm::Value* len = listLen(lp);
            llvm::Value* idx = id == Bi::ListGet ? borrow(0)
                             : id == Bi::ListFirst ? (llvm::Value*)ci64(0) : B.CreateSub(len, ci64(1));
            llvm::Value* slot = entryAlloca(lty(rt_), "elem.opt");
            B.CreateStore(optNone(rt_), slot);
            auto* some = newBB("get.some"); auto* done = newBB("get.done");
            B.CreateCondBr(B.CreateICmpULT(idx, len), some, done);   // len == 0 wraps `last` to a huge index
            B.SetInsertPoint(some);
            B.CreateStore(optSome(copyElem(elemPtr(idx), el, loc), rt_), slot);
            B.CreateBr(done);
            B.SetInsertPoint(done);
            return {B.CreateLoad(lty(rt_), slot), needsDropT(rt_)};
        }
        case Bi::ListContains: {
            llvm::Value* needle = borrow(0);
            llvm::Value* len = listLen(lp);
            llvm::Value* found = entryAlloca(i1(), "found");
            B.CreateStore(cbool(false), found);
            auto* head = newBB("has.head"); auto* body = newBB("has.body");
            auto* step = newBB("has.step"); auto* done = newBB("has.done");
            llvm::Value* idx = entryAlloca(i64(), "has.i");
            B.CreateStore(ci64(0), idx);
            B.CreateBr(head);
            B.SetInsertPoint(head);
            llvm::Value* i = B.CreateLoad(i64(), idx);
            B.CreateCondBr(B.CreateICmpULT(i, len), body, done);
            B.SetInsertPoint(body);
            llvm::Value* hit = compare(TokenKind::Eq, loadFrom(elemPtr(i), el), needle, el);
            B.CreateStore(hit, found);
            B.CreateCondBr(hit, done, step);
            B.SetInsertPoint(step);
            B.CreateStore(B.CreateAdd(i, ci64(1)), idx);
            B.CreateBr(head);
            B.SetInsertPoint(done);
            return {B.CreateLoad(i1(), found), false};
        }
        default:
            fail(loc, "this built-in method");
            return {};
        }
    }


    // ═══════════════════════════════════════════════════════════════════════════
    // Error handling: ?, ??, ?., Result and optional methods, panic / assert
    // ═══════════════════════════════════════════════════════════════════════════

    // Drops every temporary that is currently pending on this path (without forgetting them:
    // the fall-through path still owns and will drop them).
    void dropPendingTemps(size_t from = 0) {
        for (size_t i = fs_->temps.size(); i-- > from;) dropVal(fs_->temps[i].v, fs_->temps[i].ty);
    }

    // Leaves the function with `v`, after running every cleanup.
    void returnFromHere(llvm::Value* v, bool openDeadBlock = true) {
        dropPendingTemps();
        emitCleanupsDownTo(0);
        if (!v || fs_->retTy->isVoid() || fs_->retTy->isNever() || (fs_->ent && fs_->ent->isInit)) B.CreateRetVoid();
        else B.CreateRet(v);
        if (openDeadBlock) ensureInsertPoint();
    }

    void panicStr(llvm::Value* msg, SourceLocation loc) {
        B.CreateCall(rt("vex_panic", llvm::Type::getVoidTy(C), {ptrTy(), i64(), ptrTy(), i32()}, true),
                     {B.CreateExtractValue(msg, 0), B.CreateExtractValue(msg, 1), locFile(loc), locLine(loc)});
        B.CreateUnreachable();
    }

    Val genErrorProp(ExprNode* e, ErrorPropExpr* ep) {
        const Type* ot = ep->inner->sem.type;
        Val o = exprRaw(ep->inner, true);
        auto* okBB = newBB("prop.ok");
        auto* failBB = newBB("prop.fail");

        if ((Res)e->sem.kind == Res::PropResult) {
            llvm::Value* p = spill(o.v, "prop");
            EnumLayout& L = enumLayout(ot);
            llvm::Value* tag = B.CreateLoad(i32(), B.CreateStructGEP(L.ty, p, 0));
            B.CreateCondBr(B.CreateICmpNE(tag, ci32(0)), failBB, okBB);
            B.SetInsertPoint(failBB);
            const Type* rt = fs_->retTy;                      // Result<U, F>: the error moves across unchanged
            EnumLayout& RL = enumLayout(rt);
            llvm::Value* ret = entryAlloca(RL.ty, "prop.ret");
            B.CreateStore(llvm::Constant::getNullValue(RL.ty), ret);
            B.CreateStore(ci32(1), B.CreateStructGEP(RL.ty, ret, 0));
            B.CreateStore(loadFrom(variantFieldPtr(p, ot, 1, 0), ot->args[1]), variantFieldPtr(ret, rt, 1, 0));
            returnFromHere(B.CreateLoad(RL.ty, ret), false);
            B.SetInsertPoint(okBB);
            const Type* vt = ot->args[0];
            return {loadFrom(variantFieldPtr(p, ot, 0, 0), vt), needsDropT(vt)};
        }
        // optional: null propagates
        B.CreateCondBr(optIsSome(o.v, ot), okBB, failBB);
        B.SetInsertPoint(failBB);
        returnFromHere(optNone(fs_->retTy), false);
        B.SetInsertPoint(okBB);
        return {optPayload(o.v, ot), needsDropT(ot->elem)};
    }

    Val genNullCoalesce(ExprNode* e, NullCoalesceExpr* n) {
        const Type* t = e->sem.type;
        const Type* lt = n->left->sem.type;
        Val l = exprRaw(n->left, true);
        llvm::Value* some = optIsSome(l.v, lt);
        llvm::Value* slot = entryAlloca(lty(t), "coalesce");
        auto* someBB = newBB("co.some"); auto* noneBB = newBB("co.none"); auto* done = newBB("co.done");
        B.CreateCondBr(some, someBB, noneBB);
        B.SetInsertPoint(someBB);
        B.CreateStore(t == lt ? l.v : optPayload(l.v, lt), slot);
        B.CreateBr(done);
        B.SetInsertPoint(noneBB);
        size_t mark = fs_->temps.size();
        Val r = exprRaw(n->right, true);
        if (!terminated() && r.v) B.CreateStore(r.v, slot);
        flushTemps(mark);
        branchTo(done);
        B.SetInsertPoint(done);
        return {B.CreateLoad(lty(t), slot), needsDropT(t)};
    }

    Val genSafeCall(ExprNode* e, SafeCallExpr* sc) {
        const Type* rt_ = e->sem.type;
        const Type* bt = sc->base->sem.type;
        const Type* inner = bt->elem;
        const bool hasValue = !rt_->isVoid();
        llvm::Value* b = expr(sc->base, false).v;
        llvm::Value* slot = hasValue ? entryAlloca(lty(rt_), "safe") : nullptr;
        if (hasValue) B.CreateStore(optNone(rt_), slot);
        auto* someBB = newBB("safe.some"); auto* done = newBB("safe.done");
        B.CreateCondBr(optIsSome(b, bt), someBB, done);
        B.SetInsertPoint(someBB);

        llvm::Value* payload = optPayload(b, bt);
        llvm::Value* aggPtr = isPtrToAgg(inner) ? payload : spill(payload, "safe.agg");
        const Type* agg = derefOf(inner);
        if (!sc->isCall) {
            llvm::Value* fp = B.CreateStructGEP(lty(agg), aggPtr, e->sem.index);
            const Type* ft = rt_->elem;
            llvm::Value* v = loadFrom(fp, ft);
            retainVal(v, ft);
            B.CreateStore(optSome(v, rt_), slot);
        } else {
            Entity* me = e->sem.entity;
            std::vector<llvm::Value*> args{aggPtr};
            for (auto& a : sc->args) args.push_back(expr(a.value, true).v);
            std::vector<const Type*> tys{me->type->elems[0]};
            for (auto& a : sc->args) tys.push_back(a.value->sem.type);
            llvm::Value* r = emitCall(me, args, tys);
            if (hasValue) B.CreateStore(optSome(r, rt_), slot);
        }
        B.CreateBr(done);
        B.SetInsertPoint(done);
        if (!hasValue) return {};
        return {B.CreateLoad(lty(rt_), slot), needsDropT(rt_)};
    }

    // Methods the compiler provides on optionals and on Result.
    Val genOptResBuiltin(ExprNode* e, CallExpr* c, MemberExpr* m, Bi id) {
        const Type* rt_ = e->sem.type;
        const SourceLocation loc = e->location();
        const Type* recvTy = derefOf(m->base->sem.type);
        auto owned = [&](size_t i) { return expr(c->args[i].value, true).v; };
        auto borrow = [&](size_t i) { return expr(c->args[i].value, false).v; };
        auto fail_ = [&](llvm::BasicBlock* bad, const char* msg, llvm::Value* userMsg) {
            B.SetInsertPoint(bad);
            if (userMsg) panicStr(userMsg, loc); else panicAt(loc, msg);
        };

        switch (id) {
        case Bi::OptIsSome: case Bi::OptIsNull: {
            llvm::Value* v = isPtrToAgg(m->base->sem.type) ? loadFrom(aggregateAddr(m->base), recvTy) : expr(m->base, false).v;
            llvm::Value* some = optIsSome(v, recvTy);
            return {id == Bi::OptIsSome ? some : B.CreateNot(some), false};
        }
        case Bi::OptUnwrap: case Bi::OptExpect: {
            Val o = expr(m->base, true);
            llvm::Value* msg = id == Bi::OptExpect ? borrow(0) : nullptr;
            auto* ok = newBB("unwrap.ok"); auto* bad = newBB("unwrap.null");
            B.CreateCondBr(optIsSome(o.v, recvTy), ok, bad);
            fail_(bad, "called unwrap() on a null value", msg);
            B.SetInsertPoint(ok);
            return {optPayload(o.v, recvTy), needsDropT(rt_)};
        }
        case Bi::OptUnwrapOr: {
            Val o = expr(m->base, true);
            llvm::Value* d = owned(0);
            llvm::Value* slot = entryAlloca(lty(rt_), "or");
            auto* some = newBB("or.some"); auto* none = newBB("or.none"); auto* done = newBB("or.done");
            B.CreateCondBr(optIsSome(o.v, recvTy), some, none);
            B.SetInsertPoint(some);
            B.CreateStore(optPayload(o.v, recvTy), slot);
            dropVal(d, rt_);
            B.CreateBr(done);
            B.SetInsertPoint(none);
            B.CreateStore(d, slot);
            B.CreateBr(done);
            B.SetInsertPoint(done);
            return {B.CreateLoad(lty(rt_), slot), needsDropT(rt_)};
        }
        default: break;
        }

        // ── Result<T, E> ──
        const Type* tt = recvTy->args[0];
        const Type* et = recvTy->args[1];
        auto tagOf = [&](llvm::Value* p) { return B.CreateLoad(i32(), B.CreateStructGEP(enumLayout(recvTy).ty, p, 0)); };

        if (id == Bi::ResIsOk || id == Bi::ResIsErr) {
            llvm::Value* p = isPlace(m->base) || isPtrToAgg(m->base->sem.type) ? aggregateAddr(m->base) : spill(expr(m->base, false).v);
            llvm::Value* isOk = B.CreateICmpEQ(tagOf(p), ci32(0));
            return {id == Bi::ResIsOk ? isOk : B.CreateNot(isOk), false};
        }
        Val r = expr(m->base, true);
        llvm::Value* p = spill(r.v, "res");
        llvm::Value* isOk = B.CreateICmpEQ(tagOf(p), ci32(0));
        llvm::Value* okPtr = variantFieldPtr(p, recvTy, 0, 0);
        llvm::Value* errPtr = variantFieldPtr(p, recvTy, 1, 0);
        switch (id) {
        case Bi::ResUnwrap: case Bi::ResExpect: {
            llvm::Value* msg = id == Bi::ResExpect ? borrow(0) : nullptr;
            auto* ok = newBB("unwrap.ok"); auto* bad = newBB("unwrap.err");
            B.CreateCondBr(isOk, ok, bad);
            fail_(bad, "called unwrap() on an Err value", msg);
            B.SetInsertPoint(ok);
            return {loadFrom(okPtr, tt), needsDropT(tt)};
        }
        case Bi::ResUnwrapOr: {
            llvm::Value* d = owned(0);
            llvm::Value* slot = entryAlloca(lty(rt_), "or");
            auto* ok = newBB("or.ok"); auto* err = newBB("or.err"); auto* done = newBB("or.done");
            B.CreateCondBr(isOk, ok, err);
            B.SetInsertPoint(ok);
            B.CreateStore(loadFrom(okPtr, tt), slot);
            dropVal(d, tt);
            B.CreateBr(done);
            B.SetInsertPoint(err);
            dropAt(errPtr, et);
            B.CreateStore(d, slot);
            B.CreateBr(done);
            B.SetInsertPoint(done);
            return {B.CreateLoad(lty(rt_), slot), needsDropT(rt_)};
        }
        case Bi::ResOk: case Bi::ResErr: {
            const bool wantOk = id == Bi::ResOk;
            llvm::Value* slot = entryAlloca(lty(rt_), "conv");
            B.CreateStore(optNone(rt_), slot);
            auto* yes = newBB("conv.yes"); auto* no = newBB("conv.no"); auto* done = newBB("conv.done");
            B.CreateCondBr(wantOk ? isOk : B.CreateNot(isOk), yes, no);
            B.SetInsertPoint(yes);
            B.CreateStore(optSome(loadFrom(wantOk ? okPtr : errPtr, wantOk ? tt : et), rt_), slot);
            B.CreateBr(done);
            B.SetInsertPoint(no);
            dropAt(wantOk ? errPtr : okPtr, wantOk ? et : tt);
            B.CreateBr(done);
            B.SetInsertPoint(done);
            return {B.CreateLoad(lty(rt_), slot), needsDropT(rt_)};
        }
        default:
            fail(loc, "this Result method");
            return {};
        }
    }

    Val genBuiltinFn(ExprNode* e, CallExpr* c, Bi id) {
        const SourceLocation loc = e->location();
        if (id == Bi::Panic) {
            llvm::Value* msg = expr(c->args[0].value, false).v;
            panicStr(msg, loc);
            ensureInsertPoint();
            return {};
        }
        // assert(cond, message)
        llvm::Value* cond = toBool(expr(c->args[0].value, false).v);
        auto* ok = newBB("assert.ok"); auto* bad = newBB("assert.fail");
        B.CreateCondBr(cond, ok, bad);
        B.SetInsertPoint(bad);
        panicStr(expr(c->args[1].value, false).v, loc);
        B.SetInsertPoint(ok);
        return {};
    }


    // ═══════════════════════════════════════════════════════════════════════════
    // Lambdas and closures
    // ═══════════════════════════════════════════════════════════════════════════
    //
    // A closure value is { code, env }.  `code(env, args...)` is an ordinary function.  The
    // environment starts with a header { i64 refcount, ptr dropFn } followed by one field per
    // captured variable: a pointer to it when the closure borrows, the value itself for `copy`
    // and `move` closures.  Borrowing closures keep the environment on the creator's stack
    // (immortal count); the others heap-allocate it and share it by reference counting.

    std::unordered_map<const void*, llvm::Function*> lambdaFns_;
    std::unordered_map<const void*, llvm::Function*> envDrops_;
    std::unordered_set<const Entity*> envCaptured_;      // entities whose storage lives in a closure environment
    unsigned lambdaCounter_ = 0;

    llvm::StructType* envTypeFor(const LambdaInfo& info) {
        std::vector<llvm::Type*> el{i64(), ptrTy()};
        for (Entity* c : info.captures)
            el.push_back(info.mode == 0 ? (llvm::Type*)ptrTy() : lty(c->type));
        return llvm::StructType::get(C, el);
    }

    llvm::Function* envDropFn(LambdaExpr* l, const LambdaInfo& info, llvm::StructType* envTy) {
        auto it = envDrops_.find(l);
        if (it != envDrops_.end()) return it->second;
        auto* f = makeGlue("vex.envdrop.", info.fnType, [&](llvm::Value* env) {
            for (size_t i = 0; i < info.captures.size(); ++i)
                if (needsDropT(info.captures[i]->type))
                    dropAt(B.CreateStructGEP(envTy, env, (unsigned)i + 2), info.captures[i]->type);
            B.CreateCall(rt("vex_free", llvm::Type::getVoidTy(C), {ptrTy(), i64(), i64()}),
                         {env, ci64(DL.getTypeAllocSize(envTy).getFixedValue()), ci64(8)});
        });
        envDrops_[l] = f;
        return f;
    }

    llvm::Function* lambdaCode(LambdaExpr* l, LambdaInfo& info, llvm::StructType* envTy) {
        auto it = lambdaFns_.find(l);
        if (it != lambdaFns_.end()) return it->second;

        const Type* ft = info.fnType;
        std::vector<llvm::Type*> pts{ptrTy()};
        for (auto* p : ft->elems) pts.push_back(lty(p));
        llvm::Type* ret = (ft->ret && !ft->ret->isVoid() && !ft->ret->isNever()) ? lty(ft->ret) : llvm::Type::getVoidTy(C);
        auto* fty = llvm::FunctionType::get(ret, pts, false);
        auto* f = llvm::Function::Create(fty, llvm::Function::InternalLinkage, "lambda." + std::to_string(lambdaCounter_++), &M);
        lambdaFns_[l] = f;

        auto saveBB = B.GetInsertBlock();
        auto savePt = B.GetInsertPoint();
        FnState* savedFs = fs_;
        std::string_view savedLabel = pendingLabel_;
        pendingLabel_ = {};
        FnState st;
        st.fn = f; st.ent = nullptr; st.retTy = ft->ret ? ft->ret : P.types.voidTy();
        fs_ = &st;
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", f));
        pushScope();

        llvm::Value* env = f->getArg(0);
        for (size_t i = 0; i < info.captures.size(); ++i) {
            llvm::Value* fp = B.CreateStructGEP(envTy, env, (unsigned)i + 2);
            st.slots[info.captures[i]] = info.mode == 0 ? B.CreateLoad(ptrTy(), fp) : fp;
            envCaptured_.insert(info.captures[i]);
        }
        unsigned ai = 1;
        for (size_t i = 0; i < info.params.size(); ++i) {
            Entity* pe = info.params[i];
            llvm::Value* slot = declareSlot(pe);
            B.CreateStore(f->getArg(ai++), slot);
            markLive(pe);
            if (l->params[i].pattern) {
                auto* bad = newBB("param.pattern.fail");
                genPattern(l->params[i].pattern, slot, pe->type, bad);
                auto* ok = newBB("param.pattern.ok");
                B.CreateBr(ok);
                B.SetInsertPoint(bad);
                B.CreateUnreachable();
                B.SetInsertPoint(ok);
            }
        }

        Val result;
        size_t mark = fs_->temps.size();
        if (l->bodyExpr) result = exprRaw(l->bodyExpr, true);
        else if (l->bodyBlock) result = genBlockValue(l->bodyBlock, ft->ret);
        if (!terminated()) {
            const bool returnsValue = !ret->isVoidTy();
            if (!returnsValue && result.owned && result.v && l->bodyExpr && l->bodyExpr->sem.type)
                dropVal(result.v, l->bodyExpr->sem.type);
            flushTemps(mark);
            popScope();
            if (!terminated()) {
                if (returnsValue && result.v) B.CreateRet(result.v);
                else if (returnsValue) B.CreateUnreachable();
                else B.CreateRetVoid();
            }
        } else {
            fs_->scopes.pop_back();
        }
        for (Entity* c : info.captures) envCaptured_.erase(c);
        fs_ = savedFs;
        pendingLabel_ = savedLabel;
        if (saveBB) B.SetInsertPoint(saveBB, savePt);
        return f;
    }

    Val genLambda(ExprNode* e, LambdaExpr* l) {
        LambdaInfo& info = P.lambdas[l];
        llvm::StructType* envTy = envTypeFor(info);
        llvm::Function* code = lambdaCode(l, info, envTy);
        llvm::Value* env = llvm::ConstantPointerNull::get(ptrTy());

        if (!info.captures.empty()) {
            if (info.mode == 0) {
                llvm::Value* mem = entryAlloca(envTy, "env");
                B.CreateStore(ci64(~0ULL), B.CreateStructGEP(envTy, mem, 0));        // immortal: never freed
                B.CreateStore(llvm::ConstantPointerNull::get(ptrTy()), B.CreateStructGEP(envTy, mem, 1));
                for (size_t i = 0; i < info.captures.size(); ++i)
                    B.CreateStore(slotOf(info.captures[i], e->location()), B.CreateStructGEP(envTy, mem, (unsigned)i + 2));
                env = mem;
            } else {
                llvm::Value* mem = B.CreateCall(rt("vex_alloc", ptrTy(), {i64(), i64()}),
                                                {ci64(DL.getTypeAllocSize(envTy).getFixedValue()), ci64(8)});
                B.CreateStore(ci64(1), B.CreateStructGEP(envTy, mem, 0));
                B.CreateStore(envDropFn(l, info, envTy), B.CreateStructGEP(envTy, mem, 1));
                for (size_t i = 0; i < info.captures.size(); ++i) {
                    Entity* cap = info.captures[i];
                    llvm::Value* v = loadFrom(slotOf(cap, e->location()), cap->type);
                    if (needsDropT(cap->type)) {
                        if (info.mode == 1) {
                            if (moveOnly(cap->type)) fail(e->location(), "'copy' closure cannot capture the move-only variable '" + std::string(cap->name) + "'; use 'move'");
                            else retainVal(v, cap->type);
                        } else if (fs_->flags.count(cap)) {
                            markMoved(cap);
                        } else if (envCaptured_.count(cap)) {
                            fail(e->location(), "cannot move the captured variable '" + std::string(cap->name) + "' out of an enclosing closure");
                        }
                    }
                    B.CreateStore(v, B.CreateStructGEP(envTy, mem, (unsigned)i + 2));
                }
                env = mem;
            }
        }
        llvm::Value* fv = llvm::UndefValue::get(fnTy_);
        fv = B.CreateInsertValue(fv, code, 0);
        fv = B.CreateInsertValue(fv, env, 1);
        return {fv, true};
    }


    // ═══════════════════════════════════════════════════════════════════════════
    // Maps and sets (runtime hash table)
    // ═══════════════════════════════════════════════════════════════════════════
    //
    // A map or set value is a pointer to a runtime table; a null pointer is the empty map and the
    // table is created on first insertion.  The runtime copies key and value bytes, so keys and
    // values are *moved* into the table; this code destroys them when they are removed or when
    // the table is dropped.

    llvm::Type* voidT() { return llvm::Type::getVoidTy(C); }

    std::pair<llvm::Value*, llvm::Value*> keyFns(const Type* k, SourceLocation loc) {
        const char* h = nullptr; const char* q = nullptr;
        if (k->isStr()) { h = "vex_hash_str"; q = "vex_eq_str"; }
        else switch (sizeOf(k)) {
            case 1: h = "vex_hash_u8";  q = "vex_eq_u8";  break;
            case 2: h = "vex_hash_u16"; q = "vex_eq_u16"; break;
            case 4: h = "vex_hash_u32"; q = "vex_eq_u32"; break;
            case 8: h = "vex_hash_u64"; q = "vex_eq_u64"; break;
            default: fail(loc, "unsupported map key type " + k->toString()); h = "vex_hash_u64"; q = "vex_eq_u64";
        }
        return {rt(h, i64(), {ptrTy()}).getCallee(), rt(q, i1(), {ptrTy(), ptrTy()}).getCallee()};
    }

    static const Type* tableKey(const Type* t) { return t->kind == TypeKind::Map ? t->key : t->elem; }
    static const Type* tableVal(const Type* t) { return t->kind == TypeKind::Map ? t->elem : nullptr; }

    llvm::Value* tableNew(const Type* t, SourceLocation loc) {
        auto [h, q] = keyFns(tableKey(t), loc);
        const Type* v = tableVal(t);
        return B.CreateCall(rt("vex_table_new", ptrTy(), {i64(), i64(), ptrTy(), ptrTy()}),
                            {ci64(sizeOf(tableKey(t))), ci64(v ? sizeOf(v) : 0), h, q});
    }

    // Loads the table behind `slot`, creating it first if the variable still holds the empty map.
    llvm::Value* ensureTable(llvm::Value* slot, const Type* t, SourceLocation loc) {
        llvm::Value* cur = B.CreateLoad(ptrTy(), slot);
        auto* make = newBB("tab.new"); auto* have = newBB("tab.have");
        B.CreateCondBr(B.CreateIsNull(cur), make, have);
        B.SetInsertPoint(make);
        B.CreateStore(tableNew(t, loc), slot);
        B.CreateBr(have);
        B.SetInsertPoint(have);
        return B.CreateLoad(ptrTy(), slot);
    }

    void forEachEntry(llvm::Value* table, const std::function<void(llvm::Value*, llvm::Value*)>& body) {
        llvm::Value* cursor = entryAlloca(i64(), "cursor");
        llvm::Value* kp = entryAlloca(ptrTy(), "kp");
        llvm::Value* vp = entryAlloca(ptrTy(), "vp");
        B.CreateStore(ci64(0), cursor);
        auto* head = newBB("tab.head"); auto* bodyBB = newBB("tab.body"); auto* done = newBB("tab.done");
        B.CreateBr(head);
        B.SetInsertPoint(head);
        llvm::Value* ok = B.CreateCall(rt("vex_table_next", i1(), {ptrTy(), ptrTy(), ptrTy(), ptrTy()}), {table, cursor, kp, vp});
        B.CreateCondBr(ok, bodyBB, done);
        B.SetInsertPoint(bodyBB);
        body(B.CreateLoad(ptrTy(), kp), B.CreateLoad(ptrTy(), vp));
        branchTo(head);
        B.SetInsertPoint(done);
    }

    // Inserts (key, value); both are owned values handed to the table.  Returns "was new".
    llvm::Value* tableInsert(llvm::Value* table, const Type* t, llvm::Value* key, llvm::Value* val) {
        const Type* kt = tableKey(t);
        const Type* vt = tableVal(t);
        llvm::Value* kslot = spill(key, "key");
        llvm::Value* ks = entryAlloca(ptrTy(), "ks");
        llvm::Value* vs = entryAlloca(ptrTy(), "vs");
        llvm::Value* created = B.CreateICmpNE(
            B.CreateCall(rt("vex_table_upsert", i32(), {ptrTy(), ptrTy(), ptrTy(), ptrTy()}), {table, kslot, ks, vs}), ci32(0));
        auto* fresh = newBB("ins.new"); auto* dup = newBB("ins.dup"); auto* done = newBB("ins.done");
        B.CreateCondBr(created, fresh, dup);
        B.SetInsertPoint(fresh);
        B.CreateStore(key, B.CreateLoad(ptrTy(), ks));
        if (vt) B.CreateStore(val, B.CreateLoad(ptrTy(), vs));
        B.CreateBr(done);
        B.SetInsertPoint(dup);
        if (vt) {                                   // overwrite: destroy the old value, keep the stored key
            llvm::Value* vp = B.CreateLoad(ptrTy(), vs);
            dropAt(vp, vt);
            B.CreateStore(val, vp);
        }
        dropVal(key, kt);                           // the duplicate key is not stored
        B.CreateBr(done);
        B.SetInsertPoint(done);
        return created;
    }

    Val genMapLit(MapExpr* m) {
        const Type* t = m->sem.type;
        llvm::Value* tab = tableNew(t, m->location());
        for (auto& en : m->entries) {
            llvm::Value* k = expr(en.key, true).v;
            llvm::Value* v = expr(en.value, true).v;
            tableInsert(tab, t, k, v);
        }
        return {tab, true};
    }

    Val genSetLit(SetExpr* s) {
        const Type* t = s->sem.type;
        llvm::Value* tab = tableNew(t, s->location());
        for (auto* el : s->elements) tableInsert(tab, t, expr(el, true).v, nullptr);
        return {tab, true};
    }

    void dropTable(llvm::Value* slot, const Type* t) {
        llvm::Value* tab = B.CreateLoad(ptrTy(), slot);
        auto* some = newBB("tab.drop"); auto* done = newBB("tab.skip");
        B.CreateCondBr(B.CreateIsNotNull(tab), some, done);
        B.SetInsertPoint(some);
        const Type* kt = tableKey(t); const Type* vt = tableVal(t);
        if (needsDropT(kt) || (vt && needsDropT(vt)))
            forEachEntry(tab, [&](llvm::Value* kp, llvm::Value* vp) {
                if (needsDropT(kt)) dropAt(kp, kt);
                if (vt && needsDropT(vt)) dropAt(vp, vt);
            });
        B.CreateCall(rt("vex_table_free", voidT(), {ptrTy()}), {tab});
        B.CreateBr(done);
        B.SetInsertPoint(done);
    }

    // m[key] read: the value is copied out (retained); a missing key panics.
    Val genMapIndex(ExprNode* e, IndexExpr* ix) {
        const Type* mt = derefOf(ix->base->sem.type);
        const Type* vt = mt->elem;
        llvm::Value* mp = aggregateAddr(ix->base);
        llvm::Value* tab = B.CreateLoad(ptrTy(), mp);
        llvm::Value* kslot = spill(expr(ix->index, false).v, "key");
        llvm::Value* vp = B.CreateCall(rt("vex_table_find", ptrTy(), {ptrTy(), ptrTy(), ptrTy()}),
                                       {tab, kslot, llvm::ConstantPointerNull::get(ptrTy())});
        auto* ok = newBB("idx.found"); auto* miss = newBB("idx.missing");
        B.CreateCondBr(B.CreateIsNotNull(vp), ok, miss);
        B.SetInsertPoint(miss);
        panicAt(e->location(), "key not found in map");
        B.SetInsertPoint(ok);
        return {copyElem(vp, vt, e->location()), needsDropT(vt)};
    }

    bool isMapIndex(ExprNode* e) {
        if (!e->is(ASTNodeKind::IndexExpr)) return false;
        const Type* bt = derefOf(e->as<IndexExpr>()->base->sem.type);
        return bt && bt->kind == TypeKind::Map;
    }

    // m[key] = value  and  m[key] += value
    void genMapAssign(AssignExpr* a) {
        auto* ix = a->target->as<IndexExpr>();
        const Type* mt = derefOf(ix->base->sem.type);
        llvm::Value* mp = aggregateAddr(ix->base);
        llvm::Value* newVal;
        if (a->op == TokenKind::Assign) {
            newVal = expr(a->value, true).v;
        } else {
            Val cur = genMapIndex(a->target, ix);
            llvm::Value* rhs = expr(a->value, false).v;
            if (a->op == TokenKind::PlusAssign && mt->elem->isStr()) {
                newVal = callStr("vex_str_concat2", strTy_, {}, cur.v, {B.CreateExtractValue(rhs, 0), B.CreateExtractValue(rhs, 1)});
                callStr("vex_str_release", voidT(), {}, cur.v);
            } else {
                TokenKind bop = a->op == TokenKind::PlusAssign ? TokenKind::Plus : a->op == TokenKind::MinusAssign ? TokenKind::Minus
                              : a->op == TokenKind::StarAssign ? TokenKind::Star : a->op == TokenKind::SlashAssign ? TokenKind::Slash
                              : a->op == TokenKind::PercentAssign ? TokenKind::Percent : TokenKind::Plus;
                newVal = arith(bop, cur.v, rhs, mt->elem, a->location());
            }
        }
        llvm::Value* key = expr(ix->index, true).v;
        llvm::Value* tab = ensureTable(mp, mt, a->location());
        tableInsert(tab, mt, key, newVal);
    }

    Val genMapSetBuiltin(ExprNode* e, CallExpr* c, MemberExpr* m, Bi id) {
        const Type* rt_ = e->sem.type;
        const Type* tt = derefOf(m->base->sem.type);
        const SourceLocation loc = e->location();
        const Type* kt = tableKey(tt);
        const Type* vt = tableVal(tt);
        llvm::Value* mp = aggregateAddr(m->base);
        auto borrow = [&](size_t i) { return expr(c->args[i].value, false).v; };
        auto owned = [&](size_t i) { return expr(c->args[i].value, true).v; };
        auto loadTab = [&]() { return B.CreateLoad(ptrTy(), mp); };
        auto nullp = llvm::ConstantPointerNull::get(ptrTy());
        auto find = [&](llvm::Value* tab, llvm::Value* keyVal) {
            return B.CreateCall(rt("vex_table_find", ptrTy(), {ptrTy(), ptrTy(), ptrTy()}), {tab, spill(keyVal, "key"), nullp});
        };

        switch (id) {
        case Bi::MapLen: case Bi::SetLen:
            return {B.CreateCall(rt("vex_table_len", i64(), {ptrTy()}), {loadTab()}), false};
        case Bi::MapIsEmpty: case Bi::SetIsEmpty:
            return {B.CreateICmpEQ(B.CreateCall(rt("vex_table_len", i64(), {ptrTy()}), {loadTab()}), ci64(0)), false};
        case Bi::MapContains: case Bi::SetContains: {
            llvm::Value* tab = loadTab();
            return {B.CreateIsNotNull(find(tab, borrow(0))), false};
        }
        case Bi::MapGet: {
            llvm::Value* tab = loadTab();
            llvm::Value* vp = find(tab, borrow(0));
            llvm::Value* slot = entryAlloca(lty(rt_), "get");
            B.CreateStore(optNone(rt_), slot);
            auto* some = newBB("get.some"); auto* done = newBB("get.done");
            B.CreateCondBr(B.CreateIsNotNull(vp), some, done);
            B.SetInsertPoint(some);
            B.CreateStore(optSome(copyElem(vp, vt, loc), rt_), slot);
            B.CreateBr(done);
            B.SetInsertPoint(done);
            return {B.CreateLoad(lty(rt_), slot), needsDropT(rt_)};
        }
        case Bi::MapInsert: {
            llvm::Value* k = owned(0);
            llvm::Value* v = owned(1);
            tableInsert(ensureTable(mp, tt, loc), tt, k, v);
            return {};
        }
        case Bi::SetAdd: {
            llvm::Value* k = owned(0);
            return {tableInsert(ensureTable(mp, tt, loc), tt, k, nullptr), false};
        }
        case Bi::MapRemove: case Bi::SetRemove: {
            llvm::Value* tab = loadTab();
            llvm::Value* kin = spill(borrow(0), "key");
            llvm::Value* kout = entryAlloca(lty(kt), "kout");
            llvm::Value* vout = vt ? (llvm::Value*)entryAlloca(lty(vt), "vout") : (llvm::Value*)nullp;
            llvm::Value* found = B.CreateCall(rt("vex_table_remove", i1(), {ptrTy(), ptrTy(), ptrTy(), ptrTy()}), {tab, kin, kout, vout});
            if (id == Bi::SetRemove) {
                auto* hit = newBB("rm.hit"); auto* done = newBB("rm.done");
                B.CreateCondBr(found, hit, done);
                B.SetInsertPoint(hit);
                dropAt(kout, kt);
                B.CreateBr(done);
                B.SetInsertPoint(done);
                return {found, false};
            }
            llvm::Value* slot = entryAlloca(lty(rt_), "removed");
            B.CreateStore(optNone(rt_), slot);
            auto* hit = newBB("rm.hit"); auto* done = newBB("rm.done");
            B.CreateCondBr(found, hit, done);
            B.SetInsertPoint(hit);
            dropAt(kout, kt);                                       // the stored key dies with its entry
            B.CreateStore(optSome(B.CreateLoad(lty(vt), vout), rt_), slot);
            B.CreateBr(done);
            B.SetInsertPoint(done);
            return {B.CreateLoad(lty(rt_), slot), needsDropT(rt_)};
        }
        case Bi::MapClear: case Bi::SetClear: {
            llvm::Value* tab = loadTab();
            auto* some = newBB("clr.some"); auto* done = newBB("clr.done");
            B.CreateCondBr(B.CreateIsNotNull(tab), some, done);
            B.SetInsertPoint(some);
            if (needsDropT(kt) || (vt && needsDropT(vt)))
                forEachEntry(tab, [&](llvm::Value* kp, llvm::Value* vp) {
                    if (needsDropT(kt)) dropAt(kp, kt);
                    if (vt && needsDropT(vt)) dropAt(vp, vt);
                });
            B.CreateCall(rt("vex_table_reset", voidT(), {ptrTy()}), {tab});
            B.CreateBr(done);
            B.SetInsertPoint(done);
            return {};
        }
        case Bi::MapKeys: case Bi::MapValues: {
            const Type* el = id == Bi::MapKeys ? kt : vt;
            llvm::Value* out = entryAlloca(listTy_, "list");
            B.CreateStore(zeroOf(rt_), out);
            llvm::Value* tab = loadTab();
            B.CreateCall(rt("vex_list_reserve", voidT(), {ptrTy(), i64()}),
                         {out, B.CreateCall(rt("vex_table_len", i64(), {ptrTy()}), {tab})});
            forEachEntry(tab, [&](llvm::Value* kp, llvm::Value* vp) {
                llvm::Value* v = copyElem(id == Bi::MapKeys ? kp : vp, el, loc);
                B.CreateCall(rt("vex_vec_push", voidT(), {ptrTy(), ptrTy()}), {out, spill(v, "elem")});
            });
            return {B.CreateLoad(listTy_, out), true};
        }
        default:
            fail(loc, "this map/set method");
            return {};
        }
    }

    // for key, value in map { }   /   for item in set { }
    void genForTable(ForStmt* f, std::string_view label) {
        const Type* tt = derefOf(f->iterable->sem.type);
        const Type* kt = tableKey(tt);
        const Type* vt = tableVal(tt);
        llvm::Value* tab = B.CreateLoad(ptrTy(), aggregateAddr(f->iterable));
        Entity* valVar = f->valueVar.empty() ? nullptr : P.declEntity[f];
        Entity* keyVar = nullptr;
        if (!f->indexVar.empty()) {
            auto k = P.declEntity.find(reinterpret_cast<const char*>(f) + 1);
            if (k != P.declEntity.end()) keyVar = k->second;
        }
        llvm::Value* valSlot = valVar ? declareSlot(valVar, false) : nullptr;
        llvm::Value* keySlot = keyVar ? declareSlot(keyVar, false) : nullptr;

        llvm::Value* cursor = entryAlloca(i64(), "cursor");
        llvm::Value* kp = entryAlloca(ptrTy(), "kp");
        llvm::Value* vp = entryAlloca(ptrTy(), "vp");
        B.CreateStore(ci64(0), cursor);
        auto* head = newBB("for.head"); auto* body = newBB("for.body"); auto* exit = newBB("for.exit");
        B.CreateBr(head);
        B.SetInsertPoint(head);
        llvm::Value* ok = B.CreateCall(rt("vex_table_next", i1(), {ptrTy(), ptrTy(), ptrTy(), ptrTy()}), {tab, cursor, kp, vp});
        B.CreateCondBr(ok, body, exit);
        B.SetInsertPoint(body);
        if (vt) {                                   // map: key and value are aliasing copies
            if (keySlot) B.CreateStore(B.CreateLoad(lty(kt), B.CreateLoad(ptrTy(), kp)), keySlot);
            if (valSlot) B.CreateStore(B.CreateLoad(lty(vt), B.CreateLoad(ptrTy(), vp)), valSlot);
        } else if (valSlot) {                       // set: the element
            B.CreateStore(B.CreateLoad(lty(kt), B.CreateLoad(ptrTy(), kp)), valSlot);
        }
        fs_->loops.push_back({label, exit, head, fs_->scopes.size(), fs_->temps.size()});
        genBlockStmt(f->body);
        fs_->loops.pop_back();
        branchTo(head);
        B.SetInsertPoint(exit);
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Calls
    // ═══════════════════════════════════════════════════════════════════════════

    // Lowers one call to a known function. Arguments are owned values whose ownership passes
    // to the callee — except for extern (C) functions, which never free what they receive.
    llvm::Value* emitCall(Entity* fe, const std::vector<llvm::Value*>& args, const std::vector<const Type*>& tys) {
        llvm::Function* f = fnFor(fe);
        if (!fe->isExtern) return B.CreateCall(f, args);

        std::vector<llvm::Value*> cargs;
        std::vector<const Type*> ctys;          // scalar type of every C argument (null for strs' halves)
        for (size_t i = 0; i < args.size(); ++i) {
            if (tys[i]->isStr()) {
                cargs.push_back(B.CreateExtractValue(args[i], 0));
                cargs.push_back(B.CreateExtractValue(args[i], 1));
                ctys.push_back(nullptr); ctys.push_back(nullptr);
            } else {
                cargs.push_back(args[i]);
                ctys.push_back(tys[i]);
            }
        }
        llvm::CallInst* call = B.CreateCall(f, cargs);
        for (unsigned i = 0; i < ctys.size(); ++i) {
            const Type* t = ctys[i];
            if (!t) continue;
            if (t->isBool()) call->addParamAttr(i, llvm::Attribute::ZExt);
            else if (t->isInt() && t->bits < 32) call->addParamAttr(i, t->isSigned ? llvm::Attribute::SExt : llvm::Attribute::ZExt);
            else if (t->kind == TypeKind::Char) {}
        }
        for (size_t i = 0; i < args.size(); ++i) dropVal(args[i], tys[i]);    // the C callee does not own them
        return call;
    }

    // The value passed for a method's `self`.
    llvm::Value* genReceiver(MemberExpr* m, Entity* me) {
        const Type* bt = m->base->sem.type;
        const Type* agg = derefOf(bt);
        if (me->selfMode == 2 || me->selfMode == 3) return aggregateAddr(m->base);
        // by-value self: take ownership of a temporary, or copy / move out of a place
        if (!isPlace(m->base) && !isPtrToAgg(bt)) return expr(m->base, true).v;
        llvm::Value* p = aggregateAddr(m->base);
        llvm::Value* v = loadFrom(p, agg);
        if (needsDropT(agg)) {
            if (moveOnly(agg)) {
                Entity* root = (m->base->is(ASTNodeKind::IdentExpr) || m->base->is(ASTNodeKind::SelfExpr)) && !isPtrToAgg(bt)
                                   ? m->base->sem.entity : nullptr;
                if (root && fs_->flags.count(root)) markMoved(root);
                else fail(m->location(), "cannot move a non-Copy value out of a reference by calling a 'self' method");
            } else {
                retainVal(v, agg);
            }
        }
        return v;
    }

    // T(x): numeric casts, str(x) formatting and T(str) parsing.  T?(x) yields null instead of panicking.
    Val genConversion(ExprNode* e, CallExpr* c) {
        const bool checked = e->sem.index == 1;
        const Type* rt_ = e->sem.type;                       // T or T?
        const Type* target = checked ? rt_->elem : rt_;
        ExprNode* arg = c->args[0].value;
        const Type* from = arg->sem.type;
        llvm::Value* v = expr(arg, false).v;
        const SourceLocation loc = e->location();

        if (target->isStr()) {
            llvm::Constant* spec = strConst("");
            if (from->isStr()) { retainVal(v, from); return {v, true}; }
            if (from->isInt()) return {from->isSigned ? callStr("vex_fmt_i64", strTy_, {B.CreateSExtOrTrunc(v, i64())}, spec)
                                                      : callStr("vex_fmt_u64", strTy_, {B.CreateZExtOrTrunc(v, i64())}, spec), true};
            if (from->isFloat()) return {callStr("vex_fmt_f64", strTy_, {B.CreateFPExt(v, llvm::Type::getDoubleTy(C))}, spec), true};
            if (from->isBool()) return {callStr("vex_fmt_bool", strTy_, {B.CreateZExt(v, i8())}, spec), true};
            return {callStr("vex_fmt_char", strTy_, {v}, spec), true};
        }

        if (from->isStr()) {                                  // parsing
            llvm::Value* ok; llvm::Value* value;
            if (target->isFloat()) {
                llvm::Value* out = entryAlloca(llvm::Type::getDoubleTy(C), "parsed");
                ok = callStrN("vex_parse_f64", i1(), {v}, {out});
                value = B.CreateFPTrunc(B.CreateLoad(llvm::Type::getDoubleTy(C), out), lty(target));
                if (target->bits == 64) value = B.CreateLoad(llvm::Type::getDoubleTy(C), out);
            } else {
                const bool sgn = target->isSigned;
                llvm::Value* out = entryAlloca(i64(), "parsed");
                ok = callStrN(sgn ? "vex_parse_i64" : "vex_parse_u64", i1(), {v}, {out});
                llvm::Value* wide = B.CreateLoad(i64(), out);
                value = B.CreateTrunc(wide, lty(target));
                if (target->bits < 64) {                       // the parsed value must fit the target type
                    llvm::Value* back = sgn ? B.CreateSExt(value, i64()) : B.CreateZExt(value, i64());
                    ok = B.CreateAnd(ok, B.CreateICmpEQ(back, wide));
                } else if (target->bits > 64) {
                    value = sgn ? B.CreateSExt(wide, lty(target)) : B.CreateZExt(wide, lty(target));
                }
            }
            if (checked) {
                llvm::Value* r = llvm::Constant::getNullValue(lty(rt_));
                r = B.CreateInsertValue(r, ok, 0);
                return {B.CreateInsertValue(r, value, 1), false};
            }
            auto* good = newBB("parse.ok"); auto* bad = newBB("parse.bad");
            B.CreateCondBr(ok, good, bad);
            B.SetInsertPoint(bad);
            panicAt(loc, "invalid " + std::string(target->isFloat() ? "float" : "integer") + " string");
            B.SetInsertPoint(good);
            return {value, false};
        }

        llvm::Value* r = convert(v, from, target);
        if (checked) return {optSome(r, rt_), false};
        return {r, false};
    }

    Val genCall(ExprNode* e, CallExpr* c) {
        const Type* rt = e->sem.type;
        const Res kind = (Res)e->sem.kind;
        Entity* fe = e->sem.entity;

        auto finish = [&](llvm::Value* call) -> Val {
            if (rt->isNever()) { B.CreateUnreachable(); ensureInsertPoint(); return {}; }
            if (rt->isVoid()) return {};
            return {call, needsDropT(rt)};
        };
        auto gatherArgs = [&](std::vector<llvm::Value*>& args, std::vector<const Type*>& tys) {
            for (auto& a : c->args) {
                args.push_back(expr(a.value, true).v);
                tys.push_back(a.value->sem.type);
            }
        };

        switch (kind) {
        case Res::CallDirect: case Res::CallStatic: {
            std::vector<llvm::Value*> args; std::vector<const Type*> tys;
            gatherArgs(args, tys);
            return finish(emitCall(fe, args, tys));
        }
        case Res::CallMethod: {
            auto* m = c->callee->as<MemberExpr>();
            std::vector<llvm::Value*> args; std::vector<const Type*> tys;
            args.push_back(genReceiver(m, fe));
            tys.push_back(fe->type->elems[0]);
            gatherArgs(args, tys);
            return finish(emitCall(fe, args, tys));
        }
        case Res::CallInit: {
            AggInfo* a = aggOf(rt);
            llvm::Value* obj = entryAlloca(lty(rt), "obj");
            B.CreateStore(zeroOf(rt), obj);
            for (auto& f : a->fields)
                if (f.defaultValue) B.CreateStore(expr(f.defaultValue, true).v, fieldPtr(obj, rt, f.index));
            std::vector<llvm::Value*> args{obj};
            for (auto& arg : c->args) args.push_back(expr(arg.value, true).v);
            B.CreateCall(fnFor(fe), args);
            return {loadFrom(obj, rt), needsDropT(rt)};
        }
        case Res::CallMemberwise: {
            AggInfo* a = aggOf(rt);
            llvm::Value* obj = entryAlloca(lty(rt), "obj");
            B.CreateStore(zeroOf(rt), obj);
            for (size_t i = 0; i < c->args.size() && i < a->fields.size(); ++i)
                B.CreateStore(expr(c->args[i].value, true).v, fieldPtr(obj, rt, a->fields[i].index));
            return {loadFrom(obj, rt), needsDropT(rt)};
        }
        case Res::CallVariant: {
            AggInfo* a = aggOf(rt);
            EnumLayout& L = enumLayout(rt);
            llvm::Value* obj = entryAlloca(L.ty, "variant");
            B.CreateStore(llvm::Constant::getNullValue(L.ty), obj);
            B.CreateStore(ci32(e->sem.index), B.CreateStructGEP(L.ty, obj, 0));
            for (size_t i = 0; i < c->args.size(); ++i)
                B.CreateStore(expr(c->args[i].value, true).v, variantFieldPtr(obj, rt, e->sem.index, i));
            (void)a;
            return {B.CreateLoad(L.ty, obj), needsDropT(rt)};
        }
        case Res::CallConvert: return genConversion(e, c);
        case Res::CallIndirect: {
            const Type* ft = c->callee->sem.type;
            llvm::Value* fv = expr(c->callee, false).v;
            std::vector<llvm::Type*> pts{ptrTy()};
            for (auto* p : ft->elems) pts.push_back(lty(p));
            llvm::Type* ret = (ft->ret && !ft->ret->isVoid() && !ft->ret->isNever()) ? lty(ft->ret) : llvm::Type::getVoidTy(C);
            auto* fty = llvm::FunctionType::get(ret, pts, false);
            std::vector<llvm::Value*> args{B.CreateExtractValue(fv, 1)};
            for (auto& a : c->args) args.push_back(expr(a.value, true).v);
            return finish(B.CreateCall(fty, B.CreateExtractValue(fv, 0), args));
        }
        case Res::CallBuiltin: return genBuiltin(e, c);
        default:
            fail(e->location(), "this call form");
            return {};
        }
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Statements
    // ═══════════════════════════════════════════════════════════════════════════

    std::string_view pendingLabel_;

    void genBlockStmt(BlockStmt* b) {
        pushScope();
        for (auto* s : b->stmts) genStmt(s);
        if (b->trailingExpr && !terminated()) {
            size_t mark = fs_->temps.size();
            genEffect(b->trailingExpr);
            flushTemps(mark);
        }
        popScope();
    }

    llvm::Value* condition(ExprNode* c) {
        size_t mark = fs_->temps.size();
        llvm::Value* v = toBool(expr(c, false).v);
        flushTemps(mark);
        return v;
    }

    void genStmt(StmtNode* s) {
        if (terminated()) ensureInsertPoint();
        switch (s->kind()) {
        case ASTNodeKind::VarDeclStmt: genVarDecl(s->as<VarDeclStmt>()); break;
        case ASTNodeKind::ExprStmt: {
            size_t mark = fs_->temps.size();
            genEffect(s->as<ExprStmt>()->expr);
            flushTemps(mark);
            break;
        }
        case ASTNodeKind::BlockStmt: genBlockStmt(s->as<BlockStmt>()); break;
        case ASTNodeKind::UnsafeStmt: genBlockStmt(s->as<UnsafeStmt>()->body); break;
        case ASTNodeKind::LabeledStmt: {
            auto* l = s->as<LabeledStmt>();
            pendingLabel_ = l->label;
            genStmt(l->inner);
            pendingLabel_ = {};
            break;
        }
        case ASTNodeKind::IfStmt: genIfStmt(s->as<IfStmt>()); break;
        case ASTNodeKind::WhileStmt: {
            auto* w = s->as<WhileStmt>();
            if (w->whileLetPat) { genWhileLet(w); break; }
            genLoop(w->label, [&](llvm::BasicBlock* body, llvm::BasicBlock* exit) {
                B.CreateCondBr(condition(w->condition), body, exit);
            }, w->body, nullptr);
            break;
        }
        case ASTNodeKind::DoWhileStmt: genDoWhile(s->as<DoWhileStmt>()); break;
        case ASTNodeKind::LoopStmt: {
            auto* l = s->as<LoopStmt>();
            genLoop(l->label, [&](llvm::BasicBlock* body, llvm::BasicBlock*) { B.CreateBr(body); }, l->body, nullptr);
            break;
        }
        case ASTNodeKind::ForCStmt: genForC(s->as<ForCStmt>()); break;
        case ASTNodeKind::ForStmt: genFor(s->as<ForStmt>()); break;
        case ASTNodeKind::MatchStmt: genMatchStmt(s->as<MatchStmt>()); break;
        case ASTNodeKind::ReturnStmt: genReturn(s->as<ReturnStmt>()); break;
        case ASTNodeKind::SkipStmt: case ASTNodeKind::StopStmt: {
            std::string_view label = s->is(ASTNodeKind::SkipStmt) ? s->as<SkipStmt>()->label : s->as<StopStmt>()->label;
            LoopInfo* target = nullptr;
            for (size_t i = fs_->loops.size(); i-- > 0;)
                if (label.empty() || fs_->loops[i].label == label) { target = &fs_->loops[i]; break; }
            if (!target) { fail(s->location(), "no enclosing loop"); break; }
            dropPendingTemps(target->tempMark);
            emitCleanupsDownTo(target->scopeDepth);
            B.CreateBr(s->is(ASTNodeKind::SkipStmt) ? target->contBB : target->breakBB);
            ensureInsertPoint();
            break;
        }
        case ASTNodeKind::DeferStmt: {
            Cleanup c; c.kind = Cleanup::Defer; c.deferred = s->as<DeferStmt>()->expr;
            fs_->scopes.back().cleanups.push_back(c);
            break;
        }
        default:
            fail(s->location(), "this statement");
            break;
        }
    }

    void genVarDecl(VarDeclStmt* v) {
        for (auto& b : v->bindings) {
            size_t mark = fs_->temps.size();
            if (b.pattern) {
                const Type* t = b.initializer->sem.type;
                llvm::Value* tmp = entryAlloca(lty(t), "destructure");
                B.CreateStore(expr(b.initializer, true).v, tmp);
                if (needsDropT(t)) {                      // the temporary keeps ownership of what the bindings alias
                    llvm::AllocaInst* flag = entryAlloca(i1(), "live");
                    B.CreateStore(cbool(true), flag);
                    Cleanup c; c.kind = Cleanup::Drop; c.ty = t; c.slot = tmp; c.flag = flag;
                    fs_->scopes.back().cleanups.push_back(c);
                }
                auto* failBB = newBB("destructure.fail");
                genPattern(b.pattern, tmp, t, failBB);
                auto* ok = newBB("destructure.ok");
                B.CreateBr(ok);
                B.SetInsertPoint(failBB);
                B.CreateUnreachable();
                B.SetInsertPoint(ok);
                flushTemps(mark);
                continue;
            }
            if (b.isDiscard) {
                if (b.initializer) genEffect(b.initializer);
                flushTemps(mark);
                continue;
            }
            Entity* en = b.entity;
            llvm::Value* slot = declareSlot(en);
            if (b.initializer) {
                Val iv = exprRaw(b.initializer, true);
                if (iv.v) B.CreateStore(iv.v, slot);
                markLive(en);
            } else {
                B.CreateStore(zeroOf(en->type), slot);
            }
            flushTemps(mark);
        }
    }

    // `if let pat = subject { body }`: on success runs `body` and jumps to `done`; on failure
    // releases whatever the pattern had already bound and continues at `onFail`.
    void genIfLet(ExprNode* subject, PatternNode* pat, llvm::BasicBlock* onFail, llvm::BasicBlock* done,
                  const std::function<void()>& body) {
        const size_t mark = fs_->temps.size();
        pushScope();
        const Type* st = subject->sem.type;
        llvm::Value* sp = isPlace(subject) ? addr(subject) : spill(expr(subject, false).v, "iflet");
        auto* failBB = newBB("iflet.fail");
        genPattern(pat, sp, st, failBB);
        body();
        Scope bound = fs_->scopes.back();
        std::vector<Temp> pending(fs_->temps.begin() + mark, fs_->temps.end());
        popScope();
        flushTemps(mark);
        branchTo(done);
        B.SetInsertPoint(failBB);
        emitScopeCleanups(bound);
        for (size_t k = pending.size(); k-- > 0;) dropVal(pending[k].v, pending[k].ty);
        B.CreateBr(onFail);
    }

    void genIfStmt(IfStmt* i) {
        auto* done = newBB("if.end");
        for (size_t k = 0; k < i->branches.size(); ++k) {
            auto& br = i->branches[k];
            bool last = k + 1 == i->branches.size();
            auto* nextBB = (last && !i->elseBranch) ? done : newBB("if.next");
            if (br.ifLetPattern) {
                genIfLet(br.condition, br.ifLetPattern, nextBB, done, [&]() { genBlockStmt(br.body); });
            } else {
                auto* thenBB = newBB("if.then");
                B.CreateCondBr(condition(br.condition), thenBB, nextBB);
                B.SetInsertPoint(thenBB);
                genBlockStmt(br.body);
                branchTo(done);
            }
            if (nextBB != done) B.SetInsertPoint(nextBB);
        }
        if (i->elseBranch) {
            genBlockStmt(i->elseBranch);
            branchTo(done);
        }
        B.SetInsertPoint(done);
    }

    // Generic loop: head decides entry (via `emitHead`), body, optional step block.
    void genLoop(std::string_view label, const std::function<void(llvm::BasicBlock*, llvm::BasicBlock*)>& emitHead,
                 BlockStmt* body, const std::function<void()>* step) {
        if (label.empty()) label = pendingLabel_;
        pendingLabel_ = {};
        auto* head = newBB("loop.head");
        auto* bodyBB = newBB("loop.body");
        auto* stepBB = step ? newBB("loop.step") : head;
        auto* exit = newBB("loop.exit");
        B.CreateBr(head);
        B.SetInsertPoint(head);
        emitHead(bodyBB, exit);
        B.SetInsertPoint(bodyBB);
        fs_->loops.push_back({label, exit, stepBB, fs_->scopes.size(), fs_->temps.size()});
        genBlockStmt(body);
        fs_->loops.pop_back();
        branchTo(stepBB);
        if (step) {
            B.SetInsertPoint(stepBB);
            (*step)();
            branchTo(head);
        }
        B.SetInsertPoint(exit);
    }

    void genWhileLet(WhileStmt* w) {
        std::string_view label = w->label.empty() ? pendingLabel_ : w->label;
        pendingLabel_ = {};
        auto* head = newBB("wl.head");
        auto* exit = newBB("wl.exit");
        B.CreateBr(head);
        B.SetInsertPoint(head);
        const size_t mark = fs_->temps.size();
        fs_->loops.push_back({label, exit, head, fs_->scopes.size(), mark});
        pushScope();
        const Type* st = w->condition->sem.type;
        llvm::Value* sp = isPlace(w->condition) ? addr(w->condition) : spill(expr(w->condition, false).v, "whilelet");
        auto* failBB = newBB("wl.fail");
        genPattern(w->whileLetPat, sp, st, failBB);
        genBlockStmt(w->body);
        Scope bound = fs_->scopes.back();
        std::vector<Temp> pending(fs_->temps.begin() + mark, fs_->temps.end());
        popScope();
        flushTemps(mark);
        branchTo(head);
        fs_->loops.pop_back();
        B.SetInsertPoint(failBB);
        emitScopeCleanups(bound);
        for (size_t k = pending.size(); k-- > 0;) dropVal(pending[k].v, pending[k].ty);
        B.CreateBr(exit);
        B.SetInsertPoint(exit);
    }

    void genDoWhile(DoWhileStmt* w) {
        std::string_view label = w->label.empty() ? pendingLabel_ : w->label;
        pendingLabel_ = {};
        auto* bodyBB = newBB("do.body");
        auto* condBB = newBB("do.cond");
        auto* exit = newBB("do.exit");
        B.CreateBr(bodyBB);
        B.SetInsertPoint(bodyBB);
        fs_->loops.push_back({label, exit, condBB, fs_->scopes.size(), fs_->temps.size()});
        genBlockStmt(w->body);
        fs_->loops.pop_back();
        branchTo(condBB);
        B.SetInsertPoint(condBB);
        B.CreateCondBr(condition(w->condition), bodyBB, exit);
        B.SetInsertPoint(exit);
    }

    void genForC(ForCStmt* f) {
        pushScope();
        if (f->init) genStmt(f->init);
        std::function<void()> step = [&]() {
            if (f->step) { size_t mark = fs_->temps.size(); genEffect(f->step); flushTemps(mark); }
        };
        genLoop(f->label, [&](llvm::BasicBlock* body, llvm::BasicBlock* exit) {
            if (f->condition) B.CreateCondBr(condition(f->condition), body, exit);
            else B.CreateBr(body);
        }, f->body, &step);
        popScope();
    }

    void genFor(ForStmt* f) {
        // temporaries of the iterable (e.g. a list literal) live until the loop is over
        const size_t tempMark = fs_->temps.size();
        genForImpl(f);
        flushTemps(tempMark);
    }

    void genForImpl(ForStmt* f) {
        std::string_view label = f->label.empty() ? pendingLabel_ : f->label;
        pendingLabel_ = {};
        pushScope();

        if (f->iterable->is(ASTNodeKind::RangeExpr)) {
            auto* r = f->iterable->as<RangeExpr>();
            const Type* it = r->sem.type;
            llvm::Value* start = expr(r->start, false).v;
            llvm::Value* end = expr(r->end, false).v;
            llvm::Value* stepV = f->stepExpr ? expr(f->stepExpr, false).v : llvm::ConstantInt::get(start->getType(), 1);
            const bool sgn = it->isInt() ? it->isSigned : false;
            llvm::Value* cur = entryAlloca(start->getType(), "for.i");
            B.CreateStore(start, cur);
            Entity* var = f->valueVar.empty() ? nullptr : P.declEntity[f];
            llvm::Value* varSlot = var ? declareSlot(var, false) : nullptr;

            auto* head = newBB("for.head"); auto* bodyBB = newBB("for.body");
            auto* stepBB = newBB("for.step"); auto* exit = newBB("for.exit");
            B.CreateBr(head);
            B.SetInsertPoint(head);
            llvm::Value* i = B.CreateLoad(start->getType(), cur);
            llvm::Value* up = sgn ? B.CreateICmpSGT(stepV, llvm::ConstantInt::get(stepV->getType(), 0))
                                  : (llvm::Value*)cbool(true);
            llvm::Value* inRange;
            if (r->inclusive) {
                llvm::Value* a = sgn ? B.CreateICmpSLE(i, end) : B.CreateICmpULE(i, end);
                llvm::Value* d = sgn ? B.CreateICmpSGE(i, end) : B.CreateICmpUGE(i, end);
                inRange = B.CreateSelect(up, a, d);
            } else {
                llvm::Value* a = sgn ? B.CreateICmpSLT(i, end) : B.CreateICmpULT(i, end);
                llvm::Value* d = sgn ? B.CreateICmpSGT(i, end) : B.CreateICmpUGT(i, end);
                inRange = B.CreateSelect(up, a, d);
            }
            B.CreateCondBr(inRange, bodyBB, exit);
            B.SetInsertPoint(bodyBB);
            if (varSlot) B.CreateStore(i, varSlot);
            fs_->loops.push_back({label, exit, stepBB, fs_->scopes.size(), fs_->temps.size()});
            genBlockStmt(f->body);
            fs_->loops.pop_back();
            branchTo(stepBB);
            B.SetInsertPoint(stepBB);
            // advance without overflowing past the end of the type
            llvm::Value* ci = B.CreateLoad(start->getType(), cur);
            llvm::Value* next = B.CreateAdd(ci, stepV);
            if (r->inclusive) {
                // stop after the bound itself so `0..=255` on uint8 terminates
                auto* more = newBB("for.more");
                B.CreateCondBr(B.CreateICmpEQ(ci, end), exit, more);
                B.SetInsertPoint(more);
            }
            B.CreateStore(next, cur);
            B.CreateBr(head);
            B.SetInsertPoint(exit);
            popScope();
            return;
        }

        // arrays, lists, and string bytes
        const Type* it = f->iterable->sem.type;
        const Type* base = derefOf(it);
        if (base->kind == TypeKind::Map || base->kind == TypeKind::Set) {
            genForTable(f, label);
            popScope();
            return;
        }
        llvm::Value* dataPtr; llvm::Value* len; const Type* elemTy;
        if (base->kind == TypeKind::Array) {
            dataPtr = aggregateAddr(f->iterable); len = ci64(base->count); elemTy = base->elem;
        } else if (base->kind == TypeKind::List) {
            llvm::Value* lp = aggregateAddr(f->iterable);
            dataPtr = B.CreateLoad(ptrTy(), B.CreateStructGEP(listTy_, lp, 0));
            len = B.CreateLoad(i64(), B.CreateStructGEP(listTy_, lp, 1));
            elemTy = base->elem;
        } else if (base->isStr()) {
            llvm::Value* s = expr(f->iterable, false).v;
            dataPtr = B.CreateExtractValue(s, 0); len = B.CreateExtractValue(s, 1); elemTy = P.types.u8Ty();
        } else {
            fail(f->location(), "iteration over " + it->toString());
            popScope();
            return;
        }
        llvm::Value* idx = entryAlloca(i64(), "for.idx");
        B.CreateStore(ci64(0), idx);
        Entity* var = f->valueVar.empty() ? nullptr : P.declEntity[f];
        llvm::Value* varSlot = var ? declareSlot(var, false) : nullptr;
        Entity* idxVar = nullptr;
        if (!f->indexVar.empty()) {
            auto k = P.declEntity.find(reinterpret_cast<const char*>(f) + 1);
            if (k != P.declEntity.end()) idxVar = k->second;
        }
        llvm::Value* idxSlot = idxVar ? declareSlot(idxVar, false) : nullptr;

        auto* head = newBB("for.head"); auto* bodyBB = newBB("for.body");
        auto* stepBB = newBB("for.step"); auto* exit = newBB("for.exit");
        B.CreateBr(head);
        B.SetInsertPoint(head);
        llvm::Value* i = B.CreateLoad(i64(), idx);
        B.CreateCondBr(B.CreateICmpULT(i, len), bodyBB, exit);
        B.SetInsertPoint(bodyBB);
        if (varSlot) {
            llvm::Value* ep = B.CreateInBoundsGEP(lty(elemTy), dataPtr, {i});
            B.CreateStore(B.CreateLoad(lty(elemTy), ep), varSlot);   // aliasing copy; the collection keeps ownership
        }
        if (idxSlot) B.CreateStore(i, idxSlot);
        fs_->loops.push_back({label, exit, stepBB, fs_->scopes.size(), fs_->temps.size()});
        genBlockStmt(f->body);
        fs_->loops.pop_back();
        branchTo(stepBB);
        B.SetInsertPoint(stepBB);
        B.CreateStore(B.CreateAdd(B.CreateLoad(i64(), idx), ci64(1)), idx);
        B.CreateBr(head);
        B.SetInsertPoint(exit);
        popScope();
    }

    void genReturn(ReturnStmt* r) {
        const Type* rt = fs_->retTy;
        llvm::Value* v = nullptr;
        if (r->value) {
            size_t mark = fs_->temps.size();
            Val rv = exprRaw(r->value, true);
            if (!terminated() && rv.v && rt && !rt->isVoid() && !rt->isNever()) v = rv.v;
            else if (rv.owned && rv.v && r->value->sem.type) dropVal(rv.v, r->value->sem.type);
            flushTemps(mark);
        }
        if (terminated()) { ensureInsertPoint(); return; }
        returnFromHere(v);
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Patterns and match
    // ═══════════════════════════════════════════════════════════════════════════

    // Tests the value stored at `subj` against `p`; branches to `fail` on mismatch and falls
    // through (with bindings in scope) on success.
    void genPattern(PatternNode* p, llvm::Value* subj, const Type* t, llvm::BasicBlock* fail) {
        auto test = [&](llvm::Value* cond) {
            auto* ok = newBB("pat.ok");
            B.CreateCondBr(cond, ok, fail);
            B.SetInsertPoint(ok);
        };
        // a pattern applied to `T?` matches only a non-null value and then describes the payload
        if (p->sem.kind == 1 && t->isOptional()) {
            test(optIsSome(loadFrom(subj, t), t));
            subj = isPointerLike(t->elem) ? subj : B.CreateStructGEP(lty(t), subj, 1);
            t = t->elem;
        }
        // matching through a reference / owning pointer matches the pointee
        while (t->kind == TypeKind::Ref || t->kind == TypeKind::Owned || t->kind == TypeKind::Shared) {
            subj = B.CreateLoad(ptrTy(), subj);
            t = t->elem;
        }
        switch (p->kind()) {
        case ASTNodeKind::WildcardPattern: return;
        case ASTNodeKind::BindingPattern: {
            Entity* en = p->sem.entity;
            if (!en) return;
            if (needsDropT(t) && moveOnly(t)) en->isBorrowedBinding = true;     // alias; the subject still owns it
            llvm::Value* slot = declareSlot(en);
            llvm::Value* v = loadFrom(subj, t);
            if (needsDropT(t) && !moveOnly(t)) retainVal(v, t);
            B.CreateStore(v, slot);
            markLive(en);
            return;
        }
        case ASTNodeKind::LiteralPattern: {
            auto* lit = p->as<LiteralPattern>()->literal;
            if (lit->is(ASTNodeKind::NullLitExpr)) {
                test(B.CreateNot(optIsSome(loadFrom(subj, t), t)));
                return;
            }
            llvm::Value* v = loadFrom(subj, t);
            llvm::Value* l = expr(lit, false).v;
            test(compare(TokenKind::Eq, v, l, t));
            return;
        }
        case ASTNodeKind::RangePattern: {
            auto* r = p->as<RangePattern>();
            llvm::Value* v = loadFrom(subj, t);
            if (r->lo) test(compare(TokenKind::GreaterEq, v, expr(r->lo, false).v, t));
            if (r->hi) test(compare(r->inclusive ? TokenKind::LessEq : TokenKind::Less, v, expr(r->hi, false).v, t));
            return;
        }
        case ASTNodeKind::OrPattern: {
            auto* o = p->as<OrPattern>();
            auto* ok = newBB("or.ok");
            for (size_t i = 0; i < o->alternatives.size(); ++i) {
                bool last = i + 1 == o->alternatives.size();
                auto* next = last ? fail : newBB("or.next");
                genPattern(o->alternatives[i], subj, t, next);
                B.CreateBr(ok);
                if (!last) B.SetInsertPoint(next);
            }
            B.SetInsertPoint(ok);
            return;
        }
        case ASTNodeKind::TuplePattern: {
            auto* tp = p->as<TuplePattern>();
            for (size_t i = 0; i < tp->elements.size(); ++i)
                genPattern(tp->elements[i], B.CreateStructGEP(lty(t), subj, (unsigned)i), t->elems[i], fail);
            return;
        }
        case ASTNodeKind::StructPattern: {
            auto* sp = p->as<StructPattern>();
            AggInfo* a = aggOf(t);
            for (auto& f : sp->fields) {
                if (f.isIgnoreRest) continue;
                const FieldInfo* fi = a->field(f.fieldName);
                llvm::Value* fp = a->isUnion ? subj : fieldPtr(subj, t, fi->index);
                if (f.pattern) { genPattern(f.pattern, fp, fi->type, fail); continue; }
                auto k = P.declEntity.find(&f);
                if (k == P.declEntity.end()) continue;
                Entity* en = k->second;
                if (needsDropT(fi->type) && moveOnly(fi->type)) en->isBorrowedBinding = true;
                llvm::Value* slot = declareSlot(en);
                llvm::Value* v = loadFrom(fp, fi->type);
                if (needsDropT(fi->type) && !moveOnly(fi->type)) retainVal(v, fi->type);
                B.CreateStore(v, slot);
                markLive(en);
            }
            return;
        }
        case ASTNodeKind::EnumPattern: {
            auto* ep = p->as<EnumPattern>();
            AggInfo* a = aggOf(t);
            const VariantInfo& vi = a->variants[p->sem.index];
            if (isScalarEnum(t)) {
                test(B.CreateICmpEQ(loadFrom(subj, t), llvm::ConstantInt::get(lty(t), (uint64_t)vi.value, true)));
                return;
            }
            EnumLayout& L = enumLayout(t);
            llvm::Value* tag = B.CreateLoad(i32(), B.CreateStructGEP(L.ty, subj, 0));
            test(B.CreateICmpEQ(tag, ci32(vi.index)));
            for (size_t i = 0; i < ep->fields.size(); ++i) {
                size_t idx = i;
                if (ep->fields[i].isNamed)
                    for (size_t k = 0; k < vi.payloadNames.size(); ++k) if (vi.payloadNames[k] == ep->fields[i].name) idx = k;
                genPattern(ep->fields[i].pattern, variantFieldPtr(subj, t, vi.index, idx), vi.payload[idx], fail);
            }
            return;
        }
        case ASTNodeKind::GuardPattern: {
            auto* g = p->as<GuardPattern>();
            genPattern(g->inner, subj, t, fail);
            test(condition(g->guard));
            return;
        }
        default:
            fail_(p->location(), "this pattern");
            return;
        }
    }

    void fail_(SourceLocation loc, const std::string& m) { fail(loc, m); }

    // Shared by match statements and expressions. `armBody` emits one arm's body.
    void genMatch(ExprNode* subject, const std::vector<MatchArm*>& arms,
                  const std::function<void(MatchArm*)>& armBody) {
        const Type* st = subject->sem.type;
        llvm::Value* sp = isPlace(subject) ? addr(subject) : spill(expr(subject, false).v, "match.subj");
        auto* done = newBB("match.end");
        for (auto* arm : arms) {
            auto* next = newBB("match.next");
            auto* armFail = newBB("arm.fail");
            pushScope();
            genPattern(arm->pattern, sp, st, armFail);
            if (arm->guard) {
                auto* ok = newBB("guard.ok");
                B.CreateCondBr(condition(arm->guard), ok, armFail);
                B.SetInsertPoint(ok);
            }
            armBody(arm);
            Scope armScope = fs_->scopes.back();   // keep the cleanups for the failure path
            popScope();
            branchTo(done);
            // a partially matched pattern may already have bound (and retained) some variables
            B.SetInsertPoint(armFail);
            emitScopeCleanups(armScope);
            B.CreateBr(next);
            B.SetInsertPoint(next);
        }
        B.CreateUnreachable();
        B.SetInsertPoint(done);
    }

    void genMatchStmt(MatchStmt* m) {
        const size_t tempMark = fs_->temps.size();
        genMatch(m->subject, m->arms, [&](MatchArm* arm) {
            if (arm->bodyExpr) { size_t mk = fs_->temps.size(); genEffect(arm->bodyExpr); flushTemps(mk); }
            else if (arm->bodyBlock) genBlockStmt(arm->bodyBlock);
        });
        flushTemps(tempMark);                      // the subject's temporaries die with the statement
    }

    Val genMatchExpr(ExprNode* e, MatchExpr* m) {
        const Type* t = e->sem.type;
        const bool hasValue = !t->isVoid() && !t->isNever();
        llvm::Value* slot = hasValue ? entryAlloca(lty(t), "match.val") : nullptr;
        const size_t tempMark = fs_->temps.size();
        genMatch(m->subject, m->arms, [&](MatchArm* arm) {
            size_t mk = fs_->temps.size();
            Val v;
            if (arm->bodyExpr) v = exprRaw(arm->bodyExpr, true);
            else if (arm->bodyBlock) v = genBlockValue(arm->bodyBlock, t);
            if (hasValue && v.v && !terminated()) B.CreateStore(v.v, slot);
            else if (v.owned && v.v) dropVal(v.v, arm->bodyExpr ? arm->bodyExpr->sem.type : t);
            flushTemps(mk);
        });
        flushTemps(tempMark);
        if (!hasValue) return {};
        return {B.CreateLoad(lty(t), slot), true};
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Function bodies
    // ═══════════════════════════════════════════════════════════════════════════

    void emitFunction(Entity* fe) {
        llvm::Function* f = fnFor(fe);
        if (!f->empty()) return;

        std::vector<Param*>* params = nullptr;
        BlockStmt* body = nullptr;
        if (fe->decl->is(ASTNodeKind::InitDecl)) { params = &fe->decl->as<InitDecl>()->params; body = fe->decl->as<InitDecl>()->body; }
        else if (fe->decl->is(ASTNodeKind::DeinitDecl)) { body = fe->decl->as<DeinitDecl>()->body; }
        else { params = &fe->fn->params; body = fe->fn->body; }
        if (!body) return;

        FnState st;
        st.fn = f; st.ent = fe;
        st.retTy = (fe->isInit || !fe->type->ret) ? P.types.voidTy() : fe->type->ret;
        FnState* saved = fs_;
        fs_ = &st;
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", f));
        pushScope();

        unsigned ai = 0;
        Entity* selfEnt = nullptr;
        if (fe->isInit || fe->selfMode != 0 || fe->decl->is(ASTNodeKind::DeinitDecl)) {
            auto it = P.declEntity.find(fe->decl);
            if (it != P.declEntity.end()) {
                selfEnt = it->second;
                llvm::Value* slot = declareSlot(selfEnt);
                B.CreateStore(f->getArg(ai), slot);
                markLive(selfEnt);
            }
            ++ai;
        }
        if (params) {
            for (auto* p : *params) {
                if (p->isSelf) continue;
                auto it = P.declEntity.find(p);
                if (it == P.declEntity.end()) { ++ai; continue; }
                Entity* pe = it->second;
                llvm::Value* slot = declareSlot(pe);
                B.CreateStore(f->getArg(ai++), slot);
                markLive(pe);
                if (p->pattern) {
                    auto* bad = newBB("param.pattern.fail");
                    genPattern(p->pattern, slot, pe->type, bad);
                    auto* ok = newBB("param.pattern.ok");
                    B.CreateBr(ok);
                    B.SetInsertPoint(bad);
                    B.CreateUnreachable();
                    B.SetInsertPoint(ok);
                }
            }
            // short-form init parameters (init(x, y)) initialise the field of the same name
            if (fe->isInit && selfEnt) {
                AggInfo* a = fe->owner;
                llvm::Value* self = B.CreateLoad(ptrTy(), fs_->slots[selfEnt]);
                for (auto* p : *params) {
                    if (p->type || p->isSelf) continue;
                    const FieldInfo* fi = a->field(p->name);
                    auto it = P.declEntity.find(p);
                    if (!fi || it == P.declEntity.end()) continue;
                    Entity* pe = it->second;
                    llvm::Value* v = B.CreateLoad(lty(pe->type), fs_->slots[pe]);
                    llvm::Value* dst = a->isUnion ? self : fieldPtr(self, a->type, fi->index);
                    dropAt(dst, fi->type);                   // the defaults wrote something there
                    B.CreateStore(v, dst);
                    markMoved(pe);                            // ownership moved into the field
                }
            }
        }

        for (auto* s : body->stmts) genStmt(s);
        if (body->trailingExpr && !terminated()) {
            size_t mark = fs_->temps.size();
            genEffect(body->trailingExpr);
            flushTemps(mark);
        }
        if (!terminated()) {
            popScope();
            if (!terminated()) {
                if (f->getReturnType()->isVoidTy() && !(fe->type->ret && fe->type->ret->isNever())) B.CreateRetVoid();
                else B.CreateUnreachable();
            }
        } else {
            fs_->scopes.pop_back();
        }
        fs_ = saved;
    }

    // ═══════════════════════════════════════════════════════════════════════════
    // Whole program
    // ═══════════════════════════════════════════════════════════════════════════

    llvm::Function* emitGlobalInit() {
        auto* fty = llvm::FunctionType::get(llvm::Type::getVoidTy(C), {}, false);
        auto* f = llvm::Function::Create(fty, llvm::Function::InternalLinkage, "vex.init.globals", &M);
        FnState st; st.fn = f; st.retTy = P.types.voidTy();
        FnState* saved = fs_;
        fs_ = &st;
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", f));
        pushScope();
        for (Entity* g : P.globals) {
            llvm::GlobalVariable* gv = globalFor(g);
            ExprNode* init = g->kind == EntityKind::Const ? g->constValue
                                                           : g->decl->as<VarDecl>()->initializer;
            if (!init) continue;
            if (llvm::Constant* c = foldConst(init)) { gv->setInitializer(c); continue; }
            size_t mark = fs_->temps.size();
            Val v = exprRaw(init, true);
            if (v.v) B.CreateStore(v.v, gv);
            flushTemps(mark);
        }
        popScope();
        B.CreateRetVoid();
        fs_ = saved;
        return f;
    }

public:
    bool run() {
        strTy_ = llvm::StructType::create(C, {ptrTy(), i64()}, "vex.str");
        listTy_ = llvm::StructType::create(C, {ptrTy(), i64(), i64(), i64()}, "vex.list");
        fnTy_ = llvm::StructType::create(C, {ptrTy(), ptrTy()}, "vex.fn");

        // prototypes first so bodies can reference each other freely
        for (Entity* fe : P.functions) fnFor(fe);
        llvm::Function* initF = emitGlobalInit();

        std::vector<Entity*> work(P.functions.begin(), P.functions.end());
        for (Entity* fe : work) {
            if (fe->isExtern || !fe->decl) continue;
            emitFunction(fe);
        }

        // C entry point: initialise globals, run the program's `main`
        auto* mainTy = llvm::FunctionType::get(i32(), {}, false);
        auto* mainF = llvm::Function::Create(mainTy, llvm::Function::ExternalLinkage, "main", &M);
        FnState st; st.fn = mainF;
        FnState* saved = fs_;
        fs_ = &st;
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", mainF));
        B.CreateCall(initF);
        llvm::Value* code = ci32(0);
        if (P.mainFn) {
            llvm::Value* r = B.CreateCall(fnFor(P.mainFn));
            const Type* rt = P.mainFn->type->ret;
            if (rt && rt->isInt()) code = B.CreateIntCast(r, i32(), rt->isSigned);
        }
        B.CreateRet(code);
        fs_ = saved;
        return !failed_;
    }
};

} // namespace

bool generateProgram(llvm::Module& m, Program& p, DiagnosticEngine& d, const SourceManager& sm, const DriverOptions& o) {
    Gen g(m, p, d, sm, o);
    return g.run();
}

} // namespace vex::gen

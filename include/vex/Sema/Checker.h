#pragma once
// include/vex/Sema/Checker.h
//
// The semantic checker: resolves names, assigns a static type to every expression,
// inserts implicit conversions, and records how each name/call/member was resolved so
// code generation never has to guess.  Output lives in the AST (ExprNode::sem) and in
// the Program built here.

#include "vex/AST/ASTContext.h"
#include "vex/AST/Decl.h"
#include "vex/AST/Expr.h"
#include "vex/AST/Pattern.h"
#include "vex/AST/Stmt.h"
#include "vex/AST/Type.h"
#include "vex/Core/DiagnosticEngine.h"
#include "vex/Sema/Types.h"

#include <deque>
#include <map>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vex::sema {

struct AggInfo;
struct ParamView {
    std::string_view name;
    const Type*      type = nullptr;
    ExprNode*        defaultValue = nullptr;
    bool             isVariadic = false;
};

enum class EntityKind : uint8_t {
    Local,      // variable declared in a function body
    Param,      // function parameter
    Global,     // module-level var
    Const,      // module-level const
    Fn,         // function or method
    Type,       // struct / class / enum / alias
    Module,     // an imported module name
    Variant,    // enum variant
};

struct Entity {
    EntityKind       kind = EntityKind::Local;
    std::string_view name;
    const Type*      type = nullptr;      // value type; for Fn: the function type incl. self
    DeclNode*        decl = nullptr;
    ModuleDecl*      module = nullptr;    // defining module; for Module entities, the target
    FnDecl*          fn = nullptr;        // Fn
    AggInfo*         owner = nullptr;     // method owner / variant's enum
    AggInfo*         agg = nullptr;       // Type entity -> member info
    uint32_t         index = 0;           // parameter position / variant index
    bool             isMutable = false;
    bool             isBorrowedBinding = false;   // loop variable aliasing a collection element (never dropped)
    bool             isStatic = false;    // method without a self receiver
    bool             isExtern = false;
    bool             isInit = false;      // struct/class constructor
    bool             isGeneric = false;   // template: not emitted until instantiated
    bool             isResolved = true;   // type aliases resolve lazily
    std::string      linkName;            // final symbol name (Fn, Global)
    ExprNode*        constValue = nullptr;
    // Receiver convention for instance methods: 0 = static, 1 = self (move/copy),
    // 2 = &self, 3 = &mut self
    uint8_t          selfMode = 0;
    uint32_t         fnId = 0;            // the function context a local was declared in (capture analysis)
    // generics
    void*            scope = nullptr;                    // instantiated entities resolve names in this scope
    std::map<std::vector<const Type*>, Entity*>      instances;       // generic fn -> instantiations
    std::map<std::vector<const Type*>, const Type*>  typeInstances;   // generic type -> instantiations
};

// How an expression was resolved (SemInfo::kind).
enum class Res : uint8_t {
    None = 0,
    Local, Global, ConstVal, FnRef, TypeName, ModuleName, UnitVariant,
    Field, TupleField, ArrayLen, StrLen,
    CallDirect,       // call of a free function
    CallMethod,       // x.f(...) instance method; receiver = member base
    CallStatic,       // Type.f(...)
    CallIndirect,     // call through a function value
    CallInit,         // Type(args) resolved to an `init`
    CallMemberwise,   // Type(args) positional fields of a struct without inits
    CallVariant,      // Enum.Variant(args)
    CallConvert,      // int(x), float64(x), str(x) ...
    CallBuiltin,      // compiler-known function (panic, assert ...)
    PropResult,       // expr? on a Result
    PropOptional,     // expr? on a T?
};

// Methods the compiler implements itself on built-in types (string, list, array, ...).
enum class Bi : uint16_t {
    None = 0,
    StrLen, StrIsEmpty, StrContains, StrStartsWith, StrEndsWith, StrIndexOf, StrTrim, StrTrimStart,
    StrTrimEnd, StrUpper, StrLower, StrRepeat, StrReplace, StrSplit, StrCharCount, StrClone,
    ListLen, ListIsEmpty, ListPush, ListPop, ListClear, ListClone, ListInsert, ListRemove, ListReserve,
    ListGet, ListFirst, ListLast, ListContains,
    ArrayLen,
    MapLen, MapIsEmpty, MapGet, MapInsert, MapRemove, MapContains, MapClear, MapKeys, MapValues,
    SetLen, SetIsEmpty, SetAdd, SetContains, SetRemove, SetClear,
    // optionals (T?)
    OptUnwrap, OptUnwrapOr, OptExpect, OptIsSome, OptIsNull,
    // Result<T, E>
    ResIsOk, ResIsErr, ResUnwrap, ResUnwrapOr, ResExpect, ResOk, ResErr,
    // free functions known to the compiler
    Panic, Assert,
};

struct BuiltinSig {
    Bi                       id = Bi::None;
    std::vector<const Type*> params;
    const Type*              ret = nullptr;
    bool                     mutating = false;     // needs a mutable receiver
};

struct FieldInfo {
    std::string_view name;
    const Type*      type = nullptr;
    ExprNode*        defaultValue = nullptr;
    uint32_t         index = 0;
    bool             isStatic = false;
};

struct VariantInfo {
    std::string_view              name;
    std::vector<const Type*>      payload;
    std::vector<std::string_view> payloadNames;
    int64_t                       value = 0;     // discriminant
    uint32_t                      index = 0;
    EnumVariantDecl*              decl = nullptr;
};

// Everything known about one nominal type.
struct AggInfo {
    const Type*      type = nullptr;
    DeclNode*        decl = nullptr;
    std::string_view name;
    ModuleDecl*      module = nullptr;
    std::vector<FieldInfo>   fields;
    std::vector<VariantInfo> variants;
    std::unordered_map<std::string_view, Entity*> methods;   // fn name -> entity
    std::vector<Entity*>     inits;
    Entity*          deinit = nullptr;
    const Type*      enumBase = nullptr;    // const enum / payload-free enum discriminant type
    bool             isConstEnum = false;   // no payloads: plain integer
    bool             isUnion = false;
    bool             resolved = false;
    bool             isInstance = false;     // instantiated from a generic declaration
    void*            scope = nullptr;        // scope binding the type parameters
    Entity*          typeEntity = nullptr;   // the Type entity naming this aggregate

    bool isConstEnumLike() const {
        for (auto& v : variants) if (!v.payload.empty()) return false;
        return true;
    }
    const FieldInfo*   field(std::string_view n) const;
    const VariantInfo* variant(std::string_view n) const;
};

// What the code generator needs to know about one lambda expression.
struct LambdaInfo {
    const Type*           fnType = nullptr;
    std::vector<Entity*>  captures;        // outer variables the body refers to
    std::vector<Entity*>  params;
    uint8_t               mode = 0;        // 0 = borrow, 1 = copy, 2 = move  (RULE L4, L5)
};

// Everything the code generator needs from semantic analysis.
struct Program {
    TypeContext types;
    std::deque<Entity>  entities;
    std::deque<AggInfo> aggs;
    std::vector<ModuleDecl*> modules;           // dependency order (imports first)
    std::vector<Entity*>     functions;         // every function/method to emit (bodies + externs)
    std::vector<Entity*>     globals;           // module-level vars and consts, init order
    std::vector<AggInfo*>    types_;            // all nominal types
    std::unordered_map<const void*, Entity*> declEntity;   // Param*/binding/pattern node -> entity
    Entity*                  mainFn = nullptr;
    std::vector<std::string> linkLibs;
    std::unordered_map<const void*, LambdaInfo> lambdas;   // keyed by LambdaExpr*

    Entity* newEntity(EntityKind k, std::string_view name) {
        entities.emplace_back();
        entities.back().kind = k;
        entities.back().name = name;
        return &entities.back();
    }
};

class Checker {
public:
    Checker(DiagnosticEngine& diags, ASTContext& astCtx, Program& program, SourceManager& sources)
        : diags_(diags), ast_(astCtx), prog_(program), T_(program.types), srcMgr_(sources) {}

    // Checks `entry` and, first, every module it imports. Returns false on errors.
    bool run(ModuleDecl* entry);
    bool checkMoves();               // use-after-move analysis over every checked function

private:
    struct Scope {
        Scope* parent = nullptr;
        std::unordered_map<std::string_view, Entity*> names;
    };

    struct ModuleInfo {
        Scope  scope;
        bool   collected = false;
        bool   checked = false;
        bool   inProgress = false;
    };

    struct FnContext {
        static uint32_t nextId() { static uint32_t n = 0; return ++n; }
        uint32_t    id = nextId();
        FnContext*  parent = nullptr;          // enclosing function (for lambdas)
        LambdaInfo* lambda = nullptr;          // non-null while checking a lambda body
        bool        inferReturn = false;       // return type is still unknown (lambda without annotation)
        Entity*     fn = nullptr;
        const Type* returnType = nullptr;
        AggInfo*    selfAgg = nullptr;
        const Type* selfType = nullptr;
        int         loopDepth = 0;
        std::vector<std::string_view> labels;
        bool        inUnsafe = false;
    };

    DiagnosticEngine& diags_;
    ASTContext&       ast_;
    Program&          prog_;
    TypeContext&      T_;
    SourceManager&    srcMgr_;
    bool              failed_ = false;

    std::unordered_map<ModuleDecl*, ModuleInfo> modInfo_;
    ModuleDecl* curModule_ = nullptr;
    const Type* curSelf_ = nullptr;      // the type `Self` denotes
    Entity*     selfEntity_ = nullptr;   // the `self` parameter of the method being checked
    Scope*      scope_ = nullptr;
    FnContext*  fn_ = nullptr;
    std::deque<Scope> scopes_;
    std::string_view  intern(std::string_view s);

    // ── driver ────────────────────────────────────────────────────────────────
    void checkModule(ModuleDecl* mod);
    void collectModule(ModuleDecl* mod);
    void collectDecl(DeclNode* d, ModuleInfo& mi);
    void bindImports(ModuleDecl* mod, ModuleInfo& mi);
    void resolveSignatures(ModuleDecl* mod);
    void resolveAgg(AggInfo* a);
    void checkBodies(ModuleDecl* mod);
    void checkFnBody(Entity* fn, AggInfo* owner);

    // ── generics ──────────────────────────────────────────────────────────────
    struct GenericSig {
        std::vector<std::string_view> names;
        std::vector<const Type*>      paramTypes;   // may mention Param types
        const Type*                   ret = nullptr;
        bool                          done = false;
    };
    struct Pending { Entity* fn; AggInfo* owner; };
    std::unordered_map<Entity*, GenericSig> genericSigs_;
    std::deque<Pending> pending_;

    bool        containsParam(const Type* t) const;
    bool        unify(const Type* pattern, const Type* actual, std::vector<const Type*>& bindings);
    const Type* substitute(const Type* t, const std::vector<const Type*>& bindings);
    GenericSig& genericSigOf(Entity* ge);
    Scope*      newTypeScope(Scope* parent, const std::vector<std::string_view>& names, const std::vector<const Type*>& types);
    Entity*     instantiateFn(Entity* ge, const std::vector<const Type*>& args, SourceLocation loc);
    const Type* instantiateAgg(Entity* ge, const std::vector<const Type*>& args, SourceLocation loc);
    const Type* inferGenericEnum(Entity* ge, std::string_view variant, CallExpr* c, const Type* expected, SourceLocation loc);
    const Type* checkGenericCall(ExprNode*& e, CallExpr* c, Entity* ge, const Type* expected);
    void        drainPending();
    DeclNode*   reparse(DeclNode* templ);

    // ── scopes ────────────────────────────────────────────────────────────────
    void pushScope();
    void popScope();
    Entity* lookup(std::string_view name) const;
    Entity* declareLocal(std::string_view name, const Type* t, bool isMut, EntityKind k,
                         const void* key, SourceLocation loc);

    // ── types ─────────────────────────────────────────────────────────────────
    const Type* resolveType(TypeNode* tn);
    bool        foldInt(ExprNode* e, int64_t& out);
    void        addMember(AggInfo* a, DeclNode* m);
    void        checkParamDefaults(Entity* fn);
    const Type* primitiveByName(std::string_view n) const;
    const Type* typeOfEntity(Entity* e);
    AggInfo*    aggOf(const Type* t) const;
    bool        isAssignable(const Type* from, const Type* to) const;

    // ── expressions ───────────────────────────────────────────────────────────
    const Type* check(ExprNode*& e, const Type* expected = nullptr);
    const Type* checkInner(ExprNode*& e, const Type* expected);
    const Type* checkCoerce(ExprNode*& e, const Type* target, std::string_view what = {});
    ExprNode*   coerce(ExprNode* e, const Type* to);
    const Type* suffixType(IntSuffix s) const;
    void        ensureGlobal(Entity* e);
    int         placeKind(ExprNode* e);
    bool        requireMutablePlace(ExprNode* e, std::string_view action);
    const Type* unifyOperands(ExprNode*& l, ExprNode*& r, const Type* lt, const Type* rt, SourceLocation loc,
                              std::string_view opName);
    const Type* joinTypes(ExprNode*& a, const Type* at, ExprNode*& b, const Type* bt, SourceLocation loc);
    const Type* checkIntLit(IntLitExpr* e, const Type* expected);
    const Type* checkFloatLit(FloatLitExpr* e, const Type* expected);
    const Type* checkIdent(ExprNode*& e, IdentExpr* id, const Type* expected);
    const Type* checkUnary(ExprNode*& e, UnaryExpr* u, const Type* expected);
    const Type* checkBinary(ExprNode*& e, BinaryExpr* b, const Type* expected);
    const Type* checkAssign(ExprNode*& e, AssignExpr* a);
    const Type* checkCall(ExprNode*& e, CallExpr* c, const Type* expected);
    const Type* checkMember(ExprNode*& e, MemberExpr* m, const Type* expected);
    const Type* checkIndex(ExprNode*& e, IndexExpr* i);
    const Type* checkStructLit(ExprNode*& e, StructLitExpr* s, const Type* expected);
    const Type* checkIf(ExprNode*& e, IfExpr* i, const Type* expected);
    const Type* checkMatchExpr(ExprNode*& e, MatchExpr* m, const Type* expected);
    const Type* checkCast(ExprNode*& e, CastExpr* c);
    const Type* checkFmtString(FmtStringExpr* f);
    const Type* checkTuple(TupleExpr* t, const Type* expected);
    const Type* checkList(ListExpr* l, const Type* expected);
    const Type* checkMapLit(MapExpr* m, const Type* expected);
    const Type* checkSetLit(SetExpr* s, const Type* expected);
    bool        isHashKey(const Type* t);
    const Type* checkBlockExpr(BlockStmt* b, const Type* expected);
    bool        normalizeArgs(CallExpr* c, const std::vector<ParamView>& ps, std::string_view calleeName,
                              SourceLocation loc);
    std::vector<ParamView> paramsOf(Entity* fn);
    const Type* finishDirect(ExprNode*& e, CallExpr* c, Entity* fn, Res kind, SourceLocation loc);
    bool        argFits(ExprNode* arg, const Type* pt);
    const Type* checkCtorCall(ExprNode*& e, CallExpr* c, AggInfo* a, SourceLocation loc);
    const Type* checkVariantCall(ExprNode*& e, CallExpr* c, AggInfo* a, const VariantInfo* v, SourceLocation loc);
    const Type* checkIndirectCall(ExprNode*& e, CallExpr* c, const Type* ft, SourceLocation loc);
    const Type* checkConversionCall(ExprNode*& e, CallExpr* c, const Type* target);
    bool        builtinSig(const Type* recv, std::string_view name, BuiltinSig& out);
    bool        isResultType(const Type* t);
    Entity*     resultEntity();
    const Type* checkBuiltinFn(ExprNode*& e, CallExpr* c, std::string_view name);
    const Type* checkErrorProp(ExprNode*& e, ErrorPropExpr* ep);
    const Type* checkNullCoalesce(ExprNode*& e, NullCoalesceExpr* nc, const Type* expected);
    const Type* checkSafeCall(ExprNode*& e, SafeCallExpr* sc);
    const Type* checkLambda(ExprNode*& e, LambdaExpr* l, const Type* expected);
    void        noteCapture(Entity* en);
    Entity*     escapingBorrow(ExprNode* e, uint32_t fnId);
    const Type* checkBuiltinMethod(ExprNode*& e, CallExpr* c, MemberExpr* m, const Type* bt, const Type* inner);
    bool        isLvalue(ExprNode* e, bool requireMutable, SourceLocation loc);
    bool        exprIsMutablePlace(ExprNode* e);

    // ── statements & patterns ─────────────────────────────────────────────────
    void checkBlock(BlockStmt* b, bool newScope = true, const Type* expectedTail = nullptr);
    void checkStmt(StmtNode* s);
    void checkVarDecl(VarDeclStmt* v);
    void checkFor(ForStmt* f);
    void checkMatchStmt(MatchStmt* m);
    void checkPattern(PatternNode* p, const Type* subject, bool bindMutable);
    bool alwaysReturns(StmtNode* s) const;
    bool blockAlwaysReturns(BlockStmt* b) const;
    void checkExhaustive(const Type* subject, const std::vector<MatchArm*>& arms, SourceLocation loc);

    // ── diagnostics ───────────────────────────────────────────────────────────
    void err(DiagID id, SourceLocation loc, std::string msg);
    void unsupported(SourceLocation loc, std::string what);
    std::string mangle(std::string_view owner, std::string_view name) const;
};

} // namespace vex::sema

#pragma once
// include/vex/Sema/Types.h
//
// Semantic types. Unlike the syntactic TypeNode tree in the AST, these are resolved,
// canonical and interned: two types are the same type iff their pointers are equal.

#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vex {

class StructDecl;
class ClassDecl;
class EnumDecl;
class FnDecl;
class TraitDecl;
class InterfaceDecl;
class DeclNode;

namespace sema {

enum class TypeKind : uint8_t {
    Void,
    Never,      // bottom type (RULE T15)
    Null,       // the type of the bare literal `null`
    Bool,
    Int,        // 8..128 bits, signed or unsigned
    Float,      // 32 or 64 bits
    Char,       // Unicode scalar value (32-bit)
    Str,        // { ptr, len } UTF-8 (RULE ABI_SP1)
    Any,
    Ptr,        // raw pointer *T
    Ref,        // borrow &T / &mut T
    Owned,      // ^T
    Shared,     // ~T
    Optional,   // T?
    Array,      // [N]T
    Slice,      // view over contiguous elements
    List,       // []T dynamic list { ptr, len, cap } (RULE ABI_SP2)
    Map,        // [K:V]
    Set,        // {}T
    Tuple,
    Fn,
    Struct,
    Class,
    Enum,
    Param,      // generic type parameter (only inside generic declarations)
    Error,      // poisoned type: a diagnostic was already reported
};

class Type {
public:
    TypeKind kind = TypeKind::Error;

    // Int / Float
    uint16_t bits     = 0;
    bool     isSigned = true;
    // Ref
    bool     isMutRef = false;

    // Element-like payloads
    const Type* elem = nullptr;     // Ptr, Ref, Owned, Shared, Optional, Array, Slice, List, Set, Map value
    const Type* key  = nullptr;     // Map key
    uint64_t    count = 0;          // Array length

    // Tuple elements / Fn parameters / nominal generic arguments
    std::vector<const Type*> elems;
    const Type* ret = nullptr;      // Fn return type
    bool isVariadic = false;        // Fn: C-style variadic tail

    // Nominal types
    std::string_view name;
    DeclNode* decl = nullptr;       // StructDecl / ClassDecl / EnumDecl
    std::vector<const Type*> args;  // generic arguments of a nominal instance
    DeclNode* templateDecl = nullptr; // the generic declaration this instance (or pattern) came from

    // Generic parameter index (Param)
    uint32_t paramIndex = 0;

    // Filled by the checker once a nominal type's members are resolved: the types of
    // all fields (struct/class) or of every variant payload (enum). Drives Copy/drop.
    mutable std::vector<const Type*> memberTypes;
    mutable bool hasDeinit = false;

    bool isInt()     const { return kind == TypeKind::Int; }
    bool isFloat()   const { return kind == TypeKind::Float; }
    bool isNumeric() const { return isInt() || isFloat(); }
    bool isBool()    const { return kind == TypeKind::Bool; }
    bool isStr()     const { return kind == TypeKind::Str; }
    bool isVoid()    const { return kind == TypeKind::Void; }
    bool isNever()   const { return kind == TypeKind::Never; }
    bool isError()   const { return kind == TypeKind::Error; }
    bool isOptional()const { return kind == TypeKind::Optional; }
    bool isStruct()  const { return kind == TypeKind::Struct; }
    bool isClass()   const { return kind == TypeKind::Class; }
    bool isEnum()    const { return kind == TypeKind::Enum; }
    bool isNominal() const { return isStruct() || isClass() || isEnum(); }
    bool isFn()      const { return kind == TypeKind::Fn; }
    bool isParam()   const { return kind == TypeKind::Param; }
    bool isRef()     const { return kind == TypeKind::Ref; }

    // Human-readable spelling used in diagnostics.
    std::string toString() const;
};

// Owns and interns every Type of one compilation.
class TypeContext {
public:
    TypeContext();

    const Type* voidTy()  const { return void_; }
    const Type* neverTy() const { return never_; }
    const Type* nullTy()  const { return null_; }
    const Type* boolTy()  const { return bool_; }
    const Type* charTy()  const { return char_; }
    const Type* strTy()   const { return str_; }
    const Type* anyTy()   const { return any_; }
    const Type* errorTy() const { return error_; }
    const Type* f32Ty()   const { return f32_; }
    const Type* f64Ty()   const { return f64_; }

    const Type* intTy(unsigned bits, bool isSigned) const;
    const Type* i64Ty() const { return intTy(64, true); }
    const Type* u8Ty()  const { return intTy(8, false); }
    const Type* u64Ty() const { return intTy(64, false); }

    const Type* ptrTo(const Type* t);
    const Type* refTo(const Type* t, bool isMut);
    const Type* ownedOf(const Type* t);
    const Type* sharedOf(const Type* t);
    const Type* optionalOf(const Type* t);
    const Type* arrayOf(const Type* t, uint64_t n);
    const Type* sliceOf(const Type* t);
    const Type* listOf(const Type* t);
    const Type* setOf(const Type* t);
    const Type* mapOf(const Type* k, const Type* v);
    const Type* tupleOf(std::vector<const Type*> elems);
    const Type* fnType(std::vector<const Type*> params, const Type* ret, bool variadic = false);

    // Nominal types are unique per (declaration, generic arguments).
    const Type* nominal(TypeKind kind, DeclNode* decl, std::string_view name,
                        std::vector<const Type*> args = {});
    const Type* param(std::string_view name, uint32_t index);

private:
    Type* make(TypeKind k);
    const Type* intern(Type&& t, const std::string& key);

    std::deque<Type> arena_;
    std::unordered_map<std::string, const Type*> table_;
    const Type *void_, *never_, *null_, *bool_, *char_, *str_, *any_, *error_, *f32_, *f64_;
    const Type* ints_[2][5];   // [signed?][8,16,32,64,128]
};

// ── Type relations ────────────────────────────────────────────────────────────
// Copy types are bit-copied on assignment; everything else moves (RULE OWN2/OWN3).
bool isCopyType(const Type* t);
// Does destroying a value of this type require running code (freeing memory, deinit)?
bool needsDrop(const Type* t);
// Move-only values (lists, maps, sets, owning pointers and anything containing them) cannot be
// copied implicitly: reading one by value moves it out of its variable.
bool isMoveOnly(const Type* t);
// Can an expression of type `from` be used where `to` is expected without a cast?
// Implements RULE T7 (safe numeric widening), T6 (T -> T?), and never -> anything.
bool isImplicitlyConvertible(const Type* from, const Type* to);

} // namespace sema
} // namespace vex

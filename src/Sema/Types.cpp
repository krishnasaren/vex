// src/Sema/Types.cpp
#include "vex/Sema/Types.h"

#include <algorithm>

namespace vex::sema {

// ── spelling ──────────────────────────────────────────────────────────────────

std::string Type::toString() const {
    auto list = [](const std::vector<const Type*>& v) {
        std::string s;
        for (size_t i = 0; i < v.size(); ++i) {
            if (i) s += ", ";
            s += v[i]->toString();
        }
        return s;
    };
    switch (kind) {
    case TypeKind::Void:  return "void";
    case TypeKind::Never: return "never";
    case TypeKind::Null:  return "null";
    case TypeKind::Bool:  return "bool";
    case TypeKind::Char:  return "char";
    case TypeKind::Str:   return "str";
    case TypeKind::Any:   return "any";
    case TypeKind::Error: return "<error>";
    case TypeKind::Int:
        if (bits == 64) return isSigned ? "int" : "uint";
        return std::string(isSigned ? "int" : "uint") + std::to_string(bits);
    case TypeKind::Float: return bits == 64 ? "float" : "float" + std::to_string(bits);
    case TypeKind::Ptr:      return "*" + elem->toString();
    case TypeKind::Ref:      return std::string(isMutRef ? "&mut " : "&") + elem->toString();
    case TypeKind::Owned:    return "^" + elem->toString();
    case TypeKind::Shared:   return "~" + elem->toString();
    case TypeKind::Optional: return elem->toString() + "?";
    case TypeKind::Array:    return "[" + std::to_string(count) + "]" + elem->toString();
    case TypeKind::Slice:    return "[]" + elem->toString();
    case TypeKind::List:     return "[]" + elem->toString();
    case TypeKind::Set:      return "{}" + elem->toString();
    case TypeKind::Map:      return "[" + key->toString() + ":" + elem->toString() + "]";
    case TypeKind::Tuple:    return "(" + list(elems) + ")";
    case TypeKind::Fn: {
        std::string s = "fn(" + list(elems) + ")";
        if (ret && !ret->isVoid()) s += " -> " + ret->toString();
        return s;
    }
    case TypeKind::Struct: case TypeKind::Class: case TypeKind::Enum: {
        std::string s(name);
        if (!args.empty()) s += "<" + list(args) + ">";
        return s;
    }
    case TypeKind::Param: return std::string(name);
    }
    return "?";
}

// ── construction ──────────────────────────────────────────────────────────────

Type* TypeContext::make(TypeKind k) {
    arena_.emplace_back();
    arena_.back().kind = k;
    return &arena_.back();
}

const Type* TypeContext::intern(Type&& t, const std::string& key) {
    auto it = table_.find(key);
    if (it != table_.end()) return it->second;
    arena_.push_back(std::move(t));
    const Type* ptr = &arena_.back();
    table_.emplace(key, ptr);
    return ptr;
}

TypeContext::TypeContext() {
    void_  = make(TypeKind::Void);
    never_ = make(TypeKind::Never);
    null_  = make(TypeKind::Null);
    bool_  = make(TypeKind::Bool);
    char_  = make(TypeKind::Char);
    str_   = make(TypeKind::Str);
    any_   = make(TypeKind::Any);
    error_ = make(TypeKind::Error);
    f32_   = make(TypeKind::Float); const_cast<Type*>(f32_)->bits = 32;
    f64_   = make(TypeKind::Float); const_cast<Type*>(f64_)->bits = 64;
    const unsigned widths[5] = {8, 16, 32, 64, 128};
    for (int sgn = 0; sgn < 2; ++sgn)
        for (int i = 0; i < 5; ++i) {
            Type* t = make(TypeKind::Int);
            t->bits = static_cast<uint16_t>(widths[i]);
            t->isSigned = sgn == 1;
            ints_[sgn][i] = t;
        }
}

const Type* TypeContext::intTy(unsigned bits, bool isSigned) const {
    int idx = bits == 8 ? 0 : bits == 16 ? 1 : bits == 32 ? 2 : bits == 64 ? 3 : 4;
    return ints_[isSigned ? 1 : 0][idx];
}

static std::string addr(const Type* t) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%p", static_cast<const void*>(t));
    return buf;
}

const Type* TypeContext::ptrTo(const Type* t) {
    Type n; n.kind = TypeKind::Ptr; n.elem = t;
    return intern(std::move(n), "p" + addr(t));
}
const Type* TypeContext::refTo(const Type* t, bool isMut) {
    Type n; n.kind = TypeKind::Ref; n.elem = t; n.isMutRef = isMut;
    return intern(std::move(n), std::string(isMut ? "rm" : "r") + addr(t));
}
const Type* TypeContext::ownedOf(const Type* t) {
    Type n; n.kind = TypeKind::Owned; n.elem = t;
    return intern(std::move(n), "o" + addr(t));
}
const Type* TypeContext::sharedOf(const Type* t) {
    Type n; n.kind = TypeKind::Shared; n.elem = t;
    return intern(std::move(n), "s" + addr(t));
}
const Type* TypeContext::optionalOf(const Type* t) {
    if (t->kind == TypeKind::Optional) return t;   // T?? == T?
    Type n; n.kind = TypeKind::Optional; n.elem = t;
    return intern(std::move(n), "q" + addr(t));
}
const Type* TypeContext::arrayOf(const Type* t, uint64_t n) {
    Type a; a.kind = TypeKind::Array; a.elem = t; a.count = n;
    return intern(std::move(a), "a" + addr(t) + ":" + std::to_string(n));
}
const Type* TypeContext::sliceOf(const Type* t) {
    Type n; n.kind = TypeKind::Slice; n.elem = t;
    return intern(std::move(n), "sl" + addr(t));
}
const Type* TypeContext::listOf(const Type* t) {
    Type n; n.kind = TypeKind::List; n.elem = t;
    return intern(std::move(n), "l" + addr(t));
}
const Type* TypeContext::setOf(const Type* t) {
    Type n; n.kind = TypeKind::Set; n.elem = t;
    return intern(std::move(n), "st" + addr(t));
}
const Type* TypeContext::mapOf(const Type* k, const Type* v) {
    Type n; n.kind = TypeKind::Map; n.key = k; n.elem = v;
    return intern(std::move(n), "m" + addr(k) + ":" + addr(v));
}
const Type* TypeContext::tupleOf(std::vector<const Type*> elems) {
    std::string key = "t";
    for (auto* e : elems) key += addr(e) + ",";
    Type n; n.kind = TypeKind::Tuple; n.elems = std::move(elems);
    return intern(std::move(n), key);
}
const Type* TypeContext::fnType(std::vector<const Type*> params, const Type* ret, bool variadic) {
    std::string key = std::string("f") + (variadic ? "v" : "n") + addr(ret) + "(";
    for (auto* p : params) key += addr(p) + ",";
    Type n; n.kind = TypeKind::Fn; n.elems = std::move(params); n.ret = ret; n.isVariadic = variadic;
    return intern(std::move(n), key);
}
const Type* TypeContext::nominal(TypeKind kind, DeclNode* decl, std::string_view name,
                                 std::vector<const Type*> args) {
    std::string key = "n" + addr(reinterpret_cast<const Type*>(decl)) + "<";
    for (auto* a : args) key += addr(a) + ",";
    Type n; n.kind = kind; n.decl = decl; n.name = name; n.args = std::move(args);
    return intern(std::move(n), key);
}
const Type* TypeContext::param(std::string_view name, uint32_t index) {
    Type n; n.kind = TypeKind::Param; n.name = name; n.paramIndex = index;
    return intern(std::move(n), "g" + std::string(name) + "#" + std::to_string(index));
}

// ── relations ─────────────────────────────────────────────────────────────────

bool isCopyType(const Type* t) {
    switch (t->kind) {
    case TypeKind::Void: case TypeKind::Never: case TypeKind::Null: case TypeKind::Bool:
    case TypeKind::Int:  case TypeKind::Float: case TypeKind::Char: case TypeKind::Ptr:
    case TypeKind::Ref:  case TypeKind::Fn:    case TypeKind::Error: case TypeKind::Param:
        return true;
    case TypeKind::Optional: case TypeKind::Array:
        return isCopyType(t->elem);
    case TypeKind::Tuple:
        return std::all_of(t->elems.begin(), t->elems.end(), isCopyType);
    case TypeKind::Struct: case TypeKind::Enum:
        if (t->hasDeinit) return false;
        return std::all_of(t->memberTypes.begin(), t->memberTypes.end(), isCopyType);
    // str, lists, maps, sets, owned/shared pointers, classes and `any` move.
    default:
        return false;
    }
}

bool needsDrop(const Type* t) {
    switch (t->kind) {
    case TypeKind::Str: case TypeKind::List: case TypeKind::Map: case TypeKind::Set:
    case TypeKind::Owned: case TypeKind::Shared: case TypeKind::Class: case TypeKind::Any:
        return true;
    case TypeKind::Optional: case TypeKind::Array:
        return needsDrop(t->elem);
    case TypeKind::Tuple:
        return std::any_of(t->elems.begin(), t->elems.end(), needsDrop);
    case TypeKind::Struct: case TypeKind::Enum:
        return t->hasDeinit || std::any_of(t->memberTypes.begin(), t->memberTypes.end(), needsDrop);
    default:
        return false;
    }
}

bool isMoveOnly(const Type* t) {
    static thread_local std::unordered_map<const Type*, bool> cache;
    auto it = cache.find(t);
    if (it != cache.end()) return it->second;
    cache[t] = false;                       // cycle guard for recursive types
    bool r = false;
    switch (t->kind) {
    case TypeKind::List: case TypeKind::Map: case TypeKind::Set: case TypeKind::Owned: case TypeKind::Any:
        r = true; break;
    case TypeKind::Optional: case TypeKind::Array: r = isMoveOnly(t->elem); break;
    case TypeKind::Tuple: for (auto* e : t->elems) r = r || isMoveOnly(e); break;
    case TypeKind::Struct: case TypeKind::Enum:
        r = t->hasDeinit;
        for (auto* m : t->memberTypes) r = r || isMoveOnly(m);
        break;
    default: break;
    }
    return cache[t] = r;
}

bool isImplicitlyConvertible(const Type* from, const Type* to) {
    if (from == to) return true;
    if (from->isError() || to->isError()) return true;      // already reported
    if (from->isNever()) return true;                        // RULE T15
    if (to->kind == TypeKind::Any) return true;              // RULE T2
    // RULE T7: widening within one integer family; never between int and float.
    if (from->isInt() && to->isInt())
        return from->isSigned == to->isSigned && from->bits <= to->bits;
    if (from->isFloat() && to->isFloat()) return from->bits <= to->bits;
    // RULE T6/T8: null and T are accepted where T? is expected.
    if (to->isOptional()) {
        if (from->kind == TypeKind::Null) return true;
        return isImplicitlyConvertible(from, to->elem);
    }
    // &mut T coerces to &T (RULE BRW3).
    if (from->isRef() && to->isRef() && from->elem == to->elem && from->isMutRef && !to->isMutRef)
        return true;
    return false;
}

} // namespace vex::sema

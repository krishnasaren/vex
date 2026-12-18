// src/Sema/Check/CheckBuiltin.cpp — methods the compiler implements on built-in types.
#include "vex/Sema/Checker.h"

namespace vex::sema {

bool Checker::builtinSig(const Type* recv, std::string_view n, BuiltinSig& out) {
    const Type* u64 = T_.u64Ty();
    const Type* str = T_.strTy();
    const Type* bo  = T_.boolTy();
    auto set = [&](Bi id, std::vector<const Type*> ps, const Type* ret, bool mut = false) {
        out.id = id; out.params = std::move(ps); out.ret = ret; out.mutating = mut;
        return true;
    };

    switch (recv->kind) {
    case TypeKind::Str:
        if (n == "len")        return set(Bi::StrLen, {}, u64);
        if (n == "isEmpty")    return set(Bi::StrIsEmpty, {}, bo);
        if (n == "contains")   return set(Bi::StrContains, {str}, bo);
        if (n == "startsWith") return set(Bi::StrStartsWith, {str}, bo);
        if (n == "endsWith")   return set(Bi::StrEndsWith, {str}, bo);
        if (n == "indexOf")    return set(Bi::StrIndexOf, {str}, T_.optionalOf(T_.i64Ty()));
        if (n == "trim")       return set(Bi::StrTrim, {}, str);
        if (n == "trimStart")  return set(Bi::StrTrimStart, {}, str);
        if (n == "trimEnd")    return set(Bi::StrTrimEnd, {}, str);
        if (n == "upper")      return set(Bi::StrUpper, {}, str);
        if (n == "lower")      return set(Bi::StrLower, {}, str);
        if (n == "repeat")     return set(Bi::StrRepeat, {u64}, str);
        if (n == "replace")    return set(Bi::StrReplace, {str, str}, str);
        if (n == "split")      return set(Bi::StrSplit, {str}, T_.listOf(str));
        if (n == "charCount")  return set(Bi::StrCharCount, {}, u64);
        if (n == "clone")      return set(Bi::StrClone, {}, str);
        return false;
    case TypeKind::List: {
        const Type* el = recv->elem;
        if (n == "len")      return set(Bi::ListLen, {}, u64);
        if (n == "isEmpty")  return set(Bi::ListIsEmpty, {}, bo);
        if (n == "push")     return set(Bi::ListPush, {el}, T_.voidTy(), true);
        if (n == "pop")      return set(Bi::ListPop, {}, T_.optionalOf(el), true);
        if (n == "clear")    return set(Bi::ListClear, {}, T_.voidTy(), true);
        if (n == "clone")    return set(Bi::ListClone, {}, recv);
        if (n == "insert")   return set(Bi::ListInsert, {u64, el}, T_.voidTy(), true);
        if (n == "remove")   return set(Bi::ListRemove, {u64}, el, true);
        if (n == "reserve")  return set(Bi::ListReserve, {u64}, T_.voidTy(), true);
        if (n == "get")      return set(Bi::ListGet, {u64}, T_.optionalOf(el));
        if (n == "first")    return set(Bi::ListFirst, {}, T_.optionalOf(el));
        if (n == "last")     return set(Bi::ListLast, {}, T_.optionalOf(el));
        if (n == "contains") return set(Bi::ListContains, {el}, bo);
        return false;
    }
    case TypeKind::Array:
        if (n == "len") return set(Bi::ArrayLen, {}, u64);
        return false;
    default:
        return false;
    }
}

const Type* Checker::checkBuiltinMethod(ExprNode*& e, CallExpr* c, MemberExpr* m, const Type* bt, const Type* inner) {
    BuiltinSig sig;
    if (!builtinSig(inner, m->member, sig)) {
        err(DiagID::TYPE_UnknownMember, m->location(), "type '" + inner->toString() + "' has no method '" + std::string(m->member) + "'");
        for (auto& a : c->args) check(a.value, nullptr);
        return T_.errorTy();
    }
    if (sig.mutating && !(bt->isRef() && bt->isMutRef) && bt->kind != TypeKind::Owned)
        if (!requireMutablePlace(m->base, "call '" + std::string(m->member) + "' on")) return T_.errorTy();

    // element-type requirements
    if (sig.id == Bi::ListClone && inner->elem) {
        const Type* el = inner->elem;
        bool cloneable = isCopyType(el) || el->isStr() || (el->kind == TypeKind::List && el->elem && (isCopyType(el->elem) || el->elem->isStr()));
        if (!cloneable) { unsupported(m->location(), "clone of a list whose elements need a deep clone"); return T_.errorTy(); }
    }
    if (sig.id == Bi::ListContains) {
        const Type* el = inner->elem;
        if (!(el->isNumeric() || el->isStr() || el->isBool() || el->kind == TypeKind::Char)) {
            unsupported(m->location(), "'contains' on a list of " + el->toString());
            return T_.errorTy();
        }
    }

    std::vector<ParamView> ps;
    for (auto* p : sig.params) { ParamView pv; pv.type = p; ps.push_back(pv); }
    normalizeArgs(c, ps, m->member, e->location());
    e->sem.kind = (uint8_t)Res::CallBuiltin;
    e->sem.index = (uint32_t)sig.id;
    return sig.ret;
}

} // namespace vex::sema

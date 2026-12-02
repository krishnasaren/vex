#include "vex/Sema/OverloadResolver.h"
#include "vex/AST/Type.h"
#include "vex/Core/DiagnosticIDs.h"
namespace vex {
static std::string typeName(TypeNode* t) {
    if (!t) return {};
    if (t->isa<NamedType>()) return std::string(t->as<NamedType>()->name);
    if (t->isa<QualifiedType>()) { auto* q=t->as<QualifiedType>(); return q->segments.empty()?std::string{}:std::string(q->segments.back()); }
    return {};
}

FnDecl* OverloadResolver::resolve(std::string_view name,
                                   const std::vector<TypeNode*>& argTypes,
                                   const std::vector<FnDecl*>& candidates,
                                   SourceLocation callLoc) {
    if (candidates.empty()) {
        ctx_.diags().emitSimple(DiagID::TYPE_NoMatchingOverload, callLoc,
            "no matching function '" + std::string(name) + "'");
        return nullptr;
    }
    // Score each candidate; pick the best one
    FnDecl* best  = nullptr;
    int     bestS = -1;
    int     ties  = 0;
    for (auto* fn : candidates) {
        int s = scoreCandidate(fn, argTypes);
        if (s > bestS) { best = fn; bestS = s; ties = 1; }
        else if (s == bestS && s >= 0) { ++ties; }
    }
    if (ties > 1) {
        ctx_.diags().emitSimple(DiagID::TYPE_AmbiguousOverload, callLoc,
            "ambiguous overload for '" + std::string(name) + "'");
        return nullptr;
    }
    if (!best || bestS < 0) {
        ctx_.diags().emitSimple(DiagID::TYPE_NoMatchingOverload, callLoc,
            "no matching overload for '" + std::string(name) + "'");
        return nullptr;
    }
    return best;
}

int OverloadResolver::scoreCandidate(FnDecl* fn,
                                      const std::vector<TypeNode*>& argTypes) {
    if (fn->params.size() != argTypes.size()) return -1;
    int score = 0;
    for (size_t i = 0; i < argTypes.size(); ++i) {
        if (!argTypes[i] || !fn->params[i]->type) { score += 1; continue; }
        if (!isConvertible(argTypes[i], fn->params[i]->type)) return -1;
        score += typeName(argTypes[i]) == typeName(fn->params[i]->type) ? 10 : 1;
    }
    return score;
}

bool OverloadResolver::isConvertible(TypeNode* from, TypeNode* to) {
    if (!from || !to) return true;
    const auto a=typeName(from), b=typeName(to);
    if (a==b) return true;
    const bool integer=a=="i8"||a=="i16"||a=="i32"||a=="i64"||a=="i128"||
                       a=="int8"||a=="int16"||a=="int32"||a=="int64"||a=="int128"||
                       a=="u8"||a=="u16"||a=="u32"||a=="u64"||a=="u128"||
                       a=="uint8"||a=="uint16"||a=="uint32"||a=="uint64"||a=="uint128";
    if (integer && (b=="i64"||b=="int64"||b=="u64"||b=="uint64"||b=="f64"||b=="float64")) return true;
    if ((a=="f32"||a=="float32"||a=="i32"||a=="int32"||a=="u32"||a=="uint32") &&
        (b=="f64"||b=="float64")) return true;
    return false;
}

} // namespace vex

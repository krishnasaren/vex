// src/Parser/ParseDecl.cpp
// ============================================================================
// vex/Parser/ParseDecl.cpp
// Top-level and member declaration parsing.
// ============================================================================

#include "vex/Parser/Parser.h"
#include "vex/Core/Assert.h"

namespace vex {

// ── Top-level dispatch ────────────────────────────────────────────────────────

static bool isGenericDecl(DeclNode* d) {
    auto has = [](GenericParamList* g) { return g && !g->empty(); };
    switch (d->kind()) {
    case ASTNodeKind::FnDecl: case ASTNodeKind::AsyncFnDecl: case ASTNodeKind::GeneratorFnDecl:
        return has(d->as<FnDecl>()->generics);
    case ASTNodeKind::StructDecl: return has(d->as<StructDecl>()->generics);
    case ASTNodeKind::EnumDecl:   return has(d->as<EnumDecl>()->generics);
    case ASTNodeKind::ClassDecl:  return has(d->as<ClassDecl>()->generics);
    case ASTNodeKind::ImplDecl:   return has(d->as<ImplDecl>()->generics);
    case ASTNodeKind::TraitDecl:  return has(d->as<TraitDecl>()->generics);
    default: return false;
    }
}

ParseResult<DeclNode*> Parser::parseTopLevelDecl() {
    const size_t startPos = pos_;
    auto result = parseTopLevelDeclImpl();
    if (result.ok() && isGenericDecl(result.get())) {
        std::vector<Token> slice(tokens_.begin() + startPos, tokens_.begin() + pos_);
        slice.push_back(Token::makeEof(pos_ < tokens_.size() ? tokens_[pos_].location() : currentLoc()));
        result.get()->srcTokens = ctx_.keepTokens(std::move(slice));
    }
    return result;
}

ParseResult<DeclNode*> Parser::parseTopLevelDeclImpl() {
    Visibility vis = parseVisibility();

    TokenKind k = current().kind();

    // async fn
    if (k == TokenKind::KW_async) {
        advance();
        if (!check(TokenKind::KW_fn)) {
            expectedError("'fn' after 'async'");
            return ParseResult<DeclNode*>::error();
        }
        advance(); // fn
        bool isGen = match(TokenKind::Star);
        return parseFnDecl(/*isAsync=*/true, isGen, vis);
    }

    if (k == TokenKind::KW_fn) {
        advance();
        // fn* generator
        if (match(TokenKind::Star))
            return parseFnDecl(false, /*isGenerator=*/true, vis);
        return parseFnDecl(false, false, vis);
    }

    if (k == TokenKind::KW_abstract || k == TokenKind::KW_sealed) return parseClassDecl(vis);
    if (k == TokenKind::KW_union) {
        advance();
        auto u = parseStructDecl(vis);
        if (u.ok()) u.get()->isUnion = true;
        return u;
    }
    if (k == TokenKind::KW_comptime && peek(1).kind() == TokenKind::KW_fn) {
        advance(); advance();
        bool isGen = match(TokenKind::Star);
        auto f = parseFnDecl(false, isGen, vis);
        if (f.ok()) f.get()->isComptime = true;
        return f;
    }
    if (k == TokenKind::KW_struct)    { advance(); return parseStructDecl(vis); }
    if (k == TokenKind::KW_class)     { advance(); return parseClassDecl(vis); }
    if (k == TokenKind::KW_enum)      { advance(); return parseEnumDecl(vis); }
    if (k == TokenKind::KW_trait)     { advance(); return parseTraitDecl(vis); }
    if (k == TokenKind::KW_interface) { advance(); return parseInterfaceDecl(vis); }
    if (k == TokenKind::KW_impl)      { advance(); return parseImplDecl(); }
    if (k == TokenKind::KW_type)      { advance(); return parseTypeAliasDecl(vis); }
    if (k == TokenKind::KW_distinct)  { advance(); return parseDistinctDecl(vis); }
    if (k == TokenKind::KW_extern)    return parseExternBlock(vis);
    if (k == TokenKind::Hash && peek(1).kind() == TokenKind::KW_if) return parseCondCompile(vis);
    if (k == TokenKind::KW_thread_local) {
        advance();
        if (!check(TokenKind::KW_var)) { expectedError("'var' after 'thread_local'"); return ParseResult<DeclNode*>::error(); }
        advance();
        auto v = parseVarDecl(vis, /*isLet=*/false);
        if (v.ok()) v.get()->isThreadLocal = true;
        return v;
    }
    if (k == TokenKind::KW_comptime && peek(1).kind() == TokenKind::KW_assert) {
        auto loc = currentLoc();
        advance();
        auto e = parseExpr();
        if (!e.ok()) return ParseResult<DeclNode*>::error();
        match(TokenKind::Semicolon);
        return ParseResult<DeclNode*>(ctx_.make<StaticAssertDecl>(loc, e.get()));
    }
    if (k == TokenKind::KW_comptime && peek(1).kind() == TokenKind::KW_const) {
        advance();   // constants are evaluated at compile time already
        advance();
        return parseConstDecl(vis);
    }
    if (k == TokenKind::KW_var)       { advance(); return parseVarDecl(vis, /*isLet=*/false); }
    if (k == TokenKind::KW_let)       { advance(); return parseVarDecl(vis, /*isLet=*/true); }
    if (k == TokenKind::KW_const && peek(1).kind() == TokenKind::KW_enum) return parseEnumDecl(vis);
    if (k == TokenKind::KW_const)     { advance(); return parseConstDecl(vis); }
    if (k == TokenKind::KW_import)    { advance(); return parseImport(); }
    if (isFromImportStart())         { advance(); parsingFromImport_ = true; return parseImport(); }
    if (k == TokenKind::KW_bitfield)  { advance(); return parseBitfieldDecl(vis); }

    expectedError("top-level declaration (fn, struct, class, enum, trait, ...)");
    advance(); // consume bad token
    return ParseResult<DeclNode*>::error();
}

// ── extern "ABI" [link("lib")] { fn ...  } ───────────────────────────────────
// Each declaration becomes an extern FnDecl whose link name equals its VEX name
// (RULE FFI1). The first is returned; the rest are queued in pendingDecls_.

ParseResult<DeclNode*> Parser::parseExternBlock(Visibility vis) {
    auto loc = currentLoc();
    advance(); // extern

    std::string_view abi = "C";
    if (check(TokenKind::StringLiteral)) {
        auto lit = parsePrimary();
        if (lit.ok() && lit.get()->isa<StringLitExpr>())
            abi = lit.get()->as<StringLitExpr>()->value;
    }

    if (check(TokenKind::Identifier) && current().text() == "link") {
        advance();
        expectConsume(TokenKind::LParen, "expected '(' after 'link'");
        if (check(TokenKind::StringLiteral)) {
            auto lib = parsePrimary();
            if (lib.ok() && lib.get()->isa<StringLitExpr>())
                pendingLinkLibs_.push_back(lib.get()->as<StringLitExpr>()->value);
        }
        expectConsume(TokenKind::RParen, "expected ')' after library name");
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open extern block"))
        return ParseResult<DeclNode*>::error();

    std::vector<DeclNode*> fns;
    while (!check(TokenKind::RBrace) && !atEnd()) {
        auto decorators = parseDecorators();
        if (!check(TokenKind::KW_fn)) {
            expectedError("'fn' declaration in extern block");
            synchronize();
            continue;
        }
        advance(); // fn
        auto fn = parseFnDecl(false, false, vis == Visibility::Unspecified ? Visibility::Pub : vis);
        if (!fn.ok()) { synchronize(); continue; }
        auto* f = fn.get();
        f->isExtern  = true;
        f->externAbi = abi;
        f->linkName  = f->name;
        for (auto* d : decorators) f->decorators.push_back(d);
        fns.push_back(f);
    }
    expectConsume(TokenKind::RBrace, "expected '}' to close extern block");

    if (fns.empty()) {
        diags_.report(DiagID::PARSE_UnexpectedToken, loc, "extern block declares no functions");
        return ParseResult<DeclNode*>::error();
    }
    for (size_t i = 1; i < fns.size(); ++i) pendingDecls_.push_back(fns[i]);
    return ParseResult<DeclNode*>(fns.front());
}

// ── Conditional compilation (RULE CT9, CT10) ──────────────────────────────────
//   #if <cond> { decls } [elif|#elif <cond> { decls }]* [else|#else { decls }]
// Every branch is parsed (so syntax errors are always reported) but only the branch
// whose condition holds survives; the others never reach type checking.

std::optional<ComptimeEnv::Value> Parser::evalComptime(ExprNode* e) {
    using V = ComptimeEnv::Value;
    auto fail = [&]() -> std::optional<V> { return std::nullopt; };
    if (!e) return fail();

    switch (e->kind()) {
    case ASTNodeKind::BoolLitExpr:   return V(e->as<BoolLitExpr>()->value);
    case ASTNodeKind::IntLitExpr:    return V(static_cast<int64_t>(e->as<IntLitExpr>()->value));
    case ASTNodeKind::StringLitExpr: return V(std::string(e->as<StringLitExpr>()->value));
    case ASTNodeKind::IdentExpr: {
        const auto* v = ComptimeEnv::global().find(e->as<IdentExpr>()->name);
        if (!v) return fail();
        return *v;
    }
    case ASTNodeKind::UnaryExpr: {
        auto* u = e->as<UnaryExpr>();
        if (u->op != TokenKind::Bang) return fail();
        auto inner = evalComptime(u->operand);
        if (!inner || !std::holds_alternative<bool>(*inner)) return fail();
        return V(!std::get<bool>(*inner));
    }
    case ASTNodeKind::BinaryExpr: {
        auto* b = e->as<BinaryExpr>();
        auto l = evalComptime(b->left);
        if (!l) return fail();
        if (b->op == TokenKind::AmpAmp || b->op == TokenKind::PipePipe) {
            if (!std::holds_alternative<bool>(*l)) return fail();
            const bool lv = std::get<bool>(*l);
            if (b->op == TokenKind::AmpAmp && !lv) return V(false);   // short-circuit
            if (b->op == TokenKind::PipePipe && lv) return V(true);
            auto r = evalComptime(b->right);
            if (!r || !std::holds_alternative<bool>(*r)) return fail();
            return V(std::get<bool>(*r));
        }
        auto r = evalComptime(b->right);
        if (!r || l->index() != r->index()) return fail();
        if (b->op == TokenKind::Eq)    return V(*l == *r);
        if (b->op == TokenKind::NotEq) return V(*l != *r);
        if (std::holds_alternative<int64_t>(*l)) {
            const int64_t x = std::get<int64_t>(*l), y = std::get<int64_t>(*r);
            switch (b->op) {
            case TokenKind::Less:      return V(x <  y);
            case TokenKind::LessEq:    return V(x <= y);
            case TokenKind::Greater:   return V(x >  y);
            case TokenKind::GreaterEq: return V(x >= y);
            default: break;
            }
        }
        return fail();
    }
    default: return fail();
    }
}

ParseResult<DeclNode*> Parser::parseCondCompile(Visibility vis) {
    auto loc = currentLoc();
    std::vector<DeclNode*> selected;
    bool taken = false;
    bool first = true;

    while (true) {
        bool isElse = false;
        bool cond   = false;

        if (check(TokenKind::Hash)) advance();           // '#' of #if / #elif / #else
        if (first) {
            if (!match(TokenKind::KW_if)) { expectedError("'if' after '#'"); return ParseResult<DeclNode*>::error(); }
        } else if (match(TokenKind::KW_elif)) {
            // elif <cond>
        } else if (match(TokenKind::KW_else)) {
            if (match(TokenKind::KW_if)) { /* else if <cond> */ } else isElse = true;
        } else {
            break;
        }

        if (!isElse) {
            auto condLoc = currentLoc();
            auto expr = parseHeaderExpr();
            if (!expr.ok()) return ParseResult<DeclNode*>::error();
            auto value = evalComptime(expr.get());
            if (!value || !std::holds_alternative<bool>(*value)) {
                diags_.report(DiagID::PARSE_UnexpectedToken, condLoc,
                              "cannot evaluate '#if' condition at compile time "
                              "(it must use #OS, #ARCH, #DEBUG, #RELEASE, #TARGET, -D names and literals)");
                return ParseResult<DeclNode*>::error();
            }
            cond = std::get<bool>(*value);
        }

        if (!expectConsume(TokenKind::LBrace, "expected '{' after #if condition"))
            return ParseResult<DeclNode*>::error();
        const bool keep = !taken && (isElse || cond);
        while (!check(TokenKind::RBrace) && !atEnd()) {
            auto decorators = parseDecorators();
            auto d = parseTopLevelDecl();
            if (!d.ok()) { synchronize(); continue; }
            attachDecorators(d.get(), decorators);
            if (keep) selected.push_back(d.get());
        }
        if (!expectConsume(TokenKind::RBrace, "expected '}' to close #if branch"))
            return ParseResult<DeclNode*>::error();
        if (keep) taken = true;
        first = false;
        if (isElse) break;

        // Another branch only if the next tokens continue the chain.
        const bool chained =
            check(TokenKind::KW_elif) || check(TokenKind::KW_else) ||
            (check(TokenKind::Hash) &&
             (peek(1).kind() == TokenKind::KW_elif || peek(1).kind() == TokenKind::KW_else));
        if (!chained) break;
    }
    (void)vis;

    if (selected.empty()) return ParseResult<DeclNode*>(ctx_.make<EmptyDecl>(loc));
    for (size_t i = 1; i < selected.size(); ++i) pendingDecls_.push_back(selected[i]);
    return ParseResult<DeclNode*>(selected.front());
}

// ── Function declaration ──────────────────────────────────────────────────────

ParseResult<FnDecl*> Parser::parseFnDecl(bool isAsync, bool isGenerator, Visibility vis) {
    auto loc = currentLoc();

    if (!check(TokenKind::Identifier) && !check(TokenKind::KW_init) && !check(TokenKind::KW_deinit)) {
        expectedError("function name");
        return ParseResult<FnDecl*>::error();
    }

    auto* fn = ctx_.make<FnDecl>(loc);
    fn->name      = ctx_.intern(current().text());
    fn->vis       = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    fn->isAsync    = isAsync;
    fn->isGenerator= isGenerator;
    advance(); // consume name

    // Generic parameters <T, U>
    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) fn->generics = gp.get();
    }

    // Parameter list
    auto params = parseParamList();
    for (auto& p : params) {
        auto* param = ctx_.make<Param>(p.loc);
        param->name          = ctx_.intern(p.name);
        param->type          = p.type;
        param->defaultValue  = p.defVal;
        param->isSelf        = p.isSelf;
        param->isRefSelf     = p.isBorrow;
        param->isMutableBorrow = p.isMut;
        param->isVariadic    = p.isVariadic;
        param->isMutableBorrow = p.isMut;
        param->pattern         = p.pattern;
        fn->params.push_back(param);
    }

    // Return type
    fn->returnType = parseReturnType();

    // Where clause
    if (check(TokenKind::KW_where)) {
        auto wc = parseWhereClause();
        if (wc.ok()) fn->where_ = wc.get();
    }

    // Body: either '=' expr (expression body) or '{' block
    if (match(TokenKind::Assign)) {
        // Single-expression body: fn f() -> T = expr
        auto expr = parseExpr();
        if (!expr.ok()) return ParseResult<FnDecl*>::error();
        // Wrap in a block with trailing expression
        auto* block = ctx_.make<BlockStmt>(loc);
        block->trailingExpr = expr.get();
        fn->body = block;
    } else if (check(TokenKind::LBrace)) {
        auto block = parseBlock();
        if (!block.ok()) return ParseResult<FnDecl*>::error();
        fn->body = block.get();
    } else {
        // Abstract (no body — valid in traits/interfaces)
        fn->isAbstract = true;
    }

    return ParseResult<FnDecl*>(fn);
}

// ── Struct declaration ────────────────────────────────────────────────────────

ParseResult<StructDecl*> Parser::parseStructDecl(Visibility vis) {
    auto loc = currentLoc();

    if (!check(TokenKind::Identifier)) {
        expectedError("struct name");
        return ParseResult<StructDecl*>::error();
    }

    auto* decl = ctx_.make<StructDecl>(loc);
    decl->name = ctx_.intern(current().text());
    decl->vis  = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    advance();

    // Generic parameters
    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) decl->generics = gp.get();
    }

    // Implementations: struct Foo : Interface1, Trait2 { }
    if (match(TokenKind::Colon)) {
        do {
            auto t = parseType();
            if (t.ok()) decl->impls.push_back(t.get());
        } while (match(TokenKind::Comma));
    }

    // Where clause
    if (check(TokenKind::KW_where)) {
        auto wc = parseWhereClause();
        if (wc.ok()) decl->where_ = wc.get();
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open struct body"))
        return ParseResult<StructDecl*>::error();

    while (!check(TokenKind::RBrace) && !atEnd()) {
        auto decorators = parseDecorators();
        auto member = parseMemberDecl(/*inClass=*/false, /*inTrait=*/false, /*inInterface=*/false);
        if (member.ok()) {
            decl->members.push_back(member.get());
            match(TokenKind::Comma); // optional field separator
        } else {
            synchronize({TokenKind::RBrace});
        }
    }

    expectConsume(TokenKind::RBrace);
    return ParseResult<StructDecl*>(decl);
}

// ── Class declaration ─────────────────────────────────────────────────────────

ParseResult<ClassDecl*> Parser::parseClassDecl(Visibility vis) {
    auto loc = currentLoc();

    bool isAbstract = false;
    bool isSealed   = false;
    if (current().kind() == TokenKind::KW_abstract) { isAbstract = true; advance(); }
    if (current().kind() == TokenKind::KW_sealed)   { isSealed   = true; advance(); }

    // Consume 'class' keyword if not yet consumed
    if (check(TokenKind::KW_class)) advance();

    if (!check(TokenKind::Identifier)) {
        expectedError("class name");
        return ParseResult<ClassDecl*>::error();
    }

    auto* decl = ctx_.make<ClassDecl>(loc);
    decl->name       = ctx_.intern(current().text());
    decl->vis        = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    decl->isAbstract = isAbstract;
    decl->isSealed   = isSealed;
    advance();

    // Generic parameters
    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) decl->generics = gp.get();
    }

    // Inheritance: class Child : Parent, Interface1, Trait2
    if (match(TokenKind::Colon)) {
        // First type is parent (if it is a class name — sema resolves)
        auto first = parseType();
        if (first.ok()) decl->superClass = first.get();

        while (match(TokenKind::Comma)) {
            auto t = parseType();
            if (t.ok()) decl->impls.push_back(t.get());
        }
    }

    if (check(TokenKind::KW_where)) {
        auto wc = parseWhereClause();
        if (wc.ok()) decl->where_ = wc.get();
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open class body"))
        return ParseResult<ClassDecl*>::error();

    while (!check(TokenKind::RBrace) && !atEnd()) {
        auto decorators = parseDecorators();
        auto member = parseMemberDecl(/*inClass=*/true, false, false);
        if (member.ok()) {
            decl->members.push_back(member.get());
            match(TokenKind::Comma); // optional field separator
        } else {
            synchronize({TokenKind::RBrace});
        }
    }

    expectConsume(TokenKind::RBrace);
    return ParseResult<ClassDecl*>(decl);
}

// ── Enum declaration ──────────────────────────────────────────────────────────

ParseResult<EnumDecl*> Parser::parseEnumDecl(Visibility vis) {
    auto loc = currentLoc();

    bool isConst = false;
    if (check(TokenKind::KW_const)) { isConst = true; advance(); }
    if (check(TokenKind::KW_enum))  { advance(); }

    if (!check(TokenKind::Identifier)) {
        expectedError("enum name");
        return ParseResult<EnumDecl*>::error();
    }

    auto* decl = ctx_.make<EnumDecl>(loc);
    decl->name    = ctx_.intern(current().text());
    decl->vis     = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    decl->isConst = isConst;
    advance();

    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) decl->generics = gp.get();
    }

    // const enum base type: enum Flags: uint32 { }
    if (isConst && match(TokenKind::Colon)) {
        auto bt = parseType();
        if (bt.ok()) decl->baseType = bt.get();
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open enum body"))
        return ParseResult<EnumDecl*>::error();

    while (!check(TokenKind::RBrace) && !atEnd()) {
        // Methods inside enum
        if (check(TokenKind::KW_fn) || check(TokenKind::KW_async)) {
            Visibility mvis = parseVisibility();
            if (check(TokenKind::KW_async)) advance();
            if (check(TokenKind::KW_fn)) advance();
            auto fn = parseFnDecl(false, false, mvis);
            if (fn.ok()) decl->methods.push_back(fn.get());
            continue;
        }
        auto variant = parseEnumVariant();
        if (variant.ok()) {
            decl->variants.push_back(variant.get());
        } else {
            synchronize({TokenKind::RBrace, TokenKind::Identifier});
        }
        match(TokenKind::Comma); // optional comma between variants
    }

    expectConsume(TokenKind::RBrace);
    return ParseResult<EnumDecl*>(decl);
}

ParseResult<EnumVariantDecl*> Parser::parseEnumVariant() {
    auto loc = currentLoc();

    if (!check(TokenKind::Identifier)) {
        expectedError("enum variant name");
        return ParseResult<EnumVariantDecl*>::error();
    }

    auto* v = ctx_.make<EnumVariantDecl>(loc);
    v->name = ctx_.intern(current().text());
    advance();

    // Data variant: Variant(T1, T2)  or  Variant(name1: T1, name2: T2)
    if (match(TokenKind::LParen)) {
        while (!check(TokenKind::RParen) && !atEnd()) {
            auto ploc = currentLoc();
            auto* p = ctx_.make<Param>(ploc);
            if (check(TokenKind::Identifier) && peek().kind() == TokenKind::Colon) {
                p->name = ctx_.intern(current().text());
                advance();
                advance(); // :
            }
            auto t = parseType();
            if (!t.ok()) { synchronize({TokenKind::RParen, TokenKind::Comma}); break; }
            p->type = t.get();
            v->dataFields.push_back(p);
            if (!match(TokenKind::Comma)) break;
        }
        expectConsume(TokenKind::RParen);
    }

    // Const enum value: Variant = 42
    if (match(TokenKind::Assign)) {
        auto expr = parseExpr();
        if (expr.ok()) v->constValue = expr.get();
    }

    return ParseResult<EnumVariantDecl*>(v);
}

// ── Trait declaration ─────────────────────────────────────────────────────────

ParseResult<TraitDecl*> Parser::parseTraitDecl(Visibility vis) {
    auto loc = currentLoc();

    if (!check(TokenKind::Identifier)) {
        expectedError("trait name");
        return ParseResult<TraitDecl*>::error();
    }

    auto* decl = ctx_.make<TraitDecl>(loc);
    decl->name = ctx_.intern(current().text());
    decl->vis  = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    advance();

    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) decl->generics = gp.get();
    }

    // Super traits: trait B : A + C
    if (match(TokenKind::Colon)) {
        do {
            auto t = parseType();
            if (t.ok()) decl->superTraits.push_back(t.get());
        } while (match(TokenKind::Plus));
    }

    if (check(TokenKind::KW_where)) {
        auto wc = parseWhereClause();
        if (wc.ok()) decl->where_ = wc.get();
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open trait body"))
        return ParseResult<TraitDecl*>::error();

    while (!check(TokenKind::RBrace) && !atEnd()) {
        auto decorators = parseDecorators();
        auto member = parseMemberDecl(false, /*inTrait=*/true, false);
        if (member.ok()) decl->members.push_back(member.get());
        else synchronize({TokenKind::RBrace});
    }

    expectConsume(TokenKind::RBrace);
    return ParseResult<TraitDecl*>(decl);
}

// ── Interface declaration ─────────────────────────────────────────────────────

ParseResult<InterfaceDecl*> Parser::parseInterfaceDecl(Visibility vis) {
    auto loc = currentLoc();

    if (!check(TokenKind::Identifier)) {
        expectedError("interface name");
        return ParseResult<InterfaceDecl*>::error();
    }

    auto* decl = ctx_.make<InterfaceDecl>(loc);
    decl->name = ctx_.intern(current().text());
    decl->vis  = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    advance();

    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) decl->generics = gp.get();
    }

    if (match(TokenKind::Colon)) {
        do {
            auto t = parseType();
            if (t.ok()) decl->superInterfaces.push_back(t.get());
        } while (match(TokenKind::Comma));
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open interface body"))
        return ParseResult<InterfaceDecl*>::error();

    while (!check(TokenKind::RBrace) && !atEnd()) {
        auto decorators = parseDecorators();
        Visibility mvis = parseVisibility();
        bool isAsync = false;
        if (match(TokenKind::KW_async)) isAsync = true;
        if (!check(TokenKind::KW_fn)) {
            expectedError("'fn' in interface body");
            synchronize({TokenKind::RBrace, TokenKind::KW_fn});
            continue;
        }
        advance(); // consume 'fn'
        auto fn = parseFnDecl(isAsync, false, mvis);
        if (fn.ok()) {
            fn.get()->isAbstract = true;
            decl->methods.push_back(fn.get());
        }
    }

    expectConsume(TokenKind::RBrace);
    return ParseResult<InterfaceDecl*>(decl);
}

// ── Impl declaration ──────────────────────────────────────────────────────────

ParseResult<ImplDecl*> Parser::parseImplDecl() {
    auto loc = currentLoc();
    auto* decl = ctx_.make<ImplDecl>(loc);

    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) decl->generics = gp.get();
    }

    // impl TraitName for TypeName  OR  impl TypeName
    auto firstType = parseType();
    if (!firstType.ok()) return ParseResult<ImplDecl*>::error();

    if (match(TokenKind::KW_for)) {
        // impl Trait for Type
        decl->ofTrait = firstType.get();
        auto forType = parseType();
        if (!forType.ok()) return ParseResult<ImplDecl*>::error();
        decl->forType = forType.get();
    } else {
        // impl Type
        decl->forType = firstType.get();
    }

    if (check(TokenKind::KW_where)) {
        auto wc = parseWhereClause();
        if (wc.ok()) decl->where_ = wc.get();
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open impl body"))
        return ParseResult<ImplDecl*>::error();

    while (!check(TokenKind::RBrace) && !atEnd()) {
        auto decorators = parseDecorators();
        auto member = parseMemberDecl(false, false, false);
        if (member.ok()) decl->members.push_back(member.get());
        else synchronize({TokenKind::RBrace});
    }

    expectConsume(TokenKind::RBrace);
    return ParseResult<ImplDecl*>(decl);
}

// ── Member declaration dispatcher ────────────────────────────────────────────

ParseResult<DeclNode*> Parser::parseMemberDecl(bool inClass, bool inTrait, bool inInterface) {
    Visibility vis = parseVisibility();

    bool isStatic   = false;
    bool isAbstract = false;
    bool isAsync    = false;
    bool isGenerator= false;
    bool isFinal    = false;

    if (match(TokenKind::KW_static))   isStatic = true;
    if (match(TokenKind::KW_abstract)) isAbstract = true;
    if (current().kind() == TokenKind::KW_async) {
        isAsync = true; advance();
    }

    TokenKind k = current().kind();

    if (k == TokenKind::KW_fn) {
        advance();
        if (check(TokenKind::Star)) { isGenerator = true; advance(); }
        return parseMemberFn(vis, isStatic, isAsync, isGenerator, isAbstract || inInterface);
    }

    if (k == TokenKind::KW_init) {
        advance();
        return parseInitDecl(vis);
    }

    if (k == TokenKind::KW_deinit) {
        advance();
        return parseDeinitDecl();
    }

    if (k == TokenKind::KW_prop) {
        advance();
        return parsePropDecl(vis, isStatic);
    }

    if (k == TokenKind::KW_op) {
        advance();
        return parseOperatorDecl(vis);
    }

    if (k == TokenKind::KW_var || k == TokenKind::KW_let) {
        advance();
        return parseFieldDecl(vis, isStatic);
    }

    // Identifier as field name (bare field)
    if (k == TokenKind::Identifier) {
        return parseFieldDecl(vis, isStatic);
    }

    expectedError("member declaration (fn, init, deinit, prop, op, or field)");
    advance();
    return ParseResult<DeclNode*>::error();
}

ParseResult<FnDecl*> Parser::parseMemberFn(Visibility vis, bool isStatic,
                                             bool isAsync, bool isGenerator,
                                             bool isAbstract) {
    auto loc = currentLoc();
    if (!check(TokenKind::Identifier)) {
        expectedError("method name");
        return ParseResult<FnDecl*>::error();
    }

    auto* fn = ctx_.make<FnDecl>(loc);
    fn->name       = ctx_.intern(current().text());
    fn->vis        = (vis == Visibility::Unspecified) ? (isStatic ? Visibility::Pub : Visibility::Pub) : vis;
    fn->isStatic   = isStatic;
    fn->isAsync    = isAsync;
    fn->isGenerator= isGenerator;
    fn->isAbstract = isAbstract;
    advance();

    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) fn->generics = gp.get();
    }

    auto params = parseParamList();
    for (auto& p : params) {
        auto* param = ctx_.make<Param>(p.loc);
        param->name         = ctx_.intern(p.name);
        param->type         = p.type;
        param->defaultValue = p.defVal;
        param->isSelf       = p.isSelf;
        param->isRefSelf    = p.isBorrow;
        param->isMutableBorrow = p.isMut;
        param->pattern = p.pattern;
        param->isVariadic   = p.isVariadic;
        fn->params.push_back(param);
    }

    fn->returnType = parseReturnType();

    if (check(TokenKind::KW_where)) {
        auto wc = parseWhereClause();
        if (wc.ok()) fn->where_ = wc.get();
    }

    if (isAbstract) {
        // No body expected
        return ParseResult<FnDecl*>(fn);
    }

    if (match(TokenKind::Assign)) {
        auto expr = parseExpr();
        if (!expr.ok()) return ParseResult<FnDecl*>::error();
        auto* block = ctx_.make<BlockStmt>(loc);
        block->trailingExpr = expr.get();
        fn->body = block;
    } else if (check(TokenKind::LBrace)) {
        auto block = parseBlock();
        if (!block.ok()) return ParseResult<FnDecl*>::error();
        fn->body = block.get();
    } else {
        fn->isAbstract = true;
    }

    return ParseResult<FnDecl*>(fn);
}

// ── Init / Deinit ─────────────────────────────────────────────────────────────

ParseResult<InitDecl*> Parser::parseInitDecl(Visibility vis) {
    auto loc = currentLoc();
    auto* decl = ctx_.make<InitDecl>(loc);
    decl->vis = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;

    auto params = parseParamList();
    for (auto& p : params) {
        auto* param = ctx_.make<Param>(p.loc);
        param->name = ctx_.intern(p.name);
        param->type = p.type;
        param->isSelf = p.isSelf;
        param->isRefSelf = p.isBorrow;
        param->isMutableBorrow = p.isMut;
        param->pattern = p.pattern;
        decl->params.push_back(param);
    }

    if (match(TokenKind::Assign)) {
        // Short-form: init(x, y) = auto-assigns
        decl->isShortForm = true;
        // Consume optional expression (short form body)
        if (canStartExpr(current().kind())) {
            parseExpr(); // discard — sema generates assignments
        }
    } else if (check(TokenKind::LBrace)) {
        auto block = parseBlock();
        if (block.ok()) decl->body = block.get();
    }

    return ParseResult<InitDecl*>(decl);
}

ParseResult<DeinitDecl*> Parser::parseDeinitDecl() {
    auto loc = currentLoc();
    auto* decl = ctx_.make<DeinitDecl>(loc);

    if (check(TokenKind::LBrace)) {
        auto block = parseBlock();
        if (block.ok()) decl->body = block.get();
    }

    return ParseResult<DeinitDecl*>(decl);
}

// ── Field / Prop / Operator ───────────────────────────────────────────────────

ParseResult<FieldDecl*> Parser::parseFieldDecl(Visibility vis, bool isStatic) {
    auto loc = currentLoc();

    if (!check(TokenKind::Identifier)) {
        expectedError("field name");
        return ParseResult<FieldDecl*>::error();
    }

    auto* decl = ctx_.make<FieldDecl>(loc);
    decl->name     = ctx_.intern(current().text());
    decl->vis      = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    decl->isStatic = isStatic;
    advance();

    if (match(TokenKind::Colon)) {
        auto t = parseType();
        if (t.ok()) decl->type = t.get();
    }

    if (match(TokenKind::Assign)) {
        auto expr = parseExpr();
        if (expr.ok()) decl->defaultValue = expr.get();
    }

    return ParseResult<FieldDecl*>(decl);
}

ParseResult<PropDecl*> Parser::parsePropDecl(Visibility vis, bool isStatic) {
    auto loc = currentLoc();

    if (!check(TokenKind::Identifier)) {
        expectedError("property name");
        return ParseResult<PropDecl*>::error();
    }

    auto* decl = ctx_.make<PropDecl>(loc);
    decl->name     = ctx_.intern(current().text());
    decl->vis      = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    decl->isStatic = isStatic;
    advance();

    if (match(TokenKind::Colon)) {
        auto t = parseType();
        if (t.ok()) decl->type = t.get();
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open property body"))
        return ParseResult<PropDecl*>::error();

    while (!check(TokenKind::RBrace) && !atEnd()) {
        if (check(TokenKind::Identifier) && current().text() == "get") {
            advance();
            if (match(TokenKind::FatArrow) && !check(TokenKind::LBrace)) {
                auto expr = parseExpr();
                if (expr.ok()) decl->getter = expr.get();
            } else if (check(TokenKind::LBrace)) {
                auto block = parseBlock();
                if (block.ok()) decl->getterBlock = block.get();
            }
        } else if (check(TokenKind::Identifier) && current().text() == "set") {
            advance();
            if (match(TokenKind::LParen)) {
                auto* p = ctx_.make<Param>(currentLoc());
                p->name = ctx_.intern(current().text());
                advance();
                expectConsume(TokenKind::RParen);
                decl->setterParam = p;
            }
            if (match(TokenKind::FatArrow) && !check(TokenKind::LBrace)) {
                auto expr = parseExpr();
                if (expr.ok()) decl->setter = expr.get();
            } else if (check(TokenKind::LBrace)) {
                auto block = parseBlock();
                if (block.ok()) decl->setterBlock = block.get();
            }
        } else {
            advance(); // skip unknown tokens
        }
    }

    expectConsume(TokenKind::RBrace);
    if (!decl->getter && !decl->getterBlock) decl->isReadOnly = true;
    return ParseResult<PropDecl*>(decl);
}

ParseResult<OperatorDecl*> Parser::parseOperatorDecl(Visibility vis) {
    auto loc = currentLoc();
    auto* decl = ctx_.make<OperatorDecl>(loc);
    decl->vis = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;

    // Operator name: +, -, *, [], ()=, str(), etc.
    std::string opName;
    if (check(TokenKind::LBracket)) {
        advance();
        if (match(TokenKind::RBracket)) {
            if (match(TokenKind::Assign)) opName = "[]=";
            else opName = "[]";
        }
    } else if (check(TokenKind::LParen)) {
        advance(); expectConsume(TokenKind::RParen);
        opName = "()";
    } else if (check(TokenKind::Identifier)) {
        // str() or other named ops
        opName = std::string(current().text());
        advance();
        if (match(TokenKind::LParen)) {
            expectConsume(TokenKind::RParen);
            opName += "()";
        }
    } else {
        // Symbolic op: + - * / == < etc.
        opName = std::string(tokenKindName(current().kind()));
        advance();
    }

    decl->opName = ctx_.intern(opName);

    auto params = parseParamList();
    for (auto& p : params) {
        auto* param = ctx_.make<Param>(p.loc);
        param->name = ctx_.intern(p.name);
        param->type = p.type;
        decl->params.push_back(param);
    }

    decl->returnType = parseReturnType();

    if (match(TokenKind::Assign)) {
        auto expr = parseExpr();
        if (expr.ok()) decl->bodyExpr = expr.get();
    } else if (check(TokenKind::LBrace)) {
        auto block = parseBlock();
        if (block.ok()) decl->body = block.get();
    }

    return ParseResult<OperatorDecl*>(decl);
}

// ── Type alias / Distinct / Var / Const / Bitfield ───────────────────────────

ParseResult<TypeAliasDecl*> Parser::parseTypeAliasDecl(Visibility vis) {
    auto loc = currentLoc();
    if (!check(TokenKind::Identifier)) {
        expectedError("type alias name");
        return ParseResult<TypeAliasDecl*>::error();
    }

    auto* decl = ctx_.make<TypeAliasDecl>(loc);
    decl->name = ctx_.intern(current().text());
    decl->vis  = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    advance();

    if (check(TokenKind::Less)) {
        auto gp = parseGenericParams();
        if (gp.ok()) decl->generics = gp.get();
    }

    if (!expectConsume(TokenKind::Assign, "expected '=' in type alias"))
        return ParseResult<TypeAliasDecl*>::error();

    auto t = parseType();
    if (!t.ok()) return ParseResult<TypeAliasDecl*>::error();
    decl->aliasOf = t.get();

    return ParseResult<TypeAliasDecl*>(decl);
}

ParseResult<DistinctDecl*> Parser::parseDistinctDecl(Visibility vis) {
    auto loc = currentLoc();
    // consume 'type' keyword if present
    if (check(TokenKind::KW_type)) advance();

    if (!check(TokenKind::Identifier)) {
        expectedError("distinct type name");
        return ParseResult<DistinctDecl*>::error();
    }

    auto* decl = ctx_.make<DistinctDecl>(loc);
    decl->name = ctx_.intern(current().text());
    decl->vis  = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    advance();

    if (!expectConsume(TokenKind::Assign, "expected '=' in distinct type"))
        return ParseResult<DistinctDecl*>::error();

    auto t = parseType();
    if (!t.ok()) return ParseResult<DistinctDecl*>::error();
    decl->baseType = t.get();

    return ParseResult<DistinctDecl*>(decl);
}

ParseResult<VarDecl*> Parser::parseVarDecl(Visibility vis, bool isLet) {
    auto loc = currentLoc();

    auto* decl = ctx_.make<VarDecl>(loc);
    decl->vis       = (vis == Visibility::Unspecified) ? Visibility::Priv : vis;
    decl->isMutable = !isLet;
    decl->isLet     = isLet;

    if (check(TokenKind::LParen) || check(TokenKind::LBrace)) {
        // let (a, b) := expr  /  let { x, y } := expr   — destructuring
        auto pat = parsePatternAtom();
        if (!pat.ok()) return ParseResult<VarDecl*>::error();
        decl->pattern = pat.get();
    } else if (check(TokenKind::Identifier)) {
        decl->name = ctx_.intern(current().text());
        advance();
    } else {
        expectedError("variable name");
        return ParseResult<VarDecl*>::error();
    }

    if (match(TokenKind::Colon)) {
        auto t = parseType();
        if (t.ok()) decl->type = t.get();
    }

    if (match(TokenKind::Assign) || match(TokenKind::ColonAssign)) {
        auto expr = parseExpr();
        if (expr.ok()) decl->initializer = expr.get();
    }

    return ParseResult<VarDecl*>(decl);
}

ParseResult<ConstDecl*> Parser::parseConstDecl(Visibility vis) {
    auto loc = currentLoc();
    if (!check(TokenKind::Identifier)) {
        expectedError("constant name");
        return ParseResult<ConstDecl*>::error();
    }

    auto* decl = ctx_.make<ConstDecl>(loc);
    decl->name = ctx_.intern(current().text());
    decl->vis  = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    advance();

    if (match(TokenKind::Colon)) {
        auto t = parseType();
        if (t.ok()) decl->type = t.get();
    }

    if (match(TokenKind::Assign) || match(TokenKind::ColonAssign)) {
        auto expr = parseExpr();
        if (expr.ok()) decl->value = expr.get();
    }

    return ParseResult<ConstDecl*>(decl);
}

ParseResult<BitfieldDecl*> Parser::parseBitfieldDecl(Visibility vis) {
    auto loc = currentLoc();
    // 'bitfield' already consumed; next: 'struct'
    if (check(TokenKind::KW_struct)) advance();

    if (!check(TokenKind::Identifier)) {
        expectedError("bitfield name");
        return ParseResult<BitfieldDecl*>::error();
    }

    auto* decl = ctx_.make<BitfieldDecl>(loc);
    decl->name = ctx_.intern(current().text());
    decl->vis  = (vis == Visibility::Unspecified) ? Visibility::Pub : vis;
    advance();

    if (match(TokenKind::Colon)) {
        auto t = parseType();
        if (t.ok()) decl->baseType = t.get();
    }

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open bitfield body"))
        return ParseResult<BitfieldDecl*>::error();

    while (!check(TokenKind::RBrace) && !atEnd()) {
        BitfieldField bf;
        bf.loc = currentLoc();

        if (check(TokenKind::Identifier)) {
            bf.name = ctx_.intern(current().text());
            advance();
        } else if (check(TokenKind::KW_let) || check(TokenKind::Identifier)) {
            bf.name = "_";
            advance();
        }

        if (match(TokenKind::Colon)) {
            auto bits = parseExpr();
            // We need a literal integer — extract from expr
            if (bits.ok() && bits.get()->is(ASTNodeKind::IntLitExpr)) {
                bf.bits = static_cast<uint32_t>(bits.get()->as<IntLitExpr>()->value);
            }
        }
        decl->fields.push_back(bf);
        match(TokenKind::Comma);
        match(TokenKind::Semicolon);
    }

    expectConsume(TokenKind::RBrace);
    return ParseResult<BitfieldDecl*>(decl);
}

} // namespace vex

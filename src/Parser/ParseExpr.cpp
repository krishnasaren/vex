// src/Parser/ParseExpr.cpp
// ============================================================================
// vex/Parser/ParseExpr.cpp
// Expression parsing using Pratt (top-down operator precedence) algorithm.
// ============================================================================

#include "vex/Parser/Parser.h"
#include "vex/Lexer/Lexer.h"
#include "vex/Core/MemoryBuffer.h"
#include "vex/Core/Assert.h"
#include <sstream>

namespace vex {

// '?' begins a conditional expression (cond ? a : b) only when an expression
// follows on the same line; otherwise it is postfix error propagation (expr?).
static bool isTernaryQuestion(const Token& q, const Token& next) {
    TokenKind nk = next.kind();
    if (nk == TokenKind::RParen   || nk == TokenKind::RBracket || nk == TokenKind::RBrace ||
        nk == TokenKind::Comma    || nk == TokenKind::Semicolon|| nk == TokenKind::Dot    ||
        nk == TokenKind::Colon    || nk == TokenKind::Question || nk == TokenKind::Eof)
        return false;
    const char* a = q.text().data() + q.text().size();
    const char* b = next.text().data();
    // T?(expr) -- safe conversion call: '?' directly adjacent to '('
    if (nk == TokenKind::LParen && a && b && a == b) return false;
    if (a && b && b >= a)
        for (const char* p = a; p < b; ++p)
            if (*p == '\n') return false;
    return true;
}

// ── Main entry point ──────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseExpr(Prec minPrec) {
    // Parse unary prefix or primary
    ParseResult<ExprNode*> left = parseUnary();
    if (!left.ok()) return left;

    // Pratt loop: consume infix/postfix operators while they have enough precedence
    return parseInfix(left.get(), minPrec);
}

ParseResult<ExprNode*> Parser::parseInfix(ExprNode* left, Prec minPrec) {
    while (!atEnd()) {
        TokenKind k = current().kind();
        Prec prec = infixPrecedence(k);

        if (prec == Prec::None || prec < minPrec)
            break;

        // Assignment operators (right-associative)
        if (isAssignment(k)) {
            auto loc = currentLoc();
            TokenKind op = k;
            advance();
            auto right = parseExpr(Prec::Assignment); // right-associative
            if (!right.ok()) return right;
            left = ctx_.make<AssignExpr>(loc, op, left, right.get());
            continue;
        }

        // Error propagation postfix ?
        if (k == TokenKind::Question) {
            auto loc = currentLoc();
            bool isTernary = isTernaryQuestion(current(), peek(1));
            advance();
            if (isTernary) {
                auto* t = ctx_.make<IfExpr>(loc);
                t->condition = left;
                auto thenE = parseExpr(Prec::ErrorProp);
                if (!thenE.ok()) return thenE;
                t->thenBranch = thenE.get();
                if (!expectConsume(TokenKind::Colon, "expected ':' in conditional expression"))
                    return ParseResult<ExprNode*>::error();
                auto elseE = parseExpr(Prec::ErrorProp);
                if (!elseE.ok()) return elseE;
                t->elseBranch = elseE.get();
                left = t;
                continue;
            }
            left = ctx_.make<ErrorPropExpr>(loc, left);
            continue;
        }

        // Check if this is a pure postfix operator (suffix () [] . ?. ++ --)
        // vs a binary infix operator. Postfix has higher precedence via parsePostfix.
        bool isPostfix = (k == TokenKind::LParen   ||
                          k == TokenKind::LBracket  ||
                          k == TokenKind::Dot        ||
                          k == TokenKind::QuestionDot||
                          k == TokenKind::PlusPlus   ||
                          k == TokenKind::MinusMinus ||
                          k == TokenKind::ColonColon ||
                          k == TokenKind::KW_as      ||
                          k == TokenKind::KW_as_q    ||
                          k == TokenKind::KW_is);

        if (isPostfix) {
            auto postfixed = parsePostfix(left);
            if (!postfixed.ok()) return postfixed;
            if (postfixed.get() == left) break;
            left = postfixed.get();
            continue;
        }

        // Standard binary operator
        auto loc = currentLoc();
        TokenKind op = k;
        advance();

        Prec nextPrec = isRightAssociative(op)
            ? static_cast<Prec>(static_cast<int8_t>(prec) - 1)
            : prec;

        auto right = parseExpr(nextPrec);
        if (!right.ok()) return right;

        // Special cases
        if (op == TokenKind::QuestionQuestion) {
            left = ctx_.make<NullCoalesceExpr>(loc, left, right.get());
        } else if (op == TokenKind::PipeArrow) {
            left = ctx_.make<PipeExpr>(loc, left, right.get());
        } else if (op == TokenKind::DotDot) {
            left = ctx_.make<RangeExpr>(loc, left, right.get(), /*inclusive=*/false);
        } else if (op == TokenKind::DotDotEq) {
            left = ctx_.make<RangeExpr>(loc, left, right.get(), /*inclusive=*/true);
        } else if (op == TokenKind::KW_as) {
            // x as Type
            auto t = parseType();
            if (!t.ok()) return ParseResult<ExprNode*>::error();
            left = ctx_.make<CastExpr>(loc, left, t.get());
        } else if (op == TokenKind::KW_is) {
            auto t = parseType();
            if (!t.ok()) return ParseResult<ExprNode*>::error();
            left = ctx_.make<TypeCheckExpr>(loc, left, t.get());
        } else {
            left = ctx_.make<BinaryExpr>(loc, op, left, right.get());
        }
    }
    return ParseResult<ExprNode*>(left);
}

// ── Postfix operators ─────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parsePostfix(ExprNode* base) {
    while (true) {
        TokenKind k = current().kind();

        // Explicit generic calls: f<int>(value) and Type<A, B>(value).
        // A '<' remains a comparison unless a matching '>' is immediately
        // followed by '('. The lexer intentionally does not disambiguate
        // generic angle brackets from comparison operators.
        if (k == TokenKind::Less &&
            (base->is(ASTNodeKind::IdentExpr) ||
             base->is(ASTNodeKind::MemberExpr))) {
            uint32_t depth = 0;
            uint32_t offset = 0;
            bool closed = false;
            for (;;) {
                TokenKind look = peek(offset).kind();
                if (look == TokenKind::Less) {
                    ++depth;
                } else if (look == TokenKind::Greater) {
                    if (depth == 0) break;
                    if (--depth == 0) { closed = true; break; }
                } else if (look == TokenKind::Eof ||
                           look == TokenKind::Semicolon ||
                           look == TokenKind::LBrace) {
                    break;
                }
                ++offset;
            }
            if (closed && peek(offset + 1).kind() == TokenKind::LBrace && !noStructLit_ &&
                base->is(ASTNodeKind::IdentExpr)) {
                // generic struct literal:  Pair<int, str> { first: 1, second: "x" }
                advance(); // '<'
                std::vector<TypeNode*> targs;
                while (!check(TokenKind::Greater) && !atEnd()) {
                    auto type = parseType();
                    if (!type.ok()) return ParseResult<ExprNode*>::error();
                    targs.push_back(type.get());
                    if (!match(TokenKind::Comma)) break;
                }
                if (!expectConsume(TokenKind::Greater, "expected '>' after type arguments"))
                    return ParseResult<ExprNode*>::error();
                auto lit = parseStructLiteral(base);
                if (!lit.ok()) return lit;
                if (lit.get()->is(ASTNodeKind::StructLitExpr)) lit.get()->as<StructLitExpr>()->typeArgs = targs;
                base = lit.get();
                continue;
            }
            if (closed && peek(offset + 1).kind() == TokenKind::LParen) {
                auto loc = currentLoc();
                advance(); // '<'
                auto* call = ctx_.make<CallExpr>(loc, base);
                while (!check(TokenKind::Greater) && !atEnd()) {
                    auto type = parseType();
                    if (!type.ok()) return ParseResult<ExprNode*>::error();
                    call->typeArgs.push_back(type.get());
                    if (!match(TokenKind::Comma)) break;
                }
                if (!expectConsume(TokenKind::Greater,
                                   "expected '>' after explicit generic arguments"))
                    return ParseResult<ExprNode*>::error();
                call->args = parseArgList();
                base = call;
                continue;
            }
        }

        // Function call: expr(args)
        if (k == TokenKind::LParen) {
            base = parseCallExpr(base).get();
            if (!base) return ParseResult<ExprNode*>::error();
            continue;
        }

        // Index: expr[index]
        if (k == TokenKind::LBracket) {
            base = parseIndexExpr(base).get();
            if (!base) return ParseResult<ExprNode*>::error();
            continue;
        }

        // Member access: expr.name
        if (k == TokenKind::Dot) {
            base = parseMemberExpr(base).get();
            if (!base) return ParseResult<ExprNode*>::error();
            continue;
        }

        // Safe call: expr?.name
        if (k == TokenKind::QuestionDot) {
            auto loc = currentLoc();
            advance();
            if (!check(TokenKind::Identifier)) {
                expectedError("member name after '?.'");
                return ParseResult<ExprNode*>::error();
            }
            std::string_view member = ctx_.intern(current().text());
            advance();
            auto* safe = ctx_.make<SafeCallExpr>(loc, base, member);
            // Parse args if followed by (
            if (check(TokenKind::LParen)) {
                safe->isCall = true;
                safe->args = parseArgList();
            }
            base = safe;
            continue;
        }

        // Null coalesce: expr ?? default
        if (k == TokenKind::QuestionQuestion) {
            auto loc = currentLoc();
            advance();
            auto right = parseExpr(Prec::NullCoal);
            if (!right.ok()) return right;
            base = ctx_.make<NullCoalesceExpr>(loc, base, right.get());
            continue;
        }

        // Postfix ++ / --
        if (k == TokenKind::PlusPlus || k == TokenKind::MinusMinus) {
            auto loc = currentLoc();
            advance();
            auto* u = ctx_.make<UnaryExpr>(loc, k, base);
            u->isPostfix = true;
            base = u;
            continue;
        }

        // Type cast: expr as Type
        if (k == TokenKind::KW_as) {
            auto loc = currentLoc();
            advance();
            // Check for safe cast as?
            bool safe = false;
            if (check(TokenKind::Question)) { safe = true; advance(); }
            auto t = parseType();
            if (!t.ok()) return ParseResult<ExprNode*>::error();
            if (safe)
                base = ctx_.make<SafeCastExpr>(loc, base, t.get());
            else
                base = ctx_.make<CastExpr>(loc, base, t.get());
            continue;
        }

        // Type check: expr is Type
        if (k == TokenKind::KW_is) {
            auto loc = currentLoc();
            advance();
            auto t = parseType();
            if (!t.ok()) return ParseResult<ExprNode*>::error();
            base = ctx_.make<TypeCheckExpr>(loc, base, t.get());
            continue;
        }

        // Error propagation: expr?
        if (k == TokenKind::Question) {
            if (isTernaryQuestion(current(), peek(1))) break; // handled by parseInfix
            auto loc = currentLoc();
            advance();
            base = ctx_.make<ErrorPropExpr>(loc, base);
            continue;
        }

        // Pipe: expr |> fn
        if (k == TokenKind::PipeArrow) {
            auto loc = currentLoc();
            advance();
            auto right = parseUnary();
            if (!right.ok()) return right;
            base = ctx_.make<PipeExpr>(loc, base, right.get());
            continue;
        }

        // `::` is a module-path separator only in import declarations.
        // Member access in expressions is always `.`.
        if (k == TokenKind::ColonColon) {
            diags_.report(DiagID::SEMA_ColonColonOutsideImport, currentLoc(),
                          "'::' is only valid in import/from module paths; use '.' for member access");
            return ParseResult<ExprNode*>::error();
        }

        break;
    }
    return ParseResult<ExprNode*>(base);
}

// ── Unary prefix ──────────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseUnary() {
    auto loc = currentLoc();
    TokenKind k = current().kind();
    if ((k == TokenKind::KW_move || k == TokenKind::KW_copy) &&
        (peek().kind() == TokenKind::Pipe || peek().kind() == TokenKind::PipePipe ||
         peek().kind() == TokenKind::KW_fn || peek().kind() == TokenKind::KW_async))
        return parseLambda();

    if (canStartUnary(k)) {
        advance();
        bool mutBorrow = false;
        if (k == TokenKind::Amp && check(TokenKind::Identifier) && current().text() == "mut") {
            TokenKind after = peek(1).kind();
            if (after == TokenKind::Identifier || after == TokenKind::KW_self ||
                after == TokenKind::LParen || after == TokenKind::Star ||
                after == TokenKind::LBracket) {
                advance();
                mutBorrow = true;
            }
        }
        auto operand = parseUnary();
        if (!operand.ok()) return operand;
        auto* u = ctx_.make<UnaryExpr>(loc, k, operand.get());
        u->isMutBorrow = mutBorrow;
        return ParseResult<ExprNode*>(u);
    }

    if (k == TokenKind::KW_return || k == TokenKind::KW_skip || k == TokenKind::KW_stop) {
        auto st = parseStmt();   // type 'never'; usable as the right side of ?? / in arms
        if (!st.ok()) return ParseResult<ExprNode*>::error();
        auto* blk = ctx_.make<BlockStmt>(loc);
        blk->stmts.push_back(st.get());
        return ParseResult<ExprNode*>(ctx_.make<BlockExpr>(loc, blk));
    }

    if (k == TokenKind::KW_await) {
        advance();
        auto inner = parseUnary();
        if (!inner.ok()) return inner;
        return ParseResult<ExprNode*>(ctx_.make<AwaitExpr>(loc, inner.get()));
    }

    if (k == TokenKind::KW_yield) {
        advance();
        const bool isFrom = match(TokenKind::Star);
        if (check(TokenKind::Semicolon) || check(TokenKind::RBrace) || atEnd())
            return ParseResult<ExprNode*>(ctx_.make<YieldExpr>(loc, nullptr, isFrom));
        auto value = parseUnary();
        if (!value.ok()) return value;
        return ParseResult<ExprNode*>(ctx_.make<YieldExpr>(loc, value.get(), isFrom));
    }

    // comptime expr
    if (k == TokenKind::KW_comptime) {
        advance();
        auto inner = parseUnary();
        if (!inner.ok()) return inner;
        return ParseResult<ExprNode*>(ctx_.make<ComptimeExpr>(loc, inner.get()));
    }

    // unsafe expr
    if (k == TokenKind::KW_unsafe) {
        advance();
        if (check(TokenKind::LBrace)) {
            auto block = parseBlock();
            if (!block.ok()) return ParseResult<ExprNode*>::error();
            auto* be = ctx_.make<BlockExpr>(loc, block.get());
            return ParseResult<ExprNode*>(ctx_.make<UnsafeExpr>(loc, be));
        }
        auto inner = parseUnary();
        if (!inner.ok()) return inner;
        return ParseResult<ExprNode*>(ctx_.make<UnsafeExpr>(loc, inner.get()));
    }

    auto primary = parsePrimary();
    if (!primary.ok()) return primary;
    return parsePostfix(primary.get());
}

// ── Primary expression ────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parsePrimary() {
    auto loc = currentLoc();
    TokenKind k = current().kind();

    if (k == TokenKind::Identifier && peek().kind() == TokenKind::LParen &&
        (current().text() == "sizeof" || current().text() == "alignof" || current().text() == "typeid")) {
        auto query = ctx_.intern(current().text());
        advance();
        advance(); // (
        auto ty = parseType();
        if (!ty.ok()) return ParseResult<ExprNode*>::error();
        if (!expectConsume(TokenKind::RParen, "expected ')' after type"))
            return ParseResult<ExprNode*>::error();
        return ParseResult<ExprNode*>(ctx_.make<TypeQueryExpr>(loc, query, ty.get()));
    }

    // Literals
    if (isLiteral(k)) return parseLiteral();

    // Identifiers
    if (k == TokenKind::Identifier) return parseIdentifierExpr();

    // self / super / Self / mod
    if (k == TokenKind::KW_self) {
        advance();
        return ParseResult<ExprNode*>(ctx_.make<SelfExpr>(loc));
    }
    if (k == TokenKind::KW_super) {
        advance();
        return ParseResult<ExprNode*>(ctx_.make<SuperExpr>(loc));
    }
    if (k == TokenKind::KW_Self) {
        advance();
        return ParseResult<ExprNode*>(ctx_.make<SelfTypeExpr>(loc));
    }
    if (k == TokenKind::KW_mod) {
        advance();
        if (!match(TokenKind::Dot)) {
            diags_.report(DiagID::SEMA_ColonColonOutsideImport, loc,
                          "'mod' must be followed by '.' for module scope access");
            return ParseResult<ExprNode*>::error();
        }
        if (!check(TokenKind::Identifier)) {
            expectedError("member name after 'mod.'");
            return ParseResult<ExprNode*>::error();
        }
        std::string_view name = ctx_.intern(current().text());
        advance();
        return ParseResult<ExprNode*>(ctx_.make<ModExpr>(loc, name));
    }

    // Grouped expr or tuple: (expr) or (a, b, c)
    if (k == TokenKind::LParen) return parseGroupedExprOrTuple();

    // List literal: [1, 2, 3]
    if (k == TokenKind::LBracket) return parseListLiteral();

    // Set literal: {} or {a, b, c}
    if (k == TokenKind::LBrace) {
        advance();
        auto* set = ctx_.make<SetExpr>(loc);
        while (!check(TokenKind::RBrace) && !atEnd()) {
            auto elem = parseExpr();
            if (!elem.ok()) return ParseResult<ExprNode*>::error();
            set->elements.push_back(elem.get());
            if (!match(TokenKind::Comma)) break;
        }
        if (!expectConsume(TokenKind::RBrace, "expected '}' to close set literal"))
            return ParseResult<ExprNode*>::error();
        return ParseResult<ExprNode*>(set);
    }

    // Lambda: |params| -> expr
    if (k == TokenKind::Pipe || k == TokenKind::PipePipe || k == TokenKind::KW_fn ||
        k == TokenKind::KW_copy || k == TokenKind::KW_move)
        return parseLambda();

    // if expression
    if (k == TokenKind::KW_if) { advance(); return parseIfExpr(); }

    // match expression
    if (k == TokenKind::KW_match) { advance(); return parseMatchExpr(); }

    // async fn lambda / async block
    if (k == TokenKind::Hash && peek().kind() == TokenKind::Identifier) {
        advance();
        auto name = current().text();
        const auto* v = ComptimeEnv::global().find(name);
        if (!v) {
            diags_.report(DiagID::PARSE_UnexpectedToken, loc,
                          "unknown compile-time variable '#" + std::string(name) + "'");
            advance();
            return ParseResult<ExprNode*>::error();
        }
        advance();
        if (std::holds_alternative<bool>(*v))
            return ParseResult<ExprNode*>(ctx_.make<BoolLitExpr>(loc, std::get<bool>(*v)));
        if (std::holds_alternative<int64_t>(*v))
            return ParseResult<ExprNode*>(ctx_.make<IntLitExpr>(
                loc, static_cast<uint64_t>(std::get<int64_t>(*v)), IntSuffix::None, 10));
        return ParseResult<ExprNode*>(ctx_.make<StringLitExpr>(loc, ctx_.intern(std::get<std::string>(*v))));
    }
    if (k == TokenKind::Dot && peek().kind() == TokenKind::Identifier) {
        advance();
        auto name = ctx_.intern(current().text());
        advance();
        return ParseResult<ExprNode*>(ctx_.make<ImplicitMemberExpr>(loc, name));
    }
    if (k == TokenKind::KW_try) {
        advance();
        auto stmt = parseTryCatchStmt();
        if (!stmt.ok()) return ParseResult<ExprNode*>::error();
        return ParseResult<ExprNode*>(ctx_.make<TryCatchExpr>(loc, stmt.get()));
    }
    if (k == TokenKind::KW_panic || k == TokenKind::KW_assert || k == TokenKind::KW_assertEq) {
        auto name = ctx_.intern(current().text());
        advance();
        return ParseResult<ExprNode*>(ctx_.make<IdentExpr>(loc, name));
    }
    if (k == TokenKind::KW_async && peek().kind() == TokenKind::Dot) {
        advance();
        return ParseResult<ExprNode*>(ctx_.make<IdentExpr>(loc, ctx_.intern("async")));
    }
    if (k == TokenKind::KW_async) {
        TokenKind next = peek().kind();
        if (next == TokenKind::Pipe || next == TokenKind::PipePipe ||
            next == TokenKind::KW_copy || next == TokenKind::KW_move)
            return parseLambda();
        advance();
        if (check(TokenKind::KW_fn)) return parseLambda();
        // async block expression
        auto block = parseBlock();
        if (!block.ok()) return ParseResult<ExprNode*>::error();
        auto* be = ctx_.make<BlockExpr>(loc, block.get());
        // Wrap in ComptimeExpr as placeholder — sema will handle async context
        return ParseResult<ExprNode*>(be);
    }

    expectedError("expression");
    advance(); // skip bad token
    return ParseResult<ExprNode*>::error();
}

// ── Literal ───────────────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseLiteral() {
    auto loc = currentLoc();
    TokenKind k = current().kind();
    auto text = current().text();

    if (k == TokenKind::IntLiteral) {
        uint64_t value = 0;
        uint8_t base = current().intBase();
        // Parse integer value from text (strip underscores and prefix)
        std::string clean;
        size_t start = 0;
        if (text.size() > 2 && text[0] == '0' &&
            (text[1] == 'x' || text[1] == 'X' ||
             text[1] == 'b' || text[1] == 'B' ||
             text[1] == 'o' || text[1] == 'O')) {
            start = 2;
        }
        for (size_t i = start; i < text.size(); i++) {
            char c = text[i];
            if (c == '_') continue;
            // Stop at suffix characters
            if (c == 'u' || c == 'i' || c == 'L' ||
                c == 's' || c == 'm' || c == 'n') break;
            clean += c;
        }
        try { value = std::stoull(clean, nullptr, base); }
        catch (...) { value = UINT64_MAX; }
        auto suf = current().intSuffix();
        auto* lit = ctx_.make<IntLitExpr>(loc, value, suf, base, ctx_.intern(clean));
        advance();
        return ParseResult<ExprNode*>(lit);
    }

    if (k == TokenKind::FloatLiteral) {
        double value = 0.0;
        std::string clean;
        for (char c : text) {
            if (c == '_') continue;
            if (c == 'f') break;
            clean += c;
        }
        try { value = std::stod(clean); } catch (...) {}
        auto suf = current().floatSuffix();
        auto* lit = ctx_.make<FloatLitExpr>(loc, value, suf);
        advance();
        return ParseResult<ExprNode*>(lit);
    }

    if (k == TokenKind::StringLiteral || k == TokenKind::RawString) {
        // Strip quotes from text
        std::string_view raw = text;
        std::string_view val = raw;
        if (raw.size() >= 2 && raw.front() == '"') {
            val = raw.substr(1, raw.size() - 2);
        }
        auto* lit = ctx_.make<StringLitExpr>(loc, ctx_.intern(val));
        lit->raw = ctx_.intern(raw);
        advance();
        return ParseResult<ExprNode*>(lit);
    }

    if (k == TokenKind::FmtString) {
        Token tok = advance();
        return parseFmtString(tok);
    }

    if (k == TokenKind::MultilineStr) {
        std::string_view raw = text;
        std::string_view val = (raw.size() >= 2) ? raw.substr(1, raw.size()-2) : raw;
        auto* lit = ctx_.make<MultilineStrExpr>(loc, ctx_.intern(val));
        advance();
        return ParseResult<ExprNode*>(lit);
    }

    if (k == TokenKind::CharLiteral) {
        // Convert char literal to codepoint
        uint32_t cp = 0;
        if (text.size() >= 3) cp = static_cast<uint8_t>(text[1]);
        auto* lit = ctx_.make<CharLitExpr>(loc, cp);
        advance();
        return ParseResult<ExprNode*>(lit);
    }

    if (k == TokenKind::BoolTrue) {
        advance();
        return ParseResult<ExprNode*>(ctx_.make<BoolLitExpr>(loc, true));
    }
    if (k == TokenKind::BoolFalse) {
        advance();
        return ParseResult<ExprNode*>(ctx_.make<BoolLitExpr>(loc, false));
    }
    if (k == TokenKind::Null) {
        advance();
        return ParseResult<ExprNode*>(ctx_.make<NullLitExpr>(loc));
    }

    expectedError("literal");
    return ParseResult<ExprNode*>::error();
}

// ── Identifier / path / struct literal ────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseIdentifierExpr() {
    auto loc = currentLoc();
    std::string_view name = ctx_.intern(current().text());
    advance();

    // Module paths are parsed by import declarations, never as expressions.
    if (check(TokenKind::ColonColon)) {
        diags_.report(DiagID::SEMA_ColonColonOutsideImport, currentLoc(),
                      "'::' is only valid in import/from module paths; use '.' for member access");
        return ParseResult<ExprNode*>::error();
    }

    auto* id = ctx_.make<IdentExpr>(loc, name);

    // Struct literal: TypeName { field: val, ... }
    // Look-ahead: if followed by '{' with field-like content
    if (check(TokenKind::LBrace)) {
        // Heuristic: if next after '{' is identifier followed by ':' or '...', it's a struct lit
        // We use a simple check: try to parse struct literal
        return parseStructLiteral(id);
    }

    // Generic instantiation: Box<T>(args)
    if (check(TokenKind::Less) && peek(2).kind() == TokenKind::Greater) {
        // Could be generic type args — parse tentatively
        // For now return identifier; postfix handles the call
    }

    return ParseResult<ExprNode*>(id);
}

// ── Grouped expr / tuple ──────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseGroupedExprOrTuple() {
    FlagScope liftStructLit(noStructLit_, false);
    auto loc = currentLoc();
    expectConsume(TokenKind::LParen);

    // Empty tuple: ()
    if (check(TokenKind::RParen)) {
        advance();
        auto* t = ctx_.make<TupleExpr>(loc);
        return ParseResult<ExprNode*>(t);
    }

    auto first = parseExpr();
    if (!first.ok()) return first;

    // Single grouped: (expr)
    if (match(TokenKind::RParen))
        return first;

    // Tuple: (a, b, c)
    auto* tuple = ctx_.make<TupleExpr>(loc);
    tuple->elements.push_back(first.get());

    while (match(TokenKind::Comma)) {
        if (check(TokenKind::RParen)) break;
        auto elem = parseExpr();
        if (elem.ok()) tuple->elements.push_back(elem.get());
    }
    expectConsume(TokenKind::RParen);
    return ParseResult<ExprNode*>(tuple);
}

// ── List literal ──────────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseListLiteral() {
    FlagScope liftStructLit(noStructLit_, false);
    auto loc = currentLoc();
    expectConsume(TokenKind::LBracket);

    auto* list = ctx_.make<ListExpr>(loc);

    // Empty map literal: [:]
    if (check(TokenKind::Colon) && peek().kind() == TokenKind::RBracket) {
        advance();
        advance();
        return ParseResult<ExprNode*>(ctx_.make<MapExpr>(loc));
    }

    while (!check(TokenKind::RBracket) && !atEnd()) {
        // Spread: ...expr
        if (match(TokenKind::DotDotDot)) {
            auto elem = parseExpr();
            if (elem.ok()) list->elements.push_back(elem.get()); // sema handles spread
            if (!match(TokenKind::Comma)) break;
            continue;
        }
        auto elem = parseExpr();
        if (!elem.ok()) break;

        // Map literal: [k: v, ...]  — if we see ':' after first elem, convert to map
        if (check(TokenKind::Colon)) {
            advance();
            auto val = parseExpr();
            auto* map = ctx_.make<MapExpr>(loc);
            MapEntry entry;
            entry.key = elem.get();
            entry.value = val.ok() ? val.get() : nullptr;
            entry.loc = loc;
            map->entries.push_back(entry);

            while (match(TokenKind::Comma)) {
                if (check(TokenKind::RBracket)) break;
                auto k = parseExpr();
                expectConsume(TokenKind::Colon);
                auto v = parseExpr();
                MapEntry e2;
                e2.key = k.ok() ? k.get() : nullptr;
                e2.value = v.ok() ? v.get() : nullptr;
                e2.loc = currentLoc();
                map->entries.push_back(e2);
            }
            expectConsume(TokenKind::RBracket);
            return ParseResult<ExprNode*>(map);
        }

        list->elements.push_back(elem.get());
        if (!match(TokenKind::Comma)) break;
    }

    expectConsume(TokenKind::RBracket);
    return ParseResult<ExprNode*>(list);
}

// ── Lambda ────────────────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseLambda() {
    auto loc = currentLoc();
    auto* lambda = ctx_.make<LambdaExpr>(loc);

    // Capture mode: copy | or move |
    if (check(TokenKind::KW_copy)) { lambda->isCopyCapture = true; advance(); }
    if (check(TokenKind::KW_move)) { lambda->isMoveCapture = true; advance(); }
    if (check(TokenKind::KW_async)) { lambda->isAsync = true; advance(); }

    // Anonymous function expression: fn(params) -> T { body }   /   fn*() -> T { body }
    if (check(TokenKind::KW_fn)) {
        advance();
        lambda->isGenerator = match(TokenKind::Star);
        for (auto& pp : parseParamList()) {
            LambdaExpr::LambdaParam p;
            p.loc  = pp.loc;
            p.name = ctx_.intern(pp.name);
            p.type = pp.type;
            lambda->params.push_back(p);
        }
        lambda->returnType = parseReturnType();
        auto block = parseBlock();
        if (!block.ok()) return ParseResult<ExprNode*>::error();
        lambda->bodyBlock = block.get();
        return ParseResult<ExprNode*>(lambda);
    }

    if (!match(TokenKind::PipePipe)) {
        // Expect '|' to open params
        if (!expectConsume(TokenKind::Pipe, "expected '|' to open lambda parameters"))
            return ParseResult<ExprNode*>::error();

        // Parse parameters until closing '|'
        while (!check(TokenKind::Pipe) && !atEnd()) {
            LambdaExpr::LambdaParam p;
            p.loc = currentLoc();
            if (check(TokenKind::LParen)) {
                // parsePatternAtom: a top-level '|' would otherwise read as an or-pattern
                auto pat = parsePatternAtom();
                if (!pat.ok()) return ParseResult<ExprNode*>::error();
                p.pattern = pat.get();
            } else if (check(TokenKind::Identifier)) {
                p.name = ctx_.intern(current().text());
                advance();
            } else {
                break;
            }
            if (match(TokenKind::Colon)) {
                auto t = parseType();
                if (t.ok()) p.type = t.get();
            }
            lambda->params.push_back(p);
            if (!match(TokenKind::Comma)) break;
        }

        if (!expectConsume(TokenKind::Pipe, "expected '|' to close lambda parameters"))
            return ParseResult<ExprNode*>::error();
    }

    if (!expectConsume(TokenKind::Arrow, "expected '->' before lambda body"))
        return ParseResult<ExprNode*>::error();

    if (check(TokenKind::LBrace)) {
        auto block = parseBlock();
        if (!block.ok()) return ParseResult<ExprNode*>::error();
        lambda->bodyBlock = block.get();
    } else {
        auto expr = parseExpr();
        if (!expr.ok()) return ParseResult<ExprNode*>::error();
        lambda->bodyExpr = expr.get();
    }

    return ParseResult<ExprNode*>(lambda);
}

// ── If expression ─────────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseIfExpr() {
    auto loc = currentLoc();
    auto* expr = ctx_.make<IfExpr>(loc);

    if (check(TokenKind::KW_let)) {
        advance();
        auto pat = parsePattern();
        if (pat.ok()) expr->ifLetPattern = pat.get();
        expectConsume(TokenKind::Assign);
    }

    auto cond = parseHeaderExpr();
    if (!cond.ok()) return ParseResult<ExprNode*>::error();
    expr->condition = cond.get();

    auto thenBlock = parseBlock();
    if (!thenBlock.ok()) return ParseResult<ExprNode*>::error();
    expr->thenBranch = ctx_.make<BlockExpr>(loc, thenBlock.get());

    if (match(TokenKind::KW_else)) {
        if (check(TokenKind::KW_if)) {
            advance();
            auto elseIfExpr = parseIfExpr();
            if (elseIfExpr.ok()) expr->elseBranch = elseIfExpr.get();
        } else {
            auto elseBlock = parseBlock();
            if (elseBlock.ok())
                expr->elseBranch = ctx_.make<BlockExpr>(loc, elseBlock.get());
        }
    }

    return ParseResult<ExprNode*>(expr);
}

// ── Match expression ──────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseMatchExpr() {
    auto loc = currentLoc();
    auto subject = parseExpr();
    if (!subject.ok()) return subject;

    auto* me = ctx_.make<MatchExpr>(loc, subject.get());

    if (!expectConsume(TokenKind::LBrace, "expected '{' to open match body"))
        return ParseResult<ExprNode*>::error();

    me->arms = parseMatchArms();
    expectConsume(TokenKind::RBrace);
    return ParseResult<ExprNode*>(me);
}

std::vector<MatchArm*> Parser::parseMatchArms() {
    std::vector<MatchArm*> arms;
    while (!check(TokenKind::RBrace) && !atEnd()) {
        auto arm = parseMatchArm();
        if (arm.ok()) arms.push_back(arm.get());
        else synchronize({TokenKind::RBrace, TokenKind::Comma});
        match(TokenKind::Comma);
    }
    return arms;
}

ParseResult<MatchArm*> Parser::parseMatchArm() {
    auto loc = currentLoc();
    auto* arm = ctx_.make<MatchArm>(loc);

    arm->pattern = parseOrPattern().get();

    // Guard: if condition
    if (match(TokenKind::KW_if)) {
        auto guard = parseExpr();
        if (guard.ok()) arm->guard = guard.get();
    }

    if (!expectConsume(TokenKind::FatArrow, "expected '=>' in match arm"))
        return ParseResult<MatchArm*>::error();

    if (check(TokenKind::LBrace)) {
        auto block = parseBlock();
        if (block.ok()) arm->bodyBlock = block.get();
    } else {
        auto expr = parseExpr();
        if (expr.ok()) arm->bodyExpr = expr.get();
    }

    return ParseResult<MatchArm*>(arm);
}

// ── Call / Index / Member / Path ──────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseCallExpr(ExprNode* callee) {
    auto loc = currentLoc();
    auto* call = ctx_.make<CallExpr>(loc, callee);
    call->args = parseArgList();
    return ParseResult<ExprNode*>(call);
}

std::vector<CallArg> Parser::parseArgList() {
    FlagScope liftStructLit(noStructLit_, false);
    std::vector<CallArg> args;
    expectConsume(TokenKind::LParen);

    while (!check(TokenKind::RParen) && !atEnd()) {
        CallArg arg;
        arg.loc      = currentLoc();
        arg.isSpread = false;

        // Named arg: name: expr
        if (check(TokenKind::Identifier) && peek(1).kind() == TokenKind::Colon) {
            arg.name = ctx_.intern(current().text());
            advance(); advance(); // consume name + ':'
        }

        // Spread: ...expr
        if (match(TokenKind::DotDotDot)) arg.isSpread = true;

        auto expr = parseExpr();
        if (expr.ok()) arg.value = expr.get();

        args.push_back(arg);
        if (!match(TokenKind::Comma)) break;
    }

    expectConsume(TokenKind::RParen);
    return args;
}

ParseResult<ExprNode*> Parser::parseIndexExpr(ExprNode* base) {
    FlagScope liftStructLit(noStructLit_, false);
    auto loc = currentLoc();
    expectConsume(TokenKind::LBracket);
    auto idx = parseExpr();
    if (!idx.ok()) return idx;
    ExprNode* index = idx.get();
    if (check(TokenKind::Comma)) {           // m[i, j]  ==  m[(i, j)]
        auto* tup = ctx_.make<TupleExpr>(loc);
        tup->elements.push_back(index);
        while (match(TokenKind::Comma)) {
            auto next = parseExpr();
            if (!next.ok()) return next;
            tup->elements.push_back(next.get());
        }
        index = tup;
    }
    expectConsume(TokenKind::RBracket);
    return ParseResult<ExprNode*>(ctx_.make<IndexExpr>(loc, base, index));
}

ParseResult<ExprNode*> Parser::parseMemberExpr(ExprNode* base) {
    auto loc = currentLoc();
    expectConsume(TokenKind::Dot);

    // Tuple field access: pair.0  (and pair.0.1, which the lexer reads as one float '0.1')
    if (check(TokenKind::IntLiteral) || check(TokenKind::FloatLiteral)) {
        std::string_view text = current().text();
        bool ok = !text.empty();
        for (char c : text) if (!(c >= '0' && c <= '9') && c != '.') ok = false;
        if (ok && text.front() != '.' && text.back() != '.') {
            advance();
            ExprNode* cur = base;
            size_t start = 0;
            while (start <= text.size()) {
                size_t dot = text.find('.', start);
                std::string_view part = text.substr(start, dot == std::string_view::npos ? dot : dot - start);
                cur = ctx_.make<MemberExpr>(loc, cur, ctx_.intern(part));
                if (dot == std::string_view::npos) break;
                start = dot + 1;
            }
            return ParseResult<ExprNode*>(cur);
        }
    }

    if (!check(TokenKind::Identifier) && !isKeyword(current().kind())) {
        expectedError("member name");
        return ParseResult<ExprNode*>(base);
    }

    std::string_view member = ctx_.intern(current().text());
    advance();
    return ParseResult<ExprNode*>(ctx_.make<MemberExpr>(loc, base, member));
}

ParseResult<ExprNode*> Parser::parseModulePathExpr(ExprNode* base) {
    // base is already an IdentExpr; convert to ModulePathExpr
    auto loc = base->location();
    auto* mpe = ctx_.make<ModulePathExpr>(loc);

    if (base->is(ASTNodeKind::IdentExpr)) {
        mpe->segments.push_back(base->as<IdentExpr>()->name);
    }

    while (match(TokenKind::ColonColon)) {
        if (!check(TokenKind::Identifier)) {
            expectedError("identifier after '::'");
            break;
        }
        mpe->segments.push_back(ctx_.intern(current().text()));
        advance();
    }

    return ParseResult<ExprNode*>(mpe);
}

// ── Struct literal ────────────────────────────────────────────────────────────

ParseResult<ExprNode*> Parser::parseStructLiteral(ExprNode* typeName) {
    auto loc = currentLoc();

    // Look-ahead: is this really a struct literal or a block?
    // Heuristic: if first token after '{' is identifier + ':' or '...', it's struct lit
    // Otherwise treat as block
    auto lookahead1 = peek(1).kind();
    auto lookahead2 = peek(2).kind();

    if (noStructLit_) return ParseResult<ExprNode*>(typeName);

    bool isStructLit = false;
    if (lookahead1 == TokenKind::DotDotDot) isStructLit = true;
    if (lookahead1 == TokenKind::Identifier && lookahead2 == TokenKind::Colon) isStructLit = true;
    if (lookahead1 == TokenKind::RBrace) isStructLit = true; // empty struct lit

    if (!isStructLit) return ParseResult<ExprNode*>(typeName);

    auto* lit = ctx_.make<StructLitExpr>(loc);
    lit->typeName = typeName;

    expectConsume(TokenKind::LBrace);

    while (!check(TokenKind::RBrace) && !atEnd()) {
        // Spread: ...other
        if (match(TokenKind::DotDotDot)) {
            auto spread = parseExpr();
            if (spread.ok()) lit->spreadFrom = spread.get();
            if (!match(TokenKind::Comma)) break;
            continue;
        }

        // field: value
        if (!check(TokenKind::Identifier)) break;

        StructLitField field;
        field.loc  = currentLoc();
        field.name = ctx_.intern(current().text());
        advance();

        if (match(TokenKind::Colon)) {
            auto val = parseExpr();
            if (val.ok()) field.value = val.get();
        } else {
            // Shorthand: { x, y } = { x: x, y: y }
            field.value = ctx_.make<IdentExpr>(field.loc, field.name);
        }

        lit->fields.push_back(field);
        if (!match(TokenKind::Comma)) break;
    }

    expectConsume(TokenKind::RBrace);
    return ParseResult<ExprNode*>(lit);
}

// ── Format string ─────────────────────────────────────────────────────────────

// Decodes the escape sequences of a string-literal fragment.
static std::string unescapeFragment(std::string_view in) {
    std::string out;
    for (size_t i = 0; i < in.size(); ++i) {
        char c = in[i];
        if (c != '\\' || i + 1 >= in.size()) { out += c; continue; }
        char n = in[++i];
        switch (n) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case '0': out += '\0'; break;
        case 'a': out += '\a'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'v': out += '\v'; break;
        case 'x':
            if (i + 2 < in.size() + 0 && std::isxdigit((unsigned char)in[i+1]) && std::isxdigit((unsigned char)in[i+2])) {
                out += (char)std::stoi(std::string(in.substr(i + 1, 2)), nullptr, 16);
                i += 2;
            }
            break;
        case 'u':
            if (i + 1 < in.size() && in[i+1] == '{') {
                size_t close = in.find('}', i);
                if (close != std::string_view::npos) {
                    uint32_t cp = (uint32_t)std::stoul(std::string(in.substr(i + 2, close - i - 2)), nullptr, 16);
                    if (cp < 0x80) out += (char)cp;
                    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
                    else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
                    else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
                    i = close;
                }
            }
            break;
        default: out += n; break;   // \\ \" \' \{ \}
        }
    }
    return out;
}

// Splits "expr:spec" at the last ':' that is not nested in brackets/strings and not part of '::'.
static void splitFormatSpec(std::string_view s, std::string_view& expr, std::string_view& spec) {
    int depth = 0;
    char quote = 0;
    size_t colon = std::string_view::npos;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (quote) { if (c == '\\') ++i; else if (c == quote) quote = 0; continue; }
        if (c == '"' || c == '\'') { quote = c; continue; }
        if (c == '(' || c == '[' || c == '{') ++depth;
        else if (c == ')' || c == ']' || c == '}') --depth;
        else if (c == ':' && depth == 0) {
            if (i + 1 < s.size() && s[i+1] == ':') { ++i; continue; }
            colon = i;
        }
    }
    if (colon == std::string_view::npos) { expr = s; spec = {}; return; }
    expr = s.substr(0, colon);
    spec = s.substr(colon + 1);
}

ParseResult<FmtStringExpr*> Parser::parseFmtString(Token fmtTok) {
    auto loc = fmtTok.location();
    auto* fse = ctx_.make<FmtStringExpr>(loc);
    fse->raw = ctx_.intern(fmtTok.text());

    std::string_view src = fmtTok.text();
    if (src.size() < 3) return ParseResult<FmtStringExpr*>(fse);

    const size_t start = 2;               // f"
    const size_t end   = src.size() - 1;  // closing "

    std::string textBuf;
    auto flushText = [&]() {
        if (textBuf.empty()) return;
        FmtSegment seg;
        seg.kind = FmtSegment::Kind::Text;
        seg.text = ctx_.intern(unescapeFragment(textBuf));
        fse->segments.push_back(seg);
        textBuf.clear();
    };

    size_t i = start;
    while (i < end) {
        if (src[i] == '\\' && i + 1 < end) { textBuf += src[i]; textBuf += src[i+1]; i += 2; continue; }
        if (src[i] == '{' && i + 1 < end && src[i+1] == '{') { textBuf += '{'; i += 2; continue; }
        if (src[i] == '}' && i + 1 < end && src[i+1] == '}') { textBuf += '}'; i += 2; continue; }
        if (src[i] != '{') { textBuf += src[i]; ++i; continue; }

        flushText();
        // find the matching '}' (interpolations may contain braces and strings)
        size_t j = i + 1;
        int depth = 1;
        char quote = 0;
        while (j < end && depth > 0) {
            char c = src[j];
            if (quote) { if (c == '\\') ++j; else if (c == quote) quote = 0; }
            else if (c == '"' || c == '\'') quote = c;
            else if (c == '{') ++depth;
            else if (c == '}') --depth;
            ++j;
        }
        if (depth != 0) {
            diags_.report(DiagID::PARSE_UnexpectedToken, loc, "unterminated '{' in formatted string");
            return ParseResult<FmtStringExpr*>::error();
        }
        std::string_view inner = src.substr(i + 1, j - i - 2);
        std::string_view exprSrc, spec;
        splitFormatSpec(inner, exprSrc, spec);

        // Parse the interpolation with a nested lexer + parser sharing this AST context.
        auto buf = MemoryBuffer::fromString(std::string(exprSrc), "<interpolation>");
        FileID fid = srcMgr_.addBuffer(std::move(buf), "<interpolation>");
        const MemoryBuffer* mb = srcMgr_.getBuffer(fid);
        Lexer lexer(*mb, fid, srcMgr_, diags_);
        std::vector<Token> subTokens = lexer.lexAll();
        {
            // Re-base the nested tokens onto the real source position of the interpolation so
            // diagnostics point at the f-string, not at a synthetic buffer.
            const size_t offset = static_cast<size_t>(exprSrc.data() - src.data());
            uint32_t line = loc.line();
            uint32_t col = loc.col() + static_cast<uint32_t>(offset);
            size_t lastNl = std::string_view::npos;
            for (size_t k = 0; k < offset; ++k)
                if (src[k] == '\n') { ++line; lastNl = k; }
            if (lastNl != std::string_view::npos) col = static_cast<uint32_t>(offset - lastNl);
            for (auto& tk : subTokens) {
                SourceLocation tl = tk.location();
                const uint32_t tline = line + (tl.line() - 1);
                const uint32_t tcol = tl.line() == 1 ? col + (tl.col() - 1) : tl.col();
                tk.setLocation(SourceLocation(loc.fileID(), tline, tcol));
            }
        }
        Parser sub(std::move(subTokens), ctx_, srcMgr_, diags_);
        auto e = sub.parseExpr();
        if (!e.ok() || !sub.check(TokenKind::Eof)) {
            if (e.ok()) diags_.report(DiagID::PARSE_UnexpectedToken, loc, "unexpected tokens in '{...}' of formatted string");
            return ParseResult<FmtStringExpr*>::error();
        }

        FmtSegment seg;
        seg.kind    = FmtSegment::Kind::Expr;
        seg.fmtSpec = ctx_.intern(spec);
        seg.expr    = e.get();
        fse->segments.push_back(seg);
        i = j;
    }
    flushText();
    return ParseResult<FmtStringExpr*>(fse);
}

} // namespace vex

#include "../Parser.h"

namespace Aura {

// ============================================================
// 表达式解析（递归下降 + 优先级递进）
// ============================================================

std::unique_ptr<ASTNode> Parser::parseExpr() {
    return parseAssignment();
}

std::unique_ptr<ASTNode> Parser::parseAssignment() {
    auto left = parseConditional();

    if (!left) return nullptr;

    if (match(TokType::Assign)) {
        auto assign = std::make_unique<AssignExpr>();
        setNodePos(assign.get(), peek());
        assign->target = std::move(left);
        assign->value = parseAssignment();
        if (!assign->value) return nullptr;
        return assign;
    }

    // 复合赋值脱糖：x += expr ≡ x = x + expr
    // target 允许 Identifier / obj.f（MemberAccessExpr）/ a[i]（IndexExpr），其他报错
    const char* compoundOp = nullptr;
    if (match(TokType::PlusEq))          compoundOp = "+";
    else if (match(TokType::MinusEq))    compoundOp = "-";
    else if (match(TokType::StarEq))     compoundOp = "*";
    else if (match(TokType::SlashEq))    compoundOp = "/";
    else if (match(TokType::PercentEq))  compoundOp = "%";
    if (compoundOp) {
        auto isCompoundTarget = [](const ASTNode* n) {
            return dynamic_cast<const Identifier*>(n)
                || dynamic_cast<const MemberAccessExpr*>(n)
                || dynamic_cast<const IndexExpr*>(n);
        };
        if (!isCompoundTarget(left.get())) {
            error("compound assignment target must be an identifier, member access, or index");
            return nullptr;
        }
        auto bin = std::make_unique<BinaryExpr>();
        bin->op = compoundOp;
        bin->left = left->clone();                    // 复用 target 副本作左操作数
        bin->right = parseAssignment();               // 右结合：x -= a + b ≡ x = x - (a + b)
        auto assign = std::make_unique<AssignExpr>();
        setNodePos(assign.get(), peek());
        assign->target = std::move(left);
        assign->value = std::move(bin);
        return assign;
    }

    return left;
}

std::unique_ptr<ASTNode> Parser::parseConditional() {
    auto cond = parsePipe();
    if (!cond) return nullptr;
    if (!match(TokType::Question)) return cond;

    auto thenBranch = parseExpr();      // then 是完整表达式（含赋值），':' 处自然停止
    consume(TokType::Colon, "expected ':' in conditional expression");
    auto elseBranch = parseConditional();   // 右结合
    if (!elseBranch) return nullptr;

    auto n = std::make_unique<ConditionalExpr>();
    setNodePos(n.get(), peek());
    n->cond       = std::move(cond);
    n->thenBranch = std::move(thenBranch);
    n->elseBranch = std::move(elseBranch);
    return n;
}

std::unique_ptr<ASTNode> Parser::parsePipe() {
    // 批 B（B4，2026-12-14）裁定 (b)：`|>` **语法已解析、语义未实现** ——
    //   Parser 保留本函数（`PipeExpr` 节点仍产出，供 Sema 给出明确诊断）；
    //   Sema 的 `inferPipe` 对 `PipeExpr` 直接报 `'|>' is not supported yet`。
    //   不要在这里删语法：删掉会退化成解析错误、丢失清晰文案。
    auto left = parseOr();

    if (!left) return nullptr;

    while (match(TokType::Pipe)) {
        auto pipe = std::make_unique<PipeExpr>();
        setNodePos(pipe.get(), peek());
        pipe->left = std::move(left);
        pipe->right = parseOr();
        if (!pipe->right) return nullptr;
        left = std::move(pipe);
    }

    return left;
}

std::unique_ptr<ASTNode> Parser::parseBinaryLevel(ParseFn next, const TokType* ops, size_t opCount) {
    auto left = (this->*next)();

    // 与原各二元层一致：子解析失败（parsePrimary 遇 Error token 返回 nullptr）
    // 时立即中止，防止生成带 null 子节点的 BinaryExpr 流入 Sema 空指针崩溃
    if (!left) return nullptr;

    bool found;
    do {
        found = false;
        for (size_t i = 0; i < opCount; ++i) {
            if (check(ops[i])) {
                auto opTok = advance();
                auto right = (this->*next)();
                if (!right) return nullptr;
                auto bin = std::make_unique<BinaryExpr>();
                setNodePos(bin.get(), opTok);
                bin->op = opTok.lexeme;
                bin->left = std::move(left);
                bin->right = std::move(right);
                left = std::move(bin);
                found = true;
                break;
            }
        }
    } while (found);
    return left;
}

std::unique_ptr<ASTNode> Parser::parseOr() {
    static constexpr TokType ops[] = {TokType::Or};
    return parseBinaryLevel(&Parser::parseAnd, ops, 1);
}

std::unique_ptr<ASTNode> Parser::parseAnd() {
    static constexpr TokType ops[] = {TokType::And};
    return parseBinaryLevel(&Parser::parseEquality, ops, 1);
}

std::unique_ptr<ASTNode> Parser::parseEquality() {
    // bug-121：`===` 与 `==` / `!=` 同级（op 串由 token lexeme 给出，即 "==="）
    static constexpr TokType ops[] = {TokType::EqEq, TokType::StrictEq, TokType::NotEq};
    return parseBinaryLevel(&Parser::parseComparison, ops, 3);
}

std::unique_ptr<ASTNode> Parser::parseComparison() {
    static constexpr TokType ops[] = {TokType::Less, TokType::LessEq,
                                  TokType::Greater, TokType::GreaterEq};
    return parseBinaryLevel(&Parser::parseAddSub, ops, 4);
}

std::unique_ptr<ASTNode> Parser::parseAddSub() {
    static constexpr TokType ops[] = {TokType::Plus, TokType::Minus};
    return parseBinaryLevel(&Parser::parseMulDiv, ops, 2);
}

std::unique_ptr<ASTNode> Parser::parseMulDiv() {
    static constexpr TokType ops[] = {TokType::Star, TokType::Slash, TokType::Percent};
    return parseBinaryLevel(&Parser::parseUnary, ops, 3);
}

std::unique_ptr<ASTNode> Parser::parseUnary() {
    if (match(TokType::Minus)) {
        auto un = std::make_unique<UnaryExpr>();
        setNodePos(un.get(), peek());
        un->op = "-";
        un->operand = parseUnary();
        return un;
    }

    if (match(TokType::Not)) {
        auto un = std::make_unique<UnaryExpr>();
        setNodePos(un.get(), peek());
        un->op = "not";
        un->operand = parseUnary();
        return un;
    }

    // expr !  (错误传播)
    auto expr = parseCall();

    if (match(TokType::Bang)) {
        auto ep = std::make_unique<ErrorPropagationExpr>();
        setNodePos(ep.get(), peek());
        ep->expr = std::move(expr);
        return ep;
    }

    return expr;
}

std::unique_ptr<ASTNode> Parser::parseCall() {
    auto expr = parsePrimary();

    // 解析调用实参（N2：普通调用 / B<int>(...) 显式类型实参调用共用）
    auto parseCallArgs = [this](CallExpr* c) {
        advance(); // (
        if (!check(TokType::RParen)) {
            do {
                // 尽力模式防御：`f(match 5)` 等实参 parseExpr 失败返回 null →
                // 跳过 null 实参（Parser 已报语法错误），避免 null 实参流入 Sema
                // inferCall/checkCallArgs 空指针崩溃（⑬ CallExpr 空实参）
                if (auto a = parseExpr()) c->args.push_back(std::move(a));
            } while (match(TokType::Comma));
        }
        consume(TokType::RParen, "expected ')' after arguments");
    };

    // bug-51：record 字面量体 `{ field = val, ... }` 解析——具名 record（LBrace 分支）
    // 与显式类型实参形态（`Box<int> { ... }` 新分支）共用，从既有 LBrace 分支内联循环
    // 抽出（行为不变去重）。调用方已确认 peek() 是 '{'。
    auto parseRecordLiteralBody = [this](RecordExpr* rec) {
        advance(); // {
        if (!check(TokType::RBrace)) {
            do {
                RecordField f;
                auto& nameTok = consume(TokType::Identifier, "expected field name");
                f.name = nameTok.lexeme;
                consume(TokType::Assign, "expected '=' in record field");
                f.value = parseExpr();
                rec->fields.push_back(std::move(f));
            } while (match(TokType::Comma));
        }
        consume(TokType::RBrace, "expected '}' after record literal");
    };

    while (true) {
        if (check(TokType::LParen)) {
            auto call = std::make_unique<CallExpr>();
            setNodePos(call.get(), peek());
            call->callee = std::move(expr);
            parseCallArgs(call.get());
            expr = std::move(call);
        } else if (dynamic_cast<Identifier*>(expr.get()) && check(TokType::Less)
                   && lookaheadTypeArgsBeforeCall()) {
            // N2：调用点显式类型实参 `B<int>(...)` / `M<int, string>(...)` ——仅当 < 后
            // 确为类型列表、以 > 收尾且紧跟 '(' 时才按显式类型实参解析（lookahead 已与
            // 比较运算消歧）；否则 < 留给 parseComparison 当比较运算。解析完 typeArgs
            // 后继续循环，下一迭代 LParen 分支接管实参并挂上 typeArgs。
            auto call = std::make_unique<CallExpr>();
            setNodePos(call.get(), peek());
            call->callee = std::move(expr);

            advance(); // <
            do {
                call->typeArgs.push_back(parseType());
            } while (match(TokType::Comma));
            consume(TokType::Greater, "expected '>' after type arguments");
            // lookahead 已确认 '>' 后紧跟 '(' → 实参解析与普通调用共用
            parseCallArgs(call.get());
            expr = std::move(call);
        } else if (dynamic_cast<Identifier*>(expr.get()) && check(TokType::Less)
                   && lookaheadTypeArgsBeforeRecord()) {
            // bug-51：`Box<int> { value = 7 }`——`>` 后跟 `{` 的 record 字面量形态
            //（N2 的 lookaheadTypeArgsBeforeCall 只认 `>` 后 `(`，此处按 record 字面量
            // 解析：typeName + typeArgs + body）。
            auto rec = std::make_unique<RecordExpr>();
            setNodePos(rec.get(), peek());
            rec->typeName = dynamic_cast<Identifier*>(expr.get())->name;
            advance(); // <
            do {
                rec->typeArgs.push_back(parseType());
            } while (match(TokType::Comma));
            consume(TokType::Greater, "expected '>' after type arguments");
            parseRecordLiteralBody(rec.get());
            expr = std::move(rec);
            // 循环继续：支持 Box<int>{...}.x / take(Box<int>{...}) 等后缀（与 Point{x=1}.x 同构）
            continue;
        } else if (match(TokType::Dot)) {
            auto& memberTok = consumeMemberName();

            if (check(TokType::LParen)) {
                auto mc = std::make_unique<MethodCallExpr>();
                setNodePos(mc.get(), memberTok);
                mc->object = std::move(expr);
                mc->method = memberTok.lexeme;

                advance(); // (
                if (!check(TokType::RParen)) {
                    do {
                        // 同 CallExpr：跳过 null 实参（parseExpr 失败），防 Sema 空指针崩溃
                        if (auto a = parseExpr()) mc->args.push_back(std::move(a));
                    } while (match(TokType::Comma));
                }
                consume(TokType::RParen, "expected ')' after method arguments");
                expr = std::move(mc);
            } else {
                auto ma = std::make_unique<MemberAccessExpr>();
                setNodePos(ma.get(), memberTok);
                ma->object = std::move(expr);
                ma->member = memberTok.lexeme;
                expr = std::move(ma);
            }
        } else if (match(TokType::LBracket)) {
            auto idx = std::make_unique<IndexExpr>();
            setNodePos(idx.get(), peek());
            idx->object = std::move(expr);
            idx->index  = parseExpr();
            consume(TokType::RBracket, "expected ']' after index expression");
            expr = std::move(idx);
        } else if (check(TokType::LBrace)) {
            // #5：具名 record 字面量 `TypeName { field = val, ... }`（README §3.4）。
            // 仅当 expr 为 Identifier 且 !inStmtHeaderExpr_ 且前瞻命中
            // `{ Ident =`（或空 `{}`）时构造 RecordExpr；否则 break 保持现状——
            // `{` 留给语句头 parseBlock / 上层报错。语句头抑制标志防止
            // `for v in ch26 { v26 = v }` 等语句体被误当具名 record 字面量。
            if (!inStmtHeaderExpr_) {
                if (auto* id = dynamic_cast<Identifier*>(expr.get())) {
                    bool lookaheadField = currentIdx_ + 2 < tokens_.size()
                        && peekNext().type == TokType::Identifier
                        && tokens_[currentIdx_ + 2].type == TokType::Assign;
                    bool lookaheadEmpty = peekNext().type == TokType::RBrace;
                    if (lookaheadField || lookaheadEmpty) {
                        auto rec = std::make_unique<RecordExpr>();
                        setNodePos(rec.get(), peek());
                        rec->typeName = id->name;
                        parseRecordLiteralBody(rec.get());
                        expr = std::move(rec);
                        // 循环继续：天然支持 Point{x=1}.x / take(Point{x=1}) 等后缀
                        continue;
                    }
                }
            }
            break;
        } else {
            break;
        }
    }

    return expr;
}

std::unique_ptr<ASTNode> Parser::parsePrimary() {
    // 词法错误 Token 检测
    if (check(TokType::Error)) {
        Token& errTok = advance();
        // 批 F（F4）：直接 diag().error(errTok 的位置, 错误 token 自带消息) —— 旧写法
        //   advance 后 error() 取的是**下一个** token 的位置并追加 `(got "...")`；
        //   Error token 的 lexeme 本身就是消息，再走 errorAt 会重复 `(got "unknown ...")`。
        diag_.error(errTok.line, errTok.col, "lexical error: " + errTok.lexeme);
        // 批 F（F4）：该词法错已到 EOF（如未闭合字符串）⇒ 后续缺 ')'/'}' 是级联噪声
        if (atEnd()) suppressFollowupErrors_ = true;
        return nullptr;
    }

    // feature-21：`#(...)` / `#{...}` / `#name...`
    if (check(TokType::Hash)) return parseHashExpr();

    // feature-21：`Aura { ... }` 引述（**裸标识符 + 紧跟 '{'**；规范 §7.4）
    if (check(TokType::Identifier) && peek().lexeme == "Aura"
        && peekNext().type == TokType::LBrace) {
        auto tok = advance(); // Aura
        auto n = std::make_unique<QuoteExpr>();
        setNodePos(n.get(), tok);
        // feature-21 Phase 2（S3，D5）：引述体允许普通声明（含 import）+ 语句；
        // 编译期声明由 parseQuoteBody 拒绝。`#{...}`（求值块）仍走 parseBlock。
        n->block = parseQuoteBody();
        return n;
    }

    // 闭包表达式: fun (params) -> Ret { body }
    if (check(TokType::Fun)) {
        return parseFunExpr();
    }

#define PARSE_LITERAL(tok, CppType, AuraType)        \
    if (check(tok)) {                                 \
        auto& tokRef = advance();                     \
        auto n = std::make_unique<CppType>();         \
        setNodePos(n.get(), tokRef);                  \
        if (auto* v = std::get_if<AuraType>(&tokRef.literal)) n->value = *v; \
        return n;                                     \
    }

    PARSE_LITERAL(TokType::IntLiteral,    IntLiteral,    int64_t)
    PARSE_LITERAL(TokType::FloatLiteral,  FloatLiteral,  double)
    if (check(TokType::StringLiteral)) {
        auto& tok = advance();
        auto n = std::make_unique<StringLiteral>();
        setNodePos(n.get(), tok);
        if (auto* v = std::get_if<std::string>(&tok.literal)) n->value = *v;
        else n->value = tok.lexeme;
        return n;
    }

#undef PARSE_LITERAL

    if (match(TokType::True)) {
        auto n = std::make_unique<BoolLiteral>();
        n->value = true;
        setNodePos(n.get(), peek());
        return n;
    }

    if (match(TokType::False)) {
        auto n = std::make_unique<BoolLiteral>();
        n->value = false;
        setNodePos(n.get(), peek());
        return n;
    }

    if (match(TokType::None)) {
        auto n = std::make_unique<NoneLiteral>();
        setNodePos(n.get(), peek());
        return n;
    }

    if (check(TokType::Identifier)) {
        auto& tok = advance();
        auto n = std::make_unique<Identifier>();
        setNodePos(n.get(), tok);
        n->name = tok.lexeme;
        return n;
    }

    // sync 关键字在表达式位置作为伪模块名处理（如 sync.Mutex()）
    // 语法上 sync 是关键字（用于 sync 块），但在表达式上下文 +
    // 后续 .Method() 时应作为命名空间标识符
    if (check(TokType::Sync)) {
        auto& tok = advance();
        auto n = std::make_unique<Identifier>();
        setNodePos(n.get(), tok);
        n->name = "sync";
        return n;
    }

    if (check(TokType::LParen)) {
        Token lparenTok = advance();   // 记 '(' 位置（bug-222 诊断归属整条元组字面量）
        auto expr = parseExpr();
        // bug-222（2026-12-20）：括号内遇逗号 ⇒ 元组字面量（Aura 不支持该语法——元组只由
        //   多值返回 `return a, b` 打包产生，元组类型 `(T1, T2)` 走 TypeParser）。旧实现只
        //   期待 ')'，`(a, b)` 在逗号处报 `expected ')' after expression (got ",")`，上层继续
        //   解析遇 `,` 又报 `expected expression (got ",")`（两条噪声、无真实原因）。
        //   修法：报一条明确诊断（不追加 (got ...) —— 直接走 diag_.error，位置取 '('），
        //   然后恢复消费剩余逗号分隔表达式直至 ')'（缺 ')' 仍按既有 consume 策略报错），
        //   使正常 `(a, b)` 只产生这一条诊断（errorCount()==1），后续语句/声明继续解析。
        if (check(TokType::Comma)) {
            if (!suppressFollowupErrors_)
                diag_.error(lparenTok.line, lparenTok.col,
                            "tuple literals are not supported; tuples are produced only by "
                            "multi-value returns (e.g. 'return a, b')");
            while (match(TokType::Comma)) {
                if (!check(TokType::RParen) && !atEnd()) (void)parseExpr();
            }
            consume(TokType::RParen, "expected ')' after expression");
            // 恢复取舍：返回已解析的首个表达式（非 nullptr）——与旧实现 `consume` 报错后
            // 仍 `return expr` 的恢复策略一致（上层不会因 nullptr 再报一次错）；此时 diag
            // 已有错误，主流程不会进入 Sema/CodeGen。诊断/恢复只在此处，不改 TypeParser。
            return expr;
        }
        consume(TokType::RParen, "expected ')' after expression");
        return expr;
    }

    if (match(TokType::LBracket)) {
        auto n = std::make_unique<ListExpr>();
        setNodePos(n.get(), peek());
        if (!check(TokType::RBracket)) {
            do {
                n->elements.push_back(parseExpr());
            } while (match(TokType::Comma));
        }
        consume(TokType::RBracket, "expected ']' after list literal");
        return n;
    }

    if (check(TokType::LBrace)) {
        if (currentIdx_ + 2 < tokens_.size() &&
            peekNext().type == TokType::Identifier && tokens_[currentIdx_ + 2].type == TokType::Assign) {
            auto n = std::make_unique<RecordExpr>();
            setNodePos(n.get(), peek());
            advance(); // {
            do {
                RecordField f;
                auto& nameTok = consume(TokType::Identifier, "expected field name");
                f.name = nameTok.lexeme;
                consume(TokType::Assign, "expected '=' in record field");
                f.value = parseExpr();
                n->fields.push_back(std::move(f));
            } while (match(TokType::Comma));
            consume(TokType::RBrace, "expected '}' after record literal");
            return n;
        }
        error("unexpected '{' in expression");
        return nullptr;
    }

    error("expected expression");
    return nullptr;
}

// ============================================================
// feature-21 Phase 1（S6）：表达式侧 `#` 语法
// ============================================================
std::unique_ptr<ASTNode> Parser::parseHashExpr() {
    auto hashTok = peek();   // '#'

    // H-4：这三种只能作声明。`isKeywordIdent` 覆盖 Fun..None（含 Type/Fun/Const），
    // 不先拒绝会被静默当成值引用。
    if (peekAt(1).type == TokType::Type || peekAt(1).type == TokType::Fun
        || peekAt(1).type == TokType::Const) {
        error("'#type'/'#fun'/'#const' can only be used as declarations");
        advance();   // 错误路径必须消费（H-1）
        return nullptr;
    }

    // H-5：`#where` 在表达式位不是构造
    if (peekAt(1).type == TokType::Identifier && peekAt(1).lexeme == "where") {
        error("'#where' must follow a declaration");
        advance();   // 错误路径必须消费（H-1）
        return nullptr;
    }

    if (peekAt(1).type == TokType::LParen) {
        advance(); // '#'
        advance(); // '('
        auto n = std::make_unique<EvalExpr>();
        setNodePos(n.get(), hashTok);
        n->expr = parseExpr();
        consume(TokType::RParen, "expected ')' after compile-time expression");
        return n;
    }

    if (peekAt(1).type == TokType::LBrace) {
        advance(); // '#'
        auto n = std::make_unique<EvalBlockExpr>();
        setNodePos(n.get(), hashTok);
        n->block = parseBlock();
        return n;
    }

    // bug-157：`#name {` 的**两层判据**（与上方 record 字面量 :294-317 逐字同构）。
    //   现象：只判「`#` + Identifier + `{`」就进构造分支 ⇒ `#const N = 3` 之后
    //   `if a != #N { io.println("ne") }` 被当成 `#N{...}` 构造 ⇒
    //   `expected '=' in metadata field (got ".")`（合法运行期代码编不过）。
    //   层① **位置**（主）：语句头表达式位置的 `{` 是**语句体**（由位置决定，不由内容决定）
    //        ⇒ `#N` 一律落回下方裸名分支，把 `{` 留给 parseBlock。
    //        覆盖 if / else if / while / for / sync for 五个设置点（Parser.h `inStmtHeaderExpr_`）。
    //   层② **前瞻**（辅）：未被位置抑制时，只有 `{ IDENT =`（字段表）或 `{}`（空构造）
    //        才算真构造；其余落回裸名。
    //        ⚠️ 空构造 `#Tag{}` 必须保留 —— test/compile_time/test_by_predicate.cpp 的
    //        `#H{}`、test_reflect_*.cpp、test_parser_hash.cpp 多处依赖它。
    if (peekAt(1).type == TokType::Identifier && peekAt(2).type == TokType::LBrace) {
        const bool lookaheadMetaField = peekAt(3).type == TokType::Identifier
                                     && peekAt(4).type == TokType::Assign;
        const bool lookaheadMetaEmpty = peekAt(3).type == TokType::RBrace;
        if (!inStmtHeaderExpr_ && (lookaheadMetaField || lookaheadMetaEmpty))
            return parseMetaSuffix(parseMetaConstructAfterHash(), hashTok);   // #X{...}
        // 否则落到下方 `MetaValueRefExpr` 分支：`#N` 是裸编译期常量，`{` 是语句块
    }

    // feature-24 批 8（A11，D1）：限定构造 `#a.b.T{...}` / `#a.b.T<...>{...}`。
    //   前瞻共用 lookaheadQualifiedMetaConstruct（ExprParser / DeclParser 同一份，
    //   不复制第二套）；不成立则落回下方裸名 + parseMetaSuffix 的既有路径
    //   （`#mod.member` 仍组成 MetaMemberExpr / MetaCallExpr，`#x.y < 5` 等仍按旧语义）。
    //   后接 `{` 时沿用 bug-157 层①位置判据（inStmtHeaderExpr_ ⇒ 留给语句块）；
    //   非语句头位置只认形状（字段名可为关键字）；`<...>` 复用 lookaheadTypeArgsBeforeRecord。
    if (peekAt(1).type == TokType::Identifier && peekAt(2).type == TokType::Dot
        && lookaheadQualifiedMetaConstruct())
        return parseMetaSuffix(parseMetaConstructAfterHash(), hashTok);   // #a.b.T{...}

    if (peekAt(1).type == TokType::Identifier && peekAt(2).type == TokType::LParen)
        return parseMetaSuffix(parseHashCallAfterHash(), hashTok);        // #f(...)
    // feature-21 Phase 3（L1）：`#f<int>(...)` —— 类型实参前瞻不成立时
    // parseHashCallAfterHash 按裸名返回且不消费 '<'（`#x < 5` 行为不变）
    //
    // bug-185（外审 B，批 7）：`<...>` 后跟 `{` 的情形是**泛型 `#type` 的构造带显式
    // 类型实参**（`#Container<int>{ value = 5 }`）。**复用** lookaheadTypeArgsBeforeRecord
    // （偏移 2：currentIdx_ 在 `#`，`<` 在 +2），不另写一套前瞻
    // ⇒ 两条前瞻都不成立时仍走原裸名路径（`#x < 5` 逐字不变）。
    if (peekAt(1).type == TokType::Identifier && peekAt(2).type == TokType::Less) {
        if (lookaheadTypeArgsBeforeRecord(/*ltOffset=*/2))
            return parseMetaSuffix(parseMetaConstructAfterHash(), hashTok);
        return parseMetaSuffix(parseHashCallAfterHash(), hashTok);
    }

    if (peekAt(1).type == TokType::Identifier || isKeywordIdent(peekAt(1).type)) {
        advance(); // '#'
        auto ref = std::make_unique<MetaValueRefExpr>();
        setNodePos(ref.get(), hashTok);
        ref->name = advance().lexeme;
        return parseMetaSuffix(std::move(ref), hashTok);                  // #c / #CFG.priority
    }

    error("expected construct after '#'");
    advance();   // H-1：错误路径必须消费 ≥1 token，否则 parseBlock 原地死循环
    return nullptr;
}

// 统一后缀：.member / .member(args)。`(...)` 的调用点已在各自分支处理。
std::unique_ptr<ASTNode> Parser::parseMetaSuffix(std::unique_ptr<ASTNode> cur,
                                                const Token& posTok) {
    while (match(TokType::Dot)) {
        auto m = std::make_unique<MetaMemberExpr>();
        setNodePos(m.get(), posTok);
        m->member = consumeMemberName().lexeme;
        m->base = std::move(cur);
        if (check(TokType::LParen)) {
            auto call = std::make_unique<MetaCallExpr>();
            setNodePos(call.get(), posTok);
            call->callee = std::move(m);
            advance(); // '('
            if (!check(TokType::RParen)) {
                do {
                    if (auto a = parseExpr()) call->args.push_back(std::move(a));
                } while (match(TokType::Comma));
            }
            consume(TokType::RParen, "expected ')' after compile-time call arguments");
            cur = std::move(call);
        } else {
            cur = std::move(m);
        }
    }
    return cur;
}

// ============================================================
// 闭包表达式: fun (params) throws? -> Ret? { body }
// ============================================================
std::unique_ptr<ASTNode> Parser::parseFunExpr() {
    auto tok = advance(); // fun
    auto fe = std::make_unique<FunExpr>();
    setNodePos(fe.get(), tok);

    consume(TokType::LParen, "expected '(' after 'fun' in closure");
    if (!check(TokType::RParen)) {
        fe->params = parseParams();
    }
    consume(TokType::RParen, "expected ')' after closure parameters");

    if (match(TokType::Throws)) fe->throws = true;

    if (match(TokType::Arrow)) {
        fe->returnType = parseType();
    }

    fe->body = parseBlock();
    return fe;
}

// ============================================================
// N2：调用点显式类型实参 `B<int>(...)` 与比较运算 `a < b` 的语法消歧
// ============================================================

bool Parser::skipTypeTokens(size_t& i) const {
    // 命名空间前缀 + 类型名：a.b.C（仅标识符开头，覆盖内置类型名 int/string/bool 等）
    if (i >= tokens_.size() || tokens_[i].type != TokType::Identifier) return false;
    ++i;
    while (i + 1 < tokens_.size() && tokens_[i].type == TokType::Dot
           && tokens_[i + 1].type == TokType::Identifier) i += 2;
    // 嵌套泛型实参：Ident<T1, T2, ...>（T1/T2 递归跳过；如 Transform<int>）
    if (i < tokens_.size() && tokens_[i].type == TokType::Less) {
        ++i;  // 跳过 '<'
        if (i < tokens_.size() && tokens_[i].type == TokType::Greater) { ++i; return true; }
        while (i < tokens_.size()) {
            if (tokens_[i].type == TokType::Greater) { ++i; return true; }
            if (tokens_[i].type == TokType::Comma) { ++i; continue; }
            if (!skipTypeTokens(i)) return false;
        }
        return false;
    }
    return true;
}

bool Parser::lookaheadTypeArgsBeforeCall() const {
    // 调用方已确认 peek() 是 '<'（currentIdx_ 指向 '<'）。跳过 '<' 后逐个类型实参，
    // 必须以 '>' 收尾且紧跟 '(' 才判定为显式类型实参；任何其他 token 都判定为
    // 比较运算（交给 parseComparison）。
    size_t i = currentIdx_ + 1;  // 跳过 '<'
    while (i < tokens_.size()) {
        if (!skipTypeTokens(i)) return false;
        if (i >= tokens_.size()) return false;
        if (tokens_[i].type == TokType::Greater) {
            ++i;
            return i < tokens_.size() && tokens_[i].type == TokType::LParen;
        }
        if (tokens_[i].type == TokType::Comma) { ++i; continue; }
        return false;
    }
    return false;
}

bool Parser::lookaheadQualifiedMetaConstruct(std::size_t* segCount) const {
    // feature-24 批 8（A11，D1）：`#` + Identifier + (Dot Identifier)+ 后接 `{` 或 `<...>{`。
    //   currentIdx_ 指向 `#`（偏移 0）。只读不消费 token。
    if (segCount) *segCount = 0;
    if (currentIdx_ >= tokens_.size() || tokens_[currentIdx_].type != TokType::Hash) return false;
    std::size_t i = currentIdx_ + 1;
    if (i >= tokens_.size() || tokens_[i].type != TokType::Identifier) return false;
    ++i;                                   // 首段
    std::size_t segs = 1;
    while (i + 1 < tokens_.size()
           && tokens_[i].type == TokType::Dot && tokens_[i + 1].type == TokType::Identifier) {
        i += 2;
        ++segs;
    }
    if (segs < 2) return false;            // 必须至少 `a.b` 两段（非限定 `#X{` 走既有分支）
    if (i >= tokens_.size()) return false;
    if (tokens_[i].type == TokType::LBrace) {
        // 沿用 bug-157 层①位置判据：语句头表达式的 `{` 是语句体（`if #CFG.flag {`）。
        if (inStmtHeaderExpr_) return false;
        if (segCount) *segCount = segs;
        return true;
    }
    if (tokens_[i].type == TokType::Less) {
        const std::size_t ltOffset = i - currentIdx_;   // `#` → `<` 的偏移
        if (lookaheadTypeArgsBeforeRecord(ltOffset)) {
            if (segCount) *segCount = segs;
            return true;
        }
        return false;
    }
    return false;
}

bool Parser::lookaheadTypeArgsBeforeRecord(std::size_t ltOffset) const {
    // bug-51：`Box<int> { value = 7 }` record 字面量形态（N2 的 lookaheadTypeArgsBeforeCall
    // 只认 `>` 后 `(`）。`ltOffset` 指出 `<` 相对 currentIdx_ 的偏移（0 = 当前即 `<`；
    // 语句位 `#X<...>{...}` 的 currentIdx_ 在 `#` ⇒ 调用方传 2）。跳过 `<` 后逐个类型实参，
    // 必须以 '>' 收尾且紧跟 `{ Ident =` / `{}` 才判定为 record 字面量显式类型实参；
    // 任何其他 token 都判定为比较运算（交给 parseComparison）。语句头抑制下恒 false
    // （`{` 属语句体，与既有具名 record 分支判据一致）。
    if (inStmtHeaderExpr_) return false;
    size_t i = currentIdx_ + ltOffset + 1;  // 跳过 '<'
    while (i < tokens_.size()) {
        if (!skipTypeTokens(i)) return false;
        if (i >= tokens_.size()) return false;
        if (tokens_[i].type == TokType::Greater) {
            ++i;
            if (i >= tokens_.size() || tokens_[i].type != TokType::LBrace) return false;
            if (i + 1 < tokens_.size() && tokens_[i + 1].type == TokType::RBrace) return true;
            if (i + 2 < tokens_.size()
                && tokens_[i + 1].type == TokType::Identifier
                && tokens_[i + 2].type == TokType::Assign) return true;
            return false;
        }
        if (tokens_[i].type == TokType::Comma) { ++i; continue; }
        return false;
    }
    return false;
}

// feature-21 Phase 1：成员名解析（`.type` 放行）。
// S6 已把成员访问调用点（`parseCall` 的后缀 `.` 分支）统一改成 consumeMemberName()。
Token& Parser::consumeMemberName() {
    if (check(TokType::Identifier)) return advance();
    // feature-21：`type` 是硬关键字，但 `reflect.type` / `#reflect.type` 需要它作成员名
    if (check(TokType::Type)) return advance();
    error("expected member name after '.'");
    return tokens_[currentIdx_];
}

} // namespace Aura

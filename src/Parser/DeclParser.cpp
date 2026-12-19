#include "../Parser.h"
#include <algorithm>
#include <set>

namespace Aura {

namespace {
// feature-21 Phase 2（§3.2.3 白名单）：`#X{...}` / `#X(...)` 前缀的挂载目标。
// 裸名（MetaValueRefExpr）不在此判定——它的挂载/拼接/织入分类延后到展开期（D3）。
bool isMountableDecl(const Decl& d) {
    if (dynamic_cast<const FunDecl*>(&d)) return !dynamic_cast<const FunDecl&>(d).isComptime;
    return dynamic_cast<const MethodDecl*>(&d) != nullptr
        || dynamic_cast<const TypeDecl*>(&d) != nullptr
        || dynamic_cast<const InterfaceDecl*>(&d) != nullptr;
}

// ============================================================
// bug-126：返回类型里的「隐式引入的类型参数」（规范 §5.6）
// ============================================================

// C3（前半）：单个大写字母 T–Z 视为隐式类型参数的形态特征。
// 小写单字母（x/y）不命中；多字母名（Ponit）不命中 —— 拼错的类型名不得被静默放行。
bool isSingleUpperLetter(const std::string& s) {
    return s.size() == 1 && s[0] >= 'T' && s[0] <= 'Z';
}

// C4（改写）：递归把命中 C3 的裸 NamedType 替换为 GenericTypeRef —— 与显式 `<T>` /
// 形参位 `<T>` 产出**同一种 AST 表示**。必要性：Sema 的 checkFunBody 只从
// registerTypeGenerics（GenericTypeRef）收集泛型名，不读 FunDecl::typeParams；
// 只追加 typeParams 会让第 2 遍签名解析仍报 undefined type。
// 顺序 = 书写顺序（`Mapper<T, U>` 先 Mapper 再 T、U）。带实参的 NamedType（T<int>）
// 只登记名字、不替换（GenericTypeRef 不承载实参）。
void collectAndRewriteImplicitTypeParams(std::unique_ptr<TypeExpr>& t,
                                         const std::set<std::string>& whereTargets,
                                         std::vector<std::string>& out) {
    if (!t) return;
    if (auto* n = dynamic_cast<NamedType*>(t.get())) {
        bool hit = n->namespacePrefix.empty()
                   && (isSingleUpperLetter(n->name) || whereTargets.count(n->name) > 0);
        if (hit && std::find(out.begin(), out.end(), n->name) == out.end()) {
            if (n->typeArgs.empty()) {
                auto g = std::make_unique<GenericTypeRef>();
                g->name = n->name;
                g->line = n->line;
                g->col = n->col;
                out.push_back(n->name);
                t = std::move(g);
                return;
            }
            out.push_back(n->name);
        }
        for (auto& a : n->typeArgs)
            collectAndRewriteImplicitTypeParams(a, whereTargets, out);
        return;
    }
    if (auto* l = dynamic_cast<ListType*>(t.get())) {
        collectAndRewriteImplicitTypeParams(l->elementType, whereTargets, out);
        return;
    }
    if (auto* u = dynamic_cast<UnionType*>(t.get())) {
        for (auto& v : u->types) collectAndRewriteImplicitTypeParams(v, whereTargets, out);
        return;
    }
    if (auto* r = dynamic_cast<RecordType*>(t.get())) {
        for (auto& f : r->fields) collectAndRewriteImplicitTypeParams(f.type, whereTargets, out);
        return;
    }
    if (auto* tp = dynamic_cast<TupleTypeExpr*>(t.get())) {
        for (auto& e : tp->elementTypes) collectAndRewriteImplicitTypeParams(e, whereTargets, out);
        return;
    }
    if (auto* fn = dynamic_cast<FunctionType*>(t.get())) {
        for (auto& p : fn->paramTypes) collectAndRewriteImplicitTypeParams(p, whereTargets, out);
        collectAndRewriteImplicitTypeParams(fn->returnType, whereTargets, out);
        return;
    }
}
} // namespace

// ============================================================
// 声明解析
// ============================================================

std::unique_ptr<Decl> Parser::parseDecl() {
    bool isPublic = match(TokType::Pub);

    std::unique_ptr<Decl> decl;

    // feature-21：挂载前缀 `#X{ ... }` / `#X( ... )` 可出现在 `pub` 之前或之后。
    // 前缀只吃「名字 + { 或 (」形态；`#type`/`#fun`/`#const`/`#where`/`#name`/`#name.member`
    // 一律不当前缀（见 parseMountPrefixes 的 break 条件）。
    auto prefixes = parseMountPrefixes();
    if (!prefixes.empty()) isPublic = match(TokType::Pub) || isPublic;

    // feature-21 Phase 1（S4）：声明起点 token —— 挂载类错误必须报在这里
    // （parseDecl 尾部的 error() 只看 peek()，会把 `#A{...}\nlet y = 1` 报到下一行）。
    Token declStart = peek();

    // feature-13 C0：`module <ident>` 软关键字分支。
    // 必须在最前（module 是文件首行声明）；用软关键字判定（非 TokType::Module），
    // 故 `let module = 1` 等既有用法不受影响。
    if (peekSoftKeyword("module")) {
        decl = parseModuleDecl();
    }
    // enum 软关键字（A4，2026-10-14）：判定沿用既有 peekSoftKeyword（Identifier + 文本比对），
    // 再加【两 token 前瞻】——必须看到紧随的硬关键字 `type` 才算 enum 声明。
    // 先例：`lock` 的两 token 前瞻（src/Parser/StmtParser.cpp:35–36）。
    // 🔴 与 check(TokType::Type) 分支**不存在**争抢：软关键字的首 token 类型是 Identifier，
    //    而 `type` 分支判的是 TokType::Type ⇒ 两者互斥
    //    （只有硬关键字方案才需要「必须排在 Type 之前」）。
    else if (peekSoftKeyword("enum") && peekNext().type == TokType::Type) {
        decl = parseEnumDecl();
    }
    else if (check(TokType::Hash)) {
        decl = parseHashDecl();
    }
    else if (check(TokType::Fun)) {
        if (peekNext().type == TokType::LParen) {
            decl = parseMethodDecl();
        } else {
            decl = parseFunDecl();
        }
    }
    else if (check(TokType::Let))      decl = parseLetDecl();
    else if (check(TokType::Const))    decl = parseConstDecl();
    else if (check(TokType::Type))     decl = parseTypeDecl();
    else if (check(TokType::Interface)) decl = parseInterfaceDecl();
    else if (check(TokType::Import))   { seenImport_ = true; decl = parseImportDecl(); }
    else {
        // feature-21 Phase 2（D2/D3）：裸名前缀 + 后面没有任何声明 ⇒ 独立 unquote 组。
        // 判定延后：裸名绑定的值可能是 QuoteExpr（拼接）或 MetaConstruct（挂载），
        // 解析期不知道 ⇒ 只有「全部是裸名」才降级为 UnquoteGroup，混合形态仍报错。
        const bool allBare = !prefixes.empty()
            && std::ranges::all_of(prefixes,
                                   [](auto& p){ return dynamic_cast<MetaValueRefExpr*>(p.get()) != nullptr; });
        if (allBare) {
            auto g = std::make_unique<UnquoteGroup>();
            setNodePos(g.get(), declStart);
            for (auto& p : prefixes) {
                const auto* r = dynamic_cast<MetaValueRefExpr*>(p.get());
                auto u = std::make_unique<UnquoteItem>();
                // 注意：change.md §3.2.3 写作 setNodePos(u.get(), r)，第二个形参是
                // const Token& ⇒ 与 ASTNode* 类型不符（不可编译）；此处显式拷 line/col。
                u->line = r->line;
                u->col  = r->col;
                u->name = r->name;
                g->items.push_back(std::move(u));
            }
            return g;
        }
        // feature-21：前缀已消费但后面不是任何声明 ⇒ 报错（§3.5）。
        // 必须先于 enum 定向诊断：`#A{ x = 1 } enum` 的真实问题是「后面没声明」。
        if (!prefixes.empty()) {
            errorAt(declStart, "metadata construct must be followed by a declaration");
            return nullptr;
        }
        // enum 定向诊断（软关键字的代价面）：`enum` 后不是 `type` 时给可操作文案。
        // 声明位置的裸 Identifier 本就非法（本分支**不改变任何合法源码**的语义）；
        // 但 `enum Color = { Red }`（漏写 `type`）是最可能的笔误 ⇒ 单独提示。
        if (check(TokType::Identifier) && peek().lexeme == "enum") {
            error("expected 'type' after 'enum'; Aura enums are declared as "
                  "`enum type Name = { Variant, ... }`");
            return nullptr;
        }
        error("expected declaration");
        return nullptr;
    }

    if (decl) {
        decl->isPublic = isPublic;
        // N-28：`#const` 不接受任何前缀（`#Q #const N = 1` 无语义，且会让 pass 漏处理前缀）。
        // 前缀丢弃、声明保留（错误已记录），不再走下面的收集循环。
        if (dynamic_cast<HashConstDecl*>(decl.get()) && !prefixes.empty()) {
            errorAt(declStart, "metadata prefixes cannot be attached to '#const'");
            return decl;
        }
        // B-01 白名单（Phase 1）：只有「已知形态」（构造 / 编译期调用）当场校验挂载目标；
        // 裸名（MetaValueRefExpr）只收集——挂载/拼接/织入的判定延后到展开期（D3）。
        for (auto& p : prefixes) {
            bool known = dynamic_cast<MetaConstructExpr*>(p.get()) != nullptr
                      || dynamic_cast<MetaCallExpr*>(p.get()) != nullptr;
            if (known && !isMountableDecl(*decl)) {
                // 用白名单而非黑名单：`#X{...} let` / `#X{...} import` 同样必须被拒。
                errorAt(declStart, "metadata cannot be mounted on this declaration; "
                      "mount targets are 'fun'/'method'/'type'/'interface'");
                continue;
            }
            decl->metaPrefixes.push_back(std::move(p));
        }
    }
    return decl;
}

// feature-21 Phase 1：解析声明前的挂载前缀序列（current 为 `#` 或非 `#`）。
// §0.4 硬约定：每条路径要么 break（不动 token）、要么已经消费 `#`。
std::vector<std::unique_ptr<ASTNode>> Parser::parseMountPrefixes() {
    std::vector<std::unique_ptr<ASTNode>> out;
    while (check(TokType::Hash)) {
        TokType t1 = peekAt(1).type;
        // #type / #fun / #const 是声明，不是前缀
        if (t1 == TokType::Type || t1 == TokType::Fun || t1 == TokType::Const) break;
        if (!(t1 == TokType::Identifier || isKeywordIdent(t1))) break;
        // `#where {` 不是构造
        if (t1 == TokType::Identifier && peekAt(1).lexeme == "where") break;
        TokType t2 = peekAt(2).type;
        // bug-157 §2.5：**声明前缀位不需要**层①（inStmtHeaderExpr_）/层②（字段表前瞻）。
        // 理由：本函数只处理「贴在声明上的 `#Tag{...}` / `#Tag{}` 前缀」（如
        // `#Column{ title = "x" } let ...`）。声明位置的 `#N {`（编译期常量 + 语句块）
        // **不存在** —— 语句块只在函数体内出现，而函数体内的 `#N {` 走 `parseHashExpr`
        // （ExprParser.cpp，那里才有语句头歧义）。故这里保持「`#IDENT {` 即构造」不变，
        // 不为对称引入位置判据（引了反而会把真构造误判成裸名）。
        if (t2 == TokType::LBrace)      out.push_back(parseMetaConstructAfterHash());
        else if (t2 == TokType::LParen) out.push_back(parseHashCallAfterHash());
        // feature-21 Phase 3（L1）：`#f<int>(...)` —— '<' 同样按编译期调用入口解析；
        // 类型实参前瞻不成立时 parseHashCallAfterHash 按裸名返回且不消费 '<'
        //（与下方裸名分支同结果，`#x < 5` 行为不变）。
        //
        // bug-185（外审 B，批 7）：`<...>` 后跟 `{` 的情形是**泛型 `#type` 的构造带显式
        // 类型实参**（`#Container<int>{ value = 5 }`）。**复用 bug-51 已有的
        // lookaheadTypeArgsBeforeRecord()**（它只认 `'>'` 后 `{ Ident =` / `{}`，正是
        // `#Tag{ field = ... }` 的形态），不另写一套前瞻 —— 两套前瞻以后必然漂移。
        // 两条前瞻都不成立 ⇒ 仍走 parseHashCallAfterHash 的裸名路径（不消费 '<'）。
        else if (t2 == TokType::Less) {
            // 偏移 2：currentIdx_ 指向 `#`，`<` 在 +2。
            if (lookaheadTypeArgsBeforeRecord(/*ltOffset=*/2))
                out.push_back(parseMetaConstructAfterHash());
            else
                out.push_back(parseHashCallAfterHash());
        }
        else if (t2 == TokType::Dot) {
            // feature-24 批 8（A11，D1）：限定构造前缀 `#mod.T{...}` / `#mod.T<...>{...}`。
            //   前瞻与表达式位共用 lookaheadQualifiedMetaConstruct（同一份，不复制）。
            //   声明前缀位无语句头歧义（bug-157 §2.5）；非构造形状（孤立 `#name.member`）
            //   保持旧 break（交给 parseHashDecl 报错）。
            if (t1 == TokType::Identifier && lookaheadQualifiedMetaConstruct())
                out.push_back(parseMetaConstructAfterHash());
            else break;
        }
        else out.push_back(parseMetaValueRefAfterHash()); // 裸名（D2）
    }
    return out;
}

// feature-21 Phase 2（S3，D2）：裸 `#name`（进入时 current = `#`）。
// 供 parseMountPrefixes（声明位裸名前缀）复用；语句位裸名在 parseHashStmt 内联解析。
// §0.3：入口先 advance() 吃 `#` ⇒ 所有 error 分支均已消费 ≥1 token。
std::unique_ptr<ASTNode> Parser::parseMetaValueRefAfterHash() {
    auto hashTok = advance();       // '#'
    if (!(check(TokType::Identifier) || isKeywordIdent(peek().type))) {
        error("expected name after '#'");
        return nullptr;
    }
    auto& nameTok = advance();      // 名字（关键字标识符同上放行，与 parseHashExpr 同口径）
    auto n = std::make_unique<MetaValueRefExpr>();
    setNodePos(n.get(), hashTok);
    n->name = nameTok.lexeme;
    return n;
}

// feature-21 Phase 1：`#X{ k = v, ... }`（进入时 current = `#`）。
// feature-24 批 8（A11，D1）：限定构造 `#a.b.T{...}` / `#a.b.T<...>{...}` ——
//   `Identifier (Dot Identifier)+` 的前缀段入 `qualifier`，末段仍为 `typeName`；
//   旧的非限定 `#T{...}` qualifier 为空，逐字不变。调用方（ExprParser / DeclParser）
//   已经用 lookaheadQualifiedMetaConstruct 判定形状，此处只按形状消费。
std::unique_ptr<ASTNode> Parser::parseMetaConstructAfterHash() {
    auto hashTok = advance();              // '#'
    std::vector<std::string> segs;
    segs.push_back(advance().lexeme);      // 首段（类型名或限定前缀）
    while (match(TokType::Dot))            // 限定前缀段（`.type` 等成员名关键字亦可作段）
        segs.push_back(consumeMemberName().lexeme);
    auto n = std::make_unique<MetaConstructExpr>();
    setNodePos(n.get(), hashTok);
    n->typeName = segs.back();
    if (segs.size() > 1)
        n->qualifier.assign(segs.begin(), segs.end() - 1);
    // bug-185（外审 B，批 7）：可选显式类型实参 `#Container<int>{ value = 5 }`。
    //   调用方（parseMountPrefixes 的 `Less` 分支）已用 **lookaheadTypeArgsBeforeRecord()**
    //   确认 `'<' 后是类型列表、以 '>' 收尾且紧跟 '{'`，故此处可放心消费。
    //   前瞻不成立时调用方根本不进本函数（走 parseHashCallAfterHash 的裸名路径）
    //   ⇒ `#x < 5` 的比较语义逐字不变。
    if (check(TokType::Less)) {
        advance(); // '<'
        do {
            n->typeArgs.push_back(parseType());
        } while (match(TokType::Comma));
        consume(TokType::Greater, "expected '>' after type arguments");
    }
    consume(TokType::LBrace, "expected '{' after metadata type name");
    if (!check(TokType::RBrace)) {
        do {
            RecordField f;
            // feature-24 批 5：字段名位置通用放行关键字标识符（与 consumeMemberName 同口径；
            //   `#Io{ sync = true }` 的 `sync` 是硬关键字 TokType::Sync）——不为 `#Io` 加特判。
            Token& fieldNameTok = (check(TokType::Identifier) || isKeywordIdent(peek().type))
                ? advance()
                : consume(TokType::Identifier, "expected field name in metadata construct");
            f.name = fieldNameTok.lexeme;
            consume(TokType::Assign, "expected '=' in metadata field");
            f.value = parseExpr();
            n->fields.push_back(std::move(f));
        } while (match(TokType::Comma));
    }
    consume(TokType::RBrace, "expected '}' after metadata fields");
    return n;
}

// feature-21 Phase 1：`#f(args...)`（进入时 current = `#`）。
// feature-21 Phase 3（L1）：`#f<int>(args...)` —— `#` + 名字后可选显式类型实参。
std::unique_ptr<ASTNode> Parser::parseHashCallAfterHash() {
    auto hashTok = advance();              // '#'
    auto& nameTok = advance();             // 函数名
    auto ref = std::make_unique<MetaValueRefExpr>();
    setNodePos(ref.get(), nameTok);
    ref->name = nameTok.lexeme;
    auto call = std::make_unique<MetaCallExpr>();
    setNodePos(call.get(), hashTok);
    call->callee = std::move(ref);
    // L1：仅当 '<' 后确为类型列表、以 '>' 收尾且紧跟 '(' 时才按显式类型实参解析
    // （复用 N2 的 lookaheadTypeArgsBeforeCall，不新造判定）；否则 '<' 属比较运算
    // （`#x < 5`），本函数按裸名返回、不消费 '<' —— 与 L1 前行为一致。
    if (check(TokType::Less)) {
        if (!lookaheadTypeArgsBeforeCall()) {
            auto bare = std::make_unique<MetaValueRefExpr>();
            setNodePos(bare.get(), nameTok);
            bare->name = nameTok.lexeme;
            return bare;
        }
        advance(); // <
        do {
            call->typeArgs.push_back(parseType());
        } while (match(TokType::Comma));
        consume(TokType::Greater, "expected '>' after type arguments");
    }
    consume(TokType::LParen, "expected '(' after compile-time function name");
    if (!check(TokType::RParen)) {
        do {
            if (auto a = parseExpr()) call->args.push_back(std::move(a));
        } while (match(TokType::Comma));
    }
    consume(TokType::RParen, "expected ')' after compile-time call arguments");
    return call;
}

// feature-21 Phase 1（S4）：`#` 声明入口（进入时 current = `#`）。
// §0.4：入口先 advance() 吃 `#` ⇒ 所有 error 分支均已消费 ≥1 token。
std::unique_ptr<Decl> Parser::parseHashDecl() {
    advance(); // '#'
    if (atEnd()) { error("expected construct after '#'"); return nullptr; }

    if (check(TokType::Type))  return parseMetaTypeDecl();
    if (check(TokType::Fun))   return parseMetaFunDecl();
    if (check(TokType::Const)) return parseHashConstDecl();

    if (check(TokType::LParen) || check(TokType::LBrace)) {
        error("compile-time value is not a declaration");
        return nullptr;
    }

    if (check(TokType::Identifier) && peek().lexeme == "where"
        && peekNext().type == TokType::LBrace) {
        error("'#where' must follow a declaration");
        return nullptr;
    }

    if (check(TokType::Identifier) || isKeywordIdent(peek().type)) {
        if (peekNext().type == TokType::Dot) {
            std::string ns = advance().lexeme;   // 命名空间
            advance();                           // '.'
            // §3.6 原文写 consume(TokType::Identifier, ...)，但 `#io.sync` 的 key 是
            // 硬关键字（TokType::Sync，见 src/TokType.cpp:109）⇒ 照抄会让
            // ParserDecl.ConfigDirectiveRemoved 与探针 s4_cfg 拿不到迁移诊断。
            // 故 key 位置放行关键字标识符（与 consumeMemberName 的 `.type` 同一口径）。
            if (!(check(TokType::Identifier) || isKeywordIdent(peek().type))) {
                error("expected key after '.'");
                return nullptr;
            }
            std::string key = advance().lexeme;
            if (check(TokType::Assign)) {
                error("config directives were removed; use '#" + ns + "{ " + key +
                      " = ... }' metadata instead");
                return nullptr;
            }
            error("'#" + ns + "." + key + "' is not a declaration");
            return nullptr;
        }
        error("'#" + peek().lexeme + "' is not a declaration; use '#type', '#fun', "
              "'#const', or mount metadata with '#X{ ... }'");
        return nullptr;
    }
    error("expected construct after '#'");
    return nullptr;
}

// feature-21 Phase 1（S4）：`#type Name<T> where {...} #where {...} = { field: T, ... }`
// §0.4：入口 advance() 吃 `type`。
std::unique_ptr<MetaTypeDecl> Parser::parseMetaTypeDecl() {
    auto tok = advance(); // type
    auto decl = std::make_unique<MetaTypeDecl>();
    setNodePos(decl.get(), tok);

    auto& nameTok = consume(TokType::Identifier, "expected '#type' name");
    decl->name = nameTok.lexeme;

    if (match(TokType::Less)) {
        do {
            decl->typeParams.push_back(
                consume(TokType::Identifier, "expected type parameter name").lexeme);
        } while (match(TokType::Comma));
        consume(TokType::Greater, "expected '>' after type parameters");
    }

    // where 在前
    // ⚠️ change.md §3.7 原文此处直接调 parseWhereClause(false)，但该函数入口是
    //    consume(LBrace)（§3.9）⇒ 必须先把软关键字 `where` 吃掉（与下方 `#where`
    //    分支的 advance(); advance() 同口径）。照抄原文会在 `where` 处报
    //    `expected '{' in 'where' clause`。
    if (peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'
        decl->where = parseWhereClause(false);
    }

    // #where 在后（允许单独出现）
    if (check(TokType::Hash) && peekAt(1).type == TokType::Identifier
        && peekAt(1).lexeme == "where" && peekAt(2).type == TokType::LBrace) {
        advance(); // '#'
        advance(); // 'where'
        decl->mountWhere = parseWhereClause(true);
        if (peekSoftKeyword("where"))
            error("'#where' must follow 'where'");
    }

    consume(TokType::Assign, "expected '=' in '#type' declaration");
    consume(TokType::LBrace, "expected '{' in '#type' declaration");

    if (!check(TokType::RBrace)) {
        do {
            Param f;
            // feature-24 批 5：字段名位置通用放行关键字标识符（`sync` 等硬关键字可作字段名；
            //   与 consumeMemberName 同口径；`#Io{ sync = true }` 的声明侧 `sync: bool`）。
            Token& fieldNameTok = (check(TokType::Identifier) || isKeywordIdent(peek().type))
                ? advance()
                : consume(TokType::Identifier, "expected field name in '#type'");
            f.name = fieldNameTok.lexeme;
            consume(TokType::Colon, "expected ':' after field name in '#type'");
            f.type = parseType();
            if (match(TokType::Assign)) f.defaultExpr = parseExpr();
            decl->fields.push_back(std::move(f));
        } while (match(TokType::Comma));
    }
    consume(TokType::RBrace, "expected '}' after '#type' fields");
    match(TokType::Semicolon);
    return decl;
}

// feature-21 Phase 1（S5）：`#fun Name(params) where? throws? -> T? #where? body`
// §0.4：入口 advance() 吃 `fun` ⇒ 所有 error 分支均已消费 ≥1 token。
std::unique_ptr<FunDecl> Parser::parseMetaFunDecl() {
    auto tok = advance(); // fun
    auto decl = std::make_unique<FunDecl>();
    decl->isComptime = true;
    setNodePos(decl.get(), tok);

    decl->name = consume(TokType::Identifier, "expected '#fun' name").lexeme;
    // feature-21 Phase 3（L1）：`#fun g<T>(...)` —— 与普通 fun 同款可选泛型表
    parseOptionalTypeParams(decl->typeParams);
    [[maybe_unused]] TypeParamScope typeScope(*this, decl->typeParams);
    consume(TokType::LParen, "expected '(' after '#fun' name");
    if (!check(TokType::RParen)) decl->params = parseParams();
    consume(TokType::RParen, "expected ')' after '#fun' parameters");

    // `where` 可出现在 `)` 之后（throws 之前）或 `-> T` 之后——与普通 `fun` 一致（终审 🟢1）
    if (peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'（parseWhereClause 入口是 consume(LBrace)）
        decl->where = parseWhereClause(false);
    }

    if (match(TokType::Throws)) decl->throws = true;
    if (match(TokType::Arrow)) decl->returnType = parseType();

    if (!decl->where && peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'
        decl->where = parseWhereClause(false);
    }
    if (check(TokType::Hash) && peekAt(1).type == TokType::Identifier
        && peekAt(1).lexeme == "where" && peekAt(2).type == TokType::LBrace) {
        advance(); advance();
        decl->mountWhere = parseWhereClause(true);
    }

    // bug-126：`#fun` 与普通 fun 同款 —— where 与返回类型都解析完后补扫隐式类型参数。
    collectImplicitTypeParams(decl->returnType, decl->where.get(), decl->typeParams);
    activeTypeParams_ = decl->typeParams;

    if (match(TokType::Ellipsis)) {
        decl->hasCppImpl = true;
    } else if (scanOnly_) {
        decl->bodySkippedByScan = true;
        skipBlockTokens();
    } else if (!noBody_) {
        decl->body = parseBlock();
    }
    return decl;
}

// feature-21 Phase 1（S5）：`#const Name = expr`（宏名，无类型标注）
// §0.4：入口 advance() 吃 `const` ⇒ 所有 error 分支均已消费 ≥1 token。
std::unique_ptr<HashConstDecl> Parser::parseHashConstDecl() {
    auto tok = advance(); // const
    auto decl = std::make_unique<HashConstDecl>();
    setNodePos(decl.get(), tok);

    decl->name = consume(TokType::Identifier, "expected '#const' name").lexeme;

    // feature-21 P5-D21（审查 🟡-6 修正时机）：`reflect` 是内建名字（`Evaluator` 的
    // `builtinBindings_` 预置绑定）⇒ `#const reflect` 不允许重声明。检测点必须放在
    // Parser：`#const` 在 ExpandConst 的 `removeConstDecls` 阶段已被删除，main 阶段
    // 扫不到。报错后照常解析该声明（与上方 `':'` 检测同款错误恢复，不额外消费 token）。
    // 注意：`let reflect` 属不同名字空间，**不**在此列（不在 parseLetDecl 检测）。
    if (decl->name == "reflect")
        error("'reflect' is a builtin name and cannot be redeclared");

    if (check(TokType::Colon)) {
        error("'#' const cannot have a type annotation");
        advance(); // ':'
        if (!check(TokType::Assign) && !atEnd()) parseType();   // 跳过类型，防级联
    }

    consume(TokType::Assign, "expected '=' in '#const' declaration");
    decl->value = parseExpr();
    match(TokType::Semicolon);
    return decl;
}

// feature-21 Phase 2（S3，D5）：`Aura` 之后的 '{' 起 —— 引述体。
// 允许：`import` / `type` / `enum type` / `interface` / `pub` 普通声明 / `fun`
//       （方法给明确诊断）+ 普通语句。
// 禁止：`#const` / `#type` / `#fun`（含 `pub` 前缀）。R-7 / N-2：
//   禁止项必须【完整解析后丢弃】，不得「跳到第一个 '}'」——那会把 `#type` 体的 '}'
//   当成引述结束，导致外层 token 错位（花括号失配）。
// N-31：入口用 QuoteDepthGuard 维护 quoteDepth_，使嵌套 `#const`（函数体内）也被拒。
std::unique_ptr<BlockStmt> Parser::parseQuoteBody() {
    [[maybe_unused]] QuoteDepthGuard guard(quoteDepth_);
    auto tok = consume(TokType::LBrace, "expected '{' after 'Aura'");
    auto blk = std::make_unique<BlockStmt>();
    setNodePos(blk.get(), tok);
    // consume 失败（当前 token 不是 '{'）→ 返回空块，不进入循环（与 parseBlock 同款，
    // 避免把后续所有声明吞进引述体）。
    if (tok.type != TokType::LBrace) return blk;

    while (!check(TokType::RBrace) && !atEnd()) {
        // R-7：编译期声明 —— 先完整解析（逐 token 消费，保证花括号配平）再报错丢弃。
        if (check(TokType::Hash)
            && (peekAt(1).type == TokType::Const || peekAt(1).type == TokType::Type
                || peekAt(1).type == TokType::Fun)) {
            Token badTok = peek();
            auto bad = parseHashDecl();
            (void)bad;                            // 丢弃（错误已记录）
            errorAt(badTok, "'#const'/'#type'/'#fun' are not allowed inside 'Aura{...}'");
            continue;
        }
        if (check(TokType::Import)) {
            if (auto d = parseImportDecl()) blk->stmts.push_back(std::move(d));
            continue;
        }
        if (check(TokType::Type)) {
            if (auto d = parseTypeDecl()) blk->stmts.push_back(std::move(d));
            continue;
        }
        // `enum type Name = { ... }`（软关键字，与 parseDecl 的判据一致：两 token 前瞻）
        if (check(TokType::Identifier) && peek().lexeme == "enum"
            && peekAt(1).type == TokType::Type) {
            if (auto d = parseDecl()) blk->stmts.push_back(std::move(d));
            continue;
        }
        if (check(TokType::Interface)) {
            if (auto d = parseInterfaceDecl()) blk->stmts.push_back(std::move(d));
            continue;
        }
        // N-2：`pub #const/#type/#fun` 同属禁止项 —— 否则下面宽泛的 `pub` 分支会把
        // 编译期声明塞进引述体。先完整解析（`pub` + 编译期声明）再报错丢弃。
        if (check(TokType::Pub) && peekAt(1).type == TokType::Hash
            && (peekAt(2).type == TokType::Const || peekAt(2).type == TokType::Type
                || peekAt(2).type == TokType::Fun)) {
            Token badTok = peek();
            auto bad = parseDecl();
            (void)bad;
            errorAt(badTok, "'#const'/'#type'/'#fun' are not allowed inside 'Aura{...}'");
            continue;
        }
        if (check(TokType::Pub)) {
            if (auto d = parseDecl()) blk->stmts.push_back(std::move(d));
            continue;
        }
        if (check(TokType::Fun)) {
            Token funTok = peek();
            auto d = parseDecl();                 // 完整解析（含 `fun (self T)` 方法形态）
            if (dynamic_cast<MethodDecl*>(d.get()))
                errorAt(funTok,
                        "method declarations are not allowed directly inside 'Aura{...}'");
            else if (d) blk->stmts.push_back(std::move(d));
            continue;
        }
        if (auto s = parseStmt()) blk->stmts.push_back(std::move(s));
        else synchronize();   // §0.3 兜底：nullptr ⇒ 同步一次（与 parseBlock 同款），防原地死循环
    }
    consume(TokType::RBrace, "expected '}' after 'Aura' quote");
    return blk;
}

// feature-21 Phase 1（S4）：单个约束（`impl I` / `throws` / `by #f` / `{ ... }` 集合）。
// §5.3：`where` 只允许 impl / by / 集合三种界；`throws` 仅属 §6.3 的 `#where`。
// §0.4：每个 match 分支都已消费；末路径（error）不消费 ⇒ 由调用方 continue 推进。
Bound Parser::parseBound(bool allowMount) {
    Bound b;
    // Phase 5：`Self impl I`（仅 #where；Self 是 reflect 内置变量，非关键字）
    if (allowMount && check(TokType::Identifier) && peek().lexeme == "Self" &&
        peekAt(1).type == TokType::Impl) {
        advance();                                   // Self
        advance();                                   // impl
        b.kind = Bound::Kind::Impl;
        b.selfTarget = true;
        // feature-24 批 3.5（裁定 ①）：接口名接受源码限定名 `alias.Interface`（同
        //   implInterface 的 impl 声明写法，DeclParser.cpp 的 MethodDecl 接收者段）。
        std::string ifaceName = consume(TokType::Identifier, "expected interface name after 'Self impl'").lexeme;
        while (match(TokType::Dot)) {
            auto& seg = consume(TokType::Identifier, "expected interface name after '.'");
            ifaceName += "." + seg.lexeme;
        }
        b.name = std::move(ifaceName);
        if (match(TokType::Less)) {                  // Self impl Iterator<int>
            // feature-21 Phase 7：保留实参（原先 parseType() 结果被丢弃）
            while (!check(TokType::Greater) && !atEnd()) {
                auto te = parseType();                   // 可能返回 nullptr（错误恢复路径）
                if (!te) break;                          // 停止收集，避免存入空 shared_ptr
                b.implArgs.push_back(std::shared_ptr<TypeExpr>(te.release()));
                if (!match(TokType::Comma)) break;
            }
            consume(TokType::Greater, "expected '>' after interface type arguments");
        }
        return b;
    }
    if (match(TokType::Impl)) {
        b.kind = Bound::Kind::Impl;
        // feature-24 批 3.5（裁定 ①）：`impl lib.Shape` / `impl lib.Shape<int>` 限定名
        //   （只认 '.' 链；`<...>` 实参逻辑仍作用在末段之后，保持不变）。
        std::string ifaceName = consume(TokType::Identifier, "expected interface name after 'impl'").lexeme;
        while (match(TokType::Dot)) {
            auto& seg = consume(TokType::Identifier, "expected interface name after '.'");
            ifaceName += "." + seg.lexeme;
        }
        b.name = std::move(ifaceName);
        if (match(TokType::Less)) {           // impl Iterator<int>
            // feature-21 Phase 7：保留实参（原先 parseType() 结果被丢弃）
            while (!check(TokType::Greater) && !atEnd()) {
                auto te = parseType();                   // 可能返回 nullptr（错误恢复路径）
                if (!te) break;                          // 停止收集，避免存入空 shared_ptr
                b.implArgs.push_back(std::shared_ptr<TypeExpr>(te.release()));
                if (!match(TokType::Comma)) break;
            }
            consume(TokType::Greater, "expected '>' after interface type arguments");
        }
        return b;
    }
    if (match(TokType::Throws)) {
        if (!allowMount)
            error("'throws' is only allowed in '#where' bounds");
        b.kind = Bound::Kind::Throws;
        return b;
    }
    if (check(TokType::Identifier) && peek().lexeme == "by") {
        advance();                            // by
        b.kind = Bound::Kind::By;
        match(TokType::Hash);                 // by #f
        b.name = consume(TokType::Identifier, "expected '#fun' name after 'by'").lexeme;
        return b;
    }
    if (match(TokType::LBrace)) {
        b.kind = Bound::Kind::Pack;
        do {
            if (check(TokType::LBrace))
                error("'{...}' cannot nest");        // Phase 5：禁嵌套（W15）
            b.pack.push_back(parseBound(allowMount));
        } while (match(TokType::Comma));
        consume(TokType::RBrace, "expected '}' after bound set");
        return b;
    }
    error("expected bound after ':' in 'where' clause");
    return b;
}

// feature-21 Phase 1（S4）：`where { T: impl X, U, fun }` / `#where { fun, method }`。
// §0.4：入口 consume(LBrace) 已消费。
std::unique_ptr<WhereClause> Parser::parseWhereClause(bool isMount) {
    auto wc = std::make_unique<WhereClause>();
    consume(TokType::LBrace, isMount ? "expected '{' in '#where' clause"
                                     : "expected '{' in 'where' clause");
    std::set<std::string> seenTargets;   // Phase 5：重复目标检测（W11）
    if (!check(TokType::RBrace)) {
        do {
            WhereItem it;
            if (!(check(TokType::Identifier) || isKeywordIdent(peek().type))) {
                error("expected constraint target in 'where' clause");
                break;
            }
            it.target = advance().lexeme;
            if (!seenTargets.insert(it.target).second)
                error(isMount ? "duplicate target '" + it.target + "' in '#where' clause"
                              : "duplicate target '" + it.target + "' in 'where' clause");
            if (match(TokType::Colon)) {
                it.bound = parseBound(isMount);
                it.hasBound = true;
            } else if (check(TokType::Impl) || check(TokType::Throws) ||
                (check(TokType::Identifier) && peek().lexeme == "by")
                       || check(TokType::LBrace)) {
                it.bound = parseBound(isMount);
                it.hasBound = true;
            }
            wc->items.push_back(std::move(it));
        } while (match(TokType::Comma));
    }
    consume(TokType::RBrace, "expected '}' after 'where' clause");
    return wc;
}

// feature-13 C0（2026-09-17）：软关键字判定 —— 当前 token 是 Identifier 且文本匹配。
// 与既有 `as` 的处理同款（DeclParser.cpp 的 parseImportDecl 内）。
bool Parser::peekSoftKeyword(const char* kw) {
    if (atEnd()) return false;
    const Token& t = peek();
    return t.type == TokType::Identifier && t.lexeme == kw;
}

// feature-13 C0：`module <ident>` 声明解析。
// 约束（§2.1）：文件首行、首个 import 之前；重复声明 → 错误。
// 缺失时回落文件 stem（由 ModuleManager 侧兜底，Parser 不负责）。
std::unique_ptr<ModuleDecl> Parser::parseModuleDecl() {
    auto tok = advance();   // 'module'（Identifier）
    auto decl = std::make_unique<ModuleDecl>();
    setNodePos(decl.get(), tok);

    // 位置约束：必须在任何 import/声明之前（seenImport_ 由 parseDecl 的 Import 分支置位；
    // 此处只需保证 module 自身不重复出现——重复由 ModuleManager 侧或本函数计数判定）
    if (seenImport_) {
        error("'module' declaration must appear before any import statement");
    }
    if (sawModuleDecl_) {
        error("duplicate 'module' declaration");
    }
    sawModuleDecl_ = true;

    if (!check(TokType::Identifier)) {
        error("expected module name after 'module'");
        return decl;
    }
    decl->name = advance().lexeme;
    match(TokType::Semicolon);
    return decl;
}

// feature-21 Phase 3（L1）：`fun f<T, U>` / `#fun g<T>` 名字后的可选泛型形参表。
// 非 '<' 起始 ⇒ 返回 false 且不消费 token（旧式声明零行为变化）。
bool Parser::parseOptionalTypeParams(std::vector<std::string>& out) {
    if (!check(TokType::Less)) return false;
    advance(); // <
    do {
        out.push_back(consume(TokType::Identifier,
                              "expected type parameter name").lexeme);
    } while (match(TokType::Comma));
    consume(TokType::Greater, "expected '>' after type parameters");
    return true;
}

// bug-126：返回类型里的隐式类型参数（规范 §5.6 / §5.7 的 make_mapper 形态）。
// 必须在 where 子句解析之后调用（C3 需要 where 目标集合）。
void Parser::collectImplicitTypeParams(std::unique_ptr<TypeExpr>& returnType,
                                       const WhereClause* where,
                                       std::vector<std::string>& out) {
    // C2：无 `where` 的声明保持现状 —— 否则 `-> Ponit` 这类拼错的类型名会被
    // 静默当成隐式类型参数，undefined type 诊断消失。
    if (!where || !returnType) return;

    // C3（后半）：`where { T impl Comparable }` 的目标集合。
    std::set<std::string> whereTargets;
    for (const auto& it : where->items)
        whereTargets.insert(it.target);

    // C4 + C1 + C3（前半）：递归扫描并按出现顺序追加（去重由 out 承担）。
    collectAndRewriteImplicitTypeParams(returnType, whereTargets, out);
}

std::unique_ptr<FunDecl> Parser::parseFunDecl() {
    auto tok = advance(); // fun
    auto decl = std::make_unique<FunDecl>();
    setNodePos(decl.get(), tok);

    auto& nameTok = consume(TokType::Identifier, "expected function name");
    decl->name = nameTok.lexeme;

    // .aurai 语法：fun path.new(...) / fun json.parse(...)
    // feature-21 Phase 5（R1，change.md §2.2）：`fun reflect.type` 的 `.type` 是 TokType::Type
    // ⇒ 成员名位置改用 consumeMemberName()（放行硬关键字 `type`）。
    if (match(TokType::Dot)) {
        auto& subName = consumeMemberName();
        decl->name = decl->name + "." + subName.lexeme;
    }

    // feature-21 Phase 3（L1）：可选显式泛型表 `fun id<T, U>(...)`。
    // 作用域覆盖参数/返回类型与函数体的解析（体内标注 T 同样解析为 GenericTypeRef）。
    parseOptionalTypeParams(decl->typeParams);
    [[maybe_unused]] TypeParamScope typeScope(*this, decl->typeParams);

    consume(TokType::LParen, "expected '(' after function name");
    if (!check(TokType::RParen)) {
        decl->params = parseParams();
    }
    consume(TokType::RParen, "expected ')' after parameters");
    if (peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'
        decl->where = parseWhereClause(false);
    }

    if (match(TokType::Throws)) decl->throws = true;

    if (match(TokType::Arrow)) {
        decl->returnType = parseType();
    }
    if (!decl->where && peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'
        decl->where = parseWhereClause(false);
    }

    // bug-126：`where` 与返回类型都解析完之后，补扫返回类型里的隐式类型参数。
    // 插入点必须在两个 where 分支之后（C3 需要 where 目标集合）。
    collectImplicitTypeParams(decl->returnType, decl->where.get(), decl->typeParams);
    // 补扫新增的名字对后续 body 的类型标注同样生效（与显式 `<T>` 同款表示）。
    activeTypeParams_ = decl->typeParams;

    // '...'：C++ 桥接标记（.aurai 声明文件用，aura 无实现 c++ 有实现）
    if (match(TokType::Ellipsis)) {
        decl->hasCppImpl = true;
    } else if (scanOnly_) {
        // feature-13 C2：声明级扫描模式 —— 跳过整个 body（消费 token，不建节点）。
        // 与 noBody_ 的区别：noBody_ 之后 token 停在 body 的 { 处（.aurai 路径）；
        // 此处必须把 body 消费掉，否则后续 parseDecl 从 body 内部继续 → 必然错位。
        // feature-13 C2：注册「本声明有实体 body」
        // （body 节点不建，但 FuncSkeleton.hasBody 需要这个信息）。
        decl->bodySkippedByScan = true;
        skipBlockTokens();
    } else if (!noBody_) {
        decl->body = parseBlock();
    }
    return decl;
}

std::unique_ptr<LetDecl> Parser::parseLetDecl() {
    return parseLetOrConstDeclBody<LetDecl>(advance(), "let");
}

std::unique_ptr<ConstDecl> Parser::parseConstDecl() {
    return parseLetOrConstDeclBody<ConstDecl>(advance(), "const");
}

std::unique_ptr<TypeDecl> Parser::parseTypeDecl() {
    auto tok = advance(); // type
    auto decl = std::make_unique<TypeDecl>();
    setNodePos(decl.get(), tok);

    auto& nameTok = consume(TokType::Identifier, "expected type name after 'type'");
    decl->name = nameTok.lexeme;

    // 泛型参数：type Name<T> 或 type Name<A, B>
    if (match(TokType::Less)) {
        do {
            auto& tp = consume(TokType::Identifier, "expected type parameter name");
            decl->typeParams.push_back(tp.lexeme);
        } while (match(TokType::Comma));
        consume(TokType::Greater, "expected '>' after type parameters");
    }
    if (peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'
        decl->where = parseWhereClause(false);
    }

    // .aurai 模式下：type Name 可作为前向声明（无 = TypeExpr）
    //
    // feature-13 C2（第二轮修正）：扫描态（scanOnly_）同样允许「无 = 的 type」。
    // 理由：声明级扫描面向的是「一个模块文件的声明骨架」，而
    // .aurai 声明文件（如 builtins/path.aurai 的 type Path）同样是模块文件。
    // 扫描若不接受这一形态，就会在 .aurai 上报错，而 C3 合并阶段
    // 正是要把 .aura 与 .aurai 放到同一套骨架里比对。
    // 注意：这里只放宽「无 = 也合法」，不改完整解析路径（noBody_）的行为。
    if (noBody_ || scanOnly_) {
        if (match(TokType::Assign)) {
            decl->type = parseType();
        }
        // 否则只是前向声明，不赋值 type 字段
        match(TokType::Semicolon);
        return decl;
    }

    consume(TokType::Assign, "expected '=' in type declaration");
    decl->type = parseType();
    match(TokType::Semicolon);
    return decl;
}

std::unique_ptr<TypeDecl> Parser::parseEnumDecl() {
    // 入口前提（由 parseDecl 的软关键字分支保证）：当前 token = Identifier("enum")，
    // 下一个 token = TokType::Type。下方 advance() 吃掉的是【标识符 enum】（不是关键字 token）。
    auto tok = advance(); // enum（Identifier；软关键字，A4）
    consume(TokType::Type, "expected 'type' after 'enum'");   // 防御性复查（正常恒成立）

    auto decl = std::make_unique<TypeDecl>();
    setNodePos(decl.get(), tok);

    auto& nameTok = consume(TokType::Identifier, "expected enum type name");
    decl->name = nameTok.lexeme;

    auto body = std::make_unique<EnumTypeExpr>();
    setNodePos(body.get(), nameTok);

    // [<绑定类型>]：统一用 parseType()（形态 2 的具体类型与形态 3 的 <T> 语法同形，语义留给 Sema）
    // ⚠️ 不填 decl->typeParams（enum 不参与泛型注册，见 §4.4-④）
    if (match(TokType::Less)) {
        do {
            body->bindingTypes.push_back(parseType());
        } while (match(TokType::Comma));
        consume(TokType::Greater, "expected '>' after enum type binding");
    }

    // .aurai（noBody_）/ 声明级扫描（scanOnly_）：允许 `enum type X` 前向声明（无 '='），
    // 与 parseTypeDecl 的既有放宽（src/Parser/DeclParser.cpp:152–159）同口径
    if ((noBody_ || scanOnly_) && !check(TokType::Assign)) {
        decl->type = std::move(body);
        match(TokType::Semicolon);
        return decl;
    }

    consume(TokType::Assign, "expected '=' in enum declaration");
    consume(TokType::LBrace, "expected '{' after '=' in enum declaration");

    // ⚠️ 不要照抄 TypeParser.cpp:57–66 的 do{...}while(match(Comma))——那里尾随逗号会报错；
    //    本处：',' 必需、尾随逗号允许、缺逗号 ⇒ break 后由 consume(RBrace) 报干净错误
    while (!check(TokType::RBrace) && !atEnd()) {
        EnumVariantDecl v;
        auto& vTok = consume(TokType::Identifier, "expected variant name in enum");
        v.name = vTok.lexeme;
        v.line = vTok.line;
        v.col  = vTok.col;
        if (match(TokType::Assign)) v.value = parseExpr();   // 值可以是任意表达式，语义由 Sema 拦截
        body->variants.push_back(std::move(v));
        if (!match(TokType::Comma)) break;
    }

    consume(TokType::RBrace, "expected '}' after enum body");
    decl->type = std::move(body);
    match(TokType::Semicolon);
    return decl;
}

std::unique_ptr<InterfaceDecl> Parser::parseInterfaceDecl() {
    auto tok = advance(); // interface
    auto decl = std::make_unique<InterfaceDecl>();
    setNodePos(decl.get(), tok);

    auto& nameTok = consume(TokType::Identifier, "expected interface name");
    decl->name = nameTok.lexeme;

    // 泛型参数：interface Iterator<T> / interface Comparable<T>
    if (match(TokType::Less)) {
        do {
            auto& tp = consume(TokType::Identifier, "expected type parameter in interface");
            decl->typeParams.push_back(tp.lexeme);
        } while (match(TokType::Comma));
        consume(TokType::Greater, "expected '>' after interface type parameters");
    }
    if (peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'
        decl->where = parseWhereClause(false);
    }

    consume(TokType::LBrace, "expected '{' after interface name");

    while (!check(TokType::RBrace) && !atEnd()) {
        // 错误恢复：当前 token 不是方法名（Identifier）时，跳过到下一个方法名或 '}'，
        // 避免 consume 报错不前进导致的死循环
        if (!check(TokType::Identifier)) {
            error("expected method name in interface");
            while (!atEnd() && !check(TokType::RBrace) && !check(TokType::Identifier)) {
                advance();
            }
            continue;
        }
        decl->methods.push_back(parseInterfaceMethodSig());
    }

    consume(TokType::RBrace, "expected '}' after interface body");
    return decl;
}

std::unique_ptr<MethodDecl> Parser::parseMethodDecl() {
    auto tok = advance(); // fun
    auto decl = std::make_unique<MethodDecl>();
    setNodePos(decl.get(), tok);

    consume(TokType::LParen, "expected '(' for receiver");
    auto& recvName = consume(TokType::Identifier, "expected receiver name");
    decl->receiverName = recvName.lexeme;
    // feature-21 Phase 1（S5）：编译期方法 `fun (self #Command) run()`（§3.12）
    bool hashRecv = match(TokType::Hash);
    auto& recvType = consume(TokType::Identifier,
                             hashRecv ? "expected type name after '#' in receiver"
                                      : "expected receiver type");
    decl->receiverType = (hashRecv ? "#" : "") + recvType.lexeme;

    // 泛型接收者类型参数：fun (self Stack<T>) 中的 <T>
    //
    // ============================================================
    // bug-198（批 16）：`fun (self Stack<Array<int>>) m()` ⇒ 修前报 **8 条**（1 根因 + 7 级联），
    //   用户完全看不懂。
    //
    // 语义定论（笔记 §0，业主 2026-12-13 裁定）：
    //   `Stack<Array<int>>` 字面意思是「只给**这一个特化**写 `m`」——Aura 从未设计
    //   「单方法特化」（Rust 有 concrete impl，C++ 只能特化整个类型，Swift 用 where 约束）。
    //   ⇒ **不支持，也不该支持**。写这种代码的人 99% 是误以为「要把类型写具体」。
    //   所以本段的价值不是「拦住非法输入」，而是**把用户引导到 `Stack<T>`**。
    //
    // 根因：`consume(TokType::Identifier)` / `consume(TokType::Greater)` 失败**只记诊断、
    //   不中断**，于是拿错位的 token 一路往下猜（方法名 / 参数表 / 方法体各报一条）⇒ 级联。
    //   项目已有 `Parser::synchronize()`（Parser.cpp:85），但 `parse()`（:127-133）自带的
    //   恢复链只在 `parseDecl()` 返回 nullptr 时生效；而 `parseAurai()`（:141-151）**没有**
    //   nullptr 恢复分支 ⇒ 若这里直接 `return nullptr` 且 token 未前进，`.aurai` 解析会**死循环**。
    //   ⇒ 采用「报一条 + 吞掉整个 `<...>`（含嵌套）+ 继续正常解析」：token **必然前进**，
    //     本条声明仍能解析完，既不级联也不影响任何恢复机制。
    //
    // ⚠️ 只改**这一段**。紧随其后的 `impl` 分支（下一个 `match(TokType::Less)`）是
    //   **接口的类型实参**，**允许具体类型**（`fun (self Point impl Comparable<Point>)`、
    //   `builtins/path.aurai` 的 `fun (self Path impl Stringer)`）⇒ 那里一个字都不能动。
    // ============================================================
    if (match(TokType::Less)) {
        bool wellFormed = true;
        do {
            if (!check(TokType::Identifier)) { wellFormed = false; break; }
            auto& tp = advance();
            decl->receiverTypeArgs.push_back(tp.lexeme);
        } while (match(TokType::Comma));
        // 拿到名字后若不是 `,`/`>`（典型：`Array<int>` 的 `<`）⇒ 嵌套/畸形实参
        if (wellFormed && !check(TokType::Greater)) wellFormed = false;
        if (!wellFormed) {
            // 一条**可执行**的建议：直接告诉用户该写什么（而不是「语法不合规」）
            error("receiver type arguments must be type parameter names (e.g. '"
                  + decl->receiverType + "<T>'), not a concrete type; write '"
                  + decl->receiverType + "<T>' to define a method for all '"
                  + decl->receiverType + "' instantiations");
            // 吞到与本 receiver 的 `<` 配对的那个 `>`（含嵌套层数），保证不再级联；
            // 遇 `)` / `{` / `;` 也停（畸形输入如漏写 `>`，让既有的 `consume(RParen)` 报）
            int depth = 1;                      // 进入时已消费外层 `<`
            while (!atEnd()) {
                if (check(TokType::Less)) { ++depth; advance(); }
                else if (check(TokType::Greater)) {
                    --depth; advance();
                    if (depth == 0) break;
                }
                else if (check(TokType::RParen) || check(TokType::LBrace) || check(TokType::Semicolon)) {
                    break;                      // 不吞过接收者边界
                }
                else advance();
            }
            // 别把半截名字留给 Sema —— 否则 bug-197 会再报一条
            // `method receiver must be ... not an instantiation ('Stack<Array>')` ⇒ 2 条。
            decl->receiverTypeArgs.clear();
        } else {
            advance();                          // 消费配对的 '>'
        }
    }

    // 接口实现声明：fun (self User impl Greetable) greet() -> string
    // impl 位于接收者类型之后、')' 之前；泛型接口可带类型实参：
    // fun (self Point impl Comparable<Point>) cmp(other: Point) -> int
    if (match(TokType::Impl)) {
        auto& implTok = consume(TokType::Identifier, "expected interface name after 'impl'");
        std::string ifaceName = implTok.lexeme;
        // bug-209：接口名接受源码限定名 `alias.Interface`（同类型位置的点号链，
        //   TypeParser.cpp:132-136）。规范形态 = 源码限定名（`lib.Shape`），与 Sema
        //   importExports 的符号名 / InterfaceSemType::name 逐字同构；Sema/CodeGen 侧
        //   的模块段对齐与适配器名皆按该形态处理。
        while (match(TokType::Dot)) {
            auto& seg = consume(TokType::Identifier, "expected interface name after '.'");
            ifaceName += "." + seg.lexeme;
        }
        decl->implInterface = std::move(ifaceName);
        if (match(TokType::Less)) {
            do {
                decl->implTypeArgs.push_back(parseType());
            } while (match(TokType::Comma));
            consume(TokType::Greater, "expected '>' after interface type arguments");
        }
    }

    consume(TokType::RParen, "expected ')' after receiver");

    // feature-21 Phase 5（R1，change.md §2.2）：方法名位置改用 consumeMemberName()
    // ⇒ `fun (self Field) type()` / `fun (self Any) type()` 的 `type` 可解析。
    auto& nameTok = consumeMemberName();
    decl->name = nameTok.lexeme;

    // 构造函数：方法名与接收者类型名相同
    if (decl->name == decl->receiverType) {
        decl->isConstructor = true;
    }

    // bug-161（2026-12-12）：**方法自己的**显式泛型表 `fun (self Box) m<T, U>(...)`。
    //   与函数侧（本文件 :742-745）逐字同构：解析 `typeParams` + 用 `TypeParamScope`
    //   让参数/返回类型/方法体里的 T 都解析成 `GenericTypeRef`，而非被当成未定义类型。
    //   ⚠️ 与接收者泛型（`receiverTypeArgs`，来自 `fun (self Stack<T>)`）是两个独立集合：
    //      `fun (self Stack<T>) m<U>` 两处都生效，T 由接收者引入、U 由方法引入。
    //   ⚠️ 构造函数不受影响：`Box(` 当前位置不是 `<`，`parseOptionalTypeParams` 直接返回。
    parseOptionalTypeParams(decl->typeParams);
    [[maybe_unused]] TypeParamScope methodTypeScope(*this, decl->typeParams);

    consume(TokType::LParen, "expected '(' after method name");
    if (!check(TokType::RParen)) {
        decl->params = parseParams();
    }
    consume(TokType::RParen, "expected ')' after parameters");
    if (peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'
        decl->where = parseWhereClause(false);
    }

    if (match(TokType::Throws)) decl->throws = true;

    if (match(TokType::Arrow)) {
        decl->returnType = parseType();
    }
    if (!decl->where && peekSoftKeyword("where") && peekNext().type == TokType::LBrace) {
        advance(); // 'where'
        decl->where = parseWhereClause(false);
    }

    // '...'：C++ 桥接标记（.aurai 声明文件用，aura 无实现 c++ 有实现）
    if (match(TokType::Ellipsis)) {
        decl->hasCppImpl = true;
    } else if (scanOnly_) {
        // feature-13 C2：声明级扫描模式 —— 跳过整个方法体（同 parseFunDecl）
        // feature-13 C2：同 parseFunDecl，记录实体 body 存在。
        decl->bodySkippedByScan = true;
        skipBlockTokens();
    } else if (!noBody_) {
        decl->body = parseBlock();
    }
    return decl;
}

std::unique_ptr<ImportDecl> Parser::parseImportDecl() {
    auto tok = advance(); // import
    auto decl = std::make_unique<ImportDecl>();
    setNodePos(decl.get(), tok);

    if (check(TokType::StringLiteral)) {
        // import "path/to/module.aura"  或  import "path" as alias
        auto& strTok = consume(TokType::StringLiteral, "expected string literal after 'import'");
        if (auto* s = std::get_if<std::string>(&strTok.literal)) {
            decl->path = *s;
        } else {
            decl->path = strTok.lexeme;
        }
        decl->isBuiltin = false;
    } else if (check(TokType::Identifier)) {
        // import path 或 import json as j  (内置模块/外部包)
        decl->path = advance().lexeme;
        decl->isBuiltin = true;
    } else {
        error("expected string literal or identifier after 'import'");
        return decl;
    }

    // 可选的 as 别名
    if (check(TokType::Identifier) && peek().lexeme == "as") {
        advance(); // skip "as"
        if (check(TokType::Identifier)) {
            decl->alias = advance().lexeme;
        } else {
            error("expected identifier after 'as'");
        }
    }

    match(TokType::Semicolon);
    return decl;
}

} // namespace Aura

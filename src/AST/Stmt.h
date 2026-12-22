#pragma once

#include "ASTNode.h"
#include "Expr.h"
#include "Type.h"
#include <memory>
#include <ostream>
#include <string>
#include <vector>

namespace Aura {

// ============================================================
// 辅助：深拷贝 Param
// ============================================================
struct Param {
    std::string name;
    std::unique_ptr<TypeExpr> type;
    std::unique_ptr<ASTNode> defaultExpr;  // 默认值表达式（nullptr = 无默认值）
};

inline Param cloneParam(const Param& p) {
    Param r;
    r.name = p.name;
    if (p.type) r.type.reset(static_cast<TypeExpr*>(p.type->clone().release()));
    if (p.defaultExpr) r.defaultExpr = p.defaultExpr->clone();
    return r;
}

// ============================================================
// Pattern ─ match 模式
// ============================================================
struct Pattern {
    virtual ~Pattern() = default;
    virtual void print(std::ostream& os, int indent) const = 0;
    [[nodiscard]] virtual std::unique_ptr<Pattern> clone() const = 0;
};

struct TypePattern final : Pattern {
    std::string typeName;
    std::string varName;
    // N-29（FC4-6）：泛型类型模式的类型 AST（如 `Optional<int>` / `Optional<Optional<int>>`）。
    //   仅当类型带 `<...>` 泛型实参时非空；typeName 仍存基名（裸变体/旧逻辑的消费面不变）。
    //   解析复用 TypeParser 的 parseTypeArgList/parseType（不另造泛型解析器）。
    std::unique_ptr<TypeExpr> typeExpr;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<Pattern> clone() const override {
        auto n = std::make_unique<TypePattern>();
        n->typeName = typeName; n->varName = varName;
        if (typeExpr) n->typeExpr.reset(dynamic_cast<TypeExpr*>(typeExpr->clone().release()));
        return n;
    }
};

struct ConstantPattern final : Pattern {
    std::unique_ptr<ASTNode> value;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<Pattern> clone() const override {
        auto n = std::make_unique<ConstantPattern>();
        n->value = value ? value->clone() : nullptr;
        return n;
    }
};

struct WildcardPattern final : Pattern {
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<Pattern> clone() const override {
        return std::make_unique<WildcardPattern>();
    }
};

// P5：`|` 分组模式（Rust 风格，C++ switch 多 case 合并语义）
// 仅常量模式允许分组（Parser 拦截类型模式分组），语义 = 任一 alt 匹配即命中
struct GroupPattern final : Pattern {
    std::vector<std::unique_ptr<Pattern>> alts;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<Pattern> clone() const override {
        auto n = std::make_unique<GroupPattern>();
        for (auto& a : alts) n->alts.push_back(a ? a->clone() : nullptr);
        return n;
    }
};

// ============================================================
// Stmt ─ 语句节点
// ============================================================

struct Stmt : ASTNode { };

struct ExprStmt final : Stmt {
    std::unique_ptr<ASTNode> expr;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ExprStmt>();
        n->expr = expr ? expr->clone() : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct BlockStmt final : Stmt {
    std::vector<std::unique_ptr<Stmt>> stmts;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<BlockStmt>();
        for (auto& s : stmts) {
            if (s) n->stmts.emplace_back(dynamic_cast<Stmt*>(s->clone().release()));
            else n->stmts.push_back(nullptr);
        }
        n->line = line; n->col = col;
        return n;
    }
};

// feature-21：`#{ ... }` 编译期求值块（表达式位置）
struct EvalBlockExpr final : ASTNode {
    std::unique_ptr<BlockStmt> block;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<EvalBlockExpr>();
        if (block) n->block.reset(static_cast<BlockStmt*>(block->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

// feature-21：`Aura { ... }` 引述（注解器用；Phase 1 只解析）
struct QuoteExpr final : ASTNode {
    std::unique_ptr<BlockStmt> block;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<QuoteExpr>();
        if (block) n->block.reset(static_cast<BlockStmt*>(block->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

// feature-21 Phase 6（R4/戊）：语句位 `#c`（c = #make()）的占位。
// ExpandConst 产出、AnnotatePass 求值后原地铺开语句。
struct CodeSpliceStmt final : Stmt {
    std::unique_ptr<ASTNode> value;   // 待求值的 `#make()` 表达式（克隆）

    void print(std::ostream& os, int indent) const override;   // 实现在 ASTPrinter.cpp
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<CodeSpliceStmt>();
        if (value) n->value = value->clone();
        n->line = line; n->col = col;
        return n;
    }
};

struct ReturnStmt final : Stmt {
    std::unique_ptr<ASTNode> expr;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ReturnStmt>();
        n->expr = expr ? expr->clone() : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct ThrowStmt final : Stmt {
    std::unique_ptr<ASTNode> expr;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ThrowStmt>();
        n->expr = expr ? expr->clone() : nullptr;
        n->line = line; n->col = col;
        return n;
    }
};

struct ElseIfBranch {
    std::unique_ptr<ASTNode> condition;
    std::unique_ptr<BlockStmt> body;
    void print(std::ostream& os, int indent) const;
};

struct IfStmt final : Stmt {
    std::unique_ptr<ASTNode> condition;
    std::unique_ptr<BlockStmt> thenBranch;
    std::vector<ElseIfBranch> elseIfs;
    std::unique_ptr<BlockStmt> elseBranch;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<IfStmt>();
        n->condition = condition ? condition->clone() : nullptr;
        if (thenBranch) n->thenBranch.reset(static_cast<BlockStmt*>(thenBranch->clone().release()));
        for (auto& ei : elseIfs) {
            ElseIfBranch b;
            b.condition = ei.condition ? ei.condition->clone() : nullptr;
            if (ei.body) b.body.reset(static_cast<BlockStmt*>(ei.body->clone().release()));
            n->elseIfs.push_back(std::move(b));
        }
        if (elseBranch) n->elseBranch.reset(static_cast<BlockStmt*>(elseBranch->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

struct WhileStmt final : Stmt {
    std::unique_ptr<ASTNode> condition;
    std::unique_ptr<BlockStmt> body;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<WhileStmt>();
        n->condition = condition ? condition->clone() : nullptr;
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

struct LoopStmt final : Stmt {
    std::unique_ptr<BlockStmt> body;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<LoopStmt>();
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

struct ForStmt final : Stmt {
    std::string itemName;
    std::unique_ptr<ASTNode> iterable;
    std::unique_ptr<BlockStmt> body;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ForStmt>();
        n->itemName = itemName;
        n->iterable = iterable ? iterable->clone() : nullptr;
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

struct BreakStmt final : Stmt {
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<BreakStmt>();
        n->line = line; n->col = col;
        return n;
    }
};

struct ContinueStmt final : Stmt {
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ContinueStmt>();
        n->line = line; n->col = col;
        return n;
    }
};

struct TryCatchStmt final : Stmt {
    std::unique_ptr<BlockStmt> tryBody;
    std::string catchVar;
    std::unique_ptr<BlockStmt> catchBody;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<TryCatchStmt>();
        if (tryBody) n->tryBody.reset(static_cast<BlockStmt*>(tryBody->clone().release()));
        n->catchVar = catchVar;
        if (catchBody) n->catchBody.reset(static_cast<BlockStmt*>(catchBody->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

struct SyncStmt final : Stmt {
    std::unique_ptr<BlockStmt> body;
    std::unique_ptr<ASTNode> maxExpr;  // 可选：sync(max=N) 中的 N 表达式
    bool isThread = false;             // true 表示 sync thread（多线程），false 表示 sync（协程）
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<SyncStmt>();
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        if (maxExpr) n->maxExpr = maxExpr->clone();
        n->isThread = isThread;
        n->line = line; n->col = col;
        return n;
    }
};

// lock (e1, e2, ...) { body } — 锁块语句
// v1.0: 单锁 Mutex；v1.1: RWMutex/Once；v1.2: 多锁列表
// lockExprs 至少 1 个；多锁时由 CodeGen 运行时排序后加锁，避免锁序反转死锁
struct LockStmt final : Stmt {
    std::vector<std::unique_ptr<ASTNode>> lockExprs;  // v1.2：单锁→多锁列表
    std::unique_ptr<BlockStmt> body;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<LockStmt>();
        for (auto& e : lockExprs) n->lockExprs.push_back(e ? e->clone() : nullptr);
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

struct SpawnStmt final : Stmt {
    std::vector<Param> params;                     // 闭包形态：spawn 参数列表（显式传参）
    std::vector<std::unique_ptr<ASTNode>> args;    // 闭包形态：可选的显式实参（异名时使用）
    std::vector<std::unique_ptr<Stmt>> body;       // 闭包形态：语句体
    std::unique_ptr<ASTNode> callExpr;             // 调用形态：spawn func(args) / spawn obj.method(args)
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<SpawnStmt>();
        for (auto& p : params) {
            Param cp;
            cp.name = p.name;
            if (p.type) cp.type.reset(static_cast<TypeExpr*>(p.type->clone().release()));
            n->params.push_back(std::move(cp));
        }
        for (auto& a : args)
            n->args.emplace_back(a->clone());
        for (auto& s : body) {
            if (s) n->body.emplace_back(static_cast<Stmt*>(s->clone().release()));
            else n->body.push_back(nullptr);
        }
        if (callExpr) n->callExpr = callExpr->clone();
        n->line = line; n->col = col;
        return n;
    }
};

// sync for — 并行迭代器语法糖
struct SyncForStmt final : Stmt {
    std::unique_ptr<ASTNode> maxExpr;  // 可选：sync for(max=N) 中的 N
    std::string itemName;
    std::unique_ptr<ASTNode> iterable;
    std::unique_ptr<BlockStmt> body;
    bool isThread = false;             // true 表示 sync thread for（多线程），false 表示 sync for（协程）
    // Scheme B 批 2（2026-12-12）：**需要引用捕获的外层值类型变量名**（Sema 填，CodeGen 读）。
    //   背景：`sync for` 展开成 `sync { for … { addTask([](auto v){body}(v)) } }` —— 自由变量
    //   作为 lambda **形参按值**传入 ⇒ 体内对外层值类型变量（int/bool/float/enum）的写只改副本。
    //   Sema 的 `checkSyncForOuterValueWrite` 原来直接**报错拒绝**；本批改为把这些变量名记在
    //   这里，CodeGen 对它们改用**引用形参**（`auto& v` + 实参直接传 `v`）⇒ 写真实传播。
    //   ⚠️ `mutable`：Sema 的检查函数签名是 `const SyncForStmt&`（与其它 check* 一致），
    //      与 `TypeExpr::inferredType` 的回填同款「分析期写回」模式。
    //   ⚠️ 只对**协程版**（isThread == false）填；线程版（sync thread for）语义不同（真线程，
    //      引用跨线程逃逸 ⇒ 仍是值捕获），Sema 在该分支直接 return。
    mutable std::vector<std::string> refCaptureVars;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<SyncForStmt>();
        if (maxExpr) n->maxExpr = maxExpr->clone();
        n->itemName = itemName;
        n->iterable = iterable ? iterable->clone() : nullptr;
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        n->isThread = isThread;
        n->refCaptureVars = refCaptureVars;
        n->line = line; n->col = col;
        return n;
    }
};

struct MatchCase {
    std::unique_ptr<Pattern> pattern;
    std::unique_ptr<ASTNode> body;
    void print(std::ostream& os, int indent) const;
};

struct MatchStmt final : Stmt {
    std::unique_ptr<ASTNode> expr;
    std::vector<MatchCase> cases;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MatchStmt>();
        n->expr = expr ? expr->clone() : nullptr;
        for (auto& c : cases) {
            MatchCase mc;
            mc.pattern = c.pattern ? c.pattern->clone() : nullptr;
            mc.body    = c.body    ? c.body->clone()    : nullptr;
            n->cases.push_back(std::move(mc));
        }
        n->line = line; n->col = col;
        return n;
    }
};

// ============================================================
// feature-21：where / #where 约束（Phase 1 只解析，不校验）
// ============================================================
struct Bound {
    enum class Kind { Impl, By, Throws, Pack };
    Kind kind = Kind::Impl;
    std::string name;            // Impl: 接口名；By: #fun 名
    std::vector<Bound> pack;     // Pack（不嵌套）
    bool selfTarget = false;     // Phase 5：`Self impl I`（Kind::Impl 时有效；Self 不是关键字）
    // feature-21 Phase 7：`impl Iterator<int>` 的接口泛型实参。
    // 用 shared_ptr：Bound 是**值语义**（无 clone），WhereClause 有 3 处
    // `std::make_unique<WhereClause>(*x)` 拷贝（Stmt.h:406/442/462）——unique_ptr 会让
    // 这 3 处编译失败；Decl::clone() 后与克隆体共享 TypeExpr 节点（只读，安全）。
    std::vector<std::shared_ptr<TypeExpr>> implArgs;
};

struct WhereItem {
    std::string target;          // T / U / Self / fun / method / type / interface
    bool hasBound = false;       // `#where { fun, method }` 允许只有目标
    Bound bound;
};

struct WhereClause { std::vector<WhereItem> items; };
// 顶层逗号语义由挂载点决定：`where` = AND（§5.4）、`#where` = OR（§6.4）。

// ============================================================
// Decl ─ 声明节点
// ============================================================

struct Decl : Stmt {
    bool isPublic = false;  // Phase B
    // feature-21：挂载前缀（#X{...} / #X(...)），贴在声明上；Phase 1 不解释
    std::vector<std::unique_ptr<ASTNode>> metaPrefixes;
    // feature-21：`where` 子句（外审 F-2）——提升到基类，四类声明共用：
    // FunDecl / TypeDecl / InterfaceDecl / MethodDecl；`MetaTypeDecl` 亦继承。
    std::unique_ptr<WhereClause> where;

    void cloneCommonTo(Decl& n) const {
        for (auto& p : metaPrefixes)
            n.metaPrefixes.push_back(p ? p->clone() : nullptr);
        if (where) n.where = std::make_unique<WhereClause>(*where);
    }
};

struct FunDecl final : Decl {
    std::string name;
    // feature-21 Phase 3（L1）：`fun f<T, U>` 的显式泛型名（可省略）。
    // 省略时由签名中的旧式 `<T>` 占位符收集（见 DeclChecker 的 FunDecl 分支）；
    // 旧式声明恒为空 ⇒ 既有行为逐字不变。
    std::vector<std::string> typeParams;
    std::vector<Param> params;
    bool throws = false;
    std::unique_ptr<TypeExpr> returnType;
    std::unique_ptr<BlockStmt> body;
    bool hasCppImpl = false;    // '...'：aura 无实现，c++ 有实现（.aurai 声明文件用）
    // feature-13 C2：声明级扫描（parseDeclarationsOnly）专用。
    // 扫描态下 body 被「跳配对」消费掉、不建节点（body 恒为 nullptr），
    // 但声明骨架仍需知道「源码里到底有没有实体 body」（FuncSkeleton.hasBody）。
    // 故由扫描路径置位；完整解析路径不读不写 → 既有行为逐字不变。
    bool bodySkippedByScan = false;
    // feature-21：编译期函数（#fun）与挂载约束（#where）
    bool isComptime = false;
    std::unique_ptr<WhereClause> mountWhere;   // #where（OR）
    // `where`（AND）继承自 Decl
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<FunDecl>();
        n->name = name;
        n->typeParams = typeParams;
        for (auto& p : params) n->params.push_back(cloneParam(p));
        n->throws = throws;
        if (returnType) n->returnType.reset(static_cast<TypeExpr*>(returnType->clone().release()));
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        n->hasCppImpl = hasCppImpl;
        n->bodySkippedByScan = bodySkippedByScan;
        n->isComptime = isComptime;
        if (mountWhere) n->mountWhere = std::make_unique<WhereClause>(*mountWhere);
        cloneCommonTo(*n);
        n->isPublic = isPublic;
        n->line = line; n->col = col;
        return n;
    }
};

// #type Name<T>? where? #where? = { field: T = default, ... }
struct MetaTypeDecl final : Decl {
    std::string name;
    std::vector<std::string> typeParams;
    std::unique_ptr<WhereClause> mountWhere;   // #where（OR）；`where`（AND）继承自 Decl
    std::vector<Param> fields;       // 复用 Param{name, type, defaultExpr}

    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MetaTypeDecl>();
        n->name = name;
        n->typeParams = typeParams;
        if (mountWhere) n->mountWhere = std::make_unique<WhereClause>(*mountWhere);
        for (auto& f : fields) n->fields.push_back(cloneParam(f));
        n->isPublic = isPublic;
        cloneCommonTo(*n);
        n->line = line; n->col = col;
        return n;
    }
};

// #const Name = expr（宏名；无类型）
struct HashConstDecl final : Decl {
    std::string name;
    std::unique_ptr<ASTNode> value;
    std::string originFile;   // feature-21 Phase 2 新增：定义处源文件（绝对路径，D7）

    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<HashConstDecl>();
        n->name = name;
        if (value) n->value = value->clone();
        n->originFile = originFile;
        n->isPublic = isPublic;
        cloneCommonTo(*n);
        n->line = line; n->col = col;
        return n;
    }
};

// ============================================================
// feature-21 Phase 2：裸 `#name`（D2）
// 展开期按绑定值的节点类型分类（D3）：QuoteExpr ⇒ 拼接；MetaConstruct ⇒ 挂载；
// MetaCall ⇒ 织入（Phase 6，本阶段报错）；其它 ⇒ 错误。
// ============================================================

// 声明位/语句位的单个裸 `#name`。
struct UnquoteItem final : Decl {
    std::string name;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<UnquoteItem>();
        n->name = name;
        n->isPublic = isPublic;
        cloneCommonTo(*n);
        n->line = line; n->col = col;
        return n;
    }
};

// 声明位的独立 unquote 组（parseDecl 在「只有裸名前缀、后面没有声明」时返回）。
// 展开期把它替换成各 QuoteExpr 的声明列表（change.md §3.4.5）。
struct UnquoteGroup final : Decl {
    std::vector<std::unique_ptr<UnquoteItem>> items;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<UnquoteGroup>();
        for (auto& it : items)
            n->items.emplace_back(static_cast<UnquoteItem*>(it->clone().release()));
        n->isPublic = isPublic;
        cloneCommonTo(*n);
        n->line = line; n->col = col;
        return n;
    }
};

struct LetDecl final : Decl {
    std::string name;
    std::vector<std::string> names;   // 解构多名字（names.size()>1 时有效；单名保持 name 字段）
    std::unique_ptr<TypeExpr> type;
    std::unique_ptr<ASTNode> initializer;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<LetDecl>();
        n->name = name;
        n->names = names;
        if (type) n->type.reset(static_cast<TypeExpr*>(type->clone().release()));
        n->initializer = initializer ? initializer->clone() : nullptr;
        cloneCommonTo(*n);
        n->isPublic = isPublic;
        n->line = line; n->col = col;
        return n;
    }
};

struct ConstDecl final : Decl {
    std::string name;
    std::vector<std::string> names;   // 解构多名字（names.size()>1 时有效；单名保持 name 字段）
    std::unique_ptr<TypeExpr> type;
    std::unique_ptr<ASTNode> initializer;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ConstDecl>();
        n->name = name;
        n->names = names;
        if (type) n->type.reset(static_cast<TypeExpr*>(type->clone().release()));
        n->initializer = initializer ? initializer->clone() : nullptr;
        cloneCommonTo(*n);
        n->isPublic = isPublic;
        n->line = line; n->col = col;
        return n;
    }
};

struct TypeDecl final : Decl {
    std::string name;
    std::vector<std::string> typeParams; // 泛型参数名（如 <T> 或 <A, B>）
    std::unique_ptr<TypeExpr> type;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<TypeDecl>();
        n->name = name;
        n->typeParams = typeParams;
        if (type) n->type.reset(static_cast<TypeExpr*>(type->clone().release()));
        cloneCommonTo(*n);
        n->isPublic = isPublic;
        n->line = line; n->col = col;
        return n;
    }
};

struct InterfaceMethodSig {
    // 接口方法三种形态（声明时确定）
    enum class BodyKind { Pure,          // 纯虚：record 必须实现
                          DefaultAura,   // Aura 默认实现（{ body }，如 Comparable 六符号）
                          CppBridge };   // C++ 桥接（...，aura 无实现 c++ 有实现）
    std::string name;
    std::vector<Param> params;
    bool throws = false;
    std::unique_ptr<TypeExpr> returnType;
    std::unique_ptr<BlockStmt> defaultBody;   // 非空 = DefaultAura
    BodyKind bodyKind = BodyKind::Pure;       // CppBridge 时 defaultBody 为空
};

struct InterfaceDecl final : Decl {
    std::string name;
    std::vector<std::string> typeParams;          // 泛型参数（如 Iterator<T> 的 T）
    std::vector<InterfaceMethodSig> methods;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<InterfaceDecl>();
        n->name = name;
        n->typeParams = typeParams;
        for (auto& m : methods) {
            InterfaceMethodSig sig;
            sig.name   = m.name;
            for (auto& p : m.params) sig.params.push_back(cloneParam(p));
            sig.throws = m.throws;
            sig.bodyKind = m.bodyKind;   // 必须复制：CppBridge（...）标记决定 Sema 豁免
            if (m.returnType) sig.returnType.reset(static_cast<TypeExpr*>(m.returnType->clone().release()));
            if (m.defaultBody) sig.defaultBody.reset(static_cast<BlockStmt*>(m.defaultBody->clone().release()));
            n->methods.push_back(std::move(sig));
        }
        cloneCommonTo(*n);
        n->isPublic = isPublic;
        n->line = line; n->col = col;
        return n;
    }
};

struct ImportDecl final : Decl {
    std::string path;       // 导入路径（用户模块用文件路径，内置模块用标识符名）
    std::string alias;      // import ... as 别名（空 = 无别名）
    bool        isBuiltin = false; // true = 内置模块/外部包（无引号），false = 用户模块
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ImportDecl>();
        n->path = path;
        n->alias = alias;
        n->isBuiltin = isBuiltin;
        cloneCommonTo(*n);
        n->isPublic = isPublic;
        n->line = line; n->col = col;
        return n;
    }
};

// feature-13 C0（2026-09-17）：`module <ident>` 模块声明。
// 位置：文件首行、首个 import 之前（迟到 = 报错）；缺失时回落文件 stem（向后兼容）。
// 语义（D12）：显式同 module 名 = 只共享产物 namespace（不合并调度、不互见）；
//             隐式回落 stem 同名 = 冲突（报错/哈希防撞）。
struct ModuleDecl final : Decl {
    std::string name;       // 模块逻辑名（符号前缀 + 产物 namespace 来源）
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<ModuleDecl>();
        n->name = name;
        cloneCommonTo(*n);
        n->isPublic = isPublic;
        n->line = line; n->col = col;
        return n;
    }
};

struct MethodDecl final : Decl {
    std::string receiverName;
    std::string receiverType;
    std::vector<std::string> receiverTypeArgs; // 接收者泛型参数（如 Stack<T> 中的 T）
    // bug-161（2026-12-12）：**方法自己**的显式类型参数表（`fun (self Box) m<T>(...)` 的 `<T>`）。
    //   ⚠️ 与 `receiverTypeArgs`（**接收者**的泛型参数）是**两个独立集合**，不许合并：
    //   `fun (self Stack<T>) m<U>` 必须能同时表达 T 与 U（前者来自接收者、后者来自方法）。
    //   语义与函数侧的 `FunDecl::typeParams` 逐字同构（feature-21 Phase 3 / L1）。
    std::vector<std::string> typeParams;
    std::string implInterface;                              // 接口名（如 "Comparable"）
    std::vector<std::unique_ptr<TypeExpr>> implTypeArgs;    // 接口类型实参（如 <Point>），可空
    std::string name;
    bool isConstructor = false;
    std::vector<Param> params;
    bool throws = false;
    std::unique_ptr<TypeExpr> returnType;
    std::unique_ptr<BlockStmt> body;
    bool hasCppImpl = false;    // '...'：aura 无实现，c++ 有实现（.aurai 声明文件用）
    // feature-13 C2：声明级扫描专用，语义同 FunDecl::bodySkippedByScan。
    bool bodySkippedByScan = false;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<MethodDecl>();
        n->receiverName  = receiverName;
        n->receiverType  = receiverType;
        n->receiverTypeArgs = receiverTypeArgs;
        n->typeParams       = typeParams;
        n->implInterface = implInterface;
        for (auto& ta : implTypeArgs)
            n->implTypeArgs.emplace_back(static_cast<TypeExpr*>(ta->clone().release()));
        n->name          = name;
        n->isConstructor = isConstructor;
        for (auto& p : params) n->params.push_back(cloneParam(p));
        n->throws = throws;
        if (returnType) n->returnType.reset(static_cast<TypeExpr*>(returnType->clone().release()));
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        n->hasCppImpl = hasCppImpl;
        n->bodySkippedByScan = bodySkippedByScan;
        cloneCommonTo(*n);
        n->isPublic = isPublic;
        n->line = line; n->col = col;
        return n;
    }
};

// feature-21：编译期方法（接收者类型写 `#X`）——Phase 1 不生成、不注册
inline bool isComptimeMethod(const MethodDecl& m) {
    return !m.receiverType.empty() && m.receiverType.front() == '#';
}

// feature-21：统一谓词——运行期通道（Sema / CodeGen / Module / Registry）的唯一过滤入口。
// 不得退化为只看 FunDecl::isComptime：`#` 接收者方法是真 MethodDecl，必须同样被过滤。
inline bool isComptimeDecl(const Decl& d) {
    if (dynamic_cast<const MetaTypeDecl*>(&d)) return true;
    if (dynamic_cast<const HashConstDecl*>(&d)) return true;
    if (auto* f = dynamic_cast<const FunDecl*>(&d)) return f->isComptime;
    if (auto* m = dynamic_cast<const MethodDecl*>(&d)) return isComptimeMethod(*m);
    return false;
}

struct Program final : ASTNode {
    std::vector<std::unique_ptr<Decl>> decls;
    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<Program>();
        for (auto& d : decls) {
            if (d) n->decls.emplace_back(static_cast<Decl*>(d->clone().release()));
            else n->decls.push_back(nullptr);
        }
        n->line = line; n->col = col;
        return n;
    }
};

// ============================================================
// FunExpr ─ 闭包表达式 (fun (params) throws? -> Ret? { body })
//
// README §2.3, §5.4: 闭包字面量，作为表达式使用。
// 定义于 Stmt.h（而非 Expr.h）以使用 Param / BlockStmt 的完整定义。
// 继承 ASTNode（非 Stmt/Decl），因为它是表达式，可出现在任何表达式位置。
// ============================================================
struct FunExpr final : ASTNode {
    std::vector<Param> params;               // 参数列表（可为空；Phase 1 要求显式类型标注）
    bool throws = false;                      // 是否可能抛出
    std::unique_ptr<TypeExpr> returnType;     // 返回类型（可为空，由推断决定）
    std::unique_ptr<BlockStmt> body;          // 函数体

    void print(std::ostream& os, int indent) const override;
    [[nodiscard]] std::unique_ptr<ASTNode> clone() const override {
        auto n = std::make_unique<FunExpr>();
        for (auto& p : params) n->params.push_back(cloneParam(p));
        n->throws = throws;
        if (returnType) n->returnType.reset(static_cast<TypeExpr*>(returnType->clone().release()));
        if (body) n->body.reset(static_cast<BlockStmt*>(body->clone().release()));
        n->line = line; n->col = col;
        return n;
    }
};

} // namespace Aura

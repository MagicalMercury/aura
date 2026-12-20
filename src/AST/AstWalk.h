#pragma once

// ============================================================
// AstWalk — AST 遍历唯一入口
//
// 本文件合并了原先分离的两层能力（2026-11-08）：
//   1. 槽级遍历：forEachExprChild —— 对表达式节点的直接子槽回调，
//      只负责“遍历”，不含任何展开/改写语义（feature-21 Phase 2）。
//   2. 模板级遍历：StmtWalker / ExprWalker + 闭包分析 Visitor
//      （原 src/ASTWalker.h；CodeGen / Sema / CallGraph 使用）。
//
// 槽类型约定：
//   ExprSlot = std::unique_ptr<ASTNode>&
//   TypeExpr / Block 槽以 release → ASTNode 代理 → restore 包装后透传；
//   回调若改写槽，必须保证产物仍是原槽的静态类型。
// ============================================================

#include <algorithm>

#include "Expr.h"
#include "Stmt.h"

#include <cassert>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace Aura {

namespace astwalk_detail {

// Expr 槽：字段本身就是 unique_ptr<ASTNode>，直接交引用。
inline void visitExprSlot(std::unique_ptr<ASTNode>& slot,
                          const std::function<void(std::unique_ptr<ASTNode>&)>& fn) {
    if (slot) fn(slot);
}

// TypeExpr 槽：unique_ptr<TypeExpr> 与 ExprSlot 类型不兼容，借代理透传。
inline void visitTypeSlot(std::unique_ptr<TypeExpr>& slot,
                          const std::function<void(std::unique_ptr<ASTNode>&)>& fn) {
    if (!slot) return;
    std::unique_ptr<ASTNode> proxy(slot.release());
    fn(proxy);
    slot.reset(dynamic_cast<TypeExpr*>(proxy.release()));
}

// Block 槽：同上（§8.3 明确禁止把 Block 槽传给 unique_ptr<Stmt>&）。
inline void visitBlockSlot(std::unique_ptr<BlockStmt>& slot,
                           const std::function<void(std::unique_ptr<ASTNode>&)>& fn) {
    if (!slot) return;
    std::unique_ptr<ASTNode> proxy(slot.release());
    fn(proxy);
    slot.reset(dynamic_cast<BlockStmt*>(proxy.release()));
}

// feature-21 Phase 6（§2.5）：`StmtWalker` 的 `CodeSpliceStmt` 分支要调
// `v.visit(const CodeSpliceStmt&, V&)`，但现有 visitor（AssignTargetCollector /
// CallTargetScanner / CaptureArgScanner / CoroScanner / IdRefCollector /
// DeclaredCollector / CallGraphCollector / DeclaredNameCollector / SpawnBodyScanner）
// 均未提供该重载——它们只关心表达式槽，而 `CodeSpliceStmt` 是语句位占位、无 Expr 子槽。
// 用 concept 守卫：未提供时按「未列出的语句」返回 false（与本分支加入前行为一致）；
// 将来给某个 visitor 补上重载即自动生效。
template <typename V>
concept VisitsCodeSplice = requires(V& v, const CodeSpliceStmt& n) { v.visit(n, v); };

} // namespace astwalk_detail

// 对表达式节点的每一个**直接子槽**回调一次 fn（顺序 = 源码字段顺序）。
// 嵌套载体（§8.4）虽不是 ASTNode 字段，但其内含表达式同样逐个回调：
//   RecordExpr::fields[].value、MetaConstructExpr::fields[].value、
//   FunExpr::params[].defaultExpr。
// 叶节点（§8.5）无子槽，直接返回。
inline void forEachExprChild(ASTNode& node,
                             const std::function<void(std::unique_ptr<ASTNode>&)>& fn) {
    using astwalk_detail::visitExprSlot;
    using astwalk_detail::visitTypeSlot;
    using astwalk_detail::visitBlockSlot;

    // ---- 叶节点（§8.5：无子槽，无需实现） ----
    if (dynamic_cast<IntLiteral*>(&node))       return;
    if (dynamic_cast<FloatLiteral*>(&node))     return;
    if (dynamic_cast<StringLiteral*>(&node))    return;
    if (dynamic_cast<BoolLiteral*>(&node))      return;
    if (dynamic_cast<NoneLiteral*>(&node))      return;
    if (dynamic_cast<Identifier*>(&node))       return;   // §8.5 的 IdentExpr
    if (dynamic_cast<MetaValueRefExpr*>(&node)) return;

    // ---- TypeExpr 族（§8.5：类型节点在本 pass 视为叶；类型槽的改写由
    //      rewriteTypeSlot 在槽层处理，不下钻到类型内部） ----
    if (dynamic_cast<TypeExpr*>(&node)) return;

    // ---- §8.1 Expr 槽 ----
    if (auto* e = dynamic_cast<ListExpr*>(&node)) {                 // elements
        for (auto& it : e->elements) visitExprSlot(it, fn);
        return;
    }
    if (auto* e = dynamic_cast<RecordExpr*>(&node)) {               // fields[].value, typeArgs
        for (auto& f : e->fields) visitExprSlot(f.value, fn);
        for (auto& t : e->typeArgs) visitTypeSlot(t, fn);
        return;
    }
    if (auto* e = dynamic_cast<MetaConstructExpr*>(&node)) {        // typeArgs, fields[].value（§8.4）
        // feature-24 批 8（A11）：`qualifier` 是字符串段（模块别名/类型前缀），不是 AST 子槽，
        //   无需下钻。
        // bug-185（批 7）：显式类型实参 `#Container<int>{...}` 也是类型槽 —— 必须走
        // visitTypeSlot，否则泛型替换/限定名改写/深拷贝都会漏掉它。
        for (auto& t : e->typeArgs) visitTypeSlot(t, fn);
        for (auto& f : e->fields) visitExprSlot(f.value, fn);
        return;
    }
    if (auto* e = dynamic_cast<EvalExpr*>(&node)) {                 // expr
        visitExprSlot(e->expr, fn);
        return;
    }
    if (auto* e = dynamic_cast<MetaCallExpr*>(&node)) {             // callee, typeArgs, args
        visitExprSlot(e->callee, fn);
        for (auto& t : e->typeArgs) visitTypeSlot(t, fn);   // feature-21 Phase 3（L1）
        for (auto& a : e->args) visitExprSlot(a, fn);
        return;
    }
    if (auto* e = dynamic_cast<MetaMemberExpr*>(&node)) {           // base
        visitExprSlot(e->base, fn);
        return;
    }
    if (auto* e = dynamic_cast<BinaryExpr*>(&node)) {               // left, right
        visitExprSlot(e->left, fn);
        visitExprSlot(e->right, fn);
        return;
    }
    if (auto* e = dynamic_cast<ConditionalExpr*>(&node)) {          // cond, then, else
        visitExprSlot(e->cond, fn);
        visitExprSlot(e->thenBranch, fn);
        visitExprSlot(e->elseBranch, fn);
        return;
    }
    if (auto* e = dynamic_cast<UnaryExpr*>(&node)) {                // operand
        visitExprSlot(e->operand, fn);
        return;
    }
    if (auto* e = dynamic_cast<CallExpr*>(&node)) {                 // callee, args, typeArgs
        visitExprSlot(e->callee, fn);
        for (auto& a : e->args) visitExprSlot(a, fn);
        for (auto& t : e->typeArgs) visitTypeSlot(t, fn);
        return;
    }
    if (auto* e = dynamic_cast<MethodCallExpr*>(&node)) {           // object, args
        visitExprSlot(e->object, fn);
        for (auto& a : e->args) visitExprSlot(a, fn);
        return;
    }
    if (auto* e = dynamic_cast<MemberAccessExpr*>(&node)) {         // object
        visitExprSlot(e->object, fn);
        return;
    }
    if (auto* e = dynamic_cast<IndexExpr*>(&node)) {                // object, index
        visitExprSlot(e->object, fn);
        visitExprSlot(e->index, fn);
        return;
    }
    if (auto* e = dynamic_cast<AssignExpr*>(&node)) {               // target, value
        visitExprSlot(e->target, fn);
        visitExprSlot(e->value, fn);
        return;
    }
    if (auto* e = dynamic_cast<ErrorPropagationExpr*>(&node)) {     // expr
        visitExprSlot(e->expr, fn);
        return;
    }
    if (auto* e = dynamic_cast<PipeExpr*>(&node)) {                 // left, right
        visitExprSlot(e->left, fn);
        visitExprSlot(e->right, fn);
        return;
    }

    // ---- 表达式位的块节点（§8.2 末行：block 走 rewriteBlock，此处只透传 Block 槽） ----
    if (auto* e = dynamic_cast<EvalBlockExpr*>(&node)) {
        visitBlockSlot(e->block, fn);
        return;
    }
    if (auto* e = dynamic_cast<QuoteExpr*>(&node)) {
        visitBlockSlot(e->block, fn);
        return;
    }

    // ---- FunExpr：params[].defaultExpr（§8.4）+ returnType + body ----
    if (auto* e = dynamic_cast<FunExpr*>(&node)) {
        for (auto& p : e->params) visitExprSlot(p.defaultExpr, fn);
        visitTypeSlot(e->returnType, fn);
        visitBlockSlot(e->body, fn);
        return;
    }

    // ---- 未列出的节点：AURA_DEBUG 下必须暴露，Release 静默跳过（红线 5） ----
#if defined(AURA_DEBUG)
    assert(false && "forEachExprChild: unhandled AST node (append to change.md 附录 A)");
#endif
}

// ============================================================
// StmtWalker — 遍历所有 Stmt/Decl 子类型
// ============================================================
template <typename V>
struct StmtWalker {
    static bool walk(const Stmt& stmt, V& v) {
        // --- 基础语句 ---
        if (auto* n = dynamic_cast<const BlockStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ReturnStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ThrowStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const IfStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const WhileStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ForStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const LoopStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const TryCatchStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const SyncStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const SyncForStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const SpawnStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const MatchStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const BreakStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ContinueStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ExprStmt*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const CodeSpliceStmt*>(&stmt)) {
            if constexpr (astwalk_detail::VisitsCodeSplice<V>) return v.visit(*n, v);
            else { (void)n; return false; }
        }

        // --- 声明节点 (Decl : Stmt) ---
        if (auto* n = dynamic_cast<const LetDecl*>(&stmt))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ConstDecl*>(&stmt))
            return v.visit(*n, v);

        // FunDecl/MethodDecl/TypeDecl/InterfaceDecl/ImportDecl
        // 不出现在函数体语句树中，不处理
        return false;
    }
};

// ============================================================
// ExprWalker — 遍历所有 Expr 子类型
// ============================================================
template <typename V>
struct ExprWalker {
    static bool walk(const ASTNode& expr, V& v) {
        // --- 字面量 ---
        if (auto* n = dynamic_cast<const IntLiteral*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const FloatLiteral*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const StringLiteral*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const BoolLiteral*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const NoneLiteral*>(&expr))
            return v.visit(*n, v);

        // --- 标识符 ---
        if (auto* n = dynamic_cast<const Identifier*>(&expr))
            return v.visit(*n, v);

        // --- 复合表达式 ---
        if (auto* n = dynamic_cast<const BinaryExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const UnaryExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const CallExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const MethodCallExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const MemberAccessExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const IndexExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const AssignExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ErrorPropagationExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const PipeExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ConditionalExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const ListExpr*>(&expr))
            return v.visit(*n, v);
        if (auto* n = dynamic_cast<const RecordExpr*>(&expr))
            return v.visit(*n, v);

        // --- 闭包 ---
        if (auto* n = dynamic_cast<const FunExpr*>(&expr))
            return v.visit(*n, v);

        return false;
    }
};

// ============================================================
// 闭包分析 Walker（基于 ASTWalker 模板）
// 用于 genFunExpr 中的捕获/协程/mutable 推导
//
// 这些 walker 是纯 AST 遍历工具，不依赖 CodeGenerator 状态，
// 可被 CodeGen/Sema 等任意模块复用。
// ============================================================

// IoDetector 已移除（bug-78）：闭包体挂起点判定改用 CodeGenerator::closureBodyIsCoro
// （复用 CoroScanner：io.async / channel send|receive / 协程函数与协程闭包调用 / 嵌套
// 闭包穿透），消除原「仅语句级 io.xxx」启发式的漏判面。实现见 CgExprEmitter::closureBodyIsCoro（src/CodeGen/ExprClosure.cpp）。

// AssignTargetCollector — 检测指定名称的捕获变量是否在赋值表达式左侧出现
// 用于决定闭包是否需要 mutable 关键字
//
// 注意：Stmt-only，不递归到 Expr。IfStmt 不扫条件（与原内联实现一致）。
class AssignTargetCollector {
public:
    std::string targetName;
    bool found = false;
    bool collectStmt(const Stmt& stmt) {
        return StmtWalker<AssignTargetCollector>::walk(stmt, *this);
    }
    static bool anyMatch(const BlockStmt& body, const std::vector<std::string>& captures) {
        for (auto& cap : captures) {
            AssignTargetCollector c;
            c.targetName = cap;
            for (auto& s : body.stmts)
                if (s && c.collectStmt(*s)) return true;
        }
        return false;
    }
    bool visit(const AssignExpr& n, AssignTargetCollector& /*self*/) {
        if (auto* id = dynamic_cast<const Identifier*>(n.target.get())) {
            if (id->name == targetName) { found = true; return true; }
        }
        return false;
    }
    static bool visit(const BlockStmt& n, AssignTargetCollector& self) {
        for (auto& ss : n.stmts) if (ss && self.collectStmt(*ss)) return true;
        return false;
    }
    static bool visit(const IfStmt& n, AssignTargetCollector& self) {
        if (n.thenBranch && self.collectStmt(*n.thenBranch)) return true;
        if (n.elseBranch && self.collectStmt(*n.elseBranch)) return true;
        for (const auto& [condition, body] : n.elseIfs) {
            if (body && self.collectStmt(*body)) return true;
        }
        return false;
    }
    static bool visit(const WhileStmt& n, AssignTargetCollector& self) { return n.body && self.collectStmt(*n.body); }
    static bool visit(const ForStmt& n, AssignTargetCollector& self) { return n.body && self.collectStmt(*n.body); }
    static bool visit(const LoopStmt& n, AssignTargetCollector& self) { return n.body && self.collectStmt(*n.body); }
    static bool visit(const TryCatchStmt& n, AssignTargetCollector& self) {
        if (n.tryBody && self.collectStmt(*n.tryBody)) return true;
        return n.catchBody && self.collectStmt(*n.catchBody);
    }
    static bool visit(const SyncStmt& n, AssignTargetCollector& self) { return n.body && self.collectStmt(*n.body); }
    static bool visit(const SpawnStmt& n, AssignTargetCollector& self) {
        if (n.callExpr) return false;
        for (auto& sb : n.body) if (sb && self.collectStmt(*sb)) return true;
        return false;
    }
    static bool visit(const MatchStmt& n, AssignTargetCollector& self) {
        for (const auto& [pattern, body] : n.cases) if (body) {
            if (auto* cb = dynamic_cast<const BlockStmt*>(body.get())) {
                if (self.collectStmt(*cb)) return true;
            } else {
                if (auto* ae = dynamic_cast<const AssignExpr*>(body.get())) return self.visit(*ae, self);
            }
        }
        return false;
    }
    static bool visit(const ExprStmt& n, AssignTargetCollector& self) {
        if (auto* ae = dynamic_cast<const AssignExpr*>(n.expr.get())) return self.visit(*ae, self); return false;
    }
    static bool visit(const ReturnStmt&, AssignTargetCollector&) { return false; }
    static bool visit(const ThrowStmt&, AssignTargetCollector&) { return false; }
    static bool visit(const LetDecl&, AssignTargetCollector&) { return false; }
    static bool visit(const ConstDecl&, AssignTargetCollector&) { return false; }
    static bool visit(const BreakStmt&, AssignTargetCollector&) { return false; }
    static bool visit(const ContinueStmt&, AssignTargetCollector&) { return false; }
    static bool visit(const SyncForStmt&, AssignTargetCollector&) { return false; }
};

// CallTargetScanner — 检测捕获变量是否作为调用目标（被调用）
// 用于决定闭包是否需要 mutable 关键字
//
// 注意：Stmt+Expr 完整递归。IfStmt 扫描条件（与原内联实现一致）。
class CallTargetScanner {
public:
    std::string targetName;
    bool found = false;
    bool scanStmt(const Stmt& stmt) {
        return StmtWalker<CallTargetScanner>::walk(stmt, *this);
    }
    bool scanExpr(const ASTNode& node) {
        return ExprWalker<CallTargetScanner>::walk(node, *this);
    }
    static bool anyMatch(const BlockStmt& body, const std::vector<std::string>& captures) {
        for (auto& cap : captures) {
            CallTargetScanner s;
            s.targetName = cap;
            for (auto& stmt : body.stmts)
                if (stmt && s.scanStmt(*stmt)) return true;
        }
        return false;
    }
    bool visit(const CallExpr& n, CallTargetScanner& /*self*/) {
        if (auto* id = dynamic_cast<const Identifier*>(n.callee.get()))
            if (id->name == targetName) { found = true; return true; }
        return std::ranges::any_of(n.args, [this](const auto& a) {
            return a && scanExpr(*a);
        });
    }
    static bool visit(const BlockStmt& n, CallTargetScanner& self) {
        for (auto& ss : n.stmts) if (ss && self.scanStmt(*ss)) return true;
        return false;
    }
    static bool visit(const IfStmt& n, CallTargetScanner& self) {
        if (n.condition && self.scanExpr(*n.condition)) return true;
        if (n.thenBranch && self.scanStmt(*n.thenBranch)) return true;
        for (const auto& [condition, body] : n.elseIfs) {
            if (condition && self.scanExpr(*condition)) return true; if (body && self.scanStmt(*body)) return true;
        } if (n.elseBranch && self.scanStmt(*n.elseBranch)) return true; return false;
    }
    static bool visit(const WhileStmt& n, CallTargetScanner& self) {
        if (n.condition && self.scanExpr(*n.condition)) return true;
        return n.body && self.scanStmt(*n.body);
    }
    static bool visit(const ForStmt& n, CallTargetScanner& self) {
        if (n.iterable && self.scanExpr(*n.iterable)) return true;
        return n.body && self.scanStmt(*n.body);
    }
    static bool visit(const LoopStmt& n, CallTargetScanner& self) { return n.body && self.scanStmt(*n.body); }
    static bool visit(const TryCatchStmt& n, CallTargetScanner& self) {
        if (n.tryBody && self.scanStmt(*n.tryBody)) return true;
        return n.catchBody && self.scanStmt(*n.catchBody);
    }
    static bool visit(const SyncStmt& n, CallTargetScanner& self) { return n.body && self.scanStmt(*n.body); }
    static bool visit(const SyncForStmt& n, CallTargetScanner& self) { return n.body && self.scanStmt(*n.body); }
    static bool visit(const SpawnStmt& n, CallTargetScanner& self) {
        if (n.callExpr) return self.scanExpr(*n.callExpr);
        for (auto& sb : n.body) if (sb && self.scanStmt(*sb)) return true;
        return false;
    }
    static bool visit(const MatchStmt& n, CallTargetScanner& self) {
        if (n.expr && self.scanExpr(*n.expr)) return true;
        for (const auto& [pattern, body] : n.cases) if (body) {
            if (auto* cb = dynamic_cast<const BlockStmt*>(body.get())) {
                if (self.scanStmt(*cb)) return true;
            } else if (self.scanExpr(*body)) return true;
        }
        return false;
    }
    static bool visit(const ExprStmt& n, CallTargetScanner& self) { return n.expr && self.scanExpr(*n.expr); }
    static bool visit(const ReturnStmt& n, CallTargetScanner& self) { return n.expr && self.scanExpr(*n.expr); }
    static bool visit(const ThrowStmt& n, CallTargetScanner& self) { return n.expr && self.scanExpr(*n.expr); }
    static bool visit(const LetDecl& n, CallTargetScanner& self) {
        return n.initializer && self.scanExpr(*n.initializer);
    }
    static bool visit(const ConstDecl& n, CallTargetScanner& self) {
        return n.initializer && self.scanExpr(*n.initializer);
    }
    static bool visit(const BreakStmt&, CallTargetScanner&) { return false; }
    static bool visit(const ContinueStmt&, CallTargetScanner&) { return false; }
    static bool visit(const BinaryExpr& n, CallTargetScanner& self) {
        return (n.left && self.scanExpr(*n.left)) || (n.right && self.scanExpr(*n.right));
    }
    static bool visit(const MethodCallExpr& n, CallTargetScanner& self) {
        if (n.object && self.scanExpr(*n.object)) return true;
        for (auto& a : n.args) if (a && self.scanExpr(*a)) return true;
        return false;
    }
    static bool visit(const UnaryExpr& n, CallTargetScanner& self) { return n.operand && self.scanExpr(*n.operand); }
    static bool visit(const MemberAccessExpr& n, CallTargetScanner& self) {
        return n.object && self.scanExpr(*n.object);
    }
    static bool visit(const IndexExpr& n, CallTargetScanner& self) {
        return (n.object && self.scanExpr(*n.object)) || (n.index && self.scanExpr(*n.index));
    }
    static bool visit(const AssignExpr& n, CallTargetScanner& self) {
        return (n.target && self.scanExpr(*n.target)) || (n.value && self.scanExpr(*n.value));
    }
    static bool visit(const ErrorPropagationExpr& n, CallTargetScanner& self) {
        return n.expr && self.scanExpr(*n.expr);
    }
    static bool visit(const PipeExpr& n, CallTargetScanner& self) {
        return (n.left && self.scanExpr(*n.left)) || (n.right && self.scanExpr(*n.right));
    }
    static bool visit(const ConditionalExpr& n, CallTargetScanner& self) {
        if (n.cond && self.scanExpr(*n.cond)) return true;
        if (n.thenBranch && self.scanExpr(*n.thenBranch)) return true;
        return n.elseBranch && self.scanExpr(*n.elseBranch);
    }
    static bool visit(const RecordExpr& n, CallTargetScanner& self) {
        for (const auto& [name, value] : n.fields) if (value && self.scanExpr(*value)) return true;
        return false;
    }
    static bool visit(const ListExpr& n, CallTargetScanner& self) {
        for (auto& e : n.elements) if (e && self.scanExpr(*e)) return true;
        return false;
    }
    static bool visit(const FunExpr& n, CallTargetScanner& self) { return n.body && self.scanStmt(*n.body); }
    static bool visit(const IntLiteral&, CallTargetScanner&) { return false; }
    static bool visit(const FloatLiteral&, CallTargetScanner&) { return false; }
    static bool visit(const StringLiteral&, CallTargetScanner&) { return false; }
    static bool visit(const BoolLiteral&, CallTargetScanner&) { return false; }
    static bool visit(const NoneLiteral&, CallTargetScanner&) { return false; }
    static bool visit(const Identifier&, CallTargetScanner&) { return false; }
};

// CaptureArgScanner — 收集 captures 中被调用（作为 callee 或参数）的变量名
// 用于 returnOnlyGenerics 推导（如 make_tree_mapper 闭包中的 U）
//
// 注意：Stmt+Expr 完整递归。Identifier 直接命中即返回 true（与原一致）。
class CaptureArgScanner {
public:
    std::string name;
    bool foundArg = false;
    bool scanStmt(const Stmt& stmt) { return StmtWalker<CaptureArgScanner>::walk(stmt, *this); }
    bool scanExpr(const ASTNode& node) { return ExprWalker<CaptureArgScanner>::walk(node, *this); }
    static std::set<std::string> collectMatched(const BlockStmt& body,
                                                 const std::vector<std::string>& captures) {
        std::set<std::string> result;
        for (auto& cap : captures) {
            CaptureArgScanner s;
            s.name = cap;
            for (auto& stmt : body.stmts) {
                if (stmt && s.scanStmt(*stmt)) { result.insert(cap); break; }
            }
        }
        return result;
    }
    bool visit(const CallExpr& n, CaptureArgScanner& self) {
        if (auto* id = dynamic_cast<const Identifier*>(n.callee.get()))
            if (id->name == name) { foundArg = true; return true; }
        for (auto& a : n.args) if (a && self.scanExpr(*a)) return true;
        return false;
    }
    bool visit(const Identifier& n, CaptureArgScanner&) {
        if (n.name == name) { foundArg = true; return true; }
        return false;
    }
    static bool visit(const BlockStmt& n, CaptureArgScanner& self) {
        for (auto& ss : n.stmts) if (ss && self.scanStmt(*ss)) return true;
        return false;
    }
    static bool visit(const ReturnStmt& n, CaptureArgScanner& self) { return n.expr && self.scanExpr(*n.expr); }
    static bool visit(const ExprStmt& n, CaptureArgScanner& self) { return n.expr && self.scanExpr(*n.expr); }
    static bool visit(const IfStmt& n, CaptureArgScanner& self) {
        if (n.condition && self.scanExpr(*n.condition)) return true;
        if (n.thenBranch && self.scanStmt(*n.thenBranch)) return true;
        for (const auto& [condition, body] : n.elseIfs) {
            if (condition && self.scanExpr(*condition)) return true;
            if (body && self.scanStmt(*body)) return true;
        }
        if (n.elseBranch && self.scanStmt(*n.elseBranch)) return true; return false;
    }
    static bool visit(const WhileStmt& n, CaptureArgScanner& self) {
        if (n.condition && self.scanExpr(*n.condition)) return true;
        return n.body && self.scanStmt(*n.body);
    }
    static bool visit(const ForStmt& n, CaptureArgScanner& self) {
        if (n.iterable && self.scanExpr(*n.iterable)) return true;
        return n.body && self.scanStmt(*n.body);
    }
    static bool visit(const LoopStmt& n, CaptureArgScanner& self) { return n.body && self.scanStmt(*n.body); }
    static bool visit(const TryCatchStmt& n, CaptureArgScanner& self) {
        if (n.tryBody && self.scanStmt(*n.tryBody)) return true;
        return n.catchBody && self.scanStmt(*n.catchBody);
    }
    static bool visit(const SyncStmt& n, CaptureArgScanner& self) { return n.body && self.scanStmt(*n.body); }
    static bool visit(const SyncForStmt& n, CaptureArgScanner& self) { return n.body && self.scanStmt(*n.body); }
    static bool visit(const SpawnStmt& n, CaptureArgScanner& self) {
        if (n.callExpr) return self.scanExpr(*n.callExpr);
        for (auto& sb : n.body) if (sb && self.scanStmt(*sb)) return true;
        return false;
    }
    static bool visit(const MatchStmt& n, CaptureArgScanner& self) {
        for (const auto& [pattern, body] : n.cases) if (body) {
            if (auto* cb = dynamic_cast<const BlockStmt*>(body.get())) {
                if (self.scanStmt(*cb)) return true;
            } else if (self.scanExpr(*body)) return true;
        }
        return false;
    }
    static bool visit(const LetDecl& n, CaptureArgScanner& self) {
        return n.initializer && self.scanExpr(*n.initializer);
    }
    static bool visit(const ConstDecl& n, CaptureArgScanner& self) {
        return n.initializer && self.scanExpr(*n.initializer);
    }
    static bool visit(const BinaryExpr& n, CaptureArgScanner& self) {
        return (n.left && self.scanExpr(*n.left)) || (n.right && self.scanExpr(*n.right));
    }
    static bool visit(const UnaryExpr& n, CaptureArgScanner& self) { return n.operand && self.scanExpr(*n.operand); }
    static bool visit(const MethodCallExpr& n, CaptureArgScanner& self) {
        if (n.object && self.scanExpr(*n.object)) return true;
        for (auto& a : n.args) if (a && self.scanExpr(*a)) return true;
        return false;
    }
    static bool visit(const MemberAccessExpr& n, CaptureArgScanner& self) {
        return n.object && self.scanExpr(*n.object);
    }
    static bool visit(const IndexExpr& n, CaptureArgScanner& self) {
        return (n.object && self.scanExpr(*n.object)) || (n.index && self.scanExpr(*n.index));
    }
    static bool visit(const AssignExpr& n, CaptureArgScanner& self) {
        return (n.target && self.scanExpr(*n.target)) || (n.value && self.scanExpr(*n.value));
    }
    static bool visit(const ErrorPropagationExpr& n, CaptureArgScanner& self) {
        return n.expr && self.scanExpr(*n.expr);
    }
    static bool visit(const PipeExpr& n, CaptureArgScanner& self) {
        return (n.left && self.scanExpr(*n.left)) || (n.right && self.scanExpr(*n.right));
    }
    static bool visit(const ConditionalExpr& n, CaptureArgScanner& self) {
        if (n.cond && self.scanExpr(*n.cond)) return true;
        if (n.thenBranch && self.scanExpr(*n.thenBranch)) return true;
        return n.elseBranch && self.scanExpr(*n.elseBranch);
    }
    static bool visit(const RecordExpr& n, CaptureArgScanner& self) {
        for (const auto& [name, value] : n.fields) if (value && self.scanExpr(*value)) return true;
        return false;
    }
    static bool visit(const ListExpr& n, CaptureArgScanner& self) {
        for (auto& e : n.elements) if (e && self.scanExpr(*e)) return true;
        return false;
    }
    static bool visit(const FunExpr& n, CaptureArgScanner& self) { return n.body && self.scanStmt(*n.body); }
    static bool visit(const IntLiteral&, CaptureArgScanner&) { return false; }
    static bool visit(const FloatLiteral&, CaptureArgScanner&) { return false; }
    static bool visit(const StringLiteral&, CaptureArgScanner&) { return false; }
    static bool visit(const BoolLiteral&, CaptureArgScanner&) { return false; }
    static bool visit(const NoneLiteral&, CaptureArgScanner&) { return false; }
    static bool visit(const ThrowStmt&, CaptureArgScanner&) { return false; }
    static bool visit(const BreakStmt&, CaptureArgScanner&) { return false; }
    static bool visit(const ContinueStmt&, CaptureArgScanner&) { return false; }
};

// IdRefCollector — 收集 Stmt/Expr 子树中所有 Identifier 引用名
// （N3：原 CodeGenerator 嵌套类逐字提升到 Aura 命名空间，语义/签名不变）
class IdRefCollector {
public:
    explicit IdRefCollector(std::set<std::string>& out) : out_(out) {}
    bool collectStmt(const Stmt& stmt)  { return StmtWalker<IdRefCollector>::walk(stmt, *this); }
    bool collectExpr(const ASTNode& e)  { return ExprWalker<IdRefCollector>::walk(e, *this); }
    // --- Stmt visit ---
    static bool visit(const BlockStmt& n, IdRefCollector& self) { for (auto& s : n.stmts) if (s) self.collectStmt(*s); return false; }
    static bool visit(const ReturnStmt& n, IdRefCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    static bool visit(const ThrowStmt& n, IdRefCollector& self)  { if (n.expr) self.collectExpr(*n.expr); return false; }
    static bool visit(const IfStmt& n, IdRefCollector& self) { if (n.condition) self.collectExpr(*n.condition); if (n.thenBranch) self.collectStmt(*n.thenBranch); for (auto& ei : n.elseIfs) { if (ei.condition) self.collectExpr(*ei.condition); if (ei.body) self.collectStmt(*ei.body); } if (n.elseBranch) self.collectStmt(*n.elseBranch); return false; }
    static bool visit(const WhileStmt& n, IdRefCollector& self) { if (n.condition) self.collectExpr(*n.condition); if (n.body) self.collectStmt(*n.body); return false; }
    static bool visit(const ForStmt& n, IdRefCollector& self)   { if (n.iterable) self.collectExpr(*n.iterable); if (n.body) self.collectStmt(*n.body); return false; }
    static bool visit(const LoopStmt& n, IdRefCollector& self)   { if (n.body) self.collectStmt(*n.body); return false; }
    static bool visit(const TryCatchStmt& n, IdRefCollector& self) { if (n.tryBody) self.collectStmt(*n.tryBody); if (n.catchBody) self.collectStmt(*n.catchBody); return false; }
    static bool visit(const SyncStmt& n, IdRefCollector& self)   { if (n.body) self.collectStmt(*n.body); return false; }
    static bool visit(const SyncForStmt& n, IdRefCollector& self) { if (n.iterable) self.collectExpr(*n.iterable); if (n.body) self.collectStmt(*n.body); return false; }
    static bool visit(const SpawnStmt& n, IdRefCollector& self)  { if (n.callExpr) return self.collectExpr(*n.callExpr); for (auto& sb : n.body) if (sb) self.collectStmt(*sb); return false; }
    static bool visit(const MatchStmt& n, IdRefCollector& self) { if (n.expr) self.collectExpr(*n.expr); for (auto& c : n.cases) { if (c.body) { if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get())) self.collectStmt(*cb); else self.collectExpr(*c.body); } } return false; }
    static bool visit(const ExprStmt& n, IdRefCollector& self)   { if (n.expr) self.collectExpr(*n.expr); return false; }
    static bool visit(const LetDecl& n, IdRefCollector& self)    { if (n.initializer) self.collectExpr(*n.initializer); return false; }
    static bool visit(const ConstDecl& n, IdRefCollector& self)  { if (n.initializer) self.collectExpr(*n.initializer); return false; }
    static bool visit(const BreakStmt&, IdRefCollector&)    { return false; }
    static bool visit(const ContinueStmt&, IdRefCollector&) { return false; }
    // --- Expr visit ---
    bool visit(const Identifier& n, IdRefCollector&) const { out_.insert(n.name); return false; }
    static bool visit(const BinaryExpr& n, IdRefCollector& self) { self.collectExpr(*n.left); self.collectExpr(*n.right); return false; }
    static bool visit(const UnaryExpr& n, IdRefCollector& self) { self.collectExpr(*n.operand); return false; }
    static bool visit(const CallExpr& n, IdRefCollector& self) { self.collectExpr(*n.callee); for (auto& a : n.args) self.collectExpr(*a); return false; }
    static bool visit(const MethodCallExpr& n, IdRefCollector& self) { self.collectExpr(*n.object); for (auto& a : n.args) self.collectExpr(*a); return false; }
    static bool visit(const MemberAccessExpr& n, IdRefCollector& self) { self.collectExpr(*n.object); return false; }
    static bool visit(const IndexExpr& n, IdRefCollector& self) { self.collectExpr(*n.object); self.collectExpr(*n.index); return false; }
    static bool visit(const AssignExpr& n, IdRefCollector& self) { self.collectExpr(*n.target); self.collectExpr(*n.value); return false; }
    static bool visit(const ErrorPropagationExpr& n, IdRefCollector& self) { self.collectExpr(*n.expr); return false; }
    static bool visit(const PipeExpr& n, IdRefCollector& self) { self.collectExpr(*n.left); self.collectExpr(*n.right); return false; }
    static bool visit(const ConditionalExpr& n, IdRefCollector& self) { if (n.cond) self.collectExpr(*n.cond); if (n.thenBranch) self.collectExpr(*n.thenBranch); if (n.elseBranch) self.collectExpr(*n.elseBranch); return false; }
    static bool visit(const RecordExpr& n, IdRefCollector& self) { for (auto& f : n.fields) if (f.value) self.collectExpr(*f.value); return false; }
    static bool visit(const ListExpr& n, IdRefCollector& self) { for (auto& e : n.elements) if (e) self.collectExpr(*e); return false; }
    static bool visit(const IntLiteral&, IdRefCollector&)    { return false; }
    static bool visit(const FloatLiteral&, IdRefCollector&)   { return false; }
    static bool visit(const StringLiteral&, IdRefCollector&)  { return false; }
    static bool visit(const BoolLiteral&, IdRefCollector&)    { return false; }
    static bool visit(const NoneLiteral&, IdRefCollector&)    { return false; }
    static bool visit(const FunExpr& n, IdRefCollector& self) { if (n.body) for (auto& s : n.body->stmts) if (s) self.collectStmt(*s); return false; }
private:
    std::set<std::string>& out_;
};

// DeclaredCollector — 收集 Stmt/Expr 子树中的局部变量声明
// 与 IdRefCollector 对称：也遍历嵌套闭包（FunExpr）——收集内层闭包参数名与体内
// 声明，使外层闭包捕获分析排除内层闭包局部名（修复「外层闭包捕获分析误捕获内层
// 闭包参数名」缺陷：此前 DeclaredCollector 不深入 FunExpr，内层闭包参数/体内声明
// 被 IdRefCollector 收集、却不被 declared 排除 → 误入外层闭包捕获列表，见
// problem.txt 对应条目）。
class DeclaredCollector {
public:
    explicit DeclaredCollector(std::set<std::string>& out) : out_(out) {}
    bool collectStmt(const Stmt& stmt) { return StmtWalker<DeclaredCollector>::walk(stmt, *this); }
    bool collectExpr(const ASTNode& expr) { return ExprWalker<DeclaredCollector>::walk(expr, *this); }
    // --- Stmt visit ---
    bool visit(const LetDecl& n, DeclaredCollector& self) const { out_.insert(n.name); if (n.initializer) self.collectExpr(*n.initializer); return false; }
    bool visit(const ConstDecl& n, DeclaredCollector& self) const { out_.insert(n.name); if (n.initializer) self.collectExpr(*n.initializer); return false; }
    bool visit(const ForStmt& n, DeclaredCollector& self) const { out_.insert(n.itemName); if (n.iterable) self.collectExpr(*n.iterable); if (n.body) for (auto& s : n.body->stmts) if (s) self.collectStmt(*s); return false; }
    bool visit(const SyncForStmt& n, DeclaredCollector& self) const { out_.insert(n.itemName); if (n.iterable) self.collectExpr(*n.iterable); if (n.body) for (auto& sb : n.body->stmts) if (sb) self.collectStmt(*sb); return false; }
    bool visit(const TryCatchStmt& n, DeclaredCollector& self) const { out_.insert(n.catchVar); if (n.tryBody) for (auto& s : n.tryBody->stmts) if (s) self.collectStmt(*s); if (n.catchBody) for (auto& s : n.catchBody->stmts) if (s) self.collectStmt(*s); return false; }
    bool visit(const MatchStmt& n, DeclaredCollector& self) const { for (auto& c : n.cases) if (auto* tp = dynamic_cast<const TypePattern*>(c.pattern.get())) if (!tp->varName.empty()) out_.insert(tp->varName); if (n.expr) self.collectExpr(*n.expr); for (auto& c : n.cases) { if (c.body) { if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get())) self.collectStmt(*cb); else self.collectExpr(*c.body); } } return false; }
    static bool visit(const BlockStmt& n, DeclaredCollector& self)   { for (auto& s : n.stmts) if (s) self.collectStmt(*s); return false; }
    static bool visit(const SyncStmt& n, DeclaredCollector& self)    { if (n.body) for (auto& sb : n.body->stmts) if (sb) self.collectStmt(*sb); return false; }
    static bool visit(const SpawnStmt& n, DeclaredCollector& self)   { if (n.callExpr) return self.collectExpr(*n.callExpr); for (auto& sb : n.body) if (sb) self.collectStmt(*sb); return false; }
    static bool visit(const ReturnStmt& n, DeclaredCollector& self)  { if (n.expr) self.collectExpr(*n.expr); return false; }
    static bool visit(const ThrowStmt& n, DeclaredCollector& self)   { if (n.expr) self.collectExpr(*n.expr); return false; }
    static bool visit(const ExprStmt& n, DeclaredCollector& self)    { if (n.expr) self.collectExpr(*n.expr); return false; }
    static bool visit(const IfStmt& n, DeclaredCollector& self) {
        if (n.condition) self.collectExpr(*n.condition);
        if (n.thenBranch) self.collectStmt(*n.thenBranch);
        for (const auto& [condition, body] : n.elseIfs) { if (condition) self.collectExpr(*condition); if (body) self.collectStmt(*body); }
        if (n.elseBranch) self.collectStmt(*n.elseBranch);
        return false;
    }
    static bool visit(const WhileStmt& n, DeclaredCollector& self) { if (n.condition) self.collectExpr(*n.condition); if (n.body) self.collectStmt(*n.body); return false; }
    static bool visit(const LoopStmt& n, DeclaredCollector& self)   { if (n.body) self.collectStmt(*n.body); return false; }
    static bool visit(const BreakStmt&,    DeclaredCollector&) { return false; }
    static bool visit(const ContinueStmt&, DeclaredCollector&) { return false; }
    // --- Expr visit ---
    bool visit(const FunExpr& n, DeclaredCollector& self) const {
        for (auto& p : n.params) out_.insert(p.name);          // 内层闭包参数名
        if (n.body) for (auto& s : n.body->stmts) if (s) self.collectStmt(*s);  // 体内声明
        return false;
    }
    static bool visit(const BinaryExpr& n, DeclaredCollector& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
    static bool visit(const UnaryExpr& n, DeclaredCollector& self) { if (n.operand) self.collectExpr(*n.operand); return false; }
    static bool visit(const CallExpr& n, DeclaredCollector& self) { if (n.callee) self.collectExpr(*n.callee); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
    static bool visit(const MethodCallExpr& n, DeclaredCollector& self) { if (n.object) self.collectExpr(*n.object); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
    static bool visit(const MemberAccessExpr& n, DeclaredCollector& self) { if (n.object) self.collectExpr(*n.object); return false; }
    static bool visit(const IndexExpr& n, DeclaredCollector& self) { if (n.object) self.collectExpr(*n.object); if (n.index) self.collectExpr(*n.index); return false; }
    static bool visit(const AssignExpr& n, DeclaredCollector& self) { if (n.target) self.collectExpr(*n.target); if (n.value) self.collectExpr(*n.value); return false; }
    static bool visit(const ErrorPropagationExpr& n, DeclaredCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    static bool visit(const PipeExpr& n, DeclaredCollector& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
    static bool visit(const ConditionalExpr& n, DeclaredCollector& self) { if (n.cond) self.collectExpr(*n.cond); if (n.thenBranch) self.collectExpr(*n.thenBranch); if (n.elseBranch) self.collectExpr(*n.elseBranch); return false; }
    static bool visit(const ListExpr& n, DeclaredCollector& self) { for (auto& e : n.elements) if (e) self.collectExpr(*e); return false; }
    static bool visit(const RecordExpr& n, DeclaredCollector& self) { for (auto& f : n.fields) if (f.value) self.collectExpr(*f.value); return false; }
    static bool visit(const Identifier&,     DeclaredCollector&) { return false; }
    static bool visit(const IntLiteral&,     DeclaredCollector&) { return false; }
    static bool visit(const FloatLiteral&,   DeclaredCollector&) { return false; }
    static bool visit(const StringLiteral&,  DeclaredCollector&) { return false; }
    static bool visit(const BoolLiteral&,    DeclaredCollector&) { return false; }
    static bool visit(const NoneLiteral&,    DeclaredCollector&) { return false; }
private:
    std::set<std::string>& out_;
};

} // namespace Aura

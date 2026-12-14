// ============================================================
// feature-21 Phase 6 · Part A：`Aura{...}` 的作用域感知名字替换（实现）
//
// 权威：change.md §2.10（QuoteSubstitute.h / .cpp，Part A）。
// 只依赖 Env / Value / AST / DiagnosticEngine（不引用 Evaluator）。
// ============================================================

#include "QuoteSubstitute.h"
#include "Evaluator.h"            // Env
#include "Sentinel.h"
#include "Value.h"                // Value 完整定义（.h 里只前置声明）
#include "ValueAst.h"
#include "../AST/AstWalk.h"      // H2：forEachExprChild
#include "../Diag/DiagnosticEngine.h"

#include <utility>               // std::move

namespace Aura::ct {

QuoteSubstitute::QuoteSubstitute(const Env& env, const Env* frame,
                                 std::string targetParam, DiagnosticEngine& diag)
    : env_(env), frame_(frame), targetParam_(std::move(targetParam)), diag_(diag) {}

bool QuoteSubstitute::run(BlockStmt& body) {
    scopes_.clear();
    scopes_.emplace_back();                       // 函数体最外层作用域
    if (!block(body)) return false;
    return ok_;
}

bool QuoteSubstitute::shadowed(const std::string& name) const {
    for (const auto& s : scopes_)
        if (s.contains(name)) return true;
    return false;
}

bool QuoteSubstitute::visible(const std::string& name, Value& out) const {
    if (!frame_) return false;                    // §三-7：不在 #fun 帧内 ⇒ 不替换（避免查到 EvalPass 局部变量）
    for (const Env* e = &env_; e; e = e->parent) {
        if (auto it = e->locals.find(name); it != e->locals.end()) { out = it->second; return true; }
        if (e == frame_) break;                   // F1：在函数调用帧处截断
    }
    return false;
}

bool QuoteSubstitute::isTarget(const Value& v) {
    return v.kind == Value::Kind::Record && v.s == "\x1freflect.Target";
}

// R1：`quotable` 必须在 `expr()` **之前**可见（普通函数无「类内后置定义」）
namespace {
bool quotable(const Value& v) {
    return v.kind == Value::Kind::Int   || v.kind == Value::Kind::Float
        || v.kind == Value::Kind::Bool  || v.kind == Value::Kind::String
        || v.kind == Value::Kind::None;
}
}  // namespace

bool QuoteSubstitute::block(BlockStmt& b) {
    for (auto& s : b.stmts) {
        if (!s) continue;
        if (!stmt(*s)) return false;
    }
    return true;
}

bool QuoteSubstitute::stmt(Stmt& s) {
    // §三-8：引述体内的 CodeSpliceStmt（`Aura { #c }`）不支持——注入阶段在注解器之前，不会回头处理它
    if (const auto* ph = dynamic_cast<CodeSpliceStmt*>(&s)) {
        diag_.error(ph->line, ph->col, "code injection is not allowed inside 'Aura{...}'");
        ok_ = false; return false;
    }
    // 块：新作用域
    if (auto* n = dynamic_cast<BlockStmt*>(&s)) {
        scopes_.emplace_back();
        const bool ok = block(*n);
        scopes_.pop_back();
        return ok;
    }
    // let / const：初始化式**先**处理，名字**后**入栈（M3：`let x = x` 的右侧按外层解析）
    if (auto* d = dynamic_cast<LetDecl*>(&s)) {
        if (d->initializer && !expr(d->initializer)) return false;
        scopes_.back().insert(d->name);
        return true;
    }
    if (auto* d = dynamic_cast<ConstDecl*>(&s)) {
        if (d->initializer && !expr(d->initializer)) return false;
        scopes_.back().insert(d->name);
        return true;
    }
    // #fun / method 体不替换（M2）
    if (dynamic_cast<FunDecl*>(&s) || dynamic_cast<MethodDecl*>(&s)) return true;

    if (auto* n = dynamic_cast<ExprStmt*>(&s))   return expr(n->expr);
    if (auto* n = dynamic_cast<ReturnStmt*>(&s)) return expr(n->expr);
    if (auto* n = dynamic_cast<ThrowStmt*>(&s))  return expr(n->expr);

    if (auto* n = dynamic_cast<IfStmt*>(&s)) {
        if (!expr(n->condition)) return false;
        if (n->thenBranch) { scopes_.emplace_back(); const bool ok = block(*n->thenBranch); scopes_.pop_back(); if (!ok) return false; }
        for (auto& [condition, body] : n->elseIfs) {
            if (!expr(condition)) return false;
            if (body) {
                scopes_.emplace_back(); const bool ok = block(*body); scopes_.pop_back(); if (!ok) return false;
            }
        }
        if (n->elseBranch) {
            scopes_.emplace_back(); const bool ok = block(*n->elseBranch); scopes_.pop_back(); if (!ok) return false;
        }
        return true;
    }
    if (auto* n = dynamic_cast<WhileStmt*>(&s)) {
        if (!expr(n->condition)) return false;
        if (!n->body) return true;
        scopes_.emplace_back(); const bool ok = block(*n->body); scopes_.pop_back();
        return ok;
    }
    if (auto* n = dynamic_cast<ForStmt*>(&s)) {            // 字段是 itemName（不是 vars）
        if (!expr(n->iterable)) return false;
        scopes_.emplace_back();
        scopes_.back().insert(n->itemName);
        const bool ok = n->body ? block(*n->body) : true;
        scopes_.pop_back();
        return ok;
    }
    if (const auto* n = dynamic_cast<LoopStmt*>(&s)) {
        if (!n->body) return true;
        scopes_.emplace_back(); const bool ok = block(*n->body); scopes_.pop_back();
        return ok;
    }
    if (const auto* n = dynamic_cast<TryCatchStmt*>(&s)) {
        if (n->tryBody) {
            scopes_.emplace_back(); const bool ok = block(*n->tryBody); scopes_.pop_back(); if (!ok) return false;
        }
        if (n->catchBody) {
            scopes_.emplace_back();
            if (!n->catchVar.empty()) scopes_.back().insert(n->catchVar);
            const bool ok = block(*n->catchBody);
            scopes_.pop_back();
            if (!ok) return false;
        }
        return true;
    }
    if (auto* n = dynamic_cast<SyncStmt*>(&s)) {
        if (n->maxExpr && !expr(n->maxExpr)) return false;
        if (!n->body) return true;
        scopes_.emplace_back(); const bool ok = block(*n->body); scopes_.pop_back();
        return ok;
    }
    if (auto* n = dynamic_cast<SyncForStmt*>(&s)) {
        if (n->maxExpr && !expr(n->maxExpr)) return false;
        if (!expr(n->iterable)) return false;
        scopes_.emplace_back();
        scopes_.back().insert(n->itemName);
        const bool ok = n->body ? block(*n->body) : true;
        scopes_.pop_back();
        return ok;
    }
    if (auto* n = dynamic_cast<SpawnStmt*>(&s)) {
        for (auto& a : n->args) if (!expr(a)) return false;
        if (n->callExpr && !expr(n->callExpr)) return false;
        scopes_.emplace_back();
        for (auto& p : n->params) scopes_.back().insert(p.name);
        for (auto& b : n->body) if (b && !stmt(*b)) { scopes_.pop_back(); return false; }
        scopes_.pop_back();
        return true;
    }
    if (auto* n = dynamic_cast<MatchStmt*>(&s)) {
        if (!expr(n->expr)) return false;
        for (auto& [pattern, body] : n->cases) {
            scopes_.emplace_back();
            bool ok = true;
            if (auto* cb = dynamic_cast<BlockStmt*>(body.get())) ok = block(*cb);
            else if (body) ok = expr(body);
            scopes_.pop_back();
            if (!ok) return false;
        }
        return true;
    }
    if (auto* n = dynamic_cast<LockStmt*>(&s)) {
        for (auto& e : n->lockExprs) if (!expr(e)) return false;
        if (!n->body) return true;
        scopes_.emplace_back(); const bool ok = block(*n->body); scopes_.pop_back();
        return ok;
    }
    // Break / Continue / Import / 其它无表达式槽的语句：不处理
    return true;
}

bool QuoteSubstitute::expr(std::unique_ptr<ASTNode>& slot) {
    if (!slot) return true;

    // C9：`#reflect.target()` 形态 = MetaCallExpr{callee=MetaMemberExpr{base=MetaValueRefExpr("reflect"), member="target"}}
    //     它若被原样带进 Code，织入后 C 阶段会报 "only available during mount evaluation" ⇒ 这里直接 D19。
    if (auto* mcall = dynamic_cast<MetaCallExpr*>(slot.get())) {
        auto* mm = dynamic_cast<MetaMemberExpr*>(mcall->callee.get());
        auto* mbase = mm ? dynamic_cast<MetaValueRefExpr*>(mm->base.get()) : nullptr;
        if (mm && mbase && mbase->name == "reflect" && mm->member == "target") {
            diag_.error(mcall->line, mcall->col,
                        "'target' may only be used as 'target.func()' in a quote");   // D19
            ok_ = false; return false;
        }
    }

    // target.func() → 闭包调用（§B.5）
    if (auto* mc = dynamic_cast<MethodCallExpr*>(slot.get())) {
        if (auto* obj = dynamic_cast<Identifier*>(mc->object.get());
            obj && !targetParam_.empty() && obj->name == targetParam_
            && mc->method == "func" && mc->args.empty()) {
            Value tv;
            if (visible(targetParam_, tv) && isTarget(tv) && !shadowed(targetParam_)) {
                if (!tv.funcBody) { diag_.error(mc->line, mc->col, "'target.func' is unavailable here"); return false; }
                auto call = std::make_unique<CallExpr>();
                call->callee = tv.funcBody->clone();
                for (const auto& p : tv.funcBody->params) {
                    auto id = std::make_unique<Identifier>();
                    id->name = p.name; id->line = mc->line; id->col = mc->col;
                    call->args.push_back(std::move(id));
                }
                call->line = mc->line; call->col = mc->col;
                slot = std::move(call);
                return true;
            }
        }
        // 兜底递归
        if (!expr(mc->object)) return false;
        for (auto& a : mc->args) if (!expr(a)) return false;
        return true;
    }

    // 普通标识符
    if (auto* id = dynamic_cast<Identifier*>(slot.get())) {
        const std::string name = id->name;
        if (shadowed(name)) return true;                       // M7：遮蔽优先
        Value v;
        if (!visible(name, v)) return true;                    // 其余名字保留
        if (isTarget(v)) {                                     // target 非 func() 用法
            diag_.error(id->line, id->col, "'target' may only be used as 'target.func()' in a quote");  // D19
            ok_ = false; return false;
        }
        if (!quotable(v)) {                                    // D20
            diag_.error(id->line, id->col,
                "value of type '" + reflectViewTypeName(v.s) + "' cannot be quoted into a Code");
            ok_ = false; return false;
        }
        slot = valueToAst(v, id->line, id->col);
        return true;
    }

    // 其余节点：递归（FunExpr 体跳过）
    if (dynamic_cast<FunExpr*>(slot.get())) return true;               // M2
    // M2 补充：`forEachExprChild` 会把 `QuoteExpr::block` / `EvalBlockExpr::block` 以
    // `unique_ptr<ASTNode>` 代理形式回调（AstWalk.h:167-170 + visitBlockSlot）；
    // 但它是 Stmt，`forEachExprChild` 对 Stmt 会 assert（:182）⇒ 必须在这里跳过。
    // 语义后果：嵌套 `Aura{}` / `#{...}` 内的名字**不替换**，且 P6 不支持嵌套引述（会留到 Sema → D11）。
    forEachExprChild(*slot, [&](std::unique_ptr<ASTNode>& child) {
        if (!ok_ || !child) return;
        if (dynamic_cast<Stmt*>(child.get())) return;      // Block 代理：不下钻
        expr(child);
    });
    return ok_;
}

} // namespace Aura::ct

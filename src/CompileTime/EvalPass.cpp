// ============================================================
// feature-21 Phase 3 · S5：编译期求值遍历 EvalPass（实现）
//
// 权威：change.md §4.7（遍历/1A/2A）、§4.8（值回写）
// 简报：scripts/f21_p3_s5_brief.md
//
// 结构：
//   run()                 —— 构造 Evaluator、catch EvalFailure（含求值栈）
//   walkDecls/walkDecl    —— 1A：跳过编译期声明；其余进入函数/接口/默认参
//   walkStmt/walkBlock    —— 全语句覆盖（Block 槽走 walkBlock）
//   walkExpr              —— 2A：4 类值节点求值回写；其余按槽递归
//   valueToAst            —— §4.8 唯一实现（本文件；Evaluator 不定义）
// ============================================================

#include "EvalPass.h"
#include "MetaRegistry.h"
#include "MountTable.h"
// feature-21 Phase 5c（N13/F6）：哨兵前缀 → 用户可见名的统一映射。
#include "Sentinel.h"
// feature-21 Phase 5c（§5.2/B3/F10）：`#where` 四界目标的单一来源（与 Sema 共用）。
#include "MountTarget.h"

#include <algorithm>
#include <ranges>
#include <vector>

namespace Aura::ct {

namespace {

std::string trimCopy(const std::string& s) {
    const std::size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const std::size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

// 在顶层分隔符处切分（忽略 <> / [] / () 内部的逗号或竖线）
std::vector<std::string> splitTopLevel(const std::string& s, const char sep) {
    std::vector<std::string> out;
    int depth = 0;
    std::string cur;
    for (const char c : s) {
        if (c == '<' || c == '[' || c == '(') ++depth;
        else if (c == '>' || c == ']' || c == ')') --depth;
        if (c == sep && depth == 0) {
            out.push_back(trimCopy(cur));
            cur.clear();
            continue;
        }
        cur.push_back(c);
    }
    out.push_back(trimCopy(cur));
    return out;
}

bool hasTopLevel(const std::string& s, const char sep) {
    int depth = 0;
    for (const char c : s) {
        if (c == '<' || c == '[' || c == '(') ++depth;
        else if (c == '>' || c == ']' || c == ')') --depth;
        else if (c == sep && depth == 0) return true;
    }
    return false;
}

} // namespace

// ============================================================
// 生命周期（§4.7 P3C-15）
// ============================================================

EvalPass::EvalPass(DiagnosticEngine& diag, const DeclIndex& index,
                   std::string modulePath, const EvalLimits& limits)
    : diag_(diag), index_(index), modulePath_(std::move(modulePath)), limits_(limits) {}

// ============================================================
// feature-21 Phase 4a §3.1：元数据依赖注入
// ============================================================

void EvalPass::setMetaDeps(const MetaRegistry* registry, MountTable* mounts) {
    metaRegistry_ = registry;
    mountTable_ = mounts;
}

// ============================================================
// 生命周期（change.md §3.2：A/B/C 三子阶段，均带 EvalFailure 捕获）
// ============================================================

bool EvalPass::ensureEvaluator() {
    if (!evaluator_)
        evaluator_ = std::make_unique<Evaluator>(diag_, index_, modulePath_, limits_);
    // feature-21 Phase 5 §7（§10:918）：类型索引随创建注入（幂等）。
    evaluator_->setTypeIndex(typeIndex_);
    return evaluator_ != nullptr;
}

void EvalPass::handleFailure(const EvalFailure& f) {
    std::string message = f.message;
    if (!f.stack.empty()) {
        message += "\n  while evaluating compile-time expression:";
        for (const auto & it : std::views::reverse(f.stack))
            message += "\n    at " + it;
    }
    diag_.error(f.node ? f.node->line : 0, f.node ? f.node->col : 0, message);
    ok_ = false;
}

bool EvalPass::runMetadata(Program& program) {
    if (!ensureEvaluator()) return false;                 // 统一入口创建（审查 🔴-2 v2）
    if (!metaRegistry_ || !mountTable_) return true;      // 未注入 ⇒ 跳过元数据
    evaluator_->setMetaRegistry(metaRegistry_);
    evaluator_->setMountTable(mountTable_);
    evaluator_->setEvalPhase(Evaluator::EvalPhase::Meta);
    phase_ = Phase::Meta;
    const auto before = diag_.errorCount();
    try {
        walkMetaValues(program);                          // A（只求值默认值，不替换前缀）
        collectMounts(program);                           // B
    } catch (const EvalFailure& f) {
        handleFailure(f);
    }
    return ok_ && diag_.errorCount() == before;
}

bool EvalPass::runExpressions(Program& program) {
    if (!ensureEvaluator()) return false;                 // 未注入路径也必须创建（审查 🔴-2 v2）
    if (metaRegistry_ && mountTable_) {
        evaluator_->setMetaRegistry(metaRegistry_);
        evaluator_->setMountTable(mountTable_);
        evaluator_->setEvalPhase(Evaluator::EvalPhase::Expr);
    }
    phase_ = Phase::Expr;
    const auto before = diag_.errorCount();
    try {
        walkDecls(program);                               // 复用（内部初始化 moduleRuntimeNames_）
    } catch (const EvalFailure& f) {
        handleFailure(f);
    }
    return ok_ && diag_.errorCount() == before;
}

EvalPassResult EvalPass::run(Program& program) {
    if (!ensureEvaluator()) {                             // 统一创建（审查 🔴-2 v2）
        EvalPassResult r;
        r.ok = false;
        r.replaced = replaced_;
        return r;
    }
    if (!runMetadata(program)) {                          // 元数据失败 ⇒ 短路（审查 🟡-5 v2）
        EvalPassResult r;
        r.ok = false;
        r.replaced = replaced_;
        return r;
    }
    (void)runExpressions(program);
    EvalPassResult r;
    r.ok = ok_ && !diag_.hasErrors();
    r.replaced = replaced_;
    return r;
}

// ============================================================
// feature-21 Phase 4a §3.3：A 阶段（只处理 `#type` 的字段默认值）
// ============================================================

void EvalPass::walkMetaValues(Program& program) {
    // 审查 🔴-1 v2：A 阶段**不替换任何挂载前缀**（B 阶段要收集 MetaConstructExpr）。
    // 只处理 `#type` 的字段默认值；默认值里的 MetaCallExpr 允许求值
    // （A10 需要 #reflect.collect 在 Meta 阶段报错）。
    std::set<std::string> none;                     // 元数据值无自由变量
    for (auto& d : program.decls) {
        if (!d) continue;
        auto* md = dynamic_cast<MetaTypeDecl*>(d.get());
        if (!md) continue;
        for (auto& f : md->fields)
            if (f.defaultExpr) walkExpr(f.defaultExpr, none);
    }
}

// ============================================================
// feature-21 Phase 4a §3.4：B 阶段（挂载表构建；字段值直接求值）
// ============================================================

void EvalPass::collectMounts(Program& program) {
    Env env;                                          // 字段值无自由变量
    for (auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
        std::set<std::string> seenTypes;
        int order = 0;
        // 反序：metaPrefixes 按源码序 push ⇒ 最近的在末尾
        for (auto it = d->metaPrefixes.rbegin(); it != d->metaPrefixes.rend(); ++it) {
            auto* mc = dynamic_cast<MetaConstructExpr*>(it->get());
            if (!mc) {
                if (dynamic_cast<MetaCallExpr*>(it->get()))
                    diag_.error((*it)->line, (*it)->col,
                                "annotator metadata is not implemented yet (Phase 6)");
                continue;
            }
            bool amb = false;
            const MetaTypeInfo* info = metaRegistry_->find(mc->typeName, modulePath_, &amb);
            if (amb) {
                diag_.error(mc->line, mc->col,
                            "ambiguous compile-time type '" + mc->typeName + "'");
                continue;
            }
            if (!info) {
                diag_.error(mc->line, mc->col,
                            "undefined compile-time type '" + mc->typeName + "'");
                continue;
            }
            if (!seenTypes.insert(info->decl->name).second) {
                diag_.error(mc->line, mc->col,
                            "metadata '" + info->decl->name + "' is mounted twice on the same declaration");
                continue;
            }
            // 未知字段
            for (const auto& ef : mc->fields) {
                bool known = false;
                for (const auto& fld : info->decl->fields)
                    if (fld.name == ef.name) { known = true; break; }
                if (!known)
                    diag_.error(mc->line, mc->col, "unknown field '" + ef.name + "'");
            }
            MountRecord rec;
            rec.decl = d.get();
            rec.meta = info->decl;
            rec.at = mc;
            rec.modulePath = modulePath_;
            rec.order = order++;
            for (const auto& fld : info->decl->fields) {
                const ASTNode* src = nullptr;
                for (const auto& ef : mc->fields)
                    if (ef.name == fld.name) { src = ef.value.get(); break; }
                if (!src) {
                    if (!fld.defaultExpr) {
                        diag_.error(mc->line, mc->col, "missing field '" + fld.name + "'");
                        continue;
                    }
                    src = fld.defaultExpr.get();
                }
                // 直接求值（幂等；A 阶段已把 #(...) 替换为字面量）
                Value v = evaluator_->evalExpr(*src, env).wait();
                rec.fields.push_back(MountField{fld.name, std::move(v)});
            }
            mountTable_->add(std::move(rec));
        }
    }
    // feature-21 Phase 5c §5.2（B4）：B 阶段末尾的两段式求值——挂载记录已收集完，
    // 统一求值 `by #f` 谓词，结果只写回 `MountRecord::byResults`（诊断留 5c-4 由 Sema 出）。
    evaluateMountPredicates();
}

// ============================================================
// feature-21 Phase 5c §5.2：`by #f` 谓词求值（只记录，不报错）
// ============================================================

void EvalPass::evaluateMountPredicates() {
    for (ct::MountRecord& rec : mountTable_->recordsMutable()) {          // N4：两段式写回
        if (rec.modulePath != modulePath_) continue;                      // N3：多文件同表
        if (!rec.meta || !rec.meta->mountWhere) continue;
        for (std::size_t i = 0; i < rec.meta->mountWhere->items.size(); ++i) {
            const WhereItem& item = rec.meta->mountWhere->items[i];
            if (!item.hasBound) continue;                                 // 只写目标 = 无界
            std::vector<std::size_t> path;
            evalByForItem(rec, i, item, path);
        }
    }
}

void EvalPass::evalByForItem(ct::MountRecord& rec, std::size_t itemIndex,
                             const WhereItem& item, std::vector<std::size_t>& path) {
    if (!ct::mountTargetMatches(*rec.decl, item.target)) return;          // B3：不匹配 ⇒ 跳过
    evalByForBound(rec, itemIndex, item.bound, path);
}

void EvalPass::evalByForBound(ct::MountRecord& rec, std::size_t itemIndex,
                              const Bound& b, std::vector<std::size_t>& path) {
    if (b.kind == Bound::Kind::By) {
        evalOneBy(rec, itemIndex, path, b);
    } else if (b.kind == Bound::Kind::Pack) {
        for (std::size_t k = 0; k < b.pack.size(); ++k) {                 // F2/N15：传 Bound 递归
            path.push_back(k);
            evalByForBound(rec, itemIndex, b.pack[k], path);
            path.pop_back();
        }
    }
    // Throws/Impl：Sema 负责（5c-4），这里跳过
}

void EvalPass::evalOneBy(ct::MountRecord& rec, std::size_t itemIndex,
                         const std::vector<std::size_t>& path, const Bound& b) {
    const std::string& name = b.name;
    bool amb = false;
    const FunInfo* fi = index_.fun(name, modulePath_, &amb);              // F8：bool* 出参
    auto record = [&](bool passed, std::string err) {
        rec.byResults.push_back(ByResult{itemIndex, path, name, passed, std::move(err)});
    };
    if (amb)  { record(false, "ambiguous compile-time function '#" + name + "'"); return; }
    if (!fi)  { record(false, "undefined compile-time function '#" + name + "'"); return; }
    if (!fi->isComptime) { record(false, "'by #" + name + "' must reference a '#fun'"); return; }
    if (fi->decl->params.size() != 1) {
        record(false, "'by #" + name + "' predicate must take exactly 1 parameter");
        return;
    }
    Value target = evaluator_->makeTargetView(rec);                       // public（N7）
    Evaluator::CurrentMountGuard g(*evaluator_, &rec);                    // B7
    try {
        const bool passed = evaluator_->callMountPredicate(
            *fi->decl, fi->typeParams, target, *rec.at);                  // N1/N2
        record(passed, "");                                               // F5：false 时 error 为空
    } catch (const EvalFailure& e) {
        record(false, e.message);                                         // F1：字段是 message
    }
}

// ============================================================
// feature-21 Phase 4a §3.6：回写守卫（`\x1f` 标记）
// ============================================================

bool EvalPass::containsComptimeOnly(const Value& v) const {
    // 递归判定：容器内也可能藏编译期专值（审查 🔴-2 v3）
    if (!v.s.empty() && v.s[0] == '\x1f') return true;
    for (const auto& e : v.elems)
        if (containsComptimeOnly(e)) return true;
    return false;
}

std::string EvalPass::displayNameOfComptimeValue(const Value& v) const {
    // feature-21 Phase 5c（N13/F6）：前缀剥离的**第三份副本**收敛到 `Sentinel.h`。
    // 旧实现手写 `substr(6)`/`substr(1)`，与 MetaCollect/Evaluator 分叉；现统一为
    // `ct::reflectViewTypeName`（`\x1fmeta.<T>`→`<T>`、`\x1freflect`→`reflect`、
    // `\x1freflect.X`→`reflect.X`）。
    if (!v.s.empty() && v.s[0] == '\x1f') return ct::reflectViewTypeName(v.s);
    for (const auto& e : v.elems)
        if (containsComptimeOnly(e)) return displayNameOfComptimeValue(e);
    return v.s;
}

// ============================================================
// 遍历辅助（§4.7 collectRuntimeNames）
// ============================================================

void EvalPass::collectRuntimeNames(const BlockStmt& block, std::set<std::string>& out) {
    for (const auto& s : block.stmts) {
        if (!s) continue;
        if (auto* d = dynamic_cast<const LetDecl*>(s.get())) {
            if (!d->names.empty()) for (const auto& n : d->names) out.insert(n);
            else out.insert(d->name);
            continue;
        }
        if (auto* d = dynamic_cast<const ConstDecl*>(s.get())) {
            if (!d->names.empty()) for (const auto& n : d->names) out.insert(n);
            else out.insert(d->name);
            continue;
        }
        if (auto* f = dynamic_cast<const ForStmt*>(s.get())) {
            out.insert(f->itemName);
            if (f->body) collectRuntimeNames(*f->body, out);
            continue;
        }
        if (auto* y = dynamic_cast<const SyncForStmt*>(s.get())) {
            out.insert(y->itemName);
            if (y->body) collectRuntimeNames(*y->body, out);
            continue;
        }
        if (auto* b = dynamic_cast<const BlockStmt*>(s.get())) {
            collectRuntimeNames(*b, out);
            continue;
        }
        if (auto* i = dynamic_cast<const IfStmt*>(s.get())) {
            if (i->thenBranch) collectRuntimeNames(*i->thenBranch, out);
            for (const auto& [condition, body] : i->elseIfs) if (body) collectRuntimeNames(*body, out);
            if (i->elseBranch) collectRuntimeNames(*i->elseBranch, out);
            continue;
        }
        if (auto* w = dynamic_cast<const WhileStmt*>(s.get())) {
            if (w->body) collectRuntimeNames(*w->body, out);
            continue;
        }
        if (auto* l = dynamic_cast<const LockStmt*>(s.get())) {
            if (l->body) collectRuntimeNames(*l->body, out);
            continue;
        }
        if (auto* sp = dynamic_cast<const SpawnStmt*>(s.get())) {
            for (const auto& p : sp->params) out.insert(p.name);
            for (const auto& sb : sp->body) if (sb) {
                if (auto* b = dynamic_cast<const BlockStmt*>(sb.get())) collectRuntimeNames(*b, out);
            }
            continue;
        }
        if (auto* m = dynamic_cast<const MatchStmt*>(s.get())) {
            for (const auto& [pattern, body] : m->cases) {
                if (auto* tp = dynamic_cast<const TypePattern*>(pattern.get()))
                    out.insert(tp->varName);
                if (auto* b = dynamic_cast<const BlockStmt*>(body.get()))
                    collectRuntimeNames(*b, out);
            }
            continue;
        }
        if (auto* t = dynamic_cast<const TryCatchStmt*>(s.get())) {
            if (t->tryBody) collectRuntimeNames(*t->tryBody, out);
            out.insert(t->catchVar);
            if (t->catchBody) collectRuntimeNames(*t->catchBody, out);
            continue;
        }
        if (auto* f = dynamic_cast<const FunDecl*>(s.get())) {
            for (const auto& p : f->params) out.insert(p.name);
            if (f->body) collectRuntimeNames(*f->body, out);
            continue;
        }
    }
}

// ============================================================
// 声明层（1A）
// ============================================================

void EvalPass::walkDecl(Decl& d) {
    if (isComptimeDecl(d)) return;                 // 1A：不进入 #fun/#type/#const 体

    // feature-21 Phase 4a §3.3/§3.4：挂载前缀（`#X{...}` / `#X(...)`）的字段值在
    // Meta 阶段（A）遍历求值；C 阶段前缀**不是**运行期表达式槽 —— 若走 walkExpr，
    // `#X{...}` 会被误报成「cannot be used in runtime code」（A1/A3 是合法挂载）。
    if (phase_ == Phase::Meta) {
        std::set<std::string> metaNames;           // 元数据值无自由变量
        for (auto& p : d.metaPrefixes)
            if (p) walkExpr(p, metaNames);
    }

    if (auto* f = dynamic_cast<FunDecl*>(&d)) {
        std::set<std::string> names = moduleRuntimeNames_;
        for (const auto& p : f->params) names.insert(p.name);
        if (f->body) collectRuntimeNames(*f->body, names);
        for (auto& p : f->params) walkExpr(p.defaultExpr, names);
        if (f->body) walkBlock(*f->body, names);
        return;
    }
    if (auto* m = dynamic_cast<MethodDecl*>(&d)) {
        std::set<std::string> names = moduleRuntimeNames_;
        names.insert("self");
        for (const auto& p : m->params) names.insert(p.name);
        if (m->body) collectRuntimeNames(*m->body, names);
        for (auto& p : m->params) walkExpr(p.defaultExpr, names);
        if (m->body) walkBlock(*m->body, names);
        return;
    }
    if (auto* i = dynamic_cast<InterfaceDecl*>(&d)) {
        for (auto& sig : i->methods) {
            std::set<std::string> names = moduleRuntimeNames_;
            names.insert("self");
            for (const auto& p : sig.params) names.insert(p.name);
            if (sig.defaultBody) collectRuntimeNames(*sig.defaultBody, names);
            for (auto& p : sig.params) walkExpr(p.defaultExpr, names);
            if (sig.defaultBody) walkBlock(*sig.defaultBody, names);
        }
        return;
    }
    if (auto* l = dynamic_cast<LetDecl*>(&d)) { walkExpr(l->initializer, moduleRuntimeNames_); return; }
    if (auto* c = dynamic_cast<ConstDecl*>(&d)) { walkExpr(c->initializer, moduleRuntimeNames_); return; }
}

// ============================================================
// 语句层（P3C-10 全语句覆盖）
// ============================================================

void EvalPass::walkStmt(Stmt& s, const std::set<std::string>& runtimeNames) {
    if (auto* b = dynamic_cast<BlockStmt*>(&s)) { walkBlock(*b, runtimeNames); return; }
    if (auto* e = dynamic_cast<ExprStmt*>(&s)) {
        const bool wasValue = dynamic_cast<EvalExpr*>(e->expr.get()) ||
                        dynamic_cast<EvalBlockExpr*>(e->expr.get()) ||
                        dynamic_cast<MetaCallExpr*>(e->expr.get()) ||
                        dynamic_cast<MetaMemberExpr*>(e->expr.get());
        walkExpr(e->expr, runtimeNames);
        if (wasValue) {
            diag_.error(e->line, e->col, "value cannot be used as a statement");
            ok_ = false;
        }
        return;
    }
    if (auto* d = dynamic_cast<LetDecl*>(&s)) { walkExpr(d->initializer, runtimeNames); return; }
    if (auto* d = dynamic_cast<ConstDecl*>(&s)) { walkExpr(d->initializer, runtimeNames); return; }
    if (auto* r = dynamic_cast<ReturnStmt*>(&s)) { walkExpr(r->expr, runtimeNames); return; }
    if (auto* t = dynamic_cast<ThrowStmt*>(&s)) { walkExpr(t->expr, runtimeNames); return; }
    if (auto* i = dynamic_cast<IfStmt*>(&s)) {
        walkExpr(i->condition, runtimeNames);
        if (i->thenBranch) walkBlock(*i->thenBranch, runtimeNames);
        for (auto& [condition, body] : i->elseIfs) {
            walkExpr(condition, runtimeNames);
            if (body) walkBlock(*body, runtimeNames);
        }
        if (i->elseBranch) walkBlock(*i->elseBranch, runtimeNames);
        return;
    }
    if (auto* w = dynamic_cast<WhileStmt*>(&s)) {
        walkExpr(w->condition, runtimeNames);
        if (w->body) walkBlock(*w->body, runtimeNames);
        return;
    }
    if (auto* f = dynamic_cast<ForStmt*>(&s)) {
        walkExpr(f->iterable, runtimeNames);
        std::set<std::string> names = runtimeNames;
        names.insert(f->itemName);
        if (f->body) walkBlock(*f->body, names);
        return;
    }
    if (const auto* l = dynamic_cast<LoopStmt*>(&s)) {
        if (l->body) walkBlock(*l->body, runtimeNames);
        return;
    }
    if (const auto* t = dynamic_cast<TryCatchStmt*>(&s)) {
        if (t->tryBody) walkBlock(*t->tryBody, runtimeNames);
        std::set<std::string> names = runtimeNames;
        names.insert(t->catchVar);
        if (t->catchBody) walkBlock(*t->catchBody, names);
        return;
    }
    if (auto* y = dynamic_cast<SyncStmt*>(&s)) {
        walkExpr(y->maxExpr, runtimeNames);
        if (y->body) walkBlock(*y->body, runtimeNames);
        return;
    }
    if (auto* y = dynamic_cast<SyncForStmt*>(&s)) {
        walkExpr(y->maxExpr, runtimeNames);
        walkExpr(y->iterable, runtimeNames);
        std::set<std::string> names = runtimeNames;
        names.insert(y->itemName);
        if (y->body) walkBlock(*y->body, names);
        return;
    }
    if (auto* l = dynamic_cast<LockStmt*>(&s)) {
        for (auto& e : l->lockExprs) walkExpr(e, runtimeNames);
        if (l->body) walkBlock(*l->body, runtimeNames);
        return;
    }
    if (auto* sp = dynamic_cast<SpawnStmt*>(&s)) {
        std::set<std::string> names = runtimeNames;
        for (auto& p : sp->params) { names.insert(p.name); walkExpr(p.defaultExpr, names); }
        for (auto& a : sp->args) walkExpr(a, names);
        for (auto& sb : sp->body) if (sb) walkStmt(*sb, names);
        walkExpr(sp->callExpr, names);
        return;
    }
    if (auto* m = dynamic_cast<MatchStmt*>(&s)) {
        walkExpr(m->expr, runtimeNames);
        for (auto& [pattern, body] : m->cases) {
            std::set<std::string> names = runtimeNames;
            if (const auto* tp = dynamic_cast<TypePattern*>(pattern.get()))
                names.insert(tp->varName);
            if (auto* cb = dynamic_cast<BlockStmt*>(body.get())) walkBlock(*cb, names);
            else if (auto* st = dynamic_cast<Stmt*>(body.get())) walkStmt(*st, names);
            else if (body) walkExpr(body, names);
        }
        return;
    }
    if (const auto* f = dynamic_cast<FunDecl*>(&s)) {
        if (!isComptimeDecl(*f) && f->body) {
            std::set<std::string> names = runtimeNames;
            for (const auto& p : f->params) names.insert(p.name);
            walkBlock(*f->body, names);
        }
        return;
    }
    // 其余语句（Break/Continue 等）无表达式子槽。
}

void EvalPass::walkBlock(const BlockStmt& block, const std::set<std::string>& runtimeNames) {
    for (auto& s : block.stmts)
        if (s) walkStmt(*s, runtimeNames);
}

// ============================================================
// 表达式层（2A）
// ============================================================

void EvalPass::walkExpr(std::unique_ptr<ASTNode>& slot,
                        const std::set<std::string>& runtimeNames) {
    if (!slot) return;
    if (dynamic_cast<QuoteExpr*>(slot.get()))
        return;                                    // Phase 6：引号节点不进入

    // feature-21 Phase 4a §3.5：`MetaConstructExpr` 按阶段分派
    if (auto* mc = dynamic_cast<MetaConstructExpr*>(slot.get())) {
        if (phase_ == Phase::Meta) {
            // A 阶段：只遍历字段值（嵌套构造/求值），不替换构造本身
            for (auto& f : mc->fields)
                if (f.value) walkExpr(f.value, runtimeNames);
            return;
        }
        // C 阶段：出现在运行期表达式槽 ⇒ 编译期类型不能进运行期（统一文案）
        diag_.error(mc->line, mc->col,
                    "compile-time type '" + mc->typeName + "' cannot be used in runtime code");
        return;
    }

    // 回写点 = 被替换节点的位置：整棵生成子树沿用同一 line/col（S1 二-3）。
    const int atLine = slot->line;
    const int atCol = slot->col;

    // feature-21 Phase 4a §3.6：回写守卫。编译期专属值（`\x1f` 标记，递归检查）
    // 不得回写成运行期字面量 —— Expr 阶段报统一文案；Meta 阶段保留原节点
    // （B 阶段重新求值，审查 🟡-3 终审）。
    auto guarded = [&](const Value& v) {
        if (!containsComptimeOnly(v)) return false;
        if (phase_ == Phase::Expr)
            diag_.error(atLine, atCol,
                        "compile-time type '" + displayNameOfComptimeValue(v) +
                            "' cannot be used in runtime code");
        return true;
    };

    if (auto* e = dynamic_cast<EvalExpr*>(slot.get())) {
        Env env;
        evaluator_->setRuntimeNames(runtimeNames);
        Value v = evaluator_->evalExpr(*e->expr, env).wait();
        if (guarded(v)) return;                    // 不替换槽
        slot = valueToAst(v, atLine, atCol);
        ++replaced_;
        return;
    }
    if (auto* b = dynamic_cast<EvalBlockExpr*>(slot.get())) {
        Env env;
        evaluator_->setRuntimeNames(runtimeNames);
        auto [flow, value] = evaluator_->evalBlock(*b->block, env).wait();
        if (flow == Flow::Break || flow == Flow::Continue) {
            diag_.error(b->line, b->col, "break/continue outside loop in compile-time block");
            ok_ = false;
            return;
        }
        if (flow != Flow::Return) {
            diag_.error(b->line, b->col, "compile-time block must return a value");
            ok_ = false;
            return;
        }
        if (guarded(value)) return;                // 不替换槽
        slot = valueToAst(value, atLine, atCol);
        ++replaced_;
        return;
    }
    if (auto* m = dynamic_cast<MetaCallExpr*>(slot.get())) {
        // callee 是调用目标，不是值引用：只递归 args（与 Phase 2 D-3 同规则）
        for (auto& a : m->args) walkExpr(a, runtimeNames);
        Env env;
        evaluator_->setRuntimeNames(runtimeNames);
        Value v = evaluator_->evalMetaCall(*m, env).wait();
        if (guarded(v)) return;                    // 不替换槽
        slot = valueToAst(v, atLine, atCol);
        ++replaced_;
        return;
    }
    if (auto* mm = dynamic_cast<MetaMemberExpr*>(slot.get())) {
        walkExpr(mm->base, runtimeNames);
        Env env;
        evaluator_->setRuntimeNames(runtimeNames);
        Value v = evaluator_->evalExpr(*mm, env).wait();
        if (guarded(v)) return;                    // 不替换槽
        slot = valueToAst(v, atLine, atCol);
        ++replaced_;
        return;
    }

    // P3C-17：FunExpr 的 body 是 Block 槽，不能交给 walkExpr 当表达式递归
    if (auto* fe = dynamic_cast<FunExpr*>(slot.get())) {
        std::set<std::string> names = runtimeNames;
        for (auto& p : fe->params) {
            names.insert(p.name);
            walkExpr(p.defaultExpr, names);
        }
        if (fe->body) walkBlock(*fe->body, names);
        return;
    }

    // P3C-2：所有其余表达式子槽统一递归；Block 槽走 walkBlock（P3C-17）
    forEachExprChild(*slot, [&](std::unique_ptr<ASTNode>& child) {
        if (const auto* b = dynamic_cast<BlockStmt*>(child.get())) {
            walkBlock(*b, runtimeNames);
            return;
        }
        walkExpr(child, runtimeNames);
    });
}

// ============================================================
// §4.8 值回写
// ============================================================

void EvalPass::walkDecls(const Program& program) {
    moduleRuntimeNames_.clear();
    for (auto& d : program.decls) {
        if (!d) continue;
        if (const auto* l = dynamic_cast<LetDecl*>(d.get())) {
            if (!l->names.empty()) for (const auto& n : l->names) moduleRuntimeNames_.insert(n);
            else moduleRuntimeNames_.insert(l->name);
        } else if (const auto* c = dynamic_cast<ConstDecl*>(d.get())) {
            if (!c->names.empty()) for (const auto& n : c->names) moduleRuntimeNames_.insert(n);
            else moduleRuntimeNames_.insert(c->name);
        }
    }
    for (auto& d : program.decls)
        if (d) walkDecl(*d);
}

std::unique_ptr<TypeExpr> EvalPass::typeExprFromString(const std::string& text,
                                                       const int line, const int col) {
    std::string s = trimCopy(text);
    if (s.empty()) return nullptr;

    // 联合类型：`int | string`（顶层竖线）
    if (hasTopLevel(s, '|')) {
        auto u = std::make_unique<UnionType>();
        for (const auto& part : splitTopLevel(s, '|')) {
            if (auto t = typeExprFromString(part, line, col)) u->types.push_back(std::move(t));
        }
        u->line = line;
        u->col = col;
        return u;
    }
    // 列表类型：`[T]`
    if (s.size() >= 2 && s.front() == '[' && s.back() == ']') {
        auto l = std::make_unique<ListType>();
        l->elementType = typeExprFromString(s.substr(1, s.size() - 2), line, col);
        l->line = line;
        l->col = col;
        return l;
    }
    // 泛型实例化：`Foo<A, B>`（右尖括号收尾，内部允许嵌套）
    if (const std::size_t lp = s.find('<'); lp != std::string::npos && s.back() == '>') {
        auto n = std::make_unique<NamedType>();
        n->name = trimCopy(s.substr(0, lp));
        for (const auto& part : splitTopLevel(s.substr(lp + 1, s.size() - lp - 2), ',')) {
            auto t = typeExprFromString(part, line, col);
            if (t) n->typeArgs.push_back(std::move(t));
        }
        n->line = line;
        n->col = col;
        return n;
    }
    auto n = std::make_unique<NamedType>();
    n->name = s;
    n->line = line;
    n->col = col;
    return n;
}

std::unique_ptr<ASTNode> EvalPass::valueToAst(const Value& v, const int line, const int col) {
    switch (v.kind) {
        case Value::Kind::Int: {
            auto n = std::make_unique<IntLiteral>();
            n->value = v.i;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Float: {
            auto n = std::make_unique<FloatLiteral>();
            n->value = v.f;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Bool: {
            auto n = std::make_unique<BoolLiteral>();
            n->value = v.b;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::String: {
            auto n = std::make_unique<StringLiteral>();
            n->value = v.s;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::None: {
            auto n = std::make_unique<NoneLiteral>();
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::List: {
            auto n = std::make_unique<ListExpr>();
            for (const auto& e : v.elems) n->elements.push_back(valueToAst(e, line, col));
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Record: {
            auto n = std::make_unique<RecordExpr>();
            n->typeName = v.s;
            for (std::size_t k = 0; k < v.elems.size(); ++k) {
                RecordField f;
                f.name = k < v.names.size() ? v.names[k] : std::string();
                f.value = valueToAst(v.elems[k], line, col);
                n->fields.push_back(std::move(f));
            }
            // S5（S1 二-2）：typeArgs 由类型串解析成真实 TypeExpr，
            // `Box<Box<int>>` / `[int]` 不再被压平成裸名。
            if (v.type) for (const auto& ta : v.type->typeArgs) {
                if (auto t = typeExprFromString(ta, line, col)) n->typeArgs.push_back(std::move(t));
            }
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Enum: {
            auto obj = std::make_unique<Identifier>();
            obj->name = v.s;
            obj->line = line; obj->col = col;
            auto n = std::make_unique<MemberAccessExpr>();
            n->object = std::move(obj);
            n->member = v.variant;
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Optional: {
            auto callee = std::make_unique<Identifier>();
            callee->name = v.hasValue ? "some" : "none";
            callee->line = line; callee->col = col;
            auto n = std::make_unique<CallExpr>();
            n->callee = std::move(callee);
            if (v.hasValue && !v.elems.empty())
                n->args.push_back(valueToAst(v.elems.front(), line, col));
            n->line = line; n->col = col;
            return n;
        }
        case Value::Kind::Union: {
            if (v.elems.empty()) {
                auto n = std::make_unique<NoneLiteral>();
                n->line = line; n->col = col;
                return n;
            }
            return valueToAst(v.elems.front(), line, col);
        }
    }
    auto n = std::make_unique<NoneLiteral>();
    n->line = line; n->col = col;
    return n;
}

} // namespace Aura::ct

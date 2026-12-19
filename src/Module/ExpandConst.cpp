// ============================================================
// feature-21 Phase 2 · S4：ConstTable + `#const` 展开 pass + 残留/删除/规模 + unquote
//
// 权威：change.md §3.3 / §3.4.1–§3.4.6 / §3.6.1 / §8 附录 A / §11（N-*）
// 绠€鎶ワ細scripts/f21_p2_s4_brief.md
//
// 结构：
//   1) 路径辅助（dirOfPath：originFile → 定义处目录；路径解析本身走
//      ModuleManager::resolveImportPathFrom，见 D-4 收口）
//   2) TreeWalker  —— 附录 A 三张表 + §8.4 嵌套载体的**唯一**结构遍历骨架
//                      （AstWalk.h 只有 forEachExprChild，不能扩；三张表的 Stmt/Block/Decl
//                        分派在本文件内实现，命名与 §3.4.1 对齐）
//   3) TableBuilder / RewriteWalker / ResidualWalker / UnquoteWalker / ConstRemover / CountWalker
//   4) §3.3–§3.4.5 的公开函数
//
// 终止性（R5）：替换后**不进入**刚插入的克隆（TreeWalker::exprSlot 在 onMetaValueRef 后直接
//   return）；unquote 拼接内容递归展开时受 kMaxUnquoteDepth 约束（本批新增，见报告 D-6）。
// ============================================================

#include "ExpandConst.h"

// feature-24 批 7（D2）：`#const` 跨模块可见性改走统一 CrossModuleContext::visibleDecls
#include "../Metadata/BuiltinModules.h"
#include "../Metadata/CrossModuleContext.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <filesystem>
#include <ranges>
#include <string>
#include <utility>

namespace Aura {
namespace {

namespace fs = std::filesystem;

// unquote 拼接的递归上限（正常程序深度远小于此；用于保证「拼接内容里再出现裸名」不会挂死）
constexpr int kMaxUnquoteDepth = 64;

// ============================================================
// 1) 路径辅助
// ============================================================

// 目录部分（file 为空 ⇒ 空串；无父目录 ⇒ "."）
std::string dirOfPath(const std::string& file) {
    if (file.empty()) return {};
    const fs::path p = fsPath(file);
    const fs::path parent = p.parent_path();
    return parent.empty() ? std::string(".") : pathString(parent);
}

// 复刻 ModuleManager::resolveImportPath 的 4 步语义（① 相对导入者目录 ② 补 ".aura"
// ③ 作为绝对路径 ④ 补 ".aura"）；bug-109 的 ACP/UTF-8 双口径同样沿用。
// ⚠️ S5 已落地 ModuleManager::resolveImportPathFrom ⇒ 本函数已删除，调用点改走
//    `mgr.resolveImportPathFrom(...)`（D-4 收口）。

// 复刻 Parser 的挂载白名单（DeclParser.cpp:9 的 isMountableDecl 是文件内 static，够不着）。
// N-10：裸名展开成 MetaConstructExpr 后必须重做一遍该校验。
bool isMountableDeclLike(const Decl& d) {
    if (auto* f = dynamic_cast<const FunDecl*>(&d)) return !f->isComptime;
    return dynamic_cast<const MethodDecl*>(&d) != nullptr
        || dynamic_cast<const TypeDecl*>(&d) != nullptr
        || dynamic_cast<const InterfaceDecl*>(&d) != nullptr;
}

// 诊断用：编译期调用/成员的展示名（`#f` / `#X.m`）
std::string metaCalleeName(const ASTNode* n) {
    if (!n) return {"?"};
    if (auto* r = dynamic_cast<const MetaValueRefExpr*>(n)) return r->name;
    if (auto* m = dynamic_cast<const MetaMemberExpr*>(n)) return metaCalleeName(m->base.get()) + "." + m->member;
    return {"?"};
}

std::vector<std::string> sortedFileKeys(const WorkingMap& working) {
    std::vector<std::string> keys;
    keys.reserve(working.size());
    for (const auto& key : working | std::views::keys) keys.push_back(key);
    std::ranges::sort(keys);   // 诊断顺序确定性（unordered_map 迭代序不可依赖）
    return keys;
}

// ============================================================
// 1.5) 诊断归属（S5-F1）：每文件一份局部引擎，作用域结束时并入调用者引擎
//
// 为什么：DiagnosticEngine::report 在**报告时刻**把 fileName_ 快照进 Diagnostic::file。
// 多文件主流程里调用者引擎的 fileName_ 恒指向入口文件（main.cpp:689），于是 sub/m.aura
// 里的 `#N` 会打成 `--> main.aura:7:12`（行号来自 m.aura、文件名来自 main.aura = 串档）。
// 这里只改**归属**：局部引擎的 fileName_ 设成当前正在扫描的文件，报完 mergeFrom 回
// 调用者 —— 调用者引擎自己的 fileName_ 不受影响（driver 之后的诊断仍归入口文件）。
// 展开语义、诊断文案、行列号一律不变（见 scripts/f21_p2_s5_f1_report.md §4）。
// ============================================================
class FileDiagScope {
public:
    FileDiagScope(DiagnosticEngine& sink, const std::string& file) : sink_(sink) {
        local_.setFileName(file);
    }
    ~FileDiagScope() { sink_.mergeFrom(local_); }
    FileDiagScope(const FileDiagScope&) = delete;
    FileDiagScope& operator=(const FileDiagScope&) = delete;

    DiagnosticEngine& engine() { return local_; }

private:
    DiagnosticEngine& sink_;
    DiagnosticEngine  local_;
};

// ============================================================
// 2) TreeWalker —— 结构遍历骨架（附录 A §8.1/§8.2/§8.3/§8.4）
//
// 槽类型约定（N-3：三张表不跨表传引用）：
//   exprSlot(unique_ptr<ASTNode>&)  / typeSlot(unique_ptr<TypeExpr>&)
//   stmtSlot(unique_ptr<Stmt>&)     / blockSlot(unique_ptr<BlockStmt>&)
//   declSlot(unique_ptr<Decl>&)
//
// 子类只重写语义钩子：onVisit / onBlockEnter / onBlockLeave / onMetaValueRef /
// onMetaCallInExpr / onDecl / declVector / stmtVector。
// ============================================================
class TreeWalker {
public:
    virtual ~TreeWalker() = default;

    void program(Program& p) { declVector(p.decls); }

    // ---- 槽入口 ----
    void declSlot(const std::unique_ptr<Decl>& slot) {
        if (!slot) return;
        onVisit(*slot);
        Decl& d = *slot;
        // 声明前缀也是 AST 的一部分（`#X{ p = #N }` 里的 #N 必须展开）；
        // 裸名 `#Q` 属**声明位**，留给 applyUnquotes（不能按表达式位报 N-13）。
        for (auto& p : d.metaPrefixes) {
            if (!p) continue;
            if (dynamic_cast<MetaValueRefExpr*>(p.get())) continue;
            const bool saved = inDeclPrefix_;
            inDeclPrefix_ = true;
            exprSlot(p);
            inDeclPrefix_ = saved;
        }
        if (onDecl(d)) return;            // 钩子已自行处理子节点
        declChildren(d);
    }

    void stmtSlot(std::unique_ptr<Stmt>& slot) {
        if (!slot) return;
        if (dynamic_cast<Decl*>(slot.get()) != nullptr) {             // N-14：块级 Decl 转 rewriteDecl
            std::unique_ptr<Decl> tmp(dynamic_cast<Decl*>(slot.release()));
            declSlot(tmp);
            slot.reset(static_cast<Stmt*>(tmp.release()));
            return;
        }
        onVisit(*slot);
        if (auto* b = dynamic_cast<BlockStmt*>(slot.get())) {          // §8.3：块槽走块路径
            blockBody(*b);
            return;
        }
        stmtChildren(*slot);
    }

    void blockSlot(const std::unique_ptr<BlockStmt>& slot) {
        if (!slot) return;
        onVisit(*slot);
        blockBody(*slot);
    }

    void exprSlot(std::unique_ptr<ASTNode>& slot) {
        if (!slot) return;
        onVisit(*slot);
        if (stopSubtree(*slot)) return;                                // D-3：引述子树不重定位（D6'）
        if (dynamic_cast<MetaValueRefExpr*>(slot.get())) {             // 替换点（§3.4.2）
            if (!inDeclPrefix_) onMetaValueRef(slot);
            return;                                                    // 叶：替换后不再下钻（R5）
        }
        if (dynamic_cast<TypeExpr*>(slot.get())) return;               // §8.5：类型族在本 pass 为叶
        // change.md §4.9（A15）：`#{ ... }` 的 block 是**块作用域**，必须成为新的块入口
        // （作用域栈 / 块内 `#const` 的收集·展开·删除全部在 blockBody 里）。
        // 不能把 EvalBlockExpr 当普通表达式继续下钻 —— 下钻会绕过作用域记账。
        if (const auto* eb = dynamic_cast<EvalBlockExpr*>(slot.get())) {
            if (eb->block) {
                onVisit(*eb->block);
                blockBody(*eb->block);
            }
            return;
        }
        if (auto* mc = dynamic_cast<MetaCallExpr*>(slot.get())) {
            if (!inDeclPrefix_) {
                if (onMetaCallInExpr(slot)) return;
            }
            // callee 是**编译期调用目标**（`#f` / `#X.m`），不是 `#const` 值引用 ⇒ 两遍都不下钻
            // callee（否则残留检查会误报 `reference '#g' is not defined`），只递归实参。
            //
            // P5-5r（主人 2026-11-24 裁定 C）：`#reflect.type(#T)` 的实参是**类型名**而不是
            // 运行期身份 ⇒ 实参位的裸 `#T` 一律豁免（ExpandConst 不判可见性 / 存在性，
            // 全部交给 Eval 的 TypeIndex：同模块优先 / 跨模块仅 pub / 多 pub ambiguous）。
            // 只在实参上生效：callee 不下钻；处理完恢复
            // （嵌套的其它 `#f(...)` 会自行覆盖/恢复，故外层兄弟实参仍处于豁免态）。
            bool isReflectType = false;
            if (auto* mm = dynamic_cast<MetaMemberExpr*>(mc->callee.get())) {
                if (auto* base = dynamic_cast<MetaValueRefExpr*>(mm->base.get()))
                    isReflectType = (base->name == "reflect" && mm->member == "type");
            }
            const bool saved = inReflectTypeArg_;
            inReflectTypeArg_ = isReflectType;
            for (auto& a : mc->args) exprSlot(a);
            inReflectTypeArg_ = saved;
            return;
        }
        exprChildren(slot);
    }

    void typeSlot(std::unique_ptr<TypeExpr>& slot) {
        if (!slot) return;
        // feature-21 P8（B7）：类型位**不再是叶** —— 至少数组长度表达式可被展开
        //   （`[0; #n]` / `#fixed(int, #n)`）。下钻后仍用同一 exprSlot 处理表达式位。
        //   注：当前 Parser 只产 `[T]`（ListType 无长度字段）/ 无 `#fixed` 语法 ⇒
        //   本批实际只递归子类型槽；语法落地后自动覆盖，无需再改本 pass。
        if (auto* l = dynamic_cast<ListType*>(slot.get())) {
            typeSlot(l->elementType);
            return;
        }
        if (auto* n = dynamic_cast<NamedType*>(slot.get())) {
            if (!n->typeArgs.empty()) {
                for (auto& a : n->typeArgs) typeSlot(a);
                return;
            }
        }
        if (auto* r = dynamic_cast<RecordType*>(slot.get())) {
            if (!r->fields.empty()) {
                for (auto& f : r->fields) typeSlot(f.type);
                return;
            }
        }
        if (auto* u = dynamic_cast<UnionType*>(slot.get())) {
            for (auto& x : u->types) typeSlot(x);
            return;
        }
        if (auto* tp = dynamic_cast<TupleTypeExpr*>(slot.get())) {
            for (auto& e : tp->elementTypes) typeSlot(e);
            return;
        }
        if (auto* fn = dynamic_cast<FunctionType*>(slot.get())) {
            for (auto& p : fn->paramTypes) typeSlot(p);
            typeSlot(fn->returnType);
            return;
        }
        if (auto* en = dynamic_cast<EnumTypeExpr*>(slot.get())) {
            for (auto& b : en->bindingTypes) typeSlot(b);
            return;
        }
        // 其余（GenericTypeRef / 无实参的标量命名类型 / 空 record）：保持叶语义（计数口径不变）
        std::unique_ptr<ASTNode> proxy(slot.release());
        exprSlot(proxy);
        slot.reset(dynamic_cast<TypeExpr*>(proxy.release()));
    }

    void patternSlot(const std::unique_ptr<Pattern>& p) {
        if (!p) return;
        if (auto* c = dynamic_cast<ConstantPattern*>(p.get())) {       // 常量模式的值是表达式位
            exprSlot(c->value);
            return;
        }
        if (const auto* g = dynamic_cast<GroupPattern*>(p.get())) {
            for (auto& a : g->alts) patternSlot(a);
            return;
        }
        // TypePattern / WildcardPattern：无 AST 子节点
    }

protected:
    // ---- 容器（Unquotes 会拼接、ConstRemover 会删除，故做成虚函数） ----
    virtual void declVector(std::vector<std::unique_ptr<Decl>>& v) {
        for (auto& d : v) declSlot(d);
    }
    virtual void stmtVector(std::vector<std::unique_ptr<Stmt>>& v) {
        for (auto& s : v) stmtSlot(s);
    }

    // ---- 语义钩子 ----
    virtual void onVisit(ASTNode&) {}
    virtual void onBlockEnter(const BlockStmt&) {}
    virtual void onBlockLeave(const BlockStmt&) {}
    virtual void onMetaValueRef(std::unique_ptr<ASTNode>&) {}          // 表达式位的裸 `#name`
    virtual bool onMetaCallInExpr(std::unique_ptr<ASTNode>&) { return false; }  // 表达式位的 `#f(...)`
    virtual bool onDecl(Decl&) { return false; }
    // D-3：返回 true ⇒ 该节点子树**整体跳过**（当前只有引述体用：`QuoteExpr` 不重定位）。
    virtual bool stopSubtree(ASTNode&) { return false; }

    void blockBody(BlockStmt& b) {
        onBlockEnter(b);
        stmtVector(b.stmts);
        onBlockLeave(b);
    }

    void paramsVector(std::vector<Param>& ps) {                        // §8.4 Param::defaultExpr
        for (auto& p : ps) {
            typeSlot(p.type);
            if (p.defaultExpr) exprSlot(p.defaultExpr);
        }
    }

    // ---- P5-5r（主人 2026-11-24 裁定 C）：`#reflect.type(#T)` 的实参位 ----
    // ⚠️ 必须放在 **protected** 段：子类 RewriteWalker / ResidualWalker 要读它
    //    （private 起于下方 `private:`，放那里子类就读不到）。
    // 只做**语法位识别**：表示「当前正在遍历 `#reflect.type(...)` 的实参」；
    // 可见性 / 存在性 / 歧义一律不在本 pass 判定（交给 Eval 的 TypeIndex）。
    bool inReflectTypeArg_ = false;

private:
    // ---- §8.1 Expr：子槽由 AstWalk.h 的 forEachExprChild 产出 ----
    void exprChildren(std::unique_ptr<ASTNode>& slot) {
        forEachExprChild(*slot, [this](std::unique_ptr<ASTNode>& child) {
            if (!child) return;
            if (dynamic_cast<BlockStmt*>(child.get()) != nullptr) {
                // AstWalk 的 Block 代理（release → ASTNode → restore）：这里必须接住 BlockStmt，
                // 否则会落进 forEachExprChild 的「未知节点」分支（AstWalk.h:39 / §8.3）。
                std::unique_ptr<BlockStmt> tb(dynamic_cast<BlockStmt*>(child.release()));
                onVisit(*tb);
                blockBody(*tb);
                child = std::move(tb);
                return;
            }
            exprSlot(child);
        });
    }

    // ---- §8.2 Stmt ----
    void stmtChildren(Stmt& s) {
        if (auto* e = dynamic_cast<ExprStmt*>(&s))   { exprSlot(e->expr); return; }
        if (auto* e = dynamic_cast<ReturnStmt*>(&s)) { exprSlot(e->expr); return; }
        if (auto* e = dynamic_cast<ThrowStmt*>(&s))  { exprSlot(e->expr); return; }
        if (auto* i = dynamic_cast<IfStmt*>(&s)) {
            exprSlot(i->condition);
            blockSlot(i->thenBranch);
            for (auto& [condition, body] : i->elseIfs) { exprSlot(condition); blockSlot(body); }
            blockSlot(i->elseBranch);
            return;
        }
        if (auto* w = dynamic_cast<WhileStmt*>(&s)) { exprSlot(w->condition); blockSlot(w->body); return; }
        if (const auto* l = dynamic_cast<LoopStmt*>(&s))  { blockSlot(l->body); return; }
        if (auto* f = dynamic_cast<ForStmt*>(&s))   { exprSlot(f->iterable); blockSlot(f->body); return; }
        if (const auto* t = dynamic_cast<TryCatchStmt*>(&s)) { blockSlot(t->tryBody); blockSlot(t->catchBody); return; }
        if (auto* y = dynamic_cast<SyncStmt*>(&s))  { exprSlot(y->maxExpr); blockSlot(y->body); return; }
        if (auto* k = dynamic_cast<LockStmt*>(&s)) {
            for (auto& x : k->lockExprs) exprSlot(x);
            blockSlot(k->body);
            return;
        }
        if (auto* sp = dynamic_cast<SpawnStmt*>(&s)) {
            // 偏差 D-5：SpawnStmt::body 是 vector<unique_ptr<Stmt>>（非 BlockStmt）⇒ 无独立
            //            BlockStmt 作用域；语句用同一 stmtVector 规则遍历（拼接/删除同样生效）。
            paramsVector(sp->params);
            for (auto& a : sp->args) exprSlot(a);
            exprSlot(sp->callExpr);
            stmtVector(sp->body);
            return;
        }
        if (auto* sf = dynamic_cast<SyncForStmt*>(&s)) {
            exprSlot(sf->maxExpr);
            exprSlot(sf->iterable);
            blockSlot(sf->body);
            return;
        }
        if (auto* m = dynamic_cast<MatchStmt*>(&s)) {
            exprSlot(m->expr);
            for (auto& [pattern, body] : m->cases) {
                // 偏差 D-2：Pattern 不是 ASTNode（AstWalk 覆盖不到）⇒ 本文件内自建遍历
                patternSlot(pattern);
                if (auto* b = dynamic_cast<BlockStmt*>(body.get())) {
                    onVisit(*b);
                    blockBody(*b);
                } else {
                    exprSlot(body);
                }
            }
            return;
        }
        if (dynamic_cast<BreakStmt*>(&s) || dynamic_cast<ContinueStmt*>(&s)) return;
        // feature-21 Phase 6：语句位 Code 注入的占位——`value` 是表达式槽，展开 pass 要能进去。
        if (auto* cs = dynamic_cast<CodeSpliceStmt*>(&s)) { exprSlot(cs->value); return; }
#if defined(AURA_DEBUG)
        assert(false && "TreeWalker::stmtChildren: unhandled Stmt (append to change.md 附录 A §8.2)");
#endif
    }

    // ---- Decl 子节点（N-15：必须含 InterfaceDecl / MetaTypeDecl） ----
    void declChildren(Decl& d) {
        if (auto* hc = dynamic_cast<HashConstDecl*>(&d)) { if (hc->value) exprSlot(hc->value); return; }
        if (auto* f = dynamic_cast<FunDecl*>(&d)) {
            paramsVector(f->params);
            typeSlot(f->returnType);
            blockSlot(f->body);
            return;
        }
        if (auto* m = dynamic_cast<MethodDecl*>(&d)) {
            for (auto& ta : m->implTypeArgs) typeSlot(ta);
            paramsVector(m->params);
            typeSlot(m->returnType);
            blockSlot(m->body);
            return;
        }
        if (auto* t = dynamic_cast<TypeDecl*>(&d))      { typeSlot(t->type); return; }
        if (auto* mt = dynamic_cast<MetaTypeDecl*>(&d)) { paramsVector(mt->fields); return; }
        if (auto* l = dynamic_cast<LetDecl*>(&d)) {
            typeSlot(l->type);
            if (l->initializer) exprSlot(l->initializer);
            return;
        }
        if (auto* c = dynamic_cast<ConstDecl*>(&d)) {
            typeSlot(c->type);
            if (c->initializer) exprSlot(c->initializer);
            return;
        }
        if (auto* i = dynamic_cast<InterfaceDecl*>(&d)) {
            for (auto& sig : i->methods) {
                typeSlot(sig.returnType);
                blockSlot(sig.defaultBody);
                paramsVector(sig.params);
            }
            return;
        }
        // 无 AST 子节点的声明：UnquoteItem / UnquoteGroup（applyUnquotes 处理）/ import / module
        if (dynamic_cast<UnquoteItem*>(&d) || dynamic_cast<UnquoteGroup*>(&d)) return;
        if (dynamic_cast<ImportDecl*>(&d) || dynamic_cast<ModuleDecl*>(&d)) return;
#if defined(AURA_DEBUG)
        assert(false && "TreeWalker::declChildren: unhandled Decl (append to change.md 附录 A §8.4)");
#endif
    }

    bool inDeclPrefix_ = false;
};

// ============================================================
// 3.1 TableBuilder —— §3.3 建表（块栈 + 重名 + pub 校验）
// ============================================================
class TableBuilder final : public TreeWalker {
public:
    TableBuilder(std::string file, ConstTable& table, DiagnosticEngine& diag, std::size_t& counter)
        : file_(std::move(file)), table_(table), diag_(diag), counter_(counter) {}

    void runFile(Program& prog) {
        blocks_.clear();
        program(prog);
    }

protected:
    void onBlockEnter(const BlockStmt& b) override { blocks_.push_back(&b); }
    void onBlockLeave(const BlockStmt&) override { if (!blocks_.empty()) blocks_.pop_back(); }

    bool onDecl(Decl& d) override {
        auto* hc = dynamic_cast<HashConstDecl*>(&d);
        if (!hc) return false;
        registerConst(*hc);
        return false;      // 初值里不可能再有 `#const`（parser 保证），照常下钻即可
    }

private:
    void registerConst(HashConstDecl& hc) const {
        const BlockStmt* scope = blocks_.empty() ? nullptr : blocks_.back();

        // §3.3-3：`pub` 只允许模块级
        if (scope && hc.isPublic) {
            diag_.error(hc.line, hc.col, "'pub' is only allowed on module-level '#const'");
        }
        // §3.3-4：同一作用域重名
        auto& vec = table_.entries[file_];
        for (const auto& e : vec) {
            if (e.name == hc.name && e.scopeBlock == scope) {
                diag_.error(hc.line, hc.col, "duplicate '#const' '" + hc.name + "' in the same scope");
                break;
            }
        }

        ConstEntry e;
        e.name        = hc.name;
        e.isPublic    = hc.isPublic && scope == nullptr;
        e.originFile  = hc.originFile.empty() ? file_ : hc.originFile;   // stampOriginFile 未跑时回落
        e.decl        = &hc;
        e.value       = hc.value ? hc.value->clone() : nullptr;          // §3.3-5：owned 克隆
        e.scopeBlock  = scope;
        e.line        = hc.line;
        e.col         = hc.col;
        e.order       = ++counter_;                                      // §3.3-6
        vec.push_back(std::move(e));
    }

    std::string               file_;
    ConstTable&               table_;
    DiagnosticEngine&         diag_;
    std::size_t&              counter_;
    std::vector<const BlockStmt*> blocks_;
};

// ============================================================
// 3.2 RewriteWalker —— §3.4.2 单遍展开
// ============================================================

// 把克隆体里**所有** MetaValueRefExpr 的位置重定位到替换点（use site）。
//
// 依据：question.txt §8.6.2「名字解析永远按位置的作用域——但『位置』由展开过程决定」+
// change.md §1.3 / §5-2 的 23/5 硬判据。若不重定位，克隆体带着**定义处**行号，
// 块级遮蔽的「定义点到块末」判据会在 use 侧失效：§8.6.2 情形二（c 先定义 ⇒ 期望 5）
// 会退化为 23（见 S4 报告 D-3 的实测）。
//
// ⚠️ S5 D-3 边界修正：`QuoteExpr` 子树**停止重定位**（stopSubtree）。引述体内容按
//    定义处捕获（D6'，§3.4.2 末条），把它一起改到 use 位置会破坏
//    `#const c = Foo{ q = Aura{ #d } }` 里 `#d` 的「定义处解析」语义。
class RefRepositioner final : public TreeWalker {
public:
    RefRepositioner(const int line, const int col) : line_(line), col_(col) {}
    void run(std::unique_ptr<ASTNode>& root) { exprSlot(root); }

protected:
    void onVisit(ASTNode& n) override {
        if (auto* r = dynamic_cast<MetaValueRefExpr*>(&n)) { r->line = line_; r->col = col_; }
    }
    bool stopSubtree(ASTNode& n) override { return dynamic_cast<QuoteExpr*>(&n) != nullptr; }

private:
    int line_;
    int col_;
};

class RewriteWalker final : public TreeWalker {
public:
    explicit RewriteWalker(RewriteCtx& ctx) : ctx_(ctx) {}

protected:
    void onBlockEnter(const BlockStmt& b) override { ctx_.blocks.push_back(&b); }
    void onBlockLeave(const BlockStmt&) override { if (!ctx_.blocks.empty()) ctx_.blocks.pop_back(); }

    void onMetaValueRef(std::unique_ptr<ASTNode>& slot) override {
        const auto* ref = dynamic_cast<MetaValueRefExpr*>(slot.get());
        // P5-5r（裁定 C）：`#reflect.type(#T)` 的实参位**一律**豁免，不当作 `#const`
        // 值引用参与替换（类型名不是运行期身份；可见性由 Eval 的 TypeIndex 判）。
        if (inReflectTypeArg_) return;
        bool ambiguous = false;
        const ConstEntry* ce = resolveConst(*ctx_.table, ctx_.file, ctx_.blocks,
                                            ref->name, ref->line, ref->col, &ambiguous);
        if (ambiguous || !ce) return;         // 未定义 / 歧义：由 checkResiduals 统一报（§3.4.3）
        if (!ctx_.target || ce != ctx_.target) return;   // 别的条目对应的 pass 负责替换

        const ConstEntry& c = *ctx_.target;
        if (ctx_.inTargetDecl) {              // 自引用（§3.4.2 / N-9）
            ctx_.diag->error(ref->line, ref->col, "recursive '#const'");
            ctx_.reportedRecursive->insert(ref);
            return;
        }
        if (!c.decl || !c.decl->value) return;           // N-16：解析失败防御
        if (dynamic_cast<QuoteExpr*>(c.decl->value.get())) {
            // N-13：只在**替换点**判；合法的字面 `Aura{}` 不经过这里
            ctx_.diag->error(ref->line, ref->col, "quote cannot be used in expression position");
            ctx_.reportedRecursive->insert(ref);          // 已诊断 ⇒ 残留检查跳过（N-9 同款去重）
            return;
        }
        // N-1 / R5：用**当前 AST**（decl->value）的克隆替换，且不递归进入新插入的节点
        std::unique_ptr<ASTNode> repl = c.decl->value->clone();
        // 位置由展开过程决定（§3.4.6 / question.txt §8.6.2）：残留的裸名按**替换点**解析
        RefRepositioner rp(ref->line, ref->col);
        rp.run(repl);
        slot = std::move(repl);
    }

    bool onDecl(Decl& d) override {
        auto* hc = dynamic_cast<HashConstDecl*>(&d);
        if (!hc || !ctx_.target || hc != ctx_.target->decl) return false;
        const bool saved = ctx_.inTargetDecl;              // N-9：置位 → 只扫初值 → 复位
        ctx_.inTargetDecl = true;
        if (hc->value) exprSlot(hc->value);
        ctx_.inTargetDecl = saved;
        return true;
    }

private:
    RewriteCtx& ctx_;
};

// ============================================================
// 3.3 ResidualWalker —— §3.4.3 残留检查（删除前）
// ============================================================
class ResidualWalker final : public TreeWalker {
public:
    ResidualWalker(const ConstTable& table, DiagnosticEngine& diag,
                   const std::unordered_set<const ASTNode*>& reported)
        : table_(table), diag_(diag), reported_(reported) {}

    bool runFile(const std::string& file, Program& prog) {
        file_ = file;
        blocks_.clear();
        errors_ = false;
        program(prog);
        return !errors_;
    }

protected:
    void onBlockEnter(const BlockStmt& b) override { blocks_.push_back(&b); }
    void onBlockLeave(const BlockStmt&) override { if (!blocks_.empty()) blocks_.pop_back(); }

    void onMetaValueRef(std::unique_ptr<ASTNode>& slot) override {
        const auto* ref = dynamic_cast<MetaValueRefExpr*>(slot.get());
        // P5-5r（主人 2026-11-24 裁定 C）：`#reflect.type(#T)` 的实参位**一律**豁免 ——
        //   不报「未定义 / 未展开」，也不在这里判可见性（跨模块非 pub / 不存在 / 歧义
        //   全部由 Eval 的 TypeIndex 判定：同模块优先 / 跨模块仅 pub / 多 pub ambiguous）。
        if (inReflectTypeArg_) return;
        bool ambiguous = false;
        const ConstEntry* ce = resolveConst(table_, file_, blocks_, ref->name, ref->line, ref->col, &ambiguous);
        if (ambiguous) {
            diag_.error(ref->line, ref->col, "ambiguous '#const' reference '" + ref->name + "'");
            errors_ = true;
            return;
        }
        if (!ce) {
            diag_.error(ref->line, ref->col, "'#const' reference '#" + ref->name + "' is not defined");
            errors_ = true;
            return;
        }
        if (reported_.count(ref)) return;          // N-9：替换点已报过 recursive / quote 位置错误
        diag_.error(ref->line, ref->col, "'#const' reference '#" + ref->name + "' was not expanded");
        errors_ = true;
    }

private:
    const ConstTable&                          table_;
    DiagnosticEngine&                          diag_;
    const std::unordered_set<const ASTNode*>&  reported_;
    std::string                                file_;
    std::vector<const BlockStmt*>              blocks_;
    bool                                       errors_ = false;
};

// ============================================================
// 3.4 UnquoteWalker —— §3.4.5 unquote 分类（D1/D3）
// ============================================================
class UnquoteWalker final : public TreeWalker {
public:
    UnquoteWalker(const ConstTable& table, ModuleManager& mgr, DiagnosticEngine& diag, bool singleFile)
        : table_(table), mgr_(mgr), diag_(diag), singleFile_(singleFile) {}

    bool runFile(const std::string& file, Program& prog) {
        file_ = file;
        blocks_.clear();
        errors_ = false;
        // 批 F（F2）：先**快照**注解器名 —— declVector 投递时会把已处理的声明 move 走，
        //   遍历中 Program::decls 里前面的槽位已空；快照必须在 walk 之前做。
        //   扫描面 = 本文件 program + 当前模块的直接依赖（注解器可 pub 跨模块）。
        annotatorNames_.clear();
        collectAnnotatorNames(prog, annotatorNames_);
        if (auto modIt = mgr_.modules().find(file); modIt != mgr_.modules().end()) {
            for (const auto& dep : modIt->second.deps) {
                auto depIt = mgr_.modules().find(dep);
                if (depIt != mgr_.modules().end() && depIt->second.ast)
                    collectAnnotatorNames(*depIt->second.ast, annotatorNames_);
            }
        }
        program(prog);
        return !errors_;
    }

protected:
    // splice 目标：顶层声明向量（Program::decls）或语句向量（BlockStmt::stmts / spawn 体）
    struct Sink {
        std::vector<std::unique_ptr<Decl>>* decls = nullptr;
        std::vector<std::unique_ptr<Stmt>>* stmts = nullptr;
        [[nodiscard]] bool isStmt() const { return stmts != nullptr; }
    };

    void declVector(std::vector<std::unique_ptr<Decl>>& v) override {
        std::vector<std::unique_ptr<Decl>> out;
        out.reserve(v.size() + 4);
        Sink sink{.decls = &out, .stmts = nullptr};
        for (auto& d : v) {
            if (!d) continue;
            deliverDecl(std::move(d), sink, 0);
        }
        v = std::move(out);
    }

    void stmtVector(std::vector<std::unique_ptr<Stmt>>& v) override {
        std::vector<std::unique_ptr<Stmt>> out;
        out.reserve(v.size() + 4);
        Sink sink{.decls = nullptr, .stmts = &out};
        for (auto& s : v) {
            if (!s) continue;
            deliverStmt(std::move(s), sink, 0);
        }
        v = std::move(out);
    }

    void onBlockEnter(const BlockStmt& b) override { blocks_.push_back(&b); }
    void onBlockLeave(const BlockStmt&) override { if (!blocks_.empty()) blocks_.pop_back(); }

    bool onMetaCallInExpr(std::unique_ptr<ASTNode>&) override {
        // Phase 3（S6）：表达式位的 `#f(...)` 已由 `EvalPass` 接走，不再由
        // Phase 2 的占位规则报错；此处只放行，实参仍继续下钻。
        return false;
    }

private:
    // ---- 声明投递（顶层 / 语句位两用） ----
    void deliverDecl(std::unique_ptr<Decl> d, Sink& sink, int depth) {
        if (!d) return;
        if (depth > kMaxUnquoteDepth) { overflow(d->line, d->col); return; }

        if (auto* g = dynamic_cast<UnquoteGroup*>(d.get())) {     // 椤跺眰鐙珛 unquote 缁?
            expandGroup(*g, sink, depth);
            return;
        }

        bool hasBare = false;
        for (auto& p : d->metaPrefixes) {
            if (dynamic_cast<MetaValueRefExpr*>(p.get())) { hasBare = true; break; }
        }
        if (hasBare) expandDeclPrefixes(*d, sink, depth);

        // 语句位只允许块内合法声明（N-21：Let/Const 放行；其余是模块级专属 ⇒ R-14）
        if (sink.isStmt() && !isBlockLocalDecl(*d)) {
            diag_.error(d->line, d->col, "import/declaration must appear at module top level");
            errors_ = true;
            return;
        }
        sink.decls ? sink.decls->push_back(std::move(d)) : sink.stmts->push_back(std::unique_ptr<Stmt>(d.release()));
        walkLast(sink);
    }

    void deliverStmt(std::unique_ptr<Stmt> s, Sink& sink, int depth) {
        if (!s) return;
        if (depth > kMaxUnquoteDepth) { overflow(s->line, s->col); return; }

        if (auto* u = dynamic_cast<UnquoteItem*>(s.get())) {       // 语句位裸 `#name`
            expandStmtUnquote(*u, sink, depth);
            return;
        }
        if (dynamic_cast<Decl*>(s.get()) != nullptr) {             // 块级 Decl（含裸名前缀）
            deliverDecl(std::unique_ptr<Decl>(dynamic_cast<Decl*>(s.release())), sink, depth);
            return;
        }
        if (!sink.stmts) return;                                   // 顶层出现纯语句：无从投递（parser 已拒）
        sink.stmts->push_back(std::move(s));
        stmtSlot(sink.stmts->back());
    }

    void walkLast(const Sink& sink) {
        if (sink.decls) declSlot(sink.decls->back());
        else if (sink.stmts) stmtSlot(sink.stmts->back());
    }

    static bool isBlockLocalDecl(const Decl& d) {
        return dynamic_cast<const LetDecl*>(&d) != nullptr || dynamic_cast<const ConstDecl*>(&d) != nullptr;
    }

    // ---- 引述值取用（删除后只能用刷新过的 entry.value，D6'） ----
    static const QuoteExpr* quoteOf(const ConstEntry& e) {
        if (!e.value) return nullptr;                              // 解析失败防御
        return dynamic_cast<QuoteExpr*>(e.value.get());
    }

    void overflow(const int line, const int col) {
        diag_.error(line, col, "unquote expansion exceeded depth limit (" +
                                   std::to_string(kMaxUnquoteDepth) + ")");
        errors_ = true;
    }

    void notDefined(const ASTNode& at, const std::string& name) {
        diag_.error(at.line, at.col, "'#const' reference '#" + name + "' is not defined");
        errors_ = true;
    }

    // ============================================================
    // 批 F（F2 / CT_R3 §8.10）：声明前缀位裸名 `#Noop` 的注解器识别。
    //   裸 `#Noop` 在声明前缀位会被解析成 `#const` 引用（MetaValueRefExpr），而注解器
    //   是 `#fun ... -> Code` 且末位形参为 `#reflect.Target`（AnnotatePass.cpp 的
    //   targetParamName 判据）—— 用它拼实参调用 `#Noop(...)` 才能到注解器织入。
    //   零参注解器同样必须写 `#Noop()`（Phase 6 使用限制，README §17.6.7）；裸写时
    //   原先只报 `'#const' reference '#Noop' is not defined`，用户难联想到「漏了括号」。
    //   此处（仅**声明前缀位** expandDeclPrefixes 的未定义分支）识别出注解器名后追加
    //   `did you mean '#Noop()'?` 提示；`#const` 引用本身（名字不是注解器）文案不变。
    //   扫描面 = 本文件 program + 当前模块的直接依赖模块（注解器可 pub 跨模块），
    //   在 runFile 的 walk **之前**快照进 annotatorNames_（投递会 move 走已处理声明）。
    // ============================================================
    static void collectAnnotatorNames(const Program& p,
                                      std::unordered_set<std::string>& out) {
        for (auto& d : p.decls) {
            const auto* f = dynamic_cast<const FunDecl*>(d.get());
            if (!f || !f->isComptime || f->params.empty()) continue;
            const auto* nt = dynamic_cast<const NamedType*>(f->params.back().type.get());
            if (nt && nt->name == "Target" && !nt->namespacePrefix.empty()
                && nt->namespacePrefix.back() == "#reflect")
                out.insert(f->name);
        }
    }

    [[nodiscard]] bool annotatorNamed(const std::string& name) const {
        return annotatorNames_.contains(name);
    }

    void ambiguousAt(const ASTNode& at, const std::string& name) {
        diag_.error(at.line, at.col, "ambiguous '#const' reference '" + name + "'");
        errors_ = true;
    }

    // ---- 声明位裸名：拼接 / 挂载 / 织入 / 报错（§3.4.5 表格） ----
    void expandDeclPrefixes(Decl& d, Sink& sink, int depth) {
        std::vector<std::size_t> drop;
        for (std::size_t i = 0; i < d.metaPrefixes.size(); ++i) {
            const auto* ref = dynamic_cast<MetaValueRefExpr*>(d.metaPrefixes[i].get());
            if (!ref) continue;

            bool ambiguous = false;
            const ConstEntry* ce = resolveConst(table_, file_, blocks_, ref->name, ref->line, ref->col, &ambiguous);
            drop.push_back(i);                                   // 默认丢弃该裸名前缀
            if (ambiguous) { ambiguousAt(*ref, ref->name); continue; }
            if (!ce) {
                // 批 F（F2）：声明前缀位裸名命中注解器 ⇒ 提示补括号（见 annotatorNamed 注释）
                if (annotatorNamed(ref->name)) {
                    diag_.error(ref->line, ref->col,
                                "'#const' reference '#" + ref->name + "' is not defined; "
                                "did you mean '#" + ref->name + "()'? (annotators must be "
                                "written with parentheses, even with no arguments)");
                    errors_ = true;
                } else {
                    notDefined(*ref, ref->name);
                }
                continue;
            }
            if (!ce->value) continue;

            if (dynamic_cast<QuoteExpr*>(ce->value.get())) {      // 拼接
                spliceDecls(*ce, sink, /*requireDecls=*/true, depth + 1);
                continue;
            }
            if (dynamic_cast<MetaConstructExpr*>(ce->value.get())) {
                // N-10：裸名在解析期没校验过白名单，展开成构造后必须复检
                if (!isMountableDeclLike(d)) {
                    diag_.error(ref->line, ref->col,
                                "metadata cannot be mounted on this declaration; "
                                "mount targets are 'fun'/'method'/'type'/'interface'");
                    errors_ = true;
                    continue;
                }
                d.metaPrefixes[i] = ce->value->clone();           // 保留前缀（展开成构造）
                drop.pop_back();
                continue;
            }
            if (dynamic_cast<MetaCallExpr*>(ce->value.get())) {
                d.metaPrefixes[i] = ce->value->clone();           // R-9：保留前缀，Phase 6 织入，不报错
                drop.pop_back();
                continue;
            }
            diag_.error(ref->line, ref->col, "'#" + ref->name + "' cannot be used before a declaration");
            errors_ = true;
        }
        for (const unsigned long long & it : std::views::reverse(drop))
            d.metaPrefixes.erase(d.metaPrefixes.begin() + static_cast<std::ptrdiff_t>(it));
    }

    // ---- 顶层独立组：逐项展开成声明，整体替换该组 ----
    void expandGroup(const UnquoteGroup& g, Sink& sink, const int depth) {
        for (auto& it : g.items) {
            if (!it) continue;
            bool ambiguous = false;
            const ConstEntry* ce = resolveConst(table_, file_, blocks_, it->name, it->line, it->col, &ambiguous);
            if (ambiguous) { ambiguousAt(*it, it->name); continue; }
            if (!ce)       { notDefined(*it, it->name); continue; }
            if (!ce->value) continue;
            if (!dynamic_cast<QuoteExpr*>(ce->value.get())) {
                diag_.error(it->line, it->col, "'#" + it->name + "' cannot be used as a declaration");
                errors_ = true;
                continue;
            }
            spliceDecls(*ce, sink, /*requireDecls=*/true, depth + 1);
        }
    }

    // ---- 语句位裸名 ----
    void expandStmtUnquote(const UnquoteItem& u, Sink& sink, const int depth) {
        bool ambiguous = false;
        const ConstEntry* ce = resolveConst(table_, file_, blocks_, u.name, u.line, u.col, &ambiguous);
        if (ambiguous) { ambiguousAt(u, u.name); return; }
        if (!ce)       { notDefined(u, u.name); return; }
        if (!ce->value) return;
        if (dynamic_cast<MetaCallExpr*>(ce->value.get())) {
            // feature-21 Phase 6（R4/戊）：语句位 Code 注入——使用点克隆，不查表。
            auto ph = std::make_unique<CodeSpliceStmt>();
            ph->value = ce->value->clone();
            ph->line = u.line;
            ph->col  = u.col;
            deliverStmt(std::move(ph), sink, depth + 1);
            return;
        }
        if (!dynamic_cast<QuoteExpr*>(ce->value.get())) {
            diag_.error(u.line, u.col, "'#" + u.name + "' cannot be used as a statement");
            errors_ = true;
            return;
        }
        spliceStmts(*ce, sink, depth + 1);
    }

    // ---- 引述体 → 声明容器 / 语句容器 ----
    void spliceDecls(const ConstEntry& e, Sink& sink, bool requireDecls, int depth) {
        const QuoteExpr* q = quoteOf(e);
        if (!q || !q->block) return;
        for (auto& s : q->block->stmts) {
            if (!s) continue;
            const auto* d = dynamic_cast<Decl*>(s.get());
            if (!d) {
                if (requireDecls) {                       // N-5：声明位里的纯语句不得静默丢弃
                    diag_.error(s->line, s->col, "declaration expected in unquoted block");
                    errors_ = true;
                } else if (sink.stmts) {
                    auto st = std::unique_ptr<Stmt>(dynamic_cast<Stmt*>(s->clone().release()));
                    if (st) st->fromQuote = true;         // bug-177：标记「引述展开产物」
                    deliverStmt(std::move(st), sink, depth);
                }
                continue;
            }
            auto cloned = std::unique_ptr<Decl>(dynamic_cast<Decl*>(d->clone().release()));
            // bug-177：引述展开产出的声明要能被 Sema 识别为「非用户手写」
            //   ⇒ 同作用域撞名报诊断（用户手写 shadowing 仍按语言规则放行）。
            if (cloned) cloned->fromQuote = true;
            if (!sink.isStmt()) {
                if (auto* imp = dynamic_cast<ImportDecl*>(cloned.get())) fixupSplicedImport(*imp, &e);
            }
            deliverDecl(std::move(cloned), sink, depth);
        }
    }

    void spliceStmts(const ConstEntry& e, Sink& sink, int depth) {
        const QuoteExpr* q = quoteOf(e);
        if (!q || !q->block) return;
        for (const auto& s : q->block->stmts) {
            if (!s) continue;
            auto cloned = std::unique_ptr<Stmt>(dynamic_cast<Stmt*>(s->clone().release()));
            // bug-177：同上 —— 语句位展开产物打标记（Sema 只对这些检查作用域撞名）
            if (cloned) cloned->fromQuote = true;
            deliverStmt(std::move(cloned), sink, depth);
        }
    }

    // ---- R-6 / D7 / N-8 / N-17：宏生成 import 的路径解析 ----
    void fixupSplicedImport(ImportDecl& imp, const ConstEntry* entry) {
        const std::string orig = imp.path;                        // N-17：resolve 前保存原串
        if (singleFile_ && !imp.isBuiltin) {                      // N-8：单文件限制先于 resolve
            diag_.error(imp.line, imp.col, "macro-generated import requires multi-file compilation");
            errors_ = true;
            return;
        }
        if (imp.isBuiltin) return;
        // D7：基准 = 定义处文件目录（originFile 由 stampOriginFile 写入；未 stamp 时回落当前文件）。
        // D-4：路径解析走 ModuleManager::resolveImportPathFrom（不再本地复刻）。
        const std::string base = (entry && !entry->originFile.empty()) ? entry->originFile : file_;
        const std::string resolved = mgr_.resolveImportPathFrom(imp.path, dirOfPath(base));
        if (resolved.empty()) {
            diag_.error(imp.line, imp.col,
                        "cannot resolve import '" + orig + "' generated by '#" +
                            (entry ? entry->name : std::string("?")) + "'");
            errors_ = true;
            return;
        }
        imp.path = resolved;                                      // 写回绝对路径
    }

    const ConstTable& table_;
    ModuleManager&    mgr_;      // D-4：宏生成 import 的路径解析走 mgr_.resolveImportPathFrom
    DiagnosticEngine& diag_;
    bool              singleFile_;
    std::string       file_;
    std::vector<const BlockStmt*> blocks_;
    bool              errors_ = false;
    std::unordered_set<std::string> annotatorNames_;   // 批 F（F2）：本文件+直接依赖里的注解器名（walk 前快照）
};

// ============================================================
// 3.5 ConstRemover —— §3.4.4 删除声明
// ============================================================
class ConstRemover final : public TreeWalker {
public:
    void run(Program& p) { program(p); }

protected:
    void declVector(std::vector<std::unique_ptr<Decl>>& v) override {
        v.erase(std::ranges::remove_if(v,
                                       [](const std::unique_ptr<Decl>& d) {
                                           return d && dynamic_cast<const HashConstDecl*>(d.get()) != nullptr;
                                       }).begin(),
                v.end());
        for (auto& d : v) declSlot(d);
    }
    void stmtVector(std::vector<std::unique_ptr<Stmt>>& v) override {
        v.erase(std::ranges::remove_if(v,
                                       [](const std::unique_ptr<Stmt>& s) {
                                           return s && dynamic_cast<const HashConstDecl*>(s.get()) != nullptr;
                                       }).begin(),
                v.end());
        for (auto& s : v) stmtSlot(s);
    }
};

// ============================================================
// 3.6 CountWalker —— §3.4.4 规模统计
// ============================================================
class CountWalker final : public TreeWalker {
public:
    std::size_t count(Program& p) {
        n_ = 1;                       // Program 自身
        program(p);
        return n_;
    }

protected:
    void onVisit(ASTNode&) override { ++n_; }

private:
    std::size_t n_ = 0;
};

} // namespace

// ============================================================
// 4) §3.3 建表 / 解析
// ============================================================
bool buildConstTable(const WorkingMap& working, const std::vector<std::string>& order,
                     ModuleManager& mgr, ConstTable& out, DiagnosticEngine& diag) {
    std::size_t counter = 0;
    // 第一遍：按 order 收集条目（指向元素的指针此阶段可能因 vector 增长而失效 ⇒ 不取指针）
    for (const auto& file : order) {
        auto it = working.find(file);
        if (it == working.end() || !it->second) continue;
        FileDiagScope scope(diag, file);          // S5-F1：建表期诊断归属 = 该文件
        TableBuilder b(file, out, scope.engine(), counter);
        b.runFile(*it->second);
    }

    // 第二遍：pubExports（此阶段 entries 已不再增长，指针稳定）
    for (auto& [fst, snd] : out.entries) {
        for (auto& e : snd) {
            if (!e.isPublic || e.scopeBlock != nullptr) continue;
            auto& ex = out.pubExports[fst];
            if (ex.count(e.name)) {                    // 同作用域重名已报，这里只做防御性去重
                FileDiagScope scope(diag, fst);   // S5-F1：归属定义处文件
                scope.engine().error(e.line, e.col, "duplicate pub '#const' '" + e.name + "'");
                continue;
            }
            ex.emplace(e.name, &e);
        }
    }

    // 第三遍（feature-24 批 7 / D2）：moduleVisible 改走统一可见性 ——
    //   每轮基于**本轮 working** 的 AST 构造临时 DeclSymbols/Context（builtin 伪模块 +
    //   当轮 order 的模块/imports），用 CrossModuleContext::visibleDecls({CtConst}, comptime=true)
    //   取代旧的「直接合并 pubExports」循环（唯一可见性实现；传递依赖不可见；确定性 = order 序）。
    {
        meta::CrossModuleContext xmod;
        std::vector<meta::ModuleEntry> entries;
        entries.reserve(order.size());
        uint32_t ord = 0;
        for (const auto& file : order) {
            auto it = working.find(file);
            if (it == working.end() || !it->second) continue;
            meta::ModuleEntry e;
            e.id.path = file;
            e.id.moduleName = stemOf(file);
            e.id.nsName = "";
            e.id.order = ord++;
            // import 边：① 本轮 working AST 的顶层 ImportDecl（单文件 / 静态 import）；
            //          ② mgr.moduleAt(file)->imports（上一轮 publishWorkingImports 发布的
            //             宏生成 import —— 本轮 working 里尚未 unquote，只存在于模块元信息）。
            //   两者按（builtin 名 / 解析后目标路径）去重；顺序：AST 声明序在前、发布补漏在后。
            std::vector<std::string> seenImp;
            auto addImport = [&](meta::ImportEdge&& ie) {
                const std::string key = ie.isBuiltin ? ("b:" + ie.builtinName)
                                                     : ("u:" + ie.targetPath);
                for (const auto& s : seenImp) if (s == key) return;
                seenImp.push_back(key);
                e.imports.push_back(std::move(ie));
            };
            for (const auto& d : it->second->decls) {
                if (!d || isComptimeDecl(*d)) continue;
                const auto* imp = dynamic_cast<const ImportDecl*>(d.get());
                if (!imp) continue;
                meta::ImportEdge ie;
                ie.alias = imp->alias;
                ie.isBuiltin = imp->isBuiltin;
                if (imp->isBuiltin) {
                    ie.builtinName = imp->path;
                } else {
                    std::string resolved = imp->path;
                    if (!fsPath(resolved).is_absolute())
                        resolved = mgr.resolveImportPathFrom(imp->path, dirOfPath(file));
                    if (resolved.empty()) continue;   // 收敛轮会在 applyUnquotes 报 cannot resolve
                    ie.targetPath = resolved;
                }
                addImport(std::move(ie));
            }
            if (const ModuleInfo* mi = mgr.moduleAt(file)) {
                for (const auto& ii : mi->imports) {
                    meta::ImportEdge ie;
                    ie.alias = ii.alias;
                    ie.isBuiltin = ii.isBuiltin;
                    if (ii.isBuiltin) {
                        ie.builtinName = ii.path;
                    } else {
                        std::string resolved = ii.path;
                        if (!fsPath(resolved).is_absolute())
                            resolved = mgr.resolveImportPathFrom(ii.path, dirOfPath(file));
                        if (resolved.empty()) continue;
                        ie.targetPath = resolved;
                    }
                    addImport(std::move(ie));
                }
            }
            e.decls = meta::collectDeclSymbols(e.id, *it->second);
            entries.push_back(std::move(e));
        }
        meta::prependBuiltinModuleEntries(entries);
        xmod.buildDecls(std::move(entries));

        for (const auto& file : order) {
            auto& vis = out.moduleVisible[file];
            for (const meta::DeclSymbol* sym : xmod.visibleDecls(
                     file, {meta::DeclKind::CtConst}, true)) {
                if (sym->key.modulePath == file) continue;   // 本地由 resolveConst 本地分支处理
                const auto fit = out.entries.find(sym->key.modulePath);
                if (fit == out.entries.end()) continue;
                const ConstEntry* hit = nullptr;
                for (const ConstEntry& e : fit->second) {
                    if (e.scopeBlock != nullptr) continue;   // 局部 #const 不跨模块可见
                    if (e.name == sym->key.name && e.decl == sym->decl) { hit = &e; break; }
                }
                if (!hit) continue;
                auto cur = vis.find(sym->key.name);
                if (cur == vis.end()) vis.emplace(sym->key.name, hit);
                else if (cur->second != hit) cur->second = nullptr;   // 歧义标记
            }
        }
    }
    return !diag.hasErrors();
}

const ConstEntry* resolveConst(const ConstTable& table, const std::string& file,
                               const std::vector<const BlockStmt*>& blocks,
                               const std::string& name, int line, int col,
                               bool* ambiguous) {
    if (ambiguous) *ambiguous = false;

    if (const auto fit = table.entries.find(file); fit != table.entries.end()) {
        for (const auto block : std::views::reverse(blocks)) {
            const ConstEntry* found = nullptr;
            for (const auto& e : fit->second) {
                if (e.scopeBlock != block || e.name != name) continue;
                if (e.line > line || (e.line == line && e.col > col)) continue;
                if (!found) found = &e;           // 同作用域重名已是错误，取定义顺序第一个（确定性）
            }
            if (found) return found;
        }
        // 2) 本模块模块级：整文件可见
        for (const auto& e : fit->second) {
            if (e.scopeBlock != nullptr || e.name != name) continue;
            return &e;
        }
    }

    // 3) 跨模块 pub（整文件可见）；nullptr == 歧义
    if (const auto vis = table.moduleVisible.find(file); vis != table.moduleVisible.end()) {
        if (const auto e = vis->second.find(name); e != vis->second.end()) {
            if (!e->second) { if (ambiguous) *ambiguous = true; return nullptr; }
            return e->second;
        }
    }
    return nullptr;      // 4) 未命中
}

// ============================================================
// 5) §3.4.2 单遍扫描驱动
// ============================================================
bool runConstPasses(WorkingMap& working, const std::vector<std::string>& order,
                    const ConstTable& table, ModuleManager& mgr, DiagnosticEngine& diag,
                    std::unordered_set<const ASTNode*>& reportedRecursive) {
    std::vector<const ConstEntry*> flat;
    for (const auto& val : table.entries | std::views::values)
        for (auto& e : val) flat.push_back(&e);
    std::ranges::sort(flat,
                      [](const ConstEntry* a, const ConstEntry* b) { return a->order < b->order; });

    for (const ConstEntry* c : flat) {
        if (!c->decl) continue;
        for (const auto& file : order) {
            auto it = working.find(file);
            if (it == working.end() || !it->second) continue;

            FileDiagScope scope(diag, file);   // S5-F1：展开期诊断归属 = 被扫描的文件
            RewriteCtx ctx;
            ctx.target            = c;
            ctx.table             = &table;
            ctx.file              = file;
            ctx.blocks            = {};
            ctx.inTargetDecl      = false;
            ctx.reportedRecursive = &reportedRecursive;
            ctx.mgr               = &mgr;
            ctx.diag              = &scope.engine();

            RewriteWalker w(ctx);
            for (auto& d : it->second->decls) w.declSlot(d);
        }
    }
    return !diag.hasErrors();
}

// ============================================================
// 6) §3.4.3 残留 / 刷新；§3.4.4 删除 / 规模
// ============================================================
bool checkResiduals(WorkingMap& working, const ConstTable& table,
                    const std::unordered_set<const ASTNode*>& reportedRecursive,
                    DiagnosticEngine& diag) {
    bool ok = true;
    for (const auto& file : sortedFileKeys(working)) {
        auto it = working.find(file);
        if (it == working.end() || !it->second) continue;
        FileDiagScope scope(diag, file);   // S5-F1：残留诊断归属 = 该文件
        ResidualWalker w(table, scope.engine(), reportedRecursive);
        if (!w.runFile(file, *it->second)) ok = false;
    }
    return ok;
}

void refreshEntryValues(ConstTable& table) {
    // D6'：pass 改的是 decl->value，不是建表快照 ⇒ unquote 拼内容前必须刷新一次
    for (auto& val : table.entries | std::views::values)
        for (auto& e : val)
            if (e.decl && e.decl->value) e.value = e.decl->value->clone();
}

void removeConstDecls(const WorkingMap& working) {
    for (const auto& val : working | std::views::values) {
        if (!val) continue;
        ConstRemover r;
        r.run(*val);
    }
}

bool checkNodeBudget(const WorkingMap& working, std::size_t maxNodes, DiagnosticEngine& diag) {
    std::size_t total = 0;
    for (const auto& val : working | std::views::values) {
        if (!val) continue;
        // 只读计数：遍历器为复用类型化分派而取非 const 引用，但不写任何槽
        CountWalker c;
        total += c.count(const_cast<Program&>(*val));
        if (total > maxNodes) break;
    }
    if (total > maxNodes) {
        diag.error(0, 0, "AST node count exceeds limit (" + std::to_string(maxNodes) + ")");
        return false;
    }
    return true;
}

// ============================================================
// 7) §3.4.5 unquote 分类
// ============================================================
bool applyUnquotes(WorkingMap& working, const ConstTable& table, ModuleManager& mgr,
                   DiagnosticEngine& diag, bool singleFile) {
    bool ok = true;
    for (const auto& file : sortedFileKeys(working)) {
        auto it = working.find(file);
        if (it == working.end() || !it->second) continue;
        FileDiagScope scope(diag, file);   // S5-F1：unquote 诊断归属 = 该文件
        UnquoteWalker w(table, mgr, scope.engine(), singleFile);
        if (!w.runFile(file, *it->second)) ok = false;
    }
    return ok;
}

} // namespace Aura

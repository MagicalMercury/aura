// ============================================================
// feature-21 Phase 6（B2）：注解器应用 + 织入 + 语句位 Code 注入（实现）
//
// 权威：change.md §2.11（AnnotatePass.h / .cpp）。
// 位置语义：EvalPass A+B 之后、C 之前（main.cpp）——所以注解器前缀在
//   EvalPass 的 collectMounts 里只被跳过（S-D 已删），由本 pass 消费。
// ============================================================

#include "AnnotatePass.h"
#include "DeclIndex.h"
#include "Evaluator.h"
#include "MetaRegistry.h"   // feature-21 P8 阶段 5：注解器 `#where` 的来源（FunDecl::mountWhere）
#include "MountTable.h"
#include "MountTarget.h"    // feature-21 P8 阶段 5：declMountTarget / annotatorAllowsTarget
#include "Value.h"
#include "../AST/Stmt.h"
#include "../Diag/DiagnosticEngine.h"

#include <algorithm>   // std::ranges::any_of（clang-tidy modernize-use-ranges 改写后需显式包含）
#include <memory>
#include <ranges>      // std::views::keys
#include <string>
#include <utility>
#include <vector>

namespace Aura::ct {

// 前置声明（C1）：五个 helper 的唯一定义在文件末尾的匿名 namespace，
// 而调用点（run / applyAnnotators / applyOne / spliceInBlock）在更早处 ⇒ 先声明。
// feature-21 P8 阶段 5：`makeClosure` 提升为成员（私有嵌套类型 AnnotTargetView 不能在
//   文件级匿名 namespace 里命名）⇒ 不再需要此处声明。
namespace {
bool isCodeReturn(const Decl& d);
std::string targetParamName(const FunDecl& f);
bool hasTargetParam(const FunDecl& f);
void checkNestedAnnotator(const BlockStmt& body, DiagnosticEngine& diag);
}

AnnotatePass::AnnotatePass(DiagnosticEngine& diag, const DeclIndex& index, std::string modulePath,
                           const MetaRegistry* registry, const MountTable* mounts,
                           const TypeIndex* typeIndex)
    : diag_(diag), index_(index), modulePath_(std::move(modulePath)),
      metaRegistry_(registry), mounts_(mounts), typeIndex_(typeIndex),
      ev_(diag, index, modulePath_, EvalLimits{}) {          // 注意：modulePath_ 声明在 ev_ 之前
    ev_.setMetaRegistry(metaRegistry_);
    ev_.setMountTable(mounts_);
    ev_.setTypeIndex(typeIndex_);
}

bool AnnotatePass::run(Program& program) {
    // ① 语句位 Code 注入（M1：必须在注解器织入之前）
    for (auto& d : program.decls) if (d) injectSplice(*d);
    // ② 注解器应用（从近到远）
    for (auto& d : program.decls) if (d) applyAnnotators(*d);
    // ③ D18：`#fun`/`#method` 体内残留 CodeSpliceStmt
    for (auto& d : program.decls) if (d) scanComptimeBodies(*d);
    return !diag_.hasErrors();
}

void AnnotatePass::applyAnnotators(Decl& d) {
    // feature-21 P8（B5）阶段 5：注解器（`#fun` 返回 `Code`）= **替换目标函数体**
    //   ⇒ 可贴目标只有「有函数体的声明」：`fun` 与 `method`。
    //   `type` / `interface` 没有体可替换 ⇒ 明确报错（主人 2026-12-03 定案）。
    //   `#where` 的界按**消费者**分：注解器 → `ct::annotatorTargets()`（fun/method）；
    //   `#type` 元数据 → `ct::mountTargets()`（四界，不动）。
    //   目标集合只有一个真源：`ct::annotatorTargets()`；声明 → 目标名走 `ct::declMountTarget`。
    const std::string declTarget = ct::declMountTarget(d);
    const bool allowedTarget = ct::annotatorTargets().contains(declTarget);
    // 从近到远：metaPrefixes 源码序 ⇒ rbegin
    for (auto it = d.metaPrefixes.rbegin(); it != d.metaPrefixes.rend(); ++it) {
        auto* mc = dynamic_cast<MetaCallExpr*>(it->get());
        if (!mc) continue;
        if (!allowedTarget) {
            diag_.error(mc->line, mc->col,
                        std::string("annotators can be applied to 'fun'/'method' only (got '")
                        + declTarget + "'); annotators replace the target function "
                          "body, so 'type'/'interface' targets are not supported");
            continue;
        }
        // 构造器：没有「普通函数体」语义可替换（P1-1 终审：此检查必须在派发处）
        if (declTarget == "method" && static_cast<MethodDecl&>(d).isConstructor) {
            diag_.error(mc->line, mc->col, "annotators cannot be applied to a constructor");
            continue;
        }
        applyOne(d, *mc);                    // ← 泛化后的入口（按 FunDecl/MethodDecl 分派）
        *it = nullptr;                       // 已消费（终审 §三-4）
    }
    // C6：真实清除（不是占位）——C++20 的 std::erase_if
    std::erase_if(d.metaPrefixes,
                  [](const std::unique_ptr<ASTNode>& p) { return p == nullptr; });
}

// feature-21 P8（B5）阶段 5：声明 → 织入视图（fun 与 method 共用一条路径）。
AnnotatePass::AnnotTargetView AnnotatePass::viewOf(Decl& d) {
    AnnotTargetView v;
    if (auto* f = dynamic_cast<FunDecl*>(&d)) {
        v.decl    = f;
        v.params  = &f->params;
        v.body    = &f->body;
        v.throws  = f->throws;
        v.retType = f->returnType.get();
        return v;                                   // fun：selfName 为空
    }
    auto* m = dynamic_cast<MethodDecl*>(&d);
    if (!m) return v;
    v.decl    = m;
    v.params  = &m->params;
    v.body    = &m->body;
    v.throws  = m->throws;
    v.retType = m->returnType.get();
    v.selfName = m->receiverName.empty() ? std::string("self") : m->receiverName;
    v.selfType = m->receiverType;                   // Aura 接收者名（如 "Point"）
    return v;
}

// H1 / R2：把目标的函数签名 + 体复制成一个可调用的闭包（带原形参，不靠捕获）。
//   method：接收者作为**首个形参**（名字 = receiverName / "self"），于是
//   `target.func()` 的展开 `(fun(self, sql){原体})(self, sql)` 在方法体内成立
//   （`self` 是方法体作用域里的既有名字 ⇒ QuoteSubstitute 的「按形参名传实参」天然可用）。
std::shared_ptr<FunExpr> AnnotatePass::makeClosure(const AnnotTargetView& v) {
    auto c = std::make_unique<FunExpr>();
    if (!v.selfName.empty()) {
        Param self;
        self.name = v.selfName;
        self.type = std::make_unique<NamedType>();      // 类型 = 接收者 Aura 名（如 "Point"）
        static_cast<NamedType&>(*self.type).name = v.selfType;
        c->params.push_back(std::move(self));
    }
    for (const auto& p : *v.params) c->params.push_back(cloneParam(p));
    c->throws = v.throws;
    if (v.retType) c->returnType.reset(static_cast<TypeExpr*>(v.retType->clone().release()));
    if (*v.body) c->body.reset(static_cast<BlockStmt*>((*v.body)->clone().release()));
    c->line = v.decl->line; c->col = v.decl->col;
    return std::shared_ptr<FunExpr>(c.release());
}

void AnnotatePass::applyOne(Decl& d, const MetaCallExpr& mc) {
    AnnotTargetView v = viewOf(d);
    if (!v.body) return;                        // 防御：派发处已限 fun/method（二者都有 body 槽）
    // C3：callee 是 unique_ptr<ASTNode>，取 MetaValueRefExpr::name（不是字符串）
    const auto* ref = dynamic_cast<const MetaValueRefExpr*>(mc.callee.get());
    if (!ref) { diag_.error(mc.line, mc.col, "annotator name must be a '#fun' identifier"); return; }
    const std::string name = ref->name;

    // 1. 解析注解器（D1/D2/D3）
    bool amb = false;
    const FunInfo* fi = index_.fun(name, modulePath_, &amb);
    if (amb) { diag_.error(mc.line, mc.col, "ambiguous compile-time function '#" + name + "'"); return; }
    if (!fi) { diag_.error(mc.line, mc.col, "undefined compile-time function '#" + name + "'"); return; }   // D1
    if (!fi->isComptime) {
        diag_.error(mc.line, mc.col, "annotator '" + name + "' must be declared with '#fun'"); return;   // D2
    }
    const FunDecl& ann = *fi->decl;
    if (!isCodeReturn(ann)) {
        diag_.error(mc.line, mc.col, "annotator '" + name + "' must return 'Code'"); return;              // D3
    }

    // 2. 构造器（派发处已挡；此处为防御，保证 applyOne 单独被调也不织入构造器）
    if (auto* m = dynamic_cast<const MethodDecl*>(v.decl); m && m->isConstructor) {
        diag_.error(mc.line, mc.col, "annotators cannot be applied to a constructor"); return;
    }

    // 2b. feature-21 P8（B4/B5）：注解器自身的 `#where` 限制「能贴哪些目标」。
    //   注解器是 `#fun` ⇒ 它的 `#where` 挂在 FunDecl::mountWhere（MetaRegistry 只登记 `#type`）。
    //   注意这条与 5.2（MetaMountChecker 的 `#type` 元数据挂载目标校验）是两套消费面。
    const std::string declTarget = ct::declMountTarget(*v.decl);
    if (ann.mountWhere && !ct::annotatorAllowsTarget(ann.mountWhere.get(), declTarget)) {
        diag_.error(mc.line, mc.col,
                    "annotator '" + name + "' cannot be applied to '" + declTarget
                    + "' (its '#where' restricts targets; annotators allow fun/method only)");
        return;
    }

    // 3. 注解器**必须**有 target（主人 2026-11-30：没有 Target 的 `#fun -> Code` 不是注解器，是 Code 生产者）
    const std::string tParam = targetParamName(ann);      // 仅「末位是 #reflect.Target」时非空
    if (tParam.empty()) {
        if (hasTargetParam(ann)) {
            diag_.error(mc.line, mc.col,
                        "annotator '" + name + "' must declare 'target' as its last parameter"); return;   // D6
        }
        diag_.error(mc.line, mc.col,
            "'#" + name + "' is not an annotator (missing a 'target: #reflect.Target' parameter)"); return;  // D22
    }

    // 4. 绑定实参（D4/D5/D13/D14/D23）
    std::vector<Value> args = bindArgs(mc, ann, tParam);
    if (!ok_) return;

    // 5. 构造 Target（funcBody = 当前体的闭包；method 时闭包前置 self 形参）
    ct::MountRecord rec;
    rec.decl = v.decl;                            // `MountRecord.decl` 是 `const Decl*` ⇒ fun/method 都可指
    rec.at   = &mc;
    rec.modulePath = modulePath_;
    Value target = ev_.makeTargetView(rec);
    target.funcBody = makeClosure(v);             // §B.5
    args.push_back(std::move(target));

    // 6. 调用 + 写回（M2：逐注解器捕获；C5：EvalFailure 只有 node）
    try {
        [[maybe_unused]] Evaluator::CurrentMountGuard g(ev_, &rec);
        Value code = ev_.callAnnotator(ann, fi->typeParams, std::move(args), tParam, mc);   // C4 顺序
        if (!code.code) {
            diag_.error(mc.line, mc.col, "internal error: annotator returned an empty Code value"); return;   // M4
        }
        v.body->reset(static_cast<BlockStmt*>(code.code->clone().release()));                // N6：写回落点 = 目标体
        // H5：D10——新 body 顶层声明上若还有注解器前缀，说明是嵌套应用
        checkNestedAnnotator(**v.body, diag_);
    } catch (const EvalFailure& e) {
        const int line = e.node ? e.node->line : mc.line;
        const int col  = e.node ? e.node->col  : mc.col;
        diag_.error(line, col, e.message);
    }
}

void AnnotatePass::injectSplice(Decl& d) {
    if (isComptimeDecl(d)) return;                        // C8：D18 归 scanComptimeBodies
    if (auto* f = dynamic_cast<FunDecl*>(&d); f && f->body) spliceInBlock(*f->body);
    // MethodDecl::body 也是 unique_ptr<BlockStmt>（Stmt.h:651）
    if (auto* m = dynamic_cast<MethodDecl*>(&d); m && m->body) spliceInBlock(*m->body);
}

// C7：收集语句的**直接子块**（与 QuoteSubstitute::stmt 同清单；SpawnStmt 体不支持，见下）
static void childBlocks(Stmt& s, std::vector<BlockStmt*>& out) {
    if (auto* b = dynamic_cast<BlockStmt*>(&s)) { out.push_back(b); return; }   // H4：裸块 `{ ... }`
    if (const auto* n = dynamic_cast<IfStmt*>(&s)) {
        if (n->thenBranch) out.push_back(n->thenBranch.get());
        for (const auto& [condition, body] : n->elseIfs) if (body) out.push_back(body.get());
        if (n->elseBranch) out.push_back(n->elseBranch.get());
        return;
    }
    if (auto* n = dynamic_cast<WhileStmt*>(&s))   { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<ForStmt*>(&s))     { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<LoopStmt*>(&s))    { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<TryCatchStmt*>(&s)) {
        if (n->tryBody)   out.push_back(n->tryBody.get());
        if (n->catchBody) out.push_back(n->catchBody.get());
        return;
    }
    if (auto* n = dynamic_cast<SyncStmt*>(&s))    { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<SyncForStmt*>(&s)) { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<LockStmt*>(&s))    { if (n->body) out.push_back(n->body.get()); return; }
    if (auto* n = dynamic_cast<MatchStmt*>(&s)) {
        for (auto& c : n->cases)
            if (auto* cb = dynamic_cast<BlockStmt*>(c.body.get())) out.push_back(cb);
        return;
    }
    // SpawnStmt::body 是 vector<unique_ptr<Stmt>>（不是 BlockStmt）⇒ P6 不注入 spawn 体；
    // 其中的 CodeSpliceStmt 会留到 C/Sema，命中 D16 泄漏防御。
}

bool AnnotatePass::spliceInBlock(BlockStmt& b) {
    // C7：先递归所有嵌套块（自底向上），保证 if/while/for 等内部的占位也被处理
    std::vector<BlockStmt*> kids;
    for (auto& s : b.stmts) if (s) childBlocks(*s, kids);
    for (auto* cb : kids) spliceInBlock(*cb);

    // 再处理当前层的直接 CodeSpliceStmt
    std::vector<std::unique_ptr<Stmt>> out;
    out.reserve(b.stmts.size());
    for (auto& s : b.stmts) {
        if (!s) { out.push_back(nullptr); continue; }
        if (auto* ph = dynamic_cast<CodeSpliceStmt*>(s.get())) {
            // H6：先识别 Code 生产者（D1 未定义 / D2 非 #fun / D21 带 target），再求值
            if (auto* mcp = dynamic_cast<MetaCallExpr*>(ph->value.get())) {
                if (!resolveCodeProducer(*mcp)) continue;
            }
            try {
                Env env;
                Value v = ev_.evalExpr(*ph->value, env).wait();
                if (!(v.kind == Value::Kind::Record && v.s == kCodePrefix)) {
                    diag_.error(ph->line, ph->col, "'#c' is not a Code value");   // D17
                    continue;
                }
                if (!v.code) {                                                    // M4：判空
                    diag_.error(ph->line, ph->col, "internal error: empty Code value");
                    continue;
                }
                for (const auto& st : v.code->stmts) {
                    if (!st) continue;
                    auto cp = std::unique_ptr<Stmt>(static_cast<Stmt*>(st->clone().release()));
                    // 注入进来的语句若自身含嵌套块，也要递归（块里可能还有占位）
                    std::vector<BlockStmt*> inner;
                    childBlocks(*cp, inner);
                    for (auto* ib : inner) spliceInBlock(*ib);
                    out.push_back(std::move(cp));
                }
            } catch (const EvalFailure& e) {
                const int line = e.node ? e.node->line : ph->line;
                const int col  = e.node ? e.node->col  : ph->col;
                diag_.error(line, col, e.message);
            }
            continue;
        }
        out.push_back(std::move(s));
    }
    b.stmts = std::move(out);
    return true;
}

// ============ 五个 helper（R2：唯一定义处，整体包在同一个匿名 namespace） ============
// `childBlocks` 已在上方定义（本块之前）；`cloneParam` 来自 `Stmt.h:22`（inline）。
namespace {

// 返回类型是否为 `Code`（NamedType{name:"Code"}）
bool isCodeReturn(const Decl& d) {
    const auto* f = dynamic_cast<const FunDecl*>(&d);
    if (!f || !f->returnType) return false;
    const auto* nt = dynamic_cast<const NamedType*>(f->returnType.get());
    return nt && nt->name == "Code" && nt->namespacePrefix.empty();
}

// 末位形参是 `#reflect.Target` ⇒ 返回其名；否则空串
std::string targetParamName(const FunDecl& f) {
    if (f.params.empty()) return {};
    const Param& p = f.params.back();
    const auto* nt = dynamic_cast<const NamedType*>(p.type.get());
    if (!nt || nt->name != "Target" || nt->namespacePrefix.empty()) return {};
    return nt->namespacePrefix.back() == "#reflect" ? p.name : std::string{};
}

// 任意位置是否有 `#reflect.Target` 形参（用于区分 D6）
bool hasTargetParam(const FunDecl& f) {
    return std::ranges::any_of(f.params, [](const auto& p) {
        const auto* nt = dynamic_cast<const NamedType*>(p.type.get());
        return nt && nt->name == "Target"
               && !nt->namespacePrefix.empty()
               && nt->namespacePrefix.back() == "#reflect";
    });
}

// H1 / R2：`makeClosure` 已提升为成员函数（见上方 applyOne 之前的定义；
//   私有嵌套类型 `AnnotTargetView` 不能在文件级匿名 namespace 里命名）。

// H5（D10）：织入后的 body 若还有 `MetaCallExpr` 前缀 ⇒ 嵌套注解器应用（M3：递归进嵌套块）
void checkNestedAnnotator(const BlockStmt& body, DiagnosticEngine& diag) {
    std::vector<const BlockStmt*> stack{&body};
    while (!stack.empty()) {
        const BlockStmt* cur = stack.back();
        stack.pop_back();
        for (const auto& s : cur->stmts) {
            if (!s) continue;
            if (const auto* d = dynamic_cast<const Decl*>(s.get())) {
                for (const auto& p : d->metaPrefixes)
                    if (dynamic_cast<const MetaCallExpr*>(p.get())) {
                        diag.error(p->line, p->col,
                                   "nested annotator application is not supported (Phase 6)");   // D10
                        return;
                    }
            }
            // M3：递归进所有嵌套块（`childBlocks` 只读收集指针，const_cast 安全）
            std::vector<BlockStmt*> kids;
            childBlocks(*const_cast<Stmt*>(s.get()), kids);
            for (auto* k : kids) stack.push_back(k);
        }
    }
}
}  // namespace   // R2: 与顶部 :769 的前置声明同属一个未命名命名空间

// `resolveCodeProducer`（成员，H6）——语句位的「Code 生产者」识别：
const FunDecl* AnnotatePass::resolveCodeProducer(const MetaCallExpr& mc) const {
    const auto* ref = dynamic_cast<const MetaValueRefExpr*>(mc.callee.get());
    if (!ref) { diag_.error(mc.line, mc.col, "code producer must be a '#fun' identifier"); return nullptr; }
    bool amb = false;
    const FunInfo* fi = index_.fun(ref->name, modulePath_, &amb);
    if (amb) { diag_.error(mc.line, mc.col, "ambiguous compile-time function '#" + ref->name + "'"); return nullptr; }
    if (!fi) { diag_.error(mc.line, mc.col, "undefined compile-time function '#" + ref->name + "'"); return nullptr; }   // D1
    if (!fi->isComptime) {
        diag_.error(mc.line, mc.col, "'#" + ref->name + "' must be declared with '#fun'"); return nullptr;               // D2
    }
    if (hasTargetParam(*fi->decl)) {
        diag_.error(mc.line, mc.col,
                    "'#" + ref->name + "' requires a target and cannot be used in statement position");                  // D21
        return nullptr;
    }
    return fi->decl;
}

// 注解器实参绑定：全命名、target 不许手写、不支持默认参数
std::vector<Value> AnnotatePass::bindArgs(const MetaCallExpr& mc, const FunDecl& ann,
                                          const std::string& targetParam) {
    std::vector<const Param*> business;
    for (const auto& p : ann.params)
        if (p.name != targetParam) business.push_back(&p);

    std::vector<Value> out;                      // ← 按形参序的输出
    std::map<std::string, Value> named;
    Env env;                                     // 实参求值环境（注解器无自由变量）
    for (auto& a : mc.args) {
        auto* as = a ? dynamic_cast<AssignExpr*>(a.get()) : nullptr;
        auto* id = as ? dynamic_cast<Identifier*>(as->target.get()) : nullptr;
        if (!as || !id) {
            diag_.error(a ? a->line : mc.line, a ? a->col : mc.col,
                        "annotator arguments must be named ('tag = value')");     // D4
            ok_ = false; return {};
        }
        const std::string n = id->name;
        if (!targetParam.empty() && n == targetParam) {
            diag_.error(as->line, as->col, "'target' is injected by the compiler; do not pass it");  // D5
            ok_ = false; return {};
        }
        if (named.contains(n)) {
            diag_.error(as->line, as->col, "duplicate annotator argument '" + n + "'");              // D13
            ok_ = false; return {};
        }
        Value v;
        try { v = ev_.evalExpr(*as->value, env).wait(); }
        catch (const EvalFailure& e) {
            const int line = e.node ? e.node->line : as->line;
            const int col  = e.node ? e.node->col  : as->col;
            diag_.error(line, col, e.message);
            ok_ = false; return {};
        }
        named.emplace(n, std::move(v));
    }
    // M1（D23）：未知实参名（形参表里没有这个名字）
    for (const auto& n : named | std::views::keys) {
        bool known = false;
        for (const auto* p : business) if (p->name == n) { known = true; break; }
        if (!known) {
            diag_.error(mc.line, mc.col, "unknown annotator argument '" + n + "'");   // D23
            ok_ = false; return {};
        }
    }
    // P6：不支持默认参数 ⇒ 缺任何业务形参都是 D14（F2）
    for (const auto* p : business) {
        auto it = named.find(p->name);
        if (it == named.end()) {
            diag_.error(mc.line, mc.col, "missing annotator argument '" + p->name + "'");            // D14
            ok_ = false; return {};
        }
        out.push_back(it->second);
    }
    return out;
}

// D18：`#fun` / `#method` 体内出现 CodeSpliceStmt（injectSplice 已跳过它们）
void AnnotatePass::scanComptimeBodies(Decl& d) const {
    if (!isComptimeDecl(d)) return;
    BlockStmt* body = nullptr;
    if (const auto* f = dynamic_cast<FunDecl*>(&d))        body = f->body.get();
    else if (const auto* m = dynamic_cast<MethodDecl*>(&d)) body = m->body.get();
    if (!body) return;
    std::vector<BlockStmt*> stack{body};
    while (!stack.empty()) {
        const BlockStmt* cur = stack.back();
        stack.pop_back();
        for (auto& s : cur->stmts) {
            if (!s) continue;
            if (const auto* ph = dynamic_cast<CodeSpliceStmt*>(s.get())) {
                diag_.error(ph->line, ph->col,
                            "code injection is not allowed inside a '#fun' body");   // D18
                continue;
            }
            std::vector<BlockStmt*> kids;
            childBlocks(*s, kids);
            for (auto* k : kids) stack.push_back(k);
        }
    }
}

}  // namespace Aura::ct

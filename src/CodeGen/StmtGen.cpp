#include "CgStmtEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <sstream>
#include <algorithm>

namespace Aura {

// ============================================================
// feature-18 P4a 批 3（A9-1）：语句级调用点行号注入（方案 B）
// ------------------------------------------------------------
// 目的：让帧行号反映「**该帧内最近一次调用点**」（D1 语义）。批 2 已让
//   `Error.stack` 有内容，但每帧 `curLine == defLine`（行号停在定义行）；
//   本注入让帧行号跟随语句内的调用点。
//
// 为什么**不用** change.md §3.4-2 / GLM R3-🔴-2 的逗号表达式
//   `aura_rt::setFrameLine(L), co_await f()`：
//   ① `prefix`（ExprCall.cpp:724 / ExprMethodCall.cpp:414）是**裸前缀**，代码里
//      **没有 suffix 机制** ⇒ `(setFrameLine(L), f())` 的右括号无处安放
//      （简报 §1 已自曝）；
//   ② 即便补齐 suffix，包裹**调用表达式串**会破坏两处对生成码做**字符串前缀
//      判定**的既有逻辑：`init.compare(0, 4, "[&](")`（StmtLet.cpp:782 /
//      ExprAccess.cpp:387，用于排除 IIFE 顶层 substring 误判为 string 变量）
//      —— 包裹后前缀由 `[&](` 变 `(set...` ⇒ 误判 ⇒ 回归。
//   ⇒ **语句级注入在表达式字符串之外（独立一条语句）⇒ 零侵入**，且**必然合法**
//     （没有括号配对问题）。这与简报 §2 方案 B 一致。
//
// 行号取值：表达式子树中**首个（先序）可抛调用点**的源码行号（收窄批前为「首个调用点
//   （CallExpr / MethodCallExpr）」，任何调用都算）—— 比「语句起始行」更贴合「调用点」
//   （多行语句里 `let x =` 在上一行、调用在下一行时仍取调用行）。同一语句内多个调用
//   **共享**该行号，即 D1 的**语句级近似**（change.md §3.4-2）。“可抛性”判定见下方
//   `FirstCallLineScanner::callThrows` / `methodCallThrows`（层 1 查索引 + 层 2 未知兜底）。
//
// 覆盖形态：值求值语句 = LetDecl / ConstDecl / ReturnStmt / ExprStmt。
//   （ThrowStmt 已由批 2 的 genThrowStmt 注入；控制流语句的条件/可迭代表达式
//     目前**不注入**，其内部块的语句各自注入 —— 见回报「遗留」。）
// ============================================================
// ============================================================
// feature-18 收窄批 A2（2026-10-02）：`FirstCallLineScanner` 从「首个调用点」
//   收窄为「首个**可抛**调用点」。
// ------------------------------------------------------------
// 语义（change.md §3.4 三层判据 + 简报 §3-A2）：
//   · **层 1**：被调函数/方法 `throws == true` ⇒ 可抛（查 A1 的 `fnThrows_` 索引）；
//   · **层 2 兜底**：runtime 固有可抛形态（索引访问 / `unwrap()` / 函数值调用 /
//     `int()`·`float()` / I/O 族 / channel·mutex·sync）—— 这些**不依赖 callee 的 throws**，
//     在 CodeGen 侧无法从 AST 名判定，故统一由「**未知 ⇒ 可抛**」覆盖（含 `IndexExpr`
//     的显式入选，见下方 visit）；
//   · 🔴 **保守原则（红线）**：查不到 / 无法判定 ⇒ **视为可抛（注入）**。
//     失效方向必须是「多注入」（白付性能），**绝不能**是「漏注入」。
//   行为变化（vs 批 3 的「命中即终止」）：
//     · 可抛调用点 ⇒ 记录行号并**终止**（保持「先序首个」语义）；
//     · **不可抛**调用点 ⇒ **跳过本节点、继续递归**（否则会漏掉同一语句里**后面**的可抛调用）；
//     · 层 2 的 `IndexExpr` ⇒ 直接命中（原扫描面不含它 —— §9-V19 的产品缺口，本批补上）。
//   ⚠️ 不变式：**不进入 `FunExpr` 体**（闭包体在被调用时才执行，不属本语句的调用点）。
// ============================================================
namespace {

// 取表达式的「接收者类型名」，用于把方法调用映射回 `fnThrows_` 的键 `"Type.method"`。
//   只认 record / interface 两类（用户可声明的接收者形态）；其余（内建 Io/Channel/
//   Mutex/Optional/函数值/跨模块别名/未标注）⇒ 返回空串 ⇒ 调用方按「未知 ⇒ 注入」处理。
// ⚠️ 这就是层 2 的挂载点：`io.*`（I/O 族）、`o.unwrap()`（Optional 解包）、`ch.send`
//   （线程版 channel）、`m.lock()` 等**都不会命中 record/interface 方法表** ⇒ 自然注入。
std::string recvTypeNameOf(const SemType* t) {
    if (!t) return {};
    if (auto* r = dynamic_cast<const RecordSemType*>(t))     return r->canonicalName;
    if (auto* i = dynamic_cast<const InterfaceSemType*>(t))  return i->name;
    return {};
}

// 找 Expr 子树中首个**可抛**调用点（先序）的源码行。
class FirstCallLineScanner {
public:
    // feature-24 批 6（D2）：旧 `fnThrows_` 表已删 —— 可抛性改查 `env_`（仅本模块条目；
    //   **查不到 ⇒ 视为可抛**，保守原则不变）。
    explicit FirstCallLineScanner(const CgModuleEnv& env) : env_(env) {}

    int  line  = 0;
    bool found = false;

    bool scanExpr(const ASTNode& e) {
        return ExprWalker<FirstCallLineScanner>::walk(e, *this);
    }

    // 模板兜底：叶子 / 未列举节点 ⇒ 不递归（模板优先于非模板重载，见下）
    template <typename N>
    bool visit(const N&, FirstCallLineScanner&) { return false; }

    // ---- 调用点：可抛 ⇒ 记录 + 终止；不可抛 ⇒ **跳过 but 继续递归** ----
    bool visit(const CallExpr& n, FirstCallLineScanner& s) {
        if (callThrows(n)) { s.line = n.line; s.found = true; return true; }
        if (n.callee && s.scanExpr(*n.callee)) return true;        // 函数值 callee 的嵌套调用
        for (auto& a : n.args) if (a && s.scanExpr(*a)) return true;
        return false;
    }
    bool visit(const MethodCallExpr& n, FirstCallLineScanner& s) {
        if (methodCallThrows(n)) { s.line = n.line; s.found = true; return true; }
        if (n.object && s.scanExpr(*n.object)) return true;
        for (auto& a : n.args) if (a && s.scanExpr(*a)) return true;
        return false;
    }
    // 层 2 兜底：索引访问（`Array` 越界 ⇒ `IndexError`）—— **独立于 callee 的 throws**。
    //   §9-V19：原扫描面（只 visit CallExpr/MethodCallExpr）根本不含 IndexExpr ⇒
    //   即使「全注入」也覆盖不到 `a[i]` ⇒ 属**产品缺口**，本批补上（见回报 §4）。
    bool visit(const IndexExpr& n, FirstCallLineScanner&) {
        line = n.line; found = true; return true;
    }

    // 复合节点：继续递归（先序，左→右）
    bool visit(const BinaryExpr& n, FirstCallLineScanner& s) { return (n.left && s.scanExpr(*n.left)) || (n.right && s.scanExpr(*n.right)); }
    bool visit(const UnaryExpr& n, FirstCallLineScanner& s) { return n.operand && s.scanExpr(*n.operand); }
    bool visit(const MemberAccessExpr& n, FirstCallLineScanner& s) { return n.object && s.scanExpr(*n.object); }
    bool visit(const AssignExpr& n, FirstCallLineScanner& s) { return (n.target && s.scanExpr(*n.target)) || (n.value && s.scanExpr(*n.value)); }
    bool visit(const ErrorPropagationExpr& n, FirstCallLineScanner& s) { return n.expr && s.scanExpr(*n.expr); }
    bool visit(const PipeExpr& n, FirstCallLineScanner& s) { return (n.left && s.scanExpr(*n.left)) || (n.right && s.scanExpr(*n.right)); }
    bool visit(const ConditionalExpr& n, FirstCallLineScanner& s) {
        if (n.cond && s.scanExpr(*n.cond)) return true;
        if (n.thenBranch && s.scanExpr(*n.thenBranch)) return true;
        return n.elseBranch && s.scanExpr(*n.elseBranch);
    }
    bool visit(const ListExpr& n, FirstCallLineScanner& s) { for (auto& e : n.elements) if (e && s.scanExpr(*e)) return true; return false; }
    bool visit(const RecordExpr& n, FirstCallLineScanner& s) { for (auto& f : n.fields) if (f.value && s.scanExpr(*f.value)) return true; return false; }

private:
    const CgModuleEnv& env_;

    // ---- 层 1：被调者是否可抛（查 A1 索引；查不到 ⇒ 可抛）----
    [[nodiscard]] bool callThrows(const CallExpr& n) const {
        if (!n.callee) return true;                                  // 无 callee ⇒ 未知 ⇒ 注入
        const auto* id = dynamic_cast<const Identifier*>(n.callee.get());
        if (!id) return true;                                        // 非标识符 callee（`all[0](1)` 等）⇒ 未知 ⇒ 注入
        // 函数值调用（Callable 变量/参数 ⇒ Sema 挂 CallableSemType，见 CallInfer.cpp:294）：
        //   被调目标**运行时才定**（层 2「函数值调用」）⇒ 静态不可判 ⇒ 注入。
        //   ⚠️ 这条同时挡住「局部 Callable 变量与某纯函数同名」的误跳过。
        if (n.callee->inferredType
            && dynamic_cast<const CallableSemType*>(n.callee->inferredType))
            return true;
        if (const auto t = env_.localFuncThrows(id->name)) return *t;   // 已知（本模块）：按声明的 throws
        return true;   // 未知（内建 `str`/`int`·`float`、函数值、跨模块）⇒ 注入
    }

    // ---- 层 1（方法形态）+ 层 2 兜底 ----
    [[nodiscard]] bool methodCallThrows(const MethodCallExpr& n) const {
        const std::string recv = recvTypeNameOf(n.object ? n.object->inferredType : nullptr);
        if (recv.empty()) return true;       // 接收者类型不可得 ⇒ 未知 ⇒ 注入（层 2 全靠这条兜）
        if (const auto t = env_.localMethodThrows(recv, n.method)) return *t;
        return true;   // 该类型无此方法条目（内建类型/接口/跨模块）⇒ 注入
    }
};

// 若语句为「值求值语句」且其表达式含**可抛**调用点 ⇒ 返回首个可抛调用点行号；否则 0。
int firstCallLineOfStmt(const Stmt& stmt, const CgModuleEnv& env) {
    const ASTNode* expr = nullptr;
    if (auto* l = dynamic_cast<const LetDecl*>(&stmt))        expr = l->initializer.get();
    else if (auto* c = dynamic_cast<const ConstDecl*>(&stmt)) expr = c->initializer.get();
    else if (auto* r = dynamic_cast<const ReturnStmt*>(&stmt)) expr = r->expr.get();
    else if (auto* x = dynamic_cast<const ExprStmt*>(&stmt))   expr = x->expr.get();
    if (!expr) return 0;
    FirstCallLineScanner sc(env);
    sc.scanExpr(*expr);
    return sc.found ? sc.line : 0;
}

} // namespace

// ============================================================
// 块
// ============================================================

void CgStmtEmitter::genBlock(std::ostream& cpp, const BlockStmt& block,
                              bool isCoroutine, FunctionGenContext& c, bool opensScope) {
    // feature-14 U5（change.md §3.5「U5 驱动语句生成」）：块作用域帧。
    //
    // ⚠️ 为什么不复用 ctx().futureVars：它只跟踪「此刻活跃的 future」（消费点即 clear），
    //    而块尾驱动需要「本块声明过的全部」（驱动幂等，已消费的重复驱动无害）。
    //    二者语义不同，故并行维护。
    C.fn.futureBlockStack_.push_back(FutureBlockFrame{});
    C.fn.futureBlockStack_.back().opensScope = opensScope;

    // bug-184：块层 C++ 名作用域 —— 与 `opensScope` **严格对齐**。
    //   裸块（opensScope=false）不生成 `{}`，块内声明在本层可见、在 C++ 里提升到外层
    //   ⇒ **不得**开新层：否则「内层 let 与外层同名」会漏判（以为不同层），
    //     反而本该同层的重声明又会被当成跨层。
    if (opensScope) C.nameScopes->pushCgNameScope();

    // feature-15 S6（plan §4.4.2.2 / P0-1）：块级根表守卫。
    //   · 必须在块内任何语句**之前**构造 ⇒ 保证它在块内变量**之后**析构；
    //   · break / continue / return / 内层 catch / 异常展开都会析构它 ⇒ 槽一定被清；
    //   · 只有「本帧已发 `_rf_<id>`」且组开关打开时才生成（否则编不过 / 产物变）。
    //   · 守卫不需要块尾语句配合，块尾**不生成任何清理代码**；
    //   · 守卫析构走 `f_.truncate(mark_)`（**缩容**，P0-1）——不是只置空，否则
    //     `while` 循环每轮 add 都会让 slots_ 单调增长。
    //   · 判据传**完整掩码**（不是某一组）：只要有任一组开启，块内就可能出现 add。
    //   S9-C7：旧轨已删，块守卫只取决于「本块确实开了 C++ 作用域」+「本帧已发声明」。
    const bool needGuard = opensScope && C.fn.frameEmitted_;
    if (needGuard) {
        cpp << C.indentStr() << "aura_rt::RootFrame::Scope _rfScope_" << C.fn.nextBlockId_++
            << "(_rf_" << C.fn.currentFrameId_ << ");\n";
    }

    for (auto& s : block.stmts) {
        if (s) genStmt(cpp, *s, isCoroutine, c);
    }

    FutureBlockFrame frame = std::move(C.fn.futureBlockStack_.back());
    C.fn.futureBlockStack_.pop_back();

    // bug-184：块层名作用域出栈（与上面的 `if (opensScope) pushCgNameScope()` 成对；
    //   块内语句已全部生成完，此处之后再无引用本块声明的代码）。
    if (opensScope) C.nameScopes->popCgNameScope();

    if (opensScope) {
        // 本块真的开了 C++ `{}` → 块尾（调用方的 `}` 之前、变量析构之前）驱动。
        // 铁律 1：必须在变量析构之前，否则读悬垂句柄（UB）。
        // 无 future → 不生成，避免空声明污染产物。
        if (frame.names.empty()) return;
        genFutureDrive(cpp, frame);
    } else {
        // 裸块（genStmt 的 BlockStmt 分支）不生成 `{}` → 其声明提升到外层作用域，
        // 驱动必须压到外层块尾（change.md §3.5 铁律 2）→ 名字并入外层帧。
        if (!frame.names.empty()) {
            if (C.fn.futureBlockStack_.empty()) return;   // 防御：宁可不驱动也不生成非法 co_await
            auto& outer = C.fn.futureBlockStack_.back().names;
            for (auto& n : frame.names) {
                if (std::ranges::find(outer, n) == outer.end())
                    outer.push_back(n);
            }
        }
    }
}

// ============================================================
// 语句调度
// ============================================================

void CgStmtEmitter::genStmt(std::ostream& cpp, const Stmt& stmt,
                             bool isCoroutine, FunctionGenContext& c) {
    // feature-21 Phase 6（§2.15）：`CodeSpliceStmt` 应在 AnnotatePass 中被原地铺开；
    // 走到代码生成即为未解析泄漏 ⇒ 兜底报内部错误且不写任何 C++ 文本。
    if (dynamic_cast<const CodeSpliceStmt*>(&stmt)) {
        C.error(stmt, "internal error: unresolved code splice");
        return;
    }
    // ---- 🔴 feature-18 P4a 批 3（A9-1）：语句级调用点行号注入（方案 B）----
    // 在「含调用点的值求值语句」**之前**插一条 `aura_rt::setFrameLine(<调用点行>);`，
    // 使帧行号跟随该帧内最近一次调用点（D1）。语义/合法性论证见本文件顶部注释。
    // ⚠️ 无帧时 `setFrameLine` 为 no-op（logical_stack.h:72 `if (g_lsDepth)`）⇒
    //    模块级初始化等无帧上下文安全。
    // 🔴 **P4a 修正（2026-10-02，主 Agent）：本条**随 meta 收集门控** —— 与 `emitEntryFrame`
    //    的 guard 同源。理由：① 无 collector ⇒ 无帧被 push（`emitEntryFrame` 已 return）⇒
    //    本注入是纯噪音；② **它会改变生成码文本** ⇒ 在不注入 collector 的编译路径上
    //    （`test_helpers.h:135` 的 `compileSource`）**打破大量既有产物断言**。
    if (C.mod.metaCollector_) {
        int callLine = firstCallLineOfStmt(stmt, *C.env);
        if (callLine > 0)
            C.writeLine(cpp, "aura_rt::setFrameLine(" + std::to_string(callLine) + ");");
    }
    if (auto* b = dynamic_cast<const BlockStmt*>(&stmt))
        { for (auto& s : b->stmts) if (s) genStmt(cpp, *s, isCoroutine, c); return; }
    if (auto* l = dynamic_cast<const LetDecl*>(&stmt))
        { genLetStmt(cpp, *l, c); return; }
    if (auto* cn = dynamic_cast<const ConstDecl*>(&stmt))
        { genConstStmt(cpp, *cn, c); return; }
    if (auto* r = dynamic_cast<const ReturnStmt*>(&stmt))
        { genReturnStmt(cpp, *r, isCoroutine, c); return; }
    if (auto* t = dynamic_cast<const ThrowStmt*>(&stmt))
        { genThrowStmt(cpp, *t, c); return; }
    if (auto* i = dynamic_cast<const IfStmt*>(&stmt))
        { genIfStmt(cpp, *i, isCoroutine, c); return; }
    if (auto* w = dynamic_cast<const WhileStmt*>(&stmt))
        { genWhileStmt(cpp, *w, isCoroutine, c); return; }
    if (auto* f = dynamic_cast<const ForStmt*>(&stmt))
        { genForStmt(cpp, *f, isCoroutine, c); return; }
    if (auto* o = dynamic_cast<const LoopStmt*>(&stmt))
        { genLoopStmt(cpp, *o, isCoroutine, c); return; }
    if (dynamic_cast<const BreakStmt*>(&stmt))
        { genBreakStmt(cpp); return; }
    if (dynamic_cast<const ContinueStmt*>(&stmt))
        { genContinueStmt(cpp); return; }
    if (auto* tc = dynamic_cast<const TryCatchStmt*>(&stmt))
        { genTryCatchStmt(cpp, *tc, isCoroutine, c); return; }
    if (auto* s = dynamic_cast<const SyncStmt*>(&stmt))
        { genSyncStmt(cpp, *s, isCoroutine, c); return; }
    if (auto* sf = dynamic_cast<const SyncForStmt*>(&stmt))
        { genSyncForStmt(cpp, *sf, isCoroutine, c); return; }
    if (auto* sp = dynamic_cast<const SpawnStmt*>(&stmt))
        { genSpawnStmt(cpp, *sp, isCoroutine, c); return; }
    if (auto* l = dynamic_cast<const LockStmt*>(&stmt))
        { genLockStmt(cpp, *l, isCoroutine, c); return; }
    if (auto* m = dynamic_cast<const MatchStmt*>(&stmt))
        { genMatchStmt(cpp, *m, isCoroutine, c); return; }
    if (auto* e = dynamic_cast<const ExprStmt*>(&stmt))
        { genExprStmt(cpp, *e, isCoroutine, c); return; }
}

// ============================================================
// 变量声明
// ============================================================

// P3b：识别 None 值形态（none() 调用 / `None` 字面量，Optional 占位构造，make_none<T>）
// 当赋值目标是"含 None 变体的联合"（int | None）时，应生成 NoneType 值 aura_rt::None
//
// feature-21 P8 收口（s6-fix3，T5 = B 缺陷）：**`None` 字面量必须与 `none()` 同判**。
//   Sema 侧 inferExpr 对两者都产 NoneSemType（ExprInfer.cpp:49 `inferNoneLiteral`），
//   值语义完全一致；但旧实现只认 `CallExpr{callee "none"}` ⇒
//   `fun f() -> string | None { return None }` 的 return 走到
//   `genOptionalTargetInit` 的兜底分支 `genOptionalBoxByElem` ⇒ 产物
//   `make_optional<GcString*>(NoneType)`（`NoneLiteral` 的 C++ 值是 `NoneType`）⇒
//   g++ `cannot convert 'NoneType' to 'GcString*'`。补本分支后同一路径产
//   `make_none<GcString*>()`（Optional 位）/ `aura_rt::None`（全值 variant 位），
//   与 none() 逐字一致（无需在 genOptionalTargetInit 另开分支）。
bool CgStmtEmitter::isNoneCallExpr(const ASTNode& e) {
    if (dynamic_cast<const NoneLiteral*>(&e)) return true;
    if (auto* ce = dynamic_cast<const CallExpr*>(&e)) {
        if (auto* id = dynamic_cast<const Identifier*>(ce->callee.get()))
            return id->name == "none" && ce->args.empty();
    }
    return false;
}

// ============================================================
// feature-14 P2（§3.5 隐式 future）——future 变量登记 / 别名链解析
//
// 语义：sync 块内 `let a = workerA(io)` 不立即等待——a 绑定 lazy task，
// 真正的等待推迟到「a 被当值消费」的那一刻（消费点就地 co_await）。
// 见 change.md §3.5 与 §8.3 约束 1（块外保持现状）。
// ============================================================

void CgStmtEmitter::registerFutureVar(const std::string& name, FunctionGenContext& c) {
    if (name.empty()) return;
    // 重新登记同一名字 → 抹掉旧的别名边（避免 t2 仍指向已换值的源头）
    C.stmts->clearFutureVar(name, c);
    c.futureVars.insert(name);
}

void CgStmtEmitter::clearFutureVar(const std::string& name, FunctionGenContext& c) {
    if (name.empty()) return;
    // `name = <新值>` 覆盖同名变量 → 该名字不再是 future（load-store 值语义，
    // 与 map 的 key-only set 语义一致；GC-2 下析构已完成的帧无副作用）。
    c.futureAliasOf.erase(name);
    for (auto it = c.futureAliasOf.begin(); it != c.futureAliasOf.end(); ) {
        if (it->second == name) it = c.futureAliasOf.erase(it);
        else ++it;
    }
}

// 批 F（bug-203）：消费点已 `co_await` 兑现过的 future，不得在块尾再驱动一次 ——
//   失败的 task 被二次 `co_await` 会再 throw（`await_resume` 见 has_error_ 仍 true），
//   导致同一次失败上报两次、第二次还绕过使用点的 try/catch。
//   按**源头名**（resolveFutureVar 的结果）移除；所有层都删（future 可在外层声明、
//   内层消费；别名链由调用方解好传入）。
void CgStmtEmitter::unregisterFutureForDrive(const std::string& name) {
    if (name.empty()) return;
    for (auto& frame : C.fn.futureBlockStack_) {
        auto& names = frame.names;
        names.erase(std::remove(names.begin(), names.end(), name), names.end());
    }
}

// ============================================================
// feature-14 U5（change.md §3.5「U5 驱动语句生成」）
//
// 登记 / 块尾驱动生成。与 registerFutureVar 的关系见 CodeGen.h 的注释：
//   ctx().futureVars         = 此刻活跃（消费点即 clear）
//   C.fn.futureBlockStack_   = 本块声明过的全部（块尾驱动用）
// ============================================================

void CgStmtEmitter::registerFutureForDrive(const std::string& name) {
    if (name.empty()) return;
    if (C.fn.futureBlockStack_.empty()) return;   // 防御：块外登记不产生驱动
    auto& names = C.fn.futureBlockStack_.back().names;
    for (auto& n : names) if (n == name) return;   // 已登记（同名重声明）→ 幂等
    names.push_back(name);
}

void CgStmtEmitter::genFutureDrive(std::ostream& cpp,
                                   const FutureBlockFrame& frame) {
    if (frame.names.empty()) return;


    // (乙1) 异常语义（change.md §3.5「未消费 future 的异常语义」）：
    //   驱动**全部** future 到完成（强保证，不因首个异常中断），
    //   记录**首个** aura_rt::Error 值，其余仅 stderr 记录，末尾重抛。
    //
    // GC 根化：Error 内嵌 GcString*（runtime/types.h 的 kind/message），而协程帧
    //   不在 GC 保守扫描范围（registerStackRoots 全仓仅 task.cpp 一处 = 仅 main 帧）
    //   → 跨驱动语句存活期间必须显式根化，否则驱动下一个 future 时若触发 compact，
    //     搬运走的 message（`_u5err<sfx>.message`）会悬垂，末尾 throw 出悬垂指针 → 用户 try-catch UAF。
    //   形态对齐既有做法 src/CodeGen/StmtTry.cpp（现为 `_tk_hold` + 5 个 Ref 句柄）。
    //   kind 理论安全（intern_string 注册为全局根），
    //   但保持一致根化，防将来 kind 来源变化。
    //
    // ⚠️ 现在用 `Error _u5err<sfx>` 直存 + 5 个 Ref 句柄绑成员地址
    //    （非 optional ⇒ 成员地址恒有效 ⇒ 可安全绑 Ref 句柄）。
    // ⚠️ 无 sync 上下文（C.fn.u5ErrSuffix_ 为空：理论上仅 sync 块内会声明 future，
    //    此处兜底为「裸驱动，不做异常包裹」，避免生成引用未声明变量的代码）。
    std::string sfx = C.fn.u5ErrSuffix_;
    if (!sfx.empty()) {
        C.writeLine(cpp, "try { co_await " + frame.names[0] + "; } catch (const aura_rt::Error& _u5e" +
                       sfx + ") {");
        C.out.indentLevel_++;
        C.writeLine(cpp, "if (!_u5has" + sfx + ") { _u5has" + sfx + " = true; _u5err" + sfx +
                       " = _u5e" + sfx + "; }");
        C.writeLine(cpp, R"(else { std::fprintf(stderr, "[aura_rt] additional sync error\n"); aura_rt::formatErrorStack(_u5e)" + sfx + "); }");
        C.out.indentLevel_--;
        C.writeLine(cpp, "}");
    } else {
        C.writeLine(cpp, "co_await " + frame.names[0] + ";");
    }
    for (size_t i = 1; i < frame.names.size(); ++i) {
        if (!sfx.empty()) {
            C.writeLine(cpp, "try { co_await " + frame.names[i] + "; } catch (const aura_rt::Error& _u5e" +
                           sfx + ") {");
            C.out.indentLevel_++;
            C.writeLine(cpp, "if (!_u5has" + sfx + ") { _u5has" + sfx + " = true; _u5err" + sfx +
                           " = _u5e" + sfx + "; }");
            C.writeLine(cpp, R"(else { std::fprintf(stderr, "[aura_rt] additional sync error\n"); aura_rt::formatErrorStack(_u5e)" + sfx + "); }");
            C.out.indentLevel_--;
            C.writeLine(cpp, "}");
        } else {
            C.writeLine(cpp, "co_await " + frame.names[i] + ";");
        }
    }
}

std::string CgStmtEmitter::resolveFutureVar(const std::string& name, FunctionGenContext& c) const {
    if (name.empty() || !c.futureVars.contains(name)) return {};
    // 沿别名链走到源头；带步数上限防环（正常登记不会成环，防御性）
    std::string cur = name;
    for (int guard = 0; guard < 64; ++guard) {
        auto it = c.futureAliasOf.find(cur);
        if (it == c.futureAliasOf.end()) break;
        if (!c.futureVars.contains(it->second)) break;   // 链尾已被注销
        if (it->second == cur) break;
        cur = it->second;
    }
    return cur;
}

// ============================================================
// feature-18 P4a 批 2（A7）：函数/方法体入口帧注入
// ============================================================

void CgStmtEmitter::emitEntryFrame(std::ostream& out, const std::string& symKey,
                                   uint32_t defLine, const ASTNode& node) {
    // 🔴 **P4a 修正（2026-10-02，主 Agent 定位）：帧注入必须随 meta 收集门控。**
    //    根因：`C.fn.frameSeqOf_` 只在 A 遍「`declarationsOnly && C.mod.metaCollector_`」时填充
    //    （`CodeGen.cpp:737/767`）⇒ **`C.mod.metaCollector_ == nullptr` 时它恒为空**。
    //    而本函数原先**无条件**查表并 `error(...)` ⇒ 在「不注入 collector」的编译路径上
    //    （`test/framework/test_helpers.h:135` 的 `compileSource` 用默认 `CodeGenConfig{}`）
    //    **每个函数都报错** ⇒ 实测 **416 个单测转红**（全量 `1419 / 1003 passed / 416 failed`）。
    //    ⚠️ `aurac` CLI 恒注入 collector ⇒ **掩盖了该缺陷**（批 2/3 的端到端验证因此未发现）。
    //    ✅ 语义：无元数据表 ⇒ 无 `kModuleBase`/`kSymbolTable` ⇒ **无帧编号可言** ⇒ 不注入
    //       （与 P3 §4.4 的「门控」语义一致：本特性随元数据表启用）。
    if (!C.mod.metaCollector_) return;

    auto it = C.fn.frameSeqOf_.find(symKey);
    if (it == C.fn.frameSeqOf_.end()) {
        // 🔴 R5（简报 §2）：**禁止静默跳过**。静默 = 该函数无帧 ⇒ Error.stack traceback
        //   断链，且「缺帧」不改变任何可观测行为 ⇒ **批 4 的单测无法发现**。
        //   此处记诊断错误 ⇒ main.cpp 的 `diag.hasErrors()` 判负 ⇒ 编译以非 0 退出。
        C.error(node, "feature-18 frame injection: C.fn.frameSeqOf_ has no seqInModule for symbol '"
                    + symKey + "'（A 遍收集钩子未登记该符号）—— 帧注入失败，禁止静默继续");
        return;
    }
    // ⚠️ 命名空间必须写全 `aura_rt::meta::symbolIndexAt`（**不是** `aura_rt::symbolIndexAt`）：
    //    symbolIndexAt 定义在 aura_rt::meta（runtime/meta.h:19 开命名空间、:99 定义）⇒ 写错编不过。
    // 变量名含定义行号 ⇒ 同一作用域唯一（P4a 每个函数/方法体恒 1 处注入；P4b 的 lambda 另有其行号）。
    // 编号二元组 (moduleIdx, seqInModule) 为编译期常量，运行期由 symbolIndexAt 换算成全局 index
    //   （= kModuleBase[moduleIdx] + seqInModule，runtime/meta.h:99-101）。
    out << "  aura_rt::FrameGuard _lsg_" << defLine
        << "(aura_rt::meta::symbolIndexAt(" << C.fn.throwSiteModuleIdx_ << "u, "
        << it->second << "u), " << defLine << "u);\n";
}

// ============================================================
// 🔵 feature-18 P4b-1 B5：协程上下文 lambda 的**匿名帧**注入
//   change.md：裁定④（四处）/ 裁定⑧（两级帧区）/ §3.1.2 缺口 C / §8.2 B0b / §6.2 C6–C8
// ============================================================
void CgStmtEmitter::emitAnonFrame(std::ostream& out, const std::string& kindName,
                                  uint32_t defLine, const ASTNode& node) {
    // 🔴 **门控（R7 / change.md §0.2 判据②，P4a 的血泪）**：`NullMetadata` ⇒ **零注入**。
    //   与 `emitEntryFrame`（:905）/ `StmtGen` 的 `setFrameLine` 门控**同源**：
    //   无元数据表 ⇒ 无 `kFrameTable` / `kAnonFrameBase` ⇒ 编号无从谈起 ⇒ 不发守卫。
    //   ⚠️ 门控必须**同时**覆盖「登记」与「发射」两件事 —— 只 gate 一侧会留下
    //      「登记了匿名帧却没有对应 kFrameCount 增量」或反之的错位。
    (void)node;
    if (!C.mod.metaCollector_) return;

    // 登记 + 取号（**同源**：同一个 `seq` 既进表、又进注入文本）
    const uint32_t seq = C.mod.metaCollector_->collectAnonFrame(
        MetaAnonFrameRec{ "<" + kindName + "@" + std::to_string(defLine) + ">",
                          C.mod.sourceFile_, defLine });
    ++C.fn.anonFrameSeq_;   // 仅作本模块计数自证（登记序号以 collector 返回值为准）

    // 注入形态（§3.1.4 N12 的运行时表达式形态 —— 匿名帧走**另一个区**的换算函数）：
    //     aura_rt::FrameGuard _lsga_<line>_<seq>(
    //         aura_rt::meta::anonFrameIndexAt(<moduleIdx>u, <seq>u), <line>u);
    // ⚠️ 命名空间必须写全 `aura_rt::meta::`（同 `symbolIndexAt`，见 :916 的教训）。
    // ⚠️ RAII：构造 pushFrame、析构 popFrame（异常路径亦配平）—— 与函数帧守卫同一机制。
    out << C.indentStr() << "aura_rt::FrameGuard _lsga_" << defLine << "_" << seq
        << "(aura_rt::meta::anonFrameIndexAt(" << C.fn.throwSiteModuleIdx_ << "u, "
        << seq << "u), " << defLine << "u);\n";
}

// ============================================================
// feature-15 S6：帧级根表
//
// feature-15 S9-C7：旧轨开关（整程序关闭 + 逐组选择）已删除 ⇒ 帧根表是
//   **唯一**路径，本函数无条件分配帧 id 并发声明（原 `C.mod.frameRoots_`/`rootGroups_` 门控已移除）。
// ============================================================

void CgStmtEmitter::emitRootFrame(std::ostream& out) {
    // feature-24 批 9（S2）：实现抽到 CgGuards.h 的共享 helper（FrameIdGuard 持 CgContext&，
    //   不再持 CodeGenerator&；两者共用同一实现）。
    cgEmitRootFrame(C, out);
}

// ============================================================
// feature-15 S7-B5（方案 E）：值持有型根的声明文本（帧槽薄句柄 / GcRootHandle）
//
// 7 个发射点（#28/#30/#33/#34/#38/#39/#41）的旧轨形态**统一**是
//   `GcRootHandle<T> name(initExpr, GcRootScope::ThreadLocal)`   ← Value 模式
// （值拷进句柄的 `val_`，GC compact 原位重写 `val_`，`name.get()` 读 `val_`）。
// `FrameSlot<T> name(_rf_<id>, initExpr)` 在语义上与之**逐项对齐**：
//   拷贝进 `value_` ↔ 拷贝进 `val_`；登记 `&value_` 到帧 ↔ 注册 `val_` 到线程局部链；
//   `get()` 返回 `value_` ↔ `get()` 返回 `val_`。
// ⇒ 产物侧唯一变化是**声明文本**：所有 `name.get()`、捕获槽类型串（`C.syms.gcRootTypes_`）、
//   spawn 的 Global 句柄转换、`StmtLet.cpp:916` 的「是否已根」判定**全部不变**。
//
// ⚠️ 模板实参必须与旧轨**同串**：`#28/#30/#38` 传的是 `decltype(<raw裸名>)`（如
//   `decltype(s_raw)`），切到 FrameSlot 后 `<raw裸名>` 仍是那个 `_raw` 变量（声明照旧
//   保留）⇒ 类型完整、不引用不存在的名字。**不要**换成源码名。
// ⚠️ `#41` 的 initExpr 是调用侧已有的 `const_cast<T&>(<raw>)` —— 与旧轨同款，
//   FrameSlot 自身不处理 const（`T` 恒为非 const 指针类型）。
// ============================================================
std::string CgStmtEmitter::rootHandleDeclText(const std::string& cppType,
                                              const std::string& name,
                                              const std::string& initExpr) const {
    // S9-C7: the FrameSlot branch is the only one left. The `C.fn.frameEmitted_` test is kept
    // because a frame-less context (rare, e.g. codegen without a RootFrame skeleton) still
    // must not reference an undeclared `_rf_N`.
    if (C.fn.frameEmitted_) {
        return "aura_rt::FrameSlot<" + cppType + "> " + name + "(_rf_"
             + std::to_string(C.fn.currentFrameId_) + ", " + initExpr + ")";
    }
    return "aura_rt::GcRootHandle<" + cppType + "> " + name + "(" + initExpr
         + ", aura_rt::GcRootScope::ThreadLocal)";
}

} // namespace Aura

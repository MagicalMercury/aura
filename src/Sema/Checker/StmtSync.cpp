#include "Sema/SemAnalyzer.h"
#include "../../AST/AstWalk.h"
#include <algorithm>   // Scheme B 批 2：refCaptureVars 去重（std::ranges::find）

namespace Aura {

// ============================================================
// lock (e1, e2, ...) { body }
//
// v1.0: Mutex；v1.1: RWMutex/Once；v1.2: 多锁列表
//
// 规则：
//   L1: 每个 lockExpr 必须是 Mutex/RWMutexReadView/RWMutexWriteView/Once
//   L3: 块内禁止 return/break/continue 跨出（由各 check*Stmt 检查 inLockBlock_）
//   L4: 块内禁止 await
//   L6: 块内禁止 spawn
//   L8: 多锁语句中禁止包含 Once（Once 语义与多锁不兼容）
//   L9: 多锁语句中编译期可识别的重复锁（同 Identifier 或同字段链）报错
// ============================================================

// L9 辅助：编译期判断两个锁表达式是否相同（best-effort）
// 仅识别 Identifier 同名 / MemberAccessExpr 同字段链
// 其他情况（函数调用、动态索引）返回 false，依赖运行时 L5 检测
static bool isSameLockExpr(const ASTNode* a, const ASTNode* b) {
    if (!a || !b) return false;
    // Identifier 同名
    if (auto* ia = dynamic_cast<const Identifier*>(a)) {
        if (auto* ib = dynamic_cast<const Identifier*>(b)) {
            return ia->name == ib->name;
        }
        return false;
    }
    // MemberAccessExpr 同字段链
    if (auto* ma = dynamic_cast<const MemberAccessExpr*>(a)) {
        if (auto* mb = dynamic_cast<const MemberAccessExpr*>(b)) {
            return ma->member == mb->member
                && isSameLockExpr(ma->object.get(), mb->object.get());
        }
        return false;
    }
    // 其他表达式（函数调用、索引等）编译期无法判断，返回 false
    return false;
}

namespace {
// bug-135：块体「spawn + 阻塞消费」死锁扫描（实现在文件下方的匿名命名空间，
// 因为需要 StmtWalker/ExprWalker 的完整访问器；此处前置声明供 checkSyncStmt 使用）。
const ASTNode* syncBodySpawnBlockDeadlockNode(const BlockStmt& body);
} // namespace

void SemAnalyzer::checkSyncStmt(const SyncStmt& stmt) {
    // sync thread 分支：多线程模式
    if (stmt.isThread) {
        // R1: 禁止嵌套 sync thread
        if (inSyncThreadBlock_) {
            error(stmt, "nested sync thread not allowed");
            return;
        }
        // R4: maxExpr 类型检查
        if (stmt.maxExpr) checkSyncMax(*stmt.maxExpr, "sync thread");
        // 进入 sync thread 块：设置标志（spawn 将走 R3 检查分支）
        SyncBoundaryGuard bg(*this, "sync thread");
        ScopedValue<bool> g1(insideSync_, true);
        ScopedValue<bool> g2(inSyncThreadBlock_, true);
        if (stmt.body) checkBlock(*stmt.body);
        return;
    }

    // 原有 sync 协程逻辑
    if (stmt.maxExpr) checkSyncMax(*stmt.maxExpr, "sync");
    SyncBoundaryGuard bg(*this, "sync");
    ScopedValue<bool> g(insideSync_, true);
    if (stmt.body) checkBlock(*stmt.body);

    // bug-135：块体「spawn + 阻塞消费」⇒ 必然死锁，必须给诊断。
    // ⚠️ 顺序要求：必须在 checkBlock() 之后（扫描依赖已写好的 inferredType）。
    // ⚠️ 只在**非 thread** 分支做：`sync thread` / `sync thread for` 走真线程池，
    //    块体内阻塞消费合法（早在上方 isThread 分支 return，天然不会走到这里）。
    if (stmt.body) {
        if (const ASTNode* blockingNode = syncBodySpawnBlockDeadlockNode(*stmt.body)) {
            error(*blockingNode,
                  "sync block body cannot block on a channel while it also spawns producers"
                  " — spawn tasks do not start until the block exits, so this would deadlock"
                  " (move the consumer into a spawn task)");
        }
    }
}

void SemAnalyzer::checkSyncForStmt(const SyncForStmt& stmt) {
    // 检查可选的 max 表达式
    if (stmt.maxExpr) checkSyncMax(*stmt.maxExpr, "sync for");

    if (!stmt.iterable) {
        // 尽力模式防御：`sync for x in { ... }`（parseExpr 返回 null，与 checkForStmt
        // 同族）→ 干净报错而非 inferExpr(*stmt.iterable) 空指针崩溃
        error(stmt, "expected expression after 'sync for'");
        return;
    }

    // 推断迭代器类型 → 获取元素类型作为 spawn 参数类型（含 GenericSemType 通道类型）
    auto iterType = inferExpr(*stmt.iterable);
    auto elemType = elemTypeOf(iterType.get());
    // A4：无标注 channel（元素不可知）的 sync for-in 与普通 for-in 对齐报错（须显式标注 <T>）
    if (auto* g = dynamic_cast<const GenericSemType*>(iterType.get())) {
        if ((g->name == "channel" || g->name == "sync.Channel") && g->resolvedName.empty()) {
            error(stmt, "cannot infer element type of '" + g->name
                  + "'; add explicit type annotation (e.g. " + g->name + "<int>)");
        }
    }

    // 检查 body（spawn 体内 itemName 可用）
    symtab_.enterScope();
    {
        Symbol sym;
        sym.kind = SymKind::Variable;
        sym.name = stmt.itemName;
        sym.type = std::move(elemType);
        symtab_.define(std::move(sym));
    }

    if (stmt.isThread) {
        // R1: 禁止嵌套 sync thread
        if (inSyncThreadBlock_) {
            error(stmt, "nested sync thread not allowed");
            symtab_.exitScope();
            return;
        }
        SyncBoundaryGuard bg(*this, "sync thread for");
        ScopedValue<bool> g1(insideSync_, true);
        ScopedValue<bool> g2(inSyncThreadBlock_, true);
        if (stmt.body) checkBlock(*stmt.body);
    } else {
        SyncBoundaryGuard bg(*this, "sync for");
        ScopedValue<bool> g(insideSync_, true);
        if (stmt.body) checkBlock(*stmt.body);
    }
    // bug-143（方案甲）：在 exitScope **之前**检测「对 sync for 之外的值类型变量赋值」。
    //   此刻 body 内声明的局部已出作用域 ⇒ `lookup` 只可能命中外层（再加 innerDecls 双保险）。
    if (stmt.body) checkSyncForOuterValueWrite(stmt);
    symtab_.exitScope();
}

// ============================================================
// feature-14 U1 — spawn 闭包自由变量分析
//
// 为何 Sema 侧要自己写：CodeGen 的 IdRefCollector / DeclaredCollector 是
// CodeGenerator 的**私有嵌套类**（CodeGen.h:164/217），Sema 侧不可见；
// 且它们的判定依赖 registeredTypes_ 等 CodeGen 状态（Sema 无此状态）。
// 因此复用底层的 StmtWalker/ExprWalker 框架（src/AST/AstWalk.h）
// 而不重造遍历分发链——同时与 CodeGen 口径对齐。
//
// 口径（必须与 CodeGen genSpawnStmt 的 freeVars 一致）：
//   自由变量 = idRefs(body) - body 内局部声明 - stmt.params -
//              内置函数名 - 外层可见类型名
//   （io 单独处理：它由 CodeGen 按需追加为 lambda 形参，不隔离则会误报）
//
// 策略：宁漏勿误。只在「该名字在 Sema 符号表中可见为外层变量」时才报错；
// 任何不确定（不在符号表、未知类型名、内置名、对象属性、方法名）
// 一律不报——不可能因 U1 产生新误报。
// ============================================================

namespace {

// 代码块内局部声明收集器（对应 CodeGen.h 的 DeclaredCollector）。
struct DeclaredNameCollector {
    std::set<std::string>& out;
    bool collectStmt(const Stmt& st) { return StmtWalker<DeclaredNameCollector>::walk(st, *this); }
    bool collectExpr(const ASTNode& e) { return ExprWalker<DeclaredNameCollector>::walk(e, *this); }

    bool visit(const LetDecl& n, DeclaredNameCollector& self) {
        out.insert(n.name);
        for (auto& x : n.names) out.insert(x);
        if (n.initializer) self.collectExpr(*n.initializer);
        return false;
    }
    bool visit(const ConstDecl& n, DeclaredNameCollector& self) {
        out.insert(n.name);
        for (auto& x : n.names) out.insert(x);
        if (n.initializer) self.collectExpr(*n.initializer);
        return false;
    }
    bool visit(const ForStmt& n, DeclaredNameCollector& self) {
        out.insert(n.itemName);
        if (n.iterable) self.collectExpr(*n.iterable);
        if (n.body) for (auto& x : n.body->stmts) if (x) self.collectStmt(*x);
        return false;
    }
    bool visit(const SyncForStmt& n, DeclaredNameCollector& self) {
        out.insert(n.itemName);
        if (n.iterable) self.collectExpr(*n.iterable);
        if (n.body) for (auto& x : n.body->stmts) if (x) self.collectStmt(*x);
        return false;
    }
    bool visit(const TryCatchStmt& n, DeclaredNameCollector& self) {
        out.insert(n.catchVar);
        if (n.tryBody) for (auto& x : n.tryBody->stmts) if (x) self.collectStmt(*x);
        if (n.catchBody) for (auto& x : n.catchBody->stmts) if (x) self.collectStmt(*x);
        return false;
    }
    bool visit(const MatchStmt& n, DeclaredNameCollector& self) {
        for (auto& c : n.cases)
            if (auto* tp = dynamic_cast<const TypePattern*>(c.pattern.get()))
                if (!tp->varName.empty()) out.insert(tp->varName);
        if (n.expr) self.collectExpr(*n.expr);
        for (auto& c : n.cases)
            if (c.body) {
                if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get())) self.collectStmt(*cb);
                else self.collectExpr(*c.body);
            }
        return false;
    }
    bool visit(const BlockStmt& n, DeclaredNameCollector& self) {
        for (auto& x : n.stmts) if (x) self.collectStmt(*x);
        return false;
    }
    bool visit(const IfStmt& n, DeclaredNameCollector& self) {
        if (n.condition) self.collectExpr(*n.condition);
        if (n.thenBranch) self.collectStmt(*n.thenBranch);
        for (auto& ei : n.elseIfs) {
            if (ei.condition) self.collectExpr(*ei.condition);
            if (ei.body) self.collectStmt(*ei.body);
        }
        if (n.elseBranch) self.collectStmt(*n.elseBranch);
        return false;
    }
    bool visit(const WhileStmt& n, DeclaredNameCollector& self) {
        if (n.condition) self.collectExpr(*n.condition);
        if (n.body) self.collectStmt(*n.body);
        return false;
    }
    bool visit(const LoopStmt& n, DeclaredNameCollector& self) {
        if (n.body) self.collectStmt(*n.body);
        return false;
    }
    bool visit(const SyncStmt& n, DeclaredNameCollector& self) {
        if (n.body) for (auto& x : n.body->stmts) if (x) self.collectStmt(*x);
        return false;
    }
    bool visit(const SpawnStmt& n, DeclaredNameCollector& self) {
        for (auto& p : n.params) out.insert(p.name);
        if (n.callExpr) return self.collectExpr(*n.callExpr);
        for (auto& x : n.body) if (x) self.collectStmt(*x);
        return false;
    }
    bool visit(const ReturnStmt& n, DeclaredNameCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const ThrowStmt& n, DeclaredNameCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const ExprStmt& n, DeclaredNameCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const BreakStmt&, DeclaredNameCollector&) { return false; }
    bool visit(const ContinueStmt&, DeclaredNameCollector&) { return false; }

    // 深入内层闭包：内层参数/体内声明对外层而言是「不可见的”名字」。
    // ⚠️ 但它们也不应该被报「未捕获」——所以下方筛选时对
    // 「出现在内层闭包参数上的名字」一律跳过（见 nestedClosureParams）。
    bool visit(const FunExpr& n, DeclaredNameCollector& self) {
        for (auto& p : n.params) out.insert(p.name);
        if (n.body) for (auto& x : n.body->stmts) if (x) self.collectStmt(*x);
        return false;
    }

    bool visit(const BinaryExpr& n, DeclaredNameCollector& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
    bool visit(const UnaryExpr& n, DeclaredNameCollector& self) { if (n.operand) self.collectExpr(*n.operand); return false; }
    bool visit(const CallExpr& n, DeclaredNameCollector& self) { if (n.callee) self.collectExpr(*n.callee); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
    bool visit(const MethodCallExpr& n, DeclaredNameCollector& self) { if (n.object) self.collectExpr(*n.object); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
    bool visit(const MemberAccessExpr& n, DeclaredNameCollector& self) { if (n.object) self.collectExpr(*n.object); return false; }
    bool visit(const IndexExpr& n, DeclaredNameCollector& self) { if (n.object) self.collectExpr(*n.object); if (n.index) self.collectExpr(*n.index); return false; }
    bool visit(const AssignExpr& n, DeclaredNameCollector& self) { if (n.target) self.collectExpr(*n.target); if (n.value) self.collectExpr(*n.value); return false; }
    bool visit(const ErrorPropagationExpr& n, DeclaredNameCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const PipeExpr& n, DeclaredNameCollector& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
    bool visit(const ConditionalExpr& n, DeclaredNameCollector& self) { if (n.cond) self.collectExpr(*n.cond); if (n.thenBranch) self.collectExpr(*n.thenBranch); if (n.elseBranch) self.collectExpr(*n.elseBranch); return false; }
    bool visit(const ListExpr& n, DeclaredNameCollector& self) { for (auto& e : n.elements) if (e) self.collectExpr(*e); return false; }
    bool visit(const RecordExpr& n, DeclaredNameCollector& self) { for (auto& f : n.fields) if (f.value) self.collectExpr(*f.value); return false; }
    bool visit(const Identifier&, DeclaredNameCollector&) { return false; }
    bool visit(const IntLiteral&, DeclaredNameCollector&) { return false; }
    bool visit(const FloatLiteral&, DeclaredNameCollector&) { return false; }
    bool visit(const StringLiteral&, DeclaredNameCollector&) { return false; }
    bool visit(const BoolLiteral&, DeclaredNameCollector&) { return false; }
    bool visit(const NoneLiteral&, DeclaredNameCollector&) { return false; }
};

// 标识符引用 + 内层闭包形参名收集器（一遍遍历同时做两件事）。
//
// nestedClosureParams：spauwn body 内嵌套的语言闭包/fun 表达式的形参名。
//   这些名字在外层 body 不可见（不是自由变量），但它们不是「未捕获」
//   —— 因此需要单独排除，否则会误报。
struct SpawnBodyScanner {
    std::set<std::string>& refs;
    std::set<std::string>& nestedClosureParams;

    bool collectStmt(const Stmt& st) { return StmtWalker<SpawnBodyScanner>::walk(st, *this); }
    bool collectExpr(const ASTNode& e) { return ExprWalker<SpawnBodyScanner>::walk(e, *this); }

    bool visit(const Identifier& n, SpawnBodyScanner&) { refs.insert(n.name); return false; }
    bool visit(const FunExpr& n, SpawnBodyScanner& self) {
        for (auto& p : n.params) self.nestedClosureParams.insert(p.name);
        if (n.body) for (auto& x : n.body->stmts) if (x) self.collectStmt(*x);
        return false;
    }
    bool visit(const SpawnStmt& n, SpawnBodyScanner& self) {
        for (auto& p : n.params) self.nestedClosureParams.insert(p.name);
        if (n.callExpr) return self.collectExpr(*n.callExpr);
        for (auto& x : n.body) if (x) self.collectStmt(*x);
        return false;
    }

    bool visit(const BlockStmt& n, SpawnBodyScanner& self) { for (auto& x : n.stmts) if (x) self.collectStmt(*x); return false; }
    bool visit(const ReturnStmt& n, SpawnBodyScanner& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const ThrowStmt& n, SpawnBodyScanner& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const ExprStmt& n, SpawnBodyScanner& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const IfStmt& n, SpawnBodyScanner& self) {
        if (n.condition) self.collectExpr(*n.condition);
        if (n.thenBranch) self.collectStmt(*n.thenBranch);
        for (auto& ei : n.elseIfs) {
            if (ei.condition) self.collectExpr(*ei.condition);
            if (ei.body) self.collectStmt(*ei.body);
        }
        if (n.elseBranch) self.collectStmt(*n.elseBranch);
        return false;
    }
    bool visit(const WhileStmt& n, SpawnBodyScanner& self) { if (n.condition) self.collectExpr(*n.condition); if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const ForStmt& n, SpawnBodyScanner& self) { if (n.iterable) self.collectExpr(*n.iterable); if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const LoopStmt& n, SpawnBodyScanner& self) { if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const TryCatchStmt& n, SpawnBodyScanner& self) {
        if (n.tryBody) self.collectStmt(*n.tryBody);
        if (n.catchBody) self.collectStmt(*n.catchBody);
        return false;
    }
    bool visit(const SyncStmt& n, SpawnBodyScanner& self) { if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const SyncForStmt& n, SpawnBodyScanner& self) { if (n.iterable) self.collectExpr(*n.iterable); if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const MatchStmt& n, SpawnBodyScanner& self) {
        if (n.expr) self.collectExpr(*n.expr);
        for (auto& c : n.cases)
            if (c.body) {
                if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get())) self.collectStmt(*cb);
                else self.collectExpr(*c.body);
            }
        return false;
    }
    bool visit(const LetDecl& n, SpawnBodyScanner& self) { if (n.initializer) self.collectExpr(*n.initializer); return false; }
    bool visit(const ConstDecl& n, SpawnBodyScanner& self) { if (n.initializer) self.collectExpr(*n.initializer); return false; }
    bool visit(const BreakStmt&, SpawnBodyScanner&) { return false; }
    bool visit(const ContinueStmt&, SpawnBodyScanner&) { return false; }

    bool visit(const BinaryExpr& n, SpawnBodyScanner& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
    bool visit(const UnaryExpr& n, SpawnBodyScanner& self) { if (n.operand) self.collectExpr(*n.operand); return false; }
    bool visit(const CallExpr& n, SpawnBodyScanner& self) { if (n.callee) self.collectExpr(*n.callee); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
    bool visit(const MemberAccessExpr& n, SpawnBodyScanner& self) {
        // ⚠️ 只收集 object，不收集 field 名——字段名不是变量引用。
        if (n.object) self.collectExpr(*n.object);
        return false;
    }
    bool visit(const IndexExpr& n, SpawnBodyScanner& self) { if (n.object) self.collectExpr(*n.object); if (n.index) self.collectExpr(*n.index); return false; }
    bool visit(const AssignExpr& n, SpawnBodyScanner& self) { if (n.target) self.collectExpr(*n.target); if (n.value) self.collectExpr(*n.value); return false; }
    bool visit(const ErrorPropagationExpr& n, SpawnBodyScanner& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const PipeExpr& n, SpawnBodyScanner& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
    bool visit(const ConditionalExpr& n, SpawnBodyScanner& self) { if (n.cond) self.collectExpr(*n.cond); if (n.thenBranch) self.collectExpr(*n.thenBranch); if (n.elseBranch) self.collectExpr(*n.elseBranch); return false; }
    bool visit(const ListExpr& n, SpawnBodyScanner& self) { for (auto& e : n.elements) if (e) self.collectExpr(*e); return false; }
    bool visit(const RecordExpr& n, SpawnBodyScanner& self) { for (auto& f : n.fields) if (f.value) self.collectExpr(*f.value); return false; }
    bool visit(const IntLiteral&, SpawnBodyScanner&) { return false; }
    bool visit(const FloatLiteral&, SpawnBodyScanner&) { return false; }
    bool visit(const StringLiteral&, SpawnBodyScanner&) { return false; }
    bool visit(const BoolLiteral&, SpawnBodyScanner&) { return false; }
    bool visit(const NoneLiteral&, SpawnBodyScanner&) { return false; }

    // MethodCallExpr：只收集 object 与 args（method 名不是变量）
    bool visit(const MethodCallExpr& n, SpawnBodyScanner& self) {
        if (n.object) self.collectExpr(*n.object);
        for (auto& a : n.args) if (a) self.collectExpr(*a);
        return false;
    }
};

// ============================================================
// bug-135 — `sync` 块体「spawn + 阻塞消费」死锁扫描器
//
// 语义依据（非猜测）：
//   - 块体内联：CodeGen `src/CodeGen/StmtSync.cpp:118-127`「sync { } / sync(max=N) { }」
//     把块体**直接展开在调用方协程里**，块尾才 `co_await _ctx.wait_all()`；
//   - 任务只收集不启动：`runtime/builtin/sync_context.h:91-93` `addTask()` 仅 push_back，
//     `:153-158` `wait_all()` 才逐项 `co_await` ⇒ **spawn 的启动时刻 = 块出口**。
//   ⇒ 块体内直接阻塞等待这些生产者**必然死锁**（`sync_context.h:123-128` 的注释亦点明
//     「sync 跑在主协程上，阻塞会卡死事件循环」）。
//
// 判据两级，**缺一不报**：
//   ① 块体内存在 SpawnStmt（任意形态；if/while/for/match/try 等内联分支内也算）
//   ② 块体内存在阻塞消费：`for v in <channel>` 或 `<channel>.receive()`
//
// 扫描边界（防误报——变体 b/c/e 必须保持沉默）：
//   - **不下潜** spawn 任务体：消费者写在 spawn 任务里是**正确**写法（used/5.aura K23）；
//     spawn 的显式实参在外层域求值，仍照常扫；
//   - **不下潜**嵌套 SyncStmt / SyncForStmt：各自独立同步域，内层自会判定
//     （`sync thread` 走真线程池，本就不在诊断范围内）；
//   - **不下潜** FunExpr 体：宁漏勿误；
//   - if/while/for/loop/match/try 的**内联**体照常下潜。
// ============================================================
bool isChannelSemType(const SemType* t) {
    if (!t) return false;
    if (auto* g = dynamic_cast<const GenericSemType*>(t))
        return g->name == "channel" || g->name == "sync.Channel";
    return false;
}

struct SyncBodyBlockingScanner {
    bool hasSpawn = false;                  // ① 命中
    const ASTNode* blockingNode = nullptr;  // ② 首个命中节点（报错定位）

    bool scanStmt(const Stmt& st) { return StmtWalker<SyncBodyBlockingScanner>::walk(st, *this); }
    bool scanExpr(const ASTNode& e) { return ExprWalker<SyncBodyBlockingScanner>::walk(e, *this); }

    // ---------------- 语句 ----------------
    bool visit(const BlockStmt& n, SyncBodyBlockingScanner& self) {
        for (auto& x : n.stmts) if (x) self.scanStmt(*x);
        return false;
    }
    bool visit(const SpawnStmt& n, SyncBodyBlockingScanner& self) {
        self.hasSpawn = true;                       // ① 命中
        // 实参在外层域求值 ⇒ 照常扫；任务体（body）**不下潜**（变体 b 合法）
        for (auto& a : n.args) if (a) self.scanExpr(*a);
        if (n.callExpr) self.scanExpr(*n.callExpr);
        return false;
    }
    bool visit(const ForStmt& n, SyncBodyBlockingScanner& self) {
        if (!self.blockingNode && n.iterable && isChannelSemType(n.iterable->inferredType))
            self.blockingNode = &n;                 // ② 命中：for v in <channel>
        if (n.iterable) self.scanExpr(*n.iterable);
        if (n.body) self.scanStmt(*n.body);
        return false;
    }
    bool visit(const WhileStmt& n, SyncBodyBlockingScanner& self) {
        if (n.condition) self.scanExpr(*n.condition);
        if (n.body) self.scanStmt(*n.body);
        return false;
    }
    bool visit(const LoopStmt& n, SyncBodyBlockingScanner& self) {
        if (n.body) self.scanStmt(*n.body);
        return false;
    }
    bool visit(const IfStmt& n, SyncBodyBlockingScanner& self) {
        if (n.condition) self.scanExpr(*n.condition);
        if (n.thenBranch) self.scanStmt(*n.thenBranch);
        for (auto& ei : n.elseIfs) {
            if (ei.condition) self.scanExpr(*ei.condition);
            if (ei.body) self.scanStmt(*ei.body);
        }
        if (n.elseBranch) self.scanStmt(*n.elseBranch);
        return false;
    }
    bool visit(const TryCatchStmt& n, SyncBodyBlockingScanner& self) {
        if (n.tryBody) self.scanStmt(*n.tryBody);
        if (n.catchBody) self.scanStmt(*n.catchBody);
        return false;
    }
    bool visit(const MatchStmt& n, SyncBodyBlockingScanner& self) {
        if (n.expr) self.scanExpr(*n.expr);
        for (auto& c : n.cases)
            if (c.body) {
                if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get())) self.scanStmt(*cb);
                else self.scanExpr(*c.body);
            }
        return false;
    }
    bool visit(const LetDecl& n, SyncBodyBlockingScanner& self) {
        if (n.initializer) self.scanExpr(*n.initializer);
        return false;
    }
    bool visit(const ConstDecl& n, SyncBodyBlockingScanner& self) {
        if (n.initializer) self.scanExpr(*n.initializer);
        return false;
    }
    bool visit(const ReturnStmt& n, SyncBodyBlockingScanner& self) {
        if (n.expr) self.scanExpr(*n.expr);
        return false;
    }
    bool visit(const ThrowStmt& n, SyncBodyBlockingScanner& self) {
        if (n.expr) self.scanExpr(*n.expr);
        return false;
    }
    bool visit(const ExprStmt& n, SyncBodyBlockingScanner& self) {
        if (n.expr) self.scanExpr(*n.expr);
        return false;
    }
    // 嵌套同步域：独立判定，本层不越界（`sync thread` 合法 ⇒ 不能把它的语句算到外层）
    bool visit(const SyncStmt&, SyncBodyBlockingScanner&) { return false; }
    bool visit(const SyncForStmt&, SyncBodyBlockingScanner&) { return false; }
    bool visit(const BreakStmt&, SyncBodyBlockingScanner&) { return false; }
    bool visit(const ContinueStmt&, SyncBodyBlockingScanner&) { return false; }

    // ---------------- 表达式 ----------------
    bool visit(const MethodCallExpr& n, SyncBodyBlockingScanner& self) {
        if (!self.blockingNode && n.method == "receive"
            && n.object && isChannelSemType(n.object->inferredType))
            self.blockingNode = &n;                 // ② 命中：<channel>.receive()
        if (n.object) self.scanExpr(*n.object);
        for (auto& a : n.args) if (a) self.scanExpr(*a);
        return false;
    }
    // 闭包体：可能逃逸到别处调用，也可能就地调用 —— 宁漏勿误，不下潜
    bool visit(const FunExpr&, SyncBodyBlockingScanner&) { return false; }

    bool visit(const BinaryExpr& n, SyncBodyBlockingScanner& self) { if (n.left) self.scanExpr(*n.left); if (n.right) self.scanExpr(*n.right); return false; }
    bool visit(const UnaryExpr& n, SyncBodyBlockingScanner& self) { if (n.operand) self.scanExpr(*n.operand); return false; }
    bool visit(const CallExpr& n, SyncBodyBlockingScanner& self) { if (n.callee) self.scanExpr(*n.callee); for (auto& a : n.args) if (a) self.scanExpr(*a); return false; }
    bool visit(const MemberAccessExpr& n, SyncBodyBlockingScanner& self) { if (n.object) self.scanExpr(*n.object); return false; }
    bool visit(const IndexExpr& n, SyncBodyBlockingScanner& self) { if (n.object) self.scanExpr(*n.object); if (n.index) self.scanExpr(*n.index); return false; }
    bool visit(const AssignExpr& n, SyncBodyBlockingScanner& self) { if (n.target) self.scanExpr(*n.target); if (n.value) self.scanExpr(*n.value); return false; }
    bool visit(const ErrorPropagationExpr& n, SyncBodyBlockingScanner& self) { if (n.expr) self.scanExpr(*n.expr); return false; }
    bool visit(const PipeExpr& n, SyncBodyBlockingScanner& self) { if (n.left) self.scanExpr(*n.left); if (n.right) self.scanExpr(*n.right); return false; }
    bool visit(const ConditionalExpr& n, SyncBodyBlockingScanner& self) { if (n.cond) self.scanExpr(*n.cond); if (n.thenBranch) self.scanExpr(*n.thenBranch); if (n.elseBranch) self.scanExpr(*n.elseBranch); return false; }
    bool visit(const ListExpr& n, SyncBodyBlockingScanner& self) { for (auto& e : n.elements) if (e) self.scanExpr(*e); return false; }
    bool visit(const RecordExpr& n, SyncBodyBlockingScanner& self) { for (auto& f : n.fields) if (f.value) self.scanExpr(*f.value); return false; }
    bool visit(const Identifier&, SyncBodyBlockingScanner&) { return false; }
    bool visit(const IntLiteral&, SyncBodyBlockingScanner&) { return false; }
    bool visit(const FloatLiteral&, SyncBodyBlockingScanner&) { return false; }
    bool visit(const StringLiteral&, SyncBodyBlockingScanner&) { return false; }
    bool visit(const BoolLiteral&, SyncBodyBlockingScanner&) { return false; }
    bool visit(const NoneLiteral&, SyncBodyBlockingScanner&) { return false; }
};

// bug-135：命中「块体内既有 spawn、又有阻塞消费」⇒ 返回阻塞节点（报错定位）；否则 nullptr。
// 必须在 checkBlock() **之后**调用 —— 依赖 inferExpr() 已写到节点上的 inferredType
// （src/Sema/Checker/ExprInfer.cpp:78-83），不重复推断、不产生第二次诊断。
const ASTNode* syncBodySpawnBlockDeadlockNode(const BlockStmt& body) {
    SyncBodyBlockingScanner sc;
    for (auto& s : body.stmts) if (s) sc.scanStmt(*s);
    return sc.hasSpawn ? sc.blockingNode : nullptr;
}

} // namespace

// spawn 闭包形态：检查 body 引用的外层变量是否都在捕获名单内。
//
// ⚠️ 必须在 symtab_.enterScope()（参数作用域）**之前**调用——
//    否则 body 中的「未捕获名」会因参数已入符号表而被当成「已声明」。
void SemAnalyzer::checkSpawnClosureCaptures(const SpawnStmt& stmt) {
    // 捕获名单 = params（显式列出的都算捕获）+ args 中的同名形参（已经在上方校验过）
    std::set<std::string> captured;
    for (auto& p : stmt.params) captured.insert(p.name);

    // 空 body（刚只有 spawn (x: int) {}）无需检查
    if (stmt.body.empty()) return;

    std::set<std::string> idRefs;
    std::set<std::string> nestedClosureParams;
    SpawnBodyScanner scanner{idRefs, nestedClosureParams};
    for (auto& s : stmt.body)
        if (s) scanner.collectStmt(*s);

    std::set<std::string> declared;
    DeclaredNameCollector declCol{declared};
    for (auto& s : stmt.body)
        if (s) declCol.collectStmt(*s);

    for (auto& name : idRefs) {
        if (name.empty()) continue;
        if (captured.count(name)) continue;        // 已在捕获名单内
        if (declared.count(name)) continue;        // body 内局部声明
        if (nestedClosureParams.count(name)) continue;  // 内层闭包形参（非自由变量）
        if (name == "io") continue;                // CodeGen 按需追加为 lambda 形参
        // 内置函数名（str / range / Iterator 等）不捕获——与 CodeGen 同口径
        if (BuiltinRegistry::get().hasFunctionName(name)) continue;
        // 不在符号表：可能是类型名 / 未知名。
        // 只报「可确认是外层变量」的——宁漏勿误。
        auto* sym = symtab_.lookup(name);
        if (!sym) continue;
        if (sym->kind != SymKind::Variable && sym->kind != SymKind::Parameter) continue;

        error(stmt, "spawn body references '" + name
              + "' which is not in the capture list: add it as 'spawn ("
              + name + ": <type>, ...)'");
    }
}

void SemAnalyzer::checkSpawnStmt(const SpawnStmt& stmt) {
    // feature-14 P3：原「词法必须在 sync 块内」（insideSync_）判定**已退役** ——
    // 约束改判「所在函数经调用链被 sync 可达」，由第 3 遍
    // SemAnalyzer::applySpawnReachability（Checker/CallGraph.cpp，analyze() 内
    // checkProgram 之后）统一报 E018。
    // ⚠️ 这里不再判合法性，但下面 lock / 参数 / 捕获校验与可达性无关，全部保留。
    // ⚠️ insideSync_ 变量本身保留（仍是 sync 系块上下文标记，另有他用）。

    // L6: lock 块内禁止 spawn（spawn 不应持锁）
    if (inLockBlock_) {
        error(stmt, "cannot spawn inside lock block");
        return;
    }

    // bug-201（批 F，F5）：`try { spawn … } catch` 的 catch 是死代码 —— spawn 是语句，
    //   任务体错误在**外层 sync 块尾** wait_all() 才抛出，早已脱离该 try 的词法范围。
    //   判据（spawnInsideDeadTry）：spawn 处于某 try 块体内、且其间未跨过任何
    //   sync/spawn 任务边界 ⇒ 那个 try 在 sync 块内部，catch 永不触发。
    //   ✅ 放行：`try { sync { spawn … } } catch`（try 在 sync 外，能捕到）与
    //   `try { if c { spawn … } }` 仍会被本判据拒绝（catch 同样是死代码，比「仅直接父块」
    //   更严）；`sync { spawn { try { … } catch } }`（try 在任务体内）不受影响。
    if (spawnInsideDeadTry()) {
        error(stmt, "'spawn' cannot be wrapped in 'try' — the task body runs as a separate "
                    "coroutine and its error is re-thrown at the end of the enclosing 'sync' "
                    "block, so this 'catch' would never run. Put the 'try' inside the spawn body "
                    "(to handle one task) or around the whole 'sync' block.");
    }

    // === 调用形态：spawn func(args) ===
    // 无 body、无 params 作用域；callee/参数匹配由 inferExpr 保证；
    // R3 天然满足：args 中标识符显式可见，无隐式捕获
    if (stmt.callExpr) {
        auto _ = inferExpr(*stmt.callExpr);
        return;
    }

    // 空参数闭包拒绝：旧式自动捕获已删除
    // spawn () { ... } 无显式参数，若放行会落入 CodeGen 空路径（静默丢语句）
    if (stmt.params.empty()) {
        error(stmt, "spawn closure must have explicit params"
                    " (use 'spawn (io: Io, x: int) { ... }' or 'spawn func(args)')");
        return;
    }

    // 同名自动绑定校验：无显式实参列表（stmt.args 为空）时，CodeGen 按参数名引用
    // 外层同名变量（genSpawnStmt 同名自动绑定 / genSpawnAsThread 捕获列表）。若外层
    // 无该变量，生成的裸标识符落到 g++ "'x' was not declared"（坏 C++）——此处提前
    // 干净报错。io 由 CodeGen 特殊追加实参（StmtSpawn.cpp），不参与同名绑定，跳过
    // 校验（避免误伤 `spawn (io: Io, i: int)` 循环变量绑定形态）。
    // feature-14 P2：_tasks 分支删除——CodeGen 侧已不再追加该形参，`p.name == "_tasks"`
    // 成为永不命中的死逻辑（Phase 0 §6.4 修正的「清理死逻辑」而非「避免 argument
    // count mismatch」；后者机制不成立：下方数量校验只比用户源码里的 args/params）。
    if (stmt.args.empty()) {
        for (auto& p : stmt.params) {
            if (p.name == "io")
                continue;
            Symbol* outer = symtab_.lookup(p.name);
            if (!outer) {
                error(stmt, "cannot bind spawn parameter '" + p.name
                      + "': no outer variable of that name");
                continue;
            }
            // bug-223（2026-12-20）：同名绑定补类型校验——与显式实参同口径 isAssignable
            //   （record→接口视图 / 视图→视图判定兼容；`let sh: int` + `spawn (sh: Shape)`
            //   在修复前只查存在性被放行 → g++ `no match` 坏 C++）。p.type 为空/解析失败
            //   时跳过（防御）。
            if (p.type && outer->type) {
                auto paramTy = resolveType(*p.type);
                if (paramTy && !isAssignable(*paramTy, *outer->type)) {
                    error(stmt, "spawn parameter type mismatch: expected '"
                          + paramTy->toString() + "', got '"
                          + outer->type->toString() + "'");
                }
            }
        }
    }

    // 显式实参校验（bug-21）：spawn 闭包形态 (args) 的显式实参修复前从不被校验
    // （不 inferExpr、不校验数量/类型）→ 数量多/少、类型不匹配、未定义标识符全部
    // 静默放行 → CodeGen genSpawnStmt 按位置生成实参 → g++ too many/few /
    // invalid conversion（坏 C++）。此处补上完整校验。
    // 关键：inferExpr(args) 必须在外层作用域（enterScope 之前）执行——进入参数
    // 作用域后，与参数同名的实参标识符会被遮蔽 → 误报（control_coro_args_same_name
    // 验证外层求值是正确语义）。
    if (!stmt.args.empty()) {
        // 1. 数量校验：spawn 无默认参数、严格相等；io 也占参数位
        //（feature-14 P2：_tasks 已退役，不再有内部参数位）
        if (stmt.args.size() != stmt.params.size()) {
            error(stmt, "spawn argument count mismatch: "
                  + std::to_string(stmt.args.size()) + " args for "
                  + std::to_string(stmt.params.size()) + " parameters");
        }
        // 2. 类型校验：逐参 inferExpr + isAssignable（外层作用域求值）
        for (size_t i = 0; i < stmt.args.size() && i < stmt.params.size(); ++i) {
            if (!stmt.args[i]) continue;   // 防御 null（parseExpr 失败兜底）
            std::unique_ptr<SemType> argTy;
            std::unique_ptr<SemType> paramTy;
            const Param& p = stmt.params[i];
            // feature-14 P2：_tasks 跳过分支已删（该内部参数不再生成，
            //   `p.name != "_tasks"` 成为永不命中的死逻辑）
            if (p.type)
                paramTy = resolveType(*p.type);
            // 匿名 record 字面量实参需期望类型才能解析（决策 A，与 checkCallArgs 对齐）
            if (paramTy && isRecordLiteralArg(*stmt.args[i]))
                argTy = inferExpr(*stmt.args[i], paramTy.get());
            else
                argTy = inferExpr(*stmt.args[i]);
            if (paramTy && !isAssignable(*paramTy, *argTy)) {
                error(*stmt.args[i], "spawn argument type mismatch: expected '"
                      + paramTy->toString() + "', got '" + argTy->toString() + "'");
            }
        }
    }

    // ⚠️ 位置约束：必须在下方 enterScope() 之前调用。
    //    一旦参数进入符号表，body 中同名的“未捕获”引用会被 lookup 命中，
    //    检查就失效了。
    checkSpawnClosureCaptures(stmt);

    // 显式传参：将参数注册到 spawn 作用域（参数只读）
    symtab_.enterScope();
    for (auto& p : stmt.params) {
        Symbol sym;
        sym.kind = SymKind::Variable;
        sym.name = p.name;
        sym.type = p.type ? resolveType(*p.type) : nullptr;
        sym.isConst = true;  // spawn 参数只读
        symtab_.define(std::move(sym));
    }

    // 处理 spawn 体
    symtab_.enterScope();
    SyncBoundaryGuard bg(*this, "spawn");
    for (auto& s : stmt.body) {
        if (s) checkStmt(*s);
    }
    symtab_.exitScope();

    symtab_.exitScope();
}

void SemAnalyzer::checkExprStmt(const ExprStmt& stmt) {
    if (stmt.expr) {
        auto _ = inferExpr(*stmt.expr);
    }
}

void SemAnalyzer::checkLockStmt(const LockStmt& stmt) {
    // L1 + L8 + L9：遍历所有锁表达式
    bool hasOnce = false;
    int onceIdx = -1;
    for (size_t i = 0; i < stmt.lockExprs.size(); ++i) {
        auto& e = stmt.lockExprs[i];
        if (!e) continue;
        auto lockTy = inferExpr(*e);
        if (!lockTy) {
            error(*e, "cannot infer lock expression type");
            return;
        }
        // 识别合法锁类型：
        //   Mutex/RWMutexReadView/RWMutexWriteView/Once 在 BuiltinRegistry 注册为
        //   BuiltinPrim::Other，Sema 推断后为 GenericSemType
        bool isLockType = false;
        std::string typeName;
        if (auto* gs = dynamic_cast<const GenericSemType*>(lockTy.get())) {
            typeName = gs->name;
            if (typeName == "Mutex" || typeName == "RWMutexReadView"
                || typeName == "RWMutexWriteView" || typeName == "Once") {
                isLockType = true;
            }
        }
        if (!isLockType) {
            error(*e,
                "lock requires sync.Mutex/RWMutex.r()/.w()/Once, got '"
                + lockTy->toString() + "'");
            return;
        }
        // 标注 lockExpr 的 inferredType（供 CodeGen 读取分派）
        const_cast<ASTNode*>(e.get())->inferredType = lockTy.get();
        typeStore_.push_back(std::move(lockTy));

        // L8: 记录 Once 出现
        if (typeName == "Once") {
            hasOnce = true;
            onceIdx = (int)i;
        }

        // L9: 编译期重复锁检测（仅与前序表达式比较）
        for (size_t j = 0; j < i; ++j) {
            if (stmt.lockExprs[j] && isSameLockExpr(stmt.lockExprs[j].get(), e.get())) {
                error(*e, "duplicate lock in multi-lock statement");
                return;
            }
        }
    }

    // L8: 多锁 + Once 不兼容
    if (hasOnce && stmt.lockExprs.size() > 1) {
        error(*stmt.lockExprs[onceIdx],
            "cannot combine Once with multi-lock statement");
        return;
    }

    // 进入 lock 块：设置标志，检查 body
    ScopedValue<bool> g(inLockBlock_, true);
    if (stmt.body) checkBlock(*stmt.body);
}

// ============================================================
// `sync for` 体内写「外层**值类型**变量」的判定（bug-143 方案甲 → Scheme B 批 2 放开）
//
// 事实（scripts/_bug14x_probe/p143_syncfor 实测）：循环体被编译成
//     `requireSync()->addTask([](auto x, auto acc) { acc = acc + x; }(x, acc))`
//   —— 外层自由变量一律作为 **按值 lambda 形参**传入 ⇒ 体内 `acc = ...` 改的是副本，
//   任务结束即丢弃 ⇒ 静默错值（实测 acc1=0 / acc2=0，期望 36 / 72），无诊断无告警。
//
// **历史（bug-143，2026-12-12）**：本函数曾**报错拒绝**这类写法（"方案甲 = 止血"），
//   把静默错值变成明确诊断。
// **现在（Scheme B 批 2，2026-12-12）**：生成层修复落地 —— 这些变量改由 CodeGen 用
//   **引用形参**（`auto& v`，实参直接传外层变量 `v`）传递 ⇒ 写真实传播。
//   ⇒ 本函数**不再报错**，改为把变量名记进 `stmt.refCaptureVars`（AST 上的分析期写回，
//      `mutable`，与 `TypeExpr::inferredType` 同款），CodeGen 据此选择捕获方式。
//
// 安全论证（两条，均在本批实测）：
//   1. **生命周期**：`sync for` 展开在 `sync { … }`（`requireSync()->addTask` + 块尾
//      `wait_all`）内 —— 块会等全部任务完成才退出（READMEs/11-concurrency.md §11.1）
//      ⇒ 被引用捕获的外层局部变量在任务运行期间始终有效，不会悬垂。
//   2. **数据竞争是用户责任**：多任务共享可变状态必须用 `sync.Mutex` 保护
//      （READMEs/11-concurrency.md:372）。本批**不引入自动同步**；`sync for(max = 1)`
//      串行化形态结果确定，并发写同一累加器结果不确定（文档已写明）。
//
// 边界（与方案甲时代一致，未变）：
//   · 参与判定 —— 对**值类型**外层变量的**裸标识符重新绑定**（`acc = acc + x`）：
//       PrimSemType（Int/Float/Bool，**String 除外** —— 它是 GcString* 指针）
//       与 EnumSemType（enum 是值壳）。
//   · 不参与 —— **record 字段 / 下标 / 成员写**（`box.v = ...`、`arr[i] = ...`）：
//       经指针改的是**同一个堆对象**，本就真实生效（实测 p143b：box=10 正确）。
//   · **指针类型**变量（string / record / list / optional / 函数 / 视图）的**裸写**：
//       无法引用捕获（`FrameSlot` 值持有 + G4 名字渲染契约，见 `isSyncForOuterValueType`
//       注释）⇒ **明确诊断**，绝不静默。record **字段**写仍放行（经指针改同一堆对象）。
//   · 不参与 —— 普通 `for` + 内层 `sync` 块：不经过本函数（实测 acc=20 正确）。
//   · **嵌套 `sync for`**：收集器**下潜**嵌套体（p143f 实测 acc=0）⇒ 内外两层各自登记。
//   · `sync thread for`（stmt.isThread）：真线程（线程 lambda 按值捕获）⇒ 体内裸写
//       **明确诊断**（本批底线：绝不静默；此前是直接 return ⇒ 静默丢写）。
//   · **表达式位置**的裸写（`let y = (acc = 1)`、`foo(acc = 1)`、`if (acc = 1) {}` …）
//       已由表达式层收集器统一登记（残留 ④）。
//
// 「是否外层变量」判定（双重保证，防误报局部）：
//   1. 本函数在 `checkBlock` **之后**调用 ⇒ body 局部已出作用域，`lookup` 只可能命中外层；
//   2. 再显式减去 body 内声明名集合（`DeclaredNameCollector`，含嵌套 for / sync for 的 itemName）。
// ============================================================
namespace {

// `sync for` 体内「裸标识符赋值目标」收集器（只认 `name = ...`；字段/下标写不收集）。
// 两层结构（bug-143 §9.5 残留 ④ 起）：
//   · 本类 = **语句层**桥接（`StmtWalker<V>` 要求 V 对所有**语句**节点都有 `visit`），
//     把每条语句里**表达式位置**的赋值下潜给下方 `NestedAssignInExprCollector`；
//   · 表达式层收集器负责 `ExprWalker<V>`（要求覆盖所有表达式节点）。
//   桥接集合照抄 `AssignTargetCollector`（AstWalk.h:322），两处差异：
//     · 本类**不再**实现 `visit(AssignExpr)` —— 语句位置的赋值也交给表达式层 ⇒ 只有一份判据；
//     · `visit(SyncForStmt)` **下潜**（嵌套 sync for 的外层写实测同样丢，见 p143f）。
// 「**表达式位置**」的裸名赋值收集器（bug-143 §9.5 残留 ④）：
//   `let y = (acc = 1)` / `foo(acc = 1)` / `if (acc = 1) { }` / `return (acc = 1)` …
//   —— 这些 `AssignExpr` 落在表达式里而非语句位置，Stmt-only 的收集器看不见 ⇒ 静默丢写。
//   ⚠️ `ExprWalker<V>` 要求 V 覆盖**所有**表达式节点（concept 约束，见 AstWalk.h / 下方
//      SyncForBareAssignCollector 的取舍注释），故逐节点下潜；语义与语句位置同款：
//      只收集 `Identifier` target，字段/下标写不收集（实测写入真实生效）。
struct NestedAssignInExprCollector {
    std::set<std::string>& out;
    bool collectExpr(const ASTNode& e) { return ExprWalker<NestedAssignInExprCollector>::walk(e, *this); }

    bool visit(const AssignExpr& n, NestedAssignInExprCollector& self) {
        if (auto* id = dynamic_cast<const Identifier*>(n.target.get())) out.insert(id->name);
        if (n.value) self.collectExpr(*n.value);   // 右值里还可能有嵌套赋值
        return false;
    }
    // 函数字面量：其体是**另一作用域**（形参遮蔽、体内 let），与语句侧同款不下潜
    bool visit(const FunExpr&, NestedAssignInExprCollector&) { return false; }
    bool visit(const BinaryExpr& n, NestedAssignInExprCollector& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
    bool visit(const UnaryExpr& n, NestedAssignInExprCollector& self) { if (n.operand) self.collectExpr(*n.operand); return false; }
    bool visit(const CallExpr& n, NestedAssignInExprCollector& self) { if (n.callee) self.collectExpr(*n.callee); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
    bool visit(const MethodCallExpr& n, NestedAssignInExprCollector& self) { if (n.object) self.collectExpr(*n.object); for (auto& a : n.args) if (a) self.collectExpr(*a); return false; }
    bool visit(const MemberAccessExpr& n, NestedAssignInExprCollector& self) { if (n.object) self.collectExpr(*n.object); return false; }
    bool visit(const IndexExpr& n, NestedAssignInExprCollector& self) { if (n.object) self.collectExpr(*n.object); if (n.index) self.collectExpr(*n.index); return false; }
    bool visit(const ErrorPropagationExpr& n, NestedAssignInExprCollector& self) { if (n.expr) self.collectExpr(*n.expr); return false; }
    bool visit(const PipeExpr& n, NestedAssignInExprCollector& self) { if (n.left) self.collectExpr(*n.left); if (n.right) self.collectExpr(*n.right); return false; }
    bool visit(const ConditionalExpr& n, NestedAssignInExprCollector& self) { if (n.cond) self.collectExpr(*n.cond); if (n.thenBranch) self.collectExpr(*n.thenBranch); if (n.elseBranch) self.collectExpr(*n.elseBranch); return false; }
    bool visit(const ListExpr& n, NestedAssignInExprCollector& self) { for (auto& e : n.elements) if (e) self.collectExpr(*e); return false; }
    bool visit(const RecordExpr& n, NestedAssignInExprCollector& self) { for (auto& f : n.fields) if (f.value) self.collectExpr(*f.value); return false; }
    bool visit(const Identifier&, NestedAssignInExprCollector&) { return false; }
    bool visit(const IntLiteral&, NestedAssignInExprCollector&) { return false; }
    bool visit(const FloatLiteral&, NestedAssignInExprCollector&) { return false; }
    bool visit(const StringLiteral&, NestedAssignInExprCollector&) { return false; }
    bool visit(const BoolLiteral&, NestedAssignInExprCollector&) { return false; }
    bool visit(const NoneLiteral&, NestedAssignInExprCollector&) { return false; }
};

struct SyncForBareAssignCollector {
    std::set<std::string>& out;
    bool collectStmt(const Stmt& st) { return StmtWalker<SyncForBareAssignCollector>::walk(st, *this); }
    // 表达式位置统一入口（由各语句的 visit 下潜）
    void collectExprInto(const ASTNode* e) {
        if (!e) return;
        NestedAssignInExprCollector ec{out};
        ec.collectExpr(*e);
    }

    // ⚠️ 这里**不**实现 `visit(AssignExpr)`：语句位置的 `AssignExpr` 也统一由上方
    //    `NestedAssignInExprCollector` 处理（它收集 target 且下潜 value），
    //    留下本重载只会是一份永远走不到的第二判据。
    bool visit(const BlockStmt& n, SyncForBareAssignCollector& self) { for (auto& ss : n.stmts) if (ss) self.collectStmt(*ss); return false; }
    bool visit(const IfStmt& n, SyncForBareAssignCollector& self) {
        self.collectExprInto(n.condition.get());
        if (n.thenBranch) self.collectStmt(*n.thenBranch);
        for (const auto& [condition, body] : n.elseIfs) { self.collectExprInto(condition.get()); if (body) self.collectStmt(*body); }
        if (n.elseBranch) self.collectStmt(*n.elseBranch);
        return false;
    }
    bool visit(const WhileStmt& n, SyncForBareAssignCollector& self) { self.collectExprInto(n.condition.get()); if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const ForStmt& n, SyncForBareAssignCollector& self) { self.collectExprInto(n.iterable.get()); if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const LoopStmt& n, SyncForBareAssignCollector& self) { if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const TryCatchStmt& n, SyncForBareAssignCollector& self) { if (n.tryBody) self.collectStmt(*n.tryBody); if (n.catchBody) self.collectStmt(*n.catchBody); return false; }
    bool visit(const SyncStmt& n, SyncForBareAssignCollector& self) { if (n.body) self.collectStmt(*n.body); return false; }
    bool visit(const SpawnStmt& n, SyncForBareAssignCollector& self) { if (n.callExpr) return false; for (auto& sb : n.body) if (sb) self.collectStmt(*sb); return false; }
    bool visit(const MatchStmt& n, SyncForBareAssignCollector& self) {
        self.collectExprInto(n.expr.get());
        for (const auto& [pattern, body] : n.cases) if (body) {
            if (auto* cb = dynamic_cast<const BlockStmt*>(body.get())) self.collectStmt(*cb);
            else self.collectExprInto(body.get());
        }
        return false;
    }
    // ④ 核心：语句位置**整棵表达式**下潜（此前只看顶层是否恰为 AssignExpr ⇒ `foo(acc = 1)` 漏）
    bool visit(const ExprStmt& n, SyncForBareAssignCollector& self) { self.collectExprInto(n.expr.get()); return false; }
    bool visit(const ReturnStmt& n, SyncForBareAssignCollector& self) { self.collectExprInto(n.expr.get()); return false; }
    bool visit(const ThrowStmt& n, SyncForBareAssignCollector& self) { self.collectExprInto(n.expr.get()); return false; }
    // ④ 点名形态：`let y = (acc = 1)` / `const y = (acc = 1)`
    bool visit(const LetDecl& n, SyncForBareAssignCollector& self) { self.collectExprInto(n.initializer.get()); return false; }
    bool visit(const ConstDecl& n, SyncForBareAssignCollector& self) { self.collectExprInto(n.initializer.get()); return false; }
    bool visit(const BreakStmt&, SyncForBareAssignCollector&) { return false; }
    bool visit(const ContinueStmt&, SyncForBareAssignCollector&) { return false; }
    // 嵌套 sync for：**下潜**（AssignTargetCollector 此处 return false，用途不同故不同款）
    bool visit(const SyncForStmt& n, SyncForBareAssignCollector& self) { if (n.body) for (auto& x : n.body->stmts) if (x) self.collectStmt(*x); return false; }
};

// 「体内写入可真实传播」的判据（**保守白名单**：宁漏勿误）。
//   · Prim（Int / Float / Bool）与 enum —— 无 GC 语义，`auto&` 直接绑定外层变量。
//   · **String 与其余堆类型不在白名单**（bug-143 §9.5 残留 ③ 的结论）：
//     它们走 G4 帧槽（`FrameSlot<GcString*> s(_rf, s_raw)`），而 `FrameSlot` 是**值持有型**
//     （runtime/gc/frame_slot.h:68 `FrameSlot(frame, T value) : value_(value)`，登记 `&value_`
//     **不是**目标地址）⇒ 即便形参改 `auto&` 绑到外层槽内值，体内仍会按原名再建一份帧槽副本
//     ⇒ 写入照样丢。要真引用必须让体内变量名渲染成裸引用（不建帧槽），那等于另起一套
//     G4 根渲染契约（涉及根集可见性论证），超出本批 ⇒ 改为**明确诊断**，绝不留静默丢写。
bool isSyncForOuterValueType(const SemType& t) {
    if (auto* p = dynamic_cast<const PrimSemType*>(&t))
        return p->kind != PrimSemType::String;   // string = GcString* 指针 ⇒ 不走引用捕获
    return dynamic_cast<const EnumSemType*>(&t) != nullptr;
}

} // namespace

void SemAnalyzer::checkSyncForOuterValueWrite(const SyncForStmt& stmt) {
    if (!stmt.body) return;

    std::set<std::string> innerDecls;
    {
        DeclaredNameCollector dnc{innerDecls};
        for (auto& x : stmt.body->stmts) if (x) dnc.collectStmt(*x);
    }

    std::set<std::string> bare;
    {
        SyncForBareAssignCollector bac{bare};
        for (auto& x : stmt.body->stmts) if (x) bac.collectStmt(*x);
    }

    for (const auto& nm : bare) {
        if (nm == stmt.itemName) continue;      // 循环变量本身
        if (innerDecls.count(nm)) continue;     // body 内声明（含嵌套 for / sync for 的 itemName）
        Symbol* sym = symtab_.lookup(nm);
        if (!sym || sym->kind != SymKind::Variable || !sym->type) continue;
        if (stmt.isThread) {
            // bug-143 §9.5 残留 ①（`sync thread for`，真线程）：体内写外层变量**不会传播**。
            //   线程 lambda 按值捕获（`_stx.submit([var, _sp_cap_x]() mutable {...})`），
            //   而引用捕获的障碍与 ③ 同源：`FrameSlot` 是值持有型（frame_slot.h:68），
            //   G4 模式下体内按名字用 `.get()` ⇒ 要真引用必须另起一套变量名渲染契约。
            //   ⚠️ 本函数此前对 isThread **直接 return** ⇒ 静默丢写（比 bug-143 修复前更糟，
            //      那时至少有明确诊断）。本批底线：绝不静默 ⇒ 明确诊断。
            error(stmt, "assignment to '" + nm + "' inside 'sync thread for' does not propagate: "
                        "thread bodies capture outer variables by value; "
                        "use a record field (obj.field = ...) or a sync.Mutex-protected container instead");
            continue;
        }
        if (!isSyncForOuterValueType(*sym->type)) {
            // 非白名单类型（string / record / list / optional / 函数 / 视图…）：循环体按值捕获
            // 它，体内裸写只改副本 ⇒ **必然丢写**。不再静默（bug-143 §9.5 残留 ③）。
            // 为什么不改成引用捕获：见 `isSyncForOuterValueType` 上方注释（FrameSlot 值持有）。
            error(stmt, "assignment to '" + nm + "' inside 'sync for' cannot propagate: '"
                        + nm + "' is captured by value (reference type); "
                          "assign to a record field (obj.field = ...) or to a local variable instead");
            continue;
        }
        // Scheme B 批 2：**不再拒绝** —— 登记给 CodeGen 用引用形参传递
        //（`auto& nm` + 实参直接 `nm`），写真实传播。去重（同一变量多次写只登记一次）。
        if (std::ranges::find(stmt.refCaptureVars, nm) == stmt.refCaptureVars.end())
            stmt.refCaptureVars.push_back(nm);
    }
}

} // namespace Aura

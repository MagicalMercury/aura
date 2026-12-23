// ============================================================
// test_sema_concurrency.cpp — Sema 并发语义单元测试
//
// 覆盖：spawn 位置（E018）、sync thread 嵌套、spawn 参数只读、
//       return/break/continue 跨出 sync/spawn/lock 块、lock 规则
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include <algorithm>   // Scheme B 批 2：refCaptureVars 查找（std::ranges::find）

using namespace aura_test;

// ============================================================
// spawn 位置（E018）
// ============================================================
TEST(SemaConcurrency, SpawnOutsideSync) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { spawn (io: Io) { io.println(\"x\") } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorCode(diag, Aura::DiagCode::E018_SpawnOutsideSync));
}

TEST(SemaConcurrency, SpawnInsideSync) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { sync { spawn (io: Io) { io.println(\"x\") } } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaConcurrency, SpawnCallForm) {
    // spawn func(args) 调用形态
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun worker(io: Io, n: int) { }"
        " fun main(io: Io) { sync { spawn worker(io, 1) } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaConcurrency, SpawnCallFormOutsideSync) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun worker(io: Io, n: int) { }"
        " fun main(io: Io) { spawn worker(io, 1) }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorCode(diag, Aura::DiagCode::E018_SpawnOutsideSync));
}

TEST(SemaConcurrency, SpawnParamReadonly) {
    // spawn 显式参数只读（E015）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { sync { spawn (x: int) { x = 5 } } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorCode(diag, Aura::DiagCode::E015_ConstReassign));
}

// ============================================================
// sync thread 嵌套
// ============================================================
TEST(SemaConcurrency, NestedSyncThread) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { sync thread { sync thread { } } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "nested sync thread not allowed"));
}

TEST(SemaConcurrency, SyncThreadInSync) {
    // sync 内嵌 sync thread 合法
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { sync { sync thread { } } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaConcurrency, SyncInSyncThread) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { sync thread { sync { } } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// return / break / continue 跨出同步块
// ============================================================
TEST(SemaConcurrency, ReturnOutOfSync) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun f() -> int { sync { return 1 } }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot return out of sync block"));
}

TEST(SemaConcurrency, ReturnOutOfSpawn) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { sync { spawn (io: Io) { return } } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot return out of spawn block"));
}

TEST(SemaConcurrency, BreakOutOfSync) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { sync { break } }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot break out of sync block"));
}

TEST(SemaConcurrency, ContinueOutOfSync) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { sync { continue } }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot continue out of sync block"));
}

TEST(SemaConcurrency, BreakOutOfSyncFor) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let a = [1, 2, 3]; sync for x in a { break } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot break out of sync for block"));
}

// ============================================================
// bug-143 → Scheme B 批 2（2026-12-12）：`sync for` 体内写「外层**值类型**」变量
//
// 历史：循环体被编译成 `addTask([](auto x, auto acc){...}(x, acc))` —— 外层自由变量
//   按 **值** 形参传入 ⇒ 体内写入改的是副本、不回传（当时实测 acc=0 而非 36，静默错值）
//   ⇒ bug-143 用编译期 error **拒绝**（方案甲 = 止血）。
// 现在（Scheme B 批 2）：生成层修复落地 —— Sema **不再报错**，改为把变量名登记到
//   `SyncForStmt::refCaptureVars`，CodeGen 对它改用**引用形参**（`auto& acc` + 实参 `acc`）
//   ⇒ 写真实传播。本用例锁「Sema 侧不再拒绝 + 登记面正确」，产物面由
//   `test_codegen_concurrency_gc.cpp` 的同名 CodeGen 用例锁。
// ============================================================
TEST(SemaConcurrency, SyncForAllowsOuterValueWrite) {
    Aura::DiagnosticEngine diag;
    auto prog = analyzeSource(
        "fun main(io: Io) { let a = [1, 2, 3]; let acc = 0;"
        " sync for x in a { acc = acc + x } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    ASSERT_TRUE(prog != nullptr);
    // 登记面：值类型外层写必须被记进 refCaptureVars（CodeGen 据此选引用形参）
    const Aura::SyncForStmt* sf = nullptr;
    for (auto& d : prog->decls) {
        auto* fd = dynamic_cast<const Aura::FunDecl*>(d.get());
        if (!fd || !fd->body) continue;
        for (auto& s : fd->body->stmts) {
            if (auto* y = dynamic_cast<const Aura::SyncForStmt*>(s.get())) { sf = y; break; }
        }
    }
    ASSERT_TRUE(sf != nullptr);
    EXPECT_TRUE(std::ranges::find(sf->refCaptureVars, std::string("acc"))
                != sf->refCaptureVars.end());
}

// 反例放行：record 字段写经指针改同一堆对象 ⇒ 写入**真实生效**（实测 box=10），必须放行。
TEST(SemaConcurrency, SyncForAllowsOuterRecordFieldWrite) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Box = { v: int }"
        " fun main(io: Io) { let a = [1, 2, 3]; let box: Box = { v = 0 };"
        " sync for x in a { box.v = box.v + x } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// 反例放行：只读外层 GC 指针变量（string）⇒ 无写入、无诊断。
TEST(SemaConcurrency, SyncForAllowsOuterGcPointerRead) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let a = [1, 2, 3]; let s = \"hi\";"
        " sync for x in a { io.println(s + str(x)) } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-143 §9.5 残留 ④（2026-12-12）：**表达式位置**的裸名赋值也要登记
//   修复前：收集器只判 `ExprStmt` 的顶层表达式是否恰为 `AssignExpr` ⇒
//   `let y = (acc = ...)` / `foo(acc = ...)` 这类表达式位置的赋值被漏掉 ⇒ 静默丢写
//   （探针实测 acc=0，期望 6）。修后由表达式层收集器统一下潜登记。
// ============================================================
TEST(SemaConcurrency, SyncForExprPositionOuterValueWriteIsRegistered) {
    Aura::DiagnosticEngine diag;
    auto prog = analyzeSource(
        "fun main(io: Io) { let a = [1, 2, 3]; let acc = 0;"
        " sync for x in a { let y = (acc = acc + x) } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    ASSERT_TRUE(prog != nullptr);
    const Aura::SyncForStmt* sf = nullptr;
    for (auto& d : prog->decls) {
        auto* fd = dynamic_cast<const Aura::FunDecl*>(d.get());
        if (!fd || !fd->body) continue;
        for (auto& s : fd->body->stmts) {
            if (auto* y = dynamic_cast<const Aura::SyncForStmt*>(s.get())) { sf = y; break; }
        }
    }
    ASSERT_TRUE(sf != nullptr);
    EXPECT_TRUE(std::ranges::find(sf->refCaptureVars, std::string("acc"))
                != sf->refCaptureVars.end());
}

// ============================================================
// bug-143 §9.5 残留 ③（2026-12-12）：`sync for` 体内**重新绑定** GC 指针变量 ⇒ 明确诊断
//   修复前：string 不在「值类型白名单」⇒ 收集器 continue ⇒ **静默丢写**（实测 s=init）。
//   为什么不做引用捕获（已实测）：`FrameSlot` 是值持有型（runtime/gc/frame_slot.h:68
//   `FrameSlot(frame, T value) : value_(value)`，登记 `&value_`），体内按原名再建一份
//   帧槽副本 ⇒ 引用形参也传不出去；要真引用必须另起一套 G4 变量名渲染契约 ⇒ 超出本批。
//   ⇒ 底线是「绝不静默」，改为明确诊断。
// ============================================================
TEST(SemaConcurrency, SyncForStringRebindReportsDiagnostic) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let a = [1, 2, 3]; let s = \"hi\";"
        " sync for x in a { s = \"x\" } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot propagate"));
}

// ============================================================
// bug-143 §9.5 残留 ①（2026-12-12）：`sync thread for` 体内写外层变量 ⇒ 明确诊断
//   修复前：Sema 对 `stmt.isThread` **直接 return**（不报错、不登记）⇒ 体内写**静默丢失**
//   ——比 bug-143 修复前更糟（那时至少有明确诊断）。本批底线：绝不静默。
//   为什么不做引用捕获：与 ③ 同源（FrameSlot 值持有 + 线程 lambda 按值捕获）。
// ============================================================
TEST(SemaConcurrency, SyncThreadForOuterWriteReportsDiagnostic) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let a = [1, 2, 3]; let acc = 0;"
        " sync thread for x in a { acc = acc + x } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "sync thread for"));
}

// ============================================================
// lock 规则
// ============================================================
TEST(SemaConcurrency, LockNotMutex) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { let m = 5; lock (m) { } }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "lock requires sync.Mutex"));
}

TEST(SemaConcurrency, LockValid) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let m = sync.Mutex(); lock (m) { io.println(\"x\") } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaConcurrency, DuplicateLock) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let m = sync.Mutex(); lock (m, m) { } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "duplicate lock in multi-lock statement"));
}

TEST(SemaConcurrency, ReturnOutOfLock) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f() -> int { let m = sync.Mutex(); lock (m) { return 1 } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot return out of lock block"));
}

TEST(SemaConcurrency, BreakOutOfLock) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let m = sync.Mutex(); while true { lock (m) { break } } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot break out of lock block"));
}

TEST(SemaConcurrency, SpawnInsideLock) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let m = sync.Mutex();"
        " sync { lock (m) { spawn (io: Io) { io.println(\"x\") } } } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot spawn inside lock block"));
}

// ============================================================
// 通道
// ============================================================
TEST(SemaConcurrency, ChannelUsage) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch: channel<int> = channel(10); ch.send(1) }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaConcurrency, ChannelReceive) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch: channel<int> = channel(10); let v: Optional<int> = ch.receive() }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

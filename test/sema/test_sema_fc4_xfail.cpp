// ============================================================
// test/sema/test_sema_fc4_xfail.cpp — FC4-0 回归网：Sema 类缺陷代表探针（xfail）
//
// 来源：scripts/fc4_repro/（源码内嵌、自包含；计划 plan/fc4_fix_plan.md §3.1）。
//   N-07 bool/int 跨类型比较未拒绝（07_bool_int_compare/x_op_bool_int.aura）
//   N-19 超 int32 整数字面量未拒绝（19_int_literal_wrap/i1.aura）
//   N-18 sync.Channel<T>(cap) 值形态构造缺提示（18_sync_channel_ctor/sync_channel_ctor.aura）
// 当前缺陷下断言预期失败 → 计 xfailed；对应批次修复后断言通过会计 xpassed 并报失败，
// 届时把 TEST_XFAIL 改成 TEST（转正）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

using namespace aura_test;

// ============================================================
// N-07（G4）：bool 与 int 的比较被静默放行（算术运算会被拒）
//   修后：Sema 拒绝 bool 与 int 跨类型比较（含链式/反向），诊断含 type mismatch / cannot compare 类判据。
// ============================================================
TEST(SemaFc4Xfail, Xfail_N07_BoolIntCompareRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {\n"
        "    io.println(\"b_eq_i=\" + str(true == 1))\n"
        "    io.println(\"b_lt_i=\" + str(true < 3))\n"
        "    io.println(\"chain=\" + str(1 < 2 < 3))\n"
        "    io.println(\"zero_lt_true=\" + str(0 < true))\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "type mismatch") ||
                hasErrorContaining(diag, "cannot compare"));
}

// ============================================================
// N-19（G4）：超 int32 整数字面量被静默截断（当前运行输出 a=-2147483648 b=0 c=-1）
//   修后：Sema 拒绝超 int32 字面量（诊断含 overflow / out of range）。
// ============================================================
TEST(SemaFc4Xfail, Xfail_N19_IntLiteralOverflowRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {\n"
        "    let a = 2147483648\n"
        "    let b = 4294967296\n"
        "    let c = 9223372036854775807\n"
        "    io.println(\"a=\" + str(a) + \" b=\" + str(b) + \" c=\" + str(c))\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "overflow") ||
                hasErrorContaining(diag, "out of range"));
}

// ============================================================
// N-18（G7/诊断）：`let ch = sync.Channel<int>(4)` 值形态构造当前报
//   「builtin function 'sync.Channel' is overloaded; its value form is not supported — call it directly」；
//   修后特判该写法并提示 `let ch: sync.Channel<int> = sync.Channel(cap)`（只改诊断，语义不变）。
// FC4-7a（2026-12-23）：inferMemberAccess 对 sync.Channel 特判诊断后转正（断言不改）。
// ============================================================
TEST(SemaFc4Xfail, Xfail_N18_SyncChannelCtorHint) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {\n"
        "    let ch = sync.Channel<int>(4)\n"
        "    io.println(\"ok\")\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "let ch: sync.Channel<int> = sync.Channel("));
}

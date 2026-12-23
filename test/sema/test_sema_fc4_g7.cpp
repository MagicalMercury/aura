// ============================================================
// test/sema/test_sema_fc4_g7.cpp — FC4-7b（N-16 / N-36）Sema 轻量测试
//
// 覆盖：
//   · N-16：int(float) / float(int) 数值转换重载被 Sema 放行（且为非 throws）；
//           旧 string 解析形态（int("42") / float("3.5")）不回归；非法实参仍拒绝。
//   · N-36：类型前向引用（f1 B→A、f2 A↔B 互引）Sema 通过；泛型 record 自引用仍正常；
//           真正的 undefined type 仍干净报错；被前向引用类型的字段访问可解析。
// 说明：N-16 的数值截断/转 double 运行行为与 N-36 的产物 C++ 编译由
//   test/codegen/test_codegen_fc4_g7.cpp 的一个共享 compile+run 用例覆盖。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

using namespace aura_test;

// ============================================================
// N-16：int(float) / float(int)
// ============================================================
TEST(SemaFc4G7, N16_NumericConversionsAccepted) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun conv(f: float) -> int { return int(f) }\n"
        "fun widen(i: int) -> float { return float(i) }\n"
        "fun main(io: Io) throws {\n"
        "    let f = 3.7\n"
        "    let a = int(f)\n"
        "    let b = float(7)\n"
        "    let c = int(\"42\")!\n"
        "    let d = float(\"3.5\")!\n"
        "    io.println(str(conv(f)) + str(widen(a)) + str(b) + str(c) + str(d))\n"
        "}\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFc4G7, N16_InvalidConversionsStillRejected) {
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) { let x = int(true); io.println(str(x)) }\n",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_TRUE(hasErrorContaining(diag, "'int' expects a 'string'"));
    }
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) { let x = float(true); io.println(str(x)) }\n",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_TRUE(hasErrorContaining(diag, "'float' expects a 'string'"));
    }
}

// ============================================================
// N-36：类型前向引用（两遍类型收集）
// ============================================================
TEST(SemaFc4G7, N36_ForwardRecordRefAccepted) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type B = { a: A }\n"
        "type A = { v: int }\n"
        "fun main(io: Io) { io.println(\"ok\") }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFc4G7, N36_MutualRecordRefAccepted) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type A = { b: B }\n"
        "type B = { a: A }\n"
        "fun main(io: Io) { io.println(\"ok\") }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFc4G7, N36_ForwardFieldAccessAndGenericSelfRefAccepted) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type B = { a: A }\n"
        "type A = { v: int }\n"
        "type Tree<T> = { value: T, children: [Tree<T>] }\n"
        "type BWrap = { boxed: BoxOf<int> }\n"
        "type BoxOf<T> = { val: T }\n"
        "fun makeA() -> A { return A { v = 3 } }\n"
        "fun main(io: Io) {\n"
        "    let b: B = { a = A { v = 7 } }\n"
        "    let t: Tree<int> = { value = 1, children = [] }\n"
        "    let w: BWrap = { boxed = BoxOf<int> { val = 9 } }\n"
        "    io.println(str(b.a.v) + str(makeA().v) + str(t.value) + str(w.boxed.val))\n"
        "}\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFc4G7, N36_UndefinedTypeStillRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type B = { a: NoSuch }\n"
        "fun main(io: Io) { io.println(\"ok\") }\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "undefined type 'NoSuch'"));
}

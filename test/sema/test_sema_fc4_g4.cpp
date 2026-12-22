// ============================================================
// test/sema/test_sema_fc4_g4.cpp — FC4-3（G4 比较矩阵 + N-31 + N-19）Sema 永久单测
//
// 覆盖：
//   · N-07：bool/int/string 跨类比较拒绝（含链式 1<2<3、bool/string 有序比较拒绝）；
//   · N-11：Optional/union 与具体值比较拒绝（提示 is_none()/unwrap()/match）；
//     a == none() 仍允许；同类型 Optional/union 的 ==/!= 仍允许；
//   · N-31：无 where 的泛型 a == b 拒绝（诊断含 Comparable）；带 Comparable 约束允许；
//   · N-19：超 int32 字面量拒绝（含 hex）；-2147483648 / 2147483647 / -2147483647-1 允许。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace aura_test;

namespace {

bool hasAnyErrorContaining(const Aura::DiagnosticEngine& diag,
                           const std::string& a, const std::string& b = {}) {
    return hasErrorContaining(diag, a) || (!b.empty() && hasErrorContaining(diag, b));
}

// 每个比较用例单独编译，避免前一个错误级联掩盖后一个（期望：hasErrors 且有 type mismatch/cannot compare）
bool compareRejected(const std::string& src, const std::string& needleA,
                     const std::string& needleB = "cannot compare") {
    Aura::DiagnosticEngine diag;
    analyzeSource(src, diag);
    return diag.hasErrors() && hasAnyErrorContaining(diag, needleA, needleB);
}

} // namespace

// ============================================================
// N-07：跨类比较矩阵拒绝 + 合法数值比较不回归
// ============================================================
TEST(SemaFc4G4, CrossCategoryCompareRejected) {
    // bool 与 int（== / < / 反向 / 链式）
    EXPECT_TRUE(compareRejected(
        "fun main(io: Io) { io.println(str(true == 1)) }\n", "type mismatch"));
    EXPECT_TRUE(compareRejected(
        "fun main(io: Io) { io.println(str(true < 3)) }\n", "type mismatch"));
    EXPECT_TRUE(compareRejected(
        "fun main(io: Io) { io.println(str(1 < 2 < 3)) }\n", "type mismatch"));
    EXPECT_TRUE(compareRejected(
        "fun main(io: Io) { io.println(str(0 < true)) }\n", "type mismatch"));
    // int 与 string / bool 与 string
    EXPECT_TRUE(compareRejected(
        "fun f() -> bool { return 1 == \"a\" }\n", "type mismatch"));
    EXPECT_TRUE(compareRejected(
        "fun f() -> bool { return \"a\" < 1 }\n", "type mismatch"));
    EXPECT_TRUE(compareRejected(
        "fun f() -> bool { return \"a\" == true }\n", "type mismatch"));
    EXPECT_TRUE(compareRejected(
        "fun f() -> bool { return false == 0 }\n", "type mismatch"));
    // bool 有序比较（仅允许 ==/!=）与 string 有序比较（仅允许 ==/!=）拒绝
    EXPECT_TRUE(compareRejected(
        "fun f(a: bool, b: bool) -> bool { return a < b }\n", "bool supports only"));
    EXPECT_TRUE(compareRejected(
        "fun f(a: string, b: string) -> bool { return a <= b }\n", "string supports only"));

    // 正控：数值互比六种、bool ==/!=、string ==/!= 均不报错
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {\n"
            "    let a = 1; let b = 2; let x = 1.5\n"
            "    if a < b and a <= b and a > b and a >= b and a == b and a != b {}\n"
            "    if x < 2 and 2 <= x and x > 1 and 1 >= x and x == 1.5 and x != 1.5 {}\n"
            "    let p = true; let q = false\n"
            "    if p == q or p != q {}\n"
            "    let s = \"ab\"; let t = \"cd\"\n"
            "    if s == t or s != t {}\n"
            "}\n",
            diag);
        EXPECT_FALSE(diag.hasErrors());
    }
}

// ============================================================
// N-11：Optional / union 与具体值比较拒绝；none()/同类型身份比较保留
// ============================================================
TEST(SemaFc4G4, OptionalAndUnionVsValueRejected) {
    // union 与具体值（probe 11 m2）
    EXPECT_TRUE(compareRejected(
        "fun main(io: Io) {\n"
        "    let u: int | string = 1\n"
        "    io.println(str(u != 2))\n"
        "}\n",
        "use match"));
    // Optional 与具体值（probe 11 o1）——诊断带 is_none()/unwrap()/match 提示
    EXPECT_TRUE(compareRejected(
        "fun main(io: Io) {\n"
        "    let a: Optional<int> = some(5)\n"
        "    io.println(\"opt_vs_int=\" + str(a == 5))\n"
        "}\n",
        "is_none()"));
    // 其他具体值 / 反向
    EXPECT_TRUE(compareRejected(
        "fun f(a: Optional<int>) -> bool { return 5 == a }\n", "Optional"));
    EXPECT_TRUE(compareRejected(
        "fun f(u: int | string) -> bool { return 2 == u }\n", "use match"));
    // 有序比较拒绝
    EXPECT_TRUE(compareRejected(
        "fun f(a: Optional<int>, b: Optional<int>) -> bool { return a < b }\n",
        "Optional supports only"));
    EXPECT_TRUE(compareRejected(
        "fun f(u: int | string, v: int | string) -> bool { return u < v }\n",
        "union supports only"));

    // 正控：a == none() / 同类型 Optional / 同类型 union 的 ==/!= 仍允许
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {\n"
            "    let a: Optional<int> = some(5)\n"
            "    let b: Optional<int> = some(5)\n"
            "    if a == none() or a != none() {}\n"
            "    if none() == a {}\n"
            "    if a == b or a != b {}\n"
            "    let u: int | string = 1\n"
            "    let v: int | string = 2\n"
            "    if u == v or u != v {}\n"
            "}\n",
            diag);
        EXPECT_FALSE(diag.hasErrors());
    }
}

// ============================================================
// N-31：泛型 T 的比较约束（无 Comparable 报错；有约束允许六种）
// ============================================================
TEST(SemaFc4G4, GenericComparableConstraintRequired) {
    // probe 31 g2：无 where 的 a == b → 诊断提示 Comparable
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "type V = { v: int }\n"
            "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.v - o.v }\n"
            "fun eq<T>(a: T, b: T) -> bool { return a == b }\n"
            "fun main(io: Io) { let p = V { v = 1 }; let q = V { v = 1 }; io.println(str(eq(p, q))) }\n",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_TRUE(hasErrorContaining(diag, "Comparable"));
    }
    // 无 where 的 < 同样拒绝
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun lt<T>(a: T, b: T) -> bool { return a < b }\n"
            "fun main(io: Io) { io.println(str(lt(1, 2))) }\n",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_TRUE(hasErrorContaining(diag, "Comparable"));
    }
    // 泛型 T 与具体值混比拒绝
    EXPECT_TRUE(compareRejected(
        "fun eq<T>(a: T) -> bool where { T impl Comparable<T> } { return a == 1 }\n"
        "fun main(io: Io) { io.println(str(eq(1))) }\n",
        "type mismatch"));
    // 正控：g1 + 六种比较（where Comparable）
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "type V = { v: int }\n"
            "fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.v - o.v }\n"
            "fun eq<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a == b }\n"
            "fun ne<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a != b }\n"
            "fun lt<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a < b }\n"
            "fun le<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a <= b }\n"
            "fun gt<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a > b }\n"
            "fun ge<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a >= b }\n"
            "fun main(io: Io) {\n"
            "    let p = V { v = 1 }; let q = V { v = 1 }\n"
            "    io.println(str(eq(p, q) and lt(p, q) and le(p, q) and gt(p, q) and ge(p, q) and ne(p, q)))\n"
            "}\n",
            diag);
        EXPECT_FALSE(diag.hasErrors());
    }
}

// ============================================================
// N-19：整数字面量 int32 范围（i1 拒绝；INT32_MIN/MAX 正控；hex 同口径）
// ============================================================
TEST(SemaFc4G4, IntLiteralInt32Range) {
    // probe 19 i1：三个超范围字面量全部报错（overflow/out of range）
    {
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
        EXPECT_TRUE(hasErrorContaining(diag, "overflow") || hasErrorContaining(diag, "out of range"));
    }
    // hex/bin 同口径：0x80000000（=2147483648）拒绝；0x7fffffff 允许
    EXPECT_TRUE(compareRejected(
        "fun main(io: Io) { let a = 0x80000000; io.println(str(a)) }\n",
        "out of range", "overflow"));
    // 正控：2147483647 / -2147483648（一元负号特判）/ -2147483647 - 1 / 0x7fffffff 均合法
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {\n"
            "    let a = 2147483647\n"
            "    let b = -2147483648\n"
            "    let c = -2147483647 - 1\n"
            "    let d = 0x7fffffff\n"
            "    let e = -0x80000000\n"
            "    io.println(str(a) + str(b) + str(c) + str(d) + str(e))\n"
            "}\n",
            diag);
        EXPECT_FALSE(diag.hasErrors());
    }
}

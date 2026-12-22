// ============================================================
// test/sema/test_sema_fc4_g6.cpp — FC4-6 Sema 回归（N-14 / N-13 / N-29）
//
// 覆盖：
//   · N-14：泛型 enum 绑定（`enum type Opt<T>`）只报 README §3.2 承诺的专属文案，
//           不级联 `undefined type 'T'`（errorCount == 1）；合法 enum 形态 1/2 不回归。
//   · N-13：`str(Optional<enum>.unwrap())` Sema 放行（unwrap 结果还原为 enum 类型）。
//   · N-29：match 泛型类型模式（`Optional<int> p`）解析/接受；泛型实参不匹配拒绝；
//           缺 None 穷尽报错；非泛型元素模式不回归。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace aura_test;

// ============================================================
// N-14：泛型 enum 专属文案（不级联 undefined type）
// ============================================================
TEST(SemaFc4G6, GenericEnumBindingDedicatedDiagnostic) {
    Aura::DiagnosticEngine diag;
    analyzeSource("enum type Opt<T> = { Some, Nothing }\n"
                  "fun main(io: Io) { io.println(\"x\") }\n",
                  diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(
        diag, "generic enum type binding (spectrum 3) is not supported in v1"));
    EXPECT_FALSE(hasErrorContaining(diag, "undefined type 'T'"));
    EXPECT_EQ(diag.errorCount(), 1);
}

TEST(SemaFc4G6, ConcreteEnumBindingsStillValid) {
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "enum type Color = { Red, Green }\n"
            "fun main(io: Io) { let c = Color.Red; io.println(str(c)) }\n",
            diag);
        EXPECT_FALSE(diag.hasErrors());
    }
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "enum type Code<string> = { ok = \"OK\", bad = \"BAD\" }\n"
            "fun main(io: Io) { let c = Code.ok; io.println(str(c)) }\n",
            diag);
        EXPECT_FALSE(diag.hasErrors());
    }
}

// ============================================================
// N-13：str(Optional<enum>.unwrap()) 的 Sema 放行
// ============================================================
TEST(SemaFc4G6, StrOptionalEnumUnwrapAccepted) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "enum type Color = { Red, Green }\n"
        "fun main(io: Io) {\n"
        "    let a: Optional<Color> = some(Color.Red)\n"
        "    io.println(str(a.unwrap()))\n"
        "    let b: Optional<Color> = none()\n"
        "    io.println(\"none=\" + str(b.is_none()))\n"
        "}\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// N-29：match 泛型类型模式
// ============================================================
TEST(SemaFc4G6, MatchGenericOptionalPatternAccepted) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f(v: Optional<Optional<int>>) -> string {\n"
        "    match v {\n"
        "        Optional<int> inner => { return \"inner:\" + str(inner.is_none()) }\n"
        "        None => { return \"outer_none\" }\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) { io.println(f(some(some(3)))) }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFc4G6, MatchGenericOptionalMismatchRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f(v: Optional<Optional<int>>) -> string {\n"
        "    match v {\n"
        "        Optional<string> inner => { return \"inner\" }\n"
        "        None => { return \"outer_none\" }\n"
        "    }\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "does not match"));
}

TEST(SemaFc4G6, MatchGenericOptionalElementMismatchRejected) {
    // Optional<int> 的元素是 int：`Optional<int> p` 与元素类型不匹配（不是 some 载荷类型）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f(v: Optional<int>) -> string {\n"
        "    match v {\n"
        "        Optional<int> inner => { return \"inner\" }\n"
        "        None => { return \"none\" }\n"
        "    }\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "does not match"));
}

TEST(SemaFc4G6, MatchGenericOptionalMissingNoneRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f(v: Optional<Optional<int>>) -> string {\n"
        "    match v {\n"
        "        Optional<int> inner => { return \"inner\" }\n"
        "    }\n"
        "}\n",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "not exhaustive"));
}

TEST(SemaFc4G6, MatchScalarElementPatternStillAccepted) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f(v: Optional<int>) -> string {\n"
        "    match v {\n"
        "        int x => { return \"v:\" + str(x) }\n"
        "        None => { return \"none\" }\n"
        "    }\n"
        "}\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

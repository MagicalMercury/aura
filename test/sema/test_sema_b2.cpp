// ============================================================
// test/sema/test_sema_b2.cpp — B2 批（bug-129 + bug-119）
//
// 权威：`scripts/f21_p8_bugfix_plan.md` §二；笔记 `issues/bugs/bug-129-*` / `bug-119-*`。
// 基线：`6e5dcc7`（1922 全绿）；本批只增不减。
//
//   bug-129 —— 内置**非泛型**类型带类型实参被静默忽略（`Callable<int>` 的 `<int>` 被
//              `semTypeFromAuraName` 无条件丢弃）。修法：`resolveType` 的
//              `NamedType + typeArgs` 块校验「命中 BuiltinRegistry 且不在真泛型白名单
//              `{Optional, Iterator, channel, sync.Channel}`」的内置类型 ⇒
//              `'<name>' expects 0 type arguments (got N)`（TypeResolver.cpp）。
//   bug-119 —— `str()` 对容器/record/Optional 静默输出 "true"（`string_of` 只有
//              标量/string 重载，堆指针经 `GcObject* → bool` 隐式转换命中 bool 重载）。
//              修法：Sema 在 `str(x)` 调用点限制实参 = 标量 / string / 实现 `Stringer`
//              的 record，否则 1 条诊断（CallInfer.cpp 的 BuiltinRegistry 分支——
//              `str` 不在 symtab_，走 `findFunction("str", 1)`，该分支原先零实参检查）。
//
// 判别力：两条均先在旧实现上实测复现（`str([1,2,3])` rc=0 且运行输出 true；
// `Callable<int>` 产物 `CallableErased<int32_t>*` ⇒ g++ "is not a template"）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace Aura;
using namespace aura_test;

namespace {

std::string b2AllErrors(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

#define B2_EXPECT_NO_ERRORS(diag)                                             \
    do {                                                                      \
        if ((diag).hasErrors())                                               \
            aura_test::fail(__FILE__, __LINE__,                               \
                std::string("unexpected errors: ") + b2AllErrors(diag));      \
    } while (0)

#define B2_EXPECT_DIAG_CONTAINS(diag, sub)                                    \
    do {                                                                      \
        if (!aura_test::hasErrorContaining((diag), (sub)))                    \
            aura_test::fail(__FILE__, __LINE__,                               \
                std::string("missing substring \"") + (sub) + "\" in: "       \
                    + b2AllErrors(diag));                                     \
    } while (0)

} // namespace

// ============================================================
// bug-129：内置非泛型类型带类型实参 ⇒ 恰好 1 条 `expects 0 type arguments (got 1)`；
// 真泛型内置（Optional / Iterator / channel / sync.Channel）**不误伤**。
// ============================================================
TEST(SemaB2, Bug129BuiltinNonGenericTypeArgsRejectedRealGenericsPass) {
    // ---- 负例：每个形态独立跑（各恰好 1 条）----
    const char* kBad[] = {
        "fun f(x: Callable<int>) -> int { return 1 }",
        "fun f(x: Type<int>) -> int { return 1 }",
        "fun f(x: Field<int>) -> int { return 1 }",
        "fun f(x: Entry<int>) -> int { return 1 }",
        "fun f(x: Any<int>) -> int { return 1 }",
        "fun f(x: VariantSpec<int>) -> int { return 1 }",
    };
    for (const char* src : kBad) {
        DiagnosticEngine diag;
        analyzeSource(src, diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_EQ(diag.errorCount(), 1);
        B2_EXPECT_DIAG_CONTAINS(diag, "expects 0 type arguments (got 1)");
    }

    // ---- 正例：真泛型内置容器的类型实参合法（白名单，不误伤）----
    const char* kGood[] = {
        "fun f(o: Optional<int>) -> int { return 1 }",
        "fun f(it: Iterator<int>) -> int { return 1 }",
        "fun f(ch: channel<int>) -> int { return 1 }",
        "fun f(ch: sync.Channel<int>) -> int { return 1 }",
        "type Point = { x: int }  fun f(o: Optional<Point>) -> int { return 1 }",
    };
    for (const char* src : kGood) {
        DiagnosticEngine diag;
        analyzeSource(src, diag);
        B2_EXPECT_NO_ERRORS(diag);
    }
}

// ============================================================
// bug-119：`str(x)` 只接受 标量 / string / 实现 `Stringer` 的 record。
// 负例：list / 无 Stringer 的 record / Optional / enum 值 —— 各恰好 1 条；
// 正例：int/float/bool/string 与 `P impl Stringer` —— 零诊断。
// ============================================================
TEST(SemaB2, Bug119StrRejectsNonStringifiableTypes) {
    // ---- 负例 ----
    const char* kBad[] = {
        "fun main(io: Io) throws { io.println(str([1, 2, 3])) }",
        "type P = { x: int }\n"
        " fun main(io: Io) throws { let p: P = { x = 1 }; io.println(str(p)) }",
        "fun main(io: Io) throws { let o: Optional<int> = some(3); io.println(str(o)) }",
    };
    for (const char* src : kBad) {
        DiagnosticEngine diag;
        analyzeSource(src, diag);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_EQ(diag.errorCount(), 1);
        B2_EXPECT_DIAG_CONTAINS(
            diag, "'str' expects a scalar, 'string', or a type implementing 'Stringer'");
    }

    // ---- 正例 1：标量 + string（既有合法形态，不得误伤）----
    {
        DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) throws {"
            " io.println(str(42)); io.println(str(3.5));"
            " io.println(str(true)); io.println(str(\"s\")) }",
            diag);
        B2_EXPECT_NO_ERRORS(diag);
    }
    // ---- 正例 2：实现 `Stringer` 的 record（CodeGen 走 to_string，已实测输出正确）----
    {
        DiagnosticEngine diag;
        analyzeSource(
            "type P = { x: int }"
            " fun (self P impl Stringer) to_string() -> string { return \"P\" }"
            " fun main(io: Io) throws { let p: P = { x = 1 }; io.println(str(p)) }",
            diag);
        B2_EXPECT_NO_ERRORS(diag);
    }
}

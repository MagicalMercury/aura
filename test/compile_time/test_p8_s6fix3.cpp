// ============================================================
// test/compile_time/test_p8_s6fix3.cpp — feature-21 P8 收口补批 3（s6-fix3）
//
// 简报 scripts/f21_p8_s6fix3_brief.md；本批目标 **1922 / 1922**（既 1921 + 本条 T68）。
//
// 本批四件事：
//   T1：撤掉 CodeGen 的「多态函数值 → Callable 运行时抛 runtime_error」占位
//       （ExprClosureArgs.cpp genErasedInitValue；主人裁定方案 B：不要静默降级）。
//   T2：多态函数值（签名含自由泛型）存入 `Callable` ⇒ **Sema 编译期诊断**
//       （SemAnalyzer::rejectPolymorphicCallableInit；W15b 覆盖）。
//   T3/T4：W15b 改为预期错误；T65 改为「两个具体签名的多签名 erased 分派」
//          （方案 B 后 Callable 上已构造不出带 where 的 origin）。
//   T5：`return None`（None 字面量）落 Optional 返回位 ⇒ `make_none<elem>()`。
//       根因：`isNoneCallExpr`（StmtGen.cpp）只认 `none()` 调用，不认 `NoneLiteral`
//       ⇒ `genOptionalTargetInit` 落兜底 `genOptionalBoxByElem` ⇒ 产物
//       `make_optional<GcString*>(NoneType)` ⇒ g++ `cannot convert 'NoneType'`。
//       修法：isNoneCallExpr 增加 `NoneLiteral` 分支（与 none() 逐字同路径）。
//
// 本文件只放 **T68**（B 缺陷回归）。T66 沿用 test_p8_s6fix2.cpp 的用例（本批改造
// 形态）；T67 亦在彼处。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace Aura;
using namespace aura_test;

namespace {

std::string allErrorsOfT68(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

size_t countOccurrences(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return 0;
    size_t n = 0, pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++n;
        pos += needle.size();
    }
    return n;
}

} // namespace

// T68（B，s6-fix2 判定的既有缺陷；s6-fix3 T5 已修）——
// `return None`（**None 字面量**）在两种 None 返回位都装箱为 `make_none<elem>()`：
//   · 形态①：`fun f() -> string | None { return None }`（联合折叠为 Optional<T>）；
//   · 形态②：`fun g() -> Optional<string> { return None }`（显式 Optional 标注）。
//
// 判别力：
//   · 修复前：isNoneCallExpr 不认 NoneLiteral ⇒ genOptionalTargetInit 落
//     `genOptionalBoxByElem` ⇒ 产物 `make_optional<aura_rt::GcString*>(NoneType)`
//     ⇒ g++ `cannot convert 'aura_rt::NoneType' to 'aura_rt::GcString*'`。
//   · 修复后：两处 return 均为 `return aura_rt::make_none<aura_rt::GcString*>();`
//     （探针端到端：aurac 0 + g++ 0 + 运行 rc=0）。
TEST(Phase8S6Fix3, T68NoneLiteralReturnBoxedAsMakeNone) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "fun f() -> string | None {\n"
        "    return None;\n"
        "}\n"
        "fun g() -> Optional<string> {\n"
        "    return None;\n"
        "}\n"
        "fun main(io: Io) throws {\n"
        "    let a = f();\n"
        "    let b = g();\n"
        "    io.println(\"ok\");\n"
        "}\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOfT68(diag));
    const std::string all = unit.header + "\n" + unit.impl;

    // 形态①+② 各自一次 ⇒ 恰好 2 处 make_none<GcString*>（NoneType 值语义，非 make_optional）
    const std::string kMakeNone = "return aura_rt::make_none<aura_rt::GcString*>();";
    const size_t n = countOccurrences(all, kMakeNone);
    if (n != 2) {
        aura_test::fail(__FILE__, __LINE__,
                        "expected 2 '" + kMakeNone + "', got " + std::to_string(n));
    }
    // 旧坏产物（实测，关掉 T5 分支时）：两处都是
    //   return aura_rt::make_optional<aura_rt::GcString*>(_ohx0.get());
    // ⇒ g++ `cannot convert 'aura_rt::NoneType' to 'aura_rt::GcString*'`
    EXPECT_NOT_CONTAINS(all, "make_optional<aura_rt::GcString*>(_ohx");
}

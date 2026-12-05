// ============================================================
// test/compile_time/test_p8_s6fix2.cpp — feature-21 P8 收口补批（s6-fix2）
//
// 本批处理主 Agent 收口复核独立复现的缺陷（简报 scripts/f21_p8_s6fix2_brief.md）：
//   T66（C，P0 崩溃）：多签名 Callable 调用 + Callable 变量重赋值 ⇒ aurac SIGSEGV。
//       根因 = 既有 UAF：`checkLetDecl` 的 propagateCanonicalName 把初始化器的
//       inferredType 指向可变的 `sym->type`，`inferAssign` 的 Callable 分支替换
//       sym->type 时释放旧对象 ⇒ CodeGen genErasedInitValue 读悬垂 vtable 崩溃
//       （ASAN: heap-use-after-free）。修复 = 旧对象移入 typeStore_ 保活；
//       另补：签名返回类型用 genericMap 实例化（[U] → [User]）、多态函数值
//       返回类型擦除为 CallableErased*、functor record 判据排除函数名、
//       赋值位签名以 value 为准。
//   T67（A，P1 坏 C++）：`fun put(x: Any) { x = "s" }` ⇒ `x = intern_string("s")`
//       ⇒ g++ `no match for 'operator='`。修复 = genAssignExpr 装箱链补 AnySemType
//       分支（复用 genAnyParamBoxing / genAnyBoxing）。
//   B（T68）判定为**既有缺陷**（`return None` 字面量在 Optional 返回位未装箱，
//       isNoneCallExpr 只认 none()）—— 已由 **s6-fix3** 修复（isNoneCallExpr 增
//       NoneLiteral 分支），回归测试见 test/compile_time/test_p8_s6fix3.cpp 的 T68。
//
// ⚠️ s6-fix3 改造（T66）：原形态 `let c: Callable = make_mapper()`（**多态**函数值，
//   签名含自由泛型 T/U）在方案 B 下被 Sema **编译期拒绝**（文案 "polymorphic
//   function value ..."），T66 因此改用「**具体签名** + Callable 值拷贝调用」形态：
//   `let c: Callable = identity(a)` 仍是 **CallExpr** 叶节点 ⇒ propagateCanonicalName
//   照样把它写回 `sym->type`，随后的 `c = b`（inferAssign 替换 sym->type）仍踩同一个
//   UAF 面 ⇒ C 缺陷的回归判别力不丢（判别力证据：临时注释掉 ExprInferMisc.cpp 的
//   `typeStore_.push_back(std::move(sym->type))` ⇒ 本用例在 CodeGen 崩溃）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace Aura;
using namespace aura_test;

namespace {

std::string allErrorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

} // namespace

// T66（C）——多签名 Callable 的 erased 分派 + Callable 变量重赋值：不 SIGSEGV、
// 产物可过 g++（无泛型残留）。
//
// 判据（修复前 → 修复后）：
//   · 修复前：`checkLetDecl` 的 propagateCanonicalName 把 `identity(a)` 节点的
//     inferredType 写回 `sym->type`，随后 `c = b` 的 inferAssign 替换 sym->type
//     释放旧对象 ⇒ CodeGen genErasedInitValue 读悬垂 vtable 直接崩
//     （aurac 端到端 exit -1073741819；ASAN 报 heap-use-after-free）。
//   · 修复后：多签名 erased 分派（`invokeErased` + 两个具体签名 id）正常生成；
//     产物无 `Array<auto>` / `CallableObj<auto` 等泛型残留（探针端到端
//     aurac + g++ + 运行 rc=0，输出 ok）。
//
// s6-fix3：形态由「多态函数值」换成「具体签名 + Callable 值拷贝调用」（方案 B 下
// 前者被 Sema 编译期拒绝——见文件头注释）；**UAF 面不变**（init 仍是 CallExpr 叶节点）。
TEST(Phase8S6Fix2, T66MultiSignatureCallableErasedDispatchNoUaf) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "fun a(x: int) -> string { return \"a\" }\n"
        "fun b(s: string) -> int { return 1 }\n"
        "\n"
        "fun identity(c0: Callable) -> Callable {\n"
        "    return c0;\n"
        "}\n"
        "\n"
        "fun multi() throws {\n"
        "    let c: Callable = a;\n"
        "    c = b;\n"
        "    let r2 = c(\"z\")\n"
        "    c = a;\n"
        "    let r1 = c(2)\n"
        "}\n"
        "\n"
        "fun uaf() throws {\n"
        "    let d: Callable = identity(a);\n"
        "    d = b;\n"
        "    let r = d(\"y\")\n"
        "}\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    const std::string all = unit.header + "\n" + unit.impl;

    // 多签名 erased 分派（CG）：invokeErased + 两个**具体**签名 id 分支
    EXPECT_CONTAINS(all, "invokeErased");
    EXPECT_CONTAINS(all, "callable_sig_id(\"(int32_t)->aura_rt::GcString*\")");
    EXPECT_CONTAINS(all, "callable_sig_id(\"(aura_rt::GcString*)->int32_t\")");
    // 坏 C++ 标志：泛型残留（修复前的 `Array<auto>` / `CallableObj<auto,...>` 形态）
    EXPECT_NOT_CONTAINS(all, "Array<auto>");
    EXPECT_NOT_CONTAINS(all, "CallableObj<auto");
}

// T67（A）——`Any` 变量/形参再赋值必须装箱（复用 genAnyBoxing 唯一通道）。
// 修复前产物：`x = aura_rt::intern_string("s");` ⇒ g++ `no match for 'operator='`。
TEST(Phase8S6Fix2, T67AnyVarAssignBoxesValue) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "import reflect\n"
        "fun put(x: Any) {\n"
        "    x = \"s\";\n"
        "}\n"
        "fun main(io: Io) throws { put(5); io.println(\"ok\"); }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    const std::string all = unit.header + "\n" + unit.impl;

    // 装箱通道：of_ptr + 值真实类型名（string）
    EXPECT_CONTAINS(all, "aura_rt::reflect::Any::of_ptr");
    EXPECT_CONTAINS(all, "aura_rt::reflect::typeInfoOf(\"string\")");
    // 修复前坏形态（Any 与 GcString* 直接赋值）必须消失
    EXPECT_NOT_CONTAINS(all, "x = aura_rt::intern_string(\"s\");");
}

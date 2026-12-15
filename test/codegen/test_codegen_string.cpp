// ============================================================
// test_codegen_string.cpp — 字符串相关 CodeGen
//
// 当前内容：bug-163（for-in 的 UTF-8 码点遍历）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace aura_test;

// ============================================================
// bug-163（2026-12-13，外审 BUG-E）
//
// 现象：`READMEs/08-control-flow.md` §8.2 承诺「for-in — 字符串遍历（字符级）」，
//   但 string 此前落进 genForStmt 的「容器 range-for」兜底 ⇒ 发
//   `for (auto ch : *(s.get()))`，而 GcString 是 GcObject 子类、**没有 begin/end**
//   ⇒ g++ `'begin' was not declared in this scope`。
// 修法（Lead 裁定）：给 string 单独分支，按 **UTF-8 码点**遍历，`ch` 是 string
//   （每个码点的 UTF-8 子串）：`"你好"` ⇒ 2 次、`"Aura"` ⇒ 4 次。
//   ❌ 不给 GcString 加 begin/end 让 range-for 按字节跑（与「字符级」语义不符）。
// 运行期口径（2 次 / 1-3-4 字节 / 空串 0 次）由 scripts/_ct2_probe 的端到端探针实测；
//   本文件只断言发射形态与类型面（compileSource 无运行时）。
// ============================================================

TEST(CodeGen, StringForInEmitsCodepointLoop) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(
        "fun main(io: Io) {"
        " let s = \"Aura\""
        " for ch in s { io.println(ch) }"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    // 码点循环的三个标志：长度判定 / 子串构造 / 循环变量是 GcString*
    EXPECT_CONTAINS(unit.impl, "aura_rt::utf8CodepointLen");
    EXPECT_CONTAINS(unit.impl, "aura_rt::GcString::make");
    EXPECT_CONTAINS(unit.impl, "aura_rt::GcString* ch = nullptr;");
}

TEST(CodeGen, StringForInNotContainerRangeFor) {
    // 判据的反面：绝不能退化成 `for (auto ch : *<expr>)`（GcString 无 begin/end）。
    // 与 bug-11 的 channel 断言同款（test_codegen_coro.cpp:413）。
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(
        "fun main(io: Io) {"
        " let s = \"hello\""
        " for ch in s { io.println(ch) }"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_NOT_CONTAINS(unit.impl, "for (auto ch : *");
    // 对照：列表遍历仍走容器 range-for（未被 string 分支误伤）
    auto listUnit = compileSource(
        "fun main(io: Io) {"
        " let a = [1, 2, 3]"
        " for x in a { io.println(str(x)) }"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(listUnit.impl, "for (auto x : *");
}

TEST(CodeGen, StringForInItemTypedAsString) {
    // bug-163 的 Sema 半边：`elemTypeOf(string)` 必须给 string（不是 ErrorSemType），
    // 否则循环变量无类型 —— 下面这条「把 ch 当 int 用」的反例就会静默通过。
    // 判据：修复前 ch 是 ErrorSemType ⇒ isAssignable(int, Error) 短路放行（不报错）；
    //       修复后 ch 是 string ⇒ `int = string` 报 assignment type mismatch。
    Aura::DiagnosticEngine diag;
    (void)compileSource(
        "fun main(io: Io) {"
        " let s = \"Aura\""
        " for ch in s { let bad: int = ch }"
        " }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot assign 'string' to 'int'"));
}

TEST(CodeGen, StringForInItemSupportsStringMethods) {
    // 正控：ch 是 string ⇒ `.len()` 命中 string 方法表，生成 GcString::len 调用
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(
        "fun main(io: Io) {"
        " let s = \"Aura\""
        " for ch in s { io.println(str(ch.len())) }"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "->len()");
}

// ============================================================
// bug-165（2026-12-13，外审 BUG-M）：内置方法形参按引用收时的实参调适
//
// 现象：`runtime/builtin/string.h:54` 是 `GcString* concat(const GcString& other) const`，
//   而 CodeGen 发 `_a0_0->concat(_a0_1)`（GcString*）
//   ⇒ g++ `cannot convert 'GcString*' to 'const GcString&'`。
// 修法：判据在**声明处**（BuiltinRegistry 的 `string.concat` 注册行标注
//   ParamInfo.cppDecl = "const aura_rt::GcString&"）⇒ CodeGen 按「末尾是 &」解引用。
//   ⚠️ 解引用加在**调用串占位符**上，不能加在 marg 上：marg 会先被 genGcRootedArgs
//      物化成 `auto _aX_Y = (<marg>);` 并登记为 GC 根 —— 若 marg 已是 `(*p)`，
//      物化产物就是 GcString 值拷贝（栈对象），拿其地址当 GcObject** 注册（假根），
//      且 concat 读到的是栈上对象之后的内存（实测输出 "ab" + 0x80 0xF6）。
//   运行期正确性（输出 `abcd`）由 scripts/_ct2_probe/ct_m_concat 端到端实测覆盖。
// ============================================================
TEST(CodeGen, StringConcatArgDereferenced) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(
        "fun main(io: Io) {"
        " let s = \"ab\""
        " let t = \"cd\""
        " io.println(s.concat(t))"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    // 调用点是 `->concat((*...))`；物化行仍是裸指针 `= (t.get());`
    EXPECT_CONTAINS(unit.impl, "->concat((*");
    EXPECT_CONTAINS(unit.impl, "t.get());");
}

TEST(CodeGen, StringPointerParamMethodsNotDereferenced) {
    // 判据的反面：`append(const GcString* other)` 是**指针**形参 ⇒ 必须原样直传，
    // 不得被「按引用解引用」误伤（同一份 runtime 里两种形参并存，是这条规则存在的理由）。
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(
        "fun main(io: Io) {"
        " let s = \"ab\""
        " let t = \"cd\""
        " io.println(s.append(t))"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_NOT_CONTAINS(unit.impl, "->append((*");
}

// ============================================================
// 批 E（E6，2026-12-15 / CT_R3 §8.7）：`str(内置值类型)` 走它自己的 to_string()
//
// 现象（修前）：`import path` + `str(p)` 通过 Sema（Path 是 GenericSemType 占位，
//   CallInfer 对未物化泛型放行），CodeGen 落进 `kGlobalFnMap["str"]` ⇒
//   `aura_rt::string_of(p)`；runtime `string_of` 只有标量/string 5 重载
//   （string.h:244-248，无 Path）⇒ g++ `no matching function for call to
//   'string_of(aura_rt::Path&)'`。
// 修法（ExprCall.cpp 的 str 分支，record 分支之后）：BuiltinRegistry **非堆内置类型** +
//   注册了 0 参 `to_string`（现仅 Path：`builtins/path.aurai:22` 的 impl Stringer）
//   ⇒ 值语义 `p.to_string()`（经 genGcRootedArgs 包实参；Path 是值类型，不是 record
//   指针、没有 PathStringer 适配器）。端到端探针 `scripts/_tmp/b25/e6a.aura` 实跑输出
//   `/tmp/a/b.txt` 两次（rc=0）。
// 本用例只断言发射形态（compileSource 无运行时；真实 g++ 链接已由探针覆盖）。
// ============================================================
TEST(CodeGen, StrsBuiltinValueTypeUsesToString) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(
        "import path\n"
        "fun show(p: Path) -> string { return str(p) }\n"
        "fun main(io: Io) { }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    // 内置值类型（Path）走成员 to_string()（值语义 `.`）；不得再落到 string_of(Path)
    EXPECT_CONTAINS(unit.impl, ".to_string()");
    EXPECT_NOT_CONTAINS(unit.impl, "string_of(p");
}

TEST(CodeGen, StrsScalarStillUsesStringOf) {
    // 反面控制：标量 str(...) 仍走 aura_rt::string_of（不被内置值类型分支误伤）
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(
        "fun main(io: Io) { io.println(str(42)) }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "aura_rt::string_of(");
}


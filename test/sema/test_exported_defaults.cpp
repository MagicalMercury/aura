// ============================================================
// test_exported_defaults.cpp — feature-24 批 3（P0-2）：导出默认值可移植性检查
//
// 规则（plan §4.4.1 / 代裁 B + 主人裁定 A）：
//   · 导出函数 / 导出方法 / 导出构造器 / 导出接口方法参数的默认值必须可移植：
//     字面量、折叠一元/二元/条件表达式、自包含闭包（自身形参/局部 + enclosing 类型参数，
//     含 receiver 泛型参数）；不得引用声明模块的局部名、record/list 字面量、成员访问、
//     方法调用等。
//   · 本地非导出符号的默认值不受限；无 pub 模块（!hasAnyPub_）按 N4 全导出仍检查。
// driver：analyzeSource（单模块；CT 展开未跑，谓词是纯语法/作用域判定）。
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

#define EXPECT_DEFAULTS_OK(src)                                               \
    do {                                                                     \
        DiagnosticEngine d;                                                  \
        analyzeSource((src), d);                                             \
        if (d.hasErrors())                                                   \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("unexpected errors: ") + allErrorsOf(d));         \
    } while (0)

#define EXPECT_DEFAULTS_REJECTED(src, sub)                                    \
    do {                                                                     \
        DiagnosticEngine d;                                                  \
        analyzeSource((src), d);                                             \
        if (!aura_test::hasErrorContaining((d), (sub))) {                     \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("missing substring \"") + (sub) + "\" in: " +     \
                    allErrorsOf(d));                                         \
        }                                                                    \
    } while (0)

constexpr const char* kPortableMsg = "must be portable across modules";

} // namespace

// ============================================================
// ① 不可移植负例：导出函数
// ============================================================
TEST(SemaExportedDefaults, FunctionLocalCallRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "fun helper() -> int { return 1 }\n"
        "pub fun f(x: int = helper()) -> int { return x }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, FunctionLocalIdentifierRejected) {
    // 本模块函数名作标识符（函数值）——Identifier 一律不可移植
    EXPECT_DEFAULTS_REJECTED(
        "fun helper() -> int { return 1 }\n"
        "pub fun f(g: fun() -> int = helper) -> int { return g() }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, FunctionOuterParamRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "pub fun f(a: int, b: int = a) -> int { return b }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, FunctionRecordLiteralRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "pub type Pt = { x: int }\n"
        "pub fun f(p: Pt = { x = 1 }) -> int { return 1 }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, FunctionListLiteralRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "pub fun f(xs: [int] = [1, 2]) -> int { return 1 }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, FunctionMemberAccessRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "pub enum type Color = { Red, Green }\n"
        "pub fun f(c: Color = Color.Red) -> Color { return c }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, FunctionMethodCallRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "pub fun f(o: Optional<int> = range(1).next()) -> int { return 1 }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, ClosureCapturingOuterParamRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "pub fun f(a: int, cb: fun(int) -> int = fun(x: int) -> int { return x + a }) -> int {\n"
        "    return cb(1)\n"
        "}\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, ClosureAnnotatingLocalRecordTypeRejected) {
    // 闭包内类型标注引用模块类型名（非类型形参/基础类型）⇒ 不可移植
    EXPECT_DEFAULTS_REJECTED(
        "pub type Pt = { v: int }\n"
        "pub fun f(cb: fun(Pt) -> int = fun(p: Pt) -> int { return 1 }) -> int {\n"
        "    return cb({ v = 1 })\n"
        "}\n",
        kPortableMsg);
}

// ============================================================
// ② 不可移植负例：导出方法 / 导出构造器 / 导出接口方法
// ============================================================
TEST(SemaExportedDefaults, MethodDefaultRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "fun helper() -> int { return 1 }\n"
        "pub type P = { v: int }\n"
        "pub fun (self P) m(x: int = helper()) -> int { return x }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, ConstructorDefaultRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "fun helper() -> int { return 1 }\n"
        "pub type Q = { v: int }\n"
        "pub fun (self Q) Q(v: int = helper()) { self.v = v }\n",
        kPortableMsg);
}

TEST(SemaExportedDefaults, InterfaceMethodDefaultRejected) {
    EXPECT_DEFAULTS_REJECTED(
        "fun helper() -> int { return 1 }\n"
        "pub interface I { m(x: int = helper()) -> int }\n",
        kPortableMsg);
}

// ============================================================
// ③ 可移植正例
// ============================================================
TEST(SemaExportedDefaults, LiteralsAndFoldedExpressionsPass) {
    EXPECT_DEFAULTS_OK(
        "pub fun f(x: int = -1, y: int = 1 + 2, z: int = 1 > 0 ? 3 : 4,\n"
        "           s: string = \"a\", b: bool = true) -> int {\n"
        "    return x + y + z\n"
        "}\n");
}

TEST(SemaExportedDefaults, SelfContainedClosurePasses) {
    // bug-06 口径：泛型函数默认闭包引用函数泛型 T（`inc: <T>` 引入）+ 自身形参/局部
    EXPECT_DEFAULTS_OK(
        "pub fun useT(inc: <T>, v: T, cb: fun(T) -> T = fun(x: T) -> T { return x }) -> T {\n"
        "    return cb(v)\n"
        "}\n"
        "pub fun g(cb: fun(int) -> int = fun(x: int) -> int { let y = x; return y }) -> int {\n"
        "    return cb(1)\n"
        "}\n");
}

TEST(SemaExportedDefaults, ReceiverGenericInClosurePasses) {
    // 裁定配套：receiver 泛型参数计入 enclosingTypeParams
    EXPECT_DEFAULTS_OK(
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) apply(f: fun(T) -> T = fun(x: T) -> T { return x }) -> T {\n"
        "    return f(self.value)\n"
        "}\n");
}

TEST(SemaExportedDefaults, MethodAndCtorAndInterfacePortablePass) {
    EXPECT_DEFAULTS_OK(
        "pub type Q = { v: int }\n"
        "pub fun (self Q) Q(v: int = 1) { self.v = v }\n"
        "pub fun (self Q) m(x: int = -1) -> int { return self.v + x }\n"
        "pub interface I { m(x: int = 1) -> int }\n");
}

// ============================================================
// ④ 本地非导出默认值不受限；无 pub 全导出仍检查
// ============================================================
TEST(SemaExportedDefaults, NonExportedLocalDefaultUnrestricted) {
    // 模块有 pub（hasAnyPub_=true）但 private_one 非导出 ⇒ 任意默认值不检查
    EXPECT_DEFAULTS_OK(
        "fun helper() -> int { return 1 }\n"
        "pub fun exported_ok(x: int = 1) -> int { return x }\n"
        "fun private_one(x: int = helper(), p: int = x) -> int { return p }\n");
}

TEST(SemaExportedDefaults, NoPubModuleStillChecked) {
    // 无 pub ⇒ N4 全导出 ⇒ 同样检查
    EXPECT_DEFAULTS_REJECTED(
        "fun helper() -> int { return 1 }\n"
        "fun f(x: int = helper()) -> int { return x }\n",
        kPortableMsg);
}

// feature-24 批 3.5（裁定 ④）：hint 改英文（与编译器其它诊断一致）；主消息不动。
TEST(SemaExportedDefaults, HintIsEnglish) {
    DiagnosticEngine diag;
    analyzeSource(
        "fun helper() -> int { return 1 }\n"
        "pub fun f(x: int = helper()) -> int { return x }\n",
        diag);
    EXPECT_TRUE(hasErrorHintContaining(
        diag,
        "cross-module default values cannot reference names local to the declaring module; "
        "pass the argument explicitly at the call site"));
}

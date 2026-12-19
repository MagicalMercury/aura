// ============================================================
// test_sema_where.cpp — feature-21 Phase 7 S1：`where` 载体与结构校验（W1–W10）
//
// 权威：change.md §2.1（实现）/ §3 测试表 W1–W10（:881-890）
// 简报：scripts/f21_p7_s1_impl_brief.md §4
//
// 口径：
//   · 只走 `analyzeSource`（Parser → declareTopLevel → checkGenericWhere）；
//     S1 的结构校验不依赖 Evaluator / 实例化点 ⇒ 无需 meta 管线。
//   · 只断言「有无错误 + 子串」，不断言诊断总条数（避免随实现细节翻红）。
//   · 接口一律用**自定义** `Cmp`：内置 `Comparable` 是泛型接口（expects 1 type
//     argument），按裸名匹配留到 Phase 8；W7 才用不存在的接口名。
//   · W4/W8 属于 S3（`by #f` 的语义检查），S1 不写。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
// feature-21 Phase 7 S3（W14）：`by #f` 完整管线 driver 需要索引与 Sema。
#include "CompileTime/DeclIndex.h"
#include "CompileTime/TypeIndex.h"
#include "Sema/SemAnalyzer.h"

#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

using namespace Aura;
using namespace aura_test;

namespace {

// 公共前缀：接口 + 两个类型（User 实现了 Cmp；Point 未实现）。
// 每个用例独立拼一份 src（analyzeSource 内部 diag.reset()），互不污染。
constexpr const char* kPrelude =
    " interface Cmp { cmp(other: int) -> int }"
    " type User = { v: int }"
    " fun (self User impl Cmp) cmp(other: int) -> int { return 0 }"
    " type Point = { x: int }";

std::string allErrorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

#define EXPECT_NO_ERRORS(diag)                                                \
    do {                                                                     \
        if ((diag).hasErrors())                                              \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("unexpected errors: ") + allErrorsOf(diag));      \
    } while (0)

#define EXPECT_DIAG_CONTAINS(diag, sub)                                       \
    do {                                                                     \
        if (!aura_test::hasErrorContaining((diag), (sub))) {                  \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("missing substring \"") + (sub) + "\" in: " +     \
                    allErrorsOf(diag));                                      \
        }                                                                    \
    } while (0)

} // namespace

// ============================================================
// 通过用例
// ============================================================

// W1：单个类型参数 + 单个 impl 界
TEST(sema_where, w1_fun_single_impl_bound_passes) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun f(a: <T>) -> T where { T impl Cmp } { return a }",
                  diag);
    EXPECT_NO_ERRORS(diag);
}

// W2：只有目标、没有界（`where { T }` 合法）
TEST(sema_where, w2_bare_target_passes) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun g(a: <T>) -> T where { T } { return a }",
                  diag);
    EXPECT_NO_ERRORS(diag);
}

// W3：两个类型参数 + 两个 impl 界（顶层逗号 = AND）
TEST(sema_where, w3_two_targets_two_bounds_pass) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun h(a: <T>, b: <U>) -> T"
                      " where { T impl Cmp, U impl Cmp } { return a }",
                  diag);
    EXPECT_NO_ERRORS(diag);
}

// W9：`Self` 在方法 where 中解析到 receiver 类型，且该类型实现了界
TEST(sema_where, w9_self_bound_on_method_passes) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun (self User) mm() where { Self impl Cmp } { }",
                  diag);
    EXPECT_NO_ERRORS(diag);
}

// ============================================================
// 报错用例
// ============================================================

// W5：目标不是本声明的类型参数（是另一个已声明类型）
TEST(sema_where, w5_target_not_a_type_parameter) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun k(a: <T>) -> T where { Point impl Cmp } { return a }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "'Point' is not a type parameter of this declaration");
}

// W6：目标未在本声明引入（U 完全没出现）
TEST(sema_where, w6_undeclared_target) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun m(a: <T>) -> T where { U impl Cmp } { return a }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "'U' is not a type parameter of this declaration");
}

// W7：界里的接口名不存在
TEST(sema_where, w7_unknown_interface) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun n(a: <T>) -> T where { T impl NoSuchIface } { return a }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "unknown interface 'NoSuchIface' in 'where'");
}

// W10：`Self` 只能出现在方法的 where 子句里
TEST(sema_where, w10_self_outside_method) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun p(a: <T>) -> T where { Self impl Cmp } { return a }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "'Self' is only allowed in method 'where' clauses");
}

// ============================================================
// feature-21 Phase 7 S2：实例化点检查（W12 / W13 / W13b / W17 / W18）
// 口径：只断言 "does not implement"（不匹配具体类型名——R-S2-3）
// ============================================================

// W12：泛型类型声明的 where 约束在**实例化点**检查（经 applyTypeArgs）
TEST(sema_where, w12_generic_type_where_rejects_non_impl) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " type Grid<T> where { T impl Cmp } = { item: T }"
                      " fun useGrid(g: Grid<Point>) { }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "does not implement");
}

// W13：调用点 where 要求 `It impl Iterator<int>`，实参是接口值 `Iterator<string>`
// —— implHas 按裸名查 recordImplIfaces_ 必然找不到 ⇒ 报（本阶段的已知降级）
TEST(sema_where, w13_call_bound_mismatch_on_interface_value) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " type S = { v: int }"
                      " fun (self S impl Iterator<string>) next() -> Optional<string> { return none() }"
                      " fun collect(it: <It>) where { It impl Iterator<int> } { }"
                      " fun caller() { let s: S = { v = 1 }; let it: Iterator<string> = s; collect(it) }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "does not implement");
}

// W13b：用户 record 显式 `impl Iterator<string>`，传给要求 `Iterator<int>` 的 collect
// —— feature-21 P8（B8）起 `implHas` **精确比较**接口泛型实参 ⇒ 拒绝。
// （Phase 7 的「按裸名等价」是已知降级，已由 Phase 8 取代；源码不变，只改断言方向。）
TEST(sema_where, w13b_impl_typeargs_mismatch_is_rejected) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " type S = { v: int }"
                      " fun (self S impl Iterator<string>) next() -> Optional<string> { return none() }"
                      " fun collect(it: <It>) where { It impl Iterator<int> } { }"
                      " fun caller() { let s: S = { v = 1 }; collect(s) }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "does not implement");
}

// W13c（T46 的真源）：同实参 `impl Iterator<int>` + 要求 `Iterator<int>` ⇒ 照常通过。
// 判别力：与 W13b 只差 impl 的实参（string → int），用于锁定「精确比较」不是「一律拒绝」。
TEST(sema_where, w13c_impl_typeargs_match_passes) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " type S = { v: int }"
                      " fun (self S impl Iterator<int>) next() -> Optional<int> { return none() }"
                      " fun collect(it: <It>) where { It impl Iterator<int> } { }"
                      " fun caller() { let s: S = { v = 1 }; collect(s) }",
                  diag);
    EXPECT_NO_ERRORS(diag);
}

// W17：泛型接口的 where 约束在**接口实例化点**检查（经 resolveType 的 interface 分支）
TEST(sema_where, w17_generic_interface_where_rejects_non_impl) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " interface Box<T> where { T impl Cmp } { get() -> T }"
                      " fun useBox(b: Box<Point>) { }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "does not implement");
}

// W18：函数调用点的 where 检查（经 checkCallArgs 第 8 参）：Point 未实现 Cmp
TEST(sema_where, w18_call_site_where_violation) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun need(a: <T>) -> T where { T impl Cmp } { return a }"
                      " fun caller() { let p: Point = { x = 1 }; let r = need(p) }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "does not implement 'Cmp'");
}

// ============================================================
// feature-21 Phase 8（B8）：union 判等的 Comparable 变体检查 / Callable 标注约束
// ============================================================

// T48（= change.md §3.7 的 T48）：union 接收者 `v == v` —— B 变体缺 Comparable ⇒ 报错。
// 判别力：A 有 `impl Comparable<A>`，B 无；若逐变体检查缺失则静默通过（本用例即红）。
TEST(sema_where, t48_union_eq_requires_comparable_on_each_variant) {
    DiagnosticEngine diag;
    analyzeSource(
        "type A = { x: int }"
        " type B = { y: int }"
        " fun (self A impl Comparable<A>) cmp(o: A) -> int { return 0 }"
        " fun f(v: A | B) { if v == v { } }",
        diag);
    EXPECT_DIAG_CONTAINS(diag, "does not implement Comparable");
}

// T49（= change.md §3.7 的 T49）——**B2（bug-129）起测「内置类型实参校验」**：
// `Callable` 是内置**非泛型**类型（BuiltinRegistry.h:295），带类型实参 ⇒ 编译期报错。
//
// 语义与落点：
//   · `semTypeFromAuraName("Callable")` 无条件返回 `CallableSemType`（SemTypeUtils.cpp:98-101），
//     旧行为把 `<int>` **静默丢弃** ⇒ 用户以为拿到「具体签名的 Callable」，实际是类型擦除容器；
//   · bug-129 修法：`resolveType` 的 `NamedType + typeArgs` 块对「命中 BuiltinRegistry 且
//     不在真泛型白名单 `{Optional, Iterator, channel, sync.Channel}`」的内置类型报
//     `'<name>' expects 0 type arguments (got N)`（TypeResolver.cpp）。
//   · 旧产物为何不被支持（实测）：关掉判据时产物为
//     `int32_t need(aura_rt::CallableErased<int32_t>* f_raw);` /
//     `aura_rt::CallableErased<int32_t>* c_raw = g;` ⇒ g++ 直接报
//     `error: 'aura_rt::CallableErased' is not a template`
//     （runtime/builtin/callable.h:133 是 `struct CallableErased final : GcObject`，非模板）。
//
// 源码取**单点**（只在 let 标注处写一次 `Callable<int>`）⇒ 恰好 1 条诊断，判据更锐。
// 「多态函数值拒绝」的覆盖由 W15b 承担（`w15b_callable_annotation_rejects_polymorphic_value`，
// 不带 `<int>` ⇒ 走方案 B 判据 rejectPolymorphicCallableInit）。
TEST(sema_where, t49_builtin_type_args_rejected_on_callable) {
    DiagnosticEngine diag;
    analyzeSource(
        " fun g<T>(x: T) -> T { return x }"
        " fun caller() { let c: Callable<int> = g }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_EQ(diag.errorCount(), 1);   // 恰好 1 条（不级联出多态/erased 文案）
    EXPECT_DIAG_CONTAINS(diag, "'Callable' expects 0 type arguments (got 1)");
    // 反向断言：类型实参错误之后不再叠加方案 B 的多态判据 / erased 调用文案
    EXPECT_FALSE(hasErrorContaining(diag, "polymorphic function value"));
    EXPECT_FALSE(hasErrorContaining(diag, "erased 'Callable' call"));
}

// ============================================================
// feature-21 Phase 7 S2b：内置 Comparable fallback + CodeGen 泛型分发（W11）
// R-S2b-1：W11a 断言 Sema 通过（内置 impl 表）；W11b 断言产物含 runtime helper。
// 源码同形：`T impl Comparable` 的 max 函数体调用 `a.cmp(b)`（泛型函数体是 C++
// 模板 ⇒ CodeGen 必须改写成 aura_rt::compare_any 的 if constexpr 分派）。
// ============================================================

namespace {

constexpr const char* kW11Src =
    " fun max(a: <T>, b: <T>) -> T where { T impl Comparable } {"
    " if a.cmp(b) >= 0 { return a }"
    " return b"
    " }"
    " fun caller() { let m = max(1, 2) }";

} // namespace

// W11a：int 命中内置 impl 表（int impl Comparable）⇒ 实例化点 where 检查通过
TEST(sema_where, w11a_builtin_int_comparable_sema_pass) {
    DiagnosticEngine diag;
    analyzeSource(kW11Src, diag);
    EXPECT_NO_ERRORS(diag);
}

// W11b：泛型 T 上的 cmp ⇒ CodeGen 生成 aura_rt::compare_any（Q1-C′ 延迟分派）
// 注：泛型函数是 C++ 模板 ⇒ 定义在 unit.header（与 plus_generic 用例同口径）。
TEST(sema_where, w11b_generic_cmp_codegen_compare_any) {
    DiagnosticEngine diag;
    auto unit = compileSource(kW11Src, diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.header, "aura_rt::compare_any");
}

// ============================================================
// feature-21 Phase 7 S3：`by #f`（泛型侧谓词，W14a/b/c）
//
// 口径：`analyzeSource` 不注入 ctIndex/TypeIndex ⇒ 测不了 `by #f`，故用完整管线
// driver（与 test/compile_time/test_by_predicate.cpp 的 runMetaPipeline 同源）：
//   parse → DeclIndex/TypeIndex.addModule → SemAnalyzer::setComptimeDeps → analyze
// `#reflect.Type` 视图字段实测为 name/kind/id（Evaluator.cpp 的 makeTypeView）。
// ============================================================

namespace {

constexpr const char* kComptimeModule = "a.aura";

bool runComptimeWherePipeline(const std::string& src, DiagnosticEngine& diag) {
    auto prog = parseSource(src, diag);
    if (!prog) return false;
    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls）+ 索引接线。
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kComptimeModule, *prog);
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    index.setContext(&xmod);
    typeIndex.setContext(&xmod);
    index.addModule(kComptimeModule, *prog);
    typeIndex.addModule(kComptimeModule, *prog);
    SemAnalyzer sema(diag);
    sema.setComptimeDeps(&index, &typeIndex, kComptimeModule);
    return sema.analyze(*prog);
}

} // namespace

// W14a：谓词返回 true ⇒ 实例化点通过
TEST(sema_where, w14a_by_predicate_passes) {
    DiagnosticEngine diag;
    const bool ok = runComptimeWherePipeline(
        "#fun is_hashable(t: #reflect.Type) -> bool { return t.name == \"string\" }\n"
        "fun f(a: <T>) -> T where { T by #is_hashable } { return a }\n"
        "fun caller() { let s = f(\"s\") }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// W14b：谓词对 int 返回 false ⇒ `constraint 'by #f' returned false for 'int'`
TEST(sema_where, w14b_by_predicate_returns_false) {
    DiagnosticEngine diag;
    const bool ok = runComptimeWherePipeline(
        "#fun is_hashable(t: #reflect.Type) -> bool { return t.name == \"string\" }\n"
        "fun f(a: <T>) -> T where { T by #is_hashable } { return a }\n"
        "fun caller() { let n = f(5) }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "constraint 'by #is_hashable' returned false for 'int'");
}

// W14c：谓词返回非 bool ⇒ 既有文案 `predicate must return bool`（callMountPredicate 抛）
TEST(sema_where, w14c_by_predicate_non_bool) {
    DiagnosticEngine diag;
    const bool ok = runComptimeWherePipeline(
        "#fun bad(t: #reflect.Type) -> int { return 1 }\n"
        "fun f(a: <T>) -> T where { T by #bad } { return a }\n"
        "fun caller() { let s = f(\"s\") }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "'by #bad' predicate must return bool");
}

// ============================================================
// feature-21 Phase 7 S4：Q3 的 B″（隐式闭包约束）——W15
//
// 语义：`make_mapper() -> fun([T], fun(T)->U) -> [U] where { T impl Cmp }` 返回的函数
// 类型把**声明侧的 where 挂到 FuncSemType::where**（返回边界 attachWhere），闭包的
// 调用点 `m(xs, f)` 用实参绑定 T/U 后再求值该约束。
//
// 🔴 V36 实测（2026-12-02，S4 实施期）：
//   · `let m: Callable = make_mapper(); m(xs, f)` **走不到** `inferCallableCall` 的
//     `sig.where` —— `callableOriginsFromType`（SemTypeUtils.cpp:636-637）对含未绑定
//     泛型的 FuncSemType 直接 `return {}`（B″ 的 T/U 必然未绑定）⇒ origins erased。
//   · B″ 的真实消费端是 `inferCall` 的 **FuncSemType 变量调用分支**
//     （CallInfer.cpp:334-342，R-S4-4）：`checkCallArgs(..., sym->where ? sym->where
//     : fst->where)`。本用例断言的就是这条线（否则是假绿）。
//   · 探针：scripts/f21_p7_s4_probe.aura（负例 rc=1 且恰好 1 条）/ _probe_pass.aura。
// ============================================================

// W15：闭包调用点的隐式约束（T=Point 未实现 Cmp）⇒ 恰好 1 条
TEST(sema_where, w15_closure_call_site_implicit_where) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun make_mapper() throws -> fun([T], fun(T) -> U) -> [U]"
                      " where { T impl Cmp } {"
                      " throw { kind = \"todo\", message = \"x\" }"
                      " }"
                      " fun caller() throws {"
                      " let m = make_mapper();"
                      " let xs: [Point] = [{ x = 1 }];"
                      " let f = fun(x: Point) -> Point { return x };"
                      " let r = m(xs, f)"
                      " }",
                  diag);
    EXPECT_DIAG_CONTAINS(diag, "does not implement 'Cmp'");
    EXPECT_DIAG_CONTAINS(diag, "required by 'where { T");
    EXPECT_EQ(diag.errorCount(), 1);   // 恰好 1 条（不重复报、不级联）
}

// W15b：`let m: Callable = make_mapper()` 的**标注**形态。
// ⚠️ feature-21 P8 收口（s6-fix3，方案 B，2026-12-04 主人裁定）：
//   多态函数值（签名含**自由泛型** T/U，如 `fun([T], fun(T)->U) -> [U]`）**无法擦除**
//   进 `Callable`——C++ 侧 `CallableErased*` 是单签名容器，rank-2 的参数/返回类型只能
//   写 `auto`（旧产物 `CallableObj<Array<auto>*, ...>` 坏 C++），运行时也无契约可依
//   ⇒ **编译期拒绝**（Sema：rejectPolymorphicCallableInit）。
//
//   历史沿革（为什么不再是原来的断言）：
//     · P8 阶段 6（6.6）：origins 保留、擦除下移到 CodeGen 包装侧 ⇒ 调用点报精确
//       where 诊断（`'Point' does not implement 'Cmp'`）。
//     · s6-fix2：CodeGen 改用「运行时抛 runtime_error」占位（= 静默降级）。
//     · 方案 B（本批）：两者都撤 —— 诊断前移到**声明点**，CodeGen 无占位。
//   · 无标注形态（W15：`let m = make_mapper()`）不受影响，仍走精确 where 诊断。
//   · 恰好 1 条：调用点**不得**级联出 `erased 'Callable' call`（inferCallableCall 的
//     erased 分支有「已有诊断不叠加」守卫，s6-fix3）。
TEST(sema_where, w15b_callable_annotation_rejects_polymorphic_value) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun make_mapper() throws -> fun([T], fun(T) -> U) -> [U]"
                      " where { T impl Cmp } {"
                      " throw { kind = \"todo\", message = \"x\" }"
                      " }"
                      " fun caller() throws {"
                      " let m: Callable = make_mapper();"
                      " let xs: [Point] = [{ x = 1 }];"
                      " let f = fun(x: Point) -> Point { return x };"
                      " let r = m(xs, f)"
                      " }",
                  diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_EQ(diag.errorCount(), 1);   // 恰好 1 条（不重复报、不级联到调用点）
    EXPECT_DIAG_CONTAINS(diag, "polymorphic function value");
    // 反向断言：旧文案（erased 降级）不得再出现（防旧路径残留）
    EXPECT_FALSE(hasErrorContaining(diag, "erased 'Callable' call"));
}

// ============================================================
// feature-21 P8 收口（s6-fix3）：T65 改造
// `Callable` 持**多签名**（origins ≥ 2）时的 **erased 分派**（Sema 侧无诊断）。
//
// ⚠️ 用途变化（原「多签名 where」在方案 B 下**不可构造**）：
//   · 唯一能制造「Callable + 带 where 的泛型 origin」的路径
//     `let c: Callable = make_mapper()` 现在被编译期拒绝（T2 / W15b）
//     ⇒ Callable 上不再存在「带 where 的 origin」。
//   · s6-fix1 在 `inferCallableCall` 多签名分支加的 `evaluateWhere(..., quiet=true)`
//     **保留**：对无 where 的签名是 no-op；`CallInfer.cpp` 该处已加注释说明
//     「Callable 场景已无法构造带 where 的 origin，此判定为将来多态擦除预留」。
//   · 本用例保留「多签名 erased 分派」的覆盖（与 s6-fix2 的 p_multi_run 同形）：
//     两个**具体签名**（形参类型不同 ⇒ 每个调用点恰一个候选匹配）重赋值。
//     真正的 CG 侧重签名分支覆盖在 test/compile_time/test_p8_s6fix2.cpp 的 T66。
// ============================================================
TEST(sema_where, t65_callable_multi_origin_erased_dispatch) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun a(x: int) -> string { return \"a\" }"
                      " fun b(s: string) -> int { return 1 }"
                      " fun caller() throws {"
                      " let c: Callable = a;"
                      " c = b;"
                      " let r2 = c(\"z\");"
                      " c = a;"
                      " let r1 = c(2)"
                      " }",
                  diag);
    // 多签名 erased 分派：Sema 不报错（实参只与其中一个候选匹配）
    EXPECT_NO_ERRORS(diag);
}

// ============================================================
// feature-21 Phase 7 S4：跨模块 `where` 载体（W16）
//
// 覆盖链路：
//   · 方法：extractExports 的 ModuleExports::methods（MethodSig.where，cloneMethodSig
//     深拷贝）→ importExports 合入 importedMethods_ → inferMethodCall record 分支。
//   · 函数：extractExports 的 ModuleExports::funcs（**FuncExport.where**）→
//     importFuncSymbol（Symbol::where）→ inferMethodCall 的 import 命名空间分支
//     （checkCallArgs 第 8 参）。
// driver：test/sema/test_sema_modules.cpp 的 `analyzeFile`（ModuleManager 多模块图）。
// `Self` 在实例化点不在 genericMap 中 ⇒ evaluateWhere 跳过（宁漏勿误报）；
// W16b 因而是「不误报」回归，W16c 才是「where 真的被带过去」的判别用例。
// ============================================================

namespace {

std::string whereModTempDir() {
    auto base = std::filesystem::temp_directory_path();
    auto dir = base / ("aura_sema_where_mod_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir.string();
}

std::string writeWhereMod(const std::string& dir, const std::string& name,
                          const std::string& content) {
    std::string path = (std::filesystem::path(dir) / name).string();
    std::ofstream f(path);
    f << content;
    return path;
}

// lib 模块：User 实现 Cmp + 方法 where { Self impl Cmp } + 带泛型约束的函数
constexpr const char* kWhereLibSrc =
    "pub interface Cmp { cmp(other: int) -> int }\n"
    "pub type User = { v: int }\n"
    "pub fun (self User impl Cmp) cmp(other: int) -> int { return 0 }\n"
    "pub fun (self User) m() where { Self impl Cmp } { }\n"
    "pub fun need(a: <T>) -> T where { T impl Comparable } { return a }\n";

} // namespace

// W16a：本模块回归——`Self impl Cmp` 的方法 where 在声明期通过，调用点不误报
TEST(sema_where, w16a_local_self_bound_method_call_passes) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " fun (self User) mm() where { Self impl Cmp } { }"
                      " fun caller() { let u: User = { v = 1 }; u.mm() }",
                  diag);
    EXPECT_NO_ERRORS(diag);
}

// W16b：跨模块——lib 导出 `type User impl Cmp` + `fun (self User) m() where { Self impl Cmp }`，
// 主模块 import 后调用 `u.m()` 不报错（MethodSig.where 随导入表带走且不误报）
TEST(sema_where, w16b_cross_module_self_bound_method_passes) {
    auto dir = whereModTempDir();
    writeWhereMod(dir, "llib.aura", kWhereLibSrc);
    std::string entry = writeWhereMod(dir, "main.aura",
        "import \"llib.aura\" as lib\n"
        "fun main(io: Io) { let u: lib.User = { v = 1 }; u.m() }\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_TRUE(ok);
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// W16c：跨模块——lib 导出的函数带 `where { T impl Comparable }`，主模块用不满足约束的
// `Point` 调用 ⇒ 报 `does not implement 'Comparable'`。判别点：只有 `FuncExport.where`
// 真的在 extractExports 填值并随 importFuncSymbol 带过来，才会触发这条诊断。
TEST(sema_where, w16c_cross_module_function_where_violation) {
    auto dir = whereModTempDir();
    writeWhereMod(dir, "llib.aura", kWhereLibSrc);
    std::string entry = writeWhereMod(dir, "main.aura",
        "import \"llib.aura\" as lib\n"
        "type Point = { x: int }\n"
        "fun main(io: Io) { let p: Point = { x = 1 }; let r = lib.need(p) }\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    std::filesystem::remove_all(dir);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "does not implement 'Comparable'");
}

// ============================================================
// feature-21 Phase 8（B8/F26）：跨模块 where 的 T47 / T50b
// ============================================================

// T47（= change.md §3.7 的 T47）：跨模块**函数** where —— 依赖模块的
// `fun need<T> where { T impl Cmp }` 在导入方用不满足约束的 Point 调用 ⇒ 诊断命中。
TEST(sema_where, t47_cross_module_function_where_violation) {
    auto dir = whereModTempDir();
    writeWhereMod(dir, "llib.aura",
        "pub interface Cmp { cmp(other: int) -> int }\n"
        "pub type User = { v: int }\n"
        "pub fun (self User impl Cmp) cmp(other: int) -> int { return 0 }\n"
        "pub fun need(a: <T>) -> T where { T impl Cmp } { return a }\n");
    std::string entry = writeWhereMod(dir, "main.aura",
        "import \"llib.aura\" as lib\n"
        "type Point = { x: int }\n"
        "fun main(io: Io) { let p: Point = { x = 1 }; let r = lib.need(p) }\n");
    DiagnosticEngine diag;
    const bool ok = analyzeFile(entry, diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "does not implement 'Cmp'");
    // 正向（6.4 的 `impls` 导出链判别）：lib.User 的 `impl Cmp` 随导出表带回，
    // 导入方 `lib.need(lib.User)` 必须通过——不导出 impl 时这里会误报。
    std::string okEntry = writeWhereMod(dir, "main_ok.aura",
        "import \"llib.aura\" as lib\n"
        "fun main(io: Io) { let u: lib.User = { v = 1 }; let r = lib.need(u) }\n");
    {
        DiagnosticEngine okDiag;
        const bool ok2 = analyzeFile(okEntry, okDiag);
        EXPECT_TRUE(ok2);
        if (okDiag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(okDiag));
    }
    std::filesystem::remove_all(dir);
}

// T50b（= change.md §3.7 的 T50b）：跨模块泛型 **type** 的 where（`typeWhere`）——
// 正向：int 满足内置 Comparable ⇒ 通过；负向：Q 无 impl ⇒ 诊断命中。
// 判别点：只有 `ModuleExports::typeWhere` 真的随导入带回 `sym.where`，负向才报。
TEST(sema_where, t50b_cross_module_generic_type_where) {
    auto dir = whereModTempDir();
    writeWhereMod(dir, "llib.aura",
        "pub type Grid<T> where { T impl Comparable<T> } = { item: T }\n");
    std::string okEntry = writeWhereMod(dir, "main_ok.aura",
        "import \"llib.aura\" as lib\n"
        "fun f(g: lib.Grid<int>) { }\n");
    {
        DiagnosticEngine diag;
        const bool ok = analyzeFile(okEntry, diag);
        EXPECT_TRUE(ok);
        if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    }
    std::string badEntry = writeWhereMod(dir, "main_bad.aura",
        "import \"llib.aura\" as lib\n"
        "type Q = { z: int }\n"
        "fun f(g: lib.Grid<Q>) { }\n");
    {
        DiagnosticEngine diag;
        const bool ok = analyzeFile(badEntry, diag);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "does not implement 'Comparable'");
    }
    std::filesystem::remove_all(dir);
}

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
// —— 裸名匹配（已知降级）⇒ 固化「通过」行为（精确实参比较留 Phase 8）
TEST(sema_where, w13b_bare_name_match_is_known_degradation) {
    DiagnosticEngine diag;
    analyzeSource(std::string(kPrelude) +
                      " type S = { v: int }"
                      " fun (self S impl Iterator<string>) next() -> Optional<string> { return none() }"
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
    ct::DeclIndex index;
    index.addModule(kComptimeModule, *prog);
    ct::TypeIndex typeIndex;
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

// W15b：防御用例——`let m: Callable = make_mapper()` 的**标注**形态。
// 实测：`callableOriginsFromType`（SemTypeUtils.cpp）对「含未绑定泛型的 FuncSemType」
// 返回空 origins ⇒ CallableSemType 变 erased，调用点走 inferCallableCall 的 erased 分支，
// 报既有文案 `cannot infer result of erased 'Callable' call`。
// ⇒ B″ 的 where 在该形态下**不可达**（W15 因此必须用无标注的 `let m = make_mapper()`）。
TEST(sema_where, w15b_callable_annotation_erases_where) {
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
    EXPECT_EQ(diag.errorCount(), 1);   // erased 边界只报 1 条
    EXPECT_DIAG_CONTAINS(diag, "erased 'Callable' call");
    // B″ 的 where 文案不应出现（该形态下 where 不可达，见上方注释）
    EXPECT_FALSE(hasErrorContaining(diag, "does not implement"));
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

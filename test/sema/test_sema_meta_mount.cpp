// ============================================================
// test_sema_meta_mount.cpp — feature-21 Phase 4a：`#type` 挂载 + 元数据校验
//
// 权威：change.md §6.1（driver 骨架 `change.md:888-923`）、§6.2（A1–A11，`:925-943`）
// 简报：scripts/s4_p4b_test_brief.md（任务 #1 / #2）
//
// 口径：
//   · 走**完整管线**（与 `src/main.cpp:155-210` 同序），不用 `analyzeSource` 单调用：
//       parse
//       → `#const` 展开（`CompilationDriver::expandSingleFile`，A7/B8 依赖）
//       → `ct::DeclIndex.addModule` + `ct::MetaRegistry.addModule`
//       → `ct::EvalPass(meta).setMetaDeps + runMetadata`   （A 默认值 + B 挂载表）
//       → `ct::EvalPass(expr).setMetaDeps + runExpressions`（C 回写 + 运行期守卫）
//       → `SemAnalyzer::setMetaContext` + `analyze`        （字段精确校验）
//     ⚠️ 不含 ExpandConst 就测不出 A7（`#const` 引用在 EvalPass 里是残留节点）。
//   · 诊断只按**子串**匹配（不断言总条数，避免随实现细节翻红）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "Module/CompilationDriver.h"
#include "Sema/SemAnalyzer.h"

#include <string>
#include <vector>

using namespace Aura;
using namespace aura_test;

namespace {

// 与 main.cpp 单文件入口一致：模块路径写在调用侧，注册/查询同键。
constexpr const char* kModule = "a.aura";

std::string allErrorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

#define EXPECT_DIAG_CONTAINS(diag, sub)                                       \
    do {                                                                     \
        if (!aura_test::hasErrorContaining((diag), (sub))) {                  \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("missing substring \"") + (sub) + "\" in: " +     \
                    allErrorsOf(diag));                                      \
        }                                                                    \
    } while (0)

// ============================================================
// 完整管线 driver（change.md §6.1 + `#const` 展开）
// 返回 true = 全流程无错误；false 时诊断已在 diag（由用例断言子串）。
// ============================================================
bool runMetaPipeline(const std::string& src, DiagnosticEngine& diag) {
    auto prog = parseSource(src, diag);
    if (!prog) return false;

    // feature-21 Phase 2 §3.7.1：`#const` 展开必须在 MetaRegistry / EvalPass **之前**
    // （main.cpp:155-165）。否则 `#CFG` / `#P` 在 Evaluator 里是未展开的 MetaValueRefExpr。
    {
        ModuleManager mgr(diag);
        CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*prog, kModule, mgr)) return false;
    }

    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls），三索引 setContext。
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kModule, *prog);

    // feature-21 Phase 4a §3.1：DeclIndex + MetaRegistry（同模块路径）
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    ct::MetaRegistry reg;
    bindCtIndexes(xmod, index, typeIndex, reg);
    index.addModule(kModule, *prog);
    typeIndex.addModule(kModule, *prog);
    ct::MountTable mounts;
    {
        std::vector<std::string> errors;
        reg.addModule(kModule, *prog, errors);
        for (const auto& e : errors) diag.error(0, 0, e);
        if (!errors.empty()) return false;
    }

    // A（`#type` 默认值）+ B（挂载表收集）
    ct::EvalPass meta(diag, index, kModule);
    meta.setMetaDeps(&reg, &mounts);
    if (!meta.runMetadata(*prog)) return false;
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后、Annotate/C/Sema 之前）。
    if (!meta.evaluatePredicatesForModule(kModule)) return false;

    // C（表达式位求值回写 + 编译期专属值守卫）
    ct::EvalPass expr(diag, index, kModule);
    expr.setMetaDeps(&reg, &mounts);
    if (!expr.runExpressions(*prog)) return false;

    // Sema 侧只读消费挂载表（字段精确校验 / `#where` / 注解器）
    SemAnalyzer sema(diag);
    sema.setMetaContext(&reg, &mounts, kModule);
    return sema.analyze(*prog);
}

} // namespace

// ============================================================
// A1：基本挂载（string 字段）
// ============================================================
TEST(SemaMetaMount, A1MountBasic) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Tag = { name: string }\n"
        "#Tag{ name = \"x\" }\n"
        "fun f() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// A2：方法挂载 + 默认值字段（priority 走 defaultExpr）
// ============================================================
TEST(SemaMetaMount, A2MountOnMethodWithDefault) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type P = { x: int }\n"
        "#type Ev = { event: string, priority: int = 0 }\n"
        "#Ev{ event = \"J\" }\n"
        "fun (self P) g() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// A3：同一声明上多个空字段 `#type` 挂载（互不干扰）
// ============================================================
TEST(SemaMetaMount, A3TwoEmptyMounts) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type A = { }\n"
        "#type B = { }\n"
        "#A{}\n"
        "#B{}\n"
        "fun f() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// A4a：未知字段
// ============================================================
TEST(SemaMetaMount, A4aUnknownField) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Ev = { event: string, priority: int = 0 }\n"
        "#Ev{ nope = 1 }\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "unknown field 'nope'");
}

// ============================================================
// A4b：缺必填字段
// ============================================================
TEST(SemaMetaMount, A4bMissingField) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Ev = { event: string, priority: int = 0 }\n"
        "#Ev{ }\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "missing field 'event'");
}

// ============================================================
// A4c：字段类型不匹配（Sema 精确校验）
// ============================================================
TEST(SemaMetaMount, A4cFieldTypeMismatch) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Ev = { event: string, priority: int = 0 }\n"
        "#Ev{ event = 1 }\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "type mismatch");
    EXPECT_DIAG_CONTAINS(diag, "field 'event'");
}

// ============================================================
// A5：同一 `#type` 在同一声明上重复挂载
// ============================================================
TEST(SemaMetaMount, A5MountedTwice) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Ev = { event: string, priority: int = 0 }\n"
        "#Ev{ event = \"J\" }\n"
        "#Ev{ event = \"J\" }\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "mounted twice");
}

// ============================================================
// A6：编译期构造出现在运行期表达式位（统一文案）
// 说明：用例体放进 `fun f()` —— Aura 不允许模块级 `let`（Sema 会先报
//       "module-level 'let' declarations are not supported"，掩盖本用例要测的守卫）。
// ============================================================
TEST(SemaMetaMount, A6RuntimeBindingRejected) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Ev = { event: string, priority: int = 0 }\n"
        "fun f() { let x = #Ev{ event = \"J\" } }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "cannot be used in runtime code");
    EXPECT_DIAG_CONTAINS(diag, "compile-time type 'Ev'");
}

// ============================================================
// A6b：`#{...}` 内合法（构造 + 取字段 → 运行期 string）
// ============================================================
TEST(SemaMetaMount, A6bInsideEvalBlockIsLegal) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Ev = { event: string, priority: int = 0 }\n"
        "fun f() { let y = #{ let x = #Ev{ event = \"J\" }; return x.event } }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// A7：`#const` 引用 `#type` 构造字段（`#CFG.event`）+ `#(#P)`
// ============================================================
TEST(SemaMetaMount, A7ConstRefOfMetaField) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Ev = { event: string, priority: int = 0 }\n"
        "#const CFG = #Ev{ event = \"J\" }\n"
        "#const P = #CFG.event\n"
        "fun f() { let p = #(#P) }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// A8：带 `#where` 的 `#type` 声明本身合法（未挂载 ⇒ 不校验）
// ============================================================
TEST(SemaMetaMount, A8WhereDeclAloneIsLegal) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type X #where { fun } = { }\n"
        "fun f() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// A8b：带 `#where` 的 `#type` 被挂载 ⇒ Phase 5 已实现（W7 同义：目标无界 ⇒ 通过）
//   2026-11-24（P5-2）：原断言 "'#where' validation is not implemented yet (Phase 5)"
//   随 P5-2 落地而失效，改为断言挂载校验通过（与 §11.1 W7 语义一致）
// ============================================================
TEST(SemaMetaMount, A8bWhereMountAccepted) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type X #where { fun } = { }\n"
        "#X{}\n"
        "fun f() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// A9：注解器（`#fun` 前缀调用）⇒ Phase 6 起由 AnnotatePass 处理，
//     EvalPass A/B 阶段只跳过、不再报 Phase 6 占位文案。
// ============================================================
TEST(SemaMetaMount, A9AnnotatorPrefixSkippedInEvalPass) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#fun ann() -> Code { }\n"
        "#ann()\n"
        "fun f() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_TRUE(allErrorsOf(diag).find("annotator metadata is not implemented yet") == std::string::npos);
}

// ============================================================
// A10：A 阶段（元数据默认值）禁止 `#reflect.collect`
// ============================================================
TEST(SemaMetaMount, A10CollectRejectedInMetadataPhase) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type X = { n: int = #reflect.collect(\"X\").len() }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag,
                         "'#reflect.collect' is not available while evaluating metadata");
}

// ============================================================
// A11：泛型 `#type` 的泛型字段跳过校验（本阶段无实例化）
// ============================================================
TEST(SemaMetaMount, A11GenericFieldSkipped) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Box<T> = { value: T }\n"
        "#Box{ value = 1 }\n"
        "fun f() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// bug-190（批 14）：`#type` 的**泛型** `where`（继承自 `Decl` 的 AND 约束）实例化校验。
//
// 修前：`Decl::where`（Stmt.h:417）**从未被任何消费者读取** —— 元数据挂载校验只查了
//   `MetaTypeDecl::mountWhere`（`#where`，OR，约束**挂载点**）。两个子句语义完全不同：
//     `where { T impl Cmp }`   ⇒ 约束**类型参数**（本组用例）
//     `#where { fun, method }` ⇒ 约束**能贴到哪些声明类别**（A 组既有用例）
// 修法：两条路径（显式 `<...>` / 推断）汇到 `checkMetaTypeWhere`，判定复用 `evaluateWhere`。
// 反控口径：**无 `where` 的 `#type` 行为逐字不变**（A11 即此项，已绿）。
// ============================================================

namespace {
// 公共前缀：两个接口 + 实现 Cmp 的 User / 未实现的 Point。
// `#type` 各用例自带（B5 需要不同的 where 形态）。
constexpr const char* kWherePrelude =
    "interface Cmp { cmp(other: int) -> int }\n"
    "interface Named { name() -> string }\n"
    "type User = { v: int }\n"
    "fun (self User impl Cmp) cmp(other: int) -> int { return 0 }\n"
    "type Point = { x: int }\n";
} // namespace

// B1：推断路径 —— `#Container{ value = 5 }` 反推出 T=int，int 不实现 Cmp ⇒ 报
//     （修前编译通过；这条正是 bug-190 的原始正控形态）
TEST(SemaMetaMount, B1GenericMetaWhereRejectedOnInferPath) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        std::string(kWherePrelude) +
            "#type Container<T> where { T impl Cmp } = { value: T }\n"
            "#Container{ value = 5 }\n"
            "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "does not implement 'Cmp'");
}

// B2：显式路径 —— `#Container<Point>{ ... }` 走 `MetaConstructExpr::typeArgs` ⇒ 同一处报，
//     且**恰好 1 条**（红线 #2：显式/推断两条路径不得各报一次）
TEST(SemaMetaMount, B2GenericMetaWhereRejectedOnExplicitPath) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        std::string(kWherePrelude) +
            "#type Container<T> where { T impl Cmp } = { value: T }\n"
            "#Container<Point>{ value = Point{ x = 1 } }\n"
            "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "'Point' does not implement 'Cmp'");
    if (diag.errorCount() != 1)
        aura_test::fail(__FILE__, __LINE__,
                        "explicit path must report exactly 1 diagnostic, got " +
                            std::to_string(diag.errorCount()) + ": " + allErrorsOf(diag));
}

// B3：显式路径通过 —— User 实现了 Cmp ⇒ 不报
TEST(SemaMetaMount, B3GenericMetaWhereExplicitPathPasses) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        std::string(kWherePrelude) +
            "#type Container<T> where { T impl Cmp } = { value: T }\n"
            "#Container<User>{ value = User{ v = 1 } }\n"
            "fun f() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// B4：推断路径通过（**具名** record 字面量）—— `Thing{...}` 的 `Value::s` 非空才反推得出；
//     匿名 `{ ... }` 的 `typeName` 为空 ⇒ 推不出 ⇒ 放行（边界见 bug-190 笔记 §7）
TEST(SemaMetaMount, B4GenericMetaWhereInferPathPassesOnNamedRecord) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        std::string(kWherePrelude) +
            "#type Container<T> where { T impl Cmp } = { value: T }\n"
            "#Container{ value = User{ v = 1 } }\n"
            "fun f() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// B5：多界包 `T : {impl Cmp, impl Named}` 对 int **两个界都失败** ⇒ 仍只报 1 条。
//     判别力：`evaluateBound` 的 Pack 分支**不短路**（`ok = f(sub) && ok`），若整包
//     quiet=false 重放会报 2 条 ⇒ 本用例锁死「递归下潜到第一个失败叶界」的写法。
TEST(SemaMetaMount, B5GenericMetaWherePackReportsSingleDiagnostic) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        std::string(kWherePrelude) +
            "#type Two<T> where { T : {impl Cmp, impl Named} } = { value: T }\n"
            "#Two{ value = 5 }\n"
            "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    if (diag.errorCount() != 1)
        aura_test::fail(__FILE__, __LINE__,
                        "pack with two failing bounds must report exactly 1 diagnostic, got " +
                            std::to_string(diag.errorCount()) + ": " + allErrorsOf(diag));
}

// ============================================================
// test_by_predicate.cpp — feature-21 Phase 5c · 5c-5：`by #f` 挂载谓词（X1–X7）
//
// 权威：change.md §8（`change.md:526-536`）；简报 scripts/f21_p5c_5_brief.md
// 依据实现：change.md §3（Target/ParamSpec/Metadata/Config）、§5（EvalPass 两段式）、
//           §6（MetaMountChecker 消费 ByResult）。
//
// 口径：
//   · driver 照抄 test/sema/test_sema_meta_mount.cpp 的 runMetaPipeline（与
//     `src/main.cpp` 单文件入口同序）：
//       parse
//       → `#const` 展开（CompilationDriver::expandSingleFile）
//       → ct::DeclIndex.addModule + ct::MetaRegistry.addModule + ct::TypeIndex.addModule
//       → ct::EvalPass(meta).setMetaDeps + setTypeIndex + runMetadata  （A 默认值 + B 挂载表 + `by #f` 求值）
//       → ct::EvalPass(expr).setMetaDeps + setTypeIndex + runExpressions（C 回写 + 运行期守卫）
//       → SemAnalyzer::setMetaContext + analyze                 （字段校验 + `#where` 消费 ByResult）
//   · 诊断只按**子串**匹配（不断言总条数，避免随实现细节翻红）；
//   · `#reflect.metadata()` 是编译期内置，用例**不需要** `import reflect`；
//   · 模块级 `let` 不合法，本文件用例不写模块级 `let`；
//   · 挂载在方法上时 receiver 类型必须有 `type P = { ... }` 定义（否则先撞 Sema undefined type）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "CompileTime/TypeIndex.h"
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
// 完整管线 driver（change.md §6.1 driver 骨架 + `#const` 展开；与测试文件
// test/sema/test_sema_meta_mount.cpp:57-96 的 runMetaPipeline 同款）
// 返回 true = 全流程无错误；false 时诊断已在 diag（由用例断言子串）。
// ============================================================
bool runMetaPipeline(const std::string& src, DiagnosticEngine& diag) {
    auto prog = parseSource(src, diag);
    if (!prog) return false;

    // feature-21 Phase 2 §3.7.1：`#const` 展开必须在 MetaRegistry / EvalPass **之前**。
    {
        ModuleManager mgr(diag);
        CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*prog, kModule, mgr)) return false;
    }

    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls），三索引 setContext 后
    //   可见性/typeId 都走同一实现（与 main.cpp 单文件同序）。
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kModule, *prog);

    // feature-21 Phase 4a §3.1：DeclIndex + MetaRegistry（同模块路径）
    ct::DeclIndex index;
    // feature-21 Phase 5 §7（P5-8a）：类型索引 —— `#reflect.type(#T)` 依赖它（main.cpp:189-216）。
    // 必须在 EvalPass **之前**建好并注入，否则 X7 的 `#reflect.type(#Player)` 会报
    // `unknown type '#Player'`（4b driver 未注入、只测负例，故此处显式补齐）。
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

    // A（`#type` 默认值）+ B（挂载表收集 + 5c 的 `by #f` 谓词求值）
    ct::EvalPass meta(diag, index, kModule);
    meta.setMetaDeps(&reg, &mounts);
    meta.setTypeIndex(&typeIndex);
    if (!meta.runMetadata(*prog)) return false;
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后、Annotate/C/Sema 之前）。
    if (!meta.evaluatePredicatesForModule(kModule)) return false;

    // C（表达式位求值回写 + 编译期专属值守卫）
    ct::EvalPass expr(diag, index, kModule);
    expr.setMetaDeps(&reg, &mounts);
    expr.setTypeIndex(&typeIndex);
    if (!expr.runExpressions(*prog)) return false;

    // Sema 侧只读消费挂载表（字段精确校验 / `#where`：By 分支读 ByResult）
    SemAnalyzer sema(diag);
    sema.setMetaContext(&reg, &mounts, kModule);
    return sema.analyze(*prog);
}

} // namespace

// ============================================================
// X1：谓词通过（B6：无标注参数 ⇒ ParamSpec.type = "?"/unknown/0，仍在列表里）
// `t.params.len() <= 3` 对 2 参数方法成立。
// ============================================================
TEST(Phase5cByPredicate, X1PredicatePassesWithTwoParams) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type P = { x: int }\n"
        "#fun small_params(t: #reflect.Target) -> bool { return t.params.len() <= 3 }\n"
        "#type H #where { method : by #small_params } = { }\n"
        "#H{}\n"
        "fun (self P) m(a, b) { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// X2：同一谓词对 4 参数方法返回 false ⇒ 一条拼接诊断
// ============================================================
TEST(Phase5cByPredicate, X2PredicateRejectsFourParams) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type P = { x: int }\n"
        "#fun small_params(t: #reflect.Target) -> bool { return t.params.len() <= 3 }\n"
        "#type H #where { method : by #small_params } = { }\n"
        "#H{}\n"
        "fun (self P) m(a, b, c, d) { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag,
        "metadata 'H' cannot be mounted here: 'by #small_params' predicate returned false");
}

// ============================================================
// X3：Target.name = "P.m"（B5）⇒ 挂 P.m 通过；挂 P.n 失败
// ============================================================
TEST(Phase5cByPredicate, X3NameMatchesPMThenRejectsPN) {
    {
        DiagnosticEngine diag;
        const bool ok = runMetaPipeline(
            "type P = { x: int }\n"
            "#fun named(t: #reflect.Target) -> bool { return t.name == \"P.m\" }\n"
            "#type H #where { method : by #named } = { }\n"
            "#H{}\n"
            "fun (self P) m() { }\n",
            diag);
        EXPECT_TRUE(ok);
        EXPECT_FALSE(diag.hasErrors());
        if (!ok) aura_test::fail(__FILE__, __LINE__, "pass-branch diag: " + allErrorsOf(diag));
    }
    {
        DiagnosticEngine diag;
        const bool ok = runMetaPipeline(
            "type P = { x: int }\n"
            "#fun named(t: #reflect.Target) -> bool { return t.name == \"P.m\" }\n"
            "#type H #where { method : by #named } = { }\n"
            "#H{}\n"
            "fun (self P) n() { }\n",
            diag);
        EXPECT_FALSE(ok);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_DIAG_CONTAINS(diag,
            "metadata 'H' cannot be mounted here: 'by #named' predicate returned false");
    }
}

// ============================================================
// X4：谓词返回 int（不是 bool）⇒ F1 唯一 bool 校验文案
// ============================================================
TEST(Phase5cByPredicate, X4NonBoolPredicateRejected) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type P = { x: int }\n"
        "#fun bad(t: #reflect.Target) -> int { return 1 }\n"
        "#type H #where { method : by #bad } = { }\n"
        "#H{}\n"
        "fun (self P) m() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag,
        "metadata 'H' cannot be mounted here: 'by #bad' predicate must return bool");
}

// ============================================================
// X5：ParamSpec.type.name() 驱动分支（m 通过 / m2 失败）
//      + `Optional<int>` 的 kind 为 "optional"（N18：parseTypeInfo 的 Record
//        fallback —— "Optional<int>" 落成 Record "Optional"，kindNameOfInfo 修正）
// ============================================================
TEST(Phase5cByPredicate, X5ParamTypeNameAndKind) {
    const char* kHasInt =
        "type P = { x: int }\n"
        "#fun has_int(t: #reflect.Target) -> bool {\n"
        "    for p in t.params {\n"
        "        if p.type.name() == \"int\" { return true }\n"
        "    }\n"
        "    return false\n"
        "}\n"
        "#type H #where { method : by #has_int } = { }\n"
        "#H{}\n";
    {
        // m(a: int) ⇒ 通过
        DiagnosticEngine diag;
        const bool ok = runMetaPipeline(
            std::string(kHasInt) + "fun (self P) m(a: int) { }\n", diag);
        EXPECT_TRUE(ok);
        EXPECT_FALSE(diag.hasErrors());
        if (!ok) aura_test::fail(__FILE__, __LINE__, "int-branch diag: " + allErrorsOf(diag));
    }
    {
        // m2(b: string) ⇒ 失败
        DiagnosticEngine diag;
        const bool ok = runMetaPipeline(
            std::string(kHasInt) + "fun (self P) m2(b: string) { }\n", diag);
        EXPECT_FALSE(ok);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_DIAG_CONTAINS(diag,
            "metadata 'H' cannot be mounted here: 'by #has_int' predicate returned false");
    }
    {
        // o(c: Optional<int>) ⇒ `p.type.kind() == "optional"`（N18）
        DiagnosticEngine diag;
        const bool ok = runMetaPipeline(
            "type P = { x: int }\n"
            "#fun has_optional(t: #reflect.Target) -> bool {\n"
            "    for p in t.params {\n"
            "        if p.type.kind() == \"optional\" { return true }\n"
            "    }\n"
            "    return false\n"
            "}\n"
            "#type Ho #where { method : by #has_optional } = { }\n"
            "#Ho{}\n"
            "fun (self P) o(c: Optional<int>) { }\n",
            diag);
        EXPECT_TRUE(ok);
        EXPECT_FALSE(diag.hasErrors());
        if (!ok) aura_test::fail(__FILE__, __LINE__, "optional-kind diag: " + allErrorsOf(diag));
    }
}

// ============================================================
// X6：`#reflect.metadata()` 读同一声明上的注解（`#Tag{ name = "p" }` 写在 `#H{}`
//      之前，同一方法 m）⇒ 通过；失败分支用**另一个方法** `n` + `#Tag{ name = "q" }`
//      （F11：同一方法上换 Tag 值会同时影响 H 自身记录的可见性，故必须换方法）
// ============================================================
TEST(Phase5cByPredicate, X6MetadataTagMatchOnMethod) {
    const char* kHasTag =
        "type P = { x: int }\n"
        "#fun has_tag(t: #reflect.Target) -> bool {\n"
        "    for m in #reflect.metadata() {\n"
        "        if m.annotator == \"Tag\" and m.config.get(\"name\") == \"p\" { return true }\n"
        "    }\n"
        "    return false\n"
        "}\n"
        "#type Tag = { name: string }\n"
        "#type H #where { method : by #has_tag } = { }\n";
    {
        // 方法 m：`#Tag{ name = "p" }` ⇒ 通过
        DiagnosticEngine diag;
        const bool ok = runMetaPipeline(
            std::string(kHasTag) +
                "#Tag{ name = \"p\" }\n"
                "#H{}\n"
                "fun (self P) m() { }\n",
            diag);
        EXPECT_TRUE(ok);
        EXPECT_FALSE(diag.hasErrors());
        if (!ok) aura_test::fail(__FILE__, __LINE__, "tag-p diag: " + allErrorsOf(diag));
    }
    {
        // 方法 n：`#Tag{ name = "q" }` ⇒ 失败
        DiagnosticEngine diag;
        const bool ok = runMetaPipeline(
            std::string(kHasTag) +
                "#Tag{ name = \"q\" }\n"
                "#H{}\n"
                "fun (self P) n() { }\n",
            diag);
        EXPECT_FALSE(ok);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_DIAG_CONTAINS(diag,
            "metadata 'H' cannot be mounted here: 'by #has_tag' predicate returned false");
    }
}

// ============================================================
// X7：`#reflect.type_of(#reflect.target()).name() == "reflect.Target"`（谓词上下文内）
//      + `#reflect.type_of(#reflect.type(#Player)).name() == "reflect.Type"`（F4：全局）
// ============================================================
TEST(Phase5cByPredicate, X7ReflectTargetAndTypeNames) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type P = { x: int }\n"
        "type Player = { hp: int }\n"
        "#fun is_target(t: #reflect.Target) -> bool {\n"
        "    return #reflect.type_of(#reflect.target()).name() == \"reflect.Target\"\n"
        "}\n"
        "#fun is_type(t: #reflect.Target) -> bool {\n"
        "    return #reflect.type_of(#reflect.type(#Player)).name() == \"reflect.Type\"\n"
        "}\n"
        "#type H1 #where { method : by #is_target } = { }\n"
        "#H1{}\n"
        "fun (self P) m1() { }\n"
        "#type H2 #where { method : by #is_type } = { }\n"
        "#H2{}\n"
        "fun (self P) m2() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// 批 F（F8 / BUG-C）：`#reflect.metadata()` 返回的是列表 [Metadata] —— 误用文案定向
// ============================================================
TEST(Phase5cByPredicate, MetadataDirectMemberDiagnostic) {
    // `#reflect.metadata().config`：旧文案 `'#' member access requires a compile-time record`
    //   会让人以为元数据不是 record；新文案明确指出返回列表、需先取元素。
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type P = { x: int }\n"
        "#fun has_tag(t: #reflect.Target) -> bool {\n"
        "    return #reflect.metadata().config.get(\"tag\") == \"ok\"\n"
        "}\n"
        "#type Tag = { tag: string }\n"
        "#type H #where { method : by #has_tag } = { }\n"
        "#Tag{ tag = \"ok\" }\n"
        "#H{}\n"
        "fun (self P) m() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "'#reflect.metadata()' returns a list [Metadata]"));
    EXPECT_TRUE(hasErrorContaining(diag, "take an element first"));
    // 旧误导文案不再出现
    EXPECT_FALSE(hasErrorContaining(diag, "member access requires a compile-time record"));
}

TEST(Phase5cByPredicate, MetadataVariableListMemberDiagnostic) {
    // `let ms = #reflect.metadata(); ms.config`：同族误用（普通成员访问路径）也给
    //   list-aware 文案，而不是只说 `field access requires a record value`
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type P = { x: int }\n"
        "#fun has_tag(t: #reflect.Target) -> bool {\n"
        "    let ms = #reflect.metadata()\n"
        "    return ms.config.get(\"tag\") == \"ok\"\n"
        "}\n"
        "#type Tag = { tag: string }\n"
        "#type H #where { method : by #has_tag } = { }\n"
        "#Tag{ tag = \"ok\" }\n"
        "#H{}\n"
        "fun (self P) m() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "this value is a list; take an element first"));
}

TEST(Phase5cByPredicate, MetadataTakeElementThenConfigWorks) {
    // 对照：先取元素（`ms[0].config`）仍正常（语义/返回类型未动）
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type P = { x: int }\n"
        "#fun has_tag(t: #reflect.Target) -> bool {\n"
        "    let ms = #reflect.metadata()\n"
        "    let c = ms[0].config\n"
        "    return true\n"
        "}\n"
        "#type Tag = { tag: string }\n"
        "#type H #where { method : by #has_tag } = { }\n"
        "#Tag{ tag = \"ok\" }\n"
        "#H{}\n"
        "fun (self P) m() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

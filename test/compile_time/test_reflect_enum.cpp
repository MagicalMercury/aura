// ============================================================
// test_reflect_enum.cpp — feature-21 Phase 8 · 阶段 0：`kind` = "enum"（T1–T4）
//
// 权威：change.md §2 阶段 0（5 处代码落点 + 1 处注释）与 §3.1 T1–T4；
//       简报 scripts/f21_p8_s0_brief.md。
//
// 口径（change.md §3.0 通道 A）：
//   · driver 照抄 test/compile_time/test_by_predicate.cpp:63-109 的 runMetaPipeline
//     （本文件各自一份，避免跨文件依赖）：
//       parse → CompilationDriver::expandSingleFile
//             → ct::DeclIndex / ct::TypeIndex / ct::MetaRegistry
//             → EvalPass(meta).setMetaDeps + setTypeIndex + runMetadata
//             → EvalPass(expr).setMetaDeps + setTypeIndex + runExpressions
//             → SemAnalyzer::setMetaContext + analyze
//   · 诊断只按**子串**匹配（不断言总条数，避免随实现细节翻红）；
//   · `#reflect.*` 是编译期内置，用例**不需要** `import reflect`；
//   · 模块级 `let` 不合法，本文件用例不写模块级 `let`。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "CodeGen/MetaCollect.h"
#include "CodeGen/MetaEmit.h"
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
// 完整管线 driver（change.md §3.0 通道 A；与 test_by_predicate.cpp:63-109 同款）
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

    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls），三索引 setContext。
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kModule, *prog);

    // feature-21 Phase 4a §3.1：DeclIndex + MetaRegistry（同模块路径）
    ct::DeclIndex index;
    // feature-21 Phase 5 §7（P5-8a）：类型索引 —— `#reflect.type(#T)` 依赖它。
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

    // A（`#type` 默认值）+ B（挂载表收集 + `by #f` 谓词求值）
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
// feature-21 P8 · 阶段 1（B1）：元数据表整表扩展（T7 / T8 / T9 / T9c）
//
// 驱动：`compileSource` 默认传 `NullMetadata`（不收集元数据）⇒ 本文件自带
//   `genWithMeta`（parse → Sema → CodeGenerator::generate + MetaCollector）。
//   ⚠️ `SemAnalyzer` 必须存活到 `generate` 返回（inferredType 指向其 typeStore_）。
// ============================================================
namespace {

struct MetaGenOut {
    Aura::CompileUnit unit;
    bool              ok = false;
};

MetaGenOut genWithMeta(const std::string& src, const std::string& sourcePath) {
    MetaGenOut out;
    DiagnosticEngine diag;
    auto prog = parseSource(src, diag);
    if (!prog) return out;
    ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    loadImportedBuiltins(mgr, *prog);
    SemAnalyzer sema(diag);
    (void)sema.analyze(*prog);
    if (diag.hasErrors()) return out;

    MetaCollector collector(sourcePath, "main", sourcePath);
    CodeGenConfig cfg;
    cfg.metaMode = CodeGenConfig::MetaMode::Inline;
    cfg.reflectUsed = true;
    CodeGenerator cg(diag);
    // feature-24 批 4：GenerateOptions + 单文件 self summary（统一 helper）
    out.unit = generateSingleFile(sema, *prog, cg, diag, "main", {}, "", cfg, sourcePath,
                                  MetadataSink::collect(collector));
    out.ok = !diag.hasErrors();
    return out;
}

// 从某个表段（`<marker>` 之后）按行抽首个字符串字面量（= 条目名）
std::vector<std::string> tableNames(const std::string& text, const std::string& marker) {
    std::vector<std::string> names;
    size_t p = text.find(marker);
    if (p == std::string::npos) return names;
    p = text.find('\n', p);
    while (p != std::string::npos) {
        const size_t e = text.find('\n', p + 1);
        const std::string line =
            text.substr(p + 1, (e == std::string::npos ? text.size() : e) - (p + 1));
        if (line.find("};") != std::string::npos) break;
        const size_t q1 = line.find('"');
        if (q1 != std::string::npos) {
            const size_t q2 = line.find('"', q1 + 1);
            if (q2 != std::string::npos) names.push_back(line.substr(q1 + 1, q2 - q1 - 1));
        }
        if (e == std::string::npos) break;
        p = e;
    }
    return names;
}

} // namespace

// ============================================================
// T7 —— 非泛型 record 的 `fieldCount > 0` 且内置标量字段的 `FieldInfo.type` 非空
// 意图：`kFieldTable` 真值 + P0-1（内置 4 标量可寻址）。
// ============================================================
TEST(Phase8MetaTables, T7FieldTableHasContent) {
    auto r = genWithMeta("type Point = { x: int, name: string }", "probe.aura");
    ASSERT_TRUE(r.ok);
    EXPECT_CONTAINS(r.unit.metaImpl,
        "\"x\", &kBuiltinInt, static_cast<uint32_t>(offsetof(Point, x)), false");
    EXPECT_CONTAINS(r.unit.metaImpl, "\"name\", &kBuiltinString");
    EXPECT_CONTAINS(r.unit.metaImpl, "kFieldCount   = 2");
    // 类型行必须指向字段段（不是 nullptr）
    EXPECT_CONTAINS(r.unit.metaImpl, "kFieldTable + 0, 2");
}

// ============================================================
// T8 —— fun 行 `paramCount > 0` 且内置标量形参的 `ParamInfo.type` 非空
// 意图：`kParamTable` 真值 + `kSymbolTable.params` 指向它。
// ============================================================
TEST(Phase8MetaTables, T8ParamTableAndSymbolParams) {
    auto r = genWithMeta("fun add(a: int, b: int) -> int { return a + b }", "probe.aura");
    ASSERT_TRUE(r.ok);
    EXPECT_CONTAINS(r.unit.metaImpl, "{ \"a\", &kBuiltinInt, false, false }");
    EXPECT_CONTAINS(r.unit.metaImpl, "kParamTable + 0, 2, &kBuiltinInt");
    EXPECT_CONTAINS(r.unit.metaImpl, "kParamCount   = 2");
}

// ============================================================
// T9 —— `kMethodTable` 逐条名字 = `"Point.move"` 形态、`owner` 指向类型、`methodCount` 正确
// 意图：每类型一段（防错序/串类型）；同时锁死 `kSymbolTable` 行序不变。
// ============================================================
TEST(Phase8MetaTables, T9MethodTableGroupedByOwner) {
    auto r = genWithMeta(
        "type Point = { x: int }\n"
        "fun (self Point) move(dx: int, dy: int) { }\n"
        "fun helper() { }\n"
        "fun (self Point) norm() -> int { return 0 }\n",
        "probe.aura");
    ASSERT_TRUE(r.ok);

    const std::vector<std::string> methodNames =
        tableNames(r.unit.metaImpl, "kMethodTable[] = {");
    ASSERT_EQ(methodNames.size(), 2u);
    EXPECT_EQ(methodNames[0], std::string("Point.move"));
    EXPECT_EQ(methodNames[1], std::string("Point.norm"));
    EXPECT_CONTAINS(r.unit.metaImpl, "kMethodCount   = 2");
    EXPECT_CONTAINS(r.unit.metaImpl, "kMethodTable + 0, 2");
    EXPECT_CONTAINS(r.unit.metaImpl, "SymbolKind::Method, &kTypeTable[0]");

    // kSymbolTable 不得重排：声明序 = Point.move / helper / Point.norm
    const std::vector<std::string> symNames =
        tableNames(r.unit.metaImpl, "kSymbolTable[] = {");
    ASSERT_EQ(symNames.size(), 3u);
    EXPECT_EQ(symNames[0], std::string("Point.move"));
    EXPECT_EQ(symNames[1], std::string("helper"));
    EXPECT_EQ(symNames[2], std::string("Point.norm"));
}

// ============================================================
// T9c —— 多文件 External 模式的表 TU 能编过（P0-新2 回归）
// 意图：`emitMetaImpl` 的 `#include "<stem>.aura.h"` + `<cstddef>` + pragma + offsetof 限定名。
// 说明：本节断言表文本；真 `aura.meta.cpp` 的 `g++ -fsyntax-only` 由 scripts 探针复核。
// ============================================================
TEST(Phase8MetaTables, T9cExternalMetaImplIncludesAndOffsetof) {
    MetaCollector aMod("a.aura", "aura_mod_a", "a");
    {
        MetaTypeRec t;
        t.name = "Point";
        t.kind = 1u;
        t.nsName = "aura_mod_a";
        t.auraQualifiedName = "a.Point";
        t.fields.push_back(FieldRec{"x", "int", false});
        aMod.collectType(t);

        MetaSymbolRec s;
        s.name = "fa";
        s.file = "a.aura";
        s.defLine = 1u;
        s.kind = 0;
        s.nsName = "aura_mod_a";
        (void)aMod.collectSymbol(s);
    }
    MetaCollector mainMod("main.aura", "aura_mod_main", "main");

    MetaMerger merger;
    merger.addModule(aMod);
    merger.addModule(mainMod);
    merger.finalize();

    const std::string impl = MetaEmit::emitMetaImpl(merger, false);
    EXPECT_CONTAINS(impl, "#include \"aura.meta.h\"");
    EXPECT_CONTAINS(impl, "#include <cstddef>");
    EXPECT_CONTAINS(impl, "#include \"a.aura.h\"");
    EXPECT_CONTAINS(impl, "#include \"main.aura.h\"");
    EXPECT_CONTAINS(impl, "#pragma GCC diagnostic push");
    EXPECT_CONTAINS(impl, "#pragma GCC diagnostic ignored \"-Winvalid-offsetof\"");
    EXPECT_CONTAINS(impl, "offsetof(aura_mod_a::Point, x)");
    EXPECT_CONTAINS(impl, "kFieldCount   = 1");
}

// ============================================================
// T1 —— `#reflect.type(#Color).kind() == "enum"`（落点 ④）
// 意图：TypeIndex 命中时按 `TypeDecl::type` 的 AST 形态（EnumTypeExpr）判 enum。
// ============================================================
TEST(Phase8ReflectEnum, T1CompileTimeTypeKindIsEnum) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "enum type Color = { Red, Green, Blue }\n"
        "#const K = #reflect.type(#Color).kind()\n"
        "#fun check() -> bool { return #reflect.type(#Color).kind() == \"enum\" }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// T2 —— `#reflect.type_of(<enum 值>).kind() == "enum"`（落点 ③）
// 意图：`evalReflectTypeOf` 的 `Value::Kind::Enum` 分支。
// 谓词必须为 true 才通过；kind 若是 "record" ⇒ 谓词 false ⇒ 挂载失败。
//
// ⚠️ 与 change.md §3.1 的偏差（实测裁定）：文档源码写
//    `#reflect.type_of(#reflect.type(#Color)).kind()`，但该表达式恒走
//    `evalReflectTypeOf` 的 **Record** 分支（`\x1freflect.Type` → "reflect.Type"，
//    既有回归 test_by_predicate.cpp 的 X7 已断言 name == "reflect.Type"）⇒ kind 恒为
//    "record"，逐字落地必报 `cannot be mounted here`（本批实测已验证）。
//    改用 `Color.Red`（`evalMember` 的 enum 变体路径 ⇒ `Value::Kind::Enum`）才真正覆盖落点 ③。
// ============================================================
TEST(Phase8ReflectEnum, T2TypeOfKindIsEnum) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "enum type Color = { Red }\n"
        "#type H #where { type : by #is_enum } = { }\n"
        "#fun is_enum(t: #reflect.Target) -> bool {\n"
        "    return #reflect.type_of(Color.Red).kind() == \"enum\"\n"
        "}\n"
        "#H{}\n"
        "enum type Color2 = { A }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// T3 —— `by #f` 谓词里按 `kind() == "enum"` 分支（判别力）
// 意图：编译期 kind 在谓词上下文（`#reflect.Target`）可用。
// 正例走落点 ④（`#reflect.type(#Color)`）；负例：把谓词里的 "enum" 改成 "record"
// ⇒ 挂载必须失败（证明谓词真的在评判 kind，而非恒 true）。
//
// ⚠️ 与 change.md §3.1 的偏差：文档说 T3 源码「同 T2」，但 T2 的逐字源码实测恒 false
//    （见 T2 注释）⇒ 若照抄则正例必红。改用落点 ④ 的 `#reflect.type(...)` 保持判别力。
// ============================================================
TEST(Phase8ReflectEnum, T3WherePredicateBranchesOnEnumKind) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "enum type Color = { Red }\n"
        "#type H #where { type : by #is_enum } = { }\n"
        "#fun is_enum(t: #reflect.Target) -> bool {\n"
        "    return #reflect.type(#Color).kind() == \"enum\"\n"
        "}\n"
        "#H{}\n"
        "enum type Color2 = { A }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    // 负例：谓词写 "record" ⇒ 谓词 false ⇒ 挂载被拒
    DiagnosticEngine neg;
    (void)runMetaPipeline(
        "enum type Color = { Red }\n"
        "#type H #where { type : by #is_enum } = { }\n"
        "#fun is_enum(t: #reflect.Target) -> bool {\n"
        "    return #reflect.type(#Color).kind() == \"record\"\n"
        "}\n"
        "#H{}\n"
        "enum type Color2 = { A }\n",
        neg);
    EXPECT_DIAG_CONTAINS(neg, "cannot be mounted here");
}

// ============================================================
// T4 —— `#reflect.type_info` 族（`#type` 视图的 kind）
// 意图：`#type` 合成记录仍是 "type"（bit10 优先），不能被 bit9 分支误伤。
//
// ⚠️ 与 change.md §3.1 的偏差：文档把 `#H{}` 放在文件末尾（`type P` 之后），实测报
//    `metadata construct must be followed by a declaration` ⇒ 把 `type P` 挪到 `#H{}` 之后
//    （语义相同：注解器挂到 type P 上）。
// ============================================================
TEST(Phase8ReflectEnum, T4TypeViewKindStaysType) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Tag = { name: string }\n"
        "#fun is_type(t: #reflect.Target) -> bool {\n"
        "    return #reflect.type(#Tag).kind() == \"type\"\n"
        "}\n"
        "#type H #where { type : by #is_type } = { }\n"
        "#H{}\n"
        "type P = { x: int }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// T7 —— `#reflect.Target.params[*].type.kind()` 对 enum 形参 == "enum"（落点 ②）
// 意图：`kindNameOfInfo` 的 `case K::Enum` 原先**不可达**（`parseTypeInfo` 一律 Record）；
//       阶段 0 收口后由 `TypeIndex` 判定 enum 名 ⇒ 该分支真正可达。
// 正例：`fun g(c: Color)` ⇒ `p.type.kind() == "enum"` ⇒ 挂载通过；
// 负例：`fun h(n: int)`   ⇒ 谓词 false ⇒ 挂载被拒（证明不是恒 true）。
// ============================================================
TEST(Phase8ReflectEnum, T7ParamSpecKindIsEnum) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "enum type Color = { Red }\n"
        "#type H #where { fun : by #p_is_enum } = { }\n"
        "#fun p_is_enum(t: #reflect.Target) -> bool {\n"
        "    for p in t.params {\n"
        "        if p.type.kind() == \"enum\" { return true }\n"
        "    }\n"
        "    return false\n"
        "}\n"
        "#H{}\n"
        "fun g(c: Color) { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    // 负例：int 形参 ⇒ `kind() == "enum"` 不成立 ⇒ 挂载被拒
    DiagnosticEngine neg;
    (void)runMetaPipeline(
        "enum type Color = { Red }\n"
        "#type H #where { fun : by #p_is_enum } = { }\n"
        "#fun p_is_enum(t: #reflect.Target) -> bool {\n"
        "    for p in t.params {\n"
        "        if p.type.kind() == \"enum\" { return true }\n"
        "    }\n"
        "    return false\n"
        "}\n"
        "#H{}\n"
        "fun h(n: int) { }\n",
        neg);
    EXPECT_DIAG_CONTAINS(neg, "cannot be mounted here");
}

// ============================================================
// feature-21 P8 · 阶段 4（B3 编译期方法，形态 5/6）：T45–T47
//
// 编号说明：change.md §3.5 原文写 T33–T35，但 T32–T44 已被阶段 3 占用（见简报）⇒ 顺延 T45–T47。
//
// ⚠️ 判别力设计（本批核心）：
//   `#fun probe()` 的体**不会**被 EvalPass 自动求值（`walkStmt` 对 `isComptimeDecl` 直接
//   return，见 `src/CompileTime/EvalPass.cpp:378`），所以 change.md 原文那种「只写一个
//   从未被调用的 `#fun probe()` + EXPECT_NO_ERRORS」**即使完全不修索引也全绿**——实测：
//   未实施 4.2 时该源码 aurac rc=0，而强制求值则报
//   `undefined method 'describe' on '\x1fmeta.Command'`（探针 `.tmpout/s4/probe_forced_eval.aura`）。
//   ⇒ 本文件三条用例统一改用 `#where { type : by #probe }` 包裹：`by #f` 谓词在
//     `EvalPass::evaluateMountPredicates` 里被真调用（且要求恰好 1 个形参，故 probe 带
//     `t: #reflect.Target`）；describe() 返回错值 ⇒ 谓词 false ⇒ 挂载被拒 ⇒ 测试变红。
// ============================================================

// ============================================================
// T45 —— `#Command{name="/x"}.describe()` 的编译期方法调用（形态 5/6）
// 意图：4.1/4.2（`#X` 接收者方法进 DeclIndex）+ 4.3（接收者 key 归一：`#Command`↔`Command`）
//       + 4.4（callMethodOn 把 `\x1fmeta.Command` 归一后查索引）。
// 判别力：正例差一个字符（"cmd:/WRONG"）⇒ 挂载必须被拒（谓词返回 false），
//         证明 describe() 真的被求值出 "cmd:/x"，而不是「查到方法就算过」。
// ============================================================
TEST(Phase8ReflectEnum, T45ComptimeMethodOnMetaConstruct) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Command = { name: string }\n"
        "fun (self #Command) describe() -> string { return \"cmd:\" + self.name }\n"
        "#fun probe(t: #reflect.Target) -> bool {\n"
        "    let c = #Command{ name = \"/x\" }\n"
        "    return c.describe() == \"cmd:/x\"\n"
        "}\n"
        "#type H #where { type : by #probe } = { }\n"
        "#H{}\n"
        "type P = { x: int }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    // 负例：返回串差一个字符 ⇒ describe() 必须被真求值才能判定为 false ⇒ 挂载被拒
    DiagnosticEngine neg;
    (void)runMetaPipeline(
        "#type Command = { name: string }\n"
        "fun (self #Command) describe() -> string { return \"cmd:\" + self.name }\n"
        "#fun probe(t: #reflect.Target) -> bool {\n"
        "    let c = #Command{ name = \"/x\" }\n"
        "    return c.describe() == \"cmd:/WRONG\"\n"
        "}\n"
        "#type H #where { type : by #probe } = { }\n"
        "#H{}\n"
        "type P = { x: int }\n",
        neg);
    EXPECT_DIAG_CONTAINS(neg, "predicate returned false");
}

// ============================================================
// T46 —— `#Command` 作局部存储 + 字段读取（`c.name`）
// 意图：4.2 之后编译期构造值（`\x1fmeta.Command`）作为普通 record 值存进 `let`，
//       其字段与 `#Command` 声明一致（evalMetaConstruct 既有语义，本批不回归）。
// 判别力：字段读取写错值（"/WRONG"）⇒ 谓词 false ⇒ 挂载被拒。
// ============================================================
TEST(Phase8ReflectEnum, T46MetaConstructStoredInLocal) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Command = { name: string }\n"
        "#fun probe(t: #reflect.Target) -> bool {\n"
        "    let c = #Command{ name = \"/y\" }\n"
        "    return c.name == \"/y\"\n"
        "}\n"
        "#type H #where { type : by #probe } = { }\n"
        "#H{}\n"
        "type P = { x: int }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    DiagnosticEngine neg;
    (void)runMetaPipeline(
        "#type Command = { name: string }\n"
        "#fun probe(t: #reflect.Target) -> bool {\n"
        "    let c = #Command{ name = \"/y\" }\n"
        "    return c.name == \"/WRONG\"\n"
        "}\n"
        "#type H #where { type : by #probe } = { }\n"
        "#H{}\n"
        "type P = { x: int }\n",
        neg);
    EXPECT_DIAG_CONTAINS(neg, "predicate returned false");
}

// ============================================================
// T47 —— 方法内 `self.name` + 在 `self` 上再调另一编译期方法
// 意图：`self` 绑定的就是 `\x1fmeta.Command` 值（`callMethod` 的 self 形参），
//       所以 `self.describe()` 的接收者归一（4.4）必须同样生效；
//       同时覆盖返回值继续参与运算（`c.describe().len() > 0`）。
// 判别力：`label()` 里拼串写错（"!" 缺失）⇒ 谓词 false ⇒ 挂载被拒；
//         若 `self.describe()` 未命中索引，会以「undefined method」直接失败。
// ============================================================
TEST(Phase8ReflectEnum, T47ComptimeMethodSelfFieldAndSelfCall) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "#type Command = { name: string }\n"
        "fun (self #Command) describe() -> string { return \"cmd:\" + self.name }\n"
        "fun (self #Command) label() -> string { return self.describe() + \"!\" }\n"
        "#fun probe(t: #reflect.Target) -> bool {\n"
        "    let c = #Command{ name = \"/z\" }\n"
        "    return c.describe().len() > 0 and c.label() == \"cmd:/z!\"\n"
        "}\n"
        "#type H #where { type : by #probe } = { }\n"
        "#H{}\n"
        "type P = { x: int }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    DiagnosticEngine neg;
    (void)runMetaPipeline(
        "#type Command = { name: string }\n"
        "fun (self #Command) describe() -> string { return \"cmd:\" + self.name }\n"
        "fun (self #Command) label() -> string { return self.describe() }\n"
        "#fun probe(t: #reflect.Target) -> bool {\n"
        "    let c = #Command{ name = \"/z\" }\n"
        "    return c.describe().len() > 0 and c.label() == \"cmd:/z!\"\n"
        "}\n"
        "#type H #where { type : by #probe } = { }\n"
        "#H{}\n"
        "type P = { x: int }\n",
        neg);
    EXPECT_DIAG_CONTAINS(neg, "predicate returned false");
}

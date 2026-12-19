// ============================================================
// test/compile_time/test_enum_variant.cpp — feature-21 Phase 8 · 阶段 3 产物面用例（T42–T44）
//
// 权威：change.md §2 阶段 3（3.4 / 3.5 / 3.6）+ scripts/f21_p8_s3_brief.md §四；
//       D5（reflectUsed 门控零成本）/ D6（跨模块单表 + 声明模块产行）/ D11（auraName 列）。
//
// 口径（产物断言；与 test/compile_time/test_reflect_enum.cpp 的 genWithMeta 同款）：
//   parse → Sema → CodeGenerator::generate（Inline 模式 + MetaCollector）。
//   ⚠️ 不跑 g++：产物文本由 `example/` 端到端探针复核（本批 §5 的探针矩阵）。
//   ⚠️ 编号从 **T32** 起：T21–T31 已被阶段 2 的补批占用（简报 §四）——本文件用 T42–T44。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "CodeGen/MetaCollect.h"
#include "CodeGen/MetaEmit.h"
#include "Module/ModuleManager.h"
#include "Sema/SemAnalyzer.h"

#include <string>

using namespace Aura;
using namespace aura_test;

namespace {

struct MetaGenOut {
    Aura::CompileUnit unit;
    bool              ok = false;
};

// 产物驱动：parse → Sema → CodeGen + MetaCollector（Inline 模式；nsName = "main"）
MetaGenOut genWithMeta(const std::string& src, const std::string& sourcePath,
                       bool reflectUsed = true) {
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
    cfg.reflectUsed = reflectUsed;
    CodeGenerator cg(diag);
    // feature-24 批 4：GenerateOptions + 单文件 self summary（统一 helper）
    out.unit = generateSingleFile(sema, *prog, cg, diag, "main", {}, "", cfg, sourcePath,
                                  MetadataSink::collect(collector));
    out.ok = !diag.hasErrors();
    return out;
}

} // namespace

// ============================================================
// T42 —— D5 门控 + 形态 1 行形态 + D11 列（同一产物的渲染面）
// 意图：reflectUsed=true ⇒ 变体表存在（tag = intValue、kind 0、`LL` 后缀）；
//       reflectUsed=false ⇒ **整段不发射**（零成本红线）。
// ============================================================
TEST(Phase8EnumVariant, T42TableEmittedUnderReflectGate) {
    auto r = genWithMeta("enum type Color = { Red, Green }", "probe.aura", true);
    ASSERT_TRUE(r.ok);
    EXPECT_CONTAINS(r.unit.metaImpl, "const VariantInfo kEnumVariantTable[] = {");
    EXPECT_CONTAINS(r.unit.metaImpl, "{ \"Color\", \"Red\", 0u, 0u, 0LL, nullptr, nullptr }");
    EXPECT_CONTAINS(r.unit.metaImpl, "{ \"Color\", \"Green\", 1u, 0u, 0LL, nullptr, nullptr }");
    EXPECT_CONTAINS(r.unit.metaImpl, "kEnumVariantCount   = 2");
    // D11：kTypeTable 行的第 10 列 = Aura 限定名（文件 stem + "." + 类型名）
    // feature-24 批 7（D5）：第 11 列 = 统一 typeId（builtin 固定序占 1..5 ⇒ 用户首个类型 Color = 6）
    EXPECT_CONTAINS(r.unit.metaImpl,
        "\"Color\", static_cast<uint32_t>(TypeKindBits::Enum), nullptr, nullptr, 0, nullptr, 0, nullptr, 0, \"probe.Color\", 6u }");

    // D5：无 reflect（且无注解）⇒ 产物里没有变体表的任何痕迹
    auto nr = genWithMeta("enum type Color = { Red, Green }", "probe.aura", false);
    ASSERT_TRUE(nr.ok);
    EXPECT_NOT_CONTAINS(nr.unit.metaImpl, "kEnumVariantTable");
    EXPECT_NOT_CONTAINS(nr.unit.metaImpl, "kEnumVariantCount");
}

// ============================================================
// T43 —— 3.5：`_valgetter_<V>` 产物（string + record 两个指针类）
// 意图：getter 复用 `_val_*`（不重写取值逻辑）；表里取址与声明/定义**同源**（kind 3）。
// ============================================================
TEST(Phase8EnumVariant, T43ValgetterEmittedForStringAndRecord) {
    auto r = genWithMeta(
        "type Pt = { x: int }\n"
        "enum type Msg<string> = { hi = \"HI\" }\n"
        "enum type Wrap<Pt> = { at = Pt { x = 1 } }\n",
        "probe.aura", true);
    ASSERT_TRUE(r.ok);

    // h（壳内声明）
    EXPECT_CONTAINS(r.unit.header, "static const void* _valgetter_hi();");
    EXPECT_CONTAINS(r.unit.header, "static const void* _valgetter_at();");
    // cpp（复用 _val_*，只做 const void* 转型）
    EXPECT_CONTAINS(r.unit.impl, "const void* Msg::_valgetter_hi()");
    EXPECT_CONTAINS(r.unit.impl, "return static_cast<const void*>(Msg::_val_hi());");
    EXPECT_CONTAINS(r.unit.impl, "const void* Wrap::_valgetter_at()");
    EXPECT_CONTAINS(r.unit.impl, "return static_cast<const void*>(Wrap::_val_at());");
    // 表行：kind 3 + getter 取址（单文件 nsName 空 ⇒ 裸 `<Shell>::_valgetter_<V>`）+ valueTypeName
    EXPECT_CONTAINS(r.unit.metaImpl,
        "{ \"Msg\", \"hi\", 0u, 3u, 0LL, &Msg::_valgetter_hi, \"string\" }");
    EXPECT_CONTAINS(r.unit.metaImpl,
        "{ \"Wrap\", \"at\", 0u, 3u, 0LL, &Wrap::_valgetter_at, \"Pt\" }");
    // 值语义的形态 2（另一 enum 壳）**不产 getter**（valueKind = 1、scalar 承载）
    auto v = genWithMeta(
        "enum type Color = { Red }\n"
        "enum type Slot<Color> = { empty = Color.Red }\n",
        "probe.aura", true);
    ASSERT_TRUE(v.ok);
    EXPECT_NOT_CONTAINS(v.unit.impl, "_valgetter_empty");
    EXPECT_CONTAINS(v.unit.metaImpl, "{ \"Slot\", \"empty\", 0u, 1u, ");
}

// ============================================================
// T44 —— D6：合并单表 + 行只来自声明模块（导入方不重复产行）
// 意图：`MetaMerger::allEnumVariants()` = addModule 序的并集；导入模块的 collector
//       在真实编译里恒空（收集面只遍历 `registeredTypes_`，F34）⇒ 表里恰 1 行。
// ============================================================
TEST(Phase8EnumVariant, T44CrossModuleRowsFromDeclModuleOnly) {
    MetaCollector declMod("a.aura", "aura_mod_a", "a");
    declMod.collectEnumVariant(EnumVariantRec{
        "Color", "Red", 0u, 0u, 0, std::string(), "aura_mod_a", std::string()});
    // 导入方：collector 里**没有** enum 变体记录（收集条件的 F34 结果）
    MetaCollector importMod("main.aura", "aura_mod_main", "main");

    MetaMerger merger;
    merger.addModule(declMod);
    merger.addModule(importMod);
    merger.finalize();

    const std::string impl = MetaEmit::emitMetaImpl(merger, true);
    EXPECT_CONTAINS(impl, "const VariantInfo kEnumVariantTable[] = {");
    EXPECT_CONTAINS(impl, "kEnumVariantCount   = 1");        // 只来自声明模块
    EXPECT_NOT_CONTAINS(impl, "kEnumVariantCount   = 2");
    EXPECT_CONTAINS(impl, "{ \"Color\", \"Red\", 0u, 0u, 0LL, nullptr, nullptr }");
    // D5 门控在多文件路径同样生效
    const std::string gated = MetaEmit::emitMetaImpl(merger, false);
    EXPECT_NOT_CONTAINS(gated, "kEnumVariantTable");
}

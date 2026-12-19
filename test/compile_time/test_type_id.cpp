// ============================================================
// test_type_id.cpp — feature-24 批 7（D5）：统一 typeId
//
// 覆盖：
//   · CT `#reflect.Type.id()` 与运行期 `TypeInfo.index` 同源（同一 typeId 分配点）：
//     builtin 固定序（interfaces → builtin → io）占 1..5，用户声明序从 6 起；
//   · `#reflect.type(#Comparable)` 可查（builtin:interfaces 进统一表；B15）；
//   · 运行期 `kTypeTable` 行尾第 11 列 = typeId（行下标 ≠ typeId）；
//   · 确定性：同输入重复运行结果一致；typeId 分配顺序 = entries 序 × 声明序。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include "CodeGen/CodeGen.h"
#include "CodeGen/MetaCollect.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "CompileTime/TypeIndex.h"
#include "Module/CompilationDriver.h"
#include "Sema/SemAnalyzer.h"

#include <cstdint>
#include <string>

using namespace Aura;
using namespace aura_test;

namespace {

constexpr const char* kModule = "a.aura";

std::string allErrorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

struct IdOut {
    std::int64_t k1 = -1;
    std::int64_t k2 = -1;
    std::int64_t k3 = -1;
    CompileUnit unit;
    bool ok = false;
};

// Aura 语法禁止模块级 let（Sema 校验）⇒ `let k1/k2/k3` 放在 `fun main(io: Io)` 体内，
// EvalPass C 阶段（runExpressions）同样遍历普通函数体并回写。
std::int64_t letIntInMain(const Program& p, const std::string& name) {
    for (const auto& d : p.decls) {
        const auto* fn = dynamic_cast<const FunDecl*>(d.get());
        if (!fn || fn->name != "main" || !fn->body) continue;
        for (const auto& s : fn->body->stmts) {
            const auto* ld = dynamic_cast<const LetDecl*>(s.get());
            if (!ld || ld->name != name) continue;
            const auto* il = dynamic_cast<const IntLiteral*>(ld->initializer.get());
            return il ? il->value : -1;
        }
    }
    return -1;
}

// 与 main.cpp 单文件同序：parse → #const 展开 → xmod（builtin + decls）→ 三索引接线
//   → EvalPass(runMetadata) → EvalPass(runExpressions) → 取 `let k1/k2/k3`
//   → Sema → Inline CodeGen（MetaCollector）产出 kTypeTable 文本。
IdOut runIdPipeline(const std::string& src, DiagnosticEngine& diag) {
    IdOut out;
    auto prog = parseSource(src, diag);
    if (!prog) return out;

    ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    loadImportedBuiltins(mgr, *prog);
    {
        CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*prog, kModule, mgr)) return out;
    }

    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kModule, *prog);
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    ct::MetaRegistry reg;
    bindCtIndexes(xmod, index, typeIndex, reg);
    index.addModule(kModule, *prog);
    typeIndex.addModule(kModule, *prog);
    {
        std::vector<std::string> errors;
        reg.addModule(kModule, *prog, errors);
        for (const auto& e : errors) diag.error(0, 0, e);
        if (!errors.empty()) return out;
    }

    ct::MountTable mounts;
    ct::EvalPass metaPass(diag, index, kModule);
    metaPass.setMetaDeps(&reg, &mounts);
    metaPass.setTypeIndex(&typeIndex);
    if (!metaPass.runMetadata(*prog)) return out;
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后、Annotate/C/Sema 之前）。
    if (!metaPass.evaluatePredicatesForModule(kModule)) return out;

    ct::EvalPass exprPass(diag, index, kModule);
    exprPass.setMetaDeps(&reg, &mounts);
    exprPass.setTypeIndex(&typeIndex);
    if (!exprPass.runExpressions(*prog)) return out;

    out.k1 = letIntInMain(*prog, "k1");
    out.k2 = letIntInMain(*prog, "k2");
    out.k3 = letIntInMain(*prog, "k3");

    SemAnalyzer sema(diag);
    sema.setMetaContext(&reg, &mounts, kModule);
    sema.setComptimeDeps(&index, &typeIndex, kModule);
    sema.setCrossModule(&xmod, kModule);
    if (!sema.analyze(*prog)) return out;
    if (diag.hasErrors()) return out;

    MetaCollector collector(kModule, "main", kModule);
    CodeGenerator cg(diag);
    CodeGenConfig cfg;
    cfg.metaMode = CodeGenConfig::MetaMode::Inline;
    cfg.reflectUsed = true;
    out.unit = generateSingleFileInXmod(sema, *prog, cg, diag, "main", {}, "", cfg,
                                        /*sourcePath=*/kModule,
                                        MetadataSink::collect(collector), xmod);
    out.ok = !diag.hasErrors();
    return out;
}

std::string rowContaining(const std::string& text, const std::string& needle) {
    const std::size_t pos = text.find(needle);
    if (pos == std::string::npos) return {};
    const std::size_t begin = text.rfind('\n', pos);
    const std::size_t end = text.find('\n', pos);
    return text.substr(begin == std::string::npos ? 0 : begin + 1,
                       end == std::string::npos ? std::string::npos : end - begin - 1);
}

} // namespace

// ============================================================
// CT Type.id() 与运行期 TypeInfo.index 同源
//   分配序：builtin:interfaces(1 Stringer,2 Comparable,3 Iterator)
//          → builtin:builtin(无类型) → builtin:io(4 `#type Io`,5 `type Io`)
//          → a.aura 声明序：Color(6) / Point(7) / #type Meta(8)
// ============================================================
TEST(CompileTimeTypeId, CtTypeIdMatchesRuntimeTypeInfoIndex) {
    DiagnosticEngine diag;
    const std::string src =
        "enum type Color = { Red, Green }\n"
        "type Point = { x: int }\n"
        "pub #type Meta = { v: int }\n"
        "fun main(io: Io) {\n"
        "    let k1 = #(#reflect.type(#Color).id())\n"
        "    let k2 = #(#reflect.type(#Point).id())\n"
        "    let k3 = #(#reflect.type(#Meta).id())\n"
        "}\n";
    const IdOut r = runIdPipeline(src, diag);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    ASSERT_TRUE(r.ok);

    EXPECT_EQ(r.k1, (std::int64_t)6);   // Color
    EXPECT_EQ(r.k2, (std::int64_t)7);   // Point
    EXPECT_EQ(r.k3, (std::int64_t)8);   // #type Meta

    // 运行期 kTypeTable 第 11 列（index）逐条等于 CT id（行下标 0/1/2 ≠ typeId）
    const std::string colorRow = rowContaining(r.unit.metaImpl, "\"Color\",");
    const std::string pointRow = rowContaining(r.unit.metaImpl, "\"Point\",");
    const std::string metaRow = rowContaining(r.unit.metaImpl, "TypeKindBits::CompileTime");
    ASSERT_TRUE(!colorRow.empty());
    ASSERT_TRUE(!pointRow.empty());
    ASSERT_TRUE(!metaRow.empty());
    EXPECT_TRUE(colorRow.find(", 6u },") != std::string::npos);
    EXPECT_TRUE(pointRow.find(", 7u },") != std::string::npos);
    EXPECT_TRUE(metaRow.find(", 8u },") != std::string::npos);
    // 类型表行数 = 3（Color/Point/#type Meta），且行序 = 声明收集序
    EXPECT_CONTAINS(r.unit.metaImpl, "kTypeCount     = 3");
}

// ============================================================
// `#reflect.type(#Comparable)` 可查（builtin:interfaces 进统一表；B15）
//   Stringer=1 / Comparable=2 / Iterator=3
// ============================================================
TEST(CompileTimeTypeId, BuiltinInterfacesReachableFromCt) {
    DiagnosticEngine diag;
    const std::string src =
        "fun main(io: Io) {\n"
        "    let k1 = #(#reflect.type(#Comparable).id())\n"
        "    let k2 = #(#reflect.type(#Stringer).id())\n"
        "    let k3 = #(#reflect.type(#Iterator).id())\n"
        "}\n";
    const IdOut r = runIdPipeline(src, diag);
    if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.k1, (std::int64_t)2);
    EXPECT_EQ(r.k2, (std::int64_t)1);
    EXPECT_EQ(r.k3, (std::int64_t)3);
}

// ============================================================
// `#type Io` 需 import io：不 import 时 `#reflect.type(#Io)` 未知；import io 后 id = 4（#type 优先）
// ============================================================
TEST(CompileTimeTypeId, BuiltinIoTypeIdRequiresImportIo) {
    {
        DiagnosticEngine diag;
        auto prog = parseSource(
            "fun main(io: Io) {\n"
            "    let k1 = #(#reflect.type(#Io).id())\n"
            "}\n", diag);
        ASSERT_TRUE(prog != nullptr);
        meta::CrossModuleContext xmod;
        initCtXmodSingle(xmod, kModule, *prog);
        ct::DeclIndex index;
        ct::TypeIndex typeIndex;
        ct::MetaRegistry reg;
        bindCtIndexes(xmod, index, typeIndex, reg);
        index.addModule(kModule, *prog);
        typeIndex.addModule(kModule, *prog);
        std::vector<std::string> errs;
        reg.addModule(kModule, *prog, errs);
        ct::MountTable mounts;
        ct::EvalPass pass(diag, index, kModule);
        pass.setMetaDeps(&reg, &mounts);
        pass.setTypeIndex(&typeIndex);
        const ct::EvalPassResult res = pass.run(*prog);
        EXPECT_FALSE(res.ok);
        EXPECT_TRUE(hasErrorContaining(diag, "unknown type '#Io'"));
    }
    {
        DiagnosticEngine diag;
        const std::string src =
            "import io\n"
            "fun main(io: Io) {\n"
            "    let k1 = #(#reflect.type(#Io).id())\n"
            "}\n";
        const IdOut r = runIdPipeline(src, diag);
        ASSERT_TRUE(r.ok);
        if (!r.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
        EXPECT_EQ(r.k1, (std::int64_t)4);   // `#type Io`（CtType）优先于 `type Io`
    }
}

// ============================================================
// 确定性：同输入重复运行 → CT id 与产物文本逐字节一致；typeId 分配与声明序一致
// ============================================================
TEST(CompileTimeTypeId, DeterministicAcrossRuns) {
    const std::string src =
        "type Point = { x: int }\n"
        "enum type Color = { Red, Green }\n"
        "fun main(io: Io) {\n"
        "    let k1 = #(#reflect.type(#Color).id())\n"
        "    let k2 = #(#reflect.type(#Point).id())\n"
        "}\n";
    DiagnosticEngine d1;
    const IdOut a = runIdPipeline(src, d1);
    DiagnosticEngine d2;
    const IdOut b = runIdPipeline(src, d2);
    if (!a.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(d1));
    if (!b.ok) aura_test::fail(__FILE__, __LINE__, "diag2: " + allErrorsOf(d2));
    ASSERT_TRUE(a.ok);
    ASSERT_TRUE(b.ok);
    EXPECT_EQ(a.k1, b.k1);
    EXPECT_EQ(a.k2, b.k2);
    EXPECT_EQ(a.k1, (std::int64_t)7);   // Point=6, Color=7（声明序）
    EXPECT_EQ(a.k2, (std::int64_t)6);
    EXPECT_TRUE(a.unit.metaImpl == b.unit.metaImpl);
}

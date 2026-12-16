// ============================================================
// test_impl_owner.cpp — feature-24 批 3（P1-5）：跨模块重复 impl 拒绝
//
// 覆盖：
//   · 同一模块内同 {record, iface} 多方法合法（同 owner）；
//   · 两模块各声明同一 {record, iface} 的 impl ⇒ findImplConflicts 命中、
//     adapterOwner 返回 nullopt；主流程 reportOrigin 诊断（D1）文案
//     `duplicate impl of 'Stringer' for 'lib.Pt'`；
//   · 诊断归属声明模块文件 + 源码行快照（reportAt / reportOrigin）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include "Metadata/CrossModuleContext.h"
#include "Metadata/MetadataDiag.h"
#include "Metadata/ModuleSummary.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

using namespace Aura;
using namespace aura_test;

namespace {

std::string implTempDir() {
    auto base = std::filesystem::temp_directory_path();
    auto dir = base / ("aura_meta_impl_owner_" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir.string();
}

std::string writeImplFile(const std::string& dir, const std::string& name,
                          const std::string& content) {
    std::string path = (std::filesystem::path(dir) / name).string();
    std::ofstream f(path);
    f << content;
    return path;
}

std::unique_ptr<meta::ModuleSummary> makeSummary(const std::string& path,
                                                 const std::string& name,
                                                 const std::string& ns) {
    auto s = std::make_unique<meta::ModuleSummary>();
    s->id.path = path;
    s->id.moduleName = name;
    s->id.nsName = ns;
    s->anyPublic = true;
    return s;
}

meta::ImplFact makeImplFact(const meta::SymbolKey& rec, const meta::SymbolKey& iface,
                            const std::string& method, const std::string& owner,
                            const std::string& file, int line) {
    meta::ImplFact im;
    im.record = rec;
    im.iface = iface;
    im.methodName = method;
    im.ownerPath = owner;
    im.implDecl = nullptr;
    im.origin = meta::Origin{file, line, 1};
    return im;
}

void buildCtx(meta::CrossModuleContext& ctx,
              const std::vector<std::pair<std::string, std::string>>& mods) {
    std::vector<meta::ModuleEntry> entries;
    uint32_t order = 0;
    for (const auto& [path, name] : mods) {
        meta::ModuleEntry e;
        e.id.path = path;
        e.id.moduleName = name;
        e.id.nsName = "aura_mod_" + name;
        e.id.order = order++;
        entries.push_back(std::move(e));
    }
    ctx.buildDecls(std::move(entries));
}

} // namespace

// ============================================================
// ① ctx 层：两模块同 {record, iface} ⇒ 冲突；adapterOwner nullopt
// ============================================================
TEST(MetadataImplOwner, MultipleModulesSameImplConflict) {
    const std::string pa = "/mods/a.aura";
    const std::string pb = "/mods/b.aura";
    meta::CrossModuleContext ctx;
    buildCtx(ctx, {{pa, "a"}, {pb, "b"}});
    const meta::SymbolKey rec{"/mods/lib.aura", "Pt"};
    const meta::SymbolKey iface{"builtin:interfaces", "Stringer"};

    auto sa = makeSummary(pa, "a", "aura_mod_a");
    sa->impls.push_back(makeImplFact(rec, iface, "to_string", pa, pa, 3));
    auto sb = makeSummary(pb, "b", "aura_mod_b");
    sb->impls.push_back(makeImplFact(rec, iface, "to_string", pb, pb, 4));
    ctx.publish(std::move(sa));
    ctx.publish(std::move(sb));

    const auto conflicts = ctx.findImplConflicts();
    EXPECT_EQ(conflicts.size(), 1u);
    if (conflicts.size() == 1) {
        EXPECT_TRUE(conflicts[0].record == rec);
        EXPECT_TRUE(conflicts[0].iface == iface);
        EXPECT_EQ(conflicts[0].origins.size(), 2u);
    }
    // 冲突 ⇒ 归属不唯一（调用方按内部错误兜底）
    EXPECT_TRUE(ctx.adapterOwner(rec, iface) == nullptr);
}

// ============================================================
// ② ctx 层：同模块多方法合法（同 owner）
// ============================================================
TEST(MetadataImplOwner, SameModuleMultipleMethodsNoConflict) {
    const std::string pa = "/mods/a.aura";
    meta::CrossModuleContext ctx;
    buildCtx(ctx, {{pa, "a"}});
    const meta::SymbolKey rec{"/mods/lib.aura", "Pt"};
    const meta::SymbolKey iface{"builtin:interfaces", "Stringer"};

    auto sa = makeSummary(pa, "a", "aura_mod_a");
    sa->impls.push_back(makeImplFact(rec, iface, "to_string", pa, pa, 3));
    sa->impls.push_back(makeImplFact(rec, iface, "other_method", pa, pa, 5));
    ctx.publish(std::move(sa));

    EXPECT_TRUE(ctx.findImplConflicts().empty());
    const meta::ModuleSummary* owner = ctx.adapterOwner(rec, iface);
    EXPECT_TRUE(owner != nullptr);
    if (owner) EXPECT_EQ(owner->id.path, pa);
}

// ============================================================
// ③ 诊断层（真实 Sema 图）：两个模块对同一导入 record 声明 impl Stringer
//    ⇒ findImplConflicts 命中 + reportOrigin 两条诊断（D1 归属声明文件）
// ============================================================
TEST(MetadataImplOwner, DuplicateImplAcrossModulesDiagnostics) {
    auto dir = implTempDir();
    writeImplFile(dir, "lib.aura",
        "pub type Pt = { x: int }\n");
    writeImplFile(dir, "mod1.aura",
        "import \"lib.aura\"\n"
        "pub fun (self Pt impl Stringer) to_string() -> string { return \"a\" }\n");
    writeImplFile(dir, "mod2.aura",
        "import \"lib.aura\"\n"
        "pub fun (self Pt impl Stringer) to_string() -> string { return \"b\" }\n");
    std::string entry = writeImplFile(dir, "main.aura",
        "import \"mod1.aura\"\n"
        "import \"mod2.aura\"\n"
        "fun main(io: Io) { }\n");

    DiagnosticEngine diag;
    ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    ASSERT_TRUE(mgr.loadAll(entry));
    meta::CrossModuleContext xmod;
    const bool ok = analyzeModuleGraph(mgr, diag, &xmod);
    EXPECT_TRUE(ok);
    if (diag.hasErrors()) {
        std::string all;
        for (auto& m : diag.errorMessages()) all += m + " | ";
        aura_test::fail(__FILE__, __LINE__, "unexpected Sema errors: " + all);
    }

    const auto conflicts = xmod.findImplConflicts();
    ASSERT_EQ(conflicts.size(), 1u);
    // 主流程同一段逻辑（main.cpp P1-5）：各 origin 一条 reportOrigin 诊断
    int reported = 0;
    for (const auto& c : conflicts) {
        auto nameOf = [&](const meta::SymbolKey& k) {
            const auto* e = xmod.entry(k.modulePath);
            const std::string mn = e ? e->id.moduleName : std::string();
            return meta::SymbolSpeller::diagnostic(mn, k.name);
        };
        const std::string msg = "duplicate impl of '" + nameOf(c.iface)
                              + "' for '" + nameOf(c.record) + "'";
        for (const auto& o : c.origins) {
            meta::reportOrigin(diag, xmod, o, msg);
            ++reported;
        }
    }
    EXPECT_EQ(reported, 2);
    EXPECT_TRUE(hasErrorContaining(diag, "duplicate impl of 'Stringer' for 'lib.Pt'"));
    EXPECT_EQ(diag.errorCount(), 2);
    // 冲突后 adapterOwner 必须 nullopt（不让 CodeGen 猜 owner）
    if (!conflicts.empty())
        EXPECT_TRUE(xmod.adapterOwner(conflicts[0].record, conflicts[0].iface) == nullptr);
    // D1：每条诊断归属到声明模块文件 + 源码行快照（不依赖当前 source_）
    for (const auto& d : diag.diagnostics()) {
        const bool inMod1 = d.file.find("mod1.aura") != std::string::npos;
        const bool inMod2 = d.file.find("mod2.aura") != std::string::npos;
        EXPECT_TRUE((inMod1 || inMod2) && !d.sourceLine.empty());
    }
    std::filesystem::remove_all(dir);
}

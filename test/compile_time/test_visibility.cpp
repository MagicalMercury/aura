// ============================================================
// test_visibility.cpp — feature-24 批 7（D2/D3/D4）：编译期统一可见性
//
// 覆盖：
//   · comptime 可见性 = 本模块全部 ∪ 直接 import 的 public DeclSymbol；传递依赖不可见；
//   · `#fun/#type/#const` 同口径；同名跨模块 pub ⇒ ambiguous（本地优先保留）；
//   · builtin 伪模块：interfaces/builtin 全域项恒可见；io 成员仅直接 import io 可见；
//   · `visibleDecls` / `resolveAll` 的确定性序（entries 序 × 模块内声明序）；
//   · 三索引 find 走统一 context（无 ctx 一律 nullptr，不保留旧扫描双轨）；
//     findByKey 精确按 key（不经可见性）；
//   · ExpandConst 的 `#const` 跨模块可见性同样走统一实现（直接 import 的 pub 可见；
//     传递依赖 / 私有不可见）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include "CompileTime/DeclIndex.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/TypeIndex.h"
#include "Metadata/BuiltinModules.h"
#include "Metadata/CrossModuleContext.h"
#include "Metadata/DeclSymbols.h"
#include "Module/CompilationDriver.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace Aura;
using namespace aura_test;

namespace {

std::string allErrorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

std::vector<std::string> declNames(const std::vector<const meta::DeclSymbol*>& syms) {
    std::vector<std::string> out;
    for (const meta::DeclSymbol* s : syms) out.push_back(s->key.modulePath + "/" + s->key.name);
    return out;
}

// 写 3 个模块：lib（pub/私有 #fun/#type/#const + pub type）→ mid（import lib）→ app（只 import mid）
struct ThreeModules {
    std::unique_ptr<Program> lib;
    std::unique_ptr<Program> mid;
    std::unique_ptr<Program> app;
};

ThreeModules parseThreeModules(DiagnosticEngine& diag) {
    ThreeModules m;
    m.lib = parseSource(
        "pub #fun pub_f() -> int { return 1 }\n"
        "#fun priv_f() -> int { return 2 }\n"
        "pub #type PubT = { x: int }\n"
        "#type PrivT = { y: int }\n"
        "pub #const PC = 5\n"
        "#const PRIVC = 6\n"
        "pub type R = { v: int }\n", diag);
    m.mid = parseSource(
        "import \"lib.aura\"\n"
        "pub #fun mid_f() -> int { return 3 }\n"
        "pub #type MidT = { z: int }\n"
        "pub #const MC = 7\n", diag);
    m.app = parseSource("import \"mid.aura\"\n", diag);
    return m;
}

} // namespace

// ============================================================
// 传递依赖不可见 / 直接 import 的 pub 可见 / 本地（含私有）可见
// ============================================================
TEST(Visibility, ComptimeDirectImportOnly) {
    DiagnosticEngine diag;
    ThreeModules m = parseThreeModules(diag);
    ASSERT_TRUE(m.lib && m.mid && m.app);

    meta::CrossModuleContext xmod;
    initCtXmod(xmod, {{"lib.aura", m.lib.get()}, {"mid.aura", m.mid.get()}, {"app.aura", m.app.get()}});

    using meta::DeclKind;
    // mid 直接 import lib：lib 的 pub #fun/#type/#const 可见
    EXPECT_TRUE(xmod.visible("mid.aura", meta::SymbolKey{"lib.aura", "pub_f"}, true));
    EXPECT_TRUE(xmod.visible("mid.aura", meta::SymbolKey{"lib.aura", "PubT"}, true));
    EXPECT_TRUE(xmod.visible("mid.aura", meta::SymbolKey{"lib.aura", "PC"}, true));
    // 私有项跨模块不可见（本地仍可见）
    EXPECT_FALSE(xmod.visible("mid.aura", meta::SymbolKey{"lib.aura", "priv_f"}, true));
    EXPECT_FALSE(xmod.visible("mid.aura", meta::SymbolKey{"lib.aura", "PrivT"}, true));
    EXPECT_FALSE(xmod.visible("mid.aura", meta::SymbolKey{"lib.aura", "PRIVC"}, true));
    EXPECT_TRUE(xmod.visible("lib.aura", meta::SymbolKey{"lib.aura", "priv_f"}, true));
    EXPECT_TRUE(xmod.visible("lib.aura", meta::SymbolKey{"lib.aura", "PrivT"}, true));
    EXPECT_TRUE(xmod.visible("lib.aura", meta::SymbolKey{"lib.aura", "PRIVC"}, true));
    // app 只 import mid：mid 的 pub 可见；lib（传递依赖）的 pub 不可见
    EXPECT_TRUE(xmod.visible("app.aura", meta::SymbolKey{"mid.aura", "mid_f"}, true));
    EXPECT_TRUE(xmod.visible("app.aura", meta::SymbolKey{"mid.aura", "MidT"}, true));
    EXPECT_TRUE(xmod.visible("app.aura", meta::SymbolKey{"mid.aura", "MC"}, true));
    EXPECT_FALSE(xmod.visible("app.aura", meta::SymbolKey{"lib.aura", "pub_f"}, true));
    EXPECT_FALSE(xmod.visible("app.aura", meta::SymbolKey{"lib.aura", "PubT"}, true));
    EXPECT_FALSE(xmod.visible("app.aura", meta::SymbolKey{"lib.aura", "PC"}, true));

    // visibleDecls：按 entries 序 × 模块内声明序；app 只看得到 mid 的 3 个 CT 声明
    const auto vis = xmod.visibleDecls("app.aura", {DeclKind::CtFun, DeclKind::CtType, DeclKind::CtConst}, true);
    EXPECT_TRUE(declNames(vis) == std::vector<std::string>({
        "mid.aura/mid_f", "mid.aura/MidT", "mid.aura/MC"}));
    // resolveAll：传递依赖无候选；直接 import 唯一候选
    EXPECT_TRUE(xmod.resolveAll("app.aura", "pub_f", {DeclKind::Fun, DeclKind::CtFun}, true).empty());
    EXPECT_EQ(xmod.resolveAll("mid.aura", "pub_f", {DeclKind::Fun, DeclKind::CtFun}, true).size(), 1u);
    EXPECT_EQ(xmod.resolveAll("mid.aura", "pub_f", {DeclKind::Fun, DeclKind::CtFun}, true)[0]->key.modulePath,
              std::string("lib.aura"));
}

// ============================================================
// 三索引接线：find 走统一可见性；无 ctx 一律 nullptr；findByKey 精确 & 不经可见性
// ============================================================
TEST(Visibility, IndexesUseUnifiedContextAndFindByKey) {
    DiagnosticEngine diag;
    ThreeModules m = parseThreeModules(diag);
    ASSERT_TRUE(m.lib && m.mid && m.app);

    meta::CrossModuleContext xmod;
    initCtXmod(xmod, {{"lib.aura", m.lib.get()}, {"mid.aura", m.mid.get()}, {"app.aura", m.app.get()}});
    ct::DeclIndex di;
    ct::TypeIndex ti;
    ct::MetaRegistry mr;
    bindCtIndexes(xmod, di, ti, mr);

    // DeclIndex
    bool amb = true;
    const ct::FunInfo* pf = di.fun("pub_f", "mid.aura", &amb);
    ASSERT_TRUE(pf != nullptr);
    EXPECT_FALSE(amb);
    EXPECT_EQ(pf->modulePath, std::string("lib.aura"));
    EXPECT_TRUE(di.fun("pub_f", "app.aura", &amb) == nullptr);
    EXPECT_FALSE(amb);
    EXPECT_TRUE(di.fun("priv_f", "mid.aura") == nullptr);
    EXPECT_TRUE(di.fun("priv_f", "lib.aura") != nullptr);
    EXPECT_TRUE(di.fun("mid_f", "app.aura") != nullptr);
    // MetaRegistry
    const ct::MetaTypeInfo* pubT = mr.find("PubT", "mid.aura");
    ASSERT_TRUE(pubT != nullptr);
    EXPECT_EQ(pubT->modulePath, std::string("lib.aura"));
    EXPECT_TRUE(mr.find("PubT", "app.aura") == nullptr);
    EXPECT_TRUE(mr.find("PrivT", "mid.aura") == nullptr);
    EXPECT_TRUE(mr.find("MidT", "app.aura") != nullptr);
    // TypeIndex（id = 统一 typeId：builtin 5 个后，lib 的 PubT = 6 / PrivT = 7 / R = 8）
    const ct::TypeEntry* pubTE = ti.find("PubT", "mid.aura");
    ASSERT_TRUE(pubTE != nullptr);
    EXPECT_EQ(pubTE->id, (uint32_t)6);
    EXPECT_EQ(xmod.typeId(meta::SymbolKey{"lib.aura", "PubT"}), (uint32_t)6);
    EXPECT_TRUE(ti.find("PubT", "app.aura") == nullptr);
    EXPECT_TRUE(ti.find("MidT", "app.aura") != nullptr);

    // findByKey：按 modulePath + name 精确查找，**不经过可见性**（app 看不到 pub_f 仍能精确取）
    const ct::FunInfo* byKey = di.findByKey(meta::SymbolKey{"lib.aura", "pub_f"});
    ASSERT_TRUE(byKey != nullptr);
    EXPECT_EQ(byKey->decl->name, std::string("pub_f"));
    EXPECT_TRUE(di.findByKey(meta::SymbolKey{"app.aura", "pub_f"}) == nullptr);
    EXPECT_TRUE(di.findByKey(meta::SymbolKey{"lib.aura", "missing"}) == nullptr);
    const ct::MetaTypeInfo* mtByKey = mr.findByKey(meta::SymbolKey{"lib.aura", "PubT"});
    ASSERT_TRUE(mtByKey != nullptr);
    EXPECT_EQ(mtByKey->decl->name, std::string("PubT"));
    EXPECT_TRUE(mr.findByKey(meta::SymbolKey{"app.aura", "PubT"}) == nullptr);
    const ct::TypeEntry* teByKey = ti.findByKey(meta::SymbolKey{"lib.aura", "PubT"});
    ASSERT_TRUE(teByKey != nullptr);
    EXPECT_EQ(teByKey->id, (uint32_t)6);
    EXPECT_TRUE(ti.findByKey(meta::SymbolKey{"app.aura", "PubT"}) == nullptr);

    // 无 ctx：find 一律 nullptr（不退回旧扫描）；findByKey 仍按登记表精确查
    ct::DeclIndex di2;
    di2.addModule("lib.aura", *m.lib);
    amb = true;
    EXPECT_TRUE(di2.fun("pub_f", "lib.aura", &amb) == nullptr);
    EXPECT_FALSE(amb);
    ct::MetaRegistry mr2;
    std::vector<std::string> errs;
    mr2.addModule("lib.aura", *m.lib, errs);
    EXPECT_TRUE(errs.empty());
    EXPECT_TRUE(mr2.find("PubT", "lib.aura") == nullptr);
    ct::TypeIndex ti2;
    ti2.addModule("lib.aura", *m.lib);
    EXPECT_TRUE(ti2.find("PubT", "lib.aura") == nullptr);
    EXPECT_TRUE(ti2.findByKey(meta::SymbolKey{"lib.aura", "PubT"}) != nullptr);
}

// ============================================================
// builtin 伪模块可见性：interfaces/builtin 恒可见；io 成员仅直接 import io 可见
// ============================================================
TEST(Visibility, BuiltinPseudoModules) {
    DiagnosticEngine diag;
    auto app = parseSource("fun main() { }\n", diag);
    auto ioApp = parseSource("import io\nfun main(io: Io) { }\n", diag);
    ASSERT_TRUE(app && ioApp);

    meta::CrossModuleContext xmod;
    initCtXmod(xmod, {{"app.aura", app.get()}, {"io_app.aura", ioApp.get()}});
    using meta::DeclKind;

    // builtin:interfaces 的接口恒可见（顺序 = interfaces.aurai 声明序）
    const auto ifaces = xmod.visibleDecls("app.aura", {DeclKind::Interface}, true);
    EXPECT_TRUE(declNames(ifaces) == std::vector<std::string>({
        "builtin:interfaces/Stringer", "builtin:interfaces/Comparable",
        "builtin:interfaces/Iterator"}));
    const auto cmp = xmod.resolveAll("app.aura", "Comparable", {DeclKind::Interface}, true);
    ASSERT_EQ(cmp.size(), 1u);
    EXPECT_EQ(cmp[0]->key.modulePath, std::string("builtin:interfaces"));

    // builtin:builtin 的全局函数恒可见（如 gc_force；多个 str 重载都可见）
    EXPECT_EQ(xmod.resolveAll("app.aura", "gc_force", {DeclKind::Fun}, true).size(), 1u);
    EXPECT_TRUE(xmod.resolveAll("app.aura", "str", {DeclKind::Fun}, true).size() >= 2u);

    // builtin:io 未 import io ⇒ 成员不可见（`#type Io` 与 `type Io` 都不可见）
    EXPECT_FALSE(xmod.visible("app.aura", meta::SymbolKey{"builtin:io", "Io"}, true));
    EXPECT_TRUE(xmod.resolveAll("app.aura", "Io", {DeclKind::Type, DeclKind::CtType}, true).empty());
    // 直接 import io ⇒ 可见；顺序 = io.aurai 声明序（`#type Io` 在前，`type Io` 在后）
    EXPECT_TRUE(xmod.visible("io_app.aura", meta::SymbolKey{"builtin:io", "Io"}, true));
    const auto ioDecls = xmod.resolveAll("io_app.aura", "Io", {DeclKind::Type, DeclKind::CtType}, true);
    ASSERT_EQ(ioDecls.size(), 2u);
    EXPECT_TRUE(ioDecls[0]->kind == DeclKind::CtType);
    EXPECT_TRUE(ioDecls[1]->kind == DeclKind::Type);

    // 索引侧：TypeIndex / MetaRegistry 同一规则；typeId 与 builtin 固定序一致
    ct::DeclIndex di;
    ct::TypeIndex ti;
    ct::MetaRegistry mr;
    bindCtIndexes(xmod, di, ti, mr);
    const ct::TypeEntry* cmpEntry = ti.find("Comparable", "app.aura");
    ASSERT_TRUE(cmpEntry != nullptr);
    EXPECT_FALSE(cmpEntry->isMeta);
    EXPECT_EQ(cmpEntry->id, (uint32_t)2);   // Stringer=1, Comparable=2, Iterator=3
    EXPECT_TRUE(ti.find("Io", "app.aura") == nullptr);
    EXPECT_TRUE(mr.find("Io", "app.aura") == nullptr);
    const ct::MetaTypeInfo* ioMeta = mr.find("Io", "io_app.aura");
    ASSERT_TRUE(ioMeta != nullptr);
    // TypeIndex 跨模块同样 `#type` 优先（D31）⇒ `#type Io`（id=4）而非 `type Io`（id=5）
    const ct::TypeEntry* ioTE = ti.find("Io", "io_app.aura");
    ASSERT_TRUE(ioTE != nullptr);
    EXPECT_TRUE(ioTE->isMeta);
    EXPECT_EQ(ioTE->id, (uint32_t)4);
    EXPECT_EQ(xmod.typeId(meta::SymbolKey{"builtin:io", "Io"}, DeclKind::CtType), (uint32_t)4);
    EXPECT_EQ(xmod.typeId(meta::SymbolKey{"builtin:io", "Io"}, DeclKind::Type), (uint32_t)5);
    // DeclIndex：内置函数可见（find 走统一可见性）；同模块 str 重载不算跨模块歧义
    const ct::FunInfo* gcForce = di.fun("gc_force", "app.aura");
    ASSERT_TRUE(gcForce != nullptr);
    bool amb = true;
    const ct::FunInfo* strFun = di.fun("str", "app.aura", &amb);
    ASSERT_TRUE(strFun != nullptr);
    EXPECT_FALSE(amb);
}

// ============================================================
// 同名 pub ambiguous 保留 + 本地优先 + resolveAll 顺序确定（entries 序）
// ============================================================
TEST(Visibility, AmbiguousAndDeterministicResolveAll) {
    DiagnosticEngine diag;
    auto m1 = parseSource("pub #fun dup() -> int { return 1 }\npub #type T = { x: int }\n", diag);
    auto m2 = parseSource("pub #fun dup() -> int { return 2 }\npub #type T = { y: int }\n", diag);
    auto app = parseSource("import \"m1.aura\"\nimport \"m2.aura\"\n", diag);
    ASSERT_TRUE(m1 && m2 && app);

    meta::CrossModuleContext xmod;
    initCtXmod(xmod, {{"m1.aura", m1.get()}, {"m2.aura", m2.get()}, {"app.aura", app.get()}});
    using meta::DeclKind;

    // resolveAll 顺序 = entries 序 × 声明序（m1 在 m2 前）
    const auto all = xmod.resolveAll("app.aura", "dup", {DeclKind::CtFun}, true);
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all[0]->key.modulePath, std::string("m1.aura"));
    EXPECT_EQ(all[1]->key.modulePath, std::string("m2.aura"));

    ct::DeclIndex di;
    ct::TypeIndex ti;
    ct::MetaRegistry mr;
    bindCtIndexes(xmod, di, ti, mr);

    bool amb = false;
    EXPECT_TRUE(di.fun("dup", "app.aura", &amb) == nullptr);
    EXPECT_TRUE(amb);
    amb = false;
    const ct::FunInfo* localFun = di.fun("dup", "m1.aura", &amb);
    ASSERT_TRUE(localFun != nullptr);
    EXPECT_FALSE(amb);
    EXPECT_EQ(localFun->modulePath, std::string("m1.aura"));

    amb = false;
    EXPECT_TRUE(mr.find("T", "app.aura", &amb) == nullptr);
    EXPECT_TRUE(amb);
    amb = false;
    const ct::MetaTypeInfo* localMeta = mr.find("T", "m2.aura", &amb);
    ASSERT_TRUE(localMeta != nullptr);
    EXPECT_FALSE(amb);
    EXPECT_EQ(localMeta->modulePath, std::string("m2.aura"));

    amb = false;
    EXPECT_TRUE(ti.find("T", "app.aura", &amb) == nullptr);
    EXPECT_TRUE(amb);
    amb = false;
    const ct::TypeEntry* localType = ti.find("T", "m1.aura", &amb);
    ASSERT_TRUE(localType != nullptr);
    EXPECT_FALSE(amb);
    EXPECT_EQ(localType->modulePath, std::string("m1.aura"));
    EXPECT_EQ(localType->id, xmod.typeId(meta::SymbolKey{"m1.aura", "T"}));
}

// ============================================================
// ExpandConst：`#const` 跨模块可见性同口径（直接 import 的 pub 可见；
//   传递依赖 / 非 pub 不可见）—— 走 CompilationDriver 多文件真实流程。
// ============================================================
TEST(Visibility, ConstExpansionUsesUnifiedVisibility) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "aura_f24_b7_visibility_const";
    fs::remove_all(dir);
    fs::create_directories(dir);

    auto writeFile = [&](const char* name, const std::string& content) {
        const fs::path p = dir / name;
        std::ofstream f(p.string());
        f << content;
        return p.string();
    };
    writeFile("c.aura", "pub #const X = 5\n#const P = 9\n");
    writeFile("b.aura", "import \"c.aura\"\npub #const B = 1\n");

    auto findModAst = [](ModuleManager& mgr, const std::string& suffix) -> const Program* {
        for (auto& kv : mgr.modules()) {
            const std::string& k = kv.first;
            if (k.size() >= suffix.size()
                && k.compare(k.size() - suffix.size(), suffix.size(), suffix) == 0)
                return kv.second.ast.get();
        }
        return nullptr;
    };

    // 1) 传递依赖：main 只 import b，`#X`（c 的 pub）不可见 ⇒ is not defined
    {
        const std::string entry = writeFile("main1.aura", "import \"b.aura\"\nlet v = #X\nfun main() { }\n");
        DiagnosticEngine diag;
        ModuleManager mgr(diag);
        mgr.loadBuiltinAurai();
        ASSERT_TRUE(mgr.scanAll(entry));
        ASSERT_TRUE(mgr.loadAllScanned());
        CompilationDriver driver(diag);
        EXPECT_FALSE(driver.run(mgr));
        EXPECT_TRUE(hasErrorContaining(diag, "'#const' reference '#X' is not defined"));
    }
    // 2) 直接 import + pub ⇒ 可见并展开为 5
    {
        const std::string entry = writeFile("main2.aura", "import \"c.aura\"\nlet v = #X\nfun main() { }\n");
        DiagnosticEngine diag;
        ModuleManager mgr(diag);
        mgr.loadBuiltinAurai();
        ASSERT_TRUE(mgr.scanAll(entry));
        ASSERT_TRUE(mgr.loadAllScanned());
        CompilationDriver driver(diag);
        const bool ok = driver.run(mgr);
        EXPECT_TRUE(ok);
        if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
        const Program* ast = findModAst(mgr, "main2.aura");
        ASSERT_TRUE(ast != nullptr);
        bool found = false;
        for (auto& d : ast->decls) {
            if (auto* ld = dynamic_cast<const LetDecl*>(d.get()); ld && ld->name == "v") {
                if (auto* il = dynamic_cast<const IntLiteral*>(ld->initializer.get())) {
                    EXPECT_EQ(il->value, (int64_t)5);
                    found = true;
                }
            }
        }
        EXPECT_TRUE(found);
    }
    // 3) 直接 import 但非 pub（c 的私有 `#const P`）⇒ 不可见
    {
        const std::string entry = writeFile("main3.aura", "import \"c.aura\"\nlet v = #P\nfun main() { }\n");
        DiagnosticEngine diag;
        ModuleManager mgr(diag);
        mgr.loadBuiltinAurai();
        ASSERT_TRUE(mgr.scanAll(entry));
        ASSERT_TRUE(mgr.loadAllScanned());
        CompilationDriver driver(diag);
        EXPECT_FALSE(driver.run(mgr));
        EXPECT_TRUE(hasErrorContaining(diag, "'#const' reference '#P' is not defined"));
    }
    fs::remove_all(dir);
}

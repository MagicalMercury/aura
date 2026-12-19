// ============================================================
// test_visibility_index.cpp — feature-24 批 7（D1/D2/D3/D5）：统一元数据核心单测
//
// 覆盖（test/metadata 层）：
//   · `CrossModuleContext::visible`（comptime 唯一实现：本模块 ∪ 直接 import 的 public
//     DeclSymbol；传递依赖不可见）；
//   · `visibleDecls` / `resolveAll`（确定性序：entries 序 × 模块内声明序）；
//   · `typeId` 单一分配点（builtin 固定序 → entries 序 → 声明序；Type/Enum/Interface/CtType
//     1 起连续；同名 runtime 类型与 #type 各占一个 id；非类型声明不占号）；
//   · `DeclIndex/MetaRegistry/TypeIndex::findByKey`（按 modulePath+name 精确查找，
//     **不经过可见性**；TypeIndex 同 key 同有普通类型与 #type 时优先 #type）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include "CompileTime/DeclIndex.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/TypeIndex.h"
#include "Metadata/BuiltinModules.h"
#include "Metadata/CrossModuleContext.h"
#include "Metadata/DeclSymbols.h"

#include <memory>
#include <string>
#include <vector>

using namespace Aura;
using namespace Aura::meta;
using namespace Aura::ct;
using namespace aura_test;

namespace {

DeclSymbol mkSym(const std::string& path, const std::string& name, DeclKind kind,
                 bool isPublic = true) {
    DeclSymbol s;
    s.key = SymbolKey{path, name};
    s.kind = kind;
    s.isPublic = isPublic;
    return s;
}

ImportEdge mkEdge(const std::string& targetPath) {
    ImportEdge e;
    e.targetPath = targetPath;
    e.moduleName = targetPath;
    return e;
}

ModuleEntry mkEntry(const std::string& path, std::vector<DeclSymbol> decls,
                    std::vector<ImportEdge> imports = {}) {
    ModuleEntry e;
    e.id.path = path;
    e.id.moduleName = path;
    e.id.nsName = "";
    e.imports = std::move(imports);
    e.decls = std::move(decls);
    return e;
}

} // namespace

// ============================================================
// visible / visibleDecls / resolveAll
// ============================================================
TEST(VisibilityIndex, VisibleDeclsAndResolveAll) {
    std::vector<ModuleEntry> entries;
    entries.push_back(mkEntry("m1.aura", {
        mkSym("m1.aura", "f", DeclKind::Fun, true),
        mkSym("m1.aura", "A", DeclKind::Type, true),
        mkSym("m1.aura", "g", DeclKind::CtFun, true),
        mkSym("m1.aura", "priv", DeclKind::CtFun, false),
    }));
    entries.push_back(mkEntry("m2.aura", {
        mkSym("m2.aura", "f", DeclKind::Fun, true),
        mkSym("m2.aura", "B", DeclKind::CtType, true),
    }));
    entries.push_back(mkEntry("mid.aura", {
        mkSym("mid.aura", "midLocal", DeclKind::CtFun, false),
    }, {mkEdge("m1.aura")}));
    entries.push_back(mkEntry("app.aura", {
        mkSym("app.aura", "localPriv", DeclKind::Type, false),
        mkSym("app.aura", "localCt", DeclKind::CtFun, false),
    }, {mkEdge("m1.aura"), mkEdge("m2.aura")}));

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    // visible：直接 import + public；私有跨模块不可见；本地全部可见
    EXPECT_TRUE(ctx.visible("app.aura", SymbolKey{"m1.aura", "f"}, true));
    EXPECT_TRUE(ctx.visible("app.aura", SymbolKey{"m1.aura", "A"}, true));
    EXPECT_TRUE(ctx.visible("app.aura", SymbolKey{"m2.aura", "B"}, true));
    EXPECT_FALSE(ctx.visible("app.aura", SymbolKey{"m1.aura", "priv"}, true));
    EXPECT_FALSE(ctx.visible("mid.aura", SymbolKey{"m2.aura", "f"}, true));   // mid 不 import m2
    EXPECT_FALSE(ctx.visible("mid.aura", SymbolKey{"m1.aura", "priv"}, true));
    EXPECT_TRUE(ctx.visible("mid.aura", SymbolKey{"m1.aura", "f"}, true));
    EXPECT_TRUE(ctx.visible("app.aura", SymbolKey{"app.aura", "localPriv"}, true));
    EXPECT_TRUE(ctx.visible("app.aura", SymbolKey{"app.aura", "localCt"}, true));
    // 传递依赖：app 只直接 import m1/m2；mid 的本地声明不可见
    EXPECT_FALSE(ctx.visible("app.aura", SymbolKey{"mid.aura", "midLocal"}, true));

    // visibleDecls：entries 序（m1 → m2 → mid → app）× 模块内声明序，按 kind 过滤
    const auto types = ctx.visibleDecls("app.aura", {DeclKind::Type, DeclKind::CtType}, true);
    ASSERT_EQ(types.size(), 3u);
    EXPECT_EQ(types[0]->key.modulePath, std::string("m1.aura"));
    EXPECT_EQ(types[0]->key.name, std::string("A"));
    EXPECT_EQ(types[1]->key.modulePath, std::string("m2.aura"));
    EXPECT_EQ(types[1]->key.name, std::string("B"));
    EXPECT_EQ(types[2]->key.modulePath, std::string("app.aura"));    // 本地声明按 entries 序排在最后
    EXPECT_EQ(types[2]->key.name, std::string("localPriv"));

    // resolveAll：同名 f 在 m1、m2 各一个 ⇒ 两个候选（顺序 = entries 序，非哈希序）
    const auto allF = ctx.resolveAll("app.aura", "f", {DeclKind::Fun}, true);
    ASSERT_EQ(allF.size(), 2u);
    EXPECT_EQ(allF[0]->key.modulePath, std::string("m1.aura"));
    EXPECT_EQ(allF[1]->key.modulePath, std::string("m2.aura"));
    // mid 只看到 m1 的 f
    const auto midF = ctx.resolveAll("mid.aura", "f", {DeclKind::Fun}, true);
    ASSERT_EQ(midF.size(), 1u);
    EXPECT_EQ(midF[0]->key.modulePath, std::string("m1.aura"));
    // 本地同名优先由索引层做；resolveAll 只给全集（本地 + 可见跨模块）
    const auto localAndImported = ctx.resolveAll("m1.aura", "f", {DeclKind::Fun}, true);
    ASSERT_EQ(localAndImported.size(), 1u);
    EXPECT_EQ(localAndImported[0]->key.modulePath, std::string("m1.aura"));
}

// ============================================================
// typeId：entries 序 × 声明序；覆盖 Type/Enum/Interface/CtType；1 起连续；0 = 未知
// ============================================================
TEST(VisibilityIndex, TypeIdOrderAndKinds) {
    auto build = [](bool reversed) {
        std::vector<ModuleEntry> entries;
        entries.push_back(mkEntry("a.aura", {
            mkSym("a.aura", "T1", DeclKind::Type),
            mkSym("a.aura", "E1", DeclKind::Enum),
            mkSym("a.aura", "I1", DeclKind::Interface),
            mkSym("a.aura", "T1", DeclKind::CtType),   // 同名 runtime 类型与 #type 各占一个 id
            mkSym("a.aura", "f", DeclKind::Fun),       // 非类型不占号
            mkSym("a.aura", "T2", DeclKind::Type),
        }));
        entries.push_back(mkEntry("b.aura", {
            mkSym("b.aura", "U1", DeclKind::Type),
            mkSym("b.aura", "c", DeclKind::CtConst),
        }));
        if (reversed) std::reverse(entries.begin(), entries.end());
        CrossModuleContext ctx;
        ctx.buildDecls(std::move(entries));
        return ctx;
    };

    const CrossModuleContext ctx = build(false);
    EXPECT_EQ(ctx.typeId(SymbolKey{"a.aura", "T1"}), (uint32_t)1);      // 首个声明
    EXPECT_EQ(ctx.typeId(SymbolKey{"a.aura", "T1"}, DeclKind::Type), (uint32_t)1);
    EXPECT_EQ(ctx.typeId(SymbolKey{"a.aura", "E1"}), (uint32_t)2);
    EXPECT_EQ(ctx.typeId(SymbolKey{"a.aura", "I1"}), (uint32_t)3);
    EXPECT_EQ(ctx.typeId(SymbolKey{"a.aura", "T1"}, DeclKind::CtType), (uint32_t)4);
    EXPECT_EQ(ctx.typeId(SymbolKey{"a.aura", "T2"}), (uint32_t)5);
    EXPECT_EQ(ctx.typeId(SymbolKey{"b.aura", "U1"}), (uint32_t)6);
    EXPECT_EQ(ctx.typeId(SymbolKey{"a.aura", "f"}), (uint32_t)0);       // 非类型 = 0
    EXPECT_EQ(ctx.typeId(SymbolKey{"b.aura", "c"}, DeclKind::CtConst), (uint32_t)0);
    EXPECT_EQ(ctx.typeId(SymbolKey{"/no/such.aura", "X"}), (uint32_t)0);

    // entries 序决定分配（反序 ⇒ b 的两个类型先占 1/2）
    const CrossModuleContext rev = build(true);
    EXPECT_EQ(rev.typeId(SymbolKey{"b.aura", "U1"}), (uint32_t)1);
    EXPECT_EQ(rev.typeId(SymbolKey{"a.aura", "T1"}), (uint32_t)2);
    EXPECT_EQ(rev.typeId(SymbolKey{"a.aura", "T1"}, DeclKind::CtType), (uint32_t)5);
}

// ============================================================
// findByKey：按 modulePath+name 精确查找，不经过可见性
// ============================================================
TEST(VisibilityIndex, FindByKeyBypassesVisibility) {
    DiagnosticEngine diag;
    auto lib = parseSource(
        "pub #fun f() -> int { return 1 }\n"
        "pub fun (self R) m() -> int { return 2 }\n"
        "pub #type T = { x: int }\n"
        "pub type T = { y: int }\n"
        "pub type R = { v: int }\n", diag);
    auto app = parseSource("fun main() { }\n", diag);   // 不 import lib
    ASSERT_TRUE(lib && app);

    CrossModuleContext xmod;
    initCtXmod(xmod, {{"lib.aura", lib.get()}, {"app.aura", app.get()}});
    DeclIndex di;
    TypeIndex ti;
    MetaRegistry mr;
    bindCtIndexes(xmod, di, ti, mr);

    // app 看不到 lib 的任何符号（未 import）
    EXPECT_TRUE(di.fun("f", "app.aura") == nullptr);
    EXPECT_TRUE(ti.find("T", "app.aura") == nullptr);
    EXPECT_TRUE(mr.find("T", "app.aura") == nullptr);

    // findByKey 不受可见性影响（精确按 key）
    const FunInfo* fi = di.findByKey(SymbolKey{"lib.aura", "f"});
    ASSERT_TRUE(fi != nullptr);
    EXPECT_EQ(fi->decl->name, std::string("f"));
    EXPECT_TRUE(fi->decl->body != nullptr);
    const MethodInfo* mi = di.findMethodByKey(SymbolKey{"lib.aura", "m"});
    ASSERT_TRUE(mi != nullptr);
    EXPECT_EQ(mi->decl->name, std::string("m"));
    EXPECT_TRUE(di.findByKey(SymbolKey{"lib.aura", "m"}) == nullptr);   // findByKey 只查 fun

    const MetaTypeInfo* mt = mr.findByKey(SymbolKey{"lib.aura", "T"});
    ASSERT_TRUE(mt != nullptr);
    EXPECT_EQ(mt->modulePath, std::string("lib.aura"));

    // TypeIndex：同 key 同时有普通 `type T` 与 `#type T` ⇒ findByKey 优先 #type（D31）
    const TypeEntry* teMeta = ti.findByKey(SymbolKey{"lib.aura", "T"});
    ASSERT_TRUE(teMeta != nullptr);
    EXPECT_TRUE(teMeta->isMeta);
    EXPECT_EQ(teMeta->id, xmod.typeId(SymbolKey{"lib.aura", "T"}, DeclKind::CtType));
    EXPECT_NE(teMeta->id, xmod.typeId(SymbolKey{"lib.aura", "T"}, DeclKind::Type));

    // 未知 key
    EXPECT_TRUE(di.findByKey(SymbolKey{"lib.aura", "nope"}) == nullptr);
    EXPECT_TRUE(mr.findByKey(SymbolKey{"app.aura", "T"}) == nullptr);
    EXPECT_TRUE(ti.findByKey(SymbolKey{"app.aura", "T"}) == nullptr);
}

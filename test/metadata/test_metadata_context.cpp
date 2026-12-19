// ============================================================
// test_metadata_context.cpp — 跨模块元数据地基单测（手工构造 ModuleEntry +
// ModuleSummary，不经 Sema/Builder）
//
// 覆盖：SymbolSpeller / buildDecls·publish·entry·summary·importsOf·sourceOf /
//       visible（本地∪直接 import；传递不可见；anyPublic=false 全导出；comptime）/
//       visibleMethod（索引命中、接收者类型导出、扩展方法 impl 出口）/
//       resolve（alias.T / alias::T / 裸名 / 泛型后缀 / Space 过滤）/
//       resolveTypeName / cppName / adapterOwner / findImplConflicts / typeId 确定性 /
//       ModuleSummary 索引查询（finalizeIndexes/type/func/method/methodsOf）
// ============================================================
#include "framework/test_framework.h"

#include "Metadata/CrossModuleContext.h"
#include "Metadata/ModuleSummary.h"
#include "Metadata/SymbolKey.h"

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace aura_test;
using namespace Aura;
using namespace Aura::meta;

namespace {

ModuleEntry makeEntry(const std::string& path, const std::string& moduleName,
                      const std::string& nsName,
                      std::vector<ImportEdge> imports = {},
                      const std::string& source = {}) {
    ModuleEntry e;
    e.id.path = path;
    e.id.moduleName = moduleName;
    e.id.nsName = nsName;
    e.imports = std::move(imports);
    e.source = source;
    return e;
}

ImportEdge mkImport(const std::string& alias, const std::string& targetPath,
                    const std::string& moduleName, const std::string& nsName,
                    bool isBuiltin = false, const std::string& builtinName = {}) {
    ImportEdge e;
    e.alias = alias;
    e.targetPath = targetPath;
    e.moduleName = moduleName;
    e.nsName = nsName;
    e.isBuiltin = isBuiltin;
    e.builtinName = builtinName;
    return e;
}

std::unique_ptr<ModuleSummary> makeSummary(const std::string& path,
                                           const std::string& moduleName,
                                           const std::string& nsName,
                                           bool anyPublic = false) {
    auto s = std::make_unique<ModuleSummary>();
    s->id.path = path;
    s->id.moduleName = moduleName;
    s->id.nsName = nsName;
    s->anyPublic = anyPublic;
    return s;
}

void addType(ModuleSummary& s, const std::string& name, bool isPublic = true) {
    TypeFact tf;
    tf.name = name;
    tf.kind = TypeFact::Kind::Record;
    tf.type = intType();
    tf.isPublic = isPublic;
    s.types.emplace(name, std::move(tf));
}

void addFunc(ModuleSummary& s, const std::string& name, bool isPublic = true) {
    FuncFact ff;
    ff.sig.name = name;
    ff.sig.isPublic = isPublic;
    ff.isPublic = isPublic;
    s.funcs.emplace(name, std::move(ff));
}

// feature-24 批 7（D1/D5）：声明级符号（comptime 可见性 / typeId 的数据源）
DeclSymbol mkDeclSym(const std::string& path, const std::string& name,
                     DeclKind kind, bool isPublic = true) {
    DeclSymbol s;
    s.key = SymbolKey{path, name};
    s.kind = kind;
    s.isPublic = isPublic;
    return s;
}

} // namespace

// ============================================================
// SymbolSpeller
// ============================================================
TEST(MetadataContext, SymbolSpeller) {
    EXPECT_EQ(SymbolSpeller::dot("lib", "Pt"), "lib.Pt");
    EXPECT_EQ(SymbolSpeller::dot("", "Pt"), "Pt");
    EXPECT_EQ(SymbolSpeller::colon("lib", "Pt"), "lib::Pt");
    EXPECT_EQ(SymbolSpeller::colon("", "Pt"), "Pt");
    EXPECT_EQ(SymbolSpeller::cpp("aura_mod_lib", "Pt"), "aura_mod_lib::Pt");
    EXPECT_EQ(SymbolSpeller::cpp("", "Pt"), "Pt");
    EXPECT_EQ(SymbolSpeller::diagnostic("lib", "Pt"), "lib.Pt");
    EXPECT_EQ(SymbolSpeller::diagnostic("", "Pt"), "Pt");
}

// ============================================================
// buildDecls / publish / entry / summary / importsOf / sourceOf
// ============================================================
TEST(MetadataContext, BuildDeclsPublishAndQueries) {
    const std::string aPath = "/mod/a.aura";
    const std::string bPath = "/mod/b.aura";

    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(aPath, "a", "aura_mod_a"));
    entries[0].imports.push_back(mkImport("L", bPath, "b", "aura_mod_b"));
    entries.push_back(makeEntry(bPath, "b", "aura_mod_b", {}, "source-b-text"));

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));
    EXPECT_EQ(ctx.entries().size(), 2u);

    const ModuleEntry* ea = ctx.entry(aPath);
    ASSERT_TRUE(ea != nullptr);
    EXPECT_EQ(ea->id.moduleName, "a");
    EXPECT_EQ(ctx.entry("/mod/missing.aura"), nullptr);

    // 未 publish：summary 为空
    EXPECT_EQ(ctx.summary(aPath), nullptr);
    EXPECT_EQ(ctx.summary("/mod/missing.aura"), nullptr);

    EXPECT_EQ(ctx.importsOf(aPath).size(), 1u);
    EXPECT_TRUE(ctx.importsOf("/mod/missing.aura").empty());

    const std::string* sbSrc = ctx.sourceOf(bPath);
    ASSERT_TRUE(sbSrc != nullptr);
    EXPECT_EQ(*sbSrc, "source-b-text");
    const std::string* saSrc = ctx.sourceOf(aPath);
    ASSERT_TRUE(saSrc != nullptr);
    EXPECT_TRUE(saSrc->empty());
    EXPECT_EQ(ctx.sourceOf("/mod/missing.aura"), nullptr);

    // publish 未知路径 / 空指针 → nullptr，不插入新 entry
    EXPECT_EQ(ctx.publish(makeSummary("/mod/unknown.aura", "x", "aura_mod_x")), nullptr);
    EXPECT_EQ(ctx.publish(nullptr), nullptr);
    EXPECT_EQ(ctx.entries().size(), 2u);

    auto* sa = ctx.publish(makeSummary(aPath, "a", "aura_mod_a"));
    ASSERT_TRUE(sa != nullptr);
    EXPECT_EQ(sa, ctx.summary(aPath));

    // 同路径再次 publish ⇒ 覆盖
    auto* sa2 = ctx.publish(makeSummary(aPath, "a", "aura_mod_a"));
    ASSERT_TRUE(sa2 != nullptr);
    EXPECT_NE(sa2, sa);
    EXPECT_EQ(sa2, ctx.summary(aPath));
    EXPECT_EQ(ctx.summary("/mod/unknown.aura"), nullptr);
}

// ============================================================
// visible：本地 / 直接 import / 传递 / anyPublic
// ============================================================
TEST(MetadataContext, VisibleLocalDirectTransitiveAndAnyPublic) {
    const std::string aPath = "/mod/a.aura";
    const std::string bPath = "/mod/b.aura";
    const std::string cPath = "/mod/c.aura";
    const std::string dPath = "/mod/d.aura";

    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(aPath, "a", "aura_mod_a",
        {mkImport("", bPath, "b", "aura_mod_b"),
         mkImport("", dPath, "d", "aura_mod_d"),
         mkImport("io", "", "", "", /*isBuiltin=*/true, "io")}));
    entries.push_back(makeEntry(bPath, "b", "aura_mod_b",
        {mkImport("", cPath, "c", "aura_mod_c")}));
    entries.push_back(makeEntry(cPath, "c", "aura_mod_c"));
    entries.push_back(makeEntry(dPath, "d", "aura_mod_d"));

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    auto sa = makeSummary(aPath, "a", "aura_mod_a");
    addType(*sa, "ALocal", /*isPublic=*/false);
    ctx.publish(std::move(sa));

    auto sb = makeSummary(bPath, "b", "aura_mod_b", /*anyPublic=*/true);
    addType(*sb, "BPub", true);
    addType(*sb, "BPriv", false);
    addFunc(*sb, "bpfun", true);
    addFunc(*sb, "bpfnu", false);
    ctx.publish(std::move(sb));

    auto sc = makeSummary(cPath, "c", "aura_mod_c", /*anyPublic=*/true);
    addType(*sc, "CPub", true);
    ctx.publish(std::move(sc));

    auto sd = makeSummary(dPath, "d", "aura_mod_d", /*anyPublic=*/false);
    addType(*sd, "DPriv", false);   // anyPublic=false ⇒ 全部导出
    ctx.publish(std::move(sd));

    // 本模块恒 true（含私有）
    EXPECT_TRUE(ctx.visible(aPath, SymbolKey{aPath, "ALocal"}));
    // 直接 import：pub 可见
    EXPECT_TRUE(ctx.visible(aPath, SymbolKey{bPath, "BPub"}));
    EXPECT_TRUE(ctx.visible(aPath, SymbolKey{bPath, "bpfun"}));
    // 直接 import：private 且 anyPublic=true ⇒ 不可见
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{bPath, "BPriv"}));
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{bPath, "bpfnu"}));
    // 传递 import（A→B→C）⇒ 不可见
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{cPath, "CPub"}));
    // 目标未发布 / 未知来源 / 未知名字
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{"/mod/unpub.aura", "X"}));
    EXPECT_FALSE(ctx.visible("/mod/unknown-from.aura", SymbolKey{bPath, "BPub"}));
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{bPath, "NoSuch"}));
    // anyPublic=false ⇒ 全导出
    EXPECT_TRUE(ctx.visible(aPath, SymbolKey{dPath, "DPriv"}));

    // isLocal
    EXPECT_TRUE(ctx.isLocal(aPath, SymbolKey{aPath, "ALocal"}));
    EXPECT_FALSE(ctx.isLocal(aPath, SymbolKey{bPath, "BPub"}));
}

// ============================================================
// visible：comptime 只认 DeclSymbol 的 pub（与 anyPublic 无关；feature-24 批 7 / D2：
//   数据源由旧 ctFacts 改为统一 DeclSymbols / visibleDecls）
// ============================================================
TEST(MetadataContext, VisibleComptimeOnlyPublicCtFacts) {
    const std::string aPath = "/mod/a.aura";
    const std::string bPath = "/mod/b.aura";
    const std::string cPath = "/mod/c.aura";

    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(aPath, "a", "aura_mod_a",
        {mkImport("", bPath, "b", "aura_mod_b")}));
    entries.push_back(makeEntry(bPath, "b", "aura_mod_b",
        {mkImport("", cPath, "c", "aura_mod_c")}));
    entries.back().decls = {
        mkDeclSym(bPath, "cff", DeclKind::CtFun, true),     // 直接 import + pub
        mkDeclSym(bPath, "ctp", DeclKind::CtType, false),   // 非 pub
        mkDeclSym(bPath, "ccc", DeclKind::CtConst, true),   // 直接 import + pub
    };
    entries.push_back(makeEntry(cPath, "c", "aura_mod_c"));
    entries.back().decls = {
        mkDeclSym(cPath, "c_cf", DeclKind::CtFun, true),    // pub，但 A 只传递依赖 C
    };

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    auto sa = makeSummary(aPath, "a", "aura_mod_a");
    ctx.publish(std::move(sa));

    auto sb = makeSummary(bPath, "b", "aura_mod_b", /*anyPublic=*/true);
    sb->ctFacts.push_back(CtFact{CtFact::Kind::Fun, "cff", true, Origin{}});
    sb->ctFacts.push_back(CtFact{CtFact::Kind::Type, "ctp", false, Origin{}});
    sb->ctFacts.push_back(CtFact{CtFact::Kind::Const, "ccc", true, Origin{}});
    ctx.publish(std::move(sb));

    auto sc = makeSummary(cPath, "c", "aura_mod_c", /*anyPublic=*/false);
    sc->ctFacts.push_back(CtFact{CtFact::Kind::Fun, "c_cf", false, Origin{}});  // 私有 + anyPublic=false
    ctx.publish(std::move(sc));

    // 直接 import + pub
    EXPECT_TRUE(ctx.visible(aPath, SymbolKey{bPath, "cff"}, /*comptime=*/true));
    EXPECT_TRUE(ctx.visible(aPath, SymbolKey{bPath, "ccc"}, /*comptime=*/true));
    // 直接 import + 非 pub ⇒ false（anyPublic=true 不放宽 comptime）
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{bPath, "ctp"}, /*comptime=*/true));
    // comptime 不把普通 type/func 当可见
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{bPath, "noSuchCt"}, /*comptime=*/true));
    // runtime 面查 ctFacts 名字 → 不是 type/func ⇒ false
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{bPath, "cff"}, /*comptime=*/false));
    // 传递 import 不可见（comptime 也不透传）
    EXPECT_FALSE(ctx.visible(aPath, SymbolKey{cPath, "c_cf"}, /*comptime=*/true));
    // 本模块恒 true（不看 ctFacts）
    EXPECT_TRUE(ctx.visible(aPath, SymbolKey{aPath, "localCt"}, /*comptime=*/true));
}

// ============================================================
// visibleMethod
// ============================================================
TEST(MetadataContext, VisibleMethodIndexAndExportRules) {
    const std::string aPath = "/mod/a.aura";
    const std::string bPath = "/mod/b.aura";
    const std::string cPath = "/mod/c.aura";
    const std::string dPath = "/mod/d.aura";

    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(aPath, "a", "aura_mod_a",
        {mkImport("", bPath, "b", "aura_mod_b"),
         mkImport("", dPath, "d", "aura_mod_d")}));
    entries.push_back(makeEntry(bPath, "b", "aura_mod_b",
        {mkImport("", cPath, "c", "aura_mod_c")}));
    entries.push_back(makeEntry(cPath, "c", "aura_mod_c"));
    entries.push_back(makeEntry(dPath, "d", "aura_mod_d"));

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    auto sa = makeSummary(aPath, "a", "aura_mod_a");
    ctx.publish(std::move(sa));

    auto sb = makeSummary(bPath, "b", "aura_mod_b", /*anyPublic=*/true);
    addType(*sb, "Rb", true);
    addType(*sb, "Rpriv", false);
    {
        MethodFact mf;
        mf.sig.name = "size";
        mf.sig.isPublic = true;
        mf.receiver = SymbolKey{bPath, "Rb"};
        sb->methods.push_back(std::move(mf));
    }
    {
        MethodFact mf;
        mf.sig.name = "privm";
        mf.sig.isPublic = true;   // 方法本身 pub，但接收者类型私有
        mf.receiver = SymbolKey{bPath, "Rpriv"};
        sb->methods.push_back(std::move(mf));
    }
    {
        // 扩展方法（receiver 是 C 的类型）：impl 形态 + pub
        MethodFact mf;
        mf.sig.name = "ext";
        mf.sig.isPublic = true;
        mf.receiver = SymbolKey{cPath, "Rc"};
        mf.implIface = SymbolKey{bPath, "Iface"};
        sb->methods.push_back(std::move(mf));
    }
    {
        MethodFact mf;
        mf.sig.name = "extPriv";
        mf.sig.isPublic = false;
        mf.receiver = SymbolKey{cPath, "Rc"};
        mf.implIface = SymbolKey{bPath, "Iface"};
        sb->methods.push_back(std::move(mf));
    }
    {
        // receiver 非 owner 声明、且无 implIface ⇒ 不可见
        MethodFact mf;
        mf.sig.name = "noiface";
        mf.sig.isPublic = true;
        mf.receiver = SymbolKey{cPath, "Rc"};
        sb->methods.push_back(std::move(mf));
    }
    sb->finalizeIndexes();
    ctx.publish(std::move(sb));

    auto sc = makeSummary(cPath, "c", "aura_mod_c", /*anyPublic=*/true);
    addType(*sc, "Rc", true);
    {
        MethodFact mf;
        mf.sig.name = "cm";
        mf.sig.isPublic = true;
        mf.receiver = SymbolKey{cPath, "Rc"};
        sc->methods.push_back(std::move(mf));
    }
    sc->finalizeIndexes();
    ctx.publish(std::move(sc));

    auto sd = makeSummary(dPath, "d", "aura_mod_d", /*anyPublic=*/false);
    {
        // 扩展方法 + isPublic=false + anyPublic=false ⇒ isExported(false)=true
        MethodFact mf;
        mf.sig.name = "extAny";
        mf.sig.isPublic = false;
        mf.receiver = SymbolKey{cPath, "Rc"};
        mf.implIface = SymbolKey{dPath, "Iface"};
        sd->methods.push_back(std::move(mf));
    }
    sd->finalizeIndexes();
    ctx.publish(std::move(sd));

    // 本地 owner 恒 true（即使查不到方法）
    EXPECT_TRUE(ctx.visibleMethod(aPath, aPath, SymbolKey{bPath, "Rb"}, "anything"));
    // 直接 import；receiver 在 owner 自己声明 ⇒ 看接收者类型导出
    EXPECT_TRUE(ctx.visibleMethod(aPath, bPath, SymbolKey{bPath, "Rb"}, "size"));
    EXPECT_FALSE(ctx.visibleMethod(aPath, bPath, SymbolKey{bPath, "Rpriv"}, "privm"));
    // 扩展方法：implIface 有值 + isExported(sig.isPublic)
    EXPECT_TRUE(ctx.visibleMethod(aPath, bPath, SymbolKey{cPath, "Rc"}, "ext"));
    EXPECT_FALSE(ctx.visibleMethod(aPath, bPath, SymbolKey{cPath, "Rc"}, "extPriv"));
    EXPECT_FALSE(ctx.visibleMethod(aPath, bPath, SymbolKey{cPath, "Rc"}, "noiface"));
    // 传递 import（A→B→C，A 未直接 import C）⇒ false
    EXPECT_FALSE(ctx.visibleMethod(aPath, cPath, SymbolKey{cPath, "Rc"}, "cm"));
    // 索引未命中（方法名对不上 / receiver 对不上）
    EXPECT_FALSE(ctx.visibleMethod(aPath, bPath, SymbolKey{bPath, "Rb"}, "nope"));
    EXPECT_FALSE(ctx.visibleMethod(aPath, bPath, SymbolKey{bPath, "Rb2"}, "size"));
    // anyPublic=false ⇒ 全导出
    EXPECT_TRUE(ctx.visibleMethod(aPath, dPath, SymbolKey{cPath, "Rc"}, "extAny"));
    // 未知来源
    EXPECT_FALSE(ctx.visibleMethod("/mod/unknown.aura", bPath, SymbolKey{bPath, "Rb"}, "size"));
    // 未发布 owner
    EXPECT_FALSE(ctx.visibleMethod(aPath, "/mod/unpub.aura", SymbolKey{"/mod/unpub.aura", "R"}, "m"));
}

// ============================================================
// resolve：alias.T / alias::T / 裸名 / 泛型后缀 / Space 过滤
// ============================================================
TEST(MetadataContext, ResolvePrefixAliasBareAndSpace) {
    const std::string libPath = "/mod/lib.aura";
    const std::string mathPath = "/mod/math.aura";
    const std::string appPath = "/mod/app.aura";

    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(libPath, "lib", "aura_mod_lib"));
    entries.push_back(makeEntry(mathPath, "math", "aura_mod_math"));
    entries.push_back(makeEntry(appPath, "app", "aura_mod_app",
        {mkImport("L", libPath, "lib", "aura_mod_lib"),
         mkImport("L2", libPath, "lib", "aura_mod_lib"),
         mkImport("", mathPath, "math", "aura_mod_math")}));

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    auto slib = makeSummary(libPath, "lib", "aura_mod_lib");
    addType(*slib, "T", true);
    addType(*slib, "Stack", true);
    addType(*slib, "Dual", true);
    addFunc(*slib, "Dual", true);
    addFunc(*slib, "fn", true);
    ctx.publish(std::move(slib));

    auto smath = makeSummary(mathPath, "math", "aura_mod_math", /*anyPublic=*/true);
    addType(*smath, "Vec", true);
    addFunc(*smath, "dot", true);
    addType(*smath, "Hidden", false);
    ctx.publish(std::move(smath));

    auto sapp = makeSummary(appPath, "app", "aura_mod_app");
    addType(*sapp, "AppT", true);
    addFunc(*sapp, "appfn", true);
    ctx.publish(std::move(sapp));

    // alias.T
    auto r1 = ctx.resolve(appPath, "L.T");
    ASSERT_TRUE(r1.has_value());
    EXPECT_TRUE(r1->key == (SymbolKey{libPath, "T"}));
    EXPECT_TRUE(r1->kind == SymbolKind::Type);
    EXPECT_TRUE(r1->module == ctx.summary(libPath));
    EXPECT_EQ(r1->cppName, "L::T");
    EXPECT_EQ(r1->sourceName, "lib.T");
    EXPECT_FALSE(r1->isLocal);

    // alias::T（同一 target 的第二个别名）
    auto r2 = ctx.resolve(appPath, "L2::T");
    ASSERT_TRUE(r2.has_value());
    EXPECT_TRUE(r2->key == (SymbolKey{libPath, "T"}));
    EXPECT_EQ(r2->cppName, "L2::T");

    // 非别名 moduleName 前缀 → nsName::local
    auto r3 = ctx.resolve(appPath, "lib::T");
    ASSERT_TRUE(r3.has_value());
    EXPECT_EQ(r3->cppName, "aura_mod_lib::T");

    // C++ 命名空间前缀
    auto r4 = ctx.resolve(appPath, "aura_mod_lib::T");
    ASSERT_TRUE(r4.has_value());
    EXPECT_EQ(r4->cppName, "aura_mod_lib::T");

    // 剥类型实参 / 尾部 *
    auto r5 = ctx.resolve(appPath, "L.T<int>");
    ASSERT_TRUE(r5.has_value());
    EXPECT_EQ(r5->key.name, "T");
    auto r6 = ctx.resolve(appPath, "L.Stack<int>*");
    ASSERT_TRUE(r6.has_value());
    EXPECT_EQ(r6->key.name, "Stack");

    // 裸名：本模块
    auto r7 = ctx.resolve(appPath, "AppT");
    ASSERT_TRUE(r7.has_value());
    EXPECT_EQ(r7->key.modulePath, appPath);
    EXPECT_TRUE(r7->kind == SymbolKind::Type);
    EXPECT_TRUE(r7->isLocal);
    EXPECT_EQ(r7->cppName, "AppT");
    EXPECT_EQ(r7->sourceName, "AppT");

    // 裸名：导入（非别名 import ⇒ nsName::local）
    auto r8 = ctx.resolve(appPath, "Vec");
    ASSERT_TRUE(r8.has_value());
    EXPECT_TRUE(r8->key == (SymbolKey{mathPath, "Vec"}));
    EXPECT_TRUE(r8->kind == SymbolKind::Type);
    EXPECT_EQ(r8->cppName, "aura_mod_math::Vec");
    EXPECT_EQ(r8->sourceName, "math.Vec");
    EXPECT_FALSE(r8->isLocal);

    // 裸名带泛型后缀 / 指针
    auto r9 = ctx.resolve(appPath, "Vec<int>*");
    ASSERT_TRUE(r9.has_value());
    EXPECT_EQ(r9->key.name, "Vec");

    // 裸名导入 private（anyPublic=true）⇒ 不可见
    EXPECT_FALSE(ctx.resolve(appPath, "Hidden").has_value());

    // 裸名本模块函数
    auto raf = ctx.resolve(appPath, "appfn", CrossModuleContext::Space::Value);
    ASSERT_TRUE(raf.has_value());
    EXPECT_TRUE(raf->kind == SymbolKind::Value);
    EXPECT_EQ(raf->cppName, "appfn");

    // 裸名导入函数
    auto rf = ctx.resolve(appPath, "dot");
    ASSERT_TRUE(rf.has_value());
    EXPECT_TRUE(rf->kind == SymbolKind::Value);
    EXPECT_TRUE(rf->key == (SymbolKey{mathPath, "dot"}));
    EXPECT_EQ(rf->cppName, "aura_mod_math::dot");

    // 同一目标内先 type 后 func
    auto rdualAny = ctx.resolve(appPath, "L.Dual", CrossModuleContext::Space::Any);
    ASSERT_TRUE(rdualAny.has_value());
    EXPECT_TRUE(rdualAny->kind == SymbolKind::Type);
    auto rdualVal = ctx.resolve(appPath, "L.Dual", CrossModuleContext::Space::Value);
    ASSERT_TRUE(rdualVal.has_value());
    EXPECT_TRUE(rdualVal->kind == SymbolKind::Value);
    auto rdualTy = ctx.resolve(appPath, "L.Dual", CrossModuleContext::Space::Type);
    ASSERT_TRUE(rdualTy.has_value());
    EXPECT_TRUE(rdualTy->kind == SymbolKind::Type);

    // Space 过滤
    EXPECT_FALSE(ctx.resolve(appPath, "L.T", CrossModuleContext::Space::Value).has_value());
    EXPECT_FALSE(ctx.resolve(appPath, "L.fn", CrossModuleContext::Space::Type).has_value());
    auto rfn = ctx.resolve(appPath, "L.fn", CrossModuleContext::Space::Value);
    ASSERT_TRUE(rfn.has_value());
    EXPECT_TRUE(rfn->kind == SymbolKind::Value);
    EXPECT_EQ(rfn->cppName, "L::fn");

    // 未知名 / prefix 无 import 命中（不把 prefix 当本模块类型）
    EXPECT_FALSE(ctx.resolve(appPath, "L.NoSuch").has_value());
    EXPECT_FALSE(ctx.resolve(appPath, "NoSuch").has_value());
    EXPECT_FALSE(ctx.resolve(appPath, "AppT.x").has_value());
    EXPECT_FALSE(ctx.resolve(appPath, "").has_value());
    EXPECT_FALSE(ctx.resolve(appPath, "   ").has_value());
    // 未知来源
    EXPECT_FALSE(ctx.resolve("/mod/unknown.aura", "L.T").has_value());
    EXPECT_FALSE(ctx.resolve("/mod/unknown.aura", "Vec").has_value());
}

// ============================================================
// resolveTypeName：lib.Stack<int> / lib::Stack<int>
// ============================================================
TEST(MetadataContext, ResolveTypeNameGenericsAndAliases) {
    const std::string libPath = "/mod/lib.aura";
    const std::string appPath = "/mod/app.aura";

    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(libPath, "lib", "aura_mod_lib"));
    entries.push_back(makeEntry(appPath, "app", "aura_mod_app",
        {mkImport("L", libPath, "lib", "aura_mod_lib")}));

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    auto slib = makeSummary(libPath, "lib", "aura_mod_lib");
    addType(*slib, "Stack", true);
    addType(*slib, "Pt", true);
    addFunc(*slib, "fn", true);
    ctx.publish(std::move(slib));

    auto sapp = makeSummary(appPath, "app", "aura_mod_app");
    addType(*sapp, "AppT", true);
    ctx.publish(std::move(sapp));

    auto k1 = ctx.resolveTypeName(appPath, "lib.Stack<int>");
    ASSERT_TRUE(k1.has_value());
    EXPECT_TRUE(*k1 == (SymbolKey{libPath, "Stack"}));

    auto k2 = ctx.resolveTypeName(appPath, "lib::Stack<int>");
    ASSERT_TRUE(k2.has_value());
    EXPECT_TRUE(*k2 == (SymbolKey{libPath, "Stack"}));

    auto k3 = ctx.resolveTypeName(appPath, "L.Stack<int>");
    ASSERT_TRUE(k3.has_value());
    EXPECT_TRUE(*k3 == (SymbolKey{libPath, "Stack"}));

    auto k4 = ctx.resolveTypeName(appPath, "lib.Pt");
    ASSERT_TRUE(k4.has_value());
    EXPECT_EQ(k4->name, "Pt");

    auto k5 = ctx.resolveTypeName(appPath, "AppT");
    ASSERT_TRUE(k5.has_value());
    EXPECT_TRUE(*k5 == (SymbolKey{appPath, "AppT"}));

    // 函数名不是类型
    EXPECT_FALSE(ctx.resolveTypeName(appPath, "lib.fn").has_value());
    // 未知类型 / 空白
    EXPECT_FALSE(ctx.resolveTypeName(appPath, "lib.Nope").has_value());
    EXPECT_FALSE(ctx.resolveTypeName(appPath, "   ").has_value());
}

// ============================================================
// cppName：本地裸名 / 别名 / 非别名目标 nsName::
// ============================================================
TEST(MetadataContext, CppNameLocalAliasAndNamespace) {
    const std::string libPath = "/mod/lib.aura";
    const std::string mathPath = "/mod/math.aura";
    const std::string appPath = "/mod/app.aura";
    const std::string cPath = "/mod/c.aura";

    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(libPath, "lib", "aura_mod_lib"));
    entries.push_back(makeEntry(mathPath, "math", "aura_mod_math"));
    entries.push_back(makeEntry(appPath, "app", "aura_mod_app",
        {mkImport("L", libPath, "lib", "aura_mod_lib"),
         mkImport("", mathPath, "math", "aura_mod_math")}));
    entries.push_back(makeEntry(cPath, "c", "aura_mod_c"));

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    auto sapp = makeSummary(appPath, "app", "aura_mod_app");
    addType(*sapp, "AppT", true);
    ctx.publish(std::move(sapp));

    // 本地裸名
    EXPECT_EQ(ctx.cppName(appPath, SymbolKey{appPath, "AppT"}), "AppT");
    // 别名 import：alias::name
    EXPECT_EQ(ctx.cppName(appPath, SymbolKey{libPath, "T"}), "L::T");
    // 非别名直接 import / 传递来的类型：目标真实命名空间
    EXPECT_EQ(ctx.cppName(appPath, SymbolKey{mathPath, "Vec"}), "aura_mod_math::Vec");
    EXPECT_EQ(ctx.cppName(appPath, SymbolKey{cPath, "CObj"}), "aura_mod_c::CObj");
    // 未知来源 ⇒ 裸名兜底
    EXPECT_EQ(ctx.cppName("/mod/unknown.aura", SymbolKey{appPath, "AppT"}), "AppT");
}

// ============================================================
// adapterOwner / findImplConflicts
// ============================================================
TEST(MetadataContext, AdapterOwnerAndImplConflicts) {
    const std::string m1Path = "/mod/m1.aura";
    const std::string m2Path = "/mod/m2.aura";

    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(m1Path, "m1", "aura_mod_m1"));
    entries.push_back(makeEntry(m2Path, "m2", "aura_mod_m2"));

    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    const SymbolKey rec{"/mod/rec.aura", "Rec"};
    const SymbolKey iface{"/mod/iface.aura", "Iface"};

    auto m1 = makeSummary(m1Path, "m1", "aura_mod_m1");
    {
        ImplFact im;
        im.record = rec;
        im.iface = iface;
        im.ownerPath = m1Path;
        im.methodName = "m1";
        im.origin = Origin{"/mod/rec.aura", 10, 1};
        m1->impls.push_back(im);
        im.methodName = "m2";
        im.origin = Origin{"/mod/rec.aura", 11, 1};
        m1->impls.push_back(im);
    }
    ctx.publish(std::move(m1));

    // 同一 owner 多方法：合法，唯一 owner
    const ModuleSummary* owner = ctx.adapterOwner(rec, iface);
    ASSERT_TRUE(owner != nullptr);
    EXPECT_EQ(owner->id.path, m1Path);
    EXPECT_TRUE(ctx.findImplConflicts().empty());

    // 不匹配的 pair / 未发布模块
    EXPECT_EQ(ctx.adapterOwner(rec, SymbolKey{"/mod/iface.aura", "Other"}), nullptr);

    // 第二模块再声明同一 {record, iface} ⇒ 跨模块重复
    auto m2 = makeSummary(m2Path, "m2", "aura_mod_m2");
    {
        ImplFact im;
        im.record = rec;
        im.iface = iface;
        im.ownerPath = m2Path;
        im.methodName = "m3";
        im.origin = Origin{"/mod/rec.aura", 20, 1};
        m2->impls.push_back(im);
    }
    ctx.publish(std::move(m2));

    EXPECT_EQ(ctx.adapterOwner(rec, iface), nullptr);
    const auto conflicts = ctx.findImplConflicts();
    ASSERT_EQ(conflicts.size(), 1u);
    EXPECT_TRUE(conflicts[0].record == rec);
    EXPECT_TRUE(conflicts[0].iface == iface);
    ASSERT_EQ(conflicts[0].origins.size(), 3u);
    // origins 按 entries 顺序遍历：m1 的 2 条再 m2 的 1 条
    EXPECT_EQ(conflicts[0].origins[0].line, 10);
    EXPECT_EQ(conflicts[0].origins[1].line, 11);
    EXPECT_EQ(conflicts[0].origins[2].line, 20);
    EXPECT_EQ(conflicts[0].origins[0].file, "/mod/rec.aura");
}

// ============================================================
// typeId：确定性、与 publish 顺序无关、从 1 起、未知 = 0
// ============================================================
TEST(MetadataContext, TypeIdDeterministicAndPublishOrderIndependent) {
    const std::string aPath = "/mod/a.aura";
    const std::string bPath = "/mod/b.aura";

    auto buildIds = [&](int mode) {
        // feature-24 批 7（D5）：typeId 由 entries 序 × DeclSymbol 声明序分配（不再依赖
        //   summary 的 map 字典序 / publish 顺序）；entries 序 = a 再 b，模块内声明序固定。
        std::vector<ModuleEntry> entries;
        entries.push_back(makeEntry(aPath, "a", "aura_mod_a"));
        entries[0].decls = {
            mkDeclSym(aPath, "T1", DeclKind::Type, false),
            mkDeclSym(aPath, "T2", DeclKind::Type, true),
        };
        entries.push_back(makeEntry(bPath, "b", "aura_mod_b"));
        entries[1].decls = {
            mkDeclSym(bPath, "A", DeclKind::Type, false),
            mkDeclSym(bPath, "Z", DeclKind::Type, true),
        };
        CrossModuleContext ctx;
        ctx.buildDecls(std::move(entries));

        auto sa = makeSummary(aPath, "a", "aura_mod_a");
        addType(*sa, "T2", true);
        addType(*sa, "T1", false);
        auto sb = makeSummary(bPath, "b", "aura_mod_b");
        addType(*sb, "Z", true);
        addType(*sb, "A", false);

        if (mode == 0) {             // a 再 b
            ctx.publish(std::move(sa));
            ctx.publish(std::move(sb));
        } else if (mode == 1) {      // b 再 a（相反顺序）
            ctx.publish(std::move(sb));
            ctx.publish(std::move(sa));
        } else {                     // a、a 再 publish、b
            ctx.publish(std::move(sa));
            auto sa2 = makeSummary(aPath, "a", "aura_mod_a");
            addType(*sa2, "T1", false);
            addType(*sa2, "T2", true);
            ctx.publish(std::move(sa2));
            ctx.publish(std::move(sb));
        }
        return std::array<uint32_t, 5>{
            ctx.typeId(SymbolKey{aPath, "T1"}),
            ctx.typeId(SymbolKey{aPath, "T2"}),
            ctx.typeId(SymbolKey{bPath, "A"}),
            ctx.typeId(SymbolKey{bPath, "Z"}),
            ctx.typeId(SymbolKey{"/mod/unknown.aura", "X"})
        };
    };

    const auto ids0 = buildIds(0);
    const auto ids1 = buildIds(1);
    const auto ids2 = buildIds(2);

    EXPECT_EQ(ids0[0], 1u);   // 从 1 起
    EXPECT_EQ(ids0[1], 2u);
    EXPECT_EQ(ids0[2], 3u);
    EXPECT_EQ(ids0[3], 4u);
    EXPECT_EQ(ids0[4], 0u);   // 未知 key
    EXPECT_TRUE(ids0 == ids1);  // publish 顺序相反 → 同一 id 分配
    EXPECT_TRUE(ids0 == ids2);  // 同路径重复 publish → 结果一致
}

// ============================================================
// ModuleSummary 索引查询：finalizeIndexes / type / func / method / methodsOf
// ============================================================
TEST(MetadataContext, SummaryIndexQueries) {
    const std::string p = "/mod/s.aura";

    ModuleSummary s;
    s.id.path = p;
    s.id.moduleName = "s";
    s.id.nsName = "aura_mod_s";
    addType(s, "R", true);
    addFunc(s, "f", true);

    const SymbolKey rk{p, "R"};
    {
        MethodFact mf;
        mf.sig.name = "m";
        mf.receiver = rk;
        s.methods.push_back(std::move(mf));
    }
    {
        // 构造器：sig.name == 接收者类型本地名
        MethodFact mf;
        mf.isConstructor = true;
        mf.sig.name = "R";
        mf.receiver = rk;
        s.methods.push_back(std::move(mf));
    }
    {
        // 无 receiver 的方法不进索引
        MethodFact mf;
        mf.sig.name = "free";
        s.methods.push_back(std::move(mf));
    }
    s.finalizeIndexes();

    ASSERT_TRUE(s.type("R") != nullptr);
    EXPECT_EQ(s.type("R")->name, "R");
    EXPECT_EQ(s.type("Nope"), nullptr);
    ASSERT_TRUE(s.func("f") != nullptr);
    EXPECT_EQ(s.func("f")->sig.name, "f");
    EXPECT_EQ(s.func("Nope"), nullptr);

    // methodsByReceiver 建索引后可直接查
    EXPECT_EQ(s.methodsByReceiver.count(rk), 1u);
    ASSERT_EQ(s.methodsOf(rk).size(), 2u);

    const MethodFact* m = s.method(rk, "m");
    ASSERT_TRUE(m != nullptr);
    EXPECT_EQ(m->sig.name, "m");
    // method() 不区分 isConstructor
    const MethodFact* c = s.method(rk, "R");
    ASSERT_TRUE(c != nullptr);
    EXPECT_TRUE(c->isConstructor);
    // 无 receiver 的方法查不到 / 错误 receiver 查不到
    EXPECT_EQ(s.method(rk, "free"), nullptr);
    EXPECT_EQ(s.method(SymbolKey{p, "Other"}, "m"), nullptr);

    const auto& ms = s.methodsOf(rk);
    ASSERT_EQ(ms.size(), 2u);
    EXPECT_EQ(ms[0]->sig.name, "m");
    EXPECT_EQ(ms[1]->sig.name, "R");

    // 未命中返回函数内 static 空向量（引用稳定）
    const auto& empty1 = s.methodsOf(SymbolKey{p, "Other"});
    EXPECT_TRUE(empty1.empty());
    const auto& empty2 = s.methodsOf(SymbolKey{p, "Other"});
    EXPECT_TRUE(&empty1 == &empty2);
}

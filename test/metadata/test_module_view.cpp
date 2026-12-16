// ============================================================
// test_module_view.cpp — ModuleView（固定视角）单测
//
// 手工构造 ModuleEntry + ModuleSummary；不经 Sema/Builder。
// 覆盖：self/selfEntry/imports/selfPath、resolve/resolveTypeName/visible/
//       visibleMethod/cppName、typeFact/funcFact、method/ctor（本地/导入/泛型剥壳）、
//       defaultsOfFunc/defaultsOfCtor/defaultsOfMethod、isKnownTypeName（本地/导入/内置/
//       内置接口/剥壳）、isCoroutineFunc/isCoroutineMethod、adapterOwnedHere/
//       adapterCppName（本模块/他模块/wantImpl）、adapterOwner 冲突。
// ============================================================
#include "framework/test_framework.h"

#include "Metadata/ModuleView.h"
#include "Metadata/CrossModuleContext.h"
#include "Metadata/ModuleSummary.h"
#include "Module/ModuleManager.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace aura_test;
using namespace Aura;
using namespace Aura::meta;

namespace {

const std::string kLibPath = "/mod/lib.aura";
const std::string kAppPath = "/mod/app.aura";
const std::string kOtherPath = "/mod/other.aura";
const std::string kRecSourcePath = "/mod/rec.aura";
const std::string kIfaceSourcePath = "/mod/iface.aura";

// 默认值 AST 占位节点（只比较指针，不解引用）
const IntLiteral kDefA;
const IntLiteral kDefB;

ModuleEntry makeEntry(const std::string& path, const std::string& moduleName,
                      const std::string& nsName,
                      std::vector<ImportEdge> imports = {}) {
    ModuleEntry e;
    e.id.path = path;
    e.id.moduleName = moduleName;
    e.id.nsName = nsName;
    e.imports = std::move(imports);
    return e;
}

ImportEdge mkImport(const std::string& alias, const std::string& targetPath,
                    const std::string& moduleName, const std::string& nsName) {
    ImportEdge e;
    e.alias = alias;
    e.targetPath = targetPath;
    e.moduleName = moduleName;
    e.nsName = nsName;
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

MethodFact makeMethod(const SymbolKey& recv, const std::string& name,
                      bool isPublic = true) {
    MethodFact mf;
    mf.sig.name = name;
    mf.sig.isPublic = isPublic;
    mf.receiver = recv;
    return mf;
}

// 公共基底：lib（类型 Pt/Stack、函数 fn/cfn、Stack 方法 size/co/构造器）+
// app（类型 AppRec、函数 lcfn/sfn、AppRec 方法 go/构造器、impl Rec/Iface）+
// other（impl Widget/Tool）
void buildBase(CrossModuleContext& ctx) {
    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(kLibPath, "lib", "aura_mod_lib"));
    entries.push_back(makeEntry(kAppPath, "app", "aura_mod_app",
        {mkImport("", kLibPath, "lib", "aura_mod_lib")}));
    entries.push_back(makeEntry(kOtherPath, "other", "aura_mod_other"));
    ctx.buildDecls(std::move(entries));

    // ---- lib ----
    auto slib = makeSummary(kLibPath, "lib", "aura_mod_lib");
    addType(*slib, "Pt", true);
    addType(*slib, "Stack", true);

    {
        FuncFact ff;
        ff.sig.name = "fn";
        ff.sig.isPublic = true;
        ff.isPublic = true;
        {
            ParamFact p;
            p.name = "a";
            p.defaultExpr = nullptr;
            ff.sig.params.push_back(std::move(p));
        }
        {
            ParamFact p;
            p.name = "b";
            p.defaultExpr = &kDefA;
            p.hasDefault = true;
            ff.sig.params.push_back(std::move(p));
        }
        slib->funcs.emplace("fn", std::move(ff));
    }
    {
        FuncFact ff;
        ff.sig.name = "cfn";
        ff.sig.isCoroutine = true;
        ff.sig.isPublic = true;
        ff.isPublic = true;
        slib->funcs.emplace("cfn", std::move(ff));
    }

    const SymbolKey libStack{kLibPath, "Stack"};
    {
        MethodFact mf = makeMethod(libStack, "size");
        ParamFact p;
        p.name = "limit";
        p.defaultExpr = &kDefB;
        p.hasDefault = true;
        mf.sig.params.push_back(std::move(p));
        slib->methods.push_back(std::move(mf));
    }
    {
        MethodFact mf = makeMethod(libStack, "Stack");
        mf.isConstructor = true;
        ParamFact p;
        p.name = "cap";
        p.defaultExpr = &kDefA;
        p.hasDefault = true;
        mf.sig.params.push_back(std::move(p));
        slib->methods.push_back(std::move(mf));
    }
    {
        // isConstructor 但 sig.name != 类型本地名 ⇒ ctor() 不得命中
        MethodFact mf = makeMethod(libStack, "NotStack");
        mf.isConstructor = true;
        slib->methods.push_back(std::move(mf));
    }
    {
        MethodFact mf = makeMethod(libStack, "co");
        mf.sig.isCoroutine = true;
        slib->methods.push_back(std::move(mf));
    }
    slib->finalizeIndexes();
    ctx.publish(std::move(slib));

    // ---- app ----
    auto sapp = makeSummary(kAppPath, "app", "aura_mod_app");
    addType(*sapp, "AppRec", true);
    {
        FuncFact ff;
        ff.sig.name = "lcfn";
        ff.sig.isCoroutine = true;
        ff.sig.isPublic = true;
        ff.isPublic = true;
        sapp->funcs.emplace("lcfn", std::move(ff));
    }
    {
        FuncFact ff;
        ff.sig.name = "sfn";
        ff.sig.isPublic = true;
        ff.isPublic = true;
        sapp->funcs.emplace("sfn", std::move(ff));
    }
    const SymbolKey appRec{kAppPath, "AppRec"};
    {
        MethodFact mf = makeMethod(appRec, "go");
        ParamFact p;
        p.name = "x";
        p.defaultExpr = &kDefB;
        p.hasDefault = true;
        mf.sig.params.push_back(std::move(p));
        sapp->methods.push_back(std::move(mf));
    }
    {
        MethodFact mf = makeMethod(appRec, "AppRec");
        mf.isConstructor = true;
        sapp->methods.push_back(std::move(mf));
    }
    {
        // impl 在 app 本模块
        ImplFact im;
        im.record = SymbolKey{kRecSourcePath, "Rec"};
        im.iface = SymbolKey{kIfaceSourcePath, "Iface"};
        im.methodName = "m";
        im.ownerPath = kAppPath;
        sapp->impls.push_back(std::move(im));
    }
    sapp->finalizeIndexes();
    ctx.publish(std::move(sapp));

    // ---- other ----
    auto sother = makeSummary(kOtherPath, "other", "aura_mod_other");
    {
        // impl 在 other（app 视角看是他模块 owner）
        ImplFact im;
        im.record = SymbolKey{kRecSourcePath, "Widget"};
        im.iface = SymbolKey{kIfaceSourcePath, "Tool"};
        im.methodName = "run";
        im.ownerPath = kOtherPath;
        sother->impls.push_back(std::move(im));
    }
    sother->finalizeIndexes();
    ctx.publish(std::move(sother));
}

} // namespace

// ============================================================
// self / selfEntry / imports / selfPath / summaryOf
// ============================================================
TEST(ModuleView, SelfEntryImportsAndSummaryOf) {
    CrossModuleContext ctx;
    buildBase(ctx);
    ModuleView view(ctx, kAppPath);

    EXPECT_EQ(view.selfPath(), kAppPath);
    EXPECT_EQ(view.self().id.moduleName, "app");
    EXPECT_EQ(view.selfEntry().id.path, kAppPath);
    ASSERT_EQ(view.imports().size(), 1u);
    EXPECT_EQ(view.imports()[0].targetPath, kLibPath);
    EXPECT_EQ(view.imports()[0].moduleName, "lib");

    EXPECT_EQ(view.summaryOf(SymbolKey{kLibPath, "Pt"}), ctx.summary(kLibPath));
    EXPECT_EQ(view.summaryOf(SymbolKey{"/mod/none.aura", "X"}), nullptr);
}

// ============================================================
// resolve / resolveTypeName / visible / cppName / typeFact / funcFact
// ============================================================
TEST(ModuleView, ResolveAndTypeFuncFacts) {
    CrossModuleContext ctx;
    buildBase(ctx);
    ModuleView view(ctx, kAppPath);

    auto r = view.resolve("lib.Pt");
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(r->key == (SymbolKey{kLibPath, "Pt"}));
    EXPECT_TRUE(r->kind == SymbolKind::Type);

    auto rt = view.resolve("lib.Pt", CrossModuleContext::Space::Type);
    ASSERT_TRUE(rt.has_value());
    EXPECT_FALSE(view.resolve("lib.Pt", CrossModuleContext::Space::Value).has_value());

    auto rn = view.resolveTypeName("lib.Stack<int>");
    ASSERT_TRUE(rn.has_value());
    EXPECT_TRUE(*rn == (SymbolKey{kLibPath, "Stack"}));

    // 裸名导入
    auto rb = view.resolve("Pt");
    ASSERT_TRUE(rb.has_value());
    EXPECT_TRUE(rb->key == (SymbolKey{kLibPath, "Pt"}));
    EXPECT_EQ(rb->cppName, "aura_mod_lib::Pt");

    auto rf = view.resolve("fn");
    ASSERT_TRUE(rf.has_value());
    EXPECT_TRUE(rf->key == (SymbolKey{kLibPath, "fn"}));
    EXPECT_TRUE(rf->kind == SymbolKind::Value);

    // visible 转发
    EXPECT_TRUE(view.visible(SymbolKey{kLibPath, "Pt"}));
    EXPECT_TRUE(view.visible(SymbolKey{kAppPath, "AppRec"}));
    EXPECT_FALSE(view.visible(SymbolKey{kLibPath, "Pt"}, /*comptime=*/true));

    // cppName 转发
    EXPECT_EQ(view.cppName(SymbolKey{kAppPath, "AppRec"}), "AppRec");
    EXPECT_EQ(view.cppName(SymbolKey{kLibPath, "Pt"}), "aura_mod_lib::Pt");

    const TypeFact* tf = view.typeFact("lib.Pt");
    ASSERT_TRUE(tf != nullptr);
    EXPECT_EQ(tf->name, "Pt");
    EXPECT_TRUE(view.typeFact("Pt") != nullptr);
    EXPECT_TRUE(view.typeFact("lib.Stack") != nullptr);
    EXPECT_EQ(view.typeFact("lib.fn"), nullptr);
    EXPECT_EQ(view.typeFact("lib.Nope"), nullptr);

    const FuncFact* ff = view.funcFact("lib.fn");
    ASSERT_TRUE(ff != nullptr);
    EXPECT_EQ(ff->sig.name, "fn");
    EXPECT_TRUE(view.funcFact("fn") != nullptr);
    EXPECT_EQ(view.funcFact("lib.Pt"), nullptr);
    EXPECT_EQ(view.funcFact("nope"), nullptr);
}

// ============================================================
// method / ctor
// ============================================================
TEST(ModuleView, MethodAndCtorLookup) {
    CrossModuleContext ctx;
    buildBase(ctx);
    ModuleView view(ctx, kAppPath);

    // 本模块方法
    const MethodFact* gm = view.method("AppRec", "go");
    ASSERT_TRUE(gm != nullptr);
    EXPECT_EQ(gm->sig.name, "go");
    EXPECT_EQ(view.method("lib.Pt", "go"), nullptr);

    // 导入类型的方法（receiver 声明模块）
    const MethodFact* sm = view.method("lib.Stack", "size");
    ASSERT_TRUE(sm != nullptr);
    EXPECT_EQ(sm->sig.name, "size");
    // 泛型 / 指针拼写剥壳后仍命中
    const MethodFact* sm2 = view.method("lib.Stack<int>", "size");
    ASSERT_TRUE(sm2 != nullptr);
    EXPECT_EQ(sm2, sm);
    const MethodFact* sm3 = view.method("Stack<int>*", "size");
    ASSERT_TRUE(sm3 != nullptr);
    EXPECT_EQ(sm3, sm);
    EXPECT_EQ(view.method("lib.Stack", "nope"), nullptr);

    // 构造器：isConstructor && sig.name == 接收者类型本地名
    const MethodFact* c = view.ctor("lib.Stack");
    ASSERT_TRUE(c != nullptr);
    EXPECT_TRUE(c->isConstructor);
    EXPECT_EQ(c->sig.name, "Stack");
    const MethodFact* c2 = view.ctor("Stack<int>");
    ASSERT_TRUE(c2 != nullptr);
    EXPECT_EQ(c2, c);
    EXPECT_EQ(view.ctor("lib.Pt"), nullptr);   // Pt 无构造器方法

    // 本地构造器（m->id.path == selfPath_，直接返回）
    const MethodFact* lc = view.ctor("AppRec");
    ASSERT_TRUE(lc != nullptr);
    EXPECT_TRUE(lc->isConstructor);
    EXPECT_EQ(lc->sig.name, "AppRec");
}

// ============================================================
// defaultsOfFunc / defaultsOfCtor / defaultsOfMethod
// ============================================================
TEST(ModuleView, DefaultsOf) {
    CrossModuleContext ctx;
    buildBase(ctx);
    ModuleView view(ctx, kAppPath);

    const auto df = view.defaultsOfFunc("lib.fn");
    ASSERT_EQ(df.size(), 2u);
    EXPECT_EQ(df[0], nullptr);
    EXPECT_EQ(df[1], &kDefA);
    EXPECT_TRUE(view.defaultsOfFunc("lib.Nope").empty());
    EXPECT_TRUE(view.defaultsOfFunc("lib.Pt").empty());

    const auto dc = view.defaultsOfCtor("lib.Stack");
    ASSERT_EQ(dc.size(), 1u);
    EXPECT_EQ(dc[0], &kDefA);
    EXPECT_TRUE(view.defaultsOfCtor("lib.Pt").empty());
    EXPECT_TRUE(view.defaultsOfCtor("NoSuchType").empty());

    const auto dm = view.defaultsOfMethod("lib.Stack", "size");
    ASSERT_EQ(dm.size(), 1u);
    EXPECT_EQ(dm[0], &kDefB);
    EXPECT_TRUE(view.defaultsOfMethod("lib.Stack", "nope").empty());

    const auto dlm = view.defaultsOfMethod("AppRec", "go");
    ASSERT_EQ(dlm.size(), 1u);
    EXPECT_EQ(dlm[0], &kDefB);
}

// ============================================================
// isKnownTypeName：本地 / 导入 / 内置 / 内置接口 / 剥壳
// ============================================================
TEST(ModuleView, IsKnownTypeName) {
    CrossModuleContext ctx;
    buildBase(ctx);
    ModuleView view(ctx, kAppPath);

    // 本地类型
    EXPECT_TRUE(view.isKnownTypeName("AppRec"));
    // 导入类型（限定 / 裸名）
    EXPECT_TRUE(view.isKnownTypeName("lib.Pt"));
    EXPECT_TRUE(view.isKnownTypeName("Pt"));
    // 剥类型实参与 *
    EXPECT_TRUE(view.isKnownTypeName("Stack<int>*"));
    EXPECT_TRUE(view.isKnownTypeName("lib.Stack<int>*"));
    // 内置（BuiltinRegistry 硬编码条目）
    EXPECT_TRUE(view.isKnownTypeName("int"));
    EXPECT_TRUE(view.isKnownTypeName("string"));
    EXPECT_TRUE(view.isKnownTypeName("Io"));
    EXPECT_TRUE(view.isKnownTypeName("Optional"));
    // 未知
    EXPECT_FALSE(view.isKnownTypeName("NoSuchType"));
    EXPECT_FALSE(view.isKnownTypeName("lib.NoSuchType"));

    // 内置接口名（interfaces.aurai 的 auraiInterfaces）：
    // 加载 builtin aurai 后 Stringer/Comparable/Iterator 进入注册表。
    ModuleManager::loadBuiltinAurai();
    EXPECT_TRUE(view.isKnownTypeName("Stringer"));
    EXPECT_TRUE(view.isKnownTypeName("Comparable"));
    EXPECT_TRUE(view.isKnownTypeName("Iterator"));
}

// ============================================================
// isCoroutineFunc / isCoroutineMethod
// ============================================================
TEST(ModuleView, CoroutineQueries) {
    CrossModuleContext ctx;
    buildBase(ctx);
    ModuleView view(ctx, kAppPath);

    EXPECT_TRUE(view.isCoroutineFunc("lib.cfn"));
    EXPECT_TRUE(view.isCoroutineFunc("cfn"));       // 裸名导入
    EXPECT_FALSE(view.isCoroutineFunc("lib.fn"));
    EXPECT_TRUE(view.isCoroutineFunc("lcfn"));      // 本地
    EXPECT_FALSE(view.isCoroutineFunc("sfn"));
    EXPECT_FALSE(view.isCoroutineFunc("lib.Nope"));
    EXPECT_FALSE(view.isCoroutineFunc("NoSuchFn"));

    EXPECT_TRUE(view.isCoroutineMethod("lib.Stack", "co"));
    EXPECT_FALSE(view.isCoroutineMethod("lib.Stack", "size"));
    EXPECT_FALSE(view.isCoroutineMethod("lib.Stack", "nope"));
    EXPECT_FALSE(view.isCoroutineMethod("lib.Nope", "co"));
}

// ============================================================
// visibleMethod 转发 / adapterOwnedHere / adapterCppName / adapterOwner
// ============================================================
TEST(ModuleView, VisibleMethodAndAdapterOwnership) {
    CrossModuleContext ctx;
    buildBase(ctx);
    ModuleView view(ctx, kAppPath);

    // visibleMethod 转发（fromPath = selfPath_）
    EXPECT_TRUE(view.visibleMethod(kLibPath, SymbolKey{kLibPath, "Stack"}, "size"));
    EXPECT_FALSE(view.visibleMethod(kLibPath, SymbolKey{kLibPath, "Stack"}, "nope"));
    EXPECT_TRUE(view.visibleMethod(kAppPath, SymbolKey{kAppPath, "AppRec"}, "go"));  // 本地 owner
    EXPECT_FALSE(view.visibleMethod(kOtherPath, SymbolKey{kOtherPath, "Whatever"}, "m")); // 未 import

    // impl 在 app 本模块 ⇒ 裸名；wantImpl 追加 "::<method>Impl"
    const SymbolKey rec{kRecSourcePath, "Rec"};
    const SymbolKey iface{kIfaceSourcePath, "Iface"};
    const ModuleSummary* owner = view.adapterOwner(rec, iface);
    ASSERT_TRUE(owner != nullptr);
    EXPECT_EQ(owner->id.path, kAppPath);
    EXPECT_TRUE(view.adapterOwnedHere(rec, iface));
    EXPECT_EQ(view.adapterCppName(rec, iface, "m", /*wantImpl=*/false), "RecIface");
    EXPECT_EQ(view.adapterCppName(rec, iface, "m", /*wantImpl=*/true), "RecIface::mImpl");

    // impl 在 other ⇒ owner nsName::；app 视角 adapterOwnedHere=false
    const SymbolKey wrec{kRecSourcePath, "Widget"};
    const SymbolKey wiface{kIfaceSourcePath, "Tool"};
    const ModuleSummary* wowner = view.adapterOwner(wrec, wiface);
    ASSERT_TRUE(wowner != nullptr);
    EXPECT_EQ(wowner->id.path, kOtherPath);
    EXPECT_FALSE(view.adapterOwnedHere(wrec, wiface));
    EXPECT_EQ(view.adapterCppName(wrec, wiface, "run", /*wantImpl=*/false),
              "aura_mod_other::WidgetTool");
    EXPECT_EQ(view.adapterCppName(wrec, wiface, "run", /*wantImpl=*/true),
              "aura_mod_other::WidgetTool::runImpl");

    // 无 impl ⇒ nullptr / 空串
    EXPECT_EQ(view.adapterOwner(rec, wiface), nullptr);
    EXPECT_FALSE(view.adapterOwnedHere(rec, wiface));
    EXPECT_EQ(view.adapterCppName(rec, wiface, "m", false), "");
    EXPECT_EQ(view.adapterCppName(rec, wiface, "m", true), "");
}

// ============================================================
// adapterOwner 冲突：两模块同 pair ⇒ nullopt；adapterCppName 空串
// ============================================================
TEST(ModuleView, AdapterConflictYieldsEmptyName) {
    std::vector<ModuleEntry> entries;
    entries.push_back(makeEntry(kAppPath, "app", "aura_mod_app"));
    entries.push_back(makeEntry(kOtherPath, "other", "aura_mod_other"));
    CrossModuleContext ctx;
    ctx.buildDecls(std::move(entries));

    const SymbolKey rec{kRecSourcePath, "Rec"};
    const SymbolKey iface{kIfaceSourcePath, "Iface"};

    auto sapp = makeSummary(kAppPath, "app", "aura_mod_app");
    {
        ImplFact im;
        im.record = rec;
        im.iface = iface;
        im.methodName = "a";
        im.ownerPath = kAppPath;
        sapp->impls.push_back(std::move(im));
    }
    ctx.publish(std::move(sapp));

    auto sother = makeSummary(kOtherPath, "other", "aura_mod_other");
    {
        ImplFact im;
        im.record = rec;
        im.iface = iface;
        im.methodName = "b";
        im.ownerPath = kOtherPath;
        sother->impls.push_back(std::move(im));
    }
    ctx.publish(std::move(sother));

    ModuleView view(ctx, kAppPath);
    EXPECT_EQ(view.adapterOwner(rec, iface), nullptr);
    EXPECT_FALSE(view.adapterOwnedHere(rec, iface));
    EXPECT_EQ(view.adapterCppName(rec, iface, "a", false), "");
    EXPECT_EQ(view.adapterCppName(rec, iface, "a", true), "");
}

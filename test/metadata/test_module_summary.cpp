// ============================================================
// test_module_summary.cpp — P2-1：ModuleSummaryBuilder 字段完整性 + 影子对照
//
// 驱动：parseSource（test_helpers）→ 独立 SemAnalyzer（setCrossModule + analyze）
//       → buildSummary（build 内 finalizeIndexes + CoroAnalysis::run）。
// 覆盖：types/funcs/methods/ctors/接口默认方法/impls/ctFacts/methodsByReceiver/
//       portableDefault/closureReturn/anyPublic/isExported/核心字段不变量。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include "Metadata/CrossModuleContext.h"
#include "Metadata/ModuleSummary.h"
#include "Metadata/ModuleSummaryBuilder.h"
#include "Metadata/TypeFacts.h"
#include "AST/Stmt.h"
#include "Sema/SemAnalyzer.h"

#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace aura_test;
using namespace Aura;
using namespace Aura::meta;

namespace {

const std::string kPath = "/mod/test.aura";

void installCtx(CrossModuleContext& ctx) {
    std::vector<ModuleEntry> entries;
    ModuleEntry e;
    e.id.path = kPath;
    e.id.moduleName = "test";
    e.id.nsName = "aura_mod_test";
    e.id.order = 0;
    entries.push_back(std::move(e));
    ctx.buildDecls(std::move(entries));
}

std::string errorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (const auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

#define EXPECT_SEMA_OK(diag)                                                  \
    do {                                                                      \
        if ((diag).hasErrors())                                               \
            aura_test::fail(__FILE__, __LINE__,                               \
                std::string("unexpected errors: ") + errorsOf(diag));         \
    } while (0)

const FunDecl* findFun(const Program& program, const std::string& name) {
    for (const auto& d : program.decls) {
        if (auto* f = dynamic_cast<const FunDecl*>(d.get()))
            if (f->name == name) return f;
    }
    return nullptr;
}

const MethodDecl* findMethod(const Program& program, const std::string& name,
                             bool isCtor = false) {
    for (const auto& d : program.decls) {
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get()))
            if (m->name == name && m->isConstructor == isCtor) return m;
    }
    return nullptr;
}

// 常用源码：record / enum / interface（含默认方法）/ 泛型别名 / 函数（默认值、where、
// throws、F 家族）/ 方法 / 构造器 / 显式 impl / #fun / #type / #const
const std::string kFullSrc =
    "pub type Point = { x: int, y: int }\n"
    "pub enum type Color = { Red, Blue }\n"
    "pub interface Shape {\n"
    "    area() -> int\n"
    "    label() -> string { return \"shape\" }\n"
    "}\n"
    "interface Cmp { cmp(other: int) -> int }\n"
    "type Transform<T> = fun(T) -> T\n"
    "type Pair<A, B> = { a: A, b: B }\n"
    "pub fun add(a: int, b: int = 1 + 2) -> int { return a + b }\n"
    "pub fun boom(a: int = 0) throws -> int { return a }\n"
    "fun privateFn(v: int) -> int { return v }\n"
    "pub fun genOne(a: <T>) -> T where { T impl Cmp } { return a }\n"
    "fun make_adder(inc: <T>) -> fun(T) -> T { return fun(x: T) -> T { return x + inc } }\n"
    "fun pass(f: Transform<T>) -> Transform<T> { return f }\n"
    "pub fun (self Point) sum() -> int { return self.x + self.y }\n"
    "pub fun (self Point) Point(x: int, y: int = 0) { self.x = x; self.y = y }\n"
    "pub fun (self Point impl Shape) area() -> int { return self.x * self.y }\n"
    "#fun hash_fun(x: int) -> int { return x }\n"
    "#type Tag = { name: string }\n"
    "#const HConst = 1\n";

} // namespace

// ============================================================
// 字段完整性
// ============================================================
TEST(ModuleSummaryBuilder, BuildFullSummary) {
    DiagnosticEngine diag;
    ModuleManager::loadBuiltinAurai();
    auto program = parseSource(kFullSrc, diag);
    ASSERT_TRUE(program != nullptr);
    CrossModuleContext ctx;
    installCtx(ctx);
    SemAnalyzer sema(diag);
    sema.setCrossModule(&ctx, kPath);
    const bool ok = sema.analyze(*program);
    EXPECT_SEMA_OK(diag);
    ASSERT_TRUE(ok);

    auto summary = sema.buildSummary(*program);
    ASSERT_TRUE(summary != nullptr);

    // ---- id / anyPublic ----
    EXPECT_EQ(summary->id.path, kPath);
    EXPECT_EQ(summary->id.moduleName, "test");
    EXPECT_EQ(summary->id.nsName, "aura_mod_test");
    EXPECT_TRUE(summary->anyPublic);
    EXPECT_TRUE(summary->isExported(true));
    EXPECT_FALSE(summary->isExported(false));

    // ---- types ----
    ASSERT_EQ(summary->types.size(), 6u);
    const TypeFact* pt = summary->type("Point");
    ASSERT_TRUE(pt != nullptr);
    EXPECT_TRUE(pt->kind == TypeFact::Kind::Record);
    EXPECT_TRUE(pt->type != nullptr);
    EXPECT_TRUE(pt->typeParams.empty());
    EXPECT_TRUE(pt->isPublic);
    EXPECT_TRUE(pt->origin.line > 0);
    EXPECT_TRUE(pt->origin.file == kPath);
    EXPECT_FALSE(pt->aliasIsFunc);
    EXPECT_TRUE(pt->aliasTemplateParams.empty());

    const TypeFact* color = summary->type("Color");
    ASSERT_TRUE(color != nullptr);
    EXPECT_TRUE(color->kind == TypeFact::Kind::Enum);
    EXPECT_TRUE(color->type != nullptr);
    EXPECT_TRUE(color->isPublic);

    const TypeFact* shape = summary->type("Shape");
    ASSERT_TRUE(shape != nullptr);
    EXPECT_TRUE(shape->kind == TypeFact::Kind::Interface);
    EXPECT_TRUE(shape->type == nullptr);   // B11：接口 type 恒空
    EXPECT_TRUE(shape->isPublic);

    const TypeFact* cmp = summary->type("Cmp");
    ASSERT_TRUE(cmp != nullptr);
    EXPECT_TRUE(cmp->kind == TypeFact::Kind::Interface);
    EXPECT_FALSE(cmp->isPublic);       // 私有声明也在 summary 里
    EXPECT_TRUE(cmp->type == nullptr);

    const TypeFact* tr = summary->type("Transform");
    ASSERT_TRUE(tr != nullptr);
    EXPECT_TRUE(tr->kind == TypeFact::Kind::Alias);
    EXPECT_TRUE(tr->type != nullptr);
    EXPECT_FALSE(tr->isPublic);
    EXPECT_TRUE(tr->aliasIsFunc);      // fun(T) -> T 别名
    ASSERT_EQ(tr->aliasTemplateParams.size(), 1u);
    EXPECT_EQ(tr->aliasTemplateParams[0], "T");
    ASSERT_EQ(tr->typeParams.size(), 1u);
    EXPECT_EQ(tr->typeParams[0], "T");

    const TypeFact* pair = summary->type("Pair");
    ASSERT_TRUE(pair != nullptr);
    EXPECT_TRUE(pair->kind == TypeFact::Kind::Record);
    EXPECT_TRUE(pair->type != nullptr);
    EXPECT_FALSE(pair->isPublic);
    EXPECT_FALSE(pair->aliasIsFunc);
    ASSERT_EQ(pair->aliasTemplateParams.size(), 2u);
    EXPECT_EQ(pair->aliasTemplateParams[0], "A");
    EXPECT_EQ(pair->aliasTemplateParams[1], "B");
    ASSERT_EQ(pair->typeParams.size(), 2u);

    // ---- funcs ----
    ASSERT_EQ(summary->funcs.size(), 6u);
    const FunDecl* addDecl = findFun(*program, "add");
    ASSERT_TRUE(addDecl != nullptr);
    const FuncFact* add = summary->func("add");
    ASSERT_TRUE(add != nullptr);
    EXPECT_TRUE(add->isPublic);
    EXPECT_TRUE(add->sig.isPublic);
    EXPECT_TRUE(add->sig.returnType != nullptr);
    EXPECT_FALSE(add->sig.throws);
    EXPECT_TRUE(add->closureReturn == ClosureReturnKind::None);
    ASSERT_EQ(add->sig.params.size(), 2u);
    EXPECT_EQ(add->sig.params[0].name, "a");
    EXPECT_TRUE(add->sig.params[0].type != nullptr);
    EXPECT_TRUE(add->sig.params[0].typeAst == addDecl->params[0].type.get());
    EXPECT_EQ(add->sig.params[0].defaultExpr, nullptr);
    EXPECT_FALSE(add->sig.params[0].hasDefault);
    EXPECT_TRUE(add->sig.params[0].portableDefault);
    EXPECT_EQ(add->sig.params[1].name, "b");
    EXPECT_TRUE(add->sig.params[1].defaultExpr == addDecl->params[1].defaultExpr.get());
    EXPECT_TRUE(add->sig.params[1].hasDefault);
    EXPECT_TRUE(add->sig.params[1].portableDefault);   // 1 + 2 可折叠
    EXPECT_TRUE(add->sig.origin.line > 0);

    const FuncFact* boom = summary->func("boom");
    ASSERT_TRUE(boom != nullptr);
    EXPECT_TRUE(boom->sig.throws);
    ASSERT_EQ(boom->sig.params.size(), 1u);
    EXPECT_TRUE(boom->sig.params[0].hasDefault);
    EXPECT_TRUE(boom->sig.params[0].portableDefault);

    const FuncFact* priv = summary->func("privateFn");
    ASSERT_TRUE(priv != nullptr);
    EXPECT_FALSE(priv->isPublic);
    EXPECT_FALSE(priv->sig.isPublic);

    const FuncFact* genOne = summary->func("genOne");
    ASSERT_TRUE(genOne != nullptr);
    const FunDecl* genDecl = findFun(*program, "genOne");
    ASSERT_TRUE(genDecl != nullptr);
    EXPECT_TRUE(genOne->sig.where == genDecl->where.get());
    EXPECT_TRUE(genOne->sig.where != nullptr);
    EXPECT_TRUE(genOne->closureReturn == ClosureReturnKind::None);

    const FuncFact* adder = summary->func("make_adder");
    ASSERT_TRUE(adder != nullptr);
    EXPECT_TRUE(adder->closureReturn == ClosureReturnKind::GcUClosure);

    const FuncFact* pass = summary->func("pass");
    ASSERT_TRUE(pass != nullptr);
    EXPECT_TRUE(pass->closureReturn == ClosureReturnKind::AliasTransparent);

    // ---- methods：普通方法 ----
    const SymbolKey pointKey{kPath, "Point"};
    const SymbolKey shapeKey{kPath, "Shape"};
    const MethodFact* sum = summary->method(pointKey, "sum");
    ASSERT_TRUE(sum != nullptr);
    EXPECT_FALSE(sum->isConstructor);
    EXPECT_TRUE(sum->receiver == pointKey);
    EXPECT_EQ(sum->receiverSpelling, "Point");
    EXPECT_TRUE(sum->decl != nullptr);
    EXPECT_EQ(sum->ifaceDefaultDecl, nullptr);
    EXPECT_FALSE(sum->hasDefaultBody);
    EXPECT_TRUE(sum->sig.isPublic);
    EXPECT_TRUE(sum->sig.returnType != nullptr);
    EXPECT_FALSE(sum->implIface.has_value());
    EXPECT_FALSE(sum->sig.isCoroutine);

    // ---- methods：构造器 ----
    const MethodFact* ctor = summary->method(pointKey, "Point");
    ASSERT_TRUE(ctor != nullptr);
    EXPECT_TRUE(ctor->isConstructor);
    EXPECT_TRUE(ctor->receiver == pointKey);
    EXPECT_EQ(ctor->sig.name, "Point");
    ASSERT_TRUE(ctor->decl != nullptr);
    EXPECT_TRUE(ctor->decl->isConstructor);
    EXPECT_EQ(ctor->ifaceDefaultDecl, nullptr);
    EXPECT_FALSE(ctor->hasDefaultBody);
    EXPECT_TRUE(ctor->sig.returnType != nullptr);
    ASSERT_EQ(ctor->sig.params.size(), 2u);
    EXPECT_EQ(ctor->sig.params[1].name, "y");
    EXPECT_TRUE(ctor->sig.params[1].defaultExpr != nullptr);
    EXPECT_TRUE(ctor->sig.params[1].hasDefault);
    EXPECT_TRUE(ctor->sig.params[1].portableDefault);
    EXPECT_EQ(ctor->defaultCount, 1u);

    // ---- methods：显式 impl 方法 ----
    const MethodFact* areaImpl = summary->method(pointKey, "area");
    ASSERT_TRUE(areaImpl != nullptr);
    EXPECT_FALSE(areaImpl->isConstructor);
    ASSERT_TRUE(areaImpl->implIface.has_value());
    EXPECT_TRUE(*areaImpl->implIface == shapeKey);
    EXPECT_EQ(areaImpl->implIfaceSpelling, "Shape");
    ASSERT_TRUE(areaImpl->decl != nullptr);
    EXPECT_EQ(areaImpl->ifaceDefaultDecl, nullptr);

    // ---- methods：接口方法（全部入表，含 Pure / DefaultAura）----
    const MethodFact* ifaceArea = summary->method(shapeKey, "area");
    ASSERT_TRUE(ifaceArea != nullptr);
    EXPECT_FALSE(ifaceArea->isConstructor);
    EXPECT_TRUE(ifaceArea->receiver == shapeKey);
    EXPECT_EQ(ifaceArea->decl, nullptr);                  // P0-1：接口方法不填 MethodDecl*
    ASSERT_TRUE(ifaceArea->ifaceDefaultDecl != nullptr);
    EXPECT_FALSE(ifaceArea->hasDefaultBody);
    EXPECT_FALSE(ifaceArea->hasCppImpl);
    EXPECT_TRUE(ifaceArea->sig.returnType != nullptr);

    const MethodFact* ifaceLabel = summary->method(shapeKey, "label");
    ASSERT_TRUE(ifaceLabel != nullptr);
    EXPECT_EQ(ifaceLabel->decl, nullptr);
    ASSERT_TRUE(ifaceLabel->ifaceDefaultDecl != nullptr);
    EXPECT_TRUE(ifaceLabel->hasDefaultBody);
    EXPECT_FALSE(ifaceLabel->hasCppImpl);
    // P0-1：指针必须指向 Program 里的 InterfaceMethodSig（绝非强转的 MethodDecl*）
    {
        const InterfaceDecl* shapeDecl = nullptr;
        for (const auto& d : program->decls) {
            if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))
                if (i->name == "Shape") { shapeDecl = i; break; }
        }
        ASSERT_TRUE(shapeDecl != nullptr);
        ASSERT_EQ(shapeDecl->methods.size(), 2u);
        EXPECT_EQ(ifaceLabel->ifaceDefaultDecl, &shapeDecl->methods[1]);
        EXPECT_EQ(ifaceArea->ifaceDefaultDecl, &shapeDecl->methods[0]);
    }
    EXPECT_TRUE(ifaceLabel->sig.returnType != nullptr);
    EXPECT_FALSE(ifaceLabel->sig.isCoroutine);

    // ---- methodsByReceiver 索引（finalizeIndexes 后）----
    ASSERT_EQ(summary->methodsOf(pointKey).size(), 3u);   // sum / ctor / area impl
    ASSERT_EQ(summary->methodsOf(shapeKey).size(), 2u);   // area / label
    EXPECT_TRUE(summary->methodsOf(SymbolKey{kPath, "NoSuch"}).empty());
    EXPECT_EQ(summary->method(SymbolKey{kPath, "NoSuch"}, "x"), nullptr);

    // ---- impls ----
    ASSERT_EQ(summary->impls.size(), 1u);
    {
        const ImplFact& im = summary->impls[0];
        EXPECT_EQ(im.record.modulePath, kPath);
        EXPECT_EQ(im.record.name, "Point");
        EXPECT_EQ(im.iface.modulePath, kPath);
        EXPECT_EQ(im.iface.name, "Shape");
        EXPECT_EQ(im.methodName, "area");
        EXPECT_EQ(im.ownerPath, kPath);
        ASSERT_TRUE(im.implDecl != nullptr);
        const MethodDecl* md = findMethod(*program, "area");
        ASSERT_TRUE(md != nullptr);
        EXPECT_EQ(im.implDecl, md);
        EXPECT_TRUE(im.origin.line > 0);
    }

    // ---- ctFacts ----
    ASSERT_EQ(summary->ctFacts.size(), 3u);
    EXPECT_TRUE(summary->ctFacts[0].kind == CtFact::Kind::Fun);
    EXPECT_EQ(summary->ctFacts[0].name, "hash_fun");
    EXPECT_TRUE(summary->ctFacts[1].kind == CtFact::Kind::Type);
    EXPECT_EQ(summary->ctFacts[1].name, "Tag");
    EXPECT_TRUE(summary->ctFacts[2].kind == CtFact::Kind::Const);
    EXPECT_EQ(summary->ctFacts[2].name, "HConst");
    for (const auto& c : summary->ctFacts) {
        EXPECT_TRUE(c.origin.line > 0);
        EXPECT_FALSE(c.isPublic);
    }
}

// ============================================================
// anyPublic=false：无 pub 声明 → isExported 恒 true，声明仍在 summary
// ============================================================
TEST(ModuleSummaryBuilder, AnyPublicFalseExportsAll) {
    DiagnosticEngine diag;
    ModuleManager::loadBuiltinAurai();
    auto program = parseSource(
        "type A = { v: int }\n"
        "fun f() -> int { return 1 }\n", diag);
    ASSERT_TRUE(program != nullptr);
    CrossModuleContext ctx;
    installCtx(ctx);
    SemAnalyzer sema(diag);
    sema.setCrossModule(&ctx, kPath);
    const bool ok = sema.analyze(*program);
    EXPECT_SEMA_OK(diag);
    ASSERT_TRUE(ok);
    auto summary = sema.buildSummary(*program);
    ASSERT_TRUE(summary != nullptr);

    EXPECT_FALSE(summary->anyPublic);
    EXPECT_TRUE(summary->isExported(false));
    EXPECT_TRUE(summary->isExported(true));
    ASSERT_TRUE(summary->type("A") != nullptr);
    EXPECT_TRUE(summary->func("f") != nullptr);
    EXPECT_FALSE(summary->type("A")->isPublic);
    EXPECT_FALSE(summary->func("f")->isPublic);
    // anyPublic=false ⇒ 全部导出
    EXPECT_TRUE(summary->isExported(summary->type("A")->isPublic));
    EXPECT_TRUE(summary->isExported(summary->func("f")->isPublic));
}

// ============================================================
// CoroAnalysis：本地函数/方法协程传播（固定点）写回 sig.isCoroutine
// ============================================================
TEST(ModuleSummaryBuilder, CoroFlagsPropagate) {
    DiagnosticEngine diag;
    ModuleManager::loadBuiltinAurai();
    auto program = parseSource(
        "type Point = { x: int }\n"
        "fun leaf() { sync { } }\n"
        "fun mid() { leaf() }\n"
        "fun plain() { let x = 1 }\n"
        "fun (self Point) mleaf() { sync { } }\n"
        "fun (self Point) mmid() { self.mleaf() }\n", diag);
    ASSERT_TRUE(program != nullptr);
    CrossModuleContext ctx;
    installCtx(ctx);
    SemAnalyzer sema(diag);
    sema.setCrossModule(&ctx, kPath);
    const bool ok = sema.analyze(*program);
    EXPECT_SEMA_OK(diag);
    ASSERT_TRUE(ok);
    auto summary = sema.buildSummary(*program);
    ASSERT_TRUE(summary != nullptr);

    ASSERT_TRUE(summary->func("leaf") != nullptr);
    EXPECT_TRUE(summary->func("leaf")->sig.isCoroutine);
    EXPECT_TRUE(summary->func("mid")->sig.isCoroutine);     // 调用协程函数 → 传染
    EXPECT_FALSE(summary->func("plain")->sig.isCoroutine);

    const SymbolKey pk{kPath, "Point"};
    ASSERT_TRUE(summary->method(pk, "mleaf") != nullptr);
    EXPECT_TRUE(summary->method(pk, "mleaf")->sig.isCoroutine);
    ASSERT_TRUE(summary->method(pk, "mmid") != nullptr);
    EXPECT_TRUE(summary->method(pk, "mmid")->sig.isCoroutine);  // 调用协程方法 → 传染
}

// ============================================================
// 核心字段不变量（feature-24 批 6：旧影子对照 extractExports 已随旧导出表删除；
//   改写为纯 summary 字段断言，覆盖等价：types/funcs/ctors/methods/impls）
// ============================================================
TEST(ModuleSummaryBuilder, SummaryCoreFieldInvariants) {
    DiagnosticEngine diag;
    ModuleManager::loadBuiltinAurai();
    auto program = parseSource(
        "pub type P = { x: int }\n"
        "pub interface G { m() -> int }\n"
        "fun (self P impl G) m() -> int { return self.x }\n"
        "fun (self P) P(x: int = 1) { self.x = x }\n"
        "pub fun f(a: int, b: int = 1) -> int { return a + b }\n"
        "pub fun boom(c: int) throws -> int { return c }\n", diag);
    ASSERT_TRUE(program != nullptr);
    CrossModuleContext ctx;
    installCtx(ctx);
    SemAnalyzer sema(diag);
    sema.setCrossModule(&ctx, kPath);
    const bool ok = sema.analyze(*program);
    EXPECT_SEMA_OK(diag);
    ASSERT_TRUE(ok);
    auto summary = sema.buildSummary(*program);
    ASSERT_TRUE(summary != nullptr);

    // types：P（record，带 SemType）与 G（interface，SemType 为空）均在 summary->types
    {
        std::set<std::string> keys;
        for (const auto& [k, v] : summary->types) { (void)v; keys.insert(k); }
        EXPECT_TRUE(keys.contains("P"));
        EXPECT_TRUE(keys.contains("G"));
        const TypeFact* p = summary->type("P");
        ASSERT_TRUE(p != nullptr);
        EXPECT_TRUE(p->kind == TypeFact::Kind::Record);
        EXPECT_TRUE(p->type != nullptr);
        EXPECT_TRUE(p->isPublic);
        const TypeFact* g = summary->type("G");
        ASSERT_TRUE(g != nullptr);
        EXPECT_TRUE(g->kind == TypeFact::Kind::Interface);
        EXPECT_TRUE(g->type == nullptr);
        EXPECT_TRUE(g->isPublic);
    }
    // funcs：键集合 = {boom, f}；参数个数与 throws 与声明一致
    {
        std::set<std::string> keys;
        for (const auto& [k, v] : summary->funcs) { (void)v; keys.insert(k); }
        EXPECT_TRUE(keys == (std::set<std::string>{"boom", "f"}));
        const FuncFact* ff = summary->func("f");
        ASSERT_TRUE(ff != nullptr);
        ASSERT_EQ(ff->sig.params.size(), 2u);
        EXPECT_FALSE(ff->sig.throws);
        const FuncFact* fb = summary->func("boom");
        ASSERT_TRUE(fb != nullptr);
        ASSERT_EQ(fb->sig.params.size(), 1u);
        EXPECT_TRUE(fb->sig.throws);
    }
    // ctors：P 的构造器（isConstructor，形参带默认值）
    {
        const MethodFact* ctor = summary->method(SymbolKey{kPath, "P"}, "P");
        ASSERT_TRUE(ctor != nullptr);
        EXPECT_TRUE(ctor->isConstructor);
        ASSERT_EQ(ctor->sig.params.size(), 1u);
        EXPECT_TRUE(ctor->sig.params[0].hasDefault);
    }
    // methods：P 的非构造、非接口默认方法集合 = {m}
    {
        std::set<std::string> sumNames;
        for (const MethodFact* mf : summary->methodsOf(SymbolKey{kPath, "P"})) {
            if (!mf || mf->isConstructor || mf->hasDefaultBody) continue;
            sumNames.insert(mf->sig.name);
        }
        EXPECT_TRUE(sumNames == (std::set<std::string>{"m"}));
    }
    // impls：record/iface 对 + 方法名
    {
        ASSERT_EQ(summary->impls.size(), 1u);
        EXPECT_EQ(summary->impls[0].record.name, "P");
        EXPECT_EQ(summary->impls[0].iface.name, "G");
        EXPECT_EQ(summary->impls[0].methodName, "m");
    }
}

// ============================================================
// ParamFact::portableDefault 与谓词一致；非可移植默认值不报错（批 2 无 Sema 诊断）
// ============================================================
TEST(ModuleSummaryBuilder, PortableDefaultFlagMatchesPredicate) {
    DiagnosticEngine diag;
    ModuleManager::loadBuiltinAurai();
    auto program = parseSource(
        "fun refOuter(x: int, y: int = x) -> int { return y }\n"
        "fun refCall(y: int = helper()) -> int { return y }\n"
        "fun selfContained(cb: fun(int) -> int = fun(x: int) -> int { let z = x; return z }) -> int { return 0 }\n",
        diag);
    ASSERT_TRUE(program != nullptr);
    CrossModuleContext ctx;
    installCtx(ctx);
    SemAnalyzer sema(diag);
    sema.setCrossModule(&ctx, kPath);
    (void)sema.analyze(*program);
    // 本批 Sema 不报任何新诊断（helper 未定义会由既有 Sema 报错；仅验证 summary 仍能建）
    auto summary = sema.buildSummary(*program);
    ASSERT_TRUE(summary != nullptr);

    const FuncFact* refOuter = summary->func("refOuter");
    ASSERT_TRUE(refOuter != nullptr);
    ASSERT_EQ(refOuter->sig.params.size(), 2u);
    EXPECT_TRUE(refOuter->sig.params[0].portableDefault);   // 无默认值恒 true
    EXPECT_FALSE(refOuter->sig.params[1].portableDefault);  // 默认值引用外层形参 x
    {
        const FunDecl* fd = findFun(*program, "refOuter");
        ASSERT_TRUE(fd != nullptr);
        std::set<std::string> enclosing;
        EXPECT_EQ(isPortableDefault(*fd->params[1].defaultExpr, enclosing),
                  refOuter->sig.params[1].portableDefault);
    }

    const FuncFact* refCall = summary->func("refCall");
    ASSERT_TRUE(refCall != nullptr);
    EXPECT_FALSE(refCall->sig.params[0].portableDefault);   // 调用 → 不可移植

    const FuncFact* sc = summary->func("selfContained");
    ASSERT_TRUE(sc != nullptr);
    EXPECT_TRUE(sc->sig.params[0].portableDefault);         // 自包含闭包 → 可移植
}

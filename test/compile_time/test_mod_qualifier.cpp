// ============================================================
// test_mod_qualifier.cpp — feature-24 批 8（A11 + C2 + D1 残余）
//
// 覆盖（简报 §3 D1–D5）：
//   · Parser 形状：`#mod.T{}` / `#mod.T<int>{}` / 声明挂载前缀位 /
//     `#mod.f()` 仍是 MetaCallExpr(callee=MetaMemberExpr) / 裸 `#mod.T` 仍是
//     MetaMemberExpr / `#CFG.flag {}` 在语句头仍是旧 `#const` 字段路径 /
//     旧非限定 `#T{}` 的 qualifier 为空；
//   · Evaluator 形状分派：`#lib.double(21)`（#fun）、`#lib.T{...}.get()`（#mod #type 构造）、
//     `#reflect.type(#lib.T).id()`（限定类型实参）、import 在文件末尾（先使用后 import）、
//     `import ... as reflect` 不劫持内建 `#reflect.type`；
//   · 负例：缺失/非 pub #fun、缺失 #type、运行期类型不可构造、未 import 模块、
//     裸 `#lib.T` 仍按旧语义报 Phase 3 错误；
//   · C2：`runMetadata` 后 `byResults` 为空、`evaluatePredicatesForModule` 后填好；
//     多模块 A+B 全完成后才求值谓词（顺序确定：全部空 → 逐模块填好）；
//   · D1 残余：跨模块 `by #f` 谓词失败按来源归属依赖模块（reportOrigin）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "CompileTime/TypeIndex.h"
#include "Metadata/CrossModuleContext.h"
#include "Sema/SemAnalyzer.h"

#include <cstdint>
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

#define EXPECT_DIAG_CONTAINS(diag, sub)                                       \
    do {                                                                     \
        if (!aura_test::hasErrorContaining((diag), (sub))) {                  \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("missing substring \"") + (sub) + "\" in: " +     \
                    allErrorsOf(diag));                                      \
        }                                                                    \
    } while (0)

struct CtPair {
    std::unique_ptr<Program> lib;
    std::unique_ptr<Program> app;
    meta::CrossModuleContext xmod;
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    ct::MetaRegistry reg;
    ct::MountTable mounts;
};

// 两模块 CT 管线（lib.aura → app.aura）：parse → xmod（builtin + decls/imports）→
// 三索引 setContext/addModule → A+B → 谓词后置 → C。不跑 Sema/CodeGen（跨模块 CT 求值专项）。
bool runPair(const std::string& libSrc, const std::string& appSrc,
             DiagnosticEngine& diag, CtPair& p) {
    p.lib = parseSource(libSrc, diag);
    if (!p.lib || diag.hasErrors()) return false;
    p.app = parseSource(appSrc, diag);
    if (!p.app || diag.hasErrors()) return false;
    initCtXmod(p.xmod, {{"lib.aura", p.lib.get()}, {"app.aura", p.app.get()}});
    bindCtIndexes(p.xmod, p.index, p.typeIndex, p.reg);
    p.index.addModule("lib.aura", *p.lib);
    p.index.addModule("app.aura", *p.app);
    p.typeIndex.addModule("lib.aura", *p.lib);
    p.typeIndex.addModule("app.aura", *p.app);
    {
        std::vector<std::string> errs;
        p.reg.addModule("lib.aura", *p.lib, errs);
        p.reg.addModule("app.aura", *p.app, errs);
        for (const auto& e : errs) diag.error(0, 0, e);
        if (!errs.empty()) return false;
    }
    ct::EvalPass meta(diag, p.index, "app.aura");
    meta.setMetaDeps(&p.reg, &p.mounts);
    meta.setTypeIndex(&p.typeIndex);
    if (!meta.runMetadata(*p.app)) return false;
    if (!meta.evaluatePredicatesForModule("app.aura")) return false;
    ct::EvalPass expr(diag, p.index, "app.aura");
    expr.setMetaDeps(&p.reg, &p.mounts);
    expr.setTypeIndex(&p.typeIndex);
    if (!expr.runExpressions(*p.app)) return false;
    return !diag.hasErrors();
}

const FunDecl* mainFun(const Program& prog) {
    for (const auto& d : prog.decls) {
        if (auto* f = dynamic_cast<const FunDecl*>(d.get());
            f && f->name == "main" && f->body)
            return f;
    }
    return nullptr;
}

const ASTNode* letInitInMain(const Program& prog, const std::string& name) {
    const FunDecl* m = mainFun(prog);
    if (!m || !m->body) return nullptr;
    for (const auto& s : m->body->stmts) {
        if (auto* ld = dynamic_cast<const LetDecl*>(s.get()); ld && ld->name == name)
            return ld->initializer.get();
    }
    return nullptr;
}

const IntLiteral* letIntInMain(const Program& prog, const std::string& name) {
    return dynamic_cast<const IntLiteral*>(letInitInMain(prog, name));
}

} // namespace

// ============================================================
// D1 Parser：限定构造 / 旧形状不变
// ============================================================
TEST(ModQualifier, ParserShapes) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "import \"lib.aura\" as lib\n"
        "fun main() {\n"
        "    let a = #lib.T{ x = 1 }\n"
        "    let b = #lib.f(21)\n"
        "    let c = #lib.T<int>{ x = 1 }\n"
        "    let bare = #lib.T\n"
        "    let plain = #T{ x = 1 }\n"
        "}\n"
        "#lib.T{ x = 2 } fun foo() { }\n"
        "fun g(flag: bool) {\n"
        "    if #lib.flag { }\n"
        "}\n",
        diag);
    ASSERT_TRUE(prog != nullptr);
    ASSERT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    // 1) `#lib.T{ x = 1 }` → MetaConstructExpr{qualifier={lib}, typeName=T}
    const auto* a = dynamic_cast<const MetaConstructExpr*>(letInitInMain(*prog, "a"));
    ASSERT_TRUE(a != nullptr);
    EXPECT_EQ(a->qualifier.size(), (size_t)1);
    if (!a->qualifier.empty()) EXPECT_EQ(a->qualifier[0], std::string("lib"));
    EXPECT_EQ(a->typeName, std::string("T"));

    // 2) `#lib.f(21)` → 旧 AST：MetaCallExpr(callee=MetaMemberExpr(base=MetaValueRef(lib)))
    const auto* b = dynamic_cast<const MetaCallExpr*>(letInitInMain(*prog, "b"));
    ASSERT_TRUE(b != nullptr);
    const auto* bcallee = dynamic_cast<const MetaMemberExpr*>(b->callee.get());
    ASSERT_TRUE(bcallee != nullptr);
    const auto* bbase = dynamic_cast<const MetaValueRefExpr*>(bcallee->base.get());
    ASSERT_TRUE(bbase != nullptr);
    EXPECT_EQ(bbase->name, std::string("lib"));
    EXPECT_EQ(bcallee->member, std::string("f"));

    // 3) `#lib.T<int>{ x = 1 }` → qualifier + typeArgs
    const auto* c = dynamic_cast<const MetaConstructExpr*>(letInitInMain(*prog, "c"));
    ASSERT_TRUE(c != nullptr);
    ASSERT_EQ(c->qualifier.size(), (size_t)1);
    EXPECT_EQ(c->qualifier[0], std::string("lib"));
    EXPECT_EQ(c->typeName, std::string("T"));
    EXPECT_EQ(c->typeArgs.size(), (size_t)1);

    // 4) 裸 `#lib.T`（后面没有 `{`/`<...>{`）仍是 MetaMemberExpr（旧 `#const` 字段路径）
    const auto* bare = dynamic_cast<const MetaMemberExpr*>(letInitInMain(*prog, "bare"));
    ASSERT_TRUE(bare != nullptr);
    EXPECT_EQ(bare->member, std::string("T"));
    const auto* bareBase = dynamic_cast<const MetaValueRefExpr*>(bare->base.get());
    ASSERT_TRUE(bareBase != nullptr);
    EXPECT_EQ(bareBase->name, std::string("lib"));

    // 5) 非限定 `#T{...}` 的 qualifier 为空（旧行为逐字不变）
    const auto* plain = dynamic_cast<const MetaConstructExpr*>(letInitInMain(*prog, "plain"));
    ASSERT_TRUE(plain != nullptr);
    EXPECT_TRUE(plain->qualifier.empty());
    EXPECT_EQ(plain->typeName, std::string("T"));

    // 6) 声明挂载前缀位 `#lib.T{ x = 2 } fun foo()`
    bool sawFooPrefix = false;
    for (const auto& d : prog->decls) {
        auto* f = dynamic_cast<const FunDecl*>(d.get());
        if (!f || f->name != "foo") continue;
        ASSERT_EQ(f->metaPrefixes.size(), (size_t)1);
        const auto* pc = dynamic_cast<const MetaConstructExpr*>(f->metaPrefixes[0].get());
        ASSERT_TRUE(pc != nullptr);
        EXPECT_EQ(pc->qualifier.size(), (size_t)1);
        if (!pc->qualifier.empty()) EXPECT_EQ(pc->qualifier[0], std::string("lib"));
        EXPECT_EQ(pc->typeName, std::string("T"));
        sawFooPrefix = true;
    }
    EXPECT_TRUE(sawFooPrefix);

    // 7) 语句头 `if #lib.flag { }` 的 `{` 属于语句体 ⇒ 条件是 MetaMemberExpr（旧 `#const` 字段路径）
    bool sawIf = false;
    for (const auto& d : prog->decls) {
        auto* f = dynamic_cast<const FunDecl*>(d.get());
        if (!f || f->name != "g" || !f->body) continue;
        for (const auto& s : f->body->stmts) {
            auto* is = dynamic_cast<const IfStmt*>(s.get());
            if (!is || !is->condition) continue;
            EXPECT_TRUE(dynamic_cast<const MetaMemberExpr*>(is->condition.get()) != nullptr);
            EXPECT_TRUE(dynamic_cast<const MetaConstructExpr*>(is->condition.get()) == nullptr);
            sawIf = true;
        }
    }
    EXPECT_TRUE(sawIf);
}

// ============================================================
// D2：#mod.f() / #mod.T{} / #reflect.type(#mod.T) 求值 + import 在后 + as reflect 不劫持
// ============================================================
TEST(ModQualifier, QualifiedComptimeEvaluation) {
    DiagnosticEngine diag;
    CtPair p;
    const bool ok = runPair(
        "pub #fun double(x: int) -> int { return x * 2 }\n"
        "pub #type T = { x: int = 1 }\n"
        "pub fun (self #T) get() -> int { return self.x }\n"
        "pub type RT = { y: int }\n",
        "import \"lib.aura\" as lib\n"
        "fun main() {\n"
        "    let d = #lib.double(21)\n"
        "    let g = #lib.T{ x = 7 }.get()\n"
        "    let id = #( #reflect.type(#lib.T).id() )\n"
        "}\n",
        diag, p);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    // `#lib.double(21)` → 42（#fun 调用）
    const IntLiteral* d = letIntInMain(*p.app, "d");
    ASSERT_TRUE(d != nullptr);
    EXPECT_EQ(d->value, (int64_t)42);

    // `#lib.T{ x = 7 }.get()` → 7（#mod.T{} 构造 + 编译期方法）
    const IntLiteral* g = letIntInMain(*p.app, "g");
    ASSERT_TRUE(g != nullptr);
    EXPECT_EQ(g->value, (int64_t)7);

    // `#reflect.type(#lib.T).id()` == 统一 typeId（与运行期 TypeInfo.index 同源）
    const IntLiteral* id = letIntInMain(*p.app, "id");
    ASSERT_TRUE(id != nullptr);
    const uint32_t expectedId =
        p.xmod.typeId(meta::SymbolKey{"lib.aura", "T"}, meta::DeclKind::CtType);
    EXPECT_EQ(expectedId != 0, true);
    EXPECT_EQ(id->value, (int64_t)expectedId);
}

TEST(ModQualifier, ImportAfterUse) {
    DiagnosticEngine diag;
    CtPair p;
    const bool ok = runPair(
        "pub #fun double(x: int) -> int { return x * 2 }\n",
        "fun main() { let d = #lib.double(21) }\n"
        "import \"lib.aura\" as lib\n",
        diag, p);
    EXPECT_TRUE(ok);
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const IntLiteral* d = letIntInMain(*p.app, "d");
    ASSERT_TRUE(d != nullptr);
    EXPECT_EQ(d->value, (int64_t)42);
}

TEST(ModQualifier, AsReflectDoesNotHijackBuiltin) {
    DiagnosticEngine diag;
    CtPair p;
    // 用户模块别名叫 reflect：内建 `#reflect.type` 绑定恒优先（不解析到 lib 里找 Local）
    const bool ok = runPair(
        "pub #type T = { x: int }\n",
        "import \"lib.aura\" as reflect\n"
        "#type Local = { y: int }\n"
        "fun main() { let id = #( #reflect.type(#Local).id() ) }\n",
        diag, p);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    const IntLiteral* id = letIntInMain(*p.app, "id");
    ASSERT_TRUE(id != nullptr);
    const uint32_t expectedId =
        p.xmod.typeId(meta::SymbolKey{"app.aura", "Local"}, meta::DeclKind::CtType);
    EXPECT_EQ(expectedId != 0, true);
    EXPECT_EQ(id->value, (int64_t)expectedId);
}

// ============================================================
// D2：`#mod.T{...}` / `#mod.T<int>{...}` 作声明挂载前缀
// ============================================================
TEST(ModQualifier, QualifiedMountPrefix) {
    DiagnosticEngine diag;
    CtPair p;
    const bool ok = runPair(
        "pub #type T = { x: int = 1 }\n"
        "pub #type Box<U> = { value: int = 0 }\n",
        "import \"lib.aura\" as lib\n"
        "#lib.T{ x = 5 } fun foo() { }\n"
        "#lib.Box<int>{ value = 3 } fun bar() { }\n",
        diag, p);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    ASSERT_EQ(p.mounts.records().size(), (size_t)2);
    const auto& r0 = p.mounts.records()[0];
    ASSERT_TRUE(r0.meta != nullptr);
    EXPECT_EQ(r0.meta->name, std::string("T"));
    EXPECT_EQ(r0.metaModulePath, std::string("lib.aura"));   // 跨模块来源（D1 残余）
    const ct::Value* x = r0.field("x");
    ASSERT_TRUE(x != nullptr);
    EXPECT_TRUE(x->kind == ct::Value::Kind::Int);
    EXPECT_EQ(x->i, (int64_t)5);
    const auto& r1 = p.mounts.records()[1];
    ASSERT_TRUE(r1.meta != nullptr);
    EXPECT_EQ(r1.meta->name, std::string("Box"));
    EXPECT_EQ(r1.metaModulePath, std::string("lib.aura"));
    const ct::Value* v = r1.field("value");
    ASSERT_TRUE(v != nullptr);
    EXPECT_EQ(v->i, (int64_t)3);
}

// ============================================================
// D2 负例：限定名错误（#fun / #type 缺失或私有、运行期类型不可构造、未 import、裸成员旧语义）
// ============================================================
TEST(ModQualifier, QualifiedErrors) {
    // 1) 缺失 #fun（限定调用形状）：module 'lib' has no exported compile-time function 'nope'
    {
        DiagnosticEngine diag;
        CtPair p;
        const bool ok = runPair("pub #fun double(x: int) -> int { return x * 2 }\n",
                                "import \"lib.aura\" as lib\n"
                                "fun main() { let a = #lib.nope(1) }\n",
                                diag, p);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "module 'lib' has no exported compile-time function 'nope'");
    }
    // 2) 非 pub #fun：视同无导出 #fun
    {
        DiagnosticEngine diag;
        CtPair p;
        const bool ok = runPair("#fun secret(x: int) -> int { return x }\n",
                                "import \"lib.aura\" as lib\n"
                                "fun main() { let a = #lib.secret(1) }\n",
                                diag, p);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "module 'lib' has no exported compile-time function 'secret'");
    }
    // 3) 缺失 #type（限定构造）
    {
        DiagnosticEngine diag;
        CtPair p;
        const bool ok = runPair("pub #type T = { x: int }\n",
                                "import \"lib.aura\" as lib\n"
                                "fun main() { let a = #( #lib.nope{ x = 1 } ) }\n",
                                diag, p);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "module 'lib' has no exported compile-time type 'lib.nope'");
    }
    // 4) 运行期类型（非 #type）不可构造
    {
        DiagnosticEngine diag;
        CtPair p;
        const bool ok = runPair("pub type RT = { y: int }\n",
                                "import \"lib.aura\" as lib\n"
                                "fun main() { let a = #( #lib.RT{ y = 1 } ) }\n",
                                diag, p);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "'lib.RT' is not a compile-time constructible type");
    }
    // 5) 未 import 的模块别名（限定挂载前缀）——明确报错，不静默退回
    {
        DiagnosticEngine diag;
        CtPair p;
        const bool ok = runPair("pub #type T = { x: int }\n",
                                "#nope.T{ x = 1 } fun foo() { }\n",
                                diag, p);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "module 'nope' is not imported");
    }
    // 6) 裸 `#lib.T` 仍按旧语义（不是模块限定名；旧 `#const` 字段路径的报错逐字保留）
    {
        DiagnosticEngine diag;
        CtPair p;
        const bool ok = runPair("pub #type T = { x: int }\n",
                                "import \"lib.aura\" as lib\n"
                                "fun main() { let a = #lib.T }\n",
                                diag, p);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag,
            "expression is not supported in Phase 3 compile-time evaluation");
    }
}

// ============================================================
// D3 C2：runMetadata 只 A+B；evaluatePredicatesForModule 才求值谓词
// ============================================================
TEST(ModQualifier, C2PredicatesEvaluatedAfterMetadata) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "#fun ok(t: #reflect.Target) -> bool { return true }\n"
        "#type H #where { type : by #ok } = { }\n"
        "#H{} type P = { x: int }\n",
        diag);
    ASSERT_TRUE(prog != nullptr);
    ASSERT_FALSE(diag.hasErrors());
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, "a.aura", *prog);
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    ct::MetaRegistry reg;
    bindCtIndexes(xmod, index, typeIndex, reg);
    index.addModule("a.aura", *prog);
    typeIndex.addModule("a.aura", *prog);
    {
        std::vector<std::string> errs;
        reg.addModule("a.aura", *prog, errs);
        ASSERT_TRUE(errs.empty());
    }
    ct::MountTable mounts;
    ct::EvalPass meta(diag, index, "a.aura");
    meta.setMetaDeps(&reg, &mounts);
    meta.setTypeIndex(&typeIndex);
    ASSERT_TRUE(meta.runMetadata(*prog));
    ASSERT_EQ(mounts.records().size(), (size_t)1);
    // A+B 之后、谓词求值之前：byResults 为空
    EXPECT_TRUE(mounts.records()[0].byResults.empty());
    // 调用后置入口：谓词填好
    ASSERT_TRUE(meta.evaluatePredicatesForModule("a.aura"));
    ASSERT_EQ(mounts.records()[0].byResults.size(), (size_t)1);
    EXPECT_TRUE(mounts.records()[0].byResults[0].passed);
}

// ============================================================
// D3 C2：多模块 A+B 全完成后按序求值谓词（顺序确定，互不提前）
// ============================================================
TEST(ModQualifier, C2MultiModulePredicateOrder) {
    DiagnosticEngine diag;
    const std::string src =
        "#fun ok(t: #reflect.Target) -> bool { return true }\n"
        "#type H #where { type : by #ok } = { }\n"
        "#H{} type P = { x: int }\n";
    auto m1 = parseSource(src, diag);
    ASSERT_TRUE(m1 != nullptr);
    auto m2 = parseSource(src, diag);
    ASSERT_TRUE(m2 != nullptr);
    meta::CrossModuleContext xmod;
    initCtXmod(xmod, {{"m1.aura", m1.get()}, {"m2.aura", m2.get()}});
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    ct::MetaRegistry reg;
    bindCtIndexes(xmod, index, typeIndex, reg);
    index.addModule("m1.aura", *m1);
    index.addModule("m2.aura", *m2);
    typeIndex.addModule("m1.aura", *m1);
    typeIndex.addModule("m2.aura", *m2);
    {
        std::vector<std::string> errs;
        reg.addModule("m1.aura", *m1, errs);
        reg.addModule("m2.aura", *m2, errs);
        ASSERT_TRUE(errs.empty());
    }
    ct::MountTable mounts;
    // 全模块 A+B（与 main.cpp 多文件第一遍同序）
    for (const auto& [path, prog] : std::vector<std::pair<std::string, Program*>>{
             {"m1.aura", m1.get()}, {"m2.aura", m2.get()}}) {
        ct::EvalPass meta(diag, index, path);
        meta.setMetaDeps(&reg, &mounts);
        meta.setTypeIndex(&typeIndex);
        ASSERT_TRUE(meta.runMetadata(*prog));
    }
    ASSERT_EQ(mounts.records().size(), (size_t)2);
    // 全部 A+B 完成后：两个模块的谓词都还没求值
    EXPECT_TRUE(mounts.records()[0].byResults.empty());
    EXPECT_TRUE(mounts.records()[1].byResults.empty());
    // 按 orderedModules 逐模块后置求值：先 m1（填好 m1，m2 仍空）→ 再 m2
    {
        ct::EvalPass ev(diag, index, "m1.aura");
        ev.setMetaDeps(&reg, &mounts);
        ev.setTypeIndex(&typeIndex);
        ASSERT_TRUE(ev.evaluatePredicatesForModule("m1.aura"));
        EXPECT_EQ(mounts.records()[0].byResults.size(), (size_t)1);
        EXPECT_TRUE(mounts.records()[1].byResults.empty());
    }
    {
        ct::EvalPass ev(diag, index, "m2.aura");
        ev.setMetaDeps(&reg, &mounts);
        ev.setTypeIndex(&typeIndex);
        ASSERT_TRUE(ev.evaluatePredicatesForModule("m2.aura"));
        EXPECT_EQ(mounts.records()[1].byResults.size(), (size_t)1);
    }
}

// ============================================================
// D4 D1 残余：跨模块 `by #f` 谓词失败按来源归属依赖模块（reportOrigin）
// ============================================================
TEST(ModQualifier, CrossModulePredicateDiagnosticOrigin) {
    DiagnosticEngine diag;
    auto lib = parseSource(
        "pub #fun is_ok(t: #reflect.Type) -> int { return 1 }\n"
        "pub fun f(a: <T>) -> T where { T by #is_ok } { return a }\n",
        diag);
    ASSERT_TRUE(lib != nullptr && !diag.hasErrors());
    auto app = parseSource(
        "import \"lib.aura\"\n"
        "import io\n"
        "fun main(io: Io) { let v = f(1) }\n",
        diag);
    ASSERT_TRUE(app != nullptr && !diag.hasErrors());

    meta::CrossModuleContext xmod;
    initCtXmod(xmod, {{"lib.aura", lib.get()}, {"app.aura", app.get()}});
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    ct::MetaRegistry reg;
    bindCtIndexes(xmod, index, typeIndex, reg);

    // lib 先 Sema 并发布 summary（app 的导入投影需要它）
    DiagnosticEngine dLib;
    dLib.setFileName("lib.aura");
    SemAnalyzer sl(dLib);
    sl.setCrossModule(&xmod, "lib.aura");
    sl.setComptimeDeps(&index, &typeIndex, "lib.aura");
    const bool lok = sl.analyze(*lib);
    EXPECT_TRUE(lok);
    if (!lok) aura_test::fail(__FILE__, __LINE__, "lib diag: " + allErrorsOf(dLib));
    auto summary = sl.buildSummary(*lib);
    ASSERT_TRUE(summary != nullptr);
    ASSERT_TRUE(xmod.publish(std::move(summary)) != nullptr);

    // app Sema：调用导入泛型函数 f(1) → where { T by #is_ok } → 谓词返回 int（非 bool）
    DiagnosticEngine dApp;
    dApp.setFileName("app.aura");
    SemAnalyzer sa(dApp);
    sa.setCrossModule(&xmod, "app.aura");
    sa.setComptimeDeps(&index, &typeIndex, "app.aura");
    (void)sa.analyze(*app);
    EXPECT_TRUE(dApp.hasErrors());
    if (!dApp.hasErrors()) aura_test::fail(__FILE__, __LINE__, "expected predicate diag");

    // D1 残余：诊断归属依赖模块（file = lib.aura），而不是当前模块 app.aura
    bool foundOrigin = false;
    bool foundLocalWrong = false;
    std::string all;
    for (const auto& d : dApp.diagnostics()) {
        all += (d.file.empty() ? std::string("<none>") : d.file) + ": " + d.message + " | ";
        if (d.message.find("predicate must return bool") == std::string::npos) continue;
        if (d.file == "lib.aura") foundOrigin = true;
        if (d.file == "app.aura") foundLocalWrong = true;
    }
    EXPECT_TRUE(foundOrigin);
    EXPECT_FALSE(foundLocalWrong);
    if (!foundOrigin) aura_test::fail(__FILE__, __LINE__, "diag: " + all);
}

// ============================================================
// test_annotator_targets.cpp — feature-21 Phase 8 · 阶段 5（B4/B5）
//   T48–T55：注解器多目标（fun/method）+ `#where` 消费 + `#X{...}` 不静默 + 构造器/泛型边界
//
// 权威：change.md 阶段 5（`change.md:2425-2753`）§3.6 测试定义（`:3645-3750`）。
// 编号：change.md 原文写 T36–T42b，但 T32–T44 已被阶段 3、T45–T47 已被阶段 4 占用
//       ⇒ 本文件按简报顺延为 **T48–T55**。
//
// 口径（照抄 test_annotator.cpp 的驱动）：parse → `#const` 展开 → 索引/注册表 →
//   EvalPass(A+B) → AnnotatePass → EvalPass(C) → [Sema]。诊断只按**子串**匹配。
//   · 注解器前缀必须带括号（`#Noop()`）；裸 `#Noop` 会被 ExpandConst 当 `#const` 引用。
//   · 模块级 `let` 不合法。
//   · `#X{}` 前缀必须紧跟一个声明（否则 `metadata construct must be followed by a declaration`）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "AST/Expr.h"
#include "AST/Stmt.h"
#include "CompileTime/AnnotatePass.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "CompileTime/TypeIndex.h"
#include "Module/CompilationDriver.h"
#include "Sema/SemAnalyzer.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace Aura;
using namespace aura_test;

namespace {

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
// 管线后半段：索引 + Meta + [Annotate] + [Expr] + [Sema]
// ============================================================
struct PipelineOptions {
    bool annotate = true;
    bool runExpressions = true;
    bool runSema = false;
};

bool runFromProgram(const std::unique_ptr<Program>& prog, DiagnosticEngine& diag,
                    const PipelineOptions& opt = {}) {
    if (!prog) return false;

    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls），三索引 setContext。
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kModule, *prog);

    ct::DeclIndex index;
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

    ct::EvalPass meta(diag, index, kModule);
    meta.setMetaDeps(&reg, &mounts);
    meta.setTypeIndex(&typeIndex);
    if (!meta.runMetadata(*prog)) return false;
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后、Annotate/C/Sema 之前）。
    if (!meta.evaluatePredicatesForModule(kModule)) return false;

    if (opt.annotate) {
        ct::AnnotatePass ann(diag, index, kModule, &reg, &mounts, &typeIndex);
        if (!ann.run(*prog)) return false;
    }

    if (opt.runExpressions) {
        ct::EvalPass expr(diag, index, kModule);
        expr.setMetaDeps(&reg, &mounts);
        expr.setTypeIndex(&typeIndex);
        if (!expr.runExpressions(*prog)) return false;
    }

    if (opt.runSema) {
        SemAnalyzer sema(diag);
        sema.setMetaContext(&reg, &mounts, kModule);
        if (!sema.analyze(*prog)) return false;
    }
    return true;
}

bool runPipeline(const std::string& src, DiagnosticEngine& diag,
                 std::unique_ptr<Program>* keep = nullptr,
                 const PipelineOptions& opt = {}) {
    auto prog = parseSource(src, diag);
    if (!prog) return false;
    {
        ModuleManager mgr(diag);
        CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*prog, kModule, mgr)) return false;
    }
    const bool okRun = runFromProgram(prog, diag, opt);
    if (keep) *keep = std::move(prog);
    return okRun;
}

// ============================================================
// AST 小工具
// ============================================================
const MethodDecl* methodOf(const Program& p, const std::string& recv, const std::string& name) {
    for (auto& d : p.decls) {
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get());
            m && m->receiverType == recv && m->name == name) return m;
    }
    return nullptr;
}

const MetaTypeDecl* metaTypeOf(const Program& p, const std::string& name) {
    for (auto& d : p.decls) {
        if (auto* md = dynamic_cast<const MetaTypeDecl*>(d.get()); md && md->name == name) return md;
    }
    return nullptr;
}

const FunDecl* comptimeFunOf(const Program& p, const std::string& name) {
    for (auto& d : p.decls) {
        if (auto* f = dynamic_cast<const FunDecl*>(d.get()); f && f->isComptime && f->name == name)
            return f;
    }
    return nullptr;
}

// body 里是否有 `return <int literal>`（T52 的「原体未被替换」反向断言）
bool hasReturnIntLiteral(const BlockStmt& b, int64_t value) {
    for (const auto& s : b.stmts) {
        const auto* ret = dynamic_cast<const ReturnStmt*>(s.get());
        if (!ret) continue;
        if (auto* iv = dynamic_cast<const IntLiteral*>(ret->expr.get()); iv && iv->value == value)
            return true;
    }
    return false;
}

} // namespace

// ============================================================
// T48（原 T36）：`#where { fun }` 的元数据不能贴 type
//
// 覆盖 5.1（annotatorAllowsTarget）+ 5.2（MetaMountChecker 在既有 checkWhere 之前判目标类别）。
// 判别力：旧行为只报泛化的 "metadata 'Tag' cannot be mounted here"（无目标名）；
// 5.2 的精确文案必须出现。驱动 C（含 Sema）。
// ============================================================
TEST(Phase8AnnotatorTargets, T48WhereFunMetaCannotMountType) {
    DiagnosticEngine diag;
    PipelineOptions opt;
    opt.runSema = true;
    const bool ok = runPipeline(
        "#type Tag #where { fun } = { name: string }\n"
        "#Tag{ name = \"x\" }\n"
        "type P = { x: int }\n",
        diag, nullptr, opt);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag,
        "metadata 'Tag' cannot be mounted on 'type' (its '#where' restricts targets)");
}

// ============================================================
// T49（原 T37 的 5.1/5.4 面）：`#where { fun, method }` 可贴 method；`#where { method }` 不能贴 fun
//
// 正向：注解器真的织入 method（产物 = 注解器返回的引述体），且不再报旧文案。
// 反向：注解器自身的 `#where` 生效（5.4 的 applyOne 从 FunDecl::mountWhere 读取）。
// 判别力：未实现 5.4 的 `#where` 校验时反向用例不报错（EXPECT_FALSE 失败）。
// ============================================================
TEST(Phase8AnnotatorTargets, T49WhereFunMethodAllowsMethod) {
    {
        DiagnosticEngine diag;
        std::unique_ptr<Program> prog;
        const bool ok = runPipeline(
            "#fun tagger(target: #reflect.Target) -> Code #where { fun, method } "
            "{ return Aura { let y = 1 } }\n"
            "type P = { x: int }\n"
            "#tagger()\n"
            "fun (self P) m() { let x = 2 }\n",
            diag, &prog);
        EXPECT_TRUE(ok);
        EXPECT_FALSE(diag.hasErrors());
        if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

        const MethodDecl* m = prog ? methodOf(*prog, "P", "m") : nullptr;
        ASSERT_TRUE(m != nullptr);
        ASSERT_TRUE(m->body != nullptr);
        ASSERT_EQ(m->body->stmts.size(), (size_t)1);
        const auto* y = dynamic_cast<const LetDecl*>(m->body->stmts[0].get());
        ASSERT_TRUE(y != nullptr);
        EXPECT_EQ(y->name, std::string("y"));      // 原体 `let x = 2` 被替换
    }
    {
        DiagnosticEngine diag;
        const bool ok = runPipeline(
            "type P = { x: int }\n"
            "#fun monly(target: #reflect.Target) -> Code #where { method } { return Aura { } }\n"
            "#monly()\n"
            "fun f() { }\n",
            diag);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag,
            "annotator 'monly' cannot be applied to 'fun' (its '#where' restricts targets");
    }
}

// ============================================================
// T50（原 T40）：`#X{...}` 贴 `#type` 声明 ⇒ 报错（不静默）
//
// 两段判别：
//  ① 源码直接写：Parser 的挂载白名单先拒（同样「不静默」，但不是 5.3 的文案）。
//  ② AST 注入（ExpandConst 之后的形态）：5.3 的 EvalPass 检查必须报
//     "cannot be mounted on a compile-time declaration"。若不实现 5.3，旧代码静默 continue
//     ⇒ 本条 EXPECT_FALSE 失败（判别力）。
// ============================================================
TEST(Phase8AnnotatorTargets, T50ConstructOnMetaTypeRejected) {
    {
        DiagnosticEngine diag;
        const bool ok = runPipeline(
            "#type Tag = { name: string }\n"
            "#Tag{ name = \"x\" }\n"
            "#type M = { n: int }\n",
            diag);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "metadata cannot be mounted on this declaration");
    }
    {
        DiagnosticEngine diag;
        std::unique_ptr<Program> prog;
        {
            auto p = parseSource(
                "#type Tag = { name: string }\n"
                "#type M = { n: int }\n",
                diag);
            ASSERT_TRUE(p != nullptr);
            ModuleManager mgr(diag);
            CompilationDriver driver(diag);
            ASSERT_TRUE(driver.expandSingleFile(*p, kModule, mgr));

            // 模拟「裸名 `#T` 展开成 `#Tag{...}` 后贴在 `#type` 声明上」的 AST 形态。
            auto* md = const_cast<MetaTypeDecl*>(metaTypeOf(*p, "M"));
            ASSERT_TRUE(md != nullptr);
            auto ce = std::make_unique<MetaConstructExpr>();
            ce->typeName = "Tag";
            ce->line = 2;
            ce->col = 1;
            md->metaPrefixes.push_back(std::move(ce));
            prog = std::move(p);
        }
        const bool ok = runFromProgram(prog, diag);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "cannot be mounted on a compile-time declaration");
    }
}

// ============================================================
// T51（原 T42b）：`#X{...}` 贴 `#fun` 声明 ⇒ 报错（不静默）
// 同 T50 的两段结构；② 注入到编译期 `#fun`（FunDecl::isComptime = true）。
// ============================================================
TEST(Phase8AnnotatorTargets, T51ConstructOnComptimeFunRejected) {
    {
        DiagnosticEngine diag;
        const bool ok = runPipeline(
            "#type Tag = { name: string }\n"
            "#Tag{ name = \"x\" }\n"
            "#fun cf() -> int { return 1 }\n",
            diag);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "metadata cannot be mounted on this declaration");
    }
    {
        DiagnosticEngine diag;
        std::unique_ptr<Program> prog;
        {
            auto p = parseSource(
                "#type Tag = { name: string }\n"
                "#fun cf() -> int { return 1 }\n",
                diag);
            ASSERT_TRUE(p != nullptr);
            ModuleManager mgr(diag);
            CompilationDriver driver(diag);
            ASSERT_TRUE(driver.expandSingleFile(*p, kModule, mgr));

            auto* cf = const_cast<FunDecl*>(comptimeFunOf(*p, "cf"));
            ASSERT_TRUE(cf != nullptr);
            auto ce = std::make_unique<MetaConstructExpr>();
            ce->typeName = "Tag";
            ce->line = 2;
            ce->col = 1;
            cf->metaPrefixes.push_back(std::move(ce));
            prog = std::move(p);
        }
        const bool ok = runFromProgram(prog, diag);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "cannot be mounted on a compile-time declaration");
    }
}

// ============================================================
// T52（原 T38）：注解器贴 method —— 真的织入（方法体被替换，不是只让 Sema 不报错）
//
// 判别力：注解器返回 `Aura { return mark() }` ⇒ `P::m` 的体必须变成 `return mark()`，
// 且**不含**原体的 `return 1`。若 applyOne 仍只走 FunDecl 路径，method 不会被织入，
// 原体 `return 1` 保留 ⇒ 两条断言同时失败。
// ============================================================
TEST(Phase8AnnotatorTargets, T52AnnotatorWeavesMethodBody) {
    DiagnosticEngine diag;
    std::unique_ptr<Program> prog;
    const bool ok = runPipeline(
        "fun mark() -> int { return 7 }\n"
        "#fun Mark(target: #reflect.Target) -> Code { return Aura { return mark() } }\n"
        "type P = { x: int }\n"
        "#Mark()\n"
        "fun (self P) m() -> int { return 1 }\n",
        diag, &prog);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const MethodDecl* m = prog ? methodOf(*prog, "P", "m") : nullptr;
    ASSERT_TRUE(m != nullptr);
    ASSERT_TRUE(m->body != nullptr);
    ASSERT_EQ(m->body->stmts.size(), (size_t)1);

    const auto* ret = dynamic_cast<const ReturnStmt*>(m->body->stmts[0].get());
    ASSERT_TRUE(ret != nullptr);
    const auto* call = dynamic_cast<const CallExpr*>(ret->expr.get());
    ASSERT_TRUE(call != nullptr);
    const auto* id = dynamic_cast<const Identifier*>(call->callee.get());
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->name, std::string("mark"));            // 替换体真的落地
    EXPECT_FALSE(hasReturnIntLiteral(*m->body, 1));      // 原体 `return 1` 已消失
}

// ============================================================
// T53（原 T41 的 method 面）：`target.func()` 在方法体内展开为
//   `(fun(self, sql){ 原体 })(self, sql)`（D8 留痕）
//
// 判别力：闭包首形参必须是接收者（名字 = MethodDecl::receiverName / "self"，类型 = P），
// 调用实参按同顺序是 `self` / `sql`。这是 5.4 makeClosure 的 method 分支专有产物；
// 若方法目标不前置 self，实参/形参都没有 `self`。
// ============================================================
TEST(Phase8AnnotatorTargets, T53TargetFuncExpandsWithSelfReceivers) {
    DiagnosticEngine diag;
    std::unique_ptr<Program> prog;
    const bool ok = runPipeline(
        "type P = { x: int }\n"
        "#fun Apply(target: #reflect.Target) -> Code { return Aura { return target.func() } }\n"
        "#Apply()\n"
        "fun (self P) m(sql: string) -> int { return 1 }\n",
        diag, &prog);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const MethodDecl* m = prog ? methodOf(*prog, "P", "m") : nullptr;
    ASSERT_TRUE(m != nullptr);
    ASSERT_TRUE(m->body != nullptr);
    ASSERT_EQ(m->body->stmts.size(), (size_t)1);

    const auto* ret = dynamic_cast<const ReturnStmt*>(m->body->stmts[0].get());
    ASSERT_TRUE(ret != nullptr);
    const auto* call = dynamic_cast<const CallExpr*>(ret->expr.get());
    ASSERT_TRUE(call != nullptr);

    // callee = 闭包字面量（原方法体 + 前置 self 形参）
    const auto* fn = dynamic_cast<const FunExpr*>(call->callee.get());
    ASSERT_TRUE(fn != nullptr);
    ASSERT_EQ(fn->params.size(), (size_t)2);
    EXPECT_EQ(fn->params[0].name, std::string("self"));
    const auto* selfTy = dynamic_cast<const NamedType*>(fn->params[0].type.get());
    ASSERT_TRUE(selfTy != nullptr);
    EXPECT_EQ(selfTy->name, std::string("P"));
    EXPECT_EQ(fn->params[1].name, std::string("sql"));

    // 实参 = 同顺序的 `self` / `sql`（方法体作用域里的既有名字）
    ASSERT_EQ(call->args.size(), (size_t)2);
    const auto* a0 = dynamic_cast<const Identifier*>(call->args[0].get());
    const auto* a1 = dynamic_cast<const Identifier*>(call->args[1].get());
    ASSERT_TRUE(a0 != nullptr);
    ASSERT_TRUE(a1 != nullptr);
    EXPECT_EQ(a0->name, std::string("self"));
    EXPECT_EQ(a1->name, std::string("sql"));
}

// ============================================================
// T54（原 T42b 的新增面）：构造器上贴注解器 ⇒ 报错
// 判别力：派发处（applyAnnotators）先挡一次；文案必须出现。
// ============================================================
TEST(Phase8AnnotatorTargets, T54AnnotatorOnConstructorRejected) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "type P = { x: int }\n"
        "#fun ann(target: #reflect.Target) -> Code { return Aura { } }\n"
        "#ann()\n"
        "fun (self P) P(x: int) { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "annotators cannot be applied to a constructor");
}

// ============================================================
// T55（5.7）：泛型目标**放行**（不再硬报错），且照常织入
// 判别力：旧行为报 "annotators on generic functions are not supported (Phase 6)"；
// 5.7 后必须无诊断且 body 被替换为注解器返回的引述体。
// ============================================================
TEST(Phase8AnnotatorTargets, T55GenericTargetAllowed) {
    DiagnosticEngine diag;
    std::unique_ptr<Program> prog;
    const bool ok = runPipeline(
        "#fun ann(target: #reflect.Target) -> Code { return Aura { let y = 1 } }\n"
        "#ann()\n"
        "fun f<T>() { }\n",
        diag, &prog);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const FunDecl* f = nullptr;
    for (auto& d : prog->decls)
        if (auto* fd = dynamic_cast<const FunDecl*>(d.get()); fd && fd->name == "f") { f = fd; break; }
    ASSERT_TRUE(f != nullptr);
    ASSERT_TRUE(f->body != nullptr);
    ASSERT_EQ(f->body->stmts.size(), (size_t)1);
    const auto* y = dynamic_cast<const LetDecl*>(f->body->stmts[0].get());
    ASSERT_TRUE(y != nullptr);
    EXPECT_EQ(y->name, std::string("y"));
}

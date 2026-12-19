// ============================================================
// test_annotator.cpp — feature-21 Phase 6 · B 部分：注解器应用 + 织入（B1–B6）
//
// 权威：change.md §3.2（`change.md:1343-1354`）与 §2.11；简报 scripts/f21_p6_test_brief.md
// 依据实现：`src/CompileTime/AnnotatePass.{h,cpp}`（识别 / 绑定 / 调用 / 写回）、
//           `src/CompileTime/QuoteSubstitute.cpp`（`target.func()` → 闭包调用）。
//
// 口径（照抄 test_by_predicate.cpp 的 runMetaPipeline，并在 runMetadata 与
//       runExpressions 之间插 AnnotatePass）：
//       parse
//       → `#const` 展开（CompilationDriver::expandSingleFile）
//       → ct::DeclIndex / ct::TypeIndex / ct::MetaRegistry（同模块路径）
//       → ct::EvalPass(meta).runMetadata
//       → ct::AnnotatePass::run            ← ★ Phase 6
//       → ct::EvalPass(expr).runExpressions
//       →（仅 D16 用例）SemAnalyzer::analyze
//   · 注解器前缀**必须带括号**（`#Noop()`）：裸 `#Noop` 会被 ExpandConst 当作
//     `#const` 引用 ⇒ `'#const' reference '#Noop' is not defined`，永远到不了本 pass。
//   · 诊断只按**子串**匹配，失败时打印全部诊断（allErrorsOf）。
//   · 模块级 `let` 不合法，本文件用例不写模块级 `let`。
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
// 调用方持有已 parse/已 ExpandConst 的 Program（D10 需要先改 AST 再继续）。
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

    if (opt.annotate) {   // ★ Phase 6：EvalPass(A+B) 之后、C 之前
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

// 完整管线（parse + ExpandConst + runFromProgram）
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
const FunDecl* topFun(const Program& p, const std::string& name) {
    for (auto& d : p.decls) {
        if (auto* f = dynamic_cast<const FunDecl*>(d.get()); f && f->name == name) return f;
    }
    return nullptr;
}

const BlockStmt* bodyOf(const Program& p, const std::string& name) {
    const FunDecl* f = topFun(p, name);
    return f ? f->body.get() : nullptr;
}

const Stmt* stmtAt(const BlockStmt& b, size_t idx) {
    return idx < b.stmts.size() ? b.stmts[idx].get() : nullptr;
}

// `ExprStmt` 里的 `name(args...)` → 取 callee 名（非 Identifier callee 返回空）
std::string callNameOf(const Stmt* s) {
    const auto* es = dynamic_cast<const ExprStmt*>(s);
    if (!es) return {};
    const auto* call = dynamic_cast<const CallExpr*>(es->expr.get());
    if (!call) return {};
    const auto* id = dynamic_cast<const Identifier*>(call->callee.get());
    return id ? id->name : std::string{};
}

// 按织入顺序收集调用名（`target.func()` 展开成闭包字面量 + 立即调用 ⇒ 递归进闭包体）
void collectCallNames(const BlockStmt& b, std::vector<std::string>& out) {
    for (auto& s : b.stmts) {
        const auto* es = dynamic_cast<const ExprStmt*>(s.get());
        if (!es) continue;
        const auto* call = dynamic_cast<const CallExpr*>(es->expr.get());
        if (!call) continue;
        if (auto* id = dynamic_cast<const Identifier*>(call->callee.get())) {
            out.push_back(id->name);
            continue;
        }
        if (auto* fe = dynamic_cast<const FunExpr*>(call->callee.get()); fe && fe->body) {
            collectCallNames(*fe->body, out);
        }
    }
}

// 原稿示例（B2/B3/C1 共用）：注解器 + 目标 + 前置声明
const char* kLoggedSource =
    "type Db = { v: int }\n"
    "fun (self Db) exec(sql: string) -> int { return self.v }\n"
    "\n"
    "#fun Logged(tag: string, target: #reflect.Target) -> Code {\n"
    "    return Aura {\n"
    "        log_enter(tag)\n"
    "        let r = target.func()\n"
    "        log_exit(tag)\n"
    "        return r\n"
    "    }\n"
    "}\n"
    "\n"
    "fun log_enter(tag: string) { }\n"
    "fun log_exit(tag: string) { }\n"
    "\n"
    "#Logged(tag = \"db\")\n"
    "fun query(db: Db, sql: string) -> int { return db.exec(sql) }\n";

}  // namespace

// ============================================================
// B1：void `fun` + `#fun Noop(target) -> Code { return Aura {} }` + `#Noop()`
//     目标体**被替换为空**（织入是替换不是包裹）
// ============================================================
TEST(Phase6Annotator, B1NoopReplacesBodyWithEmptyBlock) {
    DiagnosticEngine diag;
    std::unique_ptr<Program> prog;
    const bool ok = runPipeline(
        "#fun Noop(target: #reflect.Target) -> Code { return Aura { } }\n"
        "#Noop()\n"
        "fun v() { }\n",
        diag, &prog);
    ASSERT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const BlockStmt* body = bodyOf(*prog, "v");
    ASSERT_TRUE(body != nullptr);
    EXPECT_TRUE(body->stmts.empty());            // 被替换为空 block
}

// ============================================================
// B2：原稿示例 `#Logged(tag = "db")` + `query(sql)` ⇒ 织入体含
//     `log_enter("db")` / `log_exit("db")`，中间是 `let r = target.func()` 的闭包调用
// ============================================================
TEST(Phase6Annotator, B2LoggedWeavesEnterExitWithTag) {
    DiagnosticEngine diag;
    std::unique_ptr<Program> prog;
    const bool ok = runPipeline(kLoggedSource, diag, &prog);
    ASSERT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const BlockStmt* body = bodyOf(*prog, "query");
    ASSERT_TRUE(body != nullptr);
    ASSERT_EQ(body->stmts.size(), (size_t)4);

    // ① log_enter("db")
    EXPECT_EQ(callNameOf(stmtAt(*body, 0)), std::string("log_enter"));
    {
        const auto* es = dynamic_cast<const ExprStmt*>(stmtAt(*body, 0));
        ASSERT_TRUE(es != nullptr);
        const auto* call = dynamic_cast<const CallExpr*>(es->expr.get());
        ASSERT_TRUE(call != nullptr);
        ASSERT_EQ(call->args.size(), (size_t)1);
        const auto* arg = dynamic_cast<const StringLiteral*>(call->args[0].get());
        ASSERT_TRUE(arg != nullptr);
        EXPECT_EQ(arg->value, std::string("db"));
    }

    // ② let r = target.func()（闭包字面量 + 立即调用）
    const auto* r = dynamic_cast<const LetDecl*>(stmtAt(*body, 1));
    ASSERT_TRUE(r != nullptr);
    EXPECT_EQ(r->name, std::string("r"));
    const auto* call = dynamic_cast<const CallExpr*>(r->initializer.get());
    ASSERT_TRUE(call != nullptr);
    EXPECT_TRUE(dynamic_cast<const FunExpr*>(call->callee.get()) != nullptr);

    // ③ log_exit("db")
    EXPECT_EQ(callNameOf(stmtAt(*body, 2)), std::string("log_exit"));
    {
        const auto* es = dynamic_cast<const ExprStmt*>(stmtAt(*body, 2));
        ASSERT_TRUE(es != nullptr);
        const auto* exitCall = dynamic_cast<const CallExpr*>(es->expr.get());
        ASSERT_TRUE(exitCall != nullptr);
        ASSERT_EQ(exitCall->args.size(), (size_t)1);
        const auto* arg = dynamic_cast<const StringLiteral*>(exitCall->args[0].get());
        ASSERT_TRUE(arg != nullptr);
        EXPECT_EQ(arg->value, std::string("db"));
    }

    // ④ return r
    const auto* ret = dynamic_cast<const ReturnStmt*>(stmtAt(*body, 3));
    ASSERT_TRUE(ret != nullptr);
    const auto* retId = dynamic_cast<const Identifier*>(ret->expr.get());
    ASSERT_TRUE(retId != nullptr);
    EXPECT_EQ(retId->name, std::string("r"));
}

// ============================================================
// B3：`target.func()` 执行原体 —— 闭包带**目标原形参** `(db, sql)`，
//     调用点按当前作用域名传实参（不是捕获）；闭包体内仍是 `db.exec(sql)`
// ============================================================
TEST(Phase6Annotator, B3TargetFuncPassesArgumentsNotCaptures) {
    DiagnosticEngine diag;
    std::unique_ptr<Program> prog;
    const bool ok = runPipeline(kLoggedSource, diag, &prog);
    ASSERT_TRUE(ok);
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const BlockStmt* body = bodyOf(*prog, "query");
    ASSERT_TRUE(body != nullptr);
    const auto* r = dynamic_cast<const LetDecl*>(stmtAt(*body, 1));
    ASSERT_TRUE(r != nullptr);
    const auto* call = dynamic_cast<const CallExpr*>(r->initializer.get());
    ASSERT_TRUE(call != nullptr);

    // ① 闭包形参 = 目标原形参
    const auto* closure = dynamic_cast<const FunExpr*>(call->callee.get());
    ASSERT_TRUE(closure != nullptr);
    ASSERT_EQ(closure->params.size(), (size_t)2);
    EXPECT_EQ(closure->params[0].name, std::string("db"));
    EXPECT_EQ(closure->params[1].name, std::string("sql"));

    // ② 调用点实参 = 当前作用域同名标识符（按形参名生成）
    ASSERT_EQ(call->args.size(), (size_t)2);
    const auto* a0 = dynamic_cast<const Identifier*>(call->args[0].get());
    const auto* a1 = dynamic_cast<const Identifier*>(call->args[1].get());
    ASSERT_TRUE(a0 != nullptr);
    ASSERT_TRUE(a1 != nullptr);
    EXPECT_EQ(a0->name, std::string("db"));
    EXPECT_EQ(a1->name, std::string("sql"));

    // ③ 闭包体内保留原体 `return db.exec(sql)`（sql 作为实参传入）
    ASSERT_TRUE(closure->body != nullptr);
    ASSERT_EQ(closure->body->stmts.size(), (size_t)1);
    const auto* ret = dynamic_cast<const ReturnStmt*>(stmtAt(*closure->body, 0));
    ASSERT_TRUE(ret != nullptr);
    const auto* exec = dynamic_cast<const MethodCallExpr*>(ret->expr.get());
    ASSERT_TRUE(exec != nullptr);
    EXPECT_EQ(exec->method, std::string("exec"));
    const auto* obj = dynamic_cast<const Identifier*>(exec->object.get());
    ASSERT_TRUE(obj != nullptr);
    EXPECT_EQ(obj->name, std::string("db"));
    ASSERT_EQ(exec->args.size(), (size_t)1);
    const auto* execArg = dynamic_cast<const Identifier*>(exec->args[0].get());
    ASSERT_TRUE(execArg != nullptr);
    EXPECT_EQ(execArg->name, std::string("sql"));
}

// ============================================================
// B4：`#A` + `#B` 叠加 ⇒ 顺序 A→B→原体→B→A（从近到远应用）
// ============================================================
TEST(Phase6Annotator, B4StackedAnnotatorsWrapInOrder) {
    DiagnosticEngine diag;
    std::unique_ptr<Program> prog;
    const bool ok = runPipeline(
        "#fun A(target: #reflect.Target) -> Code {\n"
        "    return Aura {\n"
        "        a()\n"
        "        target.func()\n"
        "        a2()\n"
        "    }\n"
        "}\n"
        "#fun B(target: #reflect.Target) -> Code {\n"
        "    return Aura {\n"
        "        b()\n"
        "        target.func()\n"
        "        b2()\n"
        "    }\n"
        "}\n"
        "fun a() { }\n"
        "fun a2() { }\n"
        "fun b() { }\n"
        "fun b2() { }\n"
        "fun orig() { }\n"
        "\n"
        "#A()\n"
        "#B()\n"
        "fun f() { orig() }\n",
        diag, &prog);
    ASSERT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const BlockStmt* body = bodyOf(*prog, "f");
    ASSERT_TRUE(body != nullptr);
    std::vector<std::string> names;
    collectCallNames(*body, names);
    const std::vector<std::string> expected = {"a", "b", "orig", "b2", "a2"};
    EXPECT_EQ(names.size(), expected.size());
    for (size_t k = 0; k < expected.size() && k < names.size(); ++k)
        EXPECT_EQ(names[k], expected[k]);
}

// ============================================================
// B5-D1：注解器名不存在 ⇒ `undefined compile-time function '#Nope'`
// ============================================================
TEST(Phase6Annotator, B5D1UndefinedAnnotator) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#Nope()\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "undefined compile-time function '#Nope'");
}

// ============================================================
// B5-D2：名字解析到非 `#fun` ⇒ `annotator 'Logged' must be declared with '#fun'`
// ============================================================
TEST(Phase6Annotator, B5D2DeclaredWithoutHashFun) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "fun Logged(target: int) { }\n"
        "#Logged()\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "annotator 'Logged' must be declared with '#fun'");
}

// ============================================================
// B5-D3：返回类型不是 `Code` ⇒ `annotator 'Logged' must return 'Code'`
// ============================================================
TEST(Phase6Annotator, B5D3ReturnTypeNotCode) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun Logged(target: #reflect.Target) -> int { return 1 }\n"
        "#Logged()\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "annotator 'Logged' must return 'Code'");
}

// ============================================================
// B5-D4：实参非命名形态 ⇒ `annotator arguments must be named ('tag = value')`
// ============================================================
TEST(Phase6Annotator, B5D4PositionalArgument) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun ann(tag: string, target: #reflect.Target) -> Code { return Aura { } }\n"
        "#ann(\"x\")\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "annotator arguments must be named ('tag = value')");
}

// ============================================================
// B5-D5：手写 `target` 实参 ⇒ `'target' is injected by the compiler; do not pass it`
// ============================================================
TEST(Phase6Annotator, B5D5ExplicitTargetArgument) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun ann(tag: string, target: #reflect.Target) -> Code { return Aura { } }\n"
        "#ann(tag = \"x\", target = 1)\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "'target' is injected by the compiler; do not pass it");
}

// ============================================================
// B5-D6：`target` 不在末位 ⇒ `annotator 'bad' must declare 'target' as its last parameter`
// ============================================================
TEST(Phase6Annotator, B5D6TargetNotLastParameter) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun bad(target: #reflect.Target, n: int) -> Code { return Aura { } }\n"
        "#bad(n = 1)\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "annotator 'bad' must declare 'target' as its last parameter");
}

// ============================================================
// B5-D7：声明返回 Code 但实际返回非 Code ⇒ `annotator 'r' must return 'Code'`
// ============================================================
TEST(Phase6Annotator, B5D7ReturnsNonCodeValue) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun r(target: #reflect.Target) -> Code { return 1 }\n"
        "#r()\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "annotator 'r' must return 'Code'");
}

// ============================================================
// B5-D9：目标既非 fun 也非 method ⇒ `annotators can be applied to 'fun'/'method' only`
//   · 普通 `type` 声明
//   · `interface` 声明
//   feature-21 P8 阶段 5 定案：注解器 = 替换目标**函数体** ⇒ 只能贴 fun / method；
//   type / interface 没有体可替换 ⇒ 明确报错（旧文案 "only supported on 'fun' in Phase 6"
//   随多目标支持失效，本用例按 §三 语义升级改为断言新文案，仍保留 type/interface 报错的判别力）。
//   ⚠️ `#type` 不在本用例：Parser 的挂载白名单（DeclParser.cpp:10-15）不含 MetaTypeDecl，
//      `#ann() #type T = ...` 会先被 Parser 拒（实测）。
//   ⚠️ 编译期方法（`#` 接收者）自阶段 5 起也是合法 method 目标 ⇒ 不再断言 D9
//      （旧子用例已移除；method 真织入由 test_annotator_targets.cpp 的 T49/T52 覆盖）。
// ============================================================
TEST(Phase6Annotator, B5D9TargetIsNotFun) {
    {
        DiagnosticEngine diag;
        const bool ok = runPipeline(
            "#fun ann(target: #reflect.Target) -> Code { return Aura { } }\n"
            "#ann()\n"
            "type T = { a: int }\n",
            diag);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "annotators can be applied to 'fun'/'method' only (got 'type')");
    }
    {
        DiagnosticEngine diag;
        const bool ok = runPipeline(
            "#fun ann(target: #reflect.Target) -> Code { return Aura { } }\n"
            "#ann()\n"
            "interface I { foo() -> int }\n",
            diag);
        EXPECT_FALSE(ok);
        EXPECT_DIAG_CONTAINS(diag, "annotators can be applied to 'fun'/'method' only (got 'interface')");
    }
}

// ============================================================
// B5-D10：织入产物里再出现注解器前缀 ⇒ `nested annotator application is not supported (Phase 6)`
//
// 说明（实测）：D10 是**防御性**检查。源码级「引述体内带注解器前缀的声明」会被更早的
// 阶段拦下 —— 块内 `fun` 声明 ⇒ ExpandConst 报 `import/declaration must appear at
// module top level`（`scripts/f21_p6_b2_xd10*.aura` 实测）；块内 `let` 带 `#X()` 前缀
// ⇒ Parser 报 `metadata cannot be mounted on this declaration`。故本用例在 ExpandConst
// 之后把 `#inner()` 前缀直接挂到注解器引述体的 LetDecl 上，单独钉住 checkNestedAnnotator。
// ============================================================
TEST(Phase6Annotator, B5D10NestedAnnotatorApplicationRejected) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "#fun inner(target: #reflect.Target) -> Code { return Aura { } }\n"
        "#fun outer(target: #reflect.Target) -> Code { return Aura { let x = 1 } }\n"
        "#outer()\n"
        "fun m() { }\n",
        diag);
    ASSERT_TRUE(prog != nullptr);
    {
        ModuleManager mgr(diag);
        CompilationDriver driver(diag);
        ASSERT_TRUE(driver.expandSingleFile(*prog, kModule, mgr));
    }

    // 定位 outer 的 `Aura { let x = 1 }`，给 LetDecl 挂上 `#inner()` 前缀
    const FunDecl* outer = topFun(*prog, "outer");
    ASSERT_TRUE(outer != nullptr);
    ASSERT_TRUE(outer->body != nullptr);
    const auto* ret = dynamic_cast<const ReturnStmt*>(stmtAt(*outer->body, 0));
    ASSERT_TRUE(ret != nullptr);
    const auto* quote = dynamic_cast<const QuoteExpr*>(ret->expr.get());
    ASSERT_TRUE(quote != nullptr);
    ASSERT_TRUE(quote->block != nullptr);
    auto* letDecl = const_cast<LetDecl*>(
        dynamic_cast<const LetDecl*>(stmtAt(*quote->block, 0)));
    ASSERT_TRUE(letDecl != nullptr);

    auto prefix = std::make_unique<MetaCallExpr>();
    {
        auto ref = std::make_unique<MetaValueRefExpr>();
        ref->name = "inner";
        prefix->callee = std::move(ref);
    }
    letDecl->metaPrefixes.push_back(std::move(prefix));

    const bool ok = runFromProgram(prog, diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "nested annotator application is not supported (Phase 6)");
}

// ============================================================
// B5-D13：同名参数重复 ⇒ `duplicate annotator argument 'tag'`
// ============================================================
TEST(Phase6Annotator, B5D13DuplicateArgument) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun ann(tag: string, target: #reflect.Target) -> Code { return Aura { } }\n"
        "#ann(tag = \"a\", tag = \"b\")\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "duplicate annotator argument 'tag'");
}

// ============================================================
// B5-D14：缺业务形参 ⇒ `missing annotator argument 'tag'`
// ============================================================
TEST(Phase6Annotator, B5D14MissingArgument) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun ann(tag: string, target: #reflect.Target) -> Code { return Aura { } }\n"
        "#ann()\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "missing annotator argument 'tag'");
}

// ============================================================
// B5-D15：泛型目标 —— feature-21 P8 阶段 5（5.7）定案：**放行**
//   旧断言「annotators on generic functions are not supported (Phase 6)」随 5.7 失效。
//   理由（change.md §5.7）：注解器只做**声明级**织入、不实例化泛型体 ⇒ 无「泛型上下文
//   无法生成 C++」问题；默认参数照常参与织入。本用例按 §三 语义升级改为「不报错 + 真织入」。
// ============================================================
TEST(Phase6Annotator, B5D15GenericTargetAllowed) {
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

    const FunDecl* f = prog ? topFun(*prog, "f") : nullptr;
    ASSERT_TRUE(f != nullptr);
    ASSERT_TRUE(f->body != nullptr);
    ASSERT_EQ(f->body->stmts.size(), (size_t)1);
    const auto* y = dynamic_cast<const LetDecl*>(f->body->stmts[0].get());
    ASSERT_TRUE(y != nullptr);
    EXPECT_EQ(y->name, std::string("y"));
}

// ============================================================
// B5-D16：CodeSpliceStmt 泄漏到 Sema ⇒ `internal error: unresolved code splice`
//   本用例**故意不跑** AnnotatePass（否则注入会把它清空），直接进 Sema 钉住泄漏防御。
// ============================================================
TEST(Phase6Annotator, B5D16SpliceLeakDetectedBySema) {
    DiagnosticEngine diag;
    PipelineOptions opt;
    opt.annotate = false;        // 跳过注入 ⇒ 占位残留
    opt.runExpressions = true;
    opt.runSema = true;
    const bool ok = runPipeline(
        "#fun make() -> Code { return Aura { let y = 1 } }\n"
        "#const c = #make()\n"
        "fun f() {\n"
        "    #c\n"
        "}\n",
        diag, nullptr, opt);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "internal error: unresolved code splice");
}

// ============================================================
// B5-D17：语句位 `#c` 的值不是 Code ⇒ `'#c' is not a Code value`
// ============================================================
TEST(Phase6Annotator, B5D17StatementSpliceNotCode) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun make() -> int { return 1 }\n"
        "#const c = #make()\n"
        "fun f() {\n"
        "    #c\n"
        "}\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "'#c' is not a Code value");
}

// ============================================================
// B5-D18：`#fun` 体内出现 CodeSpliceStmt ⇒
//          `code injection is not allowed inside a '#fun' body`
// ============================================================
TEST(Phase6Annotator, B5D18SpliceInsideComptimeBody) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun make() -> Code { return Aura { let y = 1 } }\n"
        "#const c = #make()\n"
        "#fun g() -> Code { #c }\n"
        "fun main() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "code injection is not allowed inside a '#fun' body");
}

// ============================================================
// B5-D21：语句位 `#c` 的生产者带 target 形参 ⇒
//          `'#ann' requires a target and cannot be used in statement position`
// ============================================================
TEST(Phase6Annotator, B5D21TargetAnnotatorInStatementPosition) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun ann(tag: string, target: #reflect.Target) -> Code { return Aura { } }\n"
        "#const c = #ann(tag = \"x\")\n"
        "fun f() {\n"
        "    #c\n"
        "}\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag,
        "'#ann' requires a target and cannot be used in statement position");
}

// ============================================================
// B5-D22：声明前缀位的 `#fun -> Code` 没有 target 形参 ⇒
//          `'#make' is not an annotator (missing a 'target: #reflect.Target' parameter)`
// ============================================================
TEST(Phase6Annotator, B5D22CodeProducerUsedAsAnnotator) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun make(n: int) -> Code { return Aura { let y = n } }\n"
        "#make(1)\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag,
        "'#make' is not an annotator (missing a 'target: #reflect.Target' parameter)");
}

// ============================================================
// B5-D23：未知实参名 ⇒ `unknown annotator argument 'nope'`
// ============================================================
TEST(Phase6Annotator, B5D23UnknownArgument) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun ann(tag: string, target: #reflect.Target) -> Code { return Aura { } }\n"
        "#ann(nope = \"x\")\n"
        "fun f() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "unknown annotator argument 'nope'");
}

// ============================================================
// B6：`#A` 挂在 `method` 上 —— feature-21 P8 阶段 5 定案：method 也是注解器目标
//   （注解器 = 替换函数体；`fun` 与 `method` 都有体）。旧断言「method ⇒ D9」随阶段 5 失效，
//   本用例按 §三 语义升级改为正向：method 织入真的发生（body 被替换为注解器返回的引述体）。
// ============================================================
TEST(Phase6Annotator, B6AnnotatorOnMethodAccepted) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "type P = { x: int }\n"
        "#fun ann(target: #reflect.Target) -> Code { return Aura { let y = 1 } }\n"
        "#ann()\n"
        "fun (self P) m() { let x = 2 }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// 批 F（F2 / CT_R3 §8.10）：零参注解器裸写 `#Noop`（漏括号）⇒ 提示 did you mean '#Noop()'?
//   裸 `#Noop` 在声明前缀位被解析成 `#const` 引用；ExpandConst 的 UnquoteWalker 在
//   「未定义」分支识别出它是注解器（#fun + 末位 #reflect.Target）后追加提示；
//   非注解器未定义仍按原文案（`#const` 引用不回归）。
// ============================================================
TEST(Phase6Annotator, BareAnnotatorNameSuggestsParens) {
    DiagnosticEngine diag;
    const bool ok = runPipeline(
        "#fun Noop(target: #reflect.Target) -> Code { return Aura { } }\n"
        "#Noop\n"
        "fun v() { }\n",
        diag);
    EXPECT_FALSE(ok);
    EXPECT_DIAG_CONTAINS(diag, "did you mean '#Noop()'?");

    // 反面控制：不是注解器的裸名未定义 ⇒ 原文案、无注解器提示
    DiagnosticEngine diag2;
    const bool ok2 = runPipeline("#Missing\nfun v() { }\n", diag2);
    EXPECT_FALSE(ok2);
    EXPECT_DIAG_CONTAINS(diag2, "'#const' reference '#Missing' is not defined");
    EXPECT_TRUE(allErrorsOf(diag2).find("did you mean") == std::string::npos);

    // 加括号形态正常（既有行为）
    DiagnosticEngine diag3;
    const bool ok3 = runPipeline(
        "#fun Noop(target: #reflect.Target) -> Code { return Aura { } }\n"
        "#Noop()\n"
        "fun v() { }\n",
        diag3);
    EXPECT_TRUE(ok3);
    if (!ok3) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag3));
}

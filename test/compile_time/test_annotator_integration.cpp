// ============================================================
// test_annotator_integration.cpp — feature-21 Phase 6 · C 部分：端到端（C1–C4）
//
// 权威：change.md §3.3（`change.md:1356-1365`）；简报 scripts/f21_p6_test_brief.md
//
// 与 B 部分的差别：这里必须走**完整产品链路**
//   parse → `#const` 展开 → 索引 → EvalPass(A+B) → AnnotatePass → EvalPass(C)
//   → SemAnalyzer → CodeGenerator（不落盘、不起子进程）
// 断言「生成代码里真的出现织入产物」以及「织入产物里的 `#(...)` 已被 C 阶段求值」。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "AST/Expr.h"
#include "AST/Stmt.h"
#include "CodeGen/CodeGen.h"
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
// 完整链路 driver：和 main.cpp 单文件入口同序，最后产 C++ 文本
// ============================================================
struct CgOut {
    bool ok = false;
    std::string cpp;                              // header + metaImpl + impl + footer
    std::unique_ptr<Program> prog;                // 供 AST 断言
};

CgOut compileToCpp(const std::string& src, DiagnosticEngine& diag) {
    CgOut out;
    auto prog = parseSource(src, diag);
    if (!prog) return out;

    ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    {
        CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*prog, kModule, mgr)) return out;
    }
    loadImportedBuiltins(mgr, *prog);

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
        if (!errors.empty()) return out;
    }

    ct::EvalPass meta(diag, index, kModule);
    meta.setMetaDeps(&reg, &mounts);
    meta.setTypeIndex(&typeIndex);
    if (!meta.runMetadata(*prog)) return out;
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后、Annotate/C/Sema 之前）。
    if (!meta.evaluatePredicatesForModule(kModule)) return out;

    ct::AnnotatePass ann(diag, index, kModule, &reg, &mounts, &typeIndex);
    if (!ann.run(*prog)) return out;

    ct::EvalPass expr(diag, index, kModule);
    expr.setMetaDeps(&reg, &mounts);
    expr.setTypeIndex(&typeIndex);
    if (!expr.runExpressions(*prog)) return out;

    // ⚠️ sema 必须活到 generate 返回（typeStore_ 指针由 CodeGen 读取）
    SemAnalyzer sema(diag);
    sema.setMetaContext(&reg, &mounts, kModule);
    if (!sema.analyze(*prog)) return out;
    if (diag.hasErrors()) return out;

    CodeGenConfig cfg;                            // 默认 Inline（metaImpl 内嵌）
    CodeGenerator cg(diag);
    // feature-24 批 4：GenerateOptions + 单文件 self summary（统一 helper）
    const CompileUnit unit = generateSingleFile(sema, *prog, cg, diag, "main", {},
                                                 std::string(), cfg, "", NullMetadata);
    out.cpp = unit.header + unit.metaImpl + unit.impl + unit.footer;
    out.ok = !diag.hasErrors();
    if (!out.ok) return out;
    out.prog = std::move(prog);
    return out;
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

// 原稿示例（C1）：注解器 + 目标 + main，可过 Sema / CodeGen
const char* kLoggedProgram =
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
    "fun query(db: Db, sql: string) -> int { return db.exec(sql) }\n"
    "\n"
    "fun main(io: Io) { }\n";

}  // namespace

// ============================================================
// C1：原稿示例端到端编译通过；生成代码含 log_enter / log_exit（且 enter 先于 exit）
// ============================================================
TEST(Phase6AnnotatorIntegration, C1LoggedExampleCompilesEndToEnd) {
    DiagnosticEngine diag;
    auto out = compileToCpp(kLoggedProgram, diag);
    ASSERT_TRUE(out.ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!out.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const auto enter = out.cpp.find("log_enter(");
    const auto exit = out.cpp.find("log_exit(");
    EXPECT_TRUE(enter != std::string::npos);
    EXPECT_TRUE(exit != std::string::npos);
    if (enter != std::string::npos && exit != std::string::npos) {
        EXPECT_TRUE(enter < exit);                 // 织入顺序：enter → ... → exit
    }
    EXPECT_CONTAINS(out.cpp, "\"db\"");            // tag 已在引述时替换为字面量
}

// ============================================================
// C2：注解器 Code 里含 `#(...)`，织入后由 C 阶段就地求值成功
// ============================================================
TEST(Phase6AnnotatorIntegration, C2EvalExprInsideWovenBodyResolved) {
    DiagnosticEngine diag;
    auto out = compileToCpp(
        "#fun Calc(target: #reflect.Target) -> Code {\n"
        "    return Aura {\n"
        "        let n = #(2 + 3)\n"
        "        target.func()\n"
        "    }\n"
        "}\n"
        "#Calc()\n"
        "fun f() { }\n"
        "fun main(io: Io) { }\n",
        diag);
    ASSERT_TRUE(out.ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!out.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const BlockStmt* body = bodyOf(*out.prog, "f");
    ASSERT_TRUE(body != nullptr);
    ASSERT_EQ(body->stmts.size(), (size_t)2);
    const auto* n = dynamic_cast<const LetDecl*>(stmtAt(*body, 0));
    ASSERT_TRUE(n != nullptr);
    EXPECT_EQ(n->name, std::string("n"));
    const auto* iv = dynamic_cast<const IntLiteral*>(n->initializer.get());
    ASSERT_TRUE(iv != nullptr);                    // `#(...)` 已被 C 阶段回写
    EXPECT_EQ(iv->value, (int64_t)5);
}

// ============================================================
// C3：注解器读 `#reflect.target().name`（引述之外）⇒ 得到目标名 "query"
// ============================================================
TEST(Phase6AnnotatorIntegration, C3AnnotatorReadsTargetName) {
    DiagnosticEngine diag;
    auto out = compileToCpp(
        "type Db = { v: int }\n"
        "fun (self Db) exec(sql: string) -> int { return self.v }\n"
        "#fun Touch(target: #reflect.Target) -> Code {\n"
        "    let nm = #reflect.target().name\n"
        "    return Aura {\n"
        "        mark(nm)\n"
        "        return target.func()\n"
        "    }\n"
        "}\n"
        "fun mark(nm: string) { }\n"
        "#Touch()\n"
        "fun query(db: Db, sql: string) -> int { return db.exec(sql) }\n"
        "fun main(io: Io) { }\n",
        diag);
    if (!out.ok) {
        aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
        return;
    }
    ASSERT_TRUE(out.ok);
    EXPECT_FALSE(diag.hasErrors());

    const BlockStmt* body = bodyOf(*out.prog, "query");
    ASSERT_TRUE(body != nullptr);
    ASSERT_TRUE(body->stmts.size() >= (size_t)2);  // mark(...) + return target.func()
    const auto* es = dynamic_cast<const ExprStmt*>(stmtAt(*body, 0));
    ASSERT_TRUE(es != nullptr);
    const auto* call = dynamic_cast<const CallExpr*>(es->expr.get());
    ASSERT_TRUE(call != nullptr);
    const auto* callee = dynamic_cast<const Identifier*>(call->callee.get());
    ASSERT_TRUE(callee != nullptr);
    EXPECT_EQ(callee->name, std::string("mark"));
    ASSERT_EQ(call->args.size(), (size_t)1);
    const auto* arg = dynamic_cast<const StringLiteral*>(call->args[0].get());
    ASSERT_TRUE(arg != nullptr);
    EXPECT_EQ(arg->value, std::string("query"));   // 📌 目标名来自 #reflect.target().name
    EXPECT_CONTAINS(out.cpp, "\"query\"");
}

// ============================================================
// C4：`#const c = #make()` 端到端 —— 注入的语句进入生成代码
// ============================================================
TEST(Phase6AnnotatorIntegration, C4ConstCodeSpliceEndToEnd) {
    DiagnosticEngine diag;
    auto out = compileToCpp(
        "#fun make() -> Code { return Aura { let y = 7 } }\n"
        "#const c = #make()\n"
        "fun main(io: Io) {\n"
        "    #c\n"
        "    io.println(str(y))\n"
        "}\n",
        diag);
    ASSERT_TRUE(out.ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!out.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    EXPECT_CONTAINS(out.cpp, "int32_t y = 7");
}

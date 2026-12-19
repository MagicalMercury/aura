// ============================================================
// test_quote.cpp — feature-21 Phase 6 · A 部分：`Aura{...}` 引述（A1–A13）
//
// 权威：change.md §3.1（`change.md:1316-1341`）；简报 scripts/f21_p6_test_brief.md
// 依据实现：`src/CompileTime/QuoteSubstitute.{h,cpp}`（作用域感知替换）、
//           `src/CompileTime/Evaluator.cpp::evalQuote`（引述 → Code 值）、
//           `src/CompileTime/AnnotatePass.cpp::spliceInBlock`（语句位 Code 注入）。
//
// 口径：
//   · driver 与 `src/main.cpp` 单文件入口同序（照抄 test_by_predicate.cpp）：
//       parse
//       → `#const` 展开（CompilationDriver::expandSingleFile）
//       → ct::DeclIndex.addModule + ct::TypeIndex.addModule + ct::MetaRegistry.addModule
//       → ct::EvalPass(meta).setMetaDeps + setTypeIndex + runMetadata
//       → ct::AnnotatePass::run              ← ★ Phase 6 新增（A8/A9/A10 必需）
//       → ct::EvalPass(expr).setMetaDeps + setTypeIndex + runExpressions
//       → （可选）SemAnalyzer::setMetaContext + analyze
//     注意：`#const c = #f(1)` 是 MetaCallExpr 初值，ExpandConst 只做**注册/删除**不做求值，
//     故 A1/A2/A3/A4/A7/A13 走「直接求值该 `#const` 初值」的轻量 driver（不经 ExpandConst，
//     否则 `#const` 声明已被删除）；其余用例走完整管线。
//   · 诊断只按**子串**匹配（不断言总条数，避免随实现细节翻红）；
//   · 模块级 `let` 不合法，本文件用例不写模块级 `let`。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "AST/Expr.h"
#include "AST/Stmt.h"
#include "CompileTime/AnnotatePass.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/Evaluator.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "CompileTime/TypeIndex.h"
#include "CompileTime/Value.h"
#include "Module/CompilationDriver.h"
#include "Sema/SemAnalyzer.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace Aura;
using namespace aura_test;

namespace {

// 与 main.cpp 单文件入口一致：模块路径写在调用侧，注册/查询同键。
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
// driver ①：完整管线（与 src/main.cpp:131-222 单文件入口同序）
// ============================================================
struct PipelineOptions {
    bool annotate = true;        // 插 AnnotatePass（A8/A9/A10 必需）
    bool runExpressions = true;  // C 阶段
    bool runSema = false;        // 语义分析（默认不跑，A 部分只关心求值/注入）
};

struct PipelineOut {
    bool ok = false;
    std::unique_ptr<Program> prog;
};

PipelineOut runPipeline(const std::string& src, DiagnosticEngine& diag,
                        const PipelineOptions& opt = {}) {
    PipelineOut out;
    auto prog = parseSource(src, diag);
    if (!prog) return out;

    // feature-21 Phase 2 §3.7.1：`#const` 展开必须在 MetaRegistry / EvalPass **之前**。
    {
        ModuleManager mgr(diag);
        CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*prog, kModule, mgr)) return out;
    }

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

    // A（`#type` 默认值）+ B（挂载表收集 + `by #f` 谓词）
    ct::EvalPass meta(diag, index, kModule);
    meta.setMetaDeps(&reg, &mounts);
    meta.setTypeIndex(&typeIndex);
    if (!meta.runMetadata(*prog)) return out;
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后、Annotate/C/Sema 之前）。
    if (!meta.evaluatePredicatesForModule(kModule)) return out;

    // ★ Phase 6：注解器织入 + 语句位 Code 注入（必须在 C 之前）
    if (opt.annotate) {
        ct::AnnotatePass ann(diag, index, kModule, &reg, &mounts, &typeIndex);
        if (!ann.run(*prog)) return out;
    }

    // C（表达式位求值回写 + 编译期专属值守卫）
    if (opt.runExpressions) {
        ct::EvalPass expr(diag, index, kModule);
        expr.setMetaDeps(&reg, &mounts);
        expr.setTypeIndex(&typeIndex);
        if (!expr.runExpressions(*prog)) return out;
    }

    if (opt.runSema) {
        SemAnalyzer sema(diag);
        sema.setMetaContext(&reg, &mounts, kModule);
        if (!sema.analyze(*prog)) return out;
    }

    out.ok = true;
    out.prog = std::move(prog);
    return out;
}

// ============================================================
// driver ②：直接求值某个 `#const` 的初值（A1/A2/A3/A4/A7/A13）
// 这些用例要检查 Code 值内部 AST，而 `#const` 声明会被 ExpandConst 删除 ⇒ 不经展开。
// ============================================================
struct ConstEvalOut {
    bool ok = false;
    ct::Value value;
};

ConstEvalOut evalConst(const std::string& src, const std::string& constName,
                       DiagnosticEngine& diag) {
    ConstEvalOut out;
    auto prog = parseSource(src, diag);
    if (!prog) return out;

    const HashConstDecl* target = nullptr;
    for (auto& d : prog->decls) {
        if (auto* h = dynamic_cast<const HashConstDecl*>(d.get());
            h && h->name == constName) {
            target = h;
            break;
        }
    }
    if (!target || !target->value) {
        aura_test::fail(__FILE__, __LINE__,
                        std::string("test source has no '#const ") + constName + "'");
        return out;
    }

    // feature-24 批 7（D3）：Evaluator 经 DeclIndex 查 `#fun`，必须先接统一 context。
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kModule, *prog);
    ct::DeclIndex index;
    index.setContext(&xmod);
    index.addModule(kModule, *prog);
    ct::Evaluator ev(diag, index, kModule, ct::EvalLimits{});
    ct::Env env;
    try {
        out.value = ev.evalExpr(*target->value, env).wait();
    } catch (const ct::EvalFailure& e) {
        diag.error(e.node ? e.node->line : 0, e.node ? e.node->col : 0, e.message);
        return out;
    }
    out.ok = !diag.hasErrors();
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

const LetDecl* blockLet(const BlockStmt& b, const std::string& name) {
    for (auto& s : b.stmts) {
        if (auto* l = dynamic_cast<const LetDecl*>(s.get()); l && l->name == name) return l;
    }
    return nullptr;
}

// 递归找 CodeSpliceStmt（A8/A9 断言「占位已被铺开」）。
bool blockHasSplice(const BlockStmt& b) {
    for (auto& s : b.stmts) {
        if (!s) continue;
        if (dynamic_cast<const CodeSpliceStmt*>(s.get())) return true;
        if (auto* inner = dynamic_cast<const BlockStmt*>(s.get()); inner && blockHasSplice(*inner)) return true;
        if (auto* n = dynamic_cast<const IfStmt*>(s.get())) {
            if (n->thenBranch && blockHasSplice(*n->thenBranch)) return true;
            for (auto& ei : n->elseIfs)
                if (ei.body && blockHasSplice(*ei.body)) return true;
            if (n->elseBranch && blockHasSplice(*n->elseBranch)) return true;
        }
        if (auto* n = dynamic_cast<const WhileStmt*>(s.get()); n && n->body && blockHasSplice(*n->body)) return true;
        if (auto* n = dynamic_cast<const ForStmt*>(s.get()); n && n->body && blockHasSplice(*n->body)) return true;
    }
    return false;
}

bool programHasSplice(const Program& p) {
    for (auto& d : p.decls) {
        if (auto* f = dynamic_cast<const FunDecl*>(d.get()); f && f->body && blockHasSplice(*f->body)) return true;
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get()); m && m->body && blockHasSplice(*m->body)) return true;
    }
    return false;
}

// 读 reflect.Type 视图的字段（makeTypeView：names = {"name","kind","id"}）
std::string typeField(const ct::Value& t, const char* field) {
    for (size_t k = 0; k < t.names.size() && k < t.elems.size(); ++k)
        if (t.names[k] == field) return t.elems[k].s;
    return "";
}

// 取 Code 值 block 的第 idx 条语句（越界返回 nullptr）
const Stmt* stmtAt(const ct::Value& code, size_t idx) {
    if (!code.code || idx >= code.code->stmts.size()) return nullptr;
    return code.code->stmts[idx].get();
}

}  // namespace

// ============================================================
// A1：`#fun f(x: int) -> Code { return Aura { let y = x } }` + `#f(1)`
//     求值成功；`#reflect.type_of` 的 name = "Code"、kind = "code"
// ============================================================
TEST(Phase6Quote, A1QuoteEvaluatesToCodeType) {
    DiagnosticEngine diag;
    const char* kSrc =
        "#fun f(x: int) -> Code { return Aura { let y = x } }\n"
        "#const C = #f(1)\n"
        "#const T = #reflect.type_of(#f(1))\n";

    auto c = evalConst(kSrc, "C", diag);
    ASSERT_TRUE(c.ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!c.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    EXPECT_TRUE(c.value.kind == ct::Value::Kind::Record);
    EXPECT_EQ(c.value.s, std::string(ct::kCodePrefix));
    EXPECT_TRUE(c.value.code != nullptr);

    auto t = evalConst(kSrc, "T", diag);
    ASSERT_TRUE(t.ok);
    EXPECT_EQ(typeField(t.value, "name"), std::string("Code"));
    EXPECT_EQ(typeField(t.value, "kind"), std::string("code"));
}

// ============================================================
// A2：Code 内 AST —— `let y = x` 的初始化式被替换为 IntLiteral(1)
// ============================================================
TEST(Phase6Quote, A2QuoteBodyParamReplacedByLiteral) {
    DiagnosticEngine diag;
    auto c = evalConst(
        "#fun f(x: int) -> Code { return Aura { let y = x } }\n"
        "#const C = #f(1)\n",
        "C", diag);
    ASSERT_TRUE(c.ok);
    if (!c.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    ASSERT_TRUE(c.value.code != nullptr);
    ASSERT_EQ(c.value.code->stmts.size(), (size_t)1);
    const auto* y = dynamic_cast<const LetDecl*>(stmtAt(c.value, 0));
    ASSERT_TRUE(y != nullptr);
    EXPECT_EQ(y->name, std::string("y"));
    const auto* iv = dynamic_cast<const IntLiteral*>(y->initializer.get());
    ASSERT_TRUE(iv != nullptr);
    EXPECT_EQ(iv->value, (int64_t)1);
}

// ============================================================
// A3：`Aura { let x = 99; let y = x }` —— 内层同名 `x` 屏蔽形参 ⇒ `y = x` 不被替换
// ============================================================
TEST(Phase6Quote, A3InnerLetShadowsParam) {
    DiagnosticEngine diag;
    auto c = evalConst(
        "#fun f(x: int) -> Code { return Aura { let x = 99; let y = x } }\n"
        "#const C = #f(1)\n",
        "C", diag);
    ASSERT_TRUE(c.ok);
    if (!c.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    ASSERT_TRUE(c.value.code != nullptr);
    ASSERT_EQ(c.value.code->stmts.size(), (size_t)2);
    const auto* x = dynamic_cast<const LetDecl*>(stmtAt(c.value, 0));
    ASSERT_TRUE(x != nullptr);
    EXPECT_EQ(x->name, std::string("x"));
    const auto* xiv = dynamic_cast<const IntLiteral*>(x->initializer.get());
    ASSERT_TRUE(xiv != nullptr);
    EXPECT_EQ(xiv->value, (int64_t)99);

    const auto* y = dynamic_cast<const LetDecl*>(stmtAt(c.value, 1));
    ASSERT_TRUE(y != nullptr);
    EXPECT_EQ(y->name, std::string("y"));
    const auto* yiv = dynamic_cast<const Identifier*>(y->initializer.get());
    ASSERT_TRUE(yiv != nullptr);                       // 未被替换成 IntLiteral(1)
    EXPECT_EQ(yiv->name, std::string("x"));
}

// ============================================================
// A4：非形参名字保留 —— `log_enter(tag)` 里 `log_enter` 保留、`tag` → "db"
// ============================================================
TEST(Phase6Quote, A4NonParamNameKeptParamReplaced) {
    DiagnosticEngine diag;
    auto c = evalConst(
        "#fun f(tag: string) -> Code { return Aura { log_enter(tag) } }\n"
        "#const C = #f(\"db\")\n",
        "C", diag);
    ASSERT_TRUE(c.ok);
    if (!c.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const auto* es = dynamic_cast<const ExprStmt*>(stmtAt(c.value, 0));
    ASSERT_TRUE(es != nullptr);
    const auto* call = dynamic_cast<const CallExpr*>(es->expr.get());
    ASSERT_TRUE(call != nullptr);
    const auto* callee = dynamic_cast<const Identifier*>(call->callee.get());
    ASSERT_TRUE(callee != nullptr);
    EXPECT_EQ(callee->name, std::string("log_enter"));
    ASSERT_EQ(call->args.size(), (size_t)1);
    const auto* arg = dynamic_cast<const StringLiteral*>(call->args[0].get());
    ASSERT_TRUE(arg != nullptr);
    EXPECT_EQ(arg->value, std::string("db"));
}

// ============================================================
// A5（Phase 2 回归）：`#const Q = Aura{ let x = 1 }` + 语句位 `#Q` ⇒ 仍走拼接
// ============================================================
TEST(Phase6Quote, A5ConstQuoteStillSplicesInPhase2) {
    DiagnosticEngine diag;
    PipelineOptions opt;
    opt.runSema = true;
    auto out = runPipeline(
        "#const Q = Aura{ let x = 1 }\n"
        "fun f() -> int {\n"
        "    #Q\n"
        "    return x\n"
        "}\n",
        diag, opt);
    ASSERT_TRUE(out.ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!out.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const BlockStmt* body = bodyOf(*out.prog, "f");
    ASSERT_TRUE(body != nullptr);
    const auto* x = blockLet(*body, "x");
    ASSERT_TRUE(x != nullptr);
    const auto* iv = dynamic_cast<const IntLiteral*>(x->initializer.get());
    ASSERT_TRUE(iv != nullptr);
    EXPECT_EQ(iv->value, (int64_t)1);
    EXPECT_FALSE(blockHasSplice(*body));
}

// ============================================================
// A6：Code 进运行期表达式位 ⇒ `compile-time type 'Code' cannot be used in runtime code`
// ============================================================
TEST(Phase6Quote, A6CodeInRuntimeExpressionRejected) {
    DiagnosticEngine diag;
    auto out = runPipeline(
        "#fun f(x: int) -> Code { return Aura { let y = x } }\n"
        "fun g() { let q = #f(1) }\n",
        diag);
    EXPECT_FALSE(out.ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "compile-time type 'Code' cannot be used in runtime code");
}

// ============================================================
// A7：两次 `#f(1)` 的值 `==` ⇒ 不相等（Code 按 ident 身份比较）
// ============================================================
TEST(Phase6Quote, A7TwoQuotesAreNotEqual) {
    DiagnosticEngine diag;
    auto c = evalConst(
        "#fun f(x: int) -> Code { return Aura { let y = x } }\n"
        "#const E = (#f(1) == #f(1))\n",
        "E", diag);
    ASSERT_TRUE(c.ok);
    if (!c.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
    ASSERT_TRUE(c.value.kind == ct::Value::Kind::Bool);
    EXPECT_FALSE(c.value.b);                            // 两个独立 Code 值身份不同
}

// ============================================================
// A8：`#const c = #make()` + 语句位 `#c` ⇒ 语句被铺开（不再有 CodeSpliceStmt）
// ============================================================
TEST(Phase6Quote, A8StatementPositionCodeInjection) {
    DiagnosticEngine diag;
    auto out = runPipeline(
        "#fun make() -> Code { return Aura { let y = 1 } }\n"
        "#const c = #make()\n"
        "fun g() -> int {\n"
        "    #c\n"
        "    return y\n"
        "}\n",
        diag);
    ASSERT_TRUE(out.ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!out.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const BlockStmt* body = bodyOf(*out.prog, "g");
    ASSERT_TRUE(body != nullptr);
    const auto* y = blockLet(*body, "y");
    ASSERT_TRUE(y != nullptr);
    const auto* iv = dynamic_cast<const IntLiteral*>(y->initializer.get());
    ASSERT_TRUE(iv != nullptr);
    EXPECT_EQ(iv->value, (int64_t)1);
    EXPECT_FALSE(programHasSplice(*out.prog));
}

// ============================================================
// A9：A8 放在 `if` 块内 ⇒ 注入到**对应 block**
// ============================================================
TEST(Phase6Quote, A9InjectionGoesIntoNestedBlock) {
    DiagnosticEngine diag;
    auto out = runPipeline(
        "#fun make() -> Code { return Aura { let y = 2 } }\n"
        "#const c = #make()\n"
        "fun g() -> int {\n"
        "    if (true) {\n"
        "        #c\n"
        "    }\n"
        "    return 0\n"
        "}\n",
        diag);
    ASSERT_TRUE(out.ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!out.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const BlockStmt* body = bodyOf(*out.prog, "g");
    ASSERT_TRUE(body != nullptr);
    const auto* branch = dynamic_cast<const IfStmt*>(body->stmts[0].get());
    ASSERT_TRUE(branch != nullptr);
    ASSERT_TRUE(branch->thenBranch != nullptr);
    const auto* y = blockLet(*branch->thenBranch, "y");
    ASSERT_TRUE(y != nullptr);                          // 注入了 if 块，不是外层体
    EXPECT_TRUE(blockLet(*body, "y") == nullptr);
    EXPECT_FALSE(programHasSplice(*out.prog));
}

// ============================================================
// A10：`#make` 返回 `int` + 语句位 `#c` ⇒ `'#c' is not a Code value`（D17）
// ============================================================
TEST(Phase6Quote, A10NonCodeSpliceRejected) {
    DiagnosticEngine diag;
    auto out = runPipeline(
        "#fun make() -> int { return 1 }\n"
        "#const c = #make()\n"
        "fun g() {\n"
        "    #c\n"
        "}\n",
        diag);
    EXPECT_FALSE(out.ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "'#c' is not a Code value");
}

// ============================================================
// A11：引述体内 `target.name` / `target.func(1)` / `#reflect.target()` ⇒ D19
// ============================================================
TEST(Phase6Quote, A11TargetMisuseInQuoteRejected) {
    const char* kTemplate =
        "#fun ann(target: #reflect.Target) -> Code { return Aura { %s } }\n"
        "#ann()\n"
        "fun q() { }\n";
    const char* kBodies[] = {"target.name", "target.func(1)", "#reflect.target()"};
    for (const char* body : kBodies) {
        DiagnosticEngine diag;
        std::string src = kTemplate;
        src.replace(src.find("%s"), 2, body);
        auto out = runPipeline(src, diag);
        EXPECT_FALSE(out.ok);
        EXPECT_TRUE(diag.hasErrors());
        EXPECT_DIAG_CONTAINS(diag,
            "'target' may only be used as 'target.func()' in a quote");
    }
}

// ============================================================
// A12：`Aura { cfg }`（cfg 是 record 类型形参）⇒ D20
// ============================================================
TEST(Phase6Quote, A12RecordValueCannotBeQuoted) {
    DiagnosticEngine diag;
    auto out = runPipeline(
        "#type Cfg = { a: int }\n"
        "#fun ann(cfg: Cfg, target: #reflect.Target) -> Code { return Aura { cfg } }\n"
        "#ann(cfg = #Cfg{ a = 1 })\n"
        "fun q() { }\n",
        diag);
    EXPECT_FALSE(out.ok);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_DIAG_CONTAINS(diag, "value of type 'Cfg' cannot be quoted into a Code");
}

// ============================================================
// A13：`let t = tag + "!"; return Aura { log(t) }` ⇒ `t` 被替换为 "db!"
// ============================================================
TEST(Phase6Quote, A13FunctionLocalReplacedIntoQuote) {
    DiagnosticEngine diag;
    auto c = evalConst(
        "#fun F(tag: string) -> Code {\n"
        "    let t = tag + \"!\"\n"
        "    return Aura { log(t) }\n"
        "}\n"
        "#const C = #F(\"db\")\n",
        "C", diag);
    ASSERT_TRUE(c.ok);
    if (!c.ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    const auto* es = dynamic_cast<const ExprStmt*>(stmtAt(c.value, 0));
    ASSERT_TRUE(es != nullptr);
    const auto* call = dynamic_cast<const CallExpr*>(es->expr.get());
    ASSERT_TRUE(call != nullptr);
    ASSERT_EQ(call->args.size(), (size_t)1);
    const auto* arg = dynamic_cast<const StringLiteral*>(call->args[0].get());
    ASSERT_TRUE(arg != nullptr);                       // 局部变量 t 已替换为字面量
    EXPECT_EQ(arg->value, std::string("db!"));
}

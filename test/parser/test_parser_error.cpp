// ============================================================
// test_parser_error.cpp — Parser 错误恢复与健壮性测试
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "Parser.h"
#include "AST/ASTNode.h"
#include "AST/Stmt.h"
#include "AST/Expr.h"
#include "AST/Type.h"

using namespace Aura;
using namespace aura_test;

// ============================================================
// 词法错误 token 处理
// ============================================================
TEST(ParserError, LexicalErrorToken) {
    // $ 产生 Error token → 顶层声明解析器报告并继续
    DiagnosticEngine diag;
    auto prog = parseSource("let x = 1 $ let y = 2", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected declaration"));
    // 两个 let 仍被解析出来
    EXPECT_EQ(prog->decls.size(), (size_t)2);
}

TEST(ParserError, LexicalErrorRecoversToNextDecl) {
    // 顶层错误 token 后仍能恢复解析后续声明
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { } $ fun g() { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    // 应能解析出 g
    auto* g = as<FunDecl>(declAt(*prog, 1));
    ASSERT_TRUE(g != nullptr);
    EXPECT_EQ(g->name, "g");
}

// ============================================================
// 批 F（F4 / CT_R3 §9.7）：字符串词法错误诊断（干净 1 条、不级联无关语法错）
// ============================================================
TEST(ParserError, UnknownEscapeDiagnosticClean) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "fun main(io: Io) {\n"
        "    io.println(\"bad\\qescape\")\n"
        "}\n", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_EQ(diag.errorCount(), 1);
    EXPECT_TRUE(hasErrorContaining(diag, "lexical error: unknown escape sequence '\\q'"));
    // 不得再报旧行为下的假接受/级联错误
    EXPECT_FALSE(hasErrorContaining(diag, "expected ')' after method arguments"));
}

TEST(ParserError, UnterminatedStringDiagnosticClean) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "fun main(io: Io) {\n"
        "    io.println(\"unterminated)\n"
        "}\n", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_EQ(diag.errorCount(), 1);
    EXPECT_TRUE(hasErrorContaining(diag, "lexical error: unterminated string literal"));
    // 词法错已到 EOF：缺 ')' / '}' 是级联噪声，必须抑制
    EXPECT_FALSE(hasErrorContaining(diag, "expected ')' after method arguments"));
    EXPECT_FALSE(hasErrorContaining(diag, "expected '}'"));
}

// ============================================================
// 声明级错误恢复
// ============================================================
TEST(ParserError, BadDeclRecoversToNext) {
    // 非法声明后，parse() 跳到下一个声明
    DiagnosticEngine diag;
    auto prog = parseSource("let = 1 fun ok() { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    // 至少能解析出 ok
    bool foundOk = false;
    for (auto& d : prog->decls) {
        auto* fn = as<FunDecl>(d.get());
        if (fn && fn->name == "ok") { foundOk = true; break; }
    }
    EXPECT_TRUE(foundOk);
}

TEST(ParserError, MissingFunName) {
    // fun 后跟 {（非 ( 非标识符）→ 函数声明路径报 "expected function name"
    DiagnosticEngine diag;
    auto prog = parseSource("fun { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected function name"));
}

TEST(ParserError, FunWithParenIsMethodDecl) {
    // fun ( 走方法声明路径（fun (self T) ...），不是普通函数
    DiagnosticEngine diag;
    auto prog = parseSource("fun () { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected receiver name"));
}

TEST(ParserError, MissingFunParen) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected '('"));
}

TEST(ParserError, MissingTypeName) {
    DiagnosticEngine diag;
    auto prog = parseSource("type = int", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected type name"));
}

TEST(ParserError, MissingInterfaceName) {
    DiagnosticEngine diag;
    auto prog = parseSource("interface { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected interface name"));
}

TEST(ParserError, MissingImportArg) {
    DiagnosticEngine diag;
    auto prog = parseSource("import", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected string literal or identifier"));
}

// ============================================================
// 语句级错误恢复
// ============================================================
TEST(ParserError, BadStmtRecoversInBlock) {
    // 函数体内错误语句后，synchronize 到下一个安全点
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { let x = ; let y = 2 }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    ASSERT_TRUE(fn->body != nullptr);
    // 至少应保留部分语句
    EXPECT_GE(fn->body->stmts.size(), (size_t)1);
}

TEST(ParserError, MissingIfBlock) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { if x }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected '{'"));
}

TEST(ParserError, MissingWhileCondition) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { while { } }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(ParserError, UnclosedBlock) {
    // 未闭合的 { 不应导致死循环或崩溃
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { let x = 1", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(ParserError, EmptyFunctionBody) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    ASSERT_TRUE(fn->body != nullptr);
    EXPECT_EQ(fn->body->stmts.size(), (size_t)0);
}

// ============================================================
// 表达式错误恢复
// ============================================================
TEST(ParserError, MissingExprOperand) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { let x = * 3 }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(ParserError, DanglingOperator) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { let x = 1 + }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(ParserError, MissingConditionalColon) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { let x = a ? b }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected ':'"));
}

// ============================================================
// 类型解析错误
// ============================================================
TEST(ParserError, MissingTypeInAnnotation) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f(x: ) { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected type"));
}

TEST(ParserError, MissingGenericClose) {
    DiagnosticEngine diag;
    auto prog = parseSource("type Stack<T = [T]", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
}

// ============================================================
// 健壮性：不崩溃
// ============================================================
TEST(ParserError, EmptySource) {
    DiagnosticEngine diag;
    auto prog = parseSource("", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_EQ(prog->decls.size(), (size_t)0);
}

TEST(ParserError, OnlyComments) {
    DiagnosticEngine diag;
    auto prog = parseSource("// nothing here\n/* block */", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_EQ(prog->decls.size(), (size_t)0);
}

TEST(ParserError, GarbageInput) {
    // 大量无意义输入不应崩溃
    DiagnosticEngine diag;
    auto prog = parseSource("??? @@@ ### ))) [[[ }}}", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(ParserError, DeepNesting) {
    // 深层嵌套不应崩溃（无栈溢出保护，但常规深度应 OK）
    std::string src = "fun f() { ";
    for (int i = 0; i < 50; ++i) src += "{ ";
    for (int i = 0; i < 50; ++i) src += "} ";
    src += "}";
    DiagnosticEngine diag;
    auto prog = parseSource(src, diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(ParserError, ErrorCountLimited) {
    // 大量错误不应无限增长（maxErrors 默认 20）
    DiagnosticEngine diag;
    std::string src;
    for (int i = 0; i < 100; ++i) src += "let = " + std::to_string(i) + "\n";
    auto prog = parseSource(src, diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_LE(diag.errorCount(), 20);
}

// ============================================================
// 位置跟踪
// ============================================================
TEST(ParserError, NodePositionSet) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { let x = 42 }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_EQ(fn->line, 1);
    EXPECT_EQ(fn->col, 1);
    auto* ld = as<LetDecl>(fn->body->stmts[0].get());
    ASSERT_TRUE(ld != nullptr);
    EXPECT_EQ(ld->line, 1);
}

TEST(ParserError, MultiLinePosition) {
    DiagnosticEngine diag;
    auto prog = parseSource("let a = 1\nlet b = 2", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* ld = as<LetDecl>(declAt(*prog, 1));
    ASSERT_TRUE(ld != nullptr);
    EXPECT_EQ(ld->line, 2);
    EXPECT_EQ(ld->col, 1);
}

// ============================================================
// 接口内意外 token（死循环回归）
// ============================================================
TEST(ParserError, InterfaceUnexpectedTokenNoHang) {
    // 回归：接口体内出现非方法名 token（如 fun）时，
    // 之前 consume 报错不前进导致死循环；现在应跳过并恢复
    DiagnosticEngine diag;
    auto prog = parseSource("interface Foo { fun bar() }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    // 应能解析出 bar 方法
    auto* id = as<InterfaceDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    bool foundBar = false;
    for (auto& m : id->methods) {
        if (m.name == "bar") { foundBar = true; break; }
    }
    EXPECT_TRUE(foundBar);
}

TEST(ParserError, InterfaceGarbageRecoversToClose) {
    // 接口体内大量垃圾 token 应恢复到 '}' 而不是死循环
    DiagnosticEngine diag;
    auto prog = parseSource("interface Foo { ??? ??? ??? }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(ParserError, InterfaceUnexpectedKeywordAfterMethod) {
    // 方法后紧跟意外关键字，应能恢复
    DiagnosticEngine diag;
    auto prog = parseSource("interface Foo { greet() -> string let x = 1 }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    auto* id = as<InterfaceDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_GE(id->methods.size(), (size_t)1);
}

// ============================================================
// bug-222（2026-12-20）：元组字面量 `(a, b)` 的明确诊断（Parser 层）
//   Aura 未提供元组字面量语法：元组只由多值返回 `return a, b` 打包产生（READMEs/03-types.md
//   §307-330）；类型位置 `(T1, T2)` 仍由 TypeParser 的 TupleTypeExpr 支持。
//   旧实现 parsePrimary 的 `(` 分支只期待 ')' ⇒ `(a, b)` 报 `expected ')' after expression
//   (got ",")` + 次生 `expected expression (got ",")`。修后：报一条
//   `tuple literals are not supported; ...` 并恢复消费到 ')'（errorCount()==1），后续语句仍解析。
// ============================================================
TEST(ParserError, TupleLiteralDiagnosticClean) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "fun main(io: Io) {\n"
        "    let t: (int, string) = (1, \"a\")\n"
        "    let u = 3\n"
        "}\n", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_EQ(diag.errorCount(), 1);
    EXPECT_TRUE(hasErrorContaining(diag,
        "tuple literals are not supported; tuples are produced only by multi-value returns (e.g. 'return a, b')"));
    EXPECT_FALSE(hasErrorContaining(diag, "expected expression (got \",\")"));
    EXPECT_FALSE(hasErrorContaining(diag, "expected ')' after expression"));
    // 恢复：后续语句 `let u = 3` 仍被解析（main 函数体内存在）
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    ASSERT_TRUE(fn->body != nullptr);
    bool foundU = false;
    for (auto& st : fn->body->stmts) {
        if (auto* ld = as<LetDecl>(st.get()); ld && ld->name == "u") { foundU = true; break; }
    }
    EXPECT_TRUE(foundU);
}

// ============================================================
// bug-222 补充：任意表达式位置的 `(a, b)` 都报同一条清晰诊断且无级联；括号分组 `(expr)`、
//   调用 `f(a, b)`、列表 `[a, b]`、类型位置 `(int, string)` 不回归。
// ============================================================
TEST(ParserError, TupleLiteralExpressionPositionsDiagnosed) {
    const char* kTupleMsg =
        "tuple literals are not supported; tuples are produced only by multi-value returns (e.g. 'return a, b')";
    const char* kCases[] = {
        // 函数实参位
        "fun f(a: int, b: int) { }\nfun g() { f((1, 2), 3) }\n",
        // 列表元素位（多元素元组同样只报一条）
        "fun g() { let xs = [(1, 2, 3)] }\n",
        // return 括号形式（元组仍只由不带括号的 `return a, b` 产生）
        "fun g() -> int { return (1, 2) }\n",
        // 三元分支位
        "fun g(flag: bool) -> int { let c = flag ? (1, 2) : 3; return c }\n",
    };
    for (const char* src : kCases) {
        DiagnosticEngine diag;
        auto prog = parseSource(src, diag);
        ASSERT_TRUE(prog != nullptr);
        EXPECT_EQ(diag.errorCount(), 1);
        EXPECT_TRUE(hasErrorContaining(diag, kTupleMsg));
        EXPECT_FALSE(hasErrorContaining(diag, "expected expression (got \",\")"));
        EXPECT_FALSE(hasErrorContaining(diag, "expected ')' after expression (got \",\")"));
    }
    // 正常对照（合法括号分组 / 调用 / 列表 / 类型位置元组）：不报错
    {
        DiagnosticEngine diag;
        auto prog = parseSource(
            "fun f(a: int, b: int) { }\n"
            "fun g(a: int, b: int) -> int {\n"
            "    let t: (int, string) = x\n"
            "    let xs = [a, b]\n"
            "    let y = (a + b) * 2\n"
            "    let z = f(a, b)\n"
            "    return y\n"
            "}\n", diag);
        ASSERT_TRUE(prog != nullptr);
        EXPECT_FALSE(diag.hasErrors());
    }
}

// ============================================================
// test_parser_decl.cpp — Parser 声明解析测试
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
// fun 函数声明
// ============================================================
TEST(ParserDecl, FunBasic) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun add(a: int, b: int) -> int { return a + b }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_EQ(fn->name, "add");
    EXPECT_EQ(fn->params.size(), (size_t)2);
    EXPECT_EQ(fn->params[0].name, "a");
    EXPECT_EQ(fn->params[1].name, "b");
    EXPECT_FALSE(fn->throws);
    ASSERT_TRUE(fn->returnType != nullptr);
    auto* rt = as<NamedType>(fn->returnType.get());
    ASSERT_TRUE(rt != nullptr);
    EXPECT_EQ(rt->name, "int");
    ASSERT_TRUE(fn->body != nullptr);
    EXPECT_EQ(fn->body->stmts.size(), (size_t)1);
}

TEST(ParserDecl, FunThrows) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun risky() throws { throw Error(\"boom\") }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_TRUE(fn->throws);
    EXPECT_TRUE(fn->returnType == nullptr);  // 无返回类型
}

TEST(ParserDecl, FunNoParams) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f() { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_EQ(fn->params.size(), (size_t)0);
}

TEST(ParserDecl, FunCppBridgeEllipsis) {
    // '...' → hasCppImpl（.aurai 声明文件用）
    DiagnosticEngine diag;
    auto prog = parseSource("fun println(s: string) ...", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_TRUE(fn->hasCppImpl);
    EXPECT_TRUE(fn->body == nullptr);
}

TEST(ParserDecl, FunDottedName) {
    // .aurai 语法：fun path.new(...)
    DiagnosticEngine diag;
    auto prog = parseSource("fun path.new(x: int) -> int { return x }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_EQ(fn->name, "path.new");
}

TEST(ParserDecl, FunDefaultParam) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun f(a: int = 42) -> int { return a }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    ASSERT_TRUE(fn->params[0].defaultExpr != nullptr);
    auto* dv = as<IntLiteral>(fn->params[0].defaultExpr.get());
    ASSERT_TRUE(dv != nullptr);
    EXPECT_EQ(dv->value, (int64_t)42);
}

// ============================================================
// let / const 声明
// ============================================================
TEST(ParserDecl, LetBasic) {
    DiagnosticEngine diag;
    auto prog = parseSource("let x = 42", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* ld = as<LetDecl>(declAt(*prog, 0));
    ASSERT_TRUE(ld != nullptr);
    EXPECT_EQ(ld->name, "x");
    EXPECT_TRUE(ld->type == nullptr);
    ASSERT_TRUE(ld->initializer != nullptr);
    EXPECT_TRUE(as<IntLiteral>(ld->initializer.get()) != nullptr);
}

TEST(ParserDecl, LetWithTypeAnnotation) {
    DiagnosticEngine diag;
    auto prog = parseSource("let x: int = 42", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* ld = as<LetDecl>(declAt(*prog, 0));
    ASSERT_TRUE(ld != nullptr);
    ASSERT_TRUE(ld->type != nullptr);
    auto* nt = as<NamedType>(ld->type.get());
    ASSERT_TRUE(nt != nullptr);
    EXPECT_EQ(nt->name, "int");
}

TEST(ParserDecl, LetDestructuring) {
    // 解构 let a, b = f()
    DiagnosticEngine diag;
    auto prog = parseSource("let a, b = f()", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* ld = as<LetDecl>(declAt(*prog, 0));
    ASSERT_TRUE(ld != nullptr);
    EXPECT_EQ(ld->names.size(), (size_t)2);
    EXPECT_EQ(ld->names[0], "a");
    EXPECT_EQ(ld->names[1], "b");
    // 解构时不允许类型注解
    EXPECT_TRUE(ld->type == nullptr);
}

TEST(ParserDecl, LetMissingInitializer) {
    DiagnosticEngine diag;
    auto prog = parseSource("let x", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected '='"));
}

TEST(ParserDecl, ConstBasic) {
    DiagnosticEngine diag;
    auto prog = parseSource("const PI = 3.14", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* cd = as<ConstDecl>(declAt(*prog, 0));
    ASSERT_TRUE(cd != nullptr);
    EXPECT_EQ(cd->name, "PI");
    ASSERT_TRUE(cd->initializer != nullptr);
    EXPECT_TRUE(as<FloatLiteral>(cd->initializer.get()) != nullptr);
}

TEST(ParserDecl, PubModifier) {
    DiagnosticEngine diag;
    auto prog = parseSource("pub fun f() { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_TRUE(fn->isPublic);
}

// ============================================================
// type 声明
// ============================================================
TEST(ParserDecl, TypeRecord) {
    DiagnosticEngine diag;
    auto prog = parseSource("type Point = { x: int, y: int }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* td = as<TypeDecl>(declAt(*prog, 0));
    ASSERT_TRUE(td != nullptr);
    EXPECT_EQ(td->name, "Point");
    EXPECT_EQ(td->typeParams.size(), (size_t)0);
    ASSERT_TRUE(td->type != nullptr);
    auto* rt = as<RecordType>(td->type.get());
    ASSERT_TRUE(rt != nullptr);
    EXPECT_EQ(rt->fields.size(), (size_t)2);
    EXPECT_EQ(rt->fields[0].name, "x");
    EXPECT_EQ(rt->fields[1].name, "y");
}

TEST(ParserDecl, TypeGeneric) {
    DiagnosticEngine diag;
    auto prog = parseSource("type Stack<T> = [T]", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* td = as<TypeDecl>(declAt(*prog, 0));
    ASSERT_TRUE(td != nullptr);
    EXPECT_EQ(td->name, "Stack");
    EXPECT_EQ(td->typeParams.size(), (size_t)1);
    EXPECT_EQ(td->typeParams[0], "T");
    ASSERT_TRUE(td->type != nullptr);
    auto* lt = as<ListType>(td->type.get());
    ASSERT_TRUE(lt != nullptr);
    ASSERT_TRUE(lt->elementType != nullptr);
    // [T] 中的 T 解析为命名类型（泛型引用用 <T> 语法，见 TypeParser）
    auto* nt = as<NamedType>(lt->elementType.get());
    ASSERT_TRUE(nt != nullptr);
    EXPECT_EQ(nt->name, "T");
}

TEST(ParserDecl, TypeGenericRefSyntax) {
    // <T> 是显式泛型引用语法
    DiagnosticEngine diag;
    auto prog = parseSource("type Wrapper<T> = { value: <T> }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* td = as<TypeDecl>(declAt(*prog, 0));
    ASSERT_TRUE(td != nullptr);
    auto* rt = as<RecordType>(td->type.get());
    ASSERT_TRUE(rt != nullptr);
    ASSERT_EQ(rt->fields.size(), (size_t)1);
    auto* gr = as<GenericTypeRef>(rt->fields[0].type.get());
    ASSERT_TRUE(gr != nullptr);
    EXPECT_EQ(gr->name, "T");
}

TEST(ParserDecl, TypeMultiGeneric) {
    DiagnosticEngine diag;
    auto prog = parseSource("type Pair<A, B> = { first: A, second: B }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* td = as<TypeDecl>(declAt(*prog, 0));
    ASSERT_TRUE(td != nullptr);
    EXPECT_EQ(td->typeParams.size(), (size_t)2);
    EXPECT_EQ(td->typeParams[0], "A");
    EXPECT_EQ(td->typeParams[1], "B");
}

TEST(ParserDecl, TypeUnion) {
    DiagnosticEngine diag;
    auto prog = parseSource("type Result = int | string", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* td = as<TypeDecl>(declAt(*prog, 0));
    ASSERT_TRUE(td != nullptr);
    auto* ut = as<UnionType>(td->type.get());
    ASSERT_TRUE(ut != nullptr);
    EXPECT_EQ(ut->types.size(), (size_t)2);
}

TEST(ParserDecl, TypeMissingEquals) {
    DiagnosticEngine diag;
    auto prog = parseSource("type Point { x: int }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expected '='"));
}

// ============================================================
// interface 声明
// ============================================================
TEST(ParserDecl, InterfaceBasic) {
    DiagnosticEngine diag;
    auto prog = parseSource("interface Greetable { greet() -> string }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* id = as<InterfaceDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->name, "Greetable");
    EXPECT_EQ(id->methods.size(), (size_t)1);
    EXPECT_EQ(id->methods[0].name, "greet");
    EXPECT_EQ(id->methods[0].bodyKind,
              InterfaceMethodSig::BodyKind::Pure);
    ASSERT_TRUE(id->methods[0].returnType != nullptr);
    auto* rt = as<NamedType>(id->methods[0].returnType.get());
    ASSERT_TRUE(rt != nullptr);
    EXPECT_EQ(rt->name, "string");
}

TEST(ParserDecl, InterfaceGeneric) {
    DiagnosticEngine diag;
    auto prog = parseSource("interface Iterator<T> { next() -> T }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* id = as<InterfaceDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->typeParams.size(), (size_t)1);
    EXPECT_EQ(id->typeParams[0], "T");
}

TEST(ParserDecl, InterfaceDefaultBody) {
    DiagnosticEngine diag;
    auto prog = parseSource("interface X { foo() { return 1 } }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* id = as<InterfaceDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->methods[0].bodyKind,
              InterfaceMethodSig::BodyKind::DefaultAura);
    ASSERT_TRUE(id->methods[0].defaultBody != nullptr);
}

TEST(ParserDecl, InterfaceCppBridge) {
    DiagnosticEngine diag;
    auto prog = parseSource("interface X { foo() ... }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* id = as<InterfaceDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->methods[0].bodyKind,
              InterfaceMethodSig::BodyKind::CppBridge);
}

TEST(ParserDecl, InterfaceThrowsMethod) {
    DiagnosticEngine diag;
    auto prog = parseSource("interface X { risky() throws -> int }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* id = as<InterfaceDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_TRUE(id->methods[0].throws);
}

// ============================================================
// import 声明
// ============================================================
TEST(ParserDecl, ImportStringPath) {
    DiagnosticEngine diag;
    auto prog = parseSource("import \"path/to/module.aura\"", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* id = as<ImportDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->path, "path/to/module.aura");
    EXPECT_FALSE(id->isBuiltin);
    EXPECT_TRUE(id->alias.empty());
}

TEST(ParserDecl, ImportBuiltin) {
    DiagnosticEngine diag;
    auto prog = parseSource("import io", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* id = as<ImportDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->path, "io");
    EXPECT_TRUE(id->isBuiltin);
}

TEST(ParserDecl, ImportWithAlias) {
    DiagnosticEngine diag;
    auto prog = parseSource("import json as j", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* id = as<ImportDecl>(declAt(*prog, 0));
    ASSERT_TRUE(id != nullptr);
    EXPECT_EQ(id->path, "json");
    EXPECT_EQ(id->alias, "j");
}

// ============================================================
// #config 指令
// ============================================================
TEST(ParserDecl, ConfigDirectiveRemoved) {
    DiagnosticEngine diag;
    auto prog = parseSource("#io.sync = true", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "config directives were removed"));
    EXPECT_TRUE(hasErrorContaining(diag, "use '#io{"));
}

// ============================================================
// 方法声明
// ============================================================
TEST(ParserDecl, MethodBasic) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun (self Point) dist() -> int { return 0 }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->receiverName, "self");
    EXPECT_EQ(md->receiverType, "Point");
    EXPECT_EQ(md->name, "dist");
    EXPECT_FALSE(md->isConstructor);
}

TEST(ParserDecl, MethodConstructor) {
    // 方法名 == 接收者类型名 → 构造函数
    DiagnosticEngine diag;
    auto prog = parseSource("fun (self Point) Point(x: int, y: int) { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->name, "Point");
    EXPECT_TRUE(md->isConstructor);
    EXPECT_EQ(md->params.size(), (size_t)2);
}

TEST(ParserDecl, MethodImplInterface) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "fun (self User impl Greetable) greet() -> string { return \"hi\" }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->implInterface, "Greetable");
    EXPECT_EQ(md->implTypeArgs.size(), (size_t)0);
}

TEST(ParserDecl, MethodImplInterfaceGeneric) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "fun (self Point impl Comparable<Point>) cmp(other: Point) -> int { return 0 }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->implInterface, "Comparable");
    EXPECT_EQ(md->implTypeArgs.size(), (size_t)1);
}

// bug-209（批 G）：别名 import 的接口名用于 impl 声明 —— `impl lib.Shape`
//   修前 impl 后只 consume 一个 Identifier ⇒ `expected ')' after receiver (got ".")`；
//   修后按类型位置同款点号链解析，规范形态 = 源码限定名 `lib.Shape`（与 Sema
//   InterfaceSemType::name / importExports 的 alias + "." + name 同构）。
TEST(ParserDecl, MethodImplInterfaceQualified) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "fun (self LSq impl lib.Shape) area() -> int { return 0 }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->implInterface, "lib.Shape");
    EXPECT_EQ(md->implTypeArgs.size(), (size_t)0);
}

TEST(ParserDecl, MethodGenericReceiver) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun (self Stack<T>) push(x: T) { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->receiverTypeArgs.size(), (size_t)1);
    EXPECT_EQ(md->receiverTypeArgs[0], "T");
}

// ============================================================
// bug-161（2026-12-12）：方法的**显式类型参数表** `fun (self Box) m<T>(...)`
//   修前：`parseMethodDecl` 从不解析方法名后的 `<T>` ⇒ `expected '(' after method name
//   (got "<")`，且 `MethodDecl` 根本没有 `typeParams` 字段（只有接收者的 `receiverTypeArgs`）。
//   语义与函数侧（feature-21 Phase 3 / L1）逐字同构。
// ============================================================
TEST(ParserDecl, MethodExplicitTypeParams) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun (self Box) m<T, U>(x: T) -> U { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->typeParams.size(), (size_t)2);
    EXPECT_EQ(md->typeParams[0], "T");
    EXPECT_EQ(md->typeParams[1], "U");
    // 接收者没有泛型 ⇒ receiverTypeArgs 必须为空（两个字段不许混用）
    EXPECT_TRUE(md->receiverTypeArgs.empty());
}

// 红线 1：接收者泛型 T 与方法泛型 U **共存**——两个独立集合，同一方法上都要能表达
TEST(ParserDecl, MethodReceiverAndOwnTypeParamsCoexist) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun (self Stack<T>) pair<U>(x: U) -> U { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->receiverTypeArgs.size(), (size_t)1);
    EXPECT_EQ(md->receiverTypeArgs[0], "T");
    EXPECT_EQ(md->typeParams.size(), (size_t)1);
    EXPECT_EQ(md->typeParams[0], "U");
}

TEST(ParserDecl, MethodThrows) {
    DiagnosticEngine diag;
    auto prog = parseSource("fun (self T) f() throws { }", diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 0));
    ASSERT_TRUE(md != nullptr);
    EXPECT_TRUE(md->throws);
}

// ============================================================
// 多声明混合
// ============================================================
TEST(ParserDecl, MultipleDecls) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "type Point = { x: int, y: int }\n"
        "fun dist(p: Point) -> int { return 0 }\n"
        "let origin = Point(0, 0)\n"
        "const SCALE = 2\n",
        diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_EQ(prog->decls.size(), (size_t)4);
    EXPECT_TRUE(as<TypeDecl>(declAt(*prog, 0)) != nullptr);
    EXPECT_TRUE(as<FunDecl>(declAt(*prog, 1)) != nullptr);
    EXPECT_TRUE(as<LetDecl>(declAt(*prog, 2)) != nullptr);
    EXPECT_TRUE(as<ConstDecl>(declAt(*prog, 3)) != nullptr);
}

// ============================================================
// bug-126：返回类型里隐式引入的类型参数（规范 §5.6 / §5.7）
// ============================================================
TEST(ParserDecl, ImplicitTParamFromReturnType) {
    // `fun make_mapper() -> Mapper<T, U> where { T impl Comparable }`（括号不声明 T/U）
    // ⇒ T/U 由返回类型隐式引入，按出现顺序进 typeParams。
    DiagnosticEngine diag;
    auto prog = parseSource(
        "type Mapper<A, B> = fun([A], fun(A) -> B) -> [B]\n"
        "fun make_mapper() -> Mapper<T, U> where { T impl Comparable } { return []; }",
        diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* fn = as<FunDecl>(declAt(*prog, 1));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_EQ(fn->typeParams.size(), (size_t)2);
    if (fn->typeParams.size() == 2) {
        EXPECT_EQ(fn->typeParams[0], "T");
        EXPECT_EQ(fn->typeParams[1], "U");
    }
    // 命中名必须与显式 <T> 同一种 AST 表示（GenericTypeRef）——Sema body 检查的
    // 第二遍只从 GenericTypeRef 收集泛型名，只填 typeParams 不够。
    auto* outer = as<NamedType>(fn->returnType.get());
    ASSERT_TRUE(outer != nullptr);
    EXPECT_EQ(outer->typeArgs.size(), (size_t)2);
    if (outer->typeArgs.size() == 2) {
        EXPECT_TRUE(as<GenericTypeRef>(outer->typeArgs[0].get()) != nullptr);
        EXPECT_TRUE(as<GenericTypeRef>(outer->typeArgs[1].get()) != nullptr);
    }
}

TEST(ParserDecl, NoImplicitTParamWithoutWhere) {
    // C2：无 where 子句 ⇒ 不引入（`-> Ponit` 的拼写错误不得被静默放行）。
    DiagnosticEngine diag;
    auto prog = parseSource("fun h() -> Mapper<T, U> { return []; }", diag);
    ASSERT_TRUE(prog != nullptr);
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_EQ(fn->typeParams.size(), (size_t)0);
    auto* outer = as<NamedType>(fn->returnType.get());
    ASSERT_TRUE(outer != nullptr);
    EXPECT_EQ(outer->typeArgs.size(), (size_t)2);
    if (outer->typeArgs.size() == 2) {
        EXPECT_TRUE(as<GenericTypeRef>(outer->typeArgs[0].get()) == nullptr);
        EXPECT_TRUE(as<GenericTypeRef>(outer->typeArgs[1].get()) == nullptr);
    }
}

TEST(ParserDecl, NoImplicitTParamForMisspelledType) {
    // C3：Ponit 既非单大写字母、也不在 where 目标里 ⇒ 不是隐式类型参数。
    DiagnosticEngine diag;
    auto prog = parseSource("fun g() -> Ponit where { T impl Comparable } { }", diag);
    ASSERT_TRUE(prog != nullptr);
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_EQ(fn->typeParams.size(), (size_t)0);
}

TEST(ParserDecl, ImplicitTParamOnWhereTarget) {
    // C3 后半：多字母名出现在 where 目标里 ⇒ 允许隐式引入。
    DiagnosticEngine diag;
    auto prog = parseSource(
        "fun k() -> Widget where { Widget impl Comparable } { }", diag);
    ASSERT_TRUE(prog != nullptr);
    auto* fn = as<FunDecl>(declAt(*prog, 0));
    ASSERT_TRUE(fn != nullptr);
    EXPECT_EQ(fn->typeParams.size(), (size_t)1);
    if (fn->typeParams.size() == 1)
        EXPECT_EQ(fn->typeParams[0], "Widget");
}

// ============================================================
// bug-198（批 16）：receiver 泛型实参**不支持嵌套**
//
// `fun (self Stack<Array<int>>) m()` 字面意思是「只给这一个特化写方法」——
// Aura 没有「单方法特化」语义（笔记 §0 语义定论）。写这种代码的人 99% 是误以为
// 「要把类型写具体」⇒ 诊断必须**引导改写 `Stack<T>`**。
//
// 修前：`consume` 失败只记诊断不中断 ⇒ 拿错位 token 一路猜 ⇒ **8 条**（1 根因 + 7 级联）。
// 修后：**1 条**可执行建议 + 吞掉整个 `<...>` 后继续正常解析（token 必前进 ⇒ 不触发
//   `parseAurai()` 的 nullptr 无恢复死循环风险）。
// ============================================================

namespace {
std::size_t errorCountOf(const DiagnosticEngine& d) {
    return static_cast<std::size_t>(d.errorCount());
}
} // namespace

// N1：嵌套实参 ⇒ **恰好 1 条**（修前 8 条）
TEST(ParserDecl, NestedReceiverTypeArgSingleDiagnostic) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "type Stack<T> = { items: [T] }\n"
        "fun (self Stack<Array<int>>) m() -> int { return 1 }\n",
        diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_EQ(errorCountOf(diag), (std::size_t)1);
    EXPECT_TRUE(hasErrorContaining(diag, "type parameter names"));
    // 文案必须给出可执行的正确写法（本条的真正价值）
    EXPECT_TRUE(hasErrorContaining(diag, "'Stack<T>'"));
}

// N2：吞掉 `<...>` 之后**后续声明仍能正常解析**（证明错误恢复停在了正确边界）
TEST(ParserDecl, NestedReceiverTypeArgKeepsParsingFollowingDecl) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "type Stack<T> = { items: [T] }\n"
        "fun (self Stack<Array<int>>) bad() -> int { return 1 }\n"
        "fun (self Stack<T>) good(x: T) -> int { return 2 }\n",
        diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_EQ(errorCountOf(diag), (std::size_t)1);      // 只有嵌套那条
    // 后面那条方法必须被解析出来（真实 AST 证据，不只是「没报错」）
    bool foundGood = false;
    for (std::size_t i = 0; i < prog->decls.size(); ++i)
        if (auto* md = as<MethodDecl>(prog->decls[i].get()); md && md->name == "good")
            foundGood = true;
    EXPECT_TRUE(foundGood);
}

// N3（反控）：形参名形态仍必须解析正确（receiverTypeArgs 逐字）
TEST(ParserDecl, ReceiverTypeArgParamNamesStillParsed) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "type Pair<A, B> = { first: A, second: B }\n"
        "fun (self Pair<A, B>) swap() -> int { return 0 }\n",
        diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 1));
    ASSERT_TRUE(md != nullptr);
    EXPECT_EQ(md->receiverTypeArgs.size(), (size_t)2);
    EXPECT_EQ(md->receiverTypeArgs[0], "A");
    EXPECT_EQ(md->receiverTypeArgs[1], "B");
}

// N4（反控）：`impl` 之后的 `<Point>` 是**接口实参，允许具体类型** ——
//     只改了 receiver 那段，这一段一个字都没动（简报 §2.4 红线）。
TEST(ParserDecl, ImplTypeArgsAllowConcreteType) {
    DiagnosticEngine diag;
    auto prog = parseSource(
        "interface Cmp<T> { cmp(other: T) -> int }\n"
        "type Point = { x: int }\n"
        "fun (self Point impl Cmp<Point>) cmp(other: Point) -> int { return 0 }\n",
        diag);
    ASSERT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    auto* md = as<MethodDecl>(declAt(*prog, 2));
    ASSERT_TRUE(md != nullptr);
    EXPECT_TRUE(md->receiverTypeArgs.empty());          // receiver 无泛型
    EXPECT_EQ(md->implInterface, "Cmp");
    EXPECT_EQ(md->implTypeArgs.size(), (size_t)1);      // 接口实参保留
}

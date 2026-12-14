// ============================================================
// test_sema_functions.cpp — Sema 函数/方法语义单元测试
//
// 覆盖：未定义函数、参数数量/类型、throws 违规、throw 位置、
//       默认参数规则、闭包类型、错误传播、递归
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

using namespace aura_test;

// ============================================================
// 函数调用
// ============================================================
TEST(SemaFunctions, UndefinedFunction) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { foo(1) }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "undefined identifier 'foo'"));
}

TEST(SemaFunctions, WrongArgCount) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun f(a: int) { } fun main(io: Io) { f(1, 2) }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "expects 1 arguments, got 2"));
}

TEST(SemaFunctions, WrongArgType) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun f(a: int) { } fun main(io: Io) { f(\"s\") }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "argument type mismatch"));
}

TEST(SemaFunctions, ValidCall) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun f(a: int) -> int { return a } fun main(io: Io) { f(1) }", diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-162（2026-12-13，外审 BUG-F）：内置 `...` 桥接方法的实参类型校验
//
// 现象：`builtins/*.aurai` 的 `fun (self Io) println(msg: string) ...` 此前只做
//   期望推断、从不比对实参类型 ⇒ `io.println(5)` 到 g++ 才报
//   `invalid conversion from 'int' to 'GcString*'`。
// 设计裁定（Lead，2026-12-13）：println 只收 string（`io.aurai:21` 实现签名 +
//   `READMEs/13-io-api.md:6` 的 `io.println(value: string)` + `READMEs/07` 用 `str(i)`）；
//   `READMEs/08` 旧示例里的 int 直传已一并订正。
// 修法：复用 isAssignable（不另写判据、不在 CodeGen 补检查）。
// ============================================================
TEST(SemaFunctions, BuiltinBridgeMethodWrongArgType) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { io.println(5) }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "argument type mismatch: expected 'string', got 'int'"));
}

TEST(SemaFunctions, BuiltinBridgeMethodValidArgs) {
    // 对照：正确实参不受影响（字面量 + str() 转换）
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { io.println(\"ok\"); io.println(str(5)) }", diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, BuiltinBridgeMethodAnyStringInnerOk) {
    // plan/reflect-any-design.md §1.2：Any→T 若 inner 非空按 inner 判
    // Any{inner=string} 传给 string 形参 ⇒ 通过
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { let a: Any = \"x\"; io.println(a) }", diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, BuiltinBridgeMethodAnyIntInnerRejected) {
    // 同一 §1.2 规则的反面：Any{inner=int} 传给 string 形参 ⇒ 报错（含 inner 显示）
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { let b: Any = 5; io.println(b) }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "argument type mismatch: expected 'string', got 'Any<int>'"));
}

TEST(SemaFunctions, BuiltinBridgeMethodOverloadAware) {
    // bug-162 的重载感知：`string.append` 有 4 个重载（GcString* / int / float / bool），
    // 而 BuiltinRegistry::findMethod 只返回注册顺序第一个 ⇒ 单候选校验会把合法的
    // `s.append(7)` 误判成 expected 'string', got 'int'（本次实测踩到）。
    // 正确语义 =「存在某个候选使其实参全部可赋值」。
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let s = \"ab\"; let r = s.append(7); io.println(r);"
        " let w = s.append(\"x\"); io.println(w); let b = s.append(true); io.println(b) }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// throws 违规（E016）
// ============================================================
TEST(SemaFunctions, CallThrowsFromNonThrowing) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun f() throws { } fun main(io: Io) { f() }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorCode(diag, Aura::DiagCode::E016_ThrowsViolation));
}

TEST(SemaFunctions, CallThrowsFromThrowing) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f() throws { } fun g() throws { f() } fun main(io: Io) throws { g() }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, ThrowInNonThrowing) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { throw \"err\" }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "'throw' used in non-throwing function"));
}

TEST(SemaFunctions, ThrowInThrowing) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun f() throws { throw \"err\" }", diag);
    // 批 B（B5，2026-12-14）：`throw` 操作数必须是 Error（ErrorSemType）——旧预期
    //   「throw "err" 无错」已被取代（CodeGen 会生成 GcString* 的 .file 读取 ⇒ 坏 C++）。
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "'throw' expects a value of type 'Error'"));
}

TEST(SemaFunctions, ThrowInsideTry) {
    // try 块内 throw 不要求函数声明 throws（此断言保持）；但 throw "err" 的类型仍须为 Error
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { try { throw \"err\" } catch (e) { io.println(\"x\") } }",
        diag);
    // 批 B（B5）：旧预期「无错」被取代（throw "err" 非 Error）
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "'throw' expects a value of type 'Error'"));
    // 仍不得报「throws 上下文」错（try 内 throw 合法）
    EXPECT_FALSE(hasErrorContaining(diag, "'throw' used in non-throwing function"));
}

// ============================================================
// 错误传播 !
// ============================================================
TEST(SemaFunctions, ErrorPropagationInThrowing) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f() throws -> int { return 1 } fun g() throws -> int { return f()! }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, ErrorPropagationInNonThrowing) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f() throws -> int { return 1 } fun g() -> int { return f()! }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "'!' used in non-throwing function"));
}

TEST(SemaFunctions, ErrorPropagationInsideTry) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f() throws -> int { return 1 }"
        " fun main(io: Io) { try { let x = f()! } catch (e) { io.println(\"x\") } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// 默认参数（C3.1）
// ============================================================
TEST(SemaFunctions, DefaultArgValid) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun f(a: int, b: int = 2) -> int { return a + b }"
        " fun main(io: Io) { f(1) }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, DefaultArgNonTrailing) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun f(a: int = 1, b: int) -> int { return a + b }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "default argument must be trailing"));
}

TEST(SemaFunctions, DefaultArgOnGeneric) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun f(a: <T> = 1) { }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "default argument not supported on generic parameter"));
}

// ============================================================
// 闭包
// ============================================================
TEST(SemaFunctions, ClosureValid) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let f: fun(int) -> int = fun(n: int) -> int { return n } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, ClosureTypeMismatch) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let f: fun(int) -> int = fun(n: string) -> int { return 1 } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "type mismatch"));
}

TEST(SemaFunctions, RecursiveClosure) {
    // 闭包可引用自身（占位符号机制）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {"
        " let fact: fun(int) -> int = fun(n: int) -> int {"
        "   if n <= 1 { return 1 } return n * fact(n - 1) } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, RecursiveFunction) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun fact(n: int) -> int { if n <= 1 { return 1 } return n * fact(n - 1) }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// 管道
// ============================================================
TEST(SemaFunctions, PipeValid) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun inc(a: int) -> int { return a + 1 }"
        " fun main(io: Io) { let x = 1 |> inc }",
        diag);
    // 批 B（B4，2026-12-14）裁定 (b)：`|>` 语义未实现 ⇒ Sema 明确拒绝。
    //   旧预期「无错」已过时（测试名沿用历史名；只改预期，不改被测输入）。
    EXPECT_TRUE(diag.hasErrors());
    bool pipeDiag = false;
    for (const auto& d : diag.diagnostics())
        if (d.message.find("'|>' is not supported") != std::string::npos) { pipeDiag = true; break; }
    EXPECT_TRUE(pipeDiag);
}

// ============================================================
// 内置函数
// ============================================================
TEST(SemaFunctions, RangeAndStr) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { for i in range(1, 5) { io.println(str(i)) } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, StringMethods) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { let s = \"hello\"; let n = s.len() }", diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-28（2026-08-30）：main 返回非 void → Sema 干净报错
//  BodyChecker 校验 main 返回类型：仅 None（无标注 / -> None）放行，
//  -> int 等报 `entry function 'main' must not declare a return type`
//  （修复前 Sema 放行 → genMainEntry run_event_loop 类型不匹配 → g++ 坏 C++）
// ============================================================
TEST(SemaFunctions, MainRetNonVoidRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) -> int { return 42 }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag,
        "entry function 'main' must not declare a return type"));
}

TEST(SemaFunctions, MainNoRetTypeAccepted) {
    // 对照组：无返回标注 main（默认 None）放行
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { io.println(\"x\") }", diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, MainExplicitNoneAccepted) {
    // 对照组：显式 -> None main 放行（NoneSemType 不拦截）
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) -> None { io.println(\"x\") }", diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-35（2026-12-09）：main **参数形态** → Sema 干净报错
//  genMainEntry（DeclFun.cpp）恒生成 `::aura_main(io)`，而 funSignature 按实际形参生成
//  aura_main 签名 ⇒ main 必须恰好一个 `io: Io` 参数（bug-28 只锁返回类型）。
//  修复前：`fun main() { }` 生成 `void aura_main() { ::aura_main(io); }` → g++ 坏 C++。
// ============================================================
TEST(SemaFunctions, MainNoParamRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main() { }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag,
        "entry function 'main' must take a single 'io: Io' parameter"));
}

TEST(SemaFunctions, MainNonIoParamRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(a: int) { }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag,
        "entry function 'main' must take a single 'io: Io' parameter"));
}

TEST(SemaFunctions, MainIoParamAccepted) {
    // 对照组（防误伤）：正常 `fun main(io: Io)` 必须无错
    Aura::DiagnosticEngine diag;
    analyzeSource("fun main(io: Io) { io.println(\"x\") }", diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-33 配套（2026-09-04 批次 13）：值上下文 None 绑定拒绝——
// checkLetDecl/checkConstDecl 无标注且推断为纯 None → 干净报错（引导 int | None
// 联合标注）。修复 #33 接口侧 None→void 后，void 值绑定坏 C++（record 直调同源，
// 不区分来源统一拒绝）。语句上下文（f();）不受影响。
// ============================================================
TEST(SemaFunctions, LetBindNoneReturnRejected) {
    // 普通函数返回 None + 无标注 let x = f() → 拒绝（review 预判 A 影响面确认）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun doNothing() -> None { let x = 1 }"
        " fun main(io: Io) { let x = doNothing() }",
        diag);
    EXPECT_TRUE(hasErrorContaining(diag,
        "cannot bind 'None' return value to a variable; use a union annotation like 'int | None'"));
}

TEST(SemaFunctions, LetBindNoneRecordMethodRejected) {
    // record 方法返回 None + 无标注 let x = r.clean() → 同拒（record 直调同源）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Room = { name: string }"
        " fun (self Room) clean() -> None { let x = 1 }"
        " fun main(io: Io) { let r: Room = { name = \"h\" }; let x = r.clean() }",
        diag);
    EXPECT_TRUE(hasErrorContaining(diag, "cannot bind 'None' return value to a variable"));
}

TEST(SemaFunctions, NoneReturnStatementContextAccepted) {
    // 对照：语句上下文调用返回 None 函数（f();）→ 放行（不误伤）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun doNothing() -> None { let x = 1 }"
        " fun main(io: Io) { doNothing(); io.println(\"x\") }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-63（2026-09-05 批次 15）：有标注 None 绑定补拒——#33 配套只覆盖无标注形态，
// 有标注（decl.type 非空）曾走标注分支放行 → CodeGen void 值赋 Optional 目标坏 C++
// （void value not ignored）。修复：StmtChecker checkLetDecl/checkConstDecl 有标注分支
// 按 initializer 语法形态区分——isNoneValueInitializer（显式 none()/None 字面量）豁免，
// None 返回调用（推断纯 NoneSemType 且非 none 值 init）干净拒绝。
// ============================================================
TEST(SemaFunctions, AnnotatedNoneReturnBindRejected) {
    // 主线：let z: int | None = r.clean()（clean 返回 None，有标注）→ 拒绝（修复前坏 C++）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Room = { name: string }"
        " fun (self Room) clean() -> None { let x = 1 }"
        " fun main(io: Io) { let r: Room = { name = \"h\" }; let z: int | None = r.clean() }",
        diag);
    EXPECT_TRUE(hasErrorContaining(diag, "cannot bind 'None' return value"));
}

TEST(SemaFunctions, AnnotatedNoneReturnConstRejected) {
    // const 同构：const z: int | None = r.clean() → 同拒
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Room = { name: string }"
        " fun (self Room) clean() -> None { let x = 1 }"
        " fun main(io: Io) { let r: Room = { name = \"h\" }; const z: int | None = r.clean() }",
        diag);
    EXPECT_TRUE(hasErrorContaining(diag, "cannot bind 'None' return value"));
}

TEST(SemaFunctions, AnnotatedUnionExplicitNoneValueAccepted) {
    // 对照：显式 none 值（none() 调用 / None 字面量）作有标注 init → isNoneValueInitializer
    // 豁免放行（u6 族 `int|None = none()` 语义保持，不得因补拒误伤）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {"
        " let a: int | None = none()"
        " const b: float | None = None"
        " let c: string | None = None }", diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaFunctions, AnnotatedUnionNoneReturningFuncAccepted) {
    // 对照：返回 int | None 联合的函数调用（推断 UnionSemType 非纯 NoneSemType）→ 不触发拒绝
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun maybe() -> int | None { return none() }"
        " fun main(io: Io) { let z: int | None = maybe() }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-66（2026-09-06 批次 15 同族延伸）：None 返回绑定同族残留——#63 拒绝只挂
// let/const 声明提交点，record 字面量字段（`{ f = r.clean() }`，f: int|None）与
// 赋值语句（`x = r.clean()`）isAssignable(NoneSemType → 含 None 目标) 放行 →
// CodeGen void 值赋联合值形态（feature-05 后为 ValueVariant）坏 C++（no match for operator=）。修复：字段
//（inferRecordExpr 匿名 + inferNamedRecordExpr 具名）与赋值（inferAssign）提交点
// 复用 #63 isNoneValueInitializer 语义——推断纯 NoneSemType 且非显式 None 值 → 拒；
// 显式 None 值（None 字面量于字段 / none() 于声明，u6 族）仍放行不误伤。
// ============================================================
TEST(SemaFunctions, RecordFieldNoneReturnRejected) {
    // 主线（匿名 record 字段 + 标注 let）：let w: Wrap = { f = r.clean() }（修复前坏 C++）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Room = { name: string }"
        " type Wrap = { f: int | None }"
        " fun (self Room) clean() -> None { let x = 1 }"
        " fun main(io: Io) { let r: Room = { name = \"h\" }; let w: Wrap = { f = r.clean() } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot bind 'None' return value to field 'f'"));
}

TEST(SemaFunctions, NamedRecordFieldNoneReturnRejected) {
    // 具名 record 字段形态：Wrap { f = r.clean() }（inferNamedRecordExpr 提交点）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Room = { name: string }"
        " type Wrap = { f: int | None }"
        " fun (self Room) clean() -> None { let x = 1 }"
        " fun main(io: Io) { let r: Room = { name = \"h\" }; let w: Wrap = Wrap { f = r.clean() } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot bind 'None' return value to field 'f'"));
}

TEST(SemaFunctions, AssignNoneReturnRejected) {
    // 赋值语句形态：x = r.clean()（x: int|None）（修复前坏 C++）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Room = { name: string }"
        " fun (self Room) clean() -> None { let x = 1 }"
        " fun main(io: Io) { let r: Room = { name = \"h\" }; let x: int | None = 1; x = r.clean() }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot bind 'None' return value in assignment"));
}

TEST(SemaFunctions, RecordFieldNoneLiteralAccepted) {
    // 对照：显式 None 值（None 字面量）于 record 字段 → isNoneValueInitializer 豁免
    // → 放行不误伤（none() 调用于 Union 字段的 CodeGen 元素注入属既有边界，不在
    // bug-66 范围；none() 于声明的放行已由 AnnotatedUnionExplicitNoneValueAccepted
    // 与 u6 族覆盖）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Wrap = { f: int | None }"
        " fun main(io: Io) { let w1: Wrap = { f = None }; let w2: Wrap = Wrap { f = None } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-195（批 13）：方法 receiver 类型的**存在性**校验。
//   修前：`fun (self NoSuchType) m()` 在 Sema 零诊断，一路生成 C++ 字面类型名，
//   g++ 才报 `'struct ...::__mv_0' has no member named 'cap_recv'` /
//   `'X' does not name a type` / `__mat_recv was not declared` —— 用户猜不到病因。
//   根因：declareDecl 的方法分支只登记裸名不解析 receiverType；buildTypeMethods 里
//   recordTypeKey() 找不到时返回 "" 然后静默 continue。
// ============================================================
TEST(SemaFunctions, MethodUnknownReceiverTypeRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun (self NoSuchType) m() -> int { return 1 }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "unknown receiver type 'NoSuchType'"));
}

// 反控：**泛型 receiver** 的基础名存在 ⇒ 不得误报。
//   判据是「剥掉类型实参后看基础名是否存在」，**不是**「整串 lookup 失败就报」
//   —— 后者会误伤 `Box<T>` 这类合法写法（存量还有 test_codegen_b3/closure 与
//   example/math_utils 的 `Pair<A, B>` 共用同一判据面）。
TEST(SemaFunctions, MethodGenericReceiverBaseResolved) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Box<T> = { v: T }"
        " fun (self Box<T>) peek() -> int { return 1 }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// 批 15（bug-196 / bug-197）：receiver 的两种**非法形态**（Sema 收紧，路线 A）
//
// 共同背景：两者在批 13 的「receiver 存在性校验」里都是**放行**的
//   （196 走内置接口兜底、197 基础名命中），但流到 CodeGen 必炸：
//   196 ⇒ `aura_rt::GcString* Stringer::describe()`（缺 `aura_rt::` 限定）
//   197 ⇒ `template<typename int>`
// 语义裁定：接口是抽象类型，默认方法体写在 `interface { ... }` 内部；
//   泛型方法应写 `Stack<T>`，给某个特化单独定义方法 Aura 无对应设计。
// ⇒ 一律拒绝 + 精确诊断（指明怎么改），且**各报一条**。
// ============================================================

// B1：用户接口作 receiver ⇒ 报（判据 SymKind::Interface）
TEST(SemaFunctions, MethodOnInterfaceReceiverRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "interface G { greet() -> string }"
        " fun (self G) describe() -> string { return \"g\" }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot define a method on interface 'G'"));
    EXPECT_TRUE(hasErrorContaining(diag, "default method"));
}

// B2：**内置**接口作 receiver ⇒ 报（判据 BuiltinRegistry::auraiInterfaces 兜底）
TEST(SemaFunctions, MethodOnBuiltinInterfaceReceiverRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun (self Stringer) describe() -> string { return \"s\" }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot define a method on interface 'Stringer'"));
}

// B3：泛型**实例化**作 receiver ⇒ 报，且诊断给出正确写法 `Stack<T>`
TEST(SemaFunctions, MethodOnGenericInstantiatedReceiverRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Stack<T> = { items: [T] }"
        " fun (self Stack<int>) peekInt() -> int { return 2 }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "method receiver must be a generic type declaration"));
    EXPECT_TRUE(hasErrorContaining(diag, "\'Stack<T>\'"));
    EXPECT_TRUE(hasErrorContaining(diag, "instantiation (\'Stack<int>\')"));
}

// B4（反控）：同一 receiver 的**形参**形态仍合法 —— 不得误伤 `Stack<T>`
TEST(SemaFunctions, MethodOnGenericParamReceiverStillOk) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Stack<T> = { items: [T] }"
        " fun (self Stack<T>) push(x: T) -> int { return 1 }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// B5（反控）：多形参 `Pair<A, B>` 仍合法（`example/math_utils.aura:5` 同形态）
TEST(SemaFunctions, MethodOnMultiParamReceiverStillOk) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Pair<A, B> = { first: A, second: B }"
        " fun (self Pair<A, B>) swap() -> Pair<B, A> { return { first = self.second, second = self.first } }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// B6（反控）：`fun (self <record> impl <内置接口>)` 仍合法
// —— receiver 是 **record**（Path/Thing），不是接口；`builtins/path.aurai:22` 同形态。
TEST(SemaFunctions, MethodOnRecordImplBuiltinInterfaceStillOk) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Thing = { v: int }"
        " fun (self Thing impl Stringer) to_string() -> string { return \"t\" }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// 批 17（bug-199）：泛型类型的方法**省略** receiver 实参
//
// `type Pair<A, B>` + `fun (self Pair) plain()` ⇒ 修前 Sema 零诊断，
// CodeGen 生成缺模板实参的 `Pair::plain()` ⇒ g++ 13+ 条。
// 与 bug-197 的严格区分（两条互不吞并、各报一条）：
//   · 实参**一个都没写** ⇒ 199（本条组）
//   · 实参非空但含非形参名 ⇒ 197（B3，已锁）
//   · receiver 是**接口** ⇒ 196 优先（B9 锁）
// ============================================================

// B7：泛型类型 + 省略实参 ⇒ 报，文案给出正确写法
TEST(SemaFunctions, MethodOnGenericReceiverOmittedArgsRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Pair<A, B> = { first: A, second: B }"
        " fun (self Pair) plain() -> int { return 4 }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "method receiver 'Pair' is generic"));
    EXPECT_TRUE(hasErrorContaining(diag, "Pair<A, B>"));
    if (diag.errorCount() != 1)
        aura_test::fail(__FILE__, __LINE__,
                        "bug-199 must report exactly 1 diagnostic, got " +
                            std::to_string(diag.errorCount()));
}

// B8（反控）：**非泛型**类型省略实参 ⇒ 不报（既有大量用例依赖）
TEST(SemaFunctions, MethodOnNonGenericReceiverOmittedArgsStillOk) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Point = { x: int }"
        " fun (self Point) dist() -> int { return self.x }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// B9（顺序锁）：receiver 是**接口**且也「省略实参」⇒ 只报 196，不被 199 抢走
TEST(SemaFunctions, InterfaceReceiverTakesPrecedenceOverOmittedArgs) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "interface Cmp<T> { cmp(other: T) -> int }"
        " fun (self Cmp) m() -> int { return 1 }"
        " fun main(io: Io) { io.println(\"ok\") }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot define a method on interface 'Cmp'"));
    EXPECT_TRUE(diag.errorCount() == 1);
    if (diag.errorCount() != 1)
        aura_test::fail(__FILE__, __LINE__,
                        "196 must win over 199, got " + std::to_string(diag.errorCount()));
}

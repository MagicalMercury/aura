// ============================================================
// test_codegen_b3.cpp — B3 批（bug-128 + bug-130 四形态）回归
// ============================================================
// 覆盖：
//   bug-130 形态 1：`return <具名函数>` 落在 `-> fun(A) -> R` 返回位 → 补包装
//   bug-130 形态 2：`return <具名函数>` 落在 `-> Callable` 返回位 → 补 erased 包装
//   bug-130 形态 3：`let c: Callable = <返回具体签名函数值的调用>` → 补 erased 包装
//   bug-130 形态 4：`let f: fun(A) -> R = <具名函数>` → 补包装
//   bug-128      ：`let f = h.make(1)`（方法返回 CallableObj）→ 静态定型根化 + invoke
//                  （含泛型接收者 `Box<T>` 的声明键归一化回退）
// 断言口径：一律锚定「生成码里有包装 IIFE / 有 ->invoke」与「无裸透传」两面，
// 避免只锁住一面导致漏判。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

using namespace aura_test;

// ------------------------------------------------------------
// bug-130 形态 1
// ------------------------------------------------------------
TEST(CodeGen, B3ReturnNamedFnIntoFunReturnWrapped) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "fun single(x: int) -> string { return \"s\" }"
        " fun ret_fun() -> fun(int) -> string { return single }"
        " fun main(io: Io) { }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    // 返回位补 CallableObj 包装（与 let 位同一 __fnval_N 生成器）
    EXPECT_CONTAINS(unit.impl, "__fnval_");
    EXPECT_CONTAINS(unit.impl, "aura_rt::CallableObj<aura_rt::GcString*, int32_t>* ret_fun()");
    // 不得再出现「函数指针 → 对象指针」的裸透传
    EXPECT_NOT_CONTAINS(unit.impl, "return single;");
}

// ------------------------------------------------------------
// bug-130 形态 2
// ------------------------------------------------------------
TEST(CodeGen, B3ReturnNamedFnIntoCallableWrapped) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "fun single(x: int) -> string { return \"s\" }"
        " fun ret_callable() -> Callable { return single }"
        " fun main(io: Io) { }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    // 返回位补 erased 包装（genErasedInitValue → kind0 make_erased）
    EXPECT_CONTAINS(unit.impl, "aura_rt::CallableErased* ret_callable()");
    EXPECT_CONTAINS(unit.impl, "aura_rt::make_erased(");
    EXPECT_CONTAINS(unit.impl, "return [&]() -> aura_rt::CallableErased* {");
    EXPECT_NOT_CONTAINS(unit.impl, "return single;");
}

// ------------------------------------------------------------
// bug-130 形态 3
// ------------------------------------------------------------
TEST(CodeGen, B3LetCallableFromCallReturningFnValue) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "fun b(s: string) -> int { return 1 }"
        " fun make_single() -> fun(int) -> string {"
        "   return fun(x: int) -> string { return \"s\" } }"
        " fun main(io: Io) { let c: Callable = make_single(); c = b; }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    // 初始化器的 inferredType 被 Sema 改写为 CallableSemType（目标 Callable 的签名）
    // ⇒ 必须按 origins 签名补 erased 包装，而不是把 CallableObj 指针直接赋给 CallableErased*
    EXPECT_CONTAINS(unit.impl, "aura_rt::CallableErased* c_raw = [&]() -> aura_rt::CallableErased* {");
    EXPECT_NOT_CONTAINS(unit.impl, "c_raw = make_single();");
    // 签名仍是 make_single 的 fun(int) -> string（不是空的/任意签名）
    EXPECT_CONTAINS(unit.impl, "aura_rt::callable_sig_id(\"(int32_t)->aura_rt::GcString*\")");
}

// ------------------------------------------------------------
// bug-130 形态 4
// ------------------------------------------------------------
TEST(CodeGen, B3AnnotatedLetFunFromNamedFn) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "fun single(x: int) -> string { return \"s\" }"
        " fun main(io: Io) throws {"
        "   let f: fun(int) -> string = single;"
        "   let r = f(2);"
        "   io.println(r); }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "__fnval_");
    EXPECT_NOT_CONTAINS(unit.impl, "= single;");
    // 调用点走 CallableObj 的 ->invoke（值调用 IIFE 接线，而不是直呼 f()）
    EXPECT_CONTAINS(unit.impl, "auto* _cb0 = (f.get());");
    EXPECT_CONTAINS(unit.impl, "_cb0->invoke(_cb0");
}

// ------------------------------------------------------------
// bug-128：方法返回的闭包不是「函数表达式」而是 CallableObj 指针
// ------------------------------------------------------------
TEST(CodeGen, B3MethodReturnedClosureInvokable) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "type Holder = { n: int }"
        " fun (self Holder) make(m: int) -> fun() -> int {"
        "   return fun() -> int { return m; }; }"
        " fun main(io: Io) throws {"
        "   let h: Holder = { n = 0 };"
        "   let f = h.make(1);"
        "   let x: int = f();"
        "   io.println(str(x)); }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    // 方法调用返回 CallableObj ⇒ let 必须静态定型（不能 auto，否则调用点直呼 f()）
    EXPECT_CONTAINS(unit.impl, "aura_rt::CallableObj<int32_t>* f_raw");
    // feature-15 S7-B5（方案 E，G2 点 #39）：帧槽薄句柄；调用点仍是 f.get()->invoke(...)
    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<aura_rt::CallableObj<int32_t>*> f(_rf_");
    EXPECT_NOT_CONTAINS(unit.impl, "aura_rt::GcRootHandle<aura_rt::CallableObj<int32_t>*> f(");
    EXPECT_CONTAINS(unit.impl, "f.get()->invoke(f.get())");
}

// ------------------------------------------------------------
// bug-128（泛型接收者）：声明侧键 = 基名，调用点 recvKey 含 '<' ⇒ 归一化回退
// ------------------------------------------------------------
TEST(CodeGen, B3GenericReceiverMethodReturnedClosureInvokable) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "type Box<T> = { v: T }"
        " fun (self Box<T>) make() -> fun() -> int {"
        "   return fun() -> int { return 1; }; }"
        " fun main(io: Io) throws {"
        "   let b: Box<int> = { v = 1 };"
        "   let f = b.make();"
        "   let x: int = f();"
        "   io.println(str(x)); }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "aura_rt::CallableObj<int32_t>* f_raw");
    EXPECT_CONTAINS(unit.impl, "f.get()->invoke(f.get())");
}

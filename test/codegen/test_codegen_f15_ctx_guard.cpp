// ============================================================
// test_codegen_f15_ctx_guard.cpp — feature-15 S1 收尾（7 + 1 条）
// ============================================================
// 覆盖：FunctionCtxGuard / FunctionBodyCtx / fillReturnCtx 接管 CodeGen 四个函数体入口后，
// 「函数体上下文」不再跨函数泄漏。断言一律锚定**产物形态**：
//   · 接口默认方法体在 `unit.header`（接口 struct 内联定义）
//   · 具名函数体 / ctor 体在 `unit.impl`
// 不锚行号、不锚元数据表。
//
// 判别力口径（「Guard 坏了这条为什么会红」）：
//   1 H1   —— Guard 未把 currentFunctionIsCoroutine_ 置 false ⇒ ctor 体生成
//             `co_await io->readln()` ⇒ 一条 NOT_CONTAINS(co_await io) 红
//   2 H2   —— Guard 未清空 futureVars_ ⇒ ctor 体生成 `auto _aw0_t = (co_await t);` ⇒ 红
//   3 H6   —— Guard 未给出正确 returnCppType/variant 表 ⇒ 接口默认方法体（header 内）
//             出现 `make_variant`（从外层 u() 的 union 泄漏）⇒ 红
//   4 H7   —— Guard 未给出正确 returnElem ⇒ header 里 `make_none<int32_t>()` 而非
//             `make_none<Point*>()` ⇒ 红
//   5 H9-b —— fillReturnCtx 的 AST UnionType 回退路径失效（接口 returnType->inferredType 为 null）
//             ⇒ 返回 `Variant<...>*` 的函数体退化成 `return 1;`（缺 make_variant）⇒ 红
//   6 H9-a —— 接口默认方法 `-> None` 的产物错误（出现 aura_rt::NoneType / any 装箱）⇒ 红
//   7 H10  —— ctor 未补 registerParamTracking ⇒ `io->file_exists(...)` ⇒ 红
//   8 H9-c —— fillReturnCtx 的 hasHeap 判据漏 isIfaceViewTypeName
//             ⇒ 视图 union 不堆封装（缺 Variant* 签名/make_variant）⇒ 红
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

using namespace aura_test;

// ------------------------------------------------------------
// 1. H1：ctor 体不得生成 co_await（currentFunctionIsCoroutine_ 泄漏）
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_CtorNoCoroAwait) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun f(io: Io) throws { io.println(\"f\") }\n"
        "type X = { v: int }\n"
        "fun (self X) X(v0: int, io: Io) throws {\n"
        "    self.v = v0\n"
        "    let s = io.readln()\n"
        "}\n"
        "fun main(io: Io) throws {\n"
        "    let x = X(1, io)\n"
        "    io.println(\"done\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 旧泄漏产物：`co_await io->readln()`（非协程 ctor 里出现 co_await = 坏 C++）
    EXPECT_NOT_CONTAINS(unit.impl, "co_await io");
    // 正确形态：ctor 体走同步 + 值类型形参用 `.`
    EXPECT_CONTAINS(unit.impl, "io.readln_sync()");
    // ctor 体内出现 `->` 同样坏（值类型形参）
    EXPECT_NOT_CONTAINS(unit.impl, "io->");
}

// ------------------------------------------------------------
// 2. H2：ctor 体不得出现 future 兑现（futureVars_ 泄漏）
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_CtorNoFutureVars) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun g(io: Io) throws -> int {\n"
        "    io.println(\"g\")\n"
        "    return 1\n"
        "}\n"
        "fun f(io: Io) throws {\n"
        "    sync { let t = g(io) }\n"
        "}\n"
        "type X = { v: int }\n"
        "fun (self X) X(v0: int, io: Io) throws {\n"
        "    self.v = v0\n"
        "    let t = 1\n"
        "    let u = t\n"
        "    self.v = self.v + u\n"
        "}\n"
        "fun main(io: Io) throws {\n"
        "    let x = X(1, io)\n"
        "    io.println(\"done\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 旧泄漏产物：`auto _aw0_t = (co_await t);`
    EXPECT_NOT_CONTAINS(unit.impl, "_aw0_t");
    // 正确形态：同名 let 不当作 future，直接赋值
    EXPECT_CONTAINS(unit.impl, "int32_t u = t;");
}

// ------------------------------------------------------------
// 3. H6：接口默认方法体的 return 不得出现 union 装箱（returnVariant* 泄漏）
//    `u()` 的 union 装箱在 impl；header 里出现 make_variant 只可能来自默认方法体泄漏
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_IfaceReturnVariant) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun u() -> int | string { return 1 }\n"
        "interface P {\n"
        "    run() -> int {\n"
        "        return 1\n"
        "    }\n"
        "}\n"
        "type X = { v: int }\n"
        "fun (self X) run() -> int { return 2 }\n"
        "fun main(io: Io) throws { io.println(\"done\") }\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 默认方法体 = 裸 return（旧泄漏：`return make_variant<int32_t, GcString*>(...)`）
    EXPECT_CONTAINS(unit.header, "return 1;");
    EXPECT_NOT_CONTAINS(unit.header, "make_variant");
}

// ------------------------------------------------------------
// 4. H7：接口默认方法 `Optional<Point>*` 的 none() 元素类型必须正确（returnElem 泄漏）
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_IfaceNoneElem) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "type Point = { x: int, y: int }\n"
        "fun o() -> Optional<int> { return none() }\n"
        "interface P {\n"
        "    pick() -> Optional<Point> {\n"
        "        return none()\n"
        "    }\n"
        "}\n"
        "type X = { v: int }\n"
        "fun (self X) pick() -> Optional<Point> { return none() }\n"
        "fun main(io: Io) throws { io.println(\"done\") }\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.header, "make_none<Point*>()");
    // 旧泄漏产物：`make_none<int32_t>()`（元素类型来自外层 o() 的 Optional<int>）
    EXPECT_NOT_CONTAINS(unit.header, "make_none<int32_t>()");
}

// ------------------------------------------------------------
// 5. H9-b：接口默认方法返回 `int|string` union ⇒ 必须生成 make_variant
//    （验 fillReturnCtx 的 AST UnionType 回退路径：接口 m.returnType->inferredType == nullptr）
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_IfaceUnionBoxing) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "interface J {\n"
        "    f() -> int | string {\n"
        "        return 1\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) { io.println(\"done\") }\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 签名必须是堆 Variant 指针
    EXPECT_CONTAINS(unit.header, "aura_rt::Variant<int32_t, aura_rt::GcString*>* f()");
    // 体内必须装箱（若 AST 回退路径失效 ⇒ 只剩 `return 1;` ⇒ Variant* 返回坏 C++）
    EXPECT_CONTAINS(unit.header, "make_variant<int32_t, aura_rt::GcString*>");
}

// ------------------------------------------------------------
// 6. H9-a：接口默认方法 `-> None` ⇒ 产物必须是 void 签名 + 裸 return;
//    （DeclGen 在 :304 已把 retType 从 aura_rt::NoneType 改成 void；本用例锁住该契约）
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_IfaceNoneTop) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "interface K {\n"
        "    f() -> None {\n"
        "        return\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) { io.println(\"done\") }\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 默认方法签名是 void（不是 aura_rt::NoneType）
    EXPECT_CONTAINS(unit.header, "void f() {");
    EXPECT_NOT_CONTAINS(unit.header, "aura_rt::NoneType");
    // None 返回不得产生 any 装箱 / none 装箱
    EXPECT_NOT_CONTAINS(unit.header, "make_variant");
    EXPECT_NOT_CONTAINS(unit.header, "make_none");
}

// ------------------------------------------------------------
// 7. H10：ctor 形参上「非 _sync 捷径」的 Io 方法调用必须用 `.`
//    （file_exists 属 kSyncIoMethods ⇒ 走 ExprMethodCall 的 `.`/`->` 判定）
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_CtorParamNonSyncIo) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "type W = { v: int }\n"
        "fun (self W) W(v0: int, io: Io) throws {\n"
        "    self.v = v0\n"
        "    let b = io.file_exists(\"h10.txt\")\n"
        "    if b { io.println(\"exists\") }\n"
        "}\n"
        "fun main(io: Io) throws {\n"
        "    let w = W(1, io)\n"
        "    io.println(\"done\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 无 registerParamTracking 时的坏形态：`io->file_exists(...)`
    EXPECT_NOT_CONTAINS(unit.impl, "io->file_exists");
    EXPECT_CONTAINS(unit.impl, "io.file_exists(");
}

// ------------------------------------------------------------
// 8. H9-c（简报 §一.3 的可选第 8 条，语法实测可用）：
//    接口默认方法返回 `Iterator<int>|None` 视图 union
//    ⇒ hasHeap 判据须认 isIfaceViewTypeName（视图含 self GC 指针 ⇒ 必须堆 Variant 封装）
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_IfaceViewUnionBoxing) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "interface M {\n"
        "    f() -> Iterator<int> | None {\n"
        "        return none()\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) { io.println(\"done\") }\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 视图 union 必须堆封装（isIfaceViewTypeName 判据失效 ⇒ 退化为值 variant ⇒ 坏 C++）
    EXPECT_CONTAINS(unit.header, "aura_rt::Variant<aura_rt::Iterator<int32_t>, aura_rt::NoneType>* f()");
    EXPECT_CONTAINS(unit.header, "make_variant<aura_rt::Iterator<int32_t>, aura_rt::NoneType>");
}

// ------------------------------------------------------------
// 9. H4：接口默认方法（协程化）体里的 `io` 形参访问
//    默认方法被 decideCoro 判成协程（体内有挂起点）⇒ 签名 aura_rt::task<int32_t>。
//    三层断言各锁一条机制：
//      · Guard 没把 ifaceCoro 写进 currentFunctionIsCoroutine_
//        ⇒ 体走同步分支 `io.readln_sync()`（签名却是 task）= 半协程坏产物
//        （对应探针 B 的「签名协程 / 体同步」双源）
//      · 接口入口缺 registerParamTracking ⇒ `co_await io->readln()`（值参数用 ->）
//    前置的 `fun f` 是必需的：它把 currentFunctionIsCoroutine_ 遗留在 true，
//    才能复现原泄漏场景（否则接口入口本来就读到 false，测不出 Guard 的作用）。
// ------------------------------------------------------------
TEST(CodeGen, CtxGuard_IfaceCoroIoAccess) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun f(io: Io) throws {\n"
        "    io.println(\"f\")\n"
        "}\n"
        "interface P {\n"
        "    run(io: Io) throws -> int {\n"
        "        let s = io.readln()\n"
        "        return 1\n"
        "    }\n"
        "}\n"
        "type X = { v: int }\n"
        "fun (self X) run(io: Io) throws -> int { return 2 }\n"
        "fun main(io: Io) throws { io.println(\"done\") }\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 协程化 ⇒ 体里必须是 co_await io.readln()（`.` 访问），不能是 ->、也不能是同步版
    EXPECT_CONTAINS(unit.header, "co_await io.readln()");
    EXPECT_NOT_CONTAINS(unit.header, "io->readln");
    EXPECT_NOT_CONTAINS(unit.header, "io.readln_sync()");
}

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

// ============================================================
// feature-15 S2（ClosureProps 读源切换 + 信号族删除）—— 5 条
// ============================================================
// 判别力口径（「cp 的某个字段坏了，这条为什么会红」）——逐条见各用例注释。
// 共同前提：`cp` 是 `genExpr` 出参填的**值**（S2-1 引入），S2-2 起 StmtLet 的
// 5 段消费全部改读 `cp`，S2-3 删掉了成员信号族（`rg lastClosure src/CodeGen` 零命中）。
// 若某条断言的产物形态与「成员信号 → cp」的等价性挂钩，则 cp 字段坏掉必然红。
// ============================================================

// ------------------------------------------------------------
// S2-1. 内含闭包的 init 不得污染外层 let 定型
//   形态：`let r1 = cb(fun(v){...}, 5)` —— 闭包字面量在**实参位置**生成。
//   判别力：原信号族记录的是「最近一次闭包生成」，若 cp 被这个内含闭包污染
//     （isGcU/gcUBase 透到外层），r1 会被定型成 `__GcUClosure_N*` ⇒ 两条断言
//     （int32_t 定型 / 无 __GcUClosure_）同时红。这正是 feature-12 批次 2 的
//     真实事故形态（`__GcUClosure_1* r1_raw = ...(返回 int)` = 坏 C++）。
//   实测产物：`int32_t r1 = [&]() -> auto {`
// ------------------------------------------------------------
TEST(CodeGen, S2_NestedClosureInInitDoesNotPollute) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun cb(f: fun(int) -> int, x: int) -> int { return f(x) }\n"
        "fun main(io: Io) {\n"
        "    let r1 = cb(fun(v: int) -> int { return v + 1 }, 5)\n"
        "    io.println(\"done\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 实际返回 int ⇒ 必须定型 int32_t（不是闭包实例指针）
    EXPECT_CONTAINS(unit.impl, "int32_t r1 = ");
    // 内含闭包的 F 产物不得泄漏到 r1 的定型里
    EXPECT_NOT_CONTAINS(unit.impl, "__GcUClosure_");
}

// ------------------------------------------------------------
// S2-2. 协程闭包赋给 let：根化类型必须取 cp.cppBase（task 签名基类）
//   形态：`let make: fun(int) -> string = fun(n) { io.println(...) }`
//     —— 体内有 io 语句 ⇒ closureIsCoro ⇒ 基类包 `CallableObj<task<GcString*>, int32_t>`。
//   判别力：若 cp.cppBaseIsCoro / cp.cppBase 没传对，`StmtLet` 的 C6 分支退化为
//     `mapSemType(fst)`（内层签名 `CallableObj<GcString*, int32_t>*`）⇒ 与 IIFE 实际
//     返回类型 `CallableObj<task<GcString*>, int32_t>*` 不匹配 ⇒ 坏 C++；断言的
//     `GcRootHandle<CallableObj<task<...>, int32_t>*> make(` 即变红。
//   实测产物：`aura_rt::CallableObj<aura_rt::task<aura_rt::GcString*>, int32_t>* make_raw = ...`
// ------------------------------------------------------------
TEST(CodeGen, S2_CoroClosureLetRooted) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun main(io: Io) throws {\n"
        "    let msg = \"y\"\n"
        "    let make: fun(int) -> string = fun(n: int) -> string {\n"
        "        io.println(\"b\")\n"
        "        return msg\n"
        "    }\n"
        "    sync { let t = make(1); io.println(t) }\n"
        "    io.println(\"PASSED\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 根化句柄类型 = task 签名基类（cp.cppBase 单源）
    // feature-15 S7-B5（方案 E，G2 点 #39）：声明形态为帧槽薄句柄（`.get()` 用法不变）
    EXPECT_CONTAINS(unit.impl,
                    "aura_rt::FrameSlot<aura_rt::CallableObj<aura_rt::task<aura_rt::GcString*>, int32_t>*> make(_rf_");
    // 内层签名句柄不应出现（cp.cppBase 缺失时的退化形态）
    EXPECT_NOT_CONTAINS(unit.impl,
                        "aura_rt::FrameSlot<aura_rt::CallableObj<aura_rt::GcString*, int32_t>*> make(");
    // 判别力：旧形态（GcRootHandle 声明）在新轨不得出现
    EXPECT_NOT_CONTAINS(unit.impl,
                        "aura_rt::GcRootHandle<aura_rt::CallableObj<aura_rt::task<aura_rt::GcString*>, int32_t>*> make(");
}

// ------------------------------------------------------------
// S2-3. F 域泛型闭包赋给**带类型标注**的 let：定型必须取 cp.gcUBase
//   形态：`let h: fun(fun(<T>) -> <T>) -> int = fun(g: fun(<T>) -> <T>) -> int {...}`
//     判据链（实测确定，见 S2-4 报告 §3）：
//       · 该闭包签名含「未绑定泛型的可调用形参」⇒ `isFClosureDomain` 命中 ⇒
//         `genGcUClosure` ⇒ cp.isGcU=true、cp.gcUBase="__GcUClosure_0"；
//       · **必须带类型标注**：无标注时会先命中 `gcULetVarNames_`（Sema 判据）的
//         decltype 第 6 路（产物 `auto h_raw` + `GcRootHandle<decltype(h_raw)>`），
//         走不到 cp.gcUBase；带标注则 `!decl.type` 守卫使第 6 路失效，唯一可用的
//         定型源就是 cp.gcUBase。
//   判别力：若 cp.isGcU / cp.gcUBase 没传到 ⇒ 该 let 不会被定型为 F 实例，
//     产物退化成 `auto h_raw`（decltype）或内层签名 ⇒ 两条断言红。
//   实测产物：`__GcUClosure_0* h_raw = [&]() -> __GcUClosure_0* {`
//             `aura_rt::GcRootHandle<__GcUClosure_0*> h(h_raw, ...)`
// ------------------------------------------------------------
TEST(CodeGen, S2_GcUClosureLetTyped) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun main(io: Io) {\n"
        "    let h: fun(fun(<T>) -> <T>) -> int = fun(g: fun(<T>) -> <T>) -> int { return 1 }\n"
        "    io.println(\"done\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    std::string all = unit.header + "\n" + unit.impl;
    // F 实例化类型来自 cp.gcUBase（`__GcUClosure_N*` 直接定型，不是 decltype 推导）
    EXPECT_CONTAINS(all, "__GcUClosure_0* h_raw = ");
    // feature-15 S7-B5（方案 E，G2 点 #38/#39）：帧槽薄句柄
    EXPECT_CONTAINS(all, "aura_rt::FrameSlot<__GcUClosure_0*> h(_rf_");
    EXPECT_NOT_CONTAINS(all, "aura_rt::GcRootHandle<__GcUClosure_0*> h(");
    // 退化形态（cp.gcUBase 缺失 ⇒ 走 auto/decltype 路）不得出现
    EXPECT_NOT_CONTAINS(all, "auto h_raw");
}

// ------------------------------------------------------------
// S2-4. const 闭包（genConstStmt 路径）：协程形态同样取 cp.cppBase
//   形态：**无标注** `const make = fun(n) { io.println(...) }` —— 单测 `cp.cppBase`
//     在 `genConstStmt` 的 `!decl.type` 推导块内被消费（该块只对无标注形态生效）。
//     带标注形态的同口径验证见 S2-6（bug-132 补偿 + bug-133 needAwait 登记）。
//   判别力：若 cp.cppBaseIsCoro / cp.cppBase 没接上（genConstStmt 未传 &cp 或字段坏）
//     ⇒ 落 `mapSemType(fst)` 内层签名 `CallableObj<GcString*, int32_t>*` ⇒ 断言红。
//   实测产物：`const aura_rt::CallableObj<aura_rt::task<aura_rt::GcString*>, int32_t>* make_raw = ...`
// ------------------------------------------------------------
TEST(CodeGen, S2_ConstClosureForm) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun main(io: Io) throws {\n"
        "    let msg = \"y\"\n"
        "    const make = fun(n: int) -> string {\n"
        "        io.println(\"b\")\n"
        "        return msg\n"
        "    }\n"
        "    sync { let t = make(1); io.println(t) }\n"
        "    io.println(\"PASSED\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // const 绑定同样按 task 签名基类定型（const 前缀 + cp.cppBase）
    EXPECT_CONTAINS(unit.impl,
                    "const aura_rt::CallableObj<aura_rt::task<aura_rt::GcString*>, int32_t>* make_raw = ");
    // 内层签名（cp.cppBase 缺失时的退化形态）不得出现
    EXPECT_NOT_CONTAINS(unit.impl,
                        "const aura_rt::CallableObj<aura_rt::GcString*, int32_t>* make_raw");
}

// ------------------------------------------------------------
// S2-5. 具名函数引用赋给 let（initIsCallableObjFnCall 路径）
//   形态：`let g = inc`（inc 是普通具名函数）—— `genFnRefCallableObjValue` 产
//     CallableObj 包装 IIFE，initIsNewClosure + initIsCallableObjFnCall 命中。
//   判别力：这是 R14「行为收窄」的验证点——非协程具名函数引用必须走
//     `mapSemType`（具体签名 `CallableObj<int32_t, int32_t>*`），**不得**被误判成
//     F 实例或协程基类。若 cp 的默认值不对（isGcU/cppBaseIsCoro 被内含生成污染成
//     true），定型会跑偏成 `__GcUClosure_N*` / `CallableObj<task<...>>*` ⇒ 两条
//     反向断言红。
//   实测产物：`aura_rt::CallableObj<int32_t, int32_t>* g_raw = [&]() -> aura_rt::CallableObj<int32_t, int32_t>* {`
// ------------------------------------------------------------
TEST(CodeGen, S2_FnRefCallableObjLetTyped) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun inc(n: int) -> int { return n + 1 }\n"
        "fun main(io: Io) {\n"
        "    let g = inc\n"
        "    io.println(\"done\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // 具体签名静态定型（mapSemType）
    EXPECT_CONTAINS(unit.impl, "aura_rt::CallableObj<int32_t, int32_t>* g_raw = ");
    // 不得跑偏成 F 实例 / 协程基类（cp 字段被污染时的形态）
    EXPECT_NOT_CONTAINS(unit.impl, "__GcUClosure_");
    EXPECT_NOT_CONTAINS(unit.impl, "aura_rt::CallableObj<aura_rt::task<");
}

// ------------------------------------------------------------
// S2-6 / bug-132 + bug-133 回归：**带类型标注**的 const 协程闭包
//   形态：`const make: fun(int) -> string = fun(n) { io.println(...) }`
//   两个修复点（均为既有缺陷，S2-4 期间实测发现）：
//     · bug-132：`genConstStmt` 缺「标注形态用 cp.cppBase 定型」补偿 ⇒ 声明类型
//       为内层签名 `CallableObj<GcString*, int32_t>*`，而 IIFE 返回
//       `CallableObj<task<GcString*>, int32_t>*` ⇒ cannot convert。
//       修法：在 `!decl.type` 块收尾后加与 genLetStmt 同款的 cp.cppBase 补偿。
//     · bug-133：`closureTaskVars_` 只在 `genLetStmt` 登记 ⇒ const 协程闭包的
//       **调用点**缺 co_await，生成 `GcString* t_raw = ...->invoke(...)`
//       （invoke 实返 task<R>）⇒ cannot convert。
//       修法：`genConstStmt` 在 genExpr 之后登记 `cp.isCoroTask`。
//   判别力：
//     · 删掉 bug-132 补偿（或 cp.cppBaseIsCoro 没传）⇒ 声明退化内层签名 ⇒ 第 1/2 条红
//     · 删掉 bug-133 登记（或 cp.isCoroTask 没传）⇒ 调用点无 task 包装 ⇒ 第 3/4 条红
//   实测产物（修复后）：
//     `const aura_rt::CallableObj<aura_rt::task<aura_rt::GcString*>, int32_t>* make_raw = ...`
//     `aura_rt::task<aura_rt::GcString*> t = [&](auto&&... _as) -> auto { ...invoke... }(1);`
//   该产物另经 `g++ -std=gnu++20 -fsyntax-only` 验证 rc=0（无 cannot convert）。
// ------------------------------------------------------------
TEST(CodeGen, S2_AnnotatedConstCoroClosure) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun main(io: Io) throws {\n"
        "    let msg = \"y\"\n"
        "    const make: fun(int) -> string = fun(n: int) -> string {\n"
        "        io.println(\"b\")\n"
        "        return msg\n"
        "    }\n"
        "    sync { let t = make(1); io.println(t) }\n"
        "    io.println(\"PASSED\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    // bug-132：声明类型必须是 task 签名基类（cp.cppBase 补偿生效）
    EXPECT_CONTAINS(unit.impl,
                    "const aura_rt::CallableObj<aura_rt::task<aura_rt::GcString*>, int32_t>* make_raw = ");
    // 内层签名（补偿缺失时的退化形态）不得出现
    EXPECT_NOT_CONTAINS(unit.impl,
                        "const aura_rt::CallableObj<aura_rt::GcString*, int32_t>* make_raw");
    // bug-133：调用点必须拿到 task<R>（needAwait 登记生效）
    EXPECT_CONTAINS(unit.impl, "aura_rt::task<aura_rt::GcString*> t = ");
    // 裸值定型（登记缺失时的退化形态）不得出现
    EXPECT_NOT_CONTAINS(unit.impl, "aura_rt::GcString* t_raw = ");
}

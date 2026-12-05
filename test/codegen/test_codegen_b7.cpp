// ============================================================
// test/codegen/test_codegen_b7.cpp — B7 批（bug-100 + bug-104）回归
// ============================================================
// bug-100：`str(<协程调用>)` 这类实参位置，ExprBinary 的字符串链脱糖会**无条件**
//   调 collectStringChain（对每个叶子 genExpr），链长 <3 时产物被丢弃 ⇒ 同一协程
//   调用生成两份 co_await 物化（第二份死值）⇒ 副作用重复执行。
//   修复：先纯结构量链长，>=3 才收集。单测断言 impl 里 `return bump(` 只出现一次。
// bug-104：`sync thread { spawn {...} }` 的 body 是普通 lambda（禁止 co_await），
//   体内 `let r = worker(io,i)`（worker 是协程）⇒ 生成 `int32_t r = task<int>` 坏码。
//   修复：非协程上下文的协程调用包 `run_to_completion_value`（就地驱动取值）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace aura_test;

namespace {
size_t countSubstr(const std::string& hay, const std::string& needle) {
    size_t n = 0, pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) {
        ++n;
        pos += needle.size();
    }
    return n;
}
} // namespace

// ------------------------------------------------------------
// bug-100 ①：实参位置的无 io 计数协程只生成一次调用
//   修复前：impl 里两处 `return bump(`（第二份是死值）
// ------------------------------------------------------------
TEST(CodeGenB7, ArgPositionPureComputeCoroEvaluatedOnce) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun bump(arr: [int]) -> int {\n"
        "    arr[0] = arr[0] + 1\n"
        "    sync { let unused: int = 0 }\n"
        "    return arr[0]\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let a: [int] = [0]\n"
        "    io.println(\"v=\" + str(bump(a)))\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());

    // 函数定义体是 `return arr[0]`，别名/声明不含 `return bump(` ⇒ 计数即调用次数
    EXPECT_EQ(countSubstr(unit.impl, "return bump("), static_cast<size_t>(1));
    // 协程调用被 co_await 物化（保留既有语义）
    EXPECT_CONTAINS(unit.impl, "co_await");
}

// ------------------------------------------------------------
// bug-100 ②（对照）：链长 ≥3 的字符串拼接仍脱糖为 concat_multi
//   （锁住「先量链长」的修复没有关掉正常脱糖路径）
// ------------------------------------------------------------
TEST(CodeGenB7, StringChainStillDesugarsToConcatMulti) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun main(io: Io) {\n"
        "    let x: int = 1\n"
        "    let y: int = 2\n"
        "    io.println(\"a=\" + str(x) + \",b=\" + str(y))\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "concat_multi");
}

// ------------------------------------------------------------
// bug-104 ①：线程版 spawn body 内 let 绑定协程调用 ⇒ run_to_completion_value
//   修复前：`int32_t r = [&]() -> auto { ... return worker(...); }();`（task<int> → int 坏码）
// ------------------------------------------------------------
TEST(CodeGenB7, ThreadSpawnBodyCoroLetUsesRunToCompletionValue) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun worker(io: Io, id: int) -> int {\n"
        "    io.println(\"  worker \" + str(id))\n"
        "    return id\n"
        "}\n"
        "fun main(io: Io) throws {\n"
        "    sync thread(max = 2) {\n"
        "        for i in range(2) {\n"
        "            spawn (io: Io, i: int) {\n"
        "                let r = worker(io, i)\n"
        "                io.println(\"  r=\" + str(r))\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    io.println(\"tb ok\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.impl, "run_to_completion_value");
    // 坏形态不得残留：直接拿 task 初始化 int
    EXPECT_NOT_CONTAINS(unit.impl, "int32_t r = [&]() -> auto");
}

// ------------------------------------------------------------
// bug-104 ②（对照）：线程版 spawn body 内**裸调用**协程（不绑定）同样被驱动
//   （原来裸调用生成 task 后被 submit 擦除 ⇒ 协程静默不执行，属 bug-73 同族）
// ------------------------------------------------------------
TEST(CodeGenB7, ThreadSpawnBodyBareCoroCallIsDriven) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun worker(io: Io, id: int) -> int {\n"
        "    io.println(\"  bare \" + str(id))\n"
        "    return id\n"
        "}\n"
        "fun main(io: Io) throws {\n"
        "    sync thread(max = 1) {\n"
        "        spawn (io: Io) { worker(io, 3) }\n"
        "    }\n"
        "    io.println(\"tb2 ok\")\n"
        "}\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "run_to_completion_value");
}

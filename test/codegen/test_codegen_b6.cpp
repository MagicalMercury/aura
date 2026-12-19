// ============================================================
// test/codegen/test_codegen_b6.cpp — B6 批（bug-36 + bug-84）回归
// ============================================================
// bug-36：io 同步配置下，main 若含 channel send/receive 或调协程函数/方法，
//         CoroDecide 不豁免 ioSync ⇒ main 仍判协程 ⇒ `aura_main` 返回
//         `task<void>`；而 genMainEntry 的 ioSync 分支按「返回 void」假设直接
//         调用 ⇒ task 析构、懒启动协程体静默不执行。
//         B6 修法 b：入口只看 mainIsCoro（不论 ioSync），协程一律 run_event_loop。
//         feature-24 批 5：io 同步改由函数级 `#Io{ sync = true }` 元数据驱动
//         （`CodeGenConfig::ioSync` 旋钮已删除；用例走 compileSourceWithMeta 元数据管线）。
// bug-84：接口默认方法分支（DeclGen.cpp）从不设置 ioInScope_ ⇒ 形参明明有 io，
//         体内 spawn 仍报 "requires an 'io' variable"。B6 补齐并在作用域内复位。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

using namespace aura_test;

// ------------------------------------------------------------
// bug-36 ①：ioSync + main 判协程 ⇒ 入口必须驱动 task
//   修复前：footer 只有 `::aura_main(io);` ⇒ task 被丢弃、协程体静默不执行
// ------------------------------------------------------------
TEST(CodeGenB6, IoSyncCoroMainTaskIsDriven) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "import io\n"   // feature-24 批 7（D4）：builtin:io 的 `#type Io` 仅直接 import io 可见
        "#Io{ sync = true }\n"
        "fun main(io: Io) {\n"
        "    let ch: channel<int> = channel(4)\n"
        "    ch.send(42)\n"
        "}\n";
    // feature-24 批 5：`#Io{ sync = true }` 函数级元数据（需元数据管线 helper）
    const auto unit = compileSourceWithMeta(src, diag, "main");
    ASSERT_FALSE(diag.hasErrors());

    // channel send 不豁免 ioSync（CoroAnalysis 按函数 fact）⇒ main 仍判协程
    EXPECT_CONTAINS(unit.header, "task<void> aura_main");
    // ★ 承重点：协程 main 必须被驱动（修复前 = 直接调用丢弃）
    EXPECT_CONTAINS(unit.footer, "auto t = ::aura_main(io);");
    EXPECT_CONTAINS(unit.footer, "run_event_loop");
}

// ------------------------------------------------------------
// bug-36 ②（对照组）：ioSync + 纯 io 方法 ⇒ main 非协程，仍直接调用（不误伤）
// ------------------------------------------------------------
TEST(CodeGenB6, IoSyncPlainMainStaysDirectCall) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "import io\n"   // feature-24 批 7（D4）
        "#Io{ sync = true }\n"
        "fun main(io: Io) {\n"
        "    io.println(\"x\")\n"
        "}\n";
    // feature-24 批 5：函数级 `#Io{ sync = true }` ⇒ 该函数内 io.* 走 _sync、不判协程
    const auto unit = compileSourceWithMeta(src, diag, "main");
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.header, "void aura_main");
    EXPECT_CONTAINS(unit.footer, "::aura_main(io);");
    EXPECT_NOT_CONTAINS(unit.footer, "run_event_loop");
}

// ------------------------------------------------------------
// bug-36 ③（基线）：非 ioSync 的协程 main 驱动行为不变
// ------------------------------------------------------------
TEST(CodeGenB6, NonIoSyncCoroMainStaysDriven) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "fun main(io: Io) {\n"
        "    let ch: channel<int> = channel(4)\n"
        "    ch.send(42)\n"
        "}\n";
    const auto unit = compileSource(src, diag, "main");
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.header, "task<void> aura_main");
    EXPECT_CONTAINS(unit.footer, "run_event_loop");
}

// ------------------------------------------------------------
// bug-84 ①：接口默认方法体有形参 io + spawn ⇒ 可编译（修复前报 ioInScope_ 缺失）
// ------------------------------------------------------------
TEST(CodeGenB6, IfaceDefaultMethodSpawnSeesIoParam) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "interface Named {\n"
        "    name() -> string\n"
        "    work(io: Io) -> int {\n"
        "        sync thread {\n"
        "            spawn (io: Io) { io.println(\"spawn-in-default\") }\n"
        "        }\n"
        "        return 7\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) { io.println(\"ok\") }\n";
    const auto unit = compileSource(src, diag);
    ASSERT_FALSE(diag.hasErrors());        // 修复前：spawn requires an 'io' variable

    // 默认方法含 spawn 挂起点 ⇒ 协程化（与 §8 sync 侧同源判据）
    EXPECT_CONTAINS(unit.header, "task<int32_t> work(");
    // spawn 在 `sync thread` 内生成线程池提交 + 同步 io（ioInScope_ 生效的产物证据：
    // 修复前此处根本没有产物 —— 编译在 spawn 处直接报 ioInScope_ 缺失）
    EXPECT_CONTAINS(unit.header, "_stx.submit");
    EXPECT_CONTAINS(unit.header, "println_sync");
}

// ------------------------------------------------------------
// bug-84 ②（负例）：接口默认方法**没有** io 形参却引用 io ⇒ 仍须干净诊断
//   （防修复过宽：ioInScope_ 只能由形参置位）
// ------------------------------------------------------------
TEST(CodeGenB6, IfaceDefaultMethodSpawnWithoutIoStillDiagnosed) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "interface Named {\n"
        "    name() -> string\n"
        "    work() -> int {\n"
        "        sync thread {\n"
        "            spawn () { io.println(\"x\") }\n"
        "        }\n"
        "        return 1\n"
        "    }\n"
        "}\n"
        "fun main(io: Io) { io.println(\"ok\") }\n";
    (void)compileSource(src, diag);
    EXPECT_TRUE(diag.hasErrors());         // 无 io 形参 ⇒ 必须报「requires an 'io' variable」
}

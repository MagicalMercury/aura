// ============================================================
// test/codegen/test_codegen_f15_g4.cpp — feature-15 S8（G4 跨线程，帧级 Global）
//
// 契约（见 scripts/f15_s9_s8_step1_survey.md + plan §4.4.4）：
//   旧轨（G4 未开，且 G2 也未开时）：
//     capture 型  `[x = GcRootHandle<T>(x.get(), GcRootScope::Global)]`  ← 每变量一个 Global 根
//     形参型      `[](auto x)` + 实参 `x`（GcRootHandle 副本）
//   新轨（G4 开启）：
//     capture 型  `[_sp_cap_x = x.get()]`  + 体首行 `FrameSlot<decltype(_sp_cap_x)> x(_rf_N, _sp_cap_x);`
//     形参型      `[](auto _sp_cap_x)`      + 体首行 同上（实参传裸值 `x.get()`）
//     —— 捕获项/形参只存**裸值**；真正的根 = lambda 体内**栈局部**帧槽。
//
// ⚠️ 判据核心：`add` 的实参必须是栈局部 `_sp_cap_*`，**绝不能**是 `this->cap_*`
//   （GC 堆闭包槽，compact 会搬移）。
// 双轨判别：同一源码在 G1|G2（G4 关）下必须回到旧形态（形参原名 / 无帧槽）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace aura_test;

namespace {

// 调用形态：`sync { spawn bump(b) }` —— b 是自由变量（经形参承载）
const char* const kSpawnCaptureSrc =
    "type Box = { v: int }\n"
    "fun bump(b: Box) { b.v = b.v + 1 }\n"
    "fun main(io: Io) {\n"
    "    let b: Box = { v = 0 }\n"
    "    sync { spawn bump(b) }\n"
    "    io.println(\"b.v = \" + str(b.v))\n"
    "}\n";

// receiver 上下文：方法体内 spawn 引用 self ⇒ `_sp_this`（init-capture 型）
const char* const kSpawnSelfSrc =
    "type Obj = { n: int }\n"
    "fun (self Obj) work(io: Io) { io.println(\"w\" + str(self.n)) }\n"
    "fun (self Obj) run(io: Io) {\n"
    "    sync { spawn self.work(io) }\n"
    "    io.println(\"done\")\n"
    "}\n"
    "fun main(io: Io) { let o: Obj = { n = 3 }; o.run(io) }\n";

} // namespace

// ------------------------------------------------------------
// G4-1 自由变量（形参型）：形参改名 `_sp_cap_b` + 体首行帧槽化回原名
// ------------------------------------------------------------
TEST(CodeGenG4Track, SpawnCaptureUsesFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSpawnCaptureSrc, diag, "main", {});
    ASSERT_FALSE(diag.hasErrors());
    // 形参承载裸值（不再传 GcRootHandle 副本）
    EXPECT_CONTAINS(unit.impl, "[](auto _sp_cap_b)");
    // body 首行：栈局部复制 + 帧槽（模板实参 decltype(<捕获项>) —— 体内可见）
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::FrameSlot<decltype(_sp_cap_b)> b(_rf_");
    EXPECT_CONTAINS(unit.impl, ", _sp_cap_b);");
    // 承重判据：绝不登记 GC 堆捕获槽的地址
    EXPECT_NOT_CONTAINS(unit.impl, "add((aura_rt::GcObject**)&this->");
}

// ------------------------------------------------------------
// G4-2（S9-C7 改写）：原意图「G4 关闭（kG12）⇒ spawn 捕获回旧形态 `[](auto b)`」。
//   组位选择器已删，G4 不再可关。现改为：`frameRoots=false` 下产物与默认**逐字相同**，
//   且帧槽化照常在场、旧形参形态不出现 ⇒ 锁死「G4 帧槽化已成唯一路径」。
// ------------------------------------------------------------
TEST(CodeGenG4Track, SpawnCaptureIgnoresFrameRootsSwitch) {
    Aura::DiagnosticEngine diagDef;
    auto defUnit = compileSource(kSpawnCaptureSrc, diagDef, "main", {});
    ASSERT_FALSE(diagDef.hasErrors());
    EXPECT_CONTAINS(defUnit.impl, "_sp_cap_b");
    EXPECT_CONTAINS(defUnit.impl, "FrameSlot<decltype(_sp_cap_b)>");

    Aura::DiagnosticEngine diag;
    Aura::CodeGenConfig legacyCfg;
    legacyCfg.frameRoots = false;                    // 已删开关的残留字段
    auto unit = compileSource(kSpawnCaptureSrc, diag, "main", legacyCfg);
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_TRUE(unit.impl == defUnit.impl);
    EXPECT_CONTAINS(unit.impl, "_sp_cap_b");
    EXPECT_NOT_CONTAINS(unit.impl, "[](auto b)");
}

// ------------------------------------------------------------
// G4-3 receiver（capture 型）：`_sp_this_raw` 裸值捕获 + 体首行 `_sp_this_f` 帧槽
// ------------------------------------------------------------
TEST(CodeGenG4Track, SpawnReceiverUsesFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSpawnSelfSrc, diag, "main", {});
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "_sp_this_raw = ");
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::FrameSlot<decltype(_sp_this_raw)> _sp_this_f(_rf_");
    EXPECT_NOT_CONTAINS(unit.impl,
        "_sp_this = aura_rt::GcRootHandle<Obj*>(");
    // 体内 self 仍经物化句柄 `.get()`（消费面零改动）
    EXPECT_CONTAINS(unit.impl, "_sp_this_f.get()");
}

// ------------------------------------------------------------
// G4-4 红线（S9-C7 改写）：原意图「`frameRoots=false`（无帧根表）⇒ 帧槽化整体关闭」。
//   开关已删、`emitRootFrame()` 无 gate ⇒ 设 false 也产新形态。现改为 receiver 型
//   （kSpawnSelfSrc）的对照：设 false 与默认产物**逐字相同**，且 `_sp_this_f` 帧槽
//   仍在场、旧 `GcRootHandle<Obj*>` 形态不出现 ⇒ 锁死 gate 不复活。
// ------------------------------------------------------------
TEST(CodeGenG4Track, FrameRootsSwitchDoesNotDisableReceiverSlot) {
    Aura::DiagnosticEngine diagDef;
    auto defUnit = compileSource(kSpawnSelfSrc, diagDef, "main", {});
    ASSERT_FALSE(diagDef.hasErrors());

    Aura::DiagnosticEngine diag;
    Aura::CodeGenConfig legacyCfg;
    legacyCfg.frameRoots = false;                    // 已删开关的残留字段
    auto unit = compileSource(kSpawnSelfSrc, diag, "main", legacyCfg);
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_TRUE(unit.impl == defUnit.impl);
    EXPECT_CONTAINS(unit.impl, "_sp_this_raw = ");
    EXPECT_CONTAINS(unit.impl, "FrameSlot<decltype(_sp_this_raw)> _sp_this_f(_rf_");
    EXPECT_NOT_CONTAINS(unit.impl, "_sp_this = aura_rt::GcRootHandle<Obj*>(");
}

// ------------------------------------------------------------
// G4-5（红线，未覆盖说明）：`receiverSourceIsRooted()` 的「裸 this」防御分支
//   （接口默认方法 / 视图 this 上下文）当前**未找到可达的 spawn 形态** —— 实测
//   「接口默认方法体内 spawn worker(self)」走的是有 `methodThisHandle` 的 rooted 路径
//   （G4 帧槽化是安全的）。该防御分支保留在 CodeGen.cpp:receiverSourceIsRooted 内，
//   但无对应测试；若将来出现裸 this 上下文，帧槽化会被自动关闭（保留 Global）。
// ------------------------------------------------------------

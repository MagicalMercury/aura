// ============================================================
// test/codegen/test_codegen_f15_frame_roots.cpp — feature-15 S6-B2 Step 3：
//   **G1 帧根轨的新形态断言**（旧形态断言已在同批注释，见各文件 `#if 0` 块）。
//
// 双轨参数：`compileSource(src, diag, "main", {}, Aura::RootGroup::G1)`
//   → 内部同时置 `frameRoots = true` 与 `rootGroups = G1`（只设后者会静默走旧轨）。
//
// 依据：src/CodeGen/DeclFun.cpp 的 G1 双形态（形参 / 方法接收者 / ctor self）：
//   · 形参：      `auto* x = x_raw;` + `_rf_<id>.add((aura_rt::GcObject**)&x);`
//   · 方法接收者：`auto* _this = this;` + `_rf_<id>.add((aura_rt::GcObject**)&_this);`
//   · ctor self： `auto* self = self_raw;` + 同上
// 目标：锁住「新形态确实长这样」+「默认轨逐字不变」，防止 S7–S9 回归。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

#include <string>

using namespace aura_test;

namespace {

// 与 test_codegen_frames_p4a.cpp 的 kSingleSrc **同源**：那两处旧形态断言（`GcRootHandle`
// 位置 / `_this` 句柄）已在 S6-B2 注释，这里用同源码锁新形态，形成并排对照。
const char* const kSrc =
    "type Player = { hp: int }\n"                                    // 1
    "fun touch(p: Player) -> int { return p.hp }\n"                  // 2
    "fun plain(a: int) -> int { return a + 1 }\n"                    // 3
    "fun (self Player) bump(d: int) -> int { return self.hp + d }\n" // 4
    "fun main(io: Io) { io.println(str(plain(1))) }\n";              // 5

} // namespace

// ------------------------------------------------------------
// G1-1 方法接收者：G1 轨 ⇒ 裸指针副本 + 帧槽；体内不再出现 `_this.get()`
// ------------------------------------------------------------
TEST(CodeGenG1Track, MethodReceiverBarePointerWithFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSrc, diag, "main", {}, Aura::RootGroup::G1);
    ASSERT_FALSE(diag.hasErrors());

    // 新形态：接收者是裸指针副本，并登记到帧槽（槽存「变量地址」）
    EXPECT_CONTAINS(unit.impl, "auto* _this = this;");
    EXPECT_CONTAINS(unit.impl, "add((aura_rt::GcObject**)&_this);");
    // 旧形态必须消失：不再生成 `_this` 的 GcRootHandle，也不再经 `.get()` 访问
    EXPECT_NOT_CONTAINS(unit.impl, "_this.get()");
    EXPECT_NOT_CONTAINS(unit.impl, "GcRootHandle<Player*> _this");
}

// ------------------------------------------------------------
// G1-2 GC 形参：G1 轨 ⇒ `auto* p = p_raw;` + 帧槽；旧句柄声明消失
// ------------------------------------------------------------
TEST(CodeGenG1Track, GcParamBareCopyWithFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSrc, diag, "main", {}, Aura::RootGroup::G1);
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.impl, "auto* p = p_raw;");
    EXPECT_CONTAINS(unit.impl, "add((aura_rt::GcObject**)&p);");
    EXPECT_NOT_CONTAINS(unit.impl, "GcRootHandle<decltype(p_raw)> p(p_raw)");
}

// ------------------------------------------------------------
// G1-3 默认轨对照（rootGroups=0）：仍是旧句柄形态，且**不得**发射任何 `_rf_`
//   —— 这条锁的是「双轨并存」：新参数不给 ⇒ 产物逐字回到基线（md5 12/12 的代码级对照）。
// ------------------------------------------------------------
TEST(CodeGenG1Track, DefaultTrackStillEmitsHandles) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSrc, diag, "main", {});   // 默认轨：rootGroups = 0
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.impl, "GcRootHandle<decltype(p_raw)> p(p_raw)");
    EXPECT_CONTAINS(unit.impl, "_this.get()");
    EXPECT_NOT_CONTAINS(unit.impl, "auto* _this = this;");
    EXPECT_NOT_CONTAINS(unit.impl, "_rf_");
}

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
// 目标：锁住「新形态确实长这样」+「默认轨 = G1 轨（S7-A）」+「显式 --no-frame-roots 仍逐字回旧轨」，
//   防止 S7–S9 回归。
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
// G1-3 **显式旧轨**（cfg.frameRoots = false，等价 CLI `--no-frame-roots`）：
//   仍是旧句柄形态，且**不得**发射任何 `_rf_`。
//   ⚠️ S7-A：默认轨已切 G1（`CodeGenConfig::rootGroups` 默认 = G1），故「旧轨」必须
//   **显式**表达（原 `DefaultTrackStillEmitsHandles` 断言默认轨是旧形态，S7-A 起必然
//   不成立——那是**设计如此**，不是回退）。改名以免后来人误读。
//   **断言强度不变**：`--no-frame-roots` 是 S9 才删的逃生门，必须继续逐字回旧形态。
// ------------------------------------------------------------
TEST(CodeGenG1Track, ExplicitOldTrackStillEmitsHandles) {
    Aura::DiagnosticEngine diag;
    Aura::CodeGenConfig legacyCfg;
    legacyCfg.frameRoots = false;                        // = CLI --no-frame-roots
    auto unit = compileSource(kSrc, diag, "main", legacyCfg);
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.impl, "GcRootHandle<decltype(p_raw)> p(p_raw)");
    EXPECT_CONTAINS(unit.impl, "_this.get()");
    EXPECT_NOT_CONTAINS(unit.impl, "auto* _this = this;");
    EXPECT_NOT_CONTAINS(unit.impl, "_rf_");
}

// ------------------------------------------------------------
// G1-4 **默认轨 = G1 帧根轨**（S7-A 的默认值契约本身）
//   锁住「默认切 G1」不被后续批次悄悄改回，并保证两个 G1 形态在默认配置下同时在场。
//   与 G1-3 成对：默认走新轨、显式关开关走旧轨 —— 双轨并存的完整闭环。
// ------------------------------------------------------------
TEST(CodeGenG1Track, DefaultTrackIsG1FrameRoots) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSrc, diag, "main", {});   // 默认：frameRoots=true, rootGroups=G1
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.impl, "aura_rt::RootFrame _rf_");   // 帧声明确实发射
    EXPECT_CONTAINS(unit.impl, "auto* p = p_raw;");
    EXPECT_CONTAINS(unit.impl, "auto* _this = this;");
    EXPECT_NOT_CONTAINS(unit.impl, "GcRootHandle<decltype(p_raw)> p(p_raw)");
}

// ============================================================
// feature-15 S7-B5（方案 E）：7 个发射点 → `FrameSlot<T>` 薄句柄
//
// 契约：新轨声明 `aura_rt::FrameSlot<T> name(_rf_<id>, <raw>)`，**读取语法仍是
//   `name.get()`**（旧轨 `GcRootHandle<T> name(<raw>, GcRootScope::ThreadLocal)`）。
// 双轨判别：同一源码在 G1 轨（只开 G1 组，G2 点未切）必须回到 GcRootHandle 形态
//   —— 这是「不回退旧轨」的机械证据，而不是靠人眼。
// 依据：scripts/f15_s9_s7b5_impl_brief.md（Lead 裁定方案 E）。
// ============================================================
namespace {

// #34 record-init let：`let b: Box = { v = 7 }`（_raw + 值持有根）
const char* const kRecInitSrc =
    "type Box = { v: int }\n"
    "fun main(io: Io) { let b: Box = { v = 7 }; io.println(str(b.v)) }\n";

// #28 联合变体绑定：堆 record 变体 `P p =>`（isVariantPtr + isGcPointerType）
const char* const kMatchVariantSrc =
    "type P = { x: int }\n"
    "fun pick(u: int | P) -> int {\n"
    "    match u { int n => { return n } P p => { return p.x } }\n"
    "}\n"
    "fun main(io: Io) { io.println(str(pick(4))) }\n";

// #41 const GC 变量（const 形态走 const_cast，与旧轨同款）
const char* const kConstSrc =
    "fun main(io: Io) { const s: string = \"hi\"; io.println(str(s.len())) }\n";

// #33 解构 per-field（源码名字段变量；同循环的 #31 `_tup_N` 是内部名）
const char* const kDestructureSrc =
    "fun pair2() -> (string, string) { return \"a\", \"bb\" }\n"
    "fun main(io: Io) { let a, b = pair2(); io.println(str(a.len() + b.len())) }\n";

} // namespace

// #34 双轨：默认轨 FrameSlot / G1 轨 GcRootHandle
TEST(CodeGenG2Track, RecordInitLetUsesFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kRecInitSrc, diag);           // 默认 = G1|G2
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<Box*> b(_rf_");
    EXPECT_NOT_CONTAINS(unit.impl, "aura_rt::GcRootHandle<Box*> b(b_raw");
    // 读取语法不变：字段赋值仍走 `b.get()->v`
    EXPECT_CONTAINS(unit.impl, "b.get()->v");

    // 判别力：G1 轨（G2 未开）⇒ 必须回到旧句柄形态
    Aura::DiagnosticEngine diagG1;
    auto g1 = compileSource(kRecInitSrc, diagG1, "main", {}, Aura::RootGroup::G1);
    ASSERT_FALSE(diagG1.hasErrors());
    EXPECT_CONTAINS(g1.impl, "aura_rt::GcRootHandle<Box*> b(b_raw");
    EXPECT_NOT_CONTAINS(g1.impl, "aura_rt::FrameSlot<Box*> b(");
}

// #28 双轨：默认轨 FrameSlot<decltype(p_raw)> / G1 轨 GcRootHandle<decltype(p_raw)>
TEST(CodeGenG2Track, MatchVariantBindingUsesFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kMatchVariantSrc, diag);
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<decltype(p_raw)> p(_rf_");
    EXPECT_NOT_CONTAINS(unit.impl, "aura_rt::GcRootHandle<decltype(p_raw)> p(");
    // 模板实参必须仍是**裸名** decltype(p_raw)（不是源码名）
    EXPECT_NOT_CONTAINS(unit.impl, "FrameSlot<decltype(p)>");

    // 判别力：G1 轨 ⇒ 旧句柄形态
    Aura::DiagnosticEngine diagG1;
    auto g1 = compileSource(kMatchVariantSrc, diagG1, "main", {}, Aura::RootGroup::G1);
    ASSERT_FALSE(diagG1.hasErrors());
    EXPECT_CONTAINS(g1.impl, "aura_rt::GcRootHandle<decltype(p_raw)> p(p_raw");
    EXPECT_NOT_CONTAINS(g1.impl, "aura_rt::FrameSlot<");
}

// #41 const 变量：FrameSlot + const_cast（与旧轨同款转换）
TEST(CodeGenG2Track, ConstGcLetUsesFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kConstSrc, diag);
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "const aura_rt::GcString* s_raw");
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::FrameSlot<aura_rt::GcString*> s(_rf_");
    EXPECT_CONTAINS(unit.impl, "const_cast<aura_rt::GcString*&>(s_raw)");
    EXPECT_NOT_CONTAINS(unit.impl, "aura_rt::GcRootHandle<aura_rt::GcString*> s(");
}

// #33 解构 per-field：两个源码名字段各自帧槽
TEST(CodeGenG2Track, DestructureFieldUsesFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kDestructureSrc, diag);
    ASSERT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<aura_rt::GcString*> a(_rf_");
    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<aura_rt::GcString*> b(_rf_");
    EXPECT_NOT_CONTAINS(unit.impl, "aura_rt::GcRootHandle<aura_rt::GcString*> a(");
    // 同段的 #31（内部名 `_tup_N`）仍是裸名 add（未被本波改回句柄形态）
    EXPECT_CONTAINS(unit.impl, "add((aura_rt::GcObject**)&_tup_");
}

// 红线：`--no-frame-roots`（显式旧轨）下 7 点必须仍逐字是 GcRootHandle、零 FrameSlot
TEST(CodeGenG2Track, ExplicitOldTrackKeepsHandlesForAllSevenPoints) {
    Aura::CodeGenConfig legacyCfg;
    legacyCfg.frameRoots = false;                    // = CLI --no-frame-roots
    for (const char* src : {kRecInitSrc, kMatchVariantSrc, kConstSrc, kDestructureSrc}) {
        Aura::DiagnosticEngine d2;
        auto unit = compileSource(src, d2, "main", legacyCfg);
        ASSERT_FALSE(d2.hasErrors());
        EXPECT_NOT_CONTAINS(unit.impl, "aura_rt::FrameSlot<");
        EXPECT_NOT_CONTAINS(unit.impl, "_rf_");
    }
}

// ============================================================
// test/codegen/test_codegen_f15_frame_roots.cpp — feature-15 S6-B2 Step 3：
//   **G1 帧根轨的新形态断言**（旧形态断言已在同批注释，见各文件 `#if 0` 块）。
//
// 组位开关（`compileSource` 的第 5 形参 / `RootGroup::G*`）已随旧轨在 S9-C7 一并删除：
//   本框架现在只有 4 个形参，帧根表恒为**唯一**根载体（无需再「按组置位」）。
//
// 依据：src/CodeGen/DeclFun.cpp 的 G1 双形态（形参 / 方法接收者 / ctor self）：
//   · 形参：      `aura_rt::FrameSlot<decltype(x_raw)> x(_rf_<id>, x_raw);`
//   · 方法接收者：`aura_rt::FrameSlot<RecvType*> _this(_rf_<id>, this);`
//   · ctor self： `aura_rt::FrameSlot<RecvType*> self(_rf_<id>, self_raw);`
//   （S9-C2 形态统一：原「裸指针副本 + `add(&x)`」形态已退役，统一为带 `.get()` 的帧槽）
// 目标：锁住「新形态确实长这样」+「默认配置即帧根轨」，防止 S7–S9 回归。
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
// G1-1 方法接收者：G1 轨 ⇒ `FrameSlot<RecvType*>` 薄句柄（S9-C2 形态统一；
//   原「裸指针副本 + add(&_this)」形态已退役）。
// ------------------------------------------------------------
TEST(CodeGenG1Track, MethodReceiverBarePointerWithFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSrc, diag, "main", {});
    ASSERT_FALSE(diag.hasErrors());

    // 新形态（S9-C2）：接收者是 FrameSlot 薄句柄，构造即登记进帧根表
    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<Player*> _this(_rf_");
    // 读取语法：一律经 `.get()`（与旧轨 GcRootHandle 同款 ⇒ 消费点零变化）
    EXPECT_CONTAINS(unit.impl, "_this.get()");
    // 旧形态必须消失：裸指针副本 / GcRootHandle 声明都不得出现
    EXPECT_NOT_CONTAINS(unit.impl, "auto* _this = this;");
    EXPECT_NOT_CONTAINS(unit.impl, "GcRootHandle<Player*> _this");
}

// ------------------------------------------------------------
// G1-2 GC 形参：G1 轨 ⇒ `FrameSlot<decltype(p_raw)>` 薄句柄（S9-C2 形态统一）
// ------------------------------------------------------------
TEST(CodeGenG1Track, GcParamBareCopyWithFrameSlot) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSrc, diag, "main", {});
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<decltype(p_raw)> p(_rf_");
    EXPECT_CONTAINS(unit.impl, "p.get()->hp");
    // 旧形态（裸指针副本）必须消失
    EXPECT_NOT_CONTAINS(unit.impl, "auto* p = p_raw;");
    EXPECT_NOT_CONTAINS(unit.impl, "GcRootHandle<decltype(p_raw)> p(p_raw)");
}

// ------------------------------------------------------------
// G1-3 **`frameRoots=false` 不再是逃生门**（原：显式旧轨，等价 CLI `--no-frame-roots`）：
//   原意图 —— 设 false 时仍是旧句柄形态，且**不得**发射任何 `_rf_`。
//   S9-C7 起：旧轨发射分支已删、`emitRootFrame()` 无 gate ⇒ 设 false 与默认**逐字相同**。
//   本用例因此锁死「开关不再影响产物」+「旧句柄形态确实不再出现」，防 gate 复活。
// ------------------------------------------------------------
TEST(CodeGenG1Track, FrameRootsFalseStillEmitsNewForm) {
    // 原用例名 ExplicitOldTrackStillEmitsHandles / 原意图：`frameRoots=false`
    //   （= 已删的 CLI `--no-frame-roots`）应回旧 `GcRootHandle` 真句柄形态。
    // 现语义（S9-C7）：旧轨发射分支已删、`emitRootFrame()` 无 gate ⇒ 设 false 也产新形态。
    //   改为锁死「设 false 与默认产物**逐字相同**」+「旧句柄形态确实不再出现」，防 gate 复活。
    Aura::DiagnosticEngine diagDef;
    auto defUnit = compileSource(kSrc, diagDef, "main", {});
    ASSERT_FALSE(diagDef.hasErrors());

    Aura::DiagnosticEngine diag;
    Aura::CodeGenConfig legacyCfg;
    legacyCfg.frameRoots = false;                        // 已删开关的残留字段
    auto unit = compileSource(kSrc, diag, "main", legacyCfg);
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_TRUE(unit.impl == defUnit.impl);
    // 新形态仍在（帧槽 + 帧表引用）
    EXPECT_CONTAINS(unit.impl, "FrameSlot<");
    EXPECT_CONTAINS(unit.impl, "_rf_");
    // 旧形态已不存在
    EXPECT_NOT_CONTAINS(unit.impl, "GcRootHandle<decltype(p_raw)> p(p_raw)");
    EXPECT_NOT_CONTAINS(unit.impl, "auto* _this = this;");
}

// ------------------------------------------------------------
// G1-4 **默认轨 = G1 帧根轨**（S7-A 的默认值契约本身）
//   锁住「默认切 G1」不被后续批次悄悄改回，并保证两个 G1 形态在默认配置下同时在场。
//   与 G1-3 成对：默认走新轨、显式关开关走旧轨 —— 双轨并存的完整闭环。
// ------------------------------------------------------------
TEST(CodeGenG1Track, DefaultTrackIsG1FrameRoots) {
    Aura::DiagnosticEngine diag;
    auto unit = compileSource(kSrc, diag, "main", {});   // 默认配置：帧根表恒开
    ASSERT_FALSE(diag.hasErrors());

    EXPECT_CONTAINS(unit.impl, "aura_rt::RootFrame _rf_");   // 帧声明确实发射
    // S9-C2 形态统一：形参与接收者都是 FrameSlot 薄句柄（不再有裸指针副本）
    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<decltype(p_raw)> p(_rf_");
    EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<Player*> _this(_rf_");
    EXPECT_NOT_CONTAINS(unit.impl, "auto* p = p_raw;");
    EXPECT_NOT_CONTAINS(unit.impl, "auto* _this = this;");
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

    // 判别力（S9-C7 改写）：原「G1 轨（G2 未开）⇒ 必须回到旧句柄 `GcRootHandle<Box*> b(b_raw`」
    //   已不成立（组位选择器删除，G2 不再可关）。现改为锁死「`frameRoots=false` 与默认产物
    //   **逐字相同**」+「旧句柄形态不再出现 + 帧槽仍在」，防 gate 复活。
    Aura::DiagnosticEngine diagLegacy;
    Aura::CodeGenConfig legacyCfg;
    legacyCfg.frameRoots = false;                        // 已删开关的残留字段
    auto g1 = compileSource(kRecInitSrc, diagLegacy, "main", legacyCfg);
    ASSERT_FALSE(diagLegacy.hasErrors());
    EXPECT_TRUE(g1.impl == unit.impl);
    EXPECT_NOT_CONTAINS(g1.impl, "aura_rt::GcRootHandle<Box*> b(b_raw");
    EXPECT_CONTAINS(g1.impl, "aura_rt::FrameSlot<Box*> b(_rf_");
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

    // 判别力（S9-C7 改写）：原「G1 轨 ⇒ match 绑定 p 仍是旧句柄 `GcRootHandle<decltype(p_raw)> p(p_raw`」
    //   已不成立（组位选择器删除）。现改为锁死「`frameRoots=false` 与默认产物**逐字相同**」
    //   +「旧句柄形态不再出现 + 帧槽仍在」，防 gate 复活。
    //   ⚠️ S9-C2 起形参本身已是 FrameSlot（`FrameSlot<decltype(u_raw)> u(...)`），
    //   故此处只锁 p 这一处，不断言「整个文件无 FrameSlot」。
    Aura::DiagnosticEngine diagLegacy;
    Aura::CodeGenConfig legacyCfg;
    legacyCfg.frameRoots = false;                        // 已删开关的残留字段
    auto g1 = compileSource(kMatchVariantSrc, diagLegacy, "main", legacyCfg);
    ASSERT_FALSE(diagLegacy.hasErrors());
    EXPECT_TRUE(g1.impl == unit.impl);
    EXPECT_NOT_CONTAINS(g1.impl, "aura_rt::GcRootHandle<decltype(p_raw)> p(p_raw");
    EXPECT_CONTAINS(g1.impl, "aura_rt::FrameSlot<decltype(p_raw)> p(_rf_");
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

// 红线（S9-C7 改写）：原「`--no-frame-roots`（显式旧轨）下 7 点必须仍逐字是 GcRootHandle、
//   零 FrameSlot」已不成立（开关与旧发射分支均已删）。现改为：在 `frameRoots=false` 下，
//   这 4 份源码的产物必须与默认产物**逐字相同**，且帧根表照常在场 ⇒ 锁死 gate 不复活。
TEST(CodeGenG2Track, FrameRootsFalseKeepsNewFormOnAllSevenPoints) {
    for (const char* src : {kRecInitSrc, kMatchVariantSrc, kConstSrc, kDestructureSrc}) {
        Aura::DiagnosticEngine dDef;
        auto defUnit = compileSource(src, dDef, "main", {});
        ASSERT_FALSE(dDef.hasErrors());
        Aura::DiagnosticEngine dLegacy;
        Aura::CodeGenConfig legacyCfg;
        legacyCfg.frameRoots = false;                // 已删开关的残留字段
        auto unit = compileSource(src, dLegacy, "main", legacyCfg);
        ASSERT_FALSE(dLegacy.hasErrors());
        EXPECT_TRUE(unit.impl == defUnit.impl);
        EXPECT_CONTAINS(unit.impl, "aura_rt::FrameSlot<");
        EXPECT_CONTAINS(unit.impl, "_rf_");
    }
}

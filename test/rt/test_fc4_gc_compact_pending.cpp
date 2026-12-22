// ============================================================
// test/rt/test_fc4_gc_compact_pending.cpp — FC4-1c 缺口 A 回归测试（承重）
//
// 缺陷（证明报告 scripts/fc4_guard_proof.md §2.4 实测）：
//   safepoint 将 compactPending_ exchange(false) 消费后，若同一 safepoint 走
//   needFullGc（例：guard 释放后中页碎片 shouldCompactMedium() 为真），默认并发的
//   startConcurrentGc 只选单一 kind（Mixed 只压中页 / Minor 只压小页 / SweepLarge
//   只扫大页）→ 被消费的小页/中页 pending 丢失。R2-heavy：guard 释放后首次分配消费
//   pending 却 pages=1679（小页碎片 99%），需额外 gc_force() 才降到 12 页。
//
// 修复（runtime/gc/safepoint.cpp + gc.h）：
//   hadDeferredCompact 且 guard==0 的 needFullGc 路径强制 Major（startConcurrentGc
//   的 forceMajorForPendingCompact 参数），让 sweepPhaseAll 覆盖小页 compact/reclaim +
//   中页 compact + 大页 sweep 全部范围。guard>0 时重新置 pending。
//
// 判据（修复前必须转红）：
//   guard 持有期间制造「大量小页死对象 + 中页碎片（shouldCompactMedium 为真）」并
//   触发 major（延迟 compact，pending=true）；guard 释放后第一次分配（无需额外
//   gc_force）即应把新增小页压回基线附近。修复前该次分配走 Mixed 只压中页，
//   新增小页全部滞留（pageCount ≈ 基线+~470）→ 断言失败。
//
// ⚠️ 只取必要头（与 test_gc_bug110.cpp 同口径，避免 aura_rt.h 的 TLS 双定义链接问题）。
// ============================================================
#include "gc/gc.h"              // GcHeap / GcCompactSuspendGuard / GcRootHandle / gc_force_major
#include "builtin/string.h"     // GcString / make_string
#include "framework/test_framework.h"

#include <string>
#include <vector>

namespace {

// 小字符串（~60B 内容 → GcString 分配体 ~90B 左右，落小页 TLAB）
constexpr int kSmallCount = 20000;
constexpr int kSmallKeepEvery = 2000;   // 每 2000 条保留 1 条（共 10 条活根）
// 大字符串（~7KB → 2KB<size≤16KB → 中页 bump），12 条占 2 个 64KB 中页
constexpr int kMediumCount = 12;
constexpr int kBigLen = 7000;

} // namespace

TEST(Fc4GcCompactPending, DeferredCompactCoveredByFirstAllocAfterGuardRelease) {
    using namespace aura_rt;
    auto& gc = GcHeap::instance();

    // 基线先整体收敛，消除之前用例遗留的未压缩页对本用例页数差值的干扰
    gc_force_major();
    const size_t basePages = gc.getStats().pageCount;

    {
        GcRootHandle<GcString*> medKeep{nullptr, GcRootScope::Global};
        std::vector<GcRootHandle<GcString*>> smallKeep;
        smallKeep.reserve(16);

        {
            GcCompactSuspendGuard guard;   // 期间 compact 一律延迟（pending 置位）

            // ① 中页对象：12 条 7KB 字符串（2 个 64KB 中页），只保留第 1 条
            {
                const std::string big(static_cast<size_t>(kBigLen), 'm');
                medKeep.set(make_string(big));
                for (int i = 1; i < kMediumCount; ++i) {
                    auto* dead = make_string(big);
                    (void)dead;
                }
            }

            // ② 小页对象：2 万条小字符串，每 2000 条保留 1 条作活根，其余全死
            {
                const std::string small(60, 's');
                for (int i = 0; i < kSmallCount; ++i) {
                    auto* s = make_string(small);
                    if ((i % kSmallKeepEvery) == 0)
                        smallKeep.emplace_back(s, GcRootScope::Global);
                }
            }

            // ③ guard 内强制 major：mark-sweep 正常（死对象被清），但 compact/reclaim
            //    被延迟 → compactPending_=true；中页/小页保持碎片化状态。
            gc_force_major();
        }   // guard 释放：compactPending_ 仍为 true，等待分配入口补执行

        const auto before = gc.getStats();
        ASSERT_TRUE(before.pageCount > basePages + 100);   // 2 万小字符串确实堆出大量小页

        // ★ 承重点：guard 释放后的**第一次分配**（不额外 gc_force）必须覆盖小页压缩
        GcString* probe = make_string("fc4_1c_probe_after_guard_release");
        GcRootHandle<GcString*> probeH{probe, GcRootScope::Global};
        const auto after = gc.getStats();

        // 修复前：该次分配走 Mixed（kind=1）→ 只压中页，小页全部滞留（≈ basePages+470）
        // 修复后：强制 Major（kind=2）→ sweepPhaseAll 按阈值压小页/回收空页 → 回到基线附近
        EXPECT_TRUE(after.pageCount <= basePages + 16);
        // 中页碎片（1 活 / 2 页 = ~94% > 60%）也在本次被 compact → 至多 1 个中页
        EXPECT_TRUE(after.mediumPages <= 1);

        // 存活对象跨 compact 后仍有效（根句柄随搬运更新）
        ASSERT_TRUE(!smallKeep.empty());
        EXPECT_EQ(static_cast<int>(smallKeep[0].get()->length), 60);
        ASSERT_TRUE(probeH.get() != nullptr);
        EXPECT_EQ(static_cast<int>(probeH.get()->length), 32);
    }

    // 用例收尾：释放活根并收敛，避免影响后续用例
    gc_force_major();
}

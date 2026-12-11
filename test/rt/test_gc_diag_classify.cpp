// ============================================================
// test/rt/test_gc_diag_classify.cpp
//
// 方案 C（AURA_GC_DIAG）两阶段采样的判定函数 classifyDiag 单测。
//
// 为什么不用多线程 harness 测：
//   SUSPECT(cycling) 在 bug-47 修复后几乎无法自然复现——
//   早退条件 `!gcPending_ && !gc_in_progress_` 在 GC 期间恒假，
//   Marking 期的线程又会先命中 :79 的 return。
//   判定逻辑是纯函数，直接构造快照即可覆盖全部分支。
// ============================================================
#include "gc/gc.h"
#include "framework/test_framework.h"

#include <cstdint>

namespace {

aura_rt::DiagSnap mk(uint64_t tid, uint64_t seq, bool parked, uint64_t ticks) {
    aura_rt::DiagSnap s;
    s.tid = tid; s.seq = seq; s.parked = parked; s.ticks = ticks;
    return s;
}

constexpr uint64_t kSelf = 999;

} // namespace

// --- 分支 7：同 seq、ticks 未变、未停靠、非 initiator → Stuck ---
TEST(GcDiagClassify, StuckWhenNoProgress) {
    auto a = mk(100, 1, false, 42);
    auto b = mk(100, 1, false, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Stuck));
}

// --- 分支 8：同 seq、ticks 增长、未停靠、非 initiator → Cycling ---
TEST(GcDiagClassify, CyclingWhenProgress) {
    auto a = mk(100, 1, false, 42);
    auto b = mk(100, 1, false, 43);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Cycling));
}

// --- 分支 5：任一次采样已停靠 → Ok（停靠线程不是 stuck/cycling）---
TEST(GcDiagClassify, ParkedIsNotSuspect) {
    auto a = mk(100, 1, true, 42);
    auto b = mk(100, 1, false, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Ok));

    auto c = mk(100, 1, false, 42);
    auto d = mk(100, 1, true, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&c, &d, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Ok));
}

// --- 分支 6：initiator 自己不打标签 → Ok ---
TEST(GcDiagClassify, SelfTidExcluded) {
    auto a = mk(kSelf, 1, false, 42);
    auto b = mk(kSelf, 1, false, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Ok));
}

// --- 分支 4：seq 不同 → Restarted（TID 复用，与 ticks 大小无关）---
//     关键回归：新线程跑得比旧线程多（b.ticks > a.ticks）也必须判 Restarted，
//     不能因为 delta>0 就判 Cycling。
TEST(GcDiagClassify, TidReusedIsRestarted) {
    auto a = mk(100, 1, false, 5);
    auto b = mk(100, 2, false, 5000);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Restarted));
}

// --- 分支 2 / 3：只在 a / 只在 b ---
TEST(GcDiagClassify, ExitedAndNew) {
    auto a = mk(100, 1, false, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, nullptr, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Exited));

    auto b = mk(100, 2, false, 0);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(nullptr, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::New));
}

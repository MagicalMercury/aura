// test/rt/test_gc_frame_slot.cpp
// feature-15 S7-B5（方案 E）：FrameSlot（帧槽薄句柄）单测。suite = GcFrameSlot
//   （--filter=GcFrameSlot）
//
// 语义承重点：FrameSlot 是 GcRootHandle 在**读侧**的 drop-in —— 生成代码里 `.get()`
// 一个字符都不改，根注册从「每变量一个线程局部根节点」降为「所在 RootFrame 的一个槽」。
// 因此本文件的判据全部围绕「槽 = 根」：
//   ① 构造后槽数 +1、槽地址 == &get()；
//   ② GC compact 搬移后 `get()` 返回**新地址**（核心语义，等价 RootFrame_CompactUpdates）；
//   ③ 析构后槽被清 ⇒ 对象可回收；
//   ④ 嵌套 Scope 内层析构不影响外层槽；
//   ⑤ 非指针 T 的「安全空转」（plan §4.4.3 P1-2）；
//   ⑥ 循环内 LIFO 复用不复用别人的槽、不单调增长。
//
// ⚠️ 与简报 §2-3 的一处偏差（已在回报中说明）：简报写「析构后 count() 回到构造前」，
//    但 `RootFrame::clear(idx)` 的设计是**只置空不缩容**（缩容是 `Scope::truncate` 的
//    职责，见 root_frame.h 注释：clearRange 只置空、truncate 才 resize）。FrameSlot
//    不知道所在块的 mark，若自行 truncate 会截断别人的槽 ⇒ 本文件断言
//    「析构后 `slot(idx) == nullptr`（槽已清、对象可回收）」，不断言 count 回退。
#include "../framework/test_framework.h"
#include "gc/gc.h"
#include "gc/root_frame.h"
#include "gc/frame_slot.h"
#include "builtin/string.h"   // GcString::make 的完整定义

#include <cstdint>

using namespace aura_rt;

// 可被回收的 GC 字符串（非 intern：intern 池是全局根，永不回收）
static GcObject* makeCollectableString(const char* tag) {
    return static_cast<GcObject*>(aura_rt::GcString::make(tag));
}

using ObjWeak = aura_rt::GcWeakHandle<aura_rt::GcObject>;

// ① 构造即登记：槽数 +1、槽地址 == &value_（即 &get()）
TEST(GcFrameSlot, FrameSlot_AddsAndGets) {
    RootFrame f;
    const uint32_t base = f.count();
    GcObject* obj = makeCollectableString("F15_SLOT_ADDS");
    {
        FrameSlot<GcObject*> s(f, obj);
        EXPECT_EQ(f.count(), base + 1);
        EXPECT_EQ(s.get(), obj);
        // 槽里存的是 &value_ —— 与 get() 返回的引用同址
        EXPECT_EQ(f.slot(s.slotIndex()),
                  reinterpret_cast<GcObject**>(&s.get()));
    }
}

// ② 核心语义：GC compact 搬移后 `.get()` 返回新地址
TEST(GcFrameSlot, FrameSlot_CompactUpdatesGet) {
    GcObject* obj = makeCollectableString("F15_SLOT_COMPACT");   // 新分配 ⇒ young 区
    ObjWeak w(obj);
    RootFrame f;
    FrameSlot<GcObject*> s(f, obj);
    // 真实 compact 入口：先 forceGc（STW + flush TLAB），再显式 compact(All) 触发搬运
    gc_force_major();
    GcHeap::instance().compact(GcHeap::CompactScope::All);
    EXPECT_NE(w.get(), nullptr);            // 对象仍活（被搬走、未回收）
    EXPECT_EQ(s.get(), w.get());            // ★ 槽（&value_）已被写回新地址
}

// ③ 析构清槽 ⇒ 无根 ⇒ 对象可回收
TEST(GcFrameSlot, FrameSlot_DtorClearsAndReleases) {
    GcObject* obj = makeCollectableString("F15_SLOT_DTOR");
    ObjWeak w(obj);
    uint32_t idx = 0;
    {
        RootFrame f;
        FrameSlot<GcObject*> s(f, obj);
        idx = s.slotIndex();
        EXPECT_EQ(f.slot(idx), reinterpret_cast<GcObject**>(&s.get()));
        gc_force_major();
        EXPECT_NE(w.get(), nullptr);        // 槽是根 ⇒ 存活
    }                                       // FrameSlot 析构 → clear(idx)；f 析构 → 摘链
    gc_force_major();
    EXPECT_EQ(w.get(), nullptr);            // 无根 ⇒ 回收
}

// ③b 析构后槽内存必须被置空（防悬垂地址）
TEST(GcFrameSlot, FrameSlot_DtorClearsSlot) {
    RootFrame f;
    GcObject* obj = makeCollectableString("F15_SLOT_DTOR_SLOT");
    uint32_t idx = 0;
    {
        FrameSlot<GcObject*> s(f, obj);
        idx = s.slotIndex();
        EXPECT_EQ(f.slot(idx), reinterpret_cast<GcObject**>(&s.get()));
    }
    EXPECT_EQ(f.slot(idx), nullptr);        // 已清（clear 不改 slots_ 的 size）
}

// ④ 嵌套 Scope：真实生成顺序 = 块首 guard、块内变量 ⇒ 变量先 clear、guard 后 truncate
TEST(GcFrameSlot, FrameSlot_NestedScopeKeepsOuter) {
    GcObject* outer = makeCollectableString("F15_SLOT_NESTED_OUTER");
    GcObject* inner = makeCollectableString("F15_SLOT_NESTED_INNER");
    ObjWeak wo(outer);
    ObjWeak wi(inner);
    RootFrame f;
    FrameSlot<GcObject*> so(f, outer);
    const uint32_t mark = f.count();        // 内层块基准（外层槽在 mark 之前）
    {
        RootFrame::Scope guard(f);          // 块首（genBlock 的 _rfScope_N）
        FrameSlot<GcObject*> si(f, inner);  // 块内变量（后声明 ⇒ 先析构）
        EXPECT_EQ(f.count(), mark + 1);
        gc_force_major();
        EXPECT_NE(wo.get(), nullptr);       // 外层槽仍活
        EXPECT_NE(wi.get(), nullptr);       // 内层槽保活
    }                                       // si.clear(mark) → guard.truncate(mark)
    EXPECT_EQ(f.count(), mark);             // 内层槽被缩容（truncate 语义）
    gc_force_major();
    EXPECT_NE(wo.get(), nullptr);           // 外层槽仍活
    EXPECT_EQ(wi.get(), nullptr);           // 内层已无根 ⇒ 回收
}

// ⑤ 非指针 T：与旧轨 GcRootHandle<int> 同款「安全空转」（mark 阶段被 isGCAddress 过滤）
TEST(GcFrameSlot, FrameSlot_NonPointerNoop) {
    RootFrame f;
    int v = 42;
    FrameSlot<int> s(f, v);
    EXPECT_EQ(s.get(), 42);
    gc_force_major();                       // 不崩（槽里是 42，非合法 GC 地址 ⇒ 被过滤）
    EXPECT_EQ(s.get(), 42);
}

// ⑥ 循环内 LIFO 复用：每轮只有 1 个槽，不单调增长（P0-1 资源回归）
TEST(GcFrameSlot, FrameSlot_LoopReuseNoGrowth) {
    RootFrame f;
    const uint32_t base = f.count();
    for (int i = 0; i < 1000; ++i) {
        RootFrame::Scope guard(f);          // 每轮进块
        GcObject* obj = nullptr;
        FrameSlot<GcObject*> s(f, obj);     // 整型槽 add → 出块 truncate
        EXPECT_EQ(f.count(), base + 1);
    }
    EXPECT_EQ(f.count(), base);
}

// ⑦ slotIndex 必须递增且互不相同（同一帧内两个槽不重叠）
TEST(GcFrameSlot, FrameSlot_DistinctIndices) {
    RootFrame f;
    GcObject* a = makeCollectableString("F15_SLOT_IDX_A");
    GcObject* b = makeCollectableString("F15_SLOT_IDX_B");
    const uint32_t base = f.count();
    FrameSlot<GcObject*> sa(f, a);
    FrameSlot<GcObject*> sb(f, b);
    EXPECT_EQ(sa.slotIndex(), base);
    EXPECT_EQ(sb.slotIndex(), base + 1);
    EXPECT_EQ(f.count(), base + 2);
    EXPECT_NE(static_cast<GcObject**>(nullptr), f.slot(sa.slotIndex()));
    EXPECT_NE(static_cast<GcObject**>(nullptr), f.slot(sb.slotIndex()));
}

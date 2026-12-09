// test/rt/test_gc_root_frame.cpp
// feature-15 S5：RootFrame（帧级根表）单测。suite = GcRootFrame（--filter=GcRootFrame）
//
// step 0 实测结论（scripts/_f15_s9_probe/step0_probe.cpp）：
//   1) GcString::make 可用（非 null + view()）；
//   2) make 的对象清引用后可回收，intern_string 的对象永不回收（intern 池是全局根）；
//   3) GcWeakHandle 存活时 get()==obj、回收后 get()==nullptr；
//   4) 裸 std::thread 调 gc_force_major() 合法（不崩、不死等）⇒ CrossThread 保留该形态；
//   5) EXPECT_EQ 可比较 GcObject*。
#include "../framework/test_framework.h"
#include "gc/gc.h"
#include "gc/root_frame.h"
#include "builtin/string.h"   // GcString::make 的完整定义（gc.h 只前向声明 GcString）

#include <thread>
#include <atomic>

using namespace aura_rt;

// 便捷：把某个栈变量登记进帧（槽存「变量地址」）
static void addSlot(RootFrame& f, GcObject*& var) {
    f.add(reinterpret_cast<GcObject**>(&var));
}

// ★ P1-1：分配一个**可被回收**的 GC 字符串（非 intern！）
//   ⚠️ 绝对不要用 aura_rt::intern_string：intern 池的每个字符串都由
//      GcRootHandle<...>(..., GcRootScope::Global) 持有（string.cpp 的 _cache[]）
//      ⇒ **全局根常驻、永不回收**（step 0 探针 2 已实测）。用它测「回收」必然失败
//      （对象永远活着），还会掩盖真实的回收行为。
static GcObject* makeCollectableString(const char* tag) {
    return static_cast<GcObject*>(aura_rt::GcString::make(tag));
}

// 存活/回收判定：weak 句柄（对象回收后 get()==nullptr）
//   必须在对象存活时**先**构造（构造即注册），GC 之后再查 get()。
using ObjWeak = aura_rt::GcWeakHandle<aura_rt::GcObject>;

TEST(GcRootFrame, RootFrame_EmptyNoop) {
    RootFrame f;
    EXPECT_EQ(f.count(), 0u);
    EXPECT_EQ(f.slot(0), nullptr);   // 越界取槽返回 nullptr
}

TEST(GcRootFrame, RootFrame_AddAndSlot) {
    RootFrame f;
    GcObject* a = nullptr;
    GcObject* b = nullptr;
    const uint32_t i0 = f.add(reinterpret_cast<GcObject**>(&a));
    const uint32_t i1 = f.add(reinterpret_cast<GcObject**>(&b));
    EXPECT_EQ(f.count(), 2u);
    EXPECT_EQ(i0, 0u);
    EXPECT_EQ(i1, 1u);
    EXPECT_EQ(f.slot(0), reinterpret_cast<GcObject**>(&a));
    EXPECT_EQ(f.slot(1), reinterpret_cast<GcObject**>(&b));
}

TEST(GcRootFrame, RootFrame_ClearSkips) {
    GcObject* obj = makeCollectableString("F15_FRAME_CLEARSKIPS");
    ObjWeak w(obj);                                // 存活时先建 weak
    {
        RootFrame f;
        GcObject* var = obj;
        addSlot(f, var);
        f.clear(0);                                // 槽清零 ⇒ 无根
        gc_force_major();
    }
    EXPECT_EQ(w.get(), nullptr);                   // 被回收
}

TEST(GcRootFrame, RootFrame_MarkKeeps) {
    GcObject* obj = makeCollectableString("F15_FRAME_MARKKEEPS");
    ObjWeak w(obj);
    RootFrame f;
    GcObject* var = obj;
    addSlot(f, var);
    gc_force_major();
    EXPECT_TRUE(w.get() != nullptr);               // 帧槽是根 ⇒ 对象存活（compact 可能搬迁，地址会变）
}

TEST(GcRootFrame, RootFrame_CompactUpdates) {
    GcObject* obj = makeCollectableString("F15_FRAME_COMPACT");   // 新分配 ⇒ young 区
    ObjWeak w(obj);
    RootFrame f;
    GcObject* var = obj;
    addSlot(f, var);
    // 真实 compact 入口：先 gc_force_major()（STW + flush 全部 TLAB），再显式 compact(All) 触发搬运。
    gc_force_major();
    GcHeap::instance().compact(GcHeap::CompactScope::All);
    EXPECT_NE(w.get(), nullptr);                   // 对象仍活（被搬走、未回收）
    EXPECT_EQ(var, w.get());                       // ★ 承重点：槽（&var）已被写回新地址
}

TEST(GcRootFrame, RootFrame_DtorUnregisters) {
    GcObject* obj = makeCollectableString("F15_FRAME_DTOR");
    ObjWeak w(obj);
    {
        RootFrame f;
        GcObject* var = obj;
        addSlot(f, var);
        gc_force_major();
        EXPECT_TRUE(w.get() != nullptr);           // 帧在 ⇒ 存活（compact 可能搬迁）
    }                                              // 帧析构 ⇒ 摘链
    gc_force_major();
    EXPECT_EQ(w.get(), nullptr);                   // 无根 ⇒ 回收
}

TEST(GcRootFrame, RootFrame_Nested) {
    GcObject* outer = makeCollectableString("F15_FRAME_NESTED_OUTER");
    GcObject* inner = makeCollectableString("F15_FRAME_NESTED_INNER");
    ObjWeak wo(outer);
    ObjWeak wi(inner);
    RootFrame fo;
    GcObject* vo = outer;
    addSlot(fo, vo);
    {
        RootFrame fi;
        GcObject* vi = inner;
        addSlot(fi, vi);
        gc_force_major();
        EXPECT_TRUE(wo.get() != nullptr);          // 两对象都被各自帧保活（地址可能因 compact 变化）
        EXPECT_TRUE(wi.get() != nullptr);
    }                                              // 内层帧析构
    gc_force_major();
    EXPECT_TRUE(wo.get() != nullptr);              // 外层帧仍活
    EXPECT_EQ(wi.get(), nullptr);                  // 内层帧已摘 ⇒ 回收
}

// ⚠️ 停靠前提（不得省略）：slots_ 是普通 vector，add() 的 push_back 与 GC 线程的
//    count()/slot(i) 遍历**不可并发**（重分配 ⇒ 数据竞争 UB）。本用例固定：
//    ① A 构造帧并 add，**之后不再 add**；② B 线程触发 GC（此时 A 不在任何 vector 操作里）；
//    ③ 校验存活；④ A 析构帧 → 再 GC → 回收。
//    真正的「A 持续 add + B 同时 GC」是 UB，不写这种用例。
// ⚠️ 裸 std::thread 不经 registerThread —— step 0 探针 4 实测：合法（GC 只等已注册线程）。
TEST(GcRootFrame, RootFrame_CrossThread) {
    GcObject* obj = makeCollectableString("F15_FRAME_CROSSTHREAD");
    ObjWeak w(obj);
    {
        RootFrame f;                               // ① A（主线程）构造帧
        GcObject* var = obj;
        addSlot(f, var);                           //    add 完成，后续不再 add
        std::thread b([] { gc_force_major(); });   // ② B 线程触发 STW + GC
        b.join();
        EXPECT_TRUE(w.get() != nullptr);           // ③ 帧是根 ⇒ 对象存活（compact 可能搬迁）
    }                                              // ④ 帧析构（跨线程链由 mutex 保护）
    gc_force_major();
    EXPECT_EQ(w.get(), nullptr);                   //    无根 ⇒ 回收
}

TEST(GcRootFrame, RootFrame_ReassignFollows) {
    GcObject* oldObj = makeCollectableString("F15_FRAME_REASSIGN_OLD");
    GcObject* newObj = makeCollectableString("F15_FRAME_REASSIGN_NEW");
    ObjWeak wo(oldObj);
    ObjWeak wn(newObj);
    RootFrame f;
    GcObject* var = oldObj;
    addSlot(f, var);
    var = newObj;                                  // 变量重赋值（槽内存改指）
    gc_force_major();
    EXPECT_TRUE(wn.get() != nullptr);              // 新对象被帧槽保活
    EXPECT_EQ(wo.get(), nullptr);                  // 旧对象不再被根引用 ⇒ 回收
}

// P0-1 回归：块尾语句方案在提前退出时必漏；Scope 守卫必须**截断回 mark**（不是只置空）。
TEST(GcRootFrame, RootFrame_ScopeClearsOnEarlyExit) {
    GcObject* obj = makeCollectableString("F15_FRAME_SCOPE_EXIT");
    ObjWeak w(obj);
    RootFrame f;
    const uint32_t base = f.count();               // 模拟「外层已有槽」的基准
    {
        RootFrame::Scope guard(f);                 // 块入口构造（mark = count()）
        GcObject* var = obj;
        addSlot(f, var);
        EXPECT_EQ(f.count(), base + 1);            // 块内确实新增了 1 个槽
        if (f.count() > base) {                    // 模拟 `if (...) break;`
            goto after_block;                      // ← 提前退出，跳过一切块尾语句
        }
        // 直线路径（不会走到这里）
    }
after_block:
    // ★ 承重点 1：槽位必须真的**缩容**（P0-1）——只置空不缩容会让 slots_ 单调增长。
    EXPECT_EQ(f.count(), base);                    // 守卫析构后 count 回到 mark
    EXPECT_EQ(f.slot(base), nullptr);              // 该槽已不可见（越界取槽返回 nullptr）
    gc_force_major();
    EXPECT_EQ(w.get(), nullptr);                   // 承重点 2：无根 ⇒ 回收（守卫语义生效）
}

// P0-1 资源回归：循环里反复进出块，slots_ **不得单调增长**（LIFO 复用）。
TEST(GcRootFrame, RootFrame_ScopeReusesSlots) {
    RootFrame f;
    const uint32_t base = f.count();
    for (int i = 0; i < 1000; ++i) {
        RootFrame::Scope guard(f);                 // 每轮进块 → add → 出块 truncate
        GcObject* var = nullptr;
        addSlot(f, var);
        EXPECT_EQ(f.count(), base + 1);            // 每轮都只有 1 个槽（复用，不累加）
    }
    EXPECT_EQ(f.count(), base);                    // 1000 轮后仍回到 base
}

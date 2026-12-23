// ============================================================
// test/rt/test_n26_channel_receive_optional.cpp — N-26 协程 channel.receive() → Optional<T>
//
// 覆盖：
//   · 新契约语义：closed-empty → none（不挂起）；有数据 → some；关闭后排空 some→none；
//   · 确定性 GC 窗口：在 await_resume() 的显式 Optional<T> alloc 前武装
//     armForceGcOnNextAlloc()（白盒无挂起队列通道 ⇒ try_flush() 不消费 arm），覆盖：
//       GcString*（GC 指针）、TestView（接口视图）、Any::Kind::Ptr、
//       Any 非 Ptr（I64，不误扫 union）、TwoGcValue（GcPtrLayout 多偏移）。
//     断言 alloc 后 unwrap 内容正确、元素确实被 compact 搬移、根计数回落基线。
//   · 纯值 int：无根开销、值正确。
//
// ⚠️ 包含顺序：types.h → 定义 TwoGcValue → 特化 GcPtrLayout → include channel/reflect，
//    保证 GcPtrLayout 特化在模板实例化点可见（同 test_fc4_gc_value_root.cpp）。
// ============================================================
#include "types.h"

#include <cstddef>
#include <cstdint>

struct TwoGcValue {
    int32_t tag;
    aura_rt::GcString* s;
    aura_rt::GcObject* o;
};

namespace aura_rt {
template <>
struct GcPtrLayout<TwoGcValue> {
    static constexpr size_t kOff[2] = { offsetof(TwoGcValue, s), offsetof(TwoGcValue, o) };
    static constexpr size_t count = 2;
    static constexpr const size_t* offsets() { return kOff; }
    static constexpr int32_t anyKindOffset = -1;
};
} // namespace aura_rt

#include "task.h"
#include "builtin/channel.h"
#include "builtin/reflect.h"
#include "builtin/string.h"
#include "framework/test_framework.h"

#include <mutex>
#include <string>
#include <utility>

using namespace aura_rt;

namespace {

size_t threadRootCount() {
    GcHeap::ThreadRootList* list = GcHeap::instance().ensureThreadRootList();
    size_t n = 0;
    for (GcRootHandleBase* r = list->head; r; r = r->next_) ++n;
    return n;
}

size_t globalRootCount() {
    GcHeap& heap = GcHeap::instance();
    std::lock_guard<std::mutex> lk(heap.globalRoots_m_);
    return heap.globalRoots_.size();
}

void fillGarbagePages(int n) {
    for (int i = 0; i < n; ++i) {
        GcString* g = GcString::make("n26_gc_garbage_pad_xxxxxxxxxxxx");
        (void)g;
    }
}

void armForceGcOnNextAlloc() {
    GcHeap::instance().forceGcRequested_.store(true, std::memory_order_release);
    GcHeap::instance().gcPending_.store(true, std::memory_order_release);
}
void disarmForceGc() {
    GcHeap::instance().forceGcRequested_.store(false, std::memory_order_release);
    GcHeap::instance().gcPending_.store(false, std::memory_order_release);
}

// 最小接口视图形态（含 GcObject* self；对齐 task.h detail::isCoroutineParamIfaceView）
struct TestView {
    GcObject* self;
};

} // namespace

// ============================================================
// 语义：closed-empty → none（不挂起）
// ============================================================
TEST(N26ChannelReceive, ClosedEmptyReturnsNone) {
    auto* ch = make_channel<int>(2);
    ASSERT_TRUE(ch != nullptr);
    ch->close();
    const size_t tbase = threadRootCount();
    auto r = ch->receive();
    EXPECT_TRUE(r.await_ready());          // closed 时立即 ready，不挂起
    Optional<int>* o = r.await_resume();
    ASSERT_TRUE(o != nullptr);
    EXPECT_TRUE(o->is_none());
    EXPECT_EQ(threadRootCount(), tbase);   // none 分配路径无根泄漏
}

// ============================================================
// 语义：open + 有数据 → some；关闭后排空 some→some→none
// ============================================================
TEST(N26ChannelReceive, OpenSomeAndDrainAfterClose) {
    auto* ch = make_channel<int>(2);
    ASSERT_TRUE(ch != nullptr);
    EXPECT_TRUE(ch->send(10).await_ready());
    EXPECT_TRUE(ch->send(20).await_ready());
    ch->close();
    {
        auto r1 = ch->receive();
        ASSERT_TRUE(r1.await_ready());
        Optional<int>* o1 = r1.await_resume();
        ASSERT_TRUE(o1 != nullptr && !o1->is_none());
        EXPECT_EQ(o1->unwrap(), 10);
    }
    {
        auto r2 = ch->receive();
        ASSERT_TRUE(r2.await_ready());
        Optional<int>* o2 = r2.await_resume();
        ASSERT_TRUE(o2 != nullptr && !o2->is_none());
        EXPECT_EQ(o2->unwrap(), 20);
    }
    {
        auto r3 = ch->receive();
        ASSERT_TRUE(r3.await_ready());
        Optional<int>* o3 = r3.await_resume();
        ASSERT_TRUE(o3 != nullptr);
        EXPECT_TRUE(o3->is_none());
    }
}

// ============================================================
// GC 窗口：GcString*（isCoroutineParamGcPtr 分支）
// ============================================================
TEST(N26ChannelReceive, AllocWindowRootsGcStringResult) {
    auto* raw = make_channel<GcString*>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<GcString*>*> hold(raw, GcRootScope::Global);
    GcObject* orig = nullptr;
    {
        GcRootHandle<GcString*> s(GcString::make("n26_alloc_str"), GcRootScope::Global);
        orig = static_cast<GcObject*>(s.get());
        hold.get()->push_buffer(s.get());
    }
    fillGarbagePages(20000);
    // 静止后基线（避免 fillGarbagePages 自身触发 compact 让 orig 早已陈旧、失去判别力）
    Channel<GcString*>* beforeCh = hold.get();
    GcObject* beforePayload =
        static_cast<GcObject*>(beforeCh->buf_->data()[beforeCh->head_]);
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    const size_t tbase = threadRootCount();
    const size_t gbase = globalRootCount();
    armForceGcOnNextAlloc();
    Optional<GcString*>* o = r.await_resume();   // alloc 触发 major GC + compact
    disarmForceGc();
    EXPECT_EQ(threadRootCount(), tbase);   // resultRoot 已注销
    EXPECT_EQ(globalRootCount(), gbase);
    EXPECT_NE(hold.get(), beforeCh);       // ★ await_resume 的 alloc 窗口确实 compact 搬移
    ASSERT_TRUE(o != nullptr);
    ASSERT_FALSE(o->is_none());
    GcString* v = o->unwrap();
    ASSERT_TRUE(v != nullptr);
    EXPECT_NE(static_cast<GcObject*>(v), beforePayload);   // ★ 元素被搬移且取到新地址
    EXPECT_NE(static_cast<GcObject*>(v), orig);
    EXPECT_EQ(std::string(v->view()), std::string("n26_alloc_str"));
}

// ============================================================
// GC 窗口：接口视图（self 子偏移根）
// ============================================================
TEST(N26ChannelReceive, AllocWindowRootsIfaceViewResult) {
    auto* raw = make_channel<TestView>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<TestView>*> hold(raw, GcRootScope::Global);
    GcObject* orig = nullptr;
    {
        GcRootHandle<GcString*> s(GcString::make("n26_alloc_view"), GcRootScope::Global);
        orig = static_cast<GcObject*>(s.get());
        hold.get()->push_buffer(TestView{static_cast<GcObject*>(s.get())});
    }
    fillGarbagePages(20000);
    Channel<TestView>* beforeCh = hold.get();
    GcObject* beforeSelf =
        static_cast<GcObject*>(beforeCh->buf_->data()[beforeCh->head_].self);
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    const size_t tbase = threadRootCount();
    armForceGcOnNextAlloc();
    Optional<TestView>* o = r.await_resume();
    disarmForceGc();
    EXPECT_EQ(threadRootCount(), tbase);
    EXPECT_NE(hold.get(), beforeCh);       // ★ alloc 窗口确实 compact 搬移
    ASSERT_TRUE(o != nullptr);
    ASSERT_FALSE(o->is_none());
    TestView got = o->unwrap();
    ASSERT_TRUE(got.self != nullptr);
    EXPECT_NE(got.self, beforeSelf);       // ★ self 被 Ref 根原地更新为搬移后地址
    EXPECT_NE(got.self, orig);
    EXPECT_EQ(std::string(static_cast<GcString*>(got.self)->view()),
              std::string("n26_alloc_view"));
}

// ============================================================
// GC 窗口：Any::Kind::Ptr（仅 Ptr 登记 &v.p）
// ============================================================
TEST(N26ChannelReceive, AllocWindowRootsAnyPtrResult) {
    auto* raw = make_channel<reflect::Any>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<reflect::Any>*> hold(raw, GcRootScope::Global);
    GcObject* orig = nullptr;
    {
        GcRootHandle<GcString*> s(GcString::make("n26_alloc_any"), GcRootScope::Global);
        orig = static_cast<GcObject*>(s.get());
        hold.get()->push_buffer(reflect::Any::of_ptr(nullptr, s.get()));
    }
    fillGarbagePages(20000);
    Channel<reflect::Any>* beforeCh = hold.get();
    GcObject* beforePtr =
        static_cast<GcObject*>(beforeCh->buf_->data()[beforeCh->head_].v.p);
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    armForceGcOnNextAlloc();
    Optional<reflect::Any>* o = r.await_resume();
    disarmForceGc();
    EXPECT_NE(hold.get(), beforeCh);       // ★ alloc 窗口确实 compact 搬移
    ASSERT_TRUE(o != nullptr);
    ASSERT_FALSE(o->is_none());
    reflect::Any got = o->unwrap();
    EXPECT_TRUE(got.kind == reflect::Any::Kind::Ptr);
    ASSERT_TRUE(got.v.p != nullptr);
    EXPECT_NE(got.v.p, beforePtr);         // ★ v.p 被 Ref 根原地更新
    EXPECT_NE(got.v.p, orig);
    EXPECT_EQ(std::string(static_cast<GcString*>(got.v.p)->view()),
              std::string("n26_alloc_any"));
}

// ============================================================
// GC 窗口：Any 非 Ptr（I64）不误扫 union（v.p 位模式 = 42 不可解引用）
// ============================================================
TEST(N26ChannelReceive, AllocWindowAnyNonPtrNotScanned) {
    auto* raw = make_channel<reflect::Any>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<reflect::Any>*> hold(raw, GcRootScope::Global);
    hold.get()->push_buffer(reflect::Any::of_int(nullptr, 42));
    fillGarbagePages(20000);
    Channel<reflect::Any>* beforeCh = hold.get();
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    armForceGcOnNextAlloc();
    Optional<reflect::Any>* o = r.await_resume();
    disarmForceGc();
    EXPECT_NE(hold.get(), beforeCh);       // ★ alloc 窗口确实触发 GC+compact（且非 Ptr 不误扫）
    ASSERT_TRUE(o != nullptr);
    ASSERT_FALSE(o->is_none());
    reflect::Any got = o->unwrap();
    EXPECT_TRUE(got.kind == reflect::Any::Kind::I64);
    EXPECT_EQ(got.as_int(), 42);
}

// ============================================================
// GC 窗口：GcPtrLayout 多偏移值类型（TwoGcValue）
// ============================================================
TEST(N26ChannelReceive, AllocWindowRootsMultiGcValueResult) {
    auto* raw = make_channel<TwoGcValue>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<TwoGcValue>*> hold(raw, GcRootScope::Global);
    GcObject* origS = nullptr;
    GcObject* origO = nullptr;
    {
        GcRootHandle<GcString*> s(GcString::make("n26_multi_s"), GcRootScope::Global);
        GcRootHandle<GcString*> o(GcString::make("n26_multi_o"), GcRootScope::Global);
        origS = static_cast<GcObject*>(s.get());
        origO = static_cast<GcObject*>(o.get());
        hold.get()->push_buffer(TwoGcValue{7, s.get(), static_cast<GcObject*>(o.get())});
    }
    fillGarbagePages(20000);
    Channel<TwoGcValue>* beforeCh = hold.get();
    TwoGcValue beforeVal = beforeCh->buf_->data()[beforeCh->head_];
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    armForceGcOnNextAlloc();
    Optional<TwoGcValue>* opt = r.await_resume();
    disarmForceGc();
    EXPECT_NE(hold.get(), beforeCh);       // ★ alloc 窗口确实 compact 搬移
    ASSERT_TRUE(opt != nullptr);
    ASSERT_FALSE(opt->is_none());
    TwoGcValue got = opt->unwrap();
    EXPECT_EQ(got.tag, 7);
    ASSERT_TRUE(got.s != nullptr && got.o != nullptr);
    EXPECT_NE(static_cast<GcObject*>(got.s), static_cast<GcObject*>(beforeVal.s));   // ★ 两个字段都被更新
    EXPECT_NE(got.o, beforeVal.o);
    EXPECT_NE(static_cast<GcObject*>(got.s), origS);
    EXPECT_NE(got.o, origO);
    EXPECT_EQ(std::string(got.s->view()), std::string("n26_multi_s"));
    EXPECT_EQ(std::string(static_cast<GcString*>(got.o)->view()), std::string("n26_multi_o"));
}

// ============================================================
// 纯值 int：无根开销、值正确
// ============================================================
TEST(N26ChannelReceive, PureValueSomeAndRootCounts) {
    auto* ch = make_channel<int>(2);
    ASSERT_TRUE(ch != nullptr);
    GcRootHandle<Channel<int>*> hold(ch, GcRootScope::Global);
    EXPECT_TRUE(hold.get()->send(123).await_ready());
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    const size_t tbase = threadRootCount();
    Optional<int>* o = r.await_resume();
    EXPECT_EQ(threadRootCount(), tbase);
    ASSERT_TRUE(o != nullptr && !o->is_none());
    EXPECT_EQ(o->unwrap(), 123);
}

// ============================================================
// test/rt/test_fc4_channel_root.cpp — FC4-1d：Channel try_flush 根化 this +
//   acquire_slot / send value / recv result 根化（非阻塞风险撞/修回归）
//
// 依据：scripts/fc4_1d_brief.md；实测红/绿与阶段矩阵见 scripts/fc4_1d_result.md。
//   · try_flush 原用 GcCompactSuspendGuard 禁 compact 掩护裸 this（guard 跨度包含被嵌套
//     resume 的用户协程），违反 runtime/gc/gc.h:183-192 业主硬规矩；FC4-1d 改为入口
//     ThreadLocal 同步局部根 self(this)，每次 resume 后重读 self.get()。本文件用例让
//     try_flush 嵌套 resume 的协程执行 gc_force_major()+compact(All)（Channel 真正搬移），
//     断言返回后 Channel 队列/收发仍正常、根无泄漏。
//   · acquire_slot 扩容的 gc_tryAlloc 是 GC/compact 触发点；send_awaiter::value /
//     recv_awaiter::result 是协程帧内裸成员（GC 不扫描）⇒ 在窗口内按 runtime/task.h
//     detail::isCoroutineParam*（GC 指针 / 接口视图 / Any）根化。
//   · 三形态各覆盖 send（acquire_slot 窗口）与 recv（try_flush 窗口）。
// ============================================================
#include "builtin/channel.h"
#include "builtin/reflect.h"          // reflect::Any（GcPtrLayout<Any> + .v.p 形态）
#include "framework/test_framework.h"

#include <coroutine>
#include <cstddef>
#include <mutex>
#include <string>
#include <utility>

using namespace aura_rt;

namespace {

// ---- 根容器观测（只读公开成员，同 test_fc4_channel_awaiter_gate.cpp）----
size_t globalRootCount() {
    GcHeap& heap = GcHeap::instance();
    std::lock_guard<std::mutex> lk(heap.globalRoots_m_);
    return heap.globalRoots_.size();
}

size_t threadRootCount() {
    GcHeap::ThreadRootList* list = GcHeap::instance().ensureThreadRootList();
    size_t n = 0;
    for (GcRootHandleBase* r = list->head; r; r = r->next_) ++n;
    return n;
}

// ---- 最小手写协程（与 test_fc4_channel_awaiter_gate.cpp 同款）----
struct RootTask {
    struct promise_type {
        RootTask get_return_object() {
            return RootTask{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };
    std::coroutine_handle<promise_type> h{};
    RootTask() = default;
    explicit RootTask(std::coroutine_handle<promise_type> hh) : h(hh) {}
    RootTask(RootTask&& o) noexcept : h(o.h) { o.h = nullptr; }
    RootTask& operator=(RootTask&& o) noexcept {
        if (this != &o) {
            if (h) h.destroy();
            h = o.h;
            o.h = nullptr;
        }
        return *this;
    }
    RootTask(const RootTask&) = delete;
    RootTask& operator=(const RootTask&) = delete;
    ~RootTask() { if (h) h.destroy(); }
    void resume() { if (h && !h.done()) h.resume(); }
    bool done() const { return !h || h.done(); }
};

int g_wakeCounter = 0;

// 被 try_flush 嵌套 resume 的“捣乱”协程：gc_force_major()（flush TLAB + 真实 GC 路径）。
//   调用方预填大量死页（fillGarbagePages）⇒ majorGc → sweepPhaseAll 的 shouldCompact(All)
//   为真（碎片率 > 30%）→ 单次 compact(All) 确定搬移所有存活小对象。
//   ⚠️ 不再额外显式 compact(All)：连续两次 compact 可能让 allocPage 复用刚释放的页，
//      地址兜回原值（gate 测试同款提醒）。
RootTask wakeAndCompact() {
    ++g_wakeCounter;
    gc_force_major();
    co_return;
}

RootTask wakeOnly() {
    ++g_wakeCounter;
    co_return;
}

// 接口视图元素的最小形态（含 GcObject* self；对齐 task.h detail::isCoroutineParamIfaceView）
struct TestView {
    GcObject* self;
};

// 只挂起一次（不根形参 c/v：模拟协程帧里只有 send_awaiter 自身持有的 ch 根与裸 value）
struct SendState {
    bool resumed = false;
};

template <typename T>
RootTask sendSuspendCoro(Channel<T>* c, T v, SendState* st) {
    co_await c->send(std::move(v));
    st->resumed = true;
    co_return;
}

// 预填垃圾页（约 1.6MB < kYoungThreshold=2MB）：让 acquire_slot 扩容触发的 major GC
//   满足 shouldCompact(All)（碎片率 > 30%），从而真实搬移 Channel / 元素对象。
void fillGarbagePages(int n) {
    for (int i = 0; i < n; ++i) {
        GcString* g = GcString::make("fc4_1d_garbage_pad_xxxxxxxxxxxx");
        (void)g;
    }
}

// 白盒武装：下一次 gc_tryAlloc 的 safepoint 走强制 major GC（含 compact）。
void armForceGcOnNextAlloc() {
    GcHeap::instance().forceGcRequested_.store(true, std::memory_order_release);
    GcHeap::instance().gcPending_.store(true, std::memory_order_release);
}
void disarmForceGc() {
    GcHeap::instance().forceGcRequested_.store(false, std::memory_order_release);
    GcHeap::instance().gcPending_.store(false, std::memory_order_release);
}

} // namespace

// ============================================================
// ① try_flush（bug-144 接收方唤醒分支）：嵌套 resume 的协程 compact 搬移 Channel 后，
//    try_flush 返回并继续读成员不崩；Channel 仍可收元素；ThreadLocal self 根无泄漏
// ============================================================
TEST(Fc4ChannelRoot, TryFlushSurvivesNestedResumeCompact) {
    auto* raw = make_channel<GcString*>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<GcString*>*> hold(raw, GcRootScope::Global);
    {
        GcRootHandle<GcString*> s(GcString::make("tf_payload"), GcRootScope::Global);
        hold.get()->push_buffer(s.get());
    }
    fillGarbagePages(20000);   // 死页 ⇒ 下面的 gc_force_major 触发单次 compact(All)
    RootTask evil = wakeAndCompact();
    hold.get()->receivers_.push_back(evil.h);
    Channel<GcString*>* before = hold.get();
    const size_t tbase = threadRootCount();
    hold.get()->try_flush();   // 嵌套 resume evil：GC+compact；返回后继续读 closed_ 等成员
    Channel<GcString*>* after = hold.get();
    EXPECT_NE(after, before);  // ★ compact 确实搬移了 Channel（否则未命中窗口）
    EXPECT_EQ(threadRootCount(), tbase);   // self 根（ThreadLocal）已注销，无泄漏
    ASSERT_TRUE(after != nullptr);
    auto r = after->receive();
    ASSERT_TRUE(r.await_ready());
    Optional<GcString*>* o = r.await_resume();
    ASSERT_TRUE(o != nullptr && !o->is_none());
    GcString* v = o->unwrap();
    ASSERT_TRUE(v != nullptr);
    EXPECT_EQ(std::string(v->view()), std::string("tf_payload"));
}

// ============================================================
// ② try_flush 配对分支：senders_/receivers_ 都有等待者时配对 → 先 resume sender
//    （其中 compact 搬移 Channel）→ 再 resume receiver；配对/唤醒两段都不崩
// ============================================================
TEST(Fc4ChannelRoot, TryFlushPairingPathSurvivesNestedCompact) {
    auto* raw = make_channel<int>(1);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<int>*> hold(raw, GcRootScope::Global);
    RootTask sTask = wakeAndCompact();
    RootTask rTask = wakeOnly();
    hold.get()->sendPool_->data()[0] = 7;     // 白盒：sender 槽位 0 的值
    hold.get()->sendUsed_ = 1;
    hold.get()->senders_.push_back({sTask.h, 0});
    hold.get()->receivers_.push_back(rTask.h);
    fillGarbagePages(20000);   // 死页 ⇒ 唤醒 sTask 的 gc_force_major 触发单次 compact(All)
    const int cbase = g_wakeCounter;
    Channel<int>* before = hold.get();
    hold.get()->try_flush();
    Channel<int>* after = hold.get();
    EXPECT_NE(after, before);
    EXPECT_EQ(g_wakeCounter, cbase + 2);      // 两个 handle 都被唤醒（compact 后仍用新 self 继续）
    EXPECT_TRUE(after->senders_.empty());
    EXPECT_TRUE(after->receivers_.empty());
    ASSERT_EQ(after->len_, size_t(1));
    auto r = after->receive();
    ASSERT_TRUE(r.await_ready());
    Optional<int>* o = r.await_resume();
    ASSERT_TRUE(o != nullptr && !o->is_none());
    EXPECT_EQ(o->unwrap(), 7);
}

// ============================================================
// ③ try_flush 关闭唤醒分支：close 后逐次 resume 全部 receiver（第一个即 compact）
// ============================================================
TEST(Fc4ChannelRoot, TryFlushCloseWakeSurvivesNestedCompact) {
    auto* raw = make_channel<int>(0);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<int>*> hold(raw, GcRootScope::Global);
    hold.get()->closed_ = true;
    RootTask r1 = wakeAndCompact();
    RootTask r2 = wakeOnly();
    hold.get()->receivers_.push_back(r1.h);
    hold.get()->receivers_.push_back(r2.h);
    fillGarbagePages(20000);   // 死页 ⇒ 唤醒 r1 的 gc_force_major 触发单次 compact(All)
    const int cbase = g_wakeCounter;
    Channel<int>* before = hold.get();
    hold.get()->try_flush();
    Channel<int>* after = hold.get();
    EXPECT_NE(after, before);
    EXPECT_EQ(g_wakeCounter, cbase + 2);
    EXPECT_TRUE(after->receivers_.empty());
    EXPECT_TRUE(after->is_done());
}

// ============================================================
// ④ recv_awaiter::result（GC 指针）：pop_buffer 后 try_flush 嵌套 compact →
//    返回的字符串/对象内容正确，不悬垂；result 的 ThreadLocal 根无泄漏
// ============================================================
TEST(Fc4ChannelRoot, RecvResultRootedAcrossTryFlushCompact) {
    auto* raw = make_channel<GcString*>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<GcString*>*> hold(raw, GcRootScope::Global);
    {
        GcRootHandle<GcString*> s1(GcString::make("first"), GcRootScope::Global);
        hold.get()->push_buffer(s1.get());
        GcRootHandle<GcString*> s2(GcString::make("second"), GcRootScope::Global);
        hold.get()->push_buffer(s2.get());
    }
    fillGarbagePages(20000);   // 死页 ⇒ try_flush 窗口内 gc_force_major 触发单次 compact(All)
    RootTask evil = wakeAndCompact();
    hold.get()->receivers_.push_back(evil.h);
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    Channel<GcString*>* before = hold.get();
    const size_t tbase = threadRootCount();
    Optional<GcString*>* o1 = r.await_resume();   // pop 'first' → try_flush 嵌套 resume evil → compact
    EXPECT_NE(hold.get(), before);    // ★ 搬移确实发生
    EXPECT_EQ(threadRootCount(), tbase);   // resultRoot 已注销，无泄漏
    ASSERT_TRUE(o1 != nullptr && !o1->is_none());
    GcString* v = o1->unwrap();
    ASSERT_TRUE(v != nullptr);
    EXPECT_EQ(std::string(v->view()), std::string("first"));
    auto r2 = hold.get()->receive();
    ASSERT_TRUE(r2.await_ready());
    Optional<GcString*>* o2 = r2.await_resume();
    ASSERT_TRUE(o2 != nullptr && !o2->is_none());
    GcString* v2 = o2->unwrap();
    ASSERT_TRUE(v2 != nullptr);
    EXPECT_EQ(std::string(v2->view()), std::string("second"));
}

// ============================================================
// ⑤ recv_awaiter::result（接口视图）：try_flush 嵌套 compact 后 result.self 原地更新
// ============================================================
TEST(Fc4ChannelRoot, RecvResultIfaceViewRootedAcrossTryFlushCompact) {
    auto* raw = make_channel<TestView>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<TestView>*> hold(raw, GcRootScope::Global);
    GcObject* origFirst = nullptr;
    {
        GcRootHandle<GcString*> s1(GcString::make("view_first"), GcRootScope::Global);
        origFirst = static_cast<GcObject*>(s1.get());
        hold.get()->push_buffer(TestView{static_cast<GcObject*>(s1.get())});
        GcRootHandle<GcString*> s2(GcString::make("view_second"), GcRootScope::Global);
        hold.get()->push_buffer(TestView{static_cast<GcObject*>(s2.get())});
    }
    fillGarbagePages(20000);   // 死页 ⇒ try_flush 窗口内 gc_force_major 触发单次 compact(All)
    RootTask evil = wakeAndCompact();
    hold.get()->receivers_.push_back(evil.h);
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    Channel<TestView>* before = hold.get();
    Optional<TestView>* o = r.await_resume();
    EXPECT_NE(hold.get(), before);
    ASSERT_TRUE(o != nullptr && !o->is_none());
    TestView got = o->unwrap();
    ASSERT_TRUE(got.self != nullptr);
    EXPECT_NE(got.self, origFirst);   // ★ self 被 Ref 根原地更新为搬移后地址
    EXPECT_EQ(std::string(static_cast<GcString*>(got.self)->view()), std::string("view_first"));
}

// ============================================================
// ⑥ recv_awaiter::result（Any）：try_flush 嵌套 compact 后 result.v.p 原地更新
// ============================================================
TEST(Fc4ChannelRoot, RecvResultAnyRootedAcrossTryFlushCompact) {
    auto* raw = make_channel<reflect::Any>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<reflect::Any>*> hold(raw, GcRootScope::Global);
    GcObject* origFirst = nullptr;
    {
        GcRootHandle<GcString*> s1(GcString::make("any_first"), GcRootScope::Global);
        origFirst = static_cast<GcObject*>(s1.get());
        hold.get()->push_buffer(reflect::Any::of_ptr(nullptr, s1.get()));
        GcRootHandle<GcString*> s2(GcString::make("any_second"), GcRootScope::Global);
        hold.get()->push_buffer(reflect::Any::of_ptr(nullptr, s2.get()));
    }
    fillGarbagePages(20000);   // 死页 ⇒ try_flush 窗口内 gc_force_major 触发单次 compact(All)
    RootTask evil = wakeAndCompact();
    hold.get()->receivers_.push_back(evil.h);
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    Channel<reflect::Any>* before = hold.get();
    Optional<reflect::Any>* o = r.await_resume();
    EXPECT_NE(hold.get(), before);
    ASSERT_TRUE(o != nullptr && !o->is_none());
    reflect::Any got = o->unwrap();
    ASSERT_TRUE(got.v.p != nullptr);
    EXPECT_NE(got.v.p, origFirst);    // ★ v.p 被 Ref 根原地更新为搬移后地址
    EXPECT_EQ(std::string(static_cast<GcString*>(got.v.p)->view()), std::string("any_first"));
}

// ============================================================
// ⑦ send_awaiter::value（GC 指针）+ acquire_slot 扩容：扩容的 gc_tryAlloc 触发 GC+compact，
//    Channel 与 value 对象都被搬移；挂起值槽拿到更新后的新地址，内容正确
// ============================================================
TEST(Fc4ChannelRoot, SendValueRootedAcrossAcquireSlotCompact) {
    auto* raw = make_channel<GcString*>(0);   // rendezvous ⇒ sendCap_ = 4
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<GcString*>*> hold(raw, GcRootScope::Global);
    fillGarbagePages(20000);
    hold.get()->sendUsed_ = hold.get()->sendCap_;   // 白盒：下一次 acquire_slot 必走扩容
    GcString* val = GcString::make("value_payload_1d");   // 无外部根：只由 send_awaiter::value 持有
    SendState st;
    const size_t gbase = globalRootCount();
    Channel<GcString*>* before = hold.get();
    auto t = sendSuspendCoro(hold.get(), val, &st);
    armForceGcOnNextAlloc();
    t.resume();   // await_ready false → await_suspend → acquire_slot 扩容 → GC+compact
    disarmForceGc();
    Channel<GcString*>* now = hold.get();
    EXPECT_NE(now, before);           // ★ 扩容的 gc_tryAlloc 确实触发 GC 并搬移 Channel
    ASSERT_FALSE(st.resumed);         // 无接收方 ⇒ 挂起
    ASSERT_FALSE(now->senders_.empty());
    const size_t slot = now->senders_.front().slot;
    EXPECT_EQ(now->sendCap_, size_t(8));   // 4 → 8 扩容完成
    EXPECT_EQ(slot, size_t(4));
    ASSERT_TRUE(now->sendPool_ != nullptr);
    GcString* stored = now->sendPool_->data()[slot];
    EXPECT_NE(stored, val);           // ★ 元素对象被 compact 搬移（不是旧地址）
    ASSERT_TRUE(stored != nullptr);
    EXPECT_EQ(std::string(stored->view()), std::string("value_payload_1d"));
    EXPECT_EQ(globalRootCount(), gbase + 1);   // 只有挂起协程帧内 awaiter::ch 的根
    now->senders_.clear();
    now->sendUsed_ = 0;
    t = RootTask{};                   // 销毁协程帧 ⇒ awaiter::ch 根注销
    EXPECT_EQ(globalRootCount(), gbase);
}

// ============================================================
// ⑧ send_awaiter::value（接口视图）：value.self 被 Ref 根原地更新后写入挂起值槽
// ============================================================
TEST(Fc4ChannelRoot, SendValueIfaceViewRootedAcrossAcquireSlotCompact) {
    auto* raw = make_channel<TestView>(0);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<TestView>*> hold(raw, GcRootScope::Global);
    fillGarbagePages(20000);
    hold.get()->sendUsed_ = hold.get()->sendCap_;
    GcString* str = GcString::make("view_payload_1d");   // 仅由 value.self 持有
    TestView vv{static_cast<GcObject*>(str)};
    SendState st;
    Channel<TestView>* before = hold.get();
    auto t = sendSuspendCoro<TestView>(hold.get(), vv, &st);
    armForceGcOnNextAlloc();
    t.resume();
    disarmForceGc();
    Channel<TestView>* now = hold.get();
    EXPECT_NE(now, before);
    ASSERT_FALSE(st.resumed);
    ASSERT_FALSE(now->senders_.empty());
    const size_t slot = now->senders_.front().slot;
    ASSERT_TRUE(now->sendPool_ != nullptr);
    TestView stored = now->sendPool_->data()[slot];
    ASSERT_TRUE(stored.self != nullptr);
    EXPECT_NE(stored.self, static_cast<GcObject*>(str));   // ★ self 被更新为新地址
    EXPECT_EQ(std::string(static_cast<GcString*>(stored.self)->view()), std::string("view_payload_1d"));
    now->senders_.clear();
    now->sendUsed_ = 0;
    t = RootTask{};
}

// ============================================================
// ⑨ send_awaiter::value（Any）：value.v.p 被 Ref 根原地更新后写入挂起值槽
// ============================================================
TEST(Fc4ChannelRoot, SendValueAnyRootedAcrossAcquireSlotCompact) {
    auto* raw = make_channel<reflect::Any>(0);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<reflect::Any>*> hold(raw, GcRootScope::Global);
    fillGarbagePages(20000);
    hold.get()->sendUsed_ = hold.get()->sendCap_;
    GcString* str = GcString::make("any_payload_1d");    // 仅由 value.v.p 持有
    reflect::Any av = reflect::Any::of_ptr(nullptr, str);
    SendState st;
    Channel<reflect::Any>* before = hold.get();
    auto t = sendSuspendCoro<reflect::Any>(hold.get(), av, &st);
    armForceGcOnNextAlloc();
    t.resume();
    disarmForceGc();
    Channel<reflect::Any>* now = hold.get();
    EXPECT_NE(now, before);
    ASSERT_FALSE(st.resumed);
    ASSERT_FALSE(now->senders_.empty());
    const size_t slot = now->senders_.front().slot;
    ASSERT_TRUE(now->sendPool_ != nullptr);
    reflect::Any stored = now->sendPool_->data()[slot];
    ASSERT_TRUE(stored.v.p != nullptr);
    EXPECT_NE(stored.v.p, static_cast<GcObject*>(str));   // ★ v.p 被更新为新地址
    EXPECT_EQ(std::string(static_cast<GcString*>(stored.v.p)->view()), std::string("any_payload_1d"));
    now->senders_.clear();
    now->sendUsed_ = 0;
    t = RootTask{};
}

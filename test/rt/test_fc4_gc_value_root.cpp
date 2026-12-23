// ============================================================
// test/rt/test_fc4_gc_value_root.cpp — FC4-3 Part B：值类型内含 GC 指针的残留根边界
//
// 覆盖：
//   ① task.h detail 形参根判据泛化（GcPtrLayout<T>::count>0 的值类型，多偏移逐个登记）：
//      协程参数为 TwoGcValue{tag, s, o}，创建后不 resume → compact 搬移两对象 →
//      paramRoots_ 两个槽都指向新地址，resume 后两字段内容正确；帧销毁后无残留根。
//   ② ChannelBuf<T>::desc 多偏移 + recv_awaiter::result 多偏移根：channel<TwoGcValue>
//      缓冲两个值（各自两个字符串，GC 前仅由 ChannelBuf 持有）→ try_flush 内嵌套
//      gc_force_major() 触发 compact → 两值四个字符串都被扫描/搬移且更新；接收端两个
//      字段都指向新地址、内容正确。
//   ③ send_awaiter::value 多偏移根：rendezvous channel send 的 acquire_slot 扩容
//      gc_tryAlloc 触发 compact → sendPool_ 槽位中两个字段都被 RootFrame 原地更新为
//      新地址且内容正确。
//   ④ Optional<TwoGcValue> / Array<TwoGcValue> 同源多偏移 desc：compact 后两个字段
//      都被扫描/更新。
//   ⑤ 元组/record 事实核对：TupleN*/record 是 GcObject 派生的堆指针 ⇒ 走既有
//      GC 指针分支（静态断言）；Error 的 GcPtrLayout 特化（6 偏移）静态核对。
//
// ⚠️ 必须按「types.h → 定义 TwoGcValue → 特化 GcPtrLayout → include channel/task」
//   顺序，保证特化在模板实例化点可见（参照 test_fc4_coro_param_root.cpp 的包含纪律）。
// ============================================================
#include "types.h"

#include <cstddef>
#include <cstdint>

struct TwoGcValue {
    int32_t tag;
    aura_rt::GcString* s;
    aura_rt::GcObject* o;
};
static_assert(offsetof(TwoGcValue, s) != offsetof(TwoGcValue, o), "TwoGcValue fields must differ");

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
#include "builtin/string.h"
#include "builtin/optional.h"
#include "builtin/array.h"
#include "builtin/tuple.h"
#include "framework/test_framework.h"

#include <coroutine>
#include <string>
#include <utility>

using namespace aura_rt;

namespace {

// ---- 根容器观测（只读公开成员；同 test_fc4_channel_root.cpp）----
size_t threadRootCount() {
    GcHeap::ThreadRootList* list = GcHeap::instance().ensureThreadRootList();
    size_t n = 0;
    for (GcRootHandleBase* r = list->head; r; r = r->next_) ++n;
    return n;
}

void settleForCompact() { gc_force_major(); }
void compactAllNow() { GcHeap::instance().compact(GcHeap::CompactScope::All); }

void fillGarbagePages(int n) {
    for (int i = 0; i < n; ++i) {
        GcString* g = GcString::make("fc4_3_value_garbage_pad_xxxxxxxxxxxx");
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

// ---- 最小手写协程（无 promise 形参根：让 send_awaiter::value 成为唯一根；同 channel_root）----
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

struct SendState { bool resumed = false; };

template <typename T>
RootTask sendSuspendCoro(Channel<T>* c, T v, SendState* st) {
    co_await c->send(std::move(v));
    st->resumed = true;
    co_return;
}

int g_wakeCounter = 0;
RootTask wakeAndCompact() {
    ++g_wakeCounter;
    gc_force_major();
    co_return;
}
RootTask wakeOnly() {
    ++g_wakeCounter;
    co_return;
}

// ---- 测试用 record（仅用于「record 是堆指针」静态断言）----
struct ProbeRec : GcObject {
    GcString* name = nullptr;
};

// ---- 协程参数根观察 ----
bool         g_twoRan = false;
GcString*    g_twoS = nullptr;
GcString*    g_twoO = nullptr;
GcObject**   g_twoSlotS = nullptr;
GcObject**   g_twoSlotO = nullptr;

task<void> coroTakeTwoGcValue(TwoGcValue v) {
    g_twoRan = true;
    g_twoSlotS = reinterpret_cast<GcObject**>(&v.s);
    g_twoSlotO = reinterpret_cast<GcObject**>(&v.o);
    g_twoS = v.s;
    g_twoO = static_cast<GcString*>(v.o);
    co_return;
}

} // namespace

// ============================================================
// ① 泛型多偏移形参根：TwoGcValue 的两个 GC 字段都被登记并随 compact 更新
// ============================================================
TEST(Fc4GcValueRoot, PromiseParamTwoGcFieldsUpdatedBeforeFirstResume) {
    GcString* sRaw = GcString::make("two_param_s");
    GcString* oRaw = GcString::make("two_param_o");
    ASSERT_TRUE(sRaw != nullptr);
    ASSERT_TRUE(oRaw != nullptr);
    GcWeakHandle<GcString> weakS(sRaw);
    GcWeakHandle<GcString> weakO(oRaw);

    task<void> t = coroTakeTwoGcValue(TwoGcValue{7, sRaw, static_cast<GcObject*>(oRaw)});
    auto& pr = t.handle().promise();
    ASSERT_TRUE(pr.paramRoots_.has_value());
    ASSERT_EQ(pr.paramRoots_->count(), 2u);          // 两个偏移槽都登记（不是只登记第 0 个）
    ASSERT_TRUE(*pr.paramRoots_->slot(0) == static_cast<GcObject*>(sRaw));
    ASSERT_TRUE(*pr.paramRoots_->slot(1) == static_cast<GcObject*>(oRaw));
    EXPECT_FALSE(g_twoRan);

    settleForCompact();
    GcObject* preS = *pr.paramRoots_->slot(0);
    GcObject* preO = *pr.paramRoots_->slot(1);
    compactAllNow();
    GcObject* newS = *pr.paramRoots_->slot(0);
    GcObject* newO = *pr.paramRoots_->slot(1);
    ASSERT_TRUE(newS != nullptr);
    ASSERT_TRUE(newO != nullptr);
    EXPECT_NE(newS, preS);                           // ★ 两个对象都真实搬移
    EXPECT_NE(newO, preO);
    ASSERT_TRUE(weakS.valid());
    ASSERT_TRUE(weakO.valid());
    EXPECT_EQ(newS, static_cast<GcObject*>(weakS.get()));   // ★ 两槽都指向新地址
    EXPECT_EQ(newO, static_cast<GcObject*>(weakO.get()));

    t.handle().resume();
    EXPECT_TRUE(t.handle().done());
    EXPECT_TRUE(g_twoRan);
    EXPECT_EQ(g_twoSlotS, pr.paramRoots_->slot(0));  // promise ctor 的 &arg.s == body 内 &v.s
    EXPECT_EQ(g_twoSlotO, pr.paramRoots_->slot(1));
    ASSERT_TRUE(g_twoS != nullptr);
    ASSERT_TRUE(g_twoO != nullptr);
    EXPECT_EQ(static_cast<GcObject*>(g_twoS), newS);
    EXPECT_EQ(static_cast<GcObject*>(g_twoO), newO);
    EXPECT_EQ(std::string(g_twoS->view()), std::string("two_param_s"));
    EXPECT_EQ(std::string(g_twoO->view()), std::string("two_param_o"));

    t = task<void>();                                // 销毁帧 ⇒ paramRoots_ 摘链
    gc_force_major();
    EXPECT_FALSE(weakS.valid());                     // ★ 无残留根
    EXPECT_FALSE(weakO.valid());
}

// ============================================================
// ② ChannelBuf<TwoGcValue> 多偏移 desc + recv_awaiter::result 多偏移根
// ============================================================
TEST(Fc4GcValueRoot, ChannelBufAndRecvResultTwoGcFieldsSurviveCompact) {
    auto* raw = make_channel<TwoGcValue>(2);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<TwoGcValue>*> hold(raw, GcRootScope::Global);
    GcObject* origS1 = nullptr; GcObject* origO1 = nullptr;
    GcObject* origS2 = nullptr; GcObject* origO2 = nullptr;
    {
        // 字符串仅在 push_buffer 后由 ChannelBuf 元素持有（不保留外部根）
        GcRootHandle<GcString*> s1(GcString::make("cbuf_s1"), GcRootScope::Global);
        GcRootHandle<GcString*> o1(GcString::make("cbuf_o1"), GcRootScope::Global);
        GcRootHandle<GcString*> s2(GcString::make("cbuf_s2"), GcRootScope::Global);
        GcRootHandle<GcString*> o2(GcString::make("cbuf_o2"), GcRootScope::Global);
        origS1 = static_cast<GcObject*>(s1.get()); origO1 = static_cast<GcObject*>(o1.get());
        origS2 = static_cast<GcObject*>(s2.get()); origO2 = static_cast<GcObject*>(o2.get());
        hold.get()->push_buffer(TwoGcValue{11, s1.get(), static_cast<GcObject*>(o1.get())});
        hold.get()->push_buffer(TwoGcValue{22, s2.get(), static_cast<GcObject*>(o2.get())});
    }
    fillGarbagePages(20000);   // 死页 ⇒ 下面的 gc_force_major 触发单次 compact(All)
    RootTask evil = wakeAndCompact();
    hold.get()->receivers_.push_back(evil.h);
    auto r = hold.get()->receive();
    ASSERT_TRUE(r.await_ready());
    Channel<TwoGcValue>* before = hold.get();
    const size_t tbase = threadRootCount();
    Optional<TwoGcValue>* o1 = r.await_resume();   // pop 'first' → result 根化 → try_flush 嵌套 compact
    EXPECT_NE(hold.get(), before);      // ★ Channel 被搬移
    EXPECT_EQ(threadRootCount(), tbase);   // result RootFrame 已析构，无泄漏
    ASSERT_TRUE(o1 != nullptr && !o1->is_none());
    TwoGcValue v1 = o1->unwrap();
    ASSERT_TRUE(v1.s != nullptr && v1.o != nullptr);
    EXPECT_NE(static_cast<GcObject*>(v1.s), origS1);   // ★ 两个字段都被更新（不是只更新第 0 个）
    EXPECT_NE(v1.o, origO1);
    EXPECT_EQ(std::string(v1.s->view()), std::string("cbuf_s1"));
    EXPECT_EQ(std::string(static_cast<GcString*>(v1.o)->view()), std::string("cbuf_o1"));

    // 第二个元素仅由 ChannelBuf 持有跨过 compact：其两字段也必须被扫描/更新
    auto r2 = hold.get()->receive();
    ASSERT_TRUE(r2.await_ready());
    Optional<TwoGcValue>* o2 = r2.await_resume();
    ASSERT_TRUE(o2 != nullptr && !o2->is_none());
    TwoGcValue v2 = o2->unwrap();
    ASSERT_TRUE(v2.s != nullptr && v2.o != nullptr);
    EXPECT_NE(static_cast<GcObject*>(v2.s), origS2);
    EXPECT_NE(v2.o, origO2);
    EXPECT_EQ(std::string(v2.s->view()), std::string("cbuf_s2"));
    EXPECT_EQ(std::string(static_cast<GcString*>(v2.o)->view()), std::string("cbuf_o2"));
}

// ============================================================
// ③ send_awaiter::value 多偏移根：acquire_slot 扩容触发 compact 后 sendPool_ 两字段更新
// ============================================================
TEST(Fc4GcValueRoot, SendValueTwoGcFieldsRootedAcrossAcquireSlotCompact) {
    auto* raw = make_channel<TwoGcValue>(0);   // rendezvous ⇒ sendCap_ = 4
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<TwoGcValue>*> hold(raw, GcRootScope::Global);
    fillGarbagePages(20000);
    hold.get()->sendUsed_ = hold.get()->sendCap_;   // 白盒：下一次 acquire_slot 必走扩容
    GcString* s = GcString::make("send_s_1c");
    GcString* o = GcString::make("send_o_1c");
    ASSERT_TRUE(s != nullptr && o != nullptr);
    TwoGcValue val{33, s, static_cast<GcObject*>(o)};
    SendState st;
    Channel<TwoGcValue>* before = hold.get();
    auto t = sendSuspendCoro<TwoGcValue>(hold.get(), val, &st);
    armForceGcOnNextAlloc();
    t.resume();   // await_ready false → await_suspend → value 两偏移 RootFrame → acquire_slot 扩容 → GC+compact
    disarmForceGc();
    Channel<TwoGcValue>* now = hold.get();
    EXPECT_NE(now, before);           // ★ 扩容的 gc_tryAlloc 确实触发 GC 并搬移 Channel
    ASSERT_FALSE(st.resumed);         // 无接收方 ⇒ 挂起
    ASSERT_FALSE(now->senders_.empty());
    const size_t slot = now->senders_.front().slot;
    EXPECT_EQ(now->sendCap_, size_t(8));   // 4 → 8 扩容完成
    ASSERT_TRUE(now->sendPool_ != nullptr);
    TwoGcValue stored = now->sendPool_->data()[slot];
    ASSERT_TRUE(stored.s != nullptr && stored.o != nullptr);
    EXPECT_NE(static_cast<GcObject*>(stored.s), static_cast<GcObject*>(s));   // ★ 两字段都已搬移
    EXPECT_NE(stored.o, static_cast<GcObject*>(o));
    EXPECT_EQ(std::string(stored.s->view()), std::string("send_s_1c"));
    EXPECT_EQ(std::string(static_cast<GcString*>(stored.o)->view()), std::string("send_o_1c"));
    now->senders_.clear();
    now->sendUsed_ = 0;
    t = RootTask{};                   // 销毁帧 ⇒ awaiter::ch 根注销
}

// ============================================================
// ④ Optional<TwoGcValue> 与 Array<TwoGcValue>：同源多偏移 desc
// ============================================================
TEST(Fc4GcValueRoot, OptionalAndArrayTwoGcValueDescScanAllOffsets) {
    GcObject* origS = nullptr;
    GcObject* origO = nullptr;
    GcObject* origAS = nullptr;
    GcObject* origAO = nullptr;
    GcRootHandle<Optional<TwoGcValue>*> optH(nullptr, GcRootScope::Global);
    GcRootHandle<Array<TwoGcValue>*> arrH(nullptr, GcRootScope::Global);
    {
        GcRootHandle<GcString*> s(GcString::make("opt_array_s"), GcRootScope::Global);
        GcRootHandle<GcString*> o(GcString::make("opt_array_o"), GcRootScope::Global);
        GcRootHandle<GcString*> as(GcString::make("array_s"), GcRootScope::Global);
        GcRootHandle<GcString*> ao(GcString::make("array_o"), GcRootScope::Global);
        origS = static_cast<GcObject*>(s.get()); origO = static_cast<GcObject*>(o.get());
        origAS = static_cast<GcObject*>(as.get()); origAO = static_cast<GcObject*>(ao.get());
        optH.set(make_optional(TwoGcValue{44, s.get(), static_cast<GcObject*>(o.get())}));
        auto* arr = Array<TwoGcValue>::make(1);
        arrH.set(arr);
        arrH.get()->append(TwoGcValue{55, as.get(), static_cast<GcObject*>(ao.get())});
    }
    fillGarbagePages(20000);
    settleForCompact();
    compactAllNow();
    ASSERT_TRUE(optH.get() != nullptr);
    TwoGcValue ov = optH.get()->unwrap();
    ASSERT_TRUE(ov.s != nullptr && ov.o != nullptr);
    EXPECT_NE(static_cast<GcObject*>(ov.s), origS);   // Optional desc 两个偏移都被扫描/更新
    EXPECT_NE(ov.o, origO);
    EXPECT_EQ(std::string(ov.s->view()), std::string("opt_array_s"));
    EXPECT_EQ(std::string(static_cast<GcString*>(ov.o)->view()), std::string("opt_array_o"));
    ASSERT_TRUE(arrH.get() != nullptr);
    ASSERT_EQ(arrH.get()->len(), 1);
    TwoGcValue av = (*arrH.get())[0];
    ASSERT_TRUE(av.s != nullptr && av.o != nullptr);
    EXPECT_NE(static_cast<GcObject*>(av.s), origAS);  // ArrayChunk desc 两个偏移都被扫描/更新
    EXPECT_NE(av.o, origAO);
    EXPECT_EQ(std::string(av.s->view()), std::string("array_s"));
    EXPECT_EQ(std::string(static_cast<GcString*>(av.o)->view()), std::string("array_o"));
}

// ============================================================
// ⑤ 元组 / record / Error 事实核对（静态）
// ============================================================
TEST(Fc4GcValueRoot, TupleRecordErrorTraitsStaticFacts) {
    // TupleN*/record 是 GcObject 派生的堆指针 ⇒ 走既有 GC 指针形参分支（非新值类型分支）
    static_assert(std::is_base_of_v<GcObject, Tuple2<int32_t, GcString*>>);
    static_assert(detail::isCoroutineParamGcPtr<Tuple2<int32_t, GcString*>*>());
    static_assert(detail::isCoroutineParamGcPtr<ProbeRec*>());
    static_assert(!detail::isCoroutineParamGcValue<Tuple2<int32_t, GcString*>*>());
    static_assert(!detail::isCoroutineParamGcValue<ProbeRec*>());
    // TwoGcValue 值类型走新分支（2 个偏移），不是指针/视图/Any
    static_assert(!detail::isCoroutineParamGcPtr<TwoGcValue>());
    static_assert(detail::isCoroutineParamGcValue<TwoGcValue>());
    // Error 的 GcPtrLayout 特化：6 个 GC 字段（与 types.h 布局护栏同值）
    static_assert(GcPtrLayout<Error>::count == 6);
    static_assert(GcPtrLayout<Error>::offsets()[0] == 16);   // kind
    static_assert(GcPtrLayout<Error>::offsets()[1] == 24);   // message
    static_assert(GcPtrLayout<Error>::offsets()[2] == 32);   // extra
    static_assert(GcPtrLayout<Error>::offsets()[3] == 40);   // file
    static_assert(GcPtrLayout<Error>::offsets()[4] == 56);   // stack
    static_assert(GcPtrLayout<Error>::offsets()[5] == 64);   // path
    EXPECT_TRUE(true);
}

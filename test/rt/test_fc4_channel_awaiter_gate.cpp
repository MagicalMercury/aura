// ============================================================
// test/rt/test_fc4_channel_awaiter_gate.cpp — FC4-1a N-01 Gate 正控探针
//
// 依据：plan/fc4_fix_plan.md §2.5 N-01「FC4-1a Gate 流程」；scripts/fc4_1a_brief.md 任务 A。
// 目的：在修改 runtime/builtin/channel.h 的 send_awaiter/recv_awaiter 之前，独立证明
//   GcRootHandle<Channel<T>*> 作为 awaiter 成员/值被拷贝、移动进协程帧时：
//   1) 不重复注册根；源析构不误注销目标根（根容器计数 + 成员关系 + 行为）；
//   2) 移动后 get() 仍有效；compact 后读到新地址、Channel 仍可用；
//   3) channel<int> 与 channel<string> 两形态均覆盖；
//   4) 最小真实协程形态（awaiter 临时量在协程帧内跨挂起存活）挂起 → GC compact →
//      恢复 → 销毁，不崩、根计数不泄漏。
//
// 根作用域选择：Global。Global 根容器有锁（gc.h:676-677）、注册/注销线程无关
//   （roots.cpp:149-160）；而 ThreadLocal 根链挂在构造线程的 tl_roots_（roots.cpp:31-52），
//   moveRootNode/unregisterRootThreadLocal 用「当前线程」的链表操作节点。本文件对
//   ThreadLocal 也做拷贝/移动计数对照（仅作机制验证，不作为 awaiter 作用域）。
//
// 紧凑搬运证据：与 test/rt/test_enum_gc.cpp 同口径——
//   settleForCompact() = gc_force_major() 取得「全进程 TLAB 已 flush」的静止窗口
//     （safepoint.cpp:323-369）；
//   compactAllNow() = 直接 compact(CompactScope::All)（compact.cpp:141-160 会把全部
//     存活小页对象搬到本次新分配的页；测试在调用前后各取一次 handle.get()，断言地址
//     不同以证明搬运确实发生，非假通过）。注意不能拿「两次 forceCompactAll 之后」的
//     地址对比：allocPage 可能复用上一轮释放的页，地址会回到原值。
// ============================================================
#include "builtin/channel.h"          // Channel<T> / make_channel（含 gc/gc.h 的 GcRootHandle）
#include "framework/test_framework.h"

#include <coroutine>
#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

using namespace aura_rt;

namespace {

// ---- 根容器观测（只读公开成员 globalRoots_ / globalRoots_m_ / tl_roots_ 链）----
size_t globalRootCount() {
    GcHeap& heap = GcHeap::instance();
    std::lock_guard<std::mutex> lk(heap.globalRoots_m_);
    return heap.globalRoots_.size();
}

bool globalRootContains(GcObject** slot) {
    GcHeap& heap = GcHeap::instance();
    std::lock_guard<std::mutex> lk(heap.globalRoots_m_);
    for (GcObject** p : heap.globalRoots_) {
        if (p == slot) return true;
    }
    return false;
}

size_t threadRootCount() {
    GcHeap::ThreadRootList* list = GcHeap::instance().ensureThreadRootList();
    size_t n = 0;
    for (GcRootHandleBase* r = list->head; r; r = r->next_) ++n;
    return n;
}

bool threadRootContains(const GcRootHandleBase* node) {
    GcHeap::ThreadRootList* list = GcHeap::instance().ensureThreadRootList();
    for (GcRootHandleBase* r = list->head; r; r = r->next_) {
        if (r == node) return true;
    }
    return false;
}

template <typename T>
const GcRootHandleBase* asBase(const GcRootHandle<T>& h) {
    return static_cast<const GcRootHandleBase*>(&h);
}

// 取得「全进程 TLAB 已 flush」的静止窗口（gc_force_major 自身 flush / 走 STW 让所有 mutator flush）。
void settleForCompact() {
    gc_force_major();
}

// 在静止窗口内执行一次 CompactScope::All 搬运（调用方在前后取 handle.get() 对比）。
void compactAllNow() {
    GcHeap::instance().compact(GcHeap::CompactScope::All);
}

// ============================================================
// 最小协程类型（hand-written promise）：仅用于把 awaiter 临时量放进协程帧，
// 模拟 `co_await ch->send(v)` / `co_await ch->receive()` 的帧内生命周期。
// ============================================================
struct GateTask {
    struct promise_type {
        GateTask get_return_object() {
            return GateTask{std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
    };

    std::coroutine_handle<promise_type> h{};
    GateTask() = default;
    explicit GateTask(std::coroutine_handle<promise_type> hh) : h(hh) {}
    GateTask(GateTask&& o) noexcept : h(o.h) { o.h = nullptr; }
    GateTask& operator=(GateTask&& o) noexcept {
        if (this != &o) {
            if (h) h.destroy();
            h = o.h;
            o.h = nullptr;
        }
        return *this;
    }
    GateTask(const GateTask&) = delete;
    GateTask& operator=(const GateTask&) = delete;
    ~GateTask() {
        if (h) h.destroy();
    }

    void resume() {
        if (h && !h.done()) h.resume();
    }
    bool done() const { return !h || h.done(); }
};

// 持 GcRootHandle<Channel<T>*> 的 awaiter（形状对齐 channel.h 的 send_awaiter/recv_awaiter）。
// 挂起期间 awaiter 对象本身住在协程帧里；await_suspend 把自身句柄的地址暴露给测试，
// 恢复后 await_resume 经 ch.get() 取最新 Channel 地址并做一次同步 send。
template <typename T>
struct RootedGateAwaiter {
    struct State {
        std::coroutine_handle<> handle{};
        const GcRootHandle<Channel<T>*>* root = nullptr;
        Channel<T>* addrAfterResume = nullptr;
        bool sentOk = false;
    };

    GcRootHandle<Channel<T>*> ch;
    T value;
    State* state;

    RootedGateAwaiter(Channel<T>* c, T v, State* s)
        : ch(c, GcRootScope::Global), value(std::move(v)), state(s) {}

    bool await_ready() const noexcept { return false; }
    bool await_suspend(std::coroutine_handle<> h) noexcept {
        state->handle = h;
        state->root = &ch;
        return true;                    // 挂起：awaiter 留在协程帧
    }
    void await_resume() {
        state->addrAfterResume = ch.get();      // 根句柄跨挂起存活 → 读到 compact 后的新地址
        if constexpr (std::is_same_v<T, GcString*>) {
            // 字符串在 compact 后重建（挂起前的原始 value 不跨 compact 使用，避免引入
            // 第二个变量：send_awaiter::value 自身的根化问题不在本 Gate 范围）。
            GcRootHandle<GcString*> fresh(GcString::make("gate_coro_string"), GcRootScope::Global);
            auto a = ch.get()->send(fresh.get());
            state->sentOk = a.await_ready();
        } else {
            auto a = ch.get()->send(std::move(value));
            state->sentOk = a.await_ready();
        }
    }
};

GateTask gateCoroSendInt(Channel<int>* chParam, RootedGateAwaiter<int>::State* st) {
    // 对齐生成代码：协程体入口把 GC 指针形参登记进当前帧根表（RootFrame）
    RootFrame rf;
    rf.add(reinterpret_cast<GcObject**>(&chParam));
    co_await RootedGateAwaiter<int>(chParam, 5, st);
    co_return;
}

GateTask gateCoroSendString(Channel<GcString*>* chParam,
                            RootedGateAwaiter<GcString*>::State* st) {
    RootFrame rf;
    rf.add(reinterpret_cast<GcObject**>(&chParam));
    co_await RootedGateAwaiter<GcString*>(chParam, nullptr, st);
    co_return;
}

} // namespace

// ============================================================
// ① Global：拷贝/移动不重复注册根；源析构不误注销目标根
// ============================================================
TEST(Fc4ChannelAwaiterGate, GlobalRootHandleCopyMoveDoesNotDuplicateOrLeakRoot) {
    Channel<int>* ch = make_channel<int>(1);           // 首次 GC 分配会懒建 OOM 错误串的全局根
    ASSERT_TRUE(ch != nullptr);
    const size_t base = globalRootCount();             // 基线在分配之后取（排除懒初始化根）

    std::optional<GcRootHandle<Channel<int>*>> target;
    {
        GcRootHandle<Channel<int>*> src(ch, GcRootScope::Global);
        EXPECT_EQ(globalRootCount(), base + 1);
        EXPECT_TRUE(globalRootContains(src.ptr_ref_));

        target.emplace(std::move(src));                 // 移动构造：根注册原位接管（不新增）
        EXPECT_EQ(globalRootCount(), base + 1);         // ★ 不重复注册
        EXPECT_TRUE(globalRootContains(target->ptr_ref_));
        EXPECT_FALSE(globalRootContains(src.ptr_ref_)); // 源已移交
        EXPECT_EQ(target->get(), ch);

        {
            GcRootHandle<Channel<int>*> copy(*target);  // 拷贝构造：独立注册
            EXPECT_EQ(globalRootCount(), base + 2);
            EXPECT_TRUE(globalRootContains(copy.ptr_ref_));
            EXPECT_TRUE(copy.ptr_ref_ != target->ptr_ref_);
            EXPECT_EQ(copy.get(), ch);
        }
        EXPECT_EQ(globalRootCount(), base + 1);         // 拷贝析构只注销自己
        EXPECT_TRUE(globalRootContains(target->ptr_ref_));
    } // src 析构（Moved）：不得注销 target 的根

    EXPECT_EQ(globalRootCount(), base + 1);
    EXPECT_TRUE(globalRootContains(target->ptr_ref_));
    EXPECT_EQ(target->get(), ch);                       // 源析构后目标仍有效

    target.reset();
    EXPECT_EQ(globalRootCount(), base);                 // 目标析构 → 计数归位、无残留
}

// ============================================================
// ② Global：compact(All) 搬移 Channel<int> 后，handle 读到新地址且 Channel 仍可用
// ============================================================
TEST(Fc4ChannelAwaiterGate, GlobalHandleReadsNewChannelAddressAfterCompactInt) {
    Channel<int>* raw = make_channel<int>(2);
    ASSERT_TRUE(raw != nullptr);
    const size_t base = globalRootCount();
    GcRootHandle<Channel<int>*> hold(raw, GcRootScope::Global);
    ASSERT_TRUE(hold.get() != nullptr);
    EXPECT_EQ(globalRootCount(), base + 1);

    settleForCompact();
    Channel<int>* before = hold.get();
    compactAllNow();
    Channel<int>* after = hold.get();
    // ★ 紧凑搬运确实发生的证据：直接 compact(All) 前后地址不同
    EXPECT_NE(after, nullptr);
    EXPECT_NE(after, before);
    EXPECT_TRUE(globalRootContains(hold.ptr_ref_));

    // Channel 仍可用：经根句柄取到的新地址做同步 send/receive
    auto s = after->send(42);
    EXPECT_TRUE(s.await_ready());
    auto r = after->receive();
    ASSERT_TRUE(r.await_ready());
    Optional<int>* o = r.await_resume();
    ASSERT_TRUE(o != nullptr);
    EXPECT_FALSE(o->is_none());
    EXPECT_EQ(o->unwrap(), 42);

    // 再搬一次：同一句柄继续跟随新地址
    settleForCompact();
    Channel<int>* secondBefore = hold.get();
    compactAllNow();
    EXPECT_NE(hold.get(), secondBefore);
    EXPECT_EQ(hold.get()->cap_, 2u);
    auto r2 = hold.get()->receive();
    EXPECT_FALSE(r2.await_ready());                    // 缓冲区已空、未关闭（新地址字段有效）
}

// ============================================================
// ③ Global：compact(All) 搬移 Channel<string>（元素区 / 元素）后仍可用
// ============================================================
TEST(Fc4ChannelAwaiterGate, GlobalHandleReadsNewChannelAddressAfterCompactString) {
    Channel<GcString*>* raw = make_channel<GcString*>(4);
    ASSERT_TRUE(raw != nullptr);
    const size_t base = globalRootCount();
    GcRootHandle<Channel<GcString*>*> hold(raw, GcRootScope::Global);
    ASSERT_TRUE(hold.get() != nullptr);
    EXPECT_EQ(globalRootCount(), base + 1);

    // 先把两条字符串放进 channel 缓冲（元素区在 GC 扫描面：Channel::_desc 的 buf_ 字段）。
    // 字符串先造好并根住，避免「先读 hold.get() 再求值分配实参」之间发生 GC 的求值顺序坑。
    {
        GcRootHandle<GcString*> h1(GcString::make("gate_hello"), GcRootScope::Global);
        auto s1 = hold.get()->send(h1.get());
        EXPECT_TRUE(s1.await_ready());
        GcRootHandle<GcString*> h2(GcString::make("gate_world"), GcRootScope::Global);
        auto s2 = hold.get()->send(h2.get());
        EXPECT_TRUE(s2.await_ready());
    }

    settleForCompact();
    Channel<GcString*>* before = hold.get();
    compactAllNow();
    Channel<GcString*>* after = hold.get();
    EXPECT_NE(after, before);                          // ★ 紧凑搬运确实发生
    ASSERT_TRUE(after != nullptr);
    EXPECT_EQ(after->len_, 2u);

    // 缓冲元素随 compact 更新：receive 取到的字符串仍可读
    {
        auto r1 = after->receive();
        ASSERT_TRUE(r1.await_ready());
        Optional<GcString*>* o1 = r1.await_resume();
        ASSERT_TRUE(o1 != nullptr && !o1->is_none());
        GcString* v1 = o1->unwrap();
        ASSERT_TRUE(v1 != nullptr);
        EXPECT_EQ(std::string(v1->view()), std::string("gate_hello"));
        auto r2 = after->receive();
        ASSERT_TRUE(r2.await_ready());
        Optional<GcString*>* o2 = r2.await_resume();
        ASSERT_TRUE(o2 != nullptr && !o2->is_none());
        GcString* v2 = o2->unwrap();
        ASSERT_TRUE(v2 != nullptr);
        EXPECT_EQ(std::string(v2->view()), std::string("gate_world"));
    }

    // compact 之后 channel<string> 仍可经根句柄的新地址继续 send/receive
    {
        GcRootHandle<GcString*> fresh(GcString::make("gate_after"), GcRootScope::Global);
        auto s3 = hold.get()->send(fresh.get());
        EXPECT_TRUE(s3.await_ready());
        auto r3 = hold.get()->receive();
        ASSERT_TRUE(r3.await_ready());
        Optional<GcString*>* o3 = r3.await_resume();
        ASSERT_TRUE(o3 != nullptr && !o3->is_none());
        GcString* v3 = o3->unwrap();
        ASSERT_TRUE(v3 != nullptr);
        EXPECT_EQ(std::string(v3->view()), std::string("gate_after"));
    }
}

// ============================================================
// ④ 移动构造后源析构 → 目标仍被根住：compact 能更新目标、Channel 仍可用
//    （行为面验证「源析构不误注销目标根」，与计数断言互补）
// ============================================================
TEST(Fc4ChannelAwaiterGate, MovedTargetStillTracksCompactAfterSourceDestructed) {
    Channel<int>* raw = make_channel<int>(1);
    ASSERT_TRUE(raw != nullptr);
    const size_t base = globalRootCount();
    std::optional<GcRootHandle<Channel<int>*>> target;
    {
        GcRootHandle<Channel<int>*> src(raw, GcRootScope::Global);
        target.emplace(std::move(src));
    } // 源析构（Moved）：不得注销 target 的根
    EXPECT_EQ(globalRootCount(), base + 1);
    EXPECT_TRUE(globalRootContains(target->ptr_ref_));

    settleForCompact();
    Channel<int>* before = target->get();
    compactAllNow();
    EXPECT_NE(target->get(), before);                  // 若被误注销，compact 不会更新此槽
    {
        // 修后 send/receive 的 awaiter 自身也持 Global 根句柄 ⇒ 限定在此作用域内析构，
        // 之后的根计数断言只反映 target 的根是否归位。
        auto s = target->get()->send(9);
        EXPECT_TRUE(s.await_ready());
        auto r = target->get()->receive();
        ASSERT_TRUE(r.await_ready());
        Optional<int>* o = r.await_resume();
        ASSERT_TRUE(o != nullptr && !o->is_none());
        EXPECT_EQ(o->unwrap(), 9);
    }

    target.reset();
    EXPECT_EQ(globalRootCount(), base);
}

// ============================================================
// ⑤ ThreadLocal 对照：拷贝/移动的根链计数与成员关系（机制验证；不作 awaiter 作用域）
// ============================================================
TEST(Fc4ChannelAwaiterGate, ThreadLocalRootHandleCopyMoveCounts) {
    const size_t base = threadRootCount();
    Channel<int>* ch = make_channel<int>(1);
    ASSERT_TRUE(ch != nullptr);

    std::optional<GcRootHandle<Channel<int>*>> target;
    {
        GcRootHandle<Channel<int>*> src(ch, GcRootScope::ThreadLocal);
        EXPECT_EQ(threadRootCount(), base + 1);
        EXPECT_TRUE(threadRootContains(asBase(src)));

        target.emplace(std::move(src));
        EXPECT_EQ(threadRootCount(), base + 1);        // 移动 = 原位重连，不新增节点
        EXPECT_TRUE(threadRootContains(asBase(*target)));
        EXPECT_FALSE(threadRootContains(asBase(src)));

        {
            GcRootHandle<Channel<int>*> copy(*target);
            EXPECT_EQ(threadRootCount(), base + 2);    // 拷贝 = 独立节点
            EXPECT_TRUE(threadRootContains(asBase(copy)));
            EXPECT_TRUE(asBase(copy) != asBase(*target));
        }
        EXPECT_EQ(threadRootCount(), base + 1);
    } // src（Moved）析构不得摘除 target 节点

    EXPECT_EQ(threadRootCount(), base + 1);
    EXPECT_TRUE(threadRootContains(asBase(*target)));
    target.reset();
    EXPECT_EQ(threadRootCount(), base);
}

// ============================================================
// ⑥ 真实协程形态（int）：awaiter（内含 GcRootHandle）临时量进协程帧 → 挂起 →
//    compact → 恢复 → 销毁，全程不崩、根计数不泄漏、Channel 可继续用
// ============================================================
TEST(Fc4ChannelAwaiterGate, RootedAwaiterInCoroutineFrameSurvivesCompactInt) {
    Channel<int>* raw = make_channel<int>(4);
    ASSERT_TRUE(raw != nullptr);
    const size_t base = globalRootCount();
    {
        GcRootHandle<Channel<int>*> hold(raw, GcRootScope::Global);
        ASSERT_TRUE(hold.get() != nullptr);
        EXPECT_EQ(globalRootCount(), base + 1);

        RootedGateAwaiter<int>::State st;
        {
            GateTask t = gateCoroSendInt(hold.get(), &st);
            t.resume();                                // 跑到 co_await → 挂起
            ASSERT_TRUE(st.root != nullptr);
            ASSERT_TRUE(st.handle != nullptr);
            EXPECT_FALSE(t.done());
            ASSERT_TRUE(st.root->get() != nullptr);
            EXPECT_EQ(globalRootCount(), base + 2);    // hold + 协程帧内 awaiter 的根（各一份）

            settleForCompact();                        // 协程帧挂起期间取得静止窗口
            Channel<int>* before = st.root->get();
            EXPECT_EQ(before, hold.get());
            compactAllNow();                           // 协程挂起期间 compact
            Channel<int>* after = st.root->get();      // 帧内 awaiter 的根槽被更新
            EXPECT_NE(after, before);                  // ★ 紧凑搬运确实发生且根槽更新
            EXPECT_EQ(after, hold.get());              // 与测试侧根句柄读到同一新地址
            EXPECT_EQ(globalRootCount(), base + 2);    // GC 不改变根计数

            st.handle.resume();                        // 恢复：await_resume 经 ch.get() 用新地址
            EXPECT_EQ(st.addrAfterResume, after);
            EXPECT_TRUE(st.sentOk);
            EXPECT_TRUE(t.done());
        } // t 析构：销毁协程帧

        EXPECT_EQ(globalRootCount(), base + 1);        // ★ 无根泄漏：只剩 hold
        auto r = hold.get()->receive();
        ASSERT_TRUE(r.await_ready());
        Optional<int>* o = r.await_resume();
        ASSERT_TRUE(o != nullptr && !o->is_none());
        EXPECT_EQ(o->unwrap(), 5);                     // 值确实进了（新地址的）channel
    }
    EXPECT_EQ(globalRootCount(), base);                // hold 析构后归位
}

// ============================================================
// ⑦ 真实协程形态（string）：channel<string> 的 awaiter 根句柄在协程帧内跨挂起
//    compact 后仍有效
// ============================================================
TEST(Fc4ChannelAwaiterGate, RootedAwaiterInCoroutineFrameSurvivesCompactString) {
    Channel<GcString*>* raw = make_channel<GcString*>(4);
    ASSERT_TRUE(raw != nullptr);
    const size_t base = globalRootCount();
    {
        GcRootHandle<Channel<GcString*>*> hold(raw, GcRootScope::Global);
        ASSERT_TRUE(hold.get() != nullptr);
        EXPECT_EQ(globalRootCount(), base + 1);

        RootedGateAwaiter<GcString*>::State st;
        {
            GateTask t = gateCoroSendString(hold.get(), &st);
            t.resume();                                // 跑到 co_await → 挂起
            ASSERT_TRUE(st.root != nullptr);
            ASSERT_TRUE(st.handle != nullptr);
            EXPECT_EQ(globalRootCount(), base + 2);

            settleForCompact();
            Channel<GcString*>* before = st.root->get();
            compactAllNow();
            Channel<GcString*>* after = st.root->get();
            EXPECT_NE(after, before);                  // ★ compact 搬移 + 帧内根槽更新
            EXPECT_EQ(after, hold.get());
            EXPECT_EQ(globalRootCount(), base + 2);

            st.handle.resume();
            EXPECT_EQ(st.addrAfterResume, after);
            EXPECT_TRUE(st.sentOk);
            EXPECT_TRUE(t.done());
        }
        EXPECT_EQ(globalRootCount(), base + 1);        // ★ 无根泄漏

        auto r = hold.get()->receive();
        ASSERT_TRUE(r.await_ready());
        Optional<GcString*>* o = r.await_resume();
        ASSERT_TRUE(o != nullptr && !o->is_none());
        GcString* v = o->unwrap();
        ASSERT_TRUE(v != nullptr);
        EXPECT_EQ(std::string(v->view()), std::string("gate_coro_string"));
    }
    EXPECT_EQ(globalRootCount(), base);
}

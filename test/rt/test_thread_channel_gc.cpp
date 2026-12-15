// ============================================================
// test/rt/test_thread_channel_gc.cpp — bug-204（2026-12-14）
//   ThreadChannel<T>（Aura 名 sync.Channel<T>）元素区对 GC 可见：
//     · 元素块 = ThreadChannel::buf_（GcObject ptrField → ChannelBuf<T>）；
//     · 元素为 GC 指针（GcString*）时，send → gc_force_major + compact(All) →
//       receive 仍存活且指针随 compact 重写（修前 alive=0 → 0xC0000409）；
//     · 环形缓冲回绕/清槽/顺序、关闭语义、跨线程 FIFO 均保持。
//
//   suite = ThreadChannelGc（--filter=ThreadChannelGc）
//   ⚠️ rt 测试框架不注册 stackRoots（栈不保守扫描）⇒ 用 GcRootHandle 可控丢根，
//      修前行为确定（不是概率触发）。
// ============================================================
#include "framework/test_framework.h"
#include "builtin/thread_channel.h"
#include "builtin/string.h"
#include "gc/gc.h"

#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace aura_rt;

namespace {

// 造一个可回收的 GcString（GcString::make 非 intern，同 test_gc_root_frame）
GcWeakHandle<GcObject>* makeWeak(GcObject* obj) {
    return new GcWeakHandle<GcObject>(obj);
}

} // namespace

// 核心判据：元素在 GC + compact 后仍可达，内容/指针正确。
TEST(ThreadChannelGc, StringElementsSurviveMajorGcAndCompaction) {
    auto* ch = make_thread_channel<GcString*>(4);
    ASSERT_TRUE(ch != nullptr);
    GcRootHandle<ThreadChannel<GcString*>*> chRoot(ch);

    std::vector<std::unique_ptr<GcWeakHandle<GcObject>>> weaks;
    for (int i = 0; i < 3; ++i) {
        std::string text = "b204-test-" + std::to_string(i);
        GcString* s = GcString::make(text.c_str());
        weaks.emplace_back(makeWeak(s));
        {
            GcRootHandle<GcString*> sr(s);
            ch->send(s);
        }
        s = nullptr;   // 丢根：此后只有 ThreadChannel 的 buf_ 引用它
    }

    // 真实 GC + 显式 compact(All) 触发搬运（rt 框架不注册 stackRoots ⇒ 结果确定）
    gc_force_major();
    GcHeap::instance().compact(GcHeap::CompactScope::All);

    for (int i = 0; i < 3; ++i) {
        EXPECT_TRUE(weaks[i]->get() != nullptr);   // 修前这里 alive=0/3
    }
    for (int i = 0; i < 3; ++i) {
        auto* out = ch->receive();
        ASSERT_TRUE(out != nullptr);
        EXPECT_TRUE(!out->is_none());
        GcString* got = out->unwrap();
        EXPECT_TRUE(got == weaks[i]->get());       // 槽内指针随 compact 重写
        EXPECT_EQ(std::string(got->view()), "b204-test-" + std::to_string(i));
    }
}

// 环形回绕 + 清槽：取走 a（head 前进）→ 送 c（回绕槽 0）→ GC → 顺序仍 b、c，
// 且已取走并丢根的 a 被回收（槽 0 不能残留旧指针）。
TEST(ThreadChannelGc, RingWrapKeepsOrderAndClearsPoppedSlot) {
    auto* ch = make_thread_channel<GcString*>(2);
    ASSERT_TRUE(ch != nullptr);
    GcRootHandle<ThreadChannel<GcString*>*> chRoot(ch);

    auto sendNew = [&](const std::string& text) -> GcString* {
        GcString* s = GcString::make(text);
        {
            GcRootHandle<GcString*> sr(s);
            ch->send(s);
        }
        return s;
    };

    GcString* a = sendNew("b204-a");
    std::unique_ptr<GcWeakHandle<GcObject>> wa(makeWeak(a));
    GcString* b = sendNew("b204-b");
    std::unique_ptr<GcWeakHandle<GcObject>> wb(makeWeak(b));
    a = nullptr;
    b = nullptr;

    auto* o1 = ch->receive();
    ASSERT_TRUE(o1 != nullptr && !o1->is_none());
    EXPECT_EQ(std::string(o1->unwrap()->view()), "b204-a");
    o1 = nullptr;       // Optional 对象丢根（其 value_ 不再保活 a）

    GcString* c = sendNew("b204-c");   // 回绕到槽 0（必须已清空）
    std::unique_ptr<GcWeakHandle<GcObject>> wc(makeWeak(c));
    c = nullptr;

    gc_force_major();
    GcHeap::instance().compact(GcHeap::CompactScope::All);

    EXPECT_TRUE(wa->get() == nullptr);  // 已取走且丢根 ⇒ 回收（清槽生效）
    EXPECT_TRUE(wb->get() != nullptr);
    EXPECT_TRUE(wc->get() != nullptr);

    auto* o2 = ch->receive();
    ASSERT_TRUE(o2 != nullptr && !o2->is_none());
    EXPECT_EQ(std::string(o2->unwrap()->view()), "b204-b");
    EXPECT_TRUE(o2->unwrap() == wb->get());
    auto* o3 = ch->receive();
    ASSERT_TRUE(o3 != nullptr && !o3->is_none());
    EXPECT_EQ(std::string(o3->unwrap()->view()), "b204-c");
    EXPECT_TRUE(o3->unwrap() == wc->get());
}

// 关闭语义回归：关闭后缓冲仍可排空；空 + 关闭 ⇒ receive None；send 抛错。
TEST(ThreadChannelGc, CloseSemanticsPreserved) {
    auto* ch = make_thread_channel<int>(2);
    ASSERT_TRUE(ch != nullptr);
    GcRootHandle<ThreadChannel<int>*> chRoot(ch);

    ch->send(7);
    ch->send(8);
    ch->close();
    auto* o1 = ch->receive();
    ASSERT_TRUE(o1 != nullptr && !o1->is_none());
    EXPECT_EQ(o1->unwrap(), 7);
    auto* o2 = ch->receive();
    ASSERT_TRUE(o2 != nullptr && !o2->is_none());
    EXPECT_EQ(o2->unwrap(), 8);
    auto* o3 = ch->receive();
    ASSERT_TRUE(o3 != nullptr);
    EXPECT_TRUE(o3->is_none());
    EXPECT_TRUE(ch->is_done());

    bool threw = false;
    try {
        ch->send(9);
    } catch (const Error&) {
        threw = true;
    }
    EXPECT_TRUE(threw);
}

// 跨线程 FIFO：cap=2 下生产者/消费者多次阻塞等待（wait 轮询协议回归）。
TEST(ThreadChannelGc, CrossThreadFifoWithBlockingWait) {
    auto* ch = make_thread_channel<int>(2);
    ASSERT_TRUE(ch != nullptr);
    GcRootHandle<ThreadChannel<int>*> chRoot(ch);

    std::thread producer([ch]() mutable {
        auto& gc = GcHeap::instance();
        gc.registerThread(std::this_thread::get_id());
        // 捕获的 ch 也是 C++ 局部副本：若期间 GC compact，需根住它（Ref 模式）
        GcRootHandle<ThreadChannel<int>*> pRoot(ch);
        for (int i = 0; i < 64; ++i) {
            ch->send(i);
        }
        ch->close();
        gc.unregisterThread(std::this_thread::get_id());
    });

    int expect = 0;
    for (;;) {
        auto* out = ch->receive();
        ASSERT_TRUE(out != nullptr);
        if (out->is_none()) break;
        EXPECT_EQ(out->unwrap(), expect);
        ++expect;
    }
    producer.join();
    EXPECT_EQ(expect, 64);
}

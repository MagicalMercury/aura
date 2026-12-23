// ============================================================
// test/rt/test_channel_send_closed.cpp — 批 D（D3，2026-12-14，缺陷 9.11）
//   向已关闭的协程 channel `send` 必须抛 RuntimeError:
//   「send on closed channel」（对齐 ThreadChannel::send 与
//   READMEs/11-concurrency.md:726 的「已关闭时抛 RuntimeError」承诺）。
//
//   入口：`co_await ch->send(v)` 生成的 awaitable 必先经
//   `send_awaiter::await_ready()`（同步成功 / 挂起两分支的共同入口）——
//   本文件直接手调 await_ready 验证抛错，等价于真实协程路径。
//
//   正常面回归：close 幂等、close 后缓冲仍可排空、关闭且空时 receive 不挂起。
// ============================================================
#include "builtin/channel.h"
#include "framework/test_framework.h"
#include <string>

using namespace aura_rt;

namespace {

struct SendOutcome {
    bool threw = false;
    std::string kind;
    std::string message;
};

// 模拟 `co_await ch->send(v)` 的入口（await_ready 第一行即已关闭判定）
SendOutcome sendAwaitReady(Channel<int>* ch, int v) {
    SendOutcome r;
    try {
        (void)ch->send(v).await_ready();
    } catch (const Error& e) {
        r.threw = true;
        r.kind = e.kind ? std::string(e.kind->view()) : std::string();
        r.message = e.message ? std::string(e.message->view()) : std::string();
    } catch (...) {
        r.threw = false;
    }
    return r;
}

} // namespace

TEST(ChannelSendClosed, SendAfterCloseThrowsRuntimeError) {
    auto* ch = make_channel<int>(2);
    ASSERT_TRUE(ch != nullptr);
    ch->close();                              // 已关闭 + 空缓冲

    SendOutcome r = sendAwaitReady(ch, 1);
    EXPECT_TRUE(r.threw);
    EXPECT_EQ(r.kind, std::string("RuntimeError"));
    EXPECT_CONTAINS(r.message, "send on closed channel");
    EXPECT_EQ(ch->len_, 0u);                  // 值没有被静默塞进 buffer
}

TEST(ChannelSendClosed, RendezvousChannelSendAfterCloseThrows) {
    auto* ch = make_channel<int>(0);          // cap=0（rendezvous）同样抛
    ASSERT_TRUE(ch != nullptr);
    ch->close();

    SendOutcome r = sendAwaitReady(ch, 7);
    EXPECT_TRUE(r.threw);
    EXPECT_EQ(r.kind, std::string("RuntimeError"));
    EXPECT_CONTAINS(r.message, "send on closed channel");
}

TEST(ChannelSendClosed, CloseIsIdempotent) {
    auto* ch = make_channel<int>(2);
    ASSERT_TRUE(ch != nullptr);
    ch->close();
    ch->close();                              // 双重 close 不抛
    EXPECT_TRUE(ch->closed_);
}

TEST(ChannelSendClosed, BufferStillDrainsAfterClose) {
    auto* ch = make_channel<int>(2);
    ASSERT_TRUE(ch != nullptr);
    // 先 send 两条（有缓冲空位 → await_ready 同步入队成功），再 close
    EXPECT_TRUE(ch->send(10).await_ready());
    EXPECT_TRUE(ch->send(20).await_ready());
    ch->close();

    // close 后缓冲仍可排空（10 / 20），且排空后 receive 不挂起（await_ready = closed）；
    // N-26：receive 返回 Optional<T>*（排空 some→some→none）
    auto r1 = ch->receive();
    EXPECT_TRUE(r1.await_ready());
    Optional<int>* o1 = r1.await_resume();
    ASSERT_TRUE(o1 != nullptr);
    EXPECT_FALSE(o1->is_none());
    EXPECT_EQ(o1->unwrap(), 10);
    auto r2 = ch->receive();
    EXPECT_TRUE(r2.await_ready());
    Optional<int>* o2 = r2.await_resume();
    ASSERT_TRUE(o2 != nullptr);
    EXPECT_FALSE(o2->is_none());
    EXPECT_EQ(o2->unwrap(), 20);
    auto r3 = ch->receive();                 // 关闭且空 → 不挂起，返回 none
    EXPECT_TRUE(r3.await_ready());
    Optional<int>* o3 = r3.await_resume();
    ASSERT_TRUE(o3 != nullptr);
    EXPECT_TRUE(o3->is_none());
    EXPECT_TRUE(sendAwaitReady(ch, 30).threw);             // 已关闭 → 再 send 必抛
}

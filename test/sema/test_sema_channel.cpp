// ============================================================
// test_sema_channel.cpp — Sema 通道语义单元测试
//
// 覆盖：channel<T> 元素类型标注、sync.Channel<T>、
//       receive/is_none/unwrap、close、for-in、未标注行为
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

using namespace aura_test;

// ============================================================
// channel<T>（协程通道）
// ============================================================
TEST(SemaChannel, AnnotatedSend) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch: channel<int> = channel(10); ch.send(1) }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaChannel, AnnotatedReceive) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch: channel<int> = channel(10); let v = ch.receive() }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaChannel, AnnotatedForIn) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch: channel<int> = channel(10); for v in ch { io.println(str(v)) } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaChannel, AnnotatedClose) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch: channel<int> = channel(10); ch.close() }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaChannel, UnannotatedReceiveErrors) {
    // 元素类型必须显式标注；未标注时 receive 报错
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch = channel(10); let v = ch.receive() }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(SemaChannel, UnannotatedSendErrors) {
    // A4（行为变更）：未标注 + send 报错（与 receive 对齐，元素类型必须显式标注）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch = channel(10); ch.send(1) }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(SemaChannel, UnannotatedForInErrors) {
    // A4（行为变更）：未标注 for-in 报错（与 receive 对齐，元素类型必须显式标注）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch = channel(10); for v in ch { } }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(SemaChannel, UnannotatedConstructErrors) {
    // A4：无标注 channel 构造报错（元素类型必须显式标注，避免裸 Channel* 坏代码）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch = channel(10) }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
}

// ============================================================
// N-26（2026-12-23）：协程 channel.receive() 返回 Optional<T>
// ============================================================
TEST(SemaChannel, CoroChannelReceiveOptionalType) {
    {
        // 标注为 Optional<int> 通过；is_none/unwrap 消费面可用
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {"
            " let ch: channel<int> = channel(10);"
            " let v: Optional<int> = ch.receive();"
            " if v.is_none() { } else { let x = v.unwrap() } }",
            diag);
        EXPECT_FALSE(diag.hasErrors());
    }
    {
        // receive 结果直接当 int 赋值 → 类型不匹配错误
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {"
            " let ch: channel<int> = channel(10);"
            " let v: int = ch.receive() }",
            diag);
        EXPECT_TRUE(diag.hasErrors());
    }
    {
        // 显式 unwrap 后可当 int 参与算术（链式 unwrap 类型正确）
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {"
            " let ch: channel<int> = channel(10);"
            " let x: int = ch.receive().unwrap() + 1 }",
            diag);
        EXPECT_FALSE(diag.hasErrors());
    }
    {
        // str(Optional<int>) 被 Sema 明确拒绝（不得静默输出 true）
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {"
            " let ch: channel<int> = channel(10);"
            " let v = ch.receive(); io.println(str(v)) }",
            diag);
        EXPECT_TRUE(diag.hasErrors());
    }
}

// ============================================================
// sync.Channel<T>（跨线程通道）
// ============================================================
TEST(SemaChannel, SyncChannelAnnotated) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch: sync.Channel<int> = sync.Channel(10); ch.send(1) }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaChannel, SyncChannelUnannotatedReceiveErrors) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch = sync.Channel(10); let v = ch.receive() }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(SemaChannel, SyncChannelUnannotatedSendErrors) {
    // A4：无标注 sync.Channel 的 send 报错（元素类型必须显式标注）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch = sync.Channel(10); ch.send(1) }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(SemaChannel, SyncChannelUnannotatedConstructErrors) {
    // A4：无标注 sync.Channel 构造报错
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) { let ch = sync.Channel(10) }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
}

TEST(SemaChannel, SyncChannelReceiveOptional) {
    // receive 返回 Optional<T>：is_none / unwrap 消费
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {"
        " let ch: sync.Channel<int> = sync.Channel(10);"
        " let v = ch.receive();"
        " if v.is_none() { } else { let x = v.unwrap() } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaChannel, SyncChannelIsDone) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {"
        " let ch: sync.Channel<int> = sync.Channel(10); let b = ch.is_done() }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaChannel, SyncChannelForInInThread) {
    // sync thread 块内 for val in ch 自动展开
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {"
        " let ch: sync.Channel<int> = sync.Channel(10);"
        " sync thread { spawn (ch: sync.Channel<int>, io: Io) { for val in ch { io.println(str(val)) } } } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// bug-135 —— `sync` 块体内「spawn + 阻塞消费」⇒ 必然死锁
//
// 机制：sync 块体内联在调用方协程里（StmtSync.cpp:118-127），块内 spawn 任务
//       要到**块出口**的 wait_all() 才启动（sync_context.h:91-93 / 153-158）
//       ⇒ 块体内直接阻塞等待这些生产者 = 永远等不到。
// 判据两级，缺一不报；消费者写在 spawn 任务体内 / sync thread 块内 / 块内无 spawn
// 的三种写法一律不能报（feature-15 变体 b / c / e）。
// ============================================================
TEST(SemaChannel, SyncBodySpawnPlusChannelBlockingRejected) {
    // 命中必须报错，且消息点明 deadlock

    // ① receive() 形态（bug-135 最小复现）
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {"
            " let ch: sync.Channel<int> = sync.Channel(4);"
            " sync { spawn (ch: sync.Channel<int>) { ch.send(1); ch.close() }"
            " let v = ch.receive() } }",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        bool deadlockMsg = false;
        for (auto& m : diag.errorMessages())
            if (m.find("deadlock") != std::string::npos) deadlockMsg = true;
        EXPECT_TRUE(deadlockMsg);
    }

    // ② for-in 形态（feature-15 harness 的原始形态）
    {
        Aura::DiagnosticEngine diag;
        analyzeSource(
            "fun main(io: Io) {"
            " let ch: sync.Channel<int> = sync.Channel(4);"
            " sync { spawn (ch: sync.Channel<int>) { ch.send(1); ch.close() }"
            " for v in ch { io.println(str(v)) } } }",
            diag);
        EXPECT_TRUE(diag.hasErrors());
        bool deadlockMsg = false;
        for (auto& m : diag.errorMessages())
            if (m.find("deadlock") != std::string::npos) deadlockMsg = true;
        EXPECT_TRUE(deadlockMsg);
    }
}

TEST(SemaChannel, SyncBodyChannelLoopWithoutSpawnAccepted) {
    // 防误报（变体 e）：块内 for-in 但**块内无 spawn**（channel 已在块外填满并 close）⇒ 合法
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {"
        " let ch: sync.Channel<int> = sync.Channel(4);"
        " ch.send(1); ch.close();"
        " sync { for v in ch { io.println(str(v)) } } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaChannel, SpawnTaskBodyChannelLoopAccepted) {
    // 防误报（变体 b）：消费者写在 spawn 任务体内 ⇒ 正确写法（used/5.aura K23 同形）
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "fun main(io: Io) {"
        " let ch: sync.Channel<int> = sync.Channel(4);"
        " sync {"
        " spawn (ch: sync.Channel<int>) { ch.send(1); ch.close() }"
        " spawn (ch: sync.Channel<int>, io: Io) { for v in ch { io.println(str(v)) } } } }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

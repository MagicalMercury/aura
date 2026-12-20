// ============================================================
// test/rt/test_event_loop_iocp.cpp — bug-218 回归（Win32 IOCP 事件循环）
//
// 缺陷：EventLoop::run 旧逻辑只在 ready_.empty() 时 processIocp()；而 `sync { spawn ... }`
//   的 wait_all 每轮 co_await yield_now()（把主协程排回 ready_）⇒ ready_ 恒非空 ⇒ IOCP
//   完成包永远不被消费 ⇒ spawn 任务里的异步 IO 永不恢复（30s deadlock）。
//
// 本用例用最小 C++ 形态复现同一事件循环条件（不依赖 Aura 生成码 / 不注入 sleep）：
//   主任务发起一个 Win32 overlapped ReadFile（关联 IOCP、注册回调），随后只做
//   `co_await yield_now()` 轮转（ready_ 恒非空）直到回调触发（或有界轮数耗尽）。
//   修复前：回调永不触发（completed=false）；修复后：零超时 poll 消费完成包（completed=true）。
//   有界轮数保证即使回归也不会挂死测试进程。
// ============================================================
#ifdef _WIN32

#include "event_loop.h"
#include "win_iocp.h"
#include "task.h"
#include "framework/test_framework.h"

#include <windows.h>

#include <cstdio>
#include <string>

using namespace aura_rt;

namespace {

constexpr int kMaxYieldRounds = 20000;

struct IocpPollState {
    OVERLAPPED ov{};
    char buf[8]{};
    bool completed = false;
    bool failed = false;
    DWORD bytes = 0;
    int yieldRounds = 0;
};

task<void> iocpPollMain(IocpPollState* st) {
    char tmpDir[MAX_PATH] = {};
    const DWORD n = GetTempPathA(MAX_PATH, tmpDir);
    std::string path(tmpDir, n);
    path += "aura_rt_bug218_" + std::to_string(GetCurrentProcessId()) + ".txt";
    {
        FILE* f = nullptr;
        if (fopen_s(&f, path.c_str(), "wb") == 0 && f) {
            std::fwrite("hello", 1, 5, f);
            std::fclose(f);
        }
    }

    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    auto& loop = EventLoop::instance();
    auto& iocp = IoCompletionPort::instance();
    if (h == INVALID_HANDLE_VALUE) {
        st->failed = true;
    } else {
        iocp.start();
        iocp.associate(h, 1);
        loop.incPending();
        iocp.registerCallback(&st->ov, [st](DWORD bytes) {
            st->completed = true;
            st->bytes = bytes;
        });
        // overlapped 读：同步完成或 ERROR_IO_PENDING 都会向 IOCP 投递完成包。
        if (!ReadFile(h, st->buf, 5, nullptr, &st->ov) &&
            GetLastError() != ERROR_IO_PENDING) {
            st->failed = true;
            loop.decPending();
        }
    }

    // ready_ 恒非空：每轮只 yield 自己（bug-218 的触发条件）。
    for (int i = 0; !st->completed && !st->failed && i < kMaxYieldRounds; ++i) {
        st->yieldRounds = i + 1;
        co_await yield_now();
    }

    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    std::remove(path.c_str());
    co_return;
}

} // namespace

TEST(EventLoop, PollsIocpWhileReadyQueueStaysNonEmpty) {
    IocpPollState st;
    task<void> t = iocpPollMain(&st);
    EventLoop::instance().run(t);
    EXPECT_FALSE(st.failed);
    EXPECT_TRUE(st.completed);
    EXPECT_EQ(st.bytes, (DWORD)5);
    // 有界轮数内完成（修复前会耗尽 kMaxYieldRounds 且 completed=false）
    EXPECT_TRUE(st.yieldRounds < kMaxYieldRounds);
}

#endif // _WIN32

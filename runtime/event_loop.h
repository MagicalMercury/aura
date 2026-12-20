#pragma once
// EventLoop — IOCP 感知的协程调度循环
// 替换原 run_event_loop（task.cpp）的一次性 resume。
#include "task.h"
#include <queue>
#include <mutex>
#include <atomic>
#include <condition_variable>

namespace aura_rt {

class EventLoop {
public:
    static EventLoop& instance();

    // 把协程加入就绪队列（IOCP 回调 / FutureAwaiter 使用）
    void schedule(std::coroutine_handle<> cont);

    // 主循环：驱动主协程 + IOCP 轮询
    void run(task<void>& mainTask);

    [[nodiscard]] bool running() const { return running_; }

    // pending 计数（异步 I/O 在途数量）
    void incPending() { ++pending_count_; }
    void decPending() { --pending_count_; }

private:
    void processReady();   // 批量恢复就绪协程
    // bug-218：轮询 IOCP 完成包。timeoutMs=1：ready 为空时阻塞等 1ms（既有行为）；
    //   timeoutMs=0：ready 非空时零超时 poll（消耗在途 I/O 完成包，不饿死 spawn 协程）。
    void processIocp(unsigned timeoutMs);

    std::queue<std::coroutine_handle<>> ready_;
    std::mutex ready_m_;
    std::atomic<bool> running_{false};
    std::atomic<int>  pending_count_{0};

    // ── 批 18：非 IOCP 平台（Linux/macOS）的事件循环等待原语 ──
    // `wait_m_` 只服务「等待/唤醒」这一件事，与 `ready_m_` **分离**：等待谓词里才
    // 短暂取 `ready_m_`，因此不存在「schedule 持 ready_m_ 再取 wait_m_」的反向锁序
    // （schedule 侧也先放 ready_m_ 再 notify）。
    // ⚠️ Windows/IOCP 路径完全不触这两样 ⇒ 默认构建行为逐字不变。
    std::mutex wait_m_;
    std::condition_variable cv_;
};

// ── 保持旧 API 兼容（genMainEntry 不用改）──
void run_event_loop(task<void>& mainTask);

} // namespace aura_rt

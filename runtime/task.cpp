// ============================================================
// aura_rt/task.cpp ─ 协程调度器实现（IOCP 感知事件循环）
// ============================================================

#include "task.h"
#include "gc.h"
#include "types.h"
#include "builtin/string.h"
#ifdef _WIN32
#include "win_iocp.h"
#endif
#include "event_loop.h"
#include <chrono>       // 批 18：非 IOCP 分支的 cv_.wait_for 超时
#include <cstdio>
#include <cstdlib>

namespace aura_rt {

// ──────────── EventLoop 单例 + 实现 ────────────

namespace { EventLoop g_eventLoop; }
EventLoop& EventLoop::instance() { return g_eventLoop; }

namespace detail {
void scheduleOnEventLoop(std::coroutine_handle<> h) {
    try {
        EventLoop::instance().schedule(h);
    } catch (...) {
        // EventLoop::schedule 内 std::queue::push 可能抛 std::bad_alloc。
        // 注：本函数（scheduleOnEventLoop）不抛，故对调用点做 OOM 吞掉是防御性的。
        //     ⚠️ 更正（feature-18 探针 5b，2026-09-28）：C++ **并未**要求 await_suspend 必须 noexcept；
        //     实测 await_suspend 抛异常可被协程体 try/catch 捕获、也可被 unhandled_exception 值化。
        //     但仍须遵守 feature-18 §4.7 的两条约束：C-1（已排程恢复者之后不得再抛）、
        //     C-2（声明 noexcept 的 await_suspend 不得抛 —— 抛即 terminate）。
        // 吞掉后该 continuation 暂时不调度（任务丢弃）——OOM 场景下的降级行为。
        std::fprintf(stderr, "[aura_rt] scheduleOnEventLoop: schedule failed (OOM), coroutine dropped\n");
    }
}
} // namespace detail

void EventLoop::schedule(const std::coroutine_handle<> cont) {
    {
        std::lock_guard<std::mutex> lk(ready_m_);
        ready_.push(cont);
    }
    // 批 18：唤醒可能正在等待的非 IOCP 事件循环。
    // ⚠️ `notify_one()` 必须在 `ready_m_` **释放之后** —— 等待侧的谓词会短暂取
    //   `ready_m_`，若在持锁时通知，被唤醒的线程会在谓词里阻塞到自己释放锁为止
    //   （不至于死锁，但会白等一轮；放外面语义更干净）。
    // 默认（IOCP）构建下没有任何线程 wait 在这个 cv 上 ⇒ 本调用是**空操作**，
    //   产物与修前逐字一致。
    cv_.notify_one();
}

void EventLoop::run(task<void>& mainTask) {
    auto& gc = GcHeap::instance();
    gc.registerThread(std::this_thread::get_id());

#ifdef _WIN32
    IoCompletionPort::instance().start();
#endif

    auto handle = mainTask.handle();
    if (!handle) {
        gc.unregisterThread(std::this_thread::get_id());
        return;
    }

    // 注册协程帧为 GC 栈根（保守扫描），沿用原有逻辑
    void* framePtr = handle.address();
    static constexpr size_t kPageSize = 4096;
    uintptr_t frameAddr = reinterpret_cast<uintptr_t>(framePtr);
    uintptr_t pageEnd = (frameAddr + kPageSize) & ~(static_cast<uintptr_t>(kPageSize) - 1);
    gc.registerStackRoots(framePtr,
                          static_cast<char*>(framePtr) + (pageEnd - frameAddr));

    running_ = true;
    handle.resume();  // initial_suspend → 进入 main 函数体（P4b-2 B5 分派表：链根、无 caller 链 ⇒ **故意保持裸 resume**，见报告 §4 保留项 1）

    // ── 事件循环 ──
    while (running_) {
        // 1. 优先恢复所有就绪协程
        processReady();

        // 2. 主协程完成 → 退出
        if (handle.done()) break;

        // 2.5 阶段 2.2：响应 GC STW（协程全挂起时主线程在 IOCP 轮询不响应——停靠缺口）
        gc.safepoint();

        // 3. I/O 轮询
#ifdef _WIN32
        // bug-218：Win32 下**每轮**都消费 IOCP 完成包——
        //   · ready_ 为空：保留 1ms 阻塞等待（既有行为，避免忙等）；
        //   · ready_ 非空：零超时 poll（`sync { spawn ... }` 的 wait_all 每轮 `yield_now`
        //     把主协程排回 ready_，旧逻辑 `if (ready_.empty())` 下 processIocp 永不执行
        //     ⇒ spawn 任务的异步 IO 完成包不被消费 ⇒ 30s deadlock）。
        {
            bool hasReady = false;
            {
                std::lock_guard<std::mutex> lk(ready_m_);
                hasReady = !ready_.empty();
            }
            processIocp(hasReady ? 0u : 1u);
        }
#else
        // 3. 无就绪协程 + 有待处理 I/O → 轮询 IOCP
        if (ready_.empty()) {
            // ============================================================
            // 批 18：非 IOCP 平台（Linux/macOS）的事件循环等待
            //
            // 修前：这里直接 `break` —— 于是任何「挂起等外部事件」的协程（典型 `io.readln`）
            //   都会立刻掉进下面 bug-144 的 `!handle.done()` FATAL `exit(1)`。
            //   **不是「等待能力缺失」，是必挂。**
            // 现在：等到「有进展」或「确定不可能有进展」再继续。
            //
            // 等待谓词的三条语义（顺序即优先级，缺一不可）：
            //   ① `!ready_.empty()` —— 有就绪协程 ⇒ 立即返回，下一轮 `processReady()` 跑掉；
            //      这是**主唤醒路径**（`schedule()` 里 `cv_.notify_one()` 触发）。
            //   ② `!running_` —— 循环被要求停止 ⇒ 立刻返回让 `while (running_)` 收尾。
            //   ③ `pending_count_ == 0` —— **没有在途 I/O、也没有别的等待者** ⇒ 没人能推进
            //      任何协程 ⇒ 再等就是**永久死锁**。此时返回让 `while` 退出，由下面
            //      bug-144 的 `!handle.done()` 兜底报 FATAL + 非零退出
            //      （「可观测失败」远好于死锁）。🔴 **这一条绝不能删** —— 它是 bug-144
            //      语义在新等待模型下的等价物。
            //   ⚠️ 超时 10ms 只是**兜底**（防止极端情况下永久阻塞，例如某个 awaiter
            //      忘了 `decPending()`），不是主唤醒路径；正常唤醒靠 `cv_.notify_one()`。
            // ============================================================
            std::unique_lock<std::mutex> lk(wait_m_);
            cv_.wait_for(lk, std::chrono::milliseconds(10), [&] {
                std::lock_guard<std::mutex> g(ready_m_);
                return !ready_.empty() || !running_ || pending_count_.load() == 0;
            });
        }
#endif
    }

    running_ = false;
    gc.unregisterStackRoots(framePtr,
                            static_cast<char*>(framePtr) + (pageEnd - frameAddr));
    gc.unregisterThread(std::this_thread::get_id());

    // 🔴 bug-144 根治（2026-12-12）：**退出前必须确认主协程真的完成**。
    //
    //   原实现只查下方的 `has_error_` ⇒ 「所有协程都挂起、主协程未完成」这一状态被当成
    //   正常结束：
    //     · Linux（上方 `break` 分支）⇒ 进程静默 `exit(0)`、零输出 ⇒ **CI 假绿**；
    //     · Windows ⇒ 卡在 `processIocp()` 永久等待（可观测死锁，但用户只能看到「卡住」）。
    //   现在：未完成 ⇒ 诊断到 stderr + **非零退出**，两侧都变成可观测失败。
    //
    //   注：协程体内抛异常时 `unhandled_exception` 会捕获并使协程正常走到 final ⇒ done()=true
    //   ⇒ 不会误判；真正的异常报告由下方 `has_error_` 分支负责。
    if (!handle.done()) {
        std::fflush(stdout);
        std::fprintf(stderr,
            "[aura_rt] FATAL: event loop exited while the main coroutine is still suspended.\n"
            "  Every coroutine is blocked and no one can make progress, so the program has\n"
            "  NOT completed normally. Exiting with non-zero status instead of silently\n"
            "  reporting success (this used to be a silent exit(0) on non-Windows: bug-144).\n"
            "  Likely cause: a sync-block task blocked on a channel/mutex that no peer task\n"
            "  can satisfy (e.g. sends and receives on the same channel without a peer).\n");
        std::fflush(stderr);
        std::exit(1);
    }

    // 主协程异常检查（feature-18：值化 —— 原 std::exception_ptr 路径已移除）
    if (handle.promise().has_error_) {
        const aura_rt::Error& e = handle.promise().error_;
        // Error 是 GcObject 子类，不继承 std::exception；EventLoop 已停止，GC 不会移动对象
        // feature-18 P5：首行（`Unhandled error: [kind] msg`，形态向后兼容）+ 逻辑栈一并输出。
        //   此处 EventLoop 已停止、GC 不移动 ⇒ 直接按 e.stack（紧凑帧）+ FrameDesc[] 打印安全。
        aura_rt::formatError(e, stderr);
        std::exit(1);
    }
}

void EventLoop::processReady() {
    std::queue<std::coroutine_handle<>> batch;
    {
        std::lock_guard<std::mutex> lk(ready_m_);
        std::swap(batch, ready_);
    }
    while (!batch.empty()) {
        auto h = batch.front(); batch.pop();
        if (h && !h.done()) resumeWithRestore(h);   // feature-18 P4b-2 B5：**真调度边界**（普通恢复）
    }
}

#ifdef _WIN32
void EventLoop::processIocp(unsigned timeoutMs) {
    // P2：10ms→1ms——GC 发起 Finalize 后主线程最坏阻塞从 10ms 降到 1ms；
    //     broadcastInterrupt 的伪完成包（kGcWakeupKey）可进一步强制立即返回
    // bug-218：timeoutMs=0 时 GetQueuedCompletionStatus 立即返回（ready_ 非空轮的零超时 poll）。
    auto result = IoCompletionPort::instance().getCompletion(static_cast<DWORD>(timeoutMs));
    if (result.valid) {
        // P2：GC 唤醒伪完成包——不回调、不减 pending，直接返回；
        //     外层循环的 gc.safepoint() 立即执行 → Finalize 分支停靠
        if (result.key == IoCompletionPort::kGcWakeupKey) return;
        IoCompletionPort::instance().invokeCallback(result.bytes, result.ov);
        decPending();
    }
}
#endif

// ── run_event_loop 兼容（genMainEntry 调用）──
void run_event_loop(task<void>& mainTask) {
    EventLoop::instance().run(mainTask);
}

} // namespace aura_rt

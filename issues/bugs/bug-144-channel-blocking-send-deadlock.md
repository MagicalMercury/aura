---
type: bug_report
module: runtime（channel / 协程事件循环）
sub_module: `sync { spawn producer; spawn consumer }` 中容量满时的阻塞 `send` —— Windows 死锁 / Linux 静默 exit(0)
status:
  - fixed
severity:
  - critical
discover_date: 2026-12-10
discovered_by: .test/perf_suite 的 bench_concurrent（Windows 30s 无进展，rc=124）；2026-12-12 复核补 Linux 表现
related_issues:
  - bug-135（sync 块体内 spawn + 阻塞消费的死锁；本条是另一形态）
tags:
  - runtime
  - channel
  - sync
  - deadlock
  - silent-exit
  - concurrency
  - linux
---

# [ ] bug-144 —— channel 容量满时阻塞 `send`：Windows 死锁 / **Linux 静默 `exit(0)`**

> **一句话摘要**：`channel(4096)` 上生产 20000 条消息（超过容量）、另一 spawn 消费时，
> **Windows 上整个程序永久挂起**（可观测）；**Linux 上进程在 2ms 内 `exit(0)`、零输出**（**静默消失，
> 用户以为跑成功了**）。把消息数降到 2000（< 容量）则两侧都正常完成。

> ⚠️ **严重度修订（2026-12-12）**：原记 `high`（仅死锁）。复核发现 Linux 分支是**静默成功退出** ——
> 用户连「卡住」都看不到，会误判为「程序正常结束、结果为零」⇒ 提升为 **critical**。

## 1. 复现

```aura
fun bench_concurrent(io: Io) {
    let n = 20000                                  // ← 2000 时通过，20000 时死锁（Win）/静默退出（Linux）
    let ch: channel<int> = channel(4096)           // 容量 < 消息数
    sync {
        spawn (ch: channel<int>, n: int) {
            for i in range(0, n) {
                ch.send(i)                         // 容量满后阻塞
            }
            ch.close()
        }
        spawn (ch: channel<int>, io: Io) {
            let acc = 0
            let cnt = 0
            for v in ch {
                acc = acc + v
                cnt = cnt + 1
            }
            io.println("recv=" + str(cnt) + " sum=" + str(acc))
        }
    }
}
```

实测：

| 平台 | n | 容量 | 结果 |
| :--- | ---: | ---: | :--- |
| **Windows** | 2000 | 4096 | ✅ `recv=2000 sum=1999000`，正常结束 |
| **Windows** | 20000 | 4096 | ❌ 30 秒无任何输出，`timeout` 强杀（rc=124）—— **死锁** |
| **Linux**（**代码审查**，见 §3） | 20000 | 4096 | ⚠️ 预期 **2ms 内 `exit(0)`、零输出** —— **静默退出** |

## 2. 观察

- 死锁时**连 `[P11 channel]` 之前的输出都已打印**（程序运行到该 bench），之后无任何进展。
- `n=2000` 时 `send` 永不阻塞（未超容量）⇒ 说明触发条件是**阻塞式 `send`**。
- 官方样本 `example/used/test_channel.aura` 容量 10、消息 5（不触发），故既有测试未覆盖。

## 3. 根因（两平台分叉于同一处 `ready_.empty()`）

> 本批（2026-12-12）复核：**Windows 侧已实测**（死锁）；**Linux 侧为代码审查**（本机为 Windows，
> 无法交叉编译验证）。以下两个分支的语义差异是**确定**的，逐行取自源码。

### 3.1 第一层 —— 任务驱动是严格串行（两平台共同）

`runtime/builtin/sync_context.h:153-162`
```cpp
task<void> wait_all() {
    for (std::size_t i = 0; i < tasks.size(); ++i) {
        task<void> t = static_cast<task<void>&&>(tasks[i].body);
        if (t) co_await t;          // ← 等第 i 个任务**完全结束**才轮到 i+1
    }
    tasks.clear();
    co_return;
}
```
（`bounded_sync::wait_all` 在 `runtime/builtin/sync.h:71-81` 同构，多 slot 晋升。）

### 3.2 第二层 —— 阻塞 `send` 是同步忙等（两平台共同）

`runtime/builtin/thread_channel.h:47-65`：容量满时 `unlock → gc_safepoint() → sleep_for(1ms) → lock` **轮询**，
不是 `co_await` 挂起（注释明确「不用 cv.wait_for，避免 STW 期间锁重获死锁」）。

⇒ **producer 在 `send` 里忙等 consumer 消费，而 consumer 要等 producer 结束才会被 `wait_all` 启动** ⇒ 互锁。
`n=2000 < 4096` 时 producer 永不阻塞、一次跑完 ⇒ 正常。

### 3.3 分叉点 —— 事件循环对「无就绪协程」的处理（**平台分叉 / 本条的核心**）

`runtime/task.cpp:82-88`
```cpp
        // 3. 无就绪协程 + 有待处理 I/O → 轮询 IOCP
        if (ready_.empty()) {
#ifdef _WIN32
            processIocp();      // Windows：进入 IOCP 等待 → 永不返回（若无人 post）⇒ 死锁
#else
            break;              // Linux：**直接跳出事件循环**
#endif
        }
```

- **Windows**：`processIocp()` 阻塞式等待 I/O 完成；此处无任何 I/O、也无人 post ⇒ 永久等待 ⇒ **可观测死锁**。
- **Linux**：`break` 跳出 `while (running_)` ⇒ 落到 `:91 running_ = false` ⇒ 返回 ⇒ `main` 正常 `return 0`
  ⇒ **进程以 0 退出，零输出**。

### 3.4 为什么「静默」—— 缺失的收尾检查

`runtime/task.cpp:96-99` 在事件循环结束后**只检查异常**：
```cpp
    // 主协程异常检查（feature-18：值化 —— 原 std::exception_ptr 路径已移除）
    if (handle.promise().has_error_) {
```
**没有**「主协程是否已完成（`handle.done()`）」检查。因此「所有协程挂起 + 主协程未完成」这一状态
在 Linux 上被当成正常结束 ⇒ 静默 `exit(0)`。

## 4. 影响

### 4.1 两平台对比

| 维度 | Windows | Linux |
| :--- | :--- | :--- |
| 表现 | 永久挂起（rc=124） | **2ms 内 `exit(0)`、零输出** |
| 用户感知 | 「卡住了」—— 可观测、可诊断 | **以为跑成功了** —— 零感知 |
| CI 风险 | 超时红 | **假绿**（测试通过但结果没算） |
| 数据后果 | 无（未完成） | 可能产出「全零/空」的**看似合法**结果 |

### 4.2 受影响的场景（同类覆盖面）

| 场景 | 是否同样静默退出 | 依据 |
| :--- | :--- | :--- |
| channel 满的阻塞 `send` | ✅ 是（本条） | `ready_.empty()` 且主协程未完成 |
| 空 channel 的阻塞 `receive` | ✅ 预期是（已实测 Windows 死锁：`p144b_consumer_first`） | 同一 `wait_all` 串行 + 同一 `ready_.empty()` |
| `mutex.lock` 等其它「阻塞 + `gc_safepoint`」原语 | ⚠️ **未验证**，但 `thread_channel.h:9-11` 注释说明它们共用同一「unlock + safepoint + sleep + lock」轮询模式 ⇒ **同构风险高** | 审查 |
| 多生产者 / 多消费者 | ⚠️ 未验证 | — |
| `close` 与阻塞 send 的交互 | ⚠️ 未验证 | — |

⇒ **任何「全部协程挂起、主协程未完成」的程序，在 Linux 上都会静默 `exit(0)`**，不只是 channel。
这是本条比「死锁」更严重的地方：**缺陷面不在 channel，而在事件循环的退出语义**。

## 5. 修复方案（Fix Plan）

### 5.1 止血（推荐先做，1 行级）
`runtime/task.cpp:88` 的 Linux 分支不要直接 `break`：改为
- 若 `ready_.empty()` 且**主协程未完成** ⇒ `break` 之前**报错/终止**（例如
  `fprintf(stderr, "...deadlock: all coroutines suspended, main not done...")` + 非零退出码）；
- 或进入「空转 + 超时」等待（可配置），超时再报错。

**价值**：把「静默假绿」变成「明确失败」，与 Windows 行为对齐（两边都失败，只是方式不同）。
**风险**：极低（仅在原本必然静默退出的路径上加诊断）。

### 5.2 根治（与 bug-135/143 同族，需设计）
- `send`/`receive` 协程化（容量满/空时 `co_await` 挂起 + 唤醒），替代 `sleep_for` 忙等；
- `wait_all` 从「严格串行 `co_await`」改为**并发驱动**（轮转 resume 到下一次挂起点）。
- 改动点：`thread_channel.h:47-95` 全部阻塞原语 + `sync_context.h:153-162` + `sync.h:71-81`。
- 风险：动运行时调度核心 ⇒ 需回归 `GcBug86/110/111`、`SyncContext.*`、`CoroSnapshotWiring.*`。

### 5.3 保守（与 bug-135 一致的编译期路线）
复用 bug-135 的诊断思路：`sync` 块内 spawn + 体内含阻塞 channel 操作 ⇒ 编译期报错。
代价：会把 `n ≤ 容量` 的**合法**场景也禁掉（除非做容量静态分析，不现实）。

## 6. 状态

`pending_fix`（severity 已由 `high` 提升为 **`critical`**，因 Linux 侧静默 `exit(0)`）。
复现件：`.test/perf_suite.aura` 的 `bench_concurrent`（把 `n` 调回 20000）；
本批探针：`scripts/_bug14x_probe/p144_channel.aura`（Windows 死锁）、
`scripts/_bug14x_probe/p144b_consumer_first.aura`（对称形态：consumer 先跑，空 channel 阻塞 receive，Windows 亦死锁）。

---

## 7. 修复记录（2026-12-12，提交 `8f5709d` · **根治**）

### 7.1 根因更正（推翻上一轮调研）

上一轮把根因指向 `thread_channel.h` 的忙等是**错的**：`p144_channel` 用的是协程 `channel<T>`
（`builtin/channel.h`），其 `send`/`receive` **本来就是真挂起**（`send_awaiter`/`recv_awaiter`）。
真实缺口三处：

1. **`sync_context.h:153-162`** —— `wait_all` 串行 `co_await tasks[i]` ⇒ `tasks[1..]` **从未提交**，
   consumer 永不启动；
2. **`channel.h:36-50` `try_flush`** —— 只在「sender + receiver **同时**挂起」时配对；
   producer 有 buffer 空间时直接 push、**不唤醒已挂起的 receiver** ⇒ consumer 永远等不到；
3. **`channel.h:66/86` `await_suspend`** —— 挂起后**再没有任何一方触发配对** ⇒ 永久挂起。

### 7.2 方案（混合：并发驱动 + 配对唤醒 + 退出兜底）

- **`task.h:315-333`** 新增 `yield_now()`（`yield_awaiter`）。依据：`task.h:215-228` 的
  `await_suspend` 返回 handle（对称转移）⇒ `co_await t` 必然是「把 t 跑完」语义，
  **无法**在 `wait_all` 里插「切下一个」⇒ 只能靠让出式轮转。`sync_context.h:143-146`
  原文就写着「runtime 里没有任何『让出一次』awaiter」，这是补上那个缺口。
- **`sync_context.h:153-230`** `wait_all` 并发化：有事件循环才并发（测试直接 `resume()`、
  `sync thread` worker 线程必须回退串行，否则永远挂起）；全量提交 + `co_await yield_now()`
  轮转 + 每轮重读 size（等待期间追加的任务也提交）；每 1024 轮取时钟实现 **30s 死锁诊断**。
- **`channel.h`** 三处：`try_flush(skip)` 禁止 resume 自己（UB）、buffer 有数据时唤醒挂起 receiver、
  `await_suspend` 改 `bool` 并把配对提前到挂起前（已配对则 `return false` 不挂起）。
- **`task.cpp`** 退出兜底：`if (!handle.done())` ⇒ stderr 诊断 + `std::exit(1)`，不再静默 `return 0`。

**不是「把死锁换成忙等」**：`yield_now` 是挂起（不占线程）——正常场景 27–39ms 完成，
死锁场景 30s 后**报错退出**（rc=1），不是无限自旋。

### 7.3 验证

| 场景 | 结果 |
|---|---|
| `p144_channel`（20k > cap 4096） | `recv=20000 sum=199990000` / `done` / rc=0（原 45s 零输出） |
| `p144b_consumer_first` | `sum=4950` / `done` / rc=0 |
| **真死锁 `p144c_real_deadlock`** | 30s 后 rc=1 + `sync: deadlock detected — tasks are still suspended after 30s…`，指出出错行 |
| `aura_tests` | 2023 / 2023 / 0 |
| harness 三组 | PASS=21 |
| `used/1..6` | 6/6 |
| `perf_suite` `P11 channel` | 规模**放开 2000 → 20000**：`recv=20000 sum=199990000`；`P12 acc=72` 不变 |

### 7.4 遗留（另立项）

- `bounded_sync::wait_all`（`sync.h:71-81`）仍串行 —— `sync for`/`sync(max=N)` 任务彼此独立、
  无 channel 互等，串行不死锁；并发化要重做 slot 晋升语义，风险 > 收益。
- `activeCoroutines` 恒为 0（CodeGen 无写入方）⇒ U5 的「等计数归零」未启用。
- `thread_channel.h` 忙等仍在（`sync thread` 场景跑在独立线程，阻塞无害）。
- **Linux 分支未实测**（本机 Windows），仅代码审查 + 退出兜底保证。
- 死锁超时固定 30s；如需可配置建议 `AURA_SYNC_DEADLOCK_TIMEOUT_MS`。

### 7.5 附：一次事故与恢复

实施中按原计划跑 `ASAN_Test.ps1`，其 Step 2 清空 `runtime/build` 并重配为 ASAN，中途取消后
目录只剩 `CMakeFiles`（`CMakeCache.txt` 与 `libaura_rt.a` 丢失）。**未使用 `Remove-Item`**，
而是原地 `cmake -S runtime -B runtime/build` 复用已写入的 Cache 恢复（常规模式，`ENABLE_ASAN=OFF`），
并用恢复后的库完整复验。**教训**：ASAN 请用独立目录 `runtime/build-asan`，绝不碰 `runtime/build`；
且**死锁类缺陷 ASAN 本就查不出来**（ASAN 查内存错误，死锁需 TSan 或超时检测）。

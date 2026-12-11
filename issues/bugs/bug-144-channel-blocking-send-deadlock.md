---
type: bug_report
module: runtime（channel / 协程调度）
sub_module: `sync { spawn producer; spawn consumer }` 中容量满时的阻塞 `send`
status:
  - pending_fix
severity:
  - high
discover_date: 2026-12-10
discovered_by: .test/perf_suite 的 bench_concurrent（程序 30s 无进展，rc=124）
related_issues:
  - bug-135（sync 块体内 spawn + 阻塞消费的死锁；本条是另一形态）
tags:
  - runtime
  - channel
  - sync
  - deadlock
  - concurrency
---

# [ ] bug-144 —— channel 容量满时阻塞 `send` 导致 `sync` 块内 spawn 死锁

> **一句话摘要**：`channel(4096)` 上生产 20000 条消息（超过容量）、另一 spawn 消费时，
> 整个程序**永久挂起**；把消息数降到 2000（< 容量）则正常完成。

## 1. 复现

```aura
fun bench_concurrent(io: Io) {
    let n = 20000                                  // ← 2000 时通过，20000 时死锁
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

| n | 容量 | 结果 |
|---:|---:|---|
| 2000 | 4096 | ✅ `recv=2000 sum=1999000`，程序正常结束 |
| 20000 | 4096 | ❌ 30 秒无任何输出，`timeout` 强杀（rc=124） |

## 2. 观察

- 死锁时**连 `[P11 channel]` 之前的输出都已打印**（程序运行到该 bench），之后无任何进展。
- `n=2000` 时 `send` 永不阻塞（未超容量）⇒ 说明触发条件是**阻塞式 `send`**。
- 官方样本 `example/used/test_channel.aura` 容量 10、消息 5（不触发），故既有测试未覆盖。

## 3. 初步根因（待定位）

阻塞 `send` 在协程里应挂起（`co_await`），把线程让给消费者。怀疑：

1. **阻塞 `send` 实际是忙等/线程阻塞**（非协程挂起）⇒ 占死线程池线程；
   若生产者线程被占，消费者无法被调度 ⇒ 双向等待。
2. **`sync` 块内两个 spawn 的任务提交与唤醒时序**：生产者先跑满容量并挂起后，
   消费者任务尚未被调度（参考 bug-135 的「spawn 任务只在块尾 wait_all」机制，需复核）。
3. `channel(4096)` 的容量参数未真正限制缓冲（若容量实际更小，会更早阻塞）。

## 4. 影响

- 任何「生产者速度 > 消费者、且消息数超过 channel 容量」的并发程序都会挂死。
- 这是 `channel` 最典型的背压（backpressure）场景，属高优先级。

## 5. 状态

`pending_fix`。复现件：`.test/perf_suite.aura` 的 `bench_concurrent`（把 `n` 调回 20000）。

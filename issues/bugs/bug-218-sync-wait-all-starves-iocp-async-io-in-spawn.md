---
type: bug_report
module: runtime/builtin/sync_context.h（wait_all 让出循环）+ runtime/task.cpp（EventLoop::run 的 processIocp 条件）
sub_module: `sync` 块内 `spawn` 任务做异步 IO（`io.read_file`）⇒ 主协程 yield 循环始终 ready ⇒ 事件循环永不 poll IOCP ⇒ 任务永不恢复 ⇒ 30s 死锁
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-15
discovered_by: 批 G bug-205 探针（s6fix3-worker）
related_issues:
  - bug-144（wait_all 的 yield 轮转修复 —— 本条是该修复的 IOCP 侧副作用）
  - bug-205（IOCP read_file 无根）
tags:
  - runtime
  - event-loop
  - iocp
  - sync
  - pending
---

# [x] bug-218 —— sync 内 spawn 任务做异步 IO：事件循环饿死 IOCP ⇒ 死锁

> **一句话摘要**：`sync { spawn (io: Io) { let r = io.read_file(p); ... } }` 主线程的
> `wait_all()` 每轮 `co_await yield_now()` 立即把主协程排回 ready 队列，而 `EventLoop::run`
> 只在 `ready_.empty()` 时才 `processIocp()`（task.cpp:92-94）⇒ IOCP 完成包永远不被轮询
> ⇒ spawn 任务停在 `IoAwaitable` 上永不恢复 ⇒ `wait_all` 30s 后报 deadlock（纯 `spawn` 即触发，无需 gc）。
> 注：main 协程直接 `co_await io.read_file(p)` 正常（无 sync、主任务挂起后 ready 为空，IOCP 能轮询）。

## 1. 现象（实测，2026-12-15）

探针：`scripts/_tmp/b27/b205/b205c.aura`

```aura
import path
fun main(io: Io) throws {
    sync {
        spawn (io: Io) {
            let p = path.new("D:/you/Aura/scripts/_tmp/b27/b205/data_small.txt")
            let r = io.read_file(p)
            io.println("read len=" + str(r.len()))
        }
    }
    io.println("done")
}
```

- 8s 超时未见任何输出（真实行为：30s 后抛 `sync: deadlock detected — tasks are still
  suspended after 30s ...`，`scripts/_tmp/b27/b205/b205a.aura` 实测已见该文案）。
- 对照：`b205d.aura`（main 直接 `io.read_file`）⇒ `read len=80` / `head=Aura-IOC` / `done` rc=0。
- 对照：`spawn (ch: channel<int>) { ... }` + 通道互等（无 IO）正常（`wait_all` 的 yield 轮转让任务互相推进）。

## 2. 根因（代码路径）

- `SyncContext::wait_all`（`runtime/builtin/sync_context.h:186-218`）：提交 spawn 任务后进入
  `for(;;){ schedulePending(); 检查 tasks; co_await yield_now(); }` —— `yield_now()` 把
  **主协程自己**排回就绪队列（见 task.h），因此主协程几乎每轮都处于 ready。
- `EventLoop::run`（`runtime/task.cpp:81-122`）：
  ```
  while (running_) {
      processReady();              // 每轮恢复 ready_ 队列（含主协程）
      if (handle.done()) break;
      gc.safepoint();
      if (ready_.empty()) {        // ← 只有 ready 为空才轮询 IOCP
  #ifdef _WIN32
          processIocp();
  ```
  `ready_` 恒非空（主协程被 yield_now 重新排入）⇒ `processIocp()` 永不执行 ⇒
  IOCP 完成回调不触发 `EventLoop::schedule(spawn cont)` ⇒ spawn 任务永远挂起。
- 同理任何在 `sync` spawn 任务里等待 IOCP 异步 IO（read_file/等）的形态都会死锁；
  `processIocp` 仅 `getCompletion(1)`（1ms 超时）——本来开销很小，缺的是「ready 非空时也轮询」。

## 3. 影响范围

- `sync { spawn ... { io.read_file/... } }`（block-form / call-form spawn 都走 SyncContext 域）；`sync thread` 不受（worker 无线程事件循环）。
- 纯 channel/mutex 协同任务不受影响。

## 4. 修法方向（待排批，本批只登记）

- 方案 A（task.cpp/EventLoop）：事件循环每轮都做一次**非阻塞** IOCP poll（`getCompletion(0)`），
  或 ready 非空时也每 N 轮 poll 一次；把 `if (ready_.empty())` 改为「ready 空时阻塞等 1ms，
  ready 非空时零超时 poll」。注意 `processIocp` 的 `decPending` 与 GC 伪完成包过滤逻辑保持。
- 方案 B（sync_context.h）：wait_all 的让出不要自旋成恒 ready（如让出时延后一拍 / 等
  ready 出队后再排自己）；需确保不破坏 bug-144 的「等期间追加任务」契约。
- 方案 A 更贴近「事件循环应始终消费 I/O 完成」的本质；代价小-中，需补「sync spawn 读文件」
  探针与 `bugs/144` 回归。

## 5. 回归验证清单（待修时补）

- [ ] `scripts/_tmp/b27/b205/b205c.aura` 输出 `read len=80` / `done` rc=0（不再 30s 死锁）
- [ ] `b205a.aura`（spawn read + spawn gc_force）正常完成且内容正确
- [ ] bug-144 场景（channel 互等 producer/consumer）仍通过
- [ ] `rt` 全类（SyncContext/EventLoop 相关）与 `used 1..6` 不回归

## 6. 附加资源

- 探针：`scripts/_tmp/b27/b205/b205c.aura`（纯 spawn read）/ `b205a.aura`（+ gc_force 任务）/ `b205d.aura`（main 直读对照）
- 相关代码：`runtime/builtin/sync_context.h:155-234`（wait_all）、`runtime/task.cpp:81-122`（EventLoop::run）、`:177-188`（processIocp）
- 来源：批 G bug-205 复现探针（Aura 层并发 GC 无法构造，被本条挡住，改用 C++ runtime 探针）

---
**当前状态**：`2026-12-20` 复现确认仍 **pending_fix**（feature-24 收尾后 HEAD `12c1351` 快照 aurac 实测，只读排查）。

## 7. 2026-12-20 只读排查更新（HEAD `12c1351` 快照 aurac；Lead）

- 探针 `scripts/_tmp/lead_b217_218/b218/b205c.aura`（`sync { spawn (io: Io) { io.read_file(...) } }`，81 字节数据文件）：gen rc=0；exe 运行 30s 抛 `Unhandled error: [RuntimeError] sync: deadlock detected — tasks are still suspended after 30s ...` rc=1（`timeout 45` 未触发）。
- 根因坐标确认：`runtime/task.cpp:92-94` `if (ready_.empty()) { processIocp(); }`（Win32 `processIocp` `:177-189`）；`runtime/builtin/sync_context.h:217` `co_await yield_now()`；`runtime/task.h:326-334` `yield_now` 把自己 `scheduleOnEventLoop` 排回 ready ⇒ `ready_` 恒非空 ⇒ IOCP 永不被轮询。
- 修法方向（未实施）：方案 A = Win32 `EventLoop::run` 每轮都 poll IOCP（`ready_` 空时 1ms 阻塞、非空时零超时 poll；保留 `kGcWakeupKey` 伪完成包过滤与 `decPending()`）；方案 B = `wait_all` 让出不自旋成恒 ready（风险更高）。回归重点：bug-144 channel 互等、`sync thread`、`used 1..6`、`rt` 全类。
- 分析记录：`scripts/f24_b217_b218_investigation.md`；探针 `scripts/_tmp/lead_b217_218/b218/`。
**主人寄语**：这个可能会被feature19处理掉吗？想想还有没有别的方法？感觉这几个方案分别再性能、语义上不占优啊。

## 8. 修复记录（2026-12-20，`30091a7`）

- **改动**：`runtime/task.cpp`（+20/-6）、`runtime/event_loop.h`（+3/-1）：Win32 下 `EventLoop::run` 每轮都消费 IOCP —— 在 `ready_m_` 锁下读 `hasReady`；`ready_` 为空时 `processIocp(1)`（保持 1ms 阻塞），非空时 `processIocp(0)` 零超时 poll（`processIocp(unsigned timeoutMs)` 私有签名）。`kGcWakeupKey` 伪完成包过滤与 `decPending()` 语义不变；非 Win32 的 `cv_.wait_for` 三条谓词分支未动。未改 `sync_context.h`/`win_iocp.*`。
- **测试**：新增 `test/rt/test_event_loop_iocp.cpp`（`#ifdef _WIN32`，102 行）：`EventLoop.PollsIocpWhileReadyQueueStaysNonEmpty` —— overlapped `ReadFile` 关联 IOCP + `registerCallback` + `incPending`，主任务只 `co_await yield_now()`（有界 20000 轮防挂死），断言完成且 `bytes==5`。
- **验收（Lead 独立复跑 2026-12-20）**：三套 build no work；`aura_tests` **2324/2324/0**；used 6/6；example 23 产物 23/23 零漂移；探针 `scripts/_tmp/lead_b217_218/b218/b205c.aura` gen rc=0、run rc=0，输出 **`read len=82`** + `done`（文件 `data_small.txt` 实际 82 字节；worker 另用 81/80 字节对照文件验证 `read len=81/80`）；修复前为 30s `deadlock detected` rc=1（Lead 12:09→12:10 记录）；bug-144 channel 互等（`example/used/test_channel.aura`）worker 复跑通过（末行 `ALL CHANNEL TESTS PASSED`）。
- 证据：`scripts/f24_b217_b218_fix_notes.md`；探针/日志 `scripts/_tmp/lead_b217_218/`、`scripts/_tmp/b217b218_lead_p/`。

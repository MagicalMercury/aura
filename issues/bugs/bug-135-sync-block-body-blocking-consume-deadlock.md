---
type: bug_report
module: src/Sema（sync 块体死锁判据）/ src/CodeGen/StmtSync.cpp / runtime/builtin/sync_context.h
sub_module: `SemAnalyzer::checkSyncStmt` —— `sync { }` 块体「spawn + 阻塞消费」静态诊断
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-10
discovered_by: feature-15 S7-B0 harness（`g2_match_channel` 的 channel 版本在**旧轨/新轨**都 TIMEOUT）
related_issues:
  - feature-15（G2 #25「for-in channel」harness 覆盖因此缺失）
  - feature-14 P2（`SyncContext::addTask` 只收集、`wait_all` 才启动的设计来源）
tags:
  - sema
  - diagnostic
  - deadlock
  - sync
  - channel
---

# [x] bug-135 —— `sync` 块体内阻塞消费 + spawn 生产者 ⇒ 静默永久挂起（无诊断）

> **一句话摘要**：`sync { }` 块体内的 spawn 任务只在**块出口** `wait_all()` 时才启动，因此在块体内
> `for v in ch` / `ch.receive()` 等待这些生产者必然死锁——而语言此前**不给任何诊断**，进程永久挂起。

## 1. 调研背景与发现

- **发现时间**：2026-12-10
- **触发场景**：feature-15 S7-B0 的 harness 样本 `g2_match_channel.aura` 旧版含
  `sync { channel + spawn + for v in ch }`。该样本 **旧轨（`--no-frame-roots`）与新轨（默认 G1|G2）都被
  30s 超时杀掉** ⇒ 排除帧表化回归，转入独立缺陷调查。严格二分见
  `scripts/f15_channel_sync_forin_repro.md`（8 变体 × 2 轨）。
- **影响范围**：凡「`sync { }` / `sync(max=N) { }` 块体内**直接**（非在 spawn 任务体内）阻塞等待
  channel」的写法。`sync thread { }` / `sync thread for` 不受影响（走真线程池）。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **CodeGen（块体内联）**：`src/CodeGen/StmtSync.cpp:118-127` —— `sync {}` 生成
  `aura_rt::SyncContext _ctx;`，**块体先内联展开在调用方协程里**，块尾才 `co_await _ctx.wait_all();`。
  `sync(max=N)` 同构（`:105-114`，换成 `bounded_sync`）。
- **Runtime（只收集不启动）**：`runtime/builtin/sync_context.h:91-93` `addTask()` 仅
  `tasks.push_back(...)`；`runtime/builtin/sync_context.h:153-158` `wait_all()` 才逐项 `co_await`。
  ⇒ **spawn 任务的真正启动时刻 = 块出口**。
- **结果**：块体内 `ch.receive()` / `for v in ch` 在等一个「尚未被调度」的生产者 ⇒ 互等死锁。
- **设计意图的书面证据**：`runtime/builtin/sync_context.h:123-128` 已写明
  「`sync { }` → 挂起让出（跑在主协程上，**阻塞会卡死事件循环**）；`sync thread { }` → 阻塞（独立线程）」。
  即机制上属既有设计约束，但**编译期/运行期都没有任何诊断**，表现为静默永久挂起。

### 2.2 关键逻辑细节

- **与 channel 种类无关**：协程版 `channel<T>`（awaiter）与 `sync.Channel<T>`（ThreadChannel，条件变量）
  **都卡**（变体 h）——共同点是「生产者任务还没被启动」，不是「等待方式」。
- **与限流无关**：`sync(max = 4)` 一样卡（变体 g）。
- **for-in 只是语法糖**：单次 `ch.receive()` 就能复现（变体 f）。

## 3. 影响范围（Scope）

- **受影响**：`sync { }`、`sync(max=N) { }` 块体内**直接**的 `for v in <channel>`、`<channel>.receive()`，
  且**同一块体内存在 spawn**（生产者队列只能由块出口启动）。
- **不受影响（必须不误报）**：
  - 消费者写在 `spawn` 任务体内（`example/used/5.aura` K23 形态）；
  - `sync thread { }` / `sync thread for` 块内；
  - 块体内 for-in 但**块内无 spawn**（channel 已在块外填满并 close）。

## 4. 实测复现矩阵（Validation Matrix）

> 复现件：`example/used/leakcheck/_repro/channel-sync-forin-hang/`；一键复跑 `scripts/f15_repro_channel.ps1`。
> 「旧轨」= `--no-frame-roots`，「新轨」= 默认 `G1|G2`。

| 变体 | 形状 | 预期（修复后） | 修复前实际 | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `a_sync_forin_body` | `sync{` spawn 生产者 + **for-in 在块体内** `}` | Sema 报 deadlock | ❌ 两轨 HANG | 本缺陷 |
| `b_sync_forin_inspawn` | 生产者与消费者都在 spawn 任务内 | 编译通过 | ✅ OK | **合法，禁误报** |
| `c_syncfor_forin_body` | `sync thread(max=2)` + for-in 在块体内 | 编译通过 | ✅ OK（287ms） | **合法，禁误报** |
| `d_nosync_forin_body` | 无 sync，spawn 裸用 | 运行时干净报错 | ⚠️ rc=1 `spawn requires a sync context` | 正确行为，非缺陷 |
| `e_sync_forin_prefilled` | 块外填满+close，块内 for-in、**无 spawn** | 编译通过 | ✅ OK（275ms） | **合法，禁误报** |
| `f_sync_receive_body` | `sync{` spawn + **单次 `receive()` 在块体内** `}` | Sema 报 deadlock | ❌ 两轨 HANG | **最小复现** |
| `g_syncmax_receive_body` | `sync(max = 4)` 同 f | Sema 报 deadlock | ❌ 两轨 HANG | 排除「限流」因素 |
| `h_coro_channel_forin_body` | 同 a 但用协程版 `channel<T>` | Sema 报 deadlock | ❌ 两轨 HANG | 排除「ThreadChannel」因素 |

**最小复现**（`f_sync_receive_body.aura`）：

```aura
fun main(io: Io) {
    let ch: sync.Channel<int> = sync.Channel(4)
    sync {
        spawn (ch: sync.Channel<int>) {
            for i in range(4) { ch.send(i) }
            ch.close()
        }
        let v = ch.receive()      // <== 永远卡在这里，连 "done" 都打不出
        io.println(str(v.unwrap()))
    }
}
```

## 5. 修复方案（Fix Plan）

**方案 A（已裁定采用）：只加诊断，不改语义**（`addTask` 立即启动的 B 方案被否）。

- **修复位置**：`src/Sema/Checker/StmtSync.cpp` —— `SemAnalyzer::checkSyncStmt` 非 thread 分支，
  `checkBlock(*stmt.body)` **之后**做一遍块体扫描（利用 `inferExpr` 已写在每个表达式节点上的
  `inferredType`，见 `src/Sema/Checker/ExprInfer.cpp:78-83`，不重复推断、不引入新错误）。
- **判据（两级，缺一不报）**：
  1. 块体内存在 `SpawnStmt`（任意形态，含 `if`/`while`/`for`/`match`/`try` 分支内）；
  2. 块体内存在**阻塞消费**：`ForStmt` 且 `iterable->inferredType` 是 channel 族
     （`GenericSemType` 名 `channel` / `sync.Channel`），或 `MethodCallExpr{method=="receive"}`
     且 `object->inferredType` 是 channel 族。
- **扫描边界（防误报的关键）**：
  - **不下潜** `SpawnStmt` 的任务体（变体 b 合法）；其显式实参/调用形态实参仍按本域求值，照常扫；
  - **不下潜**嵌套 `SyncStmt` / `SyncForStmt`（各自独立域，内层自己判定；`sync thread` 天然不报）；
  - **不下潜** `FunExpr` 体（宁漏勿误）；`if`/`while`/`for`/`loop`/`match`/`try` 的**内联体照常下潜**。
- **诊断消息**：
  `sync block body cannot block on a channel while it also spawns producers — spawn tasks do not start until the block exits, so this would deadlock (move the consumer into a spawn task)`
- **报错定位**：指向被命中的阻塞消费节点（`for` / `receive()` 那一行），便于用户定位。

### 已知未覆盖（本批范围外，宁漏勿误）

1. `send()` 在**无缓冲** channel 上同样会阻塞 ⇒ 同族死锁；但容量可能来自运行期变量，静态不可判定 ⇒ 不报。
2. `sync for` / `sync for thread` 块体的同族形态未覆盖（brief 限定 `sync 块`）。
3. 嵌套 `sync { }` 内的阻塞消费归内层判定；「外层 spawn + 内层无 spawn 的阻塞消费」会漏报。
4. `Future` 等待形态未覆盖（留 TODO）。

## 6. 回归验证清单（Regression Checklist）

- [x] `SemaChannel.SyncBodySpawnPlusChannelBlockingRejected`（命中拒绝，消息含 `deadlock`）
- [x] `SemaChannel.SyncBodyChannelLoopWithoutSpawnAccepted`（无 spawn 的 for-in 不报）
- [x] `SemaChannel.SpawnTaskBodyChannelLoopAccepted`（spawn 任务内 for-in 不报）
- [x] `aura_tests` 全绿（1979 → 1982）
- [x] `used/1..6.aura` 全量回归（**尤其 `5.aura` K23 = spawn 内 for-in channel**）
- [x] `scripts/f15_diff_baseline.ps1`：`DIFF=0`、`TIMEOUT=0`

## 7. 附加资源与产物

- **复现目录**：`example/used/leakcheck/_repro/channel-sync-forin-hang/`（8 变体）
- **一键复跑**：`scripts/f15_repro_channel.ps1`（两轨 × 硬超时，`HANG` 独立判据）
- **调查记录**：`scripts/f15_channel_sync_forin_repro.md`

---

## 8. 修复记录

**修复日期**：2026-12-10 ｜ **方案**：方案 A（只加诊断，不改语义）｜ **实施**：f15-impl

### 8.1 改动清单（纯新增，0 行删除）

| 文件 | 改动 | 位置 |
| :--- | :--- | :--- |
| `src/Sema/Checker/StmtSync.cpp` | `+174` 行：`isChannelSemType()` + `SyncBodyBlockingScanner`（StmtWalker/ExprWalker 访问器）+ `syncBodySpawnBlockDeadlockNode()` + `checkSyncStmt` 非 thread 分支的调用点 | 前置声明 `:44-49`；调用点 `:73-83`；扫描器 `:368-520` |
| `test/sema/test_sema_channel.cpp` | `+70` 行：3 条单测 | 文件末尾 |
| `issues/bugs/bug-135-…md` | 本笔记 | —— |

**判据实现要点**：

1. **两级判据（缺一不报）**：`hasSpawn`（块体内任一 `SpawnStmt`）+ `blockingNode`
   （`ForStmt` 的 `iterable->inferredType` ∈ `{channel, sync.Channel}`，或
   `MethodCallExpr{method=="receive"}` 的 `object->inferredType` ∈ 同族）。
2. **依赖 `inferredType`、不做二次推断**：扫描放在 `checkBlock()` **之后**，
   直接读 `inferExpr` 已写在每个表达式节点上的 `inferredType`
   （`src/Sema/Checker/ExprInfer.cpp:78-83`）⇒ 不会产生重复诊断、不会二次副作用。
3. **「块体内」的精确边界（防误报的核心）**：
   - `SpawnStmt`：**不下潜**其任务体（消费者写在任务里合法），但其 `args` / `callExpr`
     仍在外层域求值 ⇒ 照常扫；
   - 嵌套 `SyncStmt` / `SyncForStmt`：**不下潜**（各自独立同步域，内层自己判定；
     `sync thread` 走 `sync_thread_context` 真线程池，本来就不进这个分支）；
   - `FunExpr`：**不下潜**（宁漏勿误）；
   - `if`/`while`/`for`/`loop`/`match`/`try` 的**内联**体：照常下潜（它们与块体同域）。
4. **报错定位**：指向命中的阻塞消费节点（`for` / `.receive()` 那一行），不是 `sync` 那一行。
5. **`sync thread` 天然不报**：`checkSyncStmt` 的 `isThread` 分支在 `:50-54` 提前 `return`。

### 8.2 验证证据

**① 8 变体编译矩阵**（`scripts/f15_repro_channel.ps1` 的复现件，逐个 `aurac … -S`）：

| 变体 | 修复前 | 修复后 | 判定 |
| :--- | :--- | :--- | :--- |
| `a_sync_forin_body` | HANG | `rc=1` + deadlock 诊断 | ✅ 命中 |
| `f_sync_receive_body`（最小复现） | HANG | `rc=1` + deadlock 诊断 | ✅ 命中 |
| `g_syncmax_receive_body` | HANG | `rc=1` + deadlock 诊断 | ✅ 命中 |
| `h_coro_channel_forin_body` | HANG | `rc=1` + deadlock 诊断 | ✅ 命中 |
| `b_sync_forin_inspawn` | OK | `rc=0` | ✅ 不误报 |
| `c_syncfor_forin_body` | OK | `rc=0` | ✅ 不误报 |
| `e_sync_forin_prefilled` | OK | `rc=0` | ✅ 不误报 |
| `d_nosync_forin_body` | rc=1(运行时) | `rc=0`（编译通过） | ✅ 不误报 |

**② 单测**：`aura_tests` **1982 / 1982 passed, 0 failed**（1979 + 3）。
新增 3 条：`SemaChannel.SyncBodySpawnPlusChannelBlockingRejected`（含 `receive()` 与 `for-in` 两个形态，
断言消息含 `deadlock`）、`SemaChannel.SyncBodyChannelLoopWithoutSpawnAccepted`、
`SemaChannel.SpawnTaskBodyChannelLoopAccepted`。

**③ harness**（`scripts/f15_diff_baseline.ps1`，15 样本 × 双轨）：
`PASS=11（全 behavior-equal）DIFF=0 COMPILE_FAIL=0 UNRESOLVED=4（H4–H7 预存不可链接）TIMEOUT=0`，56.0s。

**④ `used/1..6`**：**6/6 OK**（`scripts/f15_used_regression.ps1`）。
关键：`5.aura` 的 `K23: for-in channel`（消费者在 spawn 任务内）**仍然通过**，
输出 `sum: 10` 并继续到 K24 ⇒ 判据未误报。

**⑤ 误伤审计**：`example/used/*.aura` 全部 16 个文件逐个 `aurac -S` ⇒ **全部 `rc=0`，deadlock 命中 0**。

### 8.3 遗留（本批范围外）

1. `send()` 在无缓冲 channel 上同族阻塞，但容量可能来自运行期表达式 ⇒ 静态不可判定，**不报**。
2. `sync for` / `sync for thread` 块体的同族形态未覆盖（brief 限定 `sync 块`）。
3. 嵌套 `sync { }`：「外层有 spawn + 内层无 spawn 的阻塞消费」会漏报（内层按独立域判定）。
4. `Future` 等待形态未覆盖（代码内已留判据位置，未实现）。
5. feature-15 **#25（for-in channel）harness 覆盖**仍缺：可放心用变体 b 的写法补样本（`spawn` 任务内 for-in），
   不要用 `sync thread` + 块体内 for-in（覆盖路径不等价）。

---

**当前状态**：`2026-12-10` 已修复（方案 A：Sema 诊断 + 3 条单测 + 全量回归绿）

---
type: todo_feature
kind:
  - refactor
  - new_feature
  - optimization
module:
  - Runtime
  - CodeGen
  - CMake
status:
  - designing
priority:
  - P1
estimated_effort:
  - XL
blocked_by:
  - "[[feature-15-codegen-state-machine-refactor]]"   # §9 根表化（S5–S9）为硬前置
related:
  - "[[feature-15-codegen-state-machine-refactor]]"
  - "[[feature-16-sync-block-mn-parallel]]"
  - "[[feature-19-io-offload-decoupling]]"
discover_date: 2026-12-05
tags:
  - coroutine
  - fiber
  - switch-context
  - fasm
  - spawn
  - m-n-scheduling
  - io
  - gc-root
  - implicit-await
---

# 【协程执行模型·fiber 上下文】[ ] **主标题：Runtime + 把协程执行载体从「无栈帧 + 单例事件循环」改为可插拔 fiber 上下文（吸收 feature-16 / feature-19）**

> **一句话摘要**：Aura 是「无显式 `co_await`」的隐式挂起语言，这与无栈协程**结构性地冲突**（函数着色、
> `sync` 块裸语句丢弃、worker 上真挂起即 detach 泄漏）。本特性把执行载体改为 **可插拔 fiber 上下文**
> （FASM x64 `switch_context` + 自管栈），并在此之上完成 **spawn 任务体 M:N 并行**（吸收 feature-16）
> 与 **io 执行体 fiber 化**（吸收 feature-19）；语义层与后端解耦，为「字节码 VM → 机器码」留同一接口。

## 1. 背景与动机（Why）

### 1.1 用户场景

- `sync { spawn ... }` 期望**真并行**（当前在事件循环单线程上协作式执行，CPU 密集任务互相挤占）；
- `spawn` 任务体里调用**任意函数**（含 io / 深调用 / 阻塞），期望它像普通函数一样工作；
- 含 `io` 的函数不应被迫变成 `task<R>`。

### 1.2 当前短板（结构性，不是缺功能）

| 现象 | 根因 |
|---|---|
| 函数着色：含 io/协程调用的函数签名被包成 `task<R>` | 无栈协程要求「挂起点编译期可见」，而 Aura **不让用户写 `co_await`** ⇒ 编译器只能全程序反推（`CoroDecide`） |
| `sync` 块内裸协程调用语句**静默丢弃**（bug-99 整族） | lazy `task` 不 resume 就不执行；无 eager 提交原语 |
| `sync thread` worker 内遇到真挂起点 ⇒ **detach 泄漏帧** + stderr（bug-76） | worker 无事件循环，`run_to_completion` 只能单次 resume |
| 无真正 M:N：`sync` 单线程、`sync thread` 手调 `max=` | 单例 `EventLoop` + 单例 IOCP 独占消费 |

> **核心判断**：这一长串症状源于同一个结构冲突——**隐式挂起语言 + 无栈协程**。
> Go 从不做这种全程序分析，因为 goroutine 不改任何函数签名。

### 1.3 预期收益

- **消除任务体内的着色**：fiber 内的所有函数都是普通函数（任意深调用、任意点阻塞、签名不变）；
- **真 M:N**：按提交任务数分配线程 + 工作窃取 + 挂起可跨线程迁移；
- **io 语义统一**：调用点保持**同步外观** ⇒ 错误能正常抛回、顺序天然保持、不再需要「投递 + 不等待」的错误/顺序妥协；
- **后端可插拔**：C++ 阶段用 FASM；未来 VM 用值栈切换（不需要汇编）；机器码阶段复用同一语义接口。

## 2. 预期行为与规范设计（What & How）

### 2.1 目标终态（三层抽象）

```
① 语义层 LogicalChain（跨三阶段稳定）：链节点 = 持久帧（协程/fiber）+ 瞬时帧（普通函数）
② 执行层 ExecutionUnit + ContextSwitch（可插拔）：C++ 用 AuraContext* + FASM；VM 用值栈/帧栈指针
③ 物理层 FiberStack：VirtualAlloc 保留 + 按需提交 + guard page
```

**两条硬边界**：
- **R-A**：语义层不得直接调用 `aura_switch_context`（只能经执行层接口），否则 VM 后端无法替换；
- **R-B**：执行层不得读写语义链（切换是纯寄存器/栈行为），否则汇编里会掺入语义判断。

### 2.2 关键契约（已定稿，详见 plan）

| 契约 | 内容 |
|---|---|
| **`AuraContext` = 精确 256B** | 9 GPR（`rsp` + `rbx/rbp/rdi/rsi/r12-r15`）+ `rip` + **`sehList`** + MXCSR + x87 CW + **XMM6–XMM15**；`static_assert` 固定偏移 |
| **FASM 函数** | `aura_switch_context(from, to)`、`aura_fiber_apply_teb(base, limit)`；`format MS COFF` |
| **TEB 修正** | `NtTib.StackBase` / `StackLimit` / `DeallocationStack`（不改则 SEH 展开、`__chkstk`、`_alloca` 全崩） |
| **SEH 链** | `TEB.ExceptionList` 必须随上下文保存/恢复（每个执行体独立 SEH 链） |
| **栈策略** | **P0/Phase A = 固定 4KB**；**Phase B = 动态**：初始 4KB → 按需扩容 → **上限 1GB** → **GC 时缩容**（滞回 + 只缩已死区） |
| **GC 寄存器根** | fiber 的 8 个 callee-saved GPR 必须可被 GC 修正；**根表化（feature-15 §9）完成后 = 一个 8 槽 `RootFrame`**（精确根，无假根） |
| **构建接入** | CMake 函数 `aura_add_fasm_objects()`：**主动扫描 `*.asm` + 构建期自动汇编 + 独立 `aura_asm` 静态库**；不做预汇编入库 |

### 2.3 一个必须记住的否定结论

> **fiber 不能把「阻塞」变「不阻塞」**：fiber 阻塞时切走的是执行权，承载它的**线程仍卡在 syscall 里**。
> 所以 io fiber 化的收益是**语义收益**（同步外观 / 错误可抛 / 顺序保持），**不是线程收益**；
> 若 io 走同步阻塞 API，N 个并发阻塞仍需 N 条线程。⇒ **写型 io 异步化（IOCP）是 io fiber 化的硬前置**。

## 3. 当前状态与缺口分析（Current State vs Gap）

### 3.1 已核基线（2026-12-05 取证）

| 项 | 事实 | 证据 |
|---|---|---|
| 协程模型 | C++20 无栈，堆帧，`initial_suspend = suspend_always`（lazy） | `runtime/task.h:106` |
| 驱动 | 进程级单例 `EventLoop`（`ready_` queue + 单 mutex） | `runtime/event_loop.h:31-34`、`runtime/task.cpp:107-117` |
| io 完成 | 单例 IOCP，`getCompletion` **独占消费** | `runtime/task.cpp:120-131` |
| worker | 全局 FIFO deque + 单 mutex，**无窃取、无事件循环** | `runtime/thread_pool.cpp:125-203` |
| 真挂起泄漏 | `run_to_completion` 单次 resume，真挂起即 detach 帧 | `runtime/task.h:354-378` |
| GC 停靠粒度 | **线程**（全仓 `fiber` 零命中）⇒ 一线程 N fiber 只需该线程停靠 | `runtime/gc/safepoint.cpp:131-136` |
| 保守扫描面 | `updateAllReferences` **跳过** `stackRoots_`（只标记不修正） | `runtime/gc/compact.cpp:405-406` |
| 汇编现状 | `runtime/` **零汇编**、零 `enable_language(ASM)`、`runtime/coro/` 不存在 | grep/glob 兜底 |
| 构建 | `aura_rt` = STATIC + `GLOB_RECURSE *.cpp`；**单测不链 `libaura_rt.a`**（编进 OBJECT 库 `aura_test_core`） | `runtime/CMakeLists.txt:61-62,79`、`test/CMakeLists.txt:53-63,88` |
| io 形状 | 读型真挂起（`readln` 起 2 个 detach 线程且都**未 `registerThread`**）；写型**全部零 `co_await`** | `runtime/builtin/io.cpp:56-68/83`、`:181-250` |

### 3.2 缺口（本特性的工作量）

1. 无 `AuraContext` / 无 `switch_context` / 无自管栈；
2. 无「执行体」抽象（驱动者硬编码为单例 `EventLoop`）；
3. 无 worker 本地 ready 队列、无工作窃取；
4. io 的物理承载与调用点语义双双耦合在「协程 + 单例事件循环」上；
5. 写型 io 仍是同步阻塞实现（`ofstream` / `cout`）⇒ io fiber 化的前置未具备。

## 4. 依赖与前置条件（Dependencies）

- **硬前置**：[[feature-15-codegen-state-machine-refactor]] **§9（S5–S9 根表化）** ——
  提供 `RootFrame` 精确根。若未完成，§4.3 的寄存器根需退化为「保守修正 + 三判据 + 假根风险」的降级路径。
- **被吸收**：[[feature-16-sync-block-mn-parallel]]（→ 本特性 Phase C）、
  [[feature-19-io-offload-decoupling]]（→ 本特性 Phase D）。
- **相关缺陷**：`bug-76`（sync thread 挂起 detach，blocked）、`bug-99`（sync 块裸协程语句丢弃）、
  `bug-131`（spawn × `gc_force` × `sync join` 挂起，未定位）；`bug-89` 在根表化后很可能自然消失。
- **已知既有缺陷（非本特性引入，需单独登记）**：`readln` 起 2 个 detach `std::thread` 且都未
  `registerThread`，其中一条在 `io.cpp:67` 做 GC 分配（`make_string`）——**Phase D 开工前必须清掉**。
- **外部依赖**：FASM（`D:\fasmw17335\FASM.EXE`，1.73.35 已核）；仅 Windows x64。

## 5. 实现方案与分解步骤（Implementation Plan）

- [ ] **Phase A（探针批，可与 feature-15 并行）**：六项判据
  - [ ] A1：FASM → CMake 函数 → `aura_rt`/`aura_tests` 两处链接全链路（配置期只登记规则，build 期才汇编）
  - [ ] A2：`AuraContext` 寄存器往返（8 GPR + 10 XMM + MXCSR 逐位一致）
  - [ ] A3：TEB / SEH（fiber 内抛异常被本 fiber catch、`_alloca` 正常、栈溢出被 guard 捕获）
  - [ ] A4：GC 寄存器根可修正（指针只活在 callee-saved 寄存器 → compact → 恢复后指向新地址）
  - [ ] A5：跨线程迁移（fiber 在 T1 挂起 → T2 恢复，1000 次无异常）
  - [ ] A6：栈溢出诊断（4KB 固定栈 + guard page 第一机会异常 → 明确报错）
- [ ] **Phase B（fiber 上下文，⭐主目标）**：`ExecutionUnit` 抽象 + `switch_context` + `FiberStack`（4KB 固定 → 后续动态扩缩）
- [ ] **Phase C（spawn M:N）**：worker 本地 ready 队列 + 工作窃取 + 任务体 fiber 化 + 挂起回投
- [ ] **Phase D（io fiber 化）**：专属 io 线程 + fiber 承载；**前置 = 写型 io 改 IOCP 异步化**

> 详细实施方案（接口契约、FASM 代码、CMake 函数、边界表、分步回退）见
> `plan/feature-22-coroutine-fiber-context-draft.md`（草案 v4，约 900 行）。

## 6. 验收标准与回归清单（Acceptance Criteria）

- [ ] **Phase A**：六项探针**全部出明确结论**（可行 / 不可行 / 需改架构）；不允许「推断」代替实测
- [ ] **Phase B**：单 fiber 往返 / 跨线程迁移 / GC 寄存器根修正正确；**ASAN 需插桩 `__sanitizer_*_switch_fiber`**（Phase B 的硬前置）
- [ ] **Phase C**：`sync { N 个 CPU 密集 spawn }` 实测加速比；块结束等待全部；事件循环不被阻塞
- [ ] **Phase D**：bug-99 **五形态**真跑通过；bug-76 出口有**实测**答案；io 调用点同步外观、错误可 catch、同通道顺序保持
- [ ] **全程不变量**：`aura_tests` 0 failed（当前基线 **1945/1945**）+ `example/used/1-6` 6/6 + `example/compile.cmd` rc=0 + GC 压测绿
- [ ] **生成代码形态变化**：逐条列出受影响的测试断言，并说明「旧断言锁的是否为**已废弃行为**」
- [ ] **文档**：`READMEs/11-concurrency.md`（M:N / 隐式 future 段）、`READMEs/13-io-api.md`（io 顺序与错误语义）

## 7. 相关资源与参考（References）

- **实施方案**：`plan/feature-22-coroutine-fiber-context-draft.md`（v4，含 12 节 plan_rule 模板结构）
- **取证报告**：
  - `scripts/f22_p0_research_findings.md`（385 行，GC/构建/协程/io 全量 checkpoint）
  - `scripts/f22_codegen_rooting_findings.md`（228 行，CodeGen 根化机制摸底 → 支撑 feature-15 §9）
- **简报**：`scripts/f22_p0_research_brief.md`、`scripts/f22_codegen_rooting_brief.md`
- **上游**：[[feature-15-codegen-state-machine-refactor]] §9（根表化）、[[feature-14-spawn-sync-context-constraint]]
- **对标**：Go 的 GMP（有栈 goroutine + M:N + netpoller）；Windows Fiber API **不可用**（fiber 绑定线程、不能迁移）

---

**当前状态**：`2026-12-05` 登记（来源：与主人的四轮设计讨论 + 两轮只读取证）。
`status: designing`。**等待评审**；评审通过后：

1. **Phase A 可立即派发**（与 feature-15 的 CodeGen 领地零交集，只新增 `runtime/coro/**` 与两处 CMake 接线）；
2. Phase B 起需等 **feature-15 §9 根表化**完成。

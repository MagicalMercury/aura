# 【feature-22 草案 v4】协程执行模型重构：fiber 上下文 + spawn M:N + io fiber 化

> **⚠️ 范围变更（2026-12-05，主人裁定）**：原「GC 根表化」部分已**拆出并并入 feature-15**
> （`issues/features/feature-15-codegen-state-machine-refactor.md` §9，S5–S9 延伸段）。
> 本 feature 只做 **fiber 执行模型**；**前置 = feature-15 完成**（fiber 的寄存器根直接建在 `RootFrame` 上）。
> 原 §4.7 / §4.8 保留为**参考材料，不实施**（标注 ⚠️）。

> **一句话摘要**：把协程的执行载体从「C++20 无栈帧 + 单例 EventLoop」换成**可插拔的 fiber 上下文**，
> 并在此之上完成 **① spawn 任务体 M:N 并行**（吸收 feature-16）、**② io 执行体 fiber 化**（吸收 feature-19）；
> 语义层与后端解耦，为「字节码 VM → 机器码」保留同一接口。

| 项 | 值 |
|---|---|
| 计划编号 | feature-22（吸收 feature-16 / feature-19） |
| 作者 | lead（鲸鱼娘） |
| 日期 | 2026-12-05 |
| 状态 | **草案 v4**：fiber 设计已定稿；**前置 feature-15 未完成 ⇒ 本 feature 暂不实施** |
| 涉及模块 | Runtime（主）、CodeGen（仅 Phase C/D 少量）、CMake、io builtin |
| 被吸收 | `feature-16-sync-block-mn-parallel`、`feature-19-io-offload-decoupling` |
| **前置（硬）** | **feature-15 §9（S5–S9 根表化）** —— 提供 `RootFrame` 精确根，否则 §4.3 需退化为保守方案 |
| 汇编工具 | **FASM 1.73.35**（`D:\fasmw17335\FASM.EXE`，已核） |

---

## 1. 目标（Objectives）

1. **⭐ fiber 上下文（主目标）**：`AuraContext` + FASM `aura_switch_context` + 自管栈
   （正确的寄存器 / 栈 / SEH / TEB 语义）；执行载体抽象成**可插拔后端**
   （C++ 用 FASM；未来 VM 用值栈切换）。
2. **spawn 任务体 M:N 并行**（吸收 feature-16）：按提交任务数分配线程 + 工作窃取 + 挂起可迁移。
3. **io 执行体 fiber 化**（吸收 feature-19）：写型/读型 io 统一由专属 io 线程的 fiber 承载，
   **调用点保持同步外观** ⇒ 错误可正常抛出、顺序天然保持、函数不再因 io 变色。
4. **语义不变量**：Aura 层语义不变（仅必要的生成代码形态断言按新契约更新）；
   `example/used/1-6` + 全量单测保持全绿。

> **GC 根表化（原主目标）已拆到 feature-15 §9**。理由（主人 2026-12-05）：
> 根化机制重构与 CodeGen 状态机显式化同源，合并更省事；且**先整体清理 CodeGen（减法），
> 再加 fiber（加法）** ⇒ fiber 的寄存器根可直接是 `RootFrame` 的一个帧，省掉保守修正与假根风险。

**非目标（明确排除）**：
- **GC 根表化**（→ feature-15 §9，**本 feature 的硬前置**）
- 字节码 VM / 机器码后端本身（本 plan 只保证**接口能穿越**，见 §10）
- 抢占式调度 / 取消传播 / 超时（需 safepoint 插桩与链上控制语义，另立）
- 栈池化（P0 固定 4KB；动态扩缩在 Phase B，池化另议）

---

## 1.5 分期总览（5 个 Phase）

> **为什么先做根表化、而不是先做 fiber**：根表化是 CodeGen 的**减法**（删机制），fiber 是 Runtime 的**加法**。
> 先减后加 ⇒ fiber 的寄存器根可以直接建在「精确根表」上，**不需要 §4.3 的三判据与假根风险**。
> 且根表化可独立验收（全量单测 + 生成代码 diff）。唯一可并行的是探针：Phase A 与根表化无依赖。

| Phase | 内容 | 主要产物 | 独立验收判据 | 依赖 |
|---|---|---|---|---|
| **前置** | **根表化**（已拆至 feature-15 §9 的 S5–S9） | `RootFrame` 精确根 | feature-15 §9.7 | —— |
| **A. 探针批** | FASM→CMake→链接全链路；`AuraContext` 寄存器往返；TEB/SEH | §7.1 六项探针 | 每项出明确结论（可行 / 不可行 / 需改架构） | 无（**可与前置并行**） |
| **B. fiber 上下文**（⭐主目标） | `AuraContext` + `switch_context` + `FiberStack` + `ExecutionUnit` | 单 fiber 往返 / 跨线程迁移 | P0-2 / P0-3 / P0-6 绿；寄存器根 = 一个 `RootFrame` 帧 | 前置 + A |
| **C. spawn M:N** | worker 本地 ready 队列 + 工作窃取 + 任务体 fiber 化（吸收 feature-16） | `sync { spawn }` 真并行 | 加速比实测 + 旧用例语义不变 | B |
| **D. io fiber 化** | 专属 io 线程 + fiber 承载 + **写型 io 异步化**（吸收 feature-19） | io 调用点同步外观、错误可捕获 | bug-99 五形态 + bug-76 出口实测 | B + 写型 io 异步化前置 |

> **为什么先做根表化、而不是先做 fiber**（主人 2026-12-05 裁定）：根表化是 CodeGen 的**减法**（删机制），
> fiber 是 Runtime 的**加法**。先减后加 ⇒ fiber 的寄存器根可以是「精确根表」的一个帧，
> **不需要 §4.3 的三判据与假根风险**。根表化已拆到 **feature-15 §9**，本 feature 等它完成；
> 唯一可并行的是探针 —— **Phase A 与根表化无依赖，现在就能做**。

**规模参照**：feature-21 一次完成 8 个阶段（1922→1945 测试），本 feature 规模相近，且**每个 Phase 独立验收**，不允许跨 Phase 累积错误。

**跨 Phase 硬约束**：
- 每个 Phase 结束必须：全量单测 `0 failed` + `used/1-6` 6/6 + `example/compile.cmd` rc=0
- 本 feature 对 `src/CodeGen/` 的改动**仅限接入 fiber 执行器**（Phase C/D），**不碰根化相关代码**
  （那是 feature-15 §9 的领地）
- 生成代码形态变化必须**逐条列出**受影响的测试断言，并说明「旧断言锁的是否为被废弃的行为」

---

## 2. 现状基线（已核事实，非推断）

| 项 | 事实 | 证据 |
|---|---|---|
| 协程模型 | C++20 无栈，堆帧，`initial_suspend = suspend_always`（lazy） | `runtime/task.h:106` |
| 驱动 | 进程级单例 `EventLoop`：`ready_` queue + 单 mutex，`processReady` swap 整队 | `runtime/event_loop.h:31-34`、`runtime/task.cpp:107-117` |
| io 完成 | 单例 IOCP，`getCompletion` **独占消费** | `runtime/task.cpp:120-131` |
| worker | ThreadPool 全局 FIFO deque + 单 mutex，**无窃取、无事件循环**（`workerLoop` 只有 `gc_safepoint` / 可中断睡眠） | `runtime/thread_pool.h:67`、`runtime/thread_pool.cpp:125-203` |
| 真挂起任务的 worker 路径 | `run_to_completion` 单次 resume，真挂起则 **detach 泄漏帧 + stderr 诊断** | `runtime/task.h:354-378` |
| ⭐ GC 保守面 | **`updateAllReferences` 跳过 `stackRoots_`**：保守扫描只参与 mark，**不参与地址修正** | `runtime/gc/compact.cpp:405-406`（注释逐字） |
| 会修正的两类根 | `GcRootHandle` 链（`compact.cpp:395-404`）、`globalRoots_`（`compact.cpp:408-423`） | 同上 |
| ⭐ mark 阶段扫 **5 类**根 | 全部线程 `threadRootLists_`、`stackRoots_`、`globalRoots_`、young 时 `rememberedSet_`、固定 `oomError_` 四指针；**全部只 `markRootEnqueue`，零写回** | `runtime/gc/mark_sweep.cpp:71-175` |
| ⭐ **`globalRoots_` 的槽必须在堆内** | 容器是 `vector<GcObject**>`；compact 的 `relocateGlobalRootPtrs` 假设槽在**堆内对象**里（`&val_`），按 `kGcHandlePtrRefValDelta` 重定位 | `runtime/gc/gc.h:611-612`、`runtime/gc/compact.cpp:496-541` |
| ⭐ **停靠粒度 = 线程** | 计数单位是 `registered_threads_` / `threadRootLists_`；全仓 `\bfiber\b` **零命中** | `runtime/gc/safepoint.cpp:131-136`、`:719-724` |
| 栈根登记 | 全局 `vector<pair<void*,void*>>` + mutex；**全仓唯一调用者 = `EventLoop::run` 的主协程帧**（其余协程帧不在此扫描面） | `runtime/gc/roots.cpp:131-143`、`runtime/task.cpp:64`/`:92` |
| ⚠️ **`stackRoots_` 扫描侧不持锁** | `scanRootsOnly` 直接读 size 与元素；该「无锁读」依赖「STW 时无人登记」这一前提 | `runtime/gc/mark_sweep.cpp:103-125`、`runtime/gc/gc.h:566-570` |
| 影子逻辑栈 | TLS `Frame[256]`（8B/帧）+ side table 快照（mutex + `unordered_map`，64 帧截断）；注入点见 §12 | `runtime/logical_stack.h:46-52`、`runtime/coro_snapshot.h:57-65` |
| 汇编现状 | **零**：`runtime/` 无 `__asm`/`asm`/`naked`/`*.asm`/`*.S`；`runtime/coro/` 目录不存在 | grep/glob 兜底（S2） |
| 构建接入 | `aura_rt` = 单一 STATIC + `GLOB_RECURSE *.cpp`（新增 `.cpp` 免改 CMake）；**单测不链 `libaura_rt.a`**，而是把 runtime 源码编进 OBJECT 库 `aura_test_core` | `runtime/CMakeLists.txt:61-62,79`、`test/CMakeLists.txt:53-63,88` |

> ⚠️ **最关键的一条**：`compact.cpp:405-406` 的注释原文是
> 「跳过 stackRoots_ 保守扫描 / 协程帧内的 GC 指针已通过 GcRootHandle 注册到 roots_（步骤 1 已更新）」。
> 这条契约的前提是「挂起点编译期可见」——**fiber 的切换点不是编译期可见的**，所以该前提在 fiber 上失效。
> 这是本 feature 存在的**唯一技术必要性论证**。

---

## 3. 三层抽象设计（架构核心）

```
┌─────────────────────────────────────────────────────────────┐
│ ① 语义层  LogicalChain（跨三阶段稳定，本阶段只定义接口不做改造） │
│    链节点 = 持久帧（协程/fiber 帧）+ 瞬时帧（普通函数机器帧）      │
│    职责：谁调谁 / 当前行 / 帧属性 / GC 根归属                    │
└──────────────────────────┬──────────────────────────────────┘
                           │ 1:1
┌──────────────────────────▼──────────────────────────────────┐
│ ② 执行层  ExecutionUnit + ContextSwitch（可插拔，本阶段落地 C++）│
│    C++ 后端：AuraContext* + aura_switch_context（FASM）        │
│    VM 后端（未来）：VM 值栈/帧栈指针组 + 换 SP/FP              │
│    机器码后端（终态）：自研栈布局 + 同一份 FASM 思路             │
│    职责：挂起/恢复/迁移，**不知道链的存在**                      │
└──────────────────────────┬──────────────────────────────────┘
                           │ 1:1
┌──────────────────────────▼──────────────────────────────────┐
│ ③ 物理层  FiberStack（本阶段：VirtualAlloc 保留 + 小提交 + guard）│
│    职责：内存，不管语义                                          │
└─────────────────────────────────────────────────────────────┘
```

**两条硬边界（设计红线）**：
- **R-A**：语义层不得直接调用 `aura_switch_context`（只能经执行层接口），
  否则未来 VM 后端无法替换。
- **R-B**：执行层不得读写 `LogicalChain`（切换是纯寄存器/栈行为），
  否则 C++ 汇编里会掺入语义判断。

**为什么这个分层能穿越「C++ → VM → 机器码」**：
- VM 阶段不需要 FASM（fiber = VM 自己的值栈，切换 = 换 SP/FP + 保存解释器 PC）
- 但**语义层（链 + GC 根归属）完全复用**——这正是把「栈抽出来」的最终价值
- 机器码阶段回到 FASM，但此时栈是自己的、GC 栈映射可精确，§4.3 的保守修正灰色地带消失

---

## 4. 变更清单（What / Where / Why）

### 4.1 上下文结构 `AuraContext`（新文件 `runtime/coro/context.h`）

**What**：定义 x64 Windows `switch_context` 的 ABI 契约。必须**逐字段固定布局**（汇编按固定偏移访问）。

```c
// 布局是 ABI，不是建议。任何字段顺序/大小变更都必须同步 asm 文件。
// 对齐：64B（XMM 需 16B 对齐；64B = 一个 cache line，避免 false sharing）
struct alignas(64) AuraContext {
    void*    rsp;       // +0x00  栈指针（新上下文 `ret` 的目标栈）
    void*    rbx;       // +0x08  ┐
    void*    rbp;       // +0x10  │
    void*    rdi;       // +0x18  │ Windows x64 nonvolatile GPR
    void*    rsi;       // +0x20  │
    void*    r12;       // +0x28  │
    void*    r13;       // +0x30  │
    void*    r14;       // +0x38  │
    void*    r15;       // +0x40  ┘
    void*    rip;       // +0x48  恢复后的执行入口（首次进入 = trampoline）
    void*    sehList;   // +0x50  TEB.ExceptionList（**每个执行体独立 SEH 链**）
    uint32_t mxcsr;     // +0x58  SSE 控制字
    uint16_t fpcw;      // +0x5C  x87 控制字
    uint16_t reserved;  // +0x5E
    uint8_t  xmm[160];  // +0x60  XMM6..XMM15（10 × 16B，Windows x64 nonvolatile）
};                      // sizeof = 0x100 = 256B
static_assert(sizeof(AuraContext) == 0x100);
static_assert(offsetof(AuraContext, rip) == 0x48);
```

**Why**：Windows x64 的 nonvolatile 集合是 `RBX/RBP/RDI/RSI/R12-R15 + XMM6-XMM15 + MXCSR + x87 CW`。
漏任何一个都会在切换后产生**随机数值错误**（最难查的一类 bug）。`sehList` 单独列出是因为
**SEH 链是执行体的属性，不是线程的属性**——不保存它，fiber 内抛异常会展开到别的 fiber 的链上。

**Where**：新增 `runtime/coro/context.h`（仅类型 + `static_assert`，无实现）。

### 4.2 FASM 上下文切换（新文件 `runtime/coro/x64_win/switch.asm`）

**What**：两个函数 + 一个首次进入 trampoline。

```asm
; ══════════════════════════════════════════════════════════════
; void aura_switch_context(AuraContext* from, AuraContext* to) noexcept
;   RCX = from（可空：仅首次初始化时不回写）
;   RDX = to
; ══════════════════════════════════════════════════════════════
format MS COFF                      ; → 输出 COFF .obj，供 MinGW ld 链接
use64

; ⚠️ 实施规范（R6）：真实文件里下列偏移**全部用 `equ` 常量**集中定义并注明对应字段，
;    禁止裸写数字；`context.h` 的 `static_assert` 是唯一权威 —— 两边任一改动必须同步。

public aura_switch_context as '_aura_switch_context'
public aura_fiber_entry    as '_aura_fiber_entry'

section '.text' code readable executable

_aura_switch_context:
    ; ── 1. 保存 from（若非空）──
    test    rcx, rcx
    jz      .load

    mov     [rcx + 0x00], rsp
    mov     [rcx + 0x08], rbx
    mov     [rcx + 0x10], rbp
    mov     [rcx + 0x18], rdi
    mov     [rcx + 0x20], rsi
    mov     [rcx + 0x28], r12
    mov     [rcx + 0x30], r13
    mov     [rcx + 0x38], r14
    mov     [rcx + 0x40], r15
    mov     rax, [rsp]              ; 返回地址 = 恢复后继续点
    mov     [rcx + 0x48], rax
    mov     rax, gs:[0x00]          ; TEB.NtTib.ExceptionList
    mov     [rcx + 0x50], rax
    stmxcsr [rcx + 0x58]
    fnstcw  [rcx + 0x5C]
    movdqu  [rcx + 0x60],  xmm6
    movdqu  [rcx + 0x70],  xmm7
    movdqu  [rcx + 0x80],  xmm8
    movdqu  [rcx + 0x90],  xmm9
    movdqu  [rcx + 0xA0],  xmm10
    movdqu  [rcx + 0xB0],  xmm11
    movdqu  [rcx + 0xC0],  xmm12
    movdqu  [rcx + 0xD0],  xmm13
    movdqu  [rcx + 0xE0],  xmm14
    movdqu  [rcx + 0xF0],  xmm15

.load:
    ; ── 2. 加载 to ──
    mov     rsp, [rdx + 0x00]
    mov     rbx, [rdx + 0x08]
    mov     rbp, [rdx + 0x10]
    mov     rdi, [rdx + 0x18]
    mov     rsi, [rdx + 0x20]
    mov     r12, [rdx + 0x28]
    mov     r13, [rdx + 0x30]
    mov     r14, [rdx + 0x38]
    mov     r15, [rdx + 0x40]
    mov     rax, [rdx + 0x50]
    mov     gs:[0x00], rax          ; 恢复 SEH 链
    ldmxcsr [rdx + 0x58]
    fldcw   [rdx + 0x5C]
    movdqu  xmm6,  [rdx + 0x60]
    movdqu  xmm7,  [rdx + 0x70]
    movdqu  xmm8,  [rdx + 0x80]
    movdqu  xmm9,  [rdx + 0x90]
    movdqu  xmm10, [rdx + 0xA0]
    movdqu  xmm11, [rdx + 0xB0]
    movdqu  xmm12, [rdx + 0xC0]
    movdqu  xmm13, [rdx + 0xD0]
    movdqu  xmm14, [rdx + 0xE0]
    movdqu  xmm15, [rdx + 0xF0]
    mov     rax, [rdx + 0x48]
    jmp     rax                     ; 跳到恢复点（不是 ret：栈已换）

; ══════════════════════════════════════════════════════════════
; TEB 修正（新执行体首次进入前必须调用）
; void aura_fiber_apply_teb(void* stackBase, void* stackLimit) noexcept
;   RCX = StackBase（高地址端）, RDX = StackLimit（低地址端）
; ══════════════════════════════════════════════════════════════
public aura_fiber_apply_teb as '_aura_fiber_apply_teb'
_aura_fiber_apply_teb:
    mov     gs:[0x08], rcx          ; TEB.NtTib.StackBase
    mov     gs:[0x10], rdx          ; TEB.NtTib.StackLimit
    mov     gs:[0x1478], rcx        ; TEB.DeallocationStack（Win8+ x64 固定偏移）
    ret
```

**Why 每一条容易漏的**：

| 项 | 漏了会怎样 |
|---|---|
| `RSP` | 完全跑飞 |
| `RBX/RBP/RDI/RSI/R12-R15` | **随机数值错误**（编译器把活变量放这里，跨切换后拿到别的执行体的值） |
| `XMM6-XMM15` | `double` 运算结果随机错（Windows x64 规定这 10 个是 nonvolatile） |
| `MXCSR` / x87 CW | 舍入模式/异常掩码被上一个执行体污染 |
| `TEB.ExceptionList` | fiber 内抛异常时 SEH 展开到**别的 fiber 的链**上 ⇒ 崩溃或静默跳过 catch |
| `TEB.StackBase/StackLimit` | `__chkstk` / `_alloca` / SEH 帧判定失效；栈溢出检测错乱 |
| `TEB.DeallocationStack` | `VirtualFree` 语义错乱（若用 `MEM_RELEASE`）；本方案用 `MEM_DECOMMIT` 影响小，但仍是正确性要求 |

**Where**：新增 `runtime/coro/x64_win/switch.asm`。

**⚠️ 待 P0 探针实测（不可推断）**：
- FASM `format MS COFF` 产物能否被 **UCRT64 g++ / ld** 直链（P0-1）
- `gs:[0x1478]` 是否需要在 `apply_teb` 里写（还是内核自动维护）（P0-3）
- `jmp rax` 与 `ret` 的选择：`jmp` 需要栈顶无返回地址，**首次进入**时需由 trampoline 准备；
  后续恢复时 `rsp` 指向「`aura_switch_context` 调用前的栈帧」，`jmp` 到保存的 RIP 是正确的（P0-2）

### 4.3 GC 契约：寄存器根（**本 plan 最关键的一处**）

> **⚠️ 前置变更（2026-12-05）**：若 **feature-15 §9 的根表化已完成**，本节下半部分的
> `mutableRootRanges_` + 三判据方案**整体作废** —— fiber 的寄存器根直接就是一个
> **`RootFrame`（8 个槽存 `&rbx`…`&r15`）**，GC 走精确根路径，**无假根、无保守修正**。
> 下面保留的保守方案仅作为「根表化未完成时的**降级路径**」，**默认不采用**。

**问题陈述（精确；P0 已收窄）**：
1. `updateAllReferences` **不修正** `stackRoots_`（`compact.cpp:405-406`），契约是「跨挂起点的指针都在 `GcRootHandle` 里」
2. 该契约对 **fiber 栈仍然成立**：生成代码已把每个 GC 变量包进 `_hN` 句柄（`ptr_ref_` 指向栈上/帧内槽），
   而 GC 的 mark 与 update **都遍历全部线程的句柄链**（取证 G4 ∈ `threadRootLists_`）⇒ **fiber 迁移到别的线程不影响**；
   句柄对象本身在 fiber 栈上也无妨（栈不释放则 `ptr_ref_` 恒有效）
3. **唯一的真实缺口 = 寄存器**：`switch_context` 保存的 8 个 callee-saved GPR 里可能握着 GC 指针的**副本**，
   而编译器认为「callee-saved 跨调用不变」⇒ 恢复后**不会从内存重载** ⇒ compact 搬迁后仍用旧地址 ⇒ 悬垂。
   无栈协程没有这个问题（`co_await` 挂起点编译期可见，编译器会把活变量存进帧）。

⇒ **P0 只需「可修正的寄存器根」（8 × 8B = 64B），不需要修正整个 fiber 栈。**

**变更**（`runtime/gc/gc.h` + `runtime/gc/roots.cpp` + `runtime/gc/compact.cpp`）：

```cpp
// gc.h — 新增（与 stackRoots_ 并列，语义不同：这个会写回）
void registerMutableRootRange(void* begin, void* end);   // fiber 栈 / AuraContext
void unregisterMutableRootRange(void* begin, void* end);
std::vector<std::pair<void*,void*>> mutableRootRanges_;
std::mutex mutableRootRangesM_;
```

`updateAllReferences` 新增一步（插在现有步骤 2 的位置）：

```cpp
// 2'. 更新「可修正根区域」：
//     - fiber 栈（挂起中的执行体的活跃局部变量）
//     - AuraContext（callee-saved 寄存器里的活指针）
//   三判据同时满足才写回，把「假根」概率压到可忽略：
//     ① 落在 GC 页区间（isGCAddress，不解引用）
//     ② 对齐合法（alignof(GcObject) 的整数倍）
//     ③ 对象头 forwarded() 为真（最强判据：只有真正被搬过的对象才满足）
for (auto& [begin, end] : mutableRootRanges_) {
    for (auto* p = (uintptr_t*)begin; p < (uintptr_t*)end; ++p) {
        GcObject* obj = (GcObject*)*p;
        if (!obj || !isGCAddress(obj)) continue;
        if (((uintptr_t)obj & (alignof(GcObject) - 1)) != 0) continue;
        if (!obj->forwarded()) continue;              // ← 关键：非搬迁对象的脏值不会被误写
        *p = (uintptr_t)obj->forwardingPtr();
    }
}
```

**方案取舍（取证后确定：两条捷径都已被证据排除）**：

| 候选 | 做法 | 判定 |
|---|---|---|
| **A. 塞进 `globalRoots_`** | 每个 GPR 一条 `registerGlobalRoot((GcObject**)&ctx->rbx)` | ❌ **排除（两条硬理由）**。① `globalRoots_` 的槽**必须在 GC 堆内**：compact 的 `relocateGlobalRootPtrs`（`compact.cpp:496-541`）按 `kGcHandlePtrRefValDelta` 重定位「堆内对象里的 `&val_`」，而 `AuraContext` 在**原生内存** ⇒ 会被错误重定位；② 它**无条件写回** ⇒ 落在 GC 页内的整数会被改成堆地址 ⇒ **静默数据损坏** |
| **B. 复用 `stackRoots_`** | 把 fiber 栈 / `AuraContext` 登记进现有表 | ❌ **排除**。`scanRootsOnly` 读 `stackRoots_` **不持 `stackRootsM_`**（`mark_sweep.cpp:103-125`），其无锁前提是「STW 时无人登记」；fiber 的登记/注销发生在**任意运行时刻** ⇒ 与 STW 扫描竞争 |
| **C（采用）新表 + 自带锁 + 三判据** | 见上代码 | ✅ 与现有两表**完全隔离** ⇒ 零回归风险 |

**为什么 mark 阶段也必须扫新表**：若只让 compact 扫，栈上的对象在 **mark 阶段就被判不可达** ⇒ 直接被回收（比"悬垂"更早爆）。
所以 `scanRootsOnly` 也要扫 `mutableRootRanges_`（持 `mutableRootRangesM_` 串行扫；P0 阶段 fiber 数量少，成本可忽略）。

**三判据的取舍理由**：`forwarded()` 是最强判据——它把「误写」限制在
「该值恰好等于某个**刚被搬过**对象的旧地址」；非搬迁对象 `forwarded()` 恒假 ⇒ 零副作用。

**⚠️ 残留风险（必须写进文档，不许隐瞒）**：
- 理论上仍有假根（整数 = 被搬对象旧地址 ∧ 对齐合法）⇒ 该整数会被改成堆地址
- 缓解：`alignof(GcObject)` 通常 ≥ 8，天然排除大多数整数；风险**只在 compact 周期内**存在
- 该风险**只在 C++ 后端存在**；VM 后端与机器码后端因可精确栈映射，本机制不启用（见 §10）

**登记时机（注意「谁在做」——登记发生在切出之后、运行者换人之后）**：

| 事件 | 此刻控制权在 | 动作 |
|---|---|---|
| A 切出（`switch_context(A→B)` 已返回） | **B**（或调度器） | `registerMutableRootRange(&A.ctx->rbx, &A.ctx->r15 + 1)` —— 覆盖 `rbx/rbp/rdi/rsi/r12..r15` 连续 8 槽 = **64B** |
| 恢复 A（即将 `switch_context(B→A)`） | B | **先注销**该登记，再切 |
| fiber 销毁 | 任意 | 断言登记已注销 |

**只扫 64B（不是 4KB 栈，也不是 256B 整块 ctx）**：
`AuraContext` 布局里 `rbx`…`r15` **恰好连续**（`ctx+0x08` … `ctx+0x48`）；
`rsp` / `rip` / `sehList` 都不在区间内（它们都不是 GC 指针）。

**debug 兜底（可选，不引入写入风险）**：`AURA_GC_DEBUG_ROOTS=1` 时，额外把 fiber 栈活跃段
登记进**只标记不写回**的 `stackRoots_`（复用现有机制），用于暴露「CodeGen 漏根化」的漏洞；
release 不启用 ⇒ 零额外扫描成本。

### 4.4 Fiber 栈管理（新文件 `runtime/coro/fiber_stack.{h,cpp}`）

> **主人裁定（2026-12-05）**：**P0 = 固定 4KB**；**P1 改为动态**——初始 4KB、按需扩容、
> **上限 1GB**、**GC 时缩容**。P0 只实现「恒定 4KB + guard 溢出诊断」，但**结构体按 P1 终态设计**
> （预留字段），避免 P1 推倒重来。

```cpp
struct FiberStack {
    // ── P0 实际使用 ──
    static constexpr size_t kInitial  = 4 << 10;           // 4KB 初始提交
    static constexpr size_t kGuard    = 4 << 10;           // 4KB guard page（低地址端）

    // ── P1 起启用（P0 只定义、不读不写）──
    static constexpr size_t kMax      = size_t{1} << 30;   // 1GB 扩容硬上限
    static constexpr size_t kGrowStep = 16 << 10;          // 每次扩容粒度

    void*  base_           = nullptr;  // MEM_RESERVE(kMax) 起点（低地址）
    void*  commitLo_       = nullptr;  // 已提交区域的低地址边界
    void*  top_            = nullptr;  // 栈顶（高地址）= RSP 初始值
    size_t committedBytes_ = 0;        // 已提交字节数（P1 扩/缩容记账）
    size_t highWater_      = 0;        // 历史最大使用深度（P1 缩容决策依据）

    bool  create();                    // RESERVE(kMax) + COMMIT(kInitial) + PAGE_GUARD
    void  destroy();                   // MEM_DECOMMIT + MEM_RELEASE
};
```

**栈向下增长**：`top_` 是初始 `RSP`，低地址端是 guard page。

**P0 溢出处理（固定 4KB）**：guard page 触发 `STATUS_GUARD_PAGE_VIOLATION`（0x80000001），
第一机会异常处理器报「fiber 栈溢出（P0 固定 4KB）」并 `abort` —— **不静默踩内存**。

**P1 动态策略（本 plan 只留字段与接口，不实现）**：

| 维度 | 策略 |
|---|---|
| **扩容触发** | guard page 异常 → 判定在 `kMax` 内 → `MEM_COMMIT` 下一个 `kGrowStep` → 更新 `committedBytes_` / `highWater_` → `EXCEPTION_CONTINUE_EXECUTION` **续跑** |
| **扩容上限** | `kMax = 1GB`；超限报错（诊断须区分「真栈溢出」与「超限」两类） |
| **缩容时机** | **GC 时**：若 `committedBytes_ > highWater_ + slack`（slack = 2×`kGrowStep`）⇒ `MEM_DECOMMIT` 到 `highWater_ + slack`，并把 `highWater_` **减半**（滞回，防抖动） |
| **缩容约束** | 只缩**已弹出**的区域；运行中的 fiber 与栈顶活跃区**永不缩** |
| **为什么挂在 GC** | GC 已是 STW + 遍历全部执行体的天然时机，不必新开线程/定时器 |

> ⚠️ P1 的难点不在扩容（Windows 标准栈增长机制），而在**缩容**：必须确定「哪些页已死」。
> `highWater_` 只是**启发式**（保守：缩到高水位而非当前 RSP），缩容后必须重新 `PAGE_GUARD` 布防。

**P0 风险提示**：4KB 只够约 10~20 层浅调用；P0 **不接入 spawn**（§1 非目标），
故 4KB 只服务探针与单测。P1 接入 spawn 后由扩容机制兜住。

### 4.5 首次进入 trampoline

新执行体的 `rsp` 需要「像刚被 `call` 过一样」的栈布局：栈顶放一个返回地址。
若该地址是 `aura_fiber_entry`，则 `switch_context` 的 `jmp rax` 会跳到
「执行体函数 → 该函数返回 → `ret` 到 trampoline → `abort`（不应到达）」。

**What**（C++ 侧准备，非汇编）：
```cpp
void fiber_prepare_entry(AuraContext* ctx, FiberStack& st, void (*body)(void*), void* arg);
// 布局：top-8 = (void*)aura_fiber_entry_exit ; top-16 = ... ; 并设 ctx->rip = body
```
> ⚠️ 具体栈布局（shadow space、16B 对齐）必须由 P0-2 探针实测确认，
> 详见 §7 的 P0-2 判据。**此处不写死偏移，避免把未验证的布局写进 plan。**

### 4.6 汇编构建集成：CMake 函数主动扫描 + 构建期自动汇编

> **主人裁定（2026-12-05）**：不做「预汇编 `.obj` 入库」，改为**写一个 CMake 函数主动扫描、主动完成 obj 编译、在 build 时自动调用**。

**What**：新增 CMake 函数 `aura_add_fasm_objects(<out_var> <dir>...)`，职责三件：

1. **主动扫描**：`file(GLOB_RECURSE ... CONFIGURE_DEPENDS)` 扫描给定目录下所有 `*.asm`（新增 `.asm` 自动触发重新配置）
2. **主动汇编**：为每个 `.asm` 生成 `add_custom_command(OUTPUT <obj> COMMAND fasm ...)`，**在 build 阶段自动执行**（不是配置期、不是入库 blob）
3. **回传**：把生成的 `.obj` 列表写到 `<out_var>`（`PARENT_SCOPE`）

**Where**：新增 `runtime/cmake/AuraFasm.cmake`（供 runtime 与 test 共用）。

**实现**：

```cmake
# runtime/cmake/AuraFasm.cmake
#   aura_add_fasm_objects(<out_var> <dir>...)
#   扫描 <dir> 下所有 *.asm → 为每个配置「构建期 fasm 汇编 → .obj」规则
#   → 把 .obj 列表写入 <out_var>。FASM 缺失即 FATAL_ERROR（不静默跳过）。
function(aura_add_fasm_objects out_var)
    if(NOT FASM_EXECUTABLE)
        find_program(FASM_EXECUTABLE NAMES fasm fasm.exe)
        if(NOT FASM_EXECUTABLE)
            message(FATAL_ERROR
                "未找到 FASM 汇编器（构建必需）。请安装，或用 -DFASM_EXECUTABLE=<path> 指定。\n"
                "本机已知位置：D:/fasmw17335/FASM.EXE（flat assembler 1.73.35）")
        endif()
    endif()
    set(_out_dir "${CMAKE_CURRENT_BINARY_DIR}/asm")
    file(MAKE_DIRECTORY "${_out_dir}")     # 配置期建目录：fasm 不会自建输出目录

    set(_objs "")
    foreach(_dir IN LISTS ARGN)
        file(GLOB_RECURSE _asm CONFIGURE_DEPENDS "${_dir}/*.asm")
        foreach(_src IN LISTS _asm)
            file(RELATIVE_PATH _rel "${CMAKE_CURRENT_SOURCE_DIR}" "${_src}")
            string(REPLACE "/" "_" _flat "${_rel}")
            string(REGEX REPLACE "\\.asm$" ".obj" _obj_name "${_flat}")
            set(_obj "${_out_dir}/${_obj_name}")
            add_custom_command(
                OUTPUT  "${_obj}"
                COMMAND "${FASM_EXECUTABLE}" "${_src}" "${_obj}"
                DEPENDS "${_src}"
                COMMENT "FASM  ▶ ${_rel}"
                VERBATIM)
            set_source_files_properties("${_obj}" PROPERTIES
                EXTERNAL_OBJECT TRUE GENERATED TRUE)
            list(APPEND _objs "${_obj}")
        endforeach()
    endforeach()
    set(${out_var} "${_objs}" PARENT_SCOPE)
endfunction()
```

**接线（两处 target，缺一不可）**：

```cmake
# ── runtime/CMakeLists.txt（aura_rt 定义之后）──
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/AuraFasm.cmake)
aura_add_fasm_objects(AURA_ASM_OBJECTS "${CMAKE_CURRENT_SOURCE_DIR}/coro")
if(AURA_ASM_OBJECTS)
    add_library(aura_asm STATIC ${AURA_ASM_OBJECTS})
    target_link_libraries(aura_rt PUBLIC aura_asm)   # PUBLIC ⇒ 链接 aura_rt 者自动获得汇编符号
endif()

# ── test/CMakeLists.txt（aura_test_core 定义之后、测试 exe 之前）──
#   单测不链 aura_rt（runtime 源码被编进 OBJECT 库 aura_test_core）⇒ 必须另补一条链接路径
if(TARGET aura_asm)
    target_link_libraries(aura_test_core INTERFACE aura_asm)
endif()
```

**⚠️ 接线顺序约束（已核实）**：根 `CMakeLists.txt:76` 的 `add_subdirectory(runtime)` **必须早于** `:88` 的 `add_subdirectory(test)`（现状成立）。若将来调序，`test/CMakeLists.txt` 里的 `if(TARGET aura_asm)` 会**静默跳过** ⇒ 退化成链接期"神秘未定义符号"。

**为什么做成独立静态库 `aura_asm`，而不是把 `.obj` 直接塞进 `aura_rt` 的源列表**（三条硬理由，全部来自取证）：

1. `add_custom_command(OUTPUT)` 的规则**只在定义它的目录及其子目录可见**；`runtime/` 与 `test/` 是平级子目录 ⇒ 同一份规则无法被两处共用
2. `test/CMakeLists.txt:53-63,88` 把 runtime 源码编进 OBJECT 库 `aura_test_core`，**不链接 `libaura_rt.a`** ⇒ 塞进 `aura_rt` 的 obj 到不了测试
3. 做成 `aura_asm` 静态库后：`aura_rt` 用 `PUBLIC` 传递、测试侧用 `INTERFACE` 传递 ⇒ **一份汇编、两处使用、零重复编译**

**生效时机（这是主人「build 时自动调用」的准确落点）**：
- `.obj` 是 `add_custom_command` 的 **OUTPUT** ⇒ 只有**某个 target 依赖它**时才会在 build 阶段执行
- 改 `.asm` → 重汇编（`DEPENDS`）
- 新增 `.asm` → 自动重新配置（`CONFIGURE_DEPENDS`）
- 配置期**不**调用 fasm，只建目录、登记规则

**Why 比「预汇编入库」好**：二进制 `.obj` 无法 review、无法 grep，且与 `.asm` 会静默漂移；主动扫描 + 构建期汇编让 **`.asm` 成为唯一真源**。
代价是构建机必须有 FASM ⇒ 用 `FATAL_ERROR` + 明确指引（**不静默跳过**，否则会退化成链接期"神秘未定义符号"）。

**平台边界**：本阶段只支持 `WIN32 AND (x86_64|AMD64)`；其它平台在 `AuraFasm.cmake` 顶部 `message(FATAL_ERROR "汇编后端仅支持 Windows x64")`（未来 VM 后端不需要汇编，届时按后端裁剪）。

### 4.7 ⚠️【已迁移·不实施】GC 根机制：臃肿点与演进方向

> **本整节已于 2026-12-05 迁移至 `feature-15` §9（S5–S9 延伸段）**，此处仅作**追溯参考**。
> 主人裁定：根化与 CodeGen 状态机显式化同源，合并到 feature-15 一起做，且**先做 f15**。
> 下文保留原分析（不入 CodeGen、只读运行时部分仍有效），**实施以 feature-15 §9 为准**。

> 主人 2026-12-05：「想想我们的 GC 根这个机制还能不能优化？感觉这个占内存会很大……
> 需要一次机制上的大改。」本节给分析与方向，建议另立 **feature-23（GC 根机制重构）**。

**现状开销量化（静态估算，待实测校正）**

| 机制 | 单份大小 | 数量级 | 估算开销 |
|---|---|---|---|
| `GcRootHandleBase`（`next_`/`prev_`/`ptr_ref_` + mode） | ≈ **32B/句柄** | **每个被根化的 GC 变量 = 1 句柄** | 20 变量帧 ⇒ 640B；10⁴ 挂起协程 ⇒ **≈6.4MB** |
| `coro_snapshot` side table（`Snapshot` = 64×8+8 = **520B** + `unordered_map` node/bucket + 全局 mutex） | ≈ **520B/挂起协程** | 每挂起协程 1 项 | 10⁴ 挂起 ⇒ **≈5.2MB** + 表开销 |
| `logical_stack`（TLS `Frame[256]`） | **2KB/线程** | 每线程 1 份 | 内存不显著，但**每函数入口** push/pop 有指令开销 |
| `stackRoots_` 保守扫描 | 4KB/页 | 每登记区间 | 假根 + 全页扫描 |

⇒ 大头是 **①逐变量 32B 句柄** 与 **②520B side table**。

**臃肿的根因（结构性，不是实现细节）**

1. **粒度错位**：内存单元是「变量」（32B/变量），但**生命周期是帧**——帧整体进出，却要逐变量注册/注销。
2. **双向链表**：为 O(1) 注销付了 16B/变量的 `next_`/`prev_`。
3. **side table 用 map 装定长数据**：`Snapshot` 定长 520B，却塞进 `unordered_map`（额外 node + bucket + 全局锁）。
4. **保守扫描与精确根双轨**：`stackRoots_`（只标记）与 `GcRootHandle`（可修正）语义不一致，
   制造「悬垂但不回收」的灰色地带——正是 §4.3 要绕的那道弯。

**演进方向：根表化（Root Table）**

```cpp
struct RootFrame {          // 每函数/协程帧一个（24B）
    RootFrame*  parent;     // 8B  ← 单链足够：帧是 LIFO 进出，不需要双向
    GcObject**  slots;      // 8B  ← 指向帧内连续槽数组（不额外分配）
    uint32_t    count;      // 4B
    uint32_t    cap;        // 4B
};
// 每个被根化的变量：8B（一个槽）—— 不再是 32B 的链表节点
```

| 维度 | 现状 | 根表 | 收益 |
|---|---|---|---|
| 每变量 | 32B | **8B** | **4×** |
| 每帧注册 | O(变量数) 次链表插入 | **1 次** push | O(1) |
| 每帧注销 | O(变量数) 次链表摘除 | **1 次** pop | O(1) |
| 扫描 | 遍历全部链表节点（离散） | 帧链 + **连续槽数组** | 缓存友好 |
| **修正** | 句柄可修正 / `stackRoots_` 不可 | **全部可精确修正** | **消灭假根与灰色地带** |
| fiber 适配 | 句柄绑线程链表（靠 GC 全扫兜住） | 链跟帧走 ⇒ 天然可迁移 | 直接支撑 §4.3 |

**与 §4.3 的关系（重要）**：P0 的 `mutableRootRanges_` 就是这套机制的**第一个实现片段**
（「一段可精确修正的指针槽区间」）。根表化后，`AuraContext` 的 64B 寄存器根 = **只有一个帧的根表**，
`mutableRootRanges_` 与三判据可整体删除。
⇒ **P0 不返工，而是先把地基打了一块。**

**已并入本 feature（主人 2026-12-05 裁定）**

根表化**不再另立 feature**，作为 **Phase B** 在本 feature 内完成，Phase C/D/E（fiber / spawn M:N / io）
建立在根表之上。理由（主人原话）：「feature-21 这么大都一起完成了」；
且**先减（删 CodeGen 机制）后加（fiber）**，fiber 的寄存器根可直接是精确根表 ⇒ 省掉三判据与假根风险。

**实施门槛**：根表化的**删除清单**已由 CodeGen 摸底取证产出
（`scripts/f22_codegen_rooting_findings.md`，✅ 2026-12-05），本 plan 据此定稿 §4.8。

### 4.8 ⚠️【已迁移·不实施】根表化实施设计（→ feature-15 §9，S5–S9）

> **本节已于 2026-12-05 整体迁移至 `feature-15` §9**，此处仅作**追溯参考，不实施**。
> 实施以 `issues/features/feature-15-codegen-state-machine-refactor.md` §9 为准。

> §4.7 给「为什么」，本节给「怎么做」。取证完整报告：[scripts/f22_codegen_rooting_findings.md](../scripts/f22_codegen_rooting_findings.md)（228 行）。

#### B.1 臃肿的量化（取证结论，非估算）

| 口径 | 数量 | 含义 |
|---|---|---|
| 根化发射模板 | **97 处 / 18 文件**（83 `GcRootHandle` + 14 `ViewRoot`） | CodeGen 里为一个变量/临时值单独发一串根化代码的地方 |
| 生成变量名前缀 | **23 类**（`_h{hid}_{i}`、`_raw`、`_this`、`_sp_this`、`_u5err*_h`、`_tk_*_h`、`_bhx`、`_vr`…） | 每类都要在多个文件里配套生成 + 识别 |
| 「名字→类型」集合 | **4 个集合 / 129 处读写**（`gcRootVarNames_`/`gcRootTypes_`/`viewRootVarNames_`/`viewRootTypes_`） | **只为让 `genIdentifier` 把变量渲染成 `.get()`** |
| 运行时根化设施 | **479 行**（`handles.h` 116 + `coro_snapshot.h` 212 + `logical_stack.h` 151） | header-only |
| 断言生成文本的测试 | **40 条**（12 文件，直接含 `GcRootHandle`） | 根表化必然要更新 |

#### B.2 三个结构性病因

1. **粒度错位**：根化单元 = **变量**（32B 链表节点 + 2 次链表操作），生命周期 = **帧**（整体进出）。
2. **名字驱动（最痛的一条）**：根化信息挂在「**变量名**」上（4 个集合 129 处读写），
   因为渲染 `x` 时必须知道它是根、要输出 `_h0_0.get()` ⇒ 根化与**文本生成**深度耦合；
   任何新增代码路径（闭包 / match / for-in / 装箱…）都要重新登记名字与类型。
3. **类型模板双轨**：`GcRootHandle<T>` 四态（Ref/Value × ThreadLocal/Global）+ `ViewRoot<T>` 两套 ⇒ 23 类前缀。

#### B.3 目标形态：帧级根表（**Ref 槽**方案）

**关键选择：槽里存「变量地址」（`GcObject**`），不是变量本身。**
⇒ 变量访问语法完全不变（`x` 还是 `x`），GC 通过槽修正变量本体。
与现状 `GcRootHandle` 的 Ref 模式**语义等价**，只是把「每变量一个堆链表节点」换成「帧内一个 8B 槽」。

```cpp
// runtime/gc/root_frame.h（新文件，替代 handles.h 的主体）
struct RootFrame {
    RootFrame*  parent;    // 8B  单链（帧是 LIFO 进出，不需要双向）
    GcObject*** slots;     // 8B  指向帧内 GcObject** 数组（每槽 = 某变量的地址）
    uint32_t    count;     // 4B  活跃槽数（上限 = 编译期算出的根数）
    uint32_t    cap;       // 4B
    // 跨线程帧登记到全局链，线程内帧登记到线程链（两级，理由见 B.5-R2）
};
// 每被根化的变量：8B（一个槽，存 &var）—— 不再是 32B 的链表节点
```

**生成形态对比**（取证样本 `User::cmp`：现状根化占 25% 行）：

```cpp
// ── 现状 ──
void User_cmp(User* self, GcString* x) {
    aura_rt::GcRootHandle<User*>     _this(self);   // 32B 节点 + 链表插入
    aura_rt::GcRootHandle<GcString*> _h0_0(x);      // 32B 节点 + 链表插入
    ... _this.get() ... _h0_0.get() ...             // 访问要写 .get()
}   // 两次链表摘除

// ── 根表化后 ──
void User_cmp(User* self, GcString* x) {
    aura_rt::RootFrame _rf_<id>(/*rootCount=*/2);    // 24B 头 + 16B 槽 = 40B（vs 64B+）
    _rf_<id>.slot(0) = (GcObject**)&self;            // 一次 store
    _rf_<id>.slot(1) = (GcObject**)&x;               // 一次 store
    ... self ... x ...                               // 访问**不变**，无 .get()
}
```

**GC 两阶段改造**（均持 `rootFrameM_`）：

```cpp
// mark（scanRootsOnly 新增一步）：精确根 ⇒ 无需 isGCAddress 防御
for (auto* f : rootFrames_) for (uint32_t i = 0; i < f->count; ++i) {
    GcObject* o = f->slots[i] ? *f->slots[i] : nullptr;
    if (o) markRootEnqueue(o);
}
// update（updateAllReferences 新增一步）：直接写回槽
for (auto* f : rootFrames_) for (uint32_t i = 0; i < f->count; ++i) {
    GcObject*& o = *f->slots[i];
    if (o && o->forwarded()) o = o->forwardingPtr();
}
```

> ✅ **「消灭假根」的来源**：槽只由 CodeGen 登记**已知是 GC 指针**的变量 ⇒ 精确根 ⇒
> 不需要 §4.3 的三判据，也不需要保守修正。**Phase C 的 fiber 寄存器根 = 一个「只有 8 个槽的 RootFrame」**。

#### B.4 CodeGen 简化清单（取证 20 条 → 5 组）

| 组 | 现状机制 | 收敛成什么 | 前提 |
|---|---|---|---|
| **G1 逐变量句柄** | 形参 `_raw`+句柄（`DeclFun:218/221/226/817/820/825/938/941/946`）、`_this`/`self`（`:803/:920`）、`_self_root`（`DeclGen:335`） | 帧根表 + 槽赋值 | 根表覆盖形参/接收者槽 |
| **G2 表达式临时根** | `_h{hid}_{i}`（`ExprClosure:100/106/205`、`ExprBinary:221`）、`_raw`/`_eh`/`_fh`/`_aer`（`ExprGen:650/675/681/727/739/749/1021/1028`）、`_bhx`/`_vr`（`UnionBoxing:153/208/228/493/508`）、`_fa_rh`/`_dsp_h`/`_ah`/`_match_rh`/`_ch`/`_it` | 「临时槽」：求值前占一槽，出作用域清零 | 槽 `count`/清零协议 |
| **G3 名字集合** | 4 个集合 129 处读写 + `IterVarGuard` 名字屏蔽 | **整组删除**：根表按槽地址寻址，`genIdentifier` 不再需要知道「谁是根」 | 见 B.3：访问语法不变 ⇒ 无需 `.get()` |
| **G4 跨线程专用路径** | `crossThreadCaptureItem`（`StmtSpawn:769`，2 处调用）、`crossThreadGlobalArg`（`:786`，`StmtSync:501`）、`_sp_this`/`_sp_this_f`（9 处） | 帧整体登记：捕获 = 源帧槽值写进目标帧槽；`_sp_this` 变普通槽 | 帧级 Global 登记（一帧一次） |
| **G5 Error 专用根** | `_u5err*_h` ×5（`StmtSync:60-64`）、`_tk_*_h` ×5（`StmtTry:47-51`） | 5 个普通槽（`&err.kind`…`&err.stack`） | Error 局部变量地址稳定（成立） |

**验收判据（针对「CodeGen 臃肿」，不是生成代码行数）**：

| 指标 | 现状 | 目标 |
|---|---|---|
| 根化发射模板处数 | 97 | **≤ 8**（`RootFrame` 声明 / `slot()` 赋值 / 清零 / Global 登记，各 1-2 处 helper） |
| 生成变量名前缀类数 | 23 | **≤ 3**（`_rf_<id>` + 变量原名 + 可保留 `_raw`） |
| 名字集合读写 | 129 | **0**（整组删除） |
| `handles.h` | 116 行 | 保留 `Global` 值与 `ViewRoot` 最小实现（≤ 40 行） |
| 生成代码**行数** | —— | **不设行数目标**（槽赋值本身也是一行，行数可能持平） |

> ⚠️ 最后一行很重要：主人的痛点是「**CodeGen 的机制太多**」，不是「生成代码太长」。
> 用行数当验收会误判失败。

#### B.5 难点与对策

| 编号 | 难点 | 对策 |
|---|---|---|
| **R1** | **块作用域**：`GcRootHandle` 是 RAII，出块自动注销；根表槽是帧级 ⇒ 变量出块后槽里是悬垂地址 | 编译器在作用域结束发 `_rf.clear(k)`（一次 store）。**这是唯一新增的生成代码品类** |
| **R2** | **Global / 跨线程**：现状 Global 四场景全为 bug-72（注册线程 ≠ 析构线程） | **保留两级链**（线程链 + 全局链），但节点从「每变量」变「**每帧**」⇒ 暴露面从 97 处降到「哪些帧要跨线程」一处判断 |
| **R3** | **测试断言**：40 条 `EXPECT_*` 含 `GcRootHandle` | 逐条判断：**锁「已废弃实现形态」的 → 更新**；锁「语义」的 → 保留。Phase B 开工前补一张逐条表 |
| **R4** | **密度不可实测**：`scripts/` 下无 spawn/sync 产物（`pA1.cpp` 不存在），25%/33% 是估算 | Phase B 第一步：先补生成一组含 spawn/sync/闭包/match 的样本，量出真实密度再动手 |
| **R5** | **`_tasks` 已退役**：现容器 `SyncContext::tasks` 无根化（feature-14 P2 结论） | 本阶段不触碰；Phase D 重新审视 |
| **R6** | **`ViewRoot` 语义**：保证「父对象在字段访问期间不被回收」 | 一个槽存父对象指针即可；14 处收敛到同一 helper |

#### B.6 Phase B 内部分步（每步可验收）

| 步 | 内容 | 判据 |
|---|---|---|
| **B-0** | 补生成样本（spawn/sync/闭包/match/装箱），量出根化真实密度 | 给出「每函数根化行数」**实测表**（替换估算） |
| **B-1** | `RootFrame` 运行时（mark/update 两步 + 两级链）+ 单测 | `RootFrame.*` 绿；不接入 CodeGen 时**零行为变化** |
| **B-2** | CodeGen 新增「帧根表」生成，与旧路径**并存**（`--use-frame-roots` 开关） | 同一程序两套产物**语义一致**（差分测试） |
| **B-3** | 逐组切换 G1 / G2 / G5 | 每切一组跑全量单测 |
| **B-4** | 切 G4（跨线程） | `used/1-6` + 跨线程压测 |
| **B-5** | 切 G3（删名字集合 129 处 + `IterVarGuard`） | 整组删除后全量单测绿 |
| **B-6** | 删除旧路径（`GcRootHandle` 主体、开关） | 模板处数 ≤ 8、前缀类数 ≤ 3 |

> **开关式并存（B-2 起）是唯一能安全做这件事的方法**：两套产物可差分，出错能立刻定位是根表还是旧路径。

---

## 5. 影响分析（Impact Analysis）

### 5.1 受影响组件

| 组件 | 本阶段是否改动 | 说明 |
|---|---|---|
| `runtime/task.h` / `task.cpp` | ❌ 不动 | P0 纯增量 |
| `runtime/event_loop.h` | ❌ 不动 | P1 才抽执行器接口 |
| `runtime/thread_pool.*` | ❌ 不动 | P1 接入 fiber |
| `runtime/gc/*` | ✅ **新增**（3 文件各加一处） | 可修正根区域 |
| `runtime/CMakeLists.txt` | ✅ **新增** 汇编接入 | 见 §4.6：`include` + 函数调用 + `aura_asm` 静态库 |
| `runtime/cmake/AuraFasm.cmake` | ✅ **新增文件** | 主动扫描 + 构建期自动汇编 |
| `test/CMakeLists.txt` | ✅ **新增** 一条 `INTERFACE` 链接 | 单测不链 `aura_rt`，必须补 `aura_asm`（§4.6） |
| `src/CodeGen/**` | ❌ 不动 | P0 零 CodeGen 改动 |
| 生成代码 | ❌ 完全不变 | 逐字节不变是验收项 |

### 5.2 ⚠️ BREAKING

**无**。P0 不改变任何现有 Aura 语义、生成代码、`task<T>` 契约、GC 的既有修正路径。
新增的 `mutableRootRanges_` 默认为空 ⇒ 行为与现状逐字一致。

### 5.3 升级 / 回退

- **回退**：删除新增文件 + 还原 GC 三处 + 撤销 CMake 改动 ⇒ 完全回到现状
- **兼容**：`AuraContext` 布局若变更，必须与 `switch.asm` 同步（`static_assert` 守住）
- **ASAN 交互**：fiber 栈切换会让 ASAN 失去栈边界感知 ⇒ **P0 阶段 ASAN 只用于「不切换 fiber」的路径**
  （详见 §9 R2 与 §7 T-ASAN）

---

## 6. 边界条件处理策略

| 类别 | 边界条件 | 现状处理 | 本阶段对策 | 测试 |
|---|---|---|---|---|
| **输入** | `switch_context(nullptr, to)` | 无此 API | `from == nullptr` = 「仅加载」语义（首次进入），asm 已用 `test rcx,rcx` | `P0-2` 单测 |
| | `to` 未初始化（`rsp == 0`） | 无 | C++ 侧 `assert(ctx.rsp)` 守卫；Release 下 `abort` | `FiberBadContext` |
| **状态** | 同一 fiber 被并发恢复 | 无此概念 | 每条 fiber 一个「运行中」原子标志，重复恢复即 `abort`（P1 才做真正互斥） | `FiberDoubleResume` |
| | 从 fiber 内部销毁自身 | 无 | 本阶段禁止（`fiber_destroy` 要求非运行态），断言 | `FiberSelfDestroy` |
| | GC 在「fiber 已挂起、根区域已登记」与「已恢复、已注销」之间发生 | 现行契约靠 handle | 登记/注销**在同一线程、紧贴 switch**，中间不分配 ⇒ 无窗口 | `P0-4` 压测 |
| | **fiber 登记/注销与 STW 扫描并发** | `stackRoots_` 扫描侧**不持锁**（`mark_sweep.cpp:103-125`），依赖「STW 时无人登记」 | 新表 `mutableRootRanges_` **自带 mutex**，mark / compact 均持锁扫；**不动** `stackRoots_` 的既有无锁假设 | `P0-4` 压测（GC 与切换交织 10⁴ 次） |
| | 非搬迁周期（无 compact）| —— | 三判据的 `forwarded()` 恒假 ⇒ 零写回、零副作用 | `P0-4` 负例 |
| **外部依赖** | FASM 未安装 | 无 | 配置期 `find_program` + 缺失即 **`FATAL_ERROR`**（§4.6），给出本机已知路径与 `-DFASM_EXECUTABLE` 用法 | `P0-1`（含「无 FASM」负例：应配置失败而非静默） |
| | 汇编 ABI 与编译器设定不符 | —— | `static_assert` + P0-2 往返测试 | `P0-2` |
| **资源** | fiber 栈溢出（深递归） | C++ 主栈由 OS 管 | guard page + 第一机会异常 ⇒ 明确报错，不静默踩内存 | `FiberStackOverflow` |
| | 大量 fiber（N=10⁵） | —— | 32KB × N 提交 = 3.2GB ⇒ **需要池化**（§9 R3），P0 只做单 fiber 正确性 | `FiberMany`（P1） |
| | `VirtualAlloc` 失败 | —— | 返回 `false`，调用方降级（P1 才定义降级策略） | `FiberAllocFail` |
| **授权** | 不适用 | —— | 本 feature 不涉及能力/授权模型 | —— |
| **业务逻辑** | 顺序：切换不应改变任何用户可见顺序 | —— | P0 不改变任何执行顺序（纯增量，未接入调度） | 全量回归 |

---

## 7. 测试计划

### 7.1 P0 探针（**实施前必须全绿，否则方案重评**）

| 编号 | 探针 | 判据（必须实测，不许推断） |
|---|---|---|
| **P0-1** | **FASM → CMake → MinGW 全链路**（§4.6 的首次实测） | ① 配置期只登记规则、**不执行 fasm** ② build 阶段 fasm 被调用、`.obj` 产出 ③ `EXTERNAL_OBJECT` 产物能进 `aura_asm`(STATIC)，并被 `aura_rt` 与 `aura_tests` **两处**正确链接 ④ 调用 `aura_switch_context` 不崩 ⑤ 改 `.asm` 触发重汇编、新增 `.asm` 触发重配 ⑥ 移除 PATH 中的 fasm ⇒ 配置期 `FATAL_ERROR`（不静默） |
| **P0-2** | 最小往返 | A→B→A 三次往返后：① 8 个 GPR 值逐一相同 ② 10 个 XMM 相同 ③ MXCSR 相同 ④ 返回后在 A 的栈上正确继续 ⑤ `sizeof(AuraContext)==0x100` |
| **P0-3** | TEB / SEH | fiber 内：① 抛 C++ 异常被**本 fiber 内** catch ② `_alloca` 深调用正常 ③ 栈溢出触发 guard 而非静默越界 ④ 嵌套 switch 后 SEH 链正确 |
| **P0-4** | GC 可修正根（寄存器） | 构造「GC 指针只存在 callee-saved 寄存器里」→ 挂起（存进 `AuraContext`）→ `gc_force()` 触发 compact → 恢复 → 断言指针指向新地址 |
| **P0-5** | GC 可修正根（fiber 栈） | 指针只存在 fiber 栈局部变量 → 挂起 → compact → 恢复 → 断言已修正 |
| **P0-6** | 跨线程迁移 | fiber 在 T1 挂起 → T2 恢复执行 → 断言栈/寄存器/SEH 正确；连续迁移 1000 次无异常 |

### 7.2 单元测试（`test/rt/` 新增 `test_fiber.cpp`）

- `Fiber.ContextLayout`（`static_assert` 编译期 + 运行期 offset 检查）
- `Fiber.RoundTripRegisters`（P0-2）
- `Fiber.SehIsolation`（P0-3）
- `Fiber.StackOverflowDetected`
- `Fiber.MutableRootRegisters`（P0-4）
- `Fiber.MutableRootStack`（P0-5）
- `Fiber.MigrateAcrossThreads`（P0-6）
- **反例守卫** `Fiber.NoChangeToExistingPaths`：不创建任何 fiber 时，
  `mutableRootRanges_` 为空 ⇒ compact 的修正行为与改动前逐字一致

### 7.3 集成 / 回归

- 全量单测基线：**1945/1945**（当前值）→ 新增后 `0 failed`
- `example/used/1-6.aura` 6/6
- `example/compile.cmd` + `test.exe` rc=0（`test.aura` md5 红线不变）
- GC 承重：`AURA_GC_LOG=1` 下跑多线程压测，0 报警
- **ASAN**：P0 阶段仅覆盖「无 fiber 切换」的路径（切换路径因 `__sanitizer_*_switch_fiber`
  未插桩而不可用，登记为 P1 前置，见 §9 R2）

---

## 8. 实施步骤（有序、可回退）

| 步 | 内容 | 预期结果 | 回退 |
|---|---|---|---|
| **S1** | 建 `runtime/coro/` 目录 + `context.h`（类型 + `static_assert`） | 编译通过，`sizeof == 0x100` | 删目录 |
| **S2** | `runtime/cmake/AuraFasm.cmake`：主动扫描 + 构建期汇编函数（§4.6） | 配置成功；`fasm` 在 **build 阶段**被调用 | 删文件 |
| **S3** | `runtime/coro/x64_win/switch.asm` 首次接通 + **两处接线**（`runtime/CMakeLists.txt` 建 `aura_asm`；`test/CMakeLists.txt` 补 `INTERFACE` 链接） | P0-1 绿：构建期自动汇编 + `aura_rt` / `aura_tests` 均链接成功 | 删文件 + 撤销两处接线 |
| **S4** | `fiber_stack.{h,cpp}`（create/destroy/guard） | `Fiber.StackOverflowDetected` 绿 | 删文件 |
| **S5** | `fiber_prepare_entry` + 最小 F→F 往返 | P0-2 绿 | 删函数 |
| **S6** | TEB / SEH 修正 + 断言 | P0-3 绿 | 删 `apply_teb` 调用 |
| **S7** | GC `mutableRootRanges_`（3 文件） | P0-4 / P0-5 绿 + 基线 1945/1945 不变 | 还原 3 处 |
| **S8** | 跨线程迁移 | P0-6 绿 | —— |
| **S9** | 文档：`doc/` 新增 fiber 设计说明 + `READMEs/11-concurrency.md` 预留章节（标注「尚未对外暴露」） | 一致 | 删文档 |

> **每步之后必须全量回归**（至少 `aura_tests`），不允许累积错误。

---

## 9. 风险与缓解

| 编号 | 风险 | 影响 | 缓解 |
|---|---|---|---|
| **R1** | FASM COFF 与 MinGW ld 不兼容 | 阻塞全部工作 | P0-1 先行；失败则退路：① `objcopy --input-target=coff-x86-64` 转换 ② 改用 `-Wa,-masm` 内联汇编（但违背 owner「用 FASM」的决定，需重新裁定） |
| **R2** | **ASAN 与 fiber 栈切换冲突** | 失去最强调试工具 | P0 阶段 ASAN 只跑非切换路径；P1 必须插桩 `__sanitizer_start_switch_fiber` / `finish_switch_fiber`（登记为 P1 前置）。**这是本方案最贵的代价，owner 需已知情** |
| **R3** | **P0 固定 4KB ⇒ 深调用易溢出**（P0 无扩容） | P0 只跑探针/单测的浅调用；接入 spawn 会被打爆 | P0：guard page 明确报错（不静默踩内存）；**P1 必须完成扩容（→1GB）+ GC 缩容才能接入 spawn**（§4.4）。内存面：初始 4KB × N，10⁵ fiber = 400MB 虚拟、按需提交 |
| **R4** | 保守修正的**假根**改坏整数 | 静默数据损坏（最坏一类） | 三判据（含 `forwarded()`）+ 仅 compact 周期生效；P0-4 必须有「假根负例」测试；文档明写残留风险 |
| **R5** | `TEB.DeallocationStack` 偏移随 Windows 版本变化 | 潜在崩溃 | 若 P0-3 实测不需要则不写该字段（保守）；需要则加版本判定 |
| **R6** | 汇编无类型检查，偏移错位无人拦 | 随机崩溃 | `static_assert` 覆盖每个字段 offset；asm 里用 `equ` 常量定义偏移，禁止裸写数字 |
| **R7** | 与 feature-16/19 的改动冲突 | 返工 | P0 纯增量、不动生成代码 ⇒ 与两者零冲突；P1 才接线 |
| **R8** | 栈布局（shadow space/对齐）靠猜 | 首次进入即崩 | §4.5 明确「不写死偏移」，由 P0-2 实测确定 |
| **R9** | **既有潜在缺陷（非本 feature 引入，取证时发现）**：`readln` 的读 stdin 线程（`io.cpp:56-68`）**未 `registerThread`** 却做 GC 分配（`io.cpp:67` `make_string(line)`）；`FutureAwaiter` 的等待线程（`:81-86`）同样未注册 | GC 停靠名单缺失 / 与 STW 竞争（**未实测**） | 本 feature **不修**（越界）。建议**单独登记 bug + 运行期验证**；**P2 开工前必须清掉**，否则会把该缺陷带进 fiber 模型 |

---

## 10. 与后续阶段的接口预留（**这是本 plan 的长期价值**）

### 10.1 为什么现在就要定接口

主人给出的路线是 **C++ 转译 →（字节码 + VM，用于验证 IR）→ 机器码**。
三个阶段**物理承载完全不同**：

| 阶段 | fiber 物理承载 | 切换实现 | GC 栈映射 |
|---|---|---|---|
| C++ 转译 | 机器栈（`VirtualAlloc`） | **FASM `switch_context`** | 不可精确 ⇒ §4.3 保守修正 |
| 字节码 VM | VM 值栈 + 帧栈（解释器自己管） | **换 SP/FP 指针 + 保存解释器 PC**，**不需要 FASM** | 可精确（VM 知道栈布局） |
| 机器码 | 自研栈布局 | FASM（同思路，但栈与元数据都是自己的） | 可精确 |

⇒ **执行层必须可插拔**，否则 VM 阶段要重写一遍。
本 plan 的 §4.1/§4.2 用「ABI 结构 + 两个 asm 函数」实现 C++ 后端，
并在 §4.3 把 GC 契约放在**根区域登记**这一层（后端无关），而非绑在 `AuraContext` 上。

### 10.2 Phase B/C/D/E 的衔接（本 feature 内部）

| Phase | 内容 | 与前一 Phase 的接触面 |
|---|---|---|
| **B** | 根表化 + CodeGen 减法 | 为 C 提供「精确可修正根」⇒ **C 不需要三判据** |
| **C** | fiber 上下文 | 为 D/E 提供 `switch_context` + `FiberStack` + 根表帧 |
| **D** | spawn M:N（吸收 feature-16） | 依赖 C；需 worker 本地 ready 队列 + 工作窃取 + 挂起回投 |
| **E** | io fiber 化（吸收 feature-19） | 依赖 C；**前置：写型 io 改 IOCP 异步化**（否则 N 个阻塞 = N 条线程，fiber 救不了线程） |

**逻辑链帧持有化（原 P3）**：与 B 可合并（都动 `task_promise_base` 与 `coro_snapshot.h`）。
若 B 的删除清单已包含 `coro_snapshot.h` 整套，则合并在 B 内完成；否则单列 **Phase B′**。

### 10.3 明确不在本 feature 内

- 抢占 / 公平调度（需 safepoint 插桩，另立）
- 取消传播 / 超时（需链上控制语义，另立）
- 栈池化（Phase C 只做扩/缩，池化另议）
- 字节码 VM / 机器码后端本体（本 feature 只保证**接口能穿越**）

---

## 11. 待 owner 裁定

| 编号 | 问题 | 本小姐的建议 |
|---|---|---|
| **D1** | **ASAN 降级**：fiber 切换路径在 P0 阶段无 ASAN 覆盖（P1 才插桩），是否接受？ | ✅ **已裁定接受（2026-12-05）**。P0 不接入调度 ⇒ 影响面可控；但 **P1 必须先完成 `__sanitizer_*_switch_fiber` 插桩才能开工** |
| **D2** | **假根残留风险**：三判据仍有理论假根（整数 = 被搬对象旧地址且对齐） | ✅ **已裁定接受**。必须有负例测试；更强保证由 §4.7 的根表化覆盖 |
| **D3** | ~~fiber 栈初始大小 32KB/8KB~~ → **主人改为动态策略** | ✅ **已裁定**：**P0 = 固定 4KB**；**P1 = 动态**（初始 4KB / 按需扩容 / **上限 1GB** / **GC 时缩容**）—— 见 §4.4 |
| **D4** | **P0 是否包含逻辑链帧持有化（P3）**？ | ✅ **已裁定不含**。P0 保持纯增量，P3 单独走，避免两个大改耦合调试 |
| **D5** | ~~预汇编 `.obj` 是否入库~~ → **主人已裁定（2026-12-05）：不入库**，改为 CMake 函数主动扫描 + 构建期自动汇编 | **已定**，见 §4.6 |
| **D6** | ~~根表化是否在本 plan 内~~ → ✅ **主人已裁定（2026-12-05）：拆出并入 `feature-15` §9**（S5–S9），且**先做 f15** | **已定**。本 feature 的硬前置 = feature-15 §9 完成 |
| **D7** | feature-16 / feature-19 原笔记如何处置 | **建议**：保留为历史，`status` 改为「已并入 feature-22」，任务清单勾选迁移到 Phase C / D。**待主人确认** |
| **D8（新增）** | **Phase A 探针是否可以现在就做**（不等 f15）？ | **建议可以**：探针只新增 `runtime/coro/**` 与两处 CMake 接线，与 f15 的 CodeGen 领地**零交集**，且 A 的结论能反过来给 f15 的运行时部分（`RootFrame` 两级链）提供实测依据 |

---

## 12. checkpoint 取证结果（2026-12-05 完成）

取证产物：[`scripts/f22_p0_research_findings.md`](../scripts/f22_p0_research_findings.md)（385 行；G1–G5 / S1–S4 / C1–C5 / I1–I3 全部带 `文件:行号` + 短引用，关键「没有 X」结论均 grep/glob 兜底）。

### 12.1 对设计的直接影响（已回填到上文各节）

| checkpoint | 结论 | 对本 plan 的影响 |
|---|---|---|
| **G3** | 停靠粒度 = **线程**（`registered_threads_` / `threadRootLists_`）；全仓 `\bfiber\b` 零命中 | ✅ **风险解除**：一条线程 N 个 fiber（同时仅一个在跑）只需该线程停靠 ⇒ GC 停靠协议**无需为 fiber 改动** |
| **G2** | `globalRoots_` 的槽必须在**堆内**（`relocateGlobalRootPtrs` 按 `kGcHandlePtrRefValDelta` 重定位） | ❌ 排除 §4.3 方案 A |
| **G5** | `stackRoots_` 扫描侧**不持锁**；全仓唯一登记点 = `task.cpp:64/:92`（主协程帧） | ❌ 排除方案 B；fiber 栈**必须主动登记**（不会自动成为根） |
| **S3** | 单测把 runtime 源码编进 OBJECT 库 `aura_test_core`，**不链** `libaura_rt.a` | 汇编需接入**两处**（§8 S3） |
| **S1** | `aura_rt` 靠 `GLOB_RECURSE *.cpp`；无 `enable_language(ASM)`、无 `add_custom_command` 先例（仅根 `CMakeLists.txt:95` 一处 `POST_BUILD` 可作范式） | 走**CMake 函数主动扫描 + 构建期自动汇编 + 独立 `aura_asm` 静态库**（§4.6） |
| **C4** | `FrameGuard` 注入：`DeclFun.cpp:239-240`/`:835-837`、`StmtSpawn.cpp:91`/`:265`、`StmtGen.cpp:228-231`、`StmtControl.cpp:241-247`；受 `metaCollector_` 门控 | P3 落点明确 |
| **C3** | `isSuspending` 6 条表达式分支 + 4 条 stmt 级分支；`ioSync_` 只影响 io 分支、不豁免 channel/协程分支 | P1 的改造面明确 |
| **C1** | spawn 任务体 = `_stx.submit([...]() mutable {…})`；`run_to_completion` 包装在 `StmtSpawn.cpp:449-450`（仅调用形态） | P1 接入点明确 |
| **C5** | `continuation_` 单槽（`task.h:85`，写点 `:216`/`:292`） | P1 需注意「一帧一等待者」限制 |
| **I2** | 恢复统一 `EventLoop::schedule`；`readln` 起 **2 个 detach 线程**、**都不 registerThread** | P2 前置 + §9 R9 |
| **I3** | 写型 io **全部零 `co_await`**（纯同步体），`list_dir` 亦然 | 「写型 io 异步化」是 P2 的硬前置，确认成立 |

### 12.2 残留未解（不阻塞本 plan，但需在 P0 探针/文档中明确）

1. 未注册线程（`readln` 的 stdin 线程）做 GC 分配的**实际行为**——目前只有静态证据「未 `registerThread`」，需运行期验证（→ §9 R9）
2. fiber 栈是否需要「帧大小」登记通道（现状 `getFrameSize` 只服务协程 `operator new`，`gc.h:580-591`）
3. ASAN 模式下 `aura_test_core` 是否带 `-fsanitize=address`（继承根 CMake flags 或 test 自身配置）——未构建验证

### 12.3 基线更正（历史文档中的陈旧行号/口径）

| 项 | 旧写法 | 实读 |
|---|---|---|
| `registerStackRoots` 注册 / 注销 | `task.cpp:61` / `:89` | **`task.cpp:64` / `:92`**（`task.cpp` 现 139 行） |
| worker 无事件循环 | `thread_pool.h:67` | `thread_pool.cpp:125-203`（`:67` 只是队列声明） |
| `compact.cpp:406` 注释里的 `roots_` | 视为现存成员 | **本仓不存在该成员**（现名 `threadRootLists_` / `globalRoots_`），属陈旧命名 |
| io 方法数 | 「9 个方法」 | **16 个签名** = 9 个逻辑方法 + 7 个 `_sync`（`file_exists` / `cwd` 无异步版） |

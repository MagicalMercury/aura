# 实施方案：`AURA_GC_DIAG` 双模式 safepoint 诊断（方案 C）

> **本文档替代**：`change.md` 原内容（feature-15 §9 延伸段 S5–S9「GC 根表化」实施文档）已备份至
> `scripts/_tmp/change_md_f15_s5s9_backup.md`（**1406 行 / 75850 字节 / md5 `3ec1b4f27d22c0f89e98d9356aba6bd7`**）。
> ⚠️ 其中 **S5–S8 已落地**（提交 `a01b9e9` / `7ff3de0` / `fbfc97f`），**S9 尚未开始**；
> S9 的完整方案仍保留在 `plan/done/f15-s9-gc-root-frame.md`（93910 字节），需要时从该 plan 或上面的备份恢复。
>
> 依据：`plan/aurac_gc_safepoint_plan.md`（v2，已评审）
> 目标：消除 `GcHeap::safepoint()` 热路径上的 `steady_clock::now()` 调用
> 本机：`D:\you\Aura` / Windows / MSYS2 UCRT64 g++ / CMake（`runtime/build` = Debug）
> 状态：待评审

---

## §0 概述

### 0.1 问题

`runtime/gc/safepoint.cpp:72` 在**每次** `safepoint()` 调用时执行：

```cpp
if (tl_roots_) tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
```

生成的 Aura 代码在**每个循环体**里插 `aura_rt::gc_safepoint()`，200 万次迭代 ⇒ 200 万次 `clock_gettime`。
**实测来源**（Lead / 2026-12-11 / `scripts/_tmp/heartbeat_cost.cpp` / `g++ -O2` / n=2,000,000 / 3 轮取一致值）：

| 变体 | 耗时 | 单次 |
|---|---:|---:|
| 纯算术 | 2.4 ms | 1.2 ns |
| **每轮读 `steady_clock::now()`（现状）** | **59.6 ms** | **29.8 ns** |
| 每 1024 次读一次 | 2.2 ms | 1.1 ns |

⇒ 心跳的边际成本是 **24.8×**。⚠️ 该微基准只测「心跳这一行」的边际成本，**不是** `perf_suite`
的端到端性能回归——端到端耗时对比由 owner 执行（§6.6），本 change 不跑性能回归。

### 0.2 方案

| 模式 | 触发 | 热路径成本 | 诊断方式 |
|---|---|---|---|
| **方案 C**（默认） | 未设 `AURA_GC_DIAG` | 一次 `load+1→store`（无时钟） | 两阶段采样，比 `diag_ticks` 增量 |
| **精确心跳**（旧行为） | `AURA_GC_DIAG` 非空且非 `0`/`off` | 每次 `steady_clock::now()` | 时间戳 + `sinceMs > 1000` 判据 |

### 0.3 关键设计决策

1. **`diag_tid` 加宽到 `uint64_t`**，且 `selfTid` 必须同宽（否则非 Windows 下 initiator 恒不等于自身）。
2. **新增 `diag_seq`**：每个 `ThreadRootList` 的唯一序号。两阶段采样用它判断「同一 TID 是否换了线程」，与 `ticks` 大小无关。
3. **不新增 `diag_handles`**：`registerRootThreadLocal` 是 `GcRootHandle` 构造的热路径，加原子计数会把 `lock` 前缀带进每个根句柄的创建。`handles` 已由 bug-86 证明是 red herring ⇒ **sample 分支不统计**，full 分支保留。
4. **两个 dump 调用点先 `lk.unlock()`**：否则 25ms 采样期间持有 `all_stopped_m_`，会把被诊断的 cycling 线程挡在锁上 ⇒ `delta=0` ⇒ 误标 `stuck`（诊断自遮挡）。
5. **判定逻辑抽成纯函数 `classifyDiag`**：`SUSPECT(cycling)` 在 bug-47 修复后几乎无法自然复现，靠多线程 harness 测不到 ⇒ 必须能单测。
6. **保持 `std::this_thread::sleep_for`**：判据是 `delta == 0` vs `> 0`，不依赖窗口精度（Windows 实际 25–31ms）；不引入 FASM / `CreateWaitableTimerExW`。

### 0.4 改动文件清单

| 文件 | 改动 |
|---|---|
| `runtime/gc/gc.h` | `DiagSnap` / `DiagTag` / `classifyDiag` / `diagTagName`；`ThreadRootList` 加宽 + 新字段；GcHeap 私有成员与函数声明 |
| `runtime/gc/gc.cpp` | `parseDiagEnv()` 实现 + 构造函数调用；新增 `<cctype>` |
| `runtime/gc/roots.cpp` | `diag_tid` 两条分支加宽；`diag_seq` 分配 |
| `runtime/gc/safepoint.cpp` | 热路径；两处停靠循环；两处调用点 `unlock`；`dumpThreadStates` 重构 + `collectDiagSnapshot` + `printSampledDiff` |
| `test/rt/test_gc_diag_classify.cpp` | **新增**（6 条用例） |

---

## §1 `runtime/gc/gc.h` 改动（5 处）

### 1.1 新增 `DiagSnap`（插在 `class GcHeap {` 之前；实测 `class GcHeap {` 位于 `gc.h:202`，`:201` 是其上方的 `// ====` 注释行）

**原文**（`gc.h:182-202`）：

```cpp
    GcCompactSuspendGuard& operator=(const GcCompactSuspendGuard&) = delete;
};

// ============================================================
// GcHeap — GC 堆管理器（单例）
...
// ============================================================
class GcHeap {
```

**改为**（在 `class GcHeap {` 之前插入）：

```cpp
    GcCompactSuspendGuard& operator=(const GcCompactSuspendGuard&) = delete;
};

// ============================================================
// 方案 C（AURA_GC_DIAG）：两阶段采样的快照单元
//
// 只含**标量值拷贝**，不含任何指针 —— 采样与判定之间线程可能退出，
// 若持有 ThreadRootList*/GcRootHandleBase* 会 UAF。
//   tid    : 拥有者线程标识（Windows GetCurrentThreadId；非 Windows hash<thread::id> 完整值）
//   seq    : 该 ThreadRootList 的唯一序号（单调递增）—— 用于识别 TID 复用
//   parked : 该线程当时是否停靠在 safepoint 等待分支
//   ticks  : safepoint() 入口的调用计数（方案 C 的"进度"）
// ============================================================
struct DiagSnap {
    uint64_t tid    = 0;
    uint64_t seq    = 0;
    bool     parked = false;
    uint64_t ticks  = 0;
};

// ============================================================
// GcHeap — GC 堆管理器（单例）
...
// ============================================================
class GcHeap {
```

### 1.2 `ThreadRootList` 改造（`gc.h:260-274`）

**原文**：

```cpp
    struct ThreadRootList {
        GcRootHandleBase* head;
        // bug-47 诊断（纯观测，不参与任何协议）：拥有者线程 OS TID + 最近一次
        // 到达 safepoint() 检查点的心跳时刻。超时 dump 时据此回答"差的那几个
        // 线程是谁、多久没到任何检查点"。diag_last_safepoint 为并发读写（mutator
        // 线程写在先、initiator 线程超时 dump 读在后）——8 字节对齐单写实践中
        // 原子，撕裂风险仅影响诊断数值，可接受（诊断专用，非协议状态）。
        unsigned diag_tid = 0;
        std::chrono::steady_clock::time_point diag_last_safepoint{};
        // bug-47 诊断第二轮：本线程当前是否停靠在 safepoint 等待（else/Finalize 分支）。
        // dump 时区分「心跳新鲜且已停靠（正常，已计数）」vs「心跳新鲜但未停靠
        // （反复早退/循环别处——未计数真凶之一）」。
        std::atomic<bool> diag_parked{false};
        ThreadRootList() : head(nullptr) {}
    };
```

**改为**：

```cpp
    struct ThreadRootList {
        GcRootHandleBase* head;
        // bug-47 诊断（纯观测，不参与任何协议）：拥有者线程 OS TID + 最近一次
        // 到达 safepoint() 检查点的心跳时刻。超时 dump 时据此回答"差的那几个
        // 线程是谁、多久没到任何检查点"。diag_last_safepoint 为并发读写（mutator
        // 线程写在先、initiator 线程超时 dump 读在后）——8 字节对齐单写实践中
        // 原子，撕裂风险仅影响诊断数值，可接受（诊断专用，非协议状态）。
        //
        // 方案 C（AURA_GC_DIAG）：加宽到 uint64_t —— 它已从"打印字段"升级为
        // 两阶段采样的**匹配键**，非 Windows 路径用 hash<thread::id> 完整值。
        // ⚠️ dumpThreadStates 的 selfTid 必须同宽，否则非 Windows 下
        //    `rl->diag_tid != selfTid` 恒真 ⇒ initiator 自己被标 SUSPECT。
        uint64_t diag_tid = 0;
        // 方案 C：本 list 的唯一序号（进程内单调递增，1 起）。
        // 两阶段采样用它识别「同一 TID 已被新线程复用」——新 list 的 seq 必然不同，
        // 与 ticks 大小无关（只比 ticks 会漏掉"新线程跑得比旧线程多"的情形）。
        uint64_t diag_seq = 0;
        std::chrono::steady_clock::time_point diag_last_safepoint{};   // 仅精确心跳模式维护
        // bug-47 诊断第二轮：本线程当前是否停靠在 safepoint 等待（else/Finalize 分支）。
        // dump 时区分「心跳新鲜且已停靠（正常，已计数）」vs「心跳新鲜但未停靠
        // （反复早退/循环别处——未计数真凶之一）」。
        std::atomic<bool> diag_parked{false};
        // 方案 C 的进度计数：**单写者**（仅属主线程写）+ 多读者（dump 时读）。
        // 用 load+store 而非 fetch_add：单写者场景下 x86-64 生成 mov/add/mov，
        // 而 fetch_add 会生成 lock xadd（~20 cycles + 完整屏障）。
        std::atomic<uint64_t> diag_ticks{0};
        ThreadRootList() : head(nullptr) {}
    };

    // 方案 C 要求 64 位无锁原子（本机 x86-64 恒成立）。
    // 32 位平台会退化为 libatomic 加锁 ⇒ 编译期拦下，改用「节流时间戳」降级方案。
    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "方案 C 要求 64 位原子；32 位平台请降级为节流时间戳（每 N 次刷新）");
```

> 📌 `static_assert` 放在类内 `ThreadRootList` 之后即可（不依赖成员）。

### 1.3 `GcHeap` 私有成员（`gc.h:718-725` 一带，`shutdown_` 之前）

**原文**（`gc.h:719-725`）：

```cpp
    // ---- 空闲唤醒广播状态（阶段 2.1）----
    std::mutex                         idleWakeupsM_;
    std::vector<std::function<void()>> idleWakeups_;
    // ---- 退出标志（阶段 3 常驻 GC 线程；阶段 1 的 waitForRootThreadsStopped 早退已使用）----
    std::atomic<bool>         shutdown_{false};
};
```

**改为**：

```cpp
    // ---- 空闲唤醒广播状态（阶段 2.1）----
    std::mutex                         idleWakeupsM_;
    std::vector<std::function<void()>> idleWakeups_;
    // ---- safepoint 诊断模式（方案 C，AURA_GC_DIAG）----
    // true  = 精确心跳（旧行为）：每次 safepoint 读 steady_clock；
    // false = 方案 C（默认）：热路径只自增 diag_ticks，dump 时两阶段采样。
    // 仅构造期由 parseDiagEnv() 写入，其后只读（无竞争）。
    bool                      diagFullHeartbeat_ = false;
    // ThreadRootList 序号发号器（1 起）。每次 ensureThreadRootList() 取一号。
    // 用原子是因为 list 在持 threadRootLists_m_ 之前就已通过 tl_roots_ 可见。
    std::atomic<uint64_t>     diagSeqCounter_{0};
    // 两阶段采样的窗口（ms）。Windows 定时器粒度 ~15.6ms ⇒ 实际 25~31ms；
    // 判据为「窗口内是否有进展（0 vs >0）」，不依赖窗口精度。
    static constexpr int      kDiagSampleMs = 25;
    // ---- 退出标志（阶段 3 常驻 GC 线程；阶段 1 的 waitForRootThreadsStopped 早退已使用）----
    std::atomic<bool>         shutdown_{false};
};
```

### 1.4 `GcHeap` 成员函数声明

**位置 A** —— 紧跟 `void dumpThreadStates(const char* where);`（`gc.h:452`）之后：

**原文**：

```cpp
    // bug-47 诊断：dump 所有注册线程/root list 状态（owner TID、心跳距今、根句柄数）
    // 到 stderr。仅在 STW 超时 abort 前调用——回答"差的线程是谁、卡了多久"。
    void dumpThreadStates(const char* where);
```

**改为**：

```cpp
    // bug-47 诊断：dump 所有注册线程/root list 状态（owner TID、心跳距今、根句柄数）
    // 到 stderr。仅在 STW 超时 abort 前调用——回答"差的线程是谁、卡了多久"。
    // 方案 C：diagFullHeartbeat_ 为真时输出精确心跳（旧格式），否则走两阶段采样。
    void dumpThreadStates(const char* where);

    // ---- 方案 C：两阶段采样 ----
    // 快照当前所有 root list 的**标量**状态（不遍历 head 链：属主线程无锁改链 ⇒ UAF）。
    std::vector<DiagSnap> collectDiagSnapshot();
    // 比对两次快照并按 classifyDiag 打标签（只打印，不改状态）。
    void printSampledDiff(const std::vector<DiagSnap>& a,
                          const std::vector<DiagSnap>& b,
                          uint64_t selfTid);
    // 解析 AURA_GC_DIAG（构造期调用一次，与 parseGcLogEnv 并列）。
    void parseDiagEnv();
```

### 1.5 `DiagTag` + `classifyDiag`（`gc.h:725` 的 `};` 之后、`} // namespace aura_rt` 之前）

**原文**（`gc.h:723-727`）：

```cpp
    std::atomic<bool>         shutdown_{false};
};

// ============================================================
// 模板化便捷接口
```

**改为**：

```cpp
    std::atomic<bool>         shutdown_{false};
};

// ============================================================
// 方案 C：两阶段采样的判定（纯函数，供 dumpThreadStates 与单测共用）
//
// 判定顺序（**与 §5 单测逐条对应，改动任何一条都必须同步改测试**）：
//   1. 两次都不存在          → Ok（无意义）
//   2. 只在 a 存在           → Exited（线程在两阶段之间退出）
//   3. 只在 b 存在           → New（线程在两阶段之间新建）
//   4. seq 不同              → Restarted（TID 被复用：旧 list 已销毁、新 list 已建）
//   5. 任一次采样已停靠      → Ok（停靠中的线程不可能是 stuck/cycling）
//   6. tid == selfTid        → Ok（initiator 自己不打标签）
//   7. ticks 未变            → Stuck（窗口内零进展）
//   8. 否则                  → Cycling（有进展却未停靠）
// ============================================================
enum class DiagTag : uint8_t { Ok, Stuck, Cycling, Exited, Restarted, New };

inline const char* diagTagName(DiagTag t) {
    switch (t) {
        case DiagTag::Stuck:     return "SUSPECT(stuck)";
        case DiagTag::Cycling:   return "SUSPECT(cycling)";
        case DiagTag::Exited:    return "exited";
        case DiagTag::Restarted: return "restarted";
        case DiagTag::New:       return "new";
        case DiagTag::Ok:        return "";
    }
    return "";
}

inline DiagTag classifyDiag(const DiagSnap* a, const DiagSnap* b, uint64_t selfTid) {
    if (!a && !b)          return DiagTag::Ok;
    if (a && !b)           return DiagTag::Exited;
    if (!a && b)           return DiagTag::New;
    if (a->seq != b->seq)  return DiagTag::Restarted;
    if (a->parked || b->parked) return DiagTag::Ok;
    if (a->tid == selfTid) return DiagTag::Ok;
    if (a->ticks == b->ticks) return DiagTag::Stuck;
    return DiagTag::Cycling;
}

// ============================================================
// 模板化便捷接口
```

---

## §2 `runtime/gc/gc.cpp` 改动（2 处）

### 2.1 新增 `<cctype>`（`gc.cpp:12-16` 的标准头 include 区；`:9-11` 的三个本地 include 不在替换范围）

**原文**：

```cpp
#include <algorithm>  // std::min（parallelFor 分片）
#include <cstdlib>   // getenv（AURA_GC_LOG 解析）
#include <string>    // std::string
#include <cstdio>    // std::fprintf（未知标签 warning）
#include <chrono>    // steady_clock（进程启动基准时刻）
```

**改为**：

```cpp
#include <algorithm>  // std::min（parallelFor 分片）
#include <cstdlib>   // getenv（AURA_GC_LOG / AURA_GC_DIAG 解析）
#include <string>    // std::string
#include <cstdio>    // std::fprintf（未知标签 warning）
#include <chrono>    // steady_clock（进程启动基准时刻）
#include <cctype>    // std::tolower（AURA_GC_DIAG 大小写归一）
```

### 2.2 构造函数调用（`gc.cpp:130-131`）

**原文**：

```cpp
GcHeap::GcHeap() {
    parseGcLogEnv();
```

**改为**：

```cpp
GcHeap::GcHeap() {
    parseGcLogEnv();
    parseDiagEnv();          // 方案 C：决定 safepoint 热路径用「零时钟」还是精确心跳
```

### 2.3 `parseDiagEnv()` 实现（紧跟 `parseGcLogEnv()` 函数结束，`gc.cpp:128` 之后）

**位置**：`gc.cpp:128` 是 `parseGcLogEnv()` 的收尾 `}`，其下一行为空行 + `GcHeap::GcHeap()`。在 `GcHeap();` 之前插入。

**新增**：

```cpp
// ============================================================
// 方案 C：AURA_GC_DIAG 解析（GcHeap 构造期一次）
//
// 语义（与 AURA_GC_LOG 一致：进程启动后修改不生效）：
//   未设置 / 空 / "0" / "off"（任意大小写） → 方案 C（零时钟热路径，默认）
//   其它非空值                              → 精确心跳（旧行为，每次读 steady_clock）
//
// 为什么与 AURA_GC_LOG 分开：
//   AURA_GC_LOG 是事件日志开关，开了会持续往 stderr 写 GC 事件；
//   而「要精确心跳」往往只想在死锁排查时用，不该被迫接受日志刷屏。
// ============================================================
void GcHeap::parseDiagEnv() {
    const char* e = std::getenv("AURA_GC_DIAG");
    if (!e || !*e) {                 // 未设置 → 方案 C（零开销）
        diagFullHeartbeat_ = false;
        return;
    }
    std::string v(e);
    for (auto& c : v)                // strcasecmp 非可移植 → 手动小写化
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    diagFullHeartbeat_ = !(v == "0" || v == "off");
    if (diagFullHeartbeat_)
        std::fprintf(stderr, "[GC][diag] precise heartbeat enabled (AURA_GC_DIAG)\n");
}
```

---

## §3 `runtime/gc/roots.cpp` 改动（1 处，`ensureThreadRootList`）

**原文**（`roots.cpp:67-81`）：

```cpp
GcHeap::ThreadRootList* GcHeap::ensureThreadRootList() {
    if (tl_roots_) return tl_roots_;
    auto* list = new ThreadRootList();  // 堆分配，避免 thread_local 析构顺序问题
    // bug-47 诊断：记录拥有者 TID + 初始心跳（此后 safepoint() 入口持续刷新）
#ifdef _WIN32
    list->diag_tid = static_cast<unsigned>(GetCurrentThreadId());
#else
    list->diag_tid = static_cast<unsigned>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
    list->diag_last_safepoint = std::chrono::steady_clock::now();
    tl_roots_ = list;
    {
        std::lock_guard<std::mutex> lk(threadRootLists_m_);
        threadRootLists_.push_back(list);
    }
```

**改为**：

```cpp
GcHeap::ThreadRootList* GcHeap::ensureThreadRootList() {
    if (tl_roots_) return tl_roots_;
    auto* list = new ThreadRootList();  // 堆分配，避免 thread_local 析构顺序问题
    // bug-47 诊断：记录拥有者 TID + 初始心跳（此后 safepoint() 入口持续刷新）
    // 方案 C：TID 加宽到 uint64_t（dumpThreadStates 的 selfTid 必须同宽）
#ifdef _WIN32
    list->diag_tid = static_cast<uint64_t>(GetCurrentThreadId());
#else
    list->diag_tid = static_cast<uint64_t>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
    // 方案 C：唯一序号。必须在本 list 通过 tl_roots_ 对外可见之前就绪
    //（fetch_add 在该线程首次建链时执行一次，不在热路径）。
    list->diag_seq = diagSeqCounter_.fetch_add(1, std::memory_order_relaxed) + 1;
    list->diag_last_safepoint = std::chrono::steady_clock::now();
    tl_roots_ = list;
    {
        std::lock_guard<std::mutex> lk(threadRootLists_m_);
        threadRootLists_.push_back(list);
    }
```

---

## §4 `runtime/gc/safepoint.cpp` 改动（6 处）

### 4.1 热路径（`safepoint.cpp:68-72`）

**原文**：

```cpp
    // bug-47 诊断心跳（纯观测，不参与协议）：任何线程到达本检查点即刷新时间戳。
    // 超时 dump 时 last_safepoint 距今大 = 该线程长时间未到任何检查点（真凶）；
    // 距今小 = 活跃（Marking 期早退路径也会经过此处）。位于 in_gc_internal_ 检查
    // 之前——mark worker 恒不参与 STW，其心跳语义为"到过入口"，无害。
    if (tl_roots_) tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
```

**改为**：

```cpp
    // bug-47 诊断心跳（纯观测，不参与协议）：任何线程到达本检查点即刷新时间戳。
    // 超时 dump 时 last_safepoint 距今大 = 该线程长时间未到任何检查点（真凶）；
    // 距今小 = 活跃（Marking 期早退路径也会经过此处）。位于 in_gc_internal_ 检查
    // 之前——mark worker 恒不参与 STW，其心跳语义为"到过入口"，无害。
    //
    // 方案 C（AURA_GC_DIAG，默认）：**不再读时钟**——本处原先每次循环迭代一次
    // steady_clock::now()（-O2 实测让纯算术循环慢 24 倍）。改为单写者计数自增，
    // 由 dumpThreadStates() 的两阶段采样比较增量来判定 stuck/cycling。
    // 设置 AURA_GC_DIAG 时退回旧行为（精确时间戳）。
    if (tl_roots_) {
        tl_roots_->diag_ticks.store(
            tl_roots_->diag_ticks.load(std::memory_order_relaxed) + 1,
            std::memory_order_relaxed);
        if (diagFullHeartbeat_)
            tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
    }
```

> 📌 **不做的微优化**（out.md P2-8）：曾考虑把 `diagFullHeartbeat_` 局部化为
> `static const bool` 以减少成员访存。**不做** —— 它在构造后只读、位于 L1 常驻行，
> 读一次约 1 个周期；而方案 C 的收益来自「不调时钟」（29.8 ns/次），两者相差 30 倍，
> 局部化只会增加可读性负担。

### 4.2 Finalize 停靠循环内的心跳（`safepoint.cpp:102-104`）

**原文**：

```cpp
            // bug-47 诊断心跳：已停靠等待中——保持心跳新鲜，与"从未到达检查点"
            // 的真凶区分（否则停靠线程 2s 等待后心跳陈旧被误标 SUSPECT）
            if (tl_roots_) tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
```

**改为**：

```cpp
            // bug-47 诊断心跳：已停靠等待中——保持心跳新鲜，与"从未到达检查点"
            // 的真凶区分（否则停靠线程 2s 等待后心跳陈旧被误标 SUSPECT）
            // 方案 C：停靠线程 held in this loop；ticks 在入口已自增一次后就不再增长，
            // 而 diag_parked=true 使其不参与 stuck/cycling 判定 ⇒ 默认模式无需刷时间戳。
            if (diagFullHeartbeat_ && tl_roots_)
                tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
```

### 4.3 else 停靠循环内的心跳（`safepoint.cpp:291-293`）

**原文**：

```cpp
            // bug-47 诊断心跳：已停靠等待中（同 Finalize 分支，防误标 SUSPECT）
            if (tl_roots_) tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
```

**改为**：

```cpp
            // bug-47 诊断心跳：已停靠等待中（同 Finalize 分支，防误标 SUSPECT）
            // 方案 C：理由同 Finalize 分支（已停靠 ⇒ 不参与判定）。
            if (diagFullHeartbeat_ && tl_roots_)
                tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
```

### 4.4 调用点 1（`safepoint.cpp:206-213`）

**原文**：

```cpp
                        std::fprintf(stderr,
                            "[GC] *** STW DEADLOCK ***: %d/%d thread(s) cannot reach safepoint.\n",
                            static_cast<int>(threadCount) - 1 - stopped_threads_.load(),
                            static_cast<int>(threadCount) - 1);
                        dumpThreadStates("STW DEADLOCK");   // bug-47 诊断：abort 前回答"差的是谁"
                        std::abort();
```

**改为**：

```cpp
                        std::fprintf(stderr,
                            "[GC] *** STW DEADLOCK ***: %d/%d thread(s) cannot reach safepoint.\n",
                            static_cast<int>(threadCount) - 1 - stopped_threads_.load(),
                            static_cast<int>(threadCount) - 1);
                        // 方案 C：先放掉 all_stopped_m_ 再做诊断——两阶段采样要 sleep 25ms，
                        // 若持锁会把被诊断的 cycling 线程挡在停靠等待处 ⇒ 窗口内 ticks 不增长
                        // ⇒ 误标 stuck（诊断自遮挡）。下一句就是 abort，提前放锁无副作用。
                        lk.unlock();
                        dumpThreadStates("STW DEADLOCK");   // bug-47 诊断：abort 前回答"差的是谁"
                        std::abort();
```

> **上下文自检**：`lk` 是 `:202` 的 `std::unique_lock<std::mutex> lk(all_stopped_m_);`，在本作用域内可见且可 `unlock()` ✅

### 4.5 调用点 2（`safepoint.cpp:732-739`）

**原文**：

```cpp
                        std::fprintf(stderr,
                            "[GC] *** ROOT STOP TIMEOUT *** stopped=%d target=%d interrupts=%u\n",
                            stopped, target - 1, interruptSentCount_.load());
                        dumpThreadStates("ROOT STOP TIMEOUT");   // bug-47 诊断：abort 前回答"差的是谁"
                        std::abort();
```

**改为**：

```cpp
                        std::fprintf(stderr,
                            "[GC] *** ROOT STOP TIMEOUT *** stopped=%d target=%d interrupts=%u\n",
                            stopped, target - 1, interruptSentCount_.load());
                        // 方案 C：先放掉 all_stopped_m_ 再做诊断（理由同 STW DEADLOCK 分支）。
                        lk.unlock();
                        dumpThreadStates("ROOT STOP TIMEOUT");   // bug-47 诊断：abort 前回答"差的是谁"
                        std::abort();
```

> **上下文自检**：`lk` 是 `:726` 的 `std::unique_lock<std::mutex> lk(all_stopped_m_);` ✅

### 4.6 `dumpThreadStates` 整体替换（`safepoint.cpp:666-710`）+ 新增两个函数

**原文**（`:666-710`，完整替换）：

```cpp
void GcHeap::dumpThreadStates(const char* where) {
    auto now = std::chrono::steady_clock::now();
    size_t registered = 0;
    {
        std::lock_guard<std::mutex> lk(threads_m_);
        registered = registered_threads_.size();
    }
    int phaseInt = static_cast<int>(phase_.load(std::memory_order_acquire));
#ifdef _WIN32
    unsigned selfTid = static_cast<unsigned>(GetCurrentThreadId());
#else
    unsigned selfTid = static_cast<unsigned>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
    std::fprintf(stderr,
        "[GC][diag] === %s: phase=%d(0=Idle,1=Marking,2=Finalize) epoch=%llu "
        "gcPending=%d registered=%zu stopped=%d initiator_tid=%u ===\n",
        where, phaseInt,
        static_cast<unsigned long long>(gc_epoch_.load()),
        static_cast<int>(gcPending_.load()),
        registered, stopped_threads_.load(), selfTid);
    std::lock_guard<std::mutex> lk(threadRootLists_m_);
    std::fprintf(stderr, "[GC][diag] rootLists=%zu\n", threadRootLists_.size());
    size_t parkedCount = 0;
    for (size_t i = 0; i < threadRootLists_.size(); ++i) {
        auto* rl = threadRootLists_[i];
        double sinceMs = std::chrono::duration<double, std::milli>(
            now - rl->diag_last_safepoint).count();
        bool parked = rl->diag_parked.load(std::memory_order_relaxed);
        if (parked) parkedCount++;
        size_t handleCount = 0;
        for (GcRootHandleBase* n = rl->head; n; n = n->next_) handleCount++;
        // SUSPECT 判据（第二轮）：未停靠（不在 else/Finalize 等待）且非 initiator
        // ——心跳新鲜却未停靠 = 反复早退/循环别处；心跳陈旧未停靠 = 卡死无检查点
        const char* tag = "";
        if (!parked && rl->diag_tid != selfTid) {
            tag = (sinceMs > 1000.0) ? "  <<<< SUSPECT(stuck)" : "  <<<< SUSPECT(cycling)";
        }
        std::fprintf(stderr,
            "[GC][diag]   root[%zu] tid=%u parked=%d last_safepoint=%.1fms ago handles=%zu%s\n",
            i, rl->diag_tid, static_cast<int>(parked), sinceMs, handleCount, tag);
    }
    std::fprintf(stderr, "[GC][diag] parked=%zu / rootLists=%zu (stopped=%d)\n",
        parkedCount, threadRootLists_.size(), stopped_threads_.load());
}
```

**改为**（整段替换为下面三个函数）：

```cpp
// ============================================================
// 方案 C：两阶段采样快照
//
// ⚠️ **不遍历 rl->head**：head 链由属主线程无锁增删（roots.cpp 的
//    registerRootThreadLocal / unregisterRootThreadLocal / moveRootNode），
//    而 dump 的触发条件恰是「停靠未完成」—— 被诊断的线程正在改链，
//    遍历会撞已释放节点（UAF）。本函数只读四个标量字段。
// ============================================================
std::vector<DiagSnap> GcHeap::collectDiagSnapshot() {
    std::vector<DiagSnap> v;
    std::lock_guard<std::mutex> lk(threadRootLists_m_);   // 短临界区，返回即释放
    v.reserve(threadRootLists_.size());
    for (auto* rl : threadRootLists_) {
        v.push_back(DiagSnap{rl->diag_tid,
                             rl->diag_seq,
                             rl->diag_parked.load(std::memory_order_relaxed),
                             rl->diag_ticks.load(std::memory_order_relaxed)});
    }
    return v;
}

// ============================================================
// 方案 C：比对两次快照并打印（判定走纯函数 classifyDiag）
//
// 输出顺序：先按第二阶段（b）的顺序，再补第一阶段（a）独有的已退出线程。
// ============================================================
void GcHeap::printSampledDiff(const std::vector<DiagSnap>& a,
                              const std::vector<DiagSnap>& b,
                              uint64_t selfTid) {
    // 同一快照内若同 TID 出现两次（旧 list 未 erase + 新 list 已 push），后者覆盖前者
    // —— 只影响"取哪一条做基线"的诊断精度，不构成 UAF（快照里只有标量值）。
    std::unordered_map<uint64_t, const DiagSnap*> ma;
    ma.reserve(a.size());
    for (auto& s : a) ma[s.tid] = &s;
    std::unordered_map<uint64_t, const DiagSnap*> mb;
    mb.reserve(b.size());
    for (auto& s : b) mb[s.tid] = &s;

    std::vector<uint64_t> tids;
    tids.reserve(b.size() + a.size());
    // 去重：同一 TID 可能在同一份快照里出现两次（旧 list 尚未 erase、新 list 已 push_back
    // —— 线程快速退出+新建且 TID 被复用的瞬间）。只打印一行即可（诊断精度，非协议）；
    // 用 find 线性去重而不是 unordered_set：线程数很小，避免再引一个 include。
    auto addTid = [&tids](uint64_t t) {
        if (std::find(tids.begin(), tids.end(), t) == tids.end()) tids.push_back(t);
    };
    for (auto& s : b) addTid(s.tid);
    for (auto& s : a)
        if (mb.find(s.tid) == mb.end()) addTid(s.tid);

    size_t parkedCount = 0, nStuck = 0, nCycling = 0;
    size_t nExited = 0, nNew = 0, nRestarted = 0;

    for (size_t i = 0; i < tids.size(); ++i) {
        const uint64_t tid = tids[i];
        auto ita = ma.find(tid);
        auto itb = mb.find(tid);
        const DiagSnap* pa = (ita == ma.end()) ? nullptr : ita->second;
        const DiagSnap* pb = (itb == mb.end()) ? nullptr : itb->second;

        const DiagTag tag = classifyDiag(pa, pb, selfTid);
        const DiagSnap* cur = pb ? pb : pa;
        const bool parked = (pa && pa->parked) || (pb && pb->parked);
        if (parked) ++parkedCount;

        uint64_t delta = 0;
        if (pa && pb && pa->seq == pb->seq && pb->ticks >= pa->ticks)
            delta = pb->ticks - pa->ticks;

        switch (tag) {
            case DiagTag::Stuck:     ++nStuck;     break;
            case DiagTag::Cycling:   ++nCycling;   break;
            case DiagTag::Exited:    ++nExited;    break;
            case DiagTag::New:       ++nNew;       break;
            case DiagTag::Restarted: ++nRestarted; break;
            case DiagTag::Ok:                      break;
        }

        const char* tn = diagTagName(tag);
        std::fprintf(stderr,
            "[GC][diag]   root[%zu] tid=%llu seq=%llu parked=%d progress=+%llu/%dms%s%s\n",
            i,
            static_cast<unsigned long long>(cur->tid),
            static_cast<unsigned long long>(cur->seq),
            static_cast<int>(parked),
            static_cast<unsigned long long>(delta),
            kDiagSampleMs,
            (tn[0] != '\0') ? "  <<<< " : "", tn);
    }
    std::fprintf(stderr,
        "[GC][diag] parked=%zu / rootLists=%zu stopped=%d  stuck=%zu cycling=%zu\n",
        parkedCount, tids.size(), stopped_threads_.load(), nStuck, nCycling);
    std::fprintf(stderr,
        "[GC][diag] exited=%zu new=%zu restarted=%zu\n", nExited, nNew, nRestarted);
}

// ============================================================
// bug-47 诊断 dump：STW 超时 abort 前回答"差的线程是谁、卡了多久"
//
// 两种模式（由 AURA_GC_DIAG 决定）：
//   precise(heartbeat) —— 旧行为：时间戳 + sinceMs>1000 判据；输出格式逐字段不变
//   sample(25ms)       —— 方案 C：两阶段采样，比 progress 增量
//
// ⚠️ 两个调用点都在 all_stopped_m_ 的 unique_lock 内，但**已在调用前 unlock()**
//    （见 safepoint.cpp 的两处 abort 分支），故本函数全程不持有 all_stopped_m_。
// ⚠️ full 分支的 lock_guard 必须随块退出（return 前），不得在块外再取
//    threadRootLists_m_ —— std::mutex 非递归，会自死锁。
// ============================================================
void GcHeap::dumpThreadStates(const char* where) {
    const auto now = std::chrono::steady_clock::now();
    size_t registered = 0;
    {
        std::lock_guard<std::mutex> lk(threads_m_);
        registered = registered_threads_.size();
    }
    const int phaseInt = static_cast<int>(phase_.load(std::memory_order_acquire));
    // 方案 C：selfTid 与 ThreadRootList::diag_tid 必须同宽（uint64_t）。
    // 非 Windows 路径用 hash<thread::id> 的**完整值**，与 roots.cpp 的赋值一致。
#ifdef _WIN32
    const uint64_t selfTid = static_cast<uint64_t>(GetCurrentThreadId());
#else
    const uint64_t selfTid = static_cast<uint64_t>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
    std::fprintf(stderr,
        "[GC][diag] === %s: phase=%d(0=Idle,1=Marking,2=Finalize) epoch=%llu "
        "gcPending=%d registered=%zu stopped=%d initiator_tid=%llu ===\n",
        where, phaseInt,
        static_cast<unsigned long long>(gc_epoch_.load()),
        static_cast<int>(gcPending_.load()),
        registered, stopped_threads_.load(),
        static_cast<unsigned long long>(selfTid));
    std::fprintf(stderr, "[GC][diag]   mode=%s\n",
                 diagFullHeartbeat_ ? "precise(heartbeat)" : "sample(25ms)");

    if (diagFullHeartbeat_) {
        // ============ 旧行为：精确心跳（除 mode 行外输出与改动前逐字段一致） ============
        std::lock_guard<std::mutex> lk(threadRootLists_m_);   // 随本块退出而释放
        std::fprintf(stderr, "[GC][diag] rootLists=%zu\n", threadRootLists_.size());
        size_t parkedCount = 0;
        for (size_t i = 0; i < threadRootLists_.size(); ++i) {
            auto* rl = threadRootLists_[i];
            double sinceMs = std::chrono::duration<double, std::milli>(
                now - rl->diag_last_safepoint).count();
            bool parked = rl->diag_parked.load(std::memory_order_relaxed);
            if (parked) parkedCount++;
            size_t handleCount = 0;
            for (GcRootHandleBase* n = rl->head; n; n = n->next_) handleCount++;
            // SUSPECT 判据（第二轮）：未停靠（不在 else/Finalize 等待）且非 initiator
            // ——心跳新鲜却未停靠 = 反复早退/循环别处；心跳陈旧未停靠 = 卡死无检查点
            const char* tag = "";
            if (!parked && rl->diag_tid != selfTid) {
                tag = (sinceMs > 1000.0) ? "  <<<< SUSPECT(stuck)"
                                         : "  <<<< SUSPECT(cycling)";
            }
            std::fprintf(stderr,
                "[GC][diag]   root[%zu] tid=%llu parked=%d last_safepoint=%.1fms ago handles=%zu%s\n",
                i, static_cast<unsigned long long>(rl->diag_tid),
                static_cast<int>(parked), sinceMs, handleCount, tag);
        }
        std::fprintf(stderr, "[GC][diag] parked=%zu / rootLists=%zu (stopped=%d)\n",
            parkedCount, threadRootLists_.size(), stopped_threads_.load());
        return;
    }

    // ============ 方案 C：两阶段采样 ============
    // ⚠️ 诊断路径要分配（vector / unordered_map）。abort 在即，任何分配失败都**不得**让异常
    //    逃逸回 safepoint()（会打断 GC 状态机）；吞掉后照常返回，调用点仍会 std::abort()。
    try {
        const std::vector<DiagSnap> a = collectDiagSnapshot();
        std::this_thread::sleep_for(std::chrono::milliseconds(kDiagSampleMs));
        const std::vector<DiagSnap> b = collectDiagSnapshot();
        printSampledDiff(a, b, selfTid);
    } catch (...) {
        std::fprintf(stderr, "[GC][diag] sample failed (allocation); dump incomplete\n");
    }
}
```

> **`<unordered_map>` 可用性**：`gc.h:40` 已 `#include <unordered_map>`（实测行号；本文件 §4.6 初稿写 `:42`，已更正），`safepoint.cpp` 包含 `gc.h` ⇒ 无需新增 include。
> **`<thread>`**：`gc.h` 已含 ✅

---

## §5 新增 `test/rt/test_gc_diag_classify.cpp`（6 条用例）

```cpp
// ============================================================
// test/rt/test_gc_diag_classify.cpp
//
// 方案 C（AURA_GC_DIAG）两阶段采样的判定函数 classifyDiag 单测。
//
// 为什么不用多线程 harness 测：
//   SUSPECT(cycling) 在 bug-47 修复后几乎无法自然复现——
//   早退条件 `!gcPending_ && !gc_in_progress_` 在 GC 期间恒假，
//   Marking 期的线程又会先命中 :79 的 return。
//   判定逻辑是纯函数，直接构造快照即可覆盖全部分支。
// ============================================================
#include "gc/gc.h"
#include "framework/test_framework.h"

#include <cstdint>

namespace {

aura_rt::DiagSnap mk(uint64_t tid, uint64_t seq, bool parked, uint64_t ticks) {
    aura_rt::DiagSnap s;
    s.tid = tid; s.seq = seq; s.parked = parked; s.ticks = ticks;
    return s;
}

constexpr uint64_t kSelf = 999;

} // namespace

// --- 分支 7：同 seq、ticks 未变、未停靠、非 initiator → Stuck ---
TEST(GcDiagClassify, StuckWhenNoProgress) {
    auto a = mk(100, 1, false, 42);
    auto b = mk(100, 1, false, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Stuck));
}

// --- 分支 8：同 seq、ticks 增长、未停靠、非 initiator → Cycling ---
TEST(GcDiagClassify, CyclingWhenProgress) {
    auto a = mk(100, 1, false, 42);
    auto b = mk(100, 1, false, 43);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Cycling));
}

// --- 分支 5：任一次采样已停靠 → Ok（停靠线程不是 stuck/cycling）---
TEST(GcDiagClassify, ParkedIsNotSuspect) {
    auto a = mk(100, 1, true, 42);
    auto b = mk(100, 1, false, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Ok));

    auto c = mk(100, 1, false, 42);
    auto d = mk(100, 1, true, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&c, &d, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Ok));
}

// --- 分支 6：initiator 自己不打标签 → Ok ---
TEST(GcDiagClassify, SelfTidExcluded) {
    auto a = mk(kSelf, 1, false, 42);
    auto b = mk(kSelf, 1, false, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Ok));
}

// --- 分支 4：seq 不同 → Restarted（TID 复用，与 ticks 大小无关）---
//     关键回归：新线程跑得比旧线程多（b.ticks > a.ticks）也必须判 Restarted，
//     不能因为 delta>0 就判 Cycling。
TEST(GcDiagClassify, TidReusedIsRestarted) {
    auto a = mk(100, 1, false, 5);
    auto b = mk(100, 2, false, 5000);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Restarted));
}

// --- 分支 2 / 3：只在 a / 只在 b ---
TEST(GcDiagClassify, ExitedAndNew) {
    auto a = mk(100, 1, false, 42);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(&a, nullptr, kSelf)),
              static_cast<int>(aura_rt::DiagTag::Exited));

    auto b = mk(100, 2, false, 0);
    EXPECT_EQ(static_cast<int>(aura_rt::classifyDiag(nullptr, &b, kSelf)),
              static_cast<int>(aura_rt::DiagTag::New));
}
```

> **CMake 纳入**：`test/CMakeLists.txt` 用 `GLOB` 递归收集 `test/**/*.cpp`（`:75` 的 message 印证），新文件**无需改 CMake**。
> **include 可达性**：测试目标 `target_include_directories` 已含 `${CMAKE_CURRENT_SOURCE_DIR}/../runtime`（`test/CMakeLists.txt:91/112`）⇒ `#include "gc/gc.h"` 可用。

---

## §6 测试与验证方案

### 6.1 构建

```powershell
cd D:\you\Aura
$env:PATH = 'C:\msys64\ucrt64\bin;' + $env:PATH
$env:TEMP = 'D:\you\Aura\scripts\_tmp'; $env:TMP = $env:TEMP

cmake --build runtime/build      # Rebuild aura_rt
cmake --build build              # aurac（不受影响，应 no work to do）
cmake --build test/build         # 单测（含新增 test_gc_diag_classify.cpp）
```

### 6.2 单测（必做，覆盖 cycling）

```powershell
.\test\build\aura_tests.exe
```

**判据**：
- 基线 **2014 / 2014 / 0**（✅ 已由 Lead 于 2026-12-11 在含 bug-136 改动的工作区独立复跑确认）
- 改动后应为 **2020 / 2020 / 0**（+6 条）
- ⚠️ 实施前**再跑一次** `aura_tests` 记录当时真实基线；若数字已变（例如期间又合入别的批次），
  期望值按「实测基线 + 6」同步调整，**不要**沿用本文档写死的 2020
- `GcDiagClassify.*` 6 条全绿
- **failed 必须为 0**

### 6.3 功能 harness（验证 dump 两种模式，可选但强烈建议）

文件 `scripts/_tmp/diag_t1.cpp`（**不入库**）：

```cpp
#include "gc/gc.h"
#include <chrono>
#include <thread>

int main() {
    auto& gc = aura_rt::GcHeap::instance();
    gc.registerThread(std::this_thread::get_id());
    std::thread stuck([]{
        aura_rt::GcHeap::instance().registerThread(std::this_thread::get_id());
        volatile uint64_t x = 0;
        for (;;) x++;                       // 不调 safepoint ⇒ diag_ticks 恒 0
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    gc.forceGc();                           // STW 2s 超时 → dump → abort
    return 0;
}
```

```powershell
g++ -std=gnu++20 -fcoroutines -O1 -w -I runtime `
    scripts\_tmp\diag_t1.cpp runtime\build\libaura_rt.a `
    -o scripts\_tmp\diag_t1.exe

& .\scripts\_tmp\diag_t1.exe 2>&1 | Tee-Object scripts\_tmp\diag_t1.sample.txt
$env:AURA_GC_DIAG = '1'
& .\scripts\_tmp\diag_t1.exe 2>&1 | Tee-Object scripts\_tmp\diag_t1.full.txt
Remove-Item Env:\AURA_GC_DIAG
```

**判据**：

| 模式 | 必须出现 | 不得出现 |
|---|---|---|
| 默认 | `mode=sample(25ms)`、`progress=+0/25ms  <<<< SUSPECT(stuck)` | `last_safepoint=` |
| `AURA_GC_DIAG=1` | `mode=precise(heartbeat)`、`last_safepoint=2000.xms ago  <<<< SUSPECT(stuck)` | `progress=` |

> **预期非零退出码**（进程 `abort()`）—— harness 以 stderr 内容为判据，不看退出码。
> **尚未实测**：链接 + 运行两段。`registerThread` 内部已调 `ensureTlab() + ensureThreadRootList()`（`tlab.cpp:62-71`），理论上不会断言；若运行期断言，补一次 public 分配入口。
>
> ⚠️ **harness 的两个已知边界**（out.md P2-4）：
> 1. **只造 stuck 线程，不造 cycling**——`SUSPECT(cycling)` 在 bug-47 修复后几乎无法自然复现，
>    端到端 harness 覆盖不到它；该分支**由 `classifyDiag` 单测覆盖**（§6.2 层 1），属有意分工。
> 2. **`stuck` 是 `std::thread` 且未 join/detach`**——正常路径下 `abort()` 先终止进程，不受影响；
>    但若诊断路径抛 `bad_alloc`（见 §4.6 的 OOM 说明），进程不再 abort、`main` 返回时
>    joinable thread 析构会 `std::terminate`。该行为可接受（进程本就要死），但别把它误读成新 bug。

### 6.4 回归（必须全跑）

```powershell
$env:TEMP = 'D:\you\Aura\scripts\_tmp'; $env:TMP = $env:TEMP

powershell -ExecutionPolicy Bypass -File .\scripts\f15_diff_baseline.ps1 -Group G1,G2
powershell -ExecutionPolicy Bypass -File .\scripts\f15_diff_baseline.ps1 -Group G4
powershell -ExecutionPolicy Bypass -File .\scripts\f15_used_regression.ps1
```

**判据**：harness 两组 `DIFF=0 / COMPILE_FAIL=0 / UNRESOLVED=0 / TIMEOUT=0`；`used/1..6` **6/6**。

### 6.5 stdout 一致性 + 稳定性

```powershell
.\.test\perf_suite.exe > scripts\_tmp\ps_default.txt 2>$null
$env:AURA_GC_DIAG = '1'
.\.test\perf_suite.exe > scripts\_tmp\ps_full.txt 2>$null
Remove-Item Env:\AURA_GC_DIAG
Compare-Object (Get-Content scripts\_tmp\ps_default.txt) (Get-Content scripts\_tmp\ps_full.txt)
# 期望：无输出

1..100 | ForEach-Object { .\.test\perf_suite.exe > $null 2>$null
    if ($LASTEXITCODE -ne 0) { "FAIL at $_"; break } }
# 期望：无 FAIL
```

### 6.6 性能对比（由 owner 执行）

见 plan §6.3。判据：默认模式 ≤ `AURA_GC_DIAG=1` 模式的 **60%**。

---

## §7 回滚

全部为增量分支，`ThreadRootList` 只加字段，无破坏性变更。

```powershell
# 已跟踪文件：回到 HEAD
git checkout -- runtime/gc/gc.h runtime/gc/gc.cpp runtime/gc/roots.cpp runtime/gc/safepoint.cpp
# 新增未跟踪文件：git checkout 对它无效，必须删除
Remove-Item -Force test/rt/test_gc_diag_classify.cpp
cmake --build runtime/build; cmake --build test/build
```

> ⚠️ `git checkout -- <未被跟踪的新文件>` 会报 `error: pathspec ... did not match`，
> 新增文件只能 `Remove-Item`（或 `git clean -f test/rt/test_gc_diag_classify.cpp`）。

单点开关回滚：把 `parseDiagEnv()` 的 `diagFullHeartbeat_ = false;` 与 `!(` 判定改为恒 `true` ⇒ 全局退回旧行为（无需重编其它文件）。

---

## §8 实施顺序

| # | 步骤 | 产物 |
|---|---|---|
| 1 | `gc.h` §1.1–1.5 | 编译通过（行为不变） |
| 2 | `gc.cpp` §2.1–2.3 | 编译通过 |
| 3 | `roots.cpp` §3 | 编译通过 |
| 4 | `test/rt/test_gc_diag_classify.cpp` §5 | `aura_tests` 2020/2020/0（此时 `classifyDiag` 已可测） |
| 5 | `safepoint.cpp` §4.1–4.3（热路径 + 停靠循环） | 功能等价，可跑回归 |
| 6＋7 | `safepoint.cpp` §4.4–4.6（两处 `unlock` **与** dump 重构**合并为一步**） | **必跑 §6.3 harness**（验证无自死锁） |

> ⚠️ **第 6/7 步必须合并**（out.md P2-3）：若先只改 `unlock` 而 dump 仍是旧实现，
> 「避免 25ms 自遮挡」的理由尚不存在，中间态语义半新半旧；合并后一次到位，只需验证一次。
> ⚠️ 这是**唯一可能引入自死锁**的步骤（`std::mutex` 非递归）。必须按 §4.6 的结构：
> full 分支整块 + `return`，sample 分支不得在该块内。落地后**立即**跑 §6.3 harness。
| 8 | §6.4 回归 + §6.5 一致性 | 全绿 |
| 9 | `gc.h` 顶部注释补 `AURA_GC_DIAG` 说明 | — |
| 10 | 性能对比（owner） | 相对判据 |

> ⚠️ 第 7 步是**唯一可能引入自死锁**的步骤（`std::mutex` 非递归）。必须按 §4.6 的结构：full 分支整块 + `return`，sample 分支不得在该块内。

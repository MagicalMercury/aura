# 方案 C 实施计划：`AURA_GC_DIAG` 双模式 safepoint 诊断（本机版 v2）

> 项目：Aura 运行时（`runtime/gc`）
> 目标构建：**本机 `D:\you\Aura` / Windows / MSYS2 UCRT64 g++ / CMake（`runtime/build` = Debug）**
> 状态：待评审（v2——吸收外部审查 `out.md` 的 3 项 P1 + 自查 4 项）
> 关联问题：`GcHeap::safepoint()` 每次调用都读 `steady_clock`，占 `perf_suite` 运行时间约 55–65%

---

## 0. 修订说明

### 0.1 v1 → v2 变更总览

| 来源 | 问题 | v2 处理 | 落点 |
|---|---|---|---|
| out.md **P1-1** | `diag_tid` 加宽后 `selfTid` 未同步 ⇒ 非 Windows 下 initiator 被误标 SUSPECT | `selfTid` 两条分支同改 `uint64_t`；`:686` `%u→%llu` | §3.4 |
| out.md **P1-2** | `b.ticks < a.ticks ⇒ restarted` 只覆盖「新线程还没跑够」，跑够后仍误判 cycling | 新增 `diag_seq`（每 list 唯一、单调递增），判定改为「**seq 不同 ⇒ restarted**」，与 ticks 大小无关 | §3.2 / §3.5 |
| out.md **P1-3** | `collectDiagSnapshot` 遍历无锁 `head` 链 ⇒ UAF（诊断对象恰是未停靠线程） | **sample 分支不统计 `handles`**（不碰链）；full 分支保留链遍历（与现状一致） | §3.5 / §5 |
| **N-1（自查）** | dump 持 `all_stopped_m_` 做 25ms 采样 ⇒ **把 cycling 线程挡住 ⇒ delta=0 ⇒ 误标 stuck**；且 cycling 在 bug-47 修完后本就极难自然产生 | ① 两个调用点在 dump 前 `lk.unlock()`；② **判定逻辑抽成纯函数 `classifyDiag`**，cycling 场景用单测覆盖，不靠真线程 | §3.4 / §3.5 / §6.2 |
| **N-2（自查）** | out.md 推荐的 `diag_handles` 原子 `fetch_add` 会拖慢 **`GcRootHandle` 构造**（比 safepoint 还高频） | 不引入该计数（见 P1-3 的处理） | §5 |
| **N-3（自查）** | `sleep_for(25ms)` 在 Windows 实际 25–31ms（定时器粒度 ~15.6ms）；且 `SleepEx` 可被 APC 提前唤醒 | **保持 `sleep_for`**，plan 内加免责：判据是 `0 vs >0`，不依赖窗口精度 | §3.5 / §9-4 |
| out.md **P2-1** | 行号漂移 | 全部修正：`dumpThreadStates` `:666-710`、`lock_guard` `:687`、`ThreadRootList` `:260-274` | §2 / §4 |
| out.md **P2-2** | 验收判据 2 与 §5 自相矛盾（是否豁免 `mode=` 行） | 判据 2 统一为「**除新增 `mode=` 行外**逐字段一致」 | §1 |
| out.md **P2-3** | `off` 大小写敏感 | `strcasecmp` 不可移植 ⇒ 手动小写化比较；文档标明接受大小写 | §3.1 |
| out.md **P2-4** | 若干声称未实测 | 转 `change.md` 前逐条实测（§9-5 清单） | §9 |

### 0.2 v1 已确立、v2 保持不变的判断（复核后仍成立）

- **T-1 自死锁**：`dumpThreadStates:687` 的 `lock_guard` 持到 `:710` ⇒ 旧逻辑必须整体移入 `if (diagFullHeartbeat_) { … return; }` 块。
- **锁序**：两个 dump 调用点都在 `all_stopped_m_` 的 `unique_lock`（`:202` / `:726`）内；嵌套仅 `all_stopped_m_ → threadRootLists_m_`，无反向。
- **`diag_tid` 发布安全**：`roots.cpp:72-76` 在 `:80-81` 的持锁 `push_back` **之前**写完 ⇒ collect 持同一锁读时有 mutex happens-before。
- **单写者 `load+store` 优于 `fetch_add`**：避免 `lock xadd`。
- **`AURA_GC_DIAG` 作为开关名**（`owner` 已确认；初稿 §1/§3.1 即为此名，不采用 `AURA_GC_LOG` 复用方案 —— 后者会把「要精确心跳」与「要 GC 日志刷屏」绑死）。

### 0.3 本机化

| 初稿 | 本机实际 | 处理 |
|---|---|---|
| `build-rel/runtime/libaura_rt.a` | 无 `build-rel/`；`runtime/build` 是 Debug（`CMakeCache.txt` 的 `CMAKE_BUILD_TYPE=` 空，`runtime/CMakeLists.txt:32-33` 空时反填 Debug） | 另建 **`runtime/build-rel`**（out-of-source 并存） |
| `hyperfine` | 无 | pwsh `Measure-Command` ×5 取中位数 |
| Linux `perf` / `callgrind` | 无 | 删除；改为同一二进制「默认 vs `AURA_GC_DIAG=1`」相对对比 |
| 133 ms / 57.2 ms | Linux 工作副本数据 | 保留在附录作趋势参考；本机验收用**相对判据** |

---

## 1. 目标与验收标准

**目标**

- **默认（未设置 `AURA_GC_DIAG`）**：走「零时钟」方案 C —— 热路径只做一次计数自增；死锁时用**两阶段采样**以 ticks 增量区分 `stuck` / `cycling`。
- **`AURA_GC_DIAG=1`**：完全恢复现有精确心跳（`diag_last_safepoint` 时间戳 + `sinceMs > 1000` 判据），用于排查死锁。

**验收标准（本机口径）**

| # | 判据 | 验证方式 |
|---|---|---|
| 1 | **相对性能**：同一份 `.test/perf_suite` O2 产物，默认模式耗时 **≤ `AURA_GC_DIAG=1` 模式的 60%** | §6.3（**由 owner 执行**，AI 不跑性能回归） |
| 2 | `AURA_GC_DIAG=1` 时 dump 输出 **除新增 `mode=precise(heartbeat)` 一行外**与改动前逐字段一致 | §6.2 |
| 3 | 默认模式能正确区分 `SUSPECT(stuck)` / `SUSPECT(cycling)` / `restarted` | §6.2 **单测**（`classifyDiag` 纯函数）+ T1 只验 stuck/parked |
| 4 | 两种模式下程序 **stdout 逐字节一致** | §6.4 ④ |
| 5 | **零回归**：`aura_tests` **2014 / 2014 / 0**；harness 两组 `DIFF=0`；`used/1..6` 6/6 | §6.4 |
| 6 | 连续 100 次正常运行无 abort | §6.4 ⑤ |

> ⚠️ 判据 1 的绝对值（初稿 `133 → ≤60 ms`）来自 Linux 工作副本，**不适用于本机**。本机只需「默认明显快于 full」的相对结论。

---

## 2. 现状与约束

| 位置 | 现状 |
|---|---|
| `runtime/gc/safepoint.cpp:72` | 热路径：**每次 safepoint 读 `steady_clock::now()`**（唯一热点） |
| `runtime/gc/safepoint.cpp:104` | Finalize 分支停靠等待循环内每 5 ms 刷新（低频） |
| `runtime/gc/safepoint.cpp:293` | 非 initiator 停靠等待循环内每 5 ms 刷新（低频） |
| `runtime/gc/roots.cpp:67-98` | `ensureThreadRootList()`：`diag_tid` 赋值 `:72-76`，**持锁 `push_back` `:80-81`** |
| `runtime/gc/safepoint.cpp:666-710` | 唯一消费者 `dumpThreadStates()`；`now` `:667`，`selfTid` `:674-678`，头部 `%u` `:684-687`，**`lock_guard` `:687` 持到 `:710`**，`%u` 打印 `:704-705` |
| `runtime/gc/gc.h:260-274` | `ThreadRootList`：`diag_tid`(`unsigned`) `:267` / `diag_last_safepoint` `:268` / `diag_parked` `:272` |
| `runtime/gc/gc_interrupt.cpp:17-34` | 已有跨平台定时范式（`SleepEx` / `sleep_for`），**语义为「可被打断」，本方案不复用** |

**锁序事实**

- 两个调用点 —— `:212`（STW DEADLOCK，1s）与 `:738`（ROOT STOP TIMEOUT，2s）—— 都在 `std::unique_lock<std::mutex> lk(all_stopped_m_)`（`:202` / `:726`）作用域内。
- 函数内 `:687` 再取 `threadRootLists_m_` ⇒ 全局锁序 **`all_stopped_m_` → `threadRootLists_m_`**（仅此一条路径嵌套）。
- **v2 新增**：`:212` / `:738` 处 dump 前先 `lk.unlock()`（反正下一句是 `abort()`）⇒ dump 全程**不持有任何 `all_stopped_m_`**，两阶段采样的 `sleep` 不会挡住被诊断的线程（N-1）。

**约束**

- `AURA_GC_LOG` 是独立子系统（`gc.cpp:93-128`），**本次不合并、不改动、不作为开关**。
- 本机 `GcHeap::safepoint()` / `forceGc()` / `registerThread()` 在 `gc.h` **public** 段（`:228` / `:231` / `:234`）；`registerThread` 内部 `ensureTlab() + ensureThreadRootList()`（`tlab.cpp:62-71`）。
- `runtime/build` 为 Debug。性能对比需另建 `runtime/build-rel`，**不得翻转现有 `runtime/build`**。

---

## 3. 设计

### 3.1 开关语义

```cpp
// runtime/gc/gc.cpp —— 构造函数，紧跟 parseGcLogEnv() 之后
parseDiagEnv();

void GcHeap::parseDiagEnv() {
    const char* e = std::getenv("AURA_GC_DIAG");
    if (!e || !*e) { diagFullHeartbeat_ = false; return; }        // 未设置 ⇒ 方案 C
    // 手动小写化比较（strcasecmp 非可移植）：接受 off/OFF/0 为「关闭」
    std::string v(e);
    for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    diagFullHeartbeat_ = !(v == "0" || v == "off");
    if (diagFullHeartbeat_)
        std::fprintf(stderr, "[GC][diag] precise heartbeat enabled (AURA_GC_DIAG)\n");
}
```

- 未设置 / 空 / `0` / `off`（任意大小写）→ **方案 C**（默认）。
- `1` / `full` / 其它非空值 → **旧版精确心跳**。
- 进程启动后修改环境变量不生效（与 `AURA_GC_LOG` 一致）→ 注释写明。
- 依赖：`<cstdlib>`（`gc.cpp:13` 已有）、`<string>`、`<cctype>`（新增则一并注明）。

### 3.2 数据结构（`runtime/gc/gc.h:260-274`）

```cpp
struct ThreadRootList {
    GcRootHandleBase* head;
    // 【v2 / P1-1】加宽到 uint64_t：Windows TID 32 位零扩展；非 Windows 路径由
    //   std::hash<thread::id> 完整值。**必须与 dumpThreadStates 的 selfTid 同宽**，
    //   否则非 Windows 下 initiator 恒不等于自身 ⇒ 被误标 SUSPECT。
    uint64_t diag_tid = 0;
    // 【v2 / P1-2】list 的唯一序号（单调递增，进程内全局）。两阶段采样用它判断
    //   「同一个 TID 是否已经换了线程」——TID 复用后新 list 的 seq 必然不同，
    //   与 ticks 大小无关（仅靠 b.ticks < a.ticks 判断会漏掉「新线程跑得比旧线程多」）。
    uint64_t diag_seq = 0;
    std::chrono::steady_clock::time_point diag_last_safepoint{};  // 仅 full 模式维护
    std::atomic<bool> diag_parked{false};
    // 方案 C 的进度计数：单写者（仅属主线程写）+ 多读者（dump 时读）
    std::atomic<uint64_t> diag_ticks{0};
    ThreadRootList() : head(nullptr) {}
};
static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "方案 C 要求 64 位原子；32 位平台请降级为「节流时间戳」（见 §9-3）");

// GcHeap 私有成员
bool diagFullHeartbeat_ = false;              // 仅构造期写入
std::atomic<uint64_t> diagSeqCounter_{0};     // list 创建时 fetch_add（每线程一次，非热路径）
static constexpr int kDiagSampleMs = 25;
void parseDiagEnv();
```

**为什么不用 `fetch_add` 做 ticks**：单写者 ⇒ `load(relaxed)+1 → store(relaxed)` 在 x86-64 上是 `mov/add/mov`；`fetch_add` 会生成 `lock xadd`（约 20 cycles + 完整屏障）。

**为什么 `diag_seq` 用原子 `fetch_add`**：`ensureThreadRootList` 里 `tl_roots_ = list`（`:78`）发生在持锁 `push_back`（`:80`）**之前**，中间有窗口；用原子分配序号可让 seq 在 list 对外可见前就绪，且**每线程只执行一次**，不在热路径。

**不新增 `diag_handles`（N-2）**：`registerRootThreadLocal` / `unregisterRootThreadLocal` 是 `GcRootHandle` 构造/析构的**无锁热路径**，加原子计数会把 `lock` 前缀带进每一个根句柄的创建。`handles` 已由 bug-86 笔记证明是 red herring（三组现场 10/2/0 只是 dump 时刻的瞬时值）⇒ **sample 分支直接不统计**。

### 3.3 热路径（`safepoint.cpp:72`）

```cpp
if (tl_roots_) {
    // 方案 C：单写者自增，无时钟调用
    tl_roots_->diag_ticks.store(
        tl_roots_->diag_ticks.load(std::memory_order_relaxed) + 1,
        std::memory_order_relaxed);
    if (diagFullHeartbeat_)                        // 默认 false，分支可预测
        tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
}
```

`L104` / `L293`（两个停靠等待循环，每 5 ms）改为：

```cpp
if (diagFullHeartbeat_)
    tl_roots_->diag_last_safepoint = std::chrono::steady_clock::now();
```

> 默认模式下停靠线程的 `diag_ticks` 不再增长 —— **期望行为**：入口自增一次后停住，`parked=1` 使其不参与判定。

### 3.4 调用点与 `dumpThreadStates` 重构

#### 3.4.1 两个调用点先 `unlock`（N-1）

```cpp
// safepoint.cpp:212 附近
std::fprintf(stderr, "[GC] *** STW DEADLOCK ***: ...");
lk.unlock();                                  // ← v2 新增：不持 all_stopped_m_ 做诊断
dumpThreadStates("STW DEADLOCK");
std::abort();

// safepoint.cpp:738 附近
std::fprintf(stderr, "[GC] *** ROOT STOP TIMEOUT *** ...");
lk.unlock();                                  // ← v2 新增
dumpThreadStates("ROOT STOP TIMEOUT");
std::abort();
```

**理由**：dump 的 sample 分支要 `sleep` 25 ms。若此时持有 `all_stopped_m_`，被诊断的 cycling 线程下一次 `safepoint()` 会阻塞在该锁上 ⇒ 采样窗口内 ticks 不再增长 ⇒ `delta=0` ⇒ **被误标 `stuck`**。`unlock` 后不存在这个自遮挡；且下一句就是 `abort()`，提前放锁无副作用。

#### 3.4.2 函数结构（T-1 必须照此结构，否则自死锁）

现状骨架：`now`（`:667`）→ 头部（`:670-687`，含 `%u` 的 selfTid）→ **`lock_guard`（`:687`）持到 `:710`**。

```cpp
void GcHeap::dumpThreadStates(const char* where) {
    const auto now = std::chrono::steady_clock::now();
    // ... 头部（不含 threadRootLists_m_）...
    // 【v2 / P1-1】selfTid 与 diag_tid 同宽
#ifdef _WIN32
    const uint64_t selfTid = static_cast<uint64_t>(GetCurrentThreadId());
#else
    const uint64_t selfTid = static_cast<uint64_t>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
    std::fprintf(stderr,
        "[GC][diag] === %s: phase=%d(0=Idle,1=Marking,2=Finalize) epoch=%llu "
        "gcPending=%d registered=%zu stopped=%d initiator_tid=%llu ===\n",   // ← %u→%llu
        where, phaseInt, ..., static_cast<unsigned long long>(selfTid));
    std::fprintf(stderr, "[GC][diag]   mode=%s\n",
                 diagFullHeartbeat_ ? "precise(heartbeat)" : "sample(25ms)");

    if (diagFullHeartbeat_) {
        // ===== 旧逻辑原样保留，仅整体移入本块（锁随块退出）=====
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
            const char* tag = "";
            if (!parked && rl->diag_tid != selfTid)
                tag = (sinceMs > 1000.0) ? "  <<<< SUSPECT(stuck)"
                                         : "  <<<< SUSPECT(cycling)";
            std::fprintf(stderr,
                "[GC][diag]   root[%zu] tid=%llu parked=%d last_safepoint=%.1fms ago handles=%zu%s\n",
                i, static_cast<unsigned long long>(rl->diag_tid),
                static_cast<int>(parked), sinceMs, handleCount, tag);
        }
        std::fprintf(stderr, "[GC][diag] parked=%zu / rootLists=%zu (stopped=%d)\n",
            parkedCount, threadRootLists_.size(), stopped_threads_.load());
        return;                                   // ← 关键：块退出即释放锁
    }

    // ===== 方案 C：两阶段采样（不碰 head 链）=====
    const auto a = collectDiagSnapshot();
    std::this_thread::sleep_for(std::chrono::milliseconds(kDiagSampleMs));
    const auto b = collectDiagSnapshot();
    printSampledDiff(a, b, selfTid);              // 判定走纯函数 classifyDiag
}
```

> ⚠️ **T-1 自死锁**：`std::mutex` 非递归。若把 sample 分支写在 `:687` 的 `lock_guard` 作用域内、又调自带加锁的 `collectDiagSnapshot()` ⇒ 立即死锁。必须按上面结构让 full 分支整体入块并 `return`。

### 3.5 两阶段采样与判定

#### 3.5.1 快照（不碰 head 链）

```cpp
struct DiagSnap { uint64_t tid; uint64_t seq; bool parked; uint64_t ticks; };

std::vector<DiagSnap> GcHeap::collectDiagSnapshot() {
    std::vector<DiagSnap> v;
    std::lock_guard<std::mutex> lk(threadRootLists_m_);   // 短临界区，返回即释放
    v.reserve(threadRootLists_.size());
    for (auto* rl : threadRootLists_) {
        // 【v2 / P1-3】只读标量字段，**不遍历 rl->head**：
        //   head 链由属主线程无锁增删（roots.cpp:33-52 的 register/unregister、
        //   :56-64 的 moveRootNode），而 dump 的触发条件恰是「停靠未完成」——
        //   被诊断线程正在改链，遍历会撞已释放节点（UAF）。
        v.push_back({rl->diag_tid,
                     rl->diag_seq,
                     rl->diag_parked.load(std::memory_order_relaxed),
                     rl->diag_ticks.load(std::memory_order_relaxed)});
    }
    return v;
}
```

#### 3.5.2 判定逻辑抽成**纯函数**（N-1：可单测，不依赖真线程）

```cpp
// runtime/gc/gc.h（inline，供 test/rt 直接 include 测试）
enum class DiagTag : uint8_t { Ok, Stuck, Cycling, Exited, Restarted, New };

// a = 第一阶段快照（nullptr = 该 TID 未出现）；b = 第二阶段快照
inline DiagTag classifyDiag(const DiagSnap* a, const DiagSnap* b, uint64_t selfTid) {
    if (!a && !b)  return DiagTag::Ok;
    if ( a && !b)  return DiagTag::Exited;
    if (!a &&  b)  return DiagTag::New;
    if (a->seq != b->seq) return DiagTag::Restarted;   // 【P1-2】TID 复用 ⇒ 换线程
    const bool parked = a->parked || b->parked;        // 保守：任一次采样停靠即视为停靠
    if (parked)              return DiagTag::Ok;
    if (a->tid == selfTid)   return DiagTag::Ok;       // initiator 自己不打标签
    if (b->ticks == a->ticks) return DiagTag::Stuck;   // 窗口内零进展
    return DiagTag::Cycling;                            // 有进展但未停靠
}
```

**为什么必须抽纯函数**：`SUSPECT(cycling)` 在 bug-47 修复后极难自然产生（早退条件 `!gcPending_ && !gc_in_progress_` 在 GC 期间恒假；Marking 期又会先行 return）。若只靠 T1 多线程 harness，**cycling 分支实际测不出来**。抽成纯函数后，`test/rt/test_gc_diag_classify.cpp` 可以直接构造 6 种输入组合逐个断言。

#### 3.5.3 输出格式

```text
[GC][diag] === ROOT STOP TIMEOUT: phase=0(Idle) epoch=3 ... initiator_tid=10230 ===
[GC][diag]   mode=sample(25ms)
[GC][diag]   root[0] tid=10231 parked=0 progress=+0/25ms    <<<< SUSPECT(stuck)
[GC][diag]   root[1] tid=10232 parked=0 progress=+3124/25ms <<<< SUSPECT(cycling)
[GC][diag]   root[2] tid=10230 parked=1 progress=+0/25ms
[GC][diag] parked=1 / rootLists=3 stopped=1
[GC][diag] exited=0 new=0 restarted=0
```

- `handles` 在 sample 模式**不输出**（P1-3）；full 模式保留（与现状一致）。
- 判定按 **`(tid, seq)`** 联合匹配；`exited` / `new` / `restarted` 三个计数单独汇总一行。

---

## 4. 改动清单（本机实测行号）

| 文件 | 位置 | 改动 | 行数 |
|---|---|---|---:|
| `runtime/gc/gc.h` | `:260-274` | `diag_tid` → `uint64_t`；新增 `diag_seq`；`diag_ticks`；`static_assert`；`DiagSnap` / `DiagTag` / `classifyDiag`（inline）；GcHeap 私有成员 4 项 | +30 |
| `runtime/gc/gc.cpp` | 构造函数 `parseGcLogEnv();` 后 | 调 `parseDiagEnv()`；实现（含小写化） | +18 |
| `runtime/gc/roots.cpp` | `:67-98` | `diag_tid` 两条分支 → `uint64_t`；`diag_seq = diagSeqCounter_.fetch_add(1, relaxed) + 1` | +6 |
| `runtime/gc/safepoint.cpp` | `:72` | 热路径「ticks++ / 条件心跳」 | +4 |
| `runtime/gc/safepoint.cpp` | `:104` / `:293` | 时间戳写入加 `if (diagFullHeartbeat_)` | +3 |
| `runtime/gc/safepoint.cpp` | `:212` / `:738` | dump 前 `lk.unlock();` | +2 |
| `runtime/gc/safepoint.cpp` | `:666-710` | `mode=` 行；`selfTid` → `uint64_t`；full 块重构（含 `%u→%llu` ×2）；sample 分支；`collectDiagSnapshot()` | +60 |
| `test/rt/test_gc_diag_classify.cpp` | 新增 | `classifyDiag` 6 种组合 + seq 复用 + parked 保守合并 | +90 |
| **合计** | | | **≈ +213**（其中新增单测 90） |

---

## 5. 边界与并发分析

| 场景 | 行为 |
|---|---|
| 线程在两次采样间退出 | 第二阶段重新遍历；只在 `a` 出现 ⇒ `Exited`，**不 deref 旧指针**（快照是值拷贝） |
| 线程在两次采样间新建 | ⇒ `New`，不参与判定 |
| **TID 复用（P1-2）** | 新 list 的 `diag_seq` 必然不同于旧 list ⇒ `Restarted`，与 ticks 大小无关 |
| 线程在采样间停靠/唤醒 | `parked` 取 `a \|\| b`（保守）；停靠即不打标签 |
| `ticks` 溢出 | `uint64_t`；10^9 次/秒也要 584 年 |
| 计数读取撕裂 | `atomic<uint64_t>` relaxed load，无 UB；x86-64 上是普通 `mov`（`static_assert` 已守） |
| **`head` 链并发（P1-3）** | sample 分支**完全不遍历**；full 分支保留（与现状同级风险，仅在 `abort()` 前一刻） |
| **`diag_handles` 未引入（N-2）** | 避免给 `GcRootHandle` 构造热路径加 `lock` 前缀 |
| **dump 持锁（N-1）** | v2 起两个调用点先 `lk.unlock()` ⇒ dump 期间不持 `all_stopped_m_`，不自遮挡 cycling 线程 |
| **`sleep_for` 精度（N-3）** | Windows 实际 25–31 ms（定时器粒度 ~15.6 ms）；判据为 `0 vs >0`，**不依赖窗口精度**；若被 APC 提前唤醒，窗口变短但判据不变 |
| `AURA_GC_DIAG=1` | 走旧分支，不 sleep；输出**除 `mode=` 行外**与改动前逐字段一致 |
| abort 延迟 | 默认模式 +25 ms（**仅异常路径**） |
| **bug-86 判据是否退化** | `:104/:293` 条件化后默认模式停靠线程不刷时间戳 —— 但默认模式**不读时间戳**（读 ticks），且 `parked=1` 不参与判定 ⇒ 无影响；full 模式两处照常刷新 ⇒ 与现状一致 |

---

## 6. 验证方案（本机命令）

### 6.1 构建

```powershell
cd D:\you\Aura
$env:PATH = 'C:\msys64\ucrt64\bin;' + $env:PATH
$env:TEMP = 'D:\you\Aura\scripts\_tmp'; $env:TMP = $env:TEMP

cmake --build runtime/build          # 日常（Debug），回归用
cmake --build build
cmake --build test/build

cmake -S runtime -B runtime/build-rel -G Ninja -DCMAKE_BUILD_TYPE=Release   # 仅性能对比
cmake --build runtime/build-rel
```

> ⚠️ `runtime/CMakeLists.txt:32-33`：`CMAKE_BUILD_TYPE` 为空时**自动反填 Debug**。新建 `runtime/build-rel` 必须显式 `-DCMAKE_BUILD_TYPE=Release`。**不要**删 `runtime/build` 去构建 Release。

### 6.2 功能验证（两层）

**层 1：`classifyDiag` 纯函数单测（必做，覆盖 cycling）** → `test/rt/test_gc_diag_classify.cpp`

| 用例 | 输入 | 期望 |
|---|---|---|
| `StuckWhenNoProgress` | 同 seq，同 ticks，未停靠，非 self | `Stuck` |
| `CyclingWhenProgress` | 同 seq，ticks 增长，未停靠，非 self | `Cycling` |
| `ParkedIsNotSuspect` | `a.parked=true`、`b.parked=false` | `Ok` |
| `SelfTidExcluded` | 同 seq，同 ticks，`tid==selfTid` | `Ok` |
| `TidReusedIsRestarted` | **seq 不同**、`b.ticks > a.ticks`（模拟新线程跑得更多） | `Restarted` |
| `ExitedAndNew` | 只有 `a` / 只有 `b` | `Exited` / `New` |

**层 2：T1 harness（只验 stuck + parked，不指望 cycling）** → `scripts/_tmp/diag_t1.cpp`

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
        for (;;) x++;                                  // 不调 safepoint ⇒ ticks 恒 0
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    gc.forceGc();                                      // STW 等 2s → dump → abort
    return 0;
}
```

编译（✅ include 通路已实测 `COMPILE_OK`）：

```powershell
g++ -std=gnu++20 -fcoroutines -O1 -w -I runtime `
    scripts\_tmp\diag_t1.cpp runtime\build\libaura_rt.a `
    -o scripts\_tmp\diag_t1.exe
```

运行（**预期 abort**，退出码非 0）：

```powershell
& .\scripts\_tmp\diag_t1.exe 2>&1 | Tee-Object scripts\_tmp\diag_t1.sample.txt
$env:AURA_GC_DIAG = '1'
& .\scripts\_tmp\diag_t1.exe 2>&1 | Tee-Object scripts\_tmp\diag_t1.full.txt
Remove-Item Env:\AURA_GC_DIAG
```

**预期**：默认模式 `mode=sample(25ms)` + `progress=+0/25ms <<<< SUSPECT(stuck)`；full 模式 `mode=precise(heartbeat)` + `last_safepoint=2000.xms ago <<<< SUSPECT(stuck)`。

> ⚠️ 尚未实测的只剩「链接 + 运行」两段。`registerThread` 内部已调 `ensureTlab()`（`tlab.cpp:62-71`），理论上不会断言；若运行期触发断言，补一次 public 分配入口。

### 6.3 T2 性能验证（**由 owner 执行**，AI 不跑性能回归）

```powershell
g++ -std=gnu++20 -fcoroutines -O2 -w -I .test -I runtime `
    .test\perf_suite.cpp runtime\build-rel\libaura_rt.a -o .test\perf_suite_rel.exe

1..5 | ForEach-Object { Measure-Command { .\.test\perf_suite_rel.exe > $null } }   # 默认
$env:AURA_GC_DIAG = '1'
1..5 | ForEach-Object { Measure-Command { .\.test\perf_suite_rel.exe > $null } }   # full
Remove-Item Env:\AURA_GC_DIAG
```

**判据**：默认模式 ≤ full 模式的 **60%**。

### 6.4 回归（**必须全跑**）

```powershell
$env:TEMP = 'D:\you\Aura\scripts\_tmp'; $env:TMP = $env:TEMP

.\test\build\aura_tests.exe                                  # 2014 → 2014 + 新增 ≥6，failed=0
powershell -ExecutionPolicy Bypass -File .\scripts\f15_diff_baseline.ps1 -Group G1,G2
powershell -ExecutionPolicy Bypass -File .\scripts\f15_diff_baseline.ps1 -Group G4
powershell -ExecutionPolicy Bypass -File .\scripts\f15_used_regression.ps1

# stdout 一致性（两种模式）
.\.test\perf_suite.exe > scripts\_tmp\ps_default.txt 2>$null
$env:AURA_GC_DIAG = '1'
.\.test\perf_suite.exe > scripts\_tmp\ps_full.txt 2>$null
Remove-Item Env:\AURA_GC_DIAG
Compare-Object (Get-Content scripts\_tmp\ps_default.txt) (Get-Content scripts\_tmp\ps_full.txt)
# 期望：无输出

# 连续 100 次
1..100 | ForEach-Object { .\.test\perf_suite.exe > $null 2>$null; if ($LASTEXITCODE -ne 0) { "FAIL at $_"; break } }
```

---

## 7. 风险与回滚

| 风险 | 等级 | 缓解 | 回滚 |
|---|---|---|---|
| **T-1 `lock_guard` 作用域误留 ⇒ 自死锁** | **高** | §3.4.2 强制结构（旧逻辑整体入块 + `return`）；落地后必跑 T1 | 还原 `dumpThreadStates` 整函数 |
| **P1-1 `selfTid` 与 `diag_tid` 不同宽** | **高** | §3.4.2 两条分支同改 `uint64_t`；`%llu` ×2 | 同宽改回 `unsigned` |
| **P1-3 `head` 链 UAF** | **高** | sample 分支不遍历链（§3.5.1） | 恢复遍历（退回 v1 风险） |
| **N-1 dump 自遮挡 cycling** | 中 | 调用点 `lk.unlock()`；判定走纯函数单测 | 去掉 unlock 仅影响诊断准确性 |
| TID 复用误判 | 中 | `diag_seq` 判定（§3.5.2） | 删 seq 分支 |
| 两阶段误判（窗口内停靠） | 中 | `parked = a \|\| b`；只对未停靠打标签 | — |
| `sleep_for` 精度 / APC 唤醒 | 低 | 判据为 `0 vs >0`，不依赖精度 | 换 `CreateWaitableTimerExW(HIGH_RESOLUTION)`（v1 讨论过，收益≈0） |
| 计数自增拖慢热路径 | 低 | 单写者 load/store；若超标 → §9-3 降级 | 退化为「节流时间戳」 |
| `AURA_GC_DIAG=1` 行为变化 | 低 | 完整保留旧路径，可 A/B | 构造期默认值改 `true` |
| 误改 `:104/:293` 导致 bug-86 诊断退化 | 中 | §5 末行已论证两种模式均不退化；T1 full 分支逐字段对照 | 恢复无条件刷新 |

**整体回滚**：全部为增量分支，`git checkout -- runtime/gc/` 即完全回退；`ThreadRootList` 只加字段，无破坏性变更。

---

## 8. 实施顺序（本机）

1. `gc.h`：`diag_tid` 加宽 + `diag_seq` + `diag_ticks` + `static_assert` + `DiagSnap`/`DiagTag`/`classifyDiag`（**不改行为**）
2. `gc.cpp`：`parseDiagEnv()` + 构造函数调用
3. `roots.cpp:67-98`：`diag_tid` 两条分支 → `uint64_t`；`diag_seq` 分配
4. `test/rt/test_gc_diag_classify.cpp`：先写单测（此时 `classifyDiag` 已可测）
5. `safepoint.cpp:72`：热路径「ticks++ / 条件心跳」
6. `safepoint.cpp:104/:293`：时间戳写入加条件
7. `safepoint.cpp:212/:738`：`lk.unlock()`
8. `safepoint.cpp:666-710`：`dumpThreadStates` 重构（**按 §3.4.2 结构**）+ `collectDiagSnapshot()`
9. `cmake --build runtime/build` → 修编译错误 → `build` / `test/build`
10. 跑 §6.2 层 1 单测 → 层 2 T1 → §6.4 回归
11. 写 `gc.h` 顶部注释 / README 说明 `AURA_GC_DIAG`
12. T2 性能对比由 owner 执行

---

## 9. 待确认项

1. **采样窗口**：默认 25 ms。可改 15/50 ms。**建议保持 25 ms**。
2. **`AURA_GC_DIAG` 取值**：未设置 / 空 / `0` / `off`（任意大小写）= 方案 C；其余 = 旧版。
3. **32 位平台降级**：`static_assert` 会在 32 位编译失败；届时降级为「节流时间戳」（每 32 次刷新，`32 × 5ms = 160ms << 1000ms` 判据）。本机不需要，仅留档。
4. **`sleep_for` 精度（N-3）**：保持标准库 `sleep_for`，不为 25 ms 窗口引入 FASM/`rdtsc` 或 `CreateWaitableTimerExW`——判据是 `0 vs >0`，精度对结论无影响，而引入汇编会带来 CMake 依赖 + TSC 校准 + 跨平台分裂。（`D:\fasmw17335\fasm` 本机可用，能力具备，结论是**不值得**。）
5. **转 `change.md` 前需实测的项**（out.md P2-4）：
   - `gc.cpp:13` 是否已含 `<cstdlib>`（已确认有）、是否需新增 `<string>` / `<cctype>`
   - `runtime/CMakeLists.txt:32-33` 的 Debug 反填（已确认）
   - `.test/perf_suite.aura` / `.cpp` 存在（已确认）
   - **`aura_tests` 基线 2014**（已由 Lead 独立复跑确认）
6. **是否接受「dump 前 `lk.unlock()`」**（N-1）——这是对既有 abort 路径的改动，虽然只在 `abort()` 前一句，仍需 owner 确认。

---

## 附录：初稿实测数据（**Linux 工作副本口径，仅供趋势参考**）

同一份生成代码，只替换 `libaura_rt.a` 中的 `safepoint.cpp.o`，输出逐字节一致，hyperfine 25–30 次：

| 变体 | 均值 | 相对原版 | 说明 |
|---|---:|---:|---|
| 原版（每次 `steady_clock::now()`） | 133.3 ms | 1.00× | 当前实现 |
| 直接删掉热路径心跳 | 57.2 ms | 2.33× | 收益上界，会丢诊断 |
| 计数节流 1/256 | 60.0 ms | 2.22× | 最小改动，但 cycling 会误判（1.28 s > 1 s 判据） |
| 全局 10 ms 节拍 + relaxed 读 | 62.1 ms | 2.15× | 语义最严格 |
| 每次调用读 `CLOCK_MONOTONIC_COARSE` | 75.6 ms | 1.81× | 热路径仍有 ~18 ms 成本 |
| **方案 C（纯计数，预期）** | **≤60 ms** | ≥2.2× | 仅一次单写者自增 |

分项（方案 C 近似验证版本）：`B1 numeric` 54.84 → 8.29 ms（6.6×）、`B7 match` 8.70 → 1.71 ms（5.1×）、`B9 optional` 5.82 → 0.93 ms（6.2×），合计 123.3 → 52.6 ms（2.34×）。

> ⚠️ 以上全部为 **Linux / hyperfine** 结果，**不得**作为本机验收依据。

# change.md 死锁风险专项审查报告（`AURA_GC_DIAG` 双模式 safepoint）

> 审查对象：`change.md`（方案 C 实施稿，§0–§8）。
> 审查重点：**是否存在死锁风险**（自死锁 / 跨线程锁序 / 诊断路径持锁 sleep）。
> 裁决（死锁维度）：**通过（Approve）——无新增死锁**。设计已正确吸收 plan 的 T-1 修正，并用「调用点 unlock」进一步消除了诊断自遮挡与 `all_stopped_m_ → threadRootLists_m_` 嵌套。仅 3 项 P2 需在实施时确认。

---

## 1. 结论先行

| 检查项 | 结论 |
| :-- | :-: |
| T-1（`dumpThreadStates` 内 `lock_guard` 函数作用域 → `collect` 再锁 ⇒ 自死锁） | ✅ **已修**：full 分支整体入 `if (diagFullHeartbeat_) { ... return; }`，`lock_guard` 随块退出（§4.6 :732-760） |
| sample 分支「持 `threadRootLists_m_` sleep」 | ✅ **不存在**：`collectDiagSnapshot` 短临界区返回即释放（:615），sleep 在锁外（:764），第二次 collect 再短锁（:765） |
| 调用点持 `all_stopped_m_` 做 25ms 采样（诊断自遮挡） | ✅ **已修**：两处 abort 前先 `lk.unlock()`（§4.4 :517 / §4.5 :543），且 `lk` 是 `unique_lock`，unlock 后析构不再二次解锁 |
| `all_stopped_m_ → threadRootLists_m_` 嵌套 | ✅ **dump 路径已消除**（unlock 后 dump 不持 `all_stopped_m_`）；其余路径（`waitForRootThreadsStopped` :721 短锁 → :726 `all_stopped_m_`）本就无嵌套 |
| `threads_m_ → threadRootLists_m_` 嵌套 | ✅ 不嵌套：`threads_m_` 块（:708-711）先释放，full 分支才取 `threadRootLists_m_`（:734） |
| 反向锁 `threadHandlesM_ → threadRootLists_m_` | ⚠️ 既有代码（`broadcastInterrupt` 等）需 grep 确认；change 的 dump **不持** `threadHandlesM_`，**不新增环**（P2-1） |
| 诊断路径分配（vector/unordered_map）OOM 抛异常 | ⚠️ P2-2：不是死锁，但会让 abort 分支异常逃逸；建议 dump 外层 `try/catch` 后仍 abort |

---

## 2. 锁清单与获取顺序（变更后）

| 路径 | 锁序列 |
| :-- | :-- |
| `safepoint()` 热路径 | **无锁**（`diag_ticks` atomic relaxed） |
| 停靠（Finalize / else 等待循环） | `all_stopped_m_`（cv 等待）；**不取 `threadRootLists_m_`** |
| `waitForRootThreadsStopped` | `threadRootLists_m_`（短，快照 target，:720-723 释放）→ `all_stopped_m_`（:726）；**无嵌套** |
| 两处 abort 调用点 | `all_stopped_m_`（unique_lock）→ **`lk.unlock()`** → `dumpThreadStates` → `abort()` |
| `dumpThreadStates` | `threads_m_`（短，:708-711 释放）→ full：`threadRootLists_m_`（块内，return 释放）/ sample：collect（短）→ sleep（无锁）→ collect（短）→ `printSampledDiff`（**无锁**） |
| `collectDiagSnapshot` | `threadRootLists_m_`（短，返回即释放） |
| `ensureThreadRootList` | `diagSeqCounter_`（atomic，无锁）→ `threadRootLists_m_`（:412-414 短）→ `threadHandlesM_`（:87-97 短） |
| `releaseThreadRootList` | `threadRootLists_m_`（:108-110 短）→ `threadHandlesM_`（:117-125 短）→ `delete`（锁外） |
| `registerThread` | `threads_m_`（短）→ `ensureTlab()` / `ensureThreadRootList()`（其上序）；**无嵌套** |
| `unregisterThread` | `releaseThreadRootList()`（上序）→ `threads_m_`（短）；**无嵌套** |

**嵌套边只有一条**：`threadRootLists_m_ → threadHandlesM_`（ensure/release，方向一致）。`all_stopped_m_`、`threads_m_` 均不嵌套任何其他锁（dump 路径已 unlock）。**锁序图无环**。

---

## 3. 死锁场景推演

### 3.1 场景 A：STW 超时 → abort 路径（自死锁检查）

```
initiator 持 all_stopped_m_（unique_lock）
  → 超时（stalls ≥ 200/400）
  → lk.unlock()                     // 释放
  → dumpThreadStates()
      → threads_m_（短）→ 释放
      → full: threadRootLists_m_（块内）→ 打印 → return（锁释放）
      → sample: collect（短锁释放）→ sleep 25ms（无锁）→ collect（短）→ print（无锁）
  → abort()
```

- **无「持 `threadRootLists_m_` 再取 `threadRootLists_m_`」的路径**（collect 只在 sample 分支；full 分支已 return）。
- **无「持 `all_stopped_m_` 取 `threadRootLists_m_」**（unlock 在前面）。
- `unique_lock` 在 unlock 后 `owns_lock()==false`，析构不会二次解锁 ✓。
- ⇒ **自死锁已消除**。

### 3.2 场景 B：sample 采样期间其他线程的行为

- 停靠线程（Finalize/else）只取 `all_stopped_m_` + cv；dump 此时**不持** `all_stopped_m_` ⇒ 它们可正常停靠/唤醒（这正是 unlock 的目的，避免「被诊断的 cycling 线程被挡在锁上 ⇒ delta=0 ⇒ 误标 stuck」）。
- 注册/注销线程取 `threadRootLists_m_`（短）——dump 的 collect 只短持 ⇒ 短暂等待，无环。
- **结论**：sleep 25ms 期间 dump 不持任何锁，其他线程最多在 `threadRootLists_m_` 上短暂排队 ⇒ **无死锁**。

### 3.3 场景 C：full 模式（`AURA_GC_DIAG=1`）

- dump 的 full 分支持 `threadRootLists_m_` 打印（含遍历 `rl->head`）——**与属主线程无锁改链竞争是既有 bug-47 风险**（仅 abort 前一刻，change 保留）；
- 打印期间其他线程取 `threadRootLists_m_`（注册/注销）会短暂等待；停靠路径不取该锁 ⇒ **无环**；
- `lock_guard` 随块 `return` 释放 ✓。

### 3.4 场景 D：`waitForRootThreadsStopped` 的二次确认（既有路径）

- `:720-723` 的 `threadRootLists_m_` 块先释放，`:726` 才拿 `all_stopped_m_`；`:750` 之后的二次确认在 `unique_lock` 作用域外取 `threadRootLists_m_` ⇒ **无嵌套** ✓。
- dump 的 unlock 不改变该路径 ✓。

### 3.5 场景 E：`diag_seq` 的分配与发布顺序

- `diag_seq = diagSeqCounter_.fetch_add(...)`（无锁 atomic）在 `tl_roots_ = list` 之前、`push_back` 之前；
- collect 持 `threadRootLists_m_` 读取 ⇒ 通过 mutex 与 push_back 建立 happens-before，`diag_tid`/`diag_seq` 不会读到半成品 ✓（UAF/撕裂维度安全）。

### 3.6 场景 F：collect 的 list 生命周期

- `releaseThreadRootList` 在 `threadRootLists_m_` 内 erase，**锁外 delete**；collect 持同一锁遍历 vector，**看不到已 erase 的指针** ✓；
- collect 只拷贝标量（`DiagSnap{tid,seq,parked,ticks}`），**不持任何 list 指针** ⇒ 采样与判定之间线程退出也无 UAF ✓；
- **不遍历 `rl->head`**（§4.6 注释明确）⇒ 规避了属主线程无锁增删链的 UAF ✓（plan P1-3 的修法）。

---

## 4. 残留 P2（不构成死锁，但建议实施时确认）

1. **`threadHandlesM_` 与 `threadRootLists_m_` 的反向路径**：change 新增的 dump/collect 不持 `threadHandlesM_`，不新增环；但既有代码（`broadcastInterrupt`/`notifyIdleWakeups` 等）若存在「持 `threadHandlesM_` 再取 `threadRootLists_m_`」的路径，会与 ensure/release 的 `threadRootLists_m_ → threadHandlesM_` 形成既有反向。**实施前 grep `threadHandlesM_` 的所有持锁区间**，确认无嵌套即可（若有，属既有缺陷，另登记）。
2. **诊断路径的 OOM 异常**：`collectDiagSnapshot`（vector）与 `printSampledDiff`（unordered_map）会分配；在 abort 分支里若抛 `bad_alloc`，异常会从 `dumpThreadStates` 逃逸（`unique_lock` 已 unlock，不会二次解锁），但进程不再 abort、GC 状态机停在超时点。建议 `dumpThreadStates` 外层 `try { ... } catch (...) { }` 后仍执行 `abort()`（诊断失败不影响终止语义）。
3. **同 TID 多 list 的 map 覆盖**：`printSampledDiff` 用 `unordered_map<tid, const DiagSnap*>`，若采样瞬间同一 TID 同时存在新旧两个 list（旧未 erase、新已 push_back），后者覆盖前者 ⇒ 少打印一行（诊断精度，非死锁/UAF）。可在注释中注明。

---

## 5. 已确认正确（死锁相关）

1. **T-1 修复结构正确**：full 分支「整块 + return」，`lock_guard` 作用域限定；sample 分支在该块之外。
2. **调用点 unlock 的语义正确**：`lk` 均为 `std::unique_lock`（:202/:726），`unlock()` 合法，析构不会二次解锁；unlock 后只做诊断与 abort，不依赖 `all_stopped_m_` 保护的任何状态（`stopped_threads_`/`phase_` 均 atomic，仅用于打印）。
3. **collect 短临界区 + sleep 在锁外**：不存在「持锁睡眠」。
4. **`printSampledDiff` 全程无锁**（纯值处理）。
5. **`diag_tid`/`diag_seq` 在发布前写入**（push_back 之前）⇒ 锁内读的 happens-before 成立。
6. **热路径无锁**：`diag_ticks` 单写者 relaxed load/store；`diagFullHeartbeat_` 构造期写、之后只读。
7. **`releaseThreadRootList` 的 erase 持锁 / delete 锁外**：collect 不会遍历已删 list。
8. **`selfTid` 与 `diag_tid` 同为 `uint64_t`、`%llu` 格式**（§4.6 :716-728/:753-755）——上轮 P1-1 已修。
9. **`diag_seq` 的 Restarted 判定**（`classifyDiag` 第 4 条）——上轮 P1-2 已修。
10. **sample 分支不统计 handles、不碰 head**——上轮 P1-3 已修（避免热路径原子计数，也避免 UAF）。
11. **`classifyDiag` 纯函数 + 6 条单测**（Stuck/Cycling/Parked/SelfTid/Restarted/ExitedNew）⇒ 判定逻辑可独立验证。
12. **§8 实施顺序**把「唯一可能引入自死锁」的第 7 步单独列出并强制跑 §6.3 harness——验证策略正确。

---

## 6. 最终裁决（死锁维度）

- [x] 通过（Approve）——**无新增死锁风险**
- [ ] 需修改（死锁维度）
- [ ] 驳回

**实施时必须执行的两条检查**（已写入 §8）：

1. 第 7 步（dump 重构）落地后立即跑 §6.3 harness 两种模式（预期 abort，检查 `mode=` 行与 `SUSPECT(stuck)`）——这是唯一能实测自死锁的用例；
2. 实施前用 `rg -n 'threadHandlesM_' runtime/gc` 确认既有锁区间不存在 `threadHandlesM_ → threadRootLists_m_` 的嵌套（P2-1）。

其余 P2（OOM 异常、同 TID map 覆盖）不阻断实施。

---

# 附：非死锁问题审查（第二轮补充）

## A. 事实核对（行号 / 环境）

| 项 | 实测 | 结论 |
| :-- | :-- | :-: |
| `gc.h:452` `dumpThreadStates` 声明 | 实测 `:452` ✓ | ✅ |
| `gc.h:40` `<unordered_map>` | 实测 `:40`（change §4.6 注写 `:42`，偏 2） | ⚠️ 行号小偏 |
| `ThreadRootList` `gc.h:260-274` | 实测 `:260-274` ✓ | ✅ |
| `class GcHeap {` 位置 | 实测 **`:202`**（`:201` 是 `// =====` 注释行）；change §1.1 写「`:201` 空行处」 | ⚠️ 插入点语义正确、行号需修正 |
| `gc.cpp` 标准头 include 区 | 实测 `:12-16`（change §2.1 写 `:10-15`，偏 2）；`:9-11` 的三个本地 include 不在替换范围 | ⚠️ 行号小偏，替换范围安全 |
| `parseGcLogEnv` 结束 / 构造 | 实测 `:128` 结束、`:130-131` 构造函数 ✓ | ✅ |
| `safepoint.cpp:212 / :738` / `:293` | 实测一致 ✓ | ✅ |
| 备份文件 / 探针 | `scripts/_tmp/change_md_f15_s5s9_backup.md` 存在 ✓；`.test/perf_suite.exe` 存在 ✓；`test/rt/test_gc_diag_classify.cpp` 尚未创建（预期新增） | ✅ |
| 基线 `2014 / 2020` | change §0 自述 **S5–S8 已落地**（a01b9e9/7ff3de0/fbfc97f），2014 需实施前实测确认 | ⚠️ 验收数字待实测 |

## B. 代码正确性（非死锁）

1. ⚠️ **`§0.1` 的「本机 -O2 微基准实测 24 倍」**：plan 明确「性能由主人执行、AI 不跑」，change 却写成「本机实测」——请注明来源（谁测的、命令）或改为「待实测」，避免虚假事实。
2. ✅ `classifyDiag` 判定顺序（Exited/New → Restarted → Parked → self → Stuck/Cycling）与 6 条单测一一对应；`DiagTag : uint8_t` + `static_cast<int>` 比较合法。
3. ✅ `DiagSnap` 聚合初始化顺序（tid/seq/parked/ticks）与字段顺序一致；`collectDiagSnapshot` 只拷贝标量、不碰 head。
4. ⚠️ **`printSampledDiff` 的 `ma[s.tid] = &s`**：同一采样内「同 TID 多 list」（旧未 erase、新已 push）时后者覆盖前者 ⇒ 少打印一行、`tids` 也可能重复 push（b 内的重复 tid）——诊断精度问题，建议在注释注明或对 `tids` 去重。
5. ✅ `printSampledDiff` 的 `cur = pb ? pb : pa` 非空（tids 来自非空一侧）；`delta` 仅同 seq 计算；`stopped_threads_` 只用于打印。
6. ✅ `parseDiagEnv` 的 `std::tolower`（`<cctype>` 已加）、`std::string`/`getenv`（已含）可用；大小写归一解决了 plan 的 `off` 大小写问题。
7. ⚠️ **`§4.1` 热路径每次读 `diagFullHeartbeat_`（成员 bool）**：无竞争（构造期写），但可局部化为 `static const bool` 减少一次成员访存（微优化，非必须）。
8. ✅ `static_assert(is_always_lock_free)` 在类内合法；`diag_seq` 在 `tl_roots_` 发布前就绪；`diag_tid`/`diag_seq` 在 `push_back` 前写入 ⇒ 锁内读无竞争。

## C. 测试 / 验证方案

1. ⚠️ **`§7` 回滚命令**：`git checkout -- test/rt/test_gc_diag_classify.cpp` 对**新增未跟踪文件无效**；应改为 `Remove-Item test/rt/test_gc_diag_classify.cpp`（或 `git clean` 指定路径）。
2. ⚠️ **`§8` 第 6 步（两处 unlock）与第 7 步（dump 重构）拆分**：第 6 步时 dump 仍是旧实现（无 sample 分支），unlock 的「避免 25ms 自遮挡」理由尚不存在——中间态可编译、无自死锁，但语义半新半旧；建议合并两步或注明中间态可接受。
3. ⚠️ **`§6.3` harness**：
   - 只创建 stuck 线程（无 cycling 线程）——端到端不覆盖 cycling（由 `classifyDiag` 单测覆盖，可接受，建议注明）；
   - `std::thread` 未 join/detach——abort 前不析构 ✓；但若诊断路径 OOM 异常导致未 abort，main 返回时 joinable thread 析构会 `terminate`（与死锁报告 P2-2 联动）。
4. ✅ `§6.4` 的 diff/used 脚本存在且 `-Group` 支持；S5–S8 已落地，`--root-groups` 可用；`.test/perf_suite.exe` 存在（§6.5 可跑）。
5. ⚠️ **`§6.2` 的 2014→2020**：需先实测当前基线（见 A 表）；若 S5–S8 后基线已非 2014，期望数字要同步。

## D. 文档一致性

1. ⚠️ `plan §1 判据 2` 要求 full 模式「逐字段一致」，change §4.6 注释写「除 mode 行外」——change 更准确，建议同步回 plan（或验收时明确豁免 mode 行）。
2. ✅ change 的结构（§0–§8、完整代码、回滚、实施顺序）满足 `change.md` 硬要求；无 placeholder。
3. ✅ 备份声明（原 change 备份到 `scripts/_tmp`）与文件存在性一致。

## E. 裁决（非死锁维度）

**通过（Approve），附 8 项 P2**，均不阻断实施：

1. 基线 2014 需实测确认（§6.2/§8 第 4 步）；
2. `§7` 回滚命令对新增文件无效，改 `Remove-Item`；
3. `§8` 第 6/7 步拆分建议合并或注明中间态；
4. harness 的 `std::thread` 生命周期（OOM 未 abort 时 terminate）与 cycling 未端到端覆盖需注明；
5. `printSampledDiff` 同 TID 多 list 的覆盖/重复 tids 需注释；
6. `class GcHeap`（:202）、`<unordered_map>`（:40）、gc.cpp include（:12-16）三处行号小偏需修正；
7. `§0.1` 的「本机实测 24 倍」需注明来源或改「待实测」；
8. 热路径 `diagFullHeartbeat_` 可局部化（微优化，可选）。

---
type: bug_report
module: Runtime（GC safepoint × 线程 `sync` join 交互）
sub_module: `spawn` 线程内高频 `gc_force_major` + 主线程 `sync join` ⇒ 进程挂起（>300s 无输出、无崩溃、无诊断）
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-05
discovered_by: feature-21 P8 收尾 bugfix B5 批（bug-105 的并发压测探针顺带观察到）；主 Agent 决定登记待观察
related_issues:
  - "[[bug-105-write-file-content-gcstring-dangling-in-iife-handle]]"
  - "[[bug-86-sync-thread-gc-force-stw-deadlock]]"
  - "[[bug-47-gc-stw-root-stop-timeout]]"
tags:
  - gc
  - safepoint
  - stw
  - sync
  - thread
  - hang
  - unlocalized
---

# [ ] bug-131 —— `spawn` 线程高频 `gc_force` 与 `sync join` 交互导致挂起（**未定位，待最小化**）

> **状态**：2026-12-05 登记，**仅观察现象，未定位根因、未构造最小复现**。按主人指示「等之后观察」保留在 `pending_fix`，待有空时最小化后追。

## 1. 现象（B5 批顺带观察）

并发压测探针 `.tmpout/b5/wf_gc_mt.aura`（**探针未入库，`.tmpout/` 被 gitignore；此笔记登记现象，最小化时需重建**）：
- 形态：`spawn` 一个线程循环 `gc_force()` + 动态分配；另一线程循环 `write_file`；主线程 `sync join`。
- 实测：**>300 s 无任何输出、无崩溃、无诊断**（进程挂起在等待），超时被杀。

## 2. 嫌疑方向（未证实）

`gc_force_major` 需要 **STW / safepoint**（等待所有线程到达安全点）；若某个线程正在 `sync join` 的等待路径里、且该等待不进入 safepoint，则 GC 无限等待 ⇒ 整体挂起。

相关既有缺陷（均已 fixed，可作为对照）：
- [[bug-86-sync-thread-gc-force-stw-deadlock]]（sync thread + gc_force STW 死锁）
- [[bug-47-gc-stw-root-stop-timeout]]（STW root stop 超时）
- [[bug-76-sync-thread-async-coro-frame-detach-leak]]（sync-thread 协程帧 detach）

## 3. 最小化建议（下一步）

按顺序最小化，直到能稳定复现/或确认不可复现：
1. **只留** `spawn { loop gc_force_major(n 次) }` + `sync { }`（去掉 `write_file` / 动态分配）；
2. 把 `spawn` 内循环换成**单次** `gc_force`，看是否仍挂；
3. 去掉 `sync join`（让主线程直接返回），看是否仍挂（区分「GC 等待」与「join 等待」）；
4. 用 `gc_log` / safepoint 日志确认是否有线程长期未到 safepoint（`runtime/gc/safepoint.cpp` 的等待日志）。

## 4. 判据与影响

- 若最小化后能复现 ⇒ 按「STW × join 交互」修（可能在 `sync join` 的等待循环里加 safepoint 检查，或在 GC 的 STW 超时路径加诊断）。
- 若最小化后**不可复现**（说明只是 `write_file` + 高频 GC 的组合耗时）⇒ 记为「性能/超时」并关闭，附实测。
- **影响面**：仅「多线程 + 高频强制 GC + sync join」这类压力测试形态；正常程序（GC 由分配触发、非手动 `gc_force` 循环）一般不会命中。

## 5. 备注

- 本笔记**没有**最小复现件入库要求（`example/used/leakcheck/_repro/` 可在最小化后补）。
- 修复时请先回填本节的「最小化结论」，再动手。

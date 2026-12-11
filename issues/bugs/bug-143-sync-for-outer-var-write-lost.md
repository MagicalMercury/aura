---
type: bug_report
module: src/CodeGen（sync for 的闭包捕获与写回）
sub_module: `sync for` 体内修改外层变量不生效
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-10
discovered_by: .test/perf_suite 的 bench_syncfor 输出异常（acc=0）
related_issues: []
tags:
  - codegen
  - sync
  - closure
  - capture
  - semantics
---

# [ ] bug-143 —— `sync for` 体内修改外层变量不生效（结果为初始值）

> **一句话摘要**：`let acc = 0; sync for x in arr { acc = acc + x }` 执行后 `acc` 仍为 `0`，
> 两次 `sync for` 累加 1..8 的期望值 72 完全丢失。

## 1. 复现

```aura
fun bench_syncfor(io: Io) {
    let arr = [1, 2, 3, 4, 5, 6, 7, 8]
    let acc = 0
    sync for x in arr {
        acc = acc + x
    }
    sync for(max = 2) y in arr {
        acc = acc + y
    }
    io.println("[P12 syncfor] acc=" + str(acc))     // ← 实际输出 0；期望 72（或至少非 0）
}
```

实测输出：`[P12 syncfor] acc=0`（程序其余部分正常，`rc=0`）。

## 2. 可能原因（待定位，两种取向）

1. **按值捕获**：`sync for` 体被编译为任务/闭包，外层 `acc` 以**值**捕获 ⇒ 体内修改的是副本。
   - 若是设计如此，应在 Sema 拒绝（或明确文档），否则是**陷阱**。
2. **并发写回丢失**：多任务并发 `acc = acc + x` 是数据竞争，若最终写回被覆盖也可能得到 0
   （但两个循环都完全丢失、且结果恰好是初值 0，更像是捕获方式问题）。

需要看 `sync for` 的生成代码：外层变量是 `[&]` 引用捕获还是 `[=]` 值捕获，
以及是否有「写回外层」的收尾（如 `std::atomic` 或结果汇总）。

## 3. 影响

- 用户按串行直觉写 `sync for` 累加/计数会静默得到错误结果（**无诊断、无告警**）。
- `example/used/test_sync_for.aura` 只在体内 `println`，不修改外层变量 ⇒ 既有测试未覆盖此形态。

## 4. 建议

- 若「不支持修改外层变量」是设计：Sema 应对该写入报错或 warning。
- 若应当支持：生成代码需引用捕获 + 同步聚合（或要求用户用显式共享容器）。

## 5. 状态

`pending_fix`。复现件：`.test/perf_suite.aura` 的 `bench_syncfor`。

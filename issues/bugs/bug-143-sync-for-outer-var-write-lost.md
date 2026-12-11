---
type: bug_report
module: src/CodeGen（sync for 的闭包捕获与写回）
sub_module: `sync for` 体内修改外层变量不生效
status:
  - fixed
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

---

## 6. 修复记录（2026-12-11，提交 `d39dfe6`）

**修复方式（方案甲：止血为编译期诊断）**：新增 `SemAnalyzer::checkSyncForOuterValueWrite()`
（`src/Sema/Checker/StmtSync.cpp:753-838`），在 `checkBlock` 之后、`exitScope` 之前调用 ——
此时 body 局部已出作用域，`lookup()` 只可能命中外层变量，再叠 `innerDecls` 双保险。

诊断**只拦值类型外层写**，以下全部放行（实测确认，误伤比 bug 更糟）：
- 改 **record 字段** `box.v = ...` —— 指针按值传但指向同一堆对象，**写入真实生效**
- 改 GC 指针变量、只读外层 GC 变量
- 普通 `for` + 内层 `sync` 块
- 嵌套 `sync for` 改外层值 ⇒ **同样报错**（实测同样丢写）

诊断消息含三要素：外层+值类型（带实际类型名）／异步任务按值捕获故写入不回传／三条改法。

**同步改动**：`.test/perf_suite.aura` 的 `bench_syncfor` 原写法正是改外层值类型，
改为 record 字段累加 ⇒ 输出 `[P12 syncfor] acc=` 从 **0**（错）变为 **72**（正确）。

**验证**：`p143_syncfor` / `p143f_nested` 报 2 errors；`p143b2_record_only` 放行且 `box=10`；
`p143e_for_then_sync` 放行且 `acc=20`；`aura_tests` 2020 → **2023/2023/0**（新增 3 条
`SemaConcurrency.*`）；harness PASS=21；used 6/6。

**未做（方案乙，另立项）**：引用捕获 + 写回 + 并发同步。多任务并发写同一变量须先定义语义
（atomic / 每任务局部+归并 / 显式 reduce）；写回值若是指针需根化；写回时机须在 `wait_all` 之后。

**已知未覆盖（宁漏勿误）**：指针变量的重新绑定（`s = "x"`）同样会丢但本批放行；
`sync thread for` 未判定；嵌套赋值（`let x = (acc = 1)`）不扫。

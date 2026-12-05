---
type: bug_report
module: src/CodeGen（`genReturnStmt` 的 return 位函数值/Callable 包装缺失）
sub_module: 「返回函数值 / 返回 Callable」的 return 路径缺 erased 包装（3 例）：`return <具名函数>` 到 `fun(...)->...` 返回位、`return <具名函数>` 到 `Callable` 返回位、`let c: Callable = <返回具体签名函数值的调用>` 缺包装
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-04
discovered_by: feature-21 P8 s6-fix3 实施期实测（主 Agent 复核时确认探针存在）
related_issues:
  - "[[feature-21-compile-time-metadata-system]]"
  - bug-101
tags:
  - codegen
  - callable
  - return
  - bad-cpp
---

# [ ] bug-130 —— return 位的函数值 / Callable 包装缺失（3 形态）

## 1. 现象

以下三形态在 feature-21 P8 s6-fix3 实测中产坏 C++ 或包装缺失（探针保留在 `.tmpout/s6fix3/`：`p_multi_concrete.aura`、`p_t66_shape.aura`、`p_t66_shape2.aura`）：

1. `return <具名函数>` 到 `fun(...)->...` 返回位：缺函数值→闭包/可调用对象的包装；
2. `return <具名函数>` 到 `Callable` 返回位：缺 erased 包装；
3. `let c: Callable = <返回具体签名函数值的调用>`：缺 erased 包装。

（与「let/赋值位」已修好的路径不对称：`genErasedInitValue` 只覆盖初始化/赋值位，return 位未进同一入口。）

## 2. 背景

s6-fix2/s6-fix3 修了：
- `let c: Callable = single`（具体签名）→ 已包装；
- `c = single`（赋值位）→ 已包装；
- 多态函数值 → 编译期拒绝（方案 B）。

但 **return 位**没有走 `genErasedInitValue` 的同一判定链，因此上述 3 形态仍缺包装。这是既有缺口（不是本阶段引入——阶段 6 之前 `Callable` 的 return 路径同样没有包装），只是本次收口时被探针撞出来。

## 3. 影响

- `fun make_erased() -> Callable { return single }` 这类写法产坏 C++ 或静默不包装；
- 与 `let`/赋值位的语义不一致（同一「函数值 → Callable」在不同位置行为不同）。

## 4. 修复方向

1. `genReturnStmt` 的「返回类型是 `CallableSemType` / 函数类型」分支接入 `genErasedInitValue`（与 let 位同源）；
2. 多态函数值（含自由泛型）在 return 位同样走 Sema 拒绝（`rejectPolymorphicCallableInit` 的判据可复用——这是 worker 建议的入口 3）；
3. 补 3 条测试（对应三形态），断言产物含 `make_erased` / `CallableObj` 包装且 g++ 通过。

> 注：形态 1 需要先确认「Aura 是否允许把具名函数直接 return 成函数类型」——若语义上不允许，则应改为**清晰编译错**而非补包装。

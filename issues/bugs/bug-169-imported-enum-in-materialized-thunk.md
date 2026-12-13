---
type: bug_report
module: src/CodeGen（元数据物化 thunk 的签名）
sub_module: 导入枚举出现在**任意**函数签名里
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-O（Lead 复核确认）
related_issues:
  - bug-168（同一根因）
tags:
  - codegen
  - modules
  - enum
  - thunk
---

# [x] bug-169 —— 导入枚举 + 物化 thunk ⇒ `CallableObj<R, Color>` 裸名

> **一句话摘要**：每个顶层函数都会生成 `_aura_mat_<ns>_<seq>` 物化 thunk，其签名
> `aura_rt::CallableObj<R, A...>` 里的类型串走 `mapSemType`；而 `mapSemType` 的 enum 分支
> 对非别名 import 输出裸 `Color` ⇒ g++ `'Color' was not declared`。
> **影响面比看起来大**：只要函数签名里有导入枚举就编不过，哪怕从不当 callable 用。

## 1. 调研背景与发现

- **发现时间**：2026-12-13（外审 BUG-O）。
- **触发场景**：`scripts/_ct2_probe/ct_o_main.aura`（`fun name(c: Color) -> string`，
  函数从未被当作 callable 使用）。
- **影响范围**：任何签名（参数或返回）含导入枚举的顶层函数 / 方法 —— 因为 thunk 对
  **每个**顶层函数都发射。

## 2. 根因分析

### 2.1 关键链条

- `src/CodeGen/ExprClosureArgs.cpp` `genCallableObjValueWrap`（`:349`）：
  `retCpp = mapSemType(*sig.returnType)` / `paramCpp.push_back(mapSemType(*p))`，
  再拼 `"aura_rt::CallableObj<" + retCpp + …`；
- 即**它早已走 `mapSemType`**——缺的不是「让它走 mapType」，而是 `mapSemType` 的
  enum 分支本身对非别名 import 输出裸名（详见 bug-168 的根因）；
- ⇒ 修 `mapSemType` 的 enum 分支即同时修好本 bug。

## 3. 影响范围

- **受影响**：thunk 签名 / `static_cast<Color>(…)` / 任何经 `mapSemType(EnumSemType)` 的位置。
- **不受影响**：本模块 enum、别名 import。

## 4. 实测复现矩阵

| 探针 | 修复前 | 修复后 | 状态 |
| :--- | :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_o_main.aura` | g++ `'Color' was not declared in this scope`（`CallableObj<aura_rt::GcString*, Color>`） | 编过，输出 `red` | ✅ |

## 5. 修复方案

**无独立改动** —— 由 bug-168 的单源修复（`enumCppShellName`）顺带覆盖。这是刻意选择：
若在 `genCallableObjValueWrap` 里另加一层「如果签名含导入枚举就补前缀」，就是**第二份判据**，
与 `mapSemType` 迟早漂移。

## 6. 回归验证清单

- [x] `ct_o_main` 输出 `red`
- [x] 产物 md5 **22/22**
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 不变

## 7. 遗留

- 简报曾提醒「修完顺手确认导入 record/接口在 171 之后不会在同一路径复发」。当前
  `genCallableObjValueWrap` 的 record 侧经 `mapSemType` 的 Record 分支（已走
  `recordCppName`，bug-155/167）、接口侧经 `mapSemType` 的 Interface 分支（本次
  bug-170 已补 `importedTypeCppName`）—— 三条路径都已单源。171 停下未动，
  其方法值物化路径见 bug-171 的「剩余工作」。

---
**当前状态**：2026-12-13 已修复并验证（随 bug-168）

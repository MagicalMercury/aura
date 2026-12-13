---
type: bug_report
module: src/CodeGen（record 字面量的类型名发射）
sub_module: 聚合字面量内联构造导入类型
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-I（Lead 复核确认）
related_issues:
  - bug-147
  - bug-155
  - bug-158
tags:
  - codegen
  - modules
  - record-literal
---

# [x] bug-167 —— 聚合字面量内联构造导入类型时发射裸名

> **一句话摘要**：`type Box = { p: Pt }` + `let b: Box = { p = { x = 3 } }`（`Pt` 来自 import）
> ⇒ 内层 record 字面量的 IIFE 发 `([&]() -> Pt* { … gc_alloc<Pt>(&Pt::_desc) … })`
> ⇒ g++ `'Pt' does not name a type`。同一文件里**局部变量声明**那条路径却是对的。

## 1. 调研背景与发现

- **发现时间**：2026-12-13（外审 BUG-I）。
- **触发场景**：`scripts/_ct2_probe/ct_i_main.aura`。
- **影响范围**：所有「聚合字面量里内联构造导入 record」的形态：record 字段值 / 列表元素
  （探针同时覆盖了这两种）/ 泛型容器元素 / 接口视图列表。

## 2. 根因分析

### 2.1 关键链条

- `src/CodeGen/ExprGen.cpp` `genRecordExpr` 的 `getCanonical()` 返回 Sema 侧
  `RecordSemType::canonicalName`（**裸名** `Pt`）；
- 随后 `[&]() -> " << recType << "* {"` 与 `gc_alloc<" << recType << ">(&" << recType << "::_desc)`
  **直接使用**该裸名，未过任何「导入 → 完整 C++ 名」的加工；
- 对照（同一文件里是对的）：`genLetStmt` 的局部变量声明走 `recordCppName`（bug-155/158 修过）
  ⇒ `aura_mod_ct_lib::Pt* p_raw = gc_alloc<aura_mod_ct_lib::Pt>(…)`。

## 3. 影响范围

- **受影响**：`genRecordExpr` 是 record 字面量的**唯一**发射点，凡「字面量推断出的类型是导入
  record」即命中。
- **不受影响**：本模块 record（`recordCppName` 原样返回 ⇒ 产物逐字节不变）、别名 import
  （canonicalName 已含 `lib::`，`recordCppName` 因含 `::` 原样返回）。

## 4. 实测复现矩阵

| 探针 | 修复前 | 修复后 | 状态 |
| :--- | :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_i_main.aura` | g++ `'Pt' does not name a type`（`([&]() -> Pt* {`） | 编过，输出 `3 1` | ✅ |

## 5. 修复方案

`src/CodeGen/ExprGen.cpp` `genRecordExpr`：类型名统一过 `recordCppName`（**单源**）：

```cpp
if (std::string recType = recordCppName(getCanonical()); !recType.empty()) { … }
```

`recordCppName` 对「已含 `::`」与「本模块注册类型」原样返回 ⇒ 既有产物零漂移；对非别名
import 的裸名经 `importedRecordNs` 查导出表补 `aura_mod_x::`。

## 6. 回归验证清单

- [x] `ct_i_main` 输出 `3 1`（record 字段值 + 列表元素两形态）
- [x] 产物 md5 **22/22**
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 不变

---
**当前状态**：2026-12-13 已修复并验证

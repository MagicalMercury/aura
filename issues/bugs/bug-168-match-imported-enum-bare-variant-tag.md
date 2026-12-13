---
type: bug_report
module: src/CodeGen（enum 的 C++ 壳名发射）
sub_module: `match` 导入枚举的变体标签
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-J（Lead 复核确认）
related_issues:
  - bug-169（同一根因）
  - bug-107
tags:
  - codegen
  - modules
  - enum
  - match
---

# [x] bug-168 —— `match` 导入枚举时变体标签用裸名

> **一句话摘要**：函数签名已正确是 `aura_mod_ct_lib::Color`，但 `match` 分支比较发
> `_match_val._tag == Color::_Tag::Red`（裸 `Color`）⇒ g++ `'Color' has not been declared`。

## 1. 调研背景与发现

- **发现时间**：2026-12-13（外审 BUG-J）。
- **触发场景**：`scripts/_ct2_probe/ct_j_main.aura`（`match c { Color.Red => … }`）。
- **影响范围**：所有跨模块 enum 的 `match` 变体比较；同一探针还暴露了 bug-169
  （物化 thunk 的 `CallableObj<…, Color>`）。

## 2. 根因分析

### 2.1 关键链条

两处**各自**用 `EnumSemType::declModule` 拼前缀：

- `src/CodeGen/StmtMatch.cpp`（原 `:49`）：`enumCppName = declModule.empty() ? shell : declModule + "::" + shell`
- `src/CodeGen/TypeMap.cpp`（原 `:755`，`mapSemType` 的 Enum 分支）：同款判据

而 `declModule` **只在别名 import 时被填**：`src/Sema/SemAnalyzer.cpp:92`（`qualifyRecordTypes`），
且该函数在 `alias.empty()` 时于 `:81` **整体提前返回** ⇒ 非别名 import（`import "ct_lib.aura"`）
的枚举在 Sema 侧仍是裸名 ⇒ 两处都退化成 `Color`。

F-1 的口径本身没错（限定名只落 `declModule`、不进 `canonicalName`），缺的是
「非别名 import 时怎么反查」——而 record 早就有这条通道（`importedRecordNs` → `recordCppName`）。

## 3. 影响范围

- **受影响**：`match` 的 tag 比较、`mapSemType(EnumSemType)`（⇒ 连带 169 的 thunk、
  `static_cast<Color>(…)` 等所有 SemType 侧产物）。
- **不受影响**：本模块声明 enum（`declModule` 空 → 仍裸名，产物逐字节不变）；别名 import
  （`declModule` 已填）。

## 4. 实测复现矩阵

| 探针 | 修复前 | 修复后 | 状态 |
| :--- | :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_j_main.aura` | g++ `'Color' has not been declared` | 编过，输出 `red` | ✅ |
| `scripts/_ct2_probe/ct_o_main.aura` | 同上（物化 thunk `CallableObj<…, Color>`） | 编过，输出 `red` | ✅（见 bug-169） |

## 5. 修复方案

新增 **enum 壳名单源**，`mapSemType` 与 `StmtMatch` 共用：

- `src/CodeGen/CodeGen.cpp` `importedEnumNs(name)` —— 与 `importedRecordNs` 逐条同构，
  只把导出条目的类型判据换成 `EnumSemType`；
- `src/CodeGen/CodeGen.cpp` `enumCppShellName(const EnumSemType&)`：
  ① `declModule` 非空（别名 import）⇒ `<declModule>::<shell>`；
  ② 否则查导出表（非别名 import）⇒ `aura_mod_x::<shell>`；
  ③ 都没有（本模块）⇒ `<shell>`；
- `TypeMap.cpp` 的 Enum 分支与 `StmtMatch.cpp` 的 `enumCppName` 都改调它。

⚠️ 命名带 `Shell` 是刻意的：`StmtMatch` 里有个局部变量就叫 `enumCppName`，同名成员函数
会被局部变量遮蔽（C++ 名字查找），这一版踩过。

## 6. 回归验证清单

- [x] `ct_j_main` 输出 `red`
- [x] 产物 md5 **22/22**
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 不变

---
**当前状态**：2026-12-13 已修复并验证

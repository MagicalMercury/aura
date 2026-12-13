---
type: bug_report
module: src/CodeGen（接口适配器生成）
sub_module: 本地 record impl **导入接口**
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-P（Lead 复核确认）
related_issues:
  - bug-147
  - bug-171（同族，未修）
tags:
  - codegen
  - modules
  - interface
  - adapter
---

# [x] bug-170 —— 本地 record impl 导入接口 ⇒ 适配器从未生成

> **一句话摘要**：`type Circ = { r: int }` + `fun (self Circ impl Shape) area()`（`Shape` 来自
> import）⇒ 调用点发射 `gcConstruct<CircShape>`，但 `allIfaces_` 只装本模块 AST 接口 +
> 内置接口 ⇒ `CircShape` 从未生成 ⇒ g++ `'CircShape' was not declared in this scope`。

## 1. 调研背景与发现

- **发现时间**：2026-12-13（外审 BUG-P）。
- **触发场景**：`scripts/_ct2_probe/ct_p_main.aura`（`let s: Shape = c; s.area()`）。
- **影响范围**：所有「本模块 record 实现导入接口」的视图转换点。

## 2. 根因分析

### 2.1 关键链条

1. `src/CodeGen/CodeGen.cpp` 装填 `allIfaces_` 只遍历 `program.decls` 的 `InterfaceDecl`
   （本模块 AST）+ `BuiltinRegistry::auraiInterfaces()`（内置接口）——**导入接口两处都不在**；
2. 适配器生成循环 `for (auto* i : allIfaces_)` 因此永不匹配 `interfaceImplementations_`
   里的导入接口名 ⇒ `genIfaceAdapter` 不调用；
3. 调用点（`genRecordToViewIIFE`）已能正确算视图类型 `aura_mod_ct_lib::Shape`，
   但适配器名仍是裸 `<Rec><Iface>` ⇒ 引用了未定义符号。

### 2.2 为什么不能简单「把导入接口塞进 allIfaces_」

`allIfaces_` 的元素类型是 `const InterfaceDecl*`（**AST**），而导入接口在本单元只有
`ModuleExports::types` 里的 `InterfaceSemType`（依赖模块的 AST 不在本单元生命周期内）。

## 3. 影响范围

- **受影响**：本模块 record × 导入接口的适配器（及其 `view()` 分派）。
- **不受影响**：本模块接口（`allIfaces_` 原路）、内置接口（`auraiInterfaces`）、导入 record 的
  impl（归属它自己的模块，见下）。

## 4. 实测复现矩阵

| 探针 | 修复前 | 修复后 | 状态 |
| :--- | :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_p_main.aura` | g++ `'CircShape' was not declared in this scope` | 编过，输出 `25` | ✅ |

## 5. 修复方案

### 5.1 新增「导入接口」版适配器入口

`src/CodeGen/CodeGen.h` + `DeclGen.cpp` 新增
`genIfaceAdapterFromSemType(h, recordName, const InterfaceSemType&, ifaceTypeParams)`：

- 产物模板与 AST 版 `genIfaceAdapter` **逐段同构**（adapter 持 `owner` + `static <m>Fn` + `view()` + `desc()`）；
- 差别只有两处来源：基类型 `mapSemType(interface)`、方法签名 `mapSemType(SemType)`；
- 泛型接口的形参名从 `ModuleExports::typeParams` 传入，实参串取
  `interfaceImplementations_[rec][iface]`，签名侧用 `\b<形参名>\b` 词边界正则代换；
- `hasDefault` / `hasCppImpl` 的方法照 AST 版同源跳过（不为视图贡献 Fn 字段）；
- 内置接口（Iterator/Stringer/Comparable）直接 return（AST 版已覆盖）。

### 5.2 生成循环补一圈

`src/CodeGen/CodeGen.cpp` 在 AST 版循环之后追加：遍历 `interfaceImplementations_`，
只处理 **`registeredTypes_` 命中的 record**（本模块声明），数据源 = `imports_` 的
`exports->types` 里的 `InterfaceSemType`；`ifaceAdapterCache_` 防重复（本地同名接口先占键）。

### 5.3 顺带修 `mapSemType` 的接口分支

`src/CodeGen/TypeMap.cpp` 的 Interface 分支此前只处理「别名 import」（名字带点）与内置接口，
非别名 import 输出裸 `Shape`（导致适配器的 `view()` 返回类型不合法）。补
`importedTypeCppName(baseName)`（该函数对接口是**值视图**、不补 `*`，与 `:197-204` 既有口径一致）。

## 6. 回归验证清单

- [x] `ct_p_main` 输出 `25`
- [x] 产物 md5 **22/22**
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 不变

## 7. 遗留

- 泛型**导入**接口的适配器：形参名/实参串两条来源已接通，但无专门探针实测（本批探针是非泛型）。
- `genIfaceAdapterFromSemType` 与 AST 版有约 60% 的文本模板重复（两套来源）。若要彻底单源，
  可把「方法描述」抽成中间结构供两者共用；本次未做，避免与 bug-171 的归属重构撞车。

---
**当前状态**：2026-12-13 已修复并验证

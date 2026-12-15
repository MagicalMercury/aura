---
type: bug_report
module: src/CodeGen（适配器命名与 where 约束解析）
sub_module: 别名限定接口名（`lib.Shape`）在 impl 场景下的两个边界：同名接口适配器撞名 + `where { T impl lib.Shape }` 未归一
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-15
discovered_by: 批 G bug-209 修复时顺带发现（s6fix3-worker）；Lead 裁定登记
related_issues:
  - bug-209（别名 import 的接口名用于 impl 声明 —— 本条是其遗留边界）
  - bug-148
  - bug-171
tags:
  - codegen
  - interface
  - alias
  - cross-module
  - pending
---

# [ ] bug-215 —— 别名限定接口名的两个边界：同名接口适配器 C++ 名撞车 + `where { T impl lib.Shape }` 未归一

> **一句话摘要**：bug-209 让 `impl lib.Shape` 可解析并工作，但留下两个边界未处理（本批只登记，不动代码）：
> ① 同一本地 record 同时 impl 两个**裸名相同、模块不同**的导入接口（`a.Shape` 与 `b.Shape`）
> ⇒ 适配器 C++ 名都按裸接口名拼成 `<Rec>Shape` ⇒ 撞名/生成不全。
> ② `where { T impl lib.Shape }` 泛型约束路径里的 `ifaceMethodHasAdapterImpl` 与
> `<I>AdapterRef` trait 名没有做限定名归一（以 `lib.Shape` 查导出表必 miss / trait 名含 `.` 非法）。

## 1. 现象 / 根因

### 1.1 同名接口适配器撞名（bug-209 遗留边界 ①）

- `ifaceAdapterCppName`（`src/CodeGen/CodeGen.cpp:315-331`）的适配器名 = `safeName(recordKey) + ifaceBare`
  （bug-209 已把 `lib.Shape` 剥成裸 `Shape`，与 `genRecordToViewIIFE` 从视图 C++ 类型剥到最后一段的口径一致）。
- `interfaceImplementations_` 若同一本地 record 同时有 `a.Shape` 与 `b.Shape`（implInterface 原文分别
  `a.Shape` / `b.Shape`）：`genIfaceAdapterFromSemType` 会分别生成 `RecShape` 两次同名结构（或
  `ifaceAdapterCache_` 用裸名键去重后只生成一份）⇒ 视图类型 `a::Shape` / `b::Shape` 的适配器仅有一份、
  另一接口的 view()/方法分派错位。
- 既有设计按「接口裸名」拼名（非别名 import 的 `aura_mod_a::Shape` 与 `aura_mod_b::Shape` 同样会撞），
  本条不是 bug-209 引入的新命名缺陷，但 bug-209 的 `a.Shape`/`b.Shape` 形态使其可被用户显式触发。

### 1.2 `where { T impl lib.Shape }` 未归一（bug-209 遗留边界 ②）

- `ifaceMethodHasAdapterImpl`（`src/CodeGen/DeclGen.cpp:642-672`）：
  - ① `allIfaces_` 用 `i->name != ifaceName`（本地/内置接口裸名）；
  - ② 导入接口路径用 `imp.exports->types.find(ifaceName)`——若 `ifaceName` 是 `lib.Shape`，导出表键是裸 `Shape` ⇒ miss。
- `<I>AdapterRef` trait 名（`emitIfaceAdapterRefTrait`，`src/CodeGen/DeclGen.cpp:609+`）直接 `ifaceName + "AdapterRef"` ⇒
  含 `.` 的 `lib.ShapeAdapterRef` 是非法 C++ 标识符。
- `emitIfaceAdapterRefTrait(h, iface.name, ...)` 在 bug-209 的导入接口适配器循环里传入的是
  克隆限定名 `lib.Shape`；`adapterRefNeededIfaces_` 只在 `where` 有 `Impl` 界时才含该名 ⇒
  当前探针（e1y_alias 无 where）未触发；一旦用户写 `where { T impl lib.Shape }` 就暴露。
- Sema 侧 `implHas`（`src/Sema/Checker/MetaMountChecker.cpp:149-184`）按 `r.iface != iface` 精确比较：
  本地 record 显式 `impl lib.Shape` 时 `r.iface == "lib.Shape"`，若 where 界的 `iface` 也是 `lib.Shape`
  则匹配；但导入 record 的 impl 记录存裸名 `Shape`，`where { T impl a.Shape }` 会 miss（同类面，待调研）。

## 2. 影响范围

- ① 用户显式给同一 record impl 多个模块的同名接口（别名形态或非别名形态）时适配器撞名。
- ② 只有 `where` 约束里写限定接口名（`T impl lib.Shape`）才触发；普通 `impl lib.Shape`（e1y_alias）不触发。

## 3. 修法方向（待调研 / 待裁，本批不动代码）

- ① 适配器名后缀带接口模块段（如 `Rec` + `Shape` → `aShape`/`bShape` 或 `Rec_a_Shape`），
  并同步 `genRecordToViewIIFE` 的 `ifaceBaseName` 推导与所有拼名点（含 `ExprCall` 的 str/接口实参、
  `ExprClosureArgs`、`ifaceAdapterCppName` 调用方）；代价：既有产物中**所有**适配器名都会变（或只对
  别名/跨模块形态变，需按「零漂移」红线评估）。
- ② 在 `ifaceMethodHasAdapterImpl` 与 `emitIfaceAdapterRefTrait` 消费前对限定名做统一归一
  （复用 bug-209 的「拆 module + bare」口径），trait 名用裸名；同时核对 Sema `implHas` 的模块段匹配。
  代价：中等，需补 `where { T impl lib.Shape }` 探针与 `where` 泛型测试。

## 4. 回归验证清单（待修时补）

- [ ] 同一 record impl `a.Shape` 与 `b.Shape`：两个适配器都生成且各自 `view()` 返回正确类型、直调分派正确、链接通过
- [ ] `where { T impl lib.Shape }` 泛型函数体调用 `x.area()` 走 `<Shape>AdapterRef` 且 trait 名为合法 C++ 标识符
- [ ] bug-209 的 `e1y_alias`（`len1=1/len2=2/sum=13`）与所有既有跨模块/接口测试不回归
- [ ] where 泛型既有测试（`SemaWhere*` / `CodeGen` 含 AdapterRef 的用例）全绿
- [ ] `aura_tests` 全量 + `used`（Lead 跑）

## 5. 附加资源

- bug-209 笔记：`issues/bugs/bug-209-alias-impl-interface-name-parse.md` §8.6
- 相关代码：`src/CodeGen/CodeGen.cpp`（`ifaceAdapterCppName`、导入接口适配器循环）、
  `src/CodeGen/DeclGen.cpp`（`genIfaceAdapter*`、`ifaceMethodHasAdapterImpl`、`emitIfaceAdapterRefTrait`）、
  `src/CodeGen/UnionBoxing.cpp`（`genRecordToViewIIFE`）、`src/Sema/Checker/MetaMountChecker.cpp`（`implHas`）
- 探针对照：`scripts/_tmp/b25/e1y_alias.aura`（bug-209 正例，无 where）

---
**当前状态**：`2026-12-15` 登记（pending_fix，批 G 收尾遗留；Lead 裁定：晚上收口后如还有时间再处理或另行排批）

---
type: bug_report
module: src/CodeGen（适配器命名与 where 约束解析）
sub_module: 别名限定接口名（`lib.Shape`）在 impl 场景下的两个边界：同名接口适配器撞名 + `where { T impl lib.Shape }` 未归一
status:
  - fixed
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

# [x] bug-215 —— 别名限定接口名的两个边界：同名接口适配器 C++ 名撞车 + `where { T impl lib.Shape }` 未归一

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
**当前状态**：`2026-12-20` 已修（`fixed`）：**②** 随 feature-24 批 3.5 `432f588` 修复；**①** 于 `2a03482` 修复（见 §9）；均由 Lead 独立复跑验证。

## 8. 复验记录（2026-12-20，HEAD `12c1351`；`f24-b6-scout` 执行、Lead 独立重跑）

- **② `where { T impl lib.Shape }` —— ✅ 已修复**（feature-24 批 3.5 `432f588`：Parser 接受限定接口名 + `adapterRefIfaceBare` 归一到裸接口名，`emitIfaceAdapterRefTrait`/`ifaceMethodHasAdapterImpl`/`adapterRefNeededIfaces_` 同口径）：
  - 别名探针 `scripts/_tmp/b11_postg/bug215_where_alias/`（`fun (self LSq impl lib.Shape) area()`、`where { T impl lib.Shape }`）：gen/build/run=0，输出 **`u=7,d=7`**；header 含 `ShapeAdapterRef`（主模板 + `LSq*` 特化）、`ShapeAdapterRef<T>::areaImpl(_a0_0)`；`lib.ShapeAdapterRef` 命中 0（合法 C++ 标识符）。
  - 非别名对照 `bug215_where_plain/`：同样 gen/build/run=0、`u=7,d=7`。
  - Lead 独立复跑：`scripts/_tmp/postg_lead/where_alias/` → `u=7,d=7` rc=0。
- **① 同名不同模块接口适配器撞名 —— ❌ 未修复（可复现）**：
  - 探针 `scripts/_tmp/b11_postg/bug215_a/{a.aura,b.aura,main.aura}`（本地 `Box` 同时 `impl a.Shape` 与 `impl b.Shape`）：gen=0；build=1，只生成 1 个 `BoxShape`（`static a::Shape view` + `areaImpl`，无 `b::Shape` 适配器/`kindImpl`）；g++：`conversion from 'aura_mod_a::Shape' to non-scalar type 'aura_mod_b::Shape'`（`main.aura.cpp:55`）。Lead 独立复跑确认 build=1。
  - 根因（调研用）：`ModuleView::adapterCppName`（`src/Metadata/ModuleView.cpp:170-171`）适配器名 = `safeName(rec.name)+safeName(iface.name)`，不同模块同名接口都得到 `BoxShape`；`CgPipeline.cpp:469-472`（本地接口循环）与 `:506-522`（导入接口循环）的 `ifaceAdapterCache_` 键 `rec + ifaceBare` 把第二个 impl 去重。修法方向见 §3 ①（需评估产物零漂移影响）。
- 证据：`scripts/f24_b11_postg_bugs_check.md`；探针 `scripts/_tmp/b11_postg/`；Lead 复跑 `scripts/_tmp/postg_lead/`。


## 9. ① 修复记录（2026-12-20，`2a03482`，feature-24 后续）

- **根因落点**：`ModuleView::adapterCppName` 适配器裸名仅 `rec+IfaceBare` → 不同模块同名接口撞名；`CgPipeline.cpp` 的 `ifaceAdapterCache_` 以裸名键去重（本地/导入两圈互相吞）；`ifaceMethodHasAdapterImpl` 对限定名（`b.Shape`）按裸名查导出表 miss；`TypeMap::mapType` 限定名实例基名被非别名 import 裸名归属抢走（`b::aura_mod_a::Shape`）。
- **修法**：新增单一来源 `ModuleView::adapterDisambigSuffix(rec, iface)`（`ModuleView.cpp:185`）——仅当**同一 adapterOwner、同 record 的 impl 中存在裸名相同、接口身份不同的接口**时返回消歧段 `__<safeName(接口模块 nsName)>`（如 `__aura_mod_modA`）；无冲突恒返回空串 ⇒ 既有产物逐字节零漂移。`adapterCppName`（`:204`）追加该段；`CgModuleEnv` 增 `resolveAdapterKeys`（`:255`）/`adapterRef`（`:283`）/`adapterCacheKey`（`:298`，`{record,iface}` 身份四元组）/`adapterDisambigSuffix`（`:309`）；`implAdapterFullName`/`adapterNameFor` 追加同段；`CgPipeline.cpp:471/:510` 缓存键改用 `adapterCacheKey`。
- **全部相关出口/调用点同源消费**：`genIfaceAdapter`/`genIfaceAdapterFromSemType`（`DeclGen`）、`genRecordToViewIIFE`（`UnionBoxing.cpp:194` fallback）、`ExprMethodCall`/`ExprClosureArgs`/`DeclFun`（走 `adapterRef`）、旧拼法点 `ExprCall.cpp:456/:680`（str Stringer/接口实参 fallback）、`ExprBinary.cpp:139`（Comparable）、`StmtControl.cpp:536`（for-in Iterator）。
- **配套修复（实测暴露，同 `2a03482`）**：`DeclGen.cpp:642` `ifaceMethodHasAdapterImpl` 对带模块段的限定名（`.`/`::`，alias/modName/nsName 匹配对应 import）解析；`TypeMap.cpp:223` `mapType(NamedType)` 限定名基名不再被非别名 import 裸名归属抢走。
- **测试（`2a03482`，+3，见 `test/codegen/test_codegen_cross_module_family.cpp`）**：`AliasedDualSameNameInterfaceAdaptersRun`（运行 `7,B7`）、`LocalAndAliasedSameNameInterfaceAdaptersRun`（`8,14`）、`NonAliasedAndAliasedSameNameInterfaceAdaptersRun`（`7,K7`）；既有断言 0 改动。
- **验收（Lead 独立复跑 2026-12-20）**：三套 build no work；`aura_tests` **2320/2320/0**（+3）；used 6/6；`example/test.aura` md5 未变；example 23 产物与 `scripts/_tmp/b11fix_lead_ab/` **23/23 逐字节一致**；探针 `bug215_a`→`7,B7`（生成 `BoxShape__aura_mod_a`/`BoxShape__aura_mod_b` 两个适配器）、`bug215_where_alias`→`u=7,d=7`、`bug216/f210m.aura`→`mv=Pair(4)`。
- **残留边界（未修，另立 bug-220）**：`emitIfaceAdapterRefTrait` trait 名与 `adapterRefNeededIfaces_` 仍按裸接口名 —— 同一 record 同时 impl `a.Shape`+`b.Shape` **且**同一 TU 有 `where { T impl a.Shape }` 与 `where { T impl b.Shape }` 两个泛型调用点时会出现 `ShapeAdapterRef<Rec*>` 特化重定义；见 `issues/bugs/bug-220-adapter-ref-trait-same-bare-interface-collision.md`。
- 证据：`scripts/f24_b215_fix_notes.md`；探针 `scripts/_tmp/b215fix/` 与 `scripts/_tmp/b11_postg/bug215_a/`；Lead 复跑 `scripts/_tmp/b215fix_lead_p/`、`scripts/_tmp/b215fix_lead_ab/`。

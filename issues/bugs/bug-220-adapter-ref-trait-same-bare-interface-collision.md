---
type: bug_report
module: src/CodeGen（`<Iface>AdapterRef` trait 命名与 `where` 泛型约束）
sub_module: 同一 record 同时 impl 两个同名不同模块接口（`a.Shape`+`b.Shape`）且同一 TU 有两个对应 `where { T impl ... }` 泛型调用点时，`<Bare>AdapterRef<Rec*>` 特化重定义
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-20
discovered_by: bug-215 ① 修复时 worker 实测登记的残留边界（`f24_b7_impl`）；Lead 复核记录
related_issues:
  - bug-215（① 适配器撞名已修；本条是其 trait 名残留边界）
  - bug-209（限定接口名）
tags:
  - codegen
  - interface
  - where
  - adapter-ref
  - fixed
---

# [x] bug-220 —— 同名不同模块接口 + 同 TU 两个 `where` 泛型调用点：`ShapeAdapterRef<Rec*>` 特化重定义

> **一句话摘要**：bug-215 ① 修好了 impl 适配器名消歧（`BoxShape__aura_mod_a` / `__aura_mod_b`），但 **`emitIfaceAdapterRefTrait` 的 trait 名与 `adapterRefNeededIfaces_` 仍按裸接口名** ⇒ 同一 record 同时 impl `a.Shape` 与 `b.Shape` **且**同一 TU 出现 `where { T impl a.Shape }` 与 `where { T impl b.Shape }` 两个泛型调用点时，会各自给同一 record 发同一特化 `ShapeAdapterRef<Rec*>` ⇒ g++ 特化重定义（或归并错接口的方法）。

## 1. 现象 / 根因（登记时的手工推演；待修时补最小探针）

- bug-215 ① 修复后（`2a03482`），`ModuleView::adapterDisambigSuffix` 只进 impl 适配器 C++ 名（`adapterCppName` / `adapterNameFor` / `implAdapterFullName` / `genRecordToViewIIFE` 等），**未改** `emitIfaceAdapterRefTrait` 产出的 `<IfaceBare>AdapterRef` 主模板/特化名（`src/CodeGen/DeclGen.cpp`），`adapterRefNeededIfaces_` 仍按裸接口名（`adapterRefIfaceBare`）去重。
- 场景：
  ```aura
  // a.aura: pub interface Shape { area() -> int }
  // b.aura: pub interface Shape { kind() -> string }
  // main.aura: import "a.aura" as a; import "b.aura" as b
  //   type Box = { v: int }
  //   fun (self Box impl a.Shape) area() -> int { ... }
  //   fun (self Box impl b.Shape) kind() -> string { ... }
  //   fun f1(v: <T>) -> int where { T impl a.Shape } { return v.area() }
  //   fun f2(v: <T>) -> string where { T impl b.Shape } { return v.kind() }
  //   main: f1(box); f2(box)   // 同一 TU 两个 where 泛型调用点
  ```
  预期两个 trait 分别对应两个接口；现状两个调用点都需要 `ShapeAdapterRef<Box*>` 的 `areaImpl` / `kindImpl`，而 trait 名相同 ⇒ 重定义/方法缺失。
- 当前探针（`scripts/_tmp/b11_postg/bug215_a`、`bug215_where_alias`）均不含此组合，故 bug-215 ① 的验收未见；属「where/trait 语义」层面遗留，bug-215 ① 修复时有意未触碰。

## 2. 影响范围

- 仅「同一 record 同时 impl 两个同名不同模块接口」**且**「同一 TU 有这两个接口的 `where` 泛型调用点」的组合（较窄）。
- 普通 impl 适配器、单接口 `where`、本地接口 + 导入接口同名（若也同时有不带消歧的 trait）需在修时逐一回归。

## 3. 修法方向（待调研 / 待裁）
- trait 名与 `adapterRefNeededIfaces_` 键改用与适配器一致的接口身份：例如 `<Rec/IfaceBare>AdapterRef` 以外的、含接口模块身份的名字（或沿用 `adapterDisambigSuffix` 的 `__<mod>` 段），并同步 `emitIfaceAdapterRefTrait`、`adapterRefIfaceBare` / `ifaceAdapterRefNeeded`、`where` 调用点的 trait 引用拼名、`Sema` 侧 `where` 约束的接口身份（已有 SymbolKey 化）。
- 必须保住零漂移：无同名冲突时 trait 名/产物逐字节不变（`ShapeAdapterRef` 既有形态；`bug215_where_alias` 断言 `ShapeAdapterRef`/`ShapeAdapterRef<T>::areaImpl`）。
- 代价：中；需补最小探针（见 §4）与 `where` 泛型既有测试回归。

## 4. 回归验证清单（待修时补）
- [ ] 最小探针（上述 `a.Shape`+`b.Shape` + 两个 `where` 调用点）编译链接通过、运行结果正确（两个接口方法各走各的 adapterRef）
- [ ] `scripts/_tmp/b11_postg/bug215_where_alias/main.aura` → `u=7,d=7`（trait 名保持 `ShapeAdapterRef`）
- [ ] `scripts/_tmp/b11_postg/bug215_a/main.aura` → `7,B7`（impl 适配器消歧不回归）
- [ ] `SemaWhere*` / `CodeGen` AdapterRef 既有测试全绿；全量 `aura_tests` + used（Lead 跑）

## 5. 附加资源
- bug-215 ① 修复记录：`issues/bugs/bug-215-aliased-iface-qualified-name-edges.md` §9；`scripts/f24_b215_fix_notes.md` §6 残留第 2 条
- 相关代码：`src/CodeGen/DeclGen.cpp`（`emitIfaceAdapterRefTrait`、`ifaceMethodHasAdapterImpl`）、`CgDeclEmitter::adapterRefIfaceBare`/`adapterRefNeededIfaces_`、`src/CodeGen/ExprMethodCall.cpp` / `DeclFun.cpp` 的 `AdapterRef` 使用点、`src/Metadata/ModuleView.cpp` `adapterDisambigSuffix`
- 探针目录：`scripts/_tmp/b11_postg/`（现有）、待补 `bug220/`

---
**当前状态**：`2026-12-20` 已修（fixed；提交 `5ed4569`，见 §7 修复记录）

## 6. 2026-12-20 Lead 复现与调研补充（HEAD `a1e10d4`；探针 `scripts/_tmp/lead_b219_220/b220/`）

- 实测 **`main_both.aura`**（`a.Shape`+`b.Shape` 均由本地 `Box` impl；`f1 @ where a.Shape`、`f2 @ where b.Shape`）：build=1，`redefinition of 'struct aura_mod_main_both::ShapeAdapterRef<aura_mod_main_both::Box*>'`（主模板 1 次 `:41`，特化 2 次 `:42`/`:69`）。
- 实测 **`main_one.aura`**（只有 `f1 @ where a.Shape`，但 `Box` 也 impl `b.Shape`）：**同样 build=1** —— 两接口都通过裸名 gate 被发射同名特化。⇒ 触发条件比本文 §1 更宽：**只要一个 `where` 引用 + 同一 record 还有另一同名接口 impl** 就复现，不要求两个 where 调用点。
- 根因确认：`adapterRefNeededIfaces_`/`adapterRefIfaceEmitted_` 裸名键（`CgState.h:200-211`）；`collectAdapterRefNeeded`（`DeclGen.cpp:702-715`）写 `adapterRefIfaceBare(b.name)`；`emitIfaceAdapterRefTrait`（`DeclGen.cpp:600-637`）gate/主模板/特化/trait 名全按裸名；`ExprMethodCall.cpp:1200-1245` 的 `adapterRefIfaceEmitted_.contains(bare)` 与 `ifaceMethodHasAdapterImpl(bare, e.method)` 按裸名（绕过 bug-215① 的模块段匹配；`b.Shape.kind()` 会因首 import `a.Shape` 无 `kind` 而 miss）。
- 修法见 `scripts/f24_b219_b220_investigation.md` / 修复简报 `scripts/f24_b219_b220_fix_brief.md`。

## 7. 修复记录（2026-12-20，提交 `5ed4569`，f24-b7-impl 实施 + Lead 独立复验）

**修法**
- 接口身份：`ModuleView::ifaceDisambigSegment`（`ModuleView.cpp:202-206`，与 impl 适配器 `adapterDisambigSuffix` 的 `__<mod>` 段同源）；`CgModuleEnv::resolveIfaceKey` / `ifaceIdentityKey`（`id:<modulePath>\x1f<name>`，内置回退 `builtin:interfaces`，失败回退 `sp:<拼写>`）/ `ifaceTraitSegment`（`CgModuleEnv.cpp:255-300`）。
- `CgState.h`：`adapterRefNeededIfaces_` 改 `map<身份键, 裸接口名>`；`adapterRefIfaceEmitted_` 键 = 身份键。
- `DeclGen.cpp`：`collectAdapterRefNeeded` 按身份入库；`adapterRefTraitName` 为 trait 命名单一来源（本 TU needed 中同裸名身份 ≥2 → `bare + "AdapterRef" + ifaceDisambigSegment`，无冲突恒旧名 `ShapeAdapterRef`）；`emitIfaceAdapterRefTrait` 的 gate/主模板/emitted 按身份（主模板每身份一次，特化按 (record, 身份)）。
- `ExprMethodCall.cpp`：where 调用点按身份查 emitted、`ifaceMethodHasAdapterImpl` 传完整 bound 拼写（bug-215 ① 模块段匹配生效）、trait 名走 helper。

**新增测试**（`test/codegen/test_codegen_cross_module_family.cpp`，既有断言 0 改动，全部 compile+run）：
`AliasedDualSameNameInterfaceWhereTraitsRun`（7,B7）、`LocalAndAliasedSameNameInterfaceWhereTraitsRun`（8,14）、`NonAliasedAndAliasedSameNameInterfaceWhereTraitsRun`（7,K7）、`SingleWhereWithOtherSameNameImplNoExtraTraitRun`（7，无多余 trait / 无 `ShapeAdapterRef__`）。

**Lead 独立复验**
- `aura_tests.exe`：**2337 tests, 2337 passed, 0 failed**（EXIT=0）；三套构建成功（no work）。
- `f15_used_regression.ps1` ok=6 bad=0；`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 未变；example 全量 23 产物 A/B **23/23 diff=0**（`scripts/_tmp/f24_b219_b220_lead_ab2/`）。
- 探针（`scripts/_tmp/lead_verify_b219_220/`）：`main_both`→`7,B7`；`main_one`→`7`（无 b.Shape trait）；回归 `bug215_a`→`7,B7`、`bug215_where_alias`→`u=7,d=7`。

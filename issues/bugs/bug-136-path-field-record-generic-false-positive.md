---
type: bug_report
module: src/Sema（`containsUnresolvedGeneric` 的内置类型白名单）
sub_module: `ExprInfer.cpp:700-724` / 调用点误报 `CallInfer.cpp:259-262`
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-10
discovered_by: feature-15 S7-B2 期间构造 `#19`（deferred 字段）探针时发现
related_issues:
  - bug-125（B4：`funcTypeHasOwnUnboundGeneric` **已修**「内置类型被误判为未绑定泛型」，本缺陷是同一判据在 **Sema 侧**的漏修）
  - bug-102（Path 命中 `isDeferredGcRoot` 的注释，侧面证明 `Path` 的 Sema 形态是 `GenericSemType{resolvedName=""}`）
tags:
  - sema
  - generic
  - builtin-type
  - false-positive
---

# [ ] bug-136 —— record 字段类型为内置 `Path` 时，该 record 作函数返回类型 ⇒ 调用点误报 `cannot infer type parameter(s)`

> **一句话摘要**：`containsUnresolvedGeneric` 对「Sema 形态为 `GenericSemType{name, resolvedName=""}`」的内置
> 非泛型类型只认一份**硬编码白名单**（`Type/Field/Method/Entry/Any/Config`），漏了 `Path` 等
> `BuiltinRegistry` 类型 ⇒ 含 `p: Path` 字段的 record 被判定「含未绑定泛型」⇒ 返回它的函数在调用点报错。

## 1. 调研背景与发现

- **发现时间**：2026-12-10
- **触发场景**：feature-15 S7-B2 要给 G2 点 #19（record return 的 **deferred** 字段分支，
  `StmtControl.cpp:161-180`）造生效探针。唯一可达的 deferred 形态是 `Path` 字段
  （`isDeferredGcRoot` = 堆 && 非视图 && 未绑定泛型，见 `src/CodeGen/ExprGen.cpp:123-126`），
  于是写 `type Boxed = { p: Path }` + `fun mkBoxed(p: Path) -> Boxed { return { p = p } }`，
  结果**调用点**被拒。与 S7 任何改动无关（`--root-groups=G1` 旧轨同样报错）。
- **影响范围**：任何把「字段类型是 `BuiltinRegistry` 内置非泛型类型（`Path`，很可能还有其它
  `.aurai` 里声明而白名单未收的类型）」的 record 作为**函数返回类型**并调用的代码。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **报错点**：`src/Sema/Checker/CallInfer.cpp:259-262`（普通函数调用分支；同一判据还有
  `:241-263` 与 `:396-413` 两处，分别在闭包/函数值调用路径）
  ```cpp
  if (containsUnresolvedGeneric(applied.get())) { ...
      error(e, "cannot infer type parameter(s) in call to '" + callee->name + ...
  ```
  其中 `applied` = 被调函数的**返回类型**（此处 `Boxed`）。
- **判据实现**：`src/Sema/Checker/ExprInfer.cpp:700-724` `containsUnresolvedGeneric`：
  ```cpp
  if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
      if (!g->resolvedName.empty()) return false;      // 已实例化
      for (auto& layer : fnGenericStack_) ...          // 签名中可引用
      static const std::set<std::string> kBuiltinNonGenericTypes = {
          "Type", "Field", "Method", "Entry", "Any", "Config",   // ← 硬编码白名单
      };
      if (kBuiltinNonGenericTypes.contains(g->name)) return false;
      return true;                                     // ← Path 落到这里：判为「未绑定泛型」
  }
  ...
  if (auto* r = dynamic_cast<const RecordSemType*>(t)) {   // :741-744
      for (auto& fld : r->fields)
          if (containsUnresolvedGeneric(fld.type.get())) return true;   // ← 字段递归命中
  ```
- **`Path` 的 Sema 形态**：`builtins/path.aurai:10` `type Path`，与 `Io`/`Type` 等一样注册在
  `BuiltinRegistry`，Sema 里就是 `GenericSemType{name="Path", resolvedName=""}`
  （同一前提的既有注释：`src/CodeGen/ExprGen.cpp:118-120` 的 `isUnboundGenericSemType`」。

### 2.2 关键逻辑细节

- **同一判据在 CodeGen 侧已修过**（bug-125 / B4）：`src/CodeGen/ExprGen.cpp:143-155`
  用 `BuiltinRegistry::get().findType(g->name)` 判定「registry 命中即具体内置类型」，
  并明确写了「**白名单会漏**」的教训。Sema 侧的 `containsUnresolvedGeneric` 却仍在用白名单
  ⇒ 两侧口径不一致。
- **`collectGenericNames`（`ExprInfer.cpp:834-857`）同样没有 registry 排除**：它把所有
  `resolvedName` 为空的 `GenericSemType` 名字都当泛型名收集，供 `CallInfer` 的
  「T 是否出现在形参里」启发式使用 —— 修 `containsUnresolvedGeneric` 时需一并核对。
- **为什么只有「函数返回」形态炸**：
  - 直接字面量构造 `let bx: Boxed = { p = pth }` ✅ 通过（`v5`）：注解路径只做 resolve+赋值，不过该判据；
  - 声明但**不调用** `mkBoxed` ✅ 通过（`v2`）：判据只在调用点执行。

## 3. 影响范围（Scope）

- **受影响**：返回「含 registry 内置类型字段的 record」的函数，在**调用点**被 Sema 拒绝。
  `Path` 是已确认的实例；其它「`.aurai` 里声明、但不在 `kBuiltinNonGenericTypes` 里」的类型
  （如尚未被引用的其它内置类型）都是潜在同族。
- **不受影响**：
  - 该内置类型只作**形参**（`v4` ✅）；
  - 字段类型是普通具名类型（`string`，`v3` ✅）或已实例化泛型（`resolvedName` 非空）；
  - 直接构造该 record（`v5` ✅）；
  - 声明但不调用（`v2` ✅）。

## 4. 实测复现矩阵（Validation Matrix）

复现件目录 `scripts/bug136_repro/`（本批禁碰 `example/`，故未放 `_repro/`；下一批可迁入）。
判据：`.\build\aurac.exe <file> --cpp <tmp> -S` 的退出码。

| 文件 | 场景 | 期望（修复后） | 当前实际 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| `v1_repro.aura` | `type Boxed = { p: Path }` + 返回它的函数被调用 | 编译通过 | ❌ `cannot infer type parameter(s) in call to 'mkBoxed'; bind them via concrete arguments or explicit type arguments` | **缺陷** |
| `v2_not_called_ok.aura` | 同上但不调用 | 通过 | ✅ rc=0 | 对照组 |
| `v3_string_field_ok.aura` | 字段换成 `string` | 通过 | ✅ rc=0 | 对照（非 Path） |
| `v4_path_param_ok.aura` | `Path` 只作形参 | 通过 | ✅ rc=0 | 对照（非字段） |
| `v5_direct_construct_ok.aura` | 同一 record 字面量构造 | 通过 | ✅ rc=0 | 对照（不经返回） |

**报错原文**（`v1`，`aurac` stderr）：

```
Compilation failed with 1 error(s):
error: cannot infer type parameter(s) in call to 'mkBoxed'; bind them via concrete arguments or explicit type arguments
  --> scripts\bug136_repro\v1_repro.aura:12:28
   |
12 |     let bx: Boxed = mkBoxed(pth)
   |                            ^
```

**附带排除**：显式类型实参也救不了 —— `mkBoxed<Path>(pth)` 报
`error: generic function 'mkBoxed' expects 0 type argument(s), got 1`
（函数本身不是泛型，被误判的是**返回类型**）。

## 5. 修复方案（Fix Plan，**本批只登记不修**）

- **推荐方向（方案 A）**：把 `containsUnresolvedGeneric` 的硬编码白名单
  （`ExprInfer.cpp:720-723`）替换为 registry 判定 ——
  `if (BuiltinRegistry::get().findType(g->name)) return false;`，
  与 CodeGen 侧 bug-125 的修法同口径（`ExprGen.cpp:143-155`）。
  顺序仍应在 `fnGenericStack_` **之后**（用户显式泛型参数同名时优先按「可引用」处理）。
- **配套**：核对 `collectGenericNames`（`:834-857`）是否也要同样的 registry 排除
  （它只影响 `unboundFromFormal` 启发式，可能无需改，但要跑一遍泛型用例确认）。
- **风险**：`BuiltinRegistry::findType` 对「同名用户类型」的遮蔽关系需确认（用户自定义
  `type Path = …` 是否允许、是否优先）。建议先加单测固定口径。
- **验证**：`scripts/bug136_repro/` 5 个变体 + `aura_tests` 全量 + `used/1..6`。

## 6. 回归验证清单（Regression Checklist，修复时填）

- [ ] `v1_repro.aura` 编译通过
- [ ] `v2`–`v5` 仍全部通过（防误伤）
- [ ] `aura_tests` 全绿（基线 1982）
- [ ] `used/1..6` 6/6
- [ ] 泛型相关既有用例（`SemaGenerics.*` / `SemaWhere.*`）全绿

## 7. 附加资源与产物

- **复现件**：`scripts/bug136_repro/v1_repro.aura` … `v5_direct_construct_ok.aura`
- **发现现场**：`scripts/f15_s7b2_progress.md §四`（#19 探针未能构造的原因）
- **相关判据**：`src/Sema/Checker/ExprInfer.cpp:700-724`、`src/Sema/Checker/CallInfer.cpp:241-262`、
  `src/CodeGen/ExprGen.cpp:118-155`（bug-125 的正确口径）

---

**当前状态**：`2026-12-10` 调研完成（待修复；本批仅登记）

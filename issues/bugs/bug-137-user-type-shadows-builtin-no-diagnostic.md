---
type: bug_report
module: src/Sema（用户类型声明与内置类型同名时的遮蔽/诊断）
sub_module: `DeclChecker.cpp:343`（TypeDecl 声明）+ `SemTypeUtils.cpp:424-432`（registry 优先）
status:
  - pending_fix
severity:
  - low
discover_date: 2026-12-10
discovered_by: bug-136 解耦调研（`scripts/bug136_decouple_research.md §Q5`，探针 `v8_user_path_shadow.aura`）
related_issues:
  - bug-136（同一次调研的副产品；本缺陷不阻塞 bug-136，也不被它阻塞）
tags:
  - sema
  - diagnostics
  - shadowing
  - builtin-type
---

# [ ] bug-137 —— 用户自定义 `type Path`（与内置类型同名）被静默忽略，无任何诊断

> **一句话摘要**：`type Path = { v: int }` 能通过声明检查、不进任何诊断，但**所有**对 `Path` 的
> 类型解析都会先命中 `BuiltinRegistry` 返回内置不透明 `Path` ⇒ 用户声明实际上永不生效，
> 后续报的是「`Path` 没有字段 `v`」这类**与根因无关**的下游错误。

## 1. 调研背景与发现

- **发现时间**：2026-12-10
- **触发场景**：bug-136 修复方案需要确认「用户能否遮蔽内置类型名」（调研 §Q5）。探针
  `scripts/bug136_repro/v8_user_path_shadow.aura` 实测：`type Path = { v: int }` +
  `fun usePath(p: Path) -> int { return p.v }` ⇒ **rc=1**，报两条**下游**错误，且**没有**
  「与内置类型重复定义」之类诊断。
- **影响范围**：所有 registry 名字（`BuiltinPrim::Other` 19 个：`Io`/`Path`/`Mutex`/`Channel`/
  `Type`/`Field`/… 以及基础类型名 `int`/`string` 等）作为用户 `type` 名时，都是「静默无效」。
  实践中 `Path` 最容易踩（用户会自然写出 `type Path = {…}`）。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **解析期（真正生效的一侧）**：`src/Sema/SemTypeUtils.cpp:424-432` `resolveNamedType`
  ```cpp
  // 先查 BuiltinRegistry（int→intType、Io/Path→GenericSemType 占位等）
  auto builtin = semTypeFromAuraName(name);
  if (!dynamic_cast<const ErrorSemType*>(builtin.get()))
      return builtin;                        // ← Path 在这里返回内置形态
  // 用户定义类型
  auto* sym = symtab_.lookup(name);          // ← 只有 registry 未命中才会走到
  ```
  ⇒ **内置优先**，用户同名类型永远解析不到。
- **声明期（缺失的一侧）**：`src/Sema/Checker/DeclChecker.cpp:343`
  `if (auto* t = dynamic_cast<const TypeDecl*>(&decl))` —— 声明 `type Path` 时**没有**检查
  「这个名字是否已是内置类型」，于是用户声明照常进符号表、也不报重复/遮蔽。
- **同类静默风格**：`src/Sema/BuiltinRegistry.h:211-217` 的 `doLoadAurai` 对 `.aurai` 声明
  `if (types_.count(td->name)) continue;`（内置条目优先、不覆盖、不诊断）—— 说明「静默优先」
  是整条加载链的既有风格，用户源码路径沿用了同一后果，但没有给用户任何提示。

### 2.2 关键逻辑细节

- 用户声明**不是**「被拒绝」，而是「被忽略」：`symtab_` 里有 `TypeAlias` 条目，但
  `resolveNamedType` 在查表**之前**就返回了内置形态 ⇒ 两条路径不一致。
- 因此错误信息完全指不到根因（见 §4 的实际报错）：用户得到的是
  「cannot infer return value type」「cannot infer type of record literal」。
- **对 bug-136 的正向含义**：遮蔽规则是「内置优先」⇒ 任何基于 `BuiltinRegistry` 的判定
  （含新增的单点谓词 `isBuiltinConcreteTypeName`）**不会误伤用户同名类型**（它本来就不生效）。

## 3. 影响范围（Scope）

- **受影响**：用户 `type X = …` 且 `X` 与 registry 名字相同的场景（19 个 `Other` + 5 个基础类型名）。
- **不受影响**：不与内置同名的用户类型；`import as` 别名；`.aurai` 内置声明（那条链一直如此）。

## 4. 实测复现矩阵（Validation Matrix）

| 文件 | 场景 | 期望（修复后） | 当前实际 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/bug136_repro/v8_user_path_shadow.aura` | `type Path = { v: int }` + `p.v` + `{v=1}` | 至少一条 warning/error：与内置类型同名、用户定义被忽略 | ❌ 无任何同名诊断；只报 2 条下游错误（rc=1） | **缺陷** |
| 对照（不与内置同名，如 `type MyPath = { v: int }`） | 普通用户类型 | 编译通过 | ✅ 通过 | 不误伤 |

**实际报错原文**（`v8`，`aurac` stderr）：

```
Compilation failed with 2 error(s):
error: cannot infer return value type; add explicit return type annotation (e.g. -> [int])
  --> scripts\bug136_repro\v8_user_path_shadow.aura:7:14      (return p.v)
error: cannot infer type of record literal; add explicit type annotation
  --> scripts\bug136_repro\v8_user_path_shadow.aura:11:19     (let p: Path = { v = 1 })
```

两条错误都**没有**提示「`Path` 是内置类型、你的定义被忽略」。

## 5. 修复方案（Fix Plan，**本次只登记不修**）

- **推荐（诊断侧，改动小）**：`DeclChecker.cpp:343` 的 TypeDecl 分支起手加一条：
  ```cpp
  if (isBuiltinConcreteTypeName(t->name) /* 或 BuiltinRegistry::get().findType(t->name) */) {
      warn(*t, "type '" + t->name + "' shadows a builtin type; the user definition is ignored");
      // 或 error(...) 直接拒绝（二选一，需裁定：警告更宽容、错误更明确）
  }
  ```
  判据复用 bug-136 引入的**单点谓词** `Aura::isBuiltinConcreteTypeName`（`src/Sema/BuiltinRegistry.h:456`）；
  若同时想覆盖基础类型名（`int`/`string`…），需再查 `findType`（谓词只认 `Other`）。
- **不建议**改 `resolveNamedType` 的「内置优先」顺序（会改变所有语义面，风险远大于收益）；
  本缺陷的价值在于**给出诊断**。
- **配套**：`doLoadAurai`（`BuiltinRegistry.h:211-217`）的静默跳过是否也要提示，属同一族问题，
  可一并裁定（`.aurai` 是内置库，静默更可接受）。

## 6. 回归验证清单（Regression Checklist，修复时填）

- [ ] `v8` 收到「与内置类型同名」诊断
- [ ] 不与内置同名的用户类型零新增诊断
- [ ] `aura_tests` 全绿（基线 1987）
- [ ] `used/1..6` 6/6

## 7. 附加资源与产物

- **复现件**：`scripts/bug136_repro/v8_user_path_shadow.aura`
- **调研出处**：`scripts/bug136_decouple_research.md §Q5.1`（含「内置优先」实测与代码依据）
- **相关判据**：`src/Sema/SemTypeUtils.cpp:424-432`、`src/Sema/Checker/DeclChecker.cpp:343`、
  `src/Sema/BuiltinRegistry.h:211-217`（`.aurai` 静默跳过）、`:456`（单点谓词）

---

**当前状态**：`2026-12-10` 调研完成（待修复；本批仅登记）

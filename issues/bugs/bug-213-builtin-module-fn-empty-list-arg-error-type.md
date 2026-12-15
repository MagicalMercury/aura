---
type: bug_report
module: src/Sema（内置模块函数实参推断未传期望形参类型）
sub_module: 内置模块函数（如 reflect.call/invoke）实参传空列表字面量 `[]` ⇒ Sema 放行 ErrorSemType 泄漏到 CodeGen（`unresolved 'error_type'`）
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-15
related_issues:
  - bug-174
  - bug-201
  - bug-202
tags:
  - sema
  - diagnostic
  - builtin
  - reflect
  - error-type-leak
---

# [x] bug-213 —— 内置模块函数实参传空列表字面量 `[]`：Sema 放行 ErrorSemType 泄漏到 CodeGen

> **一句话摘要**：`reflect.call("", "target", [])`（空列表字面量直接作 `[Any]` 形参实参）
> ⇒ Sema 零诊断，CodeGen 报 `unresolved 'error_type' reached code generation (missing Sema
> check); add an explicit type annotation`（`f1f.aura:0:0`）。先绑定带标注变量
> `let xs: [Any] = []` 再传（`f1g`）正常 ⇒ 是**内置模块函数实参未做期望类型推断**，
> 不是 `[Any]` 本身的问题（用户函数 `g([])` 也正常，`f1e`）。

## 1. 调研背景与发现

- **发现时间**：2026-12-15（批 F1 探针 `scripts/_tmp/b26/f1f.aura`）
- **触发场景**：
  ```aura
  import reflect
  fun main(io: Io) {
      let r = reflect.call("", "missing", [])   // ← 空列表字面量直接作 [Any] 实参
      io.println("x=" + str(r.as_int()))
  }
  ```
- **实测（修前/修后一致，与 F1 无关）**：
  ```
  error: codegen: unresolved 'error_type' reached code generation (missing Sema check); add an explicit type annotation
    --> scripts\_tmp\b26\f1f.aura:0:0
  ```
- **对照（均正常）**：
  - `scripts/_tmp/b26/f1e.aura`：用户函数 `fun g(xs: [Any]) -> int` + `g([])` ⇒ 编译+运行 `0`（rc=0）；
  - `scripts/_tmp/b26/f1g.aura`：`let xs: [Any] = []` 再 `reflect.call("", "missing", xs)` ⇒ 编译通过（rc=0；运行期才报 symbol not found）。

## 2. 根因分析（Root Cause Analysis）

- `src/Sema/Checker/CallInfer.cpp:674-681`（`inferMethodCall` 的**内置模块函数**分支）：
  ```cpp
  if (auto* fn = BuiltinRegistry::get().findFunction(fqName, (int)e.args.size())) {
      checkThrowsContext(e, e.method, fn->throws);
      for (auto& arg : e.args) {
          if (arg) (void)inferExpr(*arg);        // ← 未传期望形参类型
      }
      return semTypeFromBuiltinReturn(fn->returns);
  }
  ```
  该分支只逐个 `inferExpr(*arg)`，**没有**把 `fn->params[i].typeName`（如 `[Any]`）作为
  expected 传给实参推断，也不做实参类型校验 ⇒ `[]` 被推成空列表（元素 `ErrorSemType`）
  ⇒ 后续 CodeGen 的 `mapSemType` 遇到 `error_type` 硬报。
- 对照：跨模块导入函数分支（`CallInfer.cpp:638-652`）走 `checkCallArgs(...)`（带期望类型 +
  泛型绑定 + 实参校验），用户函数调用也走该路 ⇒ 只有「内置模块函数 + 缺少标注的字面量」
  掉进这个缝。
- 同一缝还会吞掉所有内置模块函数的实参类型不匹配（如 `reflect.call("", "x", "not-a-list")`），
  不只是 `[]`；本笔记只记录 F1 探针实际撞到的这一形态。

## 3. 影响范围（Scope）

- **受影响**：`builtins/*.aurai` 里的模块函数（`reflect.call` / `reflect.invoke` 的 `[Any]`
  形参、`path.join` 等）实参为**不可独立定型**的字面量（空列表 `[]`、`none()`、未标注闭包等）
  或类型不符时：Sema 静默放行 → CodeGen 报 `unresolved 'error_type'` 或生成坏 C++。
- **不受影响**：实参先绑定带类型标注变量后传入；用户函数/跨模块导入函数调用（走 checkCallArgs）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果 | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_tmp/b26/f1f.aura` | `reflect.call("", "missing", [])` | 干净 Sema 诊断（如 `cannot infer element type` / 实参 mismatch） | CodeGen `unresolved 'error_type'`（rc=1） | ❌ 复现 |
| `scripts/_tmp/b26/f1g.aura` | `let xs: [Any] = []` 再传入 | 编译通过 | rc=0 | ✅ 绕过形态 |
| `scripts/_tmp/b26/f1e.aura` | 用户函数 `g(xs: [Any])` + `g([])` | 正常 | 输出 `0`，rc=0 | ✅ 对照 |

## 5. 修复方案（Fix Plan）

> ⚠️ 本次仅登记，**不动代码**（不在批 F 简报清单内；与 F1 的裸名匹配无关）。

- **方向**：在 `CallInfer.cpp:674-681` 的内置模块函数分支给实参推断传期望类型
  （按 `fn->params[i].typeName` 用 `semTypeFromAuraName`/`semTypeFromCppName` 构造，
  与 `BuiltinRegistry`/CodeGen 同源），并复用 `checkCallArgs` 式的实参个数/类型校验
  （注意别破坏既有内置模块调用：`path.new/join`、`reflect.type/collect/invoke/call` 等）。
- **判据**：f1f 出干净 Sema 诊断（不再到 CodeGen）；f1e/f1g 保持；`Reflect*` / `CodeGenCrossModule` 不红。

## 6. 回归验证清单（Regression Checklist）

- [x] `scripts/_tmp/b26/f1f.aura` 不再泄漏 ErrorSemType：空列表从形参 `[Any]` 定型 ⇒ **编译通过**（修前 CodeGen `unresolved 'error_type'`；⚠️ 与简报「报干净 Sema 诊断」的偏差见 §8.5）
- [x] `scripts/_tmp/b26/f1e.aura` 仍输出 `0`；`f1g.aura` 编译通过（运行期 `symbol not found: .missing`，与 f1f 现行为一致）
- [x] `ReflectRuntime` 6/0 / `CompileTimeReflect` 8/0 / `CodeGen` 377/0 / `CodeGenCrossModule` 34/0 / 整类 `aura_tests_codegen.exe` 544/0 / `SemaModules` 22/0
- [x] `reflect.call` 自由函数（F1，f1a 输出 `call_free_empty=7/call_free_main=7/call_method=25`）；f1b/f1d 仍运行期 `symbol not found`（F1 预期）与 `path.*` 等内置模块调用不回归

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b26/`
  - `f1f.aura`（空列表直接作 `[Any]` 实参）/ `f1g.aura`（带标注变量绕过）/ `f1e.aura`（用户函数对照）
- **来源**：批 F1 探针补测

## 8. 修复记录（批 G，2026-12-15）

### 8.1 改动

| 文件:行 | 改动 |
| :-- | :-- |
| `src/Sema/Checker/CallInfer.cpp:679-744`（内置模块函数分支） | 用 `listFunctions(fqName)` 收集按实参数适配的**全部重载候选**（`path.join` 有 `(Path,string)`/`(Path,Path)` 两个同元数重载 ⇒ 不能只按 `findFunction` 的第一个候选；照 bug-162 方法面「存在某候选全部可赋值」）。实参推断改传首候选形参 SemType 作 expected；随后逐候选用 `isAssignable` 校验，全不通过时报 `argument type mismatch: expected 'X', got 'Y'`（与 `checkCallArgs`/bug-162 同文案同判据）。 |
| `src/Sema/CanonicalPropagation.cpp:34-58`（`semTypeFromBuiltinParam`） | 增加 `[X]` 列表形参 typeName 的递归解析（BuiltinRegistry 的 `typeExprToName` 把 `ListType` 拼成 `[Any]`）：解析成 `ListSemType{elem}`，解析失败仍返回 nullptr（该位跳过期望/校验）。 |
| 单测 `test/codegen/test_codegen_cross_module_family.cpp`（`CodeGenCrossModule`） | 新增 `BuiltinModuleFnEmptyListArgTyped`：`reflect.call("", "missing", [])` 经 `compileSource` 无诊断、产物无 `error_type`（修前 CodeGen 硬报）。 |
| 单测 `test/sema/test_sema_modules.cpp`（`SemaModules`） | 新增 `BuiltinModuleFnArgTypeMismatchRejected`：`reflect.call(..., "not-a-list")` 报 `argument type mismatch: expected '[Any]', got 'string'`。 |

### 8.2 行为/语义说明

- **空列表不再泄漏 Error**：`[]` 的期望类型来自形参 `[Any]`（经 `semTypeFromAuraName`/递归解析成 `ListSemType{AnySemType}`），
  与用户函数 `g(xs: [Any])` + `g([])`（f1e）及带标注变量 `let xs: [Any] = []`（f1g）**同口径**。
- **重载感知**：`path.join(a, b)`（两个 Path）与 `path.join("x","y")`（两个 string）、`path.join(p, "docs")` 都通过；
  `path.new(123)` 这类内置具体类型（`Path` 等 `GenericSemType` 空 resolvedName）本就宽松放行，不在本修复的收紧范围（避免误伤历史宽松语义）。
- **throw 检查**沿用原 `checkThrowsContext`（首候选 throws，`reflect.collect/...` 的 throws 一致）。

### 8.3 验收（探针实跑，`scripts/_tmp/b27/f213/`）

| 探针 | 场景 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `b26/f1f.aura` | `reflect.call("", "missing", [])` | CodeGen `unresolved 'error_type' reached code generation`（编译失败） | **编译通过**（产物 `reflect::call(_a0_0,_a0_1,_a0_2)`，无 `error_type`）；运行期 `[TypeError] reflect.call: symbol not found: .missing`（与 f1g 一致） |
| `b26/f1e.aura` | 用户函数 `g([])` | 输出 `0` rc=0 | 输出 `0` rc=0 |
| `b26/f1g.aura` | `let xs: [Any] = []` 再传 | 编译通过；运行期 symbol not found | 不变 |
| `f213/b213_mismatch.aura` | `reflect.call(..., "not-a-list")` | 无诊断（漏到 CodeGen/g++） | `error: argument type mismatch: expected '[Any]', got 'string'`（rc=1） |
| `f213/b213_mismatch2.aura` | `reflect.call(..., 5)` | 无诊断 | `argument type mismatch: expected '[Any]', got 'int'`（rc=1） |
| `f213/b213_pathjoin.aura` | `path.join(a,b)` / `(a,"docs")` / `("x","y")` | `/b \| /a\docs \| x\y` rc=0 | 不变（`/b \| /a\docs \| x\y` rc=0） |

### 8.4 filter

`SemaModules` 22/0、`CodeGenCrossModule` 34/0、`CodeGen` 377/0、`aura_tests_codegen.exe` 544/0、
`ReflectRuntime` 6/0、`CompileTimeReflect` 8/0；F1 探针 f1a 输出 `call_free_empty=7/call_free_main=7/call_method=25`，
f1b/f1d 仍运行期 `symbol not found`（F1 预期）。测试总数 2160 → **2162**（+2 本项单测）。未跑全量/md5/used（Lead 跑）。

### 8.5 与简报判据的偏差（⚠️ 请 Lead 知悉/裁定）

- 简报判据写「`f1f.aura` 报干净 Sema 诊断（不到 CodeGen）」；按笔记 §5 的修法方向（给实参推断**传期望形参类型**）后，
  `[]` 在 `[Any]` 期望下可正常定型为 `[Any]`（与用户函数 `g([])`、f1g 同语义）⇒ **不再报错而是编译通过**，
  运行期才报 `reflect.call: symbol not found: .missing`（f1f 本来就调用不存在的符号，f1g 同样如此）。
- 若 Lead 希望 `[]` 直接作内置模块 `[Any]` 实参仍报 Sema 错，需要另行裁定（会与用户函数 `g([])` 语义不一致）；本鲸鱼娘未擅自造第二套判据。

---
**当前状态**：`2026-12-15` 已修（批 G，待 Lead 复核/提交）

---
type: bug_report
module: src/Sema（内置模块函数实参推断未传期望形参类型）
sub_module: 内置模块函数（如 reflect.call/invoke）实参传空列表字面量 `[]` ⇒ Sema 放行 ErrorSemType 泄漏到 CodeGen（`unresolved 'error_type'`）
status:
  - pending_fix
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

# [ ] bug-213 —— 内置模块函数实参传空列表字面量 `[]`：Sema 放行 ErrorSemType 泄漏到 CodeGen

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

- [ ] `scripts/_tmp/b26/f1f.aura` 报干净 Sema 诊断、不到 CodeGen
- [ ] `scripts/_tmp/b26/f1e.aura` 仍输出 `0`；`f1g.aura` 编译通过
- [ ] `ReflectRuntime` / `CompileTimeReflect` / `CodeGen` / `CodeGenCrossModule` 全绿
- [ ] `reflect.call` 自由函数（F1，f1a）与 `path.*` 等内置模块调用不回归

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b26/`
  - `f1f.aura`（空列表直接作 `[Any]` 实参）/ `f1g.aura`（带标注变量绕过）/ `f1e.aura`（用户函数对照）
- **来源**：批 F1 探针补测

---
**当前状态**：`2026-12-15` 登记（pending_fix；待 Lead 裁定是否另立项/并入后续批）

---
type: bug_report
module: src/Sema（表达式推断）
sub_module: **内置模块**的成员作为值取用（`let f = math.sqrt` / `let f = m.sqrt`）—— 别名与非别名都报 `undefined identifier`
status:
  - pending_fix
severity:
  - low
discover_date: 2026-12-12
related_issues:
  - bug-149（**用户模块**别名 import 的成员作为值 —— 已修；内置模块是另一条完全不同的通路）
tags:
  - sema
  - builtin
  - function-value
  - missing-feature
---

# [ ] bug-154 —— 内置模块成员作为值整体未支持（`math.sqrt` / `m.sqrt` 都 `undefined identifier`）

> **一句话摘要**：`let f = math.sqrt` 报 `undefined identifier 'math'`；
> 写成 `import math as m` 之后的 `let f = m.sqrt` 报 `undefined identifier 'm'`。
> 两者**一致失败** ⇒ 与「别名 vs 非别名不对称」的 bug-149 不同族：
> 内置模块的成员**一等化**（作为值取用）整体没有通路。
> 同一函数的**调用形态**（`math.sqrt(9.0)` / `m.sqrt(9.0)`）都正常。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（修 bug-149 时按主人要求「顺手测其它成员」实测发现）
- **归属**：与 bug-149 **不同根因**。用户模块的导入符号会 `symtab_.defineGlobal` 注册
  （含别名符号，`SemAnalyzer.cpp:404-411`），所以 bug-149 的修复有符号可查；
  **内置模块名/别名不在符号表里**（注释见 `CallInfer.cpp:597-603`：
  内置模块函数直接从 `BuiltinRegistry` 按字面声明名 `math.sqrt` 查），
  且 builtin 函数没有 `Symbol` ⇒ `inferIdentifier` 无从解析 ⇒ 干净地报 `undefined identifier`。

## 2. 复现

```aura
// b149_builtin_alias.aura
import math as m
fun main(io: Io) {
    let f = m.sqrt
    io.println("bsqrt=" + str(f(9.0)))
}
```

```aura
// b149_builtin_plain.aura（非别名对照）
import math
fun main(io: Io) {
    let f = math.sqrt
    io.println("bsqrt_plain=" + str(f(9.0)))
}
```

**实测（2026-12-12）**：

```
=== b149_builtin_alias ===
error: undefined identifier 'm'
error: undefined function 'f'
=== b149_builtin_plain ===
error: undefined identifier 'math'
error: undefined function 'f'
```

## 3. 根因方向

- `inferExpr` 对 `m.sqrt` / `math.sqrt` 走 `MemberAccessExpr` ⇒ `inferMemberAccess`
  （`src/Sema/Checker/ExprInferMisc.cpp:5`）⇒ 先 `inferExpr(*e.object)` ⇒
  `inferIdentifier("m")` ⇒ `symtab_.lookup` 查不到（builtin 别名只进
  `builtinModuleAliases_`，**不是符号**）⇒ `undefined identifier 'm'`。
- 调用形态为何正常：`m.sqrt(9.0)` 是 `MethodCallExpr` ⇒ `inferMethodCall`
  （`CallInfer.cpp:597-631`）先把别名翻译回模块名（`builtinModuleAliases_`），
  再 `BuiltinRegistry::findFunction("math.sqrt", argc)` —— 全程不需要符号。
- 因此「作为值」缺的是：把 builtin 函数物化成 `FuncSemType`，并让 CodeGen 能生成
  指向运行时 C++ 符号的 `CallableObj` 包装（`aura_rt::math::sqrt` 之类的真实名字，
  需查 `runtime/builtin/` 与 `BuiltinRegistry` 的函数名映射）。

## 4. 修复方向（供后续批次，未实施）

1. `SemAnalyzer::inferMemberAccess` 增加「builtin 模块名 / builtin 别名 + 成员是注册函数」
   分支 ⇒ `semTypeFromBuiltinSignature` 物化 `FuncSemType`（`BuiltinRegistry::findFunction`
   已给参数与返回类型）。
2. CodeGen 侧 `genFnRefCallableObjValue` 增加 kind1 变体：转发名 = builtin 函数的 C++ 名
   （需在 `BuiltinRegistry` 里补一个「C++ 限定名」字段，或按既有调用形态的
   `mapMethodCppName` 同源查询）。
3. 内核函数（`...` 声明）与 `builtin.aurai` 里的纯 Aura 函数要分开处理（后者也许有 C++ 名）。

## 5. 影响范围

- 受影响：**所有**内置模块成员作为值（`math.*` / `path.*` / `io` 相关 / `reflect.*` …），
  别名与非别名一致。
- 不受影响：内置模块成员的**调用**（既有通路）；用户模块的成员值（bug-149 已修）。

## 6. 复现探针

- `scripts/_bug14x_probe/b149_builtin_alias.aura` / `b149_builtin_plain.aura`

---
**当前状态**：`2026-12-12` 已登记，**pending_fix**（bug-149 批次只登记不修）

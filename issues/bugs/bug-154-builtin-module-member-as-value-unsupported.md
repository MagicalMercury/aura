---
type: bug_report
module: src/Sema（表达式推断）
sub_module: **内置模块**的成员作为值取用（`let f = math.sqrt` / `let f = m.sqrt`）—— 别名与非别名都报 `undefined identifier`
status:
  - fixed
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

# [x] bug-154 —— 内置模块成员作为值整体未支持（`math.sqrt` / `m.sqrt` 都 `undefined identifier`）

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
  / `b154_call_plain.aura` / `b154_call_alias.aura`（调用形态回归）/ `b154_abs_value.aura`

---

## 8. 修复记录（2026-12-12，批 2）—— **做完整版**（未停在诊断层）

### 8.1 工程量评估（先评估后动手，结论：可控）

| 需要的零件 | 现状 | 结论 |
| :--- | :--- | :--- |
| builtin 的 C++ 名 | `.cpp` 顶部已生成 `namespace math = aura_rt::math;`（`CodeGen.cpp:419-435`），调用形态走 `::` ⇒ 转发名与调用**逐字同源** | ✅ 无需新映射 |
| runtime 实际符号 | `runtime/builtin/math.h:23` `inline double sqrt(double)` 在 `aura_rt::math` | ✅ 直接可用 |
| 函数签名 → SemType | `semTypeFromAuraName(typeName)`（参数）+ `semTypeFromBuiltinReturn(returns)`（返回）都已存在 | ✅ 复用 |
| 重载消歧 | `findFunction` 按**实参个数**选条目，而「作为值」没有实参 | ⚠️ 需新增「按全名列候选」接口 |
| 泛型参数（`[T]`/`T`） | 注册表只存类型名字符串 | ⚠️ 无法物化 ⇒ 给明确诊断 |

⇒ 结论：完整实现约 80 行，**做完整版**；只剩「重载 / 泛型」两种不可支持面给诊断。

### 8.2 改动（3 文件）

1. **`src/Sema/BuiltinRegistry.h`**：新增
   `std::vector<const BuiltinGlobalFn*> listFunctions(const std::string& name)` ——
   按全名列**所有**重载条目（`findFunction` 必须给 argCount，作为值给不出）。
2. **`src/Sema/Checker/ExprInferMisc.cpp`**（`inferMemberAccess`，在 bug-149 的别名分支**之前**）：
   - 判据：`e.object` 是 Identifier，且 `builtinModuleAliases_` 命中（`import math as m`）
     或 `BuiltinRegistry::hasModulePrefix(name)`（非别名 `import math`）；
   - 取 `listFunctions("<模块>.<member>")`：
     - 0 个 ⇒ `module '<mod>' has no exported symbol '<member>'`（模块级文案，
       不再是误导的 `undefined identifier`）；
     - >1 个 ⇒ `builtin function '<fq>' is overloaded; its value form is not supported — call it directly`；
     - 1 个 ⇒ 用 `semTypeFromAuraName` / `semTypeFromBuiltinReturn` 物化 `FuncSemType`；
       任一参数/返回转不出（泛型/未知）⇒ `builtin function '<fq>' has a generic parameter;
       its value form is not supported — call it directly`（**绝不静默、绝不产坏 C++**）。
   - ⚠️ 位置必须在 `inferExpr(*e.object)` **之前**：否则 `inferIdentifier("math")` 会先报
     `undefined identifier 'math'`（模块明明导入了，纯误导）。
   - 用 `builtinModuleAliases_` 而不是符号表：builtin 模块名/别名**根本不是符号**
     （`importExports` 只管用户模块）。
3. **`src/CodeGen/ExprClosureArgs.cpp`**（`genFnRefCallableObjValue` 的 MemberAccess 分支）：
   在「用户模块别名成员」循环**之前**加 builtin 分支 ——
   `imp.isBuiltin && (object 名 == imp.modName || == imp.alias)` ⇒ kind1 转发
   `sp.fnNs = 该名`，产物 `<math|m>::sqrt(a0)`（与调用形态同一个 C++ 名）。
   必须先于此前的循环：那里以 `imp.exports` 非空为前提，builtin 的 exports 恒为 nullptr。

### 8.3 判据（全部实测，2026-12-12）

| 形态 | 期望 | 实测 |
| :--- | :--- | :--- |
| `import math as m` + `let f = m.sqrt` → `f(9.0)` | 3 | ✅ `bsqrt=3` |
| `import math` + `let f = math.sqrt` → `f(9.0)` | 3 | ✅ `bsqrt_plain=3` |
| **调用形态不回归**：`math.sqrt(16.0)` | 4 | ✅ `call_plain=4` |
| **调用形态不回归**：`m.sqrt(25.0)` | 5 | ✅ `call_alias=5` |
| `let f = m.abs` → `f(-3.0)`（abs 也是具体签名） | 3 | ✅ `abs=3` |
| `m.nope`（拼错成员） | 模块级文案 | ✅ 单测 `BuiltinModuleMemberMissingDiagnostic` |
| 新增单测 `BuiltinModuleMemberAsValue` | `m::sqrt(a0)` + `CallableObj<double, double>*` + 不含 `m->sqrt` | ✅ |

### 8.4 未覆盖面（如实记录，防御已就位但无样例可测）

- **重载诊断**与**泛型诊断**两分支已实现，但**缺可实测的样例**：
  - 重载 builtin 的样例只找到 `sync.Channel`（两个重载：`(cap:int)` / `()`，且返回
    `sync.Channel<T>` 泛型）；而 `import sync` 不是合法模块名（`sync` 是关键字，
    parser 直接报 `expected string literal or identifier after 'import'`）⇒ 构造不出探针。
  - 结论：这两条分支保持「防御性实现 + 代码评审可见」，但要真正覆盖需要先弄清
    `sync.Channel` 的导入名（可能是 `channel` + 全名 `sync.Channel` 的组合），属**测试补强**任务，
    不影响本缺陷的可支持面。
- 支持面边界：只有「**唯一** 且参数/返回**全具体**」的 builtin 函数可作为值。
  这是设计选择（不给坏 C++），不是遗漏。

### 8.5 ⚠️ 顺带发现的**独立**既有缺陷（已登记 bug-156，不在本批）

`path.join("x", "y")`（字符串首参）⇒ 产物 `path::join(GcString*, GcString*)`，而
`runtime/builtin/path.h:93-126` 的 join 重载**首参恒为 `const Path&`** ⇒ g++ 无匹配重载。
判定依据：该调用走 `MethodCallExpr`（不经本缺陷改的两条路径）；首参是 Path 的形态
（`path.join(path.new("/tmp"), "docs")` ⇒ `/tmp\docs`）正常；本批 A/B 24/24 逐字节相同。
⇒ 见 **bug-156**（修复方向：把 bug-38 的 `ioPathWrap` 判据从「Io 方法」扩展到
「形参类型是 `Path` 的 builtin 函数」）。

### 8.6 回归

`aura_tests` **2050/2050**（2048 + 本缺陷 2 个用例）；`used` 6/6；产物 md5 **22/22**；
`example/test.aura` md5 不变；`mfnv_*` 四探针不变；跨模块 `m3`/`m5`/`m6b`/`mlegacy_b`
与旧编译器现场产物 **24/24 文件逐字节相同**（A/B；另用旧编译器复核 `b149_builtin_alias`
仍报 `undefined identifier 'm'` ⇒ 正控成立）。

---
**当前状态**：`2026-12-12` **已修复**（完整版：builtin 成员值可一等化；重载/泛型给明确诊断）

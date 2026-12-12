---
type: bug_report
module: src/CodeGen（类型名映射）/ src/Sema（importExports 非别名 ctor 合并）
sub_module: 非别名 import 的构造函数作为值取用（`let k = Box`）—— Sema 通过但产物类型未限定（`CallableObj<Box*, …>`）
status:
  - fixed
severity:
  - low
discover_date: 2026-12-12
related_issues:
  - bug-152（**别名** import 的构造函数作为值 —— Sema 侧符号抢占；本缺陷是**非别名**形态的 CodeGen 型名未限定）
  - bug-147（跨模块符号族 —— 覆盖了裸名归属但用的是 `mapType`/`importedSymbolNs` 通路，不覆盖 `mapSemType`）
tags:
  - codegen
  - cross-module
  - constructor
  - function-value
  - bad-cpp
---

# [x] bug-155 —— 非别名 import 的构造函数作为值：`CallableObj<Box*, …>` 类型未限定（坏 C++）

> **一句话摘要**：`import "lib.aura"`（无 `as`）之后写 `let k = Box`，
> Sema **零诊断**，产物是
> `aura_rt::CallableObj<Box*, int32_t>* k_raw = …` ⇒ g++ 报
> `'Box' was not declared in this scope; did you mean 'aura_mod_lib::Box'?`。
> 对照：别名形态 `let k = lib.Box` 是 **Sema 侧**失败（bug-152），本缺陷是**非别名形态**
> 过了 Sema、坏在 CodeGen 的类型名限定。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（修 bug-149 时按主人要求「顺手测构造函数值」的对照实验）
- **归属**：与 bug-149 不同根因；与 bug-152（别名构造器值）是**同一功能的两个断点**
  （一个在 Sema 符号注册，一个在 CodeGen 类型名映射），分别登记。

## 2. 复现

```aura
// b149_member_lib.aura
pub type Box = { x: int }
pub fun (self Box) Box(x: int) { self.x = x }
```

```aura
// b149_ctor_plain.aura
import "b149_member_lib.aura"
fun main(io: Io) {
    let k = Box                // 非别名：Sema 通过（inferIdentifier 的 TypeAlias+ctorDeclared 分支）
    let b = k(7)
    io.println("ctor_plain=" + str(b.x))
}
```

**实测（2026-12-12）**：`aurac` 产物

```cpp
aura_rt::CallableObj<Box*, int32_t>* k_raw = [&]() -> aura_rt::CallableObj<Box*, int32_t>* {
```

⇒ `g++` 多项错误，首条 `'Box' was not declared in this scope; did you mean 'aura_mod_b149_member_lib::Box'?`

## 3. 根因方向

- **Sema（通过）**：`inferIdentifier` 的 `TypeAlias` 分支（`src/Sema/Checker/ExprInfer.cpp:179-192`）
  见到 `ctorDeclared` 就物化 `FuncSemType{ctorParams → sym.type}`。非别名 import 的 ctor
  在 `importExports` 里被**合并进同名 TypeAlias 符号**（`SemAnalyzer.cpp:367-383`），
  所以这条路能走通 —— 但那段代码写 `ctorParams` / `ctorReturnType` 时**没有**调
  `qualifyRecordTypes`（对比：类型段 `:327`、函数段 `:296`/`:301` 都调了），
  record 的 `canonicalName` 保持裸 `Box`。
- **CodeGen（断点）**：`FuncSemType` 的返回类型是 `RecordSemType{canonicalName="Box"}` ⇒
  `genFnRefCallableObjValue` → `genCallableObjValueWrap` → `erasedSignatureCpp`
  用 `mapSemType`，对未限定 record 名直接输出 `Box*`。
  而跨模块的「补命名空间」逻辑住在 `mapType` / `importedTypeCppName` /
  `importedSymbolNs`（`CodeGen.cpp:140-207`）——**`mapSemType` 不经过它们**。
- **为什么 alias 形态没这个问题**：`qualifyRecordTypes` 对**别名** non-empty 才加前缀
  （`SemAnalyzer.cpp:80-86`），所以 `lib.Box` 的 canonicalName 是 `lib::Box`；
  非别名时 alias 为空 ⇒ 不加前缀 ⇒ 裸名泄漏到 `mapSemType`。

## 4. 修复方向（供后续批次，未实施）

- 二选一（都有波及面，需评估）：
  1. **Sema 侧**：`importExports` 的所有导入符号（含非别名 ctor 合并段）改为用
     **模块 nsName** 限定 canonicalName —— 但 `qualifyRecordTypes` 的入参是 alias，
     且非别名导入的符号若带 nsName 前缀，会改变 `canonicalName` 的**身份比较**语义
     （`Assignability` / `findRecordMethod` / `importedMethods_` 键），波及面大。
  2. **CodeGen 侧**：给 `mapSemType` 的 RecordSemType 分支加「裸名 → 导入归属」查询
     （复用 `importedSymbolNs` 的 `imports_` 扫描），补 `ns::` 前缀。
     风险点：本模块 record 与跨模块同名 record 的区分（`registeredTypes_` 优先）。
- ⚠️ **可能不止影响 ctor 值**：任何「非别名导入的 record 类型出现在 `mapSemType`
  生成的模板实参里」的形态（`CallableObj<Box*, …>` / `Optional<Box*>` / 联合变体 …）
  都可能踩同一条。登记时**未逐一验证**，修复前应先穷举（可从 `mapSemType` 的
  RecordSemType 分支反查调用面）。

## 5. 影响范围

- 已实测受影响：非别名 import 的构造器**作为值**。
- 待查：非别名 import 的 record 类型在其它 `mapSemType` 消费点（函数形参闭包类型 /
  Optional / 联合）。

## 6. 复现探针

- `scripts/_bug14x_probe/b149_member_lib.aura` / `b149_ctor_plain.aura`

---

## 8. 修复记录（2026-12-12，批 1）

### 8.1 根因（两处，第二处是实测才暴露的）

| # | 位置 | 修复前 |
| :--- | :--- | :--- |
| ① | record 的 `canonicalName` → C++ 类名 | 非别名 import 时 `qualifyRecordTypes` 不生效（只在 alias 非空时加前缀，`SemAnalyzer.cpp:80-86`）⇒ canonicalName 保持裸 `Box`。「补模块前缀」的逻辑只住在 `mapType`/`mapNamedType`（AST 侧，走 `importedTypeCppName`），**SemType 侧的两个出口都不经过它**：`mapSemType` 的 Record 分支（`canonicalName + "*"`）与 `genLetStmt` 的无标注声明（`StmtLet.cpp:155` 也是 `canonicalName + "*"`）。 |
| ② | ctor 的转发形态 | `genFnRefCallableObjValue` 的 Identifier 分支先判 `declaredFunNames_` / `registeredTypes_`，再 `importedSymbolNs`（kind1 具名函数转发）。构造器名同时在 `exports->ctors` 与 `exports->types` 里 ⇒ `importedSymbolNs` 命中 ⇒ 走 **kind1** ⇒ 生成 `ns::Box(a0)`（C++ 里没有这个名字，只有 `Box_ctor`）⇒ g++ `cannot convert 'a0' from 'int32_t' to 'aura_rt::GcObject'`。 |

**①的教训**：同一语义（record 名的 C++ 加工）被抄在两处，修一处后第二次实测仍出裸 `Box*` ——
`let k = Box` 的**声明类型**来自 `genLetStmt`，而 `CallableObj<...>` 模板实参来自 `mapSemType`。

### 8.2 改动（4 文件）

1. **`src/CodeGen/CodeGen.cpp` + `CodeGen.h`**：新增 `std::string recordCppName(const std::string& canonicalName)`
   —— record 名的**唯一加工点**：
   - 含 `::` ⇒ 原样返回（别名形态是 `lib::Box`，而 `namespace lib = …` 只生成在 .cpp，
     再补一层会得到 `aura_mod_x::lib::Box` 坏 C++）；
   - 否则查既有 `importedRecordNs`（只认 `exports->types` 里是 `RecordSemType` 的条目、
     本模块声明优先）⇒ 命中则 `ns::` 前缀；
   - 本模块 record ⇒ 逐字节不变。
2. **`src/CodeGen/TypeMap.cpp`**：`mapSemType` 的 Record 分支改为 `recordCppName(r->canonicalName) + "*"`。
3. **`src/CodeGen/StmtLet.cpp`**：`genLetStmt` 无标注声明的 `type = rs->canonicalName + "*"`
   改为 `recordCppName(rs->canonicalName) + "*"`（第二处出口，漏掉就只修一半）。
4. **`src/CodeGen/ExprClosureArgs.cpp`**：Identifier 分支新增 `importedCtorNs` 判定，
   **排在 `importedSymbolNs` 之前** ⇒ kind2（`_ctor` 静态工厂转发）+ `fnNs`；
   与调用形态 `genCallExpr` 的 `ns::C_ctor(...)` 同源（既有的 `importedCtorNs` 只认 `exports->ctors`）。

### 8.3 判据（全部实测，2026-12-12）

| 判据 | 期望 | 实测 |
| :--- | :--- | :--- |
| `let k = Box; let b = k(7); b.v` | 编译通过、值 7 | ✅ `ctor_plain=7` |
| 产物类型 | `CallableObj<aura_mod_modA::C*, int32_t>*` | ✅ 逐字命中 |
| 产物转发 | `aura_mod_modA::C_ctor(a0)` | ✅ |
| 新增单测 `NonAliasedImportCtorValue` | 上述两条 + 不含 `CallableObj<C*, int32_t>` | ✅ |

### 8.4 对 **bug-152**（别名 ctor 值）的观察（本批不改，主人已排到批 2）

- 本缺陷修好后，**非别名**形态全通；**别名**形态 `let k = lib.Box` 仍卡在 **Sema**：
  `importExports` 的 types 段先把 `lib.Box` 注册成 `TypeAlias`，ctors 段的
  `importFuncSymbol("lib.Box")` 被 `defineGlobal` 以「不同种类」拒绝 ⇒ 符号上
  `ctorDeclared=false` / `ctorParams` 为空 ⇒ bug-149 的别名成员分支（只认 Function/Method）
  不介入 ⇒ 仍报列表兜底文案。
- **CodeGen 面已经就位**：alias 形态的 kind2 拼接待 `fnNs::`（bug-149 批已补，两处拼接同构），
  所以 152 只需修 Sema 的**符号注册**（把非别名那段「合并到同名 TypeAlias」的逻辑扩展到别名形态），
  再在 bug-149 的别名分支加一档「TypeAlias + ctorDeclared ⇒ FuncSemType(ctor 签名)」。
  —— 这正是主人在派单里预判的「只剩符号注册这一半」，实测成立。

### 8.5 回归

`aura_tests` **2047/2047**；`used` 6/6；产物 md5 **22/22**；`example/test.aura` md5 不变；
`mfnv_*` 四探针不变；跨模块 `m3`/`m5`/`m6b`/`mlegacy_b` 与旧编译器现场产物
**24/24 文件逐字节相同**（A/B 对照，含 `recordCppName` 对 `mapSemType` 全量调用面的影响验证）。

---
**当前状态**：`2026-12-12` **已修复**（`recordCppName` 单源 + ctor kind2 判定）

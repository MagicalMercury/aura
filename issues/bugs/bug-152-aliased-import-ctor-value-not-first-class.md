---
type: bug_report
module: src/Sema（importExports 符号注册）
sub_module: 别名 import 的**构造函数作为值**取用（`let k = lib.Box`）无法一等化 —— 符号被 types 段的 TypeAlias 抢占，ctor 签名丢失
status:
  - fixed
severity:
  - low
discover_date: 2026-12-12
related_issues:
  - bug-149（别名 import 的**函数**作为值 —— 已修；本缺陷是它的兄弟形态：成员是**构造函数**）
  - bug-146（跨模块构造函数调用 —— 已修，只覆盖调用形态 `lib.C(7)`）
  - bug-155（非别名 import 的构造函数作为值 —— 另一条断点：返回类型未限定）
tags:
  - sema
  - cross-module
  - aliased-import
  - constructor
  - function-value
---

# [x] bug-152 —— 别名 import 的构造函数作为值（`lib.Box`）推断失败，ctor 签名被同名 TypeAlias 抢占

> **一句话摘要**：`let k = lib.Box` 报
> `cannot infer element type from initializer; add explicit type annotation (e.g. let x: [int] = [])`
> （bug-123 的列表兜底文案，与「构造函数值」毫无关系），随后 `k(7)` 报 `undefined function 'k'`。
> 同一构造函数的**调用形态** `lib.Box(7)` 正常（bug-146 已修）。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（修 bug-149 时按主人要求「顺手测别名 import 的其它成员」实测发现）
- **归属**：与 bug-149 **同族**（别名命名空间成员作为值），但**根因不同**：bug-149 修的是
  「成员是 Function 符号」那条路；构造函数在 `importExports` 里被**两次**注册成同名符号，
  后一次（Function）被 `defineGlobal` 拒绝 ⇒ 成员在符号表里是 `TypeAlias` 且
  **`ctorDeclared` 为 false**（ctor 参数没合并上来）⇒ bug-149 的分支不介入。

## 2. 复现

```aura
// b149_member_lib.aura
pub type Box = { x: int }
pub fun (self Box) Box(x: int) { self.x = x }
```

```aura
// b149_ctor_value.aura
import "b149_member_lib.aura" as lib
fun main(io: Io) {
    let k = lib.Box          // ← 失败点
    let b = k(7)
    io.println("ctor=" + str(b.x))
}
```

**实测（2026-12-12）**：

```
error: cannot infer element type from initializer; add explicit type annotation (e.g. let x: [int] = [])
  --> b149_ctor_value.aura:5:5
error: undefined function 'k'
```

对照：`let p = lib.Box(5)`（调用形态）⇒ 正常（`methodcall=5`）。

## 3. 根因方向（证据链）

1. `SemAnalyzer::importExports`（`src/Sema/SemAnalyzer.cpp:308-336`）先遍历 `exports.types`
   注册 `alias + "." + name`（**TypeAlias** 符号，record 类型）—— 对 `Box` 就是 `lib.Box`。
2. 紧接着的 ctors 段（`SemAnalyzer.cpp:366-385`）：
   - **非别名**（`alias.empty()`）走「合并到同名 TypeAlias」分支（`:367-383`），
     `ctorParams` / `ctorDeclared` / `ctorReturnType` 都写上去；
   - **别名**形态直接 `importFuncSymbol(qualified(name), f, alias)`（`:384`）⇒ 想注册一个
     **Function** 符号 `lib.Box`，但同名同作用域的 TypeAlias 已存在 ⇒
     `SymbolTable::defineGlobal` 对「不同种类」**拒绝覆盖**（同 bug-146 注释
     `SemAnalyzer.cpp:357-365` 记录的现象）⇒ Function 符号丢失，ctor 参数从未落到符号上。
3. 于是 `let k = lib.Box` 里 `lookupGlobal("lib.Box")` 命中的是 **TypeAlias** ⇒
   bug-149 新增的分支（只认 `SymKind::Function` / `Method`）不介入 ⇒ 仍静默
   `ErrorSemType` ⇒ 列表兜底文案。
4. 调用形态为何正常：`inferMethodCall` 的 import 命名空间分支
   （`src/Sema/Checker/CallInfer.cpp:571-574`）对 `SymKind::TypeAlias` 直接
   `return imported->type->clone()` —— 构造调用的返回类型恰好就是该 record 类型，**碰巧对**。

## 4. 修复方向（供后续批次，未实施）

- **Sema 注册面**：把 ctors 段的「合并到同名 TypeAlias」逻辑扩展到**别名**形态
  （键 = `qualified(name)`，即 `lib.Box` 那个已存在的 TypeAlias 符号），写入
  `ctorParams` / `ctorDeclared` / `ctorReturnType`，不再尝试注册冲突的 Function 符号。
- **Sema 推断面**：bug-149 的别名分支补一条「`imported->kind == TypeAlias` 且
  `ctorDeclared` ⇒ 物化 `FuncSemType{ctorParams → sym.type}`」，与 `inferIdentifier`
  的 TypeAlias 分支（`src/Sema/Checker/ExprInfer.cpp:179-192`）**同构**。
- **CodeGen 面**：已就位 —— bug-149 给 `ErasedWrapSpec` 的 kind2（构造器引用）补了
  `fnNs::` 前缀（`lib::Box_ctor`），本缺陷修好后直接可用。
- **风险点**：`lib.Box` 从纯 TypeAlias 变成「TypeAlias + ctor 信息」后，要复核
  `inferMethodCall` 的 TypeAlias 分支（仍是 TypeAlias ⇒ 行为不变）与
  `importedCtorNs`（非别名专用）不受影响。

## 5. 影响范围

- 受影响：别名 import 的构造函数**作为值**（`let k = lib.Box`、实参传构造器、返回构造器）。
- 不受影响：别名 import 的构造**调用**（`lib.Box(7)`，bug-146）；非别名构造器值
  （另有缺陷，见 bug-155）。

## 6. 复现探针

- `scripts/_bug14x_probe/b149_member_lib.aura` / `b149_ctor_value.aura`

---

## 8. 修复记录（2026-12-12，批 2）

### 8.1 根因（§3 的推断被实测确认）

`importExports` 的 **types 段**先注册 `alias + "." + name`（`lib.Box`）成 `TypeAlias`，
**ctors 段**随后对同一名字调 `importFuncSymbol("lib.Box", …)` ⇒ `defineGlobal` 对
「不同种类」拒绝覆盖 ⇒ 符号上 `ctorDeclared=false` / `ctorParams` 空。
bug-149 的别名成员分支只认 `SymKind::Function`/`Method` ⇒ 不介入 ⇒ 静默 `ErrorSemType`
⇒ bug-123 的**列表**兜底文案。

### 8.2 改动（2 文件 / 2 处）

1. **`src/Sema/SemAnalyzer.cpp`**（`importExports` 的 ctor 段）：把原本只服务于
   「非别名」的「合并到同名 TypeAlias」逻辑改成**两种形态共用** ——
   目标符号名统一 `qualified(name)`（非别名 = 裸名，别名 = `lib.Box`）：
   ```
   Symbol* tsym = symtab_.lookupGlobal(qualified(name));
   if (tsym && tsym->kind == SymKind::TypeAlias) { 合并 ctorParams/ctorReturnType/ctorDeclared; }
   else importFuncSymbol(qualified(name), f, alias);
   ```
   ✅ 调用形态零影响：`lib.Box(7)` 命中的本来就是 TypeAlias
   （`CallInfer.cpp:573-574` 直接 `return imported->type->clone()`），补 ctor 信息不改该分支。
2. **`src/Sema/Checker/ExprInferMisc.cpp`**（bug-149 的别名成员分支）：新增一档
   「`SymKind::TypeAlias` + `ctorDeclared` ⇒ 物化 ctor 签名的 `FuncSemType`」
   （与 `inferIdentifier` 的 TypeAlias 分支 `ExprInfer.cpp:179-192` 同构；
   返回类型取 `ctorReturnType ?: sym.type`）。

### 8.3 ⚠️ 实测纠正：ctor 签名**必须** qualify（与我最初的判断相反）

第一版实现为了「header/impl 双侧合法」故意**不** qualify `ctorParams`/`ctorReturnType`，
结果：Sema 通过了，但产物仍是 `CallableObj<Box*, int32_t>`（裸名）——
因为消费它的 `recordCppName`（bug-155）对**别名** import 要求入参已带 `alias::`
（`importedRecordNs` 按 `imp.alias != alias` 匹配 ⇒ 裸名匹配不上 `alias="lib"` 的 import）。
⇒ 改为与 types 段（`:327`）同口径 qualify ⇒ canonicalName 变 `lib::Box`
⇒ `CallableObj<lib::Box*, int32_t>*`。合法性依据：ctor 签名只用于**函数值物化**，
产物恒在函数体（impl 侧，`namespace lib = aura_mod_x;` 可见）。
**教训**：`recordCppName` 只补「非别名 import」的前缀，别名形态的前缀必须在 Sema 侧就带好 ——
两条限定通路（alias 前缀 vs nsName 前缀）不能混用。

### 8.4 判据（全部实测，2026-12-12）

| 形态 | 期望 | 实测 |
| :--- | :--- | :--- |
| `let k = lib.Box; k(7)`（**别名 ctor 值**） | 编译通过 + 值 7 | ✅ `ctor=7`，产物 `CallableObj<lib::Box*, int32_t>*` + `lib::Box_ctor(a0)` |
| `let k = Box; k(7)`（非别名，**不许回归**） | `ctor_plain=7` | ✅ |
| `lib.Box(7)` 调用形态（**不许回归**） | `methodcall=5` | ✅ |
| 新增单测 `AliasedImportCtorValue` | 产物断言 + 无列表兜底文案 | ✅ |

### 8.5 回归

`aura_tests` **2048/2048**（2047 + 本缺陷 1 个用例；批 2 合计 2050 见 bug-154 §8）；
`used` 6/6；产物 md5 **22/22**；`example/test.aura` md5 不变；`mfnv_*` 四探针不变；
跨模块 `m3`/`m5`/`m6b`/`mlegacy_b` 与旧编译器现场产物 **24/24 文件逐字节相同**（A/B 对照）。

---
**当前状态**：`2026-12-12` **已修复**（ctor 段两形态共用合并 + 别名分支 ctor 档）

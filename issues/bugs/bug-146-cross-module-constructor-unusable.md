---
type: bug_report
module: src/Sema（导入符号表）+ src/CodeGen（构造调用生成）
sub_module: 跨模块 record 构造 —— 非别名 `C(7)` 报 undefined function；别名 `lib.C(7)` 生成 `lib->C(7)` 坏 C++
status:
  - fixed
severity:
  - high
discover_date: 2026-12-12
related_issues:
  - bug-145（跨模块 str → true —— 同一缺陷族）
  - bug-147（非别名 import 不注入命名空间 —— 非别名形态的实际表现）
tags:
  - codegen
  - sema
  - cross-module
  - constructor
  - invalid-cpp
---

# [x] bug-146 —— 跨模块构造函数完全不可用（非别名 undefined function / 别名生成 `lib->C(7)`）

> **一句话摘要**：模块 A `pub type C = { v: int }`；模块 B 里 `lib.C(7)`（别名）时 **aurac 通过、g++ 报
> `expected primary-expression before '->' token`**（产物为 `lib::C* c_raw = lib->C(7);` —— `lib` 是命名空间却用 `->`）；
> 非别名 `C(7)` 时 **aurac 直接报 `undefined function 'C'`**。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（五缺陷复核批次）
- **触发场景**：跨模块使用 record 的构造形式（`type C = { v: int }` 的 `C(7)`）
- **影响范围**：所有跨模块 record 构造 —— **两条路径各自以不同方式失败**（Sema 拒绝 / 坏 C++），无法规避
- **严重度**：high（`high` 的理由：唯一的合法替代是 record 字面量 `{ v = 7 }`，且非别名形态连类型名都不可见，见 §4）

## 2. 根因分析

### 2.1 两条路径各自的缺口

**路径 A —— 非别名 `C(7)`：Sema 层就拒**
```
error: undefined function 'C'
```
即导入模块的**构造形式没有进入导入符号表**（导出表只登记了 `type C`，没有 `C` 这个「可调用名」）。
补充实测（§4 的 `m5c_main`）：非别名下连 **record 类型名** `C` 都不可见（g++ 报
`'C' was not declared in this scope; did you mean 'aura_mod_m4_lib::C'?`）—— 这是 **bug-147** 的表现，
与本条叠加后「非别名跨模块 record」完全不可用。

**路径 B —— 别名 `lib.C(7)`：Sema 放行，CodeGen 生成坏 C++**
产物（`out_m4/m4_main.aura.cpp:9-10`）：
```cpp
lib::C* c_raw = lib->C(7);      // ← lib 是命名空间（namespace lib = aura_mod_m4_lib;），却用 -> 当对象
```
g++ 报：`error: expected primary-expression before '->' token`。
⇒ CodeGen 把 `<模块别名>.<类型名>(args)` 当成了「**对象.方法调用**」形态生成（`承接者->方法()`），
而没有识别「`lib` 是命名空间 / `C` 是类型的构造」。正确的 C++ 形态应是 `aura_mod_m4_lib::make_C(7)`
或该 record 的实际分配函数（需在修复批对照 `genRecordAlloc`/`make_*` 的命名约定）。

### 2.2 关键逻辑细节

- 别名在 C++ 侧是 `namespace lib = aura_mod_m4_lib;`（`m4_main.aura.cpp:2`）—— **命名空间不能 `->`**。
- 该 `lib->C(7)` 的生成说明：调用点解析把 `lib.C` 整体当成了「方法接收者 + 方法名」。
  这是 **#4 与 #3 的共同形状**：跨模块时「符号的种类（namespace/type/fn/method）」没有被正确携带到生成阶段。

## 3. 影响范围

- **受影响**：跨模块 record 构造的全部形态 —— 非别名（Sema 拒）、别名（坏 C++）。
- **不受影响**（实测）：本模块内 `C(7)`；跨模块 record **字面量**在别名下可用（`let c: lib.C = { v = 7 }`，见 §4 `m4_lit`）；
  方法调用 `p.method()` 跨模块正常（bug-145 的 `direct` 对照）。

## 4. 实测复现矩阵

| 探针 | 形态 | 结果 | 状态 |
| :--- | :--- | :--- | :--- |
| `m4_main.aura` + `m4_lib.aura` | 别名 `lib.C(7)` | aurac ✅ → **g++ `expected primary-expression before '->'`**（产物 `lib->C(7)`） | ❌ 复现（坏 C++） |
| `m4b_main.aura` + `m4_lib.aura` | 非别名 `C(7)` | **aurac `undefined function 'C'`** | ❌ 复现（Sema 拒） |
| `m5c_main.aura` + `m4_lib.aura` | 非别名 + record **字面量** `let c: C = { v = 7 }` | g++ `'C' was not declared in this scope` | ❌ 复现（= bug-147） |
| （对照）别名 + 字面量 `let c: lib.C = { v = 7 }` | — | **可用**（m3 的 `let p: lib.Pt = { x = 7 }` 走通） | ✅ 规避路径 |

> **规避方式**：别名 import + record 字面量（不用构造调用）。这是当前唯一的可用组合。

## 5. 修复方案（Fix Plan）

- **路径 A（非别名）**：与 bug-147 合并修 —— 导入符号表注入命名空间限定（见 bug-147 §5）。
  单修本条的话，Sema 需把导入模块的**构造名**也登记进可调用名集合（与 `type C` 同批）。
- **路径 B（别名）**：`src/CodeGen` 的调用点生成需要区分「模块别名限定」与「对象方法调用」：
  - 若限定符解析到**模块别名**（CodeGen 侧有 `imports`/`nsName` 表，见 `CodeGenImport`）⇒
    生成 `aura_mod_<mod>::make_<Type>(args)`（具体函数名需对照 `genRecordAlloc` 的约定）；
  - 否则维持 `recv->method(args)`。
- **建议同批做**：A+B 一起改，因为两条路径都源于「跨模块符号种类信息在生成阶段丢失」，
  分开修容易出现「非别名修好了、别名还坏」的半成品。
- **配套诊断（过渡）**：在生成 `lib->C` 这种「命名空间当对象」形态时**编译期报错**，避免产出坏 C++。

## 6. 回归验证清单

- [x] `m4e_main`（别名构造 + 有构造函数）编过且输出 `v=7`
- [x] `m4f_main`（非别名构造 + 有构造函数）编过且输出 `v=7`
- [x] `m5c_main`（非别名 + 字面量）编过且输出 `v=7`
- [x] 本模块内 `C(7)` 与字面量两种形态不变（`f15_md5` 22/22 逐字节不变）
- [x] `aura_tests` + `used/1-6.aura` 全绿

## 7. 附加资源与产物

- **复现目录**：`scripts/_bug14x_probe/`（`m4_lib.aura` / `m4_main.aura` / `m4b_main.aura` / `m5c_main.aura`）
- **产物证据（修复前）**：`out_m4/m4_main.aura.cpp:2`（`namespace lib = aura_mod_m4_lib;`）与 `:10`（`lib->C(7)`）

## 8. 修复记录（2026-12-12，跨模块缺陷族 145+146+147 同批）

### 8.1 探针修正（调研期探针形态不合法 —— 必读）

原探针 `m4_lib.aura` 只有 `pub type C = { v: int }`，**没有显式构造函数**。
按 `READMEs/07-methods-interfaces.md` §7.2 + `READMEs/03-types.md` 的语法表：
`TypeName(v1, v2, …)` 是**构造函数调用语法**，**仅在定义了 `fun (self T) T(...)` 之后可用**；
无构造函数的 record 只能用记录字面量。⇒ 原探针里 `C(7)` 在 Aura 语义下**本就不合法**，
「非别名 ⇒ `undefined function 'C'`」这一半**部分是正确行为**，不能作为缺陷判据。

修正后的探针（本批新增，`scripts/_bug14x_probe/`）：

```aura
// m4e_lib.aura（关键：补显式构造函数）
pub type C = { v: int }
pub fun (self C) C(v: int) { self.v = v }
```
- `m4e_main.aura`：`import "m4e_lib.aura" as lib` + `let c: lib.C = lib.C(7)`
- `m4f_main.aura`：`import "m4e_lib.aura"`（无别名）+ `let c: C = C(7)`

**修正后两条路径都仍然复现** ⇒ 缺陷结论不变，只是复现件换了正确形态：
- 别名：aurac 通过、产物 `lib::C* c_raw = lib->C(7);`（命名空间当对象用，g++ 报错）；
- 非别名：aurac `error: undefined function 'C'`（ctor 信息在 Sema 导入时丢失）。

### 8.2 两条路径的根因（各自独立，同批一起修）

**路径 A —— 别名（CodeGen）**：`genMethodCall` 的 `isNsCtor` 判定**已经**为真
（`:519-538`：import 命名空间 + PascalCase ⇒ 构造），但它拼出的 `oss` 是**不被消费的
旧模板残留**（`:995-1003` 自己注释了这点）；真正生效的生成是下方 `buildRawCall()`
（`:1007-1024`），那里只有 `obj + access + method` ⇒ `access` 兜底 `->` ⇒ `lib->C(7)`。
⇒ 在 `buildRawCall` 里补 `isNsCtor` 分支（含 `expectedTemplateArgs_`，与 oss 模板一致）。

**路径 B —— 非别名（Sema）**：构造函数在 Sema 的唯一表示是
「`TypeAlias` 符号 + `ctorDeclared/ctorParams/ctorReturnType`」
（本模块 `fun (self C) C(...)` 经 `Scope::define` **合并进同名 TypeAlias**，
`SymbolTable.cpp:17-24`）。而 `importExports` 对 ctor 一律走 `importFuncSymbol`
⇒ 非别名时符号名就是 `C`，与上面刚定义的 `TypeAlias "C"` 撞名，
`Scope::define` 对**不同种类**拒绝覆盖 ⇒ `ctorDeclared` 丢失 ⇒ `undefined function 'C'`。
⇒ 非别名分支显式把 ctor 信息合并到已有 TypeAlias 符号上；**别名分支一字不改**
（符号名 `lib.C` 独立、不撞名，`CallInfer.cpp:565-594` 的 import 命名空间分支已按
Function 符号处理）。

### 8.3 落点

| 文件 | 改动 |
| :--- | :--- |
| `src/CodeGen/ExprMethodCall.cpp` | `buildRawCall()` 新增 `isNsCtor` 分支 ⇒ `obj::C_ctor(args)` |
| `src/Sema/SemAnalyzer.cpp` | `importExports` 的 `exports.ctors` 循环：非别名 ⇒ 合并进同名 `TypeAlias`（`ctorParams/ctorReturnType/throws/ctorDeclared`），别名 ⇒ 原路径 |
| `src/CodeGen/CodeGen.h/.cpp` | `importedCtorNs(name)`（只查 `exports->ctors`，本模块 record 优先）；`importedTypeCppName(name)`（非别名导入的**类型名**归属，enum 不补 `*`、record 补 `*`） |
| `src/CodeGen/ExprCall.cpp` | 裸名 callee 先查 `importedCtorNs` ⇒ `ns::C_ctor(...)`，再查 `importedSymbolNs` ⇒ `ns::fn(...)` |
| `src/CodeGen/TypeMap.cpp` | `mapNamedType` 末尾接 `importedTypeCppName`（仅本模块未声明时生效） |

### 8.4 实测

| 判据 | 结果 |
| :--- | :--- |
| `m4e_main`（别名 + 构造函数） | aurac rc=0 → g++ rc=0 → **`v=7`**，产物 `lib::C_ctor(7)` |
| `m4f_main`（非别名 + 构造函数） | aurac rc=0（原 `undefined function 'C'`）→ g++ rc=0 → **`v=7`**，产物 `aura_mod_m4e_lib::C_ctor(7)` |
| `m5c_main`（非别名 + 类型标注 + 字面量） | g++ rc=0 → **`v=7`**（原 `'C' was not declared`） |
| 别名既有行为 | `f15_md5` 22/22 PASS（含 `p7_s4_w16` 别名多模块样本，6 个产物逐字节不变） |
| 单测 | `aura_tests` **2029/2029/0**（新增 `CodeGenCrossModule.AliasedImportCtor` / `NonAliasedImportCtor`） |

---
**当前状态**：`2026-12-12` 已修复（跨模块缺陷族同批：145 + 146 + 147）

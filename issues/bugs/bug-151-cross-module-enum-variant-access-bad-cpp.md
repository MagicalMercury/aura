---
type: bug_report
module: src/CodeGen（跨模块 enum 变体访问）
sub_module: 别名/非别名 import 的 enum 变体访问（`lib.Color.Red` / `Color.Red`）Sema 通过但产物是坏 C++
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-12
related_issues:
  - bug-147（跨模块符号族：命名空间 / 类型名 / 构造 —— 已修，但未覆盖 enum 变体访问）
  - bug-149（别名 import 的**命名空间成员作为值** —— 已修；本缺陷是它的邻居：成员访问的 object 是**类型名**而非值）
tags:
  - codegen
  - cross-module
  - aliased-import
  - enum
  - bad-cpp
---

# [x] bug-151 —— 跨模块 enum 变体访问产物是坏 C++（`lib.Color.Red` → `lib->Color->Red`）

> **一句话摘要**：`import "lib.aura" as lib` 之后写 `let c: lib.Color = lib.Color.Red`，
> **Sema 通过**（`diag.hasErrors() == false`），但 CodeGen 生成
> `lib::Color c = lib->Color->Red;` —— 两处 `->` 都是坏的（`lib` 是命名空间别名，
> `Color` 是 enum 壳 struct 的类型名，都不是成员访问的对象）。
> 非别名形态（`import "lib.aura"` + `Color.Red`）同样坏，只是少一层：
> `aura_mod_lib::Color c = Color::Red;`（`Color` 未限定 ⇒ `'Color' was not declared`）。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（修 bug-149 时按主人要求「顺手测别名 import 的其它成员」实测发现）
- **归属**：与 bug-149 **不同根因** —— bug-149 是「别名命名空间成员作为**值**」的推断缺失
  （Sema 侧，`inferMemberAccess` 没有导入别名分支）；本缺陷是「**变体访问**的前缀是类型名」
  这条 CodeGen 路径从不认识跨模块前缀（Sema 侧本来就走通，只是 `inferMemberAccess` 的
  enum 变体分支只认 `object` 是**裸 Identifier**）。
- **为何 bug-149 不修它**：修 bug-149 时若在 Sema 里对「别名成员是类型名」直接报错
  （"cannot use type as a value"），会把这个**合法写法**判死 ⇒ 故意保持静默，
  单独立本缺陷。见 bug-149 §8.5 的边界说明。

## 2. 复现

探针（`scripts/_bug14x_probe/`，gitignored）：

```aura
// b149_enum_lib.aura
pub enum type Color = { Red, Green }
```

```aura
// b149_enum_alias.aura
import "b149_enum_lib.aura" as lib
fun main(io: Io) {
    let c: lib.Color = lib.Color.Red
    io.println("enumalias=ok")
}
```

```aura
// b149_enum_plain.aura（非别名对照）
import "b149_enum_lib.aura"
fun main(io: Io) {
    let c: Color = Color.Red
    io.println("enumplain=ok")
}
```

**实测（2026-12-12，`aurac -S` 后读产物）**：

```cpp
// b149_enum_alias ⇒ 别名形态
lib::Color c = lib->Color->Red;

// b149_enum_plain ⇒ 非别名形态
aura_mod_b149_enum_lib::Color c = Color::Red;
```

两者 `g++` 都编不过；`aurac` 的 Sema 阶段**零诊断**（EXIT=0），坏 C++ 完全由 g++ 兜底。

## 3. 根因方向（未定论）

- **Sema**：`SemAnalyzer::inferMemberAccess`（`src/Sema/Checker/ExprInferMisc.cpp:17-35`）
  的 enum 变体分支要求 `e.object` 是**裸 Identifier** 且其符号是 `TypeAlias` + `EnumSemType`。
  `lib.Color.Red` 的 `e.object` 是 `MemberAccess(lib.Color)` ⇒ 不进该分支 ⇒
  外层推断落到「enum 值没有成员」/静默路径，但**没有报错**（`lib.Color` 的推断是
  静默 `ErrorSemType`，而外层再 dynamic_cast 失败 ⇒ 也没报）。
- **CodeGen**：`e.enumVariantAccess` 标记从未被置位 ⇒ `genMemberAccess`
  （`src/CodeGen/ExprAccess.cpp:8-23`）的变体分支不命中 ⇒ 落到通用
  `obj + ("->"|".") + member`（`:113-121`）⇒ 逐层拼成 `lib->Color->Red`。
  非别名形态同理：`Color.Red` 的 object 是 Identifier `Color`，`inferMemberAccess` 里
  `symtab_.lookup("Color")` 命中导入的 TypeAlias + EnumSemType ⇒ **Sema 会置位标记**，
  但 `genMemberAccess` 的变体分支用的是 `safeName(id->name)`（裸名 `Color`）⇒ 缺
  `aura_mod_<mod>::` 前缀。
- **修复方向**（供后续批次）：Sema 让「类型名是跨模块限定形态」也能解析出 enum 类型
  并置位标记（连同"限定名前缀"一起带给 CodeGen），或让 CodeGen 的变体分支按
  `importedTypeCppName` / `importNsNames_` 补前缀。两条都要覆盖别名与非别名。

## 4. 影响范围

- 受影响：**所有**跨模块 enum 变体访问（别名 / 非别名），包括 `let c: lib.Color = lib.Color.Red`、
  实参位置、`match` 的比较对象等。
- 不受影响：本模块 enum 变体访问（`Color.Red`，`m3`/`m6b` 探针不变）；
  跨模块 enum **方法调用**（走 `inferMethodCall` 的 `declModule` 回退，CallInfer.cpp:817-829）。

## 5. 复现探针

- `scripts/_bug14x_probe/b149_enum_lib.aura` / `b149_enum_alias.aura` / `b149_enum_plain.aura`
  / `b149_enum_value.aura`（变体访问作为值）/ `b151_enum_typename_value.aura`（边界：类型名作为值）

---

## 8. 修复记录（2026-12-12，批 1）

### 8.1 根因（两层，与 §3 的推断一致）

| 层 | 位置 | 修复前 |
| :--- | :--- | :--- |
| **Sema** | `inferMemberAccess` 的 enum 变体分支 | 只认 `e.object` 是**裸 Identifier**（`symtab_.lookup(name)` → `TypeAlias` + `EnumSemType`）。`lib.Color.Red` 的 object 是 `MemberAccess(lib.Color)` ⇒ 不进分支 ⇒ `enumVariantAccess` **未置位**（返回静默 `ErrorSemType`）。 |
| **CodeGen** | `genMemberAccess` 的变体分支（`ExprAccess.cpp:16-23`） | 只处理 `object` 是 Identifier：`safeName(id->name) + "::" + enumVariantCppName(...)`。① 别名形态标记未置位 ⇒ 落到通用 `obj + "->" + member` ⇒ `lib->Color->Red`；② 非别名形态标记**已置位**（Sema 的裸 Identifier 分支能命中导入的 TypeAlias），但壳名用裸 `safeName` ⇒ `Color::Red` 缺 `aura_mod_lib::` 前缀。 |

### 8.2 改动（2 文件）

1. **`src/Sema/Checker/ExprInferMisc.cpp`**：enum 变体分支改为「先解析类型名，再统一查变体」：
   - ① 裸 Identifier（本模块 / **非别名** import）—— 既有路径不动；
   - ② **新增**二级路径：`e.object` 是 `MemberAccess(Identifier alias, 类型名)` 且
     `aliasSym->belongsToModule` 非空（导入别名，与 `inferMethodCall` 的 import 命名空间分支
     **同款判据**）⇒ `lookupGlobal(alias + "." + 类型名)` 命中 `TypeAlias` + `EnumSemType`
     ⇒ 置位外层 `enumVariantAccess` 并返回该 enum 类型（`clone()` 保留 `declModule`，
     所以 `let c: lib.Color = lib.Color.Red` 的赋值兼容性按名字身份成立）。
   - 未命中变体时统一报 `enum type 'X' has no variant 'Y'`（两种形态同一文案）。
2. **`src/CodeGen/ExprAccess.cpp`**：变体分支补两种拼法：
   - Identifier：壳名先查 `importedTypeCppName`（**非别名** import 的 `aura_mod_lib::Color`；
     本模块类型返回空串 ⇒ 逐字节不变），再拼 `::<Variant>`；
   - MemberAccess（别名）：`safeName(alias) + "::" + safeName(Type) + "::" + enumVariantCppName(Type, Variant)`
     ⇒ `lib::Color::Red`。合法性依据：`lib` 是 CodeGen 生成在 **.cpp** 顶部的
     `namespace lib = aura_mod_x;`，而变体访问只可能出现在函数体（impl 侧）。

     ⚠️ 不能反着来（让 CodeGen 自己判别名形态）：既有纪律是「**Sema 定夺语义、CodeGen 只读标记**」
     （E-1 / §4.4-⑪），纯名字判据在影子变量下会误判。

### 8.3 判据（全部实测，2026-12-12）

| 形态 | 期望 | 实测 |
| :--- | :--- | :--- |
| `let c: lib.Color = lib.Color.Red`（**别名**） | 编译通过 + 值正确 | ✅ `enumalias=true` |
| `let c: Color = Color.Red`（**非别名**） | 同上 | ✅ `enumplain=true` |
| `let c = lib.Color.Red`（变体访问**作为值**，无标注） | 同上 | ✅ `enumvalue=true,false`（Red 是自己、Green 不是） |
| 新增单测 | 产物断言 | ✅ `AliasedImportEnumVariantAccess`（`a::Color::Red`，不含 `a->Color`）、`NonAliasedImportEnumVariantAccess`（`aura_mod_modA::Color::Red`） |

### 8.4 边界（**未修**，如实记录）

- `let k = lib.Color`（**enum 类型名本身**作为值，不是变体访问）：单层 `MemberAccess`，
  object 是别名符号 ⇒ 走 bug-149 的那条「别名命名空间成员」分支，`lib.Color` 是 TypeAlias
  （非 Function）⇒ 保持静默 ⇒ 仍报 bug-123 的**列表**兜底文案。
  **为什么不在本缺陷里改**：`lib.Color` 作为**类型位置**（`let c: lib.Color`）完全合法，
  表达式位置要报错需要更细的判据（区分「类型位置 / 表达式位置」），属与 bug-149 §8.5
  同一议题的遗留，需单独设计（候选：`inferMemberAccess` 里对 TypeAlias 成员给出
  「类型名不能在值位置使用」的**专用文案**，但必须确认不误伤任何类型位置路径）。
  实测**无崩溃**、无坏 C++（只是文案误导）⇒ 不阻塞。

### 8.5 回归

`aura_tests` **2047/2047**（2043 + 本批 4 个新用例：151×2、153、155）；`used` 6/6；
产物 md5 **22/22**；`example/test.aura` md5 不变；`mfnv_*` 四探针不变；
跨模块 `m3`/`m5`/`m6b`/`mlegacy_b` 与旧编译器现场产物 **24/24 文件逐字节相同**（A/B 对照）。

---
**当前状态**：`2026-12-12` **已修复**（Sema 别名类型名二级路径 + CodeGen 双形态前缀；类型名作值作遗留）

---
type: bug_report
module: src/CodeGen（跨模块 enum 变体访问）
sub_module: 别名/非别名 import 的 enum 变体访问（`lib.Color.Red` / `Color.Red`）Sema 通过但产物是坏 C++
status:
  - pending_fix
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

# [ ] bug-151 —— 跨模块 enum 变体访问产物是坏 C++（`lib.Color.Red` → `lib->Color->Red`）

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

---
**当前状态**：`2026-12-12` 已登记，**pending_fix**（bug-149 批次只登记不修）

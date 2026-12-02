---
type: bug_report
module: parser
sub_module: DeclParser/TypeParams
status:
  - fixed
severity: high
discover_date: 2026-12-01
related_issues:
  - "[[feature-21-compile-time-metadata-system]]"
tags:
  - generics
  - type-params
  - where
  - spec-gap
---

# 【标题】隐式引入的类型参数未实现：返回类型里的自由 `T`/`U` 被当作普通类型名
[x] **规范 §5.6 明确区分「参数位引入」与「隐式引入」两种类型参数，但实现只做了前者**

> **一句话摘要**：`fun make_mapper() -> Mapper<T, U>`（括号里不声明 `<T, U>`，`T`/`U` 由返回类型"隐式引入"）——规范 §5.6 把这种形态当作**已有机制**在讨论检查时机，但当前实现里 `T`/`U` 不在任何类型参数表里，被类型解析器当成普通类型名去查符号表 ⇒ `error: undefined type 'T'` / `'U'`，**直接编译失败**。

## 1. 调研背景与发现

- **发现时间**：2026-12-01（feature-21 Phase 7 规划期，`out.md` 审查 + 主 Agent 实测）
- **触发场景**：核对规范 §5.7 例集时发现 `make_mapper` 例子按原样写**编不过**
- **规范依据**（三处，互相印证「隐式引入」是规范要求）：
  - `feature-21-compile-time-metadata-system.md:667`：「**实例化时**——**参数位引入的**：调用点推断出实参后检查；**隐式引入的**：返回的闭包被调用时检查。」⇒ 规范把「隐式引入的类型参数」当成**已存在**的机制在讨论
  - 同文件 `:620`：`where` 目标 = 「声明引入的**类型参数**」
  - 同文件 `:121`：「**泛型**：现有泛型规则不变；`where` **只约束、不引入**类型参数。」⇒ 引入是**别的机制**（即返回类型隐式引入），where 只是约束
- **§5.7 的实例**（`:693-696`）：
  ```aura
  type Mapper<T, U> = fun([T], fun(T) -> U) -> [U]
  fun make_mapper() -> Mapper<T, U>     ← 括号为空，T/U 应被隐式引入
  where { T impl Comparable }
  { ... }
  ```

## 2. 根因分析（Root Cause Analysis）

**实现只有两条类型参数来源，缺第三条**：

| 来源 | 实现 | 位置 |
| :-- | :-- | :-- |
| ① 显式尖括号 `fun f<T, U>(...)` | `parseOptionalTypeParams(decl->typeParams)` | `src/Parser/DeclParser.cpp:615`（调用点 `:346`、`:644`） |
| ② 形参位 `<T>`：`fun f(a: <T>)` | `decl->typeParams.push_back(...)` | `src/Parser/DeclParser.cpp:292` |
| ③ **返回类型里的自由类型变量（隐式引入）** | **不存在** | grep `collectTParams` / `collectTypeParams` / `implicitTParam` / `freeTypeVar` 在 `src/` **0 命中** |

⇒ 因为 `make_mapper` 既没写 `<T, U>`、形参也没有 `<T>`，`T`/`U` 从未进入 `typeParams`；而 `TypeResolver` 解析 `Mapper<T, U>` 的实参时按普通类型名查符号表 ⇒ 未定义。

## 3. 影响范围（Scope）

- **直接**：规范 §5.7 的 `make_mapper` 例**不可编译**；依赖它的「隐式引入 → 闭包被调用时检查」路径**无法实施**（这是 Phase 7 Q3 的前置卡点）。
- **间接**：任何「返回值是泛型闭包但括号不声明类型参数」的写法都会失败，例如 `fun factory() -> fun([T]) -> [T] { ... }`。
- **不受影响**：显式 `<T,U>`、形参位 `<T>` 两种写法；普通非泛型代码。

## 4. 实测复现矩阵（Validation Matrix）

| 用例 | 场景 | 预期（按规范） | 当前实际 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/f21_p7_q3_min.aura` | `fun h() -> T { }`（最小） | 若 T 无来源 ⇒ 报错（对照基线） | `error: undefined type 'T'` ×2 | ✅ 基线 |
| `scripts/f21_p7_q3_probe2.aura` | `type Mapper<A,B> = ...` + `fun make_mapper() -> Mapper<T, U>` | 通过（T/U 隐式引入） | `error: undefined type 'T'` `:4:29` + `'U'` `:4:32`（各报两次） | ❌ 复现 |
| `scripts/f21_p7_q3_explicit.aura` | 同例但写 `fun make_mapper<T, U>()` | 通过 | rc=0 | ✅ 对照 |

> ⚠️ **撞名假象**：若别名声明写成 `type Mapper<T, U>`（参数名与实参同名），`Mapper<T, U>` 会被**放行**（rc=0 假象）。复现本缺陷必须把别名参数名换成 `A/B`。

## 5. 修复方案（Fix Plan）

**方案 A（语义完整，推荐）**：在 `DeclParser` 解析完声明（类型参数 + 形参 + 返回类型）后，**扫描返回类型里的自由类型变量**（不在已声明 `typeParams` 中、且名字形如类型参数），按出现顺序追加到 `decl->typeParams`。
- 需要：`TypeExpr` 的自由变量遍历（`Type.h` 已有 `NamedType` 等结构）+ 与现有 `typeParams` 去重；
- 风险：可能把「拼写错误的类型名」误判成隐式类型参数 ⇒ 建议加限制（如：只接受**单大写字母开头的短名**？或只在声明**同时带 `where`** 时才允许隐式引入 —— 与规范 §5.6 的语境一致）。

**方案 B（收窄规范）**：规范 §5.7 改为 `fun make_mapper<T, U>()`（显式），并把 §5.6 的「隐式引入的」删除或标注为未实现。
- 代价：零实现成本；但丢失规范表达的语义。

**需主人裁定** A 还是 B（本笔记登记为 `pending_fix`，Phase 7 Q3 依赖此裁定）。

## 6. 关联与备注

- **与 feature-21 Phase 7 的关系**：Q3（隐式闭包约束检查）的**前置卡点**——本缺陷不修，Q3 的 B″ 路线无法验证（探针本身编不过）。
- **与 `where` 的关系**：`where` 只**约束**类型参数（规范 `:121`），**不引入**；引入是返回类型扫描的职责。两者不要混为一谈。
- **主 Agent 复核记录**：`grep collectTParams|collectTypeParams|implicitTParam|freeTypeVar src/` → 0 命中，确认管线缺失。

## 7. 修复记录

**修复日期**：2026-12-01
**改动文件**（仅 Parser + 测试）：
- `src/Parser/DeclParser.cpp`：新增匿名命名空间辅助 `isSingleUpperLetter` / `collectAndRewriteImplicitTypeParams`，新增成员 `Parser::collectImplicitTypeParams`；在 `parseFunDecl` / `parseMetaFunDecl`（`#fun`）的 where 子句解析之后、body 之前各调用一次。
- `src/Parser.h`：新增 `collectImplicitTypeParams` 私有声明。
- `test/parser/test_parser_decl.cpp`：新增 4 个 TEST（见下）。
- `test/parser/test_parser_hash.cpp`：新增 1 个 `#fun` 路径 TEST。

**判别规则实现（C1–C4）**：
- **C1 去重**：`std::find(out.begin(), out.end(), name) == out.end()` 才追加；`out` 即 `decl->typeParams`（显式 `<...>` / 形参位 `<T>` 已在其中）。
- **C2 无 where 不引入**：`if (!where || !returnType) return;`（`where` = `decl->where`，即 `decl->where` 非空才扫描），无 where 声明逐字保持旧行为。
- **C3 名字判别**：`isSingleUpperLetter`（单字符且 `'T' <= c <= 'Z'`）**或** `whereTargets.count(name)`（`where` 子句的 `items[].target` 集合）。`Ponit` 两者皆不命中 ⇒ 不追加、不改写，仍报 `undefined type 'Ponit'`。
- **C4 递归**：`collectAndRewriteImplicitTypeParams` 覆盖 `NamedType`（含 `typeArgs`）、`ListType`、`UnionType`、`RecordType`、`TupleTypeExpr`、`FunctionType`（形参 + 返回），按书写顺序先登记名字、再递归实参。命名空间限定名（`sync.Mutex`）不登记裸名。

**关键实现细节（超出简报字面、但为让其真正生效）**：命中 C3 的裸 `NamedType` 会被**改写为 `GenericTypeRef`**（保留 line/col），与显式 `<T>`、形参位 `<T>` 产出同一种 AST 表示。原因：Sema 的 `checkFunBody` 只从 `registerTypeGenerics`（`GenericTypeRef`）收集泛型名、**不读** `FunDecl::typeParams`；若只追加 `typeParams`，声明第 1 遍（DeclChecker）通过，但 body 检查第 2 遍仍报 `undefined type`（探针实测：只追加时 P1_where 仍各报 1 条 T/U）。改写后两遍均通过，且无需改动 `src/Sema/`。

**探针结果**（项目根，UCRT64 PATH 前置，`.\build\aurac.exe <src> --cpp <out> -S`）：

| # | 文件 | 命令结果 | 判定 |
| :-: | :-- | :-- | :-- |
| P1 | `scripts/f21_p7_q3_probe2.aura` | rc=1：`undefined type 'T'` ×2、`'U'` ×2 | ⚠️ 该文件**不含 `where` 子句**（与简报 §0 描述的形态不一致）；按 C2 不引入，**仍报 undefined 属预期**（C2 生效，未放宽） |
| P1' | `scripts/bug126_p1_where.aura`（§0 真形态，带 where） | rc=1：**undefined 全部消失**，仅剩 `function 'make_mapper' must return a value on all paths` | ✅ 隐式引入生效；rc=1 是既有漏 return 规则（body 无 return，返回类型非 None），与本缺陷无关 |
| P1-ok | `scripts/bug126_p1_ok.aura`（同形态，`throws` + `throw {...}` 结束） | **rc=0** | ✅ 隐式引入形态可完整编译 |
| P2 | `scripts/f21_p7_q3_min.aura`（无 where） | rc=1：`undefined type 'T'` ×2 | ✅ C2 生效 |
| P3 | `scripts/bug126_p3.aura`（`-> Ponit where {...}`） | rc=1：`undefined type 'Ponit'` ×2 | ✅ C3 生效（未静默放行） |
| P4 | `scripts/bug126_p4.aura`（`-> [T] where {...}`） | **rc=0** | ✅ C4 递归 `ListType` |
| P5 | `scripts/bug126_p5.aura`（`-> fun(T) -> U where {...}`） | rc=1：`codegen: internal: ... Trigger: closure own unbound generic` | ⚠️ 独立既有限制：同形态**无 where** 的 `scripts/_bug126_p5_nowhere.aura` 也报同一 gate 错误 ⇒ 与 bug-126 无关，未改 CodeGen（红线） |

**新增 TEST**：
- `ParserDecl.ImplicitTParamFromReturnType`：`Mapper<T,U>` + where ⇒ `typeParams == {T,U}`（顺序）、返回类型的两个实参均为 `GenericTypeRef`。
- `ParserDecl.NoImplicitTParamWithoutWhere`：无 where ⇒ `typeParams` 为空，实参仍是 `NamedType`。
- `ParserDecl.NoImplicitTParamForMisspelledType`：`-> Ponit where {...}` ⇒ `typeParams` 为空。
- `ParserDecl.ImplicitTParamOnWhereTarget`：多字母名出现在 where 目标里 ⇒ 允许引入。
- `ParserMeta.MetaFunImplicitTParamFromReturnType`：`#fun` 同款 ⇒ `{T,U}`。

**全量回归**：`.\test\build\aura_tests.exe` → **1825 tests, 1825 passed, 0 failed**（基线 1820 + 新增 5；无既有用例减少）。

**遗留（不在本缺陷红线内）**：
1. **方法（`MethodDecl`）路径未接入**：`MethodDecl` 无 `typeParams` 字段，且 `src/Sema/`、`src/AST/` 属禁改范围 ⇒ `fun (self Point) m() -> T where { T impl I }` 仍报 `undefined type 'T'`。如需支持，须另开缺陷（需给 `MethodDecl` 增字段并让 Sema 消费）。
2. P5 的 unbound generic 闭包 codegen gate 限制独立存在，需另案处理。

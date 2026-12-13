---
type: bug_report
module: src/Parser + src/CompileTime（元数据挂载前缀）
sub_module: 泛型 `#type` 的挂载前缀不接受显式类型实参
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 外审 B（批 7 简报）+ 批 7 实施
related_issues:
  - bug-190（同族后续：泛型元数据的约束校验整个没实现 —— 由本批实测发现，见 §5）
  - bug-51（同族：record 字面量 `Box<int>{...}` 的显式类型实参前瞻）
  - bug-157（同族：`#name {` 的两层判据）
tags:
  - parser
  - metadata
  - generic
---

# [x] bug-185 —— 泛型 `#type` 挂载前缀不接受显式类型实参

> **一句话摘要**：`#Container<int>{ value = 5 }` 报 `expected declaration (got "<")`。
> 根因是 `<...>` 后跟 `{` 时没有分派到元数据构造入口（两处前瞻都只认别的收尾 token）。
> 修复：复用 bug-51 的 `lookaheadTypeArgsBeforeRecord`（加一个偏移参数，**不造第二套前瞻**），
> 并在**语句位 + 声明前缀位两处**接上；另补实参个数校验。

## 1. 根因

`#Container<int>{` 的类型实参 `<int>` 后跟 `{`，而两个入口都把它当别的东西：

| 入口 | 位置 | 原判据 | 结果 |
| --- | --- | --- | --- |
| 语句位 `parseHashExpr` | `ExprParser.cpp:522` | `#IDENT <` ⇒ 一律 `parseHashCallAfterHash()` | 该函数前瞻要求 `>` 后跟 **`(`** ⇒ 不成立 ⇒ 按裸名返回、**不消费 `<`** |
| 声明前缀位 `parseMountPrefixes` | `DeclParser.cpp:217` | 同上 | 同上 |

于是 `<int>{ value = 5 }` 漏给声明解析器 ⇒ `expected declaration (got "<")`。

⚠️ **模块级的 `#Container<int>{...}` 走的是语句位 `parseHashExpr`，不是声明前缀位。**
（本批实测：只改 `DeclParser.cpp` 那处仍然报同一个错；两处都必须改。）
这是后面谁碰元数据语法都会踩的坑，**记住它**。

## 2. 修复

**AST**（`src/AST/Expr.h:122`）：`MetaConstructExpr` 加

```cpp
std::vector<std::unique_ptr<TypeExpr>> typeArgs;   // `#Container<int>` 的显式实参（可省略）
```
含 `clone()` 与 `print()`（`ASTPrinter.cpp`）处理。

**前瞻（关键：不造第二套）**：`lookaheadTypeArgsBeforeRecord` 加偏移参数

```cpp
bool lookaheadTypeArgsBeforeRecord(std::size_t ltOffset = 0) const;   // Parser.h:243
// 实现：size_t i = currentIdx_ + ltOffset + 1;   // ExprParser.cpp
```
- 既有调用点（record 字面量 `Box<int>{...}`）不传 ⇒ 偏移 0，行为不变
- 语句位/声明前缀位的 `currentIdx_` 指向 `#`，`<` 在 **+2** ⇒ 传 `ltOffset = 2`

| 落点 | 改动 |
| --- | --- |
| `ExprParser.cpp:522`（语句位） | `lookaheadTypeArgsBeforeRecord(2)` 成立 ⇒ `parseMetaConstructAfterHash()`；否则原 `parseHashCallAfterHash()` |
| `DeclParser.cpp:217`（声明前缀位） | 同款 |
| `DeclParser.cpp:241` `parseMetaConstructAfterHash` | 类型名后解析可选 `<...>`（调用方已前瞻确认，可放心消费） |

**个数校验**（`EvalPass.cpp` 的 `collectMounts`）：`typeArgs` 非空且个数 ≠ `typeParams.size()`
⇒ 报 `compile-time type 'X' expects N type argument(s), got M`。
非泛型 `#Tag<int>` 因 `typeParams` 为空 ⇒ 自然报 `expects 0`。

**遍历补全**：`AstWalk.h` 的 `MetaConstructExpr` 分支加 `visitTypeSlot`（否则泛型替换 /
限定名改写 / 深拷贝都会漏掉 `typeArgs`）；`ASTPrinter` 打印 `typeArg`。

## 3. 验收（stdout / 诊断原文）

| 探针 | 期望 | 实测 |
| --- | --- | --- |
| `u_b1_explicit`（`#Container<int>{ value = 5 }`） | 通过 | `1` ✅ |
| `u_b2_infer`（`#Container{ value = 5 }`） | 仍通过 | `1` ✅ |
| `u_b5_explicit_float`（`#Container<float>{ value = 1.5 }`） | 通过 | `2` ✅ |
| `u_b7_less_than`（`#N < 5` 裸名比较） | 行为不变 | `lt` / `3` ✅ |
| `u_b6_arity_bad`（`#Container<int, int>`） | 报个数不符 | `error: compile-time type 'Container' expects 1 type argument(s), got 2` ✅ |
| 约束不满足（`#Container<Bad>`） | ❌ 报约束错误 | **未实现** —— 见 §5 |

**全量回归**：md5 `pass=22 fail=0` / 单测 `2086 tests, 2086 passed, 0 failed` / used `ok=6 bad=0`。

## 4. 明确没做（业主批 7 裁定 (C) 的边界）

**约束校验**。裁定原文：「**不许只给显式路径加**——那就是你自己警告的『两条路径不一致』，比不做还糟。」

所以本批**只有**「`<...>` 解析 + 个数校验」，`#Container<int>` 与 `#Container{...}` 在
**约束层面完全一致**（都不校验）。

## 5. 遗留：泛型元数据的约束校验整个没实现（→ bug-190）

⚠️ **这是 bug-190 的素材，别丢。**

简报原假设「推断路径已经跑通了『推断 `<T>=int` → 实例化 → 约束校验 → 登记挂载表』」，
**实测证伪**。三条证据：

1. **代码注释自己写着不实例化**：`src/Sema/Checker/MetaMountChecker.cpp:324`
   ```cpp
   for (const auto& fld : rec.meta->fields) {
       // 泛型 T：本阶段不实例化 ⇒ 跳过（plan §4.7；审查 🔴-1 终审）
       ... isTypeParam ⇒ continue;
   ```
   对「字段类型是 typeParam」**直接 `continue` 跳过校验**。
2. **载体里没有 T 绑定**：`MetaTypeInfo`（`MetaRegistry.h:26`）只有
   `decl / modulePath / isPublic`；`Evaluator::evalMetaConstruct`（`Evaluator.cpp:266`）
   只用 `typeName` 找 info，从不把 T 实例化。
3. **决定性实验** `scripts/_ct2_probe/u_b4_constraint_probe.aura`：
   ```aura
   interface Named { name() -> string }
   #type Container<T> where { T impl Named } = { value: T }
   #Container{ value = 5 }          // int 不实现 Named
   ```
   ⇒ **编译通过并输出 `1`**。推断路径连约束都不校验。

**声明侧的接口名存在性**倒是校验的：把 `where { T impl ZzzNotAnInterface }` 放进
`#type` 会报 `error: unknown interface 'ZzzNotAnInterface' in 'where'`
（`scripts/_ct2_probe/u_b3_where_probe.aura`）。即**只查名字存在，不查实参满足**。

**bug-190 的正确修法**（留给后续批次）：
- 给 `MetaTypeInfo` 带上「泛型形参 → 实参类型」的绑定；
- 推断路径要能从字段值**推导出** T（现在没有）；
- 两条路径**汇到同一处**校验（`checkBound` 已有现成实现，见
  `MetaMountChecker.cpp:163`，但它服务的是 `#where` 的挂载目标，不是 `#type` 的泛型约束）。

## 6. 没碰的东西

- `#x < 5` 的裸名比较语义（两层前瞻都不成立即回落，逐字不变）
- `#f<int>(...)` 的编译期调用路径
- `example/`

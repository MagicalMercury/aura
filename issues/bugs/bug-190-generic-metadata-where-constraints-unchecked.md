---
type: bug_report
module: src/Sema/Checker（MetaMountChecker）+ src/Evaluator（evalMetaConstruct）+ MetaRegistry
sub_module: 泛型元数据 `#type X<T> where { T impl I }` 的约束**从不校验**（两条路径都不查）
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 批 7（bug-185）实测发现并留素材 → 2026-12-13 Lead 补建独立笔记
related_issues:
  - bug-185（同族：泛型元数据显式类型实参 `<int>` 的解析与个数校验 —— 该批只做了语法面）
  - bug-178（`#where` 挂载目标的约束校验；`checkBound` 已有实现但**没被这条路径调用**）
tags:
  - sema
  - compile-time
  - generic
  - metadata
  - feature-level
---

# [ ] bug-190 —— 泛型元数据的 `where` 约束从不校验

> **一句话摘要**：`#type Container<T> where { T impl Named } = { value: T }` 之后，
> **无论**写 `#Container<int>{ value = 5 }`（显式）还是 `#Container{ value = 5 }`（推断），
> 编译器都**不检查 `int` 是否实现 `Named`**，直接编译通过。
>
> 本质是 **feature 级**：整条「泛型元数据约束校验」链没实现（不是某处判定写错）。

## 1. 现象（实测，2026-12-13）

```aura
// scripts/_ct2_probe/u_b4_constraint_probe.aura
interface Named { name() -> string }

#type Container<T> where { T impl Named } = { value: T }

#Container{ value = 5 }     // int 不实现 Named ⇒ 应当报错
fun main(io: Io) { io.println(str(1)) }
```

实测：**编译通过，输出 `1`**。推断路径连约束都不查。

声明侧的**接口名存在性**倒是查的：`where { T impl ZzzNotAnInterface }` 会报
`error: unknown interface 'ZzzNotAnInterface' in 'where'`（`u_b3_where_probe.aura`）。
即「只查名字存在，不查实参满足」。

## 2. 三条证据（为什么说是「整条链没实现」）

1. **代码注释自己写着不实例化**（`src/Sema/Checker/MetaMountChecker.cpp:324`）：
   ```cpp
   for (const auto& fld : rec.meta->fields) {
       // 泛型 T：本阶段不实例化 ⇒ 跳过（plan §4.7；审查 🔴-1 终审）
       ... isTypeParam ⇒ continue;
   ```
   对「字段类型是 typeParam」直接 `continue` 跳过校验。
2. **载体里没有 T 绑定**：`MetaTypeInfo`（`MetaRegistry.h:26`）只有
   `decl / modulePath / isPublic`；`Evaluator::evalMetaConstruct`（`Evaluator.cpp:266`）
   只用 `typeName` 找 info，从不把 T 实例化。
3. **决定性实验**：上面 §1 的 `u_b4_constraint_probe.aura` 编译通过。

## 3. 影响范围

- 泛型 `#type` 的 `where` 子句**形同虚设**：用户以为写在契约里，实际零校验。
- 危险在于**静默通过**：不会给出「暂不支持」的诊断，用户完全无从得知约束没生效。
- 与 bug-185 的关系：bug-185 只补了 `<...>` 的**解析 + 个数校验**，所以
  `#Container<int>{...}` 与 `#Container{...}` 在**约束层面完全一致**（都不校验）。

## 4. 修复方向（留给后续批次）

必须**两条路径一起做**（否则又是一个「显式查、推断不查」的半截工程）：

1. 给 `MetaTypeInfo` 带上「泛型形参 → 实参类型」的绑定（`T` ↦ `int`）；
2. **显式路径**：`#Container<int>{...}` 的 `<int>` 填进绑定；
3. **推断路径**：从字段值**推导** T（现在完全没有这一步）；
4. 两条路径**汇到同一处**校验。`checkBound` 已有现成实现
   （`MetaMountChecker.cpp:163`），但它当前服务的是 `#where` 的**挂载目标**，不是 `#type`
   的泛型约束 —— 需要复用或抽出公共部件，别复制一份。

## 5. 验收标准（建议）

| 探针 | 期望 |
| :-- | :-- |
| `u_b4_constraint_probe`（`#Container{ value = 5 }`，int 不实现 Named） | **报错**，诊断含 `int` 与 `Named` |
| 显式版 `#Container<int>{ value = 5 }` | 同上（**同一处**诊断） |
| 反例：`#Container<ThingImplNamed>{...}` | 通过 |
| `u_b3_where_probe`（未知接口名） | 维持既有诊断 |
| bug-185 的探针 | 全部维持 |
| `aura_tests` | 2087/2087/0（若新增单测则同步更新基线） |

## 6. 备注

- 🔴 **注释引用已腐化**（2026-12-13 Lead 核实）：`MetaMountChecker.cpp:324` 写
  「plan §4.7；审查 🔴-1 终审」，但现存 `plan/` 下**没有任何**「泛型元数据不实例化」的 §4.7 ——
  `plan/feature-18-coroutine-error-semantics-and-metadata.md:498` 的 §4.7 是**协程 awaiter
  抛错约束（C-1/C-2/C-3）**，与泛型元数据完全无关。
  ⇒ 那条「终审」的原始出处**已不可考**。修本条前应从 git 历史找回原 plan 或**重新裁定**，
  **不能**因为「有终审」就默认这条 `continue` 仍成立。
- **已查证**（2026-12-13）：引入该注释的提交是 `40e74a5`（feature-21 Phase 4–5 收官），
  其配套 plan（`feature-21-phase4.md` / `phase5*.md`）从 git 历史取出后**均无**「泛型元数据
  不实例化」的 §4.7 —— 那些文件里的 §4.7 指的是另一份稿件（编译期类型边界）的行号。
  ⇒ 注释里的「§4.7」是**跨文档漂移后的失效引用**。
- **但措辞本身已给出定性**：注释写「**本阶段**不实例化」——这是**阶段性推迟**的表述，
  不是「永久不支持」的语义裁定。现在已过 Phase 4–5（P8 都已收官）⇒ 约束校验属于
  「该补的欠账」，正面实现**不与任何既有裁定冲突**。
- 本条不是 bug-185 的回归：修前修后**都不校验**，bug-185 只动了语法面。
- 「不实例化」这个 `continue` 是**有意的阶段性决定**（注释引用了 plan §4.7 与审查 🔴-1），
  所以修本条要先确认那条终审理由是否还成立 —— 若无冲突，按 §4 正面实现。

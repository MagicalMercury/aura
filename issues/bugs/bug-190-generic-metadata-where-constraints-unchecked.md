---
type: bug_report
module: src/Sema/Checker（MetaMountChecker）+ src/Evaluator（evalMetaConstruct）+ MetaRegistry
sub_module: 泛型元数据 `#type X<T> where { T impl I }` 的约束**从不校验**（两条路径都不查）
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 批 7（bug-185）实测发现并留素材 → 2026-12-13 Lead 补建独立笔记
fixed_date: 2026-12-13
fixed_by: 批 14（bug-190 修复批）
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

# [x] bug-190 —— 泛型元数据的 `where` 约束从不校验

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

---

## 7. 修复记录（2026-12-13，批 14）

### 7.1 需求依据（业主裁定「立刻做」）

- **§5.1 能挂在哪**（`plan/done/question.txt:258`）：有类型参数的声明包括 **`#type`**
  ⇒ `#type Container<T> where { ... }` 是**明确设计支持**的语法，不是非法写法。
- **§5.6 检查时机**（`:313`）：「**实例化时**——参数位引入的：调用点推断出实参后检查」
  ⇒ `#Container{...}` / `#Container<int>{...}` 就是 `#type` 的实例化点，**必须在那里检查**。
- 结论：本条是**补欠账**，不是新设计；`MetaMountChecker.cpp:324` 那句
  「本阶段不实例化」是**阶段性推迟**，与 §5.1/§5.6 不冲突（§6 已论证注释引用腐化）。

### 7.2 关键区分：`Decl::where`（AND）vs `mountWhere`（OR）

| 子句 | 载体 | 语义 | 消费者 |
| :-- | :-- | :-- | :-- |
| `where { T impl I }` | `Decl::where`（`Stmt.h:417`） | 约束**类型参数**（§5） | **本条新增**：`checkMetaTypeWhere` |
| `#where { fun, method }` | `MetaTypeDecl::mountWhere`（`Stmt.h:470`） | 约束**能贴到哪些声明类别**（§6.4） | 既有 `checkWhere` / `annotatorAllowsTarget` |

`MetaTypeDecl` 的注释（`Stmt.h:470`）自己写着「`where`（AND）继承自 `Decl`」—— 但修前
**没有任何代码读过** `Decl::where`。这就是静默失效的根因：载体在，消费者缺。

### 7.3 两条路径的绑定构造（缺一不可）

1. **显式路径** `#Container<int>{ value = 5 }`：
   实参在 `MetaConstructExpr::typeArgs`（bug-185 加的载体，`Expr.h:126`）；
   `MountRecord::at` 正是该前缀节点（`EvalPass.cpp:216` 的 `rec.at = mc`）⇒ Sema 侧
   `dynamic_cast<const MetaConstructExpr*>(rec.at)` 直接取到，按位置与 `decl->typeParams` 配对，
   每个 `resolveType(*te)` 成 `SemType`。
   ⇒ **不需要**改 `MetaTypeInfo` 或 `MountRecord`（bug-185 已把载体铺好）。
   ⚠️ 个数不匹配已由 bug-185 在 `EvalPass.cpp:197-204` 报过 ⇒ 只在**等长**时配对，不重复报。
2. **推断路径** `#Container{ value = 5 }`：
   遍历 `decl->fields`，字段类型是 `NamedType` 且名字 ∈ `typeParams` 的那一支
   （即 `MetaMountChecker.cpp:324` 现在 `continue` 的字段），用 `rec.field(name)` 的
   **已求值 `ct::Value`** 反推类型名，再 `resolveType(NamedType{名})` 成 `SemType`。
   显式优先：已由显式填过的 typeParam 不再被覆盖。
3. **汇合**：两条路径都填进同一个 `genericMap`，交给**既有** `evaluateWhere`
   （`SemAnalyzer.cpp:703`，§5.3 三界全形态 `impl I` / `by #f` / 多界包全部现成）
   ⇒ 没有另写一套校验。

### 7.4 「推不出就保守」的边界（简报 §4.b 要求写明）

**推断路径的覆盖面由 `ct::Value` 能携带的信息决定**，实测（源码 + 探针双重确认）：

| 形态 | 能否反推 | 原因 |
| :-- | :-: | :-- |
| 标量（`5` / `1.5` / `true` / `"s"` / `None`） | ✅ | `Value.kind` 足够 |
| **具名** record 字面量（`Thing{ v = 1 }`） | ✅ | `Evaluator::evalRecord`（`:578`）`v.s = e.typeName` |
| **匿名** record 字面量（`{ v = 1 }`） | ❌ | 同一行：`e.typeName` 为空 ⇒ `Value.s` 空（探针 `p11` 实测 rc=0） |
| enum 值（`Color.Red`） | ✅ | `evalMember`（`:608`）`v.s = id->name` |
| `List` / `Optional` / `Union`（`[1,2]`） | ❌ | 元素类型不可得（探针 `p10` 实测 rc=0） |
| `Code` 值 | ❌ | 哨兵 `\x1fcode`，无类型名 |

**为什么不能用 `Value::type`**（本次关键调研结论）：`ct::Value::type` 是
`std::shared_ptr<TypeInfo>`，只在**部分**求值路径被填（`Evaluator.cpp:570/585/610/687/…`）；
而字面量走 `evalExpr` 的**早退分支**（`:197-201`，`Value::makeInt` 等）⇒ `type` **恒为 nullptr**。
即便非空，`TypeInfo` 也不是 `SemType`，仍需二次转换 ⇒ 放弃。

推不出 ⇒ **静默放行**（宁漏勿误报），不放宽也不误报：`evaluateWhere` 对
「target 不在 map 里」本来就 `continue`（`:711`），所以 map 空/缺项天然安全。

### 7.5 实测踩到的两个坑（都已在实现里处置）

1. **Pack（多界包）重放会报多条**：`evaluateBound` 的 Pack 分支**不短路**
   （`:800` `ok = evaluateBound(sub,…) && ok`，逐个求值）⇒ 整包 `quiet=false` 重放时
   每个失败叶界各报一条（实测 `T : {impl Named, by #is_named}` 对 int 报 **2 条**）。
   处置：递归下潜到**第一个失败的叶界**再 `quiet=false` 重放 ⇒ 恰好一条（红线 #2）。
   `p9` 探针 + 单测 `B5GenericMetaWherePackReportsSingleDiagnostic` 锁死。
2. **未知接口名会叠加噪音**：`where { T impl ZzzNotAnInterface }` 时声明期已由
   `checkWhereTargets` 报 `unknown interface '…' in 'where'`；修后实例化点又补一条
   `'int' does not implement 'ZzzNotAnInterface'` ⇒ `u_b3_where_probe` 从 1 条变 **2 条**。
   处置：`checkMetaTypeWhere` 入口先扫界树，发现**未知接口名**就整体放行
   （判据复用 `isInterfaceName`，与 `checkWhereTargets` 同源）⇒ 维持既有 1 条。

### 7.6 验收（stdout 已留档于 `scripts/_tmp/b14/`）

| 探针 | 修前 | 修后 |
| :-- | :-- | :-- |
| `u_b4_constraint_probe`（推断，int !impl Named） | rc=0（静默放行） | **rc=1，1 条** `'int' does not implement 'Named' (required by 'where { T ... }')` |
| `p1_explicit_bad`（显式 `#Container<int>`） | — | **rc=1，1 条**，同文案 |
| `p3a_infer_record_reject`（推断，具名 `Thing{...}`） | — | **rc=1，1 条** `'Thing' does not implement 'Named'` |
| `p3b` / `p2`（满足约束，推断/显式） | — | rc=0 |
| `p7_by_pred_false` | — | **rc=1，1 条** `constraint 'by #is_named' returned false for 'int'` |
| `p9_multi_bound`（多界包两界都失败） | — | **rc=1，1 条**（不是 2 条） |
| `p12_arity_mismatch` | 1 条 arity | **仍 1 条**（不叠加约束诊断） |
| `u_b3_where_probe`（未知接口名） | 1 条 | **仍 1 条** |
| `p4` / `p5` / `p6`（无 where / 非泛型 / 只有 `#where`） | rc=0 | rc=0 |
| `p10` / `p11`（List / 匿名 record，推不出） | — | rc=0（边界） |

全量：`aura_tests` **2096/2096/0**（基线 2091 + 新增 5）；`used/1..6` **6/6**；
`xm` **114**；`u_l1_view_param` 105 / `b171_iface_direct` 11 / `u_l1_builtin_iface` 5 /
`ct_s_main` 9 / `ct181_gb_any_param_list` 21 / `u_l6_let_fn` 5 / `ct_h_any_return` 5；
`lead_md5_verify.py` **pass=17 fail=5**，5 条 `got` 逐字不变（零新增漂移）；
`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 未变。

### 7.7 遗留 / 边界

1. **只覆盖挂载点**（`MountTable` 记录）。`#const C = #Container{ value = 5 }`、
   `let x = #Container{...}` 这类**表达式位构造**（`Evaluator::evalMetaConstruct`，
   `Evaluator.cpp:266`）仍不校验 —— 那里没有 Sema 的类型系统（`resolveType`）可用。
2. **推断路径覆盖面**见 §7.4 表；`List` / 匿名 record / `Code` 静默放行。
3. **跨模块**：`typeArgs` / 字段值解析出的类型名若在**当前模块不可见**（`ErrorSemType`），
   直接放弃该项绑定（不误报），由既有 `undefined type` 诊断负责。
4. 诊断未附「实例化点具体类型」的补充说明（`evaluateBound` 既有文案已含类型名，够用）。
5. `MetaTypeInfo` **未加** T 绑定字段 —— 本批证明不需要：`MountRecord::at`
   已经携带 `typeArgs`，加字段反而是冗余状态（与 `EvalPass.cpp:190-195` 的
   「将来若实现实例化，应在 `MetaTypeInfo` 里带上 T 绑定」那句注释**偏差**：
   实现后发现 `rec.at` 就够，故未按该注释方案做）。

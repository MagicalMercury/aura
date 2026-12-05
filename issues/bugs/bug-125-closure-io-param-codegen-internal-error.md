---
type: bug_report
module: codegen
sub_module: ExprGen/StmtGen
status:
  - fixed
severity: medium
discover_date: 2026-12-01
related_issues:
  - "[[feature-21-compile-time-metadata-system]]"
tags:
  - codegen
  - closure
  - generic
  - annotator
---

# 【标题】闭包形参类型为 `Io` 时 CodeGen 报内部错误：`closure reached the removed old-path generator`
[x] **`fun (io2: Io) { }` 这类手写闭包直接触发 CodeGen 内部错误，与注解器无关**

> **一句话摘要**：任何**闭包（`fun` 表达式）**的形参类型如果写成具体外部类型（实测 `Io`），CodeGen 会落进已删除的 old-path 生成器并报 `codegen: internal: closure reached the removed old-path generator (feature-12 batch 3 · 5.2 收口). Trigger: closure own unbound generic.`。与 feature-21 Phase 6 无因果关系——**手写闭包就能复现**；但 Phase 6 的注解器织入会生成闭包，因此「织入到 `fun q(io: Io)` 这种目标」必然踩中。

## 1. 调研背景与发现
- **发现时间**：2026-12-01（feature-21 Phase 6 · P6-B2 实施批）
- **发现场景**：注解器织入探针 `#twice() fun ping(...)` 时，目标函数带 `io: Io` 形参 ⇒ 织入产物编译失败；随后用**与注解器完全无关的手写闭包**复现同一错误，确认为既有限制。
- **影响范围**：所有「闭包形参用具体外部类型」的场景；Phase 6 的注解器无法织入这类目标（绕法：目标形参只用 `int`/`string` 等已实测可用的类型）。

## 2. 根因分析（Root Cause Analysis）

- **触发点**：`CodeGenerator` 对闭包（`FunExpr`）走「old-path」生成器时，只要闭包**自身**的形参类型不是可擦除/可推导形态，就走到 `feature-12 batch 3 · 5.2` 收口时删掉的旧路径，并触发 `Trigger: closure own unbound generic` 的内部错误。
- **直接证据**：`fun main(io: Io) { let f = fun (io2: Io) { }; }` 单独成文件即可复现（不涉及任何 `#` 元数据），因此**不是** feature-21 引入的回归。
- **待查**：`Io` 是否只是「第一个被踩到的具体类型」，还是所有非标量类型都会触发（未穷举）。

## 3. 影响范围（Scope）
- **受影响**：闭包形参为具体外部类型（`Io` 已实测）；Phase 6 注解器织入带此类形参的目标函数。
- **不受影响**：闭包形参为 `int` / `string` 等标量（Phase 6 织入已实测通过）；无闭包的普通函数。

## 4. 实测复现矩阵（Validation Matrix）

| 用例 | 场景 | 预期 | 当前实际 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| `p6_b2_probe_io_closure_baseline.aura` | `fun main(io: Io) { let f = fun (io2: Io) { }; }` | 编译通过 | `error: codegen: internal: closure reached the removed old-path generator ... Trigger: closure own unbound generic.` | ❌ 复现 |
| `f21_p6_b2_probe1g.aura` | `#twice()` 织入 `fun ping()`（无 Io 形参） | 织入生效 | ✅ 两个 `__closure_N` 各含原体，`g++ -fsyntax-only` 干净 | ✅ |
| 织入到 `fun q(io: Io)` | 注解器 + Io 形参目标 | 织入生效 | 命中本缺陷 | ❌ 复现 |

## 5. 修复方案（Fix Plan）

- **方案 A（推荐，成本低）**：先把错误文案降级为**用户可读诊断**（如 `closure parameters must use scalar types ...`），并在 `READMEs/` 记录该限制；Phase 7 再补类型支持。
- **方案 B（治本）**：让闭包形参类型走与普通函数相同的类型处理路径，消除 `old-path generator` 兜底。
- 需与 `feature-12 batch 3 · 5.2` 的收口记录（`plan/` 或 `issues/features/feature-12-*`）核对当初删掉的是什么、为什么 `own unbound generic` 会漏。

## 6. 关联与备注
- **与 feature-21 的关系**：无关（Phase 6 只是更容易踩到）。Phase 6 的文档需注明「注解器织入的目标函数形参避免使用 `Io` 等具体外部类型（Phase 6 限制）」。
- **复现件**：`scripts/f21_p6_b2_probe_io_closure_baseline.aura`（git 忽略，仅本机留存）。
- **同类补充（2026-12-01，bug-126 修复期发现）**：返回**含自由类型变量**的函数类型也会命中同一 gate ——
  `fun r() -> fun(T) -> U where { T impl Comparable } { ... }` ⇒
  `error: codegen: internal: ... Trigger: closure own unbound generic`。
  对照：同形态**去掉 `where`** 也报同一错误 ⇒ **与本缺陷（bug-126）、与 `where` 无关**，是 `FuncSemType` 闭包泛型推导的共同缺口。两例应在同一修复中一并验证。
- **登记纪律**：本笔记由 P6-B2 复核时新增；`problem.txt` 已废弃，不写此处。

## 7. 修复记录

- 修复日期：2026-12-05（B4 批）
- 修复者：s6fix3-worker

### 7.1 根因（实测确认）

不是「闭包形参是具体外部类型」本身，而是 **`funcTypeHasOwnUnboundGeneric` 的泛型判据过宽**
（`src/CodeGen/ExprGen.cpp:131`，`scan` lambda 的 `GenericSemType` 分支）：

```cpp
if (g->resolvedName.empty() && g->name != "Iterator") {
    // 原判据：resolvedName 为空 ⇒ 视为「闭包自身未绑定泛型」
    return true;
}
```

`Io` / `Path` 在 `BuiltinRegistry` 里登记为 `BuiltinPrim::Other`、cppType 为
`aura_rt::Io` / `aura_rt::Path`（`BuiltinRegistry.h:272-273`），但 Sema 解析它们得到的是
**`GenericSemType{name="Io", resolvedName=""}`**（registry 提供 C++ 名、没有模板形参语义）
⇒ 被当作「闭包自身泛型」⇒ `useCallableObj = false`、`isFClosureDomain(...) = false`
⇒ 落到永久防御断言（`ExprClosure.cpp:707` 的 `removed old-path generator`）。

### 7.2 改动（1 处）

`src/CodeGen/ExprGen.cpp:141`：该分支内先查 `BuiltinRegistry::get().findType(g->name)`——
命中即**内置具体类型**（`Io` / `Path` / …），直接 `return false`（不是未绑定泛型）。
理由：模板形参名不可能与内置类型名同名；真正的未绑定泛型（`T`/`U` 等）不在 registry 里。
放在 `currentTParams_` / `defaultArgMaterializedTypes_` 判定之前，三者互不干扰。

### 7.3 验证（`.tmpout/b4/`）

| 探针 | 结果 |
|---|---|
| `p125_io_closure.aura`（`fun main(io: Io) { let f = fun (io2: Io) { }; }`） | 修前 aurac=1（internal error）；修后 **aurac=0 / g++=0 / run=0**；产物 `CallableObj<aura_rt::NoneType, aura_rt::Io>` + `__invoke(..., aura_rt::Io io2)` |
| `v125.aura`（同一闭包并 `f(io)` 调用） | aurac=0 / run=0 |
| `p125_annot.aura`（注解器 `#Twice()` 织入 `fun q(io: Io)`） | 修前必踩本缺陷；修后 **aurac=0 / g++=0 / run=0**（`void q(aura_rt::Io io)` 织入生效） |

- 单测：新增 `test/codegen/test_codegen_b4.cpp` 2 条（`B4ClosureIoParamGoesCallableObjPath` /
  `B4ClosurePathParamGoesCallableObjPath`，后者覆盖 `Path` 同类形态）。
- 全量：`aura_tests.exe` **1934 / 1934 passed**（标量形参闭包等既有形态零回归）。
- `example/` + `used/1..6` 全 0/0；`example/test.aura` md5 未变。

### 7.4 备注

- 笔记 §5 的「方案 A（改成明确诊断）」**未采用**——实测该形态可以正常纳入 CallableObj 新路径，
  不需要降级为限制说明。
- 本缺陷与 `GcViewSlot<Any>` 撤销（bug-127）无耦合：闭包捕获 Any 的槽走
  `anyValueVarNames_` → `_anys`/`_anyCnt`，不依赖该特化。


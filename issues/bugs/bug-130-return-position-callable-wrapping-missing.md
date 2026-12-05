---
type: bug_report
module: src/CodeGen（`genReturnStmt` 的 return 位函数值/Callable 包装缺失）
sub_module: 「返回函数值 / 返回 Callable」的 return 路径缺 erased 包装（3 例）：`return <具名函数>` 到 `fun(...)->...` 返回位、`return <具名函数>` 到 `Callable` 返回位、`let c: Callable = <返回具体签名函数值的调用>` 缺包装
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-04
discovered_by: feature-21 P8 s6-fix3 实施期实测（主 Agent 复核时确认探针存在）
related_issues:
  - "[[feature-21-compile-time-metadata-system]]"
  - bug-101
tags:
  - codegen
  - callable
  - return
  - bad-cpp
---

# [x] bug-130 —— return 位的函数值 / Callable 包装缺失（**4 形态**，本批全闭）

## 1. 现象

以下三形态在 feature-21 P8 s6-fix3 实测中产坏 C++ 或包装缺失（探针保留在 `.tmpout/s6fix3/`：`p_multi_concrete.aura`、`p_t66_shape.aura`、`p_t66_shape2.aura`）：

1. `return <具名函数>` 到 `fun(...)->...` 返回位：缺函数值→闭包/可调用对象的包装；
2. `return <具名函数>` 到 `Callable` 返回位：缺 erased 包装；
3. `let c: Callable = <返回具体签名函数值的调用>`：缺 erased 包装。

（与「let/赋值位」已修好的路径不对称：`genErasedInitValue` 只覆盖初始化/赋值位，return 位未进同一入口。）

## 2. 背景

s6-fix2/s6-fix3 修了：
- `let c: Callable = single`（具体签名）→ 已包装；
- `c = single`（赋值位）→ 已包装；
- 多态函数值 → 编译期拒绝（方案 B）。

但 **return 位**没有走 `genErasedInitValue` 的同一判定链，因此上述 3 形态仍缺包装。这是既有缺口（不是本阶段引入——阶段 6 之前 `Callable` 的 return 路径同样没有包装），只是本次收口时被探针撞出来。

## 3. 影响

- `fun make_erased() -> Callable { return single }` 这类写法产坏 C++ 或静默不包装；
- 与 `let`/赋值位的语义不一致（同一「函数值 → Callable」在不同位置行为不同）。

## 4. 修复方向

1. `genReturnStmt` 的「返回类型是 `CallableSemType` / 函数类型」分支接入 `genErasedInitValue`（与 let 位同源）；
2. 多态函数值（含自由泛型）在 return 位同样走 Sema 拒绝（`rejectPolymorphicCallableInit` 的判据可复用——这是 worker 建议的入口 3）；
3. 补 3 条测试（对应三形态），断言产物含 `make_erased` / `CallableObj` 包装且 g++ 通过。

> 注：形态 1 需要先确认「Aura 是否允许把具名函数直接 return 成函数类型」——若语义上不允许，则应改为**清晰编译错**而非补包装。

## 5. 修复记录

- 修复日期：2026-12-05（B3 批，主 Agent 把形态扩到 **4 个**）
- 修复者：s6fix3-worker
- 主 Agent 裁定：形态 1「Aura 允许把具名函数 return 成函数类型」⇒ **补包装**（与 let 位同语义），
  不是改为编译错；且要求「return 位与 let 位共用同一包装入口（`genErasedInitValue` /
  既有的 `__fnval_N` 生成器），不写第三份」。

### 5.1 四形态与落点

| # | 形态 | 落点 | 做法 |
|---|---|---|---|
| 1 | `return <具名函数>` → `fun(A) -> R` 返回位 | `src/CodeGen/StmtControl.cpp:186-198`（`genReturnStmt`，在 union/Optional/接口视图/RecordExpr/Any 分支之后、直返兜底之前） | `currentReturnCppType_` 以 `aura_rt::CallableObj<` 开头 ⇒ `genFnRefCallableObjValue(expr)` 包装（空串则落兜底） |
| 2 | `return <具名函数>` → `Callable` 返回位 | 同文件 `:200-210` | `currentReturnCppType_ == "aura_rt::CallableErased*"` 且 `expr.inferredType` 是 `FuncSemType` ⇒ `genErasedInitValue(expr, fst)` |
| 3 | `let c: Callable = <返回具体签名函数值的调用>` | `src/CodeGen/ExprClosureArgs.cpp:604-620`（`genErasedInitValue` 的 `CallableSemType` 分支内，functor kind4 判定**之后**） | `sig` 非空 + `init` 是 `CallExpr` ⇒ `genErasedWrap({kind=0, sig, expr=genExpr(init)})` |
| 4 | `let f: fun(A) -> R = <具名函数>` | `src/CodeGen/StmtLet.cpp:638`（let）/ `:970`（const） | 去掉 `genFnRefCallableObjValue` 调用的 `!decl.type` 守卫（标注位与无标注位共用同一入口） |

### 5.2 几处关键判据（为什么不会二次包装 / 不会误伤）

- **形态 1**：`genFnRefCallableObjValue` 只对「具名函数名 / 方法值 / 构造器名」返回包装 IIFE，
  对闭包字面量 / 函数值变量 / 普通调用返回空串 ⇒ 这些形态保持直返（它们本来就是
  `CallableObj<...>*` 值），**不会二次包装**。
- **形态 2**：`return c;`（Callable 变量）/ `return make_callable();`（返回 Callable 的调用）
  的 `inferredType` 是 `CallableSemType`（非 `FuncSemType`）⇒ 不命中 ⇒ 直返。
- **形态 3**：`sig` 来自 `decl.inferredType`（`CallableSemType.origins`，Sema 传播点 1）；
  `let c2: Callable = c1` 是 `Identifier`（拷贝语义）⇒ 不命中；返回 Callable 的调用其
  `CallableSemType` 不带 origins（`sig` 空）⇒ 不命中，均保持透传。
  ⚠️ 该分支必须排在 functor（`kind4`）判定之后：`Adder(10)` 也是 `CallExpr`，但
  `registeredTypes_` 命中堆 record ⇒ 已提前返回。
- **形态 4**：去掉守卫是安全的——`genFnRefCallableObjValue` 的入参形态判据见上。

### 5.3 验证

| 探针（`.tmpout/b3/`） | 修复前 | 修复后 |
|---|---|---|
| `p130_form1.aura`（返回位 fun） | aurac 0 / g++ **1**（`return single;`） | aurac 0 / g++ 0（`__fnval_0` + `return [&]() -> CallableObj<...>*`） |
| `p130_form2.aura`（返回位 Callable） | aurac 0 / g++ **1** | aurac 0 / g++ 0（`__fnval_0` → `make_erased`） |
| `p130_form3.aura`（`let c: Callable = make_single()`） | aurac 0 / g++ **1**（`Cannot convert CallableObj<...>* to CallableErased*`） | aurac 0 / g++ 0（`c_raw = [&]() -> CallableErased* {...}` 内含 `make_erased`） |
| `p130_form4.aura`（标注 let fun 值） | aurac 0 / g++ **1**（`f_raw = single;`） | aurac 0 / g++ 0（`__fnval_0`） |
| 行为验证 `v130_form1` | — | 运行 0，输出 `s2` |
| 行为验证 `v130_form2` | — | 运行 0，输出 `s3`（erased 包装后 `c(3)` 正确派发；⚠️ 调用点需标注返回类型：`let s: string = c(3)`，裸 `c(3);` 会被 Sema 的既有规则拒绝） |
| 行为验证 `v130_form3` | — | 运行 0，输出 `s2 1 ok`（`make_single` 签名 + 赋值 `c = b` 双签名派发） |
| 行为验证 `p130_form4` | — | 运行 0，输出 `s` |

- 单测：新增 `test/codegen/test_codegen_b3.cpp` 的 4 条（`B3ReturnNamedFnIntoFunReturnWrapped` /
  `B3ReturnNamedFnIntoCallableWrapped` / `B3LetCallableFromCallReturningFnValue` /
  `B3AnnotatedLetFunFromNamedFn`），断言两面：产物含 `__fnval_` / `make_erased` /
  `callable_sig_id("(int32_t)->aura_rt::GcString*")`，且**不含**裸透传（`return single;` /
  `c_raw = make_single();` / `= single;`）。
- 全量：`aura_tests.exe` **1930 tests / 1930 passed / 0 failed**（基线 1924 + 本批 6 条新增）。
- `example/`：`compile.cmd` rc=0、`test.exe` rc=0；`test.aura` md5 未变；`used/1..6` 全 0/0。

### 5.4 遗留（本批未纳入，原 §4.2）

- 多态函数值（含自由泛型，rank-2）在 **return 位** 的 Sema 拒绝：本批只做了包装的 4 形态；
  s6-fix3 的 `rejectPolymorphicCallableInit` 目前只覆盖 let/const/assign 位。若后续出现
  `fun f() -> Callable { return <多态函数值> }`，可能仍产坏 C++ —— 建议下一批按同一判据补
  return 位拒绝（或先建探针确认是否可达）。


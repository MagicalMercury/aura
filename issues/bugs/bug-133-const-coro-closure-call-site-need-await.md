---
type: bug_report
module: src/CodeGen（const 绑定的协程闭包调用点 needAwait 判定）
sub_module: `genConstStmt` 缺 `closureTaskVars_` 登记
status:
  - fixed
severity:
  - high
discover_date: 2026-12-06
discovered_by: feature-15 S2-4 修复 bug-132 后跑 g++ 语法检查暴露（第二层错误）
related_issues:
  - bug-132（同形态的声明类型缺陷，同批修复；两者缺一仍坏 C++）
  - feature-15（S2 线实施期间发现，与 S2 的改动无关，是既有缺陷）
tags:
  - codegen
  - closure
  - const-binding
  - coroutine
  - invalid-cpp
  - need-await
---

# [x] bug-133 —— `const` 绑定的协程闭包调用点缺 `co_await`（`closureTaskVars_` 未登记）

> **一句话摘要**：`const f: fun(int) -> string = fun(n: int) -> string { io.xxx() }`（协程闭包）
> 之后的 `f(1)` 调用点生成 `GcString* t = ...->invoke(...)`，而 `__invoke` 实际返回
> `aura_rt::task<GcString*>` ⇒ `cannot convert 'task<GcString*>' to 'GcString*'`。
> **同一形态的 `let` 是正确的**（`genLetStmt` 会登记 `closureTaskVars_`），只有 `const` 路径从不登记。

## 1. 调研背景与发现

- **发现时间**：2026-12-06，feature-15 S2-4。修复 bug-132（带标注 const 协程闭包的**声明类型**）后，
  对修复产物跑 `g++ -std=gnu++20 -fsyntax-only` 仍报错，追查发现是**调用点**的第二层缺陷。
- **触发场景**：`const` 绑定协程闭包（**带或不带**类型标注都会触发），随后在同一协程上下文里调用它。
- **影响范围**：凡「`const` 绑定协程闭包 + 调用」的代码。`let` 绑定不受影响。

## 2. 根因分析

### 2.1 两条路径的不对称

| 路径 | `closureTaskVars_`（needAwait 信号源）登记点 |
|---|---|
| `genLetStmt` | **有**：`StmtLet.cpp` 的 `if (cp.isCoroTask) closureTaskVars_.insert(safeName(decl.name));` |
| `genConstStmt` | **无**：全函数 0 处登记（`rg closureTaskVars_ src/CodeGen` 曾只有 `StmtLet.cpp:439` 一个写点） |

### 2.2 失效链

1. `const make = fun(n) { io.println(...) }` ⇒ `cp.isCoroTask = true`，但**不登记** `closureTaskVars_`；
2. 调用点 `make(1)` 的 `ExprCall` 用 `closureTaskVars_.contains(calleeName)` 判 needAwait ⇒ 不在集合 ⇒ 不包 `co_await`；
3. 生成 `aura_rt::GcString* t_raw = [&](auto&&...) -> auto { return _cb->invoke(...); }(1);`
   —— `invoke` 返回 `task<GcString*>` ⇒ **cannot convert**。

对照（`let` 正确形态）：`aura_rt::task<aura_rt::GcString*> t = [&](auto&&...) -> auto { ...invoke... }(1);`

## 3. 修复方案

`src/CodeGen/StmtLet.cpp` 的 `genConstStmt`，在 `genExpr` 生成 `init` 之后（`expectedTemplateArgs_.clear();` 之前）加入与 `genLetStmt` 对齐的登记：

```cpp
    // bug-133：const 绑定的协程闭包同样需要 needAwait 登记 —— 与 genLetStmt 对齐。
    if (cp.isCoroTask)
        closureTaskVars_.insert(safeName(decl.name));
```

> 只需 `isCoroTask`（task 形态闭包的 needAwait 信号）；`coroClosureNames_`（旧协程 lambda 的直呼排除）在 const 侧当前无消费形态，未一并登记，避免扩大行为面。

## 4. 复现矩阵

| 场景 | 预期（修复后） | 修复前实际 | 状态 |
|---|---|---|---|
| 带标注 `const make: fun(int) -> string = fun(n){ io.println(...) }` + 调用 | 声明 `CallableObj<task<GcString*>, int32_t>*`；调用点 `task<GcString*> t = ...` | 两层都坏（声明内层签名 + 调用点裸值） | ✅ 已修 |
| 无标注 `const make = fun(n){ io.println(...) }` + 调用 | 同上 | 声明正确、**调用点坏**（本缺陷） | ✅ 已修 |
| 同形态但用 `let` | 正确 | 正确 | ✅ 对照 |

## 5. 修复位置

- `src/CodeGen/StmtLet.cpp`（`genConstStmt` 内）。

## 6. 回归验证清单

- [x] `g++ -std=gnu++20 -fsyntax-only` 对修复产物 **rc=0**（修前报 `cannot convert 'task<GcString*>' to 'GcString*'`）
- [x] 带标注 const 用例绿 —— `CodeGen.S2_AnnotatedConstCoroClosure`
- [x] 无标注 const 用例绿 —— `CodeGen.S2_ConstClosureForm`
- [x] `let` 同形态仍绿 —— `CodeGen.S2_CoroClosureLetRooted`
- [x] `aura_tests` **1960 / 1960 / 0**
- [x] md5 基线 **12/12 PASS、零漂移**（12 键均不含该形态）
- [x] `example/used/1..6.aura` 6/6
- [x] `example/test.aura` md5 不变（`5f1760a5a360f4139d176434775abddd`）

## 7. 附加资源

- 报告来源：`scripts/f15_s2_4_brief.md` 实施过程
- 姊妹条款：`genLetStmt` 的 `closureTaskVars_` 登记（正确实现）
- 相关：`ExprCall.cpp` 的 needAwait 判据（`closureTaskVars_` + `coroClosureNames_` 两集合取或）

## 8. 修复记录（2026-12-06，feature-15 S2-4 同批）

### 8.1 改动

`src/CodeGen/StmtLet.cpp` `genConstStmt` 新增 4 行（登记）+ 3 行注释。

### 8.2 验证

- 探针产物（修复后）：`aura_rt::task<aura_rt::GcString*> t = [&](auto&&... _as) -> auto { auto* _cb0 = (make.get()); return _cb0->invoke(_cb0, static_cast<decltype(_as)>(_as)...); }(1);`
- `g++ -std=gnu++20 -fsyntax-only -I runtime <产物>`：**rc=0、NO_ERROR**（修前 1 处 cannot convert）。
- 全量：1960/1960/0；md5 12/12；verify exit 0；used/1..6 6/6；`test.aura` md5 未变。

### 8.3 过程教训

该缺陷**只有在修复 bug-132 之后才会暴露**——先是「声明类型不匹配」挡住了编译，挡住了第二层「调用点不匹配」。
**结论：修「类型串推导」类缺陷后，必须重新跑一次 `-fsyntax-only` 验证语义层，不能只对着产物文本看形态**；
文本断言（如单测里的 `EXPECT_CONTAINS`）通过 ≠ 产物可编译。

---

**当前状态**：`2026-12-06` **已修复并验收**（feature-15 S2-4 同批）。

---
type: bug_report
module: src/CodeGen（let/const 绑定的闭包根化类型推导）
sub_module: `genConstStmt` 缺「标注形态用 cppBase 定型」补偿
status:
  - fixed
severity:
  - high
discover_date: 2026-12-06
discovered_by: feature-15 S2-4 单测构造（`S2_CoroClosureLetRooted` 的 const 变体）
related_issues:
  - feature-15（S2 线实施期间发现，与 S2 的改动无关，是既有缺陷）
tags:
  - codegen
  - closure
  - const-binding
  - invalid-cpp
  - coroutine
---

# [x] bug-132 —— 带类型标注的 `const` 协程闭包生成内层签名，与 IIFE 返回类型不匹配（坏 C++）

> **一句话摘要**：`const f: fun(int) -> string = fun(v: int) -> string { ... }`（协程闭包 + 显式类型标注）
> 的声明类型被生成为 `CallableObj<GcString*, int32_t>*`（**内层签名**），而 IIFE 实际返回
> `CallableObj<task<GcString*>, int32_t>*` ⇒ 初始化类型不匹配，g++ 报 `cannot convert`。
> **同一形态的 `let` 是正确的**（`genLetStmt` 有补偿），只有 `const` 路径缺失。

## 1. 调研背景与发现

- **发现时间**：2026-12-06，feature-15 S2-4（为 `cp` 消费补单测）构造「带标注 const 协程闭包」用例时暴露。
- **触发场景**：给 const 绑定显式标注 `fun(...) -> T`，初始化器是协程闭包字面量。
- **影响范围**：凡「显式标注函数类型 + 初始化器为协程闭包字面量」的 `const` 绑定。
  `let` 绑定不受影响（有补偿）。

## 2. 根因分析

### 2.1 两条路径的不对称

| 路径 | 位置 | 是否有「标注形态也用 cppBase 定型」补偿 |
|---|---|---|
| `genLetStmt` | `StmtLet.cpp:754-766` | **有**，且在 `!decl.type` 守卫**之外** ⇒ 对带标注的 let 也生效 |
| `genConstStmt` | `StmtLet.cpp:979-1017` | **无**；整段类型推导被包在 `if (!decl.type && decl.inferredType && ...)` 内 ⇒ 带标注的 const 根本不进 |

### 2.2 失效链

1. 带标注时 `type` 由 `mapType(*decl.type)` 得到 ⇒ `FunctionType` 映射为**内层签名**
   `CallableObj<GcString*, int32_t>*`；
2. `init` 由 `genExpr` 生成协程闭包 IIFE ⇒ 实际类型 `CallableObj<aura_rt::task<GcString*>, int32_t>*`；
3. 生成 `CallableObj<GcString*, int32_t>* f_raw = <IIFE>;` ⇒ **cannot convert**。

`genLetStmt` 的补偿注释原文（`:756-761`）已把这件事说清楚：
> 协程闭包（`__invoke` 返回 `task<T>`）的根化类型必须与对象基类一致；标注形态 `mapType(FunctionType)`
> 产出的是内层签名（`CallableObj<R,A...>*`）——与 IIFE 实际返回类型 `CallableObj<task<R>,A...>*` 不匹配。

## 3. 修复方案

在 `genConstStmt` 的 `if (!decl.type …)` 块**结束之后**、`// GC 指针类型 const 变量` 分支**之前**，
加入与 `genLetStmt:759-766` 同款的补偿：

```cpp
    // bug-132：带类型标注的 const 协程闭包补偿 —— 与 genLetStmt 同款。
    // genConstStmt 原缺这段 ⇒ mapType(FunctionType) 产出内层签名
    // CallableObj<R,A...>*，而 IIFE 实际返回 CallableObj<task<R>,A...>* ⇒ cannot convert。
    if (cp.cppBaseIsCoro && !cp.cppBase.empty()
        && decl.initializer
        && dynamic_cast<const FuncSemType*>(decl.inferredType))
        type = cp.cppBase + "*";
```

> 位置锚点：`genConstStmt` 里 `if (!initIsOldLambda && !cp.isCoro && (...)) { ... }` 那个块的收尾 `}` 之后。

## 4. 复现矩阵

| 测试文件 | 场景 | 预期（修复后） | 当前实际（修复前） | 状态 |
|---|---|---|---|---|
| `const f: fun(int) -> string = fun(v: int) -> string { return "x" }`（协程闭包） | 带标注 const 协程闭包 | 声明类型 = `CallableObj<aura_rt::task<GcString*>, int32_t>*` | 内层签名 ⇒ `cannot convert` | ❌ |
| 同形态但用 `let` | 带标注 let 协程闭包 | 正确（有补偿） | 正确 | ✅ 对照 |
| `const f = fun(...) {...}`（无标注） | 无标注 const | 正确（走 `mapSemType` / `auto`） | 正确 | ✅ 对照 |

## 5. 修复位置

- `src/CodeGen/StmtLet.cpp`（`genConstStmt` 内，见 §3 的代码与锚点）。

## 6. 回归验证清单

- [x] 新增单测（带标注 const 协程闭包）绿 —— `CodeGen.S2_AnnotatedConstCoroClosure`
- [x] `let` 同形态仍绿（不得回归）—— `CodeGen.S2_CoroClosureLetRooted`
- [x] `aura_tests` 全绿 —— **1960 / 1960 / 0**
- [x] 产物 md5 基线 12/12（若有样本覆盖该形态 ⇒ 漂移属**预期修复**，需归因）—— **12/12 PASS、零漂移**（12 键均不含该形态）
- [x] `example/used/1..6.aura` 6/6
- [x] `example/test.aura` md5 不变（`5f1760a5a360f4139d176434775abddd`）

## 7. 附加资源

- 报告来源：`scripts/f15_s2_4_brief.md` 实施过程中的实测发现
- 姊妹条款：`genLetStmt:754-766`（正确实现，可直接对照）

## 8. 修复记录（2026-12-06，feature-15 S2-4 同批）

### 8.1 改动

`src/CodeGen/StmtLet.cpp` 的 `genConstStmt`，在 `if (!decl.type …) { … }` 块**收尾之后**、`// GC 指针类型 const 变量` 分支**之前**新增（+6 行）：

```cpp
    // bug-132：带类型标注的 const 协程闭包补偿 —— 与 genLetStmt 同款。
    // genConstStmt 原缺这段 ⇒ mapType(FunctionType) 产出内层签名
    // CallableObj<R,A...>*，而 IIFE 实际返回 CallableObj<task<R>,A...>* ⇒ cannot convert。
    if (cp.cppBaseIsCoro && !cp.cppBase.empty()
        && decl.initializer
        && dynamic_cast<const FuncSemType*>(decl.inferredType))
        type = cp.cppBase + "*";
```

与该修复**同批发现并修复**了更深一层的 **bug-133**（同一形态的调用点缺 `co_await`，`closureTaskVars_` 只在 `genLetStmt` 登记）——见 `issues/bugs/bug-133-const-coro-closure-call-site-need-await.md`。
两者缺一，该形态都仍是坏 C++（只修 bug-132 会从「声明类型不匹配」变成「调用点类型不匹配」）。

### 8.2 验证

- 探针 `const make: fun(int) -> string = fun(n: int) -> string { io.println("b"); return msg }`：
  - 修前产物：`const CallableObj<GcString*, int32_t>* make_raw = [&]() -> CallableObj<task<GcString*>, int32_t>* {...}`；
  - 修后产物：`const CallableObj<task<GcString*>, int32_t>* make_raw = [&]() -> CallableObj<task<GcString*>, int32_t>* {...}`。
- `g++ -std=gnu++20 -fsyntax-only -I runtime <产物>`：**修前 2 类 cannot convert ⇒ 修后 rc=0 无 error**。
- 单测：`CodeGen.S2_AnnotatedConstCoroClosure`（4 条断言：声明类型 task 基类 / 无内层签名 / 调用点 `task<>` / 无裸值定型）。
- 全量：**1960/1960/0**；md5 **12/12**；`verify.ps1` exit 0；`used/1..6` 6/6；`test.aura` md5 未变。

### 8.3 过程教训

该形态此前**从未被任何测试或 md5 基线覆盖**：12 个 md5 键、1953 条既有单测都不含「带标注 const + 协程闭包」。盲区成因是 `const` 路径长期只被「无标注」用例覆盖，而 `let` 侧有补偿、看起来「同形态已测」。**结论：`let` / `const` 两条绑定的类型推导必须各自有用例**，不能靠「同形态」推定。

---

**当前状态**：`2026-12-06` **已修复并验收**（feature-15 S2-4 同批）。

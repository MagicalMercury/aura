---
type: bug_report
module: src/CodeGen（协程闭包信号集合的生命周期）
sub_module: `closureTaskVars_` / `coroClosureNames_` 无函数级清理
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-09
discovered_by: feature-15 S4「注册表/计数成员不动复审」（B 项）
related_issues:
  - feature-15（S2 记录「已知遗留 2」曾登记此现象，S4 复审给出定性结论）
  - bug-133（同一对集合的**登记缺失**缺陷；本条是**清理缺失**，方向相反）
tags:
  - codegen
  - closure
  - coroutine
  - cross-function-state-leak
  - need-await
---

# [x] bug-134 —— `closureTaskVars_` / `coroClosureNames_` 无函数级清理（跨函数同名可误判）

> **一句话摘要**：`closureTaskVars_`（task 形态协程闭包名）与 `coroClosureNames_`（旧路径协程闭包名）
> 只增不删，且**不在 `clearVarTrackingState()` 里清空**。函数 A 里 `let d = <协程闭包>` 后，
> 函数 B 里同名的**普通变量/函数** `d` 会被误判为协程闭包 ⇒ 调用点错误生成 `co_await`/闭包值调用形态。

## 1. 调研背景与发现

- **发现时间**：2026-12-09，feature-15 **S4** 收尾批「B. 注册表/计数成员『不动』复审」。
- **历史痕迹**：feature-15 `§S2 已知遗留 2` 已记录「无函数级清理，跨函数同名变量理论上可误判」，
  但当时未定性（容忍 / 真风险）。S4 复审要求给出结论。
- **实测证据**（`grep` 全仓）：

  | 成员 | 写入点 | 清理点 |
  |---|---|---|
  | `closureTaskVars_`（`CodeGen.h:1387`） | `StmtLet.cpp:439`（`genLetStmt`）、`StmtLet.cpp:954`（`genConstStmt`） | **0** |
  | `coroClosureNames_`（`CodeGen.h:1325`） | `StmtLet.cpp:433`（`genLetStmt`） | **0** |

  `clearVarTrackingState()`（`DeclFun.cpp:14-22`）清 7 个集合
  （`valueTypeVarNames_` / `stringVarNames_` / `gcRootVarNames_` / `gcRootTypes_` /
  `viewRootVarNames_` / `viewRootTypes_` / `anyValueVarNames_`），**不含这两个**。

## 2. 根因分析

### 2.1 两个集合的语义

它们不是「当前作用域变量表」，而是**跨作用域的类型身份信号**：

| 成员 | 语义 | 消费点 |
|---|---|---|
| `closureTaskVars_` | `let/const` 绑定的 **CallableObj 新路径**协程闭包（`__invoke` 返回 `task<R>`） | `ExprCall.cpp:490`（needAwait）、`StmtLet.cpp:497`、`CoroDecide.cpp:235`、`StmtSpawn.cpp:342` |
| `coroClosureNames_` | **旧 lambda 路径**协程闭包名 | `ExprCall.cpp:489/716/786`（needAwait + `isFunValueCall` 排除）、`StmtLet.cpp:496`、`CoroDecide.cpp:236`、`StmtSpawn.cpp:342` |

### 2.2 为什么没有清理

`StmtLet.cpp:433-439` 的登记发生在「`let` 绑定的初始化器是闭包」时，其生命周期本应是**该 let 的作用域**。
但集合是 `CodeGenerator` 成员、按名字（`safeName(decl.name)`）索引，**没有配对 erase**——
块退出、函数结束都不清。设计上默认「同名变量在 Aura 里不会跨函数混淆形态」，这个假设**不成立**。

## 3. 触发条件与影响面

### 3.1 触发条件（两个都要满足）

1. **函数 A** 中有 `let d = <协程闭包>`（`d` 被登记进集合）；
2. **函数 B** 中也有名为 `d` 的标识符，且 `d` 在 B 里是**非协程**形态（普通函数名 / 普通委托值 / 普通变量）。

### 3.2 具体误判路径

| 消费点 | 误判后果 |
|---|---|
| `ExprCall.cpp:490`（`needAwait = isCoroCall && ...`） | 对 B 里的普通 `d(...)` 调用生成 `co_await d(...)`。**若 B 是协程** ⇒ g++ `'d' is not awaitable` 编译失败（**不静默**）；**若 B 非协程** ⇒ 走 bug-104 的 sync-drive 分支，生成非法 `_sync` 调用或坏 C++ |
| `ExprCall.cpp:716/786`（`isFunValueCall` 排除） | 普通函数 `d(...)` 被当成「闭包值调用」⇒ 生成 `(*d.get())(...)` 形态 ⇒ 坏 C++ |
| `StmtSpawn.cpp:342`（spawn 目标判定） | `spawn d(...)` 走「协程闭包」分支 ⇒ 产物形态错误 |
| `CoroDecide.cpp:235-236`（挂起点扫描） | 把 B 的整体判定成「含挂起点」⇒ 不该协程化的闭包被协程化 |

### 3.3 影响面评估

- **后果是编译期错误（坏 C++）**，不是静默错误码——用户会看到 g++ 报错，不会得到错误程序。
- **现有样本库未触发**：feature-15 S1→S3 全线 `md5 12/12` + `aura_tests 1960/1960` +
  `example/used/1..6` 全绿，说明现有单测/用例里没有「跨函数同名 + 形态不同」的组合。
- **真实代码里同名常见**（`f` / `g` / `d` / `handler`），因此这是**真实可触发的潜在缺陷**，
  只是缺少覆盖样本 ⇒ 归类为 **pending_fix / medium**（非 high：不会生成错误程序，且触发需特定组合）。

## 4. 建议修法（本批不修）

**方案 1（推荐，最小改动）**：在 `clearVarTrackingState()` 里补两行
```cpp
closureTaskVars_.clear();
coroClosureNames_.clear();
```
依据：这两个信号只在**当前函数体生成期**有意义（`needAwait` 判定、`isFunValueCall` 排除、
`CoroDecide` 的挂起点扫描都只作用于当前函数）；四个入口（`genFunDecl`/`genMethodDecl`/
`genConstructor`/`genInterfaceDecl`）在 `genBlock` 之前都有 `clearVarTrackingState()` 的调用点
或等价清理。

> ⚠️ 落地前须用**消融探针**验证：确认「函数 A 登记 → 函数 B 同名」确实能复现坏 C++，
> 而不是被其它守卫（如 `calleeName` 与 `declaredFunNames_` 的交叉判定）挡掉。
> `ExprCall.cpp:490` 的条件是 `!calleeName.empty() && closureTaskVars_.contains(calleeName)`，
> 而 `ExprCall.cpp:489` 的 `coroClosureNames_.contains(calleeExpr)` 用的是**表达式串**——
> 两者都是纯名字匹配，没有「该名字是否在当前函数声明过」的校验。

**方案 2（更彻底）**：把两个集合改成按作用域帧管理（`std::vector<std::set<...>>`，块进/出压弹）。
代价：4 个入口 + 块级 `genBlock` 都要改，超出「S4 不改行为」范围。

## 5. 复现草案（供后续修复批使用）

```aura
// 函数 A：登记 d 为协程闭包
fn a(io: Io) -> int {
    let d = fun(n: int) -> int { io.println("x"); return n; }   // 协程闭包（含 io）
    return 1;
}
// 函数 B：同名 d 是普通函数
fn d(n: int) -> int { return n + 1; }
fn b() -> int {
    return d(1);   // 期望：直接调用；可能误判为协程闭包 ⇒ co_await d(1) / (*d.get())(1)
}
```
判据：`aurac --cpp` 后 grep 产物中 `b()` 体内是否出现 `co_await d(` 或 `d.get()`。

## 6. 处置结论（S4 复审定性）

- **定性：真风险，登记 bug，本批不修**（S4 原则上不改行为）。
- **可容忍度**：现有样本全绿，且后果是编译期失败而非静默错误 ⇒ 不阻塞 S1–S4 收官。
- **清理时机建议**：与「块级作用域帧化」一并做（若走方案 2），或在下一轮 feature-15 延伸段处理。

---

## 8. 修复记录（2026-12-09）

### 8.1 修法（方案 1，最小改动）

`src/CodeGen/DeclFun.cpp` 的 `clearVarTrackingState()` 末尾补两行：

```cpp
    anyValueVarNames_.clear();   // D13：Any 变量名集合（函数级隔离）
    // bug-134：这两个集合同样是「当前函数体」作用域的类型身份信号
    // （needAwait 判定 / isFunValueCall 排除 / 挂起点扫描都只作用于当前函数），
    // 函数级隔离必须与上面 7 个集合一致，否则跨函数同名会误判形态。
    closureTaskVars_.clear();
    coroClosureNames_.clear();
```

**调用点澄清（实测，与派工单 1.1 的描述略有差异，以实测为准）**：
`clearVarTrackingState()` 的 5 个调用点是 `DeclFun.cpp:274`（`genFunDecl` 末尾）、`:677`（`genMethodDecl` 的**入口**清理，在方法体生成前）、
`:881`（`genMethodDecl` 末尾）、`:994`（`genConstructor` 末尾）、`DeclGen.cpp:368`（`genInterfaceDecl` 默认方法体末尾）。
**4 处是函数出口清理、1 处（`:677`）是入口清理**；`genFunExpr` / 闭包体生成路径**不调用**本函数
（`grep -rn 'clearVarTrackingState' src/` ⇒ 定义 1 + 声明 1 + 调用 5，无其它调用点）⇒ 补两行不会提前清掉
外层函数体内闭包体中登记的协程闭包。

**关于 `DeclFun.cpp:994`（ctor，派工单特别点名）**：该调用在 `genBlock`（`:991`）**之后**，是出口清理。
ctor 体内 `let d = 协程闭包` 的登记发生在 `genBlock` 期间，`clear` 在其后执行 ⇒ **登记不丢**；
补 clear 只是让 ctor 结束后不再残留，与其它入口行为一致。

### 8.2 探针与消融证据

探针：`example/used/_repro/bug-134/repro.aura`（保留作负例）

```aura
fun d(n: int) -> int { return n + 1; }
fun a(io: Io) -> int {
    let d = fun(n: int) -> int { io.println("x"); return n; };   // 登记协程闭包 d
    return 1;
}
fun b() -> int { return d(1); }          // 同名普通函数调用
fun main(io: Io) throws { io.println(str(b())); io.println(str(a(io))); }
```

**缺陷态（注释掉修复两行）**：产物 `int32_t b()` 体内
```cpp
return aura_rt::run_to_completion_value(d(1));
```
⇒ `aurac` 退出码 1（g++：`no matching function for call to 'run_to_completion_value(int32_t)'`）。

**修复态**：同一探针产物
```cpp
int32_t b() {
  aura_rt::FrameGuard _lsg_12(aura_rt::meta::symbolIndexAt(0u, 2u), 12u);
  return d(1);
}
```
grep 三判据：`run_to_completion_value(d(` = 0、`co_await d(` = 0、`d.get()` = 0；`g++ -fsyntax-only` ⇒ rc=0；
`aurac` 退出码 0。

> 注：`a()` 体内合法的 `d.get()` 形态不受影响（本轮只清理跨函数残留）。

### 8.3 单测转正

`test/codegen/test_codegen_closure.cpp` 末尾新增 **1 条 TEST**：

- `CodeGen.Bug134SameNameCoroClosureSignalDoesNotLeakAcrossFunctions`
- 断言：定位产物中 `int32_t b()` 起 300 字符片段，正向 `EXPECT_CONTAINS "return d(1);"`，
  反向 `EXPECT_NOT_CONTAINS` 三种误判形态（`run_to_completion_value(d(` / `co_await d(` / `d.get()`）。
- 只针对 b() 片段断言的原因：a() 体内合法的 `d.get()` 不应被误判为缺陷。

### 8.4 全量回归（原始输出）

| 步骤 | 原始结果 |
|---|---|
| `cmake --build build` | 零错误（`[1/3] Building DeclFun.cpp.obj` → `[2/3] Linking aurac.exe`） |
| `cmake --build test/build` | 零错误（`[13/14] Linking aura_tests.exe`） |
| `aura_tests` | `1961 tests, 1961 passed, 0 failed`（新增用例 `PASSED`） |
| `f15_md5_baseline.ps1` | **`12/12 PASS`**（无 DRIFT ⇒ 现有样本不依赖泄漏行为） |
| `verify.ps1` | H1/H2/H3/H4/H5/H6/H7/H10 八样本全 `VERDICT: GREEN`，`VERIFY_EXIT=0` |
| `example/used/1..6` | **6/6**：`used/1..6 : aurac=0 gpp=0 run=0`；产物 `*_gen.*` 已清理（无残留） |

### 8.5 结论

修复已闭环。`closureTaskVars_` / `coroClosureNames_` 现与其它 7 个集合同批函数级隔离，
跨函数同名不再误判形态。severity 保持 `medium`（后果是编译期坏 C++，非静默错误）。


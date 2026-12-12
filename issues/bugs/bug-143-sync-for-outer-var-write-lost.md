---
type: bug_report
module: src/CodeGen（sync for 的闭包捕获与写回）
sub_module: `sync for` 体内修改外层变量不生效
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-10
discovered_by: .test/perf_suite 的 bench_syncfor 输出异常（acc=0）
related_issues: []
tags:
  - codegen
  - sync
  - closure
  - capture
  - semantics
---

# [x] bug-143 —— `sync for` 体内修改外层变量不生效（结果为初始值）

> **一句话摘要**：`let acc = 0; sync for x in arr { acc = acc + x }` 执行后 `acc` 仍为 `0`，
> 两次 `sync for` 累加 1..8 的期望值 72 完全丢失。

## 1. 复现

```aura
fun bench_syncfor(io: Io) {
    let arr = [1, 2, 3, 4, 5, 6, 7, 8]
    let acc = 0
    sync for x in arr {
        acc = acc + x
    }
    sync for(max = 2) y in arr {
        acc = acc + y
    }
    io.println("[P12 syncfor] acc=" + str(acc))     // ← 实际输出 0；期望 72（或至少非 0）
}
```

实测输出：`[P12 syncfor] acc=0`（程序其余部分正常，`rc=0`）。

## 2. 可能原因（待定位，两种取向）

1. **按值捕获**：`sync for` 体被编译为任务/闭包，外层 `acc` 以**值**捕获 ⇒ 体内修改的是副本。
   - 若是设计如此，应在 Sema 拒绝（或明确文档），否则是**陷阱**。
2. **并发写回丢失**：多任务并发 `acc = acc + x` 是数据竞争，若最终写回被覆盖也可能得到 0
   （但两个循环都完全丢失、且结果恰好是初值 0，更像是捕获方式问题）。

需要看 `sync for` 的生成代码：外层变量是 `[&]` 引用捕获还是 `[=]` 值捕获，
以及是否有「写回外层」的收尾（如 `std::atomic` 或结果汇总）。

## 3. 影响

- 用户按串行直觉写 `sync for` 累加/计数会静默得到错误结果（**无诊断、无告警**）。
- `example/used/test_sync_for.aura` 只在体内 `println`，不修改外层变量 ⇒ 既有测试未覆盖此形态。

## 4. 建议

- 若「不支持修改外层变量」是设计：Sema 应对该写入报错或 warning。
- 若应当支持：生成代码需引用捕获 + 同步聚合（或要求用户用显式共享容器）。

## 5. 状态

`pending_fix`。复现件：`.test/perf_suite.aura` 的 `bench_syncfor`。

---

## 6. 修复记录（2026-12-11，提交 `d39dfe6`）

**修复方式（方案甲：止血为编译期诊断）**：新增 `SemAnalyzer::checkSyncForOuterValueWrite()`
（`src/Sema/Checker/StmtSync.cpp:753-838`），在 `checkBlock` 之后、`exitScope` 之前调用 ——
此时 body 局部已出作用域，`lookup()` 只可能命中外层变量，再叠 `innerDecls` 双保险。

诊断**只拦值类型外层写**，以下全部放行（实测确认，误伤比 bug 更糟）：
- 改 **record 字段** `box.v = ...` —— 指针按值传但指向同一堆对象，**写入真实生效**
- 改 GC 指针变量、只读外层 GC 变量
- 普通 `for` + 内层 `sync` 块
- 嵌套 `sync for` 改外层值 ⇒ **同样报错**（实测同样丢写）

诊断消息含三要素：外层+值类型（带实际类型名）／异步任务按值捕获故写入不回传／三条改法。

**同步改动**：`.test/perf_suite.aura` 的 `bench_syncfor` 原写法正是改外层值类型，
改为 record 字段累加 ⇒ 输出 `[P12 syncfor] acc=` 从 **0**（错）变为 **72**（正确）。

**验证**：`p143_syncfor` / `p143f_nested` 报 2 errors；`p143b2_record_only` 放行且 `box=10`；
`p143e_for_then_sync` 放行且 `acc=20`；`aura_tests` 2020 → **2023/2023/0**（新增 3 条
`SemaConcurrency.*`）；harness PASS=21；used 6/6。

**未做（方案乙，另立项）**：引用捕获 + 写回 + 并发同步。多任务并发写同一变量须先定义语义
（atomic / 每任务局部+归并 / 显式 reduce）；写回值若是指针需根化；写回时机须在 `wait_all` 之后。

**已知未覆盖（宁漏勿误）**：指针变量的重新绑定（`s = "x"`）同样会丢但本批放行；
`sync thread for` 未判定；嵌套赋值（`let x = (acc = 1)`）不扫。

---

## 9. Scheme B 放开（2026-12-12）—— 方案乙落地，限制解除

> **状态变化**：§6 的「方案甲 = 编译期拒绝」是**前置状态**（止血）；本节起该限制**解除** ——
> `sync for` 体内写外层**值类型**变量现在**真实传播**，不再报错。

### 9.1 根因与落点（三层，均实测）

| 层 | 位置 | 改动 |
| :--- | :--- | :--- |
| **Sema** | `src/Sema/Checker/StmtSync.cpp` `checkSyncForOuterValueWrite` | **不再 `error(...)`**，改为把变量名登记到 `SyncForStmt::refCaptureVars`（去重）。收集面/边界判据（值类型 = Prim 非 string + enum；只收**裸标识符**赋值目标；下潜嵌套 `sync for`；`sync thread for` 直接 return）**与方案甲逐条一致**，只是动作从「报错」变成「登记」 |
| **AST** | `src/AST/Stmt.h` `SyncForStmt` | 新增 `mutable std::vector<std::string> refCaptureVars;`（分析期写回，与 `TypeExpr::inferredType` 同款；`clone()` 一并复制） |
| **CodeGen** | `src/CodeGen/StmtSync.cpp` `genSyncForStmt`（**协程版**） | 形参由 `auto v` 改为 **`auto& v`**、实参由 `crossThreadGlobalArg(v)` 改为直接 `v` ⇒ 引用绑定外层变量本身，写真实传播。**线程版（`sync thread for`）与用户手写 `spawn` 的捕获分支一个字未动** |

产物前后（`p143_syncfor`）：

```cpp
// 修复前（方案甲）：编译期 error —— 根本到不了这里
// 方案甲之前（静默错值）：addTask([](auto x, auto acc) { acc = acc + x; }(x, acc));   ← 写丢
// 现在：
aura_rt::requireSync()->addTask([](auto x, auto& acc) -> aura_rt::task<void> {
    ...
    acc = (acc + x);
    ...
}(x, acc));
```

### 9.2 安全论证（两条，均实测）

1. **生命周期安全**：`sync for` 展开在 `sync { … }`（`requireSync()->addTask(...)` + 块尾
   `wait_all`）内 —— 块会等全部任务完成才退出（`READMEs/11-concurrency.md §11.1`）
   ⇒ 被引用捕获的外层局部变量在任务运行期间**始终有效**，不会悬垂。
2. **数据竞争是用户责任**：沿用 `READMEs/11-concurrency.md:372` 的既定约定（多任务共享可变
   状态必须用 `sync.Mutex` + `lock`，否则数据竞争），**不引入自动同步**。
   - `sync for` 的任务是**单线程协作式协程**：写同一累加器时，若两次赋值之间没有挂起点，
     实际结果**确定**（实测 `acc1=36` / `acc2=72` / 嵌套 `acc=66` 全精确）。
   - 一旦体内有挂起点或用 `sync thread for`（真线程），必须加锁。
   - 文档已写明：`READMEs/11-concurrency.md §11.1.2` 新增「捕获语义」小节。

### 9.3 探针逐个重判（原期望 → 新期望 → 实测）

| 探针 | 原期望（方案甲） | 新期望 | 实测 |
| :--- | :--- | :--- | :--- |
| `p143_syncfor` | **报错**（2 errors） | 通过，累加正确 | **`acc1=36` / `acc2=72`** ✅（1..8 和 36，两次累加 72） |
| `p143b2_record_only` | 通过（`box=10`） | 仍通过 | **`box=10`** ✅ |
| `p143b_value_vs_ptr` | **报错**（acc 值类型） | 通过，两者都正确 | **`acc=10 box=10`** ✅（1+2+3+4） |
| `p143c_break_continue` | **报错**（acc 值类型） | 仍**报错**，但改由 break/continue 规则拦 | **`error: 'continue' outside of loop`**（4 errors，**明确诊断**、非坏 C++）✅ |
| `p143e_for_then_sync` | 通过（`acc=20`） | 仍通过 | **`acc=20`** ✅ |
| `p143f_nested` | **报错**（嵌套外层写） | 通过，累加正确 | **`acc=66`** ✅（(1+10)+(1+20)+(2+10)+(2+20)） |

### 9.4 新能力判据

| 探针 | 结果 |
| :--- | :--- |
| `schemeb2_serial_main`（`sync for(max = 1)` 串行化写外层 int） | **`total=45`**（0..9 和，精确）✅ |
| `schemeb2_spawn_record`（**用户手写 spawn** 内写 record 字段 —— 正控 B） | **`spawn_box_v=6`** ✅ |
| `schemeb2_spawn_value`（**用户手写 spawn** 内读外层 int —— 正控 A） | **`spawn_read_acc=7`** ✅（仍是按值快照） |
| 手写 spawn 负例：`spawn (acc: int) { acc = acc + 1 }` | **`error[E015]: cannot reassign to const binding 'acc'`** —— spawn 形参是 const 绑定，本批**未改**这一语义 ✅ |

### 9.5 残留清单（2026-12-12 结清：②⑤ 经 Lead 裁定为设计如此，①③ 改为明确诊断，④ 已修）

1. **`sync thread for`（真线程）** —— **改为明确诊断**（原状是 Sema 对 `stmt.isThread` 直接
   return，**不报错、不登记** ⇒ **静默丢写**，比 bug-143 修复前更糟）。
   - 为什么不做引用捕获（已查清）：
     a) 线程版展开是 `_stx.submit([var, _sp_cap_x]() mutable {…})` —— **lambda 按值捕获**
        （不是形参），要真引用得改捕获项为 `&x`；
     b) 更硬的墙在 G4：`FrameSlot` 是**值持有型**
        （`runtime/gc/frame_slot.h:68` `FrameSlot(frame, T value) : value_(value)`，登记 `&value_`
        而**非**目标地址）⇒ 体内按原名再建帧槽只会拿到副本，引用绑不出去；
        G4 把体内变量名渲染成 `<name>.get()`（同一对象），要真引用必须**另起一套变量名渲染契约**，
        并重新论证根集可见性 ⇒ 超出本批范围。
   - 现状诊断：`assignment to 'acc' inside 'sync thread for' does not propagate: thread bodies
     capture outer variables by value; use a record field (obj.field = ...) or a
     sync.Mutex-protected container instead`
   - 探针 `p143_thread_for_write`：**明确报错**（不再是静默 `acc=0`）。
2. **`sync for` 体内的 `break` / `continue`** —— 仍报编译期错误
   （`'continue' outside of loop` / `cannot break out of sync for block`）：任务边界不可跨出，
   与 `sync` 块同款。**不是**静默丢写。**（Lead 裁定：设计如此，不改）**
3. **指针变量的重新绑定**（`s = "x"` 中 `s: string`）—— **改为明确诊断**（原状静默丢写）。
   - 白名单仍只含 `Prim 非 string` + `enum`；非白名单类型（string / record / list / optional /
     函数 / 视图）的**裸写**一律报错，理由同 ①（`FrameSlot` 值持有 + G4 名字渲染契约）。
   - 现状诊断：`assignment to 's' inside 'sync for' cannot propagate: 's' is captured by value
     (reference type); assign to a record field (obj.field = ...) or to a local variable instead`
   - 探针 `p143_string_rebind`：修复前 `s=init`（静默）；现在**明确报错**。
   - ✅ **不受影响**：record **字段**写（`box.v = ...`，经指针改同一堆对象，实测 `box=10`）、
     只读外层 GC 指针变量（无写入 ⇒ 无诊断）。
4. **嵌套赋值形态**（`let x = (acc = 1)`）—— **已修复**。
   - 根因：收集器是 Stmt-only，只判 `ExprStmt` 的顶层表达式是否恰为 `AssignExpr` ⇒
     表达式位置的 `AssignExpr`（`let y = (acc = …)`、`foo(acc = …)`、`if (acc = …)`、
     `return (acc = …)`）全部漏登记。
   - 修法：新增 `NestedAssignInExprCollector`（`ExprWalker`，逐节点下潜；只收集 `Identifier`
     target、并下潜右值里的嵌套赋值），所有含表达式的语句（`ExprStmt` / `LetDecl` / `ConstDecl` /
     `ReturnStmt` / `ThrowStmt` / `IfStmt` 条件 / `WhileStmt` 条件 / `ForStmt`·`SyncForStmt`
     的 iterable / `MatchStmt` 的 scrutinee 与 case 体）统一走它。
     ⚠️ 语句位置的 `visit(AssignExpr)` 已删 —— 现在只有**一份**判据。
   - A/B 实测（`p143_expr_assign`，`max=1`）：
     修复前 `y=1/2/3, acc=0` ⇒ 修复后 `y=1/3/6, **acc=6**`；
     第二形态 `p143_expr_assign2`（`take(acc = acc + x)`）同样 `**acc=6**`。
5. **`let` 重声明遮蔽**：body 内同名声明已被 `DeclaredNameCollector` 排除 ⇒ 正确归为局部。
   **（Lead 裁定：正确行为，不改）**

### 9.6 回归（2026-12-12 结清批实测）

- `aura_tests` **2056 / 2056 / 0**（新增 3 条：`SemaConcurrency.SyncForExprPositionOuterValueWriteIsRegistered`、
  `SyncForStringRebindReportsDiagnostic`、`SyncThreadForOuterWriteReportsDiagnostic`）
- `used/1..6` **6/6**（含 `5.aura` 的 for-in channel inside spawn）
- 产物 md5 基线 **22 / 22** 不变（**未更新 `baseline.json`**）；跨模块 `m3`/`m5`/`m6b`/`mlegacy_b`
  与 22 项产品合计 **46 / 46 文件零漂移**
- `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变
- 探针精确值全对：`p143_expr_assign`=`acc=6`、`p143_expr_assign2`=`acc=6`、`p143_syncfor`=`acc1=36/acc2=72`、
  `p143f_nested`=`acc=66`、`p143b_value_vs_ptr`=`acc=10 box=10`、`p143e_for_then_sync`=`acc=20`、
  `p143b2_record_only`=`box=10`、`p143c` 仍明确报错、`p143_string_rebind` 与 `p143_thread_for_write`
  分别给出上述明确诊断
- **用户手写 spawn 零影响**：`git status` 不含 `StmtSpawn.cpp`；两个 spawn 正控 + E015 负例照常
- 差分 harness 已按主人裁定删除，不再作为判据

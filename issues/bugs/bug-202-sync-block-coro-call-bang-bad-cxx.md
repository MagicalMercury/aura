---
type: bug_report
module: src/CodeGen（sync 块内协程调用带 `!` 的表达式生成）
sub_module: `sync { let r = coroFn(io)! }` ⇒ 生成 `int32_t r = <IIFE 返回 task<int>>`，坏 C++
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-14
discovered_by: Lead（协程错误 catch 落点矩阵探针的 C1 形态）
related_issues:
  - bug-99（同族：sync 块内协程调用的 lazy task 被丢弃）
  - bug-201（同批发现：try 包 spawn 的 catch 静默失效）
  - feature-19（io 并行化 / lazy task 语义）
tags:
  - codegen
  - coroutine
  - sync
  - cxx-compile-fail
---

# [x] bug-202 —— sync 块内协程调用加 `!`：生成把 `task<int>` 赋给 `int32_t` 的坏 C++

> **一句话摘要**：`try { sync { let r = coroFn(io)! } } catch` 这个**最自然的「协程调用点兜错」
> 写法**，`aurac rc=0`（Sema 零诊断）但产物 g++ 直接编译不过。
> **修复（批 F5，2026-12-15）**：`genErrorPropagation` 对 `!` 的直接 CallExpr/MethodCallExpr
> 操作数置 `forceCoroAwaitOnErrorProp_` ⇒ sync 块内该协程调用不再走「延迟成隐式 future」，
> 而是调用点立即 `co_await`（`int32_t r = co_await [&]() -> auto { ... }();`）。

## 1. 现象（实测，2026-12-14）

```aura
// scripts/_tmp/probe_catch/p.aura（testC）
fun coroRisky(io: Io) throws -> int {
    io.println("  [coroRisky] enter")
    throw { kind = "boom", message = "coro failed" }
}

fun testC(io: Io) {
    try {
        sync {
            let r = coroRisky(io)!
            io.println("C: got " + str(r))
        }
    } catch (e) {
        io.println("C: caught " + e.message)
    }
}
```

`aurac rc=1`（CodeGen 成功、g++ 失败）：

```
p.cpp: In function 'aura_rt::task<void> testC(aura_rt::Io)':
p.cpp:296:4: error: cannot convert 'aura_rt::task<int>' to 'int32_t' {aka 'int'} in initialization
  287 |             int32_t r = [&]() -> auto {
      |                         ~~~~~~~~~~~~~~~
  ...
  292 |     return coroRisky(_a12_0);
      |     ~~~~~~~~~~~~~~~~~~~~~~~~~
  296 |   }();
      |   ~^
      |    |
      |    aura_rt::task<int>
```

即生成形态为 `int32_t r = <IIFE>();`，而 IIFE 的 `auto` 推导出 `aura_rt::task<int>`
（**没有 `co_await`**）⇒ 类型不匹配。

## 2. 最小对照（实测，四格只差一个维度）

| # | 形态 | 结果 |
| :-- | :-- | :-- |
| ① | sync 块内 `let r = plainThrows(io)!`（被调方**非协程**） | ✅ rc=0，输出 `P4: caught plain failed` |
| ② | sync 块内 `let r = coroRisky(io)`（协程，**不带** `!`） | ✅ rc=0，输出 `C1a: caught coro failed` |
| ③ | sync 块内 `let r = coroRisky(io)!`（协程 + `!`） | ❌ **g++ 崩**（本条） |
| ④ | sync **块外** `let r = coroRisky(io)!`（协程 + `!`） | ✅ rc=0，输出 `C2: caught coro failed` |

⇒ 触发条件是 **sync 块内 × 协程目标 × `!` × 赋值** 四者同时成立。

## 3. 根因（初步，待修复批深挖）

`!` 让该表达式走「可能抛 → 需要 GC 根化包装」的路径，生成 `[&]() -> auto { … return callee(args); }()`
（形如 `genGcRootedArgs` / IIFE 物化）。该路径**只做了实参根化，没有把返回值按协程调用接上 `co_await`**
⇒ `auto` 推导为 `task<T>`。

对照 ②：不带 `!` 时走 `insideSyncBlock` 的隐式 future 登记路径（`registerFutureForDrive`），
生成的是 `auto r = coroRisky(...)` + 块尾驱动，形态正确。

**待确认**：IIFE 包装是 `src/CodeGen/StmtGen.cpp` 的 let 绑定路径还是 `ExprCall` 的根化路径；
以及 `!` 的降级是否应跳过 IIFE（协程调用本就返回可等待值，不需要「先物化实参再调用」的包装）。

## 4. 影响

这是「**协程调用点兜错**」的标准写法之一（C2 在 sync 外可行，但在 sync 块内 —— 即
多任务并行场景 —— 不可用）。用户只能退化为：
- 在 spawn 任务体内 try（bug-201 §4 的 B 形态），或
- 把 `!` 去掉、改用外层 catch（②）。

## 5. 修法方向（建议）

> **已按方向 1 落地（批 F5）—— 实际改动/验收见 §8。**

1. **CodeGen 修复**（首选）：协程调用的 `!` 不应改变调用形态 —— 让 IIFE 分支在
   `isCoroCall` 时返回 `co_await callee(args)`，或直接跳过 IIFE。
2. **Sema 兜底**（若 CodeGen 一时难以收敛）：至少不应 `rc=0` 产出坏 C++；
   按同族惯例应在 CodeGen 前报错。

⚠️ 必须补单测：`sync` 块内 `let x = coroFn(arg)!` 的**生成文本断言**
（`compileSource` 只看文本，能锁住 `co_await` 是否在）。

## 6. 备注

- 发现场景同 bug-201：回答主人「协程错误在哪里 catch」时，C 形态第一版就撞上编译失败。
- **不是** bug-99 的回归：bug-99 是「裸调用语句被丢弃」，本条是「绑定到 let + `!`」。

## 8. 修复记录（批 F5，2026-12-15）

### 8.1 改动

| 文件:行 | 改动 |
| :-- | :-- |
| `src/CodeGen/CodeGen.h:2011`（`awaitHoistCounter_` 后） | 新增 `bool forceCoroAwaitOnErrorProp_ = false;`（`!` 直接操作数锁定立即 co_await 的窗口标志）。 |
| `src/CodeGen/ExprAccess.cpp`（`genErrorPropagation`） | 若 `e.expr` 是直接 `CallExpr`/`MethodCallExpr`：save/restore 地置 `forceCoroAwaitOnErrorProp_ = true` 再 `genExpr`；不波及实参内其它调用。 |
| `src/CodeGen/ExprCall.cpp:578`（`needAwait`） | `needAwait = isCoroCall && (!isDeferredCoroutineCall(c) || forceCoroAwaitOnErrorProp_)` ⇒ sync 块内 `!` 直接协程调用也生成 co_await。 |
| `src/CodeGen/ExprMethodCall.cpp:538`（`deferredBySyncBlock`） | 条件追加 `&& !forceCoroAwaitOnErrorProp_` ⇒ 协程方法形态同口径（Io 异步/channel 仍不延迟，不受影响）。 |
| 单测 `test/codegen/test_codegen_coro.cpp` | 新增 `CodeGen.SyncBlockCoroCallBangAwaits`：断言生成 `int32_t r = co_await `、且不是 `int32_t r = [&]`（锁 co_await 在）。 |
| 文档 `READMEs/11-concurrency.md` | 仅 bug-201/9.8 处更新；本项不影响既有 doc 描述。 |

### 8.2 实测

- 修前（`scripts/_tmp/b26/f5_b202a.aura`，与 bug 报告 p.aura 同形）：`aurac rc=1`，
  g++ `cannot convert 'aura_rt::task<int>' to 'int32_t'`，生成
  `int32_t r = [&]() -> auto { ... return coroRisky(_a1_0); }();`。
- 修后：编译通过、运行 `C: caught coro failed` / `C: after` / `done`（exit 0）；
  生成码 `f5_b202a.cpp:114` = `int32_t r = co_await [&]() -> auto {`。
- 反控：sync 块内不带 `!` 的隐式 future 语义、块外 `coro(io)!`、Io 异步方法/channel 的
  co_await 均未改（ExprCall 只读 force 标志；ExprMethodCall 对非用户协程/ channel 的
  `deferredBySyncBlock` 恒 false 不受影响）。

### 8.3 filter

`CodeGen` 377/0、`SemaSpawn` 42/0、`SemaFunctions` 55/0；整类 `aura_tests_sema.exe` 876/0、
`aura_tests_codegen.exe` 536/0（测试总数 2135 → **2144**，本项 +1）。

---
**当前状态**：`2026-12-15` 已修（批 F5，随 Lead 复核/提交）

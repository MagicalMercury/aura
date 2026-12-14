---
type: bug_report
module: src/CodeGen（sync 块内协程调用带 `!` 的表达式生成）
sub_module: `sync { let r = coroFn(io)! }` ⇒ 生成 `int32_t r = <IIFE 返回 task<int>>`，坏 C++
status:
  - pending_fix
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

# [ ] bug-202 —— sync 块内协程调用加 `!`：生成把 `task<int>` 赋给 `int32_t` 的坏 C++

> **一句话摘要**：`try { sync { let r = coroFn(io)! } } catch` 这个**最自然的「协程调用点兜错」
> 写法**，`aurac rc=0`（Sema 零诊断）但产物 g++ 直接编译不过。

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

1. **CodeGen 修复**（首选）：协程调用的 `!` 不应改变调用形态 —— 让 IIFE 分支在
   `isCoroCall` 时返回 `co_await callee(args)`，或直接跳过 IIFE。
2. **Sema 兜底**（若 CodeGen 一时难以收敛）：至少不应 `rc=0` 产出坏 C++；
   按同族惯例应在 CodeGen 前报错。

⚠️ 必须补单测：`sync` 块内 `let x = coroFn(arg)!` 的**生成文本断言**
（`compileSource` 只看文本，能锁住 `co_await` 是否在）。

## 6. 备注

- 发现场景同 bug-201：回答主人「协程错误在哪里 catch」时，C 形态第一版就撞上编译失败。
- **不是** bug-99 的回归：bug-99 是「裸调用语句被丢弃」，本条是「绑定到 let + `!`」。

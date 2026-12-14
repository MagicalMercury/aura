---
type: bug_report
module: src/Sema（缺诊断）+ src/CodeGen（try 包 spawn 的错误落点）
sub_module: `try { spawn (...) { throw ... } } catch (e) { ... }` —— 编译通过、catch **静默不触发**，错误逃逸到 sync 块尾再冒到进程顶层
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-14
discovered_by: Lead（主人问「协程的错误应该在哪里 catch」时做的落点矩阵探针）
related_issues:
  - bug-103（同族：`sync thread` 版 spawn 抛错零诊断）
  - bug-99（同族：sync 块内裸协程调用语句被丢弃）
  - bug-202（同批发现：sync 块内协程调用 + `!` 生成坏 C++）
tags:
  - sema
  - codegen
  - coroutine
  - spawn
  - diagnostics
---

# [ ] bug-201 —— `try { spawn ... } catch` 是「语法通、语义空」的陷阱：catch 静默不触发

> **一句话摘要**：`spawn` 是**语句**（无值、无句柄），任务体是独立协程；`try` 只能包住
> 「提交任务」这一步（同步、几乎不抛），而任务体的抛出点在 **sync 块尾的
> `co_await _ctx.wait_all()`** —— 早已脱离该 `try` 的词法范围 ⇒ catch 永不触发，
> 错误反而**逃逸到进程顶层**（打印 `Unhandled error` + `exit(1)`）。

## 1. 现象（实测，2026-12-14）

```aura
// scripts/_tmp/probe_catch/p2.aura（testD）
fun testD(io: Io) {
    io.println("D: begin")
    sync {
        try {
            spawn (io: Io) {
                throw { kind = "boom", message = "D-spawn failed" }
            }
        } catch (e) {
            io.println("  D: inner try caught " + e.message)   // ← 永不执行
        }
    }
    io.println("D: sync finished normally")                    // ← 永不执行
}
```

`aurac rc=0`，运行实测输出：

```
Unhandled error: [boom] D-spawn failed
  at <spawn@55> (scripts/_tmp/probe_catch/p2.aura:56)
  at testD (scripts/_tmp/probe_catch/p2.aura:52)
  at main (scripts/_tmp/probe_catch/p2.aura:65)
[exit 1]
```

`D: inner try caught` **没打印**、`D: sync finished normally` **没打印**、`=== all done ===` **没打印**
⇒ 用户写的 catch 是**死代码**，且整个进程被这个「已经被处理」的错误杀死。

> **为什么这个形态能通过编译**：`throw` 写在 `try { }` **字面块内**，Sema 对「非 throws 上下文」
> 的判定会因 `try` 会捕获它而放行。若把 `throw` 挪到 `try` 外（即
> `sync { spawn (io: Io) { throw {…} } }` 而外层函数不标 `throws`），编译期直接报
> `'throw' used in non-throwing function` —— 那时错误**在编译期就被拦住**，反而踩不到本条的坑。
> 两者的完整矩阵见 `plan/CT_ROUND3_FIX_PLAN.md` §7.2（t1–t7 变体）。

## 2. 根因（行号级）

| 环节 | 落点 | 说明 |
| :-- | :-- | :-- |
| `spawn` 生成 | `src/CodeGen/StmtSpawn.cpp:51` / `:244` | `aura_rt::requireSync()->addTask([...]{...})` —— **返回值被丢弃**，任务体是 `-> aura_rt::task<void>` 协程，无 future 变量可登记 |
| 错误载体 | `runtime/task.h:129-155` | `unhandled_exception()` → 值化进 `error_` + `has_error_=true` |
| 抛出点 | `runtime/builtin/sync_context.h:226` | `await_resume()` → `if (p.has_error_) throw p.error_;` |
| 真正抛出的位置 | `src/CodeGen/StmtSync.cpp:160`（无界）/ `:147`（有界） | `co_await _ctx.wait_all();` —— 在 **sync 块尾**，不在用户那个 `try` 里 |
| catch 为何是死的 | `src/CodeGen/StmtTry.cpp` | `try` 的 body 只生成了 `addTask(...)` 这**一条同步语句**，任务体 lambda 生成在别处 |

**关键结构事实**：`genFutureDrive`（`src/CodeGen/CodeGen.cpp:70-118`）的 `try { co_await … }`
只服务**隐式 future 变量**（`let t = coroFn(io)` 形态），`spawn` 不走这条路
（它没有绑定名，`registerFutureForDrive` 无人调用）。

## 3. 为什么危险（比「报错」更糟）

- 编译零诊断、`aurac rc=0` ⇒ 用户认为「我已经处理了」；
- 运行期 catch **静默不执行**（无任何警告）；
- 后果不只是漏处理：错误继续逃到 `EventLoop::run`（`runtime/task.cpp`）⇒ `formatError` + `exit(1)`，
  **连 sync 块后面的正常代码一起终结**。

## 4. catch 落点实测矩阵（同一批探针）

| 写法 | 编译 | 语义 | 判定 |
| :-- | :-- | :-- | :-- |
| **A** `try { sync { spawn … } } catch (e) {}` | ✅ | ✅ 捕获到（首个错误） | ✅ 整批兜底，**正确形态** |
| **B** `sync { spawn … { try { … } catch (e) {} } }` | ✅ | ✅ 任务体内自行捕获 | ✅ 单任务隔离，**正确形态** |
| **C1a** `try { sync { let r = coro(io) } } catch` | ✅ | ✅ 捕获到 | ✅（注意**不能带 `!`**，见 bug-202） |
| **C2** `try { let r = coro(io)! } catch`（sync 外） | ✅ | ✅ 捕获到 | ✅ |
| **D** `sync { try { spawn … } catch (e) {} }` | ✅ | ❌ **catch 不触发**，错误逃逸 | 🐛 **本条** |

## 5. 修法方向（建议：Sema 明确拒绝，与 9.1 的裁定同款取向）

判据：**`spawn` 语句直接位于 `try` 块体内**（词法上，`StmtTry` 的 body 里出现 `SpawnStmt`）
⇒ 报错并给出正确写法：

```
error: 'spawn' cannot be wrapped in 'try' — the task body runs as a separate coroutine and
its error is re-thrown at the end of the enclosing 'sync' block, so this 'catch' would never run.
Put the 'try' inside the spawn body (to handle one task) or around the whole 'sync' block.
```

**为什么不做「让它真的生效」**：要让 catch 生效，必须让 spawn 有一个可等待的句柄
（`let t = spawn …` + `t.await()!`），那是**语法与类型系统的扩张**（`task<T>` 一等化），
属 feature 级，且与 feature-19（io 并行化 / lazy task 语义）强重叠。

⚠️ 反控面（必须仍通过）：
- `try { sync { spawn … } } catch`（A）；
- `sync { spawn { try { … } catch { … } } }`（B，try 在**任务体内**）；
- `try { … } catch` 内嵌 `sync` 但不含直接 spawn；
- `try` 体内含**嵌套** `sync { spawn … }`（spawn 不在 try 的直接块体内）—— 是否也拒绝？
  建议**只拒词法直接父块**，嵌套 sync 里的 spawn 由该 sync 自兜，语义正确。

## 6. 需要主人裁定

1. **是否采纳「Sema 拒绝」**？（替代方案：保持现状 + 文档警告，但「静默失效」很危险）
2. 若拒绝，是否**连带** `sync for` 块体内的 `try { … spawn … }` 一并覆盖（`SyncForStmt` 的体也是任务体）。

## 7. 备注

- 发现场景：主人问「协程的错误我们应该在哪里 catch 住？是裹着 spawn 还是在哪里？」时，
  为回答该问题做的落点矩阵探针（`scripts/_tmp/probe_catch/p*.aura`）。
- 本条的 `Unhandled error` 输出本身是**正确**的（`formatError` 工作正常），问题只在
  「用户的 catch 被静默绕过」。

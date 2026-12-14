---
type: bug_report
module: src/CodeGen（隐式 future 的消费点注销不全）
sub_module: `sync` 块内隐式 future 在使用点被 `co_await` 兑现后，**块尾驱动仍会再 `co_await` 一次** ⇒ 失败被重复上报
status:
  - pending_fix
severity:
  - medium-high
discover_date: 2026-12-14
discovered_by: Lead（回答业主「a 在 spawn 中报错了，后面用 a 怎么办」时的探针 t11b）
related_issues:
  - feature-14（U5 隐式 future 语义，本缺陷是该机制的注销缺口）
  - bug-88（同族：future 语义在边界形态下失效）
  - bug-201 / bug-202（同批发现）
tags:
  - codegen
  - coroutine
  - future
  - sync
  - double-report
---

# [ ] bug-203 —— 隐式 future 在使用点被兑现后，块尾驱动仍再 `co_await` 一次 ⇒ 同一次失败抛两次

> **一句话摘要**：`sync { let a = compute(io); try { io.println(a) } catch (e) { … } }`
> —— 使用点已经 `co_await` 并把错误 catch 住了，**块尾驱动仍会对 `a` 再 `co_await` 一次**，
> `await_resume()` 见 `has_error_` 还是 true ⇒ **再抛一次**，冒到 sync 块外。

## 1. 现象（实测，2026-12-14）

```aura
// scripts/_tmp/probe_catch/t11b.aura
fun compute(io: Io) throws -> int {
    io.println("  [compute] start")
    throw { kind = "b", message = "compute failed" }
}

fun t11b(io: Io) throws {
    sync {
        let a = compute(io)
        io.println("t11b: before use")
        try {
            io.println("t11b: a = " + str(a))      // ← 消费点，这里抛，被本 try 接住
        } catch (e) {
            io.println("t11b: caught at use point: " + e.message)
        }
        io.println("t11b: after use")
    }
    io.println("t11b: after sync")
}

fun main(io: Io) {
    try { t11b(io) } catch (e) { io.println("main caught: " + e.message) }
}
```

`aurac rc=0`（编译无任何诊断），实跑输出：

```
t11b: before use
  [compute] start
t11b: caught at use point: compute failed     ← 用户以为处理完了
t11b: after use
main caught: compute failed                   ← 同一个错误又漏出来一次！
```

**对照（不在使用点 try）**：`t10b.aura` 同形态但不包 try ⇒ 输出
`t10b: before use / [compute] start / main caught: compute failed` —— **只一次**。
因为异常在使用点就穿出了块体，`genFutureDrive` 的块尾代码**没执行到**。
⇒ 只有「使用点 catch 住、块体继续跑到块尾」时才会暴露重复上报。

## 2. 根因（行号级）

| 环节 | 落点 | 说明 |
| :-- | :-- | :-- |
| **注册驱动** | `src/CodeGen/StmtLet.cpp:582` | `let a = coroFn(io)` ⇒ `registerFutureForDrive(fvName)`，把 `a` 压进 `futureBlockStack_.back().names` |
| **消费点兑现** | `src/CodeGen/ExprGen.cpp:310` | `clearFutureVar(safeName(id->name), c);` + hoist `auto _awN = (co_await a);` |
| **`clearFutureVar` 只管一半** | `src/CodeGen/CodeGen.cpp:43-52` | 只 `erase` 了 `c.futureVars` 与 `c.futureAliasOf`，**完全没有触碰 `futureBlockStack_`** |
| **块尾驱动** | `src/CodeGen/CodeGen.cpp:104-117` | 遍历 `frame.names` 逐个 `try { co_await t; }` —— **`a` 仍在里面** |
| **二次抛出** | `runtime/task.h:230-232` | `await_resume()` 的 `if (p.has_error_) throw p.error_;` —— 对已完成的失败协程**再抛一次** |

**⇒ 语义断裂**：`futureVars`（此刻活跃）与 `futureBlockStack_`（本块声明过）是**两套账**，
消费点只结了前一本，后一本永远记着。`CodeGen.h` 注释里写明前者「消费点即 clear」，
后者用于「块尾驱动」—— 但**没有实现「消费过的不该再驱动」这条约束**。

## 3. 为什么单测没发现

成功的 future 重复 `co_await` 是**无害**的（已完成的 `task` 再 await 照常返回值），
只有**失败路径 + 使用点 catch** 的组合才会暴露 ⇒ 既有测试全绿。

## 4. 影响

1. **同一次失败被上报两次**，且第二次绕过了用户的 catch（冒到 sync 块外）；
2. 用户若按「使用点 catch」的直觉写代码，会得到**无法用局部 try 消除**的重复错误；
3. t10b 对照说明这不是「设计如此」—— 同样是失败，只是少了一层 catch 就只报一次。

## 5. 修法方向（建议）

**在消费点同步注销驱动登记**：`clearFutureVar` 之外，再从 `futureBlockStack_.back().names`
里移除该名（按 `resolveFutureVar` 解出的**源头名**移除，别名形态才不会漏）。

注意两个边界：
- 移除必须用**源头名**（`a`），不是别名（`let b = a` 的 `b`）—— 否则 `frame.names` 里留的是 `a`；
- `futureBlockStack_` 可能有多层（嵌套块），应移除**所有层**里出现的该名（防御）。

⚠️ 反控面（改完必须仍通过）：
- t10b（使用点不 try ⇒ 只报一次，行为不变）；
- 块尾正常驱动未消费的 future（`sync { let a = f(io); let b = g(io) }` 两个都不使用时仍都要跑完）；
- 别名形态 `let t2 = t`（README §11.1 说别名会立即消费）；
- bug-88 / bug-90 的相关单测。

## 6. 备注

- 发现场景：业主问「`let a = spawn(...)`，a 在后面被使用了，但 a 在之前的 spawn 中报错了，这边怎么办？」
  实测发现 `let a = spawn(...)` **语法不存在**（`expected expression (got "spawn")`），
  等价物是**隐式 future**（`let a = coroFn(io)`）；随后按隐式 future 测三种形态时撞见本条。
- ⚠️ `let a = spawn(...)` 的语法缺口本身**不在本条范围**：那是「spawn 是否该有任务句柄」的设计问题，
  与 **feature-17**（块外协程 future 化）相邻但不同议题。

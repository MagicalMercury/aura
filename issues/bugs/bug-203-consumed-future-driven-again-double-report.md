---
type: bug_report
module: src/CodeGen（隐式 future 的消费点注销不全）
sub_module: `sync` 块内隐式 future 在使用点被 `co_await` 兑现后，**块尾驱动仍会再 `co_await` 一次** ⇒ 失败被重复上报
status:
  - fixed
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

# [x] bug-203 —— 隐式 future 在使用点被兑现后，块尾驱动仍再 `co_await` 一次 ⇒ 同一次失败抛两次

> **一句话摘要**：`sync { let a = compute(io); try { io.println(a) } catch (e) { … } }`
> —— 使用点已经 `co_await` 并把错误 catch 住了，**块尾驱动仍会对 `a` 再 `co_await` 一次**，
> `await_resume()` 见 `has_error_` 还是 true ⇒ **再抛一次**，冒到 sync 块外。
> **修复（批 F，2026-12-15）**：消费点（`ExprGen.cpp` genExpr 的 future 兑现分支）在
> `clearFutureVar` 之后按 `resolveFutureVar` 的**源头名**调用新增的
> `unregisterFutureForDrive(src)`，从所有 `futureBlockStack_` 帧的 names 中移除该名
> ⇒ 块尾不再驱动已消费的 future；未消费的 future 仍照旧驱动。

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
| **`clearFutureVar` 只管一半** | `src/CodeGen/CodeGen.cpp:43-52` | 只处理了 `c.futureAliasOf`（别名边；`c.futureVars` 也不在此擦——消费点要保留它供后续再次取值/await 生成正确形态），**完全没有触碰 `futureBlockStack_`** |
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

> **已按建议落地（批 F，2026-12-15）—— 实际改动/反控实测见 §8。**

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

## 8. 修复记录（批 F，2026-12-15）

### 8.1 改动

| 文件:行 | 改动 |
| :-- | :-- |
| `src/CodeGen/CodeGen.h`（`clearFutureVar` 声明旁） | 声明 `void unregisterFutureForDrive(const std::string& name);`。 |
| `src/CodeGen/CodeGen.cpp`（`clearFutureVar` 之后） | 新增 `unregisterFutureForDrive(name)`：遍历 `futureBlockStack_` **所有帧**，从 `frame.names` 中 `erase(remove(...))` 该名字（不存在则无操作）。 |
| `src/CodeGen/ExprGen.cpp`（genExpr 入口的 future 消费分支，`clearFutureVar(...)` 之后） | 调 `unregisterFutureForDrive(src)`；`src` 是 `resolveFutureVar(safeName(id->name), c)` 解出的**源头名**（别名 `t2→t` 解得 `t`；在 `clearFutureVar` 擦别名边之前已解好）。块尾 `genFutureDrive` 不再对已消费项生成 `co_await`。 |
| 单测 `test/codegen/test_codegen_try.cpp`（suite `CodeGenTry`） | 新增 `ConsumedFutureNotDrivenAgainAtBlockTail`（断言 `auto _aw0_a = (co_await a);` 存在、`co_await a;` 0 次、无 `_u5has0`）与 `ConsumedFutureRemovedUnusedStillDriven`（同块 a 消费⇒不驱动、b 未消费⇒块尾仍有 `co_await b;`）。 |

### 8.2 行为/语义说明

- `c.futureVars` 不在本修复擦除（消费点保留它，后续再次 `a` 仍能正确生成 `co_await` 取回值，
  不会把 `task<T>` 误当 T）；`futureBlockStack_` 才是块尾驱动的账本，本次注销的就是这本账。
- 消费点注销是**编译期静态**的（按代码中出现的消费点）：若消费写在条件分支里而运行期没走到，
  块尾也不再驱动该 future（与「消费即兑现」的静态语义一致；t11b/t10b 形态不受影响）。
- 移除跨**所有** `futureBlockStack_` 帧（future 可在外层声明、内层消费；按笔记要求防御）。

### 8.3 验收（探针实跑，`scripts/_tmp/b26/`）

| 探针 | 场景 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `f9_b203a.aura`（t11b） | sync 内 future 使用点 try/catch 住，块体继续 | `caught at use point` 后又 `main caught: compute failed`（同一次失败两次） | `t11b: before use` / `[compute] start` / `t11b: caught at use point: compute failed` / `t11b: after use` / `t11b: after sync`（**只一次**，无 main caught） |
| `f9_b203b.aura`（t10b） | 使用点不 try（错误穿出块体） | `main caught: compute failed` 一次 | `main caught: compute failed` 一次（不变） |
| `f9_b203c.aura` | 两个 future 都未消费 | 块尾驱动 A/B | `unused: begin` / `unused: in block` / `work A` / `work B` / `unused: after sync` / `done`（仍驱动） |
| `f9_b203d.aura` | 别名 `let t2 = t` | 立即消费（compute2 一次） | `compute2: start` / `t2=7` / `alias: after sync`（不变） |

### 8.4 filter

`CodeGenTry` 9/0、`CodeGen` 377/0；整类 `aura_tests_codegen.exe` 541/0（测试总数 2156 → **2158**，
+2 本项单测）。

---
**当前状态**：`2026-12-15` 已修（批 F 收尾，随 Lead 复核/提交）
- ⚠️ `let a = spawn(...)` 的语法缺口本身**不在本条范围**：那是「spawn 是否该有任务句柄」的设计问题，
  与 **feature-17**（块外协程 future 化）相邻但不同议题。

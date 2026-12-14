---
type: feature_request
module: runtime/types.h（Error）+ src/CodeGen（throw/catch 发射）+ Sema（字段类型规则）
sub_module: Error 模型大更新：动态字段 / 结构化错误 / 反射面
status:
  - pending_design
discover_date: 2026-12-13
discovered_by: 业主 2026-12-13 裁定「bug-191 暂不做，等待 error 大更新」⇒ 本占位
related_issues:
  - bug-191（`Error` 自定义字段 `e.code` 静默丢弃 —— 本 feature 的**直接触发项**）
  - bug-189（`Error.path` 内置字段：证明了「加一个**静态**字段」要同步四处清单）
  - feature-18（协程 + 错误语义 + 诊断，已收官）
tags:
  - runtime
  - error
  - feature-level
  - pending-design
---

# [ ] feature-23 —— `Error` 模型大更新（占位）

> **状态：占位（pending_design）。** 业主 2026-12-13 裁定：
> 「bug-191 暂不做，等待 error 大更新的 feature。可以现在写一个 error 大更新的 feature 占位。」
>
> 本文档**只记录议题与待裁定项**，不含实施方案。等真正启动时，按
> `AGENTS.md` §六（issue → plan → change.md → 实施）流程重写为完整 plan。

## 1. 触发背景

`bug-191`：`throw { kind = "http", message = "nf", code = 404 }` 里的 `code`
被**静默丢弃**（`genThrowStmt` 只认 `kind`/`message`/`path`），catch 里 `e.code` 也没有成员
（Sema 不拦，到 C++ 才报 `'struct aura_rt::Error' has no member named 'code'`）。

评估结论（bug-191 §2）：这不是普通缺陷修复，而要回答「`Error` 是否支持动态字段」⇒ 属 feature 级，
故拆到本 feature 统一设计。

## 2. 现状（2026-12-13）

`runtime/types.h` 的 `Error`：

```
Error : GcObject {
    kind, message, extra, file, line, stack, path
}
```

- `kind` / `message` / `path` / `file` / `line` / `stack` 是**静态**字段（各有 C++ 成员）。
- `extra` 是 `GcObject*` **纯预留**，全仓零使用（注释自认「初版暂为 nullptr，后续可替换为
  `GcObject*` 指向的记录」）。
- 读取面：`e.<静态字段>` 可用；`e.<其它>` 一路生成 `e.get()-><名字>` ⇒ g++ 无此成员。

## 3. 待裁定项（**全部是语言语义决策，需业主拍板**）

### 3.1 动态字段的静态类型规则（核心难点）

`e.code` 在 Sema 侧的 `inferredType` 是什么？三条候选：

| 路线 | 内容 | 代价 |
| :-- | :-- | :-- |
| (a) 一律 `Any` | `e.code` 类型为 `Any`，读时用 `as_int()` 等（跨 kind 读取现已抛 `TypeError`，bug-180） | 实现最省，与既有 `Any` 机制一致；但用户每次要显式取值 |
| (b) 显式取类型 | `e.get::<int>("code")` 或类似；`e.code` 直接拒绝 | 类型安全；新增语法面 |
| (c) 新语法 | 其它设计（如 `e.code as int`） | 需完整提案 |

### 3.2 运行时容器

「字符串键 → 动态类型值」需要字典容器，而 runtime **当前没有任何 Map/字典**可复用
（`iterator.h` 的 `MapIter` 是迭代器不是容器）。选项：

- 给 `Error` 定义具体记录类型（如 `Array<KeyValue>`，键为 intern 后的 `GcString*`）；
- 顺便把 `Map`/字典作为 runtime 公共容器引入（范围会大很多）。

### 3.3 GC 扫描

`extra` 的内层可能是 GC 指针 ⇒ `_desc` 必须把内层纳入扫描
（`inlineArrayField` 或 desc 的 `dynamicDesc`）。参考 bug-189 的教训：给 `GcObject` 派生结构
加 GC 指针字段需要**四处手工同步**（`types.h` / `types.cpp` 扫描面 + 构造体内采栈临时根化 /
`StmtTry` 的 catch 携带槽 / `StmtControl` 的 throw 填充），漏一处就是**静默值丢失或 UAF**。
动态字段的同步面只会更大。

### 3.4 与静态字段的优先级 / 冲突

`throw { code = ... }` 里若用户写 `kind` / `message` / `path`（静态字段名）会怎样？
- 静态优先 + 动态里跳过？
- 还是报错「不能覆盖内置字段」？

### 3.5 反射面

`reflect` 侧是否需要暴露动态字段（`e.fields()` 之类）？与 `Error` 的静态字段如何统一？

### 3.6 文档

`READMEs/10-error-handling.md` §10.1 现在明确写着「**其他自定义字段暂不支持**……
会被**静默丢弃**」。本 feature 落地后要恢复「可按需附加」并写清 §3.1 的类型规则。

⚠️ 当前那段文档是**刻意保留**的（不假装能力不存在），改它之前要先确认新语义。

## 4. `DivideByZeroError`（业主 2026-12-14 裁定，**本轮不实现**）

**裁定原文**：「抛 `DivideByZeroError`，记录 feature-23 里，暂不处理。」

**现状**（来源 `plan/CT_BUGS_ROUND3.md` §8.2）：

```aura
try { io.println(str(7 / 0)) } catch (e) { io.println("caught") }
// 退出码 136（128 + SIGFPE），catch 一行都不执行
```

- `7 / 0` ⇒ SIGFPE（136）；`let c = a / b` ⇒ SIGILL（132）
- CodeGen 对 `/`、`%` 发的是裸 C++ 运算符 ⇒ 整数除零是 UB ⇒ 硬件异常直接打死进程
- **绕过了整套 Error 机制**：这明明是唯一一套「能抛 ValueError / IndexError」的运行时

**要做什么**（将来）：

1. 定义 `DivideByZeroError`（或纳入统一的 `MathError` 族，与溢出 / NaN 一起设计）；
2. CodeGen 对 `/`、`%` 发射前置零检查（`b == 0 ? throw ... : a / b`）；
3. 保证发布版**不被优化成两次除法**（分支 + `[[unlikely]]`）；
4. 文档写清「整数除零是可捕获错误」，与 `IndexError` / `ValueError` 一致。

**为什么放本 feature**：它属于「`Error` 类型体系 + 运行时错误族」这一整块，
单做会与 Error 大更新的设计打架。

## 5. 与既有工作的关系

- **bug-189（`path`）**：已修，是「加**静态**字段」的完整样板（四处同步清单见
  `issues/bugs/bug-189-error-path-builtin-field.md` 与技能 `aura-error-struct-field-sync`）。
- **bug-180（`Any` 读取面抛 TypeError）**：若 §3.1 选 (a)，这条是本 feature 的前置基础。
- **feature-18**：协程 + 错误语义 + 诊断，已收官；本 feature 不与其冲突。

## 5. 启动前要做的调研（清单）

1. `Error::extra` 在 git 历史里是否有过设计意图（评论/早先 plan）？
2. 现有 `throw { ... }` 的 CodeGen 路径（`StmtControl.cpp::genThrowStmt`）能扩展到「动态字段收集」吗？
3. `Map`/字典容器若引入，`iterator.h` 的既有迭代器协议能否复用？
4. `aura_tests` 里有多少用例依赖 `Error` 的当前字段集（改动面评估）？
5. `READMEs/10-error-handling.md` 全文核对，列出所有需要改的段落。

## 6. 备注

- 本占位**不排期**。业主启动时再按 §六流程写 plan。
- 在此之前，`bug-191` 保持 `pending_fix` 状态并指向本 feature；用户可见行为已在
  `READMEs/10-error-handling.md` §10.1 写明「暂不支持 + 静默丢弃」，属**已知且有文档**的状态。

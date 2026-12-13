---
type: bug_report
module: src/Parser（parseMethodDecl 的 receiver 泛型实参段）
sub_module: 嵌套类型实参作 receiver（`fun (self Stack<Array<int>>) m()`）⇒ 1 条根因 + 7 条级联噪音
status:
  - pending_fix
severity:
  - low
discover_date: 2026-12-13
discovered_by: 批 15（bug-197）核实「嵌套实参现状」时实测发现
related_issues:
  - bug-197（同源探针：该批只处理「非形参的扁平实参名」；嵌套实参在 Parser 就被拦下，与本批无关）
tags:
  - parser
  - error-recovery
  - generic
  - receiver
---

# [ ] bug-198 —— 嵌套类型实参作 receiver：Parser 报 1 条根因 + 7 条级联噪音

> **一句话摘要**：`fun (self Stack<Array<int>>) m()` 本应只报一条「实参名不合法」类诊断，
> 实际 `aurac` 报 **8 条** Parser 错误，后 7 条全是第一条的级联（错误恢复不跳到 `)`）。

## 1. 现象（实测，2026-12-13）

```aura
// scripts/_tmp/b15/c8_nested_arg.aura
type Stack<T> = { items: [T] }

fun (self Stack<Array<int>>) m() -> int { return 1 }

fun main(io: Io) { io.println("ok") }
```

`aurac` ⇒ `rc=1`，**8 条** error：

```
error: expected '>' after type parameters (got "<")          ← 根因
error: expected ')' after receiver (got "<")
error: expected member name after '.' (got "<")
error: expected '(' after method name (got ">")
error: expected parameter name (got ">")
error: expected ')' after parameters (got ">")
error: expected '{' (got ">")
error: expected declaration (got ">")
```

只有第 1 条对用户有意义，其余 7 条是恢复过程产生的噪音。

## 2. 根因

`Parser::parseMethodDecl`（`src/Parser/DeclParser.cpp:976-982`）的 receiver 泛型实参段：

```cpp
if (match(TokType::Less)) {
    do {
        auto& tp = consume(TokType::Identifier, "expected type parameter name");
        decl->receiverTypeArgs.push_back(tp.lexeme);      // 只收 Identifier
    } while (match(TokType::Comma));
    consume(TokType::Greater, "expected '>' after type parameters");
}
```

`Stack<Array<int>>` 的第一个实参名是 `Array`（Identifier ✓），但紧跟 `<` 而不是 `,`/`>` ⇒
`consume(TokType::Greater)` 报根因错误。**此后不跳到 receiver 的 `)`**，解析器继续按
「方法名 / 参数列表 / 方法体」消费剩余 token，逐段各报一条 ⇒ 级联。

## 3. 影响

- 诊断噪音：用户看到 8 条，真实原因只有第一条。
- **不是静默失效**：rc=1，编译器确实拒绝了这段源码（不会生成坏 C++）。
- 与 bug-197 无耦合：bug-197 处理的是「扁平但非形参」的实参名（`Stack<int>`），
  那类在 Sema 拦；嵌套实参在 Parser 就停下，**到不了 Sema**。

## 4. 修复方向（建议）

在 receiver 泛型实参段失败后做**局部错误恢复**：跳到接收者的 `RParen` 再继续，
而不是让后续解析段各自踩空。例如：

```cpp
if (match(TokType::Less)) {
    do { ... } while (match(TokType::Comma));
    if (!check(TokType::Greater)) {
        error("expected '>' after type parameters");
        while (!atEnd() && !check(TokType::RParen) && !check(TokType::Greater)) advance();
        match(TokType::Greater);
    } else advance();
}
```

⚠️ 动这条前要确认「嵌套实参是否**应该**支持」：若打算让 `Stack<Array<int>>` 合法（即把
`receiverTypeArgs` 从 `vector<string>` 升级成 `vector<TypeExpr>`，与 `implTypeArgs` 同形态），
那本条应改成「功能实现」而不是「错误恢复」。当前 `bug-197` 的裁定是**不支持特化 receiver**，
但**嵌套的形参实参**（如 `Stack<Box<T>>`）是另一件事，需要单独定语义。

## 5. 备注

- 优先级低：实践中没人这么写，且不影响正确性（rc=1）。
- 发现场景：批 15 的 bug-197 修复记录 §5.5 明确要求「一并核实嵌套实参现状」，
  实测后登记本条，未在批 15 内修（属 Parser 错误恢复，与 Sema 收紧不同域）。

---
type: bug_report
module: src/Sema/Checker/StmtChecker.cpp（checkLetDecl 的占位符号先定义）
sub_module: 嵌套块内 `let x = x + 1`（初始化器引用外层同名变量）→ 初始化的 `x` 解析到**自身占位符**（ErrorSemType）而非外层变量
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-14
discovered_by: 批 D1（5.2 调研时确认：① 是独立问题，非文案问题）
related_issues:
  - 批 D1（5.2 误导诊断 —— 本条是 ① 例的真根因，D1 只改文案、未修本条）
tags:
  - sema
  - let
  - shadowing
  - scope
---

# [ ] bug-208 —— 嵌套块内 `let x = x + 1`：初始化器的 `x` 解析到自身占位符，报「无法推断」

> **一句话摘要**：`let x = 1; if x == 1 { let x = x + 1 }` 本应合法（内层 `x` 初始化器
> 引用外层 `x`；跨作用域遮蔽在 `Scope::define` 层面本来就允许），实际 Sema 把初始化器里的
> `x` 解析成**当前作用域刚定义的占位符**（`ErrorSemType`）⇒ 初始化为 Error 类型 ⇒
> 报「无法推断表达式类型」（旧文案更误导：`cannot infer element type from initializer`）。

## 1. 现象（实测，2026-12-14）

探针：`scripts/_tmp/b24/d1a.aura`

```aura
fun main(io: Io) {
    let x = 1
    if x == 1 {
        let x = x + 1   // 期望：内层初始化器的 x = 外层 x (=1) ⇒ 内层 x = 2
    }
    io.println("d1a")
}
```

修前报错（旧文案）：`cannot infer element type from initializer; add explicit type annotation (e.g. let x: [int] = [])`。

## 2. 根因（worker 已确认，Lead 读码核对）

`src/Sema/Checker/StmtChecker.cpp:180-199`：`checkLetDecl` **先**把 `decl.name` 的占位符定义进当前作用域
（`symtab_.define(std::move(placeholder))`，`:196`；无标注时 `type = ErrorSemType::make()`，`:186`），
**再**在 `:205-207` 推断初始化器（`inferExpr(*decl.initializer, ...)`）。
⇒ 内层块里 `let x = x + 1` 的初始化器求值期间，查找 `x` 命中的是**刚定义的内层占位符**（Error 类型），
而不是外层 `x: int`。

> 该占位符机制本身是给「递归闭包自引用」用的（注释 `:180-181`：
> `let fact: fun(int)->int = fun(n) { return n * fact(n-1) }`）——需要保留自引用能力，
> 但「初始化器里引用**外层**同名绑定」是另一回事，当前无法区分。

## 3. 影响范围

- **受影响**：任何「内层 `let` 与初始化器所引用的外层变量同名」的写法（嵌套块 / if / while / 循环体内遮蔽）。
  有类型标注时（`let x: int = x + 1`）占位符是 `int`，可能不报错但语义仍是拿占位符（未初始化）——
  需另测。
- **不受影响**：不同名；同一作用域（重声明应直接报 duplicate）；递归闭包自引用（占位符正是为它）。

## 4. 修法方向（待裁）

- 方向 A：推断初始化器时**延迟定义**占位符（先查一遍初始化器里的自引用？——递归闭包需要占位符存在）。
  折中：占位符只在「初始化器是 `fun(...)` 表达式」时才先定义；普通表达式先推断再定义变量。
- 方向 B：占位符查找到时若为 Error 且外层作用域存在同名**非占位符**绑定 ⇒ 回退到外层（需在 symtab 加标记）。
- 与 D1 的关系：D1 只把误导文案改成通用文案（`cannot infer expression type` / `cannot infer the type of the returned expression`），
  **不修**本条（按简报「不硬改」）。

## 5. 回归验证清单

- [ ] `scripts/_tmp/b24/d1a.aura`（`let x = x + 1` 内层）⇒ 编译通过且内层 `x == 2`
- [ ] `let fact: fun(int)->int = fun(n) { return n * fact(n-1) }` 递归闭包仍正常
- [ ] 同层 `let y = 1; let y = 2` 仍报 duplicate declaration
- [ ] `test/sema/test_sema_types.cpp` 的 `SemaTypes.ShadowingAllowed` 仍绿

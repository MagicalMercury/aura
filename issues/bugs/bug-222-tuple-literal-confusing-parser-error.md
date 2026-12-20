---
type: bug_report
module: src/Parser/ExprParser.cpp（parsePrimary 的括号表达式分支）
sub_module: `(a, b)` 元组字面量（语言不支持该语法）被 Parser 报成 `expected ')' after expression (got ",")` + 次生 `expected expression (got ",")`，未说明「元组只能由多值返回产生」
status:
  - fixed
severity:
  - low
discover_date: 2026-12-20
discovered_by: bug-219 链路探针 `tuple_callable` 发现（Lead 复核）；主人裁定应给合理诊断
related_issues:
  - bug-219（同链路探针发现；元组多值返回元素位包装已修）
tags:
  - parser
  - tuple
  - diagnostic
  - fixed
---

# [x] bug-222 —— 元组字面量 `(a, b)` 的 Parser 诊断应明确「不支持；元组由多值返回产生」

> **一句话摘要**：Aura 未提供元组**字面量**语法（`READMEs/03-types.md:307-330`：元组只能由多值返回 `return a, b` 打包产生）；但源码写 `(a, b)` 时 Parser 在 `parsePrimary` 的 `(` 分支只期待 `)`，报 `expected ')' after expression (got ",")`，随后级联 `expected expression (got ",")`——用户看不出真实原因。

## 1. 现象（实测 2026-12-20，HEAD `ceffd0c`；探针 `scripts/_tmp/lead_verify_b219_220/probes/tuple_callable.aura`）

源码：
```aura
type Pair = { x: int }
fun (self Pair) to_string() -> string { return "Pair(" + str(self.x) + ")" }
fun main(io: Io) {
    let p: Pair = { x = 4 }
    let t: (Callable, int) = (p.to_string, 1)
    let c: Callable = t._0
    io.println(c())
}
```
实测诊断（GEN=1，2 条）：
```
error: expected ')' after expression (got ",")
  --> ...tuple_callable.aura:5:42
   |
5 |     let t: (Callable, int) = (p.to_string, 1)
   |                                          ^
error: expected expression (got ",")
```
两条都是 Parser 语法噪声，没有说明「元组字面量不支持 / 用多值返回」。

## 2. 语义依据 / 影响范围
- `READMEs/03-types.md:307-330`：元组类型 `(T1..Tn)` 是匿名多值打包类型；**元组由多值返回产生**（`return a, b` 打包）、解构声明 `let x, y = f()`、字段访问 `t._0`；没有 `(a, b)` 表达式字面量语法。`issues/bugs/bug-183-*.md:142` 也记录「`(5, 1)` 在 Aura 里不是元组字面量」。
- 受影响：任意表达式位置的 `(expr, expr, ...)`（let/const 初始化、赋值右侧、return 的括号形式 `return (a, b)`、函数/方法实参、列表元素、record 字段值、三元分支等）。
- 必须保持正常（不回归）：`return a, b`（逗号列表多值返回，非括号）；`let x, y = f()` 解构；类型位置 `(int, string)`（`TypeParser` 的 `TupleTypeExpr`）；普通括号分组 `(expr)`；函数调用实参 `f(a, b)`。

## 3. 根因
- `src/Parser/ExprParser.cpp:424-428`：`if (match(TokType::LParen)) { auto expr = parseExpr(); consume(TokType::RParen, "expected ')' after expression"); return expr; }`——括号分支未识别逗号；`consume` 报「expected ')'」后返回 `expr`，上层继续解析遇到 `,` 又报第二条 `expected expression (got ",")`。

## 4. 修法方向（待实施）
- 在 `(` 分支 `parseExpr()` 之后检测 `check(TokType::Comma)`：报**一条**明确诊断，建议文案：
  `tuple literals are not supported; tuples are produced only by multi-value returns (e.g. 'return a, b')`
  （位置取 `(` token 或当前逗号 token；不引入新 help 机制即可）。
- 错误恢复：消费逗号及后续表达式直至 `)`（`while (match(TokType::Comma)) { if (!check(TokType::RParen) && !atEnd()) (void)parseExpr(); }`）再处理 `)`（缺失可报缺 `)`，或已在错误恢复中吞掉），确保**不再产生次生** `expected expression (got ",")`，且后续语句/声明可继续解析。
- 只改 `src/Parser/ExprParser.cpp`（parsePrimary 的 `(` 分支）；**不要**改 `TypeParser`（类型位置 `(T1, T2)` 合法）；不要改 `return a, b` 的语句解析；不动 Sema/CodeGen。
- `parsePrimary` 返回 nullptr / expr 的取舍按既有错误恢复策略处理（参考 `suppressFollowupErrors_` 与 `test/parser/test_parser_error.cpp` 的 clean-diagnostic 先例：`errorCount()==1` 且无级联），并在笔记里说明。

## 5. 回归验证清单（待补）
- [ ] 新增 `test/parser/test_parser_error.cpp` 测试：`(a, b)` 元组字面量 → 诊断含 `tuple literals are not supported` 且无 `expected expression (got ",")` 级联（`errorCount()==1` 或首条即清晰诊断）；恢复后后续声明/语句仍可解析（如 `let t = (1, 2)` 之后的 `let u = 3` 存在）。
- [ ] 探针：各表达式位置 `(a, b)` 均报清晰诊断、无「expected ')' after expression (got ",")」误导（`tuple_callable.aura` 等）。
- [ ] 既有正常形态不回归：`return a, b` 多值返回、解构、`t._0`、`(expr)` 分组、`f(a, b)` 调用、类型位置 `(T1, T2)`（`TupleTypeExpr`）、`test/parser/*` 全绿。
- [ ] 全量 `aura_tests`（2337+新增）、used 6/6、md5 不变、example 23 产物 A/B 零漂移（Parser 只影响非法源码诊断）。

## 6. 附加资源
- 探针：`scripts/_tmp/lead_verify_b219_220/probes/tuple_callable.aura`（原）、`scripts/_tmp/lead_verify_b219_220/probes/tuple_ret_callable.aura`（正常多值返回对照）。
- 语义：`READMEs/03-types.md:307-330`；`issues/bugs/bug-183-*.md:142`（`(5, 1)` 不是元组字面量）。
- 代码：`src/Parser/ExprParser.cpp:424-428`（parsePrimary 括号分支）；`src/Parser/TypeParser.cpp:180-195`（类型元组 `TupleTypeExpr`，合法）。

---
**当前状态**：`2026-12-20` 已修（fixed；提交 `8747fda`，见 §7 修复记录；主人裁定：应为合理诊断，不做元组字面量语法扩展）

## 7. 修复记录（2026-12-20，提交 `8747fda`，f24-b7-impl 实施 + Lead 独立复验）

**修法**（`src/Parser/ExprParser.cpp:424-448`，`parsePrimary` 的 `(` 分支，+24/-1）
- `check(TokType::LParen)` + 记录 `(` token 位置；`parseExpr()` 后若 `check(TokType::Comma)`：
  - `!suppressFollowupErrors_` 时 `diag_.error(lparenTok.line, lparenTok.col, "tuple literals are not supported; tuples are produced only by multi-value returns (e.g. 'return a, b')")`（直接 `diag_.error`，不追加 `(got ...)`）；
  - `while (match(TokType::Comma)) { if (!check(TokType::RParen) && !atEnd()) (void)parseExpr(); }` 消费剩余逗号表达式，随后 `consume(TokType::RParen, "expected ')' after expression")`（缺 `)` 仍按既有策略报告）；
  - 返回已解析的首个表达式（与旧实现 `consume` 报错后仍 `return expr` 一致；此时 diag 已有错误，主流程不进 Sema/CodeGen）。
- 未改 `TypeParser`（类型位置 `(T1, T2)` 的 `TupleTypeExpr`）、`return a, b` 逗号列表、Sema/CodeGen。

**新增测试**（`test/parser/test_parser_error.cpp`，既有断言 0 改动）：
`ParserError.TupleLiteralDiagnosticClean`（`let t: (int, string) = (1, "a")` + 后续 `let u = 3`：`errorCount()==1`、诊断文本、无 `expected expression (got ",")`/无 `expected ')' after expression`、后续 let 仍解析）、`ParserError.TupleLiteralExpressionPositionsDiagnosed`（实参/列表/return/三元各 `errorCount()==1` 无噪声 + 正常对照 `(a+b)*2`/`f(a,b)`/`[a,b]`/类型 `(int, string)` 不报错）。

**Lead 独立复验**
- `aura_tests.exe`：**2342 tests, 2342 passed, 0 failed**（EXIT=0）；`build`/`test/build` 成功（no work）。
- `f15_used_regression.ps1` ok=6 bad=0；`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 未变；example 全量 23 产物 A/B **23/23 diff=0**（`scripts/_tmp/f24_b222_lead_ab/`）。
- 探针：`tuple_callable.aura` → GEN=1、errors=1、noise=0，首条 `error: tuple literals are not supported; tuples are produced only by multi-value returns (e.g. 'return a, b')`；`tuple_ret_callable.aura`（多值返回对照）→ GEN=0、输出 `Pair(4)`/`9`。

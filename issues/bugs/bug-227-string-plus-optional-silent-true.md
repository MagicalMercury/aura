---
type: bug_report
module: src/Sema（`+` 字符串拼接规则）+ src/CodeGen（concat 生成）
sub_module: `string + Optional<T>` 被 Sema 放行，CodeGen 走 `concat(GcString*, bool)` 重载静默输出 "true"
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-23
related_issues:
  - bug-119（str 对 Optional/容器静默 true，已修）
  - bug-145（跨模块 str 输出 true）
  - bug-225
tags:
  - sema
  - codegen
  - string
  - optional
  - silent-wrong-value
---

# [ ] bug-227 —— `string + Optional<T>` 被放行并静默输出 `true`

> **一句话摘要**：`str(Optional<T>)` 已被 Sema 正确拒绝，但 `"prefix" + optionalValue` 仍被 `ExprInfer` 的「任一侧是 string 即返回 string」规则放行；CodeGen 生成 `aura_rt::concat(GcString*, Optional<T>*)`，C++ 重载把 `Optional*` 转成 `bool` 命中 `concat(GcString*, bool)`，运行期静默输出 `"prefix" + "true"`。这是 N-26 实施中验证旧探针时发现（2026-12-23），本批按 plan 不改 `+` 规则，先登记。

## 1. 调研背景与发现
- 发现时间：2026-12-23（N-26 实现后复核旧探针，`scripts/fc4_repro/01_channel_awaiter_crash/x_g2_chan_string_gc.aura`）。
- 触发场景：
  ```aura
  // x_g2_chan_string_gc.aura（旧探针，只读不改）
  let ch: channel<string> = channel(2)
  // send("hello") / send("world") / close 后：
  io.println("a=" + ch.receive())   // 期望应报类型错误/显式 unwrap，实际输出 a=true
  ```
- 实测（N-26 后）：`aurac` 编译、g++ 链接、运行均 rc=0，输出 `a=true`、`b=true`；旧 `01/r1`、`01/x_g1`、`26/r1` 因 `str(Optional)` 被 Sema 拒绝而编译失败，只有 `+` 形态逃逸。

## 2. 根因分析
### 2.1 代码路径追踪
- **Sema**：`src/Sema/Checker/ExprInfer.cpp:669-676` 对字符串 `+` 只要任一侧是 string 就直接返回 `stringType()`，不检查另一侧是否可字符串化；因此 `string + Optional<T>` 零诊断通过。
- **CodeGen**：`src/CodeGen/ExprBinary.cpp` 的 string `+` 生成 `aura_rt::concat(lhs, rhs)`。
- **Runtime**：`runtime/builtin/string.h:169-199` 的 `concat(GcString*, const T&)` 对 `b.to_string()` 实例化（或重载决议），`Optional<T>*` 可标准转换为 `bool`，命中 `concat(GcString*, bool)` ⇒ `true`。
- 对照：`str(Optional)` 已由 `CallInfer.cpp:121-183` 白名单拒绝（bug-119 修复），但 `+` 没有复用同一判据。

### 2.2 关键逻辑细节
- 这既是 Sema 的类型检查缺口，也是 runtime `string_of`/`concat` 只有 bool/标量/string 重载导致 GC 指针隐式转 bool 的同类问题（bug-119 的 runtime 方案 B 遗留）。
- N-26 把协程 `channel.receive()` 返回类型改为 `Optional<T>` 后，旧代码 `"a=" + ch.receive()` 从“输出接收值”变成静默输出 `"a=true"`；迁移文档/测试必须用 `.unwrap()`/`is_none()`。N-26 已 grep 并迁移全部仓库内用例，但无法阻止用户旧代码。

## 3. 影响范围
- 所有 `string + Optional<T>`（以及任何被 Sema 放行的任意类型 `+ string`）程序；静默错值、无编译诊断。
- 仅影响 `+` 拼接；`str(Optional)` 已拒绝；接口视图/容器等同样可能被 `+` 放行并转 bool，需要一并核对白名单。

## 4. 实测复现矩阵
| 写法 | 当前结果 | 期望 | 判定 |
| --- | --- | --- | --- |
| `str(ch.receive())` | Sema 报错（只接受标量/string/Stringer） | 报错 | ✅ |
| `"a=" + ch.receive()`（channel<string>） | 编译运行输出 `a=true` | Sema 明确报错，要求 `.unwrap()`/`str(...)` | ❌ |
| `"a=" + ch.receive().unwrap()` | 编译运行正常输出 `a=hello` | 正常 | ✅ |
| `str(42)` / `str("x")` | 正常 | 正常 | ✅（对照组） |

## 5. 修复方案
- 最小修复（Sema）：在 `ExprInfer.cpp` 的字符串 `+` 规则里，对非 string 一侧复用 `str` 的可字符串化白名单（标量/string/具名 `Stringer` record/未绑定泛型形参/ErrorSemType），否则给清晰诊断（如 `'string +' expects a scalar, 'string', or a type implementing 'Stringer' (got 'Optional<int>')`）；同步检查 CodeGen/READMEs 中“任意类型可拼 string”的承诺。
- 加固（runtime，可选）：给 `concat`/`string_of` 增加 `= delete` 的 bool 转换入口或显式 Optional 重载，防止绕过 Sema 的路径。
- 测试：`test/sema` 增加 `"x=" + Optional<int>` 报错与 `"x=" + v.unwrap()` 通过；`test/codegen/test_codegen_fc4_n01.cpp` 已把 `+ ch.receive()` 迁移为 `+ ch.receive().unwrap()`，保持该回归。
- 不在 N-26 本批实施（plan 明确“不本批修改 Sema 的 `+` 规则”）；建议另立修复批次。

## 6. 回归验证清单
- [ ] `string + Optional<T>` / `string + 容器/记录/接口视图` 给出明确 Sema 诊断。
- [ ] `string + string`、`string + int/float/bool` 等合法形态不变。
- [ ] `str` 白名单与 `+` 白名单一致（或无降级），不误伤 Stringer。
- [ ] N-26 的 `channel.receive().unwrap()` 文档/测试全量保持通过。
- [ ] `used 1..6`、`example/test.aura` md5 不回归。

## 7. 附加资源与产物
- 旧探针：`scripts/fc4_repro/01_channel_awaiter_crash/x_g2_chan_string_gc.aura`（historical read-only；N-26 后仍可编译但输出 true）
- N-26 plan/review：`plan/n26_channel_receive_optional_plan.md` §3.2/§3.4；`issues/review/n26_channel_receive_optional_plan_review.md` C8
- N-26 实施记录：`scripts/n26_impl_result.md` §4 C5、§6 遗留 1

---
**当前状态**：`2026-12-23` 登记，pending_fix（另立 Sema 收紧批次）

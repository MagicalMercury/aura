---
type: bug_report
module: builtins/path.aurai + src/Sema（内置函数重载/arity 诊断）
sub_module: `path.join` 文档承诺 variadic，但 Aura 层只声明两参；三参报误导性 `undefined identifier 'path'`
status:
  - pending_fix
severity:
  - low
discover_date: 2026-12-22
related_issues:
  - bug-156（同函数：字符串首参缺 Path 包装，已修）
tags:
  - builtin
  - path
  - diagnostic
  - variadic
---

# [ ] bug-225 —— `path.join` 变参未暴露：三参报 `undefined identifier 'path'`

> **一句话摘要**：READMEs/14 把 `path.join` 写成 `path.join(parts: Path, ...)`，C++ runtime 也已经有 variadic 重载；但 `builtins/path.aurai` 只声明了 `(Path, string)` 与 `(Path, Path)` 两个 Aura 层重载，三参调用在 Sema 重载解析失败后落到 `undefined identifier 'path'`，而不是“参数个数/重载不匹配”的清晰诊断。

## 1. 调研背景与发现
- 发现时间：2026-12-22（FC4 待裁定项 ⑤，业主裁定：先登记 bug；variadic 能力后续另立 feature）。
- 触发场景：FC4 探针 `scripts/fc4_repro/24_path_join_variadic/p1.aura`：
  ```aura
  import path
  fun main(io: Io) {
      let p = path.join(path.new("a"), "b")
      io.println("2arg=" + p.to_string())
      let q = path.join(path.new("a"), "b", "c")   // ← 报 undefined identifier 'path'
      io.println("3arg=" + q.to_string())
  }
  ```
- 影响范围：`path.join` 三参及以上调用；错误定位/文案误导（不是 `join` 的参数个数诊断）。

## 2. 根因分析
### 2.1 代码路径追踪
- **文档**：`READMEs/14-path-module.md:18-20` 写 `path.join(parts: Path, ...) -> Path` 并给出 `path.join(home, "docs", "readme.md")` 示例。
- **Aura 声明**：`builtins/path.aurai:14-15` 只有 `join(base: Path, seg: string)` 与 `join(base: Path, seg: Path)` 两个重载，没有 variadic 声明。
- **Runtime**：`runtime/builtin/path.h:93-105` 与 `:118-126` 已有 `Path`/`string`/`GcString*` 的 variadic `join` 重载 ⇒ 缺的是 Aura 前端声明，不是 C++ 能力。
- **Sema**：内置重载解析找不到匹配后，诊断落到 `src/Sema/Checker/CallInfer.cpp:236` 的 `undefined identifier '<callee>'`（`path` 作为限定名整体被报未定义），而非 arity/重载不匹配。

### 2.2 关键逻辑细节
- 两参 `path.join(path.new("a"), "b")` 正常；只有三参形态失败。
- 错误指向 `path` 本身（`p1.aura:5:13`），无法从诊断看出是 `path.join` 参数个数问题。

## 3. 影响范围
- 所有按 READMEs 写 `path.join(a, b, c, ...)` 的用户代码。
- 三参调用的诊断体验；不影响两参合法调用与 `bug-156` 的字符串首参兼容修复。

## 4. 实测复现矩阵
| 写法 | 当前结果 | 期望 | 判定 |
| --- | --- | --- | --- |
| `path.join(path.new("a"), "b")`（两参） | 编译运行正常 | 正常 | ✅ |
| `path.join(path.new("a"), "b", "c")`（三参） | 编译错误 `undefined identifier 'path'` | 清晰 arity/overload 诊断（或 variadic 实现后正常） | ❌ |

## 5. 修复方案
- 业主裁定（2026-12-22）：先登记为 bug，variadic 能力后续另立 feature；本 bug 记录缺口与诊断问题。
- 可选修法（待实现时定）：
  1. 最小修复：内置调用重载/arity 失败时给 `path.join` 明确诊断（列出已支持的两参重载），避免误导为 `undefined identifier 'path'`。
  2. 能力修复（另立 feature）：在 `builtins/path.aurai` 暴露 variadic 声明并打通 CodeGen 的实参打包（runtime 已有 variadic 实现）。

## 6. 回归验证清单
- [ ] 两参 `path.join(path.new("a"), "b")` 仍正常输出。
- [ ] 三参调用按裁定给出清晰诊断或正确结果。
- [ ] `bug-156` 的字符串首参/PATH 包装不回归。

## 7. 附加资源与产物
- 探针：`scripts/fc4_repro/24_path_join_variadic/p1.aura`
- 计划条目：`plan/fc4_fix_plan.md` §4 ⑤ / §2.2 N-24

---
**当前状态**：`2026-12-22` 已登记，pending_fix（variadic 能力另立 feature；最小诊断待排）

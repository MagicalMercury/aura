---
type: bug_report
module: src/Sema（跨模块导入的「不透传」守卫）
sub_module: `Symbol::isImported` 从未置位
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-Q（Lead 复核：**修复方向与报告相反**）
related_issues:
  - bug-166..171（同批外审跨模块族）
tags:
  - sema
  - modules
  - import
---

# [x] bug-166 —— 传递 import 的类型被限定到错模块（`isImported` 从未置位）

> **一句话摘要**：`C import b`，`b` 又 `import a`（`a` 定义 `pub type T`）⇒ C 里用 `T`：Sema
> **放行**，CodeGen 把它限定到**直接**导入模块 `b` ⇒ g++ `'T' is not a member of 'aura_mod_b'`。
> 设计裁定：**Sema 必须拒绝**（`READMEs/12-modules.md:126`「import 不透传」），
> ❌ **不是**「codegen 追到定义模块」（那是外审报告的原建议，违反设计）。

## 1. 调研背景与发现

- **发现时间**：2026-12-13（外审 BUG-Q，Lead 用设计记录复核后定性为真 bug，且方向相反）。
- **触发场景**：`scripts/_ct2_probe/ct_q_main.aura`（`import "ct_lib2.aura"`，lib2 只
  `import "ct_lib1.aura"`，lib1 定义 `pub type T`；main 用 `let t: T = { v = 3 }`）。
- **影响范围**：任何「传递 import」的符号使用点；且**症状误导**（错误指向直接导入模块，
  而不是「`T` 不可见」）。

## 2. 根因分析

### 2.1 关键链条

1. `src/Sema/Symbol.h:64` 声明 `bool isImported = false;  // 来自 import 注入（永远不透传 re-export）`；
2. `src/Sema/SemAnalyzer.cpp:452`（`extractExports`）有守卫
   `if (sym.isImported) return;  // import 不透传（C6-1）`；
3. 🔴 **但全仓没有任何地方给 `isImported` 赋值**（grep 证据：只有 `Symbol.h:64` 声明 +
   `SemAnalyzer.cpp:452` / `CallGraph.cpp:227` / `SemAnalyzer.h:734` 三处读取）
   ⇒ C6-1 是一条**死代码**；
4. ⇒ `importExports` 把从 a 导入的 `T` 注册进 b 的符号表后，`b.extractExports()` 又把它当
   **b 自己的导出**往下传 ⇒ 传递 import 生效；
5. CodeGen `importedRecordNs`（`CodeGen.cpp:218`）按 export 表反查 ⇒ 在 main 眼里 `T`
   属于 `ct_lib2` ⇒ 发 `aura_mod_ct_lib2::T`。

## 3. 影响范围

- **受影响**：传递 import 的所有符号（type / fun / ctor / 别名占位）。
- **不受影响**：直接 import（自身声明经 `Scope::define` 注册，`isImported` 保持 false）。

## 4. 实测复现矩阵

| 探针 | 修复前 | 修复后 | 状态 |
| :--- | :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_q_main.aura` | g++ `'T' is not a member of 'aura_mod_ct_lib2'; did you mean 'aura_mod_ct_lib1::T'?` | `error: undefined type 'T'`（位置 `ct_q_main.aura:4:12`） | ✅ |

## 5. 修复方案

`src/Sema/SemAnalyzer.cpp` 的 `importExports` **三处注册点**补 `isImported = true`：

1. `importFuncSymbol`（`:287` 函数体开头）—— 覆盖 `exports.funcs` 与 ctor 兜底分支；
2. types 段 `symtab_.defineGlobal(std::move(sym))`（原 `:335`）之前；
3. import 别名占位符号 `aliasSym`（原 `:427`）—— 别名本身同样不该透传。

`Symbol*` 已存在分支（ctor 合并进既有 TypeAlias）无需额外处理：那个符号在 types 段已置位。

**附带效应（方向正确，已复核）**：`CallGraph.cpp:227` 的「跨模块函数体物理不可见 ⇒ 不产生
调用边、标记间接」从死代码变为生效；`SemAnalyzer.h:734` 的「导入接口不算本模块接口」
同理。

## 6. 回归验证清单

- [x] `ct_q_main` 报清晰的 Aura 诊断（未定义类型）
- [x] 产物 md5 **22/22**（跨模块无漂移）
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 不变

---
**当前状态**：2026-12-13 已修复并验证

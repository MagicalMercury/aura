---
type: bug_report
module: src/Sema（作用域声明注册）
sub_module: 引述展开绕过重复声明检查
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-J 系列复核（Lead 复核确认）
related_issues:
  - bug-172（同族：引述/物化层静默坏 C++）
tags:
  - sema
  - const-expand
  - quote
  - scope
---

# [x] bug-177 —— 引述展开绕过重复声明检查 ⇒ 生成坏 C++

> **一句话摘要**：`#QA`/`#QB` 各展开一条 `let y` 于同一块 ⇒ aurac 静默通过，
> g++ `redeclaration of 'int32_t y'`；声明位引述展开两次 ⇒ `redefinition of 'g()'`。

## 1. 根因（结论比报告更广）

报告的定位方向是「ExpandConst 直接拼进 AST、没走 Sema 去重」。实测把它推到底：

1. **Sema 从来就没有「同作用域重复声明」检查** —— `Scope::define`（`SymbolTable.cpp:9`）
   对重复名返回 `false`，但**所有调用方都忽略了返回值**：
   - `checkLetDecl` 的占位注册（`StmtChecker.cpp`）
   - `checkConstDecl` 的主注册与解构注册
   - `DeclChecker` 的 `FunDecl` → `defineGlobal`
2. 因此「普通重复」与「引述展开重复」**在同一处**一起漏（实证：探针
   `ct177_e_plain_dup.aura` 的普通 `let y = 1; let y = 2` 同样 g++ 报错）。
   引述只是让这个缺口更容易被撞上，不是独立通路。
3. **但语言允许用户手写同作用域 shadowing**：
   `test/sema/test_sema_types.cpp:53` 的 `SemaTypes.ShadowingAllowed` 明确断言
   `let x = 1; let x = "s"` **无错误** ⇒ 不能对用户代码一律报错（首版实现就撞红了这条测试）。

## 2. 修复（精确到「引述产物」）

**判据**：只对**引述展开（unquote splice）产出的节点**做同作用域去重 ——
用户看不到展开后的名字，撞名是**意外冲突**；用户手写的 shadowing 仍按语言规则放行。

1. `src/AST/ASTNode.h`：新增 `bool fromQuote = false;`（附用途注释；`clone()` 默认不复制，
   由拼接点对被 clone 的副本显式置位）。
2. `src/Module/ExpandConst.cpp` 的 `spliceStmts` / `spliceDecls`：
   对 `clone()` 出来的语句/声明设 `fromQuote = true`（语句位与声明位两条通路都要）。
3. Sema 四处（`&& decl.fromQuote`）：
   - `src/Sema/Checker/StmtChecker.cpp` `checkLetDecl` 占位注册
   - 同函数解构绑定循环
   - `checkConstDecl` 主注册 / 解构绑定循环
4. `src/Sema/Checker/DeclChecker.cpp` `FunDecl` 的 `defineGlobal`：
   `if (!defineGlobal(...) && f->fromQuote) error(...)`。

**边界（未破）**：`#Q` 在 `for`/`if`/`while` **块体内**展开仍然合法 ——
每块是新 `Scope`，Sema 只静态检查一次 ⇒ 不重复。

**刻意不做的两处**：
- **方法**（`MethodDecl`）：符号以裸名登记、不同 receiver 的同名方法合法
  （`Scope::define` 对同种类直接 false）⇒ 加查重会误杀。
- **用户手写的同模块同名函数**：本应也报，但会改变现有「先到先得」行为、
  影响面未评估 ⇒ 本批只锁引述触发面（见 §5）。

## 3. 验证

| 探针 | 修前 | 修后 |
| :-- | :-- | :-- |
| `scripts/_ct2_probe/ct177_a_dup_local.aura`（两个引述各 `let y`） | g++ `redeclaration of 'int32_t y'` | aurac：`error: duplicate declaration of 'y' in the same scope; rename one of them` |
| `scripts/_ct2_probe/ct177_b_collide.aura`（引述 vs 既有 `let y`） | 同上 | 同上 |
| `scripts/_ct2_probe/ct177_c_decl_twice.aura`（`#D` `#D`） | g++ `redefinition of 'int32_t g()'` | aurac：`error: duplicate function 'g' in the same module; rename one of them` |
| `scripts/_ct2_probe/ct177_d_for_ok.aura`（**边界**：`#Q` 在 for 体内） | — | 编过，输出 `3` ✅ |

## 4. 回归

- `aura_tests`：**2086 / 2086 / 0**（`SemaTypes.ShadowingAllowed` 恢复绿）
- md5 基线：**22/22**（零漂移）
- `used/1..6`：**6/6**
- `example/test.aura` md5 不变

## 5. 遗留

1. **用户手写同作用域 shadowing 仍未根治**：Sema 放行（测试锁定），但 CodeGen 生成
   `int32_t y = 1; int32_t y = 2;` ⇒ g++ 报错（探针 `ct177_e_plain_dup.aura`，
   修前修后同一现象，**非本条引入**）。要么 CodeGen 按符号身份重命名，
   要么语言层禁止同作用域重声明（需改 `ShadowingAllowed` 测试）—— 这是语言语义裁定，
   建议单独立项，本批无权改断言。
2. 用户手写同模块同名 `fun` 同理（探针 `ct177_f_plain_dupfun.aura`）：现状静默先到先得 + 坏 C++。
3. 方法位重复声明（同一 receiver 同名方法）：未检查，需要按 `Receiver.method` 建键后另做。

---
**当前状态**：2026-12-13 已修复并验证

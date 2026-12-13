---
type: bug_report
module: src/main.cpp / src/Module（aurac CLI 与多文件诊断）
sub_module: builtins 解析基准、`--ast` 行为、被 import 模块诊断归属
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-11-01
discovered_by: feature-21 Phase 2 S7 独立验证
related_issues:
  - feature-21（Phase 2 验证时发现，与本特性无关）
tags:
  - cli
  - diagnostics
  - builtins
  - multi-file
---

# [ ] bug-118 —— aurac CLI 三处既有问题：CWD 依赖 builtins / `--ast` 走链接 / 被 import 模块诊断归属入口

> 三处独立但同属 CLI 与多文件诊断，合并登记；均用无 `#const` 的对照件复现。
> **§1.3 已于 2026-12-12 修复**（见 §8）；**§1.1 / §1.2 仍待办** ⇒ 本笔记整体仍 `pending_fix`
> （标题保持 `[ ]`，避免 `extract_pending_fix.ps1` 漏掉这两个真待办）。

## 1. 观察（2026-11-01，S7）

### 1.1 `aurac` 按 CWD 找 `builtins/`

- 在 `%TEMP%` 下执行 `aurac <绝对路径>/x.aura -S`：`io.println` 报
  `error[E013]: type 'Io' has no method 'println'`（级联十余条）。
- `cd /d/you/Aura` 后同一命令 rc=0。
- 影响：任何在仓库外运行 aurac 的脚本/CI 都会误判。

### 1.2 `--ast` 仍走完整链接，且不产出 `.ast`

- `aurac a.aura --ast out.ast -S` 返回 0，但 `out.ast` 不存在；
- 去掉 `-S` 则尝试链接，报 `undefined reference to WinMain`，并把先前的 parse 诊断吞掉。

### 1.3 被 import 模块的语法错误记到入口文件

- `bad.aura = "pub fun broken( {"`，由 `main.aura` 静态 import：
  ```
  error: expected parameter name (got "{")
    --> main.aura:1:17
  1 | import "bad.aura"
  ```
- 文件/源码片段均指向入口文件，实际错误来自 `bad.aura`（`setSourceView`/`fileName_` 未按模块切换）。

#### 1.3 补测（2026-12-12，`../../plan/done/COMPILER_ISSUES.md` §2 E1 复核）

- 复现件 `scripts/_ci_probe/e1_main.aura`（`import "e1_bad.aura"`，后者的第 4 行是 `let x = = 5`）：
  ```
  error: expected expression (got "=")
    --> scripts/_ci_probe/e1_main.aura:4:13
    4 |     io.println("hi")            ← 行列号来自 e1_bad.aura，文件名与片段来自 e1_main.aura
  ```
- **同一错误被输出两遍**（原文逐字重复），推测 `loadAllScanned` 的扫描/解析两条路径各报一次，
  或模块诊断与主引擎诊断未去重 —— 待定位（本节新增，原报告 §2 E1 未提及）。
- **根因已定位**：`ModuleManager::parseModule`（`src/Module/ModuleManager.cpp:447-470`）
  复用成员 `diag_`，`readFile` 后既 **不 `setFileName`** 也 **不 `setSourceView`**；
  而 sema/codegen 是每模块独立引擎（`src/main.cpp` 同段注释）。
  `DiagnosticEngine::error()` 只快照当时 `fileName_` ⇒ 三者错位。
- **延伸观察**：跨模块 Sema 诊断（如 `impl` 缺方法）位置正确（`e2_lib.aura:7:5`）但**源码片段缺失**
  —— 入口引擎的 `sourceView` 仍是入口文件 ⇒ 同一根因的另一面（修好 1.3 后自然消失）。
- **修复要点**：`parseModule` / `scanModule` 内按模块切换 `fileName/sourceView`；
  `loadAllScanned` 是串行循环所以最小改法可行；若并行化须改为每模块独立引擎再 `mergeFrom`。

## 2. 复现

```bash
cd "$LOCALAPPDATA/Temp" && /d/you/Aura/build/aurac.exe /d/you/Aura/example/used/1.aura -S   # 1.1
cd /d/you/Aura && ./build/aurac.exe x.aura --ast out.ast -S && ls out.ast                   # 1.2
# 1.3 见上（需构造 bad.aura + main.aura）
```

## 3. 待定位

- 1.1：`builtins/` 路径解析是否基于 `argv[0]` / 可执行文件目录，而非 CWD。
- 1.2：`--ast` 分支是否在 parse 后缺少 early-return，且 writer 未落盘。
- 1.3：多文件 `setFileName/setSourceView` 的切换点（与 feature-21 实施中 `FileDiagScope` 的局部引擎是不同层面的问题）。

> 状态 `researching`：仅取证，根因待读 `main.cpp`/`ModuleManager` 后定位。

---

## 8. 修复记录（2026-12-12 —— 只针对 §1.3；§1.1 / §1.2 仍待办）

### 8.1 根因（两层，均实测）

**① 归属错位**：`ModuleManager::parseModule` / `scanDeclarations` 复用成员 `diag_`，`readFile`
后**既不 `setFileName` 也不 `setSourceView`**。而 `DiagnosticEngine::report()` 只把当时的
`fileName_` 快照进 `Diagnostic::file`，`print()` 的源码行又去取**当前** `source_` ⇒
文件/片段来自入口、行列号来自模块，三者错位（且「还原」后片段还会串到入口文件的第 N 行）。

**② 同一错误输出两遍**（gdb 抓两条栈，位置/消息逐字相同，**不是** scan/load 两条路径）：

| # | 栈顶三帧 | 含义 |
| :--- | :--- | :--- |
| 1 | `parseLetOrConstDeclBody` → `parseExpr`（`Parser.h:210`） | `let` 的 initializer 解析失败 |
| 2 | `parseExprStmt` → `parseExpr`（`StmtParser.cpp:450`） | 残片 `= 5` 被语句层当成**新语句**再解析 |

原因：initializer 解析失败时 `parsePrimary` 报错即返回 `nullptr`、**不消费**冲突 token；
`parseLetOrConstDeclBody` 又不检查 initializer 是否为空 ⇒ 返回非空 `LetDecl`，
`parseBlock` 不 `synchronize()` ⇒ 下一条语句从冲突 token 起再解析一次。
两条都是真诊断 ⇒ **去重**（保留一条，不删除某一方）。

### 8.2 改动

| 文件 | 位置 | 意图 |
| :--- | :--- | :--- |
| `src/Diag/Diagnostic.h` | `Diagnostic` 尾部 | 新增 `sourceLine`：report 时**快照**该行源码，打印不再依赖「当前 source_」 |
| `src/Diag/DiagnosticEngine.h` | `setFileName/setSourceView` 之后 | 新增 `fileName()` / `sourceView()` 只读取值器（供调用方保存/还原；**不改既有方法行为**） |
| `src/Diag/DiagnosticEngine.cpp` | `report()` 开头 + 尾部 | 同 file/line/col/severity/code/message 的重复诊断**去重**；并快照 `sourceLine` |
| `src/Diag/DiagnosticEngine.cpp` | `print()` 源码行分支 | 优先用 `diag.sourceLine`，未快照的旧诊断回落 `getSourceLine()`（既有行为不变） |
| `src/Module/ModuleManager.cpp` | `isKnownBuiltin` 之后 | 新增匿名命名空间的 `ModuleDiagScope`（RAII 切/还原）与 `relativizeForDiag`（诊断显示用相对路径，`error_code` 版不抛） |
| `src/Module/ModuleManager.cpp` | `parseModule` | `readFile` 成功后建 `ModuleDiagScope` ⇒ 本模块解析诊断归属本模块，析构还原入口上下文 |
| `src/Module/ModuleManager.cpp` | `scanDeclarations` | 同上（声明级扫描同源） |
| `test/module/test_module.cpp` | `TEST(Module, StemOf)` 之前 | 新增 `Module.ImportedModuleSyntaxErrorAttributedToModuleFile`：断言错误数 == 1、归属 `bad.aura`、`sourceLine` 是模块那一行 |

### 8.3 验证

验收探针（`scripts/_ci_probe/e1_main.aura`，未改动探针内容）：
```
Compilation failed with 1 error(s):
error: expected expression (got "=")
  --> scripts\_ci_probe\e1_bad.aura:4:13
   |
4 |     let x = = 5
   |             ^
```
- 归属 **`e1_bad.aura`**（修前：`e1_main.aura`）
- 片段 **`let x = = 5`**（修前：`io.println("hi")`），`^` 指第二个 `=`
- **只输出一遍**（修前：同一段文本两遍）

红线①自查（入口自己也有语法错 + import 有错模块；自查件 `scripts/_tmp/t1/`，**不是**验收探针）：
```
error: expected expression (got "=")  --> scripts\_tmp\t1\bad_copy.aura:4:13    4 |     let x = = 5
error: expected expression (got "=")  --> scripts\_tmp\t1\entry_err.aura:6:13   6 |     let y = = 6
```
⇒ 模块错归模块、入口错归入口 ⇒ **上下文已还原**。

回归（真实数字）：`aura_tests` **2057 / 2057 / 0**（2056 + 1 新增）、产物 md5 **22 / 22**、
`used` **6 / 6**、`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变、
`e4_main.aura` 输出 `7` 不受影响。

### 8.4 未修（仍待办，本批未动）

- **§1.1** `aurac` 按 CWD 找 `builtins/`
- **§1.2** `--ast` 仍走完整链接且不产出 `.ast`

### 8.5 附带发现（不在本批范围，未修）

- `src/Sema/Checker/ExprInfer.cpp:354` 编译告警 `unused variable 'lct'` —— 用
  `git show HEAD:src/Sema/Checker/ExprInfer.cpp` 核对，**HEAD 版本同款** ⇒ 既有告警，
  不是本批引入（项目「0 警告」基线待另批清）。

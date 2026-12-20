---
type: bug_report
module: src/CodeGen/StmtSpawn.cpp（genSpawnStmt / genSpawnAsThread 同名自动绑定）+ src/Sema/Checker/StmtSync.cpp（checkSpawnStmt 同名绑定校验）
sub_module: `spawn (sh: Shape)`（无实参，同名自动绑定）外层 `sh: Sq`（record）→ 协程版 g++ `no match for call to lambda (Shape, Io&) (Sq*&, Io&)`、线程版 `GcRootHandle<Sq*>` 捕获坏链接；协程版外层视图变量 `ViewRoot<Shape>` 传裸值坏；外层类型不匹配（`sh: int`）Sema 放行
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-20
discovered_by: bug-221 修复时残留复核（f24-b6-scout 报告）+ Lead 复现确认
related_issues:
  - bug-221（sync thread 视图形参显式实参已修；本条是同名自动绑定与协程版同型残留）
  - bug-217（block-form spawn 显式实参 record→view 已修）
tags:
  - codegen
  - sema
  - spawn
  - autobind
  - interface-view
  - bad-cpp
  - fixed
---

# [x] bug-223 —— `spawn` 同名自动绑定缺类型适配与 Sema 类型校验（record→view / 视图变量 / 不匹配放行）

> **一句话摘要**：`spawn (sh: Shape)` 不给实参（同名自动绑定）时：① Sema 只查外层有同名变量、**不校验类型**（`sh: int` 绑 `sh: Shape` 也放行 → g++ 坏 C++）；② CodeGen 协程版 `genSpawnStmt` 与线程版 `genSpawnAsThread` 都按外层变量原类型直接传/捕获——外层 `sh: Sq`（record）未做 record→view 转换（协程版 `no match for call to lambda (Shape, Io&) (Sq*&, Io&)`；线程版 `GcRootHandle<Sq*>` 捕获 + `sh.get()->area()` 坏链接）；③ 协程版外层视图变量（`ViewRoot<Shape>`）自动绑定传裸 `ViewRoot` 而非 `.get()`（`'struct Shape' has no member named 'get'`）。线程版外层视图变量自动绑定当前正常（`crossThreadCaptureItem` 的 viewRoot 分支）。

## 1. 现象（Lead 实测 2026-12-20，HEAD `71fec43`；探针 `scripts/_tmp/lead_verify_b223_b224/`）

公共前缀：
```aura
interface Shape { area() -> int }
type Sq = { s: int }
fun (self Sq impl Shape) area() -> int { return self.s * self.s }
```
| 探针 | 场景 | 当前结果 |
|---|---|---|
| `autobind_record_coro.aura` | `let sh: Sq = sq`；`sync { spawn (sh: Shape, io: Io) { io.println("area=" + str(sh.area())) } }`（无实参） | GEN=1：`no match for call to '(…<lambda(Shape, Io)>) (Sq*&, Io&)'` |
| `autobind_record_thread.aura` | 同上但 `sync thread { ... }` | GEN=1：链接错（`GcRootHandle<Sq*>` 捕获、body `sh.get()->area()`） |
| `autobind_view_coro.aura` | `let sh: Shape = sq`；`sync { spawn (sh: Shape, io: Io) { ... } }` | GEN=1：`'struct Shape' has no member named 'get'`、`no match for call (…<lambda(Shape, Io)>) (ViewRoot<Shape>&, Io&)` |
| `autobind_view_thread.aura` | 同上但 `sync thread` | **GEN=0 RUN=0 `area=9` / `done`（当前正常，须不回归）** |
| `autobind_mismatch.aura` | `let sh: int = 3`；`sync { spawn (sh: Shape, io: Io) { ... } }` | GEN=1：**g++ 坏 C++**（`no match for call (…<lambda(Shape, Io)>) (int32_t&, Io&)`）——Sema 未报类型不匹配 |

对照：显式实参形态（bug-221 已修）`spawn (sh: Shape, io: Io) { ... }(sq, io)` 协程/线程版均 `area=9`+`done`（探针 `scripts/_tmp/b217_fix/f206_thread_view.aura`、`scripts/_tmp/b217_fix/f206_recordarg.aura` 等）。

## 2. 根因
- **Sema**（`src/Sema/Checker/StmtSync.cpp:624-633`）：`stmt.args.empty()` 的同名绑定只做 `symtab_.lookup(p.name)` 存在性检查，未做类型校验（显式实参路径 `:651-669` 有 `inferExpr` + `isAssignable` 逐参校验；同名绑定缺同款）。
- **CodeGen 协程版**（`genspawnStmt`，`src/CodeGen/StmtSpawn.cpp:238-248`）：同名自动绑定实参直接 `pname + (gcRootTypes_ 命中 ? ".get()" : pname)`：
  - 外层 record 变量（`gcRootTypes_` 命中、类型 `Sq*`）→ 直接传给 `Shape` 形参，未做 `genRecordToViewIIFE`；
  - 外层视图变量（`viewRootVarNames_` 命中，不在 `gcRootTypes_`）→ 传裸 `ViewRoot<Shape>`（须 `.get()` 取视图值）。
- **CodeGen 线程版**（genSpawnAsThread，`:825-831` 的 else 分支）：同名绑定走 `crossThreadCaptureItem(name)`：
  - 外层 record → `GcRootHandle<Sq*>` 捕获（视图形参不匹配、无 record→view）；捕获为堆指针类型而非视图值；
  - 外层视图变量 → `crossThreadCaptureItem` 的 `viewRootVarNames_` 分支（`ViewRoot<T>(cn.v, cn.h.get(), Global)`）正常。
- 线程版已有 bug-221 引入的 `viewParams` 三表登记机制（`valueTypeVarNames_` / `viewRootVarNames_` / `viewRootTypes_`，body 后恢复），同名绑定 record 路径可复用。

## 3. 影响范围
- `spawn (sh: Shape, ...) { ... }`（无实参/同名自动绑定）：协程版与线程版；外层变量为 record（隐式 record→视图，应允许）或视图变量（应取最新视图值）。
- `spawn` 同名绑定类型不匹配（外层变量类型既非视图也非可转视图的 record）：Sema 应干净拒绝（当前放行 → g++ 坏 C++）。
- 显式实参路径（已修）不动；`spawn (x: int)` 同名绑定 int 正常；`let v: Shape = sq; spawn (v: Shape) {...}` 线程版正常（不回归）。

## 4. 修法方向（待实施；单源优先）
1. **Sema 同名绑定补类型校验**（`StmtSync.cpp:624-633`）：对每个非 `io` 形参取 `resolveType(*p.type)`（无标注/解析失败则跳过防御）与外层 `symtab_.lookup(p.name)->type`；用与显式实参同口径的 `isAssignable(paramTy, outerTy)`；不匹配报干净诊断（建议文案，与显式实参 `spawn argument type mismatch` 对齐）：`spawn parameter type mismatch: expected '<param>', got '<outer>'`。**record→视图 / 视图→视图必须判定为兼容**（与显式实参 `(sq)` 通过 Sema 一致；先验证 `isAssignable(Shape, Sq)`/`isAssignable(Shape, Shape)` 的实测结果）。既有测试若依赖旧放行需逐条核对（不得削弱）。
2. **CodeGen 协程版同名绑定**（`genSpawnStmt`）：形参为接口视图（`isIfaceViewTypeName(mapParamType)`）时：
   - 外层 record（`gcRootTypes_` 命中且可从类型表得到 record / C++ 指针类型）→ `genRecordToViewIIFE(pname + ".get()", canonicalName, paramCpp)`（与外层帧、显式实参 217 修法同源）；
   - 外层视图变量（`viewRootVarNames_` 命中）→ `pname + ".get()"`。
   - 如何取外层 record 的 canonicalName / SemType：子代理调研既有 CodeGen 变量类型来源（`gcRootTypes_` 值 = C++ 类型串；必要时用 `C.env->` 或现有类型表），不新造第二套状态；如必须新增记录点，写进笔记并保证 save/restore。
3. **CodeGen 线程版同名绑定**（`genSpawnAsThread`）：形参为接口视图时：
   - 外层 record → capture 改为 `pname = aura_rt::ViewRoot<paramCpp>(<genRecordToViewIIFE(外层 pname.get(), canonicalName, paramCpp)>, aura_rt::GcRootScope::Global)`，并把 `{auraName, pname, paramCpp}` 收进 `viewParams`（复用 bug-221 三表登记/恢复），**不**走 `crossThreadCaptureItem` 的 `GcRootHandle` 分支；
   - 外层视图变量 → 既有 `crossThreadCaptureItem` 的 viewRoot 分支保留（当前正常）；确认 body 的 `valueTypeVarNames_`/`viewRootVarNames_` 现有登记足够（外层同名视图变量已在 `viewRootVarNames_` → `sh.get()`）。若需 `viewParams` 也登记则加，注意 save/restore 与既有表不冲突。
4. 不改显式实参路径（已修）；不改 `io` 处理（bug-224 单独处理）；不要扩成无关重构。

## 5. 回归验证清单（待补）
- [ ] 新增 compile+run 测试（建议 `test/codegen/test_codegen_spawn_call.cpp`；Sema 诊断测试放 `test/sema/test_sema_spawn.cpp` 或合适文件；既有断言 0 改动）：
  - 协程版同名 record→视图形参 → `area=9`+`done`（断言生成码有 record→view 适配、无 `no match` 坏 C++）；
  - 线程版同名 record→视图形参 → `area=9`+`done`（断言 `ViewRoot<Shape>` 捕获、无 `GcRootHandle<Sq*>` 捕获、body `sh.get().area()`）；
  - 协程版/线程版同名视图变量自动绑定 → `area=9`+`done`（协程版取 `.get()`）；
  - Sema 不匹配（`let sh: int` + `spawn (sh: Shape)`）→ 编译失败、诊断含 `spawn parameter type mismatch`（或裁定文案），无 g++ 错。
- [ ] 探针（`scripts/_tmp/lead_verify_b223_b224/`）：`autobind_record_coro`/`autobind_record_thread`/`autobind_view_coro` → GEN=0 RUN=0 `area=9`+`done`；`autobind_view_thread` → 不回归 `area=9`+`done`；`autobind_mismatch` → GEN=1 干净 Sema 诊断（无 g++ 错）。
- [ ] 221 探针不回归：`scripts/_tmp/b217_fix/f206_thread_view.aura` → `area=9`+`done`；`scripts/_tmp/b221/b221_viewvar_thread.aura`、`scripts/_tmp/b221/b221_autobind_view_thread.aura` → `area=9`+`done`；`scripts/_tmp/lead_b217_218/b217/f206v.aura`、`f206_viewvar.aura` → `area=9`+`done`；`probe_spawn_thread_callable/main.aura` → `Pair(4)`+`done`。
- [ ] 全量 `aura_tests`（2342+新增，报 N/N/0）；`f15_used_regression.ps1` ok=6 bad=0；`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变；example 23 产物 A/B vs `scripts/_tmp/b217b218_lead_ab/` 23/23 零漂移。

## 6. 附加资源
- 探针：`scripts/_tmp/lead_verify_b223_b224/`（`autobind_record_coro.aura`、`autobind_record_thread.aura`、`autobind_view_coro.aura`、`autobind_view_thread.aura`、`autobind_mismatch.aura`）。
- 相关代码：`src/Sema/Checker/StmtSync.cpp:572-675`（checkSpawnStmt；同名绑定 :624-633；显式实参校验 :642-670）；`src/CodeGen/StmtSpawn.cpp` 的 `genSpawnStmt`（:139-303，显式实参 217 修法 :265-297）、`genSpawnAsThread`（:748-917，bug-221 的 `viewParams` :780-789/:820-840/:915-950）、`crossThreadCaptureItem`（:934-953）。
- 修复记录：bug-221 笔记 §6；bug-217 笔记 §8；`scripts/f24_b221_fix_notes.md`。

---
**当前状态**：`2026-12-20` 已修（fixed；提交 `57c3bd8`，见 §7 修复记录）

## 7. 修复记录（2026-12-20，提交 `57c3bd8`，f24-b6-scout 实施 + Lead 独立复验）

**修法**
- Sema（`src/Sema/Checker/StmtSync.cpp:624-647`）：`checkSpawnStmt` 同名绑定循环补 `isAssignable(*paramTy, *outer->type)`（与显式实参同口径；`p.type`/`outer->type` 缺失时防御跳过）；不匹配报 `spawn parameter type mismatch: expected '<param>', got '<outer>'`（`InterfaceSemType::toString()` 输出 `interface Shape`，实测为 `expected 'interface Shape', got 'int'`）。
- CodeGen 协程版（`genSpawnStmt`）：body 期间按形参名屏蔽同名 `viewRootVarNames_`/`viewRootTypes_`（body 后恢复）——形参是值结构体，防止外层同名视图根登记把 `sh` 误生成 `sh.get()`；同名自动绑定视图形参：外层视图变量 → `pname.get()`；外层 record → `spawnAutobindRecordToViewExpr`（`gcRootTypes_` 类型串去 `*` 或 `recordVarSpellings_` 反查 record 名 → `genRecordToViewIIFE(pname + ".get()", recName, viewCpp)`）。
- CodeGen 线程版（`genSpawnAsThread`）：同名自动绑定视图形参 + 外层 record → 捕获 `ViewRoot<paramCpp>(IIFE, Global)` + 收进 `viewParams`（bug-221 三表登记）+ `valueGuards`；外层视图变量保留 `crossThreadCaptureItem` viewRoot 分支。
- 状态（`CgState.h:321-328`、`DeclFun.cpp`）：新增 `C.syms.recordVarSpellings_`（函数级隔离 + `clearVarTrackingState` 清空）；`registerRawParamTracking` 对 `typeFact == Record` 的 record 形参登记（`gcRootTypes_` 为 `decltype(_raw)` 时反查 record 名）。

**新增测试**：`test/codegen/test_codegen_spawn_call.cpp`：`CoroutineAutoBindRecordToViewParamRuns`、`ThreadAutoBindRecordToViewParamRuns`、`CoroutineAutoBindViewParamRuns`（另有 `ThreadImplicitIoCaptureRuns` 属 bug-224）；`test/sema/test_sema_spawn.cpp`：`AutoBindTypeMismatchDiagnosed`、`AutoBindRecordToViewCompatible`、`AutoBindViewToViewCompatible`。既有断言 0 改动。

**Lead 独立复验**
- `aura_tests.exe`：**2349 tests, 2349 passed, 0 failed**（EXIT=0）；`build`/`test/build` 成功（no work）。
- `f15_used_regression.ps1` ok=6 bad=0；`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 未变；example 23 产物 A/B **23/23 diff=0**（`scripts/_tmp/f24_b223_b224_lead_ab/`）。
- 探针（`scripts/_tmp/lead_verify_b223_b224/`）：`autobind_record_coro`/`autobind_record_thread`/`autobind_view_coro` → `area=9`+`done`；`autobind_view_thread` → `area=9`+`done`（不回归）；`autobind_mismatch` → GEN=1 仅 Sema 诊断 `spawn parameter type mismatch: expected 'interface Shape', got 'int'`；221 回归 7 探针全过（`f206_thread_view`、`b221_viewvar_thread`、`b221_autobind_view_thread`、`f206v`、`f206_viewvar`、`f206_recordarg`、`probe_spawn_thread_callable`）。
- 注：提交 `57c3bd8` 同时含工作区既有 `SemAnalyzer.h` 构造 `explicit` 1 行（非本批需求，无行为变化）。

**残留**：外层 record 来自非 DeclFun 形参且 `gcRootTypes_` 为 `decltype(...)` 的绑定形态（`match` 绑定、闭包形参等）未登记 `recordVarSpellings_`，同名绑定 record→视图形参仍可能坏 C++（另案；**主人 2026-12-20 裁定：暂不修**）。

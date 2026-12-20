---
type: bug_report
module: src/CodeGen/StmtSpawn.cpp（genSpawnAsThread 的 io 隐式捕获）
sub_module: `sync thread { spawn (sh: Shape) { io.println(...) }(sq) }` 未写 `io: Io` 形参但 body 引用外层 io → g++ `'io' is not captured`（协程版 genSpawnStmt #46 自动追加 `Io& io` 形参并传 io，已正常）
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-20
discovered_by: bug-221 修复时复现（f24-b6-scout 报告）+ Lead 复现确认
related_issues:
  - bug-221（sync thread 视图形参已修；本条是同一生成路径的 io 捕获残留）
  - bug-217（block-form spawn 显式实参/协程版 io 处理）
tags:
  - codegen
  - spawn
  - sync-thread
  - io
  - capture
  - bad-cpp
  - fixed
---

# [x] bug-224 —— `sync thread` 内 spawn 未写 `io: Io` 形参但 body 引用 io：`'io' is not captured`

> **一句话摘要**：协程 block-form spawn（`genSpawnStmt`）有 #46 逻辑：body 引用外层 `io` 而形参未声明 `io` 时，自动追加 `aura_rt::Io& io` 形参并在调用处传 `io`。`sync thread` 块内走的是 `genSpawnAsThread`（另一条路径）——只处理**显式** `io` 形参（`hasIo` → `&io` 捕获），不做 `bodyRefsIo` 检测与自动 `&io` 捕获 ⇒ body 里的 `io` 未捕获，g++ 报 `'io' is not captured`。

## 1. 现象（Lead 实测 2026-12-20，HEAD `71fec43`；探针 `scripts/_tmp/lead_verify_b223_b224/`）

探针 `noio_thread.aura`（外层 `main(io: Io)` 有 io；spawn 形参列表只写 `(sh: Shape)`，body 用 `io.println`）：
```aura
interface Shape { area() -> int }
type Sq = { s: int }
fun (self Sq impl Shape) area() -> int { return self.s * self.s }
fun main(io: Io) {
    let sq: Sq = { s = 3 }
    sync thread {
        spawn (sh: Shape) {
            io.println("area=" + str(sh.area()))
        }(sq)
    }
    io.println("done")
}
```
- 当前 GEN=1：g++ `error: 'io' is not captured`（生成 `_stx.submit([...]() mutable { ... io.println(...) ... })`，捕获列表无 `&io`）。
- 协程版对照 `noio_coro.aura`（同源码 `sync thread` 换 `sync`）：**GEN=0 RUN=0 `area=9` / `done`**（`genSpawnStmt` 的 #46 自动追加 `Io& io` 形参并传 `io`）。
- 外层无 io（`worker()` 无 io 形参，`noio_thread_noio_outer.aura` / `noio_coro_noio_outer.aura`）：两版当前都 GEN=1，Sema `undefined identifier 'io'`（干净；修复后应保持，不得回归为 g++ 错）。
- 显式 io 形参（`spawn (sh: Shape, io: Io) {...}(sq, io)`）当前正常（bug-221 探针 `area=9`+`done`）。

## 2. 根因
- `genSpawnAsThread`（`src/CodeGen/StmtSpawn.cpp:748-917`）：
  - 参数循环里 `if (params[i].name == "io") { hasIo = true; continue; }`（`:780-784`），捕获列表末尾 `if (hasIo) { ... cpp << "&io"; }`（`:847-851`）；**只有显式 io 形参**才捕获 `&io`。
  - 没有 `genSpawnStmt` 的 `bodyRefsIo` 检测（`:108-116`：`IdRefCollector` 收集 body 的 `io` 引用，穿透嵌套 spawn/闭包保守收集）与按需自动捕获/校验（`:118-125` 外层 io 检查 + 追加 `Io& io` 形参；`:172-175` body 期间 `C.fn.ioInScope_` 置位供嵌套 spawn；`:250` 传 io）。
  - 因此 body 未声明 `io` 形参时生成码引用裸 `io`，线程 lambda 未捕获 ⇒ g++ `'io' is not captured`。

## 3. 影响范围
- `sync thread` 块内 block-form spawn：形参列表无 `io`、body（含嵌套 spawn/语言闭包）引用外层 `io` 的形态。
- 显式 `io: Io` 形参的 sync thread spawn（当前正常）、协程版（已有 #46）、调用形态 `spawn f(...)`（`genSpawnCallAsThread` 已有自己的 io 处理，需确认不回归）、外层无 io（Sema 拒绝，保持）。

## 4. 修法方向（待实施；对齐 `genSpawnStmt` #46，单源优先）
- `genSpawnAsThread` 中补 `bodyRefsIo`：`!hasIo` 时用 `IdRefCollector` 收集 `stmt.body` 的引用（与 `genSpawnStmt:110-116` 同形、同口径，穿透嵌套 spawn/闭包），`bodyRefsIo = refs.contains("io")`。
- 外层 io 校验：若 `(hasIo || bodyRefsIo) && !C.fn.ioInScope_` → 与 `genSpawnStmt:118-122` 同文案干净报错：`spawn requires an 'io' variable in the enclosing scope; add an 'io: Io' parameter to the enclosing function`。（注意：当前 `hasIo && !ioInScope_` 校验在 `:835-841` 且在 `cpp << "_stx.submit(["` 之后才 return——补 `bodyRefsIo` 校验时建议移到写任何 `cpp` 之前，避免半截代码；或按既有风格处理，说明理由。）
- 捕获列表：`if (hasIo || bodyRefsIo)` 时末尾加 `&io`（`hasIo` 当前已加；把条件合并即可；注意与 `captureItems` 的分隔逗号）。
- body 生成期间 `C.fn.ioInScope_ = true`（save/restore，对齐 `genSpawnStmt:174-175,218`）——使嵌套 spawn 的外层 io 判定正确。
- 不改 `genSpawnStmt`（协程版已正常）；不改调用形态 `genSpawnCallAsThread`（除非确认同缺口，回报说明）；不扩重构。
- 注意 `hasIo` 检测在参数循环内（`:780-784`）先于捕获列表生成，`bodyRefsIo` 需要 `body` 收集（在参数循环外/前即可）。

## 5. 回归验证清单（待补）
- [ ] 新增 compile+run 测试（建议 `test/codegen/test_codegen_spawn_call.cpp`，既有断言 0 改动）：`sync thread` 内 `spawn (sh: Shape) { io.println(...) }(sq)`（无 io 形参）→ 编译运行 `area=9`+`done`（生成码含 `&io` 捕获）。
- [ ] 探针：`noio_thread.aura` → GEN=0 RUN=0 `area=9`+`done`；`noio_coro.aura` → 不回归 `area=9`+`done`；`noio_thread_noio_outer.aura`/`noio_coro_noio_outer.aura` → 保持 GEN=1 且 Sema 诊断 `undefined identifier 'io'`（无 g++ 错）。
- [ ] bug-221 探针不回归：`f206_thread_view.aura` → `area=9`+`done`；`b221_viewvar_thread.aura`、`b221_autobind_view_thread.aura` → `area=9`+`done`；`probe_spawn_thread_callable/main.aura` → `Pair(4)`+`done`。
- [ ] 既有 sync thread / spawn / closure 测试全绿（`CodeGenSyncThread.*`、`CodeGenSpawnCall.*`、`CodeGenSpawnLetCoro.*`、`SemaSpawn.*` 等）；全量 `aura_tests`（2342+新增，报 N/N/0）；used 6/6；md5 不变；example 23 产物 A/B 23/23 零漂移。

## 6. 附加资源
- 探针：`scripts/_tmp/lead_verify_b223_b224/noio_thread.aura`、`noio_coro.aura`、`noio_thread_noio_outer.aura`、`noio_coro_noio_outer.aura`；原 worker 探针 `scripts/_tmp/b221/b221_noio_thread.aura`。
- 相关代码：`src/CodeGen/StmtSpawn.cpp` 的 `genSpawnAsThread`（:748-917；`hasIo` :780-784、`:835-841`、`&io` :847-851）、`genSpawnStmt` #46（:108-125、:172-175、:250）、`genSpawnCallAsThread`（:495+ 的 io 处理）。
- 修复记录：bug-221 笔记 §6；`scripts/f24_b221_fix_notes.md`。

---
**当前状态**：`2026-12-20` 已修（fixed；提交 `57c3bd8`，见 §7 修复记录）

## 7. 修复记录（2026-12-20，提交 `57c3bd8`，f24-b6-scout 实施 + Lead 独立复验）

**修法**（`src/CodeGen/StmtSpawn.cpp` `genSpawnAsThread`）
- 补 `bodyRefsIo`（`IdRefCollector` 收集 body，穿透嵌套 spawn/闭包，`!hasIo` 时；同 `genSpawnStmt` #46）。
- 外层 io 校验前移到写任何 `cpp` 之前：`(hasIo || bodyRefsIo) && !C.fn.ioInScope_` → 同 `genSpawnStmt` 文案 `spawn requires an 'io' variable in the enclosing scope; add an 'io: Io' parameter to the enclosing function`（并还原 `ioSync_`/`isCoroutine` 后 return）；`_stx.submit([` 的写出后移到参数循环 + io 校验之后（错误路径不再留半截代码）。
- 捕获列表末尾条件改为 `hasIo || bodyRefsIo` → `&io`；body 生成期间 `C.fn.ioInScope_ = true`（save/restore）。
- 未改 `genSpawnStmt`/`genSpawnCallAsThread`。

**新增测试**：`test/codegen/test_codegen_spawn_call.cpp` `ThreadImplicitIoCaptureRuns`（compile+run，`area=9`+`done`，生成捕获含 `&io`）。

**Lead 独立复验**
- `aura_tests.exe`：**2349 tests, 2349 passed, 0 failed**（EXIT=0）；`build`/`test/build` 成功（no work）。
- `f15_used_regression.ps1` ok=6 bad=0；`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 未变；example 23 产物 A/B **23/23 diff=0**。
- 探针：`noio_thread` → `area=9`+`done`（GEN=0/RUN=0）；`noio_coro` → `area=9`+`done`（对照不回归）；`noio_thread_noio_outer`/`noio_coro_noio_outer` → GEN=1 Sema `undefined identifier 'io'`（保持）；221 回归 7 探针全过。

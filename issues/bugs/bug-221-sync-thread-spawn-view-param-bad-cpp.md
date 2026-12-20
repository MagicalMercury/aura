---
type: bug_report
module: src/CodeGen/StmtSpawn.cpp（genSpawnAsThread / sync thread 块内 block-form spawn）
sub_module: `sync thread { spawn (sh: Shape, io: Io) { ... sh.area() ... }(sq, io) }` 接口视图形参生成 `sh.get()->area()`（坏 C++/链接 undefined `Sq::area()`）；`genSpawnAsThread` 未登记视图 valueType、未做 record→view 显式实参转换
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-20
discovered_by: bug-217 修复时附加探针发现（f24-b6-scout）；Lead 复核确认
related_issues:
  - bug-217（block-form 协程 spawn 同类三面已修 `30091a7`；本条是 sync thread 线程版的同型残留）
  - bug-206（spawn 形参 GC 根化）
  - bug-42（spawn 显式实参根化）
tags:
  - codegen
  - spawn
  - sync-thread
  - interface-view
  - bad-cpp
  - fixed
---

# [x] bug-221 —— `sync thread` 内 block-form spawn 的接口视图形参仍是坏 C++

> **一句话摘要**：bug-217 修好了协程 block-form spawn 的「视图形参 valueType / record→view 实参转换 / 帧号」，但 `sync thread` 块内走的是 **`genSpawnAsThread`**（另一条生成路径）：它的形参没有登记 `C.types.valueTypeVarNames_`（→ `sh.get()->area()`），也没有把 record 实参转成接口视图；`sync thread` 用 `(sh: Shape, io: Io)(sq, io)` 形态时生成 `sh.get()->area()`，链接报 `undefined reference to 'Sq::area()'`。

## 1. 现象（2026-12-20 实测，HEAD `2a03482`+217/218 修复前；Lead 独立复跑确认）

探针：`scripts/_tmp/b217_fix/f206_thread_view.aura`
```aura
interface Shape { area() -> int }
type Sq = { s: int }
fun (self Sq impl Shape) area() -> int { return self.s * self.s }
fun main(io: Io) {
    let sq: Sq = { s = 3 }
    sync thread {
        spawn (sh: Shape, io: Io) {
            io.println("area=" + str(sh.area()))
        }(sq, io)
    }
    io.println("done")
}
```
- `aurac ... --cpp out.cpp` gen rc=0；g++ 链接失败：`undefined reference to 'Sq::area()'`（生成码 `sh.get()->area()`，把视图值当 ViewRoot 句柄 + 指针访问；record 实参也未转视图）。
- worker 附注：不带 `io: Io` 形参的 `sync thread` 版另有既有 `'io' is not captured` 错误（未在本条范围展开，修时一并检查）。
- 对照：协程 block-form spawn（同一源码把 `sync thread` 换 `sync`）在 `30091a7` 后输出 `area=9`/`done`（bug-217 已修）。

## 2. 根因（方向）
- `src/CodeGen/StmtSpawn.cpp` 的 `genSpawnAsThread`：形参处理只做 GC 指针/函数型登记（对照 `genSpawnStmt` 的 217 修复：`valueTypeVarNames_` 登记、`viewRootVarNames_` 不登记）；`spawnParamRoots`/`_rf.add(&sh.self)` 的线程版根化是否已覆盖待核对。
- 显式实参路径未做 record→interface-view 转换（同样参照 `genSpawnStmt` 的 217 修复 ③：`genRecordToViewIIFE` + `makeIfaceViewMarker`）。
- 另：线程版形参列表/引用 `io` 的捕获判定若有不一致，修时顺带核对（但不要扩成无关重构）。

## 3. 影响范围
- `sync thread { spawn (view: Iface, ...) { ... }(...) }` 的接口视图形参（线程版 block-form spawn）；协程版已修。
- 其余 `sync thread` spawn 形态（普通 GC 形参/调用形态）不在本条范围（但需回归）。

## 4. 修法方向（待排批）
- 让 `genSpawnAsThread` 与 `genSpawnStmt` 共用/对齐同样的形参登记与实参转换逻辑（**单源优先**，避免第三套拼法；按实际情况最小改）：
  - body 生成期间把接口视图形参（`isIfaceViewTypeName(mapParamType(*p.type))`）按 Aura 原名登记 `C.types.valueTypeVarNames_`，body 后恢复；**不要**加 `viewRootVarNames_`（除非线程版形参确实是 ViewRoot 句柄形态——按线程版生成码确认；探针显示当前是 `sh.get()`，说明有 viewRoot 登记或句柄语义需核对）。
  - 显式实参形参为接口视图、实参 inferred 为 `RecordSemType` 时用 `genRecordToViewIIFE` 转换（视图值实参原样）。
- 回归：`f206_thread_view.aura` 编译链接运行输出 `area=9`/`done`；`scripts/_tmp/lead_b217_218/b217/f206v.aura`、`f206_viewvar.aura` 仍 `area=9`/`done`（217 不回归）；`sync thread` 既有测试（`CodeGen.SyncThreadSpawn*`、`test_codegen_sync_thread.cpp`、`test_sema_spawn.cpp`）全绿；全量 `aura_tests` + used + example A/B（预期 23/23 零漂移）。

## 5. 附加资源
- 探针：`scripts/_tmp/b217_fix/f206_thread_view.aura`（worker 提供）；Lead 复跑日志在 `scripts/_tmp/b217b218_lead_p/thview.log`。
- 修复记录：`issues/bugs/bug-217-spawn-explicit-arg-frame-id-and-view-param-value-semantics.md` §8；`scripts/f24_b217_b218_fix_notes.md` §五-3。
- 相关代码：`src/CodeGen/StmtSpawn.cpp` 的 `genSpawnAsThread` 与 `genSpawnStmt`（217 修复处）。

---
**当前状态**：`2026-12-20` 已修（fixed；提交 `c165542`，见 §6 修复记录）

## 6. 修复记录（2026-12-20，提交 `c165542`，f24-b6-scout 实施 + Lead 独立复验）

**修法**（`src/CodeGen/StmtSpawn.cpp` `genSpawnAsThread`，+49 行）
- 接口视图显式形参（`mapParamType` 经 `isIfaceViewTypeName`）：实参 `RecordSemType` 且 canonicalName 非空 → `genRecordToViewIIFE` 转视图值（与 `genSpawnStmt` bug-217 ③ 同源）；视图实参（外层 ViewRoot 变量经 `genExpr` 取 `.get()`）透传。
- 捕获为 `pname = aura_rt::ViewRoot<paramCpp>(expr, Global)`（跨线程安全：提交线程构造、worker 线程使用/析构；不登记 `gcRootTypes_`/`heapInitNames`），并 `valueGuards` 屏蔽外层同名 GC 根表残留。
- body 期间 save/restore 三表并登记：`valueTypeVarNames_`（Aura 原名 → `.` 访问）、`viewRootVarNames_` + `viewRootTypes_`（safeName → 视图 C++ 类型 → `sh.get()` 取最新 self）。
- 未改 `genSpawnStmt`/`crossThreadCaptureItem`/runtime。

**新增测试**（`test/codegen/test_codegen_spawn_call.cpp`，既有断言 0 改动，compile+run）：`ThreadExplicitRecordToViewParamRuns`（`ViewRoot<Shape>`/`SqShape::view`/`sh.get().area()`，反面断言无 `GcRootHandle` 捕获/无 `sh.get()->area()`）、`ThreadExplicitViewVarArgRuns`、`ThreadAutoBindViewParamRuns`。

**Lead 独立复验**
- `aura_tests.exe`：**2340 tests, 2340 passed, 0 failed**（EXIT=0）；`build`/`test/build`/`runtime/build` 均成功（no work）。
- `f15_used_regression.ps1` ok=6 bad=0；`example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 未变。
- example 全量 23 产物 A/B vs `scripts/_tmp/b217b218_lead_ab/`：**23/23 diff=0**（Lead 新产物 `scripts/_tmp/f24_b221_lead_ab/`）。
- 探针（Lead 复跑 `scripts/_tmp/lead_verify_b221/final/`）：`f206_thread_view` → `area=9`+`done`（GEN=0/RUN=0；生成 `sh = aura_rt::ViewRoot<Shape>(…, Global)`、`SqShape::view(_ad)`、`sh.get().area()`）；`f206v`/`f206_viewvar` → `area=9`+`done`；`f206_recordarg` → `x=3`+`done`；`b221_viewvar_thread`/`b221_autobind_view_thread` → `area=9`+`done`；`probe_spawn_thread_callable` → `Pair(4)`+`done`。

**残留**（子代理发现，另案/未修）
- 同名自动绑定 + 外层 record 作视图形参（`let sh: Sq` 无实参 `spawn (sh: Shape, ...)`，Sema 同名绑定不校验类型）：线程版该路径仍按旧堆捕获、无 record→view。
- 无 `io: Io` 形参的 sync thread spawn 引用 io 仍既有 `'io' is not captured`（不属本条）。

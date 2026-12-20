---
type: bug_report
module: src/CodeGen/StmtSpawn.cpp（genSpawnAsThread / sync thread 块内 block-form spawn）
sub_module: `sync thread { spawn (sh: Shape, io: Io) { ... sh.area() ... }(sq, io) }` 接口视图形参生成 `sh.get()->area()`（坏 C++/链接 undefined `Sq::area()`）；`genSpawnAsThread` 未登记视图 valueType、未做 record→view 显式实参转换
status:
  - pending_fix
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
  - pending
---

# [ ] bug-221 —— `sync thread` 内 block-form spawn 的接口视图形参仍是坏 C++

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
**当前状态**：`2026-12-20` 登记（pending_fix；bug-217 修复时附加探针发现，Lead 复核确认；待排修/待裁）

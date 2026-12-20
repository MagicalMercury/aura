---
type: bug_report
module: src/CodeGen/StmtSpawn.cpp（genSpawnStmt 的 FrameIdGuard 生命周期 + 视图形参类型表登记）
sub_module: spawn 显式实参的 GC 根化 IIFE 引用协程 lambda 内的 `_rf_N`（未声明）+ 接口视图形参体内方法调用发 `->`
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-15
discovered_by: 批 G bug-206 探针补测（s6fix3-worker）
related_issues:
  - bug-206（block-form spawn 协程形参 GC 根化）
  - bug-42（spawn 显式实参 genGcRootedArgs 保护）
  - bug-171
tags:
  - codegen
  - spawn
  - interface-view
  - frame-id
  - pending
---

# [x] bug-217 —— spawn 显式实参 GC 根化 IIFE 引用未声明的 `_rf_N` + 接口视图形参体内发 `->`

> **一句话摘要**：`spawn (sh: Shape) { ... }(sq)`（record 实参 → 接口视图转换）实测生成坏 C++：
> ① 实参根化/视图转换 IIFE 写在 lambda **外**，却用了 spawn lambda 体内的帧号 `_rf_3`
> ⇒ `'_rf_3' was not declared in this scope`；
> ② lambda 体内视图形参调用方法生成 `sh->area()`（`base operand of '->' has non-pointer type 'Shape'`）
> ——spawn 视图形参没登记 valueType 语义。② 连带使任何 spawn 接口视图形参的 body 都编不过（与 ① 独立）。

## 1. 现象（实测，2026-12-15，bug-206 修复后）

探针：`scripts/_tmp/b27/f206/f206v.aura`

```aura
interface Shape { area() -> int }
type Sq = { s: int }
fun (self Sq impl Shape) area() -> int { return self.s * self.s }
fun main(io: Io) {
    let sq: Sq = { s = 3 }
    sync {
        spawn (sh: Shape) {
            gc_force()
            io.println("area=" + str(sh.area()))
        }(sq)
    }
    io.println("done")
}
```

`aurac f206v.aura` 编译失败（g++）：
```
f206v.cpp:140:47: error: '_rf_3' was not declared in this scope; did you mean '_rf_2'?
  140 |     aura_rt::RootFrame::Scope _rfScope_iife_3(_rf_3);
f206v.cpp:157:40: error: base operand of '->' has non-pointer type 'Shape'
  157 |     auto _a0_1 = (aura_rt::string_of(sh->area()));
```

生成码关键片段：
```cpp
aura_rt::RootFrame _rf_2;                       // sync 域帧
[&]() -> auto {
    aura_rt::RootFrame::Scope _rfScope_iife_3(_rf_3);   // ← 实参 IIFE 在 lambda 外，却用 _rf_3
    auto _a2_0 = (sq.get());
    _rf_3.add((aura_rt::GcObject**)&_a2_0);
    return aura_rt::requireSync()->addTask([](Shape sh, aura_rt::Io& io) -> aura_rt::task<void> {
        aura_rt::RootFrame _rf_3;               // ← spawn lambda 自己的帧号
        _rf_3.add((aura_rt::GcObject**)&sh.self);
        ...
        auto _a0_1 = (aura_rt::string_of(sh->area()));  // ← 视图值被发成指针访问
```

## 2. 根因

### 2.1 实参根化 IIFE 用了 lambda 帧号（`StmtSpawn.cpp` `FrameIdGuard` 生命周期）

- `genSpawnStmt` 在 `:136` 构造 `FrameIdGuard _fg(*this, out);`（分配 spawn lambda 的帧号 `_rf_3`），
  但该 guard 是**函数局部**，直到 `genSpawnStmt` 返回才析构并恢复 `currentFrameId_`。
- 实参（`stmt.args`）在 `:203` 才 `genExpr` + `:204` `genGcRootedArgs`（函数末尾）——此时
  `currentFrameId_` 仍是 lambda 的 `_rf_3`，而生成的文本落在 lambda **外**（sync 域帧 `_rf_2` 的作用域）
  ⇒ IIFE 引用未声明的 `_rf_3`。
- 只有实参需要 IIFE 根化/转换时触发（如 record → 接口视图转换、复合表达式）；纯裸变量实参不触发。
  与 bug-206 的形参就地根化无关（bug-206 改动只在 lambda 体内加 `.add(&形参)`）。

### 2.2 视图形参未登记 valueType/ViewRoot 语义

- `genSpawnStmt` 的形参类型表只做了 `gcRootTypes_` 屏蔽（guards）与 fun 形参 `callableObjVars_`
  （bug-75），**没有**像 `genFunDecl`/`registerRawParamTracking` 那样对视图形参登记
  `valueTypeVarNames_`（`.` 访问 / 值语义）。⇒ body 内 `sh.area()` 被当成 record 指针 `sh->area()`。
- 在 bug-206 修法里视图形参的**根**已就地 `_rf.add(&sh.self)`（正确），但 `->` 仍使该形态不可编译。

## 3. 影响范围

- ① 仅 spawn **显式实参**需要 GC 根化/视图转换 IIFE 的形态（spawn 调用形式不同，走另一套 captured freeVars）；
- ② 所有以**接口视图**为 spawn 形参的 block-form spawn 体内方法调用。
- `spawn` 普通 GC 指针形参（channel/record/string）与 `spawn` 调用形态不受影响。

## 4. 修法方向（待排批，本批只登记）

- ① 把实参生成移到 `FrameIdGuard` 作用域之外，或在生成实参前显式恢复外层帧号
  （`FrameIdGuard` 析构/提前作用域）；并核对 `genGcRootedArgs` 的 IIFE 帧号与实参位置一致。
  代价：小，但要查 `spawn (args)` 其它实参形态（bug-42）是否有同样帧号泄漏。
- ② 视图形参在 body 生成期间登记 `valueTypeVarNames_`/`viewRootVarNames_`/`viewRootTypes_`
  （save/restore），或至少 valueType 语义；与 genFunDecl 同源。
  代价：小-中；需回归 spawn 既有测试与 `SemaFunctions`/`CodeGen` 方法调用断言。
- bug-206 的 `.self` 根化可保留（修好后即生效）。

## 5. 回归验证清单（待修时补）

- [ ] `scripts/_tmp/b27/f206/f206v.aura` 编译链接通过，输出 `area=9` / `done`
- [ ] `spawn (ch: channel<int>, n: int) { ... }(ch, 3)` 等既有显式实参形态产物/断言不变
- [ ] `CodeGen` 全类 / `SemaSpawn` 不回归
- [ ] spawn 视图变量（非 record 转换实参）与方法/字段访问正常

## 6. 附加资源

- 探针：`scripts/_tmp/b27/f206/f206v.aura`（+ 生成码 `f206v.cpp:140/:157`）
- 相关代码：`src/CodeGen/StmtSpawn.cpp`（`genSpawnStmt` `:136` FrameIdGuard、`:203-209` 实参生成、`:177-249` 形参 guards）
- 对照：`f206s.aura`（string 形参 + gc_force 正常 `s=hello-world`）；`f206any.aura`（Any 形参 Sema 报 `type 'Any' has no method 'as_int'`，另面）

---
**当前状态**：`2026-12-20` 复现确认仍 **pending_fix**（feature-24 收尾后 HEAD `12c1351` 快照 aurac 实测，只读排查；另发现第 ③ 面：显式实参缺 record→view 转换）。

## 7. 2026-12-20 只读排查更新（HEAD `12c1351` 快照 aurac；Lead）

- **① 帧号**仍复现：`scripts/_tmp/lead_b217_218/b217/f206v.aura` build=1，`gen/f206v.cpp:140` `'_rf_3' was not declared`、`:142` `_rf_3.add`（IIFE 在 lambda 外）。根因坐标（现代码）：`src/CodeGen/StmtSpawn.cpp:139` `FrameIdGuard _fg(C, out)` 作用域覆盖到函数尾；实参 `:248` `genGcRootedArgs(gcArgs, out.str(), true, c)` 时当前帧号仍是 spawn lambda 帧。`genGcRootedArgs` 的 `iifeScopeGuardStmt`（`src/CodeGen/ExprClosure.cpp:95`）用 `C.fn.currentFrameId_` 拼 `_rfScope_iife_N(_rf_N)`。
- **② 视图形参 valueType** 仍复现（独立形态）：`f206_viewvar.aura`（`let v: Shape = sq; spawn (sh: Shape){ sh.area() }(v)`）build=1，仅 `sh->area()` 错。根因坐标：`StmtSpawn.cpp` 形参循环只登记 `callableObjVars_`/屏蔽 `gcRootTypes_`，未登记 `C.types.valueTypeVarNames_`（对比 `CgDeclEmitter::registerRawParamTracking` `DeclFun.cpp:50-56`；`ExprMethodCall.cpp:618` 只认该表）。**不要加 `viewRootVarNames_`**（会生成 `sh.get()`；spawn 形参是裸 `Shape` 值结构体，根由 bug-206 的 `_rf.add(&sh.self)` 负责）。
- **③ 新发现（原笔记未记）**：`f206v.aura` 还报 `:165` `no match for call to '(lambda) (Sq*&, aura_rt::Io&)'` —— 显式实参 `sq` 仍是 `Sq*`，**未做 record→接口视图的隐式转换**（`StmtSpawn.cpp:239-248` 的 `gcArgs` 仅 `genExpr` + `genGcRootedArgs`；普通调用点有 `genRecordToViewIIFE` 如 `StmtLet.cpp:839`）。修 217 时需一并处理（或另立条目）。
- 完整记录：探针在 `scripts/_tmp/lead_b217_218/`，分析 `scripts/f24_b217_b218_investigation.md`。


## 8. 修复记录（2026-12-20，`30091a7`；含排查第 ③ 面）

- **改动**：`src/CodeGen/StmtSpawn.cpp`（`genSpawnStmt`；+45/-2）：
  1. **① 帧号**：构造 `FrameIdGuard` 前保存外层 `currentFrameId_`/`frameEmitted_`；lambda 体与收尾 `}(` 写完、生成显式实参前恢复（`FrameIdGuard` 栈/析构不变）。`_rfScope_iife_3(_rf_2)` + `_rf_2.add(...)` 正确。
  2. **② 视图形参**：body 生成期间把接口视图形参按 Aura 原名（与 `ExprMethodCall` 的 `id->name` 同形）登记 `C.types.valueTypeVarNames_`，body 后恢复整个集合；不碰 `viewRootVarNames_`（根化仍由 bug-206 `_rf.add(&sh.self)`）。生成 `sh.area()`（`.`）。
  3. **③ record→view 实参**：显式实参在形参为接口视图且实参 inferred 为 `RecordSemType` 时调用 `genRecordToViewIIFE(argCode, rt->canonicalName, mapParamType(...))`；视图值实参原样传、不二次包装；转换后的实参用 `makeIfaceViewMarker` 标记后交给 `genGcRootedArgs`。Sema 无需改动（`checkSpawnStmt` 已校验并填 `inferredType`）。
- **测试**（`test/codegen/test_codegen_spawn_call.cpp` +105 行，3 个 compile+run）：`ExplicitHeapArgIifeUsesOuterFrameRuns`、`ExplicitViewParamUsesDotRuns`、`ExplicitRecordToViewArgRuns`；既有断言 0 改动。
- **验收（Lead 独立复跑 2026-12-20）**：三套 build no work；`aura_tests` **2324/2324/0**（含 218 的 +1 rt 与 217 +3）；used 6/6；md5 未变；example 23 产物与 `scripts/_tmp/b215fix_lead_ab/` **23/23 逐字节一致**（无漂移）；探针 `f206v.aura`→`area=9`/`done`、`f206_viewvar.aura`→`area=9`/`done`（Lead 用 `scripts/_tmp/b217b218_lead_p/` 重跑）。
- **残留（另立 bug-221）**：`sync thread` block-form spawn 的接口视图形参仍是同类坏形态（`genSpawnAsThread` 未登记 valueType、未做 record→view 转换）—— 探针 `scripts/_tmp/b217_fix/f206_thread_view.aura` 仍 `undefined reference to Sq::area()`（Lead 复核确认）。见 `issues/bugs/bug-221-sync-thread-spawn-view-param-bad-cpp.md`。
- 证据：`scripts/f24_b217_b218_fix_notes.md`；探针 `scripts/_tmp/b217_fix/`、`scripts/_tmp/b217b218_lead_p/`。

---
type: bug_report
module: src/CodeGen（spawn 协程参数根化）+ runtime/builtin/channel.h（A3 暴露）
sub_module: spawn 协程的捕获/参数在挂起期间无 GC 根 ⇒ gc_force() 后 GC 对象（Channel）被回收/搬运
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-14
discovered_by: 批 A3 回归修复（f15-impl）
related_issues:
  - 批 A3（channel<T> 元素 GC 不可见 —— 本轮修复；本条是修完后 gc_force 暴露的下一个问题）
  - bug-204（ThreadChannel::Inner 同类面）
  - bug-205（IOCP read_file 结果无根）
tags:
  - gc
  - coroutine
  - spawn
  - channel
---

# [x] bug-206 —— spawn 协程参数挂起期间无 GC 根：`chan_cap_full` 的 `gc_force()` 崩

> **一句话摘要**：cap=1 的 `channel<Box>` + producer/consumer 两个 `spawn`：
> 不加 `gc_force()` 时完整通过（`got: item0/item1/item2/done`）；
> **加了 `gc_force()` 就 0xC0000005**。指向「`spawn` 协程帧的参数 `ch` 在协程挂起期间
> 没有被登记进任何 GC 根」—— Channel 现在是 GC 对象（A3 方案 A 后），被 GC 回收/搬运后
> `ch` 悬垂。

## 1. 现象（实测，2026-12-14）

| 探针 | 内容 | 结果 |
| :-- | :-- | :-- |
| `scripts/_tmp/a3/chan_cap_full.aura` | cap=1 + 3 send + `spawn` consumer 里 `gc_force()` | **rc=-1073741819** |
| `scripts/_tmp/a3/chan_cap_full_nogc.aura` | 同上，**去掉 `gc_force()`** | **rc=0：`got: item0/item1/item2/done`** |
| `scripts/_tmp/a3/chan_min_cap1_explicit.aura` | cap=1、2 send、`spawn`、无 gc_force | rc=0 `a=1/b=2/done` |
| `scripts/_tmp/a3/chan_gc.aura` | cap=4、send + gc_force + receive（**无 spawn**） | rc=0 `got: [payload-...]` |

⇒ 只在「spawn + gc_force」组合崩；无 spawn 的 gc_force 通过（main 协程的 `ch` 有 `FrameSlot` 根化）。

## 2. 根因（方向，**待确认**）

生成码（`chan_min_cap1_explicit.cpp:70-97`）里 spawn 协程：
```cpp
aura_rt::FrameSlot<aura_rt::Channel<int32_t>*> ch(_rf_1, ch_raw);   // ← main 帧里根化 ✓
aura_rt::requireSync()->addTask([](aura_rt::Channel<int32_t>* ch) -> task<void> {
    aura_rt::RootFrame _rf_2;
    ...
    auto _a0_0 = (ch); _rf_2.add((GcObject**)&_a0_0);   // ← 只登记 IIFE 局部，不是协程参数 `ch`
    ...
}(ch.get()));
```

- 协程参数 `ch` 是**协程帧（C++ 堆）里的成员**，GC 不扫 C++ 堆；
- `_rf_2.add(&_a0_0)` 登记的是 **IIFE 局部**的地址（`_rfScope_iife_1` 析构即摘除）——
  挂起期间不在根表里；
- A3 之前 `Channel` 是 `new` 的永不回收对象 ⇒ 不暴露；A3 之后 `Channel` 是 GC 对象
  ⇒ `gc_force()` 若回收/搬运它，`ch` 悬垂。

⚠️ **待确认**：也可能是 `sendPool_` 里的 `Box*` 值未被扫（`ChannelBuf<Box*>::desc()`
按 `is_pointer_v` 走了 `isPtrArray` 分支，理论上应扫），或 `senders_` 的 handle 相关。
判定实验建议：把 `chan_cap_full` 的 `Box` 换成 `int`（无 GC 指针）看是否仍崩 ——
若仍崩 ⇒ 是 `Channel*` 本身（`ch` 参数）未根化；若不崩 ⇒ 是元素值未扫。

## 3. 为什么重要 / 与本条的关系

A3 把 `Channel` 从「永不回收的 `new` 对象」变成 GC 对象 ⇒ **所有持有 `Channel*` 的
协程帧/参数都必须被根化**。`spawn` 参数根化是 CodeGen 面（`StmtSpawn.cpp`），
不在 A3 的 `channel.h`+`ExprCall.cpp` 改动范围内 ⇒ 登记为独立缺陷。

## 4. 修法方向

- CodeGen：`spawn` 协程的**参数**（`task` 函数的形参、捕获）应像 `_rf_N` 一样登记进
  RootFrame，或改用 `GcRootHandle`（跨协程挂起窗口的根）。
- 现有先例：`StmtSpawn.cpp:443-445` 的 `crossThreadCaptureItem` 对 **thread** spawn 的
  free 变量走 Global 根；但**同线程协程 spawn（`sync { spawn ... }`）**的形参没有同等处理。

## 8. 修复记录（批 G，2026-12-15）

### 8.1 改动（`src/CodeGen/StmtSpawn.cpp`，block-form spawn `genSpawnStmt`）

| 位置 | 改动 |
| :-- | :-- |
| `:40-73` | 新增形参分类 `SpawnParamRoot`（`Gc` / `View` / `Any`）：按 `mapParamType` 判 `isGcPointerType` / `isIfaceViewTypeName` / `"aura_rt::reflect::Any"`，记录形参名与**形参内 GC 指针成员的地址表达式**（`ch` / `sh.self` / `v.v.p`）。 |
| `:136-141` | 在 lambda 体 `FrameIdGuard` 之后（`RootFrame _rf_N;` 已发、任何挂起点/任何 `RootFrame::Scope` 之前）逐形参发 `_rf_N.add((aura_rt::GcObject**)&<addrExpr>);`。 |
| 单测 `test/codegen/test_codegen_concurrency_gc.cpp`（suite `CodeGen`） | 新增 `SpawnCoroutineParamsRootedInPlace`：断言 spawn lambda 内出现 `.add((aura_rt::GcObject**)&ch);`，非 GC 形参 `n` 不被 root，且形参仍是裸指针用法（不改名、不 `.get()`）。 |

### 8.2 为什么选「就地根」而不是 `FrameSlot` 形态

- 第一种实现（照 genFunDecl：形参改名 `_raw` + `FrameSlot<decltype(ch_raw)> ch(...)` + 体内 `.get()`）行为正确
  （`chan_cap_full` 也通过），但会把既有 3 条 spawn 产物断言转红：
  `SpawnMultiParamChannelFirstNoGet`（NOT_CONTAINS `ch.get()->is_done(`）、`SpawnRecordFirstNoGet`
  （CONTAINS `p->x + x` / NOT_CONTAINS `p.get()->x + x`）、`SpawnClosureForInCoroChannelCoAwaitReceive`
  （CONTAINS `co_await ch->receive`、`ch->is_done()) break`）——它们锁的是旧「形参是裸指针、不得 `.get()`」签名的形态。
- 改用笔记 §4 建议的 `_rf_N.add((GcObject**)&ch)`：形参在协程帧内的地址在协程存活期间稳定，
  mark 沿该槽读对象、compact 把转发地址**写回形参成员本身** ⇒ 体内原始写法（`ch->send` / `p->x` / `co_await ch->receive`）
  挂起前后都读到最新指针。**零形参改名、零 body 写法变化、既有断言一条不改全部转绿**；生成码只多一行 `_rf_N.add(...)`。
- 作用域：槽在任何 `RootFrame::Scope` 之前添加 ⇒ 块内 Scope 的 truncate 不会摘掉它；随协程结束由 `RootFrame` 析构清理。
- 覆盖：GC 指针形参（channel/record/string/……）、接口视图形参（根 `.self`，就地根，配合 bug-217 修后生效）、
  Any 形参（根 `.v.p`，与 genFunDecl 的 Any 根同槽位）。非 GC 形参（int/bool/enum/值类型/Io 引用）不登记。
- 不改调用形态 spawn（`genSpawnCallAsCoro`/`AsThread`）与 thread 形态（已有 G4 帧槽/Global 根机制）；
  只补 block-form 协程 lambda 的显式形参。

### 8.3 验收（探针实跑，`scripts/_tmp/b27/b206/`）

| 探针 | 场景 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `a3/chan_cap_full.aura` | cap=1 + 3 send + `spawn` producer/consumer + consumer 内 `gc_force()` | `rc=-1073741819`（0xC0000005） | 编译链接通过，输出 `got: item0` / `got: item1` / `got: item2` / `done`，**rc=0**；生成码含 `_rf_2.add((aura_rt::GcObject**)&ch);`（producer）与 `_rf_3.add((aura_rt::GcObject**)&ch);`（consumer） |
| `a3/chan_cap_full_nogc.aura` | 同上去掉 gc_force | `got: item0/item1/item2/done` rc=0 | 不变 rc=0 |
| `b27/f206/f206s.aura`（新增） | spawn `(s: string)` + 体内 `gc_force()` | （修前同型无根） | `s=hello-world` / `done` rc=0；生成码含 `_rf_N.add((GcObject**)&s);` |
| `b27/f206/f206v.aura`（新增） | spawn `(sh: Shape)`（record 实参 → 视图） | — | **仍有独立缺陷**（`_rf_3` 未声明 + 视图形参 `sh->area()`）：已登记 **bug-217**（pending），非本条（见 §8.5） |
| `b27/f206/f206any.aura`（新增） | spawn `(v: Any)` | — | Sema 报 `type 'Any' has no method 'as_int'`（Any 形参方法集限制，独立面；根化代码已发） |

### 8.4 filter

`CodeGen` 378/0（含 +1 本项单测）、`aura_tests_codegen.exe` **548/0**（全类）；`SemaSpawn` 42/0。
测试总数 2168 → **2169**（+1 本项单测）。未跑全量 `aura_tests` / md5 / `used`（Lead 跑）。
试过 `FrameSlot` 版本时转红的 3 条断言**未修改**，改用就地根后全部保持绿。

### 8.5 遗留

- **bug-217**（新登记）：spawn 显式实参的 GC 根化/视图转换 IIFE 用了 lambda 帧号（`_rf_3` 未声明）+ spawn 接口视图形参体内
  方法调用发 `sh->area()`（值语义未登记）；探针 `scripts/_tmp/b27/f206/f206v.aura`。与本条独立，待 Lead 排批。
- 一个 spawn 形参若为「可选/联合」等带 GC 指针的复合值类型（非指针/视图/Any），本条未覆盖（genFunDecl 亦同口径）。

---
**当前状态**：`2026-12-15` 已修（批 G，待 Lead 复核/提交）

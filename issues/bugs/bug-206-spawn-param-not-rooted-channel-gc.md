---
type: bug_report
module: src/CodeGen（spawn 协程参数根化）+ runtime/builtin/channel.h（A3 暴露）
sub_module: spawn 协程的捕获/参数在挂起期间无 GC 根 ⇒ gc_force() 后 GC 对象（Channel）被回收/搬运
status:
  - pending_fix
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

# [ ] bug-206 —— spawn 协程参数挂起期间无 GC 根：`chan_cap_full` 的 `gc_force()` 崩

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

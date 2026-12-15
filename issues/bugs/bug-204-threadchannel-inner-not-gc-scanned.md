---
type: bug_report
module: runtime/builtin/thread_channel.h
sub_module: ThreadChannel<T>::Inner 是裸 new、内部 std::deque<T> 存元素 ⇒ 与 channel<T> 同类（GC 不可见）
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-14
discovered_by: 批 A3 调研（f15-impl）
related_issues:
  - 批 A3（channel<T> 元素 GC 不可见，本轮修复的那条 —— 同源同类面）
  - bug-144（事件循环退出语义）
  - bug-171（适配器单轨）
tags:
  - runtime
  - gc
  - channel
  - thread
  - feature-level
---

# [x] bug-204 —— ThreadChannel<T>::Inner 非 GC 对象 + std::deque<T> 存元素（同类面）

> **一句话摘要**：`ThreadChannel<T>` 本身已是 `GcObject`（有 `_desc`，`make_thread_channel` 走 `gc_alloc`），
> 但其内部 `Inner` 是 `new` 出来的普通 struct，`std::deque<T> buffer` 的元素 GC 完全看不见
> ⇒ 与批 A3 修的 `channel<T>` 是同一片「非 GC 容器持有 GC 指针」的同类面。

## 1. 现象 / 根因

`runtime/builtin/thread_channel.h`：

| 行 | 内容 | 问题 |
| :-: | :-- | :-- |
| `:105-113` | `ThreadChannel<T>::_desc`（`ptrFieldCount = 0`） | `inner_` 不被扫描 |
| `:119` | `ch->inner_ = new typename ThreadChannel<T>::Inner();` | `Inner` 是裸 `new`，不在 GC 堆 |
| `:39` | `std::deque<T> buffer;` | 元素若含 GC 指针 ⇒ GC 看不见 ⇒ 与 bug-A3 完全同型 |

## 2. 为什么现在没炸 / 何时会炸

`ThreadChannel` 主要在 `sync thread`（跨线程）路径使用。其元素若是 record / string（含 GC 指针），
在**并发 GC 周期**下 `buffer` 里的值可能被回收/搬运 ⇒ 读悬垂。当前测试多用
`int` / 小规模或未触发 GC，故未暴露。⚠️ 与 bug-A3 的差别是：它多了一层
「跨线程 + mutex/cv」的时序，更难稳定复现。

## 3. 修法方向（与 A3 的方案 A 对比）

`Channel<T>` 的修法（`ChannelBuf<T>` GC 块 + `InlineArrayField`）**不能直接照搬**：
`Inner` 持有 `std::mutex` / `std::condition_variable`，**线程原语不能进 GC 堆**
（GC 搬运会破坏地址稳定性 ⇒ UB）。

可能的路线：
1. **Inner 保持 `new`，但把「元素值」搬进 GC 块**（`ChannelBuf<T>`），`Inner` 只持有
   `std::deque<size_t>` 槽位号 + `ChannelBuf<T>*`；
   ⇒ 但 `ChannelBuf<T>*` 存在 `Inner`（非 GC）里 ⇒ GC 从 roots 找不到它 ⇒ **又回到
   「非 GC 对象持有 GC 指针」**的死结。
2. **`ThreadChannel<T>` 自己持有 `ChannelBuf<T>* buf_`**（它是 GcObject，可以挂 ptrField），
   `Inner` 只存整数槽位号/head/len ⇒ GC 顺着 `ThreadChannel` 扫到 buffer；
   但 `Inner` 的 `buffer` 是双端队列的语义（send/recv 跨线程），环形缓冲需要重写。
3. 把 `Inner` 改 GcObject + mutex/cv 改 PIMPL 隔离（新建一个非 GC 的 `InnerLock` 对象，
   由 `Inner` 持有指针）—— 工作量最大。

⇒ 建议按路线 2 设计（等价于 A3 的方案 A：把「元素区」上提到 GcObject 持有者），
但需独立一轮评估。

## 4. 与本条的关系

与本轮 A3（`channel<T>`）**同源**：都是「元素值住在非 GC 容器（std::deque）里」。
A3 已修 `channel<T>`（本轮）；`ThreadChannel` 另开本条，本批**不动**（A3 红线：修复范围只限
`channel<T>`）。编号按 Lead 指示 `bug-204`（`bug-201`..`bug-203` 已被占用）。

## 8. 修复记录（批 G，2026-12-15）

### 8.1 改动（只改 `runtime/builtin/thread_channel.h`；未动 `channel.h` 与 `win_iocp.h`）

| 位置（修后行号） | 改动 |
| :-- | :-- |
| `:1-42` | 头注释：bug-204 根因 + 路线 2 + GC 安全点（元素块上提 / 环形缓冲 / 根化 / 写屏障 / 解锁后 alloc）。 |
| `:44-55` | include：加 `channel.h`（复用 A3 的 `ChannelBuf<T>` 四形态 desc）、`<type_traits>`、`<utility>`；删 `<deque>`。 |
| `:61-70` | `Inner` 只留 `m`/`cv`/`head`/`len`/`cap`/`closed`（整数槽）；`ThreadChannel` 新增 `ChannelBuf<T>* buf_`（GcObject ptrField）。 |
| `:74-116` | `send`：等待条件 `len >= cap`；写入 `(head+len)%cap`（环形）；指针元素写入前 `gc_write_barrier(buf, &slot, val)`（同 `array.tcc:415-418`）；关且空抛错的路径先 `lk.unlock()` 再 `make_runtime_error`；`valueRoot`（指针元素 `GcRootHandle<T> valueRoot(v)` / 接口视图 `GcRootHandle<GcObject*> viewRoot(v.self)`，Ref 模式）在整个等待期间根化形参 `v`（等待循环会 safepoint，GC 搬走后 v 会悬垂）。 |
| `:118-169` | `receive`：环形读 `head % cap`、取出后清槽 `U{}`（指针元素先 `gc_write_barrier(..., nullptr)` 记录 SATB 旧值）；head/len 在锁内更新；**解锁后**再构造 `Optional<U>`（alloc 可能 safepoint/GC，原实现持锁 alloc 既有「等锁线程挡 GC 停靠」风险）；出槽值用 Ref 根化（`GcRootHandle<U> outRoot(out)` / 视图 `outSelfRoot(out.self)`），alloc 期间活且随 compact 更新（不再经 `make_optional` 的按值形参，避免形参副本不随 compact 更新的窗口）。 |
| `:181-184` | `is_done`：`closed && len == 0`。 |
| `:192-205` | `ThreadChannel<T>::_desc`：`ptrOffsets = { offsetof(ThreadChannel, buf_) }`，ptrFieldCount=1；finalizer 仍 `delete inner_`（mutex/cv 不进 GC 堆）。 |
| `:207-224` | `make_thread_channel`：分配 ch 后先 `GcRootHandle<ThreadChannel<T>*> chRoot(ch)`（下面 `gc_tryAlloc` 可能触发 safepoint/compact）；`buf = gc_tryAlloc<ChannelBuf<T>>(desc, sizeof(ChannelBuf) + max(cap,1)*sizeof(T))`，`buf->len = capacity`（整块扫描，空槽 0 安全），写屏障后挂 `ch->buf_`。 |
| `test/rt/test_thread_channel_gc.cpp`（新增，suite `ThreadChannelGc`） | 4 个确定性单测：`StringElementsSurviveMajorGcAndCompaction`、`RingWrapKeepsOrderAndClearsPoppedSlot`、`CloseSemanticsPreserved`、`CrossThreadFifoWithBlockingWait`。 |

### 8.2 语义 / 边界（为什么不是大改、为什么语义不变）

- **跨线程协议零改动**：仍是 `unlock + gc_safepoint + gc_interruptible_sleep(100μs) + lock` 轮询、`cv.notify_all` 提示；`Inner` 的 mutex/cv 仍在 C++ 堆。
- **容量语义等价**：旧 `Inner::buffer`（deque）上限 = `max(cap,1)`（`send` 在 `size>=cap` 时阻塞）；新环形缓冲容量 = `max(cap,1)`，满/空/closed 语义逐条对齐；`cap=0 → 1` 保留。
- **锁内一致性**：`head`/`len`/`closed` 与 `buf_` 槽位的读写全在同一把 `Inner::m` 内；`buf_` 指针本身从 root 句柄更新的 `self` 读出（每轮 safepoint 后不缓存跨 safepoint 的字段值）；锁内不再 `safepoint`/`alloc`，所以「读 `self->buf_` → 写槽」之间 GC 不会搬走 `ChannelBuf`。
- **GC 扫描链**：`ThreadChannel`（roots 可达）→ ptrField `buf_` → `ChannelBuf<T>` desc（四形态照抄 A3/ArrayChunk：指针元素 isPtrArray / 接口视图 self 子偏移 / `Any` kind-aware / 值类型内含指针 / 纯值）→ 元素。
- **写屏障**：`send` 写槽前 `gc_write_barrier(buf, slot, val)`（old→young 记忆集 + 并发标记 SATB 旧值）；`receive` 清槽前 `gc_write_barrier(buf, slot, nullptr)`（记录将被覆盖的旧引用）。与 `array.tcc` 的指针元素路径同口径；A3 的 `channel.h` 未动。
- **额外 GC 安全加固（同条同族，不改变 API/语义）**：
  1. `send` 等待期间根化形参 `v`（等待循环 safepoint 会搬走 C++ 局部副本）；
  2. `receive` 解锁后再 alloc，并用 Ref 根根化出槽值（否则原实现持锁 alloc + 局部 `out` 无根）；
  3. `make_thread_channel` 先根化 `ch` 再分配 `buf`；
  4. 关且空时 `receive` 先解锁再 `make_none`，`send` 先解锁再 `make_runtime_error`（两者都 alloc 会 safepoint/GC）。
- **既有断言零改动**：未改任何测试断言；`CodeGen`/`CodeGenSyncThread`/`CodeGenB7` 全绿。

### 8.3 验收

**A. C++ 级 A/B 探针**（`scripts/_tmp/b27/b204/probe_channel_gc.cpp`，链接 `build/runtime/libaura_rt.a`）

| | 输出 / rc |
| :-- | :-- |
| 修前（旧 `thread_channel.h`） | 首跑 `rc=-1073741819`（0xC0000005）；加 `setvbuf` 后：`alive=0/3` → `terminate called after throwing an instance of 'std::length_error'`，`rc=-1073740791`（0xC0000409）。⇒ 元素被回收、`receive` 得悬垂 `GcString*`。 |
| 修后 | `alive=3/3` / `item0=b204-item-0` / `item1=b204-item-1` / `item2=b204-item-2` / `result=PASS`，**rc=0**（内容与 weak 指针一致 ⇒ 随 compact 重写） |

**B. Aura 级端到端探针**（当前编译器 + 修后 runtime 头）

| 探针 | 输出 |
| :-- | :-- |
| `scripts/_tmp/b27/b204/b204a.aura`（`sync.Channel<string>` ×3 + `gc_force()` + `receive().unwrap()`） | 编译 rc=0；`got: [b204-0]` / `got: [b204-1]` / `got: [b204-2]` / `done`；运行 **rc=0** |
| `scripts/_tmp/b27/b204/b204b.aura`（`sync thread { spawn ... }` 生产 3 个字符串 → 主线程 `gc_force()` → `receive().unwrap()`） | 编译 rc=0；`got: [b204t-0]` / `got: [b204t-1]` / `got: [b204t-2]` / `done`；运行 **rc=0** |

（注：Aura 级未做修前 A/B 以避免临时替换 runtime 头造成误伤；修前定性由 C++ 探针提供，Aura 级为修后端到端验证。）

### 8.4 filter（修后终跑）

| filter | 结果 |
| :-- | :-- |
| `aura_tests_rt.exe --filter=ThreadChannelGc` | 4 passed / 0 failed（新增） |
| `--filter=SyncContext` | 10 / 0 |
| `--filter=RtThreadPool` | 3 / 0 |
| `--filter=SpawnTask` | 1 / 0 |
| `--filter=ChannelSendClosed` | 4 / 0 |
| `--filter=GcRootFrame` | 11 / 0 |
| `--filter=CoroSnapshotWiring` | 4 / 0 |
| `aura_tests_codegen.exe --filter=CodeGen` | 378 / 0 |
| `--filter=CodeGenSyncThread` | 3 / 0 |
| `--filter=CodeGenB7` | 4 / 0 |

测试总数：2169 → **2173**（+4 本项 rt 单测；Lead 跑全量确认）。未跑全量 `aura_tests` / md5 / `used`（Lead 跑）。

### 8.5 遗留 / 说明

- 未动 `channel.h`、`win_iocp.h`；未提交；未碰 `example/`。
- `send` 等待期根化与 `receive` 解锁后构造两条加固无独立确定性单测（阻塞时点难以无竞态钉住）；C++ A/B 探针覆盖核心「元素经 GC 仍可见」判据，Aura 跨线程探针覆盖真实使用路径。
- 观察（未改，非本条范围）：runtime `optional.h` 的 `make_optional(T v)` 以按值形参持有 GC 指针，函数内 `alloc` 若 safepoint/compact，形参副本不随搬运更新——这是全仓通用形态（A3 `channel.h` 同型），本条 `ThreadChannel::receive` 已绕开（不用 `make_optional`），其余调用点未动。
- 相关族既有断言无转红；`ThreadChannel` 纯值/接口视图/`Any` 元素的 desc 扫描形态与 A3 `ChannelBuf<T>` 同源（`Any` 分支随 `ChannelBuf` 复用）。

---
**当前状态**：`2026-12-15` 已修（批 G，待 Lead 复核/提交）

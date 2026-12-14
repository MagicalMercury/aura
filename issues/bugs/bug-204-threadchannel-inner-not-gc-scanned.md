---
type: bug_report
module: runtime/builtin/thread_channel.h
sub_module: ThreadChannel<T>::Inner 是裸 new、内部 std::deque<T> 存元素 ⇒ 与 channel<T> 同类（GC 不可见）
status:
  - pending_fix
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

# [ ] bug-204 —— ThreadChannel<T>::Inner 非 GC 对象 + std::deque<T> 存元素（同类面）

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

---
type: bug_report
module: runtime/builtin/io.cpp + runtime/win_iocp.h
sub_module: `Io::read_file` 的 IOCP 挂起期间 `GcString* result` 无根 + `IoAwaitable::buffer` 指向 GC 对象内部
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-14
discovered_by: 批 A3 同类面扫描（f15-impl）
related_issues:
  - 批 A3（channel<T> 元素 GC 不可见 —— 同类面扫描的起点）
  - bug-204（ThreadChannel::Inner —— 同批登记的同类面）
tags:
  - runtime
  - gc
  - io
  - root
---

# [ ] bug-205 —— IOCP 读文件挂起期间 `GcString* result` 无根 + `buffer` 指向 GC 对象内部

> **一句话摘要**：`Io::read_file` 里 `GcString* result = GcString::make_with_capacity(...)`
> 是普通局部（runtime 手写协程，**不是 CodeGen 生成的**，没有 `_rf_N` 帧根表），
> 随后 `co_await IoAwaitable{hFile, result->data(), ...}` 挂起 —— 挂起期间
> `result` 既不进帧根表也没有 `GcRootHandle`，且 `buffer` 是 `result->data()` 的裸 `void*`。
> 若期间 GC 搬运/回收，回来时 `buffer` 与 `result` 都可能悬垂。

## 1. 现象（静态阅读，**未实测**）

`runtime/builtin/io.cpp`（`_WIN32` 分支）：

```cpp
GcString* result = GcString::make_with_capacity(totalSize, totalSize);   // :144
EventLoop::instance().incPending();                                      // :146
DWORD bytesRead = co_await IoAwaitable{hFile, result->data(), ...};      // :147
result->length = static_cast<int32_t>(bytesRead);                        // :150
```

`result` 是**局部变量**，不是 `GcRootHandle`（对照：`types.cpp` 的 `stack` 捕获路径用了
`GcRootHandle<GcString*> _hPath(path);` —— 那是显式根化的先例）。

## 2. 根因

- **runtime 手写协程没有帧根表**：`_rf_N` / `FrameGuard` 是 **CodeGen 对 Aura 源码**生成的根化机制
  （`RootFrame` 只覆盖栈帧里登记的槽）。`Io::read_file` 是 C++ 手写的 `task<GcString*>`，
  局部 `result` **不会**被自动登记 ⇒ 挂起期间就是裸指针。
- `IoAwaitable::buffer` 是 `void*`（`win_iocp.h:54`），实现里指向 `result->data()`（GC 对象**内部**），
  不是 GC 对象指针本身 ⇒ 即使 `result` 有根，**搬运**后 `buffer` 仍悬垂。

## 3. 为什么现在没炸 / 何时会炸

- 只在 `_WIN32` + IOCP 路径（`#ifdef _WIN32`）出现；
- 需要「挂起期间真的发生 GC 搬运/回收」才炸 —— 读文件期间通常没有别的分配触发 GC，
  所以日常不易复现；
- 一旦文件读取与 GC 并发（多协程 + 大文件），`result` 被回收/搬运 ⇒ 回来写 `result->length`
  或读 `buffer` 就是 UAF（0xC0000005 或静默脏数据）。

## 4. 修法方向（择一）

1. **挂起前显式根化**：`GcRootHandle<GcString*> _hResult(result);`（照 `types.cpp` 的
   `_hPath` 先例）—— 但 `GcRootHandle` 不能「赋值更新」，需在构造时就绑定；
2. **`buffer` 不再存裸指针**：`IoAwaitable` 存 `GcString*`（对象指针，可被 GC 重写）而非
   `result->data()`，回调里现取 `result->data()`；
   但 `IoAwaitable` 自身也是栈上对象 ⇒ 需要同时让 `GcString*` 可被扫描 ⇒ 仍要根化。
3. 把 `result` 改为 `GcRootHandle<GcString*>`（方案 1）+ `buffer` 改为每次从 `*_hResult` 现取。

⚠️ 需要实测（构造「读大文件 + 并发分配触发 GC」的探针）后再定，本批**只登记不修**。

## 5. 与本条的关系

同属「GC 根化/可见性缺口」这一片代码面（Lead 的同类面扫描要求）。
与 bug-204（ThreadChannel）、批 A3（channel<T>）**同批发现**，但**不同根因**：
- A3 / bug-204：非 GC 容器持有 GC 指针；
- 本条：**GC 对象指针在挂起窗口里没有根**（+ 指向内部的裸指针）。

## 6. 附带（同批扫描的其它候选，判定见 A3 回报表）

- `runtime/thread_pool.h:67` `tasks_`（`std::function`）：**安全**（spawn 捕获走
  `crossThreadCaptureItem` → `GcRootHandle` Global 根，`StmtSpawn.cpp:443-445`）
- `runtime/win_iocp.cpp:58` `callbacks_`（`std::function`）：回调对象自身无 GC 指针问题，
  但**其绑定的 `IoAwaitable*` 指向的 `buffer` 就是本条**。
- `runtime/coro_snapshot.h:40` `Snapshot`：**安全**（`Frame` 是逻辑栈元信息，无 GC 指针）。

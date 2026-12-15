---
type: bug_report
module: runtime/builtin/io.cpp + runtime/win_iocp.h
sub_module: `Io::read_file` 的 IOCP 挂起期间 `GcString* result` 无根 + `IoAwaitable::buffer` 指向 GC 对象内部
status:
  - fixed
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

# [x] bug-205 —— IOCP 读文件挂起期间 `GcString* result` 无根 + `buffer` 指向 GC 对象内部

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

## 8. 修复记录（批 G，2026-12-15）

### 8.1 复现（runtime 级实测；Aura 级并发 GC 被 bug-218 挡住）

- 尝试 Aura 级探针：`sync { spawn (io: Io) { let r = io.read_file(p) ... } }` ⇒ 30s
  `sync: deadlock detected`（**独立既有缺陷 bug-218**：sync wait_all 的 yield 循环让 `ready_` 恒非空，
  `EventLoop::run` 的 `if (ready_.empty()) processIocp()` 永不执行，spawn 任务里的异步 IO 不完成）。
  main 直接 `io.read_file(p)` 正常（无并发方）。
- 改用 C++ runtime 级探针（`scripts/_tmp/b27/b205/probe_io.cpp`，直接链接 `build/runtime/libaura_rt.a`）：
  `Io::read_file` 协程由 `run_event_loop` 驱动，另起一个已 `registerThread` 的 OS 线程循环
  `GcString::make(...)` 制造垃圾 + `gc_force_major()`（每 1ms 一轮）；主协程反复 `co_await io.read_file`
  大文件（2MB）并每次校验 `length` 与内容。
  - **修前实测**：第 0 次打印 `len=2097152 head=01234567` 后进程崩溃 **rc=-1073741819（0xC0000005）**，
    无 `probe done`（挂起窗口内 result 无根被 major GC 回收/撞写）。
  - 小文件探针 `probe_io_small.cpp`（80B，非 LOS、可被 compact 搬运）同样用于修后回归。

### 8.2 改动

| 文件:行 | 改动 |
| :-- | :-- |
| `runtime/builtin/io.cpp:162-182`（`Io::read_file` `_WIN32` 分支） | ① `result` 改 `GcRootHandle<GcString*> result(resultRaw, GcRootScope::Global)`（Global：协程挂起/恢复可跨线程）；后续 `result.get()->length` / `data()` / `co_return result.get()` 全部经句柄取最新地址。② 新增 `GcCompactSuspendGuard keepIoBufferStable;` 跨整个 `co_await` 挂起窗口：禁 compact（mark-sweep 照常；result 有根不会被回收），保证内核在 `ReadFile` 完成前拿到的地址不被搬移。③ `IoAwaitable{hFile, result.get(), totalSize}`（不再传 `result->data()`）。 |
| `runtime/win_iocp.h:49-67` | `IoAwaitable` 成员 `void* buffer` → `GcString* target`（前向声明 `struct GcString;`）；注释说明数据内联在可搬移对象里，不能跨挂起存 `data()`。 |
| `runtime/win_iocp.cpp:80-84` | `await_suspend` 首行现取 `void* buffer = target ? target->data() : nullptr;` 再 `ReadFile(hFile, buffer, ...)`；其余（C-1 错误先抛、snapshot、回调注册）不动。 |

### 8.3 为什么还要 `GcCompactSuspendGuard`

- 笔记原方向（根化 + `IoAwaitable` 持 `GcString*` 现取 data()）解决「result 被回收」与「awaitable 存内部裸指针」；
  但 `ReadFile` 一经发起，内核写入的地址就固定了。`GcString::data()` 是 `this+1`（内联于 GC 对象），
  若挂起期间发生 compact（小对象；大文件进 LOS 不搬），内核会写到旧地址 ⇒ 脏数据/UAF。
  故在挂起窗口加 `GcCompactSuspendGuard`（现有 runtime 先例：array 扩容/iterator 窗口），
  把 compact 延迟到读完成后（alloc.cpp 会补执行）。**不降级**：根 + 缓冲稳定双保险。

### 8.4 验收（探针实跑，`scripts/_tmp/b27/b205/`）

| 探针 | 场景 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `probe_io.exe`（`probe_io.cpp`，2MB × 305 次读 + GC 线程 5 轮 major GC/alloc 垃圾） | read_file 在途并发 GC | 第 0 次后 **0xC0000005**（rc=-1073741819） | `len=2097152 head=01234567` / `gcRounds reached at i=305` / `probe done` / `gc rounds=5` / `probe exit`，**rc=0**，305 次读的长度与内容校验全过 |
| `probe_io_small.exe`（`probe_io_small.cpp`，80B × 656 次读 + 5 轮 GC） | 小文件（可 compact 页）在途并发 GC | （同类面；未单测修前） | `reads=656` / `probe done` / `gc rounds=5`，**rc=0**，长度/内容校验全过 |
| `b27/b205/b205d.aura`（Aura main 直接 `io.read_file`） | 正常路径 | `read len=80` / `head=Aura-IOC` / `done` rc=0 | 不变 rc=0（重编后复跑） |
| `b27/b205/b205c.aura` / `b205a.aura` | sync 内 spawn 异步 read_file | 死锁 30s（bug-218） | 仍死锁（bug-218 另案，见 §8.6） |

### 8.5 filter

`RtIo` 5/0；整类 `aura_tests_rt.exe` **159/0**。未跑全量 `aura_tests` / md5 / `used`（Lead 跑）。
（本次未新增单测：bug-205 是跨线程事件循环的时序竞态，runtime 单测框架无「驱动 EventLoop + 并发 GC 线程」
的确定性载体；证据以 `probe_io*.cpp` 探针 A/B 留存，可按 Lead 裁定后续补测试基建。）

### 8.6 遗留

- **bug-218**（新登记）：`sync` 内 `spawn` 任务做异步 IO 时 `wait_all` yield 循环饿死 `processIocp` ⇒ 30s 死锁
  （`scripts/_tmp/b27/b205/b205c.aura` 可复现）；正是本条 Aura 级探针被挡的原因，未在本条顺手改事件循环（独立面、涉及 bug-144 契约）。
- 非 `_WIN32` 阻塞回退分支未改（无挂起窗口）。`IoAwaitable` 现仅 io.cpp 一处使用（grep 证据：win_iocp.h/.cpp + io.cpp）。

---
**当前状态**：`2026-12-15` 已修（批 G，待 Lead 复核/提交）

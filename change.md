# feature-15 §9 延伸段（S5–S9）：GC 根表化（Frame Roots）实施文档

> **本文档替代**：`change.md` 原内容（feature-15 S2+S3 实施文档，已落地完成）已备份至
> `scripts/_tmp/change_md_f15_s2s3_backup.md`（817 行 / 41030 字节 / md5 `82D7D8025C6BDE57B9CA989CEBFF372F`）。
>
> **方案依据**：`plan/f15-s9-gc-root-frame.md`（1066 行，经 4 轮审查定稿）。
> **前置状态**：feature-15 S1–S4 已落地（「终态 A」：`FunctionGenContext` 参数化、无 `FunctionBodyCtx`/`FunctionCtxGuard`、无 `lastClosure*`）。
> **实施方式**：S5 先行（不接 CodeGen，零行为变化）；S6–S9 逐组切换 + 差分验证，可独立提交。

---

## §0 概述与阶段划分

### 0.1 核心变更

GC 的「根」从**每变量一个 `GcRootHandle`（24B + 链表节点）**改为**每帧一张槽表（`RootFrame`）**：

| 维度 | 现状（S1–S4 完成态） | 目标（S9 后） |
| :-- | :-- | :-- |
| 根化单元 | 变量（`GcRootHandle` RAII） | 帧（`RootFrame` + 块级 `Scope` 守卫） |
| 槽内容 | —— | **变量地址**（`GcObject**`，GC mark 解引用 / compact 写回） |
| 访问语法 | 名字驱动 `.get()`（129 处读写） | 变量直出（无 `.get()`） |
| 链结构 | 线程局部侵入链 + `stackRoots_` + `globalRoots_` | 新增**全局单链** `frameRootsHead_`（S9 后旧链删除） |
| 跨线程/协程/fiber | Ref 的线程局部链（bug-72 教训） | 全局链，**无需 migrate** |

### 0.2 关键决策（详见 plan 附录 B）

1. **全局单链 + `std::mutex frameRootsM_`**（不用 TLS、不用两级链）：协程跨线程恢复 / fiber 迁移均无需迁移 API；与 `globalRoots_` 同构（`gc.h:611-612`）。
2. **协程挂起不 remove 帧**：协程帧在堆上（`task.h:166-175`），帧对象存活 ⇒ 槽有效；remove 会导致挂起期漏标。
3. **块级 RAII `RootFrame::Scope` 守卫**（**不用块尾语句**）：`break`/`continue`/`return`/内层 `catch` 都会跳过块尾语句 ⇒ 槽指着已析构变量的栈地址 ⇒ compact 写回别人的栈位 ⇒ 栈破坏/段错误。
4. **槽区间端点取运行期 `count()`**（不是生成期计数）：分支未执行时生成期计数与运行期槽号错位。
5. **组级运行期位掩码**（不用编译期宏）：差分 harness 需要**同一二进制**生成两套产物。
6. **`RootFrame()` / `add()` 不带 `noexcept`**：内部 `vector` 分配可能抛 `bad_alloc`；`noexcept` 内抛出 ⇒ `std::terminate`，与本项目「OOM 沿既有分配失败路径」冲突。析构/查询/clear 保持 `noexcept`。
7. **`GcRootHandle` 四模式全保留**（Ref/Value/Global + ViewRoot）：`runtime/task.h:73-77`、`runtime/thread_pool.h:91-117`、`test/rt/` 依赖。本 plan **只删 CodeGen 的发射面**。

### 0.3 阶段划分与判据

| 阶段 | 内容 | 接入 CodeGen | 判据 |
| :-- | :-- | :-: | :-- |
| **S5** | `root_frame.h` + GC 两阶段遍历 + 11 条单测 | ❌ 不接 | md5 12/12（产物不变）+ `aura_tests_rt --filter=GcRootFrame` 10/10 |
| **S6** | CodeGen 双轨开关 + `genBlock` 守卫 + G1 切换 | ✅ 仅 G1 | 差分 G1 16/16 + 默认关闭时 md5 12/12 |
| **S7** | G2（46 点，A10/B28/C8）+ G5（10 点） | ✅ G1+G2+G5 | 差分 G2/G5 各 16/16 + 全量 `aura_tests` 0 failed |
| **S8** | G4 跨线程（15 点，栈局部复制） | ✅ +G4 | 差分 G4 16/16 + ASAN 跑 `example/used/1-6` |
| **S9** | 删 G3 名字集合（129 处）、`IterVarGuard`、旧发射点 | ✅ 全量 | `gcRoot*`=0、`GcRootHandle<`≤8、handles+root_frame ≤140 目标 |

---

## §1 `runtime/gc/root_frame.h`（完整新文件）

**路径**：`runtime/gc/root_frame.h`（**新建**，header-only）。
**被包含方式**：由 `gc.h` 末尾 `#include "root_frame.h"`（紧跟 `#include "handles.h"`，见 §2）。
**自动入构建**：`runtime/CMakeLists.txt:61-69` 的 `GLOB_RECURSE *.h` 自动收，**无需改 CMake**。

**完整文件内容**：

```cpp
#pragma once
// ============================================================
// aura_rt/gc/root_frame.h ─ feature-15 S5：帧级根表（Ref 槽）
//
// 语义：一个函数 / 闭包体 / fiber 上下文 = 一个 RootFrame；每槽存「GC 变量地址」
//      （GcObject**）。GC 的 mark 阶段解引用该地址取对象、compact 阶段把
//      forwarding 指针写回该地址 ⇒ 变量访问语法不变（无 .get()）。
//
// 帧登记到 GcHeap 的「全局侵入链」（frameRootsHead_，单链 + mutex）：
//   · 与线程无关 ⇒ 协程跨线程恢复 / fiber 迁移无需 migrate；
//   · 协程挂起不摘链（帧在堆上，槽仍有效）；
//   · 析构（RAII）摘链，与构造线程无关（对齐 bug-72 的 Global 根教训）。
//
// 本文件由 gc.h 末尾 include（此时 GcHeap 已完整定义，与 handles.h 同模式）。
// ============================================================
#include <cstdint>
#include <cstddef>
#include <vector>

namespace aura_rt {

class GcHeap;      // 前向（gc.h 已定义本类时才 include 本文件）
class GcObject;

class RootFrame {
public:
    // ⚠️ 构造与 add **不加 noexcept**：内部 slots_.reserve / push_back 可能抛
    //    std::bad_alloc；在 noexcept 内抛出 ⇒ std::terminate ⇒ 与「OOM 沿既有
    //    分配失败路径、不引入新 abort」冲突。
    //    析构 / 查询 / clear 仍 noexcept（不分配，RAII 释放绝不可抛）。
    RootFrame();
    ~RootFrame() noexcept;

    RootFrame(const RootFrame&)            = delete;
    RootFrame& operator=(const RootFrame&) = delete;

    // 登记「某变量的地址」，返回槽号（0 起）。越界不会发生（vector 动态）。
    // 返回值可忽略：CodeGen 侧不落槽号变量，清槽由块级 Scope 守卫负责。
    uint32_t add(GcObject** slotAddr);

    // 调试 / 断言用：取槽地址（未登记或已清 = nullptr）
    GcObject** slot(uint32_t idx) const noexcept;

    // 单槽置空（防悬垂地址；GC 遍历跳过空槽）
    void clear(uint32_t idx) noexcept;
    // 区间置空 [begin, end)；end 超界时截断（防御）
    void clearRange(uint32_t begin, uint32_t end) noexcept;

    // ★ 截断到 n 个槽（P0-1）：resize 缩容但保留 capacity、不分配 ⇒ noexcept。
    //   与 clearRange 的区别是**关键**：clearRange 只把槽置空（size 不变）⇒ 循环体
    //   每轮 add 都会让 slots_ 单调增长（百万轮 ≈ 数 MB~数十 MB + 每次 GC 扫历史空槽）。
    //   truncate 让槽位 LIFO 复用：块入口记的 mark 就是「本块之前的槽数」，
    //   出块时缩回 mark ⇒ 同一批栈槽被下一轮迭代复用。
    void truncate(uint32_t n) noexcept;

    uint32_t count() const noexcept { return static_cast<uint32_t>(slots_.size()); }

    // 块级槽区间守卫：构造记 mark = count()，析构**截断回 mark**。
    //   · 任何退出路径（正常结束 / break / continue / return / 内层 catch /
    //     异常展开）都会析构 ⇒ 与 GcRootHandle 的 RAII 注销语义**对齐**
    //     （块尾 clearRange 语句做不到：跳转语句会跳过它）。
    //   · 析构只缩 slots_ 的 size、**不解引用变量** ⇒ 即使变量已先析构也无 UB；
    //     「变量析构 → 守卫析构」窗口内无 GC 安全点（裸指针析构 trivial、
    //     resize 向下不分配、不调用 safepoint）。
    //   · 槽位 LIFO 复用是安全的：生成侧的 add 与块嵌套严格同栈序（内层块先 truncate
    //     到内层 mark，外层再 truncate 到外层 mark），不存在「截断掉还活着的槽」。
    struct Scope {
        explicit Scope(RootFrame& f) noexcept : f_(f), mark_(f.count()) {}
        ~Scope() noexcept { f_.truncate(mark_); }   // ★ 必须 truncate（不是 clearRange）
        Scope(const Scope&)            = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        RootFrame& f_;
        uint32_t   mark_;
    };

private:
    std::vector<GcObject**> slots_;   // 系统堆（operator new），不在 GC 堆
    RootFrame* next_ = nullptr;       // GcHeap::frameRootsHead_ 侵入链
    RootFrame* prev_ = nullptr;
    friend class GcHeap;
};

} // namespace aura_rt
```

**inline 实现（同文件末尾，放在类定义之后）**：

```cpp
namespace aura_rt {

inline RootFrame::RootFrame() {
    slots_.reserve(8);                              // 降低扩容次数（非正确性依赖）
    GcHeap::instance().registerFrameRoot(this);
}

inline RootFrame::~RootFrame() noexcept {
    GcHeap::instance().unregisterFrameRoot(this);   // 先摘链，再释放槽
}

inline uint32_t RootFrame::add(GcObject** slotAddr) {
    slots_.push_back(slotAddr);
    return static_cast<uint32_t>(slots_.size() - 1);
}

inline GcObject** RootFrame::slot(uint32_t idx) const noexcept {
    return idx < slots_.size() ? slots_[idx] : nullptr;
}

inline void RootFrame::clear(uint32_t idx) noexcept {
    if (idx < slots_.size()) slots_[idx] = nullptr;
}

inline void RootFrame::clearRange(uint32_t begin, uint32_t end) noexcept {
    if (end > slots_.size()) end = static_cast<uint32_t>(slots_.size());
    for (uint32_t i = begin; i < end; ++i) slots_[i] = nullptr;
}

inline void RootFrame::truncate(uint32_t n) noexcept {
    if (n < slots_.size()) slots_.resize(n);   // 缩容（保留 capacity，不分配 ⇒ noexcept）
}

} // namespace aura_rt
```

**`clearRange` vs `truncate` 的分工（P0-1，别混用）**：
| 操作 | 语义 | 用在哪 |
| :-- | :-- | :-- |
| `clear(idx)` / `clearRange(b, e)` | 把槽**置空**，`size()` 不变 | 局部「让某个槽暂时不算根」（如 `RootFrame_ClearSkips` 用例、G5 的临时屏蔽）；**不能**用于块退出 |
| `truncate(n)` | 把 `size()` **缩回 n**，槽位可复用 | **块级 `Scope` 守卫析构**（唯一正确用法） |

> ⚠️ **为什么块退出必须 truncate 而不是 clearRange**：只置空不缩容 ⇒ `while` 循环每轮 `add` 都追加新槽、旧槽永远留着（历史空槽）⇒ `slots_` 单调增长 + 每次 GC 的 `count()` 遍历包含所有历史空槽 ⇒ 长跑内存与停顿双爆。`truncate` 保留 `capacity` 但不增长 `size` ⇒ 槽位 LIFO 复用、零额外分配。

**为什么槽存「变量地址」而不是「对象指针」**：对象指针在 compact 后会失效，GC 必须把新地址写回变量；存变量地址 ⇒ mark 解引用、compact 写回同一处，生成代码不需要任何 `.get()` / 重建。

**`slots_` 的 vector 在系统堆**：`operator new` 分配、GC 不搬它本身、无需 GC 描述符。`slots_` 扩容只搬 `GcObject**` 数组本身；槽里存的是**变量地址**（`&x`），不随 vector 搬移而变化 ⇒ **不需要「槽地址稳定」的额外保证**。

**析构持锁的终止风险（既有风险，不新增）**：`~RootFrame() noexcept` 内调用 `unregisterFrameRoot`（持 `frameRootsM_`）；`std::mutex::lock` 在极端情况（EDEADLK 等）抛 `std::system_error` ⇒ `std::terminate`。这与现状 `~GcRootHandle` 调用持锁的 `unregisterRootThreadLocal`（`roots.cpp:45-52`）**同类**，属既有可接受风险。

---

## §2 `runtime/gc/gc.h` 改动（4 处）

### 2.1 前向声明（`gc.h:47` 之后）

**改前**（`gc.h:46-47`）：
```cpp
// 前向声明（GcRootHandle 的构造/析构需要 GcHeap）
class GcHeap;
```

**改后**：
```cpp
// 前向声明（GcRootHandle 的构造/析构需要 GcHeap）
class GcHeap;
// feature-15 S5：帧级根表（完整定义见 root_frame.h，由本文件末尾 include）
class RootFrame;
```

### 2.2 链头成员（根集合成员区，`gc.h:561-562` 一带 `threadRootLists_` 附近）

**改前**（示意，`threadRootLists_` 声明处）：
```cpp
    std::vector<ThreadRootList*> threadRootLists_;
    std::mutex                   threadRootLists_m_;
```

**改后**（在其后追加）：
```cpp
    // ---- feature-15 S5：帧级根表（RootFrame 全局侵入链）----
    // 与 globalRoots_ 同构（单链 + mutex）：注册/析构线程无关 ⇒ 跨线程 / 协程恢复 /
    // fiber 迁移均无需 migrate。遍历只发生在 STW 停靠窗口（scanRootsOnly 注释）。
    RootFrame*                frameRootsHead_ = nullptr;
    std::mutex                frameRootsM_;
```

### 2.3 公开 API 声明（紧跟 `releaseThreadRootList()`，`gc.h:281` 之后）

**改前**（`gc.h:274-282`）：
```cpp
    // 根集合管理（线程局部侵入式链表）
    // 构造/析构在 mutator 线程无锁操作自己的链表；GC 在 STW 期间遍历所有线程链表
    void registerRootThreadLocal(GcRootHandleBase* root);
    void unregisterRootThreadLocal(GcRootHandleBase* root);
    // 原位替换：摘除 oldNode、newNode 插入同一位置（O(1)，移动构造用）
    void moveRootNode(GcRootHandleBase* newNode, GcRootHandleBase* oldNode);
    ThreadRootList* ensureThreadRootList();   // registerThread 时分配（懒分配）
    void            releaseThreadRootList();  // unregisterThread 时释放
```

**改后**（末尾追加两行；实现见 §3）：
```cpp
    ThreadRootList* ensureThreadRootList();   // registerThread 时分配（懒分配）
    void            releaseThreadRootList();  // unregisterThread 时释放

    // feature-15 S5：帧级根表的登记/注销（只由 RootFrame 的 ctor/dtor 调用；
    // 生成代码不直接调用 ⇒ 属内部 API 公开化，不构成用户面契约）
    void registerFrameRoot(RootFrame* f);
    void unregisterFrameRoot(RootFrame* f);
```

> **可见性依据**：`registerRootThreadLocal` 声明位于 public 段（`gc.h:276-277` 与 `:201`/`:334` 同段），`RootFrame` 的 inline `ctor/dtor` 在 `root_frame.h` 里调用 `registerFrameRoot` 合法。

### 2.4 末尾 include（`gc.h:780` 之后，**紧邻下一行**）

**改前**（`gc.h:775-780`，文件末尾）：
```cpp
// ============================================================
// 句柄模板实现（必须在 GcHeap 定义之后）
// 由 handles.h 提供具体实现
// 注：必须在 namespace aura_rt 外 include，handles.h 内部自带 namespace
// ============================================================
#include "handles.h"
```

**改后**：
```cpp
// ============================================================
// 句柄模板实现（必须在 GcHeap 定义之后）
// 由 handles.h 提供具体实现
// 注：必须在 namespace aura_rt 外 include，handles.h 内部自带 namespace
// ============================================================
#include "handles.h"
// ============================================================
// feature-15 S5：帧级根表（RootFrame + Scope）
// 同样必须在 GcHeap 完整定义之后（其 inline ctor/dtor 调用 GcHeap::instance()）
// ============================================================
#include "root_frame.h"
```

> **包含顺序是硬要求**：`root_frame.h` 的 inline 实现里出现 `GcHeap::instance()`，必须在 `GcHeap` 类完整定义之后；与 `handles.h` 同一理由（`gc.h:775-780` 注释）。

---

## §3 `runtime/gc/roots.cpp` 改动（新增 2 个成员函数）

**位置**：`roots.cpp` 末尾，`:158-169` 的 `registerWeak`/`unregisterWeak` 之后、`:171` 的 `namespace` 闭合之前。

**改前**（结构示意）：
```cpp
void GcHeap::registerWeak(GcWeakHandleBase* h) { ... }
void GcHeap::unregisterWeak(GcWeakHandleBase* h) { ... }

} // namespace aura_rt
```

**改后**（在闭合前插入）：
```cpp
// ============================================================
// feature-15 S5：帧级根表（全局侵入链）
// ============================================================

void GcHeap::registerFrameRoot(RootFrame* f) {
    if (!f) return;
    std::lock_guard<std::mutex> lk(frameRootsM_);
    f->next_ = frameRootsHead_;
    f->prev_ = nullptr;
    if (frameRootsHead_) frameRootsHead_->prev_ = f;
    frameRootsHead_ = f;
}

void GcHeap::unregisterFrameRoot(RootFrame* f) {
    if (!f) return;
    std::lock_guard<std::mutex> lk(frameRootsM_);
    // 防御：f 不在链上（未注册 / 已摘除）时直接返回，避免破坏链
    if (!f->prev_ && frameRootsHead_ != f) return;
    if (f->prev_) f->prev_->next_ = f->next_;
    else          frameRootsHead_ = f->next_;
    if (f->next_) f->next_->prev_ = f->prev_;
    f->next_ = f->prev_ = nullptr;
}

} // namespace aura_rt
```

**不做的事**：
- **不删旧链**（线程局部链 / `stackRoots_` / `globalRoots_` 保留到 S9）；
- **不加迁移 API**（全局链天然跨线程）；
- **不在协程挂起时摘链**（帧在堆上存活）。

---

## §4 `runtime/gc/mark_sweep.cpp` 改动（`scanRootsOnly` 插入「步骤 1.5」）

**位置**：`runtime/gc/mark_sweep.cpp:71` 的 `scanRootsOnly`；**在步骤 1（线程根链表，`:81-98`）之后、步骤 2（`stackRoots_`，`:100-125`）之前**插入。

**改前**（`:98-103`，步骤 1 结束 → 步骤 2 开始的边界）：
```cpp
        });
    }

    // 2. 从栈帧根出发标记（保守扫描栈中的指针）
    //    P0-B：按 stackRoots_ 条目分片并行扫描（各 worker 访问不同栈区间，无竞争；
```

**改后**（在 `}` 与 `// 2.` 之间插入）：
```cpp
        });
    }

    // 1.5 feature-15 S5：帧级根表（RootFrame 槽）
    //   · 与步骤 1 同款持锁遍历（STW 期间链稳定；持锁防停靠窗口新注册帧，
    //     与 :76-78 注释同理由）
    //   · 并存期保留 isGCAddress 防御（与 :94 一致）；S9 删旧链后可去掉
    //   · ⚠️ 必须 memcpy 读槽：槽里存的是变量地址，变量静态类型是 GcString* /
    //     T* 等派生类型，经 GcObject** 直接解引用是 strict-aliasing UB
    {
        std::lock_guard<std::mutex> lk(frameRootsM_);
        for (RootFrame* f = frameRootsHead_; f; f = f->next_) {
            const uint32_t n = f->count();
            for (uint32_t i = 0; i < n; ++i) {
                GcObject** slot = f->slot(i);
                if (!slot) continue;
                GcObject* obj = nullptr;
                std::memcpy(&obj, slot, sizeof(GcObject*));   // 与 :89-91 同款
                if (obj && isGCAddress(obj)) markRootEnqueue(obj);
            }
        }
    }

    // 2. 从栈帧根出发标记（保守扫描栈中的指针）
    //    P0-B：按 stackRoots_ 条目分片并行扫描（各 worker 访问不同栈区间，无竞争；
```

**`#include` 检查**：`mark_sweep.cpp` 若未包含 `<cstring>`，需在文件头补 `#include <cstring>`（`std::memcpy` 依赖）。`mark_sweep.cpp:90` 已有 `std::memcpy` 用法 ⇒ 说明当前已可用，仍建议核对 include 是否来自传递包含，**显式补一行更稳**。

**并存期语义**：旧三链与新增帧链**同时遍历**；S9 后才删旧链。空链时成本 = 一次 mutex + 空循环。

---

## §5 `runtime/gc/compact.cpp` 改动（`updateAllReferences` 插入「步骤 1.5」）

**位置**：`runtime/gc/compact.cpp:386` 的 `updateAllReferences`；**在步骤 1（线程根链，`:393-404`）之后、步骤 2（跳过 `stackRoots_`，`:405-406`）之前**插入。

**改前**（`:404-409`）：
```cpp
        }
    }
    // 2. 跳过 stackRoots_ 保守扫描
    //    协程帧内的 GC 指针已通过 GcRootHandle 注册到 roots_（步骤 1 已更新）

    // 3. 更新 globalRoots_（使用 memcpy 避免 strict-aliasing 问题：
```

**改后**：
```cpp
        }
    }

    // 1.5 feature-15 S5：帧级根表写回（精确槽）
    //   · 与步骤 1 同款 isGCAddress 防御（并存期；S9 后可去掉）
    //   · 与步骤 3（globalRoots_）的锁相互独立（无嵌套）⇒ 无锁序问题
    //   · ⚠️ 读与写都必须 memcpy（与 :414/:420 的既定标准一致）
    {
        std::lock_guard<std::mutex> lk(frameRootsM_);
        for (RootFrame* f = frameRootsHead_; f; f = f->next_) {
            const uint32_t n = f->count();
            for (uint32_t i = 0; i < n; ++i) {
                GcObject** slot = f->slot(i);
                if (!slot) continue;
                GcObject* obj = nullptr;
                std::memcpy(&obj, slot, sizeof(GcObject*));
                if (!obj) continue;
                if (isGCAddress(obj) && obj->forwarded()) {
                    GcObject* fwd = obj->forwardingPtr();
                    std::memcpy(slot, &fwd, sizeof(GcObject*));   // 不直接写 *slot
                }
            }
        }
    }

    // 2. 跳过 stackRoots_ 保守扫描
    //    协程帧内的 GC 指针已通过 GcRootHandle 注册到 roots_（步骤 1 已更新）

    // 3. 更新 globalRoots_（使用 memcpy 避免 strict-aliasing 问题：
```

**为什么与步骤 2 的顺序无关**：`RootFrame` 是**精确根**，不依赖 `stackRoots_` 的保守扫描；步骤 2 继续跳过 `stackRoots_`（`:405-406`）不影响帧槽写回。

**`#include` 检查**：`compact.cpp` 已在 `:414/:420` 使用 `std::memcpy` ⇒ `<cstring>` 可用；同样建议显式核对。

---

## §6 CodeGen 改动（**S6 起**才动；S5 完全不碰 `src/`）

### 6.1 `CodeGenConfig` 新增 2 字段（`src/CodeGen/CodeGen.h:82-100`）

**改前**（`CodeGen.h:82-100` 节选）：
```cpp
struct CodeGenConfig {
    bool ioSync = false;  // #io.sync = true → 同步模式
    ...
    std::vector<AnnotSerialized> annotations;
    bool reflectUsed = false;

    // 从 SemAnalyzer 中提取所有 #config 配置项（对外唯一入口）
    void setConfig(const SemAnalyzer& sema);
};
```

**改后**（在 `reflectUsed` 之后、`setConfig` 之前插入）：
```cpp
struct CodeGenConfig {
    bool ioSync = false;
    ...
    std::vector<AnnotSerialized> annotations;
    bool reflectUsed = false;

    // ---- feature-15 S6：帧级根表（双轨开关）----
    bool     frameRoots = false;   // --use-frame-roots：整程序总开关（默认关 ⇒ 产物逐字不变）
    uint32_t rootGroups = 0;       // --root-groups 位掩码：G1=1<<0, G2=1<<1, G5=1<<2, G4=1<<3,
                                   //   G3=1<<4（预留，无发射点）

    void setConfig(const SemAnalyzer& sema);
};
```

### 6.2 `RootGroup` 枚举（`CodeGen.h` 的 `CodeGenConfig` 定义之前）

```cpp
// ============================================================
// feature-15 S6：根化组（与 plan §4.3.3 的 G 组一一对应）
//   G3 是 S9 的「名字集合删除面」，**不是发射组** ⇒ 位预留，置位不产生任何切换。
// ============================================================
namespace RootGroup {
    inline constexpr uint32_t G1 = 1u << 0;   // 形参 / 接收者
    inline constexpr uint32_t G2 = 1u << 1;   // 表达式临时根
    inline constexpr uint32_t G5 = 1u << 2;   // sync/try 的 5 槽
    inline constexpr uint32_t G4 = 1u << 3;   // 跨线程 Global
    inline constexpr uint32_t G3 = 1u << 4;   // 预留（S9 删除面，非发射组）
}
```

### 6.3 `CodeGenerator` 成员（`CodeGen.h:1706` 一带，`ioSync_` 之后）

**关键事实**：`CodeGenerator` **不保存 `CodeGenConfig` 整体**（`CodeGen.h:1584` 注释 + `CodeGen.cpp:147` 的 `🔴 O5` 注释），而是**逐字段拷贝为成员**。

**改前**（`CodeGen.h:1704-1706`）：
```cpp
    std::string              currentLetName_;    // 当前 let 声明的变量名
    bool                     ioSync_ = false;    // 来自 CodeGenConfig
```

**改后**：
```cpp
    std::string              currentLetName_;    // 当前 let 声明的变量名
    bool                     ioSync_ = false;    // 来自 CodeGenConfig

    // ---- feature-15 S6：帧级根表（逐字段拷贝自 CodeGenConfig，同 ioSync_ 模式）----
    bool                     frameRoots_ = false;   // 整程序总开关
    uint32_t                 rootGroups_ = 0;       // 组级位掩码
    uint32_t                 nextBlockId_ = 0;      // 块级守卫变量命名序号（仅命名用）
    uint32_t                 currentFrameId_ = 0;   // 当前帧 id（= emitRootFrame 分配的序号）
    bool                     frameEmitted_ = false; // 当前函数体是否已发 `_rf_<id>`（守卫前提）
    uint32_t                 nextFrameSeq_ = 0;     // 帧 id 分配序号（**单调递增，永不复原**）
    std::vector<uint32_t>    frameIdStack_;         // 帧上下文栈（P0-2：闭包体生成前后保存/恢复）
    std::vector<uint8_t>     frameEmittedStack_;    // 同上（emitted 标志）
```

**单点决策函数**（放在 `CodeGenerator` 私有成员/内联函数区，紧邻上述成员）：
```cpp
    // 唯一判定点：某组的发射点是否走 RootFrame。true/false 互斥 ⇒ 同一变量不会双形态。
    bool useFrameRoot(uint32_t group) const {
        return frameRoots_ && (rootGroups_ & group) != 0;
    }
```

**`FrameIdGuard` 声明**（`CodeGenerator` 内的嵌套类，完整实现见 §6.6）：
```cpp
    class FrameIdGuard {   // 构造 push + emitRootFrame，析构 pop 恢复外层帧上下文
    public:
        FrameIdGuard(CodeGenerator& g, std::ostream& out);
        ~FrameIdGuard();
        FrameIdGuard(const FrameIdGuard&)            = delete;
        FrameIdGuard& operator=(const FrameIdGuard&) = delete;
    private:
        CodeGenerator& g_;
    };
    // 注：作为**嵌套类**定义 ⇒ 自动可访问 CodeGenerator 的私有成员，无需 friend。
    //     若未来抽成独立类，则必须在本类里 friend 它。
```

### 6.4 配置拷贝（`src/CodeGen/CodeGen.cpp:149` 之后）

**改前**（`CodeGen.cpp:147-150`）：
```cpp
    metaMode_        = config.metaMode;  // 🔴 O5：CodeGenerator 逐字段拷贝配置，**没有** config_ 成员
    reflectUsed_     = config.reflectUsed;
    ioSync_ = config.ioSync;
    crossDefaults_ = crossDefaults;
```

**改后**：
```cpp
    metaMode_        = config.metaMode;
    reflectUsed_     = config.reflectUsed;
    ioSync_ = config.ioSync;
    // feature-15 S6：帧级根表双轨开关（逐字段拷贝，同 ioSync_）
    frameRoots_ = config.frameRoots;
    rootGroups_ = config.rootGroups;
    crossDefaults_ = crossDefaults;
```

### 6.5 CLI（`src/main.cpp` 选项解析 + 两处 `cfg`）

**改前**（`CliOptions`，`main.cpp:60-65`）：
```cpp
    std::string exeOutput;
    bool        stopAfterCpp = false;
    int         gLevel       = 0;
    bool        sizeOptimize = false;
    int         jobs         = 0;
};
```

**改后**（追加两个字段）：
```cpp
    std::string exeOutput;
    bool        stopAfterCpp = false;
    int         gLevel       = 0;
    bool        sizeOptimize = false;
    int         jobs         = 0;
    // feature-15 S6：帧级根表双轨开关
    bool        useFrameRoots = false;   // --use-frame-roots
    uint32_t    rootGroups    = 0;       // --root-groups=G1,G2,G5,G4
};
```

**改前**（`parseArgs`，`main.cpp:75-78` 一带）：
```cpp
        } else if (arg == "--cpp" && i + 1 < args.size()) {
            opts.cppOutput = args[++i];
        } else if (arg == "-S") {
```

**改后**（插入分支）：
```cpp
        } else if (arg == "--cpp" && i + 1 < args.size()) {
            opts.cppOutput = args[++i];
        } else if (arg == "--use-frame-roots") {
            opts.useFrameRoots = true;
        } else if (arg == "--root-groups" && i + 1 < args.size()) {
            // 解析 "G1,G2,G5,G4"（大小写不敏感；未知组报错退出 1；G3 合法但无效果）
            std::string list = args[++i];
            opts.rootGroups = parseRootGroups(list);
        } else if (arg == "-S") {
```

**`parseRootGroups` 完整实现**（放 `main.cpp` 的 `parseArgs` 之前，匿名 namespace 内）：
```cpp
static uint32_t parseRootGroups(std::string_view list) {
    uint32_t mask = 0;
    size_t pos = 0;
    while (pos <= list.size()) {
        size_t comma = list.find(',', pos);
        if (comma == std::string_view::npos) comma = list.size();
        std::string_view tok = list.substr(pos, comma - pos);
        // 去空白
        while (!tok.empty() && (tok.front() == ' ' || tok.front() == '\t')) tok.remove_prefix(1);
        while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t')) tok.remove_suffix(1);
        if (tok == "G1")      mask |= RootGroup::G1;
        else if (tok == "G2") mask |= RootGroup::G2;
        else if (tok == "G5") mask |= RootGroup::G5;
        else if (tok == "G4") mask |= RootGroup::G4;
        else if (tok == "G3") mask |= RootGroup::G3;   // 预留位：置位无效果，不报错
        else if (!tok.empty()) {
            std::cerr << "error: unknown root group '" << tok << "' (expected G1/G2/G5/G4)\n";
            std::exit(1);
        }
        if (comma == list.size()) break;
        pos = comma + 1;
    }
    return mask;
}
```

> **`#include` 核对（P2-2，已实测无需新增）**：`src/main.cpp` 当前已包含
> `#include <cstdlib>`（`:39`，`std::exit` 用）、`#include <string_view>`（`:47`，`std::string_view` 用）、
> `#include <vector>`（`:50`）。⇒ **本改动不新增 include**；实施时若发现行号漂移，按内容核对而不是行号。

**两处 `cfg` 赋值**（`main.cpp:280` 单文件 `runMain`、`:697` 多文件）：在既有 `cfg.xxx = ...` 赋值块中追加两行：
```cpp
    cfg.frameRoots = opts.useFrameRoots;
    cfg.rootGroups = opts.rootGroups;
```

### 6.6 帧声明（`emitRootFrame` + `FrameIdGuard`）——**P0-2：必须保存/恢复帧上下文**

**问题（P0-2）**：闭包体（`genFunExprCallableObj` / `genGcUClosure`）是在**外层函数体生成过程中**生成的。若 `emitRootFrame` 只是 `currentFrameId_ = nextFrameSeq_++` 而**不恢复**，闭包体生成完返回外层后，`currentFrameId_` 仍是闭包帧 id ⇒ 外层后续 `genBlock` 会生成 `_rf_<closureId>`，而那是闭包体内的局部变量 ⇒ **编译失败**（`_rf_N` 未声明）。

**反例（必读）**：
```aura
fun f() {
  let g = fun(a: int) { ... }   // 闭包体生成 ⇒ currentFrameId_ = 闭包 id（若不复原）
  if (x) { let s = "x" }        // genBlock 守卫生成 `_rf_<闭包id>` ← f 的作用域里没有这个变量
}
```
嵌套闭包（`f` → 闭包 A → 闭包 B）如果不恢复，出错位置更隐蔽：A 的后续块会引用 B 的 `_rf_`。

**修法：RAII `FrameIdGuard`（栈式，天然处理任意嵌套）**：

```cpp
// CodeGen.h：成员（替换原来的 3 个单值成员）
uint32_t                 currentFrameId_ = 0;   // 当前正在生成的帧 id
bool                     frameEmitted_   = false; // 当前帧是否已发 `_rf_<id>`
uint32_t                 nextFrameSeq_   = 0;   // 帧 id 分配序号（单调递增，永不复原）
uint32_t                 nextBlockId_    = 0;   // 守卫变量命名序号（**全局唯一，永不复原**，见下）
std::vector<uint32_t>    frameIdStack_;         // 帧上下文栈（id）
std::vector<uint8_t>     frameEmittedStack_;    // 帧上下文栈（emitted 标志）
```

```cpp
// CodeGen.h：嵌套类（CodeGenerator 内），构造 push + 发帧声明，析构 pop 恢复
class FrameIdGuard {
public:
    FrameIdGuard(CodeGenerator& g, std::ostream& out) : g_(g) {
        // ① 保存外层上下文
        g_.frameIdStack_.push_back(g_.currentFrameId_);
        g_.frameEmittedStack_.push_back(g_.frameEmitted_ ? 1u : 0u);
        // ② 进入本帧：分配新 id 并发射声明（无开关时 emitRootFrame 内部置 frameEmitted_=false）
        g_.emitRootFrame(out);
    }
    ~FrameIdGuard() {
        // ③ 恢复外层上下文（**必须**；否则外层后续 genBlock 会引用闭包内的 _rf_）
        g_.currentFrameId_ = g_.frameIdStack_.back();      g_.frameIdStack_.pop_back();
        g_.frameEmitted_   = g_.frameEmittedStack_.back() != 0; g_.frameEmittedStack_.pop_back();
        // ⚠️ nextBlockId_ 与 nextFrameSeq_ **不复原**：全局唯一，便于读产物（P2-1）
    }
    FrameIdGuard(const FrameIdGuard&)            = delete;
    FrameIdGuard& operator=(const FrameIdGuard&) = delete;
private:
    CodeGenerator& g_;
};
```

```cpp
// CodeGen.cpp：发射帧声明（不再自己管 nextBlockId_ 重置）
void CodeGenerator::emitRootFrame(std::ostream& out) {
    if (!frameRoots_ || rootGroups_ == 0) { frameEmitted_ = false; return; }
    currentFrameId_ = nextFrameSeq_++;     // 分配新 id（由 FrameIdGuard 的析构负责恢复外层）
    frameEmitted_   = true;
    out << "  aura_rt::RootFrame _rf_" << currentFrameId_ << ";\n";
}
```

**调用点（全部改用 `FrameIdGuard`）**：

| 入口 | 位置 |
| :-- | :-- |
| `genFunDecl` | `DeclFun.cpp:65` 之后、函数体 `genBlock` 之前 → `FrameIdGuard _fg(*this, out);` |
| `genMethodDecl` | `DeclFun.cpp:454` 对应入口 |
| `genConstructor` | `DeclFun.cpp:896` 之后 |
| `DeclGen` 默认方法体 | `DeclGen.cpp:363` 的 `genBlock` 之前 |
| `genFunExprCallableObj` | `ExprClosureCallableObj.cpp` 的 `__invoke` 体之前（**必须**用 guard，不能裸调 emit） |
| `genGcUClosure` | `ExprClosureOldPath.cpp` 的 `operator()` 体之前（同上） |

> **帧对象生命周期**：`_rf_<id>` 是函数体局部变量 ⇒ 函数返回/协程帧销毁时自动析构（摘链）。协程体里它落在**协程帧**（堆）⇒ 挂起不析构、恢复不重注册，与 §0.2 决策 2 一致。
>
> **`nextBlockId_` 不重置（P2-1）**：原来「每帧重置」会让闭包体外层的块 id 从闭包计数继续，产物里 `_rfScope_3` 出现在 `_rfScope_7` 之后，读产物时极易误判归属。改为**全局唯一**（单调递增，永不复原）⇒ 每个守卫名唯一，产物可读。
>
> **为什么 `nextFrameSeq_` 也不复原**：帧 id 只是命名，单调递增保证「同名不可能指向两个不同帧」；复原会让不同帧拿到同一 id（同一函数体内同 id 多帧 ⇒ 产物里 `_rf_0` 重复声明）。

### 6.7 `genBlock` 改造（`src/CodeGen/StmtGen.cpp:170-205`）

**改前（现全文，`StmtGen.cpp:170-205`）**：
```cpp
void CodeGenerator::genBlock(std::ostream& cpp, const BlockStmt& block,
                              bool isCoroutine, FunctionGenContext& c, bool opensScope) {
    // feature-14 U5（change.md §3.5「U5 驱动语句生成」）：块作用域帧。
    //
    // ⚠️ 为什么不复用 ctx().futureVars：它只跟踪「此刻活跃的 future」（消费点即 clear），
    //    而块尾驱动需要「本块声明过的全部」（驱动幂等，已消费的重复驱动无害）。
    //    二者语义不同，故并行维护。
    futureBlockStack_.push_back(FutureBlockFrame{});
    futureBlockStack_.back().opensScope = opensScope;

    for (auto& s : block.stmts) {
        if (s) genStmt(cpp, *s, isCoroutine, c);
    }

    FutureBlockFrame frame = std::move(futureBlockStack_.back());
    futureBlockStack_.pop_back();

    if (opensScope) {
        // 本块真的开了 C++ `{}` → 块尾（调用方的 `}` 之前、变量析构之前）驱动。
        // 铁律 1：必须在变量析构之前，否则读悬垂句柄（UB）。
        // 无 future → 不生成，避免空声明污染产物。
        if (frame.names.empty()) return;
        genFutureDrive(cpp, frame);
    } else {
        // 裸块（genStmt 的 BlockStmt 分支）不生成 `{}` → 其声明提升到外层作用域，
        // 驱动必须压到外层块尾（change.md §3.5 铁律 2）→ 名字并入外层帧。
        if (!frame.names.empty()) {
            if (futureBlockStack_.empty()) return;   // 防御：宁可不驱动也不生成非法 co_await
            auto& outer = futureBlockStack_.back().names;
            for (auto& n : frame.names) {
                if (std::ranges::find(outer, n) == outer.end())
                    outer.push_back(n);
            }
        }
    }
}
```

**改后（完整，新增部分以 `// feature-15 S6` 标注）**：
```cpp
void CodeGenerator::genBlock(std::ostream& cpp, const BlockStmt& block,
                              bool isCoroutine, FunctionGenContext& c, bool opensScope) {
    // feature-14 U5（change.md §3.5「U5 驱动语句生成」）：块作用域帧。
    //
    // ⚠️ 为什么不复用 ctx().futureVars：它只跟踪「此刻活跃的 future」（消费点即 clear），
    //    而块尾驱动需要「本块声明过的全部」（驱动幂等，已消费的重复驱动无害）。
    //    二者语义不同，故并行维护。
    futureBlockStack_.push_back(FutureBlockFrame{});
    futureBlockStack_.back().opensScope = opensScope;

    // feature-15 S6（plan §4.4.2.2 / P0-1）：块级根表守卫。
    //   · 必须在块内任何语句**之前**构造 ⇒ 保证它在块内变量**之后**析构；
    //   · break / continue / return / 内层 catch / 异常展开都会析构它 ⇒ 槽一定被清；
    //   · 只有「本帧已发 `_rf_<id>`」且组开关打开时才生成（否则编不过 / 产物变）。
    //   · 守卫不需要块尾语句配合，块尾**不生成任何清理代码**；
    //   · 守卫析构走 `f_.truncate(mark_)`（**缩容**，P0-1）——不是只置空，否则
    //     `while` 循环每轮 add 都会让 slots_ 单调增长。
    const bool needGuard = opensScope && frameEmitted_ && useFrameRoot(rootGroups_);
    if (needGuard) {
        cpp << indentStr() << "aura_rt::RootFrame::Scope _rfScope_" << nextBlockId_++
            << "(_rf_" << currentFrameId_ << ");\n";
    }

    for (auto& s : block.stmts) {
        if (s) genStmt(cpp, *s, isCoroutine, c);
    }

    FutureBlockFrame frame = std::move(futureBlockStack_.back());
    futureBlockStack_.pop_back();

    if (opensScope) {
        // 本块真的开了 C++ `{}` → 块尾（调用方的 `}` 之前、变量析构之前）驱动。
        // 铁律 1：必须在变量析构之前，否则读悬垂句柄（UB）。
        // 无 future → 不生成，避免空声明污染产物。
        if (frame.names.empty()) return;
        genFutureDrive(cpp, frame);
    } else {
        // 裸块（genStmt 的 BlockStmt 分支）不生成 `{}` → 其声明提升到外层作用域，
        // 驱动必须压到外层块尾（change.md §3.5 铁律 2）→ 名字并入外层帧。
        if (!frame.names.empty()) {
            if (futureBlockStack_.empty()) return;   // 防御：宁可不驱动也不生成非法 co_await
            auto& outer = futureBlockStack_.back().names;
            for (auto& n : frame.names) {
                if (std::ranges::find(outer, n) == outer.end())
                    outer.push_back(n);
            }
        }
    }
}
```

> **注意 `needGuard` 的第三个条件**：`useFrameRoot(rootGroups_)` 传**完整掩码**（非某一组）——只要有任一组开启，块内就可能出现 `add`，守卫就必须存在。若只按 G1 判断会漏掉 G2/G5 的槽。
>
> **`return` 与守卫的顺序**：函数里 `if (frame.names.empty()) return;` 是**生成器**的早退（生成期），不是生成代码里的 `return`——守卫已经打印到 `cpp` 里，不受影响。

### 6.8 发射点双形态（G1 示例：`DeclFun.cpp:221-227` 形参）

**改前**（`DeclFun.cpp:221-227`）：
```cpp
    for (auto& p : decl.params) {
        if (!p.type) continue;
        std::string ptype = mapParamType(*p.type);
        std::string varName = safeName(p.name);
        if (isGcPointerType(ptype)) {
            out << "  aura_rt::GcRootHandle<decltype(" << varName << "_raw)> "
                << varName << "(" << varName << "_raw);\n";
```

**改后**：
```cpp
    for (auto& p : decl.params) {
        if (!p.type) continue;
        std::string ptype = mapParamType(*p.type);
        std::string varName = safeName(p.name);
        if (isGcPointerType(ptype)) {
            if (useFrameRoot(RootGroup::G1)) {
                // 新形态：裸变量副本（访问语法不变，genIdentifier 不再输出 .get()）
                //          + 帧槽登记（GC 通过 &varName 读写）
                out << "  auto* " << varName << " = " << varName << "_raw;\n";
                out << "  _rf_" << currentFrameId_
                    << ".add((aura_rt::GcObject**)&" << varName << ");\n";
            } else {
                out << "  aura_rt::GcRootHandle<decltype(" << varName << "_raw)> "
                    << varName << "(" << varName << "_raw);\n";
            }
```

> **`_raw` 形参的去向**：新形态下 `varName_raw` 仍由签名保留（签名不动 ⇒ 调用点零改动），只多一行裸指针副本；`genIdentifier` 对 G1 变量必须**不再**输出 `.get()`（这就是名字集合 `gcRootVarNames_` 对 G1 变量停止登记的时点）。

### 6.9 G2 示例（`StmtLet.cpp:87-106` 解构 let）

```cpp
// 旧（G2 未开，逐字保持现状）：
writeLine(cpp, "aura_rt::GcRootHandle<decltype(" + tvar + "_raw)> " + tvar
             + "(" + tvar + "_raw, aura_rt::GcRootScope::ThreadLocal);");
// 新（G2 开）：裸变量 + 帧槽；不生成槽号变量（守卫负责清槽）
writeLine(cpp, "auto* " + tvar + " = " + tvar + "_raw;");
writeLine(cpp, "_rf_" + std::to_string(currentFrameId_)
             + ".add((aura_rt::GcObject**)&" + tvar + ");");
```

**46 个 G2 发射点的逐点分类**（A=已有裸变量直接 add / B=需新增裸变量 / C=ViewRoot 保留 / D=静态根保留：A 10、B 28、C 8、D 2）见 `plan/f15-s9-gc-root-frame.md` §4.4.3 的 46 行表；实施时按该表逐条改，**不要自行增删**。

### 6.10 IIFE 出口（**P1-3：落点清单 + 单点注入**）

IIFE（立即调用的 lambda）复用**外层帧**：在 IIFE 函数体**第一条语句**处生成一个守卫：
```cpp
// 生成形态：
// [&]() -> T { aura_rt::RootFrame::Scope _rfScope_<blk>(_rf_<id>); ... }()
```
IIFE 正常返回、`return` 提前结束、异常展开都走守卫析构 ⇒ 临时槽全清。**不给 IIFE 独立帧**（每 IIFE 一次 vector 分配，代价过高）。

#### 6.10.1 落点清单（实测：`rg '\[&\]\(\)' src/CodeGen` → **37 处 / 14 文件**）

> 这是 **S6 实施时的逐点核对清单**。漏一处 ⇒ 该 IIFE 内 `add` 的临时槽无守卫 ⇒ 出 IIFE 后槽仍指着 IIFE 局部变量（已析构）⇒ 与终审 P0-1 同类的 UAF 窗口。

| 文件 | 行号（`[&]()` 位置） | 数量 |
| :-- | :-- | ---: |
| `CodeGen.cpp` | 549 | 1 |
| `ExprAccess.cpp` | 68 / 265 / 437 | 3 |
| `ExprBinary.cpp` | 215 | 1 |
| `ExprCall.cpp` | 547 / 561 | 2 |
| `ExprClosure.cpp` | 43 / 87 / 668 | 3 |
| `ExprClosureArgs.cpp` | 145 / 325 / 398 / 484 | 4 |
| `ExprClosureCallableObj.cpp` | 238 / 260 | 2 |
| `ExprClosureOldPath.cpp` | 259 / 496 | 2 |
| `ExprGen.cpp` | 250 / 658 / 708 / 735 / 1031 | 5 |
| `ExprMethodCall.cpp` | 851 / 982 | 2 |
| `StmtControl.cpp` | 429 | 1 |
| `StmtLet.cpp` | 648 / 689 / 853 / 988 | 4 |
| `StmtMatch.cpp` | 118 | 1 |
| `UnionBoxing.cpp` | 108 / 132 / 152 / 206 / 227 / 489 | 6 |
| **合计** | —— | **37** |

> 实测命令（实施时复跑，行号漂移以复跑为准）：
> ```powershell
> rg -n '\[&\]\(\)' src/CodeGen | Measure-Object -Line      # 期望 37
> rg -n '\[&\]\(\)' src/CodeGen                              # 逐条核对归属
> ```
> ⚠️ `rg '\[&\]'`（不带 `()`）会命中 **76** 处，其中一半是**生成的 lambda 文本**（不是 IIFE，不立即调用）⇒ **以 `[&]()` 的 37 处为准**。

#### 6.10.2 单点注入（推荐做法，保证不漏）

**不要**在每个 IIFE 点手写守卫字符串——新增一个唯一入口，所有 IIFE 生成都过它：

```cpp
// CodeGenerator 新辅助（CodeGen.h 声明 / CodeGen.cpp 定义）
//   在「已经输出 `[&]() -> T {` 之后」调用，负责在体首注入守卫。
void CodeGenerator::emitIifeScopeGuard(std::ostream& out) {
    if (!frameEmitted_ || !useFrameRoot(rootGroups_)) return;   // 无帧 / 开关关 ⇒ 零发射
    out << " aura_rt::RootFrame::Scope _rfScope_" << nextBlockId_++
        << "(_rf_" << currentFrameId_ << ");";
}
```

**落点核对的两条判据**（S6 验收时用）：
1. 产物里 `RootFrame::Scope` 的出现次数 ≥ 「含 `add` 的 IIFE 数 + 含 `add` 的块数」（保守下界）；
2. 任一 `_rf_<id>.add(` 所在的 IIFE `{` 之后、到下一个 `}` 之间，必须有对应的 `_rfScope_`——用差分 harness 的 `while + break`/`return`/`try` 样本覆盖（漏守卫会在 ASAN 下暴露写回悬垂栈）。

> **为什么不能只靠「IIFE 很短、不会 GC」**：IIFE 内部可能有分配（新对象构造、字符串拼接）⇒ 可能在 IIFE 内触发安全点 ⇒ 槽必须在那之前就是有效的根；而 IIFE 返回后槽必须被清（否则悬垂）。两端都由守卫保证。

### 6.11 闭包体（`__invoke` / `operator()`）

```cpp
// 闭包体首行（在 __invoke 体内，不是外层函数体）：
aura_rt::RootFrame _rf_<closureId>;
// 闭包体的每个本地根化变量走同一个 _rf_<closureId>；
// 捕获槽（cap_*）不 add（在 __c 对象内，GC 描述符已追踪；需要时复制到局部再 add，见 S8）。
```

**两种闭包形态（必须区分）**：
1. **普通 lambda**：`__invoke`/`operator()` 是普通函数 ⇒ `RootFrame` 在**调用栈帧**，返回即析构（清槽 + 摘链）。
2. **协程 lambda**（`closureIsCoro`）：`operator()` 本身是协程函数 ⇒ `RootFrame` 落在**协程帧（堆）**，挂起不析构、协程帧销毁时才析构。

两者都是「函数局部」语义，差别**只在析构时机**；生成侧**不需要额外分支**——同一个 `_rf_<closureId>` 声明即可，与 §0.2 决策 2（协程挂起不 remove 帧）一致。

---

## §7 测试方案

### 7.1 S5 单测：`test/rt/test_gc_root_frame.cpp`（**新建，11 条**）

- **suite 名固定为 `GcRootFrame`**（`--filter=` 是 **suite 名精确匹配**：`test/framework/test_main.cpp:44` `if (!filter.empty() && t.suite != filter) continue;`）。
- 文件被 `test/CMakeLists.txt:53-70` 的 `GLOB_RECURSE` 自动收，**无需改 CMake**。
- 用例名统一 `RootFrame_` 前缀（**仅命名习惯，不参与过滤**）。

| # | 用例名 | 场景 | 断言 |
| ---: | :-- | :-- | :-- |
| 1 | `RootFrame_EmptyNoop` | 构造/析构空帧，不触发 GC | `count()==0`；不崩溃 |
| 2 | `RootFrame_AddAndSlot` | `add` 两个槽 | `slot(i)` 返回同一地址；`count()==2` |
| 3 | `RootFrame_ClearSkips` | 槽值置 `nullptr` 后 GC | 对象被回收（无根） |
| 4 | `RootFrame_MarkKeeps` | 槽指向对象，`aura_rt::gc_force_major()` | 对象存活 |
| 5 | `RootFrame_CompactUpdates` | 槽指向 young 对象，触发 compact | 槽值 = 新地址（`forwarded` 生效） |
| 6 | `RootFrame_DtorUnregisters` | 帧析构后再 GC | 对象可回收（链已摘） |
| 7 | `RootFrame_Nested` | 外层帧 + 内层帧各自槽 | 两对象都存活 |
| 8 | `RootFrame_CrossThread` | **A 线程构造/登记帧 → A 到达安全点停靠 → B 线程触发 GC → 校验 → A 恢复后析构** | 不崩、对象存活、析构后摘链 |
| 9 | `RootFrame_ReassignFollows` | 变量重赋值（槽内存改指）后 GC | 新对象存活、旧对象可回收 |
| 10 | `RootFrame_ScopeClearsOnEarlyExit` | 块内 `add` 后**提前跳出**（C++ 侧用 `goto` / 提前 `return` 模拟 Aura 的 `break`/`return`），守卫析构 | 守卫析构后 `count()` **缩回** `mark`（`EXPECT_EQ(f.count(), base)`）+ `slot(base)==nullptr` ⇒ 对象可回收 |
| 11 | `RootFrame_ScopeReusesSlots` | 循环 1000 轮反复进出块（每轮进块 `add`、出块守卫析构） | 每轮 `count()==base+1`（**槽位 LIFO 复用，不单调增长**）；1000 轮后 `count()==base` |

**完整文件骨架（可直接落地）**：

```cpp
// test/rt/test_gc_root_frame.cpp
// feature-15 S5：RootFrame（帧级根表）单测。suite = GcRootFrame（--filter=GcRootFrame）
#include "../framework/test_framework.h"
#include "gc/gc.h"
#include "gc/root_frame.h"

#include <thread>
#include <atomic>

using namespace aura_rt;

// 便捷：把某个栈变量登记进帧（槽存「变量地址」）
static void addSlot(RootFrame& f, GcObject*& var) {
    f.add(reinterpret_cast<GcObject**>(&var));
}

// ★ P1-1：分配一个**可被回收**的 GC 字符串（非 intern！）
//   ⚠️ 绝对不要用 aura_rt::intern_string：intern 池的每个字符串都由
//      GcRootHandle<...>(..., GcRootScope::Global) 持有（string.cpp 的 _cache[]）
//      ⇒ **全局根常驻、永不回收**（runtime/types.cpp:58 注释同样写明「全部工厂走
//      intern_string（全局根常驻）」）。用它测「回收」必然失败（对象永远活着）。
//   GcString::make(...) 是非 intern 工厂（runtime/builtin/string.h:37-39）⇒ 无根即可回收。
//   命名里的 "Collectable" 就是提醒后来者：这里要的是「能死」的对象。
static GcObject* makeCollectableString(const char* tag) {
    return static_cast<GcObject*>(aura_rt::GcString::make(tag));
}

// 存活/回收判定：weak 句柄（真实 API：gc.h:154-157 的 GcWeakHandle<T>；对象回收后 get()==nullptr）
//   必须在对象存活时**先**构造（构造即注册），GC 之后再查 get()。
using ObjWeak = aura_rt::GcWeakHandle<aura_rt::GcObject>;

TEST(GcRootFrame, RootFrame_EmptyNoop) {
    RootFrame f;
    EXPECT_EQ(f.count(), 0u);
    EXPECT_EQ(f.slot(0), nullptr);   // 越界取槽返回 nullptr
}

TEST(GcRootFrame, RootFrame_AddAndSlot) {
    RootFrame f;
    GcObject* a = nullptr;
    GcObject* b = nullptr;
    const uint32_t i0 = f.add(reinterpret_cast<GcObject**>(&a));
    const uint32_t i1 = f.add(reinterpret_cast<GcObject**>(&b));
    EXPECT_EQ(f.count(), 2u);
    EXPECT_EQ(i0, 0u);
    EXPECT_EQ(i1, 1u);
    EXPECT_EQ(f.slot(0), reinterpret_cast<GcObject**>(&a));
    EXPECT_EQ(f.slot(1), reinterpret_cast<GcObject**>(&b));
}

TEST(GcRootFrame, RootFrame_ClearSkips) {
    GcObject* obj = makeCollectableString("F15_FRAME_CLEARSKIPS");
    ObjWeak w(obj);                                // 存活时先建 weak
    {
        RootFrame f;
        GcObject* var = obj;
        addSlot(f, var);
        f.clear(0);                                // 槽清零 ⇒ 无根
        gc_force_major();
    }
    EXPECT_EQ(w.get(), nullptr);                   // 被回收
}

TEST(GcRootFrame, RootFrame_MarkKeeps) {
    GcObject* obj = makeCollectableString("F15_FRAME_MARKKEEPS");
    ObjWeak w(obj);
    RootFrame f;
    GcObject* var = obj;
    addSlot(f, var);
    gc_force_major();
    EXPECT_EQ(w.get(), obj);                       // 帧槽是根 ⇒ 对象存活
}

TEST(GcRootFrame, RootFrame_CompactUpdates) {
    GcObject* obj = makeCollectableString("F15_FRAME_COMPACT");   // 新分配 ⇒ young 区
    ObjWeak w(obj);
    RootFrame f;
    GcObject* var = obj;
    addSlot(f, var);
    // 真实 compact 入口（test_enum_gc.cpp:46-47 同款）：
    //   先 gc_force_major()（STW + flush 全部 TLAB），再显式 compact(All) 触发搬运。
    gc_force_major();
    GcHeap::instance().compact(GcHeap::CompactScope::All);
    EXPECT_NE(w.get(), nullptr);                   // 对象仍活（被搬走、未回收）
    EXPECT_EQ(var, w.get());                       // ★ 承重点：槽（&var）已被写回新地址
}

TEST(GcRootFrame, RootFrame_DtorUnregisters) {
    GcObject* obj = makeCollectableString("F15_FRAME_DTOR");
    ObjWeak w(obj);
    {
        RootFrame f;
        GcObject* var = obj;
        addSlot(f, var);
        gc_force_major();
        EXPECT_EQ(w.get(), obj);                   // 帧在 ⇒ 存活
    }                                              // 帧析构 ⇒ 摘链
    gc_force_major();
    EXPECT_EQ(w.get(), nullptr);                   // 无根 ⇒ 回收
}

TEST(GcRootFrame, RootFrame_Nested) {
    GcObject* outer = makeCollectableString("F15_FRAME_NESTED_OUTER");
    GcObject* inner = makeCollectableString("F15_FRAME_NESTED_INNER");
    ObjWeak wo(outer);
    ObjWeak wi(inner);
    RootFrame fo;
    GcObject* vo = outer;
    addSlot(fo, vo);
    {
        RootFrame fi;
        GcObject* vi = inner;
        addSlot(fi, vi);
        gc_force_major();
        EXPECT_EQ(wo.get(), outer);
        EXPECT_EQ(wi.get(), inner);
    }                                              // 内层帧析构
    gc_force_major();
    EXPECT_EQ(wo.get(), outer);                    // 外层帧仍活
    EXPECT_EQ(wi.get(), nullptr);                  // 内层帧已摘 ⇒ 回收
}

// ⚠️ 停靠前提（不得省略）：slots_ 是普通 vector，add() 的 push_back 与 GC 线程的
//    count()/slot(i) 遍历**不可并发**（重分配 ⇒ 数据竞争 UB）。本用例固定：
//    ① A 构造帧并 add，**之后不再 add**；② B 线程触发 GC（此时 A 不在任何 vector 操作里）；
//    ③ 校验存活；④ A 析构帧 → 再 GC → 回收。
//    真正的「A 持续 add + B 同时 GC」是 UB，不写这种用例。
//
// ⚠️⚠️ P1-2：GC 的 STW 停靠协议基于**已注册线程**（threadRootLists_ / safepoint 协作），
//    裸 std::thread **没有 registerThread** ⇒ 下列三种情况必有一种成立，S5 step 0 必须实测：
//      (a) 裸 std::thread 里调 gc_force_major() 合法（GC 只等已注册线程）⇒ 保留本形态；
//      (b) 不合法（断言 / 崩溃 / 死等）⇒ 让 B 先 GcHeap::registerThread()、结束后
//          unregisterThread()，再调 gc_force_major()；
//      (c) 两条都不适用 ⇒ 降级为**单线程**用例（同一线程 GC），跨线程只保留
//          「帧注册线程 ≠ 析构线程 ⇒ 全局链 + mutex 保证正确」的结构性断言。
//    ★ 实施时先跑探针（见 §7.1 step 0 第 4 项），按实测结果二选一定稿，不许含糊。
TEST(GcRootFrame, RootFrame_CrossThread) {
    GcObject* obj = makeCollectableString("F15_FRAME_CROSSTHREAD");
    ObjWeak w(obj);
    {
        RootFrame f;                               // ① A（主线程）构造帧
        GcObject* var = obj;
        addSlot(f, var);                           //    add 完成，后续不再 add
        std::thread b([] { gc_force_major(); });   // ② B 线程触发 STW + GC（形态待 step 0 定稿）
        b.join();
        EXPECT_EQ(w.get(), obj);                   // ③ 帧是根 ⇒ 对象存活
    }                                              // ④ 帧析构（跨线程链由 mutex 保护）
    gc_force_major();
    EXPECT_EQ(w.get(), nullptr);                   //    无根 ⇒ 回收
}

TEST(GcRootFrame, RootFrame_ReassignFollows) {
    GcObject* oldObj = makeCollectableString("F15_FRAME_REASSIGN_OLD");
    GcObject* newObj = makeCollectableString("F15_FRAME_REASSIGN_NEW");
    ObjWeak wo(oldObj);
    ObjWeak wn(newObj);
    RootFrame f;
    GcObject* var = oldObj;
    addSlot(f, var);
    var = newObj;                                  // 变量重赋值（槽内存改指）
    gc_force_major();
    EXPECT_EQ(wn.get(), newObj);                   // 新对象被帧槽保活
    EXPECT_EQ(wo.get(), nullptr);                  // 旧对象不再被根引用 ⇒ 回收
}

// P0-1 回归：块尾语句方案在提前退出时必漏；Scope 守卫必须**截断回 mark**（不是只置空）。
TEST(GcRootFrame, RootFrame_ScopeClearsOnEarlyExit) {
    GcObject* obj = makeCollectableString("F15_FRAME_SCOPE_EXIT");
    ObjWeak w(obj);
    RootFrame f;
    const uint32_t base = f.count();               // 模拟「外层已有槽」的基准
    {
        RootFrame::Scope guard(f);                 // 块入口构造（mark = count()）
        GcObject* var = obj;
        addSlot(f, var);
        EXPECT_EQ(f.count(), base + 1);            // 块内确实新增了 1 个槽
        if (f.count() > base) {                    // 模拟 `if (...) break;`
            goto after_block;                      // ← 提前退出，跳过一切块尾语句
        }
        // 直线路径（不会走到这里）
    }
after_block:
    // ★ 承重点 1：槽位必须真的**缩容**（P0-1）——只置空不缩容会让 slots_ 单调增长。
    EXPECT_EQ(f.count(), base);                    // 守卫析构后 count 回到 mark
    EXPECT_EQ(f.slot(base), nullptr);              // 该槽已不可见（越界取槽返回 nullptr）
    gc_force_major();
    EXPECT_EQ(w.get(), nullptr);                   // 承重点 2：无根 ⇒ 回收（守卫语义生效）
}

// P0-1 资源回归：循环里反复进出块，slots_ **不得单调增长**（LIFO 复用）。
TEST(GcRootFrame, RootFrame_ScopeReusesSlots) {
    RootFrame f;
    const uint32_t base = f.count();
    for (int i = 0; i < 1000; ++i) {
        RootFrame::Scope guard(f);                 // 每轮进块 → add → 出块 truncate
        GcObject* var = nullptr;
        addSlot(f, var);
        EXPECT_EQ(f.count(), base + 1);            // 每轮都只有 1 个槽（复用，不累加）
    }
    EXPECT_EQ(f.count(), base);                    // 1000 轮后仍回到 base
}
```

> **辅助封装的真实性（已逐条对源码核实，不是 placeholder）**：
> - `makeCollectableString(tag)` = `static_cast<GcObject*>(aura_rt::GcString::make(tag))` —— **非 intern 工厂**（`runtime/builtin/string.h:37-39` 的 `static GcString* make(const char*)`）；**不能**用 `intern_string`（原因见下 P1-1）；
> - `ObjWeak` = `aura_rt::GcWeakHandle<T>`（`runtime/gc/gc.h:154-157`，`T* get() const` 在 `:157`；`explicit GcWeakHandle(T* obj)` 构造即注册）；
> - `gc_force_major()` = `aura_rt::gc_force_major()`（`gc.h:771`）；
> - `GcHeap::instance().compact(GcHeap::CompactScope::All)` —— `test/rt/test_enum_gc.cpp:46-47` 同款调用。
>
> **⚠️ P1-1：绝不能拿 `intern_string` 测「回收」**。intern 池的每个字符串都由全局根持有（`string.cpp` 的 `static GcRootHandle<GcString*>* _cache[2048]`，构造时用 `GcRootScope::Global`）；`runtime/types.cpp:58` 的注释也写着「全部工厂走 `intern_string`（**全局根常驻**）」。⇒ intern 对象**永不回收**，用它写的「回收断言」必然失败，还会掩盖真实的回收行为。本文件的所有「回收」用例统一用 `GcString::make`（非 intern）。
>
> ### 7.1.1 S5 step 0：五个必须先跑的最小探针（AGENTS.md「替换不可用 API 前必须实测」）
>
> 写进 `scripts/_f15_s9_probe/step0_probe.cpp`（独立可执行，**不进仓库构建**），跑通再写正式单测：
>
> | # | 探针 | 期望结果 | 若不成立的处置 |
> | ---: | :-- | :-- | :-- |
> | 1 | `GcString::make("X")` 非 null 且 `view()=="X"` | 成立 | 换 `GcString::from(...)`（`string.h:43-46`） |
> | 2 | **intern vs make 对照**：两者各建 weak，清掉所有引用后 `gc_force_major()` | `make` 的 `weak.get()==nullptr`；`intern` 的 `weak.get()!=nullptr` | 若 `make` 也不回收 ⇒ 换其他非 intern 容器对象（如 `Array<int32_t>`）并重测 |
> | 3 | `GcWeakHandle` 的回收语义（对象被回收后 `get()==nullptr`） | 成立 | 若 weak 在回收后悬垂 ⇒ 改用「分配计数差」判定（`gc=` 统计），并回报 |
> | 4 | **裸 `std::thread` 调 `gc_force_major()`**（P1-2） | (a) 合法 ⇒ 保留 §7.1 形态；(b) 崩溃/断言/死等 ⇒ 加 `GcHeap::registerThread()`；(c) 都不适 ⇒ 降级为单线程用例 | **必须实测三选一**，不许含糊 |
> | 5 | 测试框架的 `EXPECT_EQ` 能否比较 `GcObject*` | 能 ⇒ 用 `EXPECT_EQ`；不能 ⇒ 改 `EXPECT_TRUE(w.get() == obj)` | 语义等价，不降低断言强度 |

### 7.2 S5 探针（不进构建）

`scripts/_f15_s9_probe/root_frame_probe.cpp`：手写 C++ 最小消费端，模拟「函数帧 + GC/compact + 槽校验」，用 `g++ -fsyntax-only` 做编译期校验 + 本地运行验证语义。目的：**纯单测之外**至少有一个「像生成代码那样使用 `RootFrame`」的消费点。

### 7.3 差分 harness（**S6 起**，`scripts/f15_diff_baseline.ps1`）

**为什么不扩展 md5 脚本**：md5 比「产物字节」，差分比「运行行为」——语义不同，混在一起会互相污染。

**流程**（对每个样本 key）：
```powershell
# 1) 旧轨：无开关 → old.cpp + old.exe
.\build\aurac.exe <src> --cpp scripts\_f15_diff\out\<key>\old.cpp -o scripts\_f15_diff\out\<key>\old.exe
# 2) 新轨：带开关 → new.cpp + new.exe
.\build\aurac.exe <src> --use-frame-roots --root-groups=<groups> --cpp ...\new.cpp -o ...\new.exe
# 3) 运行两 exe（stdin 关闭/空），捕获 stdout / stderr / exit code
# 4) 归一化后比较 → PASS / DIFF / COMPILE_FAIL
```

**归一化白名单（硬要求）**：
- 比较：**exit code** + **stdout** + **归一化 stderr**；
- 丢弃：stdout/stderr 中以 `GC:` 开头的行（`safepoint.cpp:491-506` 的统计）；
- 丢弃 stderr 中的 `last=数字ms`（耗时，必然不同）；
- `gc=` 计数**默认不比**（两套根表的内存布局不同 ⇒ 分配序列可能变）；只在「固定 `gc_force()` 次数」的专项样本里比。

### 7.4 41 条断言的处置

`test/` 下 `EXPECT_(CONTAINS|NOT_CONTAINS)(...GcRootHandle` 共 **41 行 / 13 文件**（A14，已漂移 +1）。逐条处置表（U=更新 / K=保留 / R=重写）见 `plan/f15-s9-gc-root-frame.md` §4.7.4，**实施时按表逐条改，不得跳条**。S6 先改 G1 相关（#8/#9/#22/#23/#26–#29/#40 等）。

### 7.5 交叉自查（实现语义 ↔ 测试覆盖）

| `Scope` 需覆盖的退出路径 | 谁来保证 | 测试覆盖 |
| :-- | :-- | :-- |
| 正常执行到块尾 | C++ 作用域析构 | 用例 #1/#2（守卫正常析构，间接） |
| `break` / `continue` | C++ 作用域析构（语言保证） | 用例 #10 用 `goto` **等价模拟**（同一析构机制） |
| 块内 `return` | C++ 作用域析构 | 用例 #10 的 `goto` 同机制；另由 S6 差分样本覆盖（含 `return` 分支） |
| 内层 `catch` | C++ 栈展开 | 差分样本 `H*` 中的 throw/catch 样本 + ASAN |
| 异常展开到块外 | C++ 栈展开 | 同上（S6 差分 + ASAN） |
| 协程挂起（不析构） | 协程帧语义 | 用例 #8 的 CrossThread 前提 + S6 协程样本差分 |

| 实现断言 | 测试断言 | 一致性 |
| :-- | :-- | :-- |
| 单测**11 条**（§7.1 / §8.1） | `--filter=GcRootFrame` 期望 **11 passed / 0 failed**（§8.1） | ✅ 一致 |
| `RootFrame::Scope` 析构后 `count()` **缩回 `mark`**（P0-1：`truncate` 真的 `resize` 缩容） | 用例 #10 断言 `EXPECT_EQ(f.count(), base)` + `slot(base)==nullptr` | ✅（**本轮修正**：旧稿只写「count 回到 mark」但实现是只置空的 `clearRange`，是**错误声明**） |
| 槽位 LIFO 复用（长循环不增长） | 用例 #11：1000 轮进出块后 `count()==base` | ✅ |
| `clearRange` 截断 `end > size` | 用例 #1 的 `slot(0)==nullptr`（越界安全） | ✅ |
| 析构摘链 | 用例 #6/#7 | ✅ |
| 帧上下文保存/恢复（P0-2） | **单测不覆盖**（生成器侧行为）→ 由 S6 产物 grep（`_rfScope_` 的帧 id 必须都属于当前帧）+ 差分 harness 覆盖 | ⚠️ 如实标注 |

> **⚠️ 已知覆盖缺口（如实记录）**：
> 1. `RootFrame_ScopeClearsOnEarlyExit` 用 `goto` 模拟 `break`——**不是**真实的 Aura `break` 端到端测试。真正的端到端验证在 S6 的差分 harness（含 `while + break`、`return`、`try/catch` 样本）。单测只保证「守卫析构 = 缩容 + 清槽」这一机制正确。
> 2. **P0-2（帧 id 恢复）没有单测**：这是 CodeGen 生成期的行为，`RootFrame` 的单测覆盖不到。验证方式 = S6 的产物检查（每个 `_rfScope_<n>` 里的 `<id>` 必须与该作用域可见的 `_rf_<id>` 声明一致；闭包体返回外层后不得再出现闭包 id）+ 差分 + 编译通过本身就是判据（错了直接编译失败）。

---

## §8 实施顺序与每步验收判据

> **铁律**：S5 是唯一「零行为变化」阶段（不接 CodeGen）⇒ **必须先独立提交并通过 md5 12/12**，再动 `src/`。
> 每一阶段的验收命令都要**实测贴输出**，不接受「应该没问题」。

### 8.1 S5（runtime 全套 + 单测，**不接 CodeGen**）

**实施步骤**：

| # | 动作 | 文件 |
| ---: | :-- | :-- |
| **0** | **跑 §7.1.1 的 5 个 step 0 探针**（`GcString::make` 可用 / intern 不可回收 vs make 可回收 / weak 回收语义 / 裸 `std::thread` 调 `gc_force_major` 是否合法 / `EXPECT_EQ` 可打印性）——**五项全绿再动代码** | `scripts/_f15_s9_probe/step0_probe.cpp`（独立，不进构建） |
| 1 | 新建 `root_frame.h`（§1 全文，含 `Scope` + `truncate`） | `runtime/gc/root_frame.h`（新） |
| 2 | 加前向声明 + 2 成员 + 2 公开 API + 末尾 include（§2 四处） | `runtime/gc/gc.h` |
| 3 | 加 `registerFrameRoot` / `unregisterFrameRoot`（§3） | `runtime/gc/roots.cpp` |
| 4 | `scanRootsOnly` 插步骤 1.5（§4） | `runtime/gc/mark_sweep.cpp` |
| 5 | `updateAllReferences` 插步骤 1.5（§5） | `runtime/gc/compact.cpp` |
| 6 | 新建 11 条单测（§7.1） | `test/rt/test_gc_root_frame.cpp`（新） |
| 7 | 探针（仅 `-fsyntax-only` + 本地跑，不进构建） | `scripts/_f15_s9_probe/root_frame_probe.cpp` |

**验收命令与期望数字**：
```powershell
cmake --build build                                    # rc=0
cmake --build test/build --target aura_tests_rt        # rc=0
.\test\build\aura_tests_rt.exe --filter=GcRootFrame    # 期望 11 passed / 0 failed
.\scripts\f15_md5_baseline.ps1                         # 期望 12/12 PASS（产物不变）
rg -c 'RootFrame' src/CodeGen                          # 期望 0（S5 不接 CodeGen）
rg -n 'frameRootsHead_' runtime/gc                     # 期望 6 处（gc.h 1-2 + roots.cpp 4-5）
rg -n 'truncate' runtime/gc/root_frame.h               # 期望 3 处（声明 + 实现 + Scope 析构调用）
rg -n 'clearRange' runtime/gc/root_frame.h             # 仅剩声明 + 实现（Scope 里不得出现）
```

> **`frameRootsHead_` 判据说明**：`gc.h` 1 处成员声明 + 1 处注释/或 2 处（声明 + 构造函数初始化），`roots.cpp` 4 处（register 2 + unregister 2）——合计 6 处。若实测是 5 或 7，以「声明 1 + register 2 + unregister 2」为准核对，**不要为了让数字对上而改代码**。

### 8.2 S6（双轨开关 + G1，可独立提交）

| # | 动作 | 文件/位置 |
| ---: | :-- | :-- |
| 1 | `RootGroup` 枚举 + `CodeGenConfig` +2 字段（§6.1/§6.2） | `CodeGen.h:82-100` 区 |
| 2 | `CodeGenerator` 成员 + `useFrameRoot`（§6.3） | `CodeGen.h:1706` 区 |
| 3 | 逐字段拷贝（§6.4） | `CodeGen.cpp:149` 后 |
| 4 | CLI 解析 + `parseRootGroups`（§6.5） | `main.cpp:60-78`、`:280`、`:697` |
| 5 | `emitRootFrame` + 5 个函数入口 + 3 个闭包入口调用（§6.6） | `DeclFun.cpp` / `DeclGen.cpp` / `ExprClosure*` |
| 6 | `genBlock` 块级守卫（§6.7） | `StmtGen.cpp:170-205` |
| 7 | G1 发射点双形态（§6.8，12 点） | `DeclFun.cpp:221/224/229/826/839/842/847/945/965/968/973`、`DeclGen.cpp:335` |
| 8 | 差分脚本 + 4 样本（§7.3） | `scripts/f15_diff_baseline.ps1`（新） |
| 9 | 更新 41 条断言中 G1 相关（§7.4） | `test/codegen/*` |

**验收命令**：
```powershell
cmake --build build                                          # rc=0
.\scripts\f15_diff_baseline.ps1 -Group G1                    # 期望 16/16 PASS
.\scripts\f15_md5_baseline.ps1                               # 期望 12/12 PASS（默认关闭时产物不变）
.\test\build\aura_tests.exe                                  # 期望 0 failed
rg -c 'useFrameRoot' src/CodeGen                             # ≥ 12（G1 发射点均过单点决策）
```

### 8.3 S7（G2 46 点 + G5 10 点）

```powershell
.\scripts\f15_diff_baseline.ps1 -Group G2                    # 16/16 PASS
.\scripts\f15_diff_baseline.ps1 -Group G5                    # 16/16 PASS
.\test\build\aura_tests.exe                                  # 0 failed
rg -c 'aura_rt::GcRootHandle<' src/CodeGen                   # 从 97 → ≤ 60（G1+G2+G5 已切）
```

> G2 的 46 点按 `plan` §4.4.3 逐点表（A10/B28/C8/D2）改；**C 类 8 点是 `ViewRoot`，本轮保留**。

### 8.4 S8（G4 跨线程 15 点）

**关键约束**：lambda 捕获值在 **GC 堆对象**里（`__closure_N::cap_x`），compact 会搬 ⇒ **不能 `add(&cap_x)`**。做法：lambda 体首行把捕获值复制到栈局部，再 `add(&_cap_x)`：
```cpp
// 生成形态（lambda 体内）：
auto _cap_x = this->cap_x;                                   // 栈局部（地址稳定）
_rf_<id>.add((aura_rt::GcObject**)&_cap_x);
```

```powershell
.\scripts\f15_diff_baseline.ps1 -Group G4                    # 16/16 PASS（含 spawn/sync 样本）
# ASAN（按 AGENTS.md §七 的绕法：先 UCRT64 生成 .cpp 再 ASAN 编译）
.\ASAN_Test.ps1 scripts\_f15_s9_samples\spawn_multi.cpp      # rc=0，无 AddressSanitizer 特征
```

### 8.5 S9（删 G3 名字集合 + 旧路径）

**删除顺序（防一次大爆炸）**：
1. 先删发射点（97 → 0，按组已切换）；
2. 再删名字集合的**写点**（129 → 0）；
3. 最后删**读点**与 `IterVarGuard`；
4. `handles.h` 只删 CodeGen 专用辅助；**`Ref`/`Value`/`Global`/`ViewRoot` 四模式全保留**（`runtime/task.h:73-77`、`thread_pool.h:91-117` 依赖 Ref）。

```powershell
rg -c 'gcRootVarNames_|gcRootTypes_|viewRootVarNames_|viewRootTypes_' src/CodeGen   # 期望 0
rg -c 'aura_rt::GcRootHandle<|aura_rt::ViewRoot<' src/CodeGen                        # 期望 ≤ 8
rg -c 'lastClosure' src/CodeGen                                                      # 期望 0（S2 已删）
wc -l runtime/gc/handles.h runtime/gc/root_frame.h                                   # handles = 实测（预估 55–70）、root_frame ≤ 100、合计 ≤ 140 目标
.\test\build\aura_tests.exe                                                          # 0 failed
.\scripts\f15_md5_baseline.ps1                                                       # 12/12 PASS（S9 后产物稳定，md5 重新基线）
```

> **行数口径（定稿）**：不设 `handles.h ≤ 40` 硬红线（那是把行数转移到 `root_frame.h` 的错觉）。S9 回报贴**逐文件实测行数**，合计超 140 给理由。

---

## §9 风险与回退

### 9.1 风险表

| 编号 | 风险 | 等级 | 缓解 | 兜底 |
| :-- | :-- | :-: | :-- | :-- |
| **R1** | **槽未清 / 提前退出必漏**（槽地址悬垂 → GC 写回别人的栈位 → 栈破坏/段错误） | 中/高 | 块级 `RootFrame::Scope` 守卫（§6.7）覆盖 `break`/`continue`/`return`/内层 catch/异常展开；`mark_` 取运行期 `count()` ⇒ 分支错位亦免疫 | 关开关回旧路径 |
| **R2** | 守卫**构造点整段漏发**（某块既没发守卫又含 `add`） | 中 | 产物 grep `RootFrame::Scope` 计数 + 差分 harness + ASAN 压测 | 同上 |
| **R2b** | **槽位不缩容导致 `slots_` 单调增长**（长循环内存/停顿双爆） | 中/高 | `Scope` 析构走 `truncate(mark_)`（`resize` 缩容 + 保留 capacity）；用例 #11 用 1000 轮循环锁住「每轮 `count()==base+1`」 | 改回 `clearRange` 只置空会立刻复现，由 #11 捕获 |
| **R2c** | **帧上下文不复原**（闭包体返回后外层引用闭包帧 id ⇒ 编译失败） | 高（编译期） | `FrameIdGuard` RAII push/pop（§6.6）；闭包体必须用 guard，禁止裸调 `emitRootFrame` | 编译失败即暴露，不会静默 |
| **R2d** | **IIFE 守卫漏落点** ⇒ 出 IIFE 后槽仍指 IIFE 局部（UAF） | 中 | §6.10.1 的 37 处清单逐点核对 + §6.10.2 单点注入辅助（`emitIifeScopeGuard`） | ASAN + 差分样本 |
| **R3** | SATB 并发标记期间 `add` 新根不被标记 | 低（**既有边界**） | 与旧 `GcRootHandle` 等价，不由本方案修；如确认既有 SATB 对新根槽无屏障 ⇒ 单独登记缺陷 | 同上 |
| **R4** | `RootFrame` 构造/`add` OOM | 低 | 不声明 `noexcept` ⇒ `bad_alloc` 沿既有分配失败路径，不新增 abort | 既有 OOM 处理 |
| **R5** | 跨线程析构（注册线程 ≠ 析构线程） | 低 | 全局链 + `frameRootsM_`（与 bug-72 的 Global 根同解） | 单测 `RootFrame_CrossThread` + ASAN |
| **R6** | fiber 栈复用未析构帧 | 低/中 | 栈生命周期契约写在 plan §4.4.0.3 例外；feature-22 负责复用前显式析构 | feature-22 侧修 |
| **R7** | 死锁 | 已排除 | `frameRootsM_` 只与 `markStackM_` 单向嵌套（GC 路径）、与 `threadRootLists_m_`/`globalRoots_m_` 串行；临界区无安全点；扫描在 `waitForRootThreadsStopped()` 之后（`safepoint.cpp:546-548`） | —— |
| **R8** | `handles.h` 行数超预期 | 低 | 目标改为逐文件实测，不设硬红线（§8.5） | —— |

> 编号以本表为准；`plan` §4.9 的风险表如与本表有出入，**以本表（最新定稿）为准**。

### 9.2 回退设计

1. **运行时默认关**：`frameRoots=false` ⇒ 所有发射点走旧路径 ⇒ 产物与 S4 完成态**逐字一致**（md5 12/12 是这条的判据）。
2. **组级可关**：`--root-groups=G1` 只切一组；出问题把该组去掉即可，无需回退代码。
3. **S5 零耦合**：S5 只新增文件 + 3 处插入，删除即回到原状（`git revert` 单个 commit）。
4. **S9 前保留旧链**：S5–S8 期间旧三链与帧链**并存**；S9 才删旧链 ⇒ 任何阶段都能靠关开关回到旧路径。
5. **提交粒度**：S5 / S6 / S7 / S8 / S9 各自独立 commit，信息建议：
   - `feat(gc): S5 帧级根表 RootFrame（双阶段遍历 + Scope 守卫）`
   - `feat(codegen): S6 帧根双轨开关 + G1 形参切换`
   - `feat(codegen): S7 G2/G5 切换`
   - `feat(codegen): S8 G4 跨线程帧根`
   - `refactor(codegen): S9 删 G3 名字集合与旧根化路径`

### 9.3 实施期必须守住的三条

1. **`std::memcpy` 不可省**：步骤 1.5 的读与写都必须 `memcpy`（槽指向派生类型变量，`GcObject**` 直读是 strict-aliasing UB，与 `mark_sweep.cpp:89-91` / `compact.cpp:414/420` 的既定标准一致）。
2. **`#ifndef NDEBUG` / `<cassert>`**：调试计数与断言一律用这套口径（feature-15 S2 已定）。仓库里没有任何 `#define AURA_DEBUG`，`#if defined(AURA_DEBUG)` 恒假 ⇒ **禁止引用**。
3. **`--filter=` 是 suite 名精确匹配**：新测试 suite 必须是 `GcRootFrame`（`test/framework/test_main.cpp:44`）。

---

## 附录：本 change.md 的落地核对清单

| 检查项 | 期望 | 依据 |
| :-- | :-- | :-- |
| `root_frame.h` 含 `RootFrame` + `Scope`（构造记 mark、析构 **`truncate(mark_)`**） | 是 | §1 |
| `RootFrame::truncate` 存在且 `Scope` 析构调它（**不是 `clearRange`**） | 是 | §1（P0-1） |
| `RootFrame()` / `add()` 无 `noexcept`；析构/查询/clear/truncate 有 | 是 | §1 |
| `gc.h` 前向声明在 `class GcHeap;` 后 | 是 | §2.1 |
| `#include "root_frame.h"` 紧跟 `#include "handles.h"` | 是 | §2.4 |
| 步骤 1.5 读写均 `memcpy` | 是 | §4 / §5 |
| `genBlock` 生成守卫、**无块尾清理语句** | 是 | §6.7 |
| 帧声明走 `FrameIdGuard`（构造 push+emit、析构 pop 恢复），**不裸调 `emitRootFrame`** | 是 | §6.6（P0-2） |
| `nextBlockId_` / `nextFrameSeq_` **不复原**（全局唯一） | 是 | §6.6（P2-1） |
| 单测条数 = **11**，与 §8.1 期望数字、§7.5 自查表一致 | 是 | §7.1 / §8.1 / §7.5 |
| 「回收」类单测用 `GcString::make`，**不用 `intern_string`** | 是 | §7.1（P1-1） |
| IIFE 守卫落点清单（37 处 / 14 文件）+ 单点注入辅助 | 是 | §6.10（P1-3） |
| 默认关闭时产物逐字不变（md5 12/12） | 是 | §8.1 / §9.2 |



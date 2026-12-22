#pragma once
// ============================================================
// aura_rt/gc/gc.h ─ Aura 运行时垃圾回收器（主声明）
//
// 提供精确标记-清除 + 分代收集（mark-sweep + generational）GC。
// 通过 TypeDescriptor 中的指针字段偏移信息实现精确标记。
//
// 分代设计：
//   - 新生代（generation 0）：新分配的对象，频繁 minor GC
//   - 老年代（generation 1）：存活过 GC 的对象，仅 major GC 扫描
//   - 记忆集（remembered set）：记录老年代→新生代的引用
//   - 写屏障：维护记忆集，追踪跨代引用
//
// 使用方式：
//   User* u = gc_alloc<User>(&User::_desc);
//   u->name = make_string("Aura");
//   gc_safepoint();  // 在循环/协程恢复点插入
//
// 运行时单例 GcHeap 管理所有 GC 对象、根集合和 GC 周期。
//
// 注：本文件拆分自原 runtime/gc.h，实现分布在 gc/*.cpp 中。
//     句柄模板（GcRootHandle/GcWeakHandle 等）在 handles.h。
//
// 诊断开关（进程启动时读取一次）：
//   AURA_GC_LOG  = 1  → 往 stderr 输出 GC 事件日志（parseGcLogEnv）
//   AURA_GC_DIAG = 1  → safepoint 心跳退回「每次读 steady_clock」的精确模式
//                       （默认走方案 C：热路径零时钟，STW 超时 dump 时两阶段采样）。
//                       未设置 / 空 / "0" / "off" 即默认零时钟模式（parseDiagEnv）。
// ============================================================

#include "../types.h"
#include "los.h"    // LargeObjectSpace
#include "pages.h"  // Page / MediumPage / LargePage / PageClass / kPageSize 等
#include <atomic>
#include <chrono>   // bug-47 诊断：ThreadRootList 心跳时间戳
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <deque>
#include <functional>  // registerIdleWakeup（阶段 2.1）
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace aura_rt {

// 前向声明（GcRootHandle 的构造/析构需要 GcHeap）
class GcHeap;
// feature-15 S5：帧级根表（完整定义见 root_frame.h，由本文件末尾 include）
class RootFrame;

// 根持有模式（GcRootHandle 统一三模式）：
// - Ref：引用外部变量（栈变量包装，线程局部根）
// - ValueThreadLocal：值持有（接口适配器等临时对象，线程局部根）
// - ValueGlobal：值持有 + 全局根（闭包捕获/全局缓存）
// - Moved：已移动（根注册已转移给新句柄，析构跳过注销；不得再读值）
enum class GcRootMode : uint8_t { Ref, ValueThreadLocal, ValueGlobal, Moved };
// 值持有模式的根作用域（编译期静态决定，非运行时判断）
enum class GcRootScope { ThreadLocal, Global };

// ============================================================
// GcRootHandleBase — GC 根句柄基类（侵入式链表节点）
//
// 所有 GcRootHandle<T> 继承此类，通过 next_/prev_ 组成线程局部链表。
// ptr_ref_ 指向用户栈上 GC 指针变量的地址，
// GC 通过基类接口统一遍历所有根，无需模板实例化信息。
//
// 注：ptr_ref_ 存储 ptr_ 的"值"（即用户变量地址），非 ptr_ 字段地址。
//     这样 GC 单次解引用 *ptr_ref_ 即得用户变量值（对象指针）。
// ============================================================
class GcRootHandleBase {
public:
    GcRootHandleBase* next_;
    GcRootHandleBase* prev_;
    GcObject**        ptr_ref_;  // 指向用户栈上的 GC 指针变量地址

    GcRootHandleBase() : next_(nullptr), prev_(nullptr), ptr_ref_(nullptr) {}
};

// ============================================================
// GcRootHandle — 根引用包装（统一三模式）
//
// 模式 A（Ref）：引用外部变量。编译器生成的代码在声明 GC 指针
//   局部变量时使用（GcRootHandle<T*> h(ref)），GC 标记阶段通过
//   ptr_ref_ 发现从栈出发的活对象，compact 时更新用户变量。
// 模式 B/C（Value）：值持有。接口适配器（ThreadLocal）与闭包捕获/
//   全局缓存（Global）场景使用，对象指针自身注册为根，GC 期间自动更新。
//
// 内存布局 40B：基类 24B + union{ptr_,val_} 8B + mode_ 1B(+padding)。
// 构造/析构在 GcHeap 完整定义之后实现（见 handles.h）。
// ============================================================
template <typename T>
class GcRootHandle : public GcRootHandleBase {
public:
    // 模式 A：引用外部变量（线程局部）← 现有 CodeGen 栈变量，语义零变化
    GcRootHandle(T& ref);
    // 模式 B/C：值持有。scope 必须显式（无默认值），避免与 T& 重载歧义
    GcRootHandle(T val, GcRootScope scope);
    ~GcRootHandle();

    // 拷贝：按 other.mode_ 分支（Ref→引用同一变量；Value→深拷贝值+独立注册）
    GcRootHandle(const GcRootHandle& other);
    GcRootHandle& operator=(const GcRootHandle&) = delete;

    // 移动：接管 other 的根注册（O(1) 链表原位重连，无注册/注销开销）
    // 源标记 Moved 失效，析构跳过注销；移动赋值保持不可用（闭包仅在工厂内
    // placement-new 构造一次，无需赋值）
    GcRootHandle(GcRootHandle&& other) noexcept;

    // 更新被包装的引用目标（用于移动赋值后；仅 Ref 模式）
    // 同步更新 ptr_ref_，保持 GC 遍历一致性
    void rebind(T& ref) {
        ptr_ = &ref;
        ptr_ref_ = reinterpret_cast<GcObject**>(ptr_);
    }

    // 按模式读取：Ref → *ptr_（外部变量）；Value → val_（内部值）
    T& operator*()        { return mode_ == GcRootMode::Ref ? *ptr_ : val_; }
    T  operator*()  const { return mode_ == GcRootMode::Ref ? *ptr_ : val_; }
    T* operator->()       { return mode_ == GcRootMode::Ref ? ptr_ : &val_; }
    T* operator->() const { return mode_ == GcRootMode::Ref ? ptr_
                                                             : const_cast<T*>(&val_); }
    T& get()              { return mode_ == GcRootMode::Ref ? *ptr_ : val_; }
    T  get()        const { return mode_ == GcRootMode::Ref ? *ptr_ : val_; }

    void set(T v);

private:
    union { T* ptr_; T val_; };  // Ref 用 ptr_（&外部变量）；Value 用 val_（内部持值）——共享 8B 槽
    GcRootMode mode_;            // 1B：拷贝构造与析构据此分支（Ref/ValueTL/ValueGlobal）
    friend class GcHeap;
};

// ============================================================
// GcWeakHandle — 弱引用
//
// 持有 GC 对象引用但不阻止其被回收。访问前需检查 valid()。
// sweep 阶段自动清空指向已回收对象的弱引用。
// ============================================================
class GcWeakHandleBase {
public:
    explicit GcWeakHandleBase(GcObject* obj);
    ~GcWeakHandleBase();
    GcWeakHandleBase(const GcWeakHandleBase&) = delete;
    GcWeakHandleBase& operator=(const GcWeakHandleBase&) = delete;

    GcObject* get() const { return ptr_; }
    bool valid() const { return ptr_ != nullptr; }
    void clear() { ptr_ = nullptr; }

private:
    GcObject* ptr_;
    friend class GcHeap;
};

template <typename T>
class GcWeakHandle : public GcWeakHandleBase {
public:
    explicit GcWeakHandle(T* obj) : GcWeakHandleBase(static_cast<GcObject*>(obj)) {}
    T* get() const { return static_cast<T*>(GcWeakHandleBase::get()); }
};

// ============================================================
// Compacting GC 迁移条目（拷贝到新页时使用）
struct CompactEntry {
    GcObject* oldAddr;
    GcObject* newAddr;
    size_t size;
    const TypeDescriptor* desc;  // 备份的原始 desc（forwarded 后 desc 被覆盖）
    uint32_t allocSize;          // 备份的 allocSize
    uint8_t flags;               // 备份的 flags（含 marked/generation/age 等）
};

static_assert(sizeof(CompactEntry) <= 56);  // 紧凑存储

// ============================================================
// GcCompactSuspendGuard — RAII guard：构造时禁 compact，析构时恢复
// 用于 runtime 函数内部 alloc 期间保护已有指针不被 compact 移动
//
// ⚠️ 使用硬规矩（业主 2026-12-22，必须遵守）：本 guard 暂停全堆 compact（mark-sweep
//   照常但页无法合并/归还），会推迟压缩请求并放大碎片率/峰值堆。**使用前必须给出证明**：
//   ① 有害程度较轻（持有窗口短、期间分配量小、释放后能及时补做 compact 且碎片回落），
//   或者 ② 最坏/极坏情况不常见（guard 持有跨度不会包住长时间用户代码/大分配循环）；
//   否则禁止使用，应改用根化裸指针（GcRootHandle / RootFrame / FrameSlot 等）这类
//   不暂停全堆 compact 的方案。禁止把可嵌套 resume 用户协程/回调的长执行段包在 guard 内
//   而不给出上述证明。反例与量化证据见 scripts/fc4_guard_proof.md（Channel::try_flush
//   的 guard：对抗场景 guard 跨度 343ms、碎片 99%，且曾暴露 pending 丢失缺口）。
// ============================================================
class GcCompactSuspendGuard {
public:
    GcCompactSuspendGuard();
    ~GcCompactSuspendGuard();
    GcCompactSuspendGuard(const GcCompactSuspendGuard&) = delete;
    GcCompactSuspendGuard& operator=(const GcCompactSuspendGuard&) = delete;
};

// ============================================================
// 方案 C（AURA_GC_DIAG）：两阶段采样的快照单元
//
// 只含**标量值拷贝**，不含任何指针 —— 采样与判定之间线程可能退出，
// 若持有 ThreadRootList*/GcRootHandleBase* 会 UAF。
//   tid    : 拥有者线程标识（Windows GetCurrentThreadId；非 Windows hash<thread::id> 完整值）
//   seq    : 该 ThreadRootList 的唯一序号（单调递增）—— 用于识别 TID 复用
//   parked : 该线程当时是否停靠在 safepoint 等待分支
//   ticks  : safepoint() 入口的调用计数（方案 C 的"进度"）
// ============================================================
struct DiagSnap {
    uint64_t tid    = 0;
    uint64_t seq    = 0;
    bool     parked = false;
    uint64_t ticks  = 0;
};

// ============================================================
// GcHeap — GC 堆管理器（单例）
//
// 分代 GC 策略：
//   - gc_alloc 创建的对象均为新生代（gen 0）
//   - minor GC：仅扫描新生代 + 根集合 + 记忆集
//   - 存活过 minor GC 的对象晋升为老年代（gen 1）
//   - major GC：全量标记-清除（所有代）
//   - 写屏障：old→young 引用记录到记忆集
//
// GC 触发时机：
//   1. 新生代分配超过 youngThreshold → minor GC
//   2. 老年代分配超过 oldThreshold → major GC
//   3. gc_safepoint() 检测到待处理的 GC 请求
// ============================================================
class GcHeap {
public:
    static GcHeap& instance();
    ~GcHeap();

    // 分配一个 GC 对象（大小 + 类型描述符），失败抛出 OutOfMemoryError
    GcObject* alloc(size_t size, const TypeDescriptor* desc);

    // 尝试分配，GC 后仍失败则抛出 OutOfMemoryError
    GcObject* tryAlloc(size_t size, const TypeDescriptor* desc);

    // 全局慢路径分配（持 allocM_）：大对象/TLAB 未初始化/TLAB 满时调用
    GcObject* tryAllocSlow(size_t size, const TypeDescriptor* desc);

    // === 阶段 2 新增：中页/大页/LOS 分配入口 ===
    GcObject* tryAllocMedium(size_t size, const TypeDescriptor* desc);
    GcObject* tryAllocLarge(size_t size, const TypeDescriptor* desc);
    GcObject* tryAllocLOS(size_t size, const TypeDescriptor* desc);

    // 主动抛出预缓存的 OutOfMemoryError（供外部 tryAlloc 降级路径使用）
    [[noreturn]] void throwOutOfMemory();

    // 写屏障：记录 old→young 跨代引用
    void writeBarrier(GcObject* parent, void* fieldAddr, GcObject* newVal);

    // 安全点：若 GC 已请求则触发
    void safepoint();

    // 强制触发一次完整 GC（major GC）
    void forceGc();

    // 多线程：线程注册/注销（用于 GC stop-the-world）
    void registerThread(std::thread::id id);
    void unregisterThread(std::thread::id id);

    // GC 统计
    struct Stats {
        size_t allocatedBytes;
        size_t youngBytes;
        size_t oldBytes;
        size_t gcCount;
        size_t minorGcCount;
        size_t liveObjectCount;
        size_t pageCount;
        // 阶段 2 新增
        size_t mediumPages;      // 使用中中页数
        size_t largePages;       // 使用中大页数
        size_t freeMediumPages;  // 空闲中页数
        size_t losObjects;       // LOS 对象数
        size_t losBytes;          // LOS 字节数
        size_t mixedGcCount;     // Mixed GC 次数
        uint64_t lastGcMicros;   // 最近一次 GC 总耗时（µs，0=尚无 GC）
    };
    Stats getStats() const;

    // 根集合：线程局部侵入式链表
    // 每个线程持有一个 ThreadRootList，GcRootHandle 构造/析构无锁头插/摘除
    // GC 遍历在 STW 期间聚合所有线程链表，无需锁
    struct ThreadRootList {
        GcRootHandleBase* head;
        // bug-47 诊断（纯观测，不参与任何协议）：拥有者线程 OS TID + 最近一次
        // 到达 safepoint() 检查点的心跳时刻。超时 dump 时据此回答"差的那几个
        // 线程是谁、多久没到任何检查点"。diag_last_safepoint 为并发读写（mutator
        // 线程写在先、initiator 线程超时 dump 读在后）——8 字节对齐单写实践中
        // 原子，撕裂风险仅影响诊断数值，可接受（诊断专用，非协议状态）。
        //
        // 方案 C（AURA_GC_DIAG）：加宽到 uint64_t —— 它已从"打印字段"升级为
        // 两阶段采样的**匹配键**，非 Windows 路径用 hash<thread::id> 完整值。
        // ⚠️ dumpThreadStates 的 selfTid 必须同宽，否则非 Windows 下
        //    `rl->diag_tid != selfTid` 恒真 ⇒ initiator 自己被标 SUSPECT。
        uint64_t diag_tid = 0;
        // 方案 C：本 list 的唯一序号（进程内单调递增，1 起）。
        // 两阶段采样用它识别「同一 TID 已被新线程复用」——新 list 的 seq 必然不同，
        // 与 ticks 大小无关（只比 ticks 会漏掉"新线程跑得比旧线程多"的情形）。
        uint64_t diag_seq = 0;
        std::chrono::steady_clock::time_point diag_last_safepoint{};   // 仅精确心跳模式维护
        // bug-47 诊断第二轮：本线程当前是否停靠在 safepoint 等待（else/Finalize 分支）。
        // dump 时区分「心跳新鲜且已停靠（正常，已计数）」vs「心跳新鲜但未停靠
        // （反复早退/循环别处——未计数真凶之一）」。
        std::atomic<bool> diag_parked{false};
        // 方案 C 的进度计数：**单写者**（仅属主线程写）+ 多读者（dump 时读）。
        // 用 load+store 而非 fetch_add：单写者场景下 x86-64 生成 mov/add/mov，
        // 而 fetch_add 会生成 lock xadd（~20 cycles + 完整屏障）。
        std::atomic<uint64_t> diag_ticks{0};
        ThreadRootList() : head(nullptr) {}
    };

    // 方案 C 要求 64 位无锁原子（本机 x86-64 恒成立）。
    // 32 位平台会退化为 libatomic 加锁 ⇒ 编译期拦下，改用「节流时间戳」降级方案。
    static_assert(std::atomic<uint64_t>::is_always_lock_free,
                  "方案 C 要求 64 位原子；32 位平台请降级为节流时间戳（每 N 次刷新）");

    // 根集合管理（线程局部侵入式链表）
    // 构造/析构在 mutator 线程无锁操作自己的链表；GC 在 STW 期间遍历所有线程链表
    void registerRootThreadLocal(GcRootHandleBase* root);
    void unregisterRootThreadLocal(const GcRootHandleBase* root);
    // 原位替换：摘除 oldNode、newNode 插入同一位置（O(1)，移动构造用）
    void moveRootNode(GcRootHandleBase* newNode, GcRootHandleBase* oldNode);
    ThreadRootList* ensureThreadRootList();   // registerThread 时分配（懒分配）
    void            releaseThreadRootList();  // unregisterThread 时释放

    // feature-15 S5：帧级根表的登记/注销（只由 RootFrame 的 ctor/dtor 调用；
    // 生成代码不直接调用 ⇒ 属内部 API 公开化，不构成用户面契约）
    void registerFrameRoot(RootFrame* f);
    void unregisterFrameRoot(RootFrame* f);

    // 栈帧根注册：将内存范围 [begin, end) 中的 GC 指针注册为根
    // 用于协程帧等不便于逐个包装 GcRootHandle 的场景
    void registerStackRoots(void* begin, void* end);
    void unregisterStackRoots(void* begin, void* end);

    // ---- GC 事件日志（P3：AURA_GC_LOG 标签+级别细粒度，默认 Off）----
    enum class GcLogLevel : uint8_t { Off = 0, Error, Warning, Info, Debug, Trace };
    enum GcLogTag : uint8_t { kTagGc = 0, kTagPhase, kTagMemory, kTagTrigger, kTagCount };
    // 单次 GC 事件（三个执行体计时构造；环形缓冲保留最近 64 条）
    struct GcEvent {
        uint8_t  kind;           // 0=minor 1=mixed 2=major 3=sweepLarge 4=concurrent
        uint8_t  trigger;        // 0=young阈值 1=碎片率 2=old阈值 3=sweepLarge
        uint64_t startMicros;    // 相对进程启动（steady_clock）
        uint64_t rootsMicros;    // 阶段1：STW 根扫描（并发路径）
        uint64_t markMicros;     // 阶段2：并发标记 / STW 标记
        uint64_t finalizeMicros; // 阶段3：收尾总耗时（并发路径）
        uint64_t finalizeWaitMicros; // 收尾中 STW 停靠等待（线程到达 Finalize；仅并发路径有意义）
        uint64_t totalMicros;    // 总耗时
        size_t   liveBefore, liveAfter;    // 对象数
        size_t   bytesBefore, bytesAfter;  // 活跃字节数（young+old）
        size_t   freedBytes;               // 回收字节（bytesBefore-bytesAfter）
    };
    void logGcEvent(const GcEvent& ev);    // 按标签/级别过滤输出 stderr
    void setGcEventTrigger(uint8_t t) { lastTrigger_ = t; }  // 执行体记录触发原因
    void parseGcLogEnv();                  // 构造时解析 AURA_GC_LOG

    // ---- 空闲线程唤醒广播（阶段 2.1：GC 停靠前唤醒空闲 worker 尽快到 safepoint）----
    void registerIdleWakeup(std::function<void()> cb);   // 单向注册（ThreadPool→GcHeap，GcHeap 不依赖 ThreadPool 类型）
    void notifyIdleWakeups();                            // 停靠等待前调用（持 idleWakeupsM_ 遍历）

    // ---- P2：跨平台线程中断广播（Linux SIGURG / Windows APC + IOCP 伪完成包）----
    // 向所有已注册 mutator 线程投递中断，打断其阻塞 sleep 使其尽快回到
    // gc_safepoint() 检查点。停靠等待循环中周期性调用（waitForRootThreadsStopped /
    // 传统 STW initiator 等待）。不打断 CPU 执行中的代码（P3+ 编译器 poll 点范畴）
    void broadcastInterrupt();

    // 全局根注册：用于运行时缓存的 GC 对象（如 GcString::empty() 单例）
    void registerGlobalRoot(GcObject** rootPtr);
    void unregisterGlobalRoot(GcObject** rootPtr);

    // 弱引用注册：sweep 时清空指向已回收对象的句柄
    void registerWeak(GcWeakHandleBase* wh);
    void unregisterWeak(GcWeakHandleBase* wh);

    // 统计信息
    size_t allocatedBytes()    const { return allocatedBytes_; }
    size_t youngBytes()        const { return youngBytes_; }
    size_t oldBytes()          const { return oldBytes_; }
    size_t gcCount()           const { return gcCount_; }
    size_t minorGcCount()      const { return minorGcCount_; }

public:
    GcHeap();   // 定义在 gc.cpp（构造时解析 AURA_GC_LOG 环境变量）

    // 分配器内部结构
    // 注：kPageSize / Page 已搬迁至 pages.h
    static constexpr size_t  kYoungThreshold  = 2 * 1024 * 1024;  // 2 MB → minor GC（8x，降低 STW 频率）
    static constexpr size_t  kOldThreshold    = 8 * 1024 * 1024; // 8 MB → major GC（8x）
    static constexpr uint8_t kPromotionAge    = 2;           // 经历 2 次 minor GC 后晋升

    // Compacting GC 触发阈值
    enum class CompactScope { Young, All };
    static constexpr size_t kMinPagesForMinorCompact          = 50;   // Minor: 页数 > 50
    static constexpr size_t kMinorCompactFragmentationThreshold = 60; // Minor: 碎片率 > 60%
    static constexpr size_t kMajorCompactFragmentationThreshold = 30; // Major: 碎片率 > 30%

    // === 阶段 2 新增：GC 策略阈值（页级路由阈值见 pages.h）===

    // 中页 compact 触发阈值（碎片率）
    static constexpr size_t kMediumCompactFragmentationThreshold = 60;  // > 60% 触发
    // 大页 mark-sweep 触发阈值（分配失败率）
    static constexpr size_t kLargeSweepAllocFailThreshold = 30;  // > 30% 触发

    // freeMediumPages 高水位归还阈值
    static constexpr size_t kFreeMediumHighWatermarkRatio = 4;  // free > used/4 时归还

    static Page* allocPage();
    void* bumpAlloc(size_t size);
    void  freeAllPages();

    // === 阶段 2 新增：中页/大页分配 ===
    static MediumPage* allocMediumPage();
    static LargePage*  allocLargePage();
    static void        freeMediumPage(MediumPage* p);
    static void        freeLargePage(LargePage* p);
    void        freeAllMediumPages();
    void        freeAllLargePages();

    // 中页 bump 分配（持 allocM_）
    void* bumpAllocMedium(size_t size);
    // 大页 bump 分配（持 allocM_）
    void* bumpAllocLarge(size_t size);

    // ============================================================
    // TLAB — 线程局部分配缓冲
    //
    // 每个注册的线程持有一个 TLAB，bump 分配在自己的 curPage 上进行，
    // 避免多线程竞争全局 currentPage_。localYoung 记录本线程分配的对象，
    // safepoint 入口 flushTlab 合并到全局 youngObjects_。
    //
    // compact 安全：flushTlab 清空 curPage，避免 compact 释放旧页后悬垂。
    // ============================================================
    struct Tlab {
        Page*   curPage = nullptr;          // 当前分配页（nullptr 时走 refill）
        size_t  bumpOffset = 0;             // 当前页 bump 偏移
        std::vector<GcObject*> localYoung;  // 本线程分配的对象
        size_t  localYoungBytes = 0;       // 本线程分配的字节数
    };

    // TLAB 操作（实现见 gc/tlab.cpp）
    void  flushTlab();      // safepoint 入口调用：合并 localYoung 到全局，清空 curPage
    void  refillTlab();     // tryAllocSlow 中调用：申请新页给 TLAB（持 allocM_）
    Tlab* ensureTlab();     // registerThread 时调用：分配 TLAB 结构
    void  releaseTlab();    // unregisterThread 时调用：flush + 释放 TLAB 结构

    // bug-111：compact() 入口不变量自检（实现见 gc/compact.cpp）。
    // 返回 true ⇔ **存在**未 flush 的 TLAB（任一 Tlab 的 curPage != nullptr
    // 或 localYoung 非空）。必须遍历 tlabList_（含**其它线程**的 TLAB）——
    // 只查 tlab_ 会漏掉别的线程，那正是本缺陷的真实情形。
    // 注：非 const（tlabList_m_ 非 mutable，遵守「gc.h 只加声明、不改既有成员」的约束）。
    bool  hasDirtyTlabs();

    // 每线程独立 TLAB 指针（thread_local 保证线程隔离）
    // 注：用裸指针，由 registerThread/unregisterThread 显式管理生命周期
    //     避免 thread_local 析构顺序与 GcHeap 单例冲突
    static thread_local Tlab* tlab_;

    // --- GC 核心 ---
    void  minorGc();   // 仅扫描新生代
    void  majorGc();   // 全量标记-清除

    // 标记阶段
    void  markPhase(bool youngOnly);
    void  markObject(GcObject* obj);
    void  markFields(GcObject* obj);
    void  markInlineArrayFields(GcObject* obj);

    // ---- 并行标记（P1：显式标记栈 + GC 私有线程组）----
    // 根对象入共享栈（tryMark + push，不递归）
    void  markRootEnqueue(GcObject* obj);
    // 非递归字段扫描：子对象 tryMark 后入本地栈
    void  scanObjectFields(GcObject* obj, std::vector<GcObject*>& local);
    // 单线程消费共享栈（串行路径，等价原递归 markObject）
    void  drainMarkStack();
    // 并行 worker：共享栈批量取 + 本地栈攒批回填（终止检测）
    void  parallelMarkWorker();
    // 并行标记入口：对象量 >= 阈值启用线程组，否则单线程消费
    void  runMarkPhase();
    // ---- GC 内部并行辅助（sweep/compact 引用更新分片）----
    // 将 [0,total) 均分到 min(hardware_concurrency,4) 个线程执行 fn(begin,end)；
    // total < threshold 或线程数 < 2 时退化为串行（零线程开销）。
    // 注：fn 不得抛异常（worker 线程内无 catch，异常逃逸将 terminate）
    void  parallelFor(size_t total, size_t threshold,
                      const std::function<void(size_t begin, size_t end)>& fn);

    // ---- 并发标记（P2：SATB，mark 与 mutator 并发）----
    // 根扫描入栈（markPhase 前半：线程根/协程帧/全局根/记忆集-old 展开/oomError）
    void  scanRootsOnly(bool youngOnly);
    // P0-B：单个栈候选指针的保守扫描（小页/中页/大页/LOS 四路校验 + 入栈）
    void  scanStackCandidate(GcObject* obj);
    // bug-47 诊断：dump 所有注册线程/root list 状态（owner TID、心跳距今、根句柄数）
    // 到 stderr。仅在 STW 超时 abort 前调用——回答"差的线程是谁、卡了多久"。
    // 方案 C：diagFullHeartbeat_ 为真时输出精确心跳（旧格式），否则走两阶段采样。
    void dumpThreadStates(const char* where);

    // ---- 方案 C：两阶段采样 ----
    // 快照当前所有 root list 的**标量**状态（不遍历 head 链：属主线程无锁改链 ⇒ UAF）。
    std::vector<DiagSnap> collectDiagSnapshot();
    // 比对两次快照并按 classifyDiag 打标签（只打印，不改状态）。
    void printSampledDiff(const std::vector<DiagSnap>& a,
                          const std::vector<DiagSnap>& b,
                          uint64_t selfTid);
    // 解析 AURA_GC_DIAG（构造期调用一次，与 parseGcLogEnv 并列）。
    void parseDiagEnv();
    // 完整停靠：等所有"有根链表的线程"停止（threadRootLists_ 精确反映需停线程，
    // 含启动窗口期新注册——registered_threads_ 快照可能落后，循环确认 size 稳定）
    void  waitForRootThreadsStopped();
    // 统一构造 GcEvent 入环形缓冲 + 触发 logGcEvent（P3 事件日志）
    void  recordGcEvent(uint8_t kind, uint64_t t0, uint64_t tRoots, uint64_t tMark,
                        uint64_t tWait, uint64_t tEnd,
                        size_t liveBefore, size_t bytesBefore);
    // t0 入口、tRoots 根扫描完、tMark 标记完、tWait Finalize 停靠完成、tEnd 收尾完（µs）；
    // liveBefore/bytesBefore 必须为 GC 执行前的值（执行体在 GC 前取样传入）
    // 触发：根扫描（线程已停，STW）→ 释放线程 → 并行标记消费（Marking，mutator 并发）
    //        → 收尾（Finalize，短暂 STW）
    // FC4-1c（缺口 A）：forceMajorForPendingCompact=true 时强制本轮选 Major，
    //   覆盖被消费的 deferred compact 请求的全部压缩范围（小页/中页/大页）。
    //   仅在本次 safepoint 确实消费了 compactPending_ 且 guard==0 时传 true。
    void  startConcurrentGc(bool forceMajorForPendingCompact = false);
    // 阶段 3 收尾：补扫 born-marked + 消费 SATB + drain 标记栈 + sweep + compact
    void  finalizeMarking();
    // born-marked 封装（alloc 路径调用，替代直接 setMarked(false)）
    inline void finishAlloc(GcObject* obj) {
        if (markingInProgress_.load(std::memory_order_acquire)) {
            obj->setMarked(true);                       // born-marked：标记期间新分配直接标记
            std::lock_guard<std::mutex> lk(bornMutex_);
            bornObjects_.push_back(obj);                // 收尾补扫字段（可能引用旧对象）
        } else {
            obj->setMarked(false);
        }
    }

    // 清除阶段
    void  sweepPhaseYoung();  // 新生代清除 + 晋升
    void  sweepPhaseAll();    // 全量清除 + 页回收

    // 辅助
    void  promoteToOld(GcObject* obj);
    void  compactAndReclaim();

    // Compacting GC
    bool  shouldCompact(CompactScope scope);
    void  compact(CompactScope scope);
    void  computeForwardingAddresses(CompactScope scope);
    void  copyObjectsToNewLocations(CompactScope scope);
    void  rebuildPageList(CompactScope scope);
    void  updateAllReferences(CompactScope scope);
    void  updateObjectFields(GcObject* obj);
    void  updateInlineArrayElements(GcObject* obj);
    // 合并版：字段 + 内联数组单次遍历（desc 解析一次，缓存友好；
    // updateAllReferences 并行分片路径使用，中页/大页路径仍用上两个函数）
    void  updateObjectAllFields(GcObject* obj);
    void  relocateGlobalRootPtrs();      // compact 后重定位堆内 globalRoots rootPtr（方案 P）
    void  relocateRootsInForwardMap(const std::vector<std::tuple<GcObject*, GcObject*, size_t>>& forwardMap);  // 中页/大页版（线性扫）

    // === 阶段 2 新增：中页滑动窗口 compact ===
    bool  shouldCompactMedium();         // 中页碎片率 > 阈值
    void  compactMediumPages();          // 滑动窗口搬运存活对象
    void  updateMediumPageReferences(); // 更新中页搬运后的引用
    // 中页高水位归还（须在 updateMediumPageReferences 之后调用，见 compact.cpp 时序约束）
    void  reclaimExcessMediumPages();

    // === 阶段 2 新增：大页 mark-sweep ===
    bool  shouldSweepLargePages();      // 分配失败率 > 阈值
    void  sweepLargePages();             // 回收大页未标记对象空间（不释放页）

    // === 阶段 3 新增：Mixed GC ===
    void  mixedGc();                     // 中页 compact + 小页 minor

    // === 阶段 2 新增：地址反查 ===
    PageClass   pageClassOf(GcObject* obj) const;  // 返回对象所在页级
    MediumPage* findMediumPage(GcObject* obj) const;
    LargePage*  findLargePage(GcObject* obj) const;
    // 小页反查沿用 compact.cpp 内部 pageByData

    // 判断指针是否落在 GC 管理的任何页数据区内（小/中/大页）
    // 供迭代器桥接区分"内置迭代器（GcObject 布局）"与"record 适配器（非 GC 对象）"
    bool isGCAddress(const void* p) const;

    // compact 暂停计数控制（供 GcCompactSuspendGuard 使用）
    void incCompactSuspend() { ++compactSuspendedCount_; }
    void decCompactSuspend() { --compactSuspendedCount_; }

    // 预分配 OOM 错误（首次 tryAlloc 时懒初始化）
    void ensureOomError();

    // compact 暂停计数（>0 时 compact 延迟执行，mark-sweep 仍正常执行）
    // atomic：多线程下 GcCompactSuspendGuard 构造/析构并发 ++/--
    std::atomic<int> compactSuspendedCount_{0};
    // compact 延迟标志：suspend 期间若有 compact 请求，置 true；alloc 入口检查并补执行
    // atomic：多线程下 tryAlloc 读 / minorGc 写 有数据竞争，改为 atomic 消除
    std::atomic<bool> compactPending_{false};

    // 多线程并发分配保护：bumpAlloc 串行化
    // 单线程下无竞争，开销极低；多线程下避免页链表损坏
    std::mutex allocM_;

    Page*   headPage_    = nullptr;
    Page*   currentPage_ = nullptr;

    // === 阶段 2 新增：中页/大页链表 ===
    MediumPage* mediumPages_         = nullptr;  // 中页链表头
    MediumPage* currentMediumPage_   = nullptr;  // 中页当前 bump 页
    LargePage*  largePages_          = nullptr;  // 大页链表头
    LargePage*  currentLargePage_     = nullptr;  // 大页当前 bump 页

    // 空闲中页池（compact 目标池，按需申请 + 高水位归还）
    std::vector<MediumPage*> freeMediumPages_;

    // 大页 mark-sweep 统计（分配失败率）
    size_t largePageAllocFails_    = 0;
    size_t largePageAllocAttempts_ = 0;

    size_t  allocatedBytes_ = 0;
    size_t  youngBytes_     = 0;
    size_t  oldBytes_       = 0;
    size_t  gcCount_        = 0;
    size_t  minorGcCount_   = 0;
    size_t  mixedGcCount_   = 0;  // 阶段 3 新增：Mixed GC 次数
    std::atomic<bool> gcPending_{false};  // 有 GC 请求待处理（atomic：多线程读写）

    // 根集合：线程局部侵入式链表的数据成员（ThreadRootList 定义见上方 public 区）
    std::vector<ThreadRootList*> threadRootLists_;
    std::mutex                   threadRootLists_m_;

    // ---- feature-15 S5：帧级根表（RootFrame 全局侵入链）----
    // 与 globalRoots_ 同构（单链 + mutex）：注册/析构线程无关 ⇒ 跨线程 / 协程恢复 /
    // fiber 迁移均无需 migrate。遍历只发生在 STW 停靠窗口（scanRootsOnly 注释）。
    RootFrame*                frameRootsHead_ = nullptr;
    std::mutex                frameRootsM_;
    // 每线程的链表头指针（与 tlab_ 同生命周期管理，避免 thread_local 析构顺序问题）
    static thread_local ThreadRootList* tl_roots_;

    // 栈帧根：{begin, end} 对，GC 扫描其中所有对齐的指针
    // 多线程安全：register/unregister 用 stackRootsM_ 保护（mutator 并发）
    // GC 遍历在 STW 期间，无需锁
    std::vector<std::pair<void*, void*>> stackRoots_;
    std::mutex              stackRootsM_;

    // 协程帧实际大小映射：promise_type::operator new/delete 调用 noteCoroutineFrame
    // 用途：GC 保守扫描时用实际帧大小，避免固定 4096 字节范围越过帧边界
    //      （ASAN heap-buffer-overflow 根因）
    // 多线程安全：operator new/delete 在 mutator 线程调用，用 frameSizeM_ 保护；
    //             GC 在 STW 期间查询，无需锁
    std::unordered_map<void*, size_t> frameSizes_;
    std::mutex                        frameSizeM_;

    // 注册/注销协程帧大小（由 task<T>::promise_type::operator new/delete 调用）
    void noteCoroutineFrame(void* framePtr, size_t size) {
        std::lock_guard<std::mutex> lk(frameSizeM_);
        if (size == 0) frameSizes_.erase(framePtr);
        else           frameSizes_[framePtr] = size;
    }

    // 查询栈根对应的实际字节范围（找不到则返回 0，调用方回退到旧逻辑）
    size_t getFrameSize(void* framePtr) const {
        auto it = frameSizes_.find(framePtr);
        return it == frameSizes_.end() ? 0 : it->second;
    }

    // 分代对象追踪
    std::vector<GcObject*> youngObjects_;  // 新生代（gen 0）
    std::vector<GcObject*> oldObjects_;    // 老年代（gen 1）

    // 记忆集：记录 old→young 引用的 old 对象集合
    // 多线程安全：writeBarrier 中 insert 用 rememberedSetM_ 保护（mutator 并发）
    // GC 内访问（markPhase/sweep/clear/update）在 STW 期间，无需锁
    std::set<GcObject*> rememberedSet_;
    std::mutex          rememberedSetM_;

    // compacting 期间临时存储 desc（forwarded=true 时 desc 被重解释为转发地址）
    std::unordered_map<GcObject*, const TypeDescriptor*> savedDescs_;

    // 拷贝式压缩：CompactEntry 列表 + 新页链表（方案 R）
    std::vector<CompactEntry> compactEntries_;
    Page* newPages_ = nullptr;

    // 全局根：长期存活的 GC 对象（运行时缓存 / interned 字符串）
    std::vector<GcObject**> globalRoots_;
    std::mutex              globalRoots_m_;

    // 已注册的 TypeDescriptor 集合：所有合法的 desc 指针地址
    // alloc 时注册；保守栈扫描时用于验证 candidate->desc 是否为合法对象
    // 防止把 GcString 的 inline 数据（length/capacity 等）误读为 GcObject header
    std::unordered_set<const TypeDescriptor*> registeredDescs_;

    // 弱引用句柄：sweep 时清空指向已回收对象的句柄
    std::vector<GcWeakHandleBase*> weakHandles_;
    std::mutex                     weakHandles_m_;

    // OOM 错误缓存（GC 启动时预分配，无需额外内存即可抛出）
    // 多线程安全：oomInit_ 用 atomic 防止数据竞争
    // 注：不能用 call_once/mutex——make_string→alloc→tryAlloc→ensureOomError 会递归
    //     调用自身，call_once/mutex 不支持递归持锁，会自死锁
    //     oomInit_ 标志挡递归（同线程），fast path 检查 oomError_.kind 挡并发
    Error oomError_;
    std::atomic<bool> oomInit_{false};

    // --- 多线程 Stop-The-World ---
    std::mutex                  threads_m_;
    std::vector<std::thread::id> registered_threads_;
    std::atomic<bool>           gc_in_progress_{false};
    std::atomic<int>            stopped_threads_{0};
    std::atomic<uint64_t>       gc_epoch_{0};  // GC 代次：每次 GC 完成后递增
    std::condition_variable     all_stopped_cv_;
    std::mutex                  all_stopped_m_;

    // --- P2：跨平台线程中断（句柄存储；broadcastInterrupt 遍历投递）---
    // native 用 void*/unsigned long，避免本头文件引入 windows.h/pthread.h。
    // 注册/注销与 tl_roots_ 生命周期绑定（roots.cpp ensure/releaseThreadRootList），
    // 保证「可中断线程集合」==「需停靠线程集合」（waitForRootThreadsStopped 依据）
    struct ThreadHandle {
        std::thread::id id;
#ifdef _WIN32
        void*           native;   // HANDLE（OpenThread(THREAD_SET_CONTEXT)）
#else
        unsigned long   native;   // pthread_t（glibc: unsigned long）
#endif
    };
    std::mutex                  threadHandlesM_;
    std::vector<ThreadHandle>   threadHandles_;
    std::atomic<uint32_t>       interruptSentCount_{0};  // 诊断：累计广播次数（abort 时打印）

    // TLAB 全局列表（用于调试/统计，不参与 GC 扫描）
    std::mutex                  tlabList_m_;
    std::vector<Tlab*>          tlabList_;

    // --- Large Object Space ---
    // 大对象（> kPageSize/2 = 2KB）独立空间，不参与 compact
    // mark 通过正常引用链 + 保守栈扫描 LOS 检查
    // sweep 在 sweepPhaseYoung/sweepPhaseAll 中调用 los_.release()
    LargeObjectSpace            los_;

    // ==================== P1：并行标记 ====================
    // 共享标记栈（显式 DFS；P2 并发标记复用同一结构）
    std::deque<GcObject*>      markStack_;      // 共享栈（mutex 保护）
    std::mutex                 markStackM_;
    std::atomic<int>           markActive_{0};  // 活跃 worker 计数（终止检测）
    // 并行阈值与批量
    static constexpr size_t    kParallelMarkThreshold = 50000;  // 对象数超过才并行
    static constexpr size_t    kMarkBatchSize          = 32;    // 批量转移粒度
    // ---- GC 并行阈值（sweep/compact；对象数低于阈值走串行，避免线程开销）----
    static constexpr size_t    kParallelUpdateThreshold = 5000;   // 引用更新分片
    static constexpr size_t    kParallelSweepThreshold  = 5000;   // sweep 分区
    static constexpr size_t    kParallelCopyThreshold   = 1000;   // compact 搬运
    static constexpr size_t    kParallelRootScanThreshold = 8;    // 根扫描分片（threadRootLists_/stackRoots_ 条目数）
    std::vector<std::thread>   markThreads_;  // GC 私有线程组（每次 GC 周期创建/回收）
    static thread_local bool   in_gc_internal_;  // GC 内部线程标志（不参与 STW/alloc）

    // ==================== P2：SATB 并发标记 ====================
    // 并发阶段：Marking=标记进行中（mutator 自由运行）/ Finalize=收尾（短暂 STW）
    enum class GcPhase : uint8_t { Idle, Marking, Finalize };
    std::atomic<GcPhase>      phase_{GcPhase::Idle};
    std::atomic<bool>         markingInProgress_{false};  // alloc born-marked / 写屏障 SATB 开关
    // SATB 队列（mutator 写屏障 push / 收尾消费）
    std::mutex                satbMutex_;
    std::vector<GcObject*>    satbQueue_;
    // born-marked 对象（收尾补扫字段）
    std::mutex                bornMutex_;
    std::vector<GcObject*>    bornObjects_;
    // 并发 GC 开关（安全网：false 走 P1 纯 STW 并行标记）
    bool                      concurrentGcEnabled_ = true;
    // 并发 GC 启动时判定的级别（收尾执行对应 sweep）：0=Minor 1=Mixed 2=Major 3=SweepLarge
    int                       pendingGcKind_ = 0;
    // forceGc 强制标志（多线程：safepoint initiator exchange 消费 → forceGcPending_）
    std::atomic<bool>         forceGcRequested_{false};
    bool                      forceGcPending_ = false;  // initiator 专用（执行体/startConcurrentGc 读取）
    // ---- GC 事件日志状态 ----
    uint8_t               gcLogLevels_[kTagCount] = {};  // 每标签级别（默认 Off）
    uint8_t               lastTrigger_ = 0;              // 本次 GC 触发原因
    std::deque<GcEvent>   gcEvents_;                     // 环形缓冲
    std::mutex            gcEventsM_;
    std::atomic<uint64_t> lastGcMicros_{0};              // 最近一次 GC 耗时（gc_stats 用）
    uint64_t              gcStartBaseMicros_ = 0;        // 进程启动时刻（steady_clock，构造时记录）
    // ---- 空闲唤醒广播状态（阶段 2.1）----
    std::mutex                         idleWakeupsM_;
    std::vector<std::function<void()>> idleWakeups_;
    // ---- safepoint 诊断模式（方案 C，AURA_GC_DIAG）----
    // true  = 精确心跳（旧行为）：每次 safepoint 读 steady_clock；
    // false = 方案 C（默认）：热路径只自增 diag_ticks，dump 时两阶段采样。
    // 仅构造期由 parseDiagEnv() 写入，其后只读（无竞争）。
    bool                      diagFullHeartbeat_ = false;
    // ThreadRootList 序号发号器（1 起）。每次 ensureThreadRootList() 取一号。
    // 用原子是因为 list 在持 threadRootLists_m_ 之前就已通过 tl_roots_ 可见。
    std::atomic<uint64_t>     diagSeqCounter_{0};
    // 两阶段采样的窗口（ms）。Windows 定时器粒度 ~15.6ms ⇒ 实际 25~31ms；
    // 判据为「窗口内是否有进展（0 vs >0）」，不依赖窗口精度。
    static constexpr int      kDiagSampleMs = 25;
    // ---- 退出标志（阶段 3 常驻 GC 线程；阶段 1 的 waitForRootThreadsStopped 早退已使用）----
    std::atomic<bool>         shutdown_{false};
};

// ============================================================
// 方案 C：两阶段采样的判定（纯函数，供 dumpThreadStates 与单测共用）
//
// 判定顺序（**与 §5 单测逐条对应，改动任何一条都必须同步改测试**）：
//   1. 两次都不存在          → Ok（无意义）
//   2. 只在 a 存在           → Exited（线程在两阶段之间退出）
//   3. 只在 b 存在           → New（线程在两阶段之间新建）
//   4. seq 不同              → Restarted（TID 被复用：旧 list 已销毁、新 list 已建）
//   5. 任一次采样已停靠      → Ok（停靠中的线程不可能是 stuck/cycling）
//   6. tid == selfTid        → Ok（initiator 自己不打标签）
//   7. ticks 未变            → Stuck（窗口内零进展）
//   8. 否则                  → Cycling（有进展却未停靠）
// ============================================================
enum class DiagTag : uint8_t { Ok, Stuck, Cycling, Exited, Restarted, New };

inline const char* diagTagName(DiagTag t) {
    switch (t) {
        case DiagTag::Stuck:     return "SUSPECT(stuck)";
        case DiagTag::Cycling:   return "SUSPECT(cycling)";
        case DiagTag::Exited:    return "exited";
        case DiagTag::Restarted: return "restarted";
        case DiagTag::New:       return "new";
        case DiagTag::Ok:        return "";
    }
    return "";
}

inline DiagTag classifyDiag(const DiagSnap* a, const DiagSnap* b, uint64_t selfTid) {
    if (!a && !b)          return DiagTag::Ok;
    if (a && !b)           return DiagTag::Exited;
    if (!a && b)           return DiagTag::New;
    if (a->seq != b->seq)  return DiagTag::Restarted;
    if (a->parked || b->parked) return DiagTag::Ok;
    if (a->tid == selfTid) return DiagTag::Ok;
    if (a->ticks == b->ticks) return DiagTag::Stuck;
    return DiagTag::Cycling;
}

// ============================================================
// 模板化便捷接口
// ============================================================

// 为类型 T 分配 GC 对象（失败抛出 OutOfMemoryError）
template <typename T>
T* gc_alloc(const TypeDescriptor* desc, size_t size = 0) {
    static_assert(std::is_base_of_v<GcObject, T>,
                  "T must inherit from GcObject");
    return static_cast<T*>(GcHeap::instance().alloc(!size ? sizeof(T) : size, desc));
}

// 尝试为类型 T 分配 GC 对象（失败抛出 OutOfMemoryError）
template <typename T>
T* gc_tryAlloc(const TypeDescriptor* desc, size_t size = 0) {
    static_assert(std::is_base_of_v<GcObject, T>,
                  "T must inherit from GcObject");
    return static_cast<T*>(GcHeap::instance().tryAlloc(!size ? sizeof(T) : size, desc));
}

// 写屏障
inline void gc_write_barrier(GcObject* parent, void* fieldAddr, GcObject* newVal) {
    GcHeap::instance().writeBarrier(parent, fieldAddr, newVal);
}

// 泛型模板上下文写屏障：字段类型依赖模板参数（如 Pair<A,B>::Pair_ctor 中的 self->first = a），
// 编译期无法静态判断 A 是否为 GC 指针。实例化后仅在可转换为 GcObject* 时记录写屏障，
// 标量类型（如 int）跳过 —— static_cast<GcObject*>(int) 非法。
template <typename T>
inline void gc_write_barrier_generic(GcObject* parent, void* fieldAddr, const T& value) {
    if constexpr (std::is_convertible_v<T, GcObject*>) {
        gc_write_barrier(parent, fieldAddr, static_cast<GcObject*>(value));
    }
}

// 安全点
inline void gc_safepoint() {
    GcHeap::instance().safepoint();
}

// 显式触发 GC
inline void force_gc() {
    GcHeap::instance().forceGc();
}

// 栈帧根注册
inline void gc_register_stack_roots(void* begin, void* end) {
    GcHeap::instance().registerStackRoots(begin, end);
}
inline void gc_unregister_stack_roots(void* begin, void* end) {
    GcHeap::instance().unregisterStackRoots(begin, end);
}

// GC 统计（格式化字符串）
GcString* gc_stats_string();

// STW 安全 forceGc（供 Aura gc_force() 调用）
inline void gc_force_major() { GcHeap::instance().forceGc(); }

} // namespace aura_rt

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
// ============================================================
// feature-15 S7-B5（方案 E）：帧槽薄句柄（GcRootHandle 的读侧 drop-in 替代）
// 必须在 root_frame.h 之后 include（构造里调 RootFrame::add / 析构调 clear）
// ============================================================
#include "frame_slot.h"

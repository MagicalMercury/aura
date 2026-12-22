#pragma once
// ============================================================
// aura_rt/task.h ─ 轻量级协程任务类型 + 简单调度器
//
// plan §4.8: 同步/异步决策 — 编译器判断函数是否为协程
// plan §4.9: 结构化并发 — sync/spawn → when_all
// plan §5:   主入口 — run_event_loop 驱动调度器
//
// task<T> ─ 协程返回类型（promise_type 实现 co_await/co_return）
// when_all ─ 等待一组 task<void> 全部完成
// run_event_loop ─ 驱动主协程直至完成
//
// 依赖：types.h (GcString, Error 等)
//       gc.h — feature-18 G-1：promise 的 error_ 字段需要 GcRootHandle 根包（含 handles.h）
// ============================================================

#include <coroutine>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <optional>            // feature-18 G-1：optional<GcRootHandle<…>> 懒激活根包
#include <type_traits>         // FC4-1a：协程形参根登记的编译期形态判定
#include <utility>
#include <vector>

#include "builtin/error.h"     // feature-18 §3.4：Error 值化 + kThrowSiteNoStack（intern_string/make_string）
#include "gc.h"                // feature-18 G-1：GcRootHandle（Ref 模式根包；gc.h 末尾含 handles.h）
#include "gc/ptr_layout.h"     // FC4-3 Part B：值类型内含 GC 指针（GcPtrLayout<T>::count>0）形参根
#include "coro_snapshot.h"     // feature-18 P4b-1 B0/B4：创建点快照 + ~task_promise_base 清理钩子

namespace aura_rt {

// 前向声明：由 gc.cpp 提供，task<T>::promise_type::operator new/delete 调用
// 用途：记录协程帧实际大小，供 GC 保守扫描时使用实际帧大小
//      避免固定 4096 字节范围越过帧边界（ASAN heap-buffer-overflow）
// 不在 task.h 中 include gc.h，避免循环依赖
void noteCoroutineFrameImpl(void* framePtr, std::size_t size);

// ============================================================
// task<T> ─ C++20 协程包装
// ============================================================

template <typename T = void>
struct task;

namespace detail {

// ============================================================
// 长同步链栈深度保护
// final 恢复走 continuation.resume() 非尾调用逐层压栈，
// 串行链返回阶段栈深 = 链长。达到 kMaxChainDepth 时转
// EventLoop 调度：当前 resume 返回后整链 C++ 栈逐层解开，
// EventLoop 顶层重驱动新链（栈深 O(1)）。
// ============================================================
void scheduleOnEventLoop(std::coroutine_handle<> h);  // 由 task.cpp 实现
inline constexpr int kMaxChainDepth = 512;
inline thread_local int g_chainDepth = 0;   // 只增不降，超限归零

// ============================================================
// FC4-1a（N-01 根因 B，2026-12-21）：协程帧形参根的 promise 构造期登记
//
// 背景：生成代码把 GC 指针形参的根登记 `_rf_N.add((GcObject**)&ch)` 放在协程体
//   首行（首次 resume 才执行，src/CodeGen/StmtSpawn.cpp:176-179）；`sync { spawn }`
//   任务在事件循环队列中延迟首次 resume，期间另一任务的 gc_force() compact 搬走
//   对象 ⇒ 帧内形参副本仍是旧地址（x_g2/p8 0xC0000005）。
//   C++ 协程 promise 的模板构造函数在 initial_suspend 之前以 lvalue 引用收到
//   **帧内形参副本**（Lead 探针 scripts/_tmp/fc4_1a_lead/promise_ctor_probe.cpp 实测
//   g++：promise ctor 的 &arg 与 body 内 &arg 逐位相同）⇒ 在这里登记即可消除窗口。
//
// 登记形态对齐 CodeGen 的 spawnParamRoots（src/CodeGen/StmtSpawn.cpp:85-107）：
//   ① GC 指针形参（record* / GcString* / Channel<T>* / ...）：&arg
//   ② 接口视图形参（struct { ...; GcObject* self; }）：&arg.self
//   ③ Any 形参（struct Any { ... union { ... GcObject* p; } v; }）：&arg.v.p
//   其余（int / float / bool / Io / Io& / GcRootHandle / ...）跳过。
// 仅当至少一个形参可根化时才 emplace RootFrame（无 GC 形参的协程零 RootFrame 开销）。
// ============================================================

// 是否 GC 指针形参（先判 is_pointer 再判基类，避免对非类类型实例化 is_base_of）。
template <typename U>
inline constexpr bool isCoroutineParamGcPtr() {
    if constexpr (std::is_pointer_v<U>) {
        return std::is_base_of_v<GcObject, std::remove_pointer_t<U>>;
    } else {
        return false;
    }
}

// 接口视图形参：有可访问成员 `self` 且可转 GcObject*（与 types.h is_iface_view 同判据）。
template <typename U, typename = void>
struct isCoroutineParamIfaceView : std::false_type {};
template <typename U>
struct isCoroutineParamIfaceView<U, std::void_t<
    decltype(std::declval<U&>().self),
    std::enable_if_t<std::is_convertible_v<decltype(std::declval<U&>().self), GcObject*>>
>> : std::true_type {};

// Any 形参：有可访问成员 `v.p` 且可转 GcObject*（对齐 spawnParamRoots 的 Any 形态）。
template <typename U, typename = void>
struct isCoroutineParamAny : std::false_type {};
template <typename U>
struct isCoroutineParamAny<U, std::void_t<
    decltype(std::declval<U&>().v.p),
    std::enable_if_t<std::is_convertible_v<decltype(std::declval<U&>().v.p), GcObject*>>
>> : std::true_type {};

// FC4-3 Part B：值类型内含 GC 指针（GcPtrLayout<U>::count>0，且不是前面三形态：
//   指针 / 接口视图 / Any）—— 按 offsets() 的多偏移逐个登记（Error/未来值类型等）。
//   前序三形态（GC 指针/视图/Any）不进入本分支，避免重复登记或误扫 Any 的 union。
template <typename U>
inline constexpr bool isCoroutineParamGcValue() {
    if constexpr (std::is_pointer_v<U>) return false;
    else if constexpr (isCoroutineParamIfaceView<U>::value) return false;
    else if constexpr (isCoroutineParamAny<U>::value) return false;
    else return (GcPtrLayout<U>::count > 0);
}

// A 是否「可根化」的协程形参类型（按 remove_cvref 后的形态判定）。
template <typename A>
inline constexpr bool coroutineParamRootable() {
    using U = std::remove_cvref_t<A>;
    return isCoroutineParamGcPtr<U>() || isCoroutineParamIfaceView<U>::value ||
           isCoroutineParamAny<U>::value || isCoroutineParamGcValue<U>();
}

// 登记单个形参的 GC 槽地址（与 spawnParamRoots 同序：GC 指针 → 视图 → Any → 值类型多偏移）。
//   · GC 指针：形参副本自身即槽（const 形参用 const_cast 取可写地址——compact 需回写）；
//   · 视图：`&arg.self`；· Any：`&arg.v.p`（非可根化分支被 if constexpr 丢弃，不实例化）；
//   · 值类型多偏移：`&arg` 起每个 GcPtrLayout<U>::offsets()[i] 槽（compact 原地更新各字段）。
template <typename A>
inline void rootCoroutineParam(RootFrame& rf, A& arg) {
    using U = std::remove_cvref_t<A>;
    if constexpr (isCoroutineParamGcPtr<U>()) {
        U* slot = const_cast<U*>(std::addressof(arg));
        rf.add(reinterpret_cast<GcObject**>(slot));
    } else if constexpr (isCoroutineParamIfaceView<U>::value) {
        U& u = const_cast<U&>(arg);
        rf.add(reinterpret_cast<GcObject**>(std::addressof(u.self)));
    } else if constexpr (isCoroutineParamAny<U>::value) {
        U& u = const_cast<U&>(arg);
        rf.add(reinterpret_cast<GcObject**>(std::addressof(u.v.p)));
    } else if constexpr (isCoroutineParamGcValue<U>()) {
        U& u = const_cast<U&>(arg);
        char* base = reinterpret_cast<char*>(std::addressof(u));
        for (size_t i = 0; i < GcPtrLayout<U>::count; ++i)
            rf.add(reinterpret_cast<GcObject**>(base + GcPtrLayout<U>::offsets()[i]));
    }
}

// 登记全部可根化形参；仅当至少一个可根化时才 emplace（else 分支零动作/零分配）。
template <typename... Args>
inline void registerCoroutineParamRoots(std::optional<RootFrame>& roots, Args&... args) {
    if constexpr ((coroutineParamRootable<Args>() || ...)) {
        roots.emplace();
        (rootCoroutineParam(*roots, args), ...);
    } else {
        (void)sizeof...(args);
    }
}

// promise_type 基类（共享逻辑）
struct task_promise_base {
    // feature-18：异常以 **Error 值** 承载（红线：绝不保留 std::exception_ptr 路径）
    aura_rt::Error error_{};
    bool           has_error_ = false;

    // ── G-1（GLM 审查 2026-09-28）：error_ 的 GC 指针根包（懒激活 · **Ref 模式**）──
    //  为什么必须根化：协程帧在 C++ 堆、**不在 GC 扫描面**（registerStackRoots 全仓唯一调用
    //    者 = task.cpp:61，仅 main 帧）；而「错误协程」可能经 `g_chainDepth >= 512`
    //    → `scheduleOnEventLoop(continuation)`（task.h:59-71）延迟恢复 ⇒ continuation 进 ready_ 队列，
    //    而 processReady（task.cpp:114-124）是 **swap 整队** ⇒ 本批换出后新入队的要等下一轮；
    //    期间其他就绪协程恢复并分配 → 可能 GC/compact ⇒ 搬走 error_.kind/message/file/stack 指向的对象。
    //  为什么必须 **Ref** 而非 Value：Value 模式 compact 只更新句柄内部副本，`error_.kind` 本体不动
    //    ⇒ await_resume 抛出的仍是**旧地址**；Ref 模式把 `ptr_ref_` 绑到 promise 字段地址
    //    ⇒ compact **原位改写 `error_.kind` 等字段** ✓
    //  懒激活：无错误的协程零成本（optional 未 engaged ⇒ 未注册任何根）。
    std::optional<aura_rt::GcRootHandle<GcString*>>        kindH_;
    std::optional<aura_rt::GcRootHandle<GcString*>>        msgH_;
    std::optional<aura_rt::GcRootHandle<GcObject*>>        extraH_;
    std::optional<aura_rt::GcRootHandle<GcString*>>        fileH_;
    std::optional<aura_rt::GcRootHandle<Array<uint64_t>*>> stackH_;
    // ── FC4-1a（N-01 根因 B）：协程帧形参根 ──
    //   在 promise 构造函数（initial_suspend 之前）登记帧内形参副本的 GC 槽地址，
    //   消除「首次 resume 前另一个任务 gc_force() compact 搬走对象」的窗口。
    //   仅当存在可根化形参时 engage（无 GC 形参的协程零 RootFrame 开销）；
    //   RootFrame 走全局侵入链 + mutex（root_frame.h:9-13），跨线程/挂起无需迁移。
    //   生命周期 = promise（整个协程帧存活期），析构自动摘链。
    std::optional<RootFrame> paramRoots_;
    //  ⚠️ 声明顺序：这 5 个必须在 `error_` **之后** —— 逆序析构 ⇒ 先注销句柄、再销毁 error_。
    //  ⚠️ 跨线程前提：Ref 注册到**当前线程**根链，本设计假定「unhandled_exception 执行线程
    //     == promise 销毁线程」（协作式事件循环下成立：帧由 task 持有，resume 与析构同线程；
    //     ThreadPool worker 上 spawn 的任务亦然）。若将来出现跨线程传递 task 的形态 ⇒
    //     改为 Value+Global 并在 `await_resume` 前用 `take()` 同步回写（见 §6.3 回退）。
    //  ⚠️ bug-79 检查：槽位 = promise 成员，unhandled_exception 只写一次、帧销毁前不复用 ⇒ 满足。

    std::coroutine_handle<> continuation_; // 等待者链

    // ============================================================
    // 🔴 feature-18 P4b-1（B4，change.md §3.3.2 / §9-N5）：side table 清理钩子
    //   · 键 = `coroutine_handle::address()`（与 B0 创建点快照写入的键**同源**）
    //   · ⚠️ **析构函数体在成员析构「之前」执行**（C++ `[class.dtor]`）—— 本轮已订正
    //     （上一轮曾写反）。函数体只碰 side table，与 5 个 `optional<GcRootHandle>`
    //     的注销**无数据交互** ⇒ 顺序安全，且「先清 entry」更利于 fail-fast。
    //   · ⚠️ **detach 路径不覆盖**（`run_to_completion` 的 `(void)new task<T>(...)` 故意泄漏帧）：
    //     该 promise **永不析构** ⇒ entry 永不 erase ⇒ 与既有泄漏**同生命周期**，一致性无害
    //     （change.md §3.3.2 R3-🟢-6-1 / §9-V16）。
    //   · 基类内**可以**用 `coroutine_handle<task_promise_base>::from_promise(*this)` 取帧地址：
    //     实测（本机 UCRT64 g++ 13 / libstdc++）与派生 `coroutine_handle<promise_type>` 的
    //     `address()` **逐位相同**（探针 scripts/_f18_p4b1_tmp/probe_fromp.cpp，三值一致）。
    //     理由：promise 子对象在帧内的偏移为 0（`&promise` 与帧地址差一个已知常量，
    //     由 `__builtin_coro_promise` 反算）⇒ 静态类型换成基类不改变结果。
    ~task_promise_base() noexcept {
        eraseSnapshotFor(
            std::coroutine_handle<task_promise_base>::from_promise(*this).address());
    }

    static auto initial_suspend() noexcept { return std::suspend_always{}; }

    struct final_awaiter : std::suspend_always {
        std::coroutine_handle<> continuation;
        explicit final_awaiter(std::coroutine_handle<> h) : continuation(h) {}
        // ⚠️ feature-18 C-2（探针 5b）：本函数**不得**抛（noexcept ⇒ 抛即 terminate）
        //    P4 若要在此插入 restoreStack(...)，其实现必须 nothrow
        void await_suspend(std::coroutine_handle<>) const noexcept {
            if (!continuation) return;
            if (++g_chainDepth >= kMaxChainDepth) {
                // 🔴 P4b-2 红线：**超限分支不得触碰**——`g_chainDepth` 是既有防爆栈机制；
                //   本分支经 `scheduleOnEventLoop` → `processReady`（真调度边界）**天然收敛覆盖**。
                g_chainDepth = 0;
                scheduleOnEventLoop(continuation);
            } else {
                // 🔴 feature-18 P4b-2（B5 / §3.3.3 恢复面）：final 短链 —— **真恢复点**。
                //   用**普通** `resumeWithRestore`（不是 Scoped）：此处**幂等** ——
                //   此刻 TLS == 挂起方挂起时的栈（覆盖 = 同数据），见 §3.3.1b 分派表第 2 行。
                resumeWithRestore(continuation);
            }
        }
    };

    void unhandled_exception() noexcept {
        try {
            throw;
        } catch (const aura_rt::Error& e) {
            error_ = e;                      // 值化（浅拷贝：file/stack 指针共享）
            has_error_ = true;
        } catch (...) {
            // ── G-8（GLM 复核 2026-09-28）：**不得**用 make_runtime_error（它会采栈 ⇒ 双分配窗口）──
            //  窗口：make_string("unknown…") 产出的 message（分配①）→ 临时 Error 的成员已就位但
            //        对象本体还不是任何 GC 根 → captureLogicalStack 的 Array 分配（分配②）触发 GC
            //        → compact 搬走 message → 本对象留旧地址 → 赋给 error_ 后被 G-1 句柄「根化的是悬垂值」。
            //  P1 阶段栈恒空 ⇒ 分配② 不发生 ⇒ 碰巧安全；**P4 帧注入后必开窗**。
            //  修法用 kThrowSiteNoStack：①「unknown C++ exception」本属 C++ 异常、逻辑栈意义有限；
            //  ②消灭窗口（只剩分配①，其时源为字面量 ⇒ 无 GC 指针 ⇒ 安全）。
            error_ = aura_rt::Error{aura_rt::intern_string("RuntimeError"),
                                    aura_rt::make_string("unknown C++ exception"),
                                    nullptr, nullptr, 0, aura_rt::kThrowSiteNoStack};
            has_error_ = true;
        }
        // ── G-1：立即根化 5 个指针字段（全部零分配：Ref 模式只是根链表 push，noexcept 安全）──
        //    ⚠️ 必须在 error_ 赋值之后（句柄绑定字段地址）；此后再不重绑 ⇒ 满足 bug-79 的一次性约束
        kindH_.emplace(error_.kind);
        msgH_.emplace(error_.message);
        extraH_.emplace(error_.extra);
        fileH_.emplace(error_.file);
        stackH_.emplace(error_.stack);
    }
};

} // namespace detail

// --- task<void> 特化 ---
template <>
struct task<void> {
    struct promise_type : detail::task_promise_base {
        // FC4-1a（N-01 根因 B）：协程形参根的 promise 构造期登记（initial_suspend 之前）。
        //   0 参协程走默认构造；非 GC 形参协程不 emplace RootFrame（零注册开销）。
        promise_type() = default;
        template <typename... Args>
            requires (sizeof...(Args) > 0)
        explicit promise_type(Args&... args) {
            detail::registerCoroutineParamRoots(this->paramRoots_, args...);
        }
        // 自定义 operator new：记录协程帧大小，供 GC 保守扫描使用
        // 避免 GC 读取固定 4096 字节范围越过实际帧边界（ASAN heap-buffer-overflow）
        static void* operator new(std::size_t n) {
            void* p = ::operator new(n);
            noteCoroutineFrameImpl(p, n);
            return p;
        }
        static void operator delete(void* p, std::size_t /*n*/) {
            // 注：n 由 operator new 已记录，此处仅注销帧指针
            noteCoroutineFrameImpl(p, 0);
            ::operator delete(p);
        }

        task<void> get_return_object() {
            auto h = std::coroutine_handle<promise_type>::from_promise(*this);
            // 🔵 feature-18 P4b-1（B0，change.md §8.2 B0a + §3.3.4 / 🟡-1）：**创建点快照**。
            //   · 创建点在 **caller 线程** ⇒ 此刻 TLS 链 = **caller 的整链**
            //     （含 baseDepth 之下的外层 caller 帧）⇒ 跨线程 spawn 的 `I3` 全靠它。
            //   · `baseDepth = 当前 depth`（B0a 原文；新链此刻尚无自有帧）。
            //   · 快照点**早于** `initial_suspend` ⇒ 新协程自己的帧还没 push（无污染）。
            //   · nothrow（R4/C-2）：实现是纯 memcpy + 表写入（失败即放弃，绝不抛）。
            aura_rt::snapshotStackAtCreation(h.address());
            return task<void>{h};
        }
        [[nodiscard]] auto final_suspend() const noexcept {
            return detail::task_promise_base::final_awaiter{continuation_};
        }

        static void return_void() noexcept {}
    };

    using handle_type = std::coroutine_handle<promise_type>;

    task() noexcept : handle_(nullptr) {}
    explicit task(handle_type h) noexcept : handle_(h) {}
    task(task&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }
    task& operator=(task&& other) noexcept {
        if (this != &other) { if (handle_) handle_.destroy(); handle_ = other.handle_; other.handle_ = nullptr; }
        return *this;
    }
    ~task() { if (handle_) handle_.destroy(); }

    [[nodiscard]] handle_type handle() const { return handle_; }
    explicit operator bool() const { return handle_ != nullptr; }

    // co_await 支持
    auto operator co_await() const noexcept {
        struct awaiter {
            handle_type handle;
            [[nodiscard]] bool await_ready() const noexcept { return !handle || handle.done(); }
            // ⚠️ feature-18 C-2：本函数为 noexcept ⇒ **不得抛出**（抛 ⇒ std::terminate，探针 5b 实测）。
            //    若将来需要在此抛错，必须先去掉 noexcept 并满足 C-1（已排程后不得抛）。
            [[nodiscard]] auto await_suspend(std::coroutine_handle<> continuation) const noexcept {
                handle.promise().continuation_ = continuation;
                // 🔴 feature-18 P4b-2（B4 / change.md §3.3.1c）：**挂起 = 移出（快照）**。
                //   · 本协程在此放弃线程 ⇒ TLS 链随后随时可能被别的协程**整体覆盖**
                //     （§3.3.1 子问 1）⇒ 必须把「含外层 caller 的整链」存档。
                //   · 键 = **挂起方**句柄地址（与恢复面 `resumeWithRestore(continuation)` 同键 ——
                //     对称转移后由被等待协程的 final_awaiter 用同一 continuation 恢复）。
                //   · 顺序（§3.3.1c）：`continuation_ = continuation;` → 快照 → `return handle;`。
                //   · C-2 / R4：`snapshotStack` 是 noexcept（纯 memcpy + 表写入，失败即放弃）。
                aura_rt::snapshotStack(continuation.address());
                return handle;   // 对称转移：编译器**直接恢复被等待协程**（隐式 resume）
                                 // ⇒ 该路径**无需 restore 且恰好无害**（TLS 链天然连续）——
                                 // B6 豁免清单第 1 条，理由见 change.md §3.3.1c。
            }
            void await_resume() const {
                if (auto& p = handle.promise(); p.has_error_) throw p.error_;       // 意见 2：抛 Error 值
            }
        };
        return awaiter{handle_};
    }

private:
    handle_type handle_;
};

// --- task<T> 泛型特化 ---
template <typename T>
struct task {
    struct promise_type : detail::task_promise_base {
        T value_;
        // FC4-1a（N-01 根因 B）：同 task<void>::promise_type；value_ 保持与隐式默认构造
        //   一致的默认初始化语义（不额外赋值/清零）。
        promise_type() = default;
        template <typename... Args>
            requires (sizeof...(Args) > 0)
        explicit promise_type(Args&... args) {
            detail::registerCoroutineParamRoots(this->paramRoots_, args...);
        }

        // 自定义 operator new：记录协程帧大小（同 task<void>）
        static void* operator new(const std::size_t n) {
            void* p = ::operator new(n);
            noteCoroutineFrameImpl(p, n);
            return p;
        }
        static void operator delete(void* p, std::size_t /*n*/) {
            noteCoroutineFrameImpl(p, 0);
            ::operator delete(p);
        }

        task<T> get_return_object() {
            auto h = std::coroutine_handle<promise_type>::from_promise(*this);
            // 🔵 feature-18 P4b-1（B0，change.md §8.2 B0a + §3.3.4 / 🟡-1）：**创建点快照**。
            //   与 `task<void>`（上方同名函数）**完全同源**：caller 线程的整链 + baseDepth = 当前 depth。
            aura_rt::snapshotStackAtCreation(h.address());
            return task<T>{h};
        }
        auto final_suspend() const noexcept {
            return detail::task_promise_base::final_awaiter{continuation_};
        }
        void return_value(T val) noexcept { value_ = std::move(val); }
    };

    using handle_type = std::coroutine_handle<promise_type>;

    task() noexcept : handle_(nullptr) {}
    explicit task(handle_type h) noexcept : handle_(h) {}
    task(task&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }
    task& operator=(task&& other) noexcept {
        if (this != &other) { if (handle_) handle_.destroy(); handle_ = other.handle_; other.handle_ = nullptr; }
        return *this;
    }
    ~task() { if (handle_) handle_.destroy(); }

    handle_type handle() const { return handle_; }
    explicit operator bool() const { return handle_ != nullptr; }

    auto operator co_await() noexcept {
        struct awaiter {
            handle_type handle;
            bool await_ready() noexcept { return !handle || handle.done(); }
            // ⚠️ feature-18 C-2：本函数为 noexcept ⇒ **不得抛出**（抛 ⇒ std::terminate，探针 5b 实测）。
            //    若将来需要在此抛错，必须先去掉 noexcept 并满足 C-1（已排程后不得抛）。
            auto await_suspend(std::coroutine_handle<> continuation) noexcept {
                handle.promise().continuation_ = continuation;
                // 🔴 feature-18 P4b-2（B4 / change.md §3.3.1c）：**挂起 = 移出（快照）**。
                //   与 `task<void>`（上方同名函数）**完全同源**：键 = 挂起方句柄地址，
                //   值 = 含外层 caller 的整链；顺序 = continuation_ → 快照 → return handle。
                //   C-2 / R4：`snapshotStack` noexcept（纯 memcpy + 表写入，失败即放弃）。
                aura_rt::snapshotStack(continuation.address());
                return handle;   // 对称转移（隐式 resume）⇒ **无需 restore 且恰好无害**；
                                 // B6 豁免清单第 2 条，理由见 change.md §3.3.1c。
            }
            T await_resume() {
                auto& p = handle.promise();
                if (p.has_error_) throw p.error_;       // 意见 2：抛 Error 值
                return std::move(p.value_);
            }
        };
        return awaiter{handle_};
    }

private:
    handle_type handle_;
};

// ============================================================
// yield_now ─ 「让出一次」awaiter（bug-144 根治所需的新原语）
//
// 为什么需要它：`sync_context.h:143-146` 的 U5 注释明确指出 ——
//   「runtime 里**没有任何『让出一次』awaiter**：task.h 只提供 task<T> 与 when_all，
//      EventLoop 有 schedule() 但那是『把句柄入就绪队列』，不是 awaitable」
//   ⇒ 任何「轮转等待多任务」都无法表达（自旋会占死单线程事件循环）。
//
// 语义：**挂起当前协程并把自身排回就绪队列** ⇒ 控制权回到事件循环，下一轮再被 resume。
//   · 与 `std::this_thread::yield()` 的本质区别：**不占线程**（挂起而非忙等）。
//   · GC 可停靠：事件循环每轮有 `gc.safepoint()`（task.cpp:79），让出点天然安全。
// ============================================================
struct yield_awaiter {
    [[nodiscard]] static bool await_ready() noexcept { return false; }
    static void await_suspend(std::coroutine_handle<> h) noexcept {
        detail::scheduleOnEventLoop(h);   // 声明见 task.h:53，实现见 task.cpp:24
    }

    static void await_resume() noexcept {}
};
inline yield_awaiter yield_now() noexcept { return {}; }

// ============================================================
// when_all ─ 等待所有 task<void> 完成（聚合异常）
//
// plan §4.9:
//   co_await aura_rt::when_all(_tasks);
//   // 若任一任务抛出异常，when_all 会抛出聚合异常
//
// #45：引用收参（非 const）——等待期间任务执行流追加的任务同被本 when_all 等待。
// 索引循环每次重读 size；元素先 move 出槽位（帧内地址固定），挂起期间 vector
// 扩容/重分配不影响已取出对象与已保存的 awaiter handle。
// 前提：单线程协作调度（无并发 push）；调用方容器（sync 块本地 _tasks）生命周期
// 覆盖 when_all 全程（生成代码保证 when_all 为 sync 块内最后语句，任务无法逃逸）。
// 调用示例：co_await aura_rt::when_all(_tasks);   // 不再 std::move（旧注释同步更新）
// ============================================================
inline task<void> when_all(std::vector<task<void>>& tasks) {
    for (auto & i : tasks) {
        if (task<void> t = std::move(i)) co_await t;
    }
    co_return;
}

// ============================================================
// run_to_completion ─ 在当前线程内把 lazy task 驱动至完成（bug-73）
//
// 用途：sync thread 的 worker 内执行「调用形态 spawn」到的协程函数。
//   task<T> 的 initial_suspend() = suspend_always（lazy）→ 不 resume 就永不进入
//   函数体；而 sync_thread_context::submit 形参是 std::function<void()>，会把调用
//   返回值（task）隐式转换掉 → task 立即析构 → 协程体静默不执行（bug-73）。
// 语义：
//   - resume 一次：协程体同步执行到底（co_await 同步链如 io.println 的
//     await_ready / 对称转移在同一 C++ 栈内跑完）
//   - 完成后：promise.error_ 在此重抛（ThreadPool::workerLoop 捕获后记入
//     group 异常列表，waitGroup 再抛给 sync thread 块的调用方）
//   - 若在真正异步点挂起（IOCP 完成包 / FutureAwaiter 等需要事件循环推进的
//     await）：worker 线程没有事件循环，无法继续驱动。此时不能二次 resume（会在
//     await 中途重入协程体 → UB），也不能析构 task（外部等待者仍持有该 handle →
//     恢复已销毁帧 UAF）→ 故意把帧 detach（泄漏）并给出 stderr 诊断。原缺陷是
//     「静默不执行」，此处至少可见且不越界。
// ============================================================
template <typename T>
void run_to_completion(task<T> t) {
    if (!t) return;                       // 空 task（callee 返回空句柄）→ 无操作
    auto h = t.handle();
    // 🔴 feature-18 P4b-2（B5 / §3.3.3 分派表）：worker 首启 —— **不是「不适用」**！
    //   本线程（ThreadPool worker）TLS 为空 ⇒ 必须把 **创建点 entry** 恢复进来 ——
    //   `I3` **跨线程逻辑栈**全靠这一步。
    //   路径（本批采用）：**已有的 side table entry** —— P4b-1 的 B0a 已在
    //   `get_return_object()` 于 **caller 线程**写入创建点快照（`snapshotStackAtCreation`，
    //   含 caller 整链 + baseDepth）；`resumeWithRestore(h)` → `restoreStack(h.address())`
    //   取出该 entry → **覆盖** worker 的 TLS（并 erase entry）→ 再 resume。
    //   （未改用 `snapshotStackAtCreation`：那是**写**入口，此处需要的是**读**；
    //     且创建点快照已在正确线程写好 —— 重复写会把 worker 的空链盖掉。）
    resumeWithRestore(h);                 // lazy：必须显式启动（B5：恢复创建点 entry）
    if (!h.done()) {
        (void)new task<T>(std::move(t));  // detach：保帧存活（防外部等待者 UAF）
        std::fprintf(stderr,
            "[aura_rt] run_to_completion: spawned coroutine suspended on an async "
            "point that needs an event loop; a sync thread worker has none, so it "
            "cannot be driven to completion (frame detached).\n");
        return;
    }
    if (h.promise().has_error_)
        throw h.promise().error_;                        // 值化路径（原 rethrow_exception）
}

// ============================================================
// run_to_completion_value ─ 同 run_to_completion，但**取回 T**（bug-104，B7）
//
// 用途：非协程上下文（典型 = `sync thread { spawn {...} }` 的线程 body：普通
//   lambda，禁止 co_await；submit 的 std::function<void()> 又会擦掉 task）里
//   `let r = worker(io, i)`（worker 是协程）需要 T 而不是 task<T>。
// 失败语义与 run_to_completion 同源：空 task / 真挂起 / promise 错误 ⇒ 抛 Error；
//   真挂起时先 detach 保帧（理由见上方 run_to_completion 注释）。
// ============================================================
template <typename T>
T run_to_completion_value(task<T> t) {
    if (!t)
        throw Error(make_string("RuntimeError"),
                    make_string("run_to_completion_value: empty task"));
    auto h = t.handle();
    resumeWithRestore(h);                 // lazy：必须显式启动（同 run_to_completion）
    if (!h.done()) {
        (void)new task<T>(std::move(t));  // detach：保帧存活（防外部等待者 UAF）
        std::fprintf(stderr,
            "[aura_rt] run_to_completion_value: spawned coroutine suspended on an async "
            "point that needs an event loop; a sync thread worker has none, so it "
            "cannot be driven to completion (frame detached).\n");
        throw Error(make_string("RuntimeError"),
                    make_string("run_to_completion_value: coroutine cannot complete "
                                "without an event loop"));
    }
    if (h.promise().has_error_)
        throw h.promise().error_;
    return std::move(h.promise().value_);
}

// task<void> 重载：语句位置驱动（无值可取；与模板版同语义，void 版不实例化 value_）。
inline void run_to_completion_value(task<void> t) {
    run_to_completion(std::move(t));
}

// ============================================================
// run_event_loop ─ 简单协作式事件循环
//
// plan §5:
//   auto t = ::main(io);
//   aura_rt::run_event_loop(t);
//
// 迭代驱动协程，每次恢复后处理待执行的回调。
// 初版：单线程、无 I/O 复用，仅用于驱动纯计算协程。
// ============================================================
void run_event_loop(task<void>& mainTask);

} // namespace aura_rt

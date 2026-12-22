#pragma once
// ============================================================
// aura_rt/builtin/channel.h — 协程间通信 Channel<T>
//
// 批 A3（2026-12-14，缺陷 8.1）：**元素对 GC 可见**
//
// 修前：`Channel<T>` 是裸 `new` 的普通 struct，缓冲/挂起值都是 `std::deque<T>`
//   ⇒ GC 既看不见 Channel 对象、也看不见元素 ⇒ `send` → `gc_force()` → `receive()`
//   读到已被回收/搬运的悬垂指针 ⇒ 0xC0000005（`scripts/_tmp/a3/chan_gc.aura` 实测）。
//
// 修后（方案 A）：
//   · `Channel<T>` 派生 `GcObject`，由 `make_channel<T>(cap)` 走 `gc_tryAlloc`；
//   · 元素区搬进 GC 块 `ChannelBuf<T>`（数据区内联在对象体之后，desc 用
//     `InlineArrayField` 描述 —— **逐字照抄** `ArrayChunk<T>::desc()`
//     （`array.tcc:882-964`）的四形态，零新发明）；
//   · 挂起发送值同样搬进 GC 块 `sendPool_`，`senders_` 只留**整数槽位号**
//     （整数不是 GC 指针 ⇒ 容器无需被扫描）。
// ============================================================

#include <coroutine>
#include <cstdint>
#include <deque>
#include <new>                  // 批 A3 回归修复：deque 成员需要 placement new（gc_tryAlloc 不调构造函数）
#include <type_traits>
#include <utility>

#include "../types.h"            // GcObject / TypeDescriptor / InlineArrayField / is_iface_view_v
#include "../gc/gc.h"            // gc_tryAlloc / gc_write_barrier
#include "../gc/ptr_layout.h"    // GcPtrLayout<T>（元素形态判据，与 array.tcc 同源）
#include "../coro_snapshot.h"    // feature-18 P4b-2（B4/B5）：挂起面快照 + 同步唤醒路径的 scoped 恢复
#include "error.h"               // 批 D（D3，2026-12-14）：send 到已关闭通道抛 make_runtime_error

namespace aura_rt {

// ============================================================
// ChannelBuf<T> —— GC 托管的元素块
//
// 布局与 `ArrayChunk<T>` 同款：数据区**内联在对象体之后**（`this + 1`），
//   对象大小由 alloc 参数决定（`sizeof(ChannelBuf<T>) + cap * sizeof(T)`）。
// `len` 是 GC 读的扫描范围（`InlineArrayField::lengthOffset`）——
//   本类型恒按「整块容量」扫描（含空槽，空槽的值是默认构造的 nullptr/0 ⇒ 扫描安全），
//   因此由分配方把 `len` 设为容量。
// ============================================================
template <typename T>
struct ChannelBuf : GcObject {
    int32_t len = 0;
    T* data() { return reinterpret_cast<T*>(this + 1); }

    static const TypeDescriptor& desc();
};

template <typename T>
const TypeDescriptor& ChannelBuf<T>::desc() {
    // 四形态判据与 `ArrayChunk<T>::desc()`（array.tcc:882-964）**逐条同源**：
    //   ① 指针元素（GcString* / record `Rec*`）→ isPtrArray 快路径
    //   ② 接口视图元素 → 元素内 self 子偏移
    //   ③ `Any` 元素 → kind-aware 两字段
    //   ④ 值类型内含 GC 指针 → 第 0 个子偏移
    //   ⑤ 纯值（int/float/bool）→ 不发 inlineArrayField
    if constexpr (std::is_pointer_v<T>) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
        static const InlineArrayField iaf[] = {
            { sizeof(ChannelBuf), offsetof(ChannelBuf, len), true,
              static_cast<uint32_t>(sizeof(void*)), -1 }
        };
        static const TypeDescriptor d = { sizeof(ChannelBuf), 0, nullptr, 0, nullptr, 1, iaf };
        return d;
#pragma GCC diagnostic pop
    } else if constexpr (is_iface_view_v<T>) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
        static const InlineArrayField iaf[] = {
            { sizeof(ChannelBuf), offsetof(ChannelBuf, len), false,
              static_cast<uint32_t>(sizeof(T)),
              static_cast<int32_t>(offsetof(T, self)) }
        };
        static const TypeDescriptor d = { sizeof(ChannelBuf), 0, nullptr, 0, nullptr, 1, iaf };
        return d;
#pragma GCC diagnostic pop
    } else if constexpr (GcPtrLayout<T>::anyKindOffset >= 0) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
        static const InlineArrayField iaf[] = {
            { sizeof(ChannelBuf), offsetof(ChannelBuf, len), false,
              static_cast<uint32_t>(sizeof(T)),
              static_cast<int32_t>(GcPtrLayout<T>::offsets()[0]),
              static_cast<int32_t>(GcPtrLayout<T>::anyKindOffset),
              static_cast<int32_t>(GcPtrLayout<T>::offsets()[0]) }
        };
        static const TypeDescriptor d = { sizeof(ChannelBuf), 0, nullptr, 0, nullptr, 1, iaf };
        return d;
#pragma GCC diagnostic pop
    } else if constexpr (GcPtrLayout<T>::count > 0) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
        static const InlineArrayField iaf[] = {
            { sizeof(ChannelBuf), offsetof(ChannelBuf, len), false,
              static_cast<uint32_t>(sizeof(T)),
              static_cast<int32_t>(GcPtrLayout<T>::offsets()[0]) }
        };
        static const TypeDescriptor d = { sizeof(ChannelBuf), 0, nullptr, 0, nullptr, 1, iaf };
        return d;
#pragma GCC diagnostic pop
    } else {
        static const TypeDescriptor d = { sizeof(ChannelBuf), 0, nullptr, 0, nullptr, 0, nullptr };
        return d;
    }
}

template <typename T>
struct Channel : GcObject {
    // 挂起发送者：只留句柄 + **整数槽位号**（值在 `sendPool_` 里，GC 可见）
    struct pending_send {
        std::coroutine_handle<> handle;
        size_t slot;
    };

    size_t cap_ = 0;                 // 用户容量（0 = rendezvous 语义，同修前）
    size_t bufCap_ = 0;              // 元素块实际容量 = max(cap_, 1)
    bool closed_ = false;
    ChannelBuf<T>* buf_ = nullptr;   // 环形元素区（GC 扫全块）
    size_t head_ = 0;                // 读位置
    size_t len_ = 0;                 // 有效元素数
    ChannelBuf<T>* sendPool_ = nullptr;  // 挂起发送值池（GC 扫全块）
    size_t sendCap_ = 0;
    size_t sendUsed_ = 0;            // 已占用槽数（含 sender 自己那个）
    std::deque<size_t> freeSlots_;   // 已归还的空闲槽（整数，无 GC 指针）
    std::deque<pending_send> senders_;
    std::deque<std::coroutine_handle<>> receivers_;

    static const TypeDescriptor _desc;

    // ---- 元素区读写（环形）----
    void push_buffer(T v) {
        buf_->data()[(head_ + len_) % bufCap_] = std::move(v);
        ++len_;
    }
    T pop_buffer() {
        T v = std::move(buf_->data()[head_]);
        buf_->data()[head_] = T{};          // 清槽：不留会被 GC 扫到的旧指针
        head_ = (head_ + 1) % bufCap_;
        --len_;
        return v;
    }

    // ---- 挂起值槽位 ----
    // 槽位号是整数 ⇒ `senders_` 这个 std::deque 不需要被 GC 扫描；
    // 值本体住在 `sendPool_`（Channel 的 ptrField）⇒ GC 顺着 Channel 就能扫到。
    size_t acquire_slot() {
        if (!freeSlots_.empty()) {
            size_t s = freeSlots_.front();
            freeSlots_.pop_front();
            ++sendUsed_;
            return s;
        }
        if (sendUsed_ == sendCap_) {
            // 扩容 2×：新块 → 复制有效槽 → 换指针（write barrier）→ 旧块交给 GC
            const size_t newCap = sendCap_ == 0 ? 4 : sendCap_ * 2;
            auto* nb = gc_tryAlloc<ChannelBuf<T>>(&ChannelBuf<T>::desc(),
                                                 sizeof(ChannelBuf<T>) + newCap * sizeof(T));
            nb->len = static_cast<int32_t>(newCap);
            for (size_t i = 0; i < sendCap_; ++i) nb->data()[i] = std::move(sendPool_->data()[i]);
            gc_write_barrier(this, &sendPool_, nb);
            sendPool_ = nb;
            sendCap_ = newCap;
        }
        return sendUsed_++;
    }
    void release_slot(size_t s) {
        freeSlots_.push_back(s);
        --sendUsed_;
    }

    void try_flush(std::coroutine_handle<> skip = {}) {
        // FC4-1a（N-01 根因 C，2026-12-21）：本函数持裸 `this`（Channel*）并会 resume
        //   其他协程（配对唤醒 / 关闭唤醒）。被恢复的协程若在本次 try_flush 内触发
        //   GC/compact，Channel 被搬移 ⇒ 本函数栈上的 `this` 变悬垂，后续访问
        //   `senders_`/`receivers_`/`len_`/`buf_` 等即 0xC0000005（p8 实测：sender
        //   在 try_flush 嵌套 resume 中执行 gc_force() 后，try_flush 的 while 条件读到
        //   已释放页；此时 awaiter 根句柄与帧形参根都已正确更新到新地址）。
        //   成员函数 `this` 无法被 GcRootHandle 自动更新 ⇒ 用 GcCompactSuspendGuard 在
        //   try_flush 执行期间禁 compact（对齐 array.tcc/string.cpp 同款做法：标记-清除
        //   照常，仅延迟搬移；compactPending_ 由 alloc 入口在 guard 析构后的安全窗口补执行）。
        //   只改 compact 时机，不改配对/唤醒顺序与语义。
        // ⚠️ 业主硬规矩（2026-12-22）：使用暂停 compact 的 guard 前必须证明「有害程度
        //   较轻」或「最坏/极坏情况不常见」（见 runtime/gc/gc.h 的 GcCompactSuspendGuard
        //   文档注释）。本处 guard 已被量化证明存在有界风险：try_flush 会嵌套 resume 用户
        //   协程，guard 持有跨度由用户代码决定（对抗场景最长 343ms、碎片 99%、并触发
        //   pending 丢失缺口），详见 scripts/fc4_guard_proof.md。本处仅为临时安全网，
        //   计划在 FC4-1d 改为根化 this 后移除。
        [[maybe_unused]] GcCompactSuspendGuard compactGuard;
        // ⚠️ feature-18 P4b-2（B5 / change.md §3.3.1b）：本函数**不跑在调度边界上** ——
        //   它被 `send_awaiter::await_ready`（同步路径，当前协程**从未挂起**）、
        //   `recv_awaiter::await_resume`（恢复执行中）与 `Channel::close`（用户直接调用）
        //   三条**同步路径**调用。若用覆盖式 `resumeWithRestore`，会把**当前活跃链**
        //   抹成对方的（空/残影）⇒ 本协程后续 `FrameGuard` 析构误 pop ⇒ 栈双向错乱。
        //   ⇒ 三处唤醒一律用 **`resumeWithRestoreScoped`**（存自己 → 换入对方 → resume → 换回自己）。
        // 配对等待的发送方和接收方
        while (!senders_.empty() && !receivers_.empty()) {
            auto s = senders_.front(); senders_.pop_front();
            auto r = receivers_.front(); receivers_.pop_front();
            // 值从 sendPool_ 取出（sender 挂起时值的存放处）
            push_buffer(std::move(sendPool_->data()[s.slot]));
            release_slot(s.slot);
            if (s.handle && s.handle != skip && !s.handle.done()) resumeWithRestoreScoped(s.handle);   // P4b-2 B5：同步唤醒路径
            if (r && r != skip && !r.done())              resumeWithRestoreScoped(r);          // P4b-2 B5：同步唤醒路径
        }
        // 🔴 bug-144 根治（2026-12-12 补）：**buffer 有数据但 receiver 已挂起 ⇒ 必须唤醒它**。
        //   原实现只在「senders_ 与 receivers_ 同时非空」时配对（上面那段）。但 `send` 在
        //   buffer 有空位时走 `await_ready` 同步 push + 调本函数 ⇒ 此时 senders_ 为空 ⇒
        //   配对不发生 ⇒ **已挂起的 receiver 永远收不到通知**（典型：consumer 先跑、空 channel
        //   阻塞 receive；producer 随后 send 全部塞进 buffer 直到满）。实测 = p144b 30s 挂死。
        //   唤醒一个即可：receiver 恢复后在 `await_resume` 取走数据，若仍有数据会继续同步消费。
        //   `skip`：不得 resume 自己（await_suspend 中 resume 自己 = UB）。
        if (len_ > 0 && !receivers_.empty() && receivers_.front() != skip) {
            auto r = receivers_.front(); receivers_.pop_front();
            if (r && !r.done()) resumeWithRestoreScoped(r);                    // P4b-2 B5：同步唤醒路径
        }
        // 关闭时唤醒所有接收方
        if (closed_ && senders_.empty() && len_ == 0) {
            while (!receivers_.empty()) {
                auto r = receivers_.front(); receivers_.pop_front();
                if (r && r != skip && !r.done()) resumeWithRestoreScoped(r);                    // P4b-2 B5：同步唤醒路径
            }
        }
    }

    // --- send awaiter ---
    // FC4-1a（N-01 修复，2026-12-21）：`ch` 原为裸 `Channel*` —— `Channel` 是 GcObject，
    //   可被 compact 搬移；挂起协程的 awaiter 住在协程帧里，GC 不扫描/不更新这个裸成员
    //   ⇒ `await_resume` 等使用旧地址（N-01 4 探针 0xC0000005）。
    //   改持 `GcRootHandle<Channel<T>*>`（Value 模式 · GcRootScope::Global）：
    //   · 构造即登记根；拷贝构造 = 独立登记；移动构造 = 接管源根注册（handles.h:43-97）；
    //     源析构（Moved）不注销目标根。compact 时 GC 直接改写句柄内 val_ 槽。
    //   · 选 Global（非 ThreadLocal）：Global 根容器有锁、注册/注销线程无关
    //     （roots.cpp:149-160）；ThreadLocal 根链挂在构造线程 tl_roots_（roots.cpp:31-52），
    //     moveRootNode/unregisterRootThreadLocal 用当前线程链表操作节点 ⇒ 协程若被
    //     其它线程恢复/销毁会破坏链表（详细调度分析见 scripts/fc4_baseline.md FC4-1a 段）。
    //   · 成员访问必须 `ch.get()->`（GcRootHandle::operator-> 返回 T**，gc.h:125-129）。
    //   · 本批只根化 `ch`；`value`/`result` 仍为裸 T（指针型 T 的窗口分析见回报遗留项）。
    struct send_awaiter {
        GcRootHandle<Channel<T>*> ch;
        T value;
        send_awaiter(Channel* c, T v)
            : ch(c, GcRootScope::Global), value(std::move(v)) {}
        bool await_ready() {
            // 批 D（D3，2026-12-14，缺陷 9.11）：向已关闭 channel `send` 原先 `return true`
            //   ⇒ 静默成功、值被丢弃（消费端少收数据却完全无感）。对齐
            //   `ThreadChannel::send`（thread_channel.h:61-63）与 READMEs/11-concurrency.md:726
            //   的「已关闭时抛 RuntimeError」承诺：此处直接抛。覆盖全部 send 路径——
            //   协程 send 生成 `co_await ch->send(v)`（ExprMethodCall.cpp:469-493），
            //   同步成功（buffer 有空位）与挂起（await_suspend 配对）两分支都必先经 await_ready。
            if (ch.get()->closed_) throw make_runtime_error("send on closed channel");
            if (ch.get()->len_ < ch.get()->cap_) {
                // 有空位 → 入队
                ch.get()->push_buffer(std::move(value));
                ch.get()->try_flush();
                return true;
            }
            return false; // 需挂起
        }
        bool await_suspend(std::coroutine_handle<> h) {
            // 🔴 feature-18 P4b-2（B4 / §3.3.3 挂起面）：挂起 = 移出（快照）。
            //   键 = 挂起方句柄地址（本协程在 `try_flush` 配对时被
            //   `resumeWithRestoreScoped(s.handle)` 唤醒 ⇒ 同键）。
            //   C-2/R4：`snapshotStack` noexcept。
            snapshotStack(h.address());
            // 值先进 GC 可见的槽位，再挂队（`senders_` 只留整数槽位号）
            const size_t slot = ch.get()->acquire_slot();
            ch.get()->sendPool_->data()[slot] = std::move(value);
            ch.get()->senders_.push_back({h, slot});
            // 🔴 bug-144 根治（2026-12-12）：**挂起前立即尝试配对**。
            //   原实现只在 send/receive/close 入口调 `try_flush()`；一旦双方都停在队列里
            //   （典型：consumer 先挂起、producer 随后挂起），**再没有任何一方会触发配对**
            //   ⇒ 永久互等（Windows 死锁 / Linux 静默退出）。
            //   传 `skip=h`：`try_flush` 不得 resume 本协程（在 await_suspend 中 resume 自己是 UB）。
            //   配对成功时本 handle 会从 senders_ 中消失 ⇒ 返回 false（不挂起），
            //   `await_resume` 立即继续（值是空的 awaiter，无副作用）。
            ch.get()->try_flush(h);
            for (const auto& s : ch.get()->senders_) if (s.handle == h) return true;   // 仍待发 ⇒ 挂起
            return false;                                                              // 已配对 ⇒ 不挂起
        }
        void await_resume() {}
    };

    send_awaiter send(T val) { return send_awaiter(this, std::move(val)); }

    // --- receive awaiter ---
    // FC4-1a（N-01 修复）：`ch` 同 `send_awaiter` 改持 `GcRootHandle<Channel<T>*>`（Global）。
    struct recv_awaiter {
        GcRootHandle<Channel<T>*> ch;
        T result{};
        explicit recv_awaiter(Channel* c)
            : ch(c, GcRootScope::Global), result{} {}
        bool await_ready() {
            return ch.get()->len_ > 0 || ch.get()->closed_;
        }
        bool await_suspend(std::coroutine_handle<> h) {
            // 🔴 feature-18 P4b-2（B4 / §3.3.3 挂起面）：挂起 = 移出（快照）。
            //   键 = 挂起方句柄地址（本协程在 `try_flush` 配对/关闭唤醒时被
            //   `resumeWithRestoreScoped(r)` 唤醒 ⇒ 同键）。
            //   C-2/R4：`snapshotStack` noexcept。
            snapshotStack(h.address());
            ch.get()->receivers_.push_back(h);
            // 🔴 bug-144 根治：挂起前立即尝试配对（理由见 `send_awaiter::await_suspend`）。
            //   `skip=h` 防 resume 自己；配对成功 ⇒ 值已进 buffer_ ⇒ 返回 false 不挂起，
            //   `await_resume` 从 buffer_ 取值继续。
            ch.get()->try_flush(h);
            for (const auto& r : ch.get()->receivers_) if (r == h) return true;   // 仍待收 ⇒ 挂起
            return false;                                                         // 已配对 ⇒ 不挂起
        }
        T await_resume() {
            if (ch.get()->len_ > 0) {
                result = ch.get()->pop_buffer();
                ch.get()->try_flush();
            }
            return std::move(result);
        }
    };

    recv_awaiter receive() { return recv_awaiter(this); }

    void close() {
        closed_ = true;
        try_flush();
    }

    bool is_done() const { return closed_ && len_ == 0; }
};

// ============================================================
// Channel<T>::_desc —— 两个 GC 指针字段（元素块 + 挂起值池）
//
// ⚠️ `size` 字段填 `sizeof(Channel<T>)`（**必须非零**）：GC 只在
//   `mark_sweep.cpp:213` 用它做「有效对象」守卫，不做搬运/扫描边界
//   （全仓唯一一处 `desc->size` 读取，Lead 已复核）。
// ⚠️ 不加 finalizer（v1）：现状 `new` 出来的 Channel 本就永不释放，
//   加 finalizer 反而引入新的回收时机风险；GC 自动回收已优于现状。
// ============================================================
template <typename T>
const TypeDescriptor Channel<T>::_desc = [] {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
    static const size_t ptrOffsets[] = {
        offsetof(Channel, buf_),
        offsetof(Channel, sendPool_)
    };
    return TypeDescriptor{ sizeof(Channel<T>), 2, ptrOffsets, 0, nullptr, 0, nullptr };
#pragma GCC diagnostic pop
}();

// ============================================================
// make_channel<T>(cap) —— GC 分配 Channel + 元素块 + 挂起值池
// ============================================================
template <typename T>
inline Channel<T>* make_channel(size_t cap) {
    auto* ch = gc_tryAlloc<Channel<T>>(&Channel<T>::_desc);
    // ⚠️ 批 A3 回归修复（2026-12-14）：`gc_tryAlloc` 只 `memset 0` + 设 GC 头字段，
    //   **不调用构造函数**（`alloc.cpp:86-93`）。而 `Channel<T>` 现在有 `std::deque` 成员
    //   （非平凡类型）⇒ 未构造的 deque 一旦 `push_back` 即崩：
    //   `cap=1` 挂起路径实测 0xC0000005（`channel<int>` + 2 send + 2 receive 最小用例，
    //   旧版 HEAD 的 channel.h 同用例不崩 ⇒ 本批引入的回归）。
    //   ⇒ 只对这三个 deque 成员做 placement new（**不是**整个 `Channel`：整体 placement new
    //     会走 `GcObject()` 默认构造，把 desc/allocSize_/mark_flags_/flags_ 重置 ⇒ 更坏）。
    new (&ch->senders_)   std::deque<typename Channel<T>::pending_send>();
    new (&ch->receivers_) std::deque<std::coroutine_handle<>>();
    new (&ch->freeSlots_) std::deque<size_t>();
    ch->cap_ = cap;
    // 元素区容量 = max(cap, 1)：cap=0（rendezvous）时配对仍需一个临时槽
    //   （`try_flush` 配对把值 push 进空 buffer，receiver 立即在 await_resume 取走
    //    ⇒ 瞬时最多 1 个；由 recv_awaiter::await_ready 的不变量「receivers_ 非空 ⇒ len_==0」保证不会溢出）
    ch->bufCap_ = cap == 0 ? 1 : cap;
    auto* buf = gc_tryAlloc<ChannelBuf<T>>(&ChannelBuf<T>::desc(),
                                           sizeof(ChannelBuf<T>) + ch->bufCap_ * sizeof(T));
    buf->len = static_cast<int32_t>(ch->bufCap_);     // 整块扫描（空槽是 nullptr/0 ⇒ 安全）
    gc_write_barrier(ch, &ch->buf_, buf);
    ch->buf_ = buf;
    ch->head_ = 0;
    ch->len_ = 0;

    const size_t poolCap = cap == 0 ? 4 : (cap < 4 ? 4 : cap);
    auto* pool = gc_tryAlloc<ChannelBuf<T>>(&ChannelBuf<T>::desc(),
                                            sizeof(ChannelBuf<T>) + poolCap * sizeof(T));
    pool->len = static_cast<int32_t>(poolCap);
    gc_write_barrier(ch, &ch->sendPool_, pool);
    ch->sendPool_ = pool;
    ch->sendCap_ = poolCap;
    ch->sendUsed_ = 0;
    return ch;
}

} // namespace aura_rt

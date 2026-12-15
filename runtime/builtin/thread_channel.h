#pragma once
// ============================================================
// aura_rt/builtin/thread_channel.h — sync thread 跨线程通信通道
//
// bug-204（2026-12-14）：**元素对 GC 可见**
//
// 修前：`ThreadChannel<T>` 虽是 GcObject，但其 `Inner` 是裸 `new` 的普通 struct
//   （`_desc` 的 ptrFieldCount = 0），元素住在 `Inner::buffer`（`std::deque<T>`）里
//   ⇒ GC 完全看不见缓冲元素；元素为 record/string 等 GC 指针时，GC 回收/搬运后
//   receive 读到悬垂指针（`scripts/_tmp/b27/b204/probe_channel_gc.cpp` 修前
//   `alive=0/3` → 崩 0xC0000409）。
//
// 修后（笔记路线 2，与 A3 的 `channel<T>` 同源）：
//   · 元素区上提为 `ThreadChannel<T>::buf_`（GcObject 的 ptrField）——
//     复用 `channel.h` 的 `ChannelBuf<T>`（四形态 desc：指针元素 / 接口视图 /
//     `Any` kind-aware / 值类型内含 GC 指针 / 纯值），GC 顺着 ThreadChannel 扫到元素；
//   · `Inner` 只留 mutex/cv + head/len/cap/closed 整数槽（线程原语不能进 GC 堆，
//     整数不是 GC 指针 ⇒ Inner 无需被扫描）；
//   · 元素存储 = 固定容量环形缓冲（容量 = max(cap, 1)，与旧 deque 的有界语义等价）；
//   · `send` 等待期间把元素值（指针/接口视图）用根句柄根化（等待循环会 safepoint，
//     否则 GC 搬走 `T v` 这个 C++ 局部后 push 的是旧地址）；
//   · 槽位写入/清槽带写屏障（同 `array.tcc` 的指针元素路径：old→young 记忆集 + SATB）；
//   · `receive` 锁内摘槽/清槽，**解锁后**再构造 `Optional<U>`（alloc 可能 safepoint/GC；
//     不在锁内 alloc 以免等锁线程挡住 GC 停靠），构造期间用 Ref 根根化出槽值；
//   · `make_thread_channel` 先根化 ch 再分配元素块（`gc_tryAlloc` 可能触发 compact）。
//
// 设计要点（保持）：
//   1. 间接指针 Inner* inner_：std::mutex 不可移动，但 GcObject 在 compact GC
//      时会被 memcpy 搬迁。间接指针指向 new 出的堆对象，规避搬迁问题。
//      （与 Mutex/RWMutex/Once 同模式，见 mutex.h）
//   2. 阻塞用 unlock + gc_safepoint() + sleep_for 轮询，不用 cv.wait_for
//      （避免 STW 期间锁重获死锁，参考 gc_mutex_deadlock_fix_report.md）
//   3. cv.notify_all() 保留用于唤醒提速，但不用 wait_for 等待
//   4. 每个方法开头构造 GcRootHandle<ThreadChannel*> selfRoot(self)，
//      防 compact 搬迁 this 悬垂（参考 Once::do_ 修复）；等待循环内 self 被 GC 更新，
//      故每次循环/锁重获后都经 self 读 inner_/buf_（不缓存跨 safepoint 的字段值）
//   5. cap=0 视为 cap=1（方案 A 近似无缓冲；方案 B rendezvous 推迟 v1.1）
//
// 与协程 channel<T>（builtin/channel.h）的关系：
//   - ThreadChannel<T>：sync thread 场景，阻塞 mutex+cv（元素块复用 ChannelBuf<T>）
//   - channel<T>：协程场景，co_await 挂起
// ============================================================

#include "../gc.h"
#include "../gc/gc_interrupt.h"  // gc_interruptible_sleep（P2 可中断 sleep）
#include "../types.h"        // GcObject / TypeDescriptor
#include "error.h"           // make_runtime_error
#include "optional.h"        // Optional<T> / make_optional / make_none
#include "channel.h"         // ChannelBuf<T>（A3 的元素块，四形态 desc 复用）
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <type_traits>       // std::is_pointer_v
#include <utility>           // std::move

namespace aura_rt {

template <typename T>
struct ThreadChannel : GcObject {
    struct Inner {
        std::mutex m;
        std::condition_variable cv;  // 仅用于 notify_all 唤醒提示，不用 wait_for
        size_t head = 0;             // 环形读位置
        size_t len = 0;              // 有效元素数（0..cap）
        size_t cap = 0;              // 环形容量（cap=0 时为 1）
        bool closed = false;
    };
    Inner* inner_;
    ChannelBuf<T>* buf_ = nullptr;   // GC 元素块（ptrField 扫描；元素区在对象体之后）

    static const TypeDescriptor _desc;

    void send(T v) {
        // 防 compact 搬迁 this 悬垂（参考 Once::do_ 修复）
        ThreadChannel* self = this;
        GcRootHandle<ThreadChannel*> selfRoot(self);

        auto sendImpl = [&]() {
            std::unique_lock<std::mutex> lk(self->inner_->m);
            while (self->inner_->len >= self->inner_->cap && !self->inner_->closed) {
                // safepoint 协议：unlock + safepoint + sleep + lock 轮询
                // 不用 cv.wait_for（避免 STW 期间锁重获死锁）
                lk.unlock();
                gc_safepoint();
                gc_interruptible_sleep(std::chrono::microseconds(100));  // P2：1ms→100μs 可中断
                lk.lock();
            }
            if (self->inner_->closed) {
                lk.unlock();  // 先解锁再 alloc（make_runtime_error 会分配 GC 对象）
                throw make_runtime_error("send on closed channel");
            }
            // 锁内不触 safepoint/alloc ⇒ self->buf_ 不会在下一步之间被 compact 搬迁
            ChannelBuf<T>* buf = self->buf_;
            const size_t slot = (self->inner_->head + self->inner_->len) % self->inner_->cap;
            if constexpr (std::is_pointer_v<T>) {
                gc_write_barrier(buf, &buf->data()[slot], reinterpret_cast<GcObject*>(v));
            }
            buf->data()[slot] = std::move(v);
            ++self->inner_->len;
            self->inner_->cv.notify_all();  // 唤醒等待的 receiver
        };

        // bug-204 GC 安全加固：等待循环里会 safepoint，形参 `T v` 是 C++ 局部
        // （非 GC 帧槽）⇒ GC 搬走其指向对象后 v 即悬垂。用 GcRootHandle Ref 模式
        // 直接根住 v（指针元素）或 v.self（接口视图），GC 会随 compact 就地更新。
        if constexpr (std::is_pointer_v<T>) {
            GcRootHandle<T> valueRoot(v);
            sendImpl();
        } else if constexpr (is_iface_view_v<T>) {
            GcRootHandle<GcObject*> viewRoot(v.self);
            sendImpl();
        } else {
            sendImpl();
        }
    }

    template <typename U = T>
    Optional<U>* receive() {
        ThreadChannel* self = this;
        GcRootHandle<ThreadChannel*> selfRoot(self);

        std::unique_lock<std::mutex> lk(self->inner_->m);
        while (self->inner_->len == 0 && !self->inner_->closed) {
            lk.unlock();
            gc_safepoint();
            gc_interruptible_sleep(std::chrono::microseconds(100));  // P2：1ms→100μs 可中断
            lk.lock();
        }
        if (self->inner_->len == 0) {
            lk.unlock();            // 不在锁内 alloc（alloc 可能 safepoint/GC：持锁线程会挡别人停靠）
            return make_none<U>();  // 已关闭且空
        }
        ChannelBuf<T>* buf = self->buf_;
        const size_t slot = self->inner_->head % self->inner_->cap;
        U out = std::move(buf->data()[slot]);
        if constexpr (std::is_pointer_v<U>) {
            gc_write_barrier(buf, &buf->data()[slot], nullptr);
        }
        buf->data()[slot] = U{};  // 清槽：不留会被 GC 扫到的旧指针
        self->inner_->head = (self->inner_->head + 1) % self->inner_->cap;
        --self->inner_->len;
        self->inner_->cv.notify_all();  // 唤醒等待的 sender
        lk.unlock();                    // 解锁后再构造 Optional（alloc 可能移走 out）

        // bug-204 GC 安全：out 已离槽（槽位清空）⇒ 构造 Optional 的 alloc 若触发
        // compact，out 必须由 Ref 根保活并就地更新；指针元素根 out，接口视图根 out.self。
        if constexpr (std::is_pointer_v<U>) {
            GcRootHandle<U> outRoot(out);
            auto* o = static_cast<Optional<U>*>(
                GcHeap::instance().alloc(sizeof(Optional<U>), &Optional<U>::desc()));
            o->has_value_ = true;
            o->value_ = out;  // alloc 若搬迁，out 已被 outRoot 更新
            return o;
        } else if constexpr (is_iface_view_v<U>) {
            GcRootHandle<GcObject*> outSelfRoot(out.self);
            auto* o = static_cast<Optional<U>*>(
                GcHeap::instance().alloc(sizeof(Optional<U>), &Optional<U>::desc()));
            o->has_value_ = true;
            o->value_ = out;  // out.self 已被 outSelfRoot 就地更新
            return o;
        } else {
            auto* o = static_cast<Optional<U>*>(
                GcHeap::instance().alloc(sizeof(Optional<U>), &Optional<U>::desc()));
            o->has_value_ = true;
            o->value_ = std::move(out);
            return o;
        }
    }

    void close() {
        ThreadChannel* self = this;
        GcRootHandle<ThreadChannel*> selfRoot(self);

        std::lock_guard<std::mutex> lk(self->inner_->m);
        self->inner_->closed = true;
        self->inner_->cv.notify_all();
    }

    // is_done() 仅供用户显式查询；for-in 循环不调用（直接用 receive + is_none）
    bool is_done() const {
        std::lock_guard<std::mutex> lk(inner_->m);
        return inner_->closed && inner_->len == 0;
    }
};

// ============================================================
// ThreadChannel<T>::_desc —— 1 个 GC 指针字段（元素块）
// finalizer 仍释放裸 new 的 Inner（mutex/cv 不能进 GC 堆）。
// ⚠️ size 填 sizeof(ThreadChannel<T>)（非零，GC 有效对象守卫用）。
// ============================================================
template <typename T>
const TypeDescriptor ThreadChannel<T>::_desc = [] {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
    static const size_t ptrOffsets[] = { offsetof(ThreadChannel, buf_) };
    return TypeDescriptor{
        sizeof(ThreadChannel<T>), 1, ptrOffsets, 0, nullptr, 0, nullptr,
        [](GcObject* o) {
            auto* ch = static_cast<ThreadChannel<T>*>(o);
            delete ch->inner_;
            ch->inner_ = nullptr;
        } };
#pragma GCC diagnostic pop
}();

template <typename T>
inline ThreadChannel<T>* make_thread_channel(size_t cap) {
    auto* ch = static_cast<ThreadChannel<T>*>(
        GcHeap::instance().alloc(sizeof(ThreadChannel<T>), &ThreadChannel<T>::_desc));
    // ch 先根化：下面的 gc_tryAlloc 可能触发 safepoint/compact（ch 尚未被调用方持有）
    GcRootHandle<ThreadChannel<T>*> chRoot(ch);
    ch->inner_ = new typename ThreadChannel<T>::Inner();
    // cap=0 视为 cap=1（方案 A，近似无缓冲语义；方案 B rendezvous 推迟到 v1.1）
    ch->inner_->cap = (cap == 0) ? 1 : cap;
    ch->inner_->head = 0;
    ch->inner_->len = 0;
    auto* buf = gc_tryAlloc<ChannelBuf<T>>(&ChannelBuf<T>::desc(),
                                           sizeof(ChannelBuf<T>) + ch->inner_->cap * sizeof(T));
    buf->len = static_cast<int32_t>(ch->inner_->cap);  // 整块扫描（空槽是 nullptr/0 ⇒ 安全）
    gc_write_barrier(ch, &ch->buf_, buf);
    ch->buf_ = buf;
    return ch;
}

} // namespace aura_rt

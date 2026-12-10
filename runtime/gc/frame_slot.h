#pragma once
// ============================================================
// aura_rt/gc/frame_slot.h ─ feature-15 S7-B5：帧槽薄句柄（方案 E）
//
// 语义：`GcRootHandle` 在**读侧**的 drop-in 替代 —— 生成代码里所有 `.get()`
//      用法一个字符都不用改，但根的**注册位置**从「每变量一个线程局部/全局
//      根节点」改为「所在 RootFrame 的一个槽」。
//
// 与 `GcRootHandle<T>(val, GcRootScope::ThreadLocal)` 的差异：
//   · 不注册进 `tl_roots_` / `globalRoots_`（不计入 gNumRoots 统计）；
//   · 只把 `value_` 的地址交给 `RootFrame::add` ⇒ GC 的 mark 解引用该地址取对象、
//     compact 把 forwarding 指针写回该地址 ⇒ `.get()` 恒返回最新地址；
//   · 析构 `frame_->clear(idx_)`（防悬垂地址：槽内存随帧释放前先置空），
//     而不是 `unregisterRootThreadLocal`。
//
// ⚠️ **不可复制 / 不可移动**：`value_` 的地址已被槽位引用，搬移会让槽指向旧地址
//    （GC compact 回写到旧地址 ⇒ 真实对象指针丢失 ⇒ 悬垂）。生成代码里这类变量
//    都是栈上局部、生命周期 = 所在作用域，不需要搬移。
//
// ⚠️ **生命周期契约**：`FrameSlot` 必须**先于**对应 `RootFrame` / 所在块的
//    `RootFrame::Scope` 守卫析构。真实生成顺序天然满足：
//      · 块级：`genBlock` 把 `_rfScope_N` 写在块**首行**，`FrameSlot` 是块内后续
//        变量 ⇒ C++ 逆序析构 ⇒ FrameSlot 先 clear(idx)、守卫后 truncate；
//      · 函数级：`RootFrame _rf_N` 在函数首行 ⇒ 同样逆序。
//    即使顺序被违反（FrameSlot 晚于守卫析构），`clear()` 内部有
//    `idx < slots_.size()` 防御 ⇒ 不会越界写。
//
// 本文件由 gc.h 末尾 include（此时 GcHeap / RootFrame 已完整定义，与 handles.h /
// root_frame.h 同模式）。
// ============================================================
#include "root_frame.h"

#include <type_traits>

namespace aura_rt {

// ============================================================
// FrameSlot<T>：值持有型帧槽（对应旧轨 GcRootHandle<T> 的 Value 模式）
//
// 为什么值持有而不是引用外部变量：7 个发射点的旧轨都是
//   `GcRootHandle<T> x(raw, GcRootScope::ThreadLocal)`（Value 模式：拷贝 raw 进
//   `val_`，GC 更新 `val_`，`x.get()` 读 `val_`）⇒ 帧槽用「拷贝进 `value_` +
//   登记 `&value_`」与之**语义逐字等价**，产物侧只换声明类型。
// ============================================================
template <typename T>
class FrameSlot {
public:
    // ⚠️ 不加 noexcept：`RootFrame::add` 内部 `slots_.push_back` 可能抛
    //    std::bad_alloc；在 noexcept 内抛出 ⇒ std::terminate（与 RootFrame 注释同款）。
    //
    // 构造即登记：先把值拷进 `value_`，再登记其地址。
    // ⚠️ 登记的是 `value_` 的地址（**不是**形参 `v` 的地址），`v` 是临时副本、
    //    构造结束即失效；`value_` 的生命周期 = FrameSlot 的生命周期 = 槽的有效期。
    //
    // 地址转换用 C 风格 cast（= const_cast + reinterpret_cast 组合）：
    //   · 非 const T：等价 `reinterpret_cast<GcObject**>(&value_)`；
    //   · 若 T 的指针本身带 const（理论上不出现），C 风格 cast 仍能通过 ——
    //     与旧轨 `GcRootHandle` 把任意 `T*` 当地址扫的语义一致；
    //   · 非指针 T（如 `int`）：与旧轨 `GcRootHandle<int>` 同款「安全空转」
    //     （plan §4.4.3 P1-2：GC 的 isGCAddress 会把小整数过滤掉）。
    // ⚠️ `static_assert` 只挡「T 自身是 const 对象」（如 `const int`）；
    //    `#41` 的形态是 `const GcString*`（指向 const 的指针，指针本身可写）⇒
    //    `std::is_const_v<const GcString*>` 为 false ⇒ 不会被挡。
    static_assert(!std::is_const_v<T>,
                  "FrameSlot<T> 的 T 不能是 const 对象；"
                  "const 变量请由调用侧 const_cast 成非 const 指针类型后再传入");

    FrameSlot(RootFrame& frame, T value)
        : frame_(&frame), value_(value) {
        idx_ = frame.add((aura_rt::GcObject**)&value_);
    }

    // 根注销：只清槽（防帧释放后槽里留着悬垂地址），不改 slots_ 的 size
    //   （缩容是 `RootFrame::Scope::truncate` 的职责；FrameSlot 不知道自己的块
    //    mark，乱缩容会截断别人的槽）。
    ~FrameSlot() {
        if (frame_) frame_->clear(idx_);
    }

    FrameSlot(const FrameSlot&)            = delete;
    FrameSlot& operator=(const FrameSlot&) = delete;
    FrameSlot(FrameSlot&&)                 = delete;
    FrameSlot& operator=(FrameSlot&&)      = delete;

    // 读侧 drop-in：`x.get()`（生成代码里唯一使用的接口）
    T& get() { return value_; }
    const T& get() const { return value_; }

    // 写侧兼容：生成代码目前只用 `x.get() = v`，`set()` 与 GcRootHandle 对齐保留
    void set(T v) { value_ = v; }

    // 调试/断言用：帧槽号（不参与生成代码）
    [[nodiscard]] uint32_t slotIndex() const noexcept { return idx_; }

private:
    RootFrame* frame_;    // 非拥有；帧先于本对象构造、后于本对象析构
    T          value_;    // 槽位指向本成员的地址（GC 回写的就是这里）
    uint32_t   idx_ = 0;  // RootFrame 内的槽号（clear 用）
};

} // namespace aura_rt

#pragma once
// ============================================================
// aura_rt/builtin/optional.h — Optional<T>：T | None 联合类型的 GC 安全封装
//
// Aura 已有联合类型 T | None（映射为 std::variant<T, NoneType>），但当 T 为
// GC 堆类型时存在栈扫描破绽、GcRootHandle 包装失效、TypeDescriptor 动态语义
// 无法表达等问题。Optional<T> 作为 GC 堆对象封装，规避上述问题。
//
// API：is_none() / unwrap()（is_some 即 !is_none，无需冗余方法）
// has_value_=false 时 value_ 为 GC 零初始化 nullptr，扫描自动跳过 → 安全
// GC 指针表：指针 T → value_ 偏移；接口视图 T（Iterator/Stringer 等含 self）→
//           value_+self 复合子偏移（2026-08-22 P2，修复 some(it) compact 悬垂）
//
// 注：make_optional/make_none 调用 GcHeap::instance().alloc()，GcHeap 完整定义
//     在 gc.h 中。模板延迟实例化，调用点（如 thread_channel.h）已 includes gc.h。
//     unwrap() 调用 make_runtime_error（error.h），同理延迟实例化。
// ============================================================

#include "../types.h"        // GcObject / TypeDescriptor / NoneType
#include "../gc/gc.h"
#include "../gc/ptr_layout.h"   // feature-21 P8：GcPtrLayout<T>（Any 的 value_ 子偏移）
#include "variant.h"         // is_iface_view_v（P2：接口视图 T 的 self 子偏移注册）
#include "error.h"
#include <type_traits>       // std::is_pointer_v

namespace aura_rt {

template <typename T>
struct Optional : GcObject {
    bool has_value_ = false;
    T value_ = T{};

    // GC 指针 T 注册 value_ offset；接口视图 T 注册 self 子偏移；其余无指针字段
    static const TypeDescriptor& desc() {
        if constexpr (std::is_pointer_v<T>) {
            static const size_t offsets[] = { offsetof(Optional<T>, value_) };
            static const TypeDescriptor d = {
                sizeof(Optional<T>), 1, offsets, 0, nullptr, 0, nullptr, nullptr
            };
            return d;
        } else if constexpr (is_iface_view_v<T>) {
            // P2：接口视图 T（Iterator<T>/Stringer 等值视图，含 GcObject* self）——
            // value_ 起始 + 视图内 self 子偏移 = 有效 GC 指针（仿 variant.h descForI
            // is_iface_view 分支的复合偏移模式），mark 追踪 + compact 重写，消除悬垂。
            // make_none 时 self=nullptr，markFields 的 if (child) 自然跳过，安全
            static const size_t offsets[] = {
                offsetof(Optional<T>, value_) + offsetof(T, self)
            };
            static const TypeDescriptor d = {
                sizeof(Optional<T>), 1, offsets, 0, nullptr, 0, nullptr, nullptr
            };
            return d;
        } else if constexpr (GcPtrLayout<T>::anyKindOffset >= 0) {
            // feature-21 P8（D13）：Optional<Any> —— 注册 **Any 槽起始偏移**
            // （value_），GC 按 Any::kind 判断是否把 v.p 当指针。**不再**登记
            // value_+offsetof(Any,v.p) 的复合子偏移：I64/F64 时那 8 字节是整/浮点
            // 位模式，无条件解引用即 0xC0000005（补批 3 崩溃负例）。
            static const size_t anyOffsets[] = { offsetof(Optional<T>, value_) };
            static const TypeDescriptor d = {
                sizeof(Optional<T>), 0, nullptr, 1, anyOffsets, 0, nullptr, nullptr
            };
            return d;
        } else if constexpr (GcPtrLayout<T>::count > 0) {
            // FC4-3 Part B：非 Any 的值类型内含多个 GC 指针 —— 按 count 生成
            //   value_ 起始 + 每个子偏移 的容器偏移表（同源 makeValueGcOffsets）。
            static const auto offsets = makeValueGcOffsets<GcPtrLayout<T>::count>(
                offsetof(Optional<T>, value_), GcPtrLayout<T>::offsets());
            static const TypeDescriptor d = {
                sizeof(Optional<T>), static_cast<uint32_t>(offsets.size()), offsets.data(),
                0, nullptr, 0, nullptr, nullptr
            };
            return d;
        } else {
            static const TypeDescriptor d = {
                sizeof(Optional<T>), 0, nullptr, 0, nullptr, 0, nullptr, nullptr
            };
            return d;
        }
    }

    bool is_none() const { return !has_value_; }

    T unwrap() {
        if (!has_value_) {
            throw make_runtime_error("unwrap on None");
        }
        return value_;
    }
};

template <typename T>
inline Optional<T>* make_optional(T v) {
    auto* o = static_cast<Optional<T>*>(
        GcHeap::instance().alloc(sizeof(Optional<T>), &Optional<T>::desc()));
    o->has_value_ = true;
    o->value_ = std::move(v);
    return o;
}

template <typename T>
inline Optional<T>* make_none() {
    auto* o = static_cast<Optional<T>*>(
        GcHeap::instance().alloc(sizeof(Optional<T>), &Optional<T>::desc()));
    o->has_value_ = false;
    o->value_ = T{};
    return o;
}

} // namespace aura_rt

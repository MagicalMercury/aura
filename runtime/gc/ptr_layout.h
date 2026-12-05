#pragma once
// ============================================================
// runtime/gc/ptr_layout.h — feature-21 Phase 8
//
// 值类型内 GC 指针布局的统一 trait（接口视图 / Any / 将来 Variant 共用）。
// 目的：ArrayChunk<T>::desc() / Optional<T>::desc() 各加一条 `GcPtrLayout<T>::count > 0`
//   分支，用统一公式拿「值内 GC 指针的子偏移」，不再三处各写一套。
//
// ⚠️ 本头**只放主模板**：具体特化（Any）写在它的定义处（runtime/builtin/reflect.h），
//   因为特化需要完整类型。模板特化在实例化点可见即可 ⇒ array.tcc/optional.h 只 include
//   本头（不 include reflect.h），`Array<Any>` / `Optional<Any>` 在用户代码里实例化时
//   特化已声明（aura_rt.h 的包含链：optional.h → reflect.h；array.tcc 的实例化点
//   恒在生成码，同样在 aura_rt.h 之后）。
// ============================================================
#include <cstddef>
#include <cstdint>

namespace aura_rt {

template <class T>
struct GcPtrLayout {
    static constexpr size_t count = 0;
    static constexpr const size_t* offsets() { return nullptr; }
    // feature-21 P8（D13）：值类型是 `reflect::Any` 时给出其 `kind` 字段偏移（>=0）；
    // 其余值类型保持 -1。ArrayChunk/Optional 的 desc 用它区分「Any 槽（kind-aware）」
    // 与「普通值内 GC 指针（子偏移）」两条语义。
    static constexpr int32_t anyKindOffset = -1;
};

} // namespace aura_rt

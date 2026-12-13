#pragma once

// ============================================================

// aura_rt/builtin/interfaces.h — 内置接口的 C++ 形态（值视图）

//

// 与 builtin/iterator.h 的 Iterator<T> 同属一类：内置接口（builtins/interfaces.aurai

// 的 Stringer / Comparable / Iterator）的 C++ 视图定义放在 runtime 公共头，

// 不再由 CodeGen 逐模块生成产物（bug-85：同 module 多文件共享产物 namespace 时，

// 逐模块生成的内置接口视图会在共享 namespace 内重定义）。

//

//   - Stringer       —— str(obj) 的字符串化视图（to_string 单方法）

//   - Comparable<T>  —— 三路比较视图（cmp 纯虚 + equal/ne/less/greater/le/ge 默认方法体）

//   - Iterator<T>    —— 见 builtin/iterator.h

//

// 布局约定（B+W 方案：值视图，非基类、无虚函数）：
//   - 视图 = { 静态分派函数指针, self（实现对象起始 GcObject*）}
//   - self 恒为对象起始，经字段偏移/根注册，compact 自动更新
//   - 栈上视图变量用 ViewRoot 包裹（GcRootHandle<GcObject*> 持 self）
//   - 默认方法体内对视图自身再取一份副本 + ViewRoot：与 CodeGen 逐模块生成时
//     的产物逐字同构（见 interfaces.aurai 默认方法体经 genBlock 的翻译结果）
//
// 说明：interfaces.aurai 中的声明仅供 Sema（方法签名）；record impl 适配器
// 走 CodeGen 的 genIfaceAdapter，适配器基类名为 aura_rt::Stringer /
// aura_rt::Comparable<T>（与 builtin/iterator.h 的 aura_rt::Iterator<T> 一致）。
// ============================================================

#include "../types.h"
#include "../gc/gc.h"
#include "callable.h"
#include "iterator.h"     // ViewRoot / GcRootHandle 用法同源
#include "string.h"       // GcString（view / from 重载表；feature-21 Phase 7）

namespace aura_rt {

// ============================================================

// Stringer — 内置接口 Stringer 的值视图

//
// 16B：{ to_stringFn 静态分派函数指针, self 实现对象起始 }

// ============================================================

struct Stringer {
  GcString* (*to_stringFn)(GcObject* self) = nullptr;
  GcObject* self = nullptr;

  GcString* to_string() { return to_stringFn(self); }
};

// ============================================================
// bug-193（批 11）：Stringer 视图的 GC 装箱容器。
//
// **为什么需要**：erased thunk 的 `CallArg` 只有 I64/F64/Ptr/Nonev/Inline 五槽，而视图是
//   **C++ 值类型**（不继承 `GcObject`、16B）⇒ 进 Ptr 槽会生成
//   `static_cast<GcObject*>(Stringer值)`（坏 C++），进 Inline 槽语义也不对。
//   ⇒ 堆装箱。用户声明的接口由 CodeGen 生成 `<View>Box`（bug-192，DeclGen.cpp 的
//   `genInterfaceDecl`）；**内置接口的视图是 runtime 手写的**（本文件 / iterator.h），
//   不经 `genInterfaceDecl` ⇒ box 必须在这儿手写一份，形态与 CodeGen 产物**逐字同构**。
//
// **desc 为什么只有一条偏移**：视图的 GC 指针只有 `self`（`to_stringFn` 是裸函数指针、
//   不是 GC 指针），且 `self` 恒为视图**最后**字段。故用复合偏移
//   `offsetof(Box, v) + offsetof(View, self)` —— 与 `iterator.h` 既有
//   `offsetof(Self, src_) + offsetof(Iterator<T>, self)` 同款写法。
//
// ⚠️ `offsetof` 作用于 `GcObject` 派生（非标准布局）会触发 `-Winvalid-offsetof`。
//   本文件 / iterator.h 的既有同族用法**不抑制**该告警（iterator.h 有 5 处），此处沿用，
//   不引入新的 pragma 风格。
// ⚠️ 与 `ifaceViewBoxCppOf`（src/CodeGen/TypeMap.cpp）的**命名规则**必须一致：
//   `aura_rt::Stringer` → `aura_rt::StringerBox`（第一个 `<` 前插 `Box`，无 `<` 则追加）。
// ============================================================
struct StringerBox final : GcObject {
  Stringer v;
  static const TypeDescriptor& desc() {
    static const size_t _o[] = { offsetof(StringerBox, v) + offsetof(Stringer, self) };
    static const TypeDescriptor d = { sizeof(StringerBox), 1, _o, 0, nullptr, 0, nullptr, nullptr };
    return d;
  }
};

// Stringer 的闭包适配器（CallableObj 派生对象直接作视图 self）

struct StringerFunc final : CallableObj<GcString*> {
  static GcString* to_stringFn(GcObject* self) {
    auto* __c = static_cast<CallableObj<GcString*>*>(self);
    return __c->invoke(__c);
  }
  static Stringer view(CallableObj<GcString*>* o) {
    return { &StringerFunc::to_stringFn, o };
  }
};

// ============================================================

// Comparable<T> — 内置接口 Comparable<T> 的值视图（模板）

//
// 16B：{ cmpFn 静态分派函数指针, self 实现对象起始 }

// cmp 为纯虚（实现者提供）；equal/ne/less/greater/le/ge 为默认方法体

// （由 builtins/interfaces.aurai 的默认方法经 genBlock 翻译而来）。
// ============================================================

template <typename T>
struct Comparable {
  int32_t (*cmpFn)(GcObject* self, T) = nullptr;
  GcObject* self = nullptr;

  int32_t cmp(T other) { return cmpFn(self, other); }

  bool equal(T other) {
  Comparable self_view_equal = *this;
  ViewRoot<Comparable> _self_root(self_view_equal);
return (_self_root.get().cmp(other) == 0);
  }
  bool ne(T other) {
  Comparable self_view_ne = *this;
  ViewRoot<Comparable> _self_root(self_view_ne);
return !(_self_root.get().equal(other));
  }
  bool less(T other) {
  Comparable self_view_less = *this;
  ViewRoot<Comparable> _self_root(self_view_less);
return (_self_root.get().cmp(other) < 0);
  }
  bool greater(T other) {
  Comparable self_view_greater = *this;
  ViewRoot<Comparable> _self_root(self_view_greater);
return (_self_root.get().cmp(other) > 0);
  }
  bool le(T other) {
  Comparable self_view_le = *this;
  ViewRoot<Comparable> _self_root(self_view_le);
return !(_self_root.get().greater(other));
  }
  bool ge(T other) {
  Comparable self_view_ge = *this;
  ViewRoot<Comparable> _self_root(self_view_ge);
return !(_self_root.get().less(other));
  }
};

// ============================================================
// feature-21 Phase 7：泛型比较/字符串化的类型延迟分派
// 泛型函数体是 C++ 模板，`a.cmp(b)` 会原样生成 ⇒ 实例化成 int32_t/Color 时没有 .cmp()。
// 与 plus_generic（string.h:181-188）同款：用 if constexpr 延迟到实例化。
// ============================================================
// ============================================================
// bug-193（批 11）：Comparable<T> 视图的 GC 装箱容器 —— 理由、desc 形状、告警态度
// 全部与上方 `StringerBox` 同源（同一批改动），差异只有「是模板」：
//   · 必须带 `template <typename T>`，`v` 的类型是 `Comparable<T>`；
//   · `offsetof(Comparable<T>, self)` 是**依赖类型**上的偏移 ⇒ 延到实例化期求值，
//     与 `iterator.h:149` 的 `offsetof(Iterator<T>, self)` 同款。
// ⚠️ 命名规则同源：`aura_rt::Comparable<X>` → `aura_rt::ComparableBox<X>`
//   （第一个 `<` 前插 `Box`）—— 必须与 `ifaceViewBoxCppOf` 的推导互逆。
// ============================================================
template <typename T>
struct ComparableBox final : GcObject {
  Comparable<T> v;
  static const TypeDescriptor& desc() {
    static const size_t _o[] = { offsetof(ComparableBox, v) + offsetof(Comparable<T>, self) };
    static const TypeDescriptor d = { sizeof(ComparableBox), 1, _o, 0, nullptr, 0, nullptr, nullptr };
    return d;
  }
};

template <class T>
int32_t compare_any(const T& a, const T& b) {
    if constexpr (std::is_convertible_v<T, GcString*>) {
        auto va = a->view(), vb = b->view();                   // string：string_view 字典序
        return va < vb ? -1 : (vb < va ? 1 : 0);
    } else if constexpr (std::is_arithmetic_v<T>) {
        return a < b ? -1 : (a > b ? 1 : 0);                   // int/float/bool（NaN 视为相等，见边界）
    } else if constexpr (std::is_pointer_v<T>) {
        return a->cmp(b);                                      // record：T*
    } else {
        return a.cmp(b);                                       // enum：值语义（`.`, 不是 `->`）
    }
}

template <class T>
GcString* to_string_any(const T& a) {
    if constexpr (std::is_convertible_v<T, GcString*>) return a;               // string：自身
    else if constexpr (std::is_arithmetic_v<T>)      return GcString::from(a); // 走既有重载表（bool→"true"）
    else if constexpr (std::is_pointer_v<T>)         return a->to_string();    // record
    else                                             return a.to_string();     // enum
}

}  // namespace aura_rt

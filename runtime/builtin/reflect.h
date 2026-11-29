#pragma once
// ============================================================
// runtime/builtin/reflect.h — feature-21 Phase 5（P5-7）：reflect 模块值类型 + API
//
// 权威：change.md §2.3b（逐字）。
//   · Type/Field/Method/Entry/Config 是**句柄视图**（指向静态元数据表，值类型 8~16 字节）；
//   · Any 是**运行期值**（K6①），可进 GC 堆；5b 只承载 int。
// 实现见 runtime/builtin/reflect.cpp（本批 P5-7）。
// ============================================================
#include <cstdint>

#include "meta.h"
#include "builtin/string.h"
#include "builtin/array.h"      // Array<T>::make / append
#include "builtin/optional.h"   // make_optional / make_none
#include "builtin/callable.h"   // CallableErased

namespace aura_rt::reflect {

struct Type;   // 前向

struct Field {
    const meta::FieldInfo* info = nullptr;
    GcString* name() const;
    Type type() const;
    bool is_pointer() const;
};

struct Method {
    // R4：`SymbolInfo` **没有** `index` 字段（`meta.h:56-68`），`TypeInfo::methods` 的数组下标与
    //     `symbolByIndex(index)` **不同源**（v4 静默取错符号名）⇒ 直接存**静态 `SymbolInfo.name` 指针**
    //     （编译期常量、长存，无需 GC 追踪）
    // ⚠️ 字段名由 change.md §2.3b 的 `name` 改为 `name_`：C++ 不允许数据成员与成员函数同名
    //    （`const char* name;` 与 `GcString* name() const;` 同处一个结构体 ⇒ 编不过）。
    const char* name_ = nullptr;
    GcString* name() const;
};

struct Type {
    // K1：所有构造点都带 `info`（用户/#type 走 `kTypeTable`；内建类型走 reflect.cpp 的 `kBuiltinTypes`
    //     静态表）⇒ **无 `nameOverride` 字段**（原 `type_equal` 的 strcmp 分支与 `Type::name` 的 override
    //     分支是死代码：`kTypeTable` 只收用户类型，见 `CodeGen.cpp:798-799`）；`Type` 因此只有 8 字节
    const meta::TypeInfo* info = nullptr;
    GcString* name() const;
    GcString* kind() const;
    Array<Field>* fields() const;
    Array<Method>* methods() const;
};

struct Entry {
    uint8_t  indexKind = 0;   // 0 = symbol, 1 = type
    uint32_t index = 0;
    GcString* name() const;
    GcString* kind() const;
};

// K6 ①：`Any` 是**运行期值**（可进 GC 堆），**不是**句柄视图（与 Type/Field/Method/Entry/Config 不同族）。
struct Any {
    // K6 ②③：`type_` **不得为 nullptr**（原稿 §10.2「禁止承载未知类型」）；5b 只指向**静态 `TypeInfo`**
    //   （`kBuiltinTypes` / `kTypeTable`，均不在 GC 堆）。
    // ⚠️ **GC 硬约束（K6 连带）**：`ArrayChunk<T>` 对非指针值元素走「值元素分支」、**不扫描元素区**
    //   （`array.tcc:914-924`）⇒ 若 `type_` 指向 GC 堆对象，GC 既不追踪也不重写 ⇒ **悬垂**。
    //   故后续若要放开 `type_` 指向 GC 对象，**必须**同步补 `ArrayChunk` 的 desc 子偏移（不得直接放开）。
    const meta::TypeInfo* type_ = nullptr;
    int64_t asInt = 0;        // 5b：Any 仅承载 int
    Type type() const;        // K6：`Any::type()`（plan v7:190-191；实现见 §2.3c）
};

struct Config {
    // K3/Y10：字段齐备但 **5b 无生产者**（5b 不生成 Config 元数据）⇒ `Config.get` 在 Aura 层**暂不可达**，
    //   保留声明供 5c/后续（plan v7:192-193 定过 `type reflect.Config` + `get`）
    const char* const* names = nullptr;    // 指向生成的静态字面量（长存，无需 GC 追踪）
    const char* const* values = nullptr;
    uint32_t count = 0;
    GcString* get(GcString* key) const;
};

// 7 个模块函数（.cpp 定义）
Array<Entry>* collect(GcString* annotator);
Optional<Type>* type(GcString* name);
bool type_equal(const Type& a, const Type& b);
bool callable(const Any& x);
Any invoke(const Entry& entry, const Array<Any>* args);
Any call(GcString* owner, GcString* member, const Array<Any>* args);

// ⚠️ **无 `any_int`**（M4）：原稿/plan v7 都没有该 API；`Any` 的构造入口留 **5c**（随 Q12 的实参形态一起定）。

} // namespace aura_rt::reflect

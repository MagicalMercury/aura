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
#include <string_view>

#include "meta.h"
#include "gc/ptr_layout.h"      // feature-21 P8：GcPtrLayout<T>（Any 的 GC 子偏移）
#include "builtin/string.h"
#include "builtin/array.h"      // Array<T>::make / append
#include "builtin/optional.h"   // make_optional / make_none
#include "builtin/callable.h"   // CallableErased

namespace aura_rt::reflect {

struct Type;   // 前向
struct VariantSpec;   // 前向（feature-21 P8 阶段 3：enum 变体句柄视图）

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
    // feature-21 P8（D3/D6）：enum 变体表视图 —— 按 `info->name`（裸名）匹配 `VariantInfo.enumName`。
    // 跨模块：行由**声明模块**产（D6），导入方这里按裸名命中，不重复产行。
    Array<VariantSpec>* variants() const;
};

struct Entry {
    uint8_t  indexKind = 0;   // 0 = symbol, 1 = type
    uint32_t index = 0;
    GcString* name() const;
    GcString* kind() const;
    // ---- feature-21 P8（P1-3 / F13）：消费 AnnotEntry 的字段名/值 ----
    Array<Field>* metadata() const;     // 挂载字段（type = &kBuiltinString —— 注解字段值在 Aura 侧就是 string）
    Array<Field>* params() const;       // 符号形参（复用 kParamTable）
    Optional<Type>* ret() const;        // 返回类型（void ⇒ none）
    Optional<Type>* owner() const;      // 方法所属类型（函数 ⇒ none）
};

// K6 ①：`Any` 是**运行期值**（可进 GC 堆），**不是**句柄视图（与 Type/Field/Method/Entry/Config 不同族）。
// feature-21 P8（A2/A3）：四类表示 + 首次定型；union 三通道对齐 `CallArg::Kind`（callable.h:114）。
// ⚠️ **GC 硬约束（K6 连带）**：`type_` 只指向静态 `TypeInfo`（kBuiltinTypes / kTypeTable /
//   kContainerTypeTable，均不在 GC 堆）；`v.p` 是 GC 指针，由 `GcPtrLayout<Any>`（文件末尾特化）
//   + ArrayChunk/Optional/record 字段的子偏移追踪（design §4.1）。
struct Any {
    enum class Kind : uint8_t { I64, F64, Ptr, Nonev };
    const meta::TypeInfo* type_ = nullptr;   // 首次定型后恒非空（动态 Any 定型前为 nullptr）
    // ⚠️ 布局顺序（P0-2）：`v` 必须紧跟 `type_`（v.p 偏移 == sizeof(void*)）——闭包捕获槽的
    //   desc 判据沿用既有视图槽公式「槽偏移 + sizeof(void*)」（GcViewSlot 布局 {fnPtr, self}），
    //   Any 槽复用同一公式 ⇒ v.p 必须在 8。`GcPtrLayout<Any>` 的 offsets() 仍取真 offsetof。
    union { int64_t i; double f; GcObject* p; } v{};
    Kind kind = Kind::Nonev;

    Type type() const;
    // ---- 读取面（A3）：按 kind 取值，不做跨 kind 转换 ----
    // bug-180（2026-12-13，业主裁定）：跨 kind 读取**抛 TypeError**（不再静默返回默认值）。
    //   消息形如 `'Any' holds '<实际类型名>', cannot read as <int|float|ptr|string>`。
    //   与写入面 `any_store`（reflect.cpp）的 TypeError 对称 —— A3「定型后不可换类型」。
    int64_t  as_int() const;
    double   as_float() const;
    GcObject* as_ptr() const;      // 任何 Ptr 合法（含 string）；非 Ptr ⇒ 抛
    GcString* as_string() const;   // 仅 Ptr + type_ == &meta::kBuiltinString；其余（含 Ptr 非 string）⇒ 抛
    // ---- 构造面（测试与 runtime 内部统一入口；避免 union 聚合初始化在各处各写一遍）----
    static Any of_int(const meta::TypeInfo* t, const int64_t x) {
        Any a; a.type_ = t; a.kind = Kind::I64; a.v.i = x; return a;
    }
    static Any of_float(const meta::TypeInfo* t, const double x) {
        Any a; a.type_ = t; a.kind = Kind::F64; a.v.f = x; return a;
    }
    static Any of_ptr(const meta::TypeInfo* t, GcObject* x) {
        Any a; a.type_ = t; a.kind = Kind::Ptr; a.v.p = x; return a;
    }
    static Any none(const meta::TypeInfo* t) {
        Any a; a.type_ = t; a.kind = Kind::Nonev; a.v.i = 0; return a;
    }
};

// feature-21 P8（A2/A3）：动态 `Any` 的写入 —— 首次执行定型；之后 **kind/type 不可换**
//（design §4.1 §7）。不一致 ⇒ TypeError 文案含 `already holds '<old>'`。
// Phase 8 阶段 2 的 Sema 静态 inner 已覆盖编译期分支；本 helper 是运行时动态 Any
//（inner 空）的唯一写入校验入口，T13 覆盖。
void any_store(Any& dst, const Any& src);

// ============================================================
// feature-21 P8（D3 / design §5.1 §5.2）：enum 变体句柄视图
//   · `info_` 指向静态 `meta::kEnumVariantTable` 行（长存，无需 GC 追踪）；
//   · `value()` 是**完整实现**（禁止 int-only）：kind 1/2 用 `scalar` 位模式、kind 3 调运行期
//     getter（`_valgetter_*`）；`ti` 走 `typeInfoOf`（不是 typeByName —— 必须能查容器表）。
// ============================================================
struct VariantSpec {
    const meta::VariantInfo* info_ = nullptr;
    GcString* name() const;
    int64_t   tag() const;
    Optional<Any>* value() const;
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

// feature-21 P8（P0-3 / P1-4）：运行期 TypeInfo 查找（装箱点用；index 在生成期未知）
//   查找面 = kBuiltinTypes（4 标量）→ kContainerTypeTable → kTypeTable（两轮：bit10 优先）
//   兜底 = Debug 《cassert》assert / Release 静态 kUnknownTypeInfo（design §7）
const meta::TypeInfo* typeInfoOf(std::string_view name);

// feature-21 P8（P2-4）：invoke 的接收者槽位约定 —— args[0] = 接收者（与 meta.h:72-73 一致）
//   （签名不变，语义写在 invoke 的实现注释里）

// 运行期 `type_of`（规范 §10.3）：由值探类型；Phase 8 的值形态 = Any。
Type type_of(const Any& v);

// ⚠️ **无 `any_int`**（M4）：原稿/plan v7 都没有该 API；`Any` 的构造入口 = 上面的静态工厂
//   （P8 阶段 2 起：`of_int/of_float/of_ptr/none`）。

} // namespace aura_rt::reflect

// ============================================================
// feature-21 P8（P0-2 / design §4.1）：GcPtrLayout<Any> 特化
// ⚠️ 必须在此处（Any 定义之后）：array.tcc / optional.h 的模板在实例化点才查特化。
// ============================================================
namespace aura_rt {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
template <>
struct GcPtrLayout<reflect::Any> {
    static constexpr size_t kOff[1] = { offsetof(reflect::Any, v.p) };
    static constexpr size_t count = 1;
    static constexpr const size_t* offsets() { return kOff; }
    // feature-21 P8（D13）：Any 槽的 kind-aware 扫描需要 kind 字段偏移；
    //   ArrayChunk<T>::desc()/Optional<T>::desc() 据 anyKindOffset >= 0 判定「T 是 Any」。
    static constexpr int32_t anyKindOffset = offsetof(reflect::Any, kind);
};
#pragma GCC diagnostic pop

// ============================================================
// bug-127（B4）：**不再**把 Any 当「视图值槽」（原 `GcViewSlot<Any> : std::true_type` 已撤）
//
// 旧形态（feature-21 P8 P0-2「第五路径」）把 Any 特化成 GcViewSlot ⇒ 生成的 desc 把 Any 槽
// 计入 ptrFieldOffsets，偏移公式 = 槽偏移 + sizeof(void*)（== Any::v.p，布局巧合恒等）。
// 但 ptrFieldOffsets 是**无条件解引用**语义：I64/F64/None 载荷的 v.p 是位模式
// ⇒ `Box<Any>{a = 42}` + `gc_force()` 把 42 当 `GcObject*` 标记 ⇒ 0xC0000005（实测崩溃）。
// D13 的正确落点：Any 槽只进 `anySlotOffsets`（按 Any::kind 判定，见 types.h:121-128），
// 且**同一个 Any 槽不得再出现在 ptrFieldOffsets**（types.h:124 的硬契约）。
//   · 非模板 record 的 Any 字段：CodeGen `genTypeDescriptor` 的 anyFieldNames 路径（T28）；
//   · 模板 record 的泛型字段在实例化为 Any：`_anys<T>` 条件表（TypeMap.cpp 的模板分支）；
//   · 闭包捕获 Any：`_anys` + `_anyCnt`（ExprClosureCallableObj.cpp 的 D13 修订）。
// 三处都已就位 ⇒ 该特化不再有任何消费者（撤掉后 `viewSlotCoreCond` 生成串零变化）。

} // namespace aura_rt


// ============================================================
// test_reflect_enum.cpp — feature-21 Phase 8 · 阶段 0：运行期 `kind` = "enum"（T5–T6）
//
// 权威：change.md §2 阶段 0 落点 ⑤（`runtime/builtin/reflect.cpp` 的 `kindNameOf`）与
//       §3.1 T5–T6；简报 scripts/f21_p8_s0_brief.md。
//
// ⚠️ 本 TU 提供 `kTypeTable` / `kTypeCount` 的**强定义**（覆盖
//    `runtime/builtin/reflect_tables.cpp` 的 weak 默认空表 ⇒ 测试 exe 里读得到 "Color" 行）。
//    ⚠️ `kSymbolTable` / `kAnnotTable` 的强定义由 `test/rt/test_reflect.cpp` 提供，
//    本文件**不得**重复定义（`aura_tests` 总入口把两类 object 链进同一 exe ⇒ 重定义）。
//    ⚠️ `TypeInfo` feature-24 批 7（D5）起是 **11 字段**（末位 `index` = 统一 typeId）；
//    本夹具的 `Color` 行填 `"a.Color"` 供 `typeByName` 的限定名匹配用例
//    （`T::name()` 仍是裸名 "Color"）；`index` 填 1/2（模拟 typeId，供 `Entry{1,id}` 按
//    `.index` 查行；**行下标 ≠ index**）。
// ============================================================
#include "builtin/reflect.h"
#include "builtin/string.h"
#include "framework/test_framework.h"

#include <cstddef>
#include <cstdint>
#include <string>

// feature-21 P8 · 阶段 1（T9b）：被测的「真实布局」结构（standard-layout ⇒ offsetof 合法）
struct T9bPoint {
    int32_t x;
    int32_t y;
};

// ── 元数据表强定义（模拟生成码；覆盖 reflect_tables.cpp 的 weak 默认）────────────
namespace aura_rt::meta {

const TypeInfo kTypeTable[] = {
    // name    kind                                         desc     fields       fCount methods        mCount tparams tCount auraName
    // feature-21 P8（阶段 3 / D11）：auraName = Aura 限定名（"a.Color" 用于 typeByName 命中）
    // feature-24 批 7（D5）：末位 index = 统一 typeId（模拟值 1 / 2；行下标 0 / 1 ≠ index）
    { "Color", static_cast<uint32_t>(TypeKindBits::Enum),  nullptr, nullptr,     0u,    nullptr,       0u,    nullptr, 0u, "a.Color", 1u },
    { "T9bPoint", static_cast<uint32_t>(TypeKindBits::Record),
                                                           nullptr, kFieldTable, 2u,    kMethodTable,  1u,    nullptr, 0u, nullptr, 2u },
};
const uint32_t kTypeCount = 2;

const FieldInfo kFieldTable[] = {
    { "x", &kBuiltinInt, static_cast<uint32_t>(offsetof(::T9bPoint, x)), false },
    { "y", &kBuiltinInt, static_cast<uint32_t>(offsetof(::T9bPoint, y)), false },
};
const uint32_t kFieldCount = 2;

const SymbolInfo kMethodTable[] = {
    { "T9bPoint.move", "t.aura", 1u, SymbolKind::Method, &kTypeTable[1], nullptr, 0u, nullptr, 0u, nullptr },
};
const uint32_t kMethodCount = 1;

} // namespace aura_rt::meta

using namespace aura_rt;
using namespace aura_rt::reflect;

// ============================================================
// T5 —— 运行期 `reflect.type("Color").kind() == "enum"`（落点 ⑤）
// 意图：`kindNameOf` 的 Enum 分支（`reflect.cpp`）。
// ============================================================
TEST(ReflectEnumRuntime, T5RuntimeTypeKindIsEnum) {
    GcString* name = GcString::make("Color");
    ASSERT_TRUE(name != nullptr);
    GcRootHandle<GcString*> hold(name);

    Optional<Type>* t = type(name);
    ASSERT_TRUE(t != nullptr);
    ASSERT_TRUE(t->has_value_);

    const Type ty = t->unwrap();
    GcString* k = ty.kind();
    ASSERT_TRUE(k != nullptr);
    EXPECT_EQ(std::string(k->view()), std::string("enum"));
    EXPECT_NE(std::string(k->view()), std::string("record"));
}

// ============================================================
// T6 —— `Entry.kind()` 对类型条目返回 `"enum"`
// 意图（feature-24 批 7 / D5）：`Entry::kind()`（indexKind==1）按 `TypeInfo.index`
//   （统一 typeId）查 kTypeTable 行，**不再**用数组下标。Color 行的 index = 1。
// ============================================================
TEST(ReflectEnumRuntime, T6EntryKindIsEnum) {
    GcString* k = Entry{1u, 1u}.kind();
    ASSERT_TRUE(k != nullptr);
    EXPECT_EQ(std::string(k->view()), std::string("enum"));
    EXPECT_NE(std::string(k->view()), std::string("record"));
    // index = 0（未知）/ 不存在的 id ⇒ 空串（不越界、不误命中）
    EXPECT_EQ(std::string(Entry{1u, 0u}.kind()->view()), std::string(""));
    EXPECT_EQ(std::string(Entry{1u, 999u}.kind()->view()), std::string(""));
}

// ============================================================
// T9b —— `FieldInfo.offset` 与运行时 `offsetof` 一致（含 External 跨模块）
// 意图：`offsetof` 表达式正确（record 派生 GcObject 的非 standard-layout 情形由
//       生成侧 pragma 承担）；本用例以真实 standard-layout 结构复核偏移语义。
// 同时复核 T7 的运行期面（`fields()` 长度 / 内置标量字段 type 非空）与 T9 的运行期面
// （`methods()` 的 owner 指向类型行）。
// ============================================================
TEST(ReflectMetaTables, T9bFieldOffsetsAndMethodOwnerMatch) {
    // T7 运行期：Type::fields() 长度 + 内置标量 Field::type() 命中 kBuiltinInt
    const Type ty{&meta::kTypeTable[1]};
    Array<Field>* fields = ty.fields();
    ASSERT_TRUE(fields != nullptr);
    GcRootHandle<Array<Field>*> hf(fields);
    ASSERT_EQ(fields->length, 2u);
    EXPECT_EQ(std::string((*fields)[0].name()->view()), std::string("x"));
    EXPECT_EQ(std::string((*fields)[0].type().name()->view()), std::string("int"));
    EXPECT_EQ(std::string((*fields)[1].type().name()->view()), std::string("int"));
    EXPECT_FALSE((*fields)[0].is_pointer());

    // T9b：offset 与真实布局一致
    T9bPoint p{};
    EXPECT_EQ(static_cast<size_t>(meta::kFieldTable[0].offset),
              static_cast<size_t>(reinterpret_cast<const char*>(&p.x) - reinterpret_cast<const char*>(&p)));
    EXPECT_EQ(static_cast<size_t>(meta::kFieldTable[1].offset),
              static_cast<size_t>(reinterpret_cast<const char*>(&p.y) - reinterpret_cast<const char*>(&p)));

    // T9 运行期：methods() 名字 + owner 指向类型行
    Array<Method>* methods = ty.methods();
    ASSERT_TRUE(methods != nullptr);
    GcRootHandle<Array<Method>*> hm(methods);
    ASSERT_EQ(methods->length, 1u);
    EXPECT_EQ(std::string((*methods)[0].name()->view()), std::string("T9bPoint.move"));
    ASSERT_EQ(meta::kTypeTable[1].methodCount, 1u);
    EXPECT_TRUE(meta::kTypeTable[1].methods[0].owner == &meta::kTypeTable[1]);
}


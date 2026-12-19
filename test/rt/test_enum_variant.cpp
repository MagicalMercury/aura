// ============================================================
// test/rt/test_enum_variant.cpp — feature-21 Phase 8 · 阶段 3（D3/D6/D11）运行期用例
//
// 权威：change.md §2 阶段 3（3.1–3.10）与 scripts/f21_p8_s3_brief.md §四；
//       design：plan/reflect-any-design.md §5.1（VariantInfo 七字段 + 五行 kind 表）/
//               §5.2（value() 用 typeInfoOf）。
//
// 口径（通道 B：C++ 直测 runtime）：
//   · 本 TU 提供 `kEnumVariantTable` / `kEnumVariantCount` 的**强定义**（覆盖
//     runtime/builtin/reflect_tables.cpp 的 weak 兜底）；测试 exe 里读得到真行。
//   · `kTypeTable` 的强定义由 test/rt/test_reflect_enum.cpp 提供（Color[0] / T9bPoint[1]）；
//     `kContainerTypeTable` 由 test/rt/test_reflect_any.cpp 提供 —— **本文件不得重复定义**
//     （`aura_tests` 总入口把全部 rt object 链进同一 exe ⇒ 重定义）。
//   · `TypeInfo` feature-24 批 7（D5）起是 **11 字段**（末位 `index` = 统一 typeId）。
//   · 编号从 **T32** 起：T21–T31 已被阶段 2 的补批占用（简报 §四）。
// ============================================================
#include "builtin/reflect.h"
#include "builtin/string.h"
#include "gc/gc.h"
#include "framework/test_framework.h"

#include <cstdint>
#include <cstring>
#include <string>

// ── 元数据表强定义（模拟生成码；覆盖 reflect_tables.cpp 的 weak 默认）────────────
namespace aura_rt::meta {

// 模拟 DeclEnum.cpp 生成的 `_valgetter_<V>`（形态 2 指针类的运行期取值入口）。
//   · 每次调用**现取**（与形式 A 的 intern_string 同款，不留静态裸缓存）；
//   · 返回类型就是 `const void*`（kEnumVariantTable 的 getter 列）。
static const void* vgText() { return static_cast<const void*>(GcString::make("hello")); }
static const void* vgPoint() { return static_cast<const void*>(GcString::make("pt")); }

// 1.5 的 IEEE-754 double 位模式 = 0x3FF8000000000000（与 fillVariantPayload 的 memcpy 同源）
static constexpr int64_t kOnePointFiveBits = 0x3FF8000000000000LL;

// 行序 = 声明序 × 变体序（与 MetaEmit 的渲染同构）：
//   [0..1] Color 形态 1（无 payload）        [2..3] Msg 形态 2 标量（int / bool）
//   [4]    F     形态 2 浮点（位模式）        [5]    S 形态 2 指针（string）
//   [6]    R     形态 2 指针（record）        [7]    Other（过滤判据：不属于 Color）
const VariantInfo kEnumVariantTable[] = {
    // enumName name    tag  kind scalar(LL)          getter   valueTypeName
    { "Color", "Red",   0u, 0u, 0,                    nullptr, nullptr },
    { "Color", "Green", 1u, 0u, 0,                    nullptr, nullptr },
    { "Msg",   "Num",   0u, 1u, 7,                    nullptr, "int" },
    { "Msg",   "Flag",  1u, 1u, 1,                    nullptr, "bool" },
    { "F",     "F1",    0u, 2u, kOnePointFiveBits,    nullptr, "float" },
    { "S",     "Text",  0u, 3u, 0,                    &vgText, "string" },
    { "R",     "Pt",    0u, 3u, 0,                    &vgPoint, "T9bPoint" },
    { "Other", "X",     0u, 0u, 0,                    nullptr, nullptr },
};
const uint32_t kEnumVariantCount = 8;

} // namespace aura_rt::meta

using namespace aura_rt;
using namespace aura_rt::reflect;

namespace {

// 从 `scalar`（int64_t）还原 float 位模式（与 VariantInfo 的 kind 2 约定同源）
double scalarAsDouble(int64_t s) {
    double d = 0.0;
    std::memcpy(&d, &s, sizeof(double));
    return d;
}

} // namespace

// ============================================================
// T32 —— `kEnumVariantTable` 行内容：七字段 + 五行 kind 表的数值形态
// 意图：形态 1（kind 0 / scalar 0）、标量（kind 1）、浮点**位模式**（kind 2）。
// ============================================================
TEST(ReflectEnumVariant, T32RowsShape) {
    ASSERT_EQ(meta::kEnumVariantCount, 8u);
    // 形态 1：tag = intValue、无 payload
    const meta::VariantInfo& red = meta::kEnumVariantTable[0];
    EXPECT_EQ(std::string(red.enumName), std::string("Color"));
    EXPECT_EQ(std::string(red.name), std::string("Red"));
    EXPECT_EQ(red.tag, 0u);
    EXPECT_EQ(red.valueKind, 0u);
    EXPECT_EQ(red.scalar, static_cast<int64_t>(0));
    EXPECT_TRUE(red.getter == nullptr);
    EXPECT_TRUE(red.valueTypeName == nullptr);
    // 形态 1 的第二个变体：tag = 1（不是 0 ⇒ 证明 tag 来自 intValue）
    EXPECT_EQ(meta::kEnumVariantTable[1].tag, 1u);

    // 形态 2 标量：kind 1、scalar 是值本身
    const meta::VariantInfo& num = meta::kEnumVariantTable[2];
    EXPECT_EQ(num.tag, 0u);
    EXPECT_EQ(num.valueKind, 1u);
    EXPECT_EQ(num.scalar, static_cast<int64_t>(7));
    EXPECT_EQ(std::string(num.valueTypeName), std::string("int"));

    // 形态 2 浮点：kind 2、scalar 是 double 位模式（1.5 的位模式不是 1）
    const meta::VariantInfo& f1 = meta::kEnumVariantTable[4];
    EXPECT_EQ(f1.valueKind, 2u);
    EXPECT_NE(f1.scalar, static_cast<int64_t>(1));
    EXPECT_EQ(scalarAsDouble(f1.scalar), 1.5);

    // 形态 2 指针：kind 3 + getter 非空
    const meta::VariantInfo& text = meta::kEnumVariantTable[5];
    EXPECT_EQ(text.valueKind, 3u);
    EXPECT_TRUE(text.getter != nullptr);
    EXPECT_EQ(std::string(text.valueTypeName), std::string("string"));
}

// ============================================================
// T33 —— `Type::variants()` 按 `enumName` 过滤（D6 的匹配口径）
// 意图：Color 只返回自己的 2 行；Other 行不得混入。
// ============================================================
TEST(ReflectEnumVariant, T33VariantsFiltersByEnumName) {
    const Type color{&meta::kTypeTable[0]};
    Array<VariantSpec>* vs = color.variants();
    ASSERT_TRUE(vs != nullptr);
    GcRootHandle<Array<VariantSpec>*> hold(vs);
    ASSERT_EQ(vs->length, 2);
    EXPECT_EQ(std::string((*vs)[0].name()->view()), std::string("Red"));
    EXPECT_EQ(std::string((*vs)[1].name()->view()), std::string("Green"));
    // 过滤判据：Other 的 "X" 不在结果里（否则长度会是 3+）
    for (int32_t i = 0; i < vs->length; ++i)
        EXPECT_NE(std::string((*vs)[i].name()->view()), std::string("X"));
}

// ============================================================
// T34 —— `VariantSpec::name()` / `tag()`
// 意图：形态 2 的 tag = 变体下标（Num=0 / Flag=1），不是值。
// ============================================================
TEST(ReflectEnumVariant, T34SpecNameAndTag) {
    GcString* n = VariantSpec{&meta::kEnumVariantTable[3]}.name();
    ASSERT_TRUE(n != nullptr);
    EXPECT_EQ(std::string(n->view()), std::string("Flag"));
    EXPECT_EQ(VariantSpec{&meta::kEnumVariantTable[3]}.tag(), static_cast<int64_t>(1));
    // 空句柄（info_ == nullptr）的兜底：空名 / tag 0（不崩）
    EXPECT_EQ(std::string(VariantSpec{}.name()->view()), std::string(""));
    EXPECT_EQ(VariantSpec{}.tag(), static_cast<int64_t>(0));
}

// ============================================================
// T35 —— `value()` 对 **string** 真能读回（不是只返回 none）
// 意图：kind 3 走 getter；Any::as_string() 按 `type_ == &kBuiltinString` 转型。
// ============================================================
TEST(ReflectEnumVariant, T35ValueStringReadBack) {
    Optional<Any>* o = VariantSpec{&meta::kEnumVariantTable[5]}.value();
    ASSERT_TRUE(o != nullptr);
    ASSERT_TRUE(o->has_value_);
    const Any a = o->unwrap();
    EXPECT_TRUE(a.kind == Any::Kind::Ptr);
    EXPECT_EQ(std::string(a.as_string()->view()), std::string("hello"));
    EXPECT_EQ(std::string(a.type().name()->view()), std::string("string"));
}

// ============================================================
// T36 —— `value()` 对 **record** 真能读回（指针 + 类型身份）
// 意图：与 T35 同一分支（kind 3），但 valueTypeName = 用户 record（kTypeTable[1]）。
// ============================================================
TEST(ReflectEnumVariant, T36ValueRecordReadBack) {
    Optional<Any>* o = VariantSpec{&meta::kEnumVariantTable[6]}.value();
    ASSERT_TRUE(o != nullptr);
    ASSERT_TRUE(o->has_value_);
    const Any a = o->unwrap();
    EXPECT_TRUE(a.kind == Any::Kind::Ptr);
    ASSERT_TRUE(a.as_ptr() != nullptr);
    EXPECT_EQ(std::string(a.type().name()->view()), std::string("T9bPoint"));
    // bug-180：不是内置 string ⇒ as_string() **抛 TypeError**（旧语义「静默返回空串」已废弃）
    //   本文件没有跨 TU 的 catchTypeError 辅助，就地 try/catch（brief 允许）。
    bool threw = false;
    std::string msg;
    try {
        (void)a.as_string();
    } catch (const Error& e) {
        threw = e.kind && e.kind->view() == "TypeError";
        msg = e.message ? std::string(e.message->view()) : std::string();
    } catch (...) {
        threw = false;
    }
    EXPECT_TRUE(threw);
    EXPECT_CONTAINS(msg, "cannot read as string");
}

// ============================================================
// T37 —— `value()` 对 **float** 读回（kind 2 的位模式还原）
// ============================================================
TEST(ReflectEnumVariant, T37ValueFloatBitPattern) {
    Optional<Any>* o = VariantSpec{&meta::kEnumVariantTable[4]}.value();
    ASSERT_TRUE(o != nullptr);
    ASSERT_TRUE(o->has_value_);
    const Any a = o->unwrap();
    EXPECT_TRUE(a.kind == Any::Kind::F64);
    EXPECT_EQ(a.as_float(), 1.5);
    EXPECT_EQ(std::string(a.type().name()->view()), std::string("float"));
}

// ============================================================
// T38 —— `value()` 对 **int / bool** 读回（kind 1，bool 走 I64）
// ============================================================
TEST(ReflectEnumVariant, T38ValueIntAndBool) {
    {
        Optional<Any>* o = VariantSpec{&meta::kEnumVariantTable[2]}.value();
        ASSERT_TRUE(o != nullptr && o->has_value_);
        const Any a = o->unwrap();
        EXPECT_TRUE(a.kind == Any::Kind::I64);
        EXPECT_EQ(a.as_int(), static_cast<int64_t>(7));
        EXPECT_EQ(std::string(a.type().name()->view()), std::string("int"));
    }
    {
        Optional<Any>* o = VariantSpec{&meta::kEnumVariantTable[3]}.value();
        ASSERT_TRUE(o != nullptr && o->has_value_);
        const Any a = o->unwrap();
        EXPECT_TRUE(a.kind == Any::Kind::I64);
        EXPECT_EQ(a.as_int(), static_cast<int64_t>(1));
    }
}

// ============================================================
// T39 —— 装箱窗口保护：`value()` 返回后**强制 GC**，字符串仍可读
// 意图：`VariantSpec::value()` 的 `GcRootHandle<GcObject*> root(p)`（design §4.1(c) 第五行）
//       + `Optional<Any>` 的 kind-aware 扫描（D13）共同保证 v.p 被追踪。
// ============================================================
TEST(ReflectEnumVariant, T39ValueSurvivesGc) {
    Optional<Any>* o = VariantSpec{&meta::kEnumVariantTable[5]}.value();
    ASSERT_TRUE(o != nullptr && o->has_value_);
    GcRootHandle<Optional<Any>*> hold(o);
    force_gc();
    const Any a = o->unwrap();
    ASSERT_TRUE(a.kind == Any::Kind::Ptr);
    ASSERT_TRUE(a.as_ptr() != nullptr);
    EXPECT_EQ(std::string(a.as_string()->view()), std::string("hello"));
    // 再取一次（getter 每次新分配）也必须仍可读
    Optional<Any>* o2 = VariantSpec{&meta::kEnumVariantTable[5]}.value();
    ASSERT_TRUE(o2 != nullptr && o2->has_value_);
    EXPECT_EQ(std::string(o2->unwrap().as_string()->view()), std::string("hello"));
}

// ============================================================
// T40 —— 形态 1（无 payload）的 `value()` 返回 **none**（不是伪造的 I64）
// ============================================================
TEST(ReflectEnumVariant, T40NoneForPlainEnum) {
    Optional<Any>* o = VariantSpec{&meta::kEnumVariantTable[0]}.value();
    ASSERT_TRUE(o != nullptr);
    EXPECT_FALSE(o->has_value_);
    EXPECT_TRUE(o->is_none());
}

// ============================================================
// T41 —— D11：`typeByName` 的**限定名**两级匹配（auraName）
// 意图：`type("a.Color")` 命中；裸名 `type("Color")` 仍命中；`Type::name()` 仍是裸名。
// ============================================================
TEST(ReflectEnumVariant, T41QualifiedNameLookup) {
    GcString* qn = GcString::make("a.Color");
    ASSERT_TRUE(qn != nullptr);
    GcRootHandle<GcString*> hq(qn);
    Optional<Type>* qt = type(qn);
    ASSERT_TRUE(qt != nullptr && qt->has_value_);
    EXPECT_EQ(std::string(qt->unwrap().name()->view()), std::string("Color"));
    EXPECT_EQ(std::string(qt->unwrap().kind()->view()), std::string("enum"));

    GcString* bn = GcString::make("Color");
    ASSERT_TRUE(bn != nullptr);
    GcRootHandle<GcString*> hb(bn);
    Optional<Type>* bt = type(bn);
    ASSERT_TRUE(bt != nullptr && bt->has_value_);
    EXPECT_TRUE(type_equal(bt->unwrap(), qt->unwrap()));

    // 不存在的限定名 ⇒ none（不误命中）
    GcString* miss = GcString::make("b.Color");
    ASSERT_TRUE(miss != nullptr);
    GcRootHandle<GcString*> hm(miss);
    Optional<Type>* mt = type(miss);
    ASSERT_TRUE(mt != nullptr);
    EXPECT_FALSE(mt->has_value_);
}

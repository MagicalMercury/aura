// ============================================================
// test_codegen_b4.cpp — B4 批（bug-127 + bug-125）回归
// ============================================================
// bug-127：`Box<Any>` 的泛型实参在 Sema 是 `GenericSemType{"Any", resolvedName=""}`，
//          `semTypeToCppName` 缺 AnySemType 分支 ⇒ 落 "auto" ⇒ canonicalName
//          物化成 `Box<auto>` ⇒ 容器行名 / `__builtin_offsetof(Box<auto>, a)` /
//          局部变量类型全坏（g++: template argument 1 is invalid）。
//          另：`GcViewSlot<reflect::Any>` 特化曾让 Any 槽进 ptrFieldOffsets（v.p
//          无条件解引用）⇒ `Box<Any>{a = 42}` + `gc_force()` 把 42 当 GcObject*
//          ⇒ 0xC0000005；D13 契约要求 Any 槽只进 anySlotOffsets。
// bug-125：闭包形参写具体内置类型（`Io` / `Path`）时 `funcTypeHasOwnUnboundGeneric`
//          把 registry 命中的内置名当「未绑定泛型」⇒ 推出 CallableObj 新路径
//          ⇒ 落到「removed old-path generator」内部错误。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"

using namespace aura_test;

// ------------------------------------------------------------
// bug-127：泛型实参 Any 的 C++ 名（header 里是类型定义/模板 desc，
//          metaImpl 里是容器行，impl 里是函数体 ⇒ 三处一起查）
// ------------------------------------------------------------
TEST(CodeGen, B4GenericArgAnyMapsToReflectAny) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "import reflect"
        " type Box<T> = { a: T }"
        " fun main(io: Io) throws {"
        "   let b: Box<Any> = { a = 42 };"
        "   gc_force();"
        "   io.println(\"ok\"); }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    const std::string all = unit.header + unit.metaImpl + unit.impl;
    // canonicalName 正确物化（不再有 auto 占位）
    EXPECT_CONTAINS(all, "Box<aura_rt::reflect::Any>");
    EXPECT_NOT_CONTAINS(all, "Box<auto>");
    // 容器行（元数据）的 Aura 名 `Box<Any>` 由 `.tmpout/b4/genbox.cpp` 实测确认；
    // 测试 harness 的 CodeGen 配置不跑 meta merger（无 kContainerTypeTable 段），故此处不断言。
}

// 同一模板实例化为标量时生成形态零变化（既有 _cnt/_ptrs/desc 串逐字不变）
TEST(CodeGen, B4GenericArgScalarKeepsPtrTable) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "type Box<T> = { a: T }"
        " fun main(io: Io) throws {"
        "   let b: Box<int> = { a = 7 };"
        "   gc_force();"
        "   io.println(str(b.a)); }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    const std::string all = unit.header + unit.metaImpl + unit.impl;
    EXPECT_CONTAINS(all, "aura_rt::GcViewSlot<T>::value)) ? 1 : 0);");
    // D13（bug-127）：模板 desc 恒带 any 槽字段（T=int 时 `_Box_anyCnt<int>` 实例化为 0，
    // 不消费 `_Box_anys<int>` ⇒ 标量实例行为零变化）
    EXPECT_CONTAINS(all, "_Box_cnt<T>, _Box_ptrs<T>, _Box_anyCnt<T>, _Box_anys<T> };");
    EXPECT_NOT_CONTAINS(all, "Box<auto>");
}

// ------------------------------------------------------------
// bug-125：闭包形参为具体内置类型（Io）
// ------------------------------------------------------------
TEST(CodeGen, B4ClosureIoParamGoesCallableObjPath) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "fun main(io: Io) { let f = fun (io2: Io) { }; }",
        diag);
    // 修前：error: codegen: internal: closure reached the removed old-path generator
    EXPECT_FALSE(diag.hasErrors());
    const std::string all = unit.header + unit.impl;
    EXPECT_CONTAINS(all, "aura_rt::CallableObj<aura_rt::NoneType, aura_rt::Io>");
    // 形参按 C++ 具体类型物化（不是 auto/T 占位）
    EXPECT_CONTAINS(all, "aura_rt::Io io2");
    EXPECT_NOT_CONTAINS(all, "removed old-path generator");
}

// 同类内置能力类型 `Path` 同样不得被当成未绑定泛型
TEST(CodeGen, B4ClosurePathParamGoesCallableObjPath) {
    Aura::DiagnosticEngine diag;
    const auto unit = compileSource(
        "fun main(io: Io) { let f = fun (p: Path) { }; }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    EXPECT_CONTAINS(unit.header + unit.impl,
                    "aura_rt::CallableObj<aura_rt::NoneType, aura_rt::Path>");
}

// ============================================================
// test/rt/test_reflect_any.cpp — feature-21 Phase 8 · 阶段 2（B2）运行期用例
//
// 权威：change.md §3.3 T10/T13/T14/T15/T16(+T16b/T16c)/T17/T18/T19/T20；
//       设计真源：plan/reflect-any-design.md v3 §4.1（Any 的 GC 契约）。
//
// 口径（通道 B：C++ 直测 runtime）：
//   · 本 TU 提供 `kContainerTypeTable` / `kAnnotFieldTable` / `kParamAsFieldTable` 的
//     **强定义**（覆盖 runtime/builtin/reflect_tables.cpp 的 weak 空表）；
//   · `kTypeTable` 的强定义由 test/rt/test_reflect_enum.cpp 提供；
//     `kSymbolTable` / `kAnnotTable` 由 test/rt/test_reflect.cpp 提供 —— **本文件不得重复定义**
//     （`aura_tests` 总入口把全部 rt object 链进同一 exe）。
//   · `TypeInfo` feature-24 批 7（D5）起是 **11 字段**（末位 `index` = 统一 typeId）。
// ============================================================
#include "builtin/reflect.h"
#include "builtin/error.h"
#include "builtin/string.h"
#include "builtin/array.h"
#include "gc/gc.h"
#include "framework/test_framework.h"

#include <cstddef>
#include <cstdint>
#include <string>

// ── 元数据表强定义（模拟生成码；覆盖 reflect_tables.cpp 的 weak 默认）────────────
namespace aura_rt::meta {

// T18：一条 bit11（Fun）的容器条目 = callable 的生产者
const TypeInfo kContainerTypeTable[] = {
    { "fun(int) -> int", static_cast<uint32_t>(TypeKindBits::Fun),
      nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u },
};
const uint32_t kContainerTypeCount = 1;

// T16：注解字段投影表（行序必须与 test_reflect.cpp 的 kAnnotTable 同源）
const FieldInfo kAnnotFieldTable[] = {
    { "name",  &kBuiltinString, 0u, false },
    { "value", &kBuiltinString, 0u, false },
};
const uint32_t kAnnotFieldCount = 2;

// 形参投影表（本文件用例不用 params()，占位 0 条）
const FieldInfo kParamAsFieldTable[] = { { nullptr, nullptr, 0u, false } };
const uint32_t kParamAsFieldCount = 0;

} // namespace aura_rt::meta

using namespace aura_rt;
using namespace aura_rt::reflect;

namespace {

// 捕获 TypeError 文案；非 TypeError ⇒ 返回 false
template <typename F>
bool catchTypeError(F&& f, std::string& out) {
    try {
        f();
    } catch (const Error& e) {
        out = e.message ? std::string(e.message->view()) : std::string();
        return e.kind && e.kind->view() == "TypeError";
    } catch (...) {
        return false;
    }
    return false;
}

GcString* makeStr(const char* s) { return GcString::make(s); }

} // namespace

// ============================================================
// T10 —— `Any` 四类装箱与读取
// 断言（bug-180 起）：四类各自 kind 正确；**跨 kind 读取抛 TypeError**
//   （旧语义「静默返回 0 / 0.0 / nullptr / 空串」已被业主裁定废弃，见 bug-180）。
// ============================================================
TEST(ReflectAnyRuntime, T10FourKindsBoxingAndReading) {
    const meta::TypeInfo* ti = &meta::kBuiltinInt;
    Any a = Any::of_int(ti, 42);
    EXPECT_TRUE(a.kind == Any::Kind::I64);
    EXPECT_EQ(a.as_int(), static_cast<int64_t>(42));       // 正例：I64 读 int

    // bug-180：int 读 float / ptr / string ⇒ 全部抛 TypeError（不再返回默认值）
    std::string msg;
    EXPECT_TRUE(catchTypeError([&] { (void)a.as_float(); }, msg));
    EXPECT_CONTAINS(msg, "holds 'int'");
    EXPECT_CONTAINS(msg, "cannot read as float");
    msg.clear();
    EXPECT_TRUE(catchTypeError([&] { (void)a.as_ptr(); }, msg));
    EXPECT_CONTAINS(msg, "cannot read as ptr");
    msg.clear();
    EXPECT_TRUE(catchTypeError([&] { (void)a.as_string(); }, msg));
    EXPECT_CONTAINS(msg, "cannot read as string");

    Any f = Any::of_float(&meta::kBuiltinFloat, 1.5);
    EXPECT_TRUE(f.kind == Any::Kind::F64);
    EXPECT_TRUE(f.as_float() == 1.5);                      // 正例：F64 读 float
    msg.clear();
    EXPECT_TRUE(catchTypeError([&] { (void)f.as_int(); }, msg));   // 跨 kind 不转换 ⇒ 抛
    EXPECT_CONTAINS(msg, "holds 'float'");
    EXPECT_CONTAINS(msg, "cannot read as int");

    GcString* s = makeStr("boxed");
    GcRootHandle<GcString*> hs(s);
    Any p = Any::of_ptr(&meta::kBuiltinString, s);
    EXPECT_TRUE(p.kind == Any::Kind::Ptr);
    EXPECT_TRUE(p.as_ptr() == s);                          // 正例：Ptr 读 ptr（string 也是 Ptr）
    EXPECT_EQ(std::string(p.as_string()->view()), std::string("boxed"));   // 正例：Ptr+string 读 string

    Any n = Any::none(&meta::kBuiltinInt);
    EXPECT_TRUE(n.kind == Any::Kind::Nonev);
    msg.clear();
    EXPECT_TRUE(catchTypeError([&] { (void)n.as_int(); }, msg));   // Nonev 读 int ⇒ 抛
    EXPECT_CONTAINS(msg, "cannot read as int");
    msg.clear();
    EXPECT_TRUE(catchTypeError([&] { (void)n.as_ptr(); }, msg));   // Nonev 读 ptr ⇒ 抛
    EXPECT_CONTAINS(msg, "cannot read as ptr");
}

// ============================================================
// T13 —— 动态 `Any` 首次定型（A2/A3）
// 断言：首次写 int 后 kind == I64；再写 string ⇒ TypeError 含 `already holds 'int'`。
// ============================================================
TEST(ReflectAnyRuntime, T13DynamicAnyFirstFreeze) {
    Any a;                                                  // type_ = nullptr（未定型）
    EXPECT_TRUE(a.type_ == nullptr);

    any_store(a, Any::of_int(&meta::kBuiltinInt, 5));
    EXPECT_TRUE(a.kind == Any::Kind::I64);
    EXPECT_EQ(a.as_int(), static_cast<int64_t>(5));
    EXPECT_TRUE(a.type_ == &meta::kBuiltinInt);

    // 同 kind/type 的再次写入允许
    any_store(a, Any::of_int(&meta::kBuiltinInt, 7));
    EXPECT_EQ(a.as_int(), static_cast<int64_t>(7));

    // 定型后换类型 ⇒ 运行期 TypeError
    std::string msg;
    EXPECT_TRUE(catchTypeError([&] {
        any_store(a, Any::of_ptr(&meta::kBuiltinString, makeStr("s")));
    }, msg));
    EXPECT_CONTAINS(msg, "already holds 'int'");
}

// ============================================================
// T14 —— `invoke` 四类实参（int/float/string/record）与四类结果
// 断言：CallArg::of(v.i/v.f/v.p) / none() 分派正确；结果四类各回一种。
// 夹具：test_reflect.cpp 的 kSymbolTable[3] = "echo"（原样回传 args[0]）。
// ============================================================
TEST(ReflectAnyRuntime, T14InvokeFourArgKinds) {
    // I64
    {
        Array<Any>* a = Array<Any>::make(1);
        ASSERT_TRUE(a != nullptr);
        GcRootHandle<Array<Any>*> h(a);
        a->append(Any::of_int(&meta::kBuiltinInt, 9));
        const Any r = invoke(Entry{0u, 3u}, a);
        EXPECT_TRUE(r.kind == Any::Kind::I64);
        EXPECT_EQ(r.as_int(), static_cast<int64_t>(9));
    }
    // F64
    {
        Array<Any>* a = Array<Any>::make(1);
        ASSERT_TRUE(a != nullptr);
        GcRootHandle<Array<Any>*> h(a);
        a->append(Any::of_float(&meta::kBuiltinFloat, 2.5));
        const Any r = invoke(Entry{0u, 3u}, a);
        EXPECT_TRUE(r.kind == Any::Kind::F64);
        EXPECT_TRUE(r.as_float() == 2.5);
    }
    // Ptr
    {
        GcString* s = makeStr("argstr");
        GcRootHandle<GcString*> hs(s);
        Array<Any>* a = Array<Any>::make(1);
        ASSERT_TRUE(a != nullptr);
        GcRootHandle<Array<Any>*> h(a);
        a->append(Any::of_ptr(&meta::kBuiltinString, s));
        const Any r = invoke(Entry{0u, 3u}, a);
        EXPECT_TRUE(r.kind == Any::Kind::Ptr);
        EXPECT_TRUE(r.as_ptr() == s);
    }
    // Nonev
    {
        Array<Any>* a = Array<Any>::make(1);
        ASSERT_TRUE(a != nullptr);
        GcRootHandle<Array<Any>*> h(a);
        a->append(Any::none(&meta::kBuiltinInt));
        const Any r = invoke(Entry{0u, 3u}, a);
        EXPECT_TRUE(r.kind == Any::Kind::Nonev);
    }
}

// ============================================================
// T15 —— `invoke` 的 method 接收者 = args[0]（P2-4）
// 断言：Entry{0, <method idx>} + args[0] 为接收者 ⇒ 成功；args 空 ⇒ TypeError 含 receiver。
// ============================================================
TEST(ReflectAnyRuntime, T15MethodReceiverIsFirstArg) {
    // 空 args ⇒ 显式拒绝（文案含 receiver）
    std::string msg;
    EXPECT_TRUE(catchTypeError([&] { (void)invoke(Entry{0u, 2u}, nullptr); }, msg));
    EXPECT_CONTAINS(msg, "receiver");

    // args[0] = 非空对象接收者 ⇒ 成功
    Array<Any>* args = Array<Any>::make(1);
    ASSERT_TRUE(args != nullptr);
    GcRootHandle<Array<Any>*> h(args);
    GcString* recv = makeStr("recv");
    GcRootHandle<GcString*> hr(recv);
    args->append(Any::of_ptr(&meta::kBuiltinString, recv));
    const Any r = invoke(Entry{0u, 2u}, args);
    EXPECT_TRUE(r.kind == Any::Kind::I64);
    EXPECT_EQ(r.as_int(), static_cast<int64_t>(7));

    // args[0] 不是非空对象 ⇒ TypeError 含 receiver
    Array<Any>* bad = Array<Any>::make(1);
    ASSERT_TRUE(bad != nullptr);
    GcRootHandle<Array<Any>*> hb(bad);
    bad->append(Any::of_int(&meta::kBuiltinInt, 1));
    std::string msg2;
    EXPECT_TRUE(catchTypeError([&] { (void)invoke(Entry{0u, 2u}, bad); }, msg2));
    EXPECT_CONTAINS(msg2, "receiver");
}

// ============================================================
// T16（+ T16b / T16c 子断言）—— Entry.metadata() 读挂载字段值（F13）
//   T16b：Any 的 GC 根（Ref 模式）—— 触发 GC 后 v.p 仍指向同内容（不悬垂）
//   T16c：Array<Any> 的 desc 子偏移 = offsetof(Any, v.p)，GC 后元素内容不变
// ============================================================
TEST(ReflectAnyRuntime, T16MetadataAndAnyGcRoots) {
    // ---- T16：Entry{0,0} 的挂载字段（kAnnotTable 行由 test_reflect.cpp 提供）----
    Array<Field>* md = Entry{0u, 0u}.metadata();
    ASSERT_TRUE(md != nullptr);
    GcRootHandle<Array<Field>*> hmd(md);
    ASSERT_EQ(md->length, 2u);
    EXPECT_EQ(std::string((*md)[0].name()->view()), std::string("name"));
    EXPECT_EQ(std::string((*md)[1].name()->view()), std::string("value"));
    // 注解字段值在 Aura 侧就是 string ⇒ type 必须是 &kBuiltinString（不得为 nullptr）
    EXPECT_TRUE((*md)[0].type().info == &meta::kBuiltinString);
    EXPECT_EQ(std::string((*md)[0].type().name()->view()), std::string("string"));

    // ---- T16b：闭包捕获 Any 的根（Ref 模式 + forceGc）----
    GcString* s = makeStr("closure-any");
    Any a = Any::of_ptr(&meta::kBuiltinString, s);
    {
        GcRootHandle<GcObject*> hold(a.v.p);   // Ref 模式：ptr_ref_ 指向 a.v.p 的地址
        for (int i = 0; i < 64; ++i) (void)makeStr("garbage");
        force_gc();
        EXPECT_TRUE(a.as_ptr() != nullptr);
        EXPECT_EQ(std::string(a.as_string()->view()), std::string("closure-any"));
    }

    // ---- T16c：Array<Any> 的 desc 子偏移 + GC 后元素仍可读 ----
    const auto& d = ArrayChunk<Any>::desc();
    ASSERT_EQ(d.inlineArrayFieldCount, 1u);
    ASSERT_TRUE(d.inlineArrayFields != nullptr);
    EXPECT_EQ(d.inlineArrayFields[0].elemGCOffset,
              static_cast<int32_t>(offsetof(Any, v.p)));
    EXPECT_FALSE(d.inlineArrayFields[0].isPtrArray);
    EXPECT_EQ(d.inlineArrayFields[0].elemStride, static_cast<uint32_t>(sizeof(Any)));

    Array<Any>* arr = Array<Any>::make(1);
    ASSERT_TRUE(arr != nullptr);
    GcRootHandle<Array<Any>*> ha(arr);
    arr->append(Any::of_ptr(&meta::kBuiltinString, makeStr("elem")));
    for (int i = 0; i < 64; ++i) (void)makeStr("garbage2");
    force_gc();
    ASSERT_EQ(arr->length, 1u);
    EXPECT_TRUE((*arr)[0].as_ptr() != nullptr);
    EXPECT_EQ(std::string((*arr)[0].as_string()->view()), std::string("elem"));
}

// ============================================================
// T17 —— `type_of` 运行期
// 断言：type_of(obj) 返回对象对应的 TypeInfo（由 Any 的 type_ 决定）；未知 ⇒ "<unknown>"。
// ============================================================
TEST(ReflectAnyRuntime, T17RuntimeTypeOf) {
    Any a = Any::of_ptr(&meta::kBuiltinString, makeStr("x"));
    const Type t = type_of(a);
    ASSERT_TRUE(t.info != nullptr);
    EXPECT_EQ(std::string(t.name()->view()), std::string("string"));

    Any i = Any::of_int(&meta::kBuiltinInt, 1);
    EXPECT_EQ(std::string(type_of(i).name()->view()), std::string("int"));

    // 未定型/未知对象 ⇒ 静态 kUnknownTypeInfo（design §7：不静默合成、不崩）
    const Type u = type_of(Any{});
    ASSERT_TRUE(u.info != nullptr);
    EXPECT_EQ(std::string(u.name()->view()), std::string("<unknown>"));
}

// ============================================================
// T18 —— `callable`（生产者 = 阶段 2 的 Fun 容器条目）
// 断言：callable(Any::of_ptr(funTi, obj)) 为 true；对 int 条目为 false。
// ============================================================
TEST(ReflectAnyRuntime, T18CallableFromFunContainerRow) {
    const meta::TypeInfo* funTi = &meta::kContainerTypeTable[0];
    GcString* obj = makeStr("callable-obj");
    GcRootHandle<GcString*> h(obj);
    EXPECT_TRUE(callable(Any::of_ptr(funTi, obj)));
    EXPECT_FALSE(callable(Any::of_int(&meta::kBuiltinInt, 3)));
}

// ============================================================
// T19 —— `invoke` 结果按 `sym->returnType` 建 `Any`
// 断言：returnType == &kBuiltinFloat 且结果 F64 ⇒ r.type_ == &kBuiltinFloat；
//       returnType == nullptr ⇒ 回落到 kind 对应内置标量。
// 夹具：kSymbolTable[4] = "retF64"（returnType=&kBuiltinFloat，F64 结果）；
//       kSymbolTable[5] = "retNull"（returnType=nullptr，F64 结果）。
// ============================================================
TEST(ReflectAnyRuntime, T19InvokeResultUsesReturnType) {
    Array<Any>* args = Array<Any>::make(0);
    ASSERT_TRUE(args != nullptr);
    GcRootHandle<Array<Any>*> h(args);

    const Any rf = invoke(Entry{0u, 4u}, args);
    EXPECT_TRUE(rf.kind == Any::Kind::F64);
    EXPECT_TRUE(rf.type_ == &meta::kBuiltinFloat);
    EXPECT_TRUE(rf.as_float() == 1.5);

    // returnType 缺失 ⇒ 回落 kind 对应的内置标量
    const Any rn = invoke(Entry{0u, 5u}, args);
    EXPECT_TRUE(rn.kind == Any::Kind::F64);
    EXPECT_TRUE(rn.type_ == &meta::kBuiltinFloat);

    // returnType 缺失 + I64（既有 okFn）⇒ 回落 &kBuiltinInt
    const Any ri = invoke(Entry{0u, 0u}, args);
    EXPECT_TRUE(ri.kind == Any::Kind::I64);
    EXPECT_TRUE(ri.type_ == &meta::kBuiltinInt);
}

// ============================================================
// T20 —— `typeInfoOf` 正常路径不返回 "<unknown>"
// 断言：typeInfoOf("int") == &kBuiltinInt；typeInfoOf("T9bPoint") != nullptr；
//       未知名在 Debug 构建会 assert ⇒ 该分支只在 NDEBUG（Release）下断言。
// ============================================================
TEST(ReflectAnyRuntime, T20TypeInfoOfNormalPath) {
    EXPECT_TRUE(typeInfoOf("int") == &meta::kBuiltinInt);
    EXPECT_TRUE(typeInfoOf("string") == &meta::kBuiltinString);
    EXPECT_TRUE(typeInfoOf("T9bPoint") != nullptr);
    EXPECT_EQ(std::string(typeInfoOf("T9bPoint")->name), std::string("T9bPoint"));
#ifdef NDEBUG
    // Release：兜底 = 静态 kUnknownTypeInfo（不崩、不合成）
    EXPECT_EQ(std::string(typeInfoOf("NoSuchTypeAtAll")->name), std::string("<unknown>"));
#endif
}

// ============================================================
// T21 —— 实参位装箱的**收参形态**（阶段 2 补批 s2-fix1，T1/T4）
//
// 与 CodeGen 产物同构：形参按值收 `aura_rt::reflect::Any`（DeclFun 对 Any 形参发
// `_any_p_x(x.v.p)` 的 Ref 根；值本身是拷贝）。断言两件事：
//   ① 装箱值到达形参后 type()/as_int()/as_float()/as_string() 均正确（通道没串）；
//   ② 已定型的 Any 值再经一层 Any 形参**透传**时不发生双层装箱（type_/kind/值三保真
//      —— 对应 genAnyParamBoxing 的「AnySemType 且 inner 空 ⇒ 原样透传」分支）。
// ============================================================
namespace {

// 生成的形参形态：`void take(aura_rt::reflect::Any x) { ... }`
void takeAnyParam(Any x, Any& sink) { sink = x; }

// 透传形态：形参 x 再传给另一个 Any 形参（`fun pass(x: Any) { take(x) }`）
void relayAnyParam(Any x, Any& sink) { takeAnyParam(x, sink); }

} // namespace

TEST(ReflectAnyRuntime, T21AnyParamArgBoxingCallShape) {
    Any sink;

    // int 通道（CodeGen：Any::of_int(typeInfoOf("int"), v)）
    takeAnyParam(Any::of_int(&meta::kBuiltinInt, 42), sink);
    EXPECT_TRUE(sink.kind == Any::Kind::I64);
    EXPECT_EQ(sink.as_int(), static_cast<int64_t>(42));
    EXPECT_EQ(std::string(type_of(sink).name()->view()), std::string("int"));

    // float 通道（Any::of_float(typeInfoOf("float"), v)）
    takeAnyParam(Any::of_float(&meta::kBuiltinFloat, 2.5), sink);
    EXPECT_TRUE(sink.kind == Any::Kind::F64);
    EXPECT_TRUE(sink.as_float() == 2.5);
    EXPECT_EQ(std::string(type_of(sink).name()->view()), std::string("float"));

    // ptr 通道（Any::of_ptr(typeInfoOf("string"), v)）
    GcString* s = makeStr("arg");
    GcRootHandle<GcString*> hs(s);
    takeAnyParam(Any::of_ptr(&meta::kBuiltinString, s), sink);
    EXPECT_TRUE(sink.kind == Any::Kind::Ptr);
    EXPECT_EQ(std::string(sink.as_string()->view()), std::string("arg"));
    EXPECT_EQ(std::string(type_of(sink).name()->view()), std::string("string"));
}

TEST(ReflectAnyRuntime, T22AnyParamPassThroughNoDoubleBox) {
    // 已定型的 Any 值透传：第二层形参不得把 Any 再装一层（type_ 仍是 int 的 TypeInfo，
    // kind 仍是 I64，值不变 —— 若误装箱会变成 Ptr/type_="Any"）
    Any boxed = Any::of_int(&meta::kBuiltinInt, 7);
    Any sink;
    relayAnyParam(boxed, sink);
    EXPECT_TRUE(sink.type_ == &meta::kBuiltinInt);
    EXPECT_TRUE(sink.kind == Any::Kind::I64);
    EXPECT_EQ(sink.as_int(), static_cast<int64_t>(7));
    EXPECT_EQ(std::string(type_of(sink).name()->view()), std::string("int"));

    // 对照组：同一值经**一次**装箱（等价于调用点只有一个 Any 形参）结果逐字段一致
    Any once = Any::of_int(&meta::kBuiltinInt, 7);
    EXPECT_TRUE(sink.type_ == once.type_);
    EXPECT_TRUE(sink.kind == once.kind);
    EXPECT_EQ(sink.as_int(), once.as_int());
}

// ============================================================
// feature-21 P8 阶段 2 补批 3（D13）：Any 槽的 kind-aware GC 扫描
//
// 四条存储路径 × {I64, F64, Ptr} 各跑 gc_force()：修复前 v.p 的位模式被当
// GcObject* 解引用 ⇒ 0xC0000005（负例 .tmpout/fix2/g2_intfield.aura）。
// 用例形态与生成码一致：desc.anySlotOffsets = { 槽起始偏移 }（**不含** v.p 子偏移）。
// ============================================================

namespace {

// 生成码形态：`type ABox = { a: Any }` → struct + _desc（D13：Any 槽表）
struct T28Box : GcObject {
    Any a;
    static const TypeDescriptor _desc;
};
const size_t kT28AnyOffsets[] = { offsetof(T28Box, a) };
const TypeDescriptor T28Box::_desc = {
    sizeof(T28Box), 0, nullptr, 1, kT28AnyOffsets
};

// 闭包捕获 Any（生成码 desc 形态：_anys 表 + anySlotCount）
struct T31IntClosure final : CallableObj<int64_t> {
    Any cap_a;
    static int64_t __invoke(CallableObj<int64_t>* self) {
        return static_cast<T31IntClosure*>(self)->cap_a.as_int();
    }
    static const TypeDescriptor& desc() {
        static const size_t offs[] = { offsetof(T31IntClosure, cap_a) };
        static const TypeDescriptor d = { sizeof(T31IntClosure), 0, nullptr, 1, offs };
        return d;
    }
};

struct T31StrClosure final : CallableObj<GcString*> {
    Any cap_a;
    static GcString* __invoke(CallableObj<GcString*>* self) {
        return static_cast<T31StrClosure*>(self)->cap_a.as_string();
    }
    static const TypeDescriptor& desc() {
        static const size_t offs[] = { offsetof(T31StrClosure, cap_a) };
        static const TypeDescriptor d = { sizeof(T31StrClosure), 0, nullptr, 1, offs };
        return d;
    }
};

// 制造垃圾 + 触发一次完整 GC（触发 mark/compact；Any 槽 kind 非 Ptr 时不得解引用）
void gcChurn(const char* tag) {
    for (int i = 0; i < 64; ++i) (void)makeStr(tag);
    force_gc();
}

} // namespace

// T28 —— record 字段 Any：int / float / string 三 kind 各经历 GC 后读回正确
TEST(ReflectAnyRuntime, T28RecordFieldAnySurvivesGc) {
    auto* box = gc_alloc<T28Box>(&T28Box::_desc);
    GcRootHandle<T28Box*> hb(box);

    box->a = Any::of_int(&meta::kBuiltinInt, 42);
    gcChurn("t28-i64");
    EXPECT_TRUE(box->a.kind == Any::Kind::I64);
    EXPECT_EQ(box->a.as_int(), static_cast<int64_t>(42));

    // F64：2.5 的 double 位模式当指针会崩（修复前负例）
    box->a = Any::of_float(&meta::kBuiltinFloat, 2.5);
    gcChurn("t28-f64");
    EXPECT_TRUE(box->a.kind == Any::Kind::F64);
    EXPECT_TRUE(box->a.as_float() == 2.5);

    // Ptr：GC 后 v.p 必须仍指向内容不变的 string
    box->a = Any::of_ptr(&meta::kBuiltinString, makeStr("t28-str"));
    gcChurn("t28-ptr");
    EXPECT_TRUE(box->a.kind == Any::Kind::Ptr);
    ASSERT_TRUE(box->a.as_ptr() != nullptr);
    EXPECT_EQ(std::string(box->a.as_string()->view()), std::string("t28-str"));

    // D13 契约：Any 槽进 anySlotOffsets（槽起始），**不得**进 ptrFieldOffsets
    EXPECT_EQ(T28Box::_desc.anySlotCount, 1u);
    ASSERT_TRUE(T28Box::_desc.anySlotOffsets != nullptr);
    EXPECT_EQ(T28Box::_desc.anySlotOffsets[0], offsetof(T28Box, a));
    EXPECT_EQ(T28Box::_desc.ptrFieldCount, 0u);
}

// T29 —— Array<Any>：全 I64 / I64+Ptr 混合，GC 后读回；desc 走 elemAny* 两字段
TEST(ReflectAnyRuntime, T29ArrayAnySurvivesGc) {
    Array<Any>* ints = Array<Any>::make(4);
    GcRootHandle<Array<Any>*> hi(ints);
    ints->append(Any::of_int(&meta::kBuiltinInt, 1));
    ints->append(Any::of_int(&meta::kBuiltinInt, 2));
    gcChurn("t29-i64");
    ASSERT_EQ(ints->length, 2u);
    EXPECT_EQ((*ints)[0].as_int(), static_cast<int64_t>(1));
    EXPECT_EQ((*ints)[1].as_int(), static_cast<int64_t>(2));

    Array<Any>* mix = Array<Any>::make(4);
    GcRootHandle<Array<Any>*> hm(mix);
    mix->append(Any::of_int(&meta::kBuiltinInt, 5));
    mix->append(Any::of_ptr(&meta::kBuiltinString, makeStr("t29-elem")));
    gcChurn("t29-mix");
    ASSERT_EQ(mix->length, 2u);
    EXPECT_EQ((*mix)[0].as_int(), static_cast<int64_t>(5));
    EXPECT_TRUE((*mix)[1].as_ptr() != nullptr);
    EXPECT_EQ(std::string((*mix)[1].as_string()->view()), std::string("t29-elem"));

    // D13：元素按 Any 走 kind-aware 扫描；elemGCOffset 仅保留布局查询语义（T16c 断言）
    const auto& d = ArrayChunk<Any>::desc();
    ASSERT_EQ(d.inlineArrayFieldCount, 1u);
    EXPECT_EQ(d.inlineArrayFields[0].elemAnyKindOffset,
              static_cast<int32_t>(offsetof(Any, kind)));
    EXPECT_EQ(d.inlineArrayFields[0].elemAnyPtrOffset,
              static_cast<int32_t>(offsetof(Any, v.p)));
}

// T30 —— Optional<Any>：int / string 各 GC 后 unwrap 正确；desc 走 anySlotOffsets
TEST(ReflectAnyRuntime, T30OptionalAnySurvivesGc) {
    auto* oi = make_optional<Any>(Any::of_int(&meta::kBuiltinInt, 7));
    ASSERT_TRUE(oi != nullptr);
    GcRootHandle<Optional<Any>*> hi(oi);
    gcChurn("t30-i64");
    EXPECT_TRUE(oi->unwrap().kind == Any::Kind::I64);
    EXPECT_EQ(oi->unwrap().as_int(), static_cast<int64_t>(7));

    // F64 分支（float 的位模式当指针会崩）
    auto* of_ = make_optional<Any>(Any::of_float(&meta::kBuiltinFloat, 1.5));
    ASSERT_TRUE(of_ != nullptr);
    GcRootHandle<Optional<Any>*> hf(of_);
    gcChurn("t30-f64");
    EXPECT_TRUE(of_->unwrap().kind == Any::Kind::F64);
    EXPECT_TRUE(of_->unwrap().as_float() == 1.5);

    auto* os = make_optional<Any>(Any::of_ptr(&meta::kBuiltinString, makeStr("t30-ptr")));
    ASSERT_TRUE(os != nullptr);
    GcRootHandle<Optional<Any>*> hs(os);
    gcChurn("t30-ptr");
    EXPECT_TRUE(os->unwrap().kind == Any::Kind::Ptr);
    ASSERT_TRUE(os->unwrap().as_ptr() != nullptr);
    EXPECT_EQ(std::string(os->unwrap().as_string()->view()), std::string("t30-ptr"));

    const auto& d = Optional<Any>::desc();
    EXPECT_EQ(d.anySlotCount, 1u);
    ASSERT_TRUE(d.anySlotOffsets != nullptr);
    EXPECT_EQ(d.anySlotOffsets[0],
              static_cast<size_t>(offsetof(Optional<Any>, value_)));
    EXPECT_EQ(d.ptrFieldCount, 0u);
}

// T31 —— 闭包捕获 Any：I64 / Ptr 各 GC 后调用闭包读回
TEST(ReflectAnyRuntime, T31ClosureCaptureAnySurvivesGc) {
    auto* ci = gc_alloc_callable<T31IntClosure>();
    GcRootHandle<T31IntClosure*> hi(ci);
    ci->cap_a = Any::of_int(&meta::kBuiltinInt, 42);
    gcChurn("t31-i64");
    EXPECT_EQ(ci->invoke(ci), static_cast<int64_t>(42));

    auto* cs = gc_alloc_callable<T31StrClosure>();
    GcRootHandle<T31StrClosure*> hs(cs);
    cs->cap_a = Any::of_ptr(&meta::kBuiltinString, makeStr("t31-ptr"));
    gcChurn("t31-ptr");
    ASSERT_TRUE(cs->invoke(cs) != nullptr);
    EXPECT_EQ(std::string(cs->invoke(cs)->view()), std::string("t31-ptr"));
}

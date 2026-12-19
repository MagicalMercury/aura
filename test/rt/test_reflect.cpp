// ============================================================
// test/rt/test_reflect.cpp — feature-21 Phase 5（P5-7）：reflect 运行期单测
//
// 覆盖（简报 §3.8）：B4' / B5' / B5b / B8'
//   B4'：invoke(Entry{0,0}) ⇒ 成功、asInt==7、type_ != nullptr
//   B5'：materialize==nullptr ⇒ TypeError
//   B5b：Method 条目 ⇒ TypeError（M6）
//   B8'：Any{nullptr,...} 进 invoke ⇒ TypeError（K6②）；Any{&kFakeInt,...} 正常
//
// ⚠️ 本 TU 提供元数据表的**强定义**（覆盖 P5-6 `runtime/builtin/reflect_tables.cpp`
//    的 weak 默认表；生成程序里由 CodeGen 发射强定义）。
// ============================================================
#include "builtin/reflect.h"
#include "builtin/error.h"
#include "gc/gc.h"
#include "framework/test_framework.h"

#include <cstdint>
#include <string>

// ── 元数据表强定义（模拟生成码；覆盖 reflect_tables.cpp 的 weak 默认）────────────
namespace aura_rt::meta {

namespace {
// 可物化符号的 fake 物化器：恒返回 int 7（Y8 允许的唯一结果 kind）
CallableErased g_ok;
CallableErased* matOk(const CallArg*) {
    g_ok.invokeErased = [](CallableErased*, const CallArg*, size_t) {
        CallArg r;
        r.kind = CallArg::Kind::I64;
        r.v.i = 7;
        return r;
    };
    return &g_ok;
}

// feature-21 P8（T14）：四类实参原样回传（记录 kind，供调用方断言分派）
CallableErased g_echo;
CallArg::Kind g_echoArgKind = CallArg::Kind::Nonev;
CallableErased* matEcho(const CallArg*) {
    g_echo.invokeErased = [](CallableErased*, const CallArg* a, size_t n) {
        if (n == 0) return CallArg::none();
        g_echoArgKind = a[0].kind;
        return a[0];
    };
    return &g_echo;
}

// feature-21 P8（T19）：F64 结果（returnType 有/无两种符号共用）
CallableErased g_f64;
CallableErased* matF64(const CallArg*) {
    g_f64.invokeErased = [](CallableErased*, const CallArg*, size_t) {
        return CallArg::of(1.5);
    };
    return &g_f64;
}
} // namespace

const SymbolInfo kSymbolTable[] = {
    // name    file       line kind                 owner params pCount ret    flags mat
    { "okFn",  "t.aura", 1u, SymbolKind::Fn,     nullptr, nullptr, 0u, nullptr, 0u, &matOk },   // [0]
    { "noMat", "t.aura", 2u, SymbolKind::Fn,     nullptr, nullptr, 0u, nullptr, 0u, nullptr },  // [1]
    { "T.m",   "t.aura", 3u, SymbolKind::Method, nullptr, nullptr, 0u, nullptr, 0u, &matOk },   // [2]
    // feature-21 P8（阶段 2）：T14 / T19 的夹具（追加在既有 3 行之后 ⇒ 旧索引不变）
    { "echo",   "t.aura", 4u, SymbolKind::Fn, nullptr, nullptr, 0u, nullptr,       0u, &matEcho },  // [3]
    { "retF64", "t.aura", 5u, SymbolKind::Fn, nullptr, nullptr, 0u, &kBuiltinFloat, 0u, &matF64 },  // [4]
    { "retNull","t.aura", 6u, SymbolKind::Fn, nullptr, nullptr, 0u, nullptr,       0u, &matF64 },   // [5]
};
const uint32_t kSymbolCount = 6;

// feature-21 P8（T16）：挂载字段（2 字段）——metadata() 的行序与 kAnnotFieldTable 同源
namespace {
const char* const kAnnotNames0[] = { "name", "value" };
const char* const kAnnotValues0[] = { "x", "y" };
} // namespace
const AnnotEntry kAnnotTable[] = {
    { 0u, 0u, "Anno", kAnnotNames0, kAnnotValues0, 2u }
};
const uint32_t kAnnotCount = 1;

} // namespace aura_rt::meta

using namespace aura_rt;
using namespace aura_rt::reflect;

namespace {

// 5b 的 Any 只承载 int；这里给 invoke 结果一个可比较的静态类型身份
const meta::TypeInfo kFakeInt = {
    "int", static_cast<uint32_t>(meta::TypeKindBits::Prim),
    nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u
};   // 11 字段（feature-24 批 7 / D5 末位 index）

// 捕获 TypeError 文案；非 TypeError（或其他异常）⇒ 返回 false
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

} // namespace

// ── B4'：invoke 成功路径 ────────────────────────────────────────────────
TEST(ReflectRuntime, InvokeSuccessfulIntReturn) {
    Array<Any>* args = Array<Any>::make(0);
    ASSERT_TRUE(args != nullptr);
    GcRootHandle<Array<Any>*> h(args);
    args->append(Any::of_int(&kFakeInt, 7));
    ASSERT_EQ(args->length, 1);

    const Any r = invoke(Entry{0u, 0u}, args);
    EXPECT_EQ(r.as_int(), static_cast<int64_t>(7));
    EXPECT_TRUE(r.type_ != nullptr);
    EXPECT_TRUE(r.type_ == &kFakeInt || r.type_->name != nullptr);   // K6③：可推断具体类型
}

// ── B5'：materialize == nullptr ⇒ TypeError ─────────────────────────────
TEST(ReflectRuntime, InvokeNonMaterializableThrows) {
    Array<Any>* args = Array<Any>::make(0);
    ASSERT_TRUE(args != nullptr);
    GcRootHandle<Array<Any>*> h(args);
    args->append(Any::of_int(&kFakeInt, 7));

    std::string msg;
    EXPECT_TRUE(catchTypeError([&] { invoke(Entry{0u, 1u}, args); }, msg));
    EXPECT_CONTAINS(msg, "reflect.invoke: symbol is not materializable");
}

// ── B5b：Method 条目 ⇒ M6 显式拒绝 ─────────────────────────────────────
TEST(ReflectRuntime, InvokeMethodEntryNeedsReceiver) {
    Array<Any>* args = Array<Any>::make(0);
    ASSERT_TRUE(args != nullptr);
    GcRootHandle<Array<Any>*> h(args);
    args->append(Any::of_int(&kFakeInt, 7));

    std::string msg;
    EXPECT_TRUE(catchTypeError([&] { invoke(Entry{0u, 2u}, args); }, msg));
    EXPECT_CONTAINS(msg, "reflect.invoke: method entries need a receiver (not supported in 5b)");
}

// ── B8'：Any 未知类型（K6②）拒绝；合法 Any 正常 ────────────────────────
TEST(ReflectRuntime, InvokeRejectsAnyWithoutKnownType) {
    Array<Any>* bad = Array<Any>::make(0);
    ASSERT_TRUE(bad != nullptr);
    GcRootHandle<Array<Any>*> hbad(bad);
    bad->append(Any::of_int(nullptr, 7));

    std::string msg;
    EXPECT_TRUE(catchTypeError([&] { invoke(Entry{0u, 0u}, bad); }, msg));
    EXPECT_CONTAINS(msg, "reflect.invoke: Any without a known type is forbidden");

    // 同一入口，换成合法 type_ ⇒ 正常返回（证明拒绝来自 K6② 而非 entry 判定）
    Array<Any>* good = Array<Any>::make(0);
    ASSERT_TRUE(good != nullptr);
    GcRootHandle<Array<Any>*> hgood(good);
    good->append(Any::of_int(&kFakeInt, 7));
    const Any r = invoke(Entry{0u, 0u}, good);
    EXPECT_EQ(r.as_int(), static_cast<int64_t>(7));
    EXPECT_TRUE(r.type_ != nullptr);
}

// ── 批 F（F1 / CT_R3 §8.9）：call 调顶层自由函数 ───────────────────────────
// 病因：自由函数在符号表是**裸名**（std::string("okFn")，kind=Fn、owner=nullptr），而
// `call` 只按 `owner + "." + member` 精确匹配 ⇒ reflect.call("", "target", ...) 报
// `symbol not found: .target`。修法：精确匹配未命中后，owner 为空串（或 "main"）时按裸名
// 匹配自由函数（kind==Fn && owner==nullptr）；非空非 main 的 owner 仍不得裸名匹配。
TEST(ReflectRuntime, CallFreeFunctionBareName) {
    Array<Any>* args = Array<Any>::make(0);
    ASSERT_TRUE(args != nullptr);
    GcRootHandle<Array<Any>*> h(args);
    GcString* emptyOwner = GcString::make("");
    GcRootHandle<GcString*> hEmpty(emptyOwner);
    GcString* mainOwner = GcString::make("main");
    GcRootHandle<GcString*> hMain(mainOwner);
    GcString* okName = GcString::make("okFn");
    GcRootHandle<GcString*> hOk(okName);

    const Any r1 = call(emptyOwner, okName, args);
    EXPECT_EQ(r1.as_int(), static_cast<int64_t>(7));
    const Any r2 = call(mainOwner, okName, args);
    EXPECT_EQ(r2.as_int(), static_cast<int64_t>(7));

    // 非空且非 "main" 的 owner 不得按裸名匹配（仍 symbol not found）
    GcString* other = GcString::make("Other");
    GcRootHandle<GcString*> hOther(other);
    std::string msg;
    EXPECT_TRUE(catchTypeError([&] { call(other, okName, args); }, msg));
    EXPECT_CONTAINS(msg, "reflect.call: symbol not found: Other.okFn");
}

// 方法精确匹配（owner.member）优先于裸名回退：call("T","m") 仍命中 "T.m"（Method 条目），
// 由 invoke 的 Method 分支报缺接收者 —— 证明精确匹配路径未被新判据取代。
TEST(ReflectRuntime, CallMethodExactMatchStillFirst) {
    Array<Any>* args = Array<Any>::make(0);
    ASSERT_TRUE(args != nullptr);
    GcRootHandle<Array<Any>*> h(args);
    GcString* owner = GcString::make("T");
    GcRootHandle<GcString*> hOwner(owner);
    GcString* member = GcString::make("m");
    GcRootHandle<GcString*> hMember(member);
    std::string msg;
    EXPECT_TRUE(catchTypeError([&] { call(owner, member, args); }, msg));
    EXPECT_CONTAINS(msg, "reflect.invoke: method entries need a receiver (not supported in 5b)");
}


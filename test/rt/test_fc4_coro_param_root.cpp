// ============================================================
// test/rt/test_fc4_coro_param_root.cpp — FC4-1a（N-01 根因 B）正控单测
//
// 缺陷（B）：spawn 协程帧形参（GC 指针）在首次 resume 进入函数体后才由生成代码
//   `_rf_N.add((GcObject**)&param)` 登记根（src/CodeGen/StmtSpawn.cpp:176-179）；
//   任务在事件循环队列中延迟首次 resume 期间，另一协程 gc_force() compact 搬走对象
//   ⇒ 帧内形参副本仍是旧地址（x_g2/p8 0xC0000005）。
// 修法（runtime/task.h）：task<void>/task<T>::promise_type 的模板构造函数在
//   initial_suspend 之前收到帧内形参副本的 lvalue 引用 ⇒ 登记进 paramRoots_（RootFrame）。
//
// 本文件以「创建协程后不 resume → GC compact 搬移对象 → 再 resume」正控序列验证：
//   ① GC 指针形参（Channel<int>*、record 指针）：compact 更新帧内形参槽且可用；
//   ② 接口视图形参（self）：compact 后 self 指向新地址、方法仍可用；
//   ③ Any 形参（v.p）：compact 后 v.p 指向新地址且内容可读；
//   ④ 非 GC 形参（Io&/int/double/bool）不 engage paramRoots_（零 RootFrame 开销）、
//      0 参协程走默认构造正常；
//   ⑤ task<T>（非 void）同形工作；
//   ⑥ 帧销毁后根注销：弱引用在下一轮 GC 被清空（无残留根）。
// ============================================================
#include "task.h"
#include "builtin/channel.h"
#include "builtin/io.h"
#include "builtin/reflect.h"
#include "builtin/string.h"
#include "framework/test_framework.h"

#include <cstddef>
#include <cstdint>
#include <string>

using namespace aura_rt;

namespace {

// 与 test/rt/test_enum_gc.cpp 同口径：gc_force_major() 取得「全进程 TLAB 已 flush」
// 的静止窗口，再直接 compact(All) 把全部存活小页对象搬到新页；调用方在 compact
// 调用前后各取一次槽值，断言地址不同（搬运确实发生）。
void settleForCompact() {
    gc_force_major();
}
void compactAllNow() {
    GcHeap::instance().compact(GcHeap::CompactScope::All);
}

// ---- 测试用 record（含一个 GcString* 字段）----
struct TestRec : GcObject {
    GcString* name = nullptr;
    int32_t   v    = 0;
    static const TypeDescriptor _desc;
};
const size_t kTestRecPtrOffsets[] = { offsetof(TestRec, name) };
const TypeDescriptor TestRec::_desc = {
    sizeof(TestRec), 1, kTestRecPtrOffsets, 0, nullptr, 0, nullptr, nullptr, nullptr
};

// ---- 测试用接口视图（生成视图形态：方法指针 + GcObject* self）----
struct ShapeRec : GcObject {
    int32_t s = 0;
    static const TypeDescriptor _desc;
};
// ShapeRec 无 GC 指针字段 ⇒ 仅需 size 的正确 desc
const TypeDescriptor ShapeRec::_desc = {
    sizeof(ShapeRec), 0, nullptr, 0, nullptr, 0, nullptr, nullptr, nullptr
};
int32_t shapeArea(GcObject* self) {
    const auto* r = static_cast<const ShapeRec*>(self);
    return r->s * r->s;
}
struct TestShapeView {
    int32_t (*area)(GcObject* self);
    GcObject* self;
};

// ============================================================
// ① 观察变量 + 协程（混入非可根化形参 Io&/int，验证只登记可根化槽）
// ============================================================
bool          g_chRan = false;
Channel<int>* g_chSeen = nullptr;
GcObject**    g_chBodySlot = nullptr;
int32_t       g_chRecv = -1;

task<void> coroTakeChannel(Io& io, Channel<int>* ch, int32_t n) {
    (void)io;
    g_chRan = true;
    g_chBodySlot = reinterpret_cast<GcObject**>(&ch);   // 帧内形参副本地址
    g_chSeen = ch;
    auto s = ch->send(n);
    (void)s.await_ready();
    auto r = ch->receive();
    (void)r.await_ready();
    Optional<int>* o = r.await_resume();
    g_chRecv = (o != nullptr && !o->is_none()) ? o->unwrap() : -1;
    co_return;
}

// ============================================================
// ② record 指针形参
// ============================================================
bool        g_recRan = false;
TestRec*    g_recSeen = nullptr;
GcObject**  g_recBodySlot = nullptr;

task<void> coroTakeRecord(TestRec* p) {
    g_recRan = true;
    g_recBodySlot = reinterpret_cast<GcObject**>(&p);
    g_recSeen = p;
    co_return;
}

// ============================================================
// ③ 接口视图形参
// ============================================================
bool        g_viewRan = false;
GcObject*   g_viewSelfSeen = nullptr;
GcObject**  g_viewBodySlot = nullptr;
int32_t     g_viewArea = -1;

task<void> coroTakeView(TestShapeView v) {
    g_viewRan = true;
    g_viewBodySlot = reinterpret_cast<GcObject**>(&v.self);
    g_viewSelfSeen = v.self;
    g_viewArea = v.area ? v.area(v.self) : -1;
    co_return;
}

// ============================================================
// ④ Any 形参
// ============================================================
bool                  g_anyRan = false;
GcObject*             g_anyPtrSeen = nullptr;
GcObject**            g_anyBodySlot = nullptr;

task<void> coroTakeAny(reflect::Any a) {
    g_anyRan = true;
    g_anyBodySlot = reinterpret_cast<GcObject**>(&a.v.p);
    g_anyPtrSeen = a.v.p;
    co_return;
}

// ============================================================
// ⑤ 非 GC 形参 / 0 参协程
// ============================================================
bool g_plainRan = false;
bool g_zeroRan = false;

task<void> coroPlain(Io& io, int32_t x, double y, bool b) {
    (void)io; (void)y; (void)b;
    g_plainRan = (x == 5);
    co_return;
}
task<void> coroNoParams() {
    g_zeroRan = true;
    co_return;
}

// ============================================================
// ⑥ task<T>（非 void）GC 指针形参
// ============================================================
bool          g_tvalRan = false;
Channel<int>* g_tvalSeen = nullptr;

task<int32_t> coroReturnVal(Channel<int>* ch) {
    g_tvalRan = true;
    g_tvalSeen = ch;
    co_return 7;
}

} // namespace

// ============================================================
// ① Channel<int>* 形参：创建后不 resume → compact → resume
// ============================================================
TEST(Fc4CoroParamRoot, GcPointerParamChannelUpdatedBeforeFirstResume) {
    Channel<int>* raw = make_channel<int>(2);
    ASSERT_TRUE(raw != nullptr);
    GcWeakHandle<Channel<int>> weak(raw);   // 观察新地址 + 验证销毁后无残留根

    Io io;
    task<void> t = coroTakeChannel(io, raw, 77);
    auto& pr = t.handle().promise();
    ASSERT_TRUE(pr.paramRoots_.has_value());     // 有可根化形参 ⇒ engage RootFrame
    ASSERT_EQ(pr.paramRoots_->count(), 1u);      // 只登记 Channel<int>*（Io&/int 跳过）
    GcObject* oldAddr = *pr.paramRoots_->slot(0);
    ASSERT_TRUE(oldAddr == static_cast<GcObject*>(raw));
    EXPECT_FALSE(t.handle().done());
    EXPECT_FALSE(g_chRan);                       // 尚未 resume（body 未执行）

    settleForCompact();
    GcObject* preCompact = *pr.paramRoots_->slot(0);   // 静止窗后、直接 compact 前（避免两次搬运回到旧页）
    compactAllNow();                             // 搬移
    GcObject* newAddr = *pr.paramRoots_->slot(0);
    ASSERT_TRUE(newAddr != nullptr);
    EXPECT_NE(newAddr, preCompact);              // ★ compact 确实搬移
    ASSERT_TRUE(weak.valid());
    EXPECT_EQ(newAddr, static_cast<GcObject*>(weak.get()));   // 帧内形参槽 = 新地址

    t.handle().resume();                         // 进入 body：帧内 ch 已是新地址
    EXPECT_TRUE(t.handle().done());
    EXPECT_TRUE(g_chRan);
    EXPECT_EQ(g_chBodySlot, pr.paramRoots_->slot(0));   // promise ctor 的 &arg == body 内 &ch
    EXPECT_EQ(static_cast<GcObject*>(g_chSeen), newAddr);
    EXPECT_EQ(g_chRecv, 77);                     // channel 经新地址可用

    t = task<void>();                            // 销毁帧 ⇒ paramRoots_ 析构摘链
    gc_force_major();                            // 无根 ⇒ 回收
    EXPECT_FALSE(weak.valid());                  // ★ 无残留根
}

// ============================================================
// ② record 指针形参：字段（含 GcString*）随 compact 更新
// ============================================================
TEST(Fc4CoroParamRoot, GcPointerParamRecordUpdatedBeforeFirstResume) {
    TestRec* raw = gc_tryAlloc<TestRec>(&TestRec::_desc);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<TestRec*> hold(raw, GcRootScope::Global);   // 写字段期间保活
    GcRootHandle<GcString*> nameH(GcString::make("rec-param-name"), GcRootScope::Global);
    hold.get()->name = nameH.get();
    hold.get()->v = 123;

    task<void> t = coroTakeRecord(hold.get());
    auto& pr = t.handle().promise();
    ASSERT_TRUE(pr.paramRoots_.has_value());
    ASSERT_EQ(pr.paramRoots_->count(), 1u);
    ASSERT_TRUE(*pr.paramRoots_->slot(0) == static_cast<GcObject*>(hold.get()));

    settleForCompact();
    GcObject* preCompact = *pr.paramRoots_->slot(0);
    compactAllNow();
    GcObject* newAddr = *pr.paramRoots_->slot(0);
    EXPECT_NE(newAddr, preCompact);              // ★ compact 搬移
    EXPECT_EQ(newAddr, static_cast<GcObject*>(hold.get()));

    t.handle().resume();
    EXPECT_TRUE(t.handle().done());
    EXPECT_TRUE(g_recRan);
    EXPECT_EQ(g_recBodySlot, pr.paramRoots_->slot(0));
    EXPECT_EQ(static_cast<GcObject*>(g_recSeen), newAddr);
    ASSERT_TRUE(g_recSeen->name != nullptr);
    EXPECT_EQ(std::string(g_recSeen->name->view()), std::string("rec-param-name"));
    EXPECT_EQ(g_recSeen->v, 123);
}

// ============================================================
// ③ 接口视图形参：self 槽被登记、compact 后指向新 record、方法可调用
// ============================================================
TEST(Fc4CoroParamRoot, IfaceViewParamSelfUpdatedBeforeFirstResume) {
    ShapeRec* rec = gc_tryAlloc<ShapeRec>(&ShapeRec::_desc);
    ASSERT_TRUE(rec != nullptr);
    rec->s = 7;
    GcWeakHandle<ShapeRec> weak(rec);

    TestShapeView v{ &shapeArea, static_cast<GcObject*>(rec) };
    task<void> t = coroTakeView(v);
    auto& pr = t.handle().promise();
    ASSERT_TRUE(pr.paramRoots_.has_value());
    ASSERT_EQ(pr.paramRoots_->count(), 1u);     // 视图只登记 &arg.self 一个槽
    GcObject* oldAddr = *pr.paramRoots_->slot(0);
    ASSERT_TRUE(oldAddr == static_cast<GcObject*>(rec));

    settleForCompact();
    GcObject* preCompact = *pr.paramRoots_->slot(0);
    compactAllNow();
    GcObject* newAddr = *pr.paramRoots_->slot(0);
    EXPECT_NE(newAddr, preCompact);              // ★ compact 搬移 + self 槽更新
    ASSERT_TRUE(weak.valid());
    EXPECT_EQ(newAddr, static_cast<GcObject*>(weak.get()));

    t.handle().resume();
    EXPECT_TRUE(t.handle().done());
    EXPECT_TRUE(g_viewRan);
    EXPECT_EQ(g_viewBodySlot, pr.paramRoots_->slot(0));   // &arg.self == body 内 &v.self
    EXPECT_EQ(g_viewSelfSeen, newAddr);
    EXPECT_EQ(g_viewArea, 49);                   // 7*7，经新 self 调方法

    t = task<void>();
    gc_force_major();
    EXPECT_FALSE(weak.valid());                  // ★ 帧销毁后无残留根
}

// ============================================================
// ④ Any 形参：v.p 槽被登记、compact 后指向新对象
// ============================================================
TEST(Fc4CoroParamRoot, AnyParamPtrUpdatedBeforeFirstResume) {
    GcString* payload = GcString::make("any-param-payload");
    ASSERT_TRUE(payload != nullptr);
    GcWeakHandle<GcString> weak(payload);

    reflect::Any a;
    a.type_ = nullptr;
    a.kind = reflect::Any::Kind::Ptr;
    a.v.p = static_cast<GcObject*>(payload);

    task<void> t = coroTakeAny(a);
    auto& pr = t.handle().promise();
    ASSERT_TRUE(pr.paramRoots_.has_value());
    ASSERT_EQ(pr.paramRoots_->count(), 1u);     // Any 只登记 &arg.v.p 一个槽
    GcObject* oldAddr = *pr.paramRoots_->slot(0);
    ASSERT_TRUE(oldAddr == static_cast<GcObject*>(payload));

    settleForCompact();
    GcObject* preCompact = *pr.paramRoots_->slot(0);
    compactAllNow();
    GcObject* newAddr = *pr.paramRoots_->slot(0);
    EXPECT_NE(newAddr, preCompact);              // ★ compact 搬移 + v.p 槽更新
    ASSERT_TRUE(weak.valid());
    EXPECT_EQ(newAddr, static_cast<GcObject*>(weak.get()));

    t.handle().resume();
    EXPECT_TRUE(t.handle().done());
    EXPECT_TRUE(g_anyRan);
    EXPECT_EQ(g_anyBodySlot, pr.paramRoots_->slot(0));    // &arg.v.p == body 内 &a.v.p
    EXPECT_EQ(g_anyPtrSeen, newAddr);
    ASSERT_TRUE(g_anyPtrSeen != nullptr);
    EXPECT_EQ(std::string(static_cast<GcString*>(g_anyPtrSeen)->view()),
              std::string("any-param-payload"));

    t = task<void>();
    gc_force_major();
    EXPECT_FALSE(weak.valid());                  // ★ 帧销毁后无残留根
}

// ============================================================
// ⑤ 非 GC 形参协程不 engage paramRoots_（零 RootFrame 开销）；0 参走默认构造
// ============================================================
TEST(Fc4CoroParamRoot, NonGcParamsDoNotEngageAndZeroParamsWork) {
    Io io;
    {
        task<void> t = coroPlain(io, 5, 1.5, true);
        EXPECT_FALSE(t.handle().promise().paramRoots_.has_value());
        t.handle().resume();
        EXPECT_TRUE(t.handle().done());
        EXPECT_TRUE(g_plainRan);
    }
    {
        task<void> t = coroNoParams();
        EXPECT_FALSE(t.handle().promise().paramRoots_.has_value());
        t.handle().resume();
        EXPECT_TRUE(t.handle().done());
        EXPECT_TRUE(g_zeroRan);
    }
}

// ============================================================
// ⑥ task<T>（非 void）：promise_type 模板构造同样登记形参根
// ============================================================
TEST(Fc4CoroParamRoot, TaskValuePromiseRegistersGcParamBeforeFirstResume) {
    Channel<int>* raw = make_channel<int>(1);
    ASSERT_TRUE(raw != nullptr);
    GcRootHandle<Channel<int>*> hold(raw, GcRootScope::Global);

    task<int32_t> t = coroReturnVal(raw);
    auto& pr = t.handle().promise();
    ASSERT_TRUE(pr.paramRoots_.has_value());
    ASSERT_EQ(pr.paramRoots_->count(), 1u);
    ASSERT_TRUE(*pr.paramRoots_->slot(0) == static_cast<GcObject*>(raw));

    settleForCompact();
    GcObject* preCompact = *pr.paramRoots_->slot(0);
    compactAllNow();
    GcObject* newAddr = *pr.paramRoots_->slot(0);
    EXPECT_NE(newAddr, preCompact);              // ★ compact 搬移 + 形参槽更新
    EXPECT_EQ(newAddr, static_cast<GcObject*>(hold.get()));

    t.handle().resume();
    EXPECT_TRUE(t.handle().done());
    EXPECT_TRUE(g_tvalRan);
    EXPECT_EQ(static_cast<GcObject*>(g_tvalSeen), newAddr);
    EXPECT_EQ(t.handle().promise().value_, 7);   // value_ 初始化/return_value 语义不变
}

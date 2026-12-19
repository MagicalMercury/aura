// ============================================================
// test/compile_time/test_reflect_any.cpp — feature-21 Phase 8 · 阶段 2（B2）编译期用例
//
// 权威：change.md §3.3 T11 / T12 / T15b / T20b；
//       语义真源：plan/reflect-any-design.md v3 §1（A1–A4）与 §4.1（GC）。
//
// 通道（change.md §3.0）：
//   · T11/T12 → C（analyzeSource + compileSource）
//   · T15b    → 产物断言（compileSource + MetaCollector；与 test_reflect_enum.cpp 同款 genWithMeta）
//   · T20b    → A（runMetaPipeline，与 test_reflect_enum.cpp 同款）
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "CodeGen/MetaCollect.h"
#include "CodeGen/MetaEmit.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "CompileTime/TypeIndex.h"
#include "Module/CompilationDriver.h"
#include "Sema/SemAnalyzer.h"

#include <string>
#include <vector>

using namespace Aura;
using namespace aura_test;

namespace {

constexpr const char* kModule = "a.aura";

std::string allErrorsOf(const DiagnosticEngine& diag) {
    std::string all;
    for (auto& m : diag.errorMessages()) all += m + " | ";
    return all.empty() ? std::string("(no diagnostics)") : all;
}

#define EXPECT_DIAG_CONTAINS(diag, sub)                                       \
    do {                                                                     \
        if (!aura_test::hasErrorContaining((diag), (sub))) {                  \
            aura_test::fail(__FILE__, __LINE__,                              \
                std::string("missing substring \"") + (sub) + "\" in: " +     \
                    allErrorsOf(diag));                                      \
        }                                                                    \
    } while (0)

// change.md §3.0 通道 A（与 test_reflect_enum.cpp:61-105 同款）
bool runMetaPipeline(const std::string& src, DiagnosticEngine& diag) {
    auto prog = parseSource(src, diag);
    if (!prog) return false;
    {
        ModuleManager mgr(diag);
        CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*prog, kModule, mgr)) return false;
    }
    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls），三索引 setContext。
    meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kModule, *prog);
    ct::DeclIndex index;
    ct::TypeIndex typeIndex;
    ct::MetaRegistry reg;
    bindCtIndexes(xmod, index, typeIndex, reg);
    index.addModule(kModule, *prog);
    typeIndex.addModule(kModule, *prog);
    ct::MountTable mounts;
    {
        std::vector<std::string> errors;
        reg.addModule(kModule, *prog, errors);
        for (const auto& e : errors) diag.error(0, 0, e);
        if (!errors.empty()) return false;
    }
    ct::EvalPass meta(diag, index, kModule);
    meta.setMetaDeps(&reg, &mounts);
    meta.setTypeIndex(&typeIndex);
    if (!meta.runMetadata(*prog)) return false;
    // feature-24 批 8（C2）：`by #f` 谓词后置（A+B 之后、Annotate/C/Sema 之前）。
    if (!meta.evaluatePredicatesForModule(kModule)) return false;
    ct::EvalPass expr(diag, index, kModule);
    expr.setMetaDeps(&reg, &mounts);
    expr.setTypeIndex(&typeIndex);
    if (!expr.runExpressions(*prog)) return false;
    SemAnalyzer sema(diag);
    sema.setMetaContext(&reg, &mounts, kModule);
    return sema.analyze(*prog);
}

// 产物驱动：parse → Sema → CodeGen + MetaCollector（Inline 模式；与 test_reflect_enum.cpp 同款）
struct MetaGenOut {
    Aura::CompileUnit unit;
    bool              ok = false;
};

MetaGenOut genWithMeta(const std::string& src, const std::string& sourcePath) {
    MetaGenOut out;
    DiagnosticEngine diag;
    auto prog = parseSource(src, diag);
    if (!prog) return out;
    ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    loadImportedBuiltins(mgr, *prog);
    SemAnalyzer sema(diag);
    (void)sema.analyze(*prog);
    if (diag.hasErrors()) return out;

    MetaCollector collector(sourcePath, "main", sourcePath);
    CodeGenConfig cfg;
    cfg.metaMode = CodeGenConfig::MetaMode::Inline;
    cfg.reflectUsed = true;
    CodeGenerator cg(diag);
    // feature-24 批 4：GenerateOptions + 单文件 self summary（统一 helper）
    out.unit = generateSingleFile(sema, *prog, cg, diag, "main", {}, "", cfg, sourcePath,
                                  MetadataSink::collect(collector));
    out.ok = !diag.hasErrors();
    return out;
}

} // namespace

// ============================================================
// T11 —— `[2, "d"]` 推断为联合 `int|string`（A3 允许）
// 断言：EXPECT_NO_ERRORS；产物含 `aura_rt::Array<aura_rt::Variant<int32_t, aura_rt::GcString*>*>*`。
//
// ⚠️ 与 change.md 的偏差（实测裁定）：文档写的产物串是
//    `Array<Variant<int32_t, GcString*>>*`（元素是 Variant **值**），但 mapSemType 对
//    「含堆联合」一律生成 `Variant<...>*`（指针，GC 追踪需要）⇒ 实际元素类型是
//    `Variant<...>*`，Array 的外层再带一个 `*`。此处按**实际语义**断言（多一个内层 `*`）。
// ============================================================
TEST(Phase8AnySema, T11ListOfAnyInfersUnion) {
    const std::string src = "fun f() { let a: [Any] = [2, \"d\"] }";
    DiagnosticEngine diag;
    auto prog = analyzeSource(src, diag);
    EXPECT_TRUE(prog != nullptr);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));

    DiagnosticEngine cgDiag;
    const CompileUnit unit = compileSource(src, cgDiag);
    EXPECT_FALSE(cgDiag.hasErrors());
    if (cgDiag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(cgDiag));
    EXPECT_CONTAINS(unit.impl, "aura_rt::Array<aura_rt::Variant<int32_t, aura_rt::GcString*>*>*");
    EXPECT_CONTAINS(unit.impl, "aura_rt::Variant<int32_t, aura_rt::GcString*>");
}

// ============================================================
// T12 —— `let a: Any = 5; a = "s"` 编译错（A3 禁止）
// 断言：文案含 `cannot assign 'string' to 'Any<int>'`。
// ⚠️ 实际诊断前缀是 `assignment type mismatch: `（ExprInferMisc.cpp:264-267）；
//    change.md §7.6 的 `cannot assign ...` 是同一句的后半段 ⇒ 以子串断言（唯一真源 = 代码）。
// ============================================================
TEST(Phase8AnySema, T12AnyFreezeRejectsReassign) {
    DiagnosticEngine diag;
    (void)analyzeSource("fun f() { let a: Any = 5  a = \"s\" }", diag);
    EXPECT_DIAG_CONTAINS(diag, "cannot assign 'string' to 'Any<int>'");
}

// ============================================================
// T15b —— 泛型实例 `Pair<int,string>` 的容器条目 `fields` / `typeParams` 非空（D10）
// 断言：`kContainerTypeTable` 含 "Pair<int, string>"；fieldCount == 2；
//       typeParams == {&kBuiltinInt, &kBuiltinString}；kTypeTable 的 Pair 行声明级全 0。
// ============================================================
TEST(Phase8AnySema, T15bGenericInstanceContainerRow) {
    auto r = genWithMeta(
        "type Pair<A, B> = { first: A, second: B }\n"
        "fun f(p: Pair<int, string>) { let a: Any = p }\n",
        "probe.aura");
    ASSERT_TRUE(r.ok);

    // 容器行存在，名字是 Aura 名（不是 C++ 名）
    EXPECT_CONTAINS(r.unit.metaImpl, "kContainerTypeTable[] = {");
    EXPECT_CONTAINS(r.unit.metaImpl, "\"Pair<int, string>\"");
    // fields = 实例化 offsetof（`__builtin_offsetof`：模板实参的逗号不能被 offsetof 宏拆开）
    EXPECT_CONTAINS(r.unit.metaImpl, "\"first\", &kBuiltinInt, static_cast<uint32_t>(__builtin_offsetof(");
    EXPECT_CONTAINS(r.unit.metaImpl, "\"second\", &kBuiltinString");
    EXPECT_CONTAINS(r.unit.metaImpl, "kFieldTable + 0, 2");
    // typeParams = {&kBuiltinInt, &kBuiltinString}
    EXPECT_CONTAINS(r.unit.metaImpl, "kContainerParams_0[] = { &kBuiltinInt, &kBuiltinString }");
    // 声明级 Pair 行：fields/methods/typeParams 全 0
    EXPECT_CONTAINS(r.unit.metaImpl, "\"Pair\", static_cast<uint32_t>(TypeKindBits::Record),"
                                     " nullptr, nullptr, 0, nullptr, 0, nullptr, 0");
}

// ============================================================
// T20b —— 编译期 `#reflect.Type.id()/fields()/methods()`（F32）
// 断言：EXPECT_NO_ERRORS。
// ⚠️ 与 change.md 的偏差：文档把 `#H{}` 放在末尾（无后继声明），实测报
//    `metadata construct must be followed by a declaration`（阶段 0 的 T4 已登记同款）
//    ⇒ `#H{}` 后补一个同样满足谓词的 `type Q`（谓词硬编码 `#Point`，对任意 type 目标恒真）。
// ============================================================
TEST(Phase8AnySema, T20bCompileTimeTypeMembers) {
    DiagnosticEngine diag;
    const bool ok = runMetaPipeline(
        "type Point = { x: int, y: int }\n"
        "fun (self Point) move() { }\n"
        "#fun ok(t: #reflect.Target) -> bool {\n"
        "    let ty = #reflect.type(#Point)\n"
        "    return ty.id() > 0 and ty.fields().len() == 2 and ty.methods().len() == 1\n"
        "}\n"
        "#type H #where { type : by #ok } = { }\n"
        "#H{}\n"
        "type Q = { x: int, y: int }\n"
        "fun (self Q) move() { }\n",
        diag);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(diag.hasErrors());
    if (!ok) aura_test::fail(__FILE__, __LINE__, "diag: " + allErrorsOf(diag));
}

// ============================================================
// T21 / T22 —— `Any` 形参的**实参位装箱**产物（阶段 2 补批 s2-fix1，change.md §2.8 ①）
//
// 缺口（补批前实测）：`fun take(x: Any)` 的形参 C++ 类型已是 `aura_rt::reflect::Any`
//（fnParamCppTypes_ 在 A 遍注册），但 genParamBoxing 只认 Optional/Variant ⇒ 调用点
// `take(5)` 直传裸 `5`，g++ 报 `could not convert '5' from 'int' to 'aura_rt::reflect::Any'`。
// 补批后：形参位 == 标量 Any ⇒ 复用 genAnyBoxing（P0-8 唯一登记点 + typeInfoOf 通道）。
// 断言口径 = **产物文本**（compileSource 不跑 g++，故此处只看生成码）。
// ============================================================
TEST(Phase8AnySema, T21AnyParamArgBoxingIntChannel) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "fun take(x: Any) { let y = x }\n"
        "fun f() { take(5) }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    // int → I64 通道，类型名键 = Aura 名 "int"（typeInfoOf 的运行期查找键）
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf(\"int\"), 5)");
    // 形参侧：Any 值传递 + `_any_p_x` 根（GC 根红线不许动的既有形态，此处顺带锁死）
    EXPECT_CONTAINS(unit.impl, "aura_rt::GcRootHandle<aura_rt::GcObject*> _any_p_x(x.v.p)");
}

TEST(Phase8AnySema, T22AnyParamArgBoxingPtrChannel) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "fun take(x: Any) { let y = x }\n"
        "fun f() { take(\"s\") }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    // string → Ptr 通道（GcObject* 静态转换 + typeInfoOf("string")）
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::reflect::Any::of_ptr(aura_rt::reflect::typeInfoOf(\"string\")");
    EXPECT_CONTAINS(unit.impl, "static_cast<aura_rt::GcObject*>(");
}

// ============================================================
// T23 —— `[Any]` 形参位的列表字面量元素装箱（阶段 2 补批 s2-fix1 T3）
// 断言：`take_list([1, 2])` 的产物是 `Array<Any>` + 逐元素 of_int（不是 Array<int>）。
// 补批前实测：`Array<int32_t>*` 直传 `Array<aura_rt::reflect::Any>*` 形参 ⇒ g++ 报
// `cannot convert 'aura_rt::Array<int>*' to 'aura_rt::Array<aura_rt::reflect::Any>*'`。
// ⚠️ `let a: [Any] = [1, 2]` 仍走 A1（声明点替换成 Array<int>，零成本）——T11 的
//    Variant 产物断言不受影响（本用例刻意不覆盖那条路径）。
// ============================================================
TEST(Phase8AnySema, T23AnyListParamElemBoxing) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "fun take_list(xs: [Any]) { let n = xs.len() }\n"
        "fun f() { take_list([1, 2]) }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    EXPECT_CONTAINS(unit.impl, "aura_rt::Array<aura_rt::reflect::Any>::make(2)");
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf(\"int\"), 1)");
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf(\"int\"), 2)");
    // feature-15 S7-B4（G2 点 #15/#16）：Any 列表 IIFE 的本体与元素根的根化改走帧槽。
    //   锚定实际产物变量：`_ae1_0/_ae1_1` 是元素 Any 值，槽指向其 `v.p`（GC 指针字段）。
    EXPECT_CONTAINS(unit.impl, ".add((aura_rt::GcObject**)&_raw);");            // #15 列表本体
    EXPECT_CONTAINS(unit.impl, ".add((aura_rt::GcObject**)&_ae1_0.v.p);");      // #16 元素 0
    EXPECT_CONTAINS(unit.impl, ".add((aura_rt::GcObject**)&_ae1_1.v.p);");      // #16 元素 1
    EXPECT_CONTAINS(unit.impl, "_raw->append(_ae1_0);");                        // 消费点用裸名
    // 反向：旧句柄形态（`_alist_N` / `_aerN_M`）必须已消失 —— 退回旧实现即红
    EXPECT_NOT_CONTAINS(unit.impl, "_alist_1.get()");
    EXPECT_NOT_CONTAINS(unit.impl, "GcRootHandle<aura_rt::GcObject*> _aer");
    EXPECT_NOT_CONTAINS(unit.impl, "GcRootHandle<decltype(_raw)> _alist_");
}

// ============================================================
// T24 —— 记录字面量 `Any` 字段装箱（阶段 2 补批 2，T1 / 缺口 A）
// 补批前实测：`type ABox = { a: Any }` + `{ a = 5 }` ⇒ g++
//   `no match for 'operator=' (operand types are 'Any' and 'int')`
//   （旧产物 `ab.get()->a = _fh_0_a.get();`，对 int 值包了 GcRootHandle）。
// 修复：genRecordFieldValue 对 Any 字段走 genAnyBoxing（P0-8 唯一通道），
//   outViewValue 置 true 让调用方跳过 GcRootHandle（值类型字段旁路）。
// 断言 = 产物文本（compileSource 不跑 g++）。
// ============================================================
TEST(Phase8AnySema, T24RecordAnyFieldBoxing) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "type ABox = { a: Any }\n"
        "fun f() { let ab: ABox = { a = 5 } }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    // 字段位装箱：int → I64 通道（键 = Aura 名 "int"）
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf(\"int\"), 5)");
    // 补批前的坏形态：字段值先落 _fv_0_a 再包 GcRootHandle<int>（对值类型包根）
    EXPECT_NOT_CONTAINS(unit.impl, "_fv_0_a");
}

// ============================================================
// T25 —— `Any` 字段赋值路径（阶段 2 补批 2，T2 / 缺口 B）
// 补批前实测：`self.a = x`（x: Any）⇒ `static_cast<aura_rt::GcObject*>(x)` 坏 C++，
//   且 `self.a = 42` 完全没有装箱。
// 修复：Any 字段赋值 = 右值装箱（genAnyBoxing）+ 写屏障（字段子槽 &lhs->a.v.p，
//   旧值 kind 非 Ptr 时 fieldAddr 传 nullptr）+ 结构体赋值。
// ============================================================
TEST(Phase8AnySema, T25AnyFieldAssignBoxingAndBarrier) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "type ABox = { a: Any }\n"
        "fun setA(self: ABox, x: Any) { self.a = x }\n"
        "fun setI(self: ABox) { self.a = 42 }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    // 非 Any 右值 → 装箱（int → I64 通道）
    EXPECT_CONTAINS(unit.impl,
        "aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf(\"int\"), 42)");
    // Any 右值 → 透传（防双层装箱），不得 static_cast 成 GcObject*
    EXPECT_NOT_CONTAINS(unit.impl, "static_cast<aura_rt::GcObject*>(x)");
    // 写屏障形态：读旧 kind → 字段子槽地址（旧值非 Ptr ⇒ nullptr 跳过 SATB）
    // 注：方法体 self 经入口 GcRootHandle 包装 ⇒ 产物是 `self.get()->a`
    // ---- feature-15 S6-B2：旧形态断言已注释（2026-12-09）----
    //   本断言锁的是「GcRootHandle 发射形态」，该形态将在 S9 随 --no-frame-roots 开关
    //   与旧路径代码一并删除（主人 2026-12-09 指令：最终全部换成 frame-roots）。
    //   新形态覆盖：见 test/rt/test_gc_root_frame.cpp + used/1..6 的 G1 轨回归。
    //   勿恢复——若需验证新形态，请写 G1 轨断言。
#if 0
    EXPECT_CONTAINS(unit.impl, "aura_rt::gc_write_barrier(self.get(), (");
#endif
    EXPECT_CONTAINS(unit.impl, "static_cast<void*>(&_anyf_0.v.p) : nullptr");
    // 结构体赋值（Any 值语义三字段整体替换）
    EXPECT_CONTAINS(unit.impl, "_anyf_0 = _anyv_0;");
}

// ============================================================
// T26 —— `Any` 自身方法在 Sema 可解析（阶段 2 补批 2，T3 / 缺口 C）
// 补批前实测：`fun take(x: Any) -> int { return x.as_int(); }` 报
//   `cannot infer return value type`（builtins/reflect.aurai:26-33 已声明但
//   inferMethodCall 的 typeKey 链不认 AnySemType ⇒ 落「不在表中」返回 ErrorSemType）。
// 修复：typeKey = "Any"（与 .aurai 登记的 receiverType 同键）。
// ============================================================
TEST(Phase8AnySema, T26AnyMethodResolvesInSema) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "import reflect\n"
        "fun take(x: Any) -> int { return x.as_int() }\n"
        "fun f() { let a = take(7) }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    // 接收者是 Any 值 ⇒ 值语义成员调用（`x.as_int()`，不是 `x->as_int()`）
    EXPECT_CONTAINS(unit.impl, "x.as_int()");
    EXPECT_NOT_CONTAINS(unit.impl, "x->as_int()");
}

// ============================================================
// T27 —— 值类型接收者的链式方法调用用 `.`（阶段 2 补批 2，T4 / 缺口 D）
// 补批前实测：`reflect.type("Pt").unwrap().name()` ⇒ `_a2_0->name()`
//   ⇒ g++ `base operand of '->' has non-pointer type 'aura_rt::reflect::Type'`。
// 修复：isValueSemReceiver（内置非堆 GenericSemType / Any / enum / 值基元）⇒ `.`。
// ============================================================
TEST(Phase8AnySema, T27ValueReceiverChainUsesDot) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "import reflect\n"
        "type Pt = { x: int }\n"
        "fun f() {\n"
        "    let a = reflect.type(\"Pt\").unwrap().name()\n"
        "    let b = reflect.type_of(Pt { x = 1 }).name()\n"
        "}\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    // Type 是值类型（aura_rt::reflect::Type）⇒ `.name()`；不得出现 `->name()`
    // feature-15 S7-B4（G2 点 #2/#4）：接收者根的根化走帧槽 ⇒ 调用点消费裸名 `_a2_0`。
    //   锚定实际产物变量（`reflect.type(...).unwrap()` 的接收者）。
    EXPECT_CONTAINS(unit.impl, "_a2_0.name();");
    // 反向：不得再经过 GcRootHandle 句柄取接收者（旧形态 `.get().name()`）——退回旧实现即红
    EXPECT_NOT_CONTAINS(unit.impl, ".get().name()");
    EXPECT_NOT_CONTAINS(unit.impl, "->name()");
}

// ============================================================
// feature-21 P8 阶段 2 补批 3（D13）：Any 槽的生成侧编码
// ============================================================

// T28 —— record `Any` 字段：desc 用 anySlotOffsets（**字段起始**），不再有 v.p 子偏移
// 补批 3 前实测：`_ABox_ptrs[] = { offsetof(ABox, a) + offsetof(Any, v.p) }`
//   ⇒ GC 无条件把 int/float 位模式当 GcObject* 解引用（0xC0000005）。
TEST(Phase8AnySema, T28RecordAnyDescUsesAnySlotOffsets) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "type ABox = { a: Any }\n"
        "fun f() { let ab: ABox = { a = 5 } }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    // Any 槽表 = 字段起始偏移；desc 第 4/5 字段 = anySlotCount / anySlotOffsets
    EXPECT_CONTAINS(unit.impl,
        "static const size_t _ABox_anys[] = {offsetof(ABox, a)}");
    EXPECT_CONTAINS(unit.impl,
        "const aura_rt::TypeDescriptor ABox::_desc = "
        "{ sizeof(ABox), 0, nullptr, 1, _ABox_anys }");
    // 坏形态（补批 3 前）：Any 的 v.p 子偏移进 ptr 表
    EXPECT_NOT_CONTAINS(unit.impl, "offsetof(aura_rt::reflect::Any, v.p)");
    EXPECT_NOT_CONTAINS(unit.impl, "#v.p");
}

// T29 —— 闭包捕获 Any：捕获槽进 _anys（槽起始），desc 5 字段；_ptrs 无 v.p 子偏移
TEST(Phase8AnySema, T29ClosureAnyCaptureDescUsesAnySlots) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "import reflect\n"
        "fun maker(x: Any) -> int {\n"
        "    let f = fun() -> int { return x.as_int() }\n"
        "    return f()\n"
        "}\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    std::string all = unit.header + "\n" + unit.impl;
    EXPECT_CONTAINS(all, "static const size_t _anys[] = {");
    EXPECT_CONTAINS(all, "static constexpr size_t _anyCnt = 0");
    EXPECT_CONTAINS(all, ", _anyCnt, _anys };");
    // Any 槽不得再走「槽 + sizeof(void*)」的视图子偏移（补批 3 前的崩溃形态）
    EXPECT_NOT_CONTAINS(all, "__builtin_offsetof(__closure_0, cap_x) + sizeof(void*)");
}

// T30 —— 缺陷 2：内置非泛型类型（reflect.Type）不再被当未绑定泛型
// 补批 3 前实测：`fun takeT(x: Any) -> Type { return x.type(); }` 定义合法，
//   调用 `takeT(5)` 报 "cannot infer type parameter(s) in call to 'takeT'"。
TEST(Phase8AnySema, T30TakeAnyReturnTypeIsBuiltinNonGeneric) {
    DiagnosticEngine diag;
    const CompileUnit unit = compileSource(
        "import reflect\n"
        "fun takeT(x: Any) -> Type { return x.type() }\n"
        "fun f() { let t = takeT(5) }\n",
        diag);
    EXPECT_FALSE(diag.hasErrors());
    if (diag.hasErrors()) aura_test::fail(__FILE__, __LINE__, "cg diag: " + allErrorsOf(diag));
    // 形参位装箱 + 返回 Type 值（`x.type()`）
    EXPECT_CONTAINS(unit.impl, "aura_rt::reflect::Any::of_int");
    EXPECT_CONTAINS(unit.impl, "x.type()");
}

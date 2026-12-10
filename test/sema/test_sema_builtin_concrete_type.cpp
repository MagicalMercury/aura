// ============================================================
// test_sema_builtin_concrete_type.cpp — bug-136 回归固化
//
// 背景：`Io` / `Path` / `Mutex` / `VariantSpec` 等内置类型在 Sema 里的类型对象是
//   `GenericSemType{name, resolvedName=""}`（唯一产生点 `SemTypeUtils.cpp:114-118` 的
//   `BuiltinPrim::Other` 分支），与「真·未绑定泛型参数」形态完全相同。
//   旧判据是硬编码 6 个名字的名单 ⇒ 其余 13 个 Other 类型被当成未绑定泛型：
//   「含该类型字段的 record 作函数返回类型」在调用点误报
//   `cannot infer type parameter(s)`。
//
// 修复：单点谓词 `Aura::isBuiltinConcreteTypeName()`（`Sema/BuiltinRegistry.h`），
//   三个 Sema 消费点共用。本文件锁住：① 同族类型不再误报；② **真泛型仍被拒**。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "Sema/BuiltinRegistry.h"

using namespace aura_test;

// ============================================================
// ① 内置具体类型作 record 字段 ⇒ 返回该 record 的函数可正常调用
// ============================================================

TEST(SemaBuiltinConcreteType, RecordWithPathFieldReturnedFromFunAccepted) {
    // bug-136 最小复现（原 v1）：旧判据下调用点报 cannot infer type parameter(s)
    Aura::DiagnosticEngine diag;
    analyzeSource(
        " import path"
        " type Boxed = { p: Path }"
        " fun mkBoxed(p: Path) -> Boxed { return { p = p } }"
        " fun main(io: Io) {"
        "   let pth: Path = path.new(\".\");"
        "   let bx: Boxed = mkBoxed(pth);"
        "   let s: string = bx.p.file_name();"   // 判别力：字段必须解析为 Path 才有 file_name()
        "   io.println(s)"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaBuiltinConcreteType, RecordWithMutexFieldReturnedFromFunAccepted) {
    // 同族覆盖面：`Mutex` 是 registry 的 BuiltinPrim::Other（BuiltinRegistry.h:275），
    // 旧白名单 6 个名字里**没有**它 ⇒ 修复前该调用点必然误报。
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type HasM = { m: Mutex }"
        " fun mkM(m: Mutex) -> HasM { return { m = m } }"
        " fun main(io: Io) {"
        "   let m: Mutex = sync.Mutex();"
        "   let h: HasM = mkM(m);"
        "   lock (h.m) { }"                      // 判别力：L1 要求锁表达式是 Mutex
        "   io.println(\"done\")"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

TEST(SemaBuiltinConcreteType, RecordWithIoFieldReturnedFromFunAccepted) {
    // 同族覆盖面：`Io`（BuiltinRegistry.h:272）。注意调用点所在函数签名含 Io 时，
    // `fnGenericStack_` 会掩盖问题（调研 v7/v11）⇒ 本用例是**回归守卫**：
    // 修复后仍须通过，且判别力由 `h.a.println`（字段必须解析为 Io）保证。
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type HasIo = { a: Io }"
        " fun mkHasIo(x: Io) -> HasIo { return { a = x } }"
        " fun main(io: Io) {"
        "   let h: HasIo = mkHasIo(io);"
        "   h.a.println(\"done\")"
        " }",
        diag);
    EXPECT_FALSE(diag.hasErrors());
}

// ============================================================
// ② 反例（本改动最重要的保护）：真·未绑定泛型参数**仍必须**被拒
//    若谓词把真泛型误判为「内置具体类型」，本用例会静默变绿 ⇒ 立刻红。
// ============================================================
TEST(SemaBuiltinConcreteType, GenericParamStillRejected) {
    Aura::DiagnosticEngine diag;
    analyzeSource(
        "type Transform<T> = fun(T) throws -> T"
        " fun make_fs3() -> [Transform<T>] {"
        "   return [fun(x: int) throws -> int { return x + 1 }] }"
        " fun main(io: Io) throws { let fs = make_fs3() }",
        diag);
    EXPECT_TRUE(diag.hasErrors());
    bool msgFound = false;
    for (auto& m : diag.errorMessages())
        if (m.find("cannot infer type parameter") != std::string::npos) msgFound = true;
    EXPECT_TRUE(msgFound);
}

// ============================================================
// ③ 单点谓词本身的口径（锁住 BuiltinPrim::Other：
//    既不能漏（Path/Io/Mutex/VariantSpec…），也不能放宽到基础类型/专属载体类型）
// ============================================================
TEST(SemaBuiltinConcreteType, PredicateCoversRegistryOtherKinds) {
    using Aura::isBuiltinConcreteTypeName;
    // —— 应判 true：registry 的 BuiltinPrim::Other（不透明具体类型）——
    EXPECT_TRUE(isBuiltinConcreteTypeName("Path"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Io"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Mutex"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("RWMutex"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Once"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("channel"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("sync.Channel"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Callable"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Type"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Field"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Method"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Entry"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Any"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("Config"));
    EXPECT_TRUE(isBuiltinConcreteTypeName("VariantSpec"));
    // —— 应判 false：基础类型（有 PrimSemType / NoneSemType 专属载体）——
    EXPECT_FALSE(isBuiltinConcreteTypeName("int"));
    EXPECT_FALSE(isBuiltinConcreteTypeName("float"));
    EXPECT_FALSE(isBuiltinConcreteTypeName("bool"));
    EXPECT_FALSE(isBuiltinConcreteTypeName("string"));
    EXPECT_FALSE(isBuiltinConcreteTypeName("None"));
    // —— 应判 false：真泛型参数名 / 用户类型名 / 空名 ——
    EXPECT_FALSE(isBuiltinConcreteTypeName("T"));
    EXPECT_FALSE(isBuiltinConcreteTypeName("U"));
    EXPECT_FALSE(isBuiltinConcreteTypeName("MyRecord"));
    EXPECT_FALSE(isBuiltinConcreteTypeName(""));
}

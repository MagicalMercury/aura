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
#include "Sema/SemType.h"
#include "Sema/SemAnalyzer.h"
#include "Metadata/CrossModuleContext.h"
#include "Metadata/ModuleSummary.h"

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

// ============================================================
// ④ bug-136 根治：`GenericSemType::isBuiltinConcrete` 字段
//    锁住三件事：① 默认 false；② clone 复制；③ 唯一置位点（Other 分支）真的打勾，
//    且 `Callable` / `Any`（专属载体早返回）与真泛型（registry 未命中）**不会**被置 true。
// ============================================================
TEST(SemaBuiltinConcreteType, GenericSemTypeFieldDefaultsFalse) {
    // 直接构造 ⇒ 默认 false（其余 15 个创建点依赖这个默认值）
    Aura::GenericSemType g;
    g.name = "T";
    EXPECT_FALSE(g.isBuiltinConcrete);
    // 只设 name / resolvedName 不应产生副作用
    g.resolvedName = "aura_rt::Array<int32_t>*";
    EXPECT_FALSE(g.isBuiltinConcrete);
}

TEST(SemaBuiltinConcreteType, ClonePreservesBuiltinConcreteMark) {
    // 置 true 后 clone ⇒ 字段必须随行（跨模块深拷贝 / 类型缓存 clone 的唯一路径）
    Aura::GenericSemType g;
    g.name = "Path";
    g.isBuiltinConcrete = true;
    auto c = g.clone();
    auto* cg = dynamic_cast<const Aura::GenericSemType*>(c.get());
    ASSERT_TRUE(cg != nullptr);
    EXPECT_TRUE(cg->isBuiltinConcrete);
    EXPECT_EQ(cg->name, std::string("Path"));
    // 反方向：false 的对象 clone 后仍是 false（不得凭空变 true）
    Aura::GenericSemType t;
    t.name = "T";
    auto tc = t.clone();
    auto* tcg = dynamic_cast<const Aura::GenericSemType*>(tc.get());
    ASSERT_TRUE(tcg != nullptr);
    EXPECT_FALSE(tcg->isBuiltinConcrete);
}

// ---- 取「源码里某个 type 别名的 SemType」的公开路径 ----
// feature-24 批 6：旧 `extractExports()`（ModuleExports）已删除 ⇒ 改走
//   `setCrossModule + analyze + buildSummary`，从 `ModuleSummary::types[name].type` 读
//   （TypeFact::type = 类型解析结果的 unique_ptr<SemType>；TypeAlias 同样走 clone 语义）。
// 好处：同时覆盖「Other 分支确实打勾」+「字段在 summary 中保留」两件事。
static const std::string kSummaryPath = "/mod/builtin_concrete_sema.aura";

static std::unique_ptr<Aura::meta::ModuleSummary> summaryOf(const std::string& src,
                                                            Aura::DiagnosticEngine& diag) {
    diag.setSourceView(src);
    diag.reset();
    Aura::ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    Aura::Lexer lexer(src);
    auto tokens = lexer.scanAll();
    Aura::Parser parser(std::move(tokens), diag);
    auto program = parser.parse();
    if (!program) return nullptr;
    loadImportedBuiltins(mgr, *program);
    Aura::meta::CrossModuleContext ctx;
    std::vector<Aura::meta::ModuleEntry> entries;
    Aura::meta::ModuleEntry e;
    e.id.path = kSummaryPath;
    e.id.moduleName = "test";
    e.id.nsName = "aura_mod_test";
    e.id.order = 0;
    entries.push_back(std::move(e));
    ctx.buildDecls(std::move(entries));
    Aura::SemAnalyzer sema(diag);
    sema.setCrossModule(&ctx, kSummaryPath);
    (void)sema.analyze(*program);
    return sema.buildSummary(*program);
}

TEST(SemaBuiltinConcreteType, PathTypeObjectIsMarked) {
    // 「唯一置位点确实打勾」的可观测断言：把 Path 别名为用户类型，summary 里的 SemType
    // 必须是 GenericSemType 且字段为 true（若哪天 `SemTypeUtils.cpp` 的 Other 分支
    // 忘记置位，本用例立刻红）。
    Aura::DiagnosticEngine diag;
    auto summary = summaryOf("type MyPath = Path", diag);
    EXPECT_FALSE(diag.hasErrors());
    ASSERT_TRUE(summary != nullptr);
    auto it = summary->types.find("MyPath");
    ASSERT_TRUE(it != summary->types.end());
    ASSERT_TRUE(it->second.type != nullptr);
    auto* g = dynamic_cast<const Aura::GenericSemType*>(it->second.type.get());
    ASSERT_TRUE(g != nullptr);
    EXPECT_TRUE(g->isBuiltinConcrete);
    EXPECT_TRUE(g->name == "Path");
    EXPECT_TRUE(g->resolvedName.empty());   // 裸名形态：resolvedName 空

    // 同族再抽一个（Mutex）：确认不是只对 Path 生效
    Aura::DiagnosticEngine diag2;
    auto summary2 = summaryOf("type MyMutex = Mutex", diag2);
    EXPECT_FALSE(diag2.hasErrors());
    ASSERT_TRUE(summary2 != nullptr);
    auto it2 = summary2->types.find("MyMutex");
    ASSERT_TRUE(it2 != summary2->types.end());
    ASSERT_TRUE(it2->second.type != nullptr);
    auto* mg = dynamic_cast<const Aura::GenericSemType*>(it2->second.type.get());
    ASSERT_TRUE(mg != nullptr);
    EXPECT_TRUE(mg->isBuiltinConcrete);
}

TEST(SemaBuiltinConcreteType, BaseTypeNeverReachesTheFlag) {
    // 基础类型走 `PrimSemType`（`SemTypeUtils.cpp` 的 Int/Float/Bool/String 分支）
    // ⇒ 根本不会造 GenericSemType；同时锁住「字段不会放宽到基础类型」。
    Aura::DiagnosticEngine diag;
    auto summary = summaryOf("type MyInt = int", diag);
    EXPECT_FALSE(diag.hasErrors());
    ASSERT_TRUE(summary != nullptr);
    auto it = summary->types.find("MyInt");
    ASSERT_TRUE(it != summary->types.end());
    ASSERT_TRUE(it->second.type != nullptr);
    EXPECT_TRUE(dynamic_cast<const Aura::GenericSemType*>(it->second.type.get()) == nullptr);
    EXPECT_TRUE(dynamic_cast<const Aura::PrimSemType*>(it->second.type.get()) != nullptr);
}

TEST(SemaBuiltinConcreteType, ExclusiveCarriersNeverReachTheFlag) {
    // 语义边界（plan §4.1）：`Callable` / `Any` 在 `semTypeFromAuraName` 里有专属载体
    // 早返回（`SemTypeUtils.cpp:101` / `:105`）⇒ **不经过** BuiltinPrim::Other 分支
    // ⇒ 不可能带该标记。
    Aura::DiagnosticEngine diag;
    auto summary = summaryOf("type MyCb = Callable\ntype MyAny = Any", diag);
    EXPECT_FALSE(diag.hasErrors());
    ASSERT_TRUE(summary != nullptr);
    auto cb = summary->types.find("MyCb");
    ASSERT_TRUE(cb != summary->types.end());
    ASSERT_TRUE(cb->second.type != nullptr);
    EXPECT_TRUE(dynamic_cast<const Aura::CallableSemType*>(cb->second.type.get()) != nullptr);
    EXPECT_TRUE(dynamic_cast<const Aura::GenericSemType*>(cb->second.type.get()) == nullptr);

    auto any = summary->types.find("MyAny");
    ASSERT_TRUE(any != summary->types.end());
    ASSERT_TRUE(any->second.type != nullptr);
    EXPECT_TRUE(dynamic_cast<const Aura::AnySemType*>(any->second.type.get()) != nullptr);
    EXPECT_TRUE(dynamic_cast<const Aura::GenericSemType*>(any->second.type.get()) == nullptr);
}

TEST(SemaBuiltinConcreteType, GenericParamNotMarkedBuiltin) {
    // 真泛型参数不经 registry ⇒ 不会被置 true；直接构造的裸泛型对象也必须是 false。
    Aura::GenericSemType raw;
    raw.name = "T";
    EXPECT_FALSE(raw.isBuiltinConcrete);
    EXPECT_TRUE(raw.clone() != nullptr);
    EXPECT_FALSE(static_cast<const Aura::GenericSemType&>(*raw.clone()).isBuiltinConcrete);
}

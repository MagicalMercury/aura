// ============================================================
// test_codegen_io_sync.cpp — feature-24 批 5：`#Io{ sync = true }` 函数级 io 同步
//
// 覆盖（主人的简报 §2.2-8）：
//   · 函数级隔离：同模块被挂函数走 `_sync`/非协程，未挂函数仍异步/协程；
//   · 方法级挂载同理（`#where { fun, method }`）；`#Io{}` / `sync = false` 不改变行为；
//   · 挂到 type / interface 被 `#where { fun, method }` 拒；未知键 / 非 bool 值报错；
//   · `#Io` 仍进 MountTable（reflect 可见）；用户自定义同名 `#type Io` 不被当内置配置。
//
// 这些用例必须走**元数据管线**（parse → MetaRegistry → EvalPass → Sema →
// CodeGen）：`compileSource` 不跑元数据管线（411 个既有用例依赖其默认行为），
// 故用 `compileSourceWithMeta`（test_helpers.h，批 5 新增）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "CompileTime/DeclIndex.h"
#include "CompileTime/EvalPass.h"
#include "CompileTime/MetaRegistry.h"
#include "CompileTime/MountTable.h"
#include "CompileTime/TypeIndex.h"
#include "Module/CompilationDriver.h"
#include "Sema/SemAnalyzer.h"

#include <string>
#include <vector>

using namespace aura_test;

namespace {

constexpr const char* kMetaModule = "<meta-test>";

// 只跑到 EvalPass(runMetadata)：返回挂载表（reflect 元数据可见性断言用）。
bool collectMountsForSrc(const std::string& src, Aura::DiagnosticEngine& diag,
                         Aura::ct::MountTable& mounts) {
    auto program = parseSource(src, diag);
    if (!program) return false;
    Aura::ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    {
        Aura::CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*program, kMetaModule, mgr)) return false;
    }
    // feature-24 批 7（D3）：统一 context（builtin 伪模块 + self decls）+ 索引接线。
    Aura::meta::CrossModuleContext xmod;
    initCtXmodSingle(xmod, kMetaModule, *program);
    Aura::ct::DeclIndex index;
    Aura::ct::TypeIndex typeIndex;
    Aura::ct::MetaRegistry reg;
    bindCtIndexes(xmod, index, typeIndex, reg);
    index.addModule(kMetaModule, *program);
    typeIndex.addModule(kMetaModule, *program);
    {
        std::vector<std::string> errors;
        reg.addModule(kMetaModule, *program, errors);
        for (const auto& e : errors) diag.error(0, 0, e);
        if (!errors.empty()) return false;
    }
    Aura::ct::EvalPass meta(diag, index, kMetaModule);
    meta.setMetaDeps(&reg, &mounts);
    meta.setTypeIndex(&typeIndex);
    return meta.runMetadata(*program);
}

} // namespace

// ------------------------------------------------------------
// ① 函数级隔离：同模块 `#Io{ sync = true }` 的函数同步、普通函数仍异步/协程
// ------------------------------------------------------------
TEST(CodeGenIoSync, FunctionLevelIsolation) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "import io\n"   // feature-24 批 7（D4）：builtin:io 的 `#type Io` 仅直接 import io 可见
        "#Io{ sync = true }\n"
        "fun quick(io: Io) -> int {\n"
        "    io.println(\"sync\")\n"
        "    return 1\n"
        "}\n"
        "fun slow(io: Io) -> int {\n"
        "    io.println(\"async\")\n"
        "    return 2\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let a = quick(io)\n"
        "    let b = slow(io)\n"
        "    io.println(str(a + b))\n"
        "}\n";
    const auto unit = compileSourceWithMeta(src, diag, "main");
    ASSERT_FALSE(diag.hasErrors());

    // quick：函数级 sync ⇒ 不判协程（返回 int32_t，不包 task）；体内发 _sync 版本
    EXPECT_CONTAINS(unit.header, "int32_t quick(");
    EXPECT_NOT_CONTAINS(unit.header, "task<int32_t> quick(");
    EXPECT_CONTAINS(unit.impl, "io.println_sync(");
    // slow：未挂 `#Io` ⇒ io.println 是挂起点 ⇒ 协程；体内走异步版本（io.println(...)，
    //   不是 _sync；GC 实参物化会把它包进 `co_await [&]() -> auto { ... return io.println(...) }`）
    EXPECT_CONTAINS(unit.header, "aura_rt::task<int32_t> slow(");
    EXPECT_CONTAINS(unit.impl, "return slow(");
    EXPECT_CONTAINS(unit.impl, "return io.println(");
    // main 调 slow（协程）⇒ main 也是协程，由 run_event_loop 驱动
    EXPECT_CONTAINS(unit.footer, "run_event_loop");
    EXPECT_CONTAINS(unit.impl, "co_await ");
}

// ------------------------------------------------------------
// ② 方法级挂载同样只影响被挂方法（`#where { fun, method }` 放行 method）
// ------------------------------------------------------------
TEST(CodeGenIoSync, MethodLevelIsolation) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "import io\n"   // feature-24 批 7（D4）
        "type P = { v: int }\n"
        "#Io{ sync = true }\n"
        "fun (self P) log(io: Io) -> int {\n"
        "    io.println(\"m\")\n"
        "    return self.v\n"
        "}\n"
        "fun (self P) alog(io: Io) -> int {\n"
        "    io.println(\"a\")\n"
        "    return self.v\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let p: P = { v = 1 }\n"
        "    let a = p.log(io)\n"
        "    let b = p.alog(io)\n"
        "    io.println(str(a + b))\n"
        "}\n";
    const auto unit = compileSourceWithMeta(src, diag, "main");
    ASSERT_FALSE(diag.hasErrors());

    // log（挂了 #Io）⇒ 非协程；alog（未挂）⇒ 协程
    EXPECT_CONTAINS(unit.header, "int32_t log(");
    EXPECT_NOT_CONTAINS(unit.header, "task<int32_t> log(");
    EXPECT_CONTAINS(unit.header, "aura_rt::task<int32_t> alog(");
    EXPECT_CONTAINS(unit.impl, "io.println_sync(");
    EXPECT_CONTAINS(unit.impl, "return io.println(");
    EXPECT_CONTAINS(unit.impl, "co_await ");
}

// ------------------------------------------------------------
// ③ `sync = false` / `#Io{}`（默认 false）不改变行为
// ------------------------------------------------------------
TEST(CodeGenIoSync, SyncFalseAndEmptyKeepAsyncBehavior) {
    {
        Aura::DiagnosticEngine diag;
        const std::string src =
            "import io\n"   // feature-24 批 7（D4）
            "#Io{ sync = false }\n"
            "fun main(io: Io) {\n"
            "    io.println(\"x\")\n"
            "}\n";
        const auto unit = compileSourceWithMeta(src, diag, "main");
        ASSERT_FALSE(diag.hasErrors());
        EXPECT_CONTAINS(unit.header, "aura_rt::task<void> aura_main(");
        EXPECT_CONTAINS(unit.footer, "run_event_loop");
        EXPECT_CONTAINS(unit.impl, "return io.println(");
        EXPECT_NOT_CONTAINS(unit.impl, "io.println_sync(");
    }
    {
        Aura::DiagnosticEngine diag;
        const std::string src =
            "import io\n"   // feature-24 批 7（D4）
            "#Io{}\n"
            "fun main(io: Io) {\n"
            "    io.println(\"x\")\n"
            "}\n";
        const auto unit = compileSourceWithMeta(src, diag, "main");
        ASSERT_FALSE(diag.hasErrors());
        EXPECT_CONTAINS(unit.header, "aura_rt::task<void> aura_main(");
        EXPECT_CONTAINS(unit.footer, "run_event_loop");
    }
}

// ------------------------------------------------------------
// ④ `#where { fun, method }`：挂到 type / interface 被拒
// ------------------------------------------------------------
TEST(CodeGenIoSync, MountOnTypeRejectedByWhere) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "import io\n"   // feature-24 批 7（D4）
        "#Io{ sync = true }\n"
        "type T = { x: int }\n"
        "fun main() { }\n";
    const auto unit = compileSourceWithMeta(src, diag, "main");
    (void)unit;
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot be mounted on 'type'"));
}

TEST(CodeGenIoSync, MountOnInterfaceRejectedByWhere) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "import io\n"   // feature-24 批 7（D4）
        "#Io{ sync = true }\n"
        "interface I { m() -> int }\n"
        "fun main() { }\n";
    const auto unit = compileSourceWithMeta(src, diag, "main");
    (void)unit;
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "cannot be mounted on 'interface'"));
}

// ------------------------------------------------------------
// ⑤ 未知键 / 非 bool 值报错（走既有 EvalPass/MetaMountChecker 通用校验）
// ------------------------------------------------------------
TEST(CodeGenIoSync, UnknownFieldRejected) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "import io\n"   // feature-24 批 7（D4）
        "#Io{ sync = true, bogus = 1 }\n"
        "fun main(io: Io) { }\n";
    const auto unit = compileSourceWithMeta(src, diag, "main");
    (void)unit;
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "unknown field 'bogus'"));
}

TEST(CodeGenIoSync, NonBoolFieldRejected) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "import io\n"   // feature-24 批 7（D4）
        "#Io{ sync = 1 }\n"
        "fun main(io: Io) { }\n";
    const auto unit = compileSourceWithMeta(src, diag, "main");
    (void)unit;
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "field 'sync' type mismatch"));
}

// ------------------------------------------------------------
// ⑥ `#Io` 仍进 MountTable（普通 `#type` 元数据，reflect 可见）
// ------------------------------------------------------------
TEST(CodeGenIoSync, MountRecordCarriesSyncFlag) {
    {
        Aura::DiagnosticEngine diag;
        Aura::ct::MountTable mounts;
        const std::string src =
            "import io\n"   // feature-24 批 7（D4）
            "#Io{ sync = true }\n"
            "fun f(io: Io) { io.println(\"x\") }\n";
        ASSERT_TRUE(collectMountsForSrc(src, diag, mounts));
        EXPECT_FALSE(diag.hasErrors());
        ASSERT_EQ(mounts.records().size(), static_cast<size_t>(1));
        const auto& rec = mounts.records()[0];
        EXPECT_TRUE(rec.meta != nullptr);
        if (rec.meta) EXPECT_EQ(rec.meta->name, std::string("Io"));
        const Aura::ct::Value* v = rec.field("sync");
        EXPECT_TRUE(v != nullptr && v->kind == Aura::ct::Value::Kind::Bool && v->b);
    }
    {
        Aura::DiagnosticEngine diag;
        Aura::ct::MountTable mounts;
        const std::string src =
            "import io\n"   // feature-24 批 7（D4）
            "#Io{ sync = false }\n"
            "fun f(io: Io) { io.println(\"x\") }\n";
        ASSERT_TRUE(collectMountsForSrc(src, diag, mounts));
        EXPECT_FALSE(diag.hasErrors());
        ASSERT_EQ(mounts.records().size(), static_cast<size_t>(1));
        const Aura::ct::Value* v = mounts.records()[0].field("sync");
        EXPECT_TRUE(v != nullptr && v->kind == Aura::ct::Value::Kind::Bool && !v->b);
    }
}

// ------------------------------------------------------------
// ⑦ 用户自定义同名 `#type Io` 优先（不与内置 Io 同址 ⇒ 不得误当内置配置）
// ------------------------------------------------------------
TEST(CodeGenIoSync, UserDefinedMetaIoIsNotBuiltinConfig) {
    Aura::DiagnosticEngine diag;
    const std::string src =
        "#type Io = { mark: int }\n"
        "#Io{ mark = 1 }\n"
        "fun main(io: Io) {\n"
        "    io.println(\"x\")\n"
        "}\n";
    const auto unit = compileSourceWithMeta(src, diag, "main");
    ASSERT_FALSE(diag.hasErrors());
    // 用户 #Io 不是内置配置 ⇒ main 仍按异步协程生成
    EXPECT_CONTAINS(unit.header, "aura_rt::task<void> aura_main(");
    EXPECT_CONTAINS(unit.footer, "run_event_loop");
    EXPECT_CONTAINS(unit.impl, "return io.println(");
    EXPECT_NOT_CONTAINS(unit.impl, "io.println_sync(");
}

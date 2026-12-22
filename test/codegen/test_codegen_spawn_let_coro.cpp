// ============================================================
// test/codegen/test_codegen_spawn_let_coro.cpp — bug-93 回归：
//   `spawn` 闭包体内 `let r = <协程调用>` 必须让 co_await 落在 lambda **内**，
//   不得把块尾驱动 `co_await r;` 生成到 lambda 外（跨作用域 ⇒ 坏 C++）。
//
// 覆盖：bug-98（未提交，src/CodeGen/StmtSpawn.cpp 两处 lambda 体入口
//       save/置 false/restore insideSyncBlock_）**顺带**修掉的本缺陷。
// 判据（双保险）：
//   ① 形态：生成码不含 `co_await r;`（缺陷签名行）；spawn 区间含 co_await；
//   ② 真编译 + 真链接 + 真运行：坏 C++ 会被 g++ 拒绝 ⇒ buildRc != 0 即转红。
// 门控双路径：collector OFF（compileSource）+ collector ON（genMeta，R7 / change.md §0.2）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "framework/aura_pch.h"

#include "CodeGen/MetaCollect.h"
#include "Module/ModuleManager.h"

#include <cstdlib>
#include <filesystem>
#include <string>

#ifdef _WIN32
#include <process.h>
#define aura_getpid _getpid
#else
#include <unistd.h>
#define aura_getpid getpid
#endif

using namespace aura_test;

namespace {

const std::string kRepo = AURA_PROJECT_ROOT;   // 由 test/CMakeLists.txt 注入

int countOccurrences(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return 0;
    int n = 0;
    for (size_t p = hay.find(needle); p != std::string::npos;
         p = hay.find(needle, p + needle.size()))
        ++n;
    return n;
}

bool regionContains(const std::string& s, const std::string& begin,
                    const std::string& end, const std::string& needle) {
    size_t p = s.find(begin);
    if (p == std::string::npos) return false;
    size_t q = s.find(end, p);
    if (q == std::string::npos) q = s.size();
    return s.substr(p, q - p).find(needle) != std::string::npos;
}

std::string makeTmpDir(const std::string& tag) {
    (void)tag;
    // 进程级固定工作目录（固定名覆盖复用，避免每 test 新建目录/文件名）。
    static thread_local const std::string dirStr = [] {
        auto d = std::filesystem::temp_directory_path() /
                 ("aura_b93_work_" + std::to_string(aura_getpid()) + aura_test::testThreadTag());
        return d.string();
    }();
    std::error_code ec;
    std::filesystem::remove_all(dirStr, ec);
    std::filesystem::create_directories(dirStr, ec);
    return dirStr;
}

class TempDirGuard {
public:
    explicit TempDirGuard(std::string dir) : dir_(std::move(dir)) {}
    ~TempDirGuard() { std::error_code ec; std::filesystem::remove_all(dir_, ec); }
    TempDirGuard(const TempDirGuard&) = delete;
    TempDirGuard& operator=(const TempDirGuard&) = delete;
    const std::string& path() const { return dir_; }
private:
    std::string dir_;
};

// 单文件落盘 + 真 g++ 编译链接 + 真运行（与 main.cpp:217-245 对齐）
std::string buildAndRun(const Aura::CompileUnit& unit, const std::string& dir,
                        const std::string& stem, int& buildRc, int& runRc) {
    std::string src = unit.header;
    src += "// " + stem + ".aura -> C++20 translation (bug-93 regression test)\n\n";
    if (!unit.metaImpl.empty()) src += unit.metaImpl;
    src += unit.impl;
    if (!unit.footer.empty()) { src += "\n"; src += unit.footer; }
    const std::string cpp = dir + "/" + stem + ".cpp";
    Aura::writeFile(cpp, src);

    const std::string exe = dir + "/" + stem + ".exe";
    std::string cmd = "g++ -std=gnu++20 -fcoroutines -O0 -w -I \"" + dir +
                      "\"" + ::aura_test::auraTestPchInclude() + " -I \"" + kRepo +
                      "/runtime\" \"" + cpp + "\" \"" + kRepo +
                      "/build/runtime/libaura_rt.a\" -o \"" + exe + "\" 2>&1";
    buildRc = std::system(cmd.c_str());
    const std::string outPath = dir + "/" + stem + ".out";
    if (buildRc == 0) {
        runRc = std::system(("cd /d \"" + dir + "\" && " + stem +
                             ".exe > " + stem + ".out 2>&1").c_str());
    } else {
        runRc = -1;
    }
    return Aura::readFile(outPath);
}

struct InlineOut { Aura::CompileUnit unit; bool ok = false; };

InlineOut genMeta(const std::string& src, Aura::DiagnosticEngine& diag,
                  const std::string& sourcePath,
                  const std::string& moduleName = "main") {
    InlineOut out;
    diag.setSourceView(src);
    diag.reset();
    Aura::ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();
    Aura::Lexer lexer(src);
    auto tokens = lexer.scanAll();
    Aura::Parser parser(std::move(tokens), diag);
    auto program = parser.parse();
    if (!program) return out;
    loadImportedBuiltins(mgr, *program);
    Aura::SemAnalyzer sema(diag);
    (void)sema.analyze(*program);
    if (diag.hasErrors()) return out;
    Aura::CodeGenConfig cfg;
    Aura::MetaCollector meta(sourcePath, Aura::ModuleManager::sanitizeId(moduleName));
    Aura::CodeGenerator cg(diag);
    // feature-24 批 4：GenerateOptions + 单文件 self summary（统一 helper）
    out.unit = generateSingleFile(sema, *program, cg, diag, moduleName, {}, std::string(),
                                  cfg, sourcePath, Aura::MetadataSink::collect(meta));
    out.ok = true;
    return out;
}

// ---- 探针源码（合并 4 个单文件正向场景；各场景打印唯一标记）----
const char* kSpawnLetSharedSrc =
    "fun worker(io: Io, id: int) -> int {\n"
    "    io.println(\"  worker \" + str(id))\n"
    "    return id\n"
    "}\n"
    "fun main(io: Io) throws {\n"
    "    sync {\n"
    "        for i in range(2) {\n"
    "            spawn (io: Io, i: int) {\n"
    "                let r = worker(io, i)\n"
    "                io.println(\"SP1_R=\" + str(r))\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    io.println(\"SP1_OK\")\n"
    "    sync {\n"
    "        spawn (io: Io) {\n"
    "            let r = worker(io, 9)\n"
    "            io.println(\"SP2_R=\" + str(r))\n"
    "        }\n"
    "    }\n"
    "    io.println(\"SP2_OK\")\n"
    "    sync {\n"
    "        for i in range(2) {\n"
    "            spawn (io: Io, i: int) {\n"
    "                worker(io, i)\n"
    "                io.println(\"SP4_D=\" + str(i))\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    io.println(\"SP4_OK\")\n"
    "    sync {\n"
    "        let r = worker(io, 7)\n"
    "        io.println(\"SP5_R=\" + str(r))\n"
    "    }\n"
    "    io.println(\"SP5_OK\")\n"
    "}\n";

struct SpawnLetShared {
    Aura::CompileUnit unit;
    bool ok = false;
    int brc = -1;
    int rrc = -1;
    std::string out;
};

// 门控 OFF：compileSource 一次 + 真 g++/运行一次（4 个场景共享）。
const SpawnLetShared& spawnLetOff() {
    static const SpawnLetShared s = [] {
        SpawnLetShared r;
        Aura::DiagnosticEngine diag;
        r.unit = compileSource(kSpawnLetSharedSrc, diag, "main");
        r.ok = !diag.hasErrors() && !r.unit.impl.empty();
        if (!r.ok) return r;
        const std::string dir = makeTmpDir("off_shared");
        TempDirGuard guard(dir);
        r.out = buildAndRun(r.unit, dir, "main", r.brc, r.rrc);
        return r;
    }();
    return s;
}

// 门控 ON（collector 注入路径）：genMeta 一次 + 真 g++/运行一次。
const SpawnLetShared& spawnLetOn() {
    static const SpawnLetShared s = [] {
        SpawnLetShared r;
        const std::string dir = makeTmpDir("on_shared");
        TempDirGuard guard(dir);
        Aura::DiagnosticEngine diag;
        InlineOut in = genMeta(kSpawnLetSharedSrc, diag, dir + "/for_on.aura");
        r.ok = !diag.hasErrors() && in.ok;
        r.unit = std::move(in.unit);
        if (!r.ok) return r;
        r.out = buildAndRun(r.unit, dir, "main", r.brc, r.rrc);
        return r;
    }();
    return s;
}

} // namespace

// ============================================================
// ① 反例 _p1（for + spawn + let 绑定协程调用）—— 门控 OFF
// ============================================================
TEST(CodeGenSpawnLetCoro, ForSpawnLetBindsAwaitInsideLambdaCollectorOff) {
    const auto& s = spawnLetOff();
    ASSERT_TRUE(s.ok);
    const Aura::CompileUnit& unit = s.unit;
    ASSERT_TRUE(!unit.impl.empty());

    // 缺陷签名行：块尾驱动被写到 lambda 外 ⇒ 必然出现 `co_await r;`
    EXPECT_EQ(countOccurrences(unit.impl, "co_await r;"), 0);
    // 正确形态：co_await 落在 spawn lambda 体之内
    EXPECT_TRUE(regionContains(unit.impl, "requireSync()->addTask(", "co_return;", "co_await"));

    EXPECT_EQ(s.brc, 0);                       // 🔴 坏 C++ 会被 g++ 拒绝 ⇒ 本断言即回归防线
    EXPECT_EQ(s.rrc, 0);
    EXPECT_TRUE(s.out.find("SP1_OK") != std::string::npos);
    EXPECT_EQ(countOccurrences(s.out, "SP1_R="), 2);
}

// ============================================================
// ② 反例 _p4（无 for）—— 门控 OFF
// ============================================================
TEST(CodeGenSpawnLetCoro, NoForSpawnLetBindsAwaitInsideLambdaCollectorOff) {
    const auto& s = spawnLetOff();
    ASSERT_TRUE(s.ok);
    const Aura::CompileUnit& unit = s.unit;
    ASSERT_TRUE(!unit.impl.empty());
    EXPECT_EQ(countOccurrences(unit.impl, "co_await r;"), 0);
    EXPECT_TRUE(regionContains(unit.impl, "requireSync()->addTask(", "co_return;", "co_await"));
    EXPECT_EQ(s.brc, 0);
    EXPECT_EQ(s.rrc, 0);
    EXPECT_TRUE(s.out.find("SP2_OK") != std::string::npos);
    EXPECT_TRUE(s.out.find("SP2_R=9") != std::string::npos);
}

// ============================================================
// ③ 反例 _p1 —— 门控 ON（R7 双路径）
// ============================================================
TEST(CodeGenSpawnLetCoro, ForSpawnLetBindsAwaitInsideLambdaCollectorOn) {
    const auto& s = spawnLetOn();
    ASSERT_TRUE(s.ok);
    const Aura::CompileUnit& unit = s.unit;

    EXPECT_TRUE(countOccurrences(unit.impl, "aura_rt::FrameGuard _lsga_") >= 1);
    EXPECT_EQ(countOccurrences(unit.impl, "co_await r;"), 0);
    EXPECT_TRUE(regionContains(unit.impl, "requireSync()->addTask(", "co_return;", "co_await"));
    EXPECT_EQ(s.brc, 0);
    EXPECT_EQ(s.rrc, 0);
    EXPECT_TRUE(s.out.find("SP1_OK") != std::string::npos);
}

// ============================================================
// ④ 对照组 _p2（体内裸调用不绑定）—— 必须仍真运行（未被修坏）
// ============================================================
TEST(CodeGenSpawnLetCoro, PlainCallInSpawnStillRuns) {
    const auto& s = spawnLetOff();
    ASSERT_TRUE(s.ok);
    EXPECT_EQ(s.brc, 0);
    EXPECT_EQ(s.rrc, 0);
    EXPECT_TRUE(s.out.find("SP4_OK") != std::string::npos);
    EXPECT_EQ(countOccurrences(s.out, "SP4_D="), 2);
}

// ============================================================
// ⑤ 对照组 _p3（sync 块级 let 绑定协程调用）—— 必须仍真运行
// ============================================================
TEST(CodeGenSpawnLetCoro, SyncBlockLetCoroStillRuns) {
    const auto& s = spawnLetOff();
    ASSERT_TRUE(s.ok);
    EXPECT_EQ(s.brc, 0);
    EXPECT_EQ(s.rrc, 0);
    EXPECT_TRUE(s.out.find("SP5_R=7") != std::string::npos);
    EXPECT_TRUE(s.out.find("SP5_OK") != std::string::npos);
}

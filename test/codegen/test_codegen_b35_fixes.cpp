// ============================================================
// test_codegen_b35_fixes.cpp — feature-24 批 3.5（主人 2026-12-16 裁定 ①②）
//
// 端到端（真 aurac.exe 生成 + g++ 链接 build/runtime/libaura_rt.a + 真运行）：
//   · ① `where { T impl lib.Shape }`（别名限定接口 bound）：useShape + areaOf 泛型体
//        调用接口方法 ⇒ 产物含合法 `ShapeAdapterRef`、无 `lib.ShapeAdapterRef`；运行输出正确；
//   · ② 别名命名空间泛型构造器 `lib.Box(7)` 与非别名 `Box(7)`（无标注）⇒ 生成
//        `Box<int32_t>` 模板实参且可编译运行输出 7。
// 复用 test_codegen_path_arg_lifetime.cpp 的 CLI 驱动模式（测试链接统一 build/runtime）。
// ============================================================
#include "framework/test_framework.h"
#include "framework/test_helpers.h"
#include "framework/aura_pch.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define b35_getpid _getpid
#else
#include <unistd.h>
#define b35_getpid getpid
#endif

namespace {

const std::string kRepo = AURA_PROJECT_ROOT;

std::string b35ToAuraPath(std::string p) {
    for (char& c : p) if (c == '\\') c = '/';
    return p;
}

std::string b35TempDir(const std::string& tag) {
    (void)tag;
    // 进程级固定工作目录（固定名覆盖复用，避免每 test 新建目录/文件名）。
    static thread_local const std::string dirStr = [] {
        auto d = std::filesystem::temp_directory_path() /
                 ("aura_b35_work_" + std::to_string(b35_getpid()) + aura_test::testThreadTag());
        return b35ToAuraPath(d.string());
    }();
    std::error_code ec;
    std::filesystem::remove_all(dirStr, ec);
    std::filesystem::create_directories(dirStr, ec);
    return dirStr;
}

void b35Write(const std::string& dir, const std::string& name, const std::string& content) {
    std::ofstream f(dir + "/" + name);
    f << content;
}

// 真 aurac.exe -S 生成（多文件完整 import 处理；cwd=仓库根，输出到 outDir）
int b35Aurac(const std::string& entry, const std::string& outDir) {
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    const std::string exe = kRepo + "/build/aurac.exe";
    std::string cmd = "cd /d \"" + kRepo + "\" && \"" + exe + "\" \"" + entry +
                      "\" --cpp \"" + outDir + "\" -S > \"" + outDir + "/gen.log\" 2>&1";
    return std::system(cmd.c_str());
}

// 单文件模式（无 import）：`--cpp` 必须是**文件路径**（给目录会报 cannot write）
int b35AuracSingle(const std::string& entry, const std::string& outDir,
                   const std::string& cppName) {
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    const std::string exe = kRepo + "/build/aurac.exe";
    std::string cmd = "cd /d \"" + kRepo + "\" && \"" + exe + "\" \"" + entry +
                      "\" --cpp \"" + outDir + "/" + cppName + "\" -S > \"" + outDir +
                      "/gen.log\" 2>&1";
    return std::system(cmd.c_str());
}

// 编译 outDir 下全部生成 .cpp + 链接 build/runtime/libaura_rt.a + 运行；返回 stdout 文本
std::string b35CompileAndRun(const std::string& outDir, int& buildRc, int& runRc) {
    std::vector<std::string> cpps;
    std::error_code ec;
    for (const auto& ent : std::filesystem::directory_iterator(outDir, ec)) {
        if (!ent.is_regular_file()) continue;
        if (ent.path().extension() == ".cpp") cpps.push_back(b35ToAuraPath(ent.path().string()));
    }
    buildRc = -2;
    runRc = -1;
    if (cpps.empty()) return {};
    const std::string exe = outDir + "/prog.exe";
    std::string cmd = "g++ -std=gnu++20 -fcoroutines -O0 -w -I \"" + outDir +
                      "\"" + ::aura_test::auraTestPchInclude() + " -I \"" + kRepo + "/runtime\"";
    for (const auto& c : cpps) cmd += " \"" + c + "\"";
    cmd += " \"" + kRepo + "/build/runtime/libaura_rt.a\" -o \"" + exe + "\" 2>&1";
    buildRc = std::system(cmd.c_str());
    if (buildRc != 0) return {};
    cmd = "cd /d \"" + outDir + "\" && prog.exe > prog.out 2>&1";
    runRc = std::system(cmd.c_str());
    return Aura::readFile(outDir + "/prog.out");
}

} // namespace

// ============================================================
// ① where { T impl lib.Shape } 端到端（useShape + areaOf 泛型体调用 v.area()）
// ============================================================
TEST(CodeGenB35, QualifiedWhereInterfaceAdapterRefRuns) {
    const std::string dir = b35TempDir("where");
    b35Write(dir, "wlib.aura",
        "pub interface Shape { area() -> int }\n");
    b35Write(dir, "wmain.aura",
        "import \"wlib.aura\" as lib\n"
        "type LSq = { s: int }\n"
        "fun (self LSq impl lib.Shape) area() -> int { return self.s }\n"
        "fun useShape(v: <T>) -> T where { T impl lib.Shape } { return v }\n"
        // 注（feature-24 批 3.6 起）：`return v.area()` 的 Sema 泛型 where-bound 接口方法
        //   返回类型推断已补齐（见本文件 WhereBoundInterfaceMethodReturnRuns）；本用例保留
        //   原有的 `v.area() > 5` 比较形式覆盖，作为同一 AdapterRef 路径的既有回归。
        "fun areaOf(v: <T>) -> int where { T impl lib.Shape } {\n"
        "    if v.area() > 5 { return 1 }\n"
        "    return 0\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let sq: LSq = { s = 7 };\n"
        "    let x: LSq = useShape(sq);\n"
        "    io.println(str(areaOf(sq)))\n"
        "}\n");
    const std::string outDir = dir + "/out";
    const int genRc = b35Aurac(dir + "/wmain.aura", outDir);
    EXPECT_EQ(genRc, 0);
    if (genRc != 0) {
        aura_test::fail(__FILE__, __LINE__, "gen failed: " + Aura::readFile(outDir + "/gen.log"));
        std::filesystem::remove_all(dir);
        return;
    }
    // trait 主模板/特化发射在 header（泛型函数体也在 header）；断言合法裸接口名 trait
    const std::string hdr = Aura::readFile(outDir + "/wmain.aura.h");
    const std::string cpp = Aura::readFile(outDir + "/wmain.aura.cpp");
    EXPECT_TRUE(hdr.find("ShapeAdapterRef") != std::string::npos);
    EXPECT_TRUE(hdr.find("lib.ShapeAdapterRef") == std::string::npos);
    EXPECT_TRUE(cpp.find("lib.ShapeAdapterRef") == std::string::npos);
    int buildRc = -1, runRc = -1;
    const std::string output = b35CompileAndRun(outDir, buildRc, runRc);
    if (buildRc != 0) {
        aura_test::fail(__FILE__, __LINE__, "g++ build failed; hdr:\n" + hdr);
    } else {
        EXPECT_EQ(runRc, 0);
        EXPECT_TRUE(output.find("1") != std::string::npos);
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ② 泛型构造器：别名 `lib.Box(7)` 与非别名 `Box(7)`（无标注）端到端
// ============================================================
TEST(CodeGenB35, GenericCtorAliasAndPlainUnannotatedRun) {
    const std::string dir = b35TempDir("box");
    b35Write(dir, "blib.aura",
        "pub type Box<T> = { value: T }\n"
        "pub fun (self Box<T>) Box(v: T) { self.value = v }\n"
        "pub fun (self Box<T>) get() -> T { return self.value }\n");
    b35Write(dir, "alias_main.aura",
        "import \"blib.aura\" as lib\n"
        "fun main(io: Io) {\n"
        "    let b = lib.Box(7);\n"
        "    io.println(str(b.get()))\n"
        "}\n");
    b35Write(dir, "plain_main.aura",
        "import \"blib.aura\"\n"
        "fun main(io: Io) {\n"
        "    let b = Box(7);\n"
        "    io.println(str(b.get()))\n"
        "}\n");
    for (const std::string stem : {"alias_main", "plain_main"}) {
        const std::string outDir = dir + "/out_" + stem;
        const int genRc = b35Aurac(dir + "/" + stem + ".aura", outDir);
        EXPECT_EQ(genRc, 0);
        if (genRc != 0) {
            aura_test::fail(__FILE__, __LINE__,
                            stem + " gen failed: " + Aura::readFile(outDir + "/gen.log"));
            continue;
        }
        const std::string cpp = Aura::readFile(outDir + "/" + stem + ".aura.cpp");
        // 物化后的 C++ 类型带模板实参（旧行为生成裸 `Box*` / `lib::Box*` ⇒ g++ 缺模板实参）
        EXPECT_TRUE(cpp.find("Box<int32_t>") != std::string::npos);
        int buildRc = -1, runRc = -1;
        const std::string output = b35CompileAndRun(outDir, buildRc, runRc);
        if (buildRc != 0) {
            aura_test::fail(__FILE__, __LINE__, stem + " g++ build failed; cpp:\n" + cpp);
        } else {
            EXPECT_EQ(runRc, 0);
            EXPECT_TRUE(output.find("7") != std::string::npos);
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// ③ feature-24 批 3.6：泛型 where-bound 接口方法返回类型推断端到端
//    `return v.area()`（别名限定 lib.Shape 与本地接口两版）→ 生成/编译/运行输出 7
// ============================================================
TEST(CodeGenB35, WhereBoundInterfaceMethodReturnRuns) {
    const std::string dir = b35TempDir("whereret");
    // ---- 别名限定接口 `lib.Shape` ----
    b35Write(dir, "wlib.aura", "pub interface Shape { area() -> int }\n");
    b35Write(dir, "wmain.aura",
        "import \"wlib.aura\" as lib\n"
        "type LSq = { s: int }\n"
        "fun (self LSq impl lib.Shape) area() -> int { return self.s }\n"
        "fun useShape(v: <T>) -> T where { T impl lib.Shape } { return v }\n"
        "fun areaOf(v: <T>) -> int where { T impl lib.Shape } { return v.area() }\n"
        "fun areaOfUnann(v: <T>) -> int where { T impl lib.Shape } {\n"
        "    let a = v.area();\n"
        "    return a\n"
        "}\n"
        "fun main(io: Io) {\n"
        "    let sq: LSq = { s = 7 };\n"
        "    let x: LSq = useShape(sq);\n"
        "    io.println(str(areaOf(sq)));\n"
        "    io.println(str(areaOfUnann(sq)))\n"
        "}\n");
    {
        const std::string outDir = dir + "/out_alias";
        const int genRc = b35Aurac(dir + "/wmain.aura", outDir);
        EXPECT_EQ(genRc, 0);
        if (genRc != 0) {
            aura_test::fail(__FILE__, __LINE__,
                            "alias gen failed: " + Aura::readFile(outDir + "/gen.log"));
        } else {
            const std::string hdr = Aura::readFile(outDir + "/wmain.aura.h");
            const std::string cpp = Aura::readFile(outDir + "/wmain.aura.cpp");
            EXPECT_TRUE(hdr.find("ShapeAdapterRef") != std::string::npos);
            EXPECT_TRUE(hdr.find("lib.ShapeAdapterRef") == std::string::npos);
            EXPECT_TRUE(cpp.find("lib.ShapeAdapterRef") == std::string::npos);
            // `return v.area()` 形态由 A2 的 AdapterRef 调用路径承载
            EXPECT_TRUE(hdr.find("ShapeAdapterRef<T>::areaImpl") != std::string::npos);
            int buildRc = -1, runRc = -1;
            const std::string output = b35CompileAndRun(outDir, buildRc, runRc);
            if (buildRc != 0) {
                aura_test::fail(__FILE__, __LINE__, "alias g++ build failed; hdr:\n" + hdr);
            } else {
                EXPECT_EQ(runRc, 0);
                EXPECT_TRUE(output.find("7") != std::string::npos);
            }
        }
    }
    // ---- 本地接口 `Shape`（单文件模式：无 import）----
    b35Write(dir, "lmain.aura",
        "interface Shape { area() -> int }\n"
        "type LSq = { s: int }\n"
        "fun (self LSq impl Shape) area() -> int { return self.s }\n"
        "fun areaOf(v: <T>) -> int where { T impl Shape } { return v.area() }\n"
        "fun main(io: Io) {\n"
        "    let sq: LSq = { s = 7 };\n"
        "    io.println(str(areaOf(sq)))\n"
        "}\n");
    {
        const std::string outDir = dir + "/out_local";
        const int genRc = b35AuracSingle(dir + "/lmain.aura", outDir, "lmain.cpp");
        EXPECT_EQ(genRc, 0);
        if (genRc != 0) {
            aura_test::fail(__FILE__, __LINE__,
                            "local gen failed: " + Aura::readFile(outDir + "/gen.log"));
        } else {
            const std::string cpp = Aura::readFile(outDir + "/lmain.cpp");
            EXPECT_TRUE(cpp.find("ShapeAdapterRef") != std::string::npos);
            EXPECT_TRUE(cpp.find("lib.ShapeAdapterRef") == std::string::npos);
            int buildRc = -1, runRc = -1;
            const std::string output = b35CompileAndRun(outDir, buildRc, runRc);
            if (buildRc != 0) {
                aura_test::fail(__FILE__, __LINE__, "local g++ build failed; cpp:\n" + cpp);
            } else {
                EXPECT_EQ(runRc, 0);
                EXPECT_TRUE(output.find("7") != std::string::npos);
            }
        }
    }
    std::filesystem::remove_all(dir);
}

// ============================================================
// test_main.cpp — Aura 编译器单元测试入口
//
// 运行所有 TEST() / TEST_XFAIL() 用例，输出汇总结果，失败时返回非零退出码（供 CTest 使用）。
// 常驻能力：每用例耗时输出 + 末尾 SLOWEST Top5；普通模式对 compile-heavy 套件使用 4 线程池；
// xfail 失败计 xfailed（不影响退出码），xpass 计 xpassed 并视为失败。
// 启动时切换到项目根目录（builtins/ 所在目录），保证内置模块可被加载。
//
// CLion 集成（2026-12-16）：
//   CLion 的 Google Test 集成用 --gtest_list_tests 列举、--gtest_filter 执行
//   （Windows 下也可能把过滤条件放进 GTEST_FILTER 环境变量）。
//   本入口检测到 gtest 风格参数/环境变量时输出 gtest 兼容格式；普通运行
//   （含旧的 --filter=Suite 路径）保持原有输出不变。
//   配合 test/CMakeLists.txt 的 aura_gtest_marker（libgtest.a）标记库，CLion 会把
//   aura_tests* 识别成 Google Test 目标，可直接在测试树/行内调试单条用例。
//
// 临时目录回退：
//   受限环境里本机进程可能无法在系统 TEMP 建子目录（测试报 Error: cannot write）。
//   入口先探测系统临时目录是否可写；不可写时改用 <项目根>/scripts/_tmp
//   （项目的既有测试域临时目录），并同步 TEMP/TMP 给本进程及子进程。
// ============================================================
#include "test_framework.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#include <windows.h>
#define chdir _chdir
#define aura_getpid _getpid
#else
#include <unistd.h>
#include <sys/types.h>
#endif

#ifndef AURA_PROJECT_ROOT
#define AURA_PROJECT_ROOT "."
#endif

namespace {

// ============================================================
// 临时目录可写性探测与回退
// ============================================================
bool canCreateTempUnder(const std::filesystem::path& base) {
    std::error_code ec;
    const auto probe = base / ("aura_test_probe_" + std::to_string(aura_getpid()));
    std::filesystem::remove_all(probe, ec);
    ec.clear();
    if (!std::filesystem::create_directories(probe, ec) || ec) return false;
    bool writable = false;
    {
        std::ofstream f(probe / "probe.txt", std::ios::binary | std::ios::trunc);
        if (f) {
            f << "ok";
            f.close();
            writable = !f.fail();
        }
    }
    std::error_code rmec;
    std::filesystem::remove_all(probe, rmec);
    return writable;
}

void ensureWritableTemp() {
    std::error_code ec;
    const auto current = std::filesystem::temp_directory_path(ec);
    if (!ec && !current.empty() && canCreateTempUnder(current)) return;

    const std::filesystem::path fallback =
        std::filesystem::path(AURA_PROJECT_ROOT) / "scripts" / "_tmp";
    std::error_code mkec;
    std::filesystem::create_directories(fallback, mkec);
    if (mkec) return;   // 回退也建不了就交给测试自身报错
#ifdef _WIN32
    _putenv_s("TEMP", fallback.string().c_str());
    _putenv_s("TMP", fallback.string().c_str());
    SetEnvironmentVariableW(L"TEMP", fallback.wstring().c_str());
    SetEnvironmentVariableW(L"TMP", fallback.wstring().c_str());
#else
    setenv("TEMP", fallback.string().c_str(), 1);
    setenv("TMP", fallback.string().c_str(), 1);
#endif
}

// ============================================================
// gtest 风格过滤（Suite.Case；支持 * ? 与 :、- 组合，够 CLion 使用）
// ============================================================
std::string getEnv(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

bool globMatch(const std::string& pattern, const std::string& text) {
    size_t p = 0, t = 0;
    size_t star = std::string::npos;
    size_t mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

bool gtestFilterMatches(const std::string& filter, const std::string& fullName) {
    if (filter.empty()) return true;
    std::string positive = filter;
    std::string negative;
    const size_t dash = filter.find('-');
    if (dash != std::string::npos) {
        positive = filter.substr(0, dash);
        negative = filter.substr(dash + 1);
    }
    auto matchesList = [&](const std::string& list) {
        size_t start = 0;
        while (start <= list.size()) {
            const size_t colon = list.find(':', start);
            const std::string part = list.substr(
                start, colon == std::string::npos ? std::string::npos : colon - start);
            if (!part.empty() && globMatch(part, fullName)) return true;
            if (colon == std::string::npos) break;
            start = colon + 1;
        }
        return false;
    };
    if (!positive.empty() && !matchesList(positive)) return false;
    if (!negative.empty() && matchesList(negative)) return false;
    return true;
}

std::string plural(int n, const char* one, const char* many) {
    return std::string(n == 1 ? one : many);
}

void printGtestList(const std::string& filter) {
    std::vector<std::string> suiteOrder;
    std::map<std::string, std::vector<std::string>> cases;
    for (const auto& t : aura_test::registry()) {
        const std::string full = t.suite + "." + t.name;
        if (!gtestFilterMatches(filter, full)) continue;
        if (cases.find(t.suite) == cases.end()) suiteOrder.push_back(t.suite);
        cases[t.suite].push_back(t.name);
    }
    for (const auto& suite : suiteOrder) {
        std::printf("%s.\n", suite.c_str());
        for (const auto& name : cases[suite]) std::printf("  %s\n", name.c_str());
    }
    std::fflush(stdout);
}

// ============================================================
// 运行一条用例（普通模式与 gtest 模式共用）
// ============================================================
void runOneCase(const aura_test::TestCase& t) {
    aura_test::failures().clear();
    try {
        t.fn();
    } catch (const std::exception& e) {
        aura_test::fail(__FILE__, __LINE__,
            std::string("uncaught exception: ") + e.what());
    } catch (...) {
        aura_test::fail(__FILE__, __LINE__, "uncaught unknown exception");
    }
}

struct TestTiming {
    std::string fullName;
    long long ms = 0;
};

long long elapsedMs(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
}

void printSlowest(const std::vector<TestTiming>& timings) {
    if (timings.empty()) return;
    std::vector<TestTiming> sorted = timings;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const TestTiming& a, const TestTiming& b) { return a.ms > b.ms; });
    const size_t n = std::min<size_t>(5, sorted.size());
    std::printf("[  SLOWEST ] %zu slowest tests by elapsed time:\n", n);
    for (size_t i = 0; i < n; ++i)
        std::printf("  %zu. %s - %lld ms\n", i + 1, sorted[i].fullName.c_str(), sorted[i].ms);
    std::fflush(stdout);
}

int runGtest(const std::string& filter) {
    std::vector<std::string> suiteOrder;
    std::map<std::string, std::vector<const aura_test::TestCase*>> groups;
    int total = 0;
    for (const auto& t : aura_test::registry()) {
        const std::string full = t.suite + "." + t.name;
        if (!gtestFilterMatches(filter, full)) continue;
        if (groups.find(t.suite) == groups.end()) suiteOrder.push_back(t.suite);
        groups[t.suite].push_back(&t);
        ++total;
    }
    const int suiteCount = static_cast<int>(suiteOrder.size());
    std::printf("[==========] Running %d %s from %d %s.\n", total,
                plural(total, "test", "tests").c_str(), suiteCount,
                plural(suiteCount, "test suite", "test suites").c_str());
    std::printf("[----------] Global test environment set-up.\n");

    int passed = 0;
    int failed = 0;
    int xfailed = 0;
    int xpassed = 0;
    std::vector<std::string> failedNames;
    std::vector<TestTiming> timings;
    long long totalMs = 0;
    for (const auto& suite : suiteOrder) {
        auto& tests = groups[suite];
        const int n = static_cast<int>(tests.size());
        std::printf("[----------] %d %s from %s\n", n,
                    plural(n, "test", "tests").c_str(), suite.c_str());
        long long suiteMs = 0;
        for (const auto* t : tests) {
            const std::string full = t->suite + "." + t->name;
            std::printf("[ RUN      ] %s\n", full.c_str());
            std::fflush(stdout);
            const auto start = std::chrono::steady_clock::now();
            runOneCase(*t);
            const long long ms = elapsedMs(start);
            timings.push_back(TestTiming{full, ms});
            suiteMs += ms;
            totalMs += ms;
            const bool testFailed = !aura_test::failures().empty();
            if (t->xfail) {
                if (testFailed) {
                    // xfail 失败：计 xfailed，不计 failed、不影响退出码；保留断言失败信息
                    ++xfailed;
                    for (auto& f : aura_test::failures()) {
                        std::printf("%s:%d: Failure\n%s\n", f.file.c_str(), f.line,
                                    f.msg.c_str());
                    }
                    std::printf("[  XFAIL   ] %s (%lld ms, expected failure)\n", full.c_str(), ms);
                } else {
                    // xfail 通过：计 xpassed 并视为失败（退出码非 0、列入失败名单）
                    ++xpassed;
                    ++failed;
                    failedNames.push_back(full);
                    std::printf("[  XPASSED  ] %s (%lld ms)\n", full.c_str(), ms);
                    std::printf("    XPASSED：该用例已修复，请把 TEST_XFAIL 改成 TEST\n");
                }
            } else if (!testFailed) {
                ++passed;
                std::printf("[       OK ] %s (%lld ms)\n", full.c_str(), ms);
            } else {
                ++failed;
                failedNames.push_back(full);
                for (auto& f : aura_test::failures()) {
                    std::printf("%s:%d: Failure\n%s\n", f.file.c_str(), f.line,
                                f.msg.c_str());
                }
                std::printf("[  FAILED  ] %s (%lld ms)\n", full.c_str(), ms);
            }
            std::fflush(stdout);
        }
        std::printf("[----------] %d %s from %s (%lld ms total)\n", n,
                    plural(n, "test", "tests").c_str(), suite.c_str(), suiteMs);
    }
    std::printf("[----------] Global test environment tear-down\n");
    std::printf("[==========] %d %s from %d %s ran. (%lld ms total)\n", total,
                plural(total, "test", "tests").c_str(), suiteCount,
                plural(suiteCount, "test suite", "test suites").c_str(), totalMs);
    std::printf("[  PASSED  ] %d %s.\n", passed,
                plural(passed, "test", "tests").c_str());
    // 常驻 xfail / xpass 汇总（xpassed 已计入 failed 与失败名单）
    if (xfailed > 0)
        std::printf("[  XFAILED ] %d %s.\n", xfailed,
                    plural(xfailed, "test", "tests").c_str());
    if (xpassed > 0)
        std::printf("[  XPASSED  ] %d %s.\n", xpassed,
                    plural(xpassed, "test", "tests").c_str());
    if (failed > 0) {
        std::printf("[  FAILED  ] %d %s, listed below:\n", failed,
                    plural(failed, "test", "tests").c_str());
        for (const auto& name : failedNames)
            std::printf("[  FAILED  ] %s\n", name.c_str());
        std::printf("\n %d FAILED %s\n", failed,
                    plural(failed, "TEST", "TESTS").c_str());
    }
    printSlowest(timings);
    std::fflush(stdout);
    return failed == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char* argv[]) {
    // 切换到项目根目录，使 ModuleManager 能找到 builtins/*.aurai
    if (chdir(AURA_PROJECT_ROOT) != 0) {
        std::fprintf(stderr, "[test] WARNING: cannot chdir to %s\n",
                     AURA_PROJECT_ROOT);
    }
    ensureWritableTemp();

    // 普通参数（兼容既有用法）：--filter=SuiteName 过滤套件
    // CLion Google Test 集成：--gtest_list_tests / --gtest_filter=... / --gtest_color=no
    std::string filter;
    std::string gtestFilter;
    bool gtestMode = false;
    bool gtestList = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--gtest_list_tests") {
            gtestList = true;
            gtestMode = true;
        } else if (a.rfind("--gtest_filter=", 0) == 0) {
            gtestFilter = a.substr(std::strlen("--gtest_filter="));
            gtestMode = true;
        } else if (a.rfind("--gtest_", 0) == 0) {
            gtestMode = true;
        } else if (a.rfind("--filter=", 0) == 0) {
            filter = a.substr(9);
        }
    }
    if (!gtestMode) {
        const std::string envFilter = getEnv("GTEST_FILTER");
        if (!envFilter.empty()) {
            gtestMode = true;
            gtestFilter = envFilter;
        }
    }
    if (gtestMode) {
        if (gtestFilter.empty()) gtestFilter = getEnv("GTEST_FILTER");
        if (gtestFilter.empty()) gtestFilter = "*";
        if (gtestList) {
            printGtestList(gtestFilter);
            return 0;
        }
        return runGtest(gtestFilter);
    }

    auto& tests = aura_test::registry();
    int passed = 0;
    int failed = 0;
    int xfailed = 0;
    int xpassed = 0;
    std::string currentSuite;
    std::vector<TestTiming> timings;
    const auto wallStart = std::chrono::steady_clock::now();

    std::vector<const aura_test::TestCase*> selected;
    for (auto& t : tests) {
        if (!filter.empty() && t.suite != filter) continue;
        selected.push_back(&t);
    }

    // 需要实际调用 aurac/g++/run 的套件：测试主体主要是在子进程里编译运行，可安全并行。
    auto isParallelSuite = [](const std::string& suite) {
        static const std::set<std::string> suites = {
            "CodeGenB35", "CodeGenCrossModule", "CodeGenMeta",
            "CodeGenSpawnCall", "CodeGenSpawnLetCoro", "CodeGenSyncThread",
            "CodeGenPathArgLifetime", "CodeGenFc4G1", "CodeGenFc4G2",
            "CodeGenFc4G3", "CodeGenFc4G4", "CodeGenFc4G6", "CodeGenFc4Xfail",
            "CodeGenFc4RuntimeSafety", "CodeGenFc4N01", "CodeGenFc4ChannelRoot",
        };
        return suites.find(suite) != suites.end();
    };

    struct Outcome {
        long long ms = 0;
        std::vector<aura_test::Failure> failures;
    };
    std::vector<Outcome> outcomes(selected.size());
    auto runIndex = [&](size_t i) {
        const auto start = std::chrono::steady_clock::now();
        runOneCase(*selected[i]);
        outcomes[i].ms = elapsedMs(start);
        outcomes[i].failures = aura_test::failures();   // thread-local 拷贝
    };

    std::vector<size_t> parallelIndices;
    for (size_t i = 0; i < selected.size(); ++i) {
        if (isParallelSuite(selected[i]->suite)) parallelIndices.push_back(i);
        else runIndex(i);   // 其他套件保持主线程串行
    }
    if (!parallelIndices.empty()) {
        constexpr size_t kWorkers = 4;
        const size_t nWorkers = std::min(kWorkers, parallelIndices.size());
        std::atomic<size_t> next{0};
        std::vector<std::thread> workers;
        workers.reserve(nWorkers);
        for (size_t w = 0; w < nWorkers; ++w) {
            workers.emplace_back([&]() {
                for (;;) {
                    const size_t k = next.fetch_add(1);
                    if (k >= parallelIndices.size()) break;
                    runIndex(parallelIndices[k]);
                }
            });
        }
        for (auto& th : workers) th.join();
    }

    for (size_t i = 0; i < selected.size(); ++i) {
        const auto& t = *selected[i];
        const auto& o = outcomes[i];
        const bool testFailed = !o.failures.empty();
        const std::string full = t.suite + "." + t.name;
        timings.push_back(TestTiming{full, o.ms});
        if (t.suite != currentSuite) {
            currentSuite = t.suite;
            std::printf("\n[----------] %s\n", t.suite.c_str());
        }
        if (t.xfail) {
            if (testFailed) {
                // xfail 失败：计 xfailed，不计 failed、不影响退出码；保留断言失败信息
                ++xfailed;
                std::printf("[  XFAIL   ] %s (%lld ms)\n", full.c_str(), o.ms);
                for (auto& f : o.failures) {
                    std::printf("    %s:%d: %s\n", f.file.c_str(), f.line,
                                f.msg.c_str());
                }
            } else {
                // xfail 通过：计 xpassed 并视为失败（退出码非 0、列入失败名单）
                ++xpassed;
                ++failed;
                std::printf("[  XPASSED  ] %s (%lld ms)\n", full.c_str(), o.ms);
                std::printf("    XPASSED：该用例已修复，请把 TEST_XFAIL 改成 TEST\n");
            }
        } else if (!testFailed) {
            ++passed;
            std::printf("[  PASSED  ] %s (%lld ms)\n", full.c_str(), o.ms);
        } else {
            ++failed;
            std::printf("[  FAILED  ] %s (%lld ms)\n", full.c_str(), o.ms);
            for (auto& f : o.failures) {
                std::printf("    %s:%d: %s\n", f.file.c_str(), f.line,
                            f.msg.c_str());
            }
        }
    }

    // 汇总行保持原前缀，追加常驻 xfailed/xpassed（xpassed 已计入 failed）
    std::printf("\n[==========] %d tests, %d passed, %d failed, %d xfailed, %d xpassed\n",
                (int)tests.size(), passed, failed, xfailed, xpassed);
    // 并行模式下 total 为墙钟时间（各 test 的 (N ms) 仍为各自起止耗时，含等待共享 fixture）
    std::printf("[==========] total elapsed: %lld ms\n", elapsedMs(wallStart));
    printSlowest(timings);
    return failed == 0 ? 0 : 1;
}

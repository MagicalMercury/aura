# Aura 测试框架（test/framework）

零外部依赖的单测框架（`test_framework.h` + `test_main.cpp`），由 `test/CMakeLists.txt` 编译为 `aura_tests.exe` 及各分类 `aura_tests_<cat>.exe`。

## 基础用法
```cpp
#include "framework/test_framework.h"

TEST(SuiteName, CaseName) {
    EXPECT_TRUE(cond);
    EXPECT_EQ(a, b);
}
```
断言失败会记录文件/行号/信息并继续汇总；任意失败时进程退出码非 0（供 CTest 使用）。

## xfail / xpass（常驻能力）
`TEST_XFAIL(suite, name)` 注册「预期失败」用例（已知缺陷/暂未支持能力的长期回归网，与具体修复批次无关）：

```cpp
TEST_XFAIL(SuiteName, KnownBrokenCase) {
    // 断言"修复后应成立"的行为
    EXPECT_TRUE(...);
}
```

- **用例失败** → 计 `xfailed`，不计入 `failed`、不影响退出码；保留并打印断言失败信息。
- **用例通过** → 计 `xpassed`，同时计入 `failed`（退出码非 0），并提示把 `TEST_XFAIL` 改成 `TEST`。
- 断言按「修好后的正确行为」写；修复后只需把注册宏 `TEST_XFAIL` 改成 `TEST`（断言不改）。
- 普通模式汇总行：`X tests, P passed, F failed, XF xfailed, XP xpassed`；gtest 模式额外打印 `[  XFAILED ]` / `[  XPASSED  ]` 汇总。
- `xfail` 是 `TestCase` 的常驻字段，`registerTest(..., bool xfail=false)` 也支持直接注册；`TEST_XFAIL` 只是其简写宏。

## 计时与最慢用例
- 每个用例输出耗时 `(N ms)`（`[ PASSED ]`/`[ FAILED ]`/`[ XFAIL ]`/`[ XPASSED ]`）。
- 末尾输出 `[  SLOWEST ] 5 slowest tests by elapsed time:`（最慢 5 个用例名与耗时）。
- 普通模式的 `total elapsed` 是墙钟时间；并行模式下各用例 `(N ms)` 仍为自身起止耗时（可能包含等待共享 fixture 的时间）。

## 并行执行
- 普通模式（无 gtest 参数）对 compile-heavy 套件（CodeGenB35/CrossModule/Meta/SpawnCall/SpawnLetCoro/SyncThread/PathArgLifetime/Fc4G1/G2/G3/G4/G6/Xfail/RuntimeSafety/N01/ChannelRoot）使用 4 工作线程池；其余套件主线程串行。
- gtest/CLion 模式保持串行。
- 线程安全约定：断言失败列表 `failures()` 是 `thread_local`；测试临时工作目录/固定文件必须是 `thread_local` 且带 `pid + thread id` 后缀（例如 `aura_*_work_<pid>_<tid>`）；共享编译夹具使用函数局部 `static`（C++ 线程安全初始化）。
- 测试中调 g++ 编译 Aura 生成码：禁止 `-g`，统一 `-std=gnu++20 -fcoroutines -O0 -w`，并通过 `aura_pch.h` 复用 `aura_rt.h` 预编译头（`aura_test_pch` 构建目标）。

## 运行方式
```powershell
.\test\build\aura_tests.exe                       # 普通模式（并行 + 计时 + Top5）
.\test\build\aura_tests.exe --filter=SuiteName    # 只跑一个套件
.\test\build\aura_tests.exe --gtest_filter=Suite.*  # gtest 兼容模式（串行）
```
运行测试时不要接管道（会显著变慢）；长命令建议放后台执行。

---
type: bug_report
module: src/CodeGen/CodeGen.cpp（import 命名空间别名只发 impl）+ 头文件类型签名
sub_module: 别名 import 的导入类型出现在函数/方法【签名】时，.h 里用了 `lib::Rec` 但 `namespace lib = …` 只在 .cpp（且排在 include 之后）
status:
  - pending_fix
severity:
  - high
discover_date: 2026-12-14
discovered_by: 批 B1 修复时顺带发现（s6fix3-worker）
related_issues:
  - bug-146（别名 import 的构造函数 `lib->C` —— 命名空间别名被当对象）
  - bug-147（非别名 import 不注入命名空间）
  - bug-148（别名 import 跨模块接口身份未限定）
tags:
  - codegen
  - import
  - alias
  - header
---

# [ ] bug-207 —— 别名 import 的导入类型出现在签名：`.h` 用 `lib::Rec`，但 `namespace lib = …` 只在 `.cpp`

> **一句话摘要**：`import "b_lib.aura" as lib` 后写 `fun use(r: lib.Rec, i: lib.Ifacy) -> int`，
> Sema/CodeGen 都通过，生成的头文件声明 `int32_t use(lib::Rec* r_raw, lib::Ifacy i_raw);`，
> 而 `namespace lib = aura_mod_b_lib;` 只出现在 `.cpp` 且**排在 `#include "...h"` 之后**
> ⇒ g++ `error: 'lib' has not been declared`。

## 1. 现象（实测，2026-12-14）

探针：`scripts/_tmp/b21/b1_alias_main.aura`（别名 import `b1_lib.aura`，`Rec` 是 record、`Ifacy` 是 interface）

```
$ .\build\aurac.exe scripts\_tmp\b21\b1_alias_main.aura --cpp scripts\_tmp\b21\b1_alias.cpp -o ...exe
In file included from scripts\_tmp\b21\b1_alias.cpp\b1_alias_main.aura.cpp:1:
scripts\_tmp\b21\b1_alias.cpp\b1_alias_main.aura.h:9:13: error: 'lib' has not been declared
    9 | int32_t use(lib::Rec* r_raw, lib::Ifacy i_raw);
```

生成产物：
- `b1_alias_main.aura.h`（第 9 行）：`int32_t use(lib::Rec* r_raw, lib::Ifacy i_raw);`
- `b1_alias_main.aura.cpp`：第 1 行 `#include "b1_alias_main.aura.h"`，第 2 行才 `namespace lib = aura_mod_b1_lib;`

## 2. 根因

`src/CodeGen/CodeGen.cpp:556-576`：生成翻译单元级命名空间别名的循环，全部写进 **`impl`**（.cpp）；
`header` 只写了 `#include "dep.aura.h"`（:531-545）与 `#pragma once`（:554）。
于是**头文件里的函数/方法签名**用别名 `lib::Rec` 时，`lib` 在该 TU 可见之前就已被使用。

> 对照：非别名 import 的头文件用 `aura_mod_x::Rec`（真实命名空间，由被 include 的依赖 `.h` 提供），
> 所以只有**别名**形态触发。之前 bug-146/147/148 修的是**函数体**内的别名用法（`impl` 侧别名可见），
> 签名（`header` 侧）从未被覆盖——B1 修好伪模板后，签名首次被正确生成成 `lib::Rec`，才暴露本缺陷。

## 3. 影响范围

- **受影响**：`import "..." as lib` + 导入的 **record / interface / enum 类型** 出现在函数/方法**签名**
  （形参类型、返回类型、构造参数等）——头文件里一律写成 `lib::X` ⇒ g++ 报 `'lib' has not been declared`。
- **不受影响**：非别名 import（`aura_mod_x::X`）；别名 import 只把导入类型用在**函数体**内；
  只用导入函数（`lib.fn(...)`）而不把类型写进签名。

## 4. 修法方向

- 最小：在 `header` 的 include 块之后、`#pragma once` 前后（需保持 `test_codegen_meta.cpp:483-485`
  的头前缀断言：首行必须是 `#include "aura.meta.h"`）补发同一组 `namespace lib = aura_mod_x;`
  （内置模块为 `aura_rt::<path>`），即把 :558-576 的别名循环同样写一份到 `header`。
- 或：header 侧的类型名一律用 `aura_mod_x::` 真实命名空间（别名只保留在 impl），
  但要同时改 `importedTypeCppName` 等所有拼名点，改动面大。
- 依赖/前置：无。与 B1 的伪模板修复互补（B1 已修，本缺陷是它暴露出的既有面）。

## 5. 回归验证清单

- [ ] `scripts/_tmp/b21/b1_alias_main.aura` 编译+链接+运行通过（期望输出 `3 + 1 = 4`，与 `b1_main` 同构）
- [ ] 非别名 `scripts/_tmp/b21/b1_main.aura` 产物不变（`aura_mod_b1_lib::Rec`），实跑仍输出 `2`
- [ ] `f15_md5` 基线不漂移（别名别名行仅出现在有别名 import 的模块；基线含别名样例需核）
- [ ] `used/1-6.aura` 6/6

## 6. 附加资源

- 探针：`scripts/_tmp/b21/b1_alias_main.aura`（+ 生成的 `.cpp/` 目录内 `.h/.cpp`）
- 相关缺陷族：bug-146 / bug-147 / bug-148（别名 import 既有面）

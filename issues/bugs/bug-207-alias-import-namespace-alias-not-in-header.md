---
type: bug_report
module: src/CodeGen/CodeGen.cpp（import 命名空间别名只发 impl）+ 头文件类型签名
sub_module: 别名 import 的导入类型出现在函数/方法【签名】时，.h 里用了 `lib::Rec` 但 `namespace lib = …` 只在 .cpp（且排在 include 之后）
status:
  - fixed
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

# [x] bug-207 —— 别名 import 的导入类型出现在签名：`.h` 用 `lib::Rec`，但 `namespace lib = …` 只在 `.cpp`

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

- [x] `scripts/_tmp/b21/b1_alias_main.aura` 编译+链接+运行通过（实测输出 `6`：`r.x + i.m()` = 3+3，与 `b1_main` 同构）
- [x] 非别名 `scripts/_tmp/b21/b1_main.aura` 产物不变（`aura_mod_b1_lib::Rec`），实跑仍输出 `2`（header 无别名行）
- [ ] `f15_md5` 基线不漂移（别名别名行仅出现在有别名 import 的模块；基线含别名样例需核）—— **Lead 跑**
- [ ] `used/1-6.aura` 6/6 —— **Lead 跑**

## 6. 附加资源

- 探针：`scripts/_tmp/b21/b1_alias_main.aura`（+ 生成的 `.cpp/` 目录内 `.h/.cpp`）
- 相关缺陷族：bug-146 / bug-147 / bug-148（别名 import 既有面）

## 8. 修复记录（批 G，2026-12-15）

### 8.1 改动

| 文件:行 | 改动 |
| :-- | :-- |
| `src/CodeGen/CodeGen.cpp:587-595`（生成 TU 级别名的循环，`if (!imp.alias.empty())` 分支） | 在原有 `impl << "namespace " << imp.alias << " = ..."` 旁**同步写一份到 `header`**（同一目标：内置为 `aura_rt::<path>`、用户模块为 `imp.nsName`）。位置在 include 块 + `#pragma once\n\n` 之后、打开模块命名空间之前 ⇒ 头前缀断言（`#include "aura.meta.h"` 首行 / Inline 的 `aura_rt.h` 首行）不动。仅 `alias` 非空时发（含 `as <模块名>`）；非别名 import 不向 header 加任何行 ⇒ 既有 header 逐字节不变。 |
| 单测 `test/codegen/test_codegen_cross_module_family.cpp`（suite `CodeGenCrossModule`） | 新增 `AliasedImportSignatureAliasInHeader`（header 含 `namespace a = aura_mod_modA;` 且在 `a::Pt* p_raw` 之前、别名行在 `#pragma once` 之后）与 `NonAliasedImportHeaderHasNoAliasLine`（非别名 header 仍是 `aura_mod_modA::Pt* p_raw` 且无别名行）。 |

### 8.2 为什么是这个修法

- `mapType` 对带 `namespacePrefix` 的导入类型（`lib.Rec`）一律输出 `alias::X`（TypeMap.cpp:234-259），别名来源只能是用户写的 import 别名；此前这份别名只在 `.cpp` 发且排在 `#include "...h"` 之后 ⇒ 头文件里的签名先用到 `lib`。把同一行提前发到头文件即可，无需改 `mapType` 的 `lib::Rec` 形态（避免铺开改所有拼名点）。
- 别名行重复出现在多个头文件时值相同，C++ 允许同作用域同名 alias 指向同一命名空间的重声明（diamond import 安全）。

### 8.3 验收（探针实跑，`scripts/_tmp/b27/b207*`）

| 探针 | 场景 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `b21/b1_alias_main.aura` | 别名 import + 签名用 `lib.Rec` / `lib.Ifacy` | g++ `'lib' has not been declared`（rc=-1） | 编译链接通过，输出 `6`（rc=0）；header 第 8 行 `namespace lib = aura_mod_b1_lib;`、第 9 行签名 |
| `b21/b1_main.aura` | 非别名 import 对照 | 输出 `2`（rc=0） | 输出 `2`（rc=0）；header 无别名行，签名仍是 `aura_mod_b1_lib::Rec*` |

### 8.4 filter

`CodeGenCrossModule` 33/0（新增 2）、`CodeGenMeta` 11/0、`CodeGen` 377/0；`aura_tests_codegen.exe` 全类 543/0。测试总数 2158 → **2160**（+2 本项单测）。未跑全量 `aura_tests` / md5 / `used 1..6`（Lead 跑）。

---
**当前状态**：`2026-12-15` 已修（批 G，待 Lead 复核/提交）

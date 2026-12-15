---
type: bug_report
module: src/Parser（方法 / impl 声明接收者解析）
sub_module: `fun (self T impl lib.I)` 的 interface 名只收裸 Identifier，别名点号形态解析失败
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-15
related_issues:
  - bug-148
  - bug-171
tags:
  - parser
  - interface
  - cross-module
  - alias
  - impl
---

# [x] bug-209 —— 别名 import 的接口名不能用于 impl 声明（`fun (self LSq impl lib.Shape)` 解析失败）

> **一句话摘要**：`import "lib.aura" as lib` 后，本地 record 用别名限定名实现导入接口
> （`fun (self LSq impl lib.Shape) area() -> int { … }`）在 Parser 就报
> `expected ')' after receiver (got ".")`——`impl` 后的接口名只接受**单个裸 Identifier**。

## 1. 调研背景与发现

- **发现时间**：2026-12-15（批 E1 跨模块 `[Interface]` 列表补测时，`scripts/_tmp/b25/e1y_alias.aura`）
- **触发场景**：E1 跨模块补测按 Lead 裁定测「import 的接口 + 跨模块 record」两种 import 形态。
  非别名形态 `fun (self LSq impl Shape)` 可用（e1y_plain 输出 `len1=1 | len2=2 | sum=13`）；
  别名形态 `fun (self LSq impl lib.Shape)` 解析失败。
- **影响范围**：凡想用别名 import 的接口做 `impl` 的跨模块实现都写不出来（只能改非别名 import
  或把接口声明拉到本模块）。与 bug-148（接口身份精确性）、bug-171（impl 方法单轨适配器）
  的跨模块面相邻，但本条只是 **Parser 语法缺口**。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **Parser**：`src/Parser/DeclParser.cpp:1039-1048` —— `fun (self User impl Greetable)` 的解析：
  ```cpp
  if (match(TokType::Impl)) {
      auto& implTok = consume(TokType::Identifier, "expected interface name after 'impl'");
      decl->implInterface = implTok.lexeme;
      if (match(TokType::Less)) { … 泛型实参 … }
  }
  ```
  只消费**一个** `Identifier`，不接受 `alias . Interface`（`lib` 后遇到 `.` 就走到
  `:1050 consume(TokType::RParen, "expected ')' after receiver")` 报错）。实跑报错：
  ```
  error: expected ')' after receiver (got ".")
  error: expected member name after '.' (got ".")
  error: expected '(' after method name (got ".")
  ```
- **接收者类型侧**：`self LSq` 是本地类型，能正常解析；坏点在 `impl` 后的接口名。
- **Sema / CodeGen 侧（后续面，供修复时一并核对）**：`implInterface` 目前按裸名存储/查表
  （`interfaceImplementations_` / `recordMethodIface_` / `hasIface` / 适配器名
  `safeName(record)+iface`）。若 Parser 开始接受 `alias.Interface`，需同步决定
  `implInterface` 的规范形态（裸名？`alias::Iface`？`aura_mod_x::Iface`？）以及
  `impl` 接口身份是否沿用 bug-148 的精确比较规则，避免把 `lib.Shape` 当本地 `Shape`。

## 3. 影响范围（Scope）

- **受影响**：别名 import 的接口（用户接口；内置接口如 `Stringer`/`Comparable` 不需限定名）在
  `fun (self T impl <限定名>)` 位置 ⇒ 解析失败。同类 `impl` 声明里的带点限定名都受影响。
- **不受影响**（实测对照）：
  - 非别名 import：`fun (self LSq impl Shape) area()` 正常（e1y_plain）；
  - 本模块接口 `fun (self Sq impl Shape)` 正常（E1 探针 e1a/e1b/e1c…）；
  - 本地 record impl 导入接口（非别名）正常（e1y_plain / e2e 的本地用户接口 Desc）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果 | 当前实际结果 | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_tmp/b25/e1y_alias.aura` | 别名 import + 本地 record `impl lib.Shape` | 解析通过并按跨模块 impl 生成 | 3 条 Parser 报错（`expected ')' after receiver (got ".")` 等） | ❌ 复现（bug-209） |
| `scripts/_tmp/b25/e1y_plain.aura` | 非别名 import + 本地 record `impl Shape` | 通过 | `len1=1 \| len2=2 \| sum=13`，exit=0 | ✅ 不误伤 |
| `scripts/_tmp/b25/e2e.aura` | 非别名 import record + 本地**用户接口** `Desc` impl | 通过 | 输出 `d9`，exit=0 | ✅ 不误伤 |
| `scripts/_tmp/b25/e1x_alias.aura` | 别名 import；record/接口都来自 lib（无需 impl 本地） | 通过 | `len1=1 \| len2=3 \| sum=17`，exit=0 | ✅ 对照 |

## 5. 修复方案（Fix Plan）

> ⚠️ 本次仅登记，**不动代码**（Lead 裁定另立）。

- **方向**：Parser 的 `impl` 后接口名改为「可选的 `Identifier` 链（`.`/`::` 限定）」或复用
  `parseType` 的命名类型解析；Sema/ CodeGen 的 `implInterface` 规范化键（建议与 bug-148 的
  接口身份口径一致）——具体由后续修复批设计。
- **判据/回归**：别名 import impl 可用；非别名、本地 impl 与既有适配器名（bug-171 单轨）
  零漂移；`e1y_plain`/`e2e`/`e1x_*` 保持通过。

## 6. 回归验证清单（Regression Checklist）

- [x] `e1y_alias` 编译通过并实跑 `len1=1` / `len2=2` / `sum=13`（rc=0）
- [x] `e1y_plain`（`len1=1/len2=2/sum=13`）/ `e2e`（`d9`）/ `e1x_alias`（`len1=1/len2=3/sum=17`）/ `e1x_plain`（`len1=1/len2=3/sum=17`）保持通过；`e2c`（`str=Pt(7)/direct=Pt(7)`）保持；e2a/e2b 仍为 bug-210 的链接错（不在本条）
- [x] 本模块 `impl Shape` 与非别名 `impl Shape` 产物不变（`e1y_plain` 的 `.h/.cpp` 与 `e1x_lib` 的 `.h/.cpp` 对比旧产物 md5 全同）
- [ ] `aura_tests` 全量 + `used` 回归（Lead 跑）—— 本鲸鱼娘跑了相关族（见 §8.4）

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b25/`
  - `e1x_lib.aura`（`pub interface Shape` + `pub type Sq` + `pub fun (self Sq impl Shape) area()`）
  - `e1y_alias.aura`（别名 import + 本地 `LSq impl lib.Shape`）
  - 对照：`e1y_plain.aura`、`e1x_alias.aura`、`e1x_plain.aura`、`e2e.aura`

## 8. 修复记录（批 G，2026-12-15）

### 8.1 规范形态（先定契约）

- `MethodDecl::implInterface` **规范形态 = 源码限定名**（`lib.Shape`，点号连接），与 Sema
  `InterfaceSemType::name`（`qualifyRecordTypes`：`alias + "." + name`）及 `importExports` 的
  符号名（`lib.Shape`）逐字同构；非别名/本地形态仍是裸名 `Shape`。
- `hasIface` 的模块段对齐按「**显式声明才匹配**」：本地 record 的 `ImplRec.iface` 保留源码原文
  （`lib.Shape`）⇒ 只有精确同名才命中；导入 record 的 impl 来自声明模块（`ImplRec.iface` 恒裸名
  `Shape`）⇒ 只在 `recMod == ifaceMod`（record 与接口同属一个模块）时比裸名。这样：
  本地 `Shape` ≠ `lib.Shape`（bug-148 红线保持）、`impl lib.Shape` 才让 `let s: lib.Shape = sq` 通过。

### 8.2 改动

| 文件:行 | 改动 |
| :-- | :-- |
| `src/Parser/DeclParser.cpp:1042-1052` | `impl` 后接口名从单个 Identifier 改为点号链（`Identifier ('.' Identifier)*`），拼成限定名写入 `implInterface`；泛型实参 `<...>` 解析不变。 |
| `src/Sema/SemAnalyzer.h:823-851` | 重写 `hasIface` 的末段匹配：限定接口名（`lib.Shape`）时本地 record 只认 `r.iface == iface`、导入 record 必须 `recMod == ifaceMod` 才比裸名；无模块段时本地接口要求 `recMod.empty()` 且裸名相等，内置/非别名导入接口按裸名比。保留原 `moduleScoped` 计算与原 ⑫⑬ 红线。 |
| `src/CodeGen/CodeGen.cpp:315-329` | `ifaceAdapterCppName`：接口名前缀（`lib.Shape` → `Shape`）先剥掉再拼适配器名（与 `genRecordToViewIIFE` 从视图 C++ 类型剥段的口径一致），否则会拼出含 `.` 的非法 C++ 名。 |
| `src/CodeGen/CodeGen.cpp:985-1025` | 导入接口适配器生成循环：拆 `ifaceName` 为模块段 + 裸名，按 `imp.alias == ifaceMod` 匹配 import，导出表用**裸名**查 `types`/`typeParams`；别名形态下克隆 `InterfaceSemType` 并把 `name` 限定为 `lib.Shape` 再交给 `genIfaceAdapterFromSemType`（使 `mapSemType` 产出 `lib::Shape`）；adapter 缓存键改用裸名（`rec + ifaceBare`），与本地接口循环同键去重。 |
| 单测 `test/parser/test_parser_decl.cpp`（`ParserDecl`） | 新增 `MethodImplInterfaceQualified`：`fun (self LSq impl lib.Shape) area() -> int` 解析无错且 `implInterface == "lib.Shape"`。 |
| 单测 `test/codegen/test_codegen_cross_module_family.cpp`（`CodeGenCrossModule`） | 新增 `AliasedImplInterfaceLocalRecord`：别名 import + 本地 record `impl lib.Shape` 编译生成 `struct LSqShape` / `lib::Shape view(` / `LSqShape::areaImpl(`，且不写成 `aura_mod_modA::LSqShape`。 |

### 8.3 为什么需要 CodeGen 这两处（不能只改 Parser）

- 只改 Parser 后，`interfaceImplementations_` 的键变成 `lib.Shape`：原导入接口适配器循环用
  `imp.exports->types.find("lib.Shape")` 必 miss ⇒ 适配器 `LSqShape` 不生成 ⇒ `[sq] -> [lib.Shape]`
  与直调都编不过。
- `genIfaceAdapterFromSemType` 的 `baseType = mapSemType(iface)`：导出侧接口名是裸名 `Shape`，
  `importedTypeCppName` 不认别名 import ⇒ 视图类型会退化成裸 `Shape`（本地未声明）⇒ 必须限定成
  `lib.Shape` 才有 `lib::Shape`。
- 适配器名/归属：`ifaceAdapterCppName` 要剥掉别名段才能与 `genRecordToViewIIFE`
  （`safeName(recBare) + ifaceBaseName`）产出的名字一致（`LSqShape`，而不是 `LSqlib.Shape`）。

### 8.4 验收（探针实跑，`scripts/_tmp/b27/b209/`）

| 探针 | 场景 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `b25/e1y_alias.aura` | 别名 import + 本地 `LSq impl lib.Shape` + `[lib.Shape]` 列表 | 6 条错误，首条 `expected ')' after receiver (got ".")` | 编译链接通过，输出 `len1=1` / `len2=2` / `sum=13`（rc=0）；header 含 `namespace lib = aura_mod_e1x_lib;`、`struct LSqShape`、`static lib::Shape view(`；impl 含 `LSqShape::areaImpl(LSq* __owner)` |
| `b25/e1y_plain.aura` | 非别名 `impl Shape` | `len1=1/len2=2/sum=13` | 同；`.h/.cpp` 与 `e1x_lib` 的产物 md5 均与修前一致（零漂移） |
| `b25/e1x_alias.aura` | 别名 import record/接口都来自 lib | `len1=1/len2=3/sum=17` | 同 |
| `b25/e1x_plain.aura` | 非别名对照 | `len1=1/len2=3/sum=17` | 同 |
| `b25/e2e.aura` | imported record + 本地用户接口 impl | `d9` | `d9` |
| `b25/e2c.aura` | 本地 record + 本地 Stringer impl 直调 | `str=Pt(7)/direct=Pt(7)` | 同 |
| `b25/e2a/e2b.aura` | 跨模块 impl 直调（bug-210） | 链接错 `undefined reference to aura_mod_e2lib::Pt::to_string()` | 仍同（bug-210 另案） |

### 8.5 filter

`ParserDecl` 45/0、`aura_tests_parser.exe` 260/0（+1）、`SemaInterfaces` 56/0、`SemaModules` 22/0、
`aura_tests_sema.exe` 881/0、`CodeGenCrossModule` 35/0（+1）、`aura_tests_codegen.exe` 545/0。
测试总数 2164 → **2166**（+2 本项单测）。未跑全量 `aura_tests` / md5 / `used`（Lead 跑）。

### 8.6 遗留 / 边界

- 一个本地 record 若同时 impl 两个**裸名相同**但模块不同的导入接口（`a.Shape` 与 `b.Shape`），
  适配器 C++ 名都会是 `RecShape`（既有命名设计按接口裸名拼，非本批引入）；未在本条处理。
- `where { T impl lib.Shape }` 泛型约束路径里的 `ifaceMethodHasAdapterImpl` / trait 名未做限定名
  归一（本条探针未覆盖，`impl lib.Shape` 的 where 约束属未测边界）。

---
**当前状态**：`2026-12-15` 已修（批 G，待 Lead 复核/提交）

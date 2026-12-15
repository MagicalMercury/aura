---
type: bug_report
module: src/Sema（enum impl 的 E5 例外 / E3 的 impl 放行）＋ src/CodeGen（跨模块 enum impl 方法发射）
sub_module: 导入 enum 上声明 `impl Stringer` ⇒ Sema 放行、CodeGen 往别的模块 enum 发射成员/错 ns 适配器 ⇒ 坏 C++
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-15
related_issues:
  - bug-171
  - bug-209
  - bug-211
tags:
  - sema
  - codegen
  - cross-module
  - enum
  - impl
  - bad-cxx
---

# [x] bug-212 —— 导入 enum 上声明 `impl Stringer`：Sema 放行 + CodeGen 发射坏 C++

> **一句话摘要**：`import "lib.aura"`（`pub enum type Color`）后在主模块写
> `fun (self Color impl Stringer) to_string() -> string { ... }`：修前 Sema 放行（E3 对
> `implInterface` 非空的放行是给「导入 record + 本地 impl」合法适配器形态用的，bug-171；
> E5 又豁免内置 `Stringer`），但 enum 没有可用的跨模块适配器路径 ⇒ CodeGen 往
> `aura_mod_lib::Color` 上发射成员、适配器 ns/owner 错位 ⇒ g++ 一片报错。
> 本地 enum 的 `impl Stringer` 正常（`e5c` 实跑 `Color!`）。
> **修复（批 E5 收尾，2026-12-15，Lead 裁定方向 A）**：把 E3 的「导入类型」判据推广到
> impl 方法 —— 导入 record + 本地 impl 仍合法（e3c），**导入 enum 的 impl 一律拒绝**（含
> Stringer），文案沿用 E3 `cannot define a method on an imported type 'Color'; define it in
> the type's own module`；E5 判据对导入 enum 跳过避免重复诊断（e5l/e5k 各 1 条）。

## 1. 调研背景与发现

- **发现时间**：2026-12-15（批 E5 探针 `scripts/_tmp/b25/e5k.aura` / `e5lib.aura`）
- **触发场景**：
  ```aura
  // e5lib.aura:  pub enum type Color = { Red, Green }
  import "e5lib.aura"
  fun (self Color impl Stringer) to_string() -> string { return "x" }
  fun main(io: Io) { io.println(Color.Red.to_string()) }
  ```
- **实测（修 E5 前后一致，非 E5 引入）**：Sema 零诊断，g++ 报（`out_e5k/e5k.aura.cpp`）：
  ```
  e5k.aura.cpp:21:46: error: 'const struct aura_mod_e5lib::Color' has no member named 'to_string'
  e5k.aura.cpp:29:75: error: cannot convert 'aura_rt::GcObject*' to 'aura_mod_e5lib::Color::_Tag' in initialization
  e5k.aura.cpp:31:25: error: unable to deduce 'auto*' from '__mat_recv'
  e5k.aura.cpp:37:58: error: cannot convert 'aura_mod_e5lib::Color' to 'aura_mod_e5k::Color*'
  ```
- **对照**：
  - `e5c.aura`（**本地** enum `impl Stringer`）：Sema 通过，CodeGen 生成本模块 `struct Color`
    的成员 `Color::to_string() const` + 本模块 `ColorStringer` 适配器 ⇒ 实跑 `Color!`（rc=0）。
  - `e3i.aura`（导入 enum + 本地**裸方法** `fun (self MyColor) tag()`，经本地别名）：
    E3 已拒（`cannot define a method on an imported type 'Color'`）。
  - `e3c.aura`（导入 **record** + 本地 `impl Desc`）：合法（bug-171 适配器
    `PDesc::describeImpl(aura_mod_e5lib::P*)` 在本模块），实跑 `p=5`。

## 2. 根因分析（Root Cause Analysis）

- **Sema 两个放行口叠加**：
  - E3 判据（`DeclChecker.cpp:260-270` 附近）只对 `m->implInterface.empty()` 的裸方法/构造器
    生效，**`implInterface` 非空的 impl 方法一律放行** —— 依据是 bug-171 的合法形态
    「导入 record + 本地接口 impl」发射本模块适配器；
  - E5 判据（`BodyChecker.cpp` 的 impl 一致性校验块）豁免内置 `Stringer`（F6 `str(enum)` 依赖）。
  - 当 receiver 是**导入 enum** 时两条都放行 ⇒ 声明进入 CodeGen。
- **CodeGen 缺 enum 的跨模块 impl 路径**：本地 enum 的 impl 方法能作为 `struct Color` 的成员
  定义（`out_e5c/e5c.cpp:14,97`，enum struct 在本模块头内）；导入 enum 的 enum struct 在依赖
  模块头里，本模块要生成的是跨模块成员/适配器 —— 与 E3 裸方法同族（`aura_mod_lib::Color::...`
  不在本模块命名空间），且适配器 owner/命名空间错位（报错
  `cannot convert 'aura_mod_e5lib::Color' to 'aura_mod_e5k::Color*'`）。
- **是否 E3/E5 回归**：否。E3 前裸方法同样放行；E5 只在 checkMethodBody 加诊断，未动
  impl 方法表/CodeGen。属于「给导入类型加实现」这一族的独立缺口（E3 的 `impl` 放行未区分
  record / enum）。

## 3. 影响范围（Scope）

- **受影响**：导入 enum（非别名 import；别名限定 receiver 现被 Parser 拒，bug-209）上声明
  `impl Stringer`（当前唯一放行的 enum impl 例外）；本地类型别名指向导入 enum 再 impl 预计同族
  （未单独探针）。
- **不受影响**：本地 enum impl Stringer（e5c）；本地 enum 裸方法（e3d）；导入 record + 本地
  impl 任意接口（e3c）；导入 enum 的**调用侧**（`Color.Red` 值/比较/匹配）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果 | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_tmp/b25/e5k.aura` | 导入 `Color` + 本地 `fun (self Color impl Stringer) to_string()` + 直调 | 清晰 Sema 诊断（1 条 E3 文案；直调不级联） | 修前 Sema 放行 + g++ 坏 C++；修后 `error: cannot define a method on an imported type 'Color'; define it in the type's own module`（1 条，rc=1） | ✅ 已修 |
| `scripts/_tmp/b25/e5c.aura` | 本地 enum impl Stringer + 直调 | `Color!` | `Color!`，exit=0 | ✅ 对照（不误伤） |
| `scripts/_tmp/b25/e5l.aura` | 导入 enum + 本地 `impl Desc`（用户接口） | 1 条 E3 文案（不与 E5 叠加） | `error: cannot define a method on an imported type 'Color'; define it in the type's own module`（1 条，rc=1） | ✅ 已修（去重） |
| `scripts/_tmp/b25/e3c.aura` | 导入 record + 本地 `impl Desc` | 合法 `p=5` | `p=5` + `/tmp/a.txt`，exit=0 | ✅ 对照（不误伤） |

## 5. 修复方案（Fix Plan）

> **已按方向 A 落地（Lead 裁定，批 E5 收尾）—— 实际改动与验收见 §8。**

- **方向 A（Sema 拒绝，与 E3 同口径，推荐）**：在 E3 判据里对「receiver 是导入 enum 且
  `implInterface` 非空」也拒绝（E3 的 impl 放行只应给导入 record 的 bug-171 合法适配器；
  enum 没有这条路径）。文案类似
  `cannot define a method on an imported type 'Color'; define it in the type's own module`，
  或复用 E5 思路 `cannot implement interface 'Stringer' for imported enum type 'Color' ...`。
  注意别误伤 e3c（导入 record + 本地 impl）与 e5c（本地 enum impl Stringer）。
- **方向 B（支持跨模块 enum impl Stringer）**：CodeGen 给导入 enum 生成跨模块适配器（owner
  用 `aura_mod_lib::Color*`，方法体生成 `impl` 函数而不往导入 enum struct 塞成员），并让
  `str(enum)`（F6）/直调都能用 —— 工作量中，需先确定 enum 适配器归属模块（与 bug-171
  record 适配器归属 `ifaceAdapterCppName` 同口径）。
- **判据**：e5k 出清晰 Sema 诊断（A）或正确编译运行（B）；e5c/e5l/e3c 不回退；
  `SemaEnum` / `SemaInterfaces` / `CodeGenCrossModule` 不新增红。

## 6. 回归验证清单（Regression Checklist）

- [x] `scripts/_tmp/b25/e5k.aura` 不再落到 g++（1 条 E3 文案，rc=1）
- [x] `e5c`（本地 enum impl Stringer 直调）保持 `Color!`
- [x] `e5l`（导入 enum impl 用户接口）只报 1 条 E3 文案（不与 E5 叠加）
- [x] `e3c`（导入 record + 本地 impl）保持 `p=5`
- [x] `SemaEnum` / `SemaInterfaces` / `SemaFunctions` / `SemaModules` / `CodeGenCrossModule` 全绿

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b25/`
  - `e5lib.aura`（`pub enum type Color = { Red, Green }`）
  - `e5k.aura`（导入 enum + 本地 `impl Stringer`）/ `out_e5k/e5k.aura.cpp`
  - 对照：`e5c.aura`（本地 enum impl Stringer）、`e5l.aura`（导入 enum impl 用户接口，E3 拒）、
    `e3c.aura`（导入 record + 本地 impl）
- **来源**：批 E5 探针补测（E5 实现后实跑确认非 E5 引入）

## 8. 修复记录（批 E5 收尾，2026-12-15，Lead 裁定方向 A）

### 8.1 改动（2 个源文件，沿用 E3 判据、不造第二套）

| 文件:行 | 改动 |
| :-- | :-- |
| `src/Sema/Checker/DeclChecker.cpp`（buildTypeMethods 的 E3 判据块，`m->isConstructor \|\| m->implInterface.empty()` 的 `else` 分支） | 对 `implInterface` 非空的 impl 方法：查 receiver 符号 `type` 是否 `EnumSemType`；是则 **导入 enum** 判定沿用 `importedReceiverDefName`（E3 唯一判据），非空即报 E3 同文案 `cannot define a method on an imported type 'Color'; define it in the type's own module`。**导入 record + 本地 impl 仍放行**（e3c，bug-171 适配器路径）。 |
| 同上（E3 注释） | 更新「必须放行 impl 适配器方法」注释为「只放行导入 record + 本地 impl；导入 enum 的 impl 不放行（bug-212）」。 |
| `src/Sema/Checker/BodyChecker.cpp`（E5 判据块，`if (en)` 内） | 加 `importedReceiverDefName(decl.receiverType).empty()` 条件：**导入 enum 的 impl 已由 E3 判据拒绝 ⇒ E5 跳过**，同一方法只报 1 条（e5l/e5k 要求）；本地 enum（含本地别名指向本地 enum）仍由 E5 报。 |

### 8.2 关键实现细节

- **E3 对导入 enum impl 只报诊断、不 `continue`**：E3 裸方法/构造器的 `continue` 会丢方法注册
  ⇒ 调用点 E013 级联；Lead 要求 `e5k`（含 `Color.Red.to_string()` 直调）= 1 条 E3 文案，
  故该分支报错后**继续走完**方法表登记（方法进 `typeMethods_`，编译已红不影响 CodeGen）。
  - 副作用核对：e5k 不再出现 `'const struct aura_mod_e5lib::Color' has no member named
    'to_string'`（Sema 直接失败，CodeGen 不跑）；`e5l`（无直调）1 条。
- **E5 跳过导入 enum**：避免 e5l 同时命中 E3 + E5（要求只报 1 条）；e5m（本地 enum + Desc
  两方法）仍由 E5 报 1 条。

### 8.3 验收（实测 stdout）

| 探针 | 期望 | 实际 |
| :-- | :-- | :-- |
| `e5k`（导入 enum + 本地 impl Stringer + 直调） | 1 条 E3 文案 | `error: cannot define a method on an imported type 'Color'; define it in the type's own module`（1 条，rc=1） |
| `e5l`（导入 enum + 本地 impl Desc） | 1 条 E3 文案（不叠加 E5） | 同上文案，**1 条**（rc=1） |
| `e5m`（本地 enum + Desc，2 方法） | 1 条 E5 | `error: enum type 'Color' cannot implement interface 'Desc'; ...`（1 条，rc=1） |
| `e5a` / `e5d` / `e5e` / `e5f` | E5 + 修前既有使用点级联（2 条） | 2 条（E5 + 既有 mismatch / argument / `<` 限制 / for-in），与 E5 前一致 |
| `e5h` / `e5i` / `e5j` | 1 条 E5（直调不级联） | 各 1 条 E5（rc=1） |
| `e5c`（本地 enum impl Stringer 直调） | `Color!` | `Color!`，exit=0 |
| `e5g`（enum impl Stringer + `let s: Stringer = Color.Red`） | 1 条既有赋值 mismatch（Stringer 豁免） | 1 条 `type mismatch: cannot assign 'enum Color' to 'interface Stringer'`（rc=1） |
| `e5b`（`str(Color.Red)`） | 维持既有 `str` 报错（F6 待修） | `'str' expects ... (got 'enum Color')`（1 条） |
| `e3c`（导入 record + 本地 impl） | `p=5` | `p=5` + `/tmp/a.txt`，exit=0 |
| `e3a` / `e3e` / `e3h` / `e3i` / `e3f` / `e3k` / `e3l` / `e3m`（E3 拒绝面） | 保持不变 | 方法与构造器文案均不变（裸方法链式 E013 仍在） |
| `e3b` / `e3d` / `e3j`（对照） | 保持 | `2` / `c` / `2`（rc=0） |

### 8.4 filter

`SemaEnum` 53/0、`SemaInterfaces` 56/0、`SemaFunctions` 55/0、`SemaModules` 21/0、
`CodeGenCrossModule` 31/0、`SemaOptional` 155/0、`SemaControlFlow` 22/0（总数 2121 不变）。

---
**当前状态**：`2026-12-15` 已修（批 E5 收尾，随 Lead 复核/提交）

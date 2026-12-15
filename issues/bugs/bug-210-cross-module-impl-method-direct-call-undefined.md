---
type: bug_report
module: src/CodeGen（impl 方法调用点改写）＋ 跨模块 impl 方法名可见性
sub_module: 跨模块 impl 方法直调仍生成 `rec->method()`（bug-171 单轨后方法体在适配器）⇒ 链接 undefined reference
status:
  - fixed
severity:
  - high
discover_date: 2026-12-15
related_issues:
  - bug-145
  - bug-171
  - bug-193
tags:
  - codegen
  - cross-module
  - interface
  - impl
  - link-error
  - regression-suspect
---

# [x] bug-210 —— 跨模块 impl 方法直调链接失败（`aura_mod_lib::Pt::to_string()` 无定义；疑似 bug-171 单轨回归，待 Lead 复核）

> **一句话摘要**：record 在模块 A 定义、`impl Stringer` 的方法体也在 A；模块 B `import A` 后
> 直接调用 `p.to_string()` 生成 `p.get()->to_string()`（调用不存在的成员函数）
> ⇒ `undefined reference to aura_mod_lib::Pt::to_string()`。同文件的 `str(p)` 正常
> （走 `ExprCall` 的 Stringer 适配器 view 分支）。**待 Lead 复核是否为 bug-171 单轨改造的回归**。

## 1. 调研背景与发现

- **发现时间**：2026-12-15（批 E2 / BUG-3 回归复核时，`scripts/_tmp/b25/e2a.aura`、`e2b.aura`）
- **触发场景**：bug-145（跨模块 `str(对象 impl Stringer)`）回归探针中同时调了
  `p.to_string()`（直接方法调用）作为对照；`str(p)` 通过、`p.to_string()` 链接失败。
- **影响范围**：跨模块 record 的 **impl 方法**（方法体在依赖模块、由 bug-171 单轨放进
  适配器 `Adapter::methodImpl`）的**直接方法调用** `p.method()` / `lib.p.method()`。
  不是 `str()` 路径，也不影响本地 impl 的直调。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **报错**（e2a 别名 import；`e2b` 非别名同样）：
  ```
  ld.exe: …: in function `operator()':
  e2a.aura.cpp:43: undefined reference to `aura_mod_e2lib::Pt::to_string()'
  ```
- **生成码**（`e2a.aura.cpp`，`p.to_string()` 位置）：
  ```cpp
  auto _a3_0 = (p.get());
  _rf_0.add((aura_rt::GcObject**)&_a3_0);
  return _a3_0->to_string();
  ```
  即仍按普通成员方法调用；但 bug-171 单轨后 `struct Pt` 里**只剩声明**（定义被搬到
  `PtStringer::to_stringImpl`），所以链接找不到 `Pt::to_string`。
- **调用点改写判据**：`src/CodeGen/ExprMethodCall.cpp:1178-1183`（bug-171）
  `if (auto it = recordMethodIface_.find(recvKey); …)` ⇒ `adapterImplDeclared_` 命中才用
  `Adapter::methodImpl(recv)`；`recvKey` 来自 record 的 `canonicalName`。
- **数据源缺口**：`recordMethodIface_`（+ `adapterImplDeclared_`）只在
  `src/CodeGen/CodeGen.cpp:640` 从**本模块** `program.decls` 的 `MethodDecl` 收集；
  跨模块 impl 的导出（`collectImportedImpls()`，`CodeGen.cpp:397-416`）只并入了
  `interfaceImplementations_`，**没有**并入 `recordMethodIface_`（`CodeGen.cpp:634-639`
  注释自己写明「跨模块 impl 的方法名导出属 S3」）。
  ⇒ 模块 B 调用 `p.to_string()` 时 `recordMethodIface_` 查不到 `Pt.to_string` ⇒ 不替换 ⇒
  裸成员调用 ⇒ 链接失败。
- **为何 `str(p)` 不受影响**：`ExprCall.cpp` 的 `str`/Stringer 分支（bug-145）直接按
  `interfaceImplementations_` 生成适配器 `PtStringer::view(gcConstruct<…>(&…::desc(), p)).to_string()`
  （不走 per-method 直调改写），所以 e2a_str/e2b_str 正常输出 `str=Pt(7)`。

### 2.2 关键逻辑细节

- bug-145 的修复记录 §8.4 曾测得 `direct=Pt(7)`（2026-12-12，即 bug-171 之前）：
  当时 impl 方法还是 record 的成员函数；bug-171（2026-12-13，单轨适配器）把方法体从
  `struct Rec` 移到 `Adapter::methodImpl`，调用点改写只覆盖本模块 impl ⇒ 跨模块直调掉链。
- 本模块 impl 直调正常（e2c：`str=Pt(7) | direct=Pt(7)`）；本地用户接口 impl 也正常
  （e2e：`d9`）。

## 3. 影响范围（Scope）

- **受影响**：跨模块（别名 / 非别名 import）impl 方法的**直接方法调用**（`p.method()` /
  `lib.p.method()`，含方法值? 未测）在链接期失败。`str(p)`、接口视图调用、适配器经
  `genRecordToViewIIFE` 的路径不受影响。
- **不受影响**：本模块 impl 直调；本地 record 本地接口 impl；跨模块**非 impl** 方法调用。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果 | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_tmp/b25/e2a.aura` | 别名 import；`p.to_string()` 直调（+`str(p)`） | `str=Pt(7)` / `direct=Pt(7)` | `str` 行 OK；链接 `undefined reference to aura_mod_e2lib::Pt::to_string()` | ❌ 复现 |
| `scripts/_tmp/b25/e2b.aura` | 非别名 import 同场景 | 同上 | 同上（链接错） | ❌ 复现 |
| `scripts/_tmp/b25/e2c.aura` | 本地 record + 本地 Stringer impl 直调 | 正常 | `str=Pt(7) \| direct=Pt(7)`，exit=0 | ✅ 不误伤 |
| `scripts/_tmp/b25/e2e.aura` | imported record + 本地用户接口 impl | 正常 | `d9`，exit=0 | ✅ 对照 |

## 5. 修复方案（Fix Plan）

> ⚠️ 本次仅登记，**不动代码**（Lead 裁定另立；待 Lead 复核是否 bug-171 回归）。

- **方向 A（补数据源）**：把导入模块 `exports->impls` 的 impl 方法名并入 `recordMethodIface_`
  （键归一：非别名裸名 / 别名 `<alias>::`，与 `interfaceImplementations_` 同构），并在
  调用点改写时允许落 `Adapter::methodImpl`（跨模块 impl 的适配器由声明模块生成——需与
  bug-171 的适配器归属 `ifaceAdapterCppName` 口径对齐，别生成错模块名）。
- **方向 B**：若 171 的「跨模块 impl 方法名导出属 S3」明确排后，可先让 Sema/CodeGen 对
  该形态给清晰诊断（而不是 ld 报错）。
- **判据**：e2a/e2b 加回 `direct=Pt(7)` 通过；e2a_str/e2b_str/e2c/e2e 不变；
  `str()` 产物零漂移。

## 6. 回归验证清单（Regression Checklist）

- [x] `scripts/_tmp/b25/e2a.aura`：`str=Pt(7)` 与 `direct=Pt(7)` 均通过（exit=0）
- [x] `scripts/_tmp/b25/e2b.aura`：同上（`str=Pt(7)` / `direct=Pt(7)`，exit=0）
- [x] `e2c`（`str=Pt(7)/direct=Pt(7)`） / `e2d`（`str=Pt2(9)/direct=Pt2(9)`） / `e2d_str`（`str=Pt2(9)`） / `e2e`（`d9`） / `e2a_str`/`e2b_str`（`str=Pt(7)`）保持通过
- [x] `CodeGen` 377/0 / `CodeGenCrossModule` 37/0 / `aura_tests_codegen.exe` 547/0 / `SemaFunctions` 55/0
- [ ] `aura_tests` 全量 + `used` 回归（Lead 跑）—— 本鲸鱼娘跑了相关族（见 §8.4）

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b25/`
  - `e2lib.aura`（`pub type Pt` + `pub fun (self Pt impl Stringer) to_string()`）
  - `e2a.aura`（别名 import + `p.to_string()`）/ `e2b.aura`（非别名）
  - 生成码：`out_e2a/e2a.aura.cpp:43` 的 `return _a3_0->to_string();`（`_a3_0 = p.get()`）
  - 对照：`e2c.aura`、`e2e.aura`、`e2a_str.aura`、`e2b_str.aura`
- **来源**：E2（BUG-3）回归复核；bug-145 §8.4 的 `direct=Pt(7)` 记录为 bug-171 之前实测

## 8. 修复记录（批 G，2026-12-15）

### 8.1 结论：是 bug-171 单轨的回归面（数据源缺口），按方向 A 修复

- bug-171 把 impl 方法体从 `struct Pt::to_string` 搬进 `PtStringer::to_stringImpl`（模块 A 生成），
  但调用点改写表 `recordMethodIface_` 只在 CodeGen 第一遍从**本模块** `program.decls` 收集
  ⇒ 模块 B 的 `p.to_string()` 查不到 ⇒ 不替换 ⇒ 发 `p.get()->to_string()`（成员只有声明）⇒ 链接 undefined。
- 采用**方向 A（补数据源）**，且不并进 `recordMethodIface_`：后者语义是「本模块有 impl 方法体」，
  被 `ifaceAdapterCppName` / `genRecordToViewIIFE` / 适配器生成守卫用来判「适配器在本模块」；
  并进去会把依赖模块的适配器误当本模块的（bug-171 归属判据）。

### 8.2 改动

| 文件:行 | 改动 |
| :-- | :-- |
| `src/CodeGen/CodeGen.h:2234-2249` | 新增两张表 + 两个成员函数：`importedImplMethodIface_`（recKey → 方法 → 接口；键归一 = `alias::recordKey` / 裸 `recordKey`，与 `interfaceImplementations_` 同构）、`importedImplAdapters_`（`recKey + "." + method`，依赖模块适配器确实声明过 `Impl` 的门槛）、`collectImportedImplAdapters()`、`importedImplAdapterCppName(recordKey, ifaceName)`。 |
| `src/CodeGen/CodeGen.cpp:437-483` | 实现 `collectImportedImplAdapters`（遍历 `imports_[].exports->impls`，对每条 `ImplRec.implDecl` 用 `ifaceMethodHasAdapterImpl(rec.iface, method)` 判「A 的适配器是否真声明过 Impl」——与模块 A 的适配器生成同判据，跳过默认/CppBridge/自由泛型方法）与 `importedImplAdapterCppName`（`importedRecordNs(recKey)` + `::` + `safeName(裸 Rec 名) + 裸接口名`；别名 recKey `lib::Pt` 不能直接拼 `lib::PtStringer`）。 |
| `src/CodeGen/CodeGen.cpp:786-788` | 在 `allIfaces_` 装填之后调用 `collectImportedImplAdapters()`（判据要读 allIfaces_；不能提前到 `collectImportedImpls`）。 |
| `src/CodeGen/ExprMethodCall.cpp:1186-1198` | 直调分派：本模块 `recordMethodIface_` 未命中时补查 `importedImplMethodIface_`（过 `importedImplAdapters_` 门槛），命中则 `implAdapterFull = importedImplAdapterCppName(recvKey, iface)`；后续既有 `Adapter::methodImpl(recv, args)` 发射与实参根化逻辑不变。 |
| 单测 `test/codegen/test_codegen_cross_module_family.cpp`（`CodeGenCrossModule`） | 新增 `ImportedImplMethodDirectCallUsesModuleAdapter`（别名）与 `NonAliasedImportedImplMethodDirectCallUsesModuleAdapter`（非别名）：B 生成 `aura_mod_modA::PtStringer::to_stringImpl(`，不再有 `->to_string()`。 |

### 8.3 为什么这不是「大改模型」（评估结论）

- 不改 `recordMethodIface_` / `adapterImplDeclared_` 的既有语义、不改适配器生成/归属、不动解析器/Sema，
  只补一张导入侧分派表 + 一个命名 helper + 一个调用点 fallback。风险面：`ExprMethodCall` 直调。
- 适配器名称/归属复用 bug-171 的不变式「适配器生成模块 = impl 声明模块 = record 的模块」；
  `importedRecordNs` 已处理别名/非别名两种 recKey 形态。

### 8.4 验收（探针实跑，`scripts/_tmp/b27/b210/`、`f210/`）

| 探针 | 场景 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `b25/e2a.aura` | 别名 import Pt + `str(p)` + `p.to_string()` | `str=Pt(7)` 通过；链接 `undefined reference to aura_mod_e2lib::Pt::to_string()` | 编译链接通过：`str=Pt(7)` / `direct=Pt(7)`（rc=0）；生成 `aura_mod_e2lib::PtStringer::to_stringImpl(_a3_0)` |
| `b25/e2b.aura` | 非别名同场景 | 同上链接错 | 编译链接通过：`str=Pt(7)` / `direct=Pt(7)`（rc=0） |
| `b25/e2a_str.aura` / `e2b_str.aura` | 只 `str(p)` | `str=Pt(7)` rc=0 | 不变（产物零漂移） |
| `b25/e2c.aura` | 本地 record + 本地 Stringer impl 直调 | `str=Pt(7)/direct=Pt(7)` | 同 |
| `b25/e2d.aura` / `e2d_str.aura` | imported record + 本地 Stringer impl | `str=Pt2(9)/direct=Pt2(9)`、`str=Pt2(9)` | 同 |
| `b25/e2e.aura` | imported record + 本地用户接口 impl | `d9` | 同 |
| `b27/f210/f210a.aura` / `f210b.aura`（新增） | 跨模块**用户接口** impl 直调（别名/非别名，含带参 `scaled(3)`） | （修前同型链接错） | `str=Pair(4)` / `direct=Pair(4)` / `area=16` / `scaled=48`（rc=0） |
| `b27/f210/f210m.aura`（新增） | 方法值 `let f = p.to_string` | — | **仍链接失败**（`__c->cap_recv->to_string()`）：属独立缺陷，已登记 **bug-216**（pending_fix），不在本条范围 |

### 8.5 filter

`CodeGenCrossModule` 37/0（+2）、`CodeGen` 377/0、`aura_tests_codegen.exe` **547/0**、`SemaFunctions` 55/0。
测试总数 2166 → **2168**（+2 本项单测）。未跑全量 `aura_tests` / md5 / `used`（Lead 跑）。

### 8.6 遗留

- **bug-216**（新登记）：跨模块 impl 方法作**方法值**（`let f = p.to_string`）仍生成 `cap_recv->to_string()`
  ⇒ 链接失败（另一个闭包包装路径 `genCallableObjValueWrap` kind3 只查本模块表；`genErasedWrap` kind3 亦同型）。
  已有探针 `scripts/_tmp/b27/f210/f210m.aura` 与笔记。
- 一个本地 record 同时有本模块对导入 record 的 impl 与该项导入 impl 的同名方法冲突属既有语义边界，未触及。

---
**当前状态**：`2026-12-15` 已修（批 G，待 Lead 复核/提交）

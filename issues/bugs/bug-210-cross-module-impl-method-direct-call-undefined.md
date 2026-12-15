---
type: bug_report
module: src/CodeGen（impl 方法调用点改写）＋ 跨模块 impl 方法名可见性
sub_module: 跨模块 impl 方法直调仍生成 `rec->method()`（bug-171 单轨后方法体在适配器）⇒ 链接 undefined reference
status:
  - pending_fix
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

# [ ] bug-210 —— 跨模块 impl 方法直调链接失败（`aura_mod_lib::Pt::to_string()` 无定义；疑似 bug-171 单轨回归，待 Lead 复核）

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

- [ ] `scripts/_tmp/b25/e2a.aura`：`str=Pt(7)` 与 `direct=Pt(7)` 均通过（exit=0）
- [ ] `scripts/_tmp/b25/e2b.aura`：同上
- [ ] `e2c`（本地） / `e2d_str`（imported record + 本地 Stringer impl）/ `e2e` 保持通过
- [ ] `CodeGen` / `CodeGenCrossModule` / `SemaFunctions` 全绿
- [ ] `aura_tests` 全量 + `used` 回归（Lead 跑）

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b25/`
  - `e2lib.aura`（`pub type Pt` + `pub fun (self Pt impl Stringer) to_string()`）
  - `e2a.aura`（别名 import + `p.to_string()`）/ `e2b.aura`（非别名）
  - 生成码：`out_e2a/e2a.aura.cpp:43` 的 `return _a3_0->to_string();`（`_a3_0 = p.get()`）
  - 对照：`e2c.aura`、`e2e.aura`、`e2a_str.aura`、`e2b_str.aura`
- **来源**：E2（BUG-3）回归复核；bug-145 §8.4 的 `direct=Pt(7)` 记录为 bug-171 之前实测

---
**当前状态**：`2026-12-15` 登记（pending_fix；**待 Lead 复核 / 疑似 bug-171 回归**）

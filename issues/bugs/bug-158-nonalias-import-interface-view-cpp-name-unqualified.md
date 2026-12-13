---
type: bug_report
module: src/CodeGen（接口视图物化 / 适配器命名）
sub_module: 非别名 import 的跨模块接口视图 C++ 名限定
status:
  - fixed
severity:
  - high
discover_date: 2026-12-12
discovered_by: plan/COMPILER_ISSUES.md §4 C（外部 Linux 构建实测）+ Lead 本机复现为**坏 C++**
related_issues:
  - bug-148（同族：别名 import 的跨模块接口身份/适配器名未限定 —— 已修）
  - bug-147（同族：跨模块符号归属信息在生成阶段丢失）
tags:
  - codegen
  - cross-module
  - interface
  - import
  - unqualified-name
---

# [x] bug-158 —— 非别名 import 时跨模块 `str(record)` 生成裸接口视图名，g++ 硬失败

> **一句话摘要**：`import "lib.aura"`（非别名）后对 lib 的 `record` 调 `str(a)`，
> 生成的 C++ 是 `AStringer::view(aura_rt::gcConstruct<AStringer>(&AStringer::desc(), a))` ——
> 视图类型名 **`AStringer` 没加模块命名空间**，而真名是 `aura_mod_lib::AStringer` ⇒
> `error: 'AStringer' has not been declared`。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（外部报告 `../../plan/done/COMPILER_ISSUES.md` §4 C 说「非别名仍报
  `does not implement 'to_string'`，位置 0:0」；Lead 本机实测发现**报告方的现象已经不复现**，
  但换成了一个**更糟的形态**：Sema 全过，CodeGen 产出坏 C++）
- **触发场景**：
  ```aura
  // e5_lib.aura
  pub type A = { v: int }
  pub fun (self A) A(v: int) { self.v = v }
  pub fun (self A impl Stringer) to_string() -> string { return "A(" + str(self.v) + ")" }

  // e5_main.aura
  import "e5_lib.aura"
  fun main(io: Io) {
      let a = A(1)
      io.println(str(a))
  }
  ```
- **影响范围**：非别名 import（无 `as`）下，凡需要把跨模块 record **隐式装箱成接口视图**的位置：
  `str(obj)`、`where T impl X` 实参、`let s: Iface = obj`、接口类型形参传递。
- **对照**：**别名形态工作正常**（bug-148 已修）；本 bug 是同一族的**非别名分支缺口**。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **Sema 侧**：通过（`importedImplKeys_` 已让「借来的 impl」不被误报，见 bug-147 修复），
  `str(a)` 推成 `Stringer` 接口值 ⇒ 无诊断。
- **CodeGen 侧（坏 C++ 产出点）**：`e5_main.aura.cpp:15-20` 生成
  ```cpp
  auto _a0_0 = (a.get());
  return AStringer::view(aura_rt::gcConstruct<AStringer>(&AStringer::desc(), _a0_0)).to_string();
  ```
  ⇒ 视图类型名 + `desc()` + `gcConstruct<>` 三处都是**裸名**。
- **对照实现**：`src/CodeGen/CodeGen.cpp:189` `importedTypeCppName()` 与非别名/别名分支
  （`:216` 起注释「别名必须逐字匹配」）为**命名类型**补了 `ns::`，但「`record` + `impl Iface`
  ⇒ 视图类型 `RecIface`」这条物化链没有走同一函数，或走了但名字不含模块段。

### 2.2 关键逻辑细节

- 视图类型的 C++ 名是 `<Rec名><Iface名>` 拼出来的（如 `A` + `Stringer` ⇒ `AStringer`），
  **不是**导出表里的符号名 ⇒ 天然绕过 `importedTypeCppName` 的「查导出表」路径。
  这正是「同一语义在多处各写一遍」的复发点（与 bug-147/148 同族）。
- 单源化方向：把「record + impl 接口 ⇒ 视图 C++ 名」收成一个 helper，
  内部按「接收者 record 的归属模块」决定要不要前缀 + 前缀是什么（别名逐字、非别名用模块名）。

## 3. 影响范围（Scope）

- **受影响**：非别名 import 的跨模块接口装箱（`str` / 接口标注 / where 实参）。
- **不受影响**：同模块内接口装箱（既有单测覆盖）、别名 import（bug-148 已修）、
  接口**调用**形态（`lib.toString(x)` 等已通）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果（修复前） | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_ci_probe/e5_main.aura` | 非别名 import + `str(A(1))` | 编过，输出 `A(1)` | ❌ g++ 三处 `'AStringer' has not been declared` | 复现 |
| `scripts/_ci_probe/e4_main.aura` | 非别名 import + 构造函数 `C(7)` | 编过，输出 `7` | ✅ 输出 `7` | 对照：ctor 限定已修 |
| 别名形态 `import "..." as lib` + `str(...)` | 别名 import | 编过 | ✅ | 对照：bug-148 |

## 5. 修复方案（Fix Plan）

- **修复位置**：接口视图物化链路（`src/CodeGen/CodeGen.cpp` 的 `importedTypeCppName` /
  `isImportedIfaceViewTypeName` 邻域，及 `ExprCall.cpp` / `UnionBoxing.cpp` / `DeclGen.cpp`
  里 `adapter + "::view(...)"` 的产出点）。
- **修复逻辑**：
  1. 找到「`record` ⇒ 视图类型 C++ 名」的**所有**生成点（grep `::view(` / `gcConstruct<`）；
  2. 收一个 helper：输入接收者 record 的 Sema 名（可能带 `alias.` 前缀或裸名），输出**带模块命名空间**
     的视图 C++ 名；
  3. 非别名形态用模块名（`exports` 里可得 `aura_mod_<module>`），别名形态沿用现有逐字匹配；
  4. **禁止**在各生成点就地拼字符串（否则复发）。
- **配套**：补 product-level 单测（断言生成代码含 `aura_mod_...::XxxIface`），不能只断言「编译通过」。

## 6. 回归验证清单（Regression Checklist）

- [ ] `e5_main.aura` 编过且输出 `A(1)`
- [ ] 别名形态 `str(obj)` 单测保持绿
- [ ] `aura_tests` 全量基线不下降
- [ ] 跨模块 A/B 产物（24 个）保持逐字节一致，或**纯增量**差异已解释
- [ ] `example/used/1-6.aura` 全量回归

## 7. 附加资源与产物

- **复现目录**：`scripts/_ci_probe/`（`e5_lib.aura` / `e5_main.aura`）
- **来源报告**：`../../plan/done/COMPILER_ISSUES.md` §4 C

---
**当前状态**：2026-12-12 **已修复**（适配器名全部收口到 `recordCppName` 单源；同模块/别名产物零漂移）

---

## 8. 修复记录（2026-12-12）

### 8.1 单源化结论（把 §2.2 的「单源化方向」写实）

`<Rec><Iface>` 适配器名**不再就地拼接**，record 段一律过
[`CodeGenerator::recordCppName`](src/CodeGen/CodeGen.cpp#L246)（bug-155 引入的唯一加工点）：

```cpp
std::string adName = recordCppName(safeName(recName)) + "Stringer";
```

`recordCppName` 的三条分支恰好覆盖全部情形，**不需要**在调用点再判一次：

| 输入 canonicalName | 输出 | 产物 |
| :--- | :--- | :--- |
| `lib.A`（别名） | `safeName` → `lib::A` → 含 `::` ⇒ 原样 | **逐字节不变**（`lib::AStringer`） |
| `A`（非别名跨模块） | 查 `importedRecordNs` ⇒ `aura_mod_xxx::A` | **新增限定**（`aura_mod_xxx::AStringer`） |
| `A`（本模块） | `registeredTypes_` 命中 ⇒ 原样 | **逐字节不变**（`AStringer`） |

⚠️ `importedRecordNs` 是经 `imports_` 查到的**真实 `nsName`**（模块可有 `module` 声明改名），
不是硬编码 `aura_mod_` 前缀 —— 满足简报红线 2。
`safeName` 必须在 `recordCppName` **之前**：`lib.A` 得先变成 `lib::A` 才会走「含 `::` 原样」分支。

### 8.2 七个拼装点的审计表（逐个判断，不留沉默缺口）

| # | 位置 | 形态 | 处置 |
| :--- | :--- | :--- | :--- |
| 1 | `ExprCall.cpp:397`（原 :387） | `str(record)` 的 Stringer 适配器 | **改**（本 bug 的坏产出点） |
| 2 | `StmtControl.cpp:481-482` | `for-in` over `record impl Iterator` 的适配器名 + `_ar` 类型 | **改**（实测跨模块可达且同样坏） |
| 3 | `ExprCall.cpp:578-579` | 接口**形参**位置（本模块函数）的适配器名 + `_ar` 类型 | **改**（预防性统一；见 8.3 的「当前不可达」说明） |
| 4 | `UnionBoxing.cpp:155/165` | 接口**标注**物化（`let s: Iface = rec`）的视图名 | **不改**：已是单源（bug-147 L3 直接查 `importedRecordNs`，`recNs` 为空 = 本模块） |
| 5 | `DeclGen.cpp:533` | **定义侧**（生成 `struct <Rec><Iface>` 本身） | **不改**：该 struct 就长在依赖模块自己的 `namespace aura_mod_x { }` 内，裸名**正确**（C++ 里它就叫 `aura_mod_x::AStringer`，定义处不需要自限定） |
| 6 | `ExprCall.cpp:592-593` 邻域 | 闭包实现接口的 `<iface>Func::view(...)` | **不改**：`<iface>Func` 是**内置接口族**（`aura_rt::` 命名空间）的闭包适配器，不含 record 段 ⇒ 无模块归属歧义 |
| 7 | `ExprCall.cpp:392-393` / `:575-577` 等 `adName` 的三次使用 | `::view(` / `gcConstruct<>` / `::desc()` | **随 #1/#2/#3 的 `adName` 变量一起修好**（同一变量，无独立拼装点） |

### 8.3 第二个问题：`ExprCall.cpp:578` 的当前可达性（**结论：不可达**，但要写清）

接口形参位置的装箱由 `fnInterfaceParams_` 驱动，而该表**只登记本模块函数的接口形参**。
实测（自建探针 `scripts/_tmp/t3/t3_{lib,main}.aura`：`useShow(a)` 跨模块传 `A` 给 `Show` 形参）：

```cpp
// 实测产物（修前就已是这样）：
return aura_mod_t3_lib::useShow(_a0_0);      // 裸实参，根本没进装箱分支
// g++: could not convert '_a0_0' from 'aura_mod_t3_lib::A*' to 'aura_mod_t3_lib::Show'
```

⇒ 这是**另一个独立缺口**（跨模块函数的接口形参未装箱），不是命名问题，**不在本 bug 范围**。
本节 #3 的改动因此当前不可达，属于「同一语义一个出口」的预防性统一（不修则将来
`fnInterfaceParams_` 扩到跨模块时会再漏一次）。**建议单独立 bug 登记该缺口**（本批禁改其它笔记，
故只在此记录）。

### 8.4 验收探针（探针内容未改动）

```
e5_main.aura   → A(1)      ← 修前：g++ 三处 'AStringer' has not been declared
e5a_main.aura  → A(1)      ← 别名对照，未变
e4_main.aura   → 7         ← 非别名 ctor 对照，未变
```

产物形态（`str` 分支）：
```cpp
// e5（非别名，修复后）
aura_mod_e5_lib::AStringer::view(aura_rt::gcConstruct<aura_mod_e5_lib::AStringer>(&aura_mod_e5_lib::AStringer::desc(), _a0_0)).to_string()
// e5a（别名，修复后 —— 与修复前逐字相同）
lib::AStringer::view(aura_rt::gcConstruct<lib::AStringer>(&lib::AStringer::desc(), _a0_0)).to_string()
```

**额外验证的第三个形态**（#2 修复）：`scripts/_tmp/t3/t3it_{lib,main}.aura`
（跨模块 `record impl Iterator<int>` + `for x in Fib(3)`）：
修前 g++ 报 `'Fib' was not declared` + `'FibIterator' was not declared`（各数处），
修后输出 `1 / 2 / 3`。

### 8.5 新增单测（`test/codegen/test_codegen_cross_module_family.cpp`，3 条；既有断言零改动）

| 测试 | 断言要点 |
| :--- | :--- |
| `NonAliasedImportStrRecordAdapterQualified` | 三处（`::view(` / `gcConstruct<>` / `::desc()`）都是 `aura_mod_modA::AStringer`；**反面**断言无裸 `AStringer` |
| `AliasedImportStrRecordAdapterUnchanged` | 别名形态必须逐字是 `a::AStringer`，且**不出现** `aura_mod_modA::AStringer` |
| `NonAliasedImportIteratorForInAdapterQualified` | `aura_mod_modA::FibIterator` + `aura_mod_modA::Fib* _ar`；反面断言无裸 `Fib* _ar` |

### 8.6 回归（真实输出）

- `aura_tests` **2064 / 2064 / 0**（2061 + 3）
- 产物 md5 基线 **22 / 22**（**同模块 / 别名产物逐字节不变的直接证据**）
- `used/1..6` **6 / 6**
- `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变

### 8.7 红线自查

1. **同模块 / 别名产物逐字节不变**：`md5 22/22` 全 PASS；`AliasedImportStrRecordAdapterUnchanged`
   与既有 `AliasedImportInterfaceView` / `NonAliasedImportInterfaceView` / `LocalRecordToLocalInterfaceUnaffected`
   等断言全绿且**一行未改**。
2. **不硬编码 `aura_mod_`**：全部经 `recordCppName` → `importedRecordNs` → `imports_[].nsName`。
3. **不动 Sema**：`git status` 无 `src/Sema/`。
4. **不用 `using` 补丁**：纯命名限定，无新增声明。
5. **禁碰清单**：`git status` 无 `example/`、无 `scripts/_f15_md5/baseline.json`、无
   `src/Parser/`、无 `src/Module/`、无 `src/main.cpp`、无其它 bug 笔记。

### 8.8 遗留

- 8.3 的「跨模块函数的接口形参未装箱」是**独立缺口**，建议单独登记（本批只记录不改）。
- `ExprCall.cpp:578` 的预防性统一当前不可达、无法用探针直验，只由代码同源 + 单测其它两处佐证。

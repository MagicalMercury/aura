---
type: bug_report
module: src/CodeGen（接口视图物化 / 适配器命名）
sub_module: 非别名 import 的跨模块接口视图 C++ 名限定
status:
  - pending_fix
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

# [ ] bug-158 —— 非别名 import 时跨模块 `str(record)` 生成裸接口视图名，g++ 硬失败

> **一句话摘要**：`import "lib.aura"`（非别名）后对 lib 的 `record` 调 `str(a)`，
> 生成的 C++ 是 `AStringer::view(aura_rt::gcConstruct<AStringer>(&AStringer::desc(), a))` ——
> 视图类型名 **`AStringer` 没加模块命名空间**，而真名是 `aura_mod_lib::AStringer` ⇒
> `error: 'AStringer' has not been declared`。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（外部报告 `plan/COMPILER_ISSUES.md` §4 C 说「非别名仍报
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
- **来源报告**：`plan/COMPILER_ISSUES.md` §4 C

---
**当前状态**：2026-12-12 调研完成（待修复）

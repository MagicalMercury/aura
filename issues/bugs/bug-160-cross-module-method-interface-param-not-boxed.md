---
type: bug_report
module: src/CodeGen（接口形参装箱）+ src/Sema（导出）
sub_module: 跨模块**方法**的接口形参未登记（`methodInterfaceParams_` 只含本模块）
status:
  - pending_fix
severity:
  - high
discover_date: 2026-12-12
discovered_by: Lead（bug-159 修复后主动排查同族兄弟缺口，独立复现）
related_issues:
  - bug-159（**同一族的函数侧**，已修：`ModuleExports::funcIfaceParams`）
tags:
  - codegen
  - cross-module
  - interface
  - method
  - argument-boxing
---

# [ ] bug-160 —— 跨模块**方法**的接口形参从不装箱（函数侧已由 bug-159 修复，方法侧仍漏）

> **一句话摘要**：`lib` 里 `pub fun (self Box) give(s: Show) -> string`，main 里 `b.give(a)`（a 是
> `lib.A impl Show`）—— 生成 `_a0_0->give(_a0_1)`，`A*` 直怼 `Show` 视图 ⇒
> g++ `cannot convert 'aura_mod_lib::A*' to 'aura_mod_lib::Show'` ⇒ **跨模块调用带接口形参的方法 100% 硬失败**。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（bug-159 修完后，Lead 主动排查「同族的另一条路 —— 方法」时发现）
- **触发场景**：

  ```aura
  // t5_lib.aura
  pub interface Show { show() -> string }
  pub type A = { v: int }
  pub fun (self A) A(v: int) { self.v = v }
  pub fun (self A impl Show) show() -> string { return "A(" + str(self.v) + ")" }
  pub type Box = { w: int }
  pub fun (self Box) Box(w: int) { self.w = w }
  pub fun (self Box) give(s: Show) -> string { return s.show() }

  // t5_main.aura
  import "t5_lib.aura"
  fun main(io: Io) {
      let b = Box(2)
      let a = A(1)
      io.println(b.give(a))
  }
  ```
- **生成的 C++**（`t5_main.aura.cpp:24`）：
  ```cpp
  return _a0_0->give(_a0_1);      // 裸实参，没有 Show 视图装箱
  ```
- **g++**：
  ```
  error: cannot convert 'aura_mod_t5_lib::A*' to 'aura_mod_t5_lib::Show'
  ```
- **影响范围**：凡「跨模块调用、被调**方法**有接口形参、实参是 record」的场景 —— 100% 硬失败。
  同模块内正常（`methodInterfaceParams_` 有登记）。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **消费点**：`src/CodeGen/ExprMethodCall.cpp:691-694`
  ```cpp
  auto miIt = methodInterfaceParams_.find(recvTypeKey + "." + e.method);
  if (miIt == methodInterfaceParams_.end()) miIt = methodInterfaceParams_.find(methodDefKey + "." + e.method);
  ```
  miss ⇒ `ifaceParams == nullptr` ⇒ 实参原样生成。
- **填充点**：`src/CodeGen/DeclGen.cpp:249-259`（接口方法默认体）与 `DeclFun.cpp:527`（构造器）
  —— **都只处理本模块**声明。
- **导出侧**：bug-159 只给 `ModuleExports` 加了 **函数**的 `funcIfaceParams`；
  **方法**的接口形参表从未导出 ⇒ 跨模块方法永远 miss。

### 2.2 关键逻辑细节

- 这是 bug-159 的**同族兄弟**，且是「一个语义（接口形参 → record 装箱）在两条调用路径各写一遍」的
  典型：函数走 `genCallExpr`，方法走 `genMethodCall`，两个决策点各查各的表，导出侧只补了前者的表。
- 修复应当**照抄 bug-159 的模式**（导出表 + 并入本地表），键形态要与 `recvTypeKey` / `methodDefKey`
  的实际取值对齐（bug-159 已证明「密钥形态必须实测，不能推断」）。

## 3. 影响范围（Scope）

- **受影响**：跨模块 + 方法 + 接口形参 + record 实参。
- **不受影响**：同模块方法、跨模块方法无接口形参、实参本身是接口变量。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果（修复前） | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_ci_probe/t5_main.aura` | 跨模块 `b.give(a)`，`a: A impl Show` | 编过，输出 `A(1)` | ❌ g++ `cannot convert 'A*' to 'Show'` | 复现 |
| 同模块对照（方法与调用同文件） | 本模块方法接口形参 | 编过 | ✅ | 不误伤 |

## 5. 修复方案（Fix Plan）

- **修复位置**：`src/Module/ModuleManager.h`（`ModuleExports` 再纯新增一个方法接口形参表）、
  `src/Sema/SemAnalyzer.cpp` `extractExports`（method 导出路径填充）、
  `src/CodeGen` 的 `methodInterfaceParams_` 导入侧并入点。
- **修复逻辑**：与 bug-159 完全同构 —— **必须走导出表**，不许在 `genMethodCall` 里就地判实参类型。
  ⚠️ 键形态先实测 `recvTypeKey` / `methodDefKey` 的真实取值（是否带 `alias.` 前缀）。
- **配套**：product-level 单测（断言 `<ns>::<Rec><Iface>::view(` 出现）。

## 6. 回归验证清单（Regression Checklist）

- [ ] `t5_main.aura` 编过且输出 `A(1)`
- [ ] 同模块方法接口形参装箱不变
- [ ] bug-159 的探针（`t3s_main` / `t3sa_main`）仍 `A(1)`
- [ ] `aura_tests` 基线不降、md5 22/22、`used/1..6` 6/6

## 7. 附加资源与产物

- **复现目录**：`scripts/_ci_probe/t5_lib.aura` / `t5_main.aura`
- **生成件**：`scripts/_tmp/t5out/t5_main.aura.cpp:24` 是裸实参证据

---
**当前状态**：2026-12-12 调研完成（待修复）

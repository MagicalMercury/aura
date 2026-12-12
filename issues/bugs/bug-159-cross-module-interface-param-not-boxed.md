---
type: bug_report
module: src/CodeGen（接口形参装箱）
sub_module: 跨模块函数的接口形参 `fnInterfaceParams_` 未登记
status:
  - pending_fix
severity:
  - high
discover_date: 2026-12-12
discovered_by: f15-impl 在 bug-158 审计第 3 处时发现，Lead 独立复现并确认
related_issues:
  - bug-158（同一族的「跨模块 record → 接口视图」装箱，接口名限定侧已修）
  - bug-148（跨模块接口身份）
tags:
  - codegen
  - cross-module
  - interface
  - argument-boxing
---

# [ ] bug-159 —— 跨模块函数的接口形参从不装箱：record 实参直接传给接口视图形参

> **一句话摘要**：`lib.aura` 里 `pub fun use_show(s: Show) -> string`，main 里 `use_show(a)`（a 是 lib 的
> `record A impl Show`）—— 生成的是**裸实参** `aura_mod_lib::use_show(_a0_0)`，`A*` 直接怼给
> `Show` 视图 ⇒ g++ `could not convert '_a0_0' from 'aura_mod_lib::A*' to 'aura_mod_lib::Show'`
> ⇒ **跨模块调用带接口形参的函数完全不可用（硬失败，无诊断）**。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（bug-158 审计「7 个 `<Rec><Iface>` 拼装点」时的副产品）
- **触发场景**：

  ```aura
  // t3s_lib.aura
  pub interface Show { show() -> string }
  pub type A = { v: int }
  pub fun (self A) A(v: int) { self.v = v }
  pub fun (self A impl Show) show() -> string { return "A(" + str(self.v) + ")" }
  pub fun use_show(s: Show) -> string { return s.show() }

  // t3s_main.aura
  import "t3s_lib.aura"
  fun main(io: Io) {
      let a = A(1)
      io.println(use_show(a))
  }
  ```
- **生成的 C++**（`t3s_main.aura.cpp:19`）：
  ```cpp
  return aura_mod_t3s_lib::use_show(_a0_0);   // 裸实参，没有 Show 适配器包装
  ```
- **g++ 报错**：
  ```
  error: could not convert '_a0_0' from 'aura_mod_t3s_lib::A*' to 'aura_mod_t3s_lib::Show'
  ```
- **影响范围**：凡「跨模块调用、且被调函数有接口类型形参、实参是 record」的场景 —— 100% 硬失败。
  同模块内正常工作（`fnInterfaceParams_` 有登记）。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **装箱决策点**：`src/CodeGen/ExprCall.cpp:560` 附近
  ```cpp
  if (ipIt != fnInterfaceParams_.end()) {
      for (auto& [idx, ifaceName] : ipIt->second) { if (idx == i) { ...装箱... } }
  }
  ```
- **根因**：`fnInterfaceParams_` 只在 CodeGen 的**第一遍**（扫描本模块 decl）里登记，
  键是**被调函数名**且只含本模块函数。跨模块函数（`lib.use_show`）的接口形参从未进表
  ⇒ `ipIt == end()` ⇒ 实参原样生成。
- **为什么 Sema 不拦**：`inferCallArgs` 侧接受 `record → interface` 的隐式装箱（impl 已声明），
  所以类型检查通过；问题只出在 CodeGen 少了一层物化。

### 2.2 关键逻辑细节

- 这是「同一语义写在多处」的又一实例：同模块装箱走 `fnInterfaceParams_`，跨模块装箱**没有任何路径**
  （不像 `recordCppName` 那样有单源加工点）。
- 修法方向（供后续批次参考）：在 `ModuleExports` 的 funcs 里带上**形参类型**（或单独导出一张
  「接口形参表」`ifaceParams`），`CodeGenImport` 侧消费它把跨模块函数的接口形参并入
  `fnInterfaceParams_`（键用 `alias.fn` / 裸名，与 `CallInfer` 的查法对齐）。
  ⚠️ 不要在调用点就地判断「实参是 record 且目标形参是接口」——那会变成第二份判据。

## 3. 影响范围（Scope）

- **受影响**：跨模块 + 接口形参 + record 实参（任意组合：普通函数 / 泛型 / 方法）。
- **不受影响**：同模块（既有单测覆盖）、实参本身就是接口变量的透传、跨模块普通形参。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果（修复前） | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_ci_probe/t3s_main.aura` | 跨模块 `use_show(a)`，`a: A impl Show` | 编过，输出 `A(1)` | ❌ g++ `could not convert 'A*' to 'Show'` | 复现 |
| 同模块对照（`use_show` 与调用同文件） | 本模块接口形参 | 编过 | ✅ | 不误伤 |

## 5. 修复方案（Fix Plan）

- **修复位置**：`src/Sema/SemAnalyzer.cpp` 的 `extractExports`（导出函数形参类型）+ `src/CodeGen`
  `fnInterfaceParams_` 的填充处（消费导入表）。
- **修复逻辑**：见 §2.2。**必须走导出表**，不许在调用点就地判。
- **配套**：product-level 单测（断言生成代码含 `<ns>::<Rec><Iface>::view(`）。

## 6. 回归验证清单（Regression Checklist）

- [ ] `t3s_main.aura` 编过且输出 `A(1)`
- [ ] 同模块接口形参装箱不变
- [ ] `aura_tests` 全量基线不下降
- [ ] 产物 md5 22/22、`used/1..6` 6/6

## 7. 附加资源与产物

- **复现目录**：`scripts/_ci_probe/t3s_lib.aura` / `t3s_main.aura`
- **生成件**：`scripts/_tmp/t3s2/`（`t3s_main.aura.cpp:19` 是裸实参证据）

---
**当前状态**：2026-12-12 调研完成（待修复）

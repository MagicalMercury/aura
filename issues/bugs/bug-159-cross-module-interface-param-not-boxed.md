---
type: bug_report
module: src/CodeGen（接口形参装箱）
sub_module: 跨模块函数的接口形参 `fnInterfaceParams_` 未登记
status:
  - fixed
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

# [x] bug-159 —— 跨模块函数的接口形参从不装箱：record 实参直接传给接口视图形参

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
**当前状态**：2026-12-12 **已修复**（导出表新增 `funcIfaceParams`；非别名 + 别名两种调用形态都打通）

---

## 8. 修复记录（2026-12-12）

### 8.1 键形态实测结论（简报要求「别猜，跑出来看」）

在 `genCallExpr` 的 `ipIt = fnInterfaceParams_.find(calleeName)` 前加临时打点（验完已撤），
跑两种 import 形态：

| 调用形态 | `calleeName` | `calleeExpr` | 是否进 `genCallExpr` |
| :--- | :--- | :--- | :--- |
| 非别名 `use_show(a)` | **`use_show`**（裸函数名） | `aura_mod_t3s_lib::use_show` | ✅ 是 |
| 别名 `lib.use_show(a)` | —（**打点无输出**） | — | ❌ **否** —— 走 `ExprMethodCall.cpp` 的 isNs 链 |

⇒ **键归一只需一处**：非别名的键就是导出侧函数名（逐字，不做任何映射）。
别名形态根本不经过那个决策点，所以在 `ExprMethodCall.cpp` 的 isNs 装箱分支**另行从同一导出表取条目**
（不是第二份判据：数据源仍是 `ModuleExports::funcIfaceParams`，只多了「按别名找 import」这一步）。

### 8.2 改动

| 文件 | 位置 | 意图 |
| :--- | :--- | :--- |
| `src/Module/ModuleManager.h` | `ModuleExports` 尾部 | **纯新增**字段 `funcIfaceParams`：函数名 → [(形参下标, 接口名)] |
| `src/Sema/SemAnalyzer.cpp` | `extractExports` 的 `SymKind::Function` case | 按已解析 SemType 判据（`InterfaceSemType`）填充，与 CodeGen 本地填充同口径 |
| `src/CodeGen/CodeGen.h` | `collectImportedImpls` 声明后 | 新增 `collectImportedFnIfaceParams(const Program&)` 声明 |
| `src/CodeGen/CodeGen.cpp` | `collectImportedImpls` 定义后 + `generate()` 里 `collectImportedImpls()` 之后 | 非别名 import 的条目并入 `fnInterfaceParams_`（本模块同名函数跳过 → 本模块优先） |
| `src/CodeGen/ExprMethodCall.cpp` | include 区 + isNs 装箱分支（`miIt` 之后、装箱循环之前） | 别名形态从同一导出表取条目；把「方法表条目 / 跨模块函数条目」收成**一个消费面** `ifaceParams` |
| `test/codegen/test_codegen_cross_module_family.cpp` | `NonAliasedImportInterfaceView` 之前 | 新增 2 条 product-level 单测（非别名 + 别名，`+80/−0` 纯新增） |

### 8.3 验收探针（探针内容未改动）

```
t3s_main.aura（非别名 use_show(a)）  → A(1)   ← 修前 g++: could not convert 'A*' to 'Show'
别名自建件 t3s_alias_main.aura       → A(1)   ← 修前同样 g++ 失败（lib::use_show(_a0_0)）
e5_main.aura  → A(1)     e5a_main.aura → A(1)     e4_main.aura → 7
```

产物形态（别名形态确认走真实命名空间，而不是 `lib::`）：
```cpp
auto* _ad = aura_rt::gcConstruct<aura_mod_t3s_lib::AShow>(&aura_mod_t3s_lib::AShow::desc(), _ar);
return aura_mod_t3s_lib::AShow::view(_ad);
```

### 8.4 新增单测（2 条；既有断言零改动）

| 测试 | 断言要点 |
| :--- | :--- |
| `NonAliasedImportFuncIfaceParamBoxed` | `aura_mod_modA::AShow::view(` + `gcConstruct<aura_mod_modA::AShow>` |
| `AliasedImportFuncIfaceParamBoxed` | 别名形态断言**同一真实命名空间**形态（`importedRecordNs` 得到的 `aura_mod_modA`） |

### 8.5 回归（真实输出）

- `aura_tests` **2066 / 2066 / 0**（2064 + 2）
- 产物 md5 基线 **22 / 22**（同模块填充未动 ⇒ 零漂移的硬证据）
- `used/1..6` **6 / 6**
- `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变

### 8.6 红线自查

1. **不在调用点就地判断**：两处消费都从 `ModuleExports::funcIfaceParams` 取「形参下标 → 接口名」，
   没有「实参是 record 且形参是接口」的现场推断（record→view 转换仍由既有的
   `genRecordToViewIIFE` / `genGcRootedArgs` 完成，只多了「哪一位是接口」这个来自导出表的事实）。
2. **同模块行为零变化**：`DeclFun.cpp` 的本地填充**一行未动**；产物 md5 22/22 全 PASS。
3. **键形态实测后只在一处归一**：非别名键 = 导出侧函数名（原样）；别名不走该表。
4. **Sema 类型检查语义未改**：只在 `extractExports` 里**读** `sym.params` 的 SemType，未改任何判定。
5. **`ModuleExports` 纯新增**：既有字段与填充点未动（同一个 struct 只多一个字段）。
6. **禁碰清单**：`git status` 无 `example/`、无 `scripts/_f15_md5/baseline.json`、无 `src/Parser/`、
   无 `src/Diag/`、无 `src/main.cpp`、无其它 bug 笔记。
   ⚠️ 偏差：`src/Module/ModuleManager.h` **改了一个字段**（`ModuleExports` 定义在此，
   任务清单 §2 第 1 项明确要求「ModuleExports（定义处）纯新增字段」）⇒ 与禁碰清单里的
   「`src/Module/`」字面冲突，按任务清单执行，仅此一处、纯新增。

### 8.7 遗留

- 无（本 bug 清单内项目全绿）。
- 别名形态的适配器命名走的是 `genRecordToViewIIFE`（真实命名空间），与非别名走
  `recordCppName`（含 `::` 原样）**结果等价但路径不同** —— 这是 bug-147 L3 / bug-158 的既有设计，
  本批未统一（会让别名产物漂移，违反「同模块/别名零漂移」红线）。

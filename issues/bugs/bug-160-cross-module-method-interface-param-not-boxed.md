---
type: bug_report
module: src/CodeGen（接口形参装箱）+ src/Sema（导出）
sub_module: 跨模块**方法**的接口形参未登记（`methodInterfaceParams_` 只含本模块）
status:
  - fixed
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

# [x] bug-160 —— 跨模块**方法**的接口形参从不装箱（函数侧已由 bug-159 修复，方法侧仍漏）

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
**当前状态**：2026-12-12 **已修复**（导出表新增 `methodIfaceParams`；非别名 + 别名两种方法调用形态都打通）

---

## 8. 修复记录（2026-12-12）

### 8.1 `recvTypeKey` / `methodDefKey` 打点实测结论（本批最容易翻车的点）

在 `ExprMethodCall.cpp` 的 `miIt = methodInterfaceParams_.find(recvTypeKey + "." + e.method)` 前
加临时打点（验完已撤，`git diff` 无残留），跑非别名与别名两种探针：

| 调用形态 | 打点原文 | 结论 |
| :--- | :--- | :--- |
| 非别名 `b.give(a)` | `[T5] method=[give] recvTypeKey=[Box] methodDefKey=[Box] isNs=0` | 键 = **`Box.give`**（裸 record 名，与导出侧键逐字同形） |
| 别名 `b.give(a)`（`b: lib.Box`） | `[T5] method=[give] recvTypeKey=[lib::Box] methodDefKey=[lib::Box] isNs=0` | 键 = **`lib::Box.give`**（`<alias>::<Rec>.<method>`） |

**关键发现**：跨模块 record 的**方法调用** `isNs = 0`（`isNs` 只表示 `lib.func(...)` 那种命名空间调用），
所以它走的是普通方法调用链，`recvTypeKey` 只带「`<alias>::` 前缀」这一种差异。

⇒ **键归一只做一处**：导入侧并入时加 `<alias>::` 前缀（非别名 = 空前缀）。
`genMethodCall` 里的两次 `find`（`recvTypeKey + "." + method` 与 `methodDefKey + "." + method`）**一个字未动**。

### 8.2 改动

| 文件 | 位置 | 意图 |
| :--- | :--- | :--- |
| `src/Module/ModuleManager.h` | `ModuleExports`（`funcIfaceParams` 之后） | **纯新增** `methodIfaceParams`：`<Rec>.<method>` → [(形参下标, 接口名)] |
| `src/Sema/SemAnalyzer.cpp` | `extractExports` 的方法导出段 | 同一 `InterfaceSemType` 判据填充（键 `canonicalName + "." + s.name`），先填表再 `cloneMethodSig` |
| `src/CodeGen/CodeGen.h` | `collectImportedFnIfaceParams` 声明后 | 新增 `collectImportedMethodIfaceParams(const Program&)` 声明 |
| `src/CodeGen/CodeGen.cpp` | `collectImportedFnIfaceParams` 定义后 + `generate()` 里紧随其后调用 | 导入侧并入 `methodInterfaceParams_`：别名前缀归一（唯一一处），本模块同名方法跳过 |
| `test/codegen/test_codegen_cross_module_family.cpp` | `NonAliasedImportInterfaceView` 之前 | 新增 2 条 product-level 单测（非别名 + 别名方法调用） |

### 8.3 验收探针（探针内容未改动）

```
t5_main.aura（非别名 b.give(a)）        → A(1)   ← 修前 g++: cannot convert 'A*' to 'Show'
别名自建件 t5_alias_main.aura（b: lib.Box）→ A(1)  ← 修前同样 g++ 失败
t3s_main → A(1)   t3sa_main → A(1)   e5_main → A(1)   e5a_main → A(1)   e4_main → 7
```

### 8.4 新增单测（2 条；既有断言零改动）

| 测试 | 断言要点 |
| :--- | :--- |
| `NonAliasedImportMethodIfaceParamBoxed` | `aura_mod_modA::AShow::view(` + `gcConstruct<aura_mod_modA::AShow>` |
| `AliasedImportMethodIfaceParamBoxed` | 别名形态断言同一真实命名空间形态（`genRecordToViewIIFE` 走 `importedRecordNs`） |

### 8.5 回归（真实输出）

- `aura_tests` **2068 / 2068 / 0**（2066 + 2）
- 产物 md5 基线 **22 / 22**（同模块填充未动 ⇒ 零漂移的硬证据）
- `used/1..6` **6 / 6**
- `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变

### 8.6 红线自查

1. **必须走导出表**：消费者仍是 bug-159 建立的单一 `ifaceParams` 消费面（`ExprMethodCall.cpp` 那处**一行未改**）；
   数据源换成/新增的是 `ModuleExports::methodIfaceParams`，没有在 `genMethodCall` 里就地判实参类型。
2. **同模块行为零变化**：`DeclGen.cpp:249-259` 与 `DeclFun.cpp:527` 的 `regIface` **一个字未改**
   （`git status` 不含这两个文件）；产物 md5 **22/22** 全 PASS。
3. **`ModuleExports` 纯新增**：只多一个字段（+7/−0）。
4. **Sema 类型检查语义未改**：只在 `extractExports` **读** `MethodSig::paramTypes`。
5. **不许推翻 `ifaceParams` 统一消费面**：`ExprMethodCall.cpp` 本轮**零改动**（打点加过又撤净）。
6. **禁碰清单**：`git status` 无 `example/`、无 `scripts/_f15_md5/baseline.json`、无 `src/Parser/`、
   无 `src/Diag/`、无 `src/main.cpp`、无其它 bug 笔记。

### 8.7 遗留

- 无（本 bug 清单内项目全绿）。
- 与 bug-159 一致：别名与非别名的适配器命名路径不同（`genRecordToViewIIFE` 真实命名空间
  vs `recordCppName` 含 `::` 原样），结果等价，未统一（统一会让别名产物漂移）。

### 8.8 泛型形态复核 —— **一次被业主纠正的错误结论**（2026-12-12）

**错误结论**：Lead 一度写下「泛型方法 `fun (self Box) m<T>(...)` **语言不支持**
（实测 `expected '(' after method name (got "<")`）⇒ 不存在该形态的缺口」。

**这是错的，错在探针写法**：Aura 的泛型**通过参数类型引入**（`READMEs/06-generics.md` §6.2
「泛型必须通过参数类型引入」，示例 `fun firstOf(a: <T>, b: T) -> T`），
**方法名后不写 `<T>`**。把 C++/Java 的 `m<T>(...)` 习惯带进来，解析器当然拒。

**正确写法实测**（探针 `scripts/_ci_probe/t6_{lib,main}.aura`）：

```aura
pub fun (self Box) give_gen(s: Show, x: <T>) -> string {
    return s.show() + "/" + str(x)
}
```

```
b.give_gen(a, 3)   ⇒   A(1)/3          ✅ 编过、接口形参**正确装箱**
```

⇒ **泛型方法存在且工作正常**；接口形参在泛型方法上同样被本 bug 的修复覆盖
（导出侧键是 `<Rec>.<method>`，与形参是否泛型无关——判据只看形参的 `InterfaceSemType`）。
**本 bug 不存在第三个兄弟形态。**

**教训（AGENTS §九.3 同款）**：凭一条「没有这个语法」的解析错误就断言「语言不支持」，
等于**把自己的写法错误当成语言限制**。语义问题一律先查 `READMEs/`（本项目是权威语义文档），
再下结论。

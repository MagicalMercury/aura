---
type: bug_report
module: src/CodeGen（跨模块符号引用生成）
sub_module: 非别名 `import "x.aura"` 时所有导入符号生成**裸名**（无 `aura_mod_x::` 前缀）⇒ 坏 C++；`as` 别名则正常
status:
  - fixed
severity:
  - high
discover_date: 2026-12-12
related_issues:
  - bug-146（跨模块构造不可用 —— 非别名形态的失败复合了本条）
  - bug-145（跨模块 str → true —— 同一缺陷族）
tags:
  - codegen
  - cross-module
  - import
  - namespace
  - invalid-cpp
---

# [x] bug-147 —— 非别名 import 不注入模块命名空间，导入符号全部生成裸名

> **一句话摘要**：`import "m5_lib.aura"`（不带 `as`）后调用 `twice(3)`，aurac **Sema 通过**，
> 但生成的 C++ 是裸 `twice(3)`（而定义在 `aura_mod_m5_lib`）⇒ g++ 报
> `'twice' was not declared in this scope; did you mean 'aura_mod_m5_lib::twice'?`；
> 换成 `import ... as util` 并写 `util.twice(3)` 就完全正常。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（五缺陷复核批次）
- **触发场景**：非别名 import 后直接使用导入的函数 / 类型
- **影响范围**：**所有**非别名跨模块引用（函数、record 类型、构造 —— 见 §4），使「不带 `as` 的 import」实际上不可用
- **关键对照**：`import ... as util` + `util.twice(3)` ⇒ 产物 `util::twice(3)` ⇒ 链接运行全绿 ✅

## 2. 根因分析

### 2.1 代码路径追踪

- **Sema 侧**：非别名 import 让导入符号进入当前模块的可见符号集 ⇒ `twice(3)` 解析成功、无诊断（**这是设计意图**：
  非别名 import 表示「直接可用」）。
- **CodeGen 侧（核心缺口）**：生成标识符/调用时**没有**把 `aura_mod_<modName>::` 前缀加上。
  实测产物：`out_m5/m5_main.aura.cpp:10` = `int32_t x = twice(3);`（裸名）。
  对照别名产物：`out_m5b/m5b_main.aura.cpp:10` = `int32_t x = util::twice(3);`（前缀来自 `util` 别名）。
- **为什么别名能工作**：别名情形下源码里就写了 `util.`，CodeGen 把 `util` 直接映射成
  `namespace util = aura_mod_m5_lib;`（产物 `:2`）⇒ 生成 `util::twice` ✅ 前缀由**用户写的限定符**提供。
- **为什么非别名失败**：`CodeGenImport.alias` 为空（`src/CodeGen/CodeGen.h:123-129` 的 `CodeGenImport` 结构），
  生成阶段没有「该符号属于哪个导入模块」→ 「该加什么前缀」的映射 ⇒ 只能输出裸名。

### 2.2 关键逻辑细节

- 该缺口的本质是：**Sema 有完整的导入可见性信息，但 CodeGen 的生成上下文没有携带「符号→所属模块」的反查**。
  与 bug-145（`interfaceImplementations_` 只收本模块）、bug-146（命名空间当对象用）同属
  「**跨模块符号的归属信息在生成阶段丢失**」这一个缺陷族。
- 修复时需注意：非别名 import 引入的符号**可能与本地符号同名**（遮蔽规则）。若无条件加前缀，会破坏本地遮蔽语义；
  因此必须在「解析结果确实来自导入模块」时才加前缀（需要 Sema 把解析归属传给 CodeGen，或 CodeGen 侧重建最小反查表）。

## 3. 影响范围

- **受影响**：非别名 import 下对导入**函数**的调用、对导入 **record 类型**的标注/字面量、对导入**构造**的调用。
- **不受影响**：`as` 别名 import（全部正常，实测）；本模块内符号；内置模块（如 `Io`/`str`）。

## 4. 实测复现矩阵

| 探针 | 形态 | 结果 | 状态 |
| :--- | :--- | :--- | :--- |
| `m5_main.aura` + `m5_lib.aura` | 非别名 + `twice(3)` | aurac ✅ → **g++ `'twice' was not declared in this scope; did you mean 'aura_mod_m5_lib::twice'?`** | ❌ 复现 |
| `m5b_main.aura` + `m5_lib.aura` | 别名 + `util.twice(3)` | g++ rc=0，产物 `util::twice(3)` | ✅ 正常（对照） |
| `m5c_main.aura` + `m4_lib.aura` | 非别名 + 类型标注 `let c: C = { v = 7 }` | g++ `'C' was not declared in this scope; did you mean 'aura_mod_m4_lib::C'?` | ❌ 复现（**类型名**同样裸名） |
| `m4b_main.aura` + `m4_lib.aura` | 非别名 + 构造 `C(7)` | aurac `undefined function 'C'` | ❌ 复现（Sema 侧另有缺口，见 bug-146） |

> 覆盖面小结：非别名形态下**函数、类型名**都生成裸名（`twice` / `C` 两类符号均实测），
> **构造**则更早在 Sema 被拒。⇒ 非别名 import 实际不可用于任何跨模块符号。

## 5. 修复方案（Fix Plan）

- **修复位置**：`src/CodeGen` 的标识符/调用生成（`genIdentifier` / `genCallExpr` 的模块归属判定）+ `CodeGenImport` 的消费点。
- **方案 A（推荐）——生成 `using namespace`**：非别名 import 时在产物头部发出
  `using namespace aura_mod_<modName>;`（每个非别名 import 一条）。裸名即可解析，改动面最小。
  **风险**：同名符号歧义（两个导入模块有同名函数 ⇒ 重载集合并，语义可能变化）。
- **方案 B —— 逐符号加前缀**：需要「符号 → 所属模块」反查。Sema 已解析出归属，建议让 Sema 在标识符节点上留下归属标记
  （或在 CodeGen 侧用各模块导出表重建反查 map），生成时输出 `aura_mod_<mod>::<name>`。
  **优点**：不引入歧义；**成本**：需要跨阶段传递归属信息。
- **方案 C（过渡）**：若 A/B 短期难做，**在 Sema 直接报错**「非别名 import 暂不支持跨模块引用，请改用 `as` 别名」——
  把静默坏 C++ 变成明确诊断（与本项目 bug-143 的止血思路一致）。
- **建议**：A 与 B 之间选 B（无歧义），C 作为止血过渡；三者都要与 bug-146 同批评审（同族）。

## 6. 回归验证清单

- [x] `m5_main`（非别名 + 函数）编过并输出 `x=6`
- [x] `m5c_main`（非别名 + 类型）编过并输出 `v=7`
- [x] `m4f_main`（非别名 + 构造，**带显式构造函数**的正确探针）编过并输出 `v=7`
- [x] `m5b_main`（别名）保持正常（产物逐字节不变）
- [x] 同名符号歧义不引入（本批采用方案 B，不生成 `using namespace`）
- [x] `used/1-6.aura` + `aura_tests` 全绿（`SemaModules.*` / `CodeGenCrossModule.*`）

## 7. 附加资源与产物

- **复现目录**：`scripts/_bug14x_probe/`（`m5_lib.aura` / `m5_main.aura` / `m5b_main.aura` / `m5c_main.aura` / `m4b_main.aura`）
- **产物证据（修复前）**：`out_m5/m5_main.aura.cpp:10` = `int32_t x = twice(3);`（裸名）；
  `out_m5b/m5b_main.aura.cpp:2,10` = `namespace util = aura_mod_m5_lib;` + `util::twice(3)`

## 8. 修复记录（2026-12-12，跨模块缺陷族 145+146+147 同批）

### 8.1 方案选择：§5 的方案 **B**（逐符号加前缀），不采纳 A

- A（产物头部发 `using namespace aura_mod_x;`）改动面最小，但**引入重载集合并/歧义**：
  两个非别名 import 提供同名函数时语义会静默改变；也与「非别名 import 只是让符号可见、
  不改变它属于哪个模块」的语义直觉不符。
- B 需要「符号 → 所属模块」反查 ⇒ 本批的**管道**（`CodeGenImport::exports`）正好提供：
  该反查不需要 Sema 往 AST 上写标记，直接查各 import 的导出表即可。

### 8.2 落点

| 文件 | 改动 |
| :--- | :--- |
| `src/CodeGen/CodeGen.h/.cpp` | `importedSymbolNs(name)`：本模块声明级符号（`declaredFunNames_` / `registeredTypes_` / `interfaceNames_`）→ 空；别名 import → 空；非别名 import 的 `funcs`/`ctors`/`types` 命中 → 返回 `imp.nsName`（**取第一个匹配**，与 Sema `importExports` 的 `defineGlobal` 先到先得同序） |
| `src/CodeGen/ExprCall.cpp` | `genCallExpr` 的裸名 callee：构造（`importedCtorNs`）→ `ns::T_ctor(…)`；函数（`importedSymbolNs`）→ `ns::fn(…)` |
| `src/CodeGen/TypeMap.cpp` + `CodeGen.cpp` | `mapNamedType` 末尾接 `importedTypeCppName`：非别名导入的**类型名** → `ns::Type`（record 补 `*`、enum 不补）—— 覆盖 `let c: C = …` 类型标注 |

**优先级**（简报 §2.1）：本模块符号 > 别名 import（`alias.name` 显式，走既有 `::` 通路）> 非别名 import。
别名 import / 本模块符号 / 无归属 ⇒ 三个查询全返回空串 ⇒ 生成文本**逐字节不变**（由 `f15_md5` 22/22 证）。

**局部变量遮蔽的边界**：`importedSymbolNs` 只排除**声明级**集合 + 本模块 `let` 绑定的可调用值
（`closureTaskVars_` / `callableObjVars_` / `uClosureVars_` / `gcULetVarNames_` / `coroClosureNames_`）。
另有兜底：闭包变量调用时 `callee->inferredType` 是 `CallableSemType` ⇒ `genCallExpr` 的
`erasedCallee` 分支提前 return，根本到不了新逻辑（`ExprCall.cpp:296`）。

### 8.3 实测

| 判据 | 结果 |
| :--- | :--- |
| `m5_main`（非别名 + `twice(3)`） | aurac rc=0 → g++ rc=0 → **`x=6`**，产物 `aura_mod_m5_lib::twice(3)` |
| `m5c_main`（非别名 + 类型标注） | aurac rc=0 → g++ rc=0 → **`v=7`**，产物 `aura_mod_m4_lib::C* c …` |
| `m4f_main`（非别名 + 构造） | **`v=7`**（见 bug-146 §8） |
| `m5b_main`（别名） | `util::twice(3)` **逐字节不变** |
| 产物基线 | `f15_md5` **22/22 PASS**（`p6_b2_multi` 本身就是一个**非别名** import 的多模块样本，6 个产物逐字节不变 —— 说明「无跨模块裸名引用」时新逻辑零影响） |
| 单测 | `aura_tests` **2029/2029/0**（新增 `CodeGenCrossModule.NonAliasedImportFunctionGetsNamespace` / `AliasedImportFunctionUnchanged`） |

---
**当前状态**：`2026-12-12` 已修复（跨模块缺陷族同批：145 + 146 + 147）

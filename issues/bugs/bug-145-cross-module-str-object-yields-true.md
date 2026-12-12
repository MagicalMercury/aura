---
type: bug_report
module: src/CodeGen（str() 的 Stringer 衔接）+ 跨模块接口实现可见性
sub_module: `interfaceImplementations_` 只收本模块 impl ⇒ 跨模块 `str(对象)` 回退 `string_of(指针)` ⇒ 退化成 bool 输出 "true"
status:
  - fixed
severity:
  - high
discover_date: 2026-12-12
related_issues:
  - bug-146（跨模块构造不可用 —— 同一「跨模块可见性」缺陷族）
  - bug-147（非别名 import 不注入命名空间 —— 同族）
  - bug-119（容器被 str 成 true，已修，不同根因）
tags:
  - codegen
  - cross-module
  - stringer
  - interface
  - silent-wrong-output
---

# [x] bug-145 —— 跨模块 `str(对象)` 输出 `true`（Stringer 实现跨模块不可见 ⇒ 退化到 bool 重载）

> **一句话摘要**：模块 A 里 `pub fun (self Pt impl Stringer) to_string()` 实现完好、A 内部 `str(p)` 输出正确；
> 模块 B `import A as lib` 后对 `lib.Pt` 调 `str(p)` ⇒ 生成 `aura_rt::string_of(p)`（**未走 Stringer 衔接**），
> 而 `string_of` 没有 `Pt*` 重载 ⇒ 指针隐式转 `bool` ⇒ **静默输出 `true`**。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（五缺陷复核批次）
- **触发场景**：跨模块调用 `str()` 格式化导入类型的对象
- **影响范围**：任何「类型在模块 A 定义并实现 Stringer、在模块 B 用 `str()` 格式化」的场景 —— **静默错值**（不报错、不崩溃）
- **关键对照**（实测，见 §4）：同一对象 `p.to_string()` 直接调用 ✅、经 lib 内函数接口调用 ✅、**只有 `str(p)` 坏**

## 2. 根因分析

### 2.1 代码路径追踪

- **CodeGen 内建函数拦截**：`src/CodeGen/ExprCall.cpp:374` —— `str` 映射到 `aura_rt::string_of`。
- **Stringer 衔接判据（核心缺口）**：`src/CodeGen/ExprCall.cpp:385-386`
  ```cpp
  if (auto recIt = interfaceImplementations_.find(recName); recIt != interfaceImplementations_.end()
      && recIt->second.contains("Stringer")) {
  ```
  `interfaceImplementations_` 是 **CodeGenerator 的成员**，在 A 遍只从**当前模块** `program.decls` 里的 `impl` 声明收集。
  跨模块时 `lib.Pt` 的 `impl Stringer` 不在本模块 AST 中 ⇒ `find(recName)` 落空 ⇒ 整个衔接分支被跳过。
- **回退路径（为什么恰好是 "true"）**：`:403` 走默认 `aura_rt::string_of(p)`。`string_of` 是重载集合，
  没有 `lib::Pt*` 版本 ⇒ 指针经标准转换匹配到 `string_of(bool)` ⇒ 输出 `"true"`。
  这正是 bug-119（容器被 str 成 true）的同一条退化机制，但触发条件不同。
- **本模块内的正确形态（对照产物）**：`m3_lib.aura.cpp:23` 生成
  `PtStringer::view(aura_rt::gcConstruct<PtStringer>(&PtStringer::desc(), _a2_0)).to_string()` —— 即 `:392-393` 的模板。

### 2.2 关键逻辑细节

- 判据键是 **`RecordSemType::canonicalName`**（`:384`）。跨模块时该名是否带模块限定（如 `lib::Pt` vs `Pt`）
  与 `interfaceImplementations_` 的键空间是否一致，需在修复批核实 —— 这决定是「补数据源」还是「归一键」。
- `interfaceImplementations_` 的注释（`:381`）声称「与 C3.2 同一数据源」，说明它同时服务 `==`（Comparable）等路径 ⇒
  **修它会连带影响比较运算**，回归面比 `str()` 大。

## 3. 影响范围

- **受影响**：跨模块 `str(record)` 且该 record 在**定义模块**实现了 `Stringer`；输出静默为 `"true"`。
  `printf`/字符串拼接/日志等一切隐式/显式 `str()` 消费点。
- **不受影响**（实测）：直接方法调用 `p.to_string()`；跨模块 `lib.describe(p)`（在 lib 内部调 `str()`）；
  本模块内的 `str(record)`；`str(int/float/bool/string)` 等标量。

## 4. 实测复现矩阵

| 探针文件 | 场景 | 预期 | 实际 | 状态 |
| :--- | :--- | :--- | :--- | :--- |
| `m3_main.aura` + `m3_lib.aura` | `import lib; str(lib.Pt)` | `Pt(7)` | **`true`** | ❌ 复现 |
| 同上 | `p.to_string()` 直接调用 | `Pt(7)` | `Pt(7)` | ✅ 不误伤 |
| 同上 | `lib.describe(p)`（lib 内部 `str`） | `Pt(7)` | `Pt(7)` | ✅ 不误伤 |

## 5. 修复方案（Fix Plan）

- **修复位置**：`src/CodeGen/ExprCall.cpp:382-397`（判据与回退处）+ CodeGen 的 `interfaceImplementations_` 收集面。
- **方案 A（推荐）——补数据源**：在 A 遍收集 `interfaceImplementations_` 时，把**导入模块**的 `impl` 声明一并合并
  （导入模块的 AST/导出表在 CodeGen 侧已可见，参考 `registeredTypes_`/`typeIndex` 的跨模块合并方式）。
- **方案 B —— 键归一**：若导入模块 impl 已在表中、只是 key 带模块前缀，则把 `:384` 的 `recName` 归一
  （剥离模块前缀或用模块限定名查）。
- **方案 C —— 兜底诊断**：若前两者风险大，至少让「跨模块 + 有 Stringer impl 但查不到」时**编译期报错/警告**，
  而不是静默输出 `"true"`。可作为 A/B 的过渡。
- **配套**：`Comparable`（`==`）走同一张表 ⇒ 一并验证跨模块 `==` 是否同样退化（**本批未实测**，
  因需在 lib 里写 `impl Comparable` 且接口签名未在本批核实）。

## 6. 回归验证清单

- [x] `m3_main` 输出恢复 `Pt(7)`
- [x] `m3_lib` 内部 `describe` 仍 `Pt(7)`
- [x] 本模块内 `str(record)` 不变（`example/used/6.aura` 的 Person 段）
- [x] 跨模块 `==`（Comparable）行为核实并补用例（新增 m6 探针，见 §8.4）
- [x] `used/1-6.aura` 全量 + `aura_tests` 全绿

## 7. 附加资源与产物

- **复现目录**：`scripts/_bug14x_probe/`（`m3_lib.aura` / `m3_main.aura` / 产物 `out_m3/`）
- **产物证据**：`out_m3/m3_main.aura.cpp:23` = `return aura_rt::string_of(_a0_0);`

## 8. 修复记录（2026-12-12，跨模块缺陷族 145+146+147 同批）

### 8.1 根因修正（调研期结论不完整）

原 §2 只写「`interfaceImplementations_` 只收本模块 impl」。**实际是三层**：

1. Sema 端 `recordImplIfaces_` **早已**合入依赖模块的 `exports->impls`
   （`SemAnalyzer.cpp:308-312`，键 = `alias + "::" + key`）—— Sema 完全没有缺口；
2. `ModuleExports::impls` 一直在，但 `CodeGenImport` **没有符号表字段** ⇒ CodeGen 根本拿不到；
3. 即便拿到，键必须归一成**导入侧 `SemType::canonicalName`**（`a::Pt`）才能被四个读点
   （`ExprCall` 的 `str` / `ExprBinary` 的比较 / `StmtControl` 的 for-in / `DeclGen` 的基类实例化）
   用 `canonicalName` 查中。

⇒ 与 bug-146/147 是**同一条断掉的管道**（`Sema → CodeGen 的元信息管道`）。

### 8.2 落点

| 文件 | 改动 |
| :--- | :--- |
| `src/CodeGen/CodeGen.h` | `CodeGenImport::exports`（`const ModuleExports*`，前向声明 + 只读裸指针）；`imports_` 成员；`collectImportedImpls()` |
| `src/main.cpp` | `runCgModule` 的构造点填 `ci.exports = &it->second.exports;` |
| `src/CodeGen/CodeGen.cpp` | `generate()` 缓存 `imports_`；第一遍之后调 `collectImportedImpls()`；**接口适配器生成循环加窄门**（`registeredTypes_.contains(rec)`）——跨模块 record 的适配器由其**声明 impl 的模块**生成，本单元只查询，否则本单元 header 出现 `struct a::PtStringer`（本单元 `.h` 没有 `namespace a = …`）⇒ g++ 直接崩 |
| `test/codegen/*` | 4 处多模块测试驱动的 `CodeGenImport` 构造点同步填 `exports`（与 `main.cpp` 同口径；漏填则测试退化成旧形态）；新增 `test_codegen_cross_module_family.cpp` |

### 8.3 键归一（本 bug 最容易做错的一步）

```cpp
const std::string prefix = imp.alias.empty() ? std::string() : (imp.alias + "::");
interfaceImplementations_[prefix + key][rec.iface] = argCpp;
```

与 Sema `importExports` 的 `qkey = alias + "::" + key` **逐字同构**
（`SemAnalyzer.cpp:309`），而 `qualifyRecordTypes` 把导入侧的 `canonicalName` 改成
`alias + "::" + canonicalName`（`SemAnalyzer.cpp:85`）⇒ 合并键 = 读点键。

### 8.4 实测

| 判据 | 结果 |
| :--- | :--- |
| `m3_main`（别名 + `str(p)`） | **`str(p)=Pt(7)`** / `direct=Pt(7)` / `iface=Pt(7)`，rc=0（原 `str(p)=true`） |
| 产物 | `a::PtStringer::view(aura_rt::gcConstruct<a::PtStringer>(…)).to_string()` |
| **§5 遗留项的 `Comparable` 同族** | 新增 `m6_lib/m6_main`：跨模块 `a < b` / `a == b` / `b >= a` ⇒ `lt=true eq=false ge=true`。⚠️ **本判据必须做 A/B 对照**（Lead 复核，2026-12-12）：只看输出值会得出**错误结论**——**旧版同样打印 `lt=true eq=false ge=true`**，因为 `interfaceImplementations_` 查不到时比较退化成**裸指针比较**（旧版产物 `aura_rt::string_of((a.get() < b.get()))`），而 m6 的先 `a(x=1)` 后 `b(x=3)` 分配序碰巧让指针序与数值序一致。新版产物为 `lib::PtComparable::view(aura_rt::gcConstruct<lib::PtComparable>(&lib::PtComparable::desc(), …)).less(…)` ⇒ **判别力只能看产物，不能只看运行输出**。补充颠倒分配序对照 `m6b_main`（先 `b(x=3)` 后 `a(x=1)`）：新版 `a<b=true` / `b>a=true` / `a==a=true`，旧版指针比较在该顺序下必然给出相反结果。 |
| 单测 | `aura_tests` **2029/2029/0**（基线 2023 + 本批新增 6 条） |
| 产物基线 | `f15_md5` 22/22 PASS（10 个单文件样本 + `p7_s4_w16`/`p6_b2_multi` 各 6 个产物**逐字节不变**） |
| 其余 | harness `PASS=21 DIFF=0`；`used` 6/6；`perf_suite` cpp md5 不变、输出逐行不变 |

### 8.5 遗留

- `interfaceImplementations_` 现在是「本模块 impl ∪ 各 import 的 impl」，**查询面已完整**；
  但 `DeclGen` 的「基类实例化/适配器生成」依赖的仍是本模块键 —— 若将来要让本模块
  **派生**跨模块接口适配器（当前 Aura 语义不支持），需要另一套生成位置约定。
- 跨模块 `impl` 带**泛型实参**（如 `impl Iterator<lib.T>`）的类型实参走 `mapType`，
  本批只用无实参的 `Stringer`/`Comparable` 验证过；带实参形态未实测。

---
**当前状态**：`2026-12-12` 已修复（跨模块缺陷族同批：145 + 146 + 147）

# 跨模块元数据统一与 CodeGen 拆分重构 plan

> **来源**：`out.md`（多文件编译元数据流通审计报告，31 项缺口）+ 主人 2026-12-16 补充决策。
> **主人原话**（out.md 末尾）：
> - 「必须将之前散落在 sema 和 codegen 的逻辑全部整理出来，完成一次重构级别的修改。现在的推进建议不满意」
> - 「还有就是 CodeGen.h 太大了，特别是 CodeGenerator 这个类。可以想想办法拆一下。」
>
> **本轮指令**（2026-12-16）：「咱们就先 plan 一下吧，变更不算很大，只立 plan 不建 feature。plan 要包含较为细致的代码。」
>
> **状态**：草案，等待主人审查。**只写了这一份 plan**：不改源码、不建 feature 笔记、不跑构建、不提交。

---

## 0. 裁定、范围与不做

### 0.1 为什么不是 out.md §5 的「三批」

out.md §5 的三批是「按缺陷严重度切补丁」：批 1 补五个阻断字段、批 2 补身份、批 3 收口。
主人否决的原因（本鲸鱼娘的理解）：**每个字段再补一个 `ModuleExports` 字段、每处 CodeGen 再各写一份查表，正是复发之源**。
所以本 plan 的主线是**换骨架**，不是补字段：

1. 建**一个**元数据层（`src/Metadata/`），身份、导出快照、导入绑定、可见性、名字拼写、类型编号、coroutine/F 分类全部住在这里；
2. Sema 与 CodeGen 都只做**消费者/投影者**，不再各自抽一遍事实；
3. `ModuleExports` 与 CodeGen 里的跨模块平行表、导入收集函数**删除**；
4. `CodeGenerator` 缩成**门面**，生成逻辑拆进 `CgContext` + 若干子系统类，数据按域分组。

### 0.2 覆盖范围

- 覆盖 out.md 全部 31 项缺口（A1–A15、B6–B15、C1–C4、D1、E1），逐项落点见 §8。
- 覆盖 `CodeGen.h`（2376 行）与 `CodeGenerator` 类（208–2343，约 2135 行）的拆分。
- 会动：`src/Metadata/*`（新增）、`src/Sema/*`、`src/Module/*`、`src/CodeGen/*`、`src/CompileTime/*`、`src/main.cpp`、`test/**`。
- 不改：`runtime/`（除 P4 的统一 typeId 若触及 `kTypeTable` 语义，见 §7.3，会单独列出）、语言语法（除 A11 `#mod.name` 这一项缺失能力）、`ModuleManager` 的加载/拓扑/产物职责。

### 0.3 红线（实现期必须遵守）

1. **同一语义只有一个出口**：身份判定用 `SymbolKey`；拼写只经 `SymbolSpeller`/`CrossModuleContext::cppName`；可见性只经 `CrossModuleContext::visible`；coroutine 只看 `ModuleSummary`；适配器归属只看 `adapterOwner`。
2. **行为等价有门槛**：P0 先冻结基线（`aura_tests` 2173、`used 1..6`、md5 基线、单文件产物样本）；纯重构阶段要求单测数字不变、产物 md5 不漂（除本 plan 明确列为 bug 修复的项）。
3. **并发边界 E1 不动**：`CrossModuleContext` 构建期（主线程/层内任务）写；发布后所有查询 `const`、无懒缓存、无写回。Sema 层内并行、层间 join。
4. **不降级**：缺字段就扩快照，不允许消费侧再从 AST 抽一遍补齐。
5. Lead 在实现期只做只读/审核/下一步简报；编辑与构建按既有流程派给 teammate（一次一个）。

---

## 1. 现状事实（行号按 2026-12-16 当前工作区）

### 1.1 导出载体是字段袋

`src/Module/ModuleManager.h:29-69`：

- `FuncExport{ params(含 defaultExpr), returnType, throws, where }`
- `ModuleExports{ nsName, types, funcs, ctors, methods, typeWhere, typeParams, impls, funcIfaceParams, methodIfaceParams }`
- 无字段：coroutine 位、方法/ctor 默认值表达式、F 家族返回分类、类型别名种类、方法形参 C++ 形态、方法自身 where、来源位置。
- `nsName` 字段在导出结构里存在但全仓无消费（D1 附）。

构造侧：`SemAnalyzer::extractExports()`（`src/Sema/SemAnalyzer.cpp:489-590`）从 `symtab_.allScopes()` 顶层 + `typeMethods_` + `recordImplIfaces_` 拼出；
导入侧：`SemAnalyzer::importExports()`（`:326-472`）把导出表投回本模块符号表，再分别填 `importedMethods_`、`recordImplIfaces_`、`importedImplKeys_`、`recordMethodNames_`。

### 1.2 名字形态三套并存

| 形态 | 产生点 | 现状 |
| :-- | :-- | :-- |
| `alias.name`（点） | `importExports` 的 `qualified`（`SemAnalyzer.cpp:373-375`）；符号表键 | Sema 查找用 |
| `alias::name`（双冒号） | `qualifyRecordTypes`（`SemAnalyzer.cpp:88-135`）；`canonicalName` | CodeGen C++ 类型名/方法表键 |
| 裸名 | 非别名 import（`alias.empty()` 时 `qualifyRecordTypes` 直接 return，`:89`） | 与本地符号同名 ⇒ 身份相撞 |
| `ns::name`（`aura_mod_x::T`） | CodeGen `importedTypeCppName`/`recordCppName`（`CodeGen.cpp:202-268`） | 仅消费侧现场拼 |

`importedRecordNs`/`importedEnumNs` 都是「拆 `::` 前缀 → 按 `imp.alias == alias` 查 `exports->types`」（`CodeGen.cpp:231-300`）⇒ 非别名（裸名）只能另走 `importedTypeCppName`；传递类型（B 导出的签名里带 C 的类型）在 A 侧可能拼出 `c::T` 而 A 无 `namespace c`。
A8 的实例：`CallInfer.cpp:1068-1072` 对 `rec->canonicalName` 截 `<` 后 `symtab_.lookup("lib::Stack")`，而导入符号键是 `lib.Stack`（`SemAnalyzer.cpp:373-375`）⇒ 查不到。

### 1.3 导入元信息在 CodeGen 另有 13 张平行表（+ `imports_[].exports` 指针）

> **计数口径（全 plan / feature 统一）**：下表共 **13 张跨模块平行表**（7 行成对 + `coroutineFunctions_` 单列），外加 `imports_` 上的 `exports` 裸指针 1 处。`importedEnumNames_`（`CodeGen.h:868`）是由导入标注派生的配套集合，P3 一并删除，不计入 13 张。

`src/CodeGen/CodeGen.h` 跨模块相关成员（行号为声明行）：

| 表 | 行 | 填充 | 消费 |
| :-- | :-- | :-- | :-- |
| `imports_`（含 `exports` 指针）→ **指针 1 处，不计入 13 表** | 2147 | `generate()` 入参 | 各 `imported*` 辅助 |
| `crossDefaults_` / `crossModuleParamSemTypes_` | 2321 / 2325 | `main.cpp:694-719` 逐函数构造 | `ExprCall`/`ExprMethodCall` 默认值、形参类型 |
| `fnInterfaceParams_` / `methodInterfaceParams_` | 2265 / 2299 | `DeclFun.cpp` 本地填充 + `collectImported*`（`CodeGen.cpp:491-528`） | 接口视图装箱 |
| `methodParamCppTypes_` / `fnParamCppTypes_` | 2292 / 2282 | `DeclFun.cpp:509-540` 本地 | 容器形参装箱（跨模块缺 => B8） |
| `methodDefaultArgs_` / `fnDefaultArgs_` | 2319 / 2303 | `DeclFun.cpp:446-460` 本地 | 默认参数补齐（跨模块只有函数侧默认值） |
| `importedImplMethodIface_` / `importedImplAdapters_` | 2238 / 2242 | `collectImportedImplAdapters`（`CodeGen.cpp:446-464`） | 跨模块 impl 直调 |
| `coroutineFunctions_` | 1597 | `generate()` 固定点（`CodeGen.cpp:799-840`）本地 | 声明签名、调用点 co_await（跨模块缺 => A1） |
| `gcUClosureReturningFns_` / `aliasRetTransparentFns_` | 1677/1678 | `DeclFun.cpp:446-450` 本地 | F 家族返回（跨模块缺 => B6） |

导入侧辅助函数（`CodeGen.cpp:153-520`）：`importedSymbolNs`、`importedCtorNs`、`importedTypeCppName`、`importedRecordNs`、`importedEnumNs`、`recordCppName`、`enumCppShellName`、`importedImplAdapterCppName`、`ifaceAdapterCppName` —— 每个都是「按裸名/别名重新在 `imports_` 里找一遍」。

> 计数核对：`crossDefaults_`/`crossModuleParamSemTypes_`、`fnInterfaceParams_`/`methodInterfaceParams_`、`methodParamCppTypes_`/`fnParamCppTypes_`、`methodDefaultArgs_`/`fnDefaultArgs_`、`importedImplMethodIface_`/`importedImplAdapters_`、`gcUClosureReturningFns_`/`aliasRetTransparentFns_`（六对 = 12）+ `coroutineFunctions_`（1）= **13 张**。

### 1.4 CodeGen.h 规模

- `src/CodeGen/CodeGen.h`：**2376 行**；`class CodeGenerator` 定义 `:208-2343`（约 2135 行）。
- 成员函数声明约 **139** 个（`generate` 之外全是 `gen*`/`decide*`/辅助）；数据成员约 **114** 个。
- 成员实现分布在 **30 个 .cpp**（`CodeGen.cpp` 51 个成员函数、`ExprGen.cpp` 34、`TypeMap.cpp` 21、`DeclGen.cpp` 12、`DeclFun.cpp` 11、`DeclEnum.cpp` 11、`UnionBoxing.cpp` 10……）。
- 类内嵌套类型 17 个：`IdRefCollector`/`DeclaredCollector`（`310/363`，与 CodeGen 无关的 AST 收集器）、`CoroScanner`（`421`）、`ClosureProps`/`ClosureExprResult`、`ReturnGenCtx`/`FunctionGenContext`（`453/473`）、`AdapterName`（`944`）、`ClosureGenSpec`/`ClosureCaptureInfo`/`ClosureGenericInfo`、`DeclWhereScope`（`1578`）、`ErasedWrapSpec`、`ErasedCallArg`（`1807`）、`FutureBlockFrame`（`1877`）、`FrameIdGuard`（`2068`）。
- 类外但持有 `CodeGenerator&` 的 RAII：`IterVarGuard`（`:2349`）、`CgNameScopeGuard`（`:2368`）。
- 数据成员按域混排（行号见上表与 §6.4 的全量归属表）：输出流、类型登记、闭包变量集、帧根状态、元数据收集、名称作用域、跨模块表、各种计数器。

### 1.5 入口接线（多文件）

`src/main.cpp`：

- `compileMultiFile`：扫描 → 冲突/环检查 → `loadAllScanned` → `#const` 展开（`443-450`）→ CT 三趟（`458-521`，循环用 `mgr.modulesInternal()` 无序）→ 拓扑（`524`）→ `orderedModules`（`532`）。
- Sema（`570-632`）：`runSemaModule` 里按 `mod->deps` 循环**只找第一个同 `depPath` 的 alias**（`586-590`，A9），`importExports(alias, exports)`，`analyze` 后**无条件** `extractExports()`（`594`，A15），诊断在主线程逐层 `mergeFrom` 后才检查（`633`）。
- CodeGen（`664-774`）：逐 import 填 `CodeGenImport`（含 `ci.exports`，`686`）；逐函数构造 `crossDefaults`/`crossParamSemTypes`（`694-719`）；每模块 `MetaCollector` + `CodeGenerator`。
- 单文件（`188-397`）：`SemAnalyzer sema(diag)` → `cg.generate(*program, moduleName, cgImports(仅 builtin), "", cfg, {}, {}, opts.inputPath, …)`；同样无跨模块元数据（无用户 import）。

### 1.6 编译期索引各写一套可见性

- `DeclIndex`（`src/CompileTime/DeclIndex.h:13`、`DeclIndex.cpp:119-176`）：同模块优先，跨模块只看 `isPublic`，**不检查是否是直接 import 的模块**（传递依赖 pub 可见）且重复 pub 报 ambiguous；同模块同名 `#fun` 静默取首个。
- `MetaRegistry`（`MetaRegistry.h:10-11`、`.cpp:30-52`）：同款，但同模块重复会报（规则漂移，C3）。
- `TypeIndex`（`TypeIndex.cpp:14-40`）：同款，ID 1 起、按 `addModule` 调用序（main 用 `modulesInternal()` ⇒ unordered 序）。
- `ExpandConst`（`ExpandConst.cpp:1044-1058`）：`#const` 只认**直接 import 的 pub**（`moduleVisible` 按直接 import 合并，同名歧义标 nullptr）。
- `DeclIndex` 不登记 `#const`、main `471/475` 跳过 builtin（`if (!mod.isBuiltin …)`）。
- `MetaMerger::finalize()`（`MetaCollect.cpp:199-212`）在 `orderedModules` 序上从 0 连续分 `index`；`TypeIndex` 从 1 起、unordered 序 ⇒ 两套编号（B14）。

### 1.7 诊断已有「文件 + 源码行快照」，但没有来源归属

`Diagnostic{ file, sourceLine }`（`Diagnostic.h:79-90`）；`DiagnosticEngine::report` 把 `file = fileName_`、行文本快照进诊断（`DiagnosticEngine.cpp:32`）。`mergeFrom` 按模块合并。
跨模块求值时依赖模块的 AST 节点在本模块 diag 上报（`SemAnalyzer.cpp:754/793` 一带）⇒ 行号来自依赖文件、`file` 写成本模块（D1）。`ModuleExports::nsName` 无读写。

### 1.8 其它关键事实

- 多别名 import：`mod->imports` 已经保存了全部绑定，但 Sema 只按 `deps` 用第一个 alias（A9）；CodeGen 的 `imports_` 保留全部条目。
- 类型别名导出只存底层 `SemType`（`extractExports` 的 `TypeAlias` 分支）；`typeAliasTemplateParams_` 是 CodeGen 本地表（B7）。
- 方法导出只遍历 `e.types` 里的 record/enum（`extractExports` 末尾循环）⇒ 非导出类型/扩展方法的方法签名不导出（B10）。
- 接口导出时现造 `InterfaceSemType`（`extractExports` 的 `SymKind::Interface` 分支），`typeArgs` 为空（B11）；构造器 `where` 取的是类型 `where`（B13）。
- 枚举 `valueExpr` 是裸 AST 指针（`EnumVariantSem`，`SemType.h:77-95`），导出/导入都克隆它（B12）。
- `#mod.T{}` / `#mod.f()` 不支持：`#` 后只取一个标识符（`ExprParser.cpp:541-555`），`#reflect.type` 只接受 `MetaValueRefExpr`（`Evaluator.cpp:1123-1124`）。
- 适配器归属两套判据：`CodeGen.cpp:1020`（生成适配器：`registeredTypes_` 或 `recordMethodIface_`）与 `:1039`（导入接口循环只认 `registeredTypes_`）；方法值物化只查本地 `recordMethodIface_`（`ExprClosureArgs.cpp:520-540`）。

---

## 2. 目标架构

```
                 AST/Program + SemAnalyzer（每模块独立，Sema 分析完事）
                                   │
                      ModuleSummaryBuilder（模块线程内，读已发布依赖）
                                   │  ┌──────────── CoroAnalysis（协程判定）
                                   │  ├──────────── TypeFacts（别名种类 / F 家族分类）
                                   ▼  └──────────── Origin
                       meta::ModuleSummary  （语言事实；不含 C++ 拼写）
                                   │  主线程按拓扑层 publish
                                   ▼
                  meta::CrossModuleContext  （身份 / 导入绑定 / 可见性 /
                                             名字解析 / C++ 拼写 / 适配器归属 / typeId）
                       │ 只读（const，无懒缓存；E1）
          ┌────────────┼────────────────────────────┐
          ▼            ▼                            ▼
   Sema(下一层)   CodeGen(ModuleView)        CompileTime(P4: DeclSymbols + Visibility)
   ImportProjection  CgModuleEnv（一次性）     DeclIndex/MetaRegistry/TypeIndex/ExpandConst
```

### 2.1 六条设计规则

1. **唯一身份**：`meta::SymbolKey{ modulePath, localName }`。`alias.name` / `alias::name` / `ns::name` 都只是**拼写**，只能由 `SymbolSpeller`（或 `CrossModuleContext::cppName`）产出；判等、查表、查重、impl 关系、where 约束一律用 `SymbolKey`。
2. **唯一事实源**：`meta::ModuleSummary` 取代 `ModuleExports` 作为「一个模块的符号事实」。所有 Sema 导出字段 + out.md 缺口字段一次性入表；CodeGen 不再从 AST 重抽这些事实。
3. **唯一解析/可见性出口**：`CrossModuleContext` 提供 `resolve` / `visible` / `cppName` / `adapterOwner` / `typeId`。Sema 的导入投影、CodeGen 的跨模块查询、CT 的可见性都调它。
4. **语言事实 vs 生成细节**：`ModuleSummary` 只放语言级事实（SemType、标志、默认值 AST、来源）；C++ 类型串、装箱决策、根化等仍归 CodeGen，由 CodeGen 的 `TypeMapper` 从事实算一次。
5. **一次构建、只读发布**：元数据在层内并行 Sema 之后由主线程（或模块线程产出、主线程发布）写入；发布后冻结。
6. **`CodeGenerator` 是门面**：公开 API 按 §5.4 的参数对象（`GenerateOptions`）演进；内部由 `CgContext`（状态）+ 子系统类（算法）组成。

### 2.2 Sema 的三个职责变化

| 现在 | 之后 |
| :-- | :-- |
| `importExports(alias, ModuleExports)` 拼字符串、逐字段克隆 | `setCrossModule(ctx, path)` → `ImportProjection::install()`：从 `ModuleSummary` 投影，唯一负责拼写 |
| `extractExports()` 拼 `ModuleExports` | 改为 `ModuleSummaryBuilder::build()`（实现放 `Metadata/`，只读 SemAnalyzer 私有态） |
| 自己的 `canonicalName`/`qualified`/`qkey` 字符串比较 | 身份比较走 `SymbolKey`（由 `resolveTypeName` 归一）；字符串只作 `SymbolSpeller` 产物 |

Sema 仍保留自己的 `symtab_`/`typeMethods_`/`importedMethods_` 用于模块内推断（它们在本模块 Sema 完成前必须存在）；只是**跨模块身份与事实不再从字符串重推**。

---

## 3. 元数据层（`src/Metadata/`）

### 3.1 文件清单

| 文件 | 内容 |
| :-- | :-- |
| `SymbolKey.h` | `ModuleId`、`SymbolKey`、`ImportBinding`、`SymbolSpeller`、`SymbolKind`（纯头） |
| `ModuleSummary.h` | `Origin`、`ParamFact`、`CallableFact`、`MethodFact`、`ImplFact`、`TypeFact`、`FuncFact`、`CtFact`、`ModuleSummary`（纯头） |
| `CrossModuleContext.h/.cpp` | 模块条目、导入表、解析、可见性、C++ 拼写、适配器归属、typeId |
| `ModuleSummaryBuilder.h/.cpp` | 从 `SemAnalyzer` + `Program` 构建 `ModuleSummary` |
| `CoroAnalysis.h/.cpp` | 协程判定（原 `CodeGen/CoroDecide.cpp` 的固定点 + 扫描器上移） |
| `TypeFacts.h/.cpp` | 类型别名种类、F 家族返回分类、被裁掉的类型分析小工具 |
| `TypeProjector.h/.cpp` | SemType 导入投影/限定（替换 `qualifyRecordTypes`），覆盖全部内层类型（B9） |
| `DeclSymbols.h/.cpp` | 声明级符号（供 CT 索引与统一可见性，P4） |
| `ModuleView.h/.cpp` | CodeGen 用的绑定视图（`fromPath` 固定，`resolve/visible/cppName` 转发 + 类型化查询） |
| `AuraNames.h/.cpp` | `safeName`、`escapeStringLiteral` 等纯命名工具（从 CodeGen 移出；`CodeGenerator::safeName` 保留转发） |

> 新文件会被 `CMakeLists.txt` 的 `GLOB_RECURSE src/*.cpp` 自动收进；测试侧同样 GLOB，无需改 CMake。

### 3.2 `src/Metadata/SymbolKey.h`（完整）

```cpp
#pragma once
// ============================================================
// SymbolKey — 跨模块符号的唯一身份
//
// 规则：
//   1. 身份 = { 模块源文件路径, 模块内本地名 }；不含 import 别名、不含 C++ 命名空间。
//   2. `alias.name` / `alias::name` / `ns::name` 都是「拼写」，只能由 SymbolSpeller
//      或 CrossModuleContext::cppName 产出；判等、查表、查重一律用 SymbolKey。
//   3. 别名 import 与非别名 import 在身份层无区别；同一依赖可有多个别名（A9）。
// ============================================================
#include <compare>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace Aura::meta {

struct ModuleId {
    std::string path;        // 源文件绝对路径（与 ModuleManager::modules_ 的键同一字符串）
    std::string moduleName;  // Aura 模块名（诊断/元数据）
    std::string nsName;      // 生成的 C++ 命名空间（aura_mod_xxx）
    uint32_t    order = 0;   // orderedModules 下标（层序 × 字典序）
    bool operator==(const ModuleId&) const = default;
};

struct SymbolKey {
    std::string modulePath;
    std::string name;        // 模块内本地名（类型/函数/接口/方法宿主/编译期符号）
    bool operator==(const SymbolKey&) const = default;
    auto operator<=>(const SymbolKey&) const = default;
};

struct SymbolKeyHash {
    size_t operator()(const SymbolKey& k) const noexcept {
        const size_t h1 = std::hash<std::string>{}(k.modulePath);
        const size_t h2 = std::hash<std::string>{}(k.name);
        return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
};

enum class SymbolKind { Value, Type, Method, Ctor, CtFun, CtType, CtConst };

// 源码里的一条 import 绑定；同一 target 可按不同别名出现多次。
struct ImportBinding {
    std::string alias;        // 空 = 非别名 import
    std::string targetPath;   // 用户模块：绝对路径（与 ModuleId::path 同串）
    bool        isBuiltin = false;
    std::string builtinName;  // 内置模块名（io / path / interfaces / builtin …）
};

// 唯一允许拼「模块前缀 + 名字」字符串的出口
struct SymbolSpeller {
    static std::string dot(const std::string& alias, const std::string& local) {
        return alias.empty() ? local : alias + "." + local;
    }
    static std::string colon(const std::string& alias, const std::string& local) {
        return alias.empty() ? local : alias + "::" + local;
    }
    static std::string cpp(const std::string& nsName, const std::string& local) {
        return nsName.empty() ? local : nsName + "::" + local;
    }
    static std::string diagnostic(const std::string& moduleName, const std::string& local) {
        return moduleName.empty() ? local : moduleName + "." + local;
    }
};

} // namespace Aura::meta
```

### 3.3 `src/Metadata/ModuleSummary.h`（完整）

```cpp
#pragma once
// ============================================================
// ModuleSummary — 一个模块的「符号事实」唯一载体（取代 ModuleExports）
//
// 约定：
//   · 只放语言级事实。C++ 类型串 / 装箱 / 根化等生成细节不在这里。
//   · SemType 深拷贝（clone）保持与旧 ModuleExports 相同的所有权与语义。
//   · AST 指针（defaultExpr / decl / typeAst）指向原 Program：Program 全程常驻，
//     只读（与旧 FuncExport::where / ImplRec::implDecl 相同生命周期契约）。
//   · 所有跨模块身份用 SymbolKey；`*Spelling` 字段仅用于诊断/投影。
// ============================================================
#include "SymbolKey.h"
#include "../Sema/SemType.h"
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {
struct ASTNode;
struct WhereClause;
struct MethodDecl;
struct InterfaceMethodSig;   // 接口默认方法（P0-1）：与 MethodDecl 无继承关系
struct TypeExpr;
}

namespace Aura::meta {

struct Origin {
    std::string file;
    int line = 0;
    int col  = 0;
    bool valid() const { return !file.empty() && line > 0; }
};

struct ParamFact {
    std::string name;
    std::unique_ptr<SemType> type;      // 已解析类型
    const TypeExpr* typeAst = nullptr;  // 类型标注 AST（默认值闭包物化需要）
    const ASTNode* defaultExpr = nullptr;
    bool hasDefault = false;
    // P0-2：导出符号（导出函数/方法/构造器）的默认值必须跨模块可移植；
    //   该位由 Sema 的 PortableDefault 检查写入（非导出符号恒 true，不做限制）。
    bool portableDefault = true;
    // 形参声明为接口（用户/内置接口）时：接口身份 + 源码拼写
    std::optional<SymbolKey> ifaceKey;
    std::string ifaceSpelling;          // "Shape" / "lib.Shape"（C++ 装箱决策用）
};

struct CallableFact {
    std::string name;
    std::vector<ParamFact> params;
    std::unique_ptr<SemType> returnType;
    bool throws = false;
    bool isCoroutine = false;           // A1（CoroAnalysis 写入）
    const WhereClause* where = nullptr; // 函数/方法/构造器自己的 where（B13）
    bool isPublic = true;
    Origin origin;
};

struct MethodFact {
    CallableFact sig;
    // 接收者类型身份；接口默认方法时 receiver 是接口。
    std::optional<SymbolKey> receiver;
    std::string receiverSpelling;       // 声明处源码拼写（含别名限定）
    std::vector<std::string> receiverTypeArgs; // ctor 用（原 ctorTemplateParams_）
    bool isConstructor = false;
    bool hasDefaultBody = false;        // 接口默认方法
    bool hasCppImpl = false;            // C++ 桥接方法
    size_t defaultCount = 0;            // Sema MethodSig::defaultCount 原值
    std::optional<SymbolKey> implIface;
    std::string implIfaceSpelling;      // 显式 impl 的接口拼写（可别名限定）
    // P0-1：普通方法/构造器用 decl；接口默认方法用 ifaceDefaultDecl（两者无继承关系，
    //   不能共用一个 const MethodDecl* 字段）。hasDefaultBody 时读 ifaceDefaultDecl。
    const MethodDecl* decl = nullptr;                 // implTypeArgs / 方法体位置（MethodDecl）
    const InterfaceMethodSig* ifaceDefaultDecl = nullptr; // 接口默认方法（InterfaceMethodSig）
};

struct ImplFact {
    SymbolKey record;
    SymbolKey iface;
    std::string methodName;
    std::string ownerPath;              // 声明该 impl 方法的模块（= 外层 ModuleSummary::id.path）
    const MethodDecl* implDecl = nullptr;
    Origin origin;
};

struct TypeFact {
    enum class Kind { Record, Enum, Interface, Alias };
    std::string name;                   // 模块内本地名
    Kind kind = Kind::Alias;
    std::unique_ptr<SemType> type;      // Record/Enum/Alias 的 SemType；Interface 为 nullptr（方法事实走 methods）
    std::vector<std::string> typeParams;
    const WhereClause* where = nullptr;
    bool isPublic = true;
    // B7：别名分类（原 CodeGen typeAliasTemplateParams_ / isFuncAliasRet 的语义）
    bool aliasIsFunc = false;
    std::vector<std::string> aliasTemplateParams;
    Origin origin;
};

// B6：F 家族返回分类（原 gcUClosureReturningFns_ / aliasRetTransparentFns_）
enum class ClosureReturnKind { None, GcUClosure, AliasTransparent };

struct FuncFact {
    CallableFact sig;
    ClosureReturnKind closureReturn = ClosureReturnKind::None;
    bool isPublic = true;
};

// 编译期声明（P4 统一可见性 / CT 索引用）
struct CtFact {
    enum class Kind { Fun, Type, Const };
    Kind kind = Kind::Fun;
    std::string name;
    bool isPublic = false;
    Origin origin;
};

struct ModuleSummary {
    ModuleId id;
    bool anyPublic = false;             // READMEs/12-modules.md §12.5 的模块级导出策略
    std::map<std::string, TypeFact> types;          // 本地名 → 类型
    std::map<std::string, FuncFact> funcs;          // 本地名 → 函数
    std::vector<MethodFact> methods;                // 本模块声明的全部方法/构造器/接口方法（含默认方法）
    std::vector<ImplFact> impls;                    // 本模块声明的 impl 方法（receiver 可为导入类型）
    std::vector<CtFact> ctFacts;                    // #fun / #type / #const
    // P1-8：静态方法索引（build 期一次建好，查询 O(1) / O(该接收者方法数)；不是懒缓存）
    //   键 = 接收者 SymbolKey（接口默认方法/扩展方法的 receiver 都落键）
    std::unordered_map<SymbolKey, std::vector<const MethodFact*>, SymbolKeyHash>
        methodsByReceiver;
    bool isExported(bool isPublic) const { return !anyPublic || isPublic; }

    // Builder 在 methods 填完后调用一次（建立 methodsByReceiver；此后只读）。
    void finalizeIndexes();

    // ---- 查询（都走 methodsByReceiver，不再线性扫描）----
    const TypeFact* type(const std::string& local) const;
    const FuncFact* func(const std::string& local) const;
    const MethodFact* method(const SymbolKey& recv, const std::string& name) const;
    const std::vector<const MethodFact*>& methodsOf(const SymbolKey& recv) const;
};

} // namespace Aura::meta
```

要点：
- `methods` 是**统一宿主**（record/enum/interface/构造器），不再按 `e.types` 过滤（B10）。
- 构造器没有单独 map：`method(receiver, name)` 里 `isConstructor` 区分。
- 接口的 `type` 指针为空（方法事实在 `methods`，投影时现造 `InterfaceSemType`，避免双份事实；B11 的 typeArgs 不再需要导出）。
- **P0-1**：普通方法/构造器走 `MethodFact::decl`（`MethodDecl*`）；接口默认方法走 `MethodFact::ifaceDefaultDecl`（`InterfaceMethodSig*`，`Stmt.h:597-608`，`defaultBody` 即默认实现体）。两者无继承关系，builder 的 `buildMethods` 必须按来源分别填这两个指针，不得强制转换。
- **P1-8**：`methodsByReceiver` 在 `ModuleSummaryBuilder` 末尾调用 `finalizeIndexes()` 一次建成（静态、只读）；`visible`/`resolve`/`method`/`methodsOf` 都查索引，不做 `for (mf : m->methods)` 线性扫描。
- **P0-2**：`ParamFact::portableDefault` 由 Sema 的 `PortableDefault` 检查写入（规则与代码见 §4.4）；导出符号的默认值不通过 ⇒ Sema 报错。非导出符号不检查（保持本地任意默认值）。
- 枚举 `valueExpr` 不进导出投影（B12）：`TypeFact::type` 是本地 module 的快照；投影到别的模块时 `TypeProjector` 会清 `valueExpr`（见 §4.4）。

### 3.4 `src/Metadata/CrossModuleContext.h`

```cpp
#pragma once
#include "ModuleSummary.h"
#include "SymbolKey.h"
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Aura::meta {

struct ImportEdge {
    std::string alias;        // 源码别名；空 = 非别名
    std::string targetPath;   // 用户模块；内置模块为空
    bool        isBuiltin = false;
    std::string builtinName;
    std::string nsName;       // 目标 C++ 命名空间（内置 = aura_rt::xxx）
    std::string moduleName;
};

struct ModuleEntry {
    ModuleId id;
    std::vector<ImportEdge> imports;   // 源码声明序（同 target 可多次）
    std::unique_ptr<ModuleSummary> summary;  // Sema 成功后由主线程 publish；之前为空
    // P2-5（D1 诊断）：driver 在 buildDecls 时填入的源码文本（绝对路径文件的原文）。
    //   reportOrigin（§4.3）据此给 Diagnostic 快照 sourceLine；由 ModuleManager/读文件一次性取得。
    std::string source;
};

class CrossModuleContext {
public:
    // ---------- 构建（顺序固定，单线程写）----------
    // 拓扑层序 × 层内路径字典序确定后调用；builtin 伪模块排最前（见 §7）。
    void buildDecls(std::vector<ModuleEntry> entries);
    // 解析级：主线程按层发布；发布后只读（E1）
    const ModuleSummary* publish(std::unique_ptr<ModuleSummary> summary);

    // ---------- 只读查询（const；无懒缓存）----------
    const std::vector<ModuleEntry>& entries() const { return entries_; }
    const ModuleEntry* entry(const std::string& path) const;
    const ModuleSummary* summary(const std::string& path) const;
    const std::vector<ImportEdge>& importsOf(const std::string& path) const;

    // 可见性：唯一实现。runtime = 本模块全部 ∪ 直接 import 的「导出符号」
    //（导出策略 = !anyPublic || isPublic）；comptime = 本模块全部 ∪ 直接 import 的 pub。
    //   覆盖：类型 / 函数 / 构造器 / 编译期符号（key.name = 本地名）。
    bool visible(const std::string& fromPath, const SymbolKey& key,
                 bool comptime = false) const;
    // 方法可见性：ownerPath = 声明方法的模块；方法经 methodsByReceiver 索引定位，
    //   不扫全 methods 表（P1-8）。扩展方法（receiver 是导入类型）按 ImplFact 出口
    //   （裁定 ③：只允许 impl 形态；isExported(implIface 存在 & sig.isPublic)）。
    bool visibleMethod(const std::string& fromPath, const std::string& ownerPath,
                       const SymbolKey& receiver, const std::string& method) const;
    // 直接 import 的 target 路径集合 / 是否为本模块
    bool isLocal(const std::string& fromPath, const SymbolKey& key) const;

    // 源码名解析：支持 "lib.Pt" / "lib::Pt" / 裸名（泛型实参后缀会被剥掉返回基名的 key）
    struct Resolved {
        SymbolKey key;
        SymbolKind kind = SymbolKind::Value;
        const ModuleSummary* module = nullptr;
        std::string cppName;       // 唯一 C++ 拼写（不含 * / 模板实参）
        std::string sourceName;    // 诊断拼写
        bool isLocal = false;
    };
    enum class Space { Any, Value, Type };
    std::optional<Resolved> resolve(const std::string& fromPath,
                                    std::string_view sourceName,
                                    Space space = Space::Any) const;
    // 只解析类型名（canonicalName 形态，含 "alias::Name<T>"）
    std::optional<SymbolKey> resolveTypeName(const std::string& fromPath,
                                             std::string_view typeName) const;

    // 唯一 C++ 拼写：本模块裸名；别名 import 用 alias::；否则目标 nsName::
    std::string cppName(const std::string& fromPath, const SymbolKey& key) const;

    // 适配器归属 = impl 方法声明所在模块（A2/A5 的唯一判据）。
    //   P1-5：同一 {record, iface} 在多个模块都有 ImplFact ⇒ 构建期报错
    //   （`duplicate impl of 'I' for 'R'`）；此时 adapterOwner 返回 nullopt，
    //   调用方（CodeGen/pre-CG 校验）按内部错误处理。
    const ModuleSummary* adapterOwner(const SymbolKey& record,
                                      const SymbolKey& iface) const;
    struct ImplConflict { SymbolKey record; SymbolKey iface; std::vector<Origin> origins; };
    // 主线程在全部 summary 发布后调用一次；发现跨模块重复 impl 返回冲突列表
    //   （main 用 reportOrigin 报诊断，报错则不进 CodeGen）。
    std::vector<ImplConflict> findImplConflicts() const;

    // 诊断源码文本（P2-5）：entry(path)->source；空 ⇒ 诊断只输出 file:line:col
    const std::string* sourceOf(const std::string& path) const;

    // 统一 typeId（P4；声明级构建时按确定序一次分配）
    uint32_t typeId(const SymbolKey& key) const;

private:
    std::vector<ModuleEntry> entries_;
    std::unordered_map<std::string, size_t> index_;
    std::unordered_map<std::string, uint32_t> typeIds_;
};

} // namespace Aura::meta
```

关键实现示意：

```cpp
// CrossModuleContext.cpp
bool CrossModuleContext::visible(const std::string& fromPath,
                                 const SymbolKey& key, bool comptime) const {
    if (key.modulePath == fromPath) return true;          // 本模块（含私有）
    const ModuleEntry* from = entry(fromPath);
    if (!from) return false;
    bool directImport = false;
    for (const auto& e : from->imports) {
        if (!e.isBuiltin && e.targetPath == key.modulePath) { directImport = true; break; }
    }
    if (!directImport) return false;                      // import 不透传（README §12.5）
    const ModuleSummary* m = summary(key.modulePath);
    if (!m) return false;
    if (comptime) {
        const auto it = std::find_if(m->ctFacts.begin(), m->ctFacts.end(),
                                      [&](const CtFact& c) { return c.name == key.name; });
        return it != m->ctFacts.end() && it->isPublic;    // # 家族：直接 import + pub
    }
    // runtime：类型/函数/构造器按 map 查（O(log n)）；方法不走这里（见 visibleMethod）
    if (const TypeFact* t = m->type(key.name)) return m->isExported(t->isPublic);
    if (const FuncFact* f = m->func(key.name)) return m->isExported(f->isPublic);
    return false;
}

bool CrossModuleContext::visibleMethod(const std::string& fromPath,
                                       const std::string& ownerPath,
                                       const SymbolKey& receiver,
                                       const std::string& method) const {
    if (ownerPath == fromPath) return true;
    const ModuleEntry* from = entry(fromPath);
    if (!from) return false;
    bool direct = false;
    for (const auto& e : from->imports)
        if (!e.isBuiltin && e.targetPath == ownerPath) { direct = true; break; }
    if (!direct) return false;                            // import 不透传
    const ModuleSummary* owner = summary(ownerPath);
    if (!owner) return false;
    const auto it = owner->methodsByReceiver.find(receiver);   // P1-8：静态索引
    if (it == owner->methodsByReceiver.end()) return false;
    const MethodFact* found = nullptr;
    for (const MethodFact* mf : it->second) {
        if (mf && mf->sig.name == method) { found = mf; break; }
    }
    if (!found) return false;
    // 方法随其接收者类型公开（README §12.5 规则 2）：receiver 是 owner 自己声明的类型
    //   ⇒ 看该类型是否导出（不再单独看方法 isPublic）；否则是扩展方法 ⇒ 必须 impl 形态
    //   （implIface 有值，裁定 ③），按模块导出策略看方法 isPublic。
    if (receiver.modulePath == ownerPath) {
        if (const TypeFact* tf = owner->type(receiver.name))
            return owner->isExported(tf->isPublic);
    }
    return found->implIface.has_value() && owner->isExported(found->sig.isPublic);
}

std::string CrossModuleContext::cppName(const std::string& fromPath,
                                        const SymbolKey& key) const {
    if (key.modulePath == fromPath) return key.name;
    const ModuleEntry* from = entry(fromPath);
    if (!from) return key.name;
    // 1) 直接 import 的别名：保持既有产物形态（alias::Name；namespace alias 在 header 已发）
    for (const auto& e : from->imports) {
        if (!e.isBuiltin && !e.alias.empty() && e.targetPath == key.modulePath)
            return e.alias + "::" + key.name;
    }
    // 2) 非别名直接 import / 经依赖签名传递来的类型：目标真实命名空间
    //    （目标头一定被直接依赖的头 #include 过；nsName 全局可见）
    const ModuleEntry* tgt = entry(key.modulePath);
    return tgt ? SymbolSpeller::cpp(tgt->id.nsName, key.name) : key.name;
}
```

适配器归属与重复 impl（P1-5）：

```cpp
// 方法一：遍历 entries_ 的 summary.impls（构建期/CodeGen 查询，方法数有限；可在 publish 后缓存）
const ModuleSummary* CrossModuleContext::adapterOwner(const SymbolKey& rec,
                                                      const SymbolKey& iface) const {
    const ModuleSummary* owner = nullptr;
    for (const auto& e : entries_) {
        if (!e.summary) continue;
        for (const ImplFact& im : e.summary->impls) {
            if (!(im.record == rec) || !(im.iface == iface)) continue;
            if (owner && owner != e.summary.get()) return nullptr;  // 多模块重复 ⇒ nullopt
            owner = e.summary.get();
        }
    }
    return owner;
}

// 主线程在全部 summary 发布之后、CodeGen 之前调用一次；main 对每条冲突 reportOrigin(...)
//   `duplicate impl of '<iface>' for '<record>'`，有错即 return 1（不上 CodeGen）。
std::vector<CrossModuleContext::ImplConflict> CrossModuleContext::findImplConflicts() const {
    std::map<std::pair<std::string, std::string>, std::vector<const ImplFact*>> byPair;
    for (const auto& e : entries_) {
        if (!e.summary) continue;
        for (const ImplFact& im : e.summary->impls)
            byPair[{im.record.modulePath + "\x1f" + im.record.name,
                    im.iface.modulePath + "\x1f" + im.iface.name}].push_back(&im);
    }
    std::vector<ImplConflict> out;
    for (const auto& [k, facts] : byPair) {
        std::set<std::string> modules;
        for (const ImplFact* f : facts) modules.insert(f->record.modulePath /* owner? */);
        // 注：owner 应为声明 impl 的模块（ImplFact 所在 ModuleSummary::id.path）；
        // 实现时在 ImplFact 增加 `std::string ownerPath;`（或由外层 entries_ 提供）。
        if (modules.size() > 1) { /* 收集 origins 进 out */ }
    }
    return out;
}
```

> 实现注：`ImplFact` 增加 `std::string ownerPath;`（= 声明该 impl 方法的模块 `ModuleSummary::id.path`）；同一模块内同 `{record, iface}` 的多个方法合法（同 owner），不同模块才是冲突。`adapterOwner` 用 `im.ownerPath` 判重。

`resolve()` 规则（实现期照此写，测试覆盖）：

1. 先把 `sourceName` 拆成 `{prefix, local}`：取最后一个 `.` 或 `::` 之前为 prefix；去掉类型实参后缀 `<...>` 与尾 `*` 得到 base。`prefix` 为空 ⇒ 裸名。
2. prefix 非空：
   - 在 `from` 的 import 表里找 `alias == prefix`（别名）或 `moduleName == prefix`（非别名）或 `nsName == prefix`（C++ 名）→ 目标模块；在目标 summary 找 `local`（类型/函数/方法宿主）。
   - 找不到 ⇒ 尝试把 prefix 当成本模块类型（如 `T.method`——实际不会）⇒ 失败返回 nullopt。
3. prefix 为空：本模块 summary 优先（类型 / 函数 / 方法宿主）；再按 `from` 的 import 声明序逐个找（导出且可见）；多个命中取**第一个**（与 Sema `defineGlobal` 先到先得一致；CT 侧另走 `resolveAll` 报 ambiguous）。
4. 结果 `cppName`：若命中的是别名 import（第 2 步）⇒ `alias::local`；若裸名命中非别名导入 ⇒ `nsName::local`；本模块 ⇒ 裸名。
   （若同一 target 有多个别名，取 `from` 的 import 序第一个；`cppName` 与 `resolve` 一致。）

### 3.5 `ModuleSummaryBuilder`

```cpp
// src/Metadata/ModuleSummaryBuilder.h
#pragma once
#include "ModuleSummary.h"
#include <memory>

namespace Aura {
class SemAnalyzer;
struct Program;
}
namespace Aura::meta {
class CrossModuleContext;

class ModuleSummaryBuilder {
public:
    // 在模块 Sema 成功后调用（模块线程内）。依赖模块的 summary 均已发布（拓扑层保证）。
    // 只读 sema 的私有态（SemAnalyzer 声明 friend class meta::ModuleSummaryBuilder）。
    static std::unique_ptr<ModuleSummary> build(const SemAnalyzer& sema,
                                                const Program& program,
                                                const ModuleId& id,
                                                const CrossModuleContext& ctx);
};
}
```

SemAnalyzer 侧新增（`src/Sema/SemAnalyzer.h`）：

```cpp
namespace meta { struct ModuleSummary; class ModuleSummaryBuilder; }

class SemAnalyzer {
public:
    // 替代 importExports：注入只读上下文，此后 importExports 删除
    void setCrossModule(const meta::CrossModuleContext* ctx, std::string modulePath);
    [[nodiscard]] std::unique_ptr<meta::ModuleSummary> buildSummary(const Program& program) const;

private:
    friend class meta::ModuleSummaryBuilder;
    const meta::CrossModuleContext* xmod_ = nullptr;
};
```

构建内容（`ModuleSummaryBuilder.cpp` 的结构，逐段可独立测）：

| 段 | 来源（SemAnalyzer 私有态） | 产物 |
| :-- | :-- | :-- |
| `buildTypes` | `symtab_` 顶层非 imported、可见性过滤 | `TypeFact`（Record/Enum/Alias/Interface；`typeParams`/`where`；`aliasIsFunc`/`aliasTemplateParams` 由 `TypeFacts` 算；Interface 的 type 置空） |
| `buildFuncs` | `SymKind::Function` + `Program` 的 `FunDecl`（取默认值 AST、`where`、`throws`） | `FuncFact`（`sig`；`closureReturn` 由 `TypeFacts::classifyClosureReturn`） |
| `buildCtors` | `Symbol::ctorDeclared/ctorParams/ctorReturnType` + 对应 `MethodDecl` | `MethodFact{isConstructor=true}`（`where` 取 **MethodDecl 自己的** `where`，B13） |
| `buildMethods` | `typeMethods_` 与 `Program` 的 `MethodDecl`；接口默认方法来自 `InterfaceDecl::methods` 的 `InterfaceMethodSig` | `MethodFact`（默认值 AST、`defaultCount`、`hasDefaultBody`、`hasCppImpl`、`implIface`、`receiver` 键）；普通方法填 `decl`，接口默认方法填 `ifaceDefaultDecl`（P0-1） |
| `buildImpls` | `recordImplIfaces_` + `MethodDecl::implInterface/implTypeArgs` | `ImplFact{recordKey, ifaceKey, methodName, implDecl}` |
| `buildCtFacts` | `Program` 顶层 `#fun`/`#type`/`#const` | `CtFact`（`isPublic`，`Origin`） |
| `buildCoro` | `CoroAnalysis::run(self, program, ctx, ioSync)` | 回填 `FuncFact::sig.isCoroutine` / `MethodFact::sig.isCoroutine`（含接口默认方法） |
| `buildCtorsWhere` | 同上 | B13 |

**方法 receiver 键的解析**：`MethodDecl::receiverType` 是源码拼写（本地 `Pt` 或导入 `lib::Pt` / 别名 `lib.Pt`），用 `ctx.resolveTypeName(id.path, receiverType)` 得 `SymbolKey`（对本地返回本模块键，对导入返回目标模块键）。解析失败（未解析类型/编译期方法 `#X`）记 `nullopt` + diagnostic 留给 Sema（builder 不报错）。

**收尾**：`build()` 最后调用 `out->finalizeIndexes()`（建立 `methodsByReceiver` 静态索引，P1-8）；`buildCoro` 填完 `isCoroutine` 后、发布前执行（发布后不可改）。`ParamFact::portableDefault` 由 Sema 的 `PortableDefault` 检查结果复制（§4.4）。

### 3.6 协程判定上移（`CoroAnalysis`）

- 把 `CodeGen/CoroDecide.cpp` 的 `CoroScanner` 与固定点循环搬到 `src/Metadata/CoroAnalysis.cpp`；`closureBodyIsCoro` 的闭包相关逻辑仍由 CodeGen 保留（运行时闭包判定依赖生成期变量集），但**具名函数/方法/接口默认方法**的协程事实只由 `CoroAnalysis` 产生。
- P1-3 准确口径：`decideCoro(FunDecl/MethodDecl/BlockStmt)` **类外无调用，类内 4 处**——`CodeGen.cpp:806/814/836`（固定点三处）、`DeclGen.cpp:341`（接口默认方法）；这 4 处随 P2 的 `CoroAnalysis` 迁移一起删除。`ifaceNameForMethod` 全仓**无任何调用**（`CodeGen.h:271` 声明 + `CoroDecide.cpp:292` 定义，grep 核实），可随批删除。`CoroScanner` 类上移后，CodeGen 的 `closureBodyIsCoro` 仍可调用它（同一个扫描器，避免两份判定），但不再读 `coroutineFunctions_`。
- 扫描器的 `coroFns_` 查找改成回调（解决跨模块 + 别名）：

```cpp
// CoroAnalysis.h
namespace Aura::meta {
struct CoroLookup {
    // 源码名（本地名 / 非别名裸名 / "alias.name"）→ 是否协程
    std::function<bool(const std::string& sourceName)> fnIsCoro;
    // 接收者类型推断 + 方法名 → 是否协程（解析到 SymbolKey 后查目标 summary）
    std::function<bool(const SemType* recvType, const std::string& method)> methodIsCoro;
};
class CoroAnalysis {
public:
    // 固定点：只增不减，直到一轮无新增。写回 self.funcs/methods 的 sig.isCoroutine
    static void run(ModuleSummary& self, const Program& program,
                    const CrossModuleContext& ctx, bool ioSync);
};
}
```

`CoroLookup` 的两种实现：
- 模块内固定点：`fnIsCoro` 先查本地已标记集合，再查 `ctx.resolve(id.path, name)` → 依赖 summary 的 `FuncFact::sig.isCoroutine`；`methodIsCoro` 对 `RecordSemType/EnumSemType` 的 canonicalName 剥 `<` 后 `ctx.resolveTypeName` → `summary.method(key, method)->sig.isCoroutine`；对 `MethodCallExpr` 的 import 别名对象（`lib.slow()`）另查 `ctx.resolve(id.path, "lib.slow", Value)`。
- 闭包（`closureBodyIsCoro`）：仍由 CodeGen 用 `CoroScanner`（闭包变量集在生成期才知道），但把 `CoroScanner` 的具名函数判定改为同样的回调，不再读 `coroutineFunctions_`。

这样 A1 消除：任何模块的具名协程事实在 summary 里，CodeGen 生成函数签名、调用点 `co_await`、`let` 初始化判定都查 `ModuleView`。

---

### 3.7 `ModuleView` —— CodeGen 的固定视角（P1-1 补齐）

`ModuleView` 是「一个模块视角」的只读适配器：只持有 `const CrossModuleContext*` + `selfPath`，把全部查询固定到 `fromPath = selfPath`。CodeGen 每个模块在 `generate()` 入口构造一个，放进 `CgContext`/`CgModuleEnv`；它本身无状态缓存（每次转发 `ctx` 的 const 查询，不违反 E1）。

```cpp
// src/Metadata/ModuleView.h
#pragma once
#include "CrossModuleContext.h"
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Aura {
struct ASTNode;
}
namespace Aura::meta {

class ModuleView {
public:
    ModuleView(const CrossModuleContext& ctx, std::string selfPath);

    const ModuleSummary& self() const;            // 必须存在（Sema 成功后才会进 CodeGen）
    const ModuleEntry& selfEntry() const;
    const std::string& selfPath() const { return selfPath_; }
    const std::vector<ImportEdge>& imports() const { return selfEntry().imports; }

    // 解析 / 可见性 / 拼写（固定 fromPath = selfPath_）
    std::optional<CrossModuleContext::Resolved> resolve(
        std::string_view name,
        CrossModuleContext::Space space = CrossModuleContext::Space::Any) const;
    std::optional<SymbolKey> resolveTypeName(std::string_view typeName) const;
    bool visible(const SymbolKey& key, bool comptime = false) const;
    bool visibleMethod(const std::string& ownerPath, const SymbolKey& recv,
                       const std::string& method) const;
    std::string cppName(const SymbolKey& key) const;
    const ModuleSummary* summaryOf(const SymbolKey& key) const;

    // 类型化查询（本地/导入/别名限定/裸名统一入口）
    const TypeFact* typeFact(std::string_view name) const;
    const FuncFact* funcFact(std::string_view name) const;
    bool isKnownTypeName(std::string_view name) const;   // A6 伪模板判据
    const MethodFact* method(std::string_view recvSpelling,
                             const std::string& methodName) const;
    const MethodFact* ctor(std::string_view typeSpelling) const;   // 构造器（isConstructor）
    std::vector<const ASTNode*> defaultsOfFunc(std::string_view callee) const;
    std::vector<const ASTNode*> defaultsOfCtor(std::string_view callee) const;
    std::vector<const ASTNode*> defaultsOfMethod(std::string_view recvSpelling,
                                                 const std::string& methodName) const;
    bool isCoroutineFunc(std::string_view callee) const;
    bool isCoroutineMethod(std::string_view recvSpelling,
                           const std::string& methodName) const;

    // 适配器（A2/A5）：委托 ctx.adapterOwner（唯一模块）+ 名字拼装
    const ModuleSummary* adapterOwner(const SymbolKey& rec, const SymbolKey& iface) const;
    bool adapterOwnedHere(const SymbolKey& rec, const SymbolKey& iface) const;
    std::string adapterCppName(const SymbolKey& rec, const SymbolKey& iface,
                               const std::string& method, bool wantImpl) const;
private:
    const CrossModuleContext* ctx_;
    std::string selfPath_;
};
} // namespace Aura::meta
```

关键方法实现骨架（`src/Metadata/ModuleView.cpp`）：

```cpp
const ModuleSummary& ModuleView::self() const { return *ctx_->summary(selfPath_); }

const TypeFact* ModuleView::typeFact(std::string_view name) const {
    auto r = resolve(name, CrossModuleContext::Space::Type);
    return (r && r->module) ? r->module->type(r->key.name) : nullptr;
}

bool ModuleView::isKnownTypeName(std::string_view name) const {
    const std::string bare = stripTypeArgsAndPtr(name);   // "Stack<int>*" → "Stack"
    if (self().types.contains(bare)) return true;
    if (resolve(bare, CrossModuleContext::Space::Type)) return true;
    return isBuiltinTypeName(bare);                       // P3 查 BuiltinRegistry；P4 后走 ctx 的 builtin 条目
}

const MethodFact* ModuleView::method(std::string_view recvSpelling,
                                     const std::string& methodName) const {
    auto rk = resolveTypeName(recvSpelling);              // receiver 拼写 → 类型 SymbolKey
    if (!rk) return nullptr;
    auto lookup = [&](const ModuleSummary& m) -> const MethodFact* {
        const auto it = m.methodsByReceiver.find(*rk);    // P1-8 静态索引，O(1)
        if (it == m.methodsByReceiver.end()) return nullptr;
        for (const MethodFact* mf : it->second)
            if (mf && mf->sig.name == methodName) return mf;
        return nullptr;
    };
    // 次序：本模块（本地扩展/impl）→ receiver 声明模块 → 直接 import 的模块（import 声明序）
    if (const MethodFact* mf = lookup(self()); mf) return mf;
    if (const ModuleSummary* rm = ctx_->summary(rk->modulePath)) {
        if (const MethodFact* mf = lookup(*rm);
            mf && visibleMethod(rm->id.path, *rk, methodName)) return mf;
    }
    for (const auto& e : selfEntry().imports) {
        if (e.isBuiltin) continue;
        const ModuleSummary* m = ctx_->summary(e.targetPath);
        if (!m) continue;
        if (const MethodFact* mf = lookup(*m);
            mf && visibleMethod(m->id.path, *rk, methodName)) return mf;
    }
    return nullptr;
}

const MethodFact* ModuleView::ctor(std::string_view typeSpelling) const {
    auto tk = resolveTypeName(typeSpelling);
    if (!tk) return nullptr;
    const ModuleSummary* m = ctx_->summary(tk->modulePath);
    if (!m) return nullptr;
    const auto it = m->methodsByReceiver.find(*tk);
    if (it == m->methodsByReceiver.end()) return nullptr;
    for (const MethodFact* mf : it->second) {
        if (!mf || !mf->isConstructor || mf->sig.name != tk->name) continue;
        if (m->id.path == selfPath_ || visibleMethod(m->id.path, *tk, mf->sig.name)) return mf;
    }
    return nullptr;
}

std::vector<const ASTNode*> ModuleView::defaultsOfFunc(std::string_view callee) const {
    const FuncFact* f = funcFact(callee);
    std::vector<const ASTNode*> out;
    if (!f) return out;
    out.reserve(f->sig.params.size());
    for (const auto& p : f->sig.params) out.push_back(p.defaultExpr);
    return out;
}

std::vector<const ASTNode*> ModuleView::defaultsOfMethod(std::string_view recv,
                                                         const std::string& method) const {
    const MethodFact* mf = method(recv, method);
    std::vector<const ASTNode*> out;
    if (!mf) return out;
    out.reserve(mf->sig.params.size());
    for (const auto& p : mf->sig.params) out.push_back(p.defaultExpr);
    return out;
}

bool ModuleView::visibleMethod(const std::string& ownerPath, const SymbolKey& recv,
                               const std::string& method) const {
    return ctx_->visibleMethod(selfPath_, ownerPath, recv, method);
}

bool ModuleView::isCoroutineFunc(std::string_view callee) const {
    auto r = resolve(callee, CrossModuleContext::Space::Value);
    if (!r || !r->module) return false;
    const FuncFact* f = r->module->func(r->key.name);
    return f && f->sig.isCoroutine;
}

bool ModuleView::adapterOwnedHere(const SymbolKey& rec, const SymbolKey& iface) const {
    const ModuleSummary* owner = ctx_->adapterOwner(rec, iface);
    return owner && owner->id.path == selfPath_;
}

std::string ModuleView::adapterCppName(const SymbolKey& rec, const SymbolKey& iface,
                                       const std::string& method, bool wantImpl) const {
    const ModuleSummary* owner = ctx_->adapterOwner(rec, iface);
    if (!owner) return {};                                // 0 或多个：调用方报内部错误
    const std::string bare = AuraNames::safeName(rec.name) + AuraNames::safeName(iface.name);
    const std::string full = owner->id.path == selfPath_
        ? bare : SymbolSpeller::cpp(owner->id.nsName, bare);
    return wantImpl ? (full + "::" + AuraNames::safeName(method) + "Impl") : full;
}
```

> 实现细节：`defaultsOfCtor(callee)` = `ctor(callee)` 的 params `defaultExpr`（`methodsByReceiver[类型 key]` 里 `isConstructor && sig.name == 类型本地名`，P1-8 索引）。`isCoroutineMethod` = `method(...)` 后读 `sig.isCoroutine`（`method` 已做可见性/索引）。
> 所有 `defaultsOf*` 返回的 `defaultExpr` 只可能是 §4.4 判定为可移植的表达式（导出符号）；调用方 `genExpr` 仍走既有表达式发射，但不会依赖调用方名字作用域（闭包默认值自带自包含作用域，由 bug-06 的既有物化路径处理）。

## 4. Sema 迁移（ImportProjection + 身份）

### 4.1 入口替换

```cpp
// src/Sema/SemAnalyzer.cpp
void SemAnalyzer::setCrossModule(const meta::CrossModuleContext* ctx, std::string modulePath) {
    xmod_ = ctx;
    modulePath_ = std::move(modulePath);   // 既有成员，同 key
}

// analyze() 开头（原 main 里逐 dep 调 importExports 改为这里一次性投影）
if (xmod_) importProjection::install(*this);
```

```cpp
// src/Sema/ImportProjection.cpp（Sema 侧消费者；声明放 SemAnalyzer.h 私有成员）
void SemAnalyzer::installImports() {
    for (const meta::ImportEdge& e : xmod_->importsOf(modulePath_)) {
        if (e.isBuiltin) { installBuiltinAlias(e); continue; }  // 维持现 registerBuiltinImportAliases 逻辑
        const meta::ModuleSummary* s = xmod_->summary(e.targetPath);
        if (!s) continue;                                     // 依赖未发布（不该发生；防御）
        const meta::ImportBinding binding{e.alias, e.targetPath, false, {}};
        projectModule(*s, binding);
    }
}

void SemAnalyzer::projectModule(const meta::ModuleSummary& src,
                                const meta::ImportBinding& bind) {
    for (const auto& [local, tf] : src.types) {
        if (!src.isExported(tf.isPublic)) continue;
        Symbol sym;
        sym.name = meta::SymbolSpeller::dot(bind.alias, local);
        if (tf.kind == meta::TypeFact::Kind::Interface) {
            sym.kind = SymKind::Interface;
            // 接口方法签名从 summary.methods(receiver=src key) 现造 MethodSig；
            // paramTypes/returnType 经 TypeProjector 限定为导入侧拼写
            buildInterfaceSymbol(sym, src, tf, bind);
        } else {
            sym.kind = SymKind::TypeAlias;
            sym.type = tf.type ? meta::TypeProjector::project(*tf.type, bind, *xmod_)
                               : ErrorSemType::make();
        }
        sym.where = tf.where;
        sym.typeParams = tf.typeParams;
        sym.isImported = true;
        symtab_.defineGlobal(std::move(sym));
    }
    // 构造器：沿用 bug-146/152 的「合并进同名 TypeAlias」规则（目标名 = dot(alias, name)）
    for (const auto& mf : src.methods) {
        if (!mf.isConstructor) continue;
        // ... 取 src.methods 中 receiver == src 键的 ctor；合并 ctorParams/ctorReturnType/throws/where
    }
    for (const auto& [name, ff] : src.funcs) {
        if (!src.isExported(ff.isPublic)) continue;
        importFuncSymbol(meta::SymbolSpeller::dot(bind.alias, name), ff.sig, bind);
    }
    // 方法：键用 SymbolKey（见 4.2），不拼 "alias::rec" 字符串
    for (const auto& mf : src.methods) {
        if (!mf.receiver) continue;
        const meta::SymbolKey recvKey = mf.receiver->modulePath == src.id.path
            ? *mf.receiver                              // 方法挂在依赖自己的类型上
            : *mf.receiver;                             // 方法挂在更早模块的类型上（扩展方法）
        importedMethods_[recvKey].push_back(projectMethodSig(mf, bind));
    }
    // impl：以 {recordKey, ifaceKey} 入表（见 4.2）
    for (const auto& im : src.impls)
        importedImpls_[im.record].push_back(meta::ImplRef{im.iface, im.implDecl});
    // 别名占位符（belongsToModule）
}
```

`TypeProjector`（替换 `qualifyRecordTypes`，B9）：

```cpp
// src/Metadata/TypeProjector.h
struct TypeProjector {
    // 深拷贝 + 按导入绑定限定。覆盖全部 SemType 具体类型：
    //   RecordSemType (canonicalName + fields)
    //   EnumSemType (declModule + bindingType + variants.valueType)
    //   UnionSemType / OptionalSemType / ListSemType / IterSemType
    //   FuncSemType (params/return/where)
    //   InterfaceSemType (name + typeArgs + methods)
    //   AnySemType::inner
    //   CallableSemType::origins  (每个 FuncSemType 深拷贝并限定)
    //   GenericSemType::resolvedName（含内嵌泛型的重新限定）
    //   Error/Prim/None/Generic 其余：clone
    static std::unique_ptr<SemType> project(const SemType& t, const ImportBinding& bind,
                                            const CrossModuleContext& ctx);
    // 就地归一（builder 端用）
    static void normalize(SemType& t, const ModuleId& ownerModule);
};
```

规则：
- Record：`canonicalName` 若已含 `::` 保留；否则 `alias + "::" + name`（别名 import）；非别名 import 仍**保留裸名**（与旧行为同位）——身份比较不再靠它，CodeGen 用 `ctx.cppName` 输出正确 C++ 名。
- Interface：`name` 若不含 `.`/`::` ⇒ `alias + "." + name`（别名）；typeArgs/methods 递归。
- Enum：`declModule` 保持别名（非别名留空）；`bindingType`/variants 递归。
- `Any/Callable/Generic` 的内层补上（B9 新增的 4 类）。
- 枚举 `valueExpr`：对**非声明模块**的投影清空（`valueExpr = nullptr`）；声明模块本地生成走自己的 `EnumSemType`（B12）。
- 返回类型是函数别名/泛型函数时，`aliasIsFunc`/`aliasTemplateParams` 来自 `TypeFact`，不再由 CodeGen 重算（B7）。

### 4.2 Sema 身份表迁移（A7/A14 的核心）

| 现成员（`SemAnalyzer.h`） | 现状键 | 改为 |
| :-- | :-- | :-- |
| `importedMethods_` (`:713`) | `"alias::Rec"` | `std::map<meta::SymbolKey, std::vector<MethodSig>>`（key = 解析后的 receiver 键） |
| `importedImplKeys_` (`:770`) | `qkey` 字符串 | `std::set<meta::SymbolKey>` |
| `recordImplIfaces_` (`:761`) | `"alias::rec"` / 裸名 | `std::map<meta::SymbolKey, std::vector<meta::ImplRef>>`；`ImplRef{ SymbolKey iface; const MethodDecl* implDecl; }` |
| `recordMethodNames_` | 裸 `key` | `std::set<meta::SymbolKey>` 或保留按 receiver 本地名（本地查重） |
| `findRecordMethod(canonicalName, method)` | 字符串切片 | 先 `ctx.resolveTypeName(modulePath_, canonicalName)` → key；本地 summary/类型表按 key 的 `name` 查本模块 `typeMethods_`，跨模块查 `importedMethods_[key]` |
| `hasIface(canonicalName, iface)` / `implHas` | 字符串 `iface` 比较 | 两侧都 `resolveTypeName` → `SymbolKey` 比较；`WhereClause` 里的 trait 名同样解析（失败保留原文诊断） |
| `CallInfer.cpp:1072` 的 `lookup(rec->canonicalName.substr(0, recLt))` | `lib::Stack` 查不到 `lib.Stack` | `ctx.resolveTypeName(modulePath_, rec->canonicalName)` → `Symbol`/`typeParams` |
| `importFuncSymbol(const std::string&, const FuncExport&, const std::string& alias)` | 第二参 `FuncExport`（将删除） | `importFuncSymbol(const std::string& name, const meta::CallableFact& f, const meta::ImportBinding& bind)`；内部用 `TypeProjector::project` 生成 params/return |

`recordImplIfaces_` 的所有读写点（`DeclChecker.cpp:498-501` 收集、`SemAnalyzer.h:773-781` `implHas`、`:853-859` `findImplDecl`、`MetaMountChecker.cpp:154-156`）都改为构造/查询 `SymbolKey`（本地 record/iface 用 `{modulePath_, name}`；导入用 `resolveTypeName`）。这是 A14 + bug-215 的根治点：`where { T impl lib.Shape }` 的 trait 名也被解析成目标模块接口键，不再只比裸名。

#### 导入绑定与符号安装

- `installImports` 遍历 `xmod_->importsOf(modulePath_)` 的**全部**条目；同一依赖两个别名 ⇒ 两次投影（符号名分别为 `a.Pt` / `b.Pt`，各自 `isImported`）。
- 非别名同名冲突：按 import 声明序先到先得（与旧 `defineGlobal` 同语义）；新增一个诊断（见 §11 决策 1）。
- 本地原名与导入名相撞：保持旧优先级（本地先声明则导入被拒；`Scope::define` 行为不变）。

### 4.3 失败短路（A15）与诊断归属（D1）

```cpp
// main.cpp 层内（伪码，细节见 §4.1/§5.4）
for (auto& layer : layers) {
    // 1) 评估跳过集合：直接依赖 failed 的模块 → 记一条 "dependency 'x' failed to analyze" 诊断，跳过
    // 2) 对其余模块并行 Sema + buildSummary（模块线程，读 xmod 已发布层）
    // 3) 主线程按层内 path 字典序：
    //    · diag.mergeFrom(moduleDiag)
    //    · 若该模块 analyze 失败：state=Failed，不 publish summary
    //    · 否则 xmod.publish(&summary)（ModuleInfo 保存只读指针）
    // 4) 若本层有任何 Failed → 后续层全部标记 Skipped；循环结束后若有失败 → 打印诊断 → return 1（不进入 CodeGen）
}
```

- **不再导出半成品**：失败模块的 summary 不构建/不发布；已发布模块不受影响（它们不依赖失败模块，拓扑保证）。
- 下游模块不跑 Sema（登记 Skipped + 单条诊断），避免级联误报；`CodeGen` 只对 `state==Ok` 的模块运行（A15）。
- 级联诊断数量变化需同步既有测试断言（见 §10 回归清单）。

D1 的 Origin（P2-5：源码持有者写死）：

```cpp
// 1) DiagnosticEngine 新增「直接给 file + 源文本」的入口（不改既有 report/print 契约）：
//    report() 会把 file 覆盖成当前 fileName_、sourceLine 从当前 source_ 取（DiagnosticEngine.cpp:31-33），
//    因此不能用 report() 报跨模块来源；新增：
void DiagnosticEngine::reportAt(DiagSeverity sev, DiagCode code,
                                const std::string& file, const std::string& sourceText,
                                int line, int col, const std::string& msg,
                                const std::string& hint = "");
//    实现：构造 Diagnostic{range={line,col,col}, message, fixHint}；
//          d.file = file；d.sourceLine = lineAt(sourceText, line)（sourceText 为空则不填）；
//          走既有去重/计数逻辑后 push（不覆盖 file / sourceLine）。

// 2) src/Metadata/MetadataDiag.h（依赖 Diag + CrossModuleContext）
void reportOrigin(DiagnosticEngine& diag, const CrossModuleContext& ctx,
                  const Origin& o, const std::string& msg,
                  const std::string& hint = "");
//    实现：const std::string* src = ctx.sourceOf(o.file);
//          diag.reportAt(DiagSeverity::Error, DiagCode::None, o.file, src ? *src : "",
//                        o.line, o.col, msg, hint);
```

- `Origin.file` = 模块 `sourcePath`（绝对）；`line/col` = 节点位置。
- **源码持有者（P2-5 / 审查 P2-5）**：`ModuleEntry::source` 由 driver 在 `buildDecls` 时用 `readFile(module.sourcePath)` 填入（`ModuleManager`/main 一次性读，只在诊断/`errorAt` 用）；`CrossModuleContext::sourceOf(path)` 返回其指针。`main.cpp` 的 `moduleDiags` 已是另一份源文本（每模块 diag 自己持有），不需合并；`reportOrigin` 只读 `ModuleEntry::source`。
- `ModuleSummary` 的每个 fact 带 `Origin`（类型/函数/方法/impl/ctor）；跨模块求值（`where` 求值、`by #f` 谓词、模板参数校验）报错用 `reportOrigin(...)`。
- 无源码文本时（测试构造的 context）仍输出 `file:line:col`，只是没有源码片段（可接受）。

### 4.4 导出默认值的可移植性（P0-2）与重复 impl 校验（P1-5）

#### 4.4.1 P0-2：默认值必须在调用方上下文可生成

问题（审查 P0-2 实测成立）：`ModuleSummary` 的 `defaultExpr` 指向**依赖模块 AST**；跨模块调用点补默认实参时 `genExpr(*defaults[k], …)` 用的是**调用方**的名字作用域/类型映射。若默认值含 record 字面量、依赖模块常量/函数调用、别名类型名等，会生成裸名或错符号 ⇒ 坏 C++。现有 `crossDefaults_`（跨模块函数默认值）已存在同样的缺陷面（`ExprCall.cpp:1057+`/`ExprMethodCall.cpp:1055+`），P3 的 A3 会让方法/构造器也走这条路，必须在 Sema 挡住。

**规则（按代裁 B 细化）**：一个**导出**可调用对象（导出函数/方法/构造器）的默认值必须“可移植”——其求值不依赖声明模块的名字作用域：

1. 字面量：`int` / `float` / `string` / `bool` / `none`；
2. 由可移植子表达式组成的一元/二元/条件/逻辑/括号表达式（`-1`、`1 + 2`、`a > 0 ? 1 : 2` 等可折叠/纯运算表达式）；
3. **自包含闭包字面量**：闭包体内自由名只允许其自身形参/局部名 + 外层可调用对象的类型参数（以及语言内置运算），不得引用外层形参/变量/模块常量/函数/类型名。
4. 其它一律禁止：标识符（模块常量、外层形参、函数名、类型名）、record/list 字面量、成员访问、调用（闭包体内对自身形参的调用除外）、`self` 等。

> ✅ **主人裁定（2026-12-16）**：**选 A**——保留「自包含闭包」作为可移植默认值；其余按代裁 B 收窄。既有测试 `CodeGen.CrossModuleGenericDefaultClosureMaterialized`（`test/codegen/test_codegen_concurrency_gc.cpp:467-574`，bug-06）覆盖的跨模块泛型函数闭包默认值继续有效。
> **裁定配套（必须做到，不能降级）**：该测试只覆盖**跨模块函数**（`m.useT(...)` 的 isNs 路径）；跨模块**方法/构造器**默认闭包是 A3 新增面，没有既有覆盖 ⇒ P3 必须补正例单测（方法/构造器各一，含泛型 receiver/类型参数物化与 `CallableObj`/`__GcUClosure` 包装）。若某形态的物化/装箱确实走不通，Sema 必须报错拒绝（不得生成坏 C++ 或静默降级）；「自包含」允许的 **receiver 泛型参数**也计入 enclosingTypeParams。

**实现**：

```cpp
// src/Metadata/TypeFacts.h
// 纯语法/作用域判定，不含语义上下文（运行于 CT 展开之后、Sema 导出检查）
bool isPortableDefault(const ASTNode& expr,
                       const std::set<std::string>& enclosingTypeParams);
```

- 递归规则（实现要点）：`Int/Float/String/Bool/None` → true；`Unary/Binary/Conditional` 的操作数全可移植（`Pipe` 不允许，含调用语义）；`FunExpr` → 用 `IdRefCollector`/`DeclaredCollector` 收集体内自由标识符，只允许闭包自身形参/局部声明 + `enclosingTypeParams`（含 receiver 泛型参数）；`Identifier`/`MemberAccess`/`CallExpr`/`RecordExpr`/`ListExpr`/`IndexExpr` 等 → false（闭包内部另行递归）。闭包内类型标注只允许类型形参/内置基础类型（引用模块类型名视为不可移植）。
- **N3（二审 P2）落实**：`IdRefCollector`/`DeclaredCollector` 当前是 `CodeGenerator` 嵌套类（`CodeGen.h:310/363`）⇒ 先原样提升到 `src/AST/AstWalk.h`（与既有 `AssignTargetCollector`/`CallTargetScanner` 同处；纯 AST、零 CodeGen 依赖），类名/行为不变；`CodeGen.h` 只保留 using/include；Sema 的 `checkExportedDefaults` 与 `isPortableDefault` 直接使用这两个公共收集器；新增 `test/ast`（或现有 parser/walk 测试）单测验证两收集器在提升后的语义。`CgWalkers.h` 不再重复定义（原 plan §6.1 的 CgWalkers.h 改为仅 `#include "../AST/AstWalk.h"` 或取消）。
- **Sema 检查点**：`SemAnalyzer::analyze()` 末尾（CT 展开已把 `#const`/`#(...)` 变成字面量），新增 `checkExportedDefaults(program)`：遍历**本模块导出策略下会导出的**函数/方法/构造器，对其带默认值的形参调用 `TypeFacts::isPortableDefault(expr, callableTypeParams)`；不通过 ⇒ `error(*expr, "default value of exported '<name>' must be portable across modules (literal, foldable constant expression, or self-contained closure)")`，附 hint「cross-module default values cannot reference names local to the declaring module; pass the argument explicitly at the call site」。
- **N4（二审 P2）落实（导出判定的单一真源）**：导出判定 = `!anyPublic || isPublic`，与 `ModuleSummary::isExported` **同式**。Sema 分析期已经拿得到模块级 `anyPublic`——成员 `hasAnyPub_`（`SemAnalyzer.h:656`）在 `DeclChecker.cpp:596` 置位，`extractExports`（`SemAnalyzer.cpp:495`）即用 `hasAnyPub_ && !sym.isPublic` 过滤 ⇒ `checkExportedDefaults` 直接用 `!hasAnyPub_ || sym.isPublic`（不留到 builder 补检）；`ModuleSummaryBuilder` 用同一谓词填 `TypeFact/FuncFact/MethodFact::isPublic` 与 `anyPublic`，并复核 `ParamFact::portableDefault`。
- **`portableDefault` 写入**：`ModuleSummaryBuilder` 对每个默认值再次调用同一谓词填入 `ParamFact::portableDefault`（同一函数，不复制判据）。
- **CodeGen**：`defaultsOf*` 只返回这些默认值；`genExpr` 沿用既有发射；对跨模块默认值路径加内部断言（非 portable 的默认值不应到达此分支，否则内部错误而非静默坏 C++）。**本地（非导出）默认值不受限制**（既有本地默认闭包/局部名能力保留）。
- **测试影响（P0-2 全套）**：既有 `CrossModuleGenericDefaultClosureMaterialized` 保留并通过；本地泛型方法默认闭包 `GenericRecordMethodDefaultArgsFilled`（`:236`）保留；**新增**导出默认负例（引用本模块函数/常量/record 字面量/外层形参）；**新增**跨模块方法与构造器默认闭包正例（含 `CallableObj`/`__GcUClosure` 包装断言）；**新增**本地非导出函数任意默认值仍通过。

#### 4.4.2 P1-5：跨模块重复 impl 的构建期拒绝

- 代裁 C：同一 `{record, iface}` 在**多个模块**出现 `ImplFact` ⇒ 构建期报错 `duplicate impl of '<I>' for '<R>'`；**同一模块内**同 `{record, iface}` 的多个方法合法（同 owner）。
- 实现：`ImplFact::ownerPath`（§3.3）；主线程在全部层 Sema + publish 之后、CodeGen 之前调用 `ctx.findImplConflicts()`；对每个 `ImplConflict` 里的每个 `Origin` 用 `reportOrigin(...)` 报错（指向各声明处），有错即 `return 1`。
- `adapterOwner(record, iface)`：无 ImplFact ⇒ nullopt；唯一 owner 模块 ⇒ 返回该 summary；多 owner（本应已被上面拦下）⇒ nullopt；调用方（CodeGen）把 nullopt 当内部错误兜底，不生成坏码。
- 测试：两个模块对同一 record 声明 `impl Stringer`（同方法）⇒ 构建期报错；同模块多方法 impl ⇒ 正常。

---

## 5. CodeGen 迁移（消费端）

### 5.1 删除的平行表 / 辅助函数

| 删除 | 替代 |
| :-- | :-- |
| `CodeGenImport::exports`（`CodeGen.h:138-142`） | `generate` 接收 `ModuleView`（由 `CrossModuleContext` + 当前路径构造） |
| `crossDefaults_` / `crossModuleParamSemTypes_`（`2321/2325`） | `ModuleView::defaultsOf(callee)` / `ParamFact::type` |
| `collectImportedImpls` / `collectImportedImplAdapters` / `collectImportedFnIfaceParams` / `collectImportedMethodIfaceParams`（`CodeGen.cpp:416-528`） | 删除；由 `CgModuleEnv::initFromSummary()` 统一派生 emission cache |
| `importedImplMethodIface_` / `importedImplAdapters_` | `ModuleView::adapterOwner` + `ModuleView::method` |
| `importedSymbolNs` / `importedCtorNs` / `importedTypeCppName` / `importedRecordNs` / `importedEnumNs` / `importedImplAdapterCppName` / `recordCppName` / `enumCppShellName` | `CrossModuleContext::resolve/cppName/adapterOwner` |
| `importedEnumNames_` 的跨模块装填（`DeclEnum.cpp` 的 `registerImportedEnumAnnotations`） | 类型解析直接查 summary |
| `coroutineFunctions_` 的规则（固定点部分） | `CoroAnalysis` 写入 summary；CodeGen 只保留闭包局部判定 |
| `gcUClosureReturningFns_` / `aliasRetTransparentFns_` | `FuncFact::closureReturn` |
| `fnDefaultArgs_` / `methodDefaultArgs_`（跨模块缺失） | `ModuleView::defaultsOf`（本地+导入同一出口；本地仍可用 summary） |
| `fnInterfaceParams_` / `methodInterfaceParams_` 的导入合并 | `ParamFact::ifaceKey`（本地与导入同一口径） |

保留的 CodeGen 本地表（**都从 summary 一次派生**，不再 AST 重扫判据）：
`registeredTypes_`（只保留「本单元发射哪些 C++ 类型」）、`recordBodyOf_`/`recordFieldsOf_`（发射用布局）、`pendingMethods_`、`declaredFunRetTypes_`/`declaredMethodRetTypes_`（生成期 C++ 返回串）、闭包变量集、帧根/名称作用域/计数器。
这些在 `CgModuleEnv::initFromSummary()` 里统一填充；`generate()` 的 A 遍只做「发射准备」（如 `registerTypeName` 的 C++ 类型名登记），不再决定语言事实。

#### 5.1.1 旧表 → summary 派生映射（P1-7；**必须原样写入 change.md**，代裁 E）

> 这张表是 P2「零行为变化」的验收依据：过渡期旧成员**借壳保留**，但值只从 `ModuleSummary`/`ModuleView` 派生，且键格式逐字沿用旧口径。

| # | 旧成员（CodeGen） | summary 来源 | 派生/填充规则（键格式不变） |
| :-: | :-- | :-- | :-- |
| 1 | `coroutineFunctions_` | `FuncFact::sig.isCoroutine` / `MethodFact::sig.isCoroutine` | 函数键 = 裸名；方法键 = `receiverType + "." + name`；接口默认方法键 = `ifaceName + "." + method`；值来自 builder 的 `CoroAnalysis`（P2 过渡期填回 `set<string>`，P3 起改 `ModuleView` 查询） |
| 2 | `gcUClosureReturningFns_` | `FuncFact::closureReturn == GcUClosure` | 本地函数名集合 |
| 3 | `aliasRetTransparentFns_` | `FuncFact::closureReturn == AliasTransparent` | 本地函数名集合 |
| 4 | `fnDefaultArgs_` | `FuncFact::sig.params[*].defaultExpr` | `name → vector<const ASTNode*>`（与旧键同） |
| 5 | `methodDefaultArgs_` | `MethodFact::sig.params[*].defaultExpr` | 方法键 `receiverType + "." + name`；构造器键 `receiverType`（与旧键同） |
| 6 | `fnParamCppTypes_` | `CallableFact::params[*].type`（经 `CgTypeSystem::mapType`） | `name → vector<string>`；构造器亦入（旧 `fnParamCppTypes_[receiverType]`） |
| 7 | `methodParamCppTypes_` | `MethodFact::sig.params[*].type`（同 6） | `receiverType + "." + name`；构造器/泛型实例化沿用旧键归一规则 |
| 8 | `ctorTemplateParams_` | `MethodFact::receiverTypeArgs`（ctor） | `receiverType → vector<string>` |
| 9 | `fnInterfaceParams_` | `ParamFact::ifaceKey/ifaceSpelling` | `fnName → [(idx, ifaceSpelling)]`（函数 + 构造器，同旧） |
| 10 | `methodInterfaceParams_` | 同上 | `receiverType + "." + name → [(idx, ifaceSpelling)]` |
| 11 | `recordMethods_` | `MethodFact`（非构造器、receiver 本地类型的全部方法名） | `receiverType → set<methodName>`（含本地扩展方法：裁定 ③ 只允许 impl 形态） |
| 12 | `recordMethodIface_` | `MethodFact::implIfaceSpelling`（非空） | `receiverType → method → ifaceSpelling`（本地 impl 的适配器归属判据改用 `adapterOwnedHere`） |
| 13 | `interfaceImplementations_` | `ImplFact` + `implDecl->implTypeArgs`（经 `CgTypeSystem::mapType`） | `receiverType → ifaceSpelling → vector<string> argCpp`（本地收集 + 导入条目都由此派生；P3 后改为查 `ModuleView`） |
| 14 | `adapterImplDeclared_` | `ImplFact` + `ifaceMethodHasAdapterImpl`（`allIfaces_` 本地/内置 + summary 的接口方法事实） | `receiverType.methodName` 集合（仅本地 owner；P3 后与 `adapterOwnedHere` 统一） |
| 15 | `fnThrows_` | `FuncFact::sig.throws` / `MethodFact::sig.throws` | 函数裸名 / `receiverType.methodName` |
| 16 | `declaredFunNames_` | `self.funcs` 的键（`main`→`aura_main`） | `set<string>` |
| 17 | `fnParamTypeExprs_` | `ParamFact::typeAst` | `name → vector<const TypeExpr*>`（仅本地默认值物化用） |
| 18 | `importedEnumNames_` | `ModuleView::resolve` 命中的 `TypeFact::Kind::Enum` | 导入 enum 的源码限定名集合（P3 后直接用 `env` 查询） |
| 19 | `importedImplMethodIface_` / `importedImplAdapters_` | `MethodFact::implIface` + `adapterOwner` | **删除**（不再借壳）：`ModuleView::method` + `adapterOwnedHere` / `adapterCppName` |
| 20 | `crossDefaults_` / `crossModuleParamSemTypes_` | `ModuleView::defaultsOfFunc/defaultsOfMethod`；`ParamFact::type/typeAst` | **删除**：调用点改 `C.env->defaultsOf*` 与 `ParamFact::type`（`collectDefaultArgGenericMapFromSemTypes` 的入参改从 summary 取） |
| 21 | `fnCallbackParams_` / `methodCallbackParams_` | —（生成期闭包形参台账） | **生成期状态，保留**（不是跨模块表；不从 summary 派生） |
| 22 | `declaredFunRetTypes_` / `declaredMethodRetTypes_` | —（生成期 C++ 返回串） | **生成期状态，保留** |
| 23 | `allIfaces_` / `pendingMethods_` | —（本地 AST + 内置接口；生成期方法签名） | **生成期状态，保留**（P4 把 import/builtin 的接口事实改查 ctx） |

> 说明：第 19/20 行是「删除」类，其余是「过渡期借壳 + P3 后逐步直查」类。任何一行在实现时若发现旧键/旧判据与此表不一致，**停手回报**，不得自由发挥（P2 零行为变化的前提）。

### 5.2 `CgModuleEnv`（新的唯一派生点）

```cpp
// src/CodeGen/CgModuleEnv.h
class CgModuleEnv {
public:
    CgModuleEnv(CgContext& C);
    // 生成入口调用一次：从 ModuleView（self + 直接依赖）派生全部 emission cache
    void initFromSummary(const meta::ModuleView& view);

    // ---- 类型化查询（替代所有 importedXxx + 本地/导入分叉）----
    bool isCoroutineFn(const std::string& name) const;                 // 本地 / 导入（裸名）
    bool isCoroutineMethod(const std::string& recvSpelling, const std::string& method) const;
    bool isKnownTypeName(const std::string& name) const;               // A6 伪模板判据（转发 ModuleView）
    const meta::MethodFact* method(const std::string& recvSpelling, const std::string& name) const;
    std::vector<const ASTNode*> defaultsOf(const std::string& callee) const; // 函数/构造器
    std::vector<const ASTNode*> defaultsOfMethod(const std::string& recvSpelling,
                                                 const std::string& method) const;
    const meta::TypeFact* typeFact(const std::string& spelling) const;
    bool isGcUClosureReturning(const std::string& fn) const;
    bool isAliasRetTransparent(const std::string& fn) const;
    std::string cppNameOf(const meta::SymbolKey& key) const;
    std::string adapterCppName(const meta::SymbolKey& rec, const meta::SymbolKey& iface,
                               const std::string& method, bool wantImpl) const;
    bool adapterOwnedHere(const meta::SymbolKey& rec, const meta::SymbolKey& iface) const;
};
```

关键方法实现骨架（全部是只读转发；`CgModuleEnv` 不自己解析名字）：

```cpp
// src/CodeGen/CgModuleEnv.cpp（P1-1 要求的消费面落地代码）
const meta::MethodFact* CgModuleEnv::method(const std::string& recv,
                                            const std::string& name) const {
    return C.view->method(recv, name);                 // 本地/导入/别名/裸名统一（ModuleView）
}
bool CgModuleEnv::isKnownTypeName(const std::string& name) const {
    return C.view->isKnownTypeName(name);              // A6 伪模板判据
}
bool CgModuleEnv::isCoroutineFn(const std::string& name) const {
    return C.view->isCoroutineFunc(name);
}
bool CgModuleEnv::isCoroutineMethod(const std::string& recv,
                                    const std::string& name) const {
    return C.view->isCoroutineMethod(recv, name);
}
const meta::TypeFact* CgModuleEnv::typeFact(const std::string& spelling) const {
    return C.view->typeFact(spelling);
}
std::string CgModuleEnv::cppNameOf(const meta::SymbolKey& key) const {
    return C.view->cppName(key);
}
bool CgModuleEnv::isGcUClosureReturning(const std::string& fn) const {
    const meta::FuncFact* f = C.view->funcFact(fn);
    return f && f->closureReturn == meta::ClosureReturnKind::GcUClosure;
}
bool CgModuleEnv::isAliasRetTransparent(const std::string& fn) const {
    const meta::FuncFact* f = C.view->funcFact(fn);
    return f && f->closureReturn == meta::ClosureReturnKind::AliasTransparent;
}
std::vector<const ASTNode*> CgModuleEnv::defaultsOf(const std::string& callee) const {
    // 函数优先；同名构造器（类型名）次之（与调用点 isCtor 判定同源）
    if (const meta::FuncFact* f = C.view->funcFact(callee)) return paramDefaults(f->sig);
    return C.view->defaultsOfCtor(callee);
}
std::vector<const ASTNode*> CgModuleEnv::defaultsOfMethod(const std::string& recv,
                                                          const std::string& method) const {
    return C.view->defaultsOfMethod(recv, method);
}
bool CgModuleEnv::adapterOwnedHere(const meta::SymbolKey& rec,
                                   const meta::SymbolKey& iface) const {
    return C.view->adapterOwnedHere(rec, iface);       // ctx.adapterOwner 唯一模块判定
}
std::string CgModuleEnv::adapterCppName(const meta::SymbolKey& rec,
                                        const meta::SymbolKey& iface,
                                        const std::string& method, bool wantImpl) const {
    return C.view->adapterCppName(rec, iface, method, wantImpl);
}
```

> `paramDefaults(const CallableFact&)` 是 `CgModuleEnv` 内部的 5 行小工具：遍历 `params` 取 `defaultExpr`。`resolveMethod` 不再单列（已由 `ModuleView::method` 承担）；`isKnownTypeName` 由 `ModuleView` 承担。原 plan 提到的 `resolveMethod` 这个名字在实现里统一改为 `ModuleView::method`。

`CgContext` 持有 `const meta::ModuleView* view`、`const meta::ModuleSummary* self`、`CgModuleEnv* env`；CodeGen 各处的 `coroutineFunctions_.contains(...)`、`methodDefaultArgs_.find(...)`、`methodParamCppTypes_[...]`、`fnInterfaceParams_[...]`、`fnDefaultArgs_...` 全部改成 `C.env->...` 或 `C.view->...`。

### 5.3 缺口修复的最小代码形态

**A1（协程）**：调用点

```cpp
// 原来（ExprCall.cpp:607 / ExprMethodCall.cpp:525 / StmtLet.cpp:543/569 / DeclFun.cpp:67,419,673,1166）
bool isCoroCall = coroutineFunctions_.contains(calleeExpr);
// 之后
bool isCoroCall = C.env->isCoroutineFn(calleeExpr);
// 方法
bool isCoroCall = C.env->isCoroutineMethod(recvKey, e.method);
```

`isCoroutineFn` 内部：本地 `self.funcs[name].sig.isCoroutine`；否则 `view.resolve(name, Space::Value)` → 目标 summary 的 `FuncFact`；`resolve` 支持 `lib.f` 与裸名。方法同理（`ModuleView::method` 用 receiver 拼写 → `SymbolKey`，含 `Enum`/`Interface`）。

**A2（跨模块 impl 方法值）**：方法值物化的判据从「本模块 `recordMethodIface_` + `adapterImplDeclared_`」改为唯一查询：

```cpp
// ExprClosureArgs.cpp 的方法值物化点（原 :520-540）
const meta::MethodFact* mf = C.env->method(spec.recvCppType, spec.member);
std::string implTarget;
if (mf && C.env->adapterOwnedHere(recvKey, *mf->implIface))
    implTarget = C.env->adapterCppName(recvKey, *mf->implIface, spec.member, /*wantImpl=*/true);
// adapterOwnedHere == false 且 mf->implIface 有值：适配器在依赖模块 ⇒ 用目标 ns 的 Adapter 全名
```

`adapterOwnedHere` = `ctx.adapterOwner(rec, iface) == &selfSummary`；`adapterOwner` 的唯一性见 §3.4 与 §4.4.2（重复 impl 在构建期报错；多 owner 时返回 nullopt，调用方报内部错误，不生成坏码）。

**A3（方法/构造默认参数）**：`ExprMethodCall.cpp:996` 与 `ExprCall.cpp:860-864` 的本地表查询改成：

```cpp
const auto defaults = C.env->defaultsOfMethod(recvKey, e.method);   // 本地/导入同一出口
for (size_t k = e.args.size(); k < defaults.size(); ++k)
    if (defaults[k]) mArgExprs.push_back(genExpr(*defaults[k], isCoroutine, c));
```

默认值 AST 指针来自 summary（方法/构造器的 `ParamFact::defaultExpr`，由 builder 从 `MethodDecl` 取；导入侧由 projection 克隆后进入 Sema 符号表——CodeGen 直接读 summary 的指针，依赖模块 AST 常驻）。
`ExprCall` 的构造器补参同样走 `defaultsOf(calleeName)`（`isCtor` 键 = 类型名）。**同时删除 `ExprMethodCall.cpp:996` 的「跨模块不支持」注释**。
**P0-2 前提（必读）**：`defaults` 只可能来自导出符号且已通过 §4.4.1 的可移植性检查（字面量/可折叠表达式/自包含闭包）；非可移植默认值在 Sema 已被拒，不会到达这里。跨模块补参仍是 `genExpr`（表达式发射不变），但按构造不再解析依赖模块的名字作用域；本地（非导出）默认值仍走既有路径（同模块、作用域正确）。若实现中发现某个导出默认值绕过了检查到达跨模块分支，按内部错误报出（不静默生成坏 C++）。

**A4（接口形参表）**：

```cpp
// ExprCall/ExprMethodCall 的装箱判定（原 fnInterfaceParams_/methodInterfaceParams_ 查询）
const meta::MethodFact* mf = C.env->method(recvKey, method);
for (size_t i = 0; i < mf->sig.params.size(); ++i)
    if (mf->sig.params[i].ifaceKey) boxToView(argIdx, mf->sig.params[i].ifaceSpelling);
```

`ParamFact::ifaceKey` 由 builder 从 `SymParam::type` 的 `InterfaceSemType` 解析（对导入接口的 `name` 已带 alias 限定，`resolveTypeName` 归一到目标接口键）；本地/内置接口同样有键（内置接口在 P4 的 builtin 条目中；P3 可先按 `ifaceSpelling` 保留旧行为，P4 切换）。

**A5（适配器归属）**：`CodeGen.cpp` 生成适配器处只判 `C.env->adapterOwnedHere(recKey, ifaceKey)`；`ifaceAdapterCppName` 的命名空间同理走 `adapterOwner` 的模块 `nsName`，不再用 `registeredTypes_`/`recordMethodIface_` 两套判据。

**A6（伪模板）**：`DeclTParams.cpp` 的 `collectTParams` 判定「已知类型名」从 `registeredTypes_/interfaceNames_` 改为：

```cpp
bool knownType = C.env->isKnownTypeName(name); // self summary types + visible imported types + builtin
if (!knownType) out.insert(name);              // 只有真正未绑定的名字才是模板形参
```

**B6（F 家族）**：`DeclFun.cpp:446-450` 的分类逻辑移到 `TypeFacts::classifyClosureReturn`，builder 写入 `FuncFact::closureReturn`；CodeGen 在 `StmtLet.cpp:516` 等只用 `C.env->isGcUClosureReturning(fn)` / `C.env->isAliasRetTransparent(fn)`（对导入函数同样命中）。

**B7（别名种类）**：`TypeMap.cpp` 的 `importedTypeCppName` 价值/指针判定从 `dynamic_cast<Enum/Interface>` 改为 `TypeFact::kind` + `aliasIsFunc`；`isFuncAliasRet` 从 `TypeFact::aliasIsFunc` 读（`DeclTParams.cpp`）。

**B8（方法容器形参）**：删除 `methodParamCppTypes_` 的跨模块缺口；`ExprMethodCall.cpp:682` 等改为：

```cpp
const auto& params = C.env->method(recvKey, method)->sig.params;
std::string pty = C.typeSys->mapTypeForParam(*params[i].type, ...);  // TypeMapper 即时算（可缓存于 MethodFact 派生表）
```

### 5.4 `CodeGenerator::generate` 的输入

```cpp
// src/CodeGen/CodeGen.h（P5 后的公开 API 雏形）
struct GenerateOptions {
    std::string moduleName = "main";
    std::vector<CodeGenImport> imports;   // CodeGenImport 不再含 exports
    std::string nsName;
    CodeGenConfig config;
    std::string sourcePath;
    Aura::MetadataSink metaCollector = NullMetadata;
    const meta::CrossModuleContext* xmod = nullptr;  // 新：元数据上下文
};
// P3/P4 过渡期保留旧签名重载（内部转 Options；旧签名不再有 crossDefaults 参数——
// 由 P3 同步改完 test 驱动后删除）；P5 后只留 Options 版。
[[nodiscard]] CompileUnit generate(const Program& program, const GenerateOptions& opts);
```

`CodeGenImport`（保留字段）：`path / alias / modName / isBuiltin / nsName / artifactKey`；删 `exports`。
`CodeGenerator::CrossModuleDefaults` / `CrossModuleParamSemTypes` 删除；测试里的构造代码删除（改传 `xmod`）。

**P2-4（标定有效）**：`MetadataSink`（含 `NullMetadata` 常量与 `MetadataSink::collect`，现 `CodeGen.h:179-203`）连同定义**逐字**搬到 `CgTypes.h`；保持强类型语义——`GenerateOptions::metaCollector` 仍是 `MetadataSink` 类型，**不得**改成 `nullptr` 或裸指针，也不得给 `generate` 新增带默认值的门控参数。`CodeGenFrame.NoCollector*` 既有用例继续兜底。

---

## 6. `CodeGenerator` 拆分

### 6.1 目标文件布局

```
src/CodeGen/
  CodeGen.h                  // 门面：公开 API 约 150 行 + std::unique_ptr<Impl>
  CgTypes.h                  // CompileUnit / CodeGenConfig / CodeGenImport / CoroDecision /
                             //   PendingMethod / TypeMapEntry / MetadataSink / GenerateOptions
  CgWalkers.h                // IdRefCollector / DeclaredCollector（原嵌套类，提升为自由类）
  CgGuards.h                 // IterVarGuard / CgNameScopeGuard / DeclWhereScope / FrameIdGuard
  CgState.h                  // 六组状态 struct（数据字段全部搬来这里）
  CgContext.h / .cpp         // CgContext（diag + state + view + 子系统指针）
  CgImpl.h                   // CodeGenerator::Impl 定义（CgContext + 各子系统实例 + 管线）
  CgModuleEnv.h / .cpp       // 元数据派生（§5.2）
  CgTypeSystem.h / .cpp      // 类型映射/登记/装箱（TypeMap.cpp + UnionBoxing.cpp + DeclTParams.cpp）
  CgNameScopes.h             // 名称作用域（CgNameScope.cpp）
  CgDeclEmitter.h            // DeclGen/DeclFun/DeclEnum
  CgStmtEmitter.h            // StmtGen/StmtLet/StmtControl/StmtMatch/StmtSpawn/StmtSync/StmtTry
  CgExprEmitter.h            // ExprGen/ExprCall/ExprMethodCall/ExprAccess/ExprBinary/ExprClosure*
  CgPipeline.cpp             // generate() 的编排（原 CodeGen.cpp 入口部分）
```

现有 .cpp 文件**文件名保留**、只把 `CodeGenerator::foo` 改成 `<子系统>::foo`（例如 `ExprCall.cpp` 的 `CodeGenerator::genCallExpr` → `CgExprEmitter::genCallExpr`，文件内 `#include "CgExprEmitter.h"`）。这样 diff 可逐文件审。`CodeGen.cpp` 的入口/辅助部分拆入 `CgPipeline.cpp` + `CgImpl.cpp` + `CgContext.cpp`，原文件最终删除或只留门面实现。

> **P1-2 裁定（已采纳）**：**不设 `CgMetaEmitter`**。`MetaCollect.h/.cpp`（`MetaCollector`/`MetaMerger`）与 `MetaEmit.h/.cpp`（自由函数 `emitMetaHeader`/`emitMetaImpl`）不属于 `CodeGenerator`，保持原样；原 `CgContext` 草案里的 `CgMetaEmitter* meta` 删除。CodeGen 内唯一与元数据收集相关的状态是 `metaCollector_`（`CgModuleState`）与 `anyPackingSites_/anyPackingOwned_`（`CgModuleState`）。

### 6.2 `CodeGen.h` 门面（完整雏形）

```cpp
#pragma once
#include "CgTypes.h"
#include <memory>
#include <string>
#include <vector>

namespace Aura {

class DiagnosticEngine;
struct BlockStmt;
struct Program;

class CodeGenerator {
public:
    explicit CodeGenerator(DiagnosticEngine& diag);
    ~CodeGenerator();
    CodeGenerator(CodeGenerator&&) noexcept;
    CodeGenerator& operator=(CodeGenerator&&) noexcept;
    CodeGenerator(const CodeGenerator&) = delete;
    CodeGenerator& operator=(const CodeGenerator&) = delete;

    // 主入口。P5 起唯一签名；P3–P4 期间的过渡重载见下方说明
    [[nodiscard]] CompileUnit generate(const Program& program, const GenerateOptions& opts);

    // 仅保留公开测试/诊断需要的 API
    [[nodiscard]] bool closureBodyIsCoro(const BlockStmt& body) const;  // 闭包局部判定（生成期）
    const std::vector<std::string>& errors() const;
    static std::string escapeStringLiteral(const std::string& s);
    static std::string safeName(const std::string& s);
    void setThrowSiteModuleIdx(uint32_t idx);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Aura
```

- `decideCoro(FunDecl/MethodDecl/BlockStmt)`、`ifaceNameForMethod` 从公开 API 删除（事实改由 `CoroAnalysis` 产生）。**P1-3 的准确口径**：`decideCoro` 类外无调用，但**类内有 4 处**——`CodeGen.cpp:806/814/836`、`DeclGen.cpp:341`，必须随 P2 的 `CoroAnalysis` 迁移一并删除（不是“直接删声明”）；`ifaceNameForMethod` 全仓无调用（`CodeGen.h:271` 声明 + `CoroDecide.cpp:292` 定义），可一并删除。`closureBodyIsCoro` 仍在门面（闭包局部判定，生成期调用）。
- 过渡期（P3–P4）保留一个**旧式重载**，仅作测试迁移缓冲，P5 删除：

  ```cpp
  // 过渡重载（P5 删除）：不再含 crossDefaults / crossParamSemTypes（它们已在 P3 删除，
  // 测试里所有 `CodeGenerator::CrossModuleDefaults` 构造一并改掉）。
  [[nodiscard]] CompileUnit generate(const Program& program,
                                     const std::string& moduleName,
                                     const std::vector<CodeGenImport>& imports,
                                     const std::string& nsName,
                                     const CodeGenConfig& config,
                                     const std::string& sourcePath,
                                     MetadataSink metaCollector,
                                     const meta::CrossModuleContext* xmod);
  ```

  P5 收尾时删掉过渡重载与所有旧调用点，`CodeGen.h` 只剩 `GenerateOptions` 版。

### 6.3 `CgState.h`（数据分组）

```cpp
// 全部状态（字段从 CodeGenerator 原样搬入；命名不变，只换宿主）
struct CgOutputState {                 // 输出层
    int indentLevel_ = 0;
    std::ostream* headerStream_ = nullptr;
    std::ostream* implStream_   = nullptr;
    std::string closureHeaderStream_;
    std::vector<std::string> closureHeaderStack_;
    std::string hoistPrefixPending_;
    // 每次 generate() 的 CompileUnit 产物在 CgPipeline 的局部变量里，不跨调用持久
};

struct CgModuleState {                 // 模块身份 / 配置 / 元数据 / 模块级派生事实
    std::string sourceFile_, nsName_;
    CodeGenConfig::MetaMode metaMode_ = CodeGenConfig::MetaMode::Inline;
    bool reflectUsed_ = false, ioSync_ = false, frameRoots_ = true;
    MetadataSink metaCollector_ = NullMetadata;
    std::vector<CodeGenImport> imports_;
    std::set<std::string> importNsNames_;
    const meta::ModuleView* view = nullptr;
    const meta::ModuleSummary* self = nullptr;
    CgModuleEnv* env = nullptr;
    std::set<std::string> declaredFunNames_;
    std::map<std::string, bool> fnThrows_;
    // 注：declaredReturnOnlyGenerics_ 归 CgFuncState（函数体生成期状态），不在此重复
    std::vector<const SemType*> anyPackingSites_;
    std::vector<std::unique_ptr<SemType>> anyPackingOwned_;
    // 其余跨模块旧表（crossDefaults_ 等）已删，见 §5.1
};

struct CgTypeState {                   // 类型/接口/实现/适配器关系与登记
    std::unordered_map<std::string, bool> registeredTypes_;
    std::unordered_map<std::string, const RecordType*> recordBodyOf_;
    std::unordered_map<std::string, std::vector<FieldRec>> recordFieldsOf_;
    std::map<std::string, const EnumSemType*> enumTypes_;
    std::set<std::string> declaredEnumNames_;
    std::set<std::string> importedEnumNames_;
    std::set<std::string> interfaceNames_;
    std::vector<const InterfaceDecl*> allIfaces_;
    std::map<std::string, std::map<std::string, std::vector<std::string>>> interfaceImplementations_;
    std::set<std::string> ifaceAdapterCache_;
    std::map<std::string, std::set<std::string>> recordMethods_;
    std::map<std::string, std::map<std::string, std::string>> recordMethodIface_;
    std::set<std::string> adapterImplDeclared_;
    std::set<std::string> adapterRefIfaceEmitted_;
    std::set<std::string> adapterRefNeededIfaces_;
    std::map<std::string, std::string> ifaceTypeMap_;
    std::vector<PendingMethod> pendingMethods_;
    std::unordered_map<std::string, std::vector<std::string>> typeAliasTemplateParams_;
    std::unordered_map<std::string, std::set<std::string>> structFieldNames_;
    std::set<std::string> valueTypeVarNames_;
    std::set<std::string> forElemValueVars_;
};

struct CgSymbolState {                 // 符号/可调用值/默认参数/接口形参（生成期派生集）
    std::set<std::string> callableObjVars_, uClosureVars_, gcULetVarNames_, gcULetDecltypeVars_;
    std::set<std::string> coroClosureNames_, closureTaskVars_;
    std::map<std::string, std::string> currentClosureSlotTypes_;
    std::string currentClosureThisHandle_;
    std::map<std::string, std::string> currentClosureCaptures_;
    std::map<std::string, std::string> declaredFunRetTypes_, declaredMethodRetTypes_;
    std::set<std::string> gcUClosureReturningFns_, aliasRetTransparentFns_;
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> fnInterfaceParams_, methodInterfaceParams_;
    std::map<std::string, std::vector<std::pair<size_t, std::string>>> fnCallbackParams_, methodCallbackParams_;
    std::map<std::string, std::vector<std::string>> fnParamCppTypes_, methodParamCppTypes_, ctorTemplateParams_;
    std::map<std::string, std::vector<const ASTNode*>> fnDefaultArgs_, methodDefaultArgs_;
    std::map<std::string, std::vector<const TypeExpr*>> fnParamTypeExprs_;
    std::map<std::string, std::string> defaultArgMaterializedTypes_;
    std::set<std::string> stringVarNames_, anyValueVarNames_, viewRootVarNames_, channelVarNames_;
    std::unordered_map<std::string, std::string> viewRootTypes_, gcRootTypes_;
};

struct CgFuncState {                   // 当前函数体 / 帧根 / 名称作用域 / 计数器
    FunctionGenContext fnCtx;          // 原嵌套 struct，移到 CgTypes.h
    std::vector<FutureBlockFrame> futureBlockStack_;
    std::string u5ErrSuffix_, savedU5Suffix_;
    int u5ErrCounter_ = 0;
    std::string currentLetName_;
    bool ioInScope_ = false;
    std::set<std::string> declaredReturnOnlyGenerics_;   // 唯一归属（CgModuleState 不重复持有）
    bool inReturnValueCtx_ = false;
    int closureBodyDepth_ = 0;
    // 名称作用域：cgNameScopes_ / cgNameSeq_ 归 CgNameState（下），不在此重复
    // 帧根：nextBlockId_/currentFrameId_/frameEmitted_/nextFrameSeq_/frameIdStack_/frameEmittedStack_
    // 计数器：closureCounter_/gcUClosureCounter_/erasedCounter_/listCounter_/recordAllocCounter_/
    //         argHandleCounter_/calleeGuardCounter_/unionBoxingCounter_/anyAssignCounter_/
    //         unionDispatchCounter_/awaitHoistCounter_/enumStrHoistCounter_/hoistCounter_/u5ErrCounter_
    bool forceCoroAwaitOnErrorProp_ = false;
    std::vector<std::string> expectedTemplateArgs_;
    std::string optionalTargetElem_;
    bool reportedErrorType_ = false;
    const WhereClause* currentDeclWhere_ = nullptr;
    std::unordered_map<std::string, uint32_t> frameSeqOf_;
    uint32_t anonFrameSeq_ = 0, throwSiteLocalSeq_ = 0;
    uint32_t throwSiteModuleIdx_ = 0;   // 模块级但只有这里用
};

struct CgNameState {
    std::vector<std::unordered_map<std::string, std::string>> cgNameScopes_;
    std::unordered_map<std::string, int> cgNameSeq_;
};
```

> **实现期校验**：以上为设计分组；落地时用 `grep` 对 `CodeGen.h` 的每个数据成员做一次清单核对（`:1472-2342` 全部成员必须有归属、无遗漏），并把核对结果写进阶段回报。`CodeGen.h` 原文件里每个成员上方的长注释随字段一起搬（不重写语义）。

### 6.4 `CgContext` 与子系统类

```cpp
// src/CodeGen/CgContext.h
namespace Aura {
class CgTypeSystem; class CgExprEmitter; class CgStmtEmitter; class CgDeclEmitter;
class CgNameScopes; class CgModuleEnv;
namespace meta { class ModuleView; }

struct CgContext {
    explicit CgContext(DiagnosticEngine& d) : diag(d) {}
    DiagnosticEngine& diag;            // 原 diag_，全部子系统通过 C.diag 访问
    CgOutputState out;
    CgModuleState mod;
    CgTypeState types;
    CgSymbolState syms;
    CgFuncState fn;
    CgNameState names;

    // 子系统指针：由 CodeGenerator::Impl 构造后一次性接线；其余子系统经此互调
    CgModuleEnv*    env   = nullptr;
    CgTypeSystem*   typeSys = nullptr;
    CgNameScopes*   nameScopes = nullptr;
    CgDeclEmitter*  decls = nullptr;
    CgStmtEmitter*  stmts = nullptr;
    CgExprEmitter*  exprs = nullptr;
    // 不设 CgMetaEmitter：MetaCollect/MetaEmit 保持自由函数（P1-2）

    // 常用短接（避免到处写 C.out.xxx）
    std::ostream& hdr() { return *out.headerStream_; }
    std::ostream& impl() { return *out.implStream_; }
    void error(const ASTNode& n, const std::string& msg) { diag.error(n, msg); }
};
}
```

```cpp
// 子系统声明样例（每个类同构：只持有 CgContext& + 本域函数声明）
// src/CodeGen/CgExprEmitter.h
#pragma once
#include "CgContext.h"
namespace Aura {
class CgExprEmitter {
public:
    explicit CgExprEmitter(CgContext& c) : C(c) {}
    // 原 ExprGen.cpp / ExprCall.cpp / ExprMethodCall.cpp / ExprAccess.cpp /
    // ExprBinary.cpp / ExprClosure*.cpp 的 CodeGenerator:: 成员（共约 75 个）原样迁入
    std::string genExpr(const ASTNode& node, bool isCoroutine, const std::string& ctxName);
    // ... 其余声明照原 CodeGen.h 的声明逐条搬入（签名不改）
private:
    CgContext& C;
};
}
```

```cpp
// src/CodeGen/CgImpl.h
namespace Aura {
struct CodeGenerator::Impl {
    explicit Impl(DiagnosticEngine& d) : C(d) {}
    CgContext C;
    CgModuleEnv env;
    CgTypeSystem typeSys;
    CgNameScopes nameScopes;
    CgDeclEmitter decls;
    CgStmtEmitter stmts;
    CgExprEmitter exprs;
    // 不设 CgMetaEmitter（P1-2）
    // 构造完后在 Impl 构造函数体里把 C.* 指针接到各成员（C 先构造，成员再构造？）
    // 设计：各子系统构造参数均为 CgContext&，需 C 先于它们构造 ⇒ 成员顺序 C 在前，
    //       指针接线放 Impl 构造函数体，避免构造期互调。
    [[nodiscard]] CompileUnit generate(const Program& program, const GenerateOptions& opts);
};
}
```

**构造顺序坑**：C++ 成员按声明顺序构造；`C` 必须先构造且子系统构造只存引用（不调用 `C.*`），接线放 `Impl` 构造体。测试中 `CodeGenerator` 移动构造需在 `CgImpl.h` 完整类型可见的 TU 里定义（`~CodeGenerator` 与 move 都在 `CgImpl.cpp`）。这条写进实现简报红线。

### 6.5 迁移顺序（每步独立可构建、可验收）

| 步 | 动作 | 验收 |
| :-- | :-- | :-- |
| S1 | 搬纯类型/收集器：`CgTypes.h`、`CgWalkers.h`、`CgGuards.h`；`CodeGenerator` 字段/方法声明位置不变（只改嵌套类型位置） | build + `aura_tests` 同数 + md5 零漂 |
| S2 | 建 `CgContext` + 六个 State 结构（`CgOutputState`/`CgModuleState`/`CgTypeState`/`CgSymbolState`/`CgFuncState`/`CgNameState`），字段迁入；所有成员方法里 `field_` → `C.field_`（机械改名 + 编译纠错） | 同上 |
| S3 | 建 `Impl` + 门面：方法声明搬进各子系统头，实现逐文件改 `CodeGenerator::` → `<Subsystem>::`；跨子系统调用改 `C.<subsys>->`；先搬 `CgNameScopes`/`CgTypeSystem`（低耦合），再 `CgExprEmitter`、`CgStmtEmitter`、`CgDeclEmitter`、`CgPipeline` | 每搬一个类跑一次 build + `aura_tests`（不必每次全量 used，阶段末全量） |
| S4 | 清理：`CodeGen.cpp` 入口部分 → `CgPipeline.cpp`/`CgImpl.cpp`；删除空壳；旧签名重载删除 | 全量 md5 + 单测 |

**注意点（实现时必查）**：
- RAII 类（`IterVarGuard`/`CgNameScopeGuard`/`DeclWhereScope`/`FrameIdGuard`）原持 `CodeGenerator&`，全部改持 `CgContext&`；作用点只把 `g_` 换 `C`。
- 静态公开函数 `safeName`/`escapeStringLiteral` 转 `AuraNames`，`CodeGenerator::` 保留转发（`MetaEmit.cpp` 等调用点不改语义）。
- `MetaEmit.h/.cpp` 是自由函数 + `MetaMerger`，不属于 `CodeGenerator`，保持原样；只需改 `CodeGenerator::safeName` 的转发来源。
- `decideCoro`/`ifaceNameForMethod` 的删除与 `CoroAnalysis` 上移同批做，防止出现两份协程判定。
- 测试驱动中 `CodeGenerator::CrossModuleDefaults` 等旧类型删除时同步改（`test/codegen/*`、`test/framework/test_helpers.h`）。

---

## 7. 编译期统一与确定性（P4）

> 这一阶段把「可见性三/四套、typeId 两套、# 限定名不支持、遍历无序」收口到同一 Metadata 核心。`DeclIndex`/`MetaRegistry`/`TypeIndex` 的**内容结构**可保留自己的存储，但**可见性判定、名字解析、编号**必须走共享实现。

### 7.1 声明级索引 `DeclSymbols`

```cpp
// src/Metadata/DeclSymbols.h
namespace Aura::meta {
enum class DeclKind { Type, Enum, Interface, CtType, Fun, CtFun, Method, CtMethod, CtConst };

struct DeclSymbol {
    SymbolKey key;
    DeclKind kind;
    bool isPublic = false;
    const Decl* decl = nullptr;   // AST 指针（消费者按需 dynamic_cast）
    Origin origin;
};

// 拓扑序确定后（builtin 在前）组装；由 main/CompilationDriver 调用
std::vector<DeclSymbol> collectDeclSymbols(const ModuleId& id, const Program& program);
}
```

`ModuleEntry` 增 `std::vector<DeclSymbol> decls;` 与必要索引。`moduleEntry.decls` 与 `ModuleSummary.ctFacts` 关系：前者声明级（CT、无 Sema），后者解析级（Sema 成功后，含 SemType 事实）；`CtFact` 可由 `DeclSymbol` 对应而来。两者在 `CrossModuleContext` 内用同一个 `SymbolKey`。

### 7.2 统一可见性

```cpp
// CrossModuleContext：唯一实现（已于 §3.4 声明）
bool visible(fromPath, key, comptime);
std::vector<const DeclSymbol*> visibleDecls(fromPath, std::initializer_list<DeclKind>,
                                            bool comptime);
```

- `ExpandConst`：`moduleVisible` 构建改用 `visible(from, key, /*comptime=*/true)`；同名歧义由 `resolveAll` 报（保留现有「歧义 nullptr」语义）。删除 `ExpandConst.cpp:1044-1058` 的直接 import 合并循环（改调统一实现）。
- `DeclIndex`：`fun/method/methodsOf` 查询改为只遍历 `visibleDecls(..., {CtFun, Fun?}, true)`（按 kind 过滤）；删除 `DeclIndex.cpp:119-176` 的「只看 isPublic、不看 import」循环。
- `MetaRegistry`：同款，删除 `MetaRegistry.cpp:30-52`；同模块同名重复的规则与 DeclIndex 统一（一个报错）。
- `TypeIndex`：同款，删除 `TypeIndex.cpp:18-40`；`#type` 优先规则保留。
- `#const` 与 `#fun/#type` 统一为「本模块 ∪ 直接 import 的 pub」；传递依赖可见性测试需更新（见 §10、§11 决策 2）。
- 预留：`resolveAll(from, name, space, comptime)` 返回所有候选（按 orderedModules 序），供 CT 的 ambiguous 诊断与 `#mod.name` 精确解析。

### 7.3 统一 typeId（B14）

```cpp
// 构建期（拓扑序确定后）在 CrossModuleContext 内按
//   (orderedModules 下标, 模块内声明序)
// 为每个类型分配一次 typeId（uint32_t，全局唯一，不再依赖哈希桶序）。
uint32_t CrossModuleContext::typeId(const SymbolKey& key) const;
```

- `TypeIndex` 的 `TypeEntry::id` 改为 `ctx.typeId(key)`（`TypeIndex.cpp:14` 的 `nextId_++` 删除）。
- `MetaMerger::finalize()` 的 `rec.index` 改为查同一 `typeId`（调用方把 ctx 传给 merger，或用 `SymbolKey{modulePath, name}` 映射）；`AnnotEntry.index`（indexKind=1）同步。
- **运行期表下标契约**：`kTypeTable` 的行不再按 `index` 下标寻址（现状本就只用 `typeByName`/`typeInfoOf` 查表；`TypeInfo.index` 是身份标量）。实现前先全仓核对 `kTypeTable[` / `types_[` / `symbolAt` 等使用点，若发现按 id 下标索引表的地方，一并改为按 `index` 字段查找（用 `typeByName` 等价函数），并把核对清单写进实现记录。
- 构建期分配要求 `#type` 等 CT 类型也在册：`typeId` 覆盖 `DeclSymbol` 中所有 Type/Enum/Interface/CtType（普通 runtime 类型与 #type 各自有序），这样 CT 的 `#reflect.Type.id` 与运行期 `TypeInfo.index` 可用同一个 key→id 映射。

### 7.4 `#mod.T{}` / `#mod.f()`（A11；P1-6 已复核并改设计）

**前提复核（P1-6）**：Aura **不要求 import 位于文件顶部**——`DeclParser.cpp:128` 的 Import 分支无位置检查，且 `parseQuoteBody` 内也允许 import（`DeclParser.cpp:535`）；唯一的位置约束是 `module` 声明必须在 import 之前（`DeclParser.cpp:700-703`）。因此「Parser 用已收集的 Import 集合做前瞻」在遇到“先使用后 import”时不成立；也不需要在 Parser 做两遍解析。**改为**：Parser 只按**语法形状**识别（不依赖 import），把限定名保留在 AST；**CT 求值时**用完整的导入表（`CrossModuleContext` / `ModuleView`）消歧。这样无论 import 出现在前还是在后都正确。

#### 7.4.1 AST 与 Parser（只认形状）

- `MetaConstructExpr`：增 `std::vector<std::string> qualifier;`（`#mod.T{}` 的 `mod`；`typeName` 仍为末段 `T`）。`MetaValueRefExpr` **不改**（调用/类型实参形态的限定在 CT 求值期解析，见 7.4.2）。
- **新增前瞻（仅 `{` 构造形态）**：`#` 后 `Identifier (Dot Identifier)+`，其后是 `{`（或 `<...>{`，复用 `lookaheadTypeArgsBeforeRecord`，偏移按限定段数算）⇒ 读完整段；前段入 `qualifier`，末段入 `typeName`，产出 `MetaConstructExpr`（`#mod.T{}` / `#mod.T<int>{}`）。
- **不新增前瞻的两种形态（沿用现 AST，CT 解释）**：
  - `#mod.f(...)` 已是 `MetaCallExpr(callee=MetaMemberExpr(base=MetaValueRef("mod"), member="f"))`（`parseMetaSuffix`，`ExprParser.cpp:560-579`）；
  - `#mod.T` 作 `#reflect.type` 实参已是 `MetaMemberExpr`（现 `Evaluator.cpp:1123` 只收 `MetaValueRefExpr`，见 7.4.2 放宽）。注意裸 `#mod.T`/`#mod.CONST` 在**表达式位**仍是 `#const` 成员访问，不做模块限定（7.4.2 规则 4）。
- 现有 `#CFG.priority`、`#reflect.type` 的 AST **不变**（仍 `MetaMemberExpr`）。

#### 7.4.2 CT 求值：按形状分派（2026-12-16 主人复核修正：**没有"同名歧义"**）

**复核结论（实测，探针在 `scripts/_tmp/r2case*`、`r3case*`、`r4case*`）**：`#const` 与用户模块别名**不会**在语法上产生歧义——不同形状走不同语义：

- `#CFG.priority`（**裸成员访问**）：`ExpandConst` 把 `#CFG` 按 `#const` 展开（`ExpandConst.cpp:164-171` 的 `onMetaValueRef`），再对字段求值；今天实测编译通过（r2case2）。这条形状**不解释为模块限定名**。
- `#CFG.bump()` / `#CFG.priority(...)`（**调用形状**）：`ExpandConst` 对 `MetaCallExpr` 的 callee **不下钻**（`ExpandConst.cpp:187-188`：callee 是 `#f` / `#X.m` 调用目标，不是 `#const` 值引用）；今天对 `#const` 记录的方法调用直接报 `expression is not supported in Phase 3 compile-time evaluation`（探针 r3case/a、b）⇒ 调用形状**从来没有**可用的 `#const` 语义，改成模块限定不会改变任何能编译的旧代码。
- `#mod.T` 作 `#reflect.type` 实参：今天 `Evaluator.cpp:1123-1124` 只接受 `MetaValueRefExpr`，带点的 `MetaMemberExpr` 从来报错。
- 唯一旧语义能走通的 `#X.m(...)` 是内建 `reflect`（`Evaluator.cpp:85-88` 的 `builtinBindings_`）。

**形状分派规则（实现照此；不写"同名即歧义"诊断）**：

1. **`#base.member(...)`（调用形状，callee = `MetaMemberExpr(base=MetaValueRef(base))`）**：
   - `base == reflect`（内建编译期绑定）⇒ **旧语义**（`#reflect.collect/type/...` 不变）。
   - `base` 是当前模块**直接 import 的用户模块**别名（或非别名 import 的 `moduleName`）⇒ 解析到目标模块的 `#fun member`（`DeclIndex::findByKey` + `visible(..., comptime=true)`）；不存在 ⇒ `module 'x' has no exported compile-time function 'member'`。
   - 否则 ⇒ 旧行为（报错文本同今天）。
   - `base` 同时是 `#const`/局部 CT 绑定时：**别名优先**（该形状里旧 `#const` 本来就不生效——见上方探针）。
2. **`#base.member{...}`（构造形状，含 `#base.member<T>{...}`）**：`base` 必须是直接 import 的用户模块别名/moduleName；目标有 `#type`/类型 ⇒ 构造；否则明确报错。该形状此前是语法错误，无旧语义。
3. **类型位置 `#reflect.type(#base.member)`**：`base` 是用户模块别名 ⇒ 目标模块的类型（`TypeIndex`/`MetaRegistry::findByKey`）；否则按旧规则（裸 `MetaValueRefExpr` 类型名）；`#base.member` 无该类型 ⇒ 明确报错。
4. **裸 `#base.member`（后面不是 `(`/`{`/`<`）与裸 `#base`**：一律旧语义（`#const` 展开/字段访问/报错不变）；**不**解释为模块限定名。⇒ **`#mod.CONST` 不在本 feature 范围**（不新增限定 `#const`；需要时另立 issue）。
5. 其它形状按既有路径处理。Parser 只为构造形状需要 `MetaConstructExpr::qualifier`（§7.4.1 的 `{`/`<...>{` 前瞻）。
6. 诊断拼写用 `SymbolSpeller::diagnostic(moduleName, name)`（如 `lib.T`），必要时 `reportOrigin`。

**唯一保留名边界**：用户若 `import "x.aura" as reflect`，内建 `#reflect` 绑定**优先**（`#reflect.type(...)` 等永不被用户别名劫持）；该用户模块的限定 CT 访问不能用 `#reflect.x`（改别名或用非别名 import 的裸名）。此条按「**内建优先**」写死；如主人另有偏好请明示。

`DeclIndex`/`TypeIndex`/`MetaRegistry` 都新增 `findByKey(const SymbolKey&)`（按 `modulePath + 本地名` 精确查找）；旧的 `find(name, currentModule)` 保留为兼容包装（内部走统一 `resolve` + `visible`，CT 侧检查 import 是否直接）。

**测试**（见 §10.2）：`#mod.T{}`、`#mod.f(...)`、`#mod.T` 作 `#reflect.type` 实参、import 在后（先使用后 import）、**`#const CFG` + `import ... as CFG` 时 `#CFG.priority` 仍取字段**（r2case2 回归）、`#reflect.type(#Comparable)` 旧语义不回归、`as reflect` 别名不劫持内建。

### 7.5 确定性遍历与 `by #f` 后置（C1/C2）

- `main.cpp` / `CompilationDriver` 的所有 `for (auto& [path, mod] : mgr.modulesInternal())`（`:470/474/478/488/500/510`）改为 `orderedModules`（层序 × 路径字典序）。CT 阶段若拓扑序未定：在每轮 `#const` 展开后按当前 `modules_` 的路径排序 + 重新分层（`CompilationDriver` 内实现），绝不直接遍历 unordered_map。
- `EvalPass::evaluateMountPredicates()`（`EvalPass.cpp:239-248`）从 `runMetadata` 末尾移出：`runMetadata` 只做 A+B；main 在「第一遍全模块 A+B 完成后」再按 `orderedModules` 调 `EvalPass::evaluatePredicatesForModule(modulePath)`（新公开方法，内部复用现有 `evaluateMountPredicates`，`modulePath_` 过滤保留）。这样谓词读取的全局挂载表在全部模块入表后才求值（C2）。
- `MetaCollector`/`MetaMerger` 的 `orderedModules` 序不动（已是确定序）；`DeclIndex/TypeIndex/MetaRegistry` 的 `addModule` 调用点改按 `orderedModules`，并让内部查询按确定的 `(module order, decl order)` 遍历。

### 7.6 builtin 纳入统一表（B15）

- `ModuleEntry` / `ModuleSummary` 增加内置伪模块条目：`builtin:interfaces`、`builtin:builtin`、`builtin:io`（按固定顺序排在最前；`isBuiltin=true`）。
- 从 `BuiltinRegistry::get().auraiInterfaces()` 及其 aurai 声明构造 `DeclSymbol`/`ModuleSummary`（全局可见；`visible` 对 builtin 特判：`io/path` 成员仍需 import；`interfaces`/`builtin` 的全局项恒可见）。
- `TypeIndex`/`MetaRegistry`/`DeclIndex` 的 builtin 特判删除，统一从 `CrossModuleContext` 的 builtin 条目查询；`#reflect.type(#Comparable)` 由此可用（B15）。
- 这是「P4 的最后一个子步」；P2/P3 先用 `BuiltinRegistry` 的旧路径，确保主迁移不被 builtin 拖住。

---

## 8. 缺口 → 方案对照表（31 项全覆盖）

| # | 缺口 | 阶段 | 落点（对应上文） |
| :-- | :-- | :-: | :-- |
| A1 | 协程属性无跨模块通道 | P2/P3 | §3.6 CoroAnalysis → `CallableFact.isCoroutine`；§5.3 `CgModuleEnv::isCoroutineFn/Method` |
| A2 | 跨模块 impl 方法值无适配器 | P3 | §5.2 `adapterOwnedHere`/`adapterCppName`；§5.3 A2 |
| A3 | 方法/ctor 默认参数缺失 | P2/P3 | §3.3 `ParamFact.defaultExpr`（method/ctor 统一）+ §4.4.1 可移植性 Sema 校验；§5.3 A3 |
| A4 | 导入接口形参不进表 | P2/P3 | §3.3 `ParamFact.ifaceKey`；§5.3 A4 |
| A5 | 导入 record + 本地 impl + 导入接口适配器不生成 | P3 | §3.4 `adapterOwner` 唯一判据 + §4.4.2 重复 impl 构建期拒绝；§5.3 A5 |
| A6 | 导入 record/iface 进签名成伪模板 | P3 | §5.3 A6 `isKnownTypeName` 查 summary/context |
| A7 | 非别名 import 身份根缺陷 | P2/P4 | §3.2 SymbolKey + §3.4 resolve + §4.2 身份表 |
| A8 | `lib::Stack` vs `lib.Stack` | P4 | §4.2 `resolveTypeName` 替代 substring 查表 |
| A9 | 多别名只取第一个 | P2 | §3.4 ImportEdge 全保留；§4.1 installImports 逐条；main 去 first-alias |
| A10 | 编译期可见性三套规则 | P4 | §7.2 统一 `visible(..., comptime=true)` |
| A11 | `#mod.T{}`/`#mod.f()` 不支持 | P4 | §7.4 形状识别（Parser）+ CT 求值期消歧（`resolve`/`findByKey`） |
| A12 | CT 接收者按裸名比较 | P4 | §7.1 DeclSymbol key + §7.2 查询按 SymbolKey |
| A13 | collect/序列化按裸名查全表 | P4 | §7.2 `visibleDecls` + MountTable/MetaCollect 只走可见集 |
| A14 | impl 键不归一 | P2/P4 | §3.3 `ImplFact{SymbolKey,SymbolKey}`；§4.2 `recordImplIfaces_` 改键；where trait resolve |
| A15 | Sema 失败不短路仍导出半成品 | P2 | §4.3 层内状态机（Failed/Skipped；不 publish/不 CodeGen） |
| B6 | F 家族返回分类未导出 | P2/P3 | §3.3 `FuncFact.closureReturn`；§5.3 B6 |
| B7 | 类型别名种类丢失 | P2/P3 | §3.3 `TypeFact.aliasIsFunc/aliasTemplateParams`；§5.3 B7 |
| B8 | 方法容器形参装箱缺失 | P3 | §5.2 env + §5.3 B8：`ParamFact.type` 经 TypeMapper 即时算 |
| B9 | qualifyRecordTypes 漏四类内层 | P2 | §3.1/§4.1 `TypeProjector` 覆盖 Enum.bindingType/Any.inner/Callable.origins/Generic.resolvedName |
| B10 | 方法导出按 e.types 过滤 | P2 | §3.3 `methods` 独立于 types；裁定 ③：扩展方法只允许 impl 形态，导出走 `ImplFact`/`adapterOwner`（§4.4.2、§9 决策表） |
| B11 | 接口导出丢 typeArgs | P2 | §3.3 Interface 不再存 typeArgs；实例化实参由 `InterfaceSemType::typeArgs` 在投影/生成时建 |
| B12 | enum valueExpr 裸 AST 跨模块复制 | P2 | §4.1 `TypeProjector` 对非声明模块清 `valueExpr` |
| B13 | ctor 自身 where 丢弃 | P2 | §3.5 builder 取 `MethodDecl::where`（`CallableFact.where`） |
| B14 | id 两套编号 | P4 | §7.3 `CrossModuleContext::typeId` 统一 TypeIndex/MetaMerger |
| B15 | 内置 .aurai 不进 TypeIndex | P4 | §7.6 builtin 伪模块进 `ModuleEntry`/统一表 |
| C1 | 三趟遍历 unordered | P2/P4 | §7.5 全部换 `orderedModules` |
| C2 | `by #f` 每模块 B 末尾求值 | P4 | §7.5 后置到全部 A+B 之后 |
| C3 | 可见性规则写四遍 | P4 | §7.2 单一 `visible` |
| C4 | DeclIndex 不登记 #const/builtin | P4 | §7.1 `DeclSymbol` 含 CtConst/CtType/CtFun + §7.6 |
| D1 | 依赖 AST 诊断归属错位 | P2/P4 | §3.3 Origin + §4.3 `reportAt`/`reportOrigin`（`ModuleEntry::source` 持有源码） |
| E1 | 并发安全边界（当前正确） | 全程 | §2.1 规则 5 + §3.4 const 查询 + §9 并发测试 |

---

## 9. 实施阶段（建议交付顺序）

| 阶段 | 内容 | 行为变化 | 验收闸门 |
| :-- | :-- | :-- | :-- |
| **P0** | 冻结基线（**以实测为准**，代裁 A）：先 `cmake --build build` + `cmake --build test/build` 重建，再跑 `aura_tests`、`used 1..6`、`scripts/_tmp/lead_md5_verify.py`、单文件产物样本；把 2026-12-16 现状（测试二进制 2173 tests / 2159 passed / 14 failed——14 项全是 `buildAndRun` 类集成用例的编译-链接失败，已定位为工作树 `runtime/gc/gc.h` 12-15 22:19 的 const 改动 vs 预构建 `build/runtime/libaura_rt.a` 12-15 18:43 的旧符号；md5 `pass=4 fail=18`）与 12-14 CT plan 的 `2111 / pass=17 fail=5` 的差异来源写入基线记录 | 无 | 基线文件（`scripts/`）+ 重建后的实跑数字 + 旧测试全绿 |
| **P1** | `src/Metadata/` 纯头 + `CrossModuleContext` 骨架 + 单测 | 无 | build + 新增 metadata 单测全绿；`aura_tests` 数字不降 |
| **P2** | `ModuleSummaryBuilder`（含 CoroAnalysis/TypeFacts）、`ImportProjection`、删 `ModuleExports`、Sema/CodeGen 全部换数据源（旧表借壳保留但由 summary 派生，§5.1.1 映射）、A15 短路、multi-alias、main 接线；**导出默认值可移植性检查（§4.4.1）**、**重复 impl 拒绝（§4.4.2）**；**A7/A8/A14 身份键归一随 §4.2 的 Sema 迁移一起做** | 行为变化**仅**：A7/A8/A14（身份键）、A9（多别名）、A15（失败短路）、D1（诊断归属）、导出默认值可移植性新诊断（P0-2）、跨模块重复 impl 拒绝（P1-5）、B10（方法导出面）；其余**零行为变化** | 全量 `aura_tests` 与旧数一致（除有意更新的断言）；`used 1..6` 全绿；md5 比较（允许的差异清单单独记录） |
| **P3** | 消费新事实：A1–A6、B6–B8、删除 §5.1 全部旧表/辅助函数、`CodeGenImport.exports` 删除、`GenerateOptions` | 行为修复（A1–A6、B6–B8） | 新增多文件探针全绿 + 全量单测 + used；md5 仅「修复项触及的产物」变化 |
| **P4** | CT 统一可见性/typeId/builtin、`#mod.name`、C1–C4、D1 全部、`by #f` 后置（A7/A8/A14 已随 P2 完成） | 可见性语义修正（A10–A13）、诊断归属、确定性 | 全量 + CT 专项单测 + 确定性测试（重复构建产物一致）+ 探针 |
| **P5** | CodeGen 拆分 S1→S4（§6.5） | 纯结构，零行为 | 每步 build + 单测；结束 md5 全量一致 |
| **P6** | 收尾：删兼容重载/转发、READMEs 更新（若 §11 决策影响语义）、全量回归 + md5 + used 1..6 + 提交 | 无 | 主人验收 |

> 依赖关系：P2 是 P3/P4 的地基；P5 **必须**在 P3/P4 之后（先删表再拆类，避免把将删的表搬来搬去）。P4 与 P5 无相互依赖，可按主人意愿调序；建议先 P3/P4 再 P5。

---

## 10. 测试计划

### 10.1 测试驱动收口

现有 `test/framework/test_helpers.h:160-201` 与至少 4 个 `test/codegen/*.cpp` 各自复制了一份 `compileModuleGraph`（Sema 层循环 + `importExports` + `extractExports` + `CodeGenImport::exports` 填充）。新增一份公共测试驱动：

```cpp
// test/framework/module_graph.h
struct ModuleGraph {
    Aura::ModuleManager mgr;
    std::map<std::string, std::unique_ptr<Aura::DiagnosticEngine>> diags;
    std::map<std::string, std::unique_ptr<Aura::SemAnalyzer>> semas; // 保活！
    Aura::meta::CrossModuleContext xmod;
    std::map<std::string, Aura::CompileUnit> units;
};
// buildGraph(entry) / compileAll() —— 与 main.cpp 的层序、发布、短路、Cg 任务完全同构
```

既有测试文件改调该驱动（删除各自的副本）；新测试一律用它。`compileSource`（单文件）也改为走 summary + `GenerateOptions`。

### 10.2 新增单测（建议清单）

| 测试套件/文件 | 覆盖 | 断言 |
| :-- | :-- | :-- |
| `test/metadata/test_metadata_context.cpp` | `SymbolKey` 拼写、`visible`（本模块/直接 import/传递 import 不可见）、`cppName`（别名/非别名/传递 ns）、`resolve`（`alias.name`/`alias::name`/裸名/泛型后缀）、多别名 | 纯逻辑断言，不依赖运行期 |
| 同上 | `adapterOwner`：impl 声明模块判定（本地/导入 record/导入 iface） | 返回模块身份 |
| 同上 | 确定性：同一输入两次构建 typeId 相同；构造顺序不同不影响 | 值相等 |
| `test/metadata/test_module_summary.cpp` | builder 字段完整性（类型/函数/方法/ctor/impl/# 家族）；方法默认值/ctor where/别名种类/可见性；B12 valueExpr 投影剥离 | 逐字段断言 |
| `test/sema/test_import_projection.cpp` | 非别名/别名/多别名投影；同名类型身份（SymbolKey 不同）；where trait 别名；bug-215 两形态；**非别名同名导入报错**（裁定 ①：`imported from both ...`） | Sema 通过/报错断言 |
| `test/sema/test_exported_defaults.cpp`（新） | P0-2：导出函数/方法/构造器的非可移植默认值（引用本模块函数/常量/外层形参/record 字面量）⇒ Sema 报错；**自包含闭包默认值仍通过**（覆盖 bug-06 `CrossModuleGenericDefaultClosureMaterialized` 口径）；本地非导出函数任意默认值不受限 | 诊断文本 + 通过/报错 |
| `test/sema/test_sema_modules.cpp`（既有扩展） | A15 短路：依赖失败 → 下游 Skipped 仅一条诊断；多注入级联不再出现 | 错误文本/数量 |
| `test/metadata/test_impl_owner.cpp`（新） | P1-5：同模块多方法 impl 合法；两模块同 `{record,iface}` impl ⇒ `findImplConflicts` 命中、`adapterOwner` 返回 nullopt、主流程报 `duplicate impl of ...` | 冲突列表 + 诊断 |
| `test/metadata/test_module_view.cpp`（新） | P1-1：`ModuleView` 的 `resolve/method/ctor/defaultsOfFunc/defaultsOfCtor/defaultsOfMethod/isKnownTypeName/adapterOwnedHere` 返回正确；`methodsByReceiver` 索引命中（P1-8） | 纯逻辑 |
| `test/compile_time/test_visibility.cpp`（新） | A10：传递 `#fun/#type` 不可见、直接 import pub 可见；`#const` 同规则；A11：`#mod.T{}` / `#mod.f()` / `#mod.T` 作 `#reflect.type` 实参 / **import 在后（先使用后 import）** / 别名与 CT 绑定同名 ⇒ 歧义诊断 / `#reflect.type` 旧语义不回归 | 编译成功/报错断言 |
| `test/compile_time/test_type_id.cpp`（新） | B14/B15：`#reflect.Type.id` 与运行期 `TypeInfo.index` 对同一类型相等；`#Comparable` 可查 | 值断言 |
| `test/codegen/`（扩展） | 裁定 ⑤：跨模块 `Comparable<Point>` 接口实例化的 typeArgs 投影不丢 | 产物/运行断言 |
| `test/metadata/`（扩展） | `visible` 大方法表性能：构造含 1000 方法的 summary，`visibleMethod` 经索引 O(1) 命中、不线性扫全表（P1-8） | 结构/耗时断言 |
| `test/codegen/test_codegen_cross_module_family.cpp`（既有扩展） | A1–A6、B6–B8 产物断言：`co_await` 出现、适配器名、默认参数补齐、接口装箱；方法值链接（产物断言 + 运行） | 产物串 + 运行输出 |
| `test/codegen/...` | 确定性产物：同输入两次 generate 产物相同；模块顺序不同（如重命名路径）结果的内部块序按层序×字典序 | 字符串比较 |

### 10.3 多文件探针（`scripts/_tmp/`，A/B 对照纪律）

每个探针两模块（`lib.aura` + `main.aura`），先确认修复前复现（旧编译器）再跑新版；探针清单：

1. 跨模块协程函数/方法/接口默认方法（A1）：产物含 `co_await`，且运行输出符合预期（不能用「能编过」代过）。
2. 跨模块 impl 方法值（A2）：`let f = lib.p.to_string; f()` 链接并运行。
3. 跨模块方法/构造默认参数（A3）：`p.m()`、`lib.Pt(3)` 产物补参；**另测**：导出方法默认值引用本模块函数/常量/record 字面量 ⇒ Sema 拒绝（P0-2）；自包含闭包默认值 ⇒ 通过。
4. 导入接口作形参 / 导入 record + 本地 impl + 导入接口适配器（A4/A5）。
5. 非别名 import 同名 record（A7/A8）：两模块各定义 `Pt`；各自变量类型不串、CodeGen 产物指向正确 ns。
6. `lib.Stack<int>` 别名泛型构造与方法（A8）。
7. 多别名同依赖（A9）：`a.f()`/`b.f()` 都能调用且产物正确。
8. `#mod.T{}` / `#mod.f()` / `#reflect.type(#mod.T)`（A11）；外加 **import 写在文件末尾**（先使用后 import）仍可解析；`#mod` 同时是 CT 绑定 ⇒ 歧义报错。
8b. **重复 impl**（P1-5）：两个模块声明同一 `{record, iface}` 的 impl ⇒ 构建期 `duplicate impl of ...`。
9. 可见性：`C import B, B import A`，C 用 `#A.fun` 应失败、直接 import A 后成功（A10）。
10. F 家族跨模块（B6）：`let g = lib.makeU(3)` 产物类型为 `__GcUClosure_*`。
11. 枚举/接口/别名跨模块（B7/B11/B12）。
12. 并发压力：多模块并行 Sema + CodeGen，重复跑无诊断/产物差异；确定性两次构建产物逐字节一致（E1/C1）。

### 10.4 闸门与基线

- 全量 `aura_tests`：**2026-12-16 实测口径**——预构建二进制（12-15 18:50）报 `2173 tests, 2159 passed, 14 failed`；14 项失败全部是 `buildAndRun` 类集成用例的编译-链接失败，已定位：工作树 `runtime/gc/gc.h` 于 12-15 22:19 把 `unregisterRootThreadLocal(GcRootHandleBase*)` 改为 `const GcRootHandleBase*`（未提交），而 `build/runtime/libaura_rt.a` 是 12-15 18:43 的旧产物（`nm` 证实仍是旧符号）⇒ 生成码按新头编译、链接旧库失败。**P0 必须重建 `build` + `test/build` 后重新实测冻结**，不得沿用任何旧数字。`--filter=SuiteName` 用于阶段内快查；最终必须全量。
- 基线差异来源（代裁 A，写进基线记录）：12-14 CT plan 的 `aura_tests 2111` 是批 D 之前的口径；批 D 2119 → E 2125 → F 2158 → G 2173（共 +62 用例），故 12-16 已为 2173。md5 `pass=17 fail=5`（12-14）→ `pass=4 fail=18`（12-16 实测）：批 D–G 的合法产物漂移（D4 栈保留开关、F3 float 字面量等）未回写 `scripts/_f15_md5/baseline.json`，叠加 p7_s4_w16 源缺失 6 项。**结论：两套数字不是同一 HEAD 的冲突，P0 以重建后的实测冻结。**
- `example/used/1..6.aura` 全绿；`test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不得改变。
- md5 基线：`python scripts/_tmp/lead_md5_verify.py` 2026-12-16 实测 `pass=4 fail=18`（12 处已知漂移 + p7_s4_w16 源缺失 6 项）——P0 重建后复测并冻结为对照；纯重构阶段要求与 P0 快照 **0 新漂移**（先排除已知 12+6），修复阶段按预期差异逐条核对。
- 并发/GC 相关改动（本 plan 不直接改 runtime）若触发测试，仍按既有 ASAN/rt 流程复核；`Test codegen` 产物断言必须含至少一条 `g++` 可编译断言或 `unit` 串判据（参考 `scripts/_f15_md5/baseline.json` 的产物清单）。

---

## 11. 审查裁定吸收（out.md 2026-12-16）

out.md 的审查结论「Changes Requested」：**2 项 P0 + 8 项 P1 + 6 项 P2**，并给出 7 条开放点代裁 + 5 条附加代裁（A–E）。本版 plan 已逐项吸收（逐条对照见 §13）。

### 11.1 原开放点（已裁定，按此执行）

| # | 事项 | 裁定（out.md §七） | plan 落点 |
| :-: | :-- | :-- | :-- |
| ① | 非别名同名导入冲突 | **报错**：`'Pt' is imported from both 'a' and 'b' in the same scope`；先到先得仅作错误后的兼容占位 | §4.1（新增诊断）、§10.2（`test_sema_modules` 负例） |
| ② | 编译期可见性 | **统一**为「本模块 ∪ 直接 import 的 pub」（`#const`/`#fun`/`#type` 同规则）；传递依赖变红是预期 | §7.2 |
| ③ | 扩展方法导出（B10） | **收窄为 impl 形态**：receiver 是导入类型 + impl 接口；导出走 `ImplFact`，适配器归属 impl 声明模块 | §3.3、§3.4、§5.1.1（行 11–13） |
| ④ | A15 级联诊断 | **确认收敛**：失败模块只发一条 `dependency 'x' failed to analyze`，依赖方 Skipped，不级联 | §4.3 |
| ⑤ | 接口导出 typeArgs（B11） | **采纳**：导出态不保留 typeArgs；实例化实参从 `InterfaceSemType::typeArgs` 现场取；补跨模块 `Comparable<Point>` 单测 | §3.3、§10.2 |
| ⑥ | CodeGen 公开 API | **采纳**：`GenerateOptions`；删 `CrossModuleDefaults`/`CrossModuleParamSemTypes`；P3–P4 留过渡重载，P5 删 | §5.4、§6.2 |
| ⑦ | 拆分范围 | **采纳** 6 子系统 + pimpl，严格按 S1–S4 分步、不合并子系统 | §6.1、§6.5 |

### 11.2 附加代裁（A–E）落点

| # | 事项 | 裁定 | 落点 |
| :-: | :-- | :-- | :-- |
| A | P0 基线数字冲突 | 以 P0 **实测冻结**为准；把 12-14 → 12-16 的差异来源写进基线记录 | §10.4（已补实测与来源） |
| B | A3 默认值可移植性 | 默认值必须是可移植常量；否则 Sema 报错 | §4.4.1（按建议 (a) 收窄；**保留自包含闭包**，见 §11.3） |
| C | `adapterOwner` 重复 impl | 同一 `{record, iface}` 多模块出现 impl ⇒ 构建期报错 `duplicate impl of 'I' for 'R'`；`adapterOwner` 唯一 | §4.4.2 |
| D | `#mod.T{}` 与 import 位置 | 先按「import 在文件顶部」实现前瞻；实施前查证；若允许任意位置则两遍解析 | §7.4（复核发现 import 位置不限，改用「形状识别 + 求值期消歧」；见 §11.3） |
| E | P2 旧表→summary 映射 | 必须在 change.md 补逐表映射表，未补不得进 P2 | §5.1.1（已补；change.md 需原样复述） |

### 11.3 两处细化的裁定结果（2026-12-16 主人已回复）

1. **闭包 carve-out：主人选 A（保留自包含闭包）**。§4.4.1 已按 A 写死：自包含闭包（自身形参/局部 + enclosing 类型参数，含 receiver 泛型参数）可移植；既有 bug-06 函数默认闭包测试保留；**P3 必须补跨模块方法/构造器默认闭包正例单测**（此前无覆盖）；物化走不通的形态由 Sema 拒绝（不降级）。
2. **`#mod` 消歧：主人指出 `module cfg` 与 `#cfg` 不会歧义（`#cfg` 必带 `#`）——本鲸鱼娘复核后确认并撤回「同名即歧义」**：`#CFG.priority` 是 `#const` 字段访问（实测通过）；`#CFG.priority(...)` 的调用形状今天对 `#const` 本来报错（探针 r3case/a、b），所以模块限定只进入「调用/构造/类型实参」形状，不抢 `#const` 的旧语义。§7.4.2 已改为「形状分派 + 别名优先 + 未命中报错」。唯一保留名：内建 `#reflect` 优先（用户 `as reflect` 不劫持 `#reflect.*`）——按此写死，若主人有异见请在 change.md 审查时指出。
3. **审查 P2-3（技能不存在）经复核不成立**：`aura-cross-module-metadata-pipeline` 在本机技能库（`skill_library` 列表：262 行、2026-12-12 创建），本会话也成功加载过其内容；feature-24 的引用保留，无需「待建」标注。

### 11.4 其它复核结论

- P0-1 成立（`InterfaceMethodSig` 与 `MethodDecl` 无继承；见 §3.3 `ifaceDefaultDecl`）。
- P1-3 成立，且补充：`ifaceNameForMethod` 类内也无调用（全仓仅 `CodeGen.h:271` 声明 + `CoroDecide.cpp:292` 定义）；`decideCoro` 类内 4 处（§3.6）。
- P1-5、P1-6、P1-7、P1-8 的落点分别在 §4.4.2、§7.4、§5.1.1、§3.3（`methodsByReceiver`）+ §3.4（`visibleMethod`）。
- P2-5 的源码持有者已写死：`ModuleEntry::source`（driver 填）→ `CrossModuleContext::sourceOf` → `reportOrigin`。

---

## 12. 附：本 plan 未做的事

- 未改任何源码、未改 `out.md`（主人文件，只读）、未跑构建、未提交；本轮只更新 plan 与 feature-24（审查响应）。
- 未做性能分析（out.md §一~§三不在本 plan 范围）。
- 未处理 out.md 之外的 bug-215/216/217/218 的新修法（它们的**根因**已被本 plan 覆盖：A5/A2/A7/A14 等；具体回归仍按 GitHub #54–#57 的既有缺陷流程验收）。

---

## 13. 审查条目 → 修订对照（out.md 2026-12-16）

| 审查项 | 内容 | 本版修订（落点） |
| :-- | :-- | :-- |
| **P0-1** | `MethodFact::decl` 装不下接口默认方法 | §3.3 增 `ifaceDefaultDecl`（`const InterfaceMethodSig*`）+ `decl` 只对 `MethodDecl`；§3.5 `buildMethods` 分开填 |
| **P0-2** | A3 默认值在调用方上下文生成 | §4.4.1 可移植默认值规则 + Sema `checkExportedDefaults` + `TypeFacts::isPortableDefault` + `ParamFact::portableDefault`；§5.3 A3 补前提；§11.3 记录闭包 carve-out 请确认 |
| **P1-1** | `ModuleView` 无定义、`CgModuleEnv` 关键方法无实现 | §3.7 完整 `ModuleView`（定义 + 实现骨架：`resolve/method/ctor/defaultsOf*/isKnownTypeName/isCoroutine*/adapterOwnedHere/adapterCppName`）；§5.2 `CgModuleEnv` 关键方法实现骨架 |
| **P1-2** | `CgMetaEmitter` 与布局不一致 | §6.1/§6.4 删除 `CgMetaEmitter`（不再出现在 CgContext/Impl/布局）；MetaCollect/MetaEmit 保持自由函数 |
| **P1-3** | decideCoro 类内调用未迁移 | §3.6 列 4 处（`CodeGen.cpp:806/814/836`、`DeclGen.cpp:341`）+ `ifaceNameForMethod` 全仓无调用；§6.2 措辞改正 |
| **P1-4** | 基线数字冲突 | §10.4（2026-12-16 实测：2173 tests / 2159 passed / 14 failed，14 项由 `runtime/gc/gc.h` 未提交改动 vs 旧 `libaura_rt.a` 引发；md5 4/18；12-14 的 2111 是批 D 前、D–G +62；P0 重建后实测冻结）+ §9 P0 行 |
| **P1-5** | `adapterOwner` 冲突未定义 | §3.3 `ImplFact::ownerPath`；§3.4 `adapterOwner` nullopt + `findImplConflicts`；§4.4.2 构建期报错（代裁 C） |
| **P1-6** | `#mod.T{}` 前瞻依赖 import 已收集 | §7.4 复核 import 位置不限（证据），改「形状识别 + 求值期消歧」，写死消歧顺序与歧义诊断；§11.3 请确认 |
| **P1-7** | P2 旧表→summary 映射缺失 | §5.1.1 补 23 行逐表映射（必须原样写进 change.md） |
| **P1-8** | `visible` 方法线性扫描 | §3.3 `ModuleSummary::methodsByReceiver` + `finalizeIndexes()`；§3.4 `visible`/`visibleMethod` 用索引；§3.7 `ModuleView::method` 用索引；§10.2 性能回归用例 |
| **P2-1** | 表数量口径不一（8/5/13） | §1.3 统一为「13 张跨模块平行表 + `imports_[].exports` 指针」，附计数核对；feature-24 同步改 |
| **P2-2** | §6.3 重复字段/省略号占位 | 删除 `CgModuleState` 中重复的 `declaredReturnOnlyGenerics_`（归 `CgFuncState`）；`cgNameScopes_` 占位删除，归属 `CgNameState` |
| **P2-3** | feature 引用的技能不存在 | 复核：技能存在（`skill_library` 262 行，本会话已加载）⇒ 不改（§11.3.3） |
| **P2-4** | `GenerateOptions` 的 `MetadataSink` 依赖/强类型 | §5.4 明确 `MetadataSink`/`NullMetadata` 从 `CodeGen.h:179-203` 逐字搬入 `CgTypes.h`、保持强类型、不得改 `nullptr` |
| **P2-5** | `Origin` 的 sourceView 持有者 | §3.4 `ModuleEntry::source`；§3.4 `sourceOf`；§4.3 `reportAt`/`reportOrigin` 实现（源码持有者为 driver 填入的 `ModuleEntry::source`） |
| **P2-6** | feature-15 引用 | 已核实存在，无改动 |
| 代裁 ①–⑦ | 见 §11.1 | §4.1/§7.2/§3.3/§4.3/§3.3/§5.4/§6.5 |
| 代裁 A–E | 见 §11.2 | §10.4/§4.4.1/§4.4.2/§7.4/§5.1.1 |

---

## 14. 二审（out.md 2026-12-16 终稿）落实记录

二审裁决 **Approve**；新增 N1（P1，阻断 P0 冻结）与 N2–N4（P2）。本节记录落实与主人裁定。

### 14.1 N1–N4

| 项 | 内容 | 落实 |
| :-: | :-- | :-- |
| **N1（P1）** | P0 基线是在脏工作区上实测的（`runtime/gc/gc.h`、`runtime/gc/roots.cpp`、`src/CodeGen/CodeGen.h` 未提交），基线不可复现 | **主人裁定 A（2026-12-16）**：这 3 处是主人的改动 → P0 第一步**路径限定**提交这 3 个文件到本地 `bug-fix`（`git add runtime/gc/gc.h runtime/gc/roots.cpp src/CodeGen/CodeGen.h`；不扫主人的文档/`scripts/gh_issue_sync.py` 重命名），再 `cmake --build build` + `cmake --build test/build`，重跑 `aura_tests`、`used 1..6`、md5，用**重建后的实测**冻结基线；若 14 failed 仍在，单独登记缺陷。 |
| **N2（P2）** | `CodeGen.h` 已有未提交改动，P5 成员行号会漂 | P0 冻结时记录 `git rev-parse HEAD` + `git diff --stat`（3 文件）与工作区 diff 摘要；P5 开工前按冻结提交重跑 `CodeGenerator` 成员清单核对（行号/成员数写进阶段回报）。 |
| **N3（P2）** | `isPortableDefault` 依赖 `IdRefCollector`/`DeclaredCollector`（现为 `CodeGenerator` 嵌套类） | 提升到 `src/AST/AstWalk.h`（纯 AST、与 `AssignTargetCollector`/`CallTargetScanner` 同处；类名/语义不变）+ 单测；Sema 的 `checkExportedDefaults`/`isPortableDefault` 直接使用；`CgWalkers.h` 不再重复定义（§4.4.1 已写）。 |
| **N4（P2）** | 「导出可调用对象」判定未写死 | 写死为 `!anyPublic || isPublic`，与 `ModuleSummary::isExported` 同式；Sema 已持 `hasAnyPub_`（`SemAnalyzer.h:656`，由 `DeclChecker.cpp:596` 置位，`extractExports` 用 `SemAnalyzer.cpp:495`）⇒ `checkExportedDefaults` 直接判定，不需改 builder 补检（§4.4.1 已写）。 |

### 14.2 主人裁定（2026-12-16）

| 项 | 裁定 | 落点 |
| :-: | :-- | :-- |
| 闭包默认值 | **A**：保留自包含闭包（含 receiver 泛型参数）；方法/构造器闭包首次支持需补测，走不通则 Sema 拒绝 | §4.4.1、§10.2 |
| `#mod` 消歧 | 撤回「同名即歧义」；按形状分派（调用/构造/类型实参才查模块；裸成员访问仍 `#const` 字段）；**内建 `reflect` 优先** | §7.4.2 |
| N1 | **A**：确认 3 文件为业主改动，路径限定提交 + 重建后实测冻结 | §14.1、§9 P0 |
| 流程 | **I**：先写 `change.md`（以本 plan 为骨架，含 §5.1.1 映射表、N1–N4 落实）→ 主人审 → 再开工 P0/P1 | `change.md` 已写（2026-12-16，按批 0–11 组织，见其中 §0 批次总览） |
| 分支 | 未裁定；建议 N1 的 3 文件提交在本地 `bug-fix`，feature-24 实现另开本地分支 `feature-24`；若主人要都在 `bug-fix` 上，在 change.md 审查时指出即可 | — |

### 14.3 「`#lib.double(21)` 报 Phase 3 不支持」的复核（主人 2026-12-16 问）

**不是降级，是 A11 缺失**：

- 现状实测（`build/aurac.exe -S`）：
  - `import "lib.aura"` + `#double(21)` ⇒ **编译通过**；
  - `import "lib.aura" as lib` + `#double(21)`（裸名）⇒ **编译通过**（跨模块 `pub #fun` 的既有通路，`DeclIndex` 按裸名 + import 直连可见性查）；
  - 只有 `#lib.double(21)`（限定名）报 `expression is not supported in Phase 3 compile-time evaluation`。
- 原因：`#lib.double(21)` 解析为 `MetaCallExpr(callee=MetaMemberExpr(base=MetaValueRef("lib"), member="double"))`；`ExpandConst` 对 callee 不下钻（`ExpandConst.cpp:187-188`），`Evaluator::evalMetaCall` 走 `MetaMemberExpr` 分支先求值 base `#lib`；`evalExpr` 对 `MetaValueRefExpr` 只查 `builtinBindings_`（当前只有 `reflect`，`Evaluator.cpp:85-88`），`lib` 是模块别名不是内建编译期绑定 ⇒ 落到 `Evaluator.cpp:255-258` 的「Phase 3」兜底文案（文案是 feature-21 Phase 3 的旧命名，不代表能力被移除）。
- 历史证据：该错误文案由 `b174fc1`（feature-21 Phase 1–3 初始提交）引入，之后没有提交删除过跨模块限定解析；out.md A11 也把它列为缺口。⇒ **从未实现**，由本 feature P4/A11 补齐（§7.4）。
- 另：`#CFG.bump()` / `#CFG.priority(...)`（`#const` 记录的方法调用形状）今天同样报该错误（探针 `r3case/a`、`b`）；`#CFG.priority`（字段访问）可编译（`r2case2`）。这证明了 §7.4.2 的形状分派前提。

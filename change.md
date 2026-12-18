# 实施方案：feature-24 跨模块元数据统一 + `CodeGenerator` 拆分重构（按实现批次）

> **依据**：`plan/cross-module-metadata-refactor-plan.md`（2026-12-16 二审 Approve，2004 行）+ `out.md` 二审终稿（Approve / N1–N4）+ 主人 2026-12-16 裁定。
> **状态**：待主人审查分批。
> **代码口径**：新元数据层的完整 C++ 代码以 plan §3.2–§3.7 / §5.2 / §6 为准（逐字实现，不改语义）。本文件按**实现批次**列「目标 / 改动文件 / 步骤 / 代码落点 / 测试验收」。
> **旧 `change.md`**（`AURA_GC_DIAG`）已实施（`runtime/gc/gc.cpp:132` 起存在），按 AGENTS 可覆盖；原文可由 git 历史找回。

---

## §0 实施批次总览（先看这张表）

> 划分原则：**每批结束都能独立 build + 通过当时已有的全部测试**；一批一次派发（一个子 Agent），Lead 独立复验；批间串行。批次 ≠ plan 的 P 阶段（P2/P3/P4/P5 被拆细；A7/A8/A14 的身份键随批 3 的 Sema 迁移一起做，避免二次改键）。

| 批 | 名称 | plan 落点 | 内容摘要 | 行为变化 | 依赖 |
| :-: | :-- | :-- | :-- | :-- | :-: |
| **0** | 基线冻结（前置） | P0 | N1：3 个源码文件路径限定提交；重建 `build`+`test/build`；实测冻结 `aura_tests`/md5/used；N2 记录 HEAD+diff | 无 | — |
| **1** | Metadata 地基 + N3 | P1 | 新建 `src/Metadata/` 基础头与 `CrossModuleContext`/`ModuleView` 骨架；`IdRefCollector`/`DeclaredCollector` 提升 `AstWalk.h`；metadata 单测 | 无 | 0 |
| **2** | Summary 生产（影子） | P2-1 | `ModuleSummaryBuilder`/`CoroAnalysis`/`TypeFacts`；main 建 context 并在每层发布 summary；**仍保留** `ModuleExports`/`extractExports` 给旧 CodeGen | 无（影子） | 1 |
| **3** | Sema 换 Context + 身份/短路/诊断 | P2-2（含 plan §4.2 的身份键） | `TypeProjector` + `ImportProjection` 替代 `importExports`；`SymbolKey` 键迁移（A7/A8/A14）；A9/A15/D1；N4 导出判定 + 默认值可移植检查；重复 impl 拒绝；测试驱动改 `setCrossModule` | A7/A8/A14（身份）、A9、A15、D1、默认值新诊断、重复 impl、B10（方法导出面） | 2 |
| **4** | CodeGen 换 summary（过渡派生） | P2-3 | `CgModuleEnv` 按 §5.1.1 派生旧表；`ModuleView` 替换 `imported*` 查询；`CodeGenImport::exports` 删除；接入 `GenerateOptions`；`MetadataSink` 搬 `CgTypes.h`；多模块测试驱动改 `xmod` | **无**（行为保持） | 3 |
| **5** | 消费新事实 | P3-1 | A1–A6、B6–B8：协程、方法值适配器、方法/ctor 默认值、接口形参、适配器归属、伪模板、F 家族、别名种类、容器形参；补跨模块方法/ctor 默认闭包测试 | 修复项（A1–A6、B6–B8） | 4 |
| **6** | 删除收口 | P3-2 | 删 `ModuleExports`/`extractExports`/`importExports`/旧表/旧 `imported*` 辅助/`decideCoro`/`ifaceNameForMethod`/`CrossModuleDefaults` 类型；测试驱动彻底移除旧路径 | 无（纯清理） | 5 |
| **7** | CT 统一（可见性/身份/编号/builtin/确定序） | P4-1 | `DeclSymbols`；统一 `visible` 四处；`findByKey`；`typeId` 单源；builtin 伪模块；C1 遍历确定序（CT/main/CompilationDriver）；A10/A12/A13、B14/B15、C1/C3/C4 | 可见性语义修正、typeId 统一、确定序 | 6 |
| **8** | `#mod` 限定名 + C2 + D1 收尾 | P4-2 | A11（ExprParser + DeclParser 前缀位 + Evaluator/索引，按形状分派）；C2 `by #f` 后置；D1 残余；编译期测试/探针 | 新增能力 `#mod.T{}`/`#mod.f()`；确定性 | 7 |
| **9** | CodeGen 拆分 S1–S2 | P5-1 | `CgTypes.h`/`CgGuards.h`/`CgState.h`/`CgContext.h`；字段迁入六组状态；成员访问改 `C.`；零行为 | 无 | 8 |
| **10** | CodeGen 拆分 S3 | P5-2 | 子系统类 `CgTypeSystem`/`CgNameScopes`/`CgExprEmitter`/`CgStmtEmitter`/`CgDeclEmitter` + `Impl`/门面；按类逐步搬迁 | 无 | 9 |
| **11** | CodeGen 拆分 S4 + 收尾验收 | P5-3 + P6 | 删过渡重载/兼容转发、`CodeGen.h` 门面定稿；全量回归 + md5 + used + 文档（如需） | 无 | 10 |

**执行口径**（每批都一样）：
- 派发前子 Agent 先 `context_meter` 自查（>50% 报“自己上下文过高，换另一个 Agent”并 `context_compact`）；Lead 在子 Agent 工作期间只做只读/下一份简报，**不跑构建/测试**；
- 每批结束：Lead 独立全量复跑 `aura_tests`（或阶段指定的闸门）、读 diff、核对无降级；
- 提交路径限定（不扫主人文件/`gh_issue_sync.py` 重命名）；`bug-fix` 分支 + 提交规范沿用；
- 批 9–11 必须在批 8 之后（先删旧表/收口再拆类）；如主人想提前，最早也要等批 6 完成，另行确认。

---

## 批 0（P0，前置）：基线冻结（N1/N2）

**目标**：把当前脏工作区变成可复现的基线。

**改动文件（仅 3 个源码文件，路径限定提交——主人裁定 A）**：
- `runtime/gc/gc.h`（`unregisterRootThreadLocal` 参数改 `const`）
- `runtime/gc/roots.cpp`（同 + `std::ranges::find(_if)`）
- `src/CodeGen/CodeGen.h`（删重复 `public:`）

**步骤**：

```bash
# 1) 确认这 3 个文件的 diff 就是已知改动（git diff --stat）
git diff --stat -- runtime/gc/gc.h runtime/gc/roots.cpp src/CodeGen/CodeGen.h
# 2) 路径限定提交（不扫 owner 文档 / 重命名）
git add runtime/gc/gc.h runtime/gc/roots.cpp src/CodeGen/CodeGen.h
git commit -m "chore(runtime,codegen): 同步 unregisterRootThreadLocal const + ranges::find + 去重复 public" -- runtime/gc/gc.h runtime/gc/roots.cpp src/CodeGen/CodeGen.h
# 3) 重建（含 runtime）
$env:PATH = 'C:\msys64\ucrt64\bin;' + $env:PATH
$env:TEMP = 'D:\you\Aura\scripts\_tmp'; $env:TMP = $env:TEMP
cmake --build build
cmake --build test/build
# 4) 实测
.\test\build\aura_tests.exe
python scripts\_tmp\lead_md5_verify.py
# 5) used 1..6 按既有脚本/命令逐条；test.aura md5 核对 5f1760a5a360f4139d176434775abddd
```

**冻结记录（N2；落盘 `scripts/feature24_baseline.md`）**：`git rev-parse HEAD`、`git status --short`、`git diff --stat HEAD~1`、`aura_tests` 数字、md5 `pass/fail`、`used 1..6`、`test.aura` md5。

**已知对照**：12-16 脏工作区实测 `2173 tests / 2159 passed / 14 failed`（14 项全是 `buildAndRun` 编译-链接失败：旧 `build/runtime/libaura_rt.a` 12-15 18:43 早于新 `runtime/gc/gc.h` 12-15 22:19，`nm` 确认旧符号）；md5 `pass=4 fail=18`。**以重建后的实测为准**；若 14 failed 仍在，单独登记缺陷（不属本 feature 硬修）。12-14 的 `2111/17-5` 差异来源已记 plan §10.4（D–G 共 +62 用例；md5 基线未回写）。

**验收**：重建后 `aura_tests` 全绿（或失败的 14 项有单独缺陷登记与说明）；md5 与基线记录一致；`used 1..6` 全绿；`test.aura` md5 不变。

---

## 批 1（P1）：Metadata 地基 + N3 收集器提升

**目标**：新元数据层的纯数据/解析骨架 + 公共 AST 收集器；无消费者、零行为。

**新增文件（完整代码见 plan）**：
| 文件 | 内容 | plan |
| :-- | :-- | :-- |
| `src/Metadata/SymbolKey.h` | `ModuleId`/`SymbolKey`/`ImportBinding`/`SymbolSpeller`/`SymbolKind` | §3.2 |
| `src/Metadata/ModuleSummary.h` | `Origin`/`ParamFact`/`CallableFact`/`MethodFact`/`ImplFact`/`TypeFact`/`FuncFact`/`CtFact`/`ModuleSummary`（含 `methodsByReceiver` + `finalizeIndexes`） | §3.3 |
| `src/Metadata/CrossModuleContext.h/.cpp` | `ImportEdge`/`ModuleEntry`/`buildDecls`/`publish`/`resolve`/`resolveTypeName`/`visible`/`visibleMethod`/`cppName`/`adapterOwner`/`findImplConflicts`/`typeId`/`sourceOf` | §3.4 |
| `src/Metadata/ModuleView.h/.cpp` | 固定视角：`resolve`/`method`/`ctor`/`defaultsOf*`/`isKnownTypeName`/`isCoroutine*`/`adapterOwnedHere`/`adapterCppName` | §3.7 |
| `src/Metadata/AuraNames.h/.cpp` | `safeName`/`escapeStringLiteral`（`CodeGenerator::` 保留转发） | §3.1 |

**N3（改既有文件）**：把 `CodeGenerator::IdRefCollector` / `DeclaredCollector`（`src/CodeGen/CodeGen.h:310-420`）两个类**逐字**搬到 `src/AST/AstWalk.h`（与 `AssignTargetCollector`/`CallTargetScanner` 同处；类名、成员、visit 签名、语义不变）；`CodeGen.h` 删除嵌套定义；新增 AST 单测验证两个收集器结果不变。其他使用点（`ExprClosureCaptures.cpp`、`StmtSpawn.cpp`、`StmtSync.cpp` 等）不改名。

**测试**：`test/metadata/test_metadata_context.cpp`（拼写/`visible`（本模块∪直接 import；传递不可见）/`visibleMethod`/`cppName`/`resolve`（`alias.name`、`alias::name`、裸名、泛型后缀、`::`）/多别名/`adapterOwner`/`findImplConflicts`/`typeId` 确定性）；`test/metadata/test_module_view.cpp`（`resolve/method/ctor/defaultsOf*/isKnownTypeName/adapterOwnedHere`）；`methodsByReceiver` 建索引后只读；N3 的收集器单测。
**验收**：build + 新单测全绿；`aura_tests` 与批 0 同数；md5 0 漂移（本轮不改任何消费者）。

---

## 批 2（P2-1）：Summary 生产（影子，不切消费者）

**目标**：在保留旧 `ModuleExports` 管线的前提下，让每个模块在 Sema 后产出 `ModuleSummary` 并发布到 `CrossModuleContext`；为批 3 的 Sema 切换备好事实。

**新增/改动**：
- 新增 `src/Metadata/ModuleSummaryBuilder.h/.cpp`：`static std::unique_ptr<ModuleSummary> build(const SemAnalyzer&, const Program&, const ModuleId&, const CrossModuleContext&)`；按 plan §3.5 分段：`buildTypes`（TypeFact/别名分类/接口 type 置空）、`buildFuncs`（FuncFact + `TypeFacts::classifyClosureReturn`）、`buildCtors`（B13 where 取 MethodDecl 自己的）、`buildMethods`（普通方法 `decl`；接口默认方法 `ifaceDefaultDecl`，P0-1；默认值 AST、defaultCount、hasDefaultBody/hasCppImpl、implIface、receiver 键）、`buildImpls`（`ImplFact` + ownerPath）、`buildCtFacts`、`buildCoro`；末尾 `finalizeIndexes()`。
- 新增 `src/Metadata/CoroAnalysis.h/.cpp`（移 `CoroScanner` 与固定点；`CoroLookup` 回调，可查依赖 summary 的 isCoroutine）。
- 新增 `src/Metadata/TypeFacts.h/.cpp`（`classifyClosureReturn`、`isPortableDefault` 谓词；本批先实现谓词，Sema 检查在批 3）。
- `SemAnalyzer.h`：`friend class meta::ModuleSummaryBuilder;`、`buildSummary(const Program&) const`（实现调 builder）；**不改** `importExports`/`extractExports` 路径。
- `main.cpp`：拓扑后建 `CrossModuleContext`（`buildDecls`：ModuleId/ImportEdge/source）；Sema 每层结束后主线程按层序 `xmod.publish(summary)`（失败模块不发布）；`ModuleInfo` 暂存只读 summary 指针（可选）。**本批不改** `runCgModule`/`CodeGenImport.exports`/`crossDefaults`。

**测试**：`test/metadata/test_module_summary.cpp`（字段完整性、P0-1 两指针、B12 非声明模块投影清 valueExpr、默认值 AST、impl 键）；影子对照：现有少数多模块测试的 summary 与 `ModuleExports` 字段一致（不要求逐字段全等，核心字段对照）。
**验收**：build；新单测全绿；`aura_tests` 与批 0 同数；md5 0 漂移（无消费者变化）。

---

## 批 3（P2-2）：Sema 换 Context + 身份键 + 失败短路 + D1 + 默认值/重复 impl

**目标**：Sema 不再 `importExports(alias, ModuleExports)`；改 `setCrossModule(ctx,path)` + `ImportProjection` 读 `ModuleSummary`。身份从字符串迁移到 `SymbolKey`（A7/A8/A14，plan §4.2）。同时落实 A9/A15/D1/N4/默认值可移植性/重复 impl。**`ModuleExports` 仍保留**（给 CodeGen 旧路径）直到批 4/6。

**新增/改动文件**：
- 新增 `src/Metadata/TypeProjector.h/.cpp`（plan §4.1；替换 `qualifyRecordTypes`；覆盖 B9：`Enum.bindingType`、`Any.inner`、`Callable.origins`、`Generic.resolvedName` 及原有各型；非声明模块投影清 `valueExpr`）。
- 新增 `src/Sema/ImportProjection.cpp`（plan §4.1 骨架）：逐条 `xmod_->importsOf(modulePath_)` 投影 `types`（按 `src.isExported`）、ctor（合并同名 TypeAlias，bug-146/152 规则）、func（`CallableFact` + `ImportBinding`；`importFuncSymbol` 第二参改 `CallableFact`）、methods（按 `SymbolKey` receiver 入 `importedMethods_`）、impls（`SymbolKey` 对）；别名占位符 `belongsToModule` 保留；**同 target 多别名逐条投影**（A9）。
- 改 `src/Sema/SemAnalyzer.h/.cpp`：`setCrossModule`；`analyze()` 开头 `installImports()`；删除 `importExports`；新增 `isExportedSymbol()`（N4：`!hasAnyPub_ || sym.isPublic`，与 `ModuleSummary::isExported` 同式）与 `checkExportedDefaults(program)`（在 analyze 末尾；`TypeFacts::isPortableDefault`；导出函数/方法/构造器；错误文案 + hint；本地非导出不检查；receiver 泛型计入）。`extractExports()` 保留（批 6 删）。**B10**：导出方法不按 `e.types` 过滤（随投影面更新）。
- 身份表改键（plan §4.2）：`importedMethods_`→`map<SymbolKey,vector<MethodSig>>`；`importedImplKeys_`→`set<SymbolKey>`；`recordImplIfaces_`→`map<SymbolKey,vector<ImplRef{SymbolKey iface; const MethodDecl* implDecl;}>>`；`findRecordMethod/hasIface/implHas/findImplDecl`（`SemAnalyzer.h:773-859`）走 `ctx.resolveTypeName`；`DeclChecker.cpp:496-501` 收集 impl 时解析键；`CallInfer.cpp:1067-1072` 的 A8 substring 查表改 `resolveTypeName`；`CallInfer.cpp:659` 等 alias 分支按 ImportEdge 解析。
- `main.cpp`：Sema 任务用 `sema->setCrossModule(&xmod, mod->sourcePath)`；**A15** 层内状态机（Failed/Skipped；失败不 publish；后续层 Skipped；有失败打印诊断 return 1，不进 CodeGen）；拒绝半成品导出（仍给成功模块 `mod->exports = sema->extractExports()` 供旧 CodeGen）。
- **D1**：`DiagnosticEngine::reportAt(file, sourceText, line, col, ...)`（新增；绕开 `report()` 覆写 `file`/`sourceLine`）+ `src/Metadata/MetadataDiag.h` 的 `reportOrigin(diag, ctx, origin, msg, hint)`；`ModuleEntry::source` 由 driver 在 `buildDecls` 填（`readFile`）；跨模块求值/诊断改用 origin。
- **P1-5 重复 impl**：主线程在全部 summary 发布后、CodeGen 前 `xmod.findImplConflicts()` → `reportOrigin` 报 `duplicate impl of '<iface>' for '<record>'`；有错 return 1；同模块多方法合法。
- **裁定 ①**：非别名同名导入报错 `'X' is imported from both 'a' and 'b' in the same scope`（先到先得仅作错误后的兼容占位）。
- **测试驱动**：`test/framework/test_helpers.h` 的 `analyzeModuleGraph` 与各多模块测试的本地副本改 `setCrossModule`；仍保留 `extractExports` 给 CodeGen。

**测试**：`test/sema/test_import_projection.cpp`（别名/非别名/多别名、同名类型身份、where trait 别名、bug-215 两形态、同名导入报错）；`test/sema/test_exported_defaults.cpp`（不可移植负例：本模块函数/常量/外层形参/record 字面量；可移植正例：字面量/折叠/自包含闭包；本地非导出不受限）；`test/sema/test_sema_modules.cpp` 扩展（A15 单条 skipped 诊断）；`test/metadata/test_impl_owner.cpp`（重复 impl）；现有 `test_sema_where` 等键迁移相关回归。
**验收**：全量 `aura_tests`（除有意更新的断言外与基线一致）；`used 1..6`；md5 除「身份/A9/A15/D1/默认值/重复 impl/B10」预期差异外 0 新漂移（逐条记录）。

---

## 批 4（P2-3）：CodeGen 换 summary（过渡派生，行为保持）

**目标**：CodeGen 不再读 `ModuleExports`；改从 `ModuleSummary`/`ModuleView` 取数。**过渡期旧表全部按 §5.1.1 从 summary 派生**，消费点仍读旧表 ⇒ 行为与批 3 一致（A1–A6/B6–B8 的修复留到批 5）。

**改动文件**：
- 新增 `src/CodeGen/CgModuleEnv.h/.cpp`：`initFromSummary(const ModuleView&)`；`isCoroutineFn/Method`、`method`、`isKnownTypeName`、`defaultsOf`/`defaultsOfMethod`、`typeFact`、`isGcUClosureReturning`、`isAliasRetTransparent`、`cppNameOf`、`adapterCppName`、`adapterOwnedHere`（plan §5.2）。
- `src/CodeGen/CodeGen.h/.cpp`：`imports_` 不再有 `exports`；导入辅助（`importedSymbolNs`/`importedCtorNs`/`importedTypeCppName`/`importedRecordNs`/`importedEnumNs`/`importedImplAdapterCppName`/`recordCppName`/`enumCppShellName`）逐个改用 `ModuleView`/`CrossModuleContext`（保持旧输出）；`collectImportedImpls`/`collectImportedImplAdapters`/`collectImportedFnIfaceParams`/`collectImportedMethodIfaceParams` 删除，改由 `CgModuleEnv` 填表。**旧表仍在、键格式不变**（§5.1.1 表 1–18 行；19/20 行删除留到批 5/6）。
- `CodeGenImport`：删 `exports`（保留 path/alias/modName/isBuiltin/nsName/artifactKey）。`GenerateOptions` 本批引入（`moduleName/imports/nsName/config/sourcePath/metaCollector/xmod`，+ 过渡用 `crossDefaults`/`crossModuleParamSemTypes` 两字段）；旧签名重载保留、内部转 Options；`MetadataSink`/`NullMetadata` 从 `CodeGen.h:179-203` 逐字搬 `CgTypes.h`（强类型不变）。
- `main.cpp`：`buildModuleEntries` 填 ImportEdge/nsName/moduleName/source；CodeGen 任务传 `GenerateOptions{..., .xmod=&xmod}`；`crossDefaults`/`crossParamSemTypes` 本批从**summary** 生成（代替 `exports`），供旧查询点用（批 5 删）。
- 测试驱动：`test/framework/module_graph.h`（新公共驱动：ModuleManager + 层序 Sema + publish + summary + CodeGen）统一 `analyzeModuleGraph`/各 `compileModuleGraph` 副本；测试改传 `xmod`；`CodeGenImport.exports` 填充全部删除。

**§5.1.1 旧表 → summary 派生映射（本批逐行照做，键格式不变；也会写进实现记录）**：

| # | 旧成员 | summary 来源 | 派生规则 |
| :-: | :-- | :-- | :-- |
| 1 | `coroutineFunctions_` | `FuncFact/MethodFact::sig.isCoroutine` | 函数裸名、`receiverType.methodName`、`ifaceName.method` |
| 2 | `gcUClosureReturningFns_` | `FuncFact::closureReturn == GcUClosure` | 本地函数名 |
| 3 | `aliasRetTransparentFns_` | `FuncFact::closureReturn == AliasTransparent` | 本地函数名 |
| 4 | `fnDefaultArgs_` | `FuncFact::sig.params[*].defaultExpr` | `name → vector<const ASTNode*>` |
| 5 | `methodDefaultArgs_` | `MethodFact::sig.params[*].defaultExpr` | `receiverType.method`；构造器键 `receiverType` |
| 6 | `fnParamCppTypes_` | `ParamFact::type`（`CgTypeSystem::mapType`） | `name → vector<string>`（含构造器） |
| 7 | `methodParamCppTypes_` | `MethodFact::sig.params[*].type` | `receiverType.method`；泛型实例化沿用旧归一 |
| 8 | `ctorTemplateParams_` | `MethodFact::receiverTypeArgs` | `receiverType → vector<string>` |
| 9 | `fnInterfaceParams_` | `ParamFact::ifaceKey/ifaceSpelling` | `fnName → [(idx, ifaceSpelling)]`（函数+构造器） |
| 10 | `methodInterfaceParams_` | 同上 | `receiverType.method → [(idx, ifaceSpelling)]` |
| 11 | `recordMethods_` | 非构造器 `MethodFact`（receiver 本地类型） | `receiverType → set<methodName>` |
| 12 | `recordMethodIface_` | `MethodFact::implIfaceSpelling` | `receiverType → method → ifaceSpelling` |
| 13 | `interfaceImplementations_` | `ImplFact` + `implDecl->implTypeArgs` | `receiverType → ifaceSpelling → vector<string>` |
| 14 | `adapterImplDeclared_` | `ImplFact` + `ifaceMethodHasAdapterImpl` | `receiverType.method` 集合（仅本地 owner） |
| 15 | `fnThrows_` | sig.throws | 函数名 / `receiverType.method` |
| 16 | `declaredFunNames_` | `self.funcs` 键（main→aura_main） | `set<string>` |
| 17 | `fnParamTypeExprs_` | `ParamFact::typeAst` | `name → vector<const TypeExpr*>` |
| 18 | `importedEnumNames_` | `ModuleView::resolve` 命中的 Enum `TypeFact` | 导入 enum 限定名集合 |
| 19 | `importedImplMethodIface_`/`importedImplAdapters_` | `MethodFact::implIface` + `adapterOwner` | **本批改查 `CgModuleEnv`/`ModuleView`（表可删）** |
| 20 | `crossDefaults_`/`crossModuleParamSemTypes_` | `ModuleView` + `ParamFact::type` | 本批仍按旧查询点使用（从 summary 填）；**批 5** 切到 `env` 后删 |
| 21 | `fnCallbackParams_`/`methodCallbackParams_` | —（生成期） | 保留 |
| 22 | `declaredFunRetTypes_`/`declaredMethodRetTypes_` | —（生成期） | 保留 |
| 23 | `allIfaces_`/`pendingMethods_` | —（本地 AST/生成期） | 保留 |

**验收**：全量 `aura_tests` 与批 3 同数（除测试驱动改动）；行为保持；md5 与批 3 快照 0 新漂移。跨模块函数默认参数（bug-06）仍通过；跨模块方法/ctor 默认值仍保持旧行为（未填）。

---

## 批 5（P2/P3 消费新事实：A1–A6、B6–B8）

**目标**：把消费点从旧表切到 `CgModuleEnv`/`ModuleView` 的新事实；启用修复。

**改动点（代码见 plan §5.3）**：
| 缺口 | 改动文件/点 |
| :-- | :-- |
| A1 协程 | `ExprCall.cpp:607`、`ExprMethodCall.cpp:525`、`StmtLet.cpp:543/569`、`DeclFun.cpp:67/419/673/1166`：`coroutineFunctions_.contains` → `C.env->isCoroutineFn/Method` |
| A2 方法值适配器 | `ExprClosureArgs.cpp:520-540`：`C.env->method(recv,member)` + `adapterOwnedHere`/`adapterCppName`；无 owner 报内部错误 |
| A3 默认值 | `ExprMethodCall.cpp:996`、`ExprCall.cpp:860-864` 及跨模块函数默认路径（`ExprMethodCall.cpp:1055+`）→ `C.env->defaultsOfMethod/defaultsOf` + `FuncFact/MethodFact::sig.params[*].type`（保留 bug-06 的泛型物化/`__MonoWrap`）；删「跨模块 ctor v1 不支持」注释；**方法/构造器默认闭包补正例测试** |
| A4 接口形参 | 装箱判定用 `MethodFact::sig.params[i].ifaceKey/ifaceSpelling` |
| A5 适配器归属 | 生成/调用两处只用 `adapterOwnedHere(rec, iface)`；命名空间取 `adapterOwner` 的模块 nsName |
| A6 伪模板 | `DeclTParams.cpp` `collectTParams`：`C.env->isKnownTypeName(name)` |
| B6 F 家族 | `StmtLet.cpp:516` 等用 `isGcUClosureReturning/isAliasRetTransparent`（分类逻辑在 `TypeFacts`） |
| B7 别名种类 | `TypeMap.cpp` 值/指针判定用 `TypeFact::kind` + `aliasIsFunc`；`isFuncAliasRet` 读 `aliasIsFunc` |
| B8 方法容器形参 | `methodParamCppTypes_` 的查询点改用 `MethodFact::sig.params[i].type` 经 `CgTypeSystem` 即时算（允许缓存于 env） |

**删除（本批随做）**：`importedImplMethodIface_`/`importedImplAdapters_`（若批 4 未删）；`crossDefaults_`/`crossModuleParamSemTypes_` 及 `GenerateOptions` 的两个过渡字段（函数默认值改走 `env->defaultsOf` + `ParamFact::type`）；`decideCoro` 固定点与 4 处类内调用（`CodeGen.cpp:806/814/836`、`DeclGen.cpp:341`）改由 `CoroAnalysis`；`ifaceNameForMethod`（全仓无调用）删除；`closureBodyIsCoro` 保留。

**测试**：`test/codegen/test_codegen_cross_module_family.cpp` 扩展（A1–A6、B6–B8 产物断言 + 运行）；探针 1–3、5–7、10–11（`scripts/_tmp/`；先旧版复现再新版）；方法/构造器跨模块默认闭包正例；`#lib.double`（CT）不在本批。
**验收**：新增探针全绿；全量 `aura_tests`；`used 1..6`；md5 仅修复项触及产物变化（逐条核对）。

---

## 批 6（P3-2）：删除收口 + 公开 API 清理

**目标**：清掉旧管线与旧表；不再有任何 `ModuleExports` 消费者。

**删除项**：
- `src/Module/ModuleManager.h`：`ModuleExports`、`FuncExport`；`ModuleInfo::exports`（改 `meta::ModuleSummary* summary` 或删除）；`ModuleExports::nsName`。
- `SemAnalyzer`：`extractExports`、`importExports`、`importFuncSymbol`（旧版）；`ModuleExports` 相关 include/字段。
- CodeGen：§5.1/§3.6 的全部旧表与旧辅助（`coroutineFunctions_`、`gcUClosureReturningFns_`、`aliasRetTransparentFns_`、`fnDefaultArgs_`、`methodDefaultArgs_`、`fnParamCppTypes_`、`methodParamCppTypes_`、`ctorTemplateParams_`、`fnInterfaceParams_`、`methodInterfaceParams_`、`recordMethods_`、`recordMethodIface_`、`interfaceImplementations_`、`adapterImplDeclared_`、`fnThrows_`、`fnParamTypeExprs_`、`importedEnumNames_` 等——凡已被 `CgModuleEnv`/`ModuleView` 取代者；以实现时 grep 清单为准）。
- 公开 API：`CodeGenerator::decideCoro(FunDecl/MethodDecl/BlockStmt)`、`ifaceNameForMethod`、`CrossModuleDefaults`、`CrossModuleParamSemTypes` 类型与旧签名（旧签名重载本批删除；`GenerateOptions` 成唯一签名）；`closureBodyIsCoro` 保留。
- 测试驱动：旧 `compileModuleGraph` 副本彻底移除，统一 `test/framework/module_graph.h`。

**验证**：build；`aura_tests` 全量（应有同数）；`used 1..6`；md5 与批 5 一致（纯清理零行为）。
**验收**：grep 旧标识（`ModuleExports`、`importExports`、`extractExports`、`crossDefaults_`、`coroutineFunctions_` 等）0 命中（除历史注释/plan）；全量绿。

---

## 批 7（P4-1）：编译期统一（可见性/身份/编号/builtin/确定序）

**目标**：`DeclIndex`/`MetaRegistry`/`TypeIndex`/`ExpandConst` 的可见性、名字解析、编号统一走 metadata 核心。

**改动**：
- 新增 `src/Metadata/DeclSymbols.h/.cpp`（`DeclSymbol`；`collectDeclSymbols`；`ModuleEntry::decls`；`CrossModuleContext` 的 `decls` 查询/`findByKey` 或转发）；`buildDecls` 填 decls。
- `CrossModuleContext::visible(from,key,comptime=true)` = 本模块 ∪ 直接 import 的 pub；`visibleDecls`；`resolveAll`（ambiguous 供 CT）。
- `ExpandConst.cpp:1044-1058`、`DeclIndex.cpp:119-176`、`MetaRegistry.cpp:30-52`、`TypeIndex.cpp:18-40` 的可见性循环全部删除/改调统一实现；四类索引加 `findByKey(SymbolKey)`；旧 `find(name, currentModule)` 保留兼容包装。
- 统一 `typeId`（层序×声明序；`TypeIndex::id`、`MetaMerger::rec.index`、`AnnotEntry.index` 同源）；实现前核对 `kTypeTable[`/`types_[` 是否有按 id 下标访问（有则改按名字查）。
- builtin 伪模块 `builtin:interfaces`/`builtin:builtin`/`builtin:io`（固定序最前；`#Comparable` 可查）；`TypeIndex`/`MetaRegistry`/`DeclIndex` 的 builtin 特判删除。
- C1：`main.cpp:470/474/478/488/500/510` 的 `modulesInternal()` 遍历 → `orderedModules`；`CompilationDriver` 每轮展开后按路径排序+重分层；CT 索引 `addModule` 按确定序。

**测试**：`test/compile_time/test_visibility.cpp`（传递 `#fun/#type` 不可见、直接 import pub 可见；`#const` 同；同名 pub ambiguous 保留）；`test/compile_time/test_type_id.cpp`（与运行期 `TypeInfo.index` 一致；`#Comparable`）；`test/metadata` 的 visible/typeId 单测；若干既有 CT 测试按新语义更新（传递可见变红是预期）。
**验收**：全量 `aura_tests`（更新断言）；`used 1..6`；md5 差异逐条（CT 输出/元数据表顺序可能变化）。
**风险**：可见性语义变化会打破依赖传递可见的旧测试——按裁定 ② 改新语义；如发现与 README 冲突停手回报。

---

## 批 8（P4-2）：`#mod` 限定名（A11）+ C2 + D1 收尾

**目标**：支持 `#mod.T{}` / `#mod.f()`；`by #f` 后置；D1 收尾。

**改动**：
- AST：`MetaConstructExpr` 增 `std::vector<std::string> qualifier;`（`MetaValueRefExpr` 不改）；`MetaValueRef` 的调用/类型实参形态在求值期解释。
- Parser：`ExprParser.cpp` 的 `#` 分支增加 `Identifier (Dot Identifier)+` 后随 `{`（或 `<...>{`，复用 `lookaheadTypeArgsBeforeRecord`）的前瞻 → `MetaConstructExpr`；**`DeclParser.cpp` 的 `parseMountPrefixes` 同样处理该形状**（否则 `#mod.T{...}` 作为挂载前缀仍报错）；import 可出现在任意位置（`DeclParser.cpp:128/535/700-703`），Parser 不依赖 import 表。
- Evaluator/索引：按 plan §7.4.2 形状规则——`#base.member(...)`：内建 `reflect` 优先 → 旧语义；用户模块别名/模块名 → 目标 `#fun`（`DeclIndex::findByKey` + 可见性）；缺失报错；否则旧行为。`#base.member{...}`：用户模块别名 → 目标类型/`#type`。`#reflect.type(#base.member)`：`MetaValueRefExpr` 或模块限定 `MetaMemberExpr` → 目标类型。裸 `#base.member` 仍 `#const` 字段访问；**`#mod.CONST` 不支持**。
- C2：`EvalPass::evaluateMountPredicates()` 从 `runMetadata` 尾移出；`runMetadata` 只 A+B；新增 `evaluatePredicatesForModule(modulePath)`；main 在全部模块 A+B 后按 `orderedModules` 调用。
- D1 残余：CT/`where`/`by` 谓词使用 `reportOrigin`（若有）；`SymbolSpeller::diagnostic` 拼写。

**测试**：`test/compile_time/test_visibility.cpp` 扩展（`#mod.T{}`/`#mod.f()`/`#reflect.type(#mod.T)`/import 在后/`#const CFG` 字段回归/`as reflect` 不劫持内建）；探针 8；`by #f` 后置专项；`#reflect.type` 旧语义回归。
**验收**：全量 `aura_tests`；探针；`used 1..6`；md5 差异逐条（CT 行为变化）。
**注意（P1-6）**：`#mod.f(...)` 的 `#CFG.priority(...)` 形状旧语义本就不存在（探针 r3case），不存在同名歧义；不写歧义诊断。

---

## 批 9（P5-1）：CodeGen 拆分 S1–S2（纯结构）

**目标**：把 `CodeGenerator` 的数据与类型从 `CodeGen.h` 搬出，零行为。

**改动**：
- 新增 `src/CodeGen/CgTypes.h`（`CompileUnit`/`CodeGenConfig`/`CodeGenImport`/`CoroDecision`/`PendingMethod`/`TypeMapEntry`/`MetadataSink`/`GenerateOptions`；`FunctionGenContext`/`ReturnGenCtx`/`ClosureProps`/`ClosureExprResult`/`AdapterName`/`ClosureGenSpec`/`ClosureCaptureInfo`/`ClosureGenericInfo`/`ErasedWrapSpec`/`ErasedCallArg`/`FutureBlockFrame` 等嵌套类型迁入）。
- `CgGuards.h`：`IterVarGuard`/`CgNameScopeGuard`/`DeclWhereScope`/`FrameIdGuard`（改为持 `CgContext&`）；`CgWalkers.h` 取消（N3 已搬）。
- `CgState.h`：六组状态（`CgOutputState`/`CgModuleState`/`CgTypeState`/`CgSymbolState`/`CgFuncState`/`CgNameState`）；字段按 plan §6.3 全量归属；`CgContext.h`（`diag` + 六组 state；本批暂不指针化子系统）。
- `CodeGenerator` 字段 → `C._` 前缀（机械改名 + 编译纠错）；成员函数位置不变；`CodeGenerator::Impl` 暂不引入（批 10）。
- `declaredReturnOnlyGenerics_` 只留 `CgFuncState`；`cgNameScopes_`/`cgNameSeq_` 只留 `CgNameState`。

**验收**：build；全量 `aura_tests` 同数；md5 0 漂移；S1（类型搬移）与 S2（状态分组）可分成两个 commit（S1 再 build/测一次）。

---

## 批 10（P5-2）：CodeGen 拆分 S3（子系统 + Impl 门面）

**目标**：把成员函数搬进 5 个子系统 + `CgContext` 指针化 + `CodeGenerator::Impl`；零行为。

**步骤（每步 build + 单测，可回退）**：
1. `CgNameScopes`（`CgNameScope.cpp` 的方法改名）+ `CgTypeSystem`（`TypeMap.cpp`/`UnionBoxing.cpp`/`DeclTParams.cpp` 的方法改名）；`CgContext` 加子系统指针；`Impl` 构造体接线。
2. `CgExprEmitter`（Expr* 全文件）；跨子系统调用改 `C.types->`/`C.stmts->` 等。
3. `CgStmtEmitter`（Stmt* 全文件）。
4. `CgDeclEmitter`（Decl* 全文件）+ `CgPipeline.cpp`（`generate()` 编排，原 `CodeGen.cpp` 入口）。
5. `CodeGenerator` 变薄门面：`CodeGen.h` 只留公开 API（`generate`、`closureBodyIsCoro`、`errors`、`safeName`、`escapeStringLiteral`、`setThrowSiteModuleIdx`）+ `std::unique_ptr<Impl>`；`Impl`/move/dtor 定义在 `CgImpl.cpp`（完整类型所在 TU）；旧 `CodeGen.cpp` 删/分子系统。
- **不设 `CgMetaEmitter`**（MetaCollect/MetaEmit 保持自由函数）。
- 注意：RAII 守卫全部改持 `CgContext&`；`MetaEmit.cpp` 对 `CodeGenerator::safeName/escapeStringLiteral` 的转发保持可用；`safeName`/`escape` 实现在 `AuraNames`。
- 每搬一个类：build + `aura_tests`（阶段末全量）；md5 逐步保持 0 漂移。

**验收**：`aura_tests` 全量；`used 1..6`；md5 与批 9 一致（纯结构）；`CodeGenerator` 成员函数声明清单与迁移前一一对应（无遗漏；行号以批 0 冻结 HEAD 为基准）。

---

## 批 11（P5-3 + P6）：门面收尾与最终验收

**改动**：
- 删除 `generate` 的过渡重载与旧参数（`crossDefaults` 等已批 5 删；本批删任何剩余兼容转发）；`CodeGen.h` 门面定稿（预计 ~250 行以内）。
- 旧 `CodeGen.cpp` 残余清理；`CodeGen` 目录文件归位；无用的 include/注释整理（不动语义）。
- 全量回归：`aura_tests`（全部）、`used 1..6`、md5、确定性两次构建（同输入产物逐字节一致）、并发压力探针。
- 文档：若可见性/默认值语义影响用户文档 → 更新 READMEs（12/17 等）；更新 feature-24/plan 状态；GitHub #78 保持同步（若 issue 正文需更新）。
- 提交：路径限定，不扫主人文件。

**最终验收清单**：
- [ ] 31 项缺口逐项通过（plan §8 对照）；N1–N4 闭环。
- [ ] `aura_tests` 全量通过；`used 1..6`；`test.aura` md5 不变；md5 0 新漂移（除已记录的预期差异）。
- [ ] 多文件探针 1–13 全部通过（含 `#mod`、重复 impl、闭包默认值、并发/确定性）。
- [ ] `CodeGenerator` 拆分后 6 子系统 + pimpl 门面；旧 `ModuleExports`/旧表 grep 0 命中。
- [ ] 每批的 commit 在 `bug-fix`（或主人定的分支）可独立回退。

---

## 附：批次 vs plan 阶段对照（给主人核对）

| 批次 | plan 阶段 | 说明 |
| :-: | :-: | :-- |
| 0 | P0 | 基线冻结（N1/N2） |
| 1 | P1 | Metadata 地基 + N3 |
| 2 | P2-1 | 影子 summary 生产 |
| 3 | P2-2 | Sema 切换（含 A7/A8/A14 身份，plan §4.2） |
| 4 | P2-3 | CodeGen 切换（过渡派生） |
| 5 | P3-1 | 消费新事实 |
| 6 | P3-2 | 删除收口 |
| 7 | P4-1 | CT 统一（除 `#mod`） |
| 8 | P4-2 | `#mod` + C2 + D1 收尾 |
| 9 | P5-1 | CodeGen S1–S2 |
| 10 | P5-2 | CodeGen S3 |
| 11 | P5-3 + P6 | 门面收尾 + 最终验收 |

> **与 plan §9 的两点重排**：① plan §9 把 A7/A8/A14 列在 P4，本文件随 §4.2 的 Sema 迁移提前到批 3（避免字符串键改两遍）；② P2/P3/P4/P5 各拆成 2–3 批，行为变化不变。

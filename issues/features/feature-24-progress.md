# feature-24 进度锚点（feature-24 跨模块元数据统一 + CodeGenerator 拆分）

> 断点续传唯一权威。更新于 2026-12-20（Lead）。分支 `bug-fix`（主人裁定：不开本地分支）。
> 计划：`plan/cross-module-metadata-refactor-plan.md`；实施批次：`change.md`。

## 1. 状态总览

| 批 | 名称 | 状态 | 提交 | 复验 |
| :-: | :-- | :-- | :-- | :-- |
| 0 | 基线冻结（N1 三文件提交 + 重建三套构建） | ✅ | `7334873` | aura_tests 2173/2173/0；md5 pass=4 fail=18 |
| 1 | Metadata 地基 + N3 | ✅ | `49c3d70` | 2196/2196/0；used 6/6；md5 无新漂移 |
| 2 | Summary 影子生产（Builder/CoroAnalysis/TypeFacts + main publish） | ✅ | `b08825c` | 2207/2207/0；used 6/6；md5 无新漂移 |
| 3 | Sema 换 Context + 身份键 + A15/D1 + 默认值/重复 impl | ✅ | `a33391b` | 2243/2243/0（旧 2207 断言 0 删除，+36）；used 6/6；md5 无新漂移；src/CodeGen diff 空 |
| 3.5 | 主人裁定落实：限定 where 接口名 + 导入泛型构造器物化 + A15 尽力模式 + hint 英文（另 `79ebe06` 测试链接路径） | ✅ | `432f588` | 2259/2259/0（+16，既有断言 0 改）；used 6/6；md5 pass=4 fail=18 无新漂移；CodeGen 仅 3 文件（①② 所需） |
| 3.6 | 主人点名：泛型 where-bound 接口方法返回类型推断（`return v.area()`） | ✅ | `555a284` | 2267/2267/0（+8，既有断言 0 改）；used 6/6；md5 pass=4 fail=18 无新漂移；CodeGen diff 空 |
| 4 | CodeGen 换 summary（过渡派生：CgModuleEnv + GenerateOptions + module_graph 统一驱动） | ✅ | `82316c8` | 2267/2267/0；used 6/6；非注释 exports 命中 0；旧产物字节对照 7 文件 identical（新基线 = 本状态，见 §2） |
| 5 | 消费新事实 A1–A6/B6–B8 + `#Io{ sync = true }` 函数级 io 同步 | ✅ | `0ab5763` | `aura_tests` 2284/2284/0（2267+17：CodeGenIoSync 9、CodeGenCrossModule 8）；used 6/6；探针 A/B 1–9 通过；`#Io` CLI 单/多文件冒烟通过；非注释 exports 0 |
| 6 | 删除收口（ModuleExports/旧表/API） | ✅ | `c5171d4` | `aura_tests` 2284/2284/0；used 6/6；example 全量 17 产物 A/B 与 c0e7823 逐字节一致；旧标识活跃代码 0 命中（仅注释） |
| 7 | CT 统一（可见性/身份/编号/builtin/确定序） | ✅ | `36d452a` | `aura_tests` 2296/2296/0（+12）；used 6/6；test.aura md5 未变；example 全量 23 产物 A/B：5 同/18 异，差异仅 TypeInfo 末列 index/容器 0u（非 TypeInfo=0）；重复编译 18/18 一致 |
| 8 | `#mod` 限定名 + C2 + D1 收尾 | ✅ | `a4542af` | `aura_tests` 2305/2305/0（+9：`test_mod_qualifier.cpp`）；used 6/6；test.aura md5 未变；example 全量 23 产物 A/B 与批 7 逐字节一致（23/23）；CLI `#lib.double(21)`/`#lib.T{...}`/`#reflect.type(#lib.T)`/`#const D = #lib.double(21)`/r2case2 均通过；既有断言改动 0 条（仅 11 文件 driver 补谓词后置调用） |
| 9 | CodeGen 拆分 S1–S2 | ✅ | `50fc2e4` | `aura_tests` 2305/2305/0（未增用例）；used 6/6；test.aura md5 未变；example 全量 23 产物 A/B 与批 8 逐字节一致（**23/23，零漂移**）；三套构建 no work；纯结构（CgTypes/CgGuards/CgState/CgContext + 字段迁入 `C.`） |
| 10-A | CodeGen 拆分 S3 前半：5 子系统类化 | ✅ | `ec778b1` | `aura_tests` 2305/2305/0；used 6/6；test.aura md5 未变；example 全量 23 产物 A/B 与批 9 逐字节一致（23/23 零漂移）；三套构建 no work；纯结构（CgTypeSystem 41/CgNameScopes 5/CgDeclEmitter 36/CgStmtEmitter 48/CgExprEmitter 83 定义；CgContext 子系统指针 + 输出辅助；无 Impl） |
| 10-B | CodeGen 拆分 S3 后半：Impl 门面 + 清理 | ✅ | `772561e` | `aura_tests` 2305/2305/0；used 6/6；test.aura md5 未变；example 全量 23 产物 A/B 与批 10-A 逐字节一致（23/23 零漂移）；三套构建 no work；CodeGen.h 86 行薄门面 + `unique_ptr<Impl>` + `CgImpl`/`CgPipeline`；`CodeGen.cpp` 已删 |
| 11 | S4 残余清理（CoroDecide 归位 + include/注释）+ 探针/确定性/并发/31 项对照 | ✅ | `106ae7d` | `aura_tests` 2305/2305/0；used 6/6；test.aura md5 未变；example 23 产物 A/B 与批 10-B 逐字节一致；确定性两次构建 23/23；并发 8 进程×3 轮通过；探针 1–12 + 8b 完成（**p5 ⚠️ → 11-FIX**）；31 项对照 31✅（A7/A8 需按 11-FIX 回填） |
| 11-FIX | A7/A8 遗漏：非别名 import + 本模块同名类型身份（探针 p5） | ⏳ 进行中 | — | 已派 `f24-b7-impl`（简报 `scripts/f24_b11_fix_p5_brief.md`）；根因：`TypeProjector::projectInPlace` 非别名 import 不限定 canonicalName/declModule/interface.name → importer 本地同名遮蔽时身份丢失 |
| 11-验收 | 31 项对照回填 + 最终验收与文档收尾 | ⏳ | — | — |

> 注：表中 md5 列为旧基线历史记录；2026-12-18 起旧 md5 基线已由主人删除，按当时 HEAD 状态为基线（批 4 `82316c8`；批 5 后为 `0ab5763`，见 §2）。

## 2. 基线与环境（Lead 实测）

- 构建：`cmake --build build`、`cmake --build test/build`。
  - 测试驱动的 `buildAndRun` 已于 `79ebe06` 统一链接 `build/runtime/libaura_rt.a`（与 main.cpp 一致）；改 `runtime/` 后只需 `cmake --build build`（root 会重建 runtime）。批 0 的 14 假红根因（旧 `runtime/build/libaura_rt.a`）不再复现。
- 运行：`PATH` 前置 `/c/msys64/ucrt64/bin`，`TEMP=TMP=D:/you/Aura/scripts/_tmp`，`./test/build/aura_tests.exe`。
- **md5 基线（2026-12-18 主人裁定更新）**：旧的 md5 产物基线已由主人删除（体积过大；历史 `pass=4 fail=18` 不再作为验收闸门）。**以当前 HEAD 状态为新基线**：现 HEAD `106ae7d`（批 11 清理；批 10-B 基线 `772561e`、批 10-A `ec778b1`、批 9 `50fc2e4`、批 8 `a4542af`、批 7 `36d452a`）；`aura_tests` 2305/2305/0；`used 1..6` 6/6；`example/test.aura` md5 保持 `5f1760a5a360f4139d176434775abddd`。后续批验收 = 既有全量单测不红 + used 6/6 + 新增探针/断言；需要行为 A/B 时用 `git worktree` 在对应基线 HEAD（批 4 为 `82316c8`、批 5 为 `0ab5763`、批 6 为 `c5171d4`、批 7 为 `36d452a`、批 8 为 `a4542af`）临时重建旧编译器，不落大体积产物基线。
- `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd`（禁止改变）。
- used 1..6：`powershell -ExecutionPolicy Bypass -File scripts/f15_used_regression.ps1` → 6/6（批 4 实测 OK）。
- 基线记录：`scripts/feature24_baseline.md`（含 2026-12-18 新基线段）；批测试输出：`scripts/_tmp/feature24_batch{0,1,2,3,35,36,4}_tests.txt`（历史 md5 记录仅作历史，旧基线已弃用）。

## 3. 已锁定契约

- 新元数据层（`src/Metadata/`，批 1/2 已建）：
  - `SymbolKey{modulePath,name}` 唯一身份；`ModuleSummary` 事实（`methodsByReceiver` 静态索引，`finalizeIndexes()` 一次建成；P0-1 `decl`/`ifaceDefaultDecl` 两指针）；`CrossModuleContext`（buildDecls/publish/resolve/resolveTypeName/visible/visibleMethod/cppName/adapterOwner/findImplConflicts/typeId/sourceOf）；`ModuleView` 固定视角；`AuraNames`。
  - `typeId`：publish 后按 entries 顺序 + types 字典序重建，从 1 起，0=未知。
  - builder 收尾顺序：填事实 → `finalizeIndexes()` → `CoroAnalysis::run` → 发布（Lead 已接受批 2 偏差）。
- 批 2 保持旧管线：`ModuleExports`/`importExports`/`extractExports`/`CodeGenImport.exports`/`crossDefaults` 全部保留；main 只对无错模块 buildSummary+publish；summary 在主线程按层任务序构建。
- 批 3 约定（实施中）：本地键直接 `{modulePath_, name}`（Sema 期间本模块未发布）；内置接口统一 `{"builtin:interfaces", name}`；`recordImplIfaces_` → `map<SymbolKey, vector<ImplRef>>`；`importedMethods_` → `map<SymbolKey, vector<MethodSig>>`；`importedImplKeys_` → `set<SymbolKey>`；`extractExports` 保留并转回旧字符串形状给旧 CodeGen；裁定 ① 文案 `'X' is imported from both 'a' and 'b' in the same scope`；A15 下游 Skipped 每模块一条诊断；重复 impl `duplicate impl of '<iface>' for '<record>'`。
- 分支/提交：`bug-fix` 串联；每批路径限定提交，不扫主人文件（`AGENTS.md`/`Res.md`/`change.md`/`out.md`/`newIssue.txt`/`issues/bugs/bug-218...md`/staged `gh_issue_sync.py` 重命名）。
- **批 4 契约（批 5 起消费，必读）**：
  - CodeGen 唯一事实源 = `xmod` 的 self/dep `ModuleSummary`：`generate(program, GenerateOptions)`（`src/CodeGen/CodeGen.h:237`、`CodeGen.cpp:491`）入口校验 `opts.xmod` 与 self summary（缺则内部错误、返回空 `CompileUnit`）；旧 9 参重载（`CodeGen.h:223`）保留并转 Options，但 `xmod=nullptr` ⇒ 报错（仓库内调用点已全部迁移；批 5/6 删重载）。
  - `GenerateOptions`（`CodeGen.h:2214`）：`moduleName/imports/nsName/config/sourcePath/metaCollector/xmod` + 过渡字段 `crossDefaults`/`crossModuleParamSemTypes`/`selfPath`（`selfPath` = xmod self 键，空则回落 sourcePath；`crossDefaults`/`crossModuleParamSemTypes` 仍由 main/测试从 summary 构造传入、对应旧表行 20）。批 5 删过渡字段。
  - `CgModuleEnv`（`src/CodeGen/CgModuleEnv.{h,cpp}`）：查询门面转发 `ModuleView`；`initFromSummary(const ModuleView&, CodeGenerator&)`（`CgModuleEnv.cpp:160`）是旧表 1–19 的**唯一派生点**（清空并重建，键格式沿用旧口径），调用点 `CodeGen.cpp:788`（第一遍注册之后、`pendingMethods_` 之前）；`ioSync_==true` 时 `CodeGen.cpp:795` 用旧 `decideCoro` 固定点重算 `coroutineFunctions_`（仅 `CodeGenConfig` 测试旋钮；生产 ioSync 恒 false，严格用 summary）。
  - `CgTypes.h` 承接 `MetadataSink`/`NullMetadata`；`CodeGenImport` 删 `exports`（`CodeGen.h:132`）；`collectImportedImpls/ImportedImplAdapters/ImportedFnIfaceParams/ImportedMethodIfaceParams` 已删；`src/CodeGen` 非注释 `exports` 命中 0。
  - 测试统一驱动：`test/framework/module_graph.h`（`initXmodForModules:31` / `analyzeModuleGraph:80` / `ModuleGraph` / `makeCgImports` / `fillCrossModuleDefaultsFromSummary` / `compileModuleGraph:337` / `generateSingleFile:355`）；`test/framework/test_helpers.h` 的 `compileSource` 走 `generateSingleFile`。
  - 批 4 偏差/遗留（批 5 必看）：表 6/7 用 `ParamFact::typeAst`+`mapType`（非 `mapSemType`，保裸泛型拼写）；表 9/10 本地部分按 `typeAst` NamedType 旧判据（内置泛型接口 `Iterator`/`Comparable` 的 SemType 是 GenericSemType、`ifaceSpelling` 为空），导入行仍用 `ifaceSpelling`；内置接口方法表仍从 `BuiltinRegistry` 补（builtin 未进 summary，批 7 收敛）；行 19 `importedImplMethodIface_`/`importedImplAdapters_` 保留并派生；行 20 由 Options 传入；`ifaceMethodHasAdapterImpl` 的本地 AST 首分支仍在。
- 批 3.6 已修 `return v.area()` 泛型 where-bound 接口方法返回类型缺口（原批 3.5 遗留）：
  - `SemAnalyzer.h` 新增 `currentDeclWhere_`；`checkFunBody`/`checkMethodBody` 用 `ScopedValue<const WhereClause*>` RAII 设置/恢复（闭包体不重置 ⇒ 继承外层，与 CodeGen `DeclWhereScope` 同语义）。
  - `inferMethodCall` 末尾：接收者未绑定 `GenericSemType`（resolvedName 空、不在 BuiltinRegistry）且 `currentDeclWhere_` 非空 ⇒ 按 `items` 顺序找 `target == T` 的 bound（Impl / Pack 递归），用 `resolveNamedType(b.name)` 找接口方法；接口形参按 `symtab_.lookupGlobal(hitBound->name)->typeParams` + `implArgs` 代入；`checkThrowsContext` + 实参期望推断/`isAssignable` 校验（同接口分支文案）+ record 字面量期望传播 + 返回 clone/代入/`attachWhere`；未命中任何界仍走原兜底（不新增诊断）。
  - 边界：`inferMethodCallOnVariant`（联合接收者）未接本逻辑；接口方法自由泛型（接口 typeParams 之外的泛型）保持现有行为未扩。
  - 测试：Sema `WhereBoundMethod*` +7；CodeGen `WhereBoundInterfaceMethodReturnRuns` +1（单独 `--cpp` 须给文件路径）。
  - 实证：aura_tests 2267/2267/0；used 6/6；md5 pass=4 fail=18；探针 `scripts/_tmp/lead_b36_probe/`。
- 批 3.5 新约定（后续批次须知）：
  - `where { T impl lib.Shape }`：Parser `parseBound` 接受 `Identifier(.Identifier)*`（自 impl 与普通 impl 两处）；Sema `isInterfaceName` 走 `resolveTypeKey` 身份；CodeGen 用 `adapterRefIfaceBare` 把 bound 名归一为裸名（`adapterRefNeededIfaces_`/`adapterRefIfaceEmitted_`/`ifaceMethodHasAdapterImpl`/`emitIfaceAdapterRefTrait`/`ExprMethodCall` 调用点）。
  - 泛型构造器物化：`materializeCtorRecordType`（canonicalName 补 `<...>`）+ `expectedIsCtorRecordInstance`；本地/非别名/别名导入共用；`inferMethodCall` 增 `expected` 形参（仅 import 命名空间 TypeAlias ctor 分支消费）；`let b = Box(7)`（本地/导入无标注）现在生成显式 `Box<int32_t>*`。
  - A15 = **尽力模式**：只有直接依赖 Failed/Skipped 的模块跳过（一条 `dependency '<x>' failed to analyze`），其它模块照常 Sema；不再全局层短路；任何错误在 Sema 后 return 1 不进 CodeGen。
  - 导出默认值 hint 英文：`cross-module default values cannot reference names local to the declaring module; pass the argument explicitly at the call site`。
  - ~~已知既有缺口：泛型 `T` + `where { T impl I }` 的接口方法返回类型不解析~~ → **批 3.6（`555a284`）已修**。
- 批 3 约定（仍有效）：本地键 `{modulePath_, name}`；内置接口键 `{"builtin:interfaces", name}`；`ImplRef` 在 `SemAnalyzer.h:48`；`Symbol::ctorWhere`；`importExports` 已从 src/test 代码删除；`extractExports` 保留给旧 CodeGen。
- `scripts/` 为忽略目录（基线/brief/测试输出/worker notes 留档）。

- **批 5 契约（2026-12-18，`0ab5763`）**：
  - io 同步：`#Io{ sync = true }` 是**函数级**普通 `#type` 元数据（`builtins/io.aurai` 声明 `#type Io #where { fun, method } = { sync: bool = false }`），挂在 `fun`/`method` 声明前。解析器通用放行关键字字段名（`sync` 是 `TokType::Sync`）；`BuiltinRegistry` 克隆保存内置 `.aurai` `#type`（`Io`），`MetaRegistry::find` 在用户无同名 `#type` 时回退；Sema `checkMetaMounts` 以「与内置 Io MetaTypeDecl 同一指针」识别并写 `ioSyncDecls_` → builder 填 `CallableFact::ioSync` → `CoroAnalysis::run(self, program, ctx)` 按函数 fact（去模块级 ioSync 参数）→ CodeGen `IoSyncScope` 在 `genFunDecl`/`genMethodDecl` 按 fact 设置 `ioSync_`（基础 false）；**后续阶段不读挂载表**。`CodeGenConfig::ioSync`/`setConfig`/`SemAnalyzer::ioSync_`/`getIoSync` 已删；`CodeGen.cpp` 的 ioSync/`decideCoro` 固定点整块删除；`DeclGen.cpp` 接口默认方法协程改 `env_.isCoroutineMethod`；`ifaceNameForMethod` 删；`decideCoro` 3 重载保留但无调用点（批 6 删）。
  - 消费点切换：`importedImplMethodIface_`/`importedImplAdapters_`、`crossDefaults_`/`crossModuleParamSemTypes_` 与 `GenerateOptions` 两字段已删；`CgModuleEnv` 新增 `defaultsOfCtor`/`paramCppTypesOf`/`methodParamCppTypes`/`ctorParamCppTypes`/`funcParamCppTypes`/`ifaceParamsOf`/`methodIfaceParams`/`funcIfaceParams`/`adapterRef`/`implTypeArgsOf`；`adapterRef` 封装 record/iface 解析 + 内置接口键 `builtin:interfaces` + `adapterOwner`/`adapterCppName`（`wantImpl` 拼 `::methodImpl`）；`ModuleSummaryBuilder::resolveTypeKey` 加内置接口回退（Stringer/Comparable/Iterator）。
  - 测试驱动：`compileSource` 改「先 `initSingleFileXmod`+`setCrossModule` 再 analyze」（Sema modulePath_ 与 xmod self 键 `<single>` 一致）；新增 `generateSingleFileInXmod`、`compileSourceWithMeta`（完整元数据管线，模块键 `<meta-test>`）；`fillCrossModuleDefaultsFromSummary` 删。测试数 2267 → **2284**（+17：`test/codegen/test_codegen_io_sync.cpp` 9、`test_codegen_cross_module_family.cpp` +8；`test_codegen_b6.cpp` 两 ioSync 用例改 `#Io{ sync = true }` 源 + `compileSourceWithMeta`）。
  - 偏差：`CoroAnalysis.h` 既有未提交 `class SemType`→`struct SemType` 小改随本批一并提交；`src/Metadata/CrossModuleContext.*`/`TypeFacts.cpp` 既有小改仍未提交；`ModuleView.cpp` 仅注释；`IoSyncScope`/`isImportedValueLikeTypeName` 为新增辅助；`ModuleSummaryBuilder` 内置接口键为 A2/A5 必需修正。
  - 验收（Lead 独立复跑 2026-12-18）：`cmake --build build`/`test/build` no work；`aura_tests` **2284/2284/0** rc=0；`used 1..6` **6/6**；探针记录 `scripts/_tmp/feature24_batch5_probes.txt`（A1–A5/B6/B7 旧错新过、B6 ODR 既有仅产物断言）；Lead 复跑 `io_sync.aura`（输出 sync/async/3）与多文件 p9（输出 A/1）；`src/CodeGen` 非注释 `exports`=0；`example/test.aura` md5 未变。

- **批 6 契约（2026-12-19，`c5171d4`）**：
  - 删除：`ModuleExports`/`FuncExport`/`ModuleInfo::exports`/`src/Sema/ImplRec.h`（整文件）、`extractExports`/`buildFuncExport`/`cloneMethodSig`、main 写入点；`CrossModuleDefaults`/`CrossModuleParamSemTypes`、旧 9 参 `generate` 重载（`GenerateOptions` 唯一签名，`selfPath` 保留）；`CoroDecision` + `decideCoro` 3 重载 + `legacyCoroLookup`；CodeGen 17 张旧表（含 `coroutineFunctions_`）。
  - 9 个旧辅助迁入 `CgModuleEnv` 并改名（旧名已删）：`bareSymbolNs`/`bareCtorNs`/`bareTypeCppName`/`recordNsOf`/`recordClassName`/`enumNsOf`/`enumShellName`/`implAdapterFullName`/`adapterNameFor`；本地生成期状态经 friend 读 `cg_`；`AdapterName` 移到 `CgModuleEnv`。
  - 6 张有读者旧表改按需派生查询（不存表）：`isImportedEnumSpelling`（旧 importedEnumNames_）、`hasLocalRecordMethod`（旧 recordMethods_）、`localRecordHasImpl`（旧 recordMethodIface_）、`adapterImplDeclaredFor`（旧 adapterImplDeclared_）、`localFuncThrows`/`localMethodThrows`（旧 fnThrows_，`optional<bool>`，miss 仍按可抛）、`implEntries()`/`implEntryExists()`（旧 interfaceImplementations_，按旧 map 序/键拼写/覆盖语义）；`initFromSummary` 只剩视角绑定 + `declaredFunNames_`。
  - 测试：`ShadowCompareWithExtractExports` → `SummaryCoreFieldInvariants`（纯 summary 断言，用例数不变）；`test_sema_builtin_concrete_type.cpp` 的 `exportsOf` → `summaryOf`（setCrossModule+buildSummary 读 `TypeFact::type`）；`NoPubModuleExportsEverything` → `NoPubExportsEverything`；当前 2284 用例。保留 `closureBodyIsCoro`、`GenerateOptions::selfPath`、`ioSync_` 与生成期表（`declaredFunNames_`/`fnCallbackParams_`/`methodCallbackParams_`/`declaredFunRetTypes_`/`declaredMethodRetTypes_`/`allIfaces_`/`pendingMethods_`）。
  - 验收（Lead 独立复跑 2026-12-19）：`cmake --build build`/`test/build` no work；`aura_tests` **2284/2284/0** rc=0；`used 1..6` **6/6**；`example/test.aura` md5 未变；example 全量 **17 产物** 旧 HEAD `c0e7823` worktree vs 当前 C++ 逐字节一致（`scripts/_tmp/b6_ab/`）；`src/`+`test/` 旧标识仅注释行命中；`git status` 仅 `?? HANDOFF.md`。

- **批 7 契约（2026-12-19，`36d452a`）**：
  - `DeclSymbols`（`src/Metadata/DeclSymbols.h/.cpp`）：`DeclKind` 9 值 / `DeclSymbol{key,kind,isPublic,decl,origin}` / `collectDeclSymbols(id, Program&)` + `collectDeclSymbolsFromDecls`；`ModuleEntry::decls`；main 单/多文件、ExpandConst 每轮临时视图、测试 helper 均填 decls。
  - 统一可见性：`CrossModuleContext::visible(from,key,comptime=true)` = 本模块全部 ∪ 直接 import 的 public DeclSymbol（传递依赖不可见；runtime 语义 `comptime=false`/`visibleMethod` 保留）；`visibleDecls`/`resolveAll` 按 entries 序×声明序；`DeclIndex`/`MetaRegistry`/`TypeIndex` 增 `setContext`，`find` 走统一可见性（无 ctx 返回 nullptr + amb=false，**无双轨**），加 `findByKey`/`findMethodByKey`；旧扫描循环与 `MetaRegistry::auraiMetaType` 回退删除。`ExpandConst` 第三遍改用当轮 working AST/imports 的临时 context 走 `visibleDecls({CtConst}, true)`。
  - builtin 伪模块（`src/Metadata/BuiltinModules.h/.cpp`）：`builtin:interfaces`→`builtin:builtin`→`builtin:io` 固定序在前，decls+最小 summary；`interfaces`/`builtin` 全局可见，`io` 成员仅直接 import 内置 io 可见（`#Io` 需 `import io`；`#Comparable` 经 builtin:interfaces 可查）；`BuiltinRegistry` 保留 aurai 声明序列（接口/#type 复用同一对象指针）。
  - 统一 typeId：`CrossModuleContext::buildDecls` 单一分配点，**1 起连续**（builtin 固定序 → entries 序 → 声明序；Type/Enum/Interface/CtType）；`TypeIndex::id`、`MetaMerger::finalize(xmod)` 的 `MetaTypeRec.index`、`AnnotEntry.index`（type）、运行期 `TypeInfo.index` 同源；**kTypeTable 行下标 ≠ typeId**（`MetaMerger::typeIndex()` 仍是行号供 `&kTypeTable[row]`）；runtime `TypeInfo` 末位追加 `uint32_t index`（10→11 字段），`reflect.cpp` Entry::name/kind(indexKind==1) 改 `typeById` 按 `.index` 查行；全仓 `kTypeTable[`/`kTypeTable +` 核对清单见 worker notes §1。
  - C1：多文件 `topologicalLayersOn`/`orderedModules` 提到 CT 之前；xmod 在 driver.run 后、CT 前构建（单文件在 ExpandConst 后、CT 前）；CT 段 `modulesInternal()` 循环全改 `orderedModules`；C2/#mod/D1 残余未动（批 8）。
  - 测试：新增 `test/compile_time/test_visibility.cpp`、`test/compile_time/test_type_id.cpp`、`test/metadata/test_visibility_index.cpp`、`test/framework/ct_ctx.h`；既有断言更新（传递可见 fixture、`#Io` 源串加 `import io`、TypeInfo 夹具第 11 值、T42 Color 行 `6u`、rt `Entry{1u,1u}` 等，逐条见 worker notes §5）；用例 **2284 → 2296（+12）**。README 更新：`02-lexical.md`/`12-modules.md`/`17-compile-time.md`（编译期直接 import 可见性、`#Io` 需 `import io`）。
  - 验收（Lead 独立复跑 2026-12-19）：`cmake --build build`/`test/build`/`runtime/build` no work；`aura_tests` **2296/2296/0** rc=0；`used 1..6` **6/6**；`example/test.aura` md5 未变；A/B（旧 HEAD `c5171d4` worktree vs 当前，example 全量 18 源 → 23 产物：`test_import` 为目录）**5 同 / 18 异**，差异仅 TypeInfo 末列 `index` 与容器占位 `0u`（非 TypeInfo=0）；同输入重复编译 18/18 一致；`main.cpp` 无活跃 `modulesInternal()`；空 ctx 不回落旧扫描。

- **批 8 契约（2026-12-19，`a4542af`）**：
  - `#mod` 限定名（A11）：`MetaConstructExpr` 增 `qualifier`（末段 `typeName`；clone/ASTPrinter/AstWalk 同步）；Parser 共用 `Parser::lookaheadQualifiedMetaConstruct`（`ExprParser.cpp` 表达式位 + `DeclParser.cpp::parseMountPrefixes` 声明位；`{` 形态沿用 bug-157 语句头位置判据，`<...>{` 复用 `lookaheadTypeArgsBeforeRecord`）；形状分派：`#base.member(...)` → 目标模块 pub `#fun`（`DeclIndex::findByKey` + `visible`），`#base.member{...}`/`<...>{...}` → 目标模块 pub `#type` 构造，`#reflect.type(#base.member)` → 目标类型；`#base.member` 裸成员与 `#mod.CONST` 仍旧语义/不支持；`#a.b.T{}` 多段报 `nested qualified compile-time types are not supported`；内建 `#reflect` 优先（`import ... as reflect` 不劫持）；import 在后可工作。
  - 解析单源：`CrossModuleContext::importedUserModulePath(from, base)`（用户模块边：alias 按声明序首个→非别名 moduleName）；`DeclIndex::context()`；`Evaluator`/`EvalPass` 经 `index_.context()` 取 ctx，不复制 import 表；`EvalPass::collectMounts` 对限定挂载前缀按同口径解析，`MountRecord::metaModulePath` 记 `#type` 来源模块。
  - 新诊断文案（测试锁定）：`module '<base>' is not imported`、`module '<base>' has no exported compile-time function '<member>'`、`module '<base>' has no exported compile-time type '<spelled>'`、`'<spelled>' is not a compile-time constructible type`、`unknown type '#<spelled>'`、`compile-time type '<spelled>' cannot be used in runtime code`。
  - C2：`EvalPass::runMetadata` 只 A+B；新增 `EvalPass::evaluatePredicatesForModule(modulePath)`（`ensureEvaluator`，只求 `rec.modulePath==modulePath`，结果仍只写 `byResults`）；`EvalPass::run()` 组合入口补调谓词保持 A+B+谓词+C；main 单文件在 `runMetadata` 后、多文件在全模块 A+B 后、AnnotatePass 前按 `orderedModules` 逐模块调用；测试 driver（11 文件）补一步。
  - D1 残余：`SemAnalyzer` 增 `errorOriginModule_`/`ErrorOriginScope`，`error(...)` 在该 scope 下走 `reportOrigin`；`evaluateWhere/checkCallArgs/evaluateBound/callTypePredicate` 增 `whereModule/predModule`（`Symbol::originModule` 由 `ImportProjection` 从 fact origin 填）；`MetaMountChecker` 跨模块 `#type` where/字段类型来源归属；`#const`/decl 反射实参等仍按原路径。**未覆盖来源**（worker 记录）：导入 impl 的 `ImplRef::implDecl::implTypeArgs`、`InterfaceSemType::MethodSig::where`/`FuncSemType::where`（无来源模块字段）、`checkBound` 的 `byResults` 错误仍归挂载点；其余归批 8 已改点（见 worker notes）。
  - 测试：新增 `test/compile_time/test_mod_qualifier.cpp`（9 用例：Parser 形状/限定求值/import 在后/as reflect/挂载前缀/负例/C2 单/多模块/D1 来源）；既有断言改动 **0 条**（仅 driver 补谓词调用；18 个旧 `by #f` 用例保持）。README `17-compile-time.md` 增 17.3.6 跨模块限定名。用例 **2296 → 2305（+9）**。
  - 验收（Lead 独立复跑 2026-12-19）：`cmake --build build`/`test/build`/`runtime/build` no work；`aura_tests` **2305/2305/0** rc=0；`used 1..6` **6/6**；`example/test.aura` md5 未变；example 全量 23 产物与批 7 逐字节一致（**23/23**）；worker 另跑 CLI 冒烟（`#lib.double(21)`→r=43、`#lib.T{}`→d=42/id=6、`#const D = #lib.double(21)`→d=42、r2case2→1）；`evaluateMountPredicates` 活跃代码 0、`main.cpp` `modulesInternal` 仅注释；`runtime/` 未改。

- **批 11 契约（2026-12-20，`106ae7d` 清理；行为零变化）**：
  - 清理：`CoroDecide.cpp`（仅剩 `CgExprEmitter::closureBodyIsCoro`）并入 `ExprClosure.cpp` 并删除 `CoroDecide.cpp`；`ExprGen.cpp` 去掉无用 `#include "CodeGen.h"`；`CgTypes.h` 的 `selfPath` 注释改为「保留字段 + 消费者」；未批量改函数内历史行号注记。
  - 门面核对：`CodeGen.h` 86 行；公开 API 与批 10-B 契约一致；无 `crossDefaults`/`crossModuleParamSemTypes`/旧 overload（grep 仅注释）；`selfPath` 消费者 = `CgPipeline.cpp:63-64`、`test/framework/module_graph.h:299,386`。
  - 验收（Lead 独立复跑 2026-12-20）：三套 build no work；`aura_tests` **2305/2305/0**；used 6/6；test.aura md5 未变；确定性两次构建（`scripts/_tmp/b11_lead_a`/`b11_lead_b`）与批 10-B 基线 **46/46 一致**（23×2）；example A/B 23/23；并发探针 8 进程×3 轮通过（worker 记录）；无 test/runtime/README 改动。
  - 探针/审计（worker，`scripts/f24_b11_probes.md`、`scripts/f24_b11_gap_audit.md`）：1–12 + 8b 逐项记录；通过项略。**⚠️ p5**：非别名 import + 本地同名 `Pt` + `mk_a()` 返回值的 `only_a()` 报 E013 `record type 'Pt' has no method 'only_a'` —— Lead 用旧基线 worktree `scripts/_tmp/b11_base`@`7334873` 复测：旧编译器 gen rc=0 但 g++ 失败（`cannot convert aura_mod_modA::Pt* to aura_mod_modB::Pt*` + `no member only_a`）⇒ **既有缺陷、非本 feature 回归，但属 A7/A8 应覆盖未覆盖**（plan §10.3 探针 5），移交 11-FIX。p10/p10b（F 家族链接 ODR，既有，测试注释已登记，只断产物）；p11_alias_call（本地同形也失败，既有函数类型别名变量调用缺陷）；p8_conflict（无歧义诊断，与批 8 形状分派/r2case2 一致）；p9_bad（拒绝 ✅，文案为旧 Phase 3 回退而非 `module 'a' is not imported`，符合 plan「应失败」）。
  - 31 项对照：worker 填表 31✅ / N1–N4 4/4 ✅（`scripts/f24_b11_gap_audit.md`）；**A7/A8 条目待 11-FIX 后回填**（本次 p5 证明其覆盖不完整）。README 检查：`17-compile-time.md:519/524/539` 仍写已删除的 `ModuleExports::*`（建议改 `ModuleSummary::TypeFact`/`ModuleSummary::impls`），`ARCHITECTURE.md:92/243/260/687` 仍列 `CoroDecide.cpp`，`src/AST/AstWalk.h:319-321` 注释指向 `CoroDecide.cpp`（已悬空）——待最终收尾处理（Lead 决定）。

- **批 10-B 契约（2026-12-20，`772561e`；纯结构，产物 md5 零漂移）**：
  - `CodeGen.h`（86 行）薄门面：公开 API = ctor/dtor/move ctor/move assign/copy deleted + `generate`/`closureBodyIsCoro`/`errors`/`escapeStringLiteral`/`safeName`/`setThrowSiteModuleIdx` + `static constexpr kSlotsPerModule=256`（`StmtControl.cpp` 仍引用）；私有仅 `struct Impl; std::unique_ptr<Impl> impl_;`；include 仅 `CgTypes.h` + `<cstdint>/<memory>/<string>/<vector>` + 3 前向声明。`errors()`/`setThrowSiteModuleIdx`/`closureBodyIsCoro` 均头内转声明、定义在 `CgImpl.cpp`。
  - 新 `CgImpl.h`：`struct CodeGenerator::Impl`（成员顺序 `CgContext C; CgModuleEnv env; CgTypeSystem typeSys; CgNameScopes nameScopes; CgDeclEmitter decls; CgStmtEmitter stmts; CgExprEmitter exprs;`，`generate` 声明）。
  - 新 `CgImpl.cpp`：`CodeGenerator` ctor（`make_unique<Impl>`）/dtor/move ctor+assign（`= default`，完整类型处）；公开 API 转发；`safeName`/`escapeStringLiteral` 静态转发（从 CodeGen.cpp/ExprGen.cpp 移来）；`Impl::Impl` 初始化列表 `C(d), env(), typeSys(C), ...` + 构造体接线 `C.env=&env; ...`；`Impl::~Impl()=default`。
  - 新 `CgPipeline.cpp`：`CodeGenerator::Impl::generate`（897 行）——原 `CodeGen.cpp:283-1142` 函数体逐字搬（唯一机械改 `env_.initFromSummary(moduleView, C)` → `env.initFromSummary(moduleView, C)`）；匿名命名空间 helper `ifaceSemTypeFromSummary`（原 CodeGen.cpp:252-281）随 `generate` 搬入。
  - 辅助定义归位：future 6 辅助 + `emitEntryFrame`/`emitAnonFrame`/`emitRootFrame`/`rootHandleDeclText` → `StmtGen.cpp`；g4/spawn 8 辅助 → `StmtSpawn.cpp`；`iifeScopeGuardStmt` → `ExprGen.cpp`；4 个类型名判定 → `TypeMap.cpp`；`fillVariantPayload`/`auraTypeNameOf`/`genDecl` → `DeclGen.cpp`；`CodeGen.cpp` 删除。`CgPipeline.cpp` 补 `BuiltinRegistry.h`/`SemType.h`/`MetaCollect.h`/`MetaEmit.h` 等 include；`DeclGen.cpp` 补 `<cstring>`。
  - 注释同步：`CgGuards.h` FrameIdGuard 实现→`CgContext.cpp`；`CgState.h` D3→终态；`CgContext.h` 持有者→`Impl`；`CgModuleEnv.h`/`CgTypeSystem.h`/`CgStmtEmitter.h`/`CodeGen.h` 旧注释改终态。`ExprGen.cpp` 仍保留 `#include "CodeGen.h"`（留批 11 清理）。
  - `GenerateOptions` 过渡字段检查：`crossDefaults`/`crossModuleParamSemTypes`/旧 generate 重载均已在前批删除（grep 仅注释）；`selfPath` 仍有真实消费者（`test/framework/module_graph.h`/`generateSingleFileInXmod`），保留。
  - 验收（Lead 独立复跑 2026-12-20）：三套 build no work；`aura_tests` **2305/2305/0** rc=0；`used 1..6` **6/6**；`example/test.aura` md5 未变；example 全量 23 产物与批 10-A 基线 `scripts/_tmp/b10a_lead_ab/new/` **逐字节一致（23/23，diff=0 missing=0）**（Lead 重跑到 `scripts/_tmp/b10b_lead_ab/new/`）；`CodeGen.cpp` 已删；`git diff` 仅 `src/CodeGen/`（13 改 + 3 新 + 1 删）；搬迁逐字核对：原 `CodeGen.cpp` 1553 行除 5 个签名/特殊行外全部行在新文件中逐行命中（缺 11 行=include/旧 ctor/转发，属预期）；`git status` 仅 `?? HANDOFF.md`。

- **批 10-A 契约（2026-12-20，`ec778b1`；纯结构，产物 md5 零漂移）**：
  - 5 个子系统类（新头 `CgTypeSystem.h`/`CgNameScopes.h`/`CgDeclEmitter.h`/`CgStmtEmitter.h`/`CgExprEmitter.h`，各持 `CgContext& C`，声明从 `CodeGen.h` 逐条搬入）：`CgTypeSystem`=TypeMap+UnionBoxing+DeclTParams+`isRecordMethodValue`/`isImportedIfaceViewTypeName`/`isImportedIfaceTypeName`/`isImportedValueLikeTypeName`（41 定义）；`CgNameScopes`=CgNameScope.cpp（5）；`CgDeclEmitter`=DeclGen/DeclFun/DeclEnum+`fillVariantPayload`/`auraTypeNameOf`/`genDecl`（36）；`CgStmtEmitter`=Stmt*+future/frame/spawn/`rootHandleDeclText` 辅助（48）；`CgExprEmitter`=Expr*+`closureBodyIsCoro`+`iifeScopeGuardStmt`（83）。`env_.`→`C.env->`；`xmod_`→`C.mod.xmod_`（`CgModuleState::xmod_`）；跨子系统调用 `C.<ptr>->method` / 静态 `Cg<Owner>::method`；未限定 `safeName(`/`escapeStringLiteral(`→`meta::AuraNames::...`（`CodeGenerator::` 静态转发保留）。
  - `CgContext`（`CgContext.h`）增 6 子系统指针（`env`/`typeSys`/`nameScopes`/`decls`/`stmts`/`exprs`，默认 nullptr）与输出/诊断辅助声明（`error`/`newline`/`indent`/`dedent`/`writeLine`/`flushHoistPrefix`/`flushClosureHeader`/`indentStr`）；实现与 `FrameIdGuard` 构造/析构搬到新 `CgContext.cpp`；调用点改 `C.<helper>`。
  - `CodeGenerator`（10-A 暂态，10-B 再收薄）：保留公开 API（ctor/`generate`/`closureBodyIsCoro`/`errors`/`escapeStringLiteral`/`safeName`/`setThrowSiteModuleIdx`）+ 成员 `CgContext C`、`CgModuleEnv env_`、5 子系统实例（`typeSys_`/`nameScopes_`/`decls_`/`stmts_`/`exprs_`，声明顺序 C→子系统）；ctor 体接线 `C.env=&env_; C.typeSys=&typeSys_; ...`；`closureBodyIsCoro` 转发 `C.exprs->closureBodyIsCoro(body)`；`kSlotsPerModule` 从 private 移 public（`CgStmtEmitter::genThrowStmt` 需用；值/语义不变）。
  - `CgModuleEnv` 去 `CodeGenerator` 依赖：`initFromSummary(const ModuleView&, CgContext& c)`；私有 `CodeGenerator* cg_`→`CgContext* C_`；`cg.C.`→`C_.`、`cg_->mapType`→`C_->typeSys->mapType`、`cg_->ifaceMethodHasAdapterImpl`→`C_->decls->ifaceMethodHasAdapterImpl`；`CodeGen.h` 的 `friend class CgModuleEnv` 已删。
  - 10-A 未做（留 10-B）：`std::unique_ptr<Impl>`/`CgImpl.h`/`CgPipeline.cpp`/删 `CodeGen.cpp`/辅助定义归位。CodeGen.cpp 仍含 `generate()` 与一批已改名为子系统成员的定义（future/frame/spawn/type-name/genDecl 等）。
  - 偏差：`CgState` 未加 plan 的 `view`/`self`/`env`（现存只有 `xmod_`，`env` 指针在 `CgContext`）；`CgContext` 额外承接输出/诊断辅助（plan 未指定其归属，Lead 裁定）；`CodeGen.h` 私有段 3 个跨行声明的私有方法 `collectClosureCaptures`/`analyzeClosureGenerics`/`decomposeFieldAccess` 补搬 `CgExprEmitter`；无定义的 `genFunctionPrologue`/`genFunctionEpilogue` 按其性质搬 `CgDeclEmitter` 未删。
  - 验收（Lead 独立复跑 2026-12-20）：`cmake --build build`/`test/build`/`runtime/build` no work；`aura_tests` **2305/2305/0** rc=0；`used 1..6` **6/6**；`example/test.aura` md5 未变；example 全量 23 产物与批 9 基线 `scripts/_tmp/b9_lead_ab/new/` **逐字节一致（23/23，diff=0 missing=0）**（Lead 重跑到 `scripts/_tmp/b10a_lead_ab/new/`）；`std::unique_ptr<Impl>`/`struct Impl` 0 命中；无 test/runtime/README/example 改动；`git status` 仅 `?? HANDOFF.md`。
  - 遗留注释：`CodeGen.h` 里「`env_` 与 `xmod_` 仍为本类直接成员」、`CgGuards.h` 里「FrameIdGuard 实现仍在 CodeGen.cpp」等旧注释待 10-B 清理。

- **批 9 契约（2026-12-19，`50fc2e4`；纯结构，产物 md5 零漂移）**：
  - S1 纯类型：`src/CodeGen/CgTypes.h` 现有 `MetadataSink`/`NullMetadata` 保留，新增 `PendingMethod`/`CompileUnit`/`CodeGenConfig`/`CodeGenImport`/`TypeMapEntry`/`GenerateOptions`（`selfPath` 保留）与 `ClosureProps`/`ClosureExprResult`/`ReturnGenCtx`/`FunctionGenContext`/`ClosureGenSpec`/`ClosureCaptureInfo`/`ClosureGenericInfo`/`ErasedWrapSpec`/`ErasedCallArg`/`FutureBlockFrame`；`CodeGen.h` 删除这些定义（out-of-line 返回类型去 `CodeGenerator::` 限定，机械必要）。
  - S1 守卫：新增 `src/CodeGen/CgGuards.h`，5 个守卫（`IterVarGuard`/`CgNameScopeGuard`/`DeclWhereScope`/`IoSyncScope`/`FrameIdGuard`）全部持 `CgContext&`；共享 helper `cgPushNameScope`/`cgPopNameScope`/`cgEmitRootFrame`（`CodeGenerator::push/popCgNameScope`、`emitRootFrame` 委托同实现）；`FrameIdGuard` 构造/析构仍在 `CodeGen.cpp`（限定名 `FrameIdGuard::`）。未建 `CgWalkers.h`（N3 已在 `AST/AstWalk.h`）。
  - S2 状态：新增 `CgState.h` 六组（`CgOutputState`/`CgModuleState`/`CgTypeState`/`CgSymbolState`/`CgFuncState`/`CgNameState`，共 92 字段）与 `CgContext.h`（`DiagnosticEngine& diag` + 六组，`explicit CgContext(DiagnosticEngine&)`）；`CodeGenerator` 增 `CgContext C;`（ctor `: C(diag)`），删 `diag_` 及全部已迁字段，成员方法访问机械改 `C.<group>.<field>`/`C.diag`（`CgModuleEnv.cpp` 的 `cg_->` 同规则）；成员函数声明/位置不变，**未引入 Impl、未指针化子系统、未拆 .cpp、未删 `CodeGen.cpp`、未重命名成员实现**。
  - 字段归属（D3）：`ioSync_`/`frameRoots_`/`metaCollector_`/`imports_`/`sourceFile_`/`nsName_`/`declaredFunNames_` 等 → `C.mod`；`declaredReturnOnlyGenerics_`/`throwSiteModuleIdx_`/`currentDeclWhere_`/`currentFrameId_`/`ioInScope_`/`futureBlockStack_` → `C.fn`；`cgNameScopes_`/`cgNameSeq_` 只在 `C.names`；`gcRootTypes_`/`pendingMethods_` 等 → `C.syms`/`C.types`；`env_`/`xmod_` 按 D3 仍为 `CodeGenerator` 直接成员（访问不变）；`kSlotsPerModule` 留类内 `static constexpr`；`savedU5Suffix_`/`declaredReturnOnlyGenerics_` 基线即无读写点，原样迁入。
  - 与 plan §6.3 差异：`CoroDecision`/`AdapterName`/旧表字段均已在前批删除（不重建）；`fnCtx`/`view`/`self` 当前代码不存在（不新增）；CgContext 本批不含子系统指针。
  - 验收（Lead 独立复跑 2026-12-19）：`cmake --build build`/`test/build`/`runtime/build` no work；`aura_tests` **2305/2305/0** rc=0（用例数未变、无断言改动）；`used 1..6` **6/6**；`example/test.aura` md5 未变；example 全量 23 产物与批 8 基线 `scripts/_tmp/b8_lead_ab/` **逐字节一致（23/23，diff=0 missing=0）**（Lead 用 `scripts/_tmp/b9_lead_ab/new/` 独立重跑，输入正斜杠绝对路径 + cwd=主仓）；抽检：无旧字段直访遗留、5 守卫全持 `CgContext&`、无 Impl/子系统类、`git status` 仅 `?? HANDOFF.md`；`runtime/`/测试断言/README 未动。
  - 小遗留（S3 可顺手清理）：`CodeGen.h` 保留部分旧状态注释（字段定义已删、完整注释随字段入 `CgState.h`）。

## 4. 当前未提交/待提交

- 批 4 已提交 `82316c8`（31 文件：新增 `src/CodeGen/CgModuleEnv.h`/`CgModuleEnv.cpp`/`CgTypes.h`、`test/framework/module_graph.h`；改 `src/CodeGen/{CodeGen.h,CodeGen.cpp,DeclEnum.cpp,DeclFun.cpp,DeclGen.cpp,ExprCall.cpp,ExprClosureArgs.cpp,ExprMethodCall.cpp}`、`src/main.cpp`、`test/framework/test_helpers.h`、13 个 codegen 测试驱动、4 个 compile_time 测试驱动）。未夹带 `gh_issue_sync.py` 重命名（仍在 index）。
- 批 4 复核（2026-12-17 Lead 独立复跑）：`cmake --build build` / `cmake --build test/build` 成功（no work）；`aura_tests.exe` **2267/2267/0**；used 1..6 **6/6**；`src/CodeGen` 非注释 `exports` 命中 **0**（`CodeGenImport`+`exports` 源码 0）；`example/test.aura` md5 未变；旧产物字节对照：`box_local.cpp` md5 一致、`where2` 6 个产物全部 identical（`scripts/_tmp/b4smoke` vs `scripts/_tmp/b35probe`）。
- GitHub 同步（2026-12-17）：feature 主文件 `status` 由 `implementing` 改为 `in_progress`（原值不在 `gh_issue_sync.py` 的 LIVE 集合，会被直接跳过）；`python gh_issue_sync.py --only feature-24 --apply` 更新 #78 正文与标签（`status:designing` → `status:in_progress`，新建该 label）；并贴进度评论 https://github.com/MagicalMercury/aura/issues/78#issuecomment-7807574422 。`-progress.md` 不被脚本同步（脚本明确跳过），进度摘要通过评论同步。
- 批 11 清理已提交 `106ae7d`（4 文件：`CgTypes.h`/`ExprClosure.cpp`/`ExprGen.cpp` 改 + 删 `CoroDecide.cpp`；见 §3 批 11 契约；无测试/README/runtime 改动）。
- 批 10-B 已提交 `772561e`（13 改 + 3 新增 `CgImpl.h`/`CgImpl.cpp`/`CgPipeline.cpp` + 删 `CodeGen.cpp`，全部 `src/CodeGen/`；见 §3 批 10-B 契约；无测试/README/runtime 改动）。
- 批 10-A 已提交 `ec778b1`（31 改 + 6 新增 `CgContext.cpp`/`CgTypeSystem.h`/`CgNameScopes.h`/`CgDeclEmitter.h`/`CgStmtEmitter.h`/`CgExprEmitter.h`，全部 `src/CodeGen/`；见 §3 批 10-A 契约；无测试/README/runtime 改动）。
- 批 9 已提交 `50fc2e4`（29 改 + 3 新增 `CgState.h`/`CgContext.h`/`CgGuards.h`，全部 `src/CodeGen/`；见 §3 批 9 契约；无测试/README/runtime 改动；`?? HANDOFF.md` 未夹带）。
- 批 8 已提交 `a4542af`（36 文件：新增 `test_mod_qualifier.cpp` + AST/Parser/CT/Sema/main/测试 driver + README；见 §3 批 8 契约；`runtime/` 未改）。
- 批 7 已提交 `36d452a`（52 文件：新增 `DeclSymbols.*`/`BuiltinModules.*`/`ct_ctx.h`/3 个新测试 + src/CT/CodeGen/main、runtime 3 文件、测试、README；见 §3 批 7 契约）。
- 批 6 已提交 `c5171d4`（27 文件：23 src 改 + 删 `src/Sema/ImplRec.h` + 3 test 改；纯清理零行为，见 §3 批 6 契约）。
- 早期列出的未提交项（`CMakeLists.txt`/`test/CMakeLists.txt`/`test_main.cpp`/gtest marker、plan/feature/progress 等）已随 `c0e7823` 收纳；当前工作区除 `?? HANDOFF.md`（交接文件，不入提交）外干净。
- 批 5 已提交 `0ab5763`（42 文件；含新增 `test/codegen/test_codegen_io_sync.cpp`、`READMEs/02-lexical.md`、`READMEs/17-compile-time.md`、`builtins/io.aurai`；未夹带 `gh_issue_sync.py` 重命名与既有未提交文件）。`CoroAnalysis.h` 中既有 `class SemType`→`struct SemType` 小改随本批提交。
- 批 3.6 已修 **`return v.area()` 泛型 where-bound 接口方法返回类型缺口**（原批 3.5 遗留）：见 §3 批 3.6 段；实证：aura_tests 2267/2267/0；used 6/6；md5 `pass=4 fail=18`；探针 `scripts/_tmp/lead_b36_probe/`。

## 5. 下一步（按序）

1. **批 11 清理已提交 `106ae7d`**（CoroDecide 归位等；Lead 独立复验通过）。探针 p5 暴露 A7/A8 遗漏（非别名 import + 本地同名类型身份），旧基线也坏（既有缺陷，feature-24 应闭环未闭环）。
2. **11-FIX 已派 `f24-b7-impl`**（轮换；简报 `scripts/f24_b11_fix_p5_brief.md`）：修 `TypeProjector` 非别名导入类型身份 + 审计 Sema/CodeGen 消费点 + 补 Sema/CodeGen 测试 + 探针 p5 gen/build/run（期望 `x,9`）；完成后 Lead 独立复验、提交、回填 31 项对照 A7/A8、README/ARCHITECTURE 文档收尾、清理 worktree `scripts/_tmp/b11_base`、更新 feature/plan 状态并做最终汇报。
3. **主人新增待办（11-FIX 后执行）**：复验 `plan/CT_ROUND3_FIX_PLAN.md` 批 G 后新登记的 4 个 pending bug —— bug-215（别名限定接口名边界/where lib.Shape 归一）、bug-216（跨模块 impl 方法值链接）、bug-217（spawn 显式实参 `_rf_N` + 接口视图形参发 `->`）、bug-218（sync 内 spawn 异步 IO 死锁）——看 feature-24 是否已顺带修复。简报已写：`scripts/f24_b11_postg_bugs_brief.md`（待 11-FIX 后派 `f24-b6-scout`；报告 `scripts/f24_b11_postg_bugs_check.md`；已修的 bug 笔记由 Lead 更新 `[x]` + 修复记录）。
4. 可选：GitHub feature-24 issue #78 的进度评论补到批 11（由主人决定）。

## 6. 关键文件索引（行号 2026-12-16/17）

- 元数据：`src/Metadata/{SymbolKey.h,ModuleSummary.h,CrossModuleContext.h/.cpp,ModuleView.h/.cpp,AuraNames.h/.cpp,TypeFacts.h/.cpp,CoroAnalysis.h/.cpp,ModuleSummaryBuilder.h/.cpp}`
- Sema 入口：`src/Sema/SemAnalyzer.h`（`setCrossModule`/`buildSummary`/`xmod_`/friend）、`SemAnalyzer.cpp:34`（analyze）、`:295-570`（导入导出，批 3 迁移）
- 批 4：`src/CodeGen/CgModuleEnv.{h,cpp}`（`initFromSummary` :160）、`src/CodeGen/CgTypes.h`、`CodeGen.h:2214`（`GenerateOptions`）、`CodeGen.h:223/237`（generate 重载）、`CodeGen.cpp:469/491/788/795`、`src/main.cpp:288-380`（单文件 xmod/summary/gopts）、`:872-952`（多文件）、`test/framework/module_graph.h`（`:31/:80/:337/:355`）、`test/framework/test_helpers.h:119`（compileSource）
- 批 5：`builtins/io.aurai`（`#type Io` 声明）、`src/Sema/Checker/MetaMountChecker.cpp:464`（内置 Io 识别 → `ioSyncDecls_`）、`src/Metadata/ModuleSummary.h:61`（`CallableFact::ioSync`）、`src/Metadata/CoroAnalysis.cpp:286`（按函数 ioSync）、`src/CodeGen/CodeGen.h:1461`（`IoSyncScope`）、`src/CodeGen/DeclFun.cpp:69/467`（按声明 fact 设 ioSync_）、`src/CodeGen/CgModuleEnv.{h,cpp}`（`adapterRef` 等新 helper）、`src/CompileTime/MetaRegistry.cpp:40`（内置回退）、`test/codegen/test_codegen_io_sync.cpp`（9 用例）、`test/framework/test_helpers.h:174`（`compileSourceWithMeta`）
- 批 5 简报：`scripts/f24_b5_codegen_facts_brief.md`；批 5 worker notes：`scripts/f24_b5_worker_notes.md`；批 5 探针记录：`scripts/_tmp/feature24_batch5_probes.txt`（源 `scripts/_tmp/b5probe/`）
- 批 6 简报：`scripts/f24_b6_impl_brief.md`；批 6 worker notes：`scripts/f24_b6_worker_notes.md`；批 6 A/B 产物：`scripts/_tmp/b6_ab/`（旧 HEAD c0e7823 worktree 已清理）
- 批 7 简报：`scripts/f24_b7_impl_brief.md`；批 7 worker notes：`scripts/f24_b7_worker_notes.md`；批 7 A/B 产物：`scripts/_tmp/b7_ab/`（旧 HEAD c5171d4 worktree 已清理）
- 批 8 简报：`scripts/f24_b8_impl_brief.md`；批 8 worker notes：`scripts/f24_b8_worker_notes.md`；批 8 A/B 产物：`scripts/_tmp/b8_lead_ab/`（与 `b7_ab/new` 对比 23/23 一致）
- 批 11 后续待办简报：`scripts/f24_b11_postg_bugs_brief.md`（CT_ROUND3 批 G 后 4 个 pending bug 复验）；bug 笔记：`issues/bugs/bug-215-*.md`、`bug-216-*.md`、`bug-217-*.md`、`bug-218-*.md`
- 批 11 简报/记录：`scripts/f24_b11_impl_brief.md`、`scripts/f24_b11_worker_notes.md`、`scripts/f24_b11_probes.md`、`scripts/f24_b11_gap_audit.md`；探针源/产物：`scripts/_tmp/b11probes/`；产物基线：`scripts/_tmp/b11_lead_a/`；11-FIX 简报：`scripts/f24_b11_fix_p5_brief.md`；旧基线 worktree：`scripts/_tmp/b11_base`@`7334873`（build_old/aurac.exe，待清理）
- 批 10-B 简报：`scripts/f24_b10b_impl_brief.md`；批 10-B worker notes：`scripts/f24_b10b_worker_notes.md`；批 10-B 产物：`scripts/_tmp/b10b_lead_ab/new/`（Lead 重跑，与 `b10a_lead_ab/new/` 23/23 一致）
- 批 10-A 简报：`scripts/f24_b10a_impl_brief.md`；批 10-A worker notes：`scripts/f24_b10a_worker_notes.md`；批 10-A 产物：`scripts/_tmp/b10a_lead_ab/new/`（Lead 重跑，与 `b9_lead_ab/new/` 23/23 一致）
- 批 9 简报：`scripts/f24_b9_impl_brief.md`；批 9 worker notes：`scripts/f24_b9_worker_notes.md`（字段归属完整表/守卫旧→新/验证记录）；批 9 产物：`scripts/_tmp/b9_lead_ab/new/`（Lead 重跑，与 `b8_lead_ab/` 23/23 一致）
- 批 3.6 简报：`scripts/f24_b36_where_bound_method_return_brief.md`；批 4 简报：`scripts/f24_b4_codegen_summary_brief.md`；批 4 worker notes：`scripts/f24_b4_worker_notes.md`；批 4 独立 md5 记录：`scripts/_tmp/feature24_batch4_md5.txt`；批 3.6 探针：`scripts/_tmp/lead_b36_probe/`；批 3 简报：`scripts/f24_b3_sema_brief.md`；批 1/2 简报：`scripts/f24_b1_metadata_brief.md`、`scripts/f24_b2_summary_brief.md`
- 批 0 基线：`scripts/feature24_baseline.md`

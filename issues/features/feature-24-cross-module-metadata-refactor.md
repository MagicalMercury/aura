---
type: todo_feature
kind:
  - refactor
  - tech_debt
module:
  - Sema
  - CodeGen
  - Module
  - CompileTime
  - Parser
status:
  - finished
priority:
  - P1
estimated_effort:
  - XL
blocked_by: []
related:
  - "[[feature-15-codegen-state-machine-refactor]]"
  - "[[feature-21-compile-time-metadata-system]]"
discover_date: 2026-12-16
discovered_by: 业主审 out.md + 2026-12-16 指令（重构级 + 拆 CodeGen）
tags:
  - cross-module
  - metadata
  - refactor
  - codegen
  - sema
  - compile-time
---

# [ ] feature-24 —— 跨模块元数据统一 + `CodeGenerator` 拆分重构

> **一句话摘要**：把散落在 Sema / CodeGen / CompileTime 的跨模块符号逻辑收拢到 `src/Metadata/` 单一元数据层（`SymbolKey` 身份 + `ModuleSummary` 事实 + `CrossModuleContext` 解析/可见性/拼写），删除 `ModuleExports` 字段袋与 CodeGen 的平行导入表；同时把 `CodeGenerator`（`CodeGen.h` 2376 行、成员 2135 行）拆成门面 + 生成子系统。

> **详细设计 + 代码**：`plan/cross-module-metadata-refactor-plan.md`（本 feature 的权威详案；本笔记只做登记与验收索引）。
> **审计来源**：`out.md`（多文件编译元数据流通审计报告，31 项缺口 A1–A15 / B6–B15 / C1–C4 / D1 / E1）。
> **主人裁定（2026-12-16，out.md 末尾）**：
> 1. 「必须将之前散落在 sema 和 codegen 的逻辑全部整理出来，完成一次重构级别的修改。现在的推进建议不满意」；
> 2. 「CodeGen.h 太大了，特别是 CodeGenerator 这个类。可以想想办法拆一下。」

---

## 1. 背景与动机（Why）

**现状短板**（详见 plan §1，行号已核实）：

- `ModuleExports`（`src/Module/ModuleManager.h:29-69`）是逐 bug 追加的字段袋：缺协程位、方法/构造默认值、F 家族返回分类、类型别名种类、方法形参 C++ 形态、方法自身 where、来源位置。
- 名字三套形态并存：`alias.name`（Sema 符号键）、`alias::name`（`canonicalName`）、裸名（非别名 import）；CodeGen 再现场拼 `aura_mod_x::T`。A8 的 `lib::Stack` 查不到 `lib.Stack` 即此。
- CodeGen 侧另有 **13 张跨模块平行表**（`crossDefaults_`/`crossModuleParamSemTypes_`、`fnInterfaceParams_`/`methodInterfaceParams_`、`methodParamCppTypes_`/`fnParamCppTypes_`、`methodDefaultArgs_`/`fnDefaultArgs_`、`importedImplMethodIface_`/`importedImplAdapters_`、`gcUClosureReturningFns_`/`aliasRetTransparentFns_`、`coroutineFunctions_`；计数口径见 plan §1.3）外加 `imports_[].exports` 裸指针 1 处，以及 9 个 `imported*` 查表辅助（`CodeGen.cpp:153-520`）。
- 编译期 `DeclIndex`/`MetaRegistry`/`TypeIndex`/`ExpandConst` 各写一套可见性（C3/A10），typeId 两套编号（B14），`#` 限定名不支持（A11）。
- 这些结构导致多文件问题反复以 bug-145/147/148/155/156/158/159/160/166/167/171/194/207/210 的形式复发。
- `CodeGen.h` 2376 行、`CodeGenerator` 定义占 2135 行、约 139 个成员函数声明、114 个数据成员、实现散在 30 个 .cpp；17 个嵌套类型与 2 个外部 RAII 混在类里。

**预期收益**：

- 跨模块语义只有一个出口：身份 = `SymbolKey`；事实 = `ModuleSummary`；解析/可见性/拼写 = `CrossModuleContext`。
- out.md 31 项缺口一次收口（不再逐 bug 打补丁）。
- `CodeGenerator` 缩为门面；生成逻辑按域拆入 6 个子系统，头文件回到约 150 行。
- 行为保持有闸门：P0 冻结基线，P2/P5 要求单测数字不变 + 产物 md5 零漂移。

## 2. 预期行为与规范设计（What & How）

**终态架构**（plan §2）：

1. `src/Metadata/`：`SymbolKey.h`、`ModuleSummary.h`、`CrossModuleContext`、`ModuleSummaryBuilder`、`CoroAnalysis`、`TypeFacts`、`TypeProjector`、`DeclSymbols`、`ModuleView`、`AuraNames`。
2. **唯一身份**：`SymbolKey{ modulePath, localName }`；`alias.name`/`alias::name`/`ns::name` 只作拼写，只经 `SymbolSpeller`/`CrossModuleContext::cppName` 产出；impl 关系、where 约束、方法键、查重全用 `SymbolKey`。
3. **唯一事实源**：`ModuleSummary` 取代 `ModuleExports`（类型/函数/方法/构造器/impl/# 家族一切表 + 协程位 + 默认值 AST + F 分类 + 别名种类 + 可见性 + Origin）。
4. **唯一解析/可见性**：`CrossModuleContext::resolve/visible/cppName/adapterOwner/typeId`；runtime 可见性 = 本模块 ∪ 直接 import 的导出符号；comptime 可见性 = 本模块 ∪ 直接 import 的 pub（`#` 家族统一）。
5. **一次构建、只读发布**：Sema 层内并行、层间 join；主线程按确定序（层序 × 路径字典序）发布 summary；发布后查询全 `const`、无懒缓存（E1）。
6. **`CodeGenerator` 门面**：公开 API + `std::unique_ptr<Impl>`；内部 `CgContext`（6 组状态）+ `CgModuleEnv` + `CgTypeSystem` + `CgNameScopes` + `CgDeclEmitter`/`CgStmtEmitter`/`CgExprEmitter`。
7. **行为修复**：A1–A6（协程、方法值适配器、方法/构造默认参数、导入接口形参、适配器归属、伪模板）、A7–A15、B6–B15、C1–C4、D1；A11 支持 `#mod.T{}` / `#mod.f()`。
8. **审查裁定（out.md 2026-12-16）**：导出默认值必须可移植（字面量/可折叠表达式/自包含闭包；plan §4.4.1）、同一 `{record, iface}` 跨模块重复 impl 构建期报错（§4.4.2）、非别名同名导入报错、`#` 家族可见性统一为「本模块 ∪ 直接 import 的 pub」、扩展方法只允许 impl 形态、接口导出不带 `typeArgs`、`GenerateOptions`、6 子系统 + pimpl 分 S1–S4 落地。
9. **二审（out.md 2026-12-16 终稿，Approve）与主人裁定**：N1（P0 基线在脏工作区）按 **A**——3 个源码文件为业主改动，路径限定提交后重建实测冻结；N2–N4 已落实（plan §14.1）；闭包默认值按 **A** 保留自包含闭包（方法/构造器补测试）；`#mod` 按**形状分派**（无同名歧义，内建 `reflect` 优先）；流程 **I**：先写 `change.md` → 主人审 → 再开工 P0/P1。

## 3. 当前状态与缺口分析（Current State vs Gap）

31 项缺口逐项落点见 plan §8 对照表；阶段见 §9：

| 类别 | 缺口 | 主要根因位置（现状） |
| :-- | :-- | :-- |
| A 阻断（15） | A1 协程无通道 / A2 impl 方法值无适配器 / A3 方法默认值缺失 / A4 导入接口形参缺失 / A5 适配器归属两套判据 / A6 伪模板 / A7 非别名身份 / A8 `::` vs `.` / A9 多别名只取首个 / A10 可见性三套 / A11 `#mod.name` / A12 接收者裸名 / A13 collect 裸名 / A14 impl 键不归一 / A15 失败不短路 | `ModuleExports`；`SemAnalyzer.cpp:88-135/326-590`；`CodeGen.cpp:153-528/799-840`；`main.cpp:582-595`；`ExprParser.cpp:541-555` |
| B 错类型/降级（10） | B6 F 分类 / B7 别名种类 / B8 方法容器形参 / B9 qualify 漏内层 / B10 方法导出按 e.types / B11 接口 typeArgs / B12 枚举 valueExpr / B13 ctor where / B14 typeId 两套 / B15 builtin 不进 TypeIndex | `SemAnalyzer.cpp:489-590`；`DeclFun.cpp:446-540`；`TypeMap.cpp`；`CallInfer.cpp:1072` |
| C 确定性（4） | C1 `modulesInternal()` 三趟 / C2 `by #f` 就地求值 / C3 可见性写四遍 / C4 DeclIndex 缺 #const | `main.cpp:470-520`；`EvalPass.cpp:239-248`；`DeclIndex.cpp:119-176`；`TypeIndex.cpp:14-40` |
| D 诊断（1） | D1 依赖 AST 报错归属错位 | `SemAnalyzer.cpp:754/793`；`Diagnostic.h:79-90` |
| E 并发（1） | E1 当前正确，需保护 | 约束写进 plan §2.1 / §3.4 |

**规模事实**：`CodeGen.h` 2376 行；`CodeGenerator` 208–2343；约 139 个成员函数声明、114 个数据成员；实现分布 30 个 .cpp；`CodeGen.h` + `ModuleExports` 的跨模块引用约 151 处（`src` + `test`）。

## 4. 依赖与前置条件（Dependencies）

- 复用既有：`SemAnalyzer::setComptimeDeps/setMetaContext`、`BuiltinRegistry`、`MetaCollector/MetaMerger`、`TypeIndex`、`Diagnostic{file,sourceLine}` 快照能力、`CMakeLists` 的 GLOB 自动收源（新文件无需改构建清单）。
- 前置：无阻塞项。`feature-15`（CodeGen 状态机）已收官，本任务在其状态分组基础上继续拆；`feature-21`（编译期元数据）的 `DeclIndex/MetaRegistry/TypeIndex` 已具备，本任务统一之。
- 关联缺陷：bug-215/216/217/218（GitHub #54–#57）根因分别对应本 feature 的 A14/A2/A7/A5 等，落地后按缺陷流程回归。

## 5. 实现方案与分解步骤（Implementation Plan）

> 详细代码在 plan；这里只列阶段与依赖。

- [ ] **P0 基线与安全网**：重建 `build` + `test/build` 后**实测冻结** `aura_tests`、`used 1..6`、md5（2026-12-16 预构建二进制实测 2173 total / 2159 passed / 14 failed——14 项为 `buildAndRun` 集成用例编译-链接失败，因未提交的 `runtime/gc/gc.h` 改动 vs 12-15 18:43 的旧 `libaura_rt.a`；md5 `pass=4 fail=18`）、单文件产物样本；把 12-14 的 `2111 / pass=17 fail=5` → 12-16 的差异来源写入基线记录（plan §10.4）。
- [ ] **P1 元数据层骨架**：`SymbolKey.h`、`ModuleSummary.h`、`CrossModuleContext`、`ModuleView`、单测。无行为变化。
- [ ] **P2 换数据源**：`ModuleSummaryBuilder`（含 `CoroAnalysis`/`TypeFacts`）、`TypeProjector`、`ImportProjection`；删 `ModuleExports`；Sema/CodeGen 全部改读 summary（过渡期旧表由 summary 派生，plan §5.1.1 逐表映射）；A9/A15/D1；导出默认值可移植性检查（§4.4.1）；跨模块重复 impl 拒绝（§4.4.2）；`main.cpp` 层发布与失败短路。除列出项外零行为变化。
- [ ] **P3 消费新事实**：A1–A6、B6–B8；删除 plan §5.1 全部旧表/辅助函数；`CodeGenImport.exports` 删除；`GenerateOptions` 接入（旧式过渡重载暂留）。
- [ ] **P4 身份与 CT 统一**：A7/A8/A14 身份收口；A10–A13 可见性/collect；C1–C4；B14/B15 typeId/builtin；`#mod.T{}`/`#mod.f()`；`by #f` 后置；D1 全量。
- [ ] **P5 CodeGen 拆分（S1–S4）**：数据搬到 `CgState.h`；`CgContext`；各子系统类（`CgTypeSystem`/`CgNameScopes`/`CgExprEmitter`/`CgStmtEmitter`/`CgDeclEmitter`）；`CodeGenerator::Impl` pimpl 门面；删过渡重载。
- [ ] **P6 收尾**：全量回归 + md5/used + README 更新（若可见性语义变化）+ 提交。

## 6. 验收标准与回归清单（Acceptance Criteria）

- [ ] 31 项缺口逐项验收（plan §8 对照表）；新增多文件探针全部通过（plan §10.3，12 组）。
- [ ] `aura_tests` 全量通过（P0 重建后实测冻结为基线；2026-12-16 预构建二进制 2173 tests / 14 failed 的成因见 plan §10.4；新增用例后数字只增不减）。
- [ ] `example/used/1..6.aura` 全绿；`example/test.aura` md5 保持 `5f1760a5a360f4139d176434775abddd`。
- [ ] 纯重构阶段产物 md5 与 P0 快照 0 新漂移；修复阶段差异逐条核对。
- [ ] 确定性：同输入重复构建产物逐字节一致（有序遍历 + 统一 typeId）。
- [ ] 并发 E1：并行 Sema + CodeGen 压力探针无诊断/产物差异；`CrossModuleContext` 发布后只读、无懒缓存。
- [ ] `CodeGen.h` 收为门面（预计 ≤ ~250 行）；`CodeGenerator` 拆分后 6 子系统职责清晰（plan §6）。
- [ ] 删除项清单核对：`ModuleExports`、`imports_[].exports` 指针、13 张跨模块平行表（plan §1.3）、9 个 `imported*` 辅助、`decideCoro(FunDecl/MethodDecl/BlockStmt)` 与 `ifaceNameForMethod` 公开 API 等（`decideCoro` 类内 4 处调用随 P2 迁移删除）。
- [ ] 测试驱动收口：`test/framework/module_graph.h` 公共多文件驱动，删去各测试里的复制品。

## 7. 相关资源与参考（References）

- 详案（含代码）：`plan/cross-module-metadata-refactor-plan.md`
- 审计报告：`out.md`（主人文件，只读）
- 相关计划：`issues/features/feature-15-codegen-state-machine-refactor.md`、`issues/features/feature-21-compile-time-metadata-system.md`
- 关联缺陷：bug-145/147/148/155/156/158/159/160/166/167/171/194/207/210（历史同族）、bug-215/216/217/218（#54–#57）
- 相关技能：`aura-cross-module-metadata-pipeline`（本机技能库存在、当前会话已加载；跨模块元数据管道实测坑）
- 审查报告：`out.md`（2026-12-16，Changes Requested：P0×2 + P1×8 + P2×6；plan §13 逐项修订对照）

---

**当前状态**：`2026-12-16` 二审 Approve；主人已裁定闭包 A / N1 A / 流程 I（先写 `change.md`）、不开本地分支（全程 `bug-fix`）、`where` 限定接口名/导入泛型构造器即修、A15 用尽力模式、多别名拼写保持。plan §14 记录 N1–N4 与主人裁定；`change.md` 按 **批 0–11** 实施。**已完成并提交：批 0 `7334873`、批 1 `49c3d70`、批 2 `b08825c`、批 3 `a33391b`、批 3.5 `432f588`、批 3.6 `555a284`、批 4 `82316c8`、批 5 `0ab5763`、批 6 `c5171d4`、批 7 `36d452a`、批 8 `a4542af`、批 9 `50fc2e4`、批 10-A `ec778b1`、批 10-B `772561e`、批 11 清理 `106ae7d`、批 11-FIX `12c1351`**（另 `79ebe06` 测试链接统一 `build/runtime`）；批 4 后 `aura_tests` = 2267/2267/0；批 5 后 `aura_tests` = 2284/2284/0（+17：CodeGenIoSync 9、CodeGenCrossModule 8）；**批 6 后 `aura_tests` = 2284/2284/0，used 6/6，example 全量 17 产物旧 HEAD `c0e7823` A/B 逐字节一致，旧标识活跃代码 0 命中——删除收口（`ModuleExports`/旧表/9 个旧辅助/旧 generate 重载/`decideCoro` 3 重载）已落地**；**批 7 后 `aura_tests` = 2296/2296/0（+12），used 6/6，example 全量 23 产物旧 HEAD `c5171d4` A/B：5 同 / 18 异（差异仅 TypeInfo 末列 `index`/容器 `0u`）、重复编译 18/18 一致——CT 统一（DeclSymbols/可见性/typeId/builtin/C1 确定序）已落地**；**批 8 后 `aura_tests` = 2305/2305/0（+9），used 6/6，example 全量 23 产物与批 7 逐字节一致（23/23）——`#mod` 限定名（A11）+ C2 谓词后置 + D1 残余已落地**；**批 9 后 `aura_tests` = 2305/2305/0（用例数未增，纯结构），used 6/6，example 全量 23 产物与批 8 逐字节一致（23/23 零漂移）——CodeGen 拆分 S1–S2（CgTypes/CgGuards/CgState/CgContext + 字段迁入 `C.`）已落地**；**批 10-A 后 `aura_tests` = 2305/2305/0，used 6/6，example 全量 23 产物与批 9 逐字节一致（23/23 零漂移）——CodeGen 5 子系统类化（CgTypeSystem/CgNameScopes/CgDeclEmitter/CgStmtEmitter/CgExprEmitter，各持 `CgContext& C`；`CgContext` 子系统指针 + 输出辅助；`env_.`→`C.env->`、`xmod_`→`C.mod.xmod_`）已落地**；**批 10-B 后 `aura_tests` = 2305/2305/0，used 6/6，example 全量 23 产物与批 10-A 逐字节一致（23/23 零漂移）——`CodeGenerator` 薄门面（`unique_ptr<Impl>` + `CgImpl.h/.cpp` + `CgPipeline.cpp`，`CodeGen.h` 86 行，`CodeGen.cpp` 已删）已落地**。主人已删除旧 md5 基线（体积过大），以当前 HEAD 状态为新基线（详见进度锚点 §2）。**批 11-FIX 已落地 `12c1351`（非别名 import 类型身份：Record/Enum/Interface；`aura_tests` 2317/2317/0；p5 修后 `x,9`）；bug-215/216 复验完成（215②/216 主现象已修；215① 待修、216 残余 → bug-219）；批 0–11 + 11-FIX 全部完成，状态 finished。** 进度锚点与已知遗留见 `issues/features/feature-24-progress.md`。

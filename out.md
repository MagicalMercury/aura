# 审查报告：feature-24 + `plan/cross-module-metadata-refactor-plan.md`（二审终稿）

> 审查对象：`issues/features/feature-24-cross-module-metadata-refactor.md`（登记）与 `plan/cross-module-metadata-refactor-plan.md`（详案，含 §13 修订对照）。
> 方式：逐节源码抽验（Shell/Grep/Read）+ 上轮审查问题逐项复核。
> **裁决：Approve——可转 `change.md` 并进入 P0/P1。** 上轮 2 P0 + 8 P1 + 6 P2 全部闭合；本轮新增 1 项 P1（P0 基线前置）与 3 项 P2，另有 2 处语义待业主确认（不阻塞 P0/P1）。

---

## 一、结论

- 架构方向正确：换骨架（`src/Metadata/` 单一元数据层：`SymbolKey` 身份 + `ModuleSummary` 事实 + `CrossModuleContext` 解析/可见性/拼写/typeId）而非补字段；`CodeGenerator` 门面 + 6 子系统拆分合理。
- 31 项缺口（A1–A15 / B6–B15 / C1–C4 / D1 / E1）逐项有落点（§8 对照表），阶段闸门 P0–P6 与 feature 同步。
- 上轮问题全部有修订落点（§13 逐项记录）；本轮仅追加「实施前必须处理」的基线前置与三处小项。

---

## 二、两份文件一致性

| 项 | plan | feature | 判定 |
| :-- | :-- | :-- | :-: |
| 31 项缺口 | §8 对照表 = 31 | 同 | ✅ |
| 阶段 | P0–P6（§9） | P0–P6（§5） | ✅ |
| CodeGen 规模 | 2376 行 / `CodeGenerator` 208–2343 / 139 函数 / 114 成员 / 30 cpp | 同 | ✅（抽验：`CodeGen.h` 实为 **2376 行**、`class CodeGenerator` 在 **:208**） |
| 探针 | §10.3 共 12 组 | 12 组 | ✅ |
| 平行表口径 | 13 张 + `imports_[].exports` 指针（§1.3 含计数核对） | 13 张（已同步） | ✅ |
| 基线 | 2173 total / 2159 passed / 14 failed；md5 4/18；记录 12-14→12-16 差异来源 | 同 | ✅（但见 N1） |
| 技能引用 | `aura-cross-module-metadata-pipeline` 经复核本机技能库存在（§13） | 保留引用 | ✅（上轮 P2 不成立，已自证） |

---

## 三、上轮审查问题闭合核对（全部闭合）

| 上轮项 | 修订落点 | 判定 |
| :-- | :-- | :-: |
| **P0-1** `MethodFact::decl` 装不下接口默认方法 | §3.3 增 `ifaceDefaultDecl`（`const InterfaceMethodSig*`，`:350`）；§3.5 `buildMethods` 分开填（`:713`）；与 `MethodDecl` 无继承关系写明（`:425`） | ✅ |
| **P0-2** 默认值在调用方上下文生成 | `ParamFact::portableDefault`（`:318`）+ §4.4.1 可移植规则（`:1098-1125`）+ Sema `checkExportedDefaults` + `TypeFacts::isPortableDefault` + 测试 `test_exported_defaults.cpp`（`:1847`）；闭包 carve-out 记 §11.3 | ✅（carve-out 待确认） |
| **P1-1** `ModuleView` 无定义 | §3.7 完整定义与实现骨架（`:773-914`） | ✅ |
| **P1-2** `CgMetaEmitter` 不一致 | 删除（`:1395`/`:1590`/`:1631`/`:1942`）；MetaCollect/MetaEmit 保持自由函数 | ✅ |
| **P1-3** decideCoro 表述 | §3.6 列 4 处类内调用（`CodeGen.cpp:806/814/836`、`DeclGen.cpp:341`）+ §6.2 措辞改正（`:1943`） | ✅ |
| **P1-4** 基线冲突 | §10.4 实测记录 + 12-14→12-16 差异来源（`:1881`/`:1944`） | ✅（但见 N1） |
| **P1-5** `adapterOwner` 冲突 | §4.4.2 `duplicate impl of 'I' for 'R'` 构建期报错；同模块多方法合法（`:512`/`:629`/`:1130`/`:1849`/`:1870`） | ✅ |
| **P1-6** `#mod` 前瞻依赖 import | §7.4 复核 import 位置不限，改「形状识别 + 求值期消歧」并写死顺序（`:1716-1718`）；§11.3 请确认 | ✅（待确认） |
| **P1-7** 旧表→summary 映射 | §5.1.1 逐表派生映射（`:1158`，代裁 E 已落实） | ✅ |
| **P1-8** `visible` 线性扫描 | `methodsByReceiver` + `finalizeIndexes()`（`:721`）+ `visibleMethod`（`:842`）+ 性能回归（`:1948`） | ✅ |
| **P2-1** 表数量口径 | 统一 13 张 + 计数核对（`:70-89`），feature 同步 | ✅ |
| **P2-2** 重复字段/省略号 | `declaredReturnOnlyGenerics_` 唯一归 `CgFuncState`（`:1483`/`:1538`）；`cgNameScopes_` 归 `CgNameState` | ✅ |
| **P2-3** 技能不存在 | 经复核存在（本机技能库，§13），引用保留 | ✅（上轮误判） |
| **P2-4** `MetadataSink`/`NullMetadata` | 实际在 `CodeGen.h:179/203`（抽验），搬入 `CgTypes.h` 保持强类型 | ✅ |
| **P2-5** `Origin` 的 sourceView | `ModuleEntry::source`（driver 填）→ `CrossModuleContext::sourceOf` → `reportOrigin`（`:1094`/`:1923`） | ✅ |

---

## 四、本轮新发现

| # | 问题 | 判定 | 处置 |
| :-: | :-- | :-: | :-- |
| **N1** | **P0 基线是在脏工作区上实测的**：`git status` 显示 `M runtime/gc/gc.h`、`M runtime/gc/roots.cpp`、`M src/CodeGen/CodeGen.h` 等未提交；plan 自述 14 failed 由「未提交 gc.h vs 旧 `libaura_rt.a`」引发 ⇒ 基线不可复现 | **P1（阻断 P0 冻结）** | P0 第一步：提交/暂存当前改动并明确归属 → 重建 `build` 与 `runtime/build` → 重跑 `aura_tests`/md5，以**干净、重建后的数字**冻结基线；若 14 failed 仍在，单独登记缺陷 |
| **N2** | `src/CodeGen/CodeGen.h` 已有未提交改动（2376 行/成员行号基于它）；若被回退或另提交，P5 拆分清单会漂移 | **P2** | P0 冻结时记录 `git rev-parse HEAD` + 工作区 diff 摘要；P5 实施前重跑一次成员清单核对（以冻结提交为准） |
| **N3** | `isPortableDefault` 依赖 `IdCollector`/`DeclaredCollector`「提升到公共 AST 收集器」（§4.4.1）；二者当前是 `CodeGenerator` 嵌套类（`CodeGen.h:310/363`） | **P2** | 提升到 `src/AST/AstWalk.h`（纯 AST、无 CodeGen 依赖）+ 单测；若有依赖，Sema 侧独立实现同款并在 plan 注明 |
| **N4** | §4.4.1「导出可调用对象」判定依据未写死：`checkExportedDefaults` 需与 `ModuleSummary::isExported`（`isPublic \|\| !anyPublic`）同源；Sema 分析期是否知道模块级 `anyPublic` 未说明 | **P2** | §4.4.1 写明「导出判定 = `isPublic \|\| !anyPublic`，与 `ModuleSummary::isExported` 同源」；若 Sema 拿不到 `anyPublic`，改由 builder 阶段补检 |

---

## 五、待业主确认（plan §11.3，不阻塞 P0/P1）

1. **闭包默认值 carve-out**：导出符号默认值为 `FunExpr` 时，允许「自由标识符 = 自身形参/局部 + enclosing 类型参数」（依赖 bug-06 既有物化路径）。请确认跨模块泛型默认闭包的物化路径已被 `CrossModuleGenericDefaultClosureMaterialized` 覆盖。
2. **`#mod` 消歧顺序**：形状识别（`#` + `Ident (Dot Ident)+` + `{`/`(`/`<`）→ 求值期先查 import 别名（命中 ⇒ 限定名）→ 否则回旧 `MetaMemberExpr`。请确认「别名优先」语义（含 `#CFG.priority(...)` 与别名 `CFG` 冲突场景）。

---

## 六、已确认正确的关键事实（抽验）

| 事实 | 抽验结果 |
| :-- | :-: |
| `CodeGen.h` 2376 行、`class CodeGenerator` :208 | ✅ |
| `CoroDecide.cpp` 存在（`decideCoro` :260/:273/:302、`ifaceNameForMethod` :292） | ✅ |
| `SemAnalyzer.cpp` `qualifyRecordTypes:88`、`importExports:326`、`extractExports:489` | ✅ |
| `CallInfer.cpp:1067-1072` 的 `canonicalName.substr(0, recLt)` 查符号表（A8 实例） | ✅ |
| `ExprParser.cpp:542-548` `#` 后只取一个 Identifier（A11 现状） | ✅ |
| `compileModuleGraph` 在 test/src 命中 41 处（测试各复制一份成立） | ✅ |
| `MetadataSink`/`NullMetadata` 在 `CodeGen.h:179/203` | ✅ |
| `feature-15` 笔记存在；`aura-cross-module-metadata-pipeline` 技能经复核存在 | ✅ |
| 31 项编号/分类/阶段映射（§8）自洽；六条设计规则与 E1 并发边界与审计结论一致 | ✅ |

---

## 七、进入 P0 的前置与后续

1. **P0 前置（N1）**：干净工作区 + 重建 `build`/`runtime/build` → 实测冻结基线 → 记录 12-14→12-16 差异来源。
2. **P0/P1 期间顺带**：N2（记录 HEAD + diff 摘要）、N3（收集器归属）、N4（导出判定写死）。
3. **转 change.md 时**：带入 §4.4.1 导出判定、N3 收集器归属、§11.3 两处「待确认」；P2 前必须完成 §5.1.1 映射表的逐表核对记录。

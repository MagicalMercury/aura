# feature-21 Phase 8 实施计划 v9：原 Phase 8 + 降级拯救（禁止降级）

> **v9 修订（2026-12-03，按主人对 `#where` 四界的澄清）**：① 注解器（`#fun` → `Code`）可贴 **`fun` + `method`**（不是 fun-only；`applyOne` 泛化、method 闭包前置 `self` 形参）；② `type`/`interface` 明确报错（无函数体可替换）；③ `#where` 的界按消费者分两套：`annotatorTargets()={fun,method}`、`mountTargets()` 四界（`#type` 用；`interface` 接受但不强制）。④ `type_of` = `type_of(v: Any)`（规范 §10.3）；`Any` 不提供 `is_ptr()`。

> **重写说明（2026-12-03）**：本稿替代 v1/v2 的 `plan/feature-21-phase8.md`。按主人要求，把**原 Phase 8**（enum 在 reflect 面的 kind / variants / 文档）与**规范合规审查发现的全部降级缺口**（`scripts/spec-compliance-audit.md` 的 B1–B10）合并为一份计划。
> **v4 修订**：吸收 `out.md`（v3 审查：3 P0 + 9 P1 + 7 P2），落盘 D8（F22）+ D9（F25）。
> **v5 修订**：吸收 `scripts/f21_p8_v4_audit.md`——`methods` 改每类型 `kMethodTable`、External `offsetof` 补 include/pragma、`ownerName` 既有、`nsName`→`auraName`、补 4 消费点、`Bound` 不可改、F24/F31 行号。
> **v6 修订**：吸收 `scripts/f21_p8_v5_audit.md`——**P0** `ImplRec` 改存 `const MethodDecl*`（`SemType*` 必悬垂）；栈上 `Any` 的 `GcRootHandle` 给形态；string 重载不能转调；`auraQualifiedName` 收集中；删 `typeByName` 第三级；容器实例 `fields/typeParams` 进 design §3.2。
> **v7 修订（2026-12-03，按 `out.md` 终审）**：① **P0-1：内置 4 标量的 `TypeInfo` 在 `reflect.cpp` 匿名 namespace，生成表取不到址 ⇒ 导出到 `aura_rt::meta`**；② **P0-2：`reflect-any-design.md` 升 v3**（GC 三路径 / `GcPtrLayout` / `toCallArg/fromCallArg` / §5 改用 `typeInfoOf`）；③ P1：形态 2 的 `_valgetter_*`、`Any` 作参数/返回值的根、`typeInfoOf` 兜底改 assert、D11 裁定 + §5 笔误、Phase 7 的 W13b 同步；④ P2 若干。v6→v7 见 §9.5。
> **基准**：`question.txt`（v0.4.1，唯一规范）· `scripts/spec-compliance-audit.md`（137 项：✅87 / 🟡34 / ❌10 / ⚠️3）· `out.md`（v3 审查 + **v6 终审**）· `scripts/f21_p8_v4_audit.md` · `scripts/f21_p8_v5_audit.md` · `scripts/f21_p8_probe_enum_import/`（P1-1 探针）。
> **铁律**：**禁止降级实现**。任何「简化为 int-only / 裸名匹配 / 静默丢弃 / 恒空表 / 填 nullptr」都必须在本计划内被消除；确实做不到的，必须**先改规范**并取得主人裁定（不是由实现单方面降级）。
> **配套文档**：`plan/feature-21-phase8-decisions.md`（D1–D11 裁定）· `plan/reflect-any-design.md`（`Any` **v3**）· `plan/known-degradations.md`（降级台账）。

---

## §0 范围与原则

### 0.1 两部分工作

| 部分 | 内容 | 来源 |
| :-- | :-- | :-- |
| **A. 原 Phase 8** | enum 在 reflect/元数据面的身份：`kind` 5 处落点、`variants()`（name/tag/value）、READMEs 文档 | `feature-21-progress.md:159-162`、`question.txt` #26 |
| **B. 降级拯救** | 元数据表整表扩展、reflect 类型族、编译期方法、`#where` 消费者、注解器目标、类型位求值、泛型精确化 | `scripts/spec-compliance-audit.md` §4 的 B1–B10 |

### 0.2 原则

1. **零降级**：审查报告里所有 🟡/❌/⚠️ 条目，要么在本计划修掉，要么**改规范**（需主人裁定），不允许「实现单方面降级」。
2. **依赖顺序**：元数据表（B1）→ reflect 类型族（B2/Any）→ 消费端（variants/Entry/metadata）→ 语法形态（B3/B4/B5）→ 求值面（B7/B8）→ 文档。
3. **每阶段可独立回归**：全量单测 + `Examples` 17/17 + `example/test.aura` md5 不变。
4. **既有行为不回退**：当前 1848 全绿，任何阶段完成后必须 ≥ 基线。

### 0.3 已裁定、不在本计划范围

| 项 | 裁定 | 依据 |
| :-- | :-- | :-- |
| `§8.6.2` 文本展开（无括号插入） | **实现按 AST**（`#N*2`=14 正确）；只改文档 | 主人 2026-12-02 |
| `§4.3` 可挂载点含 `#type`/`#fun` | **已裁定为残留**；按 §6.2 四目标 | feature-21 §8 B-01 + 主人确认 |
| `reflect.kind` 改造成 Aura 枚举（#26） | **不做**（runtime↔生成代码循环依赖）；`kind` 保持 string + 加 `"enum"` | D1=A |
| `Entry.kind` / `Target.kind` 改枚举 | **不做**（混合值域，独立重构） | D2=A |

---

## §1 事实基础（F1–F37，行号 = 2026-12-02/03 实测）

### 1.1 原 Phase 8 相关（enum 面）

| # | 事实 | 依据 |
| :-: | :-- | :-- |
| F1 | `semTypeKind`（`SemAnalyzer.cpp:628-636`）：`EnumSemType → "record"` | 实测 ✅ |
| F2 | `kindNameOf`（`runtime/builtin/reflect.cpp:37-48`）无 Enum 分支 ⇒ 运行期 enum 返回 `"prim"` | 实测 ✅ |
| F3 | `TypeKindBits::Enum = 1u << 9`（`meta.h:33`）；`CodeGen.cpp:795-796` 已正确发 bit9 | 实测 ✅ |
| F4 | `Evaluator.cpp:351`（`kindNameOfInfo`）、`:487`（`evalReflectTypeOf`）、`:1054`（`#reflect.type`）三处对 enum 返回 `"record"` | 实测 ✅ |
| F5 | `reflect.aurai`（31 行）无 `VariantSpec` / `variants()` / `type_of` | 全文已读 |
| F6 | `EnumSemType::variants`（`SemType.h:103`）+ `EnumVariantSem`（`:82-90`：name/intValue/valueType/valueExpr） | 已读 |
| F7 | `DeclEnum.cpp:399-408` 的 `_Tag`：形态 1 = `intValue`、形态 2 = 下标 | 已读 |
| F8 | `MetaMerger`（`MetaCollect.h:212-256`）无 variants 通路 | 审查 P0-1 复核 |
| F9 | `BuiltinRegistry.h:298-303` 无 `VariantSpec` 映射 | 审查 P0-2 复核 |

### 1.2 降级缺口（合规审查 + 本鲸鱼娘抽查）

| # | 事实 | 依据 | 审查判定 |
| :-: | :-- | :-- | :-: |
| F10 | `MetaEmit.cpp:206` 把 `owner/params/paramCount/returnType` **恒填 `nullptr, nullptr, 0, nullptr`** | 已读 | 🟡 P0-2 |
| F11 | `MetaEmit.cpp:245-246` 把 `fields/methods/typeParams` **恒填 `nullptr, 0`** | 已读 | 🟡 P0-2 |
| F12 | `Any` 只有 `type_ + int64_t asInt`（`reflect.h:58-67`） | 已读 | 🟡 C1 |
| F13 | `Entry`（`reflect.cpp:93-113`）只暴露 `name()`/`kind()`，**读不到挂载字段值**（`AnnotEntry.fieldValues` 未暴露） | 已读 | 🟡 |
| F14 | `callable()` 恒 false（`reflect.cpp:144-147`：无 bit11 Fun 生产者） | 已读 | 🟡 |
| F15 | `invoke` 只支持函数 + 16 个实参 + 全 I64（`reflect.cpp:149-178`）；method 条目直接 throw | 已读 | 🟡 |
| F16 | `type_of` 在 `builtins/reflect.aurai` **0 命中**（无运行期 `type_of`） | grep | ❌ |
| F17 | `DeclIndex.cpp:95` 对 `isComptimeMethod` 直接 `continue` ⇒ `#X` 方法永不入索引 | 已读 | ❌ P0-3 |
| F18 | `mountWhere`（`#where`）只被 `#type` 的挂载记录消费（`MetaMountChecker.cpp:237,245`、`EvalPass.cpp:219-221`）⇒ `#fun` 上失效 | 审查 | ❌ P0-4 |
| F19a | `#type`/`#fun` 上的 `#X{...}`（`MetaConstructExpr` 构造前缀）被**静默丢弃**：`EvalPass.cpp:151` 对 `isComptimeDecl` 直接 `continue` | 已复核 | 🟡 |
| F19b | `#type`/`#fun` 上的**注解器**前缀**已报错**（`AnnotatePass.cpp:56-63`，D9 文案「annotators are only supported on 'fun' in Phase 6」）——**不是静默**（out.md §1 纠正） | 已复核 | 🟡 |
| F20 | 注解器只能贴 `fun`（`AnnotatePass.cpp:60,65-72`）；不支持泛型目标、默认参数 | 审查 | 🟡 |
| F21 | interface 目标挂载**已报错**（`MetaMountChecker.cpp:241-243`：`annotating an interface is not supported in Phase 5 (recorded gap D18)`）——「不静默」已满足，待定的是「实现 or 维持报错」（out.md §1 纠正） | 已复核 | 🟡 |
| F22 | `target.func()` 生成**形参传递**闭包（`QuoteSubstitute.cpp:199-223`）；同名局部变量命中 `shadowed(targetParam_)`（`:205`）时 **`target.func` 不展开**（走兜底递归），**不是**「实参被遮蔽」 | 已复核 + **D8** | ✅ |
| F23 | 类型位置求值缺失：`EvalPass::walkDecl` 不遍历类型槽；`ExpandConst::typeSlot` 是叶 ⇒ `[0; #n]` / `#fixed(int,16)` 不求值 | 审查 | ❌ |
| F24 | `implHas` 只比裸接口名（`MetaMountChecker.cpp:115-120`）；`recordImplIfaces_` 是 `map<string,set<string>>` | 已读 | 🟡 |
| F25 | 内置标量白送 `Comparable`/`Stringer`（`builtinImpl`：`int`/`float`/`bool` → `Comparable`；`string` → `Comparable` + `Stringer`）—— 规范 §11 未写此豁免 | `MetaMountChecker.cpp:98-107` | ✅ **D9 保留** |
| F26 | `ModuleExports::types` 不带 where ⇒ 跨模块泛型 `type` 的约束不检查（载体现状：`ModuleManager.h:38-47`，`types` = `unordered_map<string, unique_ptr<SemType>>`） | 已读 | 🟡 |
| F27 | `Callable` 标注形态被 `callableOriginsFromType` 剔除成 erased（`SemTypeUtils.cpp:636-637`） | 已读 | 🟡 |
| F28 | `recordImplIfaces_` 不跨模块（`DeclChecker.cpp:238-247`） | 已读 | 🟡 |
| F29 | `TypeKindBits` 无 `array/optional/union/iterator/generic_instance` 的 `TypeInfo` 生产者：`kTypeTable` 只收用户声明类型（`CodeGen.cpp:782-802`），内置 4 标量在 `reflect.cpp:30-33` 的 `kBuiltinTypes`（**不在** `kTypeTable`） | `CodeGen.cpp:798-800` | 🟡 C8 |
| F30 | `Any` 无 Aura 侧构造路径（无隐式装箱） | `reflect.h:86` | 🟡 C2 |
| F31 | `READMEs/17`「运行期 collect 可读挂载」的表述夸大（实际只能读 `name/kind`）：真实位置 = `:424`（「可在**运行期**读出挂载表」）与 `:514`（「运行期 `collect` 可读（5b）」）；**:538-541 是「类型名非限定/可见性/Any 5b/零成本」另四条**（v4 复审纠正：原稿写 :538-541 是**错的**） | 已复核 | 文档 |
| F32 | 编译期 `#reflect.Type` 视图：值里**有** `name/kind/id` 三字段（`makeTypeView`，`Evaluator.cpp:64-71`），但 `callMethodOn` 只实现 `name`/`kind`（`:1089-1097`）⇒ `id` 只能以**字段**读（`evalMember`，`:546-570`），`fields()/methods()/params()` 完全不可用 | 已复核 | 🟡 |
| **F33** | **P1-1 探针实测（2026-12-03）**：多文件（External）模式把**所有模块的 collector 合并成一张全局表**（`main.cpp:695` 每模块 External + 汇总段 → `emitMetaImpl`）；`kTypeTable` 里 enum 行**只由声明它的模块**产出，导入方**不产生重复行**；行名 = **裸名**（`"Color"`，非 `a.Color`） | `scripts/f21_p8_probe_enum_import/out/aura.meta.cpp:27-30` | ✅ 实测 |
| **F34** | 导入 enum 在**导入方**的 `enumTypes_` 只经「带命名空间前缀的**标注**」惰性装填（`DeclEnum.cpp:96-104`，键 `a.Color`），且**不进 `registeredTypes_`** ⇒ 既不产生重复 `kTypeTable` 行，也不决定变体表内容 | 已读 + F33 探针 | ✅ |
| **F35** | `TypeInfo` **无命名空间字段**（`meta.h:76-83` 只有 name/kind/desc/fields/methods/typeParams）⇒ 跨模块同名类型在合并表里**无法区分**；`MetaTypeRec.nsName` 在 `CodeGen.cpp:797` 已备 | 已读 | 🟡 设计缺口 |
| **F36** | `recordImplIfaces_` 类型 = `map<string, set<string>>`（`SemAnalyzer.h:643`）；记录侧只存 `m->implInterface`（裸名），**丢弃** `MethodDecl::implTypeArgs`（`Stmt.h:663-664` 有该字段） | 已读 | 🟡 |
| **F37** | `FuncExport.where`（`ModuleManager.h:32`）是跨模块 where 的**既有先例**（载体 = 依赖模块 AST 常驻的 `const WhereClause*`，`SemAnalyzer.cpp:363/368` 消费）；`ModuleExports` 的**类型**侧没有同款字段 | 已读 | 🟡 |

---

## §2 设计裁定（总表）

| 编号 | 裁定 | 详见 |
| :-: | :-- | :-- |
| **D1** | `kind` 保持 `string` + 加 `"enum"`（不改 Aura 枚举） | `feature-21-phase8-decisions.md` §D1 |
| **D2** | `Entry.kind` / `Target.kind` 不动 | §D2 |
| **D3** | `VariantSpec.value()` **完整实现**（禁止 int-only） | §D3 + `reflect-any-design.md` |
| **D4** | 形态 3 Parser 专用诊断**不做** | §D4 |
| **D5** | 变体表发射门控 = `if (reflectUsed)` | §D5 |
| **D6** | 跨模块 variants **做装填，不降级**（P1-1 实测后精确化为「表层面天然满足 + 名字冲突需限定名」） | §D6 |
| **D7** | 测试新建两个文件 | §D7 |
| **D8** | F22：`target.func()` **采纳实现**（实参 = 形参**当前值**，实时读取），只补文档 | §D8 |
| **D9** | F25：内置标量表**保留全部四项**（`int`/`float`/`bool` → `Comparable`；`string` → `Comparable`+`Stringer`），写进文档 | §D9 |
| **A1** | `Any` 能推断 ⇒ 编译期替换为具体类型（不产生 Any） | `reflect-any-design.md` |
| **A2** | 推断不出 ⇒ 运行期 Any + 首次定型 | 同上 |
| **A3** | 定型后不可换类型（`[2,"d"]` ⇒ 联合 `int\|string` 允许） | 同上 |
| **A4** | 所有可推导类型都能装箱（禁「无 TypeInfo ⇒ 报错」） | 同上 |
| **B6** | 无括号插入按 AST（实现不变，只改文档） | `out.md` 裁定 |
| **B-01** | `#type`/`#fun` 可挂载点是残留，按 §6.2 四目标 | 已裁定 |

---

## §3 分期（阶段 0 → 7，每阶段可独立回归）

```
阶段 0  kind = "enum"（5 处，独立小修）                       ← 原 Phase 8 A 的前半
阶段 1  B1 元数据表整表扩展（params/owner/fields/methods）     ← 降级拯救地基
阶段 2  B2 reflect 类型族 + Any v2（A1–A5）                   ← 降级拯救核心
阶段 3  enum 变体表 + variants() + value() + 文档              ← 原 Phase 8 A 的后半（依赖 1/2）
阶段 4  B3 编译期方法（形态 5/6）                              ← 降级拯救
阶段 5  B4 #where 消费者 + B5 注解器目标/target.func           ← 降级拯救
阶段 6  B7 类型位求值 + B8 泛型精确化                          ← 降级拯救
阶段 7  B10 文档收尾（READMEs 全面对齐）                        ← 收尾
```

---

### 阶段 0：`kind` = `"enum"`（5 处代码落点 + 1 处注释）

**目标**：编译期与运行期两条路径的 `kind()` 对 enum 都返回 `"enum"`。

| # | 文件:行 | 改动 |
| :-: | :-- | :-- |
| 1 | `src/Sema/SemAnalyzer.cpp:630` | `EnumSemType → "enum"`（原 `"record"`） |
| 2 | `src/CompileTime/Evaluator.cpp:351` | `case K::Enum: return "enum";` |
| 3 | `src/CompileTime/Evaluator.cpp:487` | `case Value::Kind::Enum: ... kind = "enum";` |
| 4 | `src/CompileTime/Evaluator.cpp:1052-1055` | `TypeIndex` 命中时判 `te->decl` 是否 enum（`TypeDecl::type` 是 `EnumTypeExpr`）⇒ `"enum"` |
| 5 | `runtime/builtin/reflect.cpp:37-48` | 加 `if (k & TypeKindBits::Enum) return "enum";`（放 Record 前） |
| 6 | `src/Sema/SemAnalyzer.h:229-230` | 注释加 `enum` |

**测试**：T1（`#reflect.type(#Color).kind()` == `"enum"`）、T2（`type_of(<enum 值>)`）、T3（`by #f` 谓词里，含负例）、T4（`#reflect.type(#Tag).kind()` 仍 `"type"`）、T5（运行期 `reflect.type("Color").kind()`）、T6（`Entry.kind()`）、**T7（`#reflect.Target.params[*].type.kind()` 对 enum 形参 == `"enum"` —— 0.2 路径收口：`parseTypeInfo` 需经 `TypeIndex` 判 enum）**。

**出口**：5 条 kind 路径全为 `"enum"`（T7 使 0.2 可达）；1848 + 7。

---

### 阶段 1：B1 元数据表整表扩展

**目标**：让 `SymbolInfo` / `TypeInfo` 的 `params` / `owner` / `returnType` / `fields` / `methods` / `typeParams` 真正有值，而不是 emit 时恒填空。

**改动**（**v5：吸收 v4 复审的 2 个 P0**——`methods` 不能取 `kSymbolTable` 连续段、`offsetof` 在 External 表 TU 里类型不可见）：

> 既有契约（`runtime/meta.h:59-60,62-74,76-83`）：
> ```cpp
> struct ParamInfo  { const char* name; const TypeInfo* type; bool is_gc; };
> struct FieldInfo  { const char* name; const TypeInfo* type; uint32_t offset; bool is_gc_pointer; };
> struct SymbolInfo { ...; const TypeInfo* owner; const ParamInfo* params; uint32_t paramCount;
>                     const TypeInfo* returnType; ... };
> struct TypeInfo   { ...; const FieldInfo* fields; uint32_t fieldCount;
>                     const SymbolInfo* methods; uint32_t methodCount;
>                     const TypeInfo* const* typeParams; uint32_t typeParamCount; };
> ```
> `MetaSymbolRec` **已有** `ownerName`（`MetaCollect.h:38`）与 `nsName`（`:39`，**C++ 命名空间** `aura_mod_a`），且 `CodeGen.cpp:916/942` 已在收集 —— **不得重复声明**（会 redefinition 编译错）。

| v3/v4 错误设计 | v5 修法 |
| :-- | :-- |
| `MethodRec{name,symbolName}` 新表、或 `methods` 指向 `kSymbolTable` 连续段 | **两个都不行**：符号行按 `program.decls` 序分两支追加（函数 `CodeGen.cpp:904-924`、方法 `:934-948`），同一 owner 的方法被自由函数**隔开** ⇒ 无连续段可指。改为**每类型一段** `kMethodTable[]`（元素 = `SymbolInfo`，复制该 owner 的符号行；`TypeInfo.methods` 指向段首） |
| 重排 `kSymbolTable` 让方法连续 | **禁止**：`meta.h:118-133` 钉死 `symbolIdx = kModuleBase[module] + seqInModule ≡ 全局 index`（`frameSeqOf_`/`FrameGuard` 帧号依赖它）；重排会让帧号错位 |
| `typeParams` 为名字字符串数组 / 指向 `&kTypeTable[i]` | **声明级 = 0 条**：泛型形参不是类型（无 `TypeInfo`），只有**实例**才有实参。实例行由阶段 2 的 `kContainerTypeTable` 承载，其 `typeParams` 指向 `{&int, &string}` 等**具体类型** |
| `ParamRec.hasDefault` | `ParamInfo` **末位追加** `bool has_default`（`reflect_tables.cpp` 弱表 + `MetaEmit` 渲染）—— B1 的一部分，不降级 |
| `FieldRec.isPointer`（无 offset） | `FieldInfo.offset` 用 `offsetof(<C++ record>, <field>)` 填充（编译期常量）；**但 External 模式必须先解决类型可见性（见下）** |

**P0-新2：`offsetof` 在多文件模式的可见性（v4 复审实证）**

探针产物证明：`out/aura.meta.cpp:1` 只 `#include "aura.meta.h"`，而 `aura.meta.h:1-13` 只有 `extern`；record 定义在 `out/a.aura.h:4-14`，只有 `a.aura.cpp:1` include 它 ⇒ **表 TU 里 record 类型未声明**，`offsetof` 直接编不过。

修法（必做，二者取一，本稿选 A）：

- **A（选）**：`MetaEmit::emitMetaImpl` 在表段之前，按模块序 `#include "<modStem>.aura.h"`，并补 `#include <cstddef>`（`offsetof`）。
  - `modStem` 的准确来源：`main.cpp:708` 的 `moduleKeyOfPath(mod->sourcePath)`，header 落在同目录 `<outDir>/<modStem>.aura.h`（`:709`）；`aura.meta.cpp` 与它在**同一个 `outDir`** ⇒ include 只需文件名（`outDir` 的赋值点见 `main.cpp` 的 `compileMultiFile` 开头，实施时以实际变量为准）。
  - **注意**：`MetaCollector` 构造第 2 参是 `sanitizeId(moduleKeyOfPath(...))`（`main.cpp:685-686`，`MetaCollect.h:133-134`），**不是** header stem（`sanitizeId` 会改字符：`ModuleManager.cpp:327/390`）⇒ 需给 `MetaCollector` 加第 3 个**带默认值**的参数 `headerStem`（或 setter），由 `main.cpp` 传**原始** `modStem`，`MetaMerger::addModule` 记录并在 `emitMetaImpl` 使用。
  - Inline（单文件）模式类型定义就在同 TU，无需 include（`emitTablesInline` 不变）。
- B：`kFieldTable` 就近落在各 `<modStem>.aura.cpp`（表定义分散 ⇒ 需 `extern` 段拼接，改动面更大）。

两个附加约束（实测依据）：

- record 派生 `aura_rt::GcObject`（`DeclGen.cpp:89`）⇒ **非 standard-layout**，`offsetof` 属「条件支持」，GCC 会报 `-Winvalid-offsetof` 警告 ⇒ 表段外层加 `#pragma GCC diagnostic ignored "-Winvalid-offsetof"`（先例：`array.tcc:871-877`），不得靠全局 `-w` 掩盖。
- **泛型 record**（`template<typename A, typename B> struct Pair`，`DeclGen.cpp:80-89`）**声明级没有布局** ⇒ 声明级 `TypeInfo` 的 `fieldCount = 0` / `methodCount = 0` / `typeParamCount = 0`；字段偏移与方法只在**实例**（`Pair<int,string>`）上可算，归阶段 2 的 `kContainerTypeTable` 条目（`offsetof(Pair<int, string>, x)` 合法）。这是**唯一自洽的语义**（布局随实参变化），不是降级。
- `FieldInfo` 四字段聚合：省略**尾部**成员是合法的（零初始化），但 `offset` 是第 3 个字段 ⇒ `{ "x", &ti }` 会**静默**得到 `offset = 0`（不报错、错值）；必须写全四值（既有 `kTypeTable` 五值/九字段错配的同类坑）。

**P0-1（终审）：内置 4 标量的 `TypeInfo` 必须能被生成表取址**

实测（`reflect.cpp:16-33`）：`kBuiltinInt/kBuiltinFloat/kBuiltinBool/kBuiltinString` 定义在 **匿名 namespace** 内，`reflect.h`/`meta.h` 都没有导出 ⇒ 生成的 `aura.meta.cpp`（`namespace aura_rt::meta`）**无法引用**；而 `F29` 已确认它们不在 `kTypeTable` ⇒ `typeIndexOf_` 也映射不到。若不修，内置标量字段/参数的 `FieldInfo.type`/`ParamInfo.type` 只能填 `nullptr`（`Field.type()` 返回 `Type{nullptr}`），违反「禁止降级」。

**修法（选方案 3，改动最小且语义最稳）**：

1. `runtime/meta.h`（`namespace aura_rt::meta`）新增 4 条 extern 声明：
   ```cpp
   extern const TypeInfo kBuiltinInt;
   extern const TypeInfo kBuiltinFloat;
   extern const TypeInfo kBuiltinBool;
   extern const TypeInfo kBuiltinString;
   ```
2. **定义移到 `runtime/builtin/reflect_tables.cpp`**（与其它 `k*Table` 同一 TU；**不加 weak**——内置类型不可被覆盖，重复定义就是 bug），kind 分别 = `TypeKindBits::Prim`（int/float/bool）、`Str`（string），其余字段 `nullptr/0`；`auraName` 留 `nullptr`（裸名匹配足够）。
3. `runtime/builtin/reflect.cpp`：删掉匿名 namespace 里的 4 条定义，`kBuiltinTypes[]` 改指向 `meta::kBuiltinInt` 等（`typeByName` 行为不变）。
4. 生成表的引用：在 `namespace aura_rt::meta` 内直接写 `&kBuiltinInt`（无需 include `builtin/reflect.h`）；`MetaMerger`/`MetaEmit` 对「内置标量类型名」映射到这四个符号名。
5. 测试补断言（见 T7/T8）：`int` 字段的 `FieldInfo.type != nullptr && Field.type().name() == "int"`。

1. `runtime/meta.h`：`ParamInfo` **末位追加** `bool has_default;`（默认 `false`）
   - **P1-6 裁定：追加到末位，不改既有字段序** ⇒ 既有聚合初始化 `{ name, type, is_gc }` 仍合法（尾字段零初始化）。
   - **实测佐证（2026-12-03 grep）**：`ParamInfo`/`FieldInfo` 在 `runtime/`、`test/`、`src/` 全仓**零处聚合初始化**（只有 `meta.h:59-60` 定义 + `meta.h:68` 指针字段）⇒ 追加 `has_default` 无需同步任何既有构造点。
   - 渲染/兜底点：`runtime/meta.h:59`（声明）、`src/CodeGen/MetaEmit.cpp`（新增 `kParamTable`/`kFieldTable`/`kMethodTable` 渲染）、`runtime/builtin/reflect_tables.cpp`（新表 weak 兜底）。
2. `runtime/builtin/reflect_tables.cpp`：新表弱表（`kParamTable`/`kFieldTable`/`kMethodTable` + 计数）
   - `runtime/meta.h` 同步加 `extern const ParamInfo kParamTable[]; extern const uint32_t kParamCount;`（`kFieldTable`/`kFieldCount`、`kMethodTable`/`kMethodCount` 同款）——**先 extern 后定义** ⇒ 表在文件里的渲染顺序与互相引用（`kSymbolTable` 行引用 `kParamTable`、`kTypeTable` 行引用 `kFieldTable`/`kMethodTable`）**解耦**；`&kTypeTable[i]` 也依赖 `meta.h:115` 既有的 `extern` 声明（未知边界的 extern 数组可被取址/加减，既有 `reflect.cpp:54` 已在用）。
3. `src/CodeGen/MetaCollect.h`（**只在既有结构上追加，不重复 `ownerName`**）：
```cpp
struct ParamRec { std::string name; std::string typeName; bool isGc = false; bool hasDefault = false; };
struct FieldRec { std::string name; std::string typeName; bool isGcPointer = false; };

struct MetaSymbolRec {
    // ...既有（含 ownerName / nsName）...
    std::string returnTypeName;
    std::vector<ParamRec> params;
};
struct MetaTypeRec {
    // ...既有...
    std::string auraQualifiedName;    // Aura 限定名（文件 stem + "." + type，如 a.Color）——阶段 3 的 TypeInfo.auraName 来源
    std::vector<FieldRec>    fields;  // 非泛型 record 才有内容（D10）
};
```
   - **字段的 `is_gc` / `is_gc_pointer` 来源**（v6 补齐，不凭猜）：`ParamRec.isGc` 取形参 `SemType` 的 `isHeapSemType(...)`（与 `ExprClosure.cpp:58` 同判据）且**排除接口视图**（`isIfaceView` 的 `self` 是指针但类型是值视图）；`FieldRec.isGcPointer` 取字段 `SemType` 的 `isHeapSemType`（`DeclGen.cpp:91-92` 的 `ptrFields` 收集点已有同款判定，直接复用其结果更省事）。
   - **不新增 `MetaSymbolRec.methods`**：`kMethodTable` 的「每类型一段」在**渲染期**由 `MetaMerger` 已有的符号记录按 `ownerName` 分组即可（`ownerName` 是既有字段，`CodeGen.cpp:942` 已收集）⇒ 单一真源，避免两处维护。
4. `src/CodeGen/CodeGen.cpp`：收集 `params`（name/类型名/isGc/hasDefault）、`returnTypeName`、`fields`（`ownerName` 已在 `:942` 收集，不重复加）
5. `src/CodeGen/MetaEmit.cpp`（**在 `MetaMerger::finalize()` 之后渲染**，此时 `index` 已分配 ⇒ 可用 `&kTypeTable[<index>]`）：
   - `kParamTable[] = { { "a", &<TypeInfo>, false, false }, ... }`（四字段）
   - `<TypeInfo>` 的取址规则（**P0-1 后不再有「填 nullptr」的借口**）：用户类型 → `&kTypeTable[i]`；**内置标量 → `&kBuiltinInt`/`&kBuiltinFloat`/`&kBuiltinBool`/`&kBuiltinString`**（`aura_rt::meta` 内裸名引用）；容器/泛型实例 → `&kContainerTypeTable[j]`；只有 `void` 返回值与「未知类型」才允许 `nullptr`。
   - `kFieldTable[] = { { "x", &<TypeInfo>, static_cast<uint32_t>(offsetof(<ns>::<Record>, x)), <是否GC指针> }, ... }`（四字段；<ns> 是 **C++ 命名空间**，取 `MetaTypeRec.nsName`，如 `aura_mod_a::Point`；成员名必须与 `DeclGen.cpp:97` 的 `safeName(f.name)` 输出逐字一致）
   - `kMethodTable[] = { { "Point.move", ..., SymbolKind::Method, &kTypeTable[i], params/returnType, flags, thunk }, ... }`（每个有方法的类型**连续一段**；`TypeInfo.methods = kMethodTable + off`，`methodCount` = 本类型方法数）
   - `kTypeTable` 行：`fields → kFieldTable + off`；`methods → kMethodTable + off`；`typeParams → nullptr`（声明级 0）
   - `kSymbolTable` 行：`owner → &kTypeTable[i]`/`nullptr`；`params → kParamTable + off`；`returnType → &kTypeTable[i]`/`nullptr`
6. `MetaMerger`：合并三张新子表（前缀和）+ **新增 `typeIndexOf_`（C++ 名 & Aura 名 → index）** + **每模块 header stem 列表**（供 External include）
7. `MetaEmit::emitMetaImpl`：文件头按序 `#include "<modStem>.aura.h"` + `#include <cstddef>` + `-Winvalid-offsetof` pragma 包裹
   - **落地补项（阶段 1 实施裁定 A，2026-12-03）**：生成模块头必须在 include 块之后发 `#pragma once` —— 否则 `aura.meta.cpp` 同时 include 两个模块头、而 `main.aura.h` 传递 include `a.aura.h` ⇒ `struct` 重定义（`g++ -fsyntax-only out/aura.meta.cpp` 实测必红）。**不能放首行**（`test_codegen_meta.cpp:483-485` 断言 header 前缀逐字节 = `#include "aura.meta.h"\n`）。

**测试**：T7（非泛型 record 行 `fieldCount > 0`，且**内置标量字段的 `FieldInfo.type` 非空、`Field.type().name()=="int"`**）、T8（fun 行 `paramCount > 0`，且内置标量形参的 `ParamInfo.type` 非空）、T9（method 行的 `name` **逐条**等于 `"Point.move"` 形态、`owner` 指向类型、`methodCount` 等于该类型方法数）、T9b（`FieldInfo.offset` 与运行时 `offsetof` 实测一致）、T9c（**多文件 External 模式的表 TU 能编过**——即 P0-新2 的回归）。

**出口**：三类新表非空且计数正确；External 模式生成的 `aura.meta.cpp` 可独立编译；1848 + 5。

> **风险**：`MetaEmit` 的零长度数组（C++ 禁）——每张表空时发占位单条（既有 `kAnnotTable` 先例）。

---

### 阶段 2：B2 reflect 类型族 + `Any` v2

**目标**：运行期 `reflect` 库对齐规范 §10.2；`Any` 成为「类型已知统一表示」。

**关键设计（v3 审查 P0-2 / P0-3）**：

**P0-2：`Any` 的 GC 契约（三条路径都必须覆盖）**

`Any` 是「值类型 + 内含 `GcObject* p`」，GC 必须能扫描/重写它。三条路径：

| 路径 | 机制 | 落点 |
| :-- | :-- | :-- |
| `Array<Any>` | `ArrayChunk<T>::desc()` 走「值类型含指针」分支：`InlineArrayField{ offset=sizeof(ArrayChunk), lengthOffset=offsetof(ArrayChunk,used), isPtrArray=false, elemStride=sizeof(Any), elemGCOffset=offsetof(Any, v.p) }` | `runtime/builtin/array.tcc:870-909`（现有 `is_pointer_v` / `is_iface_view_v` 两分支后、普通值分支前） |
| `Optional<Any>` | `Optional<T>::desc()` 的 `ptrFieldOffsets = { offsetof(Optional<Any>, value_) + offsetof(Any, v.p) }` | `runtime/builtin/optional.h:33-58`（现有三分支的「值视图子偏移」同款） |
| 栈上 `Any` 局部变量 | 声明后立刻发 `aura_rt::GcRootHandle<GcObject*> __gcroot_<n>(<var>.v.p);` —— **Ref 模式**复用既有 `GcRootHandle(T& ref)`（`runtime/gc/gc.h:90-96`；它把 `ptr_ref_` 指到 `Any::v.p` **的地址**，后续 `a = <新 Any>` 改的是同一地址 ⇒ GC 读到新值，无悬垂） | `CodeGen::genLetStmt`（`StmtLet.cpp:41`）在 `auto <var> = …;` 之后；协程体走同一函数 ⇒ 同一落点覆盖；**A1 已在编译期替换为具体类型时不发**（那时不是 Any） |

**`Any` 的 GC 边界（写清，不留到实施时猜；v7 按终审 P1-2 补全五条）**：

- **函数参数** `fun f(a: Any)`：形参在帧内，`v.p` 无 root ⇒ `genFunDecl`（`DeclFun.cpp:59`）在绑参之后，对每个 `Any` 形参发 `GcRootHandle<GcObject*> __gcroot_p<i>(a.v.p);`（Ref 模式）。
- **返回值**：`return <Any 表达式>` 时装箱值在临时区、GC 可能在其间发生 ⇒ `genReturnStmt`（`StmtControl.cpp:28`）对 `Any` 返回类型改发 `Any __ret = <expr>; GcRootHandle<GcObject*> __gcroot_ret(__ret.v.p); return __ret;`。
- **runtime 内部临时**：`VariantSpec::value()` 的 `_valgetter_*` 返回 `Any` → 装进 `Optional<Any>` 之间存在**装箱窗口** ⇒ getter 实现内用 `GcRootHandle<GcObject*>` 保护该窗口（落点 `runtime/builtin/reflect.cpp` 的 `value()`/getter）。
- **闭包捕获** `Any`：捕获项是**副本**，副本在闭包对象的存储里、没有自己的 root handle ⇒ 闭包工厂里对捕获的 `Any` 成员同样发 `GcRootHandle<GcObject*>(__closure-><member>.v.p)`（Ref 模式，地址稳定）；T16b 覆盖「捕获后触发 GC」。
- **`Any` 作为 record 字段**：不加 root handle（随 record 活）⇒ record 的 `TypeDescriptor.ptrFieldOffsets` 要加 `offsetof(Rec, f) + offsetof(Any, v.p)`（与 `GcPtrLayout<Any>` 同源，见下方 trait）。

**统一判据（避免三处各写一套）**：新增 trait（`runtime/types.h` 或新建 `runtime/gc/ptr_layout.h`）：

```cpp
// feature-21 Phase 8：值类型内 GC 指针布局（接口视图 / Any / Variant 共用）
template <class T> struct GcPtrLayout {
    static constexpr size_t count = 0;
    static constexpr const size_t* offsets() { return nullptr; }
};
// is_iface_view 特化：{ offsetof(T, self) }
// Any 特化：       { offsetof(Any, v.p) }
```

`ArrayChunk<T>::desc()` 与 `Optional<T>::desc()` 各加一条 `else if constexpr (GcPtrLayout<T>::count > 0)` 分支，用 `GcPtrLayout<T>::offsets()[0]` 组合到 `elemGCOffset` / `ptrFieldOffsets`。

**P0-3：装箱的 `TypeInfo` 寻址（运行期查找）**

`CodeGen` 的函数体生成发生在元数据收集/`MetaMerger::finalize()` **之前**，`&kTypeTable[i]` 的 `i` 未知 ⇒ **不生成静态地址**，改生成运行期查找：

```cpp
// runtime/builtin/reflect.h（新增公共 API）
const meta::TypeInfo* typeInfoOf(std::string_view name);   // 查 kBuiltinTypes → kContainerTypeTable → kTypeTable
```

装箱产物：`Any{ aura_rt::reflect::typeInfoOf("Point"), Kind::I64, 5 }`。
`VariantSpec::value()` 的 `typeByName(valueTypeName)` 同源（P1-4 一并解决）。

**P1-4：`typeByName` 必须扩到容器表（A4 的落点），且不另造第二套查找**

现状（`reflect.cpp:49-64`）：`typeByName` 在**匿名 namespace** 内，只查 `kBuiltinTypes`（4 标量）+ `kTypeTable`（用户类型）。因此：

1. `reflect.cpp` 的 `typeByName` 追加第三个循环：`kContainerTypeTable`（`0..kContainerTypeCount`，`meta.h` 新 extern 声明）。
2. `reflect.h` 暴露公共 `typeInfoOf(name)`，实现**直接转调** `typeByName`（一个查找逻辑、两个入口），签名 `const meta::TypeInfo*`。
3. **A4「所有可推导类型都能装箱」的兜底**：`list/optional/union/fun` 由 `kContainerTypeTable` 覆盖（阶段 2 第 6 步）；**匿名 record**（无 `canonicalName`，进不了 `kTypeTable`）同样进 `kContainerTypeTable`（按 `codegenQualifiedAuraTypeName` 同款合成名）。
4. `typeInfoOf` 的**兜底（v7 按终审 P1-3 收紧）**：**收集面必须完备**——CodeGen 对所有 `AnySemType` 装箱点及其**递归 inner**（list 元素、optional 元素、union 各分支、泛型实参、匿名 record）都产出 `kContainerTypeTable` 条目 ⇒ 正常路径下 `typeInfoOf` **不应**返回 `nullptr`；一旦返回 = **收集遗漏 = 编译器内部 bug** ⇒ `Debug` 下 `AURA_ASSERT(false && "Any packing site not collected")`，`Release` 下返回一张**静态** `kUnknownTypeInfo`（`{ "<unknown>", 0u, nullptr, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr }`，`name` 非空）。**禁止**在函数内临时合成（`const TypeInfo*` 必须长存）。落点：`reflect_tables.cpp` 的静态常量 + design §7；T20b/T15b 断言正常路径不命中 `"<unknown>"`。
性能：每次装箱一次线性查（enum/record 数量级小，可接受；后续可加缓存）。

**改动**：

1. `runtime/builtin/reflect.h` / `.cpp`
   - `Any`：四类 `{ type_; Kind{I64,F64,Ptr,Nonev}; union{i,f,p} }`（A1/A2；**完整结构 + `toCallArg`/`fromCallArg` 见 [`reflect-any-design.md`](reflect-any-design.md) §1**）
   - `Any::type()` 已有；补 `as_int/as_float/as_string/as_ptr`（A3 的读取面）；**不提供 `is_ptr()`**（规范 §10.2 的 `Any` 未定义该 API，值域判断走 `type().kind()/name()`）
   - `Entry`：暴露 `metadata()`（消费 `AnnotEntry.fieldNames/fieldValues`）、`params()`、`ret()`、`owner()`
   - `Type`：`fields()` / `methods()` 走阶段 1 的新表（不再是恒空）
   - `type_of`：Aura 侧签名按规范 §10.3 = `type_of(v) -> reflect.Type`；Phase 8 的**实参形态 = `Any`**（任意值经 A2/A4 隐式装箱进入），C++ 实现 `Type type_of(const Any&)` 直接取 `v.type_`
   - `callable()`：按 `TypeKindBits::Fun` 判定 —— **生产者在本阶段**（`kContainerTypeTable` 的 fun 类型条目，第 6 步；阶段 1 只产 `SymbolInfo` 函数行，不产 Fun 类型），不是「阶段 1 的 Fun 生产者」
   - `invoke`/`call`：放开 `I64/F64/Ptr`，支持 method 条目（接收者参数）
     - **接收者槽位定案（P2-4）**：`reflect.invoke(entry: Entry, args: [Any])` 的签名没有独立接收者参数 ⇒ **约定 `args[0]` = 接收者**（与 `meta.h:72-73` 的 `materialize(recvOrNull)` 「方法接收者放 `recvOrNull[0]`」一致）；`args[1..]` = 业务实参。`call(owner, name, args)` 同款。
   - **既有 `asInt` 使用点必须同批改（P2-2）**：`reflect.cpp:167` 的 `CallArg::of((*args)[i].asInt)` 与 `:176` 的 `r.asInt = result.v.i` 改为按 `Any::Kind` 分派（`I64/F64/Ptr`），否则新的四类 `Any` 在这两处仍被静默当 int。
2. `src/Sema/BuiltinRegistry.h`：`Any` 保持不透明；**新增隐式装箱**（装箱语义见本阶段 P1-5 与第 3–6 步）
3. `src/Sema/SemType.h`：`AnySemType{inner}`（`reflect-any-design.md` §1）
4. `src/Sema/Checker/Assignability.cpp`：`T → Any` 恒真；`Any → T` 按 inner
5. `src/CodeGen`：声明点替换（A1）+ 使用点装箱（A2）+ 动态 Any 首次定型
6. `runtime/meta.h` + `CodeGen`：`kContainerTypeTable`（list/optional/union/fun/**泛型实例**/**匿名 record** 的 TypeInfo，A4）
   - **实例的 `fields`/`methods`/`typeParams` 规则见 [`reflect-any-design.md`](reflect-any-design.md) §3.2 的三行表（对应 D10）**：泛型**声明**级全 0，泛型**实例**级全填（`offsetof(Pair<int, string>, f)` + `typeParams={&int,&string}`）。T15b 按该表断言。
   - 匿名 record 同样进本表（无 `canonicalName`，按源码限定名合成 `name`），保证 A4「所有可推导类型都能装箱」。
7. `builtins/reflect.aurai`：`Any` 的 `as_*` 方法、`Entry` 的 metadata/params/ret/owner、`type_of`
8. `runtime/builtin/reflect_tables.cpp`：新表 weak 兜底

**P1-5：`AnySemType` 的波及面（全部实测存在，不得只改三处）**

| 文件 | 需要处理 | 理由 |
| :-- | :-- | :-- |
| `src/Sema/SemType.cpp` | `equals` / `toString` / `clone` / `displayName` | `AnySemType` 自身的三件套；`inner` 参与相等与克隆 |
| `src/Sema/SemTypeUtils.cpp` | `isAssignable`、`containsUnboundGenericParam`、`applyGenericMap`、`callableOriginsFromType`（`:636-637` 的剔除逻辑不得把 `AnySemType` 当 erased） | 所有 SemType 消费的公用面 |
| `src/Sema/Checker/ExprInfer.cpp` | `let` 声明、形参、返回、数组字面量、`RecordExpr` 字段的推断写入点 | A1「能推断 ⇒ 替换」的判定在这里发生 |
| `src/CodeGen/TypeMap.cpp`（`mapSemType`，`:506`） | `AnySemType` 的 C++ 渲染（= `aura_rt::reflect::Any`） | 装载点 |
| `src/CodeGen/ExprGen.cpp` / `StmtLet.cpp` | `genExpr` / `genLetStmt` 的装箱与 A1 替换 | 使用点 |
| `src/Sema/BuiltinRegistry.h` | `Any` 保持不透明（既有）；新增**隐式装箱**由 Assignability 承担 | 现状 `reflect.h:86` 无构造入口 |

**P1-3：编译期 `#reflect.Type`（F32）归入本阶段**

`Evaluator.cpp:1089-1097` 的 `callMethodOn` 只实现 `name`/`kind`。本阶段补齐：

- `id()` → 返回 `obj.elems` 中的 `id`（`makeTypeView` 已带，`Evaluator.cpp:64-71`）；
- `fields()` / `methods()` / `params()` → 返回编译期 `List`（元素为 `\x1freflect.Field` / `\x1freflect.Symbol` / `\x1freflect.ParamSpec` 视图；后两者 Phase 5 已有视图种类，`Evaluator.cpp:375`、`:1033`）；
- 数据来源 = `TypeIndex`（`evaluator_->setTypeIndex`）里的声明骨架，**不是**运行期 `kTypeTable`（编译期还没有它）。

**测试**：T10–T20b（`Any` 四类装箱/读取；`[2,"d"]` 联合；`let a: Any = 5; a = "s"` 编译错；动态 Any 首次定型；`invoke` 四类；`Entry.metadata()`；`type_of`；`callable`；T20b = 编译期 `#reflect.Type.id()/fields()/methods()`；**T15b** = 泛型实例（`Pair<int,string>`）的 `kContainerTypeTable` 条目 `fields`/`typeParams` 非空，见 D10）。

**出口**：规范 §10.5 示例可写；1848 + 13。

> **范围最大的一阶段**。若拆，建议 2a（`Any` 四类 + 装箱）→ 2b（Entry/Type/type_of/callable/invoke）→ 2c（容器 TypeInfo）。

---

### 阶段 3：enum 变体表 + `variants()` + `value()` + 文档

**目标**：原 Phase 8 的 enum 消费面完整落地（依赖阶段 1/2 的表与 `Any`）。

**改动**：

1. `runtime/meta.h`：`VariantInfo { enumName; name; tag; valueKind; scalar; getter; valueTypeName; }` + `kEnumVariantTable`/`kEnumVariantCount`（**表结构与 `VariantsSpec::value()` 完整代码见 [`reflect-any-design.md`](reflect-any-design.md) §5**）
2. `runtime/builtin/reflect_tables.cpp`：weak 兜底
3. `src/CodeGen/MetaCollect.h`：`EnumVariantRec` + `MetaCollector` + **`MetaMerger` 合并（上轮 v2 审查 P0-1：`MetaMerger` 无 variants 通路，`MetaCollect.h:212-256`）**
4. `src/CodeGen/CodeGen.cpp:782-802`：收集 enum 变体（**P1-1 实测修正，原「`enumTypes_` 已含导入 enum」不准确**）
   - **`enumTypes_` 的真实装填面**（F33/F34）：本模块 `TypeDecl` 第一遍（`CodeGen.cpp:257-261`）+ 导入 enum 的**标注惰性**装填（`DeclEnum.cpp:96-104`，键 = 源码限定名 `a.Color`，不进 `registeredTypes_`）。**不存在**「导入 enum 全量装填」。
   - **跨模块变体表不依赖导入侧装填**：多文件 External 模式把所有模块的 collector 合并成**一张全局表**（F33，探针 `scripts/f21_p8_probe_enum_import/out/aura.meta.cpp:27-30`）；enum 行由**声明模块**产出、导入方不产重复行 ⇒ 导入方调用 `variants()` 时命中全局表。D6「做装填，不降级」由此**结构上满足**，无需新增导入装填通路。
   - **收集面 = `registeredTypes_`**（`CodeGen.cpp:782`，只含**本模块声明**类型；被 `fnNames` 过滤后）∩ `enumTypes_`（本模块 `TypeDecl` 命中的 enum，`CodeGen.cpp:795`）。**导入 enum 不在本模块 `registeredTypes_` 里**（F34：标注惰性装填只写 `enumTypes_`/`importedEnumNames_`/`declaredEnumNames_`，**不写** `registeredTypes_`）⇒ 本模块**不产出**导入 enum 的表行，其行由声明模块产出（F33）。
   - 因此本步只做：遍历 `registeredTypes_`，对 `enumTypes_.contains(name)` 者按 `EnumSemType::variants` 收集 `EnumVariantRec`：
     - 形态 1：`tag = intValue`、`valueKind = 0`、`scalar = intValue`；
     - 形态 2：`valueKind`（**1 = I64 类**（int/bool/值语义 enum 的 `_Tag`）/ **2 = F64**（float）/ **3 = Ptr 类**（string/record））+ `valueTypeName`（绑定类型的 Aura 名）；**不保存 `valueExpr` 的 AST 文本**（P1-1：AST 文本不是运行期值，`value()` 用不上）。取值口径与 [`reflect-any-design.md`](reflect-any-design.md) §5.1 的五行表**逐字对齐**。
   - **4-① 形态 2 的 getter（P1-1 修法，v7 定形）**：在 `emitBoundValueAccessors`（`DeclEnum.cpp:200-320`，已为形态 2 生成 `_val_<Variant>()`）同一处，追加生成
     ```cpp
     static const void* _valgetter_<Variant>();   // 仅指针类（string / record）需要
     ```
     实现 = `return (const void*)Shell::_val_<Variant>();`（`_val_*` 返回 `GcString*` / `record*`，都是指针，直接转型；**不重写取值逻辑**）。
     - **值语义的形态 2**（绑定另一个 enum 壳 / `None`，`_val_*` 返回非指针值）：**不生成 getter**，改由 `scalar` 承载（`_Tag` 的整数值）+ `valueKind = 1`，`value()` 用 `typeInfoOf(valueTypeName)` + `v.i = scalar` 装箱（`Any` 只有 I64/F64/Ptr 三通道，值语义枚举按 tag 进 I64 是唯一无损表示）。
     - `EnumVariantRec` 记 `getter` 只在指针类非空；渲染进 `VariantInfo.getter`。
5. `runtime/meta.h` + `MetaEmit.cpp` + `reflect.cpp`：**跨模块同名类型的限定名匹配（F35，P1-1 衍生；v5 纠正）**
   - `TypeInfo` **末位追加** `const char* auraName;` —— 注意**不是** `nsName`：`MetaTypeRec.nsName` 是 **C++ 命名空间**（`aura_mod_a`，`CodeGen.cpp:797`），拿它拼 `aura_mod_a.Color` 与 Aura 源码里的 `a.Color` **对不上**（v4 复审实证）。新字段语义 = **Aura 限定名**（**文件 stem** + `.` + 类型名，如 `a.Color`——与编译期 `Evaluator.cpp:55-58` 的 `moduleNameOf` 同口径），由 `MetaTypeRec` 新增 `auraQualifiedName` 提供。
   - `kTypeTable` 行渲染补该字段；**收集点**（v6 补齐）：`CodeGen.cpp:782-802` 构造 `MetaTypeRec` 时填 `auraQualifiedName = std::filesystem::path(sourceFile_).stem().string() + "." + name`（与编译期 `Evaluator.cpp:55-58` 的 `moduleNameOf` **同一口径**；单文件模式同样非空）。
   - `reflect.cpp` 的 `typeByName` **两级匹配**：① **裸名**（既有行为、向后兼容）→ ② **`auraName` 精确**（`a.Color`）。
     - **删掉 v5 的第三级「尾段唯一命中」**（v5 复审指出会误命中：`import "a.aura" as x` 后查 `x.Color` 会错拿到 `a.Color`）。**已知边界**：别名与文件 stem 不同时 `typeByName("x.Color")` 不命中——**这是正确行为**，因为系统产生的限定名一律用**文件 stem**（`makeTypeView` 的 `moduleNameOf`、`MetaTypeRec.auraQualifiedName` 同源），别名本身从不进入表。边界写进 `READMEs/17` 与 T32b 注释。
   - `weak` 兜底行（`reflect_tables.cpp:36-38`）补 `nullptr`。
   - **`Type::name()` 保持裸名（P2-3 定案）**：`reflect.h:44` 的 `Type::name()` 继续返回 `info->name`（裸名，向后兼容）；`auraName` **只**用于 `typeByName` 的限定名匹配，不让 `name()` 变限定名（否则既有 `kind`/`name` 断言与规范 §10 示例都会漂）。写进 `READMEs/17`。
   - 若主人否决扩 `TypeInfo`，则退化为「同名冲突登记为已知限制」——**需先裁定，不得实施时单方面降级**。
6. `src/CodeGen/MetaEmit.cpp`：渲染（**`if (reflectUsed)` 门控，D5**）
7. `src/Sema/BuiltinRegistry.h`：`VariantSpec` 映射（上轮 v2 审查 P0-2：`BuiltinRegistry.h:298-303` 无 VariantSpec）
8. `runtime/builtin/reflect.h/.cpp`：`VariantSpec { name_; tag_; valueKind; ... }` + `Type::variants()` + `VariantSpec::value()`（完整，D3）
9. `builtins/reflect.aurai`：`type VariantSpec` + `name()/tag()/value()` + `Type::variants()`
10. `READMEs/03-types.md`、`09-pattern-matching.md`、`17-compile-time.md`、`02-lexical.md`、`appendix-b-cheatsheet.md`（文档）

**测试**：T21–T32b（`variants()` 形态 1/2/空/跨模块；`value()` 标量/record/None；`kind == "enum"` 在两条路径；`VariantSpec` 不透明类型行为与 `Field` 一致；T32b = `typeByName("a.Color")` 经 `auraName` 限定命中）。

**出口**：`variants()` 能遍历形态 1/2；`value()` 对 string/record 也能读；跨模块 `variants()` 在导入方命中（T11）；1848 + 13。

---

### 阶段 4：B3 编译期方法（形态 5/6）

**目标**：`#Command{...}.describe()` 可用。

**改动**：

1. `src/CompileTime/DeclIndex.cpp:94-97`：不再 `continue`，改入独立索引（`MethodInfo` + `isComptime` 标记）
2. `src/CompileTime/DeclIndex.h`：`method()` 查询支持 `#X` 接收者 —— **先实测** `MethodDecl::receiverType` 对 `#Command` 的实际存储形态（`#Command` 还是 `\x1fmeta.Command`），再定 key 归一化（不得凭记忆写死）
3. `src/CompileTime/Evaluator.cpp:1119-1131`：`callMethodOn` 对 `\x1fmeta.<T>` 剥前缀查方法
4. `src/CompileTime/Evaluator.cpp` 的 `evalMetaConstruct`：`Value::s` 与索引 key 统一

**测试**：T33–T35（`#Command{name="/x"}.describe()` 返回值；`#const` 存储；方法内 `self` 字段访问）。

**出口**：形态 5/6 可用；1848 + 3。

---

### 阶段 5：B4 `#where` 消费者 + B5 注解器目标/`target.func`

**目标**：`#fun` 的 `#where` 生效；注解器可贴多目标；`target.func()` 符合规范 §7.4。

**改动**：

1. `src/CompileTime/AnnotatePass.cpp` / `src/Sema/Checker/MetaMountChecker.cpp`：消费 `FunDecl::mountWhere`（按 `target` 判定注解器可贴位置）
2. 非 `Code` 的 `#fun` 写 `#where` ⇒ 明确报错
3. **`#X{...}` 构造前缀（F19a，P1-2）**：`EvalPass.cpp:151` 对 `isComptimeDecl` 直接 `continue` 属**静默丢弃**，必须二选一并统一：**实现**（把构造前缀求值结果作为该 `#type`/`#fun` 的挂载元数据）或**报错**（如 `#X{...} is not supported on '#type' declarations`）。**不得保持静默**；判据 = 规范 §6.2 的四目标（`type`/`method`/`interface`/`fun`）。
4. **注解器贴点（F19b/F20，P1-2；v9 按主人 2026-12-03 澄清）**：注解器（`#fun` → `Code`）= 替换目标**函数体** ⇒ 可贴 **`fun` + `method`**；`type`/`interface` 没有函数体 ⇒ **明确报错**。实现要点：`applyOne` 泛化到 `Decl&`（`AnnotTargetView{params,body,throws,retType,selfName,selfType}`），method 的 `makeClosure` **前置 `self` 形参**（`(fun(self, sql){原体})(self, sql)` 在方法体内成立）；`injectSplice` 既有已扫 `MethodDecl::body`（`AnnotatePass.cpp:155-157`）。泛型方法/构造器 ⇒ 报错。
   `#where` 的界按**消费者**分两套（不再共用一张集合）：`#fun`（注解器）→ `ct::annotatorTargets() = {fun, method}`；`#type`（元数据类型）→ 既有 `ct::mountTargets()` 四界（`fun`/`method`/`type`/`interface`，其中 `interface` 接受但本轮**不强制**，语义待定）。
5. **interface 挂载（F21，P1-2）**：`MetaMountChecker.cpp:241-243` 现状**已报错**（D18），「不静默」已满足；本阶段按 §6.2 决定「实现」或「维持报错并更正 D18 记录」。若实现，`checkMetaMounts` 的 target 分派需加 interface 分支（`MountRecord.decl` 已能指向 `InterfaceDecl`）。
6. `QuoteSubstitute.cpp:199-223`：**D8 已裁定（2026-12-03）采纳实现** —— `target.func()` 的实参 = 形参**当前值**（实时读取，非进入函数时的快照）；产物 `(fun(sql){...})(sql)` **不改**。本步骤只做核对 + 留痕：`READMEs/17:607-608` 已补「实参是形参当前值」与「`target` 被同名变量遮蔽时不展开」两行；规范 §7.4 的「已绑定实参」措辞不进 `question.txt`（只读），在 v0.4.2 修订记录注明。
7. `AnnotatePass` 支持默认参数/泛型目标

**测试**：T36–T42b（`#where { fun }` 限制注解器贴 type；非 Code `#fun` + `#where` 报错；**注解器贴 method/type/interface ⇒ 明确报错（D12 收窄，不是放行）**；T42b = `#X{...}` 在 `#type` 上「生效或明确报错」二者之一且**不静默**；`target.func()` 形参重赋值后读到**新值**；同名局部变量命中 `shadowed()` 时**不展开**——既有行为回归锁定）。

**出口**：`#where` 在 `#fun` 上生效；注解器贴点多目标；`#X{...}` 无静默丢弃；`target.func` 语义按 D8 落地并留痕；1848 + 8。

---

### 阶段 6：B7 类型位求值 + B8 泛型精确化

**目标**：`[0; #n]` / `#fixed(int,16)` 可求值；泛型约束不再静默放宽。

**改动**：

1. `src/CompileTime/EvalPass.cpp` 的 `walkDecl`：遍历 `TypeDecl::type`、`FunDecl` 的参数/返回类型中的数组长度与 `#fixed(...)`
2. `src/Module/ExpandConst.cpp` 的 `typeSlot`：从叶改为可下钻（至少数组长度表达式）
3. **`recordImplIfaces_` 全链路精确化（F24/F36，P1-7）** —— 不是只改 `MetaMountChecker`：
   - **数据结构** `SemAnalyzer.h:643`：`map<string, set<string>>` → `map<string, vector<ImplRec>>`，**`ImplRec{ std::string iface; const MethodDecl* implDecl; }`**。
     - 🔴 **v6 纠正（v5 复审的 P0）**：**不得**存 `std::vector<const SemType*> args` —— `resolveType` 返回 `std::unique_ptr<SemType>`（`SemAnalyzer.h:97`），而 `implTypeArgs[k]->inferredType` 在**全仓没有任何写回点**（`BodyChecker.cpp:279`、`DeclChecker.cpp:284` 都是解析到局部变量后即弃）⇒ 存裸 `SemType*` 必然悬垂（跨模块 `ModuleExports::impls` 还会放大）。
     - `implDecl` 指向 AST 节点（**全编译期常驻**，与 `crossDefaults_` 的 `defaultExpr` 同款生命周期），跨模块导出也安全。
     - 精确比较时**现场解析**：照抄 `evaluateBound`（`SemAnalyzer.cpp:574-591`）的 `std::vector<std::unique_ptr<SemType>> resolved`（容器保活）→ `argPtrs` 模式。
   - **记录侧** `DeclChecker.cpp:239-247`：`recordImplIfaces_[key].insert(m->implInterface)` → 存 `ImplRec{ m->implInterface, m }`（当前**丢弃** `implTypeArgs`，`Stmt.h:663-664` 有该字段；改存 `MethodDecl*` 后不丢，比较时现解析）。
   - **其余 4 处既有消费者**（v5 复审补齐：`set<string>` → `vector<ImplRec>` 会**编不过**，必须同批改完）：
     - `src/Sema/Assignability.cpp:154-155`（`it->second.count("Iterator")`）
     - `src/Sema/Assignability.cpp:310-312`（遍历接口名做迭代器判定）
     - `src/Sema/Checker/ExprInfer.cpp:581-583`（`count("Comparable")`）
     - `src/Sema/Checker/DeclChecker.cpp:257-264`（`verifyImplCompleteness` 遍历 `ifaces`）
     改法统一：按 `ImplRec::iface` 匹配（参数精度只在 `implHas` 里比），并保留「用户显式 impl 优先于 `builtinImpl`」的顺序。
   - **消费侧** `MetaMountChecker.cpp:126-129`：`implHas(const SemType&, iface, implArgs)` 改为**精确比较**（长度相等 + 逐项 `equals`）。
     - 🔴 **v6 纠正**：string 重载（`:115-120`）**不能「转调」精确版**（精确版要 `const SemType&`，string 版只有名字）。改法：string 重载**加第 3 个可选参数** `const std::vector<const SemType*>* implArgs = nullptr`，函数体内先按 `ImplRec::iface` 找候选、再对候选的 `implDecl->implTypeArgs` 现场解析做精确比较；`implArgs == nullptr`（调用方没给）时按「同名接口只有一份实现则命中，多份则不猜、返回 false」。
   - **调用点**：`checkBound` 的 `Self`/`method`/`type` 三处（`MetaMountChecker.cpp:149/:155/:161`）—— **不改 `Bound`**：`Bound::implArgs` 已是 `std::vector<std::shared_ptr<TypeExpr>>`（值语义，`Stmt.h:380-384`，3 处 `WhereClause` 拷贝依赖它），改成 `vector<const SemType*>` 既撞拷贝语义又会引入悬垂。**照抄既有模式**：`evaluateBound`（`SemAnalyzer.cpp:574-591`）已有「`implArgs` → `std::vector<std::unique_ptr<SemType>> resolved`（容器保活）→ `argPtrs` → `implHas(concrete, b.name, argPtrs)`」的完整写法，`checkBound` 用同款即可。
     - **`const` 问题已排除（P2-7 定案）**：`checkBound` 是**非 const** 成员（`SemAnalyzer.h:656`），`resolveType` 也是非 const（`:97`）⇒ 直接调用即可，无替代入口需求。
   - **`builtinImpl`（F25/D9）**：内置标量无泛型接口 ⇒ 精确版对空 args 命中即通过；白名单**保留四项**（见第 7 步）。
4. **`ModuleExports::types` 带 where + 跨模块 impl 导出（F26/F28/F37，P1-8）**
   - **载体**：`ModuleExports` 新增两个字段（与既有 `FuncExport.where` 同款向量）：
     ```cpp
     std::unordered_map<std::string, const WhereClause*> typeWhere;   // 类型名 → 泛型约束
     std::unordered_map<std::string, std::vector<ImplRec>> impls;     // recordKey → 显式 impl
     ```
   - **填充侧**：`SemAnalyzer::extractExports`（`SemAnalyzer.cpp:348-375`，**行号以实施时实际函数体为准**——v6 终审 P2-5 提示可能偏移）在 `e.types[name] = …`（`:357` 附近）旁补 `e.typeWhere[name] = sym.where;`（`Symbol.where` 已由 `TypeResolver.cpp:397` 填）；`impls` 由 `recordImplIfaces_` 导出（`builtin`/`#` 方法已排除，`DeclChecker.cpp:241`）。
   - **导入侧**：`importExports`（`SemAnalyzer.cpp:291-299`）对 `exports.types` 的每个类型补 `sym.where = typeWhere[name]`；`impls` 合并进导入方 `recordImplIfaces_`（键 `alias + "::" + key`，与 `importedMethods_` 的 `:310` 同款）。
   - **载体生命周期**：`WhereClause*` 指向依赖模块 AST，`ModuleInfo::ast` 在编译期常驻（与 `crossDefaults_` 的 `defaultExpr` 同款，`main.cpp:652-677`）⇒ 只读安全。
   - **消费侧**：跨模块泛型 `type` 引用处（`TypeResolver`/`DeclChecker` 的泛型实参检查）读 `sym.where` 执行 `checkWhere`，与函数 where 同一入口。
5. `CallInfer.cpp` union 分支补 `genericMap` 求值（F27）
6. `Callable` 标注形态：`callableOriginsFromType` 保留含未绑定泛型的 origins（F27）
7. **内置标量 `Comparable`/`Stringer`（F25，D9 已裁定：保留）**
   - `MetaMountChecker.cpp:98-107` **一字不改**：`int`/`float`/`bool` → `Comparable`；`string` → `Comparable` + `Stringer`。
   - 文档落点（`question.txt` 只读不改，走 README）：`READMEs/17-compile-time.md` 的 `#where`/`impl` 章节把这项豁免写成**规范级说明**（现已自述于 `:498`，本阶段升格为正式契约并补「为什么」：标量无法声明 impl 方法）；`READMEs/03-types.md` 标量章节交叉引用。`issues/features/feature-21-progress.md` 记录「规范 §11 的标量豁免以 READMEs/17 为准（v0.4.2 修订）」。
8. **同步 Phase 7 的裸名降级表述（P1-5，终审要求）**：阶段 6 把 `implHas` 改成精确比较后，Phase 7 固化的「`impl Iterator<string>` 传给要求 `Iterator<int>` 的 collect ⇒ 按裸名匹配**通过**」将变成**报错**。必须同批更新：
   - `test/sema/test_sema_where.cpp` 的 **W13b**（现断言「通过」）→ 改为断言报错（新文案），并新增 W13c 正向用例（同实参仍通过）；
   - `change.md` §5 边界 10 的「按裸名匹配」表述 → 改为「Phase 8 起精确比较」；
   - `READMEs/17` 的 `#where` 使用限制表里对应条目（现写「接口泛型实参按裸名」）→ 更新为「已精确比较」；
   - `plan/feature-21-phase7.md` 的相关边界行加「已被 Phase 8 取代」注记。

**测试**：T43–T50b（数组长度求值；`#fixed` 求值；`impl Iterator<int>` 与 `<string>` 不再等价；跨模块 where；union 分支检查；Callable 标注约束生效；T50b = 跨模块泛型 **type** 的 where 生效（走 `typeWhere`））。

**出口**：类型位求值可用；泛型约束精确（含跨模块 type 与 impl 实参）；内置标量豁免已文档化；1848 + 9。

---

### 阶段 7：B10 文档收尾

**目标**：READMEs 与实现/规范完全对齐。

**改动**：

1. `READMEs/17:424` 与 `:514`「运行期 collect 可读挂载」改为准确描述（`Entry.metadata()` 读字段值；**v5 纠正**：原稿写的 `:538-541` 是「类型名非限定/可见性/Any 5b/零成本」另四条）
2. `READMEs/17 §17.2.2` 保留 AST 语义（14），注明规范 §8.6.2 作废（v0.4.2）
3. `READMEs/03-types.md`：enum 章节（阶段 3 已含）+ `Any` 语义（A1–A4）
4. `READMEs/09-pattern-matching.md`：enum 匹配（阶段 3 已含）
5. `READMEs/02-lexical.md`：软关键字补 `pub`/`and`/`or`/`not`/`#where`
6. `READMEs/17` 的诊断速查补所有新文案
7. **D8 留痕复核**：`READMEs/17:607-608` 已补「`target.func()` 实参 = 形参当前值（实时读取）」+「`target` 被同名变量遮蔽时不展开」两行；本阶段只复核措辞与 §7.4 的对应关系（`question.txt` 不动）。
8. **D9 留痕复核**：`READMEs/17` 的 `#where`/`impl` 章节的标量豁免段（阶段 6 第 7 步产出）与本实现逐字一致（`int`/`float`/`bool` → `Comparable`，`string` → `+Stringer`）。

**出口**：`grep` 无「5b/暂不支持/待后续」等过时表述；D8/D9 两处留痕可 grep 命中；全量 + Examples 17/17 + md5 不变。

---

## §4 测试总表（T1–T50b 含字母后缀，共 58 条）

| 组 | 覆盖 | 数量 |
| :-: | :-- | --: |
| T1–T7 | 阶段 0：kind 5 条路径（T7 = ParamSpec 路径收口） | 7 |
| T7–T9c | 阶段 1：元数据表非空 + `FieldInfo.offset` 一致 + External 模式表 TU 可编 | 5 |
| T10–T20b | 阶段 2：`Any` / `Entry` / `type_of` / `callable` / `invoke` / 容器 TypeInfo / 编译期 `#reflect.Type` / 泛型实例（T15b） | 13 |
| T21–T32b | 阶段 3：`variants()` / `value()` / 跨模块 / `auraName` 限定名 | 13 |
| T33–T35 | 阶段 4：编译期方法 | 3 |
| T36–T42b | 阶段 5：`#where` / 注解器 / `#X{...}` 不静默 / `target.func` | 8 |
| T43–T50b | 阶段 6：类型位求值 / 泛型精确化 / 跨模块 type 的 where | 9 |

**driver**：编译期用例走 `test_by_predicate.cpp` 的完整管线；运行期用例走 `test/rt` 直调（强定义静态表）；语法/诊断走 `analyzeSource`；跨模块用例走 `scripts/f21_p8_probe_enum_import/` 同款双文件 + `--cpp <dir>`（多文件 External 模式）。

> **编号约定**：`T9b/T9c/T15b/T20b/T32b/T42b/T50b` 是**独立用例**（计入上表）；`T16b/T16c` 是 **T16 的子断言**（`Any` 的闭包捕获 / `Array<Any>` 的 GC 回归），不单独计数。

---

## §5 边界与已知风险

1. **循环依赖红线**：`runtime` 不得 include 生成代码（D1 的根因）；任何「Aura 枚举 ↔ runtime」的桥接都需先证明不违反此红线。
2. **零成本**：`reflectUsed` 门控（D5）；无 `import reflect` 且无注解 ⇒ 产物零变化。
3. **GC 根**：`Any` 的 `Ptr` 通道与 `VariantSpec.value()` 返回的 record 指针必须被 GC 追踪。**方案见阶段 2 的 P0-2**：`GcPtrLayout<T>` trait + `ArrayChunk`/`Optional` 的 desc 子偏移 + 栈上 `Any` 的 `GcRootHandle`。
4. **跨模块（P1-1 已实测，不再是待定项）**：
   - `kTypeTable` **含**其它模块的 enum 行：多文件 External 模式合并为单张全局表（F33 探针实证，`scripts/f21_p8_probe_enum_import/out/aura.meta.cpp:27-30`）⇒ 跨模块 `variants()` 结构上可用，**不需要**导入侧 enum 装填。
   - `enumTypes_` 在导入方只覆盖**本单元标注过**的导入 enum（F34），且不进 `registeredTypes_` ⇒ 无重复行。
   - 遗留风险（F35）：表行名是**裸名**且 `TypeInfo` 无命名空间字段 ⇒ 跨模块同名类型有二义性；**阶段 3 第 5 步**给 `TypeInfo` 末位追加 `auraName` + `typeByName` 两级匹配来消除（**D11 已裁定扩字段**）。
5. **两项旧「规范未定项」已裁定，不再是风险**：F25 → **D9 保留四项并文档化**；F22 → **D8 采纳实现 + 补文档**（`READMEs/17:607-608` 已改）。
6. **工作量**：阶段 1/2 是地基，占本计划约 60% 工时。

---

## §6 回滚

按阶段独立：每阶段完成后提交一次（若主人同意），回滚只需 revert 该阶段 commit。文件级回滚清单见 §7。

---

## §7 文件清单（按阶段）

| 阶段 | 文件 |
| :-: | :-- |
| 0 | `SemAnalyzer.cpp/.h`、`Evaluator.cpp`、`reflect.cpp`、`test/compile_time/test_reflect_enum.cpp`（新建，D7：T1–T4） |
| 1 | `MetaCollect.h`、`CodeGen.cpp/.h`、`MetaEmit.cpp`、`meta.h`、`reflect_tables.cpp`、`main.cpp`（per-module header stem 传入 collector）、`test/rt/test_reflect.cpp`（聚合初始化回归） |
| 2 | `reflect.h/.cpp`、`BuiltinRegistry.h`、`SemType.h/.cpp`、`Assignability.cpp`、`SemTypeUtils.cpp`、`ExprInfer.cpp`、`CodeGen/TypeMap.cpp`、`ExprGen.cpp`、`StmtLet.cpp`、`meta.h`、`reflect_tables.cpp`、`reflect.aurai`、`Evaluator.cpp`（F32）、`test/rt/test_reflect.cpp`（`invoke`/`asInt` 既有用例回归：`reflect.cpp:167`、`:176`）、`test/rt/test_reflect_enum.cpp`（新建，D7） |
| 3 | `meta.h`、`reflect_tables.cpp`、`MetaCollect.h`、`CodeGen.cpp`、`MetaEmit.cpp`、`BuiltinRegistry.h`、`reflect.h/.cpp`、`reflect.aurai`、5 个 README |
| 4 | `DeclIndex.cpp/.h`、`Evaluator.cpp` |
| 5 | `AnnotatePass.cpp`、`MetaMountChecker.cpp`、`QuoteSubstitute.cpp`、`EvalPass.cpp`（F19a） |
| 6 | `EvalPass.cpp`、`ExpandConst.cpp`、`MetaMountChecker.cpp`、`SemAnalyzer.h/.cpp`、`DeclChecker.cpp`、`ModuleManager.h`、`CallInfer.cpp`、`SemTypeUtils.cpp`、`READMEs/17`（D9 落点） |
| 7 | `READMEs/17`、`03`、`09`、`02`、`appendix-b`、`plan/known-degradations.md`（台账回写：D 段置「已裁定」） |

---

## §8 裁定状态

| 编号 | 状态 |
| :-: | :-- |
| D1–D7 | ✅ 已裁定（2026-12-02） |
| A1–A4 | ✅ 已定稿（`reflect-any-design.md` v2） |
| B6 / B-01 | ✅ 已裁定 |
| **D8（F22：`target.func` 语义）** | ✅ **采纳实现（实时读形参）+ 补文档**（主人 2026-12-03；`READMEs/17:607-608` 已改） |
| **D9（F25：内置标量 Comparable）** | ✅ **保留全部四项，写进文档**（主人 2026-12-03：「bool 保留在 Comparable 内置表」；`int`/`float`/`bool` → `Comparable`，`string` → `+Stringer`） |
| **D10（泛型 TypeInfo 粒度）** | ✅ **B：声明级留空 / 实例级进 `kContainerTypeTable`**（见 `decisions.md` §D10；T15b 断言实例字段） |
| **D11（`TypeInfo.auraName` 扩字段）** | ✅ **已裁定扩**：`TypeInfo` **末位追加** `const char* auraName`（Aura 限定名），用于跨模块 `typeByName("a.Color")`；不加它就得降级登记同名冲突，与铁律冲突 ⇒ 直接扩 |
| **P1-1（跨模块 enum 装填）** | ✅ 已实测（F33/F34）：表层面天然满足；遗留同名二义性 → 阶段 3 第 5 步（**v6：`auraName` 两级匹配**） |
| **P0-新1（方法行不连续）** | ✅ v5 已修：每类型发 `kMethodTable = SymbolInfo[]` 段（不复用 `kSymbolTable` 连续段、不重排） |
| **P0-新2（External 的 `offsetof` 不可见）** | ✅ v5 已修：`emitMetaImpl` 表前 `#include "<modStem>.aura.h"` + `<cstddef>` + `-Winvalid-offsetof` pragma；T9c 回归 |

---

## §9 版本差异

### 9.1 与旧 plan（v1/v2）的差异

| 项 | 旧 plan | 本稿 |
| :-- | :-- | :-- |
| 范围 | 只有 enum 的 reflect 面（S1–S4） | 原 Phase 8 + 合规审查 B1–B10 |
| `Any` | 不做 `value()` / 只 int | **完整**（A1–A4 + 阶段 2） |
| 元数据表 | 不动（只加 `kEnumVariantTable`） | 整表扩展（阶段 1） |
| 编译期方法 | 不在范围 | 阶段 4 |
| `#where` 消费者 | 不在范围 | 阶段 5 |
| 类型位求值 | 不在范围 | 阶段 6 |
| 阶段数 | 4 | 8（0–7） |

> ⚠️ v1 的 Q1「`kind` 不枚举化」已被 **D1=A** 取代（Q1 的「不采纳」是越权结论，D1 才是主人裁定）；v1 的 Q5 被 **D3=禁止降级** 取代。按旧 Q 编号阅读会误解，见 `feature-21-phase8-decisions.md`。

### 9.2 v3 → v4（吸收 `out.md` 审查）

| 审查项 | v4 落点 |
| :-- | :-- |
| **P0-1**（子表与 `meta.h` 不匹配） | 阶段 1 已改为「复用既有契约」+ `ParamInfo` 末位追加 `has_default` + `offsetof` 来源 + `methods` 直指 `kSymbolTable` ⚠️ **该行的 `methods` 部分已被 v5 取代**（现为每类型 `kMethodTable`，见 §9.3） |
| **P0-2**（`Any` 无 GC 通道） | 阶段 2「P0-2」三路径 + `GcPtrLayout<T>` trait |
| **P0-3**（`TypeInfo` 寻址时序） | 阶段 2「P0-3」运行期 `typeInfoOf` + P1-4 的容器表查询 |
| **P1-1**（D6 自相矛盾） | 探针 F33/F34 落盘；§5 边界 4 改为「已实测」；阶段 3 第 4 步重写 |
| **P1-2**（F19/F21 未落到阶段 5） | 事实表拆 F19a/F19b + F21 纠正；阶段 5 第 3/4/5 步 |
| **P1-3**（F32 无归属） | 归入阶段 2（`id()/fields()/methods()`）+ T20b；F32 表述纠正 |
| **P1-4**（`typeByName` 未含容器表） | 阶段 2 P0-3 内「P1-4」段：`typeByName` 加第三循环 + 公共 `typeInfoOf` 转调 |
| **P1-5**（`AnySemType` 波及面） | 阶段 2「P1-5」表：SemType/SemTypeUtils/ExprInfer/TypeMap/ExprGen/StmtLet |
| **P1-6**（`offset`/`hasDefault` 无来源） | 阶段 1 第 1 步（末位追加 + 聚合点清单）+ 第 5 步（`offsetof` 限定名与 sanitize） |
| **P1-7**（`recordImplIfaces_` 漏链路） | 阶段 6 第 3 步：数据结构/记录侧/消费侧/调用点/`builtinImpl` 五处 |
| **P1-8**（`ModuleExports::types` 无载体） | 阶段 6 第 4 步：`typeWhere` + `impls` + 填充/导入/生命周期/消费 |
| **P1-9**（F25/F22 应为门） | §8：两项**已裁定**（D8/D9），不再是门；对应步骤写成可执行改动 |
| P2-1..P2-7 | P2-1（`Any` 结构变更的既有使用点：`reflect.cpp:167` 读 `asInt`、`:176` 写 `asInt`，非聚合构造——阶段 2/§7 已列回归）→ 阶段 2/§7；P2-2（`value()` getter 根保护）→ 阶段 2 P0-2 覆盖；P2-3（`#X` 接收者 key 实测）→ 阶段 4 第 2 步已改为「先实测再定归一化」；P2-4（`shadowed` 语义）→ F22/D8 已纠正；P2-5（T11 限定名格式）→ F33 探针 + 阶段 3 第 5 步；P2-6（零长度数组占位）→ 阶段 1 风险行；P2-7（旧 Q1/Q5 说明）→ §9.1 段 |

### 9.3 v4 → v5（吸收 `scripts/f21_p8_v4_audit.md` 复审）

| 复审项 | v5 落点 |
| :-- | :-- |
| **P0-新1**（`methods` 取 `kSymbolTable` 连续段不成立） | 阶段 1 错误设计表 + 第 5 步：改为**每类型** `kMethodTable = SymbolInfo[]` 段；明写「禁止重排 `kSymbolTable`」（帧号依赖 `meta.h:118-133`） |
| **P0-新2**（External 表 TU 里 `offsetof` 类型不可见） | 阶段 1「P0-新2」段：`emitMetaImpl` 表前 include 各模块 `<modStem>.aura.h` + `<cstddef>` + `-Winvalid-offsetof` pragma；新增 T9c 回归 |
| `MetaSymbolRec::ownerName` 已存在 | 阶段 1 契约块注明「`MetaCollect.h:38` 已有，不得重复声明」；第 3 步代码块已删该字段 |
| `TypeInfo.nsName` 是 C++ 命名空间 | 阶段 3 第 5 步改为 `auraName`（Aura 限定名）+ **两级**匹配（裸名 → `auraName`；**v6 删掉会误命中的「尾段唯一」**） |
| P1-7 漏 4 处消费者 | 阶段 6 第 3 步补 `Assignability.cpp:154-155`、`:310-312`、`ExprInfer.cpp:581-583`、`DeclChecker.cpp:257-264` |
| `Bound::implArgs` 已是 `shared_ptr<TypeExpr>` | 阶段 6 第 3 步改为「**不改 `Bound`**，在 `checkBound` 内解析 `implArgs[i]->inferredType` 后传给 `implHas`」 |
| 泛型 `typeParams` 无 `TypeInfo` 来源 | **D10**（`decisions.md`）：声明级留空、实例级进 `kContainerTypeTable`；T15b 断言 |
| F24/F31 行号错 | F24 → `:115-120`；F31 → `:424` 与 `:514`（`:538-541` 是另四条）；阶段 7 第 1 步同步 |
| 阶段 0 表 6 行 vs「5 处」 | 标题改「5 处代码落点 + 1 处注释」 |
| 「`FieldInfo` 漏一个即编不过」 | 改为「省略尾成员合法但 `offset` 会**静默为 0**」 |
| F29 表述 | 改为「`kTypeTable` 只收用户声明类型；内置 4 标量在 `kBuiltinTypes`」 |
| §9.2 P2-3 与阶段 4 不一致 | 阶段 4 第 2 步改为「先实测 `receiverType` 形态再定归一化」，与本表一致 |

### 9.4 v5 → v6（吸收 `scripts/f21_p8_v5_audit.md` 复审）

| 复审项 | v6 落点 |
| :-- | :-- |
| **P0（`ImplRec.args` 必悬垂）** | 阶段 6 第 3 步：`ImplRec` 改 `{ iface, const MethodDecl* implDecl }`（`resolveType` 返回 `unique_ptr`、`implTypeArgs[k]->inferredType` **全仓无写回** ⇒ 裸 `SemType*` 必悬垂）；精确比较时照抄 `evaluateBound`（`SemAnalyzer.cpp:574-591`）的 `resolved` 容器保活 |
| 栈上 `Any` 无具体形态 | 阶段 2 P0-2 表 + 新增「`Any` 的 GC 边界」段：`GcRootHandle<GcObject*>(<var>.v.p)`（Ref 模式，`gc.h:90-96`），落点 `StmtLet.cpp:41`；补闭包捕获、record 字段两条边界与 T16b |
| `checkBound` 的 string 重载不能转调 | 阶段 6 第 3 步：string 重载**加第 3 可选参** `const std::vector<const SemType*>*`，内部按 `ImplRec::iface` 找候选 + 现场解析比较；无参时「唯一候选才命中」 |
| `auraQualifiedName` 无收集点 | 阶段 1 第 3 步 + 阶段 3 第 5 步：`CodeGen.cpp:782-802` 用 `std::filesystem::path(sourceFile_).stem()`（对齐 `Evaluator.cpp:55-58`），单文件同样非空 |
| 第三级「尾段唯一」会误命中别名 | 阶段 3 第 5 步：**删第三级**，只保留裸名 → `auraName`；别名 ≠ 文件 stem 时不命中 = **正确行为**（系统产生的限定名一律用 stem），边界写进 `READMEs/17` 与 T32b 注释 |
| 容器表实例 `fields/typeParams` 无设计 | `reflect-any-design.md` §3.2 新增三行规则表（非泛型 record / 泛型声明 / 泛型实例），T15b 按该表断言 |
| F25 `:96-107` 应为 `:98-107`；`:607` 应为 `:607-608` | 事实表 F25 + 阶段 6 第 7 步 + 阶段 5 第 6 步 + 阶段 7 第 7 步 + decisions/known-degradations 全部同步 |
| `headerStemIndex` 语义不明 | 从 `MetaTypeRec` 代码块**删除**（header stem 归 `MetaCollector`/`MetaMerger`） |
| `is_gc` 收集来源未写 | 阶段 1 第 3 步新增：`isHeapSemType` 判据（`ExprClosure.cpp:58` 同款）+ 排除接口视图；`FieldRec.isGcPointer` 复用 `DeclGen.cpp:91-92` 的 `ptrFields` 结果 |
| `callable()` 的 Fun 生产者阶段错 | 阶段 2 第 1 步改为「生产者在本阶段（`kContainerTypeTable` 的 Fun 条目）」，阶段 1 只产 `SymbolInfo` |
| T32b / §4 / §5 仍写 `nsName` | 三处统一 `auraName` |
| T9 缺逐条名字断言 | T9 补「`kMethodTable[i].name == "Point.move"` 逐条断言」 |

### 9.5 v6 → v7（吸收 `out.md` 终审）

| 终审项 | v7 落点 |
| :-- | :-- |
| **P0-1**（内置标量 `TypeInfo` 在匿名 namespace，生成表取不到址） | 阶段 1 新增「P0-1（终审）」块：4 条 `extern const TypeInfo kBuiltinInt/…` 进 `meta.h`（`aura_rt::meta`），定义移 `reflect_tables.cpp`（**不加 weak**），`reflect.cpp` 改引用；第 5 步的 `<TypeInfo>` 取址规则与 T7/T8 断言同步 |
| **P0-2**（`reflect-any-design.md` 未同步） | design 升 **v3**：§2.2 改 `typeInfoOf` + 内置导出符号；新增 **§4.1 `Any` 的 GC 契约**（`GcPtrLayout<Any>` + 表/record/stack 三路径 + 五条根保护）；§5 改 `typeInfoOf` + `VariantInfo` 七字段渲染表 + `_valgetter_*`；§7 补 `typeInfoOf` 断言行 |
| **P1-1**（形态 2 取 AST 文本 vs 运行期 getter） | 阶段 3 第 4 步改收 `valueKind`/`valueTypeName`（不存 AST 文本）+ 新「4-①」块：`_valgetter_<Variant>()` 返回 `const void*`（仅指针类）；值语义 enum 走 `scalar` |
| **P1-2**（GC 边界漏参数/返回/runtime 临时） | 阶段 2「`Any` 的 GC 边界」扩成五条（形参 / 返回 / runtime 装箱窗口 / 闭包捕获 / record 字段） |
| **P1-3**（`typeInfoOf` 兜底无静态落点） | 阶段 2 P1-4 第 4 点：收集完备 + `AURA_ASSERT`（Debug）/ 静态 `kUnknownTypeInfo`（Release），**禁止**合成临时对象；design §7 同步 |
| **P1-4**（`auraName` 无裁定 + §5 笔误） | 新增 **D11**（`TypeInfo` 末位追加 `auraName`，已裁定扩）；§8 加行；§5 边界 4 的 `nsName` 笔误改 `auraName`；`decisions.md`/`known-degradations.md` 同步 |
| **P1-5**（Phase 7 的 W13b 与精确化冲突） | 阶段 6 新增第 8 步：同步 W13b（改断言报错）+ W13c（同实参通过）+ `change.md` §5 边界 10 + `READMEs/17` + phase7 plan 注记 |
| P2-1（§9.2 历史行） | §9.2 的 P0-1 行加「`methods` 部分已被 v5 取代」 |
| P2-2（`asInt` 使用点） | 阶段 2 第 1 步补「`reflect.cpp:167/176` 改按 `Any::Kind` 分派」 |
| P2-3（`Type::name()` 语义） | 阶段 3 第 5 步：`name()` 保持裸名，`auraName` 只用于 `typeByName` |
| P2-4（`invoke` 接收者槽位） | 阶段 2 第 1 步：`args[0]` = 接收者（与 `meta.h:72-73` 的 `recvOrNull[0]` 一致） |
| P2-5（`extractExports` 行号） | 阶段 6 第 4 步加「行号以实施时实际函数体为准」 |
| P2-6（内置表 `auraName`） | 阶段 1 P0-1 块：内置 4 条 `auraName = nullptr`（裸名匹配足够） |
| P2-7（`checkBound` const） | 已实测 `checkBound` **非 const**（`SemAnalyzer.h:656`）⇒ 直接调 `resolveType`，无替代入口需求 |

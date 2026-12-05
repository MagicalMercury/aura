# 已知降级与未实现清单（2026-12-02）

> **目的**：主人要求「完整列出来，有哪些东西被降级实现了，省的最后用真实代码跑测试时跑一个崩一个」。
> **口径**：只列**能力被简化 / 未实现 / 半实现**的点；每条给「现象 / 触发条件 / 测试风险 / 代码位置 / 建议」。
> **测试风险图例**：🔴 = 会崩或编译失败 · 🟡 = 能跑但静默错值 · 🟢 = 干净报错（可接受）· ⚪ = 未实现但无入口（调不到）
> **基准**：`4c4b5a2`（Phase 7 收官，1848/1848）；行号为 2026-12-02 实测。

---

## A. feature-20 `enum type` 的降级

| # | 项 | 现象 / 触发 | 风险 | 代码位置 | 建议 |
| :-: | :-- | :-- | :-: | :-- | :-- |
| A1 | **形态 3（泛型绑定）未实现** | `enum type Option<T> = {...}` ⇒ Sema 报 `generic enum type binding (spectrum 3) is not supported in v1`；`Some(T)` 的 payload 语法 ⇒ Parser 报通用 `expected '}' after enum body` | 🟢 | `DeclChecker.cpp:517-533`；`DeclParser.cpp:873-884` | v1 明确不做；D4 决定是否给友好诊断 |
| A2 | 形态 2 批 B（record / GC 指针关联值） | ✅ **已实现**（v1.1，2026-10-17）：`_val_*` 访问器 + `GcRootHandle{…, Global}` | — | `DeclEnum.cpp:200-315` | 非降级 |
| A3 | **深只读·返回值逃逸** | `fun f() -> Color { ... }` 返回后能否绕过只读？无 `ReturnStmt` 钩子 | 🟡 观察点 | `change.md §4.5 / §4.9.3-RS6` | 已知限制，未修 |
| A4 | **深只读·嵌套闭包 `cap_recv`** | 实测 `cap_recv` 对 enum 值接收者**不可达** ⇒ 不成立（v1.1 探针结案） | — | 同上 | 已关闭 |
| A5 | **`None` 不能作 variant 名** | `enum type E = { None }` ⇒ Parser 报 `expected variant name in enum (got "None")`（`None` 是字面量） | 🟢 | `DeclParser.cpp:875` | 文档写明；用户改 `Empty`/`Nothing` |
| A6 | 跨模块通用缺口 ①②④（record 同病） | ①跨模块协程识别 ②跨模块类型进函数签名缺 `namespace` 别名 ④无别名 `import` 类型名不限定 | 🟡 | `change.md 附十一 §六`；`TODO.txt [十一]` | 非 enum 专属；P2 待排 |
| A7 | bug-107 / 108 / 109 | 均为 `[x]` 已修（同名变体 match / enum 进函数签名 thunk / 非 ASCII 路径） | — | `issues/bugs/` | 已修 |
| A8 | `READMEs/02-lexical.md:18` 漂移 | 软关键字表缺 `pub`/`and`/`or`/`not`（`as` 已修） | 🟢 文档 | `READMEs/02-lexical.md:20` | Phase 8 S3 补 |
| A9 | **enum 文档几乎为零** | `03-types.md` 0 命中、`09-pattern-matching.md` 只写联合类型、速查表 0 命中 | 🟢 文档 | 全 READMEs | Phase 8 S3 补 |

## B. feature-21 Phase 7 `where` 的降级（2026-12-02 收官时登记）

| # | 项 | 现象 / 触发 | 风险 | 代码位置 | 建议 |
| :-: | :-- | :-- | :-: | :-- | :-- |
| B1 | ~~**接口泛型实参按裸名匹配**~~ **已修复（Phase 8 阶段 6）** | 旧：`impl Iterator<int>` 与 `impl Iterator<string>` 视为同界；现：`implHas` 现解析 `implTypeArgs` 逐项 `equals` 精确比较（空实参/多份同名实现仍按「唯一才通过」） | 🟢 已关闭 | `MetaMountChecker.cpp` 的 `implHas`（string/SemType 两版）+ `ImplRec.h`；W13b/W13c 锁定 | — |
| B2 | ~~**`Callable` 标注形态 `where` 不可达**~~ **已修复（Phase 8 阶段 6）** | 旧：`callableOriginsFromType` 对含未绑定泛型的 `FuncSemType` 返回 `{}` ⇒ erased；现：**保留 origins**（擦除只在 ExprClosure 生成包装侧）⇒ 标注形态也走精确 where 检查 | 🟢 已关闭 | `SemTypeUtils.cpp` 的 `callableOriginsFromType`；W15b（改名 `w15b_callable_annotation_keeps_where`）锁定 | — |
| B3 | ~~**跨模块 impl 关系不导出**~~ **已修复（Phase 8 阶段 6）** | 旧：`recordImplIfaces_` 只含本模块；现：`ModuleExports::impls` 导出 + 导入侧按 `alias::key` 合并 | 🟢 已关闭 | `ModuleManager.h` 的 `ModuleExports`；`SemAnalyzer` 的 extract/import 两侧 | — |
| B4 | **union 签名分支不检查**（**部分修复中**） | 阶段 6 的 6.5 原文落点（`CallInfer.cpp:593-626`）实为「union **接收者**的方法调用」，**无 `genericMap`**；B4 真落点是 `inferCallableCall` 的**多签名分支**（`CallInfer.cpp:403-442`）：只做实参 `isAssignable`，**未绑定 `genericMap`、未求值 `sig.where`** ⇒ 约束仍静默放行。补批处理中 | 🟡 静默放行 | `CallInfer.cpp:403-442`（`inferCallableCall` union 分支） | 补批：候选逐个绑定 `genericMap` + 静默求值 `where` |
| B5 | **泛型转发维持 `cannot infer`** | `T` 转发给未绑定 `U` 仍报旧诊断，`where` 不兜底 | 🟢 | — | 边界 3 |
| B6 | **`#type` / `#fun` 只做结构校验** | 不做实例化检查 | 🟡 静默放行 | `checkComptimeWhere` | 边界 9 |
| B7 | ~~**跨模块泛型 `type` 的 `where` 不检查**~~ **已修复（Phase 8 阶段 6）** | 旧：`ModuleExports::types` 不带 where；现：`typeWhere` 随类型一起导出/导入，消费侧与函数 where 同入口 | 🟢 已关闭 | `ModuleManager.h` 的 `ModuleExports::typeWhere` | — |
| B8 | **`#reflect.Type` 只有 `name`/`kind`/`id`** | 无 `params`（与 `#reflect.Target` 不同）；`kind` 对内置标量恒 `"prim"`、`id` 恒 0 | 🟡 信息缺失 | `Evaluator.cpp:64-71` | 边界 7；阶段 0 已修 `kind`（enum） |
| B9 | **跨模块 `by #f` 的 `#fun` 必须 `pub`** | 非 pub 报 `unknown compile-time function '#f'` | 🟢 | `DeclIndex::fun` | 文档写明 |

## C. feature-10 `reflect` 库的降级（**D3 的核心**）

| # | 项 | 现象 / 触发 | 风险 | 代码位置 | 建议 |
| :-: | :-- | :-- | :--: | :-- | :-- |
| C1 | ~~**`Any` 只承载 int**~~ **已修复（Phase 8 阶段 2）** | 旧：`Any{type_, asInt}` 只有 `int64_t`；现：四类表示 `I64/F64/Ptr/Nonev`（`Any::of_int/of_float/of_ptr/none` + `as_int/as_float/as_ptr/as_string` 读取面，不跨 kind 转换） | 🟢 已关闭 | `runtime/builtin/reflect.h:73-101` | 文档见 `READMEs/03-types.md` §3.7 |
| C2 | ~~**`Any` 无法从 Aura 侧构造**~~ **已修复（Phase 8 阶段 2，A2 使用点装箱）** | 旧：`type Any` 无字段、无构造语法、无隐式装箱；现：`[Any]` 元素位与 `invoke(e, [a])` 实参按元素自身类型装箱（能推断时 A1 直接替换为具体类型，不产生 `Any`） | 🟢 已关闭 | `src/CodeGen/ExprGen.cpp`、`UnionBoxing.cpp`；`builtins/reflect.aurai` | 实测 `let xs: [Any] = [2, "d"]` 可编译运行 |
| C3 | ~~**`invoke` 只支持 int**~~ **已修复（Phase 8 阶段 2，A4）** | 旧：实参 `CallArg::of(asInt)`（只有 I64）、非 I64 结果 throw；现：实参放开 `I64/F64/Ptr`、结果用 `sym->returnType` 定位 TypeInfo | 🟢 已关闭 | `runtime/builtin/reflect.cpp` 的 `invoke` | 实测 `reflect.invoke(e, [5])` 返回 `Any`（int 通道）；四类由 rt 单测覆盖 |
| C8 | ~~**`list`/`optional`/`union` 无 `TypeInfo` 生产者**~~ **已修复（Phase 8 阶段 2，A3）** | 旧：`kTypeTable` 只收用户声明类型 + 内置 4 标量 ⇒ 这些类型无法装箱；现：新增 `kContainerTypeTable`（按需生成 + 去重），覆盖 `[T]` / `Optional<T>` / `T\|U` / fun | 🟢 已关闭 | `runtime/meta.h` 的 `kContainerTypeTable`；`src/CodeGen/MetaEmit.cpp` | `typeInfoOf` 可查容器表 |
| C4 | **`invoke` 不支持 method 条目** | `throw "method entries need a receiver (not supported in 5b)"` | 🟢 干净报错 | `reflect.cpp:157-158` | 需要接收者参数设计；v1.2 |
| C5 | **`callable()` 恒 false** | 无 bit11（Fun）TypeInfo 生产者 | 🟡 恒 false | `reflect.cpp:145-146` | 需 Fun 类型元数据；v1.2 |
| C6 | **`Config.get` 无生产者** | 5b 不生成 Config 元数据 ⇒ Aura 层不可达 | ⚪ | `reflect.h:69-76` | v1.2 |
| C7 | **`type_equal` 跨模块** | 按条目 id；未知 id 退回 name | 🟢 | `reflect.cpp:139-141` | 边界 |

> **结论（历史，2026-12-02）**：当时 `Any` 是真·功能不全（C1+C2+C3 三条叠加），`VariantSpec.value()` 必须先补 C1–C3。**Phase 8 阶段 2 已全部补齐**（C1/C2/C3/C8 见上表，均为「已关闭」），`value()` 因此在阶段 3 完整落地。

## D. Phase 8 裁定状态（原「待定降级」项，**已裁定（Phase 8）**，2026-12-04 回写）

| # | 项 | 状态 | 说明 |
| :-: | :-- | :-- | :-- |
| D-1 | `reflect.kind` 保持 `string`（不改成 enum，`question.txt` #26） | **已裁定 A** | 原因：runtime↔生成代码循环依赖（见 decisions §D1.3） |
| D-2 | `VariantSpec.value()` | **已裁定：v2 完整实现** | 前提 = 先补 C1（`Any` 四类），按 `reflect-any-design.md` A1–A5 做（+5 批） |
| D-3 | `Entry.kind` / `Target.kind` 不动 | **已裁定 A** | 混合值域，独立重构 |
| D-4 | 形态 3 Parser 诊断 | **已裁定 A（不做）** | 与 v1 一致 |
| D-5 | 变体表发射门控 | **已裁定 A（`if (reflectUsed)`）** | — |
| D-6 | T11 跨模块 | **已实测，不再降级** | P1-1 探针（`scripts/f21_p8_probe_enum_import/`）：多文件 External 合并单表，enum 行由声明模块产出、导入方无重复行 ⇒ 跨模块 `variants()` 结构上可用；仅剩同名二义性 → 阶段 3 第 5 步给 `TypeInfo` 追加 `auraName` |
| D-7 | 测试落点 | **已裁定 A（新建两文件）** | — |
| D-8 | F22：`target.func()` 语义 | **已裁定：采纳实现 + 补文档** | 实参 = 形参当前值（实时读取）；`READMEs/17` §17.6.7 的使用限制表两行（`target.func()` 实参 / `target` 遮蔽）已按实现写好 |
| D-9 | F25：内置标量白送 `Comparable`/`Stringer` | **已裁定：保留四项并文档化** | `int`/`float`/`bool` → `Comparable`；`string` → `Comparable`+`Stringer`（阶段 6 第 7 步写进 `READMEs/17`） |
| D-10 | 泛型类型的 `TypeInfo` 粒度 | **已裁定 B：声明级留空 / 实例级进 `kContainerTypeTable`** | 布局随实参变化 ⇒ 声明级无 `offsetof` 可算、形参无 `TypeInfo` 可指（`decisions.md` §D10） |
| D-11 | `TypeInfo` 追加 `auraName`（跨模块限定名） | **已裁定 A：末位追加** | 否则同名冲突只能登记为降级（违反铁律）；影响面见 `decisions.md` §D11 |
| D-12 | 注解器可贴目标 / `#where` 四界 | **已裁定：注解器 = `fun`+`method`（真织入）；`type`/`interface` 报错** | 主人 2026-12-03 澄清：`#where` 四界在 `#fun`/`#type` 上通用，但按消费者分两套（`annotatorTargets()={fun,method}` / `mountTargets()` 四界）；`interface` 对 `#type` 接受但不强制。见 `decisions.md` §D12 |

## E. 未修缺陷（会直接崩或错值）

| # | 缺陷 | 风险 | 状态 |
| :-: | :-- | :-: | :-- |
| E1 | `bug-105` write_file content GcString dangling in IIFE handle | 🔴 | `pending_fix` |
| E2 | `bug-119` `str` 静默把容器格式化成 `true` | 🟡 静默错值 | `pending_fix` |
| E3 | `bug-125` 闭包形参为 `Io` ⇒ CodeGen 内部错误 | 🔴 编译失败 | `pending_fix` |

## F. Phase 8 收口台账（2026-12-04）

| # | 项 | 现象 / 触发 | 风险 | 代码位置 | 说明 |
| :-: | :-- | :-- | :-: | :-- | :-- |
| F1 | **sized-array `[T; N]` 与 `#fixed(...)` 语法未实现** | 语言层**没有**这两个构造：`ListType` 无 `length` 字段（`src/AST/Type.h:30`）、`TypeParser.cpp` 只认 `[T]`（遇 `;` 报错）、`#fixed` 全仓零定义（被当挂载前缀）⇒ 阶段 6 的「类型位求值」**无语法可触发**，T43/T44 无法端到端验证 | 🟢 无行为（语法不存在） | `src/CompileTime/EvalPass.cpp` 的 `walkTypeExpr`、`src/Module/ExpandConst.cpp` 的 `typeSlot` —— 递归已按**通用形态**落地（所有 TypeExpr 节点都下钻） | 语法实现后即刻生效，无需再改求值器；届时补 T43/T44 等价用例 |
| F35 | **跨模块同名类型无法区分（`TypeInfo.auraName`）** | 旧：`kTypeTable` 行名是裸名、`TypeInfo` 无命名空间字段 ⇒ 两个模块各声明同名 enum 时 `reflect.type("Color")` 无法区分。**已关闭（Phase 8 阶段 3）**：`TypeInfo` 末位追加 `auraName`（Aura 限定名 = 文件 stem + "." + 类型名，如 `a.Color`），`typeByName` / `typeInfoOf` 裸名落空后走两级 `auraName` 匹配；`Type.name()` 仍返回裸名 | 🟢 已关闭 | `runtime/meta.h` 的 `TypeInfo.auraName`；`reflect.cpp` 的 `typeByName` 两级循环；`MetaEmit.cpp` 渲染第 10 列 | 文档见 `READMEs/03-types.md` §3.2（enum 小节） |
| F23 | **类型位求值（`[T; N]` / `#fixed(...)` 的位置）** | 旧：类型位里的 `#const` 不展开。**已关闭（Phase 8 阶段 6）**：`EvalPass.cpp` 的 `walkTypeExpr` / `ExpandConst.cpp` 的 `typeSlot` 对所有 TypeExpr 节点**通用递归**下钻；语言层没有 `[T; N]` / `#fixed` 语法（见 F1）⇒ 无入口触发，T43/T44 无法端到端验证 | 🟢 已关闭（求值侧） | `src/CompileTime/EvalPass.cpp` 的 `walkTypeExpr`、`src/Module/ExpandConst.cpp` 的 `typeSlot`；语法缺口见 F1 | 语法实现后即刻生效，届时补 T43/T44 等价用例 |

---

## 汇总：按「会不会崩」排序

| 级别 | 条目 |
| :-- | :-- |
| 🔴 **会崩/编译失败** | E1（GcString 悬垂）· E3（Io 闭包 CodeGen） |
| 🟢 **已修复（Phase 8 阶段 2）** | C1（`Any` 四类）· C2（Aura 侧装箱）· C3（`invoke` 四类）· C8（容器 TypeInfo）——见 §C |
| 🟡 **静默错值/放行** | A3（返回值逃逸）· A6（跨模块缺口）· B4（union 多签名分支 `where` 仍放行，补批中）· B6（#type 结构）· B8（三字段）· E2（str 容器） |
| 🟢 **已修复（Phase 8 阶段 6）** | B1（接口实参精确比较）· B2（Callable 标注形态 `where` 可达）· B3（跨模块 impl 导出）· B7（跨模块泛型 `type` 的 `where`）——见 §B |
| 🟢 **干净报错（可接受）** | A1（形态 3）· A5（None 变体名）· B5（cannot infer）· B9（by #f pub）· C4（method 无接收者）· C5（callable 恒 false） |
| ⚪ **无入口（调不到）** | C6（Config.get） |
| 🟢 **文档债（已关闭，Phase 8 阶段 7）** | A8（02-lexical 软/硬关键字）· A9（enum 文档：`03-types` §3.2 / `09-pattern-matching`） |
| 🟢 **已关闭缺口（Phase 8）** | F35（`TypeInfo.auraName`，阶段 3）· F23（类型位求值通用递归，阶段 6；语法缺口见 F1） |

> **给测试的提醒**：用真实代码跑之前，优先避开 🔴 两条（`Io` 形参闭包 = E3、`write_file` 悬垂 = E1）；🟡 条目要**预期为已知行为**，不要当成 bug 报。C1–C3/C8 已由 Phase 8 阶段 2 修复，`Any` / `invoke` / 容器 `TypeInfo` 不再是风险项。

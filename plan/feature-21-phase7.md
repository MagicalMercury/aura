# plan — feature-21 Phase 7：`where`（泛型约束）

> **版本**：**v4**（2026-12-02）——**终审通过**（终审仅剩 1 项 P1 批次顺序 + 8 条 P2 笔误，已全部修订：`FuncExport.where` 与 `importFuncSymbol` 同批移入 S1、5 构造点+1 `cloneMethodSig`、S2b 复用 C1 辅助、S4 只留 `applyGenericMap`、`implArgs` 生命周期注明、`W1–W17`、`DeclChecker` 3 处、§2 伪码版本号、S1 改动 4「前三条」）。
> **下一步**：已转 `change.md`（Phase 7 实施稿）。
> **权威规范**：`issues/features/feature-21-compile-time-metadata-system.md` §5 全节（约 606–702）+ Phase 7 章节（约 179–181）。
> **调研依据**：`scripts/f21_p7_recon_report.md`（总体，480+ 行）+ `scripts/f21_p7_detail_recon.md`（细化，1269 行，A1–G4 逐条带行号）。
> **基线**：Phase 6 已提交 `268ffed`；全量单测 **1825/1825**；bug-126 已修复。
> **本稿定位**：可直接转 `change.md` 的实施方案（改哪个文件、插在哪、签名怎么变、怎么验证）。

---

## §0 范围与验收

`where` 约束**声明的类型参数**（与 `#where` 约束**挂载点**是两个关键字）。

| 项 | 内容（规范 §5） |
| :-- | :-- |
| 能挂在哪 | `fun` / 方法（`fun (self X) m()`）/ `#fun` / `type` / `interface` / `#type` |
| 目标 | 该声明引入的类型参数 `T`/`U`…，或方法所属类型 `Self`；**具体类型名非法** |
| 界 | `impl I`（可带实参 `impl Iterator<int>`）／`by #f`（收 `#reflect.Type`，返 `bool`）／`{...}` 多界包（包内逗号 = AND） |
| 连接 | 顶层逗号 = **AND**；介词在时 `:` 可省；**同名目标重复 ⇒ 报错**（Parser 已实现） |
| 时机 | **实例化时**：参数位 → 调用点推断实参后；隐式 → 返回闭包被调用时 |
| 边界 | `where { T }` 合法不报错 |
| 交付 | §5.7 例集全过；`where { T }` 不报错 |

**验收判据**（逐条）：

- [ ] W1–W4 正例通过；W5–W10 负例报对应诊断；W11–W13 按裁定（见 §2）。
- [ ] `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变；`example/used/1–6.aura` 全过。
- [ ] 全量单测 ≥ 1825 + 新增，**0 failed**。
- [ ] 无 `import reflect` 且无注解的工程，产物与基线**字节级一致**（where 检查不产出任何代码）。

**非目标**：`#where`（Phase 5a/5c 已完成）；enum 值域（Phase 8）；泛型转发改造（Q6）。

---

## §1 现状事实（F1–F20，均带出处）

| # | 事实 | 位置 |
| :-: | :-- | :-- |
| F1 | Parser 六挂点**已全部建节点**：`Decl::where`（值语义 `WhereClause`）；重复目标/`throws` 拒绝/`:` 可省/空界均已落地 | `Stmt.h:401`；`DeclParser.cpp` |
| F2 | **Sema 零消费**：`Decl::where` 只有 Parser 写、无人读 | grep 附录 |
| F3 | `#where` 与 `where` 完全隔离：`MetaMountChecker::checkWhere` 只吃 `mountWhere`，并用 `ct::mountTargets()` 白名单把泛型目标判 fail | `MetaMountChecker.cpp:185`、`MountTarget.h:11-14` |
| F4 | `Bound.selfTarget` 只服务 `#where`；泛型侧 `where { Self impl I }` 只是 `target=="Self"` 字符串 | P5-1 + 调研 |
| F5 | `Bound` **无 `implArgs`**：`impl Iterator<int>` 的 `<int>` 被 `parseType()` 后丢弃 | `DeclParser.cpp:566-570`（Self 分支）、`:576-580`（impl 分支） |
| F6 | **`Symbol` 无 `Decl*`/`where`**；Symbol 含 `unique_ptr` ⇒ 不可拷贝、插入全走 `defineGlobal(std::move)` | `Symbol.h:32-63` |
| F7 | `checkCallArgs` 签名在 `GenericSubstitution.cpp:171-178`（声明 `SemAnalyzer.h:191-198`）；**实际调用点 9 处**（本小姐复核：`CallInfer.cpp:160/224/327/377/433/468/716/793/825`），且 7 处把 `dc` 作**第 7 实参** ⇒ **新参数只能加末尾**（`defaultCount` 之后） | 复核成立 |
| F8 | `implHas(typeName, iface)` 只查 `recordImplIfaces_`（键来自 `recordTypeKey`）⇒ 内置 `int`/`string` 恒 false | `MetaMountChecker.cpp:100-104`；`DeclChecker.cpp:238-247` |
| F9 | `genericMap` 在 `checkCallArgs` 内由 `:223` 填充（`collectGenericMapping`）；**conflict 报错块在 `:229` 结束**，`:237` 起是 record 字面量传播 ⇒ **where 求值插在 `:229` 之后、`:237` 之前** | 细化调研 B2 |
| F10 | **`FuncSemType` 全仓 0 处聚合初始化**（唯一 `FuncSemType{` 命中是 `ExprInfer.cpp:100` 的**注释**，本小姐复核）；10 处 `make_unique<>()` 逐字段构造 ⇒ 加字段零编译风险 | 复核成立 |
| F11 | **`MethodSig` 全仓 0 处聚合初始化**；6 处逐字段构造；`InterfaceSemType::equals` **不比** `hasDefault`/`hasCppImpl`/`defaultCount` ⇒ 加 where 不影响 equals | `SemType.h:156-164`；`SemType.cpp:208-227` |
| F12 | `FuncExport` 只有 `params`/`returnType`/`throws`；填写点在 `SemAnalyzer.cpp:304-318`（`buildFuncExport`）+ 调用点 `:334`(ctor)/`:338`(fun)；导入侧 `:244-261` | `ModuleManager.h:28-32` |
| F13 | `inferCallableCall` 单一签名分支**已持 `genericMap`**（`checkCallArgs` 在 `:377`，返回 `:378`）；**union 分支 `:380-419` 无 genericMap** | `CallInfer.cpp:370-379` |
| F14 | `origins` 去重唯一改动点 = `joinOrigins`（`SemTypeUtils.cpp:584-594`，按 `d->equals(*o)` 去重）；只被 `ExprInfer.cpp:273`、`ExprInferMisc.cpp:290` 调用 | 细化调研 B6/F |
| F15 | `inferCall` 返回类型 `applyGenericMap` 的 4 处：函数 `:161-162`、构造 `:303-304`、函数类型变量 `:328-329`、import 命名空间 `:469-470`（函数分支返回点 `:205`） | 细化调研 B3 |
| F16 | `inferMethodCall` 返回类型 4 处：enum `:717-718`、接口 `:661-677`、record `:794-807`、record 字段闭包 `:826-827`；方法查找统一 `findRecordMethod`（`SemTypeUtils.cpp:596-622`） | 细化调研 B4 |
| F17 | **`typeIndex` 已是函数级**（单文件 `main.cpp:190`、多文件 `:423`）；**只有 `ctIndex` 是块作用域**（单文件 `:218` 在 Phase 6 的 `{ }` 块内、多文件 `:425`） | 复核成立 |
| F18 | Sema 并行：`std::async` at `main.cpp:577-578`，每模块独立 `modDiag` ⇒ 每模块一个 `Evaluator` 无共享写 | `main.cpp:529-578` |
| F19 | `by #f` 载体已就位：`callMountPredicate`（`Evaluator.h:99-100` / 实现 `:409-418`，唯一 bool 校验）、`makeTypeView`（`Evaluator.cpp:38` 匿名 namespace 开、`:73` 闭、实现 `:64-71`）、`TypeIndex::find`（`TypeIndex.h:27-28`） | 细化调研 D1–D4 |
| F20 | **bug-126 会改写 where 目标的语义**：`Parser::collectImplicitTypeParams`（`DeclParser.cpp:694-708`，调用点 `:434`/`#fun`、`:753`/`fun`）把返回类型里出现的 where 目标自动追加进 `decl->typeParams` ⇒ **S1 校验必须读 Parser 之后的 `decl->typeParams`**，不能只看显式 `<>`；且该机制**仅 `fun`/`#fun` 有**，`type`/`interface`/方法没有 | 细化调研 ① |

---

## §2 裁定记录

### Q1 ✅ 内置类型与 `impl`：采纳 `out.md` 的 C′（含本小姐修正）

**三条硬事实**（决定 A/B/C 都不够）：

| # | 事实 | 位置 |
| :-: | :-- | :-- |
| N1 | `Comparable<T>` 视图是 `{ int32_t (*cmpFn)(GcObject* self, T); GcObject* self; }` —— **`int32_t` 无法包成视图** | `runtime/builtin/interfaces.h:86-89` |
| N2 | CodeGen 的 `<`/`==` 接口分发**只认 `RecordSemType`**；泛型体内 `T` 是 `GenericSemType` ⇒ 不走该分支 | `ExprBinary.cpp:91-104` |
| N3 | 泛型函数体生成 **C++ 模板**，`a.cmp(b)` 原样变成 `a.cmp(b)` ⇒ 实例化成 `int32_t` 后**没有成员 `cmp`** | CodeGen |

**C′ 的修正版伪码（v3，含 out.md 审查 P0-1 的 4 处硬缺陷 + 复审 P1-4 的 enum 值语义分流）**：

> ⚠️ **四处硬缺陷（原 v1 伪码不可编译，审查实测）**：
> - **R1 命名空间**：`interfaces.h:44` 是 `namespace aura_rt {`，**没有** `interfaces` 嵌套 ⇒ 生成代码必须是 **`aura_rt::compare_any`**，不是 `aura_rt::interfaces::compare_any`。
> - **R2 缺 include**：`interfaces.h:39-42` 只 include `types.h`/`gc.h`/`callable.h`/`iterator.h`；`types.h:26-27` 仅前置声明 `GcString` ⇒ 用 `a->view()`/`GcString::from` 前必须 **`#include "string.h"`**。
> - **R3 record 指针语义**：Aura record 映射成 `struct T : GcObject`（`types.h:41-42`），泛型实参实例化为 **`User*`** ⇒ 成员访问是 `a->cmp(b)` / `a->to_string()`，不是 `a.cmp(b)`。
> - **R4 格式化偏差**：`GcString::from(std::to_string(a))` 会绕过既有重载（`string.h:43-51`）——`bool` 变 `"1"/"0"` 而非 `"true"/"false"`、`double` 固定 6 位 ⇒ **直接 `GcString::from(a)`**（重载表已覆盖 int/int64/double/bool 与 `GcString*`）。

```cpp
// runtime/builtin/interfaces.h —— 顶部补 #include "string.h"（R2）
#include "string.h"          // GcString 完整定义（view/from 的重载表）

namespace aura_rt {          // R1：本文件就是 aura_rt，不要再嵌套 interfaces

// 三路比较：泛型 T 在 Sema 侧无法静态定类型，用 if constexpr 延迟到实例化。
template <class T>
int32_t compare_any(const T& a, const T& b) {
    if constexpr (std::is_convertible_v<T, GcString*>) {
        auto va = a->view(), vb = b->view();          // string：string_view 字典序
        return va < vb ? -1 : (vb < va ? 1 : 0);
    } else if constexpr (std::is_arithmetic_v<T>) {
        return a < b ? -1 : (a > b ? 1 : 0);          // int/float/bool
    } else if constexpr (std::is_pointer_v<T>) {
        return a->cmp(b);                             // record：T* 指针（R3）
    } else {
        return a.cmp(b);                              // enum 等**值语义**（P1-4）
    }
}

template <class T>
GcString* to_string_any(const T& a) {
    if constexpr (std::is_convertible_v<T, GcString*>) return a;               // string：自身
    else if constexpr (std::is_arithmetic_v<T>)      return GcString::from(a); // R4：走重载表
    else if constexpr (std::is_pointer_v<T>)         return a->to_string();    // record
    else                                             return a.to_string();     // enum 值语义
}

} // namespace aura_rt
```

> **⚠️ P1-4（复审）：不能一律用 `->`** —— Aura 的 **enum 是值语义**（`ExprMethodCall.cpp:88-90`：「enum 接收者恒为【值语义】⇒ 成员访问运算符必须 `.`」），且 enum 方法会进 `typeMethods_`（`DeclChecker.cpp:180-181` 的 `recordTypeKey` 对 enum 返回 canonicalName），enum 实现 `Comparable`/`Stringer` 是合法的 ⇒ 泛型实参 `T = Color`（值）时 `a->cmp(b)` **编不过**。所以必须 `is_pointer_v<T>` 分流：指针（record）走 `->`，值（enum）走 `.`。

> **浮点 NaN 边界（审查提醒，写进 §5）**：`a < b ? -1 : (a > b ? 1 : 0)` 把 NaN 视为相等（返回 0），与 IEEE 全序不一致。Aura 的 `float` 比较不要求 NaN 全序时**可接受**，显式记入边界。

**CodeGen 落点（`genMethodCall`，按审查 C1–C3 修正）**：

- **C1**：`isUnboundGenericInScope` 是 `ExprBinary.cpp:132-139` 里 `+` 分支内的**局部 lambda**，`genMethodCall` 里不能直接调用 ⇒ **提为 `CodeGenerator` 私有辅助**（`CodeGen.h` 加声明、`ExprBinary.cpp` 改为调用它），供两处共用。
- **C2**：**必须走 `genGcRootedArgs`**（与 `plus_generic` 一致，`ExprBinary.cpp:142-145`）——未绑定泛型时 T=值类型不生成 `GcRootHandle` 假根（bug-14）。
- **C3**：插入位置 = `genMethodCall` 开头、**union 判定（`:94-97`）之后**、`sync` 特判（`:106-146`）之前或之后均可，但必须在 `genExpr(*e.object)`（`:148`）**之前**；方法名 `cmp`/`to_string` 与现有特判不冲突。

```
接收者 inferredType 是未绑定 GenericSemType（resolvedName 空 + name ∈ currentTParams_）
且 method == "cmp"（1 实参）或 "to_string"（0 实参）
⇒ genGcRootedArgs(args, "aura_rt::compare_any({0}, {1})") / "aura_rt::to_string_any({0})"
```

### Q2 ✅ `Self`：只支持非泛型 receiver

`Self` → `MethodDecl::receiverType`（`Stmt.h:654-691`），用 `recordTypeKey` 规范化后走 `implHas`；receiver 带泛型实参（`Stack<T>`）⇒ 明确诊断。`Self` 用在普通 `fun` 上 ⇒ 报错。

### Q3 ✅ 隐式闭包：做 B″ 最小溯源

| # | 决定 |
| :-: | :-- |
| 1 | `FuncSemType` 加 `const WhereClause* where = nullptr`（`SemType.h:114-121`） |
| 2 | **`equals` 忽略 where**（`SemType.cpp:174-183` 零改动）、**`clone` 复制**（`:195-203` 加 1 行）、`toString` 忽略（`:184-194`） |
| 3 | **`joinOrigins`（`SemTypeUtils.cpp:584-594`）去重时保留 where 非空者**（否则同签名的无约束副本会吞掉约束） |
| 4 | 只在「返回类型是 `FuncSemType`」的边界挂接：`inferCall` 4 处（F15）+ `inferMethodCall` 4 处（F16） |
| 5 | `inferCallableCall` 单一签名分支用 `genericMap` 调求值（`CallInfer.cpp:377` 之后）；**union 分支无 genericMap ⇒ 降级为不检查**（写边界） |
| 6 | 跨模块经 `FuncExport.where` 带上（与 B2 同批） |

**前置已解放（实测）**：bug-126 已修 ⇒ `fun make_mapper() -> Mapper<T,U> where {...}` rc=0；`Mapper<T,U>` 形态不踩 unbound-generic gate；调用点 `m(xs, f)` rc=0（约束当前静默放行）。

### Q4 ✅ `by #f`：路线 (b)

Sema 内每模块建 `Evaluator`（`unique_ptr` 成员）+ 只读全量 `DeclIndex`；**只需提升 `ctIndex`**（F17：`typeIndex` 已是函数级）。注入点：单文件 `main.cpp:253` 后、多文件 `main.cpp:534` 后（`runSemaModule` 内）。

### Q5 ✅ `Bound::implArgs`：用 `shared_ptr<TypeExpr>`

`Bound` 定义 `Stmt.h:374-380`（**无 clone、纯值语义**）；`WhereClause` 拷贝点 3 处（`Stmt.h:406/442/462` 的 `std::make_unique<WhereClause>(*x)`）⇒ **`shared_ptr` 全部照旧可编译，`unique_ptr` 则 3 处全炸**。
**代价（写进边界）**：`Decl::clone()` 后克隆体与原体**共享**同一批 `TypeExpr` 节点（当前只读，安全）。

### Q6 ✅ 泛型转发不改

维持 `cannot infer type parameter(s)`（`CallInfer.cpp:182-204`）；写进边界。

### Q7 ✅ body 方法集不校验

`CallInfer.cpp:1023-1024` 的放行保持；Q1-C′ 顺带解决 `int.cmp` 的 CodeGen 问题。

### 实施裁定（调研新增，R-A ~ R-F）

| # | 裁定 |
| :-: | :-- |
| **R-A** | `checkCallArgs` 新参数**加在末尾**（`defaultCount` 之后）——7 处把 `dc` 作第 7 实参，中间插入会类型错位 |
| **R-B** | `Bound::implArgs` 用 `shared_ptr`（见 Q5）；浅拷贝边界写进 change.md |
| **R-C** | **`ModuleExports::types` 不带 where** ⇒ **跨模块泛型 `type Grid<T> where {...}` 的实例化约束不在本阶段支持**，写进边界（要支持需另加 `typesWhere` 表） |
| **R-D** | `SemAnalyzer` 加 `std::unique_ptr<Evaluator>` 成员会触发**不完整类型析构坑**（`SemAnalyzer.h` 只有 `ct::` 前置声明）⇒ 必须加 `~SemAnalyzer();` 并在 `.cpp` `= default`（或直接 include `Evaluator.h`） |
| **R-E** | S1 的「目标必须是已引入类型参数」**读 Parser 之后的 `decl->typeParams`**（F20：bug-126 会改写） |
| **R-F** | `joinOrigins` 去重保留 where 非空者（Q3-3） |

---

## §3 实施分期

> 每期结束必须：`cmake --build build` + `cmake --build test/build` + 全量单测 ≥ 基线 0 failed。

### S1 — 结构校验（Sema，零 Evaluator）

**改动 1：`src/Sema/Symbol.h`**（`:32-63`）+ **`src/Module/ModuleManager.h`**（`:28-32`）

```cpp
// Symbol.h
    const WhereClause* where = nullptr;   // feature-21 Phase 7：泛型约束（out.md B3：比 const Decl* 更小）

// ModuleManager.h 的 struct FuncExport
    const WhereClause* where = nullptr;   // 终审 P1：与 Symbol.where 同批加，供 S1 的跨模块导入填充
```

（`WhereClause` 需前置声明；`Symbol` 含 `unique_ptr` ⇒ 不可拷贝，`defineGlobal(std::move)` 不受影响）

> **⚠️ 终审 P1（批次顺序）**：`FuncExport::where` 原排在 S2，但 S1 的跨模块导入（`importFuncSymbol`）要填 `sym.where = f.where` ⇒ **必须在 S1 加**，否则 S1 编译失败。按终审方案 A：`FuncExport::where` 与 `importFuncSymbol` 填充**一起放 S1**；S2 只保留 `MethodSig` / `ModuleExports::methods` 部分。

**改动 2：填充点 4 处 + 跨模块 1 处**（按 `out.md` §3-2 / §3-3 修正）

- `DeclChecker.cpp:415-472`（fun）、`:476-498`（method）、`:350-356`（type 前向）
- **`TypeResolver.cpp:380` 的 `declareInterface`**（interface 的 `Symbol` 构造点）—— ⚠️ v1 写的 `:455-467` 是 `sym->interfaceMethods` 的 `MethodSig` 占位填充，**不是 Symbol 构造**
- `SemAnalyzer.cpp:246-260` 的 `importFuncSymbol`：**填 `sym.where = f.where;`**（`f` 是 `FuncExport`；`FuncExport::where` 已在改动 1 同批加好）
- **删掉 enum 前向填充**（v1 的 `DeclChecker.cpp:532-537`）：那是 `declareEnumDecl` 的前向占位，`EnumTypeExpr` 无 `typeParams`，原稿 §5.1 也不含 enum ⇒ 无意义

**改动 3：`SemAnalyzer` 新增 `checkGenericWhere(const Decl&)`**
- 调用点：`SemAnalyzer.cpp:13-19` 的 `analyze()` 主流程里，与 `checkMetaMounts()` 同层（`declareTopLevel` 之后）。
- 校验四条（**第 4 条为复审 P1-6 新增**）：
  1. 目标 ∈ `decl->typeParams`（**Parser 之后的**，F20）或 `"Self"`（且 `Self` 仅 `MethodDecl`）；
  2. 具体类型名 ⇒ 错误（`where { Point impl Comparable }`）；
  3. `Bound::Kind::Impl` 的接口名存在（`SymKind::Interface`）；
  4. **`Self` 目标的约束检查（声明期）**：`Self → MethodDecl::receiverType`，用 `recordTypeKey` 规范化后走 `implHas`（`impl` 界）；非泛型 receiver 才检查，泛型 receiver（`Stack<T>`）按 Q2 报「暂不支持」。**这是 `describe`（W9/W16）的核心语义**——只验语法不验约束等于没做。
- **`by #f` 的存在性检查不在本批**（F19/§6.5-B4：Sema 符号表不含 `#fun`，查不到）。

**改动 4：`#fun`/`#type` 独立遍历**
- `#fun`/`#type` 是 `isComptimeDecl`，不走 `declareTopLevel`（`SemAnalyzer.cpp:122`）⇒ 在 `analyze()` 末尾加一条**不依赖符号表**的 AST 遍历，对它们的 `where` 做**前三条**校验（第 4 条 `Self` 只适用于 `MethodDecl`，此处不适用；接口名存在性可查 `typeSymbols`）。

**验证**：`test/sema/test_sema_where.cpp` W1–W10（见 §4）；全量 ≥ 1825。

### S2 — `impl I` 实例化检查 + where 载体三处

**改动 1：where 载体**
- `Symbol::where`（S1 已加）
- `InterfaceSemType::MethodSig` 加 `const WhereClause* where = nullptr`（`SemType.h:156-164`）；**5 个构造点**逐字段赋值（`DeclChecker.cpp:195-216`、`GenericSubstitution.cpp:143-151`、`SemTypeUtils.cpp:212-221`/`:438-447`、`TypeResolver.cpp:461-466`）+ **`cloneMethodSig`（`SemAnalyzer.cpp:88-98`，在 `:96` 之后补一行 `n.where = s.where;`）**（复审 **P0-2**：它是 `MethodSig` 的唯一深拷贝辅助，导入侧 `:286`、导出侧 `:363` 都走它；不补 ⇒ 跨模块 where 全丢）
  - ⚠️ 终审 P2-4：v3 把 `SemAnalyzer.cpp:89-97` 当成第 6 个构造点，其实它就是 `cloneMethodSig` 的函数体 ⇒ 实际为 **5 个构造点 + 1 个 `cloneMethodSig`**
- `FuncExport::where`：**S1 已加**（终审 P1 批次调整）；S2 只需在 `SemAnalyzer.cpp:334`/`:338` 填值，不改 `buildFuncExport` 签名
- **`ModuleExports::methods`**（`ModuleManager.h:45`，类型 `map<string, vector<InterfaceSemType::MethodSig>>`）：`MethodSig::where` 随类型带上；**导出循环在 `SemAnalyzer.cpp:345-365`**（复审 **P0-3**：v2 写的 `:304-318` 是 `buildFuncExport`，**不处理 methods**）、导入侧 `importExports`（`:244-261`，`cloneMethodSig` 会带上 where）

**改动 2：`checkCallArgs` 末尾加参数**

```cpp
// 声明（SemAnalyzer.h:191-198）—— 默认值只写这里
void SemAnalyzer::checkCallArgs(..., const WhereClause* where = nullptr);
// 定义（src/Sema/GenericSubstitution.cpp:171-178）—— 不重复写默认值
```

- ⚠️ **路径更正**（`out.md` §3-6）：是 `src/Sema/GenericSubstitution.cpp`，**不是** `src/Sema/Checker/GenericSubstitution.cpp`
- where 求值插入点：`GenericSubstitution.cpp:229` 之后、`:237` 之前（F9）

**改动 3：`evaluateWhere(const WhereClause&, const genericMap&) -> ok/fail+原因`**
- `Pack` 递归 AND（结构照 `MetaMountChecker::checkBound` 的包处理，`:162-169`）
- 失败诊断一条、带原因

**改动 4：`implHas` 扩展 + 约束实参比较（`out.md` P1-8 + 复审 P0-1 修正）**

> ⚠️ **P0-1（复审新引入）**：**不能改既有签名** —— `bool implHas(const std::string& typeName, const std::string& iface)`（声明 `SemAnalyzer.h:614`，定义 `MetaMountChecker.cpp:100`）有 **3 个既有调用点**都传字符串：`MetaMountChecker.cpp:124` / `:130`（`receiverTypeName(*m)`）、`:136`（`t->name`）。直接换签名 ⇒ 这 3 处编译失败。

```cpp
// 保留旧重载（#where 侧继续用，3 处调用点零改动）
bool implHas(const std::string& typeName, const std::string& iface) const;

// 新增语义类型重载（泛型 where 侧用）
// 约束侧是 Bound::implArgs（shared_ptr<TypeExpr>）；实际侧是 genericMap（unique_ptr<SemType>）
// ⇒ 必须先把 TypeExpr resolveType 成 SemType，再与实参 SemType 比较；**不能**「TypeExpr 转字符串比」
bool implHas(const SemType& concrete, const std::string& iface,
             const std::vector<const SemType*>& implArgs) const;
```

- 旧重载**原地不动**；新重载内部可复用旧逻辑（`SemType` 取规范名后调旧重载的 `recordImplIfaces_` 查询）
  > ⚠️ 已被 Phase 8 取代（implHas 改为精确比较，见 change.md 阶段 6）。
  > （两版 `implHas` 均去 `const`、string 版加第 3 参 `implArgs`；`recordImplIfaces_` 由 `map<string,set<string>>` 改为 `map<string,vector<ImplRec>>`。）
- ⚠️ **生命周期（终审 P2-7）**：`implArgs` 是**裸指针** vector ⇒ 元素必须由调用方保证在调用期间存活（`resolveType` 的产物存进 `typeStore_` 或局部容器，change.md 落实）
- 衔接：`evaluateWhere` 拿到 `Bound::implArgs`（`TypeExpr`）后**先 `resolveType(...)`**（Sema 内已有该函数）再调用新重载
- 内置标量分支由 **S2b** 提供（本批不特判）

**改动 5：`Bound::implArgs`（Q5）**
- `Stmt.h:374-380` 加 `std::vector<std::shared_ptr<TypeExpr>> implArgs;`（需 `#include <memory>`）
- `DeclParser.cpp:566-570`（Self 分支）/`:576-580`（impl 分支）：`parseType()` 结果转 `shared_ptr` 存入

**改动 6：`applyTypeArgs` 加检查**（`TypeResolution.cpp:272-281`）——`type Grid<T> where {...}` 实例化；**跨模块 `type` 不查**（R-C 边界）
- ⚠️ **跳过条件**（`out.md` P1-7）：`typeArgs` 含 `GenericTypeRef`（未具体，如声明期 `Grid<T>` 自引用）时**必须跳过**，否则声明期/自引用会误报

**改动 7：9 个调用点传 where**（`CallInfer.cpp:160/224/327/377/433/468/716/793/825`——本小姐复核确为 **9 处**，v1 的「8 个」是错的）

**改动 8：interface 实例化检查（复审 P1-7）**

- `resolveType` 的 `NamedType` 分支：解析到**带 `where` 的泛型 interface** 且带类型实参时（如 `Box<NonComp>`），用 `evaluateWhere` 检查（与 `applyTypeArgs` 同层）
- ⚠️ **`#type` 的实例化检查不在本阶段**（`#type` 是元数据类型，实例化发生在挂载处、语义另论）⇒ 只做 S1 结构校验，写进 §9-6 差异记录 + W17 用例

**验证**：W11–W13；`max`/`collect`/`Grid<NonComp>`；全量 ≥ 1825。

### S2b — Q1 的 C′（独立可回滚）

1. **Sema**：`implHas` 加内置 fallback 表（`int`/`float`/`bool`/`string` → `Comparable`；`string` 另加 `Stringer`），用户显式 impl 优先。
2. **runtime**：`runtime/builtin/interfaces.h` 加 `compare_any` / `to_string_any`（按 §2-Q1 修正版）。
3. **CodeGen**：`genMethodCall` 开头加泛型 `cmp`/`to_string` 分支——**调用 C1 提炼出的 `CodeGenerator::isUnboundGenericInScope` 私有辅助**（不要复制 `ExprBinary.cpp` 的旧局部 lambda）+ `genGcRootedArgs` 包装。
4. **验证**：`max` 用 `int` 与 `Point` 各一遍；`report` 的 `to_string`；全量回归 + `example/`。

### S3 — `by #f` + `#f` 存在性

1. **`#f` 存在性**：`DeclIndex::fun` 的**实测签名**（`out.md` P1-9：plan 里写的 `index_.fun(name, modulePath_)` 未核实 ⇒ change.md 必须以实测为准，禁止凭记忆）；文案复用 `EvalPass` 的 D1/D2。
2. **`makeReflectTypeView` public**（`Evaluator.h/.cpp`）：`makeTypeView` 现为 `Evaluator.cpp` 匿名 namespace 内的私有函数（匿名 namespace 范围 `:38-73`，函数实现 `:64-71`）。
3. **`SemAnalyzer` 注入**：`const DeclIndex*` / `const TypeIndex*` 成员 + `std::unique_ptr<Evaluator>`（**R-D 析构坑：必须显式 `~SemAnalyzer();` 并在 `.cpp` `= default`**）。
4. **`main.cpp` 提升 `ctIndex`**（F17：只有它是块作用域）：单文件 `:218`（在 `:212-238` 的 `{}` 内）→ 函数级；多文件 `:425` 同理；注入点：单文件 `sema.setMetaContext(...)`（`:253`）之后、多文件 `runSemaModule`（`:530`）开头。
5. **`callTypePredicate(const FunDecl&, const SemType&, const ASTNode& at)`**：`makeReflectTypeView` → `callMountPredicate`（F19）→ bool。
   - **`SemType → (name, kind, id)` 映射要写清**（`out.md` §1-10 提醒）：`name` 取 `SemType::toString()`/规范名，`kind` ∈ `record/prim/array/optional/interface/generic`，`id` 走 `TypeIndex::find(name, modulePath)`。
6. **诊断**：一条带原因（参照 Phase 5c 的 `... cannot be mounted here: <原因>` 风格）。
7. **⚠️ 并发边界（`out.md` P1-9 / S3-2）**：Sema 多模块跑在 `std::async`（`main.cpp:577-578`）里，而 `by #f` 会在 async 线程执行编译期函数 —— `Evaluator` 的**可重入 / GC / `Value` 共享**从未在并发下验证过。
   - **兜底选择（Plan B）**：若实施期实测存在数据竞争，改为 **Sema 前单线程预计算**（在 `main.cpp` 的 EvalPass 阶段把「所有 `by #f` 谓词 × 所有已知类型的判定结果」预先算成表，Sema 只查表）—— 牺牲「按需求值」换取零并发风险；在 change.md 里作为 Plan B 写明。

**验证**：W14（`by #f` 真/假/非 bool）；谓词内 `#reflect.target()` ⇒ 命中「只在挂载期可用」。

### S4 — Q3 的 B″（隐式闭包）

1. `FuncSemType` 加 where（F10：0 处聚合初始化，零编译风险）；`clone` 复制（`SemType.cpp:196` 附近 +1 行）。
2. **挂接**（按 `out.md` S4-1 + 复审 **P1-5** 修正——**没有 `calleeDecl` 这个对象**，且 8 处**载体不同、不能统一处理**）：

| 位置（F15/F16） | 载体 | 处置 |
| :-- | :-- | :-- |
| `inferCall` `:161-162`（函数） | `sym->where`（`Symbol`，S1 已加） | ✅ 挂接 |
| `inferCall` `:303-304`（构造） | 构造器 `Symbol` 的 where | ✅ 走 `sym->where`（构造成员函数也可声明 where） |
| `inferCall` `:328-329`（函数类型变量） | **无 `sym`** | ⛔ **跳过**——where 已随 `FuncSemType`（本批 clone 复制）携带，不需再挂 |
| `inferCall` `:469-470`（import 命名空间） | `FuncExport::where`（跨模块） | ✅ 走导出表，不是 `sym` |
| `inferMethodCall` `:717-718`（enum） | enum 方法表 `MethodSig::where` | ⚠️ 接（但 Parser 不产 enum 方法 where ⇒ 实际恒空） |
| `inferMethodCall` `:661-677`（接口） | `InterfaceSemType::MethodSig::where` | ⚠️ 接，但**接口方法 where 范围外**（§9-3）⇒ 恒空 |
| `inferMethodCall` `:794-807`（record） | `findRecordMethod` 的 `MethodSig::where` | ✅ 挂接（`SemTypeUtils.cpp:596-604`） |
| `inferMethodCall` `:826-827`（record 字段闭包） | `FuncSemType` 已携带 | ⛔ **跳过**（同 `:328-329`） |

- 共同规则：返回类型 **`applyGenericMap`** 之后（`applyTypeArgs` 是 `type` 实例化，不参与 `inferCall`/`inferMethodCall` 的返回类型处理——终审 P2-6），若**该处载体**非空且结果可转 `FuncSemType` ⇒ 挂上去（必要时先 clone）。
3. **检查**：`inferCallableCall` 单一签名分支（`CallInfer.cpp:377` 之后）用 `genericMap` 调 `evaluateWhere`；**union 分支降级不检查**。
4. **`joinOrigins` 保留 where 非空者**（`SemTypeUtils.cpp:584-594`，F14）。
5. **跨模块**：`FuncExport.where`（S2 已加）+ `importFuncSymbol` 带入。

**验证**：W15/W16；`make_mapper` 负例（不实现 Comparable 的 record 作实参 ⇒ 报错）。

### S5 — 测试 + 文档

1. §5.7 例集 6 条 + 负例（见 §4）。
2. `READMEs/17-compile-time.md:473`（「只解析、不检查」→ 已实现）、`:496`（阶段表）、`:543`（泛型侧 `by #f`）；`READMEs/03-types.md` 补 `where` 语义。
3. `feature-21-progress.md` 推进；`TODO.txt` 若有条目则移除。
4. 全量回归：`aura_tests`、`example/used/1–6.aura`、`example/test.aura` md5。

---

## §4 测试方案（新增 `test/sema/test_sema_where.cpp`）

| 组 | 用例 | 期望 |
| :-: | :-- | :-- |
| W1 | `fun f(a: <T>) -> T where { T impl Comparable }` | 通过 |
| W2 | `where { T }`（空界） | 通过 |
| W3 | `where { T impl Comparable, U impl Stringer }`（顶层 AND） | 通过 |
| W4 | `where { T : {impl Comparable, by #is_short} }`（多界包） | 通过 |
| W5 | `where { Point impl Comparable }`（具体类型名） | 报错 |
| W6 | `where { U impl Comparable }`（U 未引入） | 报错 |
| W7 | `where { T impl NoSuchIface }` | 报错 |
| W8 | `where { T by #notAFun }`（`#const` 而非 `#fun`） | 报错（S3） |
| W9 | `fun (self User) m() where { Self impl Comparable }` | 通过 |
| W10 | `fun f(...) where { Self impl Comparable }`（`Self` 用于普通 fun） | 报错 |
| W11 | `max(1, 2)`（`int` + `impl Comparable`） | S2b 后通过；S2b 前按裸名匹配 |
| W12 | `type Grid<T> where { T impl Comparable }` + `Grid<NonComp>` | 报错 |
| W13 | `fun collect(it: <It>) where { It impl Iterator<int> }` + `Iterator<string>` 实参 | 报错（Q5 生效） |
| W14 | `#fun is_hashable(t: #reflect.Type) -> bool` + `where { T by #is_hashable }` true/false/非 bool | 通过/报错/报错 |
| W15 | `make_mapper` 闭包调用点（实参类型不实现 Comparable） | 报错（S4） |
| W16 | 方法 `describe`（`Self impl Comparable`）+ **跨模块 record 方法调用** | 本模块走 `MethodSig.where`；**跨模块 record 方法走 `ModuleExports::methods`**（`ModuleManager.h:45`，**不是** `FuncExport`——后者只覆盖函数/构造，`:28-32`）⇒ 需补 where 填写与 `importExports` 带入 |
| W17 | `interface Box<T> where { T impl Comparable }` + `Box<NonComp>` 实例化 | 报错（S2 改动 8）；`#type` 同形态按 §9-6 **只做结构校验、不报**（预期差异） |

---

## §5 边界与降级（写进 READMEs/change.md）

1. `where` 只校验**约束是否满足**，不校验 body 内接口方法可用性（Q7）。
2. **union 签名分支**（`CallInfer.cpp:380-419`）无 `genericMap` ⇒ **不做 where 检查**（Q3-5 降级）。
3. 泛型转发（`T` → 未绑定 `U`）维持 `cannot infer`（Q6）。
4. 泛型 receiver（`fun (self Stack<T>) m()`）的 `Self` 约束不支持（Q2）。
5. **`ModuleExports::types` 不带 where** ⇒ 跨模块泛型 `type` 的实例化约束不支持（R-C）。
   > ⚠️ 已被 Phase 8 取代（implHas 改为精确比较，见 change.md 阶段 6）。
   > （Phase 8 起 `ModuleExports::{typeWhere,typeParams}` 随导入带回，跨模块 `type` 的 where 已检查。）
6. `Bound::implArgs` 用 `shared_ptr` ⇒ `Decl::clone()` 后与克隆体共享 `TypeExpr` 节点（只读，安全）（R-B）。
7. 内置标量按 Q1-C′：`int`/`float`/`bool`/`string` 视为 `Comparable`，`string` 另有 `Stringer`；用户 record 仍需显式 `impl`。
8. **浮点 NaN**（`out.md` §2.1 提醒）：`compare_any` 的算术分支把 NaN 视为相等（返回 0），与 IEEE 全序不一致；Aura 的 `float` 比较不要求 NaN 全序时**可接受**，写明即止。
9. **接口方法的 `Self`**（`out.md` P2-10）：原稿 §5.2 写「方法 / **接口方法**的所属类型」，但 `InterfaceMethodSig`（`Stmt.h:581-592`）无 where 字段、Parser 接口方法解析也无 `parseWhereClause` 入口 ⇒ **本阶段不实现**，在 §9 差异记录里明确写出「范围外」的裁定理由。
10. **`Self` 的检查时机**（`out.md` P2-11）：`Self` 没有「实例化」，**必须声明期检查**（`MethodDecl::receiverType` 已知时）——落点 = S1 的 `checkGenericWhere`（与「目标合法性」同一遍），不是 S2 的实例化检查。原文 §5.6 只规定实例化时，`Self` 属例外，写进 §9。

---

## §6 风险与影响面

| # | 风险 | 缓解 |
| :-: | :-- | :-- |
| R1 | `checkCallArgs` 加参数碰 9 个调用点 | 默认值 `= nullptr`，未传即不检查；**参数加末尾**（R-A） |
| R2 | `Symbol::where` 指向的 `WhereClause` 生命周期 | `WhereClause` 由 `Decl` 持有、`Program` 全程存活；跨模块指针指向依赖模块 AST（Sema 前已全部加载） |
| R3 | Sema 并行 + Evaluator（**并发未验证**，见 S3-7） | Plan A：每模块独立 `Evaluator` + 只读索引；**若实测存在竞争 ⇒ Plan B**（Sema 前单线程预计算谓词表，零并发） |
| R4 | `SemAnalyzer` 加 `unique_ptr<Evaluator>` 的析构坑 | **R-D**：显式 `~SemAnalyzer();` + `.cpp` `= default` |
| R5 | S2b 动 CodeGen（唯一） | 照 `ExprBinary.cpp:124-152` 的既有模式；独立批次可回滚；全量 + `example/` 双回归 |
| R6 | `joinOrigins` 改去重规则影响 2 处调用 | 只影响「同签名不同 where」，加断言测试（W15） |
| R7 | `implHas` 加内置 fallback 可能误判用户类型 | fallback 只在 `recordImplIfaces_` 未命中时生效；用户显式 impl 优先 |

---

## §7 文件清单

| 文件 | 动作 | 批次 |
| :-- | :-- | :-: |
| `src/Sema/Symbol.h` | 加 `const WhereClause* where` | S1 |
| `src/Sema/Checker/DeclChecker.cpp` | **3 处填充**（fun/method/type 前向）+ `MethodSig::where` | S1/S2 |
| `src/Sema/Checker/TypeResolver.cpp` | interface Symbol 填充 | S1 |
| `src/Sema/SemAnalyzer.h/.cpp` | `checkGenericWhere` / `evaluateWhere` / `callTypePredicate` / `resolveSelfTarget`；`#fun`/`#type` 遍历；`ctIndex`/`typeIndex` 注入；`~SemAnalyzer()` | S1/S2/S3 |
| `src/Sema/GenericSubstitution.cpp` | `checkCallArgs` 末尾加 where + 求值 | S2 |
| `src/Sema/Checker/CallInfer.cpp` | 9 处调用点传 where；`inferCallableCall` 检查；返回边界挂接 | S2/S4 |
| `src/Sema/Checker/MetaMountChecker.cpp` | `implHas` 扩展（SemType/implArgs/内置） | S2/S2b |
| `src/Sema/TypeResolution.cpp` | `applyTypeArgs` 加检查 | S2 |
| `src/AST/Stmt.h` | `Bound::implArgs`（shared_ptr） | S2 |
| `src/Parser/DeclParser.cpp` | `parseBound` 保留 implArgs | S2 |
| `src/Sema/SemType.h` | `FuncSemType::where` / `MethodSig::where` | S2/S4 |
| `src/Sema/SemType.cpp` | `FuncSemType::clone` 复制 where | S4 |
| `src/Sema/SemTypeUtils.cpp` | `joinOrigins` 保留 where | S4 |
| `src/Module/ModuleManager.h` | `FuncExport::where` + `ModuleExports::methods` 随 `MethodSig::where` 带上 | S2 |
| `src/CompileTime/Evaluator.h/.cpp` | `makeReflectTypeView` public | S3 |
| `src/main.cpp` | `ctIndex` 生命周期提升 + Sema 传参 | S3 |
| `runtime/builtin/interfaces.h` | `compare_any` / `to_string_any` | S2b |
| `src/CodeGen/CodeGen.h` | **新增** `isUnboundGenericInScope` 私有辅助声明 | S2b |
| `src/CodeGen/ExprBinary.cpp` | 把 `+` 分支的局部 lambda 改为调用该私有辅助（**行为不变**） | S2b |
| `src/CodeGen/ExprMethodCall.cpp` | 泛型 `cmp`/`to_string` 分发（`genGcRootedArgs` 包装） | S2b |
| `test/sema/test_sema_where.cpp` | **新增** W1–W17 | S1–S4 |
| `READMEs/17-compile-time.md`、`READMEs/03-types.md` | 状态 + 语义 | S5 |

---

## §8 实施顺序与回滚

```
S1 结构校验        → 全量绿 + W1–W10
S2 impl 检查       → W11–W13（W11 依赖 S2b 才通）
S2b Q1-C′          → max(int)/max(Point) + 全量 + example
S3 by #f           → W14
S4 Q3-B″           → W15–W16
S5 测试 + 文档     → 全量 + example 回归
```

**回滚**：每批按文件清单逐个 `git checkout --`（不一把梭）；新增文件用 `Remove-Item`。

**先行提示**：S1 不依赖任何待定项，可立即开工；S2b 是唯一动 CodeGen 的批次，建议最后做或单独 Review。

---

## §9 与规范的差异记录（供审查）

| # | 规范说 | 本 plan 的实际 | 原因 |
| :-: | :-- | :-- | :-- |
| 1 | §5.7 `make_mapper()` 不写 `<T,U>` | **已由 bug-126 修复支持**（Parser 自动引入） | 原实现缺管线，已补 |
| 2 | §5.6「隐式引入的：返回的闭包被调用时检查」 | 参数位 ✅；隐式 ✅（S4）；**union 分支降级不检查** | union 分支无 `genericMap` |
| 3 | §5.2「方法 / **接口方法**的所属类型」 | `MethodDecl` 支持（`Self`，**声明期检查**）；**接口方法签名不支持** | **不是**因为「没有 where 字段」（`InterfaceSemType::MethodSig` 本就要加 where 给 record 方法用），而是 **Parser 的接口方法解析没有 `parseWhereClause` 入口、`InterfaceMethodSig`（`Stmt.h:581-592`）没有 where 语法槽** ⇒ 支持需动 Parser + AST，超出 Phase 7。裁定：**范围外**（`out.md` P2-12） |
| 4 | §5.7 `type Mapper<T,U>` 跨模块使用 | **跨模块泛型 `type` 的约束不检查** | `ModuleExports::types` 不带 where（R-C） |
| 5 | §5.6「实例化时检查」 | `Self` 例外：**声明期检查** | `Self` 没有实例化动作；落点 = S1 的 `checkGenericWhere`（`out.md` P2-11） |
| 6 | §5.1 `#type` 能挂 `where` | **只做结构校验，不做实例化检查** | `#type` 是元数据类型，实例化发生在挂载处（`#Container<int>{...}`），与普通泛型类型的实例化路径不同；本阶段不做（复审 P1-7 的「二选一」取后者） |

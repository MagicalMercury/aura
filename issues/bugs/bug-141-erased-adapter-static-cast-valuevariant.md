---
type: bug_report
module: src/CodeGen（函数值物化 / erased 适配器）
sub_module: `<fun>_mat_*` 表的 `__adapt` 对非堆返回类型做 `static_cast<GcObject*>`
status:
  - fixed
severity:
  - high
discover_date: 2026-12-10
discovered_by: .test/perf_suite 编译期报错（返回 `int | None` 的函数被物化）
related_issues:
  - bug-140（同批发现；都涉及「非堆 union 值类型」）
tags:
  - codegen
  - callable
  - union
  - invalid-cpp
---

# [x] bug-141 —— 返回「非堆 union 值类型」的函数被物化时生成 `static_cast<GcObject*>(ValueVariant)` 坏 C++

> **一句话摘要**：定义了 `fun maybe(x: int) -> int | None { … }` 之后（即使**从不调用**），
> 编译器生成的函数值物化表项 `_aura_mat_*_19` 里出现
> `static_cast<aura_rt::GcObject*>(__t->invoke(...))`，而 `invoke` 返回
> `aura_rt::ValueVariant<int32_t, NoneType>`（值类型）⇒ g++ 直接编译失败。

## 1. 复现

```aura
fun maybe(x: int) -> int | None {
    if x % 2 == 0 { return x }
    return none()
}
fun main(io: Io) { }
```

> 注意：**不需要调用 `maybe`**。只要函数存在，物化表就会为它生成适配器。

`aurac` 产物（节选）：

```cpp
aura_rt::CallableErased* _aura_mat_perf_suite_19(const aura_rt::CallArg* recv) {
    … struct __fnval_12 final : CallableObj<ValueVariant<int32_t, NoneType>, int32_t> {
          static ValueVariant<int32_t, NoneType> __invoke(…, int32_t a0) { return maybe(a0); }
      }; …
    struct __erased_13 {
        static aura_rt::CallArg __adapt(…){
            auto* __t = static_cast<CallableObj<ValueVariant<int32_t, NoneType>, int32_t>*>(…);
            return aura_rt::CallArg::of(
                static_cast<aura_rt::GcObject*>(__t->invoke(__t, (int32_t)(__v[0].v.i))));
        }                                     // ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
    };                                        // ValueVariant 无法转 GcObject*
}
```

g++ 报错：

```
error: invalid 'static_cast' from type 'aura_rt::ValueVariant<int, aura_rt::NoneType>'
       to type 'aura_rt::GcObject*'
```

## 2. 初步根因

`<fun>_mat_*` 的 erased 适配器把「返回值」统一按 **GC 指针** 包装进 `CallArg`：

```cpp
return CallArg::of(static_cast<GcObject*>(__t->invoke(...)));
```

该 `static_cast` 对**堆返回类型**（`GcString*` / record 指针 / CallableObj*）成立，
但对**非堆值类型**（`ValueVariant<int,NoneType>`、`int`、`float`、`bool` 等）非法。

对照：返回 `int` 的函数（如 `risky`）生成的是 `CallArg::of((int64_t)(__t->invoke(...)))`
—— 说明适配器**有按类型分流的机制**，但 `ValueVariant`（union 值类型）落进了
「按 GC 指针处理」的分支。

需要定位：`CallArg::of` 的类型分派判据（是否用 `isHeapSemType` / `isGCType`），
以及 union 值类型（非堆折叠）在该判据下被误判为堆。

## 3. 影响

- **编译期硬失败**（不是静默错误），但会阻断整个 TU。
- 触发条件：任何「返回非堆 union 值类型」的**全局函数/方法**存在即触发（无需调用）。
- 规避：删除该函数，或把它改成返回堆类型 / 改用 `int | None` 以外的表达。

## 4. 状态

`fixed`（2026-12-11，提交 `47d25d6`）。

修复方式（方案甲：上层拦门）：在 `src/CodeGen/CodeGen.cpp:658-692` 新增与 enum 门同构的门 ——
返回类型是「全部变体都是值类型」的 union ⇒ **不生成物化 thunk**（`continue`），表项由
`pruneUnmaterialized` 降级（`materialize` 渲染 `nullptr`）。判据复用 `isUnionHeapVariant`
（= `isHeapSemType || isIfaceView`，与 `mapSemType` 选 `Variant*`/`ValueVariant` 同一谓词）。

降级后该函数**不能**作函数值/反射调用（与 enum 方法值的既有语言限制同款），但不再阻断编译。

- 矩阵：`int|None`/`float|None`/`bool|None` ❌→✅；`string|int`/`string`/`int|string|bool`/`Optional<int>` 保持 ✅
- `.test/perf_suite.aura` 加回该函数后能编过；`aura_tests` 2020/2020/0；harness PASS=21；used 6/6

**遗留**：方案乙（`CallArg` 支持纯值变体 union 的内联承载，使其真能作函数值）需动 ABI
（`callable.h` 加 `Kind::ValBytes` + 内联缓冲 ≥16 字节），且 `erasedRetToCallArg` /
`erasedSlotToParam` / `erasedResultUnpack` / `erasedKindName` **四处必须同步改**，建议单独立项。

---

## 5. 形参侧 `CallArg::Kind::Inline` 通道（2026-12-12 **已实施**：方案 B′ + 统一判据）

> 结论先行：Sema 在 `FunDecl` / `MethodDecl` 的形参解析处，把「**非 `NamedType` 且不含未绑定泛型**」
> 的注解结果回写到 `TypeExpr::inferredType` ⇒ CodeGen 的 thunk 签名可静态构造 ⇒ 形参走 Inline 槽。
> **产物字节基线零漂移**（22/22 产品 + 24/24 跨模块，无需更新 `baseline.json`），CodeGen 零改动。

### 5.1 现象（**修复前**）

Scheme B 批 1 给 `CallArg` 补了 16 字节内联槽（`Kind::Inline` + `inlineAs<T>`），**值构造侧**已通
（`schemeb_pick_main` ⇒ `inline=1` / `schemeb_callable_erased` ⇒ `erased=1`）。
但**形参侧**分支当时不可达：thunk 构造拿不到**形参**的 SemType ⇒ `sigOk=false` ⇒
带 union 形参的函数**根本不物化 thunk**（`p141b_union_param` 的 `consume(v: int | None)`
在产物里没有 `_aura_mat_*`）。

### 5.2 根因（已定位）

`CodeGen::generate` 的 thunk 构造（`CodeGen.cpp` 的 `semTypeOfDeclType`）优先读
`TypeExpr::inferredType`，再兜底 `NamedType` 的 int/float/bool，仍不可得 ⇒ nullptr。
而 Sema **只写回返回类型**的 `TypeExpr::inferredType`（`BodyChecker.cpp:167-170` 等），
**形参**走 `DeclChecker.cpp` 的 `resolveType(*p.type) → SymParam`，与 AST 节点无关
⇒ 形参 inferredType 恒 nullptr（`CodeGen.cpp` 的注释早已写明这一点）。

### 5.3 方案演化：三档判据的四项实测（Lead 审阅材料）

改动始终只有两处（`DeclChecker.cpp` 的 `FunDecl` / `MethodDecl` 形参循环）：`resolveType` 之后
`clone()` 进 `typeStore_` 并写回 `const_cast<TypeExpr*>(p.type.get())->inferredType`。
差别只在**守卫条件**：

| 档 | 守卫条件 | 22 项产品基线 | 跨模块 24 产物 | 结论 |
| :--- | :--- | :--- | :--- | :--- |
| **全量** | 无（所有形参） | **7 pass / 15 fail** | 各 2-3 个 DIFF | 影响面过大 |
| **B** | `!NamedType` | **20 pass / 2 fail** | 24/24 一致 | 见 5.3.1，被本笔记自己的判据卡住 |
| **B′** | `!NamedType && !GenericTypeRef` | **22/22 pass（0 漂移）** | 24/24 一致 | 见 5.3.2，但边界不足（5.3.3） |
| **最终** | `!NamedType && !containsUnboundGenericParam` | **22/22 pass（0 漂移）** | 24/24 一致 | ✅ 采纳 |

#### 5.3.1 方案 B 的 2 项漂移 —— 「修改既有行」+ **可观测语义漂移**

两个失败样本（**均为跨模块产物**）：

| 样本 | 产物 | 新增 / 删除 / 修改 |
| :--- | :--- | :--- |
| `p7_s4_w16` | `aura.meta.cpp`（跨模块元数据） | **1 / 0 / 1** |
| `p7_s4_w16` | `f21_p7_s4_w16_lib.aura.cpp`（依赖模块产生码） | **4 / 0 / 0** |

- `aura.meta.cpp`：`+1` thunk 前置声明；`~1` 是 `kSymbolTable` 里 `first` 那条**符号表项末字段**
  `nullptr` → `&..._aura_mat_f21_p7_s4_w16_lib_2`（同一行内一个字段填值）。
- `lib.aura.cpp`：`+4` 是 thunk 本体，且本体**恒返回 nullptr**（占位式）。

**为什么这处修改必须拦**：`first(a: <T>, b: <T>) -> T` 是泛型函数，物化器非空但恒返回 null：

| 版本 | `first` 的 `materialize` | `reflect.invoke` 实际报什么 |
| :--- | :--- | :--- |
| 基线 | `nullptr` | `runtime/builtin/reflect.cpp:233` → `symbol is not materializable` |
| 方案 B | 非空（恒返回 null） | `reflect.cpp:271` → `materialize returned null` |

⇒ 这不是「多物化」，而是**把一个明确的「不支持」状态改造成含混的「支持但失败」状态**。
根因：`<T>` 是 `GenericTypeRef`（`src/AST/Type.h:109-118`）而非 `NamedType`，逃过了 B 的排除。

#### 5.3.2 方案 B′：零漂移

排除 `GenericTypeRef` 后 `narrow` vs `narrow2` 的比对显示：**恰好只有**上述 2 个文件回退成基线形态
（−1 / −4 行），其余 44 个产物一字不差 ⇒ 22/22 + 24/24 全绿，**不需要更新 `baseline.json`**。

#### 5.3.3 ⚠️ B′ 的边界不足：四种「含未绑定泛型」形态的实测（Lead 要求的必查项）

探针：`scripts/_bug14x_probe/b141p_{list,union,fun,opt}.aura`（`[T]` / `T | None` / `fun(T) -> T` /
`Optional<T>`）。B′ 之下：

| 形态 | 被 B′ 放行？ | 产物结果 | g++ `-fsyntax-only` |
| :--- | :--- | :--- | :--- |
| `x: [T]`（ListType） | ✅ | **产出占位 thunk**（`_aura_mat_b141p_list_0`，恒返回 nullptr） | 通过 |
| `x: T \| None`（UnionType） | ✅ | **产出 thunk 且是坏 C++**：`Variant<auto, NoneType>*` | **FAILED** |
| `g: fun(T) -> T`（FunctionType） | ✅ | **产出占位 thunk**（`_aura_mat_b141p_fun_0`） | 通过 |
| `x: Optional<T>` | ❌（`NamedType`） | 无 thunk（与基线一致） | 通过 |

⇒ B′ 只是把同一个问题挪到三个角落；`T | None` 更严重：未绑定泛型在 `mapSemType` 里被渲染成
**字面量 `auto`** ⇒ 从「清晰诊断」退化成「坏 C++」。

#### 5.3.4 最终方案：统一判据

判据从「逐个类型枚举」收敛为 Sema 侧唯一权威谓词
**`SemAnalyzer::containsUnboundGenericParam`**（`src/Sema/Checker/ExprInfer.cpp:813`，递归覆盖
`Generic / Any / List / Optional / Union / Func / Record`）。
`GenericTypeRef` 的专门分支随之删除 —— 实测 `<T>` 解析为裸 `GenericSemType` ⇒ 该谓词已覆盖
（去掉后 `p7_s4_w16` 仍零漂移）。

### 5.4 最终改动（2 处，均在 `DeclChecker.cpp`）

```cpp
// FunDecl 形参循环 / MethodDecl 形参循环，resolveType 之后：
if (p.type && sp.type && !dynamic_cast<const NamedType*>(p.type.get())
    && !containsUnboundGenericParam(sp.type.get())) {
    typeStore_.push_back(sp.type->clone());
    const_cast<TypeExpr*>(p.type.get())->inferredType = typeStore_.back().get();
}
```

- **CodeGen 零改动** —— thunk 构造继续只消费 `TypeExpr::inferredType`（单一信息源）。
- 排除 `NamedType` 的理由：其路径由 `semTypeOfDeclType` 的既有分支负责，回写会与既有行为重复判定。

### 5.5 回归证据（2026-12-12 实施后实测）

| 项 | 结果 |
| :--- | :--- |
| `aura_tests` | **2053 / 2053 passed**（新增 2 条：`UnionParamFnValueUsesInlineCallArgSlot`、`GenericParamShapesStayDematerialized`） |
| 产物 md5 基线 | **22 / 22 PASS，0 漂移（未更新 `baseline.json`）** |
| 跨模块 `m3`/`m5`/`m6b`/`mlegacy_b` | **24 / 24 产物逐一相同** |
| `scripts/f15_used_regression.ps1` | **6 / 6 OK** |
| `example/test.aura` md5 | `5f1760a5a360f4139d176434775abddd`（不变） |
| `p141b_union_param` 判据 | `_aura_mat_p141b_union_param_0` + `CallableObj<int32_t, ValueVariant<int32_t, NoneType>>` + `inlineAs<ValueVariant<...>>` |
| 四种「含未绑定泛型」形态 | 全部与基线一致（无 thunk、无坏 C++） |
| 方法分支（`MethodDecl` 形参循环） | `b141p_method`（`fun (self Box) take(x: int \| None)`）⇒ `_aura_mat_b141p_method_0` + `inlineAs<ValueVariant<int32_t, NoneType>>`，与函数分支同构 |

### 5.6 `TypeExpr::inferredType` 的**全部**读点（影响面枚举，Lead 要求）

| 读点 | 语义 | 形参写回后是否变化 |
| :--- | :--- | :--- |
| `CodeGen.cpp` 的 `semTypeOfDeclType` | thunk 签名构造 | **目的**：形参可得 ⇒ 多物化 |
| `TypeMap.cpp:131` `mapNamedType` | 导入 enum 标注**惰性装填**（注释自述幂等） | 命中形参里的 `a.Color` 标注 ⇒ 提前装填（本该装填；且 `NamedType` 已被守卫排除，实际不变） |
| `DeclFun.cpp:349` | 返回类型 union 装箱判定 | 不变（读的是**返回类型** TypeExpr） |
| `BodyChecker.cpp:165/246`、`ExprInferMisc.cpp:541-544` | 返回类型的**写回点** | 不变 |

⇒ 形参写回不会改变任何「读返回类型」的路径；变化全部集中在「thunk 多物化」。
本次最终方案在 22 项 + 24 产物上**零字节漂移**，即该结论的实测背书。

### 5.7 为什么没选原始方案 B（`!NamedType`）

1. 它对 `p7_s4_w16` 造成 2 项跨模块产物漂移，其中 1 项是**修改既有行**，并带出 5.3.1 的
   reflect 语义漂移（`not materializable` → `materialize returned null`）；
2. 它会为「本来不支持物化」的符号填上物化器 ⇒ 含混状态；
3. 更重要的是 **B 仍然没有回答边界**：`!NamedType` 放行的 `[T]` / `T | None` / `fun(T) -> T`
   全都含未绑定泛型（5.3.3 实测：占位 thunk ×2、坏 C++ ×1）。

⚠️ 仍未变的两条禁令：
- **不要**只改 `semTypeOfDeclType` 的兜底（加 union 分支）—— 那会把 `mapSemType` 的判据抄出第二份，
  违反「同一语义只能有一个出口」；修复只落 **Sema 形参写回**，CodeGen 只消费。
- **不要**退回「逐个 `TypeExpr` 子类枚举」的判据 —— 5.3.3 就是枚举漏项的实证。

### 5.8 新增单测（锁住正例与边界）

| 测试 | 锁什么 |
| :--- | :--- |
| `CodeGen.UnionParamFnValueUsesInlineCallArgSlot` | 正例：`consume(v: int \| None)` 经 `Callable` 媒介 ⇒ thunk 发射 + `inlineAs<ValueVariant<int32_t, NoneType>>` |
| `CodeGen.GenericParamShapesStayDematerialized` | 负例：`[T]` / `T \| None` / `fun(T) -> T` / `Optional<T>` 四种形参 ⇒ **一个 `_aura_mat_` 都不发**（锁住统一判据不被绕过） |

---

**当前状态**：`fixed`（2026-12-11，`47d25d6`）；§5 的形参侧通道**已实施**（2026-12-12，方案 B′ + 统一判据
`containsUnboundGenericParam`，产物基线零漂移、未更新 `baseline.json`）

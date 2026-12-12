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

# [ ] bug-141 —— 返回「非堆 union 值类型」的函数被物化时生成 `static_cast<GcObject*>(ValueVariant)` 坏 C++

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

## 5. Scheme B 残余：**形参侧**的 `CallArg::Kind::Inline` 通道（2026-12-12 评估，未合入）

### 5.1 现象

Scheme B 批 1 给 `CallArg` 补了 16 字节内联槽（`Kind::Inline` + `inlineAs<T>`），**值构造侧**已通
（`schemeb_pick_main` ⇒ `inline=1` / `schemeb_callable_erased` ⇒ `erased=1`）。
但**形参侧**分支不可达：thunk 构造拿不到**形参**的 SemType ⇒ `sigOk=false` ⇒
带 union 形参的函数**根本不物化 thunk**（`p141b_union_param` 的 `consume(v: int | None)`
在产物里没有 `_aura_mat_*`）。

### 5.2 根因（已定位）

`CodeGen::generate` 的 thunk 构造（`CodeGen.cpp` 的 `semTypeOfDeclType`）优先读
`TypeExpr::inferredType`，再兜底 `NamedType` 的 int/float/bool，仍不可得 ⇒ nullptr。
而 Sema **只写回返回类型**的 `TypeExpr::inferredType`（`BodyChecker.cpp:167-170` 等），
**形参**走 `DeclChecker.cpp` 的 `resolveType(*p.type) → SymParam`，与 AST 节点无关
⇒ 形参 inferredType 恒 nullptr（`CodeGen.cpp` 的注释早已写明这一点）。

### 5.3 修复尝试与实测（**已回退，未合入**）

改动只有两处（`DeclChecker.cpp` 的 `FunDecl` / `MethodDecl` 形参循环）：`resolveType` 之后
`clone()` 进 `typeStore_` 并写回 `const_cast<TypeExpr*>(p.type.get())->inferredType`。

| 方案 | 判据 | `aura_tests` | 产物 md5 基线 | 结论 |
| :--- | :--- | :--- | :--- | :--- |
| **全量写回**（所有形参） | ✅ `p141b_union_param` 产物出现 `_aura_mat_p141b_union_param_0`（`CallableObj<int32_t, ValueVariant<int32_t, NoneType>>`，形参走 Inline）；探针运行 `ok` | 2051/2051 ✅ | **7 pass / 15 fail** | 影响面过大 |
| **收窄写回**（只写回**非** `NamedType` 标注，即 Union/Function/List…） | ✅ 同上判据仍达成 | 2051/2051 ✅ | **20 pass / 2 fail** | 已接近但不达 22/22 红线 |

- 差异性质抽样（`p141b_union_param`，41 行 diff）：**全部是新增** —— thunk 前置声明、
  符号表项从 `nullptr` → `&_aura_mat_...`、thunk 本体（`__fnval_0` 转发 `consume(a0)`）；
  **无既有行被修改** ⇒ 是「多物化」而非「改语义」。
- 跨模块探针（全量写回时）：`m3`/`m5`/`m6b`/`mlegacy_b` 各 6 个产物里 2-3 个 DIFF
  （`aura.meta.cpp` + 主/依赖模块 `.cpp`），同样是 thunk 新增。

### 5.4 `TypeExpr::inferredType` 的**全部**读点（Lead 要求的影响面枚举）

| 读点 | 语义 | 形参写回后是否变化 |
| :--- | :--- | :--- |
| `CodeGen.cpp` 的 `semTypeOfDeclType` | thunk 签名构造 | **目的**：形参可得 ⇒ 多物化 |
| `TypeMap.cpp:131` `mapNamedType` | 导入 enum 标注**惰性装填**（注释自述幂等） | 命中形参里的 `a.Color` 标注 ⇒ 提前装填（本该装填） |
| `DeclFun.cpp:349` | 返回类型 union 装箱判定 | 不变（读的是**返回类型** TypeExpr） |
| `BodyChecker.cpp:165/246`、`ExprInferMisc.cpp:541-544` | 返回类型的**写回点** | 不变 |

⇒ 形参写回不会改变任何「读返回类型」的路径；变化全部集中在「thunk 多物化」。

### 5.5 建议（待 Lead 裁定）

1. **接受基线变更**：收窄版只影响 22 项基线中的 **2 项**，且差异是纯新增 thunk ⇒
   审阅两项后更新 `baseline.json`，即可合入（判据达到、单测全绿）。
2. **更窄的判据**（若不想动基线）：只给「函数名在 `MetaSymbolRec` 里且上游明确要求可一等化」
   的形参写回 —— 但这需要把「哪些函数需要 thunk」的信息从 CodeGen 反哺 Sema，跨阶段耦合，不推荐。
3. **维持现状**：形参侧通道继续不可达（Scheme B 批 1 的能力只在值构造侧生效），
   带 union 形参的函数不能作函数值 —— 与 enum 方法值同款的既有语言限制。

⚠️ 无论选哪条，**都不要**只改 `semTypeOfDeclType` 的兜底（加 union 分支）—— 那会把
`mapSemType` 的判据抄出第二份，违反「同一语义只能有一个出口」。

---
**当前状态**：`fixed`（2026-12-11，`47d25d6`）；§5 的形参侧通道 **评估完成、代码已回退**（2026-12-12）

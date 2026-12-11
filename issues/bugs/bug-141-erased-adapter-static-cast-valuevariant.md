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

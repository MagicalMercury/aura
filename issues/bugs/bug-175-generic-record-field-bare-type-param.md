---
type: bug_report
module: src/CodeGen（record 聚合字面量字段初始化）
sub_module: 泛型 record 字段声明类型的裸泛型未按实例化点代入
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-N（Lead 复核确认）
related_issues:
  - bug-169（同族：thunk 里的导入 enum 裸名）
tags:
  - codegen
  - generics
  - optional
  - record
---

# [x] bug-175 —— 泛型 record 字段的 `none()`/`some()` 未代入类型实参

> **一句话摘要**：`type Node<T> = { val: T, next: Optional<Node<T>> }` +
> `let n2: Node<int> = { val = 2, next = none() }` 生成
> `aura_rt::make_none<Node<T>*>()` ⇒ g++ `'T' was not declared in this scope`。
> 变量声明侧（`Node<int32_t>* n2`）是对的，**只有字段值这一侧**露馅。

## 1. 根因分析

1. `RecordSemType::fields` 存的是**声明态**字段类型（含裸泛型名 `T`），而字面量目标的
   record 已实例化（`canonicalName` / `resolvedName` = `Node<int32_t>`）。
2. `src/CodeGen/UnionBoxing.cpp` 的 `genRecordFieldValue`（record 字面量逐字段装箱）
   对 Optional 字段直接
   `mapSemType(*os->elementType)` / `optionalElemCppName(fldTy, c)` ⇒ 得到
   `Node<T>*`，再交给 `genOptionalTargetInit` ⇒ `none()` → `make_none<Node<T>*>()`、
   `some(v)` → `make_optional<Node<T>*>(v)` —— **两条分支都含裸 T**。
3. `genRecordExpr`（`ExprGen.cpp:800`）本身用 `recordCppName(getCanonical())` 拿到的是
   正确实例化名，所以 `gc_alloc<Node<int32_t>>` 是对的 —— 问题只在字段值的**元素类型串**。

## 2. 修复方案

复用既有的调用点实例化通道，**不新写代入逻辑**：

- `src/CodeGen/UnionBoxing.cpp` 新增 `instantiateRecordFieldElem(const SemType* recType,
  const std::string& elemCpp)`：
  - 从 `recType` 取实例化键（`RecordSemType::canonicalName` 或
    `GenericSemType::resolvedName`，如 `Node<int32_t>`）；
  - 无 `<…>`（匿名 record / 未实例化）⇒ 原样返回（零影响）；
  - 否则 `instantiateMethodParamCpp(声明名, elemCpp, 实例化键)`
    （bug-05/bug-18 先例：按 `typeAliasTemplateParams_[declName]` 的泛型形参名做
    **裸词**替换，`replaceBareToken` 防嵌套子串误替换）。
- `genRecordFieldValue` 的两个 Optional 分支（`OptionalSemType` 与
  `GenericSemType{name=="Optional"}`）在把 elem 交给 `genOptionalTargetInit` 前过一遍它。

这样 `none()` 与 `some(v)` 走的是**同一个** elem 来源，一次修好两条；
空列表 `children = []` 之类不含 Optional 的字段不受影响（不经过本分支）。

## 3. 实测复现矩阵

| 探针 | 修复前 | 修复后 |
| :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_n_recursive_opt.aura` | g++ `'T' was not declared in this scope`（+ `template argument 1 is invalid` / `no matching function for call to 'make_none<<expression error> >()'`） | 编过，输出 **`1`** |

产物（修后）：
```cpp
auto _fv_0_next = (aura_rt::make_none<Node<int32_t>*>());
…
auto _fv_1_next = ([&]() -> auto { … return aura_rt::make_optional<Node<int32_t>*>(_ox0); }());
```

## 4. 回归验证清单

- [x] `ct_n_recursive_opt` 输出 `1`
- [x] 产物 md5 **22/22**（零漂移）
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 不变

## 5. 遗留 / 边界

1. 只覆盖了 **Optional 字段**（`none()` / `some()` / 裸值装箱）。同一机制对其他含裸泛型的
   字段声明类型（如 `nexts: [Node<T>]` 的列表字面量、`UnionSemType` 字段）**仍可能漏**：
   本次未扩大，因为对应分支的 elem 来源不同（`genListExpr` / `genUnionBoxing`），
   需要各自验证；列表/联合的同类探针暂无。
2. 别名 import 的泛型 record（`lib.Node<int>`）字段走同一函数，但探针未覆盖。
3. `instantiateMethodParamCpp` 依赖 `typeAliasTemplateParams_` 已被 A 遍登记；
   跨模块实例化若该表未装填，会原样返回（保守：仍可能出裸名，属于独立缺口）。

---
**当前状态**：2026-12-13 已修复并验证

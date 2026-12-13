---
type: bug_report
module: src/CodeGen（内置方法实参发射）
sub_module: `[Any]` 的 `append(x)` 元素位未按 A4 使用点装箱
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-G(c)（Lead 纠正修复方向）
related_issues:
  - bug-162（内置方法重载感知校验，同族）
tags:
  - codegen
  - any
  - reflect
  - builtin-method
---

# [x] bug-174 —— `d.append(5)`（`d: [Any]`）元素位未装箱

> **一句话摘要**：`let d: [Any] = []` 的元素是**动态 Any**（C++ `Array<aura_rt::reflect::Any>`），
> 而 `append` 的元素位是 A4 的「**使用点**」⇒ 实参必须装箱；既有使用点装箱通道
> （`genAnyParamBoxing`）只挂在用户方法与跨模块函数上，内置方法没接入 ⇒
> g++ `cannot convert 'const int' to 'aura_rt::reflect::Any'`。

## 1. 修复方向纠正（**必须记住**）

外审把这条和「`let a: [Any] = [21]` 没装箱」混在一起报。**后者是 A1 设计**（能推断 ⇒
编译期替换成 `Array<int32_t>`，零成本），**不是缺陷，禁止改**。
本条只修 `append` 的**元素位实参**。

## 2. 根因分析

1. `let d: [Any] = []` 无法从元素推断 ⇒ 按 A2 保持元素 `AnySemType{inner=空}`
   ⇒ `mapSemType` 给出 `aura_rt::Array<aura_rt::reflect::Any>*`。
2. 调用点实参发射（`ExprMethodCall.cpp`）里已有的使用点装箱只有三处：
   跨模块函数形参（`crossModuleParamSemTypes_`）、`.aurai` 桥接函数（`BuiltinRegistry`
   的 `typeName == "Any"`）、用户方法形参（`methodParamCppTypes_`）。
   `append` 属于**内置方法**（`BuiltinRegistry` 的 `[T]` 类型键 + `ParamsInfo.typeName=="T"`），
   三处都不命中 ⇒ 实参 `5` 直传。

## 3. 修复方案

`src/CodeGen/ExprMethodCall.cpp`（实参循环末尾、`mArgExprs.push_back` 之前）新增：

```cpp
if (builtinMethodEntry && !isNs && !isNsCtor
    && i < builtinMethodEntry->params.size()
    && builtinMethodEntry->params[i].typeName == "T") {
    if (auto* ls = dynamic_cast<const ListSemType*>(e.object->inferredType)) {
        if (auto* ea = dynamic_cast<const AnySemType*>(ls->elementType.get());
            ea && !ea->inner) {                       // 动态 Any ⇒ 需要装箱
            std::string anyBoxed = genAnyParamBoxing("aura_rt::reflect::Any", *e.args[i], marg, c);
            if (!anyBoxed.empty()) { marg = anyBoxed; anyValueArgs.insert(i); }
        }
    }
}
```

要点：

- **装箱发射复用 `genAnyParamBoxing` / `genAnyBoxing`**（P0-8 唯一登记通道），不另写一份；
- 判据用**接收者静态类型的元素类型**（`append` 的形参就是元素类型，`ParamInfo.typeName=="T"`），
  而不是按方法名打特例；
- `typeName == "T"` 这个附加条件排除了 `map(f)` / `sort(cmp)` 等**非元素位**
  （它们由既有回调 / 闭包通道处理，若误装箱会产出坏 C++）；
- `ea->inner` 非空 ⇒ A1 已把元素替换成具体类型 / Variant ⇒ **不装**（否则会把
  `Array<int32_t>` 的元素硬装成 `Any`，破坏 A1 零成本语义）；
- 登记 `anyValueArgs` ⇒ `mArgType` 该位返回 `nullptr`，避免
  `GcRootHandle<Any>`（`ptr_ref_` 指向 `Any::type_` 的坏根，与 :720 注释同一坑）。

## 4. 实测复现矩阵

| 探针 | 修复前 | 修复后 |
| :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_g2_any_append.aura` | g++ `cannot convert 'const int' to 'aura_rt::reflect::Any'` | 编过，输出 **`1`** |

产物（修后）：
```cpp
aura_rt::Array<aura_rt::reflect::Any>* d_raw = …::make(0);
…
return _a0_0->append(aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf("int"), 5));
```

## 5. 回归验证清单

- [x] `ct_g2_any_append` 输出 `1`
- [x] 产物 md5 **22/22**（零漂移）
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 不变

## 6. 遗留

- **形参位的 `[Any]` 装箱**（`fun first(xs: [Any])` + `first(a)`，`a: [Any]` 的 A1 特化形态
  `Array<int32_t>`）仍是缺口：`scripts/_ct2_probe/ct_g_any_list.aura` 复现
  `cannot convert 'aura_rt::Array<int32_t>*' to 'aura_rt::Array<aura_rt::reflect::Any>*'`。
  这是 A4 的**另一个使用点**（列表实参 → `[Any]` 形参），与本条的 `append` 元素位不同通道
  （走 `genCallExpr` 的形参装箱）。本批简报明确只要求 `append` 元素位，故未扩大范围。
  该探针修前修后均为同一报错（非本批引入）。
- `insert(i, x)` 等带多参的列表方法：`typeName == "T"` 的元素位会自动覆盖，
  但索引位（`int`）不受影响；无专门探针实测。

---
**当前状态**：2026-12-13 已修复并验证

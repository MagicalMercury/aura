---
type: bug_report
module: src/CodeGen（函数调用实参装箱）
sub_module: `[Any]` 形参收非 Any 元素列表值缺容器级逐元素装箱（G(b)）
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审 G(a)/G(b) 复核 + 业主裁定（2026-12-13）
related_issues:
  - bug-174（`[Any].append` 元素位，同族 A4 使用点装箱）
  - bug-172（Any 值进 CallArg —— 本条探针的剩余阻塞，另案）
tags:
  - codegen
  - any
  - reflect
  - boxing
---

# [x] bug-181 —— `[Any]` 形参收 `[int]` 实参未做容器级逐元素装箱

> **一句话摘要**：`fun first(xs: [Any]) -> Any` + `let a: [Any] = [21]`（A1 ⇒ C++ `Array<int32_t>*`）
> 后 `first(a)` ⇒ g++ `cannot convert 'aura_rt::Array<int32_t>*'
> to 'aura_rt::Array<aura_rt::reflect::Any>*'`。

## 1. 定性（业主已定，不再论证）

**这是 A4「所有能推断的类型都在使用点装箱」在容器级缺失，不是 A1 违背。**

- 形参位的 `[Any]` 的 inner **恒空**（动态 Any，C++ 侧就是 `Array<Any>*`），从不走 A1；
- 单值 `Any` 形参早就是调用点装箱（`show(Any::of_int(typeInfoOf("int"), 5))` 实测）；
  容器级只是补同构能力；
- `let a: [Any] = [21]` 的**声明点**特化成 `Array<int32_t>` 是 A1 **设计**，本批未改；
- `first([21])` 字面量直传路径已有既有的元素装箱（`genAnyElemListExpr`），本批未改。

## 2. 修复

1. `src/CodeGen/ExprGen.cpp` 新增 `genAnyListConvertExpr(const SemType* srcElem,
   const std::string& srcExpr, FunctionGenContext& c)`：生成运行时循环 IIFE ——
   ```cpp
   [&]() -> aura_rt::Array<aura_rt::reflect::Any>* {
       auto* _asrc_N = (<实参>);
       aura_rt::GcRootHandle<decltype(_asrc_N)> _asrN(_asrc_N);
       auto* _adst_N = aura_rt::Array<aura_rt::reflect::Any>::make(_asrc_N->length);
       aura_rt::GcRootHandle<decltype(_adst_N)> _adrN(_adst_N);
       for (size_t _aiN = 0; _aiN < _asrc_N->length; ++_aiN)
           _adst_N->append(<genAnyBoxing(元素类型, (*_asrc_N)[_aiN])>);
       return _adst_N;
   }()
   ```
   - **复用 `genAnyBoxing`**（唯一装箱通道，含 P0-8 装箱点登记），不另造装箱发射；
   - **GC 根保护**：源数组与目标数组各一个 `GcRootHandle`（每轮 `append` 可能 alloc/compact）；
     装箱出的 Any 值落地后 append，由 `Array<Any>::desc()` 的 kind-aware 扫描追踪
     （与 `genAnyElemListExpr` 同款契约）。
2. `src/CodeGen/ExprCall.cpp` 的 `[Any]` 形参分支加 `else if`：实参不是列表**字面量**时，
   取实参推断类型 `ListSemType` 的元素、剥掉 `AnySemType` 壳；剥完仍非空
   （= 元素是具体类型，需要装箱）⇒ 走 `genAnyListConvertExpr`。
   剥完为空（元素本身就是动态 Any）⇒ **跳过**（两侧 C++ 同型，零开销）。
3. `src/CodeGen/CodeGen.h` 声明 + 注释（与 `genAnyElemListExpr` 的分工：字面量 vs 任意值）。

## 3. 验证

**容器级装箱本体（隔离探针，函数返回 int ⇒ 不触发 bug-172 的 thunk）**：
```
--- ct181b_gb_any_param_int (rc=0):
21
```
（`scripts/_ct2_probe/ct181b_gb_any_param_int.aura`：`firstInt(xs: [Any]) -> int` +
`let a: [Any] = [21]` + `firstInt(a)` ⇒ `21`）

产物（`first(a)` 处，已生成正确 IIFE）：
```cpp
auto* _asrc_1 = (a.get());
aura_rt::GcRootHandle<decltype(_asrc_1)> _asr1(_asrc_1);
auto* _adst_1 = aura_rt::Array<aura_rt::reflect::Any>::make(_asrc_1->length);
aura_rt::GcRootHandle<decltype(_adst_1)> _adr1(_adst_1);
for (size_t _ai1 = 0; _ai1 < _asrc_1->length; ++_ai1)
    _adst_1->append(aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf("int"), (*_asrc_1)[_ai1]));
return _adst_1;
```

**简报原探针（`first(xs: [Any]) -> Any`）仍被 bug-172 阻塞**（见 §5）：
`cannot convert` 已消失，剩下的唯一报错是
`invalid static_cast from type 'aura_rt::reflect::Any' to type 'aura_rt::GcObject*'`
—— 出现在 `first` 的物化 thunk `__adapt` 里（Any **值**被当堆指针），非本条范围。

## 4. 回归

- `aura_tests`：**2086 / 2086 / 0**
- md5 基线：**22/22**（零漂移）
- `used/1..6`：**6/6**
- `example/test.aura` md5 不变

## 5. 遗留（**需 Lead 裁定**）

1. **bug-172 是简报原探针的剩余阻塞**：任何 `-> Any` 顶层函数的物化 thunk 都会生成
   `CallArg::of(static_cast<aura_rt::GcObject*>(__t->invoke(...)))` —— 当返回值是 `Any`
   **值**时非法。修法应在 `ExprClosureArgs.cpp` 的 `erasedRetToCallArg` 对
   `retCpp == "aura_rt::reflect::Any"` 生成按 kind 分派（I64→`of(v.i)`、F64→`of(v.f)`、
   Ptr→`of(v.p)`、其余→`nullptr`）。这是 bug-172 的一部分，本批未动。
2. **元素类型的可靠来源**：本实现只剥 `AnySemType` 壳取元素类型；若实参元素类型含
   未绑定泛型（泛型函数体内），`genAnyBoxing` 可能产出坏模板实参 —— 现状依赖
   `genAnyBoxing` 自身对泛型的处理，无专门探针。
3. **跨模块 `[Any]` 形参**（`crossModuleParamSemTypes_` 通路）未接入本函数 ——
   探针是同模块；跨模块场景的形参 C++ 类型可由同一表取得，但需另测。
4. 嵌套容器（`[[Any]]` 形参收 `[[int]]`）不在本条范围。

---
**当前状态**：2026-12-13 已修复（容器级装箱能力）；简报原探针待 bug-172 解阻塞

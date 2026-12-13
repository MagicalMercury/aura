---
type: bug_report
module: src/CodeGen（函数值化点）
sub_module: 返回位 `Any` 被 A1 特化后，函数失去 `fun() -> Any` 身份
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: Lead 2026-12-13 实测 + 业主点出 feature-06 已完成
related_issues:
  - bug-173（本缺陷是它的回归：返回位 A1 特化带来的副作用）
  - bug-187（同族：缺陷 X —— 命名函数作 `fun(...)` 实参生成裸指针，**批 8**）
tags:
  - codegen
  - any
  - callable
  - specialization
---

# [x] bug-186 —— `Any` 返回位特化后，函数不能当 `fun() -> Any` 用（bug-173 回归）

> **一句话摘要**：`fun f() -> Any { return 5 }` 经 bug-173 特化生成 `int32_t f()`
> （直接调用零成本，这是**收益**），但 `let g: fun() -> Any = f` 的值化点沿用
> `AnySemType{inner=int}` 映射 ⇒ 生成 `CallableObj<int32_t>`，与目标类型
> `CallableObj<aura_rt::reflect::Any>` 不匹配。修复：**值化点按 Aura 声明类型构造
> thunk 并装箱**，特化本身不动。

## 1. 现象

```aura
fun f() -> Any { return 5 }
let g: fun() -> Any = f
```
⇒ `g++: cannot convert 'aura_rt::CallableObj<int32_t>*' to 'aura_rt::CallableObj<aura_rt::reflect::Any>*'`

## 2. 根因

bug-173 让「返回 `Any` 的函数**直接调用**」零成本：在**返回位**把
`AnySemType{inner: int}` 映射成 `int32_t` ⇒ 生成 `int32_t f()`。

代价：`f` 作为**值**被取用时，`FuncSemType::returnType` 仍是 `AnySemType{inner=int}`
（A1 回填），`genCallableObjValueWrap` 的
```cpp
std::string retCpp = sig.returnType ? mapSemType(*sig.returnType) : "void";   // ⇒ int32_t
```
于是生成 `CallableObj<int32_t>`，而目标类型由**用户声明**决定（`fun() -> Any` ⇒
`CallableObj<Any>`）⇒ 不匹配。

**核心洞察**：**Sema 眼里 `f` 的类型始终是 `fun() -> Any`**（声明如此）。特化只是
CodeGen 的内部优化，**不能改变对外可见的函数类型**。

## 3. 修复（不改语言语义、不改特化）

### 3-1 给值化包装加「按声明类型构造」开关

`CodeGen.h` 的 `ErasedWrapSpec` 加：

```cpp
bool declaredAnyRet = false;         // 按声明类型（动态 Any）构造 CallableObj
const SemType* boxRetInner = nullptr; // 非空 ⇒ thunk 返回时按它装箱
```

`genCallableObjValueWrap(spec, c)` 里：

```cpp
const SemType* anyRetInner = spec.boxRetInner;
if (spec.declaredAnyRet)
    retCpp = "aura_rt::reflect::Any";   // 对外可见类型 = Aura 声明类型
...
// thunk 返回：调用特化后的 f() 后再装箱（复用 genAnyBoxing，唯一装箱通道）
oss << "return "
    << (anyRetInner && c ? genAnyBoxing(*anyRetInner, callExpr, *c) : callExpr) << ";\n";
```

### 3-2 只在**用户值化点**置位

`genFnRefCallableObjValue(init, c, bool declaredAnyRet = false)`：置位时从
`f->returnType` 的 `AnySemType::inner` 取装箱源类型，填进 `spec`。

`StmtLet.cpp` 的 **let / const 两处**（`genLetStmt` / `genConstStmt`）：

```cpp
const bool declaredAnyRet =
    type.rfind("aura_rt::CallableObj<aura_rt::reflect::Any", 0) == 0;
std::string wrapped = genFnRefCallableObjValue(*decl.initializer, c, declaredAnyRet);
```

判据用**目标 C++ 类型串前缀**：`type` 已由标注/推断算出，比回头解析 `decl.type` 更直接，
且对「无标注但推断为 `fun() -> Any`」同样成立。

## 4. ⚠️ 必踩的坑：不能无条件按 `AnySemType{inner 非空}` 判定

第一版实现是**无条件**判断（只要 `sig.returnType` 是 `AnySemType` 且 `inner` 非空就改），
结果**把已经绿的 `ct_h_any_return` 弄红了**：

```
error: no matching function for call to
'aura_rt::GcRootHandle<aura_rt::CallableObj<int32_t>*>::GcRootHandle(
    aura_rt::CallableObj<aura_rt::reflect::Any>*&)'
```

**原因**：`genCallableObjValueWrap` 被两条链共用 ——

| 调用链 | 需要 |
| --- | --- |
| 用户值化（`let g: fun() -> Any = f`，`StmtLet`） | `CallableObj<Any>` + 装箱 |
| **符号表 materialize**（`CodeGen.cpp:1131` 生成 `_aura_mat_*` 辅助函数） | **特化后的真实类型** `CallableObj<int32_t>`（`__adapt` 里按 int 转发） |

无条件改 ⇒ materialize 那边 `CallableObj<Any>` 塞进 `GcRootHandle<CallableObj<int32_t>*>`
⇒ 编译失败。

**所以必须用显式开关**（`spec.declaredAnyRet`），**只由用户值化点置位**；
`_aura_mat_*` 与其它调用点不传 ⇒ `false` ⇒ 产物逐字不变。

## 5. 验收 + bug-173 收益保留证据

| 探针 | 期望 | 实测 |
| --- | --- | --- |
| `u_l6_let_fn`（`let g: fun() -> Any = f2`） | `5` | `5` ✅ |
| `ct_h_any_return`（`let r = f()` 直接调用） | `5` 且 `f` 仍 `int32_t f()` | `5` ✅ |
| `ct172_any_param_callable` | `5` / `hi` | `5` / `hi` ✅ |

**收益保留证据**（`scripts/_tmp/b5/u_l6_let_fn.cpp` 产物原文）：

```
L7    int32_t f2();                                    ← bug-173 特化保留（直接调用零成本）
L73   int32_t f2() {
L84   static aura_rt::reflect::Any __invoke(
              aura_rt::CallableObj<aura_rt::reflect::Any>* __self) {
L86   return aura_rt::reflect::Any::of_int(
              aura_rt::reflect::typeInfoOf("int"), f2());   ← 值化点装箱
L110  static int32_t __invoke(aura_rt::CallableObj<int32_t>* __self) {
                                                        ← `_aura_mat_*` 未被误伤
```

**全量回归**：md5 `pass=22 fail=0` / 单测 `2086/2086` / used `ok=6 bad=0`。

## 6. 没做 / 遗留

1. **缺陷 X（命名函数作 `fun(...)` 实参生成裸指针）** —— 与本次同一族但在**实参位**，
   属于 **bug-187 / 批 8**。本批只修「返回 `Any` 被特化」这一种。
   探针 `scripts/_ct2_probe/u_b8_take_fn_value.aura`
   （`fun take(g: fun() -> Any)` + `take(f)`）现在报
   `cannot convert 'int (*)()' to 'aura_rt::CallableObj<aura_rt::reflect::Any>*'`，
   **正是缺陷 X 的典型症状**（裸函数指针），不是本批引入的回归。
   ⚠️ 批 7 简报的 T2 验收表里写了 `take(f)` 期望 `5`，与简报正文「X 是批 8 的活」自相矛盾；
   按正文边界处理，该条留给批 8。
2. **其它函数类型的值化形态**（`fun(int) -> Any` 等带参形态）未单独探针覆盖 ——
   判据（返回位是 `AnySemType{inner 非空}`）本身与参数个数无关，但未实测多参形态。
3. `genErasedInitValue` 的 erased 目标路径未接同款开关（`let c: Callable = f`）；
   若该形态也撞「返回 Any 被特化」，需同样处理。

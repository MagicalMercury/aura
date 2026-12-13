---
type: bug_report
module: src/CodeGen（调用表达式实参装箱）
sub_module: 命名函数作实参传给「具体函数类型」形参 ⇒ 生成裸函数指针
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 批 7 简报拆分（原 bug-186 的 `take(f)` 验收项与本条重叠，业主裁定移入批 8 T1）
related_issues:
  - bug-186（同一函数、同一族判据，但**判据不同**：186 看「返回位是动态 Any 且被特化」，本条看「形参是具体函数类型」）
  - bug-176（`genFnRefCallableObjValue` 的引入者，本修复直接复用，未另造机制）
tags:
  - codegen
  - callable
  - argument-boxing
---

# [x] bug-187 —— 命名函数作实参传给具体函数类型形参 ⇒ 生成裸函数指针

> **一句话摘要**：`take2(inc)` 里实参位没有做「函数引用 → `CallableObj`」值化，
> 直接把裸 C++ 函数指针 `int (*)()` 塞进形参 ⇒ g++ `cannot convert 'int (*)()' to
> 'aura_rt::CallableObj<int32_t>*'`。`let` 赋值位 / 返回位都是好的 —— 只有**实参位**这一格坏。

## 1. 现状与范围（实测界定）

```aura
fun inc() -> int { return 41 }
fun take2(g: fun() -> int) -> int { return g() + 1 }
take2(inc)
// g++: cannot convert 'int (*)()' to 'aura_rt::CallableObj<int32_t>*'
```

范围**很窄**——只有「实参位 + 具体函数类型形参」这一格坏：

| 形态 | 探针 | 修前 |
| :-- | :-- | :-- |
| `take2(inc)`（**实参位**） | `u_l6_fn_int` | ❌ g++ 失败 |
| `let g: fun() -> int = inc`（let 赋值位） | `u_x_let_fun` | ✅ `41` |
| `return inc`（返回位，返回类型是 `fun() -> int`） | `u_x_ret_fun` | ✅ `41` |
| `let c: Callable = inc`（裸 `Callable`） | `ct_r_main` | ✅ `6` |

## 2. 根因

`genCallExpr`（`src/CodeGen/ExprCall.cpp`）的实参循环里，装箱判定只覆盖了
「`boxable` 目标（`aura_rt::reflect::Any` / `CallableErased*`）」这类**擦除位**。
形参是**具体函数类型**（C++ 侧 `aura_rt::CallableObj<R(Args...)>*`）时，
`boxable` 为假 ⇒ 实参原样 `genExpr` ⇒ 得到裸函数指针。

而 `let` 赋值位 / 返回位走的是 `genFnRefCallableObjValue`（bug-176 引入，负责把
「命名函数引用」值化成 `CallableObj` 堆对象）—— 所以那两处是好的。

## 3. 修复

**落点**：`src/CodeGen/ExprCall.cpp` 实参循环内、`CallableErased*` 分支之前。

```cpp
if (boxable && pCpp.rfind("aura_rt::CallableObj<", 0) == 0) {
    if (std::string wrapped = genFnRefCallableObjValue(*e.args[i], c); !wrapped.empty())
        arg = wrapped;
    boxable = false;
}
```

- `pCpp` 来自 `fnParamCppTypes_.find(calleeName)` 查到的形参 C++ 类型；
- 谓词只认 `aura_rt::CallableObj<` 前缀（**具体**函数类型），不认 `CallableErased*`（那条走既有擦除分支）；
- `genFnRefCallableObjValue` 返回空串时（不是命名函数引用）保持原样 —— 不做兜底改写；
- 命中后 `boxable = false`，避免再被后续擦除位分支二次包装。

**⚠️ 与 bug-186 的判据必须分离**（同一函数内，两条不能混成一个条件）：

| | 判据 | `declaredAnyRet` |
| :-- | :-- | :-- |
| bug-186（批 7） | **返回位**声明 `Any` 且被特化 ⇒ 值化时用动态 `Any` 返回类型 | `true` |
| bug-187（本条） | **形参**是具体函数类型 ⇒ 实参位值化 | `false`（不传） |

**共用入口自查**（批 7 教训）：`genFnRefCallableObjValue` 是**独立函数**，只被各
「值化调用点」使用，不参与符号表 materialize（那条走 `CodeGen.cpp` 的
`genCallableObjValueWrap`，签名不同）⇒ 实参位接入不会波及 `ct_h_any_return` 那类
零成本约定。

## 4. 验收（实测）

| 探针 | 期望 | 实际 |
| :-- | :-- | :-- |
| `u_l6_fn_int`（`take2(inc)`） | `42` | ✅ `42` |
| `u_x_let_fun`（let 赋值位，回归） | `41` | ✅ `41` |
| `u_x_ret_fun`（返回位，回归） | `41` | ✅ `41` |
| `ct172_any_param_callable`（回归） | `5` / `hi` | ✅ `5` / `hi` |

产物侧全量零漂移：`md5` 基线 22/22 PASS；`aura_tests` 2086/2086。

## 5. 遗留

无语。本条只补「实参位值化」这一格，其它值化位（let / return / 容器元素）本就是好的。

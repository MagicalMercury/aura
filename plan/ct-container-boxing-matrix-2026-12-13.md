# `Any` 容器装箱缺口矩阵 —— 2026-12-13

> **本文的来历**：业主指令「除了 Array\<Any\> 还有其它的都要查一下，作为附加任务」。
> bug-181 修的是「`[Any]` 形参收 `[int]` 变量」，本文把**所有容器形态 × 所有位置**扫了一遍，
> 发现**同一个根因还漏了 5 条路径**。
>
> 状态：批 5（bug-172 + 同作用域重声明）进行中；本文对应的修复拟作 **bug-183**，排在批 6。

---

## 1. 缺口总矩阵（全部实测，探针在 `scripts/_ct2_probe/ct_x*.aura`）

| # | 形态 | 探针 | 实测结果 | 判定 |
| :-- | :-- | :-- | :-- | :-- |
| 1 | `[Any]` 形参 · 字面量 | （原 P1 `u_g2_lit`） | 逐元素 `Any::of_int` | ✅ 已工作 |
| 2 | `[Any]` 形参 · 变量 | `ct181_gb_any_param_int` | `21` | ✅ bug-181 已修 |
| 3 | **`[Any]` 返回位** · 字面量 | `ct_x3_ret_list_any` | `cannot convert 'int' to 'Any'` | ❌ |
| 4 | **`[Any]` record 字段** · 字面量 | `ct_x4_record_field` | `cannot convert 'int' to 'Any'` | ❌ |
| 5 | **`Optional<Any>`** 声明 | `ct_x1_opt_any` | `could not convert '_ox0' from 'int' to 'Any'` | ❌ |
| 6 | **`[[Any]]`** 嵌套 · 字面量 | `ct_x2_nested_list` | `cannot convert 'int' to 'Any'`（内层） | ❌ |
| 7 | **`[Optional<Any>]`** | `ct_x8_list_opt_any` | `could not convert '_ox0' from 'int' to 'Any'` | ❌ |
| 8 | **`Optional<[Any]>`** | `ct_x9_opt_list_any` | `cannot convert 'int' to 'Any'` | ❌ |
| 9 | `let b: [Any] = a`（`a` 是 `[Any]`） | `ct_x7_assign` | `1`（`b` 也被 A1 特化成 `Array<int32_t>*`） | ✅ 符合 A1 |
| 10 | `Box<Any>` 泛型字段 `{ v = 5 }` | `ct_x5_generic_field` | `5` | ✅ 字段位单值装箱已工作 |
| 11 | 元组 `(Any, int)` | `ct_x6_tuple` | aurac 语法错（`(5, 1)` 不是元组字面量） | ⏸ 待查正确语法 |

**5 条坏，全部是同一族的「期望类型驱动的字面量装箱缺失」。**

---

## 2. 根因：装箱能力是「调用方主动选」的，不是通用路径自动做的

`src/CodeGen/ExprGen.cpp` 有**两套**列表字面量构造：

| 函数 | 行 | 行为 |
| :-- | :-- | :-- |
| `genListExpr` | :491 | 通用路径。`Array<elemCpp>::make(n)` + `append(元素)`，**元素原样、不装箱** |
| `genAnyElemListExpr` | :1142 | Any 元素专用。逐元素 `genAnyBoxing`，**装箱** |
| `genAnyListConvertExpr` | :1211 | bug-181 新增。容器级转换（变量 → `Array<Any>`） |

`genAnyElemListExpr` 全仓**只有 4 个调用点，全在实参位**：

```
src/CodeGen/ExprCall.cpp:693          函数实参 · 字面量
src/CodeGen/ExprMethodCall.cpp:866    方法实参 · 字面量
src/CodeGen/ExprMethodCall.cpp:901    方法实参 · 字面量
src/CodeGen/ExprMethodCall.cpp:929    方法实参 · 字面量
```

**返回位、record 字段位、Optional 元素位、嵌套内层，一个都没调它** ⇒ 全部落回 `genListExpr` 的不装箱路径。

`ExprGen.cpp:1139` 的注释自己写着：

> ⚠️ **只用于字面量实参位**；`let a: [Any] = [1,2]` 仍走 A1（声明点替换成 Array\<int\>，零成本）

对 `let` 声明点，A1 特化会兜住（#9 就是这样「通过」的）。**但返回位和字段位的类型是写死的 `[Any]`，
压根没有 A1 可依赖** ⇒ 必然需要装箱，却没人做。

### 证据：`ct_x3_ret_list_any.cpp:73-83`

```cpp
aura_rt::Array<aura_rt::reflect::Any>* make() {
  return [&]() -> aura_rt::Array<aura_rt::reflect::Any>* {
    auto* _raw = aura_rt::Array<aura_rt::reflect::Any>::make(1);   // 容器类型对了
    auto _e0_0 = (21);                                              // ← 元素没装箱
    _raw->append(_e0_0);                                            // ← g++ 炸这里
```

### 证据：`ct_x1_opt_any.cpp:83-88`

```cpp
auto _ox0 = (5);                                          // ← 没装箱
return aura_rt::make_optional<aura_rt::reflect::Any>(_ox0);   // 模板参数对，值不对
```

---

## 3. 修复方向（bug-183）

核心思路：**把「期望元素类型」传进 `genListExpr`**，检测目标是动态 `Any`（`ListSemType` 元素 inner 空）
就走装箱分支，**复用 `genAnyBoxing`**——与 bug-181 / bug-174 同一套单元，不另造发射逻辑。

| 位置 | 落点 | 说明 |
| :-- | :-- | :-- |
| 返回位 | `genReturnStmt` / `erasedRetToCallArg` 前的类型提示 | `fun f() -> [Any]` 的返回类型已知 |
| record 字段位 | `genRecordExpr` 的字段循环（`ExprGen.cpp:800+`） | 字段声明类型已知 |
| Optional 声明/元素 | `genOptionalTargetInit`（`UnionBoxing.cpp`） | 与 bug-175 同一入口 |
| 嵌套内层 | 递归 | 外层 `Array<Array<Any>*>` 对，内层 `Array<Any>` 的元素还要装箱 |

**GC 契约**（照抄 `genAnyElemListExpr` 的注释，别踩）：
- 列表本体与每个元素落地后都要根化（`_rf_N.add(...)`），因为 `append` 内部 `ArrayChunk::make` 会 alloc、可触发 compact；
- `Any` 的 `v.p` 是 GC 指针 ⇒ 元素根化要指到 `vi.v.p`（`genAnyElemListExpr:1186` 的写法）；
- `Array<Any>::desc()` 是 kind-aware 扫描（见 `done/reflect-any-design.md` §4.1 与 P0-2 布局约定）。

**不许碰**：
- `let a: [Any] = [21]` 的 A1 声明点特化（那是零成本契约，#9 的「通过」是对的）；
- 已工作的 4 个实参位调用点。

---

## 4. 验收探针

```powershell
$env:PATH = 'C:\msys64\ucrt64\bin;' + $env:PATH
cd D:\you\Aura
# 逐个：aurac --cpp <dir>/<n>.cpp -S ⇒ g++ -std=gnu++20 -O1 -w -I runtime ⇒ run
```

| 探针 | 期望输出 |
| :-- | :-- |
| `ct_x3_ret_list_any` | `1` |
| `ct_x4_record_field` | `1` |
| `ct_x1_opt_any` | `1` |
| `ct_x2_nested_list` | `1` |
| `ct_x8_list_opt_any` | `1` |
| `ct_x9_opt_list_any` | `1` |

同时必须保持：`ct_x5_generic_field` ⇒ `5`、`ct_x7_assign` ⇒ `1`、`ct181_gb_any_param_int` ⇒ `21`、
`u_g2_lit`（`first([21])`）⇒ `21`（bug-172 修完后可端到端跑）。

---

## 5. 待查

- **#11 元组**：`(5, 1)` 在 Aura 里不是元组字面量。README `03-types.md:308` 说元组是
  `(T1, T2, ..., Tn)`（2~8 个），映射 `Tuple2~8`。需要查正确的**构造**语法再补探针。
- **`Box<[Any]>`**（泛型 record 字段是列表）—— 本轮没测，属于「泛型 + 容器」交叉，下一轮补。
- **`Array<Any>` 作为接口方法参数 / 返回值**——涉及适配器（bug-171 的单轨改造），要单独确认。

---
type: bug_report
module: src/CodeGen（`Any` 容器装箱）
sub_module: 期望类型为容器 `Any` 时字面量/元素未装箱
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 批 5 附加任务扫描（`plan/ct-container-boxing-matrix-2026-12-13.md`）+ 批 6 实施
related_issues:
  - bug-181（同族：`[Any]` 形参收 `[int]` 变量的容器级转换）
  - bug-174（同族：单值 `Any` 使用点装箱）
  - bug-173（同族：单 `Any` 返回位）
  - bug-172（同批：thunk 装箱）
tags:
  - codegen
  - any
  - boxing
  - container
---

# [x] bug-183 —— `Any` 容器装箱缺口：返回位 / 字段位 / 嵌套内层 / Optional 元素

> **一句话摘要**：`genAnyElemListExpr`（逐元素 `genAnyBoxing`）全仓只有 **4 个调用点，
> 全在实参位**。返回位、record 字段位、`Optional<Any>`、`[[Any]]` 内层、
> `[Optional<Any>]`、`Optional<[Any]>` 六个位置的元素类型被上下文**写死为 `[Any]`、
> 没有 A1 特化可依赖**，必然需要装箱，却全部落回 `genListExpr` 的不装箱路径 ⇒
> g++ `cannot convert 'int' to 'aura_rt::reflect::Any'`。

## 1. 缺口矩阵（修前 → 修后）

| 形态 | 探针 | 修前 | 修后 |
| --- | --- | --- | --- |
| `[Any]` 返回位 · 字面量 | `ct_x3_ret_list_any` | `cannot convert 'int' to 'Any'` ❌ | `1` ✅ |
| `[Any]` record 字段 · 字面量 | `ct_x4_record_field` | 同上 ❌ | `1` ✅ |
| `Optional<Any>` 声明 | `ct_x1_opt_any` | `could not convert '_ox0' from 'int' to 'Any'` ❌ | `1` ✅ |
| `[[Any]]` 嵌套内层 | `ct_x2_nested_list` | `cannot convert 'int' to 'Any'`（内层）❌ | `1` ✅ |
| `[Optional<Any>]` | `ct_x8_list_opt_any` | `could not convert '_ox0' from 'int' to 'Any'` ❌ | `1` ✅ |
| `Optional<[Any]>` | `ct_x9_opt_list_any` | `cannot convert 'int' to 'Any'` ❌ | `1` ✅ |

## 2. 根因

装箱能力是**「调用方主动选」**的，不是通用路径自动做的：

| 函数 | 位置 | 行为 |
| --- | --- | --- |
| `genListExpr` | `ExprGen.cpp` | 通用路径：`Array<elemCpp>::make(n)` + `append(元素原样)`，**不装箱** |
| `genAnyElemListExpr` | `ExprGen.cpp` | Any 元素专用：逐元素 `genAnyBoxing`，**装箱** |
| `genAnyListConvertExpr` | `ExprGen.cpp` | bug-181：容器级转换（`[int]` 变量 → `Array<Any>`） |

`genAnyElemListExpr` 的 4 个调用点全在 `ExprCall.cpp:693` / `ExprMethodCall.cpp:866,901,929`
（都是**实参位**）。其余位置没人调它。

对 `let a: [Any] = [21]` 这种**声明点**，A1 特化会把容器替换成 `Array<int32_t>`（零成本
契约）⇒ 根本不需要装箱。**但返回位 / 字段位的类型是写死的 `[Any]`，没有 A1 可依赖**。

## 3. 修复（两处落点，均为「补入口」而非新造装箱）

### 3-1 `genListExpr` 自判（一条覆盖 4 个位置）

在 `genListExpr` 入口按**字面量自身的 `inferredType`** 判断：

```cpp
if (const auto* lt = dynamic_cast<const ListSemType*>(e.inferredType)) {
    if (const auto* anyElem = dynamic_cast<const AnySemType*>(lt->elementType.get());
        anyElem && !anyElem->inner) {                 // 动态 Any 元素
        if (std::string boxed = genAnyElemListExpr(e, isCoroutine, c); !boxed.empty())
            return boxed;
    }
}
```

一条判据同时覆盖：**返回位**、**record 字段位**、**嵌套内层**（`[[21]]` 的内层自己就是
`[Any]`）、**`Optional<[Any]>` 的值**。

不改判据为什么安全：
- `let a: [Any] = [21]`（A1）⇒ `[21]` 的 `inferredType` 被推成 `[int]` ⇒ **不命中**，仍走零成本路径；
- 实参位 4 个调用点在 `ExprCall`/`ExprMethodCall` 里**直接**调 `genAnyElemListExpr`，
  根本进不到 `genListExpr` ⇒ 不受影响。

### 3-2 `genOptionalBoxIIFE` 的「动态 Any 元素位」（覆盖 2 个位置）

`Optional<Any>` 与 `[Optional<Any>]` 的元素都是 `Optional<Any>`，元素装箱走
`genOptionalBoxByElem` → `genOptionalBoxIIFE`。后者对 `elemCpp == "aura_rt::reflect::Any"`
时生成 `make_optional<Any>(裸值)` ⇒ 坏 C++。

补法：**复用 `genAnyParamBoxing` 的「剥嵌套 Any / 动态 Any 透传」判据**（同一装箱通道，
最终落到 `genAnyBoxing`），只补入口：

```cpp
} else if (elemCpp == "aura_rt::reflect::Any") {
    const std::string raw = genExpr(initExpr, isCoroutine, c);
    std::string boxed = genAnyParamBoxing(elemCpp, initExpr, raw, c);
    valueExpr = boxed.empty() ? raw : boxed;   // 值本身已是 Any ⇒ 透传（防双层装箱）
}
```

**GC 契约修正（同处）**：`Any` 的 GC 指针只活在 `v.p` 里 ⇒ 元素根化必须指向
`&_ox.v.p`，指向整个 `Any` 的地址 GC 读不到：

```cpp
oss << "    _rf_" << currentFrameId_ << ".add((aura_rt::GcObject**)&" << ov
    << (anyVal ? ".v.p" : "") << ");\n";
```

（与 `genAnyElemListExpr` 的元素根化契约一致。）

## 4. 明确没碰的东西（T2 简报的禁止项，逐条核对）

- ✅ **未动** `let a: [Any] = [21]` 的 **A1 声明点特化** —— 该路径 `inferredType` 是 `[int]`，
  新判据不命中；`ct_x7_assign` 仍输出 `1`。
- ✅ **未动** 已工作的 4 个实参位调用点；`u_g2_lit`（`first([21])`）仍 `21`，
  `ct181b_gb_any_param_int` 仍 `21`。
- ✅ **未动** `genAnyBoxing` 本体 —— 全部改动只是「多一个调用入口」。
- ✅ 未动 `ct_x5_generic_field`（`Box<Any>` 字段位单值装箱）⇒ 仍 `5`。

## 5. 验证

**6 条坏探针 → 全绿**：`ct_x3` / `ct_x4` / `ct_x1` / `ct_x2` / `ct_x8` / `ct_x9` 全部输出 `1`。

**不得破坏的回归探针**：

| 探针 | 期望 | 实测 |
| --- | --- | --- |
| `ct_x5_generic_field` | `5` | `5` ✅ |
| `ct_x7_assign`（A1 契约） | `1` | `1` ✅ |
| `ct181b_gb_any_param_int` | `21` | `21` ✅ |
| `u_g2_lit` | `21` | `21` ✅ |
| `ct180_any_read_kind` | 六行（`int=5` / 三次 `caught=TypeError` / `str=hi` / `float=1.5`） | 逐行一致 ✅ |

**全量回归**：
- `scripts/_tmp/lead_md5_verify.py`：**pass=22 fail=0**（零漂移）
- `test/build/aura_tests.exe`：**2086 tests, 2086 passed, 0 failed**
- `scripts/f15_used_regression.ps1`：**ok=6 bad=0**

## 6. 遗留（按 Lead 批 6 指示：接口视图相关**不扩范围**）

1. **接口视图 + 容器装箱交叉**：业主裁决「`IfaceViewBox` 的 desc 必须由 CodeGen 生成
   （runtime 无法预知 `View` 类型）」，且「接口视图过 erased thunk」的修复排在 bug-171
   单轨之后 ⇒ 本批**不碰**，等那一批一起做。
2. **元组 `(Any, int)`**（矩阵 #11）：`(5, 1)` 在 Aura 里**不是**元组字面量
   （`READMEs/03-types.md:308` 说元组类型是 `(T1..Tn)`，映射 `Tuple2~8`），
   需先查正确的**构造**语法，再补探针。
3. **`Box<[Any]>`**（泛型 record 字段是列表）：泛型 × 容器交叉，本轮未测。
4. **`Array<Any>` 作为接口方法参数 / 返回值**：涉及适配器（bug-171 单轨改造），同上。
5. **`[Any]` 元素位的多类型混合**（`[1, "s"]` ⇒ 元素 `Any<int|string>` 联合折叠）：
   本批只保证「元素 C++ 位是动态 `Any`」这一族；联合折叠路径在 A3 已存在，
   本轮未新增用例。

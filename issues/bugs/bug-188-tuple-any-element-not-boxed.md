---
type: bug_report
module: src/CodeGen（return 多值打包 → record 字段装箱）
sub_module: 元组多值返回的 `Any` 元素没装箱（按值自身推断的字段类型查表）
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 批 7 审查（L4-1 用例）→ 批 8 T2 修复
related_issues:
  - bug-173（返回位 `Any` 的 A1 特化 —— 本条的**根因邻居**：正是它让「声明返回类型」与「值自身推断类型」分道）
  - bug-172（`Any` 形参装箱通道，本修复复用同一 `genAnyBoxing`）
tags:
  - codegen
  - tuple
  - any
  - gc-root
---

# [x] bug-188 —— 元组多值返回的 `Any` 元素没装箱

> **一句话摘要**：`return 5, 1`（声明 `(Any, int)`）生成 `_raw->_0 = 5;`，
> 而 C++ 字段是 `aura_rt::reflect::Any` ⇒ `no match for 'operator='`。
> 根因**不是**缺 Any 装箱分支（那个早就有），而是**查字段类型时用错了类型源**：
> 用了「值自身推断出的元组 `{_0: int, _1: int}`」，而不是「声明返回类型 `(Any, int)`」。

## 1. 现状（实测）

```aura
fun pair() -> (Any, int) {
    return 5, 1
}
fun main(io: Io) {
    let t: (Any, int) = pair()
    io.println(str(t._0.as_int()))
}
// g++: no match for 'operator=' (operand types are 'aura_rt::reflect::Any' and 'int')
```

修前产物：

```cpp
aura_rt::Tuple2<aura_rt::reflect::Any, int32_t>* pair() {
  auto* _raw = aura_rt::gc_alloc<aura_rt::Tuple2<aura_rt::reflect::Any, int32_t>>(&...::_desc);
  _raw->_0 = 5;        // ← ❌ 字段是 Any，直接赋 int
```

## 2. 根因定位（诊断实测，非推测）

曾有两个错误假设，均被诊断推翻：

1. ❌ 「`rs->fields[i].type` 是 `AnySemType{inner=null}`，被 `genRecordFieldValue` 的
   `anyFld->inner` 早退挡住」——实测打点 `[TBOX]` / `[TBOX-MISS]` **一次都没打印**，
   证明 `Any` 分支根本**没被进入**。
2. ❌ 「Sema 没给元组字段填 `Any`」——字段类型确实有，只是**来源错了**。

真正的原因（临时 `[TUPLE-DIAG]` 打印）：

```
[TUPLE-DIAG] rs=ok inferredTy={ _0: int, _1: int }
```

- `stmt.expr->inferredType`（`RecordExpr` 的元组）是**按值自身推断**的
  `RecordSemType{isTuple, _0: int, _1: int}`；
- 而函数**声明**的返回类型 `(Any, int)` 在 C++ 侧是 `Tuple2<Any, int32_t>*`；
- `StmtControl.cpp` 的多值打包分支把 `rs`（值的记录类型）传给 `genRecordFieldValue`
  去查字段声明类型 ⇒ 拿到 `int32_t` ⇒ 不进 `AnySemType` 分支 ⇒ 直赋 5。

⇒ 一句话：**`Any` 装箱分支是对的，喂给它的字段类型表是错的。**

## 3. 修复：让字段类型来自「声明返回类型」

不新造机制，也不改 Sema 的元组推断（改推断会波及解构 / 类型推导，范围失控）。
做法是把**声明返回类型的 `SemType`** 接进返回上下文，打包时优先用它：

| 文件:行 | 改动 |
| :-- | :-- |
| `src/CodeGen/CodeGen.h`（`ReturnGenCtx`） | 新增第 ⑥ 项 `const SemType* declRetSem = nullptr;`（声明返回类型的 `TypeExpr::inferredType`），含完整判据注释 |
| `src/CodeGen/DeclFun.cpp`（`fillReturnCtx`） | 逐项重置处 `out.ret.declRetSem = nullptr;`；`if (!retType) return;` 之后 `out.ret.declRetSem = retType->inferredType;` |
| `src/CodeGen/StmtControl.cpp`（return 多值分支） | 新增 `fieldRs`：`dynamic_cast<const RecordSemType*>(c.ret.declRetSem)`，取不到回退 `rs`；`genRecordFieldValue(fieldRs, ...)` |

**关键设计点**：

- `fillReturnCtx` 是 4 个函数体入口（`genFunDecl` / `genMethodDecl` / `genConstructor` /
  接口默认方法）共用的唯一返回上下文写入点 ⇒ 一处接通全覆盖；
- **只换字段类型来源**，`recType` 串（`rs->canonicalName` / `c.ret.cppType` 回退链）
  原样不动 —— 它的语义是「值的记录类型」，不是「声明的记录类型」；
- 闭包体走 `makeClosureReturnCtx` 的**整体替换**，本修复不设该字段（恒 `nullptr`
  ⇒ 消费点回退值自身 = 既有行为逐字不变），避免扩大面；
- 装箱通道仍是唯一的 `genAnyBoxing`（经 `genRecordFieldValue` 的 `AnySemType` 分支），
  未新增发射逻辑。

**GC 契约**：`_raw` 按既有路径根化到帧槽
`_rf_N.add((aura_rt::GcObject**)&_raw)`（根到**对象指针本身**，不是 `&vi`），
`Any::of_int` 装箱出的 `v.p` 为 null（int 载荷无堆指针）⇒ 无额外根化需求。

## 4. 修后产物

```cpp
auto* _raw = aura_rt::gc_alloc<aura_rt::Tuple2<aura_rt::reflect::Any, int32_t>>(&...::_desc);
_rf_0.add((aura_rt::GcObject**)&_raw);
_raw->_0 = aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf("int"), 5);   // ✅ 装箱
_raw->_1 = 1;                                                                       // ✅ 非 Any 直赋
return _raw;
```

## 5. 验收（实测）

| 探针 | 期望 | 实际 |
| :-- | :-- | :-- |
| `ct_l4_1_tuple`（`(Any, int)`，Any 在首位） | `5` | ✅ `5` |
| `u_t1_tuple_any_second`（`(string, Any)`，Any 在次位 + 首位堆类型） | `7` | ✅ `7` |
| `u_t1_tuple_int_int`（`(int, int)` 无 Any，防误伤） | `7` | ✅ `7` |
| `u_t1_tuple_destructure`（`let a, b = d()` 解构，回归） | `3` | ✅ `3` |
| `u_t1_record_any_field`（record 字面量 + `Any` 字段，回归） | `5` / `1` | ✅ `5` / `1` |

产物侧全量零漂移：`md5` 基线 22/22 PASS；`aura_tests` 2086/2086；
`example/used/1..6` ok=6 bad=0。

## 6. 修复过程中清理的实验代码

调试期曾在 `genRecordFieldValue` 的 `AnySemType` 分支加过一段「按字面量语法形态
取真实类型再装箱」的临时补丁（假设 1 的产物）。诊断证明该分支**根本进不去**，
补丁对本 bug 无用且可能影响既有产物 ⇒ **已整体删除**，删除后
`md5` 仍 22/22（确认零漂移）。所有临时诊断打印（`[TBOX]` / `[TBOX-MISS]` /
`[TUPLE-DIAG]`）均已移除并 grep 自查为空。

## 7. 遗留

无。元组的 `Any` 元素现在与 record 的 `Any` 字段走同一条装箱通道。

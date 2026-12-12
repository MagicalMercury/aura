---
type: bug_report
module: src/CodeGen（方法值物化）
sub_module: 跨模块 record 的**方法作为值**取用（`let m = p.get`）—— Sema 推断通过，CodeGen 生成 `p.get()->get` 坏 C++
status:
  - pending_fix
severity:
  - low
discover_date: 2026-12-12
related_issues:
  - bug-149（别名 import 的命名空间成员作为值 —— 已修；本缺陷是**record 接收者**的方法值面）
  - bug-147 遗留（函数值取值的 CodeGen 包装 —— 只覆盖具名函数/ctor，未覆盖跨模块方法值）
tags:
  - codegen
  - cross-module
  - method-value
  - bad-cpp
---

# [ ] bug-153 —— 跨模块 record 方法值 CodeGen 生成 `p.get()->get`（Sema 通过）

> **一句话摘要**：`let m = p.get`（`p` 是依赖模块的 record）Sema **零诊断**，
> 但产物是 `aura_rt::CallableObj<int32_t>* m_raw = p.get()->get;` ⇒
> g++ 报 `cannot convert 'Box::get' from 'int32_t (Box::)()' to 'CallableObj<int>*'`。
> 同一方法的**调用形态** `p.get()` 完全正常。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（修 bug-149 时按主人要求「顺手测 record 方法值」实测发现）
- **归属**：与 bug-149 **不同根因** —— bug-149 是「别名命名空间成员（object 是别名符号）」，
  本缺陷是「record 接收者 + 方法名」（object 是 record 值）；且断点在 **CodeGen**
  （Sema 的 `inferMemberAccess` RecordSemType 分支用 `findRecordMethod` 能查到跨模块方法表
  并正确产出 `FuncSemType`）。
- 说明：本模块 record 的方法值（`let h = p.next`）由 feature-06 阶段 C 支持，
  CodeGen 走 `genFnRefCallableObjValue` 的 kind3（`__mv_N` + `cap_recv` 槽）。

## 2. 复现

```aura
// b149_member_lib.aura
pub type Box = { x: int }
pub fun (self Box) Box(x: int) { self.x = x }
pub fun (self Box) get() -> int { return self.x }
```

```aura
// b149_method_value.aura
import "b149_member_lib.aura" as lib
fun main(io: Io) {
    let p = lib.Box(5)
    let m = p.get              // ← 此行 Sema 通过，CodeGen 坏
    io.println("method=" + str(m()))
}
```

**实测（2026-12-12）**：`aurac` 产物第 12 行

```cpp
aura_rt::CallableObj<int32_t>* m_raw = p.get()->get;
```

⇒ `g++`：`cannot convert 'aura_mod_b149_member_lib::Box::get' from type
'int32_t (Box::)()' to type 'aura_rt::CallableObj<int>*'`。
`aurac` 自身 EXIT=0（-S 不跑 g++ 时看不出问题）。

## 3. 根因方向

- **Sema（正常）**：`inferMemberAccess` 的 RecordSemType 分支（`src/Sema/Checker/ExprInferMisc.cpp:48-55`）
  用 `findRecordMethod(rec->canonicalName, member)` —— 跨模块 record 的 `canonicalName` 已被
  `qualifyRecordTypes` 限定成 `lib::Box`，与 `importedMethods_` 的键（`alias + "::" + key`，
  `SemAnalyzer.cpp:392`）对齐 ⇒ 命中，返回 `FuncSemType{() -> int}`。
- **CodeGen（断点）**：`genFnRefCallableObjValue`（`src/CodeGen/ExprClosureArgs.cpp:598-611`）
  的 MemberAccess 分支判 `recordMethods_.find(recKey)` —— `recordMethods_` 只登记**本模块**
  声明的方法（`CodeGen.cpp:483`，键 = `MethodDecl::receiverType` = `Box`），跨模块 record 的
  `canonicalName` 是 `lib::Box` ⇒ 不命中 ⇒ `return ""` ⇒ 调用方回退 `genExpr`
  ⇒ `genMemberAccess` 的通用路径拼出 `obj + "->" + member` = `p.get()->get`。

## 4. 修复方向（供后续批次，未实施）

- CodeGen 侧给 `genFnRefCallableObjValue` 增加「跨模块方法」判定：判据可以是
  `e.inferredType` 是 `FuncSemType` + object 是 `RecordSemType` + 该记录名不在
  `recordMethods_` 但 `imports_` 的 `exports->methods` 里有它（键形态与
  `importedMethods_` 一致）⇒ 走 kind3（`__mv_N` + `cap_recv`），
  `recvCppType` 用 `mapSemType(record)`（已限定）。
- ⚠️ 不要用「`recordMethods_` 未命中就当方法值」的宽松判据 —— record **字段**闭包值
  也走 MemberAccess，误判会生成坏包装。必须与 Sema 的命中结论对齐（`FuncSemType`）。

## 5. 影响范围

- 受影响：跨模块 record 的方法**作为值**（取用、传参、返回）。
- 不受影响：方法**调用**（`p.get()`）；本模块方法值；跨模块函数值（bug-147 已修）；
  别名命名空间成员值（bug-149 已修）。

## 6. 复现探针

- `scripts/_bug14x_probe/b149_member_lib.aura` / `b149_method_value.aura`

---
**当前状态**：`2026-12-12` 已登记，**pending_fix**（bug-149 批次只登记不修）

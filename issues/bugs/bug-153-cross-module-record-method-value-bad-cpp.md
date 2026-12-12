---
type: bug_report
module: src/CodeGen（方法值物化）
sub_module: 跨模块 record 的**方法作为值**取用（`let m = p.get`）—— Sema 推断通过，CodeGen 生成 `p.get()->get` 坏 C++
status:
  - fixed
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

# [x] bug-153 —— 跨模块 record 方法值 CodeGen 生成 `p.get()->get`（Sema 通过）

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
  / `b1_local_method_value.aura`（本模块对照，不许回归）

---

## 8. 修复记录（2026-12-12，批 1）

### 8.1 根因（§3 已定论，实测确认）

`recordMethods_` 只登记**本模块**声明的方法（`CodeGen.cpp` 第一遍，
键 = `MethodDecl::receiverType` = 声明名如 `Box`）。跨模块 record 的方法名根本不在表里，
而**同一判据被抄了三份**（`genMemberAccess` / `genFnRefCallableObjValue` /
`genErasedInitValue`）⇒ 三处全 miss ⇒ 回退通用成员访问 ⇒
`CallableObj<int32_t>* m_raw = p.get()->get;`。

### 8.2 改动（3 文件，判据收敛为单源）

1. **`src/CodeGen/CodeGen.cpp` + `CodeGen.h`**：新增
   `bool isRecordMethodValue(const RecordSemType&, const std::string& member)`，
   三档判据：
   - ① `recordMethods_` 命中（键先剥 `<...>` 泛型后缀）⇒ true —— **与改动前逐字等价**，
     连「字段与方法同名时按方法处理」的既有优先序也保持不变；
   - ② 字段表里同名 ⇒ false（**函数类型的字段**是闭包槽，绝不能按方法包装，
     否则生成 `cap_recv->f(...)` 坏 C++）——镜像 Sema `inferMemberAccess` 的「字段优先、方法兜底」；
   - ③ 都不是 ⇒ true（跨模块方法）：在「Sema 已推断出 `FuncSemType`」的前提下，
     record 分支只可能在 `findRecordMethod`（含 `importedMethods_`）命中时返回函数类型。
2. **`src/CodeGen/ExprClosureArgs.cpp`**（两处：`genFnRefCallableObjValue` 与 `genErasedInitValue`）
   与 **`src/CodeGen/ExprAccess.cpp`**（`genMemberAccess` 的调用点）：三处 `recordMethods_` 查表
   全部换成 `isRecordMethodValue`；kind3 的 `recvCppType` 由 `canonicalName + "*"` 改为
   `recordCppName(canonicalName) + "*"`（**顺带覆盖 bug-155 同源面**：非别名 import 的
   record canonicalName 是裸名，`Box*` 在 C++ 里不可见）。

### 8.3 判据（全部实测，2026-12-12）

| 形态 | 期望 | 实测 |
| :--- | :--- | :--- |
| `let p = a.C(5); let m = p.get; m()`（跨模块） | 取到正确值 | ✅ `method=5`，产物走 `__mv_N` + `cap_recv` 槽 |
| `let p = Box(5); let m = p.get; m()`（**本模块**，不许回归） | 既有 kind3 通路不变 | ✅ `localmethod=5` |
| 新增单测 `CrossModuleRecordMethodValue` | 产物断言 | ✅ `__mv_` / `cap_recv` / `a::C*` 命中，`get()->get` 不出现 |

### 8.4 严格没做的事（范围控制）

- `ExprMethodCall.cpp:374` 与 `StmtLet.cpp:774/1066` 里还有三处 `recordMethods_` 查表，
  **本缺陷未改**：它们分别服务于「方法调用的字段回退」与「函数值 `let` 的根化类型判定」，
  实测 `p.get()` 调用形态与跨模块方法值的根化都正常（`CrossModuleRecordMethodValue` 通过），
  改动只会扩大波及面。判据收敛后的 `isRecordMethodValue` 已在，将来若要统一可直接替换。

---
**当前状态**：`2026-12-12` **已修复**（判据单源 `isRecordMethodValue` + `recordCppName`）

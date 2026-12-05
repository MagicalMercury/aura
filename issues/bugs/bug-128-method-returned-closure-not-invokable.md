---
type: bug_report
module: src/CodeGen（方法调用的返回值作为接收者/被调用者时，未按 `CallableObj` 的 invoke 形态生成）
sub_module: 方法返回闭包后调用 `let f = h.make(1); let x: int = f();` ⇒ 生成 `f()`（`'f' cannot be used as a function`）⇒ **g++ 编不过**；普通函数返回闭包同形态**正常**（生成 `f.get()->invoke(f.get())`）
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-03
discovered_by: 主 Agent 在 feature-21 Phase 8 阶段 2 收口探针中发现（`.tmpout/lead_probe_methclosure.aura`、`.tmpout/lead_probe_reccap.aura`）
related_issues:
  - "[[feature-21-compile-time-metadata-system]]"
  - feature-06（闭包 / CallableObj）
tags:
  - codegen
  - closure
  - method
  - bad-cpp
---

# [x] bug-128 —— 方法返回的闭包变量无法调用（生成 `f()` 而非 `invoke`）

## 1. 复现（不含 `Any`，纯闭包形态）

```aura
type Holder = { n: int }

fun (self Holder) make(m: int) -> fun() -> int {
    return fun() -> int {
        return m;
    };
}

fun main(io: Io) throws {
    let h: Holder = { n = 0 };
    let f = h.make(1);
    let x: int = f();
    io.println("ok");
}
```

```
.\build\aurac.exe .tmpout\lead_probe_methclosure.aura --cpp .tmpout\lead_probe_methclosure.cpp -S   # exit 0
g++ ...                                                                                            # exit 1
```
```
.tmpout/lead_probe_methclosure.cpp:117:14: error: 'f' cannot be used as a function
  117 | int32_t x = f();
```

## 2. 对照（正常）

```aura
fun make(n: int) -> fun() -> int {
    return fun() -> int { return n; };
}
fun main(io: Io) throws {
    let f = make(1);
    io.println("ok");    // 产物：f.get()->invoke(f.get())
}
```

产物形态：`f.get()->invoke(f.get())` —— 正确。

## 3. 根因（待细化）

- `let f = h.make(1)` 的 `f` 被推断/映射成了普通类型（而非 `CallableObj<...>*`），调用点未进入 `ExprCall` 的「函数值变量 → `invoke`」分支。
- 对照 `ExprCall.cpp` 中「`let cb = <闭包表达式>` ⇒ `_cb->invoke(...)`」的判定：它依赖 `inferredType` 是 `FuncSemType`；方法返回值路径可能没有把 `FuncSemType` 传播到 `let` 的 inferredType（或 `mapSemType` 对方法返回的 `fun() -> int` 映射成了非 CallableObj 类型）。
- 需要按「普通函数返回闭包」的同一判定链对齐（`genCallExpr` 的 callee 形态判定 + `mapSemType(FuncSemType)`）。

## 4. 影响

- 方法返回闭包再调用（常见模式，如工厂/管道构建）在 Aura 层不可用；`example/test.aura` 的 `compose` 是**普通函数**版本，因此既有测试没踩到。
- 与 `Any` 无关：把参数换成 `int` 同样复现（`lead_probe_methclosure.aura`）。

## 5. 修复方向（供后续批次）

1. 定位方法调用返回值的 `SemType`：确认 `h.make(1)` 的 `inferredType` 是否为 `FuncSemType`。
2. 若为 `FuncSemType` 但 `mapSemType` 产出非 `CallableObj` 名，修 `mapSemType`；若 `let` 未拿到 `FuncSemType`，修方法调用的返回类型推断/传播。
3. 验收：上述探针三关 0/0/0；普通函数返回闭包（`compose` 等）零回归。

## 6. 修复记录

- 修复日期：2026-12-05（B3 批）
- 修复者：s6fix3-worker

### 6.1 实际根因（与 §3 推测的差异）

不是 `mapSemType` 或 Sema 返回值传播的问题：`h.make(1)` 的 `inferredType` **确实是**
`FuncSemType`（`mapSemType` 也正确产出 `aura_rt::CallableObj<int32_t>*`）。真正的断点在
**`genLetStmt` 的「初始化器是返回 CallableObj 的调用」判定只认 `CallExpr`（具名函数）**：

```cpp
if (auto* ce = dynamic_cast<const CallExpr*>(decl.initializer.get()))   // ← 方法调用不是 CallExpr
    if (auto* cid = dynamic_cast<const Identifier*>(ce->callee.get())) { ... }
```

方法调用在 AST 里是 `MethodCallExpr` ⇒ 判定恒 false ⇒ `f` 落到 `auto`（产物
`auto f = <IIFE>();`）。而**调用点** `ExprCall` 的「函数值变量 → `->invoke`」分支依赖
`f` 的静态类型登记（`gcRootTypes_[f] == "aura_rt::CallableObj<...>*"` / `callableObjVars_`）
——`auto` 不登记 ⇒ 直呼 `f()` ⇒ `'f' cannot be used as a function`。
普通函数版之所以正常，是因为 `declaredFunRetTypes_` 查得到。

### 6.2 改动（4 处，未写第二份包装器）

1. `src/CodeGen/CodeGen.h:1384-1388`：新增 `declaredMethodRetTypes_`
   （键 = `ReceiverType.methodName`，与 `methodParamCppTypes_` 同键）。
2. `src/CodeGen/DeclFun.cpp:538-562`（`genMethodDecl` 的 **A 遍**注册区，在
   `if (declarationsOnly) {` 之前）：登记方法**声明侧** C++ 返回类型，判据与 B 遍
   `retType` 段逐字一致（`isFuncAliasRet` / FunctionType 含非方法模板参数 ⇒ `"auto"`）。
   必须在 A 遍：`main` 可能先于方法定义生成，B 遍的 `retType` 此时还没跑。
3. `src/CodeGen/CodeGen.h:1327-1330` + `src/CodeGen/StmtLet.cpp:41-78`：新增共用判定
   `isCallableObjReturningCall(const ASTNode&) const` —— `CallExpr` 查
   `declaredFunRetTypes_`（前缀 `aura_rt::CallableObj<`）或 `aliasRetTransparentFns_`
   （feature-12 批次 1 的「签名降 auto 形参透传」补判已并入）；`MethodCallExpr` 查
   `declaredMethodRetTypes_`，**泛型接收者**（`Box<int>`）原键未命中时回退截 `<` 的基名
   （与 `genMethodCall` 查 `methodParamCppTypes_` 同款归一化，`ExprMethodCall.cpp:640-646`）。
4. `src/CodeGen/StmtLet.cpp:702`（let 路径）/ `:990`（const 路径）：两处内联判定改为调用
   上述入口（let 与 const 不再各写一份）。判定成立 ⇒ `type = mapSemType(fst)` ⇒
   `GcRootHandle<CallableObj<...>*>` ⇒ 调用点走 `->invoke`。

附带修正：上一轮 B3 的 A 遍登记改动误删了 `if (decl.isConstructor) {` 内的
`if (declarationsOnly) {` 一行，导致 `DeclFun.cpp` 花括号失衡（编译报
`expected unqualified-id before 'if'`）；本批已恢复该守卫。

### 6.3 验证

| 项 | 结果 |
|---|---|
| `.tmpout/b3/v128.aura`（record 方法返回闭包并调用） | aurac 0 / 运行 0，输出 `1` |
| `.tmpout/b3/v128_generic.aura`（`Box<T>` 泛型接收者，验证键归一化回退） | aurac 0 / 运行 0，输出 `1` |
| 产物形态 | `aura_rt::CallableObj<int32_t>* f_raw = ...` + `GcRootHandle<...> f(...)` + `f.get()->invoke(...)`（不再 `auto f`） |
| 单测 | 新增 `CodeGen.B3MethodReturnedClosureInvokable`、`CodeGen.B3GenericReceiverMethodReturnedClosureInvokable`（`test/codegen/test_codegen_b3.cpp`） |
| 全量 | `aura_tests.exe` **1930 tests / 1930 passed / 0 failed** |
| `example/` | `example/compile.cmd` rc=0、`example/test.exe` rc=0；`test.aura` md5 未变（`5f1760a5a360f4139d176434775abddd`）；`used/1..6` 全 compile=0 / run=0 |


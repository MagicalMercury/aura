---
type: bug_report
module: src/CodeGen（方法调用的返回值作为接收者/被调用者时，未按 `CallableObj` 的 invoke 形态生成）
sub_module: 方法返回闭包后调用 `let f = h.make(1); let x: int = f();` ⇒ 生成 `f()`（`'f' cannot be used as a function`）⇒ **g++ 编不过**；普通函数返回闭包同形态**正常**（生成 `f.get()->invoke(f.get())`）
status:
  - pending_fix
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

# [ ] bug-128 —— 方法返回的闭包变量无法调用（生成 `f()` 而非 `invoke`）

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

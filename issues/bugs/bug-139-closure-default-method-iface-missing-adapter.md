---
type: bug_report
module: src/CodeGen（接口闭包适配器消费侧）
sub_module: `<iface>Func::view` 的闭包实参消费点（`ExprCall.cpp:569-570`）
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-10
discovered_by: bug-117 修复调研（消费侧可达形态核对）
related_issues:
  - bug-117（同源但独立：默认方法接口不再生成 `<iface>Func`，该形态仍发 view）
tags:
  - codegen
  - interface
  - default-method
  - closure
  - missing-feature
  - invalid-cpp
---

# [ ] bug-139 —— 闭包实参 + 默认方法接口：仍生成 `<iface>Func::view`（类型已不存在）

> **一句话摘要**：`let g: I = fun() -> int { return 1 }`（`I` 含默认方法体）仍会发
> `IFunc::view(...)`；bug-117 修复后默认方法接口**不再生成** `IFunc`（它本就不该有 `{Fn, self}`
> 布局）⇒ g++ 报「`IFunc` 未声明」。这是该形态**本身缺功能**，不是 bug-117 引入的。

## 1. 发现

- 2026-12-10，bug-117 修复（D1+D2）调研时按简报要求逐个核对 6 个 `<iface>Func::view` 消费点，
  发现 `ExprCall.cpp:569-570`（`dynamic_cast<const FuncSemType*>(argTy)` ⇒ 闭包实参 → 接口形参）
  在**默认方法接口**上**可达**。
- 其余 5 处（`ExprCall.cpp:392/560`、`ExprBinary.cpp:138`、`UnionBoxing.cpp:151-163`、
  `StmtControl.cpp:499`）的 `adName` 都是「record + 接口名」的 **record→接口适配器**
  （`genIfaceAdapter`），与闭包适配器无关。
- H4–H7 等现有 harness 样本均**不含**此形态 ⇒ 不影响 bug-117 的验收，故按裁定「登记不改」。

## 2. 最小复现

```aura
interface I { f() -> int { return 7 } }

fun takeI(x: I) -> int { return x.f() }

fun main(io: Io) {
    let g: I = fun() -> int { return 1 }
    io.println(str(takeI(g)))
}
```

```bash
./build/aurac.exe /tmp/bug139.aura --cpp /tmp/bug139.cpp -S      # rc=0
g++ -std=gnu++20 -fcoroutines -fsyntax-only -w -I runtime /tmp/bug139.cpp
```

## 3. 修复前后错误原文对比（bug-117 D1+D2 前后）

**bug-117 修复前**（默认方法接口仍生成 `IFunc` ⇒ 布局错配 + 接口视图不可复制）：

```
error: use of deleted function 'I::I(const I&)'
    I self_view_f = *this;
error: could not convert '{IFunc::fFn, o}' from '<brace-enclosed initializer list>' to 'I'
```

**bug-117 修复后**（`IFunc` 不再生成，但消费侧 `ExprCall.cpp:570` 仍发 `view`）：

```
error: 'IFunc' was not declared in this scope
    arg = [&]() -> auto { return IFunc::view((...)); }()
```

⇒ **仍然是坏 C++，只是错误换了**：从「布局错配」变成「类型缺失」。要真正修复必须补上
「闭包实现默认方法接口」的语义（或明确禁止该形态）。

## 4. 根因判断（缺功能，不是 bug-117 引入）

- 接口视图的布局只有两类成员：纯虚方法的 `Fn` 函数指针字段（按声明序）+ `self`。
  **默认方法不占 Fn 字段**（它是视图内的内联成员函数，不走 vtable/函数指针）。
- 闭包实现接口的唯一通路是 `XFunc`：`view(CallableObj*)` 把 `self` 设为闭包对象，
  纯虚方法的 `Fn` 转发到 `CallableObj::invoke`。这**要求接口恰好有一个纯虚方法**
  （= `CodeGenerator::ifaceHasClosureAdapter`，bug-117 引入的单点判据）。
- 默认方法接口没有「可被闭包覆盖的虚槽位」⇒ 视图无法表达「闭包覆盖默认实现」。
  Sema 目前允许该形态，CodeGen 没有对应表示 ⇒ 语义缺口。

## 5. 修复方向建议（本次不做）

1. **Sema 诊断（推荐）**：在闭包表达式赋给 / 传给接口类型处，若目标接口
   `methods.size()!=1 || 该方法有默认体 || CppBridge || 泛型` ⇒ 报
   「闭包不能实现带默认方法体的接口（该接口没有可覆盖的单虚方法）」；判据与
   `ifaceHasClosureAdapter` 同源，可抽公共谓词。
2. CodeGen 侧届时不再进入 `ExprCall.cpp:570` 分支（Sema 已拦）。
3. 备选（成本高）：给默认方法接口也生成 `Fn` 字段并让闭包覆盖之 —— 会改变接口布局
   与 record→视图适配器字段顺序，超出小修范围。

## 6. 影响面

- 仅「闭包字面量直接赋给 / 作为实参传给含默认方法体的接口」这一形态。
- record 实现默认方法接口（`fun (self R impl I) ...`）走 `genIfaceAdapter`，
  布局 = 纯虚 Fn 序 + self，**不受影响**。
- 现有 `harness`（19 样本）/ `used/1..6` / 单测均不含该形态 ⇒ 无回归面；
  bug-117 的验收（UNRESOLVED 4→0、PASS=19）已达成。

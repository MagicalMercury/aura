---
type: bug_report
module: src/CodeGen（方法接收者名限定）+ src/Sema（是否应放行）
sub_module: 内置接口作方法 receiver ⇒ Sema 放行 + CodeGen 生成未限定的 `Stringer::m()`
status:
  - pending_fix
severity:
  - low
discover_date: 2026-12-13
discovered_by: 批 13（bug-195）Lead 独立复验时自写反控探针撞见
related_issues:
  - bug-195（本条的**发现场景**：批 13 加了「内置接口兜底放行」，但没说清「放行之后应该生成什么」）
  - bug-192/193（接口视图相关，但本条是「接口作接收者」的另一种形态）
tags:
  - codegen
  - interface
  - receiver
---

# [ ] bug-196 —— 内置接口作方法 receiver：Sema 放行，CodeGen 生成未限定类型名

> **一句话摘要**：`fun (self Stringer) describe() { ... }` 在 Sema 阶段**放行**
> （批 13 给它加了 `BuiltinRegistry` 兜底，把它当「已知 receiver」），
> 但 CodeGen 把接收者名**字面拼进 C++**，得到 `aura_rt::GcString* Stringer::describe()`
> —— 少了 `aura_rt::` 限定 ⇒ g++ `'Stringer' has not been declared`。
>
> **是否该支持这种写法本身存疑**：接口是抽象类型，给它定义**实例方法**语义上说不通
> （接口可以有默认方法体，但那是接口声明内部的事，不是外部的 `fun (self I) m()`）。

## 1. 现象（实测，2026-12-13）

```aura
// scripts/_tmp/b13/boundary5.aura
fun (self Stringer) describe() -> string { return "stringer" }
fun main(io: Io) { io.println("ok5") }
```

`aurac` 的 **Sema 阶段放行**（没有任何 `error:`），到 g++ 才炸：

```
boundary5.cpp:62:20: error: 'Stringer' has not been declared
   62 | aura_rt::GcString* Stringer::describe() {
boundary5.cpp:64:22: error: 'Stringer' was not declared in this scope; did you mean 'aura_rt::Stringer'?
   64 |   aura_rt::FrameSlot<Stringer*> _this(_rf_0, this);
boundary5.cpp:83:67: error: cannot convert 'aura_rt::GcObject*' to
                                  'aura_rt::GcString* (*)(aura_rt::GcObject*)' in initialization
   83 |   aura_rt::Stringer __mat_recv = static_cast<aura_rt::Stringer>(...);
```

⇒ 两件事同时错：① 返回类型/接收者名没加 `aura_rt::` 限定；② 接收者被当 GC 指针做
`static_cast<aura_rt::Stringer>(GcObject*)`（视图是值类型，这正是 bug-192 那一族的症状）。

## 2. 根因

- **Sema 侧**：批 13（`0fb4e20`）给 `buildTypeMethods` 加了 receiver 存在性校验，
  其中「内置接口兜底」分支（遍历 `BuiltinRegistry::get().auraiInterfaces()`）**放行**了 `Stringer`。
  —— 这一步是为**反控**服务的（防止把合法的内置接口用法误报），但当时没有回答
  「放行之后 CodeGen 会生成什么」。
- **CodeGen 侧**：`mapType` 把 `receiverType` 字面拼进 C++，没有做「内置接口 ⇒ `aura_rt::` 前缀」的限定
  （内置接口视图定义在 `runtime/builtin/interfaces.h` / `iterator.h` 的 `aura_rt` 命名空间里）。

## 3. 与 bug-195 的关系（不是回归）

修复前后**都放行**（修复前 `recordTypeKey("Stringer")` 返回空 ⇒ `if (key.empty()) continue;` 跳过，
同样不报）。批 13 只是把「放行」从「隐式跳过」变成「显式白名单」，
**没有改变 CodeGen 的行为**。所以本条是**既有缺陷**，不是批 13 引入的。

## 4. 修法方向（二选一，需先定语义）

| 路线 | 内容 | 影响 |
| :-- | :-- | :-- |
| **A. 明确禁止**（倾向） | Sema 报 `cannot define a method on interface '<I>'; declare it inside the interface as a default method` | 简单、语义干净；但要确认没有既有用例依赖这个写法 |
| **B. 支持** | CodeGen 给内置接口接收者加 `aura_rt::` 限定，并把接收者当**值视图**处理（复用 bug-192/193 的装箱路径） | 工作量大，且要回答「外部给接口加实例方法」的语义问题 |

**先查**：`aura_tests` / `builtins/*.aurai` 里有没有 `fun (self <内置接口>)` 的合法用法
（若有，A 路线要排除那些形态）。

## 5. 备注

- 用户定义的接口作 receiver 是**合法**的（`fun (self NodeRec impl Node) ...` 是 impl 方向的；
  而 `fun (self <用户接口>) m()` 这一形态本身也可能有问题，需一并核实）。
- 本条的验收探针：`scripts/_tmp/b13/boundary5.aura`（修后应 **Sema 报错**，或 **rc=0 且能运行**，
  取决于 §4 选 A 还是 B）。

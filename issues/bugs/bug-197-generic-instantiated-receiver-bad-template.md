---
type: bug_report
module: src/CodeGen（泛型实例化接收者名的 C++ 生成）
sub_module: `fun (self Stack<int>) m()` ⇒ 生成 `template<typename int>` 坏 C++
status:
  - pending_fix
severity:
  - low
discover_date: 2026-12-13
discovered_by: 批 13（bug-195）Lead 独立复验时自写反控探针撞见
related_issues:
  - bug-195（同批加的 receiver 存在性校验：本形态基础名 `Stack` 命中 ⇒ 放行）
  - bug-24（泛型方法/闭包相关，可能同源）
tags:
  - codegen
  - generic
  - receiver
---

# [ ] bug-197 —— 泛型实例化 receiver（`Stack<int>`）生成 `template<typename int>`

> **一句话摘要**：`fun (self Stack<int>) peekInt() -> int { ... }` 在 Sema 阶段放行
> （基础名 `Stack` 命中，批 13 的校验按设计放行），但 CodeGen 把 `<int>` 里的 `int`
> 当成**模板形参名**，生成 `template<typename int>` ⇒ 坏 C++。

## 1. 现象（实测，2026-12-13）

```aura
// scripts/_tmp/b13/boundary6.aura
type Stack<T> = { items: [T] }

fun (self Stack<T>) push(x: T) -> int { return 1 }
fun (self Stack<int>) peekInt() -> int { return 2 }

fun main(io: Io) { io.println("ok6") }
```

Sema 放行，g++ 报：

```
boundary6.cpp:32:19: error: expected nested-name-specifier before 'int'
   32 | template<typename int>
boundary6.cpp:33:9: error: no declaration matches 'int32_t Stack<int>::peekInt()'
     candidate is: 'int32_t Stack<T>::peekInt() [with T = int; int32_t = int]'
```

⇒ CodeGen 把 `Stack<int>` 拆成了「模板前缀 `template<typename` + 实参文本 `int` + `>`」，
即 `int` 被误当成模板形参**名字**。

## 2. 根因（待细查）

方法接收者的 C++ 名生成路径与泛型声明的方法表是两套：
- `Stack<T>` 方法走「模板 + `template<typename T>`」的既有路径（正常）；
- `Stack<int>` 方法被同一套逻辑处理时，**把 `int` 也当成待声明的模板形参**，
  而没有识别「这是**特化**（`Stack<int>` 是具体类型）」⇒ 生成 `template<typename int>`。

## 3. 语义问题（先定，再改代码）

「给泛型类型的**某个特化**单独定义方法」是否应当支持？

- **支持**：那么 `peekInt` 只能作用于 `Stack<int>`，C++ 侧应是
  `template<> struct Stack<int> { ... }` 特化成员，或干脆不生成模板而生成具体成员。
  CodeGen 需要区分「模板方法（`Stack<T>`）」与「特化方法（`Stack<int>`）」两条路径。
- **不支持**：Sema 应报错（`method receiver must be a generic declaration 'Stack<T>', not an instantiation`），
  这是最省的做法。

⚠️ 注意 bug-195 §3 边界 6 的实测结论是「不报」，但那是**只看 Sema**；
本条证明「不报」不等于「能编译」——和 bug-196 是同一个坑。

## 4. 备注

- 本形态在实践中可能没人用（泛型方法该写 `Stack<T>`），所以优先级低。
- 验收探针：`scripts/_tmp/b13/boundary6.aura`。
- 修本条时**一并核实**：`fun (self Stack<Array<int>>) m()`（嵌套实参）、
  `fun (self Pair<A,B>) m()`（多参数，应正常）的现状。

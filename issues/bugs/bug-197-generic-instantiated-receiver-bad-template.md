---
type: bug_report
module: src/CodeGen（泛型实例化接收者名的 C++ 生成）
sub_module: `fun (self Stack<int>) m()` ⇒ 生成 `template<typename int>` 坏 C++
status:
  - fixed
severity:
  - low
discover_date: 2026-12-13
discovered_by: 批 13（bug-195）Lead 独立复验时自写反控探针撞见
fixed_date: 2026-12-13
fixed_by: 批 15（路线 A：Sema 禁止 + 精确诊断）
related_issues:
  - bug-195（同批加的 receiver 存在性校验：本形态基础名 `Stack` 命中 ⇒ 放行）
  - bug-24（泛型方法/闭包相关，可能同源）
tags:
  - codegen
  - generic
  - receiver
---

# [x] bug-197 —— 泛型实例化 receiver（`Stack<int>`）生成 `template<typename int>`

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

---

## 5. 修复记录（2026-12-13，批 15）

### 5.1 路线选择：**A（Sema 禁止）**

§3 的两个选项里选「不支持」：

- **泛型方法应写 `Stack<T>`**；给某个**特化**单独定义方法，Aura 没有对应语义
  （C++ 的模板特化成员 `template<> struct Stack<int>` 是另一套机制，CodeGen 也没有这条路）。
- 支持它需要 CodeGen 新增「模板方法 / 特化方法」双路径 —— 为一个没人用的形态不值。

### 5.2 🔑 关键调研：形参名从哪拿（简报 §3 的「别猜」）

三处查清（都读了源码，不是推测）：

1. **`MethodDecl::receiverType` 是裸名**：Parser `parseMethodDecl`（`DeclParser.cpp:973`）
   `decl->receiverType = (hashRecv ? "#" : "") + recvType.lexeme;`
   ⇒ **不含 `<...>`**。所以批 13 的 `recvBase = receiverType.substr(0, '<')` 其实是
   永不生效的死分支（无害，但别指望它剥实参）。
2. **实参名单独存在 `MethodDecl::receiverTypeArgs`**（`Stmt.h:673`，`vector<string>`）；
   Parser `:976-982` 只 `consume(TokType::Identifier)` 收名字。
3. **声明侧的形参表在 `Symbol::typeParams`**（`Symbol.h:50`，仅 `SymKind::TypeAlias` 填充；
   `DeclChecker.cpp:443` `fwd.typeParams = t->typeParams;`）。

⇒ 判据：**`receiverTypeArgs` 里每个名字都必须 ∈ `symtab_.lookup(recvBase)->typeParams`**。

### 5.3 判据与落点

落点同 bug-196（`DeclChecker.cpp` `buildTypeMethods`，紧跟批 13 校验、196 之后）：

```cpp
// receiverType 是裸名；实参名单独在 receiverTypeArgs（Parser 只收 Identifier）
if (!m->receiverTypeArgs.empty() && recvSym && !recvSym->typeParams.empty()) {
    std::string badArg;
    for (const auto& a : m->receiverTypeArgs) {
        bool isParam = false;
        for (const auto& tp : recvSym->typeParams)
            if (tp == a) { isParam = true; break; }
        if (!isParam) { badArg = a; break; }        // 第一个非形参名即定性
    }
    if (!badArg.empty()) {
        // 诊断里直接给出正确写法：'Stack<T>'，并点出错的实参：instantiation ('Stack<int>')
        error(*m, "method receiver must be a generic type declaration ('" + recvBase + "<"
                  + paramList + ">'), not an instantiation ('" + recvBase + "<" + badArg + ">')");
        continue;
    }
}
```

**三条设计决定（都是为了不误伤，红线 #1）**：

1. **判「形参集合」而不是判「像不像具体类型」**：`int`/`Point` 这种「具体类型」判据会误伤
   形参名叫 `Point` 的极端写法；而 `∈ typeParams` 是声明给的**事实**。
2. **形参表拿不到就放行**（`!recvSym || recvSym->typeParams.empty()`）：内置类型
   `channel<T>`（`builtins/channel.aurai:19`）的符号没有 `typeParams` ⇒ 无法判定 ⇒
   宁漏勿误报（它本来也不是 record 泛型，CodeGen 有自己的路径）。
3. **`receiverTypeArgs` 非空才判**：`fun (self Point) m()`（无尖括号）根本不进这段。

### 5.4 验收

| 项 | 修前 | 修后 |
| :-- | :-- | :-- |
| `boundary6.aura`（`fun (self Stack<int>) peekInt()`） | `aurac` **Sema 零诊断**；g++ `expected nested-name-specifier before 'int'` + `template<typename int>` | **Sema rc=1，恰好 1 条**：`method receiver must be a generic type declaration ('Stack<T>'), not an instantiation ('Stack<int>')`；**不产出 .cpp** |
| 反控：`fun (self Stack<T>) push(x: T)`（**同一文件前半**，单独抽成 `c7_stackT_only.aura`） | 合法 | **仍合法**，跑到可执行：`rc=0` 输出 `1` |
| 反控：`fun (self Box<T>) make()`（`test_codegen_b3.cpp:126`） | 合法 | 合法（`aura_tests` 全绿） |
| 反控：`fun (self Box<T>) identity()`（`test_codegen_closure.cpp:79`） | 合法 | 合法 |
| 反控：`fun (self Box<A>) makeM()`（`test_codegen_closure.cpp:115`；**该用例的声明就是 `type Box<A>`**，`A` ∈ 形参） | 合法 | 合法 |
| 反控：`fun (self Pair<A, B>)`（`example/math_utils.aura:5`） | 合法 | 合法：`aurac rc=0` + `g++ -c rc=0` |
| 反控：`fun (self channel<T>)`（`builtins/channel.aurai:19`） | 合法 | 合法（`typeParams` 空 ⇒ 放行） |
| `aura_tests` | 2096/2096/0 | **2102/2102/0** |

### 5.5 附带核实（笔记 §4 点名的两项）

- **`fun (self Stack<Array<int>>) m()`（嵌套实参）**：**Parser 阶段就报**，到不了 Sema
  （`parseMethodDecl` 只收 Identifier）。实测 `c8_nested_arg.aura` ⇒ rc=1，
  首条 `error: expected '>' after type parameters (got "<")`。
  ⚠️ 但会**连带 7 条级联噪音**（`expected ')' after receiver` / `expected member name …`），
  共 8 条。这是 Parser 错误恢复的既有问题，**不是本条范围** ⇒ 已登记 **bug-198**。
- **`fun (self Pair<A, B>) m()`（多参数）**：正常（见上表反控）。

### 5.6 遗留

1. 若将来要支持「给特化单独定义方法」，CodeGen 需区分「模板方法（`Stack<T>`）」与
   「特化方法（`Stack<int>`）」两条路径 —— 本批按 A 路线绕开。
2. 嵌套实参的 Parser 级联错误 → **bug-198**（独立缺陷）。

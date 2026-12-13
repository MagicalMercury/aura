---
type: bug_report
module: src/Sema（是否应放行）+ src/CodeGen（省略 receiver 泛型实参的 C++ 生成）
sub_module: 泛型类型的方法**省略** receiver 泛型实参（`fun (self Pair) m()` 而 `type Pair<A,B>`）⇒ 生成无模板实参的 `Pair::m()`
status:
  - fixed
severity:
  - low
discover_date: 2026-12-13
discovered_by: 批 16（bug-198）写「合法 receiver 形态」反控探针时撞见
fixed_date: 2026-12-13
fixed_by: 批 17（Sema 收紧 + 引导写全实参）
related_issues:
  - bug-197（同族但不同形态：那条是「**给错的**具体实参」（`Stack<int>`），本条是「**完全省略**实参」）
  - bug-196（同族：接口作 receiver）
tags:
  - sema
  - codegen
  - generic
  - receiver
---

# [x] bug-199 —— 省略 receiver 泛型实参：Sema 放行，CodeGen 生成缺模板实参的 `Pair::m()`

> **一句话摘要**：`type Pair<A, B> = {...}` 之后写 `fun (self Pair) plain() -> int { ... }`
> （**没写** `<A, B>`）⇒ Sema 零诊断，`aurac rc=0` 并产出 .cpp，
> **g++ 才炸** `'template<class A, class B> struct Pair' used without template arguments`（13+ 条）。

## 1. 现象（实测，2026-12-13）

```aura
// scripts/_tmp/b16/n7_omitted_receiver_args.aura
type Pair<A, B> = { first: A, second: B }

fun (self Pair) plain() -> int { return 4 }

fun main(io: Io) {
    let p: Pair<int, string> = { first = 1, second = "s" }
    io.println(str(p.plain()))
}
```

`aurac` ⇒ **rc=0**（Sema 零诊断，产出 .cpp）；`g++` 报：

```
n7_omitted_receiver_args.cpp:92:9: error: 'template<class A, class B> struct Pair'
                                       used without template arguments
:94:27: error: template argument 1 is invalid
:94:42: error: invalid use of 'this' in non-member function
:124:5: error: missing template argument list after 'Pair'; for deduction,
                template placeholder must be followed by a simple declarator-id
:126:25: error: '__mat_recv' was not declared in this scope
...
```

## 2. 根因

- **Sema 侧**：批 15（bug-196/197）的 receiver 收紧只覆盖了
  ① 接口作 receiver、② `receiverTypeArgs` **非空**但含非形参名。
  `receiverTypeArgs.empty()`（完全没写尖括号）**不在任何判据里** ⇒ 放行。
- **CodeGen 侧**：接收者名按 `receiverType`（裸名 `Pair`）字面拼进 C++，
  模板头只从 `receiverTypeArgs` 生成 ⇒ 空 ⇒ 生成 `Pair::plain()`（无 `<A, B>`）。

## 3. 为什么单测没发现

单测 `compileSource`（`test/framework/test_helpers.h:117`）**只生成 C++ 文本、不调 g++**
⇒ 这类「产物本身坏」的缺陷在 `aura_tests` 里永远绿。
（这正是 Lead 反复强调「判据必须跑到 g++ 链接完成」的第三个实例：bug-196、bug-197、本条。）

既有测试里的 `fun (self Box)`（`test_codegen_closure.cpp:358/487/517/568`）**都是合法的** ——
它们的声明是 `type Box = { value: int }`（**非泛型**），不是本条形态。

## 4. 修法方向（建议路线 A：Sema 收紧，与 bug-196/197 同族）

判据：**`receiverTypeArgs.empty()` 且 `recvSym->typeParams` 非空** ⇒ 报错。

```cpp
// DeclChecker.cpp buildTypeMethods，bug-197 判据之后
if (m->receiverTypeArgs.empty() && recvSym && !recvSym->typeParams.empty()) {
    error(*m, "method receiver on generic type '" + recvBase
              + "' must supply its type parameters (e.g. '" + recvBase + "<"
              + paramList + ">')");
    continue;
}
```

文案要给出正确写法（同 bug-198 的价值取向：用户 99% 只是漏写了尖括号）。

⚠️ 反控面（都必须仍通过）：
- `fun (self Box)` + `type Box`（**非泛型**）—— 既有 4 处单测依赖，`typeParams` 空 ⇒ 不报；
- `fun (self channel<T>)`（`builtins/channel.aurai:19`，符号无 `typeParams`）⇒ 不报；
- `fun (self #Command)`（编译期方法，`isComptimeMethod` 提前 continue）⇒ 不报。

报告/笔记里还要确认：**同一 receiver 的 `Pair<A,B>` 与 `Pair` 两个方法是否应视为「同一 receiver」**
（若收紧，`fun (self Pair)` 被拒后这个问题自然消失）。

## 5. 备注

- 发现场景：批 16 写「合法 receiver 形态」反控探针（`scripts/_tmp/b16/n6_legal_forms.aura`）时，
  第一版误写成 `fun (self Pair) plain()` 配泛型 `Pair<A,B>` ⇒ g++ 炸 ⇒ 最小复现后登记本条。
- **不是** bug-198 的回归：修前修后 `aurac` 都 rc=0（本条是既有缺陷）。
- 优先级低：实践中该写 `Pair<A, B>`，写全几乎必然；但它是「静默产出坏 C++」，与 bug-196/197 同罪。

---

## 6. 修复记录（2026-12-13，批 17）

### 6.1 路线与落点

按 §4 建议的**路线 A（Sema 收紧）**。落点仍在 `buildTypeMethods`
（`src/Sema/Checker/DeclChecker.cpp`），插在批 15 的 196 与 197 判据**之间**。

### 6.2 判定顺序（写死，三条互不吞并、各报一条）

```cpp
// ① 196（批 15）：接口作 receiver —— 优先
if ((recvSym && recvSym->kind == SymKind::Interface) || recvBuiltinIface) { ... continue; }
// ② 199（本批）：泛型类型 + 实参**一个都没写**
if (m->receiverTypeArgs.empty() && recvSym && !recvSym->typeParams.empty()) {
    std::string paramList;   // "A, B"
    ...
    error(*m, "method receiver '" + recvBase + "' is generic; specify its type "
              "parameters explicitly (e.g. 'fun (self " + recvBase + "<" + paramList + ">) ...')");
    continue;
}
// ③ 197（批 15）：实参**非空**但含非形参名
if (!m->receiverTypeArgs.empty() && recvSym && !recvSym->typeParams.empty()) { ... }
```

**为什么这个顺序不可能出错**：三个条件互斥 ——
① 看 `recvSym->kind`、② 要求 `receiverTypeArgs.empty()`、③ 要求 `!empty()`。
②③ 天然互斥；① 若命中则前两条都到不了。实测 `InterfaceReceiverTakesPrecedenceOverOmittedArgs`
（`interface Cmp<T>` + `fun (self Cmp) m()`）⇒ **只报 196 一条**。

### 6.3 三条不误伤的设计（延续批 15 铁律）

1. **`recvSym->typeParams` 非空才判** —— 形参表拿不到（内置 `channel<T>` 之类）⇒ 保守放行；
2. **非泛型类型不判** —— `fun (self Point)` 的 `Point` 无 `typeParams` ⇒ 放行
   （单测 `MethodOnNonGenericReceiverOmittedArgsStillOk` 锁死）；
3. **文案给出正确写法** —— 复用 `typeParams` 拼出 `fun (self Pair<A, B>) ...`，
   与 bug-198 的取向一致（用户 99% 只是漏了尖括号）。

### 6.4 验收

| 项 | 修前 | 修后 |
| :-- | :-- | :-- |
| `scripts/_tmp/b16/n7_omitted_receiver_args.aura` | `aurac rc=0`（假绿，Sema 零诊断）→ 产出 .cpp → g++ 13+ 条 | **Sema rc=1，恰好 1 条**；`cpp=False`、`exe=False`（CodeGen 前停下，g++ 不调用） |
| 反控 `fun (self Point)`（非泛型省略） | rc=0 输出 `7` | **rc=0 输出 `7`** |
| 反控 `fun (self Pair<A, B>)` / `Box<T>` | rc=0 输出 `10` | **rc=0 输出 `10`** |
| 顺序锁 `interface Cmp<T>` + `fun (self Cmp)` | — | **只报 1 条 196** |
| `aura_tests` | 2106/2106/0 | **2111/2111/0**（新增 5 条：199 三条 + 200 两条） |

⚠️ **本次判据用「带 `-o` 跑到链接 + 实跑」**：`aurac <src> --cpp X.cpp -o X.exe`
（不带 `-o` 只生成 C++、不调 g++ ⇒ 会得到假 rc=0，见 §5 的教训与 bug-200 §5）。

### 6.5 遗留

1. 诊断只指出「该写全实参」，不区分「漏写」与「有意省略」—— Aura 里后者无语义，无需区分。
2. 泛型 receiver + **泛型接口**（`impl Cmp<T>`）仍由既有 v1 限制诊断拦
   （`generic type 'Box' cannot implement interface in v1`），与本条正交。

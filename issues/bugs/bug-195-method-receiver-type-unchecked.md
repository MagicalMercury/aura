---
type: bug_report
module: src/Sema（方法声明的 receiverType 解析）
sub_module: `fun (self X) m()` 的 X 不存在时静默放行 ⇒ 漏到 CodeGen 产出未声明类型
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 批 12（bug-194）构造 alias 版探针时实测发现
related_issues:
  - bug-194（本条的**发现场景**：alias 导入下裸名不可见，而 receiver 语法又不接受限定名，
    于是「给不存在的类型加方法」这条本不该编译的写法溜到了 CodeGen）
tags:
  - sema
  - diagnostic
  - method
  - receiver
---

# [ ] bug-195 —— 方法声明的 `receiverType` 不校验类型存在性

> **一句话摘要**：`fun (self 不存在的类型) m() { ... }` 在 Sema 阶段**零诊断**，
> 一路生成 C++ 未声明类型，g++ 抛一堆 `'X' does not name a type`。

## 1. 现象（批 12 实测）

`alias` 导入下裸名不可见（`fun peek(p: Pair)` 报 `error: undefined type 'Pair'`），
但**方法声明的 receiver 位**却是另一套逻辑：

```aura
import "xlib.aura" as xl

fun (self Pair) dup() -> int { return 2 }        // ← Pair 在此作用域**不存在**

fun main(io: Io) throws {
    let p: xl.Pair = { a = 1 }
    io.println(str(p.dup()))
}
```

- `aurac` **放行**（Sema 零诊断）；
- g++ 才炸，且错误完全指不到病因：
  ```
  amain.aura.cpp:37: error: '__mat_recv' was not declared in this scope
  amain.aura.cpp:38: error: template argument 1 is invalid
  amain.aura.cpp:40: error: 'Pair' does not name a type
  amain.aura.cpp:40: error: 'struct ...::__mv_0' has no member named 'cap_recv'
  ```

同一形态在**无 import** 的模块里也能复现（`type P` 从未声明，却写 `fun (self P) m()`）。

## 2. 根因（待确认的两条路径）

方法声明走的是与普通类型标注**不同**的解析路径：

| 环节 | 行为 |
| :-- | :-- |
| `DeclChecker.cpp` 的 `MethodDecl` 分支（`declareDecl`） | `sym.kind = SymKind::Method`、`sym.name = m->name`（裸名）、`defineGlobal` —— **不 resolve / 不校验 `m->receiverType`** |
| `buildTypeMethods`（第一遍末尾） | `recordTypeKey(m->receiverType)` 用 `symtab_.lookup(receiverType)`；找不到返回 `""` ⇒ `if (key.empty()) continue;` **静默跳过** |
| `CodeGen` | `mapType` 把 `receiverType` 字面拼进 C++ ⇒ 产出未限定/未声明的类型 |

⇒ **没有任何一层报「receiver 类型不存在」**。

## 3. 为什么本批（bug-194）没修

判据面比表面宽，直接「`recordTypeKey` 返回空就报错」会**大面积误伤**：

1. **泛型 receiver**（`fun (self Stack<T>) push(...)`）：`symtab_.lookup("Stack<T>")` 天然失败
   ⇒ `recordTypeKey` 返回空，但这是**合法**写法（现状靠 `continue` 跳过）；
2. **接口 receiver / 内置接口**（`fun (self Stringer impl ...)` 之类形态）也要特判；
3. **跨模块 receiver**（无 alias 时裸名可见、有 alias 时不可见）判据不同；
4. 泛型实例化 receiver（`Stack<int>`）同理。

⇒ 正确判据需要「剥掉类型实参后看基础名是否存在」+ 区分「非 record/enum 接收者」，
是一个独立的中等工程，不适合塞进批 12（批 12 的红线 8 也限定只动查重表）。

## 4. 修法方向（未实施）

在**第一遍末尾**（所有类型已声明，`recordTypeKey` 安全）为 `receiverType` 增加一条
「基础名可解析」校验，例如：

```cpp
// buildTypeMethods / 新增的 verifyMethodReceivers 里
std::string base = stripTypeArgs(m->receiverType);         // "Stack<T>" → "Stack"
if (symtab_.lookup(base) == nullptr && !isBuiltinIface(base)) {
    error(*m, "unknown receiver type '" + m->receiverType
              + "' in method declaration; declare the type or fix the import");
}
```

**必须实测的边界**（每条都要正控 + 反控）：
- `fun (self Stack<T>) push`（泛型 receiver）**不该报**；
- `fun (self Point) m`（跨模块无 alias）**不该报**；
- `fun (self Pair) m`（alias 下裸名不可见）**该报**——但要注意这会让 §1 的形态变成
  「receiver 不存在」而不是「重名」，与 bug-194 的诊断正交；
- 内置接口 receiver（若语法允许）**不该报**。

## 5. 验收标准（待实施时）

| 探针 | 期望 |
| :-- | :-- |
| `fun (self NoSuchType) m()` | Sema 报 `unknown receiver type ...`，不再漏到 g++ |
| `fun (self Stack<T>) push` | 不报（泛型 receiver 合法） |
| 跨模块无 alias 的 `fun (self Pair) m` | 不报 |
| `aura_tests` | 全绿（存量泛型/接口方法用例是主要反控面） |

## 6. 备注

- 本条与 bug-194 **正交**：194 是「同一个真实 receiver 上两个同名方法」，本条是「receiver 根本不存在」。
- 修本条之后，bug-194 §7.4 的 alias 探针仍不可构造，但失败点会从「g++ 未声明类型」
  前移到「receiver 不存在」，错误信息清晰得多。

---
type: bug_report
module: src/CodeGen（方法接收者名限定）+ src/Sema（是否应放行）
sub_module: 内置接口作方法 receiver ⇒ Sema 放行 + CodeGen 生成未限定的 `Stringer::m()`
status:
  - fixed
severity:
  - low
discover_date: 2026-12-13
discovered_by: 批 13（bug-195）Lead 独立复验时自写反控探针撞见
fixed_date: 2026-12-13
fixed_by: 批 15（路线 A：Sema 禁止 + 精确诊断）
related_issues:
  - bug-195（本条的**发现场景**：批 13 加了「内置接口兜底放行」，但没说清「放行之后应该生成什么」）
  - bug-192/193（接口视图相关，但本条是「接口作接收者」的另一种形态）
tags:
  - codegen
  - interface
  - receiver
---

# [x] bug-196 —— 内置接口作方法 receiver：Sema 放行，CodeGen 生成未限定类型名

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

---

## 7. 修复记录（2026-12-13，批 15）

### 7.1 路线选择：**A（Sema 禁止 + 精确诊断）**

理由（与简报 §2 一致）：

- **接口是抽象类型**，其默认方法体必须写在 `interface { ... }` **内部**
  （`builtins/interfaces.aurai:18-23` 的 `equal/ne/less/…` 就是这种写法）。
  「外部给接口定义实例方法」等于承认「接口有一等实现」——Aura 没有这个语义。
- 路线 B（CodeGen 给内置接口加 `aura_rt::` 限定 + 按值视图处理）不仅工作量大，
  还要先回答上面那个语义问题（答案是「不该支持」）⇒ 不做。

### 7.2 §2.1 全仓扫描结果（**无既有合法用例依赖**）

扫描脚本：`scripts/_tmp/b15/scan2.py`（结果留档于 `scripts/_tmp/b15/`）。

**关键方法**：不能按「全局接口名集合 ∩ receiver 名」判 —— 不同测试用例复用同名
（`P`/`Box` 在不同 TEST 里既可为 record 也可为 interface）。改为**按片段粒度**判归属：
`.cpp` 按 `^TEST(` 切块、`.aura`/`.aurai` 整文件，片段内分别收集 `type X` 与
`interface X`，只有「片段内是接口**且不是** type」才算命中（同名歧义 = 0 例）。

| 形态 | 命中 | 位置 |
| :-- | :-: | :-- |
| `fun (self <接口名>)`（裸名、无 impl、无尖括号） | **2** | `scripts/_tmp/b13/boundary5.aura`、`scripts/_tmp/b13/recv_builtin_iface.aura` —— **都是批 13 的探针** |
| `fun (self <接口名> impl J)` | **0** | — |
| 名字歧义（片段内 type/interface 同名） | **0** | — |

扫描覆盖 `test/`（含全部内联 Aura 字符串）、`example/`（含 `used/` 与 `_repro/`）、
`builtins/`、`scripts/`（全部探针），共 5297 个文件。

⚠️ 重点排除的误判面（都已核实**不会**被误伤）：
- `fun (self Path impl Stringer)`（`builtins/path.aurai:22`）—— receiver 是 **record `Path`**
  （`:10` 的 `type Path`），不是接口 ⇒ Symbol kind = TypeAlias ⇒ 放行。
- `fun (self P impl Stringer)` / `fun (self Thing impl Stringer)` 同理。
- 扫描器把这些算进「(C) 接口 + impl」时为 0，因为 `P`/`Path` 在片段内是 `type` 而非 `interface`。

### 7.3 判据与落点

落点：`src/Sema/Checker/DeclChecker.cpp` 的 `buildTypeMethods`，
**紧跟批 13 的 receiver 存在性校验之后、`recordTypeKey` / 重名检查之前**。

```cpp
const Symbol* recvSym = symtab_.lookup(recvBase);
// 用户接口看 SymKind；内置接口（Stringer/Comparable/Iterator）不在 symtab_，
// 由批 13 那个兜底循环的 recvBuiltinIface 标记（顺带避免重复遍历 BuiltinRegistry）
if ((recvSym && recvSym->kind == SymKind::Interface) || recvBuiltinIface) {
    error(*m, "cannot define a method on interface '" + recvBase
              + "'; declare it inside the interface as a default method instead");
    continue;
}
```

- **顺序为什么必须在这儿**：`continue` ⇒ 一条源码只报最贴切的一条
  （不与 `duplicate method`、也不与下面的 bug-197 诊断叠加）。
- `recvBuiltinIface` 是批 13 那个兜底循环里**新加的一个 bool**（原来只置 `recvKnown`）——
  没有第二遍遍历 `BuiltinRegistry`，也没造第二个判据源。

### 7.4 验收

| 项 | 修前 | 修后 |
| :-- | :-- | :-- |
| `boundary5.aura`（`fun (self Stringer) describe()`） | `aurac` **Sema 零诊断**；g++ 报 `'Stringer' has not been declared` 等 3 条 | **Sema rc=1，恰好 1 条**：`cannot define a method on interface 'Stringer'; declare it inside the interface as a default method instead`；**不产出 .cpp**（`cpp produced: False`）⇒ 没有任何 g++ 错误 |
| `c9_builtin_generic_iface`（`fun (self Comparable<int>)`） | — | 1 条 196 诊断（**不是** 197 的实例化诊断 —— 两者同现时 196 优先，符合「各报一条」） |
| 反控：`fun (self Path impl Stringer)`（`builtins/path.aurai:22`） | 通过 | 通过（`u_l1_view_param` ⇒ 105、`b171_iface_direct` ⇒ 11、`u_l1_builtin_iface` ⇒ 5） |
| 反控：`fun (self Thing impl Stringer)` | 通过 | 通过（单测 `MethodOnRecordImplBuiltinInterfaceStillOk`） |
| `aura_tests` | 2096/2096/0 | **2102/2102/0**（新增 6 条，其中 4 条是 196/197 的正反控） |

### 7.5 遗留

1. **CodeGen 侧仍没有「内置接口 ⇒ `aura_rt::` 限定」的能力**。本批按路线 A 绕开了它；
   若将来有人要走路线 B，那条限定缺失仍是必须补的第一件事（`mapType` 对
   `receiverType` 是字面拼接）。
2. 接口声明**内部**的默认方法体是另一条完全独立的路径（`parseInterfaceMethodSig`），
   本批未触碰。
3. 与 bug-194（跨模块方法重名）互不影响：那条在 `recordTypeKey` 之后，本条在之前。

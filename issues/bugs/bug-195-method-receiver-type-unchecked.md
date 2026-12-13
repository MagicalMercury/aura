---
type: bug_report
module: src/Sema（方法声明的 receiverType 解析）
sub_module: `fun (self X) m()` 的 X 不存在时静默放行 ⇒ 漏到 CodeGen 产出未声明类型
status:
  - fixed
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

# [x] bug-195 —— 方法声明的 `receiverType` 不校验类型存在性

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

## 7. 修复记录（批 13，2026-12-13）

### 7.1 改动（一处代码 + 两条单测）

| 文件:行 | 内容 |
| :-- | :-- |
| `src/Sema/Checker/DeclChecker.cpp`（`buildTypeMethods` 的 `MethodDecl` 分支，`recordTypeKey` **之前**） | 新增 receiver 存在性校验：剥类型实参取基础名 → `symtab_.lookup(base)` → 兜底查 `BuiltinRegistry::get().auraiInterfaces()` → 都不中则 `error(*m, "unknown receiver type '...' ...")` 并 `continue` |
| `test/sema/test_sema_functions.cpp`（文末） | 新增 `SemaFunctions.MethodUnknownReceiverTypeRejected`（正控）+ `MethodGenericReceiverBaseResolved`（泛型反控） |

`aura_tests` 基线 **2089 → 2091**。

### 7.2 判据最终形态（三条放行面）

```cpp
const std::string recvBase = [&m] {
    const auto lt = m->receiverType.find('<');
    return lt == std::string::npos ? m->receiverType : m->receiverType.substr(0, lt);
}();
bool recvKnown = !recvBase.empty() && symtab_.lookup(recvBase) != nullptr;
if (!recvKnown) {                                  // ② 内置接口不是 symtab_ 符号
    for (auto& bi : BuiltinRegistry::get().auraiInterfaces())
        if (bi->name == recvBase) { recvKnown = true; break; }
}
if (!recvKnown) {
    error(*m, "unknown receiver type '" + m->receiverType
              + "' in method declaration; declare the type or fix the import");
    continue;                                      // 不进 typeMethods_、不报重名
}
```

**`stripTypeArgs` 的等价写法**：不走额外工具，直接 `find('<')` 截断（`"Box<T>"` → `"Box"`、
`"Stack<Array<int>>"` → `"Stack"`）—— 因为「方法 receiver 是否带类型实参」只需**第一个 `<`**。

### 7.3 §3 六类边界逐条实测

| # | 形态 | 期望 | 实测 |
| :-: | :-- | :-- | :-- |
| 1 | `fun (self NoSuchType) m()` | 报 | ✅ `error: unknown receiver type 'NoSuchType' in method declaration; declare the type or fix the import`（**1 条**，rc=1） |
| 2 | `fun (self Box<T>) make()` 等四条泛型反控面 | 不报 | ✅ `aura_tests` **2091/2091/0**（含 `test_codegen_b3.cpp:126`、`test_codegen_closure.cpp:79/:115`、`example/math_utils.aura:5`）；另加 Sema 层显式反控 `MethodGenericReceiverBaseResolved` |
| 3 | 跨模块**无 alias** 的 `fun (self Pair) m` | 不报 | ✅ `scripts/_tmp/b11v/l3/xmain.aura` 仍报 **1 条 `duplicate method 'dup'`**（说明 receiver 校验放行了它，走到查重） |
| 4 | 跨模块**有 alias** 的 `fun (self Pair) m`（裸名不可见） | 报 | ✅ `error: unknown receiver type 'Pair' ...`（rc=1，**不再**产出坏 C++） |
| 5 | 内置接口 receiver `fun (self Stringer) describe()` | 不报 | ✅ rc=0 —— **这条证明了 ② 内置接口兜底分支是必需的**（`Stringer` 不在 `symtab_`） |
| 6 | 泛型实例化 receiver `fun (self Stack<int>) peekInt()` | 不报（基础名存在） | ✅ rc=0（base `Stack` 命中；注意 `recordTypeKey("Stack<int>")` 整串仍失败 ⇒ 该方法不进 `typeMethods_`，属**既有**行为，本条未改） |

**边界 3/4 的反向性已验证**：同一个 `Pair`，无 alias ⇒ 可见（不报、继续报 duplicate）；
有 alias ⇒ 不可见（报 unknown receiver）。判据走的是 `symtab_.lookup` 的**真实可见性**，
不是「模块里是否存在同名类型」的静态判断。

### 7.4 验收（其余）

| 项 | 结果 |
| :-- | :-- |
| `u_t4_same_receiver_dup` / `u_t4_same_receiver_overload` | ✅ 分别 1 条 / 2 条，与批 8 逐字一致 |
| `u_t4_diff_receiver` | ✅ `1` / `2` |
| `u_l1_view_param` / `b171_iface_direct` / `u_l1_builtin_iface` / `ct181_gb_any_param_list` | ✅ `105` / `11` / `5` / `21` |
| `ct_s_main` / 跨模块 `xm` | ✅ `9` / `114` |
| `used 1..6` | ✅ ok=6 bad=0 |
| md5 | ✅ **17 pass / 5 漂移**，5 条 `got` 与批 10/11/12 **逐字相同** ⇒ 零新增漂移（纯 Sema 诊断） |
| `example/test.aura` md5 | ✅ `5f1760a5a360f4139d176434775abddd` |
| 红线 1（只动 Sema） | ✅ `git diff src/CodeGen/` 为空 |

### 7.5 与笔记 §4/§5 的偏差

| 笔记原文 | 实际 |
| :-- | :-- |
| §4「修法方向」的伪代码 `stripTypeArgs(m->receiverType)` | 用 `find('<')` 截断等价实现（无现成 `stripTypeArgs`，也不值得为此造一个工具函数） |
| §4 只写了「`!isBuiltinIface(base)`」 | 实现里落实为「遍历 `BuiltinRegistry::get().auraiInterfaces()` 比对名字」—— 边界 5 实测证明这一步**必需** |
| §5 验收表未含「泛型实例化 receiver」 | 补测（边界 6）⇒ 不报，符合「基础名存在」预期 |
| §5 未提单测 | **新增 2 条**（正控 + 泛型反控），基线 2089 → 2091 |

### 7.6 遗留

1. **`consume` 面未变**：`recordTypeKey()` 仍对 `Stack<int>` 这类**泛型实例化** receiver 返回
   空 ⇒ 该方法不进 `typeMethods_`（接口结构匹配看不到它）。这是**既有**行为，本条只加
   「存在性」校验，未改查重/匹配口径。
2. 诊断文案是英文（与项目其它 Sema 诊断一致），未附「候选类型名」提示 —— 如果需要
   「did you mean 'Pair'?」的相似名建议，属独立增强。
3. alias 导入下**仍无法**给导入类型声明方法（bug-194 §7.4 的语言边界），本条的收益是
   「报得清楚」而不是「让它能写」。

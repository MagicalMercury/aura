---
type: bug_report
module: src/Sema（作用域声明注册）
sub_module: 同作用域重复声明被静默放行
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 批 4 子 Agent 复核发现 + 业主裁定(a)（2026-12-13）
related_issues:
  - bug-177（同族：引述展开绕过同一检查 —— 本修复把它的 `fromQuote` 特例也一并简化掉）
tags:
  - sema
  - scope
  - shadowing
---

# [x] bug-182 —— 同作用域重复声明静默放行 ⇒ 生成坏 C++

> **一句话摘要**：`Scope::define` 对重名返回 `false`，但**所有调用方都忽略返回值**
> ⇒ `let y = 1; let y = 2` 一路溜到 g++（`redeclaration of 'int32_t y'`）。
> 业主 2026-12-13 裁定 (a)：**同作用域重声明直接报错**（跨作用域遮蔽仍允许）。

## 1. 根因

`src/Sema/SymbolTable.cpp:9` 的 `Scope::define` **只看当前这一层**：同层已有同名 ⇒
返回 `false`（函数/方法同种类也返回 false）。但：

- `checkLetDecl` 的占位注册、`checkConstDecl` 的主/解构注册、
  `DeclChecker` 的 `FunDecl`/`MethodDecl` `defineGlobal` —— **全部忽略返回值**。

于是 Sema 从不报同层重复，CodeGen 照实发射两条同名声明 ⇒ g++ 报错。

## 2. 裁定与实现

业主裁定：**「允许跨作用域变量遮蔽，禁止同作用域重复声明」**。
判据 = **是否在同一个 `Scope` 对象里**（不是「整条作用域链查重」——那会误杀嵌套遮蔽）。

改动（去掉 bug-177 的 `fromQuote` 特例，统一按作用域判）：

| 文件:行 | 内容 |
| :-- | :-- |
| `src/Sema/Checker/StmtChecker.cpp:161` | `checkLetDecl` 解构绑定：`if (!define(...)) error("duplicate declaration of '<n>' in the same scope; rename one of them")` |
| `src/Sema/Checker/StmtChecker.cpp:186` | `checkLetDecl` 占位注册：同上（同层重声明） |
| `src/Sema/Checker/StmtChecker.cpp:322` | `checkConstDecl` 解构绑定：同上 |
| `src/Sema/Checker/StmtChecker.cpp:405` | `checkConstDecl` 主注册：同上 |
| `src/Sema/Checker/DeclChecker.cpp:513` | `FunDecl` 的 `defineGlobal`：`duplicate function '<n>' in the same module; rename one of them` |

**刻意不做的**：
- **方法**（`MethodDecl`）：符号以**裸名**登记、不同 receiver 的同名方法合法
  （`Scope::define` 对同种类直接 false）⇒ 加查重会误杀；需要先按 `Receiver.method` 建键。
- `importExports` 的 `defineGlobal`（跨模块导入重名）：与本地声明冲突的语义是「先到先得」，
  另案评估。

## 3. 作用域矩阵实测（**按 Lead 要求单列**）

判据来源：`checkFunBody`（`BodyChecker.cpp:97`）`enterScope(Function)` 后注册形参；
`checkBlock`（`StmtChecker.cpp:88`）每次**自己再 `enterScope()`** ⇒
**形参与函数体局部变量在不同 Scope**；`for`/`if`/`while` 体同样各走 `checkBlock` 的
新 Scope；两个并列 `if` 是**兄弟 Scope**。

| # | 探针（源码要点） | 修前 | 修后 | 判据 |
| :-: | :-- | :-- | :-- | :-- |
| 1 | `ct182_same_scope.aura`：`{ let x = 1; let x = 2 }` | g++ `redeclaration of 'int32_t x'` | ✅ aurac：`error: duplicate declaration of 'x' in the same scope; rename one of them` | 同一 `Scope` ⇒ 报错 |
| 2 | `ct182_nested_shadow.aura`：`let x = 1; if true { let x = "s"; print(x) } print(x)` | g++ `request for member 'get' in 'x', which is of non-class type 'int32_t'` | ❌ **仍红**（Sema 已放行；CodeGen 输出同名变量） | 内层 `checkBlock` 新 Scope ⇒ **Sema 允许**（符合裁定）；**CodeGen 缺名字 mangling**（见 §5-1） |
| 3 | `ct182_sibling.aura`：两个并列 `if` 各 `let x` | 通过（`1`/`2`） | ✅ 通过（`1`/`2`） | 兄弟 Scope ⇒ 允许 |
| 4 | `ct182_param_vs_let.aura`：`fun f(x: int) { let x = 1 }` | g++ `declaration of 'int32_t x' shadows a parameter`（**g++ 16 对 -w 也按 error 处理**） | ❌ **仍红**（Sema 放行） | 形参在 Function Scope、函数体 let 在 Block Scope ⇒ **嵌套 ⇒ 允许**（符合裁定）；CodeGen 输出 `int32_t f(int32_t x){ int32_t x = 1; }` |
| 5 | `ct182_for_var.aura`：`for i in range(0,3) { let i = 5; print(i) }` | g++ `redeclaration of 'int32_t i'` | ❌ **仍红**（Sema 放行） | 循环体走 `checkBlock` 新 Scope ⇒ **嵌套 ⇒ 允许**；CodeGen 同层输出 |
| 6 | `ct177_d_for_ok.aura`：`#Q` 在 for 体内展开 | 通过（`3`） | ✅ 通过（`3`） | 嵌套 Scope（每轮新块）⇒ 不误杀 |
| 7 | `ct177_e_plain_dup.aura`（用户手写同层 `let y` ×2） | g++ | ✅ aurac 报错（**新能力**） | 同 Scope ⇒ 报错 |
| 8 | `ct177_f_plain_dupfun.aura`（两个 `fun g`） | g++ | ✅ aurac：`duplicate function 'g' in the same module; rename one of them` | 同 Scope ⇒ 报错 |

**结论（用代码事实说话）**：
- `#1/#3/#6/#7/#8` 完全符合裁定；
- `#4/#5` 是**嵌套作用域**（Sema 正确放行），失败来自 **CodeGen 把同名变量发射到同一层**；
- `#2` 同属 CodeGen 名字冲突（`gcRootTypes_` 按名映射，内外层同名互相覆盖）。

## 4. 测试重写（未注释、未删除）

`test/sema/test_sema_types.cpp:53`：

```cpp
// 旧
TEST(SemaTypes, ShadowingAllowed) {
    // 同作用域重声明与嵌套遮蔽均允许（无错误）
    analyzeSource("fun main(io: Io) { let x = 1; let x = \"s\"; io.println(x) }", diag);
    EXPECT_FALSE(diag.hasErrors());
}
// 新
TEST(SemaTypes, SameScopeRedeclRejected) {
    // bug-182（业主 2026-12-13 裁定 (a)）：**同作用域**重复声明 ⇒ 编译期报错。
    analyzeSource("fun main(io: Io) { let x = 1; let x = \"s\"; io.println(x) }", diag);
    EXPECT_TRUE(diag.hasErrors());
    EXPECT_TRUE(hasErrorContaining(diag, "duplicate declaration of 'x'"));
}
```

`SemaTypes.NestedScopeShadow`（`let x = 1; if true { let x = "s" }`）**未改动，仍绿**。

## 5. 遗留

1. **CodeGen 不支持同名变量的作用域区分**（本条最重要的遗留）：
   `let x = 1; if true { let x = "s" }` 生成 `int32_t x` + `GcString* x`（同名），
   `gcRootTypes_` 等按**名字**映射 ⇒ 内层遮蔽既可能编不过、也可能用错类型。
   要支持裁定里的「允许跨作用域遮蔽」，CodeGen 需要按**符号身份**做名字 mangling
   （如内层 `x` → `x_1`）—— 这是独立的中等工程，不在本批。
2. ~~方法位同层重声明未检查（需按 `Receiver.method` 建键）。~~ ⇒ **批 8 T4（L3）已补上**，见 §6。
3. `importExports` 的跨模块重名仍是「先到先得」。

## 6. 批 8（L3）后续：方法位同层重声明已补上

§2 末尾「刻意不做的」里第 1 条（方法位跳过）在批 8 被补上。**未改 `Scope` 的键**，
而是另起一张旁路表 —— 改键会波及裸名 lookup / 方法值 / 反射 / CodeGen 的 `recordMethods_`。

### 6.1 施工前三问复核（业主强制）

| # | 问题 | 答案（代码/实测） |
| :-: | :-- | :-- |
| 1 | 方法符号是否按裸名登记在同一个 `Scope`？ | **是**。`DeclChecker.cpp` 的 `MethodDecl` 分支：`sym.name = m->name`（裸名），`symtab_.defineGlobal(...)`（第 1 遍末尾），返回的 `Symbol&` 指向全局 Scope。 |
| 2 | 同一 receiver 重复方法当前行为？ | `aurac` **放行**（Sema 静默），g++ 炸：`'int32_t P::m()' cannot be overloaded with 'int32_t P::m()'` + `redefinition of 'int32_t P::m()'`（探针 `u_t4_same_receiver_dup`）。 |
| 3 | `Scope::define` 对方法返回什么？ | **`false` 且不覆盖**：`SymbolTable.cpp:11-16`，`sym.kind` 为 `Function`/`Method` 且同层已有**同种类**同名 ⇒ `return false`。而 `MethodDecl` 分支**忽略返回值** ⇒ 第二个方法既不登记、也不报错。 |

**额外实测（决定判据粒度）**：

| 形态 | 探针 | 结果 |
| :-- | :-- | :-- |
| 同 receiver、同名、**参数不同**（疑似重载） | `u_t4_same_receiver_overload` | ❌ 不合法：方法表只保留第一个，`p.m(10)` 报 `method 'm' expects 0 arguments, got 1` ⇒ **Aura 方法不支持重载** ⇒ 判据不做签名区分 |
| 不同 receiver 同名 | `u_t4_diff_receiver` | ✅ 合法（`1` / `2`）⇒ 判据**必须**按 receiver 分隔 |

### 6.2 改动

| 文件:行 | 内容 |
| :-- | :-- |
| `src/Sema/SemAnalyzer.h`（`importedMethods_` 之后） | 新增 `std::map<std::string, std::set<std::string>> recordMethodNames_;`（receiver **规范名** → 已声明方法名集），附完整「为何不碰 Scope 键」注释 |
| `src/Sema/Checker/DeclChecker.cpp`（`buildTypeMethods`） | `recordMethodNames_.clear();` 与 `typeMethods_.clear()` 同处（同生命周期）；循环内 `key` 求得后 `if (!recordMethodNames_[key].insert(m->name).second) error(...)` |

**落点为什么选 `buildTypeMethods` 而不是 `declareDecl`**：它跑在**第 1 遍末尾**，
所有类型都已声明 ⇒ `recordTypeKey(m->receiverType)` 一定能拿到规范名；
`declareDecl` 是第一遍中途逐个走的，那时本文件后面的类型可能还没占位。
此外它与 `typeMethods_` 共享 clear 时机（每模块一遍），跨模块不会串味。

诊断文案：`duplicate method 'm' on type 'P'; a record can declare a method name only once (methods do not support overloading)`。

### 6.3 验收（实测）

| 探针 | 期望 | 实际 |
| :-- | :-- | :-- |
| `u_t4_same_receiver_dup`（同 receiver 同签名 ×2） | 编译期诊断 | ✅ `duplicate method 'm' on type 'P'; ...` |
| `u_t4_diff_receiver`（P.m + Q.m） | 保持合法 | ✅ `1` / `2` |
| `u_t4_same_receiver_overload`（同 receiver 同名不同参数） | 报重名 | ✅ 报 duplicate（同时仍有既有的 `expects 0 arguments` 级联噪音，非新增误报） |

全量零漂移：`aura_tests` 2086/2086、`md5` 22/22、`example/used/1..6` ok=6。

### 6.4 遗留

- 本条检测的是**同一模块内**同一 receiver 的重名（表随 `buildTypeMethods` 每模块清空）。
  跨模块给同一类型加同名方法的语义另案评估。
- 一个 receiver 上「普通方法」与「`impl` 方法」同名时，只要两者 `receiverType`
  解析到同一规范名就会被抓住；若 `impl` 方法的 `receiverType` 形态不同则可能漏抓
  （漏抓不影响正确性，只是少一条提示）。

---
**当前状态**：2026-12-13 已修复并验证（Sema 语义）；CodeGen 遮蔽支持见 §5-1；方法位见 §6

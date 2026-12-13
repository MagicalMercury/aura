---
type: bug_report
module: src/CodeGen（C++ 名分配）
sub_module: 跨层同名遮蔽 ⇒ 按名类型表被内层覆盖 / C++ 同名冲突
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 批 5 复核（bug-182 的 CodeGen 侧对偶）+ 业主批 6 裁定方案
related_issues:
  - bug-182（同族：Sema 侧禁止同层重复声明；本缺陷是其 CodeGen 侧对偶）
  - bug-177（同族：引述展开的作用域穿透）
  - bug-172（同批：thunk 装箱）
tags:
  - codegen
  - scope
  - shadowing
  - gc-root
---

# [x] bug-184 —— 跨层同名遮蔽在 CodeGen 侧塌成同一 C++ 名

> **一句话摘要**：Aura 有**两层作用域、C++ 只有一层**的形态（形参 vs 函数体首层 `let`、
> for 迭代变量 vs 循环体首层 `let`、嵌套块同名 `let`）会让两个不同变量映射到**同一个
> C++ 名** ⇒ 内层声明遮蔽外层，`gcRootTypes_` 等**按名索引的类型表**被内层类型覆盖且
> 块退出无恢复，外层后续引用按内层类型生成（错的 `.get()` / 错的根化）。
> 修复：**内层冲突才改名 `<名>_<n>`，外层永远保留原名** ⇒ 无冲突代码产物逐字不变。

## 1. 根因

两种根因（批 6 开工时由 Lead 明确区分，不得再重新归因）：

**根因 A —— 按名表被内层污染**

`gcRootTypes_`（`CodeGen.h`）是一张**按名字索引、跨作用域累积、无作用域清理**的表，
它同时是「该变量是带 `.get()` 的 GC 根」的唯一判据。同名变量内层覆盖外层后：

- 内层 `let x = "s"` 登记 `gcRootTypes_["x"] = GcString*`；
- 块退出时**没有任何恢复**；
- 外层 `x`（`int`）在后续 `io.println(str(x))` 里仍命中 `gcRootTypes_["x"]`
  ⇒ 生成 `x.get()` ⇒ 对 `int32_t` 取成员 ⇒ 坏 C++ / 语义错。

同一污染形态在 `CodeGen.h` 里对 `sync.Channel` 早有文字记录（历史遗留），本缺陷是同一
族的第二例。`IterVarGuard`（`CodeGen.h` 类尾）是**已有的局部正解**：它在进入 for 迭代
变量时备份并临时移出类型表、退出恢复 —— 但它只覆盖 for 变量，且不解决「两个变量必须
有不同 C++ 名」的问题。

**根因 B —— Aura 两层 vs C++ 一层 ⇒ 必须用不同名字**

| 形态 | Aura 作用域层数 | 生成的 C++ 层数 |
| --- | --- | --- |
| 形参 vs 函数体首层 `let` | 2（`checkFunBody` 进 Function 层，`checkBlock` 再进块层） | **1**（形参与函数体首层同为函数作用域） |
| for 迭代变量 vs 循环体首层 `let` | 2 | **1**（`for (auto i : ...) { T i = ...; }` 同处一个 C++ 作用域） |
| 嵌套块同名 `let` | 2 | 2（合法遮蔽，但表污染见根因 A） |

前两行**光靠表恢复不够**：C++ 里同名声明会直接 `redeclaration` / 遮蔽，`<var>_raw`、
句柄对象也同名同址。故必须让内层换个名字。

## 2. 方案（业主批 6 指定，不另行推导）

新增 **C++ 名作用域栈** `cgNameScopes_`（`std::vector<unordered_map<auraName, cppName>>`）：

- **进入/退出**：函数入口（`genFunDecl` / `genMethodDecl` / `genConstructor` / 接口默认
  方法体）与 `genBlock`（**仅在 `opensScope == true`** 时）各 push/pop 一层；
  栈底永远是全局层（L0），永不出栈。
- **声明点** `declareCgName(auraName)`：**从内向外**查同名 —— 无同名 ⇒ 返回
  `safeName(auraName)`（原样）；有同名 ⇒ 返回 `<safeName>_<n>`（`n` 按 base 持久递增，
  并跳过已被占用的 cppName）。
- **引用点** `resolveCgName(auraName)`：从当前层向外查找登记，未登记 ⇒ 回落
  `safeName(auraName)`（全局名 / 内置名 / 不需要声明点的名字）。
- **只登记不改名** `registerCgName(auraName)`：形参、for 迭代变量、接收者 —— 它们在自己
  那层必然首次出现，且**必须是外层**（改名只会破坏签名 / 捕获 / 调用点）。

**硬不变式**：**外层永远保留原名**，改名只打在内层 ⇒ 无同名冲突的代码 `cppName ≡ safeName`
⇒ 产物逐字不变（md5 22/22 零漂移是验收硬项）。

## 3. 改动清单

| 文件 | 位置 | 动作 |
| --- | --- | --- |
| `src/CodeGen/CgNameScope.cpp` | 新文件 | `push/pop/register/declare/resolve` 五函数 + 设计说明 |
| `src/CodeGen/CodeGen.h` | `genBlock` 声明后 | 五个方法声明 + `friend struct CgNameScopeGuard` |
| `src/CodeGen/CodeGen.h` | `gcRootTypes_` 后 | `cgNameScopes_` / `cgNameSeq_` 成员 + 缺陷注释 |
| `src/CodeGen/CodeGen.h` | 类尾 | `struct CgNameScopeGuard`（RAII push/pop） |
| `src/CodeGen/StmtGen.cpp` | `genBlock` | `opensScope` 为真才 push/pop（裸块不新层） |
| `src/CodeGen/DeclFun.cpp` | `genFunDecl` / `genMethodDecl` / `genConstructor` 入口 | RAII 层 + 登记形参 |
| `src/CodeGen/DeclGen.cpp` | 接口默认方法体 | RAII 层 + 登记 `self` 与形参（原先**无任何层**） |
| `src/CodeGen/StmtControl.cpp` | `genForStmt` 入口 | RAII 层 + 登记迭代变量 |
| `src/CodeGen/StmtSync.cpp` | `sync thread` lambda 体 | RAII 层（lambda 是独立 C++ 作用域） |
| `src/CodeGen/StmtLet.cpp` | `:100`/`:292`/`:690`/`:1037` | 声明点 `safeName` → `declareCgName` |
| `src/CodeGen/StmtLet.cpp` | `gcULetDecltypeVars_` 登记侧 | 与查侧统一改为 cppName |
| `src/CodeGen/ExprGen.cpp` | `genIdentifier` | 新增 `cppName = resolveCgName(...)`；`gcRootTypes_` / `viewRootVarNames_` 查询与**返回值**改用 `cppName`；**闭包捕获映射仍用 Aura 原名**（该映射按 `auraKey` 登记） |
| `src/CodeGen/ExprAccess.cpp` | `genAssignExpr` 字符串 append 优化 | `targetId->name` / `leftId->name` → `resolveCgName(...)` |

## 4. 移植陷阱（全部实测踩过，逐条留证）

1. **首次 push 前必须垫上全局层 L0**。否则第一次 `emplace_back` 出来的层 size==1，
   `popCgNameScope` 的栈底守卫（`size() > 1` 才弹）把它当 L0 永不弹出 ⇒ 该函数形参名
   泄漏到全局层。实测症状：`bump` 的形参 `b` 泄漏，导致 `main` 的 `let b` 变 `b_1`，
   md5 **H5** 漂移 + 6 个 spawn/闭包单测全红。
2. **接口默认方法体（`DeclGen.cpp`）原先完全没有命名层**：它不经 `genMethodDecl`，体内
   `let` 直接登记到全局层并永久残留。实测：`P.run` 的 `let t = 1` 让随后生成的 `f` 的
   `let t` 被误判冲突 ⇒ md5 **H5** 漂移。**这是发现 H5 漂移的真正原因**。
3. **`sync thread` 的 lambda 体是独立 C++ 作用域**，但 `genBlock` 以 `opensScope=false`
   调用（不能额外生成 `{}`/帧守卫，否则产物变）⇒ 必须在调用点手动开一层。否则体内
   `let s` 跨提交块累积、互相判冲突（实测 `s`→`s_4`），而体内引用仍按原名生成 ⇒
   `'s' is not captured` 坏 C++（`example/used/4.aura` 回归红）。
4. **`genAssignExpr` 的字符串 append 优化路径绕过了 `genIdentifier`**：它直接用
   `targetId->name`（Aura 原名）拼 `targetBase + ".get()"`。改名后必须用
   `resolveCgName`，否则同一变量「读用 `s_2`、写用 `s`」自相矛盾。
5. **`currentClosureCaptures_` 按 `auraKey`（Aura 原名）登记**，`genIdentifier` 必须继续
   用 Aura 原名查它，只有 C++ 文本与按 C++ 名索引的类型表用 cppName。
6. **`ops == false` 的裸块不得开新层**：裸块的声明提升到外层 C++ 作用域，若开新层会让
   「内层与外层同名」漏判、又让「本该同层」误判。

7. **通则（Lead 批 6 点出，后续批次通用）：凡是用 `decl.name` / `id->name` 等
   Aura 原名直接拼 C++ 文本的地方，都是改名机制的漏网口。**
   本次实测的 `ExprAccess.cpp` 字符串 append 优化只是**一例** —— 这类「旁路优化」为了
   少一次 AST 分派，跳过 `genIdentifier` 自己拼名字，于是声明侧改了名、引用侧没改。
   **自查方式**：改完 `declareCgName` 的声明点后，用
   `grep -n 'safeName(\w*->name)\|targetId->name\|leftId->name\|decl\.name' src/CodeGen/*.cpp`
   把每一处**拼接 C++ 文本**的地方过一遍，判断它是否需要 `resolveCgName`。
   L1/L2 改 `ExprClosureArgs`（thunk 捕获面）时同样按此条自查。

## 5. 验证

**功能（6 条，全绿）**

| 用例 | 期望 | 实测 |
| --- | --- | --- |
| `ct182_nested_shadow` | 内层 `s`、外层 `1` | `s` / `1` ✅ |
| `ct182_param_vs_let` | `1` | `1` ✅ |
| `ct182_for_var` | 编译通过、内层 `let i = 5` 遮蔽 for 变量 ⇒ `5 5 5` | `5 5 5` ✅ |
| `ct177_d_for_ok` | `3`（不得误杀引述展开） | `3` ✅ |
| `ct182_sibling` | `1` / `2` | `1` / `2` ✅ |
| `ct182_same_scope` | 仍报 `duplicate declaration` | ✅ 仍报 |

> `ct182_for_var` 的期望值以 `issues/bugs/bug-182` §矩阵第 5 行为准：用例正文是
> `for i in range(0,3) { let i = 5; print(i) }`，**内层遮蔽生效** ⇒ 三轮都打印 `5`。
> （不是 `0 1 2`；`0 1 2` 是「不遮蔽」的另一种写法。）

**零漂移 / 回归**

- `scripts/_tmp/lead_md5_verify.py`：**SUMMARY pass=22 fail=0**（初版曾 H5 DRIFT，见 §4-2）
- `test/build/aura_tests.exe`：**2086 tests, 2086 passed, 0 failed**
- `scripts/f15_used_regression.ps1`：**ok=6 bad=0**（`4.aura` 曾 `'s' is not captured`，见 §4-3/4）
- 新增零漂移对照探针 `scripts/_ct2_probe/ct184_no_conflict.aura`：**多层嵌套块 + for +
  record + 闭包，全程无同名变量** ⇒ 产物中**一个 `<名>_<n>` 后缀都不出现**，输出 `7 6` ✅
  （比只有简单块的自写用例更有代表性）

## 6. 遗留 / 不在本批范围

1. **按名表的跨函数污染仍在**：`gcRootTypes_` / `viewRootVarNames_` / `stringVarNames_` /
   `anyValueVarNames_` / `viewRootTypes_` 等仍是**全局累积、无作用域清理**。本修复只让
   「同一次生成里的内层冲突」拿到独立名字（顺带隔离了这些名字），但**两个不同函数各自
   声明同名变量**时表项仍会互相覆盖 —— 这是历史设计，未在本批动。
2. **冲突场景下的 spawn 捕获面**：`StmtSpawn.cpp` 的捕获收集仍按 Aura 原名查
   `gcRootTypes_`。若某个变量既被改名、又被 spawn 捕获，会命中不到类型 ⇒ 退化成
   `[](auto x)` 旧形态。默认（无冲突）路径不受影响；本批无此用例，未修。
3. **成员/字段名不过作用域栈**（正确行为，已确认）：`obj.field` 的 field 部分、
   `this` / 内置绑定、`symbolIndexAt` 的 Aura 符号索引一律未动。
4. **`sync thread` 之外的其它「独立 C++ 作用域且 `opensScope=false`」入口未逐一补层**：
   `StmtSpawn.cpp` 的 spawn lambda 体、`DeclFun.cpp` 的函数体（**故意不补** —— 形参与
   体首层必须同层才能检出冲突）。spawn 体未补层的后果同遗留 2。

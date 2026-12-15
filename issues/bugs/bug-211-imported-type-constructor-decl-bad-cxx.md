---
type: bug_report
module: src/Sema（buildTypeMethods / declareDecl 的构造函数路径）＋ src/CodeGen（构造函数发射裸名）
sub_module: 给导入类型声明构造函数 ⇒ Sema 放行、覆盖导入构造器签名，CodeGen 发射未限定裸名坏 C++
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-15
related_issues:
  - bug-194
  - bug-195
  - bug-196
  - bug-199
tags:
  - sema
  - cross-module
  - constructor
  - bad-cxx
---

# [x] bug-211 —— 给导入类型声明构造函数：Sema 放行 + 覆盖导入构造器签名 + CodeGen 发射未限定裸名坏 C++

> **一句话摘要**：`import "lib.aura"`（`pub type P`）后在主模块写
> `fun (self P) P(n: int) -> P { ... }`：修前 Sema 不拒绝，反而把**导入符号上原有的
> 构造器签名覆盖掉**（原模块的 `Q(7)` 变成 `expects 2 arguments, got 1`）；
> CodeGen 在**本模块命名空间**发射未限定的 `P* P_ctor(int32_t n)` + `gc_alloc<P>`
> ⇒ g++ 一片 `'P' does not name a type`。
> **修复（批 E3，2026-12-15，裁定 ③(b)）**：Sema 在构造函数声明处按 E3 同判据拒绝
> （`cannot define a constructor on an imported type 'P'; define it in the type's own module`），
> 且 `declareDecl` 不再把被拒构造器并入导入符号（保留导入导出签名 ⇒ 导入构造器调用不被误伤）。

## 1. 调研背景与发现

- **发现时间**：2026-12-15（批 E3 探针 `scripts/_tmp/b25/e3f.aura` / `e3k.aura`）
- **触发场景**：E3 探测「给导入 record 定义方法」时补测构造函数形态：
  ```aura
  // e3lib.aura:  pub type P = { x: int }
  import "e3lib.aura"
  fun (self P) P(n: int) -> P { return { x = n } }
  fun main(io: Io) { let p: P = { x = 1 }; io.println(str(p.x)) }
  ```
- **对照**：E3 已修复的裸方法 `fun (self P) bump()` 被 Sema 明确拒绝
  （`cannot define a method on an imported type 'P'; define it in the type's own module`）；
  `impl` 适配器方法 `fun (self P impl Desc)` 合法（不属于本缺陷）。

## 2. 根因分析（Root Cause Analysis）

### 2.1 代码路径追踪

- **Sema 不检查构造函数**：`src/Sema/Checker/DeclChecker.cpp` 的 `buildTypeMethods`
  循环入口 `if (m->isConstructor || m->receiverType.empty()) continue;`
  ⇒ 构造函数直接跳过全部接收者校验（bug-195/196/199/197 与 E3 裸方法判据都不覆盖）。
- **构造器信息被就地覆盖**：`src/Sema/SymbolTable.cpp:17-24` 的 `Scope::define`
  对「`Method` 与同名 `TypeAlias` 合并」直接写 `ctorParams/ctorReturnType/ctorDeclared`；
  导入类型符号（`importExports` 注入的 `TypeAlias`）与本地构造函数同名 ⇒ **本地签名
  覆盖导入签名**（实测 `e3k`：`e3lib2.aura` 有 `pub fun (self Q) Q(v: int)`，主模块再写
  `fun (self Q) Q(v: int, w: int)` 后 `Q(7)` 报 `constructor 'Q' expects 2 arguments, got 1`）。
- **CodeGen 发射未限定裸名**：`genMethodDecl`（`src/CodeGen/DeclFun.cpp:652-669`）对
  `isConstructor` 走 `genConstructor(cpp, decl)`（`DeclFun.cpp:996+`），在**本模块
  命名空间**生成：
  ```cpp
  P* P_ctor(int32_t n);                    // out_e3f/e3f.aura.h:9（无头声明时在 cpp）
  P* P_ctor(int32_t n) {                   // out_e3f/e3f.aura.cpp:6-15
    P* self_raw = aura_rt::gc_alloc<P>(&P::_desc);
    ...
    auto* _raw = aura_rt::gc_alloc<P>(&P::_desc);
  }
  ```
  `P` 未限定为 `aura_mod_e3lib::P`（既无 `namespace e3lib` 限定，也不在全局作用域）
  ⇒ g++ 报：
  ```
  out_e3f/e3f.aura.h:9:1: error: 'P' does not name a type
  out_e3f/e3f.aura.cpp:6:1: error: 'P' does not name a type
  out_e3f/e3f.aura.cpp:22:1: error: 'P' was not declared in this scope; did you mean 'aura_mod_e3lib::P'?
  ...（后续连带错误）
  ```

## 3. 影响范围（Scope）

- **受影响（修前）**：导入类型（record / enum — 实测 record）上声明构造函数：
  · 若导入模块无同名构造器 ⇒ g++ 裸名坏 C++；
  · 若导入模块有同名构造器 ⇒ 本地构造器签名覆盖导入签名，导入方调用原构造器报参数
    个数错。
- **不受影响**：导入类型上的裸方法（E3 已拒）；导入类型上的 `impl` 适配器方法（合法）；
  本地类型构造函数（含本地遮蔽同名导入类型，e3q 实测 `3`）；**导入构造器的调用**
  （别名 `lib.Q(7)` / 非别名 `Q(7)`，用导入导出签名，e3n/e3o 实测均 `7`）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果 | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `scripts/_tmp/b25/e3f.aura` | 导入 `P` + 主模块声明 `fun (self P) P(n)` | 清晰 Sema 诊断（1 条） | `error: cannot define a constructor on an imported type 'P'; define it in the type's own module`（`e3f.aura:3:1`，rc=1） | ✅ 已修 |
| `scripts/_tmp/b25/e3k.aura` | 导入模块已有 `Q(v:int)`，主模块再声明 `Q(v,w)` 后调 `Q(7)` | 清晰 Sema 诊断（1 条；不误伤导入 ctor 调用） | 仅 1 条 `error: cannot define a constructor on an imported type 'Q'; ...`（`e3k.aura:3:1`，rc=1）；`Q(7)` 不再报 `expects 2 arguments` | ✅ 已修 |
| `scripts/_tmp/b25/e3n.aura` | 非别名 import，仅调用导入构造器 `Q(7)` | 正常 `7` | 编译+运行输出 `7`，exit=0 | ✅ 不误伤 |
| `scripts/_tmp/b25/e3o.aura` | 别名 import，调用 `lib.Q(7)` | 正常 `7` | 编译+运行输出 `7`，exit=0 | ✅ 不误伤 |
| `scripts/_tmp/b25/e3p.aura` | 本地 `type C` + 本地构造器 `C(5)` | 正常 `5` | 编译+运行输出 `5`，exit=0 | ✅ 不误伤 |
| `scripts/_tmp/b25/e3q.aura` | 本地 `type P = { y: int }` 遮蔽同名导入类型 + 本地构造器 `P(3)` | 正常 `3` | 编译+运行输出 `3`，exit=0 | ✅ 不误伤（E3 判据用本地 TypeDecl 集合） |
| `scripts/_tmp/b25/e3j.aura` | 本地 `type P = { y: int }` 遮蔽同名导入类型 + `fun (self P) bump()` | 合法（本地 record 方法） | 编译通过，输出 `2`，exit=0 | ✅ 对照（E3 不误伤） |

## 5. 修复方案（已落地，批 E3）

- **判据单一来源**：新增 `SemAnalyzer::importedReceiverDefName(receiverType)`（`DeclChecker.cpp`）
  —— `recordTypeKey` 取底层 record/enum 的 canonicalName，剥掉别名 import 的 `alias::`
  前缀与 `<...>` 泛型实参得「定义名」，不在本模块本地 TypeDecl 名集合
  （`SemAnalyzer::localTypeDeclNames_`，`analyze()` 入口、`declareTopLevel` 之前填充）里
  ⇒ 判定为导入类型并返回定义名；本地类型/未知类型/接口 receiver 返回 `""`。
- **构造函数拒绝**：`buildTypeMethods` 的 E3 块移到 `m->isConstructor` 早退**之前**，
  对 `isConstructor || implInterface.empty()` 统一判 `importedReceiverDefName`：
  构造器报 `cannot define a constructor on an imported type 'P'; define it in the type's own module`，
  裸方法报 `cannot define a method on an imported type 'P'; ...`，各 `continue`。
- **防覆盖（关键）**：`declareDecl` 的 MethodDecl 分支在 `symtab_.defineGlobal(sym)` 前加
  `if (m->isConstructor && !importedReceiverDefName(m->receiverType).empty()) return;`
  —— 不把被拒的本地构造器并入导入的 TypeAlias 符号，保留导入的 `ctorParams/ctorReturnType`
  ⇒ 导入构造器调用（`Q(7)` / `lib.Q(7)`）继续用导入导出签名，不产生 `expects 2 arguments` 连带误报。
- **不改 CodeGen**：构造函数被 Sema 拦下后不再进入 CodeGen（e3f 不再生成 `P_ctor` 坏 C++）。

## 6. 回归验证清单（Regression Checklist）

- [x] `scripts/_tmp/b25/e3f.aura`：1 条清晰 Sema 报错（`cannot define a constructor on an imported type 'P'`），不再落到 g++
- [x] `scripts/_tmp/b25/e3k.aura`：1 条清晰 Sema 报错（`'Q'`），`Q(7)` 不误报 `expects 2 arguments`
- [x] `e3n`（非别名导入 ctor 调用）/ `e3o`（别名导入 ctor 调用）/ `e3p`（本地 ctor）/ `e3q`（本地遮蔽 + 本地 ctor）均输出预期值
- [x] E3 裸方法探针 e3a/e3e/e3h/e3i 仍被拒；e3b/e3c/e3d/e3j 正常
- [x] `SemaModules` 21/0、`SemaRecord` 68/0、`SemaFunctions` 55/0、`SemaInterfaces` 56/0、`SemaEnum` 53/0、`CodeGenCrossModule` 31/0、`sema_where` 29/0
- [ ] `aura_tests` 全量 + `used` 回归（Lead 跑）

## 7. 附加资源与产物

- **复现目录**：`scripts/_tmp/b25/`
  - `e3f.aura`（导入 `P` + 本地 ctor 声明）/ `e3lib.aura`
  - `e3k.aura`（导入 `Q` 已有构造器 + 本地覆盖声明）/ `e3lib2.aura`
  - `e3n.aura` / `e3o.aura` / `e3p.aura` / `e3q.aura`（不误伤对照）
  - 修前生成码：`out_e3f/e3f.aura.h:9`（`P* P_ctor(int32_t n);`）、`out_e3f/e3f.aura.cpp:6`
- **来源**：批 E3（5.3）探针补测；Lead 裁定「bug-211 并入 E3」

## 8. 修复记录（批 E3，2026-12-15）

### 8.1 改动（3 个源文件 + 1 个测试断言）

| 文件:行 | 改动 |
| :-- | :-- |
| `src/Sema/Checker/DeclChecker.cpp`（`importedReceiverDefName`，recordTypeKey 之后） | 新增 E3 唯一判据辅助：canonicalName 剥 `alias::` / `<...>` → 与 `localTypeDeclNames_` 比对，返回导入定义名或 `""` |
| `src/Sema/Checker/DeclChecker.cpp`（`buildTypeMethods` 的 MethodDecl 分支开头，`isConstructor` 早退之前） | E3 拒绝块（裸方法 + 构造函数统一；`isConstructor` 用 constructor 文案，`implInterface` 非空放行） |
| `src/Sema/Checker/DeclChecker.cpp`（`declareDecl` 的 MethodDecl 分支末尾，`defineGlobal` 之前） | `if (m->isConstructor && !importedReceiverDefName(m->receiverType).empty()) return;` —— 被拒构造器不并入导入 TypeAlias 符号，防覆盖导入构造器签名 |
| `src/Sema/SemAnalyzer.h`（`builtinModuleAliases_` 之后） | 声明 `localTypeDeclNames_` 与 `importedReceiverDefName`（含判据口径注释） |
| `src/Sema/SemAnalyzer.cpp`（`analyze()` 开头，`declareTopLevel` 之前） | 从 `program.decls` 的 `TypeDecl` 填充 `localTypeDeclNames_` |
| `test/sema/test_sema_modules.cpp:288`（批 E3 一并批准） | 旧断言 `duplicate method 'dup' on type 'Pair'`（bug-194 文案）→ 改为 E3 文案 `cannot define a method on an imported type 'Pair'`（`errorCount()==1` 保留；测试名保留历史名，加注释说明被 E3 取代） |

### 8.2 验收（实测 stdout）

| 探针 | 实际 |
| :-- | :-- |
| `e3f.aura` | `Compilation failed with 1 error(s):` / `error: cannot define a constructor on an imported type 'P'; define it in the type's own module`（`e3f.aura:3:1`，rc=1） |
| `e3k.aura` | 仅 1 条：`error: cannot define a constructor on an imported type 'Q'; define it in the type's own module`（`e3k.aura:3:1`，rc=1）；`Q(7)` 无连带误报 |
| `e3n.aura` / `e3o.aura` | `7` / `7`（rc=0） |
| `e3p.aura` / `e3q.aura` | `5` / `3`（rc=0） |
| `e3b` / `e3c` / `e3d` / `e3j` | `2` / `p=5` + `/tmp/a.txt` / `c` / `2`（rc=0） |
| `e3a` / `e3e` / `e3h` / `e3i` / `e3l` / `e3m` | 仍被 Sema 拒绝（方法文案；rc=1） |
| `SemaModules` / `SemaRecord` / `SemaFunctions` / `SemaInterfaces` / `SemaEnum` / `CodeGenCrossModule` / `sema_where` | 21/0、68/0、55/0、56/0、53/0、31/0、29/0 |

### 8.3 备注

- 构造器路径的 `continue` 与裸方法一致：被拒声明不入 `typeMethods_`，调用点可能附带
  E013（裸方法 e3a 形态；构造函数因 `declareDecl` 已不并入符号，`Q(7)` 走导入导出签名
  不再级联误报）。
- bug-211 与 E3 裸方法**同源不同分支**（`isConstructor`），故共用同一判据
  `importedReceiverDefName`，并在 `declareDecl` 多一处「不并入导入符号」的防污染保护。

---
**当前状态**：`2026-12-15` 已修（批 E3，随 Lead 复核/提交）

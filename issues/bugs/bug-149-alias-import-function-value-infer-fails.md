---
type: bug_report
module: src/Sema（let 类型推断）
sub_module: 别名 import 的**函数名作为值**被取用时（`let f = lib.double` / `let f: fun(int)->int = lib.double`），Sema 推断不出函数类型 ⇒ 落到 `containsErrorElement` 的提交点拦截，报出**列表文案**的错误
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-12
related_issues:
  - bug-147（跨模块符号族：命名空间 / 类型名 / 构造 —— 已修，但只覆盖**非别名**的取值与全部调用形态）
  - bug-148（同族接口身份 —— 已修）
tags:
  - sema
  - cross-module
  - aliased-import
  - function-value
  - type-inference
  - diagnostic-mismatch
---

# [x] bug-149 —— 别名 import 的函数值取值在 Sema 推断失败，且错误文案指向列表

> **一句话摘要**：`import "lib.aura" as lib` 之后写 `let f = lib.double`（或带标注
> `let f: fun(int) -> int = lib.double`），Sema 报
> `cannot infer element type from initializer; add explicit type annotation (e.g. let x: [int] = [])`
> —— 这里既没有列表也没有初始化元素类型问题；紧接着的 `f(3)` 再报 `undefined function 'f'`。
> 同一函数**直接调用**（`lib.double(3)`）与**非别名形态的取值**（`let f = double`）都正常。

## 1. 调研背景与发现

- **发现时间**：2026-12-12（批 X 修缺陷 B「函数值取值」时，作为**别名形态对照**发现）
- **判定**：**既有独立缺陷**，与批 X 的改动无关 ——
  - 批 X 的改动全在 CodeGen（`genIdentifier` / `ExprClosureArgs`），而本错误发生在 **CodeGen 之前**（Sema 阶段）；
  - 错误文案指向「列表元素类型」(`[int] = []`)，与「函数值」场景完全不符（Sema 走了不该走的兜底分支）。
- **归属**：与 bug-147（命名空间缺失）、bug-148（接口身份不对称）都**不同族** ——
  它是「别名 import 的**函数符号作为值**时推断缺一条路径」。

## 2. 复现

两个探针（均在 `scripts/_bug14x_probe/`，已存在）：

```aura
// mfnv_b_alias.aura（无标注 + 带标注 + 本模块对照混在一个文件）
import "mlegacy_lib.aura" as lib

fun localDouble(x: int) -> int { return x + 100 }

fun main(io: Io) {
    let f1 = lib.double                       // ① 无标注：Sema 失败
    io.println("alias=" + str(f1(3)))
    let f2: fun(int) -> int = lib.double      // ② 带标注：同样失败（标注没救回来）
    io.println("alias_typed=" + str(f2(4)))
    let h = localDouble                       // ③ 本模块取值：正常
    io.println("local=" + str(h(1)))
    let h2: fun(int) -> int = localDouble     // ④ 本模块 + 标注：正常
    io.println("local_typed=" + str(h2(2)))
}
```

```aura
// mfnv_b2_alias.aura（最精简：只保留 ①）
import "mlegacy_lib.aura" as lib
fun main(io: Io) {
    let f1 = lib.double
    io.println("alias=" + str(f1(3)))
}
```

**实测输出（2026-12-12，批 Y 后复跑，两个探针一致）**：

```
Compilation failed with 2 error(s):
error: cannot infer element type from initializer; add explicit type annotation (e.g. let x: [int] = [])
error: undefined function 'f1'
```

> 第 2 条是第 1 条的连带（`f1` 未定义）。

## 3. 根因方向（已定论，见 §8）

- 报错文案来自 `src/Sema/Checker/StmtChecker.cpp:50-58` 的 `elementTypeHint()`
  —— 它是 `containsErrorElement()`（同文件 `:63-81`）在 **let/const/return/赋值提交点**的提示文案。
  也就是说：`lib.double` 的**推断类型里含 `ErrorSemType`**（类型不可知），于是被提交点拦截。
- 文案分支本身是「最外层是 Optional → 专用文案，其余一律列表文案」（bug-123 的既有设计），
  所以这里报出 `[int] = []` **不代表**推断结果是列表 —— 只是「不可知」的通用兜底文案，
  这也是该诊断**极具误导性**的原因（会把人往列表方向带）。
- ✅ **定论（2026-12-12）**：`src/Sema/Checker/ExprInferMisc.cpp` 的 `inferMemberAccess`
  **没有任何「导入别名命名空间成员」分支** ⇒ object（别名占位符号）推断出的
  `ErrorSemType` 一路落到函数末尾「接口类型或其他」的静默返回。调用形态
  `lib.double(3)` 走的是 `MethodCallExpr` → `inferMethodCall` 的 import 命名空间分支
  （`CallInfer.cpp:566-595`），**从不经过本函数** —— 这就是「调用正常、取值失败」的全部原因。
- ⚠️ **对 §5 草案的一处纠正**：非别名形态 `let f = double` 由 **Sema** 的
  `inferIdentifier` Function 分支（`ExprInfer.cpp:167-174`）产出 `FuncSemType`，
  但它在 CodeGen 侧还需要**第二层**（`__fnval_N` 的 CallableObj 包装，bug-147 §9.2）。
  别名形态同样缺这两层，且**带标注形态也缺第二层**（见 §8.2 的实测纠正）。

## 4. 影响范围

- **受影响**：别名 import 的函数名**作为值**取用（`let f = lib.fn`、`let f: fun(...)->... = lib.fn`、
  以及任何把 `lib.fn` 当值传递的位置）。方法值（`let m = obj.method`）如走同一推断路径亦可能受影响，**未实测**。
- **不受影响**：`lib.fn(...)` 直接调用（bug-147 的既有路径，实测正常）；
  非别名形态的取值（批 X 已修，`mfnv_main` ⇒ `fnvalue=6` / `typed=8`）；
  **本模块**函数值（`mfnv_d_local` ⇒ `local=101` / `local_typed=102`）。

## 5. 修复方案（草案，待审）

- **落点**：Sema 的表达式推断 —— 让「别名 import 的导入函数名」在**非 callee 位置**也推断出
  `FuncSemType`（符号表里已有 `SymKind::Function` + `sym.type`/`params`，`lib.double` 的限定名可直接 `lookup`）。
- **判据**：修复后 `mfnv_b_alias.aura` 应输出 `alias=6` / `alias_typed=8` / `local=101` / `local_typed=102`；
  `mfnv_b2_alias.aura` ⇒ `alias=6`；且错误文案不再出现（不能只是把文案改好）。
- **附带**：`elementTypeHint()` 的兜底文案可在本缺陷修完后复查 ——
  对「函数值」场景给一条更贴切的方向（属诊断体验改进，非必须）。
- ⚠️ **本批（批 Y）明确不修**：Lead 裁定「本批重点是接口类型名三层」，此条只登记。

## 6. 回归验证清单（2026-12-12 全部实测通过）

- [x] `mfnv_b_alias.aura` ⇒ `alias=6` / `alias_typed=8` / `local=101` / `local_typed=102`
- [x] `mfnv_b2_alias.aura` ⇒ `alias=6`
- [x] `mfnv_main.aura`（非别名）⇒ `fnvalue=6` / `typed=8` **不变**
- [x] `mfnv_d_local.aura`（本模块）⇒ `local=101` / `local_typed=102` **不变**
- [x] `mfnv_c_shadow.aura`（局部遮蔽导入函数）⇒ `shadow=5` / `shadow2=6`，产物 `int32_t double_ = 5;` **不变**
- [x] 全量回归：`aura_tests` 2043/2043（基线 2041 + 本缺陷新增 2）；
      `used/1..6` ok=6 bad=0；产物 md5 **22/22**；`example/test.aura` md5 不变
      （`5f1760a5a360f4139d176434775abddd`）；跨模块 `m3`/`m5`/`m6b`/`mlegacy_b`
      新旧编译器产物 **6/6 文件逐字节相同**（A/B 对照，见 §8.6）

## 7. 附加资源

- **复现探针**：`scripts/_bug14x_probe/mfnv_b_alias.aura` / `mfnv_b2_alias.aura`
  / `mfnv_b3_typed.aura`（② 形态单独隔离）/ `b149_missing_member.aura`（诊断面）
- **依赖模块**：`scripts/_bug14x_probe/mlegacy_lib.aura`（`pub fun double(x: int) -> int`）
- **相关笔记**：bug-147 §9.2（缺陷 B：函数值取值 —— 非别名形态已在批 X 修复）
- **同批顺带登记的独立缺陷**：bug-151（跨模块 enum 变体访问坏 C++）、
  bug-152（别名 ctor 值未能一等化）、bug-153（跨模块 record 方法值坏 C++）、
  bug-154（内置模块成员作为值未支持）、bug-155（非别名 ctor 值类型未限定）

---

## 8. 修复记录（2026-12-12）

### 8.1 根因（两层，缺一不可）

| 层 | 位置 | 修复前行为 |
| :--- | :--- | :--- |
| **Sema** | `SemAnalyzer::inferMemberAccess`（`src/Sema/Checker/ExprInferMisc.cpp`） | **没有**「导入别名命名空间成员」分支。`lib.double` 的 `e.object` 是 `importExports` 注册的**占位符号**（`kind=Variable` + `belongsToModule="lib"` + `type=ErrorSemType`，`SemAnalyzer.cpp:404-411`）⇒ `inferExpr(object)` 返回 `ErrorSemType` 且**不报错** ⇒ objType 不是 Record/Prim/List/Union/Enum 中任何一种 ⇒ 落到函数末尾「接口类型或其他」⇒ **静默** `ErrorSemType` ⇒ 被 let 的 `containsErrorElement` 提交点拦截，报 bug-123 的**列表**兜底文案。 |
| **CodeGen** | `CodeGenerator::genFnRefCallableObjValue`（`src/CodeGen/ExprClosureArgs.cpp`） | MemberAccess 分支只认 **record 方法值**（`object->inferredType` 是 `RecordSemType` + `recordMethods_` 命中）⇒ 别名成员落到 `return ""` ⇒ 调用方回退 `genExpr` ⇒ `genMemberAccess` 的通用路径拼出 `lib->double_`（命名空间别名 `lib` 上取成员，坏 C++）。 |

**为什么调用形态正常**：`lib.double(3)` 是 `MethodCallExpr`（不是 `CallExpr+MemberAccess`），
走 `inferMethodCall` 的 import 命名空间分支（`CallInfer.cpp:566-595`）—— 直接
`lookupGlobal("lib.double")` 命中 `SymKind::Function` 符号并校验实参；CodeGen 侧
`genMethodCall` 用 `importNsNames_` 判 `::` 访问符（`ExprMethodCall.cpp:568`）⇒ `lib::double_(3)`。
**取值与调用是两条独立管道**，本缺陷补的是取值那条。

### 8.2 ⚠️ 对「带标注也失败」的一处实测纠正（重要）

主人给的关键线索是「② 带标注同样失败 ⇒ 标注没救回来」。实测**单独隔离 ②**（`mfnv_b3_typed.aura`）后：

| 形态 | Sema | CodeGen 产物 | 结论 |
| :--- | :--- | :--- | :--- |
| ① `let f1 = lib.double`（无标注） | ❌ 报列表文案 | —（未到） | Sema 缺类型 |
| ② `let f2: fun(int)->int = lib.double`（单独） | ✅ **通过**（EXIT=0） | ❌ `lib->double_` | **标注确实救了 Sema**，断在 CodeGen 第二层 |
| ② 与 ① 同文件 | ❌ 被 ① 先报错级联掩盖 | — | 原复现里 ② 的失败是**假象** |

⇒ 结论修正为：**两层各断一半** —— ①断 Sema、②断 CodeGen。原笔记「标注没救回来」的判断
只对「同文件级联」成立。修复必须两层都做（只修 Sema 会让 ② 从「清晰诊断」退化成**坏 C++**，
正是主人强调的退化方向）。

### 8.3 修复（3 文件 / 4 处）

1. **`src/Sema/Checker/ExprInferMisc.cpp`**：`inferMemberAccess` 在 enum 变体分支之后新增
   别名命名空间成员分支。判据 `symtab_.lookup(id->name)` 的符号 `belongsToModule` 非空
   —— 该字段**全仓唯一写入点**就是别名注册（`SemAnalyzer.cpp:408`），且 `inferMethodCall`
   的调用形态用**同一句**判据（`CallInfer.cpp:569`）⇒ 取值面与调用面同源。命中
   `lookupGlobal(alias + "." + member)`：
   - `SymKind::Function` / `Method` ⇒ 物化 `FuncSemType`（与 `inferIdentifier` 的
     Function 分支同构：`params` → `paramTypes`，`sym.type` → `returnType`，带 `throws`）；
   - 不存在 ⇒ `module 'lib' has no exported symbol 'x'`（与调用形态同一句文案，
     `CallInfer.cpp:592`），**不再漏到列表兜底**；
   - 其余种类（TypeAlias / Interface 类型名）⇒ **保持既有静默路径**（边界见 §8.5）。
2. **`src/CodeGen/ExprClosureArgs.cpp`**：`genFnRefCallableObjValue` 的 MemberAccess 分支
   新增「别名命名空间成员」判定 —— `importNsNames_.contains(object 名)` ∧ 该成员在对应
   `imports_` 的 `exports->funcs`（kind1 具名函数转发）/ `exports->ctors`（kind2 `_ctor` 静态工厂）
   ⇒ `fnNs = 别名` ⇒ 包装体转发 `lib::double_(a0)` / `lib::Box_ctor(a0)`。
3. **`src/CodeGen/ExprClosureArgs.cpp`**（两处同构拼接：`genErasedWrap` `:234` 一带与
   `genCallableObjValueWrap` `:392` 一带）：kind2 的 `_ctor` 转发名补 `fnNs::` 前缀
   （原实现 `kind2` 分支丢弃 `fnNs`）。kind2 原先只由**本模块** record 名命中
   （`registeredTypes_`）、`fnNs` 恒空 ⇒ 本改动是纯扩展、零回归。
4. **`test/codegen/test_codegen_cross_module_family.cpp`**：新增 2 个用例 ——
   `AliasedImportFunctionValue`（⑥b，断言 `a::twice(a0)` 包装 + 不含 `a->twice` +
   不含列表兜底文案）与 `AliasedImportMissingMemberDiagnostic`（⑥c，断言拼错成员给
   `module 'a' has no exported symbol 'nope'`）。

### 8.4 判据（全部实测，2026-12-12）

| 形态 | 期望 | 实测 |
| :--- | :--- | :--- |
| ① `let f1 = lib.double` → `f1(3)` | `alias=6` | ✅ `alias=6` |
| ② `let f2: fun(int)->int = lib.double` → `f2(4)` | `alias_typed=8` | ✅ `alias_typed=8` |
| ③ `let h = localDouble` → `h(1)` | `local=101` | ✅ `local=101` |
| ④ `let h2: fun(int)->int = localDouble` → `h2(2)` | `local_typed=102` | ✅ `local_typed=102` |
| `mfnv_b2_alias`（最精简） | `alias=6` | ✅ `alias=6` |
| `lib.nope`（拼错成员） | `module 'lib' has no exported symbol 'nope'` | ✅ |

### 8.5 边界：**故意未修**的三处（均已登记为独立缺陷）

按主人「同源一并修 / 不同源只登记」的纪律，实测后的分类：

| 形态 | 实测结论 | 登记 |
| :--- | :--- | :--- |
| `let k = lib.Pt`（**类型名**作为值） | 仍报列表兜底文案。**故意不改**：跨模块 enum 变体访问 `lib.Color.Red` 的 object 正是 `lib.Color`，此处若报 "cannot use type as a value" 会把这个**合法写法**判死 | 见 bug-151 的「为何不在这里修」 |
| `let k = lib.Box`（**别名构造器**作为值） | 仍失败：`importExports` 的 types 段先注册 `lib.Box`（TypeAlias），ctors 段的 `importFuncSymbol("lib.Box")` 被 `defineGlobal` 以「不同种类」拒绝 ⇒ 符号上没有 `ctorDeclared/ctorParams` ⇒ 本缺陷的函数分支不介入 | **bug-152**（同族，但需改符号注册合并逻辑，风险高于本批） |
| `let k = Box`（**非别名构造器**作为值） | Sema 通过，CodeGen 产物 `CallableObj<Box*, …>` 类型未限定（坏 C++） | **bug-155**（不同根因：`mapSemType` 不过 `importedSymbolNs`） |
| `let m = p.get`（跨模块 record **方法值**） | Sema 通过，CodeGen 产物 `p.get()->get`（坏 C++） | **bug-153**（不同根因：`recordMethods_` 只含本模块） |
| `let f = math.sqrt` / `m.sqrt`（**内置模块**成员值） | 别名与非别名**一致** `undefined identifier` | **bug-154**（不同根因：builtin 不在符号表） |
| `lib.Color.Red`（跨模块 **enum 变体访问**） | Sema 通过，产物 `lib->Color->Red`（非别名 `Color::Red` 缺前缀） | **bug-151**（不同根因） |

### 8.6 验证与踩坑

- **单测**：`aura_tests` **2043/2043**（基线 2041 + 本缺陷 2 个新用例）。
- **全量回归**：`used/1..6` ok=6 bad=0；产物 md5 22/22；`example/test.aura` md5 不变。
- **A/B 对照（跨模块零回归的强证据）**：用 `git stash` 回退本缺陷的 3 个文件 → 重建
  `aurac` → 生成 `m3`/`m5`/`m6b`/`mlegacy_b` 基线 → `stash pop` + 备份覆盖恢复 → 重建 →
  重新生成 ⇒ **4 个探针各 6 个产物文件逐字节相同（diff=0）**。
  ⚠️ 坑：`Copy-Item` 恢复的备份会**保留旧 mtime** ⇒ `ninja` 判 "no work to do" ⇒ 编出来
  仍是旧编译器（假阴性）。必须删对象文件（`build/CMakeFiles/aurac.dir/...obj`）强制重编，
  并用探针复核修复确实生效（`alias=6`）后再判产物。
- **坑 2**：`scripts/_bug14x_probe/out_m3` 等旧目录的产物来自**更早批次**（bug-145 修复前，
  `string_of` vs `PtStringer::view`）⇒ 直接 diff 旧目录会误判回归；必须用「同 HEAD 的旧
  编译器现场生成」做基线。
- **坑 3**：`aurac` 单文件模式 `--cpp` 要**文件路径**、多文件模式要**目录**（目录须已存在）；
  单文件探针传目录会报 `Error: cannot write '<dir>'`。

---
**当前状态**：`2026-12-12` **已修复**（Sema + CodeGen 两层；同批登记 5 个邻居缺陷 151-155）

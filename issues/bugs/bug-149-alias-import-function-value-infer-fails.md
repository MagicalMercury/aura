---
type: bug_report
module: src/Sema（let 类型推断）
sub_module: 别名 import 的**函数名作为值**被取用时（`let f = lib.double` / `let f: fun(int)->int = lib.double`），Sema 推断不出函数类型 ⇒ 落到 `containsErrorElement` 的提交点拦截，报出**列表文案**的错误
status:
  - pending_fix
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

# [ ] bug-149 —— 别名 import 的函数值取值在 Sema 推断失败，且错误文案指向列表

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

## 3. 根因方向（未定论，本批不修）

- 报错文案来自 `src/Sema/Checker/StmtChecker.cpp:50-58` 的 `elementTypeHint()`
  —— 它是 `containsErrorElement()`（同文件 `:63-81`）在 **let/const/return/赋值提交点**的提示文案。
  也就是说：`lib.double` 的**推断类型里含 `ErrorSemType`**（类型不可知），于是被提交点拦截。
- 文案分支本身是「最外层是 Optional → 专用文案，其余一律列表文案」（bug-123 的既有设计），
  所以这里报出 `[int] = []` **不代表**推断结果是列表 —— 只是「不可知」的通用兜底文案，
  这也是该诊断**极具误导性**的原因（会把人往列表方向带）。
- 需要查的地方：别名 import 的**命名空间成员访问**（`lib.double`，非调用位置）在推断侧
  （`src/Sema/Checker/ExprInferMisc.cpp` 的 member/namespace 分支，或 `CallInfer.cpp` 的导入命名空间分支）
  是否只支持「作为 callee 调用」而不支持「作为值取用」。
  对照：非别名形态 `let f = double` 现在由 **CodeGen** 的 `genIdentifier` 补前缀修好（bug-147 §9.2），
  说明**Sema 侧非别名取值能推出 `FuncSemType`**；别名形态缺的是同一条推断。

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

## 6. 回归验证清单（修复时应覆盖）

- [ ] `mfnv_b_alias.aura` ⇒ `alias=6` / `alias_typed=8` / `local=101` / `local_typed=102`
- [ ] `mfnv_b2_alias.aura` ⇒ `alias=6`
- [ ] `mfnv_main.aura`（非别名）⇒ `fnvalue=6` / `typed=8` **不变**
- [ ] `mfnv_d_local.aura`（本模块）⇒ `local=101` / `local_typed=102` **不变**
- [ ] `mfnv_c_shadow.aura`（局部遮蔽导入函数）⇒ `shadow=5` / `shadow2=6`，产物 `int32_t double_ = 5;` **不变**
- [ ] 全量回归：`aura_tests` + `used/1..6` + 产物 md5 22 + 差分 harness

## 7. 附加资源

- **复现探针**：`scripts/_bug14x_probe/mfnv_b_alias.aura` / `mfnv_b2_alias.aura`
- **依赖模块**：`scripts/_bug14x_probe/mlegacy_lib.aura`（`pub fun double(x: int) -> int`）
- **相关笔记**：bug-147 §9.2（缺陷 B：函数值取值 —— 非别名形态已在批 X 修复）

---
**当前状态**：`2026-12-12` 已登记，**pending_fix**（批 Y 只登记不修）

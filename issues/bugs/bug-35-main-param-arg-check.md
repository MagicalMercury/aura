---
type: bug_report
module: Sema / CodeGen
sub_module: checkFunBody（BodyChecker.cpp）/ genMainEntry（DeclFun.cpp:649-669）
status:
  - fixed
severity:
  - medium
discover_date: 2026-08-30
related_issues:
  - "[[bug-28-main-ret-nonvoid]]"
tags:
  - main
  - param-check
  - sema
  - bad-cpp
---

# 【main 参数形态校验缺失】`fun main()` 无参 / `fun main(a: int)` 非 Io 参数 → genMainEntry 生成 `::aura_main(io)` 参数不匹配 → g++ 坏 C++
[x] **主标题：Sema 对 main 参数形态完全无校验 → CodeGen 恒生成单参数 `::aura_main(io)` → 无参/非 Io 参数 main 全部 g++ 坏 C++**

> **一句话摘要**：`fun main()`（无参）或 `fun main(a: int)`（非 Io 参数）时，genMainEntry（DeclFun.cpp:656/663/659）恒生成 `::aura_main(io)`，而 aura_main 签名与之一致 → 参数个数/类型不匹配 → g++ 坏 C++；Sema 侧（BodyChecker.cpp checkFunBody）对 main 参数形态无任何校验。与 bug-28 同属「main 签名约束缺失」族。

## 1. 调研背景与发现
- **发现时间**：2026-08-30（修复 bug-28 方案 A 时由审查报告附注①指出；review-bug-28 §3「异常与回退」附注 1）。
- **触发场景**：`fun main()`（无参）/ `fun main(a: int)`（参数非 Io）→ 编译（Sema 无约束 → CodeGen 执行 → genMainEntry 恒传 `io` 实参）。
- **影响范围**：任何非「恰好一个 `io: Io` 参数」的 main 形态——无参、多参、非 Io 单参，均走 genMainEntry 生成 `::aura_main(io)` → 与 aura_main 签名不匹配坏 C++。

## 2. 根因分析（Root Cause Analysis）
> **关键链条**：genMainEntry（DeclFun.cpp:649-669）对 main 签名**不做任何假设校验**，同步/异步分支恒生成 `::aura_main(io)`（:659 同步 / :663 异步，callPrefix 拼 `nsName + "::aura_main"`）；funSignature（DeclFun.cpp:273）将 main 改名 aura_main 时按实际参数生成签名 → main 无参时 `void aura_main()`，非 Io 参数时 `void aura_main(int32_t)` 等 → g++ no matching function for call to 'aura_main(Io)'。Sema 侧 `checkFunBody`（BodyChecker.cpp:96-156）只检查函数体（漏 return / bug-28 新增 main 返回类型），**对 main 参数形态零校验**。

### 2.1 代码路径追踪
- **Parser 端**：不涉及（`fun main()` / `fun main(a: int)` 正常解析进 FunDecl.params）。
- **Sema 主根因**：`src\Sema\Checker\BodyChecker.cpp:96-156`（checkFunBody）- 无 main 参数形态校验（bug-28 修复仅补了返回类型约束，参数侧仍空缺；参数注册在 :115-123，无 main 特判）。
- **CodeGen 根因**：`src\CodeGen\DeclFun.cpp:649-669`（genMainEntry）- 恒生成 `::aura_main(io)` 单参数调用；`:656` callPrefix、`:659` 同步分支、`:663` 异步分支——均假定 main 恰好一个 `io: Io` 参数，无实参按形参拼装/校验逻辑。
- **CodeGen 签名侧**：`src\CodeGen\DeclFun.cpp:273`（funSignature）- `if (fn == "main") fn = "aura_main";` 仅改名，参数按实际生成。

### 2.2 关键逻辑细节
- **与 bug-28 的关系**：同属「main 签名约束缺失」族——bug-28 补返回类型约束（本批落地），本条目补参数形态约束（独立缺陷，未修）。修复方向：在 checkFunBody 同一位点（retType 判定旁）加参数校验：main 必须恰好一个参数 `io: Io`（参数类型解析后 `dynamic_cast` / 名称比对 `Io`），无参/多参/非 Io 参数报错。
- **为何现状不崩溃**：正常程序 main 恒为 `fun main(io: Io)`（README 约定），genMainEntry 的固定假设在合法输入下成立；非法形态仅因「Sema 无约束」而漏到 CodeGen 变坏 C++。

## 3. 影响范围（Scope）
- **结论**：非「恰好一个 `io: Io` 参数」的 main 形态（无参 / 多参 / 非 Io 单参）→ genMainEntry 恒传 `io` → g++ 坏 C++。
- **不受影响路径**：正常 `fun main(io: Io)`（单 Io 参数）编译运行；main 返回类型约束（bug-28）已单独拦截非 None 返回。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果（修复前） | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `repro_main_no_param.aura` | `fun main() { }` 无参 main | Sema 干净报错 | ❌ g++ 坏 C++（aura_main() vs aura_main(Io)） | 本条目 |
| `repro_main_int_param.aura` | `fun main(a: int) { }` 非 Io 参数 | Sema 干净报错 | ❌ g++ 坏 C++ | 本条目 |
| `control_main_io.aura` | 正常 `fun main(io: Io)`（对照） | 编译运行 | ✅ 编译运行 | 对照组（不误伤） |

## 5. 修复方案（Fix Plan）
- **修复位置**：`src\Sema\Checker\BodyChecker.cpp`（checkFunBody，与 bug-28 返回类型判定同位点扩展）。
- **修复逻辑**：`decl.name == "main"` 时校验参数形态：
  1. 参数个数必须恰好为 1（`decl.params.size() != 1` → error）。
  2. 该参数类型解析后必须为 Io（`decl.params[0].type` 解析 → 比对 `Io`；无类型标注或类型名非 Io → error）。
  3. 消息风格对齐 bug-28 / 既有漏 return 检查（如 "entry function 'main' must take a single 'io: Io' parameter"）。
- **前置依赖**：无（独立缺陷，与 bug-28 同文件不同判定，可并行/后续排期）。
- **修复方向备注**：若未来支持 `fun main()` 无参入口（合成 io）或 exit code 语义，需同步改 genMainEntry 拼装逻辑——当前方案仅做 Sema 拦截，不改 CodeGen。

## 6. 回归验证清单（Regression Checklist）
- [ ] `repro_main_no_param.aura` / `repro_main_int_param.aura` 修复后 Sema 干净报错
- [ ] `control_main_io.aura` 保持 ✅（不误伤）
- [ ] 与 bug-28 同步验证：`fun main(io: Io) -> int`（返回类型 + 参数双正确）报 bug-28 错误；`fun main(a: int) -> int` 报参数错误
- [ ] `used/1-6.aura` 全量回归（全部 `fun main(io: Io)` 形态不受影响）

## 7. 附加资源与产物
- **复现目录**：`example\used\leakcheck\_repro\main_ret_nonvoid\`（与 bug-28 同目录，新增 `repro_main_no_param.aura` / `repro_main_int_param.aura`）
- **留存产物**：`.gen.cpp` / `.compile.log`（供修复后回归复用）

---
**当前状态**：`2026-08-30` 修复 bug-28 时登记（待修复，独立缺陷）

---

## 8. 2026-11-01 复核补证（feature-21 Phase 2 S7）

- **无 `#const` 对照件**：`fun main() { }` ⇒ `aurac -S` rc=0，但产物自相矛盾：
  ```cpp
  void aura_main() { ::aura_main(io); }   // 定义无参、调用带 io
  ```
- `g++ -std=gnu++20 -fsyntax-only` ⇒ `error: too many arguments to function 'void aura_main()'`。
- 结论：本缺陷仍可复现，优先级维持 high；Phase 2 无关联。

---

## 9. 修复记录（2026-12-09，S7-A 之后批次）

- **修法**：`src/Sema/Checker/BodyChecker.cpp` 的 `checkFunBody`，紧接 bug-28 的「main 返回类型」判定
  之后新增 **main 参数形态**校验（**纯 Sema 拦截，CodeGen 一行未改**）：
  - 参数解析结果在「2. 注册参数」循环里顺带收集到 `mainParam0Type`（复用同一次 `resolveType`，
    避免二次解析把 `undefined type` 等诊断重复报两遍）；
  - `decl.params.size() != 1` ⇒ 报错；
  - 单参但类型不是 `Io` ⇒ 报错（`semTypeFromAuraName` 对内置类型给 `GenericSemType{name="Io"}`；
    类型别名 `type MyIo = Io` 解析后同名 ⇒ 别名亦可识别）；
  - 单参且**无类型标注**（`mainParam0Type == nullptr`）⇒ 报错；
  - 单参但类型解析失败（`ErrorSemType`，`resolveType` 已报 undefined type）⇒ **不重复报**（防级联双诊断）；
  - 消息：`entry function 'main' must take a single 'io: Io' parameter`（风格对齐 bug-28），
    位置指向 main 声明（`error(decl, ...)`，实测 `1:1`）。
- **单测**（`test/sema/test_sema_functions.cpp`，紧跟 bug-28 三条之后）：
  - `SemaFunctions.MainNoParamRejected`（`fun main() { }` ⇒ 有错且含消息）
  - `SemaFunctions.MainNonIoParamRejected`（`fun main(a: int) { }` ⇒ 同上）
  - `SemaFunctions.MainIoParamAccepted`（`fun main(io: Io)` ⇒ 无错，防误伤）
- **影响面处置**：
  - `test/compile_time/test_annotator.cpp:658`（`fun main() { }`）与
    `test/module/test_module_scan.cpp:676`（`#fun main() { }`）：全量跑后**均未变红**
    （前者只走注解器阶段、后者是 `#fun` 元数据体，均不触发 `checkFunBody`）⇒ 按「红才改」原则**不动**。
  - `scripts/f21_p6_b2_probe_io_closure_baseline.aura` / `scripts/f21_p7_q3_implicit_tparam.aura` /
    `scripts/f21_p6_b2_multi/main.aura`：`fun main()` → `fun main(io: Io)`（3 个基线样本）。
  - `example/used/1..6.aura` 全部已是 `fun main(io: Io)`，未动。
  - 附带修 harness：多文件样本原先只链接入口 cpp，而 `kModuleBase`/`kFrameTable`/`kSymbolTable`
    定义在 `aura.meta.cpp` ⇒ `undefined reference to aura_rt::meta::kModuleBase`（**与编译器改动无关**）；
    改为链接生成目录下**全部** `*.cpp`（`scripts/f15_diff_baseline.ps1`，`scripts/` 为 gitignore）。
- **回归原始数字**（2026-12-09）：
  - `cmake --build build` / `cmake --build test/build`：OK
  - `aura_tests`：**1979 / 1979 passed, 0 failed**（1976 + 3 条新单测）
  - 差分 harness（`--root-groups=G1` 由默认值生效）：`PASS=8（全部 behavior-equal, cpp-diff）`、
    `DIFF=0`、`COMPILE_FAIL=0`、`UNRESOLVED=4`（修前 8：`b2_io_closure` / `p7_q3_implicit` /
    `p6_b2_multi` / `p7_s4_w16` 转为 PASS；余 H4–H7 为接口相关预存不可链接样本，**旧轨同样编不过**）
  - `scripts/_f15_hazards/verify.ps1`：**exit 0，8/8 GREEN**
  - `used/1..6`：**6/6**（aurac=0 gpp=0 run=0）
  - md5：S7 起已退役（旧轨基线保留、**未 `-Save`** 覆盖）
- **备注**：§7 登记的复现目录 `example\used\leakcheck\_repro\main_ret_nonvoid\` 已不在盘上
  （`_repro` 下无该目录），本次用等价源码实测：无参 / `a: int` 均 `rc=1` 并输出上述消息，
  `fun main(io: Io)` `rc=0`。

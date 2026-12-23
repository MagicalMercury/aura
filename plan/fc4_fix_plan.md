# fc4 缺陷修复计划（建议稿 v2，2026-12-21，HEAD `86abb1c`）

> 依据：
> - `plan/fc4_bugs.md`（35 项缺陷 + 7 项 legacy；2026-12-14 基线，Linux/g++13.3）
> - `scripts/fc4_repro/`（复现包，66 个 `.aura`）
> - `scripts/fc4_repro_status.md`（**本 HEAD 全量重测**：62 个入口，2026-12-21；Lead 抽测 20 个入口，见 §1.2）
> - 源码只读核对：`src/Sema/Checker/ExprInfer.cpp`、`src/Sema/CanonicalPropagation.cpp`、`src/Sema/Checker/StmtFlow.cpp`、`src/Sema/Checker/MetaMountChecker.cpp`、`src/Sema/Checker/CallInfer.cpp`、`src/CodeGen/{ExprBinary,UnionBoxing,ExprGen,StmtMatch,StmtControl,ExprMethodCall,ExprClosureArgs}.cpp`、`src/Metadata/{SymbolKey.h,CrossModuleContext.h}`、`runtime/builtin/{channel,string,error}.h/cpp`、`runtime/gc/gc.h`、`test/framework/{test_framework.h,test_main.cpp}`、`out.md`、`git show HEAD:plan/CT_ROUND3_FIX_PLAN.md`（§4/§8 裁定口径）
>
> v2 按主人 11 条审查意见修订（对照见 §8）。

## 0. 结论摘要（推荐路线）

- **当前状态**：35 项中 **STILL 26、CHANGED 1（N-02，见下）、CAPABILITY-DOC 8、FIXED 0**；legacy 90–96：**STILL 6 + CHANGED 1（91）+ FIXED 0**。
  - 旧 G1–G7 七族全部仍成立，无一族失效；未发现新家族/新独立缺陷。
  - 两处形态变化：legacy 91 深递归已被调用深度守卫接成 `RuntimeError`（**已缓解**）；**N-02 `range_reverse` 在子代理报告里记为 abort，但 Lead 15s 抽测为 TIMEOUT（仍卡死/极慢）⇒ 按 STILL（卡死）处理**。
- **推荐方案**：**先建回归网（FC4-0）**，不按 35 条逐条修，按「根因层 + 文档/能力清单」分 **10 批**（FC4-0、FC4-1a/1b、FC4-2…FC4-6、FC4-7a/7b）；每批一次派一个子 Agent、串行，批间 Lead 独立复验/提交。
- **推荐顺序**：
  **FC4-0 回归网（先于一切）→ FC4-1a（N-01 独立 gate/修）→ FC4-1b（N-02/N-03/N-25/90）→ FC4-2（G2 期望类型）→ FC4-3（G4 + N-31 比较矩阵）→ FC4-4（G3 + legacy 92）→ FC4-5（G1 派发 + N-05）→ FC4-6（其余坏 C++/命名；N-12/N-29 待裁定）→ FC4-7a（无需裁定文档/诊断小修）→ FC4-7b（裁定后再排）**。
- **三个最值得先做的「统一大缺陷点」**：
  1. **G2 = 期望类型覆盖自身类型**（与 bug-219 的 `MemberAccessExpr` 同族）：`CanonicalPropagation.cpp` 的 `Union` 分支取「第一个 shape 匹配变体」覆盖 `RecordExpr.inferredType`、`GenericSemType` 分支不豁免 `RecordExpr` ⇒ N-10/N-23/N-20 一条链。
  2. **G4 = 比较运算符/字面量缺共用类型表**：`inferBinaryExpr` 只在 record/enum/union 分支检查，`bool/int/string` 跨类型比较直接返回 bool，且无 `GenericSemType T` 的 Comparable 校验（N-31）⇒ N-07/N-11/N-31；整数字面量无 int32 范围校验 ⇒ N-19。建议 Sema 一张比较矩阵 + 字面量范围检查，CodeGen 按同一判据分派（N-31 的 `cmp` 分派与 FC4-5 的 where 派发共用 helper，见批次依赖）。
  3. **G1 = 泛型 `T` 的能力集只在调用点校验、体内没有派发表**：`ExprMethodCall` 的 where-bound AdapterRef 分派只覆盖部分组合（N-06/N-21/N-27）；`CallInfer` 的 `T` 推断不接受 Optional/union/none（N-32）；`MetaMountChecker::matchCount` 把多方法接口的每条 impl 方法各算一次 ⇒ N-05 误拒。

### 本次修订要点（主人 11 条）
1. **FC4-0 真回归网**：每族（G1–G7 + 未归类）至少 1–2 个代表探针**落成 `test/` 永久单测**（当前缺陷用最小 `TEST_XFAIL` 机制先 xfail；修后转正），跑通后才开 FC4-1；并**先实测 aura_tests 基线**（见 §1.1：实测 2349 = 2173 + 176）。
2. **N-01 独立 gate**：`FC4-1a` 先做 N-01 正控探针（验证 `GcRootHandle<Channel<T>*>` 在 awaiter 拷贝/移动不重复注册/不悬垂），通过才动 N-01；`FC4-1b`（N-02/N-03/N-25/90）独立，不被 N-01 阻塞。
3. **N-31 并入 FC4-3**（与 N-07/N-11 共享比较矩阵）；FC4-5 只留 N-06/N-21/N-27/N-32 + N-05。
4. **N-05 归 FC4-5**（§2.2 不再提；只留一句「N-05 归 G1 批」）。
5. **FC4-4 的 `resolveTypeIdentity` 对齐 `CrossModuleContext`/`SymbolKey`**：唯一合格名表示（`./::/裸名` 归一），不造平行 map；FC4-4 = feature-24/out.md 跨模块重构的收尾（批 2），不是替代。
6. **legacy 92 归 FC4-4**（与 N-06 跨模块形态同根，不进 FC4-7）；legacy 93–96 交叉引用 CT_ROUND3 裁定（§2.8 表）。
7. **新增「待业主裁定」清单**（§4，仿 CT_ROUND3 §4；裁定前不开工对应项；N-12、N-26 前置）。
8. **N-35 验收**：声明头返回类型必须是 `Variant<...A*, ...B*>*` 而非 `auto`；`inline` 只作二次保险。
9. **FC4-6 的 N-30 A/B 范围**：单文件/多文件产物都列明变化范围（§3/§5）。
10. **FC4-0 定 md5 三档策略**：零漂移档 / 重设 baseline 档 / 逐条解释档（§3 FC4-0 与各批验收列）。
11. **FC4-7 拆 7a（无需裁定的文档/诊断小修）/ 7b（待裁定后再排）**。

## 1. 当前状态复核

### 1.1 aura_tests 基线实测与 2173→2349 差异归因（FC4-0 第一件事的预核）

- **Lead 2026-12-21 实测**（HEAD `86abb1c`，`build`/`test/build` 已重建）：`test/build/aura_tests.exe` = **2349 tests, 2349 passed, 0 failed**（EXIT=0）。
- **2173 的出处**：是 **2026-12-16 feature-24 P0 冻结基线**（`issues/features/feature-24-progress.md` 批 0；page `2111→2173` 为 CT 批 D–G 的 +62；见 `plan/cross-module-metadata-refactor-plan.md` §10.4 与 `out.md` §七）。它不是「CT_ROUND3 结束时的最新数字」，也不是当前值。
- **2173 → 2349 的 +176 来源（已核实）**：`git diff 7334873..HEAD -- test` = **+176 TEST / −0 TEST**（基线提交 `7334873` = 批 0 冻结）。逐提交 `+TEST` 统计：feature-24 批 1–11：`49c3d70` +23、`b08825c` +11、`a33391b` +36、`432f588` +16、`555a284` +8、`0ab5763` +17、`c5171d4` +2、`36d452a` +12、`a4542af` +9、`12c1351` +12；bug 修复：`2a03482` +3、`30091a7` +4、`5ed4569` +13、`c165542` +3、`8747fda` +2、`57c3bd8` +7。逐提交行级合计 178（含 2 行跨文件迁移/改名），净增 **176**。
- **结论**：2349 是当前实测值、与 2173 的差额有归因、**不是沿用旧数字**；FC4-0 仍须「重建 `build`/`test/build` → 重跑并冻结基线 → 把本归因写入基线记录」（`scripts/fc4_baseline.md`），并在每次批后更新计数（只增不减核对）。

### 1.2 Lead 独立抽测（20 个入口，2026-12-21）

| 抽样项 | Lead 实测 |
|---|---|
| N-01 `x_g1_chan_awaiter` | GEN=0 / RUN=`-1073741819`(0xC0000005) 崩 ✅ |
| **N-02 `range_reverse`** | GEN=0 / RUN=**TIMEOUT（15s 未返回）**；报告称 `0xC0000409` abort ⇒ 按**仍卡死**处理（不采信「不再 hang」） |
| N-02 `range_neg_step` | RUN=0，`desc=[] \| asc=[0 2 4 ]`（负步长静默空）✅ |
| N-03 `string_slice_oob` | RUN=`-1073740791`(0xC0000409) + stderr `slice: out of range (start=3, len=100, length=6)` ✅ |
| N-05/N-06/N-10/N-11/N-15/N-20/N-22/N-32/N-33/N-34/N-35 | GEN=1，关键错误与报告一致 ✅ |
| N-07 | RUN=0：`b_eq_i=true b_lt_i=true chain=true zero_lt_true=true` ✅ |
| N-19 | RUN=0：`a=-2147483648 b=0 c=-1` ✅ |
| N-25 | RUN=`-1073741675`(0xC0000095) ✅ |
| N-31 | RUN=0：`generic_eq=false` ✅ |
| legacy 91 | RUN=1 + `Unhandled error: [RuntimeError] stack overflow: call depth limit exceeded` ✅（已缓解） |

> N-02 修复验收以「`range_reverse` 正常结束且输出 `n=0`」为准，不依赖 hang/abort 形态。

### 1.3 家族分布（按 `plan/fc4_bugs.md` 的 G1–G7）

| 家族 | 条目 | 当前状态 |
|---|---|---|
| G1 泛型域 lowering | N-05/06/21/27/31/32 | 6/6 仍成立（N-27 为能力/误拒）；**N-31 本轮移入 FC4-3、N-05 归 FC4-5** |
| G2 期望类型驱动发射 | N-10/20/22/23 | 4/4 仍成立 |
| G3 跨模块类型身份 | N-33/34/35（+ legacy 92） | 3/3 仍成立 |
| G4 运算符/内置签名检查 | N-02/07/11/19/24 | 3 STILL + N-24 诊断能力 + N-02 卡死；**N-31 并入本族** |
| G5 Runtime 安全边界 | N-01/03/25 | 3/3 仍成立；legacy 91 已缓解、90 仍崩 |
| G6 生成代码限定名 | N-15/30 | 2/2 仍成立 |
| G7 文档-实现漂移 | N-16/17/18/24/26/27/28/36 | 8/8 仍缺/文档未改 |
| 未归类 STILL | N-08/09/12/13/14/29 | 6 项（channel 视图/union、协程 impl、诊断、泛型 match 模式） |

## 2. 统一缺口再评估（按根因机制合并）

### 2.1 G2（N-10/N-20/N-23；+N-22）——期望类型覆盖自身类型（FC4-2）

**证据（当前源码）**：
- `src/Sema/CanonicalPropagation.cpp:200-228`：`UnionSemType` 分支对 `RecordExpr` 取**第一个 shape 匹配的 record 变体**并下钻；`RecordExpr` 分支（:282-301）随后把 `inferredType` 写成该变体 ⇒ 具名 `B{...}` 被改写成 `A` ⇒ `genRecordExpr` 生成 `gc_alloc<A>` + `_raw->b`（N-10/N-23：return/let/形参/列表元素/三元/三成员联合同一路径）。
- `src/Sema/CanonicalPropagation.cpp:181-184`：`GenericSemType` 分支只豁免 Identifier/IndexExpr/MemberAccess，**不豁免 `RecordExpr`** ⇒ 泛型实参位 `id(A{...})` 的 `inferredType` 被写成未绑定 `T` ⇒ `genRecordExpr.getCanonical()` 返回空 ⇒ designated init `({.n=...})`（N-20）。
- 与 bug-219 同族：**表达式真实类型由自身决定；期望类型只做兼容检查/写符号表，不覆盖节点**。

**推荐修法（单点）**：
1. `CanonicalPropagation.cpp`：所有目标类型分支对「具名 RecordExpr（`!e.typeName.empty()` 且 `inferredType` 已是带 canonicalName 的 RecordSemType）」**不改写节点类型**；`UnionSemType` 分支按节点自身 record 身份匹配变体；匿名 record 保持原逻辑（仍要求期望类型）。
2. `UnionBoxing.cpp:555-642 genUnionBoxingImpl`：变体索引选择读 `inferredType`（豁免后即自身类型）；`ExprGen.cpp:863-900 genRecordExpr.getCanonical` 用 `inferredType`/`e.typeName` 兜底。
3. 回归：N-10（g3/h1/let_literal）、N-23（l1；l2 对照）、N-20（g1）全部 compile+run；`example/` 23 产物 A/B（预期零漂移，差异逐条解释）；全量 aura_tests。

**N-22（闭包返回闭包）**：不是同一传播点（返回位对 FuncSemType 值的 lowering）。放 FC4-2 尾段：`genFunExpr`/`genReturnStmt` 对「闭包体 return 闭包字面量」按返回 FuncSemType 生成 `CallableObj` 包装（可复用 bug-219 的 `fillFnRefSpec`/`genFnRefCallableObjValue`/`genCallableObjValueWrap`）；若范围超预期，Sema 先给干净诊断并提示命名工厂，另立 issue。

**执行结果（FC4-2，2026-12-22，Lead 已独立复验）**：`src/Sema/CanonicalPropagation.cpp` 新增 record 身份判据（`canonicalName`/`resolvedName`）：具名 RecordExpr 在 Generic 未绑定 T / 已解析泛型 / Union（按自身身份匹配变体）/ Optional 元素 / RecordSemType 目标位均不再被覆盖 inferredType，仅在身份一致时下钻字段；匿名 record 保持原逻辑；`UnionBoxing`/`ExprGen` 无需兜底。N-22 实际根因落在 `src/CodeGen/StmtLet.cpp`：`isCallableObjReturningCall` 扩展识别「函数类型值调用且结果为具体 FuncSemType」（Identifier 的 CallableObj 值 / 成员或下标形态 / record 函数字段调用），let/const 存成带类型 `CallableObj<...>*` FrameSlot，后续 `f(1)` 走 `.get()->invoke`；`genConstStmt` 的 `initIsOldLambda` 排除调用点守卫 IIFE 前缀。探针：10（h1 `ok`、g3 `A 5`/`B hi`、let_literal `ok`）、20（`n=q`）、22（`r=6`）、23（l1/l2 `ok`）；新增 7 TEST（`CodeGenFc4G2`），N-10/N-23 xfail 转正（14→12）；全量 **2391/2379/0/12/0**；used 6/6；md5 档 A 与 `scripts/_tmp/fc4_b1b_ab/` 23/23 全同。详见 `scripts/fc4_baseline.md` §10。

### 2.2 G4（N-07/N-11/N-19/**N-31**/N-24）——Sema 比较矩阵 + 字面量范围（FC4-3）

**证据**：
- `src/Sema/Checker/ExprInfer.cpp:666-726`：比较运算符只在 record、enum、union 逐变体处检查；对 `bool/int/string` 组合与 `GenericSemType T` 直接落到 `if (op == ...) return boolType();`（:710-716）⇒ `true == 1`、`1 < 2 < 3`、`1 == "a"`、`"a" == true`、泛型 `a == b`（N-31）全部放行。
- `N-11`：`Optional/union` 与具体值比较同样落「返回 bool」；CodeGen `ExprBinary.cpp:121-152,268-309` 只对 record（Comparable）/string（string_eq）特判，其余裸 C++ 运算 ⇒ `a.get() == 5`。
- `N-31`（并入本批）：`inferBinaryExpr` 对 `GenericSemType T` 无 Comparable 约束校验（无 `where` 也不报错）；`ExprBinary.cpp:121-152` 的 Comparable 适配器分派只判 `RecordSemType` 左右 ⇒ `T` 落裸 `==`（指针比较，`generic_eq=false`）；而 `<` 等已有泛型 cmp 路径（`ExprBinary.cpp:32-37 isUnboundGenericInScope` 与 `genMethodCall` 共用）。
- `N-19`：`IntLiteral` 由解析阶段按 int64 存，Sema 无 int32 范围检查；CodeGen 以 `int32_t` 接收截断；编译期 `#()` Evaluator 的溢出检查未生效。
- `N-24`：`builtins/path.aurai` 只有两参 `join`；3 参报 `undefined identifier 'path'`（内置 arity 失败归错）。
- **N-05 不在本批**：它是 `MetaMountChecker::matchCount` 计数去重，归 FC4-5。

**推荐修法**：
1. Sema 新增集中比较判定 `checkComparison(op, lt, rt)`（放在 `inferBinaryExpr` 比较段前）：
   - 允许：int/float 数值互比；bool 仅与 bool（建议只 `==/!=`；`<` 等拒绝，与既有测试/文档核对）；string 仅与 string（`==/!=` 走 `string_eq`；有序比较暂拒或按文档）；enum 仅同 enum `==/!=`（已有）；record 同类型且 impl Comparable（已有）；union 与 union 逐变体（已有）；**`GenericSemType T`**：若 `where` 约束含 `Comparable`（含 `Comparable<T>`）则允许 `==/!=`/`<` 等（`==/!=` 走 `cmp` 的 equal/ne），**无约束则报错**（与 N-31 合流；诊断提示 `where { T impl Comparable<T> }`）。
   - 拒绝：`bool`/`int`/`string` 跨类；`Optional`/union 与具体值（N-11，诊断提示 `is_none()`/`unwrap()`/`match`）；接口视图按文档决策（建议先拒/明确提示）。
   - CodeGen `ExprBinary` 与 Sema 同口径：string→`string_eq`、record→Comparable 适配器、enum→裸比较、数值→裸运算、**泛型 T 的 `==/!=` → where-bound 适配器 `equal/ne`**（复用现有 `ExprMethodCall`/`genMethodCall` 的 `implAdapterRef` 分支与 bug-220 的 `adapterRefTraitName`；FC4-5 再把同一逻辑提成公共 helper，FC4-3 先做最小可用实现并写测试锁住）。
2. N-19：Sema `IntLiteral` 推断（及编译期 Evaluator 算术）做 int32 范围校验；注意 `-2147483648` 表示（允许「一元负号 + 2147483648」= INT_MIN，或要求写 `-2147483647 - 1`——实现时定并写测试/诊断）；诊断建议 `integer literal out of range for 'int'`（含 `overflow` 词，对齐 README 承诺）。
3. N-24：实现 variadic 或至少把错误定位到 `path.join` 参数个数（**待裁定，见 §4 ⑤**；FC4-3 只做「已裁定」后的那一种；未裁定前该项不开工，N-07/N-11/N-19/N-31 不受影响）。
4. 回归：FC4-0 的 xfail 代表测试转正 + `example/used` 中依赖旧宽松行为的源码盘点（逐条核对）。

### 2.3 G3（N-33/N-34/N-35 + legacy 92）——跨模块类型身份收尾（FC4-4）

**证据（当前源码）**：
- N-33：`src/CodeGen/StmtMatch.cpp:208-221` 的 `TypePattern` 用 `C.typeSys->mapNamedType(tp->typeName)`（本地名表）与 `variantCppTypes` 做字符串比对 ⇒ 跨模块 `lib.U` 的 `A a`/`B b` 匹配不上 ⇒ `cond="false"`、绑定未生成；Sema 穷尽性（`StmtFlow.cpp:380+`、`ExprInferMisc.cpp:660+`）同用本地表 ⇒ 无 `_` 误报 E014。
- N-34：`lib.Color.Red` 模式被 `StmtFlow.cpp:395-413 / enumVariantNameOfAccess` 与 `StmtMatch.cpp:180-194`（只认 `id->name == enumRawName` 的 `Color.Red`）当普通 MemberAccess 链 ⇒ 穷尽性误报/生成 `lib->Color->Red`；裸 `Red` 正常。
- N-35：`pub fun mkA() -> A | B` 返回类型拼写退化为 `auto`（头 `auto mkA();`）且定义落头文件无 `inline` ⇒ multiple definition。对照：返回 `A`/`Optional<int>`/`int|string` 正常。
- legacy 92（跨模块 `str(对象 impl Stringer)`）：`str` 内置检查识别 impl 的接口身份时未走跨模块身份（报 `'str' expects ... implementing 'Stringer'`）——**归本批**（与 N-06 跨模块形态同根），不进 FC4-7。
  - **2026-12-22 FC4-4 复核更正**：探针 `scripts/fc4_repro/92_legacy_xmod_stringer/a.aura:4` 原文为 `pub fun (self P) to_string()`，**漏写 `impl Stringer`**；按 READMEs/07 §7.4 用户 record 必须显式 impl，`str(p)` 报错是预期行为（同源码单文件也报同错）。补 `impl Stringer` 后跨模块 `str(p)` 在 HEAD 即可编译运行输出 `P(9)`（非别名/别名 import 各形态均通过），既有 `CodeGenCrossModule.ImportedStringerImplVisible` 已覆盖。**结论：legacy 92 是探针缺陷/误报，不是产品缺陷**；FC4-4 不做产品改动，只补显式 impl 正/负回归测试。

**推荐修法（单源、对齐既有跨模块元数据设计）**：
1. **唯一身份表示用 `CrossModuleContext`/`SymbolKey`**（`src/Metadata/SymbolKey.h`：`SymbolKey{modulePath, name}`；`alias.name`/`alias::name`/`ns::name` 只是「拼写」，只能由 `SymbolSpeller`/`CrossModuleContext::cppName` 产出，判等查表一律用 `SymbolKey`）。**不得在 StmtMatch 加字符串比对补丁，也不得新造平行 map**。
2. `resolveTypeIdentity`（名字可放在 `ModuleView`/`CgModuleEnv` 的既有 helper里）：内部直接调用 `CrossModuleContext::resolveTypeName(fromPath, 拼写)` / `ModuleView::resolveTypeName`（现成：`CgModuleEnv::resolveIfaceKey` 已这样用）→ 返回 `SymbolKey`；`./::/裸名` 归一由 `SymbolKey`/`SymbolSpeller` 统一完成。FC4-4 是 **feature-24 / `out.md` 审查通过的跨模块元数据重构的收尾（批 2）**，不是替代方案；`StmtMatch` 与 Sema 穷尽性都消费同一个 helper。
3. `StmtMatch` TypePattern：按 `resolveTypeIdentity(tp->typeName)`（或能拿到 Sema 解析后的 SemType 身份）在变体表里按 `SymbolKey` 比对；`StmtFlow`/`ExprInferMisc` 的穷尽性用同源 helper；`mapNamedType` 仅保留作 C++ 拼写输出。
4. enum 变体访问归一：`lib.Color.Red`（`MemberAccess(MemberAccess(lib, Color), Red)`）、`Color.Red`、`Red` 统一为「enum 的 `SymbolKey` + 变体名」的 helper（Sema `enumVariantNameOfAccess`/穷尽性 与 CodeGen `StmtMatch` 常量分支共用）；检查 `isMatchExhaustive` 对限定形态不再误报。
5. N-35：声明/定义两侧统一用 `mapSemType(resolveType(返回类型))`（含 record 变体的 `recordClassName`）；**验收判据：生成头里的函数声明返回类型必须是 `aura_rt::Variant<aura_mod_...::A*, ...::B*>*`（不再是 `auto mkA();`）**；`inline` 只作二次保险（若仍落头），不得用 inline 掩盖 `auto`。
6. legacy 92：`str` 的内置 impl 检查（`hasIface`/`recordImplIfaces_` 或 `ModuleView` 的同源查表）按 `SymbolKey` 走跨模块解析；补 compile+run 测试。
7. 回归：N-33/34/35 + legacy 92 探针 + 既有跨模块 match/union 测试（`same_file`/`ok_bare` 对照不回归）；`ModuleSummary` 若缺「枚举变体表/union 变体身份」事实，按 `out.md` 的 `ModuleSummary` 设计补导出事实（不要把身份逻辑留在 CodeGen 本地表）。

### 2.4 G1（N-06/N-21/N-27/N-32 + N-05）——泛型 `T` 的能力派发层（FC4-5）

> N-31 已移入 FC4-3（比较矩阵）；N-05 明确归本批。FC4-3 先实现 N-31 的「Sema 校验 + 最小 cmp 分派」，FC4-5 把 where 派发提成公共 helper 时承接它。

**证据**：
- N-06：`ExprMethodCall.cpp:1198-1250` 已有 where-bound AdapterRef 分派，但 `ifaceMethodHasAdapterImpl(b.name, e.method)` / `adapterRefTraitName(b.name)` / `boundTrait<T>` 对 `Comparable<T>`、用户泛型接口 `Cmp<int>`、跨模块 `w.Named` 未命中 ⇒ 退回成员调用 `a.cmp(b)`（未定义/链接失败）。
- N-21：`StmtControl.cpp:505-518` 的 `iterIsIterator` 只认 `GenericSemType` 名含 Iterator/Interface/Record impl；裸 `GenericSemType{T}` 不认 ⇒ `for (auto v : *it)`。
- N-27：Sema 方法查找不把 record 上 `impl Iterator` 的桥接方法（`collect/map/filter`）视为可用 ⇒ E013；for-in 的 record impl 路径已支持（`StmtControl.cpp:513-517`）。
- N-32：`CallInfer.cpp` 的泛型实参绑定（`genericMap`/`collectGenericMapping` 等）对裸 `T` 绑定 `Optional<int>`/union/`none()` 时 `isAssignable` 失败（`expected '<T>'`）；形参写 `Optional<T>` 的对照可用。
- N-05：`src/Sema/Checker/MetaMountChecker.cpp:166-175` `matchCount` 按 `ImplRef` 条数（每个 impl 方法一条）计数 ⇒ 多方法接口 where 误报 does not implement。

**推荐修法（统一层）**：
1. **Sema where 能力查询**：从 `currentDeclWhere_` 解析 `T` 的约束集合（接口身份 + 泛型实参映射），供 `inferMethodCall`（接口方法/桥接方法）、`inferBinaryExpr`（N-31 的比较约束——已归 FC4-3，共用此 helper）、`for-in`（Iterator 约束）共用。
2. **CodeGen 单一派发入口**：把 `ExprMethodCall` 的 `implAdapterRef` 分支与 `genMethodCall` 的泛型 cmp/to_string 分派抽成公共 helper `genWhereBoundCall`（接口身份 + 泛型实参映射 + `ifaceMethodHasAdapterImpl` + `adapterRefTraitName`，全部按 `SymbolKey`），让：
   - 方法调用（N-06）→ 接口适配器（内置 `Comparable`/用户泛型 `Cmp<int>`/跨模块 `w.Named` 都支持）；
   - for-in（N-21）→ `Iterator<T>` 约束走 `next()`/视图协议（与 record impl 同源）；或 Sema 拒绝并提示先转视图（推荐前者，能力）；
   - 桥接方法（N-27）→ Sema 允许 record（impl 内置接口）直接调用；CodeGen 先 `genRecordToViewIIFE` 转接口视图再调用（与 for-in record impl 同源）。
3. **N-32 推断**：`CallInfer` 的泛型绑定规则允许裸 `T` 绑定任意具体 SemType（含 `Optional<X>`/union/`none()`）；对 `none()`（`Optional<error>`）做最小占位/延后推断（不因元素未知拒绝）。
4. **N-05**：`matchCount` 改为按 distinct impl 声明/一次 impl 目标去重（或只统计不同 impl 声明数量），不再按方法条数；补 Sema 测试（多方法接口 where 通过、单方法保持）。
5. 回归：FC4-0 的 xfail 代表测试转正；`where`/泛型既有测试不回归；`example/` 23 产物 A/B 预期零漂移（若有差异逐条解释）。

### 2.5 G5（FC4-1a：N-01；FC4-1b：N-02/N-03/N-25/90）——Runtime 安全边界

**N-01（P0，独立 gate 批 FC4-1a）**
- 证据：`runtime/builtin/channel.h:213-214`（`send_awaiter { Channel* ch; }`）与 `:259-260`（`recv_awaiter { Channel* ch; }`）是裸 `Channel*`；`Channel` 是 `GcObject` 可被 compact 搬移；挂起协程的 awaiter 在协程帧里、GC 不扫描不更新 ⇒ `await_resume` 用旧地址（4 个探针全崩 `0xC0000005`）。
- 候选修法（批次内**先 gate**）：把 `send_awaiter::ch`/`recv_awaiter::ch` 改为 `GcRootHandle<Channel<T>*>`（`runtime/gc/gc.h:98-131` 已支持 Ref/Value 模式与拷贝/移动语义），`await_ready/await_suspend/await_resume` 用 `ch.get()`；`receive()/send()` 构造处同步调整。
- **FC4-1a Gate 流程（必须先通过）**：
  1. 写最小正控探针：验证 `GcRootHandle<Channel<T>*>` 作为 awaiter 成员/值被**拷贝与移动**进协程帧时不重复注册、不悬垂；`gc_force()` compact 后 `await_resume` 读到新地址（`channel<int>` 与 `channel<string>` 两形态；用现有 N-01 4 探针 + 一个最小 C++/aura 探针）。
  2. Gate 通过 → 实现 N-01；Gate 不通过 → **停手回报**，给备选评估（`Channel` pinned/不可移动，或帧槽/根注册协议方案），**不阻塞 FC4-1b**（P0 中确定的 N-02/N-03/N-25/90 先走）。
- 验收：N-01 4 探针（`x_g1`/`x_g2`/`p8`/`r1`）正常输出（`v=7`/`a=hello,b=world` 等）；FC4-0 的 N-01 xfail 测试转正。
- **执行结果（FC4-1a，2026-12-21，Lead 已独立复验）**：N-01 实际含 3 条根因——A. awaiter 裸 `Channel*`（改 `GcRootHandle<Channel<T>*>`，Global）；B. 协程帧形参在首次 resume 前未根化（`runtime/task.h` promise 模板构造在 `initial_suspend` 前登记 `paramRoots_` RootFrame：GC 指针 / 接口视图 `.self` / Any `.v.p`；根因 B 是 N-01 之外的新独立缺陷，Lead 裁定并入本批用纯运行时修法，不改生成码文本）；C. `try_flush` 裸 `this` 跨嵌套 resume+compact（入口加 `GcCompactSuspendGuard`）。4 探针全过（`v=7`/`a=hello,b=world`/`n=10000 s=49995000`/`x=7 p=42`）；新增 15 个 TEST（7 Gate + 6 形参根正控 + 2 N-01 端到端）；全量 2380/2365/0/15/0；md5 档 A 零漂移（23 产物 md5 全同）。详见 `scripts/fc4_baseline.md` §8。

**N-02（FC4-1b）**
- 证据：`src/CodeGen/StmtControl.cpp:473-499` 的 `range()` for-in 特判：2 参 `std::views::iota(start,end)`（`start>end` 不终止）；3 参 `for (var = start; var < end; var += step)`（负步长不进循环）；而 `ExprCall.cpp:369-376` 已用 `make_range`（`runtime/builtin/iterator.h:154-158` 的 `RangeIter` 支持负步长与空区间）——两处实现分裂。
- 推荐修法：删掉/统一 for-in 的 range 特判，直接走 `make_range`（或等价的 step 符号条件）；`StmtSync.cpp:265/270/437` 的另外两处 `iota` 特判同修。**负步长语义业主已裁定（§4 ⑧，2026-12-21）：支持倒序**（`range(10,0,-2)` → `10 8 6 4 2`；`range(0,6,2)` → `0 2 4`）；2 参 `range(5,2)` 应为空（输出 `n=0`）；**`step == 0` 不得死循环**（Lead 定：`make_range` 收到 step==0 抛可捕获 `RuntimeError: range step cannot be 0`，与 Python `range(...,0)` 报错一致；补单测）。`RangeIter::nextFn` 已有负步长/空区间判定，但 `step_==0` 的 else 分支仍会死循环（`cur_ <= end_` 仅对 start<=end 成立），必须一并守卫（Sema 仍可对字面量 0 步长早报，但运行时兜底不可省）。
- **执行结果（FC4-1b，2026-12-21，Lead 已独立复验）**：N-02 三处 range 特判（`StmtControl.cpp`、`StmtSync.cpp` 两处，补齐 StmtSync 3 参）统一发 `aura_rt::make_range_for<int32_t>`（`range_has_next` 共享判据 + 零分配 `RangeForView`；`make_range`/`make_range_for` step==0 抛 RuntimeError；参数构造时求值一次）；N-03 `string.cpp` slice 越界改抛 `IndexError`（溢出安全比较）；N-25/90 `error.h` 新增 `int_div`/`int_mod`，`ExprBinary.cpp` 仅两侧 `PrimSemType::Int` 时发 helper（float 除法不变）。探针：02 `n=0`、`desc=[10 8 6 4 2 ]`/`asc=[0 2 4 ]`；03 `caught=IndexError`+`alive`；25 未捕获 `RuntimeError` rc=1（非 0xC0000095）；90 `caught=RuntimeError`+`still alive`。全量 **2384/2370/0/14/0**；used 6/6；md5 档 B：新基线 `scripts/_tmp/fc4_b1b_ab/`，旧→新 11 个文件仅 range 循环头 / int_div/int_mod 文本差异（输出行为不变），`example/test.aura` 源 md5 不变；READMEs/07、08 已补 range 语义。详见 `scripts/fc4_baseline.md` §9。

**N-03（FC4-1b）**
- 证据：`runtime/builtin/string.cpp:527-533` 越界 `fprintf + std::abort()`；对照 list slice 走可捕获 `IndexError`（`runtime/builtin/error.h:27-33 make_index_error`）。
- 修法：改 `throw make_index_error("slice out of range (start=..., len=..., length=...)")`；确认 `try/catch` 可捕、`s.slice(-2,2)` 同样；回归 list slice 行为。

**N-25/90（FC4-1b）**
- 证据：`ExprBinary.cpp:311-317` int `/` `%` 直接生成 C++ 裸 `(a / b)`；`INT_MIN / -1`/除零 → 原生异常（`0xC0000095`/`0xC0000094`）。
- 修法：CodeGen 对 int `/` `%` 发射 runtime helper（如 `aura_rt::int_div`/`int_mod`）：`b==0`/`a==INT_MIN && b==-1` 抛可捕获运行时错误；float 除法不变。
- legacy 91：`CallDepthGuard` 已生效（`RuntimeError`，rc=1），**不需改**。

### 2.6 G6（N-15/N-30）——生成代码限定名（FC4-6）

- N-15：单文件模式用户函数放全局命名空间 ⇒ `fun div` 与 libc `::div` 冲突（`ambiguating new declaration of 'int32_t div'`）；多文件模式有 `aura_mod_<stem>` 正常。
- N-30：`ExprClosureArgs.cpp:290-330` 生成的 `__fnval_N::__invoke` 内调用用户函数 `fwd = spec.fnNs + "::" + namedFnCppName(...)`（`fnNs` 空/本地时是裸名）⇒ 命中 `CallableObj::desc()/invoke` 成员，`fun desc`/`fun invoke` 坏 C++。
- 推荐修法：
  1. 统一「用户声明命名空间」：单文件也生成模块命名空间（`aura_mod_<stem>` 或统一 `aura_user`），或所有用户符号引用统一走已限定 C++ 名 helper；同时解决 N-15 与 N-30 的裸名问题。
  2. `__fnval_`/`__mv_`/`__ctorref_` 内对用户函数的转发名统一「`fnNs::` + 名字」（本地模块也显式命名空间限定）；用户 `desc`/`invoke` 调用点全部走该 helper。
  3. **A/B 变化范围（验收必须列明）**：单文件产物（N-15 命名空间）与多文件产物（N-30 的 `__fnval_` 转发名从裸名 → `aura_mod_x::name`，凡是含函数值包装/`__fnval_`/`__mv_`/`__ctorref_` 的产物都可能变）都需列出逐文件差异清单与理由；`example/` 若多数文件含函数值包装，受影响面以实际扫描为准（FC4-0 的 md5 策略定为「档 B：预期漂移且重设 baseline」）。

### 2.7 其余未归类 STILL（FC4-6）

| 项 | 现状/根因 | 建议 | 备注 |
|---|---|---|---|
| N-08 `channel<接口视图>` | send 实参/接收侧视图值 `->` 问题（`channel.h` 模板 T=视图值） | send 实参 record→view；接收侧按视图值 `.` 访问（与 `[Shape]`/`let v: Shape` 同源） | 无裁定 |
| N-09 `channel<union>` | `send(1)`/`send("a")` 未装箱成 `Variant<...>*` | `send` 实参按 T=Union 走 `genUnionBoxing`（与 `[int\|string]` 元素同源） | 无裁定 |
| N-12 协程化 impl 方法 | impl 方法体含 `io.*` → 成员 `task<T>` vs 适配器 `T` 签名不一致 | **已裁定（§4 ①，2026-12-22）：等 feature-19，FC4 不做** | 裁定前不开工 |
| N-13 `str(Optional<enum>.unwrap())` | 诊断 `got 'auto'` | 修 `str` 内置检查的 SemType 还原（unwrap 后 enum 类型），或诊断输出真实类型名 | 无裁定 |
| N-14 泛型 enum | 报 `undefined type 'T'`，文档承诺专属文案 | 在 `resolveType`/声明检查提前报专属文案（对齐 README §3.2） | 无裁定 |
| N-29 match 泛型模式 | Parser TypePattern 不支持 `Optional<int> p =>` | **已裁定（§4 ⑦，2026-12-22）：按 READMEs；READMEs 无限制则支持泛型模式（扩展 TypePattern 解析 `<...>`）** | FC4-6 开工 |

### 2.8 G7（FC4-7a 无需裁定 / FC4-7b 待裁定）+ legacy 93–96 交叉引用

**FC4-7a（无需业主裁定；文档/诊断小修，独立成批）**：
| 项 | 建议 | 备注 |
|---|---|---|
| N-18 `sync.Channel<int>(cap)` 诊断 | 特判该写法，提示 `let ch: sync.Channel<int> = sync.Channel(cap)` | 只改诊断，语义不变 |
| N-28 NaN 格式 | `str(float)` 格式化把 NaN 归一 `nan`（保留 `-inf`/`inf` 区别） | 小实现 |
| legacy 94 metadata List 文档 | 同步文档（`#reflect.metadata()` 返回 List） | 交叉：CT_ROUND3 BUG-C 批 F 已改文案，本轮只核对/同步，不重复修 |
| legacy 95 `\|>` 文档 | 同步文档（`\|>` 明确拒绝；READMEs/02-lexical.md §2.4 运算符表删除/注明） | 交叉：CT_ROUND3 裁定②(b) 已裁定拒绝 + 从 README 删运算符表，本轮只核对，不重复修 |

**FC4-7b（待业主裁定后才开工；见 §4）**：
| 项 | 待裁定内容 | 推荐 |
|---|---|---|
| N-26 `channel.receive()` 关闭返回 0 vs 文档 Optional<int> | 改 `Optional<T>`（影响面大） vs 文档改当前 `T`+关闭语义 | 推荐文档改当前语义 + 明确关闭行为；改 Optional 另立 feature |
| N-16 `int(float)`/`float(int)` | 补实现（定截断/floor 语义） vs 文档明确不支持 | 推荐补（小、常用） |
| N-36 类型前向引用 | 两遍类型收集（实现） vs 文档写顺序约束 | 推荐两遍收集（若成本可控），否则文档 |
| N-24 `path.join` variadic | 实现 variadic vs 文档改两参 + arity 诊断 | 推荐先文档 + arity 诊断（小）；variadic 另立 |
| N-17 `str(接口视图)` | 按 impl `to_string` 分发（能力） vs 文档写明限制 | 推荐文档写明（能力另立） |

**legacy 93–96 交叉引用 CT_ROUND3（不重复修）**：
| legacy | 内容 | CT_ROUND3 既有裁定/口径 | 本轮处置 |
|---|---|---|---|
| 93 | `throw { ..., code = 404 }` 自定义字段 | `bug-191` 归 **feature-23**（CT_ROUND3 批 A 裁定①移出本轮） | 不重复修；只做文档/索引交叉引用 |
| 94 | `#reflect.metadata()` 返回 List | CT_ROUND3 BUG-C 批 F 已改文案 | 只核对/同步文档（见 FC4-7a） |
| 95 | `\|>` | CT_ROUND3 裁定②(b)：Sema 明确拒绝 + 从 READMEs/02-lexical.md §2.4 运算符表删除 | 只核对文档是否已改（见 FC4-7a），不重复修 |
| 96 | spawn 体不能 `throws` | CT_ROUND3 裁定⑤：**待业主重新裁定**（原「应当支持」前提已不成立；建议改诊断文案+文档） | 不重复修；与 CT_ROUND3 裁定⑤ 同步等业主；本轮只文档 |

> 注：legacy 92 归 FC4-4（跨模块身份），不进 FC4-7；legacy 90 与 N-25 同根（FC4-1b）；legacy 91 已缓解。

## 3. 修复批次（v2，每批一个子 Agent；批间 Lead 独立复验/提交）

### 3.1 FC4-0：回归网 + 基线（**先于 FC4-1，全绿后才开 FC4-1**）

**内容**：
1. **实测冻结基线（第一件事）**：重建 `build`/`test/build`/`runtime/build`（`no work` 核对）→ 跑 `test/build/aura_tests.exe` 实测（当前 2349/2349/0）→ 记录 **2349 = 2173（12-16 feature-24 P0 基线）+ 176（git diff 7334873..HEAD -- test，+176 TEST/−0 TEST；归因见 §1.1）** 到 `scripts/fc4_baseline.md`；同时记录 `used 1..6`、`example/test.aura` md5（`5f1760a5a360f4139d176434775abddd`）、example 23 产物 A/B 基线（`scripts/_tmp/b217b218_lead_ab/`）。
2. **最小 xfail 机制（测试框架）**：`test/framework/test_framework.h`：`TestCase` 加 `bool xfail`（或等价）；新增 `TEST_XFAIL(suite, name)`（复用 `registerTest` 带 xfail）。`test/framework/test_main.cpp`：xfail 失败计 `xfailed`（不计 failed）；xfail 通过计 `xpassed` 并报失败（提示移除 xfail）；保持 `--filter=Suite` / gtest 兼容输出/`--gtest_list_tests` 行为。改后先跑全量确认 0 failed（现有测试不受影响）。
3. **每族代表探针 → `test/` 永久单测（xfail）**（每族 1–2 个，按「修复后行为」写断言；当前失败计入 xfailed）：

| 族 | 代表探针（`scripts/fc4_repro/`） | 修后断言（xfail → 转正） | 建议落点 |
|---|---|---|---|
| G1 | `31_generic_eq_identity/g1.aura`（N-31） | compile+run：`generic_eq=true` | `test/codegen/…`（泛型/比较） |
| G1 | `06_where_generic_iface_cmp/x_w3_where_comparable.aura`（N-06） | 编译链接成功且运行（cmp 路径） | 同上 |
| G2 | `10_record_union_literal/h1.aura`（N-10） | GEN=0、run 输出 `B...`（B 字面量进 A\|B） | `test/codegen/test_codegen_cross_module_family.cpp` 或新建 union 测试 |
| G2 | `23_union_let_literal/l1.aura`（N-23） | GEN=0、run 输出 `ok`（按 B 生成） | 同上 |
| G3 | `33_xmod_union_match/main.aura`（N-33） | 多文件 compile+run 输出 `A1`（same_file 对照既有） | `test/codegen/test_codegen_cross_module_family.cpp` |
| G3 | `34_xmod_enum_qualified/main.aura`（N-34） | 多文件 compile+run 输出 `red`/等价（裸变体对照 ok_bare） | 同上 |
| G4 | `07_bool_int_compare/x_op_bool_int.aura`（N-07） | Sema 拒绝 `bool` 与 `int` 比较（`diag.hasErrors()` + 文案含 type mismatch/cannot compare） | `test/sema/…` |
| G4 | `19_int_literal_wrap/i1.aura`（N-19） | Sema 拒绝超 int32 字面量（诊断含 `overflow`/`out of range`） | `test/sema/…` |
| G5 | `01_channel_awaiter_crash/x_g1_chan_awaiter.aura`（N-01） | compile+run：不崩溃，输出 `v=7`（超时保护） | `test/rt/…` 或 `test/codegen/…` |
| G5 | `03_string_slice_abort/string_slice_oob.aura`（N-03） | run：`caught=IndexError` + `alive` | `test/codegen/…` / rt |
| G6 | `15_single_file_libc_name/div.aura`（N-15） | GEN=0、run 正确（`div` 可用） | `test/codegen/…` |
| G6 | `30_desc_invoke_name/n1.aura`（N-30） | GEN=0、run 输出（`desc` 用户函数可用） | 同上 |
| G7 | `28_nan_sign/f1.aura`（N-28） | run：`nan=nan`、`sqrt=nan`、`inf=inf` | `test/codegen/…` / rt |
| G7 | `18_sync_channel_ctor/sync_channel_ctor.aura`（N-18） | Sema 诊断含新提示（`let ch: sync.Channel<int> = sync.Channel(...)`） | `test/sema/…` |
| 未归类 | `08_channel_iface_view/c1.aura`（N-08） | GEN=0、run 输出（视图 channel） | `test/codegen/…` |
| 未归类 | `09_channel_union/c5.aura`（N-09） | GEN=0、run 输出（union channel） | `test/codegen/…` |

（N-12/N-29 已被裁定阻塞、N-02 会卡死不适合直接跑——它们的回归网在对应批/裁定后补；FC4-0 的「代表」已覆盖 7 族 + 未归类。）

4. **md5 三档策略（写进本批基线记录 + 各批验收列）**：
   - **档 A 预期零漂移**（baseline 不动、example 23 产物 md5 必须不变；若变=停手回报）：FC4-1a、FC4-2、FC4-3、FC4-4、FC4-5、FC4-7a。
   - **档 B 预期漂移且重设 baseline**（本批完成后新建 `scripts/_tmp/fc4_b*_ab/` 作为新基线、旧基线保留，逐文件列差异与理由）：**FC4-1b**（N-02 修 for-in range 路径 → 统一运行时 range 视图，凡含 `range()` for-in 的源文件产物文本必变；N-25/90 整数 `/` `%` 改发 runtime helper，凡含整数 `/` `%` 的源文件产物文本也变——Lead 预核：`example/test.aura:159` 用 `%`，`used/1,2,3,6`/`test_gc_mutex` 用 `/` 或 `%`，`used/3/4/5/6`/`los_compact_test`/`test_range`/`test_sync_for` 等含 range；具体以 A/B 实测清单为准，逐文件说明仅运算符/循环头文本变化、输出行为不回归；`example/test.aura` **源文件** md5 仍必须不变）；**FC4-6**（N-15 单文件命名空间 + N-30 `__fnval_` 限定名，单/多文件都受影响）。若 FC4-1b/FC4-6 之后其他批仍按旧基线比对需注明切换点（FC4-1b 之后以 fc4_b1b 新基线为准）。
   - **档 C 漂移但 baseline 不动、逐条解释**：档 A 批若出现意外漂移，立即停手回报、逐条解释，取得裁定后才继续；**不得擅自重设 baseline**。
5. **FC4-0 验收**：三套构建 no work；`aura_tests` **0 failed**（含新增 xfail 计数单列、现有测试全绿；xfail 数记录在 `scripts/fc4_baseline.md`）；`used 6/6`；md5 不变；新增测试文件/落点写入报告；FC4-0 全绿后才开 FC4-1。

### 3.2 批次表（FC4-1 起）

| 批 | 内容（N） | 核心改动面 | 转正/新增测试 | 验收（+ fc4 探针） | md5 档 |
|---|---|---|---|---|---|
| **FC4-1a** N-01 独立 gate | N-01（先 gate 正控探针→实现；gate 失败停手回报） | `runtime/builtin/channel.h`（awaiter）+ 若失败评估 pinned/帧槽 | FC4-0 的 N-01 xfail 转正；+ `channel<string>` GC 探针 | fc4 01 4 探针正常（`v=7`/`hello,world`）；全量绿；used 6/6 | A |
| **FC4-1b** Runtime 确定项 | N-02/N-03/N-25/90 | `StmtControl.cpp`/`StmtSync.cpp` range 特判、`string.cpp` 抛错、`ExprBinary.cpp` int div helper | FC4-0 的 N-03 xfail 转正；+ N-02/N-25/90 测试（含新 xfail N-02 探针转正） | fc4 02（输出 `n=0`、`desc=[10 8 6 4 2 ]`、`asc=[0 2 4 ]`）、03（caught=IndexError/alive）、25/90 可捕获；全量绿；used 6/6 | B（range for-in 产物预期漂移：新建 `scripts/_tmp/fc4_b1b_ab/`，旧基线保留，逐文件解释） |
| **FC4-2** G2 期望类型 | N-10/N-20/N-23（+N-22 视范围） | `CanonicalPropagation.cpp`（具名 RecordExpr 豁免 + Union 按身份）、`UnionBoxing.cpp`/`ExprGen.cpp` 兜底；（N-22：`ExprClosure.cpp`/`StmtControl.cpp`） | FC4-0 的 N-10/N-23 xfail 转正 + N-20/N-22 新测试 | fc4 10/20/23（l2 对照）；example A/B 核对 | A |
| **FC4-3** G4 + N-31 | N-07/N-11/N-19/N-31（+N-24 待裁定） | `ExprInfer.cpp`（比较矩阵 + Generic T Comparable 校验）、`ExprBinary.cpp`（T 的 equal/ne 最小分派）、字面量范围（IntLiteral/Evaluator）、builtin arity 诊断（条件性） | FC4-0 的 N-07/N-19/N-31 g1 xfail 转正 + N-11/N-31 g2 测试 | fc4 07（Sema 拒绝）、11（Sema 拒绝 + 提示）、19（Sema 拒绝）、31（g1/g2 true）；合法比较不回归；example/used 盘点 | A |
| **FC4-4** G3 + legacy 92 | N-33/N-34/N-35 + legacy 92 | `StmtMatch.cpp`、`StmtFlow.cpp`/`ExprInferMisc.cpp`（穷尽性）、`ModuleView`/`CgModuleEnv`（`CrossModuleContext`/`SymbolKey` 单源）、`TypeMap`/`mapType` union 返回、`str` 内置 impl 身份 | FC4-0 的 N-33/N-34 xfail 转正 + N-35/legacy 92 测试 | fc4 33/34/35 + legacy 92；**N-35 声明头为 `Variant<...A*,...B*>*` 非 `auto`**；`same_file`/`ok_bare` 不回归 | A |
| **FC4-5** G1 派发 + N-05 | N-06/N-21/N-27/N-32 + N-05 | Sema where 能力查询（`inferMethodCall`/推断/for-in）、CodeGen 公共 `genWhereBoundCall`（承接 FC4-3 的 N-31 分派）、`StmtControl` for-in、桥接方法视图转换、`CallInfer` 绑定、`MetaMountChecker` matchCount 去重 | FC4-0 的 N-06 xfail 转正 + N-21/N-27/N-32/N-05 测试 | fc4 05/06/21/27/32；`where` 既有测试不回归 | A |
| **FC4-6** 其余坏 C++/命名 | N-08/N-09/N-13/N-14/N-15/N-30（N-12/N-29 裁定后） | `ExprClosureArgs.cpp`/用户命名空间、`channel.h`/channel 元素转换、诊断点、adapter 签名 | FC4-0 的 N-08/N-09/N-15/N-30 xfail 转正 + N-13/N-14 测试（+N-12/N-29 裁定后） | fc4 08/09/13/14/15/30；**A/B 范围：单文件（N-15 命名空间）与多文件（N-30 `__fnval_` 转发名）都列逐文件差异**；全量绿 | **B（重设 baseline）** |
| **FC4-7a** 无需裁定小修 | N-18/N-28 + legacy 94/95 文档核对 | READMEs、`str` NaN 格式、Sema 诊断 | FC4-0 的 N-18/N-28 xfail 转正 + 文档核对 | 逐条核对；无行为回归 | A |
| **FC4-7b** 待裁定后 | N-26/N-16/N-36/N-24/N-17（§4 裁定后） | 按裁定结论排批 | 按裁定 | 按裁定 | 按裁定 |

**派发/验收纪律**：每批单独简报（`scripts/fc4_batch_*_brief.md`）+ 一次一个子 Agent；Lead 独立复跑对应 fc4 探针 + 全量 `aura_tests` + used 6/6 + md5 + example A/B；每批修完更新进度/笔记；既有断言不得削弱；纯行为修复的 example 差异逐条解释。

## 4. 待业主裁定（仿 CT_ROUND3 §4；**裁定前不开工对应项**）

> 这些是语义/能力选择，不是实现难度；定错会返工。每项写：现状 / 选项与代价 / 推荐 / 阻塞批次。**不依赖裁定的项（FC4-0/1a/1b/2、FC4-3 的 N-07/N-11/N-19/N-31、FC4-4、FC4-5 的 N-06/N-21/N-27/N-32/N-05、FC4-6 的 N-08/N-09/N-13/N-14/N-15/N-30）可以先做。**

| # | 项（阻塞批） | 选项与代价 | 本鲸鱼娘推荐 | 裁定记录 |
|---|---|---|---|---|
| ① | **N-12 协程化 impl 方法**（阻塞 FC4-6 的 N-12） | (a) 支持：成员适配器/视图调用点对 `task<T>` 等待（改 signing/调用点，范围大；与 CT_ROUND3 裁定④「5.4 挂起等 feature-22」冲突） (b) 拒绝：Sema 对「impl 方法体含挂起点」报清晰诊断，能力另立 feature（小、低风险） | **(b) 先拒绝+诊断**，等 feature-22/19 一起做能力 | **业主裁定（2026-12-22）：等 feature-19；FC4 不做 N-12** |
| ② | **N-26 协程 `channel.receive()` 关闭返回 0 / 文档写 Optional<int>**（阻塞 FC4-7b） | (a) 改返回 `Optional<T>`：与 sync.Channel 对齐，但改内置签名/所有调用点/文档/产物（影响面大，另立 feature） (b) 文档改当前语义：`T` + 关闭且空返回 0，明确说明（小） | **(b) 文档改当前语义 + 明确关闭行为**；改 Optional 另立 feature | **业主裁定（2026-12-22）：(a) 改返回 `Optional<T>`；在 FC4 全部结束后另立 feature/批做** |
| ③ | **N-16 `int(float)`/`float(int)`**（阻塞 FC4-7b） | (a) 补 `int(float)`/`float(int)`（定截断/floor 语义，小实现） (b) README 明确不支持、给替代写法 | **(a) 补实现**（截断语义，对齐 C++ 静态转换/Python `int()`），需定语义 | **业主裁定（2026-12-22）：(a) 补实现，向零截断（3.7→3、-3.7→-3）；float(int)→double** |
| ④ | **N-36 类型前向引用**（阻塞 FC4-7b） | (a) 两遍类型收集（先登记类型名再解析字段；Sema 声明阶段中改动） (b) README 写明必须按定义顺序（小） | **(a) 两遍收集**若成本可控；否则 (b) | **业主裁定（2026-12-22）：先评估「元数据表」能否单源解决（业主倾向元数据表贯穿全流程）；不行则 (a) 两遍类型收集** |
| ⑤ | **N-24 `path.join` variadic**（阻塞 FC4-3 的 N-24 与 FC4-7b） | (a) 实现 variadic（改 `builtins/path.aurai`/runtime/文档） (b) README 改两参 + arity 诊断（小） | **(b) 先文档 + arity 诊断**；variadic 另立 feature | **业主裁定（2026-12-22）：立 bug `issues/bugs/bug-225-...`；variadic 能力之后另立 feature，本批不实现** |
| ⑥ | **N-17 `str(接口视图)`**（阻塞 FC4-7b） | (a) 支持按 impl 的 `to_string` 分发（能力，中） (b) README 写明限制与替代写法 | **(b) 文档写明**；能力另立 | **业主裁定（2026-12-22）：立 bug `issues/bugs/bug-226-...`（researching），等待设计** |
| ⑦ | **N-29 match 泛型模式**（阻塞 FC4-6 的 N-29） | (a) TypePattern 解析 `<...>`（与 N-33 的 TypePattern 身份解析同源，中） (b) 诊断提示「写裸 `Optional p`」（小） | **(b) 先诊断提示**；扩展解析另立 | **业主裁定（2026-12-22）：先看 READMEs 按 READMEs 写；READMEs 无明确限制则支持 ⇒ 本批（FC4-6）实现泛型模式支持** |
| ⑧ | **N-02 负步长语义**（阻塞 FC4-1b 的 N-02 三参形态） | (a) 按 `RangeIter` 支持负步长倒序（`range(10,0,-2)` → 10,8,6,4,2；统一走 `make_range`，推荐） (b) Sema 拒绝 `step<=0`（简单） | **(a) 支持倒序**（与 `ExprCall` 的 `make_range` 单源） | **业主裁定（2026-12-21）：(a) 支持倒序** |
| ⑨ | **legacy 96 spawn throws**（与 CT_ROUND3 裁定⑤同项） | (a) 加 `spawn … throws` 语法位（会绕过 throws 检查——CT_ROUND3 §7.2 反方） (b) 诊断文案列三条出路 + 补文档 | 沿用 CT_ROUND3 建议 **(b)**，等业主重新裁定 | **已解决（批 F5，`aa4b89c`）：help+文档已落地；2026-12-22 复核探针报错含三条出路；详见 §13** |

## 5. 风险与注意事项

1. **Sema 传播/校验收紧的回归面**：FC4-2/FC4-3/FC4-5 会把非法源码从坏 C++ 变干净错误——先在 `example/test.aura`、`used/1-6`、`aura_tests` 扫描是否依赖旧宽松行为（bool 比较、`path.join` 三参、字面量 >INT32、泛型 eq），逐条核对；合法代码产物应零漂移（档 A）。
2. **FC4-0 的 xfail 机制**：`TEST_XFAIL` 失败计 xfailed 不计 failed；通过计 xpassed 并报失败（提醒移除 xfail）。只给框架最小改动（`test_framework.h` + `test_main.cpp`），保持 `--filter`/gtest 兼容输出。FC4-0 先实测 2349 基线（已预核：+176 归因见 §1.1）。
3. **N-01 的 gate**：`GcRootHandle` 拷贝/移动语义（`gc.h:98-131`）需先正控探针确认不重复注册/不悬垂；失败就停手回报备选（pinned/帧槽），且**不阻塞 FC4-1b**。
4. **N-02 形态不稳定**（hang vs abort 取决于 libstdc++/运行器超时）→ 验收只用「正常结束 + 预期输出」；负步长按 §4 ⑧ 裁定执行。
5. **FC4-6 命名空间/限定名改造**：单文件（N-15）与多文件（N-30）产物都可能变 → 档 B 重设 baseline（新目录 + 逐文件列出）；不要与纯行为修复混提交。
6. **FC4-4 对齐 `CrossModuleContext`/`SymbolKey`**：不得在 `StmtMatch` 加字符串补丁或造平行 map；`alias.name`/`alias::name`/`ns::name` 只是拼写，判等/查表用 `SymbolKey`；`resolveTypeIdentity` 复用 `CrossModuleContext::resolveTypeName`/`ModuleView::resolveTypeName`（现有 `CgModuleEnv::resolveIfaceKey` 先例）；若缺导出事实（enum 变体表/union 变体身份）补 `ModuleSummary`/`TypeFacts`。
7. **N-35 验收**：声明头必须是 `Variant<...A*, ...B*>*`（非 `auto`）；`inline` 只作二次保险，不掩盖 `auto`。
8. **FC4-1a 是 P0**：修前崩溃区在 `runtime/builtin/channel.h`；改后跑 `channel<string>` + `gc_force` 探针（`x_g2`）确认元素 GC 也覆盖。
9. **裁定依赖**：§4 的 ①（N-12）、⑦（N-29）阻塞 FC4-6 对应项；②–⑥/⑨ 阻塞 FC4-7b；⑤ 阻塞 FC4-3 的 N-24；⑧ 阻塞 FC4-1b 的负步长形态。裁定前不开工对应项，其余可先做。
10. **既有 CT_ROUND3 口径**：legacy 93–96 按 §2.8 交叉引用，不重复修；94/95 只做文档核对/同步；96 等业主重新裁定；93 归 feature-23。

## 6. 可裁剪的最小止血包（若时间有限）

最小止血（去掉待裁定项与文档批）：**N-01、N-02（2 参形态，负步长待定）、N-03、N-25、N-07、N-19、N-31、N-10、N-23、N-20**（10 项；覆盖进程级崩溃/卡死、静默错值、G2 期望类型）。若 §4 ⑧ 未裁定，N-02 先只修 2 参 `range(start>end)` 空区间（输出 `n=0`），负步长留到裁定后。

## 7. 附：代表探针 → FC4-0 永久单测落点（与 §3.1 表一致）

| 族 | 代表探针 | 修后断言（xfail→转正） | 落点 |
|---|---|---|---|
| G1 | `31_generic_eq_identity/g1.aura` | `generic_eq=true` | `test/codegen/…` |
| G1 | `06_where_generic_iface_cmp/x_w3_where_comparable.aura` | 编译链接+运行 | 同上 |
| G2 | `10_record_union_literal/h1.aura`、`23_union_let_literal/l1.aura` | GEN=0、B 字面量按 B 生成 | `test/codegen/test_codegen_cross_module_family.cpp`/union 测试 |
| G3 | `33_xmod_union_match/main.aura`、`34_xmod_enum_qualified/main.aura` | 多文件 compile+run 输出 | `test/codegen/test_codegen_cross_module_family.cpp` |
| G4 | `07_bool_int_compare/x_op_bool_int.aura`、`19_int_literal_wrap/i1.aura` | Sema 拒绝（诊断断言） | `test/sema/…` |
| G5 | `01_channel_awaiter_crash/x_g1_chan_awaiter.aura`、`03_string_slice_abort/string_slice_oob.aura` | 不崩 + `v=7`；catch+alive | `test/rt/…`、`test/codegen/…` |
| G6 | `15_single_file_libc_name/div.aura`、`30_desc_invoke_name/n1.aura` | GEN=0 + run | `test/codegen/…` |
| G7 | `28_nan_sign/f1.aura`、`18_sync_channel_ctor/sync_channel_ctor.aura` | `nan=nan`；新诊断文案 | `test/rt/…`/`test/sema/…` |
| 未归类 | `08_channel_iface_view/c1.aura`、`09_channel_union/c5.aura` | GEN=0 + run | `test/codegen/…` |

> N-02 会卡死、N-12/N-29 待裁定、N-22 是「闭包返回位」形态（N-10 同族测试可覆盖其分类）——它们的回归网在对应批/裁定后补；FC4-0 的代表已覆盖 7 族 + 未归类。

## 8. 相对 v1 / 主人 11 条意见的修订对照

| # | 意见 | v2 处置 |
|---|---|---|
| 1 | FC4-0 真回归网（每族代表探针进 test/，跑通后再开 FC4-1）；先实测 aura_tests 基线 | §3.1 FC4-0 重写：先实测 2349 基线（+176 归因 §1.1）+ 最小 `TEST_XFAIL` 机制 + 7 族+未归类代表测试表（xfail，修后转正），全绿后开 FC4-1 |
| 2 | N-01 独立 gate | §3.2 拆 FC4-1a（N-01：先正控 gate→实现/失败停手回报）与 FC4-1b（N-02/N-03/N-25/90，独立不阻塞）；§2.5/§5 细化 |
| 3 | N-31 从 G1 拆出提前并入 FC4-3 | §2.2 比较矩阵含 Generic T Comparable 校验与 CodeGen `cmp`；§2.4 FC4-5 只留 N-06/N-21/N-27/N-32+N-05；§3.2 FC4-3 含 N-31 |
| 4 | N-05 归属明确 | §2.2 删 N-05（一句「归 FC4-5」）；§2.4 明列 N-05（matchCount 去重）；§3.2 FC4-5 含 N-05 |
| 5 | FC4-4 的 resolveTypeIdentity 对齐 out.md 的 CrossModuleContext | §2.3/§5 明确：用 `CrossModuleContext`/`SymbolKey`（`src/Metadata/SymbolKey.h`；`resolveTypeName`/`cppName` 唯一拼写出口），不造平行 map/字符串补丁；FC4-4 = feature-24/out.md 批 2 收尾（非替代） |
| 6 | legacy 92 归属矛盾；93–96 交叉引用 CT_ROUND3 | legacy 92 → FC4-4；§2.8 表交叉引用 93=bug-191→feature-23、94=BUG-C 批 F 已改文案、95=裁定②(b) 拒绝+文档、96=裁定⑤待重裁；FC4-7 只留纯文档/能力 |
| 7 | 加「待业主裁定」清单 | §4 新增（仿 CT_ROUND3 §4，9 项：N-12、N-26、N-16、N-36、N-24、N-17、N-29、N-02 负步长、legacy 96；标注阻塞批/选项代价/推荐/裁定前不开工） |
| 8 | N-35 验收确认声明头不再 auto | §2.3 修法 5 + §3.2 FC4-4 验收：头声明必须 `Variant<...A*,...B*>*`（非 `auto`）；`inline` 仅二次保险 |
| 9 | FC4-6 确认 N-30 对多文件产物影响 | §2.6/§3.2 FC4-6：单文件（N-15 命名空间）与多文件（N-30 `__fnval_` 转发名）都列逐文件差异；档 B 重设 baseline |
| 10 | FC4-0 定 md5 三档策略 | §3.1-4 三档：A 零漂移 / B 重设 baseline（FC4-6）/ C 逐条解释（意外漂移停手回报、不改 baseline），并标进各批验收列 |
| 11 | FC4-7 拆文档批与裁定批 | §3.2 拆 FC4-7a（N-18/N-28/legacy 94/95 文档核对）与 FC4-7b（N-26/16/36/24/17 待裁定后再排）；§2.8 同步 |

---

## 9. 补记（2026-12-22）：FC4-1a guard 审查 → FC4-1c / FC4-1d 收口

### 9.1 guard 证明/证伪（`scripts/fc4_guard_proof.md`）
- 业主质疑 `Channel::try_flush` 的 `GcCompactSuspendGuard` 是否会让大量压缩请求被推迟、碎片率飙升。源码审计 + 插桩实验结论：**证伪「无害」**——guard 只推迟 compact（mark-sweep 照常），但持有跨度包含被嵌套 resume 的用户协程：真实负载 p8 99/100、str64 39/40、str0 40/40 次 major 被推迟，最长 span 0.030ms/3.071ms/2.523ms（释放后碎片回落到 4–5%）；对抗 R2-heavy 单 span **343.892ms / 120,443 次分配 / 6.567MB / 20 次 major 全推迟 / 峰值 1679 小页+10 中页（7.18MiB，存活 183KB）/ 碎片 99%**。去掉 guard 后 p8/str64/str0/R3-close 全部 0xC0000005 ⇒ guard 当时是必需的。
- 发现两处 GC 缺口：A. safepoint 消费 `compactPending_` 后走 `needFullGc` 单 kind 并发 GC（Mixed/Minor/SweepLarge）会丢掉其他范围的 pending（R2-heavy 释放后首次分配仍 pages=1679）；B. `parallel_mark.cpp` 的 Mixed/SweepLarge 收尾不检查 guard。另有「释放后无分配则 pending 永不消费」的边界。
- 业主硬规矩（已写入 `runtime/gc/gc.h` 的 `GcCompactSuspendGuard` 文档注释与 `channel.h` 注释）：用暂停 compact 的 guard 前必须证明「有害程度较轻」或「最坏/极坏情况不常见」，否则禁用、应改用根化裸指针。

### 9.2 FC4-1c（`030a295`，`scripts/fc4_1c_result.md`）
- `safepoint.cpp`：`hadDeferredCompact` 消费后若走 `needFullGc`：guard==0 强制本轮 Major（`startConcurrentGc(forceMajorForPendingCompact)` / 非并发 P3 同口径），`sweepPhaseAll` 覆盖小/中/大页压缩范围；guard>0 重置 pending；`needCompactOnly` 补中/大页竞态分支。
- `parallel_mark.cpp`：finalizeMarking Mixed / SweepLarge 两处加 `compactSuspendedCount_` 门禁（guard>0 置 pending 跳过，guard==0 逐语句同原实现）。
- 新测试 `test/rt/test_fc4_gc_compact_pending.cpp`（红转绿）；R2-heavy `stats_after_sync` 1679→12 页。

### 9.3 FC4-1d（`34f5b4a`，`scripts/fc4_1d_result.md`）——移除 try_flush guard + 撞/修三窗口
- `try_flush`：删除 `GcCompactSuspendGuard`；入口 ThreadLocal `GcRootHandle<Channel<T>*> self(this)`，成员访问全走 `self.get()->`，每次 `resumeWithRestoreScoped` 后重读，不跨 resume 持引用。
- `acquire_slot` 扩容分支：`gc_tryAlloc` 后根化 this（**HEAD 上既有的悬垂窗口**，旧 guard 不覆盖此处）。
- `send_awaiter::value` / `recv_awaiter::result`：按 GC 指针 / 接口视图 `.self` / Any `.v.p` 三形态局部根化（复用 `task.h` 的 `detail::isCoroutineParam*`，与 CodeGen `spawnParamRoots` 同源）；纯值零开销。
- 撞风险结果（`scripts/_tmp/fc4_1d_probes/` 分阶段 S0/S0b/S1/S2/S3 白盒探针）：S0（HEAD）value/acquire_slot 窗口即崩 0xC0000005；去 guard 后 try_flush/result 崩；S1 根 try_flush 后 result 仍崩；S2 根 acquire_slot 后 value 仍崩；S3 全绿。
- 新增 9 个 rt 测试（`Fc4ChannelRoot`）+ 1 个 e2e（`CodeGenFc4ChannelRoot.R2HeavyCompactsInsideTryFlushWindow`）。验证：aura_tests **2402/2390/0/12/0**；4 个 N-01 探针、str64/str0；R2-heavy `stats_after_sync pages=44`（无 guard 时窗口内多次 compact，额外 force 后 12）；R3 close/pingpong 正常；used 6/6；example 23 产物与 `fc4_b1b_ab` 23/23 全同；性能粗测稳态持平。
- 遗留：channel 元素 T 为「值类型内含 GC 指针」的形态（如元组/含 GC 字段的值类型）不在 `task.h` 三形态判据内（与 spawnParamRoots 同边界，本批未覆盖）。

---

## 10. 补记（2026-12-22）：FC4-3（G4 比较矩阵 + N-31/N-19 + 值类型 GC 指针根覆盖）

- 提交 `2878ab2`；结果记录 `scripts/fc4_3_result.md`。转正 N-07/N-19/N-31 三个 xfail（xfailed 12→9），新增 `SemaFc4G4`（4）、`CodeGenFc4G4`（5）、`Fc4GcValueRoot`（5）。
- **Sema 集中比较矩阵**（`src/Sema/Checker/ExprInfer.cpp`）：int/float 任意互比六种允许；bool 仅 bool 且仅 `==`/`!=`；string 仅 string 且仅 `==`/`!=`（有序比较拒绝，CodeGen 无错误指针比较）；Optional 仅与 `none()` 或同类型 Optional（`==`/`!=` 身份）；union 仅同类型 union（`==`/`!=`，保留逐变体 Comparable 检查）；与具体值/不同 Optional/union 混比拒绝并提示 `is_none()/unwrap()/match`；未绑定泛型 T 要求 `where { T impl Comparable<T> }`（复用 `currentDeclWhere_`），否则报错；interface 视图仅同类型 ==/!=；record 既有规则保留；record/非 record 混比拒绝。Lead 额外调整 bool/string 分支顺序，使 `bool vs int` 报「bool values compare only with bool」（不再误导为 numeric 文案）。
- **CodeGen 泛型比较**（`ExprBinary.cpp`）：两侧同名未绑定的 T 六种比较——本 TU 发射过 ComparableAdapterRef trait 时在实例化点分派（算术/string → `compare_any`，指针 record → `ComparableAdapterRef<__T>::cmpImpl`，其余 → `compare_any`）；未发射 trait 的纯标量泛型直接 `compare_any(...) <op> 0`。实测 `compare_any<V*>` 会链接失败 `undefined reference to V::cmp(V*)`（record 只有适配器 cmpImpl），故不能直接用 compare_any 的指针分支。
- **N-19**：`inferIntLiteral` int32 范围检查（含 hex/bin 同值范围），`inferUnaryExpr` 特判 `-2147483648` 放行；`Evaluator` int 算术按 int32 溢出检查（`#(2147483647+1)` → `integer overflow`；除零/`INT32_MIN/-1` 处理）。
- **Part B（值类型内含 GC 指针）**：`runtime/task.h` 增 `isCoroutineParamGcValue<U>`（非指针/视图/Any 且 `GcPtrLayout<U>::count>0`），形参根对 `offsets()[0..count)` 逐槽登记；`channel.h` 的 `send_awaiter::value`/`recv_awaiter::result` 同判据多偏移局部根；`ChannelBuf<T>::desc`、`ArrayChunk<T>::desc`、`Optional<T>::desc` 的 count>0 分支从 `offsets()[0]` 扩成 count 条偏移（`makeValueGcInlineFields`/`makeValueGcOffsets`）；`types.h` 增 `GcPtrLayout<Error>`（6 偏移）。核对：`TupleN<...>*`/record 是 GcObject 堆指针，走既有 GC 指针分支；Aura 元组字面量不支持，但多返回值 `(int,string)` 可作 `channel<(int,string)>` 元素（已加 e2e `tuple_n=2`）。
- **验证**：全量 `aura_tests` **2416 tests / 2407 passed / 0 failed / 9 xfailed / 0 xpassed，EXIT=0**；探针 07/11(m2,o1)/19(i1,i2)/31(g1,g2,ok) 全部按语义（拒/过）；used 6/6；`example/test.aura` 源 md5 不变；example 23 产物与 `scripts/_tmp/fc4_b1b_ab/` 23/23 全同；三套构建最新。
- 遗留：N-24 待 §4⑤ 裁定；`Error` 值容器的动态 compact 用例未做（静态偏移断言已加）；N-11 的 GenericSemType{Optional} 与裸 none() 识别是判据对齐，未改语义；list/Any/函数值等复合类型比较仍保持既有放行（不在本矩阵范围）。

---

## 11. 补记（2026-12-22）：FC4-4（G3 跨模块类型身份收尾：N-33/N-34/N-35 + legacy 92）

- 提交见本批 commit；结果记录 `scripts/fc4_4_result.md`。转正 N-33/N-34 两个 xfail（xfailed 9→7），新增 `CodeGenFc4G3`（8 个 TEST：跨模块 union match 绑定/无 `_` 穷尽、限定枚举变体穷尽/bare 对照、N-35 头声明文本、legacy 92 正/负例、本地 union 别名返回）。
- **N-33**：新增 `src/Metadata/TypeIdentity.h`（唯一身份 = `SymbolKey`；`resolveTypeIdentity` 先内置接口、再 `CrossModuleContext::resolveTypeName(fromPath, 拼写)`、再内置类型；不保存表、不造平行 map）；`SemAnalyzer::resolveTypeKey` 本地表命中后复用该入口，`ModuleView::resolveTypeIdentity`/`CgModuleEnv::resolveTypeIdentity` 为 CodeGen 入口；`StmtMatch` 各变体身份与 `TypePattern` 拼写按 `SymbolKey` 比对（不可解析时保留既有 C++ 拼写回退），`isVariantPtr` 与全值 `ValueVariant` 共用；Sema `isMatchExhaustive` union 分支按 `SymbolKey` 比对（不可解析时回退 SemType equals）。未补 `ModuleSummary`（现有 `TypeFact::type` 已含 `UnionSemType`/`EnumSemType`）。
- **N-34**：`meta::enumVariantNameOfAccess` 展平 `MemberAccess` 链，用 enum `SymbolKey` + 变体名归一 `lib.Color.Red`/`Color.Red`/`Red`；Sema `enumVariantNameOfAccess`/穷尽性与 CodeGen `StmtMatch` 常量分支共用；CodeGen 仍产出 tag 比较。
- **N-35（根因两处）**：① `CgPipeline.cpp` 把 `env.initFromSummary` 提前到 `typeAliasTemplateParams_` 预填充之前——原先预填充时 `view_` 未绑定，`type U = A | B` 的 A/B 被误判为模板参数登记进 `typeAliasTemplateParams_["U"]`，导致返回 U 的函数降 `auto` 且定义入头；② `DeclFun.cpp` 增 `isConcreteResolvedUnion`，声明/定义两侧统一 `mapSemType(*inferredType)` 并禁止降 auto，`needsHeader` 强制定义落 `.cpp`。生成头声明为 `aura_rt::Variant<A*, B*>* mkA();`（命名空间 `aura_mod_u` 内；无 `inline`，定义在 `.cpp`）；未改 `TypeMap`。
- **legacy 92**：按 §2.3 复核更正的结论处理（探针 `a.aura` 缺 `impl Stringer`，非产品缺陷）；不改产品/探针，补显式 impl 跨模块 `str(p)` 正例（输出 `P(9)`）与无 impl 仍报错负例。
- **验证（Lead 独立复验）**：全量 `aura_tests` **2424 tests / 2417 passed / 0 failed / 7 xfailed / 0 xpassed，EXIT=0**；探针 33 `r=A7`、33 same_file `A1`、34 `main`/`main_exhaustive`/`ok_bare` 均 `n=green`、35 `ok`（头声明如上）、92 原样按预期报错（补 impl 字面量/显式构造等形态输出 `P(9)`）；`used` 6/6；`example/test.aura` 源 md5 `5f1760a5a360f4139d176434775abddd` 不变；example 23 产物与 `scripts/_tmp/fc4_b1b_ab/` 23/23 全同；三套构建最新。
- 遗留/偏差：N-35 头声明 `A*`/`B*` 未带 `aura_mod_u::` 前缀（在本模块命名空间内合法；强前缀会动 `mapSemType/recordClassName` 本地 record 产物面，未做）；N-33 跨模块裸名 `A a` 的 Sema 绑定变量类型仍为 ErrorSemType（Sema 放行、CodeGen 按命中变体生成；未扩大范围修）；身份不可解析时保留既有回退；`lib.A a` 前缀类型模式 Parser 不支持（非本批范围）；未做 FC4-5 泛型派发。

---

## 12. 补记（2026-12-22）：FC4-5（G1 泛型能力派发层：N-06/N-21/N-27/N-32 + N-05）

- 提交见本批 commit；结果记录 `scripts/fc4_5_result.md`。转正 `Xfail_N06_WhereGenericIfaceCmp`（xfailed 7→6），新增 `SemaFc4G1`（5 个 TEST）与 `CodeGenFc4G1`（8 个 TEST）。
- **Sema 统一 where 能力查询**：`whereImplBounds(T)`（当前声明 where 的 Impl/Pack 展开 → `resolveNamedType` + `ifaceTypeParamsOfName` + `implArgs` resolve）、`findWhereBoundMethod(T, method)`、`substWhereMethodType`、`inferIteratorBridgeMethod`（`SemAnalyzer.h:193-228`，`CallInfer.cpp:1555-1660`）；消费于 `inferMethodCall`、`checkForStmt`、record Iterator 桥接。FC4-3 的 `ExprInfer` 比较约束保持原 `fc4WhereHasComparable/currentDeclWhere_` 判据未迁（避免漂移）。
- **N-06**：CodeGen 公共派发 `CgExprEmitter::genWhereBoundCall`（`ExprMethodCall.cpp:1369-1440`，`genMethodCall` 入口统一调用，删除原内联 A2 分支）；接口身份按 `ifaceIdentityKey`/SymbolKey，方法适配器走 `ifaceMethodHasAdapterImpl`/`adapterRefTraitName`；Comparable 的 `cmp` 与 FC4-3 `ExprBinary` 同款分派（算术/string → `compare_any`、指针 → `ComparableAdapterRef<__T>::cmpImpl`），其它接口 → `<Trait><T>::methodImpl`。跨模块补齐：`adapterImplMethodsOf` + `CgPipeline.cpp:544-580` 为 importer TU 发射 AdapterRef trait 特化，`DeclGen.cpp:953-961/972-985` 修导入泛型接口 view 实参与裸 T 签名映射。
- **N-21**：Sema `checkForStmt` 裸泛型 `T` 须有 where `Iterator` 界（按接口身份 + `implArgs[0]` 元素类型），未约束拒绝；CodeGen 构造统一 `aura_rt::Iterator<elem>` 视图（record* 用 `IteratorAdapterRef<T>::nextImpl` + ViewRoot）。
- **N-27**：Sema record 且 `hasIface(rec,"Iterator")` 时 `collect/map/filter` 走 `inferIteratorBridgeMethod`；CodeGen 先 `genRecordToViewIIFE(obj, rec, "aura_rt::Iterator<elem>")` 再走 runtime 桥接；`next()` 不走此分支。
- **N-32**：`GenericSubstitution.cpp` 对裸泛型形参跳过 `isAssignable` 容器窄拦截（绑定由 `collectGenericMapping` 负责），`fc4PlaceholderError` 将 `none()` 的 `Optional<error>` 占位为 `Optional<int>`（并回写实参 inferredType）；`str(全 Prim 变体 union)` 作为探针 o2 必需的最小能力扩展（Sema 白名单 + CodeGen 按 Variant/ValueVariant `index()` 分派 `string_of`），READMEs/03-types.md 已补一行说明。
- **N-05**：`MetaMountChecker.cpp` 的 `implHas` 按 distinct impl 目标（receiver + implInterface + implTypeArgs.size()；导入投影 `<imported>`）去重，不再按方法条数计 `matchCount`。
- **验证（Lead 独立复验）**：全量 `aura_tests` **2437 tests / 2431 passed / 0 failed / 6 xfailed / 0 xpassed，EXIT=0**；探针 05 `4`、06 `-6`（生成码有 `ComparableAdapterRef`/`cmpImpl`，无裸 `->cmp(`）、21 `total=6`、27 `len=3`、32 o1 `1`/o2 `1`/o3 `true`/ok `3`；`used` 6/6；`example/test.aura` 源 md5 `5f1760a5a360f4139d176434775abddd` 不变；example 23 产物与 `scripts/_tmp/fc4_b1b_ab/` 23/23 全同；三套构建最新。
- 遗留/偏差：`str(union)` 仅支持全 Prim 变体（最小扩展，已完成文档对齐）；N-21 未发射 IteratorAdapterRef 的极端形态退化为直通（record* 由 g++ 报错）；N-27 导入 record 的 `implDecl` 为空时元素退 Error；N-32 `none()` 占位选 int；跨模块 trait 发射未额外判自由泛型方法；FC4-3 比较约束未迁公共 helper。

---

## 13. 业主裁定与复核补记（2026-12-22）

- 业主对 §4 的裁定已回填表中；摘要：
  - N-12 → 等 feature-19，FC4 不做；N-26 → 改返回 `Optional<T>`，FC4 全部结束后另立 feature；N-16 → 补 `int(float)`/`float(int)`，向零截断、`float(int)→double`。
  - N-36 → 先评估「元数据表」能否单源解决（业主倾向元数据表贯穿全流程），不行再做 (a) 两遍类型收集。
  - N-24 → 登记 `issues/bugs/bug-225-path-join-variadic-arity-diagnostic.md`（pending_fix；variadic 能力另立 feature）；N-17 → 登记 `issues/bugs/bug-226-str-interface-view-rejected.md`（researching，等待设计）。
  - N-29 → 按 READMEs；READMEs 未明确限制，因此支持泛型模式（FC4-6 实现，不再只是诊断提示）。
  - legacy 96 复核：批 F5（commit `aa4b89c`）已加 `throw` 在 spawn 体中的三条出路 help 与 READMEs/11 文档；2026-12-22 实测探针 `t08_throw_in_spawn.aura` 报 `'throw' used in non-throwing function` 并带三条出路 help，文档亦写明 `spawn (params) throws` 非法。**live skill 库没有记录该结论**（仅备份/计划/`scripts/b26_batchF_brief.md` 有记录）⇒ 本条已在 plan 记录，后续可补 skill；legacy 96 无需再修。
- 本批下一批：FC4-6（N-08/N-09/N-13/N-14/N-15/N-30 + N-29 支持；N-12 不做），档 B 重设 A/B baseline。

---

## 14. 补记（2026-12-22）：FC4-6（N-08/N-09/N-13/N-14/N-15/N-30 + N-29 泛型模式）

- 提交 `830a5ea`；结果记录 `scripts/fc4_6_result.md`。转正 N-08/N-09/N-15/N-30 四个 xfail（6→2，剩余 N-28/N-18 归 FC4-7a）；新增 `CodeGenFc4G6`（10 TEST，全部子进程 compile+run）、`SemaFc4G6`（8 TEST）。
- **N-15**：`src/main.cpp:205,240,392` 单文件 mode 也设 `nsName = "aura_mod_" + sanitizeId(stem)`，用户声明入该命名空间，`main` 全局入口调 `<ns>::aura_main`；测试直接调 `CodeGenerator` 且 `nsName=""` 的旧路径不变。
- **N-30**：`ExprClosureArgs.cpp` 转发拼接空 `fnNs` 用 `::` 全局限定，本地具名函数/构造器分支补 `sp.fnNs = C.mod.nsName_`（`fillFnRefSpec`/`genErasedInitValue`）。
- **N-08/N-09**：`channelElemCppName`（`CgTypeSystem.h`/`TypeMap.cpp`）；send 实参接口视图 record→view IIFE、union 复用 `genParamBoxing`；`StmtControl.cpp` for-in 接口视图元素生成 `ViewRoot` + 表登记清理；`SemTypeUtils.cpp` 补 `UnionSemType`/`EnumSemType` 的 `semTypeToCppName`，`elemTypeOf` 对 channel/sync.Channel 还原 union。
- **N-13**：`semTypeToCppName` 补 EnumSemType 分支（`Optional<Color>.unwrap()` 不再得 `auto`）。
- **N-14**：`DeclChecker.cpp:884-898` 泛型 enum 绑定提前报 README 专属文案并 return（不级联 `undefined type 'T'`）。
- **N-29**：AST `TypePattern::typeExpr`；Parser 新增共享 `parseTypeArgList`（`Parser.h`/`TypeParser.cpp`）；Sema `StmtFlow.cpp` 校验泛型模式并按 `matched` 类型绑定；CodeGen `StmtMatch.cpp` 用 `mapType(typeExpr)` 按完整 C++ 拼写匹配变体。READMEs/09 补「泛型类型模式」说明。未支持带模块前缀的泛型模式。
- **验证（Lead 独立复验）**：探针 15=`4`、30n1=`d1`/30n2=`i1`、08c1=`sum=140`/08c6=`25`、09c5=`i1`+`sa`、13i5=`Red`+`none=true`、29m1=`inner:false`、14 专属文案 1 条；全量（perf 改动前）**2455/2453/0/2/0，EXIT=0**；used 6/6；`example/test.aura` 源 md5 不变。A/B（档 B）：新基线 `scripts/_tmp/fc4_b6_ab/`，与旧基线 `fc4_b1b_ab` 比对 **same=6 diff=17**（全部单文件示例；仅 namespace/main 入口/meta thunk/`__fnval_` 转发限定差异，无运行时逻辑漂移；旧基线保留）。

---

## 15. 补记（2026-12-22）：测试编译加速（去 `-g` + `aura_rt.h` PCH）+ 每用例计时

- 起因：业主反馈全量 `aura_tests` 约 4 分钟仍未结束。计时分析显示 ≥1s 的 106 个 compile+run 用例占 235.8s/244.1s，其余用例合计 <8s。
- **去 `-g`**：`test/framework/fc4_proc.h` 与 6 个 codegen 测试文件的 g++ 命令移除 `-g`（统一 `-std=gnu++20 -fcoroutines -O0 -w`）；`test_codegen_meta.cpp` 补 `-O0`；全测试源码不再有 `g++ ... -fcoroutines -g`。
- **PCH**：`test/CMakeLists.txt` 新增 `aura_test_pch` 构建目标，把 `runtime/aura_rt.h` 预编译为 `<build>/test_pch/aura_rt.h.gch`（`DEPENDS` runtime 全部头，flag 与测试命令一致），并注入 `AURA_TEST_PCH_DIR`；新增 `test/framework/aura_pch.h::auraTestPchInclude()`，所有 g++ 命令在 `-I runtime` 之前加该 `-I`。`g++ -H` 验证命中 `! .../aura_rt.h.gch`。
- **计时**：`test/framework/test_main.cpp` 每用例输出 `(N ms)`，suite/总计输出真实 ms，末尾输出 `[  SLOWEST ]` 最慢 5 个用例名+耗时（普通模式与 gtest 模式均覆盖）。
- **实测**：PCH 构建约 3.3s（131MB）；单 TU `-fsyntax-only` 0.983s→0.332s、完整编译+链接 1.417s→0.805s；全量 **2455/2453/0/2/0，EXIT=0**，总耗时 **244.1s**（wall 245.3s），对照改动前 290.1s 约 −15.8%。新输出 Top 5：`CodeGenB35.GenericCtorAliasAndPlainUnannotatedRun` 7472ms、`CodeGenCrossModule.AliasedDualSameNameInterfaceAdaptersRun` 4885ms、`CodeGenCrossModule.NonAliasedAndAliasedSameNameInterfaceWhereTraitsRun` 4867ms、`CodeGenCrossModule.NonAliasedAndAliasedSameNameInterfaceAdaptersRun` 4855ms、`CodeGenCrossModule.CallableTargetNonAliasedBuiltinAndCtorRefsRun` 4827ms；其余见 `scripts/fc4_test_perf_result.md`。进一步提速需减少 compile+run 用例数或并行测试类别，本轮未做。

---

## 16. 补记（2026-12-22/23）：测试合并 + 4 线程并行（compile-heavy 套件）

- **合并（commit `0ba95be`）**：`f24-b6-scout` 将其余单文件 compile+run 用例合并（g1 14.1→9.4s、g2 7.5→1.3s、g4 4.5→1.5s、runtime_safety 4.4→1.4s、n01 2.4→1.5s、path_arg 2.5→1.3s、spawn_let 6.4→2.3s、xfail 19.6→11.0s；b35/spawn_call 全多文件或断言局部生成码故未合并，只改临时目录复用），Lead 独立全量复验：**2455/2453/0/2/0，EXIT=0，total 195.9s**（244.1s→约 −19.8%）。另清理 `scripts/_tmp`：9.8GB→约 592MB（保留 `fc4_b1b_ab/`、`fc4_b6_ab/`、顶层脚本）。
- **4 线程并行（本轮）**：`test/framework/test_main.cpp` 普通运行模式对 16 个 compile-heavy 套件（`CodeGenB35/CrossModule/Meta/SpawnCall/SpawnLetCoro/SyncThread/PathArgLifetime/Fc4G1/G2/G3/G4/G6/Xfail/RuntimeSafety/N01/ChannelRoot`）使用 4 工作线程池（`std::thread` + atomic 取下一个 test），其他 test 仍在主线程串行；结果按原注册顺序打印；`total elapsed` 改输出墙钟时间（各 test 的 `(N ms)` 为自身耗时，含等待共享 fixture）。`failures()` 改为 `thread_local`；各测试临时目录 helper 加 `thread id` 后缀并改为 `thread_local`（`fc4_proc.h`、b35/cross_module/enum_import/concurrency_gc/meta/frames/path/spawn_call/spawn_let/sync_thread）；gtest/CLion 模式仍串行。
- **踩坑**：首轮并行因若干 helper 的 `static const std::string dirStr` 不是 `thread_local`（另一线程拿到同一路径）触发 `Permission denied`；改为 `static thread_local` 后通过。并行全量 **2455/2453/0/2/0，EXIT=0，wall 75.9s**（195.9s 串行 → 约 −61%；相对最初 290.1s 约 −74%）；`scripts/_tmp` 无残留 work 目录。

---

## 17. 补记（2026-12-23）：FC4-7 收尾（FC4 全部完成）

- 提交 `b11a43a`；结果记录 `scripts/fc4_7_result.md`。转正最后 2 个 xfail（N-18/N-28，xfailed 2→0）；新增 `SemaFc4G7`（6 TEST）、`CodeGenFc4G7`（1 TEST）、`RtStringFormat.NanNormalizedAndInfSignKept`。
- **N-18**：`ExprInferMisc.cpp:95-112` 对 `sync.Channel` 特判，报错含 `let ch: sync.Channel<int> = sync.Channel(cap)` 提示（只改诊断）；探针仍有 Parser 侧两条级联（语法层 MemberAccess 显式类型实参不支持）。
- **N-28**：`runtime/builtin/string.cpp:35-43` `formatDoubleShortest` 对 NaN 统一输出 `"nan"`，±inf 保持 `inf`/`-inf`；READMEs/03 补说明。
- **legacy 94/95**：逐条核对 READMEs/17（metadata 返回 List）与 READMEs/02（`|>` 拒绝说明）均与实现一致，零改动。
- **N-16**：`builtins/builtin.aurai` 新增 `int(x: float)->int` / `float(x: int)->float` 非 throws 重载；`CallInfer.cpp` 按实参类型延迟 throws 判定与白名单；`ExprCall.cpp:512-527` 生成 `static_cast<int32_t>` / `static_cast<double>`（向零截断/转 double；string 解析不变）；READMEs/03 补语义。
- **N-36**：元数据表评估结论：`ModuleSummary` 仅 Sema 成功后构建（`ModuleSummaryBuilder` 读 `sema.symtab_`），`DeclSymbols` 无已解析类型/字段且 Sema 不消费 ⇒ 不能单源；“元数据表贯穿”需在解析前先登记，按裁定落地 **(a) 两遍类型收集**：`declareTypeForwardDecls` 预注册、`resolveForwardTypeRefs` 二次解析/封口（`Symbol::forwardPending`，复用 SymbolTable）；CodeGen `CgPipeline.cpp` 按需发 `struct Name;` 与后置别名/enum 依赖优先提前发射（既有源码零漂移）。探针 f1/f2 均输出 `ok`。
- **验证（Lead 独立复验）**：探针 18 首错含新提示、28 `nan=nan`/`sqrt=nan`/`inf=inf`、16 `3`、36f1/36f2 `ok`；全量 **2463 tests / 2463 passed / 0 failed / 0 xfailed / 0 xpassed，EXIT=0，wall 68.3s**；used 6/6；`example/test.aura` 源 md5 `5f1760a5a360f4139d176434775abddd` 不变；A/B vs `fc4_b6_ab` **0 差异**、vs `fc4_b1b_ab` 17 差异（与 FC4-6 记录一致）；新基线产物 `scripts/_tmp/fc4_7_ab/`。
- **FC4 收尾**：N-01/N-02/N-03/N-05/N-06/N-07/N-08/N-09/N-10/N-11/N-13/N-14/N-15/N-16/N-18/N-19/N-20/N-21/N-22/N-23/N-25/N-27/N-28/N-29/N-30/N-31/N-32/N-33/N-34/N-35/N-36 与 legacy 90/91/92/94/95/96 已处理；剩余另行立项：N-26（FC4 结束后另立 feature：receive 返回 Optional<T>）、N-12（等 feature-19）、N-24→bug-225（variadic 后续 feature）、N-17→bug-226（等待设计）。

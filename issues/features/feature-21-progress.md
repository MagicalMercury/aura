---
type: feature_progress
feature: feature-21
status:
  - in_progress
current_step: Phase 7 **已提交 `4c4b5a2`**；Phase 8 **阶段 0–7 全部完成（2026-12-04）**——阶段 0：`kind="enum"` + `parseTypeInfo`；阶段 1：B1 元数据表 + 生成头 `#pragma once`；阶段 2：B2 reflect 类型族 + `Any` v2 + 3 批补批（实参位装箱 / 字段面+读取面 / **D13 kind-aware GC 扫描**）；阶段 3：enum 变体表 + `variants()` + `VariantSpec.value()` + `TypeInfo.auraName`（9→10 值）；阶段 4：B3 编译期方法形态 5/6；阶段 5：B4 `#where` 消费者 + B5 注解器 fun/method 多目标；阶段 6：B7 类型位求值 + B8 泛型精确化（`ImplRec`/`implHas` 精确比较/跨模块 where+impl/callable origins；T43/T44 因 `[T; N]`/`#fixed` 语法缺失顺延，台账 F1）；阶段 7：B10 文档收尾（READMEs 5 文件 + 台账，实测纠正 change.md 3 处）；**收口补批 s6-fix1/2/3**：B4 多签名 where 真修、C 崩溃（既有 UAF）修复、`Any` 变量赋值、多态函数值→`Callable` 改编译期诊断（主人裁定方案 B）、`return None` 修复；单测 **1922/1922 / 0 failed**；`example/` 端到端 rc=0、`used/1..6` 0/0/0；md5 未变；**已登记 bug-127 / bug-128 / bug-129 / bug-130（原误用 100–103 编号，已重排）**
updated: 2026-12-04
tags:
  - progress
  - metadata
  - compile-time
  - hash-syntax
related_issues:
  - "[[feature-21-compile-time-metadata-system]]"
  - "[[feature-10-reflection-library]]"
  - "[[feature-20-enum-type]]"
---

# feature-21 实施进度锚点（`#` 元数据与编译期体系 v0.4.1，断点续传权威）

> **本文件是断点续传的唯一权威**。上下文恢复后：**读本文件** → 读 [[feature-21-compile-time-metadata-system]] 对应 Phase 的规范章节（以附录 A 为准）→ `git status` 核对工作区 → 从「下一步」继续。**禁止重头开始。**
>
> **取代关系**：本锚点取代已删除的 `issues/features/hash-v03-feature-rewrite-progress.md`——那是 v0.3 **文档重写阶段**的占位锚点，该阶段已完成，其产物已被 v0.4.1 规范（feature-21）取代。
>
> **权威文档链（按优先级）**：
> 1. **规范正文**：`../../plan/done/question.txt`（v0.4.1，1105 行 / 66 轮问答）= feature-21 **附录 A**（逐字收录；2026-10-18 校验：806 个非空行 0 缺失）
> 2. **实现分期与验收**：feature-21 §5（Phase 0–8）/ §6（验收）
> 3. **reflect 库落地**：[[feature-10-reflection-library]]（§12 明确与本文分工）
> 4. **实施文档**：`change.md`（**尚未建立**；Phase 1 动工前必须写完并通过审查）
>
> **本锚点口径**：只记**进度与契约**，不复制规范正文（避免两处漂移）；设计细节一律以 feature-21 附录 A 为准。

---

## 1. 状态总览

| Phase | 范围 | 状态 | 出口判据（门禁） |
| :-: | :--- | :--- | :--- |
| **0** | 规范冻结：裁定 §13 未决项 → 写 `plan/` + `change.md` | ✅ **完成（2026-10-19 放行）**：`change.md` **1295 行 / md5 `f0eaabc34b670c5cddc8c75efc8262ad`**（F-1…F-6 / H-1…H-6 / N-1 全部落地；S1 顺序缺口已修） | §2 的 7 项 + plan 附录 B 的 A 组 12 项全部有结论 |
| 1 | 词法 / 语法骨架（16 形态可解析） | ✅ **完成（2026-10-19）**：S1–S10 + 独立验证批 V | 16 形态正例可解析；语法负例报错；**不要求求值** |
| 2 | `#const` 宏展开 | ✅ **完成（2026-11-01）**：S1–S7 + S5-F1 + S6-F1；**1701/1701**（见 §12） | §8.6.2 顺序两例 = **23 / 5**；循环 `import` 报错；残留 `#名字` 报错 |
| 3 | 编译期求值器 | 🟡 **实施完成 + V 批完成（2026-11-14）**：S0/S0.5/S1–S6 + R7 探针；**V 批 29 正例 / 47 负例全 PASS**；**1713/1713**；v0.4.2 已落（§9）。**但 V 批发现 2 项严重缺陷待修**（bug-120 递归栈溢出、bug-121 编译期 `==` 语义漂移）——Phase 3 能否关门待主人裁定 | §7.3 值域全覆盖；5 类禁止项全部报错；步数/内存上限 + 求值栈 |
| 4 | `#type` 登记 + `#where` + 挂载 | ⬜ 未开工 | §4.3 / §6.7 例集全过；同一配置器两次报错 |
| 5 | `#reflect`（编译期）+ reflect 库（运行期） | ⬜ 未开工 | `#reflect.target()` 可用；**零成本**（无 import + 无注解 ⇒ 产物零变化） |
| 6 | 注解器（`Code` / `Aura{...}` / `target.func`） | ✅ **完成（2026-12-01）**：P6-A1–A5 / B1–B2 / T（测试批）/ C 全批落地；**1820/1820**；提交 `268ffed` | §7.4 `Logged` 端到端 ✅；`Code` 出现在表达式位置报错 ✅ |
| 7 | `where`（泛型约束） | ✅ **完成并提交（2026-12-02 实施 / 2026-12-03 复核提交 `4c4b5a2`）**：S1–S5 全部落地；**1848/1848**；`example/` 回归通过 | §5.7 例集全过；实例化时检查；`where { T }` 不报错 |
| 8 | enum 替换（#26）+ **降级拯救**（合规审查 B1–B10）+ 文档 | 🟡 **规划中（v4，未开工）**：`plan/feature-21-phase8.md` v4（3 P0 + 9 P1 已修）+ `decisions.md` D1–D9 全裁 + `reflect-any-design.md` v2 + `known-degradations.md` 台账；P1-1 跨模块探针已实测 | `kind` 加 `"enum"`（D1=A 保持 string）；`variants()`/`value()` 完整；`Any` v2（A1–A4）；元数据表整表非空；B1–B10 全消；1848 + 54 新用例 |
| **V** | **独立验证批**（每期实施后必跑） | ✅ **Phase 3 V 批完成（2026-11-14）**：fresh eyes、不看实施报告；29 正例 / 47 负例全 PASS；报 F1–F7 | fresh eyes：**不看实施报告**、自造正/负例、两步铁律（`aurac` + `g++ -fsyntax-only`） |
| D | 文档收尾 | — | READMEs / `TODO.txt` / feature-21 状态回写 |

图例：🔴 阻塞 · 🟡 进行中 · ✅ 完成 · ⬜ 未开工

**当前断点（2026-11-14，Phase 3 V 批 + v0.4.2 完成）**：

- **Phase 3 两项出口已闭合**：① 独立验证批 V（fresh eyes，29 正例 / 47 负例全 PASS，主 Agent 已独立复跑 F1/F2/F3 与 P23）；② v0.4.2 规范修订（生效文本落 **§9**，`../../plan/done/question.txt` 原稿未动）。
- **提交**：全量 1713/1713/0 failed（2026-11-14 复跑，35.2s）；`example/compile.cmd` + `test.exe` 全绿；`example/test.aura` md5 `5f1760a5…` 未变；V 批用例保留在 `_v_batch\`。
- **Phase 3 关门待裁定**：V 批报出 **2 项严重缺陷**（下表 bug-120 / bug-121），规范门禁「上限必须编译错误、不挂死」「禁止静默错值」当前未达标。建议先修这两项再开 Phase 4。

### 1.1 V 批缺陷台账（2026-11-14）

| 编号 | 缺陷 | 严重度 | 状态 |
| :--- | :--- | :-: | :--- |
| [[bug-120-comptime-recursion-stack-overflow-before-depth-check]] | 编译期递归在 `maxCallDepth=256` 检查前栈溢出（简单形态 ~245、重栈帧 ~205） | high | ✅ **fixed**（方案 B：`task.h` trampoline + 19 函数协程化 + Env 迭代） |
| [[bug-121-comptime-eq-structural-vs-runtime-reference]] | 编译期 `==` 对 list/record/Optional 用结构相等，运行期用引用相等（静默错值） | high | ✅ **fixed**（`===` 新符号 + `Value.ident` 身份语义） |
| [[bug-122-comptime-hashfun-result-chain-call-rejected]] | `#f(...)` 返回值直接链式调用被拒（`only '#fun' calls are supported`） | medium | ✅ **fixed**（`callMethodOn` + `evalMetaCall` 分流） |
| [[bug-123-optional-unannotated-gets-list-hint]] | Optional 无标注时给 list 专用文案 | low | pending_fix |
| [[bug-124-comptime-union-value-unreachable]] | `Value::Kind::Union` 无构造点，union 活动变体不可达 | medium | **narrowed**（主人 2026-11-14 裁定收窄，见 §1.2） |

> **修复汇总（2026-11-14）**：全量 **1741/1741/0 failed**；`used/1–6` 全过；`example/test.aura` md5 未变；手册新增「`==` 与 `===`」示例（验证脚本 33/33）。实施记录见 `plan/编译期缺陷修复-bug120-124.md` §12。

> V 批其余观察（不单独立项）：F5 —— `spawn`/`sync` 报 `unsupported compile-time statement`、局部 `fun` 报 parser 顶层文案、`#reflect` 报 Phase 2 的 `'#const' reference`（三者**均报错不静默**，仅文案非专用）；F7 —— `plan/feature-21-phase3.md` §8.2 D3BlockConst 示例写 `#{ #const n=2; return n*4 }`，与「引用必须写 `#`」冲突（实测 `#n*4` = 8），属 plan 示例笔误，待同步。
>
> V 批结论：**未发现「求值失败后回退运行期」**（47 个负例全部 `exit=1` 且无 cpp 产物）。

**Phase 2 收官记录**：全量 **1701/1701**、`ConstExpand 26` / `MacroImport 10` / `ParserMeta 57`；`example/used/1–6` 6/6；`change.md` 1191 行 / `b14f148e`。**Phase 1 收官记录**：1658/1658、V 批 10 正例 aurac/g++ 双绿、悬挂 0.59s 返回。

### 1.2 ⚠️ 已收窄：union 值在编译期不可构造（bug-124，2026-11-14 主人裁定）

> **断点续传必读**：union 的编译期值语义是**主动收窄**，不是"还没实现"——后续会话不要把它当 TODO 随手补半套。

- **现象**：`Value::Kind::Union` 在 `src/CompileTime` 里只有消费点（`Value.h:73/111`、`Evaluator.cpp:52/115/678/770`、`EvalPass.cpp:535`），**没有任何构造点**（无 `makeUnion` / `kind = Kind::Union`）。
- **当前能力**：`let v: int | string = #(1)` 只支持「标注 + payload 回写」——回写成普通 `1`，联合身份丢弃（`EvalPass.cpp:535-542`）。
- **明确不承诺**：编译期 union 值的 `==` / `===`、活动变体分支、`#reflect` 对 union 的消费。
- **裁定**：2026-11-14 主人选择「暂时收窄」；缺陷笔记 [[bug-124-comptime-union-value-unreachable]] 状态置 `narrowed`。
- **重新评估触发条件**：Phase 5（`#reflect`）需要用 union 承载元数据值时，重新立项。
- **规范落点**：`feature-21 §9.2` 第 6 条值域表 union 行已改「已收窄」；`plan/feature-21-phase3.md` 的 Union 相关行已标注。

## 2. Phase 0 出口条件：§13 待裁定（7 项）

| # | 要定什么 | 影响 Phase | 备注 / 建议 |
| :-: | :--- | :-: | :--- |
| **4** | 四种读取路径（`Code` 型 `#fun` / `#reflect.target()` / `reflect.collect` / 编译器自身）的触发与裁剪时机 | 5 | 建议先定编译期两条，运行期两条随 reflect 库 |
| **11** | `method impl I` 判定：「存在至少一个 impl」vs「无结构匹配」 | 4 / 7 | 建议以现有 `impl` 解析结果为准，不新增语义 |
| **12** | reflect 示例与类型族一致性（`e.config` vs `e.metadata[0].config`；`e.invoke` vs `reflect.invoke`） | 5 | 与 feature-10 §12.1 同批定 |
| **19** | `Aura{...}` 完整语义 + 「不递归」+ 织入产物形态 | 6 | 依赖 reflect 库；「不递归」可先以负例钉住 |
| **20** | `#reflect.type(T)` 参数形态（字符串 / 类型实参 / 重载），与 #7 合并 | 5 | 语法倾向类型实参（`#reflect.type(#Player)`），需实测可行性 |
| **21** | 「类型作编译期一等值」的语法 | 5 / 6 | 与 #20 同批 |
| **26** | enum 替换：enum 成员名能否是关键字（`string`/`union`/`interface`/`fun`） | 8 | enum v1.1 已落地，**可直接写探针实测**，不必等实现 |

> **裁定回写格式**：在本表对应行追加「**裁定（YYYY-MM-DD）**：…」，并同步 feature-21 §4「未决前置」；若主人允许，另同步 `../../plan/done/question.txt` §13 状态列。

## 3. 已锁定契约（实施中不得擅自改）

| # | 契约 | 出处 |
| :-: | :--- | :--- |
| C1 | 规范正文 = feature-21 附录 A；语义有疑问**先查它**，不许自行"优化"或"简化" | 附录 A |
| C2 | `#const` = AST 宏：**无类型**（禁 `: T`）、不可重绑定、引用必须写 `#`（严格路线） | §8.6.1 / §9.1 |
| C3 | 两阶段流程：先展开 `#const`（全局顺序、作用域、多遍扫描、残留检查），再分析其它 `#` | §3.2 / §8.6 |
| C4 | 挂载相邻规则；同一声明挂同一配置器两次 ⇒ 编译错误（按**展开后类型**判定） | §4.3 |
| C5 | 挂载顺序：`#type` 先于 `#fun`；各自**从近到远** | §4.3 |
| C6 | `where`（AND / 约束类型参数）与 `#where`（OR / 约束挂载点）是**两个关键字**；`#type` 上 `where` 在前 | §5 / §6 / §3.3 |
| C7 | `#fun` 只能被 `#名字(...)` 调用；普通函数可被 `#g(...)` 调用（要求编译期求值，动态检查） | §7.2 规则 1/5 |
| C8 | `Code` 三个合法位置：挂载应用 / 语句位置注入 / `#const` 绑定；**禁止**表达式位置 | §8.4 |
| C9 | `target.func` = 已绑定实参的闭包（调用不写参数）；`#code` 不再存在 | §7.4 决策 1 |
| C10 | `Aura{...}` = 引述；引述时替换注解器作用域的值，其余名字留给目标声明作用域 | §7.4 决策 2 |
| C11 | reflect 库所有对象都是**只读视图**（`reflect.Any` / `reflect.Instance` 例外：它们是运行期值） | §10.1 |
| C12 | **零成本**：无 `import reflect` 且无注解 ⇒ 产物零变化 | §10.4 / §12.2 |
| C13 | 与 feature-10 分工：语法 / 编译期语义归本 feature，reflect 库落地归 feature-10；Phase 5 两笔记同批推进 | feature-10 §12 |
| C14 | 与 feature-20 边界：enum 已落地并可直接作值域；`#26` 替换**只在 Phase 8** | feature-21 §4 |
| C15 | `#io.sync` 不是阻塞项，也**不为它保留形态**（§1.5）；`#` + 标识符 + `.` 的指令语义保持不变 | §1.5 / §3.1 |

## 4. 各 Phase 执行要点

### Phase 1：词法 / 语法骨架
- **范围**：`#` 后接物九种骨架（§3.1）；`where` / `#where` 软关键字只在「体之前」按关键字解析（§3.3）；AST 节点 `MetaTypeDecl` / `MetaFunDecl` / `ConstDecl(hash)` / `EvalExpr` / `EvalBlock` / `WhereClause` / `MountWhereClause`。
- **验收**：16 形态正例可解析（只解析不求值）；语法负例报错；`#io.sync` 行为零变化。
- **风险**：`#ns.key = value` 指令 vs `#名字` 的歧义 —— 需 Phase 0 一并定「指令优先」判据（`#` + 标识符 + `.` 后接 `=` 仍是指令）。

### Phase 2：`#const` 宏展开
- **范围**：全局顺序（`import` 拓扑序 + 文件名字母序 + 循环报错，§8.6.6）；块级词法作用域与遮蔽（§8.6.7）；多遍扫描 + 残留检查（§8.6.2）；无括号插入（照搬 C 规则）。
- **验收**：§8.6.2 两个顺序用例结果分别为 **23 / 5**；循环 `import` 报「循环依赖，无法确定 `#const` 展开顺序」；残留 `#名字` 报「`#const` 引用未展开」。
- **风险**：顺序相关性语义（定义顺序影响结果）易被"想当然"实现成定义处解析 —— 必须按 §8.6.2 的「按位置的作用域，位置由展开过程决定」实现。

### Phase 3：编译期求值器
- **范围**：值域（§7.3）；5 类禁止项（IO / 并发 / 时钟随机环境变量 / 全局可变状态 / C++ 桥接 / 堆对象逃逸）；步数 + 内存上限；错误附**求值栈 + 源位置**；`#compile_error("信息")`。
- **验收**：`#(expr)` ≡ `#{ return expr }`；`#(c)` 非法、`#(#c)` 合法；超限报编译错误；失败**禁止**静默、**禁止**回退运行期。
- **风险**：普通函数「动态检查」（候选丁）——不要在编译期做静态纯函数分析。

### Phase 4：`#type` 登记 + `#where` + 挂载
- **范围**：挂载相邻规则、多条叠加、同配置器两次判错（§4.3）；`#where` 五界（§6.3）；挂载顺序（§4.3）。
- **验收**：§4.3 / §6.7 例集全过；挂载 `#fun` 返回非 `Code` ⇒ 编译错误；`#where { fun, method : throws }` 语义正确。
- **风险**：`Self impl I` 是复合界、`:` 不可省；`#where` 顶层逗号是 OR —— 与 `where` 的 AND 语义相反，易写反。

### Phase 5：`#reflect`（编译期）+ reflect 库（运行期）
- **范围**：`#reflect` = 预定义 `#type` + 单例 `#const`（建模甲）；双态签名（§10.4）；运行期静态表按需裁剪（§12.2）。
- **验收**：`#reflect.target()` / `#reflect.type(...)` 可用；`reflect.collect` 读到全部挂载；**零成本**产物零变化。
- **风险**：Q12 未裁定前**不得**实现 `e.config` / `e.invoke`；裁剪规则漏一条就会破坏零成本。

### Phase 6：注解器（`Code` / `Aura{...}` / `target.func`）
- **范围**：`target.func` 闭包；`Aura{...}` 引述 + 模型甲；`Code` 三位置；多个 `Code` 型 `#fun` 从近到远叠加。
- **验收**：§7.4 `Logged` 端到端（织入后 `log_enter` / `log_exit` 包住原函数体）；`Code` 在表达式位置报错。
- **风险**：`target` 替换进 AST 的具体形式**留空**（#19/#25）——不要自创形态；织入产物里出现 `#X(...)` 时按「不递归」处理（§7.4 留空项）。

### Phase 7：`where`（泛型约束）
- **范围**：目标 = 类型参数 + `Self`；三界（`impl I` / `by #f` / `{}`）；顶层逗号 = AND；同一参数多约束用 `{}` 包；实例化时检查（§5.6）。
- **验收**：§5.7 例集全过；具体类型名作目标报错；`where { T }` 不报错；`by #f` 收 `#reflect.Type`。
- **风险**：`where` **只约束、不引入**类型参数；调用方仍不写尖括号。

### Phase 8：enum 替换（#26）+ 文档
- **范围**：确认 enum 成员名能否是关键字 → 改 `reflect.Type.kind()` / `Entry.kind` / `Target.kind` / `MountKind` 值域；READMEs 同步（`02-lexical` 软关键字、`03-types` 的 `Code` / `#reflect.*`）。
- **验收**：`kind` 值域为 enum 且旧 `string` 用法全部迁移；全量回归 0 failed；`Examples` 17/17；`example/test.aura` md5 不变。
- **风险**：成员名与关键字冲突可能推翻整个替换 —— 所以 **Phase 0 就要实测**（§2 #26）。

## 5. 文件地图（预计改动面；实施时补 `文件:行号`）

| 层 | 文件 | 预计动作 |
| :--- | :--- | :--- |
| Lexer | `src/Lexer/*` | `#` 后接物骨架；`where` / `#where` 软关键字（体前才认） |
| Parser | `src/Parser/DeclParser.cpp` / `TypeParser.cpp` / `ExprParser.cpp` / `PatternParser.cpp` | 7 类 AST 节点的解析；挂载相邻判定；`where` / `#where` 子句 |
| AST | `src/AST/Type.h` / `Expr.h` / `Stmt.h` / `ASTPrinter.cpp` | 新节点 + printer |
| Sema | `src/Sema/Checker/*`、`src/Sema/SemAnalyzer.*`、`src/Sema/SemType.*` | 宏展开阶段、编译期求值调用、挂载登记、`#where` 校验、`where` 约束检查 |
| CodeGen | `src/CodeGen/*`（新增 `MetaGen` 一类）、`src/CodeGen/MetaEmit.cpp` | 符号元数据表、裁剪、`Code` 织入、静态表 emit |
| Runtime | `runtime/meta.h`、`builtins/reflect.aurai`（新建）、`runtime/builtin/reflect*`（新建） | `reflect.*` 视图类型与静态表读取 |
| 测试 | `test/lexer/` `test/parser/` `test/sema/` `test/codegen/` `test/rt/` | 每 Phase 独立套件；负例与两步铁律 |
| 文档 | `READMEs/02-lexical.md` / `03-types.md`、feature-21、feature-10、`TODO.txt` | 软关键字、元数据章节、状态回写 |
| 实施文档 | `plan/feature-21-phaseN.md`、`change.md` | 按 `plan_rule.md` 九段；`change.md` 含可执行代码 |

## 6. 风险登记

| # | 风险 | 影响 | 缓解 |
| :-: | :--- | :--- | :--- |
| R1 | `#ns.key` 指令与 `#名字` 语法冲突（现役 `#io.sync`） | Phase 1 | Phase 0 定「指令优先」判据；`#io.sync` 回归用例锁死 |
| R2 | `#const` 展开顺序语义反直觉（§8.6.2 顺序相关） | Phase 2 | 用 §8.6.2 的两例（23 / 5）作**判别力**测试，先红后绿 |
| R3 | 编译期求值器把运行期语义抄进来（IO / 全局状态） | Phase 3 | 5 类禁止项逐条负例；求值栈必须带源位置 |
| R4 | 元数据表裁剪漏项 ⇒ 破坏零成本 | Phase 5 | 产物级对比：无注解程序（如 `example/test.aura`）字节级不变 |
| R5 | `Aura{...}` / `target` 形态未定就自创实现 | Phase 6 | #19/#24/#25 未裁定前，Phase 6 只做「不递归」负例，不落织入 |
| R6 | enum 成员名关键字冲突推翻 #26 | Phase 8 | Phase 0 实测探针（enum v1.1 已就绪） |
| R7 | Phase 粒度太大导致回归面失控 | 全程 | 一期一闭环；每期后独立验证批（fresh eyes）才进下一期 |

## 7. 未提交清单（本 feature 相关，2026-10-18）

| 文件 | git 状态 | 说明 |
| :--- | :--- | :--- |
| `issues/features/feature-21-compile-time-metadata-system.md` | `??` 新建 | 规范载体（附录 A 逐字收录） |
| `issues/features/feature-21-progress.md`（本文件） | `??` 新建 | 进度锚点 |
| `issues/features/feature-08/09/11-*.md` | `M` | 已标弃用 |
| `issues/features/feature-10-reflection-library.md` | `M` | §12 对接 + 指针更新 |
| `issues/features/hash-v03-feature-rewrite-progress.md` | **已删除** | 占位锚点，由本文件取代 |
| `../../plan/done/question.txt` | `??` 未跟踪 | 规范手稿；是否入库待主人定（附录 A 已逐字收录） |

> 工作区另有 enum v1.1 + bug-89/110/111/112/113 的一大批未提交改动（与本文无关，见 `scripts/commit_msg_draft.txt`）。

## 8. 下一步（硬顺序）

1. **主人裁定**：plan 附录 B 的 **A 组**已裁（2026-10-18）：A-02 = **(c) 立即废弃指令**、A-11 = **暂缓**（`NamedType` 承载）、B-01 = **§4.3 残留**、B-06 = **`Self` 属 reflect**、C-02 = **A 类型实参**（配套 `type_of` 双态）；其余按默认。**仍待裁**：本文件 §2 的 §13 七项（#4/#11/#12/#19/#20/#21/#26，其中 #20/#21 已随 C-02 定下 A 方向，细节留 Phase 5）。
2. ~~**Phase 0-a**：写 `plan/feature-21-phase1.md`~~ ✅ **已完成（2026-10-18，裁定并入版）**：542 行 / md5 `a222dfe1638112b909f8322da7e3a7c9`；只读核查报告 `scripts/f21_phase1_recon_report.md`（C1–C9，23 条）。
3. ~~**Phase 0-b**：按裁定微调 plan → 覆盖写入 `change.md`~~ ✅ **已完成（2026-10-18）**；**外审修订（2026-10-19）**：F-1…F-6 全部采纳（数字经实测改写：CodeGen 15 处非 21；另补 Sema 4 处），`change.md` 现 **1253 行 / md5 `bab899c309c395cf497ea0f432e89367`**（F-1…F-6 + H-1…H-6 全部落地；新增 §0.4 parser 错误路径硬约定）。旧 enum v1.1 版备份 `backups/change-md/change.md.20261018_150903.pre-f21-phase1.md`（112,735 B / md5 `3824cd21…`）。**待放行实施**。
4. **Phase 1 实施**：审查通过后派子 Agent（串行）→ 主 Agent 复核 → **独立验证批** → 回写本锚点 → 进 Phase 2。
   - ✅ **S1（2026-10-19）**：删除 `parseConfigDecl` / `ConfigDecl` 全路径 + 过渡诊断；8 文件 `+12/−106`；**1607/1607 / 0 failed**；报告 `scripts/f21_p1_s1_report.md`。
   - ✅ **S2（2026-10-19）**：`Stmt.h` 约束类型 + `Decl` 字段 + `MetaTypeDecl`/`HashConstDecl`/`EvalBlockExpr`/`QuoteExpr`/`isComptimeMethod`；`Expr.h` 5 节点；`ASTPrinter` 9 个 print；**1607/1607**。
   - ✅ **S3（2026-10-19）**：`peekAt` / `consumeMemberName` / `parseMountPrefixes` / `parseMetaConstructAfterHash` / `parseHashCallAfterHash` + `parseDecl` 白名单挂载；探针正 0 / 负非 0；**1607/1607**。
   - ✅ **S4（2026-10-19）**：`parseHashDecl` + `parseMetaTypeDecl` + `parseBound`/`parseWhereClause` + `TypeParser` `#`/`type` + `parseParam` `#` + `errorAt`；**1607/1607**；文档补 D-17/D-18。
   - ✅ **S5（2026-10-19）**：`parseMetaFunDecl` / `parseHashConstDecl` + 真实分派 + 接收者 `#Type`；4/5 探针绿；`s5_recv` **预期红**（CodeGen 未过滤 `#Command`，产物 `void #Command::run()`，S8 处理）；**1607/1607**。
   - ✅ **S6（2026-10-19）**：`parseHashExpr` / `parseMetaSuffix` / `parseHashStmt` + `Aura{}` + 成员名白名单；6/6 探针到 Sema（`unknown expression node` 属预期，S8 换诊断）；**1607/1607**。
   - ✅ **S7（2026-10-19）**：六处 `where` 挂点接通；负向控制（非法界 `impl` 缺名）逐点报错证明真的进了 `parseWhereClause`；**1607/1607**。
   - ✅ **S8（2026-10-19）**：`isComptimeDecl` + Sema 6 点 + CodeGen 9 点 + Module 2 点 + Registry 1 点 + 两处兜底；**1607/1607**；主 Agent 复验：`#fun`/`#const`/`#type`/`#fun main` 产物与基线**除文件名注释外逐字相同**、`#Command` 0 命中、两条诊断正确。
   - ✅ **S9（2026-10-19）**：`test_parser_hash.cpp`（24 正 / 19 负 / 6 回归，308 断言）+ `ScanExcludesComptimeDecls`；全量 **1657/1657**。
   - ✅ **S10（2026-10-19）**：`READMEs/02-lexical.md`（`where` 软关键字 + 「编译期元数据前缀 `#`」小节）+ `builtins/io.aurai` 注释更正。
   - ✅ **V（2026-10-19，独立验证）**：不看实施报告、自造 10 正例 + 负例 + 悬挂；正例 aurac/g++ 双绿且产物无泄漏；负例全部命中预期文案；**无悬挂**。
   - ✅ **P1-1 修复（2026-10-31，外审 §十六）**：`parseBound(bool allowThrows)`——`where` 拒绝 `throws`、`#where` 允许；新增 `WhereThrowsRejected`；全量 **1658/1658**。**P1-3 裁定：不做块内挂载**（无局部函数；挂载仅顶层，写入 v0.4.2 边界）。

5. **Phase 4a/4b 实施（2026-11-15）**：✅ **完成**——见 §9 变更日志末行；三支子 Agent（4a 核心 / 4b reflect / 测试批）均经主 Agent 独立复核：编译 `no work to do`、全量 **1746 → 1769/1769**（测试批 +23 用例）、`example/test.aura` md5 未变、example 冒烟通过、4a/4b 探针全 PASS。**下一步：Phase 5**（完整 reflect：`type`/`target`/`metadata`/`invoke`/`call`/运行期静态表 + 五界校验 + `#fun` 返回 `Code` 检查）。

6. **Phase 8（规划中，2026-12-03）**：`plan/feature-21-phase8.md` **v4**（8 阶段 / T1–T50b / F1–F37）已吸收 v3 审查 **3 P0 + 9 P1**；`feature-21-phase8-decisions.md` **D1–D9 全部裁定**（D8=F22 采纳实现+补文档；D9=F25 保留 `bool` 在 `Comparable` 内置表）；`../../plan/done/reflect-any-design.md` v2（`Any` A1–A4）；P1-1 探针实测见 `scripts/f21_p8_probe_enum_import/`。**下一步：Plan v4 外审 → 覆盖写 `change.md` → 按阶段实施**（阶段 0 可先动，独立小修）。

## 9. 变更日志

| 日期 | 事件 |
| :--- | :--- |
| 2026-10-17 | v0.4.1 规范定稿（`../../plan/done/question.txt`，1105 行）；feature-21 建立；feature-08/09/11 标弃用；feature-10 更新（§12 + 指针） |
| 2026-10-18 | 本锚点建立；删除 `hash-v03-feature-rewrite-progress.md`（v0.3 文档重写阶段已完成，产物被取代） |
| 2026-10-19 | 外审 F/H/N 三轮修订完成；**S1 完成并复核**（1607/1607）；`change.md` = 1295 行 / `f0eaabc3…`；发现并修掉 S1 顺序缺口（`parseHashDecl` 在 S3 才存在，S1 用内联过渡诊断） |
| 2026-11-01 | Phase 2 实施稿写入 `change.md`（870 行 / `34981465`）：`#const` 展开、`Aura{}` unquote、引述体声明、裸名延迟、`ConstTable`+`pub`、宏 import 边集不动点、节点上限；Phase 1 原稿备份 `backups/change-md/change.md.20261101_105720.pre-f21-phase2.md`（md5 `0d729c8f…`）。**待外审** |
| 2026-11-01 | 按外审 R-1…R-16 修订 `change.md`（943 行 / `95fc7f0c`）：working 建表、类型化遍历、残留前置+owned value、单文件展开、闭包文件集+绝对上限、路径基准接线、unquote 分类修正；R-9 保留 MetaCall 前缀 |
| 2026-11-01 | 第二轮外审 N-1…N-10 修复 `change.md`（1046 行 / `a4b28494`）：当前 AST 替换、rewriteBlock+三表、pub 绕过、表达式位/声明位诊断、closure 过滤、imports 绝对化、单文件 stamp、自引用去重、裸名挂载复检 |
| 2026-11-01 | 终审 N-13…N-31 修复 `change.md`（1166 行 / `a43f69f1`）：字面 Aura 放行、块级 Decl 转发、接口默认体、语句位白名单收窄、reportedRecursive 提升、quoteDepth_、null/前缀防御 |
| 2026-11-08 | Phase 3 S0 / S0.5 / S1 完成：A15 显式进入 `EvalBlockExpr`、L1 泛型可选 `<...>`、只读核查报告（33✅/10❌/8⚠️，`change.md` 据其修正）；1701/1701 |
| 2026-11-09 | Phase 3 S2–S6 完成（Value/TypeInfo + DeclIndex、Evaluator 表达式/语句层、EvalPass/valueToAst/main、12 新用例）→ **1713/1713**；R7 探针条件通过（payload 回写通过；“`Value::Union` 标签保留”登记为后续增强）；`change.md` 增 §13 → 2364 行 / `ae9ee0cf` |
| 2026-11-10 | 会话迁入新框架并复核：`cmake --build build` = `no work to do`、全量 1713/1713/0 failed、`example/test.aura` md5 未变、`change.md` 2364 行 / `ae9ee0cf` 一致；**修正本文件过期的状态总览与「当前断点」**（原仍写 Phase 2/3「未开工」、断点在 Phase 0-a），并把“Phase 3 缺 V 批 + v0.4.2 文档”写成硬门禁 |
| 2026-11-14 | **Phase 3 出口两项闭合**：① 独立验证批 V 完成（fresh eyes，29 正例 / 47 负例全 PASS，F1–F7 台账，主 Agent 独立复跑 F1/F2/F3/P23）；② v0.4.2 规范修订落 **§9**（11 条生效文本 + 阶段表 + 已知缺口，`../../plan/done/question.txt` 原稿未动）；③ 文档：新增 `READMEs/17-compile-time.md`、`02-lexical` 交叉链接、`change.md` §10 落点；④ 缺陷登记 bug-119 / bug-120（含 V 批第二形态）/ bug-121 / bug-122 / bug-123 / bug-124；全量 1713/1713 |
| 2026-11-14（晚） | **4 项编译期缺陷修复闭环**：bug-122（`callMethodOn` 链式调用）、bug-121（`===` + `Value.ident` 身份语义 + Sema/CodeGen 双保险）、bug-120（方案 B：`task.h` trampoline + 19 函数协程化 + Env 迭代）、bug-124（收窄登记）；全量 **1741/1741**、`used/1–6` 全过、`example/test.aura` md5 未变；手册 §17.3.2 新增「`==` 与 `===`」（验证脚本 33/33）；执行记录见 `plan/编译期缺陷修复-bug120-124.md` §12 |
| 2026-11-15 | **Phase 4a/4b 实施完成**（`change.md` v3，四轮外审定稿）：新建 `MetaRegistry`（`#type` 登记 + 可见性）/ `MountTable`（挂载表）；`EvalPass` 三子阶段（A 元数据求值 → B 挂载表 → C 普通表达式，均含 `EvalFailure` 捕获）；`evalMetaConstruct`（构造值 + 独立值限定编译期语境）；Sema `MetaMountChecker`（record `canonicalName`、int 严格/float 收 int、泛型 `T` 跳过、`ErrorSemType` 单独文案、`#where`/注解器报未支持）；4b 编译期 reflect（`\x1f` 哨兵 + `type_of`/`type_equal`/`collect` + 容器递归回写守卫）；`main` 单/多文件两遍接线。全量 **1746/1746**、`example/test.aura` md5 未变、example 冒烟通过、A1–A11/B1–B9 探针全 PASS；两支子 Agent 均由主 Agent 独立复核。**未提交** |
| 2026-11-15（晚） | **4a/4b 测试批**：新增 `test/sema/test_sema_meta_mount.cpp`（15 个 TEST，A1–A11）+ `test/compile_time/test_eval.cpp` 追加 8 个 TEST（B1/B2/B4/B5/B7/B8/B9/A10，纯追加 268 行）；**全量 1769/1769 / 0 failed**（主 Agent 独立复跑同）；driver 补 `#const` 展开（与 `main.cpp:155-165` 同序）——`change.md §6.1` 骨架漏此步；测试批中发现并沉淀技能 `aura-ct-meta-test-harness`。**未提交** |
| 2026-11-24 | **Phase 5 前置：change.md v4 审查 + v5 修订派发**。`out.md`（v4，Changes Requested：10🔴 R1–R10 / 14🟡 M1–M14 / 12Y）；主 Agent 抽检 9 条硬阻塞全部成立（R1 声明名硬关键字、R2 `aura_rt.h` 缺 reflect、R3 `Array<T>` 无 `data()`、R4 `SymbolInfo` 无 index、R6 `make_type_error` 无 `std::string`、R7 `ct::TypeInfo` 无 `toString`、R8 `typeIndex_` 不存在、R9 `Optional[Type]` 语法错、M9 `inDeclPrefix_` private）；**主人拍板 4 项**：R1 改 `DeclParser.cpp:604/:836` 用 `consumeMemberName`、M2 interface 挂载本轮不做、**M4 只做原稿定下的 `Any` 类型（删 change.md 自创的 `any_int`）**、M7 泛型目标推迟；**追补 K6**：原稿 §10.1/§10.2/Q63 的 `Any` 三条强限制（运行期值非视图 / 禁止未知类型 / 必须可推断类型 + `type_` 仅静态 `TypeInfo`——`ArrayChunk<Any>` 不扫描元素区，指向堆会悬垂）。修订简报 `scripts/f21_p5_v5_revision_brief.md`；v4 备份 `backups/change-md/change.md.20261124_203604.v4-pre-v5.md`（md5 `2222980507…` / 1008 行）；**v5 已定稿（1222 行 / 71,638 B / md5 `C0936CD8B2BF58803ECB62740706E06D`，+214 行）并由主 Agent 独立复核通过**：行数/md5/Date 行、硬指标 grep（`Optional[`=0、`MetaMerger.cpp`=0、`->data()`=0、`toString()`=0、空注解表=0）、R1–R10 逐条落点、M1–M14、Y1–Y12、K6 六处（值族/视图族、`type_` 非空、GC 硬约束）、§1 文件表 4 行、§11 W16/W17/W18 + B5b/B8' 全在；`any_int` 仅余 4 处否定说明（防回归，保留）；今日 19:00 后无任何源码文件被修改。**未提交** |
| 2026-11-24（P5-1） | **P5-1 完成**：`Bound.selfTarget`（`Stmt.h:365`）+ `parseBound(allowMount)` 改名（`Parser.h:123` + `DeclParser.cpp:482` + 全部调用点）+ Self 分支（`:484-498`，逐字按 v5 §3.2）+ Pack 禁嵌套（`:525-526`）+ `#where` 重复目标（`:542`/`:551-553` + `#include <set>` :3）。主 Agent 独立复核：`cmake --build build` rc 0、全量 **1769/1769**、Parser 三探针 W4→走到 Sema「not implemented yet (Phase 5)」（无 parser 错）、W11→`duplicate target 'fun'`、W15→`'{...}' cannot nest`；**偏差 A 裁定**：补改 `Parser.h:123` 形参名 `allowThrows→allowMount`（§3.2 明写签名改名）。**未提交** |
| 2026-11-24（P5-2） | **P5-2 完成**：`MountRecord.at`（`MountTable.h:19` 前向声明 + `:34` 字段）+ `EvalPass.cpp:222` `rec.at = mc` + `SemAnalyzer.h:600-602` 三声明 + `MetaMountChecker.cpp` 五界（`declMatchesTarget` :60、`receiverTypeName` :69、`implHas` :106 **直调 `recordTypeKey` 无复制**、`checkBound` :112、`checkWhere` :151 的 **M7 白名单先于 `declMatchesTarget`**、`checkMetaMounts` :170 的 **M2 interface 分支 + 前缀锚点**）。**既有测试 A8b**（Phase 4 断言 `'#where' validation is not implemented yet (Phase 5)`）因行为被取代，由主 Agent 改为 `A8bWhereMountAccepted`（断言通过 + 无错误，与 W7 同义；A9 annotator/Phase 6 不动）。主 Agent 独立复核：`cmake --build build`/`test/build` rc 0、全量 **1769/1769**（含改后的 A8b）、探针 W16 `annotating an interface is not supported in Phase 5 (recorded gap D18)`（锚 `#H{}`，证明 `rec.at` 生效）、W17 `mount target 'T' ... deferred`（**双诊断**：随后还有 `cannot be mounted here`，P5-9 断言须用 contains 且知晓两条）。`Evaluator.cpp:857/:867` 两处 "not implemented yet (Phase 5)" 属**编译期 reflect 兜底**（P5-4 范围），非本批残留。**未提交** |
| 2026-11-24（P5-3） | **P5-3 完成**：建模甲 `builtinBindings_`（`Evaluator.h:185-188` 私有成员 + 注释；`Evaluator.cpp:59-69` 构造体注入 `reflect`（`Kind::Record` + `"\x1freflect"`，签名/初始化列表未动）；`:217-220` `MetaValueRefExpr` 查表取代 4b 名字特判）+ **P5-D21 保留名**（`DeclParser.cpp:391-397`：`parseHashConstDecl` 检测 `#const reflect` ⇒ `'reflect' is a builtin name and cannot be redeclared`；`let reflect` 不报）。主 Agent 独立复核：`cmake --build build` rc 0、全量 **1769/1769**、`CompileTimeReflect` **8/8**（4b 回归）、探针 `#const reflect` 报错（`(got "=")` 为 Parser 全局 token 后缀）、`let reflect` rc 0（生成 `int32_t reflect = 1;`）。`\x1freflect` 方法分派一字未动。**未提交** |
| 2026-11-24（P5-4） | **P5-4 完成**：新建 `TypeIndex.h`（34 行）/`TypeIndex.cpp`（42 行）逐字按 §2.1/§2.2（`#type` 优先、`pubCount>1 ⇒ ambiguous`）；`Evaluator` 加 `typeIndex_`/`setTypeIndex`（h:89/:203）、`typeIndexIdOf`/`elemTypeName` **成员化**（cpp:1059/:1068）、`#reflect.type` 分支（:864-878，`amb` 两次接住 :872/:875）、`type_of` 带 id（:321-337）、`type_equal` 按 id（:340 起）；`EvalPass` 注入（h:50/:89、cpp:86-91）。**既有测试 B7**（4b 断言 "`#reflect.type` is not implemented yet (Phase 5)"）随实现失效 ⇒ 主 Agent 改为 `B7ReflectTypeRejectsNonTypeArgument`（断言 `'#reflect.type' expects a type name`；正向 `#reflect.type(#T)` 依赖 P5-5 豁免）。主 Agent 独立复核：编译 rc 0（GLOB 自动纳入新 .cpp）、全量 **1769/1769**、`CompileTimeReflect` **8/8**。**未提交** |
| 2026-11-24（P5-5） | **P5-5 完成**：ExpandConst 类型实参豁免——`CompilationDriver.h:55-56` `expandSingleFile` 加 `const std::set<std::string>& typeNames = {}`（默认空 ⇒ 旧调用点零改动，`main.cpp` 未被迫改）+ `CompilationDriver.cpp:246-268` `typeNamesOfProgram()`/`collectTypeNamesByFile()` + `run()` 逐轮构建下传（:385/:433/:437）；`ExpandConst.h:61-73` `TypeNamesByFile` + `runConstPasses/checkResiduals` 可选参数；`ExpandConst.cpp:192-213` exprSlot 识别 `#reflect.type`（callee 不下钻）、`:270-274` **protected** `inReflectTypeArg_`/`typeNames_`、`:489-504` Rewrite 豁免、`:549-583` Residual 豁免 + **M9③** 文案（:579 逐字）。主 Agent 独立复核：编译 rc 0、全量 **1769/1769**、探针 `#reflect.type(#Player)` 被 ExpandConst 放行（随后 Eval 报 `unknown type '#Player'` 属预期——TypeIndex 接线在 P5-8）、`#reflect.type(#Nope)` 命中 M9③ 文案；`#Player` 裸用仍报 `'#const' reference ... not defined`（豁免只在实参位）。**事故（已恢复）**：子 Agent 一次 `Set-Content` 致 `ExpandConst.cpp` 双重编码损坏，`git checkout --` 误丢工作区未提交版（前序批次的 `final`/`ranges::`/`views::`/`removeConstDecls(const)` 风格改动），随后用临时备份 GB18030 逆转换 + HEAD 合并恢复；主 Agent 复核：乱码 **0**、`final`/`ranges::`/`views::` 均在、删/增功能行平衡（36/41）、编译+1769 全绿 ⇒ **代码无丢失**；残留风险仅 131 行中文注释措辞可能与原未提交版有差异（纯注释，无行为影响）。**未提交** |
| 2026-11-24（P5-6） | **P5-6 完成**：运行期表链路（7 类文件）——`runtime/meta.h`（`AnnotEntry` 6 字段 + `kAnnotTable`/`kAnnotCount` + `TypeKindBits::CompileTime=1u<<10`/`Fun=1u<<11`）、`runtime/builtin/reflect_tables.cpp` **新建**（`extern __attribute__((weak))` 默认表，缺 `extern` 会报 "weak declaration must be public"）、`MetaCollect.h/.cpp`（`MountedAnnot` + `annotations` + `collectAnnotations` + `serializeMounts` 完整实现）、`MetaEmit.h/.cpp`（`renderTables(merger, reflectUsed)` + `emitAnnotArrays` 两处 R10 + `kAnnotTable` 在命名空间闭合前/M12 + 级联 M13 + kB 表加位10/11）、`CodeGen.h`（`CodeGenConfig.annotations/reflectUsed` + `reflectUsed_`）、`CodeGen.cpp`（`#type` 合成在 `isComptimeDecl` 早退前/M10 + M14 时序 + 传参）、`main.cpp`（单/多文件通道）。主 Agent 独立复核：`cmake --build build`/`test/build` rc 0、全量 **1769/1769**、探针 3 组**复跑**（p1 真实条目 `{1u,0,"Anno",...}` + `kAnnotNames_0[]={nullptr}`、p2 gate 0 命中 rc 0、p3 R10 占位表）。**裁定 3 处偏差**：① `serializeMounts` 补普通 `TypeDecl` 分支（**保留**；§7.4 漏列，缺则 `#Anno{}` 挂普通 `type E` 的注解静默丢失）；② M13 新参数带默认值 `reflectUsed=false`（**保留**；`test_codegen_meta.cpp:387`/`test_codegen_frames_p4a.cpp:409` 单参直调，改签名就得动测试）；③ `#type` 合成 `kind` 写字面量 `1u << 10`（**保留**；`src/` 不 include runtime 头）。v5 已同步 5 处补丁（§7.4 TypeDecl、§8.1a `extern` weak、§8.5 字面量、§8.4 M13 默认参数、§12 R9）。**未提交** |
| 2026-11-24（P5-7） | **P5-7 完成**：`BuiltinRegistry.h:298-303` 6 值类型 + `runtime/builtin/reflect.h`（73 行）/`reflect.cpp`（173 行）+ `builtins/reflect.aurai`（29 行）+ `aura_rt.h:21` + `ModuleManager.cpp:439` + `test/rt/test_reflect.cpp`（128 行，4 TEST）。**越界修复 3 处（均保留）**：① **R1 终于落地**（`DeclParser.cpp:638/:872` 改 `consumeMemberName`；P5-1 未做 ⇒ `import reflect` 解析死循环，必须补）；② `SemTypeUtils.cpp:515-527` + `BuiltinRegistry.h:405-417` 的 `Optional<X>` 返回（原先只取基名 ⇒ `aura_rt::Optional*` 坏 C++）；③ `Method` 字段 `name`→`name_`（C++ 不允许成员与方法同名）。**`symbolByIndex` 裁决**：先试在 `reflect_tables.cpp` 加 weak 函数 **失败**（PE/MinGW 下 weak 函数体直连本 TU 的 weak 表，测试强定义进不去，3 用例红）⇒ 回退为 `reflect.cpp` 私有 `symbolAt`（extern 引用表，链接器可解析强定义）+ 原因注释；`test_reflect.cpp` 的 fake 表补 **`extern`**（命名空间 `const` 默认 internal linkage）。主 Agent 独立复核：`build`/`runtime/build`/`test/build` 三处构建 rc 0、全量 **1773/1773**、`ReflectRuntime` **4/4**、探针 p1（挂载+import）与 p2（`reflect.type("E")` ⇒ `aura_rt::Optional<aura_rt::reflect::Type>*`）**完整 g++ 编译 rc 0**。**构建教训**：`src/main.cpp:307/:757` 写死链接 `runtime/build/libaura_rt.a`，根 `build` 只更新 `build/runtime/` ⇒ **runtime 源改动后必须 `cmake --build runtime/build`**（本次已补跑，lib 22:01:50）。**未提交** |
| 2026-11-24（构建修正·方案 C） | **主人拍板 C：改链接路径（治本）**。`src/main.cpp:307/:757` 的链接库 `runtime/build/libaura_rt.a` → **`build/runtime/libaura_rt.a`**（根 build 产物）⇒ 根 `cmake --build build` 即可更新生成程序实际链接的 runtime 库，消除「根 build 产物 / 独立 runtime/build 产物」双份歧义；`runtime/build` 只保留给 `ASAN_Test.ps1`（Step 4 用 `-S` 只生成 .cpp、Step 5 clang++ 直链 ASAN 库，不经过 aurac 的链接命令，已核实 :185）。**回退**：`reflect_tables.cpp` 的 weak `symbolByIndex` 删除（PE/MinGW 下 weak 函数体直连本 TU weak 表，测试强定义进不去）；`test_reflect.cpp` 的 `extern` 删除（实测不必要——去掉 weak 函数后 1773/1773 全绿，MinGW PE 链接比标准 internal-linkage 规则宽松）；保留 `reflect.cpp` 的 `symbolAt` helper（extern 引用表，链接器可解析到测试强定义）。主 Agent 验证：`cmake --build build` rc 0、`build/runtime/libaura_rt.a` 生效、`simple.aura` 与 `refl.aura`（`import reflect` + `reflect.type("E")`）编译链接 **rc 0**、`refl.exe` 运行输出 `ok`、全量 **1773/1773**。**未提交** |
| 2026-11-24（P5-5r 裁定 C） | **P5-5r 完成**：主人在查证「原稿无跨模块限制、plan v7:162 = 同模块优先/跨模块仅 pub/多 pub ambiguous」后裁定 **C**——回退 P5-5 的「只本模块」实现：`CompilationDriver.h/.cpp` 删 `typeNames` 参数 + `typeNamesOfProgram`/`collectTypeNamesByFile`/`TypeNamesByFile`；`ExpandConst.h/.cpp` 删 `typeNames_` + M9③ fail，两 walker 改为 `if (inReflectTypeArg_) return;`（**一律豁免**），仅保留 `inReflectTypeArg_` 语法位识别（protected :267）。主 Agent 独立复核：`typeNames_`/`only types declared` **无实现残留**（4 处命中均无关/说明注释）、`build`/`test/build` rc 0、全量 **1773/1773**、4 探针复跑（P1 本模块 rc 0；P2 `unknown type '#Nope'`；**P3 跨模块 `pub` rc 0**；P4 跨模块非 pub `unknown type '#Other'`）。v5 已同步 5 处：§6.1/§6.2（C 方案）、§11.1 W18→**W18a/W18b**、§13 P5-5 行、§12 R3。**未提交** |
| 2026-11-29（P5-9 收尾） | **Phase 5a/5b 实施完成 + 收尾验证**（主 Agent 实测）：全量 **1773/1773**；**零成本 B6' 两分支**——① 无 `import reflect` ⇒ 生成码 `kAnnot|reflect` **0 命中**（gate）；② `import reflect` + 0 注解 ⇒ 仅 R10 占位 `kAnnotTable[] = { {0u,0u,nullptr,nullptr,nullptr,0u} }` + `kAnnotCount = 0`。**文档收尾**：`READMEs/17-compile-time.md` 更新（:4 全局状态、:13 能力表、§17.6 标题+警告、§17.6.2 示例注释、§17.6.4 阶段表 9 行、**新增 §17.6.5 运行期 reflect 库**）；`change.md` 头部标「**已实施（5a/5b）**；**5c 未完成**」。**5c 阻塞**：`by #f` + `target`/`metadata` 无实现设计（change.md 仅 §0 范围与 §11.3 X1；plan v7 仅 D19/D20）⇒ 需单独 plan 轮次。**未提交 89 项**（73 M + 16 ??：Phase 4/5 源码、`runtime/builtin/reflect*.{h,cpp}`、`builtins/reflect.aurai`、`TypeIndex.*`、`MetaRegistry.*`、`MountTable.*`、`MetaMountChecker.cpp`、`test_reflect.cpp`、`test_sema_meta_mount.cpp`、`plan/feature-21-phase{4,5,5-decisions}.md`、`change.md`、`out.md`、`progress`、CMake×2、`READMEs/17`）。 |
| 2026-11-29（5c-1） | **change.md 已覆盖为 5c 实施稿**（备份 `backups/change-md/change.md.20261129_151747.pre-f21-phase5c.md`，1252 行 / `3C0F175F…`；新 change.md **562 行** / `3B9D2C9B…`）。**5c-1 完成**：新建 `Sentinel.h`（42 行：前缀常量 + `stripMeta` + `reflectViewTypeName`（含裸 `\x1freflect`）+ `literalText` **inline 定义**）+ `MountTarget.h`（24 行：`mountTargets()`/`mountTargetMatches`）；Sema 本地四界删除（`declMatchesTarget`/`kMountTargets` **0 残留**，F10）；`Evaluator.h:42` `struct MountRecord;` 前向、`:96` `makeTargetView` public、`:145-147` 三 private helper；`Evaluator.cpp` 新增 `targetNameOf`（B5/N11）、`kindNameOfInfo`（Y4/N14，映射与 `type_of` 同口径）、`makeParamSpec`（B6/F12）、`makeTargetView`（宽集；type/interface 空列表）；`type_of` 用 `reflectViewTypeName`；`MetaCollect.cpp`/`EvalPass.cpp` 三处前缀收敛。主 Agent 独立复核：编译 rc 0、全量 **1773/1773**、`CompileTimeReflect` 8/8、探针 `type_of(#reflect.type(#Player)).name()` ⇒ `intern_string("reflect.Type")` + 运行输出 `reflect.Type`。**未提交** |
| 2026-11-29（5c-2） | **5c-2 完成**：`Evaluator.h:98-115` `currentMount_`（private）+ `setCurrentMount` + **嵌套 `CurrentMountGuard`**（RAII，F9 访问段 private→public→private）；`:117-120` `makeMetadata`/`makeConfig` private；`Evaluator.cpp:400-421` 两视图实现（Config 摊平 + `cfg.type`、Metadata annotator/config）；`:1001-1005` `\x1freflect.target` 分派（非挂载上下文专属 fail）、`:1006-1018` `metadata`（过滤 `decl` + 含自身）、`:1033-1043` `\x1freflect.Config.get`（**在 `isBuiltinMethod`(:1048) 之前**，Y6）。主 Agent 独立复核：编译 rc 0、全量 **1773/1773**、`CompileTimeReflect` 8/8、探针两条文案逐字命中（`'#reflect.target'/'#reflect.metadata' is only available during mount evaluation`）。偏差（接受）：`metadata` 分支外包 `if (mountTable_)` 防空指针（与 `collect` 同风格）；`makeMetadata` 的 List 未设 `ident`（X6 不依赖）。**⚠️ 本批简报漏列 `callMountPredicate`**（change.md §3.1:144-145 声明 / §3.3:283-294 实现；5c-1 批也只列了 `makeTargetView`）——已由 5c-3 批补齐（`Evaluator.h:97-100` 声明 / `Evaluator.cpp:400-413` 实现），后续批次勿再假设「前置已就绪」时跳读 change.md。遗留：正向路径待 5c-3 接线后验证。**未提交** |
| 2026-11-29（5c-3） | **5c-3 完成（含补 5c-2 漏项）**：**补漏**——`Evaluator.h:97-100` + `Evaluator.cpp:400-413` 补 `callMountPredicate`（change.md §3.3 逐字：`Env env` + `callFun(...).wait()` + 非 bool fail；grep 三处：声明 :99 / 实现 :404 / 调用 :309）；**5c-3**——`MountTable.h:34-63` `ByResult`（itemIndex/packPath/funName/passed/error）+ `byResults` + `recordsMutable()`（N4）；`EvalPass.h:59-67` 4 声明；`EvalPass.cpp:251` `collectMounts` 末尾调 `evaluateMountPredicates()` + `:258-315` 4 实现（模块过滤 N3 / target 过滤 B3 / Pack 递归传 **Bound** F2 / `e.message` F1 / 只记录不报错——258-315 内 `diag_.error` **0**）。主 Agent 独立复核：编译 rc 0、全量 **1773/1773**、三处 grep 一致、`ByResult`/`recordsMutable` 逐字、Pack 递归片段正确。偏差（接受）：补 include `<cstddef>`/`<vector>`；`makeTargetView` 在 try 外（其内部异常会冒泡，5c-4 可决定是否移入）。**未提交** |
| 2026-11-29（5c-4） | **5c-4 完成**：`SemAnalyzer.h:25-26` `struct MountRecord;`/`struct ByResult;` 前向 + `:602-614` 新签名/`findByResult`/`lastMountFail_`；`MetaMountChecker.cpp` 的 `checkBound`（:106-172：各失败分支**覆盖写** `lastMountFail_`、By 分支 :147 `findByResult`、Pack 路径 :162-169）、`findByResult`（:176-183）、`checkWhere`（:185-207：下标循环 + `ct::mountTargets()`/`ct::mountTargetMatches` + 每条记录开头清空 + Pack 路径）、`checkMetaMounts`（:220-228：**一条** `cannot be mounted here` + `": " + lastMountFail_`）。占位文案 `'by #f' bounds require #reflect` 在 src/ **0 处**。主 Agent 独立复核：编译 rc 0、全量 **1773/1773**、`SemaMetaMount` **15/15**、探针三连（**X1 通过 rc 0**；X2 `… cannot be mounted here: 'by #small_params' predicate returned false`；X4 `…: 'by #bad' predicate must return bool`）——**`by #f` 已真正生效**。偏差（接受）：额外 `struct ByResult;` 前向（返回 `const ct::ByResult*` 必需）、Self-impl 非 method 分支补 `lastMountFail_`（F7）。**未提交** |
| 2026-11-29（5c-5） | **5c-5 完成**：新建 `test/compile_time/test_by_predicate.cpp`（**299 行**，suite `Phase5cByPredicate`，7 TEST：X1–X7）。driver 照 `runMetaPipeline` 并**补 `TypeIndex` 注入**（X7 必需；4b driver 只测负例未注入）；`#const` 展开在 MetaRegistry/EvalPass 前；诊断按子串断言。主 Agent 独立复核：`cmake --build test/build` rc 0、全量 **1780/1780**（1773+7）、`--filter=Phase5cByPredicate` **7/7**、`SemaMetaMount` **15/15** 回归。偏差（接受）：X6 用 Aura 的 `and` 而非 `&&`（词法）。**未提交** |
| 2026-11-29（5c-6 · **Phase 5c 完成**） | **5c-6 文档完成**：`READMEs/17-compile-time.md`——:4 全局注加 5c、§17.6.4 阶段表加 `#where` 的 `by #f` 行、**新增 §17.6.6 `by #f` 谓词（Phase 5c）**（示例/字段/窗口/诊断）、§17.7 诊断速查加 3 行（predicate false / must return bool / target 仅挂载期）。**Phase 5c 全批完成（5c-1..5c-6）**：`by #f` 挂载谓词（EvalPass 两段式 + Sema 消费 + 一条带原因诊断）、`#reflect.target()`/`metadata()`/`Config.get`（挂载上下文 + RAII）、宽集 `Target/ParamSpec`、四界共享 `MountTarget.h`、哨兵收敛 `Sentinel.h`；全量 **1780/1780**（1773 + 7 新 TEST）。**已提交 `40e74a5`**（94 文件 / +7132 / −4127；提交后工作区干净、复跑 1780/1780）。 |
| 2026-12-01 | **Phase 6 规划收官 + 实施启动**。① `plan/feature-21-phase6.md` **v1** 定稿（~550 行）：§0 组织原则（**`Aura{...}` 是主能力、注解器织入是它的特殊应用**）、§0.1 与原稿的 **22 条差异表**（`【原稿】/【扩展】/【收紧】/【裁定】` 四类标记）、裁定 R1–R4/C1/A1/B2、事实 F1–F18 + 桩 S-A~S-E、Part A/B、诊断 D1–D23。② `change.md` 覆盖为 Phase 6 实施稿（**1404 行**），旧 5c 稿备份 `backups/change-md/change.md.20261130_210512.pre-f21-phase6.md`。③ 新增 `doc/compile-pipeline.md`（156 行，3 张 mermaid：总览 / `#const` 展开 / Code 值生命线）+ `READMEs/17-compile-time.md` §17.6.7（注解器 vs Code 生产者 + D22 文案）。④ **外审四轮全闭环**：H1–H7 / N1–N10 / F1–F2 / C1–C10 / R1–R2（R1 `quotable` 上移、R2 五个 helper 声明与定义**同一个匿名 namespace** 且 `makeClosure` 去掉 `static`）——均已修并复核。⑤ **P6-A1 已派发**（`scripts/f21_p6_a1_brief.md`）：`Value.h`（`kCodePrefix` + `code`/`funcBody` + `equals`/`toString`）、`Sentinel.h`（`stripMeta` 认 `\x1fcode`）、`Evaluator.cpp`（`type_of` 特判 `{name:"Code",kind:"code"}`）。基线 **1780/1780**。**未提交** |
| 2026-12-01（P6-A1） | **P6-A1 完成 + 主 Agent 独立复核通过**。三文件：`Value.h`（`<string_view>` + `../AST/Stmt.h`、`kCodePrefix`、`code`/`funcBody` 字段、`equals` 按 `ident`、`toString` → `<Code>`）、`Sentinel.h`（`stripMeta` 认 `\x1fcode` → `Code`；5c 遗留的 `sentinelStrip` const 保留）、`Evaluator.cpp:458-462`（`evalReflectTypeOf` 的 Record 分支特判 `{name:"Code", kind:"code"}`）。**⚠️ 实测踩坑（已裁定接受，`change.md:75` 与 `plan:163` 已同步修正）**：`"\x1fcode"` 中 `\x1fc` 是**一个**越界 hex 转义（0x1FC > 0xFF）⇒ GCC 报 `hex escape sequence out of range`、实际退化成 `0xfc + "ode"`；正确写法是相邻字面量拼接 `"\x1f" "code"`。主 Agent 独立复核：`cmake --build build` / `test/build` rc 0 且 `-Wall -Wextra` 零警告、探针 `scripts/p6_a1_probe.cpp` 实测 `kCodePrefix` 5 字节 `1f 63 6f 64 65` + `stripMeta→Code` + `equals` 按 ident + `toString→<Code>`、全量 **1780/1780 / 0 failed**、`example/test.aura` md5 未变、`funcBody` 仅 1 处引用（字段声明本身）。**未提交** |
| 2026-12-01（P6-A2） | **P6-A2 完成 + 主 Agent 独立复核通过**（9 文件：5 改 / 4 新建）。① `Stmt.h:136-146` `CodeSpliceStmt{std::unique_ptr<ASTNode> value}`（**注意字段名是 `value` 不是 `clone`**）；② `AstWalk.h` `StmtWalker` 加 `CodeSpliceStmt` 分支；③ `ASTPrinter.cpp:720-726` `print`；④ **新建** `ValueAst.h`(18)/`ValueAst.cpp`(191)——逐字迁出 `trimCopy`/`hasTopLevel`/`splitTopLevel` + `valueToAst`/`typeExprFromString`；⑤ `EvalPass.h` 删两成员声明、`EvalPass.cpp` −176/+8（4 处改 `ct::valueToAst`，`EvalPass::valueToAst` 全仓库 0 命中）；⑥ **新建** `QuoteSubstitute.h`(37)/`QuoteSubstitute.cpp`(258)——`visible` 在 `frame_` 截断、`let` 右侧先解析、`#fun`/`method` 体跳过、`Aura{}` 内 `CodeSpliceStmt` 报错、D19/D20、**嵌套引述不下钻**（`if (dynamic_cast<Stmt*>(child.get())) return;` 防 `forEachExprChild` 的 Stmt 代理 assert）。**⚠️ 三处实施修正（已回写 change.md §2.5/§2.6/§2.10）**：(a) §2.5 原写的 `return v.visit(*n, v)` **编不过**（9 个 visitor 无该重载）⇒ 改 concept 守卫 `VisitsCodeSplice`，「无重载 ⇒ return false」与旧行为等价；(b) `ASTPrinter` **无分派链**（`print` 是各节点虚实现），只需一份实现；(c) `DiagnosticEngine` 属 `Aura` 命名空间，在 `Aura::ct` 内前置声明会造出 `Aura::ct::DiagnosticEngine` ⇒ 改 include 头。**主 Agent 独立复核**：`build`/`test/build` rc 0 且零警告、`1780/1780`、`compile_commands.json` 确实收录两个新 .cpp、另修两处小瑕疵（`ValueAst.h` `class Value;`→`struct`、`QuoteSubstitute.cpp:245` 去掉未使用的 `fe` 变量消 `-Wunused-variable`）、`example/test.aura` md5 未变。**关键调查**：`forEachExprChild` 末尾 `assert` 包在 `#if defined(AURA_DEBUG)` 里而该宏全仓库从未定义 ⇒ 未处理节点实际静默 no-op；**P6-A5 仍建议补一条 `CodeSpliceStmt` 早退**作为防御。**未提交** |
| 2026-12-01（P6-A3） | **P6-A3 完成 + 主 Agent 独立复核通过**（2 文件：`Evaluator.h` +33/-1、`Evaluator.cpp` +37/-4）。① `Evaluator.h:121-131` private 加 `functionFrame_`/`frameTargetParam_`/`evalQuote` 声明（在 guard 之前）、`:132-151` public 加 `FunctionFrameGuard`（RAII 保存恢复两者、禁拷贝）、`:175-178` `callFun` 声明末尾 `const std::string& targetParam = {}`（**默认值只在 .h**）；② `Evaluator.cpp:251-257` S-A 把 `QuoteExpr` 从 fail 列表摘出 ⇒ `evalQuote(*q, env, frameTargetParam_)`；③ `:906` 帧守卫插在 `local.define(形参)` **之后**、`evalBlock` 之前（F1 正确性关键点，主 Agent 逐行确认 `:886-897` 形参绑定先于 `:906`）；④ `:914-937` `evalQuote` 实现（`q.block->clone()` → `QuoteSubstitute(env, functionFrame_, targetParam, diag_)` → Code 值 + `newIdentity()`）。**偏差（接受）**：`makeNone()` → `Value::makeNone()`（Evaluator 无裸版本）；`Evaluator.h` 用 private→public→private 段切换同时满足「成员在 guard 之前」与「guard 在 public」；`evalQuote` 放在 `callFun` 与 `callMethod` 之间（change.md 未规定位置）。**主 Agent 独立复核**：`build`/`test/build` rc 0 零警告、**1780/1780**、两个探针亲手复跑——probe1（`#const c1 = Aura{}`）rc=0 无诊断；probe_extra（`#(Aura{...})` / `#f(7)` / 复杂体 if+for）rc=1 且**三条 `compile-time type 'Code' cannot be used in runtime code`**——诊断名 `Code` 由 P6-A1 的 `stripMeta` 生成，**同时反证 `evalQuote` 真被调用且 Code 值真被产出**（若 `QuoteSubstitute` 失败会返回 `None`、文案会变 `'None'`）。**⚠️ 重要事实（推翻本小姐简报的假设，须记入后续批次）**：`#const c = Aura{...}` **不经过 Evaluator** —— `grep Evaluator|evalExpr src/Module/ExpandConst.cpp` = **0 命中**，`#const` 是 Phase 2 的纯 AST「克隆 + RefRepositioner 重定位」（`ExpandConst.cpp:514-530`），不做求值。故「`#const` 位置」不能作为 `evalQuote` 的验证路径，验证必须走 `#(...)` / `#f()`。**未提交** |
| 2026-12-01（P6-A5） | **P6-A5 完成 + 主 Agent 独立复核通过**（2 文件，共 +12 行）。① `ExpandConst.cpp:339-340` `TreeWalker::stmtChildren` 加 `CodeSpliceStmt` 分支（`exprSlot(cs->value)`，`assert` 未动）；② `ExpandConst.cpp:789-797` `expandStmtUnquote` 在 `if (!ce->value) return;` 之后、`QuoteExpr` 拒绝分支**之前**插语句位 `MetaCallExpr → CodeSpliceStmt{value=clone}`（**插入位置偏差，已裁定接受**：文档说「QuoteExpr 分支后」，但现有 QuoteExpr 是**否定式拒绝**，照字面放会被拦住 ⇒ 必须前置）；③ `EvalPass.cpp:431` `walkStmt` 开头跳过 `CodeSpliceStmt`。**主 Agent 独立复核**：`build`/`test/build` rc 0 零警告、**1780/1780**、探针亲手复跑命中 **`internal error: unresolved code splice --> scripts\f21_p6_a5_probe.aura:8:5`**（行号正指向 `#c` 语句位 ⇒ 证明节点真被 ExpandConst 产出、存活到 Sema、P6-A4 防御生效）、`f21_p6_a3_probe_extra.aura` 复跑仍 3 条 `Code` 诊断（无回归）。**注**：子 Agent 自评「`walkStmt` 那行不改变行为、只是显式化文档」（原末尾本来就是裸 fallthrough），已核实成立。**⚠️ 编码假象**：`Get-Content` 读 `ExpandConst.cpp` 会把中文注释显示成乱码（该文件 UTF-8 无 BOM，pwsh 默认按 GBK 解码）——**读该文件请用 `read` 工具**，勿误判为文件损坏。**未提交** |
| 2026-12-01（P6-B1） | **P6-B1 实证通过（无需改代码）**：探针 `scripts/f21_p6_b1_probe.aura` 声明 `#fun tag(prefix: string, target: #reflect.Target) -> Code`（注解器）与 `#fun make(n: int) -> Code`（Code 生产者）→ **rc=0、零诊断**、产物里 `tag`/`make` **0 残留**（编译期声明被移除）⇒ `#reflect.Target` 作形参类型在 Parser/TypeParser/DeclParser 全链通过，`NamedType{name:"Target", namespacePrefix:["#reflect"]}` 路径可用。**⚠️ 批次顺序硬冲突（本小姐裁定并已处置）**：`EvalPass::collectMounts` 遇到 `MetaCallExpr` 前缀会**先**报 `annotator metadata is not implemented yet (Phase 6)`（S-D），而管线是 `EvalPass(A+B) → AnnotatePass` ⇒ **不删 S-D，AnnotatePass 永远走不到**。故 `change.md §0` 把「删 S-D」排到 B5 是错的，**并入 P6-B2**。配套：主 Agent 亲手把 `test/sema/test_sema_meta_mount.cpp:288-301` 的 `A9AnnotatorNotImplemented` 改为 **`A9AnnotatorPrefixSkippedInEvalPass`**（断言 `ok==true`、无错误、且不出现该占位文案；与 P5-2 改 A8b 同先例）。**未提交** |
| 2026-12-01（P6-B2 · **注解器织入打通**） | **P6-B2 完成 + 主 Agent 独立复核通过**（6 文件：`AnnotatePass.h` 46 行 / `AnnotatePass.cpp` 379 行 **新建**；`EvalPass.cpp` 删 S-D（+1/−6）；`main.cpp` +34/−8 双通道接线；`Evaluator.h` +7 / `Evaluator.cpp` +13 补 `callAnnotator`）。**主 Agent 独立复核（不用自报）**：`build`/`test/build` 零警告、**1780/1780**、`grep -rn "annotator metadata is not implemented" src/` = **0**；探针亲手复跑——**探针 1g `#twice()` 织入 `ping()`：rc=0，产物 `void ping()` 体内出现 `__closure_0`/`__closure_1` 两个闭包、各含 `mark()`**（织入真生效）；探针 2 语句位 `#c` → rc=0 且产物含 `int32_t y = 1;`（不再 `unresolved code splice`）；D22 `'#make' is not an annotator (missing a 'target: #reflect.Target' parameter)`。**三条裁定（均已落文档）**：① **裸 `#Name` 不能作注解器前缀**——会掉进 `#const` 引用通道报 `'#const' reference '#Noop' is not defined`（`ExpandConst.cpp:722-757`），**必须写 `#Name()`**；已修 `plan §B.7 B1` 与 `change.md §3.2 B1` 并加 ⚠️ 说明（`plan §B.7` 原写裸 `#Noop` 是笔误）。② **D7 文案以 `change.md §2.9(d)` 为准**（`annotator '<name>' must return 'Code'`），`plan:444` 的 `returned '<T>'; 'Code' expected` 未落地，已改 plan。③ **Io 形参闭包缺陷登记 [[bug-125-closure-io-param-codegen-internal-error]]**（`pending_fix`）：`fun (io2: Io) { }` 手写闭包即触发 `codegen: internal: closure reached the removed old-path generator … closure own unbound generic`，与本批无关但会让「织入到带 `io: Io` 形参的目标」失败；主 Agent 已独立复现。另实测通过：D4/D5/D6/D9/D14/D18/D7 全部命中预期文案，多文件烟测 rc=0。**未实证**：D10（嵌套注解器）——两种构造都在 ExpandConst/parser 更早被拒，留 P6-B5。**遗留**：单文件现用两个 `EvalPass` 实例（evalA/evalC）⇒ `nextIdentity_` 在 C 阶段从 1 重数，1780 全绿但跨阶段身份比较需注意。**未提交** |
| 2026-12-01（P6-T · 测试批） | **P6-T 完成 + 主 Agent 独立复核通过**。新建 3 文件：`test/compile_time/test_quote.cpp`(538 行/13 TEST, suite `Phase6Quote`, A1–A13)、`test_annotator.cpp`(707/23, `Phase6Annotator`, B1–B6)、`test_annotator_integration.cpp`(274/4, `Phase6AnnotatorIntegration`, C1–C4)；**全量 1780 → 1820，1820/1820/0 failed**。**主 Agent 独立复核**：全量复跑 1820 绿、三 suite 单跑 **13/23/4** 全绿、`grep` 假断言模式（`EXPECT_TRUE(true)`/`GTEST_SKIP`/`TODO`/注释掉的 TEST）= **0**、`TEST(` 计数 13/23/4 吻合、抽读 **A6**（完整管线 + `compile-time type 'Code' ...` 文案）、**A7**（真求 `#const E = (#f(1) == #f(1))` → `EXPECT_FALSE(b)`）、**B2**（织入体 4 条结构 + `"db"` 实参 + 闭包是 `FunExpr`）——**均为实质断言**。driver 均在 `runMetadata` 与 `runExpressions` 之间插了 `AnnotatePass`（`test_quote.cpp:114-118` / `test_annotator.cpp:95-98` / `test_annotator_integration.cpp:93-94`）。**偏差（接受）**：① A1/A2/A3/A4/A7/A13 改用 `ct::Evaluator` 直求 `#const` 初值（`ExpandConst` 会把 `#const` 声明删掉，写不出「求值后仍可读」的用例）；② B5 实际覆盖 **D1–D7、D9、D10、D13–D18、D21–D23**（D8 已在 plan 删除；D11/D12 属 A 部分）；③ **D10 源码不可达**——`Change.md` 的 `checkNestedAnnotator` 是防御性检查，两种自然构造都被更早阶段拦下（块级 `fun` ⇒ `ExpandConst.cpp:663-668`；块级元数据前缀 ⇒ `DeclParser.cpp:117-127`），故用**白盒注入**钉住（删 `checkNestedAnnotator` 该用例会红）；④ D16 故意 `annotate=false` 直进 Sema 验泄漏防御；⑤ C 部分用 `CodeGenerator` 产字符串（未起 aurac 子进程）。**裁定**：D10「防御性检查、源码不可达」**登记为文档限制**（写入 `change.md §5` 与本文），**不新建 bug**（不是缺陷，是合理防御）。**未提交** |
| 2026-12-01（P6-C · **Phase 6 收官**） | **P6-C 端到端 + 文档收尾完成（主 Agent 亲测）**。① **`example/` 回归**：`aurac example\test.aura` rc=0、`example\test.exe` rc=0（输出正常）、`test.aura` md5 **`5F1760A5A360F4139D176434775ABDDD` 未变**。② **端到端探针** `scripts/f21_p6_c_probe.aura`（原稿风格：`#fun Logged(tag: string, target: #reflect.Target)` + `#Logged(tag="db") fun query(sql: string)`）：编译 rc=0、**运行 rc=0 输出 `woven-ok`**；产物人工核对——`query` 体内依次是 `log_enter(intern_string("db"))` → **`__closure_0` 闭包（形参 `aura_rt::GcString* sql_raw`，即原形参而非捕获）** 内含原体 `int32_t n = sql.len()` → `log_exit("db")`，**证明织入=闭包替换语义**。③ **文档**：`READMEs/17-compile-time.md` 能力表「注解器」改 ✅、§17.6.7 状态改「已实现（2026-12-01）」+ 新增「使用限制（Phase 6 实测）」7 条、§17.7 诊断速查补 10 条 Phase 6 文案；`change.md` 头部标「已实施」并新增 **§7 实施偏差汇总（9 条）** + bug-125 与已知限制。④ 全量 **1820/1820 / 0 failed**。**Phase 6 全批完成（A1–A5 / B1,B2 / T / C），未提交，等主人指令**。 |
| 2026-12-02（Phase 7 计划收官） | **Phase 7 plan + change.md 定稿**。① `plan/feature-21-phase7.md` **v4**（终审通过）：Q1 = C′（内置 impl 表 + runtime `compare_any` + CodeGen 泛型分发）、Q3 = B″（`FuncSemType::where`）、Q2/Q4–Q7 按方案、R-A~R-F 六条实施裁定。② `change.md` 覆盖为 Phase 7 实施稿（**~950 行 / 773 行结构**，旧 Phase 6 稿备份 `backups/change-md/change.md.20261202_192029.pre-f21-phase7.md`）：S1（where 载体 + `checkGenericWhere` 4 条校验 + `#fun`/`#type` 遍历）、S2（`MethodSig::where` 5 构造点 + `cloneMethodSig` + `checkCallArgs` 末尾参数 + `evaluateWhere`/`evaluateBound` + `implHas` 双重重载 + `Bound::implArgs` + `applyTypeArgs` + `resolveType` 接口检查 + 9 调用点）、S2b（`interfaces.h` `compare_any`/`to_string_any` + 内置 impl 表 + `CodeGen::isUnboundGenericInScope` + `genMethodCall` 分发）、S3（`makeReflectTypeView` + `setComptimeDeps` 三参 + `callTypePredicate` + `main.cpp` ctIndex 提升）、S4（`FuncSemType::where` + 8 处挂接表 + `joinOrigins` 保留 where + `FuncExport.where` 导出）、S5（文档）。③ **三轮外审闭环**：首轮 16 类 P0（`WhereItem.bound` 值语义、`MethodDecl` 无 typeParams、`checkCallArgs` 签名等）、终审 5 P0（FunDecl 漏参数泛型、`defaultCount` 默认值、`setComptimeDeps` 调用点、`ct::` 前置声明、`canonicalNameOf` 未定义）+ 5 P1（空指针、consume 诊断、FuncExport 赋值、8 处挂接代码、resolveType 变量名）——**全部已修**。**未提交** |
| 2026-12-01（bug-126 修复） | **bug-126 修复完成 + 主 Agent 独立复核通过**（`pending_fix` → `fixed`）。改动：`src/Parser/DeclParser.cpp` +90（`isSingleUpperLetter` / `collectAndRewriteImplicitTypeParams` / `Parser::collectImplicitTypeParams`）、`src/Parser.h` +9、测试 +86（**5 个新 TEST**：`ImplicitTParamFromReturnType` / `NoImplicitTParamWithoutWhere` / `NoImplicitTParamForMisspelledType` / `ImplicitTParamOnWhereTarget` / `MetaFunImplicitTParamFromReturnType`）。**判别规则 C1–C4**：C2 **无 `where` 不引入**、C3 **单大写字母 T–Z 或出现在 `where` 目标里**（拼错的 `Ponit` 仍报 `undefined type`）、C4 递归进 `ListType`/`UnionType`/`RecordType`/`TupleTypeExpr`/`FunctionType`、C1 去重 + 按书写顺序。**实现比简报多一步（关键）**：命中的裸 `NamedType` **改写为 `GenericTypeRef`** —— Sema 的 `checkFunBody` 只从 `registerTypeGenerics(GenericTypeRef)` 收集泛型名、**不读** `FunDecl::typeParams`；该表示与 `TypeParser.cpp:109-114` 对显式 `<T>` 的解析**同形**，未改 Sema/AST。**主 Agent 独立复核**：`build`/`test/build` rc 0、全量 **1825/1825**（1820 + 5）、`--filter=ParserDecl` **38/38**；探针亲手复跑——`bug126_p1_where` 只剩「缺 return」（`undefined type` 全消失）、`bug126_p1_ok` **rc=0**、`f21_p7_q3_min`（无 where）仍 `undefined type 'T'`×2、`bug126_p3`（`Ponit`）仍 `undefined type 'Ponit'`×2、`bug126_p4`（`[T]`）rc=0。**偏差记录**：本小姐简报的 P1 指定了一个**没有 where** 的探针文件（按 C2 必然报错，自相矛盾）——子 Agent 拒绝放宽 C2、自建 `p1_where`/`p1_ok` 取证，处置正确。**遗留**：① `MethodDecl` 无 `typeParams` 字段 ⇒ 方法上的隐式类型参数未接入（§5.7 的 `describe` 只用 `Self`，不受影响）；② `fun(T) -> U` 形态的返回闭包命中 feature-12 的 unbound generic gate（独立既有缺陷，与 bug-125 同类）。**未提交** |
| 2026-12-02（Phase 7 **S1**） | **S1 完成 + 主 Agent 独立复核通过**（7 文件：6 改 / 1 新建）。`Symbol::where`（`Symbol.h:36`）+ `FuncExport::where`（`ModuleManager.h:32`）+ 4 处填充（`DeclChecker.cpp:356/473/500`；`TypeResolver.cpp:387` 的 `declareInterface`；`SemAnalyzer.cpp:265` 的 `importFuncSymbol`）+ `SemAnalyzer.h:570-582` 6 个成员声明 + `SemAnalyzer.cpp:379-500` 6 个实现（`collectGenericRefsFromType`/`collectDeclTypeParams`/`isInterfaceName`/`checkWhereTargets`/`checkGenericWhere`/`resolveSelfTarget`/`checkComptimeWhere`）+ `analyze()` 两行遍历（`SemAnalyzer.cpp:21-22`，`checkMetaMounts` 之后、`checkProgram` 之前）+ 新建 `test/sema/test_sema_where.cpp`（136 行 / **8 TEST**：W1/W2/W3/W9 通过；W5/W6/W7/W10 报错）。**主 Agent 独立复核**：`build`/`test/build` rc 0、全量 **1833/1833 / 0 failed**（基线 1825 + 8；**非简报预估的 1835**——W4/W8 属 S3 不写）、`sema_where` 8 条全 PASSED、小文件 diff 与 `SemAnalyzer.cpp` 新段**逐字比对 change.md §2.1 零偏差**、越界目录（`runtime/`/`CodeGen/`/`CompileTime/`/`CallInfer`/`TypeResolution`/`MetaMountChecker`/`GenericSubstitution`）diff **空**、`implArgs｜evaluateWhere｜evaluateBound` 无命中、`example/test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变。**实证点 V1–V6**：`<T>` 语法 Parser 认（`TypeParser.cpp:43-49` 直产 `GenericTypeRef`）；`recordImplIfaces_` 在 `declareTopLevel` 末尾填好（`DeclChecker.cpp:238-247`）⇒ W9 安全；`error(const ASTNode&, string)` 存在；`lookupGlobal` 是 const 成员（`SymbolTable.h:76`）；内置 `Comparable` 可查到但是**泛型接口**（expects 1 type arg）⇒ 测试改用自定义 `Cmp`；`MethodDecl::receiverType` 是裸名。**偏差（接受）**：① R-S1-1/R-S1-2 照做（`evaluateWhere`/`evaluateBound` 留 S2；`implHas` 用既有成员 `SemAnalyzer.h:614`）；② 6 个实现放 `SemAnalyzer.cpp` 末尾（`checkMetaMounts` 定义实际在 `MetaMountChecker.cpp:209`，文档「紧挨」不可能）；③ 测试加 `EXPECT_NO_ERRORS` 宏。**⚠️ 交给 S4 的必做项**：`FuncExport::where` 生产侧（`SemAnalyzer.cpp:340` ctor / `:344` func 后各加 `e.ctors[name].where = sym.where;` / `e.funcs[name].where = sym.where;`，即 change.md:837-848 的 S4 代码）**S1 未接**（按文档分批）⇒ 当前跨模块 `Symbol::where` 恒 `nullptr`，**S4 做 W16 前必须先补**。**未提交** |
| 2026-12-02（Phase 7 **S2**） | **S2 完成 + 主 Agent 独立复核通过**（12 文件：11 改 / 0 新建，测试追加）。① `Bound::implArgs`（`Stmt.h:384`，`shared_ptr<TypeExpr>` —— `Stmt.h:5` 已 include `Type.h` 故无需前置声明）；② `parseBound` 两个 impl 分支保留实参（`DeclParser.cpp:566-576/582-592`，`if (!te) break;` + 原 `consume` 诊断）；③ `InterfaceSemType::MethodSig::where`（`SemType.h:170`，**注意是全名不是 `MethodSig`**；`:16` 前置 `struct WhereClause;`）；④ **5 个构造点**：`DeclChecker.cpp:216`（buildTypeMethods）/ `GenericSubstitution.cpp:151`（substitute 接口视图）/ `SemTypeUtils.cpp:220`（semTypeFromCppName）/ `:447`（resolveNamedType）/ `TypeResolver.cpp:478`（resolveInterfaceMethods 占位 nullptr）；⑤ `cloneMethodSig`（`SemAnalyzer.cpp:101`，匿名 namespace 自由函数）；⑥ `checkCallArgs` 第 8 参 `const WhereClause*`（声明 `SemAnalyzer.h:191-199`，前 7 参逐字不动、`defaultCount=0` 保留）+ 求值插入（`GenericSubstitution.cpp:233-235`，conflict 之后/record 传播之前，含 `if (diag_.hasErrors()) return;`）；⑦ `evaluateWhere`/`evaluateBound`/`semTypeDisplayName`/`semTypeKind`（`SemAnalyzer.cpp:501-570`）；⑧ `implHas` 3 参重载（`MetaMountChecker.cpp:105-113`，转调旧 2 参，**忽略 implArgs = 已知降级**）；⑨ `applyTypeArgs` 检查（`TypeResolution.cpp:280-289`）；⑩ `resolveType` 接口实例化检查（`TypeResolver.cpp:30-38`）；⑪ `CallInfer.cpp` **9 个调用点**（`:160/:224` `sym->where`、`:327` `0, sym->where`、`:378` `nullptr`、`:434` `m->where`、`:469` `imported->where`、`:718/:796` `m.where`、`:830` `nullptr`）；⑫ 测试追加 **W12/W13/W13b/W17/W18**（`test_sema_where.cpp:143-197`）。**主 Agent 独立复核**：`build`/`test/build` rc 0、全量 **1838/1838 / 0 failed**（1833 + 5）、`sema_where` 13 条全绿、`git diff` 与 change.md §2.2 **逐段比对零实质偏差**、越界目录（`runtime/`/`CodeGen/`/`CompileTime/`/`main.cpp`）diff **空**、既有 `implHas(string,string)` 3 处调用零改动、`example/test.aura` md5 未变。**实测点**：`PrimSemType::toString()` 对 int/float/bool/string 返回 **`"int"/"float"/"bool"/"string"`**（小写 Aura 名）；`Iterator<string>` 的 SemType 是 **`GenericSemType{resolvedName=...}`**（BuiltinRegistry 优先于 Interface 符号），**不是** `InterfaceSemType`；`cloneMethodSig` 末字段是 `defaultCount`（文档「:96 之后」→ 实际 :101）。**偏差（接受）**：① R-S2-1 W11 推迟 S2b（`max(1,2)` 需内置表）；② R-S2-2 `implHas` 双重重载无默认参数；③ R-S2-3 断言只匹配 `does not implement`；④ **必要偏离**：`evaluateWhere` 额外跳过**未物化** `GenericSemType`（`resolvedName` 为空）——否则 `Iterator<string>`（已物化但仍是 GenericSemType）会静默放行、W13 假绿；判据与 `collectGenericMapping`（`GenericSubstitution.cpp:324`）同源；⑤ `resolveType`/`applyTypeArgs` 跳过 `GenericTypeRef` 实参与空实参（泛型上下文防误报，与 §2.2.6 同口径）。**给 S2b 的提醒**：旧 `implHas(string,string)`（`MetaMountChecker.cpp:100-104`）**尚无内置 fallback**，S2b 必须在此函数内加 `int/float/bool/string → Comparable`（3 参重载会自动继承）；`Fwd` **不得**忘了 `FuncExport.where` 生产侧（`:340/:344`）仍属 S4。**未提交** |
| 2026-12-02（Phase 7 **S2b**） | **S2b 完成 + 主 Agent 独立复核通过**（5 文件：`runtime/builtin/interfaces.h`、`MetaMountChecker.cpp`、`CodeGen.h`、`ExprBinary.cpp`、`ExprMethodCall.cpp`；+ 测试追加）。① `interfaces.h:43` 加 `#include "string.h"`，`namespace aura_rt` 内 `Comparable<T>` 之后加 **`compare_any`（:132）/`to_string_any`（:146）**（逐字照 §2.3.1，`is_convertible→is_arithmetic→is_pointer→值` 四段 `if constexpr`）；② `MetaMountChecker.cpp` 匿名 namespace 加 `builtinImpl`（`:98`，int/float/bool→Comparable、string→Comparable+Stringer），`implHas(string,string)` 改完整函数体（`:115-120`，用户显式 impl 优先 → builtin fallback）；③ `CodeGen.h:871-873` `isUnboundGenericInScope` 声明；④ `ExprBinary.cpp:10-20` 成员实现（逐字等价于原局部 lambda），`:141-146` 改调成员；⑤ `ExprMethodCall.cpp:106-119` `genMethodCall` 在 `enumValueReceiver` 赋值之后、`sync` 特判之前插泛型 `cmp`→`aura_rt::compare_any` / `to_string`→`aura_rt::to_string_any`（`genGcRootedArgs` 包装）；⑥ 测试 **W11a（Sema 通过）+ W11b（`compileSource` 产物含 `compare_any`）**。**主 Agent 独立复核（亲跑）**：全量 **1840/1840 / 0 failed**、`sema_where.w11a/w11b` 均 PASSED、**探针独立重编**（`aurac` rc=0 → exe rc=0 → stdout `5 / 9 / abd / 5 / 42 / true` 六行全对）、`interfaces.h`/`CodeGen.h`/`ExprBinary.cpp`/`ExprMethodCall.cpp` 的 diff 与 §2.3 逐字一致、`src/CompileTime/`+`main.cpp`+`SemType.cpp` 越界 diff **空**、`example/test.aura` md5 `5F1760A5A360F4139D176434775ABDDD` 未变。**新实证**：① `runtime/build` 对本次 header 改动报 `no work to do` 属正常（`runtime/**.cpp` 无 TU include `interfaces.h`，该头由生成代码实例化）；② **泛型函数定义发射到 `unit.header` 而非 `unit.impl`**（C++ template 必须定义可见）——W11b 断言 `unit.header`，与 `test_codegen_generic.cpp:302` 的 `plus_generic` 用例同口径；③ record 的 C++ 形态是 `struct Vec : GcObject` + `int32_t cmp(Vec* other)`，`T=Vec*` 走 `is_pointer_v` 分支 `a->cmp(b)` 匹配。**偏差（接受）**：探针的 `str_of` 去掉了 `where { T impl Stringer }`（内置表只给 `string` 加 Stringer，`str_of(int)` 必报），另用独立探针验证 `string impl Stringer` 通过后清理；`MetaMountChecker.cpp` 显式补 `<map>/<set>`（自足性，非语义）。**遗留（给 S4）**：`cmp`/`to_string` 的改写判据只看「未绑定泛型 + 方法名」，**不看界**——若用户接口也叫 `cmp` 且非 Comparable 语义，可能误改写；S4 的 `FuncSemType::where` 可考虑按界收窄。**未提交** |
| 2026-12-02（Phase 7 **S3**） | **S3 完成 + 主 Agent 独立复核通过**（6 文件：`Evaluator.h/.cpp`、`SemAnalyzer.h/.cpp`、`main.cpp`、测试）。① `Evaluator::makeReflectTypeView(name,kind,uint32_t id)`（`Evaluator.h:98-99` + `.cpp:405-411`，转发匿名 namespace 的 `makeTypeView`）；② `SemAnalyzer.h` 补 `namespace ct { class DeclIndex; class TypeIndex; class Evaluator; }`、**显式 `~SemAnalyzer();`**（`unique_ptr<Evaluator>` 不完整类型）、`setComptimeDeps`、`ctIndex_`/`typeIndex_`/`evaluator_`；③ `SemAnalyzer.cpp` include `Evaluator.h`/`TypeIndex.h` + `~SemAnalyzer()=default` + `setComptimeDeps`（`modulePath_` + `make_unique<Evaluator>` + `setTypeIndex`）+ `lookupComptimeFun`（`ctIndex_->fun(name, modulePath_, &amb)` → `isComptime`）+ `callTypePredicate`；④ `evaluateBound` 的 `By` 分支替换 `return true;`；⑤ `main.cpp` 单/多文件 `ctIndex` 提升 + 两处 `setComptimeDeps(&ctIndex, &typeIndex, <path>)`（**只 4 个 hunk，无重排**）；⑥ 测试 **W14a/b/c**（完整管线 driver `runComptimeWherePipeline`）。**主 Agent 独立复核（亲跑）**：全量 **1843/1843 / 0 failed**、`w14a/w14b/w14c` 均 PASSED、**探针独立重编**（正例 `aurac` rc=0 → 运行输出 `s`；负例 rc=1 且 stderr **恰好 1 条** `error: constraint 'by #is_hashable' returned false for 'int'` + 位置 `:4:14`）、`Evaluator/SemAnalyzer/main.cpp` 的 diff 与 §2.4 一致、`example/test.aura` md5 未变。**两处必要偏离（接受）**：① `callTypePredicate` 加 `try/catch (const ct::EvalFailure&)` —— `callMountPredicate` 的 bool 校验是**抛异常**（`Evaluator.cpp` 的 `fail` 是 `[[noreturn]]`），不捕获会逃出 `analyze()` 直达 `main`（W14c 直接 terminate）；catch 后 `error(at, f.message)`；② `evaluateBound` 的 `By` 分支加 `diag_.errorCount()` 前后比较 —— 否则「谓词非 bool」会先由 catch 报 1 条、再被 `returned false` 重复报（原版实测 2 条，现每场景恰好 1 条）。**实测点**：`#reflect.Type` 视图字段 **name/kind/id 均存在**，Aura 侧 `t.name == "string"` 成立；`kind` 对内置标量恒 `"prim"`（**与 `#reflect.type_of` 的 "string" 不同**）；`id` 对内置标量为 0（`TypeIndex` 无内置条目），用户 record 取真实 id；`TypeIndex::addModule(modulePath, prog)`。多文件探针（`import "lib.aura" as lib`）rc=0 / 运行 `s1` 通过 ⇒ 多文件注入路径可用。**遗留（给 S5 文档）**：① 跨模块 `by #f` 的 `#fun` 必须 `pub`（`DeclIndex::fun` 跨模块只返回 pub）；② 泛型侧 `#reflect.Type` 视图**只有 name/kind/id**，与挂载侧 `#reflect.Target`（name/kind/params）不同，文档应写明；③ 探针产物（`.cpp`/`.exe`/`f21_p7_s3_multi/`）留在 `scripts/` 待 S5 清理。**未提交** |
| 2026-12-02（Phase 7 **S4**） | **S4 完成 + 主 Agent 独立复核通过**（5 文件 + 测试）：`FuncSemType::where`（`SemType.h:125`）+ `clone` 复制（`SemType.cpp:203`，`equals`/`toString` 未动）+ **7 处 `attachWhere`**（`CallInfer.cpp:213` 函数 /`:314` 构造 /`:470` **functor（R-S4-3，文档 8 处表漏了它）** /`:498` import /`:706` 接口 `retType` /`:750` enum /`:830` record）+ `joinOrigins` 迭代器形态整体替换（`SemTypeUtils.cpp:592-601`）+ `extractExports` 的 `FuncExport.where` 生产侧（`SemAnalyzer.cpp:363` ctor /`:368` func）+ `inferCallableCall` 的 `if (!diag_.hasErrors() && sig.where) evaluateWhere(...)`；测试 **W15/W15b/W16a/W16b/W16c** 5 条（`test_sema_where.cpp` 现 **23 TEST / 456 行**）。**主 Agent 独立复核（亲跑）**：全量 **1848/1848 / 0 failed**、5 条新用例全 PASSED、**探针独立重编**（`f21_p7_s4_probe.aura` rc=1 且**恰好 1 条** `error: 'Point' does not implement 'Cmp' (required by 'where { T ... }')` 于 `:21:14`）、`example/test.aura` md5 未变。**⭐ V36 推翻文档（重要）**：`change.md §2.5.4` 假设消费端是 `inferCallableCall` 的 `sig.where`，**不成立**——① `let m: Callable = make_mapper()` 被 `callableOriginsFromType`（`SemTypeUtils.cpp:636-637`，含未绑定泛型的 `FuncSemType` → `return {}`）剔除成 erased；② `let m = make_mapper()`（无标注）走 `inferCall` 的 **FuncSemType 变量分支**（`CallInfer.cpp:334-342`），而 S2 该处传的是变量符号的 `sym->where`（恒 nullptr）⇒ 约束被丢。**裁定 A（R-S4-4）**：`:341-342` 改为 `checkCallArgs(..., sym->where ? sym->where : fst->where)`（主 Agent 亲手落地）——B″ 的真实消费端就在这里；`inferCallableCall` 的 `sig.where` 保留作防御/Phase 8。**其他实测**：文档 8 处表里「inferCall 的 import 分支」**不存在**（`lookupGlobal` 全文件只出现在 `inferMethodCall`）⇒ 7 处挂接覆盖 8 行表；`joinOrigins` 的 `*it = o` 对 `shared_ptr<const FuncSemType>` 合法；**「返回函数类型 CodeGen 缺口」是误判**——4d5bed65 的探针用 `throw` 占位无 `return` ⇒ `auto` 推导 void；本鲸鱼娘用真实 `return fun(...)` 实测 `aurac` rc=0 → 运行输出 `fnret-ok`（`scripts/f21_p7_s4_fnret.aura`），**不登记 bug**。**⚠️ 编排事故（记录）**：前一个子 Agent 发完 V36 消息后未真正结束、继续写 W15/W16，主 Agent 误判其收工又派了第二个 ⇒ 两 Agent 并发写 `test_sema_where.cpp`；所幸为追加、未互相覆盖（最终 23 TEST 全在）。教训：派发前必须确认前一 Agent **已 finished 通知**，不能凭「发了消息」判断收工。**已知边界（给 S5 文档）**：`Callable` 标注形态仍 erased（B″ where 不可达，W15b 固化）；跨模块 impl 关系不导出（`recordImplIfaces_` 不跨模块，W16 跨模块正例改用内置 `Comparable`）；`scripts/` 下两批临时件待清理。**未提交** |
| 2026-12-02（Phase 7 **S5 · 收官**） | **Phase 7 全批完成（S1–S5）**。① **`READMEs/17-compile-time.md`（+29/−3）**：`:473` 「只解析不检查」→ **Phase 7 已实现检查**（`impl I`/`by #f`/多界包在实例化时逐项求值，`Self` 例外为声明期）；`:485-487` 补三条要点（界三种写法/`where { T }` 合法/约束 ≠ body 方法可用）；`:489-502` **新增 10 条「使用限制（Phase 7 实测）」表**；`:515` 阶段表改 ✅ Phase 7；`:562` 泛型侧 `by #f` 改 ✅；`:647-653` 诊断速查补 **7 条** Phase 7 文案（逐字核对源码 `:465/472/476/497/587/601/606`）。② **`READMEs/03-types.md`（+87）**：新增 **§3.6 泛型约束 `where`**（目标/界/只有目标合法/检查时机 4 行表/3 正例 + 1 负例/与 `#where` 的 AND vs OR 区别）。③ **`change.md` 新增 §7 实施偏差汇总**（**12 条** + 8 条已知边界），把 V36 推翻、7 处 vs 8 处、try/catch、`unit.header`、误判澄清等全部回写。④ **`example/` 回归（主 Agent 亲跑）**：`aurac example\test.aura` **rc=0** → `example\test.exe` **rc=0**（Complex Closure Tests 全过）→ `test.aura` md5 **`5F1760A5A360F4139D176434775ABDDD` 未变**。⑤ `scripts/` 编译产物清理（只剩 `.aura` 探针 + `.md` 简报）。**主 Agent 独立复核**：最终全量 **1848/1848 / 0 failed**、`git diff --stat READMEs/` 只有那两个文件、禁碰文件零改动。**文档子 Agent 的示例全部实测**（max / Grid / pack / 裸目标 / `Self` 正例 rc=0；负例 rc=1 恰好 1 条；`Self` 声明期负例无 `(required by ...)` 后缀，与源码一致）。**Phase 7 出口判据达成**：§5.7 例集（W1–W17 + W11a/b、W13b、W15b、W16a/b/c）全覆盖；`where { T }` 不报错；实例化时检查。**未提交，等主人指令**。 |


---

### 2026-12-03（Phase 7 提交复核 + Phase 8 plan v4）

- **Phase 7 已提交** `4c4b5a2`（34 文件，+2809/−1270，1848/1848 全绿）——本文件此前「待提交」的状态已过期，§1 表格已订正。
- **Phase 8 plan v4**：吸收 `out.md` v3 审查的 **3 P0 + 9 P1**（P0-1 子表对齐 `meta.h`、P0-2 `Any` 的 GC 契约、P0-3 `typeInfoOf` 运行期寻址；P1-1~P1-9 逐条落点见 plan §9.2）。
- **P1-1 探针实测**（`scripts/f21_p8_probe_enum_import/`）：多文件 External 模式合并单表，`out/aura.meta.cpp:27-30` 只有一行 `{ "Color", Enum, ... }`（声明模块产出，导入方**无重复行**）⇒ D6「跨模块 variants」无需降级；遗留同名二义性 → `TypeInfo` 末位追加 `nsName`（plan 阶段 3 第 5 步）。
- **两项裁定落盘**：**D8**（F22：`target.func` 采纳实现 = 实参读形参**当前值**，只补文档 `READMEs/17:607`）、**D9**（F25：内置标量表保留 `int`/`float`/`bool` → `Comparable`、`string` → `+Stringer`，写进文档；`builtinImpl` 代码不改）。

---

## 12. Phase 2 实施断点（2026-11-01）

**状态**：Phase 2 ✅ **收官（2026-11-01）**——全量 **1701/1701**、used/1–6 6/6、test.aura md5 未变。

| 批 | 状态 | 出口 |
| :-: | :--- | :--- |
| S1 基线 | ✅ | 1658/1658；md5 `5f1760a5…` |
| S2 AST+AstWalk | ✅ `sa-0-08c18688`（275s）；build rc=0；复核通过（AstWalk 覆盖 Expr.h 全部非叶节点；遗留 D-4 模式槽、isComptimeDecl） |
| S3 Parser | ✅ `sa-0-78750489`（344s）；build rc=0；主 Agent 复跑 `-S`：裸名前缀 rc=0、嵌套 #const/`#Q #const` 均报错 |
| S4 展开核心 | ✅ `sa-0-d666ea47`（729s）；build rc=0；探针 29 组复跑 ALL PASS；D-3 位置重定位已登记（E-8） |
| S5 Driver | ✅ `sa-0-5ccb1851`（606s）；单文件 23/5、宏 import/子目录/单文件拒绝实跑通过 | 宏 import + 单文件 |
| **S5-F1** | ✅ `sa-0-e49b8427`（572s）：局部 diag + 收敛轮重跑 + publishWorkingImports；主 Agent 复跑 `sub/n` 用例 rc=0、`return 9` | 中间轮诊断不落地 |
| S6 测试 | ✅ `sa-0-8f8d5631`（455s）；全量 **1696/1696**（主 Agent 独立复跑同） | 1658 零减少 + 38 新增 |
| S7 独立验证 | ✅ `sa-0-2b25d334`（552s）：A 12/12、B 9/9、全量 1696；发现 7 个测试缺口 + 3 组既有缺陷（已登记 bug-100/101/102） | A1–A12 / B1–B9 全 PASS |
| S6-F1 补测 | ✅ `sa-0-4fd04a2e`（263s）：+5 例；全量 **1701/1701** | 全量 ≥1701 |

恢复协议：读本节 → 读 `change.md` 对应 § → `git status` 核对 → 从第一个 ⏳ 继续。


### Phase 3 计划（2026-11-01）

- `plan/feature-21-phase3.md` **v4** 已写（444 行 / `665d2d88`）：落实 1A、2A(a)、3A、4A、5–10、L1；`change.md` Phase 3 实施稿 **2341 行 / `67c3f606`**（CRLF；P3C-1…P3C-24 全闭环；S1 文档修正已落）。
- **S0 已完成**：`ExpandConst.cpp:172-181` 显式进入 `EvalBlockExpr`，行为等价重构；全量 1701/1701。
- **S0.5 已完成**：`FunDecl::typeParams` / `MetaCallExpr::typeArgs` / 可选 `<...>` / Sema 绑定；补 `ExprCall.cpp` 普通调用显式模板实参；全量 1701/1701。
- **S1 已完成（只读）**：`scripts/f21_p3_s1_report.md`，33 ✅ / 10 ❌ / 8 ⚠️；`change.md` 已修 include、路径、锚点、C15–C18 过期断言、测试登记说明；剩余嵌套泛型/源位置/限额/求值栈留 S2–S5。
- **S2–S6 已完成（2026-11-09）**：Value/TypeInfo、DeclIndex、Evaluator 表达式+语句层、EvalPass/valueToAst/main、`#fun` 表达式位放行；全量 **1713/1713**（+12 新用例）；详见 `scripts/f21_p3_s{2..6}_report.md`。
- **R7 已探针（2026-11-09）**：typed union 的 int/string payload 回写均被 Sema/CodeGen 接受，生成 `make_variant<0/1>`，g++ 通过；`Value::Union` 标签构造仍是后续增强。报告 `scripts/f21_p3_r7_report.md`。
- **`change.md` 已同步 S5 偏差**：新增 §13（AssignExpr、EvalFailure.stack、valueToAst(line,col)/typeExprFromString、main 锚点、测试登记）；现 **2364 行 / `ae9ee0cf`**。
- **待办（按硬顺序）**：① **Phase 3 独立验证批 V**（fresh eyes；台账 `scripts/f21_p3_delegation_ledger.md` 里 S0–S6 全绿但**无 V 记录**）；② **v0.4.2 文档**（`change.md` §10 的 11 条）；③ Phase 4 边界裁定。前两项不做完，**不得开 Phase 4**。
- 范围：`#(expr)` / `#{...}` / `#fun` 调用求值，Sema 前解释、值回写源级 AST；
- 明确不做：`Code`/`Aura{}`（Phase 6）、元数据实例（Phase 4/5）、类型位数组长度（无 AST）。

### Phase 2 收官清单（2026-11-01）

- 全量：**1701 / 1701 / 0 failed**；`ConstExpand 26`、`MacroImport 10`、`ParserMeta 57`；
- `example/used/1–6`：6/6 rc=0；`example/test.aura` md5 `5f1760a5…` 未变；
- `change.md`：1191 行 / md5 `b14f148e9e463fef309d96f76d324f69`（含 §12 实施偏差、§13 v0.4.2 待改）；
- 新增：`src/AST/AstWalk.h`、`src/Module/ExpandConst.{h,cpp}`、`src/Module/CompilationDriver.{h,cpp}`、
  `test/module/test_const_expand.cpp`（26 例）、`test/module/test_macro_import.cpp`（10 例）；
- 既有缺陷登记：bug-035（零参 main，既有登记，已补证据）、bug-117（接口默认体产物不可编译）、bug-118（aurac CLI/诊断归属）；
- 规范待改（v0.4.2）：§8.6.2 语句位示例、`#N*2` 措辞、自引用残留文案（见 change.md §13）。

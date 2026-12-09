---
type: todo_feature
kind: refactor
module: CodeGen
status: designing
priority: P2
estimated_effort: XL
blocked_by:
  - "[[feature-13-compile-unit-two-pass-refactor]]"  # f13 的两段式落地 + C1 状态所有权表 + 已提交基线（md5 锚点）
related:
  - "[[feature-13-compile-unit-two-pass-refactor]]"
discover_date: 2026-09-16
tags:
  - codegen
  - state-machine
  - refactor
  - context-state
---

# 【CodeGen 状态机显式化】[ ] **主标题：把 CodeGen 的隐式状态机（成员变量 + 调用顺序转移）重构为显式状态/数据流——消除跨函数信号与多消费者时序，为并行编译（feature-13 C5）与增量编译铺路**

> **一句话摘要**：Aura 的 CodeGen 本质是**隐式状态机**——状态藏在 `CodeGenerator` 成员变量里，转移藏在函数调用顺序里（genLet 设置一个 flag → 下个函数读 → 再下个函数消费）。feature-12 全过程的缺陷链已证明这种形态的毒性（跨函数信号时序 / 多消费者竞态 / 判据双改漏一处）。本特性把状态**显式化**：按 f13 C1 产出的**状态所有权表**分域推进——新态显式传递（参数/返回）、旧态按域收编，每收编一个状态成员删除它并跑回归。**最终使 f13 C5（并行第二段）与未来增量编译从「在隐式全局状态上叠加」变为「在显式数据流上叠加」。**

## 0. 与 feature-13 的边界（用户 2026-09-16 定，f13 D11 已登记）

- **f13 只做两段式**（扫描→汇总→生成），零 CodeGen 重构；
- **本特性是 f13 之后的独立特性**——绝不与 f13 并行实施（f13 的「产物 md5 逐字一致」红线和重写冲突：重写改发射顺序/缓冲/临时名 → 产物必然漂移 → 无法区分是两段式的 bug 还是重写的漂移）；
- **施工图 = f13 C1 状态所有权表**：f13 的前置勘察（C1）必须产出该表（每个 CodeGenerator 成员标四档：单元私有 / 函数私有 / 全局只读 / 全局可变）——本特性的实施顺序按该表分域推进；
- **验证基线**：f13 落地后**已提交的干净基线**（md5 锚点）——本特性每步用「重写前后产物 md5 一致」做行为等价机器证明。

## 1. 背景与动机（Why）

### 1.1 现状：隐式状态机的形态

CodeGen 的控制流 = 一个巨大的 `CodeGenerator` 类（CodeGen.h 中数百成员变量）+ 函数按特定顺序被调用（`genLet` 设置 flag → `genCallExpr` 读 → 消费）。转移逻辑**不在任何显式数据结构里**，而在**调用序列**里。

### 1.2 实证毒害（feature-12 事故链，全部亲历）

| # | 症状 | 实例（文件:行号已漂移，以当时为准） | 病灶 |
|---|---|---|---|
| 1 | **跨函数信号时序** | `lastClosureIsGcU_` 多消费者；缺陷 B：信号跨函数不可靠 → 补 `gcUFnRetBases_` 表 → 表又有时序 bug | 状态以「跨函数 flag」传递，无所有权 |
| 2 | **多消费者竞态** | `lastClosureIsGcU_`/`lastClosureGcUBase_` 先消费者清空 → 后消费者恒假 → 靠 StmtLet.cpp「单点清除」注释续命 | 一个状态被多处读写，清空时点成为隐性协议 |
| 3 | **判据双改漏一处** | `isGenericDomain` 与 genGcUClosure 入口守卫同一判据两处拷贝，改一处漏一处 | 判据散落=状态判定不单点 |
| 4 | **隐式消费** | `currentReceiverCppType_` 被 10 处消费（含无空值守卫的死路径） | 「receiver 的 C++ 类型」语义被多个上下文隐式假设 |
| 5 | **全局可变状态的前景** | f13 C5 并行第二段：上述跨函数残留状态在并发下升级为**确定性数据竞争** | 现状已病，并行加倍 |

### 1.3 预期收益

- **可组合**：显式状态（参数/返回/查询）替代隐式 flag → 函数可独立调用、可并行（f13 C5 的前提）；
- **可审计**：状态所有权表 + 单点判据 → 改一处不炸另一处（R11 事故的根治）；
- **可复现**：删除状态成员即验证（每删一个跑回归+md5）——渐进式推进，无 big bang；
- **为增量编译铺路**：状态显式化为「输入=AST+符号表 → 输出=产物」的纯数据流，增量缓存才有意义。

## 2. 目标形态（What）

### 2.1 显式状态机三原则

1. **状态外置**：函数级上下文（当前函数/当前闭包/当前 receiver）从成员变量改为 **`GenContext` 参数**或**明确的约束局部对象**（先例：`ClosureGenSpec`——f12 已把闭包生成从 6 个成员变量参数化为一个 struct）；
2. **信号消除**：`lastClosureIsX_` 类跨函数 flag **全部消除**——改为「生成点返回状态 / 输入推断 / 查表」三选一（f12 缺陷 B 的裁决 C′ 正是这个模式的样板：用 Sema 的 inferredType 取代跨函数信号表）；
3. **判据单点**：同一判定逻辑只有一个实现（`isFClosureDomain` 化——f12 Q3 已认可）。任何「两处写着同一条件」都被视为缺陷。

### 2.2 分域推进（按 f13 C1 状态所有权表的四档）

| 域 | 内容示例 | 策略 |
|---|---|---|
| **函数私有**（生命周期 < 单函数体）| 计数器（`closureCounter_`）、临时名序号 | 收编为函数局部/上下文对象成员，零风险，先行 |
| **单元私有**（生命周期 = 单模块编译）| 模块级符号缓存、`importedMethods_` | 显式化到单元数据块，随 f13 单元隔离天然完成 |
| **全局只读**（immutable）| 内置注册表、常量表 | 不动（输入身份）——但**标记**出来，并行时可共享 |
| **全局可变**（横跨函数/单元）| 跨函数信号、`currentReceiverCppType_` 类上下文状态 | **重点域**：逐个进攻——要么参数化、要么 Sema 推断替代、要么查询重构；每消一个跑回归 |

### 2.3 每域的推进协议（小步）

```
① 在该状态成员的【唯一】作用域内建立显式传递（参数/返回/局部）
② 删除成员变量
③ 全量回归 + （有基线后）产物 md5 比对
④ 进入下一域
```

**不可逆步**：无（每域一个提交，任一域可停）——与 f12 的「每批可停」同款。

## 3. 范围定界（Scope）

- **✅ 在范围内**：
  - CodeGenerator 成员变量的所有权清点（施工图，f13 C1 已定）与分域收编；
  - 跨函数信号（`lastClosure*` 族）消除；
  - 判据单点化（`isFClosureDomain` / `funcTypeHasOwnUnboundGeneric` 封装）；
  - 接收者/当前函数/闭包上下文的状态显式化（GenContext 化，先例 ClosureGenSpec）；
  - 生成产物不变的发射顺序微调（允许，但每次 md5 验证）。
- **❌ 不在范围内**：
  - **Parser**：递归下降本身是显式状态机（调用栈=状态、token 流=输入）——不需要本特性；f13 只需加「解析深度控制」（声明级模式），那是 f13 的事；
  - **Sema**：已有两遍结构（collectObjects → delayed body resolve），形态不差——**不预设要重写**，由 f13 C1 清点用证据说话；
  - **不引入状态机框架/库**（不造「显式状态机 DSL」）——就是 C++ 参数/返回/查询，避免过度设计；
  - 不改变任何语言语义（纯内部重构，行为等价由 md5 证明）。

## 4. 依赖与前置条件（Dependencies）

- **阻塞依赖**：feature-13 完成（其 C1 产出状态所有权表；落地后提交基线成为 md5 锚点；产物组织稳定）。
- **先行样板**：f12 已落地的 `ClosureGenSpec`（状态参数化先例）、缺陷 B 裁决 C′（Sema 推断替代信号表）、Q3 单点判据（isFClosureDomain）。
- **外部依赖**：无。

## 5. 实现分期（粗粒度，不含实现方案——实施计划在评审通过后细化）

- [ ] **Phase S1（施工图获取）**：取 f13 C1 状态所有权表（四档清单）+ 现行 CodeGen.h 成员逐项核对 → 排序进攻顺序（函数私有 → 全局可变重点域）。
- [ ] **Phase S2（零风险域）**：函数私有域收编（计数器/临时名）——纯机械，先落地预热协议。
- [ ] **Phase S3（信号消除族）**：`lastClosure*`/跨函数 flag 逐条消除（C′ 模式：Sema 推断 / 查表 / 返回态三选一）——每个配 C′ 式探针。
- [ ] **Phase S4（上下文显式化）**：GenContext 化（当前函数/闭包/receiver 上下文收编为参数化 struct）——ClosureGenSpec 推广。
- [ ] **Phase S5（判据单点）**：散落判据收敛唯一实现；每收敛一个 grep 验证无第二拷贝。
- [ ] **Phase S6（收尾验证）**：全局可变域归零审计 + 全量回归 + 产物 md5 比对基线 + 文档更新（CodeGen 架构章节）。
- [ ] **Phase S5–S9（延伸段，见 §9）**：GC 根表化 + CodeGen 根化机制收敛（2026-12-05 并入；
      ⚠️ 验证手段与 S1–S4 不同，见 §9.2）。

## 6. 验收标准（规范级）

- [ ] **信号归零**：`rg "lastClosure|currentReceiverCppType_|currentTParams_"` 类跨函数状态在 CodeGen 侧无成员形态（仅存于显式参数/查询）；
- [ ] **判据单点**：`isFClosureDomain`/`funcTypeHasOwnUnboundGeneric` 全仓唯一实现（grep 计数 = 1 引用点 + 1 定义点）；
- [ ] **行为等价**：每域提交后产物 md5 与 f13 基线一致；全量回归（aura_tests + used/1-6 + GC 压测）全绿；
- [ ] **并行就绪**：f13 C5 可开——第二段单元隔离无需先改动 CodeGen 全局状态（或改动极小）；
- [ ] **渐进可停**：任一期独立提交可回滚；任一域「删除成员后不能删干净」时允许回退该域（识别为待议域登记，不阻塞整体）。
- [ ] **延伸段（S5–S9）验收见 §9.7**；⚠️ md5 判据在 S5 起替换为**语义等价 / 差分测试**（§9.2）。

## 7. 相关资源与参考（References）

- **上游**：[[feature-13-compile-unit-two-pass-refactor]]（C1 状态所有权表 + 已提交基线 + D11 解耦决策）。
- **样板**：feature-12（`ClosureGenSpec` 参数化 / 缺陷 B 裁决 C′「Sema 推断替代信号表」/ Q3 单点判据 `isFClosureDomain`）。
- **方法论**：f12 全局（「改一行试试」最快验证 /「注释掉跑回归」最快证伪 / 探针裁决 / 判据带守卫条件读）。
- **业界对标**：状态机显式化的普适模式——把「调用顺序即状态」改为「数据流即状态」（函数式遍历派 `gen` 的普遍做法）；LLVM 的 `IRBuilder`/pass 上下文（显式传入的全局上下文对象）为参照。

---

## 8. 细化实施方案（2026-09-18，GLM-5.3 细化 + 只读清点支撑）

> **前提状态**：f13 已实施完成（C0-C4 done；CodeGen 每模块独立实例、并行安全已实证；产物 md5 比对手法已建）。本细化据此收敛——**f15 真正要消灭的是「跨函数信号」，不是全链重写**。

### 8.1 关键实证（清点结论）

- **跨函数泄漏实锤**：`DeclFun.cpp:60-65` —— `lastClosureIsCoro_` 必须**函数入口手动重置**，否则「上一函数闭包状态泄漏到下一函数的 let 绑定」；
- **信号族本质**：闭包生成点（`ExprClosure*.cpp`）回填 flag → 紧邻的 `genLetStmt`（StmtLet.cpp:370-410/486-495）消费登记 → 单点清除（StmtLet.cpp:727-732）——信息「随调用序列传递」而非「随表达式传递」。

### 8.2 三分类（信息源决定处置——不做全链重写）

| 成员族 | 信息源 | 处置 |
|---|---|---|
| **信号族** `lastClosureIsCoro_/IsCoroTask_/IsGcU_/GcUBase_` | 闭包体属性（挂起/多态基类型），**生成点才知道** | **窄接口化**：`genFunExpr` 返回 `ExprResult{ code, isCoro, isCoroTask, isGcU, gcUBase }`，只改 **genFunExpr→genLet 一条接口**，闭包属性随绑定表达式走，**不落成员**（非全链重写——其余 gen* 仍返回 string）|
| **上下文族** `currentReceiver*_ / currentTParams_ / currentLetName_ / currentFunctionIsCoroutine_ / insideSpawn_ / inSyncThreadBlock_` | 词法上下文（一次性/栈式）| **GenContext 参数化**（`ClosureGenSpec` 先例推广）：收进传入上下文对象/栈，替代成员 |
| **计数族** `*Counter_` / **注册表族** `*Vars_` 等 | 模块内唯一命名 / 真跨 let 登记 | **不动**——计数类每模块独立实例（f13 已证并行安全）；注册表是数据非噪声（insert/count 即为数据流）|

### 8.3 分期（每期「删成员 + 全量回归 + 产物 md5」，行为等价机器证明）

```
S1 泄漏止血：lastClosure* 家族 RAII Guard（进入函数保存、返回恢复）——独立收益、零风险、即插即停
S2 窄接口化：ExprResult 带回闭包属性（genFunExpr→genLet 接口 + 两侧消费）
           → 删 lastClosureIsCoro_/IsCoroTask_/IsGcU_/GcUBase_ 成员
S3 上下文参数化：GenContext 收编 current*/insideSpawn_/inSyncThreadBlock_（机械套壳，ClosureGenSpec 推广）
S4 判据/散落收敛 + 计数/注册表「不动」复审 + 全量复验 + 文档
```

### 8.4 验收（规范级，收敛自 §6）

- [x] S1 后：泄漏用例（无 RAII 时的跨函数错位）负例转正；产物 md5 逐字一致；
- [x] S2 后：`rg "lastClosureIsCoro_|lastClosureIsGcU_|lastClosureGcUBase_" src/CodeGen` 零命中；
- [x] S3 后：上下文族成员归零（仅注册表/计数保留）；每期全量回归 + used/1-6 + GC 压测绿；
- [x] S4 后：判据单点复查（`isFClosureDomain`/`funcTypeHasOwnUnboundGeneric` 全仓唯一实现）。

### 8.5 风险（补充 §7 视角）

- S2 的窄接口是**行为敏感点**（genFunExpr 消费方不止 genLet）——Phase 0 探针先 grep `genFunExpr` 全部调用点，确认 ExprResult 接入不改动其它消费语义；
- S3 的 GenContext 化需逐成员核对「是否有闭包嵌套跨层共享」——嵌套闭包（外层生成中生成内层）时上下文栈必须正确压/弹。

---

## 9. 延伸段：GC 根表化与 CodeGen 根化机制收敛（2026-12-05 并入）

### 9.1 为什么并入本特性

主人 2026-12-05 原话：

> 「我想重构的原因其实是 CodeGen 阶段为了处理根化的问题，加了太多的机制。把 CodeGen 弄得太臃肿了。」

这与本特性 §1.1「隐式状态机」**同源**——两者都是「CodeGen 里靠隐式约定维持的机制」：

| 本特性 S1–S4 要消灭的 | 延伸段 S5–S9 要消灭的 |
|---|---|
| 信息挂在**调用顺序**上（`lastClosure*` 信号族） | 信息挂在**变量名**上（4 个名字集合，129 处读写） |
| 跨函数信号 + 多消费者时序 | 逐变量根句柄 + 23 类命名前缀 |

⇒ 并入本特性，作为 **S5–S9 延伸段**，共享同一套施工方法论（小步、每步验收、可回退、可停）。

### 9.2 ⚠️ 验证手段的边界（**必读，否则本特性自相矛盾**）

| 段 | 生成产物形态 | 验证手段 |
|---|---|---|
| **S1–S4**（状态机显式化） | **不变** | **产物 md5 逐字一致**（本特性原文的机器证明） |
| **S5–S9**（根表化） | **必然变**（`GcRootHandle<T> _h0_0(x)` → `RootFrame::slot`） | **语义等价**：差分测试（同一程序旧/新两套产物行为一致）+ 全量单测 + `used/1-6` |

> **S5 起不再适用 md5 判据**——这是本特性验收标准的**唯一例外**，评审时必须确认。
> 理由：md5 一致的前提是「发射顺序微调」，而根表化改变的是**发射内容本身**；
> 强行要求 md5 一致等于禁止根表化。

### 9.3 根化的臃肿量化（取证 2026-12-05，非估算）

取证产物：[`scripts/f22_codegen_rooting_findings.md`](../../scripts/f22_codegen_rooting_findings.md)（228 行）。

| 口径 | 数量 |
|---|---|
| 根化发射模板 | **97 处 / 18 文件**（83 `GcRootHandle` + 14 `ViewRoot`；scope：Global 17 / ThreadLocal 26 / 无 scope 54） |
| 生成变量名前缀 | **23 类**（`_h{hid}_{i}`/`_raw`/`_this`/`_self_root`/`_sp_this`/`_u5err*_h`/`_tk_*_h`/`_bhx`/`_vr`/`_ah`/`_ch`/`_it`/`_fa_rh`/`_dsp_h`/`_match_rh`/`__gcroot_ret`/`_any_p_`/`_any_h_`/`_eh`/`_fh`/`_aer`/`__c_h`/`__ce_`） |
| 「名字→类型」集合 | **4 个集合 / 129 处读写**（`gcRootVarNames_`/`gcRootTypes_`/`viewRootVarNames_`/`viewRootTypes_`） |
| 运行时根化设施 | **479 行**（`handles.h` 116 + `coro_snapshot.h` 212 + `logical_stack.h` 151） |
| 断言生成文本含 `GcRootHandle` 的测试 | **40 条 / 12 文件** |

### 9.4 三个结构性病因

1. **粒度错位**：根化单元 = 变量（32B 链表节点 + 2 次链表操作），生命周期 = 帧（整体进出）。
2. **名字驱动（最痛）**：根化信息挂在**变量名**上（129 处读写），因为渲染 `x` 时必须知道它是根、
   要输出 `_h0_0.get()` ⇒ 根化与**文本生成**深度耦合；每新增一条代码路径（闭包/match/for-in/装箱）
   都要重新登记名字与类型——这与 §1.2 的「跨函数信号」是同一类病的两个变种。
3. **类型模板双轨**：`GcRootHandle<T>` 四态（Ref/Value × ThreadLocal/Global）+ `ViewRoot<T>` ⇒ 23 类前缀。

### 9.5 目标形态：帧级根表（**Ref 槽**方案）

**关键选择：槽里存「变量地址」（`GcObject**`），不是变量本身** ⇒ 变量访问语法完全不变
（`x` 还是 `x`，不用 `.get()`），GC 通过槽修正变量本体；与 `GcRootHandle` 的 Ref 模式**语义等价**，
只是把「每变量一个堆链表节点」换成「帧内一个 8B 槽」。

```cpp
// runtime/gc/root_frame.h（新文件，替代 handles.h 主体）
struct RootFrame {
    RootFrame*  parent;    // 单链（帧是 LIFO，不需要双向）
    GcObject*** slots;     // 指向帧内 GcObject** 数组（每槽 = 某变量的地址）
    uint32_t    count;     // 活跃槽数（上限 = 编译期算出的根数）
    uint32_t    cap;
    // 跨线程帧登记全局链，线程内帧登记线程链（两级，理由见 9.8-R2）
};
```

**生成形态对比**（取证样本 `User::cmp`：现根化占 25% 行）：

```cpp
// 现状：每变量 32B 节点 + 链表插入 + 访问写 .get()
aura_rt::GcRootHandle<User*>     _this(self);
aura_rt::GcRootHandle<GcString*> _h0_0(x);
... _this.get() ... _h0_0.get() ...

// 根表化：24B 头 + 每变量 8B 槽 + 访问不变
aura_rt::RootFrame _rf_<id>(/*rootCount=*/2);
_rf_<id>.slot(0) = (GcObject**)&self;
_rf_<id>.slot(1) = (GcObject**)&x;
... self ... x ...
```

**GC 两阶段**（均持 `rootFrameM_`）：mark 步遍历 `slots[i]` 解引用入队；update 步对
`*slots[i]` 判 `forwarded()` 后写回 `forwardingPtr()`。**精确根 ⇒ 无假根 ⇒ 不需要保守修正**。

### 9.6 S5–S9 分段（每段可独立提交）

- [ ] **S5**：`runtime/gc/root_frame.h` + GC 两阶段（mark/update）+ 两级链 + `RootFrame.*` 单测。
  判据：不接入 CodeGen 时**零行为变化**（全量单测 + md5 不变）。
- [ ] **S6**：CodeGen 新增「帧根表」生成，与旧路径**并存**（`--use-frame-roots` 开关）。
  判据：同一程序两套产物**行为一致**（差分测试）。
- [ ] **S7**：逐组切换 G1（形参/接收者）/ G2（表达式临时根）/ G5（`_u5err`/`_tk_hold` 5 槽）。
- [ ] **S8**：切 G4（`crossThreadCaptureItem`/`crossThreadGlobalArg`/`_sp_this`）⇒ 帧级 Global 登记（一帧一次）。
- [ ] **S9**：切 G3（**整组删除 4 个名字集合 129 处 + `IterVarGuard`**）→ 删除旧路径与开关。

### 9.7 验收（延伸段，替代 md5）

- [ ] 根化发射模板 **97 → ≤ 8**（`RootFrame` 声明 / `slot()` 赋值 / 清零 / Global 登记 各 1-2 处 helper）
- [ ] 生成变量名前缀 **23 类 → ≤ 3 类**（`_rf_<id>` + 变量原名 + 可保留 `_raw`）
- [ ] 名字集合读写 **129 → 0**
- [ ] `handles.h` **116 行 → ≤ 40 行**（只留 `Global` 值与 `ViewRoot` 最小实现）
- [ ] **不设「生成代码行数」目标**（槽赋值本身也是一行，行数可能持平甚至微增；
      本段目标是「**CodeGen 机制变少**」，不是「产物变短」——用行数当验收会误判失败）
- [ ] 40 条含 `GcRootHandle` 的测试断言**逐条列表判断**：锁「已废弃实现形态」的 → 更新；锁「语义」的 → 保留
- [ ] 全量回归：`aura_tests` 0 failed + `used/1-6` 6/6 + `example/compile.cmd` rc=0 + GC 压测绿

### 9.8 延伸段风险

| 编号 | 风险 | 对策 |
|---|---|---|
| **R1** | **块作用域**：`GcRootHandle` 是 RAII（出块自动注销）；根表槽是帧级 ⇒ 变量出块后槽里是悬垂地址 | 作用域结束发 `_rf.clear(k)`（一次 store）。这是唯一新增的生成代码品类 |
| **R2** | **Global/跨线程**：现状 Global 四场景全为 bug-72（注册线程 ≠ 析构线程） | 保留两级链，节点从「每变量」变「**每帧**」⇒ 暴露面从 97 处降到「哪些帧跨线程」一处判断 |
| **R3** | **40 条测试断言** | 必须先出逐条表（见 9.7），每一条写明「旧断言锁的是否为已废弃行为」 |
| **R4** | **密度不可实测**：`scripts/` 下无 spawn/sync 产物（`p0`/`pA1.cpp` 不存在），25%/33% 是估算 | **S6 第一步先补生成样本**（spawn/sync/闭包/match/装箱），量出真实密度 |
| **R5** | **`_tasks` 已退役**：现容器 `SyncContext::tasks` 无根化（feature-14 P2 结论） | 本段不触碰 |
| **R6** | **`ViewRoot` 语义**：保证「父对象在字段访问期间不被回收」 | 一个槽存父对象指针即可；14 处收敛到同一 helper |

### 9.9 为什么必须「开关式并存」（S6 起）

两套产物可差分 ⇒ 出错能立刻定位是根表还是旧路径。这是本次重构**唯一可靠的工程保险**，
不允许「一把切换 + 祈祷全绿」。

---

**当前状态**：`2026-09-18` 细化实施（§8 已落：三分类 + S1–S4 分期；f13 前置已满足）。
`2026-12-05` **追加 §9 延伸段**（GC 根表化 + CodeGen 根化机制收敛，S5–S9），
并明确 S1–S4 用 md5、**S5 起改用语义等价/差分测试**（9.2）。
**待评审**——审查通过后 S1（RAII 泄漏止血）可先行派发。
---

## S1 实施记录（2026-12-05）

> 实施：`f15-impl`（feature-15 固定实现 teammate），六批串行（S1-0 基线 → S1-5 行为等价 → S1-6 收尾）；
> 每批由主 Agent 独立复跑验收。**S1-6 收口时发现 1 个未闭合回归，见「已知遗留 2」——本节不是「全绿」记录。**

### 1. 六批落地清单

| 批 | 范围 | 改动 | 判据结果 |
|---|---|---|---|
| S1-0 | 基线三件套 + 判据脚本（先验红） | 新增 `scripts/f15_md5_baseline.ps1`、`scripts/_f15_hazards/verify.ps1`、`scripts/f15_s1_s0_report.md` | 11/11 md5 可重复；H1/H2/H6/H7 判据全红（判别力自证 + 负例自证） |
| S1-1 | `FunctionBodyCtx` / `FunctionCtxGuard` / `fillReturnCtx`（**零调用**） | `CodeGen.h` +117、`DeclFun.cpp` +48 | 11/11 md5 一字不差；1945/1945 |
| S1-2 | `genConstructor` 接入 Guard + 补 `registerParamTracking` | `DeclFun.cpp` +4（1 hunk 3 行 + 1 hunk 1 行） | H1/H2 转正；md5 仅 H1/H2 DRIFT，其余 9 PASS |
| S1-3 | 接口默认方法接入 Guard + `registerParamTracking` | `DeclGen.cpp` +7；新增 H10 样本与判据 | H4/H6/H7 DRIFT + H10 新增；基线刷新 12/12；ctx 类 `-fsyntax-only` 错误清零 |
| S1-4 | `funSignature` 改 3 参 + `genFunDecl` 接入（删 5 处 + 段替换） | `CodeGen.h` 声明 2 行、`DeclFun.cpp` +33/−38 | 12/12 PASS（零漂移） |
| S1-5 | `genMethodDecl` 接入（删 6 处：`:617/:619/:621/:622/:745-765/:837`） | `DeclFun.cpp` +28/−28；P1-2 理由注释搬进 `fillReturnCtx` | 12/12 PASS（零漂移）；5 条状态残留 grep 全 0 |
| S1-6 | 8 条单测 + 全量回归 + 本记录 | 新增 `test/codegen/test_codegen_f15_ctx_guard.cpp` | **1953 tests / 1952 passed / 1 failed**（见「已知遗留 2」） |
| S1-6b | 修 T68 回归：`fillReturnCtx` 加 AST 回退开关（默认 `false`） | `CodeGen.h` 声明加参 + 2 行注释；`DeclFun.cpp` 定义加参 + 1 行守卫；`DeclGen.cpp` 传 `/*allowAstFallback=*/true` | **1953 tests / 1953 passed / 0 failed**；md5 12/12；T68 回绿 |

### 2. 产物必然变化归因表（S1 的目标物）

| 样本 | 变化 | 归因 |
|---|---|---|
| **H1** | `co_await io->readln()` → `io.readln_sync()` | Guard 接管 `currentFunctionIsCoroutine_`（得到 `_sync`）+ ctor 补 `registerParamTracking`（得到 `.`） |
| **H2** | `auto _aw0_t = (co_await t)` → `int32_t u = t;` | Guard 清空 `futureVars_` / `futureAliasOf_`（future 兑现表按函数隔离） |
| **H4** | `co_await io->readln()` → `co_await io.readln()` | 接口默认方法补 `registerParamTracking`（`io` 进 `valueTypeVarNames_`，走通用 `.`/`->` 判定） |
| **H6** | `return make_variant<int32_t, GcString*>(…)` → `return 1;` | Guard 提供正确 `returnCppType` 并清空 union variant 表（原为外层 `u()` 残留） |
| **H7** | `make_none<int32_t>()` → `make_none<Point*>()` | Guard 提供正确 `returnElem`（原为外层 `o()` 的 `Optional<int>` 残留） |
| **H10**（新增） | 新样本 `io.file_exists(...)` | ctor 补 `registerParamTracking`——覆盖「非 `_sync` 捷径」的方法调用（`file_exists`/`cwd` 属 `kSyncIoMethods`） |

> 其余 6 个样本（`b2_io_closure` / `p7_q3_implicit` / `p7_s4_w16` / `p6_b2_multi` / H3 / H5）全程 md5 逐字一致。

### 3. 三个状态族的最终归属

| 状态族 | 归属 | 说明 |
|---|---|---|
| `currentFunctionIsCoroutine_`、`insideSpawn_`、`suppressSyncDriveCoroCall_`、`inSyncThreadBlock_`、`insideSyncBlock_` | **FunctionCtxGuard** | 4 个入口构造时建立、析构时恢复入口快照 |
| `currentReturnCppType_`、`currentReturnVariantCppTypes_`、`currentReturnHasNoneVariant_`、`currentReturnElem_` | **FunctionCtxGuard + fillReturnCtx** | 由 `fillReturnCtx(返回类型AST, 已降级 retType, ctx)` **唯一来源**推导（SemType 优先，AST `UnionType` 回退） |
| `currentCoroTaskRetCpp_` | **FunctionCtxGuard（入口清空）** | 值只由闭包生成器赋值（均自带 saved/restore），故 `FunctionBodyCtx` 不含该字段 |
| `futureVars_`、`futureAliasOf_`、`lastClosureIsCoro_*`、`lastClosureGcU*`、`lastClosureCppBase*` | **FunctionCtxGuard** | 入口清零 + 析构恢复 |
| `valueTypeVarNames_` | **不进 Guard** | 由各入口 `registerParamTracking` 补登 + 既有 `clearVarTrackingState()` 隔离。理由：它只决定 `.`/`->` 选择、且 4 个入口本就有 `clearVarTrackingState` 清理；纳入 Guard 会与之双写冲突。S1-0 实测证明它是「第三个状态族」（ctor/接口默认方法原缺登记） |

### 4. S1 的边界（为何 `ioInScope_` / `ioSync_` 不入 Guard）

| 成员 | 不纳入理由 |
|---|---|
| `ioInScope_` | 4 个入口早已**按形参名 `io` 条件**设置并各自复位（`DeclFun.cpp` 的 fun/method/ctor、`DeclGen.cpp` 接口默认方法），语义是「本函数是否有 io 形参」而非「函数体上下文」；纳入 Guard 会与这 4 处双写 |
| `ioSync_` | 来自 `#io.sync` 的**全局配置**（`CodeGen.h:1621`），不随函数变化 |

> 删成员（`currentReturn*` 等从 `CodeGenerator` 移除）属 S2；GenContext 全参数化属 S3。

### 5. 已知遗留

1. **bug-117 仍在**（`{PFunc::…Fn, o} → P`）：H4/H5/H6/H7 产物因此仍不可编译。
   `g++ -std=gnu++20 -fsyntax-only` 错误集合已从「ctx 类 + bug-117」收敛到**只剩 bug-117**
   （H4 2→1、H6 2→1、H7 2→1、H5 1→1）。
2. **⚠️ T68 回归（S1-6 发现，未修，需裁定）**：`Phase8S6Fix3.T68NoneLiteralReturnBoxedAsMakeNone` 红。
   - 现象：`fun f() -> string | None { return None }` 的产物从
     `return aura_rt::make_none<aura_rt::GcString*>();`
     变成 `return aura_rt::make_variant<aura_rt::GcString*, aura_rt::NoneType>(1, &_bx0);`
     （`Optional<string>` 的 `g()` 仍正确；md5 基线 12 个样本均未覆盖 `T|None` 直写形态 ⇒ 未拦住）
   - 根因：S1-1 的 `fillReturnCtx` 带了 **AST `UnionType` 回退路径**（接口默认方法 `inferredType == null` 的必需项），
     而 S1-4 让 `funSignature` 也走 `fillReturnCtx` ⇒ 具名函数的 `T|None` 被误判成「含堆联合」而装箱。
     `git show HEAD:src/CodeGen/DeclFun.cpp` 取证：旧 `funSignature` **只有** `UnionSemType` 路径、无 AST 回退。
   - 建议修法：给 `fillReturnCtx` 增加「是否允许 AST 回退」开关（`DeclGen.cpp` 传 `true`；`funSignature`/`genMethodDecl` 传 `false`），
     即可恢复函数/方法侧逐字等价，同时保留接口侧 H9-b/H9-c 能力。
   - **→ 已于 S1-6b 修复**：`fillReturnCtx(..., bool allowAstFallback = false)`（安全默认），`DeclGen.cpp` 显式传 `true`。复跑证据：`fun f() -> string | None { return None }` 产物回到 `return aura_rt::make_none<aura_rt::GcString*>();`（无 `make_variant`）；全量 **1953/1953/0**（T68 回绿、H9-b/H9-c 仍绿）；md5 12/12；`verify` exit 0；`1..6.aura` 6/6；`compile.cmd`+`test.exe` rc=0。
   - **过程教训**：S1-4/S1-5 两批的「1945/1945」来自**未重建的 stale `aura_tests.exe`**
     （只跑 exe、没跑 `cmake --build test/build`）⇒ 该数字对这两批的 src 改动**没有判别力**；
     S1-6 重建后（1953 例）才暴露此回归。以后每批 src 改动后**必须先重建 `test/build`**再报单测数字。

---

## S2 实施记录（2026-12-06）

> 实施：`f15-impl`（feature-15 固定实现 teammate），四批串行（S2-1 骨架 → S2-2 读源切换 → S2-3 删信号族 → S2-4 收尾 + bug-132/133）；
> 每批由主 Agent 独立复跑验收。**S2 线四批全绿**，并顺带修掉 2 个既有缺陷（bug-132 / bug-133）。

### 1. 四批落地清单

| 批 | 范围 | 改动 | 判据结果 |
|---|---|---|---|
| S2-1 | `ClosureProps` / `ClosureExprResult` 骨架 + `genExpr` 出参（**只加骨架、不改行为**） | `CodeGen.h`：两结构体 + `genExpr(..., ClosureProps* = nullptr)` + 三生成器返回类型；`ExprGen.cpp` / `ExprClosure.cpp` / `ExprClosureCallableObj.cpp` / `ExprClosureOldPath.cpp` 返回体；`StmtLet.cpp` 的 `cp` 声明 + 4 个生成点传 `&cp` | md5 **12/12 一字不差**；1954/1954 |
| S2-2 | `StmtLet` **7 处消费**改读 `cp`（唯一允许产物漂移的步） | `StmtLet.cpp` +57/−30（`:432-440` / `:666-670` / `:734` / `:739-745` / `:760-763` / `:907` 整段 / `:1009-1014`） | md5 **12/12 PASS、零 DRIFT**（预期外，已归因，见 §2）；1954/1954；verify exit 0；`used/1..6` 6/6 |
| S2-3 | **删除信号族**（5 组 + 1 处补充） | `CodeGen.h` 6 成员 + Guard 6 组三元组 + 6 私有字段；三生成器回填 10 行；`CodeGen.cpp` save/restore 4 行；`DeclFun.cpp:267-268` 2 行；全部注释去旧标识符 | `rg -n 'lastClosure\|oldCls\|savedCppBase' src/` **零命中**；md5 **12/12 零漂移**；1954/1954；verify exit 0 |
| S2-4 | 6 条 S2 单测 + **bug-132/133 修复** + 本节记录 | `test/codegen/test_codegen_f15_ctx_guard.cpp` 追加 6 条（不动已有 9 条）；`StmtLet.cpp` +10 行（两处补偿/登记） | **1960/1960 passed**；md5 12/12（零漂移）；verify exit 0；`used/1..6` 6/6；`test.aura` md5 未变 |

> 删除量：**46 行代码**（6 成员 + 24 Guard + 10 回填 + 4 save/restore + 2 出口重置）；消费端 `StmtLet` 的 `cp.` 读点 **14 行 / 22 次**保持不变。

### 2. 关键实证：S2-2 为何**零 DRIFT**（§13 R3「可能漂移」的根因）

原判据预期「`lastClosure*` → `cp` 的读源切换必然带来产物漂移」。实测 **12/12 零漂移**，机制有两层（读码 + 探针双证）：

1. **字面量闭包 init ⇒ 数值必然等价**：`cp` 与成员是**同一次 `genExpr` 调用**写入的同一组值（`genFunExprCallableObj` / `genGcUClosure` 回填成员的同时，把同样的值装进 `ClosureExprResult`）⇒ 读 `cp` 与读成员取到的是同一份数据。
2. **内含闭包的调用 init ⇒ 早被 feature-12 收窄**：`StmtLet.cpp` 的「init **本身**必须是 `FunExpr` 字面量」守卫（feature-12 批次 2，2026-09-15 桥落地期事故后加的）早已把「内含闭包的信号残留」这一污染面挡住 ⇒ 旧代码在这种形态下也**不读**成员；新代码 `cp` 保持默认值 ⇒ 两边同走 `mapSemType(decl.inferredType)`。
3. **探针证据**（当前 `aurac`）：
   ```aura
   fun cb(f: fun(int) -> int, x: int) -> int { return f(x) }
   fun main(io: Io) {
       let r1 = cb(fun(v: int) -> int { return v + 1 }, 5)
   }
   ```
   产物 `int32_t r1 = [&]() -> auto {`（**不是** `__GcUClosure_N*`）⇒ 污染场景定型正确。

**结论**：S2-2 是「读源重构 + 数值等价」，不是行为变更。§13 R3 的「可能漂移」**已实证未发生**（保守预期）。

### 3. S2-3 的额外交付（原 `change.md` §5.3 清单遗漏）

`DeclFun.cpp:267-268` 的两行 `lastClosureIsGcU_ = false; lastClosureGcUBase_.clear();`（`genFunDecl` 出口的手写重置）**不在** §5.3 的「6 处代码」清单里，但它是**真代码**：

- 依据：`StmtLet.cpp` 的注释原文即写「只在**函数入口**清零（`DeclFun.cpp`）」，说明它是信号族生命周期的一部分；`DeclFun.cpp:88-89` 也写明「S1 起职责由 `FunctionCtxGuard` 接管，不再手写」——S1 当时只清了 IsCoro 一支，这两行随信号族遗留。
- 不删则**必然编译失败**（成员已删）。
- → 主 Agent 已回填 `change.md`：§5.3 清单 **6 处 → 7 处**；并顺带修正 §1.9「S3a-0 的 Guard 起点是 **11 项**（18 − 6 − `insideSpawn_`）不是 17 项」，在代码块标注「〔S2-3 已删，勿抄〕」。

### 4. S2-4 的 6 条单测与判别力

| 用例 | 锚定产物 | 判别力（`cp` 某字段坏掉为何红） |
|---|---|---|
| `S2_NestedClosureInInitDoesNotPollute` | `int32_t r1 = ` / 无 `__GcUClosure_` | `cp` 被内含闭包污染 ⇒ r1 定型成 `__GcUClosure_N*`（feature-12 真实事故形态） |
| `S2_CoroClosureLetRooted` | `GcRootHandle<CallableObj<task<GcString*>, int32_t>*> make(` | `cp.cppBaseIsCoro/cppBase` 没传 ⇒ 退化内层签名 ⇒ 坏 C++ |
| `S2_GcUClosureLetTyped` | `__GcUClosure_0* h_raw = ` / `GcRootHandle<__GcUClosure_0*> h(` | `cp.isGcU/gcUBase` 没传 ⇒ 退化 `auto h_raw`（decltype 路） |
| `S2_ConstClosureForm` | `const CallableObj<task<GcString*>, int32_t>* make_raw = ` | 无标注 const 的 `cp.cppBase` 消费（`!decl.type` 推导块内） |
| `S2_FnRefCallableObjLetTyped` | `CallableObj<int32_t, int32_t>* g_raw = ` / 无 `task<` | `cp` 默认值跑偏（isGcU/cppBaseIsCoro 被污染成 true）⇒ 误定型成 F/协程基类 |
| `S2_AnnotatedConstCoroClosure` | `const CallableObj<task<...>>* make_raw = ` + `task<GcString*> t = ` | bug-132 补偿缺失 ⇒ 声明退化内层签名；bug-133 登记缺失 ⇒ 调用点无 task 包装 |

**判别力消融自证**（S2-4 实测）：把 `S2_GcUClosureLetTyped` 的类型标注去掉（`let h = ...`），三条断言**同时红**、产物退化为 `auto h_raw = [&]() -> __GcUClosure_0*`；还原标注后回绿。证明该条确实在检查 `cp.gcUBase` 定型而非恒真。

**实证副产物（S3b 需注意）**：`cp.isGcU/gcUBase` 的两个消费点中，`:739`（`initIsNewClosure && cp.isGcU`）对 F 产物不可达——F 的 IIFE 前缀是 `[&]() -> __GcUClosure_`，与 `initIsNewClosure` 要求的 `[&]() -> aura_rt::CallableObj<` 不匹配；`:666` 只在**带类型标注**时可达（无标注会先命中 `gcULetVarNames_` 的 Sema 判据 → decltype 第 6 路）。故 F 域定型实际有两条并行通路，S3b 参数化时两者都要保留入口。

### 5. S2-4 顺带修掉的两个既有缺陷

| 缺陷 | 现象（修前） | 根因 | 修法 |
|---|---|---|---|
| **bug-132** | 带标注 const 协程闭包的声明类型 = 内层签名 `CallableObj<GcString*, int32_t>*`，而 IIFE 返回 `CallableObj<task<GcString*>, int32_t>*` ⇒ `cannot convert` | `genConstStmt` 的 cp 消费块被 `!decl.type` 包裹；`genLetStmt` 有**独立补偿**（`:760-763`，无 `!decl.type` 守卫），const 侧缺 | `StmtLet.cpp` 在 `!decl.type` 块收尾后加 6 行同款 `cp.cppBase` 补偿 |
| **bug-133** | 同一形态的**调用点**也坏：`GcString* t_raw = ...->invoke(...)`（invoke 实返 `task<R>`） | `closureTaskVars_`（needAwait 信号源）只有 `genLetStmt:439` 一个写点，`genConstStmt` 从不登记 | `StmtLet.cpp` 在 `genConstStmt` 的 genExpr 后加 `if (cp.isCoroTask) closureTaskVars_.insert(...)` |

- 两者均为**既有缺陷**（S2-2 之前同样存在：当时 const 读的是成员信号，同样在 `!decl.type` 内；needAwait 登记也同样只在 let），登记见 `issues/bugs/bug-132-*` / `bug-133-*`。
- **修复硬证据**：`const make: fun(int) -> string = fun(n) { io.println(...) }` 的产物
  `const CallableObj<task<GcString*>, int32_t>* make_raw = [&]() -> CallableObj<task<GcString*>, int32_t>* {...}()` +
  `task<GcString*> t = [&](auto&&...) -> auto { ...invoke... }(1);`
  该产物经 `g++ -std=gnu++20 -fsyntax-only -I runtime` 验证 **rc=0（无 cannot convert）**；修前同命令报 2 类 cannot convert。
- md5 12 键与原有 1953 条单测均不覆盖该形态 ⇒ **修复后 md5 仍 12/12 零漂移**（无样本命中 ⇒ 预期修复不改变基线）。

### 6. 闭环判据（全部实测）

| 判据 | 结果 |
|---|---|
| `rg -n 'lastClosure\|oldCls\|savedCppBase' src/` | **零命中** |
| md5 基线 | **12/12 PASS**（S2-1 一字不差；S2-2/S2-3 零 DRIFT；S2-4 不变） |
| `aura_tests` | **1960 / 1960 passed / 0 failed** |
| `verify.ps1` | exit 0（H1/H2/H6/H7/H10 GREEN，H3/H4/H5 review-green） |
| `example/test.aura` md5 | `5f1760a5a360f4139d176434775abddd` 未变 |
| `used/1..6.aura` | 6/6（compile=0 run=0，标记齐全） |

### 7. S2 的已知遗留

1. bug-117（`{PFunc::…Fn, o} → P`）仍在，S1 起既有，与 S2 无关。
2. `closureTaskVars_` / `coroClosureNames_` **无函数级清理**（写点见 `StmtLet.cpp`，无 erase/clear）：跨函数同名变量理论上可误判。S2-4 的 const 登记沿用同一机制（与 let 一致），未扩大风险面；属既有设计，未在本批改动。
3. `genConstStmt` 的 `cp` 消费块仍带 `!decl.type` 守卫（bug-132 用块外补偿绕过，未重构该块结构）——S3b 参数化时可考虑与 let 侧统一。

---

## S3 实施记录（2026-12-06）—— 三原则全部落地，`ctx()` 彻底退出

### 1. S3a：22 个隐式状态成员 → `FunctionGenContext` 显式载体

| 步 | 收编内容 → 载体 |
|---|---|
| S3a-0 | 过渡层：`ctxStack_` + `ctx()` 双重重载（const/非 const）+ `FunctionCtxGuard`（压栈/出栈） |
| S3a-1 | return 上下文 5 项 → `ReturnGenCtx`；新增 `makeClosureReturnCtx`；`ClosureProps`／`ClosureExprResult` |
| S3a-2 | `currentFunctionIsCoroutine_` → `FunctionGenContext::isCoroutine` |
| S3a-3 | `suppressSyncDriveCoroCall_`／`inSyncThreadBlock_`／`insideSyncBlock_` |
| S3a-4 | `futureVars_`／`futureAliasOf_`（含 `registerFutureVar`／`clearFutureVar`／`resolveFutureVar` 显式传参） |
| S3a-5 | receiver 三件套 `receiverName`／`receiverCppType`／`methodThisHandle` |
| S3a-6 | `currentTParams_` → `tParams` |

**验收判据**：`rg 'lastClosure|insideSpawn_|currentTParams_|currentReceiver*|currentMethodThisHandle_|currentFunctionIsCoroutine_|currentReturn*|futureVars_|futureAliasOf_|suppressSyncDriveCoroCall_|inSyncThreadBlock_|insideSyncBlock_' src/CodeGen` → **0 命中**（22 个成员全部消失）。

### 2. S3b：全参数化（终态 A）—— 函数不再读任何隐式帧

**根签名（终态）**：

```cpp
std::string genExpr(const ASTNode&, bool isCoroutine,
                    FunctionGenContext& c, ClosureProps* outClosure = nullptr);
void genStmt(std::ostream&, const Stmt&, bool isCoroutine, FunctionGenContext& c);
void genBlock(std::ostream&, const BlockStmt&, bool isCoroutine,
              FunctionGenContext& c, bool opensScope = false);
```

**落地路径**（11 批，每批全量回归）：

1. 叶子函数迁移（`iteratorElemCppOf`／`optionalElemCppName`／`collectClosureCaptures`／`isUnboundGenericInScope` 等）
2. `genFunDecl`／`genMethodDecl`／`genConstructor` 用局部 `fctx`／`mctx`／`cctx`
3. `genLetStmt`／`genConstStmt`／`genReturnStmt`／`genForStmt`／`genSync*`／`genSpawn*`
4. 终态签名切换 + 29 个中间层函数加形参
5. 27 处 `ctx()` 实参形态 → `c`
6. **删除** `ctxStack_`／`ctx()` 两个重载／`FunctionCtxGuard` 类与 4 个构造点

**最后一道坎的解法**：`funcTypeHasOwnUnboundGeneric` 曾用 `ctx().tParams` 剔除外层模板参数。改为**显式可选参数**，4 个函数同签名：

```cpp
isHeapSemType(const SemType*, const std::vector<std::string>* tParams = nullptr)
funcTypeHasOwnUnboundGeneric(const FuncSemType*, const std::vector<std::string>* tParams = nullptr)
isDeferredGcRoot(const SemType*, const std::vector<std::string>* tParams = nullptr)
isUnionHeapVariant(const SemType*, const std::vector<std::string>* tParams = nullptr)
```

38 处调用点传 `&c.tParams`；`TypeMap.cpp` 4 处保持 `nullptr`（`mapType` 系列签名禁改，`nullptr` = 不做外层剔除，保守方向）。

### 3. 闭环判据（**Lead 独立复跑，非子 Agent 自报**）

| 判据 | 结果 |
|---|---|
| `cmake --build build` | 零错误 |
| `cmake --build test/build` | 111 目标全链接 |
| `aura_tests` | **1960 / 1960 passed / 0 failed** |
| md5 基线 12 键 | **12/12 PASS** |
| `verify.ps1` | 8 样本全 GREEN，**EXIT=0** |
| `example/test.aura` md5 | `5f1760a5a360f4139d176434775abddd` **未变** |
| `used/1..6.aura` | **6/6**（手动 aurac→g++→run，EXIT 全 0） |
| BOM 扫描 | 31 个改动文件 **NONE** |
| `grep -rnE 'ctx\(' src/CodeGen`（滤注释/函数名） | **真实代码命中 0** |

**关键实证**：`TypeMap.cpp` 4 处 `nullptr` 的语义松动经 md5 12/12 + 1960 单测 + `used/1..6` 三重判定为**零影响** ⇒ 无需给 `mapType` 系列加参数，`ctx()` 可安全删除。

### 4. S3 的已知遗留

1. `TypeMap.cpp` 4 处堆判定不剔除外层模板参数（见上，实测不可达）。若未来出现「函数类型作 union 变体且含外层泛型」的语料，需回补 `tParams` 传递。
2. `scripts/` 为 gitignore 目录，本特性的批次简报与进度锚点仅存于本机。
3. `closureTaskVars_`／`coroClosureNames_` 仍无函数级清理（S2 遗留，未扩大）。

---

## S4 实施记录（2026-12-09）—— 判据单点复查 + 注册表「不动」复审 + 全量复验 + 文档

> 基线 `HEAD = 18c66ad`（S3 收官），工作区干净。本批性质：**验证 + 复审 + 文档，不改行为**。

### 1. A 项：形态判据单点复查

**判据**：`grep -rn 'bool CodeGenerator::<name>' src/CodeGen` 每个名字恰好 1 行。

全仓清点：`bool CodeGenerator::` 定义共 **32 个**，去重后 **32 个 ⇒ 无重复定义**。

| 判据 | 定义位置 | 定义数 | 内联重复 |
|---|---|---|---|
| `isFClosureDomain` | `ExprClosureOldPath.cpp:36` | 1 | 无 |
| `funcTypeHasOwnUnboundGeneric` | `ExprGen.cpp:133` | 1 | 见下注 ① |
| `isHeapSemType` | `ExprGen.cpp:37` | 1 | 无（判据体转发 `funcTypeHasOwnUnboundGeneric`，非复制） |
| `isUnboundGenericSemType` | `ExprGen.cpp:117` | 1 | **判据体复制 2 处**（注 ①） |
| `isDeferredGcRoot` | `ExprGen.cpp:123` | 1 | 无（组合调用） |
| `isUnionHeapVariant` | `ExprGen.cpp:218` | 1 | 无（组合调用） |
| `isEnumValueSemType` | `ExprGen.cpp:106` | 1 | 无（其余 `dynamic_cast<const EnumSemType*>` 均用于取变体表，非判据） |
| `isIfaceView` | `ExprGen.cpp:197` | 1 | **Iterator 分支复制 1 处**（注 ②） |
| `receiverMapsToViewValue` | `ExprGen.cpp:353` | 1 | 无 |
| `isDeferredCoroutineCall` | `CodeGen.h:1646`（**inline**） | 1 | 无（唯一的 .h 内联判据） |
| `isValueType` / `isHeapType` / `isGcPointerType` / `isIfaceViewTypeName` | `TypeMap.cpp:15/24/33/46` | 各 1 | 无 |
| `isCoroClosureValue` 类 | —— | —— | **不存在**（协程闭包信号现由 `ClosureProps` 承载，无独立判据函数） |
| `needsThisCapture` 相关 | —— | —— | 不是函数，是 `ClosureCaptureInfo` 字段（`CodeGen.h:1086`），无复制 |

**注 ①：`isUnboundGenericSemType` 判据体（`g->resolvedName.empty() && g->name != "Iterator"`）3 处出现**
- `ExprGen.cpp:119` = 本体
- `ExprGen.cpp:143` = `funcTypeHasOwnUnboundGeneric` 内（**内联复制**）
- `ExprGen.cpp:186` = `listContainsUnboundGeneric` 内（**内联复制**）

> **建议（本批不改）**：`listContainsUnboundGeneric`（:186）可直接改调 `isUnboundGenericSemType(ls->elementType.get())`（零风险）；
> `funcTypeHasOwnUnboundGeneric`（:143）因后续还有 `BuiltinRegistry` / `defaultArgMaterializedTypes_` 两道检查，改造需重排，建议留到延伸段做。

**注 ②：`isIfaceView` 的 Iterator 分支（`g->name == "Iterator"`）复制 1 处**
- `ExprGen.cpp:200` = 本体
- `ExprMethodCall.cpp:112`（`isValueSemType` 内）⇒ **内联复制**

> **建议（本批不改）**：`isValueSemType` 与 `isIfaceView` 语义不同（前者判「值类型」，后者判「视图」），
> 若要收敛应先确认二者在 Iterator 上的语义严格等价；本批不动。

### 2. B 项：注册表 / 计数成员「不动」复审

| 成员 | 行号 | 用途 | 为何不随 S3 删除 | 清理时机 |
|---|---|---|---|---|
| `enumTypes_` | `CodeGen.h:1263` | 声明级 enum 名（含模块限定）→ `EnumSemType` 真源映射 | **注册表**（数据流），模块级共享，跨模块键保留 | **永不清理**（`emplace` 幂等，防跨模块覆盖） |
| `declaredEnumNames_` | `CodeGen.h:1268` | 已声明 enum 名集合，**唯一用途** = `genMethodDecl` 的生成期硬失败判据（声明的 enum 查不到 `enumTypes_` ⇒ 装填时序错） | 声明级真源，不参与生成决策 | **永不清理**（模块级） |
| `valueTypeVarNames_` | `CodeGen.h:1271` | 当前作用域值类型变量名（决定 `.` vs `->`） | 词法作用域状态，**已是显式成员**（S3 未收编，因 Guard 不含它，见 §S1-4） | **函数级** `clearVarTrackingState()`（`DeclFun.cpp:15`）+ 块级 `erase`（`StmtControl.cpp:592`/`StmtMatch.cpp:362`/`StmtTry.cpp:75`）共 5 处 |
| `coroClosureNames_` | `CodeGen.h:1325` | 旧 lambda 路径协程闭包名（needAwait / `isFunValueCall` 排除 / 挂起点扫描） | 跨函数「类型身份信号」，非词法状态 ⇒ S3 未收编进 `FunctionGenContext` | ⚠️ **无清理**（见 bug-134） |
| `closureTaskVars_` | `CodeGen.h:1387` | CallableObj 新路径协程闭包（`__invoke` 返回 `task<R>`）名（needAwait 信号源） | 同上 | ⚠️ **无清理**（见 bug-134） |
| `gcRootVarNames_` | `CodeGen.h:1732` | 当前函数内已注册 `GcRootHandle` 的变量名（`genIdentifier` 生成 `.get()`） | 词法作用域状态 | **函数级** 2 处 clear（`DeclFun.cpp:17/173`）+ 块级 erase（`StmtMatch.cpp:366`/`StmtSpawn.cpp:735`） |
| `gcRootTypes_` | `CodeGen.h:1753` | 变量名 → C++ 类型（`genFunExpr` 的 init-capture 需要类型生成 `GcSharedRoot<T>`） | 同上（与 `gcRootVarNames_` 一一对应） | **函数级** 2 处 clear + 块级 erase（4 处，与上同步） |
| `defaultArgMaterializedTypes_` | `CodeGen.h:1817` | 调用点补默认参数闭包时「泛型名 → 物化后的 C++ 具体类型」 | **作用域化临时态**（不是注册表）：`ExprCall.cpp:679-687` / `ExprMethodCall.cpp:933-945` 做 save→set→restore | **作用域化 save/restore**（非函数级清空） |
| `fnGenericStack_` | —— | —— | **不存在**（全仓 0 命中） | —— |

**`closureTaskVars_` / `coroClosureNames_` 结论：真风险 ⇒ 已登记 `bug-134`（本批不修）**

- **定性依据**：两集合写入点各 1-2 处（`StmtLet.cpp:433/439/954`），**清理点 0**；
  `clearVarTrackingState()`（`DeclFun.cpp:14-22`）只清 7 个集合，**不含这两个**。
- **误判触发条件**：函数 A 里 `let d = <协程闭包>` 后，函数 B 里同名 `d` 是非协程形态（普通函数/委托值/变量）。
- **影响面**：`ExprCall.cpp:490`（误生成 `co_await d(...)`）、`:716/:786`（`isFunValueCall` 误排除 ⇒ `(*d.get())(...)`）、
  `StmtSpawn.cpp:342`、`CoroDecide.cpp:235-236`。
- **后果性质**：**编译期坏 C++ 报错**（非静默错误程序）⇒ 严重度 medium。
- **为何不阻塞 S4 收官**：S1→S3 全线 md5 12/12 + 1960 单测 + `used/1..6` 全绿，现有样本库无此组合。
- 详见 `issues/bugs/bug-134-coro-closure-signal-sets-no-function-scope-cleanup.md`。

### 3. C 项：散落状态复查（S3 完成证据复核）

| 判据 | 结果 |
|---|---|
| 状态成员 `rg 'lastClosure\|insideSpawn_\|currentTParams_\|currentReceiverName_\|currentReceiverCppType_\|currentMethodThisHandle_\|currentFunctionIsCoroutine_\|currentReturn\|futureVars_\|futureAliasOf_\|suppressSyncDriveCoroCall_\|inSyncThreadBlock_\|insideSyncBlock_\|ctxStack_\|FunctionCtxGuard'` | **0 命中** |
| `ctx(` 真实代码（滤注释/`*` 块注释） | **0 命中** |
| `FunctionGenContext` 字段数 | **11 个顶层字段**（`isCoroutine` / `ret` / `futureVars` / `futureAliasOf` / `receiverName` / `receiverCppType` / `methodThisHandle` / `tParams` / `suppressSyncDriveCoroCall` / `inSyncThreadBlock` / `insideSyncBlock`）+ `ret` 内 5 项 `ReturnGenCtx` ⇒ 与 §S3 记录（顶层 11 / 语义 16）**一致** |

### 4. D 项：全量复验（原始输出）

| 步骤 | 原始结果 |
|---|---|
| `cmake --build build` | `ninja: no work to do.`（零错误） |
| `cmake --build test/build` | `ninja: no work to do.`（零错误） |
| `aura_tests` | `[==========] 1960 tests, 1960 passed, 0 failed` |
| `f15_md5_baseline.ps1` | `12/12 PASS`（12 键逐条 PASS：b2_io_closure / p7_q3_implicit / p7_s4_w16 / p6_b2_multi / H1 / H2 / H3 / H4 / H5 / H6 / H7 / H10） |
| `verify.ps1` | 8 样本（H1/H2/H3/H4/H5/H6/H7/H10）全 OK，**`VERIFY_EXIT=0`** |
| `example/used/1..6.aura` | **6/6**：`used/1 aurac=0 gpp=0 run=0` … `used/6 aurac=0 gpp=0 run=0`（手动 aurac→g++→run 三步，产物 `*_gen.*` 已清理，无残留） |

### 5. E 项：文档

- 本节（`## S4 实施记录`）新增；
- §8.4 四条验收 `[ ]` → **`[x]`**（S1/S2/S3/S4 全部勾选）；
- `change.md` 顶部状态行补「S4 收尾完成」。

### 6. 收官声明

**feature-15 主线 S1–S4 已完成。** §9 延伸段（S5–S9：GC 根表化与 CodeGen 根化机制收敛）**仍未启动，待评审**。

唯一未闭环项：`bug-134`（`closureTaskVars_`/`coroClosureNames_` 无函数级清理），已登记 `pending_fix`，不阻塞主线收官。

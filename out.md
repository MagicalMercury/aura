# Plan 审查报告：`plan/leftover-batches-2026-12-13.md`

> 审查方式：逐条源码抽验（`文件:行号`），不采信记忆。
> **裁决：需修改（Changes Requested）——0 项 P0 + 5 项 P1 + 5 项 P2。** 批次划分与大部分事实成立；核心问题集中在 L1 的方案推导（前提表述、a/b 两方案的可行性）与 L1 和 bug-171 单轨的顺序依赖。

---

## 一、检索摘要（抽验结果）

| # | 引用 | 实测 | 结论 |
| :-: | :-- | :-- | :-: |
| 1 | `ExprClosureArgs.cpp:33-37` `erasedIsPtrCpp` 兜底 | :33-37，末行「其余一律 GC 指针」✓ | ✅ |
| 2 | `callable.h:127-162` `CallArg` 的 16B 内联槽 | `buf[16]`（:134）、`inlineAs` 的 `static_assert(sizeof(T) <= sizeof(a.v.buf))`（:158-159）；**`sizeof(CallArg)` 已因 ValueVariant 由 16 变 24**（:125-126 注释） | ✅（plan 未提「24」但无碍） |
| 3 | 多签名守卫 4 处 | `ExprAccess.cpp:358`、`ExprCall.cpp:301`、`StmtLet.cpp:677/1023` **全部准确** | ✅ |
| 4 | 接口视图 struct 字段顺序 | `DeclGen.cpp:310`（`(*nameFn)(GcObject* self, ...)`）在前、`:316`（`GcObject* self = nullptr;`）在**最后** | ❌ plan §1.5 说「self 第一字段」 |
| 5 | 探针 `scripts/_tmp/t7/b171_iface_direct.aura` | 内容为**本模块** `NodeRec` + `Node`（非跨模块）；注释「bug-171 验证 B：单轨后发 Adapter::applyImpl」 | ⚠️ 场景是「单轨后」验证件，非既有 171 跨模块复现 |
| 6 | 元组无字面量（`READMEs/03-types.md:308-330`） | 采信（与既有认知一致） | ✅ |
| 7 | `Box<Any>` 已工作（`ct_x5`） | 采信（plan 标注实测） | ✅ |
| 8 | `methodSignature`（L5 引用） | **该函数不存在**（此前 Phase 7 审查已确认；方法签名段在 `DeclFun.cpp:693-734` 的 `genMethodDecl` 内） | ❌ P2 |

---

## 二、逐条比对

### L1（接口视图过 erased thunk）

**成立的部分** ✅
- 现象与根因准确：视图 struct 不继承 `GcObject`、`static_cast<GcObject*>` 非法；`erasedIsPtrCpp` 兜底判据把视图当指针（:36）；尺寸 = 方法数×8 + 8（self），超过 16B 内联槽（`DeclGen.cpp:310-316` 的字段布局证实）。
- 「bug-172 的 `Optional<Any>` 装箱不能直接套用」成立（视图无 `Any` 构造面）✅。
- c（Sema 拒绝）的「砍能力」评估正确 ✅。

**问题** ❌
1. **因果表述错误（P1）**：plan §1.2 说「接口视图是 C++ 值类型结构体，**由 bug-171 的适配器单轨产出**」——视图 struct 是**既有机制**（`DeclGen.cpp:310-316` 一直在生成，与 171 单轨无关）；171 单轨尚未实施（当前 HEAD 只有旧成员形态）。探针注释「单轨后」也说明它验证的是**未来形态**。L1 的现象在 171 单轨之前同样存在（旧 `Rec::next()` 返回视图也走 thunk）——**L1 不是 171 的产物**。
2. **L1-a 的施工方向不可行（P1）**：`IfaceViewBox<View>` 的 `View` 是 **CodeGen 生成的接口 struct**（每个接口一个用户 TU 类型），runtime **无法预知**；因此 `GcPtrLayout<IfaceViewBox<View>>` 的 `runtime/builtin/reflect.h:160` 式特化**写不出来**。正确做法：由 **CodeGen 为每个接口生成** `IfaceViewBox<Node>` 的 `desc`（或 `GcPtrLayout` 特化），放在该接口的适配器/视图附近（类似 `desc()` 的生成模式），而不是 runtime 模板特化。
3. **L1-b 覆盖不了任意方法数（P1）**：视图尺寸 = 方法数×8 + self 8B。3 方法 = **32B**（plan 写「24+」漏了 self 的 8B）；4 方法 = 40B > 32B。把 `buf` 扩到 32 只能覆盖 ≤3 个方法的接口，**固定槽位方案在方法数上不封闭**（plan 只评估了 ABI/对齐风险，漏了这条硬伤）。
4. **与 bug-171 单轨的顺序依赖（P1）**：L1 的视图/`self` 形态与 171 S2（方法体进适配器、视图 `fn` 指向 `sideFn`）直接相关。若在**旧形态**上修 L1，171 S2 落地后需重做/返工。建议：**L1 排在 171 S2 之后**，或至少把 L1-a 的 `IfaceViewBox` 生成并入 171 S2 的适配器生成批次（一次生成 `desc`/box）。
5. **§1.5 字段位置错误（P2）**：视图的 `self` 在**最后**（`DeclGen.cpp:316`），不是「第一字段」；`offsetof(View, self)` 可用（字段名 `self`）。

### L2（多签名 Callable 不传 calleeSig）

- 4 处守卫行号**全部准确** ✅；「只在多签名 + 形参含 Any 的交叉暴露」判断合理 ✅。
- **L2-b 的诊断条件需精确（P1）**：若按「任一 origin 的形参含 `Any`」就报错，会误伤「多签名但实际调用的 origin 不含 Any」的合法场景。应把检查放在**调用点**：实参匹配到哪个 origin，仅当该 origin 的形参含 `Any` 且实参类型无法按该形参打包时才报「ambiguous callable with Any parameters; narrow the callable explicitly」。赋值/收窄点只做信息性提示（或不做）。
- L2-a 的成本评估正确 ✅。

### L3（方法位同层重声明）

- plan 已如实标注「待本人复核后再采信」（附录末行）+ §3.2 的施工前验证清单 ✅（符合本项目「不自证」纪律）。
- 补充：§3.2 第 3 点（`Scope::define` 的 `unordered_map<string, Symbol>` 键可改为 `"P.m"`）需同时确认**裸名 lookup**（`Scope::lookup("m")`、方法值/反射/`recordMethods_` 的登记）不依赖旧键——plan 已列「要确认没有别处依赖裸名 `m` 的 lookups」✅。
- 「不同 receiver 同名合法」的验收用例 ✅。

### L4（三条探明）

- 4.1 元组由多值返回产生（`return 5, 1`）的探针改写正确 ✅（`(5,1)` 不是构造）。
- 4.2 `Box<Any>` 已工作、`Box<[Any]>` 待探 ✅。
- 4.3 涉及 171 单轨 + bug-183 ✅。
- 「只查不改、发现缺口登记新缺陷」的边界 ✅。

### L5 / L6

- 搁置建议合理 ✅；**`methodSignature` 函数不存在（P2）**——应写「`genMethodDecl` 的签名段（`DeclFun.cpp:693-734`）」。
- L6「闭包返回位需配 feature-06」判断合理 ✅。

### 批次划分与验收

- 批 7（B+K）/ 批 8（L1+L2+L3+L4）划分合理 ✅；顺序「L4 → L2 → L3 → L1」按小到大合理，**但需插入「L1 在 171 S2 之后」的前提（P1，见上）**。
- 验收判据（`aura_tests`、md5 pass=22、used 1..6、`test.aura` md5 `5f1760…`、修前红修后绿）与项目约定一致 ✅。
- `python scripts/_tmp/lead_md5_verify.py` 的脚本存在性未核（P2，施工前确认路径）。

---

## 三、全链路风险

| 维度 | 结论 |
| :-- | :-- |
| **构建依赖** | L1-a 若在 runtime 加 `IfaceViewBox` 模板本身没问题；但 **desc/特化必须由 CodeGen 生成**（P1-2），否则 runtime 无法预知 `View` |
| **Runtime 兼容** | L1-b 会改 `CallArg` 布局（已 24B，扩 32 后 40B）——所有 thunk/函数值/跨模块边界重编，`static_assert` 同步；plan 已列 ABI/对齐，漏「任意方法数」 |
| **测试覆盖** | L1 只有 1 个探针（3 方法视图）；需补「1 方法 / 4 方法 / 空接口」视图的边界探针（若选 a）；L2 的验收探针设计合理 |
| **顺序/依赖** | **L1 ↔ 171 S2 的依赖缺失**（P1-4）；L3 依赖符号表复核；L4 依赖探针 |

---

## 四、裁决

**Changes Requested**——修完 5 项 P1 后可进入批次施工：

| 编号 | 问题 | 建议 |
| :-: | :-- | :-- |
| **P1-1** | L1 把视图说成「171 单轨产出」 | 改为「视图是既有机制（`DeclGen.cpp:310-316`）；171 单轨会改变 `fn` 的实现来源，但视图形态不变」 |
| **P1-2** | L1-a 的 `GcPtrLayout` 特化位置不可行 | 改为「CodeGen 为每个接口生成 `IfaceViewBox<View>::desc`（含 `offsetof(View, self)`）」，runtime 只放模板 |
| **P1-3** | L1-b 固定 32B 覆盖不了任意方法数 | 补「视图尺寸随方法数线性增长」的硬伤；b 只能作为「≤3 方法」的受限方案或直接排除 |
| **P1-4** | L1 与 171 S2 的顺序依赖 | 明确 L1 排在 171 S2 之后（或并入 S2 的适配器生成批次） |
| **P1-5** | L2-b 的误伤风险 | 诊断条件改为「调用点匹配到含 `Any` 形参的 origin 且无法按该形参打包」 |
| **P2-1** | `self` 是视图最后字段（`DeclGen.cpp:316`），非第一 | 修正 §1.5 |
| **P2-2** | `methodSignature` 不存在 | 改为 `genMethodDecl` 签名段（`DeclFun.cpp:693-734`） |
| **P2-3** | 探针 `b171_iface_direct.aura` 是本模块场景 | 描述改为「171 单轨后的验证件（本模块形态）」 |
| **P2-4** | L1 尺寸计算漏 self 8B（3 方法 = 32B） | 修正 §1.2 |
| **P2-5** | `lead_md5_verify.py` 存在性未核 | 施工前确认路径 |

**通过项**：L1 现象/根因、L2 守卫与影响面、L3 待验标注与验证清单、L4 三条探针设计、批 7/批 8 划分、L5/L6 搁置理由、验收判据。

---

## 五、裁定（审查者代裁）

> 依据：本报告已完成的源码抽验 + 语言语义（Sema 已允许 `interfaceMethod -> Interface`、`Callable` 联合签名等写法）。4 个裁定点均可代裁，无遗留业主项。

| 编号 | 事项 | 裁定 | 理由 |
| :-: | :-- | :-: | :-- |
| **①** | L1 接口视图过 erased thunk | **a（装箱），按修正路径实施：CodeGen 为每个接口生成 `IfaceViewBox<View>::desc`；runtime 只放模板；L1 排在 171 S2 之后** | 视图是 CodeGen 生成类型，runtime 无法特化（P1-2）；b 的固定 32B 对 4+ 方法不封闭且动全局 ABI；c 砍掉 `next() -> Node` 这类自然写法。**语义上接受「视图经 thunk 时堆装箱」**——它是内部表示，不改变语言的静态类型语义（语言本来就允许接口方法返回接口） |
| **②** | L2 多签名 `Callable` + Any 形参 | **b（编译期诊断），但条件收窄为：调用点实参匹配到的 origin 形参含 `Any` 且无法按该形参打包时才报** | 符合 `READMEs/03`「收窄赋值 = 编译期报错」的既有设计；a 的运行期分支成本高、覆盖率低。按「任一 origin 含 Any」统一报会误伤，故收窄条件 |
| **③** | L3 方法位同层重声明 | **做，但优先用「独立登记表」而非改 `Scope` 键**：在 `DeclChecker` 维护 `recordMethodNames_[receiver].insert(method)`，声明时查重；`Scope` 的符号键保持裸名不动 | 重名检查不需要改符号键——改键会波及裸名 lookup/方法值/反射；独立表只增一处检查，风险最小。仍按 §3.2 先复核「同 receiver 重复方法当前行为」再落地 |
| **④** | L5/L6 | **搁置** | L5 需 `genMethodDecl` + 适配器 + 方法位签名三处同步；L6 需与 feature-06（函数值）一起评估。登记到对应 feature 的待办，不在缺陷批次做 |

### 裁定后的批次顺序

```
批 7（已定：B + K）
→ 批 8a：L4（只读探明，不改；发现缺口登记新缺陷）
→ 批 8b：L2（诊断，含收窄条件 + 探针）
→ 批 8c：L3（独立登记表 + 复核 + 两个验收用例）
→ 171 S2（单轨切换，改接口方法发射/调用形态）
→ 批 8d：L1（装箱，CodeGen 生成 desc；补 1/3/4 方法视图探针）
→ 验收：aura_tests / md5（L1 后重建，逐条说明）/ used 1..6 / test.aura md5
```

### 各裁定的实施要点（施工简报必含）

1. **L1-a**：
   - runtime 新增 `template <typename View> struct IfaceViewBox final : GcObject { View v; };`（只放模板，不写特化）；
   - **CodeGen 在接口视图/适配器生成处**为每个接口输出 `desc`（`GcPtrLayout`/`TypeDescriptor`：`offsetof(View, self)`，`self` 是视图**最后**字段，`DeclGen.cpp:316`）；
   - `erasedIsPtrCpp` 的判定旁加「接口视图」识别（数据源：接口视图 C++ 名集合，CodeGen 已有接口注册），走装箱/拆箱；
   - 探针补 1 方法 / 4 方法 / 空接口视图（空视图只有 `self`）。
2. **L2-b**：诊断文案 `ambiguous callable with 'Any' parameters; narrow the callable explicitly`；探针：`cond ? inc : inc2`（一个 origin 形参 `Any`）+ 单签名回归 `ct172_any_param_callable`。
3. **L3**：`duplicate method 'm' on type 'P'`；验收两例（同 receiver 报错、不同 receiver 合法）；施工前完成 §3.2 三项复核并记录。
4. **L5/L6**：在 `issues/features/` 或 feature-06 文档登记「待做」，注明触发条件（L5 三处同步 + 探针；L6 擦除层签名）。


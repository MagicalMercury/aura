---
type: review_report
kind: plan_review
plan_file: issues/features/feature-15-codegen-state-machine-refactor.md (§9)
reviewer:
  - f22-research
status:
  - changes_requested
severity:
  - major
review_date: 2026-12-09
tags:
  - plan_review
  - code_audit
  - dependency_check
  - CodeGen
  - GC
---

# 【GC 根表化 S5–S9】[ ] **Plan 审查报告：feature-15 §9 延伸段（GC 根表化与 CodeGen 根化机制收敛）**

> **一句话摘要**：帧级根表（Ref 槽）的设计骨架站得住、§9.3 的 97/129/479 三组数字**实测复现**（40 条断言漂到 41、路径写错两处）；但 **S5 自身的 `RootFrame` 帧归属/链头语义未定义（D7）**，加上差分 harness（D3）、开关粒度冲突（D5-2）、40 条断言表（D9）三处 S6 前置缺失，以及 **feature-22 的解阻点实际只需 S5（D6）**——裁决 `changes_requested`。

## 1. Search Agent 检索摘要（证据总览）

- **检索文件列表**（实际调取）：
  1. `issues/features/feature-15-codegen-state-machine-refactor.md`（§9 全文 172–297；S1 实施记录 300+）
  2. `scripts/f15_s9_review_brief.md`（派工单）
  3. `issues/format/Review_Format.md`
  4. `runtime/gc/handles.h`（116 行，Ref/Value 语义）
  5. `runtime/gc/gc.h`（780 行，`globalRoots_`/`threadRootLists_`/`stackRoots_`）
  6. `runtime/gc/mark_sweep.cpp` / `runtime/gc/compact.cpp`（根扫描/写回）
  7. `runtime/coro_snapshot.h`（212 行）/ `runtime/logical_stack.h`（151 行）
  8. `runtime/CMakeLists.txt` / `test/CMakeLists.txt`
  9. `scripts/f15_md5_baseline.ps1`（238 行，12 键样本池）
  10. `issues/bugs/bug-72-cross-thread-gcroot-capture-uaf.md`（status: fixed）
  11. `plan/feature-22-coroutine-fiber-context-draft.md`（§4.3 / B.3）
  12. `issues/features/feature-22-coroutine-fiber-context.md`（frontmatter `blocked_by`）
  13. `scripts/f22_codegen_rooting_findings.md`（§9.3 的取证来源）

- **§9.3 五组数字复核表**（口径均可复跑；`rg` = 项目内 grep）：

| # | §9.3 声称 | 实测（2026-12-09） | 口径与命令 |
| :--- | :--- | :--- | :--- |
| 1 | 根化发射模板 **97 处 / 18 文件** | **97 / 18 ✅** | 窄口径：`rg -n '"[^"]*(aura_rt::GcRootHandle|aura_rt::ViewRoot)' src/CodeGen` → 97 行、18 文件（「字符串字面量**同行**含类名」= 真正发射模板行）。宽口径对照：`rg -n 'GcRootHandle|ViewRoot' src/CodeGen --glob '*.cpp'` → **301**（含注释/类型名，Lead 线索成立，故 97 必为窄口径）。 |
| 2 | 生成变量名前缀 **23 类** | **不可机器复核**（人工归纳） | §9.3 列 23 个；仓库里没有「类」的判据/命令。可复核的只有「列出的 23 个名字是否都还在」：`rg -n '_u5err|_tk_|_bhx|_vr|_ah|_ch|_it|_fa_rh|_dsp_h|_match_rh|__gcroot_ret|_any_p_|_any_h_|_eh|_fh|_aer|__c_h|__ce_|_sp_this|_self_root|_this|_h\{hid\}|_raw' src/CodeGen`（命中存在，但「23」本身无法证伪）。 |
| 3 | 4 个名字集合 **129 处读写** | **129 ✅** | `rg -n 'gcRootVarNames_|gcRootTypes_|viewRootVarNames_|viewRootTypes_' src/CodeGen` → 129 行。 |
| 4 | 运行时根化设施 **479 行** | **479 ✅，但路径错** | `handles.h` 116 + `runtime/coro_snapshot.h` 212 + `runtime/logical_stack.h` 151 = 479。**§9.3 写的 `runtime/gc/coro_snapshot.h` / `runtime/gc/logical_stack.h` 不存在**：`runtime/gc/` 下只有 `gc.h`/`handles.h` 等（实测 glob），两个文件在 `runtime/` 根。 |
| 5 | 断言含 `GcRootHandle` 的测试 **40 条 / 12 文件** | **41 条 / 13 文件（漂移 +1）** | `rg -n 'EXPECT_(CONTAINS|NOT_CONTAINS)\([^)]*GcRootHandle' test` → 41 行、13 文件。多出的 1 条/1 文件：`test/codegen/test_codegen_f15_ctx_guard.cpp:350`（S1 新增的 ctx guard 测试）。 |

- **关键源码定位表**：

| 文件路径 | 定位行号区间 | 当前源码片段摘要 |
| :--- | :--- | :--- |
| `runtime/gc/handles.h` | L24-L50 | `GcRootHandle(T& ref)`：`ptr_(&ref)`、`ptr_ref_=用户变量地址`（Ref = 存变量地址，与 §9.5 假设一致）。 |
| `runtime/gc/mark_sweep.cpp` | L82-L98 | 根链扫描：`memcpy(&obj, node->ptr_ref_, …)` 后 `isGCAddress` 防御——**现有路径不是精确根**（§9.5 的「精确根 ⇒ 无需 isGCAddress」是新增语义）。 |
| `runtime/gc/compact.cpp` | L395-L423 | `updateAllReferences` 对 `threadRootLists_`/`globalRoots_` 写回；**跳过 `stackRoots_`**（:405-406）。 |
| `runtime/gc/gc.h` | L611-L612 | `std::vector<GcObject**> globalRoots_; std::mutex globalRoots_m_;`——**「单链 + 锁」已有先例**（D2 依据）。 |
| `runtime/coro_snapshot.h` | L40-L44 | `struct Snapshot { Frame frames[64]; depth; baseDepth; }`——**逻辑栈快照，与 GC 根无关**（D7 依据）。 |
| `plan/feature-22-coroutine-fiber-context-draft.md` | L291-L294 | 「若 feature-15 §9 的根表化已完成 … fiber 的寄存器根直接就是一个 `RootFrame`（8 个槽存 `&rbx`…）」——**只需 RootFrame 设施**（D6 依据）。 |
| `issues/bugs/bug-72-…md` | L1-L8 | `status: fixed`（跨线程根 UAF 已修）。 |

## 2. 源码映射审查（逐项比对 D1–D9）

| 维度 | 结论 | 详细备注 |
| :--- | :--- | :--- |
| **D1 Ref 槽语义等价** | ⚠️ **等价成立，但引入新约定** | `handles.h:25-27` 的 Ref 确为「存变量地址」；mark 读槽（`mark_sweep.cpp:90`）、update 写槽（`compact.cpp:400-402`）与 §9.5 的「mark 解引用入队 / update 写回」同构 ⇒ **语义严格等价**。但 D1-4：`GcRootHandle` 是 RAII（出块析构注销），槽是帧级 ⇒ §9.8-R1 自认「作用域结束发 `_rf.clear(k)`，**这是唯一新增的生成代码品类**」——而 §9.5 **没有给 clear 点的生成规则/漏发检测**。这与 §9.1 要消灭的「靠约定维持」同源：**新约定比名字集合小，但仍是约定**。 |
| **D2 两级链必要性** | ⚠️ **非语义必需** | bug-72 已 fixed（frontmatter `status: fixed`），两级链理由（R2）是「跨线程帧登记全局链、线程内帧登记线程链」= 减少锁争用；现状 `globalRoots_` 就是「单 vector + mutex」（`gc.h:611-612`）且已通过跨线程验证 ⇒ **单链+锁可满足语义**，两级链是优化项（P2）。另：§9.5 把「`RootFrame* parent`（帧遍历链）」与「跨线程登记链」写在同一个 struct 里，两者职责需分开澄清（P1）。 |
| **D3 差分 harness** | ❌ **缺口（P1，S6 前置）** | §9.2（:189-198）只给「同一程序旧/新两套产物行为一致」一句话，无 harness 设计。现有 `scripts/f15_md5_baseline.ps1` 是 **md5 比对**（12 键样本池 :60-71，含 H1–H7/H10，样本齐全），**不是行为比对**。GC 统计不稳定：`gc_stats_string`（`safepoint.cpp:491-506`）输出 `gc=… last=…`，其中 `last` 是耗时（抖动）——差分若比较整行 stdout 必假红。**必须给「比较字段白名单」**：用户 stdout（排除 `GC:` 前缀行）+ 退出码 + stderr 稳定诊断；**禁止**比较 `last=`（耗时），`gc=` 计数需在固定 `gc_force` 次数下才可比。 |
| **D4 验收可测性** | ⚠️ **一半可测** | 97→≤8：可测（同一窄口径命令）。129→0：可测（`rg -c 'gcRootVarNames_|…'` = 0）。**23→≤3：不可测**——「类」无机器判据（见 §1 表 #2）。**`handles.h` 116→≤40 是转移而非净减**：`root_frame.h` 是**新文件**，其行数未计入 §9.7 目标；应改为「`handles.h` + `root_frame.h` + `RootFrame` 相关新增总计」目标。**「不设产物行数目标」自洽**（§9.7 :271-272 明确「机制变少不是产物变短」）✅。 |
| **D5-1 S5 顺序** | ✅ **合理，建议加探针** | S5 只加 runtime + 单测、不接 CodeGen ⇒ 只能靠单测；顺序「先基础设施后消费端」合理。但纯单测无法验证「真实生成代码形态下槽地址稳定/GC 时机」，建议 S5 加一个**手写 C++ 最小消费探针**（注册 RootFrame → 触发 GC/compact → 校验槽更新）。 |
| **D5-2 开关粒度冲突** | ❌ **冲突成立（P1，S6 前置）** | §9.9（:287-290）「两套产物可差分」= **整程序**命令行开关；§9.6 S7（:261）「逐组切换 G1/G2/G5」= **组级**粒度。整程序开关下无法表达「G1 已切 / G2 未切」⇒ 必须定义二维：**命令行只控「是否启用根表」×「组级编译期常量控切哪几组」**；否则 S6/S7 不可独立提交。 |
| **D5-3 S7–S9 顺序** | ⚠️ **无依据文字** | §9.6 只列顺序（G1/G2/G5 → G4 → G3），未写依据与每组的验收判据。G3 最后删**合理**（删名字集合依赖前面全切完）。需补「每组切换判据」（P1）。 |
| **D6 feature-22 解阻点** | ✅ **可下调到 S5（关键结论）** | feature-22 草稿 :291-294 明写「若根表化已完成，三判据方案整体作废 —— fiber 的寄存器根直接就是一个 `RootFrame`（8 个槽存 `&rbx`…）」，:667 再次强调「Phase C 的 fiber 寄存器根 = 一个只有 8 个槽的 RootFrame」。**它只需要 S5 的 `RootFrame` 运行时设施（root_frame.h + GC 两阶段 + 帧登记）**，不需要 S6–S9 的 CodeGen 减法（那是 CodeGen 自身收敛，与 fiber 寄存器根无因果关系）。⇒ **建议把 `feature-22` frontmatter 的 `blocked_by` 注释从「S5–S9」下调为「S5」**。 |
| **D7 协程恢复/根表关系** | ❌ **重大遗漏（P0）** | §9 全文**未提** `coro_snapshot.h`/`logical_stack.h`。核实：两者是**逻辑栈**（`coro_snapshot.h:40-44` 的 `Snapshot = Frame[64]`），与 GC 根**无关**；但真正的问题是 §9.5 **没定义**：① `RootFrame` 的「链头」存哪（TLS？全局？）；② 帧的 insert/remove 时机（函数入口/出口？闭包 lambda？协程挂起时是否 remove？）；③ 协程**跨线程恢复**、fiber **迁移线程**时帧归属哪条链（§9.5 只说「跨线程帧登记全局链」，未给判据）。这直接决定 S5 的 API 形态，**不能留给 S6**。 |
| **D8 构建系统** | ✅ **无风险，但 R3 范围要修** | `runtime/gc/root_frame.h` 为纯头文件 ⇒ `runtime/CMakeLists.txt` 的 `GLOB_RECURSE *.h` 自动纳入（无需改 CMake）；`test/CMakeLists.txt` 的 `GLOB_RECURSE … CONFIGURE_DEPENDS` 自动纳入新单测 ✅。但 `handles.h` 若最终删：runtime 侧 `task.h:73-77`（promise 5 个 optional 句柄）、`thread_pool.h:91-117`（`GroupErrorSlot` 5 个 Global）、`iterator.h`/`mutex.h`/`string.cpp` 等均依赖，**R3 实际范围远大于「41 条测试断言」**（P1，见 §4）。 |
| **D9 40 条断言逐条表** | ❌ **不存在（P1，S6 前置）** | `rg -n '40 条|逐条表|逐条判断表' .` 只命中 §9 文本自身（`feature-15-…md:210/273/282`、`feature-22-draft:604/698`），**没有任何逐条表文件**。§9.7/R3 要求「先出表」⇒ 它是 S6 的前置交付物，评审要求补齐（或至少给生成方法：按 §1 表 #5 的命令导出 41 条 + 逐条标注「锁实现形态/锁语义」）。 |

## 3. 全链路风险分析（End-to-End）

- **构建系统（CMake）**：✅ 无风险。`root_frame.h` 纯头文件走现有 GLOB；单测走 `CONFIGURE_DEPENDS` 自动纳入（`test/CMakeLists.txt:65-70`）。
- **Runtime 兼容性**：⚠️ **需同步修改**。§9.5 的「精确根 ⇒ 无需 `isGCAddress` 防御」与现状 `scanRootsOnly` 的防御（`mark_sweep.cpp:82-98`）是**两套语义**；若 `RootFrame` 与旧根链并存（S6 开关期），**mark/update 必须同时遍历两套**，且旧路径仍要 `isGCAddress`——§9 未写「并存期的扫描顺序与防御边界」。
- **测试覆盖**：❌ **差分 harness 缺失**（D3）；且现有 12 键样本池**不含 spawn/sync 形态**（§9.8-R4 自认「p0/pA1.cpp 不存在」）⇒ S6 差分前必须先补样本（`scripts/_f15_hazards/H1–H7` 是 S1 的 ctor/接口默认方法用例，不是 spawn/sync）。
- **异常与回退**：✅ 开关式并存（§9.9）方向正确；但回退粒度受 D5-2 冲突限制（整程序 vs 逐组）。
- **文档错误清单**（单独列出）：
  1. **路径错误**：§9.3（:209）`runtime/gc/coro_snapshot.h` / `runtime/gc/logical_stack.h` → 实际 `runtime/coro_snapshot.h` / `runtime/logical_stack.h`。
  2. **数字漂移**：§9.3（:210）「40 条 / 12 文件」→ 实测 **41 条 / 13 文件**（新增 `test_codegen_f15_ctx_guard.cpp:350`）。
  3. **口径未写**：§9.3 的「97 处」未注明窄口径，宽口径 301 会被误读；建议补「窄口径命令」。
  4. **状态漂移**：§9 末尾（:294-298）仍写「**待评审**——审查通过后 S1 可先行派发」，但 S1 已实施（:300 起有「S1 实施记录」）⇒ 该段应更新为「S1 已完成，§9 待评审」。
  5. **§9.2 与 §9.6 自相矛盾**：§9.2（:191-194）把 **S5–S9** 一律划为「差分测试」；§9.6 的 S5 判据（:258）却写「不接入 CodeGen 时零行为变化（**全量单测 + md5 不变**）」。S5 不接 CodeGen、产物不变 ⇒ md5 适用；§9.2 的「S5 起」应改为「**S6 起**」。

## 4. 已知限制评估

- **R1（块作用域 clear）**：⚠️ 对策可执行但**不充分**——「唯一新增生成代码品类」必须配「clear 点生成规则 + 漏发检测」（如：每个块作用域必须有配对的 clear；用单测/产物断言查 `clear` 数 vs 槽数）。否则重演「靠约定维持」的病（P1）。
- **R2（Global/跨线程）**：⚠️ 两级链非必需（D2）；且「哪些帧跨线程」的判据 §9 未给（P1）。
- **R3（41 条断言）**：❌ 表不存在（D9）；且范围漏了 runtime 侧 `handles.h` 的使用者（D8）。
- **R4（密度不可实测）**：✅ 已自认；对策「S6 第一步补生成样本」正确，但应提前到 **S5 之后的 B-0**（§9.8-R4 :283）。
- **R5（`_tasks` 已退役）**：✅ 不触碰，成立。
- **R6（ViewRoot 语义）**：⚠️ 「一个槽存父对象指针」可满足「父对象不被回收」，但**视图值本身**（`{fnPtr, self}`）的 `.get()` 重建语义在根表下如何保持，§9 未写（P2）。
- **§9 未列的候选风险**（本评审补充）：
  1. `RootFrame` 自身的内存与生命周期：`RootFrame _rf` 在**协程帧（堆）**里 ⇒ 挂起不释放 ✅；但在**普通函数栈**里 ⇒ 帧深时占用（24B/帧 + 槽），且 `parent` 链维护成本未评估（P2）。
  2. **fiber 迁移线程**时 `RootFrame` 的登记链迁移（D7-3）——与 feature-22 直接相关（P0）。
  3. **`globalRoots_` 与 `RootFrame` 并存期**的去重/顺序（同一对象可能被两套根同时引用，mark 需幂等——`markRootEnqueue` 有 tryMark 守卫，但 update 写回可能双写，需确认幂等）（P2）。

## 5. 最终裁决（Final Verdict）

- [ ] **通过（Approve）**
- [x] **需修改（Changes Requested）** — 设计骨架成立，但 S5 自身有一个设计缺口（D7），S6 前置有三处缺失（D3/D5-2/D9），另有数字/路径/状态漂移。具体修改点按优先级：

**P0（阻塞 S5 开工 / 必须改）**
1. **§9.5（:220-253）补「`RootFrame` 帧归属与链头语义」**：明确 ①链头存哪（TLS/全局/参数）；②帧 insert/remove 时机（入口/出口/协程挂起是否 remove）；③协程跨线程恢复与 fiber 迁移线程时的帧归属（这条同时服务 feature-22 的 fiber 寄存器根）。没有这三条，S5 的 API 无法定稿。
2. **feature-22 frontmatter（`issues/features/feature-22-coroutine-fiber-context.md:17-18`）解阻点下调**：`blocked_by` 注释从「S5–S9」改为「**S5**」（依据：草稿 :291-294/:667 只需要 `RootFrame` 设施；S6–S9 是 CodeGen 减法，非 fiber 前置）。

**P1（阻塞 S6，S5 可并行补）**
3. **§9.2（:191-194）补差分 harness 设计 + 比较字段白名单**（D3）：两套产物 → 编译运行 → 比较「用户 stdout（排除 `GC:` 行）+ 退出码 + 稳定 stderr」；明确 `last=` 不可比、`gc=` 计数需固定 `gc_force` 次数。复用 `scripts/f15_md5_baseline.ps1` 的 12 键样本池，并补 spawn/sync 样本。
4. **§9.6（:255-263）+ §9.9（:287-290）澄清开关粒度**（D5-2）：命令行 `--use-frame-roots` = 整程序；S7 的「逐组」= 编译期组级常量（G1/G2/G5/G4/G3），两者是二维，不能互相替代。
5. **§9.7/R3（:273/:282）补「41 条断言逐条表」**（D9）：把 §1 表 #5 的命令导出 41 条，逐条标注「锁实现形态 / 锁语义」；同时把 runtime 侧 `handles.h` 使用者（task.h/thread_pool.h/iterator.h 等）纳入 R3 范围（D8）。
6. **§9.2 口径修正**（文档错误 #5）：把「S5–S9 用差分」改为「**S6–S9** 用差分；S5 仍用 md5」。
7. **§9.7（:270）handles.h 行数目标改为合计口径**：`handles.h + root_frame.h + RootFrame 相关新增` 总行数目标，避免「转移式净减」。
8. **§9.5 补 `_rf.clear(k)` 的生成规则 + 漏发检测**（D1-4/R1）：clear 点与块作用域配对、每帧槽数 vs clear 数的可测断言。

**P2（建议，不阻塞）**
9. 两级链降级为「S5 可选优化」：先单链+锁（复用 `globalRoots_` 模式），给出「何时必须两级」的性能判据（D2）。
10. S5 增加手写 C++ 最小消费探针（注册 RootFrame → GC/compact → 校验槽更新）（D5-1）。
11. 文档错误清单 #1–#4（路径/40→41/窄口径/状态段）一并修正（不阻塞设计，但影响 plan 可信度）。

---

**审查执行日期**：`2026-12-09`

**执行 Agent/审查人**：`f22-research（只读评审）`

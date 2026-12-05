---
type: bug_report
module: CodeGen
sub_module: genMainEntry（DeclFun.cpp:657-667）/ CoroDecide（CoroDecide.cpp:183-209）
status:
  - fixed
severity:
  - medium
discover_date: 2026-08-30
related_issues:
  - "[[bug-16-main-no-async]]"
tags:
  - main
  - coroutine
  - iosync
  - channel
  - silent-drop
---

# 【#io.sync + 协程 main 静默丢弃】`#io.sync=true` + main 含 channel / 协程调用 → main 判协程 → genMainEntry ioSync_ 分支直接调用丢弃 task → 协程体静默不执行
[x] **主标题：ioSync_ 分支假设 aura_main 返回 void，但 CoroDecide 对 channel / 协程传播不豁免 ioSync_ → 协程形态 task 被直接调用丢弃（懒启动协程体静默不执行）**

> **一句话摘要**：`#io.sync=true` 下 main 若含 channel send/receive 或调用协程函数/方法（CoroDecide isSuspending 对这些路径**不豁免 ioSync_**，L183-209），main 仍判协程 → funSignature（DeclFun.cpp:228/275）生成 `task<void>` → 但 genMainEntry ioSync_ 分支（DeclFun.cpp:668-671）按「aura_main 返回 void」假设直接 `::aura_main(io); return 0;` → task 懒启动协程体**静默不执行**（无任何报错/警告）。

## 1. 调研背景与发现
- **发现时间**：2026-08-30（修复 bug-16 时由审查报告附注③指出；review-bug-16 §3「异常与回退」附注 1）。
- **触发场景**：`#io.sync = true` + `fun main(io: Io) { let ch: channel<int> = channel(10); ch.send(42); ... }`（或 main 调协程函数/协程方法）。
- **影响范围**：`#io.sync=true` 且 main 含 channel 操作 / 协程函数调用 / 协程方法调用的形态——main 判协程（task\<void\>）但入口按 void 直接调用，协程体静默不执行（数据竞争/逻辑错误无提示）。

## 2. 根因分析（Root Cause Analysis）
> **关键链条**：CoroDecide isSuspending 中 channel send/receive（CoroDecide.cpp:184-190）与协程函数传播（CallExpr :207-210）/ 协程方法传播（:196-204）**不豁免 ioSync_**（io 异步方法 :176-177 才豁免）→ `#io.sync=true` + main 含 channel/协程调用时 decideCoro 判 Coroutine；funSignature（DeclFun.cpp:228 coroutineFunctions_.count + :275）生成 `task<void>`；genMainEntry（DeclFun.cpp:667-668）ioSync_ 优先 → `::aura_main(io); return 0;` 丢弃 task → 懒启动协程体未 co_await 静默不执行。

### 2.1 代码路径追踪
- **Parser 端**：不涉及。
- **Sema 主根因**：不涉及（`#io.sync` 是 CodeGen 配置，ioSync_=true 在 SemAnalyzer.cpp:82 从配置设置）。
- **CodeGen 相关路径**：
  - `src\CodeGen\CoroDecide.cpp:170-213`（isSuspending：:176-177 io 异步方法豁免 ioSync_；:184-190 channel send/receive 不豁免；:196-210 协程函数/方法传播不豁免）。
  - `src\CodeGen\DeclFun.cpp:226-303`（funSignature :228 协程查表 / :275 task\<retType\> 分派）。
  - `src\CodeGen\DeclFun.cpp:649-680`（genMainEntry :668 `if (ioSync_ || !mainIsCoro)`——ioSync_ 分支假设 aura_main 返回 void）。

### 2.2 关键逻辑细节
- **ioSync_ 语义边界**：ioSync_ 的本意是「io 异步方法走 `_sync` 版本、无挂起点」，但 channel 与协程传播路径未同步豁免——ioSync_ 分支对「仍判协程的 main」假设失效。
- **现状是静默错误而非坏 C++**：`task<void>` 对象构造后立即析构（无 co_await）——task 默认懒启动，协程体从未执行，无 g++ 报错、无运行时提示，比 bug-16 的坏 C++ 更隐蔽。
- **与 bug-16 的关系**：bug-16 修复（ioSync_ || !mainIsCoro）保持 ioSync_ 优先、不改变该分支行为（无回归），仅在本条目登记该现存隐患；实施时已在 genMainEntry 伪代码处加注释说明两分支假设差异。

## 3. 影响范围（Scope）
- **结论**：`#io.sync=true` + main 含 channel send/receive / 协程函数调用 / 协程方法调用 → 协程体静默不执行。
- **不受影响路径**：`#io.sync=false`（走异步分支 run_event_loop 正常）；`#io.sync=true` + main 无 channel/协程调用（非协程 → 直接调用合法）；`#io.sync=true` + main 仅含 io 异步方法（ioSync_ 豁免 → 非协程 → 直接调用 + `_sync` 版本，正确）。

## 4. 实测复现矩阵（Validation Matrix）

| 测试文件 | 测试场景描述 | 预期结果（修复后） | 当前实际结果（修复前） | 状态/备注 |
| :--- | :--- | :--- | :--- | :--- |
| `#io.sync=true` + main 含 channel send | 同步配置 + channel 操作 | 执行或显式报错/警告 | ❌ 静默不执行 | 本条目（待建 repro） |
| `#io.sync=true` + main 调协程函数 | 同步配置 + 协程函数调用 | 同上 | ❌ 静默不执行 | 同源 |
| `control_io_sync_cfg.aura`（#io.sync + println） | 同步配置 + io 异步方法 | sync cfg ran | ✅ 编译运行 | 对照组（ioSync_ 豁免生效） |

## 5. 修复方案（Fix Plan）
- **修复方向**（待审查定稿，两种候选）：
  1. **处理**：genMainEntry ioSync_ 分支对 `mainIsCoro` 也走 run_event_loop（`if (!mainIsCoro)` 改为仅非协程直接调用，ioSync_ 下协程 main 也 run_event_loop）——但需评估 ioSync_ 语义下事件循环与 `_sync` 方法混用的一致性。
  2. **报错/警告**：ioSync_ + main 判协程时在 CodeGen 报错（如 "entry 'main' cannot be a coroutine under #io.sync=true"）或降级警告——明确拒绝该形态，避免静默。
- **决策点**：候选 1 需确认「#io.sync=true 是否允许 main 协程化」（若 ioSync_ 语义是「全同步」，协程 main 本身就是矛盾配置 → 候选 2 更稳）。
- **实施注意**：若改 genMainEntry，需同步在 funSignature / CoroDecide 评估 ioSync_ 与协程判定的整体一致性。

## 6. 回归验证清单（Regression Checklist）
- [ ] `control_io_sync_cfg.aura` 保持 ✅（不误伤）
- [ ] 新增 repro 形态：修复后不再静默（执行或显式报错）
- [ ] bug-16 各形态（repro_*/control_*）不受影响

## 7. 附加资源与产物
- **复现目录**：`example\used\leakcheck\_repro\main_no_async\`（待补 `repro_iosync_coro_channel.aura` 等）
- **留存产物**：无

## 8. 修复记录（B6，2026-12-05，基线 `489d2da`）

### 8.1 复现（先复现后修）

| 形态 | 手段 | 修复前实测 |
| :-- | :-- | :-- |
| 语法形态 | `.tmpout/b6/repro_bug36.aura`（`#io.sync = true` + channel） | **已不可构造**：feature-21 Phase 1 移除该指令，Parser 直接报 `config directives were removed; use '#io{ sync = ... }' metadata instead`（`DeclParser.cpp:326-329`） |
| 配置形态 | `CodeGenConfig.ioSync = true`（public 字段，`CodeGen.h:82`）+ 单测 `CodeGenB6.IoSyncCoroMainTaskIsDriven` | **红**：`unit.header` 有 `task<void> aura_main`，`unit.footer` 却无 `run_event_loop` ⇒ task 被直接调用丢弃 |
| 运行时 | 临时让 `CodeGenConfig::setConfig` 返回 `ioSync=true`（**仅为验证，验后已还原并重建**，提交内容不含） | **修复前跑 `.tmpout/b6/bug36_run.aura`：rc=0 且零输出**（协程体静默不执行）；**修复后输出 `bug36-main-start` / `bug36-main-got 42`** |

> 注：`#io.sync` 已删 ⇒ `ioSync_` 当前恒 false（`SemAnalyzer.h:53-54`；`ioSync_` 全仓无赋值点），
> `genMainEntry` 的 ioSync_ 分支实为**死代码**；但 `CoroDecide` 对 channel / 协程传播
> 不豁免 `ioSync_`，一旦 Phase 5+ 的 `#io{ sync = true }` 重新接线，本缺陷立即复活。

### 8.2 根因（复核）

`DeclFun.cpp` 的 `genMainEntry` 原以 `if (ioSync_ || !mainIsCoro)` 分派：ioSync_ 为真时
假设 `aura_main` 返回 void 直接调用；而 `CoroDecide.cpp:196-201`（channel send/receive）
与 `:203-225`（协程函数/方法传播）**不豁免 ioSync_** ⇒ main 仍判协程、`funSignature`
生成 `task<void>` ⇒ 直接调用即丢弃 task（懒启动协程体静默不执行）。

### 8.3 修法（选 b，弃 a）

- **采用 b**：`genMainEntry` 判据改为 `if (!mainIsCoro)`；协程 main 一律
  `auto t = ::aura_main(io); aura_rt::run_event_loop(t);`（与 ioSync_ 无关）。
- **弃 a**（`isSuspending` 在 ioSync_ 下对 channel / 协程传播豁免）：异步
  `channel<T>` 的 send/receive **没有同步版本**（`builtins/channel.aurai:19-21` 全是
  异步桥接），协程函数调用也必须 `co_await` ⇒ 豁免后会在非协程 main 里生成
  `co_await` ⇒ 坏 C++（与 bug-84 的 sync 侧同类失败）。

### 8.4 验证

| 项 | 结果 |
| :-- | :-- |
| 新增单测 5 条（`test/codegen/test_codegen_b6.cpp`，含本缺陷 3 条） | 全绿 |
| `CodeGenB6.IoSyncCoroMainTaskIsDriven` | 修复前红（复现）→ 修复后绿 |
| `CodeGenB6.IoSyncPlainMainStaysDirectCall`（对照） | 绿：ioSync + 纯 `println` 仍直接调用、无 `run_event_loop` |
| `CodeGenB6.NonIoSyncCoroMainStaysDriven`（基线） | 绿 |
| 运行时探针（临时强制 ioSync） | 修复前零输出 → 修复后 `bug36-main-start` / `bug36-main-got 42` |
| 全量 | **1941 / 1941 / 0 failed**（1936 + 5 新增） |
| `example` / `used/1..6` / `example/test.aura` md5 | rc=0 / 全 0/0 / 未变 |

### 8.5 遗留

- `#io{ sync = true }` 元数据（Phase 5+）尚未接线 ⇒ 本修复当前**无语法入口**，
  但单测已把入口行为锁定（配置一开即验证）。

---
**当前状态**：`2026-12-05` **已修复**（B6）；`feature-21 Phase 5+` 重新接线 `#io{ sync = true }` 时按 §8.4 复跑。

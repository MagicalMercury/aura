# feature-15 §9 延伸段（S5–S9）：GC 根表化详细实现方案

### 4.1 标题与元数据

 
| 项 | 内容 |
| :--- | :--- |
| **Plan 标题** | feature-15 §9 延伸段：GC 根表化与 CodeGen 根化机制收敛（S5–S9） |
| **作者/Agent** | `f22-research`（只读取证 + 方案写作） |
| **日期** | 2026-12-09 |
| **状态** | 待审查（审查通过后写入 `change.md` 再实施） |
| **涉及模块** | `runtime/gc/`（新增 `root_frame.h`、改 `gc.h`/`roots.cpp`/`mark_sweep.cpp`/`compact.cpp`）、`src/CodeGen/`（发射侧）、`test/rt/`（单测）、`scripts/`（差分 harness）、`src/main.cpp`（CLI 开关） |
| **前置** | feature-15 S1–S4 已完成（当前代码为「终态 A」：`FunctionGenContext` 参数式、`ClosureProps` 随表达式返回）；评审报告 `issues/review/review-feature-15-s9-gc-root-frame.md`（changes_requested） |
| **评审缺口闭合对照** | P0-1（§4.4.0）、P0-2（§4.4.6）、P1-3（§4.4.2.4 + §4.7.3）、P1-4（§4.4.2.1）、P1-5（§4.7.4）、P1-6（§4.4.2.2）、P1-7（§4.8.0）、P1-8（§4.4.5.3）、P2（§4.4.3/§4.4.7） |

### 4.2 目标

把 CodeGen 现在「每个 GC 变量一个 `GcRootHandle` 链表节点 + 名字集合驱动 `.get()`」的根化方式，改为「**每帧一个 `RootFrame`（槽数组，槽里存变量地址）+ 变量访问语法不变**」，并用「旧/新双轨 + 逐组切换 + 差分测试」保证行为等价；最终删除 `handles.h` 主体与 4 个名字集合（129 处）。S5 单独完成即可解除 feature-22（fiber）的硬前置。

### 4.3 现状摘要（经取证）

#### 4.3.1 当前代码状态（S1–S4 已落地，本文所有行号取自 2026-12-09 实读）

- **S3 已被实施为「终态 A」**：不存在 `FunctionBodyCtx`/`FunctionCtxGuard`（`rg -n 'FunctionBodyCtx|FunctionCtxGuard' src/CodeGen` → **0 命中**）；取而代之的是 `FunctionGenContext`（`src/CodeGen/CodeGen.h:437-476`）与**显式 `FunctionGenContext& c` 参数**（`genBlock` :862、`genStmt` :874、`genReturnStmt` :877、`genExpr` :912）。
- **S2 已落地**：`ClosureProps`/`ClosureExprResult`（`CodeGen.h:400-411`），闭包属性随表达式返回；`lastClosure*` 成员已删除（`rg -n 'lastClosure' src/CodeGen` → **0 命中**）。
- `FunctionGenContext` 含 11 个字段：`isCoroutine`、`ret`（5 项：`cppType`/`variantCppTypes`/`hasNoneVariant`/`elem`/`coroTaskRetCpp`）、`futureVars`/`futureAliasOf`、`receiverName`/`receiverCppType`/`methodThisHandle`、`tParams`、3 个控制标志（`suppressSyncDriveCoroCall`/`inSyncThreadBlock`/`insideSyncBlock`）（`CodeGen.h:437-476`）。

#### 4.3.2 Analysis Report checkpoint 清单（本 plan 依赖的、已实证的事实）

| # | checkpoint | 证据（文件:行） | 结论 |
| :--- | :--- | :--- | :--- |
| A1 | `GcRootHandle` Ref 模式存什么 | `runtime/gc/handles.h:25-29` | `ptr_(&ref)`、`ptr_ref_ = (GcObject**)ptr_` ⇒ **存变量地址**，与 §9.5 假设一致 |
| A2 | Ref 句柄的注册/注销 | `handles.h:28`（注册）、`:44-50`（析构注销） | 线程局部侵入链（`registerRootThreadLocal`）；RAII 出块注销 |
| A3 | 线程根链存储 | `runtime/gc/roots.cpp:31`（`tl_roots_`）、`:33-43`（头插）、`:45-52`（摘除）、`:67-100`（懒建表 + 全局登记） | 每线程一个 `ThreadRootList`，`threadRootLists_`（`gc.h:561-562`）全局登记 |
| A4 | 全局根存储 | `gc.cpp`/`roots.cpp:145-156`、`gc.h:611-612` | `std::vector<GcObject**> globalRoots_` + `std::mutex` = **「单链+锁」先例** |
| A5 | mark 阶段根扫描 | `runtime/gc/mark_sweep.cpp:71`（函数）、`:82-98`（线程根链）、`:103-125`（stackRoots_）、`:128-140`（globalRoots_）、`:145-150`（记忆集）、`:153-160`（oldObjects_）、`:171-174`（oomError_） | 五类根 + 防御 `isGCAddress` |
| A6 | update 阶段根修正 | `runtime/gc/compact.cpp:386`（函数）、`:393-404`（线程根链）、`:405-406`（**跳过 stackRoots_**）、`:408-423`（globalRoots_）、`:425-441`（对象字段） | 三链写回；`stackRoots_` 不修正 |
| A7 | `isGCAddress` | `compact.cpp:756` | 页区间 + LOS 判定，不解引用 |
| A8 | 协程帧在堆上 | `runtime/task.h:166-175`（`operator new`/`delete`，`noteCoroutineFrameImpl`） | 协程帧内对象的地址在挂起期间稳定 |
| A9 | 逻辑栈与 GC 根无关 | `runtime/coro_snapshot.h:40-44`（`Snapshot{ Frame frames[64]; depth; baseDepth; }`）、`runtime/logical_stack.h:46-52`（`Frame{symbolIdx,line}`） | **是错误回溯的影子栈，不是 GC 根**；`Snapshot` 只拷 `Frame` 数组 |
| A10 | 函数体入口（4 个 + 闭包体） | `DeclFun.cpp:65`（genFunDecl）、`:454`（genMethodDecl）、`:896`（genConstructor）、`DeclGen.cpp:305-369`（接口默认方法）、`ExprClosure.cpp:540`（genFunExpr） | 5 类「函数体」生成入口 |
| A11 | 根化发射模板 | **窄口径**：`rg -n '"[^"]*(aura_rt::GcRootHandle\|aura_rt::ViewRoot)' src/CodeGen` → **97 行 / 18 文件**；**宽口径**：`rg -n 'aura_rt::GcRootHandle\|aura_rt::ViewRoot' src/CodeGen` → **108 行** | 窄口径 = 只算「生成字符串里的类名」（真正发射点）；宽口径 = 含声明/注释/其他引用。逐点表与 G 组统计一律以窄口径为准 |
| A12 | 名字集合读写 | `rg -n 'gcRootVarNames_|gcRootTypes_|viewRootVarNames_|viewRootTypes_' src/CodeGen` → **129 行** | 与 §9.3 一致 |
| A13 | 运行时设施行数 | `handles.h` 116 + `runtime/coro_snapshot.h` 212 + `runtime/logical_stack.h` 151 = **479** | 路径以本行为准（§9.3 的 `runtime/gc/` 前缀是错的） |
| A14 | 断言含 `GcRootHandle` | `rg -n 'EXPECT_(CONTAINS|NOT_CONTAINS)\([^)]*GcRootHandle' test` → **41 行 / 13 文件** | §9.3 的 40/12 已漂移（新增 `test_codegen_f15_ctx_guard.cpp:350`） |
| A15 | 差分 harness 现状 | `scripts/f15_md5_baseline.ps1:59-72`（12 键样本）、`:157-187`（`-Save`）、`:189-238`（比对） | **只有 md5 比对**，无行为差分 |
| A16 | GC 统计输出 | `runtime/gc/safepoint.cpp:491-506`（`GC: alloc=… gc=… last=…`） | `last=` 是耗时 ⇒ 不可比；`gc=` 是计数 |
| A17 | 构建自动收源 | `runtime/CMakeLists.txt:61-69`（GLOB_RECURSE `*.cpp`/`*.h`）、`test/CMakeLists.txt:53-70`（同款） | 新增头文件/单测**无需改 CMake** |
| A18 | CLI 接入点 | `src/main.cpp:61-77`（选项解析）、`:280-297`（单文件 `cfg` + `generate`）、`:697-705`（多文件） | 新开关加在 `runMain` 的选项解析与 `CodeGenConfig` |

#### 4.3.3 97 处发射点按 §9.6 的 G 组归类

> 口径：`rg -n '"[^"]*(aura_rt::GcRootHandle|aura_rt::ViewRoot)' src/CodeGen` 的 97 行（A11）。下表只列**代表行**，完整 97 行以该命令输出为准。

| G 组（§9.6） | 语义 | 代表发射点（文件:行） | 估算处数 |
| :--- | :--- | :--- | ---: |
| **G1** 形参/接收者 | 函数/方法/ctor 形参、`_this`、ctor `self`、`_self_root` | `DeclFun.cpp:221/224/229/826/839/842/847/945/965/968/973`、`DeclGen.cpp:335` | 12 |
| **G2** 表达式临时根 | `_h{hid}_{i}`、`_eh`/`_fh`/`_aer`、`_raw`、`_fa_rh`、`_dsp_h`、`_match_rh`、`_bhx`/`_vr`、`_ah`、`_ch`、`_it`、`_any_h_`、`_any_p_`、`__gcroot_ret` | `ExprClosure.cpp:100/106/136/205`、`ExprBinary.cpp:222`、`ExprAccess.cpp:74/187`、`ExprCall.cpp:549`、`ExprGen.cpp:661/686/692/738/750/760/1034/1041`、`StmtControl.cpp:128/142/152/181/258/260/431/443/491`、`StmtMatch.cpp:90/212/229/256/264`、`StmtLet.cpp:87/96/103/278/305/315/804/824/830/844/1037`、`UnionBoxing.cpp:154/209/229/495/510` | 46 |
| **G5** `_u5err`/`_tk_hold` 5 槽 | sync 错误收集器、try 捕获 | `StmtSync.cpp:60-64`、`StmtTry.cpp:47-51` | 10 |
| **G4** 跨线程 Global | `_sp_this`/`_sp_this_f`、`crossThreadCaptureItem`/`GlobalArg`、`_r`（锁） | `StmtSpawn.cpp:57/144/242/299/400/549/624/652/765/769/782/786`、`StmtSync.cpp:286/441/463` | 15 |
| **保留（非帧根）** | enum 变体静态根（进程级单例） | `DeclEnum.cpp:327/331` | 2 |
| 其余（闭包包装类/`__c_h`/`__ce_`） | 闭包对象与 CallableErased 的根化 | `ExprClosureCallableObj.cpp:272/277/455`、`ExprClosureArgs.cpp:155/160/165/243/332/486/503`、`ExprClosureOldPath.cpp:309/501` | 10 |

> **口径说明（P1-5 已统一）**：本表各组列为**去重后**的发射点数，合计 12+46+10+15+2+10 = **95**；A11 命令的 **97 是原始命中行数**（同一个根化点常拆成 `_raw` + 句柄两行源码，故行数 ≥ 点数，差 2 即此类成对声明）。
> **G2 = 46**：`ExprClosure.cpp:100/106` 等多处成对声明在 `rg` 输出里各占一行，逐点去重后 46 行（逐点表见 §4.4.3，其中 **C 类 ViewRoot 8 行本轮保留**、A+B 共 38 行做帧根化、D 类 enum 静态根 2 行不在表）。§4.3.3 与 §4.4.3 的 G2 数字自此统一为 46，不再出现 50。

#### 4.3.4 现状痛点（§9.4 两因 + 本次新增）

1. **粒度错位**：根化单元 = 变量（`GcRootHandleBase` 24B + 值 8B + mode），生命周期 = 帧 ⇒ 每变量一次链表插入/摘除（`roots.cpp:33-52`）。
2. **名字驱动**：`genIdentifier` 必须知道「谁是根」才能输出 `.get()`（`ExprGen.cpp:392-399` 一带的判定；129 处读写）。
3. **S1–S4 后的新事实**：状态已参数化（`FunctionGenContext& c`），所以**根表信息可以天然放进 `FunctionGenContext`/生成参数**，不需要再引入全局成员（这降低了 S5–S9 的实现风险）。

### 4.4 提议变更

#### 4.4.0 P0-1（核心）：`RootFrame` 的帧归属与链头语义

> 这是评审 D7 要求的「具体设计，不是待定」。结论先行：**帧登记到 GcHeap 的全局侵入链（单链 + mutex），不用 TLS 链、不用两级链、不需要迁移 API。**

##### 4.4.0.1 链头存哪：`GcHeap` 成员（全局单链）

**决策**：`GcHeap` 新增私有成员 `RootFrame* frameRootsHead_` + `std::mutex frameRootsM_`（与现有 `globalRoots_` 同构，`gc.h:611-612`）。

**理由**（逐条对照备选）：

| 方案 | 优点 | 致命问题 | 结论 |
| :--- | :--- | :--- | :--- |
| **A. 全局单链 + mutex（选定）** | 协程挂起/恢复、跨线程、fiber 迁移**全部无需特殊处理**；与 `globalRoots_` 同构，已有先例 | 每帧一次 mutex（vs 旧路径每变量一次无锁链表） | ✅ 采用 |
| B. TLS 链 `thread_local RootFrame* top` + 每线程 head 登记 | 帧 push/pop 无锁 | 协程**跨线程恢复**时帧仍挂在旧线程链上 ⇒ GC 若按线程扫，会漏掉「已迁移线程」的帧；需要 `migrateTo()`，而迁移点分散（`task.cpp:115` 恢复、fiber 切换）⇒ 易漏 | ❌ 否决 |
| C. 复用 `threadRootLists_`（把帧塞进线程根链） | 复用现有遍历 | `ThreadRootList` 节点类型是 `GcRootHandleBase`（`gc.h` 前向声明），`RootFrame` 布局不同，会破坏 `scanRootsOnly` 的节点契约 | ❌ 否决 |
| D. 两级链（§9.5 原文） | 减少锁争用（理论） | 语义与 A 等价，但多一套「线程链/全局链」归属判定；fiber 迁移时仍需判链 | ❌ 暂不采用（P2 可作优化） |

**为什么「全局链」对协程/ fiber 是安全的**：GC 的根扫描发生在 **STW 停靠窗口**（`safepoint.cpp` 的停靠协议；`mark_sweep.cpp:82-98` 注释「STW 期间链表稳定」），全局链在停靠时不会被 mutator 改；并发标记（`startConcurrentGc`）的根扫描也在停靠窗口内完成（`safepoint.cpp:545-548`）。因此**帧登记到哪里都不影响「STW 时能否扫到」**——只要帧对象在内存中存活。而协程帧/ fiber 栈上的 `RootFrame` 对象在挂起期间**必然存活**（A8：协程帧堆分配；fiber 栈由 fiber 自管，切换不释放）。

##### 4.4.0.2 帧 insert/remove 时机

**规则**（所有生成代码统一，无例外）：

| 场景 | insert | remove | 依据 |
| :--- | :--- | :--- | :--- |
| 普通函数 / 方法 / ctor / 接口默认方法 | `RootFrame _rf` 构造（函数体首行附近，早于任何根化声明） | `RootFrame` 析构（函数返回/异常展开） | RAII，与 `GcRootHandle` 的「出块注销」同语义 |
| 闭包 lambda 体（`genFunExprCallableObj`/`genGcUClosure` 生成的 `__invoke`/`operator()`） | **各自**构造一个 `RootFrame`（不共享外层帧） | 闭包体返回时析构 | 闭包体可能在**另一线程**（spawn/sync thread）执行，共享外层帧会跨线程悬挂 |
| 协程体（`task` 的协程帧） | 协程体首次进入时构造（即 `RootFrame` 是协程帧内的局部对象） | 协程帧销毁（`task::~task` / detach 泄漏时同生命周期） | **挂起时不 remove**：帧对象在堆上仍存活，槽仍有效；若 remove 则挂起期间 GC 看不到这些根 ⇒ 漏标 |
| 协程恢复 | **不重新 insert** | — | 帧从未 remove；全局链对 GC 恒可见 |
| fiber 切换/迁移线程 | **不 migrate** | — | 全局链与线程无关；fiber 栈上的 `RootFrame` 对象随 fiber 存活 |

**为什么协程挂起时不 remove（正面依据）**：`task<T>::promise_type::operator new` 把协程帧放在 C++ 堆（`task.h:166-175`），`initial_suspend = suspend_always`（`task.h:106`），挂起 = 帧仍驻留堆；帧内的局部对象（含 `RootFrame`）**不析构**。此时变量仍被程序引用（恢复后要用），若不扫描这些根，恢复后第一次 GC 就可能回收它们 ⇒ 必然漏标。所以「挂起 = 移出」这条只适用于**逻辑栈快照**（`coro_snapshot.h:89-94` 的覆盖式恢复），**不适用于 GC 根帧**。

**与 `coro_snapshot.h` / `LogicalStack` 的关系（结论）**：**互不感知，本 plan 不改这两个文件**。理由：`coro_snapshot.h:40-44` 的 `Snapshot` 是 `Frame{symbolIdx,line}` 数组（错误回溯），与 `GcObject*` 根槽无任何交集；`logical_stack.h:46-52` 同理。协程恢复时 `restoreStack`（`coro_snapshot.h:165-178`）只覆盖逻辑栈，不触碰 `RootFrame`。

##### 4.4.0.3 跨线程 / fiber 迁移：无迁移 API

- **跨线程**：`RootFrame` 由构造线程 push 进全局链；在另一线程析构时，`unregisterFrameRoot` 持 `frameRootsM_` 摘链 ⇒ **注册/析构线程无关**（与 bug-72 的 Global 根同理，`handles.h:37-38`/`roots.cpp:145-156`）。
- **fiber 迁移**：`feature-22` 的 fiber 寄存器根 = 一个 8 槽 `RootFrame`（`plan/feature-22-coroutine-fiber-context-draft.md:291-294`、`:667`）。fiber 在 A 线程构造 `AuraContext` 的 `RootFrame`、迁到 B 线程执行：全局链仍持有该帧 ⇒ GC 在 B 线程 STW 时照样扫得到。**因此不需要 `migrateTo`**。
- **例外（必须在 plan 里说明）**：若将来 fiber 栈被**释放/复用**而 `RootFrame` 未析构（例如 fiber 池复用栈），则必须在复用前显式析构/clear——这属于 feature-22 的栈生命周期契约，本 plan 只提供 `RootFrame` 的 RAII 语义，不替它管理栈。

##### 4.4.0.4 `RootFrame` 的数据布局（选定 vector 版）

§9.5 原 struct 是 `GcObject*** slots_ + count/cap`（定长）。本 plan 改为 **`std::vector<GcObject**>`**：

- **为什么**：免掉「编译期算 rootCount」的整套机制（闭包/分支/临时根的精确计数很难且易错）；`add()` 动态追加，**不会越界 abort**；GC 遍历 `size()` 即可。
- **安全边界**：`add()` 只在 mutator 期调用（生成代码的声明点）；GC 只在 STW 停靠窗口遍历 ⇒ 不会并发 `push_back`。
- **SATB 并发标记期间的 `add`（P1-1，既有边界，不由本 plan 修）**：`startConcurrentGc` 是 **SATB**（`safepoint.cpp:158/237`），标记期间 mutator 照常运行。若 mutator 在标记期间把「标记开始前已是垃圾（未被任何根引用）的旧对象」写进**新建的帧槽**，SATB 写屏障只记录**被覆盖的旧值**、不会标记这个新根 ⇒ 该对象可能在本次 sweep 被回收。**旧路径 `GcRootHandle` 在标记期间注册根，语义完全相同** ⇒ 不是本 plan 新增；该边界由既有 GC 的写屏障/分配器语义负责，**本 plan 不修**。若既有 SATB 对新根槽确实无屏障，那是**既有缺陷**，建议单独登记（不在本 plan 范围）。
- **代价**：函数入口一次 `std::vector` 堆分配（若有根）。可在构造时 `slots_.reserve(8)` 降低扩容；后续可换 SBO（P2）。
- **`slots_` 的 vector 在系统堆（`operator new`），不在 GC 堆**：GC 不搬它本身、无需 GC 描述符；GC 只经由槽内容（变量地址 → GC 对象）间接扫描。OOM 时走 `std::bad_alloc`（见 P0-2：构造/`add` 不带 `noexcept`）。

**完整代码骨架（`runtime/gc/root_frame.h`，header-only，由 `gc.h` 末尾 include，与 `handles.h` 同模式）**：

```cpp
#pragma once
// ============================================================
// aura_rt/gc/root_frame.h ─ feature-15 S5：帧级根表（Ref 槽）
//
// 语义：一个函数/闭包体/fiber 上下文 = 一个 RootFrame；每槽存「GC 变量地址」
//（GcObject**），GC mark 解引用、update 写回 ⇒ 变量访问语法不变（无 .get()）。
// 帧登记到 GcHeap 的**全局侵入链**（frameRootsHead_，单链 + mutex）：
//   · 与线程无关 ⇒ 协程跨线程恢复 / fiber 迁移无需 migrate；
//   · 挂起不 remove（帧在堆上，槽仍有效）；
//   · 析构（RAII）摘链，与构造线程无关（对齐 bug-72 的 Global 根教训）。
// 由 gc.h 末尾 include（此时 GcHeap 已完整定义，与 handles.h 同模式）。
// ============================================================
#include <cstdint>
#include <cstddef>
#include <vector>

namespace aura_rt {

class GcHeap;    // 前向（gc.h 已定义本类时才 include 本文件）
class GcObject;

class RootFrame {
public:
    // ⚠️ 构造与 add **不加 noexcept**：内部 slots_.reserve/push_back 可能抛 std::bad_alloc；
    //    在 noexcept 内抛出 ⇒ std::terminate ⇒ 与 §4.6「OOM 沿既有分配失败路径、不引入新 abort」矛盾。
    //    析构/查询/clear 仍 noexcept（释放与置空不分配，RAII 释放绝不可抛）。
    RootFrame();
    ~RootFrame() noexcept;

    RootFrame(const RootFrame&)            = delete;
    RootFrame& operator=(const RootFrame&) = delete;

    // 登记「某变量的地址」，返回槽号（0 起）。越界不会发生（vector 动态）。
    uint32_t add(GcObject** slotAddr);
    // 调试/断言用：取槽地址（未登记 = nullptr）
    GcObject** slot(uint32_t idx) const noexcept;
    // 变量出块作用域：把槽置空（防悬垂地址；GC 遍历跳过空槽）
    void clear(uint32_t idx) noexcept;
    void clearRange(uint32_t begin, uint32_t end) noexcept;

    uint32_t count() const noexcept { return static_cast<uint32_t>(slots_.size()); }

    // 块级槽区间守卫（P0-1）：构造记 mark = count()，析构清 [mark, count())。
    //   · 任何退出路径（正常结束 / break / continue / return / 内层 catch / 异常展开）
    //     都会析构 ⇒ 与 GcRootHandle 的 RAII 注销语义**对齐**（块尾语句做不到）。
    //   · 析构只清 slots_ 数组、**不解引用变量** ⇒ 即使变量已先析构也无 UB；
    //     「变量析构 → 守卫析构」窗口内无 GC 安全点（裸指针析构 trivial）。
    struct Scope {
        explicit Scope(RootFrame& f) noexcept : f_(f), mark_(f.count()) {}
        ~Scope() noexcept { f_.clearRange(mark_, f_.count()); }
        Scope(const Scope&)            = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        RootFrame& f_;
        uint32_t   mark_;
    };

private:
    std::vector<GcObject**> slots_;
    RootFrame* next_ = nullptr;   // GcHeap::frameRootsHead_ 侵入链
    RootFrame* prev_ = nullptr;
    friend class GcHeap;
};

} // namespace aura_rt
```

**完整实现骨架（同文件内 inline，放在类定义之后）**：

```cpp
namespace aura_rt {

inline RootFrame::RootFrame() {
    slots_.reserve(8);
    GcHeap::instance().registerFrameRoot(this);
}

inline RootFrame::~RootFrame() noexcept {
    GcHeap::instance().unregisterFrameRoot(this);   // 先摘链，再释放槽
}

inline uint32_t RootFrame::add(GcObject** slotAddr) {
    slots_.push_back(slotAddr);
    return static_cast<uint32_t>(slots_.size() - 1);
}

inline GcObject** RootFrame::slot(uint32_t idx) const noexcept {
    return idx < slots_.size() ? slots_[idx] : nullptr;
}

inline void RootFrame::clear(uint32_t idx) noexcept {
    if (idx < slots_.size()) slots_[idx] = nullptr;
}

inline void RootFrame::clearRange(uint32_t begin, uint32_t end) noexcept {
    if (end > slots_.size()) end = static_cast<uint32_t>(slots_.size());
    for (uint32_t i = begin; i < end; ++i) slots_[i] = nullptr;
}

} // namespace aura_rt
```

> ⚠️ `RootFrame::add` 里 `push_back` 可能在 mutator 期分配；GC 遍历时 mutator 已停靠（4.4.0.1），不构成并发。
>
> **扩容搬移不影响槽语义（P2-5）**：`slots_` 扩容只搬移 `GcObject**` **数组本身**；槽里存的是**变量地址**（`&x`），其值是「某个栈/对象的地址」，不随 vector 搬移而改变 ⇒ **不需要「槽地址稳定」的额外保证**。GC 遍历发生在 STW 停靠窗口内，此时也不会扩容。
>
> **析构持锁的终止风险（P2-4）**：`~RootFrame() noexcept` 内部调用 `unregisterFrameRoot`（持 `frameRootsM_`）；`std::mutex::lock` 在极端情况下（EDEADLK 等）会抛 `std::system_error` ⇒ `std::terminate`。**这与现状 `~GcRootHandle` 调用持锁的 `unregisterRootThreadLocal`（`roots.cpp:45-52`）同类，属既有可接受风险，本 plan 不新增**。

#### 4.4.1 S5：`RootFrame` 运行时 + GC 两阶段（不接 CodeGen）

**What**：新增 `runtime/gc/root_frame.h`；`GcHeap` 增全局帧链与 register/unregister；`scanRootsOnly`/`updateAllReferences` 各增一步遍历帧根；新增 `test/rt/test_gc_root_frame.cpp`。
**Why**：§9.6 S5 判据「不接入 CodeGen 时零行为变化」——新增根链在没有帧登记时是空遍历，产物不变（md5 12/12）。

##### 4.4.1.1 `gc.h` 改动（私有成员 + 公开 API）

**位置**：`runtime/gc/gc.h` 的根集合区（`threadRootLists_` @:561-562、`stackRoots_` @:569-570、`globalRoots_` @:611-612 同一区域），新增：

```cpp
    // ---- feature-15 S5：帧级根表（RootFrame 全局侵入链）----
    //   与 globalRoots_ 同构（单链 + mutex）：注册/析构线程无关 ⇒ 跨线程/协程恢复/
    //   fiber 迁移均无需 migrate。遍历发生在 STW 停靠窗口（见 scanRootsOnly 注释）。
    RootFrame*                frameRootsHead_ = nullptr;
    std::mutex                frameRootsM_;
    // 公开 API（实现见 roots.cpp）
    void registerFrameRoot(RootFrame* f);
    void unregisterFrameRoot(RootFrame* f);
```

**注意（位置写死）**：`RootFrame` 在 `gc.h` 里**只作前向声明**——在 `gc.h:47` 的 `class GcHeap;` 前向区**同一处**加一行 `class RootFrame;`（`RootFrame` 的完整定义在 include 进来的 `root_frame.h` 里）。include 顺序写死：`#include "root_frame.h"` **紧跟在 `gc.h:780` 的 `#include "handles.h"` 之后**（相邻下一行），必须在 `GcHeap` 类完整定义**之后**（与 `handles.h` 同理由，`gc.h:775-780` 注释）。

##### 4.4.1.2 `roots.cpp` 改动（register/unregister 实现）

**位置**：`runtime/gc/roots.cpp` 末尾（`:158-169` 的 `registerWeak`/`unregisterWeak` 之后、`:171` 命名空间闭合之前），新增：

```cpp
void GcHeap::registerFrameRoot(RootFrame* f) {
    if (!f) return;
    std::lock_guard<std::mutex> lk(frameRootsM_);
    f->next_ = frameRootsHead_;
    f->prev_ = nullptr;
    if (frameRootsHead_) frameRootsHead_->prev_ = f;
    frameRootsHead_ = f;
}

void GcHeap::unregisterFrameRoot(RootFrame* f) {
    if (!f) return;
    std::lock_guard<std::mutex> lk(frameRootsM_);
    // 防御：f 不在链上（未注册/已摘除）时直接返回，避免破坏链
    if (!f->prev_ && frameRootsHead_ != f) return;
    if (f->prev_) f->prev_->next_ = f->next_;
    else          frameRootsHead_ = f->next_;
    if (f->next_) f->next_->prev_ = f->prev_;
    f->next_ = f->prev_ = nullptr;
}
```

##### 4.4.1.3 `mark_sweep.cpp` 改动（scanRootsOnly 新增「步骤 1.5」）

**位置**：`runtime/gc/mark_sweep.cpp:71` 的 `scanRootsOnly`；在**步骤 1（线程根链表，:82-98）之后、步骤 2（stackRoots_，:103-125）之前**插入：

```cpp
    // 1.5 feature-15 S5：帧级根表（RootFrame 槽）
    //   · 与步骤 1 同款持锁遍历（STW 期间链稳定；持锁防停靠窗口新注册帧，
    //     与 :76-78 注释同理由）
    //   · 并存期保留 isGCAddress 防御（与 :93 一致）；S9 删旧链后可去掉
    //   · ⚠️ 必须 memcpy 读槽，不能 `GcObject* obj = *slot;`（见下）
    {
        std::lock_guard<std::mutex> lk(frameRootsM_);
        for (RootFrame* f = frameRootsHead_; f; f = f->next_) {
            const uint32_t n = f->count();
            for (uint32_t i = 0; i < n; ++i) {
                GcObject** slot = f->slot(i);
                if (!slot) continue;
                GcObject* obj = nullptr;
                std::memcpy(&obj, slot, sizeof(GcObject*));   // 与 :89-91 同款
                if (obj && isGCAddress(obj)) markRootEnqueue(obj);
            }
        }
    }
```

> **⚠️ 为什么必须 `std::memcpy` 而不是 `*slot`（P1-1）**：槽里存的是「变量地址」，变量静态类型是 `GcString*` / `T*` 等**派生类型**，经 `GcObject**` 直接解引用是 **strict-aliasing UB**（GCC -O2 可错误优化掉读）。仓库既定标准：`mark_sweep.cpp:89-91` 步骤 1 就是 `std::memcpy(&obj, node->ptr_ref_, sizeof(GcObject*))`，`compact.cpp:414/420` 的步骤 3 同样用 memcpy 并在注释里明说「不能通过 `GcObject**` 直接写」。本 plan 的步骤 1.5 必须同款。`mark_sweep.cpp` 需 `#include <cstring>`（若尚未包含）。

**并存期语义**：旧三链（线程根链 / stackRoots_ / globalRoots_）与新增帧链**同时遍历**；S9 后才删旧链。空链时遍历成本 = 一次 mutex + 空循环，可忽略。

##### 4.4.1.4 `compact.cpp` 改动（updateAllReferences 新增「步骤 1.5」）

**位置**：`runtime/gc/compact.cpp:386` 的 `updateAllReferences`；在**步骤 1（线程根链，:393-404）之后、步骤 2（跳过 stackRoots_，:405-406）之前**插入：

```cpp
    // 1.5 feature-15 S5：帧级根表写回（精确槽）
    //   · 与步骤 1 同款 isGCAddress 防御（并存期；S9 后可去掉）
    //   · 与步骤 3（globalRoots_）的锁相互独立（无嵌套）⇒ 无锁序问题
    //   · ⚠️ 读与写都必须 memcpy（见 :414/:420 的既定标准）
    {
        std::lock_guard<std::mutex> lk(frameRootsM_);
        for (RootFrame* f = frameRootsHead_; f; f = f->next_) {
            const uint32_t n = f->count();
            for (uint32_t i = 0; i < n; ++i) {
                GcObject** slot = f->slot(i);
                if (!slot) continue;
                GcObject* obj = nullptr;
                std::memcpy(&obj, slot, sizeof(GcObject*));
                if (!obj) continue;
                if (isGCAddress(obj) && obj->forwarded()) {
                    GcObject* fwd = obj->forwardingPtr();
                    std::memcpy(slot, &fwd, sizeof(GcObject*));   // 不直接写 *slot
                }
            }
        }
    }
```

> **同 P1-1**：`slot` 指向派生类型变量，`*slot = obj->forwardingPtr()` 是 strict-aliasing UB 且与 `compact.cpp:414/420` 的注释冲突；读与写都用 `std::memcpy`（`compact.cpp` 需 `#include <cstring>`）。

**为什么与步骤 2 的顺序无关**：`RootFrame` 是精确根，**不依赖** `stackRoots_` 的保守扫描；步骤 2 继续跳过 `stackRoots_`（`:405-406`）不影响帧槽写回。

##### 4.4.1.5 单测清单（`test/rt/test_gc_root_frame.cpp`，新文件，自动被 `test/CMakeLists.txt` GLOB 收）

| 用例名（suite 统一为 `GcRootFrame`，见 §4.7.1） | 场景 | 断言 |
| :--- | :--- | :--- |
| `RootFrame_EmptyNoop` | 构造/析构空帧，不触发 GC | `count()==0`；不崩溃 |
| `RootFrame_AddAndSlot` | add 两个槽，slot(i) 返回同一地址 | 地址相等；`count()==2` |
| `RootFrame_ClearSkips` | 槽值置 nullptr 后 GC | 对象被回收（无根） |
| `RootFrame_MarkKeeps` | 槽指向对象，`aura_rt::gc_force_major()` | 对象存活 |
| `RootFrame_CompactUpdates` | 槽指向 young 对象，compact | 槽值 = 新地址（`forwarded` 生效） |
| `RootFrame_DtorUnregisters` | 帧析构后再 GC | 对象可回收（链已摘） |
| `RootFrame_Nested` | 外层帧 + 内层帧各自槽 | 两对象都存活 |
| `RootFrame_CrossThread` | **A 线程构造/登记帧 → A 到达安全点停靠 → B 线程触发 GC → 校验 → A 恢复后析构** | 不崩、对象存活、析构后摘链 |
| `RootFrame_ReassignFollows` | 变量重赋值（槽内存改指）后 GC | 新对象存活、旧对象可回收 |
| `RootFrame_ScopeClearsOnEarlyExit` | 块内 `add` 后**提前跳出**（C++ 侧用 `goto`/提前 `return` 模拟 Aura 的 `break`/`return`），守卫析构 | 守卫析构后 `count()` 回到 `mark`、槽已清 ⇒ 对象可回收（P0-1 的守卫语义） |

> **⚠️ `RootFrame_CrossThread` 的停靠前提（P1-3，必须写进用例注释）**：`slots_` 是普通 `std::vector`，`add()` 的 `push_back` 与 GC 线程的 `count()/slot(i)` 遍历**不可并发**（重分配 ⇒ 数据竞争 UB）。§4.4.0.1 只保证「STW 停靠窗口内链与槽稳定」，所以用例必须显式构造停靠，顺序固定为：
> 1. A 线程构造 `RootFrame` 并 `add` 若干槽；
> 2. A 到达安全点**停靠**（请求 GC 后走 `gc_safepoint()`，或等 STW 窗口开始）；
> 3. **A 在 B 触发 GC 的整个窗口内不得 `add`/`clear`**（`add` 只在 mutator 期，见 §4.4.0.1「安全边界」）；
> 4. B 线程 `gc_force_major()` → 校验对象存活；
> 5. A 恢复后析构帧 → 再 GC → 对象可回收（链已摘）。
>
> 若测试框架不便构造跨线程停靠，退化为**单线程**版本（同一线程登记/GC/析构）+ 只测「B 线程 GC 期间 A 不 add」，并在用例注释写明该前提。**禁止**写成「A 持续 `add`、B 同时 GC 压测」——那是 UB，不是压测。

**探针（手写 C++，S5 额外要求）**：`scripts/_f15_s9_probe/root_frame_probe.cpp`（不进仓库构建，仅 `g++ -fsyntax-only` + 本地跑）——模拟「函数帧 + GC/compact + 槽校验」，作为「纯单测之外的最小消费端」。

#### 4.4.2 S6：CodeGen 双轨 + 开关（`--use-frame-roots`）

**What**：CodeGen 新增「帧根表生成」能力，但在开关关闭时**逐字保持现有产物**；打开后按「组级掩码」逐组把发射点切换到 `RootFrame`。
**Why**：§9.9 要求「两套产物可差分」；S6 判据 = 同一程序两套产物行为一致（差分测试）。

##### 4.4.2.1 开关粒度（二维）

**维度 1（命令行，整程序）**：`--use-frame-roots`（`src/main.cpp:61-77` 选项解析 → `CodeGenConfig` 新字段 `bool frameRoots = false;` @`CodeGen.h:82-100` → `runMain` 的两处 `cfg`（`main.cpp:280`/`:697`）赋值）。关闭时 CodeGen 的所有 `useFrameRoot()` 恒 false ⇒ 产物逐字不变。

**维度 2（组级，运行期位掩码）——定稿：两段式归属**：`CodeGenConfig` 存配置字段 `uint32_t rootGroups = 0;`（CLI 解析的唯一落点），`CodeGenerator` **构造时把它拷贝为成员 `rootGroups_`**（与 `frameRoots_`/`frameRoots` 同一处理方式），生成期判定只读成员。CLI 新增 `--root-groups=G1,G2,G5,G4`（解析成位掩码）；**`G3=1<<4` 为预留位**——G3 是 S9 的「名字集合删除面」，**不是发射组**，置位不产生任何切换，留号只为与 §9.6 的组编号对齐。**不用编译期宏**：宏会导致每组切换都要重编 `aurac` 本身，而差分 harness 需要**同一二进制**生成两套产物。

```cpp
// CodeGenConfig（CodeGen.h:82-100 追加）：配置落点
bool     frameRoots = false;   // --use-frame-roots：整程序总开关
uint32_t rootGroups = 0;       // --root-groups 位掩码：G1=1<<0, G2=1<<1, G5=1<<2, G4=1<<3, G3=1<<4（预留，无发射点）
// CodeGenerator（构造时拷贝为成员）：
//   frameRoots_ = cfg.frameRoots;  rootGroups_ = cfg.rootGroups;
```

**组合语义**：
- `frameRoots=false` ⇒ 全部旧路径（产物 = 基线 md5）。
- `frameRoots=true, rootGroups=G1` ⇒ 只有 G1 发射点走 `RootFrame`；G2/G5/G4 仍用 `GcRootHandle`（**G3 位无发射点，置位恒无效果**）。
- **同一变量不能既句柄又占槽**：由**单点决策**保证——每个发射点统一调用 `bool useFrameRoot(RootGroup g) const { return frameRoots_ && (rootGroups_ & g); }`，true/false 二选一，互斥。**禁止**在同一个变量上同时生成 `GcRootHandle` 与 `_rf.add`。

##### 4.4.2.2 生成侧骨架（以 G1 为例）

**入口**（5 个函数体入口 + 闭包体）在函数体首行生成（仅当该帧有根且 `frameRoots_`）：

```cpp
// 生成的 C++（示意；_rf_<id> 的 id 用 anonFrameSeq_ 或新计数器）
aura_rt::RootFrame _rf_0;   // 无条件时也可不生成（无根帧零成本）
```

**每个 G1 发射点**（以 `DeclFun.cpp:221` 形参为例）：

```cpp
// 旧（frameRoots_ 关闭 / G1 未开）：
aura_rt::GcRootHandle<decltype(p_raw)> p(p_raw);
gcRootVarNames_.insert("p");            // 名字集合（S9 才删）
// 新（G1 开启）：
/* 无句柄；变量名 p 直接指向形参 p_raw 的副本 */
_rf_0.add((aura_rt::GcObject**)&p);     // 不存槽号：clear 用「块入口 count() 快照」（§4.4.2.1）
// 注意：p 必须是「可被写回的左值」。形参 p_raw 已是裸指针；若 p 是形参副本，
// 需要先 `T* p = p_raw;`（“同名裸变量”）再 add(&p)。
```

**关键实现难点（必须写进实施）**：
1. **形参目前是 `T* x_raw` + 句柄 `x(x_raw)`**（`DeclFun.cpp:965-973` 一类）：G1 切换后改为 `T* x = x_raw;` + `_rf.add((GcObject**)&x);`——**变量名从 `x`（句柄）变成 `x`（裸指针）**，`genIdentifier` 必须不再为它输出 `.get()`（这正是「名字集合从 G1 变量中移除」的时点）。
2. **`decltype(x_raw)` 形态**（泛型上下文）：`add` 的实参类型是 `GcObject**`，需 `reinterpret_cast`；`GcRootHandle<decltype(...)>` 的 `decltype` 不再需要。
3. **表达式临时**（G2）：很多点当前只有 `_h0_0` 句柄、没有裸变量（如 `ExprClosure.cpp:106`）；切换时需**同时生成裸变量**（`auto _v0_0 = ...;`）+ `add`；`ExprClosure.cpp:100/106` 的 outer/inner 两分支要分别处理。
4. **`_u5err`/`_tk_hold` 5 槽（G5）**：`Error` 是**值对象**，5 个字段地址是 `&_u5err.kind` 等（`StmtSync.cpp:60-64`/`StmtTry.cpp:47-51`）；直接 `add((GcObject**)&_u5err.kind)` 5 次。
5. **G4 跨线程**：帧在 worker 线程构造（`_sp_this` init-capture 的 lambda 体），全局链天然跨线程；`crossThreadCaptureItem` 的 Global 根可以改为「帧槽」——但**lambda 的捕获列表**仍需要值捕获（帧在 lambda 外？不：帧在 lambda 体内构造，捕获变量在 lambda 对象里）。设计：G4 切换时，`_sp_this` 的 init-capture 改为「lambda 体内构造 `RootFrame` + 把捕获的句柄槽 add 进帧」——但捕获值在 lambda 对象（GC 堆）里，`&cap` 地址稳定（对象不被搬？GC 堆对象会被 compact 搬！）⇒ **G4 不能简单用 `&capture`**；要么保留 Global 根（S8 只做「每帧一次 Global 登记」），要么在 lambda 体内先把捕获值复制到栈变量再 add。**本 plan 的 S8 采用后者**（见 4.4.4）。

**槽清理：块级 `RootFrame::Scope` RAII 守卫（P0-1 定稿——块尾语句方案已否决）**：
- **不再有生成期槽号计数器**，**也不再保存 `add()` 的返回值到任何局部变量**（无消费者 ⇒ 会触发 `-Wunused-variable`，闭合 P1-4）。
- **clear 点规则**：`genBlock`（`StmtGen.cpp:170-205`）对**每个 `opensScope=true` 的块**，只在**块入口**（现有 `futureBlockStack_` push 之后、任何语句之前）发一条：
  `aura_rt::RootFrame::Scope _rfScope_<blockId>(_rf_<frameId>);`
  **不再生成块尾 `clearRange` 语句**——守卫在自己的析构里按 `[mark, count())` 清理。
- `blockId` 由 CodeGen 的块级唯一序号（`anonFrameSeq_` 风格的新计数器，**生成期分配、只用于变量命名**，与槽号无关）。
- **闭包体**：闭包体有自己的帧 ⇒ 其 `genBlock` 的守卫只清闭包帧（`_rf_<closureFrameId>`）。
- **表达式的 IIFE 块**（`genGcRootedArgs` 等）：IIFE 复用外层帧，**在 IIFE 函数体第一条语句处构造一个 `RootFrame::Scope`**；IIFE 正常返回或异常展开都走守卫析构（给每个 IIFE 独立帧会让每 IIFE 一次 vector 分配，放弃）。
- **析构顺序（P2-2）**：块内变量在守卫之后声明 ⇒ **变量先析构、守卫后析构**；守卫的 `clearRange` **只写 `slots_` 里的槽值、不解引用变量** ⇒ 变量已析构也无 UB；且「变量析构 → 守卫析构」窗口内**没有 GC 安全点**（裸指针析构 trivial、`clearRange` 不分配、不调用 safepoint）。
- **断言/调试计数**：守卫析构可断言 `count() >= mark_`（恒真）；`RootFrame::clear`/`clearRange` 在 **`#ifndef NDEBUG`** 下累计「已清槽数」（`#include <cassert>`），供调试断言/日志核对。**口径与 feature-15 S2 一致**（`CodeGen.h:12` 注释已定「`<cassert>` + `NDEBUG`」）；仓库里那个名字形如 `AURA_` + `DEBUG` 的旧调试宏**全仓没有任何 `#define`**（`AstWalk.h:191`、`ExpandConst.cpp:378/422` 的 `#if defined(...)` 全是恒假死码），**禁止**在本 plan 里引用它。
- **漏发检测**：`rg -c '_rf_0\.add'` 与 `rg -c 'RootFrame::Scope'` 只能作**粗判**（区间长度运行期才知，静态无法配平）。权威判据 = **差分 harness（§4.8.0）+ ASAN 压测**：正确性来自「守卫区间 `[mark, count())` 恰好覆盖本块新增槽」这一语义闭合，而不是静态计数相等。**残留风险只剩「守卫构造点整段漏发」**（如某块既没发守卫又含 `add`），由产物 grep 粗判 + 差分兜底。

> **⚠️ 为什么块尾 `clearRange` 语句不够（P0-1，必读）**：块尾语句只覆盖**直线路径**。`break` / `continue` / `return` / 内层 `catch` 都会**跳过**它 ⇒ 槽仍指着**已析构变量**的栈地址；该地址被后续变量复用后，`updateAllReferences` 的 `std::memcpy(slot, &fwd, 8)` 就**写回别人的栈位** ⇒ 栈破坏 / 段错误。`isGCAddress` 挡不住「复用后恰好是合法 GC 指针」这种**常态**（栈上全是 GC 指针）。
>
> ```aura
> fun f(...) {
>   let i = 0
>   while i < 10 {
>     let s = "x" + str(i)     // 槽 k ← &s
>     if i == 3 { break }       // ← 跳过块尾 clearRange
>     i = i + 1
>   }
>   let t = "y" + str(i)        // ← 分配触发安全点/GC
> }
> ```
>
> 时间线：① `break` ⇒ `s` 的 C++ 局部析构，其栈地址随后被复用；② 块尾语句**从未执行** ⇒ 槽 k 仍指旧地址；③ `RootFrame` 仍活（函数未返回）⇒ 全局链仍含该槽；④ 下次 GC：`scanRootsOnly` 读到复用后的栈值（往往是合法 GC 指针 ⇒ 误标/泄漏），`updateAllReferences` 把 forwarding 指针**写进复用后的栈位** ⇒ 改坏别的变量 / 寄存器保存区 / 返回地址。
> **守卫为什么覆盖全部路径**：`Scope` 是块作用域自动对象，`break`/`continue`/`return`/异常展开都按栈展开规则析构它；且**构造点在块入口**（先于任何跳转语句）。嵌套块里的 `return` 也在「块变量析构 → 函数帧析构」这段窗口里，同样由守卫先闭合。
> **与旧路径等价**：`GcRootHandle` 的 RAII 注销 = 出块即注销；`RootFrame::Scope` 的析构 = 出块即清槽 ⇒ **语义对齐**（这正是块尾语句做不到的）。
> **运行期快照的残留价值**：守卫的 `mark_` 仍是**运行期** `count()`（不是生成期计数）⇒ 下一条 `if(d)/if(c)` 的错位同样不存在。两者是叠加关系：**守卫解决「提前退出」，运行期 `mark` 解决「分支错位」**。

> **⚠️ 为什么不能用生成期计数（已否决的中间方案，理由仍有效）**：生成期在每个发射点 `++counter`，但生成的 `add()` **只在运行期执行**；分支未执行时运行期 `count()` 小于生成期计数 ⇒ 槽号错位。反例：
>
> ```aura
> if (d) { let a = ... }   // 块1：生成期入口 mark=0，add 点使计数=1，块尾清 [0,1)
> if (c) { let b = ... }   // 块2：生成期入口 mark=1（已累计 1），add 点使计数=2，块尾清 [1,2)
> ```
>
> 运行期 `d=false, c=true`：`a` 没执行 ⇒ 未 `add`；`b` 实际落在**槽 0**。而块尾生成的是 `clearRange(1, 2)`，被 `end > size` 截断成 `[1,1)` ⇒ **`b` 的槽 0 永不清**。出块后 `b` 成了悬垂栈地址，下一个安全点 GC 解引用它 ⇒ 野指针（R1 的真实形态包含「错位」，不只是「漏发」）。
> 运行期快照天然免疫：区间两端都取自**实际执行后**的 `slots_.size()`，与分支是否执行无关。代价只是每块多一个 `uint32_t` 局部与一条 `count()` 调用（可忽略）。


##### 4.4.2.2b 生成侧完整伪代码（CodeGen 内部，实施时按此落地）

**(1) 帧声明**：5 个函数体入口 + 3 个闭包生成器，统一在「函数体首行 / `__invoke` 首行」发帧：

```cpp
// 生成器侧（CodeGen C++ 代码）
void CodeGenerator::emitRootFrame(std::ostream& out, uint32_t frameId) {
    if (!useFrameRoot(/*any*/)) return;              // 整程序关 ⇒ 零发射（产物不变）
    out << indentStr() << "aura_rt::RootFrame _rf_" << frameId << ";\n";
}
// 调用点（生成期）：
//   genFunDecl（DeclFun.cpp:65 之后、genBlock 之前）
//   genMethodDecl（DeclFun.cpp:454 对应入口）
//   genConstructor（DeclFun.cpp:896 之后）
//   DeclGen 默认方法体（DeclGen.cpp:363 的 genBlock 之前）
//   genFunExprCallableObj（ExprClosureCallableObj.cpp 的 __invoke 体之前）
//   genGcUClosure（ExprClosureOldPath.cpp 的 operator() 体之前）
```

**(2) `genBlock` 的块级 `RootFrame::Scope` 守卫**（`StmtGen.cpp:170-205` 改造）：

```cpp
// 生成器侧伪代码
void CodeGenerator::genBlock(std::ostream& cpp, const BlockStmt& block,
                             bool isCoroutine, FunctionGenContext& c, bool opensScope) {
    // ... 现有 futureBlockStack_ push（:177-178）...
    const bool needGuard = opensScope && frameRootsOn_;
    if (needGuard) {
        const uint32_t blockId = nextBlockId_++;          // 仅用于变量命名
        // 块入口：构造守卫（mark = 运行期 count()）；析构自动清 [mark, count())
        cpp << indentStr() << "aura_rt::RootFrame::Scope _rfScope_" << blockId
            << "(_rf_" << currentFrameId_ << ");\n";
    }
    for (auto& s : block.stmts) if (s) genStmt(cpp, *s, isCoroutine, c);
    // ... 现有 future 驱动（:184-205）...
    // 块尾：**不生成任何语句**（守卫析构负责清理，覆盖 break/continue/return/异常展开）
}
```

> **守卫的两条不变量**：① `mark_` 在守卫构造时求值（运行期 `count()`），在守卫析构时消费——全程没有任何「生成期假设」；② `clearRange(begin, end)` 内部仍做 `end > size` 截断（`root_frame.h`），异常路径不会越界。
> **不再生成**块尾语句、也不再生成 `if (end > begin)` 判断——区间为空时 `clearRange(mark_, mark_)` 是空转，零成本。
> **顺序保证（P2-2）**：守卫在块内所有语句之前构造 ⇒ 声明顺序保证它在块内变量**之后**析构。守卫析构不清变量、只清槽 ⇒ 无 UB，窗口内无 GC 点。


**(3) `genLetStmt` 的 G2 双形态**（以 `StmtLet.cpp:87-106` 解构 let 为例）：

```cpp
// 旧（G2 未开，逐字保持现状）：
writeLine(cpp, "aura_rt::GcRootHandle<decltype(" + tvar + "_raw)> " + tvar + "(" + tvar + "_raw, aura_rt::GcRootScope::ThreadLocal);");
// 新（G2 开）：
writeLine(cpp, "auto* " + tvar + " = " + tvar + "_raw;");           // 裸变量（访问不变）
writeLine(cpp, "_rf_" + std::to_string(currentFrameId_) + ".add((aura_rt::GcObject**)&" + tvar + ");");
// 不生成槽号变量：出块清理由所在块的 `RootFrame::Scope` 守卫负责（§4.4.2.2 (2)）
```

**(4) 闭包体帧**：`genFunExprCallableObj`/`genGcUClosure` 生成 `__invoke`/`operator()` 体时：

```cpp
// 闭包体首行（在 __invoke 体内，不是外层函数体）：
aura_rt::RootFrame _rf_<closureId>;
// 闭包体的每个本地根化变量走同一个 _rf_<closureId>；
// 闭包捕获槽（cap_*）不 add（在 __c 对象内、desc 已追踪；需要时复制到局部再 add，见 S8）。
```

> **闭包体要区分两种形态（P1-3）**：
> 1. **普通 lambda**：`__invoke`/`operator()` 是普通函数 ⇒ `RootFrame` 是**调用栈帧**局部，返回即析构（清槽 + 摘链）；
> 2. **协程 lambda**（`closureIsCoro`）：`operator()` 本身是协程函数 ⇒ `RootFrame` 落在**协程帧**（堆）里，`co_await` 挂起时**不析构**、协程帧销毁时才析构。
> 两者都是「函数局部」语义，差别**只在析构时机**（调用返回 vs 协程帧销毁）——与 §4.4.0.2「协程挂起不 remove」的规则一致；生成侧不需要额外分支，同一个 `_rf_<closureId>` 声明即可。

**(5) 协程时序（为什么挂起不 remove）**：

```
普通函数：  enter → RootFrame ctor(insert 全局链) → body(槽登记/清槽) → leave → dtor(erase)
协程：      enter → RootFrame ctor(insert) → body → co_await 挂起（帧驻留堆，RootFrame 不析构）
            → 恢复（同一 RootFrame，不 insert/不 erase）→ body 继续 → co_return → 帧销毁 → dtor(erase)
fiber：     同协程；RootFrame 在 fiber 栈/AuraContext 内，fiber 迁移线程不改变全局链
```

##### 4.4.2.3 「同一变量不能既句柄又占槽」的保证（总结）

- 单点决策 `useFrameRoot(g)`；每个发射点是 `if (useFrameRoot(Gx)) { 新形态 } else { 旧形态 }`。
- `genIdentifier` 的 `.get()` 判定：`gcRootVarNames_` 只登记**仍用句柄**的变量；新形态变量**不登记** ⇒ 同名变量不会双形态。
- 逐组切换顺序：G1 → G2/G5 → G4（§9.6），每组切换后跑一次差分。**G3 不参与组级切换**（它没有发射点，是 S9 的名字集合删除面，见 §4.4.5）。

#### 4.4.3 S7：逐组切换 G1/G2/G5

- **G1**（形参/接收者）：12 个发射点（`DeclFun.cpp:221/224/229/826/839/842/847/945/965/968/973`、`DeclGen.cpp:335`）。切换后 `gcRootVarNames_`/`viewRootVarNames_` 对 G1 变量不再登记；`genIdentifier` 对这些变量直出。
- **G2**（表达式临时）：**46 个发射点**（去重后；口径见 §4.3.3 脚注，逐点表见下）。按「IIFE/块」分批：先 `StmtLet` 的 `_raw`（8 点）→ `ExprGen` 元素/字段（8 点）→ `UnionBoxing`（5 点）→ `StmtMatch`（5 点）→ `ExprClosure`（4 点）→ `ExprAccess`/`ExprBinary`/`ExprCall`（5 点）→ `StmtControl`（9 点）。
**G2 的 46 个发射点逐点表**（口径：§4.3.3 表按 §4.3.3 的 A11 命令输出**去重**后的 46 行，与上表数字一致；改法代码：**A** = 已有裸变量，直接 `add`；**B** = 只有句柄、需新增裸变量再 `add`（由所在块/IIFE 的 `RootFrame::Scope` 守卫清槽）；**C** = ViewRoot，本轮保留；**D** = 静态根，保留）：

| # | 文件:行 | 形态 | 改法 |
| ---: | :--- | :--- | :--- |
| 1 | `ExprClosure.cpp:100` | `_h{hid}_{i}` outer（堆+协程） | B（IIFE 外已有 `auto _a`，加 add） |
| 2 | `ExprClosure.cpp:106` | `_h{hid}_{i}` inner | B |
| 3 | `ExprClosure.cpp:136` | `ViewRoot<decltype(vi_raw)>` | C |
| 4 | `ExprClosure.cpp:205` | `_hX`（IIFE 内） | B + IIFE 内 Scope 守卫 |
| 5 | `ExprBinary.cpp:222` | `GcRootString _h{hid}_{i}`（concat 多参） | B |
| 6 | `ExprAccess.cpp:74` | `_fa_rh`（字段访问） | B |
| 7 | `ExprAccess.cpp:187` | `_dsp_h{id}`（联合分派 IIFE） | B + IIFE 内 Scope 守卫 |
| 8 | `ExprCall.cpp:549` | `_ah`（record 实参） | B |
| 9 | `ExprGen.cpp:661` | 列表 `_raw` + 句柄 | A |
| 10 | `ExprGen.cpp:686` | `_eh`（列表元素） | B |
| 11 | `ExprGen.cpp:692` | `_eh`（列表元素 2） | B |
| 12 | `ExprGen.cpp:738` | record `_raw` + 句柄 | A |
| 13 | `ExprGen.cpp:750` | `_fv` + `_fh`（record 字段） | B |
| 14 | `ExprGen.cpp:760` | `_fh`（字段 2） | B |
| 15 | `ExprGen.cpp:1034` | `_raw`（Any 元素） | A |
| 16 | `ExprGen.cpp:1041` | `_aer{idx}_{i}`（Any 元素） | B |
| 17 | `StmtControl.cpp:128` | for-in record `_raw` + 句柄 | A |
| 18 | `StmtControl.cpp:142` | for-in record 字段 | B |
| 19 | `StmtControl.cpp:152` | for-in record 字段 2 | B |
| 20 | `StmtControl.cpp:181` | `__gcroot_ret`（return Any） | B |
| 21 | `StmtControl.cpp:258` | `_hk`（throw kind） | B |
| 22 | `StmtControl.cpp:260` | `_hm`（throw message） | B |
| 23 | `StmtControl.cpp:431` | `_ah`（for-in record） | B |
| 24 | `StmtControl.cpp:443` | `ViewRoot _it` | C |
| 25 | `StmtControl.cpp:491` | `_ch`（for-in channel） | B |
| 26 | `StmtMatch.cpp:90` | `_match_rh` | B |
| 27 | `StmtMatch.cpp:212` | `ViewRoot`（变体视图） | C |
| 28 | `StmtMatch.cpp:229` | `binding` 内 `GcRootHandle<decltype(rawName)>` | B（分支绑定）→ **S7-B5 方案 E 已切（FrameSlot）** |
| 29 | `StmtMatch.cpp:256` | `ViewRoot`（元素视图） | C |
| 30 | `StmtMatch.cpp:264` | 元素 `GcRootHandle` | B → **S7-B5 方案 E 已切（FrameSlot）** |
| 31 | `StmtLet.cpp:87` | 解构 `_tup_` 句柄 | A |
| 32 | `StmtLet.cpp:96` | `ViewRoot`（视图 let） | C |
| 33 | `StmtLet.cpp:103` | record 字段 `GcRootHandle` | B → **S7-B5 方案 E 已切（FrameSlot）** |
| 34 | `StmtLet.cpp:278` | `_raw` + 句柄（泛型 let） | A → **S7-B5 方案 E 已切（FrameSlot）** |
| 35 | `StmtLet.cpp:305` | `_fv` 字段（let 初始化） | B |
| 36 | `StmtLet.cpp:315` | `_fh` 字段 2 | B |
| 37 | `StmtLet.cpp:804` | `ViewRoot`（视图 let 2） | C |
| 38 | `StmtLet.cpp:824` | `decltype(varName_raw)` 句柄 | A → **S7-B5 方案 E 已切（FrameSlot）** |
| 39 | `StmtLet.cpp:830` | 类型化句柄 | A → **S7-B5 方案 E 已切（FrameSlot）** |
| 40 | `StmtLet.cpp:844` | `_any_h_`（Any 变量） | A |
| 41 | `StmtLet.cpp:1037` | const `GcRootHandle` | A → **S7-B5 方案 E 已切（FrameSlot）** |
| 42 | `UnionBoxing.cpp:154` | `_ah`（Optional 装箱） | B |
| 43 | `UnionBoxing.cpp:209` | `_oh`（Optional 装箱 2） | B |
| 44 | `UnionBoxing.cpp:229` | `ViewRoot _vr` | C |
| 45 | `UnionBoxing.cpp:495` | `ViewRoot _vr{bid}` | C |
| 46 | `UnionBoxing.cpp:510` | `_bhx{bid}` | B |

- **A 类（10 点）**：直接 `add(&var)`；`var` 已是裸变量（`_raw` 等），无额外声明。
- **B 类（28 点）**：需新增裸变量（`auto* _v = ...;`）+ `add`；清槽由所在块/IIFE 的 `RootFrame::Scope` 守卫析构负责（覆盖提前退出）。
- **C 类（8 点）**：**保留 `ViewRoot`**（本 plan 不清算视图语义，见 §4.6 业务边界）；S9 后 `handles.h` 保留 ViewRoot 最小实现。
- **D 类（2 点，enum 静态根，不在本表）**：`DeclEnum.cpp:327/331` 保留（进程级单例，不是帧根）。

##### 4.4.3.1 S7-B5 落地记录（**方案 E：`FrameSlot` 薄句柄**，2026-12-10）

上表 **7 点**（#28/#30/#33/#34/#38/#39/#41，全在 `StmtMatch`/`StmtLet`）**已切换**，方案不是原表的 A/B 裸名，而是 **E**：

- **契约**：新增 `runtime/gc/frame_slot.h` 的 `template<typename T> class FrameSlot` —— `GcRootHandle` 在**读侧**的 drop-in 替代：
  - 构造 `FrameSlot(RootFrame& f, T v)`：值拷进 `value_`，`idx_ = f.add((GcObject**)&value_)`（不注册任何全局/线程局部根，不计 `gNumRoots`）；
  - `T& get()` / `set(T)` 与 `GcRootHandle` 同形 ⇒ **产物里 `.get()` 一个字符都不改**；
  - 析构 `frame_->clear(idx_)`（防悬垂地址）；**不可复制/不可移动**（`value_` 地址被槽引用）；
  - 非指针 `T`（如 `int`）= 旧轨 `GcRootHandle<int>` 同款「安全空转」；构造不 `noexcept`。
- **发射侧单点**：`CodeGenerator::rootHandleDeclText(cppType, name, initExpr)`（`CodeGen.cpp`）——
  `frameEmitted_ && useFrameRoot(G2)` ⇒ `aura_rt::FrameSlot<T> name(_rf_<id>, initExpr)`，否则逐字旧轨
  `aura_rt::GcRootHandle<T> name(initExpr, aura_rt::GcRootScope::ThreadLocal)`。
- **名字集合登记全部保留**（`gcRootVarNames_`/`gcRootTypes_` 不变）⇒ 捕获面、spawn 面、`isSyncChannelType` 兜底、
  `IterVarGuard`、`StmtLet.cpp:916` 的值类型判定 **零改动**（`.get()` 形态不变是全部收益来源）。
- **附带修一处**：`StmtSpawn.cpp` 调用形态 spawn 的自由变量实参在旧轨按值拷贝句柄（`auto` 形参）；
  `FrameSlot` 不可拷贝 ⇒ 新轨改为 `aura_rt::GcRootHandle<T>(name.get(), GcRootScope::Global)`
  （形参仍是 `GcRootHandle<T>`，体内 `.get()` 不变；Global 根跨线程安全）。
- **模板实参口径**：#28/#30/#38 的 `T` 仍是 `decltype(<raw裸名>)`（`s_raw`/`p_raw` 声明保留），
  **不是**源码名；#41 的 initExpr 仍是调用侧 `const_cast<T&>(<raw>)`。
- **验收**：`aura_tests` 2000/2000；harness `PASS=15 DIFF=0 TIMEOUT=0`，**old 轨 15 个 hash 逐字未变**；
  `used/1..6` 6/6；新增 runtime 单测 `GcFrameSlot` 8 条（含「compact 后 `.get()` 返新址」核心语义）。
- **S9 待办**：见 §4.4.5.1 末条（这 7 点要从 `FrameSlot` 改回裸名，与其余 31 点统一）。

- **G5**（`_u5err`/`_tk_hold`）：10 个发射点（5+5）。5 槽直接 `add`；清槽随 sync/try 块的 `RootFrame::Scope` 守卫析构。
  - **非指针槽是「安全空转」（P1-2）**：`_u5err.kind`（`int`）等**非 GC 字段**的地址也会 `add` 进帧 ⇒ GC 遍历时 `isGCAddress` 会把小整数过滤掉 ⇒ **安全但无意义**，不是错误。旧路径 `GcRootHandle<int>` 同样把 int 当根遍历，语义等价。
- **验收**：每组切换后 `scripts/f15_diff_baseline.ps1 -Group Gx` 全 PASS；全量 `aura_tests` 0 failed；`example/used/1-6` 6/6。

#### 4.4.4 S8：G4 跨线程（帧级 Global）

- **What**：`crossThreadCaptureItem`/`crossThreadGlobalArg`（`StmtSpawn.cpp:765-769/782-786`）与 `_sp_this`/`_sp_this_f`（`StmtSpawn.cpp:57/144/242/299/400/624`、`StmtSync.cpp:286/441/463`）从「每变量 Global 句柄」改为「每帧登记到全局链」。
- **关键约束**：lambda 的捕获值在 **GC 堆对象**里（`__closure_N::cap_x`），地址会被 compact 搬 ⇒ **不能直接 `add(&cap_x)`**。做法：lambda 体首行把捕获值复制到栈局部（`auto _cap_x = this->cap_x;`）+ `add(&_cap_x)`——复制发生在 lambda 体内（栈），地址稳定。
  - 这比现状（Global 句柄，每变量一次全局根）多一次复制；收益 = 全局根从「每变量」降到「每帧」。
- **验收**：`scripts/f15_diff_baseline.ps1 -Group G4` + spawn/sync 样本；ASAN 模式跑 `example/used/1-6`（S1 的教训：ASAN 能抓 UAF）。

##### 4.4.4.1 S8 落地记录（2026-12-10）

**已切（G4 开启时）**：6 处 `_sp_this` init-capture + 3 处 `_sp_this_f` 物化 +
`crossThreadCaptureItem`/`crossThreadGlobalArg` 的 gcRoot 分支 + 调用形态自由变量实参。
形态：捕获项/形参改**内部名裸值**（`_sp_cap_<name>` / `_sp_this_raw`），lambda 体**首行**
`aura_rt::FrameSlot<decltype(<捕获项>)> <原名>(_rf_<id>, <捕获项>);` ⇒ 体内 `.get()` 消费零改动。
单点收口：`CodeGenerator::{g4Enabled, g4SlotVar, crossThreadCapName, crossThreadSlotDecls,
receiverSourceIsRooted, spawnThisCaptureItem, spawnThisSlotDecl, spawnThisHandleName}`（`CodeGen.cpp`）。

**前置条件（R1，逐点确认表见 `scripts/f15_s9_s8_step1_survey.md` §2.1）**：捕获源必须是
**外层活变量 / 外层入口句柄**（外层 `FrameSlot`/`GcRootHandle`/`ViewRoot` 持根）；且 spawn/sync 必在
sync 域内（线程形态编译期依赖 sync 块局部 `_stx`；协程形态 `requireSync()` 无域即 panic），
块尾 `wait_all` ⇒ 外层帧活到任务完成 ⇒ 「lambda 构造 → 体首行 add」窗口内有根。

**已知例外（保留 Global 句柄，不在 S8 覆盖）**：
- 🔴 **显式堆实参**（`StmtSpawn.cpp:685`，仅线程块形态 `spawn (ps) {...}` + 用户显式传堆类型实参）：
  实参是**任意表达式**（如 `spawn worker(mkThing())`），新对象只被该 Global 句柄持有 ——
  改「裸值 + 首行 add」会让窗口内**完全无根**，任何线程的 GC 都能回收 ⇒ 首行读 dead pointer。
  **正确性优先于覆盖率**，保留 Global；S9 或后续若引入「入队前外层临时根」再评估。
- **viewRoot 分支**（`crossThreadCaptureItem`/`crossThreadGlobalArg` 的 ViewRoot 路径）：
  视图是 `{fnPtr, self}` 复合值，`FrameSlot<T>` 只支持单指针槽（会把 fnPtr 当对象指针扫）⇒
  复合偏移追踪只能由 ViewRoot 承担，与 C 类 8 点保留 ViewRoot 一致。
- **裸 `this` 上下文**（`receiverSourceIsRooted()==false`，接口默认方法 / 视图 this）：
  `this` 无句柄/帧槽持有 ⇒ 窗口内无根 ⇒ 自动退回 Global。当前未找到可达 spawn 形态（防御性分支）。

**实测收益**（`example/used/5.aura`，G4 单开）：`GcRootScope::Global` 出现次数 **15 → 0**，
`_sp_cap_*` = 31、`FrameSlot<decltype(_sp_cap_*)>` = 16。

#### 4.4.5 S9：G3 名字集合删除 + 旧路径删除

##### 4.4.5.1 G3 删除面

- 4 个名字集合（`gcRootVarNames_`/`gcRootTypes_`/`viewRootVarNames_`/`viewRootTypes_`，129 处）：`rg -c` 归零。
- `IterVarGuard`（`CodeGen.h:1906-1925` 一带）删除（名字屏蔽无对象）。
- 旧发射点（97 处）全部删除；`handles.h` 保留 **Value + Global + ViewRoot 最小实现**（§9.7 目标）。
- **`genIdentifier` 简化**：去掉 `.get()` 分支（`ExprGen.cpp:392-399` 一带），变量直出。
- 🔵 **S7-B5 遗留（S9 必做，方案 E 的阶段性代价）**：S7-B5 用 `FrameSlot` 薄句柄切了 7 点
  （#28/#30/#33/#34/#38/#39/#41，见 §4.4.3.1），产物仍是 `x.get()` 形态、名字集合登记不变。
  S9 必须把这 7 点统一成**裸名 + `RootFrame::add`**（与其余 31 点同形），配套改动 3 处：
  1. 7 个发射点的声明：`FrameSlot<T> x(_rf_N, raw)` → `auto* x = raw; _rf_N.add((GcObject**)&x);`；
  2. `genIdentifier` 去掉 `.get()` 分支时，这 7 点的消费串同步改为裸名（届时已是**唯一**形态，无分派）；
  3. 删除 `runtime/gc/frame_slot.h` 与 `CodeGenerator::rootHandleDeclText`（届时无调用方）。
  ⚠️ **`StmtSpawn.cpp` 调用形态 spawn 的自由变量实参**（S7-B5 新轨包装成
  `GcRootHandle<T>(x.get(), Global)`）届时要复查：裸名化后 `.get()` 不存在，须回到「按值传裸指针
  + lambda 形参登记」口径（与 G1 形参已切点一致）。

##### 4.4.5.2 删除顺序（防一次性大爆炸）

1. 先删「发射点」（97 → 0，按组已切换）；
2. 再删「名字集合的写点」（129 → 0）；
3. 最后删「读点」与 `IterVarGuard`；
4. `handles.h` 只删 **CodeGen 专用辅助**；`Ref`/`Value`/`Global`/`ViewRoot` 四模式**全部保留**（`task.h:73-77`、`thread_pool.h:91-117` 依赖 Ref，见 §4.4.5.3）。`test/rt` 里仍用 `GcRootHandle` 的运行时测试保留（测的是 Global/Ref 语义，不随 CodeGen 删除）。

##### 4.4.5.3 `handles.h` 行数口径（P1-2 + P1-8 统一定稿）

| 文件 | 现状 | S9 目标 | 说明 |
| :--- | ---: | ---: | :--- |
| `runtime/gc/handles.h` | 116 | **实测行数**（预估 55–70），**不设 `≤40` 硬红线** | **四模式全保留**：`Ref`（`task.h:73-77`、`thread_pool.h:91-117` 依赖）+ `Value` + `Global` + `GcWeakHandleBase` + `ViewRoot`；S9 只删 **CodeGen 专用辅助**，不动 runtime 消费面 |
| `runtime/gc/root_frame.h`（新） | 0 | ≤ 100 | struct + inline 实现 |
| **合计（handles + root_frame）** | 116 | **≤ 140 目标、≤ 200 上限** | 「只留 Value/Global + 压到 ≤40」是**转移口径**（P1-2 已否）；实施时在 S9 回报贴逐文件实测行数，合计超 140 须给理由 |

> **为什么 Ref 必须保留（P1-2）**：`runtime/task.h:73-77`（协程帧内 `GcRootHandle<T>` 的 Ref 模式）、`runtime/thread_pool.h:91-117`、`test/rt/` 多处都按 `GcRootHandle` 的 Ref 构造使用；删 Ref 是 **runtime BREAKING**，超出本 plan 范围。§4.5.2 定的边界是「**只删 CodeGen 的发射面**」，`handles.h` 的实现面保留四模式最小集合。
> 因此原「handles 116 → ≤40」的估算**作废**（那是把行数转移到 `root_frame.h` 的错觉）；改为「删 CodeGen 专用辅助后的实测行数 + 分文件列出」，合计口径仅用于框定净增量。

#### 4.4.6 P0-2：feature-22 解阻点与消费面 API

**结论**：S5 完成即可解阻 feature-22；feature-22 需要的 API 只有 4 个：

| API | 签名 | feature-22 用途 |
| :--- | :--- | :--- |
| 构造 | `RootFrame()` | fiber 进入时建帧（`AuraContext` 寄存器根） |
| 登记 | `uint32_t add(GcObject**)` | 把 `AuraContext` 的 8 个寄存器槽地址交给帧；**返回值可忽略**（清槽用 `clear(idx)` 或整帧析构；CodeGen 侧不落槽号变量） |
| 清槽 | `void clear(uint32_t)` | fiber 退出/栈复用时清槽 |
| 计数 | `uint32_t count()` | 调试/断言 |

依据：`plan/feature-22-coroutine-fiber-context-draft.md:291-294`（「fiber 的寄存器根直接就是一个 `RootFrame`（8 个槽存 `&rbx`…&r15）」）、`:667`（「Phase C 的 fiber 寄存器根 = 一个只有 8 个槽的 RootFrame」）。**不需要** `migrateTo`（全局链）、**不需要** S6–S9 的 CodeGen 切换。⇒ 建议 feature-22 的 `blocked_by` 注释从「S5–S9」改为「S5」（评审报告 P0-2 已提）。

#### 4.4.7 文档错误修正（P2，随本 plan 提交时一并修 §9 的引述）

1. §9.3 路径：`runtime/gc/coro_snapshot.h`/`runtime/gc/logical_stack.h` → `runtime/`。
2. §9.3 断言数：40/12 → 41/13（`test_codegen_f15_ctx_guard.cpp:350`）。
3. §9.3 的「97 处」补窄口径命令（§4.3.2 A11）。
4. §9 末尾状态段（`feature-15-…md:294-298`）的「待评审，S1 可先行派发」→「S1–S4 已完成，§9 待评审」。
5. §9.2 的「S5 起不再适用 md5」→「S6 起」（S5 不接 CodeGen，md5 适用）。

### 4.5 影响分析

#### 4.5.1 受影响组件

| 组件 | 影响 | 标记 |
| :--- | :--- | :--- |
| `runtime/gc/root_frame.h`（新） | 新增头文件（header-only，~90 行） | 新增 |
| `runtime/gc/gc.h` | 新增 `frameRootsHead_`/`frameRootsM_` + 2 个 API + 末尾 include | 新增（不改既有成员语义） |
| `runtime/gc/roots.cpp` | 新增 `registerFrameRoot`/`unregisterFrameRoot`（~24 行） | 新增 |
| `runtime/gc/mark_sweep.cpp` | `scanRootsOnly` 插入「步骤 1.5」（~18 行） | 修改（并存期） |
| `runtime/gc/compact.cpp` | `updateAllReferences` 插入「步骤 1.5」（~18 行） | 修改（并存期） |
| `src/CodeGen/CodeGen.h` | `CodeGenConfig` +2 字段；`CodeGenerator` +`frameRoots_`/`rootGroups_`/`useFrameRoot` | 修改 |
| `src/CodeGen/DeclFun.cpp` / `DeclGen.cpp` / `Stmt*.cpp` / `Expr*.cpp` | 97 个发射点的双形态 | 修改（按组） |
| `src/main.cpp` | CLI 解析 `--use-frame-roots` / `--root-groups=`；两处 `cfg` 赋值 | 修改 |
| `test/rt/test_gc_root_frame.cpp`（新） | 9 个单测 | 新增 |
| `test/codegen/*` | 41 条断言更新/改写（§4.7.4） | 修改 |
| `scripts/f15_diff_baseline.ps1`（新） | 差分 harness | 新增 |
| `scripts/_f15_s9_samples/*.aura`（新） | 4 个 spawn/sync 样本 | 新增 |
| `runtime/CMakeLists.txt` / `test/CMakeLists.txt` | **不需要改**（GLOB 自动收，A17） | 无 |

#### 4.5.2 API / 契约变化

- **新增公开 API**（`GcHeap`）：`registerFrameRoot(RootFrame*)` / `unregisterFrameRoot(RootFrame*)`——但**只由 `RootFrame` 的 ctor/dtor 调用**（生成代码不直接调），属于「内部 API 公开化」，不构成用户面契约。
- **新增生成代码形态**：`aura_rt::RootFrame _rf_<id>;`（函数/闭包体首行）+ `aura_rt::RootFrame::Scope _rfScope_<blk>(_rf_<id>);`（每个 `opensScope` 块入口）+ `_rf_<id>.add((aura_rt::GcObject**)&var);`（发射点）——**块尾不生成任何语句**（守卫析构负责 `clearRange(mark, count())`）。产物形态变化仅在 `--use-frame-roots` 开启时；默认关闭 ⇒ 产物逐字不变（S1–S4 的 md5 基线继续有效）。
- **⚠️ BREAKING（仅 S9 完成后）**：`GcRootHandle<T>` 的 **Ref 模式明确保留**（`runtime/task.h:73-77`、`thread_pool.h:91-117`、`test/rt` 使用），`handles.h` 保留 **Ref/Value/Global + ViewRoot + GcWeakHandleBase** 的最小实现；**CodeGen 不再生成任何句柄**（只删发射面）。行数口径见 §4.4.5.3（不设 `handles.h` ≤40 硬红线）。⇒ **无 runtime BREAKING**。

#### 4.5.3 升级/降级兼容

- 升级：默认 `frameRoots=false` ⇒ 行为与 S4 完成态一致；打开开关即为实验态。
- 降级：删 `--use-frame-roots` 即回到旧路径；S9 删除旧路径前必须保留开关至少一个提交周期（§4.9 回退）。

### 4.6 边界条件处理策略（plan_rule §3 六类）

| 边界类别 | 具体条件 | 现状（证据） | 本 plan 处理 | 测试策略 |
| :--- | :--- | :--- | :--- | :--- |
| **输入边界** | 空帧（无 GC 变量） | 现状无 RootFrame | `RootFrame` 仅在有根时生成；空帧不生成（零成本） | 单测 `RootFrame_EmptyNoop` |
| | 槽数为 0 / 1 / 大量（>100） | — | vector 动态；GC O(count) | 单测（0/1/100 槽）+ 压测样本 |
| | 槽地址为 nullptr（未初始化） | — | mark/update 均先 `if (!slot) continue;`，再 `std::memcpy` 取值后 `if (!obj) continue`（P1-1：不直接 `*slot`） | 单测 `RootFrame_ClearSkips` |
| **状态边界** | 变量出块（槽地址悬垂） | `GcRootHandle` RAII 出块注销（`handles.h:44-50`） | **块级 `RootFrame::Scope` 守卫**（§4.4.2.2）：任何退出路径（含 `break`/`continue`/`return`/内层 catch）都析构清槽 | 产物 grep（守卫数）+ 差分 + 单测 `RootFrame_ReassignFollows` |
| | 协程挂起（帧不析构） | 协程帧堆分配（`task.h:166-175`） | 不 remove（§4.4.0.2） | 协程 + GC 压测样本 |
| | 跨线程析构（注册线程 ≠ 析构线程） | bug-72 已修（Global 根，`handles.h:37-38`） | 全局链 + mutex（§4.4.0.1） | 单测 `RootFrame_CrossThread` + ASAN |
| | fiber 迁移线程 | — | 全局链无需迁移（§4.4.0.3） | feature-22 的 fiber 探针（不在本 plan） |
| **外部依赖边界** | aurac 运行 cwd（`builtins/` 相对路径） | `f15_md5_baseline.ps1:8-9` 注释 | 差分脚本同样 `Push-Location $root`（`:94`） | 脚本内固定 cwd |
| | g++ 链接 `libaura_rt.a` | 差分脚本要跑 exe | 复用 `aurac` 不带 `-S` 的编译路径（`main.cpp:61` `stopAfterCpp`） | 脚本编译失败即 FAIL（不静默） |
| **资源边界** | 每帧 vector 分配失败（OOM） | — | `RootFrame()`/`add()` **不声明 `noexcept`**（P0-2）⇒ `std::bad_alloc` 正常抛到调用方，与现有分配失败同路径；**不引入新的 abort**（若声明 `noexcept`，抛出会 `std::terminate`，与本行矛盾）。析构/查询/clear 仍 `noexcept` | 单测（不测 OOM，记录为已知限制） |
| | 全局链过长（活跃协程多） | 现 `globalRoots_` 同量级 | GC 遍历 O(帧×槽)；S5 先正确性，性能阈值见 §4.9 | GC 压测样本 |
| **授权边界** | 不适用（编译器单机，无权限模型） | — | 不涉及 | — |
| **业务逻辑边界** | 同一变量既句柄又占槽 | — | 单点决策二选一（§4.4.2.3） | 产物断言：同变量不得同时出现两种形态 |
| | 视图变量（`ViewRoot`） | 14 处发射点（§4.3.3） | **本 plan 不清算 ViewRoot**：视图仍走 `ViewRoot`，不进帧槽（S9 保留最小实现） | 现有 41 条中的视图断言保留 |

### 4.7 测试方案

#### 4.7.1 S5 单测（清单见 §4.4.1.5，10 个用例）

- 文件：`test/rt/test_gc_root_frame.cpp`（新，自动被 `test/CMakeLists.txt:65-70` GLOB 收）。
- 运行：`.\test\build\aura_tests_rt.exe --filter=GcRootFrame`（`test/CMakeLists.txt:104` 的分类目标）。
- 期望：**10 passed / 0 failed**。
- **过滤语义（P1-6）**：`--filter=` 是 **suite 名精确匹配**，不是用例名前缀——`test/framework/test_main.cpp:44` 判定为 `if (!filter.empty() && t.suite != filter) continue;`。因此新测试的 **suite 名定为 `GcRootFrame`**（如 `TEST(GcRootFrame, RootFrame_EmptyNoop)`），用例名可任意（统一用 `RootFrame_` 前缀便于阅读，但不参与过滤）。

#### 4.7.2 差分 harness（P1-3）

**脚本**：新建 `scripts/f15_diff_baseline.ps1`（**不扩展** md5 脚本——md5 比「产物字节」，差分比「运行行为」，两者语义不同，混在一起会互相污染）。

**流程**：

```powershell
# 对每个样本 key：
# 1) 旧轨：无开关 → old.cpp + old.exe
#    .\build\aurac.exe <src> --cpp scripts\_f15_diff\out\<key>\old.cpp -o scripts\_f15_diff\out\<key>\old.exe
# 2) 新轨：带开关 → new.cpp + new.exe
#    .\build\aurac.exe <src> --use-frame-roots --root-groups=<groups> --cpp ...\new.cpp -o ...\new.exe
# 3) 运行两 exe（stdin 关闭/空），捕获 stdout/stderr/exit
# 4) 归一化 → 比较 → PASS/DIFF/COMPILE_FAIL
```

**比较字段白名单（P1-3 核心）**：

| 字段 | 是否比较 | 归一化规则 |
| :--- | :--- | :--- |
| `exit code` | ✅ | 原值 |
| `stdout` | ✅ | **删除以 `GC:` 开头的行**（`safepoint.cpp:491-506` 的 `gc_stats_string` 输出）；其余逐行 |
| `stderr` | ✅ | 删除以 `GC:` 开头的行；删除 `last=\d+\.\d+ms` 片段（若出现在非 GC 行） |
| `gc=` 计数 | ⚠️ 仅专项样本 | 默认**不比**（两套根表的内存布局不同 ⇒ 分配序列可能不同 ⇒ GC 次数可能不同）；仅在「固定 `gc_force_major()` 次数」的专项样本里比 |
| `last=` 耗时 | ❌ **禁比** | 抖动；归一化为 `<last>` 或直接丢弃 |
| 产物 `.cpp` 文本 | ❌ | 两轨必然不同（根表化改发射内容）；S6 不用 md5 |

**样本池（P1-3 第 4 点）**：复用 `scripts/f15_md5_baseline.ps1:59-72` 的 12 键（`b2_io_closure`、`p7_q3_implicit`、`p7_s4_w16`、`p6_b2_multi`、`H1`–`H7`、`H10`）+ **新增 4 个**（`scripts/_f15_s9_samples/`，覆盖 spawn/sync/闭包/match/GC 压测）：

```aura
// spawn_multi.aura（sync thread + spawn 三参 + io）
fun worker(io: Io, n: int, s: string) throws -> int { io.println(s); return n }
fun main(io: Io) throws {
    sync thread { let a = worker(io, 1, "a"); let b = worker(io, 2, "b") }
    io.println("done")
}
```

```aura
// coro_channel.aura（channel send/receive + sync）
fun producer(io: Io, ch: Channel<int>) throws { sync { ch.send(1); ch.send(2) } }
fun main(io: Io) throws {
    let ch = Channel<int>(4)
    sync { spawn producer(io, ch) }
    io.println("done")
}
```

```aura
// closure_match.aura（闭包 + match + Optional）
type P = { x: int, y: int }
fun main(io: Io) throws {
    let f = fun(a: int) -> int { return a + 1 }
    let p: P = { x = 1, y = 2 }
    match some(p) { some(v) => io.println("s"), none() => io.println("n") }
    io.println("f=1")
}
```

```aura
// gc_pressure.aura（循环分配 + 固定 gc_force 次数）
fun main(io: Io) throws {
    let i = 0
    while i < 200 { let s = "x" + str(i); i = i + 1 }
    gc_force()          // ⚠️ Aura 侧内置名是 gc_force()（builtins/builtin.aurai:13）
    io.println("ok")
}
```

> **⚠️ 名字核实（P2-3）**：C++ 侧函数是 `aura_rt::gc_force_major`（`runtime/gc/gc.h:771`），但 **Aura 语言侧的内置名是 `gc_force()`**（`builtins/builtin.aurai:13`：`fun gc_force() -> None ...`）——**两者不同名**，`.aura` 样本里必须写 `gc_force()`，写 `gc_force_major()` 会解析失败。

> 说明：以上 4 个样本在 S6 实施时创建（`plan` 只给内容，不落盘）；`spawn_multi`/`coro_channel` 的 `sync thread`/`Channel` 语法以 `READMEs/11-concurrency.md` 为准，若语义不符由实施者按实际语法微调（本 plan 的差分流程不依赖具体形态）。

#### 4.7.3 全量回归

| 项 | 命令 | 期望 |
| :--- | :--- | :--- |
| 编译器构建 | `cmake --build build` | rc=0 |
| 测试构建 | `cmake --build test/build` | rc=0 |
| 全量单测 | `.\test\build\aura_tests.exe` | **0 failed**（总数 ≥ 当前基线；先跑一次记基线） |
| 运行时 GC 压测 | `example/used/1-6.aura` 逐个 `aurac + exe` | 6/6 exit 0 |
| 产物 md5（S5） | `.\scripts\f15_md5_baseline.ps1` | **12/12 PASS** |
| 差分（S6+） | `.\scripts\f15_diff_baseline.ps1 -Group <Gx>` | **16/16 PASS**（12+4 样本） |

#### 4.7.4 41 条断言逐条表（P1-5，直接产出）

> ⚠️ **S7-B5 已更新（2026-12-10）**：下表标 **U**（「改为 add 形态」）的 #28/#30/#33/#34/#38/#39/#41 七行
> —— 实际采用的是**方案 E**（`FrameSlot`），断言改的是「`aura_rt::FrameSlot<T> name(_rf_` 正向 +
> `aura_rt::GcRootHandle<T> name(` 反向」，**不是** `add` 裸名形态。详见 §4.4.3.1 与
> `scripts/f15_s7b5_progress.md`。S9 裸名化时才改成 add 形态断言。

> 口径：`rg -n 'EXPECT_(CONTAINS|NOT_CONTAINS)\([^)]*GcRootHandle' test`（41 行 / 13 文件，2026-12-09 实测）。
> 处置代码：**U** = 更新为新形态；**K** = 保留（锁语义/负向）；**R** = 改写（计数/单源）。

| # | 文件:行 | 断言内容（摘要） | 类型 | 处置 | 具体改法 |
| ---: | :--- | :--- | :--- | :--- | :--- |
| 1 | `test/sema/test_sema_interfaces.cpp:181` | `NOT_CONTAINS "GcRootHandle<G>"` | 负向（视图禁根） | **K** | 根表化后仍不得出现 `GcRootHandle<G>` |
| 2 | `test_sema_interfaces.cpp:195` | 同上 | 负向 | **K** | 同上 |
| 3 | `test_sema_interfaces.cpp:209` | `"GcRootHandle<Comparable"` | 负向 | **K** | 同上 |
| 4 | `test/codegen/test_codegen_try.cpp:141` | `_u5err0.*` 5 槽的形态 | 正向（G5） | **U** | 改为断言 `_rf` 的 5 个 `add`（或 `.add((GcObject**)&_u5err0.kind)`） |
| 5 | `test_codegen_try.cpp:305` | `_hk(_k)` | 正向（G2 throw） | **U** | 改为裸变量 + `add` 形态 |
| 6 | `test_codegen_try.cpp:306` | `_hm(_m)` | 正向（G2） | **U** | 同上 |
| 7 | `test/compile_time/test_reflect_any.cpp:224` | `_any_p_x(x.v.p)` | 正向（G1 Any） | **U** | 改为 `add((GcObject**)&_any_p_x)` |
| 8 | `test/codegen/test_codegen_struct_type.cpp:100` | `_this(this, ThreadLocal)` | 正向（G1） | **R** | 保留「`_this` 存在」+ 改为槽登记断言（去掉 ThreadLocal 字面） |
| 9 | `test/sema/test_sema_optional.cpp:791` | `decltype(p_raw)> p` | 正向（G1） | **R** | 改为「`p` 被 add」/类型语义断言 |
| 10 | `test_codegen_iface_view.cpp:38` | `GcRootHandle<Iterator<int32_t>>` | 负向 | **K** | 视图禁根语义不变 |
| 11 | `test_codegen_iface_view.cpp:56` | `GcRootHandle<Stringer>` | 负向 | **K** | 同上 |
| 12 | `test_codegen_enum.cpp:304` | `GcRootHandle<Color*>` | 负向 | **K** | enum 值不是 GC 指针 |
| 13 | `test_codegen_enum.cpp:715` | `GcRootHandle<Color>` | 负向 | **K** | 同上 |
| 14 | `test_codegen_enum.cpp:792` | `GcRootHandle<Point*> _h{` | 正向（静态根） | **K** | enum 变体静态根**保留**（§4.3.3「非帧根」） |
| 15 | `test_codegen_enum.cpp:814` | `_h{[&]() -> P2* {` | 正向（静态根） | **K** | 同上 |
| 16 | `test_codegen_enum.cpp:818` | `NOT_CONTAINS _h{nullptr` | 负向 | **K** | 同上 |
| 17 | `test_codegen_enum.cpp:840` | `NOT_CONTAINS "GcRootHandle"`（body） | 负向 | **K** | 值语义体不含根 |
| 18 | `test_codegen_concurrency_gc.cpp:152` | `GcRootHandle<Point*>(p.get(), Global)` | 正向（G4） | **U** | 改为帧槽形态（G4 切换后） |
| 19 | `test_codegen_concurrency_gc.cpp:179` | `NOT_CONTAINS "x = GcRootHandle"` | 负向 | **K** | 不变 |
| 20 | `test_codegen_concurrency_gc.cpp:304` | `_ch(_ch_raw, ThreadLocal)` | 正向（G2） | **U** | 改为裸变量 + add |
| 21 | `test_codegen_concurrency_gc.cpp:332` | 同上 | 正向（G2） | **U** | 同上 |
| 22 | `test_codegen_concurrency_gc.cpp:664` | `_this(...ThreadLocal)` | 正向（G1） | **R** | 同 #8 |
| 23 | `test_codegen_concurrency_gc.cpp:682` | `_this(...Global)` | 正向（G1 协程） | **R** | 保留「协程接收者被登记」语义 |
| 24 | `test_codegen_concurrency_gc.cpp:740` | `_sp_this = GcRootHandle<Counter*>(...)` | 正向（G4） | **U** | 改为帧槽/捕获复制形态 |
| 25 | `test_codegen_concurrency_gc.cpp:808` | `NOT_CONTAINS GcRootHandle<Counter*>(this, Global)` | 负向 | **K** | 不变 |
| 26 | `test_codegen_concurrency_gc.cpp:864` | `Tree<GcString*>* t(t_raw, ...)` | 正向（G1 泛型） | **R** | 改为 add 形态 |
| 27 | `test_codegen_concurrency_gc.cpp:880` | `Tree<T>* t(t_raw, ...)` | 正向（G1） | **R** | 同上 |
| 28 | `test_codegen_concurrency_gc.cpp:895` | `Counter*> self(self_raw, ...)` | 正向（G1 ctor） | **R** | 同上 |
| 29 | `test_codegen_closure.cpp:251` | `decltype(x_raw)> x(x_raw, ...)` | 正向（G1 闭包形参） | **U** | 改为 add 形态 |
| 30 | `test_codegen_closure.cpp:819` | `NOT_CONTAINS "prefix = GcRootHandle"` | 负向 | **K** | 不变 |
| 31 | `test_codegen_closure.cpp:872` | `GcRootHandle<__closure_` | 正向（闭包对象） | **U** | 闭包对象根的形态（G2/包装类）改 |
| 32 | `test_codegen_closure.cpp:1012` | `CallableErased*> c(` | 正向（包装类） | **U** | 同上 |
| 33 | `test_codegen_closure.cpp:1016` | `CallableErased*> k(` | 正向 | **U** | 同上 |
| 34 | `test_codegen_closure.cpp:1431` | `CallableObj<task<GcString*>, int32_t>*> make` | 正向（C6 单源） | **K** | 锁「类型单源」语义，保留 |
| 35 | `test_codegen_closure.cpp:1432` | `NOT_CONTAINS 内层签名` | 负向 | **K** | 同上 |
| 36 | `test_codegen_f15_ctx_guard.cpp:350` | `GcRootHandle<__GcUClosure_0*> h(` | 正向（S1） | **U** | 改为 `RootFrame`/add 形态 |
| 37 | `test_codegen_generic.cpp:766` | `NOT_CONTAINS GcRootHandle<int32_t>` | 负向 | **K** | 值类型不得根化 |
| 38 | `test_codegen_generic.cpp:788` | `decltype(arr_raw)> arr(...)` | 正向（G2 列表） | **U** | 改为 add 形态 |
| 39 | `test_codegen_generic.cpp:814` | `decltype(_fv_0_val)> _fh_0_val(...)` | 正向（G2 字段） | **U** | 同上 |
| 40 | `test_codegen_coro.cpp:160` | `Calc*> _this(...Global)` | 正向（G1 协程） | **R** | 同 #23 |
| 41 | `test_codegen_b3.cpp:113` | `CallableObj<int32_t>*> f(` | 正向（包装类） | **U** | 改为 add 形态 |

- **计数断言补充**：`test_codegen_try.cpp:146` 的 `EXPECT_EQ(countOccurrences(impl, "aura_rt::GcRootHandle<decltype(_u5err0."), 5)` 必须**改为 5 次 `add`**（或在 S6 期间直接删除该计数断言，由差分测试覆盖）。
- **runtime 侧 `handles.h` 使用者**（纳入 R3 范围，逐条处置）：
  | 文件:行 | 用途 | 处置 |
  | :--- | :--- | :--- |
  | `runtime/task.h:73-77` | promise 5 个 `optional<GcRootHandle>`（懒激活 Ref） | **保留**（runtime 内部，不随 CodeGen 删除） |
  | `runtime/thread_pool.h:91-117` | `GroupErrorSlot` 5 个 Global 句柄 | **保留** |
  | `runtime/builtin/iterator.h:83/171/220/227/273/315/321/401/403` | 迭代器/ViewRoot 内嵌句柄 | **保留**（ViewRoot 最小实现） |
  | `runtime/builtin/mutex.h:107/211/272/316` | 锁的自持根 | **保留** |
  | `runtime/builtin/string.cpp`（多处） | intern 池 / 临时保护 | **保留** |
  | `test/rt/*`（`test_enum_variant` 等） | 运行时用 `GcRootHandle` 保活 | **保留**（测全局/Ref 语义） |

#### 4.7.5 消融探针（证明「改动就是根表化，不是顺带修行为」）

- **S5 消融**：把 `scanRootsOnly`/`updateAllReferences` 的「步骤 1.5」临时注释掉 → 跑 RootFrame 单测，应**全部失败**（槽不被扫描/写回）→ 恢复。证明新代码路径真的生效。
- **S6 消融**：同一 S6 提交，把 `--root-groups=G1` 改为 0 → 产物应与关闭开关**逐字一致**（`f15_md5_baseline.ps1` 12/12 PASS）→ 证明开关是纯门控、无副作用。

### 4.8 实施顺序与验收判据

#### 4.8.0 验证手段边界（P1-7）

| 段 | 产物 | 判据 |
| :--- | :--- | :--- |
| **S5** | 不变（不接 CodeGen） | **md5**（`f15_md5_baseline.ps1` 12/12）+ RootFrame 单测 10/10 |
| **S6–S9** | 必然变 | **差分**（`f15_diff_baseline.ps1` 16/16）+ 全量单测 0 failed + `used/1-6` 6/6 |

#### 4.8.1 S5（可独立提交）

**步骤**：
1. 新增 `runtime/gc/root_frame.h`（§4.4.0.4 骨架）。
2. `gc.h` 加成员/API/末尾 include（§4.4.1.1）。
3. `roots.cpp` 加 register/unregister（§4.4.1.2）。
4. `mark_sweep.cpp` 插入步骤 1.5（§4.4.1.3）。
5. `compact.cpp` 插入步骤 1.5（§4.4.1.4）。
6. 新增 `test/rt/test_gc_root_frame.cpp`（10 用例）。
7. 写探针 `scripts/_f15_s9_probe/root_frame_probe.cpp`（不进构建）。

**验收命令与期望数字**：

```powershell
cmake --build build                                    # rc=0
cmake --build test/build --target aura_tests_rt        # rc=0
.\test\build\aura_tests_rt.exe --filter=GcRootFrame    # 期望 10 passed / 0 failed
.\scripts\f15_md5_baseline.ps1                         # 期望 12/12 PASS（产物不变）
rg -c 'RootFrame' src/CodeGen                          # 期望 0（S5 不接 CodeGen）
rg -n 'frameRootsHead_' runtime/gc                     # 期望 6 处（gc.h 2 + roots.cpp 4）
```

#### 4.8.2 S6（可独立提交）

**步骤**：
1. `CodeGenConfig` +2 字段；`CodeGenerator` +`frameRoots_`/`rootGroups_`/`useFrameRoot`。
2. `main.cpp` 选项解析 + 两处 `cfg` 赋值。
3. 生成骨架：帧声明（5 个入口 + 闭包体）+ G1 发射点双形态（先只切 G1）。
4. `genBlock` 的块级 `RootFrame::Scope` 守卫（构造记 `mark=count()`、析构 `clearRange(mark,count())`）。
5. 新脚本 `scripts/f15_diff_baseline.ps1` + 4 个样本。
6. 更新 41 条断言中 G1 相关的（#8/#9/#22/#23/#26–#29/#40 等）。

**验收命令与期望数字**：

```powershell
cmake --build build                                          # rc=0
.\scripts\f15_diff_baseline.ps1 -Group G1                    # 期望 16/16 PASS
.\scripts\f15_md5_baseline.ps1                               # 期望 12/12 PASS（默认关闭时产物不变）
.\test\build\aura_tests.exe                                  # 期望 0 failed
rg -c 'useFrameRoot' src/CodeGen                             # ≥ 12（G1 发射点均过单点决策）
```

#### 4.8.3 S7（G2/G5，可独立提交）

```powershell
.\scripts\f15_diff_baseline.ps1 -Group G2                    # 16/16 PASS
.\scripts\f15_diff_baseline.ps1 -Group G5                    # 16/16 PASS
.\test\build\aura_tests.exe                                  # 0 failed
rg -c 'aura_rt::GcRootHandle<' src/CodeGen                   # 从 97 → ≤ 60（G1+G2+G5 已切）
```

#### 4.8.4 S8（G4）

```powershell
.\scripts\f15_diff_baseline.ps1 -Group G4                    # 16/16 PASS（含 spawn/sync 样本）
# ASAN（验证跨线程根无 UAF；按 AGENTS.md §七 的实测绕法：先 UCRT64 生成 .cpp 再 ASAN 编译）
.\ASAN_Test.ps1 scripts\_f15_s9_samples\spawn_multi.cpp      # rc=0，无 AddressSanitizer 特征
rg -c 'aura_rt::GcRootHandle<' src/CodeGen                   # ≤ 30
```

#### 4.8.5 S9（G3 删除 + 旧路径删除）

```powershell
rg -c 'gcRootVarNames_|gcRootTypes_|viewRootVarNames_|viewRootTypes_' src/CodeGen   # 期望 0
rg -c 'aura_rt::GcRootHandle<|aura_rt::ViewRoot<' src/CodeGen                        # 期望 ≤ 8
rg -c 'lastClosure' src/CodeGen                                                      # 期望 0（S2 已删）
wc -l runtime/gc/handles.h runtime/gc/root_frame.h                                   # handles = 实测（预估 55–70）、root_frame ≤ 100、合计 ≤ 140 目标（见 §4.4.5.3；不设 handles ≤ 40 硬红线）
.\test\build\aura_tests.exe                                                          # 0 failed
.\scripts\f15_md5_baseline.ps1                                                       # 12/12 PASS（S9 后产物稳定，md5 重新基线）
```

> S9 完成后「差异测试」仍保留：`f15_diff_baseline.ps1` 的 old 轨改为「S9 前最后一次基线产物」，作为长期回归锚点。

### 4.9 风险与回退

| 风险 | 概率/影响 | 对策 | 回退 |
| :--- | :--- | :--- | :--- |
| **R1 槽未清 / 提前退出必漏**（槽地址悬垂 → GC 写回别人的栈位 → 栈破坏/段错误） | 中/高 | **P0-1 定稿后闭合**：块尾语句方案（只覆盖直线路径）已被否决，改用块级 `RootFrame::Scope` 守卫（§4.4.2.2），`break`/`continue`/`return`/内层 catch 全覆盖；`mark_` 取运行期 `count()` ⇒ 分支错位亦免疫。**残留风险只剩「守卫构造点整段漏发」**，由产物 grep + 差分 harness + ASAN 压测兜底 | 关开关回旧路径 |
| **R2 全局链锁竞争**（每帧一次 mutex） | 低/中 | 先正确性；压测 `example/used` 的 GC 统计（`gc=`/`last=` 只作参考，不作验收） | P2 两级链（§4.4.0.1 方案 D） |
| **R3 41 条断言更新量大** | 高/中 | §4.7.4 逐条表；按组更新（S6 只改 G1 相关） | 单组回退 |
| **R4 spawn/sync 样本缺失** | 中/中 | §4.7.2 新增 4 样本；先于 S6 落地 | 差分只能覆盖 12 键（记录为已知限制） |
| **R5 `_tasks` 容器** | 低/低 | 不触碰（`sync_context.h:76` 无根化，§9.8-R5） | — |
| **R6 `ViewRoot` 语义** | 中/中 | 本 plan **不清算 ViewRoot**（保留 14 处）；视图变量不进帧槽 | 保留现状 |
| **R7 协程挂起时帧链增长** | 低/低 | 全局链长度 = 活跃帧数；与 `globalRoots_` 同量级；GC 遍历 O(帧×槽) | 无（可接受） |
| **R8 fiber 栈复用未析构帧** | 低/中 | 在 plan 写明契约（§4.4.0.3 例外）；feature-22 负责栈生命周期 | feature-22 侧修 |
| **R9 与 `f15-impl` 的 bug-134 改动冲突** | 中/低 | 本 plan 只写 `plan/`；实施时以当时源码行号为准（§4.3.2 表会随 bug-134 合并小幅漂移） | 实施前复跑 A11/A12 命令校准 |

### 4.10 开放问题

**无。** 本 plan 已对评审的 P0/P1 全部给出具体设计；实施期唯一的不确定性是「bug-134 合并后少量行号漂移」（§4.9-R9），但所有改动点均以「函数名 + 命令」定位，不依赖绝对行号。

---

**附：本 plan 与评审报告的闭合对照**

| 评审项 | 本 plan 章节 | 状态 |
| :--- | :--- | :--- |
| P0-1 `RootFrame` 帧归属/链头语义 | §4.4.0（链头=全局链；insert/remove 时机；协程挂起不 remove；跨线程/fiber 无迁移；与 coro_snapshot 无关） | ✅ 闭合 |
| P0-2 feature-22 解阻点 | §4.4.6（S5 即可；4 个 API） | ✅ 闭合 |
| P1-3 差分 harness | §4.4.2.1/§4.7.2（脚本、白名单、样本池、双轨） | ✅ 闭合 |
| P1-4 开关粒度二维 | §4.4.2.1（CLI × 组级位掩码；单点决策） | ✅ 闭合 |
| P1-5 41 条断言表 | §4.7.4（41 行逐条 + runtime 使用者表） | ✅ 闭合 |
| P1-6 `_rf.clear` 规则/漏发检测 | §4.4.2.2（块级 `Scope` 守卫 + 差分/ASAN 判据） | ✅ 闭合（P0-1 终稿：守卫析构清 `[mark,count())`） |
| P1-7 S5 验证口径 | §4.8.0（S5 md5 / S6+ 差分） | ✅ 闭合 |
| P1-8 handles.h 行数合计口径 | §4.4.5.3（分文件实测；Ref 保留；合计 ≤140 目标 / ≤200 上限） | ✅ 闭合（与 P1-2 一并定稿） |
| P2 两级链降级/探针/文档修正 | §4.4.0.1（方案 D 备选）、§4.4.1.5（探针）、§4.4.7（文档修正） | ✅ 已纳入 |

---

## 附录 A：实施检查清单（每步「进入 / 退出 / 必跑 / 回退」）

> 供实施子 Agent 逐条打勾；任何一条不满足不得进入下一步。

### A.1 S5（运行时 + 单测）

| 检查项 | 判据 |
| :--- | :--- |
| 进入条件 | S4 已完成（`FunctionGenContext` 参数式在盘）；评审报告 changes_requested 已按本 plan 闭合 |
| 必读 | `gc.h:561-570/611-612`（三链）、`roots.cpp:33-52/145-156`、`mark_sweep.cpp:71-175`、`compact.cpp:386-494` |
| 改动文件 | 新增 `runtime/gc/root_frame.h`；改 `gc.h`（成员+API+末尾 include）、`roots.cpp`（register/unregister）、`mark_sweep.cpp`（步骤 1.5）、`compact.cpp`（步骤 1.5） |
| 退出条件 | `cmake --build build` rc=0；`aura_tests_rt --filter=GcRootFrame` = 10/10；`f15_md5_baseline.ps1` = 12/12；`rg -c 'RootFrame' src/CodeGen` = 0 |
| 回退 | 删除 `root_frame.h` + 回退 4 个文件（单个 commit，`git revert` 即可） |
| 提交信息建议 | `feat(gc): S5 RootFrame 帧级根表运行时（GC 两阶段 + 单测，未接 CodeGen）` |

### A.2 S6（双轨 + G1）

| 检查项 | 判据 |
| :--- | :--- |
| 进入条件 | S5 已验收（10/10 + 12/12） |
| 改动文件 | `CodeGen.h`（配置+成员）、`main.cpp`（CLI）、`DeclFun.cpp`/`DeclGen.cpp`（G1 双形态）、`StmtGen.cpp`（genBlock 块级 `Scope` 守卫）、新脚本 `f15_diff_baseline.ps1`、4 个样本 |
| 退出条件 | `f15_diff_baseline.ps1 -Group G1` = 16/16；`f15_md5_baseline.ps1` = 12/12（关闭时）；`aura_tests` 0 failed |
| 回退 | 开关默认关（产物不变）；删除 `--use-frame-roots` 解析即退回 |
| 提交信息建议 | `feat(codegen): S6 根表双轨开关 + G1 形参/接收者切换（差分 16/16）` |

### A.3 S7（G2/G5）

| 检查项 | 判据 |
| :--- | :--- |
| 进入条件 | S6 已验收（G1 差分 16/16） |
| 改动文件 | 46 个 G2 发射点（§4.4.3 表，按 A/B/C 类分批）+ 10 个 G5 点（`StmtSync.cpp:60-64`、`StmtTry.cpp:47-51`） |
| 退出条件 | `f15_diff_baseline.ps1 -Group G2` / `-Group G5` 各 16/16；`rg -c 'aura_rt::GcRootHandle<' src/CodeGen` ≤ 60 |
| 回退 | 组级掩码关掉对应组（同一二进制，无需重编） |
| 提交信息建议 | `feat(codegen): S7 G2 表达式临时根 + G5 错误槽切换（差分 16/16）` |

### A.4 S8（G4）

| 检查项 | 判据 |
| :--- | :--- |
| 进入条件 | S7 已验收（G2/G5 差分 16/16） |
| 改动文件 | `StmtSpawn.cpp:57/144/242/299/400/624`（`_sp_this`）、`:765-786`（`crossThreadCaptureItem`/`GlobalArg`）、`StmtSync.cpp:286/441/463` |
| 退出条件 | `f15_diff_baseline.ps1 -Group G4` = 16/16（含 4 个 spawn/sync 样本）；ASAN `spawn_multi.cpp` rc=0 无 ASAN 特征 |
| 回退 | 组级掩码关 G4（退回 Global 句柄） |
| 提交信息建议 | `feat(codegen): S8 G4 跨线程捕获改帧级 Global（差分 16/16 + ASAN）` |

### A.5 S9（G3 删除 + 旧路径）

| 检查项 | 判据 |
| :--- | :--- |
| 进入条件 | S8 已验收（G4 差分 16/16） |
| 改动文件 | 97 个旧发射点清零；4 个名字集合（129 处）清零；`IterVarGuard` 删除；`handles.h` 瘦身 |
| 退出条件 | §4.8.5 的 6 条命令全绿（`gcRoot*`=0、`GcRootHandle<`≤8、handles 实测 + root_frame ≤100 合计 ≤140 目标、全量 0 failed、md5 重基线） |
| 回退 | S9 前打 tag；`handles.h` 瘦身单独 commit，可独立 revert |
| 提交信息建议 | `refactor(codegen): S9 删 G3 名字集合与旧根化路径（handles.h 瘦身）` |

---

## 附录 B：关键决策摘要（一句话 + 理由）

| # | 决策 | 理由 |
| :--- | :--- | :--- |
| 1 | `RootFrame` 登记到**全局侵入链**（非 TLS/两级链） | 协程跨线程恢复、fiber 迁移均无需 migrate；与 `globalRoots_` 同构（`gc.h:611-612`） |
| 2 | 协程挂起**不 remove** 帧 | 帧在堆上存活（`task.h:166-175`）；remove 会导致挂起期漏标 |
| 3 | `RootFrame` 用 `std::vector<GcObject**>`（非定长） | 免编译期 rootCount 统计；无越界 abort；GC 只在 STW 遍历，无并发 |
| 4 | 块级 `RootFrame::Scope` 守卫（构造记 `mark=count()`，析构 `clearRange(mark,count())`），不用块尾语句 | 覆盖 `break`/`continue`/`return`/内层 catch 的提前退出（块尾语句必漏 ⇒ 悬垂栈地址被 GC 写回 = 栈破坏）；`mark` 取运行期 `count()` 亦免疫分支错位（P0-1） |
| 5 | 组级开关用**运行期位掩码**（非宏） | 差分 harness 需要同一二进制生成两套产物 |
| 6 | 视图 `ViewRoot` **本 plan 不清算** | 视图值语义（`.get()` 重建）与根槽正交；S9 保留最小实现 |
| 7 | 差分只比「用户 stdout + exit + 稳定 stderr」 | GC 统计 `gc=`/`last=` 天然不稳定（`safepoint.cpp:491-506`） |
| 8 | S5 用 md5、S6 起用差分 | S5 产物不变；S6 起产物必然变（§4.8.0） |
| 9 | feature-22 解阻点 = **S5** | 其寄存器根只需 8 槽 `RootFrame`（draft :291-294/:667），不依赖 CodeGen 切换 |
| 10 | 不删 `GcRootHandle` 的 Ref/Value 实现 | runtime 内部（`task.h:73-77`/`thread_pool.h:91-117`）与 `test/rt` 仍用；只删 CodeGen 发射面 |

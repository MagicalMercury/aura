# feature-15 · Phase S1 实施方案：`lastClosure*` 信号族 RAII 泄漏止血

| 项 | 值 |
|---|---|
| 计划标题 | f15/S1 —— 闭包信号族「进入函数保存 + 重置 + 退出恢复」RAII 屏障 |
| 作者 | lead（鲸鱼娘） |
| 日期 | 2026-12-05 |
| 所属特性 | `issues/features/feature-15-codegen-state-machine-refactor.md` §8.3 的 **S1** |
| 涉及模块 | `src/CodeGen/`（`CodeGen.h` / `DeclFun.cpp` / `DeclGen.cpp` / 新增 Guard 头） |
| 验证手段 | **产物 md5 逐字一致**（S1 属 S1–S4 段，见 f15 §9.2） |
| 取证 | [`scripts/f15_s1_research_findings.md`](../scripts/f15_s1_research_findings.md)（161 行） |

---

## 1. 目标（Objectives）

给 CodeGen 的 6 个闭包信号成员加一层 **RAII 屏障**：进入「用户可见的函数体生成」时**保存旧值并重置为默认**，
退出时**恢复旧值**。使这些信号的作用域从「跨函数的 CodeGen 成员」收窄为「单次函数体生成」，
在不改变任何现有测试样本产物的前提下，为后续 S2/S3 的正式消除铺路。

**本阶段不做**（重要定界）：
- ❌ 不改「消费后不清空」的 12 个读点（那是 S2/S3 的领地，清理它们必然改变行为）
- ❌ 不删除任何成员（S2 才删）
- ❌ 不改 `genFunExpr` / `genGcUClosure` / `genFunExprCallableObj` 的**表达式级**回填（见 §4.3 的红线）

---

## 2. 现状摘要（已核，取证 2026-12-05）

### 2.1 信号族实际是 **6 个**成员（f15 §8.2 的「4 个」漏了后两个）

| 成员 | 声明 | 语义 | 写点 | 读点 |
|---|---|---|---|---|
| `lastClosureIsCoro_` | `CodeGen.h:1199` | 旧路径闭包是否协程 | ExprClosureOldPath:522（置 false）；DeclFun:66/588（重置） | StmtLet:429（消费即清）、:733、:1013 |
| `lastClosureIsCoroTask_` | `CodeGen.h:1205` | 新路径 CallableObj 闭包是否协程 | ExprClosureCallableObj:495、ExprClosureOldPath:523 | StmtLet:436（**唯一消费即清**） |
| `lastClosureIsGcU_` | `CodeGen.h:1220` | F 形态闭包标记 | ExprClosureOldPath:524 | StmtLet:665、:738（**均不清**）、:911（单点收尾） |
| `lastClosureGcUBase_` | `CodeGen.h:1221` | F 闭包实例化后 C++ 类型 | ExprClosureOldPath:525 | StmtLet:665、:738、:911（单点收尾） |
| `lastClosureCppBaseIsCoro_` | `CodeGen.h:1260` | 新路径闭包基类是否协程 | ExprClosureCallableObj:497、ExprClosureArgs:402 | StmtLet:743、:759、:1016（**均不清**） |
| `lastClosureCppBase_` | `CodeGen.h:1261` | 新路径闭包基类 C++ 类型 | ebd. | StmtLet:743、:759、:1016（**均不清**） |

### 2.2 泄漏的根因（取证 L7 结论）

- **逻辑作用域 = 单条 `let`/`const` 绑定**（生成点回填 → `genLetStmt` 消费）；
- **物理作用域 = `CodeGenerator` 成员**（跨语句、跨函数存活）；
- ⇒ 二者不一致。**12 个「消费后不清空」的读点**（7 个代码位置：`StmtLet:665/733/738/743/759/1013/1016`）
  使残留值被下一个函数/下一条语句读到。

### 2.3 现有重置是**局部补丁**，覆盖不全

| 位置 | 现状 |
|---|---|
| `genFunDecl` | 入口重置（`DeclFun.cpp:66`）+ 末尾重置（`:267-268`） |
| `genMethodDecl` | **仅入口**重置（`:588`） |
| `genConstructor`（`:869`） | **无** |
| `genMainEntry`（`:1009`） | **无** |
| 接口默认方法（`DeclGen.cpp:305-363`） | **无** |
| `generate()` 的 thunk 循环（`CodeGen.cpp:654-710`） | 唯一成对 save/restore，但**只救 `CppBase_`/`CppBaseIsCoro_`**（因为该路径只写这两个，取证 L4） |

### 2.4 缺口

1. 覆盖不全（3 个函数体入口零重置）；
2. 语义不一致（有的只重置不复原 ⇒ 嵌套生成时破坏外层状态）；
3. **无 md5 基线机制**（取证 M3：全仓 `*.ps1` grep `md5|Get-FileHash` 零命中）；
4. 无专属单测能区分「有/无泄漏」（取证 M2）。

---

## 3. 变更设计（Proposed Changes）

### 3.1 新增 `ClosureSignalGuard`（`src/CodeGen/ClosureSignalGuard.h`）

先例：`IterVarGuard`（`CodeGen.h:1786-1805`）、`ReturnValueCtxGuard`（`StmtControl.cpp:15-20`）——
都是「构造保存旧值 / 析构恢复」，本 Guard 沿用同一形态。

```cpp
// src/CodeGen/ClosureSignalGuard.h
#pragma once
#include <string>
#include "CodeGen.h"   // 或前向声明 + 在 .cpp 里用（见 §3.4 的 TU 归属）

namespace aura {

// RAII：把 6 个「跨函数闭包信号」的作用域收窄到「一次函数体生成」。
//   · 构造：保存 6 个旧值 → **重置为默认**（保持现状「进入函数从干净状态开始」的语义）
//   · 析构：恢复 6 个旧值（嵌套生成时外层状态不丢）
struct ClosureSignalGuard {
    CodeGenerator& cg_;

    // 旧值快照（6 个）
    bool        isCoro_      = false;
    bool        isCoroTask_  = false;
    bool        isGcU_       = false;
    std::string gcUBase_;
    bool        cppBaseIsCoro_ = false;
    std::string cppBase_;

    explicit ClosureSignalGuard(CodeGenerator& cg) : cg_(cg) {
        // ① 保存
        isCoro_        = cg_.lastClosureIsCoro_;
        isCoroTask_    = cg_.lastClosureIsCoroTask_;
        isGcU_         = cg_.lastClosureIsGcU_;
        gcUBase_       = cg_.lastClosureGcUBase_;
        cppBaseIsCoro_ = cg_.lastClosureCppBaseIsCoro_;
        cppBase_       = cg_.lastClosureCppBase_;
        // ② 重置为默认（等价于现状的入口重置，但覆盖全部 6 个）
        cg_.lastClosureIsCoro_        = false;
        cg_.lastClosureIsCoroTask_    = false;
        cg_.lastClosureIsGcU_         = false;
        cg_.lastClosureGcUBase_.clear();
        cg_.lastClosureCppBaseIsCoro_ = false;
        cg_.lastClosureCppBase_.clear();
    }

    ~ClosureSignalGuard() {
        // ③ 恢复（栈式：RAII 天然支持嵌套）
        cg_.lastClosureIsCoro_        = isCoro_;
        cg_.lastClosureIsCoroTask_    = isCoroTask_;
        cg_.lastClosureIsGcU_         = isGcU_;
        cg_.lastClosureGcUBase_       = gcUBase_;
        cg_.lastClosureCppBaseIsCoro_ = cppBaseIsCoro_;
        cg_.lastClosureCppBase_       = cppBase_;
    }

    ClosureSignalGuard(const ClosureSignalGuard&)            = delete;
    ClosureSignalGuard& operator=(const ClosureSignalGuard&) = delete;
};

} // namespace aura
```

### 3.2 落点（5 处，全部是「用户可见的函数体生成」入口）

| # | 位置 | 动作 | 备注 |
|---|---|---|---|
| **P1** | `genFunDecl`（`DeclFun.cpp`，现状 :66 入口重置 + :267-268 末尾重置） | Guard 替换**入口重置**；**删除末尾重置**（由 Guard 析构恢复） | 等价性：顶层顺序生成时旧值为默认 ⇒ 与现状一致 |
| **P2** | `genMethodDecl`（`DeclFun.cpp:588` 仅入口） | 同上：Guard 替换入口重置 | 新增「恢复」能力 |
| **P3** | `genConstructor`（`DeclFun.cpp:869`） | **新增** Guard | 现状零重置 |
| **P4** | `genMainEntry`（`DeclFun.cpp:1009`） | **新增** Guard | 现状零重置 |
| **P5** | 接口默认方法（`DeclGen.cpp:305-363`） | **新增** Guard | 现状零重置 |

### 3.3 🔴 红线：**不得**包住表达式级生成

`genFunExpr` / `genGcUClosure` / `genFunExprCallableObj` **不能**加 Guard ——
它们在里面**回填**信号，供外层 `genLetStmt` 消费（`StmtLet.cpp:429-438 / 665-680 / 738-762`）。
若在表达式级加 Guard，回填值会在返回时被恢复 ✗ ⇒ **外层拿不到信号，功能直接坏掉**。

> 判据（自查）：Guard 只能出现在「函数体 `genBlock` 之前、函数出口处」的位置；
> 禁止出现在任何返回 `void/string` 的表达式生成函数里。

### 3.4 TU 归属

Go 形式：**header-only + `inline` 无需**（struct 定义在头里，成员函数隐式 inline）。
`CodeGen.h` 已被所有 `.cpp` include ⇒ 直接放在 `CodeGen.h` 末尾更省事（零新增文件、零 CMake 改动），
**推荐**：在 `CodeGen.h` 的 `namespace aura` 末尾追加该 struct（与 `IterVarGuard` 同处）。
若担心 `CodeGenerator` 未定义完整：Guard 的成员函数体需要访问 `CodeGenerator` 成员 ⇒ 放在 `CodeGenerator` 类**之后**（文件末尾）。

---

## 4. 影响分析（Impact Analysis）

### 4.1 受影响组件

| 组件 | 改动 |
|---|---|
| `CodeGen.h` | 末尾追加 `ClosureSignalGuard`（约 40 行） |
| `DeclFun.cpp` | P1/P2 替换现有重置为 Guard；P3/P4 新增 Guard |
| `DeclGen.cpp` | P5 新增 Guard |
| 其余 CodeGen 文件 | **零改动** |

### 4.2 ⚠️ BREAKING

**无 Aura 语义变更**。若产物 md5 发生变化，则**必须逐条归因**（见 §6.3）：
- 若变化 = **修掉了泄漏**（某函数不再消费上一函数的残留信号）⇒ **接受**，并更新基线
- 若变化 = **引入了错位**（某函数本该看到外层信号却看不到）⇒ **回退**

### 4.3 回退

删除 Guard 的三处替换 + 两处新增，恢复原有重置点 ⇒ 完全回到现状。

---

## 5. 边界条件处理策略

| 类别 | 边界条件 | 现状 | 本方案 | 测试 |
|---|---|---|---|---|
| **输入** | 空函数体 | 无信号 | Guard 保存/重置/恢复均为常数操作，无副作用 | 全量回归 |
| **状态** | **嵌套生成**（闭包体内再生成闭包） | 内层生成看到外层残留 ⇒ 泄漏 | RAII 栈式：内层 Guard 恢复外层值 | 构造嵌套闭包样本（见 §6.1-N3） |
| | **递归生成**（自引用） | 同上 | RAII 天然支持 | 同上 |
| | 生成过程抛异常（内部 assert） | 现状：成员残留 | RAII 析构仍执行（栈展开） | 不测（内部错误路径） |
| **外部依赖** | 无 | —— | —— | —— |
| **资源** | Guard 持 2 个 `std::string` 拷贝 | —— | 每层函数生成 2 次字符串构造（可忽略） | 性能不测 |
| **授权** | 不适用 | —— | —— | —— |
| **业务逻辑** | 顺序：**不得**改变任何合法信号传递 | 见 §2.2 | Guard 只包「函数体边界」，函数内的「回填 → 消费」路径**原样保留** | md5 + 全量回归 |

---

## 6. 测试计划

### 6.1 ⚠️ 前置：**先建 md5 基线**（当前不存在）

取证 M3 确认全仓无 md5 基线机制。S1 验收依赖它 ⇒ **新脚本是 S1 的第 0 步**。

- **新脚本**：`scripts/f15_md5_baseline.ps1`
  - 输入：固定样本集（`.aura` 列表，硬编码在脚本里）
  - 动作：`aurac` 编译每个样本 → 收集生成的 `.cpp` → 计算 `Get-FileHash -Algorithm MD5`
  - 输出：`scripts/_f15_md5/baseline.json`（首次 `-Save`）+ 对比模式（默认）报告 diff
  - 注意：`aurac` 必须在**项目根**运行（`builtins/` 相对 cwd 解析）
- **样本集**（取证 M3 推荐，全部在 `scripts/`，不碰 `example/`）：
  1. `f21_p6_b2_probe_io_closure_baseline.aura` —— 闭包 baseline
  2. `f21_p7_q3_implicit_tparam.aura` —— F 泛型闭包
  3. `f21_p7_s4_w16_lib.aura` + `f21_p7_s4_w16_main.aura` —— record 方法 + thunk
  4. `f21_p6_b2_multi/{aaa,main}.aura` —— 多模块
  5. **N3（新增，必须）**：方法默认参数闭包（bug-81 触发形态）+ 嵌套闭包 ⇒ 覆盖两条泄漏路径

### 6.2 单元测试

- 无专属单测可写（CodeGen 是文本生成，断言产物即测试）。
- **新增**：`test/codegen/test_codegen_closure.cpp` 追加 1 条
  **`ClosureSignal.NoLeakAcrossFunctions`**：生成两个连续函数，断言第二个函数的产物**不含**
  第一个函数的闭包类型名（这是唯一能区分有/无泄漏的断言）。

### 6.3 集成 / 回归

| 项 | 判据 |
|---|---|
| md5（主判据） | 全部样本产物 md5 **逐字一致**（除 6.1 新增样本外） |
| 若 md5 变 | **逐条归因**：列出「哪个样本、哪个函数、哪一行变了、变化是修复还是错位」 |
| 全量单测 | `aura_tests` **0 failed**（当前基线 1945/1945） |
| 端到端 | `example/used/1-6.aura` 6/6 |
| 编译域 | `example/compile.cmd` + `test.exe` rc=0（`test.aura` **不改**，md5 红线） |

---

## 7. 实施步骤（有序）

| 步 | 内容 | 判据 | 回退 |
|---|---|---|---|
| **S1-0** | 建 `scripts/f15_md5_baseline.ps1` + 新增 N3 样本（默认参数闭包 + 嵌套闭包）+ 落基线 | 基线 json 生成、可重复比对 | 删脚本与样本 |
| **S1-1** | `CodeGen.h` 末尾加 `ClosureSignalGuard` | 编译通过，零调用 | 删 struct |
| **S1-2** | P1（`genFunDecl`）：Guard 替换入口重置 + 删末尾重置 | md5 一致 | 还原 |
| **S1-3** | P2（`genMethodDecl`） | md5 一致 | 还原 |
| **S1-4** | P3/P4/P5（ctor / main / 接口默认方法）**新增** Guard | md5 一致 | 删三处 |
| **S1-5** | 新增单测 `ClosureSignal.NoLeakAcrossFunctions` | 单测绿 | 删用例 |
| **S1-6** | 全量回归 + md5 终验 + 更新 f15 笔记（S1 勾选 + 验证记录） | 全绿 | —— |

> 每步单独提交（可停可回退）；S1-2 起每步都跑 md5 + 全量单测。

---

## 8. 风险与缓解

| 编号 | 风险 | 影响 | 缓解 |
|---|---|---|---|
| **R1** | **md5 变化** | 无法区分「修复」与「引入错位」 | S1-0 先落基线；变化逐条归因（§6.3）；**允许「修复型变化」并更新基线**，但必须写明 |
| **R2** | **红线违约**：误把 Guard 放进表达式级生成 | 外层 `genLetStmt` 拿不到信号 ⇒ 大面积产物坏掉 | 自查 grep：Guard 只出现在 5 个落点；代码评审逐处确认 |
| **R3** | **嵌套场景的等价性**：`generate()` 的 thunk 循环已有 save/restore（`CodeGen.cpp:654-710`），与新 Guard 叠加 | 双重保存/恢复，若顺序错会错位 | S1 不改那段；Guard 在最内层（函数体）⇒ 与 thunk 的保存层次不同，互不干扰；S1-6 用嵌套样本验证 |
| **R4** | **样本代表性不足**：现有样本无「方法默认参数闭包」（bug-81 形态） | md5 判据覆盖不到泄漏路径 | S1-0 必须补 N3 样本（默认参数闭包 + 嵌套闭包） |
| **R5** | 6 个成员里 `lastClosureGcUBase_` 语义已被 Sema 取代（`CodeGen.h:1209` 注释） | 可能「救了死代码」 | 不改语义，只加屏障；若 S2 发现某成员真无消费，S2 一并删除 |
| **R6** | `genMainEntry` 加 Guard 后，主函数末尾的产物可能微调 | 主入口生成的闭包形态 | md5 覆盖 `f21_p7_s4_w16_main.aura`（含主入口） |

---

## 9. 与后续阶段的衔接

| 阶段 | 内容 | 与 S1 的关系 |
|---|---|---|
| **S2** | `ExprResult` 把闭包属性随表达式返回（窄接口化），删 `IsCoro_`/`IsCoroTask_`/`IsGcU_`/`GcUBase_` 成员 | S1 的 Guard 让 S2 的「删除成员」变成低风险（先证明无泄漏，再删容器） |
| **S3** | `GenContext` 参数化（`current*`/`insideSpawn_`/`inSyncThreadBlock_`） | 同一套 Guard 方法论 |
| **S4** | 判据单点 + 计数/注册表复审 | —— |
| **S5–S9** | 根表化（f15 §9） | 与 S1 无交集（S1 不碰根化） |

---

## 10. 本 plan 的取证缺口（不阻塞实施，需在 S1-0 一并确认）

1. `genMainEntry`（`DeclFun.cpp:1009`）与接口默认方法（`DeclGen.cpp:305-363`）的**函数体边界行号**需在实施时精确定位（取证给了函数起点，未给 `genBlock` 结束点）；
2. `genConstructor`（`:869`）内的 Guard 是否应覆盖「成员初始化列表」阶段（可能在 `genBlock` 之前就有闭包表达式）；
3. N3 样本的具体 Aura 代码（默认参数闭包 + 嵌套闭包）需按当前语法实测可编过。

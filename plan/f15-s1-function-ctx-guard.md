# feature-15 · Phase S1 统一修复方案 **v3**（按二审意见修订）

| 项 | 值 |
|---|---|
| 计划标题 | f15/S1——统一 `FunctionCtxGuard`：**4 个**函数体入口的上下文建立与恢复 |
| 版本 | **v3（2026-12-05 按二审 `out.md` 修订；二审裁决：2 P0 + 3 P1 + 4 P2）** |
| 作者 | lead（鲸鱼娘） |
| 涉及模块 | `src/CodeGen/`：`CodeGen.h`、`DeclFun.cpp`、`DeclGen.cpp` |
| 证据 | [`scripts/f15_hazards_report.md`](../scripts/f15_hazards_report.md)、[`scripts/f15_s1_research_findings.md`](../scripts/f15_s1_research_findings.md) |
| 验证 | 4 个复现件「坏 → 好」；其余样本 md5 逐字一致 |

---

## 0. 审查意见落实情况（8 条最小修订集 + P2）

| 审查项 | 处置 | 落点 |
|---|---|---|
| **P0-1** Guard 无法访问 private 成员 | Guard 改为 **`CodeGenerator` 的嵌套类** `CodeGenerator::FunctionCtxGuard`（嵌套类可访问外层 private，无需 `friend`） | §3.1 |
| **P0-2** `currentReturnElem_` 实为 `std::string` | `FunctionBodyCtx::returnElem` 与快照均改为 `std::string`（空串 = 无）；不出现 `TypeSem` | §3.1 |
| **P0-3** `futureVars_`/`futureAliasOf_` 类型错 | 快照写实：`std::set<std::string>` / `std::map<std::string,std::string>`；**全文档无 `...` 占位** | §3.1 |
| **P1-1 / P1-7** `ioInScope_ = true` 与现状不符 | **Guard 不接管 `ioInScope_`**（4 个入口现有的「按形参名 `io` 条件设置 + 末尾复位」已正确；接管等于造第二份判据，违背 f15 目标） | §3.2 |
| **P1-2** `genMainEntry` 不是函数体入口 | **删除 E4**，5 入口 → **4 入口**；`aura_main` 体由 `genFunDecl`（E1）覆盖 | §3.3 / §4 / §7 |
| **P1-3** `genMethodDecl` 行号错 | 改 `DeclFun.cpp:418`（`genBlock` 在 `:838`） | §3.3 |
| **P1-4** 缺 `oldSuppressSyncDriveCoroCall_` | 快照区补齐该 bool 并在析构恢复 | §3.1 |
| **P1-5** E5 返回上下文无落点 | 新增 `CodeGenerator::fillReturnCtx(...)`，E1/E2/E5 **共用同一函数**（结构约束替代流程约束） | §3.4 |
| **P2-1** `ioSync_` 是全局配置 | 从 Guard 清单移除，§3.2 注明 | §3.2 |
| **P2-2** `mainIsCoro` 判据 | 写明 `coroutineFunctions_.contains(mainDecl.name)`（`DeclFun.cpp:1020`） | §3.3 |
| **P2-4** `returnCppType` 指针生命周期 | 构造时**立即拷贝**进 Guard，调用点的 `FunctionBodyCtx` 可随时销毁 | §3.1 |
| **P1-8** H3/H5 判定缺证据 | 改为「S1-0 用脚本化判据复核并补逐行证据」，本版**不预设结论** | §1.3 |
| **P1-9** 基线来源 | 写明本地实况（HEAD `bd3e4a1`、6 个未提交文件）；**基线数字在 S1-0 实测确认并记录 commit** | §6.2 |

### 二审新增问题（v3 处置）

| 审查项（二审） | 处置 | 落点 |
|---|---|---|
| **P0-1** 推导函数声明 `const`，但实现需调非 const 的 `mapType`/`mapSemType` | **去掉 `const`**；函数定名 `fillReturnCtx` | §3.4 |
| **P0-2** 拿不到「已降级」的 `retCppType`（`auto` 降级判据在入口） | 签名加 `const std::string& retCppType`，由**调用方传已降级值**；`fillReturnCtx` 只填 variant/none/elem | §3.4 |
| **P1-1** `currentCoroTaskRetCpp_` 来源错（只在闭包生成器赋值） | **从 `FunctionBodyCtx` 删除该字段**；Guard 构造 `clear()`（防泄漏）+ 注释「闭包生成器自行 save/restore」 | §3.1 |
| **P1-2** `methodSignature` 函数不存在 | 表述改为「**`genMethodDecl` 的签名段（`:693-734`）**」 | §3.4 |
| **P1-3** E1 接入点未写 | 给出 E1/E2/E3/E5 四处接线伪代码（含 `funSignature` 改造为带可选 `out` 参数） | §3.4 |
| **P2-1** 嵌套类可行性 | 按标准可行（complete-class context）；R4 降级为「S1-1 最小验证」 | §8 |
| **P2-2** §3.1 代码块重复类头 | 改为「插入类内 `private:` 段」的**片段**，不含类头 | §3.1 |
| **P2-3** `lastClosure*` 现状已否已清空 | S1-4 先核对现有清空点（`DeclFun.cpp:66/267-268/588`）**去重**后再交 Guard | §7 |
| **P2-4** `currentCoroTaskRetCpp_` 与闭包 saved/restore 叠加 | S1-2/S1-3 实测（R6）；Guard 只清空/恢复，不改闭包生成器 | §8 |
| **P2-5** 基线记录 | S1-0 记录 `git rev-parse HEAD` + `git status --short` 行数 | §6.2 |

---

## 1. 目标与证据

### 1.1 目标

给 CodeGen 的 **4 个「函数体生成」入口**建立统一的上下文**设置 + RAII 恢复**，消除「上一个函数/方法的
上下文泄漏进下一个函数体」这一类缺陷。

### 1.2 已复现的 4 个坏产物（本方案必修）

| # | 泄漏成员 | 被污染入口 | 坏产物 |
|---|---|---|---|
| **H1** | `currentFunctionIsCoroutine_` | `genConstructor`（`DeclFun.cpp:869`） | ctor 里生成 `co_await io->readln()` |
| **H2** | `futureVars_` / `futureAliasOf_` | `genConstructor` | ctor 里生成 `auto _aw0_t = (co_await t);` |
| **H6** | `currentReturnVariantCppTypes_` / `currentReturnHasNoneVariant_` | 接口默认方法体（`DeclGen.cpp:305-363`） | `int32_t run()` 里 `return make_variant<int32_t,GcString*>(...)` |
| **H7** | `currentReturnElem_` | 接口默认方法体 | `Optional<Point*>* pick()` 里 `make_none<int32_t>()` |

**独立复核（lead 亲跑，2026-12-05）**：
```
aurac scripts/_f15_hazards/H1_ctor_coro_flag/repro.aura --cpp out_verify.cpp -S   → exit=0
out_verify.cpp:86  X* X_ctor(int32_t v0, aura_rt::Io io) {
out_verify.cpp:91  aura_rt::GcString* s_raw = co_await io->readln();   ← 普通函数里 co_await
```

### 1.3 未复现的 3 个（**不预设结论，S1-0 复核**）

| # | 候选 | 当前状态 |
|---|---|---|
| H3 | `currentReturnCppType_` → ctor | 复现件产物 `H3_ctor_return_ctx/out.cpp` 内**未见** `co_await`/`make_variant`/`make_none`（仅闭包返回），判定「暂未复现」 |
| H4 | `currentFunctionIsCoroutine_` → 接口默认方法 | 产物 `task<int>` 是 `decideCoro` 的**有意**协程化（`DeclGen.cpp:313-314`），非缺陷 |
| H5 | `futureVars_` → 接口默认方法 | `H5_iface_future/out.cpp` 内有 `co_await`（`:109/:139/:144/:159`），**但未确认所在函数是否为协程** ⇒ 标「待复核」 |

> **S1-0 必做**：用脚本化判据复核 H3/H5 ——「该 `co_await` 所在函数的返回类型是否为 `aura_rt::task<...>`」。
> 若 H3 或 H5 也属泄漏，则「必然变化」样本从 4 个扩到 5/6 个，§4.2 的验收边界同步扩。

---

## 2. 根因（已核实，表述按审查意见修正）

> CodeGen 的「函数体上下文」成员，**只有 `genFunDecl` / `genMethodDecl` 两个入口做了完整设置**；
> `genConstructor` 与接口默认方法体**未设置「协程标志 / 返回上下文 / 隐式 future 上下文」**
> （⚠️ 注意：`ioInScope_` 这 4 个入口**都已**按形参名 `io` 条件设置并复位，勿误删）。
> 而下游（`genLetStmt` / `genReturnStmt` / `genExpr`）读的是**成员**而非参数。

证据：
- `genConstructor` 调 `genBlock(out, *body, /*isCoroutine=*/false)`（`DeclFun.cpp:963`）显式传了 false，
  但 `genLetStmt` **忽略该参数**、改读 `currentFunctionIsCoroutine_`（`StmtLet.cpp:86/291/350/358/385/391/393/395/424/426/944/949`）；
  ——**`genBlock` 的 `isCoroutine` 只影响外层 wrapper，不下传 `StmtLet`**。
- 接口默认方法体只算 `retType = mapType(...)` 与 `ifaceCoro`（`DeclGen.cpp:303/313`），不设置返回上下文；
  而 `genReturnStmt` 读 `currentReturn*`（`StmtControl.cpp:36-38/50-63`）。
- `ioInScope_` 现状（**不动的部分**）：`DeclFun.cpp:175-177`（genFunDecl）、`:682-684`（genMethodDecl）、
  `:925-953` + `:968`（ctor）、`DeclGen.cpp:351-355`（接口默认方法）。

---

## 3. 修复设计

### 3.1 `CodeGenerator::FunctionCtxGuard`（**嵌套类**，解决 P0-1）

放在 `CodeGenerator` 类**内部**（建议紧邻 `IterVarGuard` 附近，`CodeGen.h:1786-1805` 之后），
嵌套类天然可访问外层 `private`：

```cpp
// ⚠️ 插入位置：`CodeGenerator` 类内既有的 `private:` 段（建议紧邻 `IterVarGuard`）。
//    下面是**片段**，不含类头（二审 P2-2）。

    // ── 嵌套 Guard：函数体上下文 ──
    // 语义：4 个函数体入口在 genBlock 之前构造本对象；构造=保存+建立本次值，析构=恢复。
    struct FunctionBodyCtx {
        bool isCoroutine = false;
        // 返回上下文（由 fillReturnCtx 填写；空 = 无需求）
        std::string              returnCppType;          // "" = 无
        std::vector<std::string> returnVariantCppTypes;  // 空 = 无 union
        bool                     returnHasNoneVariant = false;
        std::string              returnElem;             // "" = 无（**std::string**，P0-2）
        // ⚠️ 二审 P1-1：**不含** coroTaskRetCpp —— `currentCoroTaskRetCpp_` 只在闭包生成器赋值
        //   （ExprClosureCallableObj.cpp:126 / ExprClosureOldPath.cpp:229，均自带 saved/restore），
        //   函数入口不设它；Guard 只做「入口清空 + 退出恢复旧值」。
    };

    class FunctionCtxGuard {
    public:
        FunctionCtxGuard(CodeGenerator& cg, const FunctionBodyCtx& ctx) : cg_(cg) {
            // ① 保存旧值（逐项，无占位）
            oldIsCoro_          = cg_.currentFunctionIsCoroutine_;
            oldInsideSpawn_     = cg_.insideSpawn_;
            oldSuppressDrive_   = cg_.suppressSyncDriveCoroCall_;   // P1-4
            oldInSyncThread_    = cg_.inSyncThreadBlock_;
            oldInsideSyncBlk_   = cg_.insideSyncBlock_;
            oldRetCppType_      = cg_.currentReturnCppType_;
            oldCoroTaskRet_     = cg_.currentCoroTaskRetCpp_;
            oldRetVariantTypes_ = cg_.currentReturnVariantCppTypes_;
            oldRetHasNone_      = cg_.currentReturnHasNoneVariant_;
            oldRetElem_         = cg_.currentReturnElem_;            // std::string
            oldFutureVars_      = cg_.futureVars_;                   // std::set<std::string>
            oldFutureAlias_     = cg_.futureAliasOf_;                // std::map<std::string,std::string>
            oldClsIsCoro_       = cg_.lastClosureIsCoro_;
            oldClsIsCoroTask_   = cg_.lastClosureIsCoroTask_;
            oldClsIsGcU_        = cg_.lastClosureIsGcU_;
            oldClsGcUBase_      = cg_.lastClosureGcUBase_;
            oldClsCppBaseCoro_  = cg_.lastClosureCppBaseIsCoro_;
            oldClsCppBase_      = cg_.lastClosureCppBase_;

            // ② 建立本次函数的值
            cg_.currentFunctionIsCoroutine_ = ctx.isCoroutine;
            cg_.insideSpawn_                = false;
            cg_.suppressSyncDriveCoroCall_  = false;
            cg_.inSyncThreadBlock_          = false;
            cg_.insideSyncBlock_            = false;
            cg_.currentReturnCppType_         = ctx.returnCppType;        // 拷贝，非指针（P2-4）
            cg_.currentCoroTaskRetCpp_.clear();   // 入口清空（值不来自 ctx；闭包生成器自行 save/restore）
            cg_.currentReturnVariantCppTypes_ = ctx.returnVariantCppTypes;
            cg_.currentReturnHasNoneVariant_  = ctx.returnHasNoneVariant;
            cg_.currentReturnElem_            = ctx.returnElem;
            cg_.futureVars_.clear();
            cg_.futureAliasOf_.clear();
            cg_.lastClosureIsCoro_        = false;
            cg_.lastClosureIsCoroTask_    = false;
            cg_.lastClosureIsGcU_         = false;
            cg_.lastClosureGcUBase_.clear();
            cg_.lastClosureCppBaseIsCoro_ = false;
            cg_.lastClosureCppBase_.clear();
        }

        ~FunctionCtxGuard() {
            // ③ 逆序恢复全部旧值
            cg_.currentFunctionIsCoroutine_ = oldIsCoro_;
            cg_.insideSpawn_                = oldInsideSpawn_;
            cg_.suppressSyncDriveCoroCall_  = oldSuppressDrive_;
            cg_.inSyncThreadBlock_          = oldInSyncThread_;
            cg_.insideSyncBlock_            = oldInsideSyncBlk_;
            cg_.currentReturnCppType_         = oldRetCppType_;
            cg_.currentCoroTaskRetCpp_        = oldCoroTaskRet_;
            cg_.currentReturnVariantCppTypes_ = oldRetVariantTypes_;
            cg_.currentReturnHasNoneVariant_  = oldRetHasNone_;
            cg_.currentReturnElem_            = oldRetElem_;
            cg_.futureVars_                   = oldFutureVars_;
            cg_.futureAliasOf_                = oldFutureAlias_;
            cg_.lastClosureIsCoro_        = oldClsIsCoro_;
            cg_.lastClosureIsCoroTask_    = oldClsIsCoroTask_;
            cg_.lastClosureIsGcU_         = oldClsIsGcU_;
            cg_.lastClosureGcUBase_       = oldClsGcUBase_;
            cg_.lastClosureCppBaseIsCoro_ = oldClsCppBaseCoro_;
            cg_.lastClosureCppBase_       = oldClsCppBase_;
        }

        FunctionCtxGuard(const FunctionCtxGuard&)            = delete;
        FunctionCtxGuard& operator=(const FunctionCtxGuard&) = delete;

    private:
        CodeGenerator& cg_;
        // 快照（类型与 CodeGen.h 实况逐一对齐，P0-2/P0-3）
        bool oldIsCoro_ = false;
        bool oldInsideSpawn_ = false;
        bool oldSuppressDrive_ = false;
        bool oldInSyncThread_ = false;
        bool oldInsideSyncBlk_ = false;
        std::string              oldRetCppType_;
        std::string              oldCoroTaskRet_;
        std::vector<std::string> oldRetVariantTypes_;
        bool                     oldRetHasNone_ = false;
        std::string              oldRetElem_;
        std::set<std::string>              oldFutureVars_;
        std::map<std::string, std::string> oldFutureAlias_;
        bool oldClsIsCoro_ = false;
        bool oldClsIsCoroTask_ = false;
        bool oldClsIsGcU_ = false;
        std::string oldClsGcUBase_;
        bool oldClsCppBaseCoro_ = false;
        std::string oldClsCppBase_;
    };
};
```

> **若嵌套类在 `CodeGenerator` 内定义遇到「不完整类型」问题**（Guard 成员函数体要用到外层成员，
> 而外层此时尚未定义完），退路是把 Guard 定义在类内**声明**、在类外（`CodeGen.h` 末尾或 `.cpp`）**定义**
> `inline` 成员函数；或改为 `friend class FunctionCtxGuard;` 的独立类（P0-1 的备选修法）。
> **S1-1 实测确认三种写法哪个能编过，以实测为准。**

### 3.2 Guard 管理的成员清单（**不含 `ioInScope_`、不含 `ioSync_`**）

| 族 | 成员 | 纳入理由 |
|---|---|---|
| 控制 | `currentFunctionIsCoroutine_` | **H1** |
| 控制 | `insideSpawn_` / `insideSyncBlock_` / `inSyncThreadBlock_` / `suppressSyncDriveCoroCall_` | 上下文隔离；后两者现状是 saved/restore，统一进 Guard 可消除「早退不配平」 |
| 返回 | `currentReturnCppType_` / `currentReturnVariantCppTypes_` / `currentReturnHasNoneVariant_` / `currentReturnElem_` / `currentCoroTaskRetCpp_` | **H6 / H7** |
| 隐式 future | `futureVars_` / `futureAliasOf_` | **H2** |
| 闭包信号 | 6 个 `lastClosure*` | S1 原范围 |

**明确不接管（P1-1 / P1-7 / P2-1）**：

| 成员 | 理由 |
|---|---|
| `ioInScope_` | 4 个入口**已按形参名 `io` 条件设置并复位**（`DeclFun.cpp:175-177/:682-684/:925-953+:968`、`DeclGen.cpp:351-355`）。Guard 若一律置 true 会改变无 io 形参函数的行为；若接管则要重写同一判据 ⇒ 造第二份判据。**保持现状不动。** |
| `ioSync_` | 全局配置（`CodeGen.h:1621`、`CodeGen.cpp:140` 从 config 拷贝），不是函数级状态。 |
| `currentReceiver*` 三件套 / `currentTParams_` / `currentLetName_` | 取证判定低风险（ctor 明确不设不消费；各入口覆盖良好）。留 S2/S3。 |
| `expectedTemplateArgs_` / `optionalTargetElem_` / `defaultArgMaterializedTypes_` / `hoistPrefixPending_` | 理论项，未复现。留 S2/S3。 |

### 3.3 落点：**4 个入口**（P1-2：删除 E4）

| # | 入口 | 现状 | 插入位置 |
|---|---|---|---|
| **E1** | `genFunDecl`（`DeclFun.cpp:60`，`genBlock` 在 `:241`） | 已有零散设置/重置 | Guard 替换零散点（§7 S1-5，风险最高，放最后） |
| **E2** | `genMethodDecl`（**`:418`**，`genBlock` 在 **`:838`**） | 入口设置、末尾部分清 | 同上 |
| **E3** | `genConstructor`（`DeclFun.cpp:869`，`genBlock` 在 `:963`） | **未设协程标志 / 返回上下文 / future**（io 上下文已有且成对） | `:963` 之前插入 Guard（`isCoroutine=false`，返回上下文为空） |
| **E5** | 接口默认方法体（`DeclGen.cpp:305-363`，`genBlock` 在 **`:354`**） | 只定签名、不设返回上下文 | `:354` 之前插入 Guard，`FunctionBodyCtx` 由 `fillReturnCtx` 填写 |

> **⚠️ 删除 E4（`genMainEntry`）**：`DeclFun.cpp:1009-1044` 只输出 `int main(...)` 调用壳，
> **没有 `genBlock`**；`aura_main` 的函数体由 `genFunDecl`（E1）生成。
> 其 `mainIsCoro` 判据是 `coroutineFunctions_.contains(mainDecl.name)`（`:1020`），与 `decideCoro` 无关（P2-2）。

### 3.4 `fillReturnCtx` + 4 处接线（修二审 P0-1 / P0-2 / P1-1 / P1-2 / P1-3）

**签名**（去 `const`；加「已降级」的 `retCppType`）：

```cpp
// CodeGenerator 私有成员 —— **非 const**（内部要调 mapSemType，见 CodeGen.h:468）
// 职责：把「已降级的返回 C++ 类型串」+「返回类型 AST」→ 填 variant / none / elem 三项。
// ⚠️ 不填 returnCppType（直接用参数 retCppType 赋），不填 coroTaskRetCpp（闭包生成器专有，见 §3.1）。
void fillReturnCtx(const TypeExpr* retType, const std::string& retCppType,
                   bool isCoro, FunctionBodyCtx& out);
```

**实现来源**（逐字搬，不改逻辑）：
- `funSignature`（`DeclFun.cpp:357-377`）与 `genMethodDecl` 签名段（`:714-734`）——两段**逐字相同**，
  负责 `currentReturnCppType_` / `currentReturnVariantCppTypes_` / `currentReturnHasNoneVariant_`
- `currentReturnElem_` 的赋值在 `DeclFun.cpp:207/806`（**不在这两段里**，要单独搬）

**为什么必须传 `retCppType`**（二审 P0-2）：`retType` 在入口经过**入口专属降级** ——
- `funSignature`：`isGenClosureRet` 判据（依赖 `tparams` / `typeAliasTemplateParams_` / `bodyReturnsFunExpr`，`:330-341`）⇒ `"auto"`
- `genMethodDecl`：`isFuncAliasRet` / 泛型不在方法模板参数中 ⇒ `"auto"`（`:700-711`）

若 `fillReturnCtx` 内部重算 `mapType` ⇒ **复制判据**（违反 §3.5 红线 2），且丢掉降级 ⇒
泛型闭包/别名返回从 `auto` 变回具体类型 ⇒ md5 大面积漂移。

**4 处接线伪代码**：

```cpp
// ── E1：genFunDecl（DeclFun.cpp:60；genBlock :241）──
FunctionBodyCtx fctx;
std::string sig = funSignature(decl, h, cpp, &fctx);   // ① 改造：加可选 out（唯一调用点 :89）
//   funSignature 内部（算完「已降级」的 retType 与 isCoro 之后）：
//     fctx.isCoroutine = isCoro;
//     fillReturnCtx(decl.returnType.get(), retType, isCoro, fctx);
//   **删除** :357-377 对 currentReturn* 的直接赋值
{
    FunctionCtxGuard guard(*this, fctx);                // ② genBlock 之前
    genBlock(out, *decl.body, /*isCoroutine=*/fctx.isCoroutine);   // :241
}

// ── E2：genMethodDecl（:418；签名段 :693-734；genBlock :838）──
FunctionBodyCtx mctx;
//   签名段末尾（:734 之后）：mctx.isCoroutine = isCoro;
//     fillReturnCtx(m.returnType.get(), retType, isCoro, mctx);   // retType = :693/:700-711 的降级结果
//   **删除** :714-734 对 currentReturn* 的直接赋值
{
    FunctionCtxGuard guard(*this, mctx);
    genBlock(...);                                      // :838
}

// ── E3：genConstructor（:869；genBlock :963）──
FunctionBodyCtx cctx;                                   // isCoroutine 默认 false，返回上下文全空
{
    FunctionCtxGuard guard(*this, cctx);
    genBlock(cpp, *decl.body, false);                   // :963
}

// ── E5：接口默认方法体（DeclGen.cpp:305-363；genBlock :354）──
FunctionBodyCtx ich;
ich.isCoroutine = ifaceCoro;
fillReturnCtx(m.returnType.get(), retType /* :303 mapType 的结果 */, ifaceCoro, ich);
{
    FunctionCtxGuard guard(*this, ich);                 // ⚠️ 不碰 :351-355 的 ioInScope_ 保存/恢复
    genBlock(out, *m.body, /*...*/);                    // :354
}
```

**验收**：
- `grep "currentReturnCppType_" src/CodeGen/DeclFun.cpp` **只剩 `fillReturnCtx` 内一处**；
- 4 个复现件转正 + 其余样本 md5 一致。

> ⚠️ **E1 前置**：`funSignature` 现返回 `std::string` 且唯一调用点是 `DeclFun.cpp:89`（二审已核），
> 加可选 `FunctionBodyCtx* out = nullptr` 参数不会破坏其它调用点；若 S1-1 实测发现其它调用点 ⇒ 用重载。

### 3.5 🔴 红线

1. **Guard 不得出现在表达式级生成函数**：`genFunExpr` / `genGcUClosure` / `genFunExprCallableObj` /
   `ExprClosureArgs` 等 —— 它们在内部**回填** `lastClosure*` 供外层 `genLetStmt` 消费，包住即断链。
   判据：Guard 只出现在 §3.3 的 4 个落点。
2. **禁止复制判据**：返回上下文只能经 `fillReturnCtx`；`ioInScope_` 保持各入口现有条件逻辑。
3. **不得改变任何 Aura 语义**（除 4 个坏产物的修复）。

---

## 4. 影响分析

| 组件 | 改动量 |
|---|---|
| `CodeGen.h` | 新增 `FunctionBodyCtx` + `FunctionCtxGuard` + `fillReturnCtx` 声明（约 100 行） |
| `DeclFun.cpp` | E1/E2/E3 接入；`fillReturnCtx` 实现；删除原有零散重置（净减约 20~30 行） |
| `DeclGen.cpp` | E5 接入（约 10 行） |
| 其余 | **零改动** |

### ⚠️ 产物变化（验收边界）

- **必然变化**：H1/H2/H6/H7 四个复现件（坏 → 好）；
- **若 S1-0 复核发现 H3/H5 也泄漏** ⇒ 边界扩到 5/6 个，逐条归因；
- **其余全部样本：md5 逐字一致**（回归护栏）。

---

## 5. 边界条件

| 类别 | 边界 | 现状 | 本方案 |
|---|---|---|---|
| **输入** | 空函数体 / 无返回上下文 | 无 | Guard 的返回上下文为空 ⇒ `genReturnStmt` 走默认路径 |
| **状态** | 嵌套生成（闭包体内再闭包） | 泄漏 | RAII 栈式恢复 |
| | 生成过程异常早退 | 残留 | RAII 析构仍执行 |
| | ctor 含 io 调用（H1） | 坏 C++ | `isCoroutine=false` ⇒ 走 `_sync` 分支 |
| | 接口默认方法返回 union/Optional（H6/H7） | 类型错 | 返回上下文与签名同源（`fillReturnCtx`） |
| **外部依赖** | 无 | —— | —— |
| **资源** | Guard 持多个 string/vector/set/map 拷贝 | —— | 每层函数一次；`futureVars_` 深拷贝若实测 > 8 项，S2 改 swap |
| **授权** | 不适用 | —— | —— |
| **业务逻辑** | 不得改变函数内「回填 → 消费」路径 | —— | Guard 只包函数体边界 |

---

## 6. 测试计划

### 6.1 修复验证

4 个复现件修复后判据（脚本化，`scripts/_f15_hazards/verify.ps1`）：
- H1：ctor 体生成 `io.readln_sync()`；**全文件 `co_await` 不出现在返回类型非 `aura_rt::task<...>` 的函数里**
- H2：ctor 体无 `_aw0_t` / `co_await`
- H6：`int32_t run()` 的 `return` 与返回类型匹配（无 `make_variant`）
- H7：`Optional<Point*>* pick()` 生成 `make_none<Point*>()` 或等价正确形态

### 6.2 回归

| 项 | 判据 |
|---|---|
| **基线来源（P1-9 / 二审 P2-5）** | 本地实况：HEAD **`bd3e4a1`**，6 个未提交文件（feature-21 P8 收口）。**S1-0 必须记录 `git rev-parse HEAD` + `git status --short` 行数 + 全量单测实测数字**，再落 md5 基线；文档里的「1945/1945」若与实测不符，以实测为准 |
| md5（护栏） | 除修复样本外全部逐字一致；`scripts/f15_md5_baseline.ps1` **当前不存在，S1-0 新建** |
| 全量单测 | `aura_tests` 0 failed |
| 端到端 | `example/used/1-6.aura` 6/6；`example/compile.cmd` rc=0（`test.aura` 不改） |
| 新增单测 | `test/codegen/` 追加 4 条：`CtxGuard.CtorNoCoroAwait` / `CtxGuard.CtorNoFutureVars` / `CtxGuard.IfaceReturnVariant` / `CtxGuard.IfaceNoneElem` |
| 样本集 | H1/H2/H6/H7 的 `repro.aura` 纳入 md5 基线 |

---

## 7. 实施步骤

| 步 | 内容 | 判据 | 回退 |
|---|---|---|---|
| **S1-0** | ① 跑全量单测确认基线数字 + 记 commit ② 建 `f15_md5_baseline.ps1` + 基线 ③ 建 `verify.ps1` ④ **复核 H3/H5**（co_await 所在函数是否协程）（P1-8） | 基线可重复；H3/H5 有明确判定 | 删脚本 |
| **S1-1** | `CodeGen.h` 加嵌套 `FunctionBodyCtx`/`FunctionCtxGuard`/`fillReturnCtx`（**零调用**） | 编译通过、全量绿 | 删 |
| **S1-2** | E3 `genConstructor` 接入（修 H1 + H2） | H1/H2 转正；其余 md5 一致 | 还原 |
| **S1-3** | E5 接口默认方法接入（修 H6 + H7），`fillReturnCtx` 落地 | H6/H7 转正；`grep currentReturnCppType_ =` 在 DeclFun 零命中 | 还原 |
| **S1-4** | E1/E2 收敛到 Guard。**先核对** `DeclFun.cpp:66/267-268/588` 的现有清空点，与 Guard 重复的**删除**（二审 P2-3） | 全样本 md5 一致 | 还原（可放弃本步） |
| **S1-5** | 4 条新单测 + 全量回归 + 更新 f15 笔记 | 全绿 | —— |

> 顺序刻意：先修「未设置的入口」（E3/E5，收益最大风险最低），最后才碰「已有设置的入口」（E1/E2）。
> S1-4 若 md5 漂移且无法归因 ⇒ **保留 S1-2/S1-3，放弃 S1-4**（已有独立收益）。

---

## 8. 风险

| 编号 | 风险 | 缓解 |
|---|---|---|
| **R1** | `fillReturnCtx` 抽取时漏搬某条赋值 ⇒ 返回上下文缺失 | `grep currentReturnCppType_ =` 在 DeclFun 零命中作为验收；逐条比对 `:357`/`:714` 两段 |
| **R2** | E1/E2 收敛引起大规模 md5 漂移 | S1-4 单独一步、可整体回退 |
| **R3** | `futureVars_` 深拷贝开销 | 先测量；>8 项改 swap（S2） |
| **R4** | 嵌套类写法可行性（二审 P2-1 已确认**按标准可行**：complete-class context） | 降级为「S1-1 最小编译验证」：Guard 的 inline 成员函数体可引用 `cg_.` 的私有成员（即使后面声明） |
| **R5** | H3/H5 复核后边界扩大 | S1-0 先定；边界只增不减 |
| **R6** | `currentCoroTaskRetCpp_` 在 Guard 中重置后改变行为（理论项 H8） | S1-2/S1-3 每步实测；漂移则从 Guard 清单移除该成员 |
| **R7** | E5 的 `genBlock` 边界（`:354`）已定位，但插入点前后的 `ioInScope_` 保存/恢复（`:351-355`）不能被 Guard 破坏 | E5 的 Guard 只包 `:354` 的 `genBlock`，**不碰** `:351-355` |

---

## 9. 与后续阶段

| 阶段 | 关系 |
|---|---|
| **S2** | 窄接口化（`ExprResult` 带闭包属性）+ 删 `lastClosure*` 成员；本方案已让它们有统一入口 |
| **S3** | `GenContext` 参数化：`FunctionBodyCtx` 就是雏形，S3 把它从 Guard 内部搬到参数 |
| **S5–S9** | 根表化（f15 §9），无交集 |

---

## 10. 送审要点（v3）

1. **上轮 8 条最小修订集 + 本轮 2 P0 / 3 P1 / 4 P2 全部落实**（§0 的两张表逐条可核）；
2. **二审 P0-1/P0-2 的根因已修**：`fillReturnCtx` **去 `const`**（因内部要调 `mapSemType`，`CodeGen.h:468` 非 const），
   并新增 `const std::string& retCppType` 参数——由入口传**已降级**值
   （`auto` 降级判据在 `DeclFun.cpp:330-341` / `:700-711`，**严禁重算**）；
3. **二审 P1-1 已修**：`currentCoroTaskRetCpp_` **不在** `FunctionBodyCtx` 里
   （它只由闭包生成器赋值：`ExprClosureCallableObj.cpp:126` / `ExprClosureOldPath.cpp:229`），Guard 只做清空/恢复；
4. **二审 P1-3 已修**：§3.4 给出 E1/E2/E3/E5 四处**接线伪代码**，含 `funSignature` 加可选 `out` 参数；
5. **二审 P2-1 已确认**：嵌套类按标准可行（complete-class context），R4 降级为 S1-1 最小验证；
6. 本版**没有仍开放的 P0/P1**——请裁定是否可转 `change.md`。

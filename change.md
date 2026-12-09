# feature-15 S2 + S3 实施文档（CodeGen 状态机显式化）

> **状态：✅ 已全部实施完成（2026-12-06）。** S2（闭包 props 外化）与 S3a/S3b（22 个状态成员 → `FunctionGenContext`，终态 A 全参数化，`ctx()`／`ctxStack_`／`FunctionCtxGuard` 全部删除）均已落地并通过全量验收：`aura_tests` **1960/1960**、md5 基线 **12/12**、`verify.ps1` **EXIT=0**、`used/1..6` **6/6**、`example/test.aura` md5 未变。实施记录见 `issues/features/feature-15-codegen-state-machine-refactor.md` §S3（S1/S2 见 §S1/§S2），批次进度见 `scripts/f15_s3b_progress.md`。
>
> **S4 收尾完成（2026-12-09）**：判据单点复查（32 个形态判据定义去重 = 32，无重复）+ 注册表/计数「不动」复审（9 个成员逐个定性，`closureTaskVars_`/`coroClosureNames_` 无函数级清理定为真风险 → 登记 `bug-134`）+ 散落复查（状态成员 0 / `ctx(` 真实代码 0 / `FunctionGenContext` 11 顶层字段）+ 全量复验（1960/1960、md5 12/12、verify EXIT=0、used 6/6）+ 文档收口。**feature-15 主线 S1–S4 完成**；§9 延伸段（S5–S9）未启动、待评审。

> 来源：`plan/f15-s2-s3-state-externalization.md` v3 + 取证 `scripts/f15_s2_s3_recon.md`
> 版本：**v2（修 change.md 审查：4 P0 + 6 P1 + 7 P2）**
> 基线：commit `ddee559`（S1 已完成）
> **本文档覆盖 S2 + S3 的全部实现代码。**
> 实施纪律：每步独立提交；每步必跑 `build` → `build test/build` → `aura_tests` → md5 12/12 → `verify.ps1`。

---

## 0. v2 修订摘要（对 change.md 审查的响应）

| 审查项 | 处置 |
|---|---|
| **P0-1** §5.4 依赖 S3a-0 的类型 | `makeClosureReturnCtx`（§1.11 声明 + §5.4 实现）**整体移到 S3a-1**；S2-1 做 §1.1/1.5/1.6/**1.7** + §2.6 + §3 + §4 + §5.1/5.2/5.3 |
| **P0-2** `cp` 作用域错层 | `ClosureProps cp;` 与 `std::string init;` **同处声明**（`StmtLet.cpp:231` / `:931` 旁）；四处生成点只写 `init = genExpr(..., &cp)` |
| **P0-3** `makeClosureReturnCtx` 声明 const | §1.7 **去掉 const**（`optionalElemOf` 非 const） |
| **P0-4** S3b 过渡签名与 S2 调用冲突 | 过渡期参数顺序改为 **`genExpr(expr, isCoro, ClosureProps* = nullptr, FunctionGenContext* = nullptr)`**——`outClosure` 在前，S2 的 4 个调用点零改动；S3b-4 再切终态 |
| **P1-1** 块级 save/restore 无模式 | §8.2/§8.3 给出**块级模板**并逐点标注 |
| **P1-2** §7.2 receiver 写点提前 | §7.2 **移到 S3a-5**；S3a-0 只保留 §7.1 |
| **P1-3** tparams 赋值早于 ctx 声明 | §8.6 给出「局部 ctx 声明上移」的统一方案（三处） |
| **P1-4** E5 仍用 `ctx()`、闭包签名未给 | §9.3 补三个闭包生成器的终态签名；E5 改 `genBlock(..., c)` |
| **P1-5** §1.9 含 `insideSpawn_` 与 S3-0 顺序矛盾 | §1.9 给 **S3a-0 起点形态**（17 项，不含 `insideSpawn_`）；S3-0 内说明如何先删 |
| **P1-6** ctor `cctx` 上移二选一 | §2.5 **写死**「在 Guard 构造之后赋值 `cctx.tParams = tparams`」 |
| **P2-1** genFunExpr 三路未写全 | §4.1 写全（三路 + 不可达分支） |
| **P2-2** `ctx()` 无 assert | §1.8 补 `#ifndef NDEBUG assert` |
| **P2-3** OldPath:448 重复列举 | §8.6 注明「唯一恢复点在 §5.2」 |
| **P2-4** DeclGen:363 两处不一致 | §8.5 统一为「S3a-5 时点：该恢复行随成员删除一并删除」 |
| **P2-5** `optionalElementOf` 笔误 | 改为 `optionalElemOf` |
| **P2-6** S2-1 的 `cp` 未消费 | §2.6 注明「S2-1 仅填充、S2-2 起消费」 |
| **P2-7** 949 属 genConstStmt | §2.6 明确分属 genLetStmt（3 处）/ genConstStmt（1 处） |

---

## 0.1 不可违反的约束

1. **S3a-0 起，Guard 不得删除任何成员的 save/set/restore**（S1 之后这些成员的值就是 Guard 设的；删了 H1/H2/H6/H7 立即回归）。
2. `ctx()` **永远返回当前入口的完整 `FunctionGenContext&`**；**不建子帧、不压子栈、无 `parent`**。
3. 产物**逐字不变**；唯一例外是 **S2-2**（内含闭包污染修复，逐项归因）。
4. 闭包专属族（`currentClosureThisHandle_` / `currentClosureCaptures_` / `currentClosureSlotTypes_`）**不动**。
5. 不修任何已知缺陷（发现即登记 `issues/bugs/`）。

---

## 1. `src/CodeGen/CodeGen.h`

### 1.1 `ClosureProps` / `ClosureExprResult`（插在 `:404` 之前）

```cpp
    // feature-15 S2：闭包属性包 —— 随顶层表达式返回，不再落成员。
    struct ClosureProps {
        bool        isCoro = false;
        bool        isCoroTask = false;
        bool        isGcU = false;
        std::string gcUBase;
        bool        cppBaseIsCoro = false;
        std::string cppBase;
    };
    struct ClosureExprResult {
        std::string  code;
        ClosureProps props;
    };
```

> `ClosureExprResult` 必须在 `genFunExpr` 声明（`:965`）之前。

### 1.2 `FunctionBodyCtx` → `FunctionGenContext`（替换 `:404-412`）

```cpp
    // feature-15 S3：函数体生成期的完整显式状态。顶层 11 字段、语义 16（ret 内 5）。
    struct ReturnGenCtx {
        std::string              cppType;          // "" = 无
        std::vector<std::string> variantCppTypes;
        bool                     hasNoneVariant = false;
        std::string              elem;             // "" = 非 Optional
        std::string              coroTaskRetCpp;
    };
    struct FunctionGenContext {
        bool isCoroutine = false;                  // ①
        ReturnGenCtx ret;                          // ②（含 5 项）
        std::set<std::string>              futureVars;      // ③
        std::map<std::string, std::string> futureAliasOf;   // ③
        std::string receiverName;                  // ④
        std::string receiverCppType;               // ④
        std::string methodThisHandle;              // ④
        std::vector<std::string> tParams;          // ⑤
        bool suppressSyncDriveCoroCall = false;    // ⑥
        bool inSyncThreadBlock = false;            // ⑥
        bool insideSyncBlock = false;              // ⑥
        // ⚠️ 无 parent：不建子帧
    };
```

### 1.3 `fillReturnCtx` 声明（替换 `:419-420`）

```cpp
    void fillReturnCtx(const TypeExpr* retType, const std::string& retCppType,
                       FunctionGenContext& out, bool allowAstFallback = false);
```

### 1.4 `funSignature` 声明（`:772`）

```cpp
    [[nodiscard]] std::string funSignature(const FunDecl& decl,
                                          const std::vector<std::string>& tparams,
                                          FunctionGenContext& outCtx);
```

### 1.5 `genExpr` 声明（`:829`）—— S2 只加出参

```cpp
    [[nodiscard]] std::string genExpr(const ASTNode& expr, bool isCoroutine,
                                      ClosureProps* outClosure = nullptr);
```

### 1.6 `genFunExpr` 声明（`:965`）

```cpp
    [[nodiscard]] ClosureExprResult genFunExpr(const FunExpr& e, bool isCoroutine);
```

### 1.7 `genFunExprCallableObj` / `genGcUClosure` 声明（`:983` / `:1028`）

> 为什么它们也要改返回类型：`props.cppBase` / `props.gcUBase` 来自这两个函数**内部的局部量**
> （`base` / `instType`），外部拿不到 ⇒ 由它们自己填 props 并返回。

```cpp
    [[nodiscard]] ClosureExprResult genFunExprCallableObj(const ClosureGenSpec& spec);
    [[nodiscard]] ClosureExprResult genGcUClosure(const FunExpr& e,
                                                 const ClosureCaptureInfo& cap,
                                                 const ClosureGenericInfo& gen,
                                                 bool needsMutable,
                                                 const std::set<std::string>& calledCaptures,
                                                 bool closureIsCoro);
```

### 1.8 `ctxStack_` + `ctx()`（插在 `FunctionGenContext` 之后；S3a-0）

```cpp
    // ── S3a 过渡层：当前函数帧栈（可重入，支撑闭包体内嵌套生成）终态 A 删除 ──
    std::vector<FunctionGenContext*> ctxStack_;
    FunctionGenContext& ctx() {
#ifndef NDEBUG
        assert(!ctxStack_.empty() && "ctx() outside function-body guard");
#endif
        return *ctxStack_.back();
    }
    const FunctionGenContext& ctx() const {
#ifndef NDEBUG
        assert(!ctxStack_.empty() && "ctx() outside function-body guard");
#endif
        return *ctxStack_.back();
    }
```

> `AURA_DEBUG` 全仓无 `#define` ⇒ 用 `<cassert>` + `NDEBUG`。

### 1.9 `FunctionCtxGuard` 双轨 —— **S3a-0 起点形态（11 项）**

> ⚠️ **项数更正（S2-3 实测）**：S1 原 Guard 是 18 项 → S3-0 删 `insideSpawn_` 后 17 项 →
> **S2-3 删掉 6 项 `lastClosure*` 后 = 11 项**。下面代码块里标 `〔S2-3 已删，勿抄〕` 的 6 组
> 是**历史对照**，S3a-0 落地时**不要**出现在代码里（否则引用已删成员 ⇒ 编译失败）。
>
> **与 S3-0 的顺序**：S3-0 先删 `insideSpawn_`（`:1422`）+ 本类里它那 3 行 + `oldInsideSpawn_` 字段。
> **到 S3a-0 时 Guard 已是 17 项**。下表就是 S3a-0 落地时应有的完整形态。

```cpp
    class FunctionCtxGuard {
    public:
        FunctionCtxGuard(CodeGenerator& cg, FunctionGenContext& ctx) : cg_(cg) {
            // ① 保存旧值（17 项）
            oldIsCoro_          = cg_.currentFunctionIsCoroutine_;
            oldSuppressDrive_   = cg_.suppressSyncDriveCoroCall_;
            oldInSyncThread_    = cg_.inSyncThreadBlock_;
            oldInsideSyncBlk_   = cg_.insideSyncBlock_;
            oldRetCppType_      = cg_.currentReturnCppType_;
            oldCoroTaskRet_     = cg_.currentCoroTaskRetCpp_;
            oldRetVariantTypes_ = cg_.currentReturnVariantCppTypes_;
            oldRetHasNone_      = cg_.currentReturnHasNoneVariant_;
            oldRetElem_         = cg_.currentReturnElem_;
            oldFutureVars_      = cg_.futureVars_;
            oldFutureAlias_     = cg_.futureAliasOf_;
            oldClsIsCoro_       = cg_.lastClosureIsCoro_;            // S2 后已删（6 项）
            oldClsIsCoroTask_   = cg_.lastClosureIsCoroTask_;
            oldClsIsGcU_        = cg_.lastClosureIsGcU_;
            oldClsGcUBase_      = cg_.lastClosureGcUBase_;
            oldClsCppBaseCoro_  = cg_.lastClosureCppBaseIsCoro_;
            oldClsCppBase_      = cg_.lastClosureCppBase_;

            // ② 建立本次函数的值
            cg_.currentFunctionIsCoroutine_ = ctx.isCoroutine;
            cg_.suppressSyncDriveCoroCall_  = false;
            cg_.inSyncThreadBlock_          = false;
            cg_.insideSyncBlock_            = false;
            cg_.currentReturnCppType_         = ctx.ret.cppType;
            cg_.currentCoroTaskRetCpp_.clear();
            cg_.currentReturnVariantCppTypes_ = ctx.ret.variantCppTypes;
            cg_.currentReturnHasNoneVariant_  = ctx.ret.hasNoneVariant;
            cg_.currentReturnElem_            = ctx.ret.elem;
            cg_.futureVars_.clear();
            cg_.futureAliasOf_.clear();
            cg_.lastClosureIsCoro_        = false;                   // S2 后已删
            cg_.lastClosureIsCoroTask_    = false;
            cg_.lastClosureIsGcU_         = false;
            cg_.lastClosureGcUBase_.clear();
            cg_.lastClosureCppBaseIsCoro_ = false;
            cg_.lastClosureCppBase_.clear();

            // ③ 轨 2：压栈
            cg_.ctxStack_.push_back(&ctx);
        }

        ~FunctionCtxGuard() {
            cg_.ctxStack_.pop_back();                                // 轨 2
            cg_.currentFunctionIsCoroutine_ = oldIsCoro_;            // 轨 1（17 项）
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
        bool oldIsCoro_ = false;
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
```

> **注意**：本段代码里仍保留 `lastClosure*` 6 项 —— 那是 **S3a-0 起点**（S2 在它之前完成，所以
> S2-3 已删掉这 6 项；此处保留是为了让 S2 与 S3a-0 的提交都能独立编译）。
> 实施时：**S2-3 删除这 6 项**（与 §1.10 的 6 个成员同批）；若先做 S3a-0 再做 S2，顺序必须颠倒 ——
> **本文档规定的顺序是 S2 → S3，按序执行即可**。

### 1.10 待删成员（22 个）

| 批次 | 成员 | 行 |
|---|---|---|
| S2-3 | `lastClosureIsCoro_` / `lastClosureIsCoroTask_` / `lastClosureIsGcU_` / `lastClosureGcUBase_` | `:1224/1230/1245/1246` |
| S2-3 | `lastClosureCppBaseIsCoro_` / `lastClosureCppBase_` | `:1285/1286` |
| S3-0 | `insideSpawn_` | `:1422` |
| S3a-1 | `currentReturnCppType_` / `currentCoroTaskRetCpp_` / `currentReturnVariantCppTypes_` / `currentReturnHasNoneVariant_` / `currentReturnElem_` | `:1657/1674/1678/1683/1687` |
| S3a-2 | `currentFunctionIsCoroutine_` | `:1602` |
| S3a-3 | `suppressSyncDriveCoroCall_` / `inSyncThreadBlock_` / `insideSyncBlock_` | `:1426/1429/1445` |
| S3a-4 | `futureVars_` / `futureAliasOf_` | `:1457/1460` |
| S3a-5 | `currentReceiverName_` / `currentReceiverCppType_` / `currentMethodThisHandle_` | `:1297/1301/1419` |
| S3a-6 | `currentTParams_` | `:1644` |

### 1.11 `makeClosureReturnCtx` 声明（**S3a-1 落地**；依赖 §1.2 的 `ReturnGenCtx`）

```cpp
    // ⚠️ 非 const：内部调 optionalElemOf（非 const）
    [[nodiscard]] ReturnGenCtx makeClosureReturnCtx(const FunExpr& e,
                                                    const std::string& retCppType,
                                                    bool closureIsCoro,
                                                    const ReturnGenCtx& parent);
```

---

## 2. `src/CodeGen/DeclFun.cpp`

### 2.1 `fillReturnCtx` 定义（`:326-373`）

签名（`:326-327`）：
```cpp
void CodeGenerator::fillReturnCtx(const TypeExpr* retType, const std::string& retCppType,
                                  FunctionGenContext& out, const bool allowAstFallback) {
```
内部字段（`:328-331/347/349/369/371`）：
```cpp
    out.ret.cppType = retCppType;
    out.ret.variantCppTypes.clear();
    out.ret.hasNoneVariant = false;
    out.ret.elem = optionalElemOf(retType);
    ...
                    out.ret.hasNoneVariant = true;
            if (hasHeap) out.ret.variantCppTypes = std::move(cppTypes);
                if (nt->name == "None") out.ret.hasNoneVariant = true;
        if (hasHeap) out.ret.variantCppTypes = std::move(cppTypes);
```

### 2.2 `funSignature` 定义（`:375`）

```cpp
std::string CodeGenerator::funSignature(const FunDecl& decl,
                                         const std::vector<std::string>& tparams,
                                         FunctionGenContext& outCtx) {
```
`:412` 调用不变。

### 2.3 `genFunDecl`

- **S2 删** `:66` `lastClosureIsCoro_ = false;`
- **S2 删** `:73-74` `futureVars_.clear(); futureAliasOf_.clear();`
- **S2 删** `:207` `currentReturnElem_ = optionalElemOf(decl.returnType.get());`（笔误修正：`optionalElemOf`）
- **S3a-0** `:78`：
  ```cpp
      FunctionGenContext fctx;
      const std::string sig = funSignature(decl, tparams, fctx);
      ...
      FunctionCtxGuard funcGuard(*this, fctx);
  ```

### 2.4 `genMethodDecl`（`:626/747-750`）

S3a-0：
```cpp
    FunctionGenContext mctx;
    fillReturnCtx(decl.returnType.get(), retType, mctx);
    mctx.isCoroutine = isCoro;
    FunctionCtxGuard funcGuard(*this, mctx);
```
S3a-6（`:626`）：见 §8.6 的顺序调整。

### 2.5 `genConstructor`（`:888/942-943`）

S3a-0：
```cpp
    FunctionGenContext cctx;                 // isCoroutine=false
    FunctionCtxGuard funcGuard(*this, cctx);
```
S3a-6（**写死方案，不留二选一**）：
- 删除 `:888` 的 `currentTParams_ = tparams;`
- 在 `:942-943` 的 Guard 构造**之后**加 `cctx.tParams = tparams;`
- 前置检查：确认 `:888-942` 之间**没有** `currentTParams_` 的读点
  （`rg -n 'currentTParams_' src/CodeGen/DeclFun.cpp` 逐行核对）；若有，则改为把 `FunctionGenContext cctx;`
  的声明上移到 `:888` 之前（同时 `FunctionCtxGuard` 也上移）。

### 2.6 S2 的 `cp` 声明与 4 个生成点（**P0-2 修正**）

**声明与 `init` 同作用域**：
```cpp
// genLetStmt（StmtLet.cpp:231 旁）
    std::string init;
    ClosureProps cp;                      // ← S2 新增，与 init 同作用域
...
// genConstStmt（StmtLet.cpp:931 旁）
    std::string init;
    ClosureProps cp;                      // ← S2 新增
```

**四处生成点只改实参**（genLetStmt 3 处 + genConstStmt 1 处）：
```cpp
    init = genExpr(*decl.initializer, currentFunctionIsCoroutine_, &cp);
```
| 位置 | 归属 |
|---|---|
| `:385` / `:395` / `:426` | `genLetStmt`（同一个 `cp`） |
| `:949` | `genConstStmt`（自己那一个 `cp`） |

> **S2-1 阶段 `cp` 只填充、不消费**（消费在 S2-2 起）；未使用警告可接受，可在 S2-1 加 `(void)cp;`
> 或直接在 S2-2 才引入声明（推荐：S2-1 就声明，S2-2 直接消费，避免二次改动）。

---

## 3. `src/CodeGen/ExprGen.cpp`

### 3.1 `genExpr` 定义加参（`:222`）

```cpp
std::string CodeGenerator::genExpr(const ASTNode& expr, bool isCoroutine,
                                   ClosureProps* outClosure) {
```

### 3.2 唯一填充点（`:300-301`）

```cpp
    if (auto* e = dynamic_cast<const FunExpr*>(&expr)) {
        ClosureExprResult r = genFunExpr(*e, isCoroutine);
        if (outClosure) *outClosure = r.props;
        return r.code;
    }
```
> 递归调用一律不传 `outClosure`。

---

## 4. `src/CodeGen/ExprClosure.cpp` —— `genFunExpr` 写全（P2-1）

> ⚠️ **S2-1 实测教训（必须照写）**：`ClosureExprResult` 是 `CodeGenerator` 的嵌套类型，
> 而**返回类型的名字查找发生在 `CodeGenerator::` 限定之前、不在类作用域内** ⇒
> 定义处必须写全限定 `CodeGenerator::ClosureExprResult CodeGenerator::fn(...)`；
> 写裸 `ClosureExprResult CodeGenerator::fn(...)` 会报 `'ClosureExprResult' does not name a type`。
> 三个生成器的定义（§4 / §5.1 / §5.2）都适用；**类内声明不需要限定**。

```cpp
CodeGenerator::ClosureExprResult CodeGenerator::genFunExpr(const FunExpr& e, bool isCoroutine) {
    if (!e.body) return {"[]{}", {}};                 // ① 空体：props 全默认

    const bool outerRetIsFunction = currentReturnCppType_.find("std::function<") != std::string::npos;
    const bool closureIsCoro = isCoroutine && !ioSync_ && !outerRetIsFunction
                         && closureBodyIsCoro(*e.body);
    ... // 捕获/泛型/mutable 分析（原样不动）

    {
        ... // viewCaptures / hasRecursiveCapture / sigMappable / useCallableObj 判定（原样不动）
        if (useCallableObj)
            return genFunExprCallableObj({e, captures, needsThisCapture,
                                          hasRecursiveCapture, viewCaptures, closureIsCoro});   // ②
    }

    if (isFClosureDomain(genInfo, dynamic_cast<const FuncSemType*>(e.inferredType)))
        return genGcUClosure(e, capInfo, genInfo, needsMutable, calledCaptures, closureIsCoro); // ③

    ... // 原不可达 error(...) 分支原样
    return {"", {}};                                   // ④ 不可达
}
```

---

## 5. 三个闭包生成器

### 5.1 `ExprClosureCallableObj.cpp`

- **返回类型**：定义写 **`CodeGenerator::ClosureExprResult`**（见 §4 的限定说明）；函数末尾**新增**结构体返回：
  ```cpp
      return {oss.str(),
              ClosureProps{/*isCoro=*/false, /*isCoroTask=*/closureIsCoro,
                           /*isGcU=*/false, /*gcUBase=*/std::string(),
                           /*cppBaseIsCoro=*/closureIsCoro, /*cppBase=*/base}};
  ```
  （`base` 是该函数内已有局部量，原 `lastClosureCppBase_ = base;` 的来源。）
- **`:494-497` 的 4 行成员回填：S2-1 保留（双写）、S2-3 才删**（S2-1 的判据是 md5 12/12，删了就变）。

### 5.2 `ExprClosureOldPath.cpp`

- **返回类型**：定义写 **`CodeGenerator::ClosureExprResult`**（见 §4）；函数末尾**新增**结构体返回：
  ```cpp
      return {oss.str(),
              ClosureProps{false, closureIsCoro, /*isGcU=*/true, instType,
                           /*cppBaseIsCoro=*/false, std::string()}};
  ```
  （`instType` 是该函数内已有局部量。）
- **`:522-525` 的 4 行成员回填：S2-1 保留（双写）、S2-3 才删**。

### 5.3 `ExprClosureArgs.cpp:401-402` + `CodeGen.cpp:660-661/709-710`（**互为一对，同批删**）

**已定位结论（R13 关闭，不再保留待验证）**：

1. `ExprClosureArgs.cpp:401-402` 写的是 `lastClosureCppBaseIsCoro_ = false`，而 `StmtLet` 两处读 `cppBase`
   的分支**都以 `CppBaseIsCoro_ == true` 为前置**（`:743` `initIsNewClosure && lastClosureCppBaseIsCoro_`、
   `:759-762` 同款）⇒ **该路径写入的 cppBase 永远不会被消费**。
   （该处注释「回填以保证消费端取到基类类型」是**过时注释**，以消费段条件为准。）
2. ⇒ 它不是 `StmtLet` 的真实 `cppBase` 来源；S2 删除后 `cp` 的默认值
   （`isGcU=false`、`cppBaseIsCoro=false`、`cppBase=""`）对消费段**语义等价**。
3. 但 `CodeGen.cpp:660-661` 与 `:709-710` 是**为抑制这个副作用外溢**而加的 save/restore
   （同处注释自述：`ExprClosureArgs.cpp:371-372` 无条件覆写、从不还原；消费点缺守卫会污染后续
   `let f = <fun 值>` 的类型推导）。成员删除后这 4 行编译失败 ⇒ **必须同批删**。

**S2-3 同批删除（7 处代码）**：

```cpp
// ① ExprClosureArgs.cpp:401-402（genCallableObjValueWrap 末尾）
    lastClosureCppBase_ = base;
    lastClosureCppBaseIsCoro_ = false;   // 非协程值形态（保持旧路径的 auto/mapSemType 行为）

// ② CodeGen.cpp:660-661（generate() 的 thunk 物化循环：配套 save）
    const std::string savedCppBase       = lastClosureCppBase_;
    const bool        savedCppBaseIsCoro = lastClosureCppBaseIsCoro_;

// ③ CodeGen.cpp:709-710（restore）
    lastClosureCppBase_       = savedCppBase;
    lastClosureCppBaseIsCoro_ = savedCppBaseIsCoro;

// ④ ExprClosureCallableObj.cpp:494-497（在 §5.1 已列）
// ⑤ ExprClosureOldPath.cpp:522-525（在 §5.2 已列）
// ⑥ Guard 的 6 组三元组 + 6 个成员（§1.9 / §1.10）
// ⑦ DeclFun.cpp:267-268（genFunDecl 出口的手写重置；S2-3 实测补入，原清单遗漏）
    lastClosureIsGcU_ = false;
    lastClosureGcUBase_.clear();
```

> **`ClosureProps` 不需要为 Args 路径补填**。若 S2-2 的 md5 出现漂移，再在 `CodeGen.cpp:684` 的调用点
> 就地构造 `ClosureProps{cppBase=base, cppBaseIsCoro=false}`（该循环**不经过** `genExpr`，无需传播 outClosure）。
>
> **验收**：`rg -n 'lastClosureCppBase_' src/CodeGen` **零命中**。

### 5.4 `makeClosureReturnCtx` 实现（**S3a-1 落地**，放 `ExprClosure.cpp`）

```cpp
ReturnGenCtx CodeGenerator::makeClosureReturnCtx(const FunExpr& e,
                                                 const std::string& retCppType,
                                                 bool closureIsCoro,
                                                 const ReturnGenCtx& parent) {
    ReturnGenCtx r;
    r.elem = optionalElemOf(e.returnType.get());            // CallableObj:308 / OldPath:288
    r.variantCppTypes.clear();                              // :304 / :286
    r.hasNoneVariant = false;                               // :305 / :287
    r.cppType = (retCppType == "void" || retCppType == "decltype(auto)")
                    ? std::string() : retCppType;           // :309 / :289-291
    r.coroTaskRetCpp = closureIsCoro ? parent.coroTaskRetCpp
                                     : std::string();       // :303 / :285（协程保留父值）
    return r;
}
```

### 5.5 S3a-1 的闭包快照改写

`ExprClosureCallableObj.cpp`（原 `:291-295` → `:479-483`）：
```cpp
    auto savedRet = ctx().ret;                              // 1 次整体拷贝
    ...
    ctx().ret = makeClosureReturnCtx(e, retCpp, closureIsCoro, savedRet);
    ...
    ctx().ret = std::move(savedRet);
```

`ExprClosureOldPath.cpp`（原 `:277-281` / `:284/294` / `:441-445/448`）：
```cpp
    auto savedRet     = ctx().ret;
    auto savedTParams = ctx().tParams;
    ctx().ret = makeClosureReturnCtx(e, retSig, closureIsCoro, savedRet);
    for (auto& g : ownGenerics) ctx().tParams.push_back(g);
    ...
    ctx().ret = std::move(savedRet);
    ctx().tParams = std::move(savedTParams);                // 唯一恢复点
```

---

## 6. `src/CodeGen/StmtLet.cpp` —— S2 的 5 段消费

| 段 | 改为 |
|---|---|
| `:429-438` | `if (cp.isCoro) coroClosureNames_.insert(safeName(decl.name));`<br>`if (cp.isCoroTask) closureTaskVars_.insert(safeName(decl.name));`（**不再清除**） |
| `:665-669` | `cp.isGcU && !cp.gcUBase.empty()`；`type = cp.gcUBase + "*";` |
| `:733` | `!cp.isCoro` |
| `:738-744` | `cp.isGcU/cp.gcUBase`；`cp.cppBaseIsCoro/cp.cppBase` |
| `:759-762` | `cp.cppBaseIsCoro/cp.cppBase` |
| `:911-912` | **整段删除** |
| `:1013-1017` | `!cp.isCoro`；`cp.cppBaseIsCoro/cp.cppBase` |

> `cp` 是 genLetStmt / genConstStmt 级的**单一对象**（§2.6），5 段消费读的都是它。

---

## 7. `src/CodeGen/DeclGen.cpp`

### 7.1 接口默认方法（`:352-357`）—— **S3a-0**

```cpp
            FunctionGenContext ich;
            ich.isCoroutine = ifaceCoro;
            fillReturnCtx(m.returnType.get(), retType, ich, /*allowAstFallback=*/true);
            FunctionCtxGuard funcGuard(*this, ich);
            for (const auto& p : m.params) registerParamTracking(p);
```

### 7.2 receiver 三件套 —— **移到 S3a-5**（P1-2）

S3a-0 阶段**不要**改这里（读点仍读成员，改了会导致 md5 漂移）。S3a-5 时改成：
```cpp
            ich.receiverName      = "self";
            ich.receiverCppType   = name;
            ich.methodThisHandle  = "_self_root";
```
原 `:363-365` 的 `savedRecv*` 恢复行**随成员删除一并删除**（P2-4）。

---

## 8. S3a-1..6 逐域清单

### 8.1 S3a-1 返回族

**写点**：
- `DeclFun.cpp:328-331/347/349/369/371` → `out.ret.*`（§2.1）
- `CodeGen.h:1837-1841` / `:1859-1863` → `ctx.ret.*`，随后**删除这 5 组三元组**
- `DeclFun.cpp:272` / `:877` → `ctx().ret.elem.clear()`（或随作用域隔离删除，以 md5 为准）
- `ExprClosureCallableObj.cpp:305/308/309` + `:479-482` → §5.5
- `ExprClosureOldPath.cpp:287-291` + `:441-444` → §5.5
- **`ExprAccess.cpp:618/623`** → `ctx().ret.elem`
- **`ExprBinary.cpp:106/110`** → `ctx().ret.elem`

**读点**：`StmtControl.cpp:36/38/50/61/75/175/192/206/215`、`ExprCall.cpp:342` 等 → `ctx().ret.*`

### 8.2 S3a-2 协程身份（**P1-1 块级模板**）

**块级 save/restore 点位**（`StmtSpawn.cpp:366→394/613→680/680→751`、`StmtSync.cpp:279→310`）—— 这些是
「spawn/sync lambda 体内临时按非协程处理」，必须保留「改→恢复」语义：
```cpp
    auto savedCoroFlag = ctx().isCoroutine;
    ctx().isCoroutine = false;
    ...  // 块体
    ctx().isCoroutine = savedCoroFlag;
```
- 函数级写点：`CodeGen.h:1832/1854`（Guard）→ 删三元组
- 读点：`StmtLet.cpp:86/385/395/426/949` 等 → `ctx().isCoroutine`

### 8.3 S3a-3 控制标志（块级模板同 §8.2）

| 成员 | 块级 save/restore | 读点注意 |
|---|---|---|
| `suppressSyncDriveCoroCall_` | `StmtSpawn.cpp:446` | `ExprCall.cpp:502` |
| `inSyncThreadBlock_` | `StmtSync.cpp:188` | `StmtControl.cpp:496`、`StmtSpawn.cpp:12/20` |
| `insideSyncBlock_` | `StmtSync.cpp:88/330`、`StmtSpawn.cpp:105/283` | `StmtLet.cpp:526`、`ExprCall.cpp:495`（经 `isDeferredCoroutineCall`）、`ExprMethodCall.cpp:502` |

### 8.4 S3a-4 future

- `CodeGen.cpp:40`（insert）→ `ctx().futureVars.insert(...)`
- `CodeGen.cpp:47-49`（erase）→ `ctx().futureAliasOf.erase(...)`
- `CodeGen.cpp:121/125-127`（读）→ `ctx().futureVars` / `ctx().futureAliasOf`
- `StmtLet.cpp:538` → `ctx().futureAliasOf`
- Guard `:1842-1843/:1864-1865` → 删

### 8.5 S3a-5 receiver 族

| 成员 | 写点（全部） | S3a-5 处置 |
|---|---|---|
| `currentReceiverName_` | `DeclFun.cpp:813`、`DeclGen.cpp:342/363` | `:813/:342` → `ctx().receiverName`；`:363` 的恢复行**删除**（P2-4） |
| `currentReceiverCppType_` | `DeclFun.cpp:799`、`DeclGen.cpp:343/364` | 同款（`:364` 删除） |
| `currentMethodThisHandle_` | `DeclFun.cpp:818`、`DeclGen.cpp:344/365`、`StmtSync.cpp:306/490`、`StmtSpawn.cpp:157/311/455/737` | 函数级 → `ctx().methodThisHandle`；**块级（StmtSync/StmtSpawn 6 处）先判定**：属块级则改局部变量（`auto saved = ...; ...; ... = saved;`），不进 ctx |

### 8.6 S3a-6 tParams（**P1-3 顺序修正**）

写点：`DeclFun.cpp:65/626/888`（入口）+ `ExprClosureOldPath.cpp:448`（快照恢复，§5.5 唯一恢复点，P2-3）。

**顺序调整（三处统一）**：`:65`（fctx 在 `:78`）、`:626`（mctx 在 `:747`）、`:888`（cctx 在 `:942`）
都早于局部 ctx 声明 ⇒ **把三处 `FunctionGenContext xxx;` 的声明上移**到对应写点之前，
Guard 构造位置随之调整（Guard 必须仍在 `genBlock` 之前）。
> 若某入口上移会破坏其它依赖，则改用 §2.5 的「Guard 后赋值」方案，并在报告里说明该入口的选择。

---

## 9. S3b：全参数化（终态 A）

### 9.1 过渡签名（**P0-4 修正：`outClosure` 在前**）

```cpp
    std::string genExpr(const ASTNode& expr, bool isCoroutine,
                        ClosureProps* outClosure = nullptr,
                        FunctionGenContext* ctxPtr = nullptr);
    // 定义体内首行：
    FunctionGenContext& c = ctxPtr ? *ctxPtr : *ctxStack_.back();
```
> S2 的 4 个 `genExpr(init, isCoro, &cp)` 调用**零改动**（第 3 参仍是 `ClosureProps*`）。

### 9.2 终态签名（S3b-4）

> **P1-2 定论：返回类型改造在 S2 就完成**（§1.6/§1.7：三个生成器都返回 `ClosureExprResult`，
> 因为 `props.cppBase`/`gcUBase` 来自生成器内部的 `base`/`instType`，**外部取不到**）。
> **S3b 只给它们追加 `ctx` 参数，返回类型不再变** ⇒ 不需要任何「返回类型二次适配」代码。

```cpp
    std::string genExpr(const ASTNode& expr, bool isCoroutine,
                        FunctionGenContext& ctx, ClosureProps* outClosure = nullptr);
    void genStmt(std::ostream& cpp, const Stmt& stmt, bool isCoroutine,
                 FunctionGenContext& ctx);
    void genBlock(std::ostream& cpp, const BlockStmt& block, bool isCoroutine,
                  FunctionGenContext& ctx, bool opensScope = false);
    // 闭包生成器（三个都要加 ctx，供其内部 genStmt/genBlock 使用）
    ClosureExprResult genFunExpr(const FunExpr& e, bool isCoroutine, FunctionGenContext& ctx);
    ClosureExprResult genFunExprCallableObj(const ClosureGenSpec& spec, FunctionGenContext& ctx);
    ClosureExprResult genGcUClosure(const FunExpr& e, const ClosureCaptureInfo& cap,
                                    const ClosureGenericInfo& gen, bool needsMutable,
                                    const std::set<std::string>& calledCaptures,
                                    bool closureIsCoro, FunctionGenContext& ctx);
```

### 9.3 四入口最终形态（**P1-4 修正**）

```
E1 genFunDecl   ：FunctionGenContext fctx; funSignature(decl, tparams, fctx);
                  genBlock(out, *decl.body, isCoro, fctx);
E2 genMethodDecl：FunctionGenContext mctx; fillReturnCtx(...); mctx.isCoroutine = isCoro;
                  genBlock(out, *decl.body, isCoro, mctx);
E3 genConstructor：FunctionGenContext cctx; genBlock(out, *decl.body, false, cctx);
E4 接口默认方法 ：FunctionGenContext ich; ...; genBlock(h, *m.defaultBody, ifaceCoro, ich);
E5 闭包生成器   ：auto savedRet = ctx.ret; ctx.ret = makeClosureReturnCtx(e, retCpp, closureIsCoro, savedRet);
                  genBlock(..., ctx);          // ← 终态用传入的 ctx 引用，不是 ctx()
                  ctx.ret = std::move(savedRet);
```
（无 Guard：ctx 是栈上局部对象。）

### 9.4 迁移顺序

叶子函数 → 上层 → `genExpr` 128 调用点 → `genStmt`(6)/`genBlock`(25) 同批 → 删 `ctx()`/`ctxStack_`/Guard → 切终态签名。

---

## 10. 影响分析

| 组件 | 影响 |
|---|---|
| `CodeGenerator` 数据成员 | 删 22 个；S3a 临时加 `ctxStack_`（S3b 删） |
| `FunctionCtxGuard` | S3a 双轨 17 项；逐域瘦身；S3b 删 |
| `FunctionGenContext` | 顶层 11 / 语义 16 |
| `genFunExpr` / `genFunExprCallableObj` / `genGcUClosure` | 三个都改返回 `ClosureExprResult` |
| `genExpr` | S2 加出参；S3b 加 `ctxPtr`（在后） |
| `StmtLet.cpp` | 4 个生成点加 `&cp`；5 段消费改读 `cp`；删 12 个「读后不清」 |
| 产物 | 逐字不变（S2-2 例外） |

---

## 11. 测试计划

### 11.1 新增单测（`test/codegen/test_codegen_f15_state_ctx.cpp`）

| 用例 | 断言 |
|---|---|
| `S2.NestedClosureInInitDoesNotPollute` | `int32_t`，无 `__GcUClosure_N*` |
| `S2.CoroClosureLetRooted` | `CallableObj<task<...>,...>*` |
| `S2.GcUClosureLetTyped` | `__GcUClosure_N*` |
| `S2.ConstClosureForm` | genConstStmt 同口径 |
| `S2.FnRefCallableObjLetTyped` | `genFnRefCallableObjValue` 路径（`initIsCallableObjFnCall`）的 let 定型：S2 后走 `mapSemType`/`auto`，产物与 S1 基线一致（P2-3 行为收窄验证） |
| `S3a.ReturnCtxSurvivesNestedClosure` | 外层 return 形态正确 |
| `S3a.ReceiverCtxNotLeaked` | 下一函数无 `self`/`_self_root` 残留 |
| `S3a.FutureVarsPerFunction` | 函数 B 同名 let 不被当 future |
| `S3a.ClosureSharesParentFuture` | 闭包体 future 登记回流父帧 |
| `S3b.GenExprSignatureThreaded` | 三层嵌套闭包产物逐字一致 |

### 11.2 回归

| 项 | 判据 |
|---|---|
| `aura_tests` | 0 failed（**先 `cmake --build test/build`**） |
| md5 | `scripts/f15_md5_baseline.ps1` **12/12 PASS**（12 键：`b2_io_closure`/`p7_q3_implicit`/`p7_s4_w16`/`p6_b2_multi`/`H1`~`H7`/`H10`） |
| 判据脚本 | `scripts/_f15_hazards/verify.ps1` exit 0 |
| `used/1..6.aura` | 6/6 |
| `compile.cmd` + `test.exe` | rc=0；`test.aura` md5 `5f1760a5a360f4139d176434775abddd` |
| GC 压测 | `example/used/test_gc_mutex.aura` |

---

## 12. 分步实施（14 步）

> ✅ **S2 线已完成并验收（2026-12-06）**：S2-1 / S2-2 / S2-3 三步全部达成
> **md5 12/12 PASS（零 DRIFT）**、`aura_tests` **1954/1954**、`verify.ps1` exit 0、
> `rg 'lastClosure' src/CodeGen` **零命中**、`test.aura` md5 未变、`used/1..6` 6/6。

| 步 | 内容 | 判据 | 回退 |
|---|---|---|---|
| **S2-1** | §1.1 + §1.5 + §1.6 + §1.7 + §2.6（声明+4 处出参）+ §3 + §4 + §5.1/5.2/5.3（**返回类型改造 + props 填充，成员回填暂留**） | 编译过；md5 12/12 | 删新增 |
| **S2-2** | §6 的 5 段消费改读 `cp`（仍双写） | **md5 可能漂移**（§13 R3）；`S2.*` 绿 | 恢复读成员 |
| **S2-3** | §1.10 的 6 个成员 + §1.9 的 6 组三元组 + **§5.1/5.2/5.3 的 14 行删除（回填 10 行 + `CodeGen.cpp:660-661/709-710` 的 save/restore 4 行，P1-1）** + §6 的 `:911-912` | `rg 'lastClosure' src/CodeGen` **零命中**（含 `lastClosureCppBase_`）；md5 12/12 | 回 S2-1 后 |
| **S2-4** | `S2.*` 4 条单测 + 笔记 | 单测绿 | 删测试 |
| **S3-0** | 删 `insideSpawn_`（`:1422` + 12 写 + **Guard 的 `:1813/:1833/:1855` + `oldInsideSpawn_` 字段** + 3 注释） | md5 12/12 | 恢复 19 行 |
| **S3a-0** | §1.2/1.3/1.4/1.8 + §1.9（17 项双轨）+ §2.1/2.2/2.3/2.4/2.5 + **§7.1（仅 7.1，不含 7.2）** | 编译过；md5 12/12 | 删新增 |
| **S3a-1** | §1.11 + §5.4 + §5.5 + §8.1 | `rg 'currentReturn'` 仅 `ctx().ret.*`；md5 12/12 | 恢复 |
| **S3a-2** | §8.2（含块级模板） | 同上 | 恢复 |
| **S3a-3** | §8.3（含块级模板） | 同上 | 恢复 |
| **S3a-4** | §8.4 | 同上 | 恢复 |
| **S3a-5** | §7.2 + §8.5 | 同上 | 恢复 |
| **S3a-6** | §8.6（含三处声明上移） | 同上 | 恢复 |
| **S3b-1..3** | §9.1 过渡签名 + 叶子→`genReturnStmt`→`genExpr` 128 调用点 | 每文件 md5 12/12 | 恢复该文件 `ctx()` |
| **S3b-4** | §9.2 终态签名（含三个闭包生成器）+ §9.3 四入口 + 删 `ctx()`/`ctxStack_`/Guard | `rg 'ctx\(\)'` 零命中；md5 12/12 | 恢复 |
| **S3b-5** | 全量 + 笔记 + `ARCHITECTURE.md` | 全绿 | 文档 |

---

## 13. 风险

| 编号 | 风险 | 缓解 |
|---|---|---|
| R1 | S2 漏消费形态 | `rg 'lastClosure'` 41 行逐个归属；S2-3 零命中即证明 |
| R2 | `cp` 与 `init` 不同源 | `cp` 与 `init` 同作用域（§2.6）；4 处生成点紧邻消费 |
| R3 | ~~**S2-2 产物漂移**~~ **已实证未发生（S2-2 实测 12/12 零 DRIFT）** | 机制：字面量闭包时 `cp` 与成员**同源**；内含闭包早被 feature-12 的 `dynamic_cast<FunExpr>` 守卫收窄 ⇒ 新旧两边都走 `mapSemType`。探针 `let r1 = cb(fun(v:int)->int{...}, 5)` 产物为 `int32_t r1 = [&]()`，非 `__GcUClosure_N*` |
| R4 | 双轨期间成员/ctx 不一致 | ctx 在 S3a-0 无人读；每域「改读点+删成员+删三元组」同批 |
| R5 | `ctxStack_` 深度错配 | RAII + `#ifndef NDEBUG assert` |
| R6 | S3b 128 调用点漂移 | 每文件跑 md5 |
| R7 | 返回族多套清除机制 | S3a-1 只保留 `ctx().ret`；md5 判据 |
| R8 | 顺手修 bug | 不做；发现即登记 |
| R9 | 工作量低估 | S3b 拆多提交；单文件 > 50 行即拆 |
| R10 | 闭包生成器不切换 `isCoroutine`（既有不对称） | S3a 保持等价，登记待议；修正留 S4 |
| R11 | `methodThisHandle` 6 处块级 | S3a-5 先判定；属块级改局部变量 |
| R12 | `makeClosureReturnCtx` 的 `coroTaskRetCpp` | 实现已给全；`S2.CoroClosureLetRooted` 覆盖 |
| R13 | ~~`ExprClosureArgs` 回填删除后 `cppBase` 来源不明~~ **已关闭（二审研究定论）** | 该路径写 `CppBaseIsCoro_=false`，而消费段以 `==true` 为前置（`StmtLet:743/759`）⇒ 永不被读；配套 `CodeGen.cpp:660-661/709-710` 已列入 S2-3 同批删除（§5.3） |
| R14 | `genFnRefCallableObjValue` 不填 `cppBase` 的行为收窄（现状可能吃 stale 信号） | S2 后变确定行为（走 `mapSemType` / `auto`）；`S2.FnRefCallableObjLetTyped` 单测 + md5 验证 |

---

## 14. 验收清单

- [ ] `rg -n 'lastClosure' src/CodeGen` 零命中（含 `lastClosureCppBase_` 与 `CodeGen.cpp:660-661/709-710` 的 save/restore）
- [ ] `rg -n 'insideSpawn_' src/CodeGen` 零命中
- [ ] `rg -n 'ctxStack_|ctx\(\)' src/CodeGen` 零命中（终态 A）
- [ ] `rg -n 'currentTParams_|currentReceiverName_|currentReceiverCppType_|currentMethodThisHandle_|currentFunctionIsCoroutine_|currentReturn|futureVars_|futureAliasOf_|suppressSyncDriveCoroCall_|inSyncThreadBlock_|insideSyncBlock_' src/CodeGen` 零命中
- [ ] 22 个状态成员从 `CodeGenerator` 消失
- [ ] md5 12/12 PASS（每步）
- [ ] `aura_tests` 0 failed（+9 条）
- [ ] `used/1..6.aura` 6/6；`compile.cmd` rc=0；`test.aura` md5 不变
- [ ] `feature-15` 笔记：S2/S3 勾选 + 每域回退点 + R10 记录

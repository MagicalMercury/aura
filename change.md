# change.md —— feature-15 / Phase S1：函数体上下文泄漏修复（统一 `FunctionCtxGuard`）

> 来源：`plan/f15-s1-function-ctx-guard.md` **v3**（已过两轮审查；二审 2 P0 / 3 P1 / 4 P2 全部落实）。
> 本文件为**可直接执行**的实现方案：新增 / 修改 / 删除代码逐处给出。
> 日期：2026-12-05　作者：lead（鲸鱼娘）

---

## 0. 概览

| 项 | 值 |
|---|---|
| 目标 | 给 CodeGen 的 **4 个函数体入口**建立统一的上下文「设置 + RAII 恢复」，消除跨函数泄漏 |
| 已验证的坏产物 | **H1/H2/H6/H7 四个**（都是坏 C++：非协程函数里 `co_await`、返回类型不匹配） |
| 涉及文件 | `src/CodeGen/CodeGen.h`、`src/CodeGen/DeclFun.cpp`、`src/CodeGen/DeclGen.cpp` |
| 验证 | 4 个复现件「坏 → 好」；其余样本 **md5 逐字一致**；全量单测 0 failed |
| 明确不做 | 不删成员（S2）、不做 GenContext 全参数化（S3）、不碰根化（S5–S9） |

### 0.1 已复现的证据（本机实测）

```
# H1：ctor 里生成 co_await（普通函数）
aurac scripts/_f15_hazards/H1_ctor_coro_flag/repro.aura --cpp out_verify.cpp -S   → exit=0
out_verify.cpp:86  X* X_ctor(int32_t v0, aura_rt::Io io) {
out_verify.cpp:91  aura_rt::GcString* s_raw = co_await io->readln();

# H2：ctor 里 auto _aw0_t = (co_await t);
# H6：接口默认方法 int32_t run() 里 return make_variant<int32_t,GcString*>(...)
# H7：接口默认方法 Optional<Point*>* pick() 里 make_none<int32_t>()
```

### 0.2 根因

> 只有 `genFunDecl` / `genMethodDecl` 两个入口完整设置「函数体上下文」成员；
> `genConstructor` 与**接口默认方法体**未设置。而下游 `genLetStmt` / `genReturnStmt` 读**成员**而非参数。

**不动面**：`ioInScope_`（4 个入口都已按形参名 `io` 条件设置并复位，见 `DeclFun.cpp:175-177/:682-684/:925-953,953,968`、`DeclGen.cpp:351-355`）；`ioSync_`（全局配置，`CodeGen.h:1621`）。

---

## 1. `src/CodeGen/CodeGen.h` —— 新增（**两处位置不同**）

> ⚠️ **位置说明（审查 P0-1 修正）**：
> - **`FunctionBodyCtx` 必须定义在 `funSignature` 声明（`:748`）之前** —— `:748` 的成员函数声明
>   已用 `FunctionBodyCtx&` 作参数类型，C++ 要求声明点类型可见。**插入 `:396` 的 `private:` 区开头之后**。
> - **`FunctionCtxGuard` 留在类末尾**（`:1780` `DiagnosticEngine& diag_;` 之前）—— 此处
>   `FunctionBodyCtx` 已可见。
> - `IterVarGuard`（`:1786`）在**类外**（类在 `:1781` 结束），不要把任何东西放到那里。

### 1.1a 新增 `FunctionBodyCtx`（插在 **`:396` `private:` 区开头之后**）

```cpp
    // ════════════════════════════════════════════════════════════════════
    // feature-15 S1：函数体上下文 —— 嵌套 RAII Guard
    //   4 个入口（genFunDecl / genMethodDecl / genConstructor / 接口默认方法）
    //   在 genBlock 之前构造；构造=保存旧值+建立本次值，析构=恢复旧值。
    //   不接管 ioInScope_（各入口已按形参名条件管理）与 ioSync_（全局配置）。
    // ════════════════════════════════════════════════════════════════════
    struct FunctionBodyCtx {
        bool isCoroutine = false;
        std::string              returnCppType;          // "" = 无
        std::vector<std::string> returnVariantCppTypes;  // 空 = 无堆联合
        bool                     returnHasNoneVariant = false;
        std::string              returnElem;             // "" = 非 Optional
        // ⚠️ 不含 coroTaskRetCpp：currentCoroTaskRetCpp_ 只由闭包生成器赋值
        //    （ExprClosureCallableObj.cpp:126 / ExprClosureOldPath.cpp:229，均自带 saved/restore）
    };
```

### 1.1b 新增 `FunctionCtxGuard`（插在 **`:1780` `DiagnosticEngine& diag_;` 之前**）

```cpp
    class FunctionCtxGuard {
    public:
        FunctionCtxGuard(CodeGenerator& cg, const FunctionBodyCtx& ctx) : cg_(cg) {
            // ① 保存旧值
            oldIsCoro_          = cg_.currentFunctionIsCoroutine_;
            oldInsideSpawn_     = cg_.insideSpawn_;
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
            cg_.currentReturnCppType_         = ctx.returnCppType;
            cg_.currentCoroTaskRetCpp_.clear();     // 入口清空（值不来自 ctx）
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
            // ③ 恢复旧值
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
```

### 1.2 新增 `fillReturnCtx` 声明（紧随上面）

```cpp
    // 从「返回类型 AST」+「已降级的 C++ 返回类型串」推导返回上下文。
    // ⚠️ 非 const（内部调 mapSemType / optionalElemOf，见 CodeGen.h:468/:505）
    // ⚠️ retCppType 必须是调用方**已经过入口专属降级**的值（auto 降级判据在入口，不得重算）
    // ⚠️ allowAstFallback：是否允许 AST `UnionType` 回退路径（见 §2.1.1 的事故记录）
    //    默认 false。**只有 DeclGen.cpp 的接口默认方法传 true**。
    void fillReturnCtx(const TypeExpr* retType, const std::string& retCppType,
                       FunctionBodyCtx& out, bool allowAstFallback = false);
```

### 1.3 修改 `funSignature` 声明（`:748`）

**原**（S1-1 实测更正：声明第二行带默认实参 `= {}`，原文漏了）：
```cpp
    [[nodiscard]] std::string funSignature(const FunDecl& decl,
                                          const std::vector<std::string>& tparams = {});
```
**新**（加必传 out 参数；唯一调用点在 `DeclFun.cpp:89`）：
```cpp
    [[nodiscard]] std::string funSignature(const FunDecl& decl,
                                          const std::vector<std::string>& tparams,
                                          FunctionBodyCtx& outCtx);
```

---

## 2. `src/CodeGen/DeclFun.cpp` —— 修改

### 2.1 新增 `fillReturnCtx` 实现（建议放在 `funSignature` 之前，`:322` 之前）

```cpp
// feature-15 S1：返回上下文推导（唯一来源）。
//   · returnCppType 用调用方传入的**已降级**值（不重算 mapType，避免复制判据）
//   · variant/none 逐字搬自原 funSignature:357-377 / genMethodDecl:714-734
//   · elem 搬自原 genFunDecl:207 / genMethodDecl:806
void CodeGenerator::fillReturnCtx(const TypeExpr* retType, const std::string& retCppType,
                                  FunctionBodyCtx& out, const bool allowAstFallback) {
    out.returnCppType = retCppType;
    out.returnVariantCppTypes.clear();
    out.returnHasNoneVariant = false;
    out.returnElem = optionalElemOf(retType);   // C3.2：Optional<T> 的 T（none() → make_none<T>）
    if (!retType) return;

    // ① 首选：SemType 路径（E1/E2 —— BodyChecker 已填 inferredType）
    if (retType->inferredType) {
        if (auto* u = dynamic_cast<const UnionSemType*>(retType->inferredType)) {
            std::vector<std::string> cppTypes;
            bool hasHeap = false;
            for (auto& v : u->variants) {
                cppTypes.push_back(v ? mapSemType(*v) : "void");
                if (v && isUnionHeapVariant(v.get())) hasHeap = true;
                if (v && dynamic_cast<const NoneSemType*>(v.get()))
                    out.returnHasNoneVariant = true;
            }
            if (hasHeap) out.returnVariantCppTypes = std::move(cppTypes);
            return;
        }
    }

    // ② 回退：AST UnionType 路径（**E5 接口默认方法必经此路**；其它入口必须关掉，见 §2.1.1）
    //    审查 P1-1：接口方法的 AST `m.returnType` 只经 TypeResolver.cpp:547 的 resolveType，
    //    不填 inferredType ⇒ `m.returnType->inferredType == nullptr`。
    //    AST 节点是 `src/AST/Type.h:77` 的 UnionType，成员名 `types`（不是 variants）。
    if (!allowAstFallback) return;
    if (auto* ut = dynamic_cast<const UnionType*>(retType)) {
        std::vector<std::string> cppTypes;
        bool hasHeap = false;
        for (auto& v : ut->types) {
            if (!v) { cppTypes.push_back("void"); continue; }
            std::string ct = mapType(*v);
            cppTypes.push_back(ct);
            // 堆变体判据：GC 指针 或 接口/Iterator 视图（视图含 self GC 指针，需 Variant 封装）
            if (isGcPointerType(ct) || isIfaceViewTypeName(ct)) hasHeap = true;
            if (auto* nt = dynamic_cast<const NamedType*>(v.get()))
                if (nt->name == "None") out.returnHasNoneVariant = true;
        }
        if (hasHeap) out.returnVariantCppTypes = std::move(cppTypes);
    }
}
```

#### 2.1.1 【事故记录 · S1-6 发现并修复】AST 回退必须按入口开关

**事故**：S1-1 加入的 AST `UnionType` 回退是**无条件**的；S1-4 让 `funSignature` 也调用
`fillReturnCtx` ⇒ 具名函数的 `string | None` 也开始命中回退 ⇒ `hasHeap = true` ⇒
`returnVariantCppTypes_` 被填成 `{"GcString*", "NoneType"}` ⇒ `genReturnStmt` 从
`make_none<GcString*>()` 改成 `make_variant<…>(1, &_bx0)`。

**复现**：`fun f() -> string | None { return None }`
- HEAD 产物：`return aura_rt::make_none<aura_rt::GcString*>();`
- S1-4 后：`return aura_rt::make_variant<aura_rt::GcString*, aura_rt::NoneType>(1, &_bx0);`
- 被 `test/compile_time/test_p8_s6fix3.cpp:84` 的
  `Phase8S6Fix3.T68NoneLiteralReturnBoxedAsMakeNone` 抓住（S1-6 重建 `test/build` 后才暴露）。

**为什么 md5 基线没拦住**：12 个基线样本**没有一个**覆盖「具名函数直写 `T|None` 联合」。
⇒ 两条教训：
1. **md5 基线只覆盖它收录的形态**，不能替代全量单测；
2. **跑单测前必须 `cmake --build test/build`**——S1-4/S1-5 报的 `1945/1945` 是跑**旧 exe**
   得出的，对那两批的 src 改动**没有判别力**（主 Agent 当时的复核同样失效）。

**修法**：`fillReturnCtx` 增加 `bool allowAstFallback = false`：
- `funSignature`（S1-4）/ `genMethodDecl`（S1-5）：**不传 ⇒ false** ⇒ 与 HEAD 的
  「只有 `inferredType` + `UnionSemType` 路径」逐字等价（T68 回绿）。
- `DeclGen.cpp` 的接口默认方法（S1-3）：**传 `true`** ⇒ 保留 H9-b/H9-c 的能力。

> ⚠️ **等价性边界（S1-3 必须实测）**：AST 回退路径的 `hasHeap` 用
> `isGcPointerType(ct) || isIfaceViewTypeName(ct)` 近似 SemType 路径的 `isUnionHeapVariant`。
> 若两者在「接口/Iterator 视图 union」上不等价 ⇒ 需补第三判据。
> **测试用例见 §5.4 的 H9-b（普通 union）/ H9-c（视图 union）**。
>
> ⚠️ **`optionalElemOf` 的 AST 覆盖边界（审查 P2-3）**：它只认 `NamedType "Optional"`
> （`TypeMap.cpp:328-334`）⇒ 返回类型写成**别名**（`type MaybePoint = Optional<Point>`）
> 或 `Point|None` union 时，`returnElem` 为空。H7 只覆盖直写形态；
> 别名/union 形态登记为**已知边界**，S1-3 补一条别名用例确认现象（不阻塞本阶段）。

### 2.2 改造 `funSignature` 定义（`:322-323` 签名 + `:357-377` 替换）

**签名改**（`:322-323`）：
```cpp
std::string CodeGenerator::funSignature(const FunDecl& decl,
                                         const std::vector<std::string>& tparams,
                                         FunctionBodyCtx& outCtx) {
```

**删除 `:357-377` 整段**（`currentReturnCppType_ = retType;` 至 `}` 结束），**替换为**：
```cpp
    // feature-15 S1：返回上下文写入调用方的 ctx（不再直接写成员）
    fillReturnCtx(decl.returnType.get(), retType, outCtx);
    outCtx.isCoroutine = isCoro;
```

> ⚠️ **必须在原 `:357` 的位置**（即 `:341-355` 的 auto 降级与 F 登记**之后**、`:380-381` 的
> `if (retType == "aura_rt::NoneType") retType = "void";` **之前**）——因为
> `currentReturnCppType_` 现状存的是**降级后但未做 NoneType→void 转换**的值。
> 若把本调用挪到 `:381` 之后，`returnCppType` 会从 `"aura_rt::NoneType"` 变成 `"void"` ⇒ 行为改变。

**保留不动**：`:350-355`（`gcUClosureReturningFns_` / `aliasRetTransparentFns_` 登记）、
`:379-381`（`fn` 与 NoneType→void）。

### 2.3 改造 `genFunDecl`（`:60` 起）

**删除**（由 Guard 接管）：
- `:63` `currentFunctionIsCoroutine_ = isCoro;`
- `:66` `lastClosureIsCoro_ = false;`
- `:73` `futureVars_.clear();`
- `:74` `futureAliasOf_.clear();`
- `:207` `currentReturnElem_ = optionalElemOf(decl.returnType.get());`

> `:62` 的 `const bool isCoro` **保留**（Guard 建 ctx 要用）。

**`^ :89` 替换**：
```cpp
    // 原：const std::string sig = funSignature(decl, tparams);
    FunctionBodyCtx fctx;
    const std::string sig = funSignature(decl, tparams, fctx);
    FunctionCtxGuard funcGuard(*this, fctx);   // 作用域覆盖到函数末尾（含 genBlock :241）
```

> Guard 必须在 `funSignature` **之后**构造（`funSignature` 现在只写 `fctx`，不写成员），
> 且在 `:205` 的 `out << tprefix << sig << " {\n";` 之前——这样形参根化（`:213-239`）与
> `genBlock`（`:241`）都在干净上下文下运行。
> `:77` 的 `currentTParams_ = tparams;` **保留**（不在 Guard 清单内）。
>
> ⚠️ **`:63-88` 在 Guard 之前运行（旧上下文）**——审查 P2-3 已核：该区间只有 `currentTParams_`
> （保留）与 `funSignature` 的入参；`currentFunctionIsCoroutine_` 的读点全在
> `StmtLet.cpp` / `StmtSync.cpp` / `StmtSpawn.cpp` 的**语句级** ⇒ **无实际影响**。S1-4 复测确认。

### 2.4 改造 `genMethodDecl`（`:418` 起）

> **行号说明**：下面括号里的「现 `:NNN`」是 S1-4 完成后的实测行号（S1-1/S1-2/S1-4 已使全文偏移）。

**删除**（由 Guard 接管）：
- **现 `:617` `currentFunctionIsCoroutine_ = isCoro;`**（原 `:586`）← 审查 P1-1 的漏项（对称 `genFunDecl:63`）。
  Guard 在现 `:745` 才构造；若不删它，Guard 保存/恢复的是「刚设置的值」而非**入口旧值** ⇒ RAII 语义被破坏
- **现 `:619` `lastClosureIsCoro_ = false;`**（原 `:588`）
- **现 `:621` `futureVars_.clear();`**（原 `:590`）
- **现 `:622` `futureAliasOf_.clear();`**（原 `:591`）
  > ⚠️ **这三行是本稿原先的遗漏（S1-5 前置核查补入）**：它们与 `genFunDecl` 的
  > `:66/:73/:74` 完全对称，而 S1-4 已把函数侧那三条删掉。若方法侧保留：
  > ① 与函数侧不对称；② 它们都在 Guard 构造**之前**执行 ⇒ Guard 保存到的是
  > 「已被清空的值」而非入口旧值，RAII 语义不完整（当前产物相同只因
  > 每个入口都会清，属巧合而非设计）。**必须一并删除。**
- **现 `:745-765` 整段**（原 `:714-734`）：`currentReturnCppType_ = retType;` … `:765` 的 `}` 结束
- **现 `:837` `currentReturnElem_ = optionalElemOf(decl.returnType.get());`**（原 `:806`）

> ⚠️ **不要删**现 `:272` / `:893` 的 `currentReturnElem_.clear();`（函数/方法末尾的隔离清空），
> 也不要删 `:869` 的 `genBlock(out, *decl.body, isCoro)`。

**在现 `:745` 原位置插入**（即被删那段 `currentReturnCppType_ = retType;` 的起点）：
```cpp
    // feature-15 S1：返回上下文写入 ctx
    FunctionBodyCtx mctx;
    fillReturnCtx(decl.returnType.get(), retType, mctx);
    mctx.isCoroutine = isCoro;
    FunctionCtxGuard funcGuard(*this, mctx);   // 作用域覆盖到方法末尾（含 genBlock）
```

> `isCoro` 是 `genMethodDecl` 内既有局部（现 `:616` 定义；`:852` 处已用 `(isCoro ? "Global" : "ThreadLocal")`）。
> ⚠️ Guard 构造后，`:795-805` 的 receiver 处理（`currentReceiverName_` /
> `currentMethodThisHandle_`）在 Guard 内部执行——这些成员**不在 Guard 清单**，行为不变。
>
> ⚠️ **知识留存（S1-4 报告的建议，采纳）**：被删段里那段 **P1-2 取舍说明**
> （`isUnionHeapVariant` 而非 `isHeapSemType`：接口/Iterator 视图变体含 self GC 指针，
> 也需 Variant 堆封装，否则 `-> Iterator<int>|None` 返回 `range()` 不装箱 → C++ 编译失败）
> 在本方法处的副本会被删除。**S1-5 必须把这段理由搬进 `fillReturnCtx` 的实现处**
> （§2.1 的 `if (v && isUnionHeapVariant(v.get())) hasHeap = true;` 上方），
> 否则全仓只剩 `isUnionHeapVariant` 的定义处无理由说明。

### 2.5 改造 `genConstructor`（`:869` 起）

**在 `:925`（`ioInScope_ = false;`）之后插入**：
```cpp
    // feature-15 S1：ctor 函数体上下文（修 H1/H2）—— 不接管 ioInScope_（:925/:953/:968 自管）
    FunctionBodyCtx cctx;                        // isCoroutine=false，返回上下文全空
    FunctionCtxGuard funcGuard(*this, cctx);     // 作用域到 :969 之后
```

**保留不动**：`:925` `ioInScope_ = false`、`:952-953` 的 io 条件置位、`:963` `genBlock(..., false)`、
`:964-969` 的收尾（`clearVarTrackingState` / `callableObjVars_` / `ioInScope_ = false` / `currentTParams_.clear()`）。

#### 2.5.1 【S1-0 新发现】必须补登记形参的值类型身份，否则 H1 只修一半

`valueTypeVarNames_` 是 S1 范围里的**第三个状态族**（前两个是 `currentReturn*` 与
`currentFunctionIsCoroutine_`）。它决定 `ExprMethodCall.cpp:555-586` 里接收者用 `.` 还是 `->`。

实测证据（S1-0，`scripts/_f15_md5/out/H1.cpp`、`H4.cpp`）：**同一个 `io` 形参**
- 在 `genFunDecl` 生成的 `f` 体里：`io.println(_h0_0.get());`（`.`, 正确）
- 在 `X_ctor` 体里：`aura_rt::GcString* s_raw = co_await io->readln();`（`->`, 坏 C++）

根因链：`genFunDecl:178-179` 与 `genMethodDecl:685-686` 都是
`registerParamTracking` + `registerRawParamTracking` **成对**调用；而 ctor 的 `:952-962`
循环**只有** `registerRawParamTracking`（`:961`）⇒ `valueTypeVarNames_` 不含 ctor 的
值类型/接口形参 ⇒ `io` 落到 `ExprMethodCall.cpp:571-573` 的兜底 `access = "->"`。
（`registerParamTracking:24-40` 里 `BuiltinRegistry::findType("Io") != nullptr &&
!isHeapType("Io")` 一命中就会 insert `io`。）

**在 `:961`（`registerRawParamTracking(p);`）之前插入一行**：
```cpp
        registerParamTracking(p);   // feature-15 S1：ctor 形参值类型身份（io 等）⇒ 体内用 `.` 而非 `->`
```

> **为什么必须在 S1-2 一起做（⚠️ S1-2 消融实测后修正因果）**：
> `FunctionCtxGuard` 不管 `valueTypeVarNames_`，此前 ctor 只调 `registerRawParamTracking`。
> 但**因果比本稿初版写的更细**：`ExprMethodCall.cpp:407-425` 的 `_sync` 捷径分支里
> `rawOss << obj << "." << e.method << "_sync("`（`:418`）——**`.` 是硬编码的**，
> 根本不走 `:560-586` 的访问字符判定。⇒ **对有 async 变体的 Io 方法（`readln` / `println` …），
> 只加 Guard 就足以生成 `io.readln_sync()`**，H1 样本恰好只覆盖这条捷径，
> 所以单看 H1 会把本行误判为冗余。
>
> **消融实测（2026-12-05，本仓实测）**：探针 `scripts/_tmp/probe_ctor_file_exists.aura`
> —— ctor 体调 `io.file_exists("probe.txt")`（`file_exists` 属 `kSyncIoMethods`、
> **无 async 变体** ⇒ 落到通用访问判定）：
> - 注释掉本行 ⇒ `bool b = io->file_exists(...)`（值类型用 `->`，坏 C++）
> - 恢复本行   ⇒ `bool b = io.file_exists(...)` ✅
>
> ⇒ 本行修的是「ctor 形参上**不走 `_sync` 捷径**的方法调用」（`file_exists` / `cwd`，
> 以及 ctor 的接口/值类型形参上的任何方法调用），**不是冗余**。
> H1 只验捷径路径，**必须补一个通用路径样本**（见 §5.4 的 `H10`）。
>
> **§3.1 是同一类缺陷**：S1-3 落地前**先做同款消融探针**，不要照抄本段因果。

### 2.6 `genMainEntry` —— **不改**（E4 已删除）

`DeclFun.cpp:1009-1044` 只生成 `int main` 调用壳、无 `genBlock`；`aura_main` 的函数体由
`genFunDecl`（§2.3）覆盖。其 `mainIsCoro` 判据是 `coroutineFunctions_.contains(mainDecl.name)`（`:1020`）。

---

## 3. `src/CodeGen/DeclGen.cpp` —— 修改（接口默认方法体，E5）

**在 `:347` 之后、`:351`（`const bool savedIoInScope = ioInScope_;`）之前插入**：
```cpp
            // feature-15 S1：接口默认方法体的函数体上下文（修 H6/H7）
            FunctionBodyCtx ich;
            ich.isCoroutine = ifaceCoro;
            fillReturnCtx(m.returnType.get(), retType, ich);
            FunctionCtxGuard funcGuard(*this, ich);   // 作用域到本方法体结束
```

> `retType` 是 `:303` 已算好、`:304` 已做 NoneType→void 的值——**直接传**，不要重算。
> **不碰** `:351-355` 的 `ioInScope_` 保存/恢复；**不碰** `:339-344` 的 receiver 三件套。

#### 3.1 【S1-0 新发现】接口默认方法体也必须补登记形参的值类型身份

接口默认方法体现在只有 `ioInScope_`（`:351-353`）与 receiver 三件套，**既没有**
`registerParamTracking` 也**没有** `registerRawParamTracking`（对比 `genMethodDecl:685-686`
的成对调用）⇒ 形参 `io` 的产物写成 `io->readln()`（值类型用 `->` ⇒ 坏 C++）。
实测证据：`scripts/_f15_md5/out/H4.cpp:13`
`aura_rt::GcString* s_raw = co_await io->readln();`，而同文件 `:20` 的 `runFn`
（由 `genMethodDecl` 路径生成）用的是 `.`。

**在 `:351`（`const bool savedIoInScope = ioInScope_;`）之前插入**：
```cpp
            // feature-15 S1（S1-0 新发现）：接口默认方法形参的值类型身份登记
            for (const auto& p : m.params) registerParamTracking(p);
```

> ⚠️ **只加 `registerParamTracking`，不要加 `registerRawParamTracking`**：
> 后者会把标识符生成改成 `p.get()`，而接口默认方法体**没有**为形参生成
> `GcRootHandle` / `ViewRoot` 包装（对照 ctor `:933-951` 的包装循环）
> ⇒ 会直接制造新的坏 C++。`registerParamTracking` 只影响 `.` / `->` 选择，形态安全。
>
> ⚠️ `:362` 的 `clearVarTrackingState()` **保留**：Guard 析构时恢复入口快照，
> 先 clear 后恢复的顺序正确。
>
> ⚠️ **NoneType 差异（审查 P2-4）**：E5 传的 `retType` 是 `NoneType→void` **之后**的值，
> 而 `funSignature` 路径的 `currentReturnCppType_` 是转换**之前**的值（`aura_rt::NoneType`）。
> 若某接口默认方法返回 None 且走 `genReturnStmt` 的隐式装箱分支，两者可能不等价 ⇒ S1-3 必须补正例。
>
> **正例编号（审查 P2-1：用 H9 系列，避免与 hazards 报告的 H8=`currentCoroTaskRetCpp_` 混淆）**：
> - **H9-a**：接口默认方法 `-> None`
> - **H9-b**：接口默认方法返回 `int|string` union（验 AST 回退路径的 `make_variant` 装箱）
> - **H9-c**（形态可用则补）：接口默认方法返回 `-> Iterator<int>|None`（验 `isIfaceViewTypeName` 判据）

---

## 4. 影响分析

| 组件 | 改动 |
|---|---|
| `CodeGen.h` | +`FunctionBodyCtx` +`FunctionCtxGuard` +`fillReturnCtx` 声明；`funSignature` 声明加参数 |
| `DeclFun.cpp` | +`fillReturnCtx` 实现；`funSignature` 改造；`genFunDecl`/`genMethodDecl`/`genConstructor` 接入 |
| `DeclGen.cpp` | 接口默认方法接入 |
| 生成产物 | **H1/H2/H6/H7 四个复现件必然变**（坏→好）；其余 md5 逐字一致 |

### 回退

删 Guard 三处 + 恢复 §2.3/§2.4 删除的语句 ⇒ 完全回到现状。

### ⚠️ 产物变化处理

`H3`（ctor 返回上下文）与 `H5`（接口默认方法 future）二审未定论 ⇒ **S1-0 先用
`scripts/_f15_hazards/verify.ps1` 复核**「`co_await` 所在函数的返回类型是否为 `aura_rt::task<...>`」。
若它们也属泄漏，则「必然变化」样本扩到 5/6 个，验收边界**只增不减**。

---

## 5. 测试计划

### 5.1 前置（S1-0）

1. `git rev-parse HEAD` + `git status --short` 行数 + **全量单测实测数字**（文档里的 1945/1945 以实测为准）
2. 新建 `scripts/f15_md5_baseline.ps1`：
   - 输入：固定样本集（`scripts/f21_p6_b2_probe_io_closure_baseline.aura`、`f21_p7_q3_implicit_tparam.aura`、
     `f21_p7_s4_w16_lib.aura`+`_main.aura`、`f21_p6_b2_multi/{aaa,main}.aura`、**H1/H2/H6/H7 的 repro.aura**）
   - 动作：`aurac <src> --cpp <out> -S` → `Get-FileHash -Algorithm MD5`
   - 输出：`scripts/_f15_md5/baseline.json`（`-Save`）/ 比对模式
3. 新建 `scripts/_f15_hazards/verify.ps1`：判 4 个复现件产物（见 5.2）

#### 5.1.1 S1-0 实测结论（已执行，2026-12-05）

| 项 | 实测值 |
|---|---|
| HEAD | `bd3e4a1679b1aaccc59f4d9230669ea78ec85c31` |
| `git status --short` | 7 行（6 个既有改动 + `feature-22` 笔记等；**均非 S1-0 产生**） |
| `aura_tests` | **1945 tests / 1945 passed / 0 failed**（文档旧数字巧合一致，但本次为实测） |
| `example/test.aura` md5 | `5f1760a5a360f4139d176434775abddd` ✅ |
| 产物 md5 基线 | `scripts/_f15_md5/baseline.json`，**11 个键**（4 个 f21 样本 + H1–H7） |
| 可重复性 | 连续两次比对 11/11 PASS；篡改基线的负例 → `DRIFT`、exit 1 |
| `verify.ps1` | `H1/H2/H6/H7 = RED`（exit 0），判据对现状**有判别力** |

**实测踩到的四个事实（后续各步必须照此执行）**：

1. **多模块输入时 `--cpp <路径>` 是输出目录**，不是文件：`f21_p7_s4_w16_main.aura` 与
   `f21_p6_b2_multi/main.aura` 各生成 **6 个文件**（`aura.meta.*` + 各模块 `.cpp/.h`）。
   ⇒ 这两个键的 md5 = **目录内全部产物的聚合哈希**（算法在脚本注释里），不能按单文件取。
2. **`example/used/1-6.aura` 这个文件不存在**（全仓零命中）。§5.3 的回归口径改为
   `example/used/1.aura` … `6.aura` 逐个跑（6 个文件，`example/compile.cmd` 硬编码 `test.aura`，不适用）。
3. **`scripts/` 整个目录被 `.gitignore:19` 忽略** ⇒ 上述脚本与基线**不入 git**，
   只存在于本机工作区。清理工作区/换机器后需重跑 `-Save` 重建。
4. **本机 pwsh 是 ConstrainedLanguage**：`powershell -File <脚本>` 报 `DotSourceNotSupported`，
   裸 `& .\x.ps1` 报 `UnauthorizedAccess`。**可行配方（S1-1 实测）**：
   `Set-ExecutionPolicy -Scope Process Bypass -Force; & .\scripts\<x>.ps1`
   （进程级即可，**不需要**完整权限升级）。
5. **跑 `aura_tests.exe` 前必须重定向 temp**：沙箱不让写系统 temp，会报
   `Error: cannot write 'C:/Users/.../Temp/.../main.cpp'`。
   设 `$env:TEMP = $env:TMP = 'D:\you\Aura\scripts\_tmp'` 即可。

### 5.2 修复判据（脚本化）

| 件 | 判据 |
|---|---|
| H1 | **双判据（S1-0 加严）**：① ctor 体内 `co_await` 计 0；② ctor 体内 `io` 的访问是 `io.` 而非 `io->`。脚本用**简化规则**：每行 `co_await` 向上找最近函数签名，判其返回类型是否 `aura_rt::task<`。**S1-0 先用该脚本判现状 4 个坏样本，必须全红**（否则脚本无判别力）。**S1-0 实测**：产物 `H1.cpp:89` = `co_await io->readln()` ⇒ ①② 皆红 |
| H2 | ctor 体无 `_aw0_t` / 无 `co_await` |
| H6 | `int32_t run()` 的 `return` 无 `make_variant` |
| H7 | `Optional<Point*>* pick()` 生成 `make_none<Point*>()` 或等价正确形态；对照组 = 同文件 `X::pick()`（`genMethodDecl` 路径）已正确生成 `make_none<Point*>()` |

> **H3/H4/H5 复核结论（S1-0 定论，原「二审未定论」已关闭）**：
> 三者的 `co_await` 所在函数签名都是 `aura_rt::task<...>` ⇒ **不带 ctx 泄漏**，判据如实报绿。
> 但 **H4 必然是「产物变化样本」**：§3.1 补的 `registerParamTracking` 会把
> `H4.cpp:13` 的 `io->readln()` 改成 `io.readln()`。H3/H5 无会变化的直接证据，
> 若 S1-2..S1-5 后它们发生 DRIFT，**必须逐字节归因**。
>
> **H6/H7「判据转正 ≠ 产物可编译」**：H4/H5/H6/H7 现状都还带 **bug-117**
> （`{PFunc::runFn, o} → P` 无法转换）。⇒ S1-3/S1-6 加一条**信息项**：
> `g++ -std=gnu++20 -fsyntax-only -w -I . -I runtime <产物>`，记录错误集合；
> 验收口径是「**错误集合不新增，且 ctx 类错误消失**」，**不是**「编译全绿」。

### 5.3 回归

- `aura_tests` **0 failed**（S1-0 实测基线：**1945/1945**）
- `example/used/1.aura` … `6.aura` 逐个 rc=0（**`1-6.aura` 这个文件不存在**，S1-0 已更正口径）
- `example/compile.cmd` + `test.exe` rc=0（**`test.aura` 不改**，md5 红线 `5f1760a5a360f4139d176434775abddd`）
- md5：**必然变化样本 = H1 / H2 / H4 / H6 / H7（5 个）**；
  其余 6 个（`b2_io_closure` / `p7_q3_implicit` / `p7_s4_w16` / `p6_b2_multi` / H3 / H5）逐字一致

### 5.4 新增单测（`test/codegen/test_codegen_f15_ctx_guard.cpp`，9 条）

| 用例 | 覆盖 |
|---|---|
| `CtxGuard.CtorNoCoroAwait` | H1（ctor 无 `co_await`） |
| `CtxGuard.CtorNoFutureVars` | H2（ctor 无 `_aw0_t`） |
| `CtxGuard.IfaceReturnVariant` | H6（`int32_t run()` 无 `make_variant`） |
| `CtxGuard.IfaceNoneElem` | H7（`Optional<Point*>` 的 `make_none<Point*>`） |
| **`CtxGuard.IfaceUnionBoxing`** | **H9-b**：接口默认方法返回 `int\|string` union ⇒ 必须生成 `make_variant`（验 §2.1 的 AST 回退路径） |
| **`CtxGuard.IfaceNoneTop`** | **H9-a**：接口默认方法 `-> None` ⇒ 产物正确（验 NoneType→void 差异） |
| **`CtxGuard.CtorParamNonSyncIo`** | **H10（S1-2 新增）**：ctor 体调 `io.file_exists(...)` ⇒ 必须是 `io.file_exists`，**不得** `io->file_exists`。这是**唯一**能覆盖 §2.5.1 那行 `registerParamTracking` 的样本（H1 的 `readln` 走 `_sync` 硬编码捷径，覆盖不到它，消融实测见 §2.5.1） |

> **H10 的来源与必要性（S1-2 消融实测）**：本鲸鱼娘把 §2.5.1 那行注释掉重编，
> ctor 体立刻从 `io.file_exists(...)` 退化成 `io->file_exists(...)`（坏 C++），
> 恢复后复原 ⇒ 该行是**真修复**。但现有 11 个基线样本**没有一个覆盖这条路径**
> （H1 的 `readln`、探针的 `println` 都走 `_sync` 捷径），
> 所以必须新增 H10，否则这行代码无测试覆盖，后续回退无人发现。

> H9-c（`Iterator<int>\|None` 视图 union）若当时语法可用则补第 7 条；
> 别名形态（`type MaybePoint = Optional<Point>`）按 §2.1 的**已知边界**处理，只登记不阻塞。

---

## 6. 分步实施（每步单独提交，可停可回退）

| 步 | 内容 | 判据 | 回退粒度 |
|---|---|---|---|
| **S1-0** | 基线三件套（§5.1）+ H3/H5 复核 + `verify.ps1` 对现状 4 个坏样本判定为「红」 | 基线可重复；脚本先验红 | —— |
| **S1-1** | §1.1a + §1.1b + §1.2 + §2.1（`FunctionBodyCtx`/`FunctionCtxGuard`/`fillReturnCtx`，**零调用**） | 编译通过；全量单测绿 | 删四个新增 |
| **S1-2** | §2.5（`genConstructor` 接入）——**修 H1/H2** | H1/H2 转正；其余 md5 一致 | 删 `:925` 后的 3 行 |
| **S1-3** | §3（接口默认方法接入）——**修 H6/H7** | H6/H7 转正；其余 md5 一致 | 删 `DeclGen.cpp:347` 后的 6 行 |
| **S1-4** | §1.3 + §2.2（`funSignature` 改 3 参 + 删 `:357-377`）+ §2.3（`genFunDecl` 接入，删 `:63/:66/:73/:74/:207`） | 全样本 md5 一致 | **三处一起回退**（见下） |
| **S1-5** | §2.4（`genMethodDecl` 接入，删 `:586/:714-734/:806`） | md5 一致 | **三处一起回退**（见下） |
| **S1-6** | 4 条单测 + 全量回归 + 更新 `feature-15` 笔记 | 全绿 | —— |

> **顺序说明（审查 P1-2 修正）**：**先做「从未设置」的入口（S1-2/S1-3）**——它们是 4 个坏产物的直接修复，
> 且**不依赖** `funSignature` 改造 ⇒ 风险最低，先拿到收益。
>
> **回退粒度（审查 P1-2 要求）**：S1-4/S1-5 若 md5 漂移且无法归因，必须**整组回退**：
> ① `funSignature` 声明与定义改回 2 参；② 恢复 `:357-377`（及 `:714-734`）的成员赋值；
> ③ 恢复 `:63/:66/:73/:74/:207`（及 `:586/:806`）的删除点；
> ④ **删除 S1-4/S1-5 新增的 `FunctionBodyCtx fctx;` / `FunctionCtxGuard funcGuard` 两行**
>    （审查 P2-2：否则 Guard 还在、`funSignature` 又恢复写成员 ⇒ 双源）。
> **否则会留下「`currentReturn*` 不再被赋值、也没有 Guard 接管」的半成品状态。**
> S1-2/S1-3 的收益**不依赖** S1-4/S1-5，可单独保留。

---

## 7. 验收清单

> **状态：全部通过（2026-12-05）**，逐项实测值见括号。

- [x] H1/H2/H6/H7 四个复现件产物转正（脚本化判据全绿；**H1 双判据同时绿**：无 `co_await` 且 `io.`）
- [x] 必然变化样本恰为 **H1/H2/H4/H6/H7**（另 **H10 为新增样本**）；其余 6 个（4 个 f21 + H3 + H5）md5 逐字一致
- [x] `aura_tests` **0 failed**（最终 **1954/1954**）
- [x] `example/used/1.aura`…`6.aura` **6/6**（compile=0 / run=0）；`example/compile.cmd` rc=0
- [x] **9 条**新单测绿（`test/codegen/test_codegen_f15_ctx_guard.cpp`）
- [x] **全量单测 0 failed**（1945 + 9 = 1954；含 `Phase8S6Fix3.T68` 回绿）
- [x] **信息项**：H4/H5/H6/H7 的 `-fsyntax-only` 错误集合**只剩 bug-117**（ctx 类错误全部消失）
- [x] 5 个状态成员在 `DeclFun.cpp` **零赋值命中**（`currentReturnCppType_` / `currentReturnVariantCppTypes_` /
      `currentReturnHasNoneVariant_` / `currentReturnElem_` / `currentFunctionIsCoroutine_` / `lastClosureIsCoro_ = false`）
- [x] `feature-15` 笔记：已加「## S1 实施记录（2026-12-05）」（含产物归因表、状态族归属、T68 事故、遗留）

### 7.1 最终实测基线（提交前状态）

| 项 | 值 |
|---|---|
| `git rev-parse HEAD` | `bd3e4a1679b1aaccc59f4d9230669ea78ec85c31`（未提交） |
| `src/` diff | `CodeGen.h` +122/−1、`DeclFun.cpp` +149/−66、`DeclGen.cpp` +7 ⇒ 212 insertions / 66 deletions |
| 新增单测 | `test/codegen/test_codegen_f15_ctx_guard.cpp`（9 条） |
| `aura_tests` | **1954 / 1954 passed / 0 failed** |
| md5 基线 | `scripts/_f15_md5/baseline.json` **12 键 / 12 PASS** |
| `verify.ps1` | exit 0，H1/H2/H6/H7/H10 GREEN，H3/H4/H5 review-green |
| `example/test.aura` | md5 `5f1760a5a360f4139d176434775abddd` 未变 |

---

## 8. 已知风险

| 编号 | 风险 | 缓解 |
|---|---|---|
| **R1** | `fillReturnCtx` 抽取漏搬（variant/none/elem 任一条） | `grep currentReturnCppType_` 零命中作为验收；逐条比对原 `:357-377`+`:207`/`:806` 与 `:714-734` |
| **R2** | `funSignature` 位置挪动导致 NoneType 语义变化 | §2.2 已钉死：**必须在原 `:357` 位置调用**（在 `:380-381` 之前） |
| **R3** | 嵌套类写法在 GCC 13 上的完整类上下文 | S1-1 最小编译验证（二审已确认按标准可行） |
| **R4** | `currentCoroTaskRetCpp_` 与闭包生成器的 saved/restore 叠加 | Guard 只清空/恢复；S1-4 实测闭包用例 |
| **R5** | ~~H3/H5 复核后边界扩大~~ **已定论（S1-0）** | 三者判绿（`co_await` 所在函数均为 `task<...>`，非泄漏族）；边界定为 **H1/H2/H4/H6/H7** 五个必然变化，H3/H5 若 DRIFT 必须归因 |
| **R7** | **`valueTypeVarNames_` 族未进 Guard**（S1-0 新发现）：Guard 只管 `currentReturn*` / coro 标志 / `futureVars_`，而 ctor 与接口默认方法还缺 `registerParamTracking` ⇒ 只加 Guard 会留下 `io->readln_sync()` 这类坏 C++ | §2.5.1 / §3.1 已把 `registerParamTracking` 列入 S1-2 / S1-3 的必需改动；验收时 H1 必须**双判据**同时绿 |
| **R6** | `futureVars_`/`futureAliasOf_` 深拷贝开销 | 先测量；>8 项改 swap（S2） |

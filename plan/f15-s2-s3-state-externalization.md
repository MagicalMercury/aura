# feature-15 S2 + S3 统一实施计划：CodeGen 状态机显式化（信号消除 → 状态外置）

- **Plan 标题**：feature-15 S2 + S3 统一 plan —— 闭包信号消除（S2）与函数上下文外置（S3，终态 A 全参数化）
- **作者**：lead（主 Agent）；取证 `f22-research`
- **日期**：2026-12-06 v3（v1 初稿 / v2 修一审 1P0+6P1+6P2 / **v3 修二审 1P0+5P1+4P2**）
- **相关模块**：`src/CodeGen/**`
- **依据**：`issues/features/feature-15-codegen-state-machine-refactor.md` §2.1/§2.2/§2.3/§8.2/§8.3；
  取证报告 `scripts/f15_s2_s3_recon.md`

---

## 0. v3 修订摘要（对二审意见的逐条响应）

| 二审项 | 处置 | 位置 |
|---|---|---|
| **P0-1** 子 ctx 两种模型互相矛盾 | **统一为模型 2「就地快照」**：不创建子帧对象、不压子栈；`ctx()` 永远返回当前入口的**完整** `FunctionGenContext&`；闭包生成器就地快照 `ctx.ret`（1 次整体拷贝）+ `ctx.tParams`（仅 OldPath），生成后恢复；其余字段直接读写父 ctx；**删除 `parent` 字段** | §3.2.2.1 |
| **P1-1** `genExpr` 4 参无默认值 ⇒ 128 调用点不可分批 | 过渡期用**指针默认 `nullptr`**：`genExpr(expr, isCoro, FunctionGenContext* c = nullptr, ClosureProps* out = nullptr)`，内部 `c ? *c : *ctxStack_.back()` | §3.2.4.1 |
| **P1-2** 双轨 Guard 的 const/类型不匹配 | Guard 参数改 **`FunctionGenContext&`（非 const）**；`ctxStack_` 存非 const 指针；`ctx()` 提供 **const / 非 const 双重载** | §3.2.2 |
| **P1-3** S3a-0 改名清单漏 3 类 | 补全：`funSignature` 声明 `CodeGen.h:772` / 定义 `DeclFun.cpp:375`；Guard 构造 `:1810`；`fillReturnCtx` **内部字段** `DeclFun.cpp:328-331/347/349/369/371` → `out.ret.*` | §3.2.2 / §3.2.2.0 |
| **P1-4** 写点表缺返回族 | 新增返回族写点清单，**并补两条审查未列的点**：`ExprAccess.cpp:618/623`、`ExprBinary.cpp:106/110`（临时注入 + 恢复） | §3.2.3 |
| **P1-5** `makeClosureReturnCtx` 未定义 | 给出**完整实现**（含 `coroTaskRetCpp` 的父值继承规则） | §3.2.2.2 |
| **P2-1** 双轨 Guard 代码省略占位 | plan 保留省略，但标注「**转 change.md 时必须给 18 成员三清单全量**」 | §3.2.2 |
| **P2-2** 「16 字段」措辞 | 统一为「**顶层 11 字段、语义 16**（`ret` 内 5）」 | §3.2.1 |
| **P2-3** `allowAstFallback` 第 4 参已存在 | §3.2.2 注明：`CodeGen.h:420` 已有 `bool allowAstFallback = false`，E4 传 `true`，**不是新增** | §3.2.2 |
| **P2-4** 写点全集复核 | 转为 change.md 的前置动作（§7 的 S3a-1/S3a-5/S3a-6 各标「先 rg 复核写点全集」） | §7 |

---

## 1. 目标

- **S2（原则② 信号消除）**：删 `lastClosure*` 6 个跨函数信号成员，闭包属性改由**顶层表达式出参**传递。
- **S3（原则① 状态外置）**：15 个上下文族成员搬进 `FunctionGenContext`，最终**全参数传递**（终态 A：成员 / `ctx()` / 栈 / Guard 全消失）。

**不在范围**：§9 的 S5–S9、S4 判据单点化、任何语义变更、修任何已知缺陷。

---

## 2. 现状（已验证）

### 2.1 S1 基线

`CodeGen.h` **1927 行**；`class CodeGenerator :180`；`private:` 仅 `:396`；`FunctionBodyCtx :404`（5 字段）；
`FunctionCtxGuard :1808`（构造 `:1810`）；类结束 `:1901`；`IterVarGuard :1906`（类外）。

四入口已接入 Guard：`DeclFun.cpp:78-90`（genFunDecl）/`:747-750`（genMethodDecl）/`:942-943`（genConstructor，空 ctx）
/`DeclGen.cpp:352-355`（接口默认方法）。

**定性**：`FunctionBodyCtx` 5 字段 ⊂ Guard 的 18 个成员 ⇒ 状态仍在成员里，S1 是止血。

### 2.2 S2 现状

| 事实 | 证据 |
|---|---|
| `lastClosure*` 6 个 | `CodeGen.h:1224/1230/1245/1246/1285/1286`；Guard 三清单 `:1824-1829`/`:1844-1849`/`:1866-1871` |
| 三生成器返回 `std::string`，**各 1 调用点** | `genFunExpr` ← `ExprGen.cpp:301`；`genFunExprCallableObj` ← `ExprClosure.cpp:664`；`genGcUClosure` ← `ExprClosure.cpp:679` |
| 回填 3 文件 10 行 | `ExprClosureCallableObj.cpp:494-497`、`ExprClosureOldPath.cpp:522-525`、`ExprClosureArgs.cpp:401-402` |
| 消费 **5 段** | ①`:429-438`（清）②`:661-680` ③`:731-751` ④`:759-762` ⑤`genConstStmt :1011-1017` |
| 唯一清除点 | `StmtLet.cpp:911-912`（仅 GcU） |

**实证危害**（`StmtLet.cpp:672-679` 自述）：`let r1 = b.useCb(5)` 的内含闭包把「最近一次闭包生成」信号回填并残留到外层 let ⇒ 把 `int` 误定型为 `__GcUClosure_N*`。缓解只是 `dynamic_cast<FunExpr>` 守卫（`:665-667`）。

### 2.3 S3 现状（16 个成员）

| 成员 | 声明 | 命中 | 文件 | 在 Guard |
|---|---|---:|---:|---|
| `currentTParams_` | `:1644` | 45 | 13 | 否 |
| `currentReturnCppType_` | `:1657` | 34 | 6 | 是 |
| `currentReceiverName_` | `:1297` | 32 | 11 | 否 |
| `currentFunctionIsCoroutine_` | `:1602` | 29 | 3 | 是 |
| `currentMethodThisHandle_` | `:1419` | 29 | 7 | 否 |
| `currentReceiverCppType_` | `:1301` | 26 | 9 | 否 |
| `insideSyncBlock_` | `:1445` | 25 | 5 | 是 |
| `currentReturnElem_` | `:1687` | 23 | 8 | 是 |
| `insideSpawn_` | `:1422` | 19 | 3 | 是（**零读点**） |
| `currentCoroTaskRetCpp_` | `:1674` | 15 | 4 | 是 |
| `currentReturnVariantCppTypes_` | `:1678` | 14 | 4 | 是 |
| `futureVars_` | `:1457` | 14 | 5 | 是 |
| `inSyncThreadBlock_` | `:1429` | 12 | 4 | 是 |
| `currentReturnHasNoneVariant_` | `:1683` | 11 | 4 | 是 |
| `futureAliasOf_` | `:1460` | 10 | 3 | 是 |
| `suppressSyncDriveCoroCall_` | `:1426` | 8 | 3 | 是 |

**改动面（调用点口径）**：`genExpr` **128**、`genBlock` **25**、`genStmt` **6**
（`rg -o` 全仓 = 130/27/8，各减声明+定义；复现：`rg -o 'genExpr\(' src | wc -l`）。

**结构事实**：
1. `currentReceiver*` / `currentMethodThisHandle_` / `currentTParams_` **不在 Guard 里** ⇒ 跨函数泄漏仍存。
2. `insideSpawn_` **零读点**（19 = 1 声明 + 12 写 + 3 Guard + 3 注释）。
3. **嵌套来自闭包生成**（`ExprClosureCallableObj.cpp:340` / `ExprClosureOldPath.cpp:323` 内调 `genStmt` → `ExprGen.cpp:301`）；
   `genFunDecl`/`genMethodDecl` **不递归**（`CodeGen.cpp:1065/1099`）。
4. **闭包专属族不在 16 族内**：`currentClosureThisHandle_`（13 写）/ `currentClosureCaptures_` / `currentClosureSlotTypes_`
   跨 7 文件、自带 save/restore ⇒ **本 plan 不动**（§3.2.2.3）。

---

## 3. 提议变更

### 3.1 S2：闭包信号 → 顶层表达式出参

#### 3.1.1 `ClosureProps`（`CodeGen.h`，紧随 `FunctionBodyCtx` 之后）

```cpp
    // feature-15 S2：闭包生成点的属性包 —— 随顶层表达式返回，不再落成员。
    // 只有「本表达式本身是闭包字面量」时才填充；内含闭包不会污染外层。
    struct ClosureProps {
        bool        isCoro = false;
        bool        isCoroTask = false;
        bool        isGcU = false;
        std::string gcUBase;
        bool        cppBaseIsCoro = false;
        std::string cppBase;
    };
```

#### 3.1.2 `genExpr` 加出参（默认 `nullptr` ⇒ 128 调用点零改动）

- 声明 `CodeGen.h:829` → `std::string genExpr(const ASTNode& expr, bool isCoroutine, ClosureProps* outClosure = nullptr);`
- 定义 `ExprGen.cpp:222` 同步。
- 唯一填充点 `ExprGen.cpp:300-301`：
  ```cpp
      if (auto* e = dynamic_cast<const FunExpr*>(&expr)) {
          ClosureExprResult r = genFunExpr(*e, isCoroutine);
          if (outClosure) *outClosure = r.props;
          return r.code;
      }
  ```
- **递归调用一律不传** `outClosure`。

#### 3.1.3 `genFunExpr` 返回 `ClosureExprResult`

- `struct ClosureExprResult { std::string code; ClosureProps props; };`
  **位置约束**：定义在 `ClosureProps` 之后、`genFunExpr` 声明（`CodeGen.h:965`）之前。
- 声明 `:965` 定义 `ExprClosure.cpp:540`；三路分派填 props：

| 路径 | 调用点 | props |
|---|---|---|
| CallableObj | `ExprClosure.cpp:664` | `isCoro=false; isCoroTask=closureIsCoro; cppBase=base; cppBaseIsCoro=closureIsCoro` |
| GcU | `ExprClosure.cpp:679` | `isCoro=false; isCoroTask=closureIsCoro; isGcU=true; gcUBase=instType` |
| 其它 | `ExprClosureArgs.cpp` | `cppBase=base; cppBaseIsCoro=false` |

- 删三处成员回填（10 行）。

#### 3.1.4 `genLetStmt` / `genConstStmt` 5 段消费改读 `cp`

`ClosureProps cp; std::string init = genExpr(*decl.initializer, isCoroutine, &cp);`

| 原位置 | 原读 | 改为 |
|---|---|---|
| `:429-438` | `lastClosureIsCoro_` / `IsCoroTask_` | `cp.isCoro` / `cp.isCoroTask` |
| `:665-669` | `IsGcU_` / `GcUBase_` | `cp.isGcU` / `cp.gcUBase` |
| `:733` | `!lastClosureIsCoro_` | `!cp.isCoro` |
| `:738-744` | `IsGcU/GcUBase` + `CppBase*` | `cp.isGcU/gcUBase` + `cp.cppBaseIsCoro/cppBase` |
| `:759-762` | `CppBase*` | `cp.cppBaseIsCoro/cppBase` |
| `:1011-1017` | 同上 | 同上 |

- 删 `:911-912` 清除；**保留** `:665-667` 的 FunExpr 守卫（冗余但无害）。

#### 3.1.5 删成员与 Guard 项

删 6 成员 + Guard 6 三元组（18 行）+ 6 私有字段 + `DeclFun.cpp:268` / `CodeGen.cpp:709-710` 的清除回写。

---

### 3.2 S3

#### 3.2.1 `FunctionGenContext` 定义

> 措辞固定（审查 P2-2）：**顶层 11 字段、语义 16**（`ret` 内 5）+ `FunctionBodyCtx` 原有 5 语义项。

```cpp
    struct ReturnGenCtx {                       // 「会切换」的返回上下文（闭包生成时整体换掉）
        std::string              cppType;
        std::vector<std::string> variantCppTypes;
        bool                     hasNoneVariant = false;
        std::string              elem;
        std::string              coroTaskRetCpp;
    };
    struct FunctionGenContext {
        bool isCoroutine = false;               // ① 协程身份
        ReturnGenCtx ret;                       // ② 返回上下文（1 个字段，含 5 项）
        std::set<std::string>              futureVars;      // ③
        std::map<std::string, std::string> futureAliasOf;   // ③
        std::string receiverName;               // ④
        std::string receiverCppType;            // ④
        std::string methodThisHandle;           // ④
        std::vector<std::string> tParams;       // ⑤
        bool suppressSyncDriveCoroCall = false; // ⑥
        bool inSyncThreadBlock = false;         // ⑥
        bool insideSyncBlock = false;           // ⑥
        // ⚠️ 无 parent 字段（审查 P0-1：不做子帧对象）
    };
```

#### 3.2.2 S3a-0：双轨 Guard（P0-1）与改名清单（P1-2 / P1-3）

> **红线**：S3a-0 **不得删除**任何成员的 save/set/restore —— S1 之后这些成员的值就是 Guard 构造时设的，
> 删了 H1/H2/H6/H7 立即回归（一审 P0-1 已定论）。

```cpp
    class FunctionCtxGuard {
    public:
        // 非 const（审查 P1-2）：ctxStack_ 存非 const 指针，且 S3a-4 需要 ctx().futureVars.insert(...)
        FunctionCtxGuard(CodeGenerator& cg, FunctionGenContext& ctx) : cg_(cg) {
            /* ── 轨 1（保留 S1 原逻辑）：保存 18 个成员 → 建立本次值 ── */
            /*   ⚠️ 转 change.md 时必须给 18 成员三清单全量（审查 P2-1），
                 不得沿用“原 :1810-1849 全部保留”这类省略。 */
            ...
            /* ── 轨 2（新增）：压栈 ── */
            cg_.ctxStack_.push_back(&ctx);
        }
        ~FunctionCtxGuard() {
            cg_.ctxStack_.pop_back();
            /* 轨 1：恢复 18 个成员（全量，同 change.md） */
            ...
        }
    private:
        CodeGenerator& cg_;
        ... 18 个 old* 字段 ...
    };
```

ctx 访问器（P1-2）：
```cpp
    std::vector<FunctionGenContext*> ctxStack_;
    FunctionGenContext&       ctx()       { return *ctxStack_.back(); }
    const FunctionGenContext& ctx() const { return *ctxStack_.back(); }
    FunctionGenContext*       ctxOrNull() { return ctxStack_.empty() ? nullptr : ctxStack_.back(); }
```

##### 3.2.2.0 S3a-0 的**完整改名清单**（审查 P1-3）

| # | 位置 | 动作 |
|---|---|---|
| 1 | `CodeGen.h:404` `struct FunctionBodyCtx` | 改名为 `FunctionGenContext` 并按 §3.2.1 定义 |
| 2 | `CodeGen.h:419-420` `fillReturnCtx` 声明 | 第 3 参 `FunctionBodyCtx&` → `FunctionGenContext&`；**第 4 参 `bool allowAstFallback = false` 已存在（P2-3），不是新增** |
| 3 | `DeclFun.cpp:326-327` `fillReturnCtx` 定义 | 同上改参 |
| 4 | `DeclFun.cpp:328-331/347/349/369/371` | **内部字段**：`out.returnCppType`→`out.ret.cppType`、`out.returnVariantCppTypes`→`out.ret.variantCppTypes`、`out.returnHasNoneVariant`→`out.ret.hasNoneVariant`、`out.returnElem`→`out.ret.elem`（`coroTaskRetCpp` 无对应，S3a-1 才收编） |
| 5 | `CodeGen.h:772` `funSignature` 声明 | `FunctionBodyCtx& outCtx` → `FunctionGenContext&` |
| 6 | `DeclFun.cpp:375` `funSignature` 定义 | 同上 |
| 7 | `CodeGen.h:1810` Guard 构造 | 参数改 `FunctionGenContext&`（非 const）+ 加 push/pop |
| 8 | `DeclFun.cpp:78`（`fctx`）、`:747`（`mctx`）、`:942`（`cctx`）、`DeclGen.cpp:352`（`ich`） | 局部变量类型改 `FunctionGenContext` |
| 9 | 3 个调用点 `DeclFun.cpp:412/:748`、`DeclGen.cpp:354` | 实参类型随声明自动匹配（无需改文本） |

##### 3.2.2.1 闭包生成期对 ctx 的**就地修改**规则（P0-1 模型 2，P1-1 的字段依据）

> **统一模型**：**不创建子帧、不压子栈**。`ctx()` 永远返回当前入口的完整 `FunctionGenContext&`。
> 闭包生成器只做「**就地快照 → 改写 → 恢复**」，且**只快照现有代码本来就 save/restore 的字段**。
> 未列出的字段天然就是父 ctx 的字段（无需任何转发机制）。

| 字段 | 现有行为（行号） | 就地规则 |
|---|---|---|
| `ret.elem` | `CallableObj:291→308→479`；`OldPath:277→288→441` | 快照 → 设为 `optionalElemOf(e.returnType.get())` → 恢复 |
| `ret.cppType` | `:292→309→480`；`OldPath:278→289-291→442`（含 `decltype(auto)`→空） | 快照 → 设为闭包返回串 → 恢复 |
| `ret.variantCppTypes` | `:293→304→481`；`OldPath:279→286→443` | 快照(move) → clear → 恢复 |
| `ret.hasNoneVariant` | `:294→305→482`；`OldPath:280→287→444` | 快照 → false → 恢复 |
| `ret.coroTaskRetCpp` | `:295→303→483`；`OldPath:281→285→445`（**协程保留父值、非协程清空**） | 快照 → 非协程 clear、协程不动 → 恢复 |
| `tParams` | **仅 `OldPath:284→294→448`** | 快照 → 追加 `ownGenerics` → 恢复（CallableObj 不切换） |
| `isCoroutine` | **不** save/restore（`rg` 在 `ExprClosure*` 零命中） | **不动**（继承父值；既有不对称，见 R10） |
| `futureVars` / `futureAliasOf` | **不** save/restore | **不动**（闭包体 insert 直接落父 ctx —— 与现状等价） |
| `receiverName`/`receiverCppType`/`methodThisHandle` | **不** save/restore | **不动** |
| 3 个控制标志 | **不** save/restore | **不动** |

> **为什么这样是自洽的**：闭包生成器现有的 save 列表（`CallableObj:283-299` / `OldPath:267-284`）里，
> 属于本 plan 16 族的只有 `ret` 的 5 项 + `tParams`（仅 OldPath）。其余 10 个族字段本来就**不切换**，
> 所以「就地修改父 ctx」与现状**逐字等价**，且不需要任何 parent/转发机制 —— 这正是审查推荐的模型 2。

##### 3.2.2.2 `makeClosureReturnCtx` 实现（审查 P1-5）

```cpp
    // 复刻 CallableObj:303-309 / OldPath:285-291 的 5 个散装赋值。
    // parent 用于 coroTaskRetCpp 的「协程保留父值」语义。
    [[nodiscard]] ReturnGenCtx makeClosureReturnCtx(const FunExpr& e,
                                                    const std::string& retCppType,
                                                    bool closureIsCoro,
                                                    const ReturnGenCtx& parent) const {
        ReturnGenCtx r;
        r.elem = optionalElemOf(e.returnType.get());          // :308 / :288
        r.variantCppTypes.clear();                            // :304 / :306? → :286
        r.hasNoneVariant = false;                             // :305 / :287
        r.cppType = (retCppType == "void" || retCppType == "decltype(auto)")
                        ? std::string() : retCppType;         // :309 / :289-291
        r.coroTaskRetCpp = closureIsCoro ? parent.coroTaskRetCpp
                                         : std::string();     // :303 / :285
        return r;
    }
```

调用点（就地快照）：
```cpp
    auto savedRet = ctx().ret;                               // 1 次整体拷贝（替代 5 个变量）
    ctx().ret = makeClosureReturnCtx(e, retCpp, closureIsCoro, savedRet);
    /* OldPath 另加：auto savedT = ctx().tParams; for (auto& g : ownGenerics) ctx().tParams.push_back(g); */
    ... 生成闭包体 ...
    ctx().ret = std::move(savedRet);
    /* OldPath：ctx().tParams = std::move(savedT); */
```

##### 3.2.2.3 闭包专属族的边界（不动）

`currentClosureThisHandle_`（13 写）/ `currentClosureCaptures_` / `currentClosureSlotTypes_`
属「闭包上下文」，自带 save/restore 且不在 16 族 ⇒ **S3 不改**；若要收编另立 S3.5。

#### 3.2.3 写点总表（P1-4；含审查未列的两处）

> 删成员时漏改写点 ⇒ 读到空串。以下为 `rg -n '<成员>\s*=[^=]' src/CodeGen` 实测（2026-12-06）。

**返回族（P1-4 补）**：

| 写点 | 内容 |
|---|---|
| `DeclFun.cpp:328-331/347/349/369/371` | `fillReturnCtx` 内部赋值 |
| `CodeGen.h:1837-1841` / `:1859-1863` | Guard 构造赋值 / 析构恢复 |
| `DeclFun.cpp:272` / `:877` | `currentReturnElem_.clear()`（函数/方法末尾隔离） |
| `ExprClosureCallableObj.cpp:305/308/309` + `:479-482` | 闭包 set / restore |
| `ExprClosureOldPath.cpp:287-291` + `:441-444` | 同上 |
| **`ExprAccess.cpp:618/623`** | **临时注入 `currentReturnElem_` 再恢复**（审查未列） |
| **`ExprBinary.cpp:106/110`** | **同上**（审查未列） |

**其它族**：

| 成员 | 写点 |
|---|---|
| `currentReceiverName_` | `DeclFun.cpp:813`、`DeclGen.cpp:342/363` |
| `currentReceiverCppType_` | `DeclFun.cpp:799`、`DeclGen.cpp:343/364` |
| `currentMethodThisHandle_` | `DeclFun.cpp:818`、`DeclGen.cpp:344/365`、`StmtSync.cpp:306/490`、`StmtSpawn.cpp:157/311/455/737` |
| `currentTParams_` | `DeclFun.cpp:65/626/888`、`ExprClosureOldPath.cpp:448` |
| `currentCoroTaskRetCpp_` | `ExprClosureCallableObj.cpp:126/303/483`、`ExprClosureOldPath.cpp:229/285/445`、Guard `:1838/:1860` |
| `futureVars_` | `CodeGen.cpp:40/47-49`、Guard `:1842/:1864` |
| `futureAliasOf_` | `CodeGen.cpp:47-49`、`StmtLet.cpp:538`、Guard `:1843/:1865` |
| `insideSyncBlock_` | `StmtSync.cpp:88/330`、`StmtSpawn.cpp:105/283`、Guard `:1836/:1858` |
| `inSyncThreadBlock_` | `StmtSync.cpp:188`、Guard `:1835/:1857` |
| `suppressSyncDriveCoroCall_` | `StmtSpawn.cpp:446`、Guard `:1834/:1856` |

> **每迁一域，`rg -n '<成员>' src/CodeGen` 必须只剩 `ctx().<成员>` 形态**（零裸成员名）。
> 转 change.md 时对每张表再跑一次 `rg` 复核全集（P2-4）。

#### 3.2.4 S3b：全参数化（终态 A）

##### 3.2.4.1 签名与**过渡默认值**（P1-1）

现有：`genExpr`（`CodeGen.h:829`）/ `genStmt`（`:797`）/ `genBlock`（`:785-786`，`opensScope = false`）。

**过渡期签名（S3b-1..3 用）**：
```cpp
    std::string genExpr(const ASTNode& expr, bool isCoroutine,
                        FunctionGenContext* ctxPtr = nullptr,          // nullptr ⇒ 栈顶
                        ClosureProps* outClosure = nullptr);
    // 体内：FunctionGenContext& c = ctxPtr ? *ctxPtr : *ctxStack_.back();
```
> 为什么用**指针**而不是 `FunctionGenContext& ctx = ctxRef()`：C++ 默认实参表达式在调用点求值，
> **不能访问 `this`**，所以不能在默认值里调 `ctxStack_.back()`。

**终态签名（S3b-4 起）**：
```cpp
    std::string genExpr(const ASTNode& expr, bool isCoroutine,
                        FunctionGenContext& ctx, ClosureProps* outClosure = nullptr);
    void genStmt(std::ostream& cpp, const Stmt& stmt, bool isCoroutine,
                 FunctionGenContext& ctx);
    void genBlock(std::ostream& cpp, const BlockStmt& block, bool isCoroutine,
                  FunctionGenContext& ctx, bool opensScope = false);
```
`genStmt`（6 调用点）/ `genBlock`（25 调用点）**同批全改**（数量小，无需过渡）。

##### 3.2.4.2 四入口最终形态（P1-4）

```
E1 genFunDecl（DeclFun.cpp:78-90）
    FunctionGenContext fctx;
    const std::string sig = funSignature(decl, tparams, fctx);
    ...
    genBlock(out, *decl.body, isCoro, fctx);
    // 无 Guard

E2 genMethodDecl（:747-750）
    FunctionGenContext mctx;
    fillReturnCtx(decl.returnType.get(), retType, mctx);
    mctx.isCoroutine = isCoro;
    mctx.receiverName = ...; mctx.receiverCppType = ...; mctx.methodThisHandle = ...;
    genBlock(out, *decl.body, isCoro, mctx);

E3 genConstructor（:942-943）
    FunctionGenContext cctx;                 // isCoroutine=false，返回上下文全空
    genBlock(out, *decl.body, false, cctx);

E4 接口默认方法（DeclGen.cpp:352-355）
    FunctionGenContext ich;
    ich.isCoroutine = ifaceCoro;
    fillReturnCtx(m.returnType.get(), retType, ich, /*allowAstFallback=*/true);
    for (const auto& p : m.params) registerParamTracking(p);
    genBlock(h, *m.defaultBody, ifaceCoro, ich);

E5 闭包生成器（就地快照，§3.2.2.2）
    auto savedRet = ctx().ret;
    ctx().ret = makeClosureReturnCtx(e, retCpp, closureIsCoro, savedRet);
    genBlock(..., ctx());
    ctx().ret = std::move(savedRet);
```

> `bool isCoroutine` 形参与 `ctx.isCoroutine` 语义不同（前者=本次生成按协程处理，后者=函数身份），
> **本 plan 不合并**，避免语义漂移。

##### 3.2.4.3 迁移策略（逐函数，全程可编译）

1. 从叶子函数开始（`genIndexExpr` / `genAssignExpr` / `genErrorPropagation` / `genPipeExpr` / `genConditionalExpr`）加 `ctxPtr` 实参，体内 `ctx().` → `c.`；
2. 逐层上推，调用者传收到的 `ctx`（指针）；
3. 期间 `ctx()` 仍存在，只作未迁移函数的过渡通道；每迁完一个函数，`rg 'ctx\(\)' <file>` 归零；
4. 全部迁完 ⇒ 删 `ctx()` / `ctxStack_` / `FunctionCtxGuard`，签名切终态（§3.2.4.1）。

#### 3.2.5 分域推进顺序

| 步 | 域 | 成员 | 备注 |
|---|---|---|---|
| S3-0 | 死成员 | `insideSpawn_` | 零读点 |
| S3a-1 | 返回族 | 5 个返回成员 → `ctx().ret` | 写点含 `ExprAccess:618/623`、`ExprBinary:106/110`；闭包快照改写 |
| S3a-2 | 协程身份 | `currentFunctionIsCoroutine_` | 读点集中 `StmtLet` |
| S3a-3 | 控制标志 | 3 个 | 注意 `ExprCall.cpp:495` 间接读（经 `isDeferredCoroutineCall`） |
| S3a-4 | future | 2 个 | 集中在 `CodeGen.cpp` |
| S3a-5 | receiver 族 | 3 个 | 写点 9 处；先判定 StmtSpawn/StmtSync 的 6 处是否属**块级**（属块级则改局部变量，不进 ctx） |
| S3a-6 | tparams | `currentTParams_` | 最大头；先例 `funSignature(decl, tparams, outCtx)` |

---

## 4. 影响分析

| 组件 | 影响 |
|---|---|
| `CodeGenerator` 数据成员 | 删 **22 个**（S2 6 + S3 15 + `insideSpawn_` 1）；S3a 临时加 `ctxStack_`（S3b 删） |
| `FunctionCtxGuard` | S3a 双轨（18 三元组 + push/pop）；逐域瘦身；S3b 删 |
| `FunctionBodyCtx` → `FunctionGenContext` | 5 语义项 → **顶层 11 / 语义 16**；`fillReturnCtx` 声明/定义/3 调用点/内部字段；`funSignature` 声明+定义 |
| `genExpr`/`genFunExpr`/`genBlock`/`genStmt` | ⚠️ BREAKING（内部）：`genFunExpr` 改返回；`genExpr` 加指针默认参；终态加 `ctx` |
| 闭包生成器 | 10 行回填删除；5 个散装 save/restore → 1 次 `ret` 快照 + 可选 `tParams` |
| `StmtLet.cpp` | 5 段改读 `cp`；删 12 个「读后不清」点 |
| 产物 | **逐字不变**（S2-2 除外） |

---

## 5. 边界条件

| 边界 | 现状 | 计划 | 测试 |
|---|---|---|---|
| 空函数体/无 return | `ret` 保持入口值 | 不变 | md5 + 回归 |
| 无 return 的 `-> T` | 已有 non-void 保护 | 不动 | `used/1..6` |
| **let init 内含闭包** | 信号残留 + FunExpr 守卫 | 顶层出参 ⇒ 机制性消除 | `S2.NestedClosureInInitDoesNotPollute` |
| 同一 let 多次读信号 | 12 个读后不清 | 5 段读同一 `cp` | 单测 + md5 |
| 闭包体内嵌套生成 | 散装 save/restore | 就地快照（§3.2.2.1） | closure 单测 + md5 |
| Guard 嵌套 | 不发生 | 双轨 push/pop | 栈深断言（S3a 期） |
| 空栈 `ctx()` | 新增风险 | `#ifndef NDEBUG assert(!ctxStack_.empty())`（**`AURA_DEBUG` 全仓无定义**） | 单测 |
| 深嵌套闭包 | 标量 | 栈深 = 嵌套层数 | 5 层样本 |
| `currentReturnElem_` 多套清除 | Guard + 手写 clear + 闭包快照 + **ExprAccess/ExprBinary 临时注入** | 全收进 `ctx().ret.elem` | md5 |
| `insideSpawn_` | 零读点 | S3-0 删 | 编译 + md5 |
| `tParams` 泛型闭包 | 成员 + OldPath 快照 | S3a-6，子规则 §3.2.2.1 | md5 |
| `ExprCall:495` 间接读 | 经 `isDeferredCoroutineCall` | S3a-3 一并改 | `rg` 归零 |
| 外部依赖/网络/授权/资源 | **不适用**（编译器内部） | 不处理 | — |

---

## 6. 测试计划

### 6.1 新增单测（`test/codegen/test_codegen_f15_state_ctx.cpp`）

| 用例 | 断言 |
|---|---|
| `S2.NestedClosureInInitDoesNotPollute` | 产物 `int32_t`，无 `__GcUClosure_N*` |
| `S2.CoroClosureLetRooted` | `CallableObj<task<...>,...>*` |
| `S2.GcUClosureLetTyped` | `__GcUClosure_N*` 落在该 let |
| `S2.ConstClosureForm` | 与 let 同口径 |
| `S3a.ReturnCtxSurvivesNestedClosure` | 外层 return 形态正确 |
| `S3a.ReceiverCtxNotLeaked` | 下一函数无 `self`/`_self_root` 残留 |
| `S3a.FutureVarsPerFunction` | 函数 B 同名 let 不被当 future |
| `S3a.ClosureSharesParentFuture` | 闭包体 future 登记回流父帧 |
| `S3b.GenExprSignatureThreaded` | 三层嵌套闭包产物与参数化前逐字一致 |

### 6.2 回归与基线

| 项 | 判据 |
|---|---|
| `aura_tests` | 0 failed（**跑前必须 `cmake --build test/build`**） |
| 产物 md5 | `scripts/f15_md5_baseline.ps1` → **12/12 PASS**；基线 `scripts/_f15_md5/baseline.json` |
| 12 键 | `b2_io_closure` / `p7_q3_implicit` / `p7_s4_w16` / `p6_b2_multi` / `H1` / `H2` / `H3` / `H4` / `H5` / `H6` / `H7` / **`H10`** |
| `H10` 来历 | `scripts/_f15_hazards/H10_ctor_param_nonasync_io/repro.aura`：ctor 形参调**无 `_sync` 捷径**的 `io.file_exists`；判据「ctor 体内 `io->` 零命中 且 有 `io.file_exists(`」 |
| 判据脚本 | `scripts/_f15_hazards/verify.ps1` exit 0 |
| `example/used/1..6.aura` | 6/6 |
| `example/compile.cmd` + `test.exe` | rc=0；`test.aura` md5 `5f1760a5a360f4139d176434775abddd` |
| GC 压测 | `example/used/test_gc_mutex.aura` 等 |

### 6.3 风险区

`StmtLet` 5 段（S2 最高）⇒ 先补单测；`genReturnStmt` 8 分支（S3a-1）⇒ md5 + H6/H7；
`currentTParams_` 13 文件 ⇒ 每 3 文件跑一次 md5；`insideSyncBlock_` 间接读 ⇒ `rg` 归零。

---

## 7. 实施步骤

> 每步独立提交。**每步必跑**：`cmake --build build` → `cmake --build test/build` → `aura_tests` → md5 12/12 → `verify.ps1`。

| 步 | 动作 | 预期 | 回退 |
|---|---|---|---|
| **S2-1** | 加 `ClosureProps`/`ClosureExprResult`；`genExpr` 加出参；`genFunExpr` 改返回；三生成器**填 props 且保留成员回填**（双写） | 编译过；md5 12/12 | 删新增 |
| **S2-2** | `StmtLet` 5 段改读 `cp`（仍双写） | 编译过；**md5 可能漂移**（见 ⚠️）；`S2.*` 单测绿 | 恢复读成员 |
| **S2-3** | 删 6 成员 + Guard 6 三元组 + 回填 10 行 + `StmtLet:911-912` | `rg 'lastClosure' src/CodeGen` 零命中；md5 12/12 | 回 S2-1 后状态 |
| **S2-4** | 补 `S2.*` 单测 + 更新笔记 | 单测绿 | 删测试 |
| **S3-0** | 删 `insideSpawn_`（1 声明 + 12 写 + 3 Guard + 3 注释） | md5 12/12 | 恢复 19 行 |
| **S3a-0** | 按 §3.2.2.0 的 **9 项改名清单** + 加 `ctxStack_`/`ctx()`（双重载）+ **Guard 双轨**（非 const 参数） | 编译过；md5 12/12 | 删新增、恢复 `FunctionBodyCtx` |
| **S3a-1** | 返回族 → `ctx().ret`（写点含 `ExprAccess:618/623`、`ExprBinary:106/110`；闭包改 `makeClosureReturnCtx`）；**删 Guard 返回族三元组 + 成员** | `rg 'currentReturn' src/CodeGen` 仅剩 `ctx().ret.*`；md5 12/12 | 恢复成员与 Guard 三元组 |
| **S3a-2** | `currentFunctionIsCoroutine_` → `ctx().isCoroutine`；删三元组 + 成员 | md5 12/12 | 同上 |
| **S3a-3** | 3 控制标志 → ctx；删三元组 + 成员；改 `ExprCall.cpp:495` 间接读 | md5 12/12 | 同上 |
| **S3a-4** | future 2 个 → ctx；删三元组 + 成员 | md5 12/12 | 同上 |
| **S3a-5** | receiver 3 个 → ctx（写点 9 处；先判定块级归属）；删成员 | md5 12/12 | 同上 |
| **S3a-6** | `currentTParams_` → `ctx().tParams`（写点 4 处）；删成员 | md5 12/12 | 同上 |
| **S3b-1** | 叶子函数加 `ctxPtr` 实参，体内 `ctx().` → `c.` | 编译过；md5 12/12 | 该文件恢复 `ctx()` |
| **S3b-2** | `genReturnStmt` 链路（`StmtControl`）+ `ExprCall`/`ExprAccess` 间接读 | 编译过；md5 12/12 | 同上 |
| **S3b-3** | `genExpr` 128 调用点逐文件迁移 | 编译过；md5 12/12 | 同上 |
| **S3b-4** | `genStmt`（6）/ `genBlock`（25）同批改；`rg 'ctx\(\)'` 归零后删 `ctx()`/`ctxStack_`/`FunctionCtxGuard`；签名切终态；四入口改为 §3.2.4.2 | 编译过；零命中；md5 12/12 | 恢复访问器与 Guard |
| **S3b-5** | 全量复验 + 笔记 + `ARCHITECTURE.md` | 全绿 | 文档回退 |

> ⚠️ **S2-2 是唯一允许产物变化的步**：`genLetStmt` 现读「最近一次闭包生成」的成员信号，`cp` 读「本表达式本身」。
> 差异**正好**落在 `StmtLet.cpp:672-679` 的 bug 场景（`let r1 = b.useCb(5)` ⇒ 旧行为误定型 `__GcUClosure_N*`）。
> ⇒ DRIFT 必须逐个归因到该类；是 ⇒ 接受为预期修复并记入归因表；不是 ⇒ 立即回退。
> **不允许**把 `cp` 填充改成「模拟成员语义」。

---

## 8. 风险与缓解

| 编号 | 风险 | 缓解 |
|---|---|---|
| R1 | S2 漏消费形态 | 反向清点 `rg 'lastClosure'` 41 行逐个归属；S2-3 零命中即证明 |
| R2 | `cp` 与 init 非同一表达式 | `genExpr(init,...,&cp)` 与 `cp` 使用紧邻 |
| R3 | **双轨期间成员/ctx 不一致** | 双轨只保证「成员仍唯一读源」；ctx 在 S3a-0 无人读 ⇒ 无一致性问题；每域「改读点 + 删成员 + 删三元组」同批 |
| R4 | `ctxStack_` 深度不匹配 | RAII；`#ifndef NDEBUG assert`（`AURA_DEBUG` 无定义） |
| R5 | S3b 128 调用点批量漂移 | 每文件跑 md5；漂移回退该文件 |
| R6 | ~~parent 被正式逻辑依赖~~ | **P0-1 已消除（无子帧对象）** |
| R7 | 返回族多套清除机制去重后行为变 | S3a-1 只保留 `ctx().ret`；md5 硬判据 |
| R8 | 顺手修 bug 致归因困难 | 不修任何已知缺陷；发现即登记 |
| R9 | 工作量低估 | S3b 拆多提交；单文件 > 50 行即拆 |
| R10 | 闭包生成器不切换 `isCoroutine`（既有不对称） | S3a 保持等价（不切换），登记待议；修正留 S4 |
| R11 | `currentMethodThisHandle_` 的 6 处块级 save/restore | S3a-5 先判定块级；属块级则用局部变量，不进 ctx |
| R12 | `makeClosureReturnCtx` 的 `coroTaskRetCpp` 语义易错 | 实现已给全（协程继承父、非协程清空），配 `S2.CoroClosureLetRooted` 覆盖 |

---

## 9. 明确不做

- 不修 bug-117 或任何已知缺陷。
- 不做 S4 判据单点化 / §9 GC 根表化。
- 不引入状态机框架。
- 不改 Aura 语义。
- 不动闭包专属族（§3.2.2.3）。
- 不合并 `isCoroutine` 形参与 `ctx.isCoroutine`。

---

## 10. 验收清单

- [ ] `rg -n 'lastClosure' src/CodeGen` **零命中**
- [ ] `rg -n 'insideSpawn_' src/CodeGen` **零命中**
- [ ] `rg -n 'ctxStack_|ctx\(\)' src/CodeGen` **零命中**（终态 A）
- [ ] `rg -n 'currentTParams_|currentReceiverName_|currentReceiverCppType_|currentMethodThisHandle_|currentFunctionIsCoroutine_|currentReturn|futureVars_|futureAliasOf_|suppressSyncDriveCoroCall_|inSyncThreadBlock_|insideSyncBlock_' src/CodeGen` **零命中**
- [ ] 22 个状态成员全部从 `CodeGenerator` 消失；新增仅类型定义
- [ ] 产物 md5 **12/12 PASS**（每步）
- [ ] `aura_tests` 0 failed（+9 条后）
- [ ] `used/1..6.aura` 6/6；`compile.cmd` rc=0；`test.aura` md5 不变
- [ ] `feature-15` 笔记：S2/S3 勾选 + 每域回退点 + R10 记录

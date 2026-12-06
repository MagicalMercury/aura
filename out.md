# change.md 二审报告（v2）+ 图片问题研究

> 审查对象：`change.md` v2（修上轮 4 P0 + 6 P1 + 7 P2）
> 附加任务：研究图片提出的「`ExprClosureArgs.cpp:401-402` 删回填后 `cppBase` 由谁提供」。
> 裁决：**需修改（Changes Requested）——2 项 P1 + 4 项 P2**。上轮 4 P0 / 6 P1 / 7 P2 已基本闭合；图片问题的研究结论是「**它不是你担心的真实回填源，但暴露了配套漏项**」。

---

## 1. 图片问题研究：`ExprClosureArgs.cpp:401-402` 的 `cppBase` 由谁提供

### 1.1 写点全集（实测）

| 写点 | 位置 | 性质 |
| :-- | :-- | :-- |
| `lastClosureCppBase_ = base; lastClosureCppBaseIsCoro_ = false;` | `ExprClosureArgs.cpp:401-402`（`genCallableObjValueWrap` 末尾） | **图片所指的回填** |
| `lastClosureCppBase_ = base; lastClosureCppBaseIsCoro_ = closureIsCoro;` | `ExprClosureCallableObj.cpp:496-497`（`genFunExprCallableObj`） | 在 `genFunExpr` 三路内，S2 由 `ClosureProps` 覆盖 |
| `const std::string savedCppBase = lastClosureCppBase_; ...` / `lastClosureCppBase_ = savedCppBase;` | `CodeGen.cpp:660-661` / `:709-710`（`generate()` 的 thunk 物化循环） | **配套的 save/restore**（注释明说：`ExprClosureArgs.cpp:371-372` 无条件覆写、从不还原；消费点缺守卫 ⇒ 会污染后续 `let f = <fun 值>`） |
| Guard 的保存/清空/恢复 | `CodeGen.h:1828-1829/1848-1849/1870-1871` | S2 删除 |

### 1.2 消费段判定（`StmtLet.cpp`）

- `:731-751`：`initIsNewClosure || initIsRootedVarRef || initIsCallableObjFnCall || initIsFunFieldRead || initIsElementFunValue` 且 `!lastClosureIsCoro_` 且非未绑定泛型时定型：
  - `:738-742`：`lastClosureIsGcU_ && !GcUBase_.empty()` ⇒ `GcUBase_ + "*"`；
  - `:743-744`：**`initIsNewClosure && lastClosureCppBaseIsCoro_ && !CppBase_.empty()`** ⇒ `CppBase_ + "*"`；
  - `:745-750`：具体签名 ⇒ `mapSemType`；否则 `auto`。
- `:759-762`：**`lastClosureCppBaseIsCoro_ && !CppBase_.empty()` 且 init 是 `FuncSemType`** ⇒ `CppBase_ + "*"`。

**关键**：两处读 `cppBase` 的分支都以 `lastClosureCppBaseIsCoro_ == true` 为前置；而 `ExprClosureArgs.cpp:402` 写的是 **`lastClosureCppBaseIsCoro_ = false`** ⇒ 该路径写入的 `cppBase` **永远不会被上述两个分支读取**。

### 1.3 结论

1. **`ExprClosureArgs.cpp:401-402` 不是 StmtLet 消费段的真实 `cppBase` 来源**。它是 `genCallableObjValueWrap`（thunk 物化循环内部）的**无条件副作用**，写 `IsCoro=false` 只起「覆盖 stale 的协程标志」作用；`CodeGen.cpp:660-661/709-710` 的 save/restore 就是为了抑制这个副作用外溢。
2. **S2 删除这两行后，`cp` 的默认值（`isGcU=false`、`cppBaseIsCoro=false`、`cppBase=""`）与现状对 StmtLet 的语义等价**——消费段不会读 `cppBase`。
3. **但配套的 `CodeGen.cpp:660-661/709-710` 必须同批删除**：它们是 `lastClosureCppBase_`/`IsCoro` 的 save/restore；S2-3 删成员后这些行会编译失败。change v2 的 §5.3 只列了 `ExprClosureArgs.cpp:401-402`，**漏了这 4 行**。
4. **`genFnRefCallableObjValue`（`ExprClosureArgs.cpp:493`，`CodeGen.cpp:689` 调用）本来就不回填 `cppBase`**；它的消费（`initIsCallableObjFnCall`）在 S2 后走 `cp.cppBaseIsCoro=false` ⇒ `:745` 的 `mapSemType`/`:748` 的 `auto` 分支。这是既有行为（现状也可能吃到 stale 信号），S2 后变成确定行为，**需 md5 + `S2.*` 验证**（不是新缺陷，但属于行为收窄）。

### 1.4 修法（写进 change.md §5.3 与 S2-3）

```text
S2-3 同批删除：
  ① ExprClosureArgs.cpp:401-402（genCallableObjValueWrap 的回填）
  ② CodeGen.cpp:660-661（savedCppBase/savedCppBaseIsCoro）
  ③ CodeGen.cpp:709-710（restore）
  ④ ExprClosureCallableObj.cpp:496-497 / ExprClosureOldPath.cpp:522-525 的回填
  ⑤ Guard 的 6 组三元组 + 6 个成员
```

- `ClosureProps` **不需要**为 Args 路径补填（消费段不读）；若 S2-2 的 md5 出现漂移，再在 `CodeGen.cpp:684` 的调用点就地构造 `ClosureProps{cppBase=base, cppBaseIsCoro=false}`（该循环不经过 `genExpr`，无需传播 outClosure）。
- R13 可关闭；替换为「S2-3 删除清单补 CodeGen.cpp 4 行」的验收项（`rg 'lastClosureCppBase_' src/CodeGen` 零命中）。

---

## 2. 二审新问题

### P1-1 ❌ `CodeGen.cpp:660-661/709-710` 的 save/restore 未列入 S2 删除清单

见 §1.3/§1.4。v2 的 §5.3 只删 `ExprClosureArgs.cpp:401-402`；S2-3（§12）删成员后，`CodeGen.cpp:660-661` 的 `lastClosureCppBase_` 读写与 `:709-710` 的 restore 会编译失败（成员已删）。

**修法**：§5.3 与 §12 S2-3 明确列出这 4 行；验收加 `rg 'lastClosureCppBase_' src/CodeGen` 零命中。

### P1-2 ❌ §9.2 把 `genFunExprCallableObj`/`genGcUClosure` 改为返回 `ClosureExprResult`，但 §4.1 的适配没给

§9.2：

```cpp
ClosureExprResult genFunExprCallableObj(const ClosureGenSpec& spec, FunctionGenContext& ctx);
ClosureExprResult genGcUClosure(..., FunctionGenContext& ctx);
```

而现状这两个函数返回 `std::string`（`CodeGen.h:983` / `:1028`），S2 的 `genFunExpr`（§4.1）写的是：

```cpp
result.code = genFunExprCallableObj(spec);   // S2 时是 string
```

S3b 改成 `ClosureExprResult` 后，`genFunExpr` 必须改成 `auto r = ...; result.code = r.code; result.props = r.props;`，且 `genFunExpr` 自己的三路分派要重构。§9.2 没有给这段适配代码。

**修法**：在 §9.2 补 `genFunExpr` 的适配片段；或明确「S3b 只给三生成器加 ctx 参数、保持返回 `std::string`，返回类型改造留在 S2」（但 S2 的 props 填充需要三路返回值——§4.1 已把 props 在 `genFunExpr` 内填，不依赖生成器返回结构，故**更简单**：S3b 只加 ctx，不改返回类型）。推荐后者。

### P2-1 §0 与 §12 的 S2-1 章节号不一致

- §0（修订摘要）：S2-1 做「§1.1/1.5/1.6/**1.11** + §3 + §4 + §5」；
- §12（:712）：S2-1 做「§1.1 + §1.5 + §1.6 + **§1.7** + §2.6 + §3 + §4 + §5.1/5.2/5.3」。

实际 v2 的 §1.7 是「`genFunExprCallableObj`/`genGcUClosure` 声明」，§1.11 是「`makeClosureReturnCtx` 声明（S3a-1）」。S2-1 应包含 §1.7（声明改返回类型/签名）而非 §1.11；§0 的「1.11」应改「1.7」。**P2 文档笔误**。

### P2-2 §5.3 的「需在 S2-2 验证」应改为已定位结论

§5.3 仍写「删除后由谁提供 cppBase 需在 S2-2 验证；若发现是真实回填源，则改为写调用点 ClosureProps」——按 §1 的研究，**它不是真实回填源**；应改为「非消费源；配套删 CodeGen.cpp 4 行；md5 若漂移再补 props」。

### P2-3 `genFnRefCallableObjValue` 不填 `cppBase` 的行为收窄需单测

`CodeGen.cpp:689` 的 `genFnRefCallableObjValue` 路径（`initIsCallableObjFnCall`）现状可能依赖前一个信号的 stale 值；S2 后 `cp` 默认 false ⇒ 走 `mapSemType`/`auto`。需补一条 `S2.FnRefCallableObjLetTyped`（或纳入 `S2.*` 断言），确认产物不变。

---

## 3. 上轮问题闭合核对（v2）

| 上轮项 | v2 处置 | 复核 |
| :-- | :-- | :-: |
| P0-1 §5.4 依赖 S3a-0 | §1.11/§5.4 移到 S3a-1；S2-1 只做 S2 部分 | ✅（§12 的 S3a-1 行含 §1.11/§5.4） |
| P0-2 `cp` 作用域 | `ClosureProps cp;` 与 `std::string init;` 同处（`StmtLet.cpp:231/:931` 旁） | ✅（§2.6 的代码块 :361/:365） |
| P0-3 `makeClosureReturnCtx` const | §1.11/§5.4 去 const（v2 的 §1.11 需抽验） | ✅（§0 声明；§5.4 无 const） |
| P0-4 S3b 过渡签名 | outClosure 在前，S2 的 4 调用零改动 | ✅（§9.1 :618-624） |
| P1-1 块级 save/restore | §8.2/§8.3 给模板 | ✅（§0 声明；未逐行抽验） |
| P1-2 §7.2 receiver 提前 | 移到 S3a-5；S3a-0 只 §7.1 | ✅ |
| P1-3 tparams 顺序 | §8.6 上移局部 ctx 声明（三处） | ✅ |
| P1-4 E5/闭包签名 | §9.3 补三个生成器签名 | ✅（但返回类型改造适配见 P1-2） |
| P1-5 §1.9 含 insideSpawn_ | 改 17 项起点形态 | ✅（§0 声明；未逐行抽验） |
| P1-6 ctor cctx 二选一 | 写死「Guard 构造后赋值」 | ✅（§0 声明） |
| P2-1 §4.1 三路写全 | v2 §4.1 写全 | ✅ |
| P2-2 ctx() assert | §1.8 补 assert | ✅（§0 声明） |
| P2-3 OldPath:448 | 注明唯一恢复点 | ✅ |
| P2-4 DeclGen:363 | 统一为「S3a-5 随成员删除」 | ✅ |
| P2-5 optionalElementOf | 改 optionalElemOf | ✅ |
| P2-6 cp 未消费 | §2.6 注明 | ✅ |
| P2-7 949 归属 | 分属 genLetStmt/genConstStmt | ✅ |

---

## 4. 已确认正确（v2 亮点）

1. **`ClosureProps`/`ClosureExprResult` 的 S2 填充点**：`genExpr` 只在顶层 `FunExpr` 分支填 props（`ExprGen.cpp:300-301`），递归不传——与 plan 的「机制性消除污染」一致。
2. **`makeClosureReturnCtx` 的 5 值语义**：`elem/variantCppTypes/hasNoneVariant/cppType/coroTaskRetCpp` 与 `ExprClosureCallableObj.cpp:303-309` / `ExprClosureOldPath.cpp:285-291` 逐项对应（`void`/`decltype(auto)`→空、协程保留父 `coroTaskRetCpp`）。
3. **Guard 双轨（17 项 + push/pop）、`ctx()` 不建子帧**：与 S1 的 `CodeGen.h:1808-1897` 结构一致；非 const 参数 + `ctxStack_` 非 const 指针。
4. **`fillReturnCtx` 的 `out.ret.*` 改名**与 `allowAstFallback` 第 4 参（已有默认 false）一致；3 调用点正确。
5. **`StmtLet` 的 `cp` 同处声明**（`:231/:931` 旁）与 5 段消费映射正确；`dynamic_cast<FunExpr>` 守卫保留。
6. **S3b 过渡签名** `outClosure` 在前，S2 的 `genExpr(init, isCoro, &cp)` 零改动 ✓。
7. **`insideSpawn_` 19 行零读点、22 成员清单与行号**（`:1224-1687`）与实测一致。
8. **图片所指的 `cppBase` 问题**：已定位写点全集与消费段判定（见 §1），结论可执行。

---

## 5. 最终裁决

- [ ] 通过
- [x] 需修改（Changes Requested）
- [ ] 驳回

**最小修订集**：

1. 修 **P1-1**：§5.3/S2-3 补 `CodeGen.cpp:660-661/709-710` 的 save/restore 删除；验收加 `rg 'lastClosureCppBase_'` 零命中；
2. 修 **P1-2**：§9.2 的生成器返回类型改造补 `genFunExpr` 适配，或明确「S3b 只加 ctx、不改返回类型」；
3. P2-1/P2-2/P2-3 随 change 更新（章节号、§5.3 结论、FnRef 单测）。

修完 2 项 P1 后即可开始 S2-1；图片问题（R13）可关闭。

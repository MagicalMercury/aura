# change.md 再审报告（feature-15 / S1，v2）

> 对照：上轮 out.md（1 P0 + 2 P1 + 5 P2）；本轮复核修订并做二次源码验证。
> 裁决：**需修改（Changes Requested）——1 项 P1 + 3 项 P2**。上轮 1 P0 / 2 P1 / P2 已全部闭合；新问题集中在 E5 的 union 返回推导前提。

---

## 0. 上轮问题闭合核对（全部 ✅）

| 上轮项 | v2 处置 | 复核 |
| :-- | :-- | :-: |
| P0-1 `FunctionBodyCtx` 晚于 `funSignature` 声明 | 前移到 `:396` `private:` 区开头；Guard 留 `:1780` | ✅（`funSignature :748` 可见；`IterVarGuard :1786` 仍在类外） |
| P1-1 `genMethodDecl:586` 漏删 | §2.4 删除清单加入 `:586`；验收 grep 零命中 | ✅ |
| P1-2 分步顺序/回退 | 改回先 S1-2/S1-3（ctor/接口默认方法），S1-4/S1-5 整组回退 | ✅ |
| P2-1 grep 判据错 | 改「零命中」并补三类 `currentReturn*` | ✅ |
| P2-2 `isCoro` 死参 | `fillReturnCtx` 签名已删 `isCoro` | ✅ |
| P2-3 `:63-88` 旧上下文 | §2.3 注明无消费者、S1-4 复测 | ✅ |
| P2-4 E5 NoneType 差异 | §3 加 H8 用例 | ✅（编号见 P2-1） |
| P2-5 H1 脚本判据 | S1-0 先验红 | ✅ |

---

## 1. P1

### P1-1 ❌ E5 的接口默认方法「返回 union」推导依赖 `retType->inferredType`，而接口方法 AST 没有该填充

`fillReturnCtx`（§2.1）的 union 分支：

```cpp
if (retType && retType->inferredType) {
    if (auto* u = dynamic_cast<const UnionSemType*>(retType->inferredType)) { ... }
}
```

对 E1/E2（函数/方法）成立：`BodyChecker.cpp:141`/`:222` 会给 `decl.returnType->inferredType` 赋值。但 **E5 的 `m.returnType` 是 `InterfaceMethodSig`（AST，`Stmt.h:586-596`）**，Sema 的接口方法解析（`TypeResolver.cpp:547`）只有：

```cpp
sig.returnType = m.returnType ? resolveType(*m.returnType) : nullptr;
```

**没有** `const_cast<TypeExpr*>(m.returnType.get())->inferredType = ...`；`resolveType` 本身也不写 `inferredType`（`TypeResolution.cpp` 无该赋值）。⇒ `m.returnType->inferredType == nullptr`。

后果：

- **H6 复现件可修**（`int32_t run()` 的坏产物来自泄漏的 `currentReturnVariantCppTypes_`，Guard 清空后 `return <int>` 正确）；
- **H7 可修**（`optionalElemOf` 只从 AST `NamedType "Optional"` + `typeArgs` 提取，`TypeMap.cpp:328-334`，不依赖 `inferredType`）；
- **但「接口默认方法返回 union」的正例会失效**：`fillReturnCtx` 的 `returnVariantCppTypes` 为空 ⇒ `genReturnStmt` 不生成 `make_variant` 装箱 ⇒ 返回 union 的默认方法产坏 C++。这不是 H6 复现件覆盖的形态，属于本方案清空泄漏后**新暴露/新引入**的缺口（现状泄漏可能偶然装箱）。

**修法（二选一，写进 change.md）**：

1. `fillReturnCtx` 增加 **AST UnionType 分支**：`dynamic_cast<const UnionType*>(retType)`（`Type.h` 的 union 节点）遍历 `variants`（`TypeExpr*`），`mapType(*v)` 生成 C++ 类型；None 用 `NamedType "None"` 判定；`hasHeap` 用 `isGcPointerType(mapType(*v))` 或成员指针判定。这样 E5 不依赖 `inferredType`。
2. E5 改用 `InterfaceSemType::MethodSig::returnType`（`unique_ptr<SemType>`，由 `TypeResolver.cpp:547` 填充）构造 variant/none，而不是 `m.returnType`（AST）——需要从 `decl` 拿到接口的 `InterfaceSemType`（`MethodSig` 表），落点要写死。

并补一条「接口默认方法返回 `int|string` union」的正例测试（与 H8 的 `-> None` 并列）。

---

## 2. P2

1. **H8 编号冲突**：plan v2 的 H8 是 `currentCoroTaskRetCpp_` 理论项（R6）；change §3 把「接口默认方法 `-> None`」也叫 H8。建议改叫 H9（或 H6b），避免与 hazards 报告编号混读。
2. **S1-4 回退步骤需补「删除 fctx/Guard 行」**：§6 的回退①–③只写「改回 2 参 / 恢复成员赋值 / 恢复删除点」，但 S1-4 新增的 `FunctionBodyCtx fctx;` + `FunctionCtxGuard funcGuard` 三行也要删；否则回退后 Guard 仍在、`funSignature` 又恢复写成员 ⇒ 双源。
3. **`optionalElemOf` 的 AST 覆盖**：只认 `NamedType "Optional"`；若接口方法返回类型写别名（`type MaybePoint = Optional<Point>`）或 `Point|None` union，`returnElem` 为空（H7 的别名形态不覆盖）。建议补测试或注明边界。
4. **H1 脚本判据**（上轮 P2-5 未变）：「全文件不存在非 `task<` 函数体内的 `co_await`」需解析函数边界；S1-0 先验证对 4 个坏样本全红即可，实现方式可简化。

---

## 3. 已确认正确（v2 亮点）

1. **`FunctionBodyCtx` 前移 `:396`、Guard 留 `:1780`**：与 `funSignature :748`、`IterVarGuard :1786`（类外）的位置关系正确。
2. **`genMethodDecl :586` 删除**：与 `genFunDecl :63` 对称；`currentFunctionIsCoroutine_ =` 在 `DeclFun.cpp` 只剩 0 处（验收 grep 正确）。
3. **分步顺序**：先 S1-2（ctor，修 H1/H2）、S1-3（接口默认方法，修 H6/H7），S1-4/S1-5 为可选收敛；回退粒度已写。
4. **`fillReturnCtx` 非 const、带 `retCppType`、无 `isCoro` 死参**；`optionalElemOf` 非 const（`TypeMap.cpp:328`）可调。
5. **`genFunDecl :63-88` 旧上下文**已有源码证据（读点只在 `StmtLet/StmtSync/StmtSpawn`）并注明复测。
6. **E5 的 `m.returnType.get()`** 是 AST `unique_ptr<TypeExpr>`（`Stmt.h:594`），`.get()` 合法；`retType` 已做 NoneType→void（`:304`）。
7. **Guard 快照类型**与 `CodeGen.h` 实况逐一对齐；`currentCoroTaskRetCpp_` 只 clear/恢复、不来自 ctx。
8. **验收 grep** 已改零命中，三类 `currentReturn*` 覆盖完整。

---

## 4. 裁决

- [ ] 通过
- [x] 需修改（Changes Requested）
- [ ] 驳回

**最小修订集**：

1. 修 **P1-1**（`fillReturnCtx` 的 AST UnionType 分支，或 E5 改用 `MethodSig::returnType`），并补「接口默认方法返回 union」正例；
2. P2-1（H8 改名）、P2-2（回退补删 fctx/Guard）随手改；P2-3/P2-4 可随实施。

修完 P1-1 即可进入 S1-0/S1-1；S1-2/S1-3 本身不依赖该修订（H1/H2/H6/H7 复现件可先修）。

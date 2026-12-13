---
type: bug_report
module: src/Sema + src/CodeGen（Any 的 A1 特化）
sub_module: `-> Any` 函数的**返回位**特化缺失
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-H（归因由 Lead 纠正）
related_issues:
  - bug-172（同族，未修，本批不改）
tags:
  - sema
  - codegen
  - any
  - reflect
---

# [x] bug-173 —— `fun f() -> Any { return 5 }` 未做 A1 返回位特化

> **一句话摘要**：`../../plan/done/reflect-any-design.md` §2.1 明文规定「**返回位**：SemType 是
> `AnySemType` 且 inner 非空 ⇒ 直接用 `mapSemType(*inner)` 渲染，不生成 Any 包装」，
> 但实现只落了 `genLet` 与形参绑定两侧 ⇒ `fun f() -> Any { return 5 }` 生成
> `aura_rt::reflect::Any f()`，下游 `__adapt` 的 `static_cast<GcObject*>` 才炸。

## 1. 归因纠正（**必须记住**）

外审原文写的是「CodeGen 的 callable `__adapt` 把 `Any` 归进了『指针返回』分支」。
**这是下游症状，不是根因。** 按设计，`f` 本该是 `int32_t f()`，`Any` 值根本不该存在
⇒ `__adapt` 的 `static_cast` 只是「多出来一个 Any 值」的结果。

**本修复未改动 `__adapt` 相关代码一行**（`git diff` 自查见 §6）。

## 2. 根因分析

1. `src/Sema/Checker/StmtChecker.cpp:11` 的 `bindAnyInnerInto`（A1 的 inner 回填）
   只在 `checkLetDecl` / `checkConstDecl` 调用（:230 / :355）；
   `checkReturnStmt` 从不把 return 表达式的推断类型回填给「返回位的 Any」。
2. 于是 `FunDecl::returnType->inferredType` 的 `AnySemType::inner` 恒为空
   ⇒ `CodeGen` 的 `mapType(*decl.returnType)`（`DeclFun.cpp` 的 `funSignature`）
   走 `mapType` 的 NamedType 路径 ⇒ `aura_rt::reflect::Any`。
3. 返回值发射因此走 `StmtControl.cpp:202` 的 `ctx().ret.cppType == "aura_rt::reflect::Any"`
   分支 ⇒ `Any __ret = Any::of_int(typeInfoOf("int"), 5)` + `_rf_N.add(&__ret.v.p)`。

## 3. 修复方案

### 3.1 Sema：累积「所有 return 一致可推断」的 inner

- `src/Sema/SemAnalyzer.h`：新增函数级状态
  `std::unique_ptr<SemType> anyReturnInner_` + `bool anyReturnLocked_`，
  并在 `FnCtxGuard` 里保存/恢复（闭包体检查嵌套时不得污染外层累积）。
- `src/Sema/Checker/StmtFlow.cpp` `checkReturnStmt`：`currentReturnType_` 是
  `AnySemType` 且未锁定时，
  - 推断类型缺失 / 含 error 元素 / 含**裸泛型变量**（`containsUnboundGenericParam`，
    D1.1 铁律）⇒ 清空并锁定（动态 Any，A2）；
  - 已有 inner 但与本次不一致 ⇒ 清空并锁定（多分支类型不一致 ⇒ 退回动态 Any）；
  - 否则记下该推断类型。
- **关键设计约束**：只写独立成员 `anyReturnInner_`，**绝不动 `currentReturnType_`**。
  否则 `currentReturnType_` 带上 inner 后，同一函数里后面的 `return "s"` 会被
  `isAssignable` 按 A3「定型后不可换类型」误判为类型不匹配 ——
  而 `-> Any` 的本义是任意值都能返回，分支类型不同只意味着**退回动态 Any**。
- `src/Sema/Checker/BodyChecker.cpp` `checkFunBody` 末尾新增
  `applyAnyReturnInner(decl.returnType.get(), decl.name)`（必须早于 `FnCtxGuard` 析构）。

### 3.2 Sema：把 inner 同步到**符号表副本**

`StmtFlow.cpp` 的 `applyAnyReturnInner` 除补 `TypeExpr::inferredType` 的 inner 外，
还要同步 `symtab_.lookupGlobal(name)->type` 的 Any inner —— 因为调用点定型读的是
`DeclChecker.cpp:485` 造出的**独立副本**（`sym.type = resolveType(*f->returnType)`）。
不同步的实测后果：定义已是 `int32_t f()`，而 `let r = f()` 仍按 `Any` 定型 ⇒
`aura_rt::reflect::Any r = f();` ⇒ g++ `conversion from 'int32_t' to non-scalar type
'aura_rt::reflect::Any' requested`（这是本探针修完第一道错后暴露的第二道错）。

### 3.3 CodeGen：返回类型的唯一映射入口

- `src/CodeGen/TypeMap.cpp` 新增 `mapReturnTypeCpp(const TypeExpr*)`：
  `AnySemType` 且 `inner` 非空 ⇒ `mapSemType(*inner)`，否则 `mapType(*type)`。
  **只用于返回位**，不推广到 `mapType` 本体（形参 / let / 字段各有既定 A1 路径，
  一把梭会同时改掉它们的边界行为）。
- `src/CodeGen/DeclFun.cpp` `funSignature`（:397）改用该入口。

### 3.4 方法位**不做**（明确的边界，非遗漏）

`MethodDecl` 的符号表键与函数不同（receiver 区分同名方法），且声明侧
（`methodSignature` / 接口适配器 `genIfaceAdapter`）与定义侧必须同步特化，否则会造出
「定义 `int32_t get()`、调用点按 `Any` 定型」的坏 C++。本批只落地**顶层函数位**，
方法位保持动态 Any（与改造前逐字一致，无回归）。见 §7。

## 4. 实测复现矩阵

| 探针 | 修复前 | 修复后 |
| :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_h_any_return.aura` | g++ `invalid static_cast from 'Any' to 'GcObject*'` | 编过，输出 **`5`** |

产物形态变化（同一探针）：
```cpp
// 修前
aura_rt::reflect::Any f();
… aura_rt::reflect::Any __ret = aura_rt::reflect::Any::of_int(…, 5); …
// 修后
int32_t f() { … return 5; }
```
（调用点 `let r = f()` 仍按 `Any{int}` 定型，读 `r.as_int()` 走
 `ExprMethodCall.cpp:204-220` 的既有 A1 装箱通道 ⇒ `Any::of_int(typeInfoOf("int"), r).as_int()`。）

## 5. 回归验证清单

- [x] `ct_h_any_return` 输出 `5`
- [x] 产物 md5 **22/22**（**零漂移**：既有基线产物里没有「`-> Any` + 可推断」的函数）
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 `5f1760a5a360f4139d176434775abddd` 不变
- [x] 对照探针 `e4_main`→`7`、`e5_main`→`A(1)`、`t5_main`→`A(1)`、`ct_s_main`→`9`

## 6. 红线自查

```
git diff | grep __adapt     ⇒ 空（未改动 __adapt 一行）
```

## 7. 遗留 / 边界

1. **方法返回位**（`fun (self X) m() -> Any { return 5 }`）仍走动态 Any。要做需同时：
   - 方法符号表类型副本同步（键 = `Receiver.method` 形态）；
   - `methodSignature` / `genMethodDecl` / 接口适配器三处声明与定义同步；
   - 接口方法的 impl 一致性校验不能误报。
   这是一个独立的小方案，不适合塞进本批。
2. **闭包返回位**（`fun() -> Any { return 5 }`）同属 A1「返回位」，但闭包的返回类型会
   进入 `CallableObj<Ret(...)>` 的模板实参，特化会改变 `Callable` 擦除层的签名 ⇒
   需要与 feature-06 的擦除契约一起评估，本批未动。
3. `containsUnboundGenericParam` 是**字面判定**（裸泛型名即锁死）⇒
   `fun f<T>(x: T) -> Any { return x }` 保持动态 Any —— 与 D1.1 铁律一致。

---
**当前状态**：2026-12-13 已修复并验证

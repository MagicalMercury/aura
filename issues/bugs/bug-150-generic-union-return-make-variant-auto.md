---
type: bug_report
module: CodeGen（泛型函数返回 union 的装箱）
sub_module: `make_variant<auto, …>` 模板实参泄漏
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-12
discovered_by: Scheme B 批 1（`CallArg` 内联槽）的「不可内联类型仍走旧门」回退判据探针，顺带暴露
related_issues:
  - "[[bug-55-generic-list-array-auto-decl]]"
tags:
  - codegen
  - generics
  - union
  - bad-cpp
---

# [x] bug-150 —— 泛型函数返回 `T | None` 时装箱生成 `make_variant<auto, aura_rt::NoneType>`

> **一句话摘要**：泛型函数 `fun first<T>(x: T) -> T | None { return none() }` 的 `return` 装箱生成
> `aura_rt::make_variant<auto, aura_rt::NoneType>(1, &_bx0)` —— **`auto` 被当模板实参** ⇒
> g++ `error: parse error in template argument list`。

## 1. 调研背景与发现

- **发现时间**：2026-12-12
- **触发场景**：Scheme B 批 1（`CallArg` 内联槽，提交 `33815e6` 之后那一批）需要一条**回退判据**——
  证明「变体尺寸不可静态判定（含未绑定泛型 `T`）的纯值 union **仍走旧门**、不发 thunk、且**不生成坏 C++**」。
  探针 `scripts/_bug14x_probe/schemeb_generic_fallback.aura` 就是为此写的，结果它**自己**在 g++ 阶段失败。
- **影响范围**：
  - 泛型函数/方法**返回**含未绑定泛型变体的 union（`T | None`、`T | int` 等）⇒ 编译期坏 C++；
  - **不**影响非泛型形态（`int | None` 等，Scheme B 批 1 实测正常）；
  - **不**影响形参侧（形参 union 的装箱走另一条路径）。
- **与 bug-55 的关系**：**同族但不同生成点**。bug-55 是 **let 声明侧** `Array<auto>`；本缺陷是
  **return 的 union 装箱** `make_variant<auto, …>`。两者共同根因是「未绑定泛型被 `mapSemType` 映射成
  字面 `"auto"` 后直接进模板实参」，但修复点不同，不能靠一处改完。

## 2. 根因分析

### 2.1 实测产物（`scripts/_tmp/verify_bug150/g.cpp:10-19`）

```cpp
aura_rt::Variant<T, aura_rt::NoneType>* first(T x) {
  aura_rt::RootFrame _rf_0;
  ...
  aura_rt::FrameGuard _lsg_4(aura_rt::meta::symbolIndexAt(0u, 0u), 4u);
aura_rt::setFrameLine(5);
return [&]() -> auto {
    aura_rt::RootFrame::Scope _rfScope_iife_0(_rf_0);
    auto _bx0 = (aura_rt::None);
    return aura_rt::make_variant<auto, aura_rt::NoneType>(1, &_bx0);   // ← 第 17 行，g++ 报错点
  }();
}
```

注意**函数签名是对的**（`aura_rt::Variant<T, aura_rt::NoneType>*` —— 声明侧保留了泛型名 `T`），
坏的只有 `make_variant` 的**模板实参列表**。

### 2.2 关键链条

1. `inferredType` / 目标类型是 `UnionSemType{GenericSemType("T"), NoneSemType}`；
2. union 装箱点（`return` 语句的 union 装箱）对每个变体调用类型映射；
3. 对**未绑定** `GenericSemType("T")`，映射回退成字面 `"auto"`（与 bug-55 §2.2 同一映射函数）；
4. 于是生成 `make_variant<auto, …>` —— `auto` 不能作模板实参 ⇒ 解析失败。

> 注：本笔记不复述具体行号（发现时未逐行定位到装箱点函数）。**修复前第一步应 `grep`
> `make_variant<` 的生成点**（`ExprGen.cpp` / `UnionBoxing.cpp` 之一），确认它对「未绑定泛型变体」
> 是否已有 bug-55 式的回退分支。

## 3. 复现

```aura
// scripts/_bug14x_probe/schemeb_generic_fallback.aura（现存）
fun first<T>(x: T) -> T | None {
    return none()
}

fun main(io: Io) {
    io.println("fallback=ok")
}
```

```bash
./build/aurac.exe scripts/_bug14x_probe/schemeb_generic_fallback.aura --cpp out/g.cpp -o out/g.exe
# g++: out/g.cpp:17:21: error: parse error in template argument list [-Wtemplate-body]
```

**判据**：该探针的**产物**不含 `ofInline` / `inlineAs`（Scheme B 批 1 的特征）——
这已被 Lead 实测确认为 0 次 ⇒ **本缺陷与 Scheme B 批 1 无关**，是既有缺陷。

## 4. 修复方向（待评审）

- **方案 A（推荐，与 bug-55 同款）**：装箱点的变体类型映射对「未绑定泛型」走回退 ——
  产 `auto` 的 `decltype` 形态或直接用泛型名 `T`（`Variant<T, NoneType>` 的构造签名需要 `T` 可用）；
- **方案 B**：在 Sema 层拒绝「泛型函数返回含未绑定泛型的 union」，给明确诊断（低成本但限制语言能力）；
- **方案 C**：让 `make_variant` 对该形态改走 `Variant<T, …>` 的显式构造（需要模板实参可推断）。

⚠️ 无论哪个方案，**必须**验证 bug-55 的既有行为不回归（`repro29_list_T_elem_self` 等）。

## 5. 连带影响（需知悉）

本缺陷**阻塞了一条回退判据**：Scheme B 批 1 原本用
`schemeb_generic_fallback.aura` 直接证明「不可内联类型仍走旧门且不生成坏 C++」，
但该探针本身在 g++ 阶段失败 ⇒ 该判据只能退化为**间接证据**（产物不含 `ofInline`/`inlineAs`，
即 thunk 未发射）。本缺陷修复后应把该探针恢复为直接判据。

## 6. 待办

- [ ] 定位 union 装箱点的具体函数（`grep -n "make_variant<"`）
- [ ] 按 §4 方案修复（优先 A）
- [ ] 补单测：泛型函数返回 `T | None` 的产物不含 `auto` 模板实参
- [ ] 回归 bug-55 的全部探针
- [ ] 把 Scheme B 批 1 的回退判据恢复为直接判据

---

## 8. 修复记录（2026-12-12，批：遗留清理第 1 项）

### 8.1 根因确认（Lead 定位 + 本批复核）

- **坏的是模板实参列表，不是签名**：签名 `aura_rt::Variant<T, aura_rt::NoneType>* first(T x)`
  是**对的**（声明侧保留了泛型名），只有 `make_variant<…>` 的实参是 `auto`。
- **`auto` 的来源 = `mapSemType` 对未绑定泛型的统一回退**：
  `src/CodeGen/TypeMap.cpp` 的 `GenericSemType` 分支末尾 —— `resolvedName` 空（未实例化）、
  `defaultArgMaterializedTypes_` 未命中、`BuiltinRegistry` 未命中 ⇒ `return "auto";`。
- **为什么只影响返回值**：`make_variant` 的模板实参来自「变体 C++ 类型列表」，而该列表只在
  **union 装箱点**构造；形参侧的 union 不在这里装箱（走调用点物化，见 §8.4）。

### 8.2 装箱点与构造点

| 位置 | 角色 |
| :--- | :--- |
| `src/CodeGen/UnionBoxing.cpp` `genUnionBoxingImpl`（`make_variant<` + 变体列表展开） | **生成点**（本次未改：它只消费传进来的 `cppTypes`） |
| `src/CodeGen/DeclFun.cpp` `fillReturnCtx`（`:351-354` SemType 路径） | **构造点 ①**（`return` 语句的 union 装箱上下文） |
| `src/CodeGen/UnionBoxing.cpp` `genUnionBoxing`（`:121-124`） | **构造点 ②**（let / 实参场景的隐式装箱） |
| `src/CodeGen/DeclFun.cpp` `fillReturnCtx`（`:374-379` AST 回退路径） | 第三处构造点 —— **本来就没问题**：它用 `mapType(TypeExpr)`，而 `mapType` 对未知/泛型名走 `mapNamedType` 的「保守返回 `name`」⇒ 天然产出 `T`（只有 SemType 路径经 `mapSemType` 才会得 `auto`） |

### 8.3 修复（方案 A：未绑定泛型 ⇒ 用泛型名本身）

新增 `CodeGenerator::unionVariantCppType(const SemType&, const std::vector<std::string>* tParams)`
（`src/CodeGen/TypeMap.cpp`，声明在 `CodeGen.h`）：

```cpp
if (auto* gs = dynamic_cast<const GenericSemType*>(&v)) {
    if (gs->resolvedName.empty() && !gs->name.empty() && tParams
        && std::ranges::find(*tParams, gs->name) != tParams->end())
        return gs->name;         // 未绑定且在作用域内 ⇒ 用 `T`
}
return mapSemType(v);            // 其余一律保持既有映射（零行为变化）
```

调用点换成它（**只这两处**，都在「变体列表」位置）：`fillReturnCtx` 的 SemType 路径、`genUnionBoxing`。

**安全性依据**：同一 `tParams` 作用域下声明侧已成功产出 `aura_rt::Variant<T, aura_rt::NoneType>*`
（同一套映射）⇒ `T` 是合法标识符 ⇒ `make_variant<T, …>` 同样合法。实测 g++ 通过 ✓。

**边界（关键）**：只在 `tParams` **含该名**时回退。外层已实例化的泛型（`resolvedName` 非空，
或名字不在当前 tParams）保持 `mapSemType` 原行为 —— 由相邻单测
`CodeGen.GenericMethodOptionalBoxingUnion`（`make_variant<Point*, int32_t>`）守住。

### 8.4 同类生成点是否漏改（含 Lead 点名的 `ExprCall.cpp:151`）

- **`ExprCall.cpp` 的 `splitCppTemplateArgs`（`:110` / `:151` / `:244`）不同源**：
  它是**解析**已经生成的 C++ 类型串（拆 `Variant<…>` 的实参做变体索引匹配 / 泛型 record 实参对齐），
  **不是**构造模板实参。上游若产出 `T` 它拆出 `T`，不引入新的 `auto`。
  实测 `GenericMethodOptionalBoxingUnion` 仍 `make_variant<Point*, int32_t>` ✓（形参 union 的装箱
  发生在**调用点**，此时 `T` 已被调用实参物化成具体类型）。
- **全仓 `make_variant<` 的生成点**：只有 `UnionBoxing.cpp` 的 `genUnionBoxingImpl` 一处拼串；
  其 `cppTypes` 来源即上述两个构造点（+ AST 回退路径，本就正确）。⇒ **无漏改**。
- **同族 bug-55（`Array<auto>` 声明侧）不受影响**：本批没动 `StmtLet.cpp` 的 genericListDecl，
  也没动 `mapType`/`mapSemType` 本身（只新增 helper + 换两处调用）。

### 8.5 判据实测

| 判据 | 结果 |
| :--- | :--- |
| `schemeb_generic_fallback.aura` | **AUC=0 → RUN=0 → `fallback=ok`** ✅（修复前 g++ `parse error in template argument list`） |
| 该探针产物 | `return aura_rt::make_variant<T, aura_rt::NoneType>(1, &_bx0);` ✅ |
| **Scheme B 批 1 回退判据恢复为直接证据** | 产物 **不含** `ofInline` / `inlineAs`（grep 命中 0）⇒ 含未绑定泛型的纯值 union 仍走旧门、不发 thunk，**且不再坏 C++** ✅ |
| bug-141 七个探针 | `p141_ret_union` / `p141b`~`p141g` 全部 `rc=0` 输出 **`ok`** ✅ |
| Scheme B 批 1 正例 | `schemeb_pick_main` ⇒ `inline=1` / `typed=none`；`schemeb_callable_erased` ⇒ `erased=1` ✅ |
| **bug-55 同族回归** | 新探针 `bug55_generic_list_regress.aura`（泛型方法内 `let arr = [self.val]`）⇒ **`list=7`**，产物 `Array<auto>` 计数 **0** ✅（原 `repro29_*` 探针已不在盘上，故新写同形态探针） |
| 单测 | `aura_tests` **2041 / 2041 / 0**（新增 `CodeGen.GenericUnionReturnMakeVariantUsesParamName`：断言产物含 `make_variant<T, aura_rt::NoneType>`、**不含** `make_variant<auto`） |
| `used/1..6` | **6/6** |
| 产物 md5 基线 | **22/22**（零漂移：样本里没有「泛型返回未绑定 union」形态） |
| `example/test.aura` md5 | `5f1760a5a360f4139d176434775abddd`（未变） |
| 跨模块探针 | `m3` = `str(p)=Pt(7)`/`direct=Pt(7)`/`iface=Pt(7)`；`m5` = `x=6`；`m6b` = `a<b=true`/`b>a=true`/`a==a=true`（逐字不变） |

> 单测踩坑记录：泛型函数模板被发到 **`unit.header`**（`impl` 里只有非模板部分）⇒ 断言必须查
> `unit.header + unit.impl`；只查 `unit.impl` 会报「找不到」而误以为是修复没生效。

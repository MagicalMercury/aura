---
type: bug_report
module: CodeGen（泛型函数返回 union 的装箱）
sub_module: `make_variant<auto, …>` 模板实参泄漏
status:
  - pending_fix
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

# [ ] bug-150 —— 泛型函数返回 `T | None` 时装箱生成 `make_variant<auto, aura_rt::NoneType>`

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

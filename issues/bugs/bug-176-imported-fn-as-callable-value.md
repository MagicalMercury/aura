---
type: bug_report
module: src/CodeGen（Callable 擦除层的值包装）
sub_module: 导入函数作值 `let c: Callable = inc` 未在现场构造 `CallableObj`
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-R（Lead 复核确认）
related_issues:
  - bug-147（跨模块函数值第 2 层，本条的姊妹修复）
  - bug-149（别名 import 命名空间成员作值）
  - bug-153（跨模块方法值）
tags:
  - codegen
  - modules
  - callable
  - erased
---

# [x] bug-176 —— 导入函数赋给 `Callable` 生成裸函数指针

> **一句话摘要**：`// lib.aura: pub fun inc(x: int) -> int` +
> `// main.aura: import "lib.aura"` + `let c: Callable = inc`
> ⇒ 产物把 `aura_mod_lib::inc`（裸函数指针）直接塞进「已是 `CallableObj` 值」的通道
> ⇒ g++ `no matching function for call to
> 'GcRootHandle<CallableObj<int,int>*>::GcRootHandle(int (*&)(int))'`。

## 1. 根因分析

1. `let c: Callable = …` 走 `StmtLet.cpp:673` 的 `genErasedInitValue`。
2. `ExprClosureArgs.cpp` 的 `genErasedInitValue` 在 `FuncSemType` 分支里，对
   `Identifier` 只认**本模块**声明：
   - `declaredFunNames_.contains(id->name)`（本模块具名函数）→ kind1 现场构造；
   - `registeredTypes_.contains(id->name)`（本模块 record / 构造器）→ kind2。
3. 跨模块导出函数两个集合都不命中 ⇒ 落到该函数末尾的「其余函数值 → 直包」分支
   ⇒ `sp.expr = genExpr(init)` 得到裸 `aura_mod_lib::inc`，再按「值已是
   `CallableObj<sig>*`」做 kind0 包装 ⇒ `GcRootHandle<CallableObj<…>*>(函数指针)`。

## 2. 修复方案

`src/CodeGen/ExprClosureArgs.cpp`（`genErasedInitValue` 的 `Identifier` 子分支末尾）新增：

```cpp
if (std::string wrapped = genFnRefCallableObjValue(init, c); !wrapped.empty()) {
    sp.kind = 0;
    sp.expr = wrapped;
    return genErasedWrap(sp);
}
```

`genFnRefCallableObjValue`（同文件 :614）在 bug-147 遗留里**已经**实现了跨模块具名函数的
kind1 转发（从 `importedSymbolNs` 取命名空间、`namedFnCppName` 做 safeName、`fnNs` 单独存放），
所以这里**不重写第二份归属判定**，直接复用：

- 它产出的是**现场构造**的 `CallableObj` 实例：
  ```cpp
  [&]() -> aura_rt::CallableObj<int32_t, int32_t>* {
      struct __fnval_0 final : aura_rt::CallableObj<int32_t, int32_t> {
          static int32_t __invoke(… , int32_t a0) { return aura_mod_lib::inc(a0); }
          static const aura_rt::TypeDescriptor& desc() { … }
      };
      auto* __o = aura_rt::gc_alloc_callable<__fnval_0>();
      return static_cast<…*>(__o);
  }()
  ```
- 与本模块函数值的 `__fnval_` 包装**同构**（同一模板、同一 `gc_alloc_callable`）；
- **不退化成「要求定义模块导出 thunk」**——那会把跨模块依赖反过来
  （被导入方要感知所有调用方的签名），语义与依赖方向都错。
- 非引用形态（闭包 IIFE / 函数值变量）该函数返回空串 ⇒ 行为不变。

`docs` 依据：`READMEs/05-functions.md:168`「`Callable` …可容纳任何可调用值」。

## 3. 实测复现矩阵

| 探针 | 修复前 | 修复后 |
| :--- | :--- | :--- |
| `scripts/_ct2_probe/ct_r_main.aura`（+ `ct_lib.aura`） | g++ `no matching function for call to 'GcRootHandle<CallableObj<int,int>*>::GcRootHandle(int (*&)(int))'` | 编过，输出 **`6`** |

## 4. 回归验证清单

- [x] `ct_r_main` 输出 `6`
- [x] 产物 md5 **22/22**（零漂移）
- [x] `aura_tests` **2086/2086/0**
- [x] `used/1..6` **6/6**
- [x] `example/test.aura` md5 不变
- [x] 对照 `ct_s_main` → `9`（跨模块 impl + 适配器族未受影响）

## 5. 遗留 / 边界

1. 本修复只接**指令性引用**（`Identifier`）形态。别名 import 的 `lib.inc` 作值走
   `MemberAccessExpr` 分支（bug-149 已修，`importNsNames_` 命中即 kind1）。
2. **`let c: Callable = inc` 之外**的擦除位（实参位、列表元素位、return 位）：
   `genErasedInitValue` 是统一入口（`StmtControl.cpp:224` / `ExprGen.cpp:581` 等复用），
   所以同一形态在这些位置一并生效；但各位置**无独立探针**，仅由 `aura_tests` 兜底。
3. 内置模块函数作值（`let f = math.sqrt`）走 `MemberAccessExpr` 分支已有处理（bug-154）。

---
**当前状态**：2026-12-13 已修复并验证

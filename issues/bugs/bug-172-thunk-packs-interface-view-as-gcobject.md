---
type: bug_report
module: src/CodeGen（元数据物化 thunk 的返回值装箱）
sub_module: impl 方法返回**接口视图**值
status:
  - pending_fix
severity:
  - medium
discover_date: 2026-12-13
discovered_by: f15-impl（bug-171 实施中实测暴露；Lead 2026-12-13 复核认可为既有缺口）
related_issues:
  - bug-169（同族：thunk 对每个方法都发射）
  - bug-171（发现路径）
tags:
  - codegen
  - thunk
  - interface
  - existing-gap
---

# [ ] bug-172 —— 返回**接口视图**的方法，其物化 thunk 把视图值当 `GcObject*` 装箱

> **一句话摘要**：方法返回类型是**接口视图**（如 `interface Node` ⇒ C++ 值视图
> `struct Node { 方法Fn…, GcObject* self }`）时，其**物化 thunk**（`_aura_mat_*`，
> 对每个方法都发射）生成的 `__adapt` 里做
> `aura_rt::CallArg::of(static_cast<aura_rt::GcObject*>(__t->invoke(__t)))`
> —— 视图是**值类型**、不是 `GcObject*` ⇒ g++
> `invalid 'static_cast' from type 'Node' to type 'aura_rt::GcObject*'`。

## 1. 发现路径

2026-12-13 实施 bug-171（适配器单轨）时，为区隔「自由泛型方法」与「返回接口视图的方法」写了两支探针：

- `scripts/_tmp/t7/b171_iface_direct2.aura`（`next() -> int`）⇒ **`11`** rc=0 ✅
- `scripts/_tmp/t7/b171_iface_direct.aura`（`next() -> Node`）⇒ 只剩**这一条**错误：

```
scripts\_tmp\b5\b171_iface_direct.cpp:230:45:
  error: invalid 'static_cast' from type 'Node' to type 'aura_rt::GcObject*'
```

**为什么此前没暴露**：既有 codegen 测试用 `compileSource()` **只比对生成文本、不跑 g++**
（例：`CodeGen.IfaceMethodBareGenericOrthogonalToMethodSetFill` 断言的就是 thunk 里的字符串），
所以这类「thunk 返回值装箱」的坏 C++ 一直隐身在绿测试背后。

**为什么判定为既有缺口而非 bug-171 引入**：出问题的代码由 `MetaEmit` / erased 包装
（`__erased_N::__adapt` + `CallArg::of`）产生，bug-171 的 S2 **没有触碰**这条路径
（改动面：`DeclFun.cpp` 的 impl 方法发射、`DeclGen.cpp` 的适配器生成、`ExprMethodCall` /
`ExprClosureArgs` 的调用点、`UnionBoxing` 的归属判据）。Lead 复核认可。

## 2. 产物形态（实测）

```cpp
// b171_iface_direct.cpp  ≈:225-231（方法 next() -> Node 的物化 thunk）
struct __erased_1 {
    static aura_rt::CallArg __adapt(aura_rt::CallableErased* __e, const aura_rt::CallArg* __v, size_t __n) {
        if (__n != 0)
          throw aura_rt::make_runtime_error("callable expects ()->Node, got mismatched arguments");
        auto* __t = static_cast<aura_rt::CallableObj<Node>*>(static_cast<aura_rt::GcObject*>(__e->target));
        return aura_rt::CallArg::of(static_cast<aura_rt::GcObject*>(__t->invoke(__t)));   // ← 错
    }
};
```

`Node` 的 C++ 形态是**值视图**（`{ 方法Fn…, GcObject* self }`），既不是 `GcObject*`
也不是 GC 堆对象 ⇒ 那两层 `static_cast<GcObject*>` 都不成立。

## 3. 根因推测（未定位到具体行，留给修复期）

- erasure 包装的**返回值搬运**假定「返回的 C++ 值都是 GC 指针」⇒ 对**值语义返回类型**
  （接口视图 `Node` / enum 壳 / `VariantSpec` 句柄 / 值联合）会走 `CallArg::of(GcObject*)`。
- 这与 bug-169 同族：**thunk 对每个顶层函数/方法都无条件发射**，所以任何「签名里有
  非指针的值类型」都会在这一层暴露，哪怕方法从不当 callable 用。
- 参考既有正确处理：`bug-123` 家族（`Optional` 等值语义）与 `VariantSpec` 的「不包 GC 根」
  窄判据——本例需要一个「返回值是**值语义** ⇒ 按值装 `CallArg`」的分支
  （`CallArg::of` 应有按值/按指针两条构造路径，需实测 `runtime/builtin/callable.h` 的 `CallArg` 接口）。

## 4. 复现件

- `scripts/_tmp/t7/b171_iface_direct.aura`（最小复现：`interface Node { next() -> Node; … }` +
  `type NodeRec = { n: int }` + `fun (self NodeRec impl Node) next() -> Node { … }` + `main` 里
  `let n2 = nd.next()`）
- 修复后**必须**用 g++ 实测（不能只比文本），否则同一类缺口仍会隐身。

## 5. 修复方向（建议，未实施）

1. 在 erasure 包装的返回值搬运处，按**返回类型的 C++ 形态**分支：
   - 指针型（`GcObject*` 派生）⇒ 现有 `CallArg::of(static_cast<GcObject*>(…))`
   - 值语义型（接口视图 / enum 壳 / `VariantSpec`）⇒ 按值装入（`CallArg::of(v)` 或等价路径），
     并**不登记 GC 根**（值不是堆对象，假根会让 GC 把值当指针 mark）。
2. 判据必须**单源**：复用 `isIfaceViewTypeName` / `isValueSemType`（既有两个判据），
   不另写第三份。
3. 同批复查：**方法值**（`let f = n.next`）与**返回值用作实参**的两条路径是否同源。
4. 顺带确认 bug-169 的「签名里有导入枚举」与本例的「签名返回接口视图」是否可共用一个
   「值语义返回」判据。

## 6. 回归清单

- [ ] `b171_iface_direct.aura` 编过且运行输出正确
- [ ] `b171_iface_direct2.aura` 仍 `11`（自由泛型路径不回归）
- [ ] `ct_s_main` 仍 `9` / `ct_p_main` 仍 `25` / `ct_j_main` 仍 `red`
- [ ] `aura_tests` 不降（基线 2086）
- [ ] 产物 md5 22/22（若本 bug 修复影响既有产物，需逐条说明后重建）
- [ ] `used/1..6` 6/6、`example/test.aura` md5 不变

## 7. 影响范围

- **受影响**：任何「返回类型是值语义非指针」的方法/函数的**物化 thunk**（metadata 相关）。
  只在**生成 thunk 且签名含该返回值**时编不过 —— 由于 thunk 对每个方法都发，
  受影响面比「实际把方法当 callable 用」大得多（与 bug-169 同款）。
- **不受影响**：运行期 `CallableErased` 的实际调用（如果 thunk 侧已修）；不生成 metadata
  的编译路径。

---
**当前状态**：2026-12-13 登记（待修复；本批按 Lead 指示不扩大战线）

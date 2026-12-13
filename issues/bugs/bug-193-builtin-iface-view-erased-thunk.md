---
type: bug_report
module: runtime/builtin（interfaces.h / iterator.h 手写视图）+ src/CodeGen（装箱判据白名单）
sub_module: 内置接口视图没有 <View>Box ⇒ 过 erased thunk 仍生成坏 C++
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 批 10（bug-192）修复时按「白名单排除 aura_rt::」刻意回避；Lead 2026-12-13 独立实测确认仍是坏 C++
related_issues:
  - bug-192（本条的**同族**：用户声明接口已修，内置接口被白名单刻意排除，见其 §8 遗留 1）
  - bug-172（`Any` 过 thunk 装箱，同族模板）
tags:
  - codegen
  - interface-view
  - erased-thunk
  - builtin-interface
---

# [x] bug-193 —— 内置接口视图（Stringer / Comparable / Iterator）过 erased thunk 生成坏 C++

> **一句话摘要**：bug-192 给「用户声明的接口」生成了 `<View>Box`，但 `aura_rt::Stringer` /
> `Comparable<T>` / `Iterator<T>` 的视图是 **runtime 手写**的（不经 `genInterfaceDecl`）⇒ **没有**
> 对应 box。批 10 的 `ifaceViewBoxCppOf` 白名单**刻意排除** `aura_rt::` 前缀（否则会生成不存在的
> `aura_rt::StringerBox`），于是这三者仍走 `erasedIsPtrCpp` 的「其余一律 GC 指针」分支 ⇒ 坏 C++。
>
> 本笔记是 bug-192 §8 遗留 1 的**正式登记**（该遗留不是「已消失」，而是「被刻意排除」）。

## 1. 现象（修前实测，2026-12-13）

```aura
// scripts/_ct2_probe/u_l1_builtin_iface.aura
type Thing = { n: int }

fun (self Thing impl Stringer) to_string() -> string { return str(self.n) }
fun eat(x: Stringer) -> string { return x.to_string() }

fun main(io: Io) throws {
    let t: Thing = { n = 5 }
    let s: Stringer = t
    let f: Callable = eat
    io.println(f(s))          // ← 内置接口视图过 thunk
}
```

实测 `aurac` rc=1，g++ 两处报错（`scripts/_tmp/b10v/u_l1_bi.cpp`）：

```
149:130: error: cannot convert 'aura_rt::GcObject* const' to 'aura_rt::GcString* (*)(aura_rt::GcObject*)' in initialization
         static_cast<aura_rt::Stringer>(__v[0].v.p)
162:56: error: invalid 'static_cast' from type 'aura_rt::Stringer' to type 'aura_rt::GcObject*'
         static_cast<aura_rt::GcObject*>(__ca_2_0.get())
```

（第一条更隐蔽：`CallArg.v.p` 是 `GcObject*`，而视图首字段是函数指针 ⇒ 拿 GC 指针去初始化函数指针。）

## 2. 根因

| 环节 | 用户接口（bug-192 已修） | 内置接口（本条） |
| :-- | :-- | :-- |
| 视图 struct 生成处 | `DeclGen.cpp:genInterfaceDecl`（CodeGen 生成） | `interfaces.h:56/88`、`iterator.h:67`（**runtime 手写**） |
| `<View>Box` | 本批新增，随视图一起生成 | **不存在** |
| `ifaceViewBoxCppOf` 判据 | `interfaceNames_` / `isImportedIfaceViewTypeName` 命中 ⇒ 返回 box 名 | 被 `aura_rt::` 前缀**显式排除** ⇒ 返回 `""` |
| 最终分支 | 装箱 | `erasedIsPtrCpp` 末行「其余一律 GC 指针」⇒ 坏 C++ |

批 10 的排除是**正确的保守选择**（放行会生成不存在的类型，比原样更晦涩），但遗留必须补。

## 3. 影响范围

仅在**把内置接口视图作 `Callable` 的实参或返回值**时触发（即显式过 erased thunk）：

- `let f: Callable = eat; f(s)` —— `s: Stringer` 作实参
- 返回 `Stringer` / `Comparable<T>` / `Iterator<T>` 的函数被值化为 `Callable`
- 不经 thunk 的常规调用（`s.to_string()`、`for x in it`）**不受影响**

## 4. 三个视图的布局（决定性事实）

| 视图 | 位置 | 字段 | sizeof | GC 指针 |
| :-- | :-- | :-- | :-: | :-- |
| `aura_rt::Stringer` | `interfaces.h:56` | `to_stringFn`, `self` | 16B | 仅 `self`（末字段） |
| `aura_rt::Comparable<T>` | `interfaces.h:88` | `cmpFn`, `self` | 16B | 仅 `self`（末字段） |
| `aura_rt::Iterator<T>` | `iterator.h:67` | `nextFn`, `self` | 16B | 仅 `self`（末字段） |

三者布局与 CodeGen 生成视图**完全同构**（1 个 Fn + `self` 末字段），所以 bug-192 的装箱代码
（`offsetof(Box, v) + offsetof(View, self)`）**可直接复用**，无需新逻辑。

## 5. 修复方案

**在 runtime 手写三个 box**（与 CodeGen 生成形态逐字一致），再让判据放行：

```cpp
// interfaces.h（放在 Stringer 之后）
struct StringerBox final : GcObject {
  Stringer v;
  static const TypeDescriptor& desc() {
    static const size_t _o[] = { offsetof(StringerBox, v) + offsetof(Stringer, self) };
    static const TypeDescriptor d = { sizeof(StringerBox), 1, _o, 0, nullptr, 0, nullptr, nullptr };
    return d;
  }
};
// ComparableBox<T> 同理（放 Comparable<T> 之后，注意模板）
```

`ifaceViewBoxCppOf` 的判据改动（`ExprClosureArgs.cpp`）：在排除 `aura_rt::` 之前，先把
**这三个已知名**映射到 box 名（`aura_rt::Stringer` → `aura_rt::StringerBox`，模板同「第一个 `<`
前插 Box」规则），其余 `aura_rt::` 前缀仍返回 `""`。

## 6. 验收标准

| 探针 | 期望 |
| :-- | :-- |
| `u_l1_builtin_iface`（Stringer 作实参过 thunk） | rc=0，输出 `5` |
| `Comparable<T>` 作实参过 thunk | rc=0 |
| `Iterator<T>` 作返回值过 thunk | rc=0 |
| bug-192 五条探针 | 全部维持（`11` / `ok` / `6` / `ok` / `105`） |
| 跨模块探针 `scripts/_tmp/b10v/xm/` | `114` |
| `aura_tests` | 2087/2087/0 |
| md5 基线 | 本批**不应新增**漂移（runtime 改动不进产物；若产物不引用内置 box 则零漂移） |
| `used/1..6` | 6/6 |
| `example/test.aura` md5 | `5f1760a5a360f4139d176434775abddd` |

## 7. 备注

- 本条**不是** bug-192 的回归：修前同样是坏 C++（同一机制），只是那时连用户接口一起坏。
- 若未来「runtime 模板 `IfaceViewBox<View>` + CodeGen 特化」方案落地（见 bug-192 §8 分歧项），
  本条可自然消失（内置视图也能套同一模板）。

## 8. 修复记录（批 11，2026-12-13，commit 见 git log）

### 8.1 改动（三文件，74 insertions / 0 deletions）

| 文件 | 位置 | 内容 |
| :-- | :-- | :-- |
| `runtime/builtin/interfaces.h` | `Stringer`（:56-61）之后 | 新增 `struct StringerBox final : GcObject { Stringer v; static desc(); }` |
| `runtime/builtin/interfaces.h` | `Comparable<T>`（:87-154）之后 | 新增 `template <typename T> struct ComparableBox final : GcObject { Comparable<T> v; ... }` |
| `runtime/builtin/iterator.h` | `Iterator<T>`（:66-72）之后 | 新增 `template <typename T> struct IteratorBox final : GcObject { Iterator<T> v; ... }` |
| `src/CodeGen/TypeMap.cpp` | `ifaceViewBoxCppOf` + 新匿名 namespace | 新增白名单谓词 `isBuiltinIfaceViewCpp`；判据由「整段排除 `aura_rt::`」改为「精确放行三个名，其余仍 `""`」 |

三个 `desc()` 形状与 CodeGen 产物（bug-192）/ adapter **逐字同构**，`_o` 恰一条
**复合偏移** `offsetof(<Box>, v) + offsetof(<View>, self)`（红线 4）。

### 8.2 关键抉择 1：**零 include 改动**

简报担心「`TypeDescriptor` 在 `interfaces.h`/`iterator.h` 里未必可见，可能要调整 include
甚至成环」。**grep 实测：不需要任何 include 改动**：

- `TypeDescriptor` 定义在 `runtime/types.h:116`；
- `interfaces.h:39` 已 `#include "../types.h"`；
- `iterator.h:31` 已 `#include "../types.h"`；
- `types.h` 只 include 标准库 + `logical_stack.h`，**不反向依赖** interfaces/iterator ⇒ **无环**；
- `offsetof` 需要的 `<cstddef>`：`types.h:11` 与 `iterator.h:36` 都已具备。

⇒ 选的是简报里最省的那条路（不是「加 include」也不是「改顺序」也不是「前置声明 + 延后定义」）。

### 8.3 关键抉择 2：**不抑制 `-Winvalid-offsetof` 告警**

`offsetof` 作用于 `GcObject` 派生（非标准布局）会触发该告警。查既有惯例：
`iterator.h` 有 5 处同类用法（`:149`/`:206-207`/`:254`/`:303-304`/`:375`，
形如 `offsetof(Self, src_) + offsetof(Iterator<T>, self)`）**且不加任何 pragma**
（`runtime/types.cpp` 的 `Error` 是例外：它在 `.cpp` 里用局部 pragma 压制）。
⇒ 本批**沿用 header 的既有态度不抑制**，不引入新的 pragma 风格，与新代码和邻居代码保持一致。

### 8.4 关键抉择 3：判据是**白名单**，不是一刀切放行

`ifaceViewBoxCppOf` 的 `aura_rt::` 分支改成：

```cpp
if (cppType.rfind("aura_rt::", 0) == 0)
    return isBuiltinIfaceViewCpp(cppType) ? ifaceViewBoxName(cppType) : "";
```

谓词（`TypeMap.cpp` 匿名 namespace）：

```cpp
bool isBuiltinIfaceViewCpp(const std::string& t) {
    if (t.rfind("aura_rt::", 0) != 0) return false;
    const std::string rest = t.substr(9);   // strlen("aura_rt::")
    return rest == "Stringer"
        || rest.rfind("Comparable<", 0) == 0
        || rest.rfind("Iterator<", 0) == 0;
}
```

**其余 `aura_rt::` 前缀仍返回 `""`** —— 将来新增内置视图必须先在 runtime 手写对应 box
才能进白名单（否则又会产出不存在的类型）。已在两处注释互相指认。

### 8.5 验收（实测 stdout）

| 探针 | 期望 | 实际 |
| :-- | :-- | :-- |
| `u_l1_builtin_iface`（Stringer 作实参过 thunk） | `5` | ✅ `5`（修前 rc=1 + 两处 g++ 错误） |
| `u_l1_builtin_comparable`（Comparable<int> 作实参） | `105` | ✅ `105`（9-4=5 + 100） |
| `u_l1_builtin_iterator`（Iterator<int> 作**返回值**） | 不崩 | ✅ `ok` |
| `b171_iface_direct` / `u_l1_1fn` / `u_l1_4fn` / `u_l1_empty` / `u_l1_view_param` | `11`/`ok`/`6`/`ok`/`105` | ✅ 全部一致 |
| 跨模块 `scripts/_tmp/b10v/xm/` | `114` | ✅ `114`，box 只在 `xmlib.aura.h`（`box_defs=1`，其余 5 个文件 0） |
| `ct_s_main` | `9` | ✅ `9` |
| `ct181_gb_any_param_list` / `u_l6_let_fn` / `ct_h_any_return` | `21`/`5`/`5` | ✅ 一致 |
| `aura_tests` | 2087/2087/0 | ✅ **2087 / 2087 / 0** |
| `used/1..6` | 6/6 | ✅ ok=6 bad=0 |
| md5 基线 | 仍 17 pass / 5 漂移 | ✅ **17 / 5**，且 5 条 `got` 与批 10 **逐字相同**（`c29bdb3c` / `de1d12ca` / `5d748eb9` / `aa4f1eb4` / `ef1ba766`）⇒ **零新增漂移** |
| `example/test.aura` md5 | 未变 | ✅ `5f1760a5a360f4139d176434775abddd` |

### 8.6 与笔记的关系

§5 的方案被逐条落地，**无偏差**。唯一补充：§5 没提「include 可见性」与「告警态度」，
本记录 §8.2/§8.3 给了实测答案（零改动 / 不抑制）。

### 8.7 遗留

1. **其它 `aura_rt::` 内置视图（若将来新增）仍需先手写 box 才能白名单放行** —— 判据
   已按此设计（§8.4），不会静默放行。
2. `u_l1_builtin_iterator` 只验「返回路径装箱/拆箱不崩」，未验 Iterator 视图过 thunk 后
   **元素值正确**（需 `Optional` 读取语法，与本条根因无关，留作可选加强）。
3. 若「runtime 模板 `IfaceViewBox<View>` + CodeGen 特化」方案将来落地（bug-192 §8 分歧项），
   本条的三个手写 box 可并入同一模板。

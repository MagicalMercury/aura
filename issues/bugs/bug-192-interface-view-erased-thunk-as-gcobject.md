---
type: bug_report
module: src/CodeGen（接口视图过 erased thunk）+ DeclGen（视图装箱容器生成）
sub_module: 接口视图是 C++ 值类型 ⇒ 无法过 erased thunk 的 CallArg
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 批 5 实测报红 + Lead 2026-12-13 复现；业主审查裁定「装箱」方案 → 批 10（L1）实施
related_issues:
  - bug-171（接口视图/适配器单轨；本条与它正交，视图 struct 生成本身不动）
  - bug-172（`Any` 过 thunk 的装箱 —— 本条的**同族模板**：纯值类型不能进 Ptr 槽）
  - bug-183（接口视图 × 容器装箱交叉：本批仍不覆盖，见 §8）
tags:
  - codegen
  - interface-view
  - erased-thunk
  - gc-root
---

# [x] bug-192 —— 接口视图过 erased thunk（值类型被当 GC 指针）

> **一句话摘要**：接口视图是 **C++ 值类型** `{ 方法Fn..., GcObject* self }`（不继承
> `GcObject`），而 `erasedIsPtrCpp` 的末行是「其余一律 GC 指针」⇒ 过 thunk 时生成
> `static_cast<aura_rt::GcObject*>(视图值)` ⇒ g++
> `invalid 'static_cast' from type 'Node' to 'aura_rt::GcObject*'`。
>
> 修法：CodeGen 为**每个接口**生成 `<View>Box final : GcObject { View v; }`（含自己的
> `desc()`），thunk 两端装箱/拆箱。

## 1. 现象（修前实测）

```aura
interface Node { next() -> Node; apply(f: fun(U) -> U) -> int; val() -> int }
fun (self NodeRec impl Node) next() -> Node { let self2: Node = self; return self2 }
fun main(io: Io) throws {
    let r: NodeRec = { n = 5 }
    let nd: Node = r
    let n2 = nd.next()                       // ← 接口方法返回**视图值** ⇒ 过 thunk
    io.println(str(n2.val() + r.apply(fun(x: int) -> int { return x + 1 })))
}
// g++: invalid 'static_cast' from type 'Node' to 'aura_rt::GcObject*'
```

探针：`scripts/_tmp/t7/b171_iface_direct.aura`（本模块场景，单文件）。

## 2. 根因

`src/CodeGen/ExprClosureArgs.cpp` 的 `erasedIsPtrCpp`：

```cpp
if (t == "int32_t" || t == "double" || t == "bool") return false;
if (t == "void" || t == "aura_rt::NoneType") return false;
return true;   // 其余一律 GC 指针 ← 接口视图落这里
```

接口视图（`DeclGen.cpp` 的 `genInterfaceDecl` 生成）：

```cpp
struct Node {
  Node (*nextFn)(aura_rt::GcObject* self) = nullptr;   // 每个纯虚方法一个 Fn
  int32_t (*valFn)(aura_rt::GcObject* self) = nullptr;
  aura_rt::GcObject* self = nullptr;                   // ← self **最后**
  ...转发成员函数...
};
```

- 视图**不继承 `GcObject`** ⇒ 不能 `static_cast<GcObject*>`；
- 尺寸 = **Fn 数 × 8 + 8(self)**，Fn 数 = 纯虚方法数（默认方法不占 Fn；
  `CppBridge` 与含**自由裸泛型**的方法按 `ifaceMethodHasFreeGeneric` 跳过）。
  上面的 `Node` 因 `apply(f: fun(U) -> U)` 是自由泛型 ⇒ **不生成 applyFn** ⇒ 2 Fn + self = **24B**，
  已超 `CallArg::Inline` 的 16B 槽。

⇒ `CallArg` 的五种槽（I64/F64/Ptr/Nonev/Inline）**没有一个能装视图**。

## 3. 修法：CodeGen 生成 `<View>Box`

### 3.1 为什么由 CodeGen 生成（不是 runtime 模板特化）

`View` 是 CodeGen 为每个接口造的用户 TU 类型，runtime **预知不了它** ⇒ 写不出
`GcPtrLayout<IfaceViewBox<View>>` 的特化。

⚠️ **与 plan/out.md 的分歧（已在报告里请业主确认）**：
`plan/leftover-batches-2026-12-13.md:102/116` 与 `out.md:129` 的方案是
「runtime 放**模板** `template<typename View> struct IfaceViewBox final : GcObject { View v; };`
+ CodeGen 生成 desc 特化」。本批按业主指令做成**更彻底的一步**：runtime **零改动**，
CodeGen 直接生成**具体** struct `<View>Box`。两者对 `GcObject` 语义等价，后者少一层模板间接
（也少一个 runtime 头文件依赖）。

### 3.2 生成落点与形态

`src/CodeGen/DeclGen.cpp` 的 `genInterfaceDecl`：**视图 struct 收尾 `};\n\n` 之后、闭包适配器之前**
（紧跟视图，泛型前缀 `tprefix` 复用同源变量）。

```cpp
template<typename T> struct ComparableBox final : aura_rt::GcObject {   // 泛型接口带模板头
  Comparable<T> v;
  static const aura_rt::TypeDescriptor& desc() {
    static const size_t _o[] = { offsetof(ComparableBox, v) + offsetof(Comparable, self) };
    static const aura_rt::TypeDescriptor d = { sizeof(ComparableBox), 1, _o, 0, nullptr, 0, nullptr, nullptr };
    return d;
  }
};
```

**形状照抄 adapter 的 `desc()`**（`genIfaceAdapter` / `genIfaceAdapterFromSemType` 同款 8 字段）。

**desc 为什么只有一条偏移**：视图的 GC 指针**只有 `self`**（`Fn` 是裸函数指针，不是 GC 指针）；
`self` 恒为视图**最后**字段（生成契约，本批红线 3 不许动）。所以用**复合偏移**
`offsetof(Box, v) + offsetof(View, self)`。

**两个边界都能生成**：
- **空接口**（`interface Empty { }`，视图只有 self）⇒ `_o` 仍一条 self 偏移（实测产物见 §5）；
- **含自由泛型方法的接口**（如 `Node` 的 `apply`）⇒ Fn 全跳过 ⇒ 视图只有 self ⇒ 同上。

### 3.3 容器命名规则（生成侧 ↔ 消费侧必须互逆）

`CodeGenerator::ifaceViewBoxName`（`src/CodeGen/TypeMap.cpp`，**纯机械推导**，静态函数）：

| 视图 C++ 名 | box 名 |
| :-- | :-- |
| `Node` | `NodeBox` |
| `aura_mod_x::Shape` | `aura_mod_x::ShapeBox` |
| `Comparable<Point*>` | `ComparableBox<Point*>` |
| `lib::Shape<Pt*>`（别名 import） | `lib::ShapeBox<Pt*>` |

规则 = 在**第一个 `<` 之前**插入 `Box`（无 `<` 则直接追加）。**不能**简单 `cppTy + "Box"`
（会产出 `Comparable<Point*>Box` 坏 C++）。

⚠️ 生成侧用 `name + "Box"`（`name` 恒为裸视图名/模板名），因此两处规则互逆 —— 任一方改都要同步，
已在两处注释互相指认。

### 3.4 三处消费面（`src/CodeGen/ExprClosureArgs.cpp`）

四个静态装箱函数各加一个尾参 `const std::string& viewBoxTy`（**空串 = 不是视图** ⇒ 走既有分支）：

| 函数 | 视图分支 |
| :-- | :-- |
| `erasedArgToCallArg` | `[&]{ auto __iv = (expr); 根化 self; gc_alloc<Box>; __iv.self = __ig.get(); __ib->v = __iv; return CallArg::of(__ib); }()` |
| `erasedSlotToParam` | `static_cast<Box*>(slot.v.p)->v` |
| `erasedRetToCallArg` | 同 `erasedArgToCallArg` 的多行语句形态（续行对齐 `std::string(10, ' ')`） |
| `erasedResultUnpack` | `static_cast<Box*>(var.v.p)->v` |

**判据传递方式（选型说明）**：判据 `isIfaceViewTypeName` / `isImportedIfaceViewTypeName` 是
`CodeGenerator` 成员，而这四个函数是**文件内静态函数**（匿名 namespace）。
⇒ 选了「**在调用点算成字符串再传入**」：新增成员
`std::string ifaceViewBoxCppOf(const std::string& cppType) const`（判据 + 推导，非视图返回 `""`），
调用点 5 处各求一次，静态函数**零成员访问**。

这比「把函数改成成员」更轻（不动那四个函数的可见性/调用形态），也比「传 `CodeGenerator&`」更干净
（静态函数不该拿整个生成器句柄）。与既有 `isEnum` / `isInlineU` 的「判据由调用点算出、helper 只消费」
纪律同源。

## 4. ⚠️ 简报没点到的两个坑（本批实测发现）

### 4.1 实参路径先掉进 `GcRootHandle<视图>`，不只是打包错

简报只提「`erasedRetToCallArg` 落 `static_cast<GcObject*>(视图值)`」。但
`genErasedInvoke` 的实参循环里，**视图会先命中**这一支：

```cpp
if (const bool isEnum = ...; !isEnum && erasedIsPtrCpp(cppTy) && ...) {
    auto cv = (实参);
    aura_rt::GcRootHandle<Node> hn(cv);      // ← 值类型包根 = 更早的坏 C++
    ...
}
```

⇒ 视图实参必须**拦在 `erasedIsPtrCpp` 分支之前**，否则在打包错误之前就先撞
`GcRootHandle<值类型>`。已加独立分支（`genErasedInvoke` 内、`Any` 形参分支之后）：

```cpp
if (const std::string vBox = ifaceViewBoxCppOf(cppTy); !vBox.empty()) {
    packs.push_back(erasedArgToCallArg(cppTy, args[i].text, false, false, vBox));
    continue;
}
```

### 4.2 **内置接口**没有 box —— 判据必须排除

`isIfaceViewTypeName` 对**内置接口**也返回 true：
`aura_rt::Stringer` / `aura_rt::Comparable<T>` / `aura_rt::Iterator<T>`（`TypeMap.cpp:53-76`
的前缀判定 + `auraiInterfaces()` 循环）。

但它们的视图 struct 是 **runtime 手写**的（`runtime/builtin/interfaces.h:56/88`、
`iterator.h`），**不经 `genInterfaceDecl`** ⇒ **根本没有 `<View>Box`**。

⇒ 若 `ifaceViewBoxCppOf` 直接用 `isIfaceViewTypeName` 放行，会生成
`aura_rt::StringerBox` 这种不存在的类型 —— **比原 bug 更难懂**（原 bug 是 static_cast 报错，
新错是「未声明的类型」）。

故判据写成**白名单**（`ifaceViewBoxCppOf`）：

```cpp
if (cppType.rfind("aura_rt::", 0) == 0) return "";     // 内置接口：无 box
for (auto& in : interfaceNames_)                        // ① 本模块接口
    if (cppType == in || cppType.rfind(in + "<", 0) == 0) return ifaceViewBoxName(cppType);
if (isImportedIfaceViewTypeName(cppType)) ...           // ② 跨模块导入接口
return "";
```

**内置接口过 thunk 仍是坏 C++** —— 属既有行为，本批**不覆盖**（见 §8 遗留）。

## 5. GC：box 的临时根保护

新建 box 是**临时堆值**，`CallArg` 的 Ptr 槽只是栈上 `CallArg`、**在调用方持有期间不是 GC 根**
⇒ 装箱点与拆箱点之间不能跨可能触发 GC 的操作。装箱表达式内部按 `anyBoxToCallArg` 的**同款顺序**：

```cpp
auto __iv = (expr);                                       // ① 视图值落地
aura_rt::GcObject* __is = __iv.self;                      // ② self 取进裸量
aura_rt::GcRootHandle<aura_rt::GcObject*> __ig(__is);      //    立即根化（alloc 期间 compact 会改写它）
auto* __ib = aura_rt::gc_alloc<Box>(&Box::desc());        // ③ 唯一分配点
__iv.self = __ig.get();                                   // ④ 取回新地址（此后无 GC 点）
__ib->v = __iv;
return aura_rt::CallArg::of(static_cast<aura_rt::GcObject*>(__ib));
```

①~④ 之间除 ③ 外**无分配** ⇒ box 本身在 ③ 之后才存在、循环内不被再分配 ⇒ 无窗口。
`desc()` 让 GC 扫描 `__ib->v` 里的 `self`（复合偏移），`__is` 保证 `self` 在 ③ 期间被重定位。

## 6. 验收（实测原文）

| 探针 | 期望 | 实际 |
| :-- | :-- | :-- |
| `b171_iface_direct`（2 Fn 视图，主探针） | `11` | ✅ `11` |
| `u_l1_1fn`（**1 个纯虚方法**，视图 16B，链式两次） | 不崩 | ✅ `ok` |
| `u_l1_4fn`（**4 个纯虚方法**，视图 40B） | `6` | ✅ `6` |
| `u_l1_empty`（**空接口**，视图只有 self） | box 生成 + 可编译 | ✅ `ok`，产物含 `struct EmptyBox final : aura_rt::GcObject` + `_o` 一条 self |
| `u_l1_view_param`（视图作**函数实参**过 thunk） | `105` | ✅ `105` |
| `ct_s_main`（接口适配器） | `9` | ✅ `9` |
| `e4` / `e5` / `t5` | `7` / `A(1)` / `A(1)` | ✅ `7` / `A(1)` / `A(1)` |
| `ct181_gb_any_param_list`（bug-172 Any 装箱） | `21` | ✅ `21` |
| `u_l6_let_fn` / `ct_h_any_return` | `5` / `5` | ✅ `5` / `5` |
| `aura_tests` | 全绿 | ✅ **2087 / 2087 / 0** |
| `used 1..6` | ok=6 | ✅ ok=6 bad=0 |
| `example/test.aura` md5 | 未变 | ✅ `5f1760a5a360f4139d176434775abddd` |

生成侧产物检查：`box_defs=1`（每个 TU 只一份，无重复；`_o_defs=2` 是适配器自己那份）。

## 7. md5 漂移（5 条，**机械取证**：漂移 100% 来自 box）

```
DRIFT  p7_s4_w16 f21_p7_s4_w16_lib.aura.h exp=61e6a017eaa055d67aa31fe9018bb9ec got=c29bdb3c94dd2b9ffbe74d780330ad86
DRIFT  H4 H4.cpp exp=cd824a4929f73ddbd28959d17c681d09 got=de1d12ca2c85c9fdcfc9dcc2dcb904d6
DRIFT  H5 H5.cpp exp=f1f4aa85bc776ec11e54d42235b481f6 got=5d748eb9cd5bd8eafc45167225dd3aa9
DRIFT  H6 H6.cpp exp=c1c9f43eb64c4f9be3bcd5e1ddd8cda3 got=aa4f1eb45022fa022ffa8d3568632672
DRIFT  H7 H7.cpp exp=a727668847ae9dc7643398a0169f8788 got=ef1ba766bfd9ecc783e9399fea651906
SUMMARY pass=17 fail=5
```

**取证方法**（`scripts/_tmp/b10_box_diff_proof.py`）：把新产物里的 `<View>Box` 整段（含泛型
`template<...>` 前缀行与尾随空行）删掉，重算 md5：

| key | 删掉的 box | 删除行数 | 删后 md5 vs baseline exp |
| :-- | :-- | :-: | :-- |
| `p7_s4_w16` | `CmpBox` | 9 | **MATCH** |
| `H4` | `PBox` | 9 | **MATCH** |
| `H5` | `PBox` | 9 | **MATCH** |
| `H6` | `PBox` | 9 | **MATCH** |
| `H7` | `PBox` | 9 | **MATCH** |

⇒ **删掉 box 段后 md5 精确回到基线**，证明这 5 条漂移**只**由 box 新增导致，无任何附带产物变化。
`baseline.json` **未改**（等业主逐条审后决定是否重建）。

## 8. 遗留

1. **内置接口过 thunk 仍是坏 C++**（`aura_rt::Stringer` / `Comparable<T>` / `Iterator<T>`）：
   它们的视图是 runtime 手写的 ⇒ 需要**手写**对应的 box（或在 runtime 放模板 + CodeGen 特化）。
   本批刻意排除（判据白名单），否则会产出不存在的 `aura_rt::StringerBox`。属独立一件事。
   → **已登记并修复为 `bug-193`**（批 11）：三个手写 box 落在 `runtime/builtin/interfaces.h`
   （`StringerBox` / `ComparableBox<T>`）与 `runtime/builtin/iterator.h`（`IteratorBox<T>`），
   `ifaceViewBoxCppOf` 改为「精确放行三个内置名、其余 `aura_rt::` 前缀仍 `""`」。
   ⇒ 本条遗留**已闭环**，不再是缺口。
   → **2026-12-13 已正式登记为 `bug-193`，并由批 11 修复。**
2. **接口视图 × 容器装箱交叉**（`Array<Stringer>` / `Array<Any>` 含视图元素）：bug-183 §6 已列为
   后续项，本批不动。
3. **每次过 thunk 一次 alloc**：值化是少数路径，可接受（与 `Any` 装箱同款取舍）。
4. **`erasedArgToCallArg` 视图分支用 `__iv.self` 直读字段名 `self`**：依赖「视图 self 字段名恒为
   `self`」这个生成契约（`DeclGen.cpp`）。若将来改名，这里要同步 —— 已在注释标注。
5. **跨模块接口的 box 生成在依赖模块 header 里**（随视图 struct 走）—— 已按命名推导对齐，
   但**未实测跨模块视图过 thunk**（本批探针都是同模块）。建议后续补一条跨模块探针。
   → **2026-12-13 Lead 已补测**：`scripts/_tmp/b10v/xm/`（`xmlib.aura` + `xmmain.aura`）
   覆盖实参装箱 + 返回值装箱两条路径，输出 `114`（7+7+100）✅；box 只生成在 `xmlib.aura.h`
   一处，主模块引用 `aura_mod_xmlib::ShapeBox`，主模块 header 零重复定义。

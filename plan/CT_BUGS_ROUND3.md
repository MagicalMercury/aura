# 第三轮报告：bug 修复版（fc3）性能基线 + 回归与新缺陷

日期：2026-12-13
编译器：`/workspace/fc3/code/build-rel/aurac`（由上传的 `r.zip` 源码在 Linux/g++ 13.3 本地构建，`-O2`）
对照版本：`/workspace/fc2/code/build-rel/aurac`（上一轮）
环境：Xeon Platinum 8260 @2.4GHz，2 vCPU，Ubuntu 24.04，g++ 13.3.0

> 构建说明：上传源码在 Linux 上**开箱编不过**（见 §5.0 构建阻断）。为完成测量，仅打了一处最小
> 修补（`runtime/builtin/io.cpp` 的 `event_loop.h` include 移出 `_WIN32` 分支），其余源码零改动。

---

## 一、编译性能

### 1.1 编译器自身构建（首次全量，2 vCPU / -O2）

| 目标 | TU 数 | 耗时 |
|---|---|---|
| `aura_rt` 静态库 | 19 | 合计 **3m46s** |
| `aurac` 可执行 | 69 | （同上，`-P2` 并行） |

### 1.2 编译 perf_suite（单文件，含前端 + g++ 编译链接）

| 版本 / 档位 | 第 1 次 | 第 2 次 | 第 3 次 | 中位数 |
|---|---:|---:|---:|---:|
| fc3 `-G1`（-O2） | 4224 ms | 4283 ms | 4119 ms | **4.22 s** |
| fc3 `-G0`（-g -O0） | 2862 ms | 2700 ms | 2670 ms | **2.70 s** |
| fc2 `-G1`（对照） | 6721 ms | 5818 ms | 4361 ms | ~5.8 s（抖动大） |

结论：编译吞吐与上一版持平或略好；`-O2` 比 `-O0` 多约 1.5 s（几乎全在 g++ 后端）。

---

## 二、运行性能

### 2.1 总耗时（7 次中位数）

| 构建 | fc3 | fc2（上一版） | 提升 |
|---|---:|---:|---:|
| `-O2` | **61.6 ms** | 112.8 ms | **1.83×** |
| `-O0` | **154.4 ms** | 312.7 ms | **2.03×** |

### 2.2 分项（`-O2`，7 次中位数）

| 基准 | 规模 | fc3 ms | fc2 ms | 单次操作 |
|---|---:|---:|---:|---:|
| P1 数值 while | 2,000,000 | 11.41 | 21.71 | 5.7 ns |
| P2 字符串拼接/len | 30,000 | 1.61 | 2.75 | 53.7 ns |
| P3 record 分配+构造 | 50,000 | 3.44 | 7.09 | 68.8 ns |
| P4 列表 append+遍历 | 100,000 | 1.99 | 3.38 | 19.9 ns |
| P5 闭包调用 | 300,000 | 10.67 | 18.34 | 35.6 ns |
| P6 range/map/filter/collect | 20,000 | 5.06 | 8.96 | 253 ns |
| P7 match 分派 | 300,000 | 2.17 | 3.58 | 7.2 ns |
| **P8 接口视图+调用** | 100,000 | **16.12** | 27.75 | **161 ns** |
| P9 Optional+match | 200,000 | 1.09 | 2.06 | 5.5 ns |
| **P10 GC 压力**（每 100 次 gc_force） | 3,000 | **7.84** | 16.64 | 2.6 µs |
| P11 channel 生产/消费 | 2,000 | 0.05 | 0.18 | 25 ns |
| P12 sync for | 8 | 0.02 | 0.04 | — |

> 两侧都用同机同 g++、`-O2`，输出逐行一致（`ALL BENCHMARKS DONE`）。全部 22 个点都快了约 2×，
> 属运行时整体优化，而非单点。

---

## 三、热点分析（gprof，`-O2 -g -pg`）

### 3.1 方法

- 用 gprof 需足够样本：把整轮压测在程序内重复 **150 次**（`suite_rep`，单进程 ~36 s），
  一次性 `gmon.out`，避免 gprof 多文件合并的 `somebody miscounted` 缺陷。
- 另用 **10 次重复** 复核，排除“堆膨胀放大”造成的偏差。

### 3.2 函数级 flat profile（150×）

| 占比 | 函数 | 调用次数（150×） | 说明 |
|---:|---|---:|---|
| **46.5%** | `GcHeap::isGCAddress` | 9,742,824 | 见 3.3-① |
| 9.8% | `GcHeap::safepoint` | 464,054,863 | 见 3.3-② |
| 5.2% | `GcHeap::allocPage` | 247,947 | 页分配 |
| 3.8% | `GcHeap::instance` | 876,228,119 | 单例访问器（非内联） |
| 2.6% | `computeForwardingAddresses` | 4,054 | compact |
| 1.4% | `registerFrameRoot` | 88,959,601 | 每块/每帧登记 |
| 1.3% | `unregisterFrameRoot` | 88,960,201 | 同上 |
| 1.0% | `registerRootThreadLocal` | 101,524,050 | RootHandle |
| 1.0% | `tryAllocSlow` | 30,623,239 | 慢路径分配 |
| 0.9% | 闭包 `__invoke`（P5） | 45,000,300 | 35 ns/次 |

10× 重复复核：`isGCAddress` 仍居首（38.8%），`safepoint` 16.4% —— 排序不变。

### 3.3 热点代码（生成侧 + 运行时侧）

**① `isGCAddress`：O(页数) 线性扫描，最大热点**

```cpp
// runtime/gc/compact.cpp:779
bool GcHeap::isGCAddress(const void* p) const {
    for (Page* pg = headPage_; pg; pg = pg->next)                 // 逐页区间比较
        if (c >= pg->data && c < pg->data + kPageSize) return true;
    for (MediumPage* pg = mediumPages_; pg; pg = pg->next) ...     // 再扫一遍
    for (LargePage* pg = largePages_; pg; pg = pg->next) ...       // 再扫一遍
    if (los_.contains(...)) return true;                            // 再查 LOS
    return false;
}
```

调用者（gprof 调用图）：`scanRootsOnly`（根扫描）5.20M 次 + `updateAllReferences`（compact 引用更新）
4.38M 次。堆页数随程序运行单调增长——实测一轮 20k 次 append 重复 150 次后：
`pages=90 medium=38 large=17`（≈145 个页节点）。即**每次判指针最多比较 145 个区间**，
GC 期间每个根/引用都要付这个成本 ⇒ 长跑程序中 GC 呈超线性变慢。

建议：维护页区间的**有序表 / 哈希（按 4KB 页号取模）或地址空间基数树**，把 `isGCAddress` 降到 O(1)；
或让根扫描直接按页归属分桶，避免逐指针反查。

**② `gc_safepoint()`：每个循环体尾部一次，纯循环的主要开销**

生成代码在每个 `while`/`for` 体末尾插入：

```cpp
while ((i < n)) {
    aura_rt::RootFrame::Scope _rfScope_3(_rf_12);
    acc = (acc + ((i * 3) - (i / 2)));
    ...
    aura_rt::gc_safepoint();      // ← 每轮一次
}
```

`gc_safepoint()` → `GcHeap::instance().safepoint()`（两个**非内联**调用；`instance()` 只是
`return g_gcHeap;`），`safepoint()` 内还有 `diag_ticks` 原子自增（纯诊断心跳）+ `phase_` acquire 读。

量化（把 `safepoint()` 整体改成空实现后重测，同源码同编译）：

| 基准 | 正常 | safepoint 置空 | 差值 |
|---|---:|---:|---:|
| P1 数值 | 11.11 | 5.11 | **−54%** |
| P9 Optional | 1.10 | 0.49 | **−55%** |
| P7 match | 2.02 | 1.18 | −42% |
| P8 接口 | 15.90 | 10.93 | −31% |
| P6 迭代器 | 4.95 | 3.36 | −32% |
| P5 闭包 | 10.84 | 9.84 | −9% |
| 总计 | 60.63 | 50.59 | **−17%** |

> P10 反向变慢（7.64 → 13.14）是关闭 safepoint 后 GC 调度改变所致，不可直接比。

C++ 基线（同循环形状）：纯算术 2.27 ms；每次迭代加一个 out-of-line 空调用 3.1 ms。
Aura P1 为 11.11 ms ⇒ **紧循环里 GC 脚手架约占 3/4**（safepoint + `RootFrame::Scope` 构造/析构 +
`truncate`）。

建议：`instance()` 改成头文件内联（或 `thread_local` 缓存指针）；`safepoint` 用“每 N 轮检查一次”
（循环展开计数）替代每轮调用；诊断心跳在 release 下编译期关闭。

**③ P8：每次迭代都新建接口适配器堆对象**

```cpp
for (auto i : std::views::iota(0, n)) {
    Shape sh_raw = [&]() -> auto {
        Square* _ar = (s.get());
        auto* _ad = aura_rt::gcConstruct<SquareShape>(&SquareShape::desc(), _ar);  // ← 每轮分配
        return SquareShape::view(_ad);
    }();
    acc = (acc + sum_shape(sh.get()));
    aura_rt::gc_safepoint();
}
```

100k 次迭代 = 100k 次适配器分配。P8 单次 161 ns，其中约 69 ns 是 `gcConstruct` 分配
（与 P3 的 68.8 ns/对象一致），其余为装箱 + 两次分派 + safepoint。
若循环体内**视图值不被逃逸**，可复用同一适配器（或栈上适配器）——这是接口热路径最直接的优化点。

**④ 其他常量开销**

| 生成模式 | 数量（perf_suite） | 成本 |
|---|---:|---|
| `RootFrame _rf_N` + `FrameGuard _lsg_N` | 39 + 26 | 每函数/块一次 |
| `_rf.add((GcObject**)&tmp)` | 146 | 每临时值一次 |
| `gc_safepoint()` | 19 处（每循环尾） | 每轮一次 |
| `gcConstruct<T>` | 6 处（P8 内为热循环） | 每轮一次 |

`RootFrame::Scope` 每轮构造/析构（`count()` + `truncate()`）也是纯循环的固定税。

---

## 四、bug 状态总览（相对上一轮）

### 4.1 已修复（复测通过）

| ID | 内容 | 复测 |
|---|---|---|
| BUG-F | 内置 `...` 桥接方法跳过实参类型检查 | ✅ `io.println(5)` → `argument type mismatch: expected 'string', got 'int'` |
| BUG-G | `[Any]` 列表/append 不装箱 | ✅ `any_list_pass_fun`/`any_list_append` 通过 |
| BUG-H | 用户函数返回 `Any` 生成坏 C++ | ✅ `any_return_direct`/`any_return_callable` 输出 5 |
| BUG-I | 聚合字面量内联构造导入类型漏模块限定 | ✅ `xmod_type_field`、`xm_enum_list` 通过 |
| BUG-J | `match` 导入枚举变体标签裸名 | ✅ |
| BUG-L | `s[i]` 生成坏 C++ | ✅ 改为清晰诊断 `'string' does not support indexing; use '.slice(i, i+1)'` |
| BUG-M | `string.concat` 指针/引用不符 | ✅ |
| BUG-N | 递归泛型 `Optional<Self<T>>` 的 `none()` | ✅ `recursive_generic` 通过 |
| BUG-O | 导入枚举在物化 thunk 里裸名 | ✅ `xm_enum_param` 等 3 个全过 |
| BUG-P | 本地 record impl 导入接口 → 适配器缺失 | ✅ `xm_impl_lib_iface` |
| BUG-Q | 传递导入类型错限定 | ✅ 改为 Sema 清晰报错 `undefined type 'T'`（语义收紧为不传递可见） |
| BUG-R | 导入函数赋给 `Callable` | ✅ `xm_callable_imported` 输出 6 |
| BUG-S | 导入 record impl 本地接口 | ✅ `xm_impl_local_iface_imported_rec` |
| bug-188 | 多值返回 + `Any` 装箱 | ✅ `n14_tuple_any` → `7 14 3 6`（fc2 反而编不过） |
| BUG-A | 引述展开绕过重复声明检查 → 坏 C++ | ✅ 改为 Sema 诊断 `duplicate declaration of 'y' in the same scope` / `duplicate function 'g'` |
| BUG-B | 泛型 `#type` 挂载不接受显式类型实参 | ✅ `#Container<int>{ value = 5 }` 通过 |
| BUG-D | 元数据挂到 interface 被静默接受 | ✅ 改为清晰诊断 `annotating an interface is not supported` |
| BUG-E | `for ch in "str"` 生成坏 C++ | ✅ `string_for` → `rt_len=6 ct_len=6` |

`#` 正向套件（core/reflect/annotate）在 fc3 上全部跑通（`core done` / `reflect done` / `annotate done`）。

负向诊断基线 **18/18** 通过，无诊断回归。

### 4.2 仍存在（上一轮已报，未修）

| ID | 内容 | 现状 |
|---|---|---|
| BUG-1 | 导入 record/接口 出现在**函数/方法签名** → 伪 `template<class P>` | ❌ 仍复现（`modtype/b.aura`、`xm_return_imported`、`xm_union_imported_match`、`xm_iface_param`）。只修了导入 **enum**，record/interface 未修 |
| BUG-2 | `[Interface]` 列表 | ❌ `cannot convert 'Sq*' to 'Shape'` |
| BUG-3 | 跨模块 `str(对象 impl Stringer)` | ❌ `str expects ... implementing 'Stringer'` |
| BUG-K | `throw` 自定义字段 | ⚠️ 部分修复：`path` 已可用；`code` 等任意自定义字段仍 `'struct aura_rt::Error' has no member named 'code'` |
| BUG-C | `#reflect.metadata()` 实际返回 List，与文档单对象不符 | ⚠️ 仍在（`#reflect.metadata().config` 失败；`let ms = #reflect.metadata(); ms[0].config` 才通过）。文案改为 `metadata 'Tag' cannot be mounted here: '#' member access requires a compile-time record`，仍误导 |

---

## 五、本轮新发现

### 5.0 【构建阻断】Linux 下 `aurac` 编不过：`io.cpp` 缺 `event_loop.h`

```cpp
// runtime/builtin/io.cpp:15-18（上传原样）
#ifdef _WIN32
#include "../win_iocp.h"
#include "../event_loop.h"     // ← 只在 Windows 分支
#endif
...
// :83（非 Windows 分支同样使用）
EventLoop::instance().schedule(cont);
```

```
runtime/builtin/io.cpp:83:17: error: 'EventLoop' has not been declared
```

`event_loop.h` 已是跨平台头（上一轮补的 Linux 实现），这里的 include 却仍包在 `_WIN32` 内。
修复：把 `#include "../event_loop.h"` 移出条件编译（本地构建即此改法）。

### 5.1 【回归，高】`where { T impl I }` 泛型体内调用接口方法 → 链接失败

`bug-171` 的“适配器单轨”把 impl 方法体从 `Rec::method` 成员定义迁到了
`Adapter::methodImpl`，但**泛型约束体里的调用点仍按成员调用发射**，于是 `Rec::method` 只有声明没有定义。

```aura
interface Shape { area() -> int }
type Circ = { r: int }
fun (self Circ impl Shape) area() -> int { return self.r * self.r }
fun biggest<T>(a: T, b: T) -> T where { T impl Shape } {
    if a.area() > b.area() { return a }
    return b
}
fun main(io: Io) {
    let x: Circ = { r = 3 }
    let y: Circ = { r = 5 }
    io.println(str(biggest(x, y).r))
}
```

fc3：

```
main.aura.h:33:  int32_t area();                  // struct Circ 里只有声明
main.aura.cpp:19: return _a0_0->area();           // 泛型体按成员调用
/usr/bin/ld: undefined reference to `aura_mod_main::Circ::area()'
```

fc2：**编译并输出 5**（同一份源码），故为回归。

同一回归命中 **内置接口**：`fun maxof<T>(a: T, b: T) -> T where { T impl Comparable<T> }` 内
`a.cmp(b)` ⇒ `undefined reference to 'V::cmp'`（fc2 输出 9）。即 `where` 约束下的泛型比较/接口辅助
函数这一整类写法在新版全部失效，且**不需要跨模块**（单文件即触发）。

定位建议：`DeclFun.cpp` 的 `adapterTrack` 分支要么继续发射 `Rec::method` 转发定义（
`Rec::m() { return Adapter::mImpl(this, ...); }`），要么让泛型体内 `T.method()` 在
`where { T impl I }` 命中时按 `Adapter::methodImpl` 发调用。二者取一即可；前者更小。
另注意 `struct Rec` 里仍保留了 `int32_t area();` 声明——单轨后应一并去掉，否则永远是悬空声明。

文件：`/workspace/ct_probe/edge3/n22_where_user_iface.aura`、`n20_where_comparable.aura`、
`edge2/xm_where_imported_iface/`

### 5.2 【新，中】类型推断失败时的诊断伪装成“列表元素类型”错误

两处不相干的问题共享一条误导性文案，用户会去加列表类型标注（无效）：

```aura
// ① 嵌套块内遮蔽声明，初始化引用外层同名变量（本应合法）
let x = 1
if x == 1 { let x = x + 1 }     // error: cannot infer element type from initializer; ... (e.g. let x: [int] = [])
```

```aura
// ② where 约束下调用带参接口方法并绑定/返回
fun run3<T>(a: T) -> int where { T impl Calc } { return a.apply(2) }
// error: cannot infer return value type; add explicit return type annotation (e.g. -> [int])
// 明明已经写了 -> int
```

```aura
// ③ 同上但先绑局部
let x = a.apply(k)
// error: cannot infer element type from initializer; ... (e.g. let x: [int] = [])
```

①在 fc2 同样失败（非回归），但三者都指向同一根因：**解析不到类型的表达式被当成空列表字面量**，
于是走列表推断的诊断分支。建议：推断失败时给出“无法推断表达式类型（表达式 X）”并带上真实原因
（如“`T` 上的 `apply` 未由 where 约束解析”），不要复用列表文案。

文件：`/workspace/ct_probe/edge3/n23_shadow_block.aura`、`n01_param_shadow.aura`、
`n21_where_method_params.aura`

### 5.3 【新，中】给导入 record 定义扩展方法 → 给外部 struct 定义成员

```aura
// lib.aura
pub type P = { x: int }
// main.aura
import "lib.aura"
fun (self P) bump() -> P { return { x = self.x + 1 } }
```

```
main.aura.h:11: error: definition of 'aura_mod_lib::P* aura_mod_lib::P::bump()' is not in namespace enclosing 'aura_mod_lib::P'
main.aura.cpp:   'struct aura_mod_lib::P' has no member named 'bump'
```

同时函数体里的 record 字面量发射成 `gc_alloc<P>(&P::_desc)`（`P` 裸名）。
要么支持（把扩展方法发射成本模块的自由函数 + 调用点改写），要么 Sema 明确拒绝
“不能给导入类型定义方法”。现在是放行后生成坏 C++。

文件：`/workspace/ct_probe/edge2/xm_method_return_imported/`

### 5.4 【新，中】协程化 impl 方法的签名与接口/适配器不一致

impl 方法体内只要有 await 点（`io.*`、`channel`、`sync`），方法被协程化，定义变成
`task<T>`，但接口方法与适配器 `Impl` 仍是 `T`：

```aura
interface Shape { describe(io: Io) -> string }
type Sq = { s: int }
fun (self Sq impl Shape) describe(io: Io) -> string {
    io.println("in describe")      // ← 使其成为协程
    return "sq=" + str(self.s)
}
```

fc3：

```
main.aura.h:33:  aura_rt::task<aura_rt::GcString*> describe(aura_rt::Io io);   // 成员：task<T>
main.aura.h:43:  static aura_rt::GcString* describeImpl(Sq* __owner, ...);     // 适配器：T
error: no declaration matches 'aura_rt::task<aura_rt::GcString*> ...'
```

fc2 也失败（`cannot convert 'task<GcString*>' to 'GcString*' in return`），故**非本轮回归**，
但两版都没解决。接口视图是同步的 `{fn,self}` 结构，协程方法在语义上无法直接塞进去；建议
Sema 拒绝“impl 方法体含挂起点”，或让适配器 `Impl` 也返回 `task<T>`（视图调用点 await）。

文件：`/workspace/ct_probe/edge3/n07b_impl_coro.aura`

### 5.5 【观察/低】enum 的 `impl` 声明被接受但无法使用

```aura
enum type Color = { Red, Green, Blue }
fun (self Color impl Stringer) to_string() -> string { return "Color!" }
// str(Color.Red) → error: 'str' expects a scalar, 'string', or a type implementing 'Stringer' (got 'enum Color')
```

```aura
interface Describable { describe() -> string }
fun (self Color impl Describable) describe() -> string { ... }
let d: Describable = Color.Green
// error: type mismatch: cannot assign 'enum Color' to 'interface Describable'
```

两版行为相同（非回归）。`impl` 被接受、却既不能构造接口视图、`str()` 也不认——建议 Sema 在
“enum 实现非内置接口”处直接拒绝，或补上 enum 视图/`str` 的适配器路径。

---

## 六、复现命令

```bash
CODE=/workspace/fc3/code
A=$CODE/build-rel/aurac

# 编译性能（3 次）
cd $CODE && for i in 1 2 3; do s=$(date +%s%N); $A /workspace/work/tests/.test/perf_suite.aura -G1; e=$(date +%s%N); echo "$(( (e-s)/1000000 )) ms"; done

# 运行性能（-O2）
cd $CODE && $A /workspace/work/tests/.test/perf_suite.aura -G1 && time /workspace/work/tests/.test/perf_suite.gen.exe

# 回归：where + 接口方法
cd $CODE && $A /workspace/ct_probe/edge3/n22_where_user_iface.aura -G1    # undefined reference
cd $CODE && $A /workspace/ct_probe/edge3/n20_where_comparable.aura -G1    # undefined reference

# 误导诊断
cd $CODE && $A /workspace/ct_probe/edge3/n23_shadow_block.aura -G1
cd $CODE && $A /workspace/ct_probe/edge3/n21_where_method_params.aura -G1

# 其余
cd $CODE && $A /workspace/ct_probe/edge2/xm_method_return_imported/main.aura -G1
cd $CODE && $A /workspace/ct_probe/edge3/n07b_impl_coro.aura -G1

# 负向诊断基线（应 18/18）
cd /workspace/ct_probe && AURAC=$A bash run_neg.sh
```

## 七、修复优先级建议

1. **5.1 回归**（`where { T impl I }` 链接失败）：影响泛型约束这一整类写法，且单文件即触发。
2. **BUG-1**（导入 record/interface 出现在签名）：多模块头号阻断，本轮只修了 enum。
3. **5.0 Linux 构建**：一行 include 即可。
4. **5.2 误导诊断**：影响所有推断失败场景的自查效率。
5. **5.3 / 5.4 / BUG-2 / BUG-3 / BUG-K**：按使用频率排序。

---

# 八、追加挖掘（第二批，2026-12-13 下午）

> 本节所有结论都在 fc3 上复现；标注「非回归」的项在 fc2 上同样失败。
> 探针目录：`/workspace/ct_probe/edge3/`。

## 8.1 【进程崩溃，最高】Channel 里的堆对象不被 GC 追踪 → `gc_force()` 段错误

`Channel<T>` 是普通 C++ 容器（[channel.h](file:///workspace/fc3/code/runtime/builtin/channel.h) 的
`std::deque<T> buffer_` / `senders_`），当 `T` 是 GC 指针（record/string/list）时，这些指针：

- **不是 GC 根**（标记阶段看不到）⇒ 对象可能被回收；
- **不参与 compact 更新**（移动后仍是旧地址）⇒ 悬垂指针。

只要在「元素还在通道里」时发生一次带 compact 的 major GC（`gc_force()` 即触发），
消费端取到的就是悬垂指针 ⇒ **SIGSEGV**。

```aura
type Item = { id: int }
fun main(io: Io) {
    let ch: channel<Item> = channel(2)
    sync {
        spawn (ch: channel<Item>) {
            for i in range(0, 8) {
                ch.send(Item { id = i })
                gc_force()               // ← 触发 major GC + compact
            }
            ch.close()
        }
        spawn (ch: channel<Item>, io: Io) {
            let acc = 0
            for it in ch { acc = acc + it.id }   // ← 崩溃点：it 悬垂
            io.println("sum=" + str(acc))
        }
    }
}
```

gdb 回溯（三次运行 rc 均为 139）：

```
SIGSEGV in aura_main(...)::{lambda(Channel<Item*>*, Io)#1}::operator()(...)
#1 aura_rt::EventLoop::processReady()
#2 aura_rt::EventLoop::run(task<void>&)
```

| 载荷 | 结果 |
|---|---|
| `channel<int>` | ✅ 正常（c4） |
| `channel<Item>`（record） | ❌ SIGSEGV（c5/c6） |
| `channel<string>` | ❌ SIGSEGV（c7） |
| `channel<[int]>` | ❌ SIGSEGV（c8） |
| `channel<Item>` 但**不** `gc_force` | ✅ 正常（c1） |
| record 放进**列表** + `gc_force` | ✅ 正常（c3，Array 的 `_desc` 有扫描面） |

补充：只靠自动 GC（不清空通道、生产者持续分配）跑 30000 条**未**复现（c9），说明当前
minor GC 未必搬动这些对象；但 major GC 一旦落在这个窗口就必崩，属**潜在必现**缺陷。

定位建议：`Channel<T>` 需要 GC 扫描面——两种做法：
(a) 给 `Channel` 生成 `TypeDescriptor`（元素是指针时扫描 `buffer_`/`senders_` 的 value 槽），
    并在分配处登记；
(b) 通道元素一律走 `GcRootHandle` 风格的间接槽（或把 payload 装箱成 `GcObject*` 由 GC 追踪）。

文件：`/workspace/ct_probe/edge3/m30_channel_gc_crash.aura`

## 8.2 【进程崩溃】整数除零 → SIGFPE / SIGILL，且不可捕获

```aura
fun main(io: Io) {
    try { let a = 7; let b = 0; io.println(str(a / b)) }
    catch (e) { io.println("caught=" + str(e.kind)) }
    io.println("alive")
}
```

```
$ ./n3.gen.exe ; echo $?
136          # 128 + SIGFPE(8)
```

`7 / 0` 直接 `idiv` 崩溃；`let c = a / b` 形式甚至给 SIGILL(132)。`try/catch` 接不住，
也没有任何 Aura 诊断。运行时明明有 `Error`/`make_runtime_error` 设施（`int("abc")!` 可抛
`ValueError`），除零却绕过了它。

建议：codegen 对 `/`、`%` 发射前置零检查（抛 `math_error`/`divide_by_zero`），或在文档中
明确「除零 = UB」并至少给出编译期常量零的告警。

文件：`/workspace/ct_probe/edge3/m15_div_zero.aura`

## 8.3 【坏 C++】`int()` / `float()` 收非字符串实参 → 一律按字符串解析发射

`int`/`float` 在内置声明里是**字符串解析**函数（`int(s: string, base: int = 10) throws`），
但用户自然会当数值转换用；Sema 不校验实参类型，CodeGen 直接发射 `string_to_int(x, 10)`：

```aura
fun main(io: Io) throws {
    let a = int(3.75)!      // string_to_int(double, 10)
    let b = int(true)!      // string_to_int(bool, 10)
    let c = float(5)!       // string_to_float(int)
}
```

```
error: cannot convert 'double' to 'aura_rt::GcString*'
error: cannot convert 'bool'   to 'aura_rt::GcString*'
error: invalid conversion from 'int' to 'aura_rt::GcString*'
```

这正是 BUG-F「`...` 桥接方法跳过实参类型检查」的残留通道：`int`/`float` 属「转换内建」，
走了一条不校验实参的路径。

另外暴露一个语言缺口：**没有数值型 int↔float 转换**（`int(3.5)` 被当成字符串解析）。
建议：要么让 `int(float)`/`float(int)` 成为真正的数值转换（单独内建），要么 Sema 明确拒绝
非 string 实参并提示「数值转换未提供」。

文件：`/workspace/ct_probe/edge3/m31_conv_bad_arg.aura`

## 8.4 【坏 C++】泛型函数返回泛型 record 字面量 → `gc_alloc<Box>` 丢类型实参

```aura
type Box<T> = { v: T }
fun wrap<T>(x: T) -> Box<T> { return { v = x } }
fun main(io: Io) { io.println(str(wrap(5).v)) }
```

```
error: 'template<class T> struct Box' used without template arguments
  auto* _raw = aura_rt::gc_alloc<Box>(&Box::_desc);   // 应为 gc_alloc<Box<T>>
```

单文件即可复现（非跨模块）。对照通过：`let b: Box<int> = { v = 5 }`（标注处会补实参）、
`Box<int>` 作为参数/返回值类型都正确——**只有「泛型函数体内的 record 字面量」** 丢了实参。
与 BUG-N（递归泛型 `none()` 丢 `T`）同族：字面量/构造点的类型代入只做了半截。

文件：`/workspace/ct_probe/edge3/m32_generic_literal.aura`（fc2 同样失败，非回归）

## 8.5 【坏 C++】`[int | string]` 列表字面量不把元素装箱成 union

```aura
let xs: [int | string] = [1, "a", 2, "b"]     // Array<Variant<int,GcString*>*>
```

```
error: invalid conversion from 'int' to 'aura_rt::Variant<int, aura_rt::GcString*>*'
error: cannot convert 'aura_rt::GcString*' to 'aura_rt::Variant<int, aura_rt::GcString*>*'
```

与 BUG-G（`[Any]` 列表不装箱，已修）**同一根因、不同目标类型**：列表字面量按元素自身类型
特化，忽略声明标注的 union 装箱。`let u: int | string = 1` 单值可用；放进列表就坏。
fc2 同样失败（非回归）。

文件：`/workspace/ct_probe/edge3/m17_list_union.aura`

## 8.6 【坏 C++】跨模块调用带默认参数的函数 → `too few arguments`

```aura
// lib.aura
pub fun greet(name: string, punct: string = "!") -> string { return "hi " + name + punct }
// main.aura
import "lib.aura"
greet("a")        // 只传 1 个实参
```

```
error: too few arguments to function 'aura_rt::GcString* aura_mod_lib::greet(GcString*, GcString*)'
```

C++ 侧签名不带默认值，而调用点不知道导入函数的默认参数表（`methodDefaultArgs_` 只收集本模块）。
同模块内默认参数正常。fc2 同样失败（非回归）。

文件：`/workspace/ct_probe/edge3/x06_imported_default_arg/`

## 8.7 【坏 C++】`str(path)` 不可用（Path 的 Stringer impl 不被 str 使用）

```aura
import path
let p = path.new("/tmp/a/b.txt")
io.println(p.to_string())   // ✅ /tmp/a/b.txt
io.println(str(p))          // ❌ no matching function for call to 'string_of(aura_rt::Path&)'
```

`path.aurai` 声明了 `fun (self Path impl Stringer) to_string()`，`str()` 却没走它，而是直接
`string_of(Path&)`。与 BUG-3（跨模块 `str(对象 impl Stringer)`）同族，但这里是**内置值类型**。
绕法：显式 `p.to_string()`。fc2 同样失败。

文件：`/workspace/ct_probe/edge3/m33_str_path.aura`

## 8.8 【Sema 误拒】泛型函数的 `T | string` 返回类型不接受 `T` 值

```aura
fun g<T>(x: T, ok: bool) -> T | string {
    if ok { return x }      // error: return type mismatch: expected '<T> | string', got '<T>'
    return "no"
}
```

非泛型版本（`-> int | string` 返回 int）**正常**。只有 union 成员含类型参数时 Sema 不做
「T 属于 T|string」的判定。同类问题：`str(x)` 对 `int | string` 也被拒（提示必须 match 后取具体类型，
这条可接受；但返回位应放行）。

文件：`/workspace/ct_probe/edge3/m23_generic_union_ret.aura`（fc2 同样失败）

## 8.9 【反射】`reflect.call` 无法调用顶层自由函数

`reflect.call(owner, name, args)` 内部拼 `owner + "." + name` 去匹配符号名；而自由函数在
符号表里是**裸名**（实测 `{ "target", ... }`，方法才是 `"Sq.area"`），于是：

```aura
reflect.call("", "target", [3, 4])     // err: reflect.call: symbol not found: .target
reflect.call("main", "target", [3, 4]) // err: ... symbol not found: main.target
```

`reflect.invoke(entry, args)` 正常（实测 7）；方法 `reflect.call("Sq","area",[sq])` 正常（实测 25）。
即：**只要函数没有元数据（拿不到 Entry），就无法经反射调用**。

建议：owner 为空串时按裸名匹配；或符号表给自由函数也存 `模块名.函数名` 别名。

文件：`/workspace/ct_probe/edge3/m21_reflect_full.aura`

## 8.10 【诊断，低】零参注解器省略括号 → 报「'#const' 引用未定义」

```aura
#Outer            // error: '#const' reference '#Outer' is not defined
fun work() -> int { return 1 }
```

写成 `#Outer()` 即可。注解器带参数时（`#Logged(tag="db")`）不会歧义，零参时被解析成 `#const`
引用，错误文案指向 `#const`，用户很难联想到「注解器要加括号」。建议：在该位置识别注解器名
并提示 `did you mean '#Outer()'?`。

文件：`/workspace/ct_probe/edge3/m22_annotator_compose.aura`（改成 `#Outer()` / `#Inner()` 后
叠加两个注解器正常，输出 31）

## 8.11 【进程崩溃】深递归约 20 万层 → SIGSEGV，无任何诊断

```aura
fun deep(n: int) -> int {
    if n <= 0 { return 0 }
    return 1 + deep(n - 1)
}
fun main(io: Io) { io.println(str(deep(200000))) }
```

| n | 结果 |
|---|---|
| 1,000 | ✅ 1000 |
| 50,000 | ✅ 50000 |
| 200,000 | ❌ rc=139（SIGSEGV，无输出、无错误信息） |
| 1,000,000 | ❌ rc=139 |

编译期递归有 256 层上限且报 `compile-time call depth exceeded`（README §17），**运行期没有任何
栈深度守卫**。既然运行时连 `IndexError`/`ValueError` 都能抛，栈耗尽也应给出
`StackOverflowError`（或至少 stderr 诊断），而不是裸 SIGSEGV。

文件：`/workspace/ct_probe/edge3/m34_deep_recursion.aura`

## 8.12 【Sema】用户接口的「自由泛型」方法无法调用；显式 `<U>` 又不允许

内置 `Iterator<T>` 用「自由泛型」声明：

```aura
interface Iterator<T> {
    next() -> Optional<T>
    map(f: fun(T) -> U) -> Iterator<U> ...   // U 未声明，靠推断
}
```

用户照抄这个形状就不可用：

```aura
interface Mapper { map(f: fun(int) -> U) -> U }
type Sq = { s: int }
fun (self Sq impl Mapper) map(f: fun(int) -> U) -> U { return f(self.s) }
fun main(io: Io) {
    let m: Mapper = a
    m.map(fun(x: int) -> string { return "v" + str(x) })   // ← 这里
}
// error: argument type mismatch: expected 'string', got '<U>'
```

`U` 没有从闭包返回值推断出来。而改写成显式泛型参数 `map<U>(...)` 则**解析期就报错**：

```
error: expected '(' after method name in interface (got "<")
error: expected parameter name (got "<")
```

即：接口方法两种泛型写法各缺一半——「自由泛型」能声明不能推断，「显式泛型」根本不能声明。
内置 `Iterator` 之所以能用，是因为它们走 C++ 桥接（`...`），不经过这条推断路径
（`ifaceHasClosureAdapter` 明确把含自由泛型的方法排除在适配器之外）。
净效果：**用户无法自定义 Iterator 风格的接口**。

文件：`/workspace/ct_probe/edge3/m35_free_generic_iface.aura`

## 8.13 本批覆盖且**通过**的面（无 bug，供回归参考）

| 探针 | 覆盖点 | 结果 |
|---|---|---|
| `m01_list_mut` | 列表 `pop`/`pop(idx)`/`remove`/`insert` | ✅ `40 10 20 len=2 sum=129` |
| `m02_string_append_overload` | `string.append(int/float/bool)` 三个重载 | ✅ |
| `m03_continue` | `continue` + 嵌套 `break` | ✅ `odd_sum=25 found=32` |
| `m05_union3` | 三成员 union + match | ✅ |
| `m06_nested_optional` | `Optional<Optional<int>>` | ✅ |
| `m07_optional_record` | `Optional<record>` + unwrap | ✅ |
| `m08_record_fun_field` | record 字段是函数类型 | ✅ |
| `m09_record_iface_field` | record 字段是接口视图 | ✅ 16 |
| `m10_explicit_type_args` | 显式泛型实参 `id<int>(5)`、`pair<int>(3)` | ✅ |
| `m14_list_slice_record` | 记录列表 `slice` | ✅ |
| `m16_generic_record_method` | 泛型 record 的方法 | ✅ `3,4 xy` |
| `m18_match_optional_record` | `match Optional<record>`（`P p` / `None`） | ✅ `p=7 none` |
| `m22`（修正后） | 两个注解器叠加、`target.func()` | ✅ 31 |
| `m25_string_unicode` | UTF-8 `len`/`slice`/`==`/`<` | ✅ |
| `m27_ct_recursion` | `#fun` 递归 + `#const` | ✅ `f5=120 s10=55` |
| `x01` | 导入 enum 上的方法 | ✅ |
| `x02` | 导入接口的**默认方法** + 视图 | ✅ `area=25` |
| `x03` | 两个模块定义**同名 type**，各自使用 | ✅ 1（按 import 解析） |
| `x04` | 循环 import | ✅ 清晰拒绝 `circular dependency detected` |
| `x05`（改后） | 导入泛型 record 的显式实例化 `Box<P>` | ✅（除 8.4 的泛型字面量） |
| `o1/o2/o3` | 列表越界 `xs[5]`、`xs[-1]`、`pop(9)` | ✅ 均抛 `IndexError: index out of range`（不崩） |
| `o4` | record `impl Iterator<int>` + `for v in r` | ✅ `sum=6` |
| `p1b` | 自定义 Iterator 走 `map/collect`（显式转 `Iterator<int>` 视图） | ✅ `mapped=20 len=5` |
| `o5` | `channel(0)` 无缓冲 + spawn 收发 | ✅ `got=1` |
| `p4` | 嵌套泛型 `Box<Box<int>>` | ✅ 7 |
| `p5` | `match` 字符串常量 + 通配 | ✅ `10-1` |
| `q1` | record 作为实参隐式转接口视图 | ✅ 9 |
| `lk` | `lock (m) { ... }`（sync.Mutex 的文档用法） | ✅ `in lock / after` |
| `r2` | 函数返回接口视图 | ✅ 16 |
| `r5` | `s.slice(3,100)` 越界 | ✅ 运行期报 `slice: out of range (...)` |
| `m30` 对照 | `channel<int>` + `gc_force` | ✅ 正常（int 非指针） |

## 8.14 更新后的优先级

| 级别 | 项 |
|---|---|
| **P0** | 8.1 channel + GC 段错误；8.2 除零崩溃；5.1 `where {T impl I}` 回归 |
| **P1** | BUG-1（签名里的导入 record/interface）；8.3 `int/float` 实参不校验；8.4 泛型字面量丢实参 |
| **P2** | 8.5 union 列表装箱；8.6 跨模块默认参数；5.0 Linux 构建；5.2 误导诊断；8.11 深递归 SIGSEGV |
| **P3** | 8.7 `str(path)`；8.8 泛型 union 返回；5.3/5.4；8.9 reflect.call；8.10 注解器括号；8.12 用户接口自由泛型 |

---

# 九、追加挖掘（第三批：词法 / 运算符 / 语义校验）

> 全部在 fc3 复现；探针在 `/workspace/ct_probe/edge3/`（`t*` 前缀）。

## 9.1 【坏 C++】`|>` 管道运算符完全未实现（文档却列为运算符）

`02-lexical.md` §2.4 把 `|>` 列为第 8 级运算符，Parser 也有完整的 `parsePipe`，但：

```cpp
// src/CodeGen/ExprAccess.cpp:638
std::string CodeGenerator::genPipeExpr(const PipeExpr& e, bool isCoroutine) {
    // x |> f(y) → f(x, y) 或 f(x)
    // 简化：暂不支持，直接展开
    (void)e; (void)isCoroutine;
    return "/* pipe_expr */";        // ← 原样返回一条 C++ 注释
}
```

同时 Sema 的类型也是错的（取**右侧**类型，即函数类型）：

```cpp
// src/Sema/Checker/ExprInferMisc.cpp:482
std::unique_ptr<SemType> SemAnalyzer::inferPipe(const PipeExpr& e) {
    auto _ = inferExpr(*e.left);
    return inferExpr(*e.right);      // ← 结果类型 = 管道右侧的函数类型
}
```

```aura
fun double(x: int) -> int { return x * 2 }
fun main(io: Io) {
    let a = 5 |> double        // a 被推断成 (int)->int
    io.println(str(a))
}
// error: 'str' expects a scalar, 'string', or a type implementing 'Stringer' (got '(int) -> int')
```

把类型错误绕过去后（`let c: Callable = a`）露出真正产物：

```cpp
auto a = /* pipe_expr */;      // error: expected primary-expression before ';' token
```

结论：任何 `|>` 用法都编不过，且首个报错指向无关位置。建议：要么实现（`f(x)` / `f(x, y)`），
要么在 Sema 直接拒绝 `'|>' is not supported yet`，并从文档运算符表中移除。

文件：`/workspace/ct_probe/edge3/t01_pipe.aura`

## 9.2 【坏 C++】`throw` 非 record 值 → 生成 `_e.file` 等成员访问

```aura
fun main(io: Io) throws {
    try { throw 5 } catch (e) { io.println("caught") }
}
```

```
error: request for member 'file' in '_e', which is of non-class type 'int'
error: request for member 'line' in '_e', which is of non-class type 'int'
```

Sema 放行 `throw <任意表达式>`，CodeGen 仍按 `Error` 结构发射 `file`/`line`/`stack` 访问。
建议：`throw` 的实参必须是 `{ kind = ..., message = ..., ... }` 记录字面量，否则给
`throw operand must be an error record`。

文件：`/workspace/ct_probe/edge3/t15_throw_nonrecord.aura`

## 9.3 【坏 C++】`for x in <不可迭代值>` → codegen 解引用标量

```aura
for x in 5 { io.println(str(x)) }
// error: invalid type argument of unary '*' (have 'int32_t')
```

Sema 不做「可迭代性」校验（`int` 不是 Iterator/列表/channel/字符串），CodeGen 对操作数直接
`*operand`。建议 Sema 在 for-in 处校验元素来源类型。

文件：`/workspace/ct_probe/edge3/t21_for_noniter.aura`

## 9.4 【语义不一致】`match Optional<T>` 不做穷尽检查，静默落空

枚举 / union 的穷尽检查是好的：

```
error[E014]: match is not exhaustive: not all variants are covered     // match_not_exhaustive.aura
```

但 `Optional<T>` 不会：

```aura
type P = { x: int }
fun find(ok: bool) -> Optional<P> { if ok { return some(P { x = 7 }) } return none() }
fun main(io: Io) {
    match find(false) {
        P p => { io.println("p=" + str(p.x)) }
    }
    io.println("fell through")
}
// 编译通过；运行输出 "fell through"（none 分支被静默跳过，无诊断）
```

同一个 `match` 语法，`int | None`（折叠成 Optional）在 `union_none_fold` 里用 `if not a.is_none()`
绕过、不加 `None` 分支也不报错。建议：Optional 也参与穷尽检查（缺 `None` 分支报 E014）。

文件：`/workspace/ct_probe/edge3/t13_match_not_exhaustive_opt.aura`

## 9.5 【坏 C++】union 重复成员未归一化 → `ValueVariant<int, int>`

```aura
let u: int | int = 1            // Sema 接受，类型保留为 "int | int"
match u { int n => { io.println(str(n)) } }
// error: conversion from 'int' to non-scalar type 'aura_rt::ValueVariant<int, int>' requested
```

`A | A` 应折叠为 `A`（或报重复成员）。现在既没归一化，也没诊断，进入 match 就生成非法
`ValueVariant<int,int>`。`str(u)` 也会报 `got 'int | int'`。

文件：`/workspace/ct_probe/edge3/t16_union_dup.aura`、`t23_union_dup_match.aura`

## 9.6 【观测】`str(float)` 固定 6 位有效数字，信息静默丢失

```aura
io.println(str(1.0))                 // 1
io.println(str(0.1 + 0.2))           // 0.3     ← 但 (0.1+0.2) == 0.3 为 false
io.println(str(1.0 / 3.0))           // 0.333333
io.println(str(123456789.5))         // 1.23457e+08
io.println(str(1.23456789012345))    // 1.23457
```

即 `%g` 风格 6 位精度。作为语言**唯一的**数值转字符串入口，这会：
- 让 `str(x)` 不能用于回读/往返（`float(str(x)) != x`）；
- 打印两个不相等浮点数得到相同文本（`0.1+0.2` 与 `0.3`）。

文档未说明精度策略。建议：至少提供 `str(x, digits)`，或默认用可往返的最短表示（如 17 位/`to_chars`）。

文件：`/workspace/ct_probe/edge3/t09_float_fmt.aura`

## 9.7 【诊断，低】非法转义静默接受；未闭合字符串报无关错误

```aura
io.println("bad\qescape")      // 编译通过，原样输出 "bad\qescape"（反斜杠保留）
```

文档 §2.3 只承诺 `\n \t \\ \"` 四种转义；未知转义 `\q` 既不报错也不保留语义（`\q` 被当成
`\` + `q`），容易掩盖手误（如 `\d`、`\s`）。

未闭合字符串同样没有专门诊断：

```aura
io.println("unterminated)
// error: expected ')' after method arguments
```

建议：词法阶段对未知转义报 `unknown escape sequence '\q'`；EOF 前未闭合字符串报
`unterminated string literal`。

文件：`/workspace/ct_probe/edge3/t10_bad_escape.aura`、`t11_unterminated.aura`

## 9.8 【观测】`spawn` 体不能声明 `throws`

```aura
spawn (io: Io) throws { throw { kind = "boom", message = "x" } }
// error: expected '{' after spawn parameters (got "throws")
```

不加 `throws` 时 `throw` 又被拒（`'throw' used in non-throwing function`）。即**子协程内无法
抛异常**（只能自己 try/catch 吞掉）。这与「sync/spawn 是语言核心并发原语」的定位不太匹配，
建议文档明确此限制，或支持 `spawn ... throws`（未捕获异常交给事件循环统一上报）。

文件：`/workspace/ct_probe/edge3/t08_throw_in_spawn.aura`

## 9.9 本批覆盖且**通过**的面

| 探针 | 覆盖点 | 结果 |
|---|---|---|
| `t02_compound_assign` | `+= -= *= /= %=` | ✅ 2（逐步验算正确） |
| `t03_escapes` | `\t \n \" \\` 与 `.len()` | ✅ `a^Ib` / 两行 / `len=3` |
| `t04_numeric_literals` | `0xFF`、`2147483647`、`-42` | ✅ `255 2147483647 -42` |
| `t05_precedence` | 算术/比较/`not`/`and` 优先级 | ✅ `14 20 -5 5 false true` |
| `t06_record_eq` | 未实现 Comparable 的 `==` | ✅ 清晰诊断（要求 impl Comparable） |
| `t07_alias_mutation` | record 赋值别名 + 字段修改 | ✅ `a=9 b=9`（引用语义一致） |
| `t13` 的 some 分支 | `match Optional<record>` 命中 | ✅ `1` |
| `t17_optional_union` | `Optional<int \| string>` + `none()` | ✅ |
| `t18_method_overload` | 同名方法不同元数 | ✅ 明确拒绝（方法不支持重载） |
| `t19_impl_missing_method` | 接口少实现一个方法 | ✅ 明确点名缺失方法 |
| `t20_impl_unknown_iface` | impl 未声明接口 | ✅ `interface 'NoSuch' not found` |
| `t22_comparable_missing_cmp` | Comparable 缺 `cmp` | ✅ 明确点名 |
| `u1/u3` | `let`/字段赋值类型不符 | ✅ `assignment type mismatch` |
| `u2/u5` | 函数实参个数不符 | ✅ `expects 1 arguments, got 0/2` |
| `t14_while_nonbool` | `while` 条件非 bool | ✅ 清晰诊断 |

## 9.10 第三批小结（优先级并入总体）

| 级别 | 新增项 |
|---|---|
| **P1** | 9.1 `\|>` 未实现（文档承诺 + 坏 C++）；9.2 `throw` 非 record 坏 C++；9.3 `for` 非可迭代坏 C++ |
| **P2** | 9.4 Optional 的 match 无穷尽检查（静默落空）；9.5 union 重复成员坏 C++；9.11 send-after-close 静默丢数据 |
| **P3** | 9.6 `str(float)` 精度；9.7 转义/未闭合字符串诊断；9.8 spawn 不能 throws；9.12 `str(enum)`；9.13 int/float 空白裁剪 |

## 9.11 【语义】向已关闭 channel `send` → 静默丢弃（无异常/诊断）

`send_awaiter::await_ready` 第一行就是 `if (ch->closed_) return true;`（[channel.h:68](file:///workspace/fc3/code/runtime/builtin/channel.h#L68)）
⇒ 已关闭的通道上 `send` **静默成功返回**，值被丢弃：

```aura
let ch: channel<int> = channel(2)
ch.send(1)
ch.close()
ch.send(2)                 // 静默丢弃，无任何提示
io.println(str(ch.receive()))    // 1
let n = 0
for v in ch { n = n + 1 }
io.println("rest=" + str(n))     // 0（2 消失了）
```

spawn 场景同样：

```aura
ch.close()
spawn (ch: channel<int>, io: Io) { ch.send(42); io.println("send done") }
// 输出 "send done"，但 for v in ch 收到 0 条
```

Go 在「向已关闭通道发送」时 panic；Aura 静默丢数据。生产者在错误时机 `close()` 时，
消费端**少收数据却完全无感**（连 counter 都不会异常）。建议：send 到已关闭通道抛
`RuntimeError: send on closed channel`（或至少 stderr 告警）。对照正常面：close 幂等（双重 close 正常）、
close 后 buffer 仍可排空（先 send 两条再 close，仍能 recv 10/20）、`for v in ch` 在关闭后正常结束。

文件：`/workspace/ct_probe/edge3/t24_send_after_close.aura`

## 9.12 【可用性】枚举值无法字符串化

```aura
enum type Color = { Red, Green, Blue }
io.println(str(Color.Red))
// error: 'str' expects a scalar, 'string', or a type implementing 'Stringer' (got 'enum Color')
```

`str` 拒绝枚举；同时（§5.5 / 9.x）`impl Stringer` 声明了也不被 `str` 使用。文档（03-types §3.2）
只说「match 按变体穷尽匹配」，没提供 `.name()` 之类的变体名读取（运行期只能经
`reflect.type("Color").variants()`）。净效果：**打印枚举只能手写 match + 字符串**，而这恰恰是
日志/调试最常用的操作。建议：`str(enum)` 直接返回变体名（无关联值）或 `类型.变体`。

文件：`/workspace/ct_probe/edge3/t26_enum_str.aura`

## 9.13 【与文档不符】`int()`/`float()` 的空白裁剪不对称

`builtins/builtin.aurai` 第 4 行明确「int/float/str 语义对齐 Python 3」。实测：

| 表达式 | Python 3 | Aura |
|---|---|---|
| `int(" 42")` | 42 | ✅ 42 |
| `int("42 ")` | 42 | ❌ ValueError |
| `float(" 3.5 ")` | 3.5 | ❌ ValueError |

即只裁了**前导**空白，尾部空白导致解析失败。对从文件/输入读来的数字（常见带 `\r\n` 或行尾空格）
很容易误伤，且报错是 `ValueError`，用户很难想到是尾部空格。建议两边都 trim（或文档改为
「仅忽略前导空白」）。

文件：`/workspace/ct_probe/edge3/t25_int_trim.aura`

## 9.14 本批（channel / 解析 / 枚举）覆盖且**通过**的面

| 探针 | 覆盖点 | 结果 |
|---|---|---|
| `ch2` | 双重 `close()` | ✅ 幂等 |
| `ch3` | close 后 buffer 仍可排空 | ✅ `10 / 20` |
| `ch4` | 关闭空通道上 `for v in ch` | ✅ 0 次迭代 |
| `ch6` | cap=1、5 条 send + close（挂起 sender 配对） | ✅ `n=5 sum=10`（不丢） |
| `sf` | `sync for(max=0)` / `max=99` | ✅ 都得到 10 |
| `lg` | 5000 节点 `Optional<Node>` 链表 + 周期 `gc_force()` | ✅ `cnt=5000 sum=12497500` |
| `e2` | `none().unwrap()` | ✅ 干净报 `[RuntimeError] unwrap on None`（rc=1） |
| `e4` | `int("")` / `int("12abc")` | ✅ 均 `ValueError` |
| `pv/pv2` | `int("+5"/"-5")`、`int("0b101", 2)` | ✅ `5 / -5 / 5` |




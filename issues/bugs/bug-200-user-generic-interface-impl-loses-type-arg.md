---
type: bug_report
module: src/CodeGen（impl 适配器生成的接口 C++ 类型名）
sub_module: 用户定义泛型接口 + 具体类型实参作 impl ⇒ CodeGen 丢失模板实参 `Cmp<Point>` → `Cmp`
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 批 16 的 `n5_impl_concrete_arg` 反控探针实测（子 Agent 报 rc=0，Lead 复验 rc=1）
fixed_date: 2026-12-13
fixed_by: 批 17（CodeGen 的 `<View>Box` 补模板实参）
related_issues:
  - bug-198（批 16 修 Parser 级联；本条是同一探针暴露出的 **CodeGen 层**真缺陷，与 Parser 无关）
  - bug-192/193（接口视图装箱，同属「接口 C++ 形态」族）
  - bug-171（接口适配器单轨）
tags:
  - codegen
  - generic
  - interface
  - impl
---

# [x] bug-200 —— 用户泛型接口作 impl 时丢失类型实参（`Cmp<Point>` → `Cmp`）

> **一句话摘要**：`fun (self Point impl Cmp<Point>) cmp(...)`（`Cmp<T>` 是**用户定义**的泛型接口）
> Sema 放行，CodeGen 生成的适配器里是 `Cmp v;` —— **模板实参 `<Point>` 丢了** ⇒ g++：
> `invalid use of template-name 'Cmp' without an argument list`。

## 1. 现象（实测，2026-12-13）

```aura
// scripts/_tmp/b16/n5_impl_concrete_arg.aura
interface Cmp<T> {
    cmp(other: T) -> int
}

type Point = { x: int }

fun (self Point impl Cmp<Point>) cmp(other: Point) -> int { return self.x - other.x }

fun main(io: Io) { io.println("ok") }
```

`aurac` ⇒ Sema **零诊断**，到 g++：

```
n5_impl_concrete.cpp:15:3: error: invalid use of template-name 'Cmp' without an argument list [-Wtemplate-body]
   15 |   Cmp v;
```

## 2. 对照实验（三条，已实测）

| # | 形态 | 结果 | 判定 |
| :-: | :-- | :-- | :-- |
| 1 | 用户泛型接口 + **具体实参** `impl Cmp<Point>` | Sema 放行 → g++ `Cmp v;` 炸 | **本条缺陷** |
| 2 | 用户泛型接口 + **泛型形参** `impl Cmp<T>`（receiver `Box<T>`） | Sema **明确报** `generic type 'Box' cannot implement interface in v1 (adapter generation unsupported)` | **已知 v1 限制，有清晰诊断** ✅ |
| 3 | **内置**泛型接口 `impl Comparable<Point>` | rc=0，运行输出 `gt` | ✅ 正常（走 runtime 手写视图路径） |

⇒ 缺的正是 **①「非泛型 record 实现带具体实参的用户泛型接口」** 这一格：
它既没命中 ② 的 v1 限制诊断（因为 receiver `Point` 不是泛型类型），
也不像 ③ 那样有 runtime 手写视图兜底。

## 3. 根因（待细查，方向明确）

CodeGen 生成 impl 适配器时用的接口 C++ 类型名**只取了 `implInterface`（裸名 `Cmp`）**，
没有把 `MethodDecl` 上的 **`implTypeArgs`**（`Cmp<Point>` 里的 `<Point>`）拼进去。

证据：产物里是 `Cmp v;`（裸模板名），不是 `Cmp<Point> v;`。

⇒ 修法方向：生成处按 `implInterface + <implTypeArgs...>` 拼完整 C++ 类型名
（注意 `implTypeArgs` 也要经 `mapType` 解析成 C++ 名，不能直接拼源码文本）。

## 4. 为什么值得修（不是边角）

`question.txt:435` 的原始例子就是 `fun (self Point impl Comparable<Point>) cmp(...)` 这种写法，
只是那里用的是**内置**接口。用户一旦定义**自己的**泛型接口（`Cmp<T>` / `Serializer<T>` 等），
就会踩到本条 —— 而 Sema **毫无提示**，错误信息（`invalid use of template-name`）也指不到病因。

## 5. 附带：这个探针暴露的流程问题（写给后续批次）

批 16 的子 Agent 报告 `n5 ⇒ rc=0 / cpp=True`，实测 **rc=1**。
差异原因：`aurac --cpp X.cpp`（**不带 `-o`**）只生成 C++、**不调 g++** ⇒ rc=0 且 cpp 存在。
⇒ **「cpp=True」不等于「能编译」**。判据必须是「带 `-o` 跑到链接完成」或「单独调 g++」。

## 6. 验收标准（修本条时）

| 探针 | 期望 |
| :-- | :-- |
| `scripts/_tmp/b16/n5_impl_concrete_arg.aura` | rc=0，运行输出 `ok` |
| 用户泛型接口 + 泛型形参 `impl Cmp<T>` | 维持既有 `generic type ... cannot implement interface in v1` 诊断（不变成坏 C++） |
| 内置 `impl Comparable<Point>` | 维持 rc=0 / `gt` |
| 嵌套实参 `impl Cmp<Box<int>>` | 按实测定，回报说明 |
| `aura_tests` | 全绿（当前 2106） |
| md5 | 零新增漂移 |

## 7. 备注

- 本条**不是**批 16 的回归：批 16 只改 `src/Parser/DeclParser.cpp` 的 receiver 段（单个 hunk，
  `@@ -973,12`），impl 段一字未动；本条在 CodeGen 层。
- n5 这个探针**不是**「impl 具体类型实参合法」的有效反控 —— 它从来就没通过过。
  批 16 红线 #2 的有效反控应改用：`builtins/path.aurai:22` 的 `Path impl Stringer`（非泛型接口）
  与 `Point impl Comparable<Point>`（内置泛型接口，实测 `gt`）。

---

## 7. 修复记录（2026-12-13，批 17）

### 7.1 🔴 根因修正（**与本笔记 §3 和简报 §2.1 的判断相反**）

§3 的假设是「生成 impl 适配器时只用了 `implInterface` 裸名，没拼 `implTypeArgs`」。
**实测不是。** 看修前的产物（`aurac --cpp` 生成的 `n5_impl_concrete_arg.cpp`）：

```cpp
struct PointCmp final : aura_rt::GcObject {
  Point* owner;
  static Cmp<Point*> view(PointCmp* o) { return {&cmpFn, o }; }   // ← 这里**是对的**！
  ...
};
```

⇒ impl 适配器的接口类型名**早就带实参了**（`implTypeArgs` 经 `mapType` → `Cmp<Point*>`，
`CodeGen.cpp:629-633` 就已经把 `implTypeArgs` 收集进 `interfaceImplementations_`）。

**真正丢实参的是另一处 —— 接口视图的 GC 装箱结构 `<View>Box`**（批 10 / bug-192 新增，
`src/CodeGen/DeclGen.cpp:452-464`）：

```cpp
// 修前产物（坏）
template<typename T>
struct CmpBox final : aura_rt::GcObject {
  Cmp v;                                                     // ← 裸模板名
  static const size_t _o[] = { offsetof(CmpBox, v) + offsetof(Cmp, self) };   // ← 同上
  ...
};
```

g++ 的报错行 `Cmp v;` 出自这里，与 `impl` 毫无关系 ——
**只要文件里出现一个用户泛型接口**，它的 `Box` 就是坏的（哪怕没有任何 impl）。

### 7.2 修法

`DeclGen.cpp` 的 box 生成段：box 是模板（`tprefix` 非空）时，成员类型与 `offsetof`
的类型名都要带上**自己的**模板实参；实参就是 `decl.typeParams`（box 的 `tprefix` 与视图同源）。

```cpp
std::string targs;                       // "<T>" / "<A, B>" / 空
if (!decl.typeParams.empty()) { targs = "<"; ...; targs += ">"; }
h << tprefix << "struct " << boxName << " final : aura_rt::GcObject {\n";
h << "  " << name << targs << " v;\n";
h << "    static const size_t _o[] = { offsetof(" << boxName << ", v) + offsetof("
  << name << targs << ", self) };\n";
```

📐 **不是新发明**：runtime 侧 `runtime/builtin/interfaces.h:171-175` 的 `ComparableBox`
就是这个形态 —— `Comparable<T> v;` + `offsetof(Comparable<T>, self)`，那里注释已明说
「`offsetof(Comparable<T>, self)` 是**依赖类型**上的偏移 ⇒ 延到实例化期求值，
与 `iterator.h:149` 同款」。本批让 CodeGen 与 runtime **单源同款**。

⚠️ 非泛型接口 `targs` 为空 ⇒ 产物与修前**逐字一致**（单测 `NonGenericIfaceViewBoxUnchanged` 锁死）。

### 7.3 验收（**全部带 `-o` 跑到链接 + 实跑**）

| # | 探针 | 修前 | 修后 |
| :-: | :-- | :-- | :-- |
| 1 | `n5_impl_concrete_arg`（用户泛型接口 + 具体实参） | 假绿 rc=0；g++ `invalid use of template-name 'Cmp'` | **rc=0 / cpp=True / exe=True / 运行输出 `ok`** |
| 2 | `i2_v1_generic_impl`（`impl Cmp<T>`，receiver `Box<T>`） | Sema 报 v1 限制 | **维持 1 条** `generic type 'Box' cannot implement interface in v1 (adapter generation unsupported)`，cpp=False |
| 3 | `i3_builtin_generic_impl`（内置 `Comparable<Point>` + 比较） | rc=0 `gt` | **rc=0 / exe=True / 输出 `gt`** |
| 4 | `i1_nested_iface_arg`（嵌套实参作接口实参 `impl Cmp<Box<int>>`） | 未测过 | **rc=0 / exe=True / 输出 `ok_nested`**（box 修复的附带收益：嵌套实参经 `mapType` 本就能解析） |
| 5 | `i4_non_generic_omit`（非泛型 `fun (self Point)`） | rc=0 `7` | **rc=0 `7`** |
| 6 | `n6_legal_forms` | rc=0 `10` | **rc=0 `10`** |
| 7 | `u_l1_builtin_iface`（`Path impl Stringer` 路径） | 5 | **5** |
| 8 | `u_l1_view_param` / `b171_iface_direct` | 105 / 11 | **105 / 11** |
| 9 | `aura_tests` | 2106/2106/0 | **2111/2111/0** |

### 7.4 关于 §5「cpp=True 不等于能编译」的补充

本批建立并全程使用正确判据：

```powershell
& .\build\aurac.exe <src> --cpp X.cpp -o X.exe    # 带 -o ⇒ 调 g++ 并链接
if (Test-Path X.exe) { & X.exe }                   # 再实跑一次
```

`aurac <src> --cpp X.cpp`（**不带 `-o`**，或带 `-S`）只生成 C++、不调 g++ ⇒ 恒 rc=0
⇒ 会漏掉「产物坏」类缺陷。`probe14.py` 等价（aurac `-S` + 自己调 g++ + 运行）。

### 7.5 遗留

1. **`offsetof(依赖类型, 成员)` 依赖编译器扩展**：本形态在 GCC 下可用（runtime 侧已在用），
   但严格标准下对非标准布局（`GcObject` 派生）属于未定义行为。既有 5+ 处同款，本批不改变现状。
2. 用户泛型接口的 **v1 限制**（`impl Cmp<T>` + 泛型 receiver）**仍然存在**，
   本批按红线 #4 一个字没动 —— 那是需要 CodeGen 新增「模板适配器」的功能，不是本条。
3. 本条与 impl **无关**这件事说明：`n5` 这个探针名字（`impl_concrete_arg`）起得有误导性，
   真正的触发条件只是「**声明了一个用户泛型接口**」。

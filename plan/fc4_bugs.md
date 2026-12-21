# Aura fc4 缺陷说明（35 项新发现 + N-04 误报撤回）

> 基线：`/workspace/fc4/code`（2026-12-14 源码），Linux / g++ 13.3，`-O2` 本地构建
> （81 aurac TU + 19 runtime TU，0 error，链接成功）。
> 复现包：**`fc4_repro.zip`**（66 个 `.aura` / 35 个缺陷目录 + 7 个遗留对照目录，目录编号与本文 N-xx 一一对应，内含 README.txt）。
> N-04（`Optional`/union `==` 按指针比较）经 READMEs 核对为**误报**，已撤回，有效部分并入 N-11。
> 编译：`cd /workspace/fc4/code && ./build-rel/aurac <file>.aura -G1` → 同目录 `<stem>.gen.exe`。

## 汇总

| ID | 级别 | 形态 | 一句话 | 复现目录 |
|---|---|---|---|---|
| N-01 | **P0** | 崩溃 | 挂起协程的 channel awaiter 存裸 `Channel*`，major GC 搬移后失效 → SIGSEGV | `01_channel_awaiter_crash` |
| N-02 | **P0** | 卡死 | `range(start>end)` → 死循环（`std::views::iota` 用 `!=` 终止） | `02_range_reverse_hang` |
| N-03 | **P0** | 崩溃 | `string.slice` 越界 → 打印后 SIGABRT，`try/catch` 接不住 | `03_string_slice_abort` |
| ~~N-04~~ | — | **误报·撤回** | `Optional`/union 的 `==` 按身份比较 —— 文档 §17.3.2 明确如此，非缺陷 | 已移除（并入 N-11） |
| N-05 | **P1** | 误拒 | `where { T impl I }` 对**多方法接口**误报 does not implement | `05_where_multi_method_iface` |
| N-06 | **P1** | 坏 C++ | `where` 体内直接调接口方法（`cmp`）→ 链接失败 | `06_where_generic_iface_cmp` |
| N-07 | **P1** | 静默错值 | `bool` 与 `int` 的 `==` `<` 静默放行：`1<2<3` 得 true | `07_bool_int_compare` |
| N-08 | P2 | 坏 C++ | `channel<接口视图>` 元素转换/取值都错 | `08_channel_iface_view` |
| N-09 | P2 | 坏 C++ | `channel<union>` 元素未装箱成 Variant | `09_channel_union` |
| N-10 | P2 | 坏 C++ | `A\|B`（双 record）返回非首成员字面量 → 按首成员类型生成 | `10_record_union_literal` |
| N-11 | P2 | 坏 C++ | union 与具体值比较（`u != 2`）→ 指针/整数比较 | `11_union_vs_value_compare` |
| N-12 | P2 | 坏 C++ | 协程化 impl 方法（体内含 `io.*`）→ `task<T>` 与声明不匹配 | `12_coroutine_impl_method` |
| N-13 | P3 | 诊断 | `str(Optional<enum>.unwrap())` → `got 'auto'` | `13_str_optional_enum` |
| N-14 | P3 | 诊断 | 泛型 enum 报 `undefined type 'T'`（文档承诺专属文案） | `14_generic_enum_diag` |
| N-15 | P3 | 命名 | 单文件模式 `fun div(...)` 与 libc 全局符号冲突 | `15_single_file_libc_name` |
| N-16 | P3 | 能力缺口 | 没有 float→int 数值转换（`int(3.7)` 被当字符串解析） | `16_no_float_to_int` |
| N-17 | P3 | 能力缺口 | `str(接口视图)` 被拒，无替代格式化入口 | `17_str_iface_view` |
| N-18 | P3 | 诊断 | `sync.Channel<int>(cap)` 写法报「overloaded; value form not supported」 | `18_sync_channel_ctor` |
| N-19 | **P2** | 静默错值 | 整数字面量超 int32 静默回绕：`2147483648` → `-2147483648`（`#()` 同形，文档承诺 `integer overflow`） | `19_int_literal_wrap` |
| N-20 | **P2** | 坏 C++ | 显式类型 record 字面量作**泛型函数实参** → 生成 `({.n=...})` 丢类型名 | `20_generic_arg_record_literal` |
| N-21 | **P2** | 坏 C++ | 泛型体内 `for v in it`（`T impl Iterator<int>`）→ `for (auto v : *it)`，`'begin' was not declared` | `21_generic_forin_iterator` |
| N-22 | **P2** | 坏 C++ | 闭包字面量返回闭包 → `expression cannot be used as a function` | `22_closure_ret_closure` |
| N-23 | **P2** | 坏 C++ | `let y: A\|B = B{...}`（非首成员）按 A 生成（N-10 的 let 形态） | `23_union_let_literal` |
| N-24 | P3 | 诊断 | `path.join(a, "b", "c")`（文档 variadic）→ `undefined identifier 'path'` | `24_path_join_variadic` |
| N-25 | P3 | 崩溃 | `INT_MIN / -1` → SIGFPE(136)，`try/catch` 接不住 | `25_intmin_div_sigfpe` |
| N-26 | P3 | 语义 | 协程 `channel<T>.receive()` 关闭且空返回 `0`；文档写 `v: Optional<int>` | `26_coro_receive_default` |
| N-27 | P3 | 文档/能力 | record `impl Iterator` 上直接 `.map/.collect` 被拒（须先转 `Iterator<T>` 视图） | `27_iter_record_collect` |
| N-28 | P3 | 格式 | `str(0.0/0.0)`、`math.sqrt(-1)` → `-nan`（文档 NaN / Python `nan`） | `28_nan_sign` |
| N-29 | P3 | 能力 | `match` 模式不支持泛型实参：`Optional<int> p =>` 解析失败 | `29_match_generic_pattern` |
| N-30 | **P2** | 坏 C++ | 用户函数名 `desc` / `invoke` 与生成的 callable 成员同名 → 调用点解析错 | `30_desc_invoke_name` |
| N-31 | **P1** | 静默错值 | 泛型体内 `==`/`!=` 不走 Comparable：两条 `v=1` 的记录判为不等；无 `where` 约束也不报错 | `31_generic_eq_identity` |
| N-32 | **P2** | 误拒 | 泛型实参推断不接受 `Optional<T>` / union / `none()`：`id(o)` 报 `expected '<T>'` | `32_generic_optional_arg` |
| N-33 | **P2** | 坏 C++ | 跨模块联合类型 `match`：分支全发射 `if (false)`，绑定变量未声明；无 `_` 时误报未穷尽 | `33_xmod_union_match` |
| N-34 | **P2** | 坏 C++ | 跨模块枚举**限定变体**模式：穷尽性误报，生成 `lib->Color->Red`（裸 `Red` 正常） | `34_xmod_enum_qualified` |
| N-35 | **P2** | 坏 C++ | 跨模块导出函数返回 `A\|B`（record 联合）→ 声明退化 `auto` 且定义进头文件 → multiple definition | `35_xmod_union_ret_odr` |
| N-36 | P3 | 文档/能力 | 类型声明前向引用不支持（`type B = { a: A }` 后才定义 A → `undefined type 'A'`），文档未提 | `36_forward_type_ref` |

---

# 归因分类：35 条缺陷收敛到 7 个统一缺口

> 先说结论：这些缺陷不是 35 个独立失误，而是**同一条流水线上的 7 处能力断层**。
> 尤其 G1/G2/G3 三族占了 2/3——它们分别对应「泛型实例化」「期望类型传递」「跨模块类型身份」，
> 恰好是上一轮跨模块重构（ModuleSummary / 导入投影）**没有覆盖到的三块 CodeGen 事实**。

| 家族 | 缺口一句话 | 本文条目 | 新增同根证据 |
|---|---|---|---|
| **G1 泛型域 lowering** | `where` 只在**调用点**校验；函数体仍按「未绑定 `T`」直接发射 C++ | N-05 N-06 N-21 N-27 **N-31 N-32** | `b1b`（用户泛型接口）、`k8b`（跨模块接口）、`b2b`（`next()` 需标注）、`c5`（转视图失败） |
| **G2 期望类型驱动发射** | 字面量/联合构造按 **TypeExpr 首成员**或**无上下文**生成，而不是按实参自身类型 | N-10 N-20 N-22 N-23 | `d3`（联合形参第二成员）、`j1`（`[A\|B]` 元素）、`j2`（三成员联合） |
| **G3 跨模块类型身份** | 导入侧只投影了 Sema 符号；Match 的变体标签、联合构造、返回值 C++ 拼写仍用**本地名表** | **N-33 N-34 N-35** | N-06 的跨模块形态（`k8b`） |
| **G4 运算符/内置签名检查** | 比较、字面量解析、内置 arity 各自为政，没有共用一张 typed table | N-02 N-07 N-11 N-19 N-24 | `g4/g5/g6/g10`（`int↔string`、`string↔bool` 比较漏检） |
| **G5 Runtime 安全边界** | 越界/算术溢出走 `abort`/`SIGFPE`；GC 可见面只覆盖了一半对象 | N-01 N-03 N-25 | `x_g2`（`channel<string>` + GC）、legacy 90/91 |
| **G6 生成代码限定名** | 用户名直进全局命名空间；提升作用域内用非限定调用 | N-15 N-30 | `h1~h5` 反证（`kind`/`message`/`path`/方法 `desc`/字段 `desc` 都正常） |
| **G7 文档-实现漂移** | README 写「目标语义」，实现/诊断未同步 | N-16 N-17 N-18 N-24 N-26 N-27 N-28 N-36 | N-19 的编译期 `integer overflow` 承诺未实现 |

## G1 · 泛型域 lowering：`T` 的能力集只在调用点生效

`where { T impl I }` 的检查发生在实例化点（N-05 的 `matchCount` 就是这段），
但**函数体**仍然把 `T` 当「未知标量」发射，于是所有依赖接口能力的东西各坏各的：

| 体内写法 | 结果 | 条目 |
|---|---|---|
| `a.cmp(b)`（同模块**泛型**接口） | `undefined reference V::cmp` | N-06 |
| `a.cmp(o)`（**用户**泛型接口 `Cmp<T>`） | `no matching function for call to 'cmp'` | 本轮 `b1b` |
| `x.name()`（**跨模块**接口 `w.Named`） | `undefined reference w::R::name()` | 本轮 `k8b` |
| `x.name()`（同模块**非泛型**接口） | ✅（唯一偶然可用的组合） | `z3` |
| `for v in it`（`T impl Iterator<int>`） | `for (auto v : *it)` → `'begin' was not declared` | N-21 |
| `it.next()`（不加标注） | `cannot infer expression type`；加 `let o: Optional<int>` 才能过 | 本轮 `b2b` |
| `let v: Iterator<int> = it` | `type mismatch: cannot assign '<T>' ...` | 本轮 `c5` |
| `a == b` / `a != b`（`Comparable<T>`） | **静默错值**：记录按指针比，`v` 相同却 `false`；无 `where` 也不报错 | **N-31** |
| `id(o)` / `id(u)` / `id(none())` | `argument type mismatch: expected '<T>'` | **N-32** |
| `w.collect()`（record `impl Iterator`） | `E013`，必须先 `let it: Iterator<T> = w` | N-27 |

**统一缺口**：缺一个「泛型实例化适配层」——把 `where` 解析出的能力集（Comparable/Iterator/用户接口）
落成**体内可用的派发表**：运算符 → `cmp/equal`，方法调用 → 接口适配器，`for-in` → 迭代协议，
实参推断 → 允许把 `Optional<T>`/union 绑定到 `T`。现在是每个特性各自绕过。

**最小修复顺序**：N-31（静默错值，`==`/`!=` 走 `cmp`）→ N-21 / N-06（体内派发）→ N-32（推断）→ N-27（桥接方法）。

## G2 · 期望类型驱动发射：构造点只看语法，不看语义

同一段 `B { s = "x" }`，在不同上下文结果不同：

| 上下文 | 结果 |
|---|---|
| `let t: B = B{...}` | ✅ |
| `let y: A \| B = B{...}`（非首成员） | 按 `A` 生成 → `'struct A' has no member 's'`（N-23） |
| `fun f(u: A \| B)` 传 `B{...}` | 同上（本轮 `d3`） |
| `return B{...}`（函数返回 `A\|B`） | 同上（N-10） |
| `let xs: [A \| B] = [B{...}]` | 同上（本轮 `j1`） |
| `let u: int \| A \| B = B{...}` | 同上（本轮 `j2`） |
| `id(A{...})`（泛型实参位） | 丢类型名 → `({.n=...})`（N-20） |
| `let f = fun(x:int) -> fun(int)->int { return fun... }` | 返回类型擦除 → 不可调用（N-22） |
| 具体形参 / 接口形参 / 非联合列表元素 / 闭包返回 record | ✅（`c1` / `d1` / `a7` / `a5`） |

**统一缺口**：CodeGen 缺「expected type」参数。记录字面量、联合构造、闭包返回值都应该按
**实参/返回位置的已解析类型**决定 `gc_alloc<T>`、variant 索引与 `CallableObj` 签名；
现在按 `TypeExpr` 的书写形态（首成员/裸名）猜。

**建议**：在 `genExpr(node, expected)` 上加一条硬约束——凡构造点，**有期望类型时一律以期望类型为准**，
只有在无期望类型时才回退到 `TypeExpr`（并保持现有限制诊断）。

## G3 · 跨模块类型身份：Sema 投影完成，CodeGen 事实没跟上

这是与本次跨模块重构最直接相关的一族。实测（多文件模式，`--cpp`）：

| 场景 | 结果 | 条目 |
|---|---|---|
| `lib.U` 上 `match` + `A a => ...` | 无 `_` 时 **E014 未穷尽**（明明都覆盖了） | N-33 |
| 同上 + `_ 兜底` | Sema 过，**生成 `if (false)` 分支**且绑定 `a`/`b` 未声明 → C++ 编译失败 | N-33 |
| 同上但分支体不用绑定（`A => "isA"`） | 唯一能编过的形态，**运行期永远走 `_`**（`if (false)` 是字面量） | N-33 |
| `lib.Color.Red =>` 枚举限定模式 | 穷尽性误报；加 `_` 后生成 `lib->Color->Red` | N-34 |
| 裸 `Red =>` 枚举模式（同一模块导出） | ✅（`k9b`） | — |
| 导出函数 `pub fun mkA() -> A\|B` | 声明退化成 `auto mkA();`、**定义写进头文件无 `inline`** → multiple definition | N-35 |
| 导出函数返回 record / `Optional<int>` / `int\|string` | ✅（`k10a/b/c`） | — |
| 跨模块 `where` 体内调接口方法 | 链接失败 `w::R::name()` | N-06 形态 |

**统一缺口**：ModuleSummary 里已经有类型规范化键（`resolveTypeKey` / canonical name / impl 关系），
但 **Match 的分支标签与联合构造的 variant 索引仍按「本地 AST 类型名 + 本地变体表」解析**：
导入类型在本地名字表里查不到 ⇒ 模式退化成 `false`、绑定变量没被发射；返回类型拼写查不到 ⇒ 退化成 `auto`。
建议把「类型身份 + 变体标签（tag 序列）」作为**导出事实**随 ModuleSummary 带回，Match/构造/声明三处共用；
这也是同一重构应该补的第三块（前两块是符号与 impl 关系）。

## G4 · 运算符/内置签名检查：没有共用 typed table

- **比较运算符**：`true == 1` 静默 `true`、`1 < true` ⇒ `false`（N-07）；本轮补：`1 == "a"`、`1 < "a"`、
  `"a" < 1`、`"a" == true` 全部**过 Sema、死在 C++**（`invalid conversion` / `pointer and integer`，`g4~g6/g10`）；
  而 `true + 1` 是干净的 `binary operator '+' type mismatch`。
- **包装值比较**：`Optional`/union 与具体值比 ⇒ `a.get() == 5`（N-11）。
- **字面量解析**：`2147483648 → -2147483648`（N-19），编译期 `#()` 也不报 `integer overflow`。
- **内置 arity**：`path.join` 三参报 `undefined identifier 'path'`（N-24）。
- **内置范围**：`range(a,b,负步长)` 静默空、`step=0` 死循环（N-02）。

**统一缺口**：算术有一套类型检查、比较另有一套（且宽松），内置函数实参检查与字面量解析又各有一处。
建议收敛为一张 `(op, lhsType, rhsType) → 结果类型 | 诊断` 的共用表，Sema 与 CodeGen 同源消费；
字面量在**解析期**就做 int32 范围校验。

## G5 · Runtime 安全边界：abort 与裸指针

N-01（awaiter 裸 `Channel*`，本轮补 `channel<string>` 同样崩）、N-03（`string.slice` 越界 abort）、
N-25（`INT_MIN / -1` SIGFPE）＋ legacy 90/91（除零、深递归）是同一类：
**运行期边界没有统一成「抛可捕获的 `Error`」**，GC 侧也没有统一成「所有持有堆对象的成员都是 `GcRootHandle` / 槽位」。

## G6 · 生成代码限定名：两处命名空间污染

N-15（`fun div` 与 libc `::div`）、N-30（`fun desc`/`invoke` 与提升后 callable 的静态成员同名）。
反证：`kind` / `message` / `path` / 方法 `desc` / 字段 `desc` 都正常（`h1~h5`）——
说明问题精确落在「**自由函数进全局命名空间**」与「**提升作用域内非限定调用**」两处。
建议用户符号统一 mangle（或模块命名空间），生成代码对用户名一律加限定。

## G7 · 文档-实现漂移：文档在描述"目标版本"

§11.2 的 `receive()->Optional<int>`（N-26）、§7.4 的「record 无需实现桥接方法」（N-27）、
§14.1 的 `path.join` variadic（N-24）、§16.2 的 NaN（N-28）、§17.3.2 的 `integer overflow`（N-19）、
§11.7.2 的 `sync.Channel<T>(cap)`（N-18），以及本轮 N-36（文档未提类型前向引用限制）。
建议把 README 里的示例/承诺抽成可执行 doc-test（编译期诊断也一起对表），否则每次修完都会重新漂移。

---

## N-01【P0·崩溃】挂起的 channel awaiter 持有未被 GC 追踪的 `Channel*`

**最小复现**（`01_channel_awaiter_crash/x_g1_chan_awaiter.aura`，12 行）：

```aura
fun main(io: Io) {
    let ch: channel<int> = channel(1)
    sync {
        spawn (ch: channel<int>, io: Io) {
            let v = ch.receive()
            io.println("v=" + str(v))
        }
        spawn (ch: channel<int>) {
            gc_force()
            ch.send(7)
            ch.close()
        }
    }
}
```

**实际**：去掉 `gc_force()` → `v=7`；保留 → **SIGSEGV，rc=139，6/6 必现**。
真实场景同样崩：`p8.aura`（1 万条消息 + 每 100 条 `gc_force()`）——无 GC 时 `n=10000 s=49995000`，有 GC 时 SIGSEGV。
`r1.aura`（spawn 带 record 参数）也一样。
**元素为 GC 指针时同样崩**：`x_g2_chan_string_gc.aura`（`channel<string>`，发送 `"hello"` → `gc_force()` → 发送
`"world"`）→ **SIGSEGV，rc=139**；去掉 `gc_force()` 正常输出 `a=hello / b=world`。与 N-01 同根因（挂起 awaiter 的裸 `Channel*`）。

**gdb（-G0）**：

```
SIGSEGV in aura_rt::Channel<int>::recv_awaiter::await_resume
    at runtime/builtin/channel.h:280        // if (ch->len_ > 0)
#1 operator()(...)                          // 消费者协程
#3 aura_rt::resumeWithRestoreScoped(...)
#4 aura_rt::Channel<int>::try_flush (this=0x7ffff7fb7058, skip=...)
#5 aura_rt::Channel<int>::send_awaiter::await_ready (...)
```

**根因**：本版把 `Channel` 改成 `GcObject`（`make_channel` → `gc_tryAlloc`），会被 compact 搬移；
而 `recv_awaiter::ch`（[channel.h:260](file:///workspace/fc4/code/runtime/builtin/channel.h#L260)）与
`send_awaiter::ch`（[channel.h:214](file:///workspace/fc4/code/runtime/builtin/channel.h#L214)）
是普通成员，随 awaiter 住在**已挂起的协程帧**里，GC 扫描面不含、compaction 也不更新它。
注意：消费者参数 `ch` 已被 `_rf.add(&ch)` 根化，Channel 不会被回收——问题是「**搬走后没更新**」。

**建议**：awaiter 内改存 `GcRootHandle<Channel<T>*>`（或槽位号，恢复时从帧重取）；
或把 `Channel` 标记为 pinned（不可移动）；`send_awaiter` 同形，建议一并处理。

---

## N-02【P0·卡死】`range(start > end)` 死循环

```aura
fun main(io: Io) {
    let n = 0
    for x in range(5, 2) { n = n + 1 }
    io.println("n=" + str(n))
}
```

**实际**：**死循环**（6 s 超时，rc=124）。`range(0, 0)` 正常（`n=0`）。

**生成代码**（`--cpp` 实测）：

```cpp
for (auto x : std::views::iota(5, 2)) { ... }
```

`std::views::iota(first, last)` 以 `first != last` 终止 ⇒ `5,6,7,…` 永远到不了 2（直到 int 回绕）。
**建议**：codegen 对 `range(a,b)` 发射 `for (auto i = a; i < b; ++i)`，或运行时先做
`if (a >= b) 空区间` 判定。

**同族第二形态（三参负步长静默空）**：`for i in range(10, 0, -2)` → 一次都不迭代（`desc=` 空串），
而 `range(0, 6, 2)` 正常 `0 2 4`。即第三参只被当正向步长使用，负数既不报错也不倒序。
**建议**：负步长按 `i > end` 判定（或 Sema 直接拒绝 `step <= 0`）。

---

## N-03【P0·崩溃】`string.slice` 越界 → SIGABRT，异常接不住

```aura
fun main(io: Io) {
    let s = "abcdef"
    try { io.println(s.slice(3, 100)) } catch (e) { io.println("caught=" + str(e.kind)) }
    io.println("alive")
}
```

**实际**：打印 `slice: out of range (start=3, len=100, length=6)` 后 **SIGABRT，rc=134**；
`catch` 未执行，`"alive"` 未打印。负数参数 `s.slice(-2, 2)` 同样 rc=134。

**对照**：**列表** `xs.slice(1, 100)` → 正常抛 `[IndexError] slice out of range`（rc=1，异常路径）；
`xs[5]`、`xs.pop()`、`xs.remove(10)` 也都是可捕获的 `IndexError`。

**建议**：字符串 slice 与列表 slice 统一走抛异常（`IndexError`），不要在运行期「打印 + abort」。

---

## ~~N-04~~【已撤回·误报】`Optional` / union 的 `==` 按指针比较

**撤回依据（READMEs 明确规定了身份语义，不是「忘了解包」）**：

| 文档 | 原文 |
|---|---|
| [17-compile-time.md#L201](file:///workspace/readmes/READMEs/17-compile-time.md#L201) | 「编译期 `==` 与**运行期语义一致**；需要**结构相等**时用 `===`（仅编译期）」 |
| [17-compile-time.md#L206](file:///workspace/readmes/READMEs/17-compile-time.md#L206) | `list / Optional` → `==` 为**身份**（同一次构造 / 同一绑定）；`===` 为**结构** |
| [17-compile-time.md#L226](file:///workspace/readmes/READMEs/17-compile-time.md#L226) | union 值编译期不承诺 `==` / `===`（bug-124，仅编译期求值一侧） |
| [03-types.md#L197](file:///workspace/readmes/READMEs/03-types.md#L197) | Optional 的**消费**方式只有 `is_none()` / `unwrap()` |

因此实测结果全部与文档一致，**不是缺陷**：

```aura
let a: Optional<int> = some(5)
a == a                  // true    ← 同一绑定（身份）
some(5) == some(5)      // false   ← 两次构造，身份不同
n1 == n2                // false   ← 两个 none 也是两次构造
u == v                  // false   ← 同 list：身份比较
```

文档没有「`Optional`/union 的 `==` 必须先 `unwrap` 再比」这样的要求；`===`（结构相等）只在编译期可用，
所以运行期确实只有身份比较这一个入口，属于设计选择。

**残留的真缺陷（已并入 N-11）**：拿 `Optional`/union 去和**具体值**比（`a == 5`、`u == 1`、`u != 2`），
Sema 放行、CodeGen 直接生成 `a.get() == 5`（指针比整数）⇒ 非法 C++。身份语义下这种比较没有意义，
应当在 Sema 就报干净诊断（提示 `is_none()` / `match`），而不是漏到 C++ 编译期。

---

## N-05【P1·误拒】`where { T impl I }` 对多方法接口误报

```aura
interface Two {
    a() -> int
    b() -> int
}
type C = { v: int }
fun (self C impl Two) a() -> int { return self.v }
fun (self C impl Two) b() -> int { return self.v + 1 }
fun use_a<T>(x: T) -> int where { T impl Two } { return x.a() }
```

**实际**：`error: 'C' does not implement 'Two' (required by 'where { T ... }')`
**对照**：非泛型 `let t: Two = c; t.a(); t.b()` → `4 5` ✅；单方法接口的 where 约束 ✅。

**根因**：[MetaMountChecker.cpp:172](file:///workspace/fc4/code/src/Sema/Checker/MetaMountChecker.cpp#L172)

```cpp
if (!implArgs || implArgs->empty() || matchCount > 1) {
    return matchCount == 1;    // matchCount = 该 (record, iface) 的 impl 方法声明条数
}
```

每个 `fun (self C impl Two) m()` 登记一条 `ImplRef`，2 个方法 ⇒ `matchCount=2` ⇒ 被判「多份实现，不猜」。
**多方法接口的 where 约束整体不可用**。

**建议**：`matchCount` 按 distinct 接口（或 implDecl）去重。

---

## N-06【P1·坏 C++】`where` 体内直接调接口方法 → 链接失败

```aura
type V = { x: int }
fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.x - o.x }
fun cmp_based<T>(a: T, b: T) -> int where { T impl Comparable<T> } {
    return a.cmp(b)
}
```

**实际**：`ld: undefined reference to 'V::cmp(V*)'`（头文件里有 `int32_t cmp(V* o);` 声明，无定义）。

**对照**：同一约束下用运算符 `a < b` → ✅；单方法**用户**接口 `.apply(k)` → ✅；
`a.equal(b)` 报 `no member named 'equal'`——但按设计 `equal` 不作为对外方法，**不计入本项**。

**范围（本轮补证）**：不只是内置 `Comparable`——
- **用户泛型接口**：`interface Cmp<T> { cmp(o: T) -> int }` + `where { T impl Cmp<int> }` 体内 `a.cmp(o)`
  → `no matching function for call to 'cmp'`（`edge6/b1b`）；
- **跨模块接口**：`w.Named`（非泛型）来自另一模块，`show<T> where { T impl w.Named }` 体内 `x.name()`
  → 链接失败 `undefined reference 'aura_mod_w::R::name()'`（`edge6/k8b`）；
- 同模块**非泛型**接口是唯一可用组合（`z3`）。

即：只要接口带泛型实参**或**来自导入模块，泛型体内的接口方法调用都不可用。

**建议**：泛型体里对「约束接口的方法」调用走适配器发射（与运算符同路径）；若不支持，Sema 明确拒绝。
同一族还包含「泛型体内 `for-in`」——生成 `for (auto v : *it)` 后 `'begin' was not declared`，单列见 N-21。

---

## N-07【P1·静默错值】`bool` 与 `int` 比较被静默放行

```aura
fun main(io: Io) {
    io.println("b_eq_i=" + str(true == 1))       // true
    io.println("b_lt_i=" + str(true < 3))        // true
    io.println("chain=" + str(1 < 2 < 3))        // true   ← (1<2)=true, true<3
    io.println("zero_lt_true=" + str(0 < true))  // true
}
```

**对照**：算术运算有校验 —— `true + 1` → `error: binary operator '+' type mismatch: bool vs int`。

**同族（本轮补）：跨类型比较漏检，还有 4 种组合**

| 写法 | 结果 |
|---|---|
| `1 == "a"` | 过 Sema → `invalid conversion from 'int' to 'GcString*'`（`g4`） |
| `1 < "a"` / `"a" < 1` | 过 Sema → `ISO C++ forbids comparison between pointer and integer`（`g5/g6`） |
| `"a" == true` | 过 Sema → `cannot convert 'const bool' to 'GcString*'`（`g10`） |
| `enum == int` | ✅ 干净诊断（`g2`） |

**建议**：比较运算符复用同一套类型检查（bool 只与 bool 比、标量只与同类/可提升类型比）。

---

## N-08【P2·坏 C++】`channel<接口视图>`

```aura
interface Shape { area() -> int }
type Sq = { s: int }
fun (self Sq impl Shape) area() -> int { return self.s * self.s }
let ch: channel<Shape> = channel(8)
ch.send(q)
for sh in ch { sh.area() }
```

```
error: cannot convert 'Sq*' to 'Shape'
error: base operand of '->' has non-pointer type 'Shape'
```

显式 `let v: Shape = q; ch.send(v)` 后，接收侧仍报 `->` 作用在值上。
**对照**：`[Shape]` 列表 ✅；`channel<record>/<string>/<[int]>/<Optional<record>>` ✅。

---

## N-09【P2·坏 C++】`channel<union>` 元素未装箱

```aura
let ch: channel<int | string> = channel(8)
ch.send(1)     // invalid conversion from 'int' to 'Variant<int, GcString*>*'
ch.send("a")   // cannot convert 'GcString*' to 'Variant<int, GcString*>*'
```

**对照**：`[int | string]` 列表字面量 ✅（本版已修）。缺口在 `send` 实参路径。

---

## N-10【P2·坏 C++】`A | B`（双 record）返回非首成员字面量

```aura
type A = { a: int }
type B = { b: string }
fun mk() -> A | B { return B { b = "hi" } }
```

```cpp
auto _bx1 = ([&]() -> A* {                          // ← 应为 B*
    auto* _raw = aura_rt::gc_alloc<A>(&A::_desc);   // ← 应为 B
    _raw->b = _fv_b;                                // error: 'struct A' has no member named 'b'
```

**范围**：record∪record（2/3 个成员都中招）；record∪scalar、record∪enum ✅。
**绕过**：先 `let x: B = {...}; return x`。

**同族第二形态（标注 let 也坏）**：

```aura
type A = { v: int }
type B = { s: string }
fun main(io: Io) {
    let y: A | B = B { s = "q" }     // 生成 gc_alloc<A> + _raw->s → 'struct A' has no member named 's'
}
```

不只是 `return`：**任何带标注的联合位置**（`let` / 形参 / 赋值）都会按首成员生成。
先用 `let t: B = B{...}` 再 `let y: A | B = t` 也修不好（实测 `no matching function`，见 N-23）。

---

## N-11【P2·坏 C++】`Optional`/union 与具体值比较

```aura
let u: int | string = 1
io.println(str(u != 2))   // error: ISO C++ forbids comparison between pointer and integer  (u.get() != 2)

let a: Optional<int> = some(5)
io.println(str(a == 5))   // error: ISO C++ forbids comparison between pointer and integer  (a.get() == 5)
```

`a == none()` 反而能编过（`none()` 走另一条装箱路径），结果是 `false` —— 与文档的身份语义一致，
但同一族写法一半编不过一半编得过，用户无从判断边界。

**建议**：Sema 拒绝「`Optional`/union 与具体值」的 `==`/`!=`，诊断提示
`is_none()` / `unwrap()` / `match`（身份比较的对象必须是同类型的两侧）。

---

## N-12【P2·坏 C++】协程化 impl 方法签名不一致

```aura
interface Shape { describe(io: Io) -> string }
type Sq = { s: int }
fun (self Sq impl Shape) describe(io: Io) -> string {
    io.println("in describe")     // 使其成为协程
    return "sq=" + str(self.s)
}
```

```
main.aura.h:  aura_rt::task<GcString*> describe(Io io);   // 成员：task<T>
main.aura.h:  static GcString* describeImpl(Sq*, Io);     // 适配器：T
error: no declaration matches 'aura_rt::task<aura_rt::GcString*> ...'
```

**建议**：Sema 拒绝「impl 方法体含挂起点」，或让适配器也返回 `task<T>` 并在视图调用点 await。

---

## N-13【P3】`str(Optional<enum>.unwrap())` → `got 'auto'`

```aura
enum type Color = { Red, Green }
let a: Optional<Color> = some(Color.Red)
io.println(str(a.unwrap()))
// error: 'str' expects a scalar, 'string', or a type implementing 'Stringer' (got 'auto')
```

**对照**：`str(a.unwrap() == Color.Red)` ✅、`match a { Color c => str(c) }` ✅、
`str(Optional<int>.unwrap())` / `str(Optional<string>.unwrap())` ✅、`str(Color.Red)` ✅。

---

## N-14【P3】泛型 enum 诊断与文档不符

```aura
enum type Opt<T> = { Some, Nothing }
// 实际: error: undefined type 'T'
// 03-types.md §3.2 承诺: generic enum type binding (spectrum 3) is not supported in v1
```

---

## N-15【P3】单文件模式用户函数名撞 libc

```aura
fun div(a: int, b: int) -> int { return a / b }    // 单文件 -G1
// error: ambiguating new declaration of 'int32_t div(int32_t, int32_t)'
```

单文件产物把用户函数放全局作用域；多文件模式有 `namespace aura_mod_<stem>` ⇒ 正常。
同类高危名：`div`、`time`、`link`、`index`、`random`。

---

## N-16【P3·能力缺口】没有 float→int 数值转换

```aura
let f = 3.7
let i = int(f)!     // error: 'int' expects a 'string' argument (got 'float')
```

`int()`/`float()` 只做字符串解析；`math.floor` 返回 float。语言里没有把 float 转成 int 的途径
（`int(str(3.7))` 也失败）。**建议**：补 `int(float)`/`float(int)` 内建，或提供显式转换语法。

---

## N-17【P3·能力缺口】`str(接口视图)` 被拒

```aura
let v: Shape = q
io.println(str(v))   // error: 'str' expects ... (got 'interface Shape')
```

视图无法直接打印（需先转回具体类型或手写 match）。若视图的 impl 有 `to_string()`，
建议 `str` 能按当前接收者分发。

---

## N-18【P3·诊断】`sync.Channel<int>(cap)` 写法报错难懂

```aura
let ch = sync.Channel<int>(4)
// error: builtin function 'sync.Channel' is overloaded; its value form is not supported — call it directly
// error: undefined identifier 'int'
```

文档示例是 `let ch: sync.Channel<int> = sync.Channel(4)`。构造函数带类型实参时，
报错指向「重载/值形式」并伴随 `undefined identifier 'int'`，与用户意图无关。
**建议**：对该写法直接提示 `write 'let ch: sync.Channel<int> = sync.Channel(4)'`。

---

## N-19【P2·静默错值】整数字面量超 int32 静默回绕

```aura
fun main(io: Io) {
    let a = 2147483648
    let b = 4294967296
    let c = 9223372036854775807
    io.println("a=" + str(a) + " b=" + str(b) + " c=" + str(c))
}
```

**实际**：`a=-2147483648 b=0 c=-1`，**零诊断**。`int` 的产物类型是 `int32_t`
（[03-types.md#L530](file:///workspace/readmes/READMEs/03-types.md#L530) A1），字面量却按 64 位解析后直接截断。

**编译期同形**：`let x = #(2147483647 + 1)` → `-2147483648`，而
[17-compile-time.md#L249](file:///workspace/readmes/READMEs/17-compile-time.md#L249) /
[#L629](file:///workspace/readmes/READMEs/17-compile-time.md#L629) 明确承诺 `integer overflow` 诊断——**该检查没生效**。

**建议**：字面量/常量求值超出 `int32` 时报 `integer literal out of range for 'int'`；
编译期 Evaluator 的溢出检查按文档补上（`13_int_literal_wrap/i2.aura`）。

---

## N-20【P2·坏 C++】显式类型 record 字面量作泛型函数实参 → 丢类型名

```aura
type A = { n: string }
fun id<T>(x: T) -> T { return x }
fun main(io: Io) {
    let a = id(A { n = "q" })
    io.println(a.n)
}
```

**生成代码**：

```cpp
auto _a1_0 = ({.n = aura_rt::intern_string("q")});   // ← 丢了 "A"
// error: expected primary-expression before '.' token
```

**对照**：
- 具体形参 `fun use(x: A)` + `use(A { n = "q" })` → ✅；
- 泛型 + 先绑变量 `let v: A = A{...}; id(v)` → ✅；
- 同族波及 `where` 约束调用：`total(Nums { i = 0 })` 也坏（`g3`）。

**建议**：泛型实参位的 record 字面量保留显式类型名（必要时先落匿名临时再按目标类型构造）。

---

## N-21【P2·坏 C++】泛型体内 `for v in it`（`T impl Iterator<int>`）

```aura
type Nums = { i: int }
fun (self Nums impl Iterator<int>) next() -> Optional<int> { ... }

fun total<T>(it: T) -> int where { T impl Iterator<int> } {
    let s = 0
    for v in it { s = s + v }
    return s
}
```

**生成代码**：

```cpp
template<typename T>
int32_t total(T it) {
  for (auto v : *it) { ... }     // error: 'begin' was not declared in this scope
```

**对照**：泛型体里 `let v: Iterator<int> = it` 也不行（`type mismatch: cannot assign '<T>' to 'aura_rt::Iterator<int32_t>'`）；
N-06 的「泛型接口方法直调」同族（那条是链接失败）。非泛型 `Iterator<int>` 视图上 `for-in` ✅。

**建议**：泛型体把 `T`（满足 `Iterator<T>`）按视图/`next()` 循环发射；或 Sema 拒绝并提示先转视图。

---

## N-22【P2·坏 C++】闭包字面量返回闭包

```aura
fun main(io: Io) {
    let add = fun (x: int) -> fun(int) -> int {
        return fun (y: int) -> int { return x + y }
    }
    let f = add(5)
    io.println("r=" + str(f(1)))
}
```

**实际**：`error: expression cannot be used as a function`（`string_of(f(1))` 处 `f` 被发射成 `auto` 推导失效）。

**对照**：命名函数工厂 `fun make(inc: int) -> fun(int) -> int { return fun (...) }` → ✅（`r=6`）；
文档 §6.3 的泛型工厂 `make_adder(inc: <T>)` → ✅（`r=15`）。坏的只有**闭包字面量自己返回闭包**。

**建议**：闭包值返回闭包时按 `CallableObj` 显式发射返回类型；或 Sema 拒绝并提示用命名工厂（§6.3）。

---

## N-23【P2·坏 C++】`let y: A | B = B{...}` 按首成员生成

```aura
type A = { v: int }
type B = { s: string }
fun main(io: Io) {
    let y: A | B = B { s = "q" }        // 生成 gc_alloc<A>，_raw->s → 'struct A' has no member named 's'
}
```

**同族**：N-10 只覆盖 `return`，这里补上 `let` 位——**非首成员字面量**在带标注的 `let` 上同样按首成员生成。
**绕过**：先 `let t: B = B{...}` 再 `let y: A | B = t` → ✅（`l2.aura` 实测 ok），说明缺的只是「字面量直接进联合槽」这一条路径。

**本轮补证（所有联合槽一致）**：

| 位置 | 结果 |
|---|---|
| `fun f(u: A \| B)` 传 `B { s = "x" }` | 按 A 生成 → `'struct A' has no member 's'`（`edge6/d3`） |
| `let xs: [A \| B] = [B { s = "x" }]` | 同上（`edge6/j1`） |
| `let u: int \| A \| B = B { s = "x" }`（三成员） | 同上（`edge6/j2`） |
| 首成员 `A { v = 1 }` 传 `A \| B` 形参 | ✅（`edge6/d2`） |

**建议**：与 N-10 同修——联合构造按「实参自身类型」选变体索引，而不是按 `TypeExpr` 首成员。

---

## N-24【P3·诊断】`path.join` 三参（文档 variadic）→ `undefined identifier 'path'`

文档：[14-path-module.md#L19](file:///workspace/readmes/READMEs/14-path-module.md#L19)
`path.join(parts: Path, ...) -> Path`（可拼接多个）；实际 `builtins/path.aurai` 只有
`join(base: Path, seg: string)` / `join(base: Path, seg: Path)` 两个两参重载。

```aura
import path
fun main(io: Io) {
    let p = path.join(path.new("a"), "b")              // ✅
    let q = path.join(path.new("a"), "b", "c")         // ❌ error: undefined identifier 'path'
}
```

报错指向命名空间 `path` 本身（而非「实参个数不匹配」），几乎无法定位。
**对照**：单文件 `import path` + 两参 ✅；`import path as p` 单文件 ✅。
**建议**：实现 variadic（或至少报 `'path.join' expects 2 arguments, got 3`）。

---

## N-25【P3·崩溃】`INT_MIN / -1` → SIGFPE(136)

```aura
fun id(a: int) -> int { return a }
fun main(io: Io) {
    let a: int = -2147483647 - 1
    io.println("a=" + str(a))
    io.println("a/b=" + str(id(a) / id(-1)))     // SIGFPE，rc=136
}
```

`a` 正常打印，除法处 **SIGFPE(136)**，`try/catch` 接不住。与 legacy 90（整数除零）同一类
x86 `idiv` 未保护，但触发条件不同（`INT_MIN / -1` 溢出）。
**建议**：整数除法前置检查「除数为 0 / `INT_MIN ÷ -1`」，抛可捕获的 `ArithmeticError`。

---

## N-26【P3·语义】协程 `channel<T>.receive()` 关闭且空返回 `0`

```aura
fun main(io: Io) {
    let ch: channel<int> = channel(1)
    ch.close()
    let v = ch.receive()
    io.println("recv=" + str(v))     // recv=0
}
```

文档 [11-concurrency.md#L127](file:///workspace/readmes/READMEs/11-concurrency.md#L127) 写
`let v = ch.receive()` 推断为 **`Optional<int>`**，实际返回 `int`（关闭且空给 `0`，与真实值 `0` 不可区分）。
`sync.Channel` 一侧已改为 `Optional<T>`（§11.7.3），协程通道没有。
**建议**：`channel<T>.receive()` 也返回 `Optional<T>`；或文档改为 `T` 并明确关闭语义（抛错 / 默认值）。

---

## N-27【P3·文档/能力】record `impl Iterator` 上直接 `.map/.collect` 被拒

```aura
type W = { i: int }
fun (self W impl Iterator<int>) next() -> Optional<int> { ... }
fun main(io: Io) {
    let w = W { i = 0 }
    let xs = w.collect()      // error[E013]: record type 'W' has no method 'collect'
}
```

`error[E013] ... = help: valid methods: next; or implement 'collect'`。但
[07-methods-interfaces.md#L213](file:///workspace/readmes/READMEs/07-methods-interfaces.md#L213) 明确写
「`map`/`filter`/`collect` 是接口中的 `...` C++ 桥接方法，**record 无需实现，调用点直转 C++ 运行时**」。
**对照**：先 `let it: Iterator<int> = w; it.collect()` → ✅；`for v in w` → ✅。
**建议**：按文档让调用点自动转视图（与 `for-in` 同路径），或文档补「需先绑定到 `Iterator<T>`」。

---

## N-28【P3·格式】`str(0.0/0.0)` / `math.sqrt(-1)` 输出 `-nan`

```aura
fun main(io: Io) {
    let z = 0.0
    io.println("nan=" + str(z / z))                 // nan=-nan
    io.println("sqrt=" + str(math.sqrt(-1.0)))      // sqrt=-nan
}
```

文档 [16-math-module.md#L22](file:///workspace/readmes/READMEs/16-math-module.md#L22) 写「x < 0 时返回 **NaN**」；
`builtins/builtin.aurai` 声明 `str(float)` 语义对齐 Python 3（Python 输出 `nan`）。x86 的 `0.0/0.0`
符号位为 1 ⇒ 打印 `-nan`。`float("-nan")` 虽可解析，但与文档/Python 输出不一致。
**建议**：格式化时把 NaN 归一为 `nan`（保留 `-inf`/`inf` 区分）。

---

## N-29【P3·能力】`match` 模式不支持泛型实参

```aura
fun f(v: Optional<Optional<int>>) -> string {
    match v {
        Optional<int> inner => { return "inner:" + str(inner.is_none()) }
        None => { return "outer_none" }
    }
}
```

`error: expected '=>' in match case (got "<")`。**对照**：`Optional inner =>`（裸名）✅，
但裸 `Optional` 无法表达内层元素类型；文档 §9 也只有 `TypePattern` / `Constant` / `_` 三类。
**建议**：模式位接受泛型实参（`Optional<int>` / `Box<T>`），或诊断改为提示写裸 `Optional`。

---

## N-30【P2·坏 C++】用户函数名 `desc` / `invoke` 与生成 callable 成员同名

```aura
fun desc(x: int) -> string { return "d" + str(x) }
fun main(io: Io) {
    io.println(desc(1))     // 编译失败
}
```

**生成代码**（函数体被提升进 callable 结构体）：

```cpp
struct __fnval_0 final : aura_rt::CallableObj<aura_rt::GcString*, int32_t> {
    static aura_rt::GcString* __invoke(..., int32_t a0) {
        return desc(a0);                 // ← 解析到下面这个静态成员，而非全局 fun desc
    }
    static const aura_rt::TypeDescriptor& desc() { ... }
};
// error: no matching function for call to '...::desc(int32_t&)'
```

`invoke` 同形：`fun invoke(x: int)` → `error: invalid use of member 'aura_rt::CallableObj<...>'`（命中基类成员）。
`next` / `equal` 等名字 ✅。即 **`desc`、`invoke` 事实上成了保留名**，但文档未提。
**建议**：生成代码对用户函数调用加限定（`::desc(...)` 或模块命名空间限定），并补一条保留名文档。

---

## N-31【P1·静默错值】泛型体内 `==` / `!=` 不走 Comparable

```aura
type V = { v: int }
fun (self V impl Comparable<V>) cmp(o: V) -> int { return self.v - o.v }
fun eq<T>(a: T, b: T) -> bool where { T impl Comparable<T> } { return a == b }
fun main(io: Io) {
    let p = V { v = 1 }
    let q = V { v = 1 }
    io.println("generic_eq=" + str(eq(p, q)))     // false  ← 应为 true
    io.println("direct_eq=" + str(p == q))        // true   ← 非泛型上下文正确
}
```

**对照**：同文件的非泛型 `p == q` → `true`；`<` / `<=` / `>` / `>=` 在泛型体内也正确（走 `cmp`）；
只有 `==` / `!=` 在泛型体内退化成 C++ 指针比较（`d7`：`eq=false ne=true le=true gt=true`）。

**更严重**：**不加 `where` 也能编过**——`fun eq<T>(a:T,b:T)->bool { return a == b }` 传两条内容相同的记录
→ `false`；而非泛型同样的 `p == q` 会报 `type 'V' does not implement Comparable`（`y5`）。
即泛型体把「必须实现 Comparable」的检查也一并绕过了。

**建议**：泛型体内 `==`/`!=` 按 `where` 的 Comparable 能力发射 `cmp(...) == 0`；无约束时应报错（与非泛型一致）。

---

## N-32【P2·误拒】泛型实参推断不接受 `Optional<T>` / union / `none()`

```aura
fun id<T>(x: T) -> T { return x }
fun main(io: Io) {
    let o: Optional<int> = some(1)
    let p = id(o)          // error: argument type mismatch: expected '<T>', got 'aura_rt::Optional<int32_t>'
    let u: int | string = 1
    let q = id(u)          // error: argument type mismatch: expected '<T>', got 'int | string'
    let r = id(none())     // error: argument type mismatch: expected '<T>', got 'Optional<error>'
}
```

**对照**：
- `id([1,2,3])` ✅、`id(C.Red)` ✅、`id(接口视图)` ✅、`id(Iterator 视图)` ✅、`id(record 变量)` ✅；
- 形参本身写成泛型容器 `fun orElse<T>(o: Optional<T>, d: T)` 时，传 `some(3)` / `none()` 变量 ✅
  （`c2/c3`）——说明缺的是「裸 `T` 绑定到 Optional/union 类型」这一条推断规则。

**影响**：一切 `identity` / `log<T>` / 容器包装类泛型函数无法接收 Optional 与联合值，只能用具体类型重载。
**建议**：`T` 的推断允许绑定 `Optional<X>` / union / `None`（把 union 形态作为 `T` 的实参参与后续检查）。

---

## N-33【P2·坏 C++/静默错值】跨模块联合类型的 `match`

```aura
// lib/u.aura
pub type A = { v: int }
pub type B = { s: string }
pub type U = A | B
pub fun mkA() -> U { let a: A = A { v = 7 } return a }

// main.aura
import "lib/u.aura" as lib
fun show(u: lib.U) -> string {
    match u {
        A a => { return "A" + str(a.v) }
        B b => { return "B" + b.s }
        _   => { return "?" }
    }
}
```

**实际**（生成 `main.aura.cpp`）：

```cpp
if (false) {                                  // ← 类型模式判定整个丢失
    auto _a0_1 = (aura_rt::string_of(a->v));  // error: 'a' was not declared in this scope
} else if (false) {
    const auto& _a1_1 = (b->s);               // error: 'b' was not declared in this scope
} else { return intern_string("?"); }
```

**三种坏法**：
1. 去掉 `_` 兜底 → `E014 match is not exhaustive`（明明 A/B 都覆盖了）；
2. 加 `_` 且分支体用绑定 → 上图的未声明变量（C++ 编译失败）；
3. 加 `_` 且分支体**不用**绑定 → 能编过，但两个分支都是 `if (false)` ⇒ **运行期永远走 `_`**（静默错值）。

**对照**：同文件（非跨模块）同代码 → `A1`（`same_file.aura` ✅）；跨模块枚举**裸变体**名 ✅（N-34 的 `k9b`）。
**绕过**：没有可用绕过（限定模式 `lib.A a` 直接解析失败：`expected '=>' in match case (got "a")`）。
**建议**：把导入 union 的「变体类型 + tag」带进 Match 的判定表（见 G3）。

---

## N-34【P2·坏 C++】跨模块枚举的**限定变体**模式

```aura
// lib/e.aura
pub enum type Color = { Red, Green, Blue }
pub fun pick() -> Color { return Color.Green }

// main.aura
import "lib/e.aura" as lib
fun name(c: lib.Color) -> string {
    match c {
        lib.Color.Red => { return "red" }
        lib.Color.Green => { return "green" }
        _ => { return "other" }
    }
}
```

**实际**：

```cpp
if (_match_val == lib->Color->Red) {      // error: expected primary-expression before '->'
} else if (_match_val == lib->Color->Green) {
```

即限定模式被当成「`alias` 标识符 `->` 类型 `->` 变体」直接拼进 C++。

- 不带 `_` 的三个限定分支 → `E014 match is not exhaustive`（`main_exhaustive.aura`）；
- **裸变体** `Red => / Green => / Blue =>` → ✅ 穷尽且运行正确（`ok_bare.aura`，输出 `green`）。

**建议**：限定模式解析时把 `alias.Type.Variant` 归一到本地变体键；穷尽性分析与 CodeGen 同源。

---

## N-35【P2·坏 C++】跨模块导出函数返回 `A | B` → multiple definition

```aura
// lib/u.aura
pub type A = { v: int }
pub type B = { s: string }
pub type U = A | B
pub fun mkA() -> U { let a: A = A { v = 7 } return a }
```

生成的头文件（`u.aura.h`）：

```cpp
auto mkA();          // ← 返回类型退化为 auto
auto mkA() { ... }   // ← 定义直接落在头文件，且没有 inline
```

`main.aura.cpp` 与 `u.aura.cpp` 都 include 该头 ⇒ 链接期
`multiple definition of 'aura_mod_u::mkA()'`。

**对照**（同一导出形态，只换返回类型，全部 ✅）：

| 导出函数返回 | 产物 |
|---|---|
| `A`（record） | 声明 + `.cpp` 定义 |
| `Optional<int>` | 声明 + `.cpp` 定义 |
| `int \| string` | 声明 + `.cpp` 定义 |
| **`A \| B`（record∪record）** | **`auto` 声明 + 头文件定义** |

**根因方向**：返回类型是「record 联合」时，声明位的 C++ 拼写没能解析出 `Variant<A*,B*>*`，
退化成 `auto`；而 `auto` 要求定义可见 ⇒ 定义被搬进头文件，又忘了 `inline`。
**建议**：修返回类型拼写（同 G3 的 canonical 名），或对头文件内的定义统一 `inline`。

---

## N-36【P3·文档/能力】类型声明前向引用不支持

```aura
type B = { a: A }     // error: undefined type 'A'
type A = { v: int }
```

互相递归的 record 同样：

```aura
type A = { b: B }     // error: undefined type 'B'
type B = { a: A }
```

**说明**：自引用（`type Node<T> = { next: Optional<Node<T>> }`）✅；同一声明内递归 ✅。
缺的只是「跨声明前向引用」，且 README 未声明「类型必须按定义顺序引用」。
**建议**：类型收集改为两遍（先登记类型名，再解析字段），或文档明确写出顺序约束。

---

# 附：旧版遗留项（fc4 仍复现，本包 90~96 目录）

| 目录 | 内容 | 现象 |
|---|---|---|
| `90_legacy_div_zero` | 整数除零 | SIGFPE(136)，`try/catch` 接不住 |
| `91_legacy_deep_recursion` | `deep(200000)` | SIGSEGV(139)，无栈守卫（1000/50000 层正常） |
| `92_legacy_xmod_stringer` | 跨模块 `str(对象 impl Stringer)` | `'str' expects ... implementing 'Stringer'` |
| `93_legacy_throw_custom_field` | `throw { ..., code = 404 }` | `Error` 无 `code` 成员（`path` 已支持） |
| `94_legacy_metadata_list` | `#reflect.metadata()` | 返回 List（文档写单对象） |
| `95_legacy_pipe_doc` | `\|>` | 已实现为明确拒绝，文档仍列为运算符 |
| `96_legacy_spawn_throws` | `spawn` 体不能 `throws` | 子协程无法抛异常 |

# 建议修复顺序（按「统一缺口」而非单条）

0. **先修三个共性层**（收益最大）：
   - **G3 跨模块类型身份**：N-33 / N-34 / N-35（+ N-06 跨模块形态）——同一个重构的收尾；
   - **G1 泛型域 lowering**：N-31（静默错值优先）→ N-06 / N-21 → N-32 → N-27；
   - **G2 期望类型发射**：N-10 / N-20 / N-22 / N-23（一次改「构造点按期望类型」四处全绿）。
1. **N-01**（channel awaiter）—— 长跑 channel 程序必崩，影响最大（`channel<string>` 同样，见 01 目录）；
2. **N-02 / N-03**（range 死循环/负步长、slice abort）—— 一个卡死一个 abort，都是进程级；
3. **N-19 / N-07**（整数字面量回绕、比较运算符漏检）—— 静默错值最伤信任；`Optional`/union `==` 已按文档定为身份语义（N-04），只需补 N-11 的 Sema 拒绝；
4. **N-08~N-12 / N-30**（其余坏 C++）—— channel 元素 > 协程方法 > 保留名；
5. **N-13~N-18 / N-24~N-29 / N-36**（诊断/能力/文档）。

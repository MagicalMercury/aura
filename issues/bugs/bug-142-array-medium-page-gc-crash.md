---
type: bug_report
module: runtime/gc（中页引用更新）+ CodeGen（Array 提升）
sub_module: `updateMediumPageReferences` 遍历记忆集/引用时解引用垃圾指针
status:
  - pending_fix
severity:
  - high
discover_date: 2026-12-10
discovered_by: .test/perf_suite 性能测试程序（bench_iter 的 map/filter/collect）
related_issues:
  - bug-140（同批；GC compact 路径相邻）
tags:
  - gc
  - medium-page
  - compact
  - array
  - crash
---

# [ ] bug-142 —— `collect()` 产生的大 `Array` 进入中页后，GC 更新引用时访问违例

> **一句话摘要**：`range(0, N).map(…).filter(…).collect()` 生成的 `Array`，当元素数达到
> 某个量级（N=100000 ⇒ len≈33334）时，一次 major GC 在
> `GcHeap::updateMediumPageReferences` 里解引用垃圾指针而崩；N=20000（len≈6667）正常。

## 1. 复现

```aura
fun bench_iter(io: Io) {
    let n = 100000                      // ← 20000 时不崩，100000 时崩
    let src = range(0, n)
    let mapped = src.map(fun(x: int) -> int { return x * 2 })
    let filtered = mapped.filter(fun(x: int) -> bool { return x % 3 == 0 })
    let arr = filtered.collect()
    let acc = 0
    for v in arr { acc = acc + v }
    io.println(str(acc))
}

fun bench_gc(io: Io) {                  // 触发 major GC
    for i in range(3000) {
        let p: Person = { name = "person-" + str(i) }
        if i % 100 == 0 { gc_force() }
    }
}
```

`bench_iter(n=100000)` 后调用 `bench_gc` ⇒ 崩。

## 2. 证据（ASAN）

```
ERROR: AddressSanitizer: access-violation on unknown address 0x02a2030d029d
READ memory access
    #0 aura_rt::GcObject::forwarded() const          runtime/types.h
    #1 aura_rt::GcHeap::updateMediumPageReferences() runtime/gc/compact.cpp:1009
    #2 aura_rt::GcHeap::sweepPhaseAll()              runtime/gc/mark_sweep.cpp:619
    #3 aura_rt::GcHeap::majorGc()
    #4 aura_rt::GcHeap::forceGc()
    #5 aura_rt::gc_force_major()
    #6 bench_gc
```

对照（gdb，常规构建）崩点相同，地址 `0x02a2030d029d` 为「非堆、非栈」的构造值
（观测到过 `0x01e0833c0045`、`0x02760340000d` 等不同值，说明是被当作指针的**数据值**）。

**规模阈值实验**（同一程序，只改 `n`）：

| n | collect 后 len | 结果 |
|---:|---:|---|
| 1000 | 334 | ✅ 正常 |
| 20000 | 6667 | ✅ 正常 |
| 100000 | 33334 | ❌ 崩 |

⇒ 与 `Array` 大小（是否进入 medium page）强相关。

## 3. 初步根因（待确认）

`updateMediumPageReferences` 在 `rememberedSet_` 遍历阶段：

```cpp
for (auto* obj : rememberedSet_) {
    if (obj && obj->forwarded()) { … }      // ← obj 是垃圾指针时崩
}
```

`rememberedSet_` 由写屏障 `writeBarrier(parent, …)`（`safepoint.cpp:52`）与 mark 阶段
（`mark_sweep.cpp:481`）写入。怀疑两条路径之一：

1. **写屏障把非 GC 对象当 `parent`**：大 `Array` 的元素写入路径若对「栈上的接口视图 /
   值类型迭代器」调用 `writeBarrier`，会把栈地址记进 `rememberedSet_`。
2. **中页引用表把 Array 的元素值当引用**：`Array<int>` 的元素是 int，若中页的引用
   记录把某些元素偏移当指针，`updatePtr` 就会解引用该 int 值。

## 4. 影响

- 大数组（序列/缓冲区）场景下，任意一次 major GC 都可能崩。
- 规避：保持 `Array` 规模 < 2 万元素（非根治）。

## 5. 状态

`pending_fix`。复现件：`.test/perf_suite.aura` 的 `bench_iter`（把 `n` 调回 100000）+`bench_gc`。

---

## 6. A/B replay 复核（2026-12-12，old-HEAD `9cc316f` vs HEAD `137e8ae`）

> **结论：仍会崩（判定 (c)）—— 缺陷从未被修，S9 不是修复者。**
> 而「跑不出崩溃」的原因找到了：**探针形态**（把逻辑塞进 `main`）会改变 Array 的生命周期，
> 从而**恰好避开**崩溃。这是本笔记 §1 复现件之外的一个陷阱，必须写明。

### 6.1 方法

`git worktree add scripts/_tmp/oldhead 9cc316f` 隔离编译旧版（常规模式 UCRT64 g++，
`build_old/aurac.exe` + `build_old/runtime/libaura_rt.a`），新旧两版用**同一份探针、同一编译命令**跑。
worktree 用完即删（`git worktree list` 只剩主工作区）；旧构建留存于
`scripts/_tmp/oldbuild/{aurac_9cc316f.exe, libaura_rt_9cc316f.a}` 以便复跑。

### 6.2 结果矩阵

| 探针（`scripts/_bug14x_probe/`） | 形态 | 旧版 `9cc316f` | HEAD `137e8ae` |
| :--- | :--- | :--- | :--- |
| `p142_n20000.aura` | **§2 阈值对照**：n=20000，`bench_iter`/`bench_gc` 两函数原样 | ✅ 正常（`len=6667`） | ✅ 正常（`len=6667`） |
| **`p142_orig.aura`** | **§1 原文逐字复刻**：`bench_iter(n=100000)` + `bench_gc` | ❌ **崩 0xC0000005（3/3 稳定）** | ❌ **崩 0xC0000005（3/3 稳定）** |
| `p142_big_array.aura` | 逻辑**塞进 main**（`n=100000`，无独立函数） | ✅ 正常 | ✅ 正常 |
| `p142b_big_array_big.aura` | 塞进 main + n=400000 | ✅ 正常 | （未跑，已被上一条解释） |

**新旧完全一致** ⇒ 与 S9（`f6421fd`）无关，缺陷自 2026-12-10 至今原样存在。

### 6.3 崩溃点核对（与 §2 逐帧一致）

新版 HEAD 带 `-g` 的 gdb 栈：

```
#0 GcObject::forwarded(this=0x27c0038)          runtime/types.h:205
#1 GcHeap::updateMediumPageReferences           runtime/gc/compact.cpp:1009
#2 GcHeap::sweepPhaseAll                        runtime/gc/mark_sweep.cpp:619
#3 GcHeap::majorGc                              runtime/gc/mark_sweep.cpp:55
#4 GcHeap::forceGc                              runtime/gc/safepoint.cpp:345
#5 gc_force_major                               runtime/gc/gc.h:885
#6 bench_gc                                     p142_orig.cpp:209
```

⇒ 与 §2 的 ASAN 栈**同一函数、同一行号**。

### 6.4 最小化实验（触发条件的边界，全部在 HEAD 上跑）

| 探针 | 内容 | 结果 |
| :--- | :--- | :--- |
| `p142_min_a` | 子函数里 `range(0,100000).collect()` → 返回 → **一次** major GC | ✅ 不崩 |
| `p142_min_b` | 同一 Array 在 main 里**存活**到 GC 之后 | ✅ 不崩 |
| `p142_min_c` | **两个函数原样**（`bench_iter`+`bench_gc`），但 `bench_iter` 里**去掉 map/filter** | ✅ 不崩 |
| `p142_min_d` | 同 min_c 但把 `bench_iter` 的体内联进 main | ✅ 不崩 |
| `p142_min_e` | `p142_orig` 逐字相同，仅把 `println` 改成多打印 `len` | ❌ **崩** |
| **`p142_min_f`** | **只要 `range(0,100000).map(...).collect()`（去 filter）+ 子函数 + `bench_gc`** | ❌ **崩** |

⇒ 触发条件的两个必要成分：
1. **`map()` 的中间迭代器对象**（`min_c` 用 `range(...).collect()` 直接收就不崩）；
2. **建在子函数里**（`min_b`/`min_d` 在 main 里不崩）+ 后续 `bench_gc` 的**多次** major GC
   （`min_a` 只有一次 GC 不崩）。

### 6.5 §3 根因方向的修正

§3 的假设 2（「中页引用把 Array 的元素值当指针」）**与最小化结果不符**：
不崩的 `min_c` 同样有 10 万元素的 `Array<int>`，`min_a` 也有 10 万元素的 Array 并跑了 major GC。
更符合证据的方向是**迭代器对象（`MapIter`/`FilterIter`）的堆对象在子函数返回后不可达，
而中页的陈旧引用/记忆集仍指向它们**（`updateMediumPageReferences` 解引用的是这类坏指针），
而不是 Array 元素值被当指针。**该方向未做进一步证实（本批只判定，不修复）**。

### 6.6 待办（下一批）

- 用 `p142_min_f` 作为最小复现件继续定位 `rememberedSet_` / 中页引用记录的写入侧；
- `.test/perf_suite.aura` 的 `bench_iter` 在修复前**不要**按 bug-142 放开到 100000；
- `p142_big_array` 应作为「假阴性反例」保留，提醒后续复盘「塞进 main 会改变结论」。

### 6.7 Lead 独立复核（2026-12-12）

对 §6.2 的结论做了**第二次独立验证**，且链路比 6.1 更严格：

- **6.1 的一个技术疑点**：`src/main.cpp:356` / `:840` 把 runtime 库路径**硬编码**为
  `build/runtime/libaura_rt.a`（相对 cwd）。若旧版用 `cmake -B build_old` 构建、而 aurac 仍在
  cwd 下找 `build/runtime/…`，则链接到的库**不一定是旧 runtime** —— 而 S9 恰好改了
  `runtime/gc/{roots,safepoint}.cpp` 与 `runtime/gc/gc.h`（`9cc316f..HEAD` 的 runtime 变更为
  8 files / +481−46）。这一点不澄清，「旧版也崩 ⇒ 与 S9 无关」就有伪证风险。
- **因此重建了一份纯净旧树**：`git worktree add scripts/_tmp/oldhead2 9cc316f`，用 **`build`**
  （不是 `build_old`）构建 ⇒ cmake 明示「aura_rt: 作为子模块构建」，`build/runtime/libaura_rt.a`
  即旧库；cwd 设为旧树根 ⇒ `builtins/` 与库路径都指向旧树。
  **旧 codegen + 旧 runtime + 旧 builtins + 旧头，四个维度全旧**。
- 结果：`p142_orig.aura` 在该纯净旧树下 **rc=139（SIGSEGV）3/3 稳定**，与 HEAD 的 3/3 一致。
- 旁证（HEAD）：`p142_big_array`（塞进 main）3/3 rc=0、`p142_n20000` 3/3 rc=0，与 §6.2 一致。

⇒ **§6.2 的判定成立**，且已排除「旧 codegen + 新 runtime 混搭」这一可能的伪证来源。
**后续任何 A/B 复核都必须注意**：Aura 的 aurac 硬编码 `build/runtime/libaura_rt.a`，
换 commit 做对照时**构建目录名必须与 aurac 的硬编码一致**，否则 runtime 会悄悄串味。

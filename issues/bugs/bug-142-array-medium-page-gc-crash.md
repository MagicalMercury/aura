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

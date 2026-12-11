---
type: bug_report
module: runtime/gc + CodeGen（Optional 提升与 desc）
sub_module: `make_optional<T>` 对非堆元素类型的堆分配 + GC compact 扫描
status:
  - pending_fix
severity:
  - high
discover_date: 2026-12-10
discovered_by: .test/perf_suite 性能测试程序构造时崩溃（bench_optional）
related_issues:
  - bug-136（同批构造探针时发现；无直接因果）
tags:
  - gc
  - optional
  - compact
  - crash
  - codegen
---

# [ ] bug-140 —— `Optional<int>`（非堆元素）被堆分配，GC compact 时访问违例

> **一句话摘要**：`fun maybe(x: int) -> Optional<int> { … some(x) … }` 的 `Optional<int>` 被
> `GcHeap::alloc` 分配为 GC 堆对象（`desc = Optional<int>::desc()`），随后一次 major GC 的
> `updateObjectAllFields` 解引用其字段时崩在 `GcObject::forwarded()`。

## 1. 复现

```aura
fun maybe(x: int) -> Optional<int> {
    if x % 2 == 0 { return some(x) }
    return none()
}

fun bench_optional(io: Io) {
    let acc = 0
    for i in range(200000) {
        match maybe(i) {
            None => { acc = acc + 1 }
            int v => { acc = acc + v }
        }
    }
    io.println(str(acc))
}
```

调用 `bench_optional` 后于后续 GC 阶段崩溃（windows exit `0xC0000005`）。

## 2. 证据（gdb 栈）

```
#0  aura_rt::GcObject::forwarded(this=0x57b0060)          runtime/types.h:205
#1  aura_rt::GcHeap::updateObjectAllFields(obj=0x2cd03f8)  runtime/gc/compact.cpp:699
#2  … updateAllReferences(CompactScope::Young)            runtime/gc/compact.cpp:456
#9  aura_rt::GcHeap::compact(…)                            runtime/gc/compact.cpp:126
#13 aura_rt::GcHeap::tryAllocSlow(size=24, desc=Optional<int>::desc())
#16 aura_rt::make_optional<int>(v=43448)                   runtime/builtin/optional.h:93
#17 lambda → #18 maybe(x=43448) → #19 bench_optional
```

- `Optional<int>` 的 `sizeof` = 24（堆分配尺寸），被作为**独立 GC 对象**管理。
- 该对象只有「值字段」（int），但 GC 仍按 `desc` 遍历其字段并在 compact 时调用
  `forwarded()` 解引用 —— 得到的不是合法 `GcObject*`。

## 3. 初步根因（待确认）

两种可能，需进一步定位：

1. **`Optional<T>` 对非堆 `T` 不应堆分配**：`int | None` 在本仓库设计上是**全值 variant**
   （`example/used/6.aura` 注释：「int 非堆不折叠 → `std::variant<int32_t, NoneType>` 全值」）。
   显式写 `Optional<int>` 时走了 `make_optional<int>` 的堆路径，与该设计冲突。
2. **`Optional<int>::desc()` 的字段描述错误**：即使堆分配，desc 应声明「无 GC 指针字段」，
   GC 就不该对 int 字段调用 `forwarded()`。

⚠️ 注意：`int | None`（隐式装箱）在本程序里**不崩**（bench_optional 改用 `let v: int | None = i % 7`
后通过），差异只在「是否显式 `Optional<int>` 返回类型」。

## 4. 影响

- 任何显式声明 `Optional<值类型>`（int/float/bool 等）并返回它的函数，在后续 GC 时崩溃。
- 与 bug-141 同源（都涉及「非堆 union 类型被当 GC 对象」），但触发路径不同。

## 5. 状态

`pending_fix`。复现件：`.test/perf_suite.aura` 的 `maybe` + `bench_optional`（原始版本，
已被绕开；复现时恢复 `-> Optional<int>` + `some(x)` 即可）。

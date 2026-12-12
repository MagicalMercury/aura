---
type: bug_report
module: runtime/gc + CodeGen（Optional 提升与 desc）
sub_module: `make_optional<T>` 对非堆元素类型的堆分配 + GC compact 扫描
status:
  - cannot_reproduce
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

~~`pending_fix`~~ → **`cannot_reproduce`（2026-12-12 复核，见 §6）**。
复现件：`.test/perf_suite.aura` 的 `maybe` + `bench_optional`（原始版本，
已被绕开；复现时恢复 `-> Optional<int>` + `some(x)` 即可）。

---

## 6. A/B replay 复核（2026-12-12，old-HEAD `9cc316f` vs HEAD `137e8ae`）

> **判定：(b) 当初笔记的观察有误。** 五个形态在**旧版与新 HEAD 上全部不复现**（10/10 不崩），
> 且代码证据表明 §3 的假设 2 不成立 —— 原笔记把「触发 GC 的那次分配」误读成了「崩源对象」。

### 6.1 方法

`git worktree add scripts/_tmp/oldhead 9cc316f` 隔离编译旧版（常规模式 UCRT64 g++），
新旧两版用**同一份探针、同一编译命令**跑。`builtins/` 在 `9cc316f..HEAD` 之间**无差异**
（`git diff --stat 9cc316f HEAD -- builtins/` 为空）⇒ 旧 aurac 借用主工作区 `builtins/` 无污染。
worktree 用完即删；旧构建留存 `scripts/_tmp/oldbuild/{aurac_9cc316f.exe, libaura_rt_9cc316f.a}`。

### 6.2 结果矩阵（全部 rc=0，无 0xC0000005）

| 探针（`scripts/_bug14x_probe/`） | 形态 | 旧版 `9cc316f` | HEAD `137e8ae` |
| :--- | :--- | :--- | :--- |
| `p140_optional_int.aura` | 原探针：`match maybe(i)` 消费 + 末尾 `gc_force()` | ✅ `acc=1410065408` | ✅ 同 |
| **`p140_orig.aura`** | **§1 原文逐字复刻**（`bench_optional(io)` 独立函数 + `range(200000)`） | ✅ | ✅ |
| `p140b_optional_int_big.aura` | 加强：`range(2000000)` + 每 1000 次 `gc_force()` | ✅ `acc=-727379968` | ✅ 同 |
| `p140_live.aura` | 变形：`let o = maybe(43448)` **存活**到 major GC（笔记栈里的存活对象形态） | ✅ `v=43448` | ✅ 同 |
| `p140_after142.aura` | 变形：`bench_iter(n=100000)` 先跑（= perf_suite 顺序）再 `bench_optional` | ✅ `optional done` | ✅ 同 |

（`acc` 是 int32 溢出值，非异常；`1410065408` = 200000 项和的 int32 回绕。）

### 6.3 代码证据：§3 的假设 2 不成立

`runtime/builtin/optional.h:72-77` 是 `Optional<T>::desc()` 的**兜底分支**：

```cpp
} else {                       // 非指针 / 非接口视图 / 非 Any / GcPtrLayout<T>::count == 0
    static const TypeDescriptor d = {
        sizeof(Optional<T>), 0, nullptr, 0, nullptr, 0, nullptr, nullptr
    };                         // ↑ 0 个 GC 字段
    return d;
}
```

`int` 走的就是这个分支 ⇒ **`Optional<int>` 的 desc 声明「零个 GC 字段」**，
`updateObjectAllFields` 不会对它的 `value_`（int）调用 `forwarded()`。
§3 假设 2 担心的「对 int 字段调用 forwarded()」在当前（以及 `9cc316f`）代码里**根本不会发生**
（`GcPtrLayout<int>::count == 0`）。

### 6.4 笔记错在哪一步

§2 的栈是**对的**，但**解读错了**：

```
#5  gc_force_major()
#4/#17 … bench_optional
#16 make_optional<int>(v=43448)          ← 这次 alloc 只是「触发 GC 的那次分配」
#13 GcHeap::tryAllocSlow(size=24, desc=Optional<int>::desc())
#9  GcHeap::compact(...)
#1  GcHeap::updateObjectAllFields(obj=0x2cd03f8)
#0  GcObject::forwarded(this=0x57b0060)   ← 崩在【别的对象】的字段上
```

- `#13` 的 `desc=Optional<int>::desc()` 说明「这次分配请求触发了 slow path / GC」，
  **不代表** `obj=0x2cd03f8` 就是这个 `Optional<int>`；
- `updateObjectAllFields` 遍历的是 `obj` 的字段，而 `Optional<int>` 的 desc 零字段 ⇒
  对 Optional 调用它**不会解引用任何东西** ⇒ 崩的那个对象必然是**别的类型**（陈旧/坏指针）；
- 再加 §3 自己写的「⚠️ `int | None`（隐式装箱）在同一程序里**不崩**」——若真凶是
  「Optional 值类型被堆分配」，隐式装箱形态同样会被堆分配，不应有差别 ⇒ 该差异本身就否定了原假设。

⇒ 原观察很可能是**把触发者当成了崩源**。

### 6.5 疑为 bug-142 的次生现象（未证实，待 142 修复后复核）

- bug-140 的崩溃栈走 `compact → updateAllReferences(Young)`，bug-142 走
  `sweepPhaseAll → updateMediumPageReferences`，**两者都是 major GC 内部的陈旧指针遍历**；
- 本次实测：**单独跑 `bench_optional` 任何形态都不崩**；而 bug-142 已实测在 HEAD 上
  **仍会崩**（见 bug-142 笔记 §6，`p142_orig` 新旧各 3/3 稳定复现）；
- 但 `p140_after142`（bench_iter 先跑 + bench_optional）**也不崩** ⇒ 顺序本身不足，
  中间还需要 bug-142 的 `bench_gc` 那 30 次 major GC 才会把堆搞坏。

⇒ **最可能的解释**：140 是 142 在**同一份 perf_suite 程序**里、由后续分配触发的
另一个观测点。**待 bug-142 修复后按完整 `bench_optional` 场景复核**；若届时仍不复现，本笔记可关闭。

### 6.6 后续动作

- 保持 `cannot_reproduce`（**不关闭**：未修复、也未证实不存在，只证实「按笔记的复现路径跑不出」）；
- 复现路径已在 §6.2 全部列出，任何人可按上表 5 个探针复跑（旧构建已留存）；
- 若后续要做 ASAN/TSan 复核：**禁止** `ASAN_Test.ps1`（它会 `Remove-Item -Recurse` 整个
  `runtime/build` 并重配成 ASAN，会毁掉回归基线）—— 须在**独立目录** `runtime/build-asan` 里配置。

### 6.7 bug-142 修复后的复核（2026-12-12，同日）

bug-142（记忆集死对象 UAF）修复并全量回归通过后，用**同一个修复后的 runtime** 重跑本笔记
§6.2 的两个关键探针：

| 探针 | 修复前（HEAD `137e8ae`） | **142 修复后** |
| :--- | :--- | :--- |
| `p140_orig`（§1 原文复刻） | rc=0 | **rc=0** |
| `p140_after142`（`bench_iter(n=100000)` 前置 + `bench_optional`） | rc=0 | **rc=0** |

⇒ **仍不复现**。结论建议（**是否关闭由 Lead 决定，本笔记 status 未改**）：
- 本笔记「当初把触发 GC 的那次分配误读成崩源对象」的判断未变（`Optional<int>::desc()` 仍是零 GC 字段）；
- 同时 141/142 那条「记忆集死对象」根因已被独立证实并修好，**而本笔记的复现路径仍然不崩**
  ⇒ 进一步支持「140 是一个不存在的缺陷（或早已随某次无记录改动消失），应关闭为
  `invalid`/`cannot_reproduce` 并保留本条复核记录」；
- 保持 `cannot_reproduce` 现状直到 Lead 裁决。

### 6.7 Lead 独立复核（2026-12-12）

在 HEAD `137e8ae` 上独立复跑 §6.2 的五个探针，**每个 2 轮**，全部 `rc=0`：

| 探针 | rc（两轮） | 输出摘要 |
| :--- | :--- | :--- |
| `p140_orig` | 0 / 0 | `1410065408` + `after gc ok` |
| `p140_optional_int` | 0 / 0 | `acc=1410065408` + `after gc ok` |
| `p140b_optional_int_big`（2M） | 0 / 0 | `acc=-727379968` + `after gc ok` |
| `p140_live` | 0 / 0 | `before gc` / `after gc ok` / `v=43448` |
| `p140_after142` | 0 / 0 | `-961600630` / `iter done` / `1410065408` / `optional done` |

⇒ **(b) 判定成立**：按笔记 §1 的复现路径，新旧版本都跑不出崩溃。

附带旁证：`p140_after142` 输出的 `-961600630` 与 `p142_big_array`（「逻辑塞进 main」形态）
**完全相同** —— 说明该探针走的正是 bug-142 那条**不崩**的路径，进一步印证
「把逻辑塞进 main 会改变结论」（见 bug-142 笔记 §6.4/§6.6）。

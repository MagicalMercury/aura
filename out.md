# change.md 审查报告（feature-15 S5–S9：GC 根表化）

> 审查对象：`change.md`（999 行，S5–S9 实施稿，含 `RootFrame` / `Scope` / GC 两阶段 / CodeGen 双轨）。
> 重点：UB、UAF、GC 死锁、指针错位。
> 裁决：**需修改（Changes Requested）——2 项 P0 + 3 项 P1 + 5 项 P2**。终审的 `Scope` 守卫方向已正确吸收；新问题集中在**槽位不回收**、**帧 id 不恢复**与**测试对象选择**。

---

## 1. P0

### P0-1 ❌ `Scope` 析构用 `clearRange` 只置空、不回收槽位 ⇒ `slots_` 随循环单调增长

§1 的 `Scope`：

```cpp
struct Scope {
    explicit Scope(RootFrame& f) noexcept : f_(f), mark_(f.count()) {}
    ~Scope() noexcept { f_.clearRange(mark_, f_.count()); }   // 只置空
};
```

`clearRange` 只把 `slots_[i] = nullptr`，**`slots_.size()` 不变**。时间线模拟：

```aura
let i = 0
while i < 1000000 {
    let s = "x" + str(i)   // 每轮 add 2~N 个槽
    i = i + 1
}
```

- 每轮迭代的块 `Scope` 析构只清空内容，**槽位不复用**；
- `slots_` 大小 = 累计 add 次数（百万级）⇒ **内存单调增长**（每槽 8B，百万轮 ≈ 数 MB~数十 MB）；
- 每次 GC 遍历 `count()`（历史空槽全扫）⇒ O(累计) 空转；
- 长时间运行的程序 ⇒ **OOM / GC 停顿爆炸**（不是直接 UAF，但会把运行时拖死）。

**文档内部矛盾**：§7.5 写「`Scope` 析构后 `count()` 回到 `mark`」，但实现不缩容、测试 #10 也只断言 `slot(i)==nullptr`（未断言 count）——该「一致性 ✅」是**错误声明**。

**修法（写进 §1 与 §6.7）**：`Scope` 析构改为**截断**（保留 capacity）：

```cpp
struct Scope {
    explicit Scope(RootFrame& f) noexcept : f_(f), mark_(f.count()) {}
    ~Scope() noexcept { f_.truncate(mark_); }   // resize(mark_)：缩容、不分配、noexcept
};
// RootFrame 新增：
void truncate(uint32_t n) noexcept {
    if (n < slots_.size()) slots_.resize(n);
}
```

- 槽位 LIFO 复用（生成侧 add 与块嵌套严格栈序 ⇒ 安全）；
- 嵌套块内层先 `truncate` 到内层 mark、外层再 truncate 到外层 mark；
- IIFE 同款；
- 测试 #10 增加 `EXPECT_EQ(f.count(), base)`（真正锁住「回归」语义）。

### P0-2 ❌ `emitRootFrame` 切换 `currentFrameId_` 后不恢复 ⇒ 闭包体之后的函数体块引用未声明的 `_rf_<closureId>`

§6.6：

```cpp
void CodeGenerator::emitRootFrame(std::ostream& out) {
    if (!frameRoots_ || rootGroups_ == 0) { frameEmitted_ = false; return; }
    currentFrameId_ = nextFrameSeq_++;   // ← 覆写，无保存/恢复
    ...
}
```

`genFunExprCallableObj` / `genGcUClosure` 在**外层函数体生成过程中**生成闭包体，调用 `emitRootFrame` 后 `currentFrameId_` = 闭包帧 id。闭包体生成结束返回外层后：

```aura
fun f() {
  let g = fun(a: int) { ... }   // 闭包体生成 ⇒ currentFrameId_ = 闭包 id
  if (x) { let s = "x" }        // genBlock 守卫生成：_rf_<闭包id> ← 未在 f 的作用域声明
}
```

生成的 C++ 引用 `_rf_<closureId>`（闭包体内部局部）⇒ **编译失败**。嵌套闭包（三级）同理，且 `nextBlockId_ = 0` 在闭包体重置后，外层后续块 id 从闭包计数继续（不同作用域同名可编译，但更易混淆）。

**修法**：`emitRootFrame` 改为返回分配的 id，调用点保存/恢复：

```cpp
uint32_t oldFrame = currentFrameId_;
bool     oldEmitted = frameEmitted_;
emitRootFrame(out);
... 生成闭包体 ...
currentFrameId_ = oldFrame;      // 恢复
frameEmitted_   = oldEmitted;
```

或成员栈 `std::vector<uint32_t> frameIdStack_`（RAII push/pop），推荐后者（嵌套闭包天然栈序）。

---

## 2. P1

### P1-1 ❌ 单测用 `intern_string` 分配对象来测「回收」——intern 池是 Global 根，对象永不回收

§7.1 的 `allocateGcObjectForTest` = `aura_rt::intern_string(tag)`；而 [string.cpp:70-76](file:///d:/you/Aura/runtime/builtin/string.cpp#L70-L76) 的 intern 缓存是：

```cpp
static GcRootHandle<GcString*>* _cache[2048] = {};
... new GcRootHandle<GcString*>(make(buf, len), GcRootScope::Global)
```

**每个 interned 字符串都是 Global 根** ⇒ `RootFrame_ClearSkips`（#3）、`DtorUnregisters`（#6）、`ScopeClearsOnEarlyExit`（#10）的 `EXPECT_EQ(w.get(), nullptr)` **必然失败**（对象被 intern 池保活）。

**修法（二选一）**：

1. 换非 intern 的分配（如 `GcString::from(std::to_string(k))`、`Array<int32_t>` 新对象——需 step 0 实测「无根后可回收」）；
2. 若坚持 intern：**不能**用它测回收，只能测「存活」（#4/#5 可用），#3/#6/#10 必须换对象。

change 的 step 0 只验证了 `intern_string` 可用与 weak 回收语义，**漏了「intern 对象本身是否可回收」**——补进 step 0。

### P1-2 ⚠️ `RootFrame_CrossThread` 用裸 `std::thread` 调 `gc_force_major`，线程未注册根表/停靠

§7.1 的用例：

```cpp
std::thread b([] { gc_force_major(); });
b.join();
```

`gc_force_major` → `GcHeap::forceGc()` 的 STW 停靠协议基于已注册线程的 `threadRootLists_`/safepoint 协作；裸 `std::thread` **未 `registerThread`**。可能后果：

- `forceGc` 断言/崩溃（要求调用线程在根表/停靠集合中）；
- 或 GC 发起者不等待自己 ⇒ 看似通过，但**前提「A 已停靠」不成立**——A 只是「不再 add」，若 A 在 B 的 GC 期间析构帧（本用例 A 在 `b.join()` 后才析构 ✓）尚可；换用例即数据竞争。

**修法**：step 0 实测该调用是否合法；不合法则改用 Aura 的线程注册 API（`GcHeap::registerThread()` 一类）或把用例降级为「A 构造帧 → A 不操作 → B GC → 校验」并注明「B 是 GC 发起者、A 不参与停靠」的前提。**不得**把「A 持续 add + B 同时 GC」写成用例。

### P1-3 ⚠️ IIFE 守卫的落点清单缺失

§6.10 只给了「IIFE 函数体第一条语句生成 `RootFrame::Scope`」的形态，没有列出**具体 IIFE 生成点**（`genGcRootedArgs` 之外还有哪些：`genErasedWrap`、UnionBoxing 的 IIFE、`_dsp_h` 分派 IIFE 等）。漏一处 ⇒ 该 IIFE 内 add 的临时槽无守卫 ⇒ 出 IIFE 后悬垂 ⇒ **与终审 P0-1 同类的 UAF 窗口**。

**修法**：给出「所有生成 `{ ... }()` 的函数 → 各自加守卫」的清单（用 `rg '\[&\]' src/CodeGen` 逐个核对），或统一在 IIFE 生成辅助函数里注入。

---

## 3. P2

1. **`nextBlockId_` 跨闭包重置**：不同块作用域同名可编译 ✓；建议改全局唯一（`nextBlockId_` 不重置）便于阅读产物。
2. **`parseRootGroups` 的 include**：`std::string_view`（`<string_view>`）、`std::exit`（`<cstdlib>`）需确认 main.cpp 已包含。
3. **`frameRootsHead_` 判据说明**：§8.1「6 处」与实际（gc.h 1 + roots.cpp 5）一致 ✓；plan 的「5/7 以语义为准」说明保留。
4. **§7.5 的「count 回到 mark」**：随 P0-1 修正（实现改 truncate + 测试加 count 断言）。
5. **`EXPECT_EQ` 可打印性**：step 0 已提 ✓（`GcObject*` 可能需改 `EXPECT_TRUE`）。

---

## 4. 已确认正确（重点复核）

1. **`Scope` 覆盖提前退出**：C++ 作用域析构对 `break`/`continue`/`return`/内层 catch/异常展开均生效；测试 #10 的 `goto` 是等价机制 ✓；§7.5 的未覆盖缺口说明如实 ✓。
2. **mark/update 的 `std::memcpy` 读/写**（§4/§5）与 `mark_sweep.cpp:90`、`compact.cpp:414/420` 的既定标准一致；`isGCAddress` 防御保留 ✓。
3. **锁序**：`frameRootsM_` 只与 `markStackM_` 单向嵌套（`markRootEnqueue` 仅 GC 调用）；与 `threadRootLists_m_`/`globalRoots_m_` 串行；无新增死锁 ✓。
4. **`RootFrame()`/`add()` 去 noexcept、析构/查询/clear 保持 noexcept** ✓（与 §0.2 决策 6 一致）。
5. **`~RootFrame` 先摘链后释放 slots_**、vector 在系统堆、槽地址不随扩容搬移 ✓。
6. **`GcRootHandle` 四模式全保留**（Ref/Value/Global/ViewRoot）与 `handles.h:25-29/44-50` 一致 ✓。
7. **weak 句柄在 compact 后返回新地址**：[compact.cpp:443-446/954-957](file:///d:/you/Aura/runtime/gc/compact.cpp#L443-L446) 更新 `weakHandles_` ⇒ 测试 #5 的 `EXPECT_EQ(var, w.get())` 成立 ✓。
8. **`useFrameRoot(rootGroups_)` 的语义**（任一组开启 ⇒ 守卫）与 `useFrameRoot(uint32_t)` 签名匹配 ✓。
9. **`frameEmitted_`/`needGuard`**：无帧的块不生成守卫、裸块（`opensScope=false`）变量提升由外层覆盖 ✓。
10. **闭包两种形态**（普通栈帧 / 协程堆帧）与协程挂起不析构一致 ✓；IIFE 复用外层帧 ✓。
11. **单测 suite `GcRootFrame`** 与 `test_main.cpp:44` 的 suite 精确匹配一致；`test/CMakeLists.txt` GLOB 收源 ✓。
12. **`RootFrame_DtorUnregisters`/`Nested`/`ReassignFollows`** 的槽语义正确（除 intern 对象问题）✓。

---

## 5. 最终裁决

- [ ] 通过（Approve）
- [x] 需修改（Changes Requested）
- [ ] 驳回

**最小修订集**：

1. **P0-1**：`Scope` 析构改 `truncate(mark_)`（`slots_.resize`），测试 #10 加 `count()` 断言；
2. **P0-2**：`emitRootFrame` 的帧 id 保存/恢复（栈式），补闭包/嵌套闭包说明；
3. **P1-1**：单测换非 intern 分配（或补 step 0 验证 intern 可回收，二者取一）；
4. **P1-2**：CrossThread 实测线程注册/降级为前提；
5. **P1-3**：IIFE 守卫落点清单；
6. P2 随 change 细化。

**UB/UAF 结论**：`Scope` 守卫已正确消除「提前退出悬垂槽 → compact 写回栈」的 UAF 路径；剩余风险是 **P0-1 的资源增长**（非 UAF，但长跑必炸）、**P0-2 的编译失败**（若被错误修复为跨帧引用则变成槽错帧的 UAF）、**P1-2 的跨线程未注册 UB**、**P1-1 的测试无效**（会掩盖真实回收行为）。修完 2 项 P0 与 P1-1/2 后可进入 S5。

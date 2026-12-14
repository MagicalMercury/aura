# CT_BUGS_ROUND3 统一修复 plan

> **来源**：`plan/CT_BUGS_ROUND3.md`（第三轮外部报告，1040 行，含编译/运行性能基线 + 三批 bug 挖掘）
> **业主指令（2026-12-14）**：「这边的 bug 需要你弄成一个 plan，统一一批修复。现在就开始调查，可以分批调查」
> **本 plan 范围**：只做**缺陷修复**。报告里的性能分析与热点（§一~§三）不在本轮。
> **执行方式**：分批串行（AGENTS.md §五），每批一个子 Agent，Lead 独立复验。

---

## 0. 口径与前置说明（**必读**）

### 0.1 报告里的路径不可直接使用

报告所有探针路径形如 `/workspace/ct_probe/edge3/n22_where_user_iface.aura`、`/workspace/fc3/code`，
那是**外部 Linux 机器**。本地没有这些文件。

⇒ **每个 bug 的探针都要在本地重写**（放 `scripts/_tmp/r3/<id>/`），按报告描述还原最小用例。
写完必须先在本机复现（确认症状与报告一致），再动手修。**复现不了的不修，回报说明。**

### 0.2 报告结论需要复核（已核实的部分）

Lead 已抽查核实，以下与报告一致：

| 项 | 报告说法 | 本地核实 |
| :-- | :-- | :-- |
| 9.1 `\|>` | `genPipeExpr` 返回注释、`inferPipe` 返回右值类型 | ✅ `ExprAccess.cpp:638-642` `return "/* pipe_expr */"`；`ExprInferMisc.cpp:482-485` `return inferExpr(*e.right)` |
| 8.1 Channel | `std::deque<T>` 无 GC 扫描面 | ✅ `channel.h:22-23`；**全文件无任何 `TypeDescriptor`/`_desc`/`GcPtrLayout`** |
| 5.1 where 回归 | `adapterTrack` 单轨后泛型体仍按成员调用 | ✅ `DeclFun.cpp:836`（`adapterTrack` 定义）、`:853`（分支）、`:881`/`:914`（发射点） |
| 5.0 Linux 构建 | `io.cpp` 的 `event_loop.h` include 只在 `_WIN32` 内 | ✅ `io.cpp:15-18`；而 `EventLoop` 用在 `:89/:95/:165`（前两处跨平台） |

其余 bug 的坐标由各批子 Agent 自行核实。

### 0.3 与既有 bug 的关系（**去重**）

| 报告编号 | 已有登记 | 处置 |
| :-- | :-- | :-- |
| **BUG-K**（throw 自定义字段） | 就是 **bug-191**（`blocked`，等 feature-23） | **本轮不做**，归 feature-23 |
| **BUG-C**（`#reflect.metadata()` 返回 List） | 已按 List 语义更新 README（`79c4871`）；报告指的是**报错文案仍误导** | 降级为「文案改进」，并入批 F |
| 5.3（给导入 record 定义扩展方法） | 与 **bug-194**（跨模块重名）相邻但不同 | 独立修（批 E） |
| 8.3（`int()/float()` 实参不校验）+ 9.13（空白裁剪不对称） | 同族（`int/float` 内建） | 合并到同一批，但**分开改**（一个校验面、一个实现面） |

---

## 1. 完整清单（34 项，按报告编号）

### 1.1 §4.2 旧 bug（上一轮已报未修，5 项）

| ID | 现象 | 严重度 | 备注 |
| :-- | :-- | :-: | :-- |
| BUG-1 | 导入 record/interface 出现在**函数/方法签名** → 伪 `template<class P>` | **P1** | 多模块头号阻断；上轮只修了导入 enum |
| BUG-2 | `[Interface]` 列表 → `cannot convert 'Sq*' to 'Shape'` | P2 | 接口视图入容器 |
| BUG-3 | 跨模块 `str(对象 impl Stringer)` | P2 | 与 8.7 同族 |
| BUG-K | `throw` 自定义字段 | — | = bug-191，**归 feature-23，本轮不做** |
| BUG-C | `#reflect.metadata()` 误导文案 | P3 | 语义已定，只剩文案 |

### 1.2 §5 本轮新发现（6 项）

| ID | 现象 | 严重度 | 回归? |
| :-- | :-- | :-: | :-: |
| **5.0** | Linux 下 `aurac` 编不过：`io.cpp` 缺 `event_loop.h` | **P0（构建阻断）** | 既有 |
| **5.1** | `where { T impl I }` 泛型体内调用接口方法 → **链接失败** | **P0（回归）** | **fc2 通过 ⇒ 回归** |
| 5.2 | 类型推断失败诊断伪装成「列表元素类型」错误 | P2 | ①非回归，②③新 |
| 5.3 | 给导入 record 定义扩展方法 → 给外部 struct 定义成员 | P2 | 新 |
| 5.4 | 协程化 impl 方法签名与接口/适配器不一致 | P3 | 非回归（fc2 也坏） |
| 5.5 | enum 的 `impl` 声明被接受但无法使用 | P3 | 非回归 |

### 1.3 §8 第二批（12 项）

| ID | 现象 | 严重度 |
| :-- | :-- | :-: |
| **8.1** | **Channel 里的堆对象不被 GC 追踪 → `gc_force()` SIGSEGV** | **P0** |
| **8.2** | 整数除零 → SIGFPE/SIGILL，且 `try/catch` 接不住 | **P0** |
| 8.3 | `int()` / `float()` 收非字符串实参 → 一律按字符串解析发射 | P1 |
| 8.4 | 泛型函数返回泛型 record 字面量 → `gc_alloc<Box>` 丢类型实参 | P1 |
| 8.5 | `[int \| string]` 列表字面量不把元素装箱成 union | P2 |
| 8.6 | 跨模块调用带默认参数的函数 → `too few arguments` | P2 |
| 8.7 | `str(path)` 不可用（Path 的 Stringer impl 不被 str 使用） | P3 |
| 8.8 | 泛型函数 `T \| string` 返回类型不接受 `T` 值 | P3 |
| 8.9 | `reflect.call` 无法调用顶层自由函数 | P3 |
| 8.10 | 零参注解器省略括号 → 报「`#const` 引用未定义」 | P3 |
| 8.11 | 深递归 ~20 万层 → SIGSEGV，无任何诊断 | P2 |
| 8.12 | 用户接口的「自由泛型」方法无法调用；显式 `<U>` 又不允许 | P3 |

### 1.4 §9 第三批（11 项）

| ID | 现象 | 严重度 |
| :-- | :-- | :-: |
| 9.1 | `\|>` 管道运算符完全未实现（文档却列为运算符） | P1 |
| 9.2 | `throw` 非 record 值 → 生成 `_e.file` 等成员访问 | P1 |
| 9.3 | `for x in <不可迭代值>` → codegen 解引用标量 | P1 |
| 9.4 | `match Optional<T>` 不做穷尽检查，静默落空 | P2 |
| 9.5 | union 重复成员未归一化 → `ValueVariant<int, int>` | P2 |
| 9.6 | `str(float)` 固定 6 位有效数字，信息静默丢失 | P3 |
| 9.7 | 非法转义静默接受；未闭合字符串报无关错误 | P3 |
| 9.8 | `spawn` 体不能声明 `throws` | P3 |
| 9.11 | 向已关闭 channel `send` → 静默丢弃 | P2 |
| 9.12 | 枚举值无法字符串化（`str(Color.Red)` 被拒） | P3 |
| 9.13 | `int()`/`float()` 空白裁剪不对称（只裁前导） | P3 |

**合计 34 项，本轮要做 33 项**（BUG-K 归 feature-23）。

---

## 2. 分批方案（6 批，按「崩溃/构建 → 坏 C++ → 语义 → 可用性」排序）

> 每批：**先本地重建探针复现 → 再修 → 全量回归 → Lead 独立复验**。
> 批次间有依赖的显式标注。

### 批 A —— P0：崩溃与构建阻断（4 项）

| # | bug | 修法方向 | 依赖 |
| :-: | :-- | :-- | :-- |
| A1 | **5.0** Linux 构建 | `io.cpp:15-18` 把 `#include "../event_loop.h"` 移出 `#ifdef _WIN32`（`win_iocp.h` 仍留条件内） | 无（一行） |
| A2 | **5.1** where 回归 | 二选一，**倾向前者（更小）**：① `adapterTrack` 分支同时发射 `Rec::m() { return Adapter::mImpl(this, ...); }` 转发定义；② 让泛型体内 `T.method()` 在命中 `where { T impl I }` 时按 `Adapter::methodImpl` 发调用。另：`struct Rec` 里的 `int32_t area();` 悬空声明要一并去掉 | 无 |
| A3 | **8.1** Channel GC | 给 `Channel<T>` 生成 `TypeDescriptor`（元素为指针时扫描 `buffer_` / `senders_` 的 value 槽）并在分配处登记。**先确认** `Channel` 是否走 `gc_alloc`（若不是，要连分配路径一起改） | 无 |
| A4 | **8.2** 除零 | CodeGen 对 `/` `%` 发前置零检查，抛 `math_error`（运行时可捕获）；或至少编译期常量零告警。**先定路线**（见 §4 待裁定） | 无 |

**验收**：4 个探针各自复现→修复；`aura_tests` 全绿；`used 1..6`；md5 零新增漂移；`test.aura` md5 不变。

### 批 B —— P1：坏 C++ 与核心缺口（6 项）

| # | bug | 修法方向 |
| :-: | :-- | :-- |
| B1 | **BUG-1** 签名里的导入 record/interface | 上轮修 enum 的那条路径，推广到 record/interface（`mapType` 的跨模块限定） |
| B2 | **8.3** `int()/float()` 实参不校验 | Sema 校验实参必须是 `string`；非 string 给「数值转换未提供」的明确诊断 |
| B3 | **8.4** 泛型字面量丢实参 | `gc_alloc<Box>` → `gc_alloc<Box<T>>`；与 BUG-N（`none()` 丢 T）同族，找同一处「字面量类型代入只做半截」 |
| B4 | **9.1** `\|>` 未实现 | 二选一（§4 待裁定）：① 实现 `x \|> f(y)` → `f(x, y)`；② Sema 明确拒绝 + 从文档运算符表移除 |
| B5 | **9.2** `throw` 非 record | Sema 校验：`throw` 操作数必须是 error record 字面量，否则 `throw operand must be an error record` |
| B6 | **9.3** `for` 非可迭代 | Sema 在 for-in 处校验元素来源类型（Iterator / 列表 / channel / string） |

### 批 C —— P2：类型与装箱（4 项）

| # | bug | 修法方向 |
| :-: | :-- | :-- |
| C1 | **8.5** union 列表装箱 | 与已修的 BUG-G（`[Any]` 列表装箱）**同一根因**，扩展到 `Array<Variant<...>*>` ⇒ 复用 bug-183 的容器装箱出口 |
| C2 | **8.8** 泛型 union 返回 | Sema 的 assignability：`T` 属于 `T \| string`（union 成员含类型参数时的判定） |
| C3 | **9.5** union 重复成员 | `A \| A` 折叠成 `A`（或报重复成员）；二选一以「折叠」为佳 |
| C4 | **8.6** 跨模块默认参数 | 导入函数的默认参数表要进 `methodDefaultArgs_` 的同源结构，或调用点按 `exports` 补默认实参 |

### 批 D —— P2：语义与诊断（4 项）

| # | bug | 修法方向 |
| :-: | :-- | :-- |
| D1 | **5.2** 误导诊断 | 推断失败时给「无法推断表达式类型」+ 真实原因，不要复用列表文案。涉及 3 个场景（块内遮蔽 / where 方法返回 / where 方法绑定） |
| D2 | **9.4** Optional 不穷尽 | `match Optional<T>` 缺 `None` 分支报 E014 |
| D3 | **9.11** send-after-close | `send_awaiter::await_ready` 的 `if (ch->closed_) return true;` 改为抛 `RuntimeError: send on closed channel` |
| D4 | **8.11** 深递归 SIGSEGV | 运行期栈深度守卫 → `StackOverflowError`（或至少 stderr 诊断 + 非零退出） |

### 批 E —— P3：跨模块与接口（7 项）

| # | bug | 修法方向 |
| :-: | :-- | :-- |
| E1 | **BUG-2** `[Interface]` 列表 | 接口视图入容器（与 C1 同族但目标类型是接口视图，走 bug-192/193 的装箱路径） |
| E2 | **BUG-3** 跨模块 `str(impl Stringer)` | `str` 的 Stringer 解析要跨模块（与 8.7 同族） |
| E3 | **5.3** 导入 record 扩展方法 | 二选一（§4 待裁定）：① 支持（发成本模块自由函数 + 调用点改写）；② Sema 明确拒绝 |
| E4 | **5.4** 协程化 impl 方法 | 二选一：① Sema 拒绝「impl 方法体含挂起点」；② 适配器 `Impl` 也返回 `task<T>`（视图调用点 await） |
| E5 | **5.5** enum 的 impl | Sema 在「enum 实现非内置接口」处拒绝，或补 enum 视图适配器 |
| E6 | **8.7** `str(path)` | `str` 对内置值类型（Path）走它的 Stringer impl |
| E7 | **8.12** 用户接口自由泛型 | 接口方法「自由泛型」的推断，或允许显式 `<U>` 声明 |

### 批 F —— P3：可用性与诊断（8 项）

| # | bug | 修法方向 |
| :-: | :-- | :-- |
| F1 | **8.9** `reflect.call` 自由函数 | owner 为空/`"main"` 时按裸名匹配（`reflect.call("", "target", ...)` 应工作） |
| F2 | **8.10** 注解器括号 | 该位置识别注解器名并提示 `did you mean '#Outer()'?` |
| F3 | **9.6** `str(float)` 精度 | 可往返表示（`to_chars` 最短表示），或提供 `str(x, digits)` |
| F4 | **9.7** 转义/未闭合字符串 | 词法报 `unknown escape sequence` / `unterminated string literal` |
| F5 | **9.8** spawn throws | 支持 `spawn ... throws`（未捕获异常交给事件循环），或文档明确限制 |
| F6 | **9.12** `str(enum)` | 无关联值时返回变体名（或 `类型.变体`） |
| F7 | **9.13** 空白裁剪 | 两边都 trim（对齐 Python 3），或改文档为「仅忽略前导」 |
| F8 | **BUG-C** metadata 文案 | `#reflect.metadata().config` 失败时的文案改为「metadata() 返回 List，需先取元素」 |

---

## 3. 每批的固定验收（全部批次共用）

| 项 | 判据 |
| :-- | :-- |
| 探针 | 每个 bug **先在本地复现**（症状与报告一致）→ 修后转绿；**Sema/CodeGen 报错型**要数 `^error:` 条数且 `cpp=no`（CodeGen 前停下） |
| 全量单测 | `aura_tests` 当前基线 **2111**；新增单测要同步数字 |
| 产物 md5 | `python scripts/_tmp/lead_md5_verify.py` ⇒ `pass=17 fail=5`，5 条 `got` 逐字不变（`c29bdb3c`/`de1d12ca`/`5d748eb9`/`aa4f1eb4`/`ef1ba766`）；**绝不编辑 `baseline.json`** |
| used | `example/used/1..6` ⇒ 6/6 |
| `example/` | `test.aura` md5 必须仍为 `5f1760a5a360f4139d176434775abddd` |
| 构建 | 只用 `build` 工具；不加 `-` 管道 |
| 判据 | 🔴 必须**带 `-o` 跑到 g++ 链接完成 + 实跑**；`cpp=True` 不算数（历史假绿教训） |

---

## 4. 待业主裁定（**阻塞对应批次的项**）

| # | 问题 | 影响 | 选项 |
| :-: | :-- | :-- | :-- |
| ① | **8.2 除零**：语言层面怎么定？ | 批 A | (a) 运行时零检查抛 `math_error`（安全但有开销）(b) 文档明确 UB + 编译期常量零告警（零开销） |
| ② | **9.1 `\|>`**：实现还是移除？ | 批 B | (a) 实现 `x \|> f(y)` → `f(x, y)` (b) Sema 拒绝 + 从 `02-lexical.md` 运算符表移除 |
| ③ | **5.3 导入 record 扩展方法**：支持还是拒绝？ | 批 E | (a) 支持（自由函数 + 调用点改写）(b) Sema 明确拒绝 |
| ④ | **5.4 协程化 impl 方法**：拒绝还是支持？ | 批 E | (a) Sema 拒绝含挂起点的 impl 方法 (b) 适配器返回 `task<T>` |
| ⑤ | **9.8 `spawn ... throws`**：支持还是文档化限制？ | 批 F | (a) 支持 (b) 文档明确 |
| ⑥ | **9.13 空白裁剪**：改实现还是改文档？ | 批 F | (a) 两边 trim 对齐 Python (b) 文档改为「仅前导」 |

⚠️ **没有裁定就不开工对应项**。其余不依赖裁定的项可以先做。

---

## 5. 执行顺序与建议

```
批 A（P0，4 项）→ 批 B（P1，6 项）→ 批 C（P2，4 项）
                → 批 D（P2，4 项）→ 批 E（P3，7 项）→ 批 F（P3，8 项）
```

- **批 A 优先**：8.1 是潜在必现的内存安全缺陷，5.1 是回归（外部机器 fc2 能过、fc3 不能）。
- **每批必须串行**（AGENTS.md：编辑冲突/进程占用）。
- **批 A/B 完成后建议跑一次真实项目自举**（`aurac` 编译自己），因为 8.1/9.1 这类改动影响面大。
- 每批结束后更新本文档的状态列。

## 6. 风险

| 风险 | 说明 |
| :-- | :-- |
| **8.1 Channel GC** | 改的是运行时核心容器 + GC 契约，可能牵动 `channel<T>` 的所有实例化路径；要确认 `Channel` 是否 `gc_alloc` 创建 |
| **5.1 where 回归** | 触及 bug-171 的「适配器单轨」设计（我们上轮刚验收过），改动可能让单轨半途而废；两个方向都试 |
| **9.1 `\|>`** | 若选「实现」，要同时改 Sema 类型推断 + CodeGen 发射 + 文档，工作量超出「坏 C++ 修复」 |
| **BUG-1** | 多模块类型限定是历史高发区（bug-147/166/167 同族），要防回归 |
| **探针重建** | 报告里的路径全在外部 Linux 机器，本地必须重写；**重写后症状对不上报告的，先回报不硬修** |

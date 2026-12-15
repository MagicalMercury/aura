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
| **BUG-3**（跨模块 `str(对象 impl Stringer)`） | **就是 bug-145**（`issues/bugs/bug-145-cross-module-str-object-yields-true.md`，`status: fixed`）—— 外部审查 P1-8 指出，本鲸鱼娘已复核属实（§8.1） | **降级为回归复核**，不再作为独立修法项（批 E 由 7 项 → 5 项） |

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
| 9.8 | `spawn` 体不能声明 `throws`（**实测**：spawn 体的 throws **继承外层函数**，无法局部声明 ⇒ 真问题，见 §7.2） | P3 |
| 9.11 | 向已关闭 channel `send` → 静默丢弃 | P2 |
| 9.12 | 枚举值无法字符串化（`str(Color.Red)` 被拒） | P3 |
| 9.13 | `int()`/`float()` 空白裁剪不对称（只裁前导） | P3 |

**合计 34 项，本轮要做 33 项**（BUG-K 归 feature-23）。

---

## 2. 分批方案（6 批，按「崩溃/构建 → 坏 C++ → 语义 → 可用性」排序）

> 每批：**先本地重建探针复现 → 再修 → 全量回归 → Lead 独立复验**。
> 批次间有依赖的显式标注。

### 批 A —— P0：崩溃与构建阻断（**3 项**；A4 已删 → 裁定①移入 feature-23）

| # | bug | 修法方向 | 依赖 |
| :-: | :-- | :-- | :-- |
| A1 | **5.0** Linux 构建 | `io.cpp:15-18` 把 `#include "../event_loop.h"` 移出 `#ifdef _WIN32`（`win_iocp.h` 仍留条件内） | 无（一行） |
| A2 | **5.1** where 回归 | 二选一，**倾向前者（更小）**：① `adapterTrack` 分支同时发射 `Rec::m() { return Adapter::mImpl(this, ...); }` 转发定义；② 让泛型体内 `T.method()` 在命中 `where { T impl I }` 时按 `Adapter::methodImpl` 发调用。另：`struct Rec` 里的 `int32_t area();` 悬空声明要一并去掉 | 无 |
| A3 | **8.1** Channel GC | 给 `Channel<T>` 生成 `TypeDescriptor`（元素为指针时扫描 `buffer_` / `senders_` 的 value 槽）并在分配处登记。**先确认** `Channel` 是否走 `gc_alloc`（若不是，要连分配路径一起改） | 无 |
| ~~A4~~ | ~~**8.2** 除零~~ | **裁定移出本轮**：业主定「抛 `DivideByZeroError`，记入 feature-23，暂不处理」⇒ 见 feature-23 | — |

**验收**：4 个探针各自复现→修复；`aura_tests` 全绿；`used 1..6`；md5 零新增漂移；`test.aura` md5 不变。

### 批 B —— P1：坏 C++ 与核心缺口（6 项）

| # | bug | 修法方向 |
| :-: | :-- | :-- |
| B1 | **BUG-1** 签名里的导入 record/interface | 上轮修 enum 的那条路径，推广到 record/interface（`mapType` 的跨模块限定） |
| B2 | **8.3** `int()/float()` 实参不校验 | Sema 校验实参必须是 `string`；非 string 给「数值转换未提供」的明确诊断 |
| B3 | **8.4** 泛型字面量丢实参 | `gc_alloc<Box>` → `gc_alloc<Box<T>>`；与 BUG-N（`none()` 丢 T）同族，找同一处「字面量类型代入只做半截」 |
| B4 | **9.1** `\|>` 未实现 | **裁定 (b)**：Sema 对 `PipeExpr` 直接报 `'\|>' is not supported yet`；从 `READMEs/02-lexical.md` §2.4 运算符表删掉；Parser 的 `parsePipe` 保留（注释说明「语法已解析、语义未实现」） |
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

### 批 E —— P3：跨模块与接口（**5 项**；E3 仅调研、E4 挂起不计入）

| # | bug | 修法方向 |
| :-: | :-- | :-- |
| E1 | **BUG-2** `[Interface]` 列表 | 接口视图入容器（与 C1 同族但目标类型是接口视图，走 bug-192/193 的装箱路径） |
| E2 | **BUG-3** 跨模块 `str(impl Stringer)` | `str` 的 Stringer 解析要跨模块（与 8.7 同族） |
| E3 | **5.3** 导入 record 扩展方法 | **裁定：先调研**——查「外部 impl」的既有类似缺陷怎么处理的，再定「类似处理」还是「C++ 预留坑位 + 编译期元数据表」 |
| ~~E4~~ | ~~**5.4** 协程化 impl 方法~~ | **裁定挂起**：等 feature-22（连带 feature-19 fiber 执行模型）一起处理 |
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
| F5 | **9.8** spawn throws | **待业主重新裁定**：① 加 `spawn … throws` 语法位 → 会绕过 throws 检查（见 §7.2 反方论证）；② 建议改为「诊断文案列三条出路 + 补文档」；同批并入 **bug-201** / **bug-202** |
| F6 | **9.12** `str(enum)` | 无关联值时返回变体名（或 `类型.变体`） |
| F7 | **9.13** 空白裁剪 | **裁定 (a)**：`string_to_int` / `string_to_float` 两边都 trim，对齐 Python 3 |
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

## 4. 待业主裁定（**6 项，各自阻塞对应批次**）

> 这 6 项不是「实现难不难」的问题，而是**语言语义怎么定**的问题 —— 定错了后面要返工，
> 所以必须您拍板。每项都写了：现在什么行为 / 为什么会这样 / 两个选项各自意味着什么。

---

### 裁定 ①——**整数除零**（8.2，阻塞批 A）

**现在什么行为**

```aura
fun main(io: Io) {
    try {
        let a = 7
        let b = 0
        io.println(str(a / b))     // ← 这里
    } catch (e) {
        io.println("caught=" + str(e.kind))
    }
    io.println("alive")
}
```

实测：进程直接死，退出码 **136**（128 + SIGFPE）。`catch` 一行都没执行，`alive` 没打印。
换成 `let c = a / b` 这种写法更糟，退出码 **132**（SIGILL）。

对比：运行时**已经有** `Error` / `make_runtime_error` 设施，`int("abc")!` 能抛
`ValueError`、`xs[5]` 能抛 `IndexError`。**只有除零绕过了整套错误机制。**

**为什么会这样**

CodeGen 对 `/` 和 `%` 就是发射裸的 C++ `a / b`。C++ 里整数除零是未定义行为，
实际在 x86 上变成 `idiv` 指令 → 硬件异常 → 进程被信号打死，根本不经过 C++ 异常。

**为什么需要您定**

这是一个**语义选择**，不是 bug 修不修的问题：Aura 要不要把「除零」定义为**可捕获的错误**？
定了 (a) 就永远有分支开销；定了 (b) 就永远有「崩了不知道为什么」的场景。

| 选项 | 具体做什么 | 好处 | 代价 |
| :-- | :-- | :-- | :-- |
| **(a) 运行时零检查** | CodeGen 对 `/` `%` 发射前置检查：`b == 0 ? throw_math_error() : a / b` | 与 `IndexError`/`ValueError` 一致，`try/catch` 能接住，不会裸崩 | 每次整数除法多一次比较分支（热路径有成本）；发布版要保证不被优化成两次除法 |
| **(b) 文档明确 UB + 编译期告警** | 运行时不动；文档写清「整数除零 = 未定义行为」；只对**编译期常量零**（`a / 0`）报警告 | 零运行时开销 | 运行期除零仍然裸崩、`try/catch` 仍然接不住、用户仍然没有诊断 |

**本鲸鱼娘倾向 (a)**：Aura 已经把自己定位成「有 Error 机制的语言」，除零裸崩是明显的洞；
而且 `checked div` 的分支在预测成功时几乎免费（CPU 分支预测 + 不可能路径）。但这确实是
性能与安全的权衡，请您定。

---

### 裁定 ②——**`|>` 管道运算符**（9.1，阻塞批 B）

**现在什么行为**

文档 `READMEs/02-lexical.md` §2.4 明确把 `|>` 列为第 8 级运算符，Parser 也有完整的
`parsePipe` 在解析它。但：

```cpp
// src/CodeGen/ExprAccess.cpp:638-642
std::string CodeGenerator::genPipeExpr(const PipeExpr& e, bool isCoroutine) {
    // x |> f(y) → f(x, y) 或 f(x)
    // 简化：暂不支持，直接展开
    (void)e; (void)isCoroutine;
    return "/* pipe_expr */";        // ← 返回一条 C++ 注释
}
```

```cpp
// src/Sema/Checker/ExprInferMisc.cpp:482-485
std::unique_ptr<SemType> SemAnalyzer::inferPipe(const PipeExpr& e) {
    auto _ = inferExpr(*e.left);
    return inferExpr(*e.right);      // ← 结果类型取的是「右侧函数」的类型
}
```

实际用起来：

```aura
fun double(x: int) -> int { return x * 2 }
fun main(io: Io) {
    let a = 5 |> double
    io.println(str(a))
}
// error: 'str' expects a scalar, 'string', or a type implementing 'Stringer' (got '(int) -> int')
```

**首个报错完全指不到病因**（说 `a` 是函数类型）。绕过类型错误后，真正的产物是
`auto a = /* pipe_expr */;` → `expected primary-expression before ';'`。

**为什么需要您定**

`|>` 现在是「**文档承诺了、Parser 认了、但 CodeGen 从没实现**」的半成品。
要么补完，要么收回承诺 —— 不能继续挂着。

| 选项 | 具体做什么 | 好处 | 代价 |
| :-- | :-- | :-- | :-- |
| **(a) 实现** | ① Sema：`inferPipe` 改为「取右侧函数类型，把左侧类型作为第一个实参代进去」得到返回值类型；② CodeGen：`x \|> f(y)` → `f(x, y)`、`x \|> f` → `f(x)`；③ 文档保持 | 兑现文档，语法糖可用（链式风格） | 跨 Sema + CodeGen + 测试三处，工作量接近一个小特性；还要处理「右侧不是函数」「多参数占位」等边界 |
| **(b) 移除** | ① Sema 直接报 `'\|>' is not supported yet`；② 从 `02-lexical.md` 运算符表删掉；③ Parser 的 `parsePipe` 可以保留（将来实现） | 快速止血，不再有误导性坏 C++ 和指不到病因的报错 | 丢掉一个文档已承诺的语法糖；如果外部已有人写 `\|>`，会从「编不过」变成「明确报错」（其实更好） |

**本鲸鱼娘倾向 (b) 先止血、(a) 后期做**：现在它既不能用、又报错离谱，属于「负资产」。
但如果 `|>` 是您设计里比较重要的风格，那就直接 (a)。

---

### 裁定 ③——**给导入 record 定义扩展方法**（5.3，阻塞批 E）

**现在什么行为**

```aura
// lib.aura
pub type P = { x: int }

// main.aura
import "lib.aura"
fun (self P) bump() -> P { return { x = self.x + 1 } }
```

```
main.aura.h:11: error: definition of 'aura_mod_lib::P* aura_mod_lib::P::bump()'
                    is not in namespace enclosing 'aura_mod_lib::P'
main.aura.cpp:   'struct aura_mod_lib::P' has no member named 'bump'
```

即：Sema 放行，CodeGen 试图往**别的模块的 struct**里塞成员函数 ⇒ 坏 C++。

**为什么需要您定**

这是「Aura 要不要有**扩展方法**（extension method）」的语言级问题 ——
**给不是自己定义的类型加方法**。Rust 靠 `impl`（且要求 trait 同 crate）、
C#/Kotlin 有明确的 extension 语法、Swift 有 `extension`、Go 完全没有。

Aura 现在**既没明确支持、也没明确拒绝**，所以掉进「放行 + 坏 C++」的缝里。

| 选项 | 具体做什么 | 好处 | 代价 |
| :-- | :-- | :-- | :-- |
| **(a) 支持** | 把它当**扩展方法**实现：发射成本模块的**自由函数** `aura_mod_main::P_bump(P* self)`，并把所有调用点 `p.bump()` 改写成 `P_bump(p)`；同时要定「与真方法重名怎么办」「跨模块可见性」等规则 | 跨模块复用类型更方便（不用包一层） | 要改调用点解析（`inferMethodCall` 的查找链）+ CodeGen 发射 + 命名冲突规则；**等于新增一个语言特性**，工作量最大 |
| **(b) Sema 明确拒绝** | 在方法声明处判断「receiver 是导入类型」⇒ 报 `cannot define a method on an imported type 'P'; define it in the type's own module` | 一行判据，立刻止血，错误信息清晰 | 用户确实想扩展时做不到（只能回到自己模块定义 wrapper） |

**本鲸鱼娘倾向 (b)**：扩展方法是个真特性，应该有独立的设计（类似 feature 流程），
不该混在「修坏 C++」里顺手做。先明确拒绝，将来要就单独立项。

---

### 裁定 ④——**协程化的 impl 方法**（5.4，阻塞批 E）

**现在什么行为**

```aura
interface Shape { describe(io: Io) -> string }
type Sq = { s: int }

fun (self Sq impl Shape) describe(io: Io) -> string {
    io.println("in describe")        // ← 这一行让方法变成协程
    return "sq=" + str(self.s)
}
```

```
main.aura.h:33:  aura_rt::task<aura_rt::GcString*> describe(aura_rt::Io io);   // 成员：协程化
main.aura.h:43:  static aura_rt::GcString* describeImpl(Sq* __owner, ...);     // 适配器：同步
error: no declaration matches 'aura_rt::task<aura_rt::GcString*> ...'
```

根因：`io.println` 是挂起点 ⇒ 方法被协程化，返回 `task<T>`；但**接口视图是同步的值结构**
`{ 函数指针, self }`，它的函数指针返回 `T`，适配器的 `Impl` 也返回 `T`。两边对不上。

注意 fc2（上一版）也失败（`cannot convert 'task<GcString*>' to 'GcString*'`）⇒ **不是回归**，
但两版都没解决。

**为什么需要您定**

这是「**接口能不能有异步方法**」的语言设计问题。接口视图（`bug-171` 的单轨设计）是
同步的 `{fn, self}` 结构，塞不进 `task<T>`。

| 选项 | 具体做什么 | 好处 | 代价 |
| :-- | :-- | :-- | :-- |
| **(a) Sema 拒绝** | 判据：「impl 方法体里含挂起点」⇒ 报 `impl method '<m>' contains await points; interface methods must be synchronous` | 一行判据止血，错误清晰 | 用户想在接口方法里做 IO 就做不到（只能在外面 await 完再传进来） |
| **(b) 支持异步接口方法** | 适配器 `Impl` 也返回 `task<T>`，视图的函数指针类型改成返回 `task<T>`，所有调用点 `await` | 能力完整 | **要改接口视图的契约**（`DeclGen.cpp` 的视图生成 + 所有调用点的 await 插入 + 与 `bug-192/193` 的装箱路径交互）；**是个大特性**，工作量远超「修一个 bug」 |

**本鲸鱼娘倾向 (a)**：与裁定 ③ 同理 —— 异步接口方法是真特性，需要独立设计。
先明确拒绝，别让用户以为能用。

---

### 裁定 ⑤——**`spawn` 体能不能声明 `throws`**（9.8，阻塞批 F）

> **✅ 2026-12-14 复核**：本段结论**成立**（初版曾误判为「已证伪」，经二次实测撤回）。
> 准确的边界是：`spawn` 体的 throwing 上下文**继承外层函数** —— 外层标 `throws` 则体内可
> `throw`/`!`（探针 t6/t7 通过），外层不标则一律被拒（t1–t5）。**真正缺的是「局部声明」
> 能力**，见 **§7.2** 的 7 变体矩阵与修法方向。

**现在什么行为**

```aura
spawn (io: Io) throws {
    throw { kind = "boom", message = "x" }
}
// error: expected '{' after spawn parameters (got "throws")
```

`spawn` 的参数列表后面**不认 `throws`**。而不写 `throws` 时，里面又不能 `throw`：

```aura
spawn (io: Io) { throw { kind = "boom", message = "x" } }
// error: 'throw' used in non-throwing function
```

⇒ **子协程里根本无法抛异常**，只能自己 `try/catch` 全吞掉。

**为什么需要您定**

`spawn` 出来的子协程如果抛了未捕获异常，**由谁处理**？这是运行时语义问题：
- 交给父协程？但父协程可能在 `sync` 里等它（`sync` 会 rethrow？）
- 交给事件循环？那就要定义「事件循环收到子协程异常怎么办」（打印 + 继续？终止进程？）

| 选项 | 具体做什么 | 好处 | 代价 |
| :-- | :-- | :-- | :-- |
| **(a) 支持 `spawn ... throws`** | ① Parser 接受 `throws`；② 语义：未捕获异常**冒泡到 `sync` 块**（`sync` 的等待点 rethrow），或交给事件循环统一上报；③ 要定清楚与 `spawn` 无 `sync` 包裹时的行为 | 子协程能正常报错，与主协程体验一致 | 要改 Parser + Sema(阻塞检查) + CodeGen(task 的 promise 异常传递) + 运行时(事件循环错误汇总)；**还要定「谁接」的语义** |
| **(b) 文档明确限制** | 文档写清「`spawn` 体内不能抛异常，需自行 `try/catch`」；Sema 保持现状 | 零改动，行为已明确 | 用户写起来别扭（所有错误都要自己吞） |

**本鲸鱼娘倾向 (a) 但需要您定语义**：从语言一致性看，子协程应该能抛；但「未捕获异常交给谁」
必须您定（这是用户可见的运行时行为）。

---

### 裁定 ⑥——**`int()` / `float()` 的空白裁剪**（9.13，阻塞批 F）

**现在什么行为**

`builtins/builtin.aurai` 第 4 行明确写着「**int/float/str 语义对齐 Python 3**」。实测：

| 表达式 | Python 3 | Aura 现在 |
| :-- | :-- | :-- |
| `int(" 42")` | 42 | ✅ 42 |
| `int("42 ")` | 42 | ❌ `ValueError` |
| `float(" 3.5 ")` | 3.5 | ❌ `ValueError` |

即**只裁了前导空白，尾部没裁**。

**为什么需要您定**

两条路都自洽，但**只能选一条**（不然文档和实现永远打架）：

| 选项 | 具体做什么 | 好处 | 代价 |
| :-- | :-- | :-- | :-- |
| **(a) 改实现** | `string_to_int` / `string_to_float` 两边都 trim（对齐 Python） | 兑现「对齐 Python 3」的承诺；从文件/输入读来的数字常带 `\r\n` 或行尾空格，现在会误伤 | 改运行时两个函数（小）；要补测试 |
| **(b) 改文档** | 文档改为「仅忽略前导空白」，实现不动 | 零代码改动 | 与 Python 不一致（文档承诺失效）；**用户仍会被行尾空格坑**（报 `ValueError` 且看不出是空格问题） |

**本鲸鱼娘倾向 (a)**：改动极小（两个函数各加一次 trim），而收益是「读文件/输入的数字不会莫名失败」。
除非您有性能上的特别考量。

---

⚠️ **裁定前不开工对应项**。不依赖裁定的项（如 5.0 构建、8.1 Channel GC、5.1 回归）可以先做。

**裁定记录**（业主 2026-12-14 已拍板）：

| # | 裁定 | 影响 |
| :-: | :-- | :-- |
| ① | **抛 `DivideByZeroError`；本轮不实现**，记入 **feature-23**（Error 模型大更新） | 批 A 移出 8.2，剩 3 项 |
| ② | **(b) Sema 明确拒绝 + 从 `02-lexical.md` 运算符表删掉** | 批 B 的 9.1 按「拒绝」做（工作量小） |
| ③ | **待调研**：先找「外部 impl」的既有类似缺陷怎么处理的，再定是「类似处理」还是「C++ 预留坑位 + 编译期元数据表」 | 批 E 的 5.3 先调研后定 |
| ④ | **挂起**：等 feature-22（连带 feature-19，fiber 执行模型）一起处理 | 批 E 移出 5.4 |
| ⑤ | **待重新裁定**。原裁定「应当支持」的前提（子协程内无法抛异常）已查明为**表述不准**：外层函数标 `throws` 即可抛（t6/t7）。而 `spawn … throws` 语法位会**绕过 throws 检查**（§7.2 反方论证）⇒ 建议改为「诊断文案 + 文档」 | 批 F 的 9.8 **暂挂**，等业主拍板；同批 bug-201/202 不受影响 |
| ⑥ | **(a) 两边都 trim**（对齐 Python 3） | 批 F 的 9.13 按「改实现」做 |

---

## 5. 执行顺序与建议

```
批 A（P0，**3 项**）→ 批 B（P1，6 项）→ 批 C（P2，4 项）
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

---

## 7. 裁定后的两项调研结论（2026-12-14）

### 7.1 调研 ③：5.3「导入 record 扩展方法」能否类比「外部 impl」处理？

**业主提问**：「这个之前应该有类似的 bug 就是外部 impl。可以类似处理？或者要别的解决方法，
就是 C++ 提前留好坑位？毕竟有编译期元数据表。」

**① 既有的「外部 impl」类缺陷（都已修）**

| bug | 场景 | 怎么解决的 |
| :-- | :-- | :-- |
| **bug-171** | **导入 record impl 本地接口**（`import "lib.aura"` 拿 `Pt`，再 `fun (self Pt impl LocalShape) side()`） | 方法裸名 + 适配器归错模块 ⇒ 走**适配器**（独立 struct，持 `owner` 指针），**不往 `Pt` 里塞成员** |
| bug-170 | 本地 record impl 导入接口 ⇒ 适配器从未生成 | 补适配器生成 |
| bug-148 | 跨模块接口身份未按别名限定 | 名字单源化 |
| bug-145 | 跨模块 `str(对象 impl Stringer)` 退化成 bool | Stringer 解析跨模块 |

**② 关键区别：bug-171 有「接口」这个载体，5.3 没有**

```aura
// bug-171 类（有载体）：接口视图 = { areaFn, self }
fun (self Pt impl LocalShape) side() -> int { ... }
// 调用点 s.side() → s.areaFn(s.self)，走的是视图，不需要 Pt 有 side 成员 ✅

// 5.3（无载体）：没有任何接口，只是一个裸方法
import "lib.aura"
fun (self P) bump() -> P { ... }
// 调用点 p.bump() → 必须生成 p->bump() 或 P::bump(p)，而 P 是 lib 的 struct ❌
```

⇒ **不能直接套用 bug-171 的做法**，因为 impl 方向有「接口视图」当中间层，裸方法没有。

**③ 对「C++ 提前留好坑位」的评估：不可行**

`P` 定义在 `lib.aura`，编译 lib 时**根本不知道** main 模块会给它加 `bump`。
要「留坑」只能：
- 给所有 struct 加一张虚函数表 / 扩展槽 ⇒ **改变所有 record 的布局与开销**（违反 Aura 的零成本取向）；
- 或者用 CRTP / 模板特征，但 `P` 是具体类型，无法在定义时预知外部扩展。

⇒ 这条路会把「一个 bug 修复」变成「record 布局的全局改造」，**不建议**。

**④ 对「编译期元数据表」的评估：必要但不充分**

`#type` 元数据表能记录「`P` 有一条扩展方法 `bump`」，**但调用点解析还得改**：
`inferMethodCall` 现在查 `typeMethods_`（本模块声明）和 `importedMethods_`（导入的），
要新增「扩展方法表」，并在**调用点**把它改写成自由函数调用。

⇒ 表是前提，但真正的成本在**调用点改写 + 命名冲突规则**（与真方法重名怎么办？两个模块都扩展同一个 `P` 怎么办？）。

**⑤ 结论**

| 选项 | 可行性 | 工作量 |
| :-- | :-: | :-- |
| (a) Sema 明确拒绝「不能给导入类型定义方法」 | ✅ 推荐 | 一行判据 |
| (b) 支持 = 发成本模块自由函数 + 改 `inferMethodCall` 查找链 + 定冲突规则 | ✅ 但属新特性 | 中～大（Sema 查找链 + CodeGen 发射 + 冲突规则 + 测试） |
| (c) C++ 预留坑位 | ❌ 不可行 | 会改造所有 record 布局 |

**本鲸鱼娘建议 (a)**，理由是扩展方法是语言特性、需要独立设计与裁定，
不该混在「修坏 C++」批次里顺手做。**请业主复核此判断**。

---

### 7.2 调研 ⑤：协程当前的报错机制（9.8 的前置）

**业主提问**：「你先研究我们协程当前的报错机制。这个是应该支持的。」

**现状（已核到行）**：

| 环节 | 位置 | 行为 |
| :-- | :-- | :-- |
| **异常捕获** | `task.h:129-155` `unhandled_exception()` | `catch (Error&)` ⇒ **值化**进 `error_` + `has_error_=true`；随后**根化 5 个 GC 指针字段**（`kindH_`/`msgH_`/`extraH_`/`fileH_`/`stackH_`） |
| **显式等待** | `task.h:230-232` `await_resume()` | `if (p.has_error_) throw p.error_;` ⇒ **`co_await task` 会 rethrow** |
| **sync 块等待** | `sync_context.h:226` | `if (p.has_error_) throw p.error_;` ⇒ **`sync` 的等待点会 rethrow** |
| **主协程兜底** | `task.cpp:154` `EventLoop::run` | 只检查**主协程**的 `has_error_` ⇒ `formatError(stderr)` + `exit(1)` |
| **detach 路径** | `task.h:390/:394/:418` | 真挂起无法完成时 `(void)new task<T>(...)` 保帧 + stderr 诊断 |

**⚠️ 2026-12-14 更正**：本节初版断言「裸 `spawn` 的错误无人 `co_await` ⇒ 静默丢失」，
经落点矩阵探针（`scripts/_tmp/probe_catch/p*.aura`）**证伪**。更正后的完整表格：

| 场景 | 错误归宿 | 可观测？ |
| :-- | :-- | :-: |
| 主协程未捕获 | `EventLoop::run` 检查 ⇒ stderr + exit(1) | ✅ |
| **`sync { }` 块内**子协程（spawn） | 块尾 `co_await _ctx.wait_all()` ⇒ `sync_context.h:226` rethrow ⇒ 冒泡出块 | ✅ |
| **隐式 future**（`let t = coro(io)`） | 块尾 `genFutureDrive`（`CodeGen.cpp:70-118`）收集**首个** + 其余 stderr + 重抛 | ✅ |
| **`sync thread { }` 块内** | `std::terminate` + **零诊断** | ❌ **bug-103**（既有登记，本批不动） |

**为什么不存在「无 sync 包裹的裸 spawn」**：README §11.4 约束 1「**sync 可达**」（函数级数据流检查，
`E018`）已经拒绝了「全程无 sync 可达」的 spawn。合法程序里 spawn 的任务**必定**登记进某个
`SyncContext`，因而**必定**被 `wait_all` 等待 ⇒ **不存在无人接手的那格**。

### 9.8 的真相：不是「不能抛」，而是「throws 状态只能继承外层函数，不能局部声明」

> **⚠️⚠️ 重要更正（2026-12-14 二次实测）**：本节初版曾断言「9.8 前提已证伪 —— spawn 体内可直接
> `throw`」。**那个结论是错的，现已撤回。** 原因：初版探针（`p2.aura`）把三个 `throw` 全写在
> `try { }` 块内，而 `try` 本身就让「非 throws 上下文」接受 `throw`。**裸 `throw` 不在 `try` 内时仍被拒。**

正确矩阵（7 个变体逐一实测，`scripts/_tmp/probe_catch/t1..t7.aura`）：

| # | 形态 | 结果 |
| :-: | :-- | :-- |
| t3 | `fun f(io: Io) { sync { spawn (io) { throw {…} } } }`（外层**非** throws） | ❌ `'throw' used in non-throwing function` |
| t1 | 同上 + 体内调用 `throws` 函数**不带** `!` | ❌ `E016: cannot call throwing function 'throwingCallee' from non-throwing context` |
| t2 | 同上 + 体内**带** `!` | ❌ `'!' used in non-throwing function` |
| t4 | `sync for x in … { throw {…} }`（外层非 throws） | ❌ 同 t3 |
| t5 | `sync { throw {…} }`（外层非 throws） | ❌ 同 t3 |
| **t6** | `fun f(io: Io) throws { sync { spawn (io) { throw {…} } } }` | ✅ **编译通过**，运行期错误正常外传并被调用点 `try` 捕获（实测输出 `caught m`） |
| **t7** | 同 t6 + 体内 `throwingCallee()!` | ✅ 编译通过 + 捕获（实测输出 `caught m`） |

**⇒ 结论修正**：

1. `spawn` 体的 throwing 上下文 **继承自外层函数**（不是「永远不能抛」）；
2. 要让子协程内能 `throw` / 用 `!`，必须给**外层函数**标 `throws` —— 即使调用方已经在
   `sync` 块外 `try` 掉了；
3. 外部报告的症状 `'throw' used in non-throwing function` **属实**，只是它的描述
   「子协程内无法抛异常」不够准确 —— 准确痛点是
   **「throws 状态无法在 `spawn` 上局部声明，只能污染整个外层函数签名」**。

**这为什么是真问题**：用户想在 `sync` 块里只让某个任务体可能抛、并在块外兜住，
就必须把整个函数标成 `throws`，逼所有调用者都得处理 —— 而 `spawn` 的异常
**根本不会从该函数抛出去**（它在 `sync` 块尾 `wait_all` 处抛出，属于 `sync` 所在函数）。
**签名与真实传播路径不一致。**

**⚠️ 但「加 `spawn … throws` 语法位」这个解法站不住（2026-12-14 三次实测后的反方论证）**：

假设按报告建议加上语法位、而外层函数**不**标 `throws`：

```aura
fun worker(io: Io) {                              // 不标 throws
    sync { spawn (io: Io) throws { throw {…} } }  // 局部声明
}
```

异常仍然从 `wait_all()` 抛出、**从 `worker` 漏出去** —— 但 `worker` 没标 `throws`
⇒ **throws 检查被绕过**。要堵这个洞就得再加一条「用了 `spawn throws` 就必须自己兜住」，
那等于强制用户回任务体内写 `try` —— 语法位**白加**。

**⇒ 建议的正确处置：不改语法，改诊断 + 补文档。**

| 现状 | 问题 |
| :-- | :-- |
| `'throw' used in non-throwing function` | 只说了「不行」，没说「怎么才行」；且指向 `spawn` 体内的 `throw` 行，让人误以为是 `spawn` 的毛病 |

应改为（把三条出路直接写进 help）：

```
error: 'throw' used in non-throwing context
help: the spawn task body inherits the throwing context of 'worker'; the error
      escapes from the end of the enclosing 'sync' block, i.e. out of 'worker'.
      1) wrap the spawn body in try/catch        (handle this task only)
      2) wrap the whole 'sync' block in try/catch (handle the batch)
      3) mark 'worker' as 'throws'                (let it escape to the caller)
```

**⇒ 批 F 的 9.8 工作量（第三版，待业主重新裁定）**：

1. **Sema 诊断文案**：上述 help 文本（`E` 族诊断补 `help:` 段）；
2. **文档**：`READMEs/11-concurrency.md` §11.4 补一节「spawn 体的 throws 从哪来 + 异常往哪走」，
   给出三种写法的取舍；顺带修掉 §11.1 第 23 行那个**坏引用**「见 §3.5 的 (乙1) 语义」（全仓无此文），
   以及「由 `spawn` 启动的任务则是**首个异常即中断**」这句 —— **实测不成立**（见 t8）；
3. **不加** `spawn (…) throws` 语法位（理由见上）；
4. **bug-201 / bug-202** 仍与本条同批（同一片代码面：`StmtSpawn.cpp` / `StmtSync.cpp` / `StmtTry.cpp`）。

### t8 实测：spawn 是不是「首个异常即中断」？

```aura
fun t8(io: Io) {
    try {
        sync {
            spawn (io: Io) { io.println("A: start"); throw { kind="b", message="A failed" } }
            spawn (io: Io) { io.println("B: start"); io.println("B: end") }
            spawn (io: Io) { io.println("C: start"); io.println("C: end") }
        }
    } catch (e) { io.println("caught: " + e.message) }
    io.println("after sync")
}
```

实跑输出：

```
A: start
B: start
B: end
C: start
C: end
caught: A failed
after sync
```

⇒ **B / C 都跑完了**，`sync` 块也正常退出（`after sync` 打印），异常在块尾才抛出。
所以 README §11.1 第 23 行「由 `spawn` 启动的任务则是**首个异常即中断**」**与实现不符** ——
实现走的是与隐式 future 相同的「驱动全部 → 记录首个 → 块尾重抛」。
（这条独立于 9.8，属文档纠错，可并入批 F 的文档项。）

### 7.3 协程错误的 catch 落点矩阵（2026-12-14 实测）

回答业主提问「协程的错误应该在哪里 catch 住？是裹着 spawn 还是在哪里」。

| # | 写法 | 粒度 | 编译 | 语义 | 判定 |
| :-: | :-- | :-- | :-: | :-: | :-- |
| **A** | `try { sync { spawn … } } catch (e) {}` | 整批 | ✅ | ✅ 捕获到首个错误 | ✅ **推荐：整批兜底** |
| **B** | `sync { spawn … { try { … } catch (e) {} } }` | 单任务 | ✅ | ✅ | ✅ **推荐：单任务隔离** |
| **C1a** | `try { sync { let r = coro(io) } } catch` | 调用点 | ✅ | ✅ | ✅（**不能带 `!`**，见 bug-202） |
| **C2** | `try { let r = coro(io)! } catch`（sync 外） | 调用点 | ✅ | ✅ | ✅ |
| **D** | `sync { try { spawn … } catch (e) {} }` | — | ✅ | ❌ **catch 静默不触发** | 🐛 **bug-201** |
| **E** | `sync { let r = coro(io)! }` | — | ❌ **坏 C++** | — | 🐛 **bug-202** |

**机制层解释（一句话）**：`spawn` 是**语句**（无值、无句柄），任务体是独立协程；
`try` 只能包住「提交任务」这一步，而任务体的抛出点在 **sync 块尾的 `wait_all()`** ——
早已脱离该 `try` 的词法范围。⇒ **「裹着 spawn」在语法上写不出来，正确的 catch 粒度只有
「任务体内」和「sync 块外」两档。**

> **⚠️ 上表全部成立的前提**：外层函数标了 `throws`。若外层函数**不标** `throws`，
> 任务体内连 `throw` / `!` 都写不进去（`t1`–`t5` 全部被拒）——
> 这就是 9.8 要解决的事（见 §7.2）。两张表要合起来读。

### 7.4 本轮新增的两条缺陷（2026-12-14）

| 编号 | 标题 | 严重度 | 与 9.8 的关系 |
| :-- | :-- | :-: | :-- |
| **bug-201** | `try { spawn … } catch` 静默不触发，错误逃逸到进程顶层 | medium | 9.8 的**姊妹问题**（同一片「spawn 与错误边界」代码面） |
| **bug-202** | sync 块内 `let r = coro(io)!` 生成把 `task<int>` 赋给 `int32_t` 的坏 C++ | medium | C 形态「调用点兜错」在 sync 块内不可用 |
| **bug-203** | 隐式 future 在使用点被兑现后，块尾驱动仍再 `co_await` 一次 ⇒ 同一次失败抛两次 | medium-high | 决定「a 失败后能不能在使用点单独兜住」——目前**不能** |

⇒ **并入批 F**（与 9.8 同批，同一片代码面：`StmtSpawn.cpp` / `StmtSync.cpp` / `StmtTry.cpp` / `ExprGen.cpp`）。

---

## 8. 外部 plan 审查（out.md）核实与采纳（2026-12-14）

> 裁决为 **Changes Requested**：2 项 P0 + 8 项 P1 + 5 项 P2。
> 本节记录**本鲸鱼娘独立复核过的**条目与口径修正；未复核的按报告采信，但施工时逐条复跑
> （AGENTS.md §九.4：接手他人诊断先复跑再采信）。

### 8.1 本机独立复核的三条

| 审查项 | 复核结论 | 证据 |
| :-- | :-: | :-- |
| **P0-2**（A3「给 Channel 加 desc 扫描槽」不成立） | ✅ **属实** | `Channel<T>` 是普通 struct（`runtime/builtin/channel.h:13-26`），**无 `GcObject` 基类、无 `_desc`**；构造点是 `new aura_rt::Channel<T>(cap)`（`src/CodeGen/ExprCall.cpp:321`），**不走 `gc_alloc`**；`buffer_`/`senders_`/`receivers_` 全是 `std::deque`（元素在另一块堆）。⇒ GC 根本不知道 Channel 存在，`TypeDescriptor` 无从扫描 |
| **P1-8**（E2 / BUG-3 与 bug-145 重复） | ✅ **属实** | `issues/bugs/bug-145-cross-module-str-object-yields-true.md` `status: fixed`，标题即「跨模块 `str(对象)` 输出 `true`」，根因「`interfaceImplementations_` 只收本模块 impl ⇒ 退化 `string_of(指针)`」—— 与 BUG-3 同一件事 |
| **A1**（5.0 一行可行） | ✅ **属实** | `runtime/event_loop.h` 全文 49 行，**零 Windows 符号**（唯一命中 `:41` 是注释文字）；`io.cpp:14-18` 把 `win_iocp.h` 与 `event_loop.h` 一起关在 `#ifdef _WIN32` 内，而 `EventLoop` 在非 Windows 分支被无条件使用 |

### 8.2 口径修正

| 项 | 原写法 | 改为 |
| :-- | :-- | :-- |
| 批 A 项数 | §2 标题（`:109`）与 §5（`:462`）写 **4 项** | **3 项** —— A4 已删（裁定①移到 feature-23），只剩 5.0 / 5.1 / 8.1 |
| 批 E 项数 | 标 **7 项** | **5 项** —— E3 仅调研、E4 挂起（裁定④），不计入实施项 |
| 基线 2111 | 当既定事实 | **「施工前实测」** —— `.\test\build\aura_tests.exe`；AGENTS.md 的 1383 已过期 |
| E2 / BUG-3 | 独立缺陷 | **降级为 bug-145 回归复核**，§0.3 去重表补 BUG-3 |

### 8.3 采纳的 12 条修订建议 → 本 plan 落点

| # | 审查建议 | 落点 |
| :-: | :-- | :-- |
| 1 | A2 改方案为「AdapterRef trait」 | **§9.2**（本鲸鱼娘已按此重写） |
| 2 | A3 改方案为「GC 托管环形缓冲」+ 登记 ThreadChannel | **§9.3** |
| 3 | B1 根因改 `DeclTParams.cpp` 泛型形参收集 | §10 批 B 表 |
| 4 | B5 判据改 `isAssignable(Error, argTy)` | §10 批 B 表 |
| 5 | B6 加放行清单 | §10 批 B 表 |
| 6 | B4 补两条单测预期同步 | §10 批 B 表 |
| 7 | D2 补双形态（`OptionalSemType` + `GenericSemType{name==Optional}`） | §10 批 D 表 |
| 8 | D3 补裁定行（引 `READMEs/11-concurrency.md:726`） | §10 批 D 表 |
| 9 | D4 改独立 TLS 计数 | §10 批 D 表 |
| 10 | E2 降级回归复核 | §8.2 + §10 批 E 表 |
| 11 | 口径（批 A 3 / 批 E 5 / 基线实测） | **§8.2（已改）** |
| 12 | F3/F5 标注需同步的预期文件 | §10 批 F 表 |

---

## 9. 批 A 重设计（可执行修复细节）

### 9.1 A1 —— 5.0 Linux 构建阻断（1 行改动，**可立即开工**）

**改点**：`runtime/builtin/io.cpp:14-18`

```cpp
// 旧
#ifdef _WIN32
#include "../win_iocp.h"
#include "../event_loop.h"
#endif
// 新
#ifdef _WIN32
#include "../win_iocp.h"
#endif
#include "../event_loop.h"   // 非 Windows 分支的 readln FutureAwaiter 也用它
```

**为什么安全**：`event_loop.h` 只含 `<coroutine>` / `<mutex>` / `<condition_variable>` + `task.h`，
IOCP 相关声明全部留在 `win_iocp.h`（仍受 `_WIN32` 保护）。

**验证**：
1. `cmake --build build` → 成功或 `no work to do`（Windows 侧不回归）；
2. `aura_tests` 基线不降；
3. `example/test.aura` 产物 md5 不变（`5f1760a5a360f4139d176434775abddd`）；
4. ⚠️ **Linux 的真判据本机无法执行**（本机是 Windows）：需外部机
   `cmake -S runtime -B runtime/build && cmake --build runtime/build` 通过。

#### A1 实施记录（2026-12-14，commit `774bf60`）

**已改**：`runtime/builtin/io.cpp:14-19` —— `#include "../event_loop.h"` 移出 `#ifdef _WIN32`。

**同类核查（业主指示「修的时候顺便查查同类 bug」）**：

| 面 | 扫描方法 | 结果 |
| :-- | :-- | :-- |
| **include 条件化** | `grep -rn "win_iocp.h\|event_loop.h" runtime/` 逐个看守卫位置 | ✅ **只有 `io.cpp` 一个漏网**。`task.cpp:9-12` 已正确（`win_iocp.h` 在 `_WIN32` 内、`event_loop.h` 在块外）；`sync_context.h:19` 无条件包含；`win_iocp.h` 自身整个文件被 `#ifdef _WIN32` 包住（误包含也安全）；`runtime/CMakeLists.txt:71-77` 的平台源文件过滤正确（`if(WIN32)` 排 linux 那份，`else()` 排 win 那份） |
| **`std::ranges` / `std::views` 的 include** | 全仓 30 个文件用到，逐个查 `<algorithm>`/`<ranges>` | ⚠️ **`src/CompileTime/AnnotatePass.cpp` 真缺**（见下方「连带发现」）；`StmtControl.cpp` 的 `std::views::iota` 是**生成的 C++ 字符串**、`builtin/iterator.h` 的是**注释** ⇒ 均不需 include |

**连带发现（阻断验证，已就地修复但未提交）**：工作区存在 **33 个未提交的 clang-tidy 清理改动**
（`src/CompileTime` 13 / `runtime` 11 / `src/AST` 4 等）。其中 `AnnotatePass.cpp` 被
`modernize-use-ranges` 改写成 `std::ranges::any_of` + `std::views::keys`，**却没补
`<algorithm>` / `<ranges>`** ⇒ `test/build` 编译直接失败（`'any_of' is not a member of 'std::ranges'`）。
本鲸鱼娘补了这两个 include（`:18-19`）才跑通验证。**该文件其余 clang-tidy 改动仍留在工作区，未提交。**

**验证结果**：

| 判据 | 结果 |
| :-- | :-- |
| `cmake --build runtime/build` | ✅ 成功 |
| `cmake --build test/build` | ✅ 162/162（补 include 后） |
| `aura_tests` | ✅ **2111 / 2111 / 0**（与基线一致） |
| 产物 md5（`scripts/_tmp/lead_md5_verify.py`） | ✅ **pass=17 / fail=5** —— 5 个 DRIFT 全部是 bug-192 box 插入的已知项（`c29bdb3c`/`de1d12ca`/`5d748eb9`/`aa4f1eb4`/`ef1ba766`），**A1 零漂移** |
| Linux 构建 | ⏳ 需外部机 |

### 9.2 A2 —— 5.1 where 回归（**重设计**：AdapterRef trait）

**原修法①②都不成立（复核报告 P0-1）**：

| 原修法 | 为什么不成立 |
| :-- | :-- |
| ① `Rec::m() { return Adapter::mImpl(this,…); }` | `Rec` 定义在**被导入模块**的 header 里，本模块无法给它添加成员函数（C++ 类外定义必须在类内先声明）⇒ 对导入 record 不可行 |
| ② 泛型体直接发 `Adapter::mImpl` | 泛型体是 C++ 模板，手里只有字面实参 `T`；适配器是**具体 struct 名**（如 `PtShape`），C++ 文本层无法从 `T` 推出适配器名 |

**根因（行号级）**：`src/CodeGen/ExprMethodCall.cpp:1150-1164` 的适配器直调判据要求
`e.object->inferredType` 是 `RecordSemType` 且 `canonicalName` 非空。泛型体里 `x: T` 的
`inferredType` 是 `GenericSemType{resolvedName="T"}` ⇒ `recvKey` 为空 ⇒ 不走适配器
⇒ 退化为成员调用 `x->area()`；而单轨（bug-171）后 `Rec` **没有** `area` 成员 ⇒ 链接失败。

**新方案：适配器引用 trait（依赖名延迟到实例化点解析）**

1. **发 trait**：在适配器生成处（`src/CodeGen/DeclGen.cpp:606` / `:774`，即
   `ifaceAdapterCppName(recordName, iface.name)` 的两处）追加：
   ```cpp
   template<class R> struct <Iface>AdapterRef;                                   // 主模板，故意无定义
   template<> struct <Iface>AdapterRef<Rec*> { using type = <Rec><Iface>Adapter; };
   ```
   （`Rec*` 是 record 在 C++ 侧的表示；施工首步用探针确认泛型形参实例化后的实际类型形态。）

2. **泛型体判据**：在 `ExprMethodCall.cpp:1150` 现有分支**之前**插一条：
   ```
   若 inferredType 是 GenericSemType
      且 该名 ∈ 当前函数的类型形参
      且 当前函数 decl.where 中存在 "T impl I"（经类型别名解析后命中）
      且 I 中确有方法 e.method
   ⇒ 生成 "<I>AdapterRef<T_cpp>::type::<method>Impl(<recv>, …)"
   ```

3. **需要新增的编译期数据**：
   - `currentDeclWhere_`：进入 `genFunDecl` 时缓存 `decl.where`（**`src/AST/Stmt.h:415-417`** 的 `Decl::where`）；
   - 方法→接口解析：本模块走 `allIfaces_`，导入接口走 `imports_`（`CodeGenImport::exports`，
     145/146/147/149/151/152/153/155/156 族已铺好的通道）。

4. **回退面（必须保留）**：默认方法 / CppBridge / 含自由泛型的方法**没有 `Impl`**
   （`src/CodeGen/DeclGen.cpp:710-711` 会跳过它们）⇒ 泛型体命中这些方法时**仍走成员调用**，
   与现有 `adapterImplDeclared_` 的「确实声明过」门槛同义。

5. **不动单轨**：方法体仍只有 `Adapter::Impl` 一份，record 不多任何成员 ⇒ bug-171 契约不受影响。

**工作量与风险**：约 **150–250 行**，跨 `DeclGen.cpp` / `ExprMethodCall.cpp` / `CodeGen.h` / `CodeGen.cpp`；
属 bug-171 邻域 ⇒ **先补回归探针再动手**。

**验证探针（已在本机复现失败，2026-12-14）**：

⚠️ 本鲸鱼娘最初误以为 5.1 是**跨模块**形态，写了个 `import "a.aura"` + `fun measure<T>(v: T)` 的探针 ——
**错**。报告 §5.1 原文是**单文件 + `fun biggest<T>(a: T, b: T)`**，而且它是**本地 record**；
改用原文形态后本机一次复现成功。以原文为准：

```aura
// scripts/_tmp/a2/single.aura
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

**修前实测（本机，`aurac single.aura --cpp single.cpp -o single.exe`）**：

```
ld: undefined reference to `Circ::area()'
  in biggest<Circ*>(Circ*, Circ*)::{lambda()#1}::operator()() const
  at single.cpp:68
```

**生成码证据**（`single.cpp`）：

| 行 | 内容 | 含义 |
| :-: | :-- | :-- |
| `:33` | `int32_t area();` | `struct Circ` 内的**悬空声明**（无定义） |
| `:45-50` | `areaImpl(Circ*)` + `areaFn` 转发 | 适配器单轨的正确入口 |
| `:68/70/77/79` | `return _a0_0->area();` | **← 泛型体按成员调用 = 本 bug** |
| `:155` | `int32_t CircShape::areaImpl(Circ* __owner)` | 方法体唯一定义 |
| `:197` | `return CircShape::areaImpl(__c->cap_recv);` | **← 闭包捕获路径已正确走适配器，可作范本** |

判据：`single.aura` **rc=0 且实跑输出 `25`**（`biggest(x,y).r` = 5，5×5=25）。

### 9.3 A3 —— 8.1 Channel GC（**重设计**：GC 托管环形缓冲）

**原修法为什么不成立**：见 §8.1 的 P0-2（Channel 不是 GC 对象、deque 不可扫描）。

**新方案（报告方案 a）**：

1. **`Channel<T>` 变 GC 对象**（`runtime/builtin/channel.h`）：
   ```cpp
   template <typename T>
   struct Channel : GcObject {
       static const TypeDescriptor _desc;
       ...
   };
   template <typename T>
   inline Channel<T>* make_channel(size_t cap) {       // ← 新工厂，走 gc_alloc
       auto* ch = static_cast<Channel<T>*>(
           GcHeap::instance().alloc(sizeof(Channel<T>), &Channel<T>::_desc));
       ch->cap_ = cap;
       return ch;
   }
   ```

2. **`buffer_` 从 `std::deque<T>` 改为 GC 堆上的连续数组**：
   `T* buf_` + `size_t head_ / len_ / cap_`，块同样走 `gc_alloc`，其 desc 用 `InlineArrayField`：
   ```cpp
   // 字段语义见 runtime/types.h:99-114
   InlineArrayField f{ offsetof(Channel<T>, buf_), offsetof(Channel<T>, len_),
                       is_ptr_v<T>, sizeof(T), elem_gc_offset_v<T> };
   ```

3. **`senders_` 的挂起值同样搬进 GC 块**（否则挂起中的 `T value` 仍悬垂）。
   `receivers_` 只存 `coroutine_handle`，无 GC 指针，可不搬。

4. **分配点改工厂**：`src/CodeGen/ExprCall.cpp:321` 的模板串
   `"(new aura_rt::Channel<" + targ + ">(" + cap + "))"` → `"(aura_rt::make_channel<" + targ + ">(" + cap + "))"`。

5. **`ThreadChannel<T>` 一并登记**：它的 `Inner` 是 `new` 出来的
   （`runtime/builtin/thread_channel.h:105-123`），整个不在 GC 堆 ⇒ `sync.Channel<record>`
   内部 buffer 同样不被扫描。§9.3 的同一套改法适用；若本轮不做，**必须登记独立缺陷**。

**工作量**：约 **150–250 行**（runtime 为主 + 一处 CodeGen 模板串）。

**验证**：
1. 探针：`sync { spawn … channel<Record> … }`，push 后强制 `gc_collect()` 再读元素字段
   —— 原状崩溃/读垃圾，修后正确；
2. `aura_tests` 新增：`Channel<GcString*>` 跨 GC 后内容不变；
3. `example/used/test_channel.aura` 必须仍通过。

#### 9.3.1 A2/A3 实施记录（2026-12-14，commit `47a727c`）

**A2（5.1）** ✅

- 方案落地：**AdapterRef trait**（`DeclGen.cpp` 发 `template<class R> struct <Iface>AdapterRef;` + 按 record 特化；
  `ExprMethodCall.cpp` 在泛型 `where` 命中时发 `<I>AdapterRef<T>::type::mImpl(...)`）。
- 采用**按需发射**：`adapterRefNeededIfaces_` 只收本模块 AST 的 `where` Impl 界
  （`collectAdapterRefNeeded`，`DeclGen.cpp:678-682`）⇒ 既有产物零漂移。
- 顺手修了 bug-171 邻域一个既有缺口：带参 impl 直调在 GC 根化路径丢逗号（`Impl({0}{1})`）。
- 验证：`scripts/_tmp/a2/single.aura` **rc=0，实跑输出 `5`**（修前 `undefined reference to Circ::area()`）。
- ⚠️ **已知限制**：按需发射只扫本模块同候 ⇒ **跨模块会漏发**（record 在 A、泛型在 B 时 A 不知道要发 trait）。
  md5 实测「含 Adapter 的产物 = 0 个」，故可改无条件发射（更稳）；记为待办。

**A3（8.1）** ✅

- `Channel<T> : GcObject` + `ChannelBuf<T>`（GC 块，四形态 `desc()` 照 `array.tcc:882-964`）
  + `make_channel<T>(cap)`（`gc_tryAlloc`）；`buffer_` 改环形数组；`senders_` 存 `(handle, slot)`，
  挂起值进 `sendPool_`（值是 Channel 的 ptrField）。
- **关键坑**：`gc_tryAlloc` **不调构造函数** ⇒ 三个 `std::deque` 成员必须 placement new
  （`send` 挂起路径 `cap=1` 曾因此 SIGFPE，已修）。
- **测试适配**：`test/rt/test_coro_snapshot_wiring_p4b2.cpp` 的两个栈上 `Channel<int> ch`
  改 `auto* ch = make_channel<int>(0)`（`Channel` 已是 GC 对象，栈上裸构造不再合法）。
- 验证（Lead 复核）：`chan_gc` 等 8 条探针全绿；**`aura_tests` 2111/2111/0**；
  **md5 pass=17 / fail=5**（已知项）；**used 1..6 = 6/6**；`test_channel.aura` 通过。
- 新登记同类面：**bug-204**（ThreadChannel::Inner 不在 GC 堆）、**bug-205**（IOCP read_file 结果无根）、
  **bug-206**（spawn 协程参数无 GC 根——`chan_cap_full` 带 `gc_force()` 仍崩，属 CodeGen 根化面，本轮未修）。

---

## 10. 其余批次修正点（审查 P1/P2 → 施工判据）

> 以下是**施工时必须遵守的判据**，不是建议。逐条对应 `out.md` 的 P1-1..P1-7 与 §三的 ⚠️ 项。

### 批 B（6 项）

| 项 | 修正 | 落点 |
| :-- | :-- | :-- |
| **B1**（BUG-1 伪模板） | **根因改判**：不在 `qualifyRecordTypes`，在 **`src/CodeGen/DeclTParams.cpp:17-24` / `:62-66`** 的泛型形参收集 —— `:62-66` 把不在 `registeredTypes_`/`interfaceNames_` 的名字一律当形参，而 `interfaceNames_` 只收本模块（`CodeGen.cpp:612-613`）、`inferredType` 只对 enum 回填（`TypeResolver.cpp:127-133`）。修法 = **把 `inferredType` 回填推广到 Record/Interface** + 两处排除 | `DeclTParams.cpp` / `TypeResolver.cpp`。⚠️ 不要改 `mapType`（`TypeMap.cpp:783` 已幂等，会二次限定） |
| **B5**（9.2 throw 非 record） | **判据必须是 `isAssignable(Error, argTy)`，不能要求字面量** —— `throw e`（catch 变量）合法且有测试（`test_codegen_frames_p4a.cpp:497-514` C11 rethrow）；`test_sema_functions.cpp:121-134` 断言 `throw "err"` 无错 ⇒ 按字面量判会误杀并红 3 条 | `StmtFlow.cpp:171-187` |
| **B6**（9.3 for 非可迭代） | **必须加放行清单**：`ErrorSemType` / 未绑定 `GenericSemType`（`GenericSemType{resolvedName=""}`）/ record(hasIface Iterator) / Optional —— 判据对齐 CodeGen 分支（`StmtControl.cpp:469-546`）。当前 for-in **零校验**（`StmtFlow.cpp:236-246`） | `StmtFlow.cpp` |
| **B4**（9.1 `\|>`） | **必然红 2 条既有单测**，须同步改预期：`test/sema/test_sema_functions.cpp:233-240`、`test_sema_functype.cpp:332-340`（断言 `\|>` 无错）。`example/` 零命中；文档仅 `READMEs/02-lexical.md:82` | 单测 + 文档 |
| **B2**（8.3 `int()/float()` 实参不校验） | 校验加在 **`CallInfer.cpp:61` 的无符号分支**（`int/float` 只进 `BuiltinRegistry::functions_`，不入 `symtab_`）；须放行 `ErrorSemType` / 无 `inferredType` / 未绑定 Generic；`int(s, base)` 的 base 位不查 | `CallInfer.cpp` |
| **B3**（8.4 泛型字面量丢实参） | 落点 `TypeResolution.cpp:304-306`（遇 `GenericTypeRef` 即 `break`）+ `DeclChecker.cpp:552`。⚠️ **`canonicalName` 同时是 `typeMethods_` / `recordImplIfaces_` 的键**，写成 `Box<T>` 会让泛型方法查找 miss ⇒ 须核全 `CallInfer.cpp:581-584` 的拆基名兜底 | 三处 |

### 批 C（4 项）

| 项 | 修正 | 落点 |
| :-- | :-- | :-- |
| **C1**（8.5 List\<Union\> 装箱） | 复用 `genUnionBoxing`：`ExprGen.cpp:601-607` / `:639-643` 现只在 `AnySemType(inner=Union)` 时装箱 ⇒ 扩条件到「List 元素为 UnionSemType」。⚠️ 接口视图元素另走 `ExprGen.cpp:542-558`，BUG-2 属上游不能并入 | `ExprGen.cpp` |
| **C2**（8.8 泛型 union 返回） | 落点 `Assignability.cpp:196-208`（未解析 `T` 先 `return false`，union 分支在 `:211-244`）⇒ 把 union 目标处理**前置**。⚠️ `#42/#53` 容器拒绝不受影响 | `Assignability.cpp` |
| **C3**（9.5 union 重复成员） | 折叠点 `TypeResolver.cpp:199-211`（表达式路径已去重+折叠：`ExprInfer.cpp:75-87`）；去重后 match 不新增误报；enum 折叠需单独验；无全局类型缓存 | `TypeResolver.cpp` |
| **C4**（8.6 默认参数） | ⚠️ **不能只在调用点补参**：`importFuncSymbol` 只 qualify 类型、**不 qualify `defaultExpr`**（`SemAnalyzer.cpp:307`）⇒ 非字面量默认值会发裸名坏 C++。更稳：默认值写进导出函数声明的 C++ 头，**仅字面量型**走调用点补参 | `SemAnalyzer.cpp` |

### 批 D（4 项）

| 项 | 修正 | 落点 |
| :-- | :-- | :-- |
| **D2**（9.4 之上的 Optional 穷尽） | **双形态识别**：`OptionalSemType`（只在 `T\|None` 折叠出现）+ `GenericSemType{name==Optional}`（显式注解物化，`test_sema_optional.cpp:647-651`）+ 通配符覆盖（否则 `:761` 的 `int v / _` 误红）。既有 9 个 Optional match 全含 `None`/`_` ⇒ 0 条变红 | `MatchChecker` 族 |
| **D3**（9.11 send-after-close） | `channel.h:68` 静默丢弃 vs `thread_channel.h:61-63` 已抛 `make_runtime_error`；**`READMEs/11-concurrency.md:726` 已承诺 RuntimeError** ⇒ 属「修 bug 对齐文档」。**须在 §4 补裁定行 + 首条单测** | `channel.h` |
| **D4**（8.11 栈溢出） | ⚠️ **不能复用 `FrameGuard`**：无 guardPage / 无自有线程栈；`logical_stack.h:34/51-65` 容量 256 且溢出静默丢弃；`FrameGuard` 被 `CodeGen.cpp:1639` 的 `metaCollector_` 门控。**最小方案 = 独立 TLS 计数 + 函数入口无条件守卫 + env 可调阈值** | `logical_stack.h` + CodeGen 入口 |
| **D1**（5.2）等 | 按原条目 | — |

### 批 E（5 项）

| 项 | 修正 | 落点 |
| :-- | :-- | :-- |
| **E2**（BUG-3） | **降级为 bug-145 回归复核**（§8.1 已证），不再作为独立修法项 | 回归探针 |
| **E5**（8.12） | 拒绝不误伤，但**须排除内置 Stringer**（否则与 F6 冲突）；方法查找只在 `CallInfer.cpp:897-916` 的 `RecordSemType` 分支 | `CallInfer.cpp` |
| **E6**（9.12 str(enum)） | 真缺口（现生成坏 C++）：`ExprCall.cpp:387-391` 只认 `RecordSemType`；`string_of` 5 重载无 Path（`string.h:244-248`）⇒ 须给内置值类型另开分支（值语义 `p->to_string()`）。⚠️ **无既定格式**：`READMEs/03-types.md:339-344` 只讲变体访问；`Red` 与 `Color.Red` 都不破坏文档 ⇒ 需同步 03-types.md 并与 match 裸名规则一致 | 两处 + 文档 |
| **E7**（8.7） | ⚠️ **高风险，建议只做诊断/文档**：CodeGen 跳过自由泛型方法的视图函数指针（`DeclGen.cpp:230/307/321/711/737`）；显式 `<U>` 需 Parser+Sema+CodeGen，触及 171 单轨视图契约 | 降级 |

### 批 F（8 项）

| 项 | 修正 | 落点 |
| :-- | :-- | :-- |
| **F3**（9.6 `str(float)` 精度） | ✅ 不冲突：`%.6g`（`string.cpp:99`）；`test/` 无浮点输出断言；`baseline.json` 只比生成产物（运行时不入 md5）⇒ md5 / used 6/6 均不冲突。**须同步 `READMEs` 与 `used/6.aura` 的期望注释** | `string.cpp` + 文档 |
| **F5**（9.8 诊断文案） | 只断 **1 条**：`test_sema_functions.cpp:118` 断言旧文案，须同步 | Sema 诊断 |
| **F1**（8.9 注解器） | ⚠️ 风险中：`reflect.h:141` `call(owner, member, args)`，owner 空需裸名表 | `reflect.h` |
| **F4**（9.7 转义诊断） | ⚠️ **首次变硬错**：`Lexer.cpp` 无 escape/unterminated 任何诊断（grep 0）⇒ 须先扫全仓 `\` 用法防误红 | `Lexer.cpp` |
| **F2 / F7 / F8 / bug-201/202/203** | 纯文案或已明确，零红 | 按原条目 |

---

## 11. 批 B 实施记录（2026-12-14，commit `4a8b9c0`）

> 六项全绿：`aura_tests` **2111/2111/0**、md5 `pass=17 fail=5`（既有已知漂移）、`used/1-6` **6/6**。

| 项 | 实际落点 | 与 §10 修正点的偏差 |
| :-- | :-- | :-- |
| **B1** | `DeclTParams.cpp:29-31`（`inferredType` 认 Record/Interface）；`TypeResolver.cpp:127-172` 回填**仅导入符号**（`esym->isImported`）；interface 符号 `type` 恒空（bug-147 约定）⇒ `typeStore_` 保活 clone 回填 | ⚠️ **回填必须先收窄到导入**：初版推广到全部 Record/Interface ⇒ **本地** record 形参被回填 `inferredType` ⇒ metadata 物化判定被破坏（`CodeGen.cpp:1001-1005` 既有契约「Sema 不把形参 TypeExpr 写回 inferredType」）⇒ `CodeGenMeta.PruneDropsSymbolWithoutThunk` / `Meta.PruneKeepsFrameNumbering` 红；收窄后全绿（本地类型在 `DeclTParams.cpp:69` 本已由 `registeredTypes_/interfaceNames_` 排除） |
| **B2** | `CallInfer.cpp:153-185`（`int/float` 实参只收 string；放行 Error/无类型/未绑定泛型；`base` 位不查） | 无 |
| **B3** | `TypeResolution.cpp:302-325`（遇 `GenericTypeRef` 不再 break ⇒ `Box<T>` 落 canonicalName；`sealSelfRefs` 仍只全具体）；`SemAnalyzer.h:743-753/796-801`（`hasIface/implsOf` 拆基名兜底） | 未动 `DeclChecker.cpp:552`（声明期基名是 `typeMethods_/recordImplIfaces_` 的键）；`CallInfer.cpp:945` 拆基名兜底已有 |
| **B4** | `ExprInferMisc.cpp:482-494`（`|>` ⇒ `'|>' is not supported yet` + ErrorSemType，两侧仍推断）；`Parser/ExprParser.cpp:77-84` 保留语法；`READMEs/02-lexical.md:79-86` 删表+注记；2 条旧预期（`SemaFunctions.PipeValid` / `SemaFunType.PipeChain`）改断言 | 无（CodeGen `genPipeExpr` 占位 `/* pipe_expr */` 已不可达，未动） |
| **B5** | `StmtFlow.cpp:183-205`（throw 非 RecordExpr：`ErrorSemType` / 未绑定泛型 / 无类型放行，否则报错）；2 条旧预期（`ThrowInThrowing` / `ThrowInsideTry`）改断言 | 未用 `isAssignable`：Sema 里 Error 载体 = `ErrorSemType` 且 `isAssignable(ErrorSemType, x)` 恒 true（`Assignability.cpp:8`）⇒ 直接判 `ErrorSemType`；语义等价（不要求字面量、`throw e` 放行） |
| **B6** | `StmtFlow.cpp:266-304`（for-in 可迭代校验；放行 Error/无类型/未绑定泛型/Iterator（Generic/Interface/record hasIface）/channel/sync.Channel/string/List） | ⚠️ **Optional 不放行**（初版放行）：Lead 实测 `for x in opt` ⇒ 生成 `for (auto x : *opt.get())` ⇒ g++ `'begin' was not declared`；READMEs 未承诺 Optional 可迭代、`genForStmt` 无 Optional 分支 ⇒ 收窄为 Sema 拒绝（`b6_opt.aura` rc=1） |

**遗留（已登记，未修）**：
- B1 暴露的既有缺陷：别名 import 的导入类型出现在函数/方法**签名** ⇒ `.h` 用 `lib::Rec`，而 `namespace lib = …` 只在 `.cpp`（且排在 include 之后）⇒ g++ `'lib' has not been declared` ⇒ 新登记 [bug-207](../../issues/bugs/bug-207-alias-import-namespace-alias-not-in-header.md)（探针 `scripts/_tmp/b21/b1_alias_main.aura`）。
- B4：CodeGen `genPipeExpr` 占位不可达（Sema 已拒）。

---

## 12. 批 C 实施记录（2026-12-14，commit `9483c80`）

> 四项全绿：`aura_tests` **2111/2111/0**、md5 `pass=17 fail=5`（既有漂移）、`used/1-6` **6/6**。

| 项 | 实际落点 | 与 §10 修正点的偏差 |
| :-- | :-- | :-- |
| **C1**（8.5） | `ExprGen.cpp:601-616`：`genListExpr` 的 `anyElemUnion` 判定加 `else if (UnionSemType)` ⇒ 目标元素本身是 union 时同样走 `genUnionBoxing` 逐元素 `make_variant` | 无（接口视图元素分支 `ExprGen.cpp:542-558` 未并入） |
| **C2**（8.8） | `Assignability.cpp:196-217`（未解析泛型 source：target 为 `UnionSemType` 时放行落下方 union 分支逐变体匹配；非 union 目标仍 `return false`）+ `UnionBoxing.cpp:520-529`（**新增的 CodeGen 半**：未绑定泛型初值改用 `gsInit->name` 匹配 cppTypes 的 `T`，否则 `mapSemType` 返回 "auto" ⇒ 回退裸 `return x;` 坏 C++） | 多改一处 `UnionBoxing.cpp`（经 Lead 确认保留；不补则 Sema 过了仍坏 C++） |
| **C3**（9.5） | `TypeResolver.cpp:201-275`（union 分支先解析 + `equals` 去重 + 单成员归一化为该类型本身；`T\|None` 折叠与 P0 校验改用去重后列表；None 判定改 `NoneSemType`）+ `TypeMap.cpp:283-420`（**新增的 AST 侧同步**：`mapType` union 分支同样去重 + 单成员直返，`T\|None` 折叠看去重后串） | 多改 `TypeMap.cpp`（只改 Sema 不够，CodeGen AST 驱动仍出 `ValueVariant<int,int>`） |
| **C4**（8.6） | `ExprCall.cpp:758-776/811-822/1037-1048`：`genCallExpr` 补参链新增「导出表 `params[].defaultExpr`」分支（非别名裸名，归属经 `importedSymbolNs` 核对；字面量与非字面量 `= mk()` 均可，后者靠 `importedSymbolNs` 限定）；导入默认实参保守按堆根化（clone 的 AST 不复制 `inferredType`） | 简报建议「默认值写进导出函数 C++ 头 + 仅字面量补参」：实测导出表已带 clone defaultExpr ⇒ 统一调用点补参、**不改任何头文件签名**（md5 零风险）；别名 `lib.fn(...)` 走既有 `crossDefaults_` 未动 |

---

## 13. 批 D 实施记录（2026-12-14，commit `de8a6f3`）

> 全绿：`aura_tests` **2119/2119/0**（+8 新单测：D3 4 + D4 4）、`used/1-6` **6/6**、md5 `pass=7 fail=15`（**D4 预期漂移**，见下）。

| 项 | 实际落点 | 偏差 / 裁定 |
| :-- | :-- | :-- |
| **D1**（5.2） | `StmtChecker.cpp:62-66`（`elementTypeHint` 顶层 `ErrorSemType` ⇒ `cannot infer expression type; add an explicit type annotation for the binding ...`；Optional 嵌套分支保留）；`StmtFlow.cpp:100-109`（`checkReturnStmt` 顶层 Error ⇒ `cannot infer the type of the returned expression` + 已声明返回类型） | ① 嵌套遮蔽（`let x = 1; if … { let x = x + 1 }`）**真根因独立**：`checkLetDecl` 先 define 占位符再推断初始化器（`StmtChecker.cpp:180-207`）⇒ 初始化器的 `x` 解析到自身占位符；按简报「不硬改」未修，**已登记 bug-208**。既有 4 处断言未改、全绿 |
| **D2**（9.4） | `ExprInferMisc.cpp:740-779`（`isMatchExhaustive` 新增 Optional 分支：双形态 `OptionalSemType` / `GenericSemType{name=="Optional"}`；`None`/`_` 覆盖 None；类型模式/`_` 覆盖 Some） | 裁定：**Some/None 两变体都查**（只写 `None` 单臂也报 E014；与枚举/union 同口径）；常量臂不算覆盖整个 some。既有 9 个 Optional match 全绿、0 改断言 |
| **D3**（9.11） | `channel.h:31`（include error.h）+ `:217-223`（`send_awaiter::await_ready` 的 `ch->closed_` 分支由 `return true` 改 `throw make_runtime_error("send on closed channel")`）；新增 `test/rt/test_channel_send_closed.cpp`（4 TEST：send-after-close / rendezvous / close 幂等 / close 后缓冲排空） | 对齐 `thread_channel.h:61-63` 与 `READMEs/11-concurrency.md:726`；一条 throw 覆盖全部 send 路径（协程 send 必先过 await_ready）。**首条单测已补** |
| **D4**（8.11） | `runtime/logical_stack.h:83-143`（`g_callDepth` TLS 计数 + `kDefaultMaxCallDepth=100000` + `AURA_MAX_CALL_DEPTH` env 静态缓存 + `CallDepthGuard` + `throwStackOverflow` 声明）；`runtime/types.cpp:221-226` 定义（`make_runtime_error("stack overflow: call depth limit exceeded")`）；`DeclFun.cpp` 3 处（`genFunDecl`/`genMethodDecl`/`genConstructor`）+ **匿名帧 5 处**（`ExprClosureCallableObj.cpp:213`、`ExprClosureOldPath.cpp:270`、`StmtSpawn.cpp:93/:272`、`StmtSync.cpp:543`）无条件注入；`src/main.cpp:131-137` `linkStackFlag()`（**仅 `_WIN32`** 加 `-Wl,--stack,33554432`，Linux 为空串）+ `:374/:857` 两链接点；新增 `test/rt/test_call_depth_guard.cpp`（4 TEST）；`READMEs/10-error-handling.md` §10.5 | ① 抬栈 32MB：经 Lead 裁定保留（Windows 默认 2MB 下 ~15000 层即 0xC00000FD，不抬栈默认阈值 100000 无意义）。② 匿名帧原估 4 处、实测 **5 处**（spawn 有块/调用两形态）全部注入。③ 计深度 = 函数/方法/构造器 + 匿名帧入口（闭包 `__invoke` / F 域闭包 / spawn×2 / sync-for）。④ 实测（Windows、32MB）：`deep(50000)` 正常、`deep(100000/200000)` ⇒ RuntimeError；递归闭包 200000 层 ⇒ RuntimeError（修前 0xC00000FD）；env 阈值 5000 边界命中 |
| **新登记** | [bug-208](../../issues/bugs/bug-208-let-initializer-resolves-own-placeholder.md)（嵌套遮蔽初始化器解析到自身占位符） | — |

**md5 漂移说明**：D4 在每个函数/方法/构造器/匿名帧入口注入 `aura_rt::CallDepthGuard _cdg<N>/_cdga<N>;` 一行 ⇒ 含函数体的生成 `.impl` 全部漂移；`baseline.json` 未改（是否重设基线由业主定）。**本次 22 项中 15 项漂移**（含 D4 前既有的 5 项已知漂移：H1–H10 等 hazard 样本）。头文件 / meta 表 / `aura.meta.*` 不变。
**遗留**：① Linux（8MB 默认栈）下默认阈值 100000 的余量未实测（可能未到阈值即栈溢出）；② `-G1`/`-s` 优化档的崩溃深度余量未实测；③ 计数点不含接口默认方法生成的 thunk/适配器（有调用必经过被调函数自身守卫）。

---

## 14. 批 E 实施记录（2026-12-15，commit `43c8a0f`）

> 全绿：`aura_tests` **2125/2125/0**（+6 新单测：E1 2 / E6 2 / E7 2）、`used/1-6` **6/6**、md5 `pass=4 fail=18`（D4 预期漂移 15 项 + **p7_s4_w16 的 6 个产物 MISSING** —— 源探针 `scripts/f21_p7_s4_w16_main.aura` 已不在盘上、auc rc=0；非 E 批产物变化）。

| 项 | 实际落点 | 偏差 / 裁定 |
| :-- | :-- | :-- |
| **E1**（BUG-2） | `ExprMethodCall.cpp:795-816`（`[T]` 元素形参：List 元素是 iface view 且实参为 RecordSemType ⇒ `genRecordToViewIIFE` 物化 + view marker）；`StmtControl.cpp:745-800`（for-in 视图元素：`ViewRoot<view>` + value/forElem/viewRoot 名表，同名外层 view 恢复）；`test_codegen_iface_view.cpp` +2 单测 | 真缺口是写入侧 append/insert + 读取侧 for-in（列表字面量本来对）；跨模块 `[Interface]` 列表（别名/非别名 import）补测全过；`[Shape] = [{…}]` Sema mismatch 保持既有口径。连带发现别名 `impl lib.I` Parser 缺口 → **bug-209**（pending） |
| **E2**（BUG-3） | `ExprCall.cpp:409-438`（str/Stringer 分支适配器归属按 `genRecordToViewIIFE` 的 localImpl 口径；`recNs` 剥后段 `recBare`） | BUG-3 复核 = 已有 bug-145 场景修复通过（e2a/e2b 实跑 `str=Pt(7)`）；**新修 e2d_str**（imported record + 本地 Stringer impl 生成错模块适配器）实跑 `str=Pt2(9)`；跨模块 impl 直调 `p.to_string()` 链接失败 → **bug-210**（pending，疑似 bug-171 回归） |
| **E3**（5.3） | `SemAnalyzer.h:734-740`（`localTypeDeclNames_` + `importedReceiverDefName` 唯一判据）；`SemAnalyzer.cpp:36-44`；`DeclChecker.cpp:187-202/:225-320/:783-793`（buildTypeMethods 拒绝给导入类型定义裸方法/构造函数；declareDecl 不把被拒构造器并入导入符号） | **裁定 (a) Sema 拒绝**（§7.1 `impl lib.I` 调研推荐）；`SemaModules.CrossModuleDuplicateMethodRejected` 断言按裁定改为 E3 文案（bug-194 文案被取代，笔记补 §7.5）；**bug-211**（导入类型构造函数）并入 E3 并 fixed；e3j 本地遮蔽形态不误伤（不用 `isImported` 判据） |
| **E5**（5.5） | `BodyChecker.cpp:298-345`（impl 一致性校验块：enum receiver 且 `implInterface != "Stringer"` ⇒ 报 `enum type 'Color' cannot implement interface 'X'; ...`；去重表 `enumImplIfaceRejected_`）；`SemAnalyzer.h/.cpp` 去重表与清空；`DeclChecker.cpp:276-305` + `BodyChecker.cpp:328-334`（**bug-212 并入**：导入 enum 的 impl 一律按 E3 判据拒绝，E5 对导入 enum 跳过防重） | **裁定方案 B**：除内置 Stringer 外一律拒绝（含 Comparable/Iterator）；只报诊断不移方法表（无 E013 级联）；**bug-212**（导入 enum + 本地 `impl Stringer` 坏 C++）fixed |
| **E6**（8.7） | `ExprCall.cpp:439-459`（str 分支：`GenericSemType` + `isBuiltinConcreteTypeName` + `!isHeapType` + `findMethod(name,"to_string",0)` ⇒ `genGcRootedArgs(stArgs, "{0}.to_string()", ...)`）；`test_codegen_string.cpp` +2 单测（正/反面控制）；`READMEs/14-path-module.md` 补 `str(p)` 等价说明 | 数据驱动判据（不写死 Path）；`str(p)` 实跑 `/tmp/a/b.txt`；标量/record Stringer 不误伤 |
| **E7**（8.12） | `CallInfer.cpp:788-836`（接口值调用含自由泛型方法 ⇒ 清晰诊断；判据 `collectGenericNames` − 接口 `typeParams` 与 `ifaceMethodHasFreeGeneric` 同源）；`TypeParser.cpp:341-363`（接口方法显式 `<U>` ⇒ 1 条 Parser 文案并吞 `<...>`）；`READMEs/07-methods-interfaces.md:139-159` 已知限制；`test_sema_functype.cpp` +2 单测 | **裁定方案 ③**（清晰诊断 + 文档）：①/②（真支持）瓶颈在接口值视图对象模型（`{Fn,self}` 无法承载任意 U 分派，object-safety），属 feature 级改造 → 不混缺陷批；record 直调自由泛型保持可用（e7d 输出 `1`）；3 条既有锁定测试不动 |

**新登记**：bug-209（别名 `impl lib.I` 点号接口名 Parser 缺口，pending）、bug-210（跨模块 impl 直调 `p.to_string()` undefined，pending，疑似 bug-171 回归，待 Lead 复核）、bug-211（fixed）、bug-212（fixed）。
**md5 备注**：p7_s4_w16 的 6 个产物本轮 **MISSING**（源 `scripts/f21_p7_s4_w16_main.aura` 不在盘上、auc rc=0）—— 与 E 批无关，属验证源缺失，需要时需重建该探针或从基线移除。
**遗留**：① bug-209/bug-210 待排批；② 跨模块 enum 适配器（若将来要支持 `impl`）需 feature 级设计；③ 接口自由泛型真支持属 feature 级（方案 ①/②）。

---

## 15. 批 F 实施记录（2026-12-15，commit `aa4b89c`）

> 全绿：`aura_tests` **2158/2158/0**（2125→2158，+33 新单测）、`used/1-6` **6/6**、md5 `pass=4 fail=18`（12 项已知漂移 + p7_s4_w16 的 6 个产物源缺失 MISSING；F3 改 float 字面量发射未新增漂移）。

| 项 | 实际落点 | 偏差 / 裁定 |
| :-- | :-- | :-- |
| **F1**（8.9） | `runtime/builtin/reflect.cpp:294-325`：保留 `owner+"."+member` 精确匹配；未命中且 owner 为空/`"main"` ⇒ 回退 `kind==Fn && owner==nullptr` 裸名自由函数；其它 owner 不裸回退。`test/rt/test_reflect.cpp` +2 单测 | 走裸名回退（不存模块名别名）；连带登记 **bug-213**（内置模块函数 `[]` 实参 → error_type，pending 另案） |
| **F2**（8.10） | `src/Module/ExpandConst.cpp:640-651/:766-791/:806-819`：walk 前快照注解器名（本文件 + 直接依赖）；`expandDeclPrefixes` 的 `!ce` 分支命中注解器 ⇒ 原文案追加 `; did you mean '#Noop()'? (annotators must be written with parentheses, even with no arguments)`；`test/compile_time/test_annotator.cpp` +1 | 保留旧文案前缀兼容既有断言；跨模块只扫直接依赖 |
| **F3**（9.6） | `runtime/builtin/string.cpp`（`formatDoubleShortest`：to_chars 最短往返 + `%.17g` 回退；`from(double)`/`append(double)` 共用）+ `src/CodeGen/ExprGen.cpp:19-42/:412-415`（同源 `formatDoubleShortest`；`genFloatLiteral` 改用它，`DeclEnum.cpp:251` 经 `genFloatLiteral` 自动覆盖）；**bug-214 并入**（float 字面量不再被 `to_string` 截断；isfinite 且无 `.`/`e`/`E` 补 `.0` 防 `1.0/3.0` 变整数除）；`test/rt/test_string_float_format.cpp` +4；`READMEs/03-types.md` §3.1、`builtins/builtin.aurai` 注释 | 断言 `test_codegen_optional_union.cpp:1033/1048` 按批准改为 `c = 7.0;`（落地比原批 `7;` 更对：浮点字面量必须合法）；bug-214 笔记 `fixed`；探针 f3a 12/12 往返。**md5 未新增漂移** |
| **F4**（9.7） | `src/Lexer.cpp` `scanString`：未知转义 ⇒ Error `unknown escape sequence '\q'`（扫到闭合再返回，防级联）；EOF 前未闭合 / `\` 后 EOF ⇒ `unterminated string literal`；`src/Parser/{Parser.cpp,Parser.h,ExprParser.cpp,StmtParser.cpp}` 关联修复（`synchronize()` Eof 越界崩溃、Error token 用自身位置、EOF 级联抑制 `suppressFollowupErrors_`）；lexer 2 处旧断言按批准改 + 新增 3 用例；`READMEs/02-lexical.md` §2.3 补 `\r` 与报错说明 | 关联 Parser 改动保留（新 Error token 暴露的既有不变量缺口）；全仓扫描无既有源码依赖非法转义 |
| **F5**（9.8）+ bug-201/202 | `src/Sema/{SemAnalyzer.h, StmtFlow.cpp, ExprInferMisc.cpp, BodyChecker.cpp, StmtSync.cpp}`（spawn 体内 `throw`/`!` 补三条出路 help；`tryEntrySyncDepth_` + `spawnInsideDeadTry` 拒「try 包 spawn」）；`src/Diag/DiagnosticEngine.cpp`（多行 help 缩进）；`src/CodeGen/{CodeGen.h, ExprAccess.cpp, ExprCall.cpp, ExprMethodCall.cpp}`（`forceCoroAwaitOnErrorProp_`：sync 内 `coro()!` 立即 co_await）；`test/sema/test_sema_spawn.cpp` +8、`test_codegen_coro.cpp` +1；`READMEs/11-concurrency.md` 刷真实 help 示例 + bug-201 说明 | 裁定：文案保留 `'throw' used in non-throwing function`（只加 help，兼容 `test_sema_functions.cpp:118/:140`）；bug-201 判据取「无 sync/spawn 任务边界」（`try{if c{spawn}}` 也拒）；bug-201/202 笔记 `fixed` |
| **F6**（9.12） | `src/Sema/Checker/CallInfer.cpp`（`stringifiable` 放行 `EnumSemType`）；`src/CodeGen/ExprCall.cpp`（`str` 的 enum 分支：无捕获 lambda 按 `_tag` `switch` ⇒ `intern_string(原变体名)`；`enumCppShellName` 单源跨模块；实参含 `co_await` 先 hoist 到语句级 `_estrnN`）；`test/sema/test_sema_enum.cpp` +2、`test_codegen_enum.cpp` +3（含 co_await hoist 回归）；`READMEs/03-types.md` §3.2 | 裸变体名（`str(Color.Red)`⇒`"Red"`，与 match 裸名一致）；不依赖用户 `impl Stringer`；关键字变体 `_Tag::class_`+`"class"`；调用点内联 lambda（不给 enum 发头文件 helper，md5 少漂） |
| **F7**（9.13） | `runtime/builtin/string.cpp`（`string_to_int`/`string_to_float` 两侧 trim；错误文案用原输入；inf/nan 在 trim 后判）；`builtins/builtin.aurai` 注释；`test/rt/test_string_parse.cpp` +4 | 对齐 Python 3；空白-only 仍 ValueError 且文案保留原输入 |
| **F8**（BUG-C） | `src/CompileTime/Evaluator.cpp`（`evalMetaMember`：`#reflect.metadata()` 定向文案「returns a list [Metadata]; take an element first (...)」+ 其它 List 值的 list-aware 文案；`evalMember` List ⇒ list-aware）；`test/compile_time/test_by_predicate.cpp` +3；`READMEs/17-compile-time.md` §17.6.6 | 只改文案、不动语义/返回类型；无既有断言锁旧文案 |
| **bug-203** | `src/CodeGen/{CodeGen.h, CodeGen.cpp, ExprGen.cpp}`（新增 `unregisterFutureForDrive`：消费点按源头名从 `futureBlockStack_` 所有帧移除；不擦 `futureVars`/别名边）；`test/codegen/test_codegen_try.cpp` +2；笔记 `fixed` | 静态编译期注销（与既有「消费即静态兑现」框架一致）；t11b 修后只抛一次 |

**新登记**：bug-213（pending）、bug-214（fixed）。**笔记更新**：bug-201/202/203 → `fixed`。
**md5 备注**：与批 E 一致（12 项漂移 + p7_s4_w16 6 项 MISSING）；F3 的 float 字面量发射变更未引入新漂移。
**遗留（未排批）**：bug-204/205/206/207/208/209/210/213（pending）—— 见 GitHub #23-#27/#26/#27 等；批 E 的 bug-209/210 亦待排。本轮 plan 的 A–F 六批已全部完成。

---

## 16. 批 G 实施记录（2026-12-15，commit `0f2e4d3`）

> 收尾剩余 8 个 pending bug 全绿：`aura_tests` **2173/2173/0**（2158→2173，+15 单测）、`used/1-6` **6/6**、md5 `pass=4 fail=18`（12 已知漂移 + p7_s4_w16 6 MISSING，同批 F）。

| bug | 实际落点 | 偏差 / 说明 |
| :-- | :-- | :-- |
| 207（high） | `CodeGen.cpp:587-595`：别名 import 的 `namespace <alias> = …` 同时写入 `header`（include 块 + `#pragma once` 后、模块命名空间前）；非别名 header 零变化。+2 单测（`CodeGenCrossModule`） | 别名探针输出实测 `6`（笔记旧写 4 已改）；`test_codegen_meta` 头前缀断言未动 |
| 213（medium） | `CallInfer.cpp:679-744`（内置模块函数分支：`listFunctions` 全候选 + 实参推断传首候选形参 expected + 逐候选 `isAssignable` 校验）+ `CanonicalPropagation.cpp:34-58`（`semTypeFromBuiltinParam` 补 `[X]` 递归解析）；+2 单测 | 简报原判据「f1f 报 Sema 错」写窄了：按笔记方向 `[]` 在 `[Any]` 期望下正常定型（与 `g([])` 同语义）⇒ f1f 编译通过、运行期 symbol not found；Lead 裁定以 worker 为准 |
| 208（medium） | `StmtChecker.cpp:180-202/:296-324`：仅初始化器是 `FunExpr` 时提前 define 占位符；普通表达式推断后再 define。+2 单测 | 探针：d1a 通过、b208a `2/1`、b208b 标注 `15/10`、b208c 递归闭包 `fact5=120`、b208d 同层重声明仍 duplicate |
| 209（medium） | `DeclParser.cpp:1042-1052`（`impl` 接口名 `Identifier ('.' Identifier)*`）；`SemAnalyzer.h:823-851`（`hasIface` 限定名三路对齐，保住本地 `Shape` ≠ `lib.Shape`）；`CodeGen.cpp:315-329`（`ifaceAdapterCppName` 剥模块段）+ `:985-1025`（导入接口适配器按 alias 匹配导出表 + 克隆限定 `name`）；+2 单测 | `e1y_alias` 实跑 `1/2/13`；本地/非别名产物逐字节零漂移；两处边界登记 **bug-215** |
| 210（high） | `CodeGen.h:2234-2249`（新增 `importedImplMethodIface_`/`importedImplAdapters_`/`collectImportedImplAdapters`/`importedImplAdapterCppName`）；`CodeGen.cpp:437-483/:786-788`（按 `ifaceMethodHasAdapterImpl` 登记导入 impl 适配器）；`ExprMethodCall.cpp:1186-1198`（本模块未命中补查导入表 → `Adapter::methodImpl`）；+2 单测 | 确认是 bug-171 单轨回归面（数据源缺口）；不并进 `recordMethodIface_`（保住本模块语义）；e2a/e2b `direct=Pt(7)`、e2c/d/e 不变；方法值形态仍失败 → **bug-216** pending |
| 206（medium） | `StmtSpawn.cpp:40-73/:136-141`：block-form spawn 形参分类（GC 指针/接口视图/Any）+ 在 lambda 体 `RootFrame _rf_N` 后 `_rf_N.add((GcObject**)&param)` 就地根；+1 单测 | 先试 `FrameSlot+_raw` 使 3 条旧断言（锁「形参是裸指针不 .get()」）转红 → 改就地根、**既有断言零改动**；`chan_cap_full` 修后 rc=0；新登记 **bug-217**（spawn 接口视图形参 + `Any` 方法集）pending |
| 205（medium） | `runtime/builtin/io.cpp:162-182`（`read_file` result `GcRootHandle` Global + `GcCompactSuspendGuard` 跨 `co_await` + `IoAwaitable{hFile, result.get(), totalSize}`）；`win_iocp.h:49-67`（`void* buffer` → `GcString* target`）；`win_iocp.cpp:80-84`（`await_suspend` 现取 `data()`） | 无新单测（跨线程事件循环竞态无确定性载体；C++ A/B 探针 2MB×305 次+5 轮 major GC / 80B×656 次可 compact 全过作为证据，Lead 已接受）；新登记 **bug-218**（`sync` 内 spawn 异步 IO 死锁）pending |
| 204（medium） | `thread_channel.h` 单文件 route 2：`Inner` 只留 mutex/cv + head/len/cap/closed 整数；元素区上提 `ThreadChannel<T>::buf_`（`_desc` ptrField=1）复用 `channel.h` 的 `ChannelBuf<T>`（环形，`max(cap,1)`，写屏障）；`make_thread_channel` 根化 ch + 分配 buf；send 等待期根化形参、receive 解锁后才 alloc + 根化出槽值；`is_done = closed && len==0`；新 `test/rt/test_thread_channel_gc.cpp` +4 单测 | 复用而非抄写 `ChannelBuf<T>`（`channel.h` 零改动）；额外加固（等待期根化/解锁后 alloc）属「元素经 GC 仍安全」同族、API 语义不变；C++ A/B 探针 `alive=3/3` PASS；Aura 端到端 `sync.Channel` 与 `sync thread` 均过。**观察（未立条目）**：`optional.h` 的 `make_optional(T v)` 按值形参在 alloc 期间不随 compact 更新（全仓通用型态，本条 receive 已绕开） |

**新登记（pending）**：bug-215（限定接口名边界：适配器名撞车 / where 约束未归一）、bug-216（跨模块 impl 方法值链接失败）、bug-217（spawn 接口视图形参 + Any 方法集）、bug-218（sync wait_all 饿死 IOCP）。
**测试总数**：2158 → **2173**（+15）。**md5**：与批 F 一致（12 漂移 + 6 MISSING）。







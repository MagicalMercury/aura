# 11. 并发

**结构化并发**，所有函数默认可暂停，无 `async` 关键字。

Aura 提供两种 `sync` 并发：

| 语句 | 执行模型 | 适用场景 |
|:---|:---|:---|
| `sync { spawn (io: Io) { ... } }` | 协程（单线程协作式） | I/O 密集，异步 I/O 完成后自动恢复 |
| `sync thread { spawn (io: Io) { ... } }` | 真线程（多核并行） | CPU 密集，需要真正并行（见 §11.5） |

## 11.1 基本使用（协程级）

```aura
sync {
    spawn (io: Io) { io.println("Task A") }
    spawn (io: Io) { io.println("Task B") }
    // 此处可写同步代码
}
// 所有 spawn 任务完成后才继续
```

`sync` 内**未被消费**的 future 若抛异常，编译器会驱动完全部 future、记录**首个**异常、并在块尾重新抛出它；其余异常仅记录到 stderr。

`spawn` 启动的任务走的是**同一套**「驱动全部 → 记录首个 → 块尾重抛」路径：块内某个任务抛错时，**其余任务仍会跑完**，异常在 `sync` 块**末尾**才抛出，不会中断块内其他任务。

未捕获错误在终止进程前会打印**逻辑调用栈**（`Unhandled error: [<kind>] <message>` 首行 + 逐帧 `  at <name> (<file>:<line>)`）；`sync` 块内「其余异常」的 stderr 记录形如 `[aura_rt] additional sync error` 后接该错误的栈帧。档位由环境变量 `AURA_ERR_STACK` 控制（`on` / `off` / `on:threshold=N`，默认 `on`），详见 `10-error-handling.md` 的「未捕获错误的诊断输出」。

### 11.1.1 有界并发控制 `sync(max=N)`

```aura
// 最多同时运行 10 个 spawn
sync(max = 10) {
    for i in range(1000) {
        spawn (io: Io, i: int) {
            io.read_file("data/" + i + ".txt")!
        }
    }
}
```

当已启动的 spawn 数达到 N 时，新的 spawn 排队等待，有任务完成后自动补充。

### 11.1.2 并行迭代器 `sync for`

```aura
// 对列表每个元素自动 spawn
let items = [1, 2, 3, 4, 5]
sync for item in items {
    io.println("Processing value")
}
// 等价于：
// sync {
//     for item in items {
//         spawn (item: int) { io.println("Processing value") }
//     }
// }

// 带并发上限
sync for(max = 2) item in items {
    io.println("Bounded processing")
}
```

**捕获语义（2026-12-12 起）**：

```aura
let total = 0
sync for x in items {
    total = total + x        // ✅ 写外层值类型变量：真实传播
}
```

- `sync for` 的循环体编译成一个**协程任务**（`addTask([](auto item, auto& …) { … })`）。
  体内对**外层值类型变量**（`int` / `float` / `bool` / enum）的**裸赋值**经**引用形参**
  回写外层 ⇒ 写真实生效（此前按值形参传入、写只改副本而静默丢失，代码被编译期直接拒绝）。
- **生命周期**：`sync for` 展开在 `sync { … }` 内，而 `sync` 块会等全部任务完成才退出
  ⇒ 被引用捕获的外层变量在任务运行期间**始终有效**，不会悬垂。
- **数据竞争是调用方责任**（与本文件 §11.1 / §11.6 的约定一致）：多任务**共享可变状态**
  必须用 `sync.Mutex` + `lock` 保护，否则发生数据竞争、结果不确定。
  - `sync for` 的任务是**单线程协作式协程**：写同一累加器时，若两次赋值之间**没有挂起点**
    （`io` / `channel.receive` / 嵌套 `sync` 等），实际结果是确定的；一旦体内有挂起点，
    就必须加锁。
- **仍不传播的形态**（保持原语义）：
  - `sync thread for`（真线程）：引用会跨线程逃逸 ⇒ **仍按值捕获**，体内写外层值类型变量
    **不传播**。跨线程共享请改用 record 字段 / 容器 / `sync.Channel`，或用 `sync.Mutex` 保护。
  - `sync for` 体内的 `break` / `continue`：仍报编译期错误（不能跨出任务边界，与 `sync` 块同款）。

## 11.2 协程间通信 `channel<T>`

> 跨线程通信请用 §11.7 `sync.Channel<T>`（sync thread 块内）；本节的 `channel<T>` 仅用于 `sync { }` 协程块内。

```aura
// 创建有缓冲通道
let ch: channel<int> = channel(10)

sync {
    // 生产者
    spawn (ch: channel<int>) {
        for i in range(1, 100) {
            ch.send(i)
        }
        ch.close()
    }

    // 消费者
    spawn (ch: channel<int>) {
        for val in ch {
            io.println("Received value")
        }
    }
}
```

| 操作 | 语法 | 说明 |
|------|------|------|
| 创建 | `let ch: channel<T> = channel(cap)` | 有缓冲通道 |
| 发送 | `ch.send(value)` | 缓冲区满时挂起 |
| 接收 | `ch.receive()` | 返回 `Optional<T>`：缓冲区空时挂起；关闭且空时返回 `None`（关闭但缓冲非空继续返回 `some`） |
| 迭代 | `for val in ch { ... }` | 逐个产出元素 `T`；通道关闭且缓冲为空时退出 |
| 关闭 | `ch.close()` | 标记不再发送，允许接收方完成 |

> `ch.receive()` 返回 `Optional<T>`（与 §11.7 的 `sync.Channel<T>` 对齐）：未关闭且缓冲空时挂起；
> 未关闭且有数据立即返回 `some(value)`；已关闭但缓冲非空继续返回 `some(value)`（排空）；
> 已关闭且缓冲为空立即返回 `none()`（不挂起）。用 `is_none()` / `unwrap()` 或 `match` 消费
> （见 [§3.2](03-types.md)）；`for val in ch` 自动消费 `Optional` 并在 `none` 时结束循环。

> **元素类型必须显式标注**：`channel<T>` / `sync.Channel<T>` 的元素类型无法从构造表达式
> `channel(cap)` 推断，编译器不会猜测（v1 不做从 `send()` 反推）。
> 未标注时，`receive()` / `for val in ch` 会在编译期报错：

```aura
let ch: channel<int> = channel(10)   // 必须标注元素类型
let v = ch.receive()                 // 合法：从标注推断 v: Optional<int>
// let ch = channel(10)              // 编译错误：无法推断元素类型
```

## 11.3 协程透明性

程序员无需关心函数是否为协程，编译器自动判定。调用 I/O 或可能挂起的操作时，当前函数即成为协程，所有异步细节在生成的代码中处理。

```aura
// --- 演示：程序员无需关心 async/await ---
fun fetchUser(io: Io) throws -> string {
    let data = io.read_file("user.json")!   // I/O 操作自动挂起/恢复
    return data                               // 编译器自动生成了协程代码
}

// 在 main 中直接调用，和其他同步代码混写即可
fun main(io: Io) throws {
    let user = fetchUser(io)!            // 看起来是同步调用
    io.println("Loaded: " + user)        // 编译器帮你处理了挂起
}
```

## 11.4 `spawn` 约束

`spawn` 有三条编译期约束 + 一条运行时兜底：

1. **sync 可达**：`spawn` 所在函数必须被 `sync` 块**可达地调用**（直接，或经调用链 `sync → f → g`）。不再要求 `spawn` 词法上写在 `sync` 块内。
2. **显式捕获**：`spawn` 闭包体引用的外部变量必须出现在参数列表中（缺则编译报错）。
3. **`io` 在作用域内**：`spawn` 需要作用域内可见的 `io` 变量（缺则编译报错）。
4. **运行时兜底**：若运行时确实不在任何 `sync` 域内，`spawn` 抛 `Error`。

### 约束 1：sync 可达（函数级，非词法）

`spawn` 可以写在 `sync` 块外的函数体里，只要该函数能被某个 `sync` 块可达地调用：

```aura
fun worker(io: Io) throws {
    spawn (io: Io) { io.println("x") }
}

fun main(io: Io) throws {
    sync { worker(io) }        // ✅ 合法：worker 被 sync 可达调用
}

⚠️ 若 `worker` 本身是**协程函数**（体内含 I/O / 挂起点），则 `sync { worker(io) }` 这种**不绑定返回值**的裸调用语句当前存在已知缺陷：返回的 lazy `task` 被丢弃 ⇒ **被调协程不会启动**（`issues/bugs/bug-99-sync-block-bare-coroutine-call-statement-dropped.md`）。该形态的语义裁定与修复方向由 **feature-19** 承接。
```

调用链可以跨多层（`sync { f(io) }` → `f` → `g`），`sync thread` / `sync for` 同样是合法根。

**反例**（仍报错）：含 `spawn` 的函数全程无 `sync` 可达：

```aura
fun f() throws {
    spawn (io: Io) { io.println("t") }   // ❌ E018
}
fun main() throws {
    f()                                   // 不在任何 sync 块内调用
}
```

```
error[E018]: 'spawn' in function 'f' requires the enclosing function to be called
(directly or transitively) from a 'sync' block
```

**间接调用保守放行**：函数指针 / 闭包变量 / 接口动态分派 / 跨模块调用等**静态不可判**的调用形态，编译器不产生调用边、并让所在函数整体豁免 `E018`（宁漏勿误）。这类位置若运行时确实没有 `sync` 域，由**约束 4** 在运行期兜底。

### 约束 2：显式捕获（强制）

`spawn` 闭包体引用的外部变量**必须**出现在参数列表中；否则编译报错：

```aura
let k = 42
sync {
    spawn (io: Io) { io.println(str(k)) }   // ❌ k 不在捕获列表
}
```

```
error: spawn body references 'k' which is not in the capture list:
add it as 'spawn (k: <type>, ...)'
```

### 语法

```aura
// spawn 后跟参数列表 + 闭包体
// 参数列表声明需要从外部传入的变量及其类型
spawn (io: Io, n: int) {
    io.println("processing " + n)
}
```

**参数必须显式标注类型**（与函数声明一致）。无参数列表的旧写法 `spawn { ... }` **已被移除**，会报解析错误：

```aura
// ❌ 已移除的旧语法（缺参数列表）
let io = Io()
spawn {
    io.println("hello")
}

// ✓ 正确（显式传参）
let io = Io()
spawn (io: Io) {
    io.println("hello")
}
```

### 同名自动绑定

若参数名与外部变量名一致，实参自动传递，无需写调用括号：

```aura
let io = Io()
let n = 42
spawn (io: Io, n: int) {
    io.println("processing " + n)
}
// ↑ 编译器生成: spawn (io: Io, n: int) { ... }(io, n)
```

若参数名与外部变量名不一致，需**显式传实参**：

```aura
let my_io = Io()
spawn (io: Io) {
    io.println("hello")
}(my_io)
```

| 规则 | 说明 |
|------|------|
| sync 可达 | `spawn` 所在函数必须被 `sync` 块（传递）可达调用 |
| 显式捕获 | `spawn` 闭包体内的外部变量必须出现在参数列表中，缺失则编译报错 |
| 参数列表必需 | 无参数列表的 `spawn { ... }` 旧语法已移除 |
| 同名自动绑定 | 参数名匹配外部变量名时自动传参 |
| 类型必须标注 | `spawn` 参数须显式标注类型 |
| 参数只读 | `spawn` 参数在闭包体内为只读 |
| `io` 在作用域内 | 作用域内必须有可见的 `io` 变量 |

### `io` 约束（第二道闸门）

`spawn` 除上述可达性与捕获约束外，还要求**当前作用域内有可见的 `io` 变量**（供异步 I/O 使用）。这是**独立于 `E018` 的第二道检查**——可达性已放行的函数仍可能撞到它。

```aura
fun plain() throws {
    spawn (io: Io) { io.println("y") }   // ❌ 函数没有 io 形参
}
fun main(io: Io) throws {
    sync { plain() }                      // sync 可达：不报 E018
}
```

```
error: codegen: spawn requires an 'io' variable in the enclosing scope;
add an 'io: Io' parameter to the enclosing function
```

修法：给所在函数加 `io: Io` 形参，并把它列入 `spawn` 的参数列表。

### 任务体的 `throws` 状态与异常去向

`spawn` 的任务体**不是一个独立的 throws 作用域** —— 它继承**外层函数**的 throwing 上下文。外层函数没标 `throws` 时，任务体里连 `throw` 都写不进去：

```aura
fun worker(io: Io) {                                  // ← 没标 throws
    sync {
        spawn (io: Io) {
            throw { kind = "b", message = "x" }       // ❌
        }
    }
}
```

```
error: 'throw' used in non-throwing function
   = help: the spawn task body inherits the throwing context of the enclosing function; the error is re-thrown at the end of the enclosing 'sync' block, i.e. it escapes that function.
           1) wrap the spawn body in try/catch        (handle this task only)
           2) wrap the whole 'sync' block in try/catch (handle the batch)
           3) mark the enclosing function 'throws'     (let it escape to the caller)
           a spawn task body cannot declare 'throws' of its own
```

调用 `throws` 函数也一样（缺 `!` 报 `E016`，带 `!` 报 `'!' used in non-throwing function`；spawn 任务体内的 `!` 同样附带上面的三条出路 help）。

**异常路径是固定的**：

```
任务体 throw → 存进协程的 error_ → sync 块尾 co_await wait_all() 抛出 → 从「sync 所在的那个函数」抛出去
```

所以「外层函数要不要标 `throws`」取决于**这个异常有没有人接**：

| 写法 | 结果 |
|:---|:---|
| `sync` 块外层**包 try** | 异常在函数内被接住 ⇒ 外层函数**不用**标 `throws` |
| `sync` 块外层**不包 try** | 异常会冒出去 ⇒ 外层函数**必须**标 `throws` |

```aura
// 写法 1：整批兜底 —— 外层函数不用 throws
fun worker(io: Io) {
    try {
        sync { spawn (io: Io) { throw { kind = "b", message = "x" } } }
    } catch (e) {
        io.println("batch failed: " + e.message)
    }
}

// 写法 2：让调用者处理 —— 外层函数标 throws
fun worker(io: Io) throws {
    sync { spawn (io: Io) { throw { kind = "b", message = "x" } } }
}
fun main(io: Io) {
    try { worker(io) } catch (e) { io.println("caught: " + e.message) }
}

// 写法 3：单任务隔离 —— try 写进任务体
sync {
    spawn (io: Io) {
        try { risky() } catch (e) { io.println("this task failed: " + e.message) }
    }
}
```

> ⚠️ **`try { spawn … } catch` 被 Sema 拒绝**：`spawn` 是语句，`try` 只包住「提交任务」这一步，
> 任务体的抛出点在 `sync` 块尾，早已脱离该 `try` ⇒ catch 是**死代码**。直接写在 `try` 块体内
> （且与 `try` 之间没有 `sync` 任务边界）的 `spawn` 会报
> `error: 'spawn' cannot be wrapped in 'try' — ... this 'catch' would never run ...`。
> 要处理某一个任务的失败，**必须把 `try` 写进任务体**（写法 3）；整批兜底则把 `try` 包在
> `sync` 块**外面**（写法 1）；`try` 内若还有一层嵌套 `sync { spawn … }`，spawn 归内层 sync
> 自兜，合法。
>
> ⚠️ `spawn (params) throws { … }` **不是合法语法** —— 任务体没有自己的 `throws` 位。


### `sync` 块内的协程调用 = 隐式 future

在 `sync` 块内直接调用协程函数，不会立即等待；它启动一个**隐式 future**，直到该值被**消费**时才等待。因此多个协程调用会先全部启动，再按消费顺序等待：

```aura
sync {
    let a = fetchUser(io)     // 启动，不立即等待
    let b = fetchOrder(io)    // 同时启动
    io.println(a.user)        // 消费 a → 此处才等待
    io.println(b.id)          // 消费 b
}
```

→ **并行收益**：两个请求同时发起，而非串行。

> ⚠️ **实测现状（2026-10-03）**：当前实现是 **lazy `task`**（`runtime/task.h:106` `initial_suspend = suspend_always`）⇒ 协程体**直到消费点才首次 `resume`**，并非上句的「先全部启动」。探针 `scripts/_bug99/par1.aura`（形态与本段示例逐字一致）实测输出 `start 1 / end 1 / A: 1 / start 2 / end 2 / B: 2` —— **完全串行、零交错**（证据：`scripts/bug99_fix_report.md` §⑤ 探针 1）。故「并行收益」是**目标语义**，当前实现尚未达成；io 的提交/等待语义与并行化由 **feature-19** 承接（`plan/feature-19-io-offload-decoupling-draft.md`）。

**未被消费的 future 也会被驱动完成**：块内声明但从未使用的 future，编译器会在**其所在块的末尾**自动驱动（`co_await`），保证协程真正跑完，而不是被直接销毁。若 future 声明在嵌套块（`if` / `for` / `while`）内，驱动点在该嵌套块的末尾。

```aura
sync {
    fetchUser(io)                    // 声明后未消费
    io.println("in block")           // 先执行这句
}                                    // 块尾自动驱动 fetchUser 直到完成
```

⚠️ 注意：把 future 赋值给新变量（如 `let t2 = t`）会在该处**立即消费**它（编译器就地求值并解包为真正的值），因此别名不再是"延迟句柄"。

⚠️ **已知缺陷（bug-203）**：future 在使用点被消费、且该处的异常被 `try` 接住之后，
`sync` 块尾的驱动仍会对它**再 `co_await` 一次** ⇒ 同一次失败被上报**两次**，
第二次越过该 `try` 冒到块外。（若使用点**不**包 `try`，异常当场穿出块体，只报一次。）

### `sync thread` 块内的额外约束

在 `sync thread` 块内（见 §11.5），`spawn` 还需满足：

- **必须显式传参**：即使参数名与外部变量同名，也不能省略参数列表
- 原因：真线程间不共享栈，闭包捕获的栈变量在线程切换后会失效，必须按值拷贝

```aura
// ❌ sync thread 内不允许（无参数列表，旧语法已移除）
sync thread {
    spawn { io.println("x") }   // 缺参数列表且缺 io 捕获
}

// ✓ 正确
sync thread {
    spawn (io: Io) {
        io.println("x")
    }
}
```

### 运行时兜底

若间接调用绕过了编译期的 `sync` 可达检查，且运行时确实没有任何 `sync` / `sync thread` 块处于活跃状态，`spawn` 会抛出 `Error`：

```
[aura_rt] spawn requires a sync context: 'spawn' was reached at runtime while no
'sync' / 'sync thread' block was active on this thread (the enclosing function
must itself be called from a sync domain).
```

这是**最后防线**：正常代码应在上面的编译期检查中被拦下。

该 `Error` 若未被捕获，会经未捕获路径打印 `Unhandled error: [<kind>] <message>` 与逻辑栈（见 `10-error-handling.md` 的「未捕获错误的诊断输出」）。

## 11.5 `sync thread` — 真线程并发

`sync thread` 是**真线程**的结构化并发：spawn 出的任务由全局线程池在多个 OS 线程上并行执行，能利用多核 CPU。`thread` 是软关键字，仅在 `sync` 后作关键字识别，其他位置仍是普通标识符。

### 11.5.1 基本语法

```aura
sync thread {
    spawn (io: Io, i: int) {
        io.println("hello from thread " + i)
    }
}
// 所有 spawn 任务完成（join）后才继续
```

### 11.5.2 与 `sync`（协程）的对比

| 维度 | `sync { ... }`（§11.1） | `sync thread { ... }` |
|:---|:---|:---|
| 执行模型 | C++20 协程，单线程协作式 | OS 线程，全局线程池调度 |
| 并行性 | ❌ 协作式调度，无真正并行 | ✅ 多核真正并行 |
| 阻塞点 | `co_await _ctx.wait_all()` | `thread_pool::wait_all()` |
| spawn 参数 | 可同名自动绑定 | **必须显式传参** |
| 适合场景 | I/O 密集（异步 I/O 完成后自动恢复） | CPU 密集（计算、并行 map） |
| GC 协作 | 栈根 `GcRootHandle` 直接可见 | 每线程独立分配缓冲 + STW 暂停 |

### 11.5.3 有界并发 `sync thread(max = N)`

```aura
// 最多同时运行 4 个 spawn
sync thread(max = 4) {
    for i in range(1000) {
        spawn (io: Io, i: int) {
            // CPU 密集计算
            let r = fib(i % 30)
            io.println("fib(" + i + ") = " + r)
        }
    }
}
```

`max` 省略时默认上限为 `hardware_concurrency`（指同时运行的 spawn 任务数上限，防止资源耗尽）。

### 11.5.4 共享数据的同步

`sync thread` 内的多个 spawn 任务通过指针共享 GC 对象（如 `Array<T>*`）时，**必须**使用 §11.6 的 `sync.Mutex` + `lock` 块保护临界区，否则会发生数据竞争。

```aura
let counter = [0]
let m = sync.Mutex()

sync thread(max = 4) {
    for i in range(1000) {
        spawn (io: Io, m: sync.Mutex, counter: [int], i: int) {
            lock (m) {
                counter.append(i)
            }
        }
    }
}

io.println("count: " + counter.len())   // 1001
```

### 11.5.5 已知限制（v1）

- ❌ 不支持 `sync thread` 嵌套（外层已是线程池调度，内层无意义）
- ❌ 不支持 `sync thread` 块内 `await`（Aura 暂无 await 关键字）
- ❌ 不支持 `sync thread` 块内调用返回 `task<T>` 的协程函数（协程与线程调度冲突）
- ❌ 不支持 `sync thread` 块内 `return` / `break` / `continue` 跨出
- ❌ 无界 `sync thread` 任务数受 `hardware_concurrency` 限制

后续 v2 计划：work-stealing 任务队列、`sync thread` 内嵌套协程。跨线程通信已通过 `sync.Channel<T>` 实现，详见 §11.7。

## 11.6 `sync.Mutex` 与 `lock` 块

`sync.Mutex` 是用户级互斥锁，配合 `lock (m) { ... }` 块语句使用，保护共享数据免受并发修改。`lock` 是软关键字，仅在语句起始位置 + 后续 `(` 时识别，其他位置仍是普通标识符。

Aura 锁族（v1.1）支持三种锁类型，统一通过 `lock` 块使用：

| 类型 | 构造 | `lock` 用法 | 语义 |
|:---|:---|:---|:---|
| `sync.Mutex` | `sync.Mutex()` | `lock (m) { }` | 互斥锁，独占 |
| `sync.RWMutex` | `sync.RWMutex()` | `lock (rw.r()) { }` / `lock (rw.w()) { }` | 读写锁，多读单写 |
| `sync.Once` | `sync.Once()` | `lock (once) { }` | 一次性执行，body 仅首次执行 |

### 11.6.1 基本用法

```aura
let counter = [0]
let m = sync.Mutex()

sync thread(max = 4) {
    for i in range(1000) {
        spawn (io: Io, m: sync.Mutex, counter: [int], i: int) {
            lock (m) {
                counter.append(i)    // 临界区：自动加锁/解锁
            }
        }
    }
}

io.println("count: " + counter.len())   // 1001
```

### 11.6.2 设计原则：强制块语句

Aura **不暴露** `m.lock()` / `m.unlock()` 方法，强制用户使用 `lock (m) { ... }` 块。理由：

| 风险 | 手动 lock/unlock | `lock` 块 |
|:---|:---|:---|
| 忘记 unlock | ❌ 会发生 | ✅ 块结束自动 unlock（RAII） |
| 跨函数持锁 | ❌ 允许（锁泄漏到调用者） | ✅ 词法作用域禁止 |
| 异常时未 unlock | ❌ 需手动处理 | ✅ 析构自动 unlock |
| 死锁风险 | 高 | 低 |

### 11.6.3 语法

```aura
lock (lockExpr) {
    // 临界区
}
// lockExpr：求值为 sync.Mutex / RWMutexReadView / RWMutexWriteView / Once 的表达式
```

`lockExpr` 可以是任意求值结果为合法锁类型的表达式：

```aura
let m = sync.Mutex()
let rw = sync.RWMutex()
let once = sync.Once()

lock (m) { ... }                      // Mutex 变量
lock (obj.mutex) { ... }              // 字段访问
lock (get_lock()) { ... }             // 函数调用

lock (rw.r()) { ... }                 // RWMutex 读锁（多读并发）
lock (rw.w()) { ... }                 // RWMutex 写锁（独占）

lock (once) { ... }                   // Once：body 仅首次执行
```

### 11.6.4 Sema 规则

| 规则 | 内容 | 示例 |
|:---|:---|:---|
| **L1** | `lockExpr` 求值结果必须为 `sync.Mutex` / `RWMutex.r()` / `RWMutex.w()` / `sync.Once` 类型 | `lock (123) { }` ❌ |
| **L3** | `lock` 块内禁止 `return` / `break` / `continue` 跨出 | 见下方示例 |
| **L6** | `lock` 块内禁止 `spawn`（不应持锁启动新任务） | 见下方示例 |

```aura
fun bad(io: Io, m: sync.Mutex) {
    lock (m) {
        return              // ❌ cannot return out of lock block
    }
}

fun bad2(io: Io, m: sync.Mutex) {
    for i in range(10) {
        lock (m) {
            break           // ❌ cannot break out of lock block
            continue        // ❌ cannot continue out of lock block
        }
    }
}

fun bad3(io: Io, m: sync.Mutex) {
    lock (m) {
        spawn (io: Io) {   // ❌ cannot spawn inside lock block
            io.println("x")
        }
    }
}
```

### 11.6.5 `lock` 软关键字与标识符共存

`lock` 在非语句起始位置仍是普通标识符，可作变量名：

```aura
let lock = sync.Mutex()    // lock 作为变量名（合法）
lock (lock) {              // 第一个 lock 是关键字，第二个 lock 是变量
    io.println("ok")
}
```

### 11.6.6 `sync.RWMutex` — 读写锁（v1.1）

读写锁区分读访问和写访问，多读并发、写独占。**写优先**：当 writer 等待时，新进入的 reader 会主动让出，避免 writer 被 reader starve。

```aura
let cache : [int] = []
let rw = sync.RWMutex()

sync thread(max = 4) {
    for i in range(500) {
        spawn (cache: [int], rw: sync.RWMutex, i: int) {
            if (i % 50 == 0) {
                lock (rw.w()) {                 // 写锁：独占
                    cache.append(i)
                }
            } else {
                lock (rw.r()) {                 // 读锁：多读并发
                    let _ = cache.len()
                }
            }
        }
    }
}
```

**写优先机制**：
- `Inner::waiting_writers` 原子计数器，writer 等待时递增
- `ReadGuard` 进入前检查 `waiting_writers == 0`，有 writer 等待时让出
- 效果：writer 等待时新 reader 会让出，writer 必然能获取锁

### 11.6.7 `sync.Once` — 一次性执行（v1.1）

`sync.Once` 保证 `lock (once) { body }` 中的 `body` **仅首次执行**，后续调用直接跳过。常用于并发初始化配置、加载缓存等场景。

```aura
let config : [int] = []
let once = sync.Once()

sync thread(max = 4) {
    for i in range(1000) {
        spawn (config: [int], once: sync.Once, i: int) {
            lock (once) {                       // 仅首次进入 body
                config.append(i)
                config.append(42)                // 模拟配置项
            }
        }
    }
}

io.println("config.len=" + config.len())         // 2（仅首次执行）
```

**实现要点**：
- 双检查：fast path 无锁读取 `done_`；慢路径持锁后再检查
- `try_lock` 轮询 + `gc_safepoint()` 响应 STW
- `std::lock_guard` + `adopt_lock` 保证 `body` 抛异常时也能 `unlock`

### 11.6.8 STW safepoint 感知（v1.0+）

所有锁族的 Guard 构造和 wait 操作都**必须** safepoint 感知，避免持锁线程被 STW 暂停时其他线程在 `lock()` 上阻塞无法到达 safepoint（死锁）。

- **Guard 构造**：用 `try_lock()` 轮询 + `gc_safepoint()`
- **wait 操作**：用 `unlock + sleep_for(1ms) + lock` 轮询 + `gc_safepoint()`
- **避免 `cv.wait/wait_for`**：GCC 11 TSan 对 `pthread_cond_timedwait` 追踪有 bug，且阻塞期间无法响应 STW

详见 [plan/done/gc_mutex_deadlock_fix_report.md](../plan/done/gc_mutex_deadlock_fix_report.md)。

### 11.6.9 已知限制

- 不支持 `WaitGroup`（等待重新设计）
- `Once` 的 `body` 中若抛异常，`done_` 不会被设置为 `true`，下次仍会重试（符合 Go 语义）
- `RWMutex` 不支持可重入（同线程重复 `rw.r()` 会死锁）

## 11.7 `sync.Channel<T>` — 跨线程通信通道（v1.0）

`sync.Channel<T>` 是**真线程**间的阻塞通道，用于 `sync thread` 块内跨线程通信。与 §11.2 的协程 `channel<T>`（基于 `co_await` 挂起）完全独立：

| 维度 | `channel<T>`（§11.2） | `sync.Channel<T>`（§11.7） |
|:---|:---|:---|
| 适用场景 | `sync { }` 协程块 | `sync thread { }` 真线程块 |
| 底层实现 | C++20 协程 `co_await` 挂起 | `std::mutex` + `std::condition_variable` + `std::deque` |
| 阻塞语义 | 挂起当前协程，让出执行权 | OS 线程阻塞，等待数据/容量 |
| `receive` 返回 | `Optional<T>`（关闭且空时返回 `None`；关闭但缓冲非空继续返回 `some`） | `Optional<T>`（关闭且空时返回 `None`） |
| 跨线程安全 | ❌ 协程单线程内使用 | ✅ 多核并行安全 |

### 11.7.1 基本使用

```aura
let ch: sync.Channel<int> = sync.Channel(10)   // 容量 10

sync thread(max = 2) {
    // 生产者
    spawn (ch: sync.Channel<int>) {
        for i in range(5) {
            ch.send(i)
        }
        ch.close()
    }

    // 消费者
    spawn (ch: sync.Channel<int>, io: Io) {
        let count = 0
        while true {
            let v = ch.receive()
            if v.is_none() { break }       // close 且空 → None
            count = count + 1
        }
        io.println("count: " + count)      // 5
    }
}
```

### 11.7.2 API

| 操作 | 语法 | 行为 |
|:---|:---|:---|
| 创建 | `sync.Channel<T>(cap)` 或 `sync.Channel<T>()` | 有缓冲通道；`cap=0` 视为 `cap=1`（近似无缓冲） |
| 发送 | `ch.send(value)` | 缓冲区满时阻塞；**已关闭时抛 `RuntimeError`** |
| 接收 | `ch.receive() -> Optional<T>` | 缓冲区空时阻塞；**已关闭且空时返回 `None`** |
| 关闭 | `ch.close()` | 标记不再发送；唤醒所有阻塞的 send/receive |
| 查询 | `ch.is_done() -> bool` | 已关闭且缓冲区空 |
| 迭代 | `for val in ch { ... }` | `sync thread` 块内自动展开为 `while + receive + is_none` |

> 与 §11.2 的 `channel<T>` 相同：`sync.Channel<T>` 的元素类型**必须显式标注**
> （`let ch: sync.Channel<int> = sync.Channel(10)`），否则 `receive()` / `for val in ch`
> 编译期报错（编译器不做从 `send()` 反推）。

### 11.7.3 `Optional<T>` — receive 的返回类型

`receive()` 返回 `Optional<T>` 而非直接返回 `T`，以安全表达"通道已关闭且缓冲为空"的语义。

| 方法 | 行为 |
|:---|:---|
| `opt.is_none() -> bool` | 是否为 `None`（关闭且空时） |
| `opt.unwrap() -> T` | 取出值；**对 `None` 调用抛 `RuntimeError`** |

> 注：Aura 已有联合类型 `T | None`，但当 `T` 为 GC 堆类型（`string` / `[T]` / `record*`）时存在 GC 栈扫描破绽。`Optional<T>` 作为 GC 堆对象封装，规避此问题。详见 [plan/done/channel_thread_issue.md](../plan/done/channel_thread_issue.md) §三。

### 11.7.4 `for val in ch` 迭代（sync thread 块内）

在 `sync thread` 块内，`for val in ch` 自动展开为阻塞 `while + receive` 循环，无需手动判断 `is_none`：

```aura
sync thread(max = 2) {
    spawn (ch: sync.Channel<int>) {
        for i in range(10) { ch.send(i) }
        ch.close()
    }
    spawn (ch: sync.Channel<int>, io: Io) {
        for val in ch {                    // 自动展开为 while + receive + is_none
            io.println("got " + val)
        }
    }
}
```

等价于：

```aura
while true {
    let _opt = ch.receive()
    if _opt.is_none() { break }
    let val = _opt.unwrap()
    io.println("got " + val)
}
```

> 注：`for val in ch` 仅在 `sync thread` 块内支持。在 `sync { }` 协程块内仍走 §11.2 的 `co_await` 路径。

### 11.7.5 错误处理

```aura
let ch: sync.Channel<int> = sync.Channel(10)
ch.close()

sync thread(max = 1) {
    spawn (ch: sync.Channel<int>, io: Io) {
        try {
            ch.send(1)                       // ❌ 抛 RuntimeError
            io.println("no throw")
        } catch (e) {
            io.println("caught")             // caught
        }
    }
}
```

### 11.7.6 fan-out / fan-in 模式

```aura
let jobs: sync.Channel<int> = sync.Channel(100)
let results: sync.Channel<int> = sync.Channel(100)

sync thread(max = 5) {
    // 生产者：投放 20 个任务
    spawn (jobs: sync.Channel<int>) {
        for i in range(20) { jobs.send(i) }
        jobs.close()
    }

    // worker：消费 jobs，产出 results
    spawn (jobs: sync.Channel<int>, results: sync.Channel<int>) {
        while true {
            let j = jobs.receive()
            if j.is_none() { break }
            results.send(j.unwrap() * 2)
        }
        results.close()
    }

    // 汇总者：累加所有结果
    spawn (results: sync.Channel<int>, io: Io) {
        let sum = 0
        while true {
            let r = results.receive()
            if r.is_none() { break }
            sum = sum + r.unwrap()
        }
        io.println("sum: " + sum)             // 380
    }
}
```

### 11.7.7 无缓冲通道

`sync.Channel<T>()` 或 `sync.Channel<T>(0)` 创建无缓冲通道（v1.0 实现为 `cap=1` 近似，真正的 rendezvous 直接交接推迟到 v1.1）：

```aura
let ch: sync.Channel<int> = sync.Channel(0)

sync thread(max = 2) {
    spawn (ch: sync.Channel<int>) {
        ch.send(42)                          // 阻塞至 receiver 就绪
        ch.close()
    }
    spawn (ch: sync.Channel<int>, io: Io) {
        let v = ch.receive()
        io.println("v: " + v.unwrap())       // 42
    }
}
```

### 11.7.8 实现要点

- **间接指针 `Inner* inner_`**：`std::mutex` 不可移动，但 `GcObject` 在 compact GC 时会被 memcpy 搬迁。间接指针指向 `new` 出的堆对象，规避搬迁冲突（同 §11.6 `Mutex` 模式）
- **safepoint 协议**：阻塞用 `unlock + gc_safepoint() + sleep_for(1ms) + lock` 轮询，**不用 `cv.wait_for`**，避免 STW 期间锁重获死锁（与 §11.6.8 同原则）
- **GcRootHandle 防 `this` 悬垂**：每个方法开头构造 `GcRootHandle<ThreadChannel*> selfRoot(self)`，防 compact 搬迁导致 `this` 悬垂
- **Finalizer**：GC 时 `delete inner_` 防内存泄漏
- **`Optional<T>::desc()` 用 `if constexpr (std::is_pointer_v<T>)`** 为 GC 指针 T 注册 `value_` offset；非指针 T 无指针字段

### 11.7.9 已知限制（v1.0）

- ❌ `for val in ch` 迭代语法仅在 `sync thread` 块内支持，不能用于 `sync { }` 协程块
- ❌ 无缓冲通道（`cap=0`）实现为 `cap=1` 近似，真正的 rendezvous 直接交接推迟到 v1.1
- ❌ 不支持 `select { case ... }` 多路复用语法（v1.2 远期）
- ❌ `Optional<T>` 暂无 `map` / `and_then` / `or_else` 链式操作（v1.3 远期）
- ❌ `cv.notify_all` 唤醒后仍走 1ms `sleep_for` 轮询，延迟较高（v1.1 优化为 `try_lock` 快速重获）
- ❌ 与协程 `channel<T>` 不可互操作（独立类型，跨场景需显式转换）

## 11.8 GC 运行时与调试日志（v0.8+）

Aura 运行时 GC 支持**事件级日志**：设置环境变量 `AURA_GC_LOG` 后，每次 GC 在 **stderr** 输出触发时机、分阶段耗时与回收量（默认关闭，零开销）。

### 11.8.1 环境变量语法

```
AURA_GC_LOG=gc=info                  # 输出 gc 标签 info 及以上级别
AURA_GC_LOG=gc*=trace                # 通配 gc*：gc 子树全部标签
AURA_GC_LOG=gc=info,gc/phase=debug   # 多标签逗号分隔
```

| 标签 | 内容 |
| ---- | ---- |
| `gc` | 每次 GC 主行（触发时机/耗时/内存变化） |
| `gc/phase` | 分阶段耗时明细（根扫描/标记/收尾） |
| `gc/memory` | 对象数/字节数变化明细（预留） |
| `gc/trigger` | 触发原因（阈值/碎片率/forceGc） |

**级别**：`trace < debug < info < warning < error`。默认全 Off（零开销）；仅设置子标签时 `gc` 自动默认 `info`（对标 Java `-Xlog` 语义）。环境变量值允许首尾空白（自动 trim）。

### 11.8.2 输出格式（Go `gctrace` 风格）

```
[GC][info] concurrent #7 @0.010s: 0.75+0.51+0.69 ms clock, live 38542->20266 (2.0MB->1.2MB), freed 824.8KB
[GC][debug][phase] concurrent: roots=0.75ms mark=0.51ms finalize=0.69ms (wait=..ms work=..ms)
[GC][debug][trigger] concurrent #7: youngBytes>=threshold
```

- **并发路径三阶段 `a+b+c ms clock`**：STW 根扫描 + 并发标记 + STW 收尾；收尾内部再拆分 `wait`（STW 停靠等待）与 `work`（补扫/SATB/回收）——用于诊断收尾耗时构成
- `live A->B (X->Y MB)`：存活对象数 + 活跃字节变化；`freed`：本次回收量
- STW 路径（minor/mixed/major/sweepLarge）为单值耗时

### 11.8.3 `gc_stats()` 内置函数

`gc_stats()` 返回聚合统计字符串（含**最近一次 GC 耗时** `last=` 字段）：

```
GC: alloc=11.0MB young=56B old=3.4MB gc=7 minor=9 mixed=2 live=62139 pages=2739 medium=5 large=44 freeMed=1 los=1/302.6KB last=49.08ms
```

配合 `gc_force()`（强制触发一次完整 GC）可测量任意时点的 GC 行为。`gc_force` 路径同样产生事件日志（`trigger=forceGc`）。

# 17. 编译期与元数据（`#` 语法）

> **状态（2026-12-04，feature-21 P8 收官）**：`#const` 宏展开、`#(表达式)` / `#{...}` 编译期求值、`#fun` 已可用；
> `#type` 登记、`#where` 五界校验（含 5c 的 `by #f` 谓词）与元数据挂载已在 **Phase 4 / 5a / 5c** 落地（编译期校验）；运行期 `reflect` 库 **5b 起可用**，**Phase 8 已补齐** `Any` 四类表示、enum 变体表（`variants()` / `value()`）与 `Entry.metadata()`；
> `where`（泛型约束，Phase 7 实现、Phase 8 精确化）与注解器（`#fun` 生成 `Code`，Phase 6）均已落地。
> 本章所有 `aura` 代码块均由 `aurac` 实测编译（验证方法见 [§17.9](#179-本章示例的验证方法)）。

## 17.1 `#` 的三种用法

| 写法 | 作用 | 现状 |
| :--- | :--- | :--- |
| `#const 名字 = 表达式` | 定义一个**编译期常量**，引用处直接替换 | ✅ 可用 |
| `#(表达式)` / `#{ 语句... }` | 在编译期**算出一个值**，用它替换代码 | ✅ 可用 |
| `#fun` / `#type` / `#名字{...}` | 编译期函数、编译期类型、给声明**挂元数据** | 🟢 `#fun` 可调用（含注解器，Phase 6）；`#type` 登记 + 字段校验、挂载与 `#where` 五界校验（Phase 4/5a/5c）；运行期 `reflect`（5b 起，Phase 8 补齐 `Any` / enum 变体表 / `Entry.metadata()`） |

一句话：`#` 让「编译时就确定的东西」写起来像普通代码，而不是靠字符串拼接或外部生成器。

## 17.2 `#const`：编译期常量

### 17.2.1 基本写法

```aura
#const N = 3

fun main(io: Io) throws {
    io.println(str(#N + 1))      // 4
}
```

- 声明写在**顶层或函数体内**（`#type` / `#fun` 只能写在顶层，见 §17.4）。
- 引用时**必须带 `#`**：`#N` 才是这个常量，`N` 是普通标识符。
- **不能写类型标注**：`#const N: int = 3` 会报
  `'#' const cannot have a type annotation (got ":")`。
- **不能重新赋值**（常量就是常量）。

`#(...)` 里写普通名字不会去找 `#const`：

```aura
#const c = 1

fun main(io: Io) throws {
    let x = #(c)                 // 错误：undefined name 'c'
}
```

### 17.2.2 展开是 AST 替换，不是文本替换

```aura
#const N = 3 + 4
#const A = #N * 2

fun main(io: Io) throws {
    io.println(str(#A))          // 14，即 (3 + 4) * 2
}
```

这一点和 C 的 `#define` 不同：Aura 替换的是**语法树节点**，`#N` 天生是一整棵表达式子树，
所以没有「少写括号就算错」的宏陷阱。

> **规范偏差（v0.4.2 修订）**：规范 §8.6.2 的「无括号插入（照搬 C 规则）」按**文本展开**描述（那会把 `#N * 2` 展开成 `3 + 4 * 2` = 11）；实现是 **AST 替换**（`(3 + 4) * 2` = 14）。**以本节的 AST 语义为准**，规范 §8.6.2 的文本展开说法作废。

### 17.2.3 作用域与顺序

**模块级 `#const` 对整个文件可见，与定义顺序无关。**

```aura
#const c = #d        // d 还没出现，但模块级名字整文件可见
#const d = 5

fun main(io: Io) throws {
    io.println(str(#c))          // 5
}
```

**块内 `#const` 按位置生效：只能看到前面定义过的。**

```aura
fun main(io: Io) throws {
    let v = #x                   // 错误：'#const' reference '#x' is not defined
    #const x = 1
}
```

**块内定义会遮蔽同名的外层常量：**

```aura
#const d = 23

fun f() -> int {
    #const d = 5                 // 只在 f 体内生效
    return #d                    // 5
}

fun main(io: Io) throws {
    io.println(str(f()))         // 5
}
```

**同一个作用域里不能定义两次：**

```aura
#const x = 1
#const x = 2                     // 错误：duplicate '#const' 'x' in the same scope
```

### 17.2.4 跨模块：`pub #const`

```aura
// ---- 文件 config.aura ----
pub #const LIMIT = 10
```

```aura
// ---- 文件 main.aura ----
import "config.aura"

fun main(io: Io) throws {
    io.println(str(#LIMIT))      // 10
}
```

不写 `pub` 的 `#const` 只在定义它的模块内可见，别的模块引用会报
`'#const' reference '#X' is not defined`。

### 17.2.5 规则速查

| 规则 | 说明 |
| :--- | :--- |
| 声明形式 | `#const 名字 = 表达式`（唯一形式） |
| 类型标注 | ❌ 禁止 |
| 重新赋值 | ❌ 禁止 |
| 同作用域重复 | ❌ 报错 |
| 自引用 / 互相引用 | ❌ 报错（`recursive '#const'`，不会死循环） |
| 引用写法 | 必须写 `#名字` |
| 展开语义 | AST 替换（天然按表达式分组） |
| 模块级可见性 | 整文件可见，顺序无关 |
| 块级可见性 | 按位置，前向不可见，可遮蔽外层 |
| 跨模块 | 需要 `pub` |

## 17.3 编译期求值：`#(表达式)` 与 `#{ ... }`

### 17.3.1 两种形态

`#(表达式)` 是语法糖，等价于 `#{ return 表达式 }`；`#{ ... }` 是完整语句块，**必须显式 `return`**。

```aura
fun main(io: Io) throws {
    let x = #(1 + 2)
    io.println(str(x))           // 3
}
```

```aura
fun main(io: Io) throws {
    let v = #{
        let i = 0
        let sum = 0
        while i < 5 { sum = sum + i; i = i + 1 }
        return sum
    }
    io.println(str(v))           // 10
}
```

```aura
fun main(io: Io) throws {
    let v = #{ let x = 1 }       // 错误：compile-time block must return a value
}
```

条件分支也支持（`if/else`、三元运算符）：

```aura
fun main(io: Io) throws {
    let v = #{
        let n = 7
        return n % 2 == 0 ? "even" : "odd"
    }
    io.println(v)                // odd
}
```

### 17.3.2 能算出什么（值域）

以下值都能在编译期构造、参与运算并写回代码：

| 类别 | 示例 | 实测结果 |
| :--- | :--- | :--- |
| 整数 | `#(1 + 2)` | `3` |
| 浮点 | `#(7.0 / 2.0)` | `3.5` |
| 布尔 | `#(true and false)` | `false` |
| 字符串 | `#("a" + "b")` | `"ab"` |
| 字符串方法 | `#("hello".len())` | `5` |
| 列表 | `#([1, 2, 3])` | 列表字面量 |
| 列表索引 | `#([10, 20, 30][1])` | `20` |
| record | `Point { x = 3, y = 4 }` | 可读字段、调方法 |
| Optional | `let a: Optional<int> = #(some(3))` | 需**显式类型标注** |

#### `==` 与 `===`

编译期 `==` 与运行期语义一致；需要**结构相等**时用 `===`（仅编译期）：

| 类型 | `==`（编译期） | `===`（仅编译期） |
| :--- | :--- | :--- |
| int / float / bool / string / None | 值比较 | 值比较 |
| list / Optional | **身份**（同一次构造 / 同一绑定） | **结构** |
| record | 内容比较（与 `Comparable.equal` 一致） | **结构** |
| enum | 变体比较 | 变体比较 |

```aura
fun main(io: Io) throws {
    let same = #{ let a = [1, 2]; return a == a }                    // true（同一绑定）
    let diff = #{ let a = [1, 2]; let b = [1, 2]; return a == b }     // false（不同对象）
    let st   = #([1, 2] === [1, 2])                                   // true（结构相等）
    io.println(str(same))
    io.println(str(diff))
    io.println(str(st))
}
```

- `===` **只能出现在编译期**；写在运行期代码里会报 `'===' is compile-time only`。
- 没有 `!==`，请写 `not (a === b)`。

> ⚠️ **已知限制（2026-11-14）**：
> - **Optional 无标注**：`let a = #(none())` 会报 list 专用提示；请显式写 `let a: Optional<int> = #(none())`（bug-123）。
> - **union 值**：编译期只支持「标注 + payload 回写」，不构造联合标签、不承诺 `==` / `===`（bug-124，已收窄）。

record 与方法在编译期的用法（`Point.sum()` 直接被算出来）：

```aura
type Point = { x: int, y: int }

fun (self Point) sum() -> int { return self.x + self.y }

fun main(io: Io) throws {
    let p = #{ return Point { x = 3, y = 4 } }
    io.println(str(p.sum()))     // 7
}
```

### 17.3.3 不能做什么（当前阶段）

| 场景 | 错误文案 |
| :--- | :--- |
| 读运行期变量 | `cannot access runtime variable 'n' in compile-time block` |
| 调用 `Io` | `'io' is forbidden in compile-time evaluation` |
| `try` / `throw` | `exceptions are not supported in Phase 3 compile-time evaluation` |
| `loop` / `match` | `match/loop are not supported in Phase 3 compile-time evaluation` |
| 整数溢出 | `integer overflow` |
| 迭代次数过多 | `compile-time step limit exceeded` |

```aura
fun main(io: Io) throws {
    let n = 3
    let v = #(n + 1)             // 错误：cannot access runtime variable 'n'
}
```

```aura
fun main(io: Io) throws {
    let x = #(io.println("hi"))  // 错误：'io' is forbidden in compile-time evaluation
}
```

```aura
fun main(io: Io) throws {
    let v = #(9223372036854775807 + 1)   // 错误：integer overflow
}
```

当前默认上限：**100 万步**、**64 MiB** 编译期内存、**256 层**编译期调用深度。

> ✅ **实测（2026-11-14，bug-120 修复后）**：任意形态（含每层 record + list + 字符串的重栈帧形态）在 210 层可正常执行；到 256 层报 `compile-time call depth exceeded`，**不再栈溢出崩溃**。写编译期递归时按 256 层的上限设计即可。
超过步数上限的典型形态是编译期死循环：

```aura
fun main(io: Io) throws {
    let v = #{ let i = 0; while true { i = i + 1 } return i }   // 错误：compile-time step limit exceeded
}
```

### 17.3.4 在编译期调用函数

普通函数可以放进 `#(...)` 求值（编译器会做「这个函数体是否可编译期执行」的检查）：

```aura
fun twice(x: int) -> int { return x * 2 }

fun main(io: Io) throws {
    io.println(str(#twice(21)))  // 42
}
```

递归在编译期同样可用：

```aura
#fun fact(n: int) -> int {
    if n <= 1 { return 1 }
    return n * #fact(n - 1)
}

fun main(io: Io) throws {
    io.println(str(#fact(5)))    // 120
}
```

### 17.3.5 主动报错：`#compile_error`

`#compile_error("信息")` 在编译期直接失败，用来拦下不合法的编译期输入。
它**只接受 1 个字符串实参**：

```aura
fun main(io: Io) throws {
    let x = #compile_error("boom")   // 错误：boom（编译期直接失败）
}
```

- `#compile_error()` 或 `#compile_error("a", "b")` ⇒ `'#compile_error' expects exactly 1 string argument`
- `#compile_error(42)` ⇒ `'#compile_error' argument must be a string`

### 17.3.6 跨模块限定名：`#mod.f(...)` 与 `#mod.T{...}`

编译期调用、元数据构造与类型实参支持模块限定名。`base` 必须是当前模块**直接** `import` 的用户模块别名，或非别名 import 的模块名（`import` 可以写在文件后面；import 不透传）：

```aura
import "lib.aura" as lib

fun main() {
    let a = #lib.double(21)             // 调用 lib 的 pub #fun double
    let b = #lib.T{ x = 1 }             // 构造 lib 的 pub #type T
    let id = #(#reflect.type(#lib.T).id())   // 类型视图：lib.T
}
```

- 形状分派（不写「同名歧义」诊断）：
  - `#base.member(...)`（调用形状）⇒ `base` 模块导出的 `#fun`；缺失报 `module 'x' has no exported compile-time function 'member'`；
  - `#base.member{...}` / `#base.member<T>{...}`（构造形状）⇒ `base` 模块导出的 `#type`；缺失/非 `#type` 明确报错；
  - `#reflect.type(#base.member)`（类型位置）⇒ `base` 模块导出的类型；
  - **裸** `#base.member`（后面不是 `(` / `{` / `<`）仍是旧的 `#const` 展开/字段访问；`#mod.CONST` 不支持；
- **内建 `#reflect` 优先**：即使用户 `import ... as reflect`，`#reflect.type(...)` 等仍解析到内建编译期绑定（该用户模块的限定访问改用别的别名或非别名 import 的模块名）。

## 17.4 `#fun`：编译期函数

`#fun` 定义一个**只在编译期被调用**的函数：它不会进入生成的程序，只在求值时执行。

```aura
#fun add(a: int, b: int) -> int { return a + b }

fun main(io: Io) throws {
    io.println(str(#add(1, 2)))  // 3
}
```

规则：

| 规则 | 说明 |
| :--- | :--- |
| 声明位置 | 只能**顶层**（写在函数体内会报 `'#type'/'#fun'/'#const' can only be used as declarations`） |
| 调用方式 | 只能写成 `#名字(...)` |
| 作为值 | ❌ 不能 `let f = #add`（会报 `'#const' reference '#add' is not defined`） |
| 跨模块 | 需要 `pub #fun` |
| 泛型 | `#fun id<T>(x: T) -> T`，调用时 `<...>` 可写可不写 |
| 普通函数 | 也能被 `#名字(...)` 调用（即 §17.3.4 的写法） |

泛型 `#fun`，声明与调用两侧都可以省略或显式写 `<...>`：

```aura
#fun id<T>(x: T) -> T { return x }

fun main(io: Io) throws {
    io.println(str(#id(42)))      // 42：由实参推断
    io.println(str(#id<int>(7)))  // 7：显式给出类型实参
}
```

`#` 接收者方法只声明、保留给后续阶段（编译期方法语义属 Phase 4/6）：

```aura
fun (self #Command) describe() -> string { return "cmd" }

fun main(io: Io) throws {
    io.println("ok")             // 语法可用，语义待后续阶段
}
```

## 17.5 引述 `Aura{ ... }`：把代码当数据

`Aura{ ... }` 记录一段代码的**语法树**，本身不执行。配合 `#const` 可以把一段代码存成常量，
再在需要的地方展开（`#名字` 单独一行）。

### 17.5.1 语句位展开

```aura
#const Q = Aura{ let y = 41 }

fun main(io: Io) throws {
    #Q
    io.println(str(y + 1))       // 42
}
```

### 17.5.2 声明位展开

```aura
#const D = Aura{ fun g() -> int { return 5 } }

#D

fun main(io: Io) throws {
    io.println(str(g()))         // 5
}
```

### 17.5.3 引述在定义处捕获

引述里的 `#const` 引用按**定义引述的位置**解析，而不是展开位置：

```aura
#const N = 1
#const Q = Aura{ let y = #N }

fun f() -> int {
    #const N = 2                 // 局部同名常量不影响引述内容
    #Q
    return y
}

fun main(io: Io) throws {
    io.println(str(f()))         // 1
}
```

### 17.5.4 限制

- 引述体里**不能写 `#const`**（报 `'#const' is not allowed inside 'Aura{...}'`）。
- 引述体里的 `import` 不会触发加载（只当作语法树数据）。
- 引述**不能当表达式值**用：

```aura
fun main(io: Io) throws {
    let code = Aura { 1 + 2 }    // 错误：compile-time expressions are not supported yet
}
```

## 17.6 `#type` 与元数据挂载（Phase 4 已实现）

> ✅ **Phase 4/5a 已落地**：`#type` 会登记（含 `pub` 可见性）、`#where` 做**五界校验**（`throws` / `impl I` / `Self impl I` / `{...}` 集合）、挂载的字段值按声明类型校验；
> Phase 5b 起，`import reflect` + `reflect.collect("注解名")` 可在**运行期**读出挂载**条目**（`Entry.name()` / `Entry.kind()`）；挂载字段经 `Entry.metadata()` 读（`[Field]`：字段名 + `type()` 恒为 `string`，Phase 8 补齐）——字段**值**暂无运行期读取面（原值文本只在编译期可读）。挂载本身**不改变**被挂载声明的行为（元数据只被 `reflect` 消费）。**特例**：内置元数据 `Io`（声明于 `builtins/io.aurai`，`#where { fun, method }`，字段 `sync: bool = false`）被编译器按函数消费——`#Io{ sync = true }` 只让该 `fun`/`method` 内的 `io.*` 视为非挂起并发射同步版本（函数级，其他函数不受影响；`#Io{}` / `sync = false` 不改变行为）。`Io` 元数据类型来自内置 `io` 模块，使用 `#Io{...}` 需直接 `import io`。

### 17.6.1 声明一个元数据类型

```aura
#type Event #where { fun, method } = { event: string = "none" }
```

- `#where { ... }` 里的目标表示「这个元数据可以挂在哪些声明上」（`fun` / `method` / `type` 等）。
- 字段可以带默认值（`priority: int = 0`）。
- 也支持泛型与 `where` 约束：

```aura
#type Container<T> where { T impl Comparable } = { value: T }
```

（`where` 是 AND 语义、约束类型参数；`#where` 是 OR 语义、约束挂载点——两者不同。）

### 17.6.2 挂载

元数据构造写在声明**前面**，紧挨着的那条声明就是被挂载的对象：

```aura
#type Tag = { name: string }

#Tag{ name = "p" }
type P = { x: int }

fun main(io: Io) throws {
    io.println("ok")             // 挂载已登记（Phase 4；字段值按声明类型校验）
}
```

多条挂载可以叠在一起：

```aura
#type A = { x: int = 0 }
#type B = { y: int = 0 }

#A{ x = 1 } #B{ y = 2 }
fun handler() { }

fun main(io: Io) throws {
    io.println("ok")
}
```

### 17.6.3 泛型约束 `where`（函数）

`where` 写成函数签名后面的约束子句，**Phase 7 已实现检查**、**Phase 8 起接口泛型实参为精确比较**：`impl I` / `by #f` / 多界包 `{ ... }` 在**实例化时**逐项求值（调用点的形参位、`Grid<T>` 实例化、`Box<T>` 接口实例化），只有 `Self` 是例外——它在**声明期**按方法的 receiver 类型校验：

```aura
interface Tickable { tick() -> int }

fun pick<T>(x: T) -> T where { T impl Tickable } { return x }

fun main(io: Io) throws {
    io.println("ok")
}
```

- 界有三种：`impl I`（接口名）、`by #f`（编译期谓词，收 `#reflect.Type`，见 §17.6.6）、多界包 `{ impl I, by #f }`（包内 AND；顶层逗号同样是 AND）；
- `where { T }`（只有目标、没有界）**合法**：只声明「`T` 属于本声明」，不加任何约束；
- 契约只保证「界被满足」，**不**保证函数体里调用到的接口方法一定可解析（body 里不调用也合法）。

#### 使用限制（Phase 7 实测）

| 限制 | 说明 |
| :-- | :-- |
| **union 签名分支不检查** | callable 持有多份签名（union 返回）时走 `CallInfer.cpp` 的 union 分支，该分支没有 `genericMap` ⇒ 这些签名上的 `where` 不求值。 |
| **泛型转发维持既有诊断** | `T` 转发给未绑定的 `U` 时仍报 `cannot infer type parameter(s)`；`where` 不另做检查、也不兜底。 |
| **跨模块泛型 `type` 的 `where` 已检查（Phase 8）** | `ModuleSummary::TypeFact::where` / `typeParams` 经导入投影带回 `Symbol::where` ⇒ 导入方的 `lib.Grid<Q>` 实例化点照常校验（此前只在定义模块内校验）。 |
| **`#type` 只做结构校验** | `#type` / `#fun` 的 `where` 只走目标名 / 接口名 / 位置校验，**不做**实例化点求值。 |
| **接口泛型实参已精确比较（Phase 8）** | `implHas` 逐项 `resolveType` + `equals`：`impl Iterator<int>` 与 `Iterator<string>` **不再等价**；同实参照常通过。调用方给不出实参（`impl Iterator` 裸界）时同名接口**唯一**实现才命中，多份不猜（宁可报错）。 |
| **内置标量走内置表（规范级豁免）** | **规范**：`int` / `float` / `bool` → `Comparable`；`string` → `Comparable` + `Stringer`（与 `MetaMountChecker.cpp` 的 `builtinImpl` 逐字对应）；这是**内置豁免**，不是隐式 `impl`。**为什么**：标量不是用户声明，无法写 `fun (self int impl Comparable<int>)`，若不给豁免则所有标量比较都会在 `where { T impl Comparable }` 下报错。**用户 record 仍需显式 `impl`**，否则报 `does not implement`（`MetaMountChecker.cpp` 的 `builtinImpl`，Phase 8 未改）。 |
| **`Callable` 标注形态下 `where` 已可达（Phase 8）** | `let m: Callable = <泛型闭包>` 的 origins **不再**因未绑定泛型被擦除（`callableOriginsFromType` 保留 origins）⇒ 调用点照常求值 `where`；擦除只发生在生成 C++ 包装一侧（`ExprClosure`）。 |
| **跨模块 impl 关系已导出（Phase 8）** | `ModuleSummary::impls`（`ImplFact{record, iface}`，`SymbolKey` 身份）经 `CrossModuleContext` 在导入方可见⇒ 拿另一模块的 `lib::User` 当 `impl Cmp` 的正例不再误报。 |
| **泛型侧 `#reflect.Type` 只有三个字段** | `name` / `kind` / `id`——**不含** `params`（与挂载侧 `#reflect.Target` 的 `name`/`kind`/`params` 不同）；`kind` 对内置标量恒为 `"prim"`，`id` 对内置标量为 `0`。 |
| **跨模块 `by #f` 的谓词必须 `pub`** | `DeclIndex::fun` 跨模块只返回 `pub` 条目 ⇒ 非 `pub` 的 `#fun` 会报 `unknown compile-time function '#f'`。 |

### 17.6.4 阶段表

| 设施 | 语法 | 语义 |
| :--- | :---: | :--- |
| `#const` | ✅ | ✅ 展开可用 |
| `#(expr)` / `#{...}` | ✅ | ✅ 求值可用 |
| `#fun` / `#f(...)` | ✅ | ✅ 调用可用 |
| `Aura{...}` + `#Q` 拼接 | ✅ | ✅ 语句位 / 声明位可展开 |
| `#type` | ✅ | ✅ 登记（Phase 4）+ 只发射 `pub` 的 `#type`（P5-D22） |
| `#where` | ✅ | ✅ 五界校验（Phase 5a）；泛型目标 `T/U` 暂报诊断 |
| 挂载 `#Name{...}` | ✅ | ✅ 挂载表 + 字段类型校验（Phase 4）；运行期 `collect` 可读（5b 起；挂载字段见 `Entry.metadata()`，Phase 8） |
| `where`（泛型约束） | ✅ | ✅ Phase 7：实例化时检查 `impl I` / `by #f` / 多界包；`Self` 在声明期检查；Phase 8：接口泛型实参精确比较 + 跨模块 `type`/`impl` 随导出表带回 |
| `#reflect`（编译期 `type`/`type_of`/`type_equal`/`collect`） | ✅ | ✅ Phase 4b + 5a |
| 运行期 `reflect` 库（`collect`/`type`/`type_equal`/`invoke`/`call`） | ✅ | 🟢 5b 起；Phase 8：`Any` 四类（`I64`/`F64`/`Ptr`/`Nonev`）、`[Any]` 使用点装箱、`invoke`/`call` 实参放开四类 |
| `#where` 的 `by #f`（挂载侧谓词） | ✅ | ✅ Phase 5c：挂载时调用 `#fun`（收 `#reflect.Target`）；失败给一条带原因诊断 |
| 注解器（`#fun` 返回 `Code`） | ✅ | ✅ Phase 6：`#Logged(tag = "db")` + 目标声明，织入为「闭包字面量 + 立即调用」 |

### 17.6.5 运行期读取挂载：`reflect` 库（Phase 5b）

```aura
import reflect

#type Event = { name: string = "none" }

#Event{ name = "start" }
fun on_start() { }

fun main(io: Io) {
    for e in reflect.collect("Event") {
        io.println(e.name())        // on_start
    }
}
```

- 类型名**非限定**（`Type` / `Field` / `Method` / `Entry` / `Any` / `Config`），与 `Io` / `Path` 同风格；
- 类型可见性：**同模块优先 → 跨模块 `pub` → 多 `pub` 报歧义**（跨模块仅限直接 `import` 的模块，import 不透传；`#fun`/`#const` 同口径）；内置接口 `Stringer`/`Comparable`/`Iterator` 全局可见，`Io` 等内置 `io` 模块成员需直接 `import io`；
- `Any` 是运行期值（不是视图），Phase 8 起承载**四类**：`int` / `bool`（`I64`）、`float`（`F64`）、`string`（`Ptr` + `type == string`）、record / list 等 GC 指针（`Ptr`）；读取面 `as_int()` / `as_float()` / `as_string()` 按 kind 取值，**不做跨 kind 转换 —— 跨 kind 读取抛 `TypeError`**（不静默返回 `0` / 空串；record 指针在 Aura 侧暂只经 `type().kind()` / `type().name()` 判类）；
- **零成本**：不 `import reflect` 时不发射任何注解表（`kAnnotTable`）。

### 17.6.6 `#where` 的 `by #f` 谓词（Phase 5c）

```aura
#fun small_params(t: #reflect.Target) -> bool { return t.params.len() <= 3 }

#type API #where { method : by #small_params } = { }

#API{}
fun (self P) two(a: int, b: int) { }                     // 2 个参数 ⇒ 允许挂载

#API{}
fun (self P) four(a: int, b: int, c: int, d: int) { }    // 4 个参数 ⇒ 编译错误
```

- 谓词在**挂载时**调用，收 `#reflect.Target`、必须返回 `bool`；
- `Target`：`name`（fun=`f`；method=`P.m`）、`kind`（`fun`/`method`/`record`/`interface`）、`params: [ParamSpec]`（`name`/`type`/`has_default`）；
- 谓词里可用 `#reflect.target()`（当前挂载点）与 `#reflect.metadata()`；
  **`#reflect.metadata()` 返回一个列表 `[Metadata]`** —— 当前声明已挂的**全部**元数据（按挂载表序，**含当前注解自身**），
  元素为 `Metadata{annotator, config}`，`config.get("字段")` 取原值文本。
  一个声明可以叠挂多条元数据（见 §17.6.2），所以它**是列表、不是单值**；读取时**必须先取元素**：

  ```aura
  #fun has_tag(t: #reflect.Target) -> bool {
      for m in #reflect.metadata() {
          if m.annotator == "Tag" {
              if m.config.get("tag") == "ok" {
                  return true
              }
          }
      }
      return false
  }
  ```

  > ⚠️ 别假设「目标注解就是 `[0]`」：列表**含当前注解自身**，且表序不保证按书写顺序
  > （实测 `#Tag{...} #API{}` 挂在同一方法上时，`ms[0]` 是 `API` 自己、`Tag` 在 `ms[1]`）。
  > 按 `annotator` 遍历匹配才稳。
  >
  > ⚠️ 直接写 `#reflect.metadata().config`（或 `let ms = #reflect.metadata(); ms.config`）会报
  > `'#reflect.metadata()' returns a list [Metadata]; take an element first ...` ——
  > `metadata()` 返回的是**列表**，必须先取元素（`ms[i].config` / `for m in ms`）。
- 失败给**一条**带原因诊断：`metadata 'API' cannot be mounted here: 'by #small_params' predicate returned false`；
- `#reflect.target()`/`#reflect.metadata()` 只在谓词求值期间可用，其它位置报 `'#reflect.target' is only available during mount evaluation`；
- 泛型侧的 `by #f`（收 `#reflect.Type`）**✅ Phase 7 已实现**：谓词在**实例化点**调用，返回值视为该界的判定；失败报 `constraint 'by #f' returned false for 'Y'`（`Y` 是实参类型名）。

### 17.6.7 注解器与 Code 生产者（Phase 6）

> 状态：**已实现（2026-12-01）**——P6-A（`Aura{...}` 引述）／P6-B（注解器织入）／P6-C（端到端）全批落地，全量单测 **1820/1820**。

`#fun ... -> Code`（返回引述产物的编译期函数）按**签名**分成两类，合法位置完全不同：

| 形态 | 签名特征 | 身份 | 合法位置 |
| :-- | :-- | :-- | :-- |
| **注解器** | 有 `target: #reflect.Target` 形参，且必须是**最后一个** | 注解器 | 声明前缀位：`#Logged(tag = "db")` + 声明 |
| **Code 生产者** | **没有** `target` 形参 | 普通 `Code` 值 | 语句位注入 / `#const` 绑定 / 编译期表达式位 |

**规则**：把没有 `target` 形参的 `#fun -> Code` 写在声明前缀位（`#make(1)` + 声明）会报

```
'#make' is not an annotator (missing a 'target: #reflect.Target' parameter)
```

**为什么这样分**：注解器要「改写某个目标声明」，必须有目标句柄（`target`）；Code 生产者只产出代码块，供 `#const` 绑定或语句位展开，不需要目标——它**不能**当注解器用。

```aura
// 注解器：有 target
#fun Logged(tag: string, target: #reflect.Target) -> Code {
    return Aura { log_enter(tag); let r = target.func(); log_exit(tag); return r }
}
#Logged(tag = "db")
fun query(sql: string) -> Row { return db.exec(sql) }

// Code 生产者：没有 target
#fun make_log() -> Code { return Aura { println("hello") } }
#const hello = #make_log()
fun greet() {
    #hello          // 语句位注入：把 make_log 产出的 Code 展开
}
```

> 注解器**必须**声明 `target`，且 `target` 之后的形参不允许存在（编译器在实参表末尾自动追加 Target）。

#### 使用限制（Phase 6 实测）

| 限制 | 说明 |
| :-- | :-- |
| **注解器前缀必须带括号** | 写 `#Logged(tag = "db")`，**不能**写裸 `#Logged`——裸名会被当成 `#const` 引用并报 `'#const' reference '#Logged' is not defined`。零参也要写 `#Noop()`。 |
| **织入是替换，不是包裹** | 目标函数体被注解器返回的 `Code` **整体替换**；想保留原体就显式调用 `target.func()`。 |
| **`target.func()` 的实参是「形参当前值」** | 产物是「闭包字面量 + 立即调用」，闭包**带原函数形参**（按形参名传实参），不靠捕获 ⇒ **实参在调用点实时读取**：目标函数体内若重新赋值了形参，`target.func()` 看到的是**新值**，不是进入函数时的快照。这是 2026-12-03 采纳的语义（与规范 §7.4「已绑定实参」的字面措辞不同，**以本表为准**；`../plan/done/question.txt` 原稿不回改）。 |
| **`target` 被同名局部变量遮蔽时不展开** | 若目标函数体内存在同名的 `target` 变量，`target.func()` **不展开**（走兜底递归、保留原调用）；判据是 `shadowed(targetParam_)`，与「实参被遮蔽」无关。 |
| **目标形参避免 `Io` 等具体外部类型** | 织入会生成闭包，而「闭包形参 = `Io`」目前会触发 CodeGen 内部错误（见 `issues/bugs/bug-125`）。`int` / `string` 形参正常。 |
| **注解器不支持默认参数** | 缺任何业务形参都报 `missing annotator argument 'x'`；实参必须全部命名（`tag = value`）。 |
| **不支持嵌套注解器** | 注解器产物里再出现注解器前缀会命中防御检查（Phase 6 不展开）。 |

## 17.7 诊断速查

| 你看到的文案 | 含义 / 处理 |
| :--- | :--- |
| `'#const' reference '#x' is not defined` | 引用未定义，或跨模块没写 `pub`，或块内前向引用 |
| `duplicate '#const' 'x' in the same scope` | 同一作用域重复定义 |
| `recursive '#const'` | `#const` 自引用 / 互相引用 |
| `'#' const cannot have a type annotation` | 去掉 `#const` 的类型标注 |
| `cannot access runtime variable 'n'` | 编译期代码里读了运行期变量 |
| `'io' is forbidden in compile-time evaluation` | 编译期不能做 IO |
| `exceptions are not supported ...` | 编译期不能用 `try` / `throw` |
| `match/loop are not supported ...` | 编译期暂不支持 `loop` / `match`（改用 `while` / `if`） |
| `compile-time block must return a value` | `#{...}` 少了 `return` |
| `integer overflow` | 编译期整数运算溢出 |
| `compile-time step limit exceeded` | 编译期执行步数超限 |
| `compile-time call depth exceeded` | 编译期递归/调用层数超过 256 |
| `'===' is compile-time only` | `===` 只允许出现在编译期（`#(...)` / `#{...}` / `#fun` 体） |
| `'#compile_error' expects exactly 1 string argument` | `#compile_error` 实参个数不对 |
| `quote cannot be used in expression position` | 引述绑定被当表达式值用了 |
| `'#const' is not allowed inside 'Aura{...}'` | 引述体内出现 `#const` |
| `'#type'/'#fun'/'#const' can only be used as declarations` | `#fun` / `#type` 写在了函数体内 |
| `'by #f' predicate returned false` | `#where` 的 `by #f` 谓词返回 false（检查 `Target` 的 `name`/`params` 等） |
| `'by #f' predicate must return bool` | 谓词返回值不是 `bool` |
| `'#reflect.target' is only available during mount evaluation` | 在挂载谓词之外用了 `#reflect.target()`（`#reflect.metadata()` 同理） |
| `'#make' is not an annotator (missing a 'target: #reflect.Target' parameter)` | 声明前缀位用了**无 `target` 形参**的 `#fun -> Code`（Phase 6，见 §17.6.7）——给它加 `target`，或改走 `#const` / 语句位 |
| `annotator arguments must be named ('tag = value')` | 注解器实参用了位置形式（Phase 6） |
| `'target' is injected by the compiler; do not pass it` | 手动传了 `target`（Phase 6） |
| `annotator 'x' must declare 'target' as its last parameter` | `target` 不在形参表末尾（Phase 6） |
| `annotator 'x' must return 'Code'` | 注解器返回类型不是 `Code`（Phase 6） |
| `missing annotator argument 'x'` | 漏传业务形参（注解器不支持默认参数，Phase 6） |
| `code injection is not allowed inside a '#fun' body` | `#c` 语句位注入写在了 `#fun` 体内（Phase 6） |
| `code injection is not allowed inside 'Aura{...}'` | `Aura{}` 引述体内出现语句位 `#c`（Phase 6） |
| `'target' may only be used as 'target.func()' in a quote` | 引述里把 `target` 当值用（`target.name` / `target.func(1)` / `#reflect.target()`） |
| `value of type 'X' cannot be quoted into a Code` | 引述里引用了不可引述的值（record / list 等），只能引 `int`/`float`/`bool`/`string`/`None` |
| `'X' is not a type parameter of this declaration` | `where` 的目标不是本声明引入的类型参数（Phase 7）——检查 `<T>` 引入点；方法里想约束 receiver 请写 `Self` |
| `unknown interface 'X' in 'where'` | 界里的接口名不存在（`impl` / `Self impl` 后面，Phase 7）——查拼写，以及该接口是否在本模块声明 |
| `'Self' is only allowed in method 'where' clauses` | 在 `fun` / `type` / `#fun` / `#type` 上写了 `where { Self ... }`——`Self` 只属于方法（Phase 7） |
| `generic receiver is not supported in 'where { Self ... }' (Phase 7)` | 泛型 receiver 的方法（`fun (self Stack<T>) ...`）用了 `Self` 界——改用具体 receiver 类型，或去掉这一条 |
| `'X' does not implement 'Y' (required by 'where { T ... }')` | 实例化点的实参 `X` 未实现界 `Y`——给 `X` 显式写 `impl Y`，或换一个满足约束的实参；`Self` 的**声明期**版本是同一句式但**不带** `(required by ...)` 后缀 |
| `unknown compile-time function '#X'` | `by #X` 找不到该 `#fun`（Phase 7）——同模块优先；跨模块必须 `pub`，多 `pub` 同名也视为歧义 |
| `constraint 'by #X' returned false for 'Y'` | `by #X` 谓词对实参 `Y` 返回 `false`（Phase 7，见 §17.6.3） |
| `metadata '<X>' cannot be mounted on '<target>' (its '#where' restricts targets)` | `#type` 自身的 `#where` 不含该类目标（Phase 8 阶段 5）——改 `#where` 的目标集合，或换挂载点 |
| `annotator '<X>' cannot be applied to '<target>' (its '#where' restricts targets; annotators allow fun/method only)` | 注解器的 `#where` 不含该目标（Phase 8 阶段 5；注解器只允许 `fun` / `method`） |
| `annotators can be applied to 'fun'/'method' only (got 'type'); annotators replace the target function body, so 'type'/'interface' targets are not supported` | 注解器贴到 `type` / `interface` 上（Phase 8 阶段 5，D12 定案）——注解器要替换函数体，只有 `fun` / `method` 有体（Phase 6 的旧文案 `annotators are only supported on 'fun' in Phase 6` 已作废，代码里不再存在） |
| `annotators cannot be applied to a constructor` | 注解器贴到构造器上（Phase 8 阶段 5）——构造器没有可替换的普通函数体 |
| `metadata '<X>' cannot be mounted on a compile-time declaration ('#type' / '#fun'); mount it on a type/method/interface/fun` | `#type` / `#fun` 声明**自身**挂了元数据前缀（Phase 8 阶段 5）——构造前缀只能贴普通声明 |
| `annotating an interface is not supported (interfaces are not runtime metadata targets; '#where { interface }' selects annotators, it does not make interfaces mountable)` | 元数据挂到 `interface` 上（Phase 8 阶段 5）——interface 不进运行期类型表；`#where { interface }` 是**注解器筛选目标**，不代表 interface 可挂载 |
| `'target.func' is unavailable here` | `target.func()` 的目标没有可取到的函数体（Phase 8 阶段 5）——只对 `fun` / 有体的 `method` 展开 |
| `assignment type mismatch: cannot assign '<V>' to 'Any<T>'` | 已定型的 `Any<T>` 被赋别的类型（Phase 8 阶段 2，A3 编译期；如 `cannot assign 'string' to 'Any<int>'`） |
| `'Any' already holds '<old>', cannot store '<new>'` | 动态 `Any` 首次定型后换了 kind/type（Phase 8 阶段 2，A3 运行期；`any_store` 抛 `TypeError`，如 `'Any' already holds 'int', cannot store 'string'`） |

## 17.8 什么时候值得用编译期

- **常量与配置**：把魔数集中成 `#const`，引用处零运行期开销。
- **表驱动代码**：用 `#{}` + `while` 在编译期算出表，写回成普通字面量。
- **编译期校验**：`#compile_error("...")` 把非法配置直接挡在编译阶段。
- **代码展开**：`Aura{...}` 存一段代码，在多处 `#Q` 展开（当前限定语句位 / 声明位）。

不要用的地方：需要运行期输入、IO、异常路径的逻辑——编译期求值明确禁止这些。

## 17.9 本章示例的验证方法

本章每个 `aura` 代码块都按下面的方式实测过：把代码块存成 `.aura` 文件，
在项目根目录运行

```text
build\aurac.exe 例子.aura --cpp 例子.cpp -o 例子.exe
```

- 标注「错误：…」的块：编译必须**失败**，且诊断文案与注释一致；
- 其余块：编译必须**成功**（含 `fun main` 的块再运行一次核对注释里的输出值）。

---

**参考**：完整规范见 `issues/features/feature-21-compile-time-metadata-system.md`（附录 A 为 v0.4.1 手稿）。

# 第二轮挖掘报告：`#` 编译期特性 + EventLoop Linux 版

日期：2026-12-12　编译器：`/workspace/fc2/code/build-rel/aurac`（本轮重新构建 runtime）
所有编译/运行均带 `timeout`，无卡死。

---

## 一、EventLoop 的 Linux 版（已实现并验证）

### 1. 原缺口

- [task.cpp:82-93](../../fc2/code/runtime/task.cpp)（改前）：非 Windows 时 `ready_` 为空就直接 `break`。
  `io.readln()` 这类「后台线程稍后 `schedule`」的异步点会被提前判定结束，
  主协程仍挂起 ⇒ 静默 `exit(0)`（bug-144 的非 Windows 分支）。
- `pending_count_` 只有 Windows 的 `read_file` 在用，Linux 的 `readln` 没有登记。

### 2. 实现

| 文件 | 改动 |
|---|---|
| [event_loop.h](../../fc2/code/runtime/event_loop.h) | 增加 `std::condition_variable ready_cv_`；新增 `bool waitForWork()`；注释改为跨平台描述 |
| [task.cpp](../../fc2/code/runtime/task.cpp) | `schedule()` 入队后 `notify_one()`；主循环第 3 步改为 `if (!waitForWork()) break;`；实现 Linux 分支 |
| [io.cpp](../../fc2/code/runtime/builtin/io.cpp) | `FutureAwaiter::await_suspend` 里 `incPending()`；线程内 `schedule()` 之后 `decPending()`；线程构造失败回滚 |

`waitForWork()` 语义（Linux）：

| 状态 | 行为 |
|---|---|
| 就绪队列非空 | 立即返回 `true`（进入下一轮 `processReady`） |
| `pending_count_ > 0`（有在途异步） | `wait_for(10ms)` 阻塞等待 `schedule()` 唤醒；每 10ms 回主循环执行一次 `gc.safepoint()` |
| `pending_count_ == 0` | 20ms 宽限（容忍“已启动、尚未登记/入队”的生产者），仍无就绪 ⇒ 返回 `false` |
| 返回 `false` | `run()` 落到既有 bug-144 兜底：`!handle.done()` ⇒ stderr 诊断 + `exit(1)` |

Windows 分支不变：`processIocp()` + 固定返回 `true`。

### 3. 验证

```text
# 交互输入
$ printf 'hello\n' | readln.gen.exe
reading
got=hello                       (rc=0)

# 延迟 2s 才给输入：事件循环正确等待，不提前退出
elapsed_ms=2003

# stdin EOF：正常报错退出（不是静默 exit(0)）
$ readln.gen.exe < /dev/null
reading
Unhandled error: [io_error] failed to read from stdin   (rc=1)
```

回归：

- `inventory_demo/probes`（channel 背压 + sync + 递归等）：全部通过；
- `inventory_demo/single.gen.exe`：输出与上一轮逐行一致（`tax=5343` / `total=67700` / `chan total=67700` / `iface tax=8801`）。

### 4. 已知边界（有意保留）

- Linux 的**文件 I/O 仍是阻塞回退**（`ifstream`），没有 io_uring/epoll 真异步。若要异步，
  后续可加“工作线程 + `incPending/decPending`”，事件循环无需再改。
- `pending_count_` 目前只有 `readln` 登记；未来新增异步源时必须成对调用 inc/dec，
  否则会退化成 20ms 宽限后的死锁判定。

---

## 二、`#` 编译期特性：正向矩阵

全部通过（输出与文档一致）：

| 组 | 覆盖点 | 结果 |
|---|---|---|
| `core.aura` | AST 替换（14）、模块级前向引用、块级遮蔽、引述定义处捕获（23）、`#(...)`/`#{...}`、三元、字符串 `.len()`、列表索引、`==`/`===`、编译期 record + 方法、`Optional` 标注、`#fun` 递归/默认参/调用普通函数/泛型显式实参、`Aura{}` 语句位/声明位、`where { T impl I }` | ✅ |
| `reflect.aura` | `#type`、挂载、`reflect.collect`、`by #f` 谓词 | ✅ |
| `annotate.aura` | 注解器织入（替换 + `target.func()`）、Code 生产者 + `#const` 注入 | ✅ |
| `cross_*.aura` | `pub #const` / `pub #fun` 跨模块 | ✅ |
| edge 批次 | `#const` 用于 record 字段/默认参/下标/if/while/spawn/channel 容量、compile-time `for`、`#fun` 默认参与普通函数互调、3 层遮蔽、引述内 `return`/`break`、`#compile_error` 断言、跨模块 `reflect.collect`、注解器 0/2/3 参与方法、泛型 `#type` 推断挂载 | ✅ |

负向诊断 **18/18 通过**（`run_neg.sh`）：类型标注、前向引用、重复、自引用、读运行期变量、
`io` 禁用、整数溢出、`match`、`#compile_error`、`===` 仅编译期、引述表达式位、
引述内 `#const`、`#fun` 写进函数体、非注解器前缀、`Self` 位置、注解器位置实参、
步数上限、调用深度上限。

---

## 三、新发现的 bug

### BUG-A（`#`）引述展开绕过重复声明检查 → 生成坏 C++

三个最小复现，均无 Aura 诊断，直接失败在 g++：

```aura
// 1) 两个引述声明同名局部变量
#const QA = Aura{ let y = 1 }
#const QB = Aura{ let y = 2 }
fun two() -> int { #QA #QB return y }
// g++: redeclaration of 'int32_t y'

// 2) 引述与既有局部变量同名
#const QY = Aura{ let y = 1 }
fun collide() -> int { let y = 5 #QY return y }
// g++: redeclaration of 'int32_t y'

// 3) 声明位引述展开两次
#const D = Aura{ fun g() -> int { return 5 } }
#D
#D
// g++: redefinition of 'int32_t g()'
```

定位建议：`ExpandConst` 把引述语句/声明直接拼进 AST，未走 Sema 的同一作用域去重
（普通代码的 `duplicate let` / `duplicate fun` 是能报的）。展开后应补一次
「作用域声明注册」或复用 Sema 的 declared-name 检查；`#Q` 在 for 循环体内展开是合法的
（每轮新作用域），需要区分块级作用域。

文件：`/workspace/ct_probe/edge/{quote_dup,quote_scope,q1_quote_decl_dup}.aura`

### BUG-B（`#`）泛型 `#type` 的挂载前缀不接受显式类型实参

```aura
#type Container<T> where { T impl Comparable } = { value: T }
#Container<int>{ value = 5 }     // error: expected declaration (got "<")
```

去掉 `<int>`（`#Container{ value = 5 }`）可正常推断并挂载。文档 §17.6.1 只给了泛型
`#type` 的**声明**，没给挂载语法；当前实现等于「泛型元数据不能用显式实参」。
建议 parser 在元数据构造前缀位置接受 `typeArgs`，或文档明确写“只能由字段推断”。

文件：`/workspace/ct_probe/edge/{r1_generic_meta,r1b_generic_meta}.aura`

### BUG-C（`#`）`#reflect.metadata()` 的实际类型与文档不符

文档 §17.6.6：`#reflect.metadata()` 是 `Metadata{annotator, config}`、`config.get("字段")`。
实现（[Evaluator.cpp:1132-1144](../../fc2/code/src/CompileTime/Evaluator.cpp#L1132-L1144)）
返回的是**当前声明所有挂载的 List**，于是按文档写：

```aura
return #reflect.metadata().config.get("tag") == "ok"
// error: '#' member access requires a compile-time record
// （let m = #reflect.metadata() 后 m.config 则报 field access requires a record value）
```

正确用法（实测通过）：

```aura
let ms = #reflect.metadata()
return ms[0].config.get("tag") == "ok"     // ✅
return ms[0].annotator == "Tag"            // ✅
```

结论：语义可用，**文档与错误文案误导**。建议要么改文档为 List，要么在
`config` 直接挂在 List 上时给出 “metadata() 返回列表，请先取 [i]” 的定向提示。

文件：`/workspace/ct_probe/edge/{r2_meta_pred,r2b_meta_pred,r2g_meta_list,r2h_meta_annot}.aura`

### BUG-D（`#`，轻）元数据挂到 interface 被静默接受但不可见

```aura
#type Mark = { tag: string = "x" }
#Mark{}
interface BadI { m() -> int }
```

编译通过，但 `reflect.collect("Mark")` 返回 0 条。文档 §17.6.4 / §17.7 明确
“interface 不是运行期元数据目标”。当前既不报错也不生效，属静默 no-op，建议加诊断。

文件：`/workspace/ct_probe/edge/{p12_mount_iface,p12b_iface_collect}.aura`

### BUG-E（非 `#`）字符串字符级遍历生成坏 C++

文档 §8.2 明确 `for ch in "Aura"` 是字符级遍历，实际生成：

```cpp
for (auto ch : *aura_rt::intern_string("你好")) { ... }
// error: 'begin' was not declared in this scope
```

`GcString` 没有 `begin/end`，codegen 直接按容器展开。建议生成按 `length` + UTF-8 解码的
循环（与运行期字符串遍历语义一致），或生成 `for (auto ch : str.chars())`。

文件：`/workspace/ct_probe/edge/string_for.aura`

### BUG-F（非 `#`，高）builtin `...` 桥接方法跳过实参类型检查 → 生成坏 C++

所有以 `...` 声明的内置桥接方法（`builtins/*.aurai`）在 Sema 阶段**完全不校验实参类型**，
传错类型直接溜到 g++，报晦涩的 C++ 转换错误，而不是清晰的 Aura 诊断。

```aura
// 全部通过 Sema、全部在 g++ 失败：
io.println(5)            // invalid conversion from 'int' to 'GcString*'
io.println(true)         // cannot convert 'bool' to 'GcString*'
io.println(p)            // cannot convert 'P*' to 'GcString*'   (p: P record)
io.println(a + 1)        // a: Any = 5，同上
io.file_exists(5)        // cannot convert 'int' to 'const Path&'
io.write_file(5, 6)      // cannot convert 'int' to 'Path'
reflect.collect(5)       // invalid conversion from 'int' to 'GcString*'
```

对照：用户自定义函数的同类调用会被 Sema 正确拦下——

```aura
fun takes_str(s: string) { }
let a: Any = 5
takes_str(a)             // ✅ Aura 诊断：argument type mismatch: expected 'string', got 'Any<int>'
takes_str(a + 1)         // ✅ 同上
```

影响面：`io.println` 是 Aura 最高频函数，初学者漏写 `str()`、或把 `Any`/record
直接传给任何内置方法时，拿到的是 `invalid conversion from 'int' to 'aura_rt::GcString*'`
这类 C++ 报错，无法自查。根因应在内置方法调用的类型推断/校验路径（与普通 `fun`
走的 `CallInfer` 分支不同，`...` 体被当成 extern 直接下发 CodeGen）。

定位建议：检查 Sema 对 `...` 桥接声明的 callable 解析——普通 `fun` 的实参校验在
`CallInfer.cpp`，桥接方法应复用同一段实参类型比对，而不是跳过。

文件：`/workspace/ct_probe/edge2/{println_int,println_bool,println_record,any_println_hole,builtin_file_exists_int,builtin_collect_int,builtin_writefile_int}.aura`

### BUG-G（非 `#`，中）`[Any]` 列表字面量与 `.append()` 不把元素装箱成 `Any`

`reflect.invoke` / `reflect.call` 的实参表是 `[Any]`，但 Aura 层几乎无法自然构造一个 `Array<Any>`：

```aura
import reflect
fun first(xs: [Any]) -> Any { return xs[0] }

let a: [Any] = [21]            // codegen: Array<int>
let b: [Any] = [21, 22]        // codegen: Array<int>
let c: [Any] = [21, "x"]       // codegen: Array<Variant<int, GcString*>*>
first(a)                       // g++: cannot convert 'Array<int>*' to 'Array<Any>*'
first(c)                       // g++: cannot convert 'Array<Variant<...>*>' to 'Array<Any>*'

let d: [Any] = []
d.append(5)                    // g++: cannot convert 'const int' to 'reflect::Any'
```

Sema 全程不报错（把 `a`/`b`/`c`/`d` 都当成 `[Any]`），但 CodeGen 按字面量元素的具体类型特化列表，
**忽略了 `[Any]` 标注带来的装箱要求**，于是到了 g++ 才暴露类型不匹配。

唯一能绕过的写法是让每个元素先经过一个 `Any` 形参的调用边界（单值装箱在那里生效）：

```aura
fun box(x: Any) -> Any { return x }
let args: [Any] = [box(5), box("x")]   // ✅ 生成 Array<Any>
```

但这个迂回又会撞上 BUG-H（返回 `Any` 的函数在 callable erasure 下生成坏 C++，见下）。
净效果：`reflect.invoke` / `reflect.call` 对用户基本不可用。

定位建议：CodeGen 对列表字面量的元素类型应跟随**声明标注**（`[Any]` ⇒ 每个元素走 `Any` 装箱），
而不是按字面量推断特化；`.append(x)` 到 `[Any]` 同理需要装箱 `x`。可复用单值实参传给 `Any`
形参时的装箱逻辑（`reflect.type_of(5)` 那条路径是好的）。

文件：`/workspace/ct_probe/edge2/{any_list_homo,any_list_mixed_pass,any_list_pass_fun,any_list_append,any_list_via_boxfun}.aura`

### BUG-H（非 `#`，中）用户定义的返回 `Any` 的函数生成坏 C++

任何**用户定义**、返回类型为 `Any` 的函数都无法被调用——连直接调用都生成不了：

```aura
import reflect
fun f() -> Any { return 5 }
fun main(io: Io) {
    let r = f()                  // 直接调用
    io.println(str(r.as_int()))
}
// g++: invalid static_cast from type 'aura_rt::reflect::Any' to type 'aura_rt::GcObject*'
```

```aura
let c: Callable = f             // 当 callable 用
let r = c()                     // 同样失败
```

生成的代码把 `f` 物化成 `CallableErased`，其 `__adapt` 写的是：

```cpp
return aura_rt::CallArg::of(static_cast<aura_rt::GcObject*>(__t->invoke(__t)));
```

`__t->invoke(__t)` 返回的是 `Any` **值**（`Any = { type_; Kind; union }`，按值返回），
`static_cast<GcObject*>` 对一个值类型非法。标量返回（`int`）和堆指针返回（`record*`）
各自有正确分支，`Any` 被错误地归进了「指针返回」分支。

对比：**内置**函数返回 `Any` 是好的——`VariantSpec.value().unwrap().as_string()`
（`enum_variants_value.aura`）能编译运行，因为内置桥接不走这条 callable erasure 路径。
所以用户无法写任何「返回 `Any`」的辅助函数，而 `reflect.invoke`/`reflect.call` 的结果
正好是 `Any`，也无法存进用户函数再处理。

定位建议：CodeGen 的 callable `__adapt` 生成处对返回类型的分类——`Any` 应走「值返回」
分支（类似 `int`/`bool`/`float`），而不是「指针返回」分支。可查 `ExprClosure` /
`CallArg::of` 的发射逻辑，`Any` 的 `TypeInfo` 虽登记了 GC 扫描（A1/A2 的 `v.p` 字段），
但**返回传递**是值语义。

文件：`/workspace/ct_probe/edge2/{any_return_direct,any_return_callable}.aura`

### BUG-I（非 `#`，高）聚合字面量里内联构造导入类型 → C++ 类型未限定

跨模块：在模块 B 里用**内联字面量**构造一个「元素/字段类型是从模块 A 导入的 `pub type`」
的聚合值时，生成的 C++ 初始化 IIFE 把导入类型写成**裸名**，在 B 的命名空间里解析不到。
触发位置包括 record 字段值、列表元素、泛型容器元素：

```aura
// lib.aura
pub type Pt = { x: int }
```
```aura
// main.aura —— 三种写法全部失败，同一种 g++ 错误：'Pt' does not name a type
import "lib.aura"
type Box = { p: Pt }
fun main(io: Io) {
    let b: Box = { p = { x = 3 } }      // ① record 字段内联嵌套字面量
    let xs: [Pt] = [{ x = 1 }]          // ② 列表元素内联字面量
}
```
```aura
// ③ 泛型实例 Grid<Q> 的 items 列表里内联构造导入的 Q —— 同样裸 'Q'
let g: Grid<Q> = { items = [Q { v = 1 }] }   // g++: 'Q' does not name a type
```
```aura
// ④ 导入接口视图列表的字面量 IIFE 返回类型也裸名：
let xs: [Shape] = [Sq { s = 3 }]      // g++: 'Shape' was not declared; did you mean 'aura_mod_lib::Shape'?
```

对照（都正确）：`main.aura.h` 里的字段声明 `aura_mod_lib::Pt* p;`、局部变量声明
`aura_mod_lib::Pt* p_raw = gc_alloc<aura_mod_lib::Pt>(...)`、函数签名里的导入类型。
**唯独聚合字面量的内联构造 IIFE** 走了一条未限定的类型发射路径（`([&]() -> Pt* { ... })`）。

绕过（实测通过）：把导入类型的值先在局部变量里构造，再放进聚合——

```aura
let p: Pt = { x = 3 }
let b: Box = { p = p }             // ✅
let q: Q = { v = 1 }
let g: Grid<Q> = { items = [q] }   // ✅ 输出 1（跨模块 where 也随之一路通过）
```

补充变体（同一根因，列表**元素类型**是导入枚举）：`[Color.Red, Color.Green]`（`Color` 从 lib 导入）生成的列表初始化 IIFE，其返回类型与 `Array<Color>::make` 都用裸 `Color`，而变量声明 `Array<aura_mod_lib::Color>*` 反而是限定对的：

```cpp
aura_rt::Array<aura_mod_lib::Color>* xs_raw = [&]() -> aura_rt::Array<Color>* {   // ❌ 裸 Color
    auto* _raw = aura_rt::Array<Color>::make(3);                                    // ❌ 裸 Color
    ...
```

g++：`'Color' was not declared in this scope; did you mean 'aura_mod_lib::Color'?`。对照：列表元素是**局部变量**（`[a, b]`，`a/b: Pt`）的写法（`xm_iter_list_imported`）能通过——只有字面量元素这条 IIFE 路径漏了限定。文件：`/workspace/ct_probe/edge2/xm_enum_list/`。

与 BUG-1（导入类型出现在函数/方法签名 → 伪 `template`）是**不同 codegen 路径**：
BUG-1 在 `DeclTParams.cpp` 的类型参数分类；BUG-I 在聚合字面量初始化器的类型发射。
两者共同让「真实多模块项目」处处碰壁。

定位建议：record/list 字面量初始化 IIFE 的返回类型与 `gc_alloc<T>` 的 `T`，应复用
「局部变量声明」那条已会加模块限定的类型发射逻辑，不要另走未限定路径。

文件：
`/workspace/ct_probe/edge2/xmod_type_field/`（①，分开构造版通过）、
`/workspace/ct_probe/edge2/xmod_list_inline/`（②）、
`/workspace/ct_probe/edge2/xmod_gwhere_ok/`（③，分开构造版通过）、
`/workspace/ct_probe/edge2/xmod_iface_list/`（④）

### BUG-J（非 `#`，中）`match` 导入枚举 → 变体标签引用未限定

跨模块 `match` 一个从其它模块导入的 `pub enum` 时，函数签名里的枚举类型限定正确，
但 `match` 分支比较发射的 `EnumName::_Tag::Variant` 用了**裸名**：

```aura
// lib.aura
pub enum type Color = { Red, Green, Blue }
```
```aura
// main.aura
import "lib.aura"
fun name(c: Color) -> string {          // 签名正确：aura_mod_lib::Color
    match c {
        Color.Red => { return "red" }    // g++: 'Color' has not been declared
        Color.Green => { return "green" }
        Color.Blue => { return "blue" }
    }
}
```
生成：
```cpp
aura_mod_main::name(aura_mod_lib::Color) {        // ✅ 形参限定正确
    if (_match_val._tag == Color::_Tag::Red) { ... }   // ❌ 裸 Color
```

本模块定义的枚举 `match` 正常；只有**导入枚举**的变体比较走了未限定路径。
与 BUG-I 同属「导入类型 codegen 漏加模块前缀」，但发射点不同（BUG-I 在聚合字面量
IIFE，BUG-J 在 match 分支），修复位置也不同。

定位建议：match 代码生成处取变体标签时，应和函数签名/局部声明一样，通过带模块前缀的
类型引用发射 `aura_mod_lib::Color::_Tag::Red`。

文件：`/workspace/ct_probe/edge2/xmod_enum_match/`

### BUG-K（非 `#`，中）`throw` 带 `kind`/`message` 之外的字段 → C++ 引用不存在的 Error 成员

文档 §10.1 承诺 `Error` 有内置字段 `kind` / `message` / `path`，且可附加任意自定义字段。
实际 `runtime/types.h` 的 `Error` 只有 `kind` / `message` / `extra`(预留 `GcObject*`) /
`file` / `line` / `stack`——**没有 `path`，也没有自定义字段的具名成员**。但 codegen 对
`throw { ... }` 里的额外字段直接发射 `e.path` / `e.code` 成员访问：

```aura
try {
    throw { kind = "io_error", message = "nf", path = "/tmp/x", code = 404 }
} catch (e) {
    io.println(e.path + " " + str(e.code))
}
// g++: 'struct aura_rt::Error' has no member named 'path'
// g++: 'struct aura_rt::Error' has no member named 'code'
```

仅 `kind` / `message` 的 `throw` 正常（`throw_catch.aura` 通过）。负向诊断也都正确：
`'throw' used in non-throwing function`、`'!' used in non-throwing function`。

定位建议：二选一——
(a) 实现侧补齐：给 `Error` 加 `path` 字段，自定义字段走 `extra`（一个小 record/字典），
    codegen 把 `e.code` 之类翻译成 `extra` 的字段/键访问；
(b) 文档侧收缩：明确 `throw` 只支持 `kind`/`message`，移除 `path` 与自定义字段的承诺。
目前是两边都声称支持、但实现只做了一半。

文件：`/workspace/ct_probe/edge2/{throw_catch_custom_field,throw_catch,throw_no_throws,bang_no_throws}.aura`

### BUG-L（非 `#`，中）字符串索引 `s[i]` → Sema 放行但 `GcString` 无 `operator[]`

```aura
let s = "hello"
io.println(s[0])     // g++: no match for 'operator[]' (operand types are 'aura_rt::GcString' and 'int')
```

Sema 把 `string` 的 `[]` 当成合法操作（错误帮助里也列了 `slice` 等方法，索引没被拒），
CodeGen 发射 `(*s.get())[1]`，但 `runtime` 的 `GcString` 没有 `operator[]`。与 BUG-E
（`for ch in s` 生成 range-for，`GcString` 无 `begin/end`）同族：Sema 允许的字符串操作
在运行期缺实现，落到 g++ 才暴露。正常工作的字符串操作：`+`、`.slice(a,b)`、`.len()`、
`==`、`str(s)`。

定位建议：二选一——`GcString` 补 `operator[](size_t)`（返回 `string` 单字节/码点），
或在 Sema 拒绝 `string` 的 `[]` 索引（文档若不承诺索引）。

文件：`/workspace/ct_probe/edge2/{string_index_bug,string_methods_iso}.aura`

### BUG-M（非 `#`，低）`string.concat` 传参类型不匹配（指针 vs 引用）

```aura
let s = "ab"; let t = "cd"
io.println(s.concat(t))   // g++: cannot convert 'aura_rt::GcString*' to 'const aura_rt::GcString&'
```

`+` 拼接正常，`.slice()` 正常，唯独 `.concat(other)` 的 CodeGen 把实参发成 `GcString*`，
而 C++ 侧 `concat` 形参是 `const GcString&`。属于内置桥接方法调用约定的发射错误（与
BUG-F 的「跳过类型检查」不同：这里类型是对的，是指针/引用传递方式错了）。

定位建议：`concat` 桥接方法的实参发射应解引用为 `const GcString&`（与其它 string 参数
一致），或把 runtime `concat` 签名改成接 `GcString*`。

文件：`/workspace/ct_probe/edge2/{string_methods_iso,string_slice_ok}.aura`

### BUG-N（非 `#`，中）递归泛型的 `Optional<Self<T>>` 字段用 `none()` 初始化 → `T` 未代入

递归泛型 record：类型参数 `T` 出现在类型自身内部（`Node<T>` 的字段 `next: Optional<Node<T>>`），
用 `none()` 初始化该字段时，CodeGen 发射的 `make_none<...>()` 里残留了**未解析的类型参数 `T`**，
而不是具体实参 `int`：

```aura
type Node<T> = { val: T, next: Optional<Node<T>> }
fun main(io: Io) {
    let n2: Node<int> = { val = 2, next = none() }   // ← 这里
    let n1: Node<int> = { val = 1, next = some(n2) }
}
// g++: 'T' was not declared in this scope
//      auto _fv_0_next = (aura_rt::make_none<Node<T>*>());   // 应为 make_none<Node<int>*>()
```

对照（都正常）：
- 非递归泛型字段 `Optional<T>` + `none()`：`type Wrap<T> = { v: Optional<T> }`，`Wrap<int>{ v = none() }` ✅
- 递归泛型字段用**空列表**初始化：`type Tree<T> = { children: [Tree<T>] }`，`children = []` ✅
- 递归泛型字段用 `some(...)`：配合上述通过 ✅

所以缺陷只在「递归类型 + `none()` → `make_none`」这条发射路径没做类型实参代入。

定位建议：`none()` 的 codegen 取目标 `Optional<X>` 的 `X` 时，应对照当前实例化点把 `X` 里的
类型参数（`Node<T>` 的 `T`）替换成实参，与空列表 `[]`、`some(v)` 已有的代入逻辑保持一致。

文件：`/workspace/ct_probe/edge2/{recursive_generic,generic_optional_field,recursive_generic_list}.aura`

### BUG-O（非 `#`，高）导入枚举出现在函数签名 → 反射/Callable 物化包装器发射未限定裸名

BUG-1 对「导入枚举」的**直接函数定义**路径已修补（`DeclTParams.cpp` 靠 `inferredType` 为 `EnumSemType` 排除误判，`mapType` 也会加模块前缀），所以函数定义本身的签名是对的：

```cpp
aura_rt::GcString* name(aura_mod_lib::Color c) { ... }   // ✅ 限定正确
```

但每个顶层函数都会额外生成一个**反射/Callable 物化 thunk**（`_aura_mat_<ns>_<seq>`，`MetaCollect.cpp:37` 定型，`ExprClosureArgs.cpp` 的 `genCallableObjValueWrap` 发射 `CallableObj<R, A...>` 包装）。这条路径里签名类型串的发射**没有复用** `mapType` 的导入名限定，导入枚举被写成裸名：

```aura
// lib.aura
pub enum type Color = { Red, Green, Blue }
// main.aura
import "lib.aura"
fun name(c: Color) -> string { if c == Color.Red { return "red" } return "other" }
fun main(io: Io) { io.println(name(Color.Red)) }
```

生成（`main.aura.cpp` 的物化 thunk）：

```cpp
auto* __o = [&]() -> aura_rt::CallableObj<aura_rt::GcString*, Color>* {   // ❌ 裸 Color
    struct __fnval_0 final : aura_rt::CallableObj<aura_rt::GcString*, Color> {
        static ... __invoke(..., Color a0) { ... }                          // ❌ 裸 Color
        ...
        return ... Color{static_cast<Color::_Tag>(__v[0].v.i)} ...          // ❌ 裸 Color
    };
```

g++：

```
error: 'Color' was not declared in this scope; did you mean 'aura_mod_lib::Color'?
```

参数位、返回位、两者同时出现都触发（`xm_enum_param` / `xm_enum_return` / `xm_enum_param_ret` 三个复现）。因为物化 thunk 对每个顶层函数都会发射，**任何**签名里出现导入枚举的函数都会编译失败——哪怕它只被直接调用、从不当 callable 用。等价于 BUG-1 的枚举补丁被这条路径抵消了。

> ⚠️ 连带提示：当前之所以只在「导入枚举」上可见，是因为导入 record / 接口会先撞上 BUG-1（函数被错误模板化，从而不生成物化 thunk——`xm_iface_param` 的产物里就没有 `_aura_mat_*`）。一旦 BUG-1 修复，record / 接口大概率会在同一路径复发同样的裸名问题。修复应在「物化签名 → C++ 类型串」这一处**统一**加模块限定，而不是只给枚举打补丁。

定位建议：`ExprClosureArgs.cpp` 的 `genCallableObjValueWrap`（及 `CallableObj<...>` 签名串构造，L112 / L166 / L356）取返回/参数 C++ 类型时，应走与函数直接定义相同的 `mapType`（已含导入枚举 / record 的模块前缀），不要用未限定的源码名。可对照 `DeclFun.cpp` 函数签名发射处的限定逻辑。

文件：`/workspace/ct_probe/edge2/{xm_enum_param,xm_enum_return,xm_enum_param_ret}/`

### BUG-P（非 `#`，高）在本地类型上 impl 导入接口 → 视图适配器结构体未生成

```aura
// lib.aura
pub interface Shape { area() -> int }
// main.aura
import "lib.aura"
type Circ = { r: int }
fun (self Circ impl Shape) area() -> int { return self.r * self.r }
fun main(io: Io) {
    let c: Circ = { r = 5 }
    let s: Shape = c          // ← 构造 Shape 视图
    io.println(str(s.area()))
}
```

g++：

```
main.aura.cpp:24:38: error: 'CircShape' was not declared in this scope
main.aura.cpp:24:50: error: 'CircShape' is not a class, namespace, or enumeration
   24 |     auto* _ad = aura_rt::gcConstruct<CircShape>(&CircShape::desc(), _ar);
```

`Circ impl Shape` 的适配器 struct 应由 `genIfaceAdapter` 生成（[DeclGen.cpp:530](../../fc2/code/src/CodeGen/DeclGen.cpp#L530)，命名 `safeName(recordName) + iface.name` = `CircShape`），在 [CodeGen.cpp:860-869](../../fc2/code/src/CodeGen/CodeGen.cpp#L860-L869) 的循环里发射。但那个循环遍历的 `allIfaces_` 只装填了**本模块声明的接口 + 内置接口**（[CodeGen.cpp:638-645](../../fc2/code/src/CodeGen/CodeGen.cpp#L638-L645)）：

```cpp
for (auto& d : program.decls) {
    if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))
        allIfaces_.push_back(i);        // 只含本模块 InterfaceDecl
}
for (auto& i : BuiltinRegistry::get().auraiInterfaces())
    allIfaces_.push_back(i.get());
```

**导入的用户接口不在 `allIfaces_` 里**，所以循环从不考虑 `Shape`，`genIfaceAdapter(header, "Circ", Shape)` 永远不被调用 → `CircShape` 未定义。但调用点（`UnionBoxing.cpp` 的 `genRecordToViewIIFE`）却仍然发射 `gcConstruct<CircShape>`，因为本地 impl 已在第一遍登记进 `interfaceImplementations_["Circ"]["Shape"]`（[CodeGen.cpp:572-577](../../fc2/code/src/CodeGen/CodeGen.cpp#L572-L577)）——登记与生成两边对「导入接口」的处理不一致。

注意：只在「把本地值**视图化为导入接口类型**」（`let s: Shape = c`）时触发；通过 `where { T impl Shape }` 泛型约束调用方法（`xm_where_imported_iface`，走直接方法分派、不构造视图）可以通过。同模块 impl（接口和 record 在同一模块）正常。

定位建议：`allIfaces_` 应并入导入模块导出的用户接口声明（从 `imports_` / `ModuleExports` 取 `InterfaceDecl*`，与 `collectImportedImpls` 同一数据源），或把适配器生成循环改成遍历 `interfaceImplementations_` 里出现的接口键、再反查 `InterfaceDecl*`。现有 [CodeGen.cpp:863](../../fc2/code/src/CodeGen/CodeGen.cpp#L863) 的 `registeredTypes_.contains(rec)` 守卫（避免替跨模块 record 重复生成）仍要保留——缺口只在「接口侧」没把导入接口纳进来。

文件：`/workspace/ct_probe/edge2/xm_impl_lib_iface/`

### BUG-Q（非 `#`，中）传递导入的类型被限定到错误模块命名空间

main 只 import lib2，lib2 import lib1（lib1 定义 `pub type T`）：

```aura
// lib1.aura
pub type T = { v: int }
// lib2.aura
import "lib1.aura"
// main.aura
import "lib2.aura"
fun main(io: Io) {
    let t: T = { v = 3 }     // T 来自 lib1，经 lib2 传递可见
    io.println(str(t.v))
}
```

生成（`main.aura.cpp`）：

```cpp
aura_mod_lib2::T* t_raw = aura_rt::gc_alloc<aura_mod_lib2::T>(&aura_mod_lib2::T::_desc);  // ❌ T 不在 lib2
```

g++：

```
error: 'T' is not a member of 'aura_mod_lib2'; did you mean 'aura_mod_lib1::T'?
```

`main.aura.h` 也只 `#include "lib2.aura.h"`，没拉进 `lib1.aura.h`。Sema 把 `T` 解析成了可见符号（否则不会进到 codegen），但 codegen 把它限定到了**直接导入的模块** `aura_mod_lib2`，而不是**定义模块** `aura_mod_lib1`。两种可能的正确语义，当前实现两边都不对：

- 若 Aura  intended **传递可见**（import lib2 即获得 lib1 的导出）：codegen 必须把类型限定到定义模块（`aura_mod_lib1::T`），并确保 `lib1.aura.h` 被传递 include。
- 若 Aura **不 intended** 传递可见：Sema 应拒绝 `T`（`unknown identifier 'T'`），而不是放行后生成坏 C++。

无论哪种，当前「Sema 接受 + codegen 错限定」都是 bug。直接 import 定义模块（`import "lib1.aura"`）可绕过。

定位建议：类型名 → C++ 限定名的映射（`mapType` / 导入符号解析）应追到**定义模块**的 namespace，而不是停在「最先引入该符号的 import」。可对照 `collectImportedImpls`（[CodeGen.cpp:340](../../fc2/code/src/CodeGen/CodeGen.cpp#L340)）里用 canonicalName 归一定位定义模块的做法。

文件：`/workspace/ct_probe/edge2/xm_transitive/`

### BUG-R（非 `#`，中）把导入函数赋给 `Callable` / 当函数值用 → 裸函数指针未包装

```aura
// lib.aura
pub fun inc(x: int) -> int { return x + 1 }
// main.aura
import "lib.aura"
fun main(io: Io) {
    let c: Callable = inc
    io.println(str(c(5)))
}
```

生成（`main.aura.cpp`）：

```cpp
auto* __v0_0 = (aura_mod_lib::inc);   // 裸函数指针 int32_t (*)(int32_t)
aura_rt::GcRootHandle<aura_rt::CallableObj<int32_t, int32_t>*> __h0_0(__v0_0);  // ❌ 类型不匹配
```

g++：

```
error: no matching function for call to
  'aura_rt::GcRootHandle<aura_rt::CallableObj<int, int>*>::GcRootHandle(int (*&)(int))'
```

局部函数赋给 `Callable` 正常（`ExprClosureArgs.cpp` 会生成 `__fnval` CallableObj 包装 + 物化 thunk，实测 `/tmp/callocal` 输出 `6`）；但**导入函数**没有本模块的物化 thunk（thunk 由定义模块生成），于是 `genCallableObjValueWrap` 退化成直接拿裸函数指针去填 `CallableObj*` 槽，缺少 `CallableObj` 实例化。凡是「把导入函数当值用」的场景（赋给 `Callable` 变量、作为实参传给高阶函数、返回）都会触发。

定位建议：`ExprClosureArgs.cpp` 的 `genCallableObjValueWrap`（L346 起）对「引用的是其它模块的函数」分支，应现场构造一个 `CallableObj<sig>` 实例（`gc_alloc_callable` + `__invoke` 转发到 `aura_mod_lib::inc`），与本模块函数值的 `__fnval` 包装同构，而不是直接传裸指针。

文件：`/workspace/ct_probe/edge2/xm_callable_imported/`

### BUG-S（非 `#`，高）为导入 record impl 本地接口 → 方法定义裸名 + 适配器归错模块

BUG-P 的镜像：record 在别的模块、interface 在本模块。

```aura
// lib.aura
pub type Pt = { x: int }
// main.aura
import "lib.aura"
interface Shape { area() -> int }
fun (self Pt impl Shape) area() -> int { return self.x }   // impl 跨模块：record 导入、接口本地
fun main(io: Io) {
    let p: Pt = { x = 9 }
    let s: Shape = p
    io.println(str(s.area()))
}
```

生成（`main.aura.cpp`）两处都坏：

```cpp
// ① 方法定义：接收者类型裸名，且试图给别的模块的 struct 加未声明的成员
int32_t Pt::area() { ... FrameSlot<Pt*> _this(...); ... }   // ❌ 'Pt' has not been declared

// ② 视图适配器：被归到 record 的模块（aura_mod_lib），但那里并没有生成它
auto* _ad = aura_rt::gcConstruct<aura_mod_lib::PtShape>(&aura_mod_lib::PtShape::desc(), _ar);
// ❌ PtShape 未定义
```

g++：`'Pt' has not been declared` 及后续 `PtShape` 相关错误。

与 BUG-P 合起来看：**只要 impl 的 record 和 interface 不在同一模块，就编不过**——

- BUG-P（record 本地、interface 导入）：`allIfaces_` 不含导入接口 ⇒ 适配器根本不生成。
- BUG-S（record 导入、interface 本地）：`registeredTypes_` 不含导入 record ⇒ [CodeGen.cpp:863](../../fc2/code/src/CodeGen/CodeGen.cpp#L863) 的守卫让本模块不生成适配器；codegen 又把适配器归到 `aura_mod_lib`（record 的模块），该模块对这个 impl 一无所知 ⇒ 同样没有。同时方法体被当成 `Pt::area()` 成员发射（`Pt` 是别的模块的 struct，不能在本 TU 给它加未声明的成员函数）。

对照（都正常）：record 和 interface 在同一模块的 impl（`xmod_gwhere_ok` 的 `Q impl Cmp`，两者都在 lib）；只通过 `where { T impl Shape }` 泛型约束调用、不构造视图（`xm_where_imported_iface`）。

定位建议：跨模块 impl 需要统一的「适配器归属」规则——适配器应由 **impl 声明所在模块**生成（而不是 record 的模块），生成循环应遍历本模块声明的所有 impl（含 record 是导入的情形），不再用 `registeredTypes_.contains(rec)` 一刀切跳过导入 record；同时 impl 方法体不能发射成 `Rec::method()` 成员（record struct 在别的模块），应改成自由函数 / 适配器内联转发，与 `genIfaceAdapter` 的 `owner->method()` 调用约定对齐。BUG-P 的 `allIfaces_` 补导入接口、与本条的适配器归属，应一并设计。

文件：`/workspace/ct_probe/edge2/xm_impl_local_iface_imported_rec/`

### 观察项（不算 bug，但值得写进文档）

- `#make_code()` 直接作**语句位调用**会报 `compile-time type 'Code' cannot be used in runtime code`；
  文档“语句位注入”实际形态是 `#const x = #make_code()` 后写 `#x`。
- compile-time `for` 可用（文档 §17.3.3 只写了 `match/loop` 不支持，未提 `for`）。
- 运行期与编译期的字符串 `.len()` 都按**字节**（`"你好".len()` = 6），
  与“字符级遍历”不是同一口径，建议在字符串章节注明。

---

## 四、复现命令

```bash
CODE=/workspace/fc2/code
A=$CODE/build-rel/aurac

# 正向
cd $CODE && $A /workspace/ct_probe/core.aura -G1 && /workspace/ct_probe/core.gen.exe
cd $CODE && $A /workspace/ct_probe/reflect.aura -G1 && /workspace/ct_probe/reflect.gen.exe
cd $CODE && $A /workspace/ct_probe/annotate.aura -G1 && /workspace/ct_probe/annotate.gen.exe

# 负向 18 条
/workspace/ct_probe/run_neg.sh

# 新 bug
cd $CODE && $A /workspace/ct_probe/edge/quote_dup.aura -G1      # BUG-A
cd $CODE && $A /workspace/ct_probe/edge/quote_scope.aura -G1    # BUG-A
cd $CODE && $A /workspace/ct_probe/edge/q1_quote_decl_dup.aura -G1
cd $CODE && $A /workspace/ct_probe/edge/r1_generic_meta.aura -G1  # BUG-B
cd $CODE && $A /workspace/ct_probe/edge/r2_meta_pred.aura -G1     # BUG-C
cd $CODE && $A /workspace/ct_probe/edge/p12_mount_iface.aura -G1  # BUG-D

# EventLoop Linux
cd $CODE && $A /tmp/eltest/readln.aura -G1
printf 'hello\n' | /tmp/eltest/readln.gen.exe
```

## 五、修复优先级建议

1. BUG-A（引述重复声明）：唯一会产出“坏 C++”的 `#` 缺陷，且用户很难自查。
2. BUG-E（字符串遍历）：文档承诺的能力直接编译失败。
3. BUG-C（metadata 文档/文案）：使用门槛问题，改文档最快。
4. BUG-B / BUG-D：补语法或补诊断即可。

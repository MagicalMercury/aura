# 9. 模式匹配

`match` 用于联合类型与枚举类型，强制穷尽所有分支。

```aura
match expr {
    TypePattern => body,
    Constant    => body,
    _           => body
}
```

> `=>` 后可跟**表达式**或 `{ }` 块体。表达式形态末尾需加逗号（`,`），块体形态末尾逗号可选。`return` 是语句而不是表达式，必须写进块体（`=> { return x }`）。

## 匹配联合类型

```aura
fun describe(val: int | string | None) -> string {
    match val {
        int n    => { return "integer: " + n }
        string s => { return "string: " + s }
        None     => { return "none" }
    }
}
```

## `T | None` 示例

```aura
fun find(k: string) -> string | None {
    if k == "x" { return some("found") }
    return none()
}

fun main(io: Io) throws {
    match find("x") {
        string s => io.println("got: " + s),
        None     => io.println("none")
    }
}
```

> `T` 为堆类型（`string` / `[T]` / record 等）时 `T | None` 折叠为 `Optional<T>`；全值类型（`int` / `float` / `bool`）不折叠，走 `Variant<T, NoneType>`（见 [§3.2](03-types.md#32-复合类型)）。显式构造请用 `some(v)` / `none()`。
>
> **Optional 同样参与穷尽检查**：`match` 的被匹配值为 `Optional<T>`（`T | None` 折叠或显式 `Optional<T>`）时，`some` 与 `none` 两个分支都必须被覆盖——`None =>`（或 `|` 分组内的 `None`）覆盖 none，类型模式（如 `int v` / `Point p`）或 `_` 覆盖 some；缺任一即报 `E014_MatchNotExhaustive`（`match is not exhaustive: not all variants are covered`）。
>
> **泛型类型模式**：类型模式可以带泛型实参，如 `Optional<int> inner => ...`。被匹配值为 `Optional<T>` 时，模式类型按 some 载荷类型匹配（`Optional<Optional<int>>` 可用 `Optional<int> inner` 匹配载荷并绑定 `inner`）；泛型实参不匹配会报错。`None =>` 仍覆盖 none 分支。

## 匹配枚举类型（feature-20）

```aura
enum type Color = { Red, Green, Blue }

fun name(c: Color) -> string {
    match c {
        Color.Red => { return "red" }
        Green     => { return "green" }   // 无同名变体冲突时，可省略限定名
        _         => { return "other" }
    }
}
```

- **穷尽性**：枚举必须覆盖全部变体，否则报 `not all variants are covered`（`E014_MatchNotExhaustive`）；`_` 可兜底。
- **裸名解析**：裸变体名（`Green`）在无同名冲突时可用；`enum type Foo = { Foo }` 这类**变体与类型同名**的情形，裸名 `Foo` 仍**先按变体解析**（bug-107 修复），否则会被误当类型模式而吞掉其它分支。
- **裸枚举名**：`Color =>` 是**类型模式**，覆盖该枚举的全部变体（与联合类型里的 `int` 模式同义）。
- 运行期 `reflect.Type.kind()` 对枚举返回 `"enum"`，`variants()` 可列出变体（见 [§3.2](03-types.md#32-复合类型)）。

### `reflect.Type.kind()` 的值域（Phase 8 实测）

| 返回值 | 含义 |
| :-- | :-- |
| `"enum"` | `enum type` 声明 |
| `"type"` | `#type` 合成的编译期元数据记录（`CompileTime` 位优先） |
| `"record"` | record（含匿名 record 的容器条目） |
| `"interface"` | 接口视图 |
| `"array"` / `"optional"` / `"union"` | 容器类型条目 |
| `"fun"` | 可调用值（`Callable` / 函数类型） |
| `"prim"` | 内置标量（`int` / `float` / `bool` / `string`）；`Iterator`、泛型实例等其余未单独列位的形态也落此兜底 |
| `"unknown"` | 空 `TypeInfo`（内部错误路径，正常不可达） |

> 映射真源：`runtime/builtin/reflect.cpp` 的 `kindNameOf`（`Fun` → `CompileTime` → `Enum` → `Record` → `Interface` → `Array` → `Optional` → `Union`，其余落 `"prim"`）。

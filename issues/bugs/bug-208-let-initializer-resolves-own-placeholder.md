---
type: bug_report
module: src/Sema/Checker/StmtChecker.cpp（checkLetDecl 的占位符号先定义）
sub_module: 嵌套块内 `let x = x + 1`（初始化器引用外层同名变量）→ 初始化的 `x` 解析到**自身占位符**（ErrorSemType）而非外层变量
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-14
discovered_by: 批 D1（5.2 调研时确认：① 是独立问题，非文案问题）
related_issues:
  - 批 D1（5.2 误导诊断 —— 本条是 ① 例的真根因，D1 只改文案、未修本条）
tags:
  - sema
  - let
  - shadowing
  - scope
---

# [x] bug-208 —— 嵌套块内 `let x = x + 1`：初始化器的 `x` 解析到自身占位符，报「无法推断」

> **一句话摘要**：`let x = 1; if x == 1 { let x = x + 1 }` 本应合法（内层 `x` 初始化器
> 引用外层 `x`；跨作用域遮蔽在 `Scope::define` 层面本来就允许），实际 Sema 把初始化器里的
> `x` 解析成**当前作用域刚定义的占位符**（`ErrorSemType`）⇒ 初始化为 Error 类型 ⇒
> 报「无法推断表达式类型」（旧文案更误导：`cannot infer element type from initializer`）。

## 1. 现象（实测，2026-12-14）

探针：`scripts/_tmp/b24/d1a.aura`

```aura
fun main(io: Io) {
    let x = 1
    if x == 1 {
        let x = x + 1   // 期望：内层初始化器的 x = 外层 x (=1) ⇒ 内层 x = 2
    }
    io.println("d1a")
}
```

修前报错（旧文案）：`cannot infer element type from initializer; add explicit type annotation (e.g. let x: [int] = [])`。

## 2. 根因（worker 已确认，Lead 读码核对）

`src/Sema/Checker/StmtChecker.cpp:180-199`：`checkLetDecl` **先**把 `decl.name` 的占位符定义进当前作用域
（`symtab_.define(std::move(placeholder))`，`:196`；无标注时 `type = ErrorSemType::make()`，`:186`），
**再**在 `:205-207` 推断初始化器（`inferExpr(*decl.initializer, ...)`）。
⇒ 内层块里 `let x = x + 1` 的初始化器求值期间，查找 `x` 命中的是**刚定义的内层占位符**（Error 类型），
而不是外层 `x: int`。

> 该占位符机制本身是给「递归闭包自引用」用的（注释 `:180-181`：
> `let fact: fun(int)->int = fun(n) { return n * fact(n-1) }`）——需要保留自引用能力，
> 但「初始化器里引用**外层**同名绑定」是另一回事，当前无法区分。

## 3. 影响范围

- **受影响**：任何「内层 `let` 与初始化器所引用的外层变量同名」的写法（嵌套块 / if / while / 循环体内遮蔽）。
  有类型标注时（`let x: int = x + 1`）占位符是 `int`，可能不报错但语义仍是拿占位符（未初始化）——
  需另测。
- **不受影响**：不同名；同一作用域（重声明应直接报 duplicate）；递归闭包自引用（占位符正是为它）。

## 4. 修法方向（待裁）

- 方向 A：推断初始化器时**延迟定义**占位符（先查一遍初始化器里的自引用？——递归闭包需要占位符存在）。
  折中：占位符只在「初始化器是 `fun(...)` 表达式」时才先定义；普通表达式先推断再定义变量。
- 方向 B：占位符查找到时若为 Error 且外层作用域存在同名**非占位符**绑定 ⇒ 回退到外层（需在 symtab 加标记）。
- 与 D1 的关系：D1 只把误导文案改成通用文案（`cannot infer expression type` / `cannot infer the type of the returned expression`），
  **不修**本条（按简报「不硬改」）。

## 5. 回归验证清单

- [x] `scripts/_tmp/b24/d1a.aura`（`let x = x + 1` 内层）⇒ 编译通过（实跑输出 `d1a` rc=0）；`scripts/_tmp/b27/f208/b208a.aura` 实跑 `inner=2` / `outer=1`
- [x] 有标注嵌套 `let x: int = x + 5`（b208b）⇒ 编译通过，实跑 `inner=15` / `outer=10`
- [x] `let fact: fun(int)->int = fun(n) { return n * fact(n-1) }` 递归闭包仍正常（b208c 实跑 `fact5=120`；`SemaFunctions.RecursiveClosure` 绿）
- [x] 同层 `let y = 1; let y = 2` 仍报 duplicate declaration（b208d 报 `duplicate declaration of 'y' in the same scope`；`SemaTypes.SameScopeRedeclRejected` 绿）
- [x] `test/sema/test_sema_types.cpp` 的 `SemaTypes.NestedScopeShadow`（原 `ShadowingAllowed`，bug-182 后更名/改断言）仍绿；整类 `aura_tests_sema.exe` 881/0

## 6. 附加资源 / 产物

- 探针：`scripts/_tmp/b24/d1a.aura`（原始）；批 G 新增 `scripts/_tmp/b27/f208/b208a.aura`（无标注嵌套打印内外值）、`b208b.aura`（有标注）、`b208c.aura`（递归闭包）、`b208d.aura`（同层重声明）。

## 8. 修复记录（批 G，2026-12-15）

### 8.1 改动（`src/Sema/Checker/StmtChecker.cpp`，`checkLetDecl`）

| 位置 | 改动 |
| :-- | :-- |
| 占位符号段（原 `:180-199` → 现 `:180-202`） | 加判据 `selfRefClosure = decl.initializer && dynamic_cast<const FunExpr*>(decl.initializer.get()) != nullptr`；**只有**初始化器是闭包字面量（FunExpr）时才在推断前 `symtab_.define(placeholder)`（保留递归闭包自引用、同层重声明的占位符报错）。普通表达式不再提前 define。 |
| 函数尾（原 `:291-302` → 现 `:296-324`） | 分两支：闭包字面量 → 沿用「lookup 占位符 + 回填推断类型」；其余 → 推断完成后用最终类型新建 `Symbol` 并 `symtab_.define`（返回 false 仍报 `duplicate declaration of 'x' in the same scope`，bug-177/182 文案不变）；`propagateCanonicalName` / `readOnly` 传播对两支共用。 |
| 单测 `test/sema/test_sema_types.cpp`（suite `SemaTypes`） | 新增 `NestedShadowInitializerUsesOuterBinding`（无标注 `let x = x + 1` 嵌套）、`NestedShadowAnnotatedInitializerUsesOuterBinding`（有标注 `let x: int = x + 1` 嵌套）。 |

### 8.2 判据与边界

- 占位符的合法用途只有「初始化器为闭包字面量时的递归自引用」；非 FunExpr 的初始化器不可能在求值中合法引用自身（循环值不可构造）⇒ 延迟 define 无副作用。
- 推断初始化器时当前层**尚未**绑定该名 ⇒ `x` 走正常作用域查找命中**外层**同名绑定（有标注/无标注一致）。
- 同层 `let y = 1; let y = 2`：推断完 define 返回 false 仍报 duplicate（诊断顺序从「先 duplicate 再推断」变为「先推断再 duplicate」，错误仍 1 条，文案不变）。
- 闭包字面量初始化器形态与改动前**逐字一致**（递归闭包/闭包遮蔽完全不变）。

### 8.3 验收（探针实跑，`scripts/_tmp/b27/`）

| 探针 | 场景 | 修前 | 修后 |
| :-- | :-- | :-- | :-- |
| `b24/d1a.aura` | 嵌套 `let x = x + 1`（不打印内层） | 报 `cannot infer expression type; add an explicit type annotation for the binding ...`（D1 后文案；错误路径 = elementTypeHint 的顶层 Error 分支，D1 注释明记此形态走这里） | 编译通过，输出 `d1a`（rc=0） |
| `b27/f208/b208a.aura` | 同上并打印内/外层 | 编译失败（同上诊断） | 编译通过：`inner=2` / `outer=1`（rc=0）；生成 C++ 为 `int32_t x_1 = (x + 1);`（内层改名 `x_1`、右值仍外层 `x`） |
| `b27/f208/b208b.aura` | 有标注 `let x: int = x + 5`（外层 `x=10`） | 占位符为 int ⇒ 不报错但右值为本层占位符（未初始化自身，语义错） | 编译通过：`inner=15` / `outer=10`（rc=0） |
| `b27/f208/b208c.aura` | 递归闭包 `fact(5)` | `fact5=120` | `fact5=120`（不变） |
| `b27/f208/b208d.aura` | 同层 `let y=1; let y=2` | 报 duplicate | 报 `duplicate declaration of 'y' in the same scope; rename one of them`（rc=1，不变） |

### 8.4 filter

`SemaTypes` 39/0（+2）、`SemaFunctions` 55/0、`SemaRecord` 68/0、`SemaGenerics` 73/0；整类 `aura_tests_sema.exe` **881/0**（含 SemaModules 22/0）。测试总数 2162 → **2164**（+2 本项单测）。未跑全量 `aura_tests` / md5 / `used`（Lead 跑）。

### 8.5 与简报的偏差

无。brief 方向 A（「占位符只在初始化器是 `fun(...)` 表达式时先定义；普通表达式先推断再定义」）原样落地。

---
**当前状态**：`2026-12-15` 已修（批 G，待 Lead 复核/提交）

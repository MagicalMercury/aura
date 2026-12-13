# 修复版编译器实测：错误汇报问题 + 项目与回归结果

> 测试对象：`/workspace/fixed_compiler/code`（r.zip，Linux Release 构建）
> 测试项目：`/workspace/ct_report`（编译期驱动的销售报表）
> 所有编译/运行均带超时，未出现卡死。

## 1. 结论摘要

- `ct_report` **编译并运行成功**，输出与 README 预期逐行一致（含元数据 4 列、折扣/税额）。
- 上轮 5 类 bug：**2 个已修复**、**1 个改为编译期报错**、**2 个部分修复**（详见 §4）。
- 新发现 **1 个语法歧义 bug**（`#const` 紧邻 `{`）和 **3 类错误汇报问题**（§2、§3）。

## 2. 错误汇报问题（重点）

### E1. 多模块解析错误被挂到"入口文件"名下，行列号与文件不匹配

**现象**

```text
$ aurac _imp_m6.aura -S -o /tmp/x.cpp
error: expected field name in metadata construct (got "return")
  --> /workspace/ct_report/_imp_m6.aura:4:36
```

但 `_imp_m6.aura` 只有 3 行；`4:36` 实际来自它导入的 `_m6.aura`：

```text
$ aurac _m6.aura -S -o /tmp/y.cpp
error: expected field name in metadata construct (got "return")
  --> /workspace/ct_report/_m6.aura:4:36      ← 同一位置，文件名不同
```

在 `main.aura` 的多文件构建里表现得更明显：报错指向 `main.aura:48:9`，而 48 行是注释中间，
真正的 token 在 `tables.aura:50`。

**根因**

`ModuleManager::parseModule`（`src/Module/ModuleManager.cpp:447-468`，扫描路径 `:643-659`）
复用同一个 `diag_`，**既不 `setFileName` 也不 `setSourceView`**：

```cpp
ModuleInfo ModuleManager::parseModule(const std::string& sourcePath) const {
    ...
    Parser parser(std::move(tokens), diag_);   // diag_ 仍指向入口文件
    auto program = parser.parse();
```

而 sema / codegen 是**每模块独立引擎**（`src/main.cpp:586-589`、`:645-647`）：

```cpp
auto modDiag = std::make_unique<Aura::DiagnosticEngine>();
modDiag->setSourceView(Aura::readFile(mod->sourcePath));
modDiag->setFileName(mod->sourcePath);
```

`DiagnosticEngine::error()` 只快照**当前** `fileName_`（`DiagnosticEngine.cpp:18`），
所以解析错误的位置来自被解析模块、文件名和源码片段来自入口文件，三者错位。

**建议修复**

最小改法（`loadAllScanned` 是串行循环，`ModuleManager.cpp:930-940`）：

```cpp
ModuleInfo ModuleManager::parseModule(const std::string& sourcePath) const {
    std::string src = readFile(sourcePath);
    diag_.setFileName(sourcePath);      // 新增
    diag_.setSourceView(src);           // 新增（错误片段才对得上）
    ...
}
```

`scanModule`（`:643` 起）同样处理。若后续扫描并行化，需像 sema 一样改为每模块独立
`DiagnosticEngine` 再 `mergeFrom`。

### E2. 跨模块 impl 错误位置是 `0:0`

```text
error: type 'A' implements interface 'Stringer' but does not implement required method 'to_string'
  --> /workspace/ledger_demo/probes/m_impl_main.aura:0:0
```

该诊断在导入方触发，但没有携带任何节点位置。建议在 `MetaMountChecker` 报错时传入
触发点（导入/使用处）的 AST 节点，而不是 `error(0, 0, ...)`。

### E3. 一个错误放大成 6 条，且首条信息误导

对 `#N {`（见 §3）解析失败时连续输出 6 条：
`expected field name...` / `expected '='...` / `expected expression...` /
`expected '}'...` / `expected '{'...` / `expected declaration...`。

建议：元数据构造/块解析失败后跳到匹配的 `}` 再恢复；同一行已有错误时抑制后续级联。

## 3. 语法歧义 bug：`#const` 紧邻 `{` 被当成元数据构造

**最小复现**（运行期代码也会触发）：

```aura
#const N = 3

fun main(io: Io) {
    let a = 1
    if a != #N { io.println("ne") } else { io.println("eq") }
}
```

报错：

```text
error: expected '=' in metadata field (got ".")
  --> y.aura:4:20
   |
4 |     if a != #N { io.println("ne") } else { io.println("eq") }
   |                    ^
```

加括号即可绕过：`if a != (#N) { ... }`。

**根因**：`src/Parser/ExprParser.cpp:498-499`

```cpp
if (peekAt(1).type == TokType::Identifier && peekAt(2).type == TokType::LBrace)
    return parseMetaSuffix(parseMetaConstructAfterHash(), hashTok);   // #X{...}
```

只要 `#IDENT` 后面跟着 `{`，就无条件按元数据构造解析，无法区分
`#N {`（常量引用 + 语句块）与 `#Tag{ field = v }`。

**建议修复**：增加"字段表"前瞻，只有 `{` 后确实像元数据字段时才走构造分支：

```cpp
auto looksLikeMetaFields = [&] {
    if (peekAt(3).type == TokType::RBrace) return true;                 // #Tag{}
    return peekAt(3).type == TokType::Identifier
        && peekAt(4).type == TokType::Assign;                          // #Tag{ name = ... }
};
if (peekAt(1).type == TokType::Identifier && peekAt(2).type == TokType::LBrace
    && looksLikeMetaFields())
    return parseMetaSuffix(parseMetaConstructAfterHash(), hashTok);
```

不满足时落回裸名 `#N` 分支，`if/while ... #N {` 即恢复正常；
真正的元数据构造（`#Column{ title = ... }`）不受影响。

> 项目侧已用括号规避：`tables.aura` 的 `if #TIER_COUNT != (#MAX_TIERS)`、
> `main.aura` 的 `if idx >= (#TIER_COUNT)`。

## 4. 上轮 bug 回归（修复版 vs 上轮）

| 上轮编号 | 问题 | 修复版结果 |
|---|---|---|
| E | 协程全部挂起时 Linux 静默退出 | ✅ **已修复**：capacity=2 发 10 个，`sum=45 done`，正常退出 |
| D | `sync for` 修改外层变量被静默丢弃 | ✅ **改为编译期报错**（长诊断，给出 record/列表/sync 三种替代方案），不再静默错 |
| C | 跨模块 `str(对象)` 输出 `true` | 🟡 **别名 import 已修复**（输出 `A(1)`）；非别名仍报 `does not implement 'to_string'`，位置 `0:0` |
| B | 跨模块构造函数 | 🟡 **别名已修复**（`v=7`）；非别名生成 `C* c_raw = aura_mod_a_ctor::C_ctor(7);`，类型名未加限定 → C++ 编译失败 |
| A | 非别名 import 符号未加命名空间 | ✅ **基本修复**：普通函数/类型/普通方法已可用（`twice=10 method=21`） |

非别名构造函数残余问题定位：生成的局部变量类型仍是裸 `C`，而构造函数已正确写成
`aura_mod_a_ctor::C_ctor`，只差把声明类型也限定为 `aura_mod_a_ctor::C`。

## 5. ct_report 构建结果

```text
[1/2] compile
  compiled: config.aura
  compiled: tables.aura
  compiled: main.aura
Output: build/ct_report.cpp/main.exe
[2/2] run
==============================================
== 2026-12 销售报表 ==
==============================================
tax_rate=1300bp  page_limit=1024  tiers=8
shadow_tax_bps=9999
columns=4
  - Order.col_id
  - Order.col_customer
  - Order.col_amount
  - Order.col_tax
==============================================
#1 | alice | 128000 | 16640
    discount=250bp  net=108576
#2 | bob | 9600 | 1248
    discount=0bp  net=8352
#3 | carol | 75500 | 9815
    discount=100bp  net=65028
==============================================
total=3  currency=CNY
```

与 README 预期逐行一致；验证通过的 `#` 特性：`pub #const` 跨模块、`#(...)`、`#{...}`、
`#fun` 递归、编译期 `while` 字符串生成、`#type` 挂载、`#where by #f`、
注解器 `#Audited`、`Aura{}` + `#BANNER` 注入、块内 `#const` 遮蔽、`reflect.collect`。

## 6. 为在 Linux 构建修复版所做的两处源码改动

1. `CMakeLists.txt`：`cmake_minimum_required(4.1 → 3.20)`；编译器路径仅在 `WIN32` 下硬编码。
2. `runtime/builtin/io.cpp:14-18`：`#include "../event_loop.h"` 从 `#ifdef _WIN32` 移出
   （`FutureAwaiter` 在 Linux 也调用 `EventLoop::instance()`，否则 runtime 编不过）。

另：`build -> build-rel` 符号链接，仅为让 `aurac` 硬编码的 `build/runtime/libaura_rt.a`
在只构建 Release 时可用。

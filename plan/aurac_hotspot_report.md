# Aura 编译器热点代码分析报告

> 被测对象：`aurac`（Aura → C++20 编译器）
> 测试输入：`.test/perf_suite.aura`（394 行，综合语法 + 性能压测）
> 构建：**Debug（`-g -O0`，项目默认）**；另附 **Release（`-O2`）** 对比（第 7 节）
> 结论先行：**前端单文件编译 42.5 ms（Debug）/ 10.7 ms（Release），全流程 5.19 s 中 97.9% 是 g++**；
> 前端自身的热点集中在 **RTTI 长链分派（dynamic_cast ≈14.6%）**、**AST 遍历的 `std::function` 回调（≈17%）**、
> **`#const` 展开全树遍历（19.3%）**，以及 **入口处把整个文件完整解析了两遍（≈14.7%）**。

---

## 1. 测试环境与方法

| 项 | 值 |
|---|---|
| CPU | Intel Xeon Platinum 8260 @ 2.40 GHz，2 vCPU（共享 VM） |
| 内存 | 3.9 GB |
| 系统 | Ubuntu 24.04 / kernel 5.15.120 / GCC 13.3.0 |
| 工具 | hyperfine 1.18、GNU time、perf 6.8（VM 无硬件计数器，仅软件事件）、valgrind-callgrind 3.22 |

测量口径：

- **前端耗时** = `aurac file.aura --cpp out.cpp -S`（词法 / 语法 / Sema / CodeGen，不调用 g++）。
- **全流程** = `aurac file.aura --cpp out.cpp`（前端 + g++ 编译链接）。
- **热点** = callgrind 指令数（`Ir`），确定性指标，不受 VM 调度噪声影响。

复现命令见第 8 节。

---

## 2. 总体数据

### 2.1 前端耗时（hyperfine）

| 输入 | 行数 | 均值 ± σ | 扣除基线后 | 吞吐 |
|---|---|---|---|---|
| 最小程序（基线） | 1 | 5.6 ± 0.7 ms | — | — |
| `perf_suite.aura` ×1 | 394 | **42.5 ± 7.2 ms** | 36.9 ms | 10.7k 行/s |
| ×2（拼接改名副本） | 789 | 81.4 ± 15.1 ms | 75.8 ms | 10.4k 行/s |
| ×4 | 1579 | 167.9 ± 32.5 ms | 162.3 ms | 9.7k 行/s |
| ×8 | 3159 | 344.8 ± 58.0 ms | 339.2 ms | 9.3k 行/s |
| ×16 | 6319 | 723.2 ± 105.7 ms | 717.6 ms | 8.8k 行/s |

每翻倍耗时 ×2.05～×2.14，接近线性、略有超线性（α≈1.06）。固定开销 5.6 ms（启动 + 加载/解析内置 `.aurai`）约占单次编译的 13%。

### 2.2 全流程（默认 `-G0`）

| 阶段 | 均值 | 占比 |
|---|---|---|
| `aurac` 全流程 | 5.188 ± 0.167 s | 100% |
| 其中 g++ 单独编译生成的 .cpp | 5.078 ± 0.152 s | **97.9%** |
| 其中 aurac 前端 | ≈0.11 s | ≈2.1% |

产物：86.5 KB C++ 源码 → 7.55 MB 可执行文件。

### 2.3 资源占用

| 指标 | ×1 前端 | ×16 前端 | 全流程 |
|---|---|---|---|
| 峰值 RSS | 8.0 MB | 20.6 MB | 334 MB（g++ 主导） |
| task-clock | 37.8 ms | 589 ms | — |
| minor page faults | 474 | 4953 | 110236 |
| 上下文切换 / CPU 迁移 | 0 / 0 | 0 / 0 | 35 / — |

### 2.4 指令数（callgrind，×1）

- 总计 **176,262,542 Ir**（≈176.3M 条指令，394 行 → 平均 447k 指令/行）。
- 按文件的自耗（self）分布，**libstdc++ 头文件占绝对大头**：

| self Ir | 占比 | 文件 |
|---|---|---|
| 31.89M | 18.09% | `???`（libstdc++，主要是 `__dynamic_cast`，无调试信息） |
| 31.82M | 18.05% | `bits/basic_string.h` |
| 11.08M | 6.29% | `tuple` |
| 11.00M | 6.24% | `strcmp-avx2.S` |
| 8.73M | 4.95% | `bits/move.h` |
| 8.61M | 4.89% | `bits/unique_ptr.h` |
| 8.56M | 4.85% | `variant` |
| 6.62M | 3.76% | `bits/stl_vector.h` |
| 4.86M | 2.76% | `src/Lexer.cpp` |
| 4.46M | 2.53% | `malloc` |
| 4.01M | 2.28% | `bits/char_traits.h` |

> 说明：`-O0` 不会内联 `string::size/_M_data`、`unique_ptr::get` 等，因此 Debug 下这些模板开销量被显著放大。**结构性热点（分派、遍历、重复解析）在 Release 下依然存在**，但绝对比例会下降（Release 对比见第 7 节）。

---

## 3. 函数级热点（inclusive，callgrind）

| 占比 | 函数 | 位置 |
|---|---|---|
| 98.70% | `main` → `runMain` | [main.cpp](file:///workspace/work/compiler/code/src/main.cpp#L915-L972) |
| 84.15% | `compileSingleFile`（第二次完整编译） | [main.cpp](file:///workspace/work/compiler/code/src/main.cpp#L206-L417) |
| 50.36% | `Parser::parseBinaryLevel`（递归） | [ExprParser.cpp](file:///workspace/work/compiler/code/src/Parser/ExprParser.cpp#L94-L121) |
| 31.53% | `CodeGenerator::genExpr` | [ExprGen.cpp](file:///workspace/work/compiler/code/src/CodeGen/ExprGen.cpp#L232-L330) |
| 29.05% | `CodeGenerator::generate` | [CodeGen.cpp](file:///workspace/work/compiler/code/src/CodeGen/CodeGen.cpp) |
| 23.94% | `CodeGenerator::genDecl` | [CodeGen.cpp](file:///workspace/work/compiler/code/src/CodeGen/CodeGen.cpp) |
| 22.55% | `forEachExprChild`（槽级 AST 遍历） | [AstWalk.h](file:///workspace/work/compiler/code/src/AST/AstWalk.h#L70-L150) |
| 21.90% | `genFunDecl` | [DeclFun.cpp](file:///workspace/work/compiler/code/src/CodeGen/DeclFun.cpp) |
| 20.49% | `genBlock` | [StmtGen.cpp](file:///workspace/work/compiler/code/src/CodeGen/StmtGen.cpp) |
| 19.93% | `TreeWalker::exprSlot`（`#const` 展开） | [ExpandConst.cpp](file:///workspace/work/compiler/code/src/Module/ExpandConst.cpp#L164-L183) |
| 19.25% | `CompilationDriver::expandSingleFile` | [CompilationDriver.cpp](file:///workspace/work/compiler/code/src/Module/CompilationDriver.cpp) |
| 18.22% | `Lexer::scanAll`（被调用 **3 次**） | [Lexer.cpp](file:///workspace/work/compiler/code/src/Lexer.cpp) |
| 16.82% | `std::function<...>::operator()` | `bits/std_function.h` |
| 12.24% | `SemAnalyzer::analyze` | [SemAnalyzer.cpp](file:///workspace/work/compiler/code/src/Sema/SemAnalyzer.cpp) |
| 10.45% | `Parser::parse` | [Parser.cpp](file:///workspace/work/compiler/code/src/Parser/Parser.cpp) |

**exclusive 前五**：`__dynamic_cast` 7.00%、`strcmp_avx2` 6.24%、`__do_dyncast` 5.91%+1.72%、`string` 系列 ≈8%。
即 **RTTI 分派 ≈14.6% + 字符串比较/哈希 ≈6.2%**，是前端最底层的两个开销源。

---

## 4. 热点代码逐处分析

### 4.1 表达式分派：20 多个 `dynamic_cast` 的线性长链（RTTI ≈14.6%）

语义分析和代码生成每访问一个表达式节点，都要从链头逐个 `dynamic_cast` 试到匹配类型。
`genExpr` 和 `inferExpr` 各有一份几乎相同的长链，每个节点平均要失败十几次 RTTI。

[ExprGen.cpp:246-330](file:///workspace/work/compiler/code/src/CodeGen/ExprGen.cpp#L246-L330)：

```cpp
if (isCoroutine) {
    if (auto* id = dynamic_cast<const Identifier*>(&expr)) { ... }
}
if (auto* e = dynamic_cast<const IntLiteral*>(&expr))   return genIntLiteral(*e);
if (auto* e = dynamic_cast<const FloatLiteral*>(&expr)) return genFloatLiteral(*e);
if (auto* e = dynamic_cast<const StringLiteral*>(&expr))return genStringLiteral(*e);
if (auto* e = dynamic_cast<const BoolLiteral*>(&expr))  return genBoolLiteral(*e);
if (dynamic_cast<const NoneLiteral*>(&expr))            return genNoneLiteral();
if (auto* e = dynamic_cast<const Identifier*>(&expr))   return genIdentifier(*e, c);
if (auto* e = dynamic_cast<const ListExpr*>(&expr))     return genListExpr(*e, isCoroutine, c);
if (auto* e = dynamic_cast<const RecordExpr*>(&expr))   return genRecordExpr(*e, isCoroutine, c);
// ... 一直到 MethodCall / MemberAccess / Index / Fun / Match ...
```

[ExprInfer.cpp:42-77](file:///workspace/work/compiler/code/src/Sema/Checker/ExprInfer.cpp#L42-L77) 是同一模式的另一份：

```cpp
if (auto* e = dynamic_cast<const IntLiteral*>(&expr))       result = inferIntLiteral(*e);
else if (auto* e = dynamic_cast<const FloatLiteral*>(&expr)) result = inferFloatLiteral(*e);
else if (auto* e = dynamic_cast<const StringLiteral*>(&expr))result = inferStringLiteral(*e);
// ... 约 25 个分支 ...
```

同类长链还出现在 `ExpandConst::exprSlot`（见 4.3）、`StmtGen::genStmt` 等。

**建议**：在 `ASTNode` 里加一个 `NodeKind` 枚举（或虚函数 `kind()`），用 `switch` 一次分派；
`dynamic_cast` 只保留在真正需要跨类型转换的地方。RTTI 14.6% 大部分可回收。

---

### 4.2 AST 遍历：每个节点一次 `std::function` 间接调用（≈17%）

[AstWalk.h:35-56](file:///workspace/work/compiler/code/src/AST/AstWalk.h#L35-L56) 的槽遍历把回调类型擦除成 `std::function`
（且以 `const std::function&` 形参传递）：

```cpp
inline void visitExprSlot(std::unique_ptr<ASTNode>& slot,
                          const std::function<void(std::unique_ptr<ASTNode>&)>& fn) {
    if (slot) fn(slot);
}

inline void visitBlockSlot(std::unique_ptr<BlockStmt>& slot, ... ) {
    if (!slot) return;
    std::unique_ptr<ASTNode> proxy(slot.release());
    fn(proxy);
    slot.reset(dynamic_cast<BlockStmt*>(proxy.release()));   // 又一次 RTTI
}
```

`ExpandConst.cpp:308-318` 的调用点每次遍历都创建一个捕获 `this` 的 lambda：

[ExpandConst.cpp:308-318](file:///workspace/work/compiler/code/src/Module/ExpandConst.cpp#L308-L318)：

```cpp
void exprChildren(std::unique_ptr<ASTNode>& slot) {
    forEachExprChild(*slot, [this](std::unique_ptr<ASTNode>& child) {
        if (!child) return;
        if (dynamic_cast<BlockStmt*>(child.get()) != nullptr) {
            std::unique_ptr<BlockStmt> tb(dynamic_cast<BlockStmt*>(child.release()));
            onVisit(*tb);
            blockBody(*tb);
            child = std::move(tb);
            return;
        }
        ...
```

**建议**：`forEachExprChild` 模板化回调类型（`template<class F> void forEachExprChild(..., F&& fn)`），
让编译器内联并消除 `std::function` 构造/间接调用；Block 代理可先用 `kind()` 判断再 `static_cast`。

---

### 4.3 `#const` 展开：无条件的全树遍历（19.3%）

[ExpandConst.cpp:164-183](file:///workspace/work/compiler/code/src/Module/ExpandConst.cpp#L164-L183) 对**每个表达式槽**依次做多次 RTTI 判定：

```cpp
void exprSlot(std::unique_ptr<ASTNode>& slot) {
    if (!slot) return;
    onVisit(*slot);
    if (stopSubtree(*slot)) return;
    if (dynamic_cast<MetaValueRefExpr*>(slot.get())) { ... return; }
    if (dynamic_cast<TypeExpr*>(slot.get())) return;
    if (const auto* eb = dynamic_cast<EvalBlockExpr*>(slot.get())) { ... return; }
    if (auto* mc = dynamic_cast<MetaCallExpr*>(slot.get())) { ... }
    ...
```

即使源文件里一个 `#` 都没有（`perf_suite.aura` 就是如此），这一整套 `CompilationDriver::expandSingleFile`
仍会完整走一遍 AST（19.25%）。**建议在入口做一次 token 级 `#` 预扫描，无编译期语法时直接短路**。

---

### 4.4 入口把整个文件完整解析了两遍（≈14.7%）

`runMain` 为了判断“有没有用户模块 import”，先 `readFile → Lexer → Parser::parse` 解析**整个文件**
（[main.cpp:942-967](file:///workspace/work/compiler/code/src/main.cpp#L942-L967)）；
随后 `compileSingleFile` 又完整做一遍（[main.cpp:211-220](file:///workspace/work/compiler/code/src/main.cpp#L211-L220)）：

```cpp
// runMain：预检查
std::string source = Aura::readFile(opts.inputPath);
Aura::Lexer lexer(source);
auto tokens = lexer.scanAll();
Aura::Parser parser(std::move(tokens), diag);
auto program = parser.parse();            // ← 完整解析（含全部函数体）
...
// compileSingleFile：再来一遍
std::string source = Aura::readFile(opts.inputPath);
Aura::Lexer lexer(source);
auto tokens = lexer.scanAll();
Aura::Parser parser(std::move(tokens), diag);
auto program = parser.parse();
```

callgrind 数据：`runMain` 173.98M Ir，`compileSingleFile` 148.32M → **预检查占 25.7M（14.7%）**；
`Lexer::scanAll` 被调用 3 次（主文件 2 次 + 内置 `io.aurai` 1 次）也印证了重复解析。

**建议**：把第一次解析的 `Program` 直接传给 `compileSingleFile` 复用；或预检查只做“跳过函数体”的声明级扫描
（`ModuleManager::scanAll` 已有此能力）。

---

### 4.5 符号查找：`std::map<std::string>` 逐层 `find` + `strcmp`（6.2%）

[SymbolTable.cpp:35-49](file:///workspace/work/compiler/code/src/Sema/SymbolTable.cpp#L35-L49)：

```cpp
Symbol* Scope::lookupLocal(const std::string& name) const {
    auto it = symbols_.find(name);          // std::map<string, Symbol>：O(log n) + 字符串比较
    if (it != symbols_.end()) return const_cast<Symbol*>(&it->second);
    return nullptr;
}

Symbol* Scope::lookup(const std::string& name) const {
    const Scope* scope = this;
    while (scope) {
        auto* sym = scope->lookupLocal(name);   // 逐层向上
        if (sym) return sym;
        scope = scope->parent();
    }
    return nullptr;
}
```

每个标识符都要走作用域链，每层一次红黑树查找 + `strcmp`。
**建议**：`unordered_map` + 预计算哈希 / 异构查找（`string_view` 键），或作用域链扁平化缓存。

---

### 4.6 `safeName`：每次调用都查一个约 70 个字符串的静态集合

[CodeGen.cpp:1158-1177](file:///workspace/work/compiler/code/src/CodeGen/CodeGen.cpp#L1158-L1177)：

```cpp
std::string CodeGenerator::safeName(const std::string& name) {
    static const std::unordered_set<std::string> cppKeywords = { /* ~70 个 */ };
    if (cppKeywords.contains(name)) return name + "_";   // 每次标识符输出都做一次哈希查找
    return name;
}
```

`static` 初始化只在首次发生，但之后每个标识符（含生成的临时名）都要查一次哈希表并构造 `std::string` 返回值。
量级小于前几项，但属于“每 token 都做”的固定成本。**建议**：关键字判断改为长度分桶的静态完美哈希，
或返回 `string_view` / 只在必要时改名。

---

### 4.7 Lexer 字符级访问（Debug 下被放大）

[Lexer.cpp:285-309](file:///workspace/work/compiler/code/src/Lexer.cpp#L285-L309)：

```cpp
char Lexer::advance() {
    if (atEnd()) return '\0';
    char c = source_[pos_++];
    if (c == '\n') { curPos_.line++; curPos_.col = 1; }
    else { curPos_.col++; }
    return c;
}
char Lexer::peek() const { if (atEnd()) return '\0'; return source_[pos_]; }
bool Lexer::atEnd() const { return pos_ >= source_.size(); }
```

`atEnd/peek/advance` 是词法热路径（`Lexer.cpp` self 4.86M Ir，2.76%）。
Debug 下 `atEnd()`、`size()` 不内联，函数调用开销被放大；Release 会显著改善。
可做的低成本改进：成员缓存 `size_`、`atEnd` 用 `pos_ < size_`、`peek` 返回 `unsigned char` 避免符号扩展。

---

### 4.8 `escapeStringLiteral` 逐字符 `+=`

[ExprGen.cpp:18-31](file:///workspace/work/compiler/code/src/CodeGen/ExprGen.cpp#L18-L31)：

```cpp
std::string out;
out.reserve(s.size() + 8);
for (char c : s) {
    switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        // ...
        default:   out += c;      // 每个普通字符一次 push_back
    }
}
```

单个字符 `+=` 无法批量；可先统计/按段 `append`（原文片段 + 转义替换），或直接写入输出流。属小项。

---

## 5. 优化优先级建议

| 优先级 | 优化项 | 位置 | 预估收益（前端） | 风险 |
|---|---|---|---|---|
| P0 | 消除入口重复解析（复用 `Program`） | [main.cpp:942](file:///workspace/work/compiler/code/src/main.cpp#L942-L967) | **≈15%** | 低 |
| P0 | `#const` 展开 pass 无 `#` 时短路 | [ExpandConst.cpp](file:///workspace/work/compiler/code/src/Module/ExpandConst.cpp) | **≈19%**（本测试完全无 `#`，可全免） | 低 |
| P1 | `NodeKind` 替代 dynamic_cast 长链 | [ExprGen.cpp:275](file:///workspace/work/compiler/code/src/CodeGen/ExprGen.cpp#L275-L330)、[ExprInfer.cpp:45](file:///workspace/work/compiler/code/src/Sema/Checker/ExprInfer.cpp#L45-L73) | **≈10–15%** | 中 |
| P1 | `forEachExprChild` 模板化，去掉 `std::function` | [AstWalk.h:35](file:///workspace/work/compiler/code/src/AST/AstWalk.h#L35-L56) | ≈5–10% | 中 |
| P2 | 符号表换 `unordered_map` / `string_view` 键 | [SymbolTable.cpp:35](file:///workspace/work/compiler/code/src/Sema/SymbolTable.cpp#L35-L49) | ≈4–6% | 低 |
| P3 | 关键字表改静态完美哈希 | [CodeGen.cpp:1158](file:///workspace/work/compiler/code/src/CodeGen/CodeGen.cpp#L1158-L1177) | ≈1–2% | 低 |
| P3 | Lexer 缓存 `size_` / 无符号 `peek` | [Lexer.cpp:285](file:///workspace/work/compiler/code/src/Lexer.cpp#L285-L309) | Debug 明显，Release 小 | 低 |

> P0 两项互不冲突，合计可去掉前端约 1/3 的工作量；P1 两项针对 RTTI 与间接调用，是结构性收益。
> 注意：全流程 97.9% 的时间在 g++，以上优化只影响那 2.1%；若目标是“整体编译更快”，
> 更应关注 **生成代码的规模/复杂度** 和 **是否缓存 g++ 目标文件**，而不是继续压前端。

---

## 6. 正确性顺带观察

- `aurac` 在 Linux 上成功编译 `perf_suite.aura`，产物跑完 24 行并输出 `=== ALL BENCHMARKS DONE ===`。
- 但输出 `[P12 syncfor] acc=0`（按语义预期为 108），`sync for` 内的写入疑似丢失，建议单独排查（与本次性能结论无关）。

---

## 7. Release（`-O2`）对比

Release 构建（`build-rel`，`-O2 -DNDEBUG`，无 `-g`，故只有指令总数、无行级注解）：

| 指标 | Debug `-O0` | Release `-O2` | 提升 |
|---|---|---|---|
| 基线（最小程序） | 5.6 ± 0.7 ms | 1.5 ± 0.2 ms | 3.7× |
| `perf_suite` ×1 前端 | **42.5 ± 7.2 ms** | **10.7 ± 0.3 ms** | **4.0×** |
| ×2 | 81.4 ms | 19.6 ms | 4.2× |
| ×4 | 167.9 ms | 50.8 ms | 3.3× |
| ×8 | 344.8 ms | 91.4 ms | 3.8× |
| ×16 | 723.2 ms | 190.1 ms | 3.8× |
| 前端吞吐（×1，净值） | 10.7k 行/s | **42.8k 行/s** | 4.0× |
| 全流程（含 g++） | 5.188 s | 5.228 s | ≈1.0×（g++ 主导） |
| callgrind 指令数（×1） | 176.3M Ir | **60.7M Ir** | 2.9× |
| 峰值 RSS（×1 / ×16） | 8.0 / 20.6 MB | 7.5 / 20.1 MB | ≈持平 |

Release 下 `string`/`unique_ptr`/`Lexer` 等 Debug 放大项如预期消失（指令数降 2.9×），
但**结构性问题不变**：RTTI 长链、`std::function` 遍历、`#const` 全树 pass、入口重复解析依然存在，
只是绝对占比被压缩。因此第 5 节的 P0（重复解析、`#const` 短路）在 Release 下仍是收益最高的两项；
按 Release 10.7 ms 估算，仅“去掉第二次完整解析”即可省约 1.5 ms（≈14%）。

> 备注：Release 版 `x1 = 10.7 ms` 已接近 hyperfine 的测量下限（基线 1.5 ms），
> 单次数字受 VM 调度影响，趋势比绝对值更可信。

---

## 8. 复现命令

```bash
# 构建（Debug，项目默认）
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j 2

# 前端计时（-S：只生成 C++，不调 g++）
hyperfine --warmup 3 --runs 30 \
  './build/aurac /path/to/perf_suite.aura --cpp /tmp/out.cpp -S'

# 全流程计时
hyperfine --warmup 1 --runs 3 \
  './build/aurac /path/to/perf_suite.aura --cpp /tmp/out.cpp'

# 内存 / 缺页
/usr/bin/time -v ./build/aurac /path/to/perf_suite.aura --cpp /tmp/out.cpp -S

# 软件计数器（VM 内硬件计数器不可用）
perf stat -e task-clock,context-switches,page-faults,minor-faults,major-faults \
  ./build/aurac /path/to/perf_suite.aura --cpp /tmp/out.cpp -S

# 指令级热点
valgrind --tool=callgrind --callgrind-out-file=/tmp/cg.out \
  ./build/aurac /path/to/perf_suite.aura --cpp /tmp/out.cpp -S
callgrind_annotate --auto=yes --threshold=85 /tmp/cg.out
```

## 9. 附注：为在 Linux 构建所做的两处适配

1. [CMakeLists.txt](file:///workspace/work/compiler/code/CMakeLists.txt#L1-L19)：`cmake_minimum_required` 4.1 → 3.20；
   硬编码的 MSYS2 编译器路径改为仅在 `WIN32` 下设置。
2. [runtime/builtin/io.cpp:15-18](file:///workspace/work/compiler/code/runtime/builtin/io.cpp#L15-L18)：`event_loop.h` 的 include
   原来被 `#ifdef _WIN32` 包住，但 Linux 也使用 `EventLoop::schedule`，改为无条件包含（`win_iocp.h` 仍仅 Windows）。

两处都在解压后的工作副本中完成，未改动你的原始压缩包。

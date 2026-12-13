---
type: bug_report
module: src/Sema（内置桥接方法的调用校验）
sub_module: `...` 体声明的实参类型校验
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 plan/CT_BUGS_REPORT.md BUG-F（Lead 复核确认 + 补设计依据）
related_issues:
  - bug-162..165（同批外审）
tags:
  - sema
  - builtin
  - argument-check
  - diagnostics
---

# [x] bug-162 —— builtin `...` 桥接方法跳过实参类型检查，传错类型直达 g++

> **一句话摘要**：`builtins/*.aurai` 里所有以 `...` 结尾的桥接方法在 Sema 阶段**完全不校验实参类型**
> ⇒ 传错类型不报 Aura 诊断，直接生成坏 C++，用户拿到的是 `invalid conversion from 'int' to 'GcString*'`。

## 1. 现象（Lead 实测，当前 HEAD）

`builtins/io.aurai:21` 声明的是 `fun (self Io) println(msg: string) ...` —— **形参就是 `string`**。

```aura
fun main(io: Io) {
    io.println(5)      // g++: invalid conversion from 'int' to 'aura_rt::GcString*'
}
```

同类 7 例全部 Sema 静默、全部 g++ 失败：
`io.println(5)` / `io.println(true)` / `io.println(rec)` / `io.println(any)` /
`io.file_exists(5)` / `io.write_file(5, 6)` / `reflect.collect(5)`。

**对照（用户函数正常）**：

```aura
fun takes_str(s: string) { }
let a: Any = 5
takes_str(a)        // ✅ Aura 诊断：argument type mismatch: expected 'string', got 'Any<int>'
```

## 2. 根因

- 普通 `fun` 的实参校验在 `src/Sema/Checker/CallInfer.cpp`。
- `...` 体（`MethodDecl::hasCppImpl` / .aurai 桥接）被当成 extern，**实参校验分支被跳过**
  ⇒ 类型错误一路下发到 CodeGen，再由 g++ 暴露。
- 判定依据（设计侧）：`io.aurai` 的 `println(msg: string)` 没有任何 Any/泛型逃逸口
  ⇒ `println(5)` 在语言层就是类型错误，Sema 必须拦。

## 3. 影响范围

- **受影响**：所有 `builtins/*.aurai` 的 `...` 方法（`io.*`、`reflect.*`、`path.*`、`math.*`…）。
- **不受影响**：用户 `fun`（校验正常）；`...` 方法在**实参类型正确**时的调用（正常）。

## 4. 修复方向（按设计裁定，非报告原建议）

**Sema：让 `...` 桥接方法的调用复用普通 `fun` 的实参校验路径**（`CallInfer` 的同一段比对），
而不是另写一套或跳过。**禁止**在 CodeGen 侧补类型检查（那是第二份判据）。

### 4.1 实测修正的根因位置（2026-12-13，f15-impl）

比初版定位更精确：缺陷**不在 `...` 体本身**，而在
`src/Sema/Checker/CallInfer.cpp:1092-1135` 的**内置方法分支**——对非 record 字面量实参
只做「带期望的类型推断」，**从不调用 `isAssignable` 比对**。修法即在此处复用
`isAssignable`（文案与 `checkCallArgs` 逐字同源）。

## 4.5 设计裁定：`io.println` **只收 `string`**（2026-12-13，Lead）

开启校验后暴露 11 个既有测试用例（`io.println(<int 变量>)`）与 `READMEs/08` 的 8 处示例。
需要裁定「println 是否该接受非 string」。**裁定：拒绝（保持 `string`）**，证据链按硬度排序：

| # | 证据 | 含义 |
| :-- | :-- | :-- |
| 1 | `builtins/io.aurai:21` `fun (self Io) println(msg: string) ...` | **实现签名**——最硬 |
| 2 | `READMEs/13-io-api.md:6` `// --- io.println(value: string) ---` | io 的**权威 API 文档** |
| 3 | `READMEs/07-methods-interfaces.md:267,285` `io.println(str(i))` | 同一文档的正确写法 |
| 4 | `example/used/1..6` + `example/test.aura` 全用 `str()` | 真实代码惯例 |
| 5 | `READMEs/08-control-flow.md` 的 8 处 int 直传（`:27 :39 :44 :48 :52 :57 :62 :65`） | **孤例**（旧示例） |

**为什么否掉「加重载 / 吃 Any」**：那会让 `str()` 这一整条显式转换设计失去意义，且属于
**凭空增加语言能力**；而修 11 处测试 + 8 处文档只是让它们回到本来就该有的写法。

**授权范围**（严格的）：只改那 11 处测试断言（`println(x)` → `println(str(x))`）与
`READMEs/08` 的 8 处示例；其它测试断言、其它 README 一行不动。
这**不是**「为变绿改测试」，是修掉测试自身的语法错误——那些测试的意图是 for-in / channel /
spawn 语义，打印方式与意图无关，覆盖率不损失。

## 5. 复现件

`scripts/_ct2_probe/ct_f_println_int.aura`（`io.println(5)`）。

## 6. 回归清单

- [x] `io.println(5)` 报清晰的 Aura 诊断（argument type mismatch）
- [x] `io.println("ok")` / `io.println(str(x))` 仍正常
- [x] `reflect.collect("X")` 等正确调用不受影响
- [x] `aura_tests` 基线不降、md5 22/22、`used/1..6` 6/6

## 7. 设计裁定：println 只收 string（证据链）

2026-12-13 开启校验后暴露 11 个既有 Sema 用例与 `READMEs/08` 的 8 处示例用了
`io.println(<int>)`。Lead 按硬度排序的裁定为**方案 A（Sema 拒绝，println 只收 string）**：

1. **`builtins/io.aurai:21`** `fun (self Io) println(msg: string) ...` —— 实现签名，最硬；
2. **`READMEs/13-io-api.md:6`** `// --- io.println(value: string) ---` —— io 权威 API 文档；
3. **`READMEs/07-methods-interfaces.md:267,285`** 用 `io.println(str(i))` —— 同库正确写法；
4. **`example/used/1..6` + `example/test.aura`** 真实代码全部 `str()`（实测 aurac=0 / 6/6 绿）；
5. `READMEs/08-control-flow.md` 的 8 处 int 直传是**孤例**（旧示例）；`str()` 是 Aura 的
   显式转换标准做法——若 println 吃 int/Any，`str()` 整条设计即失去意义。

⇒ 方案 B（改 `io.aurai` 加 int 重载 / 吃 `Any`）会**凭空增加语言能力**；
A 只是让 11 处测试与 8 处文档回到本该有的写法，**不是**「为变绿改测试」。

## 8. 修复记录（2026-12-13）

### 8.1 根因确认（比初版笔记更精确）

初版笔记归因为「`...` 体（`hasCppImpl`）被当成 extern ⇒ 实参校验分支被跳过」。**实测并非如此**：

- `builtins/*.aurai` 的 `fun (self Io) xxx(...) ...` 是 **MethodDecl**，经
  `BuiltinRegistry::doLoadAurai` 注册进 `methods_`（不是 `functions_`）；
- 调用点在 `src/Sema/Checker/CallInfer.cpp` 的 `inferMethodCall` **内置方法分支**
  （`if (!typeKey.empty())`，原 `:1092-1135`）：它对每个实参只做

  ```cpp
  (void)inferExpr(*e.args[ai], formal);   // 只用形参当「期望类型」推断
  ```

  **从不调用 `isAssignable` 比对** ⇒ 类型错误一路下发 CodeGen，再由 g++ 暴露。

即：不是「显式跳过 `...`」，而是**这条路径从一开始就只推断不校验**（影响所有内置方法，
不限 `...` 桥接）。`hasCppImpl` 只影响调用图/接口实现检查等，与本缺口无关。

### 8.2 修法（复用同一段比对）

在 `CallInfer.cpp` 内置方法分支的实参循环后，新增一段校验：

- 判据复用 `isAssignable`（`Assignability.cpp`），文案与 `checkCallArgs` **逐字同源**：
  `argument type mismatch: expected 'X', got 'Y'`；
- 形参 SemType 复用既有 `semTypeFromBuiltinParam`（`CanonicalPropagation.cpp:34`）；
- **未**在 CodeGen 侧补任何类型检查（那会是第二份判据）。

⚠️ **必须重载感知**（本次实测踩到）：`BuiltinRegistry::findMethod` 只返回注册顺序第一个
候选，而 `string.append` 有 4 个重载（`GcString*` / `int` / `float` / `bool`）⇒ 单候选校验
把合法的 `s.append(7)` 误判成 `expected 'string', got 'int'`。
修法：收集所有 `(typeKey, method, argc)` 匹配的候选，语义 =「**存在某个候选使其实参全部
可赋值**」；全不匹配时才报第一个候选的错误。

⚠️ 形参不可解析（`"T"` 提取不到元素 / 未知类型名）⇒ 该位跳过，保持既往「无标注即跳过」
语义，不误伤泛型容器方法；实参 `inferredType` 为空（推断已失败）⇒ 跳过，不级联。

### 8.3 Any 实参语义（`../../plan/done/reflect-any-design.md` §1.2）

由 `isAssignable` 的 Any 分支（`Assignability.cpp:23-25`：source 是 Any 时，inner 非空则
按 inner 判）承载，实测符合要求：

| 代码 | 结果 |
| :-- | :-- |
| `let a: Any = "x"; io.println(a)` | 编过，运行输出 `x`（A1 静态 inner=string） |
| `let b: Any = 5; io.println(b)` | `error: argument type mismatch: expected 'string', got 'Any<int>'` |

### 8.4 探针实测

| 探针 | 修复前 | 修复后 |
| :-- | :-- | :-- |
| `scripts/_ct2_probe/ct_f_println_int.aura` | g++ `invalid conversion from 'int' to 'aura_rt::GcString*'` | `error: argument type mismatch: expected 'string', got 'int'` |

正控（`scripts/_tmp/t7/ok_builtin_calls.aura`）：`io.println("ok")`→`ok`、`str(5)`→`5`、
`xs.append(3)` → `len()`=3、`s.slice(0,2)`→`he`、`s.len()`→5 全绿。

### 8.5 既有违规用例（11 处测试 + 8 处文档，已按裁定订正）

**形态高度统一：`io.println(<int 变量>)`**，无其它变体。

| 测试 | 原语句 |
| :-- | :-- |
| `SemaSpawn.SyncForMax` | `sync for(max = 2) x in a { io.println(x) }`（a=[1,2,3]）|
| `SemaIterator.FromFunctionGenerator` | `for v in countdown { io.println(v) }` |
| `SemaIterator.RangeOneArg` / `TwoArgs` / `ThreeArgs` | `for i in range(...) { io.println(i) }` |
| `SemaControlFlow.ForRange` | `for i in range(1,5) { io.println(i) }` |
| `SemaControlFlow.ForList` | `for x in [1,2,3] { io.println(x) }` |
| `SemaControlFlow.ForChannel` | `for v in ch { io.println(v) }`（`channel<int>`）|
| `SemaControlFlow.SyncForValid` | `sync for x in a { io.println(x) }` |
| `SemaChannel.AnnotatedForIn` | `for v in ch { io.println(v) }`（`channel<int>`）|
| `SemaChannel.SyncChannelForInInThread` | `for val in ch { io.println(val) }`（`sync.Channel<int>`）|

处理：11 处测试改 `io.println(str(x))`（打印方式与这些用例的意图——for-in/channel/spawn
语义——无关，不损失覆盖率）；`READMEs/08-control-flow.md` 的 8 处示例（`:27 :39 :44 :48
:52 :57 :62 :65`）同步改 `str(...)`，`:71 io.println(ch)`（字符串遍历，ch 是 string）保留。
**未改动** 任何其它测试断言与 README 章节。

### 8.6 单测

`test/sema/test_sema_functions.cpp` +4：
`BuiltinBridgeMethodWrongArgType` / `BuiltinBridgeMethodValidArgs` /
`BuiltinBridgeMethodAnyStringInnerOk` / `BuiltinBridgeMethodAnyIntInnerRejected` /
`BuiltinBridgeMethodOverloadAware`（重载感知回归，锁死 `append(int/string/bool)` 不误伤）。

### 8.7 回归

`aura_tests` 2072 → **2086**（含 162/164/165 新增，见各笔记）；产物 md5 **22/22**；
`used/1..6` **6/6**；`example/test.aura` md5 不变且 aurac=0。

### 8.8 遗留（已知、未在本批处理）

- `test/sema/test_sema_iterator.cpp:39`（`ForInOnRecord`）同一形态（`for v in f { io.println(v) }`，
  v 是 `Iterator<int>` 元素 ⇒ int），但它**没被本次校验拦下**：`elemTypeOf` 对
  「record 显式 impl Iterator」不返回元素类型 ⇒ 循环变量类型是 `ErrorSemType` ⇒
  `isAssignable` 短路放行。属「校验覆盖不一致」，需补 for-in 元素类型推断或接受现状；
  超出本批授权，未改。
- CodeGen 的 bug-165 判据用 `findMethod`（第一个候选）。当前只有 `concat` 带 `cppDecl`
  且无重载，故正确；若将来「带 `cppDecl` 的方法出现重载」需按实参类型选候选。

---
**当前状态**：2026-12-13 已修复并验证

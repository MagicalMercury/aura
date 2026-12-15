---
type: bug_report
module: src/Sema（buildTypeMethods / importExports 的方法名查重表）
sub_module: `recordMethodNames_` 每模块 clear ⇒ 跨模块同名方法漏检，漏到 g++ 才炸
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 批 8（T4/L3）实施时已知的遗留；2026-12-13 Lead 写跨模块探针实测确认可触发
related_issues:
  - bug-184（批 6：CodeGen 作用域栈，非本条）
  - bug-182（批 5：let/const/fun 同层重名；方法位**刻意跳过**，正是本条的起点）
  - bug-190（泛型元数据约束，无关）
tags:
  - sema
  - diagnostic
  - cross-module
  - method
---

# [x] bug-194 —— 跨模块同名方法漏检（`recordMethodNames_` 每模块清空）

> **一句话摘要**：批 8（L3）给「同一 receiver 上同名方法声明两次」加了诊断，但查重表
> `recordMethodNames_` 在 `buildTypeMethods` 里**每模块 clear**，只覆盖**本模块声明**。
> 于是在**主模块给导入类型再声明一个同名方法**时，Sema 完全静默，漏到 g++ 才炸：
>
> ```
> error: definition of 'int32_t aura_mod_xlib::Pair::dup()' is not in namespace enclosing
>        'aura_mod_xlib::Pair' [-fpermissive]
> ```
>
> 这条错误比「重名」晦涩得多，用户根本猜不到病因。

## 1. 现象（实测，2026-12-13）

```aura
// scripts/_tmp/b11v/l3/xlib.aura
pub type Pair = { a: int }
pub fun (self Pair) dup() -> int { return 1 }
```

```aura
// scripts/_tmp/b11v/l3/xmain.aura
import "xlib.aura"
fun (self Pair) dup() -> int { return 2 }      // ← 同一个 receiver 上第二个 dup

fun main(io: Io) throws {
    let p: Pair = { a = 1 }
    io.println(str(p.dup()))
}
```

实测 `aurac` rc=1：

```
  compiled: xlib.aura
  compiled: xmain.aura
scripts/_tmp/b11v/l3out/xmain.aura.cpp:6:34: error: definition of
  'int32_t aura_mod_xlib::Pair::dup()' is not in namespace enclosing
  'aura_mod_xlib::Pair' [-fpermissive]
Compilation failed.
```

**Sema 阶段零诊断**（对比：同模块内 `u_t4_same_receiver_dup.aura` 会正确报
`duplicate method 'm' on type 'P'`）。

## 2. 根因

`DeclChecker.cpp:189`（`buildTypeMethods` 开头）：

```cpp
typeMethods_.clear();
recordMethodNames_.clear();   // 批 8 T4：同生命周期（每模块一遍）
```

- `typeMethods_` clear 是**必须的**（它只装本模块声明，供接口结构匹配）；
- `recordMethodNames_` clear 是批 8 **顺手对称**加的，但它语义上是**纯累积的查重表**，
  清空就把跨模块已存在的方法名丢了。
- 跨模块方法签名其实**已经在** `importedMethods_` 里（`SemAnalyzer.cpp:421-432` 由
  `importExports` 注入并按 `canonicalName` 分键，全程存活），只是**从未参与查重**。

## 3. 键一致性（决定性事实，已核实）

| 来源 | 键 |
| :-- | :-- |
| `recordTypeKey(receiverType)`（`DeclChecker.cpp:172`） | `RecordSemType::canonicalName`（或 `EnumSemType::canonicalName`） |
| `exports.methods` 的键（`SemAnalyzer.cpp:527`） | `rec->canonicalName` —— **同源** |

⇒ 无 alias 时 `importedMethods_` 的键**就是** `recordTypeKey` 的返回值，预填可直接用。

⚠️ **alias 陷阱**：`SemAnalyzer.cpp:422` 是
`qkey = alias.empty() ? key : (alias + "::" + key)`。若写成 `import math as m`，
`importedMethods_` 的键是 `m::Pair`，而 `recordTypeKey("Pair")` 返回 `math::Pair`
⇒ **键不一致，直接拿 `importedMethods_` 的键预填会漏掉 alias 场景**。

## 4. 两条可选修法

### 4.a 预填（推荐，最小侵入）

保留 clear，在 `buildTypeMethods` clear 之后**立刻**把导入的方法名填进查重表：

```cpp
typeMethods_.clear();
recordMethodNames_.clear();
// bug-194：跨模块已存在的方法名也要参与查重（导入类型可能在主模块被再加一个同名方法）
for (const auto& [key, sigs] : importedMethodNames_)   // ← 见下
    for (const auto& s : sigs) recordMethodNames_[key].insert(s.name);
```

为此需新增一个**用原始 `canonicalName` 作键**的表（绕开 alias 陷阱），
例如 `std::set<std::pair<std::string,std::string>> importedMethodNames_`：
在 `SemAnalyzer.cpp:421` 的循环里同时 `imgh.insert({key, s.name})`（注意用**未拼 alias 的 `key`**）。

### 4.b 干脆不清空

删掉 `recordMethodNames_.clear()`，让查重表全程累积。

- 好处：一处删除，语义上更像「纯累积查重表」。
- 风险：若同一模块被 analyze 两次（被 import 后又作入口），会**误报**自相重名。
  **采用前必须先实测**这条路径是否真的会重复 analyze。

## 5. 验收标准

| 探针 | 期望 |
| :-- | :-- |
| `scripts/_tmp/b11v/l3/`（跨模块同名 `dup`） | **Sema 报错**，诊断形如 `duplicate method 'dup' on type 'Pair'`，不再漏到 g++ |
| alias 版：`import "xlib.aura" as xl` + 同名方法 | 同样报错（验证 alias 陷阱已解） |
| 同模块内 `u_t4_same_receiver_dup.aura` | 维持既有诊断（不重复报两条） |
| `u_t4_diff_receiver.aura`（不同 receiver 同名） | 维持合法（`1` / `2`） |
| `u_t4_same_receiver_overload.aura` | 维持既有行为 |
| `ct_s_main` / 全部跨模块探针（`xm` ⇒ `114`） | 全部维持 |
| `aura_tests` | 2087/2087/0（新增单测另计） |
| md5 基线 | 零新增漂移（纯 Sema 诊断，不影响产物） |
| `example/test.aura` md5 | `5f1760a5a360f4139d176434775abddd` |

## 6. 备注

- 本条**不是**批 8 的回归：批 8 之前跨模块重名同样是漏到 g++（只是那时连同模块都漏）。
- 若 4.b 可行，则 L3 的三条遗留（同模块 / 跨模块 / alias）一次性收敛到「一张表都不清」，
  比 4.a 更干净 —— 但**必须先验证重复 analyze 不会误报**。

## 7. 修复记录（批 12，2026-12-13）

### 7.1 选型：**4.a 的实质 + 4.b 的形式**（融合，理由见下）

实际实现既不是纯 4.a 也不是纯 4.b，而是**与既有 `recordImplIfaces_` 完全同款**的模式：

> **删掉 clear（形式同 4.b）+ `importExports` 在 analyze 之前直写查重表（实质同 4.a）**

**关键实测依据（推翻了「4.b 只删 clear 就够」的假设）**：

| 证据 | 内容 |
| :-- | :-- |
| `main.cpp:553-575`（`runSemaModule`） | 每模块 `auto sema = std::make_unique<Aura::SemAnalyzer>(modDiag);` → `importExports(...)` → `(void)sema->analyze(*mod->ast);` → 交回 `moduleSemas` |
| ⇒ `recordMethodNames_` 是 **per-instance**（每模块一份），**analyze 只调一次** | **纯 4.b（只删 clear）完全无效**：主模块是全新实例，表本来就是空的，删了 clear 也还是空 —— 导入的方法名根本不在里面 |
| `DeclChecker.cpp:258-261`（既有 `recordImplIfaces_` 注释） | 项目**已有同款先例**：「不 clear —— `importExports` 在 `analyze` 之前已把依赖模块的 impls 注入本表……每模块一个 SemAnalyzer 且 analyze 只调用一次 ⇒ 无需清空」 |

⇒ 「同一模块被 analyze 两次 ⇒ 自己和自己重名误报」的路径**不存在**（per-instance + 单次 analyze），
4.b 的那条风险在本项目架构下是空集 —— 但它单独也不解决问题，必须配 importExports 直写。

### 7.2 改动（两处，零 CodeGen 改动）

| 文件:行 | 改动 |
| :-- | :-- |
| `src/Sema/Checker/DeclChecker.cpp`（`buildTypeMethods` 开头，原 :188-189） | **删除** `recordMethodNames_.clear();`，改为一段注释说明「不清空 + 为什么与 `recordImplIfaces_` 同款 + 为什么与 `typeMethods_.clear()` 不同」 |
| `src/Sema/SemAnalyzer.cpp`（`importExports` 的 `exports.methods` 循环内） | 在 `importedMethods_[qkey] = move(qsigs);` 之后加 `for (auto& s : sigs) recordMethodNames_[key].insert(s.name);` |

**🔴 最关键的实现细节（alias 陷阱）**：键必须用 **`key`**，**不是 `qkey`**。

```cpp
for (auto& [key, sigs] : exports.methods) {
    std::string qkey = alias.empty() ? key : (alias + "::" + key);   // ← alias 场景被改写
    ...
    importedMethods_[qkey] = std::move(qsigs);      // 既有：调用面用 qkey
    for (auto& s : sigs) recordMethodNames_[key].insert(s.name);   // ← 查重面必须用 key
}
```

理由：查重侧 `recordTypeKey()`（`DeclChecker.cpp:172`）返回的是 `RecordSemType::canonicalName`
（如 `xlib::Pair`），而 `key` 正是 `exports.methods` 的原始键（同源 = `canonicalName`）
⇒ 两边一致。若用 `qkey`（`xl::xlib::Pair`）预填，**别名导入场景会全部漏检**。

**这里不报错、只登记**：真正的诊断仍在 `buildTypeMethods` 的 `insert` 失败分支
⇒ 同一重名**只报一条**（红线 3）。重复 import 同一模块（多个 alias）时 `set::insert` 幂等。

### 7.3 验收（实测 stdout）

| 探针 | 期望 | 实际 |
| :-- | :-- | :-- |
| `scripts/_tmp/b11v/l3/xmain.aura`（无 alias，跨模块 `dup`） | Sema 报错 | ✅ `error: duplicate method 'dup' on type 'Pair'; ...`（**1 条**，定位 `xmain.aura:5:1`），不再出现 `not in namespace enclosing` |
| **alias 版探针** | 同样 Sema 报错 | ⚠️ **不可构造**，见 §7.4 |
| `u_t4_same_receiver_dup` | 维持既有诊断（一条） | ✅ **1 条** `duplicate method 'm' on type 'P'` |
| `u_t4_diff_receiver` | `1` / `2` | ✅ `1` / `2`（不同 receiver 同名仍合法） |
| `u_t4_same_receiver_overload` | 维持既有行为 | ✅ 2 条（duplicate + 既有 `expects 0 arguments`），与批 8 逐字一致 |
| `ct_s_main` | `9` | ✅ `9` |
| 跨模块 `scripts/_tmp/b10v/xm/` | `114`（box 单点） | ✅ `114`，box 只在 `xmlib.aura.h`（`box_defs=1`，其余 0） |
| `u_l1_view_param` / `b171_iface_direct` | `105` / `11` | ✅ 一致 |
| `aura_tests` | 2087 + 新增 | ✅ **2089 / 2089 / 0**（+2 条新用例） |
| `used/1..6` | 6/6 | ✅ ok=6 bad=0 |
| md5 | 17 pass / 5 漂移，`got` 逐字不变 | ✅ **17/5**，5 条 `got` 与批 10/11 **逐字相同** ⇒ 零新增漂移 |
| `example/test.aura` md5 | 未变 | ✅ `5f1760a5a360f4139d176434775abddd` |

### 7.4 ⚠️ alias 版探针为什么不可构造（实测，非推测）

试图用 `import "xlib.aura" as xl` + 同名方法验证 alias 陷阱，两条路都堵死：

| 写法 | 实测结果 |
| :-- | :-- |
| `fun (self xl.Pair) dup() -> int` | 解析器拒：`expected ')' after parameters (got ".")` —— **receiver 语法不接受限定名** |
| `fun (self Pair) dup() -> int`（裸名） | 裸名在 alias 导入下**不可见**：`fun peek(p: Pair)` 报 `error: undefined type 'Pair'` |

⇒ **alias 导入场景下，用户当前根本无法给导入类型声明方法**（这是语言能力边界，非本条漏检）。
而 `fun (self Pair) dup()` 这条本不该通过语法的写法之所以能溜到 CodeGen，是因为
**方法声明的 `receiverType` 不校验类型存在性**（`recordTypeKey` 返回空 ⇒ `buildTypeMethods`
里 `continue` 跳过，`declareDecl` 也不报 undefined）⇒ 已登记为**独立缺陷 bug-195**。

⚠️ alias 陷阱的**防御性选择（用 `key` 不用 `qkey`）仍然保留**：它才是与 `recordTypeKey`
同源的唯一自洽写法；将来若 receiver 支持限定名，这条直接就是对的。

### 7.5 新增单测（`test/sema/test_sema_modules.cpp`）

| 用例 | 断言 |
| :-- | :-- |
| `SemaModules.CrossModuleDuplicateMethodRejected` | `analyzeFile` 失败 + 含 `duplicate method 'dup' on type 'Pair'` + **`errorCount() == 1`**（不重复报） |
| `SemaModules.CrossModuleSameMethodNameDifferentReceiverOk` | `analyzeFile` **成功**（跨模块 + 不同 receiver 同名仍合法，防过度收紧） |

`aura_tests` 基线 **2087 → 2089**。

> **批 E3 备注（2026-12-15）**：E3 实施「不能给导入类型定义（裸）方法」后，本用例的
> 声明在更早处被 E3 拒绝（`cannot define a method on an imported type 'Pair'; define it
> in the type's own module`）⇒ **旧断言文案已被 E3 取代**，`test_sema_modules.cpp:288`
> 已按 Lead 裁定改为 E3 文案（`errorCount() == 1` 保留、测试名保留历史名）；
> 「跨模块同名方法查重」这条防线对本地类型仍有效，导入类型场景由 E3 统一拦截。
> `recordMethodNames_` 的跨模块预填本身保留不动。

### 7.6 遗留

1. **alias 场景不可构造**（§7.4）—— 语言能力边界，非本条的漏检；判据已按同源键写好，等
   receiver 支持限定名后自然生效。
2. **bug-195（新登记）**：方法声明的 `receiverType` 不校验类型存在性 ⇒ `fun (self 不存在的类型) m()`
   静默放行到 CodeGen 产出未限定/未声明的类型（g++ 一堆 `X does not name a type`）。
   这是本批发现的**独立缺陷**，判据面较广（泛型 receiver / 接口 receiver 都会让 `recordTypeKey`
   返回空），未在本批修。
3. `recordMethodNames_` 现在**全程累积**（per-instance）；若将来有「同一实例 analyze 多次」的
   新驱动，需重新评估（当前 `main.cpp:553-575` 保证单次）。

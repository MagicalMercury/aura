# feature-21 Phase 8 待裁定项（D1–D12）

> **用途**：`plan/feature-21-phase8.md` 的配套决策文档。每一项都写清**背景 / 实测证据 / 选项 / 后果 / 建议**，供主人逐项拍板。
> **相关文件**：`plan/feature-21-phase8.md`（实施稿）、`out.md`（v1 审查报告）、`question.txt` §13-26、`plan/enumerate初稿.md` §5。
> **行号基准**：2026-12-02 磁盘实测。

---

## D1：`reflect.Type.kind()` 要不要「改造成 enum」（`question.txt` #26）

> **主人裁定（2026-12-02）：选 A**（保持 `string`，只加 `"enum"`）。
> **重要澄清（回应主人「是不是 enum 太脆弱」）**：**不是 enum 本身脆弱**。enum 的 Parser / Sema / CodeGen / 深只读 / match 穷尽都已落地（1848 全绿，含 14 条深只读与 10+ 条 match 用例）。脆弱的是「**让 runtime 的 `Type::kind()` 返回 Aura 枚举**」这条**桥接**：`Type::kind()` 在 `runtime/builtin/reflect.cpp:79`，而 Aura 枚举类型由 CodeGen 生成（`DeclEnum.cpp:373-446`）⇒ runtime 要 include 生成代码 = 循环依赖。正是这个约束让 C/D 选项昂贵，不是 enum 实现本身有问题。

### D1.1 背景：主人确实说过，而且记录在两处

| 位置 | 原文 |
| :-- | :-- |
| `question.txt:10`（文件头附加） | 「§13 新增 enum 替换待定项（#26）——**你已实现 `enum type A = {...}`，部分 `string` 值域可替换，但成员名与关键字的冲突待确认**。」 |
| `question.txt:870` | `fun (self reflect.Type) kind() -> string ...   // ⚠️ 待 enum 替换（§13-26）` |
| `question.txt:891` | `kind` 值域：`"prim" \| "string" \| ... \| "fun"`（**⚠️ 待 enum 替换**） |
| `question.txt:976` | 「`enum` 已落地；**部分 `string` 值域可替换为 enum**（见 §13-26）」 |
| `question.txt:1035`（#26 正文） | 「**enum 替换**——`reflect.Type.kind()` / `Entry.kind` / `Target.kind` / `MountKind` 等固定值域可换成 enum」/「**待裁定**——需先确认「enum 成员名能否是关键字」（`string` / `union` / `interface` / `fun` 都是关键字）」 |
| `plan/enumerate初稿.md:206-214` | ```enum reflect.TypeKind { prim, string, array, optional, union, iterator, record, interface, generic_instance, fun, enum }``` |

**结论：这不是我临时发明的方向，是主人明确记录过的待定项。** plan v1 的 Q1 直接裁定「不采纳」是**越权**，本稿改为「列出可行性 + 由主人决定」。

### D1.2 实测证据 1：关键字冲突（#26 要确认的那件事）

**探针**：`scripts/enum_kw_variants.aura` + `scripts/enum_nonkw_variants.aura`，用 `build\aurac.exe` 直编。

| 成员名 | 是硬关键字？ | 实测 |
| :-- | :-- | :-- |
| `fun` | ✅ 硬关键字（`READMEs/02-lexical.md:18`） | ❌ `expected variant name in enum (got "fun")` |
| `interface` | ✅ 硬关键字 | ❌ `expected field name in record type (got "interface")` |
| `string` | 否（内置类型名，非关键字） | ✅ rc=0 |
| `prim` | 否 | ✅ rc=0 |
| `union` | 否 | ✅ rc=0 |
| `record` | 否 | ✅ rc=0 |
| `array` | 否 | ✅ rc=0 |
| `optional` | 否 | ✅ rc=0 |
| `iterator` | 否 | ✅ rc=0 |
| `generic_instance` | 否 | ✅ rc=0 |

**结论**：初稿的 11 个成员里，**只有 `fun` 和 `interface` 两个不可用**（2/11），其余 9 个可直接用。改名即可绕过（如 `func` / `iface`，或首字母大写 `Fun` / `Interface`）。

### D1.3 实测证据 2：架构障碍（比关键字严重得多）

`reflect.Type.kind()` 是 **runtime 的 C++ 实现**（`runtime/builtin/reflect.cpp:79`）：

```cpp
GcString* Type::kind() const { return GcString::make(kindNameOf(info)); }
```

而 Aura 的 `enum type TypeKind = {...}` 会由 **CodeGen 生成一个 C++ 结构体**（`DeclEnum.cpp:373-446` 的壳：`struct TypeKind { enum class _Tag; _Tag _tag; static const TypeKind Prim; ... }`）。

⇒ 若 `Type::kind()` 要返回 `TypeKind`，`runtime/builtin/reflect.cpp` 必须 `#include` **生成代码里的类型**。但依赖方向是「生成代码 → runtime」，反过来会**循环依赖**（runtime 先编译成静态库，生成代码再链接它）。

**可行的替代路径只有三条**（每条都有代价）：

| 路径 | 做法 | 代价 |
| :-- | :-- | :-- |
| B1 | `TypeKind` 的 C++ 定义**手写**在 `runtime/builtin/reflect.h`，Aura 侧在 `reflect.aurai` 里声明为**不透明类型** + 提供返回枚举常量的桥接函数 | Aura 侧无法写 `t.kind() == TypeKind.Record`（不透明类型无法构造常量）；需要新增 `TypeKind.Record()` 之类的工厂，等于重造枚举 |
| B2 | `kind()` 返回 **`int32_t` tag**（0..10 稳定码），Aura 侧用 `#const` 常量表比较 | 代码可读性差（`t.kind() == #KIND_RECORD`）；`#const` 是编译期值，跨模块常量表要另行导出 |
| B3 | `TypeKind` 定义在 `reflect.aurai`（真实 enum），`kind()` 在 C++ 侧返回 **int**，桥接层做 `static_cast` | 桥接要依赖生成类型的**名字与内存布局**（`struct TypeKind { _Tag _tag; }`），一旦 enum 壳布局变化即崩——**脆弱，不推荐** |

### D1.4 实测证据 3：`Entry.kind` / `Target.kind` 是**混合值域**，一个枚举装不下

| 方法 | 实际返回值（源码） | 值域 |
| :-- | :-- | :-- |
| `Type.kind()` | `kindNameOf(info)`（`reflect.cpp:79`） | 纯类型种类：`fun`/`type`/`record`/`interface`/`array`/`optional`/`union`/`prim`/（+`enum`） |
| `Entry.kind()` | `indexKind==1` 时同上；`indexKind==0` 时按 `SymbolInfo.kind` 映射 **`fun`/`method`/`ctor`/`builtin_fn`**（`reflect.cpp:99-113`） | **类型种类 + 符号种类**（两套值域混在一个方法里） |
| `Target.kind` | `declKindName(*rec.decl)`（`Evaluator.cpp:40-46`） | **声明种类**：`fun`/`method`/`record`/`interface`/`decl` |
| `MountKind` | **全仓 0 命中**（`src/`、`runtime/`、`builtins/`） | 不存在（`question.txt` 里的早期设想名词） |

**结论**：`Entry.kind` 与 `Target.kind` **不能**简单「加进同一个 `TypeKind` 枚举」——它们是不同维度的值域。要枚举化，必须拆成三个枚举（`TypeKind` / `EntryKind` / `DeclKind`），或者各自独立处理。

### D1.5 选项与后果

| 选项 | 做法 | 改动面 | 风险 | 是否符合 #26 |
| :-: | :-- | :-- | :-- | :-- |
| **A（推荐）** | **保持 `string`**，值域加 `"enum"`（10→11 项） | 5 个 kind 落点（plan S1）+ 文档 | 低 | ⚠️ 违背 #26 的「替换为 enum」，但保住架构 |
| **B（折中）** | `kind()` 保持 `string`；**新增** `kind_tag() -> int`（0..10 稳定码）+ 一张文档映射表 | A + 约 3 个文件 + 1 个新方法 | 低 | 🟡 部分满足（可枚举比较），但不是真 enum |
| **C（激进）** | 真改成 `enum type TypeKind`（D1.3 的 B1/B2/B3 路径） | `reflect.aurai` + `reflect.h/.cpp` + `BuiltinRegistry` + `Evaluator` + **所有既有 `kind()` 调用点** + 文档 | **高**（循环依赖 / 脆弱桥接 / 破坏既有 string 契约） | ✅ 完全满足 |
| **D** | `Entry.kind` / `Target.kind` 各自独立枚举（`EntryKind` / `DeclKind`） | 在 C 之上再加两套 | 高 | ✅ 但是 C 的 2–3 倍工作量 |

**建议**：**A（本阶段）**，把 C/D 记录为「#26 未做的原因 = runtime↔生成代码循环依赖」写进 `question.txt` 的对应位置（只读文档不回改，改写 `READMEs/17` 与 `feature-21` 的待定项）。若主人坚持要枚举式比较，选 **B**（改动可控，且不破坏 string 契约）。

**若主人选 C/D**：需要追加一个「runtime 枚举 ↔ Aura 枚举桥接」的设计（新机制），Phase 8 的工期估计从 2 批涨到 4–5 批，且要先解决循环依赖。

---

## D2：`Entry.kind` / `Target.kind` 的值域要不要一起动

**背景**：见 D1.4 —— 三者是不同维度（类型种类 / 符号种类 / 声明种类）。

| 选项 | 做法 | 后果 |
| :-: | :-- | :-- |
| **A（推荐）** | 本阶段**不动**，只在 `READMEs/17:558` 说明 `Target.kind` 是声明种类（与 `Type.kind` 不同维度） | 零改动 |
| B | `Entry.kind` 拆成 `kind()`（类型）+ `symbol_kind()`（符号） | 破坏既有 API（`Entry.kind` 调用点要改） |
| C | 三个各自枚举化 | 同 D1-C 的工作量 + 2 套新枚举 |

**建议 A**。理由：`Entry.kind` 的混合是**既有设计**（`reflect.cpp:99-113`），不是 Phase 8 引入的；拆它会波及 feature-10 的 `Entry` 契约，属于独立重构。

---

## D3：`VariantSpec.value()` 要不要做

> **主人裁定（2026-12-02）：「我们的 Any 只支持 Int？这是不行的，功能不全是大忌」+「你确定我们的 int 是 int64？」**
> **核实结论（重要）**：
> 1. **Aura 的 `int` 是 `int32_t`**，不是 int64；`Any.asInt` 是 **`int64_t`**（宽化存储，`int32` 值无损，但类型上不一致）。
> 2. **`Any` 确实只承载 int**（`reflect.h:58-67`：`const TypeInfo* type_` + `int64_t asInt`）。
> 3. **更严重**：`Any` **没有 Aura 侧构造入口**（`reflect.h:86` 明说「无 `any_int`」）⇒ 用户根本造不出 `Any` 值。
> 4. `invoke` 的**实参**只走 `CallArg::of(asInt)`（I64）、**结果**非 I64 直接 `throw`（`reflect.cpp:163-177`）。
> 5. **但** runtime 的 `CallArg` 已支持 **`I64 / F64 / Ptr / Nonev` 四类**（`callable.h:114`）⇒ 扩展 `Any` 是**顺理成章**的，不是从零造。
>
> ⇒ `VariantSpec.value(): Optional<Any>` 若**现在**做，只能是 int-only 的半成品（功能不全，主人不接受）。**正确顺序 = 先补 `Any`（见下方 C1–C3），再做完整 `value()`。**

**背景**：`plan/enumerate初稿.md:221-224` 设计 `VariantSpec = { name: string, value: Optional[reflect.Any] }`；但 `Any` 目前只能承载 int。

### D3 的缺口（区分「值类型表示能力」与「用户构造」）

> **修正（主人 2026-12-02 追问「它为什么要 Aura 侧构造入口？它是一个类型！」）**：本鲸鱼娘此前把两件事混在一起，错误地把「C2 构造入口」当作 `value()` 的前提。**`VariantSpec.value()` 返回的是 runtime 造出来的 `Any`，不需要用户构造**。真正的唯一前提是 **C1：`Any` 的类型表示能力**。

| 缺口 | 现状 | 是不是 `value()` 的前提？ | 补法 |
| :-- | :-- | :-: | :-- |
| **C1 `Any` 只承载 int** | `Any{type_, int64_t asInt}`，float/string/record 装不进 | ✅ **是**（唯一前提） | 扩展为 `{ type_; Kind; union { int64_t i; double f; GcObject* p; } }`（对齐 `CallArg::Kind`，`callable.h:114`） |
| **C2 `Any` 无法从 Aura 侧构造** | 无字段、无构造语法、无隐式装箱；`reflect.invoke` 的 `[Any]` 实参**用户造不出** | ❌ **不是**（与 `value()` 无关） | **正确做法 = 隐式装箱**（`let a: Any = 5` / `invoke(e, [5, "x"])`），由 Sema 判 `T → Any` 可赋值 + CodeGen 生成装箱代码。**不是** `any_int` 工厂函数（那是绕开类型系统的坏设计） |
| **C3 `invoke` 只支持 int** | 实参 I64 only；结果非 I64 抛错 | ❌ 不是（属于 invoke 债） | 随 C2 一起放开（`I64/F64/Ptr`） |

**结论**：`value()` 只需要 **C1**；C2/C3 是 **`reflect.invoke` 从 Aura 侧调不通** 的独立缺口（feature-10 的债），**不阻塞 Phase 8**，但要写进降级清单。

### D3 选项（主人 2026-12-02 第二次裁定：**禁止降级，完整实现**）

> **主人原话**：「这属于降级实现吗？？？我现在的要求是**禁止降级实现**！！」「为什么要拆包？能在编译期推断出来的在 codegen 阶段直接把类型替换上去」「`Any` 禁止表示任何类型，运行时的推断按照第一次执行到那里时 `Any` 所代表的类型 ⇒ 禁止 `let a: [Any] = [2, 'd']`」

| 选项 | 做法 | 工作量 |
| :-: | :-- | :-- |
| ~~A~~ | 不做 `value()` | ❌ 已否 |
| ~~B~~ | 只做标量 | ❌ 已否（降级） |
| **v2 完整方案（定稿）** | 见 [`plan/reflect-any-design.md`](reflect-any-design.md)：**A1** 声明点编译期替换 + **A2** 使用点装箱 + **A3** `TypeInfo` 生产者（list/optional/union 全覆盖）+ **A4** `invoke` 四类 + **A5** `VariantSpec.value()` | **+5 批** |

**v2 的四条铁律**：A1 能推断 ⇒ 编译期替换为具体类型（零成本、不产生 Any）；A2 推断不出 ⇒ 运行期 Any + 首次定型；A3 一个 `Any` 只能一种类型（`[2, "d"]` 禁止）；A4 所有可推导类型都能装箱（**禁止**「无 TypeInfo ⇒ 报错」的降级）。

---

## D4：形态 3（`Some(T)` payload）的 Parser 专用诊断做不做

**背景**：
- `parseEnumDecl`（`DeclParser.cpp:873-882`）的 variant 循环只有 `match(TokType::Assign)` 一个分支 ⇒ `Some(T)` 的 `(` 不被吃，`:884 consume(RBrace)` 报通用 `"expected '}' after enum body"`。
- Sema 侧**已有**专用诊断（`DeclChecker.cpp:517-533`），但只对 `enum type E<T>` 的 `<T>` 生效，对 variant payload `Some(T)` 的 Parser 错误不覆盖。
- v1 已裁定形态 3 不做（`question.txt` / feature-20 §2.5）。

| 选项 | 做法 | 后果 |
| :-: | :-- | :-- |
| **A（推荐，审查 P1-6 也建议）** | **不做**，保持现状 | `Some(T)` 的用户看到的是通用 `expected '}'`，不友好但无害 |
| B | 在 `:879` 后加 `if (check(TokType::LParen)) error("generic enum variant payload (spectrum 3) is not supported in v1; ...")` | 诊断更友好；**会改变既有负例文案**（若 `test_sema_enum.cpp` 有依赖 `expected '}'` 的用例需同步改断言） |

**建议 A**（与审查一致）。若主人想要友好诊断，选 B，需同时改那条负例。

---

## D5：变体表的发射门控（审查 P1-3）

**背景**：`kTypeTable` 在 `reflectUsed` 判断**之外**（`MetaEmit.cpp:239-249`），`kAnnotTable` 在 `if (reflectUsed)` 内（`:263`）。feature-21 §6.3 要求「无 `import reflect` 且无注解 ⇒ 产物字节级零变化」。

| 选项 | 做法 | 后果 |
| :-: | :-- | :-- |
| **A（推荐，plan 已采用）** | 放进 `if (reflectUsed) { ... }` 内 | 无 reflect 时**零变化**；有 reflect 无 enum 时发占位单条 + Count=0 |
| B | 仅 `!evs.empty()` 时发射 | 无 enum 时连占位都没有，靠 weak 空表兜底；但「有 reflect 无 enum」与「无 reflect」产物不同，仍满足零成本 |
| C | 照原稿放 `if` 之外 | ❌ 所有工程产物都多一张表，违反零成本 |

**建议 A**（已写进 plan）。

---

## D6：T11 跨模块的降级接受与否

**背景**：`kTypeTable` 可能**不含导入类型**（既有 reflect 跨模块限制）。plan T11 要求「跨模块 enum 的 `variants()` 能查到」。

> **P1-1 实测结论（2026-12-03，`scripts/f21_p8_probe_enum_import/`）**：两个模块 `a.aura`（声明 `enum type Color`）+ `main.aura`（`import "a.aura" as a`，`let c: a.Color`）编译后，`out/aura.meta.cpp:27-30` 的合并表只有**一行** `{ "Color", Enum, ... }`，来源是**声明模块** `a` 的 collector；导入方**不产重复行**。原因：多文件模式走 External（`main.cpp:695`），汇总段把各模块 collector 合并成单张 `aura.meta.cpp`。
>
> ⇒ **跨模块 `variants()` 结构上可用，不需要「导入 enum 装填」**。原选项 B 的「工作量 +1 步」不成立；原「`enumTypes_` 天然覆盖」的说法也不准确（`DeclEnum.cpp:96-104` 只对**本单元标注过的**导入 enum 做惰性装填，且不进 `registeredTypes_`）。
>
> **新遗留**：表行名是**裸名**、`TypeInfo` 无命名空间字段（F35）⇒ 两个模块各声明同名 enum 时无法区分。**修法 = 阶段 3 第 5 步**：`TypeInfo` 末位追加 `const char* auraName`（Aura 限定名 = 文件 stem + "." + 类型名）+ `typeByName` 两级匹配（裸名 → `auraName`）。**不要**用 `MetaTypeRec.nsName`（它是 C++ 命名空间 `aura_mod_a`）。

| 选项 | 做法 | 后果 |
| :-: | :-- | :-- |
| **A** | 先实测；若 `kTypeTable` 不含导入 enum ⇒ T11 降级 + 登记边界 | ❌ **已作废**：实测表含 enum 行，降级无必要 |
| **B（采纳）** | 跨模块 variants 按「声明模块产出 + 合并单表」实现，**不降级**；另加 `auraName` 消除同名二义性 | 0 额外装填步骤 + 1 个字段扩展 |

**采纳 B**（主人 2026-12-03 已定调「禁止降级」，实测也证明不需要降级）。

---

## D7：测试落点

**背景**：plan 建议新建两个文件。

| 选项 | 做法 | 后果 |
| :-: | :-- | :-- |
| **A（推荐）** | 新建 `test/compile_time/test_reflect_enum.cpp`（T1–T4）+ `test/rt/test_reflect_enum.cpp`（T5–T11） | 文件职责清晰；CMake GLOB 自动纳入 |
| B | 塞进 `test/rt/test_reflect.cpp` / `test/compile_time/test_by_predicate.cpp` | 复用 driver，但两个既有文件会变大且职责混杂 |

**建议 A**。

---

## D8：`target.func()` 的语义（F22）

> **主人裁定（2026-12-03）**：「这个没问题，这个是可以理解的更新。不过**必须补充进文档**」⇒ **采纳现有实现**（改文档，不改代码）。

- **实现现状（已核对）**：`QuoteSubstitute.cpp:199-223` 生成「闭包字面量 + 立即调用」，闭包**带原函数形参**并按形参名传实参（`callee = funcBody`、`args = funcBody->params`）⇒ 实参在调用点**实时读取**；形参被重新赋值后 `target.func()` 读到**新值**。
- **同名局部变量**：命中 `shadowed(targetParam_)`（`:205`）时 `target.func()` **不展开**（保留原调用、走兜底递归），与「实参被遮蔽」无关（out.md §1 纠正）。
- **落点**：`READMEs/17-compile-time.md:607-608` 两行已落盘；`plan/feature-21-phase8.md` 阶段 5 第 6 步 = 只核对 + 留痕。

---

## D9：内置标量的 `Comparable`/`Stringer` 豁免（F25）

> **主人裁定（2026-12-03）**：「bool 保留在 Comparable 内置表」。

**背景**：`MetaMountChecker.cpp:98-107` 的 `builtinImpl` 硬编码一张白名单：

```cpp
static const std::map<std::string, std::set<std::string>> kBuiltin = {
    {"int",    {"Comparable"}},
    {"float",  {"Comparable"}},
    {"bool",   {"Comparable"}},
    {"string", {"Comparable", "Stringer"}},
};
```

规范 §11（`question.txt:972`）说 `impl` 是「接口界的**唯一**判据来源」，而这张表让四个标量**无需声明 impl 即满足** `#where` 的 `impl Comparable`。这是**放宽**，必须显式登记为规范的一部分，否则就是静默错值（合规审查 #127 🟡）。

| 选项 | 做法 | 后果 |
| :-: | :-- | :-- |
| A | 取消白名单，要求标量也写 impl | 无法实现：标量没有方法体可声明 `impl`（`int` 不是 record）；全部 `#where impl Comparable` 用例立刻红 |
| **B（采纳）** | **保留四项**并写进文档（`READMEs/17` 的 `#where`/`impl` 章节），说明「标量无法声明 impl ⇒ 内置豁免」 | 0 代码改动（`builtinImpl` 一字不改）+ 1 处文档；规范 §11 的「唯一判据」在 v0.4.2 修订记录里注明此项例外 |

**裁定细节**：

- `int` / `float` / `bool` → `Comparable`（三项都保留；主人特别点名的是 `bool`，`int`/`float` 是既有且合规审查未反对）。
- `string` → `Comparable` + `Stringer`（`Stringer` 是 string 独有，本次不扩散到其它标量）。
- **不新增**其它标量或接口（例如不给 `bool` 加 `Stringer`）。
- 落点：`plan/feature-21-phase8.md` 阶段 6 第 7 步 + 阶段 7 第 8 步（复核）。

> **D3 的完整方案以 `reflect-any-design.md` 为准**；v3 审查的 P1-1 已实测（见 §D6），P1-9 的「门」已全部解除（D8/D9 已裁定，可直接开工）。

---

## D10：泛型类型的 `TypeInfo` 粒度（声明级 vs 实例级）

**背景**（v4 复审提出，2026-12-03）：阶段 1 要给 `TypeInfo.fields` / `methods` / `typeParams` 填真值，但泛型 `type Pair<A, B> = { first: A, second: B }` 的 C++ 形态是 `template<typename A, typename B> struct Pair`（`DeclGen.cpp:80-89`）——**声明级没有确定布局**：字段偏移随实参变化（`offsetof(Pair<int,string>, first)` 才是常量），类型形参 `A`/`B` 也**不是类型**（没有 `TypeInfo` 可指）。

| 选项 | 做法 | 问题 |
| :-: | :-- | :-- |
| A | 声明级 TypeInfo 也填 fields/typeParams | **做不到**：`offsetof` 无具体实例编不过；`&kTypeTable[<A>]` 不存在 ⇒ 只能编造，等于静默错值 |
| **B（采纳）** | **声明级**：`fieldCount = 0`、`methodCount = 0`、`typeParamCount = 0`；**实例级**（`Pair<int,string>`）作为一个 `kContainerTypeTable` 条目，其 `fields` = 实例化 `offsetof(Pair<int,string>, x)`、`methods` = 该实例方法、`typeParams` = `{&int, &string}` | 需要阶段 2 的 `kContainerTypeTable` 先落地（阶段 1 → 阶段 2 的顺序依赖，已在 §3 分期里满足） |

**裁定**：选 **B**。理由：布局与实参相关，**只有实例**才有可描述的字段集合；把声明级留空不是「降级实现一个功能」，而是**语义上不存在**该信息（规范要的是「这个类型有哪些字段/方法」，泛型声明本身不是一个可实例化布局的具体类型）。测试口径随之：T7 用**非泛型** record 断言 `fieldCount > 0`；泛型实例的 `fields` 由阶段 2 的 T15b 断言。

**文档留痕**：`question.txt:868-872` 只要求 `Type.fields()`/`methods()`（**未**要求声明级 `typeParams`），因此本裁定不违背规范正文；但「声明级留空」属于**细化**，需在 v0.4.2 修订记录（`READMEs/17` 与 `feature-21` 状态段）注明，避免读者以为泛型声明也应有字段表。

---

## D11：`TypeInfo` 是否追加 `auraName` 字段（跨模块限定名匹配）

**背景**（`out.md` v6 终审 P1-4 提出）：阶段 3 的跨模块同名类型二义性需要「Aura 限定名」，但 `TypeInfo`（`meta.h:76-83`）只有 `name`（裸名）；`MetaTypeRec.nsName` 是 **C++ 命名空间**（`aura_mod_a`），不能当 Aura 限定名用。

| 选项 | 做法 | 后果 |
| :-: | :-- | :-- |
| **A（采纳）** | `TypeInfo` **末位追加** `const char* auraName`（Aura 限定名 = 文件 stem + "." + 类型名，如 `a.Color`）；`typeByName` 两级匹配（裸名 → `auraName`） | 改 `meta.h` 1 行 + `MetaEmit` 渲染 1 列 + `reflect_tables.cpp` weak 行补 `nullptr`；聚合初始化尾字段省略合法 ⇒ 既有 9 字段行**不必逐个改** |
| B | 不扩字段，把同名冲突登记为已知限制 | 与「禁止降级」冲突：两个模块各声明 `Color` 时 `variants()` 会静默取错条目 |
| C | 单独维护「限定名 → index」映射表 | 多一张表 + 多一处同步，收益与 A 相同 |

**裁定**：选 **A**（已由主人 2026-12-03 的「禁止降级」总原则覆盖；本项是它的直接推论，不再单开待裁）。**影响面**：`runtime/meta.h:76-83`、`MetaEmit.cpp` 的 `kTypeTable` 行渲染、`reflect_tables.cpp:36-38` weak 行、`reflect.cpp` 的 `typeByName`、`test/rt/test_reflect.cpp`（聚合回归）。

---

## D12：注解器可贴目标 与 `#where` 四界（主人 2026-12-03 澄清）

**主人澄清（逐字）**：「注解器（也就是 `#fun`）应该是只能挂载在 `fun` 和 `method` 上吧？」+「§6.2 的 `#where { fun, method, type, interface }` 指的是 `#where` 只能限制这些界。主要是 `#where` 在 `#type` 和 `#fun` 上是通用的，因此这边出现了四个界。`fun`/`method` 是 `#fun` 用的，`fun`/`method`/`type`（应该）是给 `#type` 用的（`interface` 暂时静默丢弃，因为这里语义不定）」。

**规范事实**：`question.txt:511-533` — 注解器返回 `Code`，语义 = 替换目标**函数体**（`target.func()` 是原体）⇒ 只有 `fun` / `method` 有体。

| 消费者 | `#where` 允许的界 | 提供者 |
| :-- | :-- | :-- |
| **`#fun`（注解器，返回 `Code`）** | `fun`、`method` | **新增** `ct::annotatorTargets()` |
| **`#type`（元数据类型）** | `fun`、`method`、`type`、`interface`（`interface` 接受但**本轮不强制**，语义待定） | 既有 `ct::mountTargets()`（`MountTarget.h:11-14`，四界不动） |

**裁定**：

1. 注解器贴 **`fun` 或 `method`** ⇒ 正常织入；贴 `type`/`interface` ⇒ **明确报错**（`annotators can be applied to 'fun'/'method' only`）。
2. `method` 的织入**必须真做**（不是放行）：`applyOne` 泛化到 `Decl&`，`makeClosure` 为 method 前置 `self` 形参 ⇒ `target.func()` 展开成 `(fun(self, …){原体})(self, …)`，`self` 在方法体作用域内成立；`injectSplice` 既有实现已扫 `MethodDecl::body`（`AnnotatePass.cpp:155-157`）。
3. 泛型方法（`receiverTypeArgs` 非空）与构造器 ⇒ 报错（无「原体」可替换/闭包无法安全绑定）。
4. `#type` 的 `interface` 界：**接受、不强制**（主人的「暂时静默丢弃」= 不实现其语义，也不因此报错）；「注解**到** interface 声明」仍维持现有的明确报错（F21/D18），两者不冲突。

---

## D13：`Any` 槽的 GC 扫描契约（kind-aware，阶段 2 补批 3）

### D13.1 问题（主 Agent 独立复现）

`Any` 装 int/float 后进 GC 堆（record 字段 / `Array<Any>` / `Optional<Any>` / 闭包捕获槽），`gc_force()` 时 `TypeDescriptor` 把 union `v.p` 的 8 字节（`42` / `2.5` 的位模式）当 `GcObject*` 解引用 ⇒ **exit `0xC0000005`**。根因 = 旧编码把 `v.p` **子偏移**放进 `ptrFieldOffsets`，而 desc 无类型信息 ⇒ 无条件解引用。

### D13.2 主人裁定（2026-12-03）：走 **A 方案**

`TypeDescriptor` 增加 `anySlotCount / anySlotOffsets`（**指向 Any 对象起始**）；`InlineArrayField` 增加 `elemAnyKindOffset / elemAnyPtrOffset`；扫描/重写/SATB 一律按 `Any::kind` 判断（`kind==Ptr` 才处理 `v.p`）。四条路径（record 字段 / `Array<Any>` / `Optional<Any>` / 闭包捕获槽）**统一**，Any 槽**不得**再进 `ptrFieldOffsets`。

### D13.3 影响面（本稿落点）

- 契约：`change.md` §2.8-A、`plan/reflect-any-design.md` v4 §4.1；
- runtime：`runtime/types.h`、`runtime/gc/{mark_sweep,parallel_mark,compact}.cpp`、`runtime/builtin/{array.tcc,optional.h,ptr_layout.h,reflect.h}`；
- 生成侧：`src/CodeGen/{DeclGen,TypeMap,ExprClosureCallableObj,ExprClosureOldPath,DeclFun,StmtLet}.cpp/.h`；
- 同批缺陷 2：`containsUnresolvedGeneric` 对内置非泛型类型（`Type/Field/Method/Entry/Any/Config`）误判未绑定泛型；
- 测试：rt `T28–T31`、compile_time `T28–T30`；负例 `.tmpout/fix2/g2_intfield.aura`、`g_gc_anyfield.aura` 三关转正。

---

## 汇总表（主人 2026-12-02/03 已裁定的项标 ✅）

| 编号 | 问题 | 主人裁定 | 备注 / 后续 |
| :-: | :-- | :-- | :-- |
| **D1** | `reflect.Type.kind()` 改造成 enum（#26） | ✅ **A 保持 string** | ⚠️ 澄清：**不是 enum 脆弱**，是 runtime↔生成代码桥接有循环依赖 |
| **D2** | `Entry.kind` / `Target.kind` 一起动？ | ✅ **A 不动** | 不同维度的混合值域，独立重构 |
| **D3** | `VariantSpec.value()` | ✅ **禁止降级 ⇒ 完整实现** | **v2 方案**（`plan/reflect-any-design.md`）：A1 编译期替换 / A2 首次定型 / A3 单类型 / A4 TypeInfo 全覆盖；**+5 批**（A1–A5） |
| **D4** | 形态 3 的 Parser 专用诊断 | ✅ **A 不做** | 与 v1 裁定一致 |
| **D5** | 变体表发射门控 | ✅ **A 放进 `if (reflectUsed)`** | 保零成本 |
| **D6** | T11 跨模块 | ✅ **B 不降级（已实测，无需新增装填）** | P1-1 探针（`scripts/f21_p8_probe_enum_import/`）：External 模式合并单表、enum 行由声明模块产出、导入方无重复行 ⇒ 跨模块 `variants()` 结构上可用；仅剩同名二义性 → 阶段 3 第 5 步加 `TypeInfo.auraName` |
| **D7** | 测试落点 | ✅ **A 新建两个文件** | — |
| **D8** | F22：`target.func()` 语义（规范 §7.4「已绑定实参」vs 实现「形参传递」） | ✅ **采纳实现（实时读形参）** | 主人 2026-12-03：「这个没问题，这个是可以理解的更新。不过**必须补充进文档**」⇒ 改文档而非改实现（`READMEs/17:607-608` 已落） |
| **D9** | F25：内置标量白送 `Comparable`/`Stringer` | ✅ **保留四项 + 写进文档** | 主人 2026-12-03：「bool 保留在 Comparable 内置表」⇒ `int`/`float`/`bool` → `Comparable`，`string` → `+Stringer`；`builtinImpl` 代码不改 |
| **D10** | 泛型类型的 `TypeInfo` 粒度 | ✅ **B：声明级留空 / 实例级进 `kContainerTypeTable`** | 布局随实参变化，声明级无 `offsetof` 可算、形参无 `TypeInfo` 可指；实例级 `fields`/`typeParams` 在阶段 2 补齐（T15b 断言） |
| **D11** | `TypeInfo` 追加 `auraName` | ✅ **A：末位追加** | 跨模块限定名匹配；不扩就得把同名冲突登记为降级（违反铁律）。见 §D11 |
| **D12** | 注解器可贴目标 / `#where` 四界 | ✅ **注解器 = `fun`+`method`（真织入）；`type`/`interface` 报错；`#where` 两套界集合** | 主人 2026-12-03 澄清；见 §D12 |
| **D13** | `Any` 槽的 GC 扫描 | ✅ **A：`anySlotOffsets` + kind 判断**（四路径统一） | 补批 3；v3「只补子偏移」在 I64/F64 必崩（0xC0000005）；见 §D13 |

> **D8 的文档落点**：`READMEs/17-compile-time.md` §17.6.7 使用限制表两行（`:607`「实参是形参当前值」、`:608`「`target` 被同名局部变量遮蔽时不展开」）已落盘；规范 §7.4 的「已绑定实参」措辞以 `question.txt` 不动，在 feature-21 的 v0.4.2 修订记录里注明本裁定。


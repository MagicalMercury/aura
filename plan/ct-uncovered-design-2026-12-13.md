# 外审三条非 bug 项的详细定位 —— 2026-12-13

> **⚠️ 2026-12-13 改判**：本文初稿把 G(b) 判为「设计未覆盖」，经业主提醒「reflect 有一条链路
> 会用 `Any` 作参数变量」后重查，**G(b) 实际是真 bug**（单值 `Any` 形参的装箱早已实现，
> 容器级同构能力缺失）。详见 §3.4。**B、C 两条维持原判**（C 是文档错，B 是能力缺口）。
> 因此外审 19 条的实际账目是：**18 条真 bug + 1 条设计（C）**。

> **本文的来历**：外审报告 `plan/CT_BUGS_REPORT.md` 共 19 条，`plan/ct-bugs-review-2026-12-13.md` 复核后
> **初判** 17 条真 bug + 1 条设计（C）+ 2 条设计未覆盖（B、G(b)）。
> 经 2026-12-13 重查，**G(b) 改判为真 bug**（见文首改判说明），故实际账目为 **18 条真 bug + 1 条设计（C）**。
> 18 条真 bug 已按批 1–4 排期修复（批 1/2/3 已提交，批 4 待排；G(b) 拟并入批 4）。
> **本文处理 B、C 两条「非 bug」条目 + G(b) 的改判取证**，把「到底是哪里的问题」挖到行号级。
>
> 三条的**性质完全不同**：
>
> | 条目 | 一句话 | 本质 | 要不要动代码 | 要不要主人裁定 |
> | :-- | :-- | :-- | :-- | :-- |
> | **B** | 泛型 `#type` 挂载不收 `#Container<int>{...}` | **能力缺口**（parser 只给了 `(` 一条出路） | 要（若选实现） | **要**（实现 or 只写文档） |
> | **C** | `#reflect.metadata()` 返回 List 还是单个 | **文档写错**（实现与设计一致，README 不一致） | 不要，改 1 行文档 | 不要（已可定） |
> | **G(b)** | `[Any]` 形参收 `[int]` 实参 | **真 bug**（A4 容器级装箱缺失；与单值 `Any` 形参不同构）⚠️ 已改判，见 §3.4 | 要（CodeGen 实参位） | 否（语义已定：G-2） |

---

## 0. 先明确一个前提：什么叫「设计未覆盖」

本项目有明确的设计权威层级：

```
READMEs/                  ← 语言语义权威（READMEs/17 是编译期/元数据）
plan/done/question.txt    ← 业主最初的设计原稿（reflect 结构体定义在这里）
plan/*.md                 ← 阶段设计（如 reflect-any-design.md 的四条铁律）
src/                      ← 实现
```

「设计未覆盖」= **上述权威文档里找不到对该语法的任何规定**，实现也没做。
它和「真 bug」的区别是：真 bug 有明确的设计依据说「应该这样」，实现没做到；
设计未覆盖是**连「应该怎样」都没写**，所以必须先裁定，不能擅自补。

下面三条的取证都以这三层为准，每条都附**实测输出原文**（探针在 `scripts/_ct2_probe/u_*.aura`）。

---

## 1. B：泛型 `#type` 的挂载前缀不接受显式类型实参

### 1.1 现象（实测）

探针 `scripts/_ct2_probe/u_b1_explicit.aura`：

```aura
#type Container<T> where { T impl Comparable } = { value: T }

#Container<int>{ value = 5 }        // ← 崩在这
fun f() -> int { return 1 }
```

```
$ ./build/aurac.exe scripts/_ct2_probe/u_b1_explicit.aura -S
Compilation failed with 1 error(s):
error: expected declaration (got "<")
  --> scripts/_ct2_probe/u_b1_explicit.aura:4:11
   |
4 | #Container<int>{ value = 5 }
   |           ^
```

**错误指向的是 `<` 本身**，而不是「不支持显式类型实参」。这是一个**解析错位**的典型信号：
`<int>` 根本没被当成类型实参解析，而是被留在原地，随后声明解析器期待声明、撞上 `<` 就报错。

对照组 `scripts/_ct2_probe/u_b2_infer.aura`（去掉 `<int>`）：

```aura
#Container{ value = 5 }              // ← 通过
```

```
$ ./build/aurac.exe scripts/_ct2_probe/u_b2_infer.aura -S
（无输出 = 编译通过）
```

⇒ **推断路径是好的，显式路径不存在。**

### 1.2 根因：parser 的 `<` 分支只有「调用」一条出路

`src/Parser/DeclParser.cpp:205-221`，`parseMountPrefixes()` 里判定挂载前缀形态：

```cpp
TokType t2 = peekAt(2).type;
if (t2 == TokType::LBrace)      out.push_back(parseMetaConstructAfterHash());   // #X{
else if (t2 == TokType::LParen) out.push_back(parseHashCallAfterHash());        // #f(
// feature-21 Phase 3（L1）：`#f<int>(...)` —— '<' 同样按编译期调用入口解析；
// 类型实参前瞻不成立时 parseHashCallAfterHash 按裸名返回且不消费 '<'
else if (t2 == TokType::Less)   out.push_back(parseHashCallAfterHash());        // #f<...>
else if (t2 != TokType::Dot)    out.push_back(parseMetaValueRefAfterHash());    // 裸名
```

关键在 `t2` 取的是**名字后面那个 token**：

| 源码 | `peekAt(0)` | `peekAt(1)` | `t2 = peekAt(2)` | 走哪支 |
| :-- | :-- | :-- | :-- | :-- |
| `#Tag{...}` | `#` | `Tag` | `{` = **LBrace** | ✅ 元数据构造 |
| `#f<int>(...)` | `#` | `f` | `<` = **Less** | ✅ 编译期调用 |
| `#Container<int>{...}` | `#` | `Container` | `<` = **Less** | ❌ **也进了调用支** |

于是 `#Container<int>{` 进 `parseHashCallAfterHash()`，而该函数（`DeclParser.cpp:266-283`）的前瞻条件是：

> **仅当 `'<'` 后确为类型列表、以 `'>'` 收尾且紧跟 `'('` 时**才按显式类型实参解析
> （复用 N2 的 `lookaheadTypeArgsBeforeCall`）

`<int>` 后面跟的是 `{` 而不是 `(` ⇒ 前瞻**不成立** ⇒ 函数「按裸名返回且**不消费 `'<'`**」
（这是 L1 为了保住 `#x < 5` 比较语义特意做的设计）⇒ 裸名 `#Container` 返回，
`<int>{ value = 5 }` 原封不动留给声明解析器 ⇒ `expected declaration (got "<")`。

**所以根因一句话**：`parseMountPrefixes` 的 `Less` 分支只考虑了「`<...>` 后跟 `(`」（编译期调用），
**完全没有考虑「`<...>` 后跟 `{`」（泛型元数据构造）**。

### 1.3 设计依据：确实是空白

| 出处 | 有没有规定 |
| :-- | :-- |
| `READMEs/17-compile-time.md` §17.6.1（:429-444） | 只给泛型 `#type` 的**声明**写法 |
| `READMEs/17-compile-time.md` §17.6.2 挂载（:445-473） | 示例全是**非泛型** `#Tag{...}`；连一句「泛型可以挂载」都没写 |
| `plan/done/question.txt` | 搜不到泛型元数据挂载的语法规定 |
| 实现（`parseMountPrefixes`） | 只实现了「推断」路径，显式路径不存在 |

**对照鲜明的是函数侧**：`#f<int>(...)`（feature-21 Phase 3 L1）**已经支持显式类型实参**——
`DeclParser.cpp:213-217` 那段注释就是它的实现说明。也就是说：

> **同一种语言里，`#f<int>(...)` 合法，`#Container<int>{...}` 不合法，而两者在语法上是同族的。**

这跟 bug-161（泛型方法显式类型实参）是**同一个模子刻出来的**：功能解禁时只做了函数、忘了方法；
这里是只做了函数调用、忘了元数据构造。**所以本鲸鱼娘倾向于认为这是遗留，不是设计**。

### 1.4 三个候选方案

#### 方案 B-a：实现显式类型实参（推荐）

**改动面**：

| # | 位置 | 动作 |
| :-- | :-- | :-- |
| 1 | `src/AST/Expr.h`（或 `Expr` 定义处）`MetaConstructExpr` | 加 `std::vector<std::unique_ptr<TypeExpr>> typeArgs;` |
| 2 | `src/Parser/DeclParser.cpp:212` `Less` 分支 | 改为**先做一次「`>` 后面是 `(` 还是 `{`」的前瞻**，再分派到 `parseHashCallAfterHash()` / 新函数 `parseGenericMetaConstructAfterHash()` |
| 3 | 同上，新函数体 | `#` + 名字 + `<` typeArgs `>` + `{` 字段表；可大量复用 `parseMetaConstructAfterHash()` 的字段循环 |
| 4 | `src/Sema/`（挂载校验处，`MetaMountChecker`） | 若 `typeArgs` 非空 ⇒ 以它们为实参实例化泛型 `#type`，再走**现有的** `where` 约束校验（`#Container<int>` 要校验 `int impl Comparable`） |
| 5 | `src/CompileTime/`（`MetaConstructExpr` 的消费面） | 实例化名从「字段推断的 `Container<int>`」变为「显式给定的 `Container<int>`」，**两者最终是同一个键**，故下游表结构不用改 |

**关键成本论证（为什么方案 B-a 比想象中便宜）**：
推断路径**已经跑通了全部下游**——`#Container{ value = 5 }` 要能挂载成功，
说明「从字段推断 `<T>=int` → 实例化 `Container<int>` → 校验 `int impl Comparable` → 登记挂载表」
这条链**已经存在且正确**。方案 B-a 要做的只是**让 parser 把用户写的 `<int>` 送到同一条链的入口**，
而不是另开一条。所以真实增量是 **parser 前瞻 + 一个 AST 字段 + 一处「用显式实参替代推断结果」**，
下游零改动。

**代价与风险**：
- 「`>` 后面是 `(` 还是 `{`」的前瞻要写稳：`#f<int>(...)` 与 `#Container<int>{...}` 的区分是**纯 token 前瞻**，
  不涉及语义，风险低；但要防止把 `#x < 5 > 3` 这类比较表达式误吞（L1 已为此建了 `lookaheadTypeArgsBeforeCall`，
  建议**复用同一套 token 扫描**，只把「末尾期望 token」从 `(` 扩成 `(` 或 `{`）。
- 显式实参个数校验：`#Container<int, int>{...}` 要报「泛型参数个数不符」，不能静默。
- **不碰** `#Tag{...}`（非泛型）路径：`t2 == LBrace` 分支原样保留。

#### 方案 B-b：只写文档，明确「只能由字段推断」

`READMEs/17` §17.6.2 补一段：

> 泛型元数据的挂载只能省略类型实参，由字段值推断实例化类型：`#Container{ value = 5 }`。
> 目前**不支持** `#Container<int>{ value = 5 }`。

**成本**：0 行代码，1 段落文档。
**代价**：留下永久的语法不对称——`#f<int>(...)` 支持、`#Container<int>{...}` 不支持。
而且**没有技术理由**（§1.4 已论证实现很便宜），纯属历史遗留固化成文档。

#### 方案 B-c：诊断改进（最小让步）

不实现语法，但把错误从 `expected declaration (got "<")` 改成定向提示：

> `generic metadata mount does not accept explicit type arguments; write '#Container{ ... }' and let fields infer it`

**成本**：`parseMountPrefixes` 里加一个「`Less` 后前瞻到 `{`」的特判分支，报错并给出正确写法；约 10 行。
**代价**：能力仍缺，但用户不再需要猜。

### 1.5 需要主人裁定

- **B 是「遗留」还是「设计」？** 本鲸鱼娘判定是遗留（与 bug-161 同型）。
- **若算遗留** ⇒ 走 **B-a**（本鲸鱼娘推荐），排一个独立小批，约 4 处改动 + 2 个单测。
- **若暂时不想动** ⇒ 至少走 **B-c**（诊断），把 `expected declaration (got "<")` 这个误导性报错换掉；
  B-b 单独写文档是**最差选项**（既不修也不提示）。

---

## 2. C：`#reflect.metadata()` 到底返回什么

### 2.1 现象（实测三种写法）

**写法 1 — 按 README §17.6.6 直读 `.config`**（`scripts/_ct2_probe/u_c1_readme.aura`）：

```aura
#fun has_tag(t: #reflect.Target) -> bool {
    return #reflect.metadata().config.get("tag") == "ok"      // ← README 的写法
}
```

```
error: metadata 'API' cannot be mounted here: '#' member access requires a compile-time record
```

**写法 2 — 先转局部变量再读字段**（外审报告记录的第二种症状）：

```aura
let m = #reflect.metadata()
return m.config.get("tag") == "ok"
```
```
error: field access requires a record value
```

**写法 3 — 按列表语义写**（`scripts/_ct2_probe/u_c2_list.aura`）：

```aura
let ms = #reflect.metadata()
return ms[0].config.get("tag") == "ok"      // ← 能求值
```
```
error: metadata 'API' cannot be mounted here: 'by #has_tag' predicate returned false
```
注意：**这里的 false 是探针逻辑问题（索引取错），不是类型错误**——它已经顺利走完了
「读列表 → 取元素 → 取 `.config` → 调 `.get` → 比较」整条链。

**写法 4 — 端到端证明列表语义可用**（`scripts/_ct2_probe/u_c3_list_true.aura`，
挂 `#Tag{ tag = "ok" } #API{}` 两条，试不同索引）：

| 索引 | 结果 |
| :-- | :-- |
| `ms[0]` | `predicate returned false`（`ms[0]` 是 **API 自身**，config 里没有 `tag`） |
| `ms[1]` | ✅ **编译通过**（`ms[1]` 是 `Tag`，`config.get("tag") == "ok"` ⇒ true） |
| `ms[2]` | `error: ... list index out of range` |

⇒ **列表长度确实是 2**（`Tag` + 当前注解 `API` 自身），且索引语义、边界检查全部正常。

### 2.2 证据链：实现对、README 错

| 层 | 出处 | 说法 |
| :-- | :-- | :-- |
| **实现** | `src/CompileTime/Evaluator.cpp:1131-1143` | `Value list; list.kind = Value::Kind::List;` 遍历 `mountTable_->records()` 挑 `r.decl == currentMount_->decl`，逐个 `makeMetadata(r)` 塞进 `list.elems`，`list.type = typeOf(list)`。**返回 List，无歧义** |
| **实现（辅助）** | `src/CompileTime/Evaluator.h:161` | 注释原文：`#reflect.metadata()` 的视图构造（Config 摊平）——单数措辞，但 `makeMetadata` 返回的是**一个元素**，外层 `metadata` 拼 List |
| **设计原稿** | `plan/done/question.txt:880-883` | `metadata: [reflect.Metadata]` —— **四处全是列表**（FunEntry/MethodEntry/RecordEntry/InterfaceEntry） |
| **阶段设计** | `plan/done/feature-21-phase4.md:242` 等 | `metadata` \| `[reflect.Metadata]` \| **可空列表** \| 挂载元数据 |
| **README（错）** | `READMEs/17-compile-time.md:562` | 「`#reflect.metadata()`（当前声明已挂的 `Metadata{annotator, config}`，`config.get("字段")` 取原值文本）」← **写成单数，且没有示例** |

**逻辑上也必须是列表**：§17.6.2 明确允许**多条挂载叠加**（`#A{ x = 1 } #B{ y = 2 } fun handler() {}`），
一个声明可以携带任意多条元数据。「当前声明已挂的元数据」在语法上就不可能是一个单值。

### 2.3 判定与修复

**判定**：`C` 不是实现缺陷，是 **README §17.6.6 一句话写错**（把 List 写成了单数）。
外审报告把它列为「文档与错误文案误导」是**正确**的。

**修复内容（不需要主人裁定，纯文档 + 可选诊断增强）**：

1. `READMEs/17-compile-time.md:562` 那句改为：

   > 谓词里可用 `#reflect.target()`（当前挂载点）与 `#reflect.metadata()`
   > （**当前声明已挂的全部元数据列表 `[Metadata]`**，按挂载表序，**含当前注解自身**；
   > 元素为 `Metadata{annotator, config}`，`config.get("字段")` 取原值文本）。

2. §17.6.6 的示例补一行真实用法（现在一个 `metadata()` 的示例都没有）：

   ```aura
   #fun has_tag(t: #reflect.Target) -> bool {
       let ms = #reflect.metadata()
       return ms[0].config.get("tag") == "ok"     // ① 先取列表元素，再读 config
   }
   ```

3. **可选（诊断增强）**：`Evaluator.cpp` 里 `#reflect.metadata()` 返回 List 后，
   若用户对它直接做 `.config`（即 `name` 命中 `Config`/`Metadata` 的字段名而 `obj.s` 是 List），
   报定向提示：`'#reflect.metadata()' returns a list; take an element first (e.g. '[0]')`。
   这条把「猜错类型」变成「一句话教会」，成本约 10 行，收益高。

**顺带一个观察**：`question.txt:920` 还有一句「`| metadata | metadata(...) -> ... | **不存在**（运行期走 collect） |」，
指的是**运行期** `reflect.Entry.metadata()`（`builtins/reflect.aurai:30` `fun (self Entry) metadata() -> [Field] ...`），
与编译期 `#reflect.metadata()` 是**两个不同的东西**。README 修订时注意别把两者混为一谈。

---

## 3. G(b)：`[Any]` 形参收 `[int]` 实参

> ⚠️ **这一条最容易搞混**，因为外审报告把三个不同路径的症状写在了一起。
> 必须先拆开，否则会像报告建议的那样「让列表字面量装箱」，把 A1 铁律撞坏。

### 3.1 先把三条路径拆开

设 `import reflect`，`fun first(xs: [Any]) -> Any { return xs[0] }`：

| # | 路径 | 代码 | 实测结果 | 归属 |
| :-- | :-- | :-- | :-- | :-- |
| P1 | **字面量直传** | `first([21])` | 装箱**正确**，但挂在 bug-172 | **不是 G(b)** |
| P2 | **变量传参** | `let a: [Any] = [21]; first(a)` | `Array<int>* → Array<Any>*` 编译失败 | ✅ **这才是 G(b)** |
| P3 | **append 元素位** | `let d: [Any] = []; d.append(5)` | `const int → reflect::Any` | bug-174（批 3 在修） |

### 3.2 P1 的实测：字面量装箱**已经是对的**

`u_g2_lit.aura`（`first([21])`）生成的 C++（`scripts/_tmp/u_g/u_g2_lit.cpp:92-103`）：

```cpp
auto _a0_0 = ([&]() -> aura_rt::Array<aura_rt::reflect::Any>* {
    auto* _raw = aura_rt::Array<aura_rt::reflect::Any>::make(1);      // ← 目标容器直接是 Array<Any>
    aura_rt::reflect::Any _ae1_0 = (aura_rt::reflect::Any::of_int(    // ← 逐元素 A4 装箱
        aura_rt::reflect::typeInfoOf("int"), 21));
    _raw->append(_ae1_0);
    return _raw;
}());
_rf_1.add((aura_rt::GcObject**)&_a0_0);
return first(_a0_0);
```

**每一个字面量元素都走了 `Any::of_int(typeInfoOf("int"), 21)`，容器也是 `Array<Any>`。**
这正是 A4「使用点装箱」的标准形式。

P1 唯一失败的地方是 `__adapt` thunk（`u_g2_lit.cpp:133`）：

```
error: invalid 'static_cast' from type 'aura_rt::reflect::Any' to type 'aura_rt::GcObject*'
```

⇒ **这是 bug-172**（接口视图返回值 thunk 把 `Any` 当 GC 指针强转），与 `[Any]` 无关，
本轮已登记不修。**所以 P1 不需要任何改动**，等 bug-172 修完自然通。

### 3.3 P2 的实测：这才是 G(b) 本体

`u_g1_var.aura`（`let a: [Any] = [21]; first(a)`）：

```aura
let a: [Any] = [21]      // A1 生效 ⇒ a 的实际类型是 Array<int>
first(a)                 // first 要 Array<Any>*
```

```
error: cannot convert 'aura_rt::Array<int>*' to 'aura_rt::Array<aura_rt::reflect::Any>*'
  104 |     return first(_a0_0);
      |                  ^~~~~~
      |                  aura_rt::Array<int>*
```

**注意 `let a: [Any] = [21]` 本身是 A1 明确要求的正确行为**：

> `plan/reflect-any-design.md:26` **A1**：能推断 ⇒ 编译期替换为具体类型（**零成本**）
> `:55` 表格：`let a: Any = 5` ⇒ `int32_t a = 5`（A1，无 Any）

外审报告建议「CodeGen 对列表字面量的元素类型应跟随**声明标注**（`[Any]` ⇒ 每个元素走装箱）」——
**这条建议方向是错的**：它会让 `let a: [Any] = [21]` 从 `Array<int>` 退化成 `Array<Any>`，
即**为了消除一个编译错误，主动违反 A1 的零成本契约**。
`plan/ct-bugs-review-2026-12-13.md` §2 已把这条记为「报告方向错了的三条」之一。

### 3.4 改判：这是**不一致缺陷**，不是设计空白

> ⚠️ **本节推翻了本文 v1 的初判（原写「设计未覆盖」）**。触发点是业主提醒的
> 「reflect 有一条链路会用 `Any` 作参数变量」——查完发现**单值 `Any` 形参的装箱早就实现了**，
> 而容器级的同类转换缺失。同构的两件事，做了一半。

#### 3.4.1 先看 `reflect` 的 `Any` 形参链路

`builtins/reflect.aurai` 有三个以 `Any` 作形参的公开函数：

```aura
fun reflect.callable(x: Any) -> bool ...
fun reflect.invoke(entry: Entry, args: [Any]) -> Any ...
fun reflect.call(owner: string, name: string, args: [Any]) -> Any ...
fun reflect.type_of(v: Any) -> Type ...
fun (self VariantSpec) value() -> Optional<Any> ...
```

`type_of` 上方还有一句注释，直接关系到本题：

> 任意具体值经 A2/A4 隐式装箱进 Any（**能推断时 A1 直接替换**，推断不出时运行期 Any）
> ⇒ `type_of(5)` / `type_of("s")` / `type_of(p)` 全部可用。

#### 3.4.2 实测：单值 `Any` 形参**不做 A1 替换，而是在调用点装箱**

`u_any2_userfn.aura`（`fun show(x: Any) -> string`）：

```cpp
// u_any2_userfn.cpp:73, 96, 103
aura_rt::GcString* show(aura_rt::reflect::Any x);        // ← 形参就是真 Any
show(aura_rt::reflect::Any::of_int(typeInfoOf("int"), 5));      // ← 实参位装箱
show(aura_rt::reflect::Any::of_ptr(typeInfoOf("string"), ...)); // ← string 也装箱
```

**关键：变量传参同样会装箱**（`u_any3_var.aura`，`let x: Any = 5; reflect.type_of(x)`）：

```cpp
// u_any3_var.cpp:73
reflect::type_of(aura_rt::reflect::Any::of_int(aura_rt::reflect::typeInfoOf("int"), x));
```

即：`let x: Any = 5` 在**声明点**被 A1 特化成 `int32_t x`（零成本 ✓），
而传给 `v: Any` 形参时**自动包成 `Any::of_int(t, x)`**（A4 使用点装箱 ✓）。
**「变量 → 单值 `Any` 形参」这条转换是既有的、可用的。**

#### 3.4.3 同一文件里的完美对照

`u_any4_both.aura` 在一次编译里同时含两条路径：

```cpp
// :90  单值 —— ✅ 正常
let x: Any = 5;
reflect::type_of(Any::of_int(typeInfoOf("int"), x));

// :123 容器 —— ❌ 缺转换
let a: [Any] = [21];                    // A1 特化 ⇒ Array<int32_t>*
return first(a);                        // cannot convert 'Array<int>*' to 'Array<Any>*'
```

**同一个 A4 语义、同一次编译，单值装箱做了、容器级没做。**

#### 3.4.4 更正 v1 的推理错误

v1 写「G-2 违反 A1」，**这个推理是错的**，错在把两个位置混为一谈：

| 位置 | 走哪条规则 | 是否装箱 |
| :-- | :-- | :-- |
| **声明点**（`let x: Any = 5`） | **A1**：inner 可推断 ⇒ 渲染成 `int32_t` | 不装箱（零成本）✓ |
| **形参位**（`x: Any`） | **A4**：形参没有初值，inner **恒空** ⇒ 就是真 `Any` | **调用点装箱** ✓ 已实现 |
| **返回位**（`-> Any`） | **A1**：靠 `return` 语句回填 inner（bug-173 刚修） | 可推断则不装箱 |
| **实参位**（传给 `Any` 形参） | **A4**：使用点装箱一次 | 装箱 ✓ 已实现 |

⇒ **形参位从来不走 A1**（没有初值可推断），它一直是「真 `Any` + 调用点 A4 装箱」。
所以「把 `[int]` 逐元素装箱成 `[Any]`」**不是对 A1 的违背，正是 A4 在容器上的同构应用**。

**结论：G(b) 是真缺陷**（A4 使用点装箱在容器级缺失），归类应从「设计未覆盖」移到「真 bug」。

### 3.5 三个候选方案

#### 方案 G-1：形参单态化（隐式泛型）

把 `[Any]` 形参等价改写为泛型：`fun first(xs: [Any]) -> Any` 在每个调用点按实参元素类型特化。

- **优点**：完全符合 A1（零成本）；`first(a)` 直接生成 `Array<int>*` 版本。
- **致命代价**：**与 Aura 的函数值一阶化冲突**。函数一旦要能作为值（`Callable`、接口方法、
  `reflect.invoke` 的目标），就必须有**唯一的、erasure 后的签名**。`[Any]` 若随调用点特化，
  它的函数值签名是什么？只能退化成 `Array<Any>*`——那时仍需要转换。
  即：**隐式泛型无法与一阶函数共存**，除非把 `[Any]` 显式写成 `<T> [T]`。
- **另一代价**：Sema 要为每个非泛型函数做「按调用点克隆」的单态化，改动面巨大。

#### 方案 G-2：容器级转换（逐元素装箱）—— ✅ 本鲸鱼娘推荐

调用点把 `Array<int>*` 转成 `Array<Any>*`（生成复制循环，逐元素复用 `Any::of_int` 等构造面）。

- **优点**：`first(a)` 能编译；**与单值 `Any` 形参完全同构**（§3.4.2/3.4.3 已证单值转换是既有行为）；
  语义直观（「`[Any]` 就是 `Array<Any>`」）；`reflect.invoke(e, args)` 拿到变量实参表也能用。
- **"违反 A1" 的指控已撤回**：A1 管的是**声明点**；形参位 inner 恒空、走 A4 使用点装箱，
  所以容器级装箱是 A4 的同构应用，不是对 A1 的违背（详见 §3.4.4）。
- **唯一真实的代价**：容器转换是 **O(n)**（单值是 O(1)）。缓解方式：只在目标形参**标注类型确实是
  `[Any]` / `Array<Any>`** 时才转换（用户显式写了 `Any`，是他自己要的装箱），并对已 `is_same`
  的类型直接跳过（`Array<Any>` 传 `Array<Any>` 零开销）。
- **实现落点**：`genCallExpr` 实参循环里，接收者/形参类型是 `ListSemType(elem=动态 Any)` 且
  实参静态元素类型不同 ⇒ 生成 IIFE 复制循环。与 bug-174（`append` 元素位）用**同一套**
  `genAnyParamBoxing` 单元，只是一个在容器内、一个在容器整体。

#### 方案 G-3：Sema 拒绝 + 引导（v1 原推荐，现降级为兜底）

`[Any]` 形参只接受**本来就是 `Array<Any>` 的值**；传 `Array<int>` 时 Sema 报定向错误：

```
error: argument 1 of 'first' expects '[Any]' but got '[int]';
       '[Any]' arguments must be boxed explicitly (write '[box(x)]' or a '[Any]' literal)
```

同时**保留已工作的 P1（字面量直传装箱）**——那是 A4 的标准使用点，不需要改。

- **优点**：
  - A1 完全不受损（没有任何隐式 O(n) 转换）；
  - 与 A3 自洽：A3 允许 `[Any]` **声明**跟着元素推断，那是零成本的；形参则要求实参**已经是** `[Any]`；
  - 改动面小：Sema 的实参校验里加一条「list 元素类型不兼容且目标元素是 `Any`」的定向分支；
  - 用户有清晰出路：字面量（已工作）+ 显式 `box()`（bug-172 修好后可用）。
- **代价**：
  - `let args: [Any] = [a, b]` 然后 `reflect.invoke(e, args)` 会失败（`args` 是 `Array<int>`）。
    用户必须写 `reflect.invoke(e, [a, b])`（字面量，能用）或 `[box(a), box(b)]`。
  - 需要**配套**把错因说清楚，否则用户会像外审报告那样认为「`reflect.invoke` 不可用」。

### 3.6 本鲸鱼娘的建议（v2，已改判）

**走 G-2（容器级逐元素装箱）**，理由三条：

1. **一致性是硬证据**：单值 `Any` 形参的装箱是既有实现（§3.4.2），`[Any]` 缺同构能力 ⇒
   这是**做了一半**，不是设计选择。留一半才是真正的不一致。
2. **A1 没被违背**：形参位 inner 恒空 ⇒ 走 A4 使用点装箱。v1 的「G-2 违反 A1」是误判，
   已在 §3.4.4 更正。真正违反 A1 的是外审报告建议的「让 `let a: [Any] = [21]` 也装箱」——
   那条改的是**声明点**，仍然否决。
3. **否则 `reflect.invoke` 对变量实参表不可用**：`let args: [Any] = [a, b]` 是人之常情的写法，
   G-3 会让它报错，把用户逼回字面量。

**G-3 降级为「兜底」**：若主人认为 O(n) 隐式转换不可接受，则退到 G-3，
但**必须同时**把诊断写成「`[Any]` 形参请传 `[Any]` 字面量或显式 `box()`」，
否则用户无法自己找到出路。

**排期建议**：
- **G-2 本体**：`genCallExpr` 实参位容器转换，与 bug-174 共用 `genAnyParamBoxing` 单元；
  建议**并入批 4**（同属 CodeGen 实参/元素装箱面）。
- **bug-172 应排在 G-2 之前**：`__adapt` 把 `Any` 当指针不修，即使 G-2 通了，
  `first([21])` 这条已装箱的路径仍然在 thunk 处炸（§5.1 已记），端到端验证不了。

### 3.7 已定的结论（无需再裁定）

- **`[Any]` 形参 = 真 `Array<Any>` + 调用点容器级装箱**（G-2）。
  **不需要**去改 `plan/reflect-any-design.md` 补「A1 例外」——因为 A1 本来就没管形参位（§3.4.4）。
- **G-1（形参单态化）否决**：与函数值一阶化存在原理性冲突（函数值必须有唯一 erasure 签名）。
- **仍未定的一条**（与 G(b) 无关，属 C 条延伸）：`Any::as_int()` 等在 kind 不匹配时
  该抛 `TypeError` 还是保持静默返回 `0`。现状是静默（`runtime/builtin/reflect.cpp:351-359`），
  与 A3「运行期 `TypeError`」的精神不符；这决定 C 条的文档怎么写。

---

## 4. 三条汇总

| 条目 | 性质 | 本鲸鱼娘建议 | 改代码量 | 需主人裁定 |
| :-- | :-- | :-- | :-- | :-- |
| **B** | parser 能力缺口（与 bug-161 同型遗留） | **B-a 实现显式类型实参**（parser 前瞻 + AST 字段 + 复用现有推断链） | ~4 处 + 2 单测 | **要** |
| **C** | README 一句话写错（实现与设计一致） | **改 §17.6.6 一句 + 补示例**；可选加定向诊断 | 1 行文档（+10 行诊断） | 不要 |
| **G(b)** | A4 容器级装箱缺失（与单值 `Any` 不同构）⚠️ **已改判为真 bug** | **G-2 容器级逐元素装箱**（复用 `genAnyParamBoxing`）；并**优先修 bug-172** | ~1 处实参位 + 1 正例单测 | 否（已定 G-2） |

**优先级**：C（马上能做，纯文档）→ **bug-172**（解锁 P1，影响面最大）→ **G(b)/批 4**（真 bug 收口）→ B（能力补齐）。

---

## 5. 本轮取证附带的两个发现

### 5.1 bug-172 实际挡住了 `[Any]` 字面量的端到端验证

P1 的装箱是对的，但 `__adapt` thunk 一生成就坏（`u_g2_lit.cpp:133`）。
这意味着**任何「接受可调用值」的 `[Any]` 用法都无法验证到运行结果**。
批 3 的 bug-173 要碰 `__adapt` 的**上游**（返回位特化），红线是「不许改 `__adapt` 本身」——
两者不冲突，但 bug-172 修好后需要**重新跑一遍 P1** 才能确认 G(b) 的最终形态。

### 5.2 `READMEs/17` §17.6.6 的示例缺失不止一处

§17.6.6 通篇只给了 `by #f` 的**声明**示例（`small_params` 用 `t.params.len() <= 3`），
**没有任何一个例子用到 `#reflect.metadata()` 或 `#reflect.target()`**。
这正是 C 条错误能长期存活的原因——写文档的人没照着跑过。
修订时建议**至少补一个端到端可编译的示例**（就用本文 §2.3 的第 2 条）。

---

## 附录：本文所有探针与实测命令

```powershell
$env:PATH = 'C:\msys64\ucrt64\bin;' + $env:PATH
cd D:\you\Aura

# B 条
.\build\aurac.exe scripts\_ct2_probe\u_b1_explicit.aura -S   # error: expected declaration (got "<") @ 4:11
.\build\aurac.exe scripts\_ct2_probe\u_b2_infer.aura   -S   # 通过

# C 条
.\build\aurac.exe scripts\_ct2_probe\u_c1_readme.aura  -S   # '#' member access requires a compile-time record
.\build\aurac.exe scripts\_ct2_probe\u_c2_list.aura    -S   # 求值到 predicate returned false（类型链全通）
.\build\aurac.exe scripts\_ct2_probe\u_c3_list_true.aura -S # ms[1] 索引 ⇒ 编译通过；ms[2] ⇒ list index out of range

# G(b)（需先 --cpp 生成，再 g++ 才能看到真实错因）
.\build\aurac.exe scripts\_ct2_probe\u_g1_var.aura --cpp scripts\_tmp\u_g\u_g1_var.cpp -S
.\build\aurac.exe scripts\_ct2_probe\u_g2_lit.aura --cpp scripts\_tmp\u_g\u_g2_lit.cpp -S
g++ -std=gnu++20 -O1 -w -I runtime scripts\_tmp\u_g\u_g1_var.cpp -o ... -L runtime/build -laura_rt
#   u_g1_var ⇒ cannot convert 'Array<int>*' to 'Array<Any>*'      （G(b) 本体）
#   u_g2_lit ⇒ invalid static_cast from 'Any' to 'GcObject*'       （bug-172）
```

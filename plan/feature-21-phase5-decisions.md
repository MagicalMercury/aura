# Phase 5 需要主人裁定的事项（通俗版）

> **怎么用**：每条先看「一句话」，再看「例子」，最后在「方案」里选一个（或者写「保留待定」）。回应时按「第 N 条：A / B」列出来就行，本鲸鱼娘照你的选择改 plan。
> **背景**：Phase 4a/4b 已经做完（`#type` 挂载 + 编译期 `type_of`/`type_equal`/`collect`）。Phase 5 要做三件事：① `#where` 五界校验；② `#fun` 返回 `Code` 检查；③ 完整 reflect（运行期表 + API）。下面 20 条都是**原稿没写死、或者原稿和旧裁定打架**的地方，只有主人能拍板。

---

## 一、五界与语法（第 1–8 条）

### 第 1 条：`Self impl` 这种界，编译器现在**不认识**，怎么加？（P5-D1）

**一句话**：`#where { method : Self impl Tickable }` 现在直接**语法报错**（`Self` 出现在"界"的位置，解析器不认）。要支持它，就得给"界"的 AST 加一种新形态。

**例子**：
```aura
#type TickHook #where { method : Self impl Tickable } = { priority: int = 0 }
fun (self Player impl Tickable) tick() -> None { }   // 应通过
fun (self Player) ping() -> None { }                 // 应报错（没 impl Tickable）
```

**方案 A（新增一种界）**：`Bound` 里加 `Kind::SelfImpl`，解析器专门认 `Self impl X`。
- 代价：改 AST、Parser、打印器（约 3 个文件）。
- 好处：语义最清楚，这个界就是特殊的。

**方案 B（复用 `impl` + 一个"是 Self"的开关）**：`Bound{Kind::Impl, selfQualified=true}`。
- 代价：小一点，但所有判断"界是什么"的地方都要看开关，容易漏。
- 好处：AST 改动少。

**为什么需要你裁**：旧裁定 B-06 说「`Self` 不是关键字」；原稿 §6.3 又要求 `Self impl I` 是"复合界"。两者打架，先看第 2 条。

**不裁的后果**：Phase 5 做不了 `Self impl`，原稿 §6.7 第一组例子永远红。

---

### 第 2 条：`Self` 到底算不算关键字？（P5-D16）

**一句话**：旧裁定 B-06 说「`Self` 不是关键字，只是普通名字」；但原稿要用它当"复合界"。这决定第 1 条能不能动。

**例子**：
```aura
where { Self impl Comparable }          // 泛型侧：Self 在"目标"位置（现在已合法）
#where { method : Self impl Tickable }  // 挂载侧：Self 在"界"位置（现在是语法错误）
```

**方案 A（保持 B-06：Self 不是关键字）**：
- 后果：`#where` 里 `Self impl I` **不支持**；原稿 §6.3/§6.7 的相关例子要**改原稿**（改成 `method : impl Tickable` 之类）。
- 好处：不动 Parser，不破坏旧裁定。

**方案 B（推翻 B-06：Self 变成"上下文关键字"）**：
- 做法：只在 `#where` 的 `:` 后面、且目标是 `method` 时，把 `Self` 当关键字。
- 代价：Parser 要加"看上下文"的逻辑；用户在 `#where` 里不能用 `Self` 当类型参数名。
- 好处：原稿例子能原样跑。

**为什么需要你裁**：这是"原稿 vs 既有裁定"的正面冲突，必须你拍。

**不裁的后果**：第 1 条没法动，Phase 5 卡在这里。

---
### 第 1、2 条的裁定
我记得我可能在别的会话里说过，我希望self是一个builtin的reflect变量，并非一个关键字。

---

### 第 3 条：`method impl I` 到底怎么查？（P5-D5，原稿 §13 #11）

**一句话**：`#where { method : impl Tickable }` 要检查"这个方法所属的类型有没有 impl Tickable"。查法有两种，原稿自己都标了"待裁定"。

**例子**：
```aura
#type H #where { method : impl Tickable } = { }
fun (self Player impl Tickable) tick() -> None { }   // 应该通过
```

**方案 A（看"有没有 impl 声明"）**：查编译器已经建好的 impl 表，有 `Player impl Tickable` 就通过。
- 好处：跟语言现状一致（Aura 要求显式 impl）。
- 代价：如果接口有类型参数（`Comparable<Point>`），表里存的是裸名 `Comparable`，比较时忽略 `<Point>`。

**方案 B（看"结构匹配"）**：比较"实现的方法集合"是否覆盖接口要求。
- 好处：更宽松。
- 代价：编译器现在没有这个判定，实现量大，而且和"必须显式 impl"的设计冲突。

**为什么需要你裁**：原稿 #11 明确写着待裁。

**裁定**：选A

---

### 第 4 条：`impl` 界用在 `fun` / `interface` 上怎么办？（D15 的一部分）

**一句话**：原稿只示范了 `impl` 用在 method 和 type 上；写在 `fun`/`interface` 上时，是报错还是直接判"不满足"？

**例子**：
```aura
#type H #where { fun impl Tickable } = { }   // 这算什么？
```

**方案 A（明确报错）**：`'impl' bound is not defined for 'fun' targets`。清楚，不会悄悄放行。
**方案 B（判 false）**：不报错，但用户会困惑"为什么永远挂不上"。

**为什么需要你裁**：原稿没写，属于新增行为。

**裁定**：选A

---

### 第 5 条：`throws` 用在 `type` / `interface` 上怎么办？（D15 的一部分）

**一句话**：同上。`throws` 只对函数/方法有意义。

**方案 A（报错）**：`'throws' bound is not defined for 'type' targets`。
**方案 B（判 false）**。

**裁定**：选A

---

### 第 6 条：非 `Code` 的 `#fun` 带 `#where` 怎么办？（P5-D15）

**一句话**：原稿 §6.1 说「非返回 `Code` 的 `#fun` 不被挂载，`#where` 无意义」——但"无意义"到底是不报错、静默忽略，还是报错？

**例子**：
```aura
#fun not_code() -> int { return 1 }
#where { fun }        // 这行怎么处理？
```

**方案 A（报错）**：`'#where' on a non-Code '#fun' is meaningless`。
**方案 B（忽略）**：静默不检查。
**方案 C（警告）**：编译器现在没有 warning 机制，要新增。

**为什么需要你裁**：原稿只说"无意义"，没规定处置方式。

**裁定**：之后做警告机制选C（P5结束后立刻做，P5先不做这个了）

---

### 第 7 条：`#reflect.type(#Player)` 会被 Phase 2 提前杀掉，怎么救？（P5-D21 / D6）

**一句话**：`#reflect.type(#Player)` 里的 `#Player` 在 Phase 2 展开 `#const` 时被当成"没定义过的 `#const`"直接报错，走不到 reflect。要加豁免。

**例子**：
```aura
fun main(io: Io) throws {
    let t = #(#reflect.type(#Player))    // 现在：'#const' reference '#Player' is not defined
}
```

**方案 A（ExpandConst 加豁免）**：在 `#reflect.type(...)` 的实参位置，`#Player` 不是已定义 `#const` 就**跳过检查**（交给后面的类型查找）。
- 代价：改 Phase 2 的 `ExpandConst`。
- 好处：保留原稿 `type(#T)` 语法。

**方案 B（换语法）**：不用 `#Player`，写成 `type(Player)`（裸名，靠类型索引查）。
- 代价：与原稿语法不同（原稿是类型实参）。
- 好处：不用动 Phase 2。

**为什么需要你裁**：这决定 `type(#T)` 的写法能不能保留。

**裁定**：选A（但改法不应该是这样，应该是检查#XXX是否是#类型）

---

### 第 8 条：`#reflect.type("Player")` 字符串形态要不要保留？（P5-D10 / D6）

**一句话**：原稿编译期是 `type(#T)`（类型实参）；我先做了 `type("Player")`（字符串）这条更容易的路。要不要保留？

**方案 A（保留字符串形态）**：标【新增】，和类型实参并存（两种写法都支持）。
**方案 B（只留原稿形态）**：不做字符串形态，只支持 `type(#T)`。

**为什么需要你裁**：字符串形态是原稿没有的新增。

**裁定**：选B

---

## 二、reflect 与运行期（第 9–16 条）

### 第 9 条：`invoke` / `call` 放 5b 还是推到 5c？（P5-D17）

**一句话**：动态调用 `invoke(entry, args)` 需要 `Any`（运行期值）和 `Config`（元数据配置）这些类型，而 5b 本来不做它们。要么把 `invoke/call` 推到 5c，要么 5b 做最小 `Any/Config`。

**例子**：
```aura
for e in reflect.collect("EventRegister") {
    bus.register(e.metadata[0].config["event"], reflect.invoke(e, ...))
}
```

**方案 A（推 5c）**：5b 只做 `collect`/`type`/`type_of`/`type_equal`/`callable`；`invoke`/`call` 5c 和 `by #f` 一起做。
- 好处：5b 小、能先交付。
- 代价：原稿 §10.5 的示例暂时跑不了。

**方案 B（5b 做最小 `Any/Config`）**：定义 `Any`（运行期值 + 静态类型）和 `Config`（string→string 字典）。
- 好处：示例能跑。
- 代价：`Any` 的类型推断约束（原稿 §10.2）要一起设计，工作量大。

**为什么需要你裁**：这决定 5b 的交付大小。

**裁定**：选B

---

### 第 10 条：5b 的 `collect` 返回什么？（P5-D18）

**一句话**：原稿 `collect` 返回 `[Entry]`，但 `Entry` 里有 `metadata.config`，而 5b 不做 `Config`。要么返回"缺字段的 Entry"，要么先返回一个更简单的子集。

**方案 A（专用 `AnnotEntry`）**：5b 的 `collect` 返回 `{name, kind, annotations}`，类型名不叫 `reflect.Entry`。
- 好处：诚实，不假装完整。
- 代价：用户代码之后要从 `AnnotEntry` 迁移到 `Entry`（5c）。

**方案 B（最小 `Config` + 完整 `Entry`）**：5b 定义 `Config{fields: [string]string}`，`Entry.metadata.config` 可用。
- 好处：原稿形态一致。
- 代价：`Config` 字段集合、`Any`、`Metadata` 都要先定。

**为什么需要你裁**：这决定 5b 的 API 形状。

**裁定**：选B

---

### 第 11 条：`reflect.type("E")` 命中 `#type E` 还是 `type E`？（P5-D19）

**一句话**：`type("E")` 可能同时命中 `#type E`（编译期）和 `type E`（运行期）；它们在 Aura 里本来是两个命名空间。

**方案 A（运行期优先，同名报歧义）**：`type("E")` 只查运行期类型；`#type E` 用编译期的方式查。同名不报错但优先运行期？
**方案 B（`#type` 优先）**。
**方案 C（分命名空间）**：`reflect.type()` 只查运行期类型；要看 `#type` 就用 `#reflect.type("E")`（编译期）。**同名互不干扰**。

**为什么需要你裁**：原稿 `reflect.type` 是运行期类型，`#type` 不是运行期类型；但名字空间并存，必须定查法。

**裁定**：看不懂哪里出问题了？看看原稿，确定没有相关内容吗？

---

### 第 12 条：`#type` 挂到 `interface` 上，运行期 `collect` 看不到（P5-D9/D18）

**一句话**：Phase 4 允许把 `#type` 挂到 `interface`，但 5b 不产出 `InterfaceEntry`，所以运行期 `collect` 读不到它。

**方案 A（先记「已知缺口」）**：文档显著说明；Phase 5 后补。
**方案 B（5b 补 `InterfaceEntry`）**：多一类条目，工作量 +1。

**为什么需要你裁**：原稿 #6（`#interface` 定位）本身也待裁。

**裁定**：选A，记得之后把原稿待裁定的内容也列一下

---

### 第 13 条：`type_equal` 是"名字比较"还是"条目 id"？（P5-D14）

**一句话**：原稿语义是"同一条目"；4b 用的是名字比较（近似）。升级到 id 需要给 `reflect.Type` 值存一个 id，而 `Value` 没有藏 id 的地方。

**方案 A（5a 先保持名字比较）**：标近似，Phase 5 后再说。
**方案 B（升级 id）**：需要在 `Value` 加隐藏字段或独立表，影响 `==`/回写/计费。

**为什么需要你裁**：精度 vs 工作量。

**裁定**：看不懂什么意思，详细解释一下，名字比较和条目id有什么区别？

---

### 第 14 条：`reflect` 是"硬编码哨兵"还是"预定义 #type"？（P5-D11）

**一句话**：原稿建模甲要求 `#reflect` = 预定义 `#type` + 单例 `#const`；4b 实际用了硬编码哨兵（`\x1freflect`）。要不要改回原稿？

**方案 A（维持硬编码，标偏离）**：简单、已经在跑。
**方案 B（改成预定义 `#type` + `#const`）**：忠于原稿，但要改声明/求值/名字解析三层。

**为什么需要你裁**：这是"原稿建模"与"可实现性"的取舍。

**裁定**：选B

---

### 第 15 条：注解数据怎么从编译期带到运行期？（P5-D20）

**一句话**：Phase 4 求值完的字段值只存在 `MountTable`（编译器内存），CodeGen 看不到。要么补"写回 AST"，要么 `MountTable` 走 main 传给 CodeGen。

**方案 A（EvalPass 回写 AST）**：B 阶段把字段值写成字面量节点。
- 好处：CodeGen 直接读 AST，符合现有架构。
- 代价：改 EvalPass（Phase 4 代码），有回写守卫风险。

**方案 B（MountTable → CodeGen 通道）**：main 把表序列化传给 CodeGen。
- 好处：不动 Phase 4。
- 代价：新增跨模块合并/序列化代码。

**为什么需要你裁**：两种实现路线差异大。

**裁定**：见reflect相关feature，好像有相关内容如果没有走B

---

> 有一个问题：我忘了有没有跟你说过，reflect库其实分两部分，大部分内容编译期和运行时都要实现一份，就比如collect，type这种。可能在原稿里有。

---

### 第 16 条：零成本裁剪的粒度（P5-D9）

**一句话**：`reflectUsed_` 是全局判据（任一模块 import reflect 或任一注解）。要不要更细（按模块/按符号）？

**方案 A（全局）**：简单；有注解就全量生成。
**方案 B（按模块）**：更省产物，但 feature-18 的符号/帧表是全量的，容易冲突。

**裁定**：选B

---

## 三、Code 与工程口径（第 17–20 条）

### 第 17 条：`Code` 怎么判定？（P5-D13）

**一句话**：`#fun ann() -> Code` 里的 `Code` 现在只是个普通类型名。

**方案 A（按裸名判断 `NamedType("Code")`）**：简单；Phase 6 再收紧。
**方案 B（等 Phase 6 定义 `Code` 类型）**：Phase 5 做不了 Code 检查（原稿 §4.4 的 Phase 5 交付落空）。

**裁定**：选B

---

### 第 18 条：报错挂在哪个节点上？（P5-D12）

**方案 A（挂载点声明 `rec.decl`）**。
**方案 B（前缀节点 `#X{...}`）**。
影响：错误信息指向的行号不同。

**裁定**：选B

---

### 第 19 条：`by #f` 放 5c 还是提前？（P5-D2）

**方案 A（5c）**：需要 `Target` + 挂载上下文。
**方案 B（5a 一起做）**：要做 `Target` 字段集合（原稿 #24 待裁）。

**裁定**：选A

---

### 第 20 条：`Target` 的字段集合（原稿 #24）

**方案 A（最小：kind/name/params/ret）**。
**方案 B（等 reflect 库设计）**。

**裁定**：选B

---

## 附：回应模板

```text
第 1 条：A
第 2 条：B
第 3 条：保留待定
……
```

没把握的就写「保留待定」，本鲸鱼娘先不实现那条（plan 里保留【待裁定】标记），等主人想清楚再补。

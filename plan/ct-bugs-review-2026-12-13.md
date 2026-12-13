# 外审报告（`plan/CT_BUGS_REPORT.md`）逐条复核裁定 —— 2026-12-13

> 外审在两轮里报了 BUG-A..S 共 19 条（含 §一 EventLoop Linux 版）。
> **业主提醒：部分可能是设计取舍 —— 外审拿不到设计文档。**
> 本文是 Lead 用**设计记录**逐条复核后的定性结果；每条都标了依据与「正确修复方向」。

## 0. 方法

对每条依次做三件事：
1. 在 `READMEs/` / `plan/`（含权威原稿 `plan/done/question.txt`）/ `issues/` 里找设计依据；
2. 在当前 HEAD 上**实测复现**（探针在 `scripts/_ct2_probe/`）；
3. 结论只给三种：**真 bug**（与记录矛盾）/ **设计**（符合记录）/ **设计未覆盖**（记录里没有）。

## 1. 结论总表

| # | 现象 | 判定 | 设计依据 | 正确修复方向 |
| :-- | :-- | :-- | :-- | :-- |
| A | 引述展开绕过重复声明 | **真 bug**（Sema 漏检） | 普通代码能报 duplicate，展开后没重跑注册 | Sema：展开后重跑声明注册/去重 |
| B | 泛型 `#type` 不收 `#C<int>{...}` | **设计未覆盖** | `READMEs/17` §17.6.2 挂载示例只有 `#Tag{...}` | 文档补注，或作为增强排期 |
| C | `metadata()` 返回 List | **设计**（README 错） | `plan/done/question.txt:880` `metadata: [reflect.Metadata]`；`plan/done/feature-21-phase4.md:242` | 改 README §17.6.6 + 错误文案加提示 |
| D | interface 挂载静默通过 | **真 bug** | `READMEs/17` §17.7 明确有该诊断 | `MetaMountChecker`：interface 检查**移出** `if (rec.meta->mountWhere)` |
| E | `for ch in s` | **真 bug** | `READMEs/08` §8.2「字符串遍历（字符级）」 | CodeGen：UTF-8 码点循环（bug-163） |
| F | `io.println(5)` | **真 bug**（Sema 漏校验） | `builtins/io.aurai:21` `println(msg: string)` | Sema：`...` 桥接复用 `CallInfer` 校验（bug-162） |
| G | `[Any]` 字面量 | **(a) 设计 / (b) 真 bug（已改判）/ (c) 真 bug** | (a) A1「能推断⇒替换」；(b) **A4 容器级装箱缺失**——单值 `Any` 形参早已调用点装箱（`type_of(Any::of_int(...))` 实测），`[Any]` 缺同构能力；(c) A4 使用点装箱 | (b) CodeGen：实参位容器级逐元素装箱；(c) CodeGen：`append` 元素位装箱 |
| H | 返回 `Any` 的函数 | **真 bug**（归因与报告不同） | `plan/reflect-any-design.md` §2.1「genLet / 形参绑定 / **返回位**」 | CodeGen：A1 返回位特化（**不是** callable adapt 分类） |
| I | 聚合字面量内联导入类型裸名 | **真 bug** | bug-147 家族：跨模块必须限定 | CodeGen：IIFE 返回类型走单源 |
| J | `match` 导入枚举裸标签 | **真 bug** | 同上 | CodeGen：变体标签带前缀 |
| K | `throw` 自定义字段 / `path` | **真 bug**（业主裁定走实现侧） | `READMEs/10` §10.1:17 列入 `path` | 补 `Error.path` + 自定义字段走 `extra` |
| L | `s[i]` | **真 bug**（Sema 该拒绝） | README 从未承诺字符串索引 | Sema 拒绝（bug-164） |
| M | `s.concat(t)` | **真 bug**（发射约定） | `runtime/builtin/string.h:54` `const GcString&` | 实参按形参种类解引用（bug-165） |
| N | 递归泛型 `Optional<Self<T>>` + `none()` | **真 bug**（一致性缺口） | 空列表/some 都能代入，`none()` 漏 | CodeGen：`make_none<X>` 做类型代入 |
| O | 导入枚举 + 物化 thunk | **真 bug** | 跨模块必须限定 | CodeGen：`genCallableObjValueWrap` 走 `mapType` |
| P | 本地 record impl **导入**接口 | **真 bug** | impl 是设计内能力 | CodeGen：`allIfaces_` 并入导入接口 |
| Q | 传递 import | **真 bug**（**方向相反**） | `READMEs/12-modules.md:126`「**import 不透传**」 | **Sema 拒绝**（❌ 不是「codegen 追定义模块」） |
| R | 导入函数赋 `Callable` | **真 bug** | `READMEs/05-functions.md:168`「可容纳任何可调用值」 | CodeGen：现场构造 `CallableObj` |
| S | 导入 record impl **本地**接口 | **真 bug** | 同 P | 适配器由 impl 声明模块生成；方法体不做成员定义 |

## 2. 「报告方向错了」的三条（最重要）

| 报告的建议 | 记录怎么说 | 实际该修 |
| :-- | :-- | :-- |
| Q：codegen 应追到**定义模块** | 「import 不透传」 | **Sema 拒绝**；追定义模块**违反设计** |
| G：字面量应装箱成 `Any` | A1：能推断⇒**零成本替换** | 只有 `append` 元素位该装箱 |
| H：callable adapt 把 `Any` 归进指针分支 | §2.1 明确「**返回位**」也要 A1 特化 | 返回位特化缺失，adapt 分类只是**下游症状** |

## 3. 统计与排期

```
真 bug          18 条（A D E F G(b) G(c) H I J K L M N O P Q R S）
设计            1 条（C）
设计未覆盖      1 条（B）
```

> **2026-12-13 改判**：G(b) 从「设计未覆盖」改为**真 bug**。触发是业主提醒「reflect 有一条链路
> 会用 `Any` 作参数变量」——查证发现单值 `Any` 形参**早已在调用点装箱**
> （`type_of(Any::of_int(typeInfoOf("int"), x))`），而 `[Any]` 缺同构能力。
> 取证与更正见 `plan/ct-uncovered-design-2026-12-13.md` §3.4。

| 批次 | 内容 | 状态 |
| :-- | :-- | :-- |
| 批 1 | F · E · L · M（bug-162..165） | ✅ `a9553ae` |
| 批 2 | I · J · O · P · Q（bug-166..170）+ S（bug-171 适配器单轨） | ✅ `5ecb4c6` / `8facf8f` |
| 批 3 | H · G(c) · N · R（bug-173..176） | ✅ `8c6de2b` |
| 批 4 | A · D · G(b) + bug-180（Any 读取面抛 TypeError） | ✅ `05fbb72` |
| 批 5 | bug-172（Any 经 thunk 装箱保真）+ bug-182（同层重声明报错） | ✅ `1c2058d` |
| 批 6 | bug-183（容器字面量装箱 6 条）+ bug-184（CodeGen 作用域栈） | ✅ `b6ff073` / `da548e3` |
| 批 7 | 外审 **B**（bug-185）+ 缺陷 Y（bug-186：bug-173 返回位特化后不能值化） | ✅ `297667f`（B 的约束校验缺口另登记 bug-190） |
| 批 8 | 缺陷 X（bug-187）+ 元组 Any（bug-188）+ L2（多签名诊断）+ L3（方法重声明） | ✅ `82c7c79` |
| 批 9 | **K**（bug-189：`Error.path`）—— 外审最后一条；自定义字段拆出 bug-191（feature 级） | ✅ `f4740b0` / `8185ec3` |
| 批 10 | **L1**（bug-192：接口视图过 erased thunk；CodeGen 生成 `<View>Box` + desc） | ✅ `6f0d971`（跨模块 Lead 补验 114） |
| 批 11 | 内置接口视图补 box（bug-193：`Stringer`/`Comparable<T>`/`Iterator<T>`） | ✅ `0fbdb82`（Lead 复验全绿） |
| 批 12 | 跨模块同名方法漏检（bug-194：查重表不清空 + `importExports` 直写） | ✅ `96999ca`（+2 单测 → 基线 2089；派生 bug-195） |
| 批 13 | 方法 receiver 类型存在性校验（bug-195） | ✅ `0fb4e20`（+2 单测 → 基线 2091；Lead 复验发现派生 bug-196/197） |
| 批 14 | 泛型元数据 `where` 约束校验（bug-190） | ✅ `31c9a45`（+5 单测 → 基线 2096；Lead 14 探针全绿） |
| 批 15 | 方法 receiver 的非法形态改 Sema 拒绝（bug-196 接口 / bug-197 泛型实例化） | ✅ `6c58890`（+6 单测 → 基线 2102；派生 bug-198） |
| 批 16 | Parser receiver 嵌套实参级联收敛（bug-198：8 条 → 1 条可执行建议） | ✅ `79d66b7`（+4 单测 → 基线 2106；派生 bug-199） |
| 批 17 | receiver 省略实参收敛（bug-199）+ 视图 Box 丢模板实参（bug-200） | ✅ `50c9aec`（+5 单测 → 基线 2111；**bug-200 根因修正**） |
| 文档 | C（README §17.6.6 列表语义）✅ + `as_int` 抛 TypeError 同步 §17.6.5 ✅ | 完成 |

> **编号对照**：A→177、D→178、G(b)→181、S→171、F→162、E→163、L→164、M→165、I→166、J→167、
> O→168、P→169、Q→170、H→173、G(c)→174、N→175、R→176、**B→185**、**K→189**；
> 批 4 新发现 →180（Any 读取面）；批 5 →182（同层重声明）；批 6 →183/184；
> 批 7 →186（Y）；批 8 →187（X）/188（元组）；批 9 →189；批 10 →192（L1）；
> 批 11 →193（内置接口视图无 box，批 10 §8 遗留 1 的正式登记）；
> 批 12 →194（跨模块同名方法，L3 遗留 1）；批 12 派生 →195（receiver 类型不校验存在性）；
> 批 13 派生 →196（内置接口作 receiver）/ →197（泛型实例化 receiver），两者已由批 15 修复；
> 批 15 派生 →**198**（嵌套实参 `Stack<Array<int>>` 的 Parser 1 根因 + 7 级联噪音）；
> 批 16 派生 →**199**（省略 receiver 泛型实参）；批 16 Lead 复验派生 →**200**。
> **bug-200 的根因在批 17 被修正**（这是本轮最重要的一次判断纠正）：
> 初判「CodeGen 生成 impl 适配器时没拼 `implTypeArgs`」**不成立** —— 实测适配器早就是
> `Cmp<Point*>`、收集处 `CodeGen.cpp:629-633` 也早已存在。
> **真根因是批 10（bug-192）新增的接口视图装箱结构 `<View>Box`
> （`DeclGen.cpp:452-464`）对泛型接口生成了裸模板名**：
> `Cmp v;` / `offsetof(Cmp, self)` ⇒ **只要文件里声明了用户泛型接口就必坏，与 impl 无关**
> （Lead 已用「只声明 `interface G<T>`、无任何 impl」的探针复核：修后 rc=0）。
> 修法是给 box 加 `targs`（复用 `decl.typeParams`），与 runtime 侧
> `interfaces.h:171-175` 的 `ComparableBox` 形态对齐。
> ⇒ **教训**：批 10 的探针全是**非泛型**接口，泛型接口的 box 一直没被覆盖。
> **bug-179 未使用**（原预留位，已顺延到 189）；**bug-190 批 14 已修**；
> **bug-191 转 `blocked`**，由新 **feature-23（Error 模型大更新，占位）** 承接。
>
> **关键项目事实（批 15 调研确立）**：`MethodDecl::receiverType` 是**裸名**
> （`DeclParser.cpp:973` 只存 `recvType.lexeme`），泛型实参名单独在
> `MethodDecl::receiverTypeArgs`；声明侧形参表在 `Symbol::typeParams`。
> ⇒ 批 13 的 `receiverType.substr(0,'<')` 是**永不生效的死分支**（无害但别指望它剥实参）。
> 另注意 `receiverTypeArgs`（接收者泛型）与 `MethodDecl::typeParams`（方法自己的 `<U>`）
> 是**两个独立集合**，不许合并。

## 4. §一 EventLoop Linux 版

不属于缺陷：Linux 下 `io.readln` 的事件循环等待能力缺失，报告已给出实现方案
（`condition_variable` + `pending_count_`）。Windows 无此路径 ⇒ **本机不可验**，
需 Linux 环境；作为跨平台增强单独排期。

## 5. 裁定记录：`io.println` 只收 `string`

**触发**：修 BUG-F（bug-162）开启内置方法实参校验后，11 个既有测试用例与 `READMEs/08` 的
8 处示例报错，形态统一为 `io.println(<int 变量>)`。

**裁定（2026-12-13，Lead）：拒绝非 string**，即 `println` 保持 `(msg: string)`。

| # | 证据 | 硬度 |
| :-- | :-- | :-- |
| 1 | `builtins/io.aurai:21` `fun (self Io) println(msg: string) ...` | 实现签名（最硬） |
| 2 | `READMEs/13-io-api.md:6` `// --- io.println(value: string) ---` | io 权威 API 文档 |
| 3 | `READMEs/07-methods-interfaces.md:267,285` `io.println(str(i))` | 同库正确写法 |
| 4 | `example/used/1..6` + `example/test.aura` 全用 `str()` | 真实代码惯例 |
| 5 | `READMEs/08-control-flow.md` 8 处 int 直传 | **孤例**（旧示例） |

**否掉的方案**：给 `println` 加重载或让它吃 `Any` —— 会让 `str()` 的显式转换设计失去意义，
且属凭空增加语言能力。

**授权范围**：只改那 11 处测试断言（`println(x)` → `println(str(x))`）与 `READMEs/08` 的 8 处示例；
其它测试断言与 README 一行不动。这是修掉测试自身的语法错误（那些测试的意图是 for-in /
channel / spawn 语义），不是「为变绿改测试」。

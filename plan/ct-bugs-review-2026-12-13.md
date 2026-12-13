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
| G | `[Any]` 字面量 | **(a) 设计 / (b) 未覆盖 / (c) 真 bug** | (a) A1「能推断⇒替换」；(b) §2.2 只覆盖单个 `Any`；(c) A4 使用点装箱 | (c) CodeGen：`append` 元素位装箱 |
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
真 bug          17 条（A D E F G(c) H I J K L M N O P Q R S）
设计            1 条（C）
设计未覆盖      2 条（B、G(b)）
```

| 批次 | 内容 | 状态 |
| :-- | :-- | :-- |
| 批 1 | F · E · L · M（bug-162..165） | 进行中 |
| 批 2 | I · J · O · P · S · Q | 待排 |
| 批 3 | H · G(c) · N · R | 待排 |
| 批 4 | A · D · K | 待排 |
| 文档 | C（README §17.6.6）· B（补注） | 待排 |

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

---
type: bug_report
module: runtime/types.h + src/CodeGen（Error 自定义字段）
sub_module: 自定义字段（e.code）无具名成员 —— 本质是 feature 级
status:
  - blocked
severity:
  - low
discover_date: 2026-12-13
discovered_by: 外审 19 条之 K（`plan/CT_BUGS_REPORT.md:395-421`）第 2 条 → 批 9 登记
related_issues:
  - bug-189（同一外审条目的第 1 条 `path`，批 9 已修）
tags:
  - runtime
  - error
  - feature-level
---

# [ ] bug-191 —— `Error` 自定义字段（`e.code`）不保留、无成员可读

> **一句话摘要**：`throw { kind = "http", message = "nf", code = 404 }` 里的 `code`
> 会被**静默丢弃**（抛出时不保留），catch 里读 `e.code` 也没有成员（Sema 不拦，
> 到 C++ 才报 `'struct aura_rt::Error' has no member named 'code'`）。
>
> **这不是普通缺陷修复** —— 要支持它等于给 `Error` 引入「动态字段」语义，属 feature 级。
> 业主 2026-12-13 裁定：批 9 只做 `path`（bug-189），本条转 feature 级单独评估。
>
> **2026-12-13 二次裁定（业主）**：「暂不做，等待 error 大更新的 feature。可以现在写一个
> error 大更新的 feature 占位。」⇒ 已建 **`issues/features/feature-23-error-model-overhaul.md`**
> 承接全部语义决策。**本条状态改为 `blocked`（等 feature-23）**，不再单独修。

## 1. 现状（实测）

```aura
fun main(io: Io) {
    try {
        throw { kind = "http", message = "nf", code = 404 }
    } catch (e) {
        io.println(str(e.code))
    }
}
// g++: 'struct aura_rt::Error' has no member named 'code'
```

探针：`scripts/_ct2_probe/u_k4_custom_field.aura`。

- 抛出侧：`genThrowStmt` 的 `RecordExpr` 分支只认 `kind` / `message`（批 9 后加 `path`），
  其余字段**静默丢弃** —— 不报错、不警告。
- 读取侧：`e.code` 走通用字段访问生成 `e.get()->code` ⇒ g++ 无此成员。
- Sema：`ErrorSemType` 不含字段信息、与任何类型互相可赋值 ⇒ **完全不校验**。

## 2. 为什么是 feature 级（三条证据）

1. **运行时没有可用的动态容器**：`Error::extra` 是 `GcObject*` 纯预留、
   **全仓零使用**（`runtime/types.h` 注释自认「初版暂为 nullptr，后续可替换为
   GcObject* 指向的记录」）。要存「字符串键 → 动态类型值」需要 Map/字典，
   而 runtime **没有任何 Map/字典容器**可复用（`iterator.h` 的 `MapIter` 是迭代器不是容器）。
2. **`e.code` 的静态类型无从推断**：`ErrorSemType` 是万能类型，`e.code` 的
   `inferredType` 拿不到具体类型 ⇒ Sema 无法为它提供类型检查，CodeGen 无法决定
   装箱形态（`Any`？`int32_t`？`string`？）。要支持就得**发明一套动态字段的类型规则**。
3. **所以它等于给 `Error` 加「JS 对象式」动态字段语义** —— 涉及：运行时容器、
   字段访问的静态类型规则、CodeGen 的装箱/拆箱、反射面、GC 扫描（值可能是 GC 指针）、
   以及与既有 `kind`/`message`/`path` 等**静态字段**的优先级关系。

⇒ 三条任一条都超出「缺陷修复」的边界。**业主裁定：登记为 feature 级，本批不做。**

## 3. 当前用户可见行为（文档已写明）

`READMEs/10-error-handling.md` §10.1 已改成明确状态：

> **其他自定义字段暂不支持**（2026-12-13 明确）。写 `throw { .. code = 404 }` 时，`code`
> 会被**静默丢弃**：抛出时不保留，catch 里读 `e.code` 也**没有成员可读**（Sema 不拦，
> 到 C++ 编译期才报 `'struct aura_rt::Error' has no member named 'code'`）。

⚠️ 文档刻意**保留**了「自定义字段」这一行（改成「暂不支持」而不是删掉）—— 因为用户的
`throw { code = ... }` 现在是**静默丢弃**，如果文档假装这个能力不存在，那就是一个
**静默坑**（用户以为写进去了、运行时才发现没有）。

## 4. 若要实施（方向草案，未评审）

| 步骤 | 内容 |
| :-- | :-- |
| 1 | runtime 加最小字典容器（或给 `Error::extra` 定义具体记录类型 `Array<KeyValue>`），键为 intern 后的 `GcString*` |
| 2 | `Error::_desc` 把 `extra` 的**内层**纳入扫描（`inlineArrayField` 或 desc 的 `dynamicDesc`） |
| 3 | CodeGen 的 `genThrowStmt` 收集非内置字段 → 构造该容器 |
| 4 | Sema：`e.<非内置字段>` 的静态类型规则（**这是难点**）—— 可选路线：(a) 一律 `Any`；(b) 报「动态字段需显式 .get::<T>()」；(c) 引入新语法 |
| 5 | 字段访问 CodeGen：静态字段优先，未命中转容器查询（运行期 miss ⇒ 抛 TypeError 或返回 None） |
| 6 | README §10.1 恢复「可按需附加」并写清类型规则 |

**风险**：第 4 步是开放式设计（语言语义决策），不是实现工作量问题 ⇒ 必须业主先定路线。

## 5. 关联

- `bug-189`：同一条外审的第 1 部分（`path`），批 9 已修 —— 它证明了「加一个**静态**字段」
  需要同步四处清单（runtime 成员/扫描面、catch 携带槽、throw 填充点），
  而动态字段的同步面只会更大。

---
type: bug_report
module: src/Sema（索引表达式的操作数类型检查）
sub_module: `string` 上的 `[]`
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-L（Lead 复核确认 + 定性为 Sema 该拒绝）
tags:
  - sema
  - string
  - index
---

# [x] bug-164 —— `s[i]` 被 Sema 放行，但 `GcString` 没有 `operator[]`

> **一句话摘要**：`let s = "hello"; s[0]` 通过 Sema 检查，CodeGen 发射 `(*s.get())[0]`，
> 而 `GcString` 没有 `operator[]` ⇒ 到 g++ 才报 `no match for 'operator[]'`。

## 1. 现象（Lead 实测，当前 HEAD）

```aura
let s = "hello"
io.println(s[0])     // g++: no match for 'operator[]' (operand types are 'aura_rt::GcString' and 'int')
```

## 2. 设计依据（定性的关键）

- `READMEs/` 全库**从未承诺**字符串索引：字符串章节列出的操作是 `+` / `.slice(a,b)` / `.len()` /
  `==` / `str()`（外审报告也列出这组「正常工作」的操作）。
- ⇒ 这是「Sema 放行了语言未定义的操作」，**不是**「runtime 缺一个 API」。

## 3. 修复方向（按设计裁定）

**Sema 拒绝** `string` 的 `[]` 索引，给出定向诊断（如
`'string' does not support indexing; use '.slice(i, i+1)'`）。

❌ **不要**给 `GcString` 加 `operator[]` —— 那等于凭空增加语言能力，且与 `.len()` 的字节口径、
与 bug-163 的码点遍历口径都会打架。

## 4. 复现件

`scripts/_ct2_probe/ct_l_string_index.aura`。

## 5. 回归清单

- [x] `s[0]` 报清晰的 Aura 诊断
- [x] 列表/数组索引不受影响
- [x] `s.slice(0,1)` 仍正常
- [x] `aura_tests` 基线不降、md5 22/22、`used/1..6` 6/6

## 8. 修复记录（2026-12-13）

### 8.1 根因确认（比初版笔记更精确）

`src/Sema/Checker/ExprInferMisc.cpp` 的 `inferIndexExpr`（原 `:294-300`）对 `PrimSemType`
做了分支，但**只拦 int/float/bool**，`String` 被**显式豁免**：

```cpp
if (auto* p = dynamic_cast<const PrimSemType*>(objType.get())) {
    if (p->kind != PrimSemType::String) {      // ← String 落到函数末尾
        error(e, "type '" + p->toString() + "' is not indexable");
        return ErrorSemType::make();
    }
}
// …落到末尾 `return ErrorSemType::make();`（静默放行，无诊断）
```

即「String 不是不可索引，而是被跳过校验」——这正是 CodeGen 发射 `(*s.get())[0]` 的来源。

### 8.2 修法

`inferIndexExpr` 把 String 从「静默放行」改成**定向报错**（单一出口，与 int/float/bool 合并分支）：

```
error(e, "'string' does not support indexing; use '.slice(i, i+1)'");
```

- **未**给 `GcString` 加 `operator[]`（会凭空增加语言能力，且与 `.len()` 字节口径 /
  bug-163 的码点遍历口径打架——Lead 裁定）。
- 写侧 `s[0] = "x"` 无需另加代码：`inferAssign` 会 `inferExpr(*e.target)` ⇒ 同一处判据。

### 8.3 探针实测

| 探针 | 修复前 | 修复后 |
| :-- | :-- | :-- |
| `scripts/_ct2_probe/ct_l_string_index.aura` | g++ `no match for 'operator[]'` | `error: 'string' does not support indexing; use '.slice(i, i+1)'` |

补测（`scripts/_tmp/t7/`）：`bad_str_index_write.aura`（写侧）与 `bad_str_index_literal.aura`
（`"abc"[1]` 字面量）同样报同一诊断；`ok_list_slice.aura` 正控全绿
（`xs[1]`→20、`s.slice(0,2)`→`he`、`arr[0]=7`→7、`xs.len()`→3）。

### 8.4 单测

`test/sema/test_sema_record.cpp` +3：`StringIndexRejected`（含 `.slice` 引导文案）/
`StringIndexWriteRejected`（写侧同源）/ `StringSliceStillWorks`（正控不误伤）。

### 8.5 回归

`aura_tests` 2072 → **2075**（+3）；产物 md5 **22/22**；`used/1..6` **6/6**；
`example/test.aura` md5 不变。

---
**当前状态**：2026-12-13 已修复并验证

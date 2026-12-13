---
type: bug_report
module: src/CodeGen（for-in 的 iterable 发射）
sub_module: `string` 作为 for-in 被迭代对象
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: 外审报告 BUG-E（Lead 复核确认）
tags:
  - codegen
  - string
  - for-in
---

# [x] bug-163 —— `for ch in s` 直接发射 range-for，`GcString` 没有 `begin/end`

> **一句话摘要**：`READMEs/08-control-flow.md`（§8.2）明确承诺「`for-in — 字符串遍历（字符级）`」，
> 但 CodeGen 把字符串当普通容器发射 `for (auto ch : *s.get())` ⇒ `'begin' was not declared`。

## 1. 现象（Lead 实测，当前 HEAD）

```aura
fun main(io: Io) {
    let s = "Aura"
    for ch in s { io.println(ch) }
}
```

生成：

```cpp
for (auto ch : *s.get()) {          // g++: 'begin' was not declared in this scope
```

## 2. 设计依据（复核定性的关键）

- `READMEs/08-control-flow.md:68-73`：`// for-in — 字符串遍历（字符级）`，明确承诺该能力。
- **口径裁定（2026-12-13，Lead）**：按 **UTF-8 码点**遍历，`ch` 的类型是 `string`（每个码点的
  UTF-8 子串）。理由：§8.2 的字面是「字符级」；`"你好"` 应迭代 2 次而不是 6 次。
  ⚠️ 已知口径不一致：`"你好".len()` 按**字节** = 6（外审观察项 3），文档未统一 —— 本 bug 只负责
  让遍历可用，`len()` 口径另案（不在此处顺手改，避免扩大面）。

## 3. 根因

CodeGen 的 for-in 生成只区分「列表 / 迭代器 / channel」，`string` 落进了「容器 range-for」分支；
`GcString` 是 `GcObject` 子类，**没有 `begin/end`**。

## 4. 修复方向

在 for-in 的 iterable 分类里给 `SemType` 为 `string` 的分支单独生成 **UTF-8 解码循环**
（按码点切子串），或在 `GcString` 上补一个明确的迭代视图（如 `.chars()`）并让 CodeGen 走它。
**禁止**给 `GcString` 加 `begin/end` 让 range-for 按字节跑（那与「字符级」语义不符）。

## 5. 复现件

`scripts/_ct2_probe/ct_e_string_for.aura`。

## 6. 回归清单

- [x] `for ch in "Aura"` 输出 4 行 `A u r a`
- [x] `for ch in "你好"` 输出 2 行（码点口径）
- [x] 列表/迭代器/channel 的 for-in 不受影响
- [x] `aura_tests` 基线不降、md5 22/22、`used/1..6` 6/6

## 8. 修复记录（2026-12-13）

### 8.1 根因确认

`src/CodeGen/StmtControl.cpp` 的 `genForStmt` 只区分四条路径：`range()` 展开 / Iterator 视图 /
channel / **默认容器 range-for**。`string` 落进默认分支 ⇒ 发射 `for (auto ch : *(s.get()))`，
而 `GcString` 是 `GcObject` 子类、**没有 `begin/end`** ⇒ g++ `'begin' was not declared`。

### 8.2 修法（三处，口径 = UTF-8 码点）

1. **`runtime/builtin/string.h`** 新增 `inline size_t utf8CodepointLen(const char* p, size_t avail)`
   —— 只读首字节判定码点字节数（1..4），`avail` 不足以构成完整码点时返回 1（截断/非法序列
   逐字节推进、不吞字符）。**`inline` 且定义在头文件 ⇒ 不进 `libaura_rt.a`**，产物 md5 不受影响。
2. **`src/Sema/SemTypeUtils.cpp`** `elemTypeOf` 新增 `PrimSemType::String → stringType()`：
   让 for-in 变量 `ch` 真的是 `string`（修前落到末尾 `ErrorSemType`，`.len()` 等只能靠
   Error 短路放行）。与 CodeGen 的码点口径一致。
3. **`src/CodeGen/StmtControl.cpp`** `genForStmt` 在默认分支**前**新增 string 分支，
   发射码点循环：

   ```cpp
   {
     auto _s_raw = <iterable>;
     _rf_N.add((aura_rt::GcObject**)&_s_raw);          // 帧槽根化
     int32_t _slen = _s_raw->len();
     aura_rt::GcString* ch = nullptr;                   // 块外层声明
     _rf_N.add((aura_rt::GcObject**)&ch);               // 单次登记（不是每轮 add）
     int32_t _si = 0;
     while (_si < _slen) {
       const char* _sp = _s_raw->data() + _si;
       int32_t _sn = (int32_t)aura_rt::utf8CodepointLen(_sp, (size_t)(_slen - _si));
       char _cbuf[4] = { 0, 0, 0, 0 };
       for (int32_t _k = 0; _k < _sn; ++_k) _cbuf[_k] = _sp[_k];
       ch = aura_rt::GcString::make(_cbuf, (size_t)_sn);
       _si += _sn;
       <body>
       aura_rt::gc_safepoint();
     }
   }
   ```

   **GC 安全三要点**（与默认分支的本质差别：`ch` 是每轮**新分配**、无容器持有它）：
   - `_s_raw` 帧槽根化，每轮经句柄重取基址（compact 会移动 GcString）；
   - `ch` 在块外层声明 + **单次**帧槽登记、每轮赋值（若每轮 `auto ch = ...` 再 add，
     则 N 轮登记 N 个槽，只在块退出才清）；
   - 码点字节**先 memcpy 到栈缓冲**再 `GcString::make`（make 内部 alloc 可能触发 GC，
     裸指针 `_sp` 在 alloc 之后不可信）。`len()` 缓存为 `_slen`（值，不受 GC 影响）。

   ❌ **未**给 `GcString` 加 `begin/end`（那会让 range-for 按**字节**跑，与「字符级」不符）。
   ⚠️ 必须用 `data()` 而非 `raw_data()`：`data()` 对 Rope 走 `flatten()`（内部自带
   `GcCompactSuspendGuard` + `flat_cache_` 写屏障），对 Slice 递归加 `offset`。

### 8.3 运行期口径实测（端到端）

| 探针（`scripts/_tmp/t7/`） | 输出 |
| :-- | :-- |
| `scripts/_ct2_probe/ct_e_string_for.aura`（"Aura"） | `A` `u` `r` `a`（4 行） |
| `utf8_cn.aura`（"你好"） | `你` `好`（**2 行**，字节口径会是 6 行） |
| `utf8_mixed.aura`（"a你🙂"） | `a:1` / `你:3` / `🙂:4`（1/3/4 字节分支全覆盖，`ch.len()` 是字节口径） |
| `utf8_empty.aura`（""） | 只输出 `done`（**0 次迭代**） |

### 8.4 单测（新增文件 `test/codegen/test_codegen_string.cpp`）

`StringForInEmitsCodepointLoop`（含 `utf8CodepointLen` / `GcString::make` / `GcString* ch = nullptr;`）/
`StringForInNotContainerRangeFor`（`EXPECT_NOT_CONTAINS "for (auto ch : *"` + 列表遍历正控仍走
容器 range-for）/ `StringForInItemTypedAsString` / `StringForInItemSupportsStringMethods`。

**A/B 判别力已验证**：临时把 `elemTypeOf` 的 string 分支还原成 `ErrorSemType` 后重建，
`StringForInItemTypedAsString` 精确 FAILED（说明该断言真的锁住了「ch 是 string」），
恢复后全绿。

### 8.5 回归

`aura_tests` **2086/2086/0**；产物 md5 **22/22**（基线里无 string for-in 用例，故零扰动）；
`used/1..6` **6/6**；`example/test.aura` md5 不变且 aurac=0。

### 8.6 已知口径不一致（本 bug 不处理，按裁定另案）

`"你好".len()` 按**字节** = 6，而 for-in 按**码点** = 2 次。文档未统一；本 bug 只负责让
遍历可用，`len()` 口径另案（避免扩大面）。

---
**当前状态**：2026-12-13 已修复并验证

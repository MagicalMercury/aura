---
type: bug_report
module: runtime/builtin（reflect）
sub_module: `Any` 四个读取面的跨 kind 行为
status:
  - fixed
severity:
  - high
discover_date: 2026-12-13
discovered_by: Lead 复核外审时发现 + 业主裁定（2026-12-13）
related_issues:
  - bug-172（Any 值进 CallArg，另案）
tags:
  - runtime
  - any
  - reflect
  - error
---

# [x] bug-180 —— `Any::as_*` 跨 kind 静默返回默认值，改为抛 `TypeError`

> **一句话摘要**：四个读取面在 kind 不匹配时静默返回 `0` / `0.0` / `nullptr` / 空串，
> 而写入面 `any_store` 有 A3 校验 ⇒ **读写不对称**，且静默返回 = 静默数据损坏。
> 业主裁定（2026-12-13）：「that question about as_int() — 抛 Error。」
> ⇒ 四个读取面一律抛 `TypeError`。

## 1. 根因

`runtime/builtin/reflect.cpp:351-359`（修前）：

```cpp
int64_t  Any::as_int()   const { return kind == Kind::I64 ? v.i : 0; }
double   Any::as_float() const { return kind == Kind::F64 ? v.f : 0.0; }
GcObject* Any::as_ptr()  const { return kind == Kind::Ptr ? v.p : nullptr; }
GcString* Any::as_string() const {
    return (kind == Kind::Ptr && type_ == &meta::kBuiltinString)
               ? static_cast<GcString*>(v.p) : GcString::make("");
}
```

同文件的 `any_store`（:362）对 kind/type 变化抛 `TypeError`，读面却不抛 ⇒
违背 `plan/reflect-any-design.md:28` A3「定型后不可换类型 ⇒ 运行期 `TypeError`」的精神。
`as_string()` 还额外把「Ptr 但不是 string」（如 record 指针）静默当空串。

## 2. 修复

`runtime/builtin/reflect.cpp:351-390`：

- 新增文件内辅助 `heldTypeName()` / `throwReadMismatch()`（后者 `[[noreturn]]`），
  消息与 `any_store` 同族：`'Any' holds '<实际类型名>', cannot read as <int|float|ptr|string>`；
  `type_` 为空（未定型动态 Any）时显示 `<unknown>`。
- 四个读取面改为：kind 匹配才返回，否则 `throwReadMismatch(type_, "…")`。
- `as_ptr()`：**任何 Ptr 都合法**（string 也是 Ptr 通道）。
- `as_string()`：判据完整 —— 只有 `kind == Ptr && type_ == &kBuiltinString` 才返回；
  其余（含「Ptr 但不是 string」）**一律抛**。

**影响面核实**：`runtime/` 内部**零调用点**（2026-12-13 全仓 grep：只有声明/定义在
`reflect.cpp`，调用点全在 `test/` 与生成的 Aura 代码）⇒ 改为抛不影响 runtime 业务逻辑。

## 3. 断言重写（**未注释任何断言，全部按新语义改写**）

| 文件:行 | 旧断言 | 新断言 |
| :-- | :-- | :-- |
| `test/rt/test_reflect_any.cpp:81` | `EXPECT_TRUE(a.as_float() == 0.0);` | `catchTypeError([&]{ a.as_float(); })` + 含 `holds 'int'` / `cannot read as float` |
| `test/rt/test_reflect_any.cpp:82` | `EXPECT_TRUE(a.as_ptr() == nullptr);` | 期望抛 + 含 `cannot read as ptr` |
| `test/rt/test_reflect_any.cpp:83` | `EXPECT_TRUE(a.as_string() != nullptr);` | 期望抛 + 含 `cannot read as string` |
| `test/rt/test_reflect_any.cpp:88` | `EXPECT_EQ(f.as_int(), 0);` | 期望抛 + 含 `holds 'float'` / `cannot read as int` |
| `test/rt/test_reflect_any.cpp:99` | `EXPECT_EQ(n.as_int(), 0);` | 期望抛 + 含 `cannot read as int` |
| `test/rt/test_reflect_any.cpp:100` | `EXPECT_TRUE(n.as_ptr() == nullptr);` | 期望抛 + 含 `cannot read as ptr`（Nonev 跨 kind，简报未列，同族一并改） |
| `test/rt/test_enum_variant.cpp:167` | `EXPECT_EQ(std::string(a.as_string()->view()), "");` | 就地 `try/catch`（本文件无 `catchTypeError`）期望抛 + 含 `cannot read as string` |

正例保留（未动）：I64 读 int（:80）、F64 读 float（:87）、Ptr 读 ptr（:94）、
Ptr+string 读 string（:95），以及 `test_enum_variant.cpp:164` 的 `as_ptr()`（Ptr 恒合法）。

**其余调用点逐个核对过**：`test/rt/test_reflect.cpp:119,165`、`test_reflect_any.cpp`
的 :113/:118/:142/:152/:164/:196/:232-233/:252-253/:302/:356/:362/:370/:382/:389/
:416/:428/:453/:459/:465-466/:483-484/:492-494/:512/:520/:527-528、
`test_enum_variant.cpp` 的 :150/:179/:192/:200/:216-217/:221 —— **全部是正常 kind**，
一个都没动。

## 4. 验证

```
--- ct180_any_read_kind (rc=0):
int=5
caught=TypeError
caught_str=TypeError
str=hi
caught2=TypeError
float=1.5
```
（探针 `scripts/_ct2_probe/ct180_any_read_kind.aura`：Aura 层 `let a: Any = 5` 是 A1 ⇒
`int32_t`，`a.as_float()` 经 genAnyBoxing 装箱后读 ⇒ 抛；`let s: Any = "hi"` 的
`as_string()` 正常、`s.as_int()` 抛。）

- `aura_tests`：**2086 / 2086 passed, 0 failed**（改断言后总数不变）
- md5 基线：**22/22**（零漂移）
- `used/1..6`：**6/6**
- `example/test.aura` md5 不变

## 5. 遗留

1. `runtime/builtin/reflect.h:87` 的行尾注释仍写「否则空串」，已过期（新行为是抛）。
   该文件在批 4 期间有第三方未提交改动（`of_int/of_float` 加 `const`），
   为避免与那份改动混在一起，**本批未改注释** —— 合并时请一并更新为「否则抛 TypeError」。
2. Aura 层只暴露 `as_int` / `as_float` / `as_string`（无 `as_ptr`），故探针不覆盖 as_ptr；
   as_ptr 的新语义由 `test_reflect_any.cpp` 的 C++ 直测覆盖。
3. `Any::kind` 的 `Nonev`：`Any::none(ti)` 的 `type_` 仍是声明类型 ⇒ 消息里显示该名字
   （如 `holds 'int', cannot read as int`），语义上是「Nonev 不是 I64」—— 文案可接受，
   若要更精确可加 kind 名，属文案优化。

---
**当前状态**：2026-12-13 已修复并验证

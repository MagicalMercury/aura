---
type: bug_report
module: runtime/types.h + src/CodeGen（throw 填充 / catch 携带槽）
sub_module: Error 缺 `path` 内置字段（README §10.1 已承诺）
status:
  - fixed
severity:
  - medium
discover_date: 2026-12-13
discovered_by: 外审 19 条之 K（`plan/CT_BUGS_REPORT.md:395-421`）第 1 条 → 批 9 T1
related_issues:
  - bug-191（同一外审条目的第 2 条「自定义字段 e.code」，转 feature 级，本批不做）
  - bug-188（上一批：同为「类型源/清单不同步」类静默丢字段，可对照阅读）
tags:
  - runtime
  - error
  - codegen
  - gc-root
---

# [x] bug-189 —— `Error` 缺 `path` 内置字段

> **一句话摘要**：README §10.1 把 `path` 列为 `Error` 的内置字段，但 `struct Error`
> 里根本没有它 ⇒ `throw { .. path = .. }` 的 path 被 CodeGen **静默丢弃**、`e.path`
> 能过 Sema（`ErrorSemType` 是万能类型、不校验字段）而卡在 g++：
> `'struct aura_rt::Error' has no member named 'path'`。
>
> 修完后**仍有一个隐藏同步点**会继续静默丢值 —— 见 §3 的「三处同步清单」。

## 1. 现状（修前实测）

```aura
fun main(io: Io) {
    try {
        throw { kind = "io_error", message = "nf", path = "/tmp/x" }
    } catch (e) {
        io.println(e.path)
    }
}
// g++: 'struct aura_rt::Error' has no member named 'path'
```

三处缺口：

| 层 | 现状 |
| :-- | :-- |
| runtime `types.h:272-295` | `Error` 成员只有 kind / message / extra / file / line / stack，**无 path** |
| CodeGen `StmtControl.cpp` `genThrowStmt` | `RecordExpr` 分支只认 `kind` / `message`，**其它字段一律不认**（静默丢弃） |
| Sema | `ErrorSemType`（`SemType.h:37-42`）不含字段信息，且 `Assignability.cpp:8` 让它与任何类型互相可赋值 ⇒ **对 `Error` 的字段访问完全不校验** |

读取面反而不用改：`e.path` 走通用字段访问（`genFieldAccess`）生成 `e.get()->path`，
`Error` 一旦有这个成员就自动通。

## 2. 改动

### 2.1 runtime：成员 + 构造 + GC 扫描面

| 文件:行 | 改动 |
| :-- | :-- |
| `runtime/types.h`（`Error`） | 新增 `GcString* path = nullptr;` —— **放在末尾**（`stack` 之后） |
| `runtime/types.h`（构造函数） | 第 7 个参数 `GcString* p = nullptr`，**末尾 + 默认值** |
| `runtime/types.h`（布局护栏） | 新增 `static_assert(offsetof(Error, path) == 64, "Error.path must stay at offset 64 (append-only)")` |
| `runtime/types.cpp`（`_errorPtrFields`） | 追加 `offsetof(Error, path)`；`_desc.ptrFieldCount` **5 → 6** |
| `runtime/types.cpp`（构造函数体） | 采栈路径的临时根化组追加 `GcRootHandle<GcString*> _hPath(path);` |

**为什么必须放末尾**：`types.h` 紧随 `Error` 有 4 条既有布局断言
（`kind==16` / `file==40` / `line==48` / `stack==56`）。把 `path` 插在 `message` 之后会把
`extra/file/line/stack` 整体后移 8B ⇒ **4 条断言全红**。放末尾 ⇒ 既有断言**零改动**，
只新增第 5 条锁住「追加而非插入」这个决定（若有人挪走它，这条立刻红，而不是等 4 条一起红）。
实测 `offsetof(Error, path) == 64` 成立（`sizeof(Error)` 72→ 见 §2.4）。

### 2.2 ⚠️ 采栈路径的临时根化（简报未点，本批补）

`Error` 构造函数在**采栈路径**会给 message/extra/file 各注册一个 `GcRootHandle`
（`types.cpp` 的 G-8b 通用修法），因为「分配①（前置求值产物）→ 分配②（`captureLogicalStack`
分配 Array）」窗口内构造中的对象本体不是 GC 根。**`path` 是同一形态**（`GcString*` 入参），
新增后必须一并接入，否则 `throw { path = <非字面量表达式> }` 在采栈触发 GC 时 `path`
指向旧地址 ⇒ 悬垂。已补 `_hPath`。

### 2.3 🔴 三处同步清单（本批最重要的发现）

**简报假设「`Error` 有了成员、读取面就自动通」——这只对了前一半。**
第一版只改了 `types.h` + `types.cpp` + `genThrowStmt`，产物完全正确
（`throw aura_rt::Error(_k, _m, nullptr, _f, 4, 0, _p);`），
但 `u_k1_path` **编译通过、运行时什么都不打印**。

根因在 `src/CodeGen/StmtTry.cpp` 的 **catch 携带槽**：它是一份**手工字段清单**：

```cpp
aura_rt::Error _tk_hold{};
_rf_0.add((aura_rt::GcObject**)&_tk_hold.kind);      // ← 根化清单
... (message/extra/file/stack)
_tk_hold.kind = _e.kind; _tk_hold.message = _e.message;   // ← 逐字段拷贝清单
_tk_hold.file = _e.file; _tk_hold.line = _e.line; _tk_hold.stack = _e.stack;
```

两处清单都漏 `path` ⇒ `_tk_hold{}` 值初始化让 `path = nullptr` ⇒ catch 侧读 `e.path`
（`e` 绑定 `_tk_hold`）**永远是空值**。**不报错、不警告、编译通过**。

⇒ 给 `Error` 加 GC 指针字段时，**四处**要一起改：

| # | 位置 | 内容 |
| :-: | :-- | :-- |
| 1 | `runtime/types.h` | 成员 + 构造参数（末尾 + 默认值）+ 布局断言 |
| 2 | `runtime/types.cpp` | `_errorPtrFields` + `ptrFieldCount` **+ 构造体内采栈路径的 `GcRootHandle`** |
| 3 | `src/CodeGen/StmtTry.cpp` | catch 携带槽的**根化清单**（帧槽轨 / 旧句柄轨各一处）+ **逐字段拷贝** |
| 4 | `src/CodeGen/StmtControl.cpp` | `genThrowStmt` 的字段收集 + 两个 `throw aura_rt::Error(...)` 分支 |

第 3 处是本批实测才发现的（简报只提到 1/2/4）。三处（2 的扫描面、3 的两清单）都是
**手工列举**，没有任何编译期机制强制同步 —— 已在各处加注释互相指认。
**根治方向**（未做，留给后续）：让 `StmtTry` 用 `Error::_desc.ptrFieldOffsets` 驱动根化
与拷贝（一处源、零漏配），但会改变产物形态、需独立评估。

### 2.4 CodeGen：`genThrowStmt`

| 文件:行 | 改动 |
| :-- | :-- |
| `src/CodeGen/StmtControl.cpp`（字段收集） | 加 `std::string path;` + `if (name == "path") path = ...;` |
| 同上（物化 + 根化） | 有 path 时 `auto _p = (...);` + 帧槽 `_rf_N.add((GcObject**)&_p);`（与 `_k`/`_m` 同款；非字面量表达式才真需要，但不按形态分叉，一条路径覆盖两种） |
| 同上（两个 throw 分支） | **有 path 时**才追加第 7 实参（`_p`）。`sourceFile_` 有/无两个分支都改了 |

**⚠️ 为了零漂移做的决定**：无 path 的 `throw` 生成**逐字不变的 6 参调用**（第 7 参走默认值
`nullptr`，语义等价），而不是统一显式传 `nullptr`。这样既有产物一个字节都不动 ⇒
`md5` **零漂移**（业主原本预期会漂移，实测 pass=22 fail=0）。
若将来要求「统一 7 参显式传」，只需把 `pathArg` 初值从空串改成 `", nullptr"`，但那会引入
全量产物漂移。

## 3. `u_k3` 的语义选择：返回 **`nullptr`（空值）**

未提供 `path` 时读 `e.path` 得到 `GcString*` 的 `nullptr`。**理由与证据**：

1. **不伪造值**：`path` 是「可选」字段，「未提供」就是「没有」，返回空串会把「未提供」
   和「显式传了空串」混为一谈（`Error::file` 也是这个口径：nullptr = 无来源）。
2. **runtime 消费面对 nullptr 已经安全**（实测，不是推断）：
   - `io.println(nullptr)` ⇒ `io.cpp:34` 的 `if (value && value->data())` 判空 ⇒ 打印空行，**不崩**；
   - `nullptr + "!"` ⇒ 输出 `!`，**不崩**（拼接实现对 nullptr 判空）。
     探针：`u_k3b_path_concat.aura`。
3. **GC 层面不会被当有效字符串用**：`path` 为 nullptr 时，`_desc` 扫描只对非空指针动作；
   各处消费点（`println` / 字符串拼接）都先判空 ⇒ 不存在「把 nullptr 当 GcString 解引用」。
4. **零额外分配**：不生成 `intern_string("")`（那会让每个无 path 的 throw 多一次 intern）。

**代价（明确写进 README）**：`e.path` 不做「空值 → 空串」的兜底，用户若在未判空前提下
把它交给**不判空**的 runtime API 仍可能崩。README §10.1 已写明「不要在未判空的前提下解引用它」。

> 业主简报倾向「返回空串」。本鲸鱼娘实测两条最常见消费路径（println / 拼接）对 nullptr
> 都安全，且 nullptr 能区分「未提供」与「空串」，故选择 nullptr 并附实测证据；
> 若业主改判空串，落点是在 `genFieldAccess` 对 `Error.path` 特判生成 `?: intern_string("")`，
> 但那是**通用字段访问路径**（共用入口），须按批 7 纪律先查影响面。

## 4. 验收（实测原文）

| 探针 | 期望 | 实际 |
| :-- | :-- | :-- |
| `u_k1_path.aura`（throw 带 path，catch 读） | `/tmp/x` | ✅ `/tmp/x` |
| `u_k2_no_path.aura`（无 path，catch 不读） | `io_error` / `nf` | ✅ `io_error` `nf` |
| `u_k3_path_null.aura`（无 path，catch **读**） | 不崩 | ✅ rc=0、打印空行、不崩 |
| `u_k3b_path_concat.aura`（无 path，**拼接**） | 不崩 | ✅ `!` |
| `ct_k_throw_path.aura`（既有外审探针） | 编译通过 | ✅ `/tmp/x` |
| `u_k4_custom_field.aura`（bug-191 取证） | g++ 报无 `code` 成员 | ✅ `has no member named 'code'` |

修后产物（`u_k1_path.cpp:73-82`）：

```cpp
auto _k = (aura_rt::intern_string("io_error"));
_rf_0.add((aura_rt::GcObject**)&_k);
auto _m = (aura_rt::intern_string("nf"));
_rf_0.add((aura_rt::GcObject**)&_m);
auto _p = (aura_rt::intern_string("/tmp/x"));
_rf_0.add((aura_rt::GcObject**)&_p);
auto _f = aura_rt::intern_string("scripts\\_ct2_probe\\u_k1_path.aura");
throw aura_rt::Error(_k, _m, nullptr, _f, 4, 0, _p);      // ← 7 参
...
_tk_hold.path = _e.path;                                   // ← 携带槽同步
co_await io.println(e.path);
```

全量：`aura_tests` **2087/2087**（含新增 `ErrorStack.PathFieldRoundTrip`）、
`md5` **22/22 零漂移**、`used 1..6` ok=6。

## 5. 测试改动（逐条「旧 → 新」，未注释、未删除）

`test/rt/test_error_stack.cpp`：

| 旧 | 新 | 理由 |
| :-- | :-- | :-- |
| `TEST(ErrorStack, DescHasFivePtrFields)` | `TEST(ErrorStack, DescHasSixPtrFields)` | 字段数 5→6 是有意的新契约；用例名同步 |
| `EXPECT_EQ(ptrFieldCount, (uint16_t)5)` | `(uint16_t)6` | 同上 |
| 5 条 `ptrFieldOffsets[i]` 断言 | 6 条（追加 `[5] == offsetof(Error, path)`） | **条目数、顺序、逐条 offsetof 全部照旧锁死**，只是把新契约锁进来 —— 不是放宽断言 |
| 注释「本 5 条断言」 | 「本 6 条断言」 | 同步 |
| — | 新增 `TEST(ErrorStack, PathFieldRoundTrip)` | 三条：默认 ctor ⇒ path nullptr；显式传第 7 参 ⇒ 可见；6 参不带 path ⇒ 仍 nullptr + line 正确 |

> 该用例存在的意义就是「加字段必须同步更新 desc」。改它的**值**是契约变更，不是掩盖红。

## 6. 遗留

1. **四处手工清单无编译期同步机制**（§2.3）。
   ✅ **已沉淀为技能** `aura-error-struct-field-sync`（181 行）—— 含四处清单逐项、
   「编译通过但值读不到」的静默失效症状、布局断言的 append-only 约束、
   nullptr vs 空串的判据链、验证配方，以及根治方向的完整草案。
   **以后谁再给 `Error` 加 GC 指针字段，先加载这个技能**（否则必撞 §2.3 的两个坑）。
   根治方向摘要：让 `StmtTry` 用 `Error::_desc.ptrFieldOffsets` 驱动根化/拷贝
   （一处源、零漏配）—— 会改产物形态，需独立评估与全量 md5 重审。
2. `e.path` 不做 nullptr→空串兜底（§3 已写进 README）。
3. `Error` 的 `path` 不参与 `formatError` 的首行/栈帧输出（README §10.3 的格式未变，
   本批未要求）。

---
type: bug_report
module: src/CodeGen（builtin 模块函数的形参适配）
sub_module: `path.join("a", "b")` 的**字符串首参**不过 Path 包装 ⇒ `path::join(GcString*, GcString*)` 无重载
status:
  - pending_fix
severity:
  - low
discover_date: 2026-12-12
related_issues:
  - bug-38（同族先例：`Io` 方法的 Path 形参 + 字符串实参有 `path::new_` 包装，见 `ExprMethodCall.cpp` 的 `ioPathWrap`）
  - bug-154（发现时顺带测出；本缺陷是**调用**形态，与 builtin 成员值无关）
tags:
  - codegen
  - builtin
  - path
  - bad-cpp
---

# [ ] bug-156 —— `path.join` 的字符串首参缺 Path 包装（产物无匹配重载）

> **一句话摘要**：`path.join("x", "y")` 生成的 C++ 是
> `path::join(aura_rt::GcString*&, aura_rt::GcString*&)`，而 `runtime/builtin/path.h`
> 的 `join` 重载首参**都是** `const Path&` / `std::string`（**没有** `GcString*` 首参版）
> ⇒ g++ 报 `no matching function for call to 'join(GcString*&, GcString*&)'`。
> 对照：`path.join(path.new("/tmp"), "docs")`（首参已是 Path）**正常**。

## 1. 发现方式

2026-12-12 修 bug-154（builtin 模块成员作为值）时，为验证「调用形态不回归」写探针
`scripts/_bug14x_probe/b154_call_path.aura`：

```aura
import path
fun main(io: Io) {
    io.println("call_path=" + path.join("x", "y"))
}
```

实测（`aurac` 产物第 78 行）：

```cpp
io.println(aura_rt::concat(..., path::join(_a0_0, _a0_1)));   // 两个 GcString*
```

⇒ g++：`no matching function for call to 'join(aura_rt::GcString*&, aura_rt::GcString*&)'`
（另有 `template argument 1 is invalid` 级联）。

## 2. 判定：**既有缺陷，与 bug-154 无关**

- 该调用走 `MethodCallExpr` → `inferMethodCall`（Sema）→ `genMethodCall` 的 `::` 通路（CodeGen）；
  bug-154 的改动只在 `inferMemberAccess`（成员**作为值**，`let f = ...`）与
  `genFnRefCallableObjValue` 的 MemberAccess 分支 —— **两者都不经过这条调用路径**。
- 同批的 A/B 对照（旧编译器现场产物 vs 新编译器）`m3`/`m5`/`m6b`/`mlegacy_b` **24/24 逐字节相同**
  ⇒ 该缺陷不是本批引入的。
- 首参已是 `Path` 的形态（`path.join(path.new("/tmp"), "docs")` ⇒ `/tmp\docs`）正常
  ⇒ 缺陷面精确落在「字符串首参缺 `Path` 包装」。

## 3. 根因方向

- `runtime/builtin/path.h` 的 `join` 重载：`join(const Path& first)` /
  `join(const Path&, const Path&)` / `join(const Path&, const std::string&)` /
  可变参版本 / `join(const Path&, GcString* second)`（`path.h:93-126`）——
  **每一个重载的首参都是 Path**。
- CodeGen 对 `path.*` 的字符串实参**没有**做 `path::new_` 包装：既有包装只服务
  **`Io` 方法**的 `Path` 形参（`ExprMethodCall.cpp` 的 `ioPathWrap`，bug-38）。
  `path.join` 是 builtin 模块函数（走 `::` 通路的 `isNs` 分支），不在那次包装的判据里。
- Sema 侧也没有隐式转换：`ParamInfo.typeName` 是 `Path`，实参 `string` 直接放行。

## 4. 修复方向（未实施）

- 二选一：
  1. **CodeGen**：把 `ioPathWrap` 的判据从「Io 方法」扩展成「该 builtin 函数的形参类型是
     `Path` 且实参是 string」⇒ 生成 `path::new_(arg)`（与 bug-38 同一手法，最小改动）。
  2. **runtime**：给 `join` 补 `GcString*` 首参重载（把首个 GcString* 视作路径字符串）。
     但这只解决 `join`，其它 `path.*` 函数同样会踩 ⇒ 不推荐。
- ⚠️ 修的时候要覆盖「首参/中间参/尾参都是字符串」与「Path 与字符串混用」两种形态
  （`runtime/builtin/path.h:93-126` 的可变参重载按 (Path, Rest...) 递归）。

## 5. 复现探针

- `scripts/_bug14x_probe/b154_call_path.aura`（坏形态）
- `scripts/_bug14x_probe/b154_call_path2.aura`（好形态对照：`join_path=/tmp\docs`）

---
**当前状态**：`2026-12-12` 已登记，**pending_fix**

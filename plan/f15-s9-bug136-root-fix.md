# plan（草案）：bug-136 根治 —— `GenericSemType` 增加「内置具体类型」标记

> 状态：**已按外部审查 `out.md`（Changes Requested）修订**，含 §12 审查记录；随后落地代码并跑回归
> 关联：bug-136（已修，提交 `92e2935`）；本 plan 是它的**根治**方案
> 前置：bug-117 修复（`UNRESOLVED 4→0`）先落地，避免验收基线受干扰
> 修订要点：§4.3 拆三段（P1-1）/ §4.4 诊断计数汇总（P1-2，理由改写）/ §3.4 论证改写（P2-1）/
> §4.1 字段语义与命名取舍（P2-2）/ §7.2 hash 口径来源（P2-3）/ §4.4 include 与 NDEBUG 形态（P2-4）

---

## 1. 背景

`bug-136` 的现象：

```aura
type Boxed = { p: Path }
fun mkBoxed(p: Path) -> Boxed { return { p = p } }
fun main(io: Io) { let bx = mkBoxed(path.new(".")) }   // ← 调用点误报
```
```
error: cannot infer type parameter(s) in call to 'mkBoxed'
```

根因：`Io` / `Path` / `Mutex` / `VariantSpec` 等**内置具体类型**在 Sema 里的类型对象是
`GenericSemType{ name="Path", resolvedName="" }` —— 与「真·未绑定泛型参数」**形态完全相同**。
`containsUnresolvedGeneric` 无法从数据结构上区分，只能靠「名字查表」。

### 1.1 已完成的部分（提交 `92e2935`）

- 新增单点谓词 `isBuiltinConcreteTypeName(name)`
  （`src/Sema/BuiltinRegistry.h:456`）：
  ```cpp
  inline bool isBuiltinConcreteTypeName(const std::string& name) {
      const BuiltinTypeInfo* ti = BuiltinRegistry::get().findType(name);
      return ti != nullptr && ti->primKind == BuiltinPrim::Other;
  }
  ```
- 3 个 Sema 消费点收口到它（`src/Sema/Checker/ExprInfer.cpp`）：
  - `containsUnresolvedGeneric`（:707-724）
  - `containsUnboundGenericParam`（:756-773）
  - `collectGenericNames`（:836-850）
- 同时消灭了 `TypeResolver.cpp:41` 与 `ExprGen.cpp:155` 两处手写名单。
- 回归：`aura_tests` 1987 全绿；harness 两轨 15 个 cpp hash **逐字不变**（纯诊断修复、零 codegen 影响）。
  > 口径注记（A-5 修订）：`15` 是当时样本集规模。现行脚本实测为
  > `scripts/f15_diff_baseline.ps1` **19 个样本 × old/new 双轨**、`scripts/f15_md5_baseline.ps1`
  > **12 个键（单轨）**——两套口径的来源与条目数见 §7.2，本 plan 其余处一律按 §7.2 表述。

### 1.2 不足

判据仍是**「字符串 + 查 registry」**：

- 类型的性质由外部表推断，而不是类型自描述；
- 每一处消费都要带 `name`，无法在没有名字的上下文（未来可能的类型缓存/序列化）判断；
- 与 `AnySemType` / `CallableSemType` 的「专属载体」思路不一致 —— 调研已证明
  `Any` 天然不触发该缺陷（v13 探针 rc=0），正是因为它有专属类型。

本 plan 的目标：把该事实**固化到类型对象上**，使判据变成「读字段」。

---

## 2. 目标与非目标

### 目标
1. `GenericSemType` 能自描述「我是内置具体类型」还是「我是未绑定泛型参数」。
2. 3 个消费点的**主判据**改为读字段；名字查表降级为**兜底**。
3. 行为零变化（本 plan 不改变任何语义，只改判据来源）。

### 非目标
1. **不删兜底谓词**（删除是后续独立 feature，需诊断零触发 + 单独评审）。
2. 不改 `SemType` 的继承体系（不加新子类；那需要审 78 个 `dynamic_cast<GenericSemType>` 分派点）。
3. 不动 `resolvedName` 的语义或赋值点（它有 155 处读写，方案 E 已被否决）。
4. 不处理 `bug-137`（用户 `type Path` 被静默忽略、无同名诊断）—— 独立缺陷。

---

## 3. 已确认的代码事实（调研结论，实施前无需重新验证）

### 3.1 `GenericSemType` 定义（`src/Sema/SemType.h:191-197`）

```cpp
struct GenericSemType : SemType {
    std::string name;           // "Path" / "T"
    std::string resolvedName;   // 非空 = 已实例化 / 自引用 C++ 名
    [[nodiscard]] bool equals(const SemType& other) const override;
    [[nodiscard]] std::string toString() const override;
    [[nodiscard]] std::unique_ptr<SemType> clone() const override;
};
```

### 3.2 16 个创建点，只有 1 个造内置具体类型

| 文件:行 | 造什么 | 需置位 |
|---|---|:-:|
| **`SemTypeUtils.cpp:115`** | **内置具体类型**（`BuiltinPrim::Other` 分支） | ✅ **唯一置位处** |
| `SemTypeUtils.cpp:440` | 自引用占位 | ❌ |
| `SemTypeUtils.cpp:468` | 真泛型参数 | ❌ |
| `SemTypeUtils.cpp:146/154/248/506/524` | Iterator / Optional / 自引用等 | ❌ |
| `CallInfer.cpp:657/666/1023/1041` | 泛型推断 / 替换 | ❌ |
| `TypeResolver.cpp:224/610` | 解析占位 | ❌ |
| `GenericSubstitution.cpp:80` | 泛型替换 | ❌ |
| `SemType.cpp:294` | `clone()` | ⚠️ **需复制字段** |

> 其余 15 处保持默认 `false` 即可 —— 这是本 plan 改动量小的根本原因。

### 3.3 三处实现细节（`src/Sema/SemType.cpp`）

```cpp
bool GenericSemType::equals(const SemType& other) const {      // :279-288
    auto* o = dynamic_cast<const GenericSemType*>(&other);
    if (!o || o->name != name) return false;
    if (!resolvedName.empty() && !o->resolvedName.empty())
        return resolvedName == o->resolvedName;
    return true;
}
std::string GenericSemType::toString() const {                 // :289-292
    if (!resolvedName.empty()) return resolvedName;
    return "<" + name + ">";
}
std::unique_ptr<SemType> GenericSemType::clone() const {       // :293-298
    auto n = std::make_unique<GenericSemType>();
    n->name = name;
    n->resolvedName = resolvedName;
    return n;
}
```

### 3.4 为什么新字段**不能**参与 `equals` / `toString`

- 若参与 `equals`：漏置位会让**同名类型互不相等** ⇒ 类型缓存分裂、赋值兼容判定失败。
  这种错误的排查成本远高于 bug-136（后者只是误报，前者是静默错误语义）。
- 不参与则最坏情况 = 退回 bug-136 的行为（可接受，且有兜底兜住）。
- 安全性依据 —— ⚠️ **A-3（P2-1）修订：原论证「同名必然同形态」不严谨，已替换**：
  - 事实：`GenericSemType` 的两个**不同形态可以同名** ——
    **裸名形态**（`name` 非空 + `resolvedName` 空 + 字段 `true`：裸写 `Path` / 裸写 `Optional` /
    `Iterator`）与**物化形态**（`resolvedName` 非空 + 字段 `false`：`Iterator<int32_t>` 等）。
    所以「同名 ⇒ 同形态」**不成立**，不能作为安全性依据。
  - 真正需要（也真正成立）的性质更弱：
    1. **字段只在「未实例化形态」被读取** —— 3 个消费点全部在
       `if (!g->resolvedName.empty()) return …;` **之后**才读 `g->isBuiltinConcrete`；
       已实例化形态一律走 `resolvedName` 早返回，字段不参与任何判定（见 §4.3 三段代码）。
    2. **`equals` 已把 `resolvedName` 纳入比较**（两者均非空时比 `resolvedName`）——所以
       「裸名形态 vs 物化形态」的区分由 `resolvedName` 承担；字段只细分裸名形态内部的
       「内置具体类型 vs 真泛型参数」，而这两者的 `name` 本来就不同（`Path` vs `T`），
       即便发生同名遮蔽（registry 优先 ⇒ 用户 `type Path` 被忽略，bug-137），
       命中的也只会是**同一个**裸名形态。
  ⇒ 结论不变：**字段不参与 `equals`**；但论证改为「字段只在 `resolvedName` 空的形态被读 +
    `equals` 已含 `resolvedName`」，而不是「同名必然同形态」。
- 不参与 `toString`：它是调试/诊断用的名字表示，加标记会污染既有输出。

---

## 4. 设计方案：三层判据

```
① 字段（自描述，O(1) 读）
② 兜底（名字查 registry，保留）
③ 诊断（debug 构建抓漏置位）
```

### 4.1 第 1 层：数据结构（`src/Sema/SemType.h`）

```cpp
struct GenericSemType : SemType {
    std::string name;
    std::string resolvedName;
    // feature-15 §9 / bug-136 根治：该名字是 BuiltinRegistry 里 **`BuiltinPrim::Other` 的条目**
    //   （不透明具体类型：Path / Io / Mutex / RWMutex / Once / channel / sync.Channel / Type /
    //    Field / Method / Entry / Config / VariantSpec …，以及**裸名形态**的 Optional / Iterator），
    //   不是「未绑定的泛型参数」。两者形态相同（name 非空 + resolvedName 空），
    //   此前只能靠名字查表区分。
    //   ⚠️ A-4（P2-2）语义边界：字段只覆盖 registry 的 `BuiltinPrim::Other` **裸名形态**；
    //     `Callable` / `Any` 因 `semTypeFromAuraName` 早有专属载体（`:101` / `:105` 早返回）
    //     **不经过**本分支；基础类型走 `PrimSemType`、`None` 走专属载体 ⇒ 一律不进本字段。
    //   ⚠️ **物化后的 `Iterator<...>` / `Optional<...>`（resolvedName 非空）字段为 false**
    //     —— 它们不是「裸名形态」，且消费点在此之前已由 resolvedName 早返回，字段不参与判定。
    //
    // ⚠️ 唯一置 true 处：`SemTypeUtils.cpp` 的 `BuiltinPrim::Other` 分支（该分支只在
    //   `findType(name)` 命中时进入 —— out.md §0-1 已确认，未命中走 `ErrorSemType`）。
    //   其余 15 个创建点（真泛型 / 自引用 / Iterator / Optional / 泛型替换）保持默认 false。
    // ⚠️ 不参与 equals / toString：字段只在 resolvedName 空的形态被读，且 equals 已含
    //   resolvedName（论证见 plan §3.4，A-3 修订版）。
    bool isBuiltinConcrete = false;
    ...
};
```

**字段命名取舍（A-4）**：保留 `isBuiltinConcrete`，**不改名**为 `isBuiltinOtherKind`。理由：

1. 它必须与既有的**单点谓词** `isBuiltinConcreteTypeName()`（`Sema/BuiltinRegistry.h:466`，
   92e2935 已定、被 Sema 3 处 + CodeGen 1 处 + TypeResolver 1 处消费）成对阅读——
   3 个消费点里两者相邻出现（`if (g->isBuiltinConcrete)` / `if (isBuiltinConcreteTypeName(g->name))`），
   同名词根能让「字段是谓词的缓存」这一关系一眼可见；改名会让字段与谓词**名字对不上**，
   反而需要额外注释解释「OtherKind 就是 Concrete」。
2. 「语义范围被 `Optional`/`Iterator` 扩大」这件事，用**注释锁边界**比改名更有效
   （改名后仍然会有人问「裸 Iterator 算 OtherKind 吗」），且不动公共 API 的命名史。
3. 若将来真要改名，应与谓词**一起**改（一个独立重构），不宜在本 plan 里半改。

### 4.2 第 2 层：置位 + clone

**置位**（`src/Sema/SemTypeUtils.cpp:115` 附近）：

```cpp
case BuiltinPrim::Other: {
    auto t = std::make_unique<GenericSemType>();
    t->name = ...;
    t->isBuiltinConcrete = true;   // ← 唯一打勾处
    return t;
}
```

⚠️ 实施前必须确认：该分支**只**处理「registry 命中的内置具体类型」。
若它同时处理其它情形（例如未命中的 fallback），需拆开 —— **这一点是本 plan 的第一个待确认项**（见 §9）。

**clone**（`src/Sema/SemType.cpp:293-298`）：

```cpp
auto n = std::make_unique<GenericSemType>();
n->name = name;
n->resolvedName = resolvedName;
n->isBuiltinConcrete = isBuiltinConcrete;   // ← 新增
return n;
```

### 4.3 第 3 层：消费点（`src/Sema/Checker/ExprInfer.cpp` 3 处）

> ⚠️ **A-1（P1-1，必读）：这三处代码形态不同，不得按统一模板套用。**
> 只有 **① `containsUnresolvedGeneric`** 保留 `fnGenericStack_` 循环；
> **② `containsUnboundGenericParam`** 与 **③ `collectGenericNames`** 里**本来就没有**该检查，
> 若照抄统一模板会给它们**新增「可引用泛型」短路** ⇒ 改变行为（违 §2 目标 3）：
> - ② 是**字面判定**（函数注释明确「不做 symtab 判定（类型别名泛型参数全局注册使 lookup
>   恒命中 GenericParam，掩盖因素）」），加短路会把裸 `T` 误判为已绑定
>   ⇒ `sameShapeWithUnbound` / 列表字面量判定行为改变；
> - ③ 本身就是 `fnGenericStack_` 的**生产者**，加检查无意义。

实测依据（`grep -n 'fnGenericStack_' src/Sema/Checker/ExprInfer.cpp`）：
`containsUnresolvedGeneric` 内 `:710-712` 读该栈；②`:756-789` 与 ③`:840-852` 的函数体内
**无该标识符**；其余命中都是 checkFunBody / checkMethodBody / inferFunExpr 等的 push/clear 点。

#### ① `containsUnresolvedGeneric`（`ExprInfer.cpp:702-724`，**保留 fnGenericStack_**）

```cpp
    if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
        if (!g->resolvedName.empty()) return false;              // 已实例化（Iterator<int32_t>）→ 具体
        // 既有语义：当前函数/闭包签名可引用的泛型参数 ⇒ 视为可引用（不是未绑定）
        for (auto& layer : fnGenericStack_)
            if (std::find(layer.begin(), layer.end(), g->name) != layer.end())
                return false;
        // ③-① 字段（自描述）：内置具体类型的裸名形态 ⇒ 不是未绑定泛型
        if (g->isBuiltinConcrete) return false;
        // ③-② 兜底（本 plan 保留；删除是后续独立 feature）+ 诊断
        if (isBuiltinConcreteTypeName(g->name)) {
            checkBuiltinConcreteMarked(*g);
            return false;
        }
        return true;
    }
```

⚠️ **顺序硬约束**：`fnGenericStack_` 必须在字段/兜底**之前**
（用户显式泛型参数与内置类型同名时按「可引用泛型」优先 —— 既有语义，
原 `:722` 注释已写明「放在 fnGenericStack_ 之后」）。

#### ② `containsUnboundGenericParam`（`ExprInfer.cpp:761-768`，**无 fnGenericStack_**）

```cpp
    if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
        if (!g->resolvedName.empty()) return false;              // 已实例化
        // ③-① 字段：内置具体类型不是「裸泛型变量」
        if (g->isBuiltinConcrete) return false;
        // ③-② 兜底 + 诊断
        if (isBuiltinConcreteTypeName(g->name)) {
            checkBuiltinConcreteMarked(*g);
            return false;
        }
        return true;                                             // 裸泛型变量（无 resolvedName）→ 未绑定
    }
```

> ⚠️ **不得**在此加 `fnGenericStack_` 循环（见本节开头）。

#### ③ `collectGenericNames`（`ExprInfer.cpp:842-853`，**无 fnGenericStack_**，命中即 return 不收集）

```cpp
    if (auto* g = dynamic_cast<const GenericSemType*>(t)) {
        if (g->resolvedName.empty()) {
            // ③-① 字段：内置具体类型**不得**当泛型名收集
            //（否则会灌进 fnGenericStack_ 自己，把「签名里出现过该名字」变成掩盖条件）
            if (g->isBuiltinConcrete) return;
            // ③-② 兜底 + 诊断
            if (isBuiltinConcreteTypeName(g->name)) {
                checkBuiltinConcreteMarked(*g);
                return;
            }
            if (std::find(out.begin(), out.end(), g->name) == out.end())
                out.push_back(g->name);
        }
        return;
    }
```

> ⚠️ **不得**在此加 `fnGenericStack_` 循环（它是该栈的生产者）。

### 4.4 第 3 层之③：诊断 helper（同文件单点，**计数汇总**；A-2 修订）

**位置**：`src/Sema/Checker/ExprInfer.cpp` 顶部 `namespace Aura` 内（静态 helper，单点）。

**最终采用的形式**（Release 下退化为空函数，调用点无需条件编译）：

```cpp
#ifdef NDEBUG
// Release：零开销空实现（调用点无条件调用，不产生未使用告警）
static inline void checkBuiltinConcreteMarked(const GenericSemType&) {}
#else
namespace {
// 计数汇总器：进程退出时打印**一行**（aurac 一次编译一个进程 ⇒ 一次编译一行）。
// 用「函数内 static + 析构」而不是跨 TU 的 flush 钩子：SemAnalyzer::analyze() 在
// SemAnalyzer.cpp，本 helper 在 ExprInfer.cpp，后者若要 flush 就得改 SemAnalyzer.h 接口。
struct BuiltinConcreteDiag {
    std::map<std::string, int> counts;   // name → 次数（std::map ⇒ 输出顺序稳定）
    ~BuiltinConcreteDiag() {
        if (counts.empty()) return;
        int total = 0;
        std::string detail;
        for (auto& [n, c] : counts) {
            total += c;
            if (!detail.empty()) detail += ", ";
            detail += n + "×" + std::to_string(c);
        }
        std::fprintf(stderr,
            "[BUG] 共 %d 次 GenericSemType 未打勾 isBuiltinConcrete：%s"
            "（SemTypeUtils.cpp 的 BuiltinPrim::Other 分支应打勾）\n",
            total, detail.c_str());
    }
};
BuiltinConcreteDiag& builtinConcreteDiag() { static BuiltinConcreteDiag d; return d; }
} // namespace

// ③ debug 诊断：名字命中 registry 但字段没打勾 ⇒ 某创建点漏置位。
//    ⚠️ 只在 NDEBUG 关闭（Debug 构建）时存在。本机 `build/CMakeCache.txt`：
//      `CMAKE_BUILD_TYPE:STRING=Debug` + `CMAKE_CXX_FLAGS_DEBUG:STRING=-g`（**无 -DNDEBUG**）
//      ⇒ 现有构建里该诊断**实际生效**，§7.3 的「零触发」是有效判据（不是恒真空检查）。
//    ⚠️ 诊断是**启发式检查，不是绝对不变量**：命中不必然等于出错（边界见 §7.3），
//      核对创建点后接受，不阻断实施。
static void checkBuiltinConcreteMarked(const GenericSemType& g) {
    if (!g.isBuiltinConcrete) ++builtinConcreteDiag().counts[g.name];
}
#endif
```

**为什么是「计数汇总」而不是「每次命中一行」**（A-2：形式采纳，理由**改写**）：

1. **防刷屏**：同一次编译里同一名字可能被三个消费点各查上百次（`containsUnresolvedGeneric`
   在递归里对每个类型节点都会走到），逐次打印会把真正的编译错误淹没；
2. **更稳健**：单行汇总便于 harness 在 stderr 上 grep（`[BUG] 共 N 次`），
   也便于人一眼判断「是同一处漏置还是多处漏置」。

> ⚠️ 与 `out.md` P1-2 的**偏离**：out.md 把该形式论证为「避免中间态假阳性」，Lead 复核
> 判定该论证**不成立**（`CallInfer.cpp:657/666/1023/1041` 等处 `name` 与 `resolvedName` 是
> 连续两条赋值、中间无消费点，且这些对象 `resolvedName` 恒非空 ⇒ 消费点走早返回、
> 诊断根本不会被触达）。本 plan **不采用**该论证，只采纳形式，理由如上两条。
> 详见 §12 审查记录。

**include 影响（A-6）**：`ExprInfer.cpp` 现有 include 为
`Sema/SemAnalyzer.h`、`Sema/BuiltinRegistry.h`、`<algorithm>`、`<set>`
（**实测无 `<cstdio>`**）⇒ 实现步骤须**新增** `#include <cstdio>` 与 `#include <map>`。

---

## 5. 影响分析

| 维度 | 影响 |
|---|---|
| **行为** | **零变化**（判据结论不变：字段 true ⇒ 兜底也必然 true；字段 false ⇒ 走兜底，结果同现状） |
| **产物 / cpp hash** | **零变化**（纯 Sema 判据来源变更，不影响 CodeGen 输入） |
| **性能** | 热路径上少一次 `map::find`（字段先命中）；无额外分配 |
| **内存** | `GenericSemType` 每个实例 +1 字节（可能被对齐填充吸收，实际可能为 0） |
| **ABI** | 仅编译器内部类型，不涉及 runtime/生成代码 |
| **既有测试** | 预期全绿不改；若有用例断言 `sizeof(GenericSemType)` 之类需检查（会 grep 确认） |
| **诊断输出** | Debug 构建下可能向 stderr 打印 `[BUG]` 行（**期望零触发**） |

---

## 6. 边界条件

1. **`resolvedName` 非空**：走既有早返回，字段无关（Iterator / 自引用等）。
2. **真泛型参数**：`isBuiltinConcrete == false` ⇒ 与现状一致。
3. **同名字遮蔽**：registry 优先 ⇒ 用户同名类型被忽略（bug-137）；字段与兜底结论一致。
4. **跨模块深拷贝**：只要 `clone()` 复制字段即可（已覆盖）；✅ 已确认无其它「手工逐字段复制 `GenericSemType`」路径（§9-2，out.md §0-2 复核通过）。
5. **`type CacheKey`**：若存在按 `toString()` 或 `equals` 归一的类型缓存，字段不参与 ⇒ 缓存命中与否不变（符合设计）。
6. **常量/单例**：若有静态 `GenericSemType` 实例，字段默认 false（安全）。

---

## 7. 测试方案

### 7.1 单元测试（`test/sema/test_sema_builtin_concrete_type.cpp` 追加）

| 用例 | 断言 | 状态 |
|---|---|---|
| `GenericSemTypeFieldDefaultsFalse` | 直接构造 ⇒ `isBuiltinConcrete == false`（含只设 name/resolvedName 也无副作用） | ✅ 已落地 |
| `ClonePreservesBuiltinConcreteMark` | true 对象 `clone()` 后仍 true；false 对象 clone 后仍 false（双向） | ✅ 已落地 |
| `PathTypeObjectIsMarked` | 经**公开入口** `extractExports()`（`ModuleExports.types` 的 TypeAlias 项 = `sym.type->clone()`）取 `type MyPath = Path` 的 SemType ⇒ GenericSemType 且字段 true；同族再验 `type MyMutex = Mutex` | ✅ 已落地（**实现方式已修正**，见下） |
| `BaseTypeNeverReachesTheFlag`（新增） | `type MyInt = int` ⇒ 是 `PrimSemType`、**不是** GenericSemType（锁「字段不放宽到基础类型」） | ✅ 已落地 |
| `ExclusiveCarriersNeverReachTheFlag`（新增） | `type MyCb = Callable` / `type MyAny = Any` ⇒ 分别是 `CallableSemType` / `AnySemType`、**不是** GenericSemType（锁 plan §4.1 的语义边界） | ✅ 已落地 |
| `GenericParamNotMarkedBuiltin` | 裸泛型对象字段 false；clone 后仍 false | ✅ 已落地 |

> **实现方式修正（相对本表初稿）**：初稿打算直调 `SemAnalyzer::semTypeFromAuraName`，
> 实测它是 **private**（`SemAnalyzer.h:103`）⇒ 改用公开路径 `extractExports()`
> （测试内联了「解析 → SemAnalyzer::analyze → extractExports」三步）。
> 该路径反而更强：`ModuleExports.types` 存的是 `sym.type->clone()`，
> 一条用例同时覆盖「Other 分支确实打勾」与「clone 保留字段」。
> **不写假测试**：所有断言都落在可观测的真实对象上。

### 7.2 回归

```
cmake --build build
cmake --build test/build
$env:TEMP=$env:TMP='D:\you\Aura\scripts\_tmp'
.\test\build\aura_tests.exe                                   → 基线不变，全绿
powershell -ExecutionPolicy Bypass -File .\scripts\f15_diff_baseline.ps1 -Group G1,G2
powershell -ExecutionPolicy Bypass -File .\scripts\f15_diff_baseline.ps1 -Group G4
powershell -ExecutionPolicy Bypass -File .\scripts\f15_used_regression.ps1
```
- harness 两组 `DIFF=0`、`COMPILE_FAIL=0`、`UNRESOLVED=0`、`TIMEOUT=0`
- `used/1..6` 6/6

**hash 口径（A-5 修订：两套脚本、条目数不同，必须写清来源）**

| 脚本 | 实测条目数 | 轨道 | 本轮怎么用 |
|---|---:|---|---|
| `scripts/f15_diff_baseline.ps1` | **19 个样本**（`b2_io_closure`、`p7_q3_implicit`、`p7_s4_w16`、`p6_b2_multi`、`H1`–`H7`、`H10`、`g2_record_and_tuple`、`g2_any_var`、`g2_match_channel`、`g2b4_literals`、`g2b4_boxing_union`、`g2b4_concat_coroargs`、`g2b4_any_list_param`） | **old / new 双轨** ⇒ 每样本 2 个 cpp hash（合计 38 个） | **只比较 old 侧 19 个**：必须与基线逐个相同 |
| `scripts/f15_md5_baseline.ps1` | **12 个键**（上面 19 个里的前 12 个；`g2*` 7 个不在其中） | **单轨**（只编一次） | 可选补充校验（`-Save` 采过基线时） |

- 依据：`f15_diff_baseline.ps1:58-81` 的 `$samples` 共 19 条 `@{Key=…;Kind=…;Src=…}`；
  `f15_md5_baseline.ps1:59-72` 的 `$samples` 共 12 条。
- 「new 侧 19 个 hash」**不参与本次对表**：`-Group` 不同 ⇒ new 轨产物本来就不同
  （`-Group G4` 档的 new-hash 与 `G1,G2` 档不同是**设计如此**，不是回归）。
- 基线取 **HEAD `9cc316f`（clang-tidy A1–A9 清理后）** 这一版的 old 侧产物。

### 7.3 诊断零触发（本 plan 的核心验证）

跑完 7.2 全部命令后，在 stderr 上 grep `[BUG] 共 .* 次 GenericSemType 未打勾`：
- **零触发** ⇒ 16 个创建点都不漏 ⇒ 满足「后续可删兜底」的前置条件；
- **有触发** ⇒ **停下回报**（附触发场景与 `name` 计数），不得为消诊断乱改创建点。

**边界说明（A-2：诊断是启发式，不是绝对不变量）**：

> 诊断是**启发式检查，不是绝对不变量**；若出现误报，**按创建点核对后接受，不阻断实施**。

具体地：判据是「名字命中 registry 的 `Other` 条目 且 字段为 false」。理论上可能存在
「合法地未打勾」的对象（例如未来某天有创建点故意造一个同名占位），此时诊断会命中而
并非缺陷 —— 这类命中按上面口径处理：核对创建点（`SemTypeUtils.cpp` 的 `Other` 分支是
唯一应打勾处，其余 15 处应保持 false）、确认属实后接受，不在本批扩面修改。

> 与 `out.md` P1-2 的偏离：out.md 主张「`CallInfer.cpp:657/666/1023/1041` 会产生中间态
> 假阳性」，Lead 复核判定**不成立**（`name`/`resolvedName` 连续赋值、中间无消费点，
> 且这些对象 `resolvedName` 恒非空 ⇒ 消费点早返回、诊断不可达）。本 plan 保留上述
> 「启发式」边界说明（这本身是稳健的），但不采用「中间态假阳性」的论证。见 §12。

### 7.4 bug-136 回归

`scripts/bug136_repro/` 的 10 个探针逐个编译，rc 与 bug-136 修复后一致
（v1/v12 为 0；v8 仍为 1，属 bug-137）；`SemaBuiltinConcreteType.*` 5 条单测全绿。

---

## 8. 风险与回退

| 风险 | 等级 | 缓解 | 回退 |
|---|---|---|---|
| 某创建点漏置位 | 中 | 兜底谓词 + debug 诊断（③） | 兜底已保证行为正确；删字段即可 |
| 某处手工逐字段复制类型（非 clone）丢字段 | **低**（§9-2 已确认**不存在**，out.md §0-2） | `clone()` 复制字段（§4.2） | 同上 |
| `BuiltinPrim::Other` 分支不只处理内置具体类型 | **低**（§9-1 已确认**只在命中时进入**，out.md §0-1） | 该分支内无条件置 true | 只在该分支精确位置置位 |
| 诊断形式改动引发 CallInfer 侧的中间态误报 | **低**（Lead 复核：该场景不存在；且改为计数汇总 + 启发式边界说明） | §4.4 + §7.3 边界口径 | 删诊断块 |
| Debug 诊断噪音 | 低 | 计数汇总（进程退出打一行）；Release 空实现 | 删诊断块 |
| 既有测试断言 `sizeof` / 布局 | 低 | grep 确认 | 无需回退（字段在末尾） |

**整体回退成本**：删掉字段 + 3 处读字段 + 诊断 ≈ 15 行，行为立即回到当前（纯谓词）版本。

---

## 9. 待审查 / 待确认项（实施前必须先答）

1. ✅ **已确认**（out.md §0-1，Lead 已复核）：`SemTypeUtils.cpp:107-121` 的
   `BuiltinPrim::Other` 分支**只在 `findType(name)` 命中时进入**（`if (auto* ti = …findType(name))`
   包住整个 switch），未命中直接 `return ErrorSemType::make()`（`:121`）——
   **无 fallback** ⇒ 可在该分支内**无条件**置 `true`。
   > 附注（不影响置位）：registry 里 `Optional`（`BuiltinRegistry.h:293`）与 `Iterator`（`:295`）
   > 也是 `Other`，而 `semTypeFromAuraName` 只对 `Callable`（`SemTypeUtils.cpp:101`）与
   > `Any`（`:105`）早返回 ⇒ **裸写** `Optional`/`Iterator` 也会被置 true。
   > 这与既有谓词 `isBuiltinConcreteTypeName` 的口径**完全同构**（谓词 = findType + Other），
   > 所以行为零变化；字段语义边界已在 §4.1 注释里写清（含「物化形态字段为 false」）。
2. ✅ **已确认**（out.md §0-2，Lead 已复核）：**没有**「手工逐字段复制 `GenericSemType`」——
   `rg 'resolvedName\s*='` 的全部命中都是「创建后设置实例化名」
   （`SemTypeUtils.cpp:148/156/250/526`、`CallInfer.cpp:659/668/1025/1043`、
   `TypeResolution.cpp:219/349`、`GenericSubstitution.cpp:82`、`SemType.cpp:296`），
   无 name+resolvedName 成对拷贝；`rg 'GenericSemType\{'` 只命中注释、**无聚合初始化**
   ⇒ **只需改 `clone()`**（§4.2）。
3. **是否接受「本 plan 保留兜底谓词，删兜底另立 feature」？**
   Lead 建议接受：解耦是目的，不是口号；每一步都要能退回来。
4. **诊断输出形式**：**已定**为 `stderr` **计数汇总一行**
   （`[BUG] 共 N 次 GenericSemType 未打勾 isBuiltinConcrete：Path×3, Iterator×1`，见 §4.4），
   不走 `DiagnosticEngine` —— 它是「编译器自身的不变量违例」，不是用户代码问题，
   不应出现在用户诊断里（红线 5）。
5. **是否需要同步更新 `change.md`？**
   按项目约定（§六 第 4 步），实施前需把具体方案覆盖写入 `change.md` 并等待审查。
   ⚠️ **本批次由 Lead 处理 `change.md`**（简报 §4 明令：实施方不得生成/修改 `change.md`）。

---

## 10. 实施步骤（获批后）

1. ~~回答 §9 的 1、2~~ ✅ 已由 out.md §0 回答并由 Lead 复核（见 §9 的 1、2），无需再调研
2. `SemType.h` 加字段 → `SemTypeUtils.cpp:114-118` 的 `Other` 分支置位 → `SemType.cpp:293-298` clone 复制
3. `ExprInfer.cpp` 加 include（`<cstdio>` / `<map>`）+ 诊断 helper（§4.4），再改 3 处消费点
   **按 §4.3 的三段各自落地**（① 保留 `fnGenericStack_`；②③ 不加）
4. 编译 + `aura_tests`（期望数字不变）
5. 跑 §7.2 全量回归 + §7.3 诊断零触发检查
6. 补 §7.1 单测
7. ⚠️ `change.md` 由 **Lead** 更新（本批次实施方不得生成/修改 `change.md`）

---

## 11. 预期改动量

| 文件 | 行数（实估） |
|---|---:|
| `src/Sema/SemType.h` | +16（含 12 行注释，A-4 后语义边界写全） |
| `src/Sema/SemTypeUtils.cpp` | +1（`t->isBuiltinConcrete = true;`，另 3 行注释可选） |
| `src/Sema/SemType.cpp` | +1（clone 复制字段） |
| `src/Sema/Checker/ExprInfer.cpp` | +3（3 处各 1 行读字段）+ 1（诊断调用 ×3 各 1 行）+ 2（include）+ **+30（诊断 helper：计数汇总 + 双形态）** |
| `test/sema/test_sema_builtin_concrete_type.cpp` | +35 |
| **合计（实现）** | **≈ 50 行**（草案估 20 行偏乐观：诊断从「每次打一行」改成「计数汇总 + Release 空实现」后变长，见 §4.4） |

---

## 12. 审查记录

**审查来源**：`out.md`（Plan 审查报告，159 行）。
**裁决**：**Changes Requested**（1 项 P1 + 1 项潜在 P1 + 4 项 P2）。
**修订人**：f15-impl；**复核裁定人**：Lead。

### 12.1 逐条对应表

| out.md 条目 | 本 plan 的落点 | 怎么改的 |
|---|---|---|
| **P1-1** §4.3「统一形态」把 `fnGenericStack_` 写进 3 处 | §4.3（整节重写） | 拆成 **①/②/③ 三段各自的代码**；段前加醒目警告「三处形态不同，不得按统一模板套用，只有 ① 保留 `fnGenericStack_`」；并给出 `grep` 实测依据（②③ 函数体内无该标识符）与「照抄会改变行为」的具体后果 |
| **P1-2** 中间态假阳性风险（潜在 P1） | §4.4 + §7.3 | **形式采纳**：诊断改为「计数汇总一行」（`[BUG] 共 N 次 …：Path×3, Iterator×1`）；§7.3 补「诊断是启发式、不是绝对不变量；误报按创建点核对后接受、不阻断实施」。**理由不采纳**（见 12.2） |
| **P2-1** §3.4「同名必然同形态」不严谨 | §3.4 | 论证改写为「字段只在 `resolvedName` 空的形态被读 + `equals` 已把 `resolvedName` 纳入比较」，并显式说明「裸名形态 vs 物化形态可同名」。**结论不变**（字段不参与 equals） |
| **P2-2** 字段语义范围 / 命名 | §4.1 | 注释写明「凡 registry 的 `BuiltinPrim::Other` 条目（**裸名形态**）」，并说明 `Callable`/`Any` 因早返回不经过、**物化 `Iterator<...>` 字段为 false**。命名**保留** `isBuiltinConcrete`，取舍理由（与既有谓词成对阅读 / 改名半改更糟 / 语义边界用注释锁）写在同一节 |
| **P2-3** §7.2「15 个 hash」与 md5 12 键两套口径 | §7.2（新增口径表）+ §1.1（加注记） | 实读两个脚本：`f15_diff_baseline.ps1` **19 样本 × old/new 双轨**（`:58-81`）、`f15_md5_baseline.ps1` **12 键单轨**（`:59-72`）；表格写清「本轮只比 old 侧 19 个」，并注明 `-Group` 不同导致 new 侧 hash 天然不同 |
| **P2-4** 诊断 helper 的 include | §4.4 | 实测 `ExprInfer.cpp` 现有 include 无 `<cstdio>` ⇒ 实现步骤明确「新增 `#include <cstdio>` 与 `<map>`」；并给出 `NDEBUG` 双形态（Release 空 inline 函数）以免未使用告警 |
| **§0-1 / §0-2**（§9 两个待确认项） | §9 的 1、2 | 标为 ✅ 已确认，附答案与证据行号（`SemTypeUtils.cpp:107-121` 无 fallback；`rg resolvedName=` 全命中均为「创建后设置」，无聚合初始化） |

### 12.2 对 P1-2 的**偏离说明**（如实记录）

- out.md P1-2 的论证是：`CallInfer.cpp:657/666/1023/1041` 等处「先 `g->name = "Iterator"`、
  下一行才设 `resolvedName`」，若消费点在中间读到会产生**中间态假阳性**诊断。
- **Lead 复核结论：该场景在现有代码中不存在。** 证据：
  1. 这几处 `name` 与 `resolvedName` 是**连续两条赋值**，中间**不调用**任何可能消费该对象的函数；
  2. 且这些对象的 `resolvedName` **恒非空** ⇒ 消费点走 `resolvedName` 早返回，
     诊断代码**根本不会被触达**。
- **本 plan 的处理**：**不把**该错误论证写进 plan（§4.4 / §7.3 均以「防刷屏 + 更稳健」为理由），
  但**采纳**它建议的「计数汇总」诊断形式与「诊断是启发式」的边界说明。
- 这一条是本 plan 与 out.md 唯一的**实质性偏离**（其余 5 条照单采纳）。


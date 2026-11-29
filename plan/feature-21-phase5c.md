# feature-21 Phase 5c 实现草案（**v4**）：`by #f` + `#reflect.target()` / `metadata()`

- **状态**：草案 v4（吸收 `out.md` 三轮审查：B1–B7 / M1–M12 / Y1–Y12 / N1–N18 / F1–F12；**4 项必修已修**，8 项建议已吸收）
- **v3→v4 修订**：F1 `e.message`；F2 拆 `evalByForItem`/`evalByForBound`（Pack 递归传 `Bound`）；F3 前向声明按命名空间改；F4 X7 改 `type_of(#reflect.type(#Player))`；F5 `ByResult.error` 契约（false ⇒ error=""）；F6 裸 `\x1freflect` 分支；F7 `lastMountFail_` 每项失败覆盖；F8 `DeclIndex::fun` 的 `bool*` 出参；F9 访问段顺序；F10 四界判定真正共用 `MountTarget.h`；F11 X6 用不同声明；F12 List 设 `v.type`。
- **依据**：`question.txt` §5.5/§6.5/§6.6/§10.4/§10.6；`plan/feature-21-phase5.md` v7；`change.md` v5；`out.md` 三轮审查
- **前置**：5a/5b 已实施（1773/1773）

---

## 1. 原稿依据

| 原稿位置 | 规定 |
| :--- | :--- |
| §6.5 `:403-411` | 挂载侧 `by #f`：`#fun small_params(t: #reflect.Target) -> bool` |
| §5.5 `:301-309` | 泛型侧 `by #f` 收 `#reflect.Type` —— Phase 7 |
| §6.6 `:413-415` | 检查时机 = 挂载时 |
| §10.6 `:940-953` | `target()`/`metadata()` 为编译期方法 |
| §10.4 `:909-921` | 仅编译期；运行期走 `collect` |

## 2. 现状（关键事实）

| 项 | 现状 |
| :--- | :--- |
| `by #f` | `checkBound` By 分支占位（`MetaMountChecker.cpp:140-141`） |
| `#reflect` 兜底 | `Evaluator.cpp:890` |
| `FunInfo` | `decl` / `typeParams`（**`vector<string>`**，`DeclIndex.h:23-29`）/ `isComptime` / `modulePath` / `isPublic` |
| `DeclIndex::fun` | 需 `bool* ambiguous` 出参（`DeclIndex.h:44-45`） |
| `EvalFailure` | 字段 **`node` / `message` / `stack`**（`Evaluator.h:38-44`） |
| `callFun` | `(decl, typeParams, args, explicitTypes, Env&)`（`Evaluator.cpp:739-778`） |
| `collectMounts` | `metaPrefixes` 反序（:188）；`rec.at=mc`；`mountTable_->add`（:242） |
| `MountTable` | `add()` + **const** `records()`（`MountTable.h:45-53`） |
| EvalPass 失败 | `diag_.error` ⇒ `main.cpp:217/433` return 1，Sema 不跑 |
| `declKindName` | TypeDecl ⇒ `"record"`；其它 ⇒ **`"decl"`**（`Evaluator.cpp:33-39`） |
| `declQualifiedName` | `stem+"."+base`；method 丢 receiver（:41-52） |
| `Param::type` | `unique_ptr<TypeExpr>` 可空（`Stmt.h:16-19`） |
| `parseTypeInfo` | `"Optional<int>"` 成 Record `"Optional"`（:1083-1102） |
| `typeNameOf(NamedType)` | 丢 `namespacePrefix`（:1017-1033） |
| `literalText`/`stripMeta` | `MetaCollect.cpp` 匿名 namespace（:189-201）；`stripMeta` 在 `Evaluator.cpp:65`；`displayNameOfComptimeValue`（`EvalPass.cpp:259-263`）第三份 |
| `#fun` 跳过 Sema | `SemAnalyzer.cpp:121-122` |
| `#H{}` 可贴不可挂载声明 | `collectMounts` 不排除（Sema `isMountableDecl` 更晚） |
| 命名空间 | `Evaluator.h` 在 `Aura::ct`；`SemAnalyzer.h` 在 `Aura`（已有 `namespace ct { class MetaRegistry; class MountTable; }`，:19-25） |

## 3. 设计

### 3.1 `#reflect.Target`（宽集）

```aura
#reflect.Target    = { name: string, kind: string, params: [ParamSpec] }
#reflect.ParamSpec = { name: string, type: reflect.Type, has_default: bool }
```

| 字段 | 规则 |
| :--- | :--- |
| `Target.name` | `targetNameOf(decl)`：fun=`f`；method=**`receiverType+"."+name`**；type=`t->name`；interface=`i->name`；其它（不可挂载）⇒ **`""`**（N11） |
| `Target.kind` | 复用 `declKindName`（`"fun"/"method"/"record"/"interface"`，兜底 `"decl"`） |
| `Target.params` | `[ParamSpec]`；type/interface ⇒ **空列表**（M11） |
| `ParamSpec.name` | `Param::name` |
| `ParamSpec.type` | `Param::type == nullptr` ⇒ `{name:"?", kind:"unknown", id:0}`（B6）；否则 `typeNameOf`→`parseTypeInfo`→`makeTypeView` |
| `ParamSpec.has_default` | `Param::defaultExpr != nullptr` |

- `kindNameOfInfo(const TypeInfo&)`（新建，Y4；优先级 N14）：① `TypeInfo::Kind::Optional/List/...` 直接映射；② 仅 `kind==Record && name=="Optional"/"Array" && !typeArgs.empty()`（`parseTypeInfo` 误判）⇒ fallback。
- **可见性（N7）**：`makeTargetView` **public**；`makeParamSpec`/`makeMetadata`/`makeConfig`/`targetNameOf`/`kindNameOfInfo` 私有。
- **List 的 `v.type`（F12）**：所有 helper 构造 `List` 时顺手 `v.type = typeOf(v)`（避免 `type_of(metadata())` 得 `Array<unknown>`）。
- Target/ParamSpec 仅作 `#fun` 谓词参数（M10）。
- 内部表示：`\x1freflect.Target` / `\x1freflect.ParamSpec`。

### 3.2 窗口 + RAII（F9 访问段顺序）

```cpp
// ---- Evaluator.h（Evaluator 类内）----
private:
    const ct::MountRecord* currentMount_ = nullptr;   // 在 Aura::ct 内 ⇒ 无需 `ct::`
public:
    void setCurrentMount(const ct::MountRecord* r) { currentMount_ = r; }
    struct CurrentMountGuard {                        // 嵌套类：可访问外围 private
        Evaluator& ev;
        const ct::MountRecord* saved;
        CurrentMountGuard(Evaluator& e, const ct::MountRecord* r)
            : ev(e), saved(e.currentMount_) { ev.currentMount_ = r; }
        ~CurrentMountGuard() { ev.currentMount_ = saved; }
        CurrentMountGuard(const CurrentMountGuard&) = delete;
        CurrentMountGuard& operator=(const CurrentMountGuard&) = delete;
    };
```

- 前向声明（**F3**）：`Evaluator.h` 在 `Aura::ct` 内 ⇒ 文件顶部写 `struct MountRecord;`（**不是** `struct ct::MountRecord;`）。
- 使用点（EvalPass）：`Evaluator::CurrentMountGuard g(*evaluator_, &rec);`
- `\x1freflect` 分派加 `target`/`metadata`：`currentMount_ == nullptr` ⇒ `fail(at, "'#reflect.target' is only available during mount evaluation")` / 同款 `metadata` 文案（M9）。谓词内间接调用的 `#fun` 仍可用。
- N17：可见 ≠ 已校验（文档写明）。

### 3.3 `#reflect.metadata()`（完整形态）

```aura
#reflect.Metadata = { annotator: string, config: Config }
#reflect.Config   = { ... }
#reflect.Config.get(key: string) -> string
```

- 数据源：`MountRecord.fields`；可见性含自身/默认值/无跨模块（M8）。
- `Metadata.annotator` = `rec.meta->name`（**已是 `"T"`**，`stripMeta` 幂等，N16）。
- `Metadata.config` = 摊平 View：`Value{Record, s="\x1freflect.Config", names=fields[i].name, elems=Value::makeString(literalText(fields[i].value))}`。
  - 该 List 按 F12 设 `v.type`。
- `Config.get`：`callMethodOn` 新增 `\x1freflect.Config` 分派（`\x1freflect.Type` 之后、`isBuiltinMethod` 之前，Y6）；线性查 names；无键 ⇒ 空串。
- 顺序（N12）：表序 = 反序收集序（与 `byAnnotator` 一致，文档写明）。

### 3.4 `by #f` 求值：B 阶段末尾、两段式

#### 3.4.1 两段式（B4/N3/N4）

```
collectMounts(program):
    ① 现有收集逻辑（不变）
    ② evaluateMountPredicates():
       for (MountRecord& rec : mountTable_->recordsMutable()) {          // N4
           if (rec.modulePath != modulePath_) continue;                  // N3
           if (!rec.meta || !rec.meta->mountWhere) continue;
           for (std::size_t i = 0; i < rec.meta->mountWhere->items.size(); ++i) {
               const WhereItem& item = rec.meta->mountWhere->items[i];
               if (!item.hasBound) continue;
               evalByForItem(rec, i, item, /*path=*/{});
           }
       }
```

- `MountTable` 增 `std::vector<MountRecord>& recordsMutable() { return records_; }`（N4）。
- `currentMount_` 指向表内元素（此时不再 add ⇒ 稳定，B4/B7）。

#### 3.4.2 求值（F1/F2/F5/F8/N15 修法）

```
evalByForItem(rec, itemIndex, const WhereItem& item, path):
    if (!mountTargetMatches(rec.decl, item.target)) return;     // B3：不匹配 ⇒ 跳过
    evalByForBound(rec, itemIndex, item.bound, path);           // 分派到界

evalByForBound(rec, itemIndex, const Bound& b, path):           // F2：**传 Bound**，不传 WhereItem
    if (b.Kind == Bound::Kind::By) {
        evalOneBy(rec, itemIndex, path, b);
    } else if (b.Kind == Bound::Kind::Pack) {
        for (std::size_t k = 0; k < b.pack.size(); ++k) {
            path.push_back(k);
            evalByForBound(rec, itemIndex, b.pack[k], path);    // 递归子界
            path.pop_back();
        }
    }
    // Throws/Impl：Sema 负责，EvalPass 跳过

evalOneBy(rec, itemIndex, path, const Bound& b):
    const std::string& name = b.name;
    bool amb = false;
    const FunInfo* fi = index_.fun(name, modulePath_, &amb);    // F8：bool* 出参
    if (amb)  { record(rec, itemIndex, path, name, false, "ambiguous compile-time function '#" + name + "'"); return; }
    if (!fi)  { record(rec, itemIndex, path, name, false, "undefined compile-time function '#" + name + "'"); return; }
    if (!fi->isComptime) { record(rec, itemIndex, path, name, false, "'by #" + name + "' must reference a '#fun'"); return; }
    if (fi->decl->params.size() != 1) { record(rec, itemIndex, path, name, false, "'by #" + name + "' predicate must take exactly 1 parameter"); return; }
    Value target = makeTargetView(rec);                          // public（N7）
    Evaluator::CurrentMountGuard g(*evaluator_, &rec);
    try {
        bool passed = evaluator_->callMountPredicate(*fi->decl, fi->typeParams, target, *rec.at);  // N2
        // F5：**返回 false 时 error 为空**（由 Sema 统一生成文案）
        record(rec, itemIndex, path, name, passed, passed ? "" : "");
    } catch (const EvalFailure& e) {
        record(rec, itemIndex, path, name, false, e.message);    // F1：字段是 message
    }
```

- `record(...)` = `rec.byResults.push_back(ByResult{itemIndex, path, name, passed, error})`。
- **只记录不报错**（B2）；OR 由 Sema 短路（B3）。

#### 3.4.3 `callMountPredicate`（N1/M2：返回 bool）

```cpp
bool callMountPredicate(const FunDecl& f,
                        const std::vector<std::string>& typeParams,
                        const Value& target,
                        const ASTNode& at) {
    Env env;
    Value r = callFun(f, typeParams, {target}, {}, env).wait();   // task.h:76
    if (r.kind != Value::Kind::Bool)
        fail(at, "'by #" + f.name + "' predicate must return bool");   // 唯一 bool 校验
    return r.b;
}
```

### 3.5 `MountRecord.byResults`（M5 + F5 契约）

```cpp
struct ByResult {
    std::size_t itemIndex = 0;
    std::vector<std::size_t> packPath;
    std::string funName;
    bool passed = false;
    std::string error;   // 语义（F5）：非空 = 查找/签名/求值错误；空 ⇒ 看 passed
};
```

- `passed=false && error.empty()` = 谓词返回 false（Sema 生成文案）；`error` 非空 = 出错。

### 3.6 Sema 消费（N8/F7/F10）

- 签名：`checkBound(rec, decl, b, target, itemIndex, path&)`；`checkWhere(rec, decl, where)`。
- `checkWhere`（N10 下标循环 + N8 清空 + F7 覆盖）：

```cpp
lastMountFail_.clear();                              // N8：每条记录开头清空
for (std::size_t i = 0; i < where.items.size(); ++i) {
    const auto& item = where.items[i];
    if (!kMountTargets.contains(item.target)) { lastMountFail_.clear(); error(...); return false; }
    if (!declMatchesTarget(decl, item.target)) continue;
    if (!item.hasBound) return true;
    std::vector<std::size_t> path;
    if (checkBound(rec, decl, item.bound, item.target, i, path)) return true;
    // F7：失败原因由 checkBound 覆盖写 lastMountFail_（"最后一个失败项"）
}
return false;
```

- `checkBound`：每次失败**覆盖** `lastMountFail_`（F7）：
  - Throws：`lastMountFail_ = "'throws' bound is not satisfied"`（或矩阵文案）
  - Impl：`lastMountFail_ = "'impl " + b.name + "' bound is not satisfied"`
  - By：`br->error` 非空 ⇒ 用它；否则 `"'by #" + b.name + "' predicate returned false"`
  - Pack：子界覆盖（自然）
- `findByResult`：SemAnalyzer 私有（N10）。
- `checkMetaMounts`（B2：一条）：`error(at, "metadata '" + rec.meta->name + "' cannot be mounted here" + (lastMountFail_.empty() ? "" : ": " + lastMountFail_));`
- **F10**：`kMountTargets` 与 `declMatchesTarget` **真正迁入** `MountTarget.h`（Sema 与 EvalPass 共用同一函数/常量；Sema 的本地副本删除），`mountTargetMatches` 即其实现。

### 3.7 `Sentinel.h`（N5/F6/N13/B1）

```cpp
// src/CompileTime/Sentinel.h
#pragma once
#include <string>
#include <string_view>
#include "Value.h"

namespace Aura::ct {
inline constexpr std::string_view kMetaPrefix    = "\x1fmeta.";
inline constexpr std::string_view kReflectPrefix = "\x1freflect.";

inline std::string sentinelStrip(std::string_view s, std::string_view prefix) {
    return s.rfind(prefix, 0) == 0 ? std::string(s.substr(prefix.size())) : std::string(s);
}
inline std::string stripMeta(const std::string& s) { return sentinelStrip(s, kMetaPrefix); }
inline std::string reflectViewTypeName(const std::string& s) {
    if (s == "\x1freflect") return "reflect";                       // F6：裸 #reflect 对象
    if (s.rfind(kReflectPrefix, 0) == 0) return "reflect." + std::string(s.substr(kReflectPrefix.size()));
    return stripMeta(s);
}
inline std::string literalText(const Value& v) {                    // N5：inline 定义
    switch (v.kind) {
        case Value::Kind::String: return v.s;
        case Value::Kind::Int:    return std::to_string(v.i);
        case Value::Kind::Bool:   return v.b ? "true" : "false";
        default: return "";
    }
}
} // namespace Aura::ct
```

- `Evaluator.cpp`：删本地 `stripMeta`，`using ct::stripMeta;`。
- `MetaCollect.cpp`（`namespace Aura`）：删本地 `stripMeta`/`literalText`，`using ct::stripMeta; using ct::literalText;`（N5）。
- `EvalPass.cpp` 的 `displayNameOfComptimeValue`：改为 `ct::reflectViewTypeName`（N13；F6 的裸 `\x1freflect` 分支保证与旧 `substr(1)` 行为一致）。
- `evalReflectTypeOf` 的 Record 分支用 `reflectViewTypeName(v.s)`。

## 4. 文件与接口（F3/F10 修正）

| 文件 | 改动 |
| :--- | :--- |
| **新建** `src/CompileTime/Sentinel.h` | 上述（inline 定义） |
| **新建** `src/CompileTime/MountTarget.h` | `kMountTargets` + `mountTargetMatches(decl, target)`（Sema `declMatchesTarget` **迁移至此并被删除本地副本**，F10） |
| `src/CompileTime/Evaluator.h` | **`struct MountRecord;`**（`Aura::ct` 内，F3）；`private: currentMount_`；`public: setCurrentMount` + **`CurrentMountGuard` 嵌套类**（F9）；`makeTargetView` public；`callMountPredicate` public（bool） |
| `src/CompileTime/Evaluator.cpp` | 实现 + `target`/`metadata`/`Config.get` 分派 + `type_of` 用 `reflectViewTypeName`；删本地 `stripMeta` |
| `src/CompileTime/MountTable.h` | `ByResult` + `byResults` + `recordsMutable()` |
| `src/CompileTime/EvalPass.{h,cpp}` | 两段式 + 模块过滤 + target 过滤 + 只记录 + Guard；`displayNameOfComptimeValue` 收敛 |
| `src/Sema/SemAnalyzer.h` | 在现有 `namespace ct { … }` 块内加 **`struct MountRecord;`**（F3）；`checkBound/checkWhere` 新签名；`lastMountFail_`；`findByResult` 私有 |
| `src/Sema/Checker/MetaMountChecker.cpp` | 下标循环 + Pack push/pop + By 分支 + `lastMountFail_` 覆盖；**删本地 `declMatchesTarget`/白名单，改 `mountTargetMatches`**（F10） |
| `src/CodeGen/MetaCollect.cpp` | 删本地 `stripMeta`/`literalText`，`using ct::…` |
| **新建** `test/compile_time/test_by_predicate.cpp` | X1–X7 |
| `READMEs/17-compile-time.md` / `change.md` | 文档 |

## 5. 风险与对策

| # | 风险 | 对策 |
| :-: | :--- | :--- |
| R1 | ~~unify 失败~~（前提不成立） | 已删；改签名校验（M1） |
| R2 | 谓词递归/深度 | 复用 `callFun` 限制 |
| R3 | `where`（泛型）现状 = 静默忽略 | 5c 不触碰；Phase 7 |
| R4 | EvalFailure vs 返回 false | F5 契约：error 非空 = 出错；空 + passed=false = 返回 false |
| R5 | metadata 顺序/可见性 | 两段式 + 含自身/默认值；表序写明 |
| R6 | 零成本 | 无 by/无 import ⇒ 无产物变化 |
| R7 | `Param::type` 空 | `"?"`/unknown/0 |
| R8 | Optional Record 误判 | `kindNameOfInfo` 优先级（N14） |
| R9 | 不可挂载声明 | `targetNameOf` 兜底 `""`；kind `"decl"` |
| R10 | metadata 可见 ≠ 已校验 | 文档（N17） |

## 6. 测试（X1–X7，F4/F11/F12 修订）

| 用例 | 源码 | 期望 |
| :-: | :--- | :--- |
| **X1** | `#fun small_params(t: #reflect.Target) -> bool { return t.params.len() <= 3 }` + `#type H #where { method : by #small_params } = { }` + `#H{}` + `fun (self P) m(a, b) {}` | 通过 |
| **X2** | 同 X1，方法 4 参数 | `metadata 'H' cannot be mounted here: 'by #small_params' predicate returned false`（一条） |
| **X3** | `#fun named(t: #reflect.Target) -> bool { return t.name == "P.m" }` | 挂 `P.m` 通过；`P.n` 失败 |
| **X4** | `#fun bad(t: #reflect.Target) -> int { return 1 }` | `metadata 'H' cannot be mounted here: 'by #bad' predicate must return bool`（F1 后可达） |
| **X5** | `#fun has_int(t: #reflect.Target) -> bool { for p in t.params { if p.type.name() == "int" { return true } } return false }` + `m(a: int)` / `m2(b: string)`；另 `o(c: Optional<int>)` 断言 `p.type.kind()=="optional"` | `m` 通过；`m2` 失败；Optional kind 正确（N18） |
| **X6** | `#fun has_tag(t: #reflect.Target) -> bool { for m in #reflect.metadata() { if m.annotator == "Tag" && m.config.get("name") == "p" { return true } } return false }` + `#Tag{ name = "p" }` 挂 `m`（`#H{}` 在其后）；失败分支用**另一个方法** `n` + `#Tag{ name = "q" }`（**不同声明**，F11） | `m` 通过；`n` 失败 |
| **X7** | `#fun is_target(t: #reflect.Target) -> bool { return #reflect.type_of(#reflect.target()).name() == "reflect.Target" }`；第二断言 **`#reflect.type_of(#reflect.type(#Player)).name() == "reflect.Type"`**（F4） | 通过 |
| 回归 | 全量 | 1773 + 新增，全绿 |

## 7. 实施阶段

| 步 | 内容 | 验收 |
| :--- | :--- | :--- |
| **5c-1** | `Sentinel.h`（N5/F6/N13）+ `MountTarget.h`（F10）+ `kindNameOfInfo`（N14）+ `targetNameOf`（N11）+ 宽集 Target/ParamSpec（B6/R7/F12） | 编译 + 1773 |
| **5c-2** | `currentMount_` + 嵌套 `CurrentMountGuard`（F9）+ `target()`/`metadata()`/`Config.get`（Y6） | 编译 + 1773 |
| **5c-3** | `MountTable.recordsMutable()`（N4）+ `ByResult` + `evaluateMountPredicates`（两段式 + 模块过滤 + target 过滤 + `evalByForBound`（F2）+ `amb` 出参（F8）+ `.wait()`） | 编译 + 1773 |
| **5c-4** | Sema：下标循环 + Pack 路径 + By 分支 + `lastMountFail_` 覆盖（F7）+ 一条拼接 + 删本地四界（F10） | 编译 + 1773 |
| **5c-5** | 测试 X1–X7（F4/F11/F12 场景） | 全量绿（1773 + 7） |
| **5c-6** | 文档 | 手册一致 |

## 8. 三轮审查响应汇总

| 轮 | 项 | 状态 |
| :-: | :--- | :--- |
| 一轮 | B1–B7（7 硬阻塞） | ✅ 全部修（§3 各节） |
| 一轮 | M1–M12 / Y1–Y12 | ✅ 全部吸收 |
| 二轮 | N1–N18 | ✅ 全部修（v3） |
| 三轮 | **F1** `e.message` | ✅ §3.4.2 |
| 三轮 | **F2** Pack 递归拆函数 | ✅ §3.4.2 `evalByForBound` |
| 三轮 | **F3** 前向声明语法 | ✅ §3.2/§4（`struct MountRecord;` / `namespace ct` 块内） |
| 三轮 | **F4** X7 断言 | ✅ §6 X7 改 `type_of(#reflect.type(#Player))` |
| 三轮 | F5–F12 | ✅ §3.4.2/§3.5/§3.6/§3.7/§4/§6 |

## 8.5 裁定汇总（2026-11-29）

| # | 裁定点 | 主人裁定 | 落点 |
| :-: | :--- | :--- | :--- |
| 1 | Target 字段集 | 宽集（ParamSpec） | §3.1；X5 |
| 2 | `metadata()` | 完整（Config 由表生成） | §3.3；X6 |
| 3 | `by #f` 失败诊断 | 两条 → 一条带原因（B2） | §3.6；X2 |
| 4 | `type_of(Target)` | 统一哨兵映射（F6 补裸前缀） | §3.7；X7 |

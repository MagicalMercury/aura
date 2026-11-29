# feature-21 Phase 5c 实施文档：`by #f` + `#reflect.target()` / `metadata()`

- **Date**：2026-11-29（**5c v1**：基于 `plan/feature-21-phase5c.md` **v4**；三轮 plan 审查 B1–B7 / M1–M12 / Y1–Y12 / N1–N18 / F1–F12 已全部吸收）
- **状态**：待实施（未落地 5c 源码）
- **依据**：`question.txt` §5.5（:301-309）、§6.5（:403-411）、§6.6（:413-415）、§10.4（:909-921）、§10.6（:940-953）；`plan/feature-21-phase5c.md` v4；`out.md` 三轮审查
- **前置**：5a/5b 已实施（全量 **1773/1773**）
- **旧文档**：`backups/change-md/change.md.20261129_151747.pre-f21-phase5c.md`（5a/5b 实施稿，1252 行 / md5 `3C0F175F…`）

---

## 0. 范围

| 做 | 不做 |
| :--- | :--- |
| 5c-挂载侧：`#where { … : by #f }` 在**挂载时**调用 `#fun` 谓词（收 `#reflect.Target` → bool） | 泛型侧 `by #f`（收 `#reflect.Type`）—— **Phase 7** |
| `#reflect.target()` / `#reflect.metadata()`（编译期，仅挂载上下文） | 运行期 `Entry.metadata`（P5-D23 收窄；`AnnotEntry` 数据已备） |
| `Target{name,kind,params:[ParamSpec]}` + `ParamSpec{name,type,has_default}` | `Target.metadata` 字段（由 `metadata()` 提供） |
| `Metadata{annotator,config}` + `Config.get(key)`（Config **由挂载表生成**） | 完整 `ParamSpec` 的运行期形态（5d） |
| 四界判定共享 `MountTarget.h`；哨兵前缀收敛 `Sentinel.h` | `where`（泛型约束）校验 —— 现状**静默忽略**，Phase 7 |

## 1. 文件级改动总表

| 文件 | 动作 |
| :--- | :--- |
| `src/CompileTime/Sentinel.h` | **新建**：前缀常量 + `stripMeta`/`reflectViewTypeName`/`literalText`（inline 定义） |
| `src/CompileTime/MountTarget.h` | **新建**：`kMountTargets` + `mountTargetMatches`（Sema/EvalPass 共用） |
| `src/CompileTime/Evaluator.h` | `struct MountRecord;` 前向；`currentMount_`（private）；`setCurrentMount` + `CurrentMountGuard`（public 嵌套）；`makeTargetView`/`callMountPredicate` public；`targetNameOf`/`kindNameOfInfo`/`makeParamSpec`/`makeMetadata`/`makeConfig` private |
| `src/CompileTime/Evaluator.cpp` | 上述实现；`\x1freflect` 的 `target`/`metadata`/`Config.get` 分派；`type_of` 用 `reflectViewTypeName`；删本地 `stripMeta` |
| `src/CompileTime/MountTable.h` | `ByResult` + `MountRecord.byResults` + `recordsMutable()` |
| `src/CompileTime/EvalPass.{h,cpp}` | 两段式：收集后 `evaluateMountPredicates()`（模块过滤 + target 过滤 + 只记录）；`displayNameOfComptimeValue` 收敛 |
| `src/Sema/SemAnalyzer.h` | `namespace ct` 块内 `struct MountRecord;`；`checkBound/checkWhere` 新签名；`lastMountFail_`；`findByResult`|
| `src/Sema/Checker/MetaMountChecker.cpp` | 下标循环 + Pack 路径 + By 分支 + `lastMountFail_` 覆盖 + 一条拼接；删本地四界判定 |
| `src/CodeGen/MetaCollect.cpp` | 删本地 `stripMeta`/`literalText`，`using ct::…` |
| `test/compile_time/test_by_predicate.cpp` | **新建**：X1–X7 |
| `READMEs/17-compile-time.md` / `issues/features/feature-21-progress.md` | 文档 |

## 2. 新建文件

### 2.1 `src/CompileTime/Sentinel.h`

```cpp
#pragma once
// feature-21 Phase 5c：哨兵前缀的统一处理（B1/N5/F6/Y11）。
// `\x1f` 为 1 字节；前缀长度一律用 `.size()`，禁止手算（B1 的 11/9 错误即手算所致）。
#include <string>
#include <string_view>

#include "Value.h"

namespace Aura::ct {

inline constexpr std::string_view kMetaPrefix    = "\x1fmeta.";     // 1 + 5
inline constexpr std::string_view kReflectPrefix = "\x1freflect.";  // 1 + 8 = 9

inline std::string sentinelStrip(std::string_view s, std::string_view prefix) {
    return s.rfind(prefix, 0) == 0 ? std::string(s.substr(prefix.size())) : std::string(s);
}

// 元数据实例的内部名 "\x1fmeta.<T>" → "<T>"（幂等：无前缀原样返回）
inline std::string stripMeta(const std::string& s) { return sentinelStrip(s, kMetaPrefix); }

// 编译期 reflect 视图的内部名：覆盖**所有** `\x1freflect.*`，并含裸 `\x1freflect`（F6）。
//   "\x1freflect"       → "reflect"          （`#reflect` 对象本身）
//   "\x1freflect.Type"  → "reflect.Type"
//   其它                → stripMeta(s)        （`\x1fmeta.*` 保持旧行为）
inline std::string reflectViewTypeName(const std::string& s) {
    if (s == "\x1freflect") return "reflect";
    if (s.rfind(kReflectPrefix, 0) == 0)
        return "reflect." + std::string(s.substr(kReflectPrefix.size()));
    return stripMeta(s);
}

// 编译期值的「原值文本」（与 5b 的 MetaCollect::literalText 逐字一致；N5：inline 定义）
inline std::string literalText(const Value& v) {
    switch (v.kind) {
        case Value::Kind::String: return v.s;          // 原值；emit 时 lit() 转义一次
        case Value::Kind::Int:    return std::to_string(v.i);
        case Value::Kind::Bool:   return v.b ? "true" : "false";
        default: return "";                            // 复杂值：留空（后续扩展）
    }
}

} // namespace Aura::ct
```

### 2.2 `src/CompileTime/MountTarget.h`

```cpp
#pragma once
// feature-21 Phase 5c：`#where` 四界目标的**单一来源**（F10：Sema 与 EvalPass 共用，禁止分叉）。
#include <set>
#include <string>

#include "AST/Stmt.h"

namespace Aura::ct {

// 合法挂载目标（四界）。泛型目标（T/U 等）不在此列（Sema 报 M7 诊断）。
inline const std::set<std::string>& mountTargets() {
    static const std::set<std::string> k{"fun", "method", "type", "interface"};
    return k;
}

inline bool mountTargetMatches(const Decl& d, const std::string& t) {
    if (t == "fun")       return dynamic_cast<const FunDecl*>(&d) != nullptr;
    if (t == "method")    return dynamic_cast<const MethodDecl*>(&d) != nullptr;
    if (t == "type")      return dynamic_cast<const TypeDecl*>(&d) != nullptr;
    if (t == "interface") return dynamic_cast<const InterfaceDecl*>(&d) != nullptr;
    return false;
}

} // namespace Aura::ct
```

## 3. `Evaluator` 改动

### 3.1 `Evaluator.h`

```cpp
// 文件顶部（namespace Aura::ct 内，F3：**不能**写 `struct ct::MountRecord;`）
struct MountRecord;

// 类内：
private:
    const ct::MountRecord* currentMount_ = nullptr;      // 仅挂载谓词求值期间非空

public:
    void setCurrentMount(const ct::MountRecord* r) { currentMount_ = r; }

    // F9：嵌套类（可访问外围 private）；RAII 保证异常路径复位（B7）
    struct CurrentMountGuard {
        Evaluator& ev;
        const ct::MountRecord* saved;
        CurrentMountGuard(Evaluator& e, const ct::MountRecord* r)
            : ev(e), saved(e.currentMount_) { ev.currentMount_ = r; }
        ~CurrentMountGuard() { ev.currentMount_ = saved; }
        CurrentMountGuard(const CurrentMountGuard&) = delete;
        CurrentMountGuard& operator=(const CurrentMountGuard&) = delete;
    };

    // N7：EvalPass 调用的视图构造器必须 public
    Value makeTargetView(const ct::MountRecord& rec);
    // N1：bool 返回的谓词调用包装
    bool callMountPredicate(const FunDecl& f, const std::vector<std::string>& typeParams,
                            const Value& target, const ASTNode& at);

private:
    std::string targetNameOf(const Decl& d);                  // B5/N11
    std::string kindNameOfInfo(const TypeInfo& t);            // Y4/N14
    Value makeParamSpec(const Param& p);                      // 每参数视图
    Value makeMetadata(const ct::MountRecord& rec);           // Metadata{annotator,config}
    Value makeConfig(const ct::MountRecord& rec);             // 摊平 Config（names/elems）
```

### 3.2 `Evaluator.cpp` 实现（逐条）

```cpp
// ---- B5/N11：Target.name 的**专用** helper（不复用 declQualifiedName：它带模块前缀且 method 丢 receiver）----
std::string Evaluator::targetNameOf(const Decl& d) {
    if (auto* f = dynamic_cast<const FunDecl*>(&d))            return f->name;
    if (auto* m = dynamic_cast<const MethodDecl*>(&d))         return m->receiverType + "." + m->name;
    if (auto* t = dynamic_cast<const TypeDecl*>(&d))           return t->name;
    if (auto* i = dynamic_cast<const InterfaceDecl*>(&d))      return i->name;
    return "";                                                 // 不可挂载声明（N11）
}

// ---- Y4/N14：TypeInfo → kind 串（**新建**；4b 的 switch 是 Value::Kind，不可复用）----
std::string Evaluator::kindNameOfInfo(const TypeInfo& t) {
    using K = TypeInfo::Kind;                                  // 以 Value.h 实际枚举为准
    switch (t.kind) {
        case K::Optional: return "optional";
        case K::List:     return "array";
        // …其余按 TypeInfo::Kind 枚举补齐（Record/Enum/Union/Iterator/Fun…）
        case K::Record: {
            // N14：parseTypeInfo("Optional<int>") 会落成 Record "Optional" ⇒ 仅此误判做 fallback
            if (t.name == "Optional" && !t.typeArgs.empty()) return "optional";
            if (t.name == "Array"    && !t.typeArgs.empty()) return "array";
            return "record";
        }
        default: return "prim";
    }
}

// ---- 每参数视图（B6：Param::type 可空）----
Value Evaluator::makeParamSpec(const Param& p) {
    Value ty;
    if (!p.type) {
        ty = makeTypeView("?", "unknown", 0);                  // B6
    } else {
        const std::string tn = typeNameOf(*p.type);            // 已知限制：丢 namespacePrefix（Y2）
        auto info = parseTypeInfo(tn);
        ty = makeTypeView(tn, kindNameOfInfo(*info), typeIndexIdOf(tn, modulePath_));
    }
    Value spec;
    spec.kind = Value::Kind::Record;
    spec.s = "\x1freflect.ParamSpec";
    spec.names = {"name", "type", "has_default"};
    spec.elems.push_back(Value::makeString(p.name));
    spec.elems.push_back(std::move(ty));
    spec.elems.push_back(Value::makeBool(p.defaultExpr != nullptr));
    return spec;
}

// ---- Target（public，N7）----
Value Evaluator::makeTargetView(const ct::MountRecord& rec) {
    Value params;
    params.kind = Value::Kind::List;
    if (auto* f = dynamic_cast<const FunDecl*>(rec.decl)) {
        for (const auto& p : f->params) params.elems.push_back(makeParamSpec(p));
    } else if (auto* m = dynamic_cast<const MethodDecl*>(rec.decl)) {
        for (const auto& p : m->params) params.elems.push_back(makeParamSpec(p));
    }
    // type/interface：params 为**空列表**（M11）
    params.type = typeOf(params);                              // F12：避免 type_of(List) 得 unknown

    Value t;
    t.kind = Value::Kind::Record;
    t.s = "\x1freflect.Target";
    t.names = {"name", "kind", "params"};
    t.elems.push_back(Value::makeString(targetNameOf(*rec.decl)));   // N11 兜底 ""
    t.elems.push_back(Value::makeString(declKindName(*rec.decl)));   // M3：复用 declKindName
    t.elems.push_back(std::move(params));
    return t;
}

// ---- Metadata / Config（数据源：MountRecord.fields；Config 摊平）----
Value Evaluator::makeConfig(const ct::MountRecord& rec) {
    Value cfg;
    cfg.kind = Value::Kind::Record;
    cfg.s = "\x1freflect.Config";
    for (const auto& f : rec.fields) {
        cfg.names.push_back(f.name);                           // 字段名
        cfg.elems.push_back(Value::makeString(literalText(f.value)));   // 原值文本
    }
    cfg.type = typeOf(cfg);                                    // F12
    return cfg;
}
Value Evaluator::makeMetadata(const ct::MountRecord& rec) {
    Value md;
    md.kind = Value::Kind::Record;
    md.s = "\x1freflect.Metadata";
    md.names = {"annotator", "config"};
    md.elems.push_back(Value::makeString(stripMeta(rec.meta->name)));   // N16：本身已是 "T"
    md.elems.push_back(makeConfig(rec));
    return md;
}

// ---- `\x1freflect` 分派：在 callMethodOn 的 existing 分支内追加（target/metadata）----
if (name == "target") {
    if (!currentMount_) fail(at, "'#reflect.target' is only available during mount evaluation");
    co_return makeTargetView(*currentMount_);
}
if (name == "metadata") {
    if (!currentMount_) fail(at, "'#reflect.metadata' is only available during mount evaluation");
    Value list;
    list.kind = Value::Kind::List;
    for (const auto& r : mountTable_->records())              // 含当前注解自身；表序（N12）
        if (r.decl == currentMount_->decl)
            list.elems.push_back(makeMetadata(r));
    list.type = typeOf(list);                                  // F12
    co_return list;
}

// ---- Config.get：`\x1freflect.Config` 分派（Y6：`\x1freflect.Type` 之后、isBuiltinMethod 之前）----
if (obj.s == "\x1freflect.Config") {
    if (name == "get") {
        if (args.size() != 1) fail(at, "'Config.get' expects 1 argument");
        Value key = co_await evalExpr(*args[0], env);
        if (key.kind != Value::Kind::String) fail(at, "'Config.get' expects a string");
        for (size_t i = 0; i < obj.names.size() && i < obj.elems.size(); ++i)
            if (obj.names[i] == key.s) co_return obj.elems[i];
        co_return Value::makeString("");
    }
    fail(at, "'reflect.Config' has no method '" + name + "'");
}

// ---- type_of：Record 分支改用统一映射（B1/F6/Y11）----
case Value::Kind::Record: name = reflectViewTypeName(v.s); kind = "record"; break;
```

### 3.3 `callMountPredicate`（N1/M2/F5）

```cpp
bool Evaluator::callMountPredicate(const FunDecl& f,
                                   const std::vector<std::string>& typeParams,
                                   const Value& target,
                                   const ASTNode& at) {
    Env env;                                                    // 谓词无自由变量（Y8）
    Value r = callFun(f, typeParams, {target}, {}, env).wait(); // task.h:76 同步驱动
    if (r.kind != Value::Kind::Bool)
        fail(at, "'by #" + f.name + "' predicate must return bool");   // 唯一 bool 校验
    return r.b;
}
```

## 4. `MountTable.h`

```cpp
struct ByResult {
    std::size_t itemIndex = 0;                  // where.items 下标
    std::vector<std::size_t> packPath;          // Pack 内路径（空 = 顶层界）
    std::string funName;                        // `#f` 名（无 `#`）
    bool passed = false;
    std::string error;                          // F5：非空 = 查找/签名/求值错误；空 ⇒ 看 passed
};

struct MountRecord {
    // …既有字段（decl/meta/at/modulePath/fields/order）…
    std::vector<ByResult> byResults;            // P5-5c：B 阶段末尾求值的结果
};

class MountTable {
public:
    void add(MountRecord r) { records_.push_back(std::move(r)); }
    const std::vector<MountRecord>& records() const { return records_; }
    std::vector<MountRecord>& recordsMutable() { return records_; }   // N4：两段式写回
private:
    std::vector<MountRecord> records_;
};
```

## 5. `EvalPass`：两段式求值

### 5.1 `EvalPass.h`

```cpp
private:
    void evaluateMountPredicates();                     // B 阶段末尾（B4）
    void evalByForItem(ct::MountRecord& rec, std::size_t itemIndex,
                       const WhereItem& item, std::vector<std::size_t>& path);
    void evalByForBound(ct::MountRecord& rec, std::size_t itemIndex,
                        const Bound& b, std::vector<std::size_t>& path);   // F2
    void evalOneBy(ct::MountRecord& rec, std::size_t itemIndex,
                   const std::vector<std::size_t>& path, const Bound& b);
```

### 5.2 `EvalPass.cpp`

```cpp
// collectMounts 末尾（① 收集完）追加：
evaluateMountPredicates();

void EvalPass::evaluateMountPredicates() {
    for (ct::MountRecord& rec : mountTable_->recordsMutable()) {          // N4
        if (rec.modulePath != modulePath_) continue;                      // N3：多文件同表
        if (!rec.meta || !rec.meta->mountWhere) continue;
        for (std::size_t i = 0; i < rec.meta->mountWhere->items.size(); ++i) {
            const WhereItem& item = rec.meta->mountWhere->items[i];
            if (!item.hasBound) continue;                                 // 只写目标 = 无界
            std::vector<std::size_t> path;
            evalByForItem(rec, i, item, path);
        }
    }
}

void EvalPass::evalByForItem(ct::MountRecord& rec, std::size_t itemIndex,
                             const WhereItem& item, std::vector<std::size_t>& path) {
    if (!ct::mountTargetMatches(*rec.decl, item.target)) return;          // B3：不匹配 ⇒ 跳过
    evalByForBound(rec, itemIndex, item.bound, path);
}

void EvalPass::evalByForBound(ct::MountRecord& rec, std::size_t itemIndex,
                              const Bound& b, std::vector<std::size_t>& path) {
    if (b.kind == Bound::Kind::By) {
        evalOneBy(rec, itemIndex, path, b);
    } else if (b.kind == Bound::Kind::Pack) {
        for (std::size_t k = 0; k < b.pack.size(); ++k) {                 // F2/N15：传 Bound 递归
            path.push_back(k);
            evalByForBound(rec, itemIndex, b.pack[k], path);
            path.pop_back();
        }
    }
    // Throws/Impl：Sema 负责，这里跳过
}

void EvalPass::evalOneBy(ct::MountRecord& rec, std::size_t itemIndex,
                         const std::vector<std::size_t>& path, const Bound& b) {
    const std::string& name = b.name;
    bool amb = false;
    const FunInfo* fi = index_.fun(name, modulePath_, &amb);              // F8：bool* 出参
    auto record = [&](bool passed, std::string err) {
        rec.byResults.push_back(ByResult{itemIndex, path, name, passed, std::move(err)});
    };
    if (amb)  { record(false, "ambiguous compile-time function '#" + name + "'"); return; }
    if (!fi)  { record(false, "undefined compile-time function '#" + name + "'"); return; }
    if (!fi->isComptime) { record(false, "'by #" + name + "' must reference a '#fun'"); return; }
    if (fi->decl->params.size() != 1) {
        record(false, "'by #" + name + "' predicate must take exactly 1 parameter");
        return;
    }
    Value target = evaluator_->makeTargetView(rec);                       // public（N7）
    Evaluator::CurrentMountGuard g(*evaluator_, &rec);                    // B7
    try {
        const bool passed = evaluator_->callMountPredicate(
            *fi->decl, fi->typeParams, target, *rec.at);                  // N1/N2
        record(passed, "");                                               // F5：false 时 error 为空
    } catch (const EvalFailure& e) {
        record(false, e.message);                                         // F1：字段是 message
    }
}
```

## 6. Sema 消费

### 6.1 `SemAnalyzer.h`

```cpp
// 现有 `namespace ct { class MetaRegistry; class MountTable; }` 块内追加（F3）：
struct MountRecord;

// 私有方法：
bool checkBound(const ct::MountRecord& rec, const Decl& decl, const Bound& b,
                const std::string& target, std::size_t itemIndex,
                std::vector<std::size_t>& packPath);
bool checkWhere(const ct::MountRecord& rec, const Decl& decl, const WhereClause& where);
const ct::ByResult* findByResult(const ct::MountRecord& rec, std::size_t itemIndex,
                                 const std::vector<std::size_t>& packPath,
                                 const std::string& funName) const;
std::string lastMountFail_;          // F7：最后一个失败项的原因
```

### 6.2 `MetaMountChecker.cpp`

```cpp
void SemAnalyzer::checkMetaMounts() {
    for (const auto& rec : metaMounts_->records()) {
        if (rec.modulePath != modulePath_) continue;
        if (!rec.meta) continue;
        if (rec.meta->mountWhere) {
            const ASTNode& at = rec.at ? *rec.at : *rec.decl;
            if (dynamic_cast<const InterfaceDecl*>(rec.decl)) {
                error(at, "annotating an interface is not supported in Phase 5 (recorded gap D18)");
                continue;
            }
            if (!checkWhere(rec, *rec.decl, *rec.meta->mountWhere)) {
                error(at, "metadata '" + rec.meta->name + "' cannot be mounted here"
                          + (lastMountFail_.empty() ? "" : ": " + lastMountFail_));   // B2：一条
                lastMountFail_.clear();
                continue;
            }
        }
        // …既有字段校验不变…
    }
}

bool SemAnalyzer::checkWhere(const ct::MountRecord& rec, const Decl& decl, const WhereClause& where) {
    lastMountFail_.clear();                                             // N8
    for (std::size_t i = 0; i < where.items.size(); ++i) {              // N10：下标循环
        const auto& item = where.items[i];
        if (!ct::mountTargets().contains(item.target)) {                // F10：共享白名单
            lastMountFail_ = "mount target '" + item.target
                           + "' is not supported in Phase 5 (generic targets deferred to a later phase)";
            return false;
        }
        if (!ct::mountTargetMatches(decl, item.target)) continue;
        if (!item.hasBound) return true;
        std::vector<std::size_t> path;
        if (checkBound(rec, decl, item.bound, item.target, i, path)) return true;
        // F7：失败原因由 checkBound 覆盖写（保留最后一个失败项）
    }
    return false;
}

bool SemAnalyzer::checkBound(const ct::MountRecord& rec, const Decl& decl, const Bound& b,
                             const std::string& target, std::size_t itemIndex,
                             std::vector<std::size_t>& packPath) {
    switch (b.kind) {
        case Bound::Kind::Throws:
            if (auto* f = dynamic_cast<const FunDecl*>(&decl))    return f->throws;
            if (auto* m = dynamic_cast<const MethodDecl*>(&decl)) return m->throws;
            error(decl, "'throws' bound is not defined for '" + target + "' targets");
            lastMountFail_ = "'throws' bound is not satisfied";         // F7
            return false;
        case Bound::Kind::Impl: {
            if (b.selfTarget) {
                if (target != "method") { error(decl, "'Self impl' is only valid for 'method'"); return false; }
                auto* m = dynamic_cast<const MethodDecl*>(&decl);
                const bool ok = m && implHas(m->receiverType, b.name);
                if (!ok) lastMountFail_ = "'Self impl " + b.name + "' is not satisfied";
                return ok;
            }
            if (target == "method") {
                auto* m = dynamic_cast<const MethodDecl*>(&decl);
                const bool ok = m && implHas(m->receiverType, b.name);
                if (!ok) lastMountFail_ = "'impl " + b.name + "' is not satisfied";
                return ok;
            }
            if (target == "type") {
                auto* t = dynamic_cast<const TypeDecl*>(&decl);
                const bool ok = t && implHas(t->name, b.name);
                if (!ok) lastMountFail_ = "'impl " + b.name + "' is not satisfied";
                return ok;
            }
            error(decl, "'impl' bound is not defined for '" + target + "' targets");
            return false;
        }
        case Bound::Kind::By: {
            const ct::ByResult* br = findByResult(rec, itemIndex, packPath, b.name);   // M5/N10
            if (!br) { lastMountFail_ = "'by #" + b.name + "' predicate has no evaluated result"; return false; }
            if (!br->error.empty()) { lastMountFail_ = br->error; return false; }      // 出错
            if (!br->passed)        { lastMountFail_ = "'by #" + b.name + "' predicate returned false"; return false; }
            return true;
        }
        case Bound::Kind::Pack:
            for (std::size_t k = 0; k < b.pack.size(); ++k) {               // N10：路径 push/pop
                packPath.push_back(k);
                const bool ok = checkBound(rec, decl, b.pack[k], target, itemIndex, packPath);
                packPath.pop_back();
                if (!ok) return false;                                      // Pack = AND
            }
            return true;
    }
    return false;
}
```

## 7. `MetaCollect.cpp` 收敛（N5）

```cpp
// 删除本地匿名 namespace 的 stripMeta / literalText，改为：
#include "CompileTime/Sentinel.h"
using ct::stripMeta;     // 本文件在 namespace Aura 内（F/N5）
using ct::literalText;
```

## 8. 测试（`test/compile_time/test_by_predicate.cpp` 新建）

| 用例 | 源码 | 期望 |
| :-: | :--- | :--- |
| X1 | `#fun small_params(t: #reflect.Target) -> bool { return t.params.len() <= 3 }` + `#type H #where { method : by #small_params } = { }` + `#H{}` + `fun (self P) m(a, b) {}` | 通过（B6：无标注参数） |
| X2 | 同 X1，4 参数方法 | `metadata 'H' cannot be mounted here: 'by #small_params' predicate returned false` |
| X3 | `#fun named(t: #reflect.Target) -> bool { return t.name == "P.m" }` | 挂 `P.m` 通过；`P.n` 失败（B5） |
| X4 | `#fun bad(t: #reflect.Target) -> int { return 1 }` | `… cannot be mounted here: 'by #bad' predicate must return bool`（F1） |
| X5 | `#fun has_int(t: #reflect.Target) -> bool { for p in t.params { if p.type.name() == "int" { return true } } return false }` + `m(a: int)` / `m2(b: string)`；另 `o(c: Optional<int>)` ⇒ `p.type.kind()=="optional"` | `m` 通过；`m2` 失败；Optional kind 正确（N18） |
| X6 | `#fun has_tag(...) { for m in #reflect.metadata() { if m.annotator == "Tag" && m.config.get("name") == "p" { return true } } return false }` + `#Tag{ name = "p" }` 挂 `m`；失败分支用**另一方法** `n` + `#Tag{ name = "q" }`（F11） | `m` 通过；`n` 失败 |
| X7 | `#fun is_target(...) { return #reflect.type_of(#reflect.target()).name() == "reflect.Target" }`；`#reflect.type_of(#reflect.type(#Player)).name() == "reflect.Type"`（F4） | 通过 |

## 9. 风险

| # | 风险 | 对策 |
| :-: | :--- | :--- |
| R1 | `#fun` 签名不校验（Sema 跳过） | 在 `evalOneBy` 显式校验参数数/`isComptime`/返回 bool |
| R2 | 谓词递归/深度 | 复用 `callFun` 的 `CallGuard`/`depth_`/`steps_` |
| R3 | `where`（泛型）现状 = 静默忽略 | 5c 不触碰；Phase 7 |
| R4 | `EvalFailure` vs 返回 false | `ByResult.error` 非空 = 出错；空 + `passed=false` = 返回 false |
| R5 | `metadata()` 可见 ≠ 已校验 | 文档写明（Sema 后跑） |
| R6 | 零成本 | 无 `by`/无 `import reflect` ⇒ 无产物变化 |
| R7 | `Param::type` 空 | `"?"`/`unknown`/0 |
| R8 | `parseTypeInfo("Optional<int>")` 误判 | `kindNameOfInfo` 的 Record fallback（N14） |
| R9 | 不可挂载声明 | `targetNameOf` 兜底 `""`；kind `"decl"` |
| R10 | `typeNameOf` 丢命名空间前缀 | 文档写明（`ParamSpec.type.name` 对 `mod.Point` 只余 `Point`） |

## 10. 实施步骤

| 步 | 内容 | 验收 |
| :--- | :--- | :--- |
| **5c-1** | `Sentinel.h` + `MountTarget.h` + `kindNameOfInfo` + `targetNameOf` + 宽集 Target/ParamSpec | 编译 + 1773 |
| **5c-2** | `currentMount_` + `CurrentMountGuard` + `target()`/`metadata()`/`Config.get` | 编译 + 1773 |
| **5c-3** | `MountTable.recordsMutable()` + `ByResult` + `evaluateMountPredicates`（两段式/模块过滤/target 过滤/签名校验） | 编译 + 1773 |
| **5c-4** | Sema：签名 + 下标循环 + Pack 路径 + By 分支 + `lastMountFail_` 拼接 | 编译 + 1773 |
| **5c-5** | 测试 X1–X7 | 全量绿（1773 + 7） |
| **5c-6** | 文档（READMEs/17 §17.6.6、progress） | 手册一致 |

// ============================================================
// feature-21 Phase 3 · S4：编译期表达式求值器 Evaluator（实现）
//
// 权威：change.md §4.6 / §4.6.1（逐条见 Evaluator.h 顶部注释）
// 简报：scripts/f21_p3_s4_brief.md
//
// 本批实现：以 §4.6「语句与流程」替换 S3 占位 evalBlock（10 类语句 + 5 类
// 「不支持」诊断 + 块/循环作用域 + Flow 传递），并补齐 S3 登记的 5 处缺口
// （泛型 Unknown 升级、内存计费、求值栈、方法实参单次求值、运行期变量判据）。
// ============================================================

#include "Evaluator.h"
#include "MetaRegistry.h"
#include "MountTable.h"
// feature-21 Phase 6（Part A）：`Aura{...}` 引述求值依赖的作用域感知替换器。
#include "QuoteSubstitute.h"
// feature-21 Phase 5c（§2.1/N5/F6）：哨兵前缀的统一处理（stripMeta / reflectViewTypeName）。
#include "CompileTime/Sentinel.h"
#include "TypeIndex.h"
#include "../Metadata/BuiltinModules.h"   // feature-24 批 7（D4）：builtin 伪模块路径判定
#include "../Metadata/CrossModuleContext.h"  // feature-24 批 8（A11，D2）：#mod 限定名解析 / typeId

// feature-21 Phase 4b §4.4：`declKindName`/`declQualifiedName` 要读四类声明
// 的完整定义（`MountTable.h` 只有 `Decl` 前置声明）⇒ 显式补 include。
#include "AST/Stmt.h"

#include <algorithm>
#include <filesystem>
#include <limits>

namespace Aura::ct {

// feature-21 Phase 5c（N5）：删本地 `stripMeta`，统一用 `CompileTime/Sentinel.h` 的版本。
using ct::stripMeta;

// ============================================================
// feature-21 Phase 4b §4.4：`#reflect.collect` 的 Entry 名字辅助
// （匿名 namespace，定义在 `callMethodOn` 之前；审查 🟡-7/11）
// ============================================================

namespace {

const char* declKindName(const Decl& d) {
    if (dynamic_cast<const FunDecl*>(&d))       return "fun";
    if (dynamic_cast<const MethodDecl*>(&d))    return "method";
    if (dynamic_cast<const TypeDecl*>(&d))      return "record";
    if (dynamic_cast<const InterfaceDecl*>(&d)) return "interface";
    return "decl";
}

std::string declQualifiedName(const Decl& d, const std::string& modulePath) {
    std::string base;
    if (auto* f = dynamic_cast<const FunDecl*>(&d))            base = f->name;
    else if (auto* m = dynamic_cast<const MethodDecl*>(&d))    base = m->name;
    else if (auto* t = dynamic_cast<const TypeDecl*>(&d))      base = t->name;
    else if (auto* i = dynamic_cast<const InterfaceDecl*>(&d)) base = i->name;
    if (base.empty()) return "";
    if (modulePath.empty()) return base;
    // 模块名用 stem（去扩展名），避免把绝对路径写进 Entry.name（审查 🟡-2 终审）
    std::filesystem::path p(modulePath);
    return p.stem().string() + "." + base;
}

// feature-21 Phase 5 §7.4（审查 🟡-4）：`reflect.Type` 视图与 `\x1fmeta.` 前缀剥除。
// 两者保持**自由函数**（只用 Value / std::string，不碰 Evaluator 成员——R8）。
// feature-21 Phase 5c（N5）：`stripMeta` 已上移到 `CompileTime/Sentinel.h`，此处只留 `makeTypeView`。
Value makeTypeView(const std::string& name, const std::string& kind, uint32_t id) {
    Value t;
    t.kind = Value::Kind::Record;
    t.s = "\x1freflect.Type";
    t.names = {"name", "kind", "id"};
    t.elems = {Value::makeString(name), Value::makeString(kind), Value::makeInt(id)};
    return t;
}

} // namespace

// ============================================================
// 生命周期与基础成员（§4.6 P3C-15）
// ============================================================

Evaluator::Evaluator(DiagnosticEngine& diag, const DeclIndex& index,
                     std::string modulePath, const EvalLimits& limits)
    : diag_(diag), index_(index), modulePath_(std::move(modulePath)), limits_(limits) {
    // feature-21 Phase 5 §5.2（建模甲）：内置绑定初始化——`#reflect` 单例。
    // 标记值必须与 4b 完全一致（`Kind::Record` + `"\x1freflect"`），
    // `callMethodOn` 的 `\x1freflect` 方法分派据此识别。
    Value reflect;
    reflect.kind = Value::Kind::Record;
    reflect.s = "\x1freflect";
    builtinBindings_.emplace("reflect", std::move(reflect));
}

void Evaluator::setRuntimeNames(std::set<std::string> names) {
    runtimeNames_ = std::move(names);
}

void Evaluator::step(const ASTNode& node) {
    if (++steps_ > limits_.maxSteps)
        fail(node, "compile-time step limit exceeded");
}

void Evaluator::pushFrame(const std::string& fn, const int line, const int col) {
    stack_.push_back(fn + " @ " + std::to_string(line) + ":" + std::to_string(col));
}

void Evaluator::popFrame() {
    if (!stack_.empty()) stack_.pop_back();
}

// ---- S4：内存上限计费（change.md :721/:796/:798 只留字段，无计费点） ----

std::size_t Evaluator::valueBytes(const Value& v) {
    switch (v.kind) {
        case Value::Kind::String:
            return v.s.size();
        case Value::Kind::Enum:
            return v.s.size() + v.variant.size();
        case Value::Kind::List:
        case Value::Kind::Record:
        case Value::Kind::Optional:
        case Value::Kind::Union: {
            // 容器本身（elems/names 数组）+ 递归 payload。嵌套容器会被重复
            // 计费，这是刻意的保守上界。
            std::size_t n = sizeof(Value) * v.elems.size();
            for (const auto& name : v.names) n += name.size();
            for (const auto& e : v.elems) n += valueBytes(e);
            return n;
        }
        default:
            return 0;
    }
}

void Evaluator::chargeMemory(std::size_t bytes, const ASTNode& node) {
    if (bytes > limits_.maxMemoryBytes ||
        memory_ > limits_.maxMemoryBytes - bytes)
        fail(node, "compile-time memory limit exceeded");
    memory_ += bytes;
}

// 内建方法白名单（§4.6.1：`len` / `slice` / `append`）。
// 用途：先判名字、再求值实参，避免用户方法走到 `callBuiltinMethod` 里
// 被求值一遍后返回 nullopt、由 `evalMethod` 再求值一遍（S3 四-2-3）。
bool Evaluator::isBuiltinMethod(const std::string& name) {
    return name == "len" || name == "slice" || name == "append";
}

// ============================================================
// 类型推断（§4.4）
// ============================================================

std::shared_ptr<TypeInfo> Evaluator::typeOf(const Value& v) {
    auto t = std::make_shared<TypeInfo>();
    switch (v.kind) {
        case Value::Kind::Int:    t->kind = TypeInfo::Kind::Int; break;
        case Value::Kind::Float:  t->kind = TypeInfo::Kind::Float; break;
        case Value::Kind::Bool:   t->kind = TypeInfo::Kind::Bool; break;
        case Value::Kind::String: t->kind = TypeInfo::Kind::String; break;
        case Value::Kind::None:   t->kind = TypeInfo::Kind::None; break;
        case Value::Kind::Record:
            t->kind = TypeInfo::Kind::Record;
            t->name = v.s;
            t->typeArgs = v.type ? v.type->typeArgs : std::vector<std::string>{};
            break;
        case Value::Kind::Enum:
            t->kind = TypeInfo::Kind::Enum;
            t->name = v.s;
            break;
        case Value::Kind::List: {
            t->kind = TypeInfo::Kind::List;
            std::shared_ptr<TypeInfo> elem;
            for (const auto& e : v.elems) {
                auto et = typeOf(e);
                if (!elem) { elem = et; continue; }
                if (!sameType(elem, et)) return t; // 元素不一致 ⇒ 保持 Unknown 元素
            }
            t->params.push_back(elem ? elem : std::make_shared<TypeInfo>());
            break;
        }
        case Value::Kind::Optional:
            t->kind = TypeInfo::Kind::Optional;
            t->params.push_back(
                v.hasValue && !v.elems.empty() ? typeOf(v.elems.front()) : std::make_shared<TypeInfo>());
            break;
        case Value::Kind::Union:
            t->kind = TypeInfo::Kind::Union;
            t->name = v.s;
            if (!v.elems.empty()) t->params.push_back(typeOf(v.elems.front()));
            break;
    }
    return t;
}

// ============================================================
// 表达式分派（§4.6）
// ============================================================

Task<Value> Evaluator::evalExpr(const ASTNode& expr, Env& env) {
    step(expr);
    if (auto* e = dynamic_cast<const IntLiteral*>(&expr)) {
        // FC4-3（N-19）：编译期整数与运行期一致 = int32。整数字面量单独求值时做范围检查；
        //   `-2147483648` 由 evalUnary 负号处特判（先于 operand 求值）放行。
        constexpr int64_t kMin = static_cast<int64_t>(std::numeric_limits<int32_t>::min());
        constexpr int64_t kMax = static_cast<int64_t>(std::numeric_limits<int32_t>::max());
        if (e->value < kMin || e->value > kMax)
            fail(expr, "integer literal out of range for 'int' (integer overflow)");
        co_return Value::makeInt(e->value);
    }
    if (auto* e = dynamic_cast<const FloatLiteral*>(&expr))  co_return Value::makeFloat(e->value);
    if (auto* e = dynamic_cast<const BoolLiteral*>(&expr))   co_return Value::makeBool(e->value);
    if (auto* e = dynamic_cast<const StringLiteral*>(&expr)) co_return Value::makeString(e->value);
    if (dynamic_cast<const NoneLiteral*>(&expr))             co_return Value::makeNone();

    if (auto* e = dynamic_cast<const Identifier*>(&expr)) {
        Value v;
        if (env.lookup(e->name, v)) co_return v;
        if (runtimeNames_.contains(e->name))
            fail(expr, "cannot access runtime variable '" + e->name + "' in compile-time block");
        fail(expr, "undefined name '" + e->name + "'");
    }
    if (auto* e = dynamic_cast<const BinaryExpr*>(&expr))       co_return co_await evalBinary(*e, env);
    if (auto* e = dynamic_cast<const UnaryExpr*>(&expr))        co_return co_await evalUnary(*e, env);
    if (auto* e = dynamic_cast<const ConditionalExpr*>(&expr)) {
        Value c = co_await evalExpr(*e->cond, env);
        if (c.kind != Value::Kind::Bool) fail(expr, "condition must be bool");
        co_return co_await evalExpr(*(c.b ? e->thenBranch : e->elseBranch), env);
    }
    if (auto* e = dynamic_cast<const ListExpr*>(&expr))         co_return co_await evalList(*e, env);
    if (auto* e = dynamic_cast<const RecordExpr*>(&expr))       co_return co_await evalRecord(*e, env);
    if (auto* e = dynamic_cast<const MemberAccessExpr*>(&expr)) co_return co_await evalMember(*e, env);
    if (auto* e = dynamic_cast<const MetaMemberExpr*>(&expr))   co_return co_await evalMetaMember(*e, env);
    if (auto* e = dynamic_cast<const IndexExpr*>(&expr))        co_return co_await evalIndex(*e, env);
    // S5（S4 报红 §5-1）：`change.md` §4.6 的分派链缺 AssignExpr，
    // 编译期块因此无法做 `x = x + 1` 累加。此处补分派。
    if (auto* e = dynamic_cast<const AssignExpr*>(&expr))       co_return co_await evalAssign(*e, env);
    if (auto* e = dynamic_cast<const CallExpr*>(&expr))         co_return co_await evalCall(*e, env, false);
    if (auto* e = dynamic_cast<const MethodCallExpr*>(&expr))   co_return co_await evalMethod(*e, env);
    if (auto* e = dynamic_cast<const MetaCallExpr*>(&expr))     co_return co_await evalMetaCall(*e, env);

    // feature-21 Phase 4a §4.2：编译期构造（`#X{...}`）——必须插在下面的「不支持」
    // 失败清单之前（清单里也含 MetaConstructExpr）。
    if (auto* mc = dynamic_cast<const MetaConstructExpr*>(&expr))
        co_return co_await evalMetaConstruct(*mc, env);

    // feature-21 Phase 4b §4.2 / Phase 5 §5.2：预定义单例 `#reflect` ——查内置绑定表
    // （构造时注入）。同样必须在「不支持」失败清单（含 MetaValueRefExpr）之前；
    // 非内建裸名落到下方清单照旧报错。
    if (auto* r = dynamic_cast<const MetaValueRefExpr*>(&expr)) {
        if (auto it = builtinBindings_.find(r->name); it != builtinBindings_.end()) co_return it->second;
    }

    if (auto* e = dynamic_cast<const EvalExpr*>(&expr))         co_return co_await evalExpr(*e->expr, env);
    if (auto* e = dynamic_cast<const EvalBlockExpr*>(&expr)) {
        auto [flow, value] = co_await evalBlock(*e->block, env);
        if (flow == Flow::Break || flow == Flow::Continue)
            fail(expr, "break/continue outside loop in compile-time block");
        if (flow != Flow::Return)
            fail(expr, "compile-time block must return a value");
        co_return value;
    }
    // feature-21 Phase 6（S-A）：`Aura{...}` 引述真正求值成 Code 值。
    // target 名取自**当前帧**（M2）：普通 #fun 为空串，注解器帧为其 target 形参名。
    if (auto* q = dynamic_cast<const QuoteExpr*>(&expr))
        co_return co_await evalQuote(*q, env, frameTargetParam_);
    if (dynamic_cast<const MetaConstructExpr*>(&expr) ||
        dynamic_cast<const MetaValueRefExpr*>(&expr) ||
        dynamic_cast<const FunExpr*>(&expr))
        fail(expr, "expression is not supported in Phase 3 compile-time evaluation");
    fail(expr, "unsupported compile-time expression");
}

// ============================================================
// feature-21 Phase 4a §4.3：编译期构造 `#X{ field = value, ... }`
// ============================================================

Task<Value> Evaluator::evalMetaConstruct(const MetaConstructExpr& e, Env& env) {
    const MetaTypeInfo* info = nullptr;
    if (!e.qualifier.empty()) {
        // feature-24 批 8（A11，D2）：`#base.T{...}` 限定 #type 构造。
        //   base 必须是当前模块直接 import 的用户模块别名/moduleName；目标必须是该模块
        //   导出（public）的 `#type`；缺失/不可构造一律明确报错（不静默退回）。
        if (e.qualifier.size() != 1)
            fail(e, "nested qualified compile-time types are not supported");
        const std::string& base = e.qualifier.front();
        const std::string spelled = meta::SymbolSpeller::diagnostic(base, e.typeName);
        if (!metaRegistry_)
            fail(e, "compile-time type '" + spelled + "' requires metadata registration");
        const meta::CrossModuleContext* ctx = index_.context();
        const auto path = ctx ? ctx->importedUserModulePath(modulePath_, base) : std::nullopt;
        if (!path) fail(e, "module '" + base + "' is not imported");
        const meta::SymbolKey key{*path, e.typeName};
        info = metaRegistry_->findByKey(key);
        if (!info || !ctx->visible(modulePath_, key, true)) {
            // 目标只是运行期 type/interface（非 #type）⇒ 明确报「不可构造」而非「缺失」。
            const ct::TypeEntry* te = typeIndex_ ? typeIndex_->findByKey(key) : nullptr;
            if (te) fail(e, "'" + spelled + "' is not a compile-time constructible type");
            fail(e, "module '" + base + "' has no exported compile-time type '" + spelled + "'");
        }
    } else {
        if (!metaRegistry_)
            fail(e, "compile-time type '" + e.typeName + "' requires metadata registration");
        bool amb = false;
        info = metaRegistry_->find(e.typeName, modulePath_, &amb);
        if (amb) fail(e, "ambiguous compile-time type '" + e.typeName + "'");
        if (!info) fail(e, "undefined compile-time type '" + e.typeName + "'");
    }

    Value v;
    v.kind = Value::Kind::Record;
    v.s = "\x1fmeta." + info->decl->name;          // 标记（回写守卫识别）
    std::set<std::string> seen;
    for (const auto& [name, value] : e.fields) {
        if (!value) continue;
        if (!seen.insert(name).second)
            fail(e, "duplicate field '" + name + "'");   // 审查 🟡-7 v3
        v.names.push_back(name);
        v.elems.push_back(co_await evalExpr(*value, env));
    }
    for (const auto& fld : info->decl->fields) {
        if (std::ranges::find(v.names, fld.name) != v.names.end()) continue;
        if (!fld.defaultExpr) fail(e, "missing field '" + fld.name + "'");
        v.names.push_back(fld.name);
        v.elems.push_back(co_await evalExpr(*fld.defaultExpr, env));
    }
    for (const auto& [name, value] : e.fields) {
        bool known = false;
        for (const auto& fld : info->decl->fields)
            if (fld.name == name) { known = true; break; }
        if (!known) fail(e, "unknown field '" + name + "'");
    }
    // 值层类型粗校验（精确校验在 Sema；独立值也覆盖——审查 🟡-4）
    for (size_t i = 0; i < v.names.size() && i < v.elems.size(); ++i) {
        const Param* decl = nullptr;
        for (const auto& fld : info->decl->fields)
            if (fld.name == v.names[i]) { decl = &fld; break; }
        if (decl && decl->type && !valueMatchesTypeExpr(v.elems[i], *decl->type))
            fail(e, "field '" + v.names[i] + "' type mismatch");
    }
    co_return v;
}

// 值层粗匹配（TypeExpr → 名字；复杂类型放行，交给 Sema）
bool Evaluator::valueMatchesTypeExpr(const Value& v, const TypeExpr& t) const {
    const std::string name = typeNameOf(t);
    auto is = [&](const char* n) { return name == n; };
    if (is("int"))    return v.kind == Value::Kind::Int;                       // 严格（审查 🟡-1 v2）
    if (is("float"))  return v.kind == Value::Kind::Float || v.kind == Value::Kind::Int;  // R-14 提升
    if (is("bool"))   return v.kind == Value::Kind::Bool;
    if (is("string")) return v.kind == Value::Kind::String;
    if (is("None"))   return v.kind == Value::Kind::None;   // 审查 🟡-3 v3
    if (!name.empty() && name[0] == '#') return true;   // 编译期类型值：放行（A-11 延后）
    if (v.kind == Value::Kind::Record) return true;     // record：Sema 精确校验
    return true;                                        // 其它（list/Optional/泛型）：Sema
}

// ============================================================
// feature-21 Phase 5c §3.2：`#reflect.Target` / `#reflect.ParamSpec` 视图
// （5c-1 落地视图构造器本身；谓词的 `currentMount_` 接线在 5c-2）
// ============================================================

// B5/N11：`Target.name` 的**专用** helper（不复用 `declQualifiedName`：它带模块前缀且 method 丢 receiver）。
std::string Evaluator::targetNameOf(const Decl& d) {
    if (auto* f = dynamic_cast<const FunDecl*>(&d))            return f->name;
    if (auto* m = dynamic_cast<const MethodDecl*>(&d))         return m->receiverType + "." + m->name;
    if (auto* t = dynamic_cast<const TypeDecl*>(&d))           return t->name;
    if (auto* i = dynamic_cast<const InterfaceDecl*>(&d))      return i->name;
    return "";                                                 // 不可挂载声明（N11）
}

// Y4/N14：TypeInfo → kind 串（**新建**；4b 的 switch 是 Value::Kind，不可复用）。
// 枚举以 `Value.h` 实际的 `TypeInfo::Kind`
// {Unknown, Int, Float, Bool, String, None, List, Record, Enum, Optional, Union} 为准，
// 各值映射与 `evalReflectTypeOf` 的 kind 串同口径（同一值不该有两种 kind 名）。
std::string Evaluator::kindNameOfInfo(const TypeInfo& t) {
    using K = TypeInfo::Kind;
    switch (t.kind) {
        case K::Int:
        case K::Float:
        case K::Bool:
        case K::None:     return "prim";
        case K::String:   return "string";
        case K::List:     return "array";
        case K::Optional: return "optional";
        case K::Union:    return "union";
        case K::Enum:     return "enum";                       // D1：enum 的 kind 值域
        case K::Record: {
            // N14：parseTypeInfo("Optional<int>") 会落成 Record "Optional" ⇒ 仅此误判做 fallback
            if (t.name == "Optional" && !t.typeArgs.empty()) return "optional";
            if (t.name == "Array"    && !t.typeArgs.empty()) return "array";
            return "record";
        }
        case K::Unknown:  return "unknown";                    // B6 的 "?" 直接走 makeTypeView
    }
    return "prim";                                             // 兜底（枚举未来扩展）
}

// 每参数视图（B6：Param::type 可空）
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

// Target（public，N7）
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

// feature-21 Phase 7：Sema 侧 `by #f` 的 `#reflect.Type` 视图构造（转发匿名 namespace 的
// `makeTypeView`，字段名/kind/id 语义与 `#reflect.type(#T)` 完全一致）。
Value Evaluator::makeReflectTypeView(const std::string& name, const std::string& kind,
                                     const std::uint32_t id) {
    return makeTypeView(name, kind, id);
}

// feature-21 Phase 5c（§3.3/N1/M2/F5）：`by #f` 谓词的调用包装。
// 谓词无自由变量（Y8）⇒ 每次一个全新的空 Env；`callFun` 返回协程，
// 由 `task.h::wait()` 同步驱动（GCC 对称转移不 tail-call，故不能用 co_await 递归驱动）。
// 唯一 bool 校验点：返回值非 bool ⇒ fail；`false` 本身不是错误（F5）。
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

// feature-21 Phase 6（N2）：注解器调用 + 返回 Code 校验（D7）。
// 与 `callMountPredicate` 同口径：注解器无自由变量 ⇒ 每次一个全新的空 Env；
// `targetParam` 随 `callFun` 的帧守卫进栈（M2），供注解器体内的 `Aura{}` 识别 target。
Value Evaluator::callAnnotator(const FunDecl& f, const std::vector<std::string>& typeParams,
                               std::vector<Value> args, const std::string& targetParam,
                               const ASTNode& at) {
    Env env;                                              // 注解器无自由变量（与谓词同口径）
    Value v = callFun(f, typeParams, std::move(args), {}, env, targetParam).wait();   // M2：随帧携带
    if (!(v.kind == Value::Kind::Record && v.s == kCodePrefix))
        fail(at, "annotator '" + f.name + "' must return 'Code'");   // D7
    return v;
}

// Metadata / Config（§3.3；数据源：MountRecord.fields；Config 摊平）
Value Evaluator::makeConfig(const ct::MountRecord& rec) {
    Value cfg;
    cfg.kind = Value::Kind::Record;
    cfg.s = "\x1freflect.Config";
    for (const auto& [str, value] : rec.fields) {
        cfg.names.push_back(str);                           // 字段名
        cfg.elems.push_back(Value::makeString(ct::literalText(value)));   // 原值文本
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

// feature-21 P8（2.11 / F32）：`#reflect.Type` 的 fields()/methods()/params()
// 数据源 = TypeIndex 的声明骨架（**不是**运行期 kTypeTable）：
//   fields  → TypeDecl::type 是 RecordType ⇒ 每字段 `\x1freflect.Field{name,type}`
//   methods → DeclIndex::methodsOf（同模块含私有 + 跨模块 pub，声明序）⇒ `\x1freflect.Symbol{name}`
//   params  → Type 视图本身没有符号形参 ⇒ 空列表（与 Target 的 type/interface 空 params 同口径）
Task<Value> Evaluator::typeViewMembers(const Value& obj, const std::string& name, const ASTNode& at) {
    (void)at;
    Value list;
    list.kind = Value::Kind::List;
    std::string tn;
    for (size_t i = 0; i < obj.names.size() && i < obj.elems.size(); ++i)
        if (obj.names[i] == "name" && obj.elems[i].kind == Value::Kind::String) tn = obj.elems[i].s;
    bool amb = false;
    const ct::TypeEntry* te =
        (typeIndex_ && !tn.empty()) ? typeIndex_->find(tn, modulePath_, &amb) : nullptr;
    if (!te || amb) co_return list;
    if (name == "fields") {
        auto* td = dynamic_cast<const TypeDecl*>(te->decl);
        if (auto* rt = td ? dynamic_cast<const RecordType*>(td->type.get()) : nullptr) {
            for (const auto& [str, type] : rt->fields) {
                Value fv;
                fv.kind = Value::Kind::Record;
                fv.s = "\x1freflect.Field";
                fv.names = {"name", "type"};
                const std::string tyn = type ? typeNameOf(*type) : std::string("?");
                auto info = parseTypeInfo(tyn);
                fv.elems.push_back(Value::makeString(str));
                fv.elems.push_back(makeTypeView(tyn, kindNameOfInfo(*info),
                                                typeIndexIdOf(tyn, modulePath_)));
                list.elems.push_back(std::move(fv));
            }
        }
        co_return list;
    }
    if (name == "methods") {
        for (const ct::MethodInfo* mi : index_.methodsOf(tn, modulePath_)) {
            if (!mi || !mi->decl) continue;
            Value mv;
            mv.kind = Value::Kind::Record;
            mv.s = "\x1freflect.Symbol";
            mv.names = {"name"};
            mv.elems.push_back(Value::makeString(mi->decl->name));
            list.elems.push_back(std::move(mv));
        }
        co_return list;
    }
    co_return list;
}

// ============================================================
// feature-21 Phase 4b §4.5：`#reflect.type_of` / `#reflect.type_equal`
// ============================================================

// 推导表（change.md §7.2）：int/float/bool/None → prim；string → string；
// record（含 `\x1fmeta.` 前缀剥除）/ enum → record；List/Optional/Union 按 params 推。
Task<Value> Evaluator::evalReflectTypeOf(const Value& v, const ASTNode& at) {
    (void)at;   // §7.2 的 10 个 Kind 已全覆盖，不再需要 fail（保留形参以免改调用点）
    std::string name = "unknown", kind = "prim";
    switch (v.kind) {
        case Value::Kind::Int:    name = "int";    kind = "prim";   break;
        case Value::Kind::Float:  name = "float";  kind = "prim";   break;
        case Value::Kind::Bool:   name = "bool";   kind = "prim";   break;
        case Value::Kind::String: name = "string"; kind = "string"; break;
        case Value::Kind::None:   name = "None";   kind = "prim";   break;   // 保持 4b
        case Value::Kind::List:   name = "Array<" + elemTypeName(v) + ">"; kind = "array"; break;
        case Value::Kind::Optional: name = "Optional<" + elemTypeName(v) + ">"; kind = "optional"; break;
        case Value::Kind::Union:  name = v.s; kind = "union"; break;   // 联合名取 v.s（审查 🟡-9）
        // feature-21 Phase 5c（B1/F6/Y11）：Record 名统一走哨兵映射——
        //   `\x1freflect.Target` → "reflect.Target"（F4 的 name 映射），`\x1fmeta.<T>` → "<T>"。
        case Value::Kind::Record:
            // feature-21 Phase 6（M10）：Code 值对外是 name="Code" / kind="code"。
            if (v.s == kCodePrefix) { name = "Code"; kind = "code"; break; }
            name = reflectViewTypeName(v.s); kind = "record"; break;
        case Value::Kind::Enum:   name = v.s; kind = "enum";   break;
    }
    co_return makeTypeView(name, kind, typeIndexIdOf(name, modulePath_));
}

// type_equal（§7.3）：同表条目 ⇒ 按条目 id；未知 id（0）退回 name 比较（审查 🟡-2 兜底）。
bool Evaluator::evalReflectTypeEqual(const Value& a, const Value& b, const ASTNode& at) {
    auto isView = [](const Value& v) { return v.kind == Value::Kind::Record && v.s == "\x1freflect.Type"; };
    if (!isView(a) || !isView(b)) fail(at, "'#reflect.type_equal' expects reflect.Type arguments");
    auto idOf = [](const Value& v) -> int64_t {
        for (size_t i = 0; i < v.names.size(); ++i)
            if (v.names[i] == "id" && i < v.elems.size()) return v.elems[i].i;
        return 0;
    };
    const int64_t ib = idOf(b);
    if (const int64_t ia = idOf(a); ia > 0 && ib > 0) return ia == ib;          // 条目 id（第 13 条 B）
    auto nameOf = [](const Value& v) -> std::string {
        for (size_t i = 0; i < v.names.size() && i < v.elems.size(); ++i)
            if (v.names[i] == "name") return v.elems[i].s;
        return "";
    };
    return nameOf(a) == nameOf(b);   // 未知 id 兜底（审查 🟡-2）
}

// ============================================================
// 7 个表达式实现（§4.6）
// ============================================================

Task<Value> Evaluator::evalList(const ListExpr& e, Env& env) {
    Value v;
    v.kind = Value::Kind::List;
    v.ident = newIdentity();   // bug-121：每个新 list 值一个身份
    for (const auto& el : e.elements) v.elems.push_back(co_await evalExpr(*el, env));
    v.type = typeOf(v);
    chargeMemory(valueBytes(v), e);
    co_return v;
}

Task<Value> Evaluator::evalRecord(const RecordExpr& e, Env& env) {
    Value v;
    v.kind = Value::Kind::Record;
    v.s = e.typeName;
    if (const auto* ti = env.lookupType(v.s)) v.s = typeNameOfInfo(**ti);
    for (const auto& [str, value] : e.fields) {
        if (!value) continue;
        v.names.push_back(str);
        v.elems.push_back(co_await evalExpr(*value, env));
    }
    v.type = typeOf(v);
    chargeMemory(valueBytes(v), e);
    for (const auto& t : e.typeArgs) {
        if (!t) continue;
        std::string arg = typeNameOf(*t);
        if (const auto* ti = env.lookupType(arg)) arg = typeNameOfInfo(**ti);
        v.type->typeArgs.push_back(arg);
    }
    co_return v;
}

Task<Value> Evaluator::evalMember(const MemberAccessExpr& e, Env& env) {
    // enum 变体：`Color.Red`（对象不是 env 里的值）
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        if (Value dummy; !env.lookup(id->name, dummy)) {
            // S4（S3 四-2-4）：裸标识符落 enum 判据前先看运行期变量表，
            // 否则模块级 `let`/参数名会被静默当成 `Enum` 值返回。
            if (runtimeNames_.contains(id->name))
                fail(e, "cannot access runtime variable '" + id->name +
                            "' in compile-time block");
            Value v;
            v.kind = Value::Kind::Enum;
            v.s = id->name;
            v.variant = e.member;
            v.type = typeOf(v);
            co_return v;
        }
    }
    Value obj = co_await evalExpr(*e.object, env);
    if (obj.kind != Value::Kind::Record) {
        // 批 F（F8 / BUG-C）：`let ms = #reflect.metadata(); ms.config` —— 与
        //   `#reflect.metadata().config` 同源误用：metadata() 返回的是列表 [Metadata]，
        //   需先取元素（`ms[i].config` / `for m in ms`）。旧文案只说「需要 record」。
        if (obj.kind == Value::Kind::List)
            fail(e, "field access requires a record value, but this value is a list; "
                    "take an element first (e.g. '[0]')");
        fail(e, "field access requires a record value");
    }
    for (size_t k = 0; k < obj.names.size(); ++k)
        if (obj.names[k] == e.member) co_return obj.elems[k];
    fail(e, "record '" + obj.s + "' has no field '" + e.member + "'");
}

Task<Value> Evaluator::evalMetaMember(const MetaMemberExpr& e, Env& env) {
    if (auto* id = dynamic_cast<const Identifier*>(e.base.get()))
        if (id->name == "reflect")
            fail(e, "'#reflect' is not supported in Phase 3 (Phase 5)");
    Value obj = co_await evalExpr(*e.base, env);
    if (obj.kind != Value::Kind::Record) {
        // 批 F（F8 / BUG-C）：`#reflect.metadata()` 返回**列表** [Metadata]（含当前注解
        //   自身；见 README §17.6.6），直接 `.config`/`.annotator` 是最常见误用。
        //   旧文案 `'#' member access requires a compile-time record` 会让人以为元数据
        //   不是 record，实际只需先取元素（`#reflect.metadata()[0]` / 先绑变量再 ms[i] /
        //   `for m in ...`）。定向识别 `#reflect.metadata()` 这个 AST 形态再给专属文案。
        if (obj.kind == Value::Kind::List) {
            auto isMetadataCall = [](const ASTNode* n) -> bool {
                auto* mc = dynamic_cast<const MetaCallExpr*>(n);
                if (!mc) return false;
                auto* mm = dynamic_cast<const MetaMemberExpr*>(mc->callee.get());
                if (!mm) return false;
                auto* ref = dynamic_cast<const MetaValueRefExpr*>(mm->base.get());
                return ref && ref->name == "reflect" && mm->member == "metadata";
            };
            if (isMetadataCall(e.base.get())) {
                fail(e, "'#reflect.metadata()' returns a list [Metadata]; take an element "
                        "first (e.g. bind it and index 'ms[0].config', or iterate with "
                        "'for m in ...')");
            }
            fail(e, "'#' member access requires a compile-time record, but this value is a "
                    "list; take an element first (e.g. '[0]')");
        }
        fail(e, "'#' member access requires a compile-time record");
    }
    for (size_t k = 0; k < obj.names.size(); ++k)
        if (obj.names[k] == e.member) co_return obj.elems[k];
    fail(e, "record '" + obj.s + "' has no field '" + e.member + "'");
}

Task<Value> Evaluator::evalIndex(const IndexExpr& e, Env& env) {
    Value obj = co_await evalExpr(*e.object, env);
    Value idx = co_await evalExpr(*e.index, env);
    if (idx.kind != Value::Kind::Int) fail(e, "index must be int");
    if (idx.i < 0) fail(e, "index must be non-negative");
    auto i = static_cast<size_t>(idx.i);
    if (obj.kind == Value::Kind::List) {
        if (i >= obj.elems.size()) fail(e, "list index out of range");
        co_return obj.elems[i];
    }
    if (obj.kind == Value::Kind::String) {
        if (i >= obj.s.size()) fail(e, "string index out of range");
        Value out = Value::makeString(obj.s.substr(i, 1));
        chargeMemory(valueBytes(out), e);
        co_return out;
    }
    fail(e, "indexing requires a list or string");
}

// S5（S4 报红 §5-1）：编译期赋值。§4.6 的分派链没有 AssignExpr，故此处按
// AST 真实字段（`{target, value}`）补最小实现：
//   - Identifier 目标（沿 Env 链找可写绑定）；
//   - IndexExpr 目标（仅 `标识符[下标]`，List）；
//   - MemberAccessExpr 目标（仅 `标识符.字段`，Record）。
// 赋值表达式的值 = 右值（与运行期语义一致），可作语句直接丢弃。
Task<Value> Evaluator::evalAssign(const AssignExpr& e, Env& env) {
    if (!e.target || !e.value)
        fail(e, "malformed assignment in compile-time block");
    Value rhs = co_await evalExpr(*e.value, env);

    auto bindOf = [&](const std::string& name) -> Value* {
        if (Value* slot = env.lookupMutable(name)) return slot;
        if (runtimeNames_.contains(name))
            fail(e, "cannot assign to runtime variable '" + name + "' in compile-time block");
        fail(e, "assignment to undefined variable '" + name + "'");
    };

    if (auto* id = dynamic_cast<Identifier*>(e.target.get())) {
        *bindOf(id->name) = rhs;
        co_return rhs;
    }
    if (auto* ix = dynamic_cast<IndexExpr*>(e.target.get())) {
        auto* base = dynamic_cast<Identifier*>(ix->object.get());
        if (!base) fail(e, "unsupported assignment target in compile-time block");
        Value* slot = bindOf(base->name);
        if (slot->kind != Value::Kind::List)
            fail(e, "indexed assignment requires a compile-time list");
        Value idx = co_await evalExpr(*ix->index, env);
        if (idx.kind != Value::Kind::Int) fail(e, "index must be int");
        if (idx.i < 0) fail(e, "index must be non-negative");
        auto i = static_cast<std::size_t>(idx.i);
        if (i >= slot->elems.size()) fail(e, "list index out of range");
        slot->elems[i] = std::move(rhs);
        slot->type = typeOf(*slot);
        co_return slot->elems[i];
    }
    if (auto* ma = dynamic_cast<MemberAccessExpr*>(e.target.get())) {
        auto* base = dynamic_cast<Identifier*>(ma->object.get());
        if (!base) fail(e, "unsupported assignment target in compile-time block");
        Value* slot = bindOf(base->name);
        if (slot->kind != Value::Kind::Record)
            fail(e, "field assignment requires a compile-time record");
        for (std::size_t k = 0; k < slot->names.size() && k < slot->elems.size(); ++k) {
            if (slot->names[k] != ma->member) continue;
            slot->elems[k] = std::move(rhs);
            slot->type = typeOf(*slot);
            co_return slot->elems[k];
        }
        fail(e, "record '" + slot->s + "' has no field '" + ma->member + "'");
    }
    fail(e, "unsupported assignment target in compile-time block");
}

Task<Value> Evaluator::evalUnary(const UnaryExpr& e, Env& env) {
    constexpr int64_t kMin = static_cast<int64_t>(std::numeric_limits<int32_t>::min());
    constexpr int64_t kMax = static_cast<int64_t>(std::numeric_limits<int32_t>::max());
    // FC4-3（N-19）：`-2147483648` = INT32_MIN 合法；operand 字面量 2147483648 单独求值
    //   会超 int32，但一元负号后恰在范围内 ⇒ 在求值 operand 前特判放行。
    if (e.op == "-") {
        if (auto* lit = dynamic_cast<const IntLiteral*>(e.operand.get());
            lit && lit->value == kMax + 1) {
            co_return Value::makeInt(kMin);
        }
    }
    const Value v = co_await evalExpr(*e.operand, env);
    if (e.op == "-") {
        if (v.kind == Value::Kind::Int) {
            if (v.i == kMin) fail(e, "integer overflow");
            co_return Value::makeInt(-v.i);
        }
        if (v.kind == Value::Kind::Float) co_return Value::makeFloat(-v.f);
        fail(e, "unary '-' expects a number");
    }
    if (e.op == "not") {
        if (v.kind != Value::Kind::Bool) fail(e, "'not' expects bool");
        co_return Value::makeBool(!v.b);
    }
    fail(e, "unsupported unary operator '" + e.op + "'");
}

Task<Value> Evaluator::evalBinary(const BinaryExpr& e, Env& env) {
    Value l = co_await evalExpr(*e.left, env);
    if (e.op == "and") {
        if (l.kind != Value::Kind::Bool) fail(e, "'and' expects bool");
        if (!l.b) co_return Value::makeBool(false);
        Value r = co_await evalExpr(*e.right, env);
        if (r.kind != Value::Kind::Bool) fail(e, "'and' expects bool");
        co_return r;
    }
    if (e.op == "or") {
        if (l.kind != Value::Kind::Bool) fail(e, "'or' expects bool");
        if (l.b) co_return Value::makeBool(true);
        Value r = co_await evalExpr(*e.right, env);
        if (r.kind != Value::Kind::Bool) fail(e, "'or' expects bool");
        co_return r;
    }
    Value r = co_await evalExpr(*e.right, env);

    if (e.op == "+" && (l.kind == Value::Kind::String || r.kind == Value::Kind::String)) {
        Value out = Value::makeString(l.toString() + r.toString());
        chargeMemory(valueBytes(out), e);
        co_return out;
    }

    if (l.kind == Value::Kind::Int && r.kind == Value::Kind::Int) {
        // FC4-3（N-19）：编译期整数运算按 int32 语义做溢出检查（对齐 READMEs/17 承诺
        //   `integer overflow`；原实现只在 int64 溢出时报错 → `#(2147483647 + 1)` 静默
        //   得到 2147483648 并在运行期回绕成 -2147483648）。
        const int64_t a = l.i, b = r.i;
        constexpr int64_t kMin = static_cast<int64_t>(std::numeric_limits<int32_t>::min());
        constexpr int64_t kMax = static_cast<int64_t>(std::numeric_limits<int32_t>::max());
        auto ok = [&](int64_t v) {
            if (v < kMin || v > kMax) fail(e, "integer overflow");
            return v;
        };
        int64_t out = 0;
        if (e.op == "+") { if (__builtin_add_overflow(a, b, &out)) fail(e, "integer overflow"); co_return Value::makeInt(ok(out)); }
        if (e.op == "-") { if (__builtin_sub_overflow(a, b, &out)) fail(e, "integer overflow"); co_return Value::makeInt(ok(out)); }
        if (e.op == "*") { if (__builtin_mul_overflow(a, b, &out)) fail(e, "integer overflow"); co_return Value::makeInt(ok(out)); }
        if (e.op == "/") {
            if (b == 0) fail(e, "division by zero");
            if (a == kMin && b == -1) fail(e, "integer overflow");
            co_return Value::makeInt(ok(a / b));
        }
        if (e.op == "%") {
            if (b == 0) fail(e, "division by zero");
            if (a == kMin && b == -1) fail(e, "integer overflow");
            co_return Value::makeInt(ok(a % b));
        }
        if (e.op == "<")  co_return Value::makeBool(a < b);
        if (e.op == "<=") co_return Value::makeBool(a <= b);
        if (e.op == ">")  co_return Value::makeBool(a > b);
        if (e.op == ">=") co_return Value::makeBool(a >= b);
        if (e.op == "==") co_return Value::makeBool(a == b);
        if (e.op == "!=") co_return Value::makeBool(a != b);
    }
    if (l.kind == Value::Kind::Float && r.kind == Value::Kind::Float) {
        double a = l.f, b = r.f;
        if (e.op == "+") co_return Value::makeFloat(a + b);
        if (e.op == "-") co_return Value::makeFloat(a - b);
        if (e.op == "*") co_return Value::makeFloat(a * b);
        if (e.op == "/") { if (b == 0.0) fail(e, "division by zero"); co_return Value::makeFloat(a / b); }
        if (e.op == "<")  co_return Value::makeBool(a < b);
        if (e.op == "<=") co_return Value::makeBool(a <= b);
        if (e.op == ">")  co_return Value::makeBool(a > b);
        if (e.op == ">=") co_return Value::makeBool(a >= b);
        if (e.op == "==") co_return Value::makeBool(a == b);
        if (e.op == "!=") co_return Value::makeBool(a != b);
    }
    // ==== bug-121：编译期 `==` / `!=` / `===` 语义 ====
    //   · `==` / `!=`：list / Optional 走**身份**（ident）比较；record 走内容比较
    //     （主人裁定保持现状）；标量/枚举走值/变体比较（`equals` 与既有直比等价）。
    //   · `===`：恒为**结构相等**（`equals`）；无对应 `!==`（官方写法 `not (a === b)`）。
    //   · kind 不同 ⇒ false（与既有 `equals` 行为一致）。
    if (e.op == "==" || e.op == "!=") {
        bool isContainer = (l.kind == Value::Kind::List || l.kind == Value::Kind::Optional)
                        && r.kind == l.kind;
        bool same = isContainer ? (l.ident != 0 && l.ident == r.ident) : l.equals(r);
        co_return Value::makeBool(e.op == "==" ? same : !same);
    }
    if (e.op == "===") co_return Value::makeBool(l.equals(r));
    fail(e, "unsupported binary operator '" + e.op + "' for compile-time values");
}

// ============================================================
// 语句层（§4.6「语句与流程」，change.md :1045-1150）
// ============================================================

Task<EvalResult> Evaluator::evalBlock(const BlockStmt& block, Env& env) {
    Env local;
    local.parent = &env;
    for (const auto& s : block.stmts) {
        if (!s) continue;
        step(*s);
        if (auto* e = dynamic_cast<const ExprStmt*>(s.get())) {
            co_await evalExpr(*e->expr, local);
            continue;
        }
        if (auto* b = dynamic_cast<const BlockStmt*>(s.get())) {
            if (EvalResult r = co_await evalBlock(*b, local); r.flow != Flow::Normal) co_return r;
            continue;
        }
        if (auto* d = dynamic_cast<const LetDecl*>(s.get())) {
            if (!d->initializer) fail(*s, "let declaration requires an initializer at compile time");
            if (d->names.size() > 1) fail(*s, "destructuring let is not supported at compile time");
            local.define(d->name, co_await evalExpr(*d->initializer, local));
            continue;
        }
        if (auto* d = dynamic_cast<const ConstDecl*>(s.get())) {
            if (!d->initializer) fail(*s, "const declaration requires an initializer at compile time");
            if (d->names.size() > 1) fail(*s, "destructuring const is not supported at compile time");
            local.define(d->name, co_await evalExpr(*d->initializer, local));
            continue;
        }
        if (auto* i = dynamic_cast<const IfStmt*>(s.get())) {
            Value c = co_await evalExpr(*i->condition, local);
            if (c.kind != Value::Kind::Bool) fail(*s, "condition must be bool");
            EvalResult r;
            if (c.b) {
                if (i->thenBranch) r = co_await evalBlock(*i->thenBranch, local);
            } else {
                bool taken = false;
                for (const auto& [condition, body] : i->elseIfs) {
                    if (!condition) continue;
                    Value ec = co_await evalExpr(*condition, local);
                    if (ec.kind != Value::Kind::Bool) fail(*s, "condition must be bool");
                    if (ec.b) {
                        if (body) r = co_await evalBlock(*body, local);
                        taken = true;
                        break;
                    }
                }
                if (!taken && i->elseBranch) r = co_await evalBlock(*i->elseBranch, local);
            }
            if (r.flow != Flow::Normal) co_return r;
            continue;
        }
        if (auto* w = dynamic_cast<const WhileStmt*>(s.get())) {
            while (true) {
                Value c = co_await evalExpr(*w->condition, local);
                if (c.kind != Value::Kind::Bool) fail(*s, "condition must be bool");
                if (!c.b) break;
                if (!w->body) break;
                EvalResult r = co_await evalBlock(*w->body, local);
                if (r.flow == Flow::Return) co_return r;
                if (r.flow == Flow::Break) break;
                if (r.flow == Flow::Continue) continue;
            }
            continue;
        }
        if (auto* f = dynamic_cast<const ForStmt*>(s.get())) {
            Value seq = co_await evalExpr(*f->iterable, local);
            if (seq.kind != Value::Kind::List) fail(*s, "for expects a list");
            for (const auto& item : seq.elems) {
                Env iter;
                iter.parent = &local;
                iter.define(f->itemName, item);
                if (!f->body) break;
                EvalResult r = co_await evalBlock(*f->body, iter);
                if (r.flow == Flow::Return) co_return r;
                if (r.flow == Flow::Break) break;
                if (r.flow == Flow::Continue) continue;
            }
            continue;
        }
        if (auto* r = dynamic_cast<const ReturnStmt*>(s.get())) {
            EvalResult out;
            out.flow = Flow::Return;
            if (r->expr) out.value = co_await evalExpr(*r->expr, local);
            co_return out;
        }
        if (dynamic_cast<const BreakStmt*>(s.get())) {
            EvalResult out; out.flow = Flow::Break; co_return out;
        }
        if (dynamic_cast<const ContinueStmt*>(s.get())) {
            EvalResult out; out.flow = Flow::Continue; co_return out;
        }
        if (dynamic_cast<const ThrowStmt*>(s.get()) ||
            dynamic_cast<const TryCatchStmt*>(s.get()))
            fail(*s, "exceptions are not supported in Phase 3 compile-time evaluation");
        if (dynamic_cast<const MatchStmt*>(s.get()) ||
            dynamic_cast<const LoopStmt*>(s.get()))
            fail(*s, "match/loop are not supported in Phase 3 compile-time evaluation");
        if (dynamic_cast<const HashConstDecl*>(s.get()))
            fail(*s, "unexpanded '#const' inside compile-time block");
        if (dynamic_cast<const FunDecl*>(s.get()))
            fail(*s, "local functions are not supported at compile time");
        fail(*s, "unsupported compile-time statement");
    }
    co_return {};
}

// ============================================================
// 调用、泛型推断、方法（§4.6）
// ============================================================

Task<Value> Evaluator::evalCall(const CallExpr& call, Env& env, bool comptime) {
    auto* id = dynamic_cast<const Identifier*>(call.callee.get());
    if (!id) fail(call, "indirect calls are not supported at compile time");
    if (isForbiddenRoot(id->name))
        fail(call, "'" + id->name + "' is forbidden in compile-time evaluation");

    bool ambiguous = false;
    const FunInfo* fi = index_.fun(id->name, modulePath_, &ambiguous);
    if (ambiguous) fail(call, "ambiguous public '#fun' '" + id->name + "'");
    // feature-24 批 7（D4）：builtin 伪模块的函数声明（builtin.aurai 的 C++ 桥接声明，
    //   无 body）不是 CT 可求值体 —— 仍由 CT 内建实现（callBuiltin）处理，保持既有语言语义
    //   （如 `str(...)`）；不能落到 callFun 的 `has no body` 失败。
    if (fi && fi->decl && !fi->decl->body && meta::isBuiltinModulePath(fi->modulePath))
        co_return co_await callBuiltin(id->name, call, env);
    if (fi) {
        if (!comptime && fi->isComptime)
            fail(call, "'#fun' must be called with '#'");
        std::vector<Value> args;
        for (const auto& a : call.args) args.push_back(co_await evalExpr(*a, env));
        std::vector<std::string> explicitTypes;
        for (const auto& t : call.typeArgs) explicitTypes.push_back(typeNameOf(*t));
        co_return co_await callFun(*fi->decl, fi->typeParams, std::move(args), explicitTypes, env);
    }
    co_return co_await callBuiltin(id->name, call, env);
}

Task<Value> Evaluator::evalMetaCall(const MetaCallExpr& call, Env& env) {
    // bug-122：`#f(...).m(...)` 的真实 AST 是 MetaCallExpr(callee = MetaMemberExpr)，
    // 不是 MethodCallExpr。这里先对 base 求值，再走与 `evalMethod` 共用的方法分派。
    if (auto* mm = dynamic_cast<const MetaMemberExpr*>(call.callee.get())) {
        // feature-24 批 8（A11，D2）：`#base.member(...)` 按形状分派：
        //   · base == reflect（内建绑定）⇒ 旧语义（内建优先，用户 `as reflect` 不劫持）；
        //   · base 是直接 import 的用户模块别名/moduleName ⇒ 目标模块的 `#fun member`
        //     （DeclIndex::findByKey + visible(comptime=true) + 必须是 `#fun`）；
        //   · 否则 ⇒ 旧行为（先求值 base 再 callMethodOn；`#CFG.bump()` 等旧报错不变）。
        if (auto* baseRef = dynamic_cast<const MetaValueRefExpr*>(mm->base.get());
            baseRef && baseRef->name != "reflect") {
            const meta::CrossModuleContext* ctx = index_.context();
            if (auto path = ctx ? ctx->importedUserModulePath(modulePath_, baseRef->name)
                                : std::nullopt) {
                const meta::SymbolKey key{*path, mm->member};
                const FunInfo* fi = index_.findByKey(key);
                if (!fi || !fi->isComptime || !ctx->visible(modulePath_, key, true))
                    fail(call, "module '" + baseRef->name + "' has no exported compile-time "
                               "function '" + mm->member + "'");
                std::vector<Value> args;
                for (const auto& a : call.args) args.push_back(co_await evalExpr(*a, env));
                std::vector<std::string> explicitTypes;
                for (const auto& t : call.typeArgs) explicitTypes.push_back(typeNameOf(*t));
                co_return co_await callFun(*fi->decl, fi->typeParams, std::move(args),
                                           explicitTypes, env);
            }
        }
        Value obj = co_await evalExpr(*mm->base, env);
        co_return co_await callMethodOn(std::move(obj), mm->member, call.args, env, call);
    }
    auto* r = dynamic_cast<const MetaValueRefExpr*>(call.callee.get());
    if (!r) fail(call, "only '#fun' calls are supported in Phase 3");
    if (r->name == "compile_error") co_return co_await evalCompileError(call, env);
    bool ambiguous = false;
    const FunInfo* fi = index_.fun(r->name, modulePath_, &ambiguous);
    if (ambiguous) fail(call, "ambiguous public '#fun' '" + r->name + "'");
    // builtin 伪模块的 C++ 桥接声明无 body（不是 `#fun`）⇒ 按未定义 `#fun` 报（旧文案）。
    if (!fi || (fi->decl && !fi->decl->body && meta::isBuiltinModulePath(fi->modulePath)))
        fail(call, "undefined compile-time function '#" + r->name + "'");
    std::vector<Value> args;
    for (const auto& a : call.args) args.push_back(co_await evalExpr(*a, env));
    std::vector<std::string> explicitTypes;
    for (const auto& t : call.typeArgs) explicitTypes.push_back(typeNameOf(*t));
    co_return co_await callFun(*fi->decl, fi->typeParams, std::move(args), explicitTypes, env);
}

Task<Value> Evaluator::callFun(const FunDecl& f, const std::vector<std::string>& typeParams,
                               std::vector<Value> args,
                               const std::vector<std::string>& explicitTypes,
                               Env& callerEnv, const std::string& targetParam) {
    if (!f.body) fail(f, "compile-time function '" + f.name + "' has no body");
    if (explicitTypes.size() > typeParams.size())
        fail(f, "too many explicit type arguments for '" + f.name + "'");

    Env local;
    local.parent = &callerEnv;
    std::map<std::string, std::shared_ptr<TypeInfo>> typeEnv;
    for (size_t k = 0; k < explicitTypes.size(); ++k)
        typeEnv[typeParams[k]] = parseTypeInfo(explicitTypes[k]);

    for (size_t k = 0; k < f.params.size(); ++k) {
        const auto& [name, type, defaultExpr] = f.params[k];
        Value v;
        if (k < args.size()) {
            v = std::move(args[k]);
        } else if (defaultExpr) {
            v = co_await evalExpr(*defaultExpr, local);
        } else {
            fail(f, "missing argument '" + name + "' in compile-time call");
        }
        if (type) unify(*type, typeOf(v), typeEnv, *type);
        local.define(name, std::move(v));
    }
    for (const auto& tp : typeParams)
        if (!typeEnv.contains(tp))
            fail(f, "cannot infer type parameter '" + tp + "' at compile time");
    local.typeEnv = typeEnv;

    [[maybe_unused]] CallGuard guard(*this, f.name, f.line, f.col);
    if (depth_ > limits_.maxCallDepth) fail(f, "compile-time call depth exceeded");
    [[maybe_unused]] FunctionFrameGuard frameGuard(*this, &local, targetParam);   // F1 + M2：帧 + 本帧 target 名
    auto [flow, value] = co_await evalBlock(*f.body, local);
    if (flow == Flow::Return) co_return value;
    if (flow == Flow::Break || flow == Flow::Continue)
        fail(f, "break/continue outside loop in compile-time function");
    fail(f, "compile-time function '" + f.name + "' must return a value");
}

// ============================================================
// feature-21 Phase 6（A 部分）：`Aura{...}` → Code 值。
// 权威：change.md §2.9(c)。
// ============================================================

Task<Value> Evaluator::evalQuote(const QuoteExpr& q, Env& env, const std::string& targetParam) {
    if (!q.block) fail(q, "empty quote");
    // 1. 克隆引述体（写回/展开时还会再 clone，见 §A.1 所有权规则）
    std::shared_ptr<BlockStmt> body(
        static_cast<BlockStmt*>(q.block->clone().release()));

    // 2. 作用域感知替换（Part A 独立文件）
    QuoteSubstitute sub(env, functionFrame_, targetParam, diag_);
    if (!sub.run(*body)) co_return Value::makeNone();     // 诊断已记

    // 3. 包成 Code 值
    Value v;
    v.kind  = Value::Kind::Record;
    v.s     = std::string(kCodePrefix);
    v.code  = std::move(body);
    v.ident = newIdentity();                              // bug-121 同源（Evaluator.h:219-220）
    co_return v;
}

Task<Value> Evaluator::callMethod(const MethodDecl& m,
                                  const std::vector<std::string>& typeParams,
                                  Value self, std::vector<Value> args,
                                  const std::vector<std::string>& explicitTypes,
                                  Env& callerEnv) {
    if (!m.body) fail(m, "user method '" + m.name + "' has no body");
    if (explicitTypes.size() > typeParams.size())
        fail(m, "too many explicit type arguments for method '" + m.name + "'");

    Env local;
    local.parent = &callerEnv;
    local.define("self", std::move(self));
    std::map<std::string, std::shared_ptr<TypeInfo>> typeEnv;
    for (size_t k = 0; k < explicitTypes.size(); ++k)
        typeEnv[typeParams[k]] = parseTypeInfo(explicitTypes[k]);

    for (size_t k = 0; k < m.params.size(); ++k) {
        const auto& [name, type, defaultExpr] = m.params[k];
        Value v;
        if (k < args.size()) {
            v = std::move(args[k]);
        } else if (defaultExpr) {
            v = co_await evalExpr(*defaultExpr, local);
        } else {
            fail(m, "missing argument '" + name + "' in method call");
        }
        if (type) unify(*type, typeOf(v), typeEnv, *type);
        local.define(name, std::move(v));
    }
    for (const auto& tp : typeParams)
        if (!typeEnv.contains(tp))
            fail(m, "cannot infer type parameter '" + tp + "' at compile time");
    local.typeEnv = typeEnv;

    [[maybe_unused]] CallGuard guard(*this, m.name, m.line, m.col);
    if (depth_ > limits_.maxCallDepth) fail(m, "compile-time call depth exceeded");
    auto [flow, value] = co_await evalBlock(*m.body, local);
    if (flow == Flow::Return) co_return value;
    if (flow == Flow::Break || flow == Flow::Continue)
        fail(m, "break/continue outside loop in method");
    fail(m, "method '" + m.name + "' must return a value");
}

Task<Value> Evaluator::evalMethod(const MethodCallExpr& call, Env& env) {
    if (auto* id = dynamic_cast<const Identifier*>(call.object.get()))
        if (isForbiddenRoot(id->name))
            fail(call, "'" + id->name + "' is forbidden in compile-time evaluation");

    Value obj = co_await evalExpr(*call.object, env);
    co_return co_await callMethodOn(std::move(obj), call.method, call.args, env, call);
}

// bug-122：方法分派公共体——实参**只求值一次**（内建白名单只在内建分支内求值，
// record 用户方法的实参留给下面的循环）。
Task<Value> Evaluator::callMethodOn(Value obj, const std::string& name,
                                    const std::vector<std::unique_ptr<ASTNode>>& args,
                                    Env& env, const ASTNode& at) {
    // feature-21 Phase 4b §4.4：编译期专属值（`\x1f` 标记）的方法分派。
    // 必须放在既有内建白名单 / record 用户方法分派之前，否则 `#reflect.*`
    // 会落到「undefined method ... on \x1freflect」。
    if (obj.kind == Value::Kind::Record && !obj.s.empty() && obj.s[0] == '\x1f') {
        if (obj.s == "\x1freflect") {
            if (name == "collect") {
                if (phase_ == EvalPhase::Meta)
                    fail(at, "'#reflect.collect' is not available while evaluating metadata");
                if (args.size() != 1) fail(at, "'#reflect.collect' expects 1 argument");
                Value nm = co_await evalExpr(*args[0], env);
                if (nm.kind != Value::Kind::String) fail(at, "'#reflect.collect' expects a string");
                Value list;
                list.kind = Value::Kind::List;
                list.ident = newIdentity();
                if (mountTable_) {
                    for (const MountRecord* r : mountTable_->byAnnotator(nm.s)) {
                        Value e;
                        e.kind = Value::Kind::Record;
                        e.s = "\x1freflect.Entry";
                        e.names = {"kind", "name"};
                        e.elems = {Value::makeString(declKindName(*r->decl)),
                                   Value::makeString(declQualifiedName(*r->decl, r->modulePath))};
                        list.elems.push_back(std::move(e));
                    }
                }
                co_return list;
            }
            if (name == "type") {
                // feature-21 Phase 5 §7.1：仅类型实参。按 AST 名字查，**不** evalExpr
                // 实参（审查 🟡-1）；`#type` 优先，其次运行期类型表；kind 统一 "type"/"record"。
                if (args.size() != 1) fail(at, "'#reflect.type' expects 1 argument");
                auto* ref = dynamic_cast<const MetaValueRefExpr*>(args[0].get());
                // feature-24 批 8（A11，D2）：`#reflect.type(#base.T)` — 实参是模块限定的
                //   MetaMemberExpr(base=MetaValueRefExpr)。base 是直接 import 的用户模块
                //   别名/moduleName ⇒ 目标模块类型（MetaRegistry/TypeIndex 的 findByKey +
                //   visible(comptime=true)）；否则按旧规则（`#reflect.*` 内建优先/报错不变）。
                auto* mem = dynamic_cast<const MetaMemberExpr*>(args[0].get());
                auto* memBase = mem ? dynamic_cast<const MetaValueRefExpr*>(mem->base.get()) : nullptr;
                if (!ref && memBase) {
                    const meta::CrossModuleContext* ctx = index_.context();
                    const auto path = ctx ? ctx->importedUserModulePath(modulePath_, memBase->name)
                                          : std::nullopt;
                    if (path) {
                        const meta::SymbolKey key{*path, mem->member};
                        const std::string spelled =
                            meta::SymbolSpeller::diagnostic(memBase->name, mem->member);
                        if (!ctx->visible(modulePath_, key, true))
                            fail(at, "unknown type '#" + spelled + "'");
                        const ct::MetaTypeInfo* mt =
                            metaRegistry_ ? metaRegistry_->findByKey(key) : nullptr;
                        if (mt)
                            co_return makeTypeView(mt->decl->name, "type",
                                                   ctx->typeId(key, meta::DeclKind::CtType));
                        const ct::TypeEntry* te =
                            typeIndex_ ? typeIndex_->findByKey(key) : nullptr;
                        if (te) {
                            bool isEnum = false;
                            if (auto* td = dynamic_cast<const TypeDecl*>(te->decl))
                                isEnum = dynamic_cast<const EnumTypeExpr*>(td->type.get()) != nullptr;
                            co_return makeTypeView(te->name, isEnum ? "enum" : "record", te->id);
                        }
                        fail(at, "unknown type '#" + spelled + "'");
                    }
                }
                if (!ref) fail(at, "'#reflect.type' expects a type name");
                bool amb = false;
                const ct::MetaTypeInfo* mt = metaRegistry_ ? metaRegistry_->find(ref->name, modulePath_, &amb) : nullptr;
                if (amb) fail(at, "ambiguous type '#" + ref->name + "'");          // Y2：ambiguous 必须接住（不能忽略）
                if (mt) co_return makeTypeView(mt->decl->name, "type", typeIndexIdOf(ref->name, modulePath_));   // Y3/M3：kind 统一 "type"
                const ct::TypeEntry* te = typeIndex_ ? typeIndex_->find(ref->name, modulePath_, &amb) : nullptr;
                if (amb) fail(at, "ambiguous type '#" + ref->name + "'");          // Y2：`TypeIndex::find` 的 ambiguous 同接
                if (te) {
                    // D1 落点 ④：enum 的编译期 kind 必须与运行期一致（"enum"）；其余保持 "record"。
                    // 判据用 AST 形态（TypeDecl::type 是 EnumTypeExpr），不猜 SemType ——
                    // TypeEntry 只带 decl 指针，没有 SemType。
                    bool isEnum = false;
                    if (auto* td = dynamic_cast<const TypeDecl*>(te->decl))
                        isEnum = dynamic_cast<const EnumTypeExpr*>(td->type.get()) != nullptr;
                    co_return makeTypeView(te->name, isEnum ? "enum" : "record", te->id);
                }
                fail(at, "unknown type '#" + ref->name + "'");                     // 跨模块情形更早由 ExpandConst 报（M9③，§6.2）
            }
            if (name == "type_of") {
                if (args.size() != 1) fail(at, "'#reflect.type_of' expects 1 argument");
                Value v = co_await evalExpr(*args[0], env);
                co_return co_await evalReflectTypeOf(v, at);
            }
            if (name == "type_equal") {
                if (args.size() != 2) fail(at, "'#reflect.type_equal' expects 2 arguments");
                Value a = co_await evalExpr(*args[0], env);
                Value b = co_await evalExpr(*args[1], env);
                co_return Value::makeBool(evalReflectTypeEqual(a, b, at));
            }
            // feature-21 Phase 5c（§3.2）：仅挂载谓词求值期间可用（currentMount_ 非空）。
            if (name == "target") {
                if (!currentMount_)
                    fail(at, "'#reflect.target' is only available during mount evaluation");
                co_return makeTargetView(*currentMount_);
            }
            if (name == "metadata") {
                if (!currentMount_)
                    fail(at, "'#reflect.metadata' is only available during mount evaluation");
                Value list;
                list.kind = Value::Kind::List;
                if (mountTable_) {
                    for (const auto& r : mountTable_->records())          // 含当前注解自身；表序（N12）
                        if (r.decl == currentMount_->decl)
                            list.elems.push_back(makeMetadata(r));
                }
                list.type = typeOf(list);                              // F12
                co_return list;
            }
            fail(at, "'#reflect." + name + "' is not implemented yet (Phase 5)");
        }
        if (obj.s == "\x1freflect.Type") {
            auto field = [&](const char* n) -> Value {
                for (size_t i = 0; i < obj.names.size() && i < obj.elems.size(); ++i)
                    if (obj.names[i] == n) return obj.elems[i];
                return Value::makeString("");
            };
            if (name == "name") co_return field("name");
            if (name == "kind") co_return field("kind");
            if (name == "id")   co_return field("id");          // F32：id 是字段，也开放方法读
            // fields()/methods()/params()：数据源 = TypeIndex 的声明骨架（**不是**运行期 kTypeTable）
            if (name == "fields" || name == "methods" || name == "params")
                co_return co_await typeViewMembers(obj, name, at);
            fail(at, "'reflect.Type." + name + "' is not implemented yet (Phase 5)");
        }
        // feature-21 Phase 5c（§3.3/Y6）：`\x1freflect.Config` 分派必须在 `isBuiltinMethod`
        // 之前，否则 `config.get(...)` 会落到「undefined method ... on \x1freflect.Config」。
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
    }

    // S4（S3 四-2-3）：内建白名单先判名字；只有命中才会进 `callBuiltinMethod`，
    // 实参因此只求值一次（用户方法的实参留给下面的循环）。
    if (isBuiltinMethod(name))
        if (auto v = co_await callBuiltinMethod(name, obj, args, env, at)) co_return *v;

    if (obj.kind != Value::Kind::Record)
        fail(at, "method '" + name + "' is not available on this compile-time value");
    bool ambiguous = false;
    // feature-21 P8（F17）：`#Command{...}` 的 obj.s 是 `\x1fmeta.Command`，
    //   而索引键归一为 `Command`；两处必须同一归一（DeclIndex 的 normalizeReceiverKey）。
    //   ⇒ 传入**已归一**的接收者名，索引侧再归一一次是幂等的。
    std::string recvKey = obj.s;
    if (recvKey.rfind("\x1fmeta.", 0) == 0) recvKey = recvKey.substr(6);
    if (!recvKey.empty() && recvKey[0] == '#') recvKey = recvKey.substr(1);
    const MethodInfo* mi = index_.method(recvKey, name, modulePath_, &ambiguous);
    if (ambiguous) fail(at, "ambiguous public method '" + name + "' on '" + recvKey + "'");
    if (!mi) fail(at, "undefined method '" + name + "' on '" + obj.s + "'");

    std::vector<Value> vals;
    for (const auto& a : args) vals.push_back(co_await evalExpr(*a, env));
    std::vector<std::string> recvTypeArgs;
    if (obj.type) recvTypeArgs = obj.type->typeArgs;
    co_return co_await callMethod(*mi->decl, mi->typeParams, std::move(obj),
                                  std::move(vals), recvTypeArgs, env);
}

void Evaluator::unify(const TypeExpr& pattern, const std::shared_ptr<TypeInfo>& actual,
                      std::map<std::string, std::shared_ptr<TypeInfo>>& typeEnv,
                      const ASTNode& at) {
    if (!actual) return;
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&pattern)) {
        const auto it = typeEnv.find(g->name);
        if (it == typeEnv.end()) { typeEnv[g->name] = actual; return; }
        // S4（S3 四-2-5）：change.md :525 要求「统一结果取非 Unknown 的一侧」，
        // 但 S3 的 sameType 对 Unknown 恒真 ⇒ 已绑定的 Unknown 永不升级。
        // 这里显式升级：已绑定侧未定型、actual 已定型时用 actual 覆盖。
        if (isUnresolvedType(it->second) && !isUnresolvedType(actual)) {
            it->second = actual;
            return;
        }
        if (!sameType(it->second, actual))
            fail(at, "conflicting types for generic parameter '" + g->name + "'");
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(&pattern)) {
        if (actual->kind != TypeInfo::Kind::List || actual->params.empty())
            fail(at, "expected a list value for generic parameter inference");
        unify(*l->elementType, actual->params[0], typeEnv, at);
        return;
    }
    if (auto* u = dynamic_cast<const UnionType*>(&pattern)) {
        if (actual->kind != TypeInfo::Kind::Union)
            fail(at, "expected a union value for generic parameter inference");
        for (size_t k = 0; k < u->types.size(); ++k) {
            if (!u->types[k]) continue;
            if (k < actual->params.size() && actual->params[k])
                unify(*u->types[k], actual->params[k], typeEnv, at);
        }
        return;
    }
    if (auto* n = dynamic_cast<const NamedType*>(&pattern)) {
        if (n->typeArgs.empty()) return;
        for (size_t k = 0; k < n->typeArgs.size(); ++k) {
            if (!n->typeArgs[k]) continue;
            std::shared_ptr<TypeInfo> arg;
            if (k < actual->params.size()) arg = actual->params[k];
            else if (k < actual->typeArgs.size()) arg = parseTypeInfo(actual->typeArgs[k]);
            if (arg) unify(*n->typeArgs[k], arg, typeEnv, at);
        }
    }
}

// ============================================================
// #compile_error（§4.6）
// ============================================================

Task<Value> Evaluator::evalCompileError(const MetaCallExpr& call, Env& env) {
    if (call.args.size() != 1)
        fail(call, "'#compile_error' expects exactly 1 string argument");
    Value v = co_await evalExpr(*call.args[0], env);
    if (v.kind != Value::Kind::String)
        fail(call, "'#compile_error' argument must be a string");
    fail(call, v.s);
}

// ============================================================
// 辅助函数与内建白名单（§4.6.1）
// ============================================================

bool Env::lookup(const std::string& name, Value& out) const {
    // bug-120：改迭代遍历 parent 链（原递归在深递归 #fun 下会吃 C++ 栈）。
    for (auto e = this; e; e = e->parent) {
        if (auto it = e->locals.find(name); it != e->locals.end()) { out = it->second; return true; }
    }
    return false;
}

const std::shared_ptr<TypeInfo>* Env::lookupType(const std::string& name) const {
    for (auto e = this; e; e = e->parent) {
        auto it = e->typeEnv.find(name);
        if (it != e->typeEnv.end()) return &it->second;
    }
    return nullptr;
}

void Env::define(const std::string& name, Value v) {
    locals[name] = std::move(v);
}

// S5：赋值目标解析。沿 parent 链找到最近的可写绑定；找不到返回 nullptr。
Value* Env::lookupMutable(const std::string& name) {
    for (Env* e = this; e; e = e->parent) {
        auto it = e->locals.find(name);
        if (it != e->locals.end()) return &it->second;
    }
    return nullptr;
}

std::string Evaluator::typeNameOf(const TypeExpr& t) {
    // S5（S1 二-2）：`NamedType` 递归拼出 `Foo<A, B>`，不再丢弃 typeArgs，
    // 否则 `Box<Box<int>>` 经 `evalRecord` 会被压平成裸 `Box`。
    if (auto* n = dynamic_cast<const NamedType*>(&t)) {
        if (n->typeArgs.empty()) return n->name;
        std::string out = n->name + "<";
        for (std::size_t k = 0; k < n->typeArgs.size(); ++k) {
            if (k) out += ", ";
            out += n->typeArgs[k] ? typeNameOf(*n->typeArgs[k]) : std::string("?");
        }
        return out + ">";
    }
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&t)) return g->name;
    if (auto* l = dynamic_cast<const ListType*>(&t))
        return "[" + (l->elementType ? typeNameOf(*l->elementType) : std::string("?")) + "]";
    return "?";
}

std::string Evaluator::typeNameOfInfo(const TypeInfo& t) {
    switch (t.kind) {
        case TypeInfo::Kind::Int:    return "int";
        case TypeInfo::Kind::Float:  return "float";
        case TypeInfo::Kind::Bool:   return "bool";
        case TypeInfo::Kind::String: return "string";
        case TypeInfo::Kind::None:   return "None";
        case TypeInfo::Kind::List:
            return "[" + (t.params.empty() || !t.params[0]
                ? std::string("?") : typeNameOfInfo(*t.params[0])) + "]";
        case TypeInfo::Kind::Optional:
            return "Optional<" + (t.params.empty() || !t.params[0]
                ? std::string("?") : typeNameOfInfo(*t.params[0])) + ">";
        case TypeInfo::Kind::Union:
        case TypeInfo::Kind::Record:
        case TypeInfo::Kind::Enum:
            return t.name;
        case TypeInfo::Kind::Unknown:
            return "?";
    }
    return "?";
}

// feature-21 Phase 5 §7.4（R8）：`typeIndex_` 为空 ⇒ 0；否则按 (name, modulePath) 取条目 id。
uint32_t Evaluator::typeIndexIdOf(const std::string& name, const std::string& modulePath) const {
    if (!typeIndex_) return 0;
    bool amb = false;
    const ct::TypeEntry* e = typeIndex_->find(name, modulePath, &amb);   // 带 modulePath（审查 🟡-4）
    return e ? e->id : 0;
}

// feature-21 Phase 5 §7.4（R7）：List/Optional/Union 的元素名取 `type->params.front()`；
// 空 ⇒ "unknown"（审查 🟡-9）。必须调成员 `typeNameOfInfo`（`ct::TypeInfo` 没有 toString）。
std::string Evaluator::elemTypeName(const Value& v) {
    if (!v.type || v.type->params.empty()) return "unknown";       // 判空（审查 🟡-9）
    return typeNameOfInfo(*v.type->params.front());
}

std::shared_ptr<TypeInfo> Evaluator::parseTypeInfo(const std::string& name) {
    auto t = std::make_shared<TypeInfo>();
    if (name == "int") t->kind = TypeInfo::Kind::Int;
    else if (name == "float") t->kind = TypeInfo::Kind::Float;
    else if (name == "bool") t->kind = TypeInfo::Kind::Bool;
    else if (name == "string") t->kind = TypeInfo::Kind::String;
    else if (name == "None") t->kind = TypeInfo::Kind::None;
    else if (!name.empty() && name.front() == '[' && name.back() == ']') {
        t->kind = TypeInfo::Kind::List;
        t->params.push_back(parseTypeInfo(name.substr(1, name.size() - 2)));
    } else if (const std::size_t lp = name.find('<'); lp != std::string::npos && name.back() == '>') {
        // S5：`typeNameOf(NamedType)` 现已产 `Foo<A, B>`，此处同步解析，
        // 保证 `Box<Box<int>>` 这类显式类型实参的 round-trip 不再落成 Record 名。
        t->kind = TypeInfo::Kind::Record;
        t->name = name.substr(0, lp);
        const std::string inner = name.substr(lp + 1, name.size() - lp - 2);
        std::size_t begin = 0;
        int depth = 0;
        for (std::size_t k = 0; k <= inner.size(); ++k) {
            char c = k < inner.size() ? inner[k] : ',';
            if (c == '<' || c == '[' || c == '(') ++depth;
            else if (c == '>' || c == ']' || c == ')') --depth;
            if (c == ',' && depth == 0) {
                std::string part = inner.substr(begin, k - begin);
                std::size_t b = part.find_first_not_of(" \t");
                std::size_t e = part.find_last_not_of(" \t");
                if (b != std::string::npos) t->typeArgs.push_back(part.substr(b, e - b + 1));
                begin = k + 1;
            }
        }
    } else {
        // feature-21 Phase 8（阶段 0 收口，5 条 kind 路径的最后一条）：
        //   已知 enum 名 ⇒ `Kind::Enum`。原实现一律 `Kind::Record` ⇒ `kindNameOfInfo` 的
        //   `case K::Enum` 不可达，`#reflect.Target.params[*].type.kind()` 对 enum 形参错报 "record"。
        bool isEnum = false;
        if (typeIndex_) {
            bool amb = false;
            if (const ct::TypeEntry* e = typeIndex_->find(name, modulePath_, &amb)) {
                if (auto* td = dynamic_cast<const TypeDecl*>(e->decl))
                    isEnum = dynamic_cast<const EnumTypeExpr*>(td->type.get()) != nullptr;
            }
        }
        t->kind = isEnum ? TypeInfo::Kind::Enum : TypeInfo::Kind::Record;
        t->name = name;
    }
    return t;
}

bool Evaluator::sameType(const std::shared_ptr<TypeInfo>& a,
                         const std::shared_ptr<TypeInfo>& b) {
    if (!a || !b) return true;
    if (a->kind == TypeInfo::Kind::Unknown || b->kind == TypeInfo::Kind::Unknown) return true;
    if (a->kind != b->kind || a->name != b->name || a->typeArgs != b->typeArgs) return false;
    if (a->params.size() != b->params.size()) return false;
    for (size_t k = 0; k < a->params.size(); ++k)
        if (!sameType(a->params[k], b->params[k])) return false;
    return true;
}

// S4：泛型绑定是否仍未定型——`TypeInfo::Kind::Unknown`，以及
// `typeOf` 为「元素不一致 / 空 Optional」产出的空 params 容器。
// 这类绑定在遇到已定型的 actual 时应被升级（change.md :525）。
bool Evaluator::isUnresolvedType(const std::shared_ptr<TypeInfo>& t) {
    if (!t) return true;
    if (t->kind == TypeInfo::Kind::Unknown) return true;
    if ((t->kind == TypeInfo::Kind::List || t->kind == TypeInfo::Kind::Optional) &&
        (t->params.empty() || !t->params[0] ||
         t->params[0]->kind == TypeInfo::Kind::Unknown))
        return true;
    return false;
}

bool Evaluator::isForbiddenRoot(const std::string& name) {
    return name == "io" || name == "sync" || name == "time" ||
           name == "random" || name == "env" || name == "thread" ||
           name == "channel";
}

Task<Value> Evaluator::callBuiltin(const std::string& name, const CallExpr& call, Env& env) {
    std::vector<Value> args;
    for (const auto& a : call.args) args.push_back(co_await evalExpr(*a, env));
    if (name == "str") {
        if (args.size() != 1) fail(call, "'str' expects 1 argument");
        Value out = Value::makeString(args[0].toString());
        chargeMemory(valueBytes(out), call);
        co_return out;
    }
    if (name == "some") {
        if (args.size() != 1) fail(call, "'some' expects 1 argument");
        Value out; out.kind = Value::Kind::Optional; out.hasValue = true;
        out.ident = newIdentity();   // bug-121：新 Optional 值
        out.elems.push_back(args[0]);
        out.type = typeOf(out);
        chargeMemory(valueBytes(out), call);
        co_return out;
    }
    if (name == "none") {
        if (!args.empty()) fail(call, "'none' expects 0 arguments");
        Value out; out.kind = Value::Kind::Optional; out.hasValue = false;
        out.ident = newIdentity();   // bug-121：新 Optional 值
        out.type = typeOf(out);
        chargeMemory(valueBytes(out), call);
        co_return out;
    }
    fail(call, "builtin '" + name + "' is not supported in compile-time evaluation");
}

Task<std::optional<Value>> Evaluator::callBuiltinMethod(
        const std::string& name, const Value& obj,
        const std::vector<std::unique_ptr<ASTNode>>& args, Env& env,
        const ASTNode& at) {
    std::vector<Value> vals;
    for (const auto& a : args) vals.push_back(co_await evalExpr(*a, env));
    if (name == "len") {
        if (!vals.empty()) fail(at, "'len' expects 0 arguments");
        if (obj.kind == Value::Kind::String)
            co_return Value::makeInt(static_cast<int64_t>(obj.s.size()));
        if (obj.kind == Value::Kind::List)
            co_return Value::makeInt(static_cast<int64_t>(obj.elems.size()));
        fail(at, "'len' is not available on this value");
    }
    if (name == "slice") {
        if (vals.size() != 2) fail(at, "'slice' expects 2 arguments");
        if (vals[0].kind != Value::Kind::Int || vals[1].kind != Value::Kind::Int)
            fail(at, "'slice' arguments must be int");
        int64_t start = vals[0].i, len = vals[1].i;
        if (start < 0 || len < 0) fail(at, "'slice' arguments must be non-negative");
        if (obj.kind == Value::Kind::String) {
            if (start + len > static_cast<int64_t>(obj.s.size()))
                fail(at, "'slice' out of range");
            Value out = Value::makeString(obj.s.substr(static_cast<size_t>(start), static_cast<size_t>(len)));
            chargeMemory(valueBytes(out), at);
            co_return out;
        }
        if (obj.kind == Value::Kind::List) {
            if (start + len > static_cast<int64_t>(obj.elems.size()))
                fail(at, "'slice' out of range");
            Value out; out.kind = Value::Kind::List;
            out.ident = newIdentity();   // bug-121：slice 产生新 list 值（新身份）
            out.elems.assign(obj.elems.begin() + start, obj.elems.begin() + start + len);
            out.type = typeOf(out);
            chargeMemory(valueBytes(out), at);
            co_return out;
        }
        fail(at, "'slice' is not available on this value");
    }
    if (name == "append") {
        if (vals.size() != 1) fail(at, "'append' expects 1 argument");
        if (obj.kind == Value::Kind::String) {
            Value out = Value::makeString(obj.s + vals[0].toString());
            chargeMemory(valueBytes(out), at);
            co_return out;
        }
        if (obj.kind == Value::Kind::List) {
            Value out = obj;
            // bug-121：`append` 通过拷贝 `out = obj` 起手，必须**重新赋身份**——
            // 否则 `a.append(x)` 会与 `a` 同身份（别名），`==` 语义错误。
            out.ident = newIdentity();
            out.elems.push_back(vals[0]);
            out.type = typeOf(out);
            chargeMemory(valueBytes(out), at);
            co_return out;
        }
        fail(at, "'append' is not available on this value");
    }
    co_return std::nullopt;
}

} // namespace Aura::ct

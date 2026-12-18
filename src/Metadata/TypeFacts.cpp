#include "TypeFacts.h"

#include "../AST/Stmt.h"
#include "../AST/Expr.h"
#include "../AST/Type.h"
#include "../AST/AstWalk.h"
#include "../Sema/SemType.h"
#include "../Sema/BuiltinRegistry.h"

#include <algorithm>
#include <ranges>

namespace Aura::meta {

namespace {

// ------------------------------------------------------------
// 闭包自由名判定用的小作用域上下文（仅本文件内部）
// ------------------------------------------------------------
const std::set<std::string> kBasicTypeNames = {"int", "float", "bool", "string", "None"};

struct ScopeCtx {
    std::set<std::string> callableParams;    // 闭包链的形参名（允许被调用）
    std::set<std::string> allowedTypeNames;  // enclosingTypeParams + 闭包自身泛型
};

void collectGenericRefNames(const TypeExpr* t, std::set<std::string>& out) {
    if (!t) return;
    if (auto* g = dynamic_cast<const GenericTypeRef*>(t)) { out.insert(g->name); return; }
    if (auto* n = dynamic_cast<const NamedType*>(t)) {
        for (auto& a : n->typeArgs) collectGenericRefNames(a.get(), out);
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(t)) { collectGenericRefNames(l->elementType.get(), out); return; }
    if (auto* r = dynamic_cast<const RecordType*>(t)) {
        for (auto& f : r->fields) collectGenericRefNames(f.type.get(), out);
        return;
    }
    if (auto* u = dynamic_cast<const UnionType*>(t)) {
        for (auto& v : u->types) collectGenericRefNames(v.get(), out);
        return;
    }
    if (auto* fn = dynamic_cast<const FunctionType*>(t)) {
        for (auto& p : fn->paramTypes) collectGenericRefNames(p.get(), out);
        collectGenericRefNames(fn->returnType.get(), out);
        return;
    }
    if (auto* tp = dynamic_cast<const TupleTypeExpr*>(t)) {
        for (auto& e : tp->elementTypes) collectGenericRefNames(e.get(), out);
        return;
    }
}

// 类型标注可移植性：GenericTypeRef 名 ∈ allowedTypeNames；NamedType 仅内置基础类型名
// 或 allowedTypeNames 里的类型形参名；引用模块类型名/别名 → false。
bool isPortableTypeExpr(const TypeExpr* t, const std::set<std::string>& allowed) {
    if (!t) return true;
    if (auto* g = dynamic_cast<const GenericTypeRef*>(t))
        return allowed.contains(g->name);
    if (auto* n = dynamic_cast<const NamedType*>(t)) {
        if (!n->namespacePrefix.empty()) return false;
        if (!kBasicTypeNames.contains(n->name) && !allowed.contains(n->name)) return false;
        for (auto& a : n->typeArgs)
            if (!isPortableTypeExpr(a.get(), allowed)) return false;
        return true;
    }
    if (auto* l = dynamic_cast<const ListType*>(t))
        return isPortableTypeExpr(l->elementType.get(), allowed);
    if (auto* r = dynamic_cast<const RecordType*>(t)) {
        for (const auto& [name, type] : r->fields)
            if (!isPortableTypeExpr(type.get(), allowed)) return false;
        return true;
    }
    if (auto* u = dynamic_cast<const UnionType*>(t)) {
        for (auto& v : u->types)
            if (!isPortableTypeExpr(v.get(), allowed)) return false;
        return true;
    }
    if (auto* fn = dynamic_cast<const FunctionType*>(t)) {
        for (auto& p : fn->paramTypes)
            if (!isPortableTypeExpr(p.get(), allowed)) return false;
        return isPortableTypeExpr(fn->returnType.get(), allowed);
    }
    if (auto* tp = dynamic_cast<const TupleTypeExpr*>(t)) {
        for (auto& e : tp->elementTypes)
            if (!isPortableTypeExpr(e.get(), allowed)) return false;
        return true;
    }
    return false;
}

bool exprFormAllowed(const ASTNode* e, const ScopeCtx& ctx);
bool stmtFormAllowed(const Stmt* s, const ScopeCtx& ctx);

// 闭包体内表达式形态：只允许字面量 / Identifier（自由名另行判定）/ Unary / Binary /
// Conditional / 自包含 FunExpr / 对自身形参的直接调用（CallExpr）。record/list 字面量、
// 成员访问、方法调用、index、assign、pipe、error-propagation 一律禁止。
bool exprFormAllowed(const ASTNode* e, const ScopeCtx& ctx) {
    if (!e) return true;
    if (dynamic_cast<const IntLiteral*>(e) || dynamic_cast<const FloatLiteral*>(e)
        || dynamic_cast<const StringLiteral*>(e) || dynamic_cast<const BoolLiteral*>(e)
        || dynamic_cast<const NoneLiteral*>(e) || dynamic_cast<const Identifier*>(e))
        return true;
    if (auto* u = dynamic_cast<const UnaryExpr*>(e))
        return exprFormAllowed(u->operand.get(), ctx);
    if (auto* b = dynamic_cast<const BinaryExpr*>(e))
        return exprFormAllowed(b->left.get(), ctx) && exprFormAllowed(b->right.get(), ctx);
    if (auto* c = dynamic_cast<const ConditionalExpr*>(e))
        return exprFormAllowed(c->cond.get(), ctx)
            && exprFormAllowed(c->thenBranch.get(), ctx)
            && exprFormAllowed(c->elseBranch.get(), ctx);
    if (auto* f = dynamic_cast<const FunExpr*>(e)) {
        ScopeCtx nested = ctx;
        std::set<std::string> own;
        for (auto& p : f->params) collectGenericRefNames(p.type.get(), own);
        collectGenericRefNames(f->returnType.get(), own);
        for (auto& g : own) nested.allowedTypeNames.insert(g);
        for (auto& p : f->params) nested.callableParams.insert(p.name);
        for (auto& p : f->params) {
            if (!isPortableTypeExpr(p.type.get(), nested.allowedTypeNames)) return false;
            if (p.defaultExpr && !exprFormAllowed(p.defaultExpr.get(), nested)) return false;
        }
        if (!isPortableTypeExpr(f->returnType.get(), nested.allowedTypeNames)) return false;
        return stmtFormAllowed(f->body.get(), nested);
    }
    if (auto* call = dynamic_cast<const CallExpr*>(e)) {
        auto* id = dynamic_cast<const Identifier*>(call->callee.get());
        if (!id || !ctx.callableParams.contains(id->name)) return false;
        for (auto& a : call->args)
            if (!exprFormAllowed(a.get(), ctx)) return false;
        return true;
    }
    // MemberAccess / MethodCall / Record / List / Index / Assign / ErrorPropagation / Pipe ...
    return false;
}

// 闭包体内语句：允许常规语句，但其表达式槽受 exprFormAllowed 约束；未知语句保守 false。
bool stmtFormAllowed(const Stmt* s, const ScopeCtx& ctx) {
    if (!s) return true;
    if (auto* b = dynamic_cast<const BlockStmt*>(s)) {
        for (auto& st : b->stmts)
            if (!stmtFormAllowed(st.get(), ctx)) return false;
        return true;
    }
    if (auto* r = dynamic_cast<const ReturnStmt*>(s))
        return exprFormAllowed(r->expr.get(), ctx);
    if (auto* th = dynamic_cast<const ThrowStmt*>(s))
        return exprFormAllowed(th->expr.get(), ctx);
    if (auto* e = dynamic_cast<const ExprStmt*>(s))
        return exprFormAllowed(e->expr.get(), ctx);
    if (auto* l = dynamic_cast<const LetDecl*>(s))
        return exprFormAllowed(l->initializer.get(), ctx);
    if (auto* c = dynamic_cast<const ConstDecl*>(s))
        return exprFormAllowed(c->initializer.get(), ctx);
    if (auto* i = dynamic_cast<const IfStmt*>(s)) {
        if (!exprFormAllowed(i->condition.get(), ctx)) return false;
        if (!stmtFormAllowed(i->thenBranch.get(), ctx)) return false;
        for (const auto& [cond, body] : i->elseIfs) {
            if (!exprFormAllowed(cond.get(), ctx)) return false;
            if (!stmtFormAllowed(body.get(), ctx)) return false;
        }
        return stmtFormAllowed(i->elseBranch.get(), ctx);
    }
    if (auto* w = dynamic_cast<const WhileStmt*>(s))
        return exprFormAllowed(w->condition.get(), ctx) && stmtFormAllowed(w->body.get(), ctx);
    if (auto* f = dynamic_cast<const ForStmt*>(s))
        return exprFormAllowed(f->iterable.get(), ctx) && stmtFormAllowed(f->body.get(), ctx);
    if (auto* lp = dynamic_cast<const LoopStmt*>(s))
        return stmtFormAllowed(lp->body.get(), ctx);
    if (auto* t = dynamic_cast<const TryCatchStmt*>(s))
        return stmtFormAllowed(t->tryBody.get(), ctx) && stmtFormAllowed(t->catchBody.get(), ctx);
    if (auto* sy = dynamic_cast<const SyncStmt*>(s))
        return exprFormAllowed(sy->maxExpr.get(), ctx) && stmtFormAllowed(sy->body.get(), ctx);
    if (auto* sf = dynamic_cast<const SyncForStmt*>(s))
        return exprFormAllowed(sf->maxExpr.get(), ctx)
            && exprFormAllowed(sf->iterable.get(), ctx)
            && stmtFormAllowed(sf->body.get(), ctx);
    if (auto* sp = dynamic_cast<const SpawnStmt*>(s)) {
        if (sp->callExpr && !exprFormAllowed(sp->callExpr.get(), ctx)) return false;
        for (auto& a : sp->args)
            if (!exprFormAllowed(a.get(), ctx)) return false;
        for (auto& st : sp->body)
            if (!stmtFormAllowed(st.get(), ctx)) return false;
        return true;
    }
    if (auto* m = dynamic_cast<const MatchStmt*>(s)) {
        if (!exprFormAllowed(m->expr.get(), ctx)) return false;
        for (auto& c : m->cases) {
            if (auto* cb = dynamic_cast<const BlockStmt*>(c.body.get())) {
                if (!stmtFormAllowed(cb, ctx)) return false;
            } else if (c.body && !exprFormAllowed(c.body.get(), ctx)) {
                return false;
            }
        }
        return true;
    }
    if (auto* lk = dynamic_cast<const LockStmt*>(s)) {
        for (auto& le : lk->lockExprs)
            if (!exprFormAllowed(le.get(), ctx)) return false;
        return stmtFormAllowed(lk->body.get(), ctx);
    }
    if (dynamic_cast<const BreakStmt*>(s) || dynamic_cast<const ContinueStmt*>(s))
        return true;
    return false;
}

bool isPortableClosure(const FunExpr& f, const std::set<std::string>& enclosingTypeParams) {
    // 1) 类型标注 + 体内表达式形态（嵌套闭包递归验证）
    ScopeCtx ctx;
    ctx.allowedTypeNames = enclosingTypeParams;
    {
        std::set<std::string> own;
        for (auto& p : f.params) collectGenericRefNames(p.type.get(), own);
        collectGenericRefNames(f.returnType.get(), own);
        for (auto& g : own) ctx.allowedTypeNames.insert(g);
    }
    for (auto& p : f.params) ctx.callableParams.insert(p.name);
    for (auto& p : f.params) {
        if (!isPortableTypeExpr(p.type.get(), ctx.allowedTypeNames)) return false;
        if (p.defaultExpr && !exprFormAllowed(p.defaultExpr.get(), ctx)) return false;
    }
    if (!isPortableTypeExpr(f.returnType.get(), ctx.allowedTypeNames)) return false;
    if (!stmtFormAllowed(f.body.get(), ctx)) return false;

    // 2) 自由名判定（N3 提升的公共收集器）
    //    标识符只允许「闭包自身形参/体内声明（含嵌套闭包形参/声明）」∪ enclosingTypeParams；
    //    外层形参/变量、模块常量/函数等自由名 ⇒ false。
    std::set<std::string> ids;
    IdRefCollector idCol(ids);
    if (f.body) idCol.collectStmt(*f.body);
    for (auto& p : f.params)
        if (p.defaultExpr) idCol.collectExpr(*p.defaultExpr);

    std::set<std::string> declared;
    DeclaredCollector declCol(declared);
    declCol.collectExpr(f);   // 自身形参 + 体内/嵌套闭包声明

    for (const std::string& name : ids) {
        if (declared.contains(name)) continue;
        if (enclosingTypeParams.contains(name)) continue;
        return false;
    }
    return true;
}

// bodyReturnsFunExpr — 逐字搬自 DeclFun.cpp:315-351（不进入嵌套 FunExpr 体）
bool bodyReturnsFunExpr(const Stmt* s) {
    if (!s) return false;
    if (auto* b = dynamic_cast<const BlockStmt*>(s)) {
        return std::ranges::any_of(b->stmts, [](const auto& st) {
            return bodyReturnsFunExpr(st.get());
        });
    }
    if (auto* r = dynamic_cast<const ReturnStmt*>(s))
        return r->expr && dynamic_cast<const FunExpr*>(r->expr.get()) != nullptr;
    if (auto* i = dynamic_cast<const IfStmt*>(s)) {
        if (bodyReturnsFunExpr(i->thenBranch.get())) return true;
        for (const auto& [condition, body] : i->elseIfs)
            if (bodyReturnsFunExpr(body.get())) return true;
        return bodyReturnsFunExpr(i->elseBranch.get());
    }
    if (auto* t = dynamic_cast<const TryCatchStmt*>(s))
        return bodyReturnsFunExpr(t->tryBody.get())
            || bodyReturnsFunExpr(t->catchBody.get());
    if (auto* w = dynamic_cast<const WhileStmt*>(s))
        return bodyReturnsFunExpr(w->body.get());
    if (auto* l = dynamic_cast<const LoopStmt*>(s))
        return bodyReturnsFunExpr(l->body.get());
    if (auto* f = dynamic_cast<const ForStmt*>(s))
        return bodyReturnsFunExpr(f->body.get());
    if (auto* sy = dynamic_cast<const SyncStmt*>(s))
        return bodyReturnsFunExpr(sy->body.get());
    if (auto* lk = dynamic_cast<const LockStmt*>(s))
        return bodyReturnsFunExpr(lk->body.get());
    if (auto* sf = dynamic_cast<const SyncForStmt*>(s))
        return bodyReturnsFunExpr(sf->body.get());
    if (auto* m = dynamic_cast<const MatchStmt*>(s)) {
        return std::ranges::any_of(m->cases, [](const MatchCase& mc) {
            return bodyReturnsFunExpr(dynamic_cast<const Stmt*>(mc.body.get()));
        });
    }
    return false;
}

} // namespace

// ============================================================
// P0-2：默认值可移植性谓词
// ============================================================
bool isPortableDefault(const ASTNode& expr,
                       const std::set<std::string>& enclosingTypeParams) {
    if (dynamic_cast<const IntLiteral*>(&expr) || dynamic_cast<const FloatLiteral*>(&expr)
        || dynamic_cast<const StringLiteral*>(&expr) || dynamic_cast<const BoolLiteral*>(&expr)
        || dynamic_cast<const NoneLiteral*>(&expr))
        return true;
    if (auto* u = dynamic_cast<const UnaryExpr*>(&expr))
        return u->operand && isPortableDefault(*u->operand, enclosingTypeParams);
    if (auto* b = dynamic_cast<const BinaryExpr*>(&expr))
        return b->left && b->right
            && isPortableDefault(*b->left, enclosingTypeParams)
            && isPortableDefault(*b->right, enclosingTypeParams);
    if (auto* c = dynamic_cast<const ConditionalExpr*>(&expr))
        return c->cond && c->thenBranch && c->elseBranch
            && isPortableDefault(*c->cond, enclosingTypeParams)
            && isPortableDefault(*c->thenBranch, enclosingTypeParams)
            && isPortableDefault(*c->elseBranch, enclosingTypeParams);
    if (auto* f = dynamic_cast<const FunExpr*>(&expr))
        return isPortableClosure(*f, enclosingTypeParams);
    // Pipe / MemberAccess / CallExpr / RecordExpr / ListExpr / IndexExpr / AssignExpr /
    // ErrorPropagationExpr / Identifier（顶层）等 → false
    return false;
}

// ============================================================
// B6：F 家族返回分类
// ============================================================
ClosureReturnKind classifyClosureReturn(
    const FunDecl& decl,
    const std::vector<std::string>& tparams,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes) {
    if (!decl.returnType) return ClosureReturnKind::None;
    bool isGenClosureRet = tparams.empty();
    if (isGenClosureRet) {
        std::set<std::string> check;
        collectTParamsForClassify(*decl.returnType, check, aliasTemplateParams, registeredTypes);
        bool isGenericFT =
            (dynamic_cast<const FunctionType*>(decl.returnType.get()) && !check.empty());
        bool isAlias = false;
        if (auto* nt = dynamic_cast<const NamedType*>(decl.returnType.get()))
            isAlias = aliasTemplateParams.contains(nt->name);
        isGenClosureRet = isGenericFT || isAlias;
    }
    if (isGenClosureRet && decl.body) {
        if (bodyReturnsFunExpr(decl.body.get()))
            return ClosureReturnKind::GcUClosure;
        return ClosureReturnKind::AliasTransparent;
    }
    return ClosureReturnKind::None;
}

// ============================================================
// B7：别名分类辅助
// ============================================================
bool isFuncAliasType(const SemType* type) {
    return dynamic_cast<const FuncSemType*>(type) != nullptr;
}

std::vector<std::string> aliasTemplateParamsOf(
    const TypeDecl& decl,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes) {
    if (!decl.type) return {};
    // 枚举从不进入 typeAliasTemplateParams_（genEnumDecl 早返回）
    if (dynamic_cast<const EnumTypeExpr*>(decl.type.get())) return {};
    // 记录类型：decl.typeParams，否则扫字段里的直接 GenericTypeRef（DeclGen.cpp:33-40）
    if (auto* rec = dynamic_cast<const RecordType*>(decl.type.get())) {
        std::vector<std::string> tparams = decl.typeParams;
        if (tparams.empty()) {
            for (const auto& [name, type] : rec->fields) {
                (void)name;
                if (type && dynamic_cast<const GenericTypeRef*>(type.get()))
                    tparams.push_back(dynamic_cast<const GenericTypeRef*>(type.get())->name);
            }
        }
        return tparams;
    }
    // 其它类型：decl.typeParams，否则 collectTParams 口径（DeclGen.cpp:54-64）
    std::vector<std::string> tparams = decl.typeParams;
    if (tparams.empty()) {
        std::set<std::string> tpSet;
        collectTParamsForClassify(*decl.type, tpSet, aliasTemplateParams, registeredTypes);
        tparams.assign(tpSet.begin(), tpSet.end());
    }
    return tparams;
}

// ============================================================
// CodeGen::collectTParams 分类版（DeclTParams.cpp:12-96 同判据）
//   注：CodeGen 版的 interfaceNames_ 排除在本版合并进 registeredTypes.contains：
//   builder 会把用户接口名以 false 放进 registeredTypes。
// ============================================================
void collectTParamsForClassify(
    const TypeExpr& type,
    std::set<std::string>& out,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes) {
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&type)) {
        out.insert(g->name);
        return;
    }
    if (auto* n = dynamic_cast<const NamedType*>(&type)) {
        if (dynamic_cast<const EnumSemType*>(n->inferredType)
            || dynamic_cast<const RecordSemType*>(n->inferredType)
            || dynamic_cast<const InterfaceSemType*>(n->inferredType)) return;
        std::set<std::string> argGen;
        for (auto& a : n->typeArgs)
            if (a) collectTParamsForClassify(*a, argGen, aliasTemplateParams, registeredTypes);
        for (auto& g : argGen) out.insert(g);
        if (const auto aliasIt = aliasTemplateParams.find(n->name);
            aliasIt != aliasTemplateParams.end()) {
            const auto rit = registeredTypes.find(n->name);
            if (const bool isRecord = rit != registeredTypes.end() && rit->second;
                !isRecord && !argGen.empty()) {
                for (auto& tp : aliasIt->second) out.insert(tp);
            }
            return;
        }
        if (n->name == "int" || n->name == "float" || n->name == "bool"
            || n->name == "string" || n->name == "None")
            return;
        bool isBuiltinIface = false;
        for (auto& ai : BuiltinRegistry::get().auraiInterfaces())
            if (ai->name == n->name) { isBuiltinIface = true; break; }
        if (n->typeArgs.empty() && !registeredTypes.contains(n->name)
            && !isBuiltinIface
            && !BuiltinRegistry::get().findType(n->name))
            out.insert(n->name);
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(&type)) {
        if (l->elementType)
            collectTParamsForClassify(*l->elementType, out, aliasTemplateParams, registeredTypes);
        return;
    }
    if (auto* r = dynamic_cast<const RecordType*>(&type)) {
        for (const auto& [name, t] : r->fields) {
            (void)name;
            if (t) collectTParamsForClassify(*t, out, aliasTemplateParams, registeredTypes);
        }
        return;
    }
    if (auto* u = dynamic_cast<const UnionType*>(&type)) {
        for (auto& v : u->types)
            if (v) collectTParamsForClassify(*v, out, aliasTemplateParams, registeredTypes);
        return;
    }
    if (auto* fn = dynamic_cast<const FunctionType*>(&type)) {
        for (auto& p : fn->paramTypes)
            if (p) collectTParamsForClassify(*p, out, aliasTemplateParams, registeredTypes);
        if (fn->returnType)
            collectTParamsForClassify(*fn->returnType, out, aliasTemplateParams, registeredTypes);
        return;
    }
}

namespace {

// 对应 CodeGenerator::collectFnTypeNestedGenerics（DeclTParams.cpp:106-113）
void collectFnTypeNestedGenericsForClassify(
    const TypeExpr& type,
    std::set<std::string>& out,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes) {
    if (auto* fn = dynamic_cast<const FunctionType*>(&type)) {
        for (auto& p : fn->paramTypes)
            if (p) collectTParamsForClassify(*p, out, aliasTemplateParams, registeredTypes);
        if (fn->returnType)
            collectTParamsForClassify(*fn->returnType, out, aliasTemplateParams, registeredTypes);
    }
}

} // namespace

// ============================================================
// CodeGen::collectFunTParams 分类版（DeclTParams.cpp:115-151）
// ============================================================
std::vector<std::string> collectFunTParamsForClassify(
    const FunDecl& decl,
    const std::unordered_map<std::string, std::vector<std::string>>& aliasTemplateParams,
    const std::unordered_map<std::string, bool>& registeredTypes) {
    std::set<std::string> names;

    // plan12 统一方案：若返回泛型闭包，外层函数不模板化，泛型由闭包自身声明
    if (decl.returnType) {
        std::set<std::string> retGen;
        bool retIsGenericFunc = false;
        if (auto* ft = dynamic_cast<const FunctionType*>(decl.returnType.get())) {
            collectTParamsForClassify(*ft, retGen, aliasTemplateParams, registeredTypes);
            retIsGenericFunc = !retGen.empty();
        } else if (auto* nt = dynamic_cast<const NamedType*>(decl.returnType.get())) {
            // 仅函数式类型别名（如 Pipeline<T> = fun(T)->T，非堆类型）跳过模板化
            const auto it = registeredTypes.find(nt->name);
            if (aliasTemplateParams.contains(nt->name)
                && it != registeredTypes.end() && !it->second)  // registered as non-heap
                return {};
        }
        // bug-82：返回泛型函数类型时，若这些泛型名由形参的【函数类型】内部 <> 引入
        // （函数级泛型）-> 必须模板化，不可早退。
        if (retIsGenericFunc) {
            std::set<std::string> fnNestedGen;
            for (auto& p : decl.params)
                if (p.type)
                    collectFnTypeNestedGenericsForClassify(*p.type, fnNestedGen,
                                                            aliasTemplateParams, registeredTypes);
            bool needTemplatize = false;
            for (auto& g : retGen)
                if (fnNestedGen.contains(g)) { needTemplatize = true; break; }
            if (!needTemplatize) return {};   // 闭包自身泛型 -> 原行为
        }
    }

    for (auto& p : decl.params)
        if (p.type)
            collectTParamsForClassify(*p.type, names, aliasTemplateParams, registeredTypes);
    if (decl.returnType)
        collectTParamsForClassify(*decl.returnType, names, aliasTemplateParams, registeredTypes);
    return {names.begin(), names.end()};
}

} // namespace Aura::meta

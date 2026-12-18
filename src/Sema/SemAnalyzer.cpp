#include "SemAnalyzer.h"
#include "BuiltinRegistry.h"
// feature-21 Phase 7（S3）：`~SemAnalyzer()` / make_unique<ct::Evaluator> / `by #f` 需要
// Evaluator 与 TypeIndex 的完整定义（SemAnalyzer.h 只做前置声明，避免循环依赖）。
#include "CompileTime/Evaluator.h"
#include "CompileTime/TypeIndex.h"
// feature-24 批 2（P2-1）：跨模块元数据（影子）
#include "../Metadata/CrossModuleContext.h"
#include "../Metadata/ModuleSummaryBuilder.h"
// feature-24 批 3（P0-2）：导出默认值可移植性谓词
#include "../Metadata/TypeFacts.h"
#include <algorithm>

namespace Aura {

// ============================================================
// 构造 & 主入口
// ============================================================

SemAnalyzer::SemAnalyzer(DiagnosticEngine& diag) : diag_(diag) {}

// feature-21 Phase 7（S3）：`unique_ptr<ct::Evaluator>` 的不完整类型析构必须定义在
// Evaluator 完整类型可见的翻译单元（本文件已 include CompileTime/Evaluator.h）。
SemAnalyzer::~SemAnalyzer() = default;

// ============================================================
// feature-24 批 2（P2-1）：跨模块元数据（影子）
//   · setCrossModule 只保存只读上下文与模块路径，不参与导入/导出（批 3 才切导入）
//   · buildSummary 仅在 Sema 成功后调用；取 xmod 条目里的 ModuleId 交 builder
// ============================================================
void SemAnalyzer::setCrossModule(const meta::CrossModuleContext* ctx, std::string modulePath) {
    xmod_ = ctx;
    modulePath_ = std::move(modulePath);
}

std::unique_ptr<meta::ModuleSummary> SemAnalyzer::buildSummary(const Program& program) const {
    if (!xmod_) return nullptr;
    const meta::ModuleEntry* e = xmod_->entry(modulePath_);
    if (!e) return nullptr;
    return meta::ModuleSummaryBuilder::build(*this, program, e->id, *xmod_);
}

// feature-21 Phase 7（S3）：`by #f` 的编译期依赖注入（索引 + modulePath_ + Evaluator）。
void SemAnalyzer::setComptimeDeps(const ct::DeclIndex* idx, const ct::TypeIndex* ti,
                                  std::string modulePath) {
    ctIndex_   = idx;
    typeIndex_ = ti;
    modulePath_ = std::move(modulePath);              // modulePath_ 是既有成员
    if (idx) {
        // 审查 1.16：Evaluator 必须在这里**创建并注入**，否则 S3 的 evaluator_-> 是空指针
        evaluator_ = std::make_unique<ct::Evaluator>(diag_, *idx, modulePath_, ct::EvalLimits{});
        if (ti) evaluator_->setTypeIndex(ti);
    }
}

bool SemAnalyzer::analyze(const Program& program) {
    registerBuiltinImportAliases(program);
    curProgram_ = &program;
    importDecls_.clear();
    for (auto& d : program.decls)
        if (auto* imp = dynamic_cast<const ImportDecl*>(d.get()))
            importDecls_.push_back(imp);
    // E3（批 E）：先记录本模块**本地定义**的 TypeDecl 名（须在 declareTopLevel 之前——
    //   declareDecl 收集的构造函数要据此避免并入导入类型符号；buildTypeMethods 也要用）。
    localTypeDeclNames_.clear();
    for (auto& d : program.decls) {
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get()))
            localTypeDeclNames_.insert(t->name);
    }
    enumImplIfaceRejected_.clear();   // E5：enum impl 拒绝去重表（每模块 analyze 一次）
    ioSyncDecls_.clear();             // feature-24 批 5：`#Io{ sync = true }` 函数级事实
    // feature-24 批 3（T3）：从 CrossModuleContext 的 ModuleSummary 投影导入
    //   （替换旧的 importExports；旧接口已删除）。导入先于 declareTopLevel，与旧顺序一致。
    if (xmod_) installImports();
    declareTopLevel(program);
    // feature-21 Phase 4a §5.1：挂载字段校验——declare 全遍之后（所有类型名已登记）、
    // check 全遍之前。
    if (metaMounts_) checkMetaMounts();
    // feature-21 Phase 7 §2.1.6：`where` 结构校验（declare 全遍之后 ⇒ typeParams /
    // recordImplIfaces_ 均已就绪；check 全遍之前）。
    for (auto& d : program.decls) if (d) checkGenericWhere(*d);
    checkComptimeWhere(program);      // 2.1.7
    checkProgram(program);
    // 第 3 遍：feature-14 P3 —— 调用图 + spawn 函数级可达性判定
    // （必须在 checkProgram 之后：判定依赖第 2 遍跑完的 inferredType / 符号表；
    //  同时 checkSpawnStmt 的 E018 词法判定已退役，改由本遍统一报错）
    applySpawnReachability(program);
    // feature-24 批 3（P0-2）：导出默认值可移植性检查（CT 展开之后；N4 导出谓词同式）
    checkExportedDefaults(program);
    curProgram_ = nullptr;
    return !diag_.hasErrors();
}

// ============================================================
// 错误记录
// ============================================================

void SemAnalyzer::error(const ASTNode& node, const std::string& msg) {
    diag_.error(node, msg);
}

void SemAnalyzer::error(const ASTNode& node, const std::string& msg, const std::string& hint) {
    diag_.error(node, msg, hint);
}

void SemAnalyzer::error(const ASTNode& node, DiagCode code, const std::string& msg, const std::string& hint) {
    diag_.error(node, code, msg, hint);
}

void SemAnalyzer::error(int line, int col, const std::string& msg) {
    diag_.error(line, col, msg);
}

void SemAnalyzer::error(int line, int col, DiagCode code, const std::string& msg, const std::string& hint) {
    diag_.error(line, col, code, msg, hint);
}

namespace {
// 深拷贝一份方法签名（MethodSig 含 unique_ptr 成员，不能直接拷贝）
InterfaceSemType::MethodSig cloneMethodSig(const InterfaceSemType::MethodSig& s) {
    InterfaceSemType::MethodSig n;
    n.name = s.name;
    for (auto& p : s.paramTypes) n.paramTypes.push_back(p ? p->clone() : nullptr);
    n.returnType = s.returnType ? s.returnType->clone() : nullptr;
    n.throws = s.throws;
    n.hasDefault = s.hasDefault;
    n.hasCppImpl = s.hasCppImpl;
    n.defaultCount = s.defaultCount;
    n.where = s.where;   // feature-21 Phase 7：跨模块 where 必须随深拷贝带走
    return n;
}
} // namespace

// ============================================================
// 调度
// ============================================================

void SemAnalyzer::checkProgram(const Program& program) {
    for (auto& d : program.decls) {
        if (d) checkDecl(*d);
    }
}

void SemAnalyzer::checkDecl(const Decl& decl) {
    // 普通函数里出现 `#T` 参数 ⇒ 报错（否则 CodeGen 会产出非法 C++ 标识符）
    if (auto* nf = dynamic_cast<const FunDecl*>(&decl); nf && !nf->isComptime) {
        for (auto& p : nf->params) {
            if (!p.name.empty() && p.name.front() == '#') {
                error(decl, "type parameters are only allowed in compile-time functions");
                return;
            }
        }
    }
    // feature-21：编译期声明不进运行期 Sema（守卫必须在早退之前）
    if (isComptimeDecl(decl)) return;
    // 模块级 let/const：解析器允许但 Sema/CodeGen 未实现全局变量，
    // 静默丢弃会让用户代码无声失效 → 报干净错误而不是被忽略
    if (dynamic_cast<const LetDecl*>(&decl)) {
        error(decl, "module-level 'let' declarations are not supported; declare variables inside a function");
        return;
    }
    if (dynamic_cast<const ConstDecl*>(&decl)) {
        error(decl, "module-level 'const' declarations are not supported; declare constants inside a function");
        return;
    }
    if (auto* f = dynamic_cast<const FunDecl*>(&decl)) {
        checkFunBody(*f);
    } else if (auto* m = dynamic_cast<const MethodDecl*>(&decl)) {
        checkMethodBody(*m);
    } else if (auto* i = dynamic_cast<const InterfaceDecl*>(&decl)) {
        // 接口默认方法体检查（v1）：self 类型 = 接口自身（InterfaceSemType），
        // 方法签名由接口方法集提供；返回类型与声明一致
        for (auto& m : i->methods) {
            if (!m.defaultBody) continue;
            loopDepth_ = 0;
            symtab_.enterScope(ScopeKind::Function);
            // 泛型参数注册（方法签名可能引用 T，如 cmp(other: T)）
            for (auto& tp : i->typeParams) {
                Symbol tpSym;
                tpSym.kind = SymKind::GenericParam;
                tpSym.name = tp;
                symtab_.define(std::move(tpSym));
            }
            {
                Symbol sym;
                sym.kind = SymKind::Parameter;
                sym.name = "self";
                sym.type = resolveNamedType(i->name);
                symtab_.define(std::move(sym));
            }
            for (auto& p : m.params) {
                Symbol sym;
                sym.kind = SymKind::Parameter;
                sym.name = p.name;
                sym.type = p.type ? resolveType(*p.type) : ErrorSemType::make();
                symtab_.define(std::move(sym));
            }
            auto retType = m.returnType ? resolveType(*m.returnType) : nullptr;
            FnCtxGuard fc(*this, retType ? retType->clone() : nullptr, m.throws);
            checkBlock(*m.defaultBody);
            symtab_.exitScope();
        }
        return;
    }
    // TypeDecl / ImportDecl 不需要体检查
}

void SemAnalyzer::checkStmt(const Stmt& stmt) {
    // feature-21 Phase 6（§2.15）：`CodeSpliceStmt` 由 ExpandConst 产出、AnnotatePass
    // 求值后原地铺开；走到 Sema 说明未被解析 ⇒ 兜底报内部错误，避免静默通过。
    if (dynamic_cast<const CodeSpliceStmt*>(&stmt)) {
        error(stmt, "internal error: unresolved code splice");
        return;
    }
    if (auto* b = dynamic_cast<const BlockStmt*>(&stmt))        { checkBlock(*b);       return; }
    if (auto* l = dynamic_cast<const LetDecl*>(&stmt))          { checkLetDecl(*l);     return; }
    if (auto* c = dynamic_cast<const ConstDecl*>(&stmt))        { checkConstDecl(*c);   return; }
    if (auto* r = dynamic_cast<const ReturnStmt*>(&stmt))       { checkReturnStmt(*r);  return; }
    if (auto* t = dynamic_cast<const ThrowStmt*>(&stmt))        { checkThrowStmt(*t);   return; }
    if (auto* i = dynamic_cast<const IfStmt*>(&stmt))           { checkIfStmt(*i);      return; }
    if (auto* w = dynamic_cast<const WhileStmt*>(&stmt))        { checkWhileStmt(*w);   return; }
    if (auto* f = dynamic_cast<const ForStmt*>(&stmt))          { checkForStmt(*f);     return; }
    if (auto* o = dynamic_cast<const LoopStmt*>(&stmt))         { checkLoopStmt(*o);    return; }
    if (auto* m = dynamic_cast<const MatchStmt*>(&stmt))        { checkMatchStmt(*m);   return; }
    if (auto* t = dynamic_cast<const TryCatchStmt*>(&stmt))     { checkTryCatchStmt(*t);return; }
    if (auto* s = dynamic_cast<const SyncStmt*>(&stmt))         { checkSyncStmt(*s);    return; }
    if (auto* sf = dynamic_cast<const SyncForStmt*>(&stmt))     { checkSyncForStmt(*sf);return; }
    if (auto* p = dynamic_cast<const SpawnStmt*>(&stmt))        { checkSpawnStmt(*p);   return; }
    if (auto* l = dynamic_cast<const LockStmt*>(&stmt))         { checkLockStmt(*l);    return; }
    if (auto* e = dynamic_cast<const ExprStmt*>(&stmt))         { checkExprStmt(*e);    return; }
    if (auto* br = dynamic_cast<const BreakStmt*>(&stmt)) {
        if (loopDepth_ == 0) error(*br, "'break' outside of loop");
        if (inLockBlock_) error(*br, "cannot break out of lock block");
        if (!syncBoundaryStack_.empty()
            && loopDepth_ <= syncBoundaryStack_.back().loopDepthAtEntry)
            error(*br, "cannot break out of " + syncBoundaryStack_.back().kind + " block");
        return;
    }
    if (auto* co = dynamic_cast<const ContinueStmt*>(&stmt)) {
        if (loopDepth_ == 0) error(*co, "'continue' outside of loop");
        if (inLockBlock_) error(*co, "cannot continue out of lock block");
        if (!syncBoundaryStack_.empty()
            && loopDepth_ <= syncBoundaryStack_.back().loopDepthAtEntry)
            error(*co, "cannot continue out of " + syncBoundaryStack_.back().kind + " block");
        return;
    }
}

// ============================================================
// 跨模块导入/导出（Phase A）
// ============================================================

// feature-13 C0-5 (2026-09-17): `import <builtin> as <alias>` support.
//
// Builtin modules (`import path` / `import math`) are not registered in the
// symbol table: `inferMethodCall` resolves `<module>.<fn>` straight from
// BuiltinRegistry, keyed by the literal declaration name in `builtins/*.aurai`
// (e.g. "path.new", "math.sqrt"). An alias therefore produced
// `undefined identifier 'p'` because nothing translated `p` back to `path`.
//
// This collects the translation table. Only aliases whose target is a real
// builtin module (per BuiltinRegistry::hasModulePrefix) are recorded;
// `import foo as f` for an unknown module is left alone so the downstream
// diagnostics stay unchanged.
void SemAnalyzer::registerBuiltinImportAliases(const Program& program) {
    for (auto& d : program.decls) {
        if (!d) continue;
        auto* imp = dynamic_cast<const ImportDecl*>(d.get());
        if (!imp) continue;
        if (!imp->isBuiltin || imp->alias.empty()) continue;
        if (!BuiltinRegistry::get().hasModulePrefix(imp->path)) continue;
        builtinModuleAliases_[imp->alias] = imp->path;
    }
}

// 构建 FuncExport（extractExports 辅助）：params 深拷贝 + 返回类型 + throws
static FuncExport buildFuncExport(const std::vector<SymParam>& params,
                                  const SemType* returnType, bool throws) {
    FuncExport fe;
    for (auto& p : params) {
        SymParam sp;
        sp.name = p.name;
        sp.type = p.type ? p.type->clone() : nullptr;
        if (p.defaultExpr) { sp.defaultExpr = p.defaultExpr->clone(); sp.hasDefault = true; }
        fe.params.push_back(std::move(sp));
    }
    fe.returnType = returnType ? returnType->clone() : ErrorSemType::make();
    fe.throws     = throws;
    return fe;
}

ModuleExports SemAnalyzer::extractExports() const {
    ModuleExports e;
    for (auto& scope : symtab_.allScopes()) {
        if (scope->kind() != ScopeKind::Global) continue;
        scope->forEach([&](const std::string& name, const Symbol& sym) {
            if (sym.isImported) return;               // import 不透传（C6-1）
            if (hasAnyPub_ && !sym.isPublic) return;  // 模块级策略：有 pub 仅导出带 pub 的（C6-2）
            switch (sym.kind) {
                case SymKind::TypeAlias:
                    e.types[name] = sym.type ? sym.type->clone() : ErrorSemType::make();
                    e.typeWhere[name] = sym.where;             // feature-21 P8（P1-8）：类型侧 where
                    e.typeParams[name] = sym.typeParams;       // P8：跨模块泛型实参替换/where 检查所需
                    // ctorDeclared：无参构造函数 ctorParams 为空，不能用 !empty() 判断
                    if (sym.ctorDeclared) {
                        const SemType* ctorRet = sym.ctorReturnType ? sym.ctorReturnType.get()
                                                 : sym.type.get();
                        e.ctors[name] = buildFuncExport(sym.ctorParams, ctorRet, sym.throws);
                        e.ctors[name].where = sym.where;   // feature-21 Phase 7（S4）：跨模块约束
                    }
                    break;
                case SymKind::Function:
                    e.funcs[name] = buildFuncExport(sym.params, sym.type.get(), sym.throws);
                    e.funcs[name].where = sym.where;       // feature-21 Phase 7（S4）：跨模块约束
                    // bug-159：导出「接口形参表」—— 跨模块调用点装箱决策的**唯一数据源**。
                    //   口径与 CodeGen 本地填充（DeclFun.cpp 的 fnInterfaceParams_：形参类型
                    //   是用户接口或内置接口即登记）逐字同构；这里用已解析的 SemType 判据
                    //   （`InterfaceSemType`），二者覆盖同一集合（用户接口与 interfaces.aurai
                    //   的内置接口 resolveType 后都是 InterfaceSemType）。
                    //   ⚠️ 只登记**接口**形参，其它形参形态一律不进表。
                    for (size_t pi = 0; pi < sym.params.size(); ++pi) {
                        const SemType* pt = sym.params[pi].type.get();
                        if (const auto* it = dynamic_cast<const InterfaceSemType*>(pt))
                            e.funcIfaceParams[name].emplace_back(pi, it->name);
                    }
                    break;
                case SymKind::Interface: {
                    // bug-147 遗留（接口类型名）：接口也必须随模块导出。
                    //   原实现只有 `TypeAlias` / `Function` 两个 case + `default: break` ⇒
                    //   `SymKind::Interface` 从未进入 `ModuleExports::types` ⇒ 导入侧
                    //   `let s: Shape` 报 `undefined type 'Shape'`（Sema 层面就缺）。
                    // 表示形态：接口符号的 `type` **恒为空**（`declareInterface` 只填
                    //   kind/name/isPublic/typeParams/where/interfaceMethods，见
                    //   TypeResolver.cpp:442-465）⇒ 这里**现造** InterfaceSemType，方法签名
                    //   按本文件下面 `methods` 段的同一口径深拷贝（`cloneMethodSig`），
                    //   否则导出表里的 MethodSig 会与符号表共享 unique_ptr 成员 ⇒ double free。
                    auto iface = std::make_unique<InterfaceSemType>();
                    iface->name = name;
                    for (auto& ms : sym.interfaceMethods)
                        iface->methods.push_back(cloneMethodSig(ms));
                    e.types[name] = std::move(iface);
                    e.typeWhere[name] = sym.where;      // 接口 own 的 where 一并带出
                    e.typeParams[name] = sym.typeParams;
                    break;
                }
                default: break;
            }
        });
        break;
    }
    // 导出 record 方法：对每个导出的 record 类型，按 canonicalName 从 typeMethods_
    // 取出方法签名（key 用本地未限定 canonicalName；导入侧 importExports 再限定）。
    // 注意须先 cloneMethodSig 深拷贝——typeMethods_ 与导出表生命周期不同。
    for (auto& [name, type] : e.types) {
        std::string key;
        if (auto* rec = dynamic_cast<const RecordSemType*>(type.get())) {
            if (rec->canonicalName.empty()) continue;
            key = rec->canonicalName;
        } else if (auto* en = dynamic_cast<const EnumSemType*>(type.get())) {
            if (en->canonicalName.empty()) continue;
            key = en->canonicalName;
        } else {
            continue;   // 联合/函数/list 等无名类型
        }
        auto it = typeMethods_.find(key);
        if (it == typeMethods_.end()) continue;
        std::vector<InterfaceSemType::MethodSig> sigs;
        sigs.reserve(it->second.size());
        for (auto& s : it->second) {
            // bug-160：方法侧接口形参表（键 `<Rec>.<method>`，与 CodeGen 的
            //   `recvTypeKey + "." + e.method` 对齐）。判据与 bug-159 的函数侧同款
            //   （已解析 SemType 是 `InterfaceSemType`），也与本地填充
            //   `DeclFun.cpp` 的 `regIface(methodInterfaceParams_, receiverType + "." + name)` 同口径。
            for (size_t pi = 0; pi < s.paramTypes.size(); ++pi)
                if (const auto* ift = dynamic_cast<const InterfaceSemType*>(s.paramTypes[pi].get()))
                    e.methodIfaceParams[key + "." + s.name].emplace_back(pi, ift->name);
            sigs.push_back(cloneMethodSig(s));
        }
        e.methods[key] = std::move(sigs);
    }
    // feature-21 P8（P1-8/P0-4）：显式 impl 随模块导出（跨模块 `where { T impl I }` 判定用）。
    // feature-24 批 3（T4.4）：Sema 内部表已迁到 SymbolKey（记录键 + Interface 键），
    //   旧 CodeGen 的 ModuleExports::impls 仍是字符串形状 ⇒ 在这里显式转回：
    //   · 记录键：本地 → key.name；导入 → 按本模块 import 边还原 alias::name / 裸 name；
    //     多别名/同名多条 import ⇒ 按**每条边**各产一份（与旧 importExports 逐 alias 注入
    //     的 qkey 集合逐字同构，避免旧 CodeGen 多别名 importedImpls 键漂移）。
    //   · 接口键：本地/内置 → name；导入别名 → alias + "." + name；非别名 → name；
    //     找不到边 → name。
    for (const auto& [recKey, refs] : recordImplIfaces_) {
        std::vector<std::string> recSpellings;
        if (recKey.modulePath == modulePath_ || recKey.modulePath == "builtin:interfaces") {
            recSpellings.push_back(recKey.name);
        } else {
            if (xmod_) {
                for (const auto& edge : xmod_->importsOf(modulePath_)) {
                    if (edge.isBuiltin || edge.targetPath != recKey.modulePath) continue;
                    recSpellings.push_back(meta::SymbolSpeller::colon(edge.alias, recKey.name));
                }
            }
            if (recSpellings.empty()) recSpellings.push_back(recKey.name);
            std::sort(recSpellings.begin(), recSpellings.end());
            recSpellings.erase(std::unique(recSpellings.begin(), recSpellings.end()),
                               recSpellings.end());
        }
        for (const std::string& rs : recSpellings) {
            auto& dst = e.impls[rs];
            for (const ImplRef& r : refs)
                dst.push_back(ImplRec{displayTypeKey(r.iface, /*dotSep=*/true), r.implDecl});
        }
    }
    return e;
}

// ============================================================
// feature-21 Phase 7：`where` 的结构校验（change.md §2.1.6 / §2.1.7）
// ============================================================

// feature-21 Phase 7：`where` 的结构校验（不依赖 Evaluator/DeclIndex）。
// 注意：目标集合读 **Parser 之后** 的 decl.typeParams —— bug-126 会把返回类型里的
//      自由单大写字母（T/U…）自动追加进来，只看显式 `<>` 会误杀 make_mapper。
// ---- 辅助：收集类型表达式里的 GenericTypeRef 名（MethodDecl 无 typeParams 字段）----
static void collectGenericRefsFromType(const TypeExpr* t, std::set<std::string>& out) {
    if (!t) return;
    if (auto* g = dynamic_cast<const GenericTypeRef*>(t)) { out.insert(g->name); return; }
    if (auto* n = dynamic_cast<const NamedType*>(t)) {
        for (const auto& a : n->typeArgs) collectGenericRefsFromType(a.get(), out);
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(t))  { collectGenericRefsFromType(l->elementType.get(), out); return; }
    if (auto* u = dynamic_cast<const UnionType*>(t)) { for (const auto& v : u->types) collectGenericRefsFromType(v.get(), out); return; }
    if (auto* f = dynamic_cast<const FunctionType*>(t)) {
        for (const auto& p : f->paramTypes) collectGenericRefsFromType(p.get(), out);
        collectGenericRefsFromType(f->returnType.get(), out);
        return;
    }
}

// ---- 辅助：某声明「已引入的类型参数」集合（Parser 之后的最终状态）----
// 终审 P0-1：旧式 `<T>` **不写入 decl->typeParams**（TypeParser.cpp:42-50 直接产 GenericTypeRef）
// ⇒ 必须扫 params/return；MethodDecl 无 typeParams 字段 ⇒ 只能靠 receiverTypeArgs + 类型扫描。
// 终审 P2-11 建议：优先复用既有的 `forEachGenericRef`（SemAnalyzer.h:213 / DeclChecker.cpp:59-90），
// 它已覆盖 RecordType/TupleTypeExpr 全部分支；本函数保留仅作对外壳。
void SemAnalyzer::collectDeclTypeParams(const Decl& decl, std::set<std::string>& out) const {
    if (auto* f = dynamic_cast<const FunDecl*>(&decl)) {
        out.insert(f->typeParams.begin(), f->typeParams.end());
        for (const auto& p : f->params) collectGenericRefsFromType(p.type.get(), out);   // 旧式 <T>
        collectGenericRefsFromType(f->returnType.get(), out);
        return;
    }
    if (auto* t = dynamic_cast<const TypeDecl*>(&decl)) {
        out.insert(t->typeParams.begin(), t->typeParams.end()); return;
    }
    if (auto* i = dynamic_cast<const InterfaceDecl*>(&decl)) {
        out.insert(i->typeParams.begin(), i->typeParams.end()); return;
    }
    if (auto* mt = dynamic_cast<const MetaTypeDecl*>(&decl)) {
        out.insert(mt->typeParams.begin(), mt->typeParams.end()); return;
    }
    if (auto* m = dynamic_cast<const MethodDecl*>(&decl)) {
        out.insert(m->receiverTypeArgs.begin(), m->receiverTypeArgs.end());      // Stack<T> 的 T
        for (const auto& p : m->params) collectGenericRefsFromType(p.type.get(), out);
        collectGenericRefsFromType(m->returnType.get(), out);
    }
}

// ---- 辅助：接口名存在性（身份解析；接口经 declareInterface 注册为 SymKind::Interface）----
// feature-24 批 3.5（裁定 ①）：`where { T impl lib.Shape }` 的限定接口名经身份键归一：
//   · 内置接口键 → 符号表 Interface（兜底 BuiltinRegistry 名单）；
//   · 本地键 → symtab_.lookupGlobal(key.name) 为 Interface；
//   · 导入键（别名/裸名/模块名限定）→ xmod_ 目标 summary 的 TypeFact 为 Interface。
// 解析失败（未知限定名如 lib.Nope）→ false → 现有 `unknown interface '...' in 'where'`。
bool SemAnalyzer::isInterfaceName(const std::string& name) const {
    auto key = resolveTypeKey(name);
    if (!key) return false;
    if (key->modulePath == "builtin:interfaces") {
        if (const Symbol* s = symtab_.lookupGlobal(key->name))
            return s->kind == SymKind::Interface;
        return isBuiltinIfaceName(key->name);
    }
    if (key->modulePath == modulePath_) {
        const Symbol* s = symtab_.lookupGlobal(key->name);
        return s && s->kind == SymKind::Interface;
    }
    if (!xmod_) return false;
    const meta::ModuleSummary* sum = xmod_->summary(key->modulePath);
    if (!sum) return false;
    const meta::TypeFact* tf = sum->type(key->name);
    return tf && tf->kind == meta::TypeFact::Kind::Interface;
}

// ---- 前三条校验（结构）；allowSelf=false 用于 `#fun`/`#type` ----
void SemAnalyzer::checkWhereTargets(const Decl& decl, bool allowSelf) {
    if (!decl.where) return;
    std::set<std::string> declared;
    collectDeclTypeParams(decl, declared);

    std::function<void(const Bound&)> checkBoundNames = [&](const Bound& b) {
        if (b.kind == Bound::Kind::Impl && !isInterfaceName(b.name))
            error(decl, "unknown interface '" + b.name + "' in 'where'");
        if (b.kind == Bound::Kind::Pack)
            for (const auto& sub : b.pack) checkBoundNames(sub);
    };

    for (const auto& item : decl.where->items) {
        if (item.target == "Self") {
            if (!allowSelf) error(decl, "'Self' is only allowed in method 'where' clauses");
            continue;                                   // Self 的约束检查在 checkGenericWhere 第 4 条
        }
        if (!declared.count(item.target)) {
            error(decl, "'" + item.target + "' is not a type parameter of this declaration");
            continue;
        }
        if (item.hasBound) checkBoundNames(item.bound);  // ← bound 是**值**（Stmt.h:382-386）
    }
}

// ---- `where` 完整校验：结构 + `Self` 声明期约束 ----
void SemAnalyzer::checkGenericWhere(const Decl& decl) {
    if (isComptimeDecl(decl)) return;      // P1-2.1：`#fun`/`#type` 交 checkComptimeWhere，避免重复报错
    if (!decl.where) return;

    const bool isMethod = dynamic_cast<const MethodDecl*>(&decl) != nullptr;
    checkWhereTargets(decl, isMethod);
    if (!isMethod) return;

    // 第 4 条：`Self` 的声明期约束（仅方法、仅 impl 界）
    const std::string selfTarget = resolveSelfTarget(decl);
    for (const auto& item : decl.where->items) {
        if (item.target != "Self") continue;
        if (selfTarget.empty()) {
            error(decl, "generic receiver is not supported in 'where { Self ... }' (Phase 7)");
            break;
        }
        std::function<void(const Bound&)> checkImpl = [&](const Bound& b) {
            if (b.kind == Bound::Kind::Impl && isInterfaceName(b.name) && !implHas(selfTarget, b.name))
                error(decl, "'" + selfTarget + "' does not implement '" + b.name + "'");
            if (b.kind == Bound::Kind::Pack)
                for (const auto& sub : b.pack) checkImpl(sub);
        };
        if (item.hasBound) checkImpl(item.bound);
    }
}

// Self → 方法所属类型（非泛型 receiver 才返回名字）
std::string SemAnalyzer::resolveSelfTarget(const Decl& decl) const {
    const auto* m = dynamic_cast<const MethodDecl*>(&decl);
    if (!m) return {};
    if (!m->receiverTypeArgs.empty()) return {};     // 泛型 receiver 不支持（Q2）
    return m->receiverType;                          // 跨模块带限定名时与 recordTypeKey 的一致性见 §5-11
}

// ============================================================
// feature-21 Phase 7：泛型约束的实例化检查（where 求值）
// ============================================================

// 对一个 where 子句求值（genericMap = 类型参数 → 实际 SemType）。
// 返回 false = 不满足（quiet=false 时已报错）。Pack 内部 AND。
// feature-21 P8 阶段 6 补批（B4/F27）：quiet=true 时**不产生诊断**（`inferCallableCall`
//   多签名分支用「满足 / 不满足」筛选候选，失败只排除候选、不报错）。
bool SemAnalyzer::evaluateWhere(const WhereClause& where,
                                const std::map<std::string, std::unique_ptr<SemType>>& genericMap,
                                const ASTNode& at, bool quiet) {
    bool ok = true;
    for (const auto& item : where.items) {
        auto it = genericMap.find(item.target);
        // 审查 P1-2.3：目标未推断出（未使用的类型参数 / 默认参数）时**跳过**，
        // 这类情况由既有的 cannot infer 诊断兜底，where 不重复报
        if (it == genericMap.end() || !it->second) continue;
        // 泛型上下文（如 `Grid<T>` 出现在泛型声明里）：实参是**未物化**的泛型变量，
        // 本阶段无法判定 → 跳过（宁漏勿误报）。判据与 collectGenericMapping 同源
        // （GenericSubstitution.cpp:324）：真泛型变量的 resolvedName 恒为空；
        // resolvedName 非空 = 已物化的内置泛型（`Iterator<string>` 等），照常检查。
        if (auto* g = dynamic_cast<const GenericSemType*>(it->second.get());
            g && g->resolvedName.empty()) continue;
        if (!item.hasBound) continue;                           // 审查 1.1：hasBound 是标志，bound 是值
        ok = evaluateBound(item.bound, *it->second, item.target, at, &genericMap, quiet) && ok;
    }
    return ok;
}

// 从 DeclIndex 查 `#fun` 声明（签名以 src/CompileTime/DeclIndex.h 实测为准）
const FunDecl* SemAnalyzer::lookupComptimeFun(const std::string& name) const {
    if (!ctIndex_) return nullptr;
    bool amb = false;
    const ct::FunInfo* fi = ctIndex_->fun(name, modulePath_, &amb);
    if (amb || !fi || !fi->isComptime) return nullptr;
    return fi->decl;
}

// feature-21 Phase 7：调用 `by #f` 谓词（收 #reflect.Type，返 bool）。
// `callMountPredicate` 的 bool 校验失败以 `ct::EvalFailure` 抛出（Evaluator.h:224），
// 这里就地转成 Sema 诊断（否则异常会逃出 analyze）。谓词返回 false 不是异常，由调用方报错。
bool SemAnalyzer::callTypePredicate(const FunDecl& pred, const SemType& concrete, const ASTNode& at,
                                    bool quiet) {
    if (!evaluator_) return true;                       // 未注入 ⇒ 保守放行（S3 前）
    const std::string name = semTypeDisplayName(concrete);   // 审查 1.2：typeNameOf 不存在
    const std::string kind = semTypeKind(concrete);          // 同上
    // 审查 1.14：TypeIndex::find 返回 const TypeEntry*，不是整数
    const ct::TypeEntry* e = typeIndex_ ? typeIndex_->find(name, modulePath_) : nullptr;
    const std::uint32_t id = e ? e->id : 0;
    ct::Value view = evaluator_->makeReflectTypeView(name, kind, id);   // 审查 1.15：Aura 内要 ct::
    try {
        return evaluator_->callMountPredicate(pred, {}, view, at);
    } catch (const ct::EvalFailure& f) {
        // 唯一 bool 校验点：`'by #f' predicate must return bool`（原样转诊断）
        // feature-21 P8 阶段 6 补批（B4/F27）：quiet ⇒ 只判「不满足」，不转诊断
        if (!quiet) error(at, f.message);
        return false;
    }
}

bool SemAnalyzer::evaluateBound(const Bound& b, const SemType& concrete,
                                const std::string& target, const ASTNode& at,
                                const std::map<std::string, std::unique_ptr<SemType>>* genericMap,
                                bool quiet) {
    switch (b.kind) {
        case Bound::Kind::Impl: {
            // 约束侧的实参先 resolveType 成 SemType（生命周期：resolved 容器保证存活）
            std::vector<std::unique_ptr<SemType>> resolved;
            std::vector<const SemType*> argPtrs;
            for (const auto& te : b.implArgs) {
                if (!te) continue;
                // feature-21 P8（T50b）：约束实参里的泛型形参（`Comparable<T>` 的 T）先按
                //   genericMap 代入。跨模块时该 T 是依赖模块的 GenericParam，本模块符号表
                //   没有它 ⇒ 直接 resolveType 会误报 undefined type 'T'。
                if (genericMap) {
                    const std::string* pname = nullptr;
                    if (auto* nt = dynamic_cast<const NamedType*>(te.get());
                        nt && nt->namespacePrefix.empty() && nt->typeArgs.empty())
                        pname = &nt->name;
                    else if (auto* gt = dynamic_cast<const GenericTypeRef*>(te.get()))
                        pname = &gt->name;
                    if (pname) {
                        auto mit = genericMap->find(*pname);
                        if (mit != genericMap->end() && mit->second) {
                            resolved.push_back(mit->second->clone());
                            argPtrs.push_back(resolved.back().get());
                            continue;
                        }
                    }
                }
                resolved.push_back(resolveType(*te));          // 存容器保证存活
                argPtrs.push_back(resolved.back().get());
            }
            if (!implHas(concrete, b.name, argPtrs)) {
                // feature-21 P8 阶段 6 补批（B4/F27）：quiet ⇒ 只判「不满足」不报诊断
                if (!quiet)
                    error(at, "'" + semTypeDisplayName(concrete) + "' does not implement '" + b.name + "'"
                              + " (required by 'where { " + target + " ... }')");
                return false;
            }
            return true;
        }
        case Bound::Kind::Pack: {
            bool ok = true;
            for (const auto& sub : b.pack)
                ok = evaluateBound(sub, concrete, target, at, genericMap, quiet) && ok;
            return ok;
        }
        case Bound::Kind::By: {
            // 审查 1.16：DeclIndex 的查询 API 以实测为准（plan 的 `index_.fun(name, modulePath_)` 未核实）
            const FunDecl* f = lookupComptimeFun(b.name);
            if (!f) {
                if (!quiet) error(at, "unknown compile-time function '#" + b.name + "'");
                return false;
            }
            const int before = diag_.errorCount();
            if (!callTypePredicate(*f, concrete, at, quiet)) {
                // 谓词抛 EvalFailure（如返回非 bool）时 callTypePredicate 已转诊断 ⇒ 不重复报
                if (!quiet && diag_.errorCount() == before) {
                    error(at, "constraint 'by #" + b.name + "' returned false for '"
                              + semTypeDisplayName(concrete) + "'");
                }
                return false;
            }
            return true;
        }
        case Bound::Kind::Throws:   // `#where` 的 throws 界（本阶段不在实例化点求值）
            return true;
    }
    return true;
}

// 显示名（诊断文案）：record/enum 取 canonicalName，泛型变量取 name，其余走 toString
std::string SemAnalyzer::semTypeDisplayName(const SemType& t) const {
    if (auto* r = dynamic_cast<const RecordSemType*>(&t))  return r->canonicalName;
    if (auto* e = dynamic_cast<const EnumSemType*>(&t))    return e->canonicalName;
    if (auto* g = dynamic_cast<const GenericSemType*>(&t)) return g->name;
    return t.toString();   // 内置标量（R-S2-3：实际输出需实测；测试不断言具体类型名）
}

// 供 `#reflect.Type` 视图的 kind 字段：record/prim/array/optional/interface/generic
std::string SemAnalyzer::semTypeKind(const SemType& t) const {
    if (dynamic_cast<const RecordSemType*>(&t))      return "record";
    if (dynamic_cast<const EnumSemType*>(&t))        return "enum";
    if (dynamic_cast<const ListSemType*>(&t))        return "array";
    if (dynamic_cast<const OptionalSemType*>(&t))    return "optional";
    if (dynamic_cast<const InterfaceSemType*>(&t))   return "interface";
    if (dynamic_cast<const GenericSemType*>(&t))     return "generic";
    return "prim";                                   // int/float/bool/string
}

// `#fun` / `#type` 是 isComptimeDecl，不走 declareTopLevel ⇒ 单独遍历，只做前三条校验。
void SemAnalyzer::checkComptimeWhere(const Program& program) {
    for (auto& d : program.decls) {
        if (!d || !isComptimeDecl(*d)) continue;
        checkWhereTargets(*d, /*allowSelf=*/false);
    }
}

// ============================================================
// feature-24 批 3（P0-2）：导出默认值的可移植性检查
//   · 在 analyze() 末尾（CT 展开之后）调用；导出谓词与 ModuleSummary::isExported 同式
//     （isExportedSymbol：!hasAnyPub_ || isPublic）。
//   · 覆盖：导出函数 / 导出方法 / 导出构造器 / 导出接口的方法参数默认值。
//   · 任一默认值非可移植 ⇒ 该默认值表达式处一条诊断（文案 + hint）。
//   · 本地非导出符号的默认值不受限。
//   · enclosingTypeParams：函数/方法自己的泛型（显式 typeParams + 旧式 <T> 推断 +
//     参数/返回 FunctionType 内的隐式泛型名）；方法/构造器另加 receiver 泛型实参。
// ============================================================
void SemAnalyzer::checkExportedDefaults(const Program& program) {
    auto reportBadDefault = [&](const ASTNode& expr, const std::string& name) {
        error(expr,
              "default value of exported '" + name + "' must be portable across modules "
              "(literal, foldable constant expression, or self-contained closure)",
              "cross-module default values cannot reference names local to the declaring module; pass the argument explicitly at the call site");
    };
    // 隐式函数类型泛型名收集（`fun(T) -> T` 里的裸 T）：与 registerFuncTypeGenerics
    // 同判据（无实参、无命名空间前缀、非内置类型、非已声明 TypeAlias/Interface），
    // 区别是这里只收集名字、不改符号表（把函数声明里的隐式泛型计入 enclosing 集合）。
    auto addImplicitFnGenerics = [&](const TypeExpr* t, std::set<std::string>& out) {
        std::function<void(const TypeExpr*)> visit = [&](const TypeExpr* e) {
            if (!e) return;
            if (auto* fn = dynamic_cast<const FunctionType*>(e)) {
                for (const auto& p : fn->paramTypes) visit(p.get());
                visit(fn->returnType.get());
                return;
            }
            if (auto* n = dynamic_cast<const NamedType*>(e)) {
                if (!n->typeArgs.empty()) {
                    for (const auto& a : n->typeArgs) visit(a.get());
                    return;
                }
                if (!n->namespacePrefix.empty()) return;
                if (BuiltinRegistry::get().findType(n->name)) return;
                if (const Symbol* s = symtab_.lookup(n->name);
                    s && (s->kind == SymKind::TypeAlias || s->kind == SymKind::Interface))
                    return;
                out.insert(n->name);
                return;
            }
            if (auto* g = dynamic_cast<const GenericTypeRef*>(e)) { out.insert(g->name); return; }
            if (auto* l = dynamic_cast<const ListType*>(e)) { visit(l->elementType.get()); return; }
            if (auto* u = dynamic_cast<const UnionType*>(e)) {
                for (const auto& v : u->types) visit(v.get());
                return;
            }
            if (auto* r = dynamic_cast<const RecordType*>(e)) {
                for (const auto& f : r->fields) visit(f.type.get());
                return;
            }
            if (auto* tp = dynamic_cast<const TupleTypeExpr*>(e)) {
                for (const auto& x : tp->elementTypes) visit(x.get());
                return;
            }
        };
        visit(t);
    };
    auto checkCallable = [&](const std::string& displayName, const std::vector<Param>& params,
                             const std::set<std::string>& tparams) {
        for (const Param& p : params) {
            if (!p.defaultExpr) continue;
            if (!meta::isPortableDefault(*p.defaultExpr, tparams))
                reportBadDefault(*p.defaultExpr, displayName);
        }
    };
    for (const auto& d : program.decls) {
        if (!d) continue;
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            if (f->isComptime) continue;
            if (!isExportedSymbol(f->isPublic)) continue;
            std::set<std::string> tparams;
            collectDeclTypeParams(*f, tparams);
            for (const auto& p : f->params) addImplicitFnGenerics(p.type.get(), tparams);
            addImplicitFnGenerics(f->returnType.get(), tparams);
            checkCallable(f->name, f->params, tparams);
            continue;
        }
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (isComptimeDecl(*m)) continue;
            const std::string recvBase = [&] {
                const auto lt = m->receiverType.find('<');
                return lt == std::string::npos ? m->receiverType
                                               : m->receiverType.substr(0, lt);
            }();
            // 导出判定：本地 receiver → 该类型导出策略；导入 receiver / 其它 → 方法 isPublic
            //   （用 AST TypeDecl::isPublic 而不是 symtab Symbol：本地类型遮蔽同名导入
            //   类型时（e3j）Symbol 的 isPublic/isImported 残留导入侧旧值）。
            const bool recvLocal = !recvBase.empty() && localTypeDeclNames_.contains(recvBase);
            bool exported = false;
            if (recvLocal) {
                bool foundDecl = false;
                for (const auto& dd : program.decls) {
                    if (auto* td = dynamic_cast<const TypeDecl*>(dd.get())) {
                        if (td->name == recvBase) {
                            exported = isExportedSymbol(td->isPublic);
                            foundDecl = true;
                            break;
                        }
                    }
                }
                if (!foundDecl) {
                    const Symbol* ts = symtab_.lookupGlobal(recvBase);
                    exported = isExportedSymbol(ts ? ts->isPublic : m->isPublic);
                }
            } else {
                exported = isExportedSymbol(m->isPublic);
            }
            if (!exported) continue;
            std::set<std::string> tparams;
            collectDeclTypeParams(*m, tparams);   // receiverTypeArgs + params/return <T>
            tparams.insert(m->typeParams.begin(), m->typeParams.end());
            for (const auto& p : m->params) addImplicitFnGenerics(p.type.get(), tparams);
            addImplicitFnGenerics(m->returnType.get(), tparams);
            // 构造器名用类型名（receiver base）；普通方法用方法名
            const std::string displayName = m->isConstructor && !recvBase.empty()
                ? recvBase : m->name;
            checkCallable(displayName, m->params, tparams);
            continue;
        }
        if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get())) {
            if (isComptimeDecl(*i)) continue;
            if (!isExportedSymbol(i->isPublic)) continue;
            std::set<std::string> tparams(i->typeParams.begin(), i->typeParams.end());
            for (const auto& im : i->methods) {
                for (const auto& p : im.params) addImplicitFnGenerics(p.type.get(), tparams);
                addImplicitFnGenerics(im.returnType.get(), tparams);
            }
            for (const auto& im : i->methods) {
                for (const Param& p : im.params) {
                    if (!p.defaultExpr) continue;
                    if (!meta::isPortableDefault(*p.defaultExpr, tparams))
                        reportBadDefault(*p.defaultExpr, im.name);
                }
            }
            continue;
        }
    }
}

} // namespace Aura

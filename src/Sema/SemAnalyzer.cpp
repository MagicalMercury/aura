#include "SemAnalyzer.h"
#include "BuiltinRegistry.h"
// feature-21 Phase 7（S3）：`~SemAnalyzer()` / make_unique<ct::Evaluator> / `by #f` 需要
// Evaluator 与 TypeIndex 的完整定义（SemAnalyzer.h 只做前置声明，避免循环依赖）。
#include "CompileTime/Evaluator.h"
#include "CompileTime/TypeIndex.h"
// feature-24 批 2（P2-1）：跨模块元数据（影子）
#include "../Metadata/CrossModuleContext.h"
#include "../Metadata/ModuleSummaryBuilder.h"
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
    // E3（批 E）：先记录本模块**本地定义**的 TypeDecl 名（须在 declareTopLevel 之前——
    //   declareDecl 收集的构造函数要据此避免并入导入类型符号；buildTypeMethods 也要用）。
    localTypeDeclNames_.clear();
    for (auto& d : program.decls) {
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get()))
            localTypeDeclNames_.insert(t->name);
    }
    enumImplIfaceRejected_.clear();   // E5：enum impl 拒绝去重表（每模块 analyze 一次）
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
// 将导出的类型中的所有 RecordSemType canonicalName 加上模块别名前缀
// （如 "Pair<A, B>" → "math::Pair<A, B>"），使 CodeGen mapSemType 输出完整 C++ 类型名。
// C++ 侧 CodeGen 会生成 `namespace math = aura_mod_math_utils;` 别名。
void qualifyRecordTypes(std::unique_ptr<SemType>& t, const std::string& alias) {
    if (!t || alias.empty()) return;
    if (auto* rec = dynamic_cast<RecordSemType*>(t.get())) {
        if (!rec->canonicalName.empty()
            && rec->canonicalName.find("::") == std::string::npos) {
            rec->canonicalName = alias + "::" + rec->canonicalName;
        }
        for (auto& f : rec->fields)
            if (f.type) qualifyRecordTypes(f.type, alias);
    } else if (auto* en = dynamic_cast<EnumSemType*>(t.get())) {
        // enum（F-1）：限定名只落 declModule，**不动 canonicalName**
        //（canonicalName 是 CodeGen 的 C++ 类型名与方法表键，加前缀会污染生成名）
        if (en->declModule.empty()) en->declModule = alias;
        // 关联值类型（形态 2）里若含 record，仍需按既有规则递归限定
        for (auto& v : en->variants)
            if (v.valueType) qualifyRecordTypes(v.valueType, alias);
    } else if (auto* l = dynamic_cast<ListSemType*>(t.get())) {
        qualifyRecordTypes(l->elementType, alias);
    } else if (auto* u = dynamic_cast<UnionSemType*>(t.get())) {
        for (auto& v : u->variants)
            qualifyRecordTypes(v, alias);
    } else if (auto* f = dynamic_cast<FuncSemType*>(t.get())) {
        for (auto& p : f->paramTypes)
            qualifyRecordTypes(p, alias);
        qualifyRecordTypes(f->returnType, alias);
    } else if (auto* o = dynamic_cast<OptionalSemType*>(t.get())) {
        qualifyRecordTypes(o->elementType, alias);
    } else if (auto* it = dynamic_cast<IterSemType*>(t.get())) {
        qualifyRecordTypes(it->elementType, alias);
    } else if (auto* i = dynamic_cast<InterfaceSemType*>(t.get())) {
        // bug-147 遗留（接口类型名·L2/bug-148）：跨模块**接口名**也要限定，`Shape` → `lib.Shape`。
        //   与 record 的 canonicalName 同款口径（CodeGen `mapSemType` 据此输出 `lib::Shape`，
        //   与 `mapType` 别名分支的产物形态一致）。
        //   为什么必须限定：Sema 的接口身份比较是**名字比较**
        //   （Assignability.cpp:313 的视图透传、:327 的 hasIface），而本模块接口与导入接口
        //   若都用裸名 `Shape`，两者会被误判为同一接口 ⇒ 本模块视图赋给 `lib.Shape` 形参
        //   在 Sema 放行、由 g++ 报坏 C++。限定后两边形态一致（`lib.Shape` vs `lib.Shape`），
        //   而本地 `Shape` 与 `lib.Shape` 正确不等。
        //   ⚠️ 只在**没有** `.` 时加（幂等；避免二次导入叠成 `a.lib.Shape`）。
        if (!i->name.empty() && i->name.find('.') == std::string::npos)
            i->name = alias + "." + i->name;
        for (auto& a : i->typeArgs) qualifyRecordTypes(a, alias);
        for (auto& m : i->methods) {
            for (auto& p : m.paramTypes) qualifyRecordTypes(p, alias);
            qualifyRecordTypes(m.returnType, alias);
        }
    }
}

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

// 导入一个导出函数/构造函数为 Function 符号（importExports 辅助）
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

void SemAnalyzer::importFuncSymbol(const std::string& name, const FuncExport& f,
                                    const std::string& alias) {
    Symbol sym;
    sym.kind = SymKind::Function;
    sym.name = name;
    // bug-166（2026-12-13，外审 BUG-Q）：**这才是真正置位 isImported 的地方**。
    //   置位后 `extractExports` 的 `if (sym.isImported) return;`（SemAnalyzer.cpp:452，
    //   注释写着「import 不透传（C6-1）」）才真正生效。
    //   🔴 修前实测：`isImported` 字段在全仓**只有声明与读取、从未被赋值**（grep 证据：
    //      Symbol.h:64 声明；读取点 extractExports / CallGraph:227 / SemAnalyzer.h:734）
    //      ⇒ C6-1 守卫是一条**死代码** ⇒ 模块把「自己 import 进来的符号」又当成自己的
    //      导出往下传 ⇒ 传递 import 生效：C `import b` 后用 b 从 a 导入的 `T`，Sema 放行，
      //      CodeGen 把它限定到直接导入模块 `aura_mod_b` ⇒ g++ `'T' is not a member of
      //      'aura_mod_b'`（READMEs/12-modules.md:126 明确「import 不透传」）。
    sym.isImported = true;
    for (auto& p : f.params) {
        SymParam sp;
        sp.name = p.name;
        sp.type = p.type ? p.type->clone() : nullptr;
        if (sp.type) qualifyRecordTypes(sp.type, alias);
        if (p.defaultExpr) { sp.defaultExpr = p.defaultExpr->clone(); sp.hasDefault = true; }
        sym.params.push_back(std::move(sp));
    }
    sym.type   = f.returnType ? f.returnType->clone() : nullptr;
    if (sym.type) qualifyRecordTypes(sym.type, alias);
    sym.throws = f.throws;
    // 跨模块：带出依赖模块的泛型约束（指针指向其 AST，Sema 前已全部加载）
    sym.where = f.where;
    symtab_.defineGlobal(std::move(sym));
}

void SemAnalyzer::importExports(const std::string& alias, const ModuleExports& exports) {
    for (auto& [name, type] : exports.types) {
        Symbol sym;
        sym.name = alias.empty() ? name : (alias + "." + name);
        // ---- bug-147 遗留（接口类型名）：接口必须按**本地声明的同一形态**导入 ----
        //   本地 `declareInterface`（TypeResolver.cpp:442-465）产出的是
        //   `kind = Interface` + `interfaceMethods` 填充 + `type` 留空（接口类型本身由
        //   resolveNamedType 现场构造 InterfaceSemType，不挂在符号上）。
        //   若这里一律按 `TypeAlias + sym.type = InterfaceSemType` 导入，Sema 里大量
        //   `sym->kind == SymKind::Interface` 的判据会静默 miss（Assignability.cpp:142
        //   的 tIsIface、ExprInfer.cpp:481、TypeResolver.cpp:636、BodyChecker.cpp:290…）
        //   ⇒ 跨模块接口在「可赋值性 / impl 匹配 / 方法调用」上会以更难查的方式失败。
        if (auto* iface = type ? dynamic_cast<const InterfaceSemType*>(type.get()) : nullptr) {
            sym.kind = SymKind::Interface;
            for (auto& ms : iface->methods)
                sym.interfaceMethods.push_back(cloneMethodSig(ms));
        } else {
            sym.kind = SymKind::TypeAlias;
            sym.type = type ? type->clone() : nullptr;
            if (sym.type) qualifyRecordTypes(sym.type, alias);
        }
        // feature-21 P8（P1-8）：跨模块泛型 type 的 where 随类型一起导入
        if (auto it = exports.typeWhere.find(name); it != exports.typeWhere.end())
            sym.where = it->second;
        // P8（T50b 必要项）：泛型形参表 —— 否则 applyTypeArgs 不执行、where 静默跳过
        if (auto it = exports.typeParams.find(name); it != exports.typeParams.end())
            sym.typeParams = it->second;
        // bug-166：导入符号一律标记「来自 import」，使 `extractExports` 的 C6-1
        //   「import 不透传」守卫真正生效（详见 importFuncSymbol 处的完整说明）。
        sym.isImported = true;
        symtab_.defineGlobal(std::move(sym));
    }
    // feature-21 P8（P1-8）：显式 impl 合并进本模块 map（键 = alias + "::" + recordKey，
    // 与 importedMethods_ 的 :310 同款）。容器类型不同（map vs unordered_map）⇒ 逐条拷贝。
    for (const auto& [key, recs] : exports.impls) {
        const std::string qkey = alias.empty() ? key : (alias + "::" + key);
        auto& dst = recordImplIfaces_[qkey];
        dst.insert(dst.end(), recs.begin(), recs.end());
        // bug-147 遗留：登记「借来的 impl」键 —— `verifyImplCompleteness` 据此跳过。
        //   为什么必须显式记：原来只靠「键含 `::`」识别跨模块 impl（别名 qkey 是
        //   `alias::recKey`），但**非别名** import 的 qkey 就是裸 recKey。修复前它恰好
        //   因「导入方查不到接口符号」被 `!sym` 提前跳过；接口现在能导入了，该跳过条件
        //   失效 ⇒ 会在导入方误报「未实现 required method」（导入方 typeMethods_ 只有
        //   本模块 record 的方法，跨模块方法在 importedMethods_）。
        //   键形态无关 ⇒ 与是否别名无关地标记「这条 impl 是借来的」，完整性由依赖模块自己验。
        importedImplKeys_.insert(qkey);
        if (key != qkey) importedImplKeys_.insert(key);  // 转发模块带进来的裸键同样认
    }
    auto qualified = [&](const std::string& name) {
        return alias.empty() ? name : (alias + "." + name);
    };
    // ---- bug-146：构造函数导入 ----
    //   ⚠️ 非别名 import（`import "lib.aura"`，无 `as`）时**不能**走 `importFuncSymbol`：
    //      构造函数在 Sema 的唯一表示形态是「`TypeAlias` 符号 + `ctorDeclared/ctorParams`」
    //      （本模块的 `fun (self C) C(...)` 也是经 `Scope::define` **合并到同名 TypeAlias**
    //      符号上，见 SymbolTable.cpp:17-24）。而此处 `defineGlobal("C", Function)` 会与
    //      上面 types 段已定义的 `TypeAlias "C"` 撞名 —— `Scope::define` 对「不同种类」
    //      **拒绝覆盖** ⇒ `ctorDeclared` 丢失 ⇒ 导入侧的裸名 `C(7)` 报
    //      `undefined function 'C'`。
    //   ⚠️ 别名形态（alias 非空）**一字不改**：符号名是独立的 `lib.C`（不与类型符号撞名），
    //      且 CallInfer 的 import 命名空间分支按 Function 符号查 `lib.C` 已完成校验。
    //   🔴 bug-152（2026-12-12）：上面那句「别名不撞名」**不成立** —— `exports.types` 段
    //      早已把 `alias + "." + name`（即 `lib.Box`）注册成 TypeAlias 了 ⇒ 这里的
    //      `importFuncSymbol("lib.Box")` 同样撞「不同种类」⇒ 被 `defineGlobal` 拒绝
    //      ⇒ `ctorDeclared/ctorParams/ctorReturnType` **从未落到符号上** ⇒
    //      `let k = lib.Box`（构造器**作为值**）在 bug-149 的别名成员分支里只看到一个
    //      「没有 ctor 信息的 TypeAlias」⇒ 静默 `ErrorSemType` ⇒ bug-123 的列表兜底文案。
    //      ⇒ 合并分支改为**两种形态共用**，目标符号名统一取 `qualified(name)`。
    //      ✅ 调用形态零影响：`lib.Box(7)` 命中的本来就是 TypeAlias
    //      （`CallInfer.cpp:573-574` 直接 `return imported->type->clone()`），
    //      补 ctor 信息不改变该分支的行为。
    //      ⚠️ ctorParams / ctorReturnType **要** qualify（别名形态 ⇒ `lib::Box`），与 types 段
    //      对 `sym.type` 的处理（`:327`）同口径。实测依据：不 qualify 时 canonicalName 是
    //      导出侧裸名 `Box`，而消费它的 CodeGen `recordCppName` 对**别名** import 要求入参
    //      已带 `alias::` 前缀（`importedRecordNs` 按 `imp.alias != alias` 匹配）⇒ 补不上
    //      ⇒ 仍生成 `CallableObj<Box*, …>` 坏 C++。ctor 签名只用于「函数值物化」，产物恒在
    //      函数体（impl 侧，`namespace lib = aura_mod_x;` 可见）⇒ `lib::Box` 合法。
    for (auto& [name, f] : exports.ctors) {
        const std::string ctorSymName = qualified(name);
        if (Symbol* tsym = symtab_.lookupGlobal(ctorSymName);
            tsym && tsym->kind == SymKind::TypeAlias) {
            tsym->ctorParams.clear();
            for (auto& p : f.params) {
                SymParam sp;
                sp.name = p.name;
                sp.type = p.type ? p.type->clone() : nullptr;
                if (sp.type) qualifyRecordTypes(sp.type, alias);
                if (p.defaultExpr) { sp.defaultExpr = p.defaultExpr->clone(); sp.hasDefault = true; }
                tsym->ctorParams.push_back(std::move(sp));
            }
            tsym->ctorReturnType = f.returnType ? f.returnType->clone() : nullptr;
            if (tsym->ctorReturnType) qualifyRecordTypes(tsym->ctorReturnType, alias);
            tsym->throws = f.throws;
            tsym->ctorDeclared = true;   // 无参构造函数 params 为空，须独立标志
            continue;
        }
        importFuncSymbol(ctorSymName, f, alias);
    }
    for (auto& [name, f] : exports.funcs) importFuncSymbol(qualified(name), f, alias);
    // 跨模块 record 方法：导入到 importedMethods_（key = 限定 canonicalName，如
    // "math::Pair"），供 inferMethodCall record 分支回退查找——否则跨模块 record
    // 已注册方法调用被 bug-01 E013 误伤。签名内的 record 类型经 qualifyRecordTypes
    // 限定为 C++ 完整名（与导入类型一致，返回类型 isAssignable / CodeGen 才可对齐）。
    for (auto& [key, sigs] : exports.methods) {
        std::string qkey = alias.empty() ? key : (alias + "::" + key);
        std::vector<InterfaceSemType::MethodSig> qsigs;
        qsigs.reserve(sigs.size());
        for (auto& s : sigs) {
            auto q = cloneMethodSig(s);
            for (auto& p : q.paramTypes) qualifyRecordTypes(p, alias);
            qualifyRecordTypes(q.returnType, alias);
            qsigs.push_back(std::move(q));
        }
        importedMethods_[qkey] = std::move(qsigs);
        // ============================================================
        // bug-194（批 12）：导入的方法名也要参与「同一 receiver 上同名方法」查重。
        //   病因：批 8（L3）的查重表 `recordMethodNames_` 只填**本模块声明**，而跨模块方法
        //   早已在 `importedMethods_` 里却从不参与查重 ⇒ 主模块给导入类型再声明一个同名
        //   方法时 Sema 静默，漏到 g++
        //     `definition of 'int32_t aura_mod_xlib::Pair::dup()' is not in namespace
        //      enclosing 'aura_mod_xlib::Pair' [-fpermissive]`
        //
        //   ⚠️ **键必须用 `key`，不能用上面的 `qkey`**：`qkey` 在 alias 场景被拼成
        //      `alias + "::" + key`（如 `xl::xlib::Pair`），而查重侧 `recordTypeKey()`
        //      （DeclChecker.cpp:172）返回的是 `RecordSemType::canonicalName`（`xlib::Pair`）
        //      ⇒ 用 qkey 预填会让 `import "xlib.aura" as xl` 这类**别名导入**全部漏检。
        //      `key` 本身就来自 `exports.methods`（SemAnalyzer.cpp 的 extractExports，
        //      键 = `rec->canonicalName`）⇒ 与 recordTypeKey **同源**，alias 与否都一致。
        //
        //   ⚠️ 这里**不报错**、只登记：真正的诊断在 `buildTypeMethods`
        //      （`recordMethodNames_[key].insert(m->name)` 失败才报），保证同一重名**只报一条**。
        //      重复 import 同一模块（多个 alias）时 set::insert 幂等，不会产生副作用。
        // ============================================================
        for (auto& s : sigs) recordMethodNames_[key].insert(s.name);
    }
    // 注册 import 别名本身（供 inferMethodCall 检测命名空间调用）
    if (!alias.empty()) {
        Symbol aliasSym;
        aliasSym.kind = SymKind::Variable;
        aliasSym.name = alias;
        aliasSym.belongsToModule = alias;
        aliasSym.type = ErrorSemType::make();
        aliasSym.isImported = true;          // bug-166：别名占位符号同样不透传
        symtab_.defineGlobal(std::move(aliasSym));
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
    // 容器类型不同（std::map vs std::unordered_map）⇒ **不能整体赋值**，逐条拷。
    for (const auto& [recKey, recs] : recordImplIfaces_) e.impls.emplace(recKey, recs);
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

// ---- 辅助：接口名存在性（符号表查询；接口经 declareInterface 注册为 SymKind::Interface）----
bool SemAnalyzer::isInterfaceName(const std::string& name) const {
    const Symbol* s = symtab_.lookupGlobal(name);      // ⚠️ lookupGlobal 的实际名字以 SymbolTable 为准
    return s && s->kind == SymKind::Interface;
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

} // namespace Aura

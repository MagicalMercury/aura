#include "CgDeclEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgStmtEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include <algorithm>
#include <set>
#include <sstream>
#include <utility>

namespace Aura {

namespace {

// G3（FC4-4，N-35）：解析后的返回 SemType 是「具体 UnionSemType」——
//   · AST 不是直接 UnionType（直接 `A | B` / `T | None` 由 mapReturnTypeCpp/mapType 既有
//     路径产出正确形态，且保有未绑定泛型 T 的映射）；
//   · 所有变体都不是未绑定的 GenericSemType（mapSemType 不会产出 `auto` 模板实参）。
// 用于：funSignature 声明/定义两侧统一以 mapSemType(解析后的 SemType) 渲染返回类型
//   （别名 `U = A | B` / 跨模块 `lib.U`），并让 genFunDecl 把定义落 .cpp（不进头文件）。
bool isConcreteResolvedUnion(const TypeExpr* retType) {
    if (!retType || !retType->inferredType) return false;
    if (dynamic_cast<const UnionType*>(retType)) return false;
    auto* u = dynamic_cast<const UnionSemType*>(retType->inferredType);
    if (!u) return false;
    for (auto& v : u->variants) {
        if (!v) continue;
        if (auto* g = dynamic_cast<const GenericSemType*>(v.get());
            g && g->resolvedName.empty() && !BuiltinRegistry::get().findType(g->name)) {
            return false;   // 未绑定泛型（如泛型别名 Maybe<T> 的 T）→ 不接管，保持既有路径
        }
    }
    return true;
}

} // namespace

// ============================================================
// 函数声明 + 实现（plan §4.6, §4.8）
// ============================================================

void CgDeclEmitter::clearVarTrackingState() {
    C.types.valueTypeVarNames_.clear();
    C.syms.stringVarNames_.clear();
    C.syms.gcRootTypes_.clear();
    C.syms.recordVarSpellings_.clear();   // bug-223：record 形参拼写表（函数级隔离）
    C.syms.viewRootVarNames_.clear();
    C.syms.viewRootTypes_.clear();
    C.syms.anyValueVarNames_.clear();   // D13：Any 变量名集合（函数级隔离）
    // bug-134：这两个集合同样是「当前函数体」作用域的类型身份信号
    // （needAwait 判定 / isFunValueCall 排除 / 挂起点扫描都只作用于当前函数），
    // 函数级隔离必须与上面 7 个集合一致，否则跨函数同名会误判形态。
    C.syms.closureTaskVars_.clear();
    C.syms.coroClosureNames_.clear();
}

void CgDeclEmitter::registerParamTracking(const Param& p) {
    if (!p.type) return;
    std::string ptype = C.typeSys->mapType(*p.type);
    // string 参数 → C.syms.stringVarNames_
    if (ptype.find("aura_rt::GcString*") != std::string::npos)
        C.syms.stringVarNames_.insert(p.name);
    // 接口参数 → C.types.valueTypeVarNames_（引用用 . 不是 ->）
    if (auto* nt = dynamic_cast<const NamedType*>(p.type.get()))
        if (C.types.interfaceNames_.contains(nt->name))
            C.types.valueTypeVarNames_.insert(p.name);
    // 值类型 NamedType → C.types.valueTypeVarNames_（C.types.registeredTypes_ 非堆 / BuiltinRegistry 非堆）
    if (auto* nt = dynamic_cast<const NamedType*>(p.type.get()))
        if ((C.types.registeredTypes_.contains(nt->name) && !C.types.registeredTypes_[nt->name])
            || (BuiltinRegistry::get().findType(nt->name) != nullptr
                && !BuiltinRegistry::get().isHeapType(nt->name)))
            C.types.valueTypeVarNames_.insert(p.name);
}

void CgDeclEmitter::registerRawParamTracking(const Param& p) {
    if (!p.type) return;
    const std::string ptype = C.typeSys->mapParamType(*p.type);
    if (C.typeSys->isIfaceViewTypeName(ptype)) {
        C.types.valueTypeVarNames_.insert(p.name);
        C.syms.viewRootVarNames_.insert(p.name);
        C.syms.viewRootTypes_[p.name] = "decltype(" + meta::AuraNames::safeName(p.name) + "_raw)";
    } else if (auto* nt = dynamic_cast<const NamedType*>(p.type.get())) {
        if (C.types.interfaceNames_.contains(nt->name))
            C.types.valueTypeVarNames_.insert(p.name);
    }
    if (CgTypeSystem::isGcPointerType(ptype)) {
        const std::string varName = meta::AuraNames::safeName(p.name);
        // feature-15 S9-C2/S9-C3（形态统一 + 判据归一）：形参/接收者已是 `FrameSlot<T>` 薄句柄
        //   （带 `.get()`，与 let 变量同形态）⇒ 登记类型表即可；类型表是唯一判据。
        C.syms.gcRootTypes_[varName] = "decltype(" + varName + "_raw)";
        // bug-223：record 形参（`Sq*` 等具体指针类型）→ 记录去 `*` 的 record 拼写。
        //   gcRootTypes_ 值是 `decltype(_raw)`，推导不出类名；spawn 同名自动绑定
        //   「接口视图形参 + 外层 record」需要 record 名做 record→view 转换。仅在
        //   能确认 record 类型（ModuleView typeFact 命中 Record；泛型未绑定 T 不命中）
        //   时登记。
        if (ptype.size() > 1 && ptype.back() == '*') {
            const std::string base = ptype.substr(0, ptype.size() - 1);
            if (C.env) {
                const meta::TypeFact* tf = C.env->typeFact(base);
                if (tf && tf->kind == meta::TypeFact::Kind::Record)
                    C.syms.recordVarSpellings_[varName] = base;
            }
        }
    }
}

void CgDeclEmitter::genFunDecl(std::ostream& h, std::ostream& cpp,
                                const FunDecl& decl, const bool declarationsOnly) {
    // feature-24 批 5（A1）：协程事实来自 summary（ModuleView），不再查旧 coroutineFunctions_。
    const bool isCoro = C.env->isCoroutineFn(decl.name);
    // feature-24 批 5：`#Io{ sync = true }` 函数级 io 同步（summary FuncFact::sig.ioSync；
    //   查不到 false）。RAII：declarationsOnly/早退路径自动恢复。
    const bool fnIoSync = [this, &decl]() {
        if (const meta::FuncFact* f = C.env->funcFact(decl.name)) return f->sig.ioSync;
        return false;
    }();
    IoSyncScope ioSyncScope(C, fnIoSync);

    // bug-184：函数层 C++ 名作用域（= 形参层）。
    //   Aura：形参属 `checkFunBody` 的 Function 层，函数体 `checkBlock` 再开一层（两层）；
    //   C++：形参与函数体首层是同一个函数作用域（一层）⇒ 体首层同名 `let` 会遮蔽形参。
    //   ⇒ 形参**保留原名**（本层首次出现，且签名/registerRawParamTracking 全按原名走），
    //     体首层同名 `let` 才在 genBlock 的块层里拿到 `<名>_1`。
    CgNameScopeGuard cgFnScope(C);
    for (const auto& cgp : decl.params) C.nameScopes->registerCgName(cgp.name);
    // A2（bug 5.1）：缓存本声明的 `where` 子句 —— 泛型体里的 `T.method()` 需要据此判定
    //   `T impl <I>`（适配器引用 trait 的调用形态）。RAII：所有早退路径自动恢复。
    DeclWhereScope whereScope(C, decl.where.get());

    std::vector<std::string> tparams = C.typeSys->collectFunTParams(decl);
    // feature-15 S3a-6：ctx 声明**上移**（原在下方 funSignature 之前）——tParams 现是
    //   ctx 字段，写点必须先有对象；Guard 仍在 genBlock 之前（原位置不动）。
    FunctionGenContext fctx;
    fctx.tParams = tparams;
    FunctionGenContext& c = fctx;   // 终态 A：本入口的上下文引用（genBlock/genStmt 传 c）

    std::string tprefix;
    if (!tparams.empty()) {
        tprefix = "template<";
        for (size_t i = 0; i < tparams.size(); ++i) {
            if (i > 0) tprefix += ", ";
            tprefix += "typename " + tparams[i];
        }
        tprefix += ">\n";
    }

    // 原：const std::string sig = funSignature(decl, tparams);
    const std::string sig = funSignature(decl, tparams, fctx);
    // Bug 2-B: 函数入口重置闭包协程标记——genFunExpr 出现在 return 语句中时不会被
    // genLetStmt 消费，残留的闭包信号会污染下一个函数的 let 绑定
    // feature-14 P2（§3.5）：future 表**按函数隔离**。
    // ⚠️ 这是实测暴露的必需项（首轮探针 p3 报错）：同名变量在函数 A 的 sync 块内
    //    被登记为 future 后，函数 B 里的同名 let 会被消费点误判成 future →
    //    对已是完成值的变量再插一次 co_await（g++: "awaitable type 'int32_t'
    //    is not a structure"）。future 是**词法作用域内**的属性，不是函数级属性，
    //    更不是模块级属性 —— 入口清空是最粗粒度也最安全的隔离点。
    // feature-15 终态 A：以上「闭包协程标记重置」与「future 表入口清空」由本函数栈上的
    //   FunctionGenContext c（= fctx）承担 —— 每个入口一个局部对象，出作用域即天然隔离。
    //   无 Guard：c 显式传给 genBlock/genStmt。

    // 注册回调类型参数（必须在 declarationsOnly return 之前，确保其他函数闭包体可见）
    C.syms.fnCallbackParams_.erase(decl.name);
    // feature-24 批 4：fnInterfaceParams_ / fnParamCppTypes_ / fnParamTypeExprs_ /
    //   fnDefaultArgs_ / gcUClosureReturningFns_ / aliasRetTransparentFns_ 的注册已收敛到
    //   CgModuleEnv::initFromSummary（唯一派生点）——此处只保留生成期状态 C.syms.fnCallbackParams_。
    for (size_t i = 0; i < decl.params.size(); ++i) {
        // 仅当函数本身是模板时，才注册回调包装（需要模板参数 T, U 在作用域内）
        if (!tparams.empty() && decl.params[i].type) {
            if (auto* ft = dynamic_cast<const FunctionType*>(decl.params[i].type.get())) {
                C.syms.fnCallbackParams_[decl.name].emplace_back(i, C.typeSys->mapType(*ft));
            } else if (auto* nt = dynamic_cast<const NamedType*>(decl.params[i].type.get())) {
                // 根因 B：NamedType 类型别名形参（Transform<int>/Transform<T>）同样注册
                // 回调——此前仅认内联 FunctionType，NamedType 不注册 → genCallExpr 查表
                // 不命中 → 裸 lambda 直传模板形参无法推导。仅模板类型别名
                // （C.types.typeAliasTemplateParams_ 命中）+ 非堆（C.types.registeredTypes_ 为 false，
                // 函数/联合类型别名；record 恒堆非回调）才注册：mapType 产出
                // "Transform<int>"/"Transform<T>"，genCallExpr 用其构造 std::function
                // （using 别名直接构造，等价 std::function<T(T)>），T 从实参 lambda 推导。
                if (C.types.typeAliasTemplateParams_.contains(nt->name)) {
                    if (auto rt = C.types.registeredTypes_.find(nt->name); rt != C.types.registeredTypes_.end() && !rt->second)
                        C.syms.fnCallbackParams_[decl.name].emplace_back(i, C.typeSys->mapType(*decl.params[i].type));
                }
            }
        }
    }

    // feature-24 批 4：fnDefaultArgs_ 改由 CgModuleEnv::initFromSummary 从 summary 派生
    //   （ParamFact::defaultExpr），此处不再从 AST 注册。

    // declarationsOnly 模式：仅输出前向声明
    if (declarationsOnly) {
        h << tprefix << sig << ";\n";
        return;
    }

    C.types.valueTypeVarNames_.clear();
    C.syms.stringVarNames_.clear();
    C.syms.gcRootTypes_.clear();
    C.syms.recordVarSpellings_.clear();   // bug-223：record 形参拼写表（函数级隔离）
    C.syms.viewRootVarNames_.clear();
    C.syms.viewRootTypes_.clear();
    C.syms.anyValueVarNames_.clear();   // D13：Any 变量名集合（函数级隔离）
    const auto savedCallableObjVars = C.syms.callableObjVars_;   // feature-06：函数级快照（尾部恢复）
    C.fn.ioInScope_ = false;
    for (auto& p : decl.params) {
        if (p.name == "io") C.fn.ioInScope_ = true;   // #46：形参名即生成的 C++ 变量名
        registerParamTracking(p);
        registerRawParamTracking(p);
        // feature-06：函数类型形参（Sema FuncSemType——含 NamedType 函数别名 /
        // auto 工厂形参形态）注册为 CallableObj 值变量。body 内直接调用该形参
        // fn(args) 时 ExprCall isFunValueCall 命中 → 生成 fn->invoke(fn, args)
        //（旧 fn(args) std::function 调用形态退役；未注册前别名/auto 形参因未
        // handle 化而直呼 CallableObj 指针 → 坏 C++）
        if (C.typeSys->isFunctionTypedParam(p))
            C.syms.callableObjVars_.insert(meta::AuraNames::safeName(p.name));
    }

    // 模板函数或 auto 返回（泛型闭包）→ 体放入头文件（跨模块可见）
    bool needsHeader = !tparams.empty();
    if (!needsHeader && decl.returnType) {
        // plan12: 泛型闭包返回 → auto → 需要 .h
        if (auto* ft = dynamic_cast<const FunctionType*>(decl.returnType.get())) {
            std::set<std::string> retGen;
            C.typeSys->collectTParams(*ft, retGen);
            needsHeader = !retGen.empty();
        } else if (auto* nt = dynamic_cast<const NamedType*>(decl.returnType.get())) {
            needsHeader = C.types.typeAliasTemplateParams_.contains(nt->name);
            // G3（FC4-4，N-35）：返回具体 union（含联合类型别名 U = A | B / 跨模块 lib.U）
            //   已有确定的 C++ 返回类型（mapSemType）⇒ 定义落 .cpp，头文件只做声明；
            //   不得因别名表误判而把定义也写进头文件（否则 multiple definition）。
            if (needsHeader && isConcreteResolvedUnion(decl.returnType.get()))
                needsHeader = false;
        }
    }
    std::ostream& out = needsHeader
        ? static_cast<std::ostream&>(h)
        : static_cast<std::ostream&>(cpp);

    out << tprefix << sig << " {\n";
    // feature-15 S6-B1（change.md §6.6）：进入本函数帧 —— 必须在**形参根化之前**构造，
    //   使 G1 新形态的 `_rf_<id>` 已声明（构造时 push 外层上下文 + 发声明，析构恢复）。
    FrameIdGuard _fg(C, out);
    // C3.2 的「Optional 元素类型」（ret.elem）现由 fillReturnCtx 在 funSignature 内统一设置
    // Bug B 修复：函数体入口为堆类型参数生成 GcRootHandle 包装
    // 签名形如 `Tree<T>* node_raw`，此处生成 `GcRootHandle<decltype(node_raw)> node(node_raw);`
    // 用 decltype 而非显式 ptype，避免泛型闭包（compose(auto transforms)）中
    // 源类型含未绑定模板参数 T 而无法在函数作用域解析的问题
    // P1：接口视图参数同样处理——ViewRoot 包裹（self 跨 GC 保护）
    for (auto& p : decl.params) {
        if (!p.type) continue;
        std::string ptype = C.typeSys->mapParamType(*p.type);
        std::string varName = meta::AuraNames::safeName(p.name);
        if (CgTypeSystem::isGcPointerType(ptype)) {
            // feature-15 S9-C2（形态统一）：形参 = FrameSlot 薄句柄（与 let 变量同形态）。
            //   S9-C7：旧轨的 GcRootHandle 分支已删除。
            out << "  aura_rt::FrameSlot<decltype(" << varName << "_raw)> " << varName
                << "(_rf_" << C.fn.currentFrameId_ << ", " << varName << "_raw);\n";
        } else if (C.typeSys->isIfaceViewTypeName(ptype)) {
            out << "  aura_rt::ViewRoot<decltype(" << varName << "_raw)> "
                << varName << "(" << varName << "_raw);\n";
        } else if (ptype == "aura_rt::reflect::Any") {
            // feature-21 P8（2.8 / P0-2 第二路径）：Any 形参 —— v.p 是 GC 指针，
            //   Ref 模式根把 ptr_ref_ 指到形参自身的 v.p（之后形参被改写，GC 读到新值）。
            out << "  aura_rt::GcRootHandle<aura_rt::GcObject*> _any_p_" << varName
                << "(" << varName << ".v.p);\n";
            // D13：登记 Any 变量名 —— 闭包捕获时 desc 走 anySlotOffsets（kind-aware）
            C.syms.anyValueVarNames_.insert(varName);
        }
    }
    // ---- 🔴 feature-18 P4a 批 2（A7a，change.md §3.2 / §3.1.3）：函数体入口注入逻辑栈帧 ----
    // 位置 = 形参 for 循环闭合 `}` 之后、`genBlock` 之前（**不是**循环体内的 `}` —— 照那插
    //   会每个形参生成一个 FrameGuard ⇒ 变量重复定义 + 帧重复 push）。
    // 编号：全局 index 在 MetaMerger::finalize() 才分配（晚于本注入点）⇒ 注入
    //   (C.fn.throwSiteModuleIdx_, C.fn.frameSeqOf_[decl.name]) 二元组，运行期由 aura_rt::meta::symbolIndexAt 换算。
    // ⚠️ 只在真函数体路径注入（decl.body 非空才 genBlock）；A 遍 declarationsOnly 已在
    //   `:163-165` 早退，不触及本行 ⇒ R3（不得插到 declarationsOnly 路径上）。
    // 批 D（D4，2026-12-14，缺陷 8.11）：运行期调用深度守卫 —— **无条件**注入（与
    //   emitEntryFrame 的 FrameGuard 是两套独立设施：后者被 C.mod.metaCollector_ 门控且逻辑栈
    //   只有 256 容量；本守卫的 TLS 计数/阈值见 runtime/logical_stack.h）。放在函数体
    //   入口（形参包装之后、genBlock 之前），RAII 析构在正常返回与异常展开路径都回退。
    if (decl.body) {
        out << "  aura_rt::CallDepthGuard _cdg_" << static_cast<uint32_t>(decl.line) << ";\n";
        C.stmts->emitEntryFrame(out, decl.name, static_cast<uint32_t>(decl.line), decl);
    }
    if (decl.body) C.stmts->genBlock(out, *decl.body, isCoro, c);
    const bool lastIsReturn = decl.body && !decl.body->stmts.empty()
        && dynamic_cast<const ReturnStmt*>(decl.body->stmts.back().get());
    // bug-88：[FIX-B88] 末语句为 `throw`（必然抛出体）时控制流到不了函数末尾，
    // 不得补 co_return —— `task<T>` 的 promise 只有 return_value，而 `co_return;`
    // 要求 return_void ⇒ 会生成坏 C++（no member named 'return_void'）。
    // 这依赖「被判为协程 ⇒ 体内必有挂起点（spawn/sync/io 等 ⇒ 生成 co_await）」这一判据。
    const bool lastIsThrow = decl.body && !decl.body->stmts.empty()
        && dynamic_cast<const ThrowStmt*>(decl.body->stmts.back().get());
    // 协程函数末尾无 return 时补 co_return，确保 C++20 将其识别为协程
    if (isCoro) {
        if (!lastIsReturn && !lastIsThrow)
            out << "  co_return;\n";
    } else if (!lastIsReturn && decl.returnType
               && C.typeSys->mapType(*decl.returnType) == "aura_rt::NoneType") {
        // 非协程 `-> None` 函数：funSignature 已把返回类型映射为 void（void f()），
        // 体末尾无 return 时补裸 `return;`（void 合法）。此前补 `return NoneType{};`
        // 与 void 签名冲突坏 C++（bug-25）；void 函数走到末尾本就合法，return; 属防御冗余。
        out << "  return;\n";
    }
    out << "}\n\n";
    // feature-12 批次 1（方案 F，C′ 2026-09-14）：原「函数名 → 返回 F 闭包类型」登记
    // 已删除（GLM5.3 C′ 方案）——该表依赖生成顺序（登记在函数体输出后、查表在 let
    // 生成时，跨函数时被调函数可能尚未登记 → 编号错位）。现改为 Sema 判据
    //（StmtLet 用 funcTypeHasOwnUnboundGeneric(decl.inferredType) 识别 F 家族闭包），
    // 与生成顺序无关。
    // feature-15 S2-3：原「函数出口重置 F 形态 / 实例化类型信号」两行**亦删除**——
    // 信号族已改为 `ClosureProps` 逐次内联传递（生成器返回 → genExpr 出参 → StmtLet
    // 局部量），不存在跨函数残留的成员状态；函数级隔离另由上方 funcGuard 的
    // 入口清零/出口恢复接管。
    clearVarTrackingState();
    C.syms.callableObjVars_ = savedCallableObjVars;   // feature-06：函数级恢复（防泄漏到后续函数）
    C.fn.ioInScope_ = false;   // #46：函数级复位（防泄漏到后续函数）
    fctx.ret.elem.clear();   // feature-15 S3a-1：原成员出口清空
}

// feature-12 批次 1（缺陷 B）：函数体是否含「return <FunExpr>」。
// 用于区分「签名降 auto 的函数」是否真产出 F 产物（泛型闭包字面量）：
//   有 FunExpr 返回 → F 产物（__GcUClosure_N<...>*）
//   无（形参透传，如 `return f;`）→ CallableObj 指针，非 F
//
// 扫描策略：递归遍历语句容器（Block/If/TryCatch/While/Loop/For/Sync/Lock/
// Match/SyncFor），命中 ReturnStmt 时检查其 expr 的动态类型是否为 FunExpr。
// **不进入嵌套 FunExpr 体**——内层闭包的 return 属于内层函数语义，
// 与本函数的返回形态无关（否则 makeComp 形态会被误判）。
bool CgDeclEmitter::bodyReturnsFunExpr(const Stmt* s) {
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

// feature-15 S1：返回上下文推导（唯一来源）。
//   · ret.cppType 用调用方传入的**已降级**值（不重算 mapType，避免复制判据）
//   · variant/none 逐字搬自原 funSignature:357-377 / genMethodDecl:714-734
//   · elem 搬自原 genFunDecl:207 / genMethodDecl:806
void CgDeclEmitter::fillReturnCtx(const TypeExpr* retType, const std::string& retCppType,
                                  FunctionGenContext& out, const bool allowAstFallback) {
    out.ret.cppType = retCppType;
    out.ret.variantCppTypes.clear();
    out.ret.hasNoneVariant = false;
    // bug-188（批 8）：声明返回类型的 SemType —— 逐项重置（同族字段一并清，防上一个
    //   函数体的残留）。真正的写入在 `if (!retType) return;` 之后。
    out.ret.declRetSem = nullptr;
    out.ret.elem = C.typeSys->optionalElemOf(retType);   // C3.2：Optional<T> 的 T（none() → make_none<T>）
    if (!retType) return;
    // bug-188（批 8）：声明返回类型的 SemType（元组情形是 RecordSemType{isTuple}，
    //   字段类型**带 Any**）。供 genReturnStmt 的 record 字面量分支按声明类型取字段
    //   类型 —— 多值返回 `return 5, 1` 的 RecordExpr.inferredType 是按值自身推断的
    //   `{_0: int, _1: int}`，拿它查字段类型会漏掉 Any 装箱。
    out.ret.declRetSem = retType->inferredType;

    // ① 首选：SemType 路径（E1/E2 —— BodyChecker 已填 inferredType）
    if (retType->inferredType) {
        if (auto* u = dynamic_cast<const UnionSemType*>(retType->inferredType)) {
            std::vector<std::string> cppTypes;
            bool hasHeap = false;
            for (auto& v : u->variants) {
                // bug-150：变体模板实参走 `unionVariantCppType`（未绑定泛型 → 泛型名 `T`，
                //   而非 `mapSemType` 的 "auto"，否则 `make_variant<auto, …>` 是坏 C++）
                cppTypes.push_back(v ? C.typeSys->unionVariantCppType(*v, &out.tParams) : "void");
                // P1-2：与 genUnionBoxing（StmtGen.cpp）一致用 isUnionHeapVariant——
                // 接口/Iterator 视图变体（isIfaceView 含 self GC 指针）也需 Variant 堆封装，
                // 不能用 isHeapSemType（对视图返回 false）否则 `-> Iterator<int>|None`
                // 返回 range() 不装箱 → C++ 编译失败。
                if (v && C.exprs->isUnionHeapVariant(v.get(), &out.tParams)) hasHeap = true;
                if (v && dynamic_cast<const NoneSemType*>(v.get()))
                    out.ret.hasNoneVariant = true;
            }
            if (hasHeap) out.ret.variantCppTypes = std::move(cppTypes);
            return;
        }
    }

    // ② 回退：AST UnionType 路径（**E5 接口默认方法必经此路**；其它入口必须关掉，见 §2.1.1）
    //    审查 P1-1：接口方法的 AST `m.returnType` 只经 TypeResolver.cpp:547 的 resolveType，
    //    不填 inferredType ⇒ `m.returnType->inferredType == nullptr`。
    //    AST 节点是 `src/AST/Type.h:77` 的 UnionType，成员名 `types`（不是 variants）。
    if (!allowAstFallback) return;
    if (auto* ut = dynamic_cast<const UnionType*>(retType)) {
        std::vector<std::string> cppTypes;
        bool hasHeap = false;
        for (auto& v : ut->types) {
            if (!v) { cppTypes.push_back("void"); continue; }
            std::string ct = C.typeSys->mapType(*v);
            cppTypes.push_back(ct);
            // 堆变体判据：GC 指针 或 接口/Iterator 视图（视图含 self GC 指针，需 Variant 封装）
            if (CgTypeSystem::isGcPointerType(ct) || C.typeSys->isIfaceViewTypeName(ct)) hasHeap = true;
            if (auto* nt = dynamic_cast<const NamedType*>(v.get()))
                if (nt->name == "None") out.ret.hasNoneVariant = true;
        }
        if (hasHeap) out.ret.variantCppTypes = std::move(cppTypes);
    }
}

std::string CgDeclEmitter::funSignature(const FunDecl& decl,
                                         const std::vector<std::string>& tparams,
                                         FunctionGenContext& outCtx) {
    bool isCoro = C.env->isCoroutineFn(decl.name);
    std::ostringstream sig;

    // bug-173：返回类型走 A1 返回位特化的唯一入口（`-> Any` 且可推断 ⇒ inner 的 C++ 类型）
    std::string retType = C.typeSys->mapReturnTypeCpp(decl.returnType.get());

    // G3（FC4-4，N-35）：返回具体 union（类型别名 `U = A | B` / 跨模块 `lib.U`）——
    //   声明/定义两侧统一用 mapSemType(解析后的 SemType) 渲染（record 变体经 recordClassName
    //   补模块命名空间），不得退化为 auto（此前 U 被误登记为模板别名 ⇒ auto + 体入头）。
    const bool unionReturn = isConcreteResolvedUnion(decl.returnType.get());
    if (unionReturn)
        retType = C.typeSys->mapSemType(*decl.returnType->inferredType);

    // plan12: 泛型闭包返回 → auto
    bool isGenClosureRet = tparams.empty() && decl.returnType && !unionReturn;
    if (isGenClosureRet) {
        std::set<std::string> check;
        C.typeSys->collectTParams(*decl.returnType, check);
        bool isGenericFT = (dynamic_cast<const FunctionType*>(decl.returnType.get()) && !check.empty());
        bool isAlias = false;
        if (auto* nt = dynamic_cast<const NamedType*>(decl.returnType.get()))
            isAlias = C.types.typeAliasTemplateParams_.contains(nt->name);
        isGenClosureRet = isGenericFT || isAlias;
    }

    if (isGenClosureRet)
        retType = "auto";

    // feature-12 批次 1（缺陷 B 修复）：签名降 auto 的函数按「函数体是否 return
    // 闭包字面量」再分类——这是区分 F 产物（__GcUClosure_N<...>*）与形参透传
    // （CallableObj 指针）的唯一可靠依据。
    // feature-24 批 4：`gcUClosureReturningFns_` / `aliasRetTransparentFns_` 的登记已收敛到
    //   CgModuleEnv::initFromSummary（summary FuncFact::closureReturn，TypeFacts 分类）；
    //   本处只保留 isGenClosureRet → returns auto 的签名处理。

    // feature-15 S1：返回上下文写入调用方的 ctx（不再直接写成员）
    fillReturnCtx(decl.returnType.get(), retType, outCtx);
    outCtx.isCoroutine = isCoro;

    std::string fn = meta::AuraNames::safeName(decl.name);
    // 所有协程：NoneType 返回 → void（task<void> 有 return_void()，task<NoneType> 没有）
    if (retType == "aura_rt::NoneType") retType = "void";
    if (fn == "main") fn = "aura_main";

    // feature-06（阶段 B）：记录具名函数解析后 C++ 返回类型（genLetStmt 判别
    // 函数调用初始化器值形态：CallableObj<...>* = CallableObj 值 / auto = 泛型工厂）
    C.syms.declaredFunRetTypes_[decl.name] = retType;

    sig << (isCoro ? "aura_rt::task<" + retType + ">" : retType);
    sig << " " << fn << "(";
    for (size_t i = 0; i < decl.params.size(); ++i) {
        if (i > 0) sig << ", ";
        if (isGenClosureRet && decl.params[i].type) {
            std::set<std::string> pGen;
            C.typeSys->collectTParams(*decl.params[i].type, pGen);
            if (!pGen.empty())
                sig << "auto";
            else
                sig << C.typeSys->mapType(*decl.params[i].type);
        } else {
            sig << (decl.params[i].type ? C.typeSys->mapParamType(*decl.params[i].type) : "auto");
        }
        sig << " " << meta::AuraNames::safeName(decl.params[i].name);

        // 堆类型参数加 _raw 后缀，函数体开头会用 GcRootHandle 包装为同名变量
        // （防止函数体内 alloc 触发 GC 移动对象后参数悬垂）
        // P1：接口视图参数同样加 _raw，函数体开头用 ViewRoot 包裹（self 跨 GC 保护）
        if (decl.params[i].type) {
            std::string ptype = C.typeSys->mapParamType(*decl.params[i].type);
            if (CgTypeSystem::isGcPointerType(ptype) || C.typeSys->isIfaceViewTypeName(ptype)) {
                sig << "_raw";
            }
        }
    }
    sig << ")";
    return sig.str();
}

void CgDeclEmitter::genMethodDecl(std::ostream& h, std::ostream& cpp,
                                   const MethodDecl& decl,
                                   bool declarationsOnly) {
    // bug-184：方法层 C++ 名作用域（同 genFunDecl 说明）：形参保留原名并占据本层，
    //   方法体首层的同名 `let` 由 genBlock 的块层拿到 `<名>_1`。
    CgNameScopeGuard cgMethScope(C);
    for (const auto& cgp : decl.params) C.nameScopes->registerCgName(cgp.name);
    // A2（bug 5.1）：方法体同样可能引用泛型 where（`fun (self Foo) f<U>(...) where { U impl I }`）；
    //   与 genFunDecl 同一机制（RAII）。构造器没有 where 约束 ⇒ 一致地设为 nullptr。
    DeclWhereScope whereScope(C, decl.where.get());
    // feature-24 批 5：`#Io{ sync = true }` 函数级 io 同步（summary MethodFact::sig.ioSync；
    //   构造器同理，查不到 false）。genConstructor 分支同样覆盖 —— 入口 RAII。
    const bool methIoSync = [this, &decl]() {
        if (decl.isConstructor) {
            if (const meta::MethodFact* c = C.env->view() ? C.env->view()->ctor(decl.receiverType) : nullptr)
                return c->sig.ioSync;
            return false;
        }
        if (const meta::MethodFact* mf = C.env->method(decl.receiverType, decl.name))
            return mf->sig.ioSync;
        return false;
    }();
    IoSyncScope ioSyncScope(C, methIoSync);

    // feature-24 批 4：methodDefaultArgs_ / fnParamCppTypes_（构造器）/
    //   methodParamCppTypes_ / ctorTemplateParams_ / fnInterfaceParams_ / methodInterfaceParams_
    //   的全部注册已收敛到 CgModuleEnv::initFromSummary（唯一派生点）；此处只保留
    //   生成期状态（C.syms.fnCallbackParams_ / C.syms.methodCallbackParams_）。
    // bug-07：方法 FunctionType 形参回调注册（仿函数侧 C.syms.fnCallbackParams_ 先例）。
    // 仅模板方法 + 参数 FunctionType 含"非 receiver 泛型名"（方法自身裸泛型 U）才注册。
    // receiver 泛型区分信号：T ∈ receiverTypeArgs（如 Box<T>::useCb(v:T, cb:fun(T)->T)）
    // 的形参不注册/不包装（t8/GenericRecordMethodDefaultArgsFilled 回归——receiver 已
    // 实例化、形参具体化为 std::function<int(int)>，裸 lambda 隐式转换即可）；仅含
    // 方法自身新泛型 U（∉ receiverTypeArgs，如 apply(f:fun(U)->U)）才注册。注册键 =
    // "ReceiverType.methodName"（genMethodCall 查询键 methodDefKey 归一化后匹配）。
    if (!decl.isConstructor) {
        C.syms.methodCallbackParams_.erase(decl.receiverType + "." + decl.name);
        std::vector<std::string> mtparams = C.typeSys->collectMethodTParams(decl);
        if (!mtparams.empty()) {
            std::set<std::string> recvGen(decl.receiverTypeArgs.begin(),
                                          decl.receiverTypeArgs.end());
            for (size_t i = 0; i < decl.params.size(); ++i) {
                if (decl.params[i].type
                    && dynamic_cast<const FunctionType*>(decl.params[i].type.get())) {
                    std::set<std::string> pGen;
                    C.typeSys->collectTParams(*decl.params[i].type, pGen);
                    bool hasNonRecv = false;
                    for (auto& g : pGen)
                        if (!recvGen.contains(g)) { hasNonRecv = true; break; }
                    if (hasNonRecv)
                        C.syms.methodCallbackParams_[decl.receiverType + "." + decl.name]
                            .emplace_back(i, C.typeSys->mapType(*decl.params[i].type));
                }
            }
        }
    }
    // Phase 3-⑥ 根因 B（构造侧）：构造函数 NamedType 类型别名回调形参注册进
    // C.syms.fnCallbackParams_[receiverType]（仿 G3 fnInterfaceParams_ 的 ctor 分支，genCallExpr
    // isCtor 分支 calleeName = 记录名查表即命中）。仅模板构造函数（collectMethodTParams
    // 非空，如 B<T> 的 receiverTypeArgs T）+ NamedType 非堆模板类型别名（Transform 函数/
    // 联合类型别名）才注册：`B(f: Transform<T>)` 传裸闭包时调用点包装
    // std::function<int(int)>(lambda) → B_ctor 的 T 可从形参推导。record（恒堆）非回调。
    // 方法侧无需等价注册：方法模板参数 T 从 receiver 推导后形参具体化，裸 lambda 隐式
    // 转换即可（t8 实测；且注册键 ReceiverType.methodName 对泛型 receiver 的调用点
    // canonicalName 含类型实参无法匹配）。
    if (decl.isConstructor) {
        C.syms.fnCallbackParams_.erase(decl.receiverType);
        std::vector<std::string> ctparams = C.typeSys->collectMethodTParams(decl);
        if (!ctparams.empty()) {
            for (size_t i = 0; i < decl.params.size(); ++i) {
                if (decl.params[i].type) {
                    // bug-07：构造参数直接写泛型函数类型（`Box(f: fun(U)->U)`）→ 内联
                    // FunctionType 同样注册回调（仿函数侧 genFunDecl L123-125）；仅模板
                    // 构造（collectMethodTParams 非空，U ∈ 方法模板参数）才注册。
                    if (auto* ft = dynamic_cast<const FunctionType*>(decl.params[i].type.get())) {
                        C.syms.fnCallbackParams_[decl.receiverType].emplace_back(i, C.typeSys->mapType(*ft));
                        continue;
                    }
                    if (auto* nt = dynamic_cast<const NamedType*>(decl.params[i].type.get())) {
                        if (!C.types.typeAliasTemplateParams_.contains(nt->name)) continue;
                        auto rt = C.types.registeredTypes_.find(nt->name);
                        if (rt != C.types.registeredTypes_.end() && !rt->second)
                            C.syms.fnCallbackParams_[decl.receiverType].emplace_back(i, C.typeSys->mapType(*decl.params[i].type));
                    }
                }
            }
        }
    }
    // ============================================================
    // bug-128（B3）：登记方法**声明侧**的 C++ 返回类型（A 遍——调用点可能先于
    // 方法体生成，如 `main` 在方法定义之前；B 遍的 retType 段此时还没跑）。
    // 逻辑与下方 B 遍 retType（`isFuncAliasRet` / FunctionType 泛型判断）逐字一致：
    //   · 返回函数类型别名或含「非方法模板参数」的自由泛型 ⇒ "auto"（体推导）；
    //   · 其余 ⇒ mapType（具体签名 = `aura_rt::CallableObj<...>*`）。
    // 键与 methodParamCppTypes_ 同款：`ReceiverType.methodName`。
    // 用途：`let f = h.make(1)` 的初始化器是方法调用返回 CallableObj 时，genLetStmt
    //   按 CallableObj<...>* 定型并根化（否则 `auto f` ⇒ 调用点生成直呼 `f()`）。
    // ============================================================
    if (!decl.isConstructor) {
        // bug-173：方法位不做 A1 返回位特化（与 Sema checkMethodBody 的取值一致 ——
        //   半同步会造出「定义 int32_t get()、调用点按 Any 定型」的坏 C++）。
        std::string declaredRet = decl.returnType ? C.typeSys->mapType(*decl.returnType) : "void";
        if (decl.returnType && C.typeSys->isFuncAliasRet(decl.returnType.get())) {
            declaredRet = "auto";
        } else if (decl.returnType
                   && dynamic_cast<const FunctionType*>(decl.returnType.get())) {
            std::vector<std::string> mparams = C.typeSys->collectMethodTParams(decl);
            std::set<std::string> retGen;
            C.typeSys->collectTParams(*decl.returnType, retGen);
            for (auto& g : retGen)
                if (std::ranges::find(mparams, g) == mparams.end()) {
                    declaredRet = "auto";
                    break;
                }
        }
        C.syms.declaredMethodRetTypes_[decl.receiverType + "." + decl.name] = declaredRet;
    }
    if (decl.isConstructor) {
        if (declarationsOnly) {
            // A 遍：生成 ctor 前向声明（调用点可能先于定义生成，如 main 在前调用 Counter()）
            std::vector<std::string> tparams = C.typeSys->collectMethodTParams(decl);
            std::string tprefix;
            if (!tparams.empty()) {
                tprefix = "template<";
                for (size_t i = 0; i < tparams.size(); ++i) {
                    if (i > 0) tprefix += ", ";
                    tprefix += "typename " + tparams[i];
                }
                tprefix += ">\n";
            }
            h << tprefix << constructorSignature(decl, tparams) << ";\n";
        } else {
            genConstructor(cpp, decl);  // 构造函数体只在定义阶段生成
        }
        return;
    }
    if (declarationsOnly) return;  // 方法声明已在 struct 内部，无需重复

    bool isCoro = C.env->isCoroutineMethod(decl.receiverType, decl.name);
    // feature-15 终态 A：方法入口的协程标记 / 闭包协程标记 / future 表清空，以及返回上下文，
    //   统一由本函数栈上的 FunctionGenContext c（= mctx）承担 —— 出作用域即天然隔离。

    std::vector<std::string> tparams = C.typeSys->collectMethodTParams(decl);
    // feature-15 S3a-6：ctx 声明上移（同 genFunDecl）；Guard 仍在 genBlock 之前。
    FunctionGenContext mctx;
    mctx.tParams = tparams;
    FunctionGenContext& c = mctx;   // 终态 A：本入口的上下文引用

    // 模板前缀：struct 模板参数（receiverTypeArgs）与方法自身模板参数（非 receiver
    // 泛型）必须分开两个 template 列表——`template<T> template<U> U Box<T>::apply(...)`
    // 是 C++ 成员函数模板的类外定义形式；合并 `template<T,U>` 会 no declaration matches
    //（struct 内声明只列方法模板参数 U，见 PendingMethod.templateParams）。非模板 struct
    //（receiverTypeArgs 空）或非模板方法（方法参数空）退化为单个列表，与既有输出一致。
    std::string tprefix;
    if (!decl.receiverTypeArgs.empty()) {
        tprefix += "template<";
        for (size_t i = 0; i < decl.receiverTypeArgs.size(); ++i) {
            if (i > 0) tprefix += ", ";
            tprefix += "typename " + decl.receiverTypeArgs[i];
        }
        tprefix += ">\n";
    }
    std::set<std::string> recvGen(decl.receiverTypeArgs.begin(),
                                  decl.receiverTypeArgs.end());
    std::vector<std::string> methodTParams;
    for (auto& g : tparams)
        if (!recvGen.contains(g)) methodTParams.push_back(g);
    if (!methodTParams.empty()) {
        tprefix += "template<";
        for (size_t i = 0; i < methodTParams.size(); ++i) {
            if (i > 0) tprefix += ", ";
            tprefix += "typename " + methodTParams[i];
        }
        tprefix += ">\n";
    }

    // 构建带模板参数的接收者类型名（只用 receiverTypeArgs——receiver 自身的泛型
    // 参数；方法模板参数还可能含方法自身泛型（如形参 U），拼进 receiver 会造成
    // 多拼（M1：Box<A,T,U>），故不复用全部 tparams）
    std::string recvFullType = decl.receiverType;
    if (!decl.receiverTypeArgs.empty()) {
        recvFullType += '<';
        for (size_t i = 0; i < decl.receiverTypeArgs.size(); ++i) {
            if (i > 0) recvFullType += ", ";
            recvFullType += decl.receiverTypeArgs[i];
        }
        recvFullType += '>';
    }

    clearVarTrackingState();

    // ============================================================
    // 🔴 R-1（GLM 终审）：生成期**硬失败** —— `C.types.enumTypes_` 装填时序的兜底
    // ============================================================
    // 判据：`decl.receiverType` 命中【已声明的 enum】（AST 侧真源 = 第一遍收集的
    //   `C.types.declaredEnumNames_`，§4.4-⑨ 改动 2），**却**查不到 `C.types.enumTypes_`（Sema 结果真源）。
    //   ⇒ 这只可能是**装填晚于本轮生成**（§4.8 Step 0 要拦的就是它）。
    // 为什么必须**硬失败**、不得静默：静默的后果不是「少个 const」而是**走错整条通路**——
    //   接收者会被当成既有「record 指针接收者」⇒ ①无条件设 `_this`、产
    //   `aura_rt::GcRootHandle<Color*> _this(this, …)`（把 enum 值当 GC 对象的**错误根**
    //   + `self` 生成 `_this.get()` 而 `_this` 语义已错）；②值接收者的入口拷贝不注入
    //   ⇒ 体内 `self == Color.Red` 变**指针与值比较** ⇒ 坏 C++。
    // 判据来源的正当性：`C.types.declaredEnumNames_` 只在**声明级**判「Sema 数据是否已到」，与 E-1
    //   删掉的 `enumTypeNames_`（表达式级变体访问判定 ⇒ 影子变量误判面）用途正交；
    //   它不参与任何生成决策，唯一产出是硬报错。
    // 落笔后**立即 return**：错误已报，本方法不该再产任何 C++。
    if (C.types.declaredEnumNames_.contains(decl.receiverType) && !C.types.enumTypes_.contains(decl.receiverType)) {
        C.error(decl, "enum receiver '" + decl.receiverType + "' is declared but missing from the enum "
              "SemType table (C.types.enumTypes_); internal ordering bug - the enum SemType map must be "
              "filled before generating any declaration (see change.md §4.8 Step 0)");
        return;
    }

    // 🔴 A-1 撤销（主人裁定 2026-10-14）：接收者是不是 **enum 壳**（值类型）？
    //   窄守卫 = 只认 enum（`C.types.enumTypes_`）。**不得**放宽成 `isValueType(decl.receiverType)`：
    //   那个 API 对「接口默认方法 receiver（值视图，靠 `_self_root` 句柄）」等也返回 true
    //   ⇒ 会连带改掉既有语义。
    //   用途（本批收敛为两处）：①跳过 `_this` GC 句柄；②类外定义追加 ` const`。
    const bool valueReceiver = C.types.enumTypes_.contains(decl.receiverType);

    // 🔴 feature-20 批 3（报红 B3-4）：enum 接收者的 C++ 壳名必须过 `safeName`——壳头由
    //   `genEnumDecl` 用 `safeName(decl.name)` 生成（`enum type class` ⇒ `struct class_`），
    //   而类外定义逐字用 `decl.receiverType` ⇒ 产出 `int32_t class::pick_one() const`（坏 C++，
    //   只有 `g++` 能抓；§4.7.4 的 `CodeGenEnumMatchEnumNameSafeName` 明写「不含 `class::`」）。
    //   窄守卫（仅 enum 接收者）⇒ record / 接口接收者签名**逐字不变**。
    if (valueReceiver) recvFullType = meta::AuraNames::safeName(recvFullType);
    // bug-171（2026-12-13）：**record 接收者的 C++ 名必须过 `recordCppName`**。
    //   修前 `recvFullType` 恒为 Sema 源名 ⇒ 对**导入 record** 产出
    //   `aura_rt::FrameSlot<Pt*> _this(_rf_0, this)`（裸 `Pt`）⇒ g++ `'Pt' has not been
    //   declared`（171 的 ② 号损坏；简报初版只列了 ①③，这条是探针额外暴露的）。
    //   本模块 record 由 `recordCppName` 原样返回 ⇒ 产物逐字不变。
    else recvFullType = C.env->recordClassName(recvFullType);

    // 跟踪方法接收者 self 的类型
    if (!decl.receiverTypeArgs.empty() || !C.types.registeredTypes_.contains(decl.receiverType) || C.types.registeredTypes_[decl.receiverType])
        ; // self 通常为指针类型
    else
        C.types.valueTypeVarNames_.insert(decl.receiverName);

    auto savedCallableObjVars = C.syms.callableObjVars_;   // feature-06：方法级快照（尾部恢复）
    C.fn.ioInScope_ = false;
    for (auto& p : decl.params) {
        if (p.name == "io") C.fn.ioInScope_ = true;   // #46：形参名即生成的 C++ 变量名
        registerParamTracking(p);
        registerRawParamTracking(p);
        // feature-06：函数类型形参注册（见 genFunDecl 同款注释——方法体/闭包体直呼
        // fn(args) → fn->invoke(fn, args)）
        if (C.typeSys->isFunctionTypedParam(p))
            C.syms.callableObjVars_.insert(meta::AuraNames::safeName(p.name));
    }

    // bug-173：方法位不做 A1 返回位特化（理由见 genMethodDecl 同位处注释）
    std::string retType = decl.returnType ? C.typeSys->mapType(*decl.returnType) : "void";
    // plan12 对称（对照 funSignature）：返回泛型函数类型别名（如 Mapper<A,U>）或
    // 直接写泛型函数类型（fun(U,T)->U，且含"未在方法模板参数中的闭包自身泛型"）→
    // 返回类型写 auto——闭包自身泛型 U/T 未在方法模板参数中，显式写
    // std::function<U(U,T)> 会 'U' was not declared（M1/M5）；返回类型由闭包体推导。
    // 若返回泛型均在方法模板参数中（如 Box<T>::identity() -> fun(T)->T 的 T），
    // 保持显式返回类型（ClosureRefsOuterMethodTParamNoShadow 回归）。
    if (decl.returnType && C.typeSys->isFuncAliasRet(decl.returnType.get()))
        retType = "auto";
    else if (decl.returnType
             && dynamic_cast<const FunctionType*>(decl.returnType.get())) {
        std::set<std::string> retGen;
        C.typeSys->collectTParams(*decl.returnType, retGen);
        for (auto& g : retGen)
            if (std::ranges::find(tparams, g) == tparams.end()) {
                retType = "auto";
                break;
            }
    }

    // 存储 C++ 返回类型，供 genReturnStmt 生成正确 RecordExpr
    // feature-15 S1/S3a-6：返回上下文写入 ctx（mctx 已在上方 tparams 处声明）
    fillReturnCtx(decl.returnType.get(), retType, mctx);
    mctx.isCoroutine = isCoro;
    // feature-15 终态 A：无 Guard —— c 是本方法栈上局部 ctx 对象。

    // 检测方法名与 receiver 的字段名是否冲突，冲突时加 _fun 后缀
    std::string methodCppName = meta::AuraNames::safeName(decl.name);
    auto fnIt = C.types.structFieldNames_.find(decl.receiverType);
    if (fnIt != C.types.structFieldNames_.end() && fnIt->second.contains(methodCppName))
        methodCppName += "_fun";

    // 协程方法：签名包 aura_rt::task<ret>（对照函数侧 funSignature L739）。
    // NoneType → void（task<void> 有 return_void()，task<NoneType> 没有）；auto（泛型
    // 闭包返回）保持 auto，与 struct 内声明（C.types.pendingMethods_ 收集）一致。
    std::string sigRet = retType;
    // 方法 NoneType 返回 → void（无条件，对齐函数侧 funSignature:272；非协程方法签名
    // 也统一为 void，与声明侧 CodeGen.cpp C.types.pendingMethods_ 一致——否则 NoneType 签名 +
    // 体末无 return 走到 non-void 末尾 → GCC ud2 → SIGILL 0xC00000DD）
    if (sigRet == "aura_rt::NoneType") sigRet = "void";
    if (isCoro && sigRet != "auto") {
        sigRet = "aura_rt::task<" + sigRet + ">";
    }
    // ============================================================
    // bug-171（2026-12-13，业主定稿 `out.md` §4.1）：**适配器单轨**的签名
    //
    //   impl 方法不再生成 `Rec::method` 成员定义 —— 那等于给**别的模块的 struct** 加成员，
    //   C++ 根本不可能（171 的 ① 号损坏：`int32_t Pt::side()` ⇒ `'Pt' has not been declared`）。
    //   改为适配器静态成员：`Adapter::methodImpl(Rec* __owner, ...)`：
    //     · 定义在 **cpp**（方法体不膨胀 header，out.md §6-2）
    //     · `Rec* __owner` 取代隐式 `this`；body 里 `_this` 帧槽绑 `__owner`，
    //       方法体其余代码**零改动**（`self` 仍经 `mctx.methodThisHandle` → `_this.get()`）
    //     · `methodFn(GcObject* self)` 只做转发（`self->owner` → `methodImpl`）——
    //       接口视图 `{fn, self}` 仍以 `Fn` 为字段，故两入口并存，但**方法体只有一份**
    //   只对「非构造 / 有 impl 接口 / 非泛型 record / 非 enum 值接收者」生效；
    //   enum 值接收者的适配器形态不同（owner 是值、desc 无指针扫描）⇒ 保持旧路径。
    // ============================================================
    // bug-171：**最终门槛**再加一条「适配器确实声明过 Impl」——`genIfaceAdapter*` 会跳过
    //   默认方法 / CppBridge / 含自由泛型的方法（如 `apply(f: fun(U) -> U)`，视图里无法
    //   表达 `std::function<U(U)>`）⇒ 它们没有 `Impl` 声明，必须保持旧 `Rec::method` 路径，
    //   否则「有定义无声明」⇒ g++ `no declaration matches`（实测踩到）。
    const bool adapterTrack = !decl.isConstructor && !decl.implInterface.empty()
        && decl.receiverTypeArgs.empty() && !valueReceiver
        && C.env->adapterImplDeclaredFor(decl.receiverType + "." + decl.name);
    auto appendParams = [&](std::string& s) {
        for (size_t i = 0; i < decl.params.size(); ++i) {
            if (i > 0) s += ", ";
            const std::string ptype = decl.params[i].type
                ? C.typeSys->mapParamType(*decl.params[i].type) : std::string("auto");
            s += ptype + " " + meta::AuraNames::safeName(decl.params[i].name);
            // Bug B 同步修复：堆类型参数加 _raw 后缀，方法体入口用 GcRootHandle 包装
            // P1：接口视图参数同样加 _raw，方法体入口用 ViewRoot 包裹（self 跨 GC 保护）
            if (decl.params[i].type
                && (CgTypeSystem::isGcPointerType(ptype) || C.typeSys->isIfaceViewTypeName(ptype)))
                s += "_raw";
        }
    };
    std::string sig;
    if (adapterTrack) {
        // feature-24 批 5（A5）：适配器全名走 C.env->adapterRef（adapterOwner 唯一模块 +
        //   ModuleView::adapterCppName）；失败回退旧 ifaceAdapterCppName。
        std::string adapterFull;
        if (const auto aref = C.env->adapterRef(decl.receiverType, decl.implInterface,
                                              decl.name, /*wantImpl=*/true);
            aref.hasOwner && !aref.cppName.empty())
            adapterFull = aref.cppName;
        else {
            const auto an = C.env->adapterNameFor(decl.receiverType, decl.implInterface);
            adapterFull = an.full() + "::" + meta::AuraNames::safeName(decl.name) + "Impl";
        }
        sig = sigRet + " " + adapterFull + "("
            + recvFullType + "* __owner";
        // ⚠️ `appendParams` 只在 i>0 时加 ", " ⇒ 这里有前置参数 `__owner`，
        //    必须**先补逗号**，否则粘连成 `__ownerPoint* other_raw`（实测 used/6 红：
        //    `expected ',' or '...' before '*' token`）。171 的 `side()` 无参数 ⇒ 探针不暴露。
        if (!decl.params.empty()) sig += ", ";
        appendParams(sig);
        sig += ")";
    } else {
        sig = sigRet + " " + recvFullType + "::" + methodCppName + "(";
        appendParams(sig);
        // 🔴 硬约束 (d)（本轮重写 A-1 时发现的**相邻缺口**，不在主人原话的三条内）：
        //   enum 壳的成员函数必须 ` const`。理由：变体单例声明为 `static const Color Red;`，
        //   而 Aura 侧 `Color.Red.hex()`（在**变体单例**上调方法）生成的 C++ 是 `Color::Red.hex()`
        //   ⇒ 非 const 成员函数会报 "passing 'const Color' as 'this' argument discards
        //   qualifiers" ⇒ 坏 C++（既有形态 2 的 `ErrorCode.not_found.describe()` 同样中招）。
        //   值接收者无任何可变状态（壳只有 `_tag`；Sema 的深只读也禁止经 enum 值写字段）
        //   ⇒ 加 const 无语义损失；`self` 是入口按值拷贝出来的 `const Color` 局部副本取字段/比较均合法。
        sig += valueReceiver ? ") const" : ")";
    }

    // 模板方法 / 返回类型推导方法（auto）：体放入头文件（跨模块可见）——
    // 模板参数非空（模板方法）或返回类型为 auto（泛型闭包/函数式别名，返回类型依赖
    // 闭包体推导，定义须在使用点可见，否则跨模块调用点无法推导 auto）
    // bug-171：单轨方法的定义**恒进 cpp**（adapter 的 `methodImpl` 声明在 header、
    //   定义在 cpp 才不会多 TU 重复定义；且方法体可引用 cpp 内的 thunk/闭包）。
    std::ostream& out = (!adapterTrack && (!tparams.empty() || retType == "auto"))
        ? static_cast<std::ostream&>(h)
        : static_cast<std::ostream&>(cpp);

    out << tprefix << sig << " {\n";
    // feature-15 S6-B1（change.md §6.6）：进入本方法帧（必须早于 `_this` / 形参根化）。
    FrameIdGuard _fg(C, out);
    mctx.receiverCppType = recvFullType;   // bug-24：**两路都保留**——值接收者的嵌套闭包捕获仍走
                                              //  cap_recv 槽（槽值取 receiverThisSourceExpr()；无句柄
                                              //  上下文时它返回 "this" = 壳对象地址，语义正确）。
    if (valueReceiver) {
        // 🔴 硬约束 (b)（值语义 = **方法体入口按值拷贝**，取代原 (i) `(*this)`）：
        //   ① 协程安全：副本落**协程帧**内 ⇒ 跨 `co_await` / `spawn` / `sync` 挂起仍有效
        //      （(i) 的 `(*this)` 指向的可能是临时值，如 `Color.Red.hex()`，挂起期间已析构）。
        //   ② 无可观察差异：enum 值**深只读** + 壳内**只有** `_tag`（形态 2 的关联值走静态
        //      访问器、不存进壳）⇒ 拷贝只搬一个 tag，无 GC 指针、无别名面。
        //   ③ **不设** `ctx().receiverName` / `ctx().methodThisHandle`（沿用硬约束 (a) 的守卫）
        //      ⇒ `genIdentifier` 对 `self` 落到 `safeName(e.name)` = `self`，正好命中本局部副本；
        //      `self.m()` / `self.f` 的 `.` 由**既有**值类型登记（上方 C.types.valueTypeVarNames_）覆盖。
        out << "  const " << recvFullType << " " << meta::AuraNames::safeName(decl.receiverName) << " = *this;\n";
    } else {
        mctx.receiverName = decl.receiverName;
        // #56：方法体入口 this 保护——this 是隐式 prvalue（无参数位、不能绑 Ref 模式），
        // 值模式构造。非协程 ThreadLocal（与函数参数同级成本）；协程 Global（帧跨
        // co_await 挂起、恢复线程可能切换，对齐闭包 _this_root 先例）。体内 self 经
        // ctx().methodThisHandle 映射 "_this.get()"（genIdentifier）。
        mctx.methodThisHandle = "_this";
        // feature-15 S9-C2（形态统一）：接收者 = FrameSlot 薄句柄（带 `.get()`）。
        //   帧链是全局侵入链（与线程无关）⇒ 不再需要 Global/ThreadLocal 区分。
        //   S9-C7：旧轨的 GcRootHandle 分支已删除。
        // bug-171：单轨的 `methodImpl` 是**静态成员**（没有隐式 this）⇒ 帧槽绑显式参数
        //   `__owner`；方法体里 `self` 仍解析成 `_this.get()` ⇒ body 零改动。
        out << "  aura_rt::FrameSlot<" << recvFullType << "*> _this(_rf_"
            << C.fn.currentFrameId_ << ", " << (adapterTrack ? "__owner" : "this") << ");\n";
        C.syms.gcRootTypes_["_this"] = recvFullType + "*";
    }
    // Bug B 同步修复：方法体入口为堆类型参数生成 GcRootHandle 包装
    // 签名形如 `Tree<T>::map(Tree<U>* node_raw)`，此处生成 `GcRootHandle<decltype(node_raw)> node(node_raw);`
    // 用 decltype 避免泛型方法中未绑定模板参数无法解析的问题
    // P1：接口视图参数 → ViewRoot 包裹（视图含 self 裸指针，compact 不重写栈上指针，
    //     必须注册 self 为 GcRootHandle，GC 后 get() 重建视图取最新 self）
    for (auto& p : decl.params) {
        if (!p.type) continue;
        std::string ptype = C.typeSys->mapParamType(*p.type);
        std::string varName = meta::AuraNames::safeName(p.name);
        if (CgTypeSystem::isGcPointerType(ptype)) {
            // feature-15 S9-C2（形态统一）：方法形参同 genFunDecl —— FrameSlot 薄句柄
            //   S9-C7：旧轨的 GcRootHandle 分支已删除。
            out << "  aura_rt::FrameSlot<decltype(" << varName << "_raw)> " << varName
                << "(_rf_" << C.fn.currentFrameId_ << ", " << varName << "_raw);\n";
        } else if (C.typeSys->isIfaceViewTypeName(ptype)) {
            out << "  aura_rt::ViewRoot<decltype(" << varName << "_raw)> "
                << varName << "(" << varName << "_raw);\n";
        } else if (ptype == "aura_rt::reflect::Any") {
            // feature-21 P8（2.8 / P0-2 第二路径）：Any 形参 —— v.p 是 GC 指针，
            //   Ref 模式根把 ptr_ref_ 指到形参自身的 v.p（之后形参被改写，GC 读到新值）。
            out << "  aura_rt::GcRootHandle<aura_rt::GcObject*> _any_p_" << varName
                << "(" << varName << ".v.p);\n";
            // D13：登记 Any 变量名 —— 闭包捕获时 desc 走 anySlotOffsets（kind-aware）
            C.syms.anyValueVarNames_.insert(varName);
        }
    }
    // ---- 🔴 feature-18 P4a 批 2（A7b，change.md §3.2）：方法体入口注入逻辑栈帧 ----
    // 同 genFunDecl；键 = `ReceiverType.method`（与 A 遍钩子 CodeGen.cpp:748 的 rec.name 同源）。
    // ⚠️ 构造器**不走此处**：`:524-542` 的 `if (decl.isConstructor) { …; return; }` 已早退
    //   ⇒ 不得为构造器补注入（红线 R6 / change.md §3.1.2 缺口 D，留 P4b）。
    // 批 D（D4）：方法体入口同样无条件注入调用深度守卫（同 genFunDecl 口径）。
    if (decl.body) {
        out << "  aura_rt::CallDepthGuard _cdg_" << static_cast<uint32_t>(decl.line) << ";\n";
        C.stmts->emitEntryFrame(out, decl.receiverType + "." + decl.name,
                       static_cast<uint32_t>(decl.line), decl);
    }
    if (decl.body) C.stmts->genBlock(out, *decl.body, isCoro, c);
    bool lastIsReturn = decl.body && !decl.body->stmts.empty()
        && dynamic_cast<const ReturnStmt*>(decl.body->stmts.back().get());
    // bug-88：[FIX-B88] 同函数侧 —— 末语句为 `throw` 时不补 co_return（控制流到不了末尾）
    bool lastIsThrow = decl.body && !decl.body->stmts.empty()
        && dynamic_cast<const ThrowStmt*>(decl.body->stmts.back().get());
    // 协程方法末尾无 return 时补 co_return（对齐函数侧 genFunDecl：task<void> 走
    // return_void；仅依赖体内 co_await 也可被识别为协程，但显式 co_return 更稳健）
    if (isCoro) {
        if (!lastIsReturn && !lastIsThrow)
            out << "  co_return;\n";
    } else if (!lastIsReturn && decl.returnType
               && C.typeSys->mapType(*decl.returnType) == "aura_rt::NoneType") {
        // 非协程方法返回 None（签名已映射为 void）且体末尾无 return → 补 return;
        // 显式收尾（void 合法；对齐函数侧 genFunDecl 的补 return 逻辑，M1 终态）
        out << "  return;\n";
    }
    mctx.receiverName.clear();
    mctx.receiverCppType.clear();
    mctx.methodThisHandle.clear();
    out << "}\n\n";
    clearVarTrackingState();
    C.syms.callableObjVars_ = savedCallableObjVars;   // feature-06：方法级恢复（防泄漏到后续函数）
    C.fn.ioInScope_ = false;   // #46：方法级复位（防泄漏到后续函数）
    mctx.ret.elem.clear();   // feature-15 S3a-1：原成员出口清空
}

// 构造函数 ============================================================
// 构造函数生成（plan §4.3）
// ============================================================

void CgDeclEmitter::genConstructor(std::ostream& cpp, const MethodDecl& decl) {
    // bug-184：构造器层 C++ 名作用域（同 genFunDecl 说明）。
    CgNameScopeGuard cgCtorScope(C);
    for (const auto& cgp : decl.params) C.nameScopes->registerCgName(cgp.name);

    // 默认参数表已在 genMethodDecl A 遍收集（methodDefaultArgs_[receiverType]）
    // 提取泛型类型参数（统一用 collectMethodTParams）
    std::vector<std::string> tparams = C.typeSys->collectMethodTParams(decl);
    // feature-15 S3a-6：ctx 声明上移（同 genFunDecl / genMethodDecl）。
    FunctionGenContext cctx;                        // isCoroutine=false，返回上下文全空
    cctx.tParams = tparams;
    FunctionGenContext& c = cctx;   // 终态 A：本入口的上下文引用

    // 构建模板前缀
    std::string tprefix;
    if (!tparams.empty()) {
        tprefix = "template<";
        for (size_t i = 0; i < tparams.size(); ++i) {
            if (i > 0) tprefix += ", ";
            tprefix += "typename " + tparams[i];
        }
        tprefix += ">\n";
    }

    // 构建带模板参数的完整类型名（如 Pair<A, B>）。
    // bug-07：仅用 receiverTypeArgs（receiver 自身泛型）拼 <...>——方法与构造的自身
    // 裸泛型 U（如 Box(f: fun(U)->U) 的 U）不是 receiver 模板参数，拼入会造成
    // `Box<U>*`（Box 非模板 record → 'Box' is not a template）。对照 genMethodDecl
    // recvFullType（L432-440）同样只用 receiverTypeArgs（M1 防多拼）。
    std::string fullType = decl.receiverType;
    if (!decl.receiverTypeArgs.empty()) {
        fullType += '<';
        for (size_t i = 0; i < decl.receiverTypeArgs.size(); ++i) {
            if (i > 0) fullType += ", ";
            fullType += decl.receiverTypeArgs[i];
        }
        fullType += '>';
    }

    const std::string sig = constructorSignature(decl, tparams);

    // 模板构造函数：体放入头文件（跨模块可见）
    std::ostream& out = tparams.empty()
        ? static_cast<std::ostream&>(cpp)
        : *C.out.headerStream_;

    out << tprefix << sig << " {\n";
    // 批 D（D4）：构造器入口同样无条件注入调用深度守卫（与 genFunDecl/genMethodDecl 同口径；
    //   构造器在 genMethodDecl :652-669 早退经 genConstructor 生成，故单独在此注入）。
    out << "  aura_rt::CallDepthGuard _cdg_" << static_cast<uint32_t>(decl.line) << ";\n";
    // feature-15 S6-B1（change.md §6.6）：进入本构造函数帧（必须早于 self/形参根化）。
    FrameIdGuard _fg(C, out);
    // #52：ctor receiver self 包装为 GcRootHandle + 类型表注册——
    // (a) ctor 体字段赋值经 self.get()（字段初始化 alloc 触发 GC 不悬垂）；
    // (b) 闭包捕获 self 自动走 init-capture 分支（GcRootHandle<fullType*>(self.get(),
    //     Global)，ExprClosure 的 GC 根分支）——闭包逃逸存字段后 compact 安全；
    // (c) 嵌套闭包传播自动（类型表整个 ctor 生成期存活）。
    // C.syms.gcRootTypes_ 用 fullType+"*"（闭包作用域内 decltype(self_raw) 不可见）。
    // 注意：不设 ctx().receiverName（ctor 是静态工厂 X* X_ctor(...)，无 this，
    // 设了会把 self 误映射 this 坏 C++——预存在设计，保持）。
    std::string recvName = meta::AuraNames::safeName(decl.receiverName);
    out << "  " << fullType << "* " << recvName << "_raw = aura_rt::gc_alloc<"
        << fullType << ">(&" << fullType << "::_desc);\n";
    // feature-15 S9-C2（形态统一）：ctor self = FrameSlot 薄句柄（带 `.get()`）⇒ 登记类型表。
    //   S9-C7：旧轨的 GcRootHandle 分支已删除。
    out << "  aura_rt::FrameSlot<" << fullType << "*> " << recvName << "(_rf_"
        << C.fn.currentFrameId_ << ", " << recvName << "_raw);\n";
    C.syms.gcRootTypes_[recvName] = fullType + "*";
    // #46：ctor 形参含 io（record 构造带 Io 形参）→ 体生成期间 C.fn.ioInScope_ = true
    C.fn.ioInScope_ = false;
    // feature-15 S1：ctor 函数体上下文（修 H1/H2）—— 不接管 C.fn.ioInScope_（:973/:1001/:1016 自管）
    // feature-15 终态 A：无 Guard —— c 是本构造函数栈上局部 ctx 对象。
    const auto savedCtorCallableObjVars = C.syms.callableObjVars_;   // feature-06：ctor 级快照（尾部恢复）
    // bug-69：ctor body 入口为堆类型/接口视图形参生成 GcRootHandle/ViewRoot 包装
    // （对照 genFunDecl / genMethodDecl 的形参包装循环）。ctor 形参未持根时，
    // ctor 体内 major GC（compact）移动对象 → 形参旧地址悬垂 → 写字段/解引用 UAF。
    // 签名形如 `X* X_ctor(Point* init_raw)`，此处生成
    // `GcRootHandle<decltype(init_raw)> init(init_raw);`；用 decltype 而非显式 ptype
    // 可避开泛型闭包中未绑定模板参数无法在函数作用域解析的问题。
    for (auto& p : decl.params) {
        if (!p.type) continue;
        std::string ptype = C.typeSys->mapParamType(*p.type);
        std::string varName = meta::AuraNames::safeName(p.name);
        if (CgTypeSystem::isGcPointerType(ptype)) {
            // feature-15 S9-C2（形态统一）：ctor 形参同 genFunDecl —— FrameSlot 薄句柄
            //   S9-C7：旧轨的 GcRootHandle 分支已删除。
            out << "  aura_rt::FrameSlot<decltype(" << varName << "_raw)> " << varName
                << "(_rf_" << C.fn.currentFrameId_ << ", " << varName << "_raw);\n";
        } else if (C.typeSys->isIfaceViewTypeName(ptype)) {
            out << "  aura_rt::ViewRoot<decltype(" << varName << "_raw)> "
                << varName << "(" << varName << "_raw);\n";
        } else if (ptype == "aura_rt::reflect::Any") {
            // feature-21 P8（2.8 / P0-2 第二路径）：Any 形参 —— v.p 是 GC 指针，
            //   Ref 模式根把 ptr_ref_ 指到形参自身的 v.p（之后形参被改写，GC 读到新值）。
            out << "  aura_rt::GcRootHandle<aura_rt::GcObject*> _any_p_" << varName
                << "(" << varName << ".v.p);\n";
            // D13：登记 Any 变量名 —— 闭包捕获时 desc 走 anySlotOffsets（kind-aware）
            C.syms.anyValueVarNames_.insert(varName);
        }
    }
    for (auto& p : decl.params) {
        if (p.name == "io") C.fn.ioInScope_ = true;
        // feature-06：ctor 函数类型形参（fun(U)->U 等）注册为 CallableObj 值变量——
        // ctor 形参现已按 bug-69 加 _raw 并在入口包装为同名句柄，body 内直呼
        // f(args) 时 isFunValueCall 命中 → f->invoke(f, args)（否则 CallableObj 指针
        // 直呼坏 C++）
        if (C.typeSys->isFunctionTypedParam(p))
            C.syms.callableObjVars_.insert(meta::AuraNames::safeName(p.name));
        // bug-69：注册形参根/视图跟踪 → body 内引用生成 `p.get()`（而非裸 p_raw）
        registerParamTracking(p);   // feature-15 S1：ctor 形参值类型身份（io 等）⇒ 体内用 `.` 而非 `->`
        registerRawParamTracking(p);
    }
    if (decl.body) C.stmts->genBlock(out, *decl.body, false, c);
    // feature-15 S9-C2（形态统一）：self 已是 FrameSlot 薄句柄（带 `.get()`）⇒ 一律取 `.get()`
    out << "  return " << recvName << ".get();\n";
    out << "}\n\n";
    clearVarTrackingState();   // 清类型表等跟踪状态（既有调用，防 "self" 名泄漏到后续函数）
    C.syms.callableObjVars_ = savedCtorCallableObjVars;   // feature-06：ctor 级恢复
    C.fn.ioInScope_ = false;   // #46：ctor 级复位（防泄漏到后续函数）
    cctx.tParams.clear();   // feature-15 S3a-6：ctor 出口复位（原成员已收编）
}

std::string CgDeclEmitter::constructorSignature(const MethodDecl& decl,
                                                  [[maybe_unused]]const std::vector<std::string>& tparams) {
    std::ostringstream sig;
    // bug-07：receiver 泛型仅取 receiverTypeArgs（见 genConstructor 注释，防
    // 方法/构造自身裸泛型 U 拼入造成 `Box<U>*` 非模板 record 错误）
    std::string fullType = decl.receiverType;
    if (!decl.receiverTypeArgs.empty()) {
        fullType += '<';
        for (size_t i = 0; i < decl.receiverTypeArgs.size(); ++i) {
            if (i > 0) fullType += ", ";
            fullType += decl.receiverTypeArgs[i];
        }
        fullType += '>';
    }
    sig << fullType << "* " << decl.receiverType << "_ctor(";
    for (size_t i = 0; i < decl.params.size(); ++i) {
        if (i > 0) sig << ", ";
        sig << (decl.params[i].type ? C.typeSys->mapType(*decl.params[i].type) : "auto")
            << " " << meta::AuraNames::safeName(decl.params[i].name);
        // bug-69：ctor 形参根包装修复——堆类型/接口视图形参加 _raw 后缀，体入口
        // 用 GcRootHandle/ViewRoot 包装为同名变量（对照 genFunDecl 的形参命名约定）。
        // 形参为 GC 指针时体入口须持静态根，否则 ctor 体内 major GC（compact）
        // 移动对象后形参旧地址悬垂（bug-69 根因）。
        if (decl.params[i].type) {
            if (std::string ptype = C.typeSys->mapParamType(*decl.params[i].type); CgTypeSystem::isGcPointerType(ptype) || C.typeSys->isIfaceViewTypeName(ptype)) {
                sig << "_raw";
            }
        }
    }
    sig << ")";
    return sig.str();
}

// ============================================================
// 主入口（plan §5）
// ============================================================

void CgDeclEmitter::genMainEntry(std::ostream& cpp, const FunDecl& mainDecl,
                                    const std::string& nsName) {
    cpp << "\n// ============================================================\n";
    cpp << "// Aura 程序入口\n";
    cpp << "// ============================================================\n";
    cpp << "int main(int /*argc*/, char** /*argv*/) {\n";
    cpp << "  aura_rt::Io io;\n";
    std::string callPrefix = nsName.empty() ? "::aura_main" : nsName + "::aura_main";
    // 分派键 = main 函数名（与 funSignature:228 同一查表 coroutineFunctions_）：
    // main 含挂起点（io 异步 / sync / spawn / channel / 调协程函数）→ 协程 → task<void>；
    // 否则非协程 → aura_main 返回 void，直接调用（无挂起点，不需事件循环）。
    const bool mainIsCoro = C.env->isCoroutineFn(mainDecl.name);
    // bug-36（B6）：判据只看 mainIsCoro（C.env->isCoroutineFn ← summary/CoroAnalysis 的
    //   按函数 fact），**不再**按 C.mod.ioSync_ 直接调用。
    //   feature-24 批 5：`#Io{ sync = true }` 已按函数落地（旧 `#io.sync = true` 指令在
    //   feature-21 Phase 1 移除）。`ioSync` 只豁免 main 内的 io 挂起；channel send/receive
    //   与协程函数/方法调用仍判协程（异步 channel 无同步版本、协程调用必须 co_await）⇒
    //   「ioSync + main 含 channel/协程调用」仍判 Coroutine（`aura_main` 返回 task<void>）。
    //   协程 main 一律由 run_event_loop 驱动（修法 b，与 ioSync 无关）；旧「按 ioSync
    //   返回 void 直接调用」的修法会让 task 析构、懒启动协程体静默不执行，故不采用。
    if (!mainIsCoro) {
        // main 非协程：aura_main 返回 void，直接调用（无挂起点，不需事件循环）
        cpp << "  " << callPrefix << "(io);\n";
        cpp << "  return 0;\n";
    } else {
        // main 协程：aura_main 返回 task<void>，走 run_event_loop
        cpp << "  auto t = " << callPrefix << "(io);\n";
        cpp << "  aura_rt::run_event_loop(t);\n";
        cpp << "  return 0;\n";
    }
    cpp << "}\n";
    (void)mainDecl;
}

} // namespace Aura

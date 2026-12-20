#include "CgExprEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <algorithm>
#include <functional>
#include <sstream>

namespace Aura {

// ============================================================
// ExprClosureGcU.cpp 职责（原 ExprClosureOldPath.cpp）—— feature-12 批次 1/3
//
// 本文件现承载**唯一的泛型闭包生成路径** F（`genGcUClosure`）+ F 域判据
// （`isFClosureDomain`）。历史沿革：
//   - 批次 1（方案 F）：旧实现为「模板 lambda」（[]<typename U>(U x) -> U {...}）；
//     F 改为「生成到 header 的具名模板 struct」__GcUClosure_N：
//       · 类模板参数 = 【借用参数（批次 3 · 方案 D）】+ 捕获槽类型（恒具体）；
//         闭包自身泛型 U 只住在成员函数模板 operator() 里。
//       · struct 定义必须落在【文件作用域】（C++ 禁止局部类有成员函数模板），
//         写入 C.out.closureHeaderStream_ 由 flushClosureHeader 并入 header。
//       · impl 侧只留「gcConstruct<__GcUClosure_N<...>>() + 填槽 + 返回」。
//   - 批次 2/3：三类排除形态（接口 receiver / callableParamIndices /
//     funcTypeHasOwnUnboundGeneric）逐域迁出。
//   - 批次 3 · 5.2 收口（2026-09-16）：旧路径 `genOldPathLambda`（415 行模板 lambda
//     生成器）**正式删除**。最后一个形态（函数式类型别名引入外层模板参数，
//     如 `Mapper<A,U>`）由**方案 D「借用参数」**解决：被 ctx().tParams 剔除的
//     泛型名提升为**类模板参数**——A 在文件作用域是形式参数（占位符，不引用外层），
//     实例化点在方法体内（A 可见）完成绑定。
//
// 语义不变（多态值保留）：同一闭包对象可在不同调用点以不同 U 实例化。
// ============================================================

// feature-12 批次 3 · 5.2（Q3 单点判据合并，2026-09-16）
// 闭包是否属 F 域（genGcUClosure）——分流点（ExprClosure.cpp）与入口守卫
// （下方 genGcUClosure）共调本函数，避免"两处判据拷贝、改动需双改"。
bool CgExprEmitter::isFClosureDomain(const ClosureGenericInfo& gen,
                                     const FuncSemType* inferFst,
                                     const std::vector<std::string>* tParams) const {
    // ① 闭包自身泛型非空
    if (!gen.genericParams.empty() || !gen.returnOnlyGenerics.empty())
        return true;
    // ② 形参含未绑定泛型（方案 D 扩展）：callableParamIndices 中任一形参自身含
    //    未绑定泛型 → 无法由 CallableObj 静态承载 → 走 F（成员函数模板表达）。
    if (inferFst) {
        for (const size_t ci : gen.callableParamIndices) {
            if (ci >= inferFst->paramTypes.size()) continue;
            if (auto* pfs = dynamic_cast<const FuncSemType*>(inferFst->paramTypes[ci].get()))
                if (funcTypeHasOwnUnboundGeneric(pfs, tParams)) return true;
        }
    }
    return false;
}

ClosureExprResult CgExprEmitter::genGcUClosure(const FunExpr& e,
                                         const ClosureCaptureInfo& cap,
                                         const ClosureGenericInfo& gen,
                                         bool /*needsMutable*/,
                                         const std::set<std::string>& /*calledCaptures*/,
                                         bool closureIsCoro,
                                         FunctionGenContext& c) {    // 绑定只读别名。
    const std::vector<std::string>& captures = cap.captures;
    bool needsThisCapture = cap.needsThisCapture;
    // A8：原来此处还绑定了 `genericParams` / `returnOnlyGenerics` 两个别名，全函数零引用
    //（仅注释里提到这两个概念；真源 `gen.genericParams` / `gen.returnOnlyGenerics` 在
    // :40 的域判据里直接使用）⇒ 删除这两个死别名。
    // A8：`calledCaptures` 是分流点（ExprClosure.cpp:636 算出）传下来的既有接口参数，
    // 本函数不用它（调用方 ExprClosure.cpp:758 亦有 `(void)calledCaptures;`）⇒ 与同签名
    // 的 `needsMutable` 一致，注释掉参数名而不改签名。

    // F 形态下闭包自身泛型恒非空（分流保证）。
    // ⚠️ feature-12 批次 1（GLM5.3 指令 ③）：**永久范围守卫**——F 只服务泛型域。
    // 若未来有人扩大 F 的适用范围（或误路由），这里干净报错而非产出坏 C++。
    //
    // ⚠️ feature-12 批次 3 · 5.2（2026-09-16，Q3 单点判据合并）：
    // 守卫判据改为共调 `isFClosureDomain`（与分流点同源），消除"两处拷贝、改动需双改"
    // 的隐患（实测漏改过一次，被本守卫拦下）。方案 D 扩展的「形参含未绑定泛型」
    // 也自动纳入两处。
    if (!isFClosureDomain(gen, dynamic_cast<const FuncSemType*>(e.inferredType), &c.tParams)) {
        C.error(e, "internal: genGcUClosure received a non-generic closure "
                 "(F path serves the generic domain only; "
                 "interface-receiver must route to CallableObj / view-slot path)");
    }
    if (cap.needsThisCapture && c.receiverCppType.empty()) {
        C.error(e, "internal: genGcUClosure received an interface-default-method "
                 "receiver closure without a receiver C++ type "
                 "(needs view-slot path: receiverCppType must be set by "
                 "DeclGen's default-method branch)");
    }
    // 唯一编号（确定性：按生成顺序递增，产物可逐字 diff）
    const std::string cls = "__GcUClosure_" + std::to_string(C.fn.gcUClosureCounter_++);

    // ---- 签名 C++ 类型（与 CallableObj 路径同源）----
    auto paramCppType = [&](const size_t pi) -> std::string {
        if (e.params[pi].type) return C.typeSys->mapType(*e.params[pi].type);
        if (auto* fst = dynamic_cast<const FuncSemType*>(e.inferredType);
            fst && pi < fst->paramTypes.size() && fst->paramTypes[pi])
            return C.typeSys->mapSemType(*fst->paramTypes[pi]);
        return "auto";
    };
    std::vector<std::string> paramCpp;
    for (size_t i = 0; i < e.params.size(); ++i) paramCpp.push_back(paramCppType(i));

    // ---- 闭包自身泛型名单（模板头 + 显式实例化用）----
    // genericParams 是 std::set（字典序）；F 的成员模板参数用它——顺序确定。
    //
    // ⚠️ feature-12 批次 1（2026-09-13 实测修正）：**必须从形参/返回类型重新收集**，
    // 不能直接用 gen.genericParams——后者被 analyzeClosureGenerics 的
    // 「FunctionType 返回类型泛型由 invoke_result_t 推导」规则 erase 过
    //（ExprClosureCaptures.cpp:111 `genericParams.erase(g)`）。
    // 该规则是**旧 lambda 路径**的机制（F&& + invoke_result_t），F 路径没有它
    //（成员模板直接推导），erase 后会导致 `U` 未声明 → 坏 C++。
    // 实证：make_mapper 闭包 `fun(items:[T], transform: fun(T)->U) -> [U]` 生成
    // `template <typename T> Array<U>* operator()(...)` → error: 'U' was not declared。
    std::set<std::string> fGenericParams;
    for (auto& p : e.params)
        if (p.type) C.typeSys->collectTParams(*p.type, fGenericParams);
    if (e.returnType) C.typeSys->collectTParams(*e.returnType, fGenericParams);
    // 剔除外层已声明泛型（外层工厂的模板参数不该进闭包成员模板）
    //
    // ⚠️ feature-12 批次 3 · 5.2（方案 D，2026-09-16，GLM5.3 提出）：
    // **被剔除的名字不再丢弃，而是收集为「借用参数」**（borrowedGenerics）。
    // 原因：`__GcUClosure_N` struct 在【文件作用域】，其成员 operator() 的签名若
    // 引用了外层模板参数（如 `fun (self Box<A>)` 的 A），直接写 A 会 `'A' was not
    // declared`。旧路径的模板 lambda 定义在方法体内（A 天然可见），故无此问题。
    // 方案 D：把借用的名字提升为**类模板参数**——`template <typename A> struct
    // __GcUClosure_N`。A 在此是**形式参数（占位符）**，不引用外层 → 文件作用域合法；
    // 实例化点在方法体内（A 可见）→ `__GcUClosure_N<A>` 完成绑定。
    // 语义同构：模板 lambda 对 A 是「名字借用」，D 实现为「类模板参数 + 实例化点绑定」。
    std::vector<std::string> borrowedGenerics;
    for (auto it = fGenericParams.begin(); it != fGenericParams.end(); ) {
        if (std::ranges::find(c.tParams, *it) != c.tParams.end()) {
            borrowedGenerics.push_back(*it);   // 方案 D：收集而非丢弃
            it = fGenericParams.erase(it);
        } else {
            ++it;
        }
    }
    std::vector<std::string> ownGenerics;
    for (auto& g : fGenericParams) ownGenerics.push_back(g);
    // ---- 捕获槽三源（与 CallableObj 路径同构；f 下递归 &f 已删 → cap_self 槽）----
    struct CapSlot { std::string auraKey; std::string slotName; std::string cppType; std::string initExpr; };
    std::vector<CapSlot> slots;
    // bug-71：嵌套闭包捕获「外层闭包的捕获变量」——当前作用域内该名只以槽访问
    // 形式存在（__c_h.get()->cap_x）。返回该表达式串；空串 = 非嵌套情形。
    auto nestedSlotExpr = [&](const std::string& sn) -> std::string {
        if (C.syms.currentClosureCaptures_.empty()) return {};
        const auto it = C.syms.currentClosureCaptures_.find(sn);
        return it == C.syms.currentClosureCaptures_.end() ? std::string() : it->second;
    };
    if (needsThisCapture) {
        // receiver 槽：类型 = receiver C++ 类型（接口默认方法形态下为空——
        // 分流已排除；此处兜底保持原行为不崩）。
        slots.push_back({.auraKey = meta::AuraNames::safeName(c.receiverName), .slotName = "cap_recv",
                         .cppType = c.receiverCppType + "*", .initExpr = receiverThisSourceExpr(c)});
    }
    for (auto& cn : captures) {
        if (needsThisCapture && cn == c.receiverName) continue;
        std::string sn = meta::AuraNames::safeName(cn);
        const std::string nestedSrc = nestedSlotExpr(sn);
        // 递归自引用捕获（let 变量被自身闭包引用）→ 基类指针槽，IIFE 尾部自填
        if (!C.fn.currentLetName_.empty() && cn == C.fn.currentLetName_) {
            slots.push_back({.auraKey = sn, .slotName = "cap_self", .cppType = "aura_rt::GcObject*", .initExpr = "nullptr"});
            continue;
        }
        if (C.syms.gcRootTypes_.count(cn) > 0) {
            // GC 根变量：槽直接存指针（槽即 GC 追踪对象）
            std::string gt = C.syms.gcRootTypes_[cn];
            if (!nestedSrc.empty() && gt.rfind("decltype(", 0) == 0)
                gt = "decltype(" + nestedSrc + ")";
            slots.push_back({.auraKey = sn, .slotName = "cap_" + sn, .cppType = gt,
                             .initExpr = nestedSrc.empty() ? sn + ".get()" : nestedSrc});
        } else if (C.syms.viewRootVarNames_.contains(cn)) {
            // 视图捕获（接口/迭代器视图值）：槽按值存 {fnPtr, self}，desc 复合偏移追踪
            std::string vt = C.syms.viewRootTypes_[cn];
            if (!nestedSrc.empty() && vt.rfind("decltype(", 0) == 0)
                vt = "decltype(" + nestedSrc + ")";
            slots.push_back({.auraKey = sn, .slotName = "cap_" + sn, .cppType = vt,
                             .initExpr = nestedSrc.empty() ? sn + ".get()" : nestedSrc});
        } else {
            // 普通变量（值捕获）
            const std::string src = nestedSrc.empty() ? sn : nestedSrc;
            slots.push_back({.auraKey = sn, .slotName = "cap_" + sn, .cppType = "decltype(" + src + ")", .initExpr = src});
        }
    }
    // ============================================================
    // 第一段：struct 定义 → 写入 C.out.closureHeaderStream_（文件作用域）
    //   template <typename Cap0, ...>
    //   struct __GcUClosure_N : aura_rt::GcObject {
    //       Cap0 cap_0; ...
    //       template <typename U> U operator()(U x) { ...闭包体... }
    //       static const aura_rt::TypeDescriptor& desc() { ... }
    //   };
    // ============================================================
    std::ostringstream hdr;
    // 类模板参数 = 【借用参数（方案 D）】+ 捕获槽类型（恒具体；无捕获时为空模板——
    // 退化为普通 struct）。借用参数在前：它们来自外层模板参数，先声明便于阅读，
    // 且与 capTParams 名（Cap0..）无冲突。
    std::vector<std::string> capTParams;
    for (size_t i = 0; i < slots.size(); ++i)
        capTParams.push_back("Cap" + std::to_string(i));
    std::vector<std::string> allTParams;
    for (auto& bg : borrowedGenerics) allTParams.push_back(bg);   // 方案 D：借用参数
    for (auto& cp : capTParams) allTParams.push_back(cp);
    if (!allTParams.empty()) {
        hdr << "template <";
        for (size_t i = 0; i < allTParams.size(); ++i)
            hdr << (i ? ", " : "") << "typename " << allTParams[i];
        hdr << ">\n";
    }
    hdr << "struct " << cls << " final : aura_rt::CallableObjBase {\n";
    for (size_t i = 0; i < slots.size(); ++i)
        hdr << "    " << capTParams[i] << " " << slots[i].slotName << ";\n";
    hdr << "\n";    // ---- 成员函数模板 operator() 的模板头 ----
    // 闭包自身泛型 U 住在这里（不遮蔽：类模板参数名恒为 Cap0..，与 U 不冲突）
    hdr << "    template <";
    if (ownGenerics.empty()) {
        // 无自身泛型的兜底：给一个【带默认实参】的哑参数，使本函数仍是模板
        // （与非模板成员区分的原意保留）；⚠️ 必须带 `= void` 默认实参——
        // 形参/返回类型都不依赖它，调用点 `f->operator()(args)` 无法推导，
        // 无默认值时 g++ 报 "couldn't deduce template parameter __GcUUnused"
        //（实测 example/used/2.aura 编译失败）。带默认值后无需推导，零影响。
        hdr << "typename __GcUUnused = void";
    } else {
        for (size_t i = 0; i < ownGenerics.size(); ++i)
            hdr << (i ? ", " : "") << "typename " << ownGenerics[i];
    }
    hdr << ">\n";

    // ---- 返回类型（与旧 lambda 同源判定）----
    // 协程闭包 → aura_rt::task<内层>；显式标注 → mapType；Sema 推断 → mapSemType；
    // 其余（含 returnOnlyGenerics 的 auto 兜底）→ decltype(auto)（见下方体末推导）。
    // ⚠️ 旧路径的 `-> auto`（invoke_result_t 兜底）在 F 下不可用（成员模板返回
    // auto 合法，但 returnOnlyGenerics 的 using 声明机制已随之消失）——改用
    // decltype(auto) 由闭包体自身推导。
    c.ret.coroTaskRetCpp = closureIsCoro
        ? (e.returnType ? C.typeSys->mapType(*e.returnType) : std::string("void"))
        : std::string();
    std::string retSig;
    if (closureIsCoro) {
        retSig = e.returnType ? ("aura_rt::task<" + C.typeSys->mapType(*e.returnType) + ">")
                              : std::string("aura_rt::task<void>");
    } else if (e.returnType) {
        retSig = C.typeSys->mapType(*e.returnType);
    } else if (auto* fst = dynamic_cast<const FuncSemType*>(e.inferredType);
               fst && fst->returnType
               && !dynamic_cast<const ErrorSemType*>(fst->returnType.get())) {
        retSig = C.typeSys->mapSemType(*fst->returnType);
    } else {
        retSig = "decltype(auto)";
    }
    hdr << "    " << retSig << " operator()(";
    // 参数列表（GC 指针参数加 _raw 后缀 + 体入口 GcRootHandle 包裹）
    for (size_t i = 0; i < e.params.size(); ++i) {
        if (i > 0) hdr << ", ";
        if (const std::string& pt = paramCpp[i]; CgTypeSystem::isGcPointerType(pt))
            hdr << pt << " " << meta::AuraNames::safeName(e.params[i].name) << "_raw";
        else
            hdr << pt << " " << meta::AuraNames::safeName(e.params[i].name);
    }
    hdr << ") {\n";    // 帧推入（子先父后排序用）：本层收尾时从栈顶取出自身收集到的子定义
    // 🔵 feature-18 P4b-1 B5 ④-b（change.md 裁定④/⑧、§9-V4）：**F 域闭包**（具名模板 struct +
    //   成员函数模板 `operator()`）的协程上下文匿名帧。落点与 ④-a 同款理由：注入到**调用边界**
    //   （`operator()` 体首），而非外层 IIFE（`:458` 的 `[&]() -> instType* {`，那是物化/构造）。
    //   ⚠️ 本段文本进的是 **unit.header**（闭包 struct 定义随 header 通道落盘）⇒ 生成码的
    //      `.h` 必须能看到 `aura_rt::meta::anonFrameIndexAt`：Inline 模式 header 有
    //      `#include "meta.h"`（CodeGen.cpp:187）、External 模式首行 `#include "aura.meta.h"`
    //      （其中含 meta.h）⇒ 两模式均可见（R6 的真编译验证覆盖此点）。
    // 批 D（D4 补，2026-12-14）：F 域闭包 `operator()` 体首同样无条件注入调用深度守卫
    //   （同 ④-a 的调用边界；不随 closureIsCoro / C.mod.metaCollector_ 门控）。
    hdr << C.indentStr() << "aura_rt::CallDepthGuard _cdga_"
        << static_cast<uint32_t>(e.line) << ";\n";
    if (closureIsCoro)
        C.stmts->emitAnonFrame(hdr, "closure", static_cast<uint32_t>(e.line), e);
    C.out.closureHeaderStack_.emplace_back();
    // ---- 闭包体生成（复用既有 body 上下文机制；捕获名经 C.syms.currentClosureCaptures_
    //      映射为槽位访问 "this->cap_x"）----
    // 状态保存（与 CallableObj 路径同款 save/restore）
    auto savedClosureThisHandle = C.syms.currentClosureThisHandle_;
    C.syms.currentClosureThisHandle_.clear();   // receiver 由 cap_recv 槽承载
    auto savedClosureCaptures = std::move(C.syms.currentClosureCaptures_);
    auto savedStringVars = C.syms.stringVarNames_;
    auto savedValueVars  = C.types.valueTypeVarNames_;
    auto savedClosureRootTypes = C.syms.gcRootTypes_;
    auto savedViewRootVars = C.syms.viewRootVarNames_;
    auto savedViewRootTypes = C.syms.viewRootTypes_;
    // feature-15 S3a-1：返回族整体快照（原 5 个散装 savedXxx）。
    // ⚠️ 必须在下方覆盖 ctx().ret 之前存 —— makeClosureReturnCtx 要读父值。
    auto savedRet = c.ret;
    auto savedClosureCallableVars = C.syms.callableObjVars_;
    auto savedSlotTypes = std::move(C.syms.currentClosureSlotTypes_);
    auto savedClosureTParams = c.tParams;
    // feature-15 S3a-1：6 行散装赋值 → 1 次整体替换。
    // 末行原本还有 `if (cppType == "decltype(auto)") clear();` —— 第一步三元已把
    // decltype(auto) 变成空串，第二步恒假，故被 makeClosureReturnCtx 直接吞并。
    c.ret = makeClosureReturnCtx(e, retSig, closureIsCoro, savedRet);

    // 模板参数压栈（M4/M5：内层闭包引用外层泛型时复用外层模板参数）
    for (auto& g : ownGenerics) c.tParams.push_back(g);

    int savedIndent = C.out.indentLevel_;
    C.out.indentLevel_ = 2;                     // struct 内成员函数体缩进
    C.fn.closureBodyDepth_++;

    // feature-15 S6-B1（change.md §6.6）：闭包体**必须**用 guard（四审 P0-2：帧 id 不得串到外层）。
    FrameIdGuard _fg(C, hdr);
    // 捕获映射注册（body 内 genIdentifier：捕获变量 → "this->cap_x"）
    C.syms.currentClosureCaptures_.clear();
    for (auto& s : slots) {
        C.syms.currentClosureCaptures_[s.auraKey] = "this->" + s.slotName;
        C.syms.currentClosureSlotTypes_[s.slotName] = s.cppType;
    }
    // 参数跟踪注册 + GC 指针参数入口句柄包裹
    for (size_t pi = 0; pi < e.params.size(); ++pi) {
        C.decls->registerParamTracking(e.params[pi]);
        const std::string& ptype = paramCpp[pi];
        if (CgTypeSystem::isGcPointerType(ptype)) {
            std::string vn = meta::AuraNames::safeName(e.params[pi].name);
            hdr << C.indentStr() << "aura_rt::GcRootHandle<decltype(" << vn
                << "_raw)> " << vn << "(" << vn
                << "_raw, aura_rt::GcRootScope::ThreadLocal);\n";
            C.syms.gcRootTypes_[vn] = "decltype(" + vn + "_raw)";
        }
        if (ptype.rfind("aura_rt::CallableObj<", 0) == 0 && !ptype.empty()
            && ptype.back() == '*')
            C.syms.callableObjVars_.insert(meta::AuraNames::safeName(e.params[pi].name));
    }
    for (auto& st : e.body->stmts) {
        if (st) C.stmts->genStmt(hdr, *st, /*isCoroutine=*/closureIsCoro, c);
    }
    bool lastIsReturn = !e.body->stmts.empty()
        && dynamic_cast<const ReturnStmt*>(e.body->stmts.back().get());
    bool closureReturnsNone = retSig == "aura_rt::NoneType";
    if (closureIsCoro) {
        if (!lastIsReturn && e.body->stmts.empty())
            hdr << C.indentStr() << "co_return;\n";
    } else if (!lastIsReturn && closureReturnsNone) {
        hdr << C.indentStr() << "return aura_rt::NoneType{};\n";
    } else if (!lastIsReturn && e.returnType) {
        std::string cppRet = C.typeSys->mapType(*e.returnType);
        if (cppRet != "void" && cppRet != "aura_rt::NoneType")
            hdr << C.indentStr() << "return {};\n";
    }
    C.fn.closureBodyDepth_--;
    C.out.indentLevel_ = savedIndent;
    hdr << "    }\n";    // ---- desc()：捕获槽的有效指针字段（判据单点同源 genDeferredSelectExpr/viewSlotCoreCond）----
    std::vector<std::string> slotDescs;
    for (auto& s : slots)
        slotDescs.push_back(s.slotName + "|decltype(" + cls + "::" + s.slotName + ")");
    // 视图槽名集合（与 CallableObj 路径同款契约校验用）
    std::set<std::string> viewSlotNames;
    for (auto& cn : C.syms.viewRootVarNames_) { (void)cn; }
    for (auto& s : slots) {
        // 槽类型非 decltype 前缀且非视图名时不进视图集合（判定交给 traits）
        if (s.cppType.rfind("decltype(", 0) == 0) continue;
        if (C.typeSys->isIfaceViewTypeName(s.cppType)) viewSlotNames.insert(s.slotName);
    }
    // feature-21 P8（D13）：Any 捕获槽 —— 槽类型 = Any 时**不进** _ptrs（v.p 子偏移会
    //   让 GC 无条件解引用 ⇒ I64/F64 崩溃），改入 _anys（槽起始偏移，kind-aware）。
    std::vector<size_t> anySlotIdx;
    std::vector<std::string> ptrSlotDescs;
    for (size_t i = 0; i < slots.size(); ++i) {
        if (C.syms.anyValueVarNames_.contains(slots[i].auraKey)) anySlotIdx.push_back(i);
        else ptrSlotDescs.push_back(slotDescs[i]);
    }
    auto anySelectExpr = [&](auto&& self, size_t pos, size_t k) -> std::string {
        if (pos >= anySlotIdx.size()) return "0";
        const auto& s = slots[anySlotIdx[pos]];
        const std::string cond = "(std::is_same_v<std::remove_const_t<decltype(" + cls
            + "::" + s.slotName + ")>, aura_rt::reflect::Any>)";
        const std::string off = "__builtin_offsetof(" + cls + ", " + s.slotName + ")";
        if (k == 1)
            return "(" + cond + " ? " + off + " : " + self(self, pos + 1, 1) + ")";
        return "(" + cond + " ? " + self(self, pos + 1, k - 1) + " : "
            + self(self, pos + 1, k) + ")";
    };
    hdr << "\n    static const aura_rt::TypeDescriptor& desc() {\n";
    if (slots.empty()) {
        hdr << "        static const aura_rt::TypeDescriptor d = { sizeof(" << cls
            << "), 0, nullptr };\n";
    } else {
        hdr << "        static const size_t _ptrs[] = {\n";
        for (size_t k = 0; k < ptrSlotDescs.size(); ++k)
            hdr << "            " << CgTypeSystem::genDeferredSelectExpr(cls, ptrSlotDescs, 0, k + 1,
                                                            viewSlotNames) << ",\n";
        hdr << "        };\n";
        hdr << "        static constexpr size_t _cnt = 0";
        for (auto& sd : ptrSlotDescs) {
            auto bar = sd.find('|');
            std::string dt = sd.substr(bar + 1);
            hdr << "\n            + ((" << CgTypeSystem::viewSlotCoreCond(dt) << ") ? 1 : 0)";
        }
        hdr << ";\n";
        if (anySlotIdx.empty()) {
            hdr << "        static const aura_rt::TypeDescriptor d = { sizeof(" << cls
                << "), _cnt, _ptrs };\n";
        } else {
            hdr << "        static const size_t _anys[] = {\n";
            for (size_t k = 0; k < anySlotIdx.size(); ++k)
                hdr << "            " << anySelectExpr(anySelectExpr, 0, k + 1) << ",\n";
            hdr << "        };\n";
            hdr << "        static constexpr size_t _anyCnt = 0";
            for (auto i : anySlotIdx) {
                hdr << "\n            + ((std::is_same_v<std::remove_const_t<decltype(" << cls
                    << "::" << slots[i].slotName << ")>, aura_rt::reflect::Any>) ? 1 : 0)";
            }
            hdr << ";\n";
            hdr << "        static const aura_rt::TypeDescriptor d = { sizeof(" << cls
                << "), _cnt, _ptrs, _anyCnt, _anys };\n";
        }
    }
    // ⚠️ return 必须在生成器 if/else **之外**：slots 空的闭包同样要 `return d;`
    //    （零捕获 __GcUClosure 的 desc 曾是死函数 ⇒ 缺 return ⇒ g++ 插 ud2 ⇒ 运行
    //    SIGILL 0xC000001D；used/2.aura 的 make_mapper 实测）。
    hdr << "        return d;\n";
    hdr << "    }\n";
    hdr << "};\n\n";

    // ---- 收尾：struct 定义写入 header 通道（嵌套「子先父后」）----
    // 每个闭包在开始生成 struct 之前 push 一个空帧到 C.out.closureHeaderStack_；
    // 生成期间遇到的嵌套（内层）闭包会把自身定义追加到【栈顶帧】（即本层的帧）；
    // 本层收尾时：取出栈顶帧（= 本层收集到的全部子定义），弹出，再输出
    // 「子定义 + 本层定义」。这样内层定义恒在外层之前（子先父后）。
    // 无外层时（栈空）子定义直接进 C.out.closureHeaderStream_。
    {
        std::string childDefs;
        if (!C.out.closureHeaderStack_.empty()) {
            childDefs = C.out.closureHeaderStack_.back();
            C.out.closureHeaderStack_.pop_back();
        }
        std::string selfAndChildren = childDefs + hdr.str();
        if (C.out.closureHeaderStack_.empty()) {
            C.out.closureHeaderStream_ += selfAndChildren;
        } else {
            C.out.closureHeaderStack_.back() += selfAndChildren;
        }
    }
    // 状态恢复
    C.syms.currentClosureCaptures_ = std::move(savedClosureCaptures);
    C.syms.currentClosureThisHandle_ = savedClosureThisHandle;
    C.syms.stringVarNames_ = savedStringVars;
    C.types.valueTypeVarNames_ = savedValueVars;
    C.syms.gcRootTypes_ = savedClosureRootTypes;
    C.syms.viewRootVarNames_ = savedViewRootVars;
    C.syms.viewRootTypes_ = savedViewRootTypes;
    c.ret = std::move(savedRet);   // feature-15 S3a-1：返回族整体恢复
    C.syms.callableObjVars_ = savedClosureCallableVars;
    C.syms.currentClosureSlotTypes_ = std::move(savedSlotTypes);
    c.tParams = savedClosureTParams;

    // ============================================================
    // 第二段：impl 侧使用形态 —— gcConstruct<__GcUClosure_N<槽型...>>() + 填槽
    // ============================================================
    std::ostringstream oss;
    std::string instType = cls;
    // 方案 D（2026-09-16）：借用参数作为【前导模板实参】——与外层模板参数同名，
    // 创建点在方法体内（外层模板作用域）→ 名字天然可见，直接写即可完成绑定。
    // 例：`__GcUClosure_0<A, Cap0>`（A 借用、Cap0 槽型）。
    if (!borrowedGenerics.empty() || !capTParams.empty()) {
        instType += '<';
        bool firstArg = true;
        for (auto& bg : borrowedGenerics) {
            if (!firstArg) instType += ", ";
            instType += bg;
            firstArg = false;
        }
        for (auto & slot : slots) {
            if (!firstArg) instType += ", ";
            firstArg = false;
            // 槽类型 = 类模板实参。⚠️ 必须在【文件作用域】可表达——禁止依赖任何
            // 函数局部名（缺口 1 根因：decltype(g) 里的 g 是 makeComp 的局部变量，
            // 而 struct 定义在文件作用域，g++ 直接报 undeclared）。
            // 故：槽类型已知为具体 C++ 类型（C.syms.gcRootTypes_ / C.syms.viewRootTypes_ /
            // 显式槽，如 __GcUClosure_0*）→ 直接使用；仅当类型真的只能靠
            // decltype 表达（值捕获的局部名字）时才退回 decltype——
            // 此时该槽类型恒为「值」而非 GC 指针，且该形态下使用点也在同一函数内。
            const std::string& cpt = slot.cppType;
            // 只接受【文件作用域可表达】的具体类型：非空、非 decltype 形态、
            // 不含引用（`T*&`——decltype(左值) 会产出引用，作为类模板实参会让成员
            // 无法默认初始化，实测 used/1 编译失败）、且不含未解析占位（"*" 空基型）。
            bool concrete = !cpt.empty()
                && cpt != "*"                                   // ← 空 base（如接口默认方法 receiver 无 C++ 类型）
                && cpt.rfind("decltype(", 0) != 0
                && cpt.find('&') == std::string::npos;
            if (concrete) {
                instType += cpt;
            } else if (!slot.initExpr.empty()) {
                // ⚠️ feature-12 批次 1（C′ 2026-09-14）：**必须剥引用**——
                // decltype(左值) 产出 `T*&`，作类模板实参会让成员无法默认初始化
                //（实测：`__GcUClosure_1<__GcUClosure_0*&>` → "use of deleted
                //  function ... default definition would be ill-formed"）。
                instType += "std::remove_reference_t<decltype(" + slot.initExpr + ")>";
            } else {
                // 既无具体类型、又无 init 表达式（如接口默认方法 receiver 空 C++ 类型）
                // → 无法在文件作用域表达槽类型。干净报错，不产出坏 C++（<*>）。
                C.error(e, "cannot determine C++ type for closure capture slot '"
                         + slot.slotName + "' in generic closure "
                         "(receiver C++ type unknown at this point)");
                instType += "int";   // 占位，避免级联错误（已报错，不产出可编译的错码）
            }
        }
        instType += '>';
    }
    oss << "[&]() -> " << instType << "* {\n";
    C.out.indentLevel_++;
    oss << C.indentStr() << "auto* __o = aura_rt::gcConstruct<" << instType
        << ">(&" << instType << "::desc());\n";
    // 填槽窗口根化（G4 防御：槽 init 若含 GC 触发点，__o 不被回收）
    oss << C.indentStr() << "aura_rt::GcRootHandle<" << instType
        << "*> __o_h(__o, aura_rt::GcRootScope::ThreadLocal);\n";
    for (auto& s : slots)
        oss << C.indentStr() << "__o_h.get()->" << s.slotName << " = " << s.initExpr << ";\n";
    // 递归自引用槽自填（cap_self）
    if (!C.fn.currentLetName_.empty())
        for (auto& s : slots)
            if (s.slotName == "cap_self")
                oss << C.indentStr() << "__o_h.get()->cap_self = __o_h.get();\n";
    oss << C.indentStr() << "return __o_h.get();\n";
    C.out.indentLevel_--;
    oss << C.indentStr() << "}()";

    // F 形态信号（StmtLet 根化 / ExprCall 调用形态用）。isCoro 恒 false——
    // F 路径恒非旧协程 lambda。
    // feature-15 S2-3：原「成员回填 + 结构体返回」双写已收敛为**只返回结构体**。
    return {oss.str(),
            ClosureProps{false, closureIsCoro, /*isGcU=*/true, instType,
                         /*cppBaseIsCoro=*/false, std::string()}};
}

} // namespace Aura
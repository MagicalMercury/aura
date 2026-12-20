#include "CgStmtEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgDeclEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <sstream>

namespace Aura {

namespace {

// bug-223（2026-12-20）：spawn 同名自动绑定——形参是接口视图、外层同名变量是 record 时，
//   生成 record→视图值 IIFE（与显式实参 bug-217 ③ 同源 genRecordToViewIIFE）。
//   返回空串 = 外层不是可推导的 record 变量（调用方沿用既有逻辑）。
//   record 拼写来源（沿用 CodeGen 既有登记，不新造第二套类型状态）：
//     · 外层 record 变量在 gcRootTypes_ 登记的 C++ 类型串（如 `Sq*` / `aura_mod_x::Sq*`
//       → 去尾 `*`）；genRecordToViewIIFE 的 env 解析支持裸名 / alias / nsName 前缀；
//     · gcRootTypes_ 值为 `decltype(<name>_raw)` 的形态（函数/方法 record 形参）→ 查
//       C.syms.recordVarSpellings_（DeclFun::registerRawParamTracking 登记）。
std::string spawnAutobindRecordToViewExpr(CgContext& C, const std::string& pname,
                                          const std::string& viewCpp) {
    std::string recName;
    if (const auto it = C.syms.gcRootTypes_.find(pname); it != C.syms.gcRootTypes_.end()) {
        const std::string& gt = it->second;
        if (gt.rfind("decltype(", 0) != 0) {
            recName = gt;
            if (!recName.empty() && recName.back() == '*') recName.pop_back();
        }
    }
    if (recName.empty()) {
        if (const auto it = C.syms.recordVarSpellings_.find(pname);
            it != C.syms.recordVarSpellings_.end())
            recName = it->second;
    }
    if (recName.empty()) return "";
    return C.typeSys->genRecordToViewIIFE(pname + ".get()", recName, viewCpp);
}

} // namespace

void CgStmtEmitter::genSpawnStmt(std::ostream& cpp, const SpawnStmt& stmt,
                                  bool /*isCoroutine*/, FunctionGenContext& c) {
    // === 调用形态：spawn func(args) / spawn obj.method(args) ===
    if (stmt.callExpr) {
        if (c.inSyncThreadBlock)
            genSpawnCallAsThread(cpp, stmt, c);
        else
            genSpawnCallAsCoro(cpp, stmt, c);
        return;
    }

    // sync thread 块内的 spawn：分派到线程版本
    if (c.inSyncThreadBlock) {
        genSpawnAsThread(cpp, stmt, c);
        return;
    }

    // === 显式传参模式（spawn (io: Io, n: int) { ... }） ===
    // 检查用户是否已声明 io（feature-14 P2：_tasks 形参已整体退役，不再检测）
    bool hasIo = false;
    for (auto& p : stmt.params) {
        if (p.name == "io") hasIo = true;
    }

    // bug-24：spawn 绑定列表引用 receiver（self/p）→ 该参数是 this 别名（body 内经
    // genIdentifier 映射 self→this），不得声明为 lambda 参数（会产出自引用未用参数 +
    // this 未捕获坏 C++）→ 改为 [this] 捕获、不声明参数、不传实参。
    bool needsThisCapture = false;
    for (auto& p : stmt.params)
        if (!c.receiverName.empty() && p.name == c.receiverName)
            needsThisCapture = true;

    // ============================================================
    // bug-206（批 G）：显式形参的**协程帧 GC 根化**（就地根）。
    //   block-form spawn 的 lambda 是 `-> task<void>` 协程：形参是协程帧（C++ 堆）成员，
    //   GC 不扫描 C++ 堆；挂起期间无根的 GC 对象会被回收/搬运（chan_cap_full + gc_force
    //   实测 0xC0000005）。此前只有 `_rf.add(&IIFE 局部)`（挂起时已摘除）不是形参的根。
    //   修法：lambda 体首段把**形参自身存储的地址**登记进本协程帧的 RootFrame ——
    //     `_rf_N.add((GcObject**)&<形参>)`。形参（协程帧成员）的地址在协程存活期间稳定，
    //     GC mark 沿该槽读对象、compact 把转发地址回写进该成员 ⇒ 挂起前后体内所有原始
    //     用法（`ch->send` / `p.x` / `co_await ch->receive`）都读到最新指针，
    //     **不改形参名、不改 body 写法**（既有 spawn 产物断言不受影响）。
    //     · GC 指针形参：`&<名>`；
    //     · 接口视图形参：视图 = { Fn…, GcObject* self }，根在 `&<名>.self`；
    //     · Any 形参：`&<名>.v.p`（与 genFunDecl 的 Any 形参根同槽位）。
    //   槽加在任何 `RootFrame::Scope` 之前 ⇒ 块内 Scope 截断不会摘掉它，直到协程结束。
    // ============================================================
    struct SpawnParamRoot {
        std::string name;      // safeName(参数名)
        std::string addrExpr;  // 形参内 GC 指针的成员地址表达式（转成 GcObject** 前）
        enum Kind { Gc, View, Any } kind;
    };
    std::vector<SpawnParamRoot> spawnParamRoots;
    for (const auto& param : stmt.params) {
        if (!c.receiverName.empty() && param.name == c.receiverName) continue;
        if (!param.type) continue;
        const std::string ptype = C.typeSys->mapParamType(*param.type);
        const std::string pname = meta::AuraNames::safeName(param.name);
        SpawnParamRoot r;
        r.name = pname;
        if (CgTypeSystem::isGcPointerType(ptype)) { r.kind = SpawnParamRoot::Gc; r.addrExpr = pname; }
        else if (C.typeSys->isIfaceViewTypeName(ptype)) { r.kind = SpawnParamRoot::View; r.addrExpr = pname + ".self"; }
        else if (ptype == "aura_rt::reflect::Any") { r.kind = SpawnParamRoot::Any; r.addrExpr = pname + ".v.p"; }
        else continue;
        spawnParamRoots.push_back(std::move(r));
    }

    // 整条 requireSync()->addTask(...) 先写入缓冲 out：显式实参需经
    // genGcRootedArgs 包装（bug-42）保护，须在实参求值前备好完整调用串
    // （占位符 {i}）；同名自动绑定路径无堆临时值风险，直接透出缓冲。
    //
    // feature-14 P2：spawn 产物不再经词法 _tasks 形参传递，改为「生成时刻求值
    // 最近的 sync 域」——requireSync() 在无域时运行时 panic（change.md §3.1 / Q5），
    // SyncContext::addTask 内部绑定 SpawnTask{body, owner}（GC-4 创建时绑定）。
    // ⚠️ 收尾括号配对：本行多一层 '(' （addTask( ），故下方 ":161 的 \"))\" 必须同步
    //    改为 \")\" —— 那行不含 _tasks，grep 不命中，漏改即坏 C++。
    std::ostringstream out;
    // 生成 lambda 签名为显式参数
    out << C.indentStr() << "aura_rt::requireSync()->addTask([";
    // #56 §1.8：方法上下文 spawn lambda 引用 receiver → init-capture 专属句柄
    //（Global 根：spawn 跨线程/跨挂起逃逸；_sp_this 避免与 _this/_this_root 冲突）。
    // 缺口 3：capture-init 源不写裸 this——闭包/spawn 体内（this 不可见）取外层句柄
    // .get()；方法体直引取入口句柄 .get()（裸 this 可能已因方法体内前置 GC 悬垂）。
    // feature-15 S8（G4 新轨）：源有根时改裸值 init-capture `_sp_this_raw`，
    //   体内首行帧槽化为 `_sp_this_f`（每帧一个全局根替代每变量一个 Global 句柄）。
    if (needsThisCapture) out << spawnThisCaptureItem(c);
    out << "](";
    bool firstParam = true;
    for (const auto & param : stmt.params) {
        if (!c.receiverName.empty() && param.name == c.receiverName)
            continue;   // receiver 参数 → this 捕获，不声明为参数
        if (!firstParam) out << ", ";
        firstParam = false;
        out << (param.type ? C.typeSys->mapParamType(*param.type) : "auto")
            << " " << meta::AuraNames::safeName(param.name);
    }
    // #46：body 是否实际引用 io（穿透嵌套 spawn/语言闭包，IdRefCollector 保守收集）。
    // 用户已显式声明 io 参数（hasIo）时无需收集（body 中 io 即该参数）。
    bool bodyRefsIo = false;
    if (!hasIo) {
        std::set<std::string> refs;
        IdRefCollector ioCol(refs);
        for (auto& s : stmt.body) if (s) ioCol.collectStmt(*s);
        bodyRefsIo = refs.contains("io");
    }
    // #46 兜底：调用需要 io（显式声明同名绑定 / body 引用需追加）但外层无 io → 干净报错
    if ((hasIo || bodyRefsIo) && !C.fn.ioInScope_) {
        C.error(stmt, "spawn requires an 'io' variable in the enclosing scope; "
                    "add an 'io: Io' parameter to the enclosing function");
        return;
    }
    // 自动追加 io（仅 body 实际引用 io 时，按需）
    // feature-14 P2：_tasks 形参不再追加（域归属改由 requireSync() 运行时解析）
    if (!hasIo && bodyRefsIo) out << ", aura_rt::Io& io";
    out << ") -> aura_rt::task<void> {\n";
    // 🔵 feature-18 P4b-1 B5 ①（change.md 裁定④/⑧、§8.2 B0b）：**协程上下文 lambda 头注入**
    //   —— 注入点 = lambda 头的 `{` 之后（本行即 `…task<void> {`）⇒ 匿名帧区编号。
    //   🔴 门控：`emitAnonFrame` 内部随 `C.mod.metaCollector_` 门控（`NullMetadata` ⇒ 零注入）。
    // 批 D（D4 补，2026-12-14）：spawn 协程 lambda 入口同样无条件注入调用深度守卫
    //   （与 emitAnonFrame 的 FrameGuard 同相对位置；不随 C.mod.metaCollector_ 门控）。
    out << C.indentStr() << "aura_rt::CallDepthGuard _cdga_"
        << static_cast<uint32_t>(stmt.line) << ";\n";
    emitAnonFrame(out, "spawn", static_cast<uint32_t>(stmt.line), stmt);
    // feature-15 S7-B0：块形态 spawn 的协程 lambda 是**逃逸**作用域（提交 sync 域驱动，
    //   捕获列表不含 `_rf_`）⇒ 必须有自己的帧，否则体内引用外层 `_rf_N` 会
    //   `'_rf_N' is not captured`（S6-B1 漏项，S7-B0 扫描补）。
    //   无帧上下文时 emitRootFrame 不分配 id ⇒ 不生成裸 `_rf_` 引用。
    // bug-217 ①：显式实参生成在 lambda **外**（sync 域帧）——先保存外层帧上下文，
    //   lambda 体 + closing 完成后、生成实参前恢复（FrameIdGuard 的栈不动，析构仍恢复同一外层值）。
    const uint32_t savedOuterFrameIdForArgs = C.fn.currentFrameId_;
    const bool savedOuterFrameEmittedForArgs = C.fn.frameEmitted_;
    FrameIdGuard _fg(C, out);
    // bug-206（批 G）：协程帧内首段就地根化显式形参（先于任何挂起点；见上方注释）。
    for (const auto& r : spawnParamRoots) {
        out << C.indentStr() << "_rf_" << C.fn.currentFrameId_ << ".add((aura_rt::GcObject**)&"
            << r.addrExpr << ");\n";
    }
    // ============================================================
    // 🔴 bug-98（A″，2026-10-02）：块形态 spawn lambda 体**同样不继承**外层 sync
    //    块的「延迟协程调用」语义（与调用形态同一条契约，CodeGen.h:1205）。
    //    lambda 本身是 `-> aura_rt::task<void>` 协程 ⇒ 体内协程调用应立即 co_await，
    //    而不是登记为 future 等「本块块尾驱动」—— 该 lambda 体并**不** push
    //    C.fn.futureBlockStack_ 帧（genSpawnStmt 逐条 genStmt，不走 genBlock）⇒ 延迟登记
    //    会挂到**外层** frame 上，块尾生成引用越界变量 `co_await r;` 的坏 C++
    //    （实测：`sync { spawn (io) { let r = worker2(13, io) … } }` ⇒
    //      `error: 'r' was not declared in this scope`，见 scripts/_bug98/m6d_*）。
    //    置 false 后该形态生成 `auto r = co_await worker2(13, io);`（正确）。
    // ============================================================
    bool savedInsideSyncBlockSpawnBlock = c.insideSyncBlock;
    c.insideSyncBlock = false;
    // #56 §1.8：spawn lambda 体生成期间隔离外层闭包/方法句柄映射（外层闭包内再
    // spawn 引用 self 亦映射自身捕获句柄，不依赖外层 _this_root 可见性）；体后恢复。
    // 缺口 1：协程 lambda init-capture 的 GcRootHandle 存在 g++ 暂存窗口（globalRoots_
    // 中被 GC 更新的根 ≠ 任务体首段实际读取的句柄）→ task 体首段触发 GC 后句柄不
    // 重定位 → 悬垂崩溃。修复：body 首语句物化 frame-local 句柄 _sp_this_f（从捕获句柄
    // 取当前值注册新根；物化先于任何 GC，源值必为对象当前地址），体内 self 恒映射
    // 物化句柄（frame 内地址固定 + 注册正确 → GC 可重定位，实测对照组）。
    std::string savedClosureHandle = C.syms.currentClosureThisHandle_;
    std::string savedMethodHandle = c.methodThisHandle;
    if (needsThisCapture) C.syms.currentClosureThisHandle_ = "_sp_this_f";
    // #46：spawn lambda 签名含 io（用户声明 or 按需追加）→ body 生成期间 io 参数在
    // lambda 作用域内可见，置 C.fn.ioInScope_（save/restore）供嵌套 spawn 判定。
    bool savedIoInScope = C.fn.ioInScope_;
    if (hasIo || bodyRefsIo) C.fn.ioInScope_ = true;

    // bug-75: spawn 形参中的函数类型（fun 值）注册进 C.syms.callableObjVars_ —— body 内对
    // 形参的直呼 g(x) 命中 ExprCall isFunValueCall -> g->invoke(g, x)。spawn lambda
    // 形参实为裸 aura_rt::CallableObj<R,...>*（非 GcRootHandle），直呼即坏 C++。
    // 与 DeclFun.cpp:177（函数形参）/ ExprClosure.cpp:1367（闭包形参）同源同机制；
    // spawn 形态此前漏注册 —— bug-75 唯一根因（协程/线程两形态同缺口）。
    auto savedSpawnCallableVarsS = C.syms.callableObjVars_;
    for (auto& spS : stmt.params) {
        if (C.typeSys->isFunctionTypedParam(spS))
            C.syms.callableObjVars_.insert(meta::AuraNames::safeName(spS.name));
    }
    // bug-217 ②：接口视图形参在 lambda 体内是**值结构体**（裸 `Shape` / `lib::Shape`）——
    //   登记 valueTypeVarNames_（ExprMethodCall 的 `.`/`->` 判据；键用 Aura 原名，与
    //   `id->name` 同形，与 DeclFun::registerRawParamTracking 同源）。不登记 viewRootVarNames_
    //   （那会生成 `sh.get()`；视图 self 根化由 bug-206 的 `_rf.add(&sh.self)` 负责）。
    auto savedSpawnValueTypeVarsS = C.types.valueTypeVarNames_;
    for (auto& spV : stmt.params) {
        if (!spV.type) continue;
        if (C.typeSys->isIfaceViewTypeName(C.typeSys->mapParamType(*spV.type)))
            C.types.valueTypeVarNames_.insert(spV.name);
    }
    // bug-223：协程版 lambda 形参是**值结构体**（Shape），而外层同名视图变量在
    //   viewRootVarNames_ 中（genIdentifier 判 `.get()` 的依据）——bug-217 ② 只在
    //   body 登记 valueTypeVarNames_、未屏蔽同名视图根登记 ⇒ 外层视图变量同名自动绑定
    //   时 body 的形参 sh 被误生成 `sh.get().area()`（`'struct Shape' has no member
    //   named 'get'`）。body 期间按参数名屏蔽 viewRootVarNames_/viewRootTypes_，体后恢复。
    //   （线程版形参本身是 ViewRoot 捕获，不屏蔽。）
    auto savedSpawnViewRootVarsS = C.syms.viewRootVarNames_;
    auto savedSpawnViewRootTypesS = C.syms.viewRootTypes_;
    for (auto& spVR : stmt.params) {
        const std::string spName = meta::AuraNames::safeName(spVR.name);
        C.syms.viewRootVarNames_.erase(spName);
        C.syms.viewRootTypes_.erase(spName);
    }
    // 屏蔽参数名：闭包参数可能与外层同名 GC 根变量冲突（类型表无
    // 作用域清理），否则参数被误判生成 .get()；块结束（实参生成前）guard 析构恢复外层状态
    {
        // reserve：IterVarGuard 含引用成员 + 用户声明析构函数（C++11 起抑制隐式移动构造），
        // vector 扩容迁移旧元素时用拷贝构造迁移后立即析构旧对象，析构执行 types[name] 恢复
        // 会把该参数名提前恢复回类型表 → body 生成期间误生 .get()。
        // reserve 后不扩容即无拷贝迁移，各参数名在整个 body 生成期间保持屏蔽。
        std::vector<IterVarGuard> guards;
        guards.reserve(stmt.params.size());
        for (auto& p : stmt.params)
            guards.emplace_back(C, meta::AuraNames::safeName(p.name));

        // 缺口 1：task body 首语句物化 frame-local 句柄（见上注释）
        // feature-15 S8（G4 新轨）：改为 `FrameSlot<decltype(_sp_this_raw)> _sp_this_f(...)`。
        if (needsThisCapture) out << spawnThisSlotDecl(c) << "\n";

        for (auto& s : stmt.body)
            if (s) genStmt(out, *s, true, c);
    }
    C.syms.callableObjVars_ = savedSpawnCallableVarsS;   // bug-75: 恢复外层集合
    C.types.valueTypeVarNames_ = savedSpawnValueTypeVarsS;   // bug-217 ②: 恢复外层集合
    C.syms.viewRootVarNames_ = savedSpawnViewRootVarsS;    // bug-223: 恢复外层视图根登记
    C.syms.viewRootTypes_ = savedSpawnViewRootTypesS;
    C.fn.ioInScope_ = savedIoInScope;

    c.insideSyncBlock = savedInsideSyncBlockSpawnBlock;   // 🔴 bug-98（A″）：恢复外层 sync 块语义
    C.syms.currentClosureThisHandle_ = savedClosureHandle;
    c.methodThisHandle = savedMethodHandle;
    out << C.indentStr() << "    co_return;\n";
    out << C.indentStr() << "}(";
    // bug-217 ①：以下生成显式实参（genExpr / genGcRootedArgs / record→view IIFE）落在 lambda 外，
    //   帧号必须是外层帧（否则 IIFE 引用未声明的 spawn lambda 帧 `_rf_N`）。
    C.fn.currentFrameId_ = savedOuterFrameIdForArgs;
    C.fn.frameEmitted_ = savedOuterFrameEmittedForArgs;

    // 实参：同名自动绑定 or 显式传入
    if (!stmt.args.empty()) {
        // 显式实参：占位符 {i}，由 genGcRootedArgs 替换为受保护实参变量
        for (size_t i = 0; i < stmt.args.size(); ++i) {
            if (i > 0) out << ", ";
            out << "{" << i << "}";
        }
    } else {
        bool firstArg = true;
        for (const auto & param : stmt.params) {
            if (!c.receiverName.empty() && param.name == c.receiverName)
                continue;   // receiver 参数不传实参（由 [this] 捕获提供）
            if (!firstArg) out << ", ";
            firstArg = false;
            // 同名自动绑定：外层 GC 根变量 → 传 .get() 裸指针（guards 已析构，
            // 类型表已恢复外层状态）
            std::string pname = meta::AuraNames::safeName(param.name); // 同名自动绑定
            std::string argExpr;
            // bug-223：接口视图形参——外层视图变量传最新视图值 `.get()`；外层 record
            //   变量走 record→view IIFE（genRecordToViewIIFE，与显式实参 217 ③ 同源）。
            //   修复前：视图变量传裸 ViewRoot<Shape>、record 变量传 Sq* → g++ no match。
            if (param.type) {
                const std::string paramCpp = C.typeSys->mapParamType(*param.type);
                if (C.typeSys->isIfaceViewTypeName(paramCpp)) {
                    if (C.syms.viewRootVarNames_.contains(pname))
                        argExpr = pname + ".get()";
                    else
                        argExpr = spawnAutobindRecordToViewExpr(C, pname, paramCpp);
                }
            }
            if (argExpr.empty())
                argExpr = C.syms.gcRootTypes_.count(pname) > 0 ? pname + ".get()" : pname;
            out << argExpr;
        }
    }
    if (!hasIo && bodyRefsIo) out << ", io";   // #46：仅 body 实际引用 io 时传 io
    // feature-14 P2：实参不再追加 _tasks。
    // ⚠️ 收尾括号必须是 "))" —— 两层：
    //    ① 闭合任务体 lambda 的立即调用 `}(io`  → 一个 ')'
    //    ② 闭合 L47/L51 的 `addTask(`             → 一个 ')'
    //    （曾误改为单个 ")" → 生成 `}(io);` 少一层 → g++ 报 "expected ')' before ';'"）
    out << "))";

    if (!stmt.args.empty()) {
        // bug-42：spawn 显式实参走 genGcRootedArgs 包装（与普通调用对齐）——多实参
        // 求值期间，若前序实参产生堆临时值（如 concat string）且后序实参求值触发 GC，
        // 该临时值未被根保护 → 悬垂/回收。genGcRootedArgs 逐参 GcRootHandle 保护后再
        // 调用；实参 inferredType 由 bug-21 Sema 校验（inferExpr）提供。
        std::vector<std::pair<std::string, const SemType*>> gcArgs;
        gcArgs.reserve(stmt.args.size());
        // bug-217 ③：显式实参 record → 接口视图转换（与普通调用点 / let 同源
        //   genRecordToViewIIFE）。仅当形参是接口视图且实参 inferred 为 record 时转换；
        //   视图值实参（InterfaceSemType）透传不二次包装。转换后的实参用 InterfaceSemType
        //   标记（makeIfaceViewMarker）交给 genGcRootedArgs，避免把视图值当堆指针包 GcRootHandle。
        std::vector<std::unique_ptr<SemType>> viewArgMarkers;
        viewArgMarkers.reserve(stmt.args.size());
        for (size_t i = 0; i < stmt.args.size(); ++i) {
            const auto& arg = stmt.args[i];
            std::string argCode = C.exprs->genExpr(*arg, true, c);
            const SemType* argType = arg->inferredType;
            if (i < stmt.params.size() && stmt.params[i].type
                && !(!c.receiverName.empty() && stmt.params[i].name == c.receiverName)) {
                const std::string paramCpp = C.typeSys->mapParamType(*stmt.params[i].type);
                if (paramCpp == "aura_rt::CallableErased*") {
                    // bug-219 追加（2026-12-20）：spawn 显式 Callable 形参位——与 ExprCall 的
                    //   Callable 实参位同判据（非 CallableSemType 的函数形态值走
                    //   genErasedInitValue 包装；Callable 值拷贝透传、不二次包装）。
                    if (!argType || !dynamic_cast<const CallableSemType*>(argType))
                        argCode = C.exprs->genErasedInitValue(*arg, nullptr, c);
                } else if (C.typeSys->isIfaceViewTypeName(paramCpp)) {
                    if (const auto* rt = dynamic_cast<const RecordSemType*>(arg->inferredType)) {
                        if (!rt->canonicalName.empty()) {
                            argCode = C.typeSys->genRecordToViewIIFE(
                                argCode, rt->canonicalName, paramCpp);
                            viewArgMarkers.push_back(C.exprs->makeIfaceViewMarker(paramCpp));
                            argType = viewArgMarkers.back().get();
                        }
                    }
                }
            }
            gcArgs.emplace_back(std::move(argCode), argType);
        }
        std::string callText = C.exprs->genGcRootedArgs(gcArgs, out.str(), true, c);
        C.flushHoistPrefix(cpp);   // #31：实参协程 outer 前缀先落盘
        cpp << callText << ";\n";
    } else {
        cpp << out.str() << ";\n";
    }
}

// 调用形态（协程 sync 块内）：spawn func(args)
// 生成：aura_rt::requireSync()->addTask(
//           [](auto fv..., Io& io) -> task<void> { 调用; co_return; }(fv..., io));
void CgStmtEmitter::genSpawnCallAsCoro(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c) {
    // 1. 自由变量 = 调用表达式中所有 Identifier - 函数/类型名 - 内置
    std::set<std::string> allRefs;
    IdRefCollector idCol(allRefs);
    idCol.collectExpr(*stmt.callExpr);   // 含 callee + args
    // #46：callExpr 是否实际引用 io（builtins 排除前记录——io 不进 freeVars）
    const bool refsIo = allRefs.contains("io");
    // feature-14 P2：_tasks 已从闭包自由变量排除集移除（不再有该内部名）
    const std::set<std::string> builtins = {"io"};
    std::vector<std::string> freeVars;
    // bug-24：调用表达式引用 receiver（self/p）→ 不进 freeVars（this 别名），lambda 改 [this] 捕获
    bool needsThisCapture = false;
    for (auto& name : allRefs) {
        if (!c.receiverName.empty() && name == c.receiverName) {
            needsThisCapture = true;
            continue;
        }
        if (builtins.contains(name)) continue;
        if (C.types.registeredTypes_.contains(name)) continue;  // 函数名/类型名不捕获
        // 内置函数名不捕获（同 StmtSync——关联调研发现 (a)：gc_force 等被当自由变量）
        if (BuiltinRegistry::get().hasFunctionName(name)) continue;
        freeVars.push_back(name);
    }
    // #46 兜底：调用需 io（callExpr 引用 io 需追加）但外层无 io → 干净报错
    if (refsIo && !C.fn.ioInScope_) {
        C.error(stmt, "spawn requires an 'io' variable in the enclosing scope; "
                    "add an 'io: Io' parameter to the enclosing function");
        return;
    }

    // 2. 协程 lambda：引用 receiver 时 init-capture 专属句柄 _sp_this（#56 §1.8，
    //    Global 根跨线程/跨挂起；capture-init 源同 genSpawnStmt——缺口 3 取外层句柄
    //    .get() / 入口句柄 .get()，不写裸 this）
    cpp << C.indentStr() << "aura_rt::requireSync()->addTask([";
    // feature-15 S8（G4 新轨）：源有根时改裸值 init-capture `_sp_this_raw`（体内首行物化）。
    if (needsThisCapture) cpp << spawnThisCaptureItem(c);
    cpp << "](";
    // feature-14 P2：_tasks 形参已移除。原尾部为 `..., Io& io, taskvec& _tasks)`
    // 或 `..., taskvec& _tasks)`；去掉 _tasks 后逗号归属重新计算（trailing 参数的前
    // 导逗号）、再补 ")" —— 避免生成 `Io& io, )` 或 `auto fv, )` 坏 C++。
    bool firstParamDone = false;
    for (auto& v : freeVars) {
        if (firstParamDone) cpp << ", ";
        // feature-15 S8（G4）：真 GC 根自由变量 → 形参改名承载裸值，body 首行帧槽化回原名。
        cpp << "auto " << (g4SlotVar(v) ? crossThreadCapName(v) : meta::AuraNames::safeName(v));
        firstParamDone = true;
    }
    if (refsIo) {   // #46：callExpr 实际引用 io 才追加
        if (firstParamDone) cpp << ", ";
        cpp << "aura_rt::Io& io";
        firstParamDone = true;
    }
    (void)firstParamDone;
    cpp << ") -> aura_rt::task<void> {\n";
    // 🔵 feature-18 P4b-1 B5 ②（change.md 裁定④/⑧、§8.2 B0b / §6.2 C7）：**调用形态 spawn**
    //   的协程 lambda 头注入（与块形态①**同款同源**：同一 `emitAnonFrame`）。
    // 批 D（D4 补）：调用形态 spawn 的协程 lambda 入口同样无条件注入调用深度守卫。
    cpp << C.indentStr() << "aura_rt::CallDepthGuard _cdga_"
        << static_cast<uint32_t>(stmt.line) << ";\n";
    emitAnonFrame(cpp, "spawn(call)", static_cast<uint32_t>(stmt.line), stmt);
    C.out.indentLevel_++;
    // feature-15 S7-B0：调用形态 spawn 的协程 lambda 是**逃逸到 sync 域**的协程 ⇒ 必须有自己的帧
    //   （与 genSpawnAsThread:726 线程版同款；S6-B1 当时只漏了协程版）。否则 G2 的 IIFE 守卫
    //   会引用外层 `_rf_N`，而该 lambda 是 `[]` 无捕获 ⇒ `'_rf_N' is not captured` 坏 C++。
    //   无帧上下文时 emitRootFrame 不分配 id ⇒ 不生成裸 `_rf_` 引用。
    FrameIdGuard _fg(C, cpp);
    // ============================================================
    // 🔴 bug-98（A″，2026-10-02）：spawn lambda 体**不继承**外层 sync 块的
    //    「延迟协程调用」语义 —— CodeGen.h:1205 早已把该不变量写成契约，但此前
    //    从未实现（`grep -n ctx().insideSyncBlock src/CodeGen/StmtSpawn.cpp` 曾命中 0）。
    //
    //    该 lambda 自身就是 `-> aura_rt::task<void>` 协程、由 sync 域驱动 ⇒ 体内
    //    协程调用必须在**调用点立即 co_await**。若继承 ctx().insideSyncBlock == true，
    //    ExprCall/ExprMethodCall 走 `needAwait = isCoroCall && !isDeferredCoroutineCall()`
    //    的「延迟」支（feature-14 P2）⇒ 不生成 co_await，且本形态体内**没有 let 绑定**
    //    ⇒ 不登记 ctx().futureVars ⇒ 无人驱动 ⇒ 返回的 lazy task 被当表达式语句丢弃
    //    ⇒ 被 spawn 的协程体**永不启动**（静默无效）。
    //    置 false 后 genExpr 自行按 isCoroCall 决定（协程目标 ⇒ co_await；非协程
    //    目标 ⇒ 普通调用），无需任何字符串拼接（避免双源漂移）。
    // ============================================================
    bool savedInsideSyncBlockSpawnCall = c.insideSyncBlock;
    c.insideSyncBlock = false;
    // #56 §1.8：spawn lambda 体生成期间隔离外层闭包/方法句柄映射；体后恢复
    std::string savedClosureHandle = C.syms.currentClosureThisHandle_;
    std::string savedMethodHandle = c.methodThisHandle;
    // bug-75: spawn 形参中的函数类型（fun 值）注册进 C.syms.callableObjVars_ —— body 内对
    // 形参的直呼 g(x) 命中 ExprCall isFunValueCall -> g->invoke(g, x)。spawn lambda
    // 形参实为裸 aura_rt::CallableObj<R,...>*（非 GcRootHandle），直呼即坏 C++。
    // 与 DeclFun.cpp:177（函数形参）/ ExprClosure.cpp:1367（闭包形参）同源同机制；
    // spawn 形态此前漏注册 —— bug-75 唯一根因（协程/线程两形态同缺口）。
    auto savedSpawnCallableVarsC = C.syms.callableObjVars_;
    for (auto& spC : stmt.params) {
        if (C.typeSys->isFunctionTypedParam(spC))
            C.syms.callableObjVars_.insert(meta::AuraNames::safeName(spC.name));
    }
    if (needsThisCapture) {
        C.syms.currentClosureThisHandle_ = "_sp_this_f";
        // 缺口 1：task body 首语句物化 frame-local 句柄（协程 lambda init-capture 的
        // GcRootHandle 存在 g++ 暂存窗口 → 首段 GC 后不重定位；物化句柄先于任何 GC
        // 注册、地址固定 → GC 可重定位），体内 self 恒映射物化句柄
        // feature-15 S8（G4 新轨）：`FrameSlot<decltype(_sp_this_raw)> _sp_this_f(_rf_N, _sp_this_raw);`
        C.writeLine(cpp, spawnThisSlotDecl(c));
    }
    // feature-15 S8（G4 新轨）：自由变量帧槽化（栈局部复制 + add，首行、任何 GC 之前）
    if (!freeVars.empty()) {
        const std::string g4Decls = crossThreadSlotDecls(freeVars);
        if (!g4Decls.empty()) cpp << g4Decls;
    }
    // isCoroutine=true：若 callee 为协程函数，genExpr 自动加 co_await；返回值丢弃
    C.writeLine(cpp, C.exprs->genExpr(*stmt.callExpr, true, c) + ";");
    c.insideSyncBlock = savedInsideSyncBlockSpawnCall;   // 🔴 bug-98（A″）：恢复外层 sync 块语义
    C.syms.callableObjVars_ = savedSpawnCallableVarsC;   // bug-75: 恢复外层集合
    C.syms.currentClosureThisHandle_ = savedClosureHandle;
    c.methodThisHandle = savedMethodHandle;
    C.writeLine(cpp, "co_return;");
    C.out.indentLevel_--;
    cpp << C.indentStr() << "}(";
    // feature-14 P2：_tasks 实参已移除；逗号归属重新计算 + 收尾 ")" 配对 addTask(
    bool firstArgDone = false;
    for (auto& v : freeVars) {
        if (firstArgDone) cpp << ", ";
        // feature-15 S7-B5（方案 E）：自由变量若是 GC 根**句柄**变量，新轨的声明可能是
        //   `FrameSlot<T>`（**不可复制**：value_ 的地址已被帧槽引用）。
        //   旧轨把它按值拷贝进 `auto` 形参（GcRootHandle 可拷贝）⇒ 帧槽形态会命中
        //   deleted copy ctor。修法：新轨传**裸指针值** + Global 根包装 ——
        //     · lambda 形参 `auto` 推导为 `GcRootHandle<T>` ⇒ 体内 `.get()` 用法不变
        //       （形参名仍登记在类型表 ⇒ genIdentifier 照旧发 .get()）；
        //     · Global 根跨线程安全（lambda 在提交线程构造 / 可能在 worker 线程析构，
        //       bug-72 的教训），比旧轨的 ThreadLocal 句柄副本更稳。
        //   旧轨（未选 G2 / 无帧）：仍传裸名 ⇒ 产物逐字保真。
        const std::string vn = meta::AuraNames::safeName(v);
        if (g4SlotVar(vn)) {
            // feature-15 S8（G4 新轨）：裸值实参，形参 `_sp_cap_<name>` 推导为裸指针；
            //   体内首行已帧槽化为原名 ⇒ 消费点 `.get()` 用法不变。
            cpp << vn << ".get()";
        } else if (C.fn.frameEmitted_ && C.syms.gcRootTypes_.count(vn) > 0) {
            const auto gtIt = C.syms.gcRootTypes_.find(vn);
            const std::string gt = gtIt != C.syms.gcRootTypes_.end() ? gtIt->second
                                                              : "decltype(" + vn + ")";
            cpp << "aura_rt::GcRootHandle<" << gt << ">(" << vn
                << ".get(), aura_rt::GcRootScope::Global)";
        } else {
            cpp << vn;
        }
        firstArgDone = true;
    }
    if (refsIo) {   // #46：追加了 io 参数才传 io
        if (firstArgDone) cpp << ", ";
        cpp << "io";
        firstArgDone = true;
    }
    (void)firstArgDone;
    cpp << "));\n";
}

// bug-73：调用形态 spawn 的目标是否为协程函数（具名函数 / 协程闭包 / 协程方法）。
//
// 判定口径与 genCall / genMethodCall 的 co_await 判定同源（bug-02 固定点收敛后的
// coroutineFunctions_）：
//   - 具名函数：键 = 函数名（coroutineFunctions_）
//   - 协程闭包值：C.syms.coroClosureNames_ 按名登记
//   - 方法：键 = "ReceiverType.methodName"，receiver 类型取 inferredType 的
//     RecordSemType.canonicalName 截断 '<'（ExprMethodCall.cpp 同款口径）
// 判定为真 ⇒ 生成的调用返回 lazy aura_rt::task<T> ⇒ 线程版必须显式驱动
//（否则返回值被 submit 的 std::function<void()> 擦除 → 协程体静默不执行）。
bool CgStmtEmitter::spawnCallTargetIsCoroutine(const ASTNode& callExpr) const {
    if (auto* call = dynamic_cast<const CallExpr*>(&callExpr)) {
        auto* id = dynamic_cast<const Identifier*>(call->callee.get());
        if (!id) return false;
        // feature-24 批 5（A1）：协程事实来自 summary（ModuleView；本地/导入统一）。
        return C.env->isCoroutineFn(id->name)
            || C.syms.coroClosureNames_.contains(id->name);
    }
    if (auto* mc = dynamic_cast<const MethodCallExpr*>(&callExpr)) {
        if (!mc->object || !mc->object->inferredType) return false;
        auto* rec = dynamic_cast<const RecordSemType*>(mc->object->inferredType);
        if (!rec || rec->canonicalName.empty()) return false;
        std::string recvKey = rec->canonicalName;
        size_t lt = recvKey.find('<');
        if (lt != std::string::npos) recvKey = recvKey.substr(0, lt);
        return C.env->isCoroutineMethod(recvKey, mc->method);   // 批 5（A1）
    }
    return false;
}

// 调用形态（sync thread 块内）：spawn func(args)
// 生成：_stx.submit([fv..., &io]() mutable { 调用; });
void CgStmtEmitter::genSpawnCallAsThread(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c) {
    bool oldIoSync = C.mod.ioSync_;
    const bool savedCoroFlag = c.isCoroutine;
    C.mod.ioSync_ = true;                      // 强制 io 方法 _sync 版本
    c.isCoroutine = false; // 普通 lambda，禁止 co_await

    // 1. 自由变量 + io 使用检测
    std::set<std::string> allRefs;
    IdRefCollector idCol(allRefs);
    idCol.collectExpr(*stmt.callExpr);
    std::set<std::string> builtins = {"io"};   // feature-14 P2: _tasks 退役
    std::vector<std::string> freeVars;
    bool ioUsed = false;
    // bug-24：调用表达式引用 receiver（self/p）→ 不进 freeVars（this 别名），lambda 改 [this] 捕获
    bool needsThisCapture = false;
    for (auto& name : allRefs) {
        if (!c.receiverName.empty() && name == c.receiverName) {
            needsThisCapture = true;
            continue;
        }
        if (name == "io") { ioUsed = true; continue; }
        if (builtins.contains(name)) continue;
        if (C.types.registeredTypes_.contains(name)) continue;
        // 内置函数名不捕获（同 StmtSync——关联调研发现 (a)：gc_force 等被当自由变量）
        if (BuiltinRegistry::get().hasFunctionName(name)) continue;
        freeVars.push_back(name);
    }
    // #46 兜底：线程形态 callExpr 引用 io（&io 引用捕获）但外层无 io → 干净报错
    if (ioUsed && !C.fn.ioInScope_) {
        C.error(stmt, "spawn requires an 'io' variable in the enclosing scope; "
                    "add an 'io: Io' parameter to the enclosing function");
        C.mod.ioSync_ = oldIoSync;
        c.isCoroutine = savedCoroFlag;
        return;
    }

    // 2. 捕获列表：引用 receiver 时 init-capture 专属句柄 _sp_this（#56 §1.8，
    //    Global 根跨线程逃逸；capture-init 源同 genSpawnStmt——缺口 3 取外层句柄
    //    .get() / 入口句柄 .get()，不写裸 this）+ freeVars 值捕获 + io 引用捕获
    cpp << C.indentStr() << "_stx.submit([";
    bool firstCapture = true;
    // feature-15 S8（G4 新轨）：源有根时改裸值 init-capture `_sp_this_raw`（体内首行物化）。
    if (needsThisCapture) {
        cpp << spawnThisCaptureItem(c);
        firstCapture = false;
    }
    for (const auto & freeVar : freeVars) {
        if (!firstCapture) cpp << ", ";
        firstCapture = false;
        // bug-72：GC 根 / 视图根自由变量 → Global 根 init-capture（ThreadLocal 句柄副本
        // 在提交线程注册、worker 线程析构 → 摘错 thread-local 根链表 → 扫根 GC UAF）
        cpp << crossThreadCaptureItem(freeVar);
    }
    if (ioUsed) {
        if (!firstCapture) cpp << ", ";
        cpp << "&io";
    }
    cpp << "]() mutable {";
    C.out.indentLevel_++;
    // feature-15 S7-B0：调用形态 spawn 的线程 lambda 同样逃逸（提交线程池），捕获列表是
    //   `[_sp_this=..., freeVars..., &io]` —— 不含 `_rf_N` ⇒ 体内不能引用外层帧。
    //   S6-B1 只补了块形态线程版（:726），此调用形态漏项 ⇒ 本波补。
    FrameIdGuard _fg(C, cpp);
    // #56 §1.8：lambda 体生成期间隔离外层闭包/方法句柄映射（body 内 self → 捕获句柄
    // .get()）；体后恢复。线程版为普通 lambda（非协程），无缺口 1 的协程暂存窗口，
    // 直接映射 init-capture 句柄（move 进线程池队列时注册正确迁移）
    std::string savedClosureHandle = C.syms.currentClosureThisHandle_;
    std::string savedMethodHandle = c.methodThisHandle;
    // bug-75: spawn 形参中的函数类型（fun 值）注册进 C.syms.callableObjVars_ —— body 内对
    // 形参的直呼 g(x) 命中 ExprCall isFunValueCall -> g->invoke(g, x)。spawn lambda
    // 形参实为裸 aura_rt::CallableObj<R,...>*（非 GcRootHandle），直呼即坏 C++。
    // 与 DeclFun.cpp:177（函数形参）/ ExprClosure.cpp:1367（闭包形参）同源同机制；
    // spawn 形态此前漏注册 —— bug-75 唯一根因（协程/线程两形态同缺口）。
    auto savedSpawnCallableVarsT = C.syms.callableObjVars_;
    for (auto& spT : stmt.params)
        if (C.typeSys->isFunctionTypedParam(spT))
            C.syms.callableObjVars_.insert(meta::AuraNames::safeName(spT.name));
    if (needsThisCapture) C.syms.currentClosureThisHandle_ = spawnThisHandleName(c);
    // feature-15 S8（G4 新轨）：body 首行物化 `_sp_this_f` 帧槽 + 自由变量帧槽化
    //   （栈局部复制 + add；在任何 GC 触发点之前）。旧轨两者皆空 ⇒ 产物逐字不变。
    if (needsThisCapture) C.writeLine(cpp, spawnThisSlotDecl(c));
    if (!freeVars.empty()) {
        const std::string g4Decls = crossThreadSlotDecls(freeVars);
        if (!g4Decls.empty()) cpp << g4Decls;
    }
    // bug-73：callee 为协程函数时调用返回 lazy task<void>/<T>——submit 的
    // std::function<void()> 会擦除返回值并立即析构（initial_suspend = suspend_always）
    // → 协程体静默不执行。改在 worker 内显式驱动至完成（run_to_completion 内部
    // resume 至 completion + 异常重抛；抛出后由 workerLoop 记入 group 异常列表）。
    // bug-104（B7）：本形态**自己**包 void 版 run_to_completion（语句位置丢弃值）⇒
    //   生成 callText 期间抑制 genCallExpr 的 run_to_completion_value 自动包装，
    //   避免 `run_to_completion(run_to_completion_value(...))` 双层（产物形态与
    //   bug-73 断言逐字一致）。
    const bool savedSuppressSyncDrive = c.suppressSyncDriveCoroCall;
    c.suppressSyncDriveCoroCall = true;
    std::string callText = C.exprs->genExpr(*stmt.callExpr, false, c);
    c.suppressSyncDriveCoroCall = savedSuppressSyncDrive;
    if (spawnCallTargetIsCoroutine(*stmt.callExpr))
        callText = "aura_rt::run_to_completion(" + callText + ")";
    C.writeLine(cpp, callText + ";");
    C.syms.callableObjVars_ = savedSpawnCallableVarsT;   // bug-75: 恢复外层集合
    C.syms.currentClosureThisHandle_ = savedClosureHandle;
    c.methodThisHandle = savedMethodHandle;
    C.out.indentLevel_--;
    cpp << "\n" << C.indentStr() << "});\n";

    C.mod.ioSync_ = oldIoSync;
    c.isCoroutine = savedCoroFlag;
}

// ============================================================
// lock 语句：lock (lockExpr) { body }
//
// v1.0 仅 Mutex 分支：生成 RAII guard，生命周期限制在块作用域内。
// _guard 构造时 acquire（m->lock()），析构时 release（m->unlock()）。
// 块结束自动 unlock，无需用户手动操作，且禁止跨函数持有锁。
//
// 注意：lock 块内强制 isCoroutine=false（同步执行）。
//       v1.0 简化：lock 块内调用 io 异步方法需用户自行用 _sync 版本。
// ============================================================
void CgStmtEmitter::genLockStmt(std::ostream& cpp, const LockStmt& stmt,
                                  bool /*isCoroutine*/, FunctionGenContext& c) {
    // v1.2: 多锁 lock (e1, e2, ...) { body }
    // - 单锁（lockExprs.size()==1）：走简化路径，与 v1.1 行为一致
    // - 多锁（lockExprs.size()>=2）：按声明顺序构造 variant<Guard>，存入 vector
    //   完整地址排序推到 v1.3（RWMutex.r()/w() 返回 Guard 临时对象，无法参与排序）
    //   当前实现等价于手写嵌套 lock(a) { lock(b) { } }，死锁预防由 L5 运行时检测兜底

    // 求值每个锁表达式，读取 Sema 标注的 inferredType
    struct LockInfo {
        std::string cppExpr;     // 求值后的 C++ 表达式
        std::string typeName;    // Mutex / RWMutexReadView / RWMutexWriteView / Once
    };
    std::vector<LockInfo> locks;
    locks.reserve(stmt.lockExprs.size());
    for (auto& e : stmt.lockExprs) {
        if (!e) continue;
        std::string cppExpr = C.exprs->genExpr(*e, false, c);
        std::string typeName;
        if (e->inferredType) {
            if (auto* gs = dynamic_cast<const GenericSemType*>(e->inferredType)) {
                typeName = gs->name;
            }
        }
        locks.push_back({cppExpr, typeName});
    }

    // Once 分支（仅单锁，Sema L8 已保证多锁时无 Once）
    if (locks.size() == 1 && locks[0].typeName == "Once") {
        C.writeLine(cpp, locks[0].cppExpr + "->do_([&] {");
        C.out.indentLevel_++;
        if (stmt.body) genBlock(cpp, *stmt.body, false, c);
        C.out.indentLevel_--;
        C.writeLine(cpp, "});");
        return;
    }

    // 单锁场景：简化路径，不排序
    if (locks.size() == 1) {
        const auto& lk = locks[0];
        cpp << C.indentStr() << "{\n";
        C.out.indentLevel_++;
        if (lk.typeName == "RWMutexReadView" || lk.typeName == "RWMutexWriteView") {
            // lock (rw.r()) { } → auto _guard = rw->r();
            C.writeLine(cpp, "auto _guard = " + lk.cppExpr + ";");
        } else {
            // Mutex 默认
            C.writeLine(cpp, "auto _guard = aura_rt::__acquire_lock(" + lk.cppExpr + ");");
        }
        if (stmt.body) genBlock(cpp, *stmt.body, false, c);
        C.out.indentLevel_--;
        cpp << C.indentStr() << "}\n";
        return;
    }

    // 多锁场景
    // - 全 Mutex：按地址排序后获取（统一锁序，消除锁序反转死锁）
    //   借鉴 std::scoped_lock 的死锁避免思想，但用 safepoint 感知的 Guard 逐个获取
    // - 混合（含 RWMutex.r()/.w()）：按声明顺序获取（RWMutex 返回 Guard 临时对象，
    //   无法参与地址排序；用户需自行保证锁序一致）
    bool allMutex = true;
    for (auto& lk : locks) {
        if (lk.typeName != "Mutex") {
            allMutex = false;
            break;
        }
    }

    if (allMutex) {
        // 全 Mutex：地址排序 + 逐个获取
        cpp << C.indentStr() << "{\n";
        C.out.indentLevel_++;
        // 1. 求值所有锁表达式到数组
        std::string arrInit = "{";
        for (size_t i = 0; i < locks.size(); ++i) {
            if (i > 0) arrInit += ", ";
            arrInit += locks[i].cppExpr;
        }
        arrInit += '}';
        C.writeLine(cpp, "aura_rt::Mutex* _ms[] = " + arrInit + ";");
        // 2. GcRootHandle 保护每个元素（GC compact 时自动更新指针）
        for (size_t i = 0; i < locks.size(); ++i) {
            C.writeLine(cpp, "aura_rt::GcRootHandle<aura_rt::Mutex*> _r" +
                         std::to_string(i) + "(_ms[" + std::to_string(i) + "]);");
        }
        // 3. 按地址排序（std::sort 交换数组元素值，GcRootHandle 仍指向数组地址，正确）
        C.writeLine(cpp, "std::sort(std::begin(_ms), std::end(_ms));");
        // 4. 逐个获取锁（用索引访问，确保读取 GcRootHandle 更新后的最新值）
        C.writeLine(cpp, "std::vector<aura_rt::Mutex::Guard> _guards;");
        C.writeLine(cpp, "_guards.reserve(" + std::to_string(locks.size()) + ");");
        C.writeLine(cpp, "for (size_t _i = 0; _i < sizeof(_ms)/sizeof(_ms[0]); ++_i) {");
        C.out.indentLevel_++;
        C.writeLine(cpp, "_guards.emplace_back(aura_rt::__acquire_lock(_ms[_i]));");
        C.out.indentLevel_--;
        C.writeLine(cpp, "}");
        if (stmt.body) genBlock(cpp, *stmt.body, false, c);
        // _guards 在块结束析构，按逆序释放锁
        C.out.indentLevel_--;
        cpp << C.indentStr() << "}\n";
        return;
    }

    // 混合场景：按声明顺序获取（无法地址排序，用户需保证锁序一致）
    cpp << C.indentStr() << "{\n";
    C.out.indentLevel_++;
    C.writeLine(cpp, "std::vector<aura_rt::LockGuardVariant> _guards;");
    C.writeLine(cpp, "_guards.reserve(" + std::to_string(locks.size()) + ");");
    for (const auto & [cppExpr, typeName] : locks) {
        if (typeName == "RWMutexReadView" || typeName == "RWMutexWriteView") {
            C.writeLine(cpp, "_guards.emplace_back(" + cppExpr + ");");
        } else {
            // Mutex
            C.writeLine(cpp, "_guards.emplace_back(aura_rt::__acquire_lock(" + cppExpr + "));");
        }
    }
    if (stmt.body) genBlock(cpp, *stmt.body, false, c);
    // _guards 在块结束析构，按逆序释放锁
    C.out.indentLevel_--;
    cpp << C.indentStr() << "}\n";
}

// ============================================================
// sync thread 内的 spawn：生成 std::function 并提交到线程池
//
// 生成代码结构：
//   _stx.submit([capture_list]() mutable { body });
//
// 关键约束：
//   1. 使用值捕获 [capture_list] 而非参数传递，避免 lambda 返回值与 submit 签名冲突
//   2. 强制 C.mod.ioSync_=true（sync thread 内不能用 co_await）
//   3. worker 入口/出口由 ThreadPool 管理，GC registerThread 已在 workerLoop 完成
//   4. mutable 标记：允许 lambda 内修改捕获的变量
// ============================================================
void CgStmtEmitter::genSpawnAsThread(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c) {
    // R3 由 Sema 保证：sync thread 内 spawn 必须显式传参
    // 此处 stmt.params 非空（调用形态已由 genSpawnStmt 分派到 genSpawnCallAsThread）

    bool oldIoSync = C.mod.ioSync_;
    const bool savedCoroFlag = c.isCoroutine;
    C.mod.ioSync_ = true;                     // 强制 io 方法用 _sync 版本（不能用 co_await）
    c.isCoroutine = false; // sync thread lambda 不是协程，禁止 co_await

    // 生成捕获列表：显式参数按值捕获
    // io 特殊处理：引用捕获（Io 通常不可拷贝，且共享底层 iocp）
    // bug-224（2026-12-20）：`_stx.submit([` 的写出后移到参数循环 + io 校验之后——
    //   外层无 io 的错误路径不再写出半截代码（原校验在写捕获列表之后）。
    bool hasIo = false;
    bool explicitArgs = !stmt.args.empty();
    std::vector<std::string> captureItems;   // 非 io 参数捕获项（裸名 或 init-capture）
    // #56 §1.8（线程版同款）：params 中的 receiver 名（self/p）是 this 别名——不声明为
    // lambda 参数、不捕获裸名（外层无此 C++ 变量），改 init-capture 专属句柄 _sp_this
    //（Global 根跨线程逃逸；capture-init 源同其余落点——缺口 3 取外层句柄 .get() /
    // 入口句柄 .get()，不写裸 this）
    bool needsThisCapture = false;
    for (auto& p : stmt.params)
        if (!c.receiverName.empty() && p.name == c.receiverName)
            needsThisCapture = true;
    // feature-15 S8（G4）：源有根时改裸值 init-capture `_sp_this_raw`（体内首行物化）
    if (needsThisCapture) captureItems.push_back(spawnThisCaptureItem(c));
    // 值类型显式实参参数：body 生成期间屏蔽外层同名 GcRootHandle 残留（否则误生 .get()）
    std::vector<IterVarGuard> valueGuards;
    valueGuards.reserve(stmt.params.size()); // 防扩容拷贝迁移提前析构恢复（同 genSpawnStmt）
    // 堆类型显式实参的 handle 名（body 生成期间注册 C.syms.gcRootTypes_ → 参数名自动 .get()）
    std::vector<std::pair<std::string, std::string>> heapInitNames; // (name, cppType)
    // feature-15 S8（G4）：同名绑定且为真 GC 根的参数名（body 首行帧槽化回原名）
    std::vector<std::string> g4SlotParams;
    // bug-221：接口视图显式形参（sync thread 版）——跨线程捕获形态是 ViewRoot<T> Global 根
    //   （视图 = { fnPtr, self } 复合值，裸值捕获的 self 在 worker 线程 GC 不可见）；
    //   body 期间登记 valueTypeVarNames_（`.` 访问，同 genSpawnStmt 217 ②）与
    //   viewRootVarNames_/viewRootTypes_（`sh.get()` 取最新 self，同 crossThreadCaptureItem）。
    struct SpawnThreadViewParam {
        std::string auraName;   // Aura 原名（valueTypeVarNames_ 键，ExprMethodCall 按 id->name 判）
        std::string cppName;    // safeName（viewRootVarNames_ / viewRootTypes_ 键）
        std::string viewType;   // 视图 C++ 类型（ViewRoot<T> 的 T）
    };
    std::vector<SpawnThreadViewParam> viewParams;
    for (size_t i = 0; i < stmt.params.size(); ++i) {
        if (stmt.params[i].name == "io") {
            hasIo = true;
            continue;  // io 单独处理
        }
        // receiver 参数 → this 别名，由 _sp_this init-capture 提供（同协程版 genSpawnStmt）
        if (!c.receiverName.empty() && stmt.params[i].name == c.receiverName)
            continue;
        std::string pname = meta::AuraNames::safeName(stmt.params[i].name);
        // bug-221：形参 C++ 类型（io 名称特殊态之外统一算；视图判定同 genSpawnStmt）
        const std::string paramCpp = stmt.params[i].type
            ? C.typeSys->mapParamType(*stmt.params[i].type) : std::string();
        const bool paramIsIfaceView = !paramCpp.empty()
            && C.typeSys->isIfaceViewTypeName(paramCpp);
        // bug-10：显式实参 init-capture。args[i] 索引与 params[i] 位置对齐（io 在 params
        // 中占位，如 (io,x)(io,3) 中 args[0]=io 对应 params[0]=io），跳过 io 时勿收缩索引。
        if (explicitArgs && i < stmt.args.size() && stmt.args[i]) {
            const SemType* argTy = stmt.args[i]->inferredType;
            // bug-219 追加（2026-12-20）：sync thread 显式 Callable 形参位——实参先按 Callable
            //   目标包装为 CallableErased*（与 ExprCall / genSpawnStmt 同源），再按堆类型
            //   Global 根捕获（GcRootHandle<aura_rt::CallableErased*>）；body 内 c() 走
            //   invokeErased。旧实现按实参自身类型（FuncSemType → CallableObj*）捕获 ⇒
            //   init-capture 的类型与形参 Callable 不一致 / 调用面判据错位。
            const bool paramIsCallable = stmt.params[i].type
                && C.typeSys->mapParamType(*stmt.params[i].type) == "aura_rt::CallableErased*";
            if (paramIsCallable) {
                const std::string typeName = "aura_rt::CallableErased*";
                std::string expr = (argTy && dynamic_cast<const CallableSemType*>(argTy))
                    ? C.exprs->genExpr(*stmt.args[i], false, c)
                    : C.exprs->genErasedInitValue(*stmt.args[i], nullptr, c);
                captureItems.push_back(pname + " = aura_rt::GcRootHandle<" + typeName
                                       + ">(" + expr + ", aura_rt::GcRootScope::Global)");
                heapInitNames.emplace_back(pname, typeName);
            } else if (paramIsIfaceView) {
                // bug-221（2026-12-20）：接口视图显式形参——实参为 record 时先转视图值
                //   （genRecordToViewIIFE，与 genSpawnStmt bug-217 ③ / 普通调用同源）；
                //   视图值实参（genExpr 已是视图值，如外层 ViewRoot 变量 → `.get()`）透传。
                //   捕获为 ViewRoot<paramCpp> Global 根（跨线程安全：提交线程构造、worker
                //   线程使用/析构，Global 根与线程无关）；body 内参数名经 viewRootVarNames_
                //   生成 `.get()` 取最新 self。（修复前：record 实参落堆分支 →
                //   GcRootHandle<Sq*> + `sh.get()->area()` 坏 C++；视图实参落裸值分支 →
                //   self 无跨线程根。）
                std::string argExpr = C.exprs->genExpr(*stmt.args[i], false, c);
                const auto* rt = argTy ? dynamic_cast<const RecordSemType*>(argTy) : nullptr;
                if (rt && !rt->canonicalName.empty())
                    argExpr = C.typeSys->genRecordToViewIIFE(argExpr, rt->canonicalName, paramCpp);
                captureItems.push_back(pname + " = aura_rt::ViewRoot<" + paramCpp + ">("
                                       + argExpr + ", aura_rt::GcRootScope::Global)");
                viewParams.push_back({stmt.params[i].name, pname, paramCpp});
                // 形参是视图（值结构体），屏蔽外层同名 GC 根类型表残留（同值类型分支）
                valueGuards.emplace_back(C, pname);
            } else if (argTy && C.exprs->isHeapSemType(argTy, &c.tParams) && !CgExprEmitter::isIfaceView(argTy)) {
                // 堆类型实参：init-capture 持 GcRootHandle Global 根（对齐 ExprClosure
                // L479-484 跨线程捕获先例——ThreadLocal 根对跨线程闭包不安全，须 Global）。
                // 裸值 init-capture 捕获 .get() 裸指针，worker 线程 GC 扫描看不到提交线程
                // 栈上源值 → 悬垂，故必须 Global 根形态。T 用 mapSemType 得实参 C++ 指针类型。
                std::string expr = C.exprs->genExpr(*stmt.args[i], false, c);
                std::string typeName = C.typeSys->mapSemType(*argTy);
                captureItems.push_back(pname + " = aura_rt::GcRootHandle<" + typeName
                                       + ">(" + expr + ", aura_rt::GcRootScope::Global)");
                heapInitNames.emplace_back(pname, typeName);
            } else {
                // 值类型实参（含接口视图——isIfaceView 无法 GcRootHandle 包裹，按值处理）：
                // 裸 init-capture，实参在捕获初始化器求值（提交线程、外层作用域）。
                captureItems.push_back(pname + " = " + C.exprs->genExpr(*stmt.args[i], false, c));
                // 值捕获为裸值，body 内参数名须为裸标识符；屏蔽外层同名 GcRootHandle 残留
                valueGuards.emplace_back(C, pname);
            }
        } else {
            // 同名自动绑定（args 空 或 数量不匹配兜底——bug-21 Sema 已拦截数量不匹配，兜底为死代码）
            // bug-223：接口视图形参 + 外层 record 变量 → 不走 crossThreadCaptureItem 的
            //   堆根分支（会捕获 GcRootHandle<Sq*>，与视图形参不匹配且无 record→view），
            //   改 ViewRoot<paramCpp> Global 根捕获 + record→view IIFE（复用 bug-221
            //   viewParams 三表登记）。外层视图变量保留 crossThreadCaptureItem 的
            //   viewRoot 分支（当前正常）。
            const bool outerIsViewVar = C.syms.viewRootVarNames_.contains(pname);
            const std::string recViewExpr = (paramIsIfaceView && !outerIsViewVar)
                ? spawnAutobindRecordToViewExpr(C, pname, paramCpp) : std::string();
            if (!recViewExpr.empty()) {
                captureItems.push_back(pname + " = aura_rt::ViewRoot<" + paramCpp + ">("
                                       + recViewExpr + ", aura_rt::GcRootScope::Global)");
                viewParams.push_back({stmt.params[i].name, pname, paramCpp});
                valueGuards.emplace_back(C, pname);
            } else {
                // bug-72：外层同名变量若为 GC 根 / 视图根 → Global 根 init-capture（裸名值捕获的
                // ThreadLocal 副本跨线程析构会摘错根链表 → 后续扫根 GC UAF）
                // feature-15 S8（G4）：真 GC 根改裸值捕获 + body 首行帧槽化（记入 g4SlotParams）
                if (g4SlotVar(stmt.params[i].name)) g4SlotParams.push_back(stmt.params[i].name);
                captureItems.push_back(crossThreadCaptureItem(stmt.params[i].name));
            }
        }
    }
    // bug-224（2026-12-20）：sync thread 版补 #46——形参未声明 io 但 body 引用外层 io 时，
    //   捕获列表末尾按需追加 `&io`（与 genSpawnStmt 自动追加 `Io& io` 形参同口径；线程版
    //   走引用捕获、无形参）。IdRefCollector 穿透嵌套 spawn/语言闭包保守收集。
    bool bodyRefsIo = false;
    if (!hasIo) {
        std::set<std::string> refs;
        IdRefCollector ioCol(refs);
        for (auto& s : stmt.body) if (s) ioCol.collectStmt(*s);
        bodyRefsIo = refs.contains("io");
    }
    // #46 兜底：显式声明 io 形参 / body 引用需捕获，但外层无 io → 干净报错
    //   （bug-224 起前移到写任何 cpp 之前，避免错误路径留下半截 `_stx.submit([`）
    if ((hasIo || bodyRefsIo) && !C.fn.ioInScope_) {
        C.error(stmt, "spawn requires an 'io' variable in the enclosing scope; "
                    "add an 'io: Io' parameter to the enclosing function");
        C.mod.ioSync_ = oldIoSync;
        c.isCoroutine = savedCoroFlag;
        return;
    }
    cpp << C.indentStr() << "_stx.submit([";
    // 值捕获列表
    for (size_t i = 0; i < captureItems.size(); ++i) {
        if (i > 0) cpp << ", ";
        cpp << captureItems[i];
    }
    // io 引用捕获（最后添加）
    if (hasIo || bodyRefsIo) {
        if (!captureItems.empty()) cpp << ", ";
        cpp << "&io";
    }
    cpp << "]() mutable {";

    // 堆类型显式实参：body 生成期间注册 C.syms.gcRootTypes_，参数名引用自动
    // 生成 .get()（闭包体内 GcRootHandle 解引用取最新指针）；body 结束后恢复外层状态
    struct SavedHeapRoot { std::string name; bool hadType{}; std::string savedType; };
    std::vector<SavedHeapRoot> savedHeapRoots;
    savedHeapRoots.reserve(heapInitNames.size());
    for (auto& hp : heapInitNames) {
        SavedHeapRoot sr;
        sr.name = hp.first;
        auto it = C.syms.gcRootTypes_.find(hp.first);
        sr.hadType = it != C.syms.gcRootTypes_.end();
        if (sr.hadType) sr.savedType = it->second;
        C.syms.gcRootTypes_[hp.first] = hp.second;
        savedHeapRoots.push_back(std::move(sr));
    }

    // lambda body
    C.out.indentLevel_++;
    // #56 §1.8：body 生成期间隔离外层闭包/方法句柄映射（body 内 self → 捕获句柄
    // .get()）；体后恢复。线程版为普通 lambda（非协程），无缺口 1 协程暂存窗口，
    // 直接映射 init-capture 句柄（move 进线程池队列时注册正确迁移）
    std::string savedClosureHandle = C.syms.currentClosureThisHandle_;
    std::string savedMethodHandle = c.methodThisHandle;
    // bug-224（2026-12-20）：io 形参（显式声明或 body 引用自动捕获 `&io`）在 lambda 作用域
    //   内可见 → body 生成期间置 C.fn.ioInScope_（save/restore），供嵌套 spawn 判定
    //   （与 genSpawnStmt 的 #46 维护同款）。
    bool savedIoInScope = C.fn.ioInScope_;
    if (hasIo || bodyRefsIo) C.fn.ioInScope_ = true;
    // bug-75: spawn 形参中的函数类型（fun 值）注册进 C.syms.callableObjVars_ —— body 内对
    // 形参的直呼 g(x) 命中 ExprCall isFunValueCall -> g->invoke(g, x)。spawn lambda
    // 形参实为裸 aura_rt::CallableObj<R,...>*（非 GcRootHandle），直呼即坏 C++。
    // 与 DeclFun.cpp:177（函数形参）/ ExprClosure.cpp:1367（闭包形参）同源同机制；
    // spawn 形态此前漏注册 —— bug-75 唯一根因（协程/线程两形态同缺口）。
    auto savedSpawnCallableVarsT2 = C.syms.callableObjVars_;
    for (auto& spT2 : stmt.params)
        if (C.typeSys->isFunctionTypedParam(spT2))
            C.syms.callableObjVars_.insert(meta::AuraNames::safeName(spT2.name));
    // bug-221：接口视图形参 body 期间登记（save/restore 整表，同 genSpawnStmt 217 ②）：
    //   · valueTypeVarNames_（Aura 原名）→ ExprMethodCall/ExprAccess 判 `.` 访问；
    //   · viewRootVarNames_/viewRootTypes_（safeName → 视图 C++ 类型）→ genIdentifier 判
    //     `.get()`（ViewRoot 包裹，取最新 self）。
    auto savedSpawnValueTypeVarsT2 = C.types.valueTypeVarNames_;
    auto savedSpawnViewRootVarsT2 = C.syms.viewRootVarNames_;
    auto savedSpawnViewRootTypesT2 = C.syms.viewRootTypes_;
    for (const auto& vp : viewParams) {
        C.types.valueTypeVarNames_.insert(vp.auraName);
        C.syms.viewRootVarNames_.insert(vp.cppName);
        C.syms.viewRootTypes_[vp.cppName] = vp.viewType;
    }
    if (needsThisCapture) C.syms.currentClosureThisHandle_ = spawnThisHandleName(c);
    // 显式参数已在 Sema 中注册为只读符号，此处直接生成体
    // feature-15 S6-B1：spawn 线程体是**逃逸** lambda（提交线程池）⇒ 必须有自己的帧。
    {
        FrameIdGuard _fg(C, cpp);
        // feature-15 S8（G4 新轨）：body 首行物化 `_sp_this_f` + 同名参数帧槽化
        //   （栈局部复制 + add，在任何 GC 触发点之前）。旧轨两者皆空 ⇒ 产物逐字不变。
        if (needsThisCapture) C.writeLine(cpp, spawnThisSlotDecl(c));
        if (!g4SlotParams.empty()) {
            const std::string g4Decls = crossThreadSlotDecls(g4SlotParams);
            if (!g4Decls.empty()) cpp << g4Decls;
        }
        for (auto& s : stmt.body) {
            if (s) genStmt(cpp, *s, false, c);  // 非协程！
        }
    }
    C.syms.callableObjVars_ = savedSpawnCallableVarsT2;   // bug-75: 恢复外层集合
    // bug-221：恢复接口视图形参登记的外层三表
    C.types.valueTypeVarNames_ = savedSpawnValueTypeVarsT2;
    C.syms.viewRootVarNames_ = savedSpawnViewRootVarsT2;
    C.syms.viewRootTypes_ = savedSpawnViewRootTypesT2;
    C.syms.currentClosureThisHandle_ = savedClosureHandle;
    c.methodThisHandle = savedMethodHandle;
    C.fn.ioInScope_ = savedIoInScope;   // bug-224：恢复外层 io 作用域标记
    C.out.indentLevel_--;
    cpp << "\n";

    // 恢复外层 C.syms.gcRootTypes_ 状态
    for (auto& sr : savedHeapRoots) {
        if (sr.hadType) C.syms.gcRootTypes_[sr.name] = sr.savedType;
        else C.syms.gcRootTypes_.erase(sr.name);
    }

    cpp << C.indentStr() << "});\n";

    C.mod.ioSync_ = oldIoSync;
    c.isCoroutine = savedCoroFlag;
}

// ============================================================
// bug-72：跨线程捕获发射处的 GC 根捕获形态
//
// 机制：GcRootHandle / ViewRoot 内的句柄是 thread-local 侵入式链表节点（注册与注销都用
// 「当前线程」的 tl_roots_）。spawn / sync thread 的 lambda 在**提交线程**构造（句柄注册
// 进提交线程链表），却在**执行它的 worker 线程**析构 → unregisterRootThreadLocal 用
// worker 的 tl_roots_ 摘链（worker 无链表时直接 return）→ 提交线程链表残留已析构节点 →
// 之后任意扫根 GC 读取已释放内存（ASAN 实测：mark_sweep.cpp 扫根 READ heap-use-after-free）。
//
// 修复：命中的 GC 根 / 视图根捕获改**同名 init-capture 的 Global 根**——注册进
// globalRoots_（互斥保护、按 ptr_ref_ 值查找），注册线程与析构线程无关；lambda 体内
// `name.get()` 形态不变（同名 init-capture 遮蔽外层变量），生成代码其余部分零改动。
// 同名命中两项时优先 GcRootHandle（与 genIdentifier 判定顺序一致）。
// 返回：未命中 → 裸名（原行为不变）。
// ============================================================
std::string CgStmtEmitter::crossThreadCaptureItem(const std::string& rawName) const {
    std::string cn = meta::AuraNames::safeName(rawName);
    // feature-15 S9-C3：判据统一到类型表（原「名字集命中 + 类型查表」两步已合并为一次查表）
    if (const auto it = C.syms.gcRootTypes_.find(cn); it != C.syms.gcRootTypes_.end()) {
        // feature-15 S8（G4 新轨）：改**裸值 + 内部名**捕获（不注册任何根）；
        //   lambda 体首行由 crossThreadSlotDecls 帧槽化回原名 ⇒ 体内 `.get()` 不变。
        //   ⚠️ 窗口（lambda 构造 → 首行 add）由**外层活变量**的根覆盖（R1 确认表）。
        if (g4SlotVar(cn))
            return crossThreadCapName(cn) + " = " + cn + ".get()";
        return cn + " = aura_rt::GcRootHandle<" + it->second + ">(" + cn
               + ".get(), aura_rt::GcRootScope::Global)";
    } else if (C.syms.viewRootVarNames_.contains(cn)) {
        // viewRoot 分支**保留 Global**：视图是 {fnPtr, self} 复合值，FrameSlot 只支持
        // 单指针槽（会把 fnPtr 当对象指针扫）⇒ 复合偏移追踪只能由 ViewRoot 承担。
        if (const auto it = C.syms.viewRootTypes_.find(cn); it != C.syms.viewRootTypes_.end())
            return cn + " = aura_rt::ViewRoot<" + it->second + ">(" + cn + ".v, " + cn
                   + ".h.get(), aura_rt::GcRootScope::Global)";
    }
    return cn;
}

// 同上，但返回**实参表达式**：协程 lambda 的自由变量经形参（`auto v`）承载，不是 capture。
// 形参同样是句柄副本（注册于创建线程、随协程帧在任意线程析构）→ 实参改传 Global 根临时值；
// `auto` 推导类型与修复前完全一致（GcRootHandle<T> / ViewRoot<T>），lambda 体生成零改动。
std::string CgStmtEmitter::crossThreadGlobalArg(const std::string& rawName) const {
    std::string cn = meta::AuraNames::safeName(rawName);
    // feature-15 S9-C3：判据统一到类型表（同 crossThreadCaptureItem）
    if (const auto it = C.syms.gcRootTypes_.find(cn); it != C.syms.gcRootTypes_.end()) {
        // feature-15 S8（G4 新轨）：裸值实参（形参由调用方改名 `_sp_cap_<name>` 承载），
        //   lambda 体首行帧槽化回原名 ⇒ 体内 `.get()` 不变。
        if (g4SlotVar(cn)) return cn + ".get()";
        return "aura_rt::GcRootHandle<" + it->second + ">(" + cn
               + ".get(), aura_rt::GcRootScope::Global)";
    } else if (C.syms.viewRootVarNames_.contains(cn)) {
        // viewRoot 分支保留 Global（同 crossThreadCaptureItem 的复合偏移理由）
        if (const auto it = C.syms.viewRootTypes_.find(cn); it != C.syms.viewRootTypes_.end())
            return "aura_rt::ViewRoot<" + it->second + ">(" + cn + ".v, " + cn
                   + ".h.get(), aura_rt::GcRootScope::Global)";
    }
    return cn;
}

// ============================================================
// feature-15 S8（G4 跨线程，帧级 Global）
//
// 目标：把「每变量一个 Global 句柄」降为「每 lambda 一帧 + 每变量一个帧槽」。
// 旧轨（未选 G4）：`[x = GcRootHandle<T>(x.get(), Global)]` —— Global 根节点每个变量一个。
// 新轨（选 G4）：  `[_sp_cap_x = x.get()]` + body 首行
//                  `aura_rt::FrameSlot<decltype(_sp_cap_x)> x(_rf_N, _sp_cap_x);`
//                  —— 捕获项只是**裸值**（不注册根），真正的根是 lambda 体内的**栈局部**帧槽。
//
// ⚠️ 三个硬约束（违反即引入悬垂，见 scripts/f15_s9_s8_step1_survey.md §2/§3）：
//   ① **绝不能** `add(&this->cap_x)`：捕获值在 lambda 对象 / GC 堆闭包里，地址会被
//      compact 搬移 ⇒ 必须先复制到 lambda 体的**栈局部**再登记（下方 slotDecls 正是这条）。
//   ② 类型串用 `decltype(<捕获项>)`（lambda 体内可见）；不能用 `C.syms.gcRootTypes_` 的
//      `decltype(<raw>)`（`<raw>` 是外层变量，lambda 体内不可见 ⇒ 坏 C++）。
//   ③ 只在捕获源**确为 GC 根**时生效：自由变量看 `C.syms.gcRootTypes_`；receiver 看
//      `receiverSourceIsRooted()`（裸 `this` 的接口默认方法/视图上下文**保留 Global**）；
//      viewRoot（复合偏移语义）与显式堆实参（临时值无外层变量持有）**保留 Global**。
// ============================================================
bool CgStmtEmitter::g4Enabled() const {
    // S9-C7: the G4 group bit is gone; gating is now just "we are inside a frame".
    return C.fn.frameEmitted_;
}

std::string CgStmtEmitter::crossThreadCapName(const std::string& name) const {
    return "_sp_cap_" + meta::AuraNames::safeName(name);
}

bool CgStmtEmitter::g4SlotVar(const std::string& name) const {
    // feature-15 S9-C3（判据迁移）：判据统一到类型表 `C.syms.gcRootTypes_`（原独立名字集已删）——
    //   两者登记范围逐点一致（S9-C3 阶段 1 门禁实证：6 样本 × 两轨产物 md5 全同）。
    return C.stmts->g4Enabled() && C.syms.gcRootTypes_.count(meta::AuraNames::safeName(name)) > 0;
}

std::string CgStmtEmitter::crossThreadSlotDecls(const std::vector<std::string>& names) const {
    if (!C.stmts->g4Enabled()) return "";
    std::string out;
    for (auto& n : names) {
        const std::string cn = meta::AuraNames::safeName(n);
        // 只有真 GC 根（外层 FrameSlot / GcRootHandle 持根）才帧槽化；
        // viewRoot 走 C.syms.viewRootVarNames_（不在类型表）⇒ 自动跳过，保留 Global。
        // feature-15 S9-C3：判据统一到类型表（原名字集已删，登记范围逐点一致）。
        if (C.syms.gcRootTypes_.count(cn) == 0) continue;
        out += C.indentStr() + "aura_rt::FrameSlot<decltype(" + C.stmts->crossThreadCapName(cn) + ")> " + cn
             + "(_rf_" + std::to_string(C.fn.currentFrameId_) + ", " + C.stmts->crossThreadCapName(cn) + ");\n";
    }
    return out;
}

bool CgStmtEmitter::receiverSourceIsRooted(const FunctionGenContext& c) const {
    // receiverThisSourceExpr 三分支：① 闭包/spawn 物化句柄 `.get()`（有根）；
    // ② 方法入口句柄 `_this`（G1 裸针 + 外层帧槽）/`_this.get()`（有根）；
    // ③ 裸 `this` —— 接口默认方法 / 视图 this 上下文：`this` 是成员函数隐式指针，
    //    **没有任何句柄/帧槽持有它** ⇒ 窗口内无根 ⇒ 该上下文保留 Global。
    return !C.syms.currentClosureThisHandle_.empty() || !c.methodThisHandle.empty();
}

std::string CgStmtEmitter::spawnThisCaptureItem(const FunctionGenContext& c) const {
    if (C.stmts->g4Enabled() && C.stmts->receiverSourceIsRooted(c))
        return "_sp_this_raw = " + C.exprs->receiverThisSourceExpr(c);
    return "_sp_this = aura_rt::GcRootHandle<" + c.receiverCppType + "*>("
         + C.exprs->receiverThisSourceExpr(c) + ", aura_rt::GcRootScope::Global)";
}

std::string CgStmtEmitter::spawnThisSlotDecl(const FunctionGenContext& c) const {
    if (C.stmts->g4Enabled() && C.stmts->receiverSourceIsRooted(c))
        return "aura_rt::FrameSlot<decltype(_sp_this_raw)> _sp_this_f(_rf_"
             + std::to_string(C.fn.currentFrameId_) + ", _sp_this_raw);";
    return "aura_rt::GcRootHandle<" + c.receiverCppType + "*> _sp_this_f(_sp_this.get(), "
           "aura_rt::GcRootScope::Global);";
}

std::string CgStmtEmitter::spawnThisHandleName(const FunctionGenContext& c) const {
    // 线程形态旧轨直接用 init-capture 的 `_sp_this` 句柄；G4 新轨捕获的是裸值
    // `_sp_this_raw`（无 `.get()`）⇒ 必须物化出 `_sp_this_f` 帧槽供体内映射。
    if (C.stmts->g4Enabled() && C.stmts->receiverSourceIsRooted(c)) return "_sp_this_f";
    return "_sp_this";
}

} // namespace Aura

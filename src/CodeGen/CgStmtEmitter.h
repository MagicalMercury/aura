#pragma once
// ============================================================
// CgStmtEmitter.h — feature-24 批 10-A（P5-2）：CodeGen 子系统 CgStmtEmitter
//   语句发射（原 Stmt* 全部 + CodeGen.cpp future/frame/spawn 辅助 + rootHandleDeclText）
//   方法声明自 CodeGen.h 原 CodeGenerator 私有段逐条搬入（签名/static/const/注释不改）。
// ============================================================
#include "CgContext.h"
#include "CgGuards.h"
#include "CgTypes.h"
#include "CgModuleEnv.h"
#include "../AST/ASTNode.h"
#include "../AST/Expr.h"
#include "../AST/Stmt.h"
#include "../AST/Type.h"
#include "../AST/AstWalk.h"
#include "../Diag/DiagnosticEngine.h"
#include "../Metadata/AuraNames.h"
#include <cstdint>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {

class CgStmtEmitter {
public:
    explicit CgStmtEmitter(CgContext& c) : C(c) {}


    // P3b：识别 none() 调用（Optional 占位构造），联合赋值时特判为 NoneType 值
    [[nodiscard]] static bool isNoneCallExpr(const ASTNode& e);


    // --- 函数体 ---
    void genBlock(std::ostream& cpp, const BlockStmt& block, bool isCoroutine,
                  FunctionGenContext& c, bool opensScope = false);

    // feature-15 S7-B5（方案 E）：把「值持有型 GC 根变量」声明为**帧槽薄句柄**（新轨）
    //   或 `GcRootHandle`（旧轨）。返回**不含分号**的声明文本，调用方自行补 `;`
    //   （writeLine 与 match 分支的 binding 字符串拼接都能用）。
    //
    //   · 新轨形态：`aura_rt::FrameSlot<T> name(_rf_<id>, initExpr)`
    //     —— 构造把值拷进 `value_` 并登记 `&value_` 到当前函数帧；析构 `clear(idx)`。
    //   · 旧轨形态：`aura_rt::GcRootHandle<T> name(initExpr, GcRootScope::ThreadLocal)`
    //     —— **逐字保留**（G1 轨产物 byte-for-byte 保真）。
    //   · 两侧的**读取语法都是 `name.get()`** ⇒ 消费面零改动（这是方案 E 的全部意义）。
    //   · `C.fn.frameEmitted_` 为假（无帧上下文）⇒ 退回旧式 GcRootHandle 兜底。
    std::string rootHandleDeclText(const std::string& cppType,
                                   const std::string& name,
                                   const std::string& initExpr) const;


    // ============================================================
    // 语句输出
    // ============================================================

    void genStmt(std::ostream& cpp, const Stmt& stmt, bool isCoroutine, FunctionGenContext& c);

    void genLetStmt(std::ostream& cpp, const LetDecl& decl, FunctionGenContext& c);

    void genConstStmt(std::ostream& cpp, const ConstDecl& decl, FunctionGenContext& c);

    void genReturnStmt(std::ostream& cpp, const ReturnStmt& stmt, bool isCoroutine,
                       FunctionGenContext& c);

    void genThrowStmt(std::ostream& cpp, const ThrowStmt& stmt, FunctionGenContext& c);

    void genIfStmt(std::ostream& cpp, const IfStmt& stmt, bool isCoroutine, FunctionGenContext& c);

    void genWhileStmt(std::ostream& cpp, const WhileStmt& stmt, bool isCoroutine, FunctionGenContext& c);

    void genForStmt(std::ostream& cpp, const ForStmt& stmt, bool isCoroutine,
                    FunctionGenContext& c);

    void genLoopStmt(std::ostream& cpp, const LoopStmt& stmt, bool isCoroutine, FunctionGenContext& c);

    void genBreakStmt(std::ostream& cpp);

    void genContinueStmt(std::ostream& cpp);

    void genTryCatchStmt(std::ostream& cpp, const TryCatchStmt& stmt, bool isCoroutine, FunctionGenContext& c);

    void genSyncStmt(std::ostream& cpp, const SyncStmt& stmt, bool isCoroutine,
                     FunctionGenContext& c);

    void genSyncThreadStmt(std::ostream& cpp, const SyncStmt& stmt, FunctionGenContext& c);
  // sync thread 多线程
    void genSyncForStmt(std::ostream& cpp, const SyncForStmt& stmt, bool isCoroutine,
                        FunctionGenContext& c);


    void genSpawnStmt(std::ostream& cpp, const SpawnStmt& stmt, bool isCoroutine,
                      FunctionGenContext& c);

    void genSpawnAsThread(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c);
  // sync thread 内的 spawn
    void genSpawnCallAsCoro(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c);
   // 调用形态（协程版）：spawn func(args)
    void genSpawnCallAsThread(std::ostream& cpp, const SpawnStmt& stmt, FunctionGenContext& c);
 // 调用形态（线程版）：spawn func(args)
    // bug-73：调用形态 spawn 的目标是否为协程函数 / 协程方法 / 协程闭包（此时生成的
    // 调用返回 lazy aura_rt::task<T>，被 submit 的 std::function<void()> 擦除即静默丢失）
    // ——线程版据此在 worker 内用 aura_rt::run_to_completion 显式驱动至完成。
    [[nodiscard]] bool spawnCallTargetIsCoroutine(const ASTNode& callExpr) const;

    void genLockStmt(std::ostream& cpp, const LockStmt& stmt, bool isCoroutine,
                     FunctionGenContext& c);
  // lock (m) { }
    void genMatchStmt(std::ostream& cpp, const MatchStmt& stmt, bool isCoroutine, FunctionGenContext& c);

    void genExprStmt(std::ostream& cpp, const ExprStmt& stmt, bool isCoroutine, FunctionGenContext& c);


    // bug-72：跨线程（spawn / sync thread / sync for）捕获发射处的 GC 根捕获形态。
    // ThreadLocal 句柄副本「提交线程注册、worker 线程析构」→ 摘错 thread-local 根链表 →
    // 提交线程残留已析构节点 → 后续扫根 GC heap-use-after-free。修复：GC 根 / 视图根捕获
    // 改同名 init-capture 的 Global 根（注册/析构线程无关，先例 ExprClosure.cpp:788-801）；
    // 非 GC 根值捕获保持不变。
    //   crossThreadCaptureItem：capture 列表项文本（[..] 内使用）
    //   crossThreadGlobalArg  ：实参表达式文本（协程 lambda 形参非 capture 场景）
    [[nodiscard]] std::string crossThreadCaptureItem(const std::string& rawName) const;

    [[nodiscard]] std::string crossThreadGlobalArg(const std::string& rawName) const;


    // ============================================================
    // feature-15 S8（G4 跨线程，帧级 Global）：把「每变量一个 Global 句柄」降为
    // 「每 lambda 一帧 + 每变量一个帧槽」。
    //
    // 形态（S9-C7 起唯一路径）：
    //   捕获项/形参改**内部名**存**裸值**：  `_sp_cap_x = x.get()` / `auto _sp_cap_x`
    //   lambda 体首行帧槽化回**原名**：       `FrameSlot<decltype(_sp_cap_x)> x(_rf_N, _sp_cap_x);`
    // ⚠️ **绝不能** `add(&this->cap_x)`：捕获值在 lambda 对象 / GC 堆闭包里，地址会被
    //   compact 搬移。必须复制到 lambda 体**栈局部**后再登记（本 helper 生成的正是这条）。
    // ⚠️ 类型串用 `decltype(<捕获项>)`（体内可见）；**不能**用 `C.syms.gcRootTypes_` 的
    //   `decltype(<raw>)` —— `<raw>` 是外层变量，lambda 体内不可见 ⇒ 坏 C++。
    // ⚠️ 只在捕获源**确为 GC 根**时生效（R1 确认表见 scripts/f15_s9_s8_step1_survey.md）：
    //   · 自由变量：`C.syms.gcRootTypes_` 命中 ⇒ 外层 FrameSlot/GcRootHandle 持根；
    //   · receiver：`receiverSourceIsRooted()`（裸 `this` 上下文不帧槽化，保留 Global）；
    //   · viewRoot / 显式堆实参：**保留 Global**（复合偏移语义 / 无外层变量持有临时值）。
    // ============================================================
    [[nodiscard]] bool g4Enabled() const;
              // = C.fn.frameEmitted_（S9-C7：组位已删）
    [[nodiscard]] std::string crossThreadCapName(const std::string& name) const;

    // 该名为真 GC 根且 G4 开启 ⇒ 帧槽化（形参/捕获项改名 + 首行声明回原名）
    [[nodiscard]] bool g4SlotVar(const std::string& name) const;

    // body 首行声明块（对 names 中命中 C.syms.gcRootTypes_ 的变量逐个生成帧槽声明）
    [[nodiscard]] std::string crossThreadSlotDecls(const std::vector<std::string>& names) const;

    // receiver 捕获源是否有根（裸 this 的接口默认方法/视图上下文返回 false）
    [[nodiscard]] bool receiverSourceIsRooted(const FunctionGenContext& c) const;

    // `_sp_this` init-capture 项文本 / body 首行 `_sp_this_f` 声明（G4 新轨与旧轨二选一）
    [[nodiscard]] std::string spawnThisCaptureItem(const FunctionGenContext& c) const;

    [[nodiscard]] std::string spawnThisSlotDecl(const FunctionGenContext& c) const;

    // 体内 self 映射用的句柄名（G4 新轨 = 物化后的 `_sp_this_f`，旧轨沿用调用方给的值）
    [[nodiscard]] std::string spawnThisHandleName(const FunctionGenContext& c) const;


    // ---- 🔴 feature-18 P4a 批 2（A7，change.md §3.2 / §3.1.3）：函数/方法体入口帧注入 ----
    // 生成（逐字形态，见 change.md §3.1.4 的 N12 改正 + 命名空间订正）：
    //   `  aura_rt::FrameGuard _lsg_<defLine>(aura_rt::meta::symbolIndexAt(
    //        <moduleIdx>u, <seq>u), <defLine>u);`
    // RAII：构造 pushFrame、析构 popFrame（异常路径亦配平 —— runtime/logical_stack.h:78-85）。
    // ⚠️ `symbolIndexAt` 定义在 **aura_rt::meta**（runtime/meta.h:19/:99）⇒ 命名空间必须写全。
    // symKey = `MetaSymbolRec::name`（函数 = 裸名；方法 = `ReceiverType.method`）——
    //   必须与 A 遍收集钩子（CodeGen.cpp:737/:761）写入 `C.fn.frameSeqOf_` 的键**同源**。
    // 🔴 R5（简报 §2）：`C.fn.frameSeqOf_` 查不到键 ⇒ 记诊断错误（编译失败），**禁止静默跳过**。
    void emitEntryFrame(std::ostream& out, const std::string& symKey,
                        uint32_t defLine, const ASTNode& node);


    // ---- 🔵 feature-18 P4b-1 B5（change.md 裁定④/⑧、§3.1.2 缺口 C、§8.2 B0b）----
    //   **协程上下文 lambda 的匿名帧注入**（注入点 = 该可调用体的 `{` 之后）。
    //
    //   四处落点（本批实际实施）：
    //     ① `StmtSpawn.cpp` 块形态   `spawn { … }`
    //     ② `StmtSpawn.cpp` 调用形态 `spawn(callExpr)`
    //     ③ `StmtSync.cpp`  sync-for 的 addTask lambda
    //     ④ `ExprClosure{CallableObj,OldPath}.cpp` 闭包可调用体（`closureIsCoro` 门控）
    //
    //   编号（裁定⑧「两级帧区」）：匿名 lambda **不在符号收集面**（无 `seqInModule`）
    //     ⇒ 走**匿名帧区** `[kSymbolCount, kFrameCount)`：
    //     `aura_rt::FrameGuard _lsga_<line>_<seq>(aura_rt::meta::anonFrameIndexAt(
    //          <moduleIdx>u, <seq>u), <line>u);`
    //   ⚠️ **不是** `symbolIndexAt`（走它 ⇒ 命中平行区的别的符号 ⇒ 静默错 trace）。
    //   ⚠️ 变量名用 `_lsga_`（**不是** `_lsg_`）—— 与 P4a 的函数帧守卫**不同族**，
    //      且既有断言族按 `aura_rt::FrameGuard _lsg_` / `_lsg_` 前缀计数，互不干扰。
    //   🔴 **门控（R7 / change.md §0.2 判据②）**：`C.mod.metaCollector_` 为空（`NullMetadata`）
    //      ⇒ **零注入**（既不登记匿名帧、也不发守卫）—— 与 `emitEntryFrame` 同源。
    //   ⚠️ **命名差异（如实登记，见回报 §6）**：本函数**不自带**「查不到就报错」的硬闸门
    //      （P4a 的 `emitEntryFrame` 有）—— 匿名帧的编号由本函数**当场分配**
    //      （`collectAnonFrame` 的返回值），不存在「查不到」的形态 ⇒ 无对应断言。
    void emitAnonFrame(std::ostream& out, const std::string& kindName,
                       uint32_t defLine, const ASTNode& node);

    // bug-128（B3）：初始化器是否为「返回 CallableObj 值」的调用（具名函数 / 方法）。
    // 判定成立 ⇒ let/const 按 mapSemType(fst) 静态定型并根化，值调用走 `->invoke`。
    // 实现见 StmtLet.cpp（let / const 两处共用，禁止各写一份）。
    [[nodiscard]] bool isCallableObjReturningCall(const ASTNode& init) const;


    // feature-06（阶段 B）：本编译单元声明的具名函数 C++ 名集合（A 遍预收集）。
    // genCallExpr 区分「具名函数直呼」与「函数值变量调用（CallableObj invoke）」
    // ——直呼快路径零改动，函数值调用才生成 __invoke 接线（B3a）。

    // feature-06（阶段 B）：C++ 值为 CallableObj 指针的变量/形参名（safeName）。
    // 覆盖未根化形态（for-in 数组元素、auto 形参值等）——genCallExpr 据其生成
    // invoke 接线（值调用），区别于具名函数/旧路径 lambda 值的直呼。

    // feature-06（阶段 B）：具名函数 Aura 名 → funSignature 解析后的 C++ 返回类型
    //（含 auto——泛型闭包工厂）。genLetStmt 判定函数调用初始化器的值形态：
    // CallableObj<...>* = 值即 GC 堆 CallableObj（按类型根化）；auto = 模板 lambda
    //（旧路径值，保持 auto）。

    // bug-128（B3）：方法声明侧的 C++ 返回类型（键 = "ReceiverType.methodName"，
    // 与 methodParamCppTypes_ 同键；genMethodDecl 计算完 retType 后登记）。
    // 用途：`let f = h.make(1)` —— 方法调用返回 `aura_rt::CallableObj<...>*` 时，
    // genLetStmt 需要与「具名函数调用返回 CallableObj」同判定（否则按 auto 声明
    // ⇒ 调用点 `f()` 生成直呼 ⇒ g++ 'f' cannot be used as a function）。

    // feature-14 P2（§3.5 隐式 future）：future 表的登记/注销/解析入口，见 StmtGen.cpp。
    //（两表本身在 FunctionGenContext：ctx().futureVars / ctx().futureAliasOf）
    void registerFutureVar(const std::string& name, FunctionGenContext& c);

    void clearFutureVar(const std::string& name, FunctionGenContext& c);

    // 批 F（bug-203）：消费点注销「块尾驱动」登记（按源头名，所有 C.fn.futureBlockStack_ 帧）。
    void unregisterFutureForDrive(const std::string& name);

    // 沿别名链解析到「真正承载 task 的那个变量名」；不在 future 集内返回空串。
    std::string resolveFutureVar(const std::string& name, FunctionGenContext& c) const;

    // 本模块在 `orderedModules` 中的下标（单文件 = 0）；由 main 经 setThrowSiteModuleIdx 注入。
    // ⚠️ 见 CodeGen.h 的 setThrowSiteModuleIdx 注释：change.md 未给该值的载体，本批补 setter。
    // 进入本 sync 块前的外层后缀（块尾重抛后恢复，供嵌套块尾驱动正确寻址）。
    // 登记本块声明过的 future（供块尾驱动；与 registerFutureVar 并行调用）。
    void registerFutureForDrive(const std::string& name);

    // 块尾：生成本帧收集到的 future 的驱动语句（含 (乙1) try/catch 包裹）。
    void genFutureDrive(std::ostream& cpp, const FutureBlockFrame& frame);

    // sync 块首：生成本块的 (乙1) 异常收集变量（GC 根化形态，见 change.md §3.5）。
    // 返回本块的后缀（空串 = 本块无 future 驱动，无需收集/重抛）。
    // ⚠️ 延迟生成：先占后缀，块尾若真有驱动才补声明 → 「无 future 的 sync 块
    //    不产生空声明」（change.md §3.5「只在有 future 驱动时才生成」）。
    std::string genU5ErrDecls(std::ostream& cpp);

    // 块首写出收集器声明（`_ctx`/`_sync` 之后）——嵌套块尾驱动与块尾重抛都引用它们。
    // feature-15 S9-C5：`explicitFrameId` 是**唯一**的帧选择开关（原 bool 已收掉）：
    //   · `>= 0` ⇒ 用调用方指定的帧（**跨流**场景：`sync for` 的帧声明写 forBuf 后落盘，
    //     本声明写 cpp 先落盘，故调用方须在 `FrameIdGuard` 之前快照外层帧 id）；
    //   · `-1`  ⇒ 自动：有帧上下文（`C.fn.frameEmitted_` 且 G5 开启）就用 `C.fn.currentFrameId_`，
    //     否则退回旧轨（5 个 GcRootHandle）。普通 `sync { }` 走这条默认路。
    void emitU5ErrDecls(std::ostream& cpp, const std::string& sfx,
                        int32_t explicitFrameId = -1);

    // 并在 sync 块尾、wait_all + 全部驱动之后生成重抛。
    void genU5ErrRethrow(std::ostream& cpp, const std::string& suffix);

    // 生成一个 sync 块的「块体」到临时流，返回产物。用于两段式：
    //   先跑一遍拿「本块是否真有驱动」，再决定块首是否写收集器声明。
    std::string genSyncBodyBuffered(const BlockStmt& body, bool isCoroutine, bool& hasDrive, FunctionGenContext& c);


    // #46：当前生成的 C++ 函数/闭包/spawn lambda 作用域是否有名为 io 的变量
    //（io 形参由 CodeGen 按形参名生成，函数/方法入口置位、退出复位；闭包体/spawn
    //  lambda 体按捕获/追加结果 save/restore）。供 spawn 需要 io 时兜底干净报错。

    // feature-15 S3a-6：当前函数的模板参数列表已收编进 ctx().tParams
    //   （用于调用泛型构造函数时传递类型参数；入口在 DeclFun 的 fun/method/ctor 三处写入）。
    // feature-24 批 5：函数级 io 同步（`#Io{ sync = true }` → CallableFact::ioSync）。
    //   generate 入口置 false；genFunDecl/genMethodDecl 按声明 fact RAII 设置/恢复；
    //   spawn/sync thread 临时置 true 的既有语义不变。不再来自 CodeGenConfig。

    // ---- feature-15 S6：帧级根表（逐字段拷贝自 CodeGenConfig，同 C.mod.ioSync_ 模式）----
    // feature-15 S9-C7：组位掩码与逐组判定函数都已删除（旧轨没有了，只剩一条路）。
    //   `C.mod.frameRoots_` 保留：恒 true，仍参与 emitRootFrame 的门控读值。

    // 帧声明发射（S9-C7 起无条件发射；`C.mod.frameRoots_` 恒 true 仅留作骨架读值）。
    void emitRootFrame(std::ostream& out);
private:
    CgContext& C;
};

} // namespace Aura

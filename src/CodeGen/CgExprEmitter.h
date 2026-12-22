#pragma once
// ============================================================
// CgExprEmitter.h — feature-24 批 10-A（P5-2）：CodeGen 子系统 CgExprEmitter
//   表达式发射（原 Expr* 全部 + closureBodyIsCoro + iifeScopeGuardStmt）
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

class CgExprEmitter {
public:
    explicit CgExprEmitter(CgContext& c) : C(c) {}
    // feature-24 批 10-A：公开 API（原 CodeGenerator::closureBodyIsCoro；CodeGenerator 转发到此）
    [[nodiscard]] bool closureBodyIsCoro(const BlockStmt& body) const;


    // feature-15 S3a-1：闭包体返回上下文（由父帧快照 + 闭包自身返回类型推出）。
    // ⚠️ 非 const（内部调 optionalElemOf，其非 const）
    // ⚠️ parent 必须是**覆盖前**的快照（coroTaskRetCpp 的 B3 语义依赖它）
    [[nodiscard]] ReturnGenCtx makeClosureReturnCtx(const FunExpr& e,
                                                    const std::string& retCppType,
                                                    bool closureIsCoro,
                                                    const ReturnGenCtx& parent);


    // M3：调用点补默认参数闭包物化——从「函数形参类型表达式 + 调用点实参 SemType」
    // 推导函数模板泛型绑定（泛型名 → 具体 C++ 类型），供 genFunExpr 生成普通 lambda。
    // 如 useT(inc:<T>, v:T) 调用 useT(5,10) → T → "int32_t"。ctx().tParams 中的外层
    // 模板参数名不物化（由外层提供，闭包直接引用即可）。
    void collectDefaultArgGenericMap(
        const std::string& calleeName,
        const std::vector<std::unique_ptr<ASTNode>>& args,
        std::map<std::string, std::string>& out, FunctionGenContext& c);

    void collectMaterializedFromType(
        const TypeExpr& formal, const SemType& arg,
        std::map<std::string, std::string>& out, FunctionGenContext& c);

    // bug-06：跨模块默认参数闭包物化——与 collectMaterializedFromType 对称，但输入为
    // 形参 SemType（跨模块函数只有 SymParam.type（SemType），无 TypeExpr 可用）。
    // 从「形参 SemType + 调用点实参 SemType」递归推导泛型绑定（泛型名 → 具体 C++ 类型）。
    void collectMaterializedFromSemType(
        const SemType& formal, const SemType& arg,
        std::map<std::string, std::string>& out, FunctionGenContext& c);

    // bug-06：跨模块版本 collectDefaultArgGenericMap——从形参 SemType 数组 + 调用点实参
    // 推导默认参数闭包的泛型物化映射（collectMaterializedFromSemType 逐对调用）。
    void collectDefaultArgGenericMapFromSemTypes(
        const std::vector<const SemType*>& paramSemTypes,
        const std::vector<std::unique_ptr<ASTNode>>& args,
        std::map<std::string, std::string>& out, FunctionGenContext& c);


    // ============================================================
    // feature-21 P8（2.8 A2）：Any 的装箱面
    // ============================================================
    // SemType → Aura 类型名（typeInfoOf 的键；与 kContainerTypeTable 的去重键同源）
    //   递归规则：标量裸名 / record·enum 的 Aura 名 / Array<T> / Optional<T> / union 的 toString()。
    //   ⚠️ 泛型实例（RecordSemType 的 canonicalName 是 C++ 名 "Pair<int32_t, GcString*>"）
    //   必须还原成 Aura 名 "Pair<int, string>"：T15b 的断言与 kContainerTypeTable 的 name 同源。
    static std::string anyTypeNameOf(const SemType& t);

    // 把 <exprValue> 装箱成 Any（按 inner 的 C++ 类别选 Kind）；**首行登记装箱点**（P0-8）
    std::string genAnyBoxing(const SemType& inner, const std::string& exprValue,
                             FunctionGenContext& c);


    // ============================================================
    // feature-21 P8 阶段 2 补批（s2-fix1，change.md §2.8「调用点」①的执行版）
    // ============================================================
    // 实参位装箱（标量 Any 形参）：paramCpp == "aura_rt::reflect::Any" 时按实参静态类型
    // 选通道；返回 "" = 本形参不是标量 Any / 实参类型缺失 / 已是运行期 Any 值（透传）。
    //   · AnySemType 且 inner 空（动态 Any 值）⇒ ""（原样透传，防双层装箱）
    //   · AnySemType 且 inner 非空（A1 已在声明点替换成具体 C++ 类型）⇒ genAnyBoxing(*inner)
    //   · 其余非空类型（int/float/bool/string/record/enum/列表/Variant…）⇒ genAnyBoxing(*argTy)
    // ⚠️ 必须复用 genAnyBoxing（P0-8 唯一登记点 + typeInfoOf 正确通道），不得另写装箱。
    std::string genAnyParamBoxing(const std::string& paramCpp, const ASTNode& arg,
                                  const std::string& argCpp, FunctionGenContext& c);

    // 实参位装箱（`[Any]` 形参）：paramCpp == "aura_rt::Array<aura_rt::reflect::Any>*"
    // 时把列表**字面量**逐元素装箱成 Array<Any>（A3 的元素联合推断只给出元素的具体类型，
    // 由本函数补元素位装箱）。返回 "" = 空列表/元素类型缺失（调用方保留 genListExpr 产物）。
    std::string genAnyElemListExpr(const ListExpr& e, bool isCoroutine, FunctionGenContext& c);

    // bug-181（G(b)，业主已定）：`[Any]` 形参收**非 Any 元素**的列表**值**（`first(a)`，
    //   `a: [int]` ⇒ C++ `Array<int32_t>*`）时做**容器级逐元素装箱**：新建
    //   `Array<Any>::make(n)`，逐元素经 genAnyBoxing（唯一装箱通道）后 append，再整体传入。
    //   srcElem = 实参列表的元素 SemType（已剥 Any 壳；nullptr 表示元素不可知）。
    //   返回 "" = 无法静态判定（防御，调用方回退原逻辑）。
    //   ⚠️ 与 genAnyElemListExpr 的分工：那个管**字面量**实参（元素数是编译期常量），
    //      本函数管**任意列表值**实参（元素数运行期才知道 ⇒ 必须 for 循环）。
    std::string genAnyListConvertExpr(const SemType* srcElem,
                                      const std::string& srcExpr,
                                      FunctionGenContext& c);

    // 类型是否含 AnySemType（递归；StmtLet/DeclFun/StmtControl 的「真出现 Any」判定）
    static bool containsAnySemType(const SemType* t);

    // bug-06：mapSemType 的「保留裸泛型名」变体——未解析的 GenericSemType 输出其泛型名
    // （gs->name，如 "T"）而非 "auto"，用于跨模块函数形参 FuncSemType 在泛型作用域内
    // 调用时的「保持含 T 原串」回退包装（std::function<T(T)>，与 mapGenericRef 返回模板
    // 参数名行为统一；T 由外层模板参数提供）。
    [[nodiscard]] std::string mapSemTypeKeepGeneric(const SemType& semType);


    // 判断 SemType 是否对应 GC 堆对象指针（用于 GcRootHandle 包装决策）
    [[nodiscard]] bool isHeapSemType(const SemType* type,
                                     const std::vector<std::string>* tParams = nullptr) const;


    // ============================================================
    // feature-20 批 8（bug-108）：SemType 是否为 **enum（值语义壳）**。
    //
    // 🔴 判据同源（**不得**在别处另造第三套判据——本 feature 已因判据分叉吃过两次亏：
    //    方法物化 thunk（批 3 报红 B3-2）、类型映射面（TypeMap 的 enum 防御分支））：
    //      · 与批 3 落地的值语义链同一 hop —— `C.types.enumTypes_` 装填的对象就是本函数认的
    //        `EnumSemType*`（CodeGen.cpp 第一遍 `C.types.enumTypes_[t->name] = enumTypeOf(*t)`）；
    //      · 语义结论与 `isHeapSemType`（ExprGen.cpp）的 **显式 enum 分支**（`EnumSemType ⇒
    //        return false`，即"非堆/值类型"）逐字一致；
    //      · 词法与既有 8 处 `dynamic_cast<const EnumSemType*>` **完全同款**（enumTypeOf /
    //        enumReceiverOf / StmtMatch / StmtLet / CoroDecide / DeclTParams /
    //        registerImportedEnumAnnotation / mapSemType 防御分支）—— 本函数只是给这条
    //        既有判据起一个名字，**零新增语义**。
    //
    // ⚠️ 窄守卫（**只认 enum**）：与 DeclFun.cpp（值接收者）/ DeclGen.cpp / CodeGen.cpp
    //    （方法物化 thunk 跳过）三处的既有纪律一致 ——「**不得**放宽成 `isValueType`」
    //    （`isValueType` 对函数名/其它非堆登记项也返回 true，是歧义判据）。
    //    `isHeapSemType` **不能**直接拿来当本判据：它对 Iterator 值视图返回 false（值视图
    //    非堆）——若据此把 Iterator 也归入"值语义标量"，erased 边界会产出坏 C++。
    // ============================================================
    [[nodiscard]] static bool isEnumValueSemType(const SemType* type);


    // P1：视图类型判定（值视图 { 函数指针, self }，非 GC 堆对象）
    //   - 内置 Iterator<T>（GenericSemType "Iterator"）
    //   - 接口视图（InterfaceSemType：Stringer/Comparable/用户接口）
    // 视图不能被 GcRootHandle<View> 包裹（视图非指针，模板参数不成立）
    [[nodiscard]] static bool isIfaceView(const SemType* t) ;


    // feature-12 批次 3（5.1）：当前 receiver 映射是否产出【视图值】（接口默认方法
    // 的栈上视图副本，成员访问用 `.`）而非 GC 指针（record 方法，用 `->`）。
    // 与 genIdentifier 的 receiver 分支同源：闭包句柄形态恒为指针。
    [[nodiscard]] bool receiverMapsToViewValue(const FunctionGenContext& c) const;

    // 联合变体堆封装判定：堆类型 或 视图类型
    // （视图含 self GC 指针，放 std::variant 内部 GC 不可见 → 必须 aura_rt::Variant<T...>* 封装，
    //   descForI 按 self 子偏移扫描；与 isHeapSemType 的"传参包装"语义不同，勿混用）
    [[nodiscard]] bool isUnionHeapVariant(const SemType* t,
                                          const std::vector<std::string>* tParams = nullptr) const;


    // bug-141 遗留（Scheme B 批 1）：纯值变体 union 的**可内联性**判据（实现：ExprGen.cpp）。
    //   ① `isPureValueUnionType` —— bug-141 gate 原判定的**唯一抽取**：`UnionSemType` 且所有
    //      变体都 `!isUnionHeapVariant`；语义类型缺失时用 `mapSemType` 的
    //      `aura_rt::ValueVariant<` 前缀兜底（与 mapSemType 的值/堆 union 分流同源）。
    //   ② `isErasedInlineU` —— ① 且每个变体都是已知 ≤8 字节值类型（Prim / Enum / None）
    //      ⇒ `ValueVariant` 必然 ≤16B ⇒ 能放进 `CallArg` 的 16 字节内联槽。
    //   ⚠️ `CodeGen.cpp` 的 thunk gate（发不发 thunk）与 `ExprClosureArgs.cpp` 的装/拆箱
    //   helper（生成哪种 CallArg 槽）**必须**共用这两个判据 —— 两边口径一旦分叉，
    //   就会一边发 thunk、一边按 Ptr 槽打包（kind 校验必报运行时错 / 生成坏 C++）。
    [[nodiscard]] bool isPureValueUnionType(const SemType* t);

    [[nodiscard]] bool isErasedInlineU(const SemType* t);


    // bug-14/29/30/55：未绑定泛型判定——GenericSemType 且 resolvedName 空（未实例化
    // 模板参数，如泛型方法/函数体内的 T），且非内置 Iterator 视图。此类类型实例化前
    // 无法静态判断是否为 GC 指针（T 可实例化为 int 等值类型或 record/GcString*/
    // Optional*/Variant* 等 GcObject 子类）→ 需 if constexpr 延迟判定（方案 A，
    // 仿 runtime\gc\gc.h:720-725 gc_write_barrier_generic 与 ExprAccess.cpp:289-299）。
    [[nodiscard]] static bool isUnboundGenericSemType(const SemType* type);

    // 需延迟判定的值：按堆判定 true 但类型为未绑定泛型（组合 = isHeapSemType &&
    // !isIfaceView && isUnboundGenericSemType）→ 生成 if constexpr 延迟包装。
    [[nodiscard]] bool isDeferredGcRoot(const SemType* t,
                                        const std::vector<std::string>* tParams = nullptr) const;

    // #55/#29：递归判定列表元素链是否含未绑定泛型（如 [T]、[[T]]）——元素类型实例化前
    // 无法静态确定（T 可为值/堆），声明类型与列表元素类型均需 C++ 编译期决定。
    [[nodiscard]] static bool listContainsUnboundGeneric(const ListSemType* ls);

    static bool semTypeIsConcrete(const SemType* t);

    static std::unique_ptr<InterfaceSemType> makeIfaceViewMarker(const std::string& ifaceName);


    // bug-22/bug-11：判定 channel 接收者/迭代对象是否为 sync.Channel（同步 ThreadChannel，
    // 阻塞调用非协程 awaitable）。主判定查 inferredType 为 GenericSemType{name=="sync.Channel"}
    // （Sema 填充，不受 IterVarGuard 屏蔽，覆盖 spawn 参数/字段/函数参数形态）；兜底：仅当
    // inferredType 缺失时按变量名查 C.syms.gcRootTypes_ C++ 类型含 "ThreadChannel"（兼容旧形态）。
    // 主判定优先、兜底让位——避免反向误判（嵌套 spawn + 混 channel 类型 + 同名时，协程
    // channel 同名参数被 C.syms.gcRootTypes_ 误判为 sync.Channel → send 裸调用丢弃 recv_awaiter
    // 静默不发送）。ExprMethodCall.cpp 与 StmtControl.cpp 共用，防判定第三次漂移。
    [[nodiscard]] bool isSyncChannelType(const SemType* inferredType,
                                         const std::string& varName) const;

    // receiver 是否为 enum（形态 1/2 均是值对象）⇒ 硬约束 (c) 的 access 窄守卫判据。
    //  真源 = Sema 推断的 `e.object->inferredType`（EnumSemType），**不是名字集合**（E-1）。
    [[nodiscard]] const EnumSemType* enumReceiverOf(const MethodCallExpr& e) const;

    // feature-21 P8 阶段 3（3.7/3.8）：接收者是否**值语义**（C++ 侧用 `.` 而非 `->`）。
    //   判据单一来源：AnySemType / EnumSemType / 非 string 的 Prim / 内置非堆 GenericSemType
    //   （registry `isHeap=false` 且 cppType 不以 `*` 结尾，如 Type/Field/Method/Entry/
    //    VariantSpec/Config/Path）。**只**判「值」——record/列表/Optional/string/接口视图
    //   一律 false（保持既有 `->` 分支零回归）。
    //   ⚠️ 由 `isValueSemReceiver`（ExprMethodCall.cpp 原 file-static）提升为成员：StmtControl
    //      的 for-in 元素登记需要同一判据（禁止第二份复刻 ⇒ 两处必然分叉）。
    [[nodiscard]] static bool isValueSemType(const SemType* t);

    // feature-15 S7-B0：IIFE 清理守卫语句。IIFE 的 lambda 体是独立 C++ 作用域，但**不经
    //   `genBlock`** ⇒ 没有 `RootFrame::Scope`。块内 `_rf_.add(...)` 的槽在 IIFE 返回后仍留在
    //   外层帧 ⇒ 表达式在循环里每次求值都累积槽 + 保留死对象（隐蔽资源泄漏）。
    //   返回空串 = 不注入（旧轨 / 未选 G2 / 本帧未发 `_rf_<id>`）⇒ 旧产物逐字不变。
    //   帧归属：一律挂 `C.fn.currentFrameId_` —— IIFE 在闭包/spawn 体内时该值已被 `FrameIdGuard`
    //   切到它自己的帧，在外层函数体内时就是外层帧（两种情形都正确，无需额外判断）。
    std::string iifeScopeGuardStmt(const std::string& indent);


    // ============================================================
    // 表达式输出
    // ============================================================

    [[nodiscard]] std::string genExpr(const ASTNode& expr, bool isCoroutine,
                                      FunctionGenContext& c,
                                      ClosureProps* outClosure = nullptr);

    [[nodiscard]] static std::string genIntLiteral(const IntLiteral& e);

    [[nodiscard]] static std::string genFloatLiteral(const FloatLiteral& e);

    [[nodiscard]] static std::string genStringLiteral(const StringLiteral& e);

    [[nodiscard]] static std::string genBoolLiteral(const BoolLiteral& e);

    [[nodiscard]] static std::string genNoneLiteral();

    [[nodiscard]] std::string genIdentifier(const Identifier& e, FunctionGenContext& c);

    // #56 缺口 3：spawn/sync 手拼 lambda 与语言闭包的 receiver init-capture 源表达式。
    // 上下文分支（按 receiver 句柄可见性）：
    //   - 闭包体/spawn 体内（C.syms.currentClosureThisHandle_ 非空，裸 this 不可见）→ 外层句柄
    //     ".get()"（如 _this_root.get() / 外层 _sp_this_f.get()）
    //   - 方法体直引（ctx().methodThisHandle 非空，裸 this 可能已因方法体内 GC 悬垂）
    //     → 方法入口句柄 "_this.get()"（GC 更新后的最新地址）
    //   - 无句柄上下文（接口默认方法/普通函数等）→ "this"
    [[nodiscard]] std::string receiverThisSourceExpr(const FunctionGenContext& c) const;

    [[nodiscard]] std::string genListExpr(const ListExpr& e, bool isCoroutine,
                                         FunctionGenContext& c);

    [[nodiscard]] std::string genRecordExpr(const RecordExpr& e, bool isCoroutine, FunctionGenContext& c);

    [[nodiscard]] std::string genBinaryExpr(const BinaryExpr& e, bool isCoroutine,
                                            FunctionGenContext& c);

    [[nodiscard]] std::string genUnaryExpr(const UnaryExpr& e, bool isCoroutine, FunctionGenContext& c);

    [[nodiscard]] std::string genCallExpr(const CallExpr& e, bool isCoroutine,
                                          FunctionGenContext& c);

    [[nodiscard]] std::string genMethodCall(const MethodCallExpr& e, bool isCoroutine,
                                            FunctionGenContext& c);

    // FC4-5（G1/N-06）：where-bound 泛型方法调用的统一派发入口（消费 see also
    // CgDeclEmitter::ifaceMethodHasAdapterImpl / adapterRefTraitName 与
    // C.env->ifaceIdentityKey）。返回空串 = 不命中（走既有成员调用/降级路径）。
    //   · 内置 Comparable 的 cmp(x)：与 FC4-3 ExprBinary 泛型 T 比较同源（算术/string →
    //     compare_any；record 指针 → ComparableAdapterRef<T>::cmpImpl；未发射 trait → compare_any）；
    //   · 其它接口方法（用户泛型接口 Cmp<int> / 跨模块 w.Named / Stringer 等）：
    //     `<Trait><T>::methodImpl(obj, args...)`。
    [[nodiscard]] std::string genWhereBoundCall(const MethodCallExpr& e, bool isCoroutine,
                                                FunctionGenContext& c);

    // P4：联合接收者动态分派——生成运行时类型判定（单变体检查直调 / 多变体 switch），
    // 激活变体不支持该调用时抛 TypeError（make_type_error）
    [[nodiscard]] std::string genUnionDispatch(const MethodCallExpr& e,
                                               const UnionSemType& u,
                                               bool isCoroutine, FunctionGenContext& c);

    // P4：联合索引分派（v[i] 在变体集合上按 index_ 分派）
    [[nodiscard]] std::string genUnionIndexDispatch(const IndexExpr& e,
                                                    const UnionSemType& u,
                                                    bool isCoroutine, FunctionGenContext& c);


    // G1：Optional/Union 形参实参装箱（genCallExpr / genMethodCall 共用）。paramCpp 为
    // 形参 C++ 类型名（mapType 产物）：aura_rt::Optional<X>* → genOptionalTargetInit；
    // aura_rt::Variant<...>* → genUnionBoxingImpl；其余返回空串（不装箱）。
    [[nodiscard]] std::string genParamBoxing(const std::string& paramCpp,
                                             const ASTNode& arg,
                                             bool isCoroutine,
                                             FunctionGenContext& c);


    // bug-18：泛型 ctor 形参 C++ 类型名的调用点实例化——形参含 receiver 泛型形参名
    // （如 Optional<T> 的 paramCpp "aura_rt::Optional<T>*"）时，调用点（非模板作用域）
    // 裸 T 未定义，装箱会生成 make_optional<T> 坏 C++。用调用点已知的 receiver 具体
    // 类型实参替换（优先 N2 显式/标注 targValues 位置对应 ctor 模板参数，其次调用点
    // 推断返回类型 canonicalName 提取），使生成 make_optional<int32_t>(9) 后 CTAD 自动
    // 推导 Box_ctor<int32_t>。具体类型形参（无裸泛型名）原样返回。
    [[nodiscard]] std::string instantiateCtorParamCpp(
        const std::string& recvType,
        const std::string& paramCpp,
        const std::vector<std::string>& targValues,
        const SemType* ctorReturnTy);


    // bug-05：泛型 record 方法形参 C++ 类型名的调用点实例化（仿 instantiateCtorParamCpp
    // 先例，机制共享）。方法形参含 receiver 泛型形参名（如 Optional<T> 的 paramCpp
    // "aura_rt::Optional<T>*"）时，调用点（非模板作用域）裸 T 未定义，装箱会生成
    // make_optional<T> 坏 C++。具体值源 = receiver 实例化 canonicalName（recvTypeKey，
    // 如 "Box<int32_t>"）中提取的 <...> 实参（splitCppTemplateArgs），按位置匹配
    // C.types.typeAliasTemplateParams_[recvDeclName] 的 receiver 泛型形参名（Box<T> → T→int32_t、
    // Pair<A,B> → A→a,B→b），逐形参裸词替换（replaceBareToken，防嵌套泛型子串误替换）。
    // 形参不含任何 receiver 泛型名（如 Optional<Point>）或无法确定实参 → 原样返回。
    [[nodiscard]] std::string instantiateMethodParamCpp(
        const std::string& recvDeclName,
        const std::string& paramCpp,
        const std::string& recvTypeKey);


    // 为 GC 堆类型参数生成 IIFE + GcRootHandle 包装
    // args: (expr_string, inferredType) 对；callExpr: 包装后的调用表达式
    [[nodiscard]] std::string genGcRootedArgs(
        const std::vector<std::pair<std::string, const SemType*>>& args,
        const std::string& callExpr, bool isCoroutine, FunctionGenContext& c);


    // feature-21 Phase 7（S2b）：操作数是否为「本模板内未绑定的泛型参数」。
    // 原为 ExprBinary.cpp `+` 分支的局部 lambda（:132-139），提为成员供 genMethodCall 共用。
    bool isUnboundGenericInScope(const SemType* type, FunctionGenContext& c) const;

    [[nodiscard]] std::string genMemberAccess(const MemberAccessExpr& e, FunctionGenContext& c);

    [[nodiscard]] std::string genIndexExpr(const IndexExpr& e, bool isCoroutine, FunctionGenContext& c);

    [[nodiscard]] std::string genAssignExpr(const AssignExpr& e, bool isCoroutine, FunctionGenContext& c);

    [[nodiscard]] std::string genErrorPropagation(const ErrorPropagationExpr& e, bool isCoroutine, FunctionGenContext& c);

    [[nodiscard]] std::string genPipeExpr(const PipeExpr& e, bool isCoroutine);

    [[nodiscard]] std::string genConditionalExpr(const ConditionalExpr& e, bool isCoroutine,
                                                 FunctionGenContext& c);


    // --- 闭包 ---
    [[nodiscard]] ClosureExprResult genFunExpr(const FunExpr& e, bool isCoroutine,
                                               FunctionGenContext& c);

    // feature-24 批 9（S1）：ClosureGenSpec 已迁入 CgTypes.h（调用方经本头可见）。

    // feature-06（阶段 B）：非泛型非协程闭包（普通/GC 根/receiver 捕获；feature-07
    // Step 1 起含递归自引用捕获）的 CallableObj 派生生成路径（genFunExpr 内分流，
    // 旧 lambda 路径完整保留至 Step 5）
    [[nodiscard]] ClosureExprResult genFunExprCallableObj(const ClosureGenSpec& spec,
                                                         FunctionGenContext& c);


    // feature-12 批次 3 · 5.2（Q3 单点判据合并，2026-09-16）
    // **闭包是否属 F 域（genGcUClosure）**——原本分流判据（ExprClosure.cpp 的
    // isGenericDomain）与 genGcUClosure 入口守卫（ExprClosureOldPath.cpp:450）是同一套
    // 判据的【两处拷贝】，改动需双改（实测漏改一处，被守卫拦下）。
    // 现合并为单点，两处共调本函数。
    //
    // F 域判据：
    //   ① 闭包自身泛型非空（gen.genericParams / gen.returnOnlyGenerics）；或
    //   ② 【形参含未绑定泛型】（方案 D 扩展，2026-09-16）：callableParamIndices 中
    //      任一形参自身含未绑定泛型 → 该签名无法由 CallableObj 静态承载，须走 F
    //      （F 用成员函数模板表达，配合「借用参数」处理外层模板参数，见 genGcUClosure）。
    [[nodiscard]] bool isFClosureDomain(const ClosureGenericInfo& gen,
                                        const FuncSemType* inferFst,
                                        const std::vector<std::string>* tParams = nullptr) const;


    // 「=== 4. 生成 C++ 宿主对象」段——feature-12 批次 1：模板 lambda → 具名旧模板 struct。
    // 语义不变（多态值保留）：类模板参数 = 捕获槽类型（恒具体），闭包自身泛型由
    // genericParams 驱动的成员函数模板 operator() 承载。
    // 输入为前几段算出的捕获/泛型/mutable（calledCaptures）等结果；closureIsCoro 为
    // 上方 closureBodyIsCoro 判定的协程形态。返回值即 genFunExpr 的后半输出。
    [[nodiscard]] ClosureExprResult genGcUClosure(const FunExpr& e,
                                                 const ClosureCaptureInfo& cap,
                                                 const ClosureGenericInfo& gen,
                                                 bool needsMutable,
                                                 const std::set<std::string>& calledCaptures,
                                                 bool closureIsCoro,
                                                 FunctionGenContext& c);

    // feature-12 批次 3 · 5.2 收口（2026-09-16）：旧路径 `genOldPathLambda` 已**正式删除**
    // （415 行）。三类排除形态（接口 receiver / callableParamIndices /
    // funcTypeHasOwnUnboundGeneric）经批次 2/3 逐域迁出，最后一个形态由方案 D
    // 「借用参数」迁入 F。删除验证：全量回归零触发 + 产物逐字比对 94/94 一致。
    // feature-06：识别 FuncSemType 是否含"非外层模板提供的未绑定泛型"（闭包自身
    // 泛型形态——旧 lambda 路径值，非 GC 堆 CallableObj）。供 isHeapSemType /
    // useCallableObj 分流判定共用（与 semTypeIsConcrete 互补：本函数只判"残留
    // 自身泛型"，不递归容器）。true = 值非堆。
    // tParams = 当前外层函数的模板参数集；nullptr 表示「调用方没有函数上下文」
    //（如 TypeMap 的纯类型映射），此时不做外层绑定剔除。
    [[nodiscard]] bool funcTypeHasOwnUnboundGeneric(const FuncSemType* f,
                                                    const std::vector<std::string>* tParams = nullptr) const;


    // 收集 BinaryExpr(+, left, right) 的所有 string 操作数，链长 ≥ 3 时用于 concat_multi
    [[nodiscard]] std::vector<std::string> collectStringChain(const BinaryExpr& e,
                                                              bool isCoroutine, FunctionGenContext& c);


    // 判定生成的 C++ 表达式是否为 GcString* 类型（用于 concat_multi 的 GcString::from 转换）
    [[nodiscard]] bool isStringExprInChain(const std::string& s) const;


    // 写屏障辅助：检测赋值目标是否为 GC 对象字段（obj.get()->field 或 this->field）
    [[nodiscard]] bool isGcFieldAssignment(const std::string& target) const;



    // 当前正在输出的两个流（generate 调用期间有效）

    // 已注册的类型名 → 是否为堆对象

    // ---- feature-21 P8（B1）：record 声明体 / 字段投影（Aura 类型名 → AST/字段）----
    //   用途：generate() 末尾的类型收集循环只有名字（C.types.registeredTypes_ 键），需要声明体才能
    //   收集 fields（name/typeName/isGcPointer）。在 genRecordStruct 内登记。
    //   AST 常驻、只读 ⇒ 指针稳定。

    // ============================================================
    // feature-20（enum）批 3（change.md §4.4-⑨⑩⑪）
    // ============================================================
    // enum 类型的 SemType 真源（name → EnumSemType）：由第一遍从 **Sema 结果** 装填，
    //   必须在 `genMethodDecl` / `emitPendingMethodDecls` / `genEnumDecl` 之前装满
    //   （§4.8 Step 0 准入 gate）。用途：
    //     (a) `genEnumDecl` 取 variant 表 / 底层宽度（形态 1 的 intValue、形态 2 的关联值）；
    //     (b) **值接收者判定**：`DeclFun::genMethodDecl` 与 `emitPendingMethodDecls`
    //         用它认出「该方法的接收者是 enum 壳」⇒ 跳过 `_this` GC 句柄 +
    //         `self` 入口按值拷贝 + 追加 ` const`（§4.4-⑪ 改动 4 的三项落点）。
    //   🔴 这是 **SemType 真源**，不是纯名字集合：它不能用来判定 `EnumName.VariantName`
    //      访问（那由 AST 标记 `enumVariantAccess` 承担，E-1），且其键来自 Sema，
    //      与「用户变量/影子变量」不会混淆。
    //   🔴 值接收者判定**不得**放宽成 `isValueType(decl.receiverType)`：那个 API 对
    //      「接口默认方法 receiver（值视图，靠 `_self_root` 句柄）」等值视图接收者也返回 true
    //      ⇒ 会连带改掉既有语义。窄守卫 = **enum 专用**（本映射）。
    //   ⚠️ 批 3 实施口径：`TypeDecl::inferredType` 由 **Sema 回填**（declareEnumDecl）⇒
    //      本映射装填的真源 = 同一 `EnumSemType` 对象（等价于 `Symbol::type`）；
    //      CodeGen 侧无 `SemAnalyzer` / `symtab` 通路（`generate()` 形参被 feature-18 锁定）。
    // 🔴 R-1：**已声明的 enum 名**（AST 侧真源；第一遍扫 `TypeDecl` 的 `EnumTypeExpr` 收集）。
    //   **唯一用途** = `genMethodDecl` 的生成期硬失败判据（「已声明的 enum 却查不到 `C.types.enumTypes_`」
    //   ⇒ 装填时序错 ⇒ error）。它**不参与任何生成决策**，与 E-1 删除的 `enumTypeNames_`
    //   （表达式级变体访问判定）用途正交：本条只看**声明级类型名**。

    // 当前作用域内值类型变量名（用于决定 . vs -> 访问）
    // feature-21 P8 阶段 3：for-in 的**值语义元素**变量名（块作用域，StmtControl 数组遍历
    //   分支登记/恢复）。用途 = genMethodCall 的「接收者不包 GC 根」判定（for 变量在 AST 上
    //   没有 inferredType ⇒ 不能靠 SemType 判）。与 C.types.valueTypeVarNames_ 分开：后者被既有
    //   句柄视图（Type 等）共用，混用会改阶段 2 锁定的产物（T27 的 `.get().name()`）。

    // 已声明的接口名（用于方法签名映射）

    // === 接口适配器（Interface 改造）===
    // feature-24 批 6（D2）：旧 `interfaceImplementations_` / `recordMethods_` /
    //   `recordMethodIface_` / `adapterImplDeclared_` 已删除 —— 查询改走 `env_` 的精确
    //   等价派生查询（`implEntries` / `hasLocalRecordMethod` / `localRecordHasImpl` /
    //   `adapterImplDeclaredFor`）。
    // 已生成适配器组合名缓存（record 名 + 接口名）
    // ============================================================
    // A2（bug 5.1，2026-12-14）：适配器引用 trait 的两条状态
    // ------------------------------------------------------------
    // C.types.adapterRefIfaceEmitted_：本 TU **实际发射过** `<I>AdapterRef` 主模板的接口名。
    //   调用点（`genMethodCall`）的**回退门槛**：不在表中 ⇒ 该接口在本 TU 没有 trait
    //   声明（例如跨模块 impl 由别的模块生成）⇒ 仍按既有成员调用发射，绝不产出
    //   未声明的标识符（宁可维持既有失败形态，也不能把链接错误提前成编译错误）。
    // C.fn.currentDeclWhere_：**正在生成 body** 的声明（FunDecl / MethodDecl）的 `where` 子句。
    //   `Decl::where` 是声明节点的 AST 属性（`Stmt.h:415-417`），CodeGen 的表达式生成
    //   期间拿不到当前 Decl ⇒ 由 `genFunDecl` / `genMethodDecl` 进出时 save/restore 缓存
    //   （RAII，嵌套安全）。表达式闭包（lambda）体共享外层值 —— 与 `FunctionGenContext`
    //   的 tParams 同语义。
    // A2：**按需发射**的接口名集合 —— 程序里被「泛型 where 的 Impl 界」引用的接口。
    //   为什么必须按需：trait 文本追加在**每个**适配器后面，若无条件发射则所有含适配器的
    //   既有产物都会多出这几行 ⇒ 产物 md5 全漂移（违反本轮红线 6「pass=17/fail=5」）。
    //   填充点 = `generate()` 第三遍 A 之前（早于适配器生成），来源 = 各 FunDecl/MethodDecl
    //   的 `Decl::where`；`emitIfaceAdapterRefTrait` 与 `collectAdapterRefNeeded` 同源消费。
    //   `Self impl I` 也收：方法 where 的 Self 界同样由该 record 的适配器承载。

    // feature-24 批 9（S1/D2）：DeclWhereScope / IoSyncScope 已迁入 CgGuards.h
    //   （命名空间级、持 `CgContext&`）。
    // 泛型接口适配器上下文的"接口泛型形参名 → 具体 C++ 类型"映射（tmap，如 T → "Point*"）。
    // 仅 genIfaceAdapter 期间非空（构造后设置、退出前恢复）；非空时 mapType / mapGenericRef
    // 对泛型形参名做代换——含容器/复合类型内嵌 T（Optional<T> / [T] / Iterator<T> /
    // Transform<T> / Box2<T> 等 NamedType.typeArgs / ListType / FunctionType / UnionType
    // 子树），对应 Sema 侧 substitute 在 TypeExpr 层的递归实现

    // feature-24 批 6（D2）：旧 `coroutineFunctions_` / `fnThrows_` 表已删除 ——
    //   协程事实走 `env_.isCoroutineFn/Method`；可抛性走 `env_.localFuncThrows` /
    //   `env_.localMethodThrows`（仅本模块条目；miss 由调用方按「可抛」保守处理）。
    // feature-12 批次 3 · 5.1b：用户接口 + 内置接口的全集（第二遍协程判定/调用点
    // 反查共用；genIfaceAdapter / ifaceMethodHasAdapterImpl 消费）。
    // feature-07 Step 4（B1/B2）：CallableObj 新路径协程闭包信号。
    //   ⚠️ feature-15 S2-3：原「生成点回填成员」三个信号（是否协程 / 闭包基类 C++ 类型 /
    //      协程基类标记）**已删除**；现由生成器返回的 `ClosureProps` 结构体直接传给消费点
    //      （`genExpr` 出参 → `StmtLet` 局部量），不再经成员中转。
    //   历史理由（保留）：CallableObj 新路径的协程信号必须与 C.syms.coroClosureNames_ **解耦**——
    //      后者同时是 isFunValueCall 的直呼排除项，不能复用同一登记。
    //   C.syms.closureTaskVars_     ：task 形态闭包变量名（needAwait 信号源，ExprCall L467-471）
    // feature-12 批次 1（方案 F）：GcUClosure（具名模板 struct）闭包信号。
    // ⚠️ 2026-09-14（GLM5.3 C′ 方案）：**杀掉顺序依赖机制**——原
    // `gcUFnRetBases_`（函数名→类型，登记在函数体输出后）+ `gcULetBaseVarName_`
    // + 「生成点回填的 F 实例化类型」成员（feature-15 S2-3 已删除）定型用途全部删除，改为 **Sema 判据**
    //（`funcTypeHasOwnUnboundGeneric(decl.inferredType)` 命中 → F 家族闭包）。
    // 理由：Sema 先于 CodeGen 全量完成 → 顺序无关 by construction；且该判据为真
    // ⟺ 值是多态函数值 ⟹ 必然是 F 产物（现状下含自有未绑定泛型的闭包都落泛型域）。
    // 原机制在跨函数时（`let g = makeU2()` 而 makeU2 尚未生成完）编号错位/查不到。
    //
    //   C.syms.uClosureVars_       ：F 形态闭包变量名（StmtLet 登记；ExprCall genCallExpr
    //                         据此发射 f.get()->operator()(args)——F 对象无 invoke 槽，
    //                         绝不可落 isFunValueCall 的 f.get()->invoke(...) 形态）
    //                         （「是否 F 形态」与「F 实例化后 C++ 类型」两个生成点回填信号
    //                          已随 feature-15 S2-3 删除，改由 `ClosureProps` 内联传递）
    // feature-12 批次 1（方案 F，C′）：F 家族闭包 let 变量名集合（Sema 判据登记）——
    // 供 genLetStmt 类型推导「第 6 路」识别（与 C.syms.uClosureVars_ 同源、同一判据登记；
    // 保留独立集合是为了让类型推导分支与调用形态分支的判据演进解耦）。
    // feature-12 批次 1（方案 F，C′）：本次 genLetStmt 中需要「decltype 定型根化」的
    // F 闭包变量名（用 auto <name>_raw = init; GcRootHandle<decltype(<name>_raw)>
    // 生成——**不依赖任何跨函数类型串**，彻底消除顺序依赖）。
    // ============================================================
    // feature-12 批次 1（缺陷 B 修复，2026-09-14 主 Agent 实测裁定）：
    // 「返回泛型闭包形态」的函数分类表（替代 GLM5.3 的别名展开方案 C″）。
    //
    // ⚠️ C″ 已被实测证伪：`decl.inferredType` 在别名形态下**仍是 FuncSemType**
    //（Sema 已解析别名、泛型已按实参物化，如 retry → `(int) -> int`），
    // 故「别名展开」无的放矢；真正失明的是 C′ 第二环 funcTypeHasOwnUnboundGeneric
    //（它判「签名是否还留未绑定泛型」，而 F 产物的标志是「函数体 return 泛型闭包
    //  字面量」——实现细节，与调用点签名是否具体化无关）。
    //
    // 登记时机：funSignature（第三遍 A，**全部声明**阶段，早于 B 遍所有函数体生成）
    // → 查询点在 StmtLet（B 遍）必命中 → **零生成顺序依赖**（GLM 的核心诉求）。
    //
    //   feature-24 批 6（D2）：旧 `gcUClosureReturningFns_` / `aliasRetTransparentFns_`
    //   表已删除 —— F 家族分类改走 `env_.isGcUClosureReturning` / `env_.isAliasRetTransparent`。
    // F 对象的捕获槽名 → 实例化 C++ 类型。F 闭包体生成期由 genGcUClosure 填充，
    // 供嵌套调用点判定「捕获的函数值是否为 F 对象」而发射
    // __c_h.get()->cap_x->operator()(args)（而非 invoke）。
    // 协程基类型门控：仅协程闭包需绕过 mapSemType（内层签名）
    // 改用 task 签名基类；非协程（含泛型）保持原路径（auto/mapSemType）
    //（feature-15 S2-3：原两个「生成点回填成员」已删除 —— 该门控值现由生成器经
    //  `ClosureProps::cppBaseIsCoro / cppBase` 直接交给 StmtLet 消费）

    // 待嵌入 struct 的方法声明（genRecordStruct 消费）

    // 类型别名的模板参数表（type Name<T,...> = ... 或内部含泛型引用的类型别名）

    // feature-15 S3a-5：receiver 三件套已收编进 FunctionGenContext ——
    //   ctx().receiverName / ctx().receiverCppType / ctx().methodThisHandle。
    //   语义（历史说明保留）：
    //   · receiverName      = 当前方法/构造函数的接收者名（如 "self"/"p"），genIdentifier
    //                         据此把 self/p 映射为 C++ 的 this；
    //   · receiverCppType   = 接收者 C++ 类型（如 "Counter<int32_t>" / 泛型 "Counter<T>"），
    //                         协程方法内闭包捕获 this 时改捕获 GcRootHandle<此类型*>
    //                         （bug-24 决策 (a)）；
    //   · methodThisHandle  = 方法体 this 入口句柄名（非空 = 已生成 GcRootHandle，如 "_this"）。
    //                         genIdentifier 命中接收者且不在闭包句柄上下文时返回
    //                         "<此名>.get()" 取最新地址（消除方法体内 GC 后 this 悬垂）。
    //                         仅 genMethodDecl / 接口默认方法方法体生成期间置位。
    //   ⚠️ 块级临时切换（spawn/sync 内的 _sp_this/_sp_this_f）用局部 savedXxx 模板，
    //      不用 Guard（Guard 自 S3a-4 起只剩压栈）。

    // 当前闭包体内 self 的替代生成名（非空 = 捕获 GcRootHandle 形态，如 "_this_root"）。
    // genIdentifier 命中 ctx().receiverName 时返回 "<此名>.get()" 而非 "this"；
    // 仅在闭包体生成期间置位，退出恢复（嵌套闭包各自独立）。

    // feature-06（阶段 B）：CallableObj 闭包体内捕获名映射（Aura 变量名 → 槽位
    // 访问串 "__c->cap_x"）。genFunExprCallableObj 生成闭包体期间置位/恢复；
    // genIdentifier 命中时返回槽位串（嵌套闭包内层覆盖外层同名——词法捕获语义）。
    // feature-06（阶段 B）：CallableObj 派生闭包类全局递增编号（__closure_N 命名）
    // feature-12 批次 1（方案 F）：__GcUClosure_N 全局递增编号（确定性：按生成顺序）

    // ============================================================
    // feature-06（阶段 C）：裸 Callable（CallableErased）值包装与调用
    // ============================================================
    // erased 包装的派生 struct / 适配器全局递增编号（__erased_N / __fnval_N / __mv_N / __ctorref_N）
    // feature-24 批 9（S1）：ErasedWrapSpec 已迁入 CgTypes.h。
    [[nodiscard]] std::string genErasedWrap(const ErasedWrapSpec& spec);

    // 把函数名/方法值/构造器引用包装为 CallableObj<sig>* 值（第 2 层目标：
    // `let f = double` / `let h = p.next` / `let k = Point`——无标注 let 存储）。
    // spec.kind 限 1/2/3；返回 alloc 派生包装的 IIFE（值为 CallableObj 基指针）。
    // bug-186（批 7）：`c` 用于「返回位 `Any` 被 A1 特化」时在 thunk 内部装箱
    // （genAnyBoxing 需要 tParams）。缺省 nullptr ⇒ 不装箱（回退既有行为，防御）。
    [[nodiscard]] std::string genCallableObjValueWrap(const ErasedWrapSpec& spec,
                                                     FunctionGenContext* c = nullptr);

    // CallableErased* 目标存储点统一 init 值生成：函数形态 → erased 包装（C4e/f）；
    // functor record → kind4（需 sig）；Callable 值拷贝 → 透传。sig 可空
    //（仅 functor 需要；函数/方法值从 init.inferredType FuncSemType 自取）。
    [[nodiscard]] std::string genErasedInitValue(const ASTNode& init,
                                                 const FuncSemType* sig, FunctionGenContext& c);

    // 无标注 let/const 绑定"函数形态引用"（函数名/方法值/构造器名）→ CallableObj
    // 值包装（第 2 层目标）；非引用形态返回空串。
    // bug-186（批 7）：`declaredAnyRet = true` ⇒ 该引用被绑定到 `fun() -> Any` 类型的
    //   目标，按**声明类型**（动态 Any）构造 CallableObj 并在 thunk 内装箱。
    //   缺省 false ⇒ 既有行为逐字不变（符号表 materialize 等调用点不传）。
    [[nodiscard]] std::string genFnRefCallableObjValue(const ASTNode& init, FunctionGenContext& c,
                                                       bool declaredAnyRet = false);

    // bug-219（2026-12-20）：函数形态参考「形态识别」单一来源——具名函数名 / record 方法值 /
    //   构造器名 / 别名命名空间成员 / 内置模块成员 → 填 ErasedWrapSpec 的形态字段
    //   （kind1/2/3 + fnNs/fnCppName/expr/member/recvCppType）。`genFnRefCallableObjValue`
    //   （第 2 层 CallableObj 值）与 `genErasedInitValue`（CallableErased 目标全位置）共用。
    //   返回 false = 非引用形态（闭包字面量 / 函数值变量 / 普通调用 / 未知成员）。
    //   ⚠️ `sp.sig` 由调用方按目标签名设置（本函数不碰）。
    [[nodiscard]] bool fillFnRefSpec(const ASTNode& init, ErasedWrapSpec& sp, FunctionGenContext& c);

    // bug-219：`CallableSemType` 折叠路径的签名兜底——从 init 形态的环境事实重建
    //   FuncSemType（record 方法值的方法事实 / 别名命名空间函数、构造器）。正常路径
    //   （Sema 豁免后 init 保持 FuncSemType）不走到；返回空 = 无法取证（保持原回退）。
    [[nodiscard]] std::unique_ptr<FuncSemType> fnRefSigFromFacts(const ASTNode& init) const;

    // 从 FuncSemType 映射 "aura_rt::CallableObj<R, A...>*"（sigId 签名串与 target
    // 静态类型共用；与 mapSemType 同源）
    [[nodiscard]] std::string callableObjCppOf(const FuncSemType& sig);

    // feature-12 批次 2（__MonoWrap 桥，2026-09-15）：F 闭包产物（__GcUClosure_N*）
    // 无法满足 CallableObj<U,T>* 形参（洞 B）→ 生成桥实例化文本。
    //   closureExpr：F 闭包产物表达式（指针值；如 "g.get()" 或 IIFE 文本）
    //   retCpp / paramCpp：期望签名的 C++ 类型串（U / T）
    // 返回 "aura_rt::make_mono_wrap<std::remove_pointer_t<decltype(EXPR)>, U, T>(EXPR)"。
    // FCls 用 decltype 表达 → 无需文本解析 F 闭包类型、无需跨函数查表（顺序无关）。
    [[nodiscard]] std::string genMonoWrap(const std::string& closureExpr,
                                          const std::string& retCpp,
                                          const std::string& paramCpp);

    // feature-12 批次 2：从迭代器/接收者的具体 C++ 类型串剥出模板实参
    //（"aura_rt::Iterator<int32_t>" → "int32_t"，经 finalizeCppElem 补齐内嵌 record 的 *）。
    // 取不到（非具体形态/含裸泛型）时返回空串。
    [[nodiscard]] std::string iteratorElemCppOf(const SemType* iteratorType,
                                                FunctionGenContext& c);

    // feature-24 批 9（S1）：ErasedCallArg 已迁入 CgTypes.h。
    // bug-172：`c` = 当前函数生成上下文（Any 形参位的实参装箱要 genAnyBoxing）；
    //   `calleeSig` = 被调 `Callable` 的**唯一**签名（`origins.size()==1` 时非空）——
    //   调用端必须按**形参**类型打包（形参 Any ⇒ 实参先装箱成 Any 值，走 Ptr 槽的
    //   `Optional<Any>*` 容器），否则与 `__adapt` 的按形参解箱不匹配。
    [[nodiscard]] std::string genErasedInvoke(
        const std::string& calleeText,
        const std::vector<ErasedCallArg>& args,
        const SemType* retTy,
        FunctionGenContext& c,
        const FuncSemType* calleeSig = nullptr);

    // 判断 callee Identifier 是否为 CallableErased 值变量（根化类型表查 C++ 类型）
    [[nodiscard]] bool calleeVarIsErased(const std::string& calleeName) const;

    // 具名函数 C++ 调用名（直呼名；泛型/内建映射同 genCallExpr 约定）
    [[nodiscard]] std::string namedFnCppName(const std::string& auraName) const;

    // ============================================================
    // feature-14 U5（change.md §3.5「U5 驱动语句生成」）：块作用域栈
    //
    // 语义：`sync { let a = worker(io) }` 中 a 是 lazy task；块内若从未消费它，
    // 它会在块尾被 ~task() 直接 destroy —— 协程从未运行即被销毁。
    // U5 在「声明了 future 的那个 C++ 块的块尾」补驱动语句 `co_await a;`，
    // 保证块退出前协程跑完（推论 A 的第二个等待条件）。
    //
    // ⚠️ 与 ctx().futureVars 的分工（change.md §3.5 有原文）：
    //    ctx().futureVars = 「此刻活跃的 future」（消费点即 clear）→ 供消费点插 co_await
    //    futureBlock...   = 「本块声明过的全部 future」（不管是否已消费）→ 供块尾驱动
    //    驱动幂等（task::operator co_await 的 await_ready() 已判 done()），
    //    故「声明过但已消费」的名字重复驱动无害。
    //
    // 每层帧 = {本块声明过的 future 名, 本块是否真的开了 C++ `{}`}。
    // 只有 opensScope=true 的帧才在块尾生成驱动；否则名字**并入外层帧**
    // （裸块在 genStmt 里直接展开、不生成 `{}`，其声明提升到外层作用域，
    //   驱动必须压到外层块尾 —— 见 change.md §3.5 铁律 2）。
    // ============================================================
    // feature-24 批 9（S1）：FutureBlockFrame 已迁入 CgTypes.h。
    // 当前 sync 块的 (乙1) 异常收集变量命名后缀（空 = 无 future 驱动的 sync 块）。
    // 嵌套 sync 用唯一后缀防变量遮蔽（change.md §3.5 铁律 3）。
    // feature-18 P2：当前编译单元的**真实源文件路径**，供 `Error.file` 使用。
    // 由 generate() 的 sourcePath 参数赋值（**不是** moduleName 派生 —— 见 §0.3-4 / GLM M1）；
    // genThrowStmt 以 intern_string 落地（同一字面量 intern 命中 ⇒ 零分配；intern 串注册为
    // 全局根 ⇒ 无需二次根化）。
    // ---- feature-18 P3：符号元数据（§3.4c）----
    // 本模块的元数据收集器（**per-module 本地实例**，由 main 在构造时代入；
    //   🔴 O1：不再有「共享 collector + setCurrentModule」形态 —— 线程私有，收集期零共享）

    // ---- 🔴 feature-18 P4a 批 1（A3，change.md §3.1.3）：A 遍收集到的「符号名 → 本模块 seqInModule」----
    // 用途：B 遍注入点（批 2 的 `DeclFun.cpp`）需要**编译期常量** `seqInModule`，而全局 index 在
    //   `finalize()` 才分配（晚于注入点）⇒ 用本表在 B 遍查回 A 遍分配的本模块序号，注入
    //   `aura_rt::symbolIndexAt(<C.fn.throwSiteModuleIdx_>, <seq>)`。
    // 键 = `rec.name`（函数 = 裸名；方法 = `ReceiverType.method`）—— 与 `MetaSymbolRec::name` 同源。
    // ⚠️ 收集钩子与 B 遍生成在**同一个 `CodeGenerator` 实例**上 ⇒ 同对象两遍可见，无需跨对象传值。
    // ⚠️ change.md §9-V13：若 Aura 支持同名重载，本键会冲突（后写覆盖先写）；本批**按现状实现**，
    //   与 `MetaMerger::symbolIndexOf_`（同样以 `rec.name` 为键）保持一致的语义 —— 见批 1 回报 §5。

    // 🔵 feature-18 P4b-1 B5：**本模块匿名帧序号**（per-CodeGenerator = per-module，线程私有）。
    //   只增不回退；注入侧每次 `emitAnonFrame` 自增一次，并把**自增前的值**同时送进
    //   `MetaCollector::collectAnonFrame`（登记）与注入文本（`anonFrameIndexAt` 的实参）
    //   ⇒ 「登记的匿名帧表序」与「注入的编号」**同源**，不可能错位。

    // 🔴 O5 修订：`config` 是**逐字段拷贝**的，CodeGenerator **不保存** CodeGenConfig 整体
    //   ⇒ `config_.metaMode` 这样的写法**编不过**；必须落成单值成员。
    //   feature-24 批 5 起 `C.mod.ioSync_` **不再**从 config 拷贝（改为函数级 `IoSyncScope`，按
    //   summary 的 `CallableFact::ioSync` 设置）；`CodeGenConfig::ioSync` 字段已删除。

    // 🔵 feature-21 Phase 5（P5-6，change.md §10 / M13）：**运行期注解表 gate**（显式成员）
    //   —— 传递链 = `main` → `CodeGenConfig::reflectUsed` → 本成员（`generate()` 入口逐字段拷贝，
    //   与 `C.mod.ioSync_`/`C.mod.metaMode_` 同款；CodeGenerator **不保存 Config 整体**，`CodeGen.h:1398`）→
    //   `MetaEmit::renderTables(merger, C.mod.reflectUsed_)`。
    //   用途：① 门控 `#type` 合成记录（§8.5，仅 reflectUsed 时收集）；
    //        ② 门控注解表发射（§8.4，零成本：false ⇒ 产物无 `kAnnotTable`）。
    // 🔴 O5 顺带：`C.mod.nsName_`（B12/V2：nsName 只是 generate() 的入参、不进生成器体内 ⇒ 需缓存一份）

    // ---- feature-21 P8（2.9 / P0-8）：Any 装箱点 → kContainerTypeTable 的生产链 ----
    // 所有「被装箱进 Any」的 inner 类型（去重键 = anyTypeNameOf）。
    // 🔴 所有权（P2-1）：只允许登记「由 AST / AnySemType::inner 长期持有」的 SemType；
    //   若某装箱点的 inner 只存在于临时对象（resolveType/applyGenericMap 的 unique_ptr），
    //   必须先 push 到 C.mod.anyPackingOwned_ 保活，再存裸指针。当前实现只登记这两类长期对象。
    // 递归登记 inner 及其元素（List/Optional/Union/Func/泛型实例）
    void registerAnyPackingSite(const SemType& t);

    // generate() 末尾调用：把 C.mod.anyPackingSites_ 转成 MetaTypeRec 交给 collector
    void collectContainerTypes_();

    // 容器行的 kind 位（Array/Optional/Union/Fun/Record(匿名)/GenericInst）
    static uint32_t containerKindOf(const SemType& t);

    // 容器行的 Aura 限定名（与 typeIndex 的 auraQualifiedName 同口径：<stem>.<name>）
    std::string qualAuraNameOf(const std::string& name) const;

    // 类型实参的 Aura 名（泛型实例从 canonicalName 的 <...> 还原；List/Optional/Union/Func 递归）
    static void collectTypeParamNames(const SemType& t, std::vector<std::string>& out);

    // 泛型实例的字段投影（field 名 + 已代换的 Aura 类型名）
    void fillInstanceFields(const SemType& t, MetaTypeRec& rec);

    // sync 块内 + 调用目标是协程 → 该调用应「不立即 co_await」（判据单一来源，
    // ExprCall / ExprMethodCall / genLetStmt 三处共用，防双源漂移）。
    bool isDeferredCoroutineCall(const FunctionGenContext& c) const { return c.insideSyncBlock; }
    // feature-24 批 9（S1）：ClosureCaptureInfo / ClosureGenericInfo 已迁入 CgTypes.h。
    // 收集闭包体引用的自由变量集（复刻原 === 1 段；成员状态 ctx().receiverName /
    // C.types.registeredTypes_ 直接访问）。heap 变量捕获在段内 error() 报错——行为不变。
    [[nodiscard]] ClosureCaptureInfo collectClosureCaptures(const FunExpr& e,
                                                            FunctionGenContext& c);
    // 复刻原 === 2 段 + 外层模板参数剔除（ctx().tParams / C.syms.defaultArgMaterializedTypes_）。
    [[nodiscard]] ClosureGenericInfo analyzeClosureGenerics(const FunExpr& e,
                                                            FunctionGenContext& c);
    // 写屏障辅助：将 "obj.get()->field" 分解为 (parentObj="obj.get()", fieldAddr="&(obj.get()->field)")
    [[nodiscard]] std::pair<std::string, std::string>
    decomposeFieldAccess(const std::string& target) const;

private:
    CgContext& C;
};

} // namespace Aura

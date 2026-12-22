#pragma once
// ============================================================
// CgTypeSystem.h — feature-24 批 10-A（P5-2）：CodeGen 子系统 CgTypeSystem
//   类型系统（原 TypeMap/UnionBoxing/DeclTParams + CodeGen.cpp 4 个类型名判定）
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

class CgTypeSystem {
public:
    explicit CgTypeSystem(CgContext& c) : C(c) {}


    // ============================================================
    // 泛型模板参数收集
    // ============================================================

    // 递归扫描类型表达式，收集所有泛型引用名（GenericTypeRef + NamedType.typeArgs）
    void collectTParams(const TypeExpr& type, std::set<std::string>& out) const;


    // feature-12 bug-82: 仅收集「形参类型本身是 FunctionType 时其内部 <> 引入的函数级泛型名」
    // （区别于 collectTParams 会递归进 FunctionType 内部）。
    void collectFnTypeNestedGenerics(const TypeExpr& type, std::set<std::string>& out) const;

    // 从函数声明中收集模板参数（params + returnType + receiverTypeArgs）
    [[nodiscard]] std::vector<std::string> collectFunTParams(const FunDecl& decl) const;

    [[nodiscard]] std::vector<std::string> collectMethodTParams(const MethodDecl& decl) const;

    // 返回类型是否为泛型函数类型别名（NamedType、函数式 non-heap 模板别名，
    // 如 Mapper<A,U> = fun([T], fun(T)->U) -> [U]）。plan12 对称：此类返回的闭包
    // 自身泛型（U）由闭包声明/调用点推断（invoke_result_t），函数/方法不收集其
    // 模板参数、返回类型写 auto（否则 'U' was not declared + receiver 多拼）。
    [[nodiscard]] bool isFuncAliasRet(const TypeExpr* retType) const;


    // feature-06：形参类型是否为函数类型（CallableObj 承载）——FunctionType 直接 /
    // Sema 解析 inferredType FuncSemType / 非堆模板类型别名（Transform<T> 等函数式
    // 别名）。命中则函数/方法/ctor 体生成期将该形参名注册进 C.syms.callableObjVars_
    //（body 内直呼 fn(args) → fn->invoke(fn, args) invoke 槽接线）
    [[nodiscard]] bool isFunctionTypedParam(const Param& p) const;


    // ============================================================
    // 类型映射
    // ============================================================

    // 将 Aura 类型表达式映射为 C++ 类型字符串
    // 如 NamedType("int") → "int32_t"
    //    NamedType("User") → "User*"
    //    ListType(Int) → "aura_rt::Array<int32_t>*"
    //    UnionType({User, None}) → "std::variant<User*, aura_rt::NoneType>"
    [[nodiscard]] std::string mapType(const TypeExpr& type);

    // bug-173（feature-21 P8 A1 **返回位**特化，plan/reflect-any-design.md §2.1）：
    //   `fun f() -> Any { return 5 }` 按设计应生成 `int32_t f()`（不生成 Any 包装）。
    //   Sema 的 checkReturnStmt 在「所有 return 类型可推断且一致」时把 inner 回填到
    //   `returnType->inferredType`（AnySemType.inner）；本函数是它的唯一 CodeGen 消费点
    //   ⇒ inner 非空时返回 `mapSemType(*inner)`，否则退回 `mapType`（动态 Any / 非 Any）。
    //   ⚠️ 只用于**顶层函数**返回位。方法位（`fun (self X) m() -> Any`）刻意不走这里：
    //      方法符号表键不同、声明侧/接口适配器要同步特化，半同步会造出坏 C++（见 bug-173 §7）。
    [[nodiscard]] std::string mapReturnTypeCpp(const TypeExpr* type);

    [[nodiscard]] std::string mapNamedType(const std::string& name);

    [[nodiscard]] std::string mapGenericRef(const GenericTypeRef& g);

    // 参数类型映射 — 接口类型自动加 const&
    [[nodiscard]] std::string mapParamType(const TypeExpr& type);

    // SemType → C++ 类型（从 ASTNode::inferredType 读取，替代文本启发式）
    [[nodiscard]] std::string mapSemType(const SemType& semType);


    // bug-150：`UnionSemType` 的**变体** SemType → C++ 模板实参名（`make_variant<...>` 用）。
    //   问题：`mapSemType` 对**未绑定泛型**统一回退字面 `"auto"`（TypeMap.cpp 的
    //   GenericSemType 末行）⇒ 泛型函数返回 `T | None` 时生成
    //   `make_variant<auto, aura_rt::NoneType>(…)` —— `auto` 不能作模板实参 ⇒
    //   g++ `parse error in template argument list`（bug-150）。
    //   修法：未绑定泛型（`GenericSemType` 且 `resolvedName` 空）且名字**确实在
    //   `tParams` 作用域内** ⇒ 用**泛型名本身**（`T`）。依据：同一 `tParams` 作用域下，
    //   声明侧已经成功产出 `aura_rt::Variant<T, aura_rt::NoneType>*` ⇒ `T` 是合法标识符。
    //   ⚠️ 作用域外（tParams 未含该名）**不回退**，保持 `mapSemType` 原行为 —— 避免把
    //      外层已实例化的泛型错误地写回名字。
    //   ⚠️ 只在**变体列表**（模板实参位置）用；普通类型位置仍走 `mapSemType`。
    std::string unionVariantCppType(const SemType& v, const std::vector<std::string>* tParams);


    // 从返回类型 TypeExpr 提取 Optional<T> 的 T（C++ 名）；非 Optional 返回空
    [[nodiscard]] std::string optionalElemOf(const TypeExpr* retType);


    // 从 Optional 语义类型提取元素 C++ 名（P1-1/A1/A2）：
    //   OptionalSemType{T} → 元素（非 Error）C++ 名；GenericSemType{name=="Optional"}
    //   → 从 resolvedName 提取 <...> 内元素（显式 `Optional<T>` 注解物化形态，
    //   mapSemType 对其会加 * 尾缀不适用）。元素未知 / 非 Optional → 返回空。
    [[nodiscard]] std::string optionalElemCppName(const SemType* optType,
                                                  FunctionGenContext& c);

    // N-08/N-09（FC4-6）：从 channel<T> / sync.Channel<T> 的语义类型提取元素 C++ 名
    //   （resolvedName `aura_rt::Channel<X>` / `aura_rt::ThreadChannel<X>` 的 `X`，经
    //   finalizeCppElem 递归补齐堆 record 的 '*'）。非 channel / 无 resolvedName → 空。
    //   与 optionalElemCppName 同款：类型本身的 C++ 名带尾 '*'（容器指针），只取内层元素名。
    [[nodiscard]] std::string channelElemCppName(const SemType* chanType);


    // #2：Optional 元素 C++ 名递归补齐堆 record 的 '*'（声明侧/初始化器/消费侧共用）。
    // 从 resolvedName 提取的元素 C++ 名可能缺失内嵌堆 record 的 '*'（Sema 的
    // cppNameOfTypeExpr 对 record 裸名不加 '*'，对 ListType/Iterator 内嵌 record 同样
    // 不加）→ 递归补全：容器（Array<X>* / Iterator<X> / Optional<X>*）处理内嵌元素，
    // 叶子（值类型 / 接口值视图 / 已带 '*' 指针）保持。与 mapSemType 的容器语义一致
    // （Optional<[Point]> / Optional<Iterator<Point>> 内嵌 record 也要补 '*'）。
    [[nodiscard]] std::string finalizeCppElem(const std::string& elem);


    // 值类型映射（不加 *）
    [[nodiscard]] std::string mapValueType(const TypeExpr& type);


    // 判断类型是否为值类型（int/float/bool/None）
    [[nodiscard]] bool isValueType(const std::string& auraName) const;


    // 检查类型是否是注册的堆对象类型（记录/接口/泛型记录）
    [[nodiscard]] bool isHeapType(const std::string& auraName) const;


    // CodeGen 拆分后共享辅助（原各 .cpp 内部 static，因跨文件共享提升为成员）
    static std::string optionalElemCpp(const std::string& cppType);


    // 判断 C++ 类型字符串是否为 GC 指针类型（如 GcString*, User*, Array<T>*）
    [[nodiscard]] static bool isGcPointerType(const std::string& cppType);


    // 判定 C++ 类型名是否为接口视图类型（aura_rt::Iterator<T> / 用户接口名[<...>] / 内置接口名[<...>]）
    [[nodiscard]] bool isIfaceViewTypeName(const std::string& cppType) const;

    // 批 10（bug-192，L1）：接口视图的 GC 装箱容器 `<View>Box`。
    //   erased thunk 的 CallArg 只有 I64/F64/Ptr/Nonev/Inline 五种槽，而接口视图是
    //   **C++ 值类型**（{ 方法Fn..., GcObject* self }，不继承 GcObject）⇒ 既不能进 Ptr 槽
    //   （`static_cast<GcObject*>(视图值)` 坏 C++），也可能超 Inline 的 16B 槽（2 个 Fn
    //   + self = 24B）⇒ 必须堆装箱。
    //   ifaceViewBoxName：**纯机械推导**（`Node`→`NodeBox`、`Comparable<P*>`→`ComparableBox<P*>`），
    //     与生成侧 `genInterfaceDecl` 的 `name + "Box"` 互逆；
    //   ifaceViewBoxCppOf：视图判据 + 推导，**非视图返回空串**（消费点据此走既有分支）。
    [[nodiscard]] static std::string ifaceViewBoxName(const std::string& viewCpp);

    [[nodiscard]] std::string ifaceViewBoxCppOf(const std::string& cppType) const;


    // 注册一个用户定义的类型名
    void registerTypeName(const std::string& auraName, bool isHeap);


    // bug-147 遗留（接口类型名·L3）：带命名空间前缀的**接口**标注（别名 import 的
    //   `lib.Shape`）。跨模块接口是值视图（`ns::Shape` = { 方法Fn..., GcObject* self }），
    //   `mapType` 的命名空间前缀分支据此**不补 `*`**（与 importedEnumTypeName 同款例外）。
    //   判据 = 该标注节点上 Sema 回填的 `InterfaceSemType`。
    [[nodiscard]] bool isImportedIfaceTypeName(const NamedType& n) const;


    // feature-24 批 5（B7）：带命名空间前缀的**非 record** 导入类型（enum/interface/
    //   类型别名）—— `using` 已含完整类型或值视图 ⇒ mapType 前缀分支不补 `*`。
    [[nodiscard]] bool isImportedValueLikeTypeName(const NamedType& n) const;


    // --- TypeDescriptor 生成 (§4.2, §4.10) ---
    // feature-21 P8（D13）：anyFieldNames = record 中 `Any` 字段名（**字段起始**偏移），
    //   渲染为 desc.anySlotOffsets（kind-aware）；这些字段**不进** ptrFieldNames。
    static void genTypeDescriptor(std::ostream& cpp,
                                  const std::string& structName,
                                  const std::vector<std::string>& templateParams,
                                  const std::vector<std::string>& ptrFieldNames,
                                  const std::vector<std::string>& deferredPtrFieldNames = {},
                                  const std::vector<std::string>& anyFieldNames = {});

    // #54（审查后修正，问题 C）：递归生成「第 k 个有效延迟字段偏移」的嵌套条件
    // 表达式（k 1-based；有效 = is_convertible_v<裸名, GcObject*>）。用于延迟候选
    // 数组项：使有效字段稳定排前（消费协议「前 cnt 项」恰好是有效偏移），
    // 多泛型参数时不再按声明顺序错位（Pair2<int,Point*> 读 int 当指针崩溃）。
    // 不足 k 个有效字段时返回 "0"（占位，位于 cnt 之后不被消费）。
    // feature-07 Step 2：第 4 参数 viewSlots = 视图槽名集合（字符串层面登记，供诊断/
    // 契约用；偏移分支判据恒由类型层面 traits 驱动——须与 _cnt 逐字同源，G1 崩溃级
    // 风险，不引入第二判据）。默认空集 → 既有 record 模板 desc 调用点零改动。
    [[nodiscard]] static std::string genDeferredSelectExpr(
        const std::string& fullName,
        const std::vector<std::string>& deferredPtrFieldNames,
        size_t idx, size_t k,
        const std::set<std::string>& viewSlots = {});


    // feature-07 Step 2（G1）：延迟槽「有效」判据串的**唯一生成点**——_ptrs（偏移序列）
    // 与 _cnt（有效槽计数）两处消费必须逐字同源（任一错位 = GC 三处消费端读越界偏移
    // 或漏标视图 self，崩溃/内存错误级）。形态（P1 traits + G2 类型可转换性双判据）：
    //   std::is_convertible_v<T, aura_rt::GcObject*>
    //     || (!std::is_convertible_v<T, aura_rt::GcObject*> && aura_rt::GcViewSlot<T>::value)
    [[nodiscard]] static std::string viewSlotCoreCond(const std::string& cppType);

    // P3b：隐式装箱——目标为含堆联合（Variant 指针）、值为非联合值（int/string/record/list...）
    // 时，按值 SemType 定位变体索引 I，生成 make_variant<T1,...>(I, &tmp)。
    // 非含堆联合（std::variant 路径）或不匹配时返回空串（调用方保持原逻辑）。
    [[nodiscard]] std::string genUnionBoxing(const UnionSemType& u,
                                             const ASTNode& init,
                                             bool isCoroutine,
                                             FunctionGenContext& c);

    // 装箱核心：按变体 C++ 类型字符串列表定位索引并生成 make_variant（let/const/assign/return 共用）
    [[nodiscard]] std::string genUnionBoxingImpl(const std::vector<std::string>& cppTypes,
                                                 const ASTNode& init,
                                                 bool isCoroutine, FunctionGenContext& c);

    // record → 接口视图适配器 view() 预转换 IIFE（提取自 genLetStmt §3.10，供其与 genUnionBoxingImpl 共用）
    // expr: 已生成的 record 指针表达式字符串；recName: record canonicalName；viewCppType: 视图 C++ 类型
    // ⚠️ S7-B0：**不再是 static** —— IIFE 体要注入 `iifeScopeGuardStmt()`，需读帧状态
    //   （`C.fn.frameEmitted_` / `C.fn.currentFrameId_` / `C.fn.nextBlockId_`）。所有调用点都在成员函数内。
    [[nodiscard]] std::string genRecordToViewIIFE(const std::string& expr,
                                                  const std::string& recName,
                                                  const std::string& viewCppType);


    // bug-175：record **字段**声明类型的按位实例化（`Node<T>` 的 `Optional<Node<T>>`
    //   在 `{ next = none() }` 里取目标 record 的实例化实参 <int32_t> 替换裸 T）。
    //   复用 instantiateMethodParamCpp（同一代入通道），取不到实例化键 ⇒ 原样返回。
    [[nodiscard]] std::string instantiateRecordFieldElem(const SemType* recType,
                                                         const std::string& elemCpp);


    // #2：Optional 目标装箱 IIFE——make_optional<elemCpp>(值) 并 GcRootHandle 保护堆值。
    // OptionalSemType（折叠 union）/ GenericSemType{name=="Optional"}（显式注解）共用；
    // elemCpp 为空返回空串（调用方回退原逻辑）。值表达式自身已是 Optional 时不适用（调用方判断）。
    [[nodiscard]] std::string genOptionalBoxIIFE(const std::string& elemCpp,
                                                 const ASTNode& initExpr,
                                                 bool isCoroutine, FunctionGenContext& c);


    // #1：显式 Optional<X> 目标（GenericSemType{name=="Optional"} / NamedType Optional）
    // 初始化器装箱：some(arg) / 裸值直赋 / record 字面量 → make_optional<X>(...)，
    // 元素为接口视图时 record→view 预转换、元素为 std::function 时显式模板参数；
    // initializer 已是 Optional 值（防二次装箱）时返回其裸表达式。elemCpp 为空返回空串。
    [[nodiscard]] std::string genOptionalTargetInit(const ASTNode& init,
                                                    const std::string& elemCpp,
                                                    bool isCoroutine, FunctionGenContext& c);

    // #1：按元素 C++ 类型与值形态生成 make_optional<elemCpp>(值)（record→view / 显式模板参数）
    [[nodiscard]] std::string genOptionalBoxByElem(const std::string& elemCpp,
                                                   const ASTNode& val,
                                                   bool isCoroutine, FunctionGenContext& c);

    // #1：接口视图元素装箱 IIFE——ViewRoot 保护视图 self 后 make_optional<elemCpp>(视图值)
    [[nodiscard]] std::string genOptionalViewValueBox(const std::string& elemCpp,
                                                       const std::string& viewExpr);


    // #10：record 字段值装箱——按字段声明类型（RecordSemType.fields 中与 fieldName
    // 同名字段的声明类型）生成字段值表达式：
    //   - 字段声明为 Optional（OptionalSemType / GenericSemType{name=="Optional"}）：
    //     复用 genOptionalTargetInit 装箱（some(arg)/none()/已是 Optional 值防二次装箱，
    //     裸值/record 字面量 → make_optional<elem>）
    //   - 字段声明为 UnionSemType：genUnionBoxing 装箱（含堆联合 Variant 路径；
    //     全值联合 std::variant 返回空 → 直赋靠隐式构造）
    //   - 字段声明为接口视图（InterfaceSemType：Stringer / 用户接口 / 泛型接口
    //     Comparable<Point>）且字段值为 record → genRecordToViewIIFE 做 record→view
    //     转换；outViewValue（可选输出）置 true 表示结果/字段是值视图，调用方须跳过
    //     GcRootHandle（视图非指针，GcRootHandle<视图> 编译失败）。
    //   - 其余字段类型（纯 record/list/Iterator）或 recType 非 RecordSemType
    //     （无法查字段声明类型）→ 直接 genExpr，不装箱。
    [[nodiscard]] std::string genRecordFieldValue(const SemType* recType,
                                                  const ASTNode& fieldValue,
                                                  const std::string& fieldName,
                                                  bool isCoroutine,
                                                  FunctionGenContext& c,
                                                  bool* outViewValue = nullptr);


    // feature-24 批 6（D1）：旧 9 个跨模块辅助（符号归属/构造命名空间/裸类型名/record 命名空间/
    //   record 类名/enum 壳名/enum 命名空间/适配器全名/适配器名）已迁入 CgModuleEnv 单源查询
    //   （`bareSymbolNs`/`bareCtorNs`/`bareTypeCppName`/`recordNsOf`/`recordClassName`/
    //   `enumShellName`/`enumNsOf`/`implAdapterFullName`/`adapterNameFor`）。

    // bug-153：record 的成员是不是**方法**（而非字段）—— 方法值物化（kind3 `__mv_N`）的
    //   唯一判据，`genMemberAccess` / `genFnRefCallableObjValue` / `genErasedInitValue`
    //   三处共用（历史上三处各写一份 `recordMethods_` 查表，修一处漏两处）。
    //   ① 本模块声明的方法（`recordMethods_`，键 = `MethodDecl::receiverType`）⇒ true，
    //      **与改动前逐字等价**（含「字段与方法同名」的既有优先序）；
    //   ② 否则看字段表：同名成员是字段 ⇒ false（函数类型字段不包装）；
    //   ③ 都不是 ⇒ true：Sema 已推断出 `FuncSemType` 且 record 分支只在
    //      `findRecordMethod` 命中时返回函数类型 ⇒ 只能是**跨模块方法**
    //      （`importedMethods_` 的方法，CodeGen 侧没有本模块那样的方法名集合）。
    [[nodiscard]] bool isRecordMethodValue(const RecordSemType& rec, const std::string& member) const;


    // bug-147 遗留（接口类型名·L3）：`cppType` 是否为某个 import 的**接口值视图** C++ 名
    //   （形态 `aura_mod_<mod>::<Iface>`，`importedTypeCppName` 对接口不补 `*`）。
    //   ⚠️ 判据必须查导出表的 SemType 种类（InterfaceSemType），不能只比名字 ——
    //      导出表里还有 record（带 `*` 到不了这里）/ enum / 类型别名，误判会让
    //      `genLetStmt` 对 enum 值走 record→view 物化（gcConstruct 坏 C++）。
    //   实现见 TypeMap.cpp（CgTypeSystem；批 10-B 起原 CodeGen.cpp 已删除）。
    [[nodiscard]] bool isImportedIfaceViewTypeName(const std::string& cppType) const;
private:
    CgContext& C;
};

} // namespace Aura

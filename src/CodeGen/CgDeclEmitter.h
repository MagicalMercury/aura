#pragma once
// ============================================================
// CgDeclEmitter.h — feature-24 批 10-A（P5-2）：CodeGen 子系统 CgDeclEmitter
//   声明发射（原 DeclGen/DeclFun/DeclEnum + CodeGen.cpp fillVariantPayload/auraTypeNameOf/genDecl）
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

class CgDeclEmitter {
public:
    explicit CgDeclEmitter(CgContext& c) : C(c) {}


    // ============================================================
    // AST 遍历 Visitor（基于 ASTWalker 模板）
    // 供 genSpawnStmt / genFunExpr 等复用
    // ============================================================

    // IdRefCollector / DeclaredCollector 已提升到 Aura:: 命名空间（N3：src/AST/AstWalk.h）


    // feature-24 批 9（S1）：ClosureProps / ClosureExprResult / ReturnGenCtx /
    //   FunctionGenContext / ClosureGenSpec / ClosureCaptureInfo / ClosureGenericInfo /
    //   ErasedWrapSpec / ErasedCallArg / FutureBlockFrame 已迁入 CgTypes.h（本文件已 include）。

    // 从「返回类型 AST」+「已降级的 C++ 返回类型串」推导返回上下文。
    // ⚠️ 非 const（内部调 mapSemType / optionalElemOf，见 CodeGen.h:468/:505）
    // ⚠️ retCppType 必须是调用方**已经过入口专属降级**的值（auto 降级判据在入口，不得重算）
    // ⚠️ allowAstFallback：是否允许 AST `UnionType` 回退路径（见 §2.1.1 的事故记录）
    //    默认 false。**只有 DeclGen.cpp 的接口默认方法传 true**。
    void fillReturnCtx(const TypeExpr* retType, const std::string& retCppType,
                       FunctionGenContext& out, bool allowAstFallback = false);

    // feature-21 P8（B1）：TypeExpr → Aura 类型名（供 kParamTable/kFieldTable 的 TypeInfo 取址）。
    //   ⚠️ 与 mapType 不同：mapType 产出 **C++ 名**（"int32_t" / "aura_rt::GcString*"），
    //   而 typeIndexOf_ 的键是 **Aura 名**（"int" / "string" / "Point"）。返回 "" = void/未知。
    //   ⚠️ 文档原写「文件级 static」，但 `DeclGen.cpp` 的 `genRecordStruct` 是**另一个 TU**
    //   ⇒ 落成 `CodeGenerator` 的静态成员（单一定义、两处可用），语义不变。
    [[nodiscard]] static std::string auraTypeNameOf(const TypeExpr& t);


    // ============================================================
    // 声明输出
    // ============================================================

    void genDecl(std::ostream& h, std::ostream& cpp,
                 const Decl& decl, CompileUnit& unit,
                 bool declarationsOnly = false);


    // --- 类型声明 (§4.2, §4.4) ---
    void genTypeDecl(std::ostream& h, std::ostream& cpp, const TypeDecl& decl);

    void genRecordStruct(std::ostream& h, std::ostream& cpp,
                         const std::string& name, const RecordType& body,
                         const std::vector<std::string>& templateParams = {});


    // --- enum 声明（change.md §4.4-⑨⑩；实现于 DeclEnum.cpp）---
    //  形态 1（int 支撑）与形态 2（绑定类型）共用同一生成器 = 「enum class 外套壳」：
    //    struct X { enum class _Tag : uintN { … }; _Tag _tag; static const X <Variant>;
    //               [形态 2：static const <T> _val_<Variant>();] bool operator==/!=; … };
    void genEnumDecl(std::ostream& h, std::ostream& cpp,
                     const TypeDecl& decl, const EnumTypeExpr& body);

    [[nodiscard]] static std::string enumUnderlyingType(const EnumSemType& en) ;
   // uint8_t/…/uint64_t
    // 批 5（T1）：变体单例的 **C++ 成员名** —— Aura 侧 `enum type Foo = { Foo }` 合法
    //（§4.6.1 裁定 A），但 C++ 禁止静态数据成员与所在类同名（成员名与注入类名冲突）
    //   ⇒ 撞名时固定追加后缀 `_v`。**唯一改名真源**：三处（壳内声明 / 类外定义 /
    //   变体访问产点）必须同源调用本函数，漏一处 = 坏 C++。Aura 侧写法 `Foo.Foo` 不变。
    //   先例：DeclFun.cpp:669–673（方法名撞字段名追加 `_fun`）。
    [[nodiscard]] static std::string enumVariantCppName(const std::string& enumRawName,
                                                 const std::string& variantName) ;

    // 形态 2 批 A（§4.4-⑩）：标量/字符串关联值访问器 —— 形式 A = **每次直调 intern_string**，
    //   不留静态裸缓存（B-1/C-1/G-1：compact 后裸副本悬垂 + magic-static guard 阻塞分配）。
    void emitBoundValueAccessors(std::ostream& h, std::ostream& cpp,
                                 const TypeDecl& decl, const EnumSemType& en, FunctionGenContext& c);

    // feature-21 P8（阶段 3 / D3，change.md §3.4）：enum 变体的**收集记录**填充（形态 2 的
    //   取值口径五行表：int/bool→kind1、float→kind2 位模式、string/record→kind3+getter、
    //   其余值语义（另一 enum 壳 / None）→kind1+`_Tag` 整数）。
    //   ⚠️ 落点 = `generate()` 末尾的 `C.types.registeredTypes_` 循环（只遍历本模块类型，F34/D6）。
    void fillVariantPayload(EnumVariantRec& r, const EnumVariantSem& v, uint32_t variantIndex);

    // 壳保留成员名冲突检查（改动 5-④；R-2 的 6 类清单）⇒ 生成期 error（不产坏 C++）
    void checkShellMemberNameConflicts(const TypeDecl& decl, const EnumSemType& en) const;

    // 壳内 / record 内的方法声明内嵌（从 DeclGen.cpp 原样抽出，两处共用 ⇒ 不分叉）
    //  🔴 唯一新增 = enum 壳接收者（`C.types.enumTypes_` 命中）类内声明末尾追加 ` const`（硬约束 (d)）。
    void emitPendingMethodDecls(std::ostream& h, const std::string& recvName,
                                const std::set<std::string>& fieldNames);

    // TypeDecl 的 enum SemType 真源（§4.4-⑨「SemType 获取约定」）——非 enum 声明返回 nullptr
    [[nodiscard]] static const EnumSemType* enumTypeOf(const TypeDecl& decl) ;


    // ------------------------------------------------------------
    // 🔴 批 6（B2）：跨模块（导入）enum 的装填（change.md §4.9.4-L18）
    //   `C.types.enumTypes_` / `C.types.declaredEnumNames_` 的既有来源是**本单元 AST 的 TypeDecl**
    //   （CodeGen.cpp 第一遍）——导入 enum 的 TypeDecl 不在本单元 `program.decls` 里。
    //   装填真源 = Sema 回填在**类型标注节点**上的 `EnumSemType`。
    //   键 = **源码限定名**（`namespacePrefix` 以 `.` 连接 + 名，如 `a.Color`）。
    //   feature-24 批 6：旧 `importedEnumNames_` 表已删除 —— 跨模块 enum 集合查询改走
    //   `env_.isImportedEnumSpelling(qual)`（按需从导入 summary 派生）。
    // 单个标注 → 装填（幂等；不覆盖既有键）
    void registerImportedEnumAnnotation(const NamedType& n, const EnumSemType& en);

    // 递归（NamedType/ListType/RecordType/Tuple/Union/FunctionType）扫一个类型标注
    void registerImportedEnumAnnotations(const TypeExpr* t);

    // 标注是不是「已知的跨模块 enum 值类型」（键 = 源码限定名）
    [[nodiscard]] bool isImportedEnumTypeName(const NamedType& n) const;


    // --- 接口声明 (§4.5) ---
    void genInterfaceDecl(std::ostream& h, const InterfaceDecl& decl);

    // bug-07：接口方法签名是否含"自由裸泛型名"（非接口 typeParams 的裸泛型，如
    // apply(f: fun(U)->U) 的 U）。C++ 接口视图结构体/适配器为具体类，无法表达
    // std::function<U(U)> 中未绑定的 U（'U' was not declared）→ CodeGen 跳过该方法的
    // 视图 Fn 字段/成员函数/适配器 Fn/XFunc 生成（record 直调不受影响）。
    bool ifaceMethodHasFreeGeneric(const InterfaceDecl& iface,
                                   const InterfaceMethodSig& m) const;

    // bug-117（D2）：单点判据 —— 该接口是否会生成「闭包适配器」`<Iface>Func`（含 `view()`）。
    //   只有**纯虚单方法**满足：默认方法不占 Fn 字段（`self` 变第一成员）、`CppBridge`
    //   不生成成员、自由裸泛型无法表达；泛型接口整体不生成 ⇒ `view` 的
    //   `{ &Fn, o }` 聚合初始化只在纯虚单方法布局 `{ Fn, self }` 下成立。
    bool ifaceHasClosureAdapter(const InterfaceDecl& decl) const;

    // 生成接口视图结构体引用的用户 record C++ 前向声明（接口视图结构体在 record
    // struct 完整定义（第三遍 B）之前生成，引用后置 record 时需先前向声明）
    void emitIfaceRecordForwardDecls(std::ostream& h, const InterfaceDecl& decl);

    // 生成"类型 × 接口"适配器（方案 B：record 保持不动，适配器持值持有根）
    void genIfaceAdapter(std::ostream& h, const std::string& recordName,
                         const InterfaceDecl& iface);


    // feature-24 批 6（D1）：原 bug-171 适配器名两维度查询迁入 CgModuleEnv
    //   （`env_.adapterNameFor(recordKey, ifaceName)` → CgModuleEnv::AdapterName）；
    //   旧 `AdapterName` / `ifaceAdapterCppName` 已删除。

    // bug-170（2026-12-13，外审 BUG-P）：**导入接口**版的适配器生成。
    //
    // 场景：本模块声明 `type Circ = { r: int }` + `fun (self Circ impl Shape) area()`，
    //   而 `Shape` 来自 import。`interfaceImplementations_` 已登记（本地 impl），调用点
    //   发射 `gcConstruct<CircShape>`，但 `C.types.allIfaces_` 只装本模块 AST 接口 + 内置接口
    //   ⇒ 适配器从未生成 ⇒ g++ `'CircShape' was not declared in this scope`。
    // 为什么必须另开一个入口：`genIfaceAdapter` 吃的是 `InterfaceDecl`（**AST**），而
    //   导入接口在本单元只有 `InterfaceSemType`（`ModuleExports::types` 的条目）——
    //   依赖模块的 AST 不在本单元生命周期内。两条来源的方法签名分别走
    //   `mapIfaceType(TypeExpr)` 与 `mapSemType(SemType)`，产物模板完全一致。
    void genIfaceAdapterFromSemType(std::ostream& h, const std::string& recordName,
                                    const InterfaceSemType& iface,
                                    const std::vector<std::string>& ifaceTypeParams);


    // ============================================================
    // A2（bug 5.1，2026-12-14）：**适配器引用 trait**（AdapterRef）
    // ------------------------------------------------------------
    // 缺陷：泛型 `where { T impl I }` 体内 `x.method()` 的接收者静态类型是
    //   `GenericSemType{T}`（不是 `RecordSemType`）⇒ `genMethodCall` 的 bug-171 适配器
    //   直调判据不命中 ⇒ 退化为成员调用 `_a0_0->method()`；而单轨后 record 只有
    //   **悬空声明**（方法体住在 `<Rec><I>Adapter::methodImpl`）⇒ 链接失败。
    // 方案：适配器生成处同时发射一个「类型形参 → 适配器」的 trait，把适配器名**延迟到
    //   C++ 实例化点**解析（`T` 实例化后就是 `Rec*`）：
    //       template<class R> struct <I>AdapterRef;                    // 主模板，故意无定义
    //       template<> struct <I>AdapterRef<Rec*> {
    //           using type = <Rec><I>Adapter;
    //           template<class... A> static auto methodImpl(Rec* __owner, A&&... __a)
    //               -> decltype(<Rec><I>Adapter::methodImpl(__owner, ...)) { ... }
    //       };
    //   调用点生成 `<I>AdapterRef<T>::methodImpl(recv, args...)`。
    //   ⚠️ 特化里**不写 `using type` 就完了**：`<I>AdapterRef<T>::type` 是 dependent
    //      type-name，在表达式位置必须加 `typename` 且**不允许** `typename A::B::f(...)`
    //      形态 ⇒ 直接以「同名静态转发成员」暴露调用面（完美转发，不需要重复签名）。
    //   ⚠️ 回退面：默认方法 / CppBridge / 自由泛型方法没有 `Impl` ⇒ trait 里**不发**转发
    //      成员，且 `ifaceMethodHasAdapterImpl` 返回 false ⇒ 调用点仍走成员调用。
    void emitIfaceAdapterRefTrait(std::ostream& h, const std::string& ifaceName,
                                  const std::string& recCpp, const std::string& adapterName,
                                  const std::vector<std::string>& implMethods);

    // A2：把声明 `where` 里的 Impl 界接口名记入 `C.types.adapterRefNeededIfaces_`（Pack 递归）。
    //   由 `generate()` 在第三遍 A 之前对所有 FunDecl / MethodDecl 调用。
    void collectAdapterRefNeeded(const Decl& decl);

    // feature-24 批 3.5（裁定 ①）：where bound 的接口拼写 → adapterRef 机制用的**裸名**
    //   （取最后一个 '.' / "::" 之后；`lib.Shape` → `Shape`，本地/内置名恒等）。
    //   C.types.adapterRefNeededIfaces_ / C.types.adapterRefIfaceEmitted_ / ifaceMethodHasAdapterImpl /
    //   trait 名（`ShapeAdapterRef`）与调用点比较全部先过本归一，避免限定名匹配不上
    //   并产生非法 C++ 标识符（`lib.ShapeAdapterRef`）。
    [[nodiscard]] static std::string adapterRefIfaceBare(std::string_view iface);

    // bug-220（2026-12-20）：接口拼写 → 本 TU 的 AdapterRef trait 名（单一来源 helper）。
    //   仅当本 TU needed 集合中「同裸名的接口身份 ≥2」时追加模块消歧段
    //   （`ShapeAdapterRef__aura_mod_a`，与 impl 适配器的 `__<mod>` 段同源）；无冲突恒
    //   返回旧名 `ShapeAdapterRef`（既有产物零漂移）。emitIfaceAdapterRefTrait 与 where
    //   调用点（genMethodCall）共用，绝不各拼各的。
    [[nodiscard]] std::string adapterRefTraitName(const std::string& ifaceName) const;

    // A2：接口方法是否**确实有**适配器 `methodImpl`（默认方法 / CppBridge / 自由泛型 ⇒ 无）。
    //   本模块接口查 `C.types.allIfaces_`（AST）；导入接口查 `C.mod.imports_[].exports->types` 的
    //   `InterfaceSemType`（hasDefault / hasCppImpl 跳过，与 `genIfaceAdapterFromSemType` 同源）。
    [[nodiscard]] bool ifaceMethodHasAdapterImpl(const std::string& ifaceName,
                                                 const std::string& method) const;


    // --- 函数/方法声明 + 实现 ---
    // 清理函数级变量跟踪状态（6 处调用点统一；新增跟踪集合时必须同步此处）
    void clearVarTrackingState();

    // 参数类型跟踪注册（3 处共有：string / 用户接口 / 值类型 NamedType；不含 _raw 语义）
    void registerParamTracking(const Param& p);

    // decl 函数参数特有（签名已生成 varName_raw，函数体入口 GcRootHandle/ViewRoot 包裹）：
    // 接口视图参数 → C.syms.viewRootVarNames_ + C.syms.viewRootTypes_[decltype(_raw)]；
    // GC 指针参数 → C.syms.gcRootTypes_[decltype(_raw)]（类型表即「是否 GC 根」的唯一判据）
    void registerRawParamTracking(const Param& p);

    void genFunDecl(std::ostream& h, std::ostream& cpp,
                    const FunDecl& decl, bool declarationsOnly = false);

    void genMethodDecl(std::ostream& h, std::ostream& cpp,
                       const MethodDecl& decl, bool declarationsOnly = false);

    void genConstructor(std::ostream& cpp,
                        const MethodDecl& decl);


    // --- 函数签名 ---
    [[nodiscard]] std::string funSignature(const FunDecl& decl,
                                          const std::vector<std::string>& tparams,
                                          FunctionGenContext& outCtx);

    // feature-12 批次 1（缺陷 B）：扫描函数体是否存在「return <FunExpr>」——用于
    // 区分「签名降 auto 的函数」是否真的产出 F 产物（泛型闭包字面量）。
    // 递归进入 BlockStmt/IfStmt/TryCatchStmt/MatchStmt 等语句容器，
    // 遇到 ReturnStmt 检查其 expr 的动态类型；**不进入嵌套 FunExpr**（内层闭包的
    // return 属于内层函数，与本函数的返回形态无关）。
    [[nodiscard]] static bool bodyReturnsFunExpr(const Stmt* s);

    [[nodiscard]] std::string constructorSignature(const MethodDecl& decl,
                                                       const std::vector<std::string>& tparams = {});

    void genFunctionPrologue(std::ostream& cpp, const FunDecl& decl);

    void genFunctionEpilogue(std::ostream& cpp, const FunDecl& decl);


    // --- 主入口 (§5) ---
    void genMainEntry(std::ostream& cpp, const FunDecl& mainDecl, const std::string& nsName = "");
private:
    CgContext& C;
};

} // namespace Aura

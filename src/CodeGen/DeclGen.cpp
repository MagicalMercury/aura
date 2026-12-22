#include "CgDeclEmitter.h"
#include "CgTypeSystem.h"
#include "CgNameScopes.h"
#include "CgStmtEmitter.h"
#include "CgExprEmitter.h"
#include "../Sema/BuiltinRegistry.h"
#include "../Sema/SemType.h"
#include <algorithm>
#include <cstring>         // feature-24 批 10-B：fillVariantPayload 的 float 位模式 memcpy（原 CodeGen.cpp 顶部 include）
#include <functional>
#include <regex>
#include <set>
#include <sstream>
#include <utility>

namespace Aura {

// ============================================================
// 记录类型声明（plan §4.2）
// ============================================================

void CgDeclEmitter::genTypeDecl(std::ostream& h, std::ostream& cpp,
                                 const TypeDecl& decl) {
    if (!decl.type) return;

    // enum（方案 B：TypeDecl + EnumTypeExpr）→ 专用生成（change.md §4.4-⑨⑩）
    // ⚠️ 必须放在 record 判断之前，否则会落到 :36–40 的「其他类型」分支，
    //    生成 `using Color = <mapType(EnumTypeExpr)>` ⇒ 坏 C++
    if (auto* en = dynamic_cast<const EnumTypeExpr*>(decl.type.get())) {
        genEnumDecl(h, cpp, decl, *en);
        return;
    }

    // 记录类型 → 生成 struct
    if (auto* rec = dynamic_cast<const RecordType*>(decl.type.get())) {
        // 优先使用 TypeDecl 显式声明的泛型参数，否则从字段中扫描 GenericTypeRef
        std::vector<std::string> tparams = decl.typeParams;
        if (tparams.empty()) {
            for (const auto& [name, type] : rec->fields) {
                if (type && dynamic_cast<const GenericTypeRef*>(type.get())) {
                    tparams.push_back(dynamic_cast<const GenericTypeRef*>(type.get())->name);
                }
            }
        }
        genRecordStruct(h, cpp, decl.name, *rec, tparams);
        // 记录模板参数表（供后续 genLetStmt 等跳过模板类型的 canonicalName）
        if (!tparams.empty())
            C.types.typeAliasTemplateParams_[decl.name] = tparams;
        return;
    }

    // 其他类型（函数类型、联合类型、命名类型）→ 生成 C++ using 别名
    const std::string mappedType = C.typeSys->mapType(*decl.type);

    // 注册类型名（使后续代码生成知晓该类型的存在）
    C.typeSys->registerTypeName(decl.name, false); // 函数/联合/命名类型默认非堆对象

    // 收集泛型参数：优先用 decl.typeParams，否则从类型内部扫描 GenericTypeRef
    std::vector<std::string> tparams = decl.typeParams;
    if (tparams.empty()) {
        std::set<std::string> tpSet;
        C.typeSys->collectTParams(*decl.type, tpSet);
        tparams.assign(tpSet.begin(), tpSet.end());
    }

    // 记录类型别名的模板参数（供后续 funSignature 生成 Name<T,U> 形式的返回类型）
    if (!tparams.empty())
        C.types.typeAliasTemplateParams_[decl.name] = tparams;

    // 模板前缀
    if (!tparams.empty()) {
        h << "template<";
        for (size_t i = 0; i < tparams.size(); ++i) {
            if (i > 0) h << ", ";
            h << "typename " << tparams[i];
        }
        h << ">\n";
    }
    h << "using " << decl.name << " = " << mappedType << ";\n\n";
}

void CgDeclEmitter::genRecordStruct(std::ostream& h, std::ostream& cpp,
                                     const std::string& name,
                                     const RecordType& body,
                                     const std::vector<std::string>& tparams) {
    // 模板前缀
    std::string tprefix;
    if (!tparams.empty()) {
        tprefix = "template<";
        for (size_t i = 0; i < tparams.size(); ++i) {
            if (i > 0) tprefix += ", ";
            tprefix += "typename " + tparams[i];
        }
        tprefix += ">\n";
    }

    h << tprefix << "struct " << name << " : aura_rt::GcObject {\n";

    std::vector<std::string> ptrFields;
    std::vector<std::string> deferredPtrFields;   // #54：未绑定泛型字段（val: T），desc 延迟判定
    std::vector<std::string> anyFields;           // feature-21 P8（D13）：Any 字段（槽起始偏移）
    std::set<std::string> fieldNames;

    for (auto& f : body.fields) {
        std::string cppType = f.type ? C.typeSys->mapType(*f.type) : "???";
        h << "  " << cppType << " " << meta::AuraNames::safeName(f.name) << ";\n";
        fieldNames.insert(f.name);

        // 检测 GC 指针字段：任何映射后以 * 结尾的 C++ 类型都是堆对象指针
        // 包括 NamedType（如 User*）、ListType（如 Array<T>*）、GcString* 等
        if (!cppType.empty() && cppType.back() == '*') {
            ptrFields.push_back(meta::AuraNames::safeName(f.name));
        } else if (C.typeSys->isIfaceViewTypeName(cppType)) {
            // 接口视图字段（值类型，非 * 结尾）：注册 self 子偏移
            // 格式 "field+ViewType"，genTypeDescriptor 展开为
            // offsetof(Self, field) + offsetof(ViewType, self)
            ptrFields.push_back(meta::AuraNames::safeName(f.name) + "+" + cppType);
        } else if (cppType == "aura_rt::reflect::Any") {
            // feature-21 P8（D13）：record 含 Any 字段 ⇒ 进 anySlotOffsets（**字段起始**偏移），
            //   扫描按 Any::kind 判断（I64/F64 的 v.p 位模式不得当指针解引用）。
            //   ⚠️ 不再编码 "f+Any#v.p"（补批 3 前的实现：offsetof(Rec,f)+offsetof(Any,v.p)
            //   是 v.p 子偏移，GC 无条件解引用 ⇒ 0xC0000005）。
            anyFields.push_back(meta::AuraNames::safeName(f.name));
        } else if (std::ranges::find(tparams, cppType) != tparams.end()) {
            // #54：未绑定泛型字段（val: T / val: <T>）→ mapType 产物为裸名（genRecordStruct
            // 上下文 C.types.ifaceTypeMap_/C.syms.defaultArgMaterializedTypes_ 为空，mapType 对泛型字段
            // 无论 NamedType 裸 T 还是 GenericTypeRef <T> 均返回裸名 T）。判定用
            // 「cppType ∈ tparams」而非 dynamic_cast<GenericTypeRef*>——TypeParser.cpp:29-39
            // 实证仅 `<T>` 语法产 GenericTypeRef，裸 T 是 NamedType，AST 判定恒 false。
            // 此类字段实例化后可能是 GC 指针（string/record/列表）——desc 生成时必须
            // if constexpr 延迟判定（per-instantiation），否则 Box<T>::_desc ptrFieldCount=0
            // → GC mark 不追踪/compact 不更新 → 悬垂 0xC0000005。条目格式 "name|cppType"。
            deferredPtrFields.push_back(meta::AuraNames::safeName(f.name) + "|" + cppType);
        }
    }

    // feature-21 P8（B1）：登记声明体 + 字段投影（Aura 名 / GC 指针性）。
    //   isGcPointer 判据 = 与下方 ptrFields 同源（mapType 产物以 '*' 结尾）；
    //   接口视图（值类型含 self）**不算** GC 指针字段（is_gc_pointer=false，由 desc 子偏移管）。
    //   ⚠️ 文档原在 genRecordStruct 内构造一次性 `MetaTypeRec`，实际落成 `C.types.recordFieldsOf_`
    //      成员（与 change.md 1.7 的「为避免构造一次性 MetaTypeRec」注记一致）。
    C.types.recordBodyOf_[name] = &body;
    {
        std::vector<FieldRec> fields;
        fields.reserve(body.fields.size());
        for (auto& f : body.fields) {
            FieldRec fr;
            fr.name = f.name;
            fr.typeName = f.type ? auraTypeNameOf(*f.type) : std::string();
            const std::string ct = f.type ? C.typeSys->mapType(*f.type) : std::string();
            fr.isGcPointer = !ct.empty() && ct.back() == '*';
            fields.push_back(std::move(fr));
        }
        C.types.recordFieldsOf_[name] = std::move(fields);
    }

    C.types.structFieldNames_[name] = fieldNames;

    emitPendingMethodDecls(h, name, fieldNames);   // 行为逐字等价（helper = 上面整段原样搬出）

    h << "\n  static const aura_rt::TypeDescriptor _desc;\n";
    h << "};\n\n";

    // 模板类型的 _desc 必须在头文件中实例化（跨模块链接需要）
    CgTypeSystem::genTypeDescriptor(tparams.empty() ? cpp : h, name, tparams, ptrFields, deferredPtrFields, anyFields);
}

// ============================================================
// 方法声明内嵌（record struct 与 enum 壳共用；change.md §4.4-⑪ 改动 5）
//   - 搬出源 = genRecordStruct 内原「收集此类型的所有方法声明并嵌入 struct 内部」整段
//     （语义零变化，仅把 `if (md.receiverType == name)` 体改成 `continue` 守卫）；
//   - 🔴 唯一新增（硬约束 (d)）：enum 壳接收者是**值语义** ⇒ 类内声明末尾追加 ` const`
//     （否则在 `static const Color Red;` 上调方法生成 `Color::Red.hex()` ⇒
//      "passing 'const Color' as 'this' argument discards qualifiers" ⇒ 坏 C++）。
//     判据 = `C.types.enumTypes_`（窄守卫，仅 enum；**不得**用 isValueType，见 CodeGen.h 成员注释）。
//   - `_fun` 改名对 enum 壳**不适用**（壳保留名冲突走生成期报错，见 DeclEnum.cpp 的
//     checkShellMemberNameConflicts）——此处的 `fieldNames` 对壳恒为空集。
// ============================================================
void CgDeclEmitter::emitPendingMethodDecls(std::ostream& h, const std::string& recvName,
                                           const std::set<std::string>& fieldNames) {
    const bool isEnumRecv = C.types.enumTypes_.contains(recvName);
    for (auto& md : C.types.pendingMethods_) {
        if (md.receiverType != recvName) continue;
        // 检测方法名与字段名冲突（C++ 不允许同名成员函数与成员变量）
        std::string cppMethodName = meta::AuraNames::safeName(md.methodName);
        if (fieldNames.contains(cppMethodName))
            cppMethodName += "_fun";
        // bug-07：方法自身裸泛型（非 receiver 泛型，如 apply(f: fun(U)->U) 的 U）
        // → 类内函数模板声明 template<...> 前缀（与定义侧 genMethodDecl 对齐）；
        // receiver 泛型（Box<T> 的 T）已在 struct 模板作用域内，无需重复声明。
        if (!md.templateParams.empty()) {
            h << "  template<";
            for (size_t tp = 0; tp < md.templateParams.size(); ++tp) {
                if (tp > 0) h << ", ";
                h << "typename " << md.templateParams[tp];
            }
            h << ">\n";
        }
        h << "  " << md.returnTypeStr << " " << cppMethodName << "(";
        for (size_t i = 0; i < md.paramTypes.size(); ++i) {
            if (i > 0) h << ", ";
            h << md.paramTypes[i] << " " << meta::AuraNames::safeName(md.paramNames[i]);
        }
        h << (isEnumRecv ? ") const;\n" : ");\n");     // ★ 唯一新增（硬约束 (d)）
    }
}

// ============================================================
// 接口声明 → 值视图结构体 + XFunc GC 化（P1 全接口去虚化）
// ============================================================

bool CgDeclEmitter::ifaceMethodHasFreeGeneric(const InterfaceDecl& iface,
                                              const InterfaceMethodSig& m) const {
    std::set<std::string> sigGen;
    for (auto& p : m.params)
        if (p.type) C.typeSys->collectTParams(*p.type, sigGen);
    if (m.returnType) C.typeSys->collectTParams(*m.returnType, sigGen);
    return std::ranges::any_of(sigGen, [&](const auto& g) {
        return std::ranges::find(iface.typeParams, g) == iface.typeParams.end();
    });
}

// bug-117（D2）：单点判据 —— 该接口是否会生成「闭包适配器」`<Iface>Func`（含 `view()`）。
//   `view()` 的函数体是 `return { &<Iface>Func::<m>Fn, o };`，其正确性**要求**接口视图的
//   前两个成员恒为 `{ 该方法的 Fn 字段, self }`。只有**纯虚单方法**满足：
//     · 默认方法（`defaultBody`）不占 Fn 字段（DeclGen.cpp 生成布局时的 `continue`）⇒
//       `self` 反而成了第一个成员 ⇒ 聚合初始化必然 `could not convert`；
//     · `CppBridge` 方法根本不生成成员函数（类型无法在 C++ 表达）⇒ 无 Fn 字段；
//     · 含自由裸泛型签名 ⇒ view 的返回类型无法用 C++ 表达。
//   泛型接口整体不生成（`Func` 无类型参数可绑定）。
bool CgDeclEmitter::ifaceHasClosureAdapter(const InterfaceDecl& decl) const {
    if (!decl.typeParams.empty()) return false;
    if (decl.methods.size() != 1) return false;
    const InterfaceMethodSig& m = decl.methods[0];
    if (m.defaultBody) return false;                                             // 默认方法：无 Fn 字段
    if (m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge) return false;     // 桥接：不生成成员
    if (ifaceMethodHasFreeGeneric(decl, m)) return false;                        // 自由裸泛型：无法表达
    return true;
}

void CgDeclEmitter::genInterfaceDecl(std::ostream& h,
                                      const InterfaceDecl& decl) {
    std::string name = decl.name;

    // feature-24 批 4：接口方法形参表（methodParamCppTypes_ / methodInterfaceParams_）的
    //   注册已收敛到 CgModuleEnv::initFromSummary（本地接口/内置接口/导入接口统一派生）。

    // 内置接口：C++ 形态来自 runtime 公共头，不在此生成视图
    //（避免与 runtime 的定义重复/冲突）。
    //   - Iterator<T>    → runtime/builtin/iterator.h（aura_rt::Iterator<T>）
    //   - Stringer       → runtime/builtin/interfaces.h（aura_rt::Stringer）
    //   - Comparable<T>  → runtime/builtin/interfaces.h（aura_rt::Comparable<T>）
    // interfaces.aurai 中的声明仅供 Sema（方法签名），record impl 适配器走
    // genIfaceAdapter（基类名带 aura_rt:: 前缀，见其 baseType 计算）。
    //
    // bug-85（方案 B3）：此前仅 Iterator 走 runtime，Stringer/Comparable 逐模块生成。
    // 显式同 module 名（C0 D12）使多文件共享同一产物 namespace 时，逐模块生成的
    // 同名视图落在同一 namespace → redefinition。三者统一移入 runtime 公共头后，
    // 产物不再含内置接口视图定义，共享 namespace 内不再有该符号。
    if (name == "Iterator" || name == "Stringer" || name == "Comparable") return;

    // 接口视图结构体引用用户 record（Wrapper* / Transform<T>*），而 record struct 完整
    // 定义在第三遍 B 才生成 → 此处输出 C++ 前向声明（problem.txt「接口声明中引用后置
    // 类型」CodeGen 侧：接口方法签名引用后置 record 时视图结构体引用未声明类型）。
    emitIfaceRecordForwardDecls(h, decl);

    // 泛型接口 → 模板视图（template<typename T> struct Comparable { ... }）
    // 方法签名中的泛型引用（GenericTypeRef → "T"）在模板作用域内有效
    std::string tprefix;
    if (!decl.typeParams.empty()) {
        tprefix = "template<";
        for (size_t i = 0; i < decl.typeParams.size(); ++i) {
            if (i > 0) tprefix += ", ";
            tprefix += "typename " + decl.typeParams[i];
        }
        tprefix += ">\n";
    }

    // 1. 值视图结构体（B+W 统一对象模型）：
    //    - 每个纯虚方法 → 无捕获函数指针字段（名 = 方法名 + "Fn"，避免与成员函数名冲突）
    //      + 转发成员函数（内部调用函数指针，首参 self）
    //    - 默认方法 → 视图内普通成员函数，体内经 ctx().receiverName="self" 映射 this，
    //      转发调用本视图的纯虚转发成员（完全复用现有 genBlock 翻译）
    //    - CppBridge（返回类型含未绑定 U，无法在 C++ 表达）→ 不生成
    h << tprefix << "struct " << name << " {\n";
    // 1a. 函数指针字段（仅纯虚方法；默认方法不占 Fn 字段，由视图内默认方法体承接）
    for (auto& m : decl.methods) {
        // bug-07：含自由裸泛型签名（fun(U)->U 的 U 非接口泛型）→ C++ 视图无法表达
        // std::function<U(U)>（'U' was not declared），跳过生成（record 直调不受影响）
        if (m.defaultBody || m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge
            || ifaceMethodHasFreeGeneric(decl, m)) continue;
        std::string retType = m.returnType ? C.typeSys->mapType(*m.returnType) : "void";
        if (retType == "aura_rt::NoneType") retType = "void";   // #33：接口方法 None→void（对齐 genMethodDecl M1）
        h << "  " << retType << " (*" << m.name << "Fn)(aura_rt::GcObject* self";
        for (const auto & param : m.params) {
            h << ", " << (param.type ? C.typeSys->mapType(*param.type) : "auto");
        }
        h << ") = nullptr;\n";
    }
    h << "  aura_rt::GcObject* self = nullptr;\n";
    // 1b. 成员函数（纯虚转发 / 默认方法体）
    for (auto& m : decl.methods) {
        // bug-07：含自由裸泛型签名 → 无 Fn 字段，跳过成员函数（防引用不存在的 Fn）
        if (m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge
            || ifaceMethodHasFreeGeneric(decl, m)) continue;
        std::string retType = m.returnType ? C.typeSys->mapType(*m.returnType) : "void";
        if (retType == "aura_rt::NoneType") retType = "void";   // #33：接口方法 None→void（对齐 genMethodDecl M1）
        if (m.defaultBody) {
            // bug-117（D1）：帧守卫**必须**在成员函数体 `{` 之后构造（见下方 `) {` 后）。
            //   原位置就在这里（签名之前）⇒ `aura_rt::RootFrame _rf_0;` 被写进 **struct
            //   成员区** ⇒ 接口视图含不可拷贝的 RootFrame 成员 ⇒ 默认方法体内
            //   `I self_view = *this;` 报 `use of deleted function 'I::I(const I&)'`，
            //   且 `{Fn..., self}` 聚合初始化对不上（`could not convert '{&Fn, o}'`）。
            //   与 DeclFun.cpp:217-220 的既有契约同源：先写签名 + `{`，再 FrameIdGuard。
            // 默认方法：体内 Aura 代码（self.xxx(...)）经 genBlock 翻译为 this->xxx(...)
            // feature-12 批次 3 · 5.1b（2026-09-16）：**接口默认方法体内 sync 合法化**。
            // 接口默认方法在视图 struct 内是普通成员函数（非协程），但 `sync` 的产物含
            // `co_await _sync.wait_all()` → 非协程函数里非法（g++ 报 "unable to find the
            // promise type"）。故按与具名函数/方法**同源**的 CoroScanner 判据决定是否
            // 协程化：含 sync/spawn 挂起点 → 签名改 `aura_rt::task<R>`，体内 return 变
            // co_return，调用点 co_await 解包（登记见 CodeGen.cpp 的固定点迭代）。
            // feature-24 批 5（A1/§2）：接口默认方法协程事实来自 summary（CoroAnalysis 写）；
            //   不再用旧 decideCoro 固定点重算。
            bool ifaceCoro = C.env->isCoroutineMethod(decl.name, m.name);
            std::string retTypeActual = ifaceCoro ? ("aura_rt::task<" + retType + ">") : retType;
            h << "  " << retTypeActual << " " << m.name << "(";
            for (size_t i = 0; i < m.params.size(); ++i) {
                if (i > 0) h << ", ";
                h << (m.params[i].type ? C.typeSys->mapType(*m.params[i].type) : "auto")
                  << " " << meta::AuraNames::safeName(m.params[i].name);
            }
            h << ") {\n";
            // bug-117（D1）：帧守卫在**函数体 `{` 之后**构造 ⇒ `_rf_<id>` 是方法体局部变量，
            //   接口视图 struct 不再含 RootFrame 成员（恢复可复制 + 布局回到 `{Fn..., self}`）。
            FrameIdGuard _fg(C, h);
            // feature-12 批次 3（5.1）：接口默认方法 receiver 迁移。
            // 接口视图 this 是【栈上值类型】{fnPtr, self}，不能作 `T*` 指针槽
            //（闭包逃逸即悬垂）。故：
            //   ① 生成本地视图副本 + ViewRoot（self 经 GcRootHandle 保活/重定位）；
            //   ② 设 ctx().receiverCppType = 接口名（裸名/泛型裸名，见 TypeMap
            //      isIfaceViewTypeName 的 `in<` 前缀判定），使闭包分流走 CallableObj
            //      路径、cap_recv 走【视图值槽】（槽按值存整个视图，desc 复合偏移
            //      + sizeof(void*) 追踪 self）；
            //   ③ 设 ctx().methodThisHandle 指向 ViewRoot，与 receiverThisSourceExpr()
            //      同源（恒产出 `_self_root.get()` —— 视图值语义，非指针）。
            // ⚠️ ViewRoot 声明在方法体最外层作用域（与 genMethodDecl 的 `_this` 同级）。
            std::string selfViewVar = "self_view_" + m.name;
            h << "  " << name << " " << selfViewVar << " = *this;\n";
            h << "  aura_rt::ViewRoot<" << name << "> _self_root(" << selfViewVar << ");\n";
            // 视图副本经 ViewRoot 持有：this->xxx 直调改走 _self_root.get().xxx
            //（genIdentifier 的 receiver 分支按 ctx().methodThisHandle 产出
            //  `_self_root.get()`；成员函数调用路径同源见 receiverThisSourceExpr）
            // feature-15 S1/S3a-5：接口默认方法体的函数体上下文（修 H6/H7）。
            // ⚠️ ctx 对象必须**先于**三件套赋值声明（原写法是先存成员再设，无法直接用
            //    ich）⇒ 声明从下方（原 352 行）上移到这里。receiver 三件套直接写本入口
            //    的 ctx ⇒ 原来的「保存成员 → 设 → 恢复成员」三元组整组删除（ich 是函数
            //    局部对象，作用域结束自然恢复；Guard 只负责压栈）。
            FunctionGenContext ich;
    FunctionGenContext& c = ich;   // 终态 A：接口默认方法入口的上下文引用
            ich.isCoroutine = ifaceCoro;
            fillReturnCtx(m.returnType.get(), retType, ich, /*allowAstFallback=*/true);
            ich.receiverName     = "self";
            ich.receiverCppType  = name;
            ich.methodThisHandle = "_self_root";
            C.syms.viewRootVarNames_.insert("self");
            C.syms.viewRootTypes_["self"] = name;
            // bug-84（B6）：接口默认方法体的「方法体氛围」补齐 —— 形参含 io 时置
            // C.fn.ioInScope_（与 genMethodDecl 的 DeclFun.cpp:684 同款）。此前该分支从不
            // 设置 ⇒ 体内 spawn 报 "spawn requires an 'io' variable"（明明形参就有 io）。
            // 作用域仅覆盖本默认方法体：genBlock 之后立即复位。
            // feature-15 终态 A：无 Guard —— c 绑定 ich（栈上局部对象）。
            // feature-15 S1（S1-0 新发现）：接口默认方法形参的值类型身份登记
            for (const auto& p : m.params) registerParamTracking(p);
            const bool savedIoInScope = C.fn.ioInScope_;
            for (const auto& p : m.params)
                if (p.name == "io") C.fn.ioInScope_ = true;
            // bug-184：接口默认方法体的 C++ 名作用域。
            //   ⚠️ 本入口**不经** genMethodDecl/genConstructor ⇒ 原先没有任何命名层，
            //      体内的 `let` 会登记到**全局层**且永久残留。H5 实测：`P.run` 的
            //      `let t = 1` 残留后，随后生成的 `f` 的 `let t` 被误判为冲突并改名
            //      `t_1`（产物漂移 md5 H5）。故此处显式开一层，形参（含 self）保留原名。
            CgNameScopeGuard cgIfaceScope(C);
            C.nameScopes->registerCgName("self");
            for (const auto& cgp : m.params) C.nameScopes->registerCgName(cgp.name);
            C.stmts->genBlock(h, *m.defaultBody, /*isCoroutine=*/ifaceCoro, c);
            C.fn.ioInScope_ = savedIoInScope;
            C.syms.viewRootVarNames_.erase("self");
            C.syms.viewRootTypes_.erase("self");
            // 清理方法体生成残留的变量跟踪状态（与 genMethodDecl 末尾一致）
            clearVarTrackingState();
            h << "  }\n";
        } else {
            // 纯虚方法：转发成员 → 函数指针
            h << "  " << retType << " " << m.name << "(";
            for (size_t i = 0; i < m.params.size(); ++i) {
                if (i > 0) h << ", ";
                h << (m.params[i].type ? C.typeSys->mapType(*m.params[i].type) : "auto")
                  << " " << meta::AuraNames::safeName(m.params[i].name);
            }
            h << ") { return " << m.name << "Fn(self";
            for (const auto & param : m.params) {
                h << ", " << meta::AuraNames::safeName(param.name);
            }
            h << "); }\n";
        }
    }
    h << "};\n\n";

    // ============================================================
    // 批 10（bug-192，L1）：视图的 GC 装箱容器 `<View>Box`。
    //
    // **为什么需要**：erased thunk 的 `CallArg` 只有 I64/F64/Ptr/Nonev/Inline 五槽，
    //   而视图是 **C++ 值类型**（{ 方法Fn..., GcObject* self }，不继承 GcObject）：
    //     · 进 Ptr 槽 ⇒ `static_cast<GcObject*>(视图值)` 坏 C++
    //       （实测 `b171_iface_direct.cpp: invalid 'static_cast' from type 'Node' to
    //        'aura_rt::GcObject*'`）；
    //     · 进 Inline 槽 ⇒ 只有 16B，而 2 个 Fn + self 已 24B（方法数一多必爆）。
    //   ⇒ 堆装箱。
    //
    // **为什么由 CodeGen 生成、而不是 runtime 模板特化**：`View` 是 CodeGen 为每个接口
    //   造的用户 TU 类型，runtime 预知不了它 ⇒ 写不出 `GcPtrLayout<IfaceViewBox<View>>`
    //   的特化。（本批按业主指令走「CodeGen 直接生成具体 struct」，连 runtime 模板都不加
    //   —— 与 plan 里「runtime 放模板 + CodeGen 生成 desc 特化」相比少一层间接，语义等价。）
    //
    // **desc 为什么只有一条偏移**：视图的 GC 指针**只有 self 一个**（`Fn` 字段是裸函数
    //   指针、不是 GC 指针）；且 self 恒为视图**最后一个**字段（上方 `:316` 的生成契约，
    //   本批红线 3 不许动）。offsetof 用「复合偏移」= box 里 v 的位置 + 视图里 self 的位置。
    //
    // **空接口 / 含自由泛型方法的接口**：视图只有 self（Fn 全跳过）⇒ `_o` 仍是一条 self，
    //   形状不变（审查报告特意点的两个边界）。
    //
    // ⚠️ 与 adapter 的 desc()（`genIfaceAdapter` / `genIfaceAdapterFromSemType`）同款形状：
    //   `{ sizeof, ptrFieldCount, offsets, 0, nullptr, 0, nullptr, nullptr }`。
    // ⚠️ 泛型接口：视图是模板 ⇒ box 也是模板（`tprefix` 同源），实例化时 `ComparableBox<P*>`。
    // ⚠️ 跨模块接口：视图 struct 生成在依赖模块的 header 里 ⇒ box 也自动跟着在那里，
    //   导入方按 `aura_mod_x::ShapeBox` 引用（`ifaceViewBoxName` 机械推导保证一致）。
    // ============================================================
    {
        const std::string boxName = name + "Box";
        // bug-200（批 17）：泛型接口的 box 是**模板**（`tprefix` 非空），其成员类型与
        //   `offsetof` 的类型名都**必须带上自己的模板实参**。
        //   修前：`Cmp v;` / `offsetof(Cmp, self)` ⇒ g++ `invalid use of template-name 'Cmp'
        //   without an argument list`（`n5_impl_concrete_arg` 实测；注意那时的「rc=0」是假绿——
        //   `aurac --cpp X.cpp` 不带 `-o` 只生成 C++、不调 g++）。
        //   修后：`Cmp<T> v;` / `offsetof(Cmp<T>, self)`。
        //   📐 与 runtime 侧 `builtin/interfaces.h:171-175` 的 `ComparableBox` 逐字同款
        //     （那里注释已明说「`offsetof(Comparable<T>, self)` 是**依赖类型**上的偏移
        //      ⇒ 延到实例化期求值，与 `iterator.h:149` 同款」）⇒ 不是新发明。
        //   ⚠️ 实参就是 box 自己的模板形参名 —— box 的 `tprefix` 与视图共用
        //     `decl.typeParams`，所以直接复用这组名字（不可能出现「形参名不同」的情况）。
        //   ⚠️ 非泛型接口：`targs` 为空 ⇒ 产物与修前**逐字一致**。
        std::string targs;
        if (!decl.typeParams.empty()) {
            targs = "<";
            for (size_t i = 0; i < decl.typeParams.size(); ++i) {
                if (i > 0) targs += ", ";
                targs += decl.typeParams[i];
            }
            targs += ">";
        }
        h << tprefix << "struct " << boxName << " final : aura_rt::GcObject {\n";
        h << "  " << name << targs << " v;\n";
        h << "  static const aura_rt::TypeDescriptor& desc() {\n";
        h << "    static const size_t _o[] = { offsetof(" << boxName << ", v) + offsetof("
          << name << targs << ", self) };\n";
        h << "    static const aura_rt::TypeDescriptor d = { sizeof(" << boxName
          << "), 1, _o, 0, nullptr, 0, nullptr, nullptr };\n";
        h << "    return d;\n";
        h << "  }\n";
        h << "};\n\n";
    }

    // 2. 闭包适配器（XFunc）——仅**纯虚单方法**接口（泛型接口无类型参数可绑定）
    // bug-117（D2）：条件由 `ifaceHasClosureAdapter()` 单点给出（含「默认方法不收」）。
    //   默认方法接口的 `view()` 返回 `{ &fFn, o }` 与 `{ self }` 布局错配 ⇒ 整个 TU 编不过。
    //   ⚠️ 残留缺口：「默认方法接口 + 闭包实参」形态仍会发 `<Iface>Func::view(...)`
    //   （ExprCall.cpp:570），修复后变成「`<Iface>Func` 未声明」—— 见 issues/bugs/bug-139。
    // feature-06（阶段 B，B3b）：收敛为 CallableObj 派生接线。闭包实参（GC 堆
    // CallableObj 派生，捕获槽 desc 追踪）直接作视图 self——适配器仅需静态转发：
    //   <iface>Fn(GcObject* self, args) → static_cast<CallableObj<Ret,Params...>*>
    //     (self)->invoke(self, args...)
    // 捕获 GC 可见性由闭包自身 desc 保证（替代旧 std::function 成员 + desc 0 追踪
    // 盲区——feature-06 §1 痛点 3）。view() 从基指针构造视图，调用点零额外分配。
    if (ifaceHasClosureAdapter(decl)) {
        auto& m = decl.methods[0];
        std::string retType = m.returnType ? C.typeSys->mapType(*m.returnType) : "void";
        if (retType == "aura_rt::NoneType") retType = "void";   // #33：接口方法 None→void（对齐 genMethodDecl M1）
        // 接口方法签名 → CallableObj<Ret, Params...>（与闭包生成路径同源映射）
        std::string base = "aura_rt::CallableObj<" + retType;
        std::string fnParams;    // 转发函数形参（含 self）
        std::string argNames;    // 转发实参名（invoke 调用）
        fnParams = "aura_rt::GcObject* self";
        for (size_t i = 0; i < m.params.size(); ++i) {
            base += ", ";
            fnParams += ", ";
            if (i > 0) argNames += ", ";
            std::string pt = m.params[i].type ? C.typeSys->mapType(*m.params[i].type) : "auto";
            base += pt;
            fnParams += pt + " " + meta::AuraNames::safeName(m.params[i].name);
            argNames += meta::AuraNames::safeName(m.params[i].name);
        }
        base += '>';
        h << "struct " << name << "Func final : " << base << " {\n";
        h << "  static " << retType << " " << m.name << "Fn(" << fnParams << ") {\n";
        h << "    auto* __c = static_cast<" << base << "*>(self);\n";
        h << "    return __c->invoke(__c" << (argNames.empty() ? "" : ", " + argNames)
          << ");\n";
        h << "  }\n";
        h << "  static " << name << " view(" << base << "* o) {\n";
        h << "    return { &" << name << "Func::" << m.name << "Fn, o };\n";
        h << "  }\n";
        h << "};\n\n";
    }
}

// ============================================================
// 接口视图引用的用户 record C++ 前向声明
// ============================================================
// 接口视图结构体（genInterfaceDecl）在第三遍 A 生成，而用户 record struct 完整定义在
// 第三遍 B 才输出——接口方法签名引用后置 record（如 interface Getter { get() -> Wrapper }
// 且 Wrapper 声明在接口之后）时，视图结构体/闭包适配器的 `Wrapper*` 引用未声明类型 →
// g++ 'Wrapper' was not declared。此处递归收集签名引用的用户堆 record（C.types.registeredTypes_
// 命中且为堆；排除接口名/内置类型），输出 C++ 前向声明（指针引用只需前向声明）。
// 泛型 record（Transform<T>）输出模板前向声明，参数列表取自 C.types.typeAliasTemplateParams_。
void CgDeclEmitter::emitIfaceRecordForwardDecls(std::ostream& h,
                                                const InterfaceDecl& decl) {
    std::set<std::string> emitted;
    auto emitFwd = [&](const TypeExpr* t, auto&& self) -> void {
        if (!t) return;
        if (auto* n = dynamic_cast<const NamedType*>(t)) {
            // 用户堆 record 才需前向声明（C.types.registeredTypes_ true）；接口名/内置类型/
            // 非 record 别名（isHeap false）跳过；跨模块（命名空间限定）暂不处理
            auto rt = C.types.registeredTypes_.find(n->name);
            if (n->namespacePrefix.empty() && rt != C.types.registeredTypes_.end() && rt->second
                && !C.types.interfaceNames_.contains(n->name) && emitted.insert(n->name).second) {
                auto tp = C.types.typeAliasTemplateParams_.find(n->name);
                if (tp != C.types.typeAliasTemplateParams_.end() && !tp->second.empty()) {
                    h << "template<";
                    for (size_t i = 0; i < tp->second.size(); ++i) {
                        if (i > 0) h << ", ";
                        h << "typename " << tp->second[i];
                    }
                    h << ">\nstruct " << n->name << ";\n";
                } else {
                    h << "struct " << n->name << ";\n";
                }
            }
            for (auto& a : n->typeArgs)
                if (a) self(a.get(), self);
            return;
        }
        if (auto* l = dynamic_cast<const ListType*>(t)) {
            self(l->elementType.get(), self);
            return;
        }
        if (auto* r = dynamic_cast<const RecordType*>(t)) {
            for (auto& f : r->fields)
                if (f.type) self(f.type.get(), self);
            return;
        }
        if (auto* u = dynamic_cast<const UnionType*>(t)) {
            for (auto& v : u->types)
                if (v) self(v.get(), self);
            return;
        }
        if (auto* fn = dynamic_cast<const FunctionType*>(t)) {
            for (auto& p : fn->paramTypes)
                if (p) self(p.get(), self);
            self(fn->returnType.get(), self);
            return;
        }
        if (auto* tp2 = dynamic_cast<const TupleTypeExpr*>(t)) {
            for (auto& e : tp2->elementTypes)
                if (e) self(e.get(), self);
        }
    };
    for (auto& m : decl.methods) {
        if (m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge) continue;
        for (auto& p : m.params)
            emitFwd(p.type.get(), emitFwd);
        emitFwd(m.returnType.get(), emitFwd);
    }
}

// ============================================================
// A2（bug 5.1，2026-12-14）：**适配器引用 trait**（AdapterRef）发射 + 方法面判据
// ------------------------------------------------------------
// 设计见 `CodeGen.h` 的声明处注释（三段式：主模板 / 按 record 特化 / 同名静态转发成员）。
// 这里只管**产物文本**，两个函数共用一套（AST 版适配器、SemType 版适配器、Iterator 特判）。
// ============================================================
std::string CgDeclEmitter::adapterRefIfaceBare(std::string_view iface) {
    std::size_t pos = 0;
    const std::size_t dot = iface.rfind('.');
    const std::size_t colon = iface.rfind("::");
    if (dot != std::string_view::npos) pos = dot + 1;
    if (colon != std::string_view::npos && colon + 2 > pos) pos = colon + 2;
    return std::string(iface.substr(pos));
}

void CgDeclEmitter::emitIfaceAdapterRefTrait(
        std::ostream& h, const std::string& ifaceName, const std::string& recCpp,
        const std::string& adapterName, const std::vector<std::string>& implMethods) {
    // feature-24 批 3.5（裁定 ①）：限定 bound 归一为裸名（别名 import 的局部 impl 适配器
    //   在生成 SemType 版时 `iface.name` 是源码限定名 `lib.Shape`）→ trait 名/集合/回退
    //   比较都按裸名；未限定 bound 恒等（产物不变）。
    // bug-220（2026-12-20）：gate/主模板/trait 名改按**接口身份**——
    //   `adapterRefNeededIfaces_` 的键 = `C.env->ifaceIdentityKey(ifaceName)`；同裸名
    //   不同模块接口（`a.Shape` / `b.Shape`）互不吞并、各自只在本 TU 被 where 引用时发射；
    //   裸名冲突（needed 同裸名身份 ≥2）时 trait 名经 `adapterRefTraitName` 加模块消歧段
    //   （无冲突保持 `ShapeAdapterRef` 原名，产物零漂移）。
    const std::string ifaceKey = C.env->ifaceIdentityKey(ifaceName);
    // 🔴 按需发射（见 `CodeGen.h` 的 `C.types.adapterRefNeededIfaces_`）：程序里没有泛型 `where`
    //    引用该接口 ⇒ 一行都不发 ⇒ 既有产物逐字不变（md5 红线）。
    if (!C.types.adapterRefNeededIfaces_.contains(ifaceKey)) return;
    const std::string traitName = adapterRefTraitName(ifaceName);
    // 🔴 主模板**每个接口身份只发一次**（同一接口可有多个 record 实现 ⇒ 多个特化、一个主模板）。
    //    集合同时是调用点的回退门槛（未发过的接口 ⇒ 泛型体内仍按成员调用）。
    if (C.types.adapterRefIfaceEmitted_.insert(ifaceKey).second)
        h << "template<class R> struct " << traitName << ";\n";
    h << "template<> struct " << traitName << "<" << recCpp << "*> {\n";
    h << "  using type = " << adapterName << ";\n";
    for (const auto& m : implMethods) {
        // 调用点（`genMethodCall`）与适配器 static 成员的 C++ 名：均为 `safeName(方法名) + "Impl"`。
        // ⚠️ 适配器声明侧（下方两处循环）历史实现用的是**裸** `m.name + "Impl"`——对 C++ 关键字
        //    方法名两者不同。转发表按「调用点名 = 转发成员名、被调名 = 适配器实际名」写，两边都命中。
        const std::string callName = meta::AuraNames::safeName(m) + "Impl";
        const std::string implName = m + "Impl";
        // 完美转发：不重复签名（接口方法签名可能来自 AST TypeExpr 或 SemType，两套映射的
        //   结果都在适配器声明里，这里只需把实参照原样传下去）。
        // ⚠️ 空参数包：`(__owner, ...)` 展开成 `(__owner, )` 是语法错 ⇒ 逗号必须写在
        //    pack expansion **内部**（`", static_cast<__A&&>(__a)..."`）。
        h << "  template<class... __A>\n";
        h << "  static auto " << callName << "(" << recCpp << "* __owner, __A&&... __a)\n";
        h << "      -> decltype(" << adapterName << "::" << implName << "(__owner";
        h << ", static_cast<__A&&>(__a)...)) {\n";
        h << "    return " << adapterName << "::" << implName << "(__owner";
        h << ", static_cast<__A&&>(__a)...);\n";
        h << "  }\n";
    }
    h << "};\n\n";
}

bool CgDeclEmitter::ifaceMethodHasAdapterImpl(const std::string& ifaceName,
                                              const std::string& method) const {
    // feature-24 批 3.5（裁定 ①）：限定接口名（`lib.Shape`）先归一为裸名 —— AST 接口
    //   `i->name` 与导出表 `exports->types` 键都是裸名。
    const std::string ifaceBare = adapterRefIfaceBare(ifaceName);
    // bug-215 ①：限定拼写的**模块段**必须参与匹配。旧实现剥成裸名后按 import 声明序找
    //   第一个导出同名接口的模块 ⇒ `impl b.Shape` 的方法被查进 a 模块（a.Shape 无该方法
    //   ⇒ 误判「无适配器方法」），导致 b.Shape 的 `methodImpl` 定义/直调退回旧路径。
    //   这里取最后一个 `.` / `::` 之前的部分（与 adapterRefIfaceBare 同一刀法）；模块段可
    //   匹配 import 的 alias / moduleName / nsName（别名 `a.Shape`、非别名投影
    //   `aura_mod_a.Shape`）。无模块段 = 既有行为（本地 AST 接口 → import 声明序）。
    std::string ifaceMod;
    {
        std::string s = ifaceName;
        if (const size_t lt = s.find('<'); lt != std::string::npos) s = s.substr(0, lt);
        std::size_t sep = std::string::npos;
        if (const auto dot = s.rfind('.'); dot != std::string::npos) sep = dot;
        if (const auto colon = s.rfind("::");
            colon != std::string::npos && (sep == std::string::npos || colon + 1 > sep))
            sep = colon;
        if (sep != std::string::npos) ifaceMod = s.substr(0, sep);
    }
    // ① 本模块 AST 接口（含 BuiltinRegistry 的 auraiInterfaces）。带模块段的拼写只可能
    //    指向导入模块（本地接口无法用模块段限定），跳过本模块接口。
    //    跳过判据与 `genIfaceAdapter` 的 `for (auto& m : iface.methods)` 循环**逐字同源**
    //    （DeclGen.cpp 的 `m.defaultBody || CppBridge || ifaceMethodHasFreeGeneric`）。
    if (ifaceMod.empty()) {
        for (const auto* i : C.types.allIfaces_) {
            if (!i || i->name != ifaceBare) continue;
            for (const auto& m : i->methods) {
                if (m.name != method) continue;
                if (m.defaultBody || m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge
                    || ifaceMethodHasFreeGeneric(*i, m))
                    return false;
                return true;
            }
            return false;   // 接口命中但方法不在其方法表
        }
    }
    // ② 导入接口（`genIfaceAdapterFromSemType` 的产物面）：跳过判据同源（hasDefault / hasCppImpl）。
    //   feature-24 批 4：查导入 summary 的 Interface TypeFact + MethodFact（替代旧
    //   `exports->types` 的 InterfaceSemType 条目）。
    for (const auto& imp : C.mod.imports_) {
        if (imp.isBuiltin) continue;
        // bug-215 ①：带模块段时只认目标 import；裸名维持既有「声明序首个命中」
        if (!ifaceMod.empty()
            && !(imp.alias == ifaceMod || imp.modName == ifaceMod || imp.nsName == ifaceMod))
            continue;
        const meta::TypeFact* tf = C.env->exportedTypeFromPath(imp.path, ifaceBare);
        if (!tf) continue;
        const bool ifaceFact = tf->kind == meta::TypeFact::Kind::Interface
            || (tf->type
                && dynamic_cast<const InterfaceSemType*>(tf->type.get()) != nullptr);
        if (!ifaceFact) continue;
        const meta::ModuleSummary* dm = C.env->summaryOfPath(imp.path);
        if (!dm) return false;
        const meta::MethodFact* mf =
            dm->method(meta::SymbolKey{dm->id.path, ifaceBare}, method);
        if (!mf) return false;
        return !mf->hasDefaultBody && !mf->hasCppImpl;
    }
    return false;
}

void CgDeclEmitter::collectAdapterRefNeeded(const Decl& decl) {
    if (!decl.where) return;
    // target 不筛选：Sema 的 `checkWhereTargets` 已保证 `where` 的 target 是**本声明的
    //   类型形参**（FunDecl/MethodDecl 的 `<T>`）。`Self impl I`（方法 where）也一并收集。
    // feature-24 批 3.5（裁定 ①）：限定 bound（`T impl lib.Shape`）归一为裸名入库。
    // bug-220（2026-12-20）：needed 集合按**接口身份**入库（值 = 裸名，供同裸名冲突判定）；
    //   同裸名不同模块接口互不吞并（`a.Shape` 与 `b.Shape` 各占一个身份键）。
    std::function<void(const Bound&)> walk = [&](const Bound& b) {
        if (b.kind == Bound::Kind::Impl) {
            C.types.adapterRefNeededIfaces_.emplace(C.env->ifaceIdentityKey(b.name),
                                                    adapterRefIfaceBare(b.name));
            return;
        }
        if (b.kind == Bound::Kind::Pack)
            for (const auto& sub : b.pack) walk(sub);
    };
    for (const auto& item : decl.where->items)
        if (item.hasBound) walk(item.bound);
}

// bug-220（2026-12-20）：本 TU 的 AdapterRef trait 名（单一来源 helper）。
//   冲突判据：本 TU needed 集合中「同裸名的接口身份 ≥2」（`a.Shape`+`b.Shape` /
//   本地 `Shape`+`a.Shape` / 非别名 `Shape`+别名 `b.Shape`）⇒ 给这些接口的 trait 名
//   追加模块消歧段（`__<safeName(nsName)>`，与 impl 适配器的 `__<mod>` 段同源）；
//   无冲突恒返回旧名 `ShapeAdapterRef`（既有产物逐字节零漂移）。
std::string CgDeclEmitter::adapterRefTraitName(const std::string& ifaceName) const {
    const std::string ifaceBare = adapterRefIfaceBare(ifaceName);
    std::size_t sameBare = 0;
    for (const auto& [key, bare] : C.types.adapterRefNeededIfaces_) {
        (void)key;
        if (bare == ifaceBare) ++sameBare;
    }
    if (sameBare >= 2) {
        if (std::string seg = C.env->ifaceTraitSegment(ifaceName); !seg.empty())
            return ifaceBare + "AdapterRef" + seg;
    }
    return ifaceBare + "AdapterRef";
}

// ============================================================
// "类型 × 接口"适配器（方案 B：record 保持不动，适配器持值持有根）
// ============================================================

void CgDeclEmitter::genIfaceAdapter(std::ostream& h,
                                    const std::string& recordName,
                                    const InterfaceDecl& iface) {
    // feature-24 批 5（A5）：适配器名统一由 C.env->adapterRef（adapterOwner + 裸名拼接）
    //   给出；解析失败回退旧 `ifaceAdapterCppName`。
    std::string adapterName;
    if (const auto aref = C.env->adapterRef(recordName, iface.name, "", false);
        aref.ownedHere && !aref.cppName.empty())
        adapterName = aref.cppName;
    else
        adapterName = C.env->adapterNameFor(recordName, iface.name).bare;
    // bug-171（2026-12-13）：record 的 C++ 名一律过 `recordCppName`（单源）。
    //   · 本模块 record ⇒ 原样返回（产物逐字不变）；
    //   · 导入 record（171 场景）⇒ `aura_mod_x::Pt`。
    //   ⚠️ 前向声明只对**本模块** record 合法：`struct ns::Type;` 在 C++ 里非法，
    //      跨模块类型由依赖模块的 header 提供（本 header 已 include 它）。
    const std::string recCpp = C.env->recordClassName(meta::AuraNames::safeName(recordName));
    if (recCpp == meta::AuraNames::safeName(recordName))
        h << "struct " << recCpp << ";\n";
    // 适配器可能生成于 record 定义之前（接口 decl 先于 type decl）：
    // 前向声明 record（重复声明无害），保证 GcRootHandle<record*> 成员合法
    // 泛型接口：基类实例化为 Comparable<Point>（类型实参来自 interfaceImplementations_ 收集）
    // 同时构建"泛型形参名 → 具体 C++ 类型"映射（T → Point*），
    // 适配器无模板上下文，方法签名中的泛型引用必须替换为具体类型
    std::map<std::string, std::string> tmap;
    // 内置接口：C++ 形态来自 runtime 公共头，基类名需带 aura_rt:: 命名空间
    //（Iterator<T> → builtin/iterator.h；Stringer / Comparable<T> → builtin/interfaces.h）。
    // 用户接口仍在产物内定义（裸名）。
    std::string baseType =
        (iface.name == "Iterator" || iface.name == "Stringer" || iface.name == "Comparable")
            ? ("aura_rt::" + iface.name) : iface.name;
    if (!iface.typeParams.empty()) {
        // feature-24 批 5（A5）：泛型接口实参改从 ImplFact.implDecl->implTypeArgs 取
        //   （C.env->implTypeArgsOf；adapterOwner 唯一定位声明模块），不再查旧表
        //   interfaceImplementations_。
        const std::vector<std::string> ifaceArgs = C.env->implTypeArgsOf(recordName, iface.name);
        if (!ifaceArgs.empty()) {
            baseType += '<';
            for (size_t i = 0; i < ifaceArgs.size(); ++i) {
                if (i > 0) baseType += ", ";
                baseType += ifaceArgs[i];
                if (i < iface.typeParams.size())
                    tmap[iface.typeParams[i]] = ifaceArgs[i];
            }
            baseType += '>';
        }
    }
    // 接口方法签名类型映射：泛型引用（T）→ 具体实参类型；其余走 mapType
    // 注：接口参数/返回类型中的裸泛型名（如 cmp(other: T) 的 T）由 TypeParser 解析为
    // NamedType 而非 GenericTypeRef，两者都需要查 tmap
    auto mapIfaceType = [&](const TypeExpr* t) -> std::string {
        if (auto* g = dynamic_cast<const GenericTypeRef*>(t)) {
            auto it = tmap.find(g->name);
            if (it != tmap.end()) return it->second;
        }
        if (auto* n = dynamic_cast<const NamedType*>(t)) {
            auto it = tmap.find(n->name);
            if (it != tmap.end()) return it->second;
        }
        std::string r = t ? C.typeSys->mapType(*t) : "auto";
        if (r == "aura_rt::NoneType") r = "void";   // #33：适配器签名 None→void（覆盖返回类型）
        return r;
    };
    // 将 tmap 挂到全局类型映射上下文：mapType/mapGenericRef 递归代换泛型形参名，
    // 使容器/复合类型内嵌 T（Optional<T> / [T] / Iterator<T> / Transform<T> / Box2<T>）
    // 在 getFn 签名中递归实例化（对应 Sema 侧 substitute 在 TypeExpr 层的实现）。
    // 仅本函数作用域内有效（退出前恢复），不影响其余 CodeGen 对 T 的原样输出。
    auto savedTypeMap = std::exchange(C.types.ifaceTypeMap_, tmap);
    // 内置 Iterator：适配器 GC 化（单继承 GcObject），owner 裸指针经 desc 扫描；
    // 视图 {nextFn, self} 分派到 `nextImpl(__owner)`（self 恒为适配器对象起始）
    // bug-171（2026-12-13）：本分支是 Iterator 的**特判**（不走 `iface.methods` 循环），
    //   单轨后 `next()` 的方法体也搬进了 `Adapter::nextImpl` ⇒ 这里必须同步：
    //   ① 出 `nextImpl(Rec* __owner)` 声明（定义由 DeclFun.cpp 的 genMethodDecl 产出）；
    //   ② `nextFn` 只做转发。漏改 ⇒ `nextImpl` 无声明（实测红：
    //      `CodeGen.ImplIteratorRecordElemNextCodegen` + 链接期 undefined）。
    if (iface.name == "Iterator") {
        std::string elem = "int32_t";
        // feature-24 批 5（A5）：Iterator 元素实参取 ImplFact（不再查 interfaceImplementations_）
        if (const auto args = C.env->implTypeArgsOf(recordName, iface.name); !args.empty())
            elem = args[0];
        h << "struct " << adapterName << " final : aura_rt::GcObject {\n";
        h << "  " << recCpp << "* owner;\n";
        h << "  explicit " << adapterName << "(" << recCpp << "* o) : owner(o) {}\n";
        h << "  static aura_rt::Optional<" << elem << ">* nextImpl(" << recCpp
          << "* __owner);\n";
        h << "  static aura_rt::Optional<" << elem << ">* nextFn(aura_rt::GcObject* self) {\n";
        h << "    return " << adapterName << "::nextImpl(static_cast<"
          << adapterName << "*>(self)->owner);\n";
        h << "  }\n";
        h << "  static aura_rt::Iterator<" << elem << "> view(" << adapterName << "* o) {\n";
        h << "    return { &nextFn, o };\n";
        h << "  }\n";
        h << "  static const aura_rt::TypeDescriptor& desc() {\n";
        h << "    static const size_t _o[] = { offsetof(" << adapterName << ", owner) };\n";
        h << "    static const aura_rt::TypeDescriptor d = { sizeof(" << adapterName
          << "), 1, _o, 0, nullptr, 0, nullptr, nullptr };\n";
        h << "    return d;\n";
        h << "  }\n";
        h << "};\n\n";
        // A2（bug 5.1）：泛型 `where { T impl Iterator<...> }` 体内 `x.next()` 的延迟解析面。
        emitIfaceAdapterRefTrait(h, iface.name, recCpp, adapterName, {"next"});
        C.types.ifaceTypeMap_ = std::move(savedTypeMap);
        return;
    }
    // 非 Iterator 接口：适配器 GC 化（单继承 GcObject），owner 裸指针经 desc 扫描；
    // 视图 { 纯虚方法Fn..., self } 分派到 owner->方法(...)
    // 仅非默认/非 CppBridge 方法生成 static Fn（视图结构体中只有纯虚方法占用 Fn 字段）
    std::string viewType = baseType;   // 泛型接口已实例化（如 Comparable<Point*>）
    h << "struct " << adapterName << " final : aura_rt::GcObject {\n";
    h << "  " << recCpp << "* owner;\n";
    h << "  explicit " << adapterName << "(" << recCpp << "* o) : owner(o) {}\n";
    // A2（bug 5.1）：本适配器**确实声明了 `Impl`** 的方法名（trait 转发面与 `adapterImplDeclared_` 同源）。
    std::vector<std::string> refImplMethods;
    for (auto& m : iface.methods) {
        // bug-07：含自由裸泛型签名 → 适配器 static Fn 无法表达 std::function<U(U)>，
        // 跳过生成（接口视图 Fn 字段同样已跳过；record 直调不受影响）
        if (m.defaultBody || m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge
            || ifaceMethodHasFreeGeneric(iface, m)) continue;
        refImplMethods.push_back(m.name);
        std::string retType = m.returnType ? mapIfaceType(m.returnType.get()) : "void";
        // bug-171：**方法体住在 `methodImpl`**（cpp 定义，DeclFun.cpp 的 genMethodDecl 产出）；
        //   header 只出**声明**，`methodFn` 做接口视图的唯一转发。
        //   两入口并存不是双轨：方法体只有一份，`Fn` 只是 `{fn, self}` 视图的接线位。
        std::string params;
        for (const auto & param : m.params)
            params += ", " + mapIfaceType(param.type.get()) + " " + meta::AuraNames::safeName(param.name);
        h << "  static " << retType << " " << m.name << "Impl(" << recCpp << "* __owner"
          << params << ");\n";
        h << "  static " << retType << " " << m.name << "Fn(aura_rt::GcObject* self"
          << params << ") {\n";
        h << "    return " << adapterName << "::" << m.name << "Impl(static_cast<"
          << adapterName << "*>(self)->owner";
        for (size_t i = 0; i < m.params.size(); ++i)
            h << ", " << meta::AuraNames::safeName(m.params[i].name);
        h << ");\n";
        h << "  }\n";
    }
    // view()：聚合初始化，字段顺序 = 纯虚方法 Fn 声明序 + self
    h << "  static " << viewType << " view(" << adapterName << "* o) {\n";
    h << "    return {";
    std::string viewFields;
    for (auto& m : iface.methods) {
        if (m.defaultBody || m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge
            || ifaceMethodHasFreeGeneric(iface, m)) continue;
        if (!viewFields.empty()) viewFields += ", ";
        viewFields += "&" + std::string(m.name) + "Fn";
    }
    h << viewFields << (viewFields.empty() ? "o" : ", o") << " };\n";
    h << "  }\n";
    h << "  static const aura_rt::TypeDescriptor& desc() {\n";
    h << "    static const size_t _o[] = { offsetof(" << adapterName << ", owner) };\n";
    h << "    static const aura_rt::TypeDescriptor d = { sizeof(" << adapterName
      << "), 1, _o, 0, nullptr, 0, nullptr, nullptr };\n";
    h << "    return d;\n";
    h << "  }\n";
    h << "};\n\n";
    // A2（bug 5.1）：泛型 where 体内的适配器延迟解析面（方法面 = 上面实际发过 Impl 的那批）
    emitIfaceAdapterRefTrait(h, iface.name, recCpp, adapterName, refImplMethods);
    C.types.ifaceTypeMap_ = std::move(savedTypeMap);
}

// ============================================================
// bug-170（2026-12-13，外审 BUG-P）：**导入接口**版适配器生成
//
// 场景：本模块 `type Circ = { r: int }` + `fun (self Circ impl Shape) area()`，`Shape` 来自
//   import。`interfaceImplementations_` 已登记（本地 impl），调用点发射
//   `gcConstruct<CircShape>(&CircShape::desc(), _ar)`，但 `C.types.allIfaces_` 只装本模块 AST 接口
//   + 内置接口 ⇒ 适配器从未生成 ⇒ g++ `'CircShape' was not declared in this scope`。
//
// 产物模板与 `genIfaceAdapter`（AST 版）**逐段同构**，差别只有两处来源：
//   · 基类型（视图类型）：`mapSemType(InterfaceSemType)`（已含 `aura_mod_x::` 前缀与泛型实参）
//   · 方法签名：`mapSemType(SemType)` + 裸泛型词替换（AST 版走 `mapIfaceType(TypeExpr)`）
// 这也是为什么 170 必须**另开入口**而不能塞进 `C.types.allIfaces_`：导入接口在本单元没有 AST。
// ============================================================
void CgDeclEmitter::genIfaceAdapterFromSemType(
        std::ostream& h, const std::string& recordName,
        const InterfaceSemType& iface,
        const std::vector<std::string>& ifaceTypeParams) {
    // 内置接口（Iterator/Stringer/Comparable）在 `C.types.allIfaces_` 里已由 AST 版覆盖
    // （BuiltinRegistry::auraiInterfaces 装填）⇒ 本入口不重复处理。
    if (iface.name == "Iterator" || iface.name == "Stringer" || iface.name == "Comparable")
        return;
    // feature-24 批 5（A5）：适配器名统一由 C.env->adapterRef 给出（失败回退旧拼法）。
    std::string adapterName;
    if (const auto aref = C.env->adapterRef(recordName, iface.name, "", false);
        aref.ownedHere && !aref.cppName.empty())
        adapterName = aref.cppName;
    else
        adapterName = C.env->adapterNameFor(recordName, iface.name).bare;
    // bug-171：record C++ 名过 `recordCppName`（本模块原样；导入 record ⇒ `aura_mod_x::Pt`）。
    //   前向声明只对本模块 record 合法（`struct ns::Type;` 非法）。
    const std::string recCpp = C.env->recordClassName(meta::AuraNames::safeName(recordName));
    if (recCpp == meta::AuraNames::safeName(recordName))
        h << "struct " << recCpp << ";\n";

    // ① 泛型形参名 → 实例 C++ 类型（实参串来自 ImplFact.implDecl->implTypeArgs；批 5）
    const std::vector<std::string> ifaceArgs = C.env->implTypeArgsOf(recordName, iface.name);
    std::map<std::string, std::string> tmap;
    for (size_t i = 0; i < ifaceTypeParams.size() && i < ifaceArgs.size(); ++i)
        tmap[ifaceTypeParams[i]] = ifaceArgs[i];

    std::string baseType = C.typeSys->mapSemType(iface);        // `aura_mod_x::Shape`（泛型带实参）
    if (baseType.empty()) baseType = iface.name;
    // FC4-5（N-06 跨模块泛型接口）：summary 合成的 InterfaceSemType 不带 typeArgs ⇒
    //   mapSemType 只给 `w::Named`；按 implTypeArgsOf 实例化视图类型 `w::Named<int32_t>`
    //   （与 AST 版 genIfaceAdapter 的 baseType += '<' + ifaceArgs + '>' 同形）。
    if (!ifaceArgs.empty() && baseType.find('<') == std::string::npos) {
        baseType += '<';
        for (size_t i = 0; i < ifaceArgs.size(); ++i) {
            if (i > 0) baseType += ", ";
            baseType += ifaceArgs[i];
        }
        baseType += '>';
    }

    // ② 签名映射：mapSemType 之后再按 tmap 做**裸词**替换（导出表里的签名是声明时形态，
    //    泛型接口的方法参数可能仍含裸 `T`）。
    //    ⚠️ 不用 `ExprCall.cpp` / `ExprMethodCall.cpp` 里那两份 static `replaceBareToken`
    //    （各自定义在匿名/文件作用域，本 TU 不可见）；也不在此再抄第三份 ——
    //    这里需要的是「整词替换」，用 `\b` 词边界正则即可，且只在适配器生成时跑几次。
    auto mapSigType = [&](const SemType* t) -> std::string {
        if (!t) return "void";
        // FC4-5（N-06 跨模块泛型接口）：接口形参 T 的 SemType 是未物化 GenericSemType，
        //   mapSemType 直接落 "auto"（正则替换无从命中）⇒ 先临时挂入既有物化映射
        //   C.syms.defaultArgMaterializedTypes_（mapSemType 递归容器同样消费），映射后还原。
        std::map<std::string, std::string> savedMat = C.syms.defaultArgMaterializedTypes_;
        for (const auto& [g, cpp] : tmap)
            if (!g.empty()) C.syms.defaultArgMaterializedTypes_[g] = cpp;
        std::string r = C.typeSys->mapSemType(*t);
        C.syms.defaultArgMaterializedTypes_ = std::move(savedMat);
        if (r.empty()) return "auto";
        for (const auto& [g, cpp] : tmap) {
            if (g.empty()) continue;
            const std::regex re("\\b" + g + "\\b");
            r = std::regex_replace(r, re, cpp);
        }
        if (r == "aura_rt::NoneType") r = "void";
        return r;
    };
    // 跳过判据与 AST 版同源：默认方法 / CppBridge 方法不为视图贡献 Fn 字段。
    std::vector<const InterfaceSemType::MethodSig*> emit;
    for (const auto& m : iface.methods) {
        if (m.hasDefault || m.hasCppImpl) continue;
        emit.push_back(&m);
    }

    h << "struct " << adapterName << " final : aura_rt::GcObject {\n";
    h << "  " << recCpp << "* owner;\n";
    h << "  explicit " << adapterName << "(" << recCpp << "* o) : owner(o) {}\n";
    for (const auto* m : emit) {
        // bug-171：`methodImpl`（cpp 定义）持有方法体；`methodFn` 只做接口视图转发。
        std::string params;
        for (size_t i = 0; i < m->paramTypes.size(); ++i)
            params += ", " + mapSigType(m->paramTypes[i].get()) + " _p" + std::to_string(i);
        const std::string retCpp = mapSigType(m->returnType.get());
        h << "  static " << retCpp << " " << m->name << "Impl(" << recCpp << "* __owner"
          << params << ");\n";
        h << "  static " << retCpp << " " << m->name << "Fn(aura_rt::GcObject* self"
          << params << ") {\n";
        h << "    return " << adapterName << "::" << m->name << "Impl(static_cast<"
          << adapterName << "*>(self)->owner";
        for (size_t i = 0; i < m->paramTypes.size(); ++i)
            h << ", _p" << i;
        h << ");\n";
        h << "  }\n";
    }
    // view()：聚合初始化，字段顺序 = 纯虚方法 Fn 声明序 + self
    std::string viewFields;
    for (const auto* m : emit) {
        if (!viewFields.empty()) viewFields += ", ";
        viewFields += "&" + m->name + "Fn";
    }
    h << "  static " << baseType << " view(" << adapterName << "* o) {\n";
    h << "    return {" << viewFields << (viewFields.empty() ? "o" : ", o") << " };\n";
    h << "  }\n";
    h << "  static const aura_rt::TypeDescriptor& desc() {\n";
    h << "    static const size_t _o[] = { offsetof(" << adapterName << ", owner) };\n";
    h << "    static const aura_rt::TypeDescriptor d = { sizeof(" << adapterName
      << "), 1, _o, 0, nullptr, 0, nullptr, nullptr };\n";
    h << "    return d;\n";
    h << "  }\n";
    h << "};\n\n";
    // A2（bug 5.1）：导入接口版适配器的 trait 面（方法面 = 上面实际发过 Impl 的 `emit`）。
    std::vector<std::string> refImplMethods;
    refImplMethods.reserve(emit.size());
    for (const auto* m : emit) refImplMethods.push_back(m->name);
    emitIfaceAdapterRefTrait(h, iface.name, recCpp, adapterName, refImplMethods);
}

// ============================================================
// feature-21 P8（阶段 3 / D3，change.md §3.4 末段）：enum 变体的收集记录填充
//
// 取值口径 = design §5.1 五行表（判据顺序固定：字面量种类 → AST 形态）：
//   形态 1（无 payload）        → valueKind 0、scalar 0
//   绑定 int / bool             → valueKind 1、scalar = 值（bool 走 I64：Any 无 Bool 通道）
//   绑定 float                  → valueKind 2、scalar = **double 位模式**（memcpy）
//   绑定 string / record        → valueKind 3、运行期 getter（`_valgetter_<V>`，与 DeclEnum 同源）
//   其余值语义（另一 enum 壳 / None）→ valueKind 1、scalar = `_Tag` 整数（唯一无损表示）
// ⚠️ `getterName` 只在 `valueKind == 3` 时非空；`getterNs` 由调用点填（本函数不碰）。
// ============================================================
void CgDeclEmitter::fillVariantPayload(EnumVariantRec& r, const EnumVariantSem& v,
                                       uint32_t variantIndex) {
    r.name = v.name;
    r.tag  = v.hasExplicitValue ? static_cast<uint32_t>(v.intValue) : variantIndex;
    const ASTNode* ve = v.valueExpr;
    if (!ve) { r.valueKind = 0; r.scalar = 0; return; }          // 形态 1：无 payload
    r.valueTypeName = v.valueType ? CgExprEmitter::anyTypeNameOf(*v.valueType) : std::string();
    if (auto* il = dynamic_cast<const IntLiteral*>(ve)) {
        r.valueKind = 1; r.scalar = il->value; return;
    }
    if (auto* bl = dynamic_cast<const BoolLiteral*>(ve)) {
        r.valueKind = 1; r.scalar = bl->value ? 1 : 0; return;   // bool 走 I64（Any 无 Bool 通道）
    }
    if (auto* fl = dynamic_cast<const FloatLiteral*>(ve)) {
        r.valueKind = 2; double d = fl->value;
        std::memcpy(&r.scalar, &d, sizeof(double)); return;       // 位模式（design §5.1）
    }
    if (dynamic_cast<const StringLiteral*>(ve) || dynamic_cast<const RecordExpr*>(ve)) {
        r.valueKind = 3;                                          // 指针类
        r.getterName = "_valgetter_" + meta::AuraNames::safeName(v.name);          // 与 §2 3.5 的生成名同源
        return;
    }
    // 其余 = 值语义（另一 enum 壳 / None）：按 `_Tag` 整数走 I64（唯一无损表示）
    r.valueKind = 1; r.scalar = static_cast<int64_t>(v.intValue);
}

// ============================================================
// 调度
// ============================================================

// ============================================================
// feature-21 P8（B1）：TypeExpr → Aura 类型名（供 kParamTable/kFieldTable 的 TypeInfo 取址）
//
// 为什么不用 mapType：mapType 产出 **C++ 名**（"int32_t" / "aura_rt::GcString*"），而
//   typeIndexOf_ 的键是 **Aura 名**（"int" / "string" / "Point"）。二者不可互推。
// 返回 "" ⇒ 渲染 nullptr（仅 void/未知类型允许，见铁律 7）。
// ============================================================
std::string CgDeclEmitter::auraTypeNameOf(const TypeExpr& t) {
    if (auto* n = dynamic_cast<const NamedType*>(&t)) {
        std::string s;
        for (const auto& p : n->namespacePrefix) s += p + ".";
        s += n->name;
        if (!n->typeArgs.empty()) {
            s += "<";
            for (size_t i = 0; i < n->typeArgs.size(); ++i) {
                if (i) s += ", ";
                s += n->typeArgs[i] ? CgDeclEmitter::auraTypeNameOf(*n->typeArgs[i]) : std::string("?");
            }
            s += ">";
        }
        return s;
    }
    if (auto* l = dynamic_cast<const ListType*>(&t))
        return "Array<" + (l->elementType ? CgDeclEmitter::auraTypeNameOf(*l->elementType) : std::string("?")) + ">";
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&t))
        return g->name;
    return "";
}

void CgDeclEmitter::genDecl(std::ostream& h, std::ostream& cpp,
                             const Decl& decl, CompileUnit& /*unit*/,
                             bool declarationsOnly) {
    // ============================================================
    // 🔵 feature-21 Phase 5（P5-6，change.md §8.5 / M10 / K2）：`#type` 合成 `MetaTypeRec`
    //
    // ⚠️ **M10 插入点写死**：必须在下面 `if (isComptimeDecl(decl)) return;` **之前** ——
    //    `isComptimeDecl` 对 `MetaTypeDecl` 直接返回 true（`AST/Stmt.h:687`），放它之后
    //    ⇒ `#type` 永远到不了插入点（v4 的「`isComptimeDecl` 特判处」是错的）。
    // ⚠️ 门控（审查 🔴-6）：仅 **A 遍**（`declarationsOnly`）+ 仅 **`C.mod.reflectUsed_`** + 仅 **`pub`**
    //    + `C.mod.metaCollector_` 非空 —— 四项缺一不收集（零成本：无 import reflect 时产物逐字节不变）。
    // ⚠️ **K2：与同名 `type E` 不去重**（允许两条）：
    //    · `#type` 走本分支（`kind` 带 bit10 = CompileTime，`typeByName` 第一轮只认 bit10 ⇒ D31 优先）；
    //    · 普通 `type E` 仍走 `generate()` 末尾按 `C.types.registeredTypes_` 的收集（kind = Record/Enum）。
    //    多一条普通记录对 `kTypeCount` 无害（索引稳定、`#type` 在前），B7' 期望 `kind()=="type"`。
    // ⚠️ `kind` 写**等值字面量** `(1u << 10)` 而非 `aura_rt::meta::TypeKindBits::CompileTime`：
    //    `src/` **不 include runtime 头**（全仓零命中）⇒ 照 §8.5 的写法会「未声明」编不过；
    //    与下方 `rec.flags` 的 `1u << 0` / `1u << 1` 同款既有惯例（Y4 的位值见 `runtime/meta.h`）。
    // ============================================================
    if (auto* md = dynamic_cast<const MetaTypeDecl*>(&decl)) {
        // 仅 A 遍 + 仅 reflectUsed + 仅 pub + C.mod.metaCollector_ 非空（审查 🔴-6）
        if (declarationsOnly && C.mod.reflectUsed_ && md->isPublic && C.mod.metaCollector_) {
            MetaTypeRec rec;
            rec.name = md->name;
            rec.kind = static_cast<uint32_t>(1u << 10);   // TypeKindBits::CompileTime（Y4：全限定枚举在 runtime/meta.h）
            rec.nsName = "";     // Y6：`#type` 无 C++ `_desc`（纯编译期声明）⇒ nsName 空；kTypeTable 的 desc = nullptr，GC 不追踪
            C.mod.metaCollector_->collectType(std::move(rec));
        }
        return;                                   // 其余 #type 仍跳过
    }
    // feature-21：编译期声明一律不生成（`#fun` / `#` 接收者方法 / `#type` / `#const`）
    if (isComptimeDecl(decl)) return;
    if (auto* t = dynamic_cast<const TypeDecl*>(&decl)) {
        // 类型声明在 A 遍生成（B 遍跳过，避免重复）
        if (declarationsOnly)
            { C.decls->genTypeDecl(h, cpp, *t); return; }
        return;
    }
    if (auto* i = dynamic_cast<const InterfaceDecl*>(&decl)) {
        // 接口声明在 A 遍生成；适配器在第三遍 A 之后统一生成
        // （需 record struct 已完整定义，见 genDecl 后的 iface 收尾循环）
        if (declarationsOnly)
            { C.decls->genInterfaceDecl(h, *i); return; }
        return;
    }
    if (auto* f = dynamic_cast<const FunDecl*>(&decl)) {
        // ---- feature-18 P3 §3.5(c)：收集挂钩（**仅 A 遍** —— B 遍会重复；
        //      现成范式：类型声明在 A 遍生成、B 遍跳过，`CodeGen.cpp:487-489`）----
        // ⚠️ P3 原排除 `main` 的理由（**历史，已被 P4a 批 1 推翻**）：其 C++ 名是 `aura_main`
        //    （`namedFnCppName` 不做该映射、`C.mod.declaredFunNames_` 存的是 "aura_main"）⇒ 物化 thunk
        //    会生成对 `main` 的错误直呼；且 main 不是一等函数值。
        // 🔴 feature-18 P4a 批 1（A2，change.md §3.1.2 修法B / CP1c）：**main 也收集** ——
        //    理由：`genFunDecl` **会**为 main 走生成路径（`CodeGen.cpp:592-602` 还要据它产入口）
        //    ⇒ 若 main 无 seq，P4a 的 `FrameGuard` 注入（批 2）在 `C.fn.frameSeqOf_` 里**查不到编号**
        //    ⇒ 帧表缺 main 行、且其后编号整体错位（`kModuleBase + seq` 与全局 index 不再恒等）。
        //    · `isFrame = true`（帧表**要**有 main 行）；
        //    · `materialize` 列**走空占位**、**不生成 thunk**：main 的形参是 `io: Io`（非
        //      int/float/bool）⇒ 下方 thunk 生成循环在 `sigOk` 判负处 `continue`（`:509`）
        //      ⇒ 本记录被 `pruneUnmaterialized` **降级**（A1：`thunkName` 清空 ⇒ 表项渲染
        //      `nullptr`，A1b）⇒ 既不会「错误直呼 main」，也不产生悬空表项；
        //    · `name` 用 **"main"**（用户可见名，change.md §9-N3）；**不是** `aura_main`；
        //    · 构造器不动（`!m->isConstructor` 保留 —— change.md §3.1.2 缺口 D：构造器走
        //      `genConstructor` 早退，P4a 既不收集也不注入，留 P4b）。
        if (declarationsOnly && C.mod.metaCollector_) {
            MetaSymbolRec rec;
            rec.name    = f->name;                              // 裁定②：函数 = 裸名
            rec.file    = C.mod.sourceFile_;                          // 与 Error.file 同源
            rec.defLine = static_cast<uint32_t>(decl.line);     // §9-V1：ASTNode::line
            rec.kind    = 0;                                    // SymbolKind::Fn
            // flags：本阶段只定义两位（余位恒 0 —— §3.5(c)/O26-②）。
            // ⚠️ 实测差异（见回报 §6）：change.md §3.5(c) 直接写 `kSymThrows` / `kSymCoroutine`，
            //   但这两个枚举量定义在 `runtime/meta.h` 的 `aura_rt::meta` 中，而 `src/`
            //   **从不 include runtime 头**（全仓零命中）⇒ 照抄**编不过**。故此处写等值字面量
            //   （bit0 = throws、bit1 = coroutine，与 runtime/meta.h 的 SymbolFlags 对齐）。
            rec.flags   = (f->throws ? (1u << 0) : 0u)
                        | (C.env->isCoroutineFn(f->name) ? (1u << 1) : 0u);
            rec.ownerName = "";                                 // 函数无 owner
            rec.nsName    = C.mod.nsName_;                            // 🔴 O26-①：genDecl 内 `unit` 被注释掉（B9）
            rec.isFrame   = true;                               // §3.2.2：函数/方法恒进帧表
            // feature-21 P8（B1）：返回类型 + 形参表
            rec.returnTypeName = f->returnType ? CgDeclEmitter::auraTypeNameOf(*f->returnType) : std::string();
            for (const auto& p : f->params) {
                ParamRec pr;
                pr.name = p.name;
                pr.typeName = p.type ? CgDeclEmitter::auraTypeNameOf(*p.type) : std::string();
                if (p.type) {
                    const std::string ct = C.typeSys->mapParamType(*p.type);
                    pr.isGc = CgTypeSystem::isGcPointerType(ct);      // 与 DeclGen.cpp:102 同判据（'*' 结尾）
                }
                pr.hasDefault = (p.defaultExpr != nullptr);
                rec.params.push_back(std::move(pr));
            }
            // 🔴 feature-18 P4a 批 1（A3，change.md §3.1.3）：把本模块 seq 记进 `C.fn.frameSeqOf_`（B 遍注入查）。
            //   ⚠️ 键**必须**在 `std::move(rec)` **之前**取 —— `collectSymbol` 是**按值收**，
            //     move 之后调用方这份 `rec.name` 已是空串（而 `rec.seqInModule` 也仍是默认 0，
            //     **不能**用它代替返回值）。本键 == `rec.name` == `f->name`（函数 = 裸名）。
            const std::string symKey = rec.name;
            C.fn.frameSeqOf_[symKey] = C.mod.metaCollector_->collectSymbol(std::move(rec));
        }
        C.decls->genFunDecl(h, cpp, *f, declarationsOnly);
        return;
    }
    if (auto* m = dynamic_cast<const MethodDecl*>(&decl)) {
        // ---- feature-18 P3 §3.5(c)：收集挂钩（仅 A 遍）----
        // ⚠️ 构造器不收集：其物化形态是 `kind=2`（`genCallableObjValueWrap` 的 `_ctor` 转发），
        //    与本批的 kind=0/1 模板不同；`change.md §3.5(c)` 未覆盖该形态（本批不涉及）。
        if (declarationsOnly && C.mod.metaCollector_ && !m->isConstructor) {
            MetaSymbolRec rec;
            rec.name    = m->receiverType + "." + m->name;      // 裁定②：方法 = ReceiverType.method
            rec.file    = C.mod.sourceFile_;
            rec.defLine = static_cast<uint32_t>(decl.line);
            rec.kind    = 1;                                    // SymbolKind::Method
            rec.flags   = (m->throws ? (1u << 0) : 0u)
                        | (C.env->isCoroutineMethod(m->receiverType, m->name)
                               ? (1u << 1) : 0u);
            rec.ownerName = m->receiverType;
            rec.nsName    = C.mod.nsName_;
            rec.isFrame   = true;
            // feature-21 P8（B1）：方法同样带返回类型与形参表（kMethodTable 行要用）
            rec.returnTypeName = m->returnType ? CgDeclEmitter::auraTypeNameOf(*m->returnType) : std::string();
            for (const auto& p : m->params) {
                ParamRec pr;
                pr.name = p.name;
                pr.typeName = p.type ? CgDeclEmitter::auraTypeNameOf(*p.type) : std::string();
                if (p.type) pr.isGc = CgTypeSystem::isGcPointerType(C.typeSys->mapParamType(*p.type));
                pr.hasDefault = (p.defaultExpr != nullptr);
                rec.params.push_back(std::move(pr));
            }
            // 🔴 feature-18 P4a 批 1（A3，change.md §3.1.3）：同函数侧 —— 键 = `rec.name`
            //   （= `ReceiverType.method`）；同样必须在 `std::move(rec)` 之前取。
            const std::string symKey = rec.name;
            C.fn.frameSeqOf_[symKey] = C.mod.metaCollector_->collectSymbol(std::move(rec));
        }
        C.decls->genMethodDecl(h, cpp, *m, declarationsOnly);
        return;
    }
}

} // namespace Aura

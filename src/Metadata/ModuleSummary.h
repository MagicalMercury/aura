#pragma once
// ============================================================
// ModuleSummary — 一个模块的「符号事实」唯一载体（取代 ModuleExports）
//
// 约定：
//   · 只放语言级事实。C++ 类型串 / 装箱 / 根化等生成细节不在这里。
//   · SemType 深拷贝（clone）保持与旧 ModuleExports 相同的所有权与语义。
//   · AST 指针（defaultExpr / decl / typeAst）指向原 Program：Program 全程常驻，
//     只读（与旧 FuncExport::where / ImplRec::implDecl 相同生命周期契约）。
//   · 所有跨模块身份用 SymbolKey；`*Spelling` 字段仅用于诊断/投影。
// ============================================================
#include "SymbolKey.h"
#include "../Sema/SemType.h"
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {
struct ASTNode;
struct WhereClause;
struct MethodDecl;
struct InterfaceMethodSig;   // 接口默认方法（P0-1）：与 MethodDecl 无继承关系
struct TypeExpr;
}

namespace Aura::meta {

struct Origin {
    std::string file;
    int line = 0;
    int col  = 0;
    bool valid() const { return !file.empty() && line > 0; }
};

struct ParamFact {
    std::string name;
    std::unique_ptr<SemType> type;      // 已解析类型
    const TypeExpr* typeAst = nullptr;  // 类型标注 AST（默认值闭包物化需要）
    const ASTNode* defaultExpr = nullptr;
    bool hasDefault = false;
    // P0-2：导出符号（导出函数/方法/构造器）的默认值必须跨模块可移植；
    //   该位由 Sema 的 PortableDefault 检查写入（非导出符号恒 true，不做限制）。
    bool portableDefault = true;
    // 形参声明为接口（用户/内置接口）时：接口身份 + 源码拼写
    std::optional<SymbolKey> ifaceKey;
    std::string ifaceSpelling;          // "Shape" / "lib.Shape"（C++ 装箱决策用）
};

struct CallableFact {
    std::string name;
    std::vector<ParamFact> params;
    std::unique_ptr<SemType> returnType;
    bool throws = false;
    bool isCoroutine = false;           // A1（CoroAnalysis 写入）
    // feature-24 批 5：`#Io{ sync = true }` 函数级 io 同步事实（Sema 元数据挂载分析写入；
    //   接口默认方法恒 false）。CoroAnalysis 按函数读本字段；CodeGen 生成时按声明读。
    bool ioSync = false;
    const WhereClause* where = nullptr; // 函数/方法/构造器自己的 where（B13）
    bool isPublic = true;
    Origin origin;
};

struct MethodFact {
    CallableFact sig;
    // 接收者类型身份；接口默认方法时 receiver 是接口。
    std::optional<SymbolKey> receiver;
    std::string receiverSpelling;       // 声明处源码拼写（含别名限定）
    std::vector<std::string> receiverTypeArgs; // ctor 用（原 ctorTemplateParams_）
    bool isConstructor = false;
    bool hasDefaultBody = false;        // 接口默认方法
    bool hasCppImpl = false;            // C++ 桥接方法
    size_t defaultCount = 0;            // Sema MethodSig::defaultCount 原值
    std::optional<SymbolKey> implIface;
    std::string implIfaceSpelling;      // 显式 impl 的接口拼写（可别名限定）
    // P0-1：普通方法/构造器用 decl；接口默认方法用 ifaceDefaultDecl（两者无继承关系，
    //   不能共用一个 const MethodDecl* 字段）。hasDefaultBody 时读 ifaceDefaultDecl。
    const MethodDecl* decl = nullptr;                 // implTypeArgs / 方法体位置（MethodDecl）
    const InterfaceMethodSig* ifaceDefaultDecl = nullptr; // 接口默认方法（InterfaceMethodSig）
};

struct ImplFact {
    SymbolKey record;
    SymbolKey iface;
    std::string methodName;
    std::string ownerPath;              // 声明该 impl 方法的模块（= 外层 ModuleSummary::id.path）
    const MethodDecl* implDecl = nullptr;
    Origin origin;
};

struct TypeFact {
    enum class Kind { Record, Enum, Interface, Alias };
    std::string name;                   // 模块内本地名
    Kind kind = Kind::Alias;
    std::unique_ptr<SemType> type;      // Record/Enum/Alias 的 SemType；Interface 为 nullptr（方法事实走 methods）
    std::vector<std::string> typeParams;
    const WhereClause* where = nullptr;
    bool isPublic = true;
    // B7：别名分类（原 CodeGen typeAliasTemplateParams_ / isFuncAliasRet 的语义）
    bool aliasIsFunc = false;
    std::vector<std::string> aliasTemplateParams;
    Origin origin;
};

// B6：F 家族返回分类（原 gcUClosureReturningFns_ / aliasRetTransparentFns_）
enum class ClosureReturnKind { None, GcUClosure, AliasTransparent };

struct FuncFact {
    CallableFact sig;
    ClosureReturnKind closureReturn = ClosureReturnKind::None;
    bool isPublic = true;
};

// 编译期声明（P4 统一可见性 / CT 索引用）
struct CtFact {
    enum class Kind { Fun, Type, Const };
    Kind kind = Kind::Fun;
    std::string name;
    bool isPublic = false;
    Origin origin;
};

struct ModuleSummary {
    ModuleId id;
    bool anyPublic = false;             // READMEs/12-modules.md §12.5 的模块级导出策略
    std::map<std::string, TypeFact> types;          // 本地名 → 类型
    std::map<std::string, FuncFact> funcs;          // 本地名 → 函数
    std::vector<MethodFact> methods;                // 本模块声明的全部方法/构造器/接口方法（含默认方法）
    std::vector<ImplFact> impls;                    // 本模块声明的 impl 方法（receiver 可为导入类型）
    std::vector<CtFact> ctFacts;                    // #fun / #type / #const
    // P1-8：静态方法索引（build 期一次建好，查询 O(1) / O(该接收者方法数)；不是懒缓存）
    //   键 = 接收者 SymbolKey（接口默认方法/扩展方法的 receiver 都落键）
    std::unordered_map<SymbolKey, std::vector<const MethodFact*>, SymbolKeyHash>
        methodsByReceiver;
    bool isExported(bool isPublic) const { return !anyPublic || isPublic; }

    // Builder 在 methods 填完后调用一次（建立 methodsByReceiver；此后只读）。
    void finalizeIndexes();

    // ---- 查询（都走 methodsByReceiver，不再线性扫描）----
    const TypeFact* type(const std::string& local) const;
    const FuncFact* func(const std::string& local) const;
    const MethodFact* method(const SymbolKey& recv, const std::string& name) const;
    const std::vector<const MethodFact*>& methodsOf(const SymbolKey& recv) const;
};

// ============================================================
// 内联实现（plan §3.3 只给声明；纯头文件，无 .cpp）
// ============================================================

inline void ModuleSummary::finalizeIndexes() {
    methodsByReceiver.clear();
    for (MethodFact& mf : methods) {
        if (mf.receiver) methodsByReceiver[*mf.receiver].push_back(&mf);
    }
}

inline const TypeFact* ModuleSummary::type(const std::string& local) const {
    const auto it = types.find(local);
    return it != types.end() ? &it->second : nullptr;
}

inline const FuncFact* ModuleSummary::func(const std::string& local) const {
    const auto it = funcs.find(local);
    return it != funcs.end() ? &it->second : nullptr;
}

inline const MethodFact* ModuleSummary::method(const SymbolKey& recv,
                                               const std::string& name) const {
    const auto it = methodsByReceiver.find(recv);
    if (it == methodsByReceiver.end()) return nullptr;
    for (const MethodFact* mf : it->second)
        if (mf && mf->sig.name == name) return mf;
    return nullptr;
}

inline const std::vector<const MethodFact*>&
ModuleSummary::methodsOf(const SymbolKey& recv) const {
    const auto it = methodsByReceiver.find(recv);
    if (it == methodsByReceiver.end()) {
        static const std::vector<const MethodFact*> kEmpty;
        return kEmpty;
    }
    return it->second;
}

} // namespace Aura::meta

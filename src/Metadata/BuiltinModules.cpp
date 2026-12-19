#include "BuiltinModules.h"

#include "../AST/Stmt.h"
#include "../Module/ModuleManager.h"
#include "../Sema/BuiltinRegistry.h"

#include <memory>
#include <utility>

namespace Aura::meta {

namespace {

constexpr const char* kBuiltinPaths[3] = {
    "builtin:interfaces", "builtin:builtin", "builtin:io"
};
constexpr const char* kBuiltinNames[3] = { "interfaces", "builtin", "io" };

std::unique_ptr<ModuleSummary> buildBuiltinSummary(const ModuleEntry& entry) {
    auto sum = std::make_unique<ModuleSummary>();
    sum->id = entry.id;
    sum->anyPublic = false;   // builtin 成员的可见性由 CrossModuleContext 的 D4 规则判定
    for (const DeclSymbol& sym : entry.decls) {
        if (!sym.decl) continue;
        switch (sym.kind) {
            case DeclKind::Type:
            case DeclKind::Enum: {
                if (auto* td = dynamic_cast<const TypeDecl*>(sym.decl)) {
                    TypeFact tf;
                    tf.name = td->name;
                    tf.isPublic = td->isPublic;
                    tf.origin = sym.origin;
                    if (td->type && dynamic_cast<const EnumTypeExpr*>(td->type.get()))
                        tf.kind = TypeFact::Kind::Enum;
                    else if (td->type && dynamic_cast<const RecordType*>(td->type.get()))
                        tf.kind = TypeFact::Kind::Record;
                    else
                        tf.kind = TypeFact::Kind::Alias;
                    sum->types.emplace(tf.name, std::move(tf));
                }
                break;
            }
            case DeclKind::Interface: {
                if (auto* id = dynamic_cast<const InterfaceDecl*>(sym.decl)) {
                    TypeFact tf;
                    tf.name = id->name;
                    tf.kind = TypeFact::Kind::Interface;
                    tf.isPublic = id->isPublic;
                    tf.origin = sym.origin;
                    sum->types.emplace(tf.name, std::move(tf));
                    for (const auto& m : id->methods) {
                        MethodFact mf;
                        mf.sig.name = m.name;
                        mf.sig.isPublic = id->isPublic;
                        mf.receiver = SymbolKey{entry.id.path, id->name};
                        mf.receiverSpelling = id->name;
                        mf.hasDefaultBody = m.defaultBody != nullptr
                            || m.bodyKind == InterfaceMethodSig::BodyKind::DefaultAura;
                        mf.hasCppImpl = m.bodyKind == InterfaceMethodSig::BodyKind::CppBridge;
                        for (const auto& p : m.params) {
                            ParamFact pf;
                            pf.name = p.name;
                            mf.sig.params.push_back(std::move(pf));
                        }
                        sum->methods.push_back(std::move(mf));
                    }
                }
                break;
            }
            case DeclKind::CtType: {
                if (auto* mt = dynamic_cast<const MetaTypeDecl*>(sym.decl)) {
                    CtFact cf;
                    cf.kind = CtFact::Kind::Type;
                    cf.name = mt->name;
                    cf.isPublic = mt->isPublic;
                    cf.origin = sym.origin;
                    sum->ctFacts.push_back(std::move(cf));
                }
                break;
            }
            case DeclKind::Fun:
            case DeclKind::CtFun: {
                if (auto* fn = dynamic_cast<const FunDecl*>(sym.decl)) {
                    if (sym.kind == DeclKind::CtFun) {
                        CtFact cf;
                        cf.kind = CtFact::Kind::Fun;
                        cf.name = fn->name;
                        cf.isPublic = fn->isPublic;
                        cf.origin = sym.origin;
                        sum->ctFacts.push_back(std::move(cf));
                    } else if (!sum->funcs.count(fn->name)) {
                        FuncFact ff;
                        ff.sig.name = fn->name;
                        ff.sig.throws = fn->throws;
                        ff.sig.isPublic = fn->isPublic;
                        ff.sig.returnType = nullptr;
                        ff.isPublic = fn->isPublic;
                        for (const auto& p : fn->params) {
                            ParamFact pf;
                            pf.name = p.name;
                            ff.sig.params.push_back(std::move(pf));
                        }
                        sum->funcs.emplace(fn->name, std::move(ff));
                    }
                }
                break;
            }
            case DeclKind::CtConst: {
                if (auto* c = dynamic_cast<const HashConstDecl*>(sym.decl)) {
                    CtFact cf;
                    cf.kind = CtFact::Kind::Const;
                    cf.name = c->name;
                    cf.isPublic = c->isPublic;
                    cf.origin = sym.origin;
                    sum->ctFacts.push_back(std::move(cf));
                }
                break;
            }
            case DeclKind::Method:
            case DeclKind::CtMethod: {
                if (auto* md = dynamic_cast<const MethodDecl*>(sym.decl)) {
                    MethodFact mf;
                    mf.sig.name = md->name;
                    mf.sig.throws = md->throws;
                    mf.sig.isPublic = md->isPublic;
                    mf.receiver = SymbolKey{entry.id.path, md->receiverType};
                    mf.receiverSpelling = md->receiverType;
                    mf.decl = md;
                    for (const auto& p : md->params) {
                        ParamFact pf;
                        pf.name = p.name;
                        mf.sig.params.push_back(std::move(pf));
                    }
                    sum->methods.push_back(std::move(mf));
                }
                break;
            }
        }
    }
    sum->finalizeIndexes();
    return sum;
}

} // namespace

std::vector<ModuleEntry> makeBuiltinModuleEntries() {
    // 确保内置 .aurai 已加载（幂等：同一 .aurai 只加载一次）。
    ModuleManager::loadBuiltinAurai();
    std::vector<ModuleEntry> out;
    out.reserve(3);
    for (std::size_t i = 0; i < 3; ++i) {
        ModuleEntry e;
        e.id.path = kBuiltinPaths[i];
        // 内置伪模块无 Aura 模块名/命名空间（诊断拼写保持裸名，如 'Stringer' 而非
        //   'interfaces.Stringer'；SymbolSpeller::diagnostic 按 moduleName 为空返回裸名）。
        e.id.moduleName = "";
        e.id.nsName = "";
        e.id.order = static_cast<uint32_t>(i);
        if (const auto* mod = BuiltinRegistry::get().auraiModuleDecls(kBuiltinNames[i])) {
            e.decls = collectDeclSymbolsFromDecls(e.id, mod->ordered);
        }
        e.summary = buildBuiltinSummary(e);
        out.push_back(std::move(e));
    }
    return out;
}

void prependBuiltinModuleEntries(std::vector<ModuleEntry>& entries) {
    std::vector<ModuleEntry> builtins = makeBuiltinModuleEntries();
    if (entries.empty()) {
        entries = std::move(builtins);
        return;
    }
    std::vector<ModuleEntry> out;
    out.reserve(builtins.size() + entries.size());
    for (auto& b : builtins) out.push_back(std::move(b));
    for (auto& e : entries) out.push_back(std::move(e));
    entries = std::move(out);
}

bool isBuiltinModulePath(const std::string& path) {
    return path == kBuiltinPaths[0] || path == kBuiltinPaths[1] || path == kBuiltinPaths[2];
}

} // namespace Aura::meta

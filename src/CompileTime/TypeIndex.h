#pragma once
// feature-21 Phase 5：类型索引（运行期类型 + #type；统一条目 id）
//
// feature-24 批 7（D2/D3/D5）：
//   · 可见性统一走 CrossModuleContext::resolveAll / visibleDecls（本模块全部 ∪ 直接 import 的
//     public DeclSymbol；builtin 按 D4）；`#type` 优先（D31）保留；跨模块多候选 ⇒ ambiguous。
//   · `TypeEntry::id` = `CrossModuleContext::typeId(key, kind)`（单一分配点；1 起连续，
//     0 = 未知）；删除 `nextId_++`。未接 context 时 `find` 一律 nullptr、id 为 0。
#include "../Metadata/DeclSymbols.h"
#include "../Metadata/SymbolKey.h"
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {
struct Program;
struct Decl;
} // namespace Aura

namespace Aura::meta { class CrossModuleContext; }

namespace Aura::ct {

struct TypeEntry {
    std::string name;
    const Decl* decl = nullptr;
    std::string modulePath;
    bool isPublic = false;
    bool isMeta = false;        // #type
    uint32_t id = 0;            // 全局条目 id（= xmod.typeId(key, kind)；1 起；0 = 未知）
};

class TypeIndex {
public:
    void addModule(const std::string& modulePath, const Program& prog);
    // feature-24 批 7（D3）：统一可见性/身份上下文（必须接线；未接时 find 一律 nullptr）。
    //   setContext 会同步 xmod 全部类型类声明级符号（含 builtin 伪模块）。
    void setContext(const meta::CrossModuleContext* ctx);
    const TypeEntry* find(const std::string& name, const std::string& fromModule,
                          bool* ambiguous = nullptr) const;
    // 按 key（modulePath + name）精确查找，**不经过可见性**；同 key 同时有普通类型与
    // #type 时优先 #type（D31）。
    const TypeEntry* findByKey(const meta::SymbolKey& key) const;
private:
    void registerEntry(const std::string& modulePath, const Decl* decl,
                       const std::string& name, bool isMeta);

    const meta::CrossModuleContext* ctx_ = nullptr;
    std::vector<std::unique_ptr<TypeEntry>> entries_;
    std::unordered_map<std::string, std::vector<const TypeEntry*>> byName_;
    std::unordered_map<const Decl*, const TypeEntry*> byDecl_;
};

} // namespace Aura::ct

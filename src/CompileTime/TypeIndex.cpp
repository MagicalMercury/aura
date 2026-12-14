#include "TypeIndex.h"
#include "AST/Stmt.h"

namespace Aura::ct {

void TypeIndex::addModule(const std::string& modulePath, const Program& prog) {
    for (const auto& d : prog.decls) {
        std::string name;
        bool isMeta = false;
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get()))            name = t->name;   // enum 也是 TypeDecl
        else if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))  name = i->name;
        else if (auto* m = dynamic_cast<const MetaTypeDecl*>(d.get())) { name = m->name; isMeta = true; }
        if (name.empty()) continue;
        byName_[name].push_back(TypeEntry{name, d.get(), modulePath, d->isPublic, isMeta, nextId_++});
    }
}

const TypeEntry* TypeIndex::find(const std::string& name, const std::string& fromModule,
                                 bool* ambiguous) const {
    if (ambiguous) *ambiguous = false;
    const auto it = byName_.find(name);
    if (it == byName_.end()) return nullptr;
    // D31：#type 优先（审查 🟡-5，防 id 取到运行期条目）
    for (const auto& e : it->second)
        if (e.isMeta && e.modulePath == fromModule) return &e;
    for (const auto& e : it->second)
        if (e.modulePath == fromModule) return &e;
    const TypeEntry* found = nullptr;
    int pubCount = 0;
    for (const auto& e : it->second) {
        if (!e.isPublic) continue;
        found = &e;
        ++pubCount;
    }
    if (pubCount > 1) {
        if (ambiguous) *ambiguous = true;
        return nullptr;
    }
    return found;
}

} // namespace Aura::ct

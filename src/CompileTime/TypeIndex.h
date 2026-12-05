#pragma once
// feature-21 Phase 5：类型索引（运行期类型 + #type；统一条目 id）
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {
struct Program;
struct Decl;
} // namespace Aura

namespace Aura::ct {

struct TypeEntry {
    std::string name;
    const Decl* decl = nullptr;
    std::string modulePath;
    bool isPublic = false;
    bool isMeta = false;        // #type
    uint32_t id = 0;            // 全局条目 id（1 起；0 = 未知）
};

class TypeIndex {
public:
    void addModule(const std::string& modulePath, const Program& prog);
    const TypeEntry* find(const std::string& name, const std::string& fromModule,
                          bool* ambiguous = nullptr) const;
private:
    std::unordered_map<std::string, std::vector<TypeEntry>> byName_;
    uint32_t nextId_ = 1;
};

} // namespace Aura::ct

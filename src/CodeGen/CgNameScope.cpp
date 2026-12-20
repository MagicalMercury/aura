// ============================================================
// bug-184：C++ 名作用域栈（「一个 Aura 名 → 唯一 C++ 名」的映射）
//
// 背景（缺陷本体见 issues/bugs/bug-184-codegen-scope-shadowing.md）：
//   Aura 语言层存在**两层作用域而生成的 C++ 只有一层同名**的形态：
//     · 形参 vs 函数体首层 `let`（Sema：checkFunBody 进 Function 层后，
//       checkBlock 又进块层 ⇒ 两层；C++ 里形参与函数体首层同为函数作用域）
//     · for 迭代变量 vs 循环体首层 `let`
//     · 嵌套块同名 `let`（内层遮蔽外层）
//   同名映射到同一 C++ 名时，内层声明**遮蔽**外层，于是
//     ① 按名表（C.syms.gcRootTypes_ / C.syms.viewRootTypes_ …）被内层类型覆盖、块退出无恢复
//        ⇒ 外层后续引用按内层类型生成（错的 `.get()` / 错的根化）；
//     ② `<var>_raw`、句柄对象等同名同址，C++ 语义即错。
//   这与 bug-182 是同一缺陷的两侧：bug-182 在 **Sema** 拦截「同层重复声明」，
//   本文件处理**跨层同名遮蔽**在 CodeGen 侧的名字消歧。
//
// 设计铁律：
//   1. **外层永远不改名**。只有「从内向外查到同名」的内层声明才得到 `<base>_<n>`。
//      ⇒ 无同名冲突的代码，cppName 恒等于 `safeName(auraName)` ⇒ 产物逐字不变
//        （全量 md5 基线零漂移是硬验收项）。
//   2. 栈底（全局层）永不出栈：模块级名称在所有函数体之外仍须可解析。
//   3. **不改** Aura 符号语义：符号表 / symbolIndexAt / Sema 判据一律按 Aura 索引，
//      本栈只承担「源码名 → C++ 变量名」的最后一跳。
//   4. 不参与成员/字段名（`obj.field` 的 field 部分），也不碰 `this` / 内置绑定 ——
//      那些不过声明点，解析时自然回落到 `safeName`。
// ============================================================

#include "CgNameScopes.h"
#include "CgGuards.h"
#include "CgTypeSystem.h"
#include "CgDeclEmitter.h"
#include "CgStmtEmitter.h"
#include "CgExprEmitter.h"

namespace Aura {

void CgNameScopes::pushCgNameScope() {
    // ⚠️ 首次 push 前必须**先垫上全局层 L0**：否则本次 emplace 出来的层在栈里是唯一
    //   一层（size==1），`popCgNameScope` 的栈底守卫（size>1 才弹）会把它当成 L0 永不
    //   弹出 ⇒ 该函数的形参名泄漏到全局层，后续同名 `let` 被误判冲突而改名。
    //   （实战：H5/G4 spawn 用例里 `bump` 的形参 `b` 泄漏，导致 `main` 的 `let b` 变 `b_1`。）
    // feature-24 批 9（S2）：逻辑抽出到 CgGuards.h 的共享 helper（CgNameScopeGuard 共用）。
    cgPushNameScope(C);
}

void CgNameScopes::popCgNameScope() {
    // 栈底（全局层）永不出栈，见设计铁律 2。
    cgPopNameScope(C);
}

void CgNameScopes::registerCgName(const std::string& auraName) {
    if (C.names.cgNameScopes_.empty()) C.names.cgNameScopes_.emplace_back();
    // 形参 / for 迭代变量 / 接收者：占据当前层但**保留原名**。
    //   它们在自己那层必然是首次出现，C++ 名 == safeName。
    C.names.cgNameScopes_.back()[auraName] = meta::AuraNames::safeName(auraName);
}

std::string CgNameScopes::declareCgName(const std::string& auraName) {
    if (C.names.cgNameScopes_.empty()) C.names.cgNameScopes_.emplace_back();
    const std::string base = meta::AuraNames::safeName(auraName);

    // 从内向外查同名。当前层也查：Sema 已禁止同层重复声明（bug-182），
    //   真出现说明诊断缺失 ⇒ 按冲突处理（防御性，宁可生成 x_1 也不要坏 C++）。
    bool conflict = false;
    for (auto it = C.names.cgNameScopes_.rbegin(); it != C.names.cgNameScopes_.rend(); ++it) {
        if (it->find(auraName) != it->end()) { conflict = true; break; }
    }

    std::string cppName = base;
    if (conflict) {
        // `C.names.cgNameSeq_` 按 base 计数并**持久推进**（不回收）：同一 base 的第 k 次冲突
        // 得到 `base_k`。跳过已被任何层占用为 cppName 的候选（用户可能自己写了 `x_1`）。
        int& n = C.names.cgNameSeq_[base];
        for (;;) {
            ++n;
            cppName = base + "_" + std::to_string(n);
            bool taken = false;
            for (auto it = C.names.cgNameScopes_.rbegin(); it != C.names.cgNameScopes_.rend() && !taken; ++it) {
                for (const auto& kv : *it) {
                    if (kv.second == cppName) { taken = true; break; }
                }
            }
            if (!taken) break;
        }
    }

    C.names.cgNameScopes_.back()[auraName] = cppName;
    return cppName;
}

std::string CgNameScopes::resolveCgName(const std::string& auraName) const {
    // 从当前层向外：与 C++ 的遮蔽规则一致（最近一次声明生效）。
    for (auto it = C.names.cgNameScopes_.rbegin(); it != C.names.cgNameScopes_.rend(); ++it) {
        auto f = it->find(auraName);
        if (f != it->end()) return f->second;
    }
    return meta::AuraNames::safeName(auraName);   // 全局名 / 内置名 / 未经声明点：回落原名
}

} // namespace Aura

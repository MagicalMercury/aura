#include "CodeGen.h"
#include "../Sema/SemAnalyzer.h"
#include "MetaCollect.h"   // feature-18 P3：MetaCollector / MetaMerger / MetaSymbolRec / MetaTypeRec
#include "MetaEmit.h"      // feature-18 P3：thunkSignature / emitTablesInline
#include <algorithm>
#include <cstring>         // feature-21 P8 阶段 3：fillVariantPayload 的 float 位模式 memcpy
#include <filesystem>
#include <sstream>
#include <unordered_set>

namespace Aura {

// ============================================================
// CodeGenConfig
// ============================================================

void CodeGenConfig::setConfig(const SemAnalyzer& sema) {
    ioSync = sema.getIoSync();
}

// ============================================================
// 构造 & 主入口
// ============================================================

CodeGenerator::CodeGenerator(DiagnosticEngine& diag) : diag_(diag) {
}

// ============================================================
// feature-14 P2（§3.5 隐式 future）——future 变量登记 / 别名链解析
//
// 语义：sync 块内 `let a = workerA(io)` 不立即等待——a 绑定 lazy task，
// 真正的等待推迟到「a 被当值消费」的那一刻（消费点就地 co_await）。
// 见 change.md §3.5 与 §8.3 约束 1（块外保持现状）。
// ============================================================

void CodeGenerator::registerFutureVar(const std::string& name, FunctionGenContext& c) {
    if (name.empty()) return;
    // 重新登记同一名字 → 抹掉旧的别名边（避免 t2 仍指向已换值的源头）
    clearFutureVar(name, c);
    c.futureVars.insert(name);
}

void CodeGenerator::clearFutureVar(const std::string& name, FunctionGenContext& c) {
    if (name.empty()) return;
    // `name = <新值>` 覆盖同名变量 → 该名字不再是 future（load-store 值语义，
    // 与 map 的 key-only set 语义一致；GC-2 下析构已完成的帧无副作用）。
    c.futureAliasOf.erase(name);
    for (auto it = c.futureAliasOf.begin(); it != c.futureAliasOf.end(); ) {
        if (it->second == name) it = c.futureAliasOf.erase(it);
        else ++it;
    }
}

// 批 F（bug-203）：消费点已 `co_await` 兑现过的 future，不得在块尾再驱动一次 ——
//   失败的 task 被二次 `co_await` 会再 throw（`await_resume` 见 has_error_ 仍 true），
//   导致同一次失败上报两次、第二次还绕过使用点的 try/catch。
//   按**源头名**（resolveFutureVar 的结果）移除；所有层都删（future 可在外层声明、
//   内层消费；别名链由调用方解好传入）。
void CodeGenerator::unregisterFutureForDrive(const std::string& name) {
    if (name.empty()) return;
    for (auto& frame : futureBlockStack_) {
        auto& names = frame.names;
        names.erase(std::remove(names.begin(), names.end(), name), names.end());
    }
}

// ============================================================
// feature-14 U5（change.md §3.5「U5 驱动语句生成」）
//
// 登记 / 块尾驱动生成。与 registerFutureVar 的关系见 CodeGen.h 的注释：
//   ctx().futureVars         = 此刻活跃（消费点即 clear）
//   futureBlockStack_   = 本块声明过的全部（块尾驱动用）
// ============================================================

void CodeGenerator::registerFutureForDrive(const std::string& name) {
    if (name.empty()) return;
    if (futureBlockStack_.empty()) return;   // 防御：块外登记不产生驱动
    auto& names = futureBlockStack_.back().names;
    for (auto& n : names) if (n == name) return;   // 已登记（同名重声明）→ 幂等
    names.push_back(name);
}

void CodeGenerator::genFutureDrive(std::ostream& cpp,
                                   const FutureBlockFrame& frame) {
    if (frame.names.empty()) return;


    // (乙1) 异常语义（change.md §3.5「未消费 future 的异常语义」）：
    //   驱动**全部** future 到完成（强保证，不因首个异常中断），
    //   记录**首个** aura_rt::Error 值，其余仅 stderr 记录，末尾重抛。
    //
    // GC 根化：Error 内嵌 GcString*（runtime/types.h 的 kind/message），而协程帧
    //   不在 GC 保守扫描范围（registerStackRoots 全仓仅 task.cpp 一处 = 仅 main 帧）
    //   → 跨驱动语句存活期间必须显式根化，否则驱动下一个 future 时若触发 compact，
    //     搬运走的 message（`_u5err<sfx>.message`）会悬垂，末尾 throw 出悬垂指针 → 用户 try-catch UAF。
    //   形态对齐既有做法 src/CodeGen/StmtTry.cpp（现为 `_tk_hold` + 5 个 Ref 句柄）。
    //   kind 理论安全（intern_string 注册为全局根），
    //   但保持一致根化，防将来 kind 来源变化。
    //
    // ⚠️ 现在用 `Error _u5err<sfx>` 直存 + 5 个 Ref 句柄绑成员地址
    //    （非 optional ⇒ 成员地址恒有效 ⇒ 可安全绑 Ref 句柄）。
    // ⚠️ 无 sync 上下文（u5ErrSuffix_ 为空：理论上仅 sync 块内会声明 future，
    //    此处兜底为「裸驱动，不做异常包裹」，避免生成引用未声明变量的代码）。
    std::string sfx = u5ErrSuffix_;
    if (!sfx.empty()) {
        writeLine(cpp, "try { co_await " + frame.names[0] + "; } catch (const aura_rt::Error& _u5e" +
                       sfx + ") {");
        indentLevel_++;
        writeLine(cpp, "if (!_u5has" + sfx + ") { _u5has" + sfx + " = true; _u5err" + sfx +
                       " = _u5e" + sfx + "; }");
        writeLine(cpp, R"(else { std::fprintf(stderr, "[aura_rt] additional sync error\n"); aura_rt::formatErrorStack(_u5e)" + sfx + "); }");
        indentLevel_--;
        writeLine(cpp, "}");
    } else {
        writeLine(cpp, "co_await " + frame.names[0] + ";");
    }
    for (size_t i = 1; i < frame.names.size(); ++i) {
        if (!sfx.empty()) {
            writeLine(cpp, "try { co_await " + frame.names[i] + "; } catch (const aura_rt::Error& _u5e" +
                           sfx + ") {");
            indentLevel_++;
            writeLine(cpp, "if (!_u5has" + sfx + ") { _u5has" + sfx + " = true; _u5err" + sfx +
                           " = _u5e" + sfx + "; }");
            writeLine(cpp, R"(else { std::fprintf(stderr, "[aura_rt] additional sync error\n"); aura_rt::formatErrorStack(_u5e)" + sfx + "); }");
            indentLevel_--;
            writeLine(cpp, "}");
        } else {
            writeLine(cpp, "co_await " + frame.names[i] + ";");
        }
    }
}

std::string CodeGenerator::resolveFutureVar(const std::string& name, FunctionGenContext& c) const {
    if (name.empty() || !c.futureVars.contains(name)) return {};
    // 沿别名链走到源头；带步数上限防环（正常登记不会成环，防御性）
    std::string cur = name;
    for (int guard = 0; guard < 64; ++guard) {
        auto it = c.futureAliasOf.find(cur);
        if (it == c.futureAliasOf.end()) break;
        if (!c.futureVars.contains(it->second)) break;   // 链尾已被注销
        if (it->second == cur) break;
        cur = it->second;
    }
    return cur;
}

// ============================================================
// 跨模块缺陷族 145/146/147：`imports_` 查询（声明见 CodeGen.h）
// ============================================================

// bug-147：裸名符号归属。非别名 import 的导出符号在 C++ 侧住在 `aura_mod_<mod>` 里，
//   而 Aura 侧允许裸名引用（`import "lib.aura"` 后直接写 `twice(3)`）⇒ 不加前缀即坏 C++。
std::string CodeGenerator::importedSymbolNs(const std::string& name) const {
    if (name.empty()) return {};
    // ① 本模块优先（简报 §2.1 的第一优先级）：声明级符号名。
    //    ⚠️ 只查**声明级**集合；局部变量遮蔽导入函数（`let twice = fun …`）那一形态
    //       到不了这里——callee 的 inferredType 为 `CallableSemType` ⇒ genCallExpr 的
    //       erasedCallee 分支已提前 return（ExprCall.cpp:296）。
    if (declaredFunNames_.contains(name)) return {};
    if (registeredTypes_.contains(name)) return {};   // record / 堆类型名
    if (interfaceNames_.contains(name)) return {};
    if (importNsNames_.contains(name)) return {};     // 命名空间别名本身
    // 本模块 let 绑定的可调用值（闭包 / 方法值 / 协程闭包）——它们可能是**具名**调用
    // （`let f = fun(x: int) -> int { … }; f(3)`），不能加导入前缀。
    if (closureTaskVars_.contains(name) || callableObjVars_.contains(name)
        || uClosureVars_.contains(name) || gcULetVarNames_.contains(name)
        || coroClosureNames_.contains(name))
        return {};
    // ② 别名 import 不参与裸名归属：`alias.name` 是显式限定，走 MethodCallExpr 的
    //    `::` 既有通路（红线：别名 import 的产物逐字不变）。
    // ③ 非别名 import：命中即归属其命名空间。取**第一个**匹配 —— 与 Sema
    //    `importExports` 的 `defineGlobal`（先到先得、后者被拒）同序，保持一致。
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.alias.empty() || !imp.exports) continue;
        if (imp.exports->funcs.contains(name) || imp.exports->ctors.contains(name)
            || imp.exports->types.contains(name))
            return imp.nsName;
    }
    return {};
}

// bug-146（非别名形态）：跨模块构造的命名空间查询。与 `importedSymbolNs` 的分工：
//   那个答「这个名字在谁的命名空间里」，这个答「这个名字是不是一个**可构造的** record」——
//   判据只看 `exports->ctors`（Sema 对「有显式构造函数」的 record 才导出 ctor，
//   SemAnalyzer.cpp:374 的 `sym.ctorDeclared`）⇒ 无构造函数的跨模块 record 不会被
//   误生成 `ns::C_ctor(...)`（那种形态只能用记录字面量，Aura 语义如此）。
std::string CodeGenerator::importedCtorNs(const std::string& name) const {
    if (name.empty()) return {};
    if (registeredTypes_.contains(name)) return {};   // 本模块 record 的构造优先
    if (declaredFunNames_.contains(name)) return {};  // 本模块函数名同形（防御）
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.alias.empty() || !imp.exports) continue;
        if (imp.exports->ctors.contains(name)) return imp.nsName;
    }
    return {};
}

// bug-147（类型名）：非别名 import 的裸类型名 → 完整 C++ 类型名。
//   与 `importedSymbolNs` 同一优先级；`EnumSemType` 是值类型（壳 struct）⇒ 不补 `*`，
//   其余（record / 泛型 record）是堆指针 —— 与 mapType 对 `ns.Type` 的既有口径一致
//   （TypeMap.cpp 的「跨模块类型都是堆指针」）。
std::string CodeGenerator::importedTypeCppName(const std::string& name) const {
    if (name.empty()) return {};
    if (registeredTypes_.contains(name)) return {};   // 本模块类型优先
    if (interfaceNames_.contains(name)) return {};
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.alias.empty() || !imp.exports) continue;
        auto tIt = imp.exports->types.find(name);
        if (tIt == imp.exports->types.end()) continue;
        // 「值语义」导出类型：enum（壳 struct）与 **interface**（视图/基类 struct）都不补 `*`。
        //   bug-147 遗留（接口类型名·L3）：接口的 C++ 形态是 `namespace ns { struct Shape {…} }`
        //   的**值视图** `{ 方法Fn..., GcObject* self }`（与本地 `interfaceNames_` 走同一条
        //   mapNamedType 路径、不补 `*`），只有 record 是堆指针。
        const bool isValueLike = tIt->second
            && (dynamic_cast<const EnumSemType*>(tIt->second.get()) != nullptr
                || dynamic_cast<const InterfaceSemType*>(tIt->second.get()) != nullptr);
        return imp.nsName + "::" + name + (isValueLike ? "" : "*");
    }
    return {};
}

// bug-147 遗留（接口类型名·L3）：跨模块 record 的 C++ 命名空间名。
//   为什么需要：`genRecordToViewIIFE`（UnionBoxing.cpp）要把 record → 接口视图物化成
//   `<ns>::<Rec><Iface>::view(gcConstruct<...>(…))`，适配器符号住在**依赖模块的命名空间**
//   里（lib 的 mlegacy_lib.aura.h 生成 `struct PtShape final : GcObject`）。
//   而传入的 recName 是 Sema 侧 canonicalName：别名 import 形如 `alias::Rec`，
//   非别名 import 就是裸 `Rec` —— 两者都不是 C++ 名。
//   返回空串 = 本模块 record（调用点用 recName 原样，产物逐字节不变）。
//   ⚠️ 优先级与 importedTypeCppName 一致：本模块声明优先；别名必须逐字匹配（不同别名
//      导入同名 record 时不能串到别的命名空间）。
std::string CodeGenerator::importedRecordNs(const std::string& recName) const {
    if (recName.empty()) return {};
    std::string alias, bare = recName;
    if (const auto pos = recName.find("::"); pos != std::string::npos) {
        alias = recName.substr(0, pos);
        bare = recName.substr(pos + 2);
    }
    // 泛型实例名（`Box<int32_t>`）在导出表里以基名登记
    std::string base = bare;
    if (const auto lt = base.find('<'); lt != std::string::npos) base = base.substr(0, lt);
    if (registeredTypes_.contains(base) || registeredTypes_.contains(bare)) return {};
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.exports) continue;
        if (imp.alias != alias) continue;
        auto tIt = imp.exports->types.find(base);
        if (tIt == imp.exports->types.end() || !tIt->second) continue;
        if (dynamic_cast<const RecordSemType*>(tIt->second.get()) == nullptr) continue;
        return imp.nsName;
    }
    return {};
}

// bug-155：record canonicalName → header/impl 双侧合法的 C++ 类名（唯一加工点，见 CodeGen.h）。
//   为什么不能只靠 mapType：`mapType`（AST 侧）走 `importedTypeCppName` 才补前缀，而
//   SemType 侧的 record 名有**至少两个**出口 —— `mapSemType` 的 Record 分支与
//   `genLetStmt` 的无标注声明（`StmtLet.cpp:155` 原本直接 `canonicalName + "*"`）——
//   两处都必须过本函数，否则修一处漏一处（实测：只改 mapSemType 后 `let b = k(7)`
//   仍生成裸 `Box*`）。
std::string CodeGenerator::recordCppName(const std::string& canonicalName) const {
    if (canonicalName.empty()) return canonicalName;
    if (canonicalName.find("::") != std::string::npos) return canonicalName;
    if (std::string ns = importedRecordNs(canonicalName); !ns.empty())
        return ns + "::" + canonicalName;
    return canonicalName;
}

// bug-168：跨模块（导入）enum 的 C++ 命名空间名。与 `importedRecordNs` 逐条同构，
//   只把导出条目的类型判据从 RecordSemType 换成 EnumSemType（enum 是**值类型**，
//   调用点不补 `*`）。
std::string CodeGenerator::importedEnumNs(const std::string& enumName) const {
    if (enumName.empty()) return {};
    std::string alias, bare = enumName;
    if (const auto pos = enumName.find("::"); pos != std::string::npos) {
        alias = enumName.substr(0, pos);
        bare = enumName.substr(pos + 2);
    }
    std::string base = bare;
    if (const auto lt = base.find('<'); lt != std::string::npos) base = base.substr(0, lt);
    if (registeredTypes_.contains(base) || registeredTypes_.contains(bare)) return {};
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.exports) continue;
        if (imp.alias != alias) continue;
        auto tIt = imp.exports->types.find(base);
        if (tIt == imp.exports->types.end() || !tIt->second) continue;
        if (dynamic_cast<const EnumSemType*>(tIt->second.get()) == nullptr) continue;
        return imp.nsName;
    }
    return {};
}

// bug-168：enum 的 C++ 壳名唯一加工点（`mapSemType` 的 Enum 分支与 `StmtMatch` 的
//   tag 比较共用；详见 CodeGen.h 声明的完整说明）。
std::string CodeGenerator::enumCppShellName(const EnumSemType& en) const {
    const std::string& shell = en.canonicalName.empty() ? en.name : en.canonicalName;
    if (shell.empty()) return {};
    const std::string safe = safeName(shell);
    // ① 别名 import：Sema 的 `qualifyRecordTypes` 已把模块**别名**写进 declModule
    //    （产物顶部有 `namespace <alias> = aura_mod_x;`）⇒ 直接用。
    if (!en.declModule.empty()) return en.declModule + "::" + safe;
    // ② 非别名 import：declModule 恒空，查导出表把裸名翻成 `aura_mod_x::`。
    if (const std::string ns = importedEnumNs(shell); !ns.empty())
        return ns + "::" + safe;
    // ③ 本模块声明 ⇒ 裸名（产物逐字节不变）。
    return safe;
}

// bug-171：适配器 C++ 名的两维度（名字 + **归属模块**；完整说明见 CodeGen.h 的声明处）。
//   归属判据（Lead 简报 §1.1）：
//     · `recordMethodIface_` 有该 record 的键 ⇒ **本模块**声明了它的 impl 方法
//       ⇒ 适配器由**本编译单元**生成 ⇒ 裸名（生成点与调用点都在本模块命名空间内）；
//     · 否则维持既有 `importedRecordNs`（跨模块 impl 的适配器住在**record 的模块**里，
//       这是 bug-145 的既有形态；S3 才涉及「其他模块调用本模块 impl」的反向场景）。
//   🔴 这条判据是 171 的 ③ 号损坏点的根：改前 `genRecordToViewIIFE` 一律按 record 的模块
//      算前缀 ⇒ 把本模块生成的适配器写成 `aura_mod_ct_lib::PtLocalShape`。
CodeGenerator::AdapterName CodeGenerator::ifaceAdapterCppName(
        const std::string& recordKey, const std::string& ifaceName) const {
    AdapterName out;
    // bug-209（批 G）：接口名可能是别名限定形态 `lib.Shape`（Parser 保留点号链的 implInterface
    //   原文 / recordMethodIface_ 的值）。适配器 C++ 名的接口后缀恒为**裸接口名**
    //   （与 genRecordToViewIIFE 从视图 C++ 类型剥到最后一段的口径一致）⇒ 取最后一个 '.' 之后。
    std::string ifaceBare = ifaceName;
    if (const auto dot = ifaceBare.rfind('.'); dot != std::string::npos)
        ifaceBare = ifaceBare.substr(dot + 1);
    out.bare = safeName(recordKey) + ifaceBare;
    if (!recordMethodIface_.contains(recordKey))
        out.ns = importedRecordNs(recordKey);
    return out;
}

// bug-153：record 的成员是否**方法**（而非字段）—— 方法值物化的唯一判据（见 CodeGen.h）。
//   为什么需要统一：`recordMethods_` 只登记**本模块**声明的方法（`CodeGen.cpp` 第一遍，
//   键 = `MethodDecl::receiverType`），跨模块 record 的方法名根本不在表里 ⇒ 三个消费点
//   （`genMemberAccess` / `genFnRefCallableObjValue` / `genErasedInitValue`）各自查表
//   会全 miss ⇒ 回退通用成员访问，生成 `p.get()->get`（g++：方法引用无法转 CallableObj）。
bool CodeGenerator::isRecordMethodValue(const RecordSemType& rec,
                                        const std::string& member) const {
    std::string recKey = rec.canonicalName;
    if (const size_t lt = recKey.find('<'); lt != std::string::npos) recKey = recKey.substr(0, lt);
    // ① 本模块声明的方法：保持既有优先序（字段与方法同名时也按方法处理，与改动前一致）
    if (const auto mIt = recordMethods_.find(recKey);
        mIt != recordMethods_.end() && mIt->second.contains(member))
        return true;
    // ② 字段优先（镜像 Sema `inferMemberAccess` 的 record 分支：先查字段再查方法表）——
    //    函数类型的**字段**（闭包槽）绝不能按方法包装，否则生成 `cap_recv->f(...)` 坏 C++。
    for (const auto& f : rec.fields)
        if (f.name == member) return false;
    // ③ 既非本模块方法、又非字段 ⇒ 跨模块方法（Sema 侧由 `findRecordMethod` 经
    //    `importedMethods_` 命中才可能返回 FuncSemType）。
    return true;
}

// bug-147 遗留（接口类型名·L3）：`cppType` 是否为某个 import 导出的**接口值视图**。
//   跨模块接口在 C++ 侧住在依赖模块命名空间里（lib 的 header 生成
//   `namespace aura_mod_x { struct Shape { 方法Fn..., GcObject* self }; }`），
//   `importedTypeCppName` 对接口不补 `*` ⇒ 形态正是 `ns::Iface`。
bool CodeGenerator::isImportedIfaceViewTypeName(const std::string& cppType) const {
    if (cppType.empty()) return false;
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.exports) continue;
        // 前缀有两种形态，必须都认：
        //   ① 非别名 import（以及 genRecordToViewIIFE 拼出的适配器名）走 `aura_mod_x::`；
        //   ② **别名** import 的 mapType 走 `alias::` —— 产物顶部生成了
        //      `namespace alias = aura_mod_x;`（见 mapType 的 namespacePrefix 分支），
        //      实测 `let s: lib.Shape` 的类型正是 `lib::Shape`。
        const std::string nsPrefix = imp.nsName + "::";
        const std::string aliasPrefix = imp.alias.empty() ? std::string() : (imp.alias + "::");
        std::string rest;
        if (cppType.rfind(nsPrefix, 0) == 0) rest = cppType.substr(nsPrefix.size());
        else if (!aliasPrefix.empty() && cppType.rfind(aliasPrefix, 0) == 0)
            rest = cppType.substr(aliasPrefix.size());
        else continue;
        if (const auto lt = rest.find('<'); lt != std::string::npos) rest = rest.substr(0, lt);
        auto it = imp.exports->types.find(rest);
        if (it != imp.exports->types.end() && it->second
            && dynamic_cast<const InterfaceSemType*>(it->second.get()) != nullptr)
            return true;
    }
    return false;
}

// bug-147 遗留（接口类型名·L3）：带命名空间前缀的**接口**标注（别名 import 的 `lib.Shape`）。
//   跨模块接口在 C++ 侧是**值视图** `ns::Shape`（= { 方法Fn..., GcObject* self }），
//   与本地接口同一形态 ⇒ `mapType` 的命名空间前缀分支**不得补 `*`**
//   （补了会生成 `Shape* s_raw = p.get();`，g++ `cannot convert 'Pt*' to 'Shape*'`）。
//   判据 = 该标注所属 import 的**导出表种类**（`exports->types[name]` 是 InterfaceSemType）。
//   ⚠️ 为什么不用 `n.inferredType`：类型标注节点的回填只保证在**类型解析过**的路径上，
//      而 `mapType` 还有「函数签名/字段声明」等不经 resolveType 的调用点 ⇒ 单靠它会漏
//      （实测别名 let 形态就是漏的）。导出表判据与查询点无关，恒可用。
bool CodeGenerator::isImportedIfaceTypeName(const NamedType& n) const {
    if (n.namespacePrefix.empty()) return false;
    if (n.inferredType && dynamic_cast<const InterfaceSemType*>(n.inferredType) != nullptr)
        return true;
    std::string auraFull;    // `lib.Shape`（源码形态）
    std::string cppFull;     // `aura_mod_x::Shape`（C++ 形态）
    for (auto& ns : n.namespacePrefix) { auraFull += ns + "."; cppFull += ns + "::"; }
    auraFull += n.name;
    cppFull += n.name;
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.exports || imp.alias.empty()) continue;
        if (auraFull != (imp.alias + "." + n.name) && cppFull != (imp.nsName + "::" + n.name))
            continue;
        auto it = imp.exports->types.find(n.name);
        return it != imp.exports->types.end() && it->second
            && dynamic_cast<const InterfaceSemType*>(it->second.get()) != nullptr;
    }
    return false;
}

// bug-145：跨模块显式 impl 合入 `interfaceImplementations_`。
//   读点（ExprCall 的 `str(obj)` / ExprBinary 的比较 / StmtControl 的 for-in /
//   DeclGen 的基类实例化）全部以 **`SemType::canonicalName`** 查键 ⇒ 合入键必须
//   归一成导入侧的 canonicalName 形态：`alias + "::" + 导出侧键`
//   （= Sema `importExports` 的 qkey，SemAnalyzer.cpp:308-312，与
//   `qualifyRecordTypes` 产出的 canonicalName 逐字同构；非别名 import 的 alias 为空
//   ⇒ 不加前缀，同样与 Sema 一致）。**这是本 bug 最容易做错的一步**。
void CodeGenerator::collectImportedImpls() {
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.exports) continue;
        const std::string prefix = imp.alias.empty() ? std::string() : (imp.alias + "::");
        for (const auto& [key, recs] : imp.exports->impls) {
            auto& byIface = interfaceImplementations_[prefix + key];
            for (const auto& rec : recs) {
                if (rec.iface.empty()) continue;
                // 接口泛型实参：与本地收集段（本文件 generate() 的 ImplRec 分支）
                // 同款语义 —— `implTypeArgs` 是依赖模块常驻的 AST，现解析成 C++ 名。
                // 无实参（Stringer / Comparable 等裸 impl）⇒ 空 vector，与本地一致。
                std::vector<std::string> argCpp;
                if (rec.implDecl)
                    for (auto& ta : rec.implDecl->implTypeArgs)
                        argCpp.push_back(ta ? mapType(*ta) : "???");
                byIface[rec.iface] = std::move(argCpp);
            }
        }
    }
}

// bug-210（批 G）：跨模块 impl 方法**直调分派**数据源。
//   背景：bug-171 单轨后方法体从 `struct Rec::method` 搬进依赖模块的 `Adapter::methodImpl`
//   （模块 A 生成），但调用点改写表 `recordMethodIface_` 只从本模块 AST 收集 ⇒ 模块 B 的
//   `p.to_string()` 查不到 ⇒ 退化成员调用 `p->to_string()` ⇒ 链接 undefined（方法体在适配器）。
//   修法：从 `exports->impls` 的 `ImplRec.implDecl` 补一张**独立**表（不并进 recordMethodIface_，
//   因为后者还被用来判「适配器在不在本模块」；并进去会让 bug-171 的归属判据把依赖模块的
//   适配器误当本模块的）。调用点命中后发 `<record 模块 ns>::<Rec><Iface>::methodImpl(recv, …)`。
//   ⚠️ 时序：判断某方法在依赖模块适配器里是否真的声明过 `Impl` 要走 `ifaceMethodHasAdapterImpl`
//      （读 allIfaces_）⇒ 本函数必须在 allIfaces_ 装填之后调用（generate() 第一遍末尾）。
void CodeGenerator::collectImportedImplAdapters() {
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.exports) continue;
        const std::string prefix = imp.alias.empty() ? std::string() : (imp.alias + "::");
        for (const auto& [key, recs] : imp.exports->impls) {
            const std::string recKey = prefix + key;   // 与 record canonicalName / interfaceImplementations_ 同键
            for (const auto& rec : recs) {
                if (rec.iface.empty() || !rec.implDecl) continue;
                const std::string& method = rec.implDecl->name;
                // 与依赖模块生成适配器**同一判据**（genIfaceAdapter* 跳过默认方法 / CppBridge /
                // 自由泛型方法 ⇒ 它们没有 `Impl` 声明，不能走单轨；否则 g++ no declaration matches）。
                if (!ifaceMethodHasAdapterImpl(rec.iface, method)) continue;
                importedImplMethodIface_[recKey][method] = rec.iface;
                importedImplAdapters_.insert(recKey + "." + method);
            }
        }
    }
}

// bug-210：跨模块 impl 方法适配器的 C++ 全名。
//   适配器归属 = impl 声明所在模块 = record 的声明模块（跨模块 impl 的 impl 在记录自己的模块里写）
//   ⇒ 命名空间前缀必须用 `importedRecordNs(recKey)`，适配器名 = `safeName(裸 record 名) + 裸接口名`
//   （与依赖模块里 `genIfaceAdapter` 生成的 `<Rec><Iface>` 同源；别名 import 的 recKey 是
//   `lib::Pt`，不能直接拿它拼名，否则会出 `lib::PtStringer`）。
std::string CodeGenerator::importedImplAdapterCppName(
        const std::string& recordKey, const std::string& ifaceName) const {
    const std::string recNs = importedRecordNs(recordKey);
    std::string recBare = recordKey;
    if (const auto sc = recBare.rfind("::"); sc != std::string::npos)
        recBare = recBare.substr(sc + 2);
    std::string ifaceBare = ifaceName;
    if (const auto dot = ifaceBare.rfind('.'); dot != std::string::npos)
        ifaceBare = ifaceBare.substr(dot + 1);
    const std::string bare = safeName(recBare) + ifaceBare;
    return recNs.empty() ? bare : (recNs + "::" + bare);
}

// bug-159：把导入模块导出的「函数接口形参表」并入 `fnInterfaceParams_`。
//   为什么必须走导出表：跨模块信息只能经 `ModuleExports`（bug-147/148/155/158 同一经验）；
//   在调用点判「实参是 record 且形参是接口」= 第二份判据，必复发。
//   键形态（实测，不是推断）：非别名调用 `use_show(a)` 的 `calleeName` 是**裸函数名**；
//   别名 `lib.use_show(a)` 根本不进 `genCallExpr`（走 `ExprMethodCall.cpp` 的 isNs 链）
//   ⇒ 这里只并入**非别名** import 的条目，不做任何键归一（键就是导出侧函数名，逐字）。
//   本模块同名函数优先：`DeclFun.cpp` 的 `fnInterfaceParams_.erase(decl.name)` 会在 A 遍
//   覆盖；此处再显式跳过本模块已声明的函数名，避免并入后与本模块条目混在一起。
void CodeGenerator::collectImportedFnIfaceParams(const Program& program) {
    std::unordered_set<std::string> localFns;
    for (auto& d : program.decls)
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) localFns.insert(f->name);
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.exports || !imp.alias.empty()) continue;
        for (const auto& [fnName, ifaceParams] : imp.exports->funcIfaceParams) {
            if (localFns.contains(fnName)) continue;
            auto& dst = fnInterfaceParams_[fnName];
            for (const auto& ip : ifaceParams) dst.push_back(ip);
        }
    }
}

// bug-160：把导入模块导出的「**方法**接口形参表」并入 `methodInterfaceParams_`。
//   键形态（打点实测，不是推断）：跨模块 record 的**方法调用** `b.give(a)` 走的是普通方法
//   调用（`isNs=0`），`recvTypeKey` 取值 ——
//     · 非别名 import：裸 record 名 `Box`（与导出侧键 `<Rec>.<method>` 逐字同形）；
//     · 别名 import：`lib::Box`（`<alias>::<Rec>`）⇒ 需加 `<alias>::` 前缀。
//   ⇒ **键归一只在本函数做一处**，`genMethodCall` 里的两次 `find` 一个字不动。
//   本模块同名方法优先：`DeclFun.cpp` 的 `regIface` 只 append 不 erase ⇒ 这里先跳过
//   「本模块 AST 里声明过的方法」，避免并入条目与本模块条目混在同一 vector。
void CodeGenerator::collectImportedMethodIfaceParams(const Program& program) {
    std::unordered_set<std::string> localMethods;
    for (auto& d : program.decls)
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get()))
            localMethods.insert(m->receiverType + "." + m->name);
    for (const auto& imp : imports_) {
        if (imp.isBuiltin || !imp.exports) continue;
        const std::string prefix = imp.alias.empty() ? std::string() : (imp.alias + "::");
        for (const auto& [key, ifaceParams] : imp.exports->methodIfaceParams) {
            const std::string fullKey = prefix + key;
            if (localMethods.contains(fullKey) || localMethods.contains(key)) continue;
            auto& dst = methodInterfaceParams_[fullKey];
            for (const auto& ip : ifaceParams) dst.push_back(ip);
        }
    }
}

CompileUnit CodeGenerator::generate(const Program& program,
                                     const std::string& moduleName,
                                     const std::vector<CodeGenImport>& imports,
                                     const std::string& nsName,
                                     const CodeGenConfig& config,
                                     const CrossModuleDefaults& crossDefaults,
                                     const CrossModuleParamSemTypes& crossParamSemTypes,
                                     const std::string& sourcePath,
                                     MetadataSink metaCollector) {
    sourceFile_ = sourcePath;     // feature-18 P2：Error.file 的真实来源
    // ---- feature-18 P3 §3.5(a)：与 sourceFile_ 同处赋值 ----
    nsName_          = nsName;    // §3.4(c)/V2：缓存的命名空间（genDecl 分派内没有 `unit`，只能用成员）
    metaCollector_   = metaCollector;  // per-module 收集目标（线程私有）；NullMetadata = 本趟不收集 ⇒ 不注入帧/行号（§11.11 门控）
    metaMode_        = config.metaMode;  // 🔴 O5：CodeGenerator 逐字段拷贝配置，**没有** config_ 成员
    reflectUsed_     = config.reflectUsed;   // 🔵 feature-21 P5-6（§10）：运行期注解表 gate（显式成员，M13）
    ioSync_ = config.ioSync;
    // feature-15 S6：帧级根表（逐字段拷贝，同 ioSync_；O5：无 config_ 成员）
    //   S9-C7：组位掩码已删，只剩恒真的总开关。
    frameRoots_ = config.frameRoots;
    crossDefaults_ = crossDefaults;   // C5.4: 跨模块函数默认参数表
    crossModuleParamSemTypes_ = crossParamSemTypes;  // bug-06: 跨模块函数形参 SemType 表
    // 跨模块缺陷族 145/146/147：缓存本单元的 import 表（含 `exports` 只读指针）。
    //   `imports` 是形参，A 遍之后不再可达；三处修复点（ExprCall 的裸名归属、
    //   ExprMethodCall 的别名构造、本文件末尾的跨模块 impl 合入）都要查它。
    imports_ = imports;

    CompileUnit unit;
    unit.moduleName = moduleName;
    unit.nsName     = nsName;

    std::ostringstream header, impl;
    headerStream_ = &header;
    implStream_   = &impl;

    // ---- feature-18 P3 §3.5(b)：External（多文件）模式注入 aura.meta.h ----
    // 🔴 O5：用成员 `metaMode_`（`config_` **不存在** —— CodeGenerator 逐字段拷贝配置）。
    // ⚠️ 置于 `aura_rt.h` **之前**：§4.1-③ 断言「External ⇒ unit.header 以 aura.meta.h 开头」。
    // ⚠️ **P3 原记「单文件 unit.header 逐字不变」的红线已于 P4a 批 2 作废**（见下方 P4a 段）：
    //    A7 的帧注入对**泛型函数**（体入 header，`DeclFun.cpp:190 needsHeader = !tparams.empty()`）
    //    必然改写单文件 header ⇒ 该「逐字不变」前提**本身已被 P4a 打破**，与 include 无关。
    //    ⇒ 现有效红线为：`test_codegen_meta.cpp` 的 **② InlineModeHeaderUnchanged**
    //      （「注入 collector」vs「不注入」两侧 header **逐字节一致**）——
    //      新增的 include 按 `metaMode_` 分支加 ⇒ **两侧同加 ⇒ 该断言仍成立**（批 2 已核）。
    if (metaMode_ == CodeGenConfig::MetaMode::External) {
        header << "#include \"aura.meta.h\"\n";
    }

    // 公共头
    header << "#include \"aura_rt.h\"\n";

    // ---- 🔴 feature-18 P4a 批 2（A7 的连带必需项，实施期实测发现）----
    // Inline（单文件）模式必须在此同时注入 `#include "meta.h"`：
    //   泛型函数/方法（模板 / auto 返回 —— `genFunDecl` 的 needsHeader 分支、`genMethodDecl`
    //   的 `!tparams.empty() || retType=="auto"`）的**函数体写在 header 段**，而 Inline 的
    //   `meta.h`（含 `aura_rt::meta::symbolIndexAt`）原只在 **metaImpl 段**（main.cpp 中
    //   header → metaImpl → impl 的次序）注入 ⇒ 帧注入行出现在 header 段时 `aura_rt::meta`
    //   尚未声明 ⇒ 生成码 `error: 'aura_rt::meta' has not been declared`（实测：
    //   `example/test.aura` 5 处，全在 header 段、全为本批注入行）。
    //   ⇒ 与 External 模式（header 首行已 `#include "aura.meta.h"`）对齐，此处补同效 include。
    // ⚠️ 该行**推翻了**上方 `:160` 注释所记的「单文件 unit.header 逐字不变」前提（该前提未
    //   预见「体入 header 的泛型函数」这一形态 —— 属 change.md §3.2 / 简报的前提缺口，
    //   已在批 2 回报 §1/§6 报红）。meta.h 只含 extern 声明 + inline 函数 ⇒ 无 multiple definition。
    if (metaMode_ != CodeGenConfig::MetaMode::External) {
        header << "#include \"meta.h\"\n";
    }

    // 生成 import 对应的 #include（头文件中包含依赖模块的 .h）
     for (auto& imp : imports) {
         if (imp.isBuiltin) {
             // 内置模块已通过 aura_rt.h 引入，此处生成注释说明
             header << "// using builtin: " << imp.path << "\n";
         } else {
            // 用户模块：相对路径 #include
            // bug-94：依赖产物的 #include 名须与该依赖的产物身份键一致
            //   （撞车工程 = 相对路径 slug；空串回落裸 stem ⇒ 既有产物逐字节不变）
            std::string depStem = imp.artifactKey.empty()
                ? std::filesystem::path(imp.path).stem().string()
                : imp.artifactKey;
            header << "#include \"" << depStem << ".aura.h\"\n";
        }
    }
    header << "\n";
    // feature-21 P8（阶段 1）：生成头必须**幂等**。
    //   原因：`aura.meta.cpp` 会按模块序 include 多个 `<stem>.aura.h`；而 A 依赖 B 时
    //   `A.aura.h` 自己也会 `#include "B.aura.h"` ⇒ 无 guard 时 `struct aura_mod_b::X` 重定义
    //   （实测：`g++ -fsyntax-only out/aura.meta.cpp` 报 redefinition）。
    //   ⚠️ 位置：必须放在 include 块**之后**——`test/codegen/test_codegen_meta.cpp:483-485`
    //   断言 header 前缀逐字节等于 `#include "aura.meta.h"\n`，放首行会红。
    //   `#pragma once` 在首次包含时执行、二次包含整文件跳过 ⇒ diamond import 一并根治。
    header << "#pragma once\n\n";

    // 生成翻译单元级别的命名空间别名
     // 有 alias 时只生成别名，屏蔽原名
     for (auto& imp : imports) {
         bool hasAlias = !imp.alias.empty() && imp.alias != imp.modName;
         if (!hasAlias) {
             // 无别名：用模块名
             if (imp.isBuiltin) {
                 impl << "namespace " << imp.modName
                      << " = aura_rt::" << imp.path << ";\n";
             } else {
                 impl << "namespace " << imp.modName << " = " << imp.nsName << ";\n";
             }
             importNsNames_.insert(imp.modName);
         }
         if (!imp.alias.empty()) {
             // 有别名：生成别名（别名 ≠ 原名时）
             impl << "namespace " << imp.alias
                  << " = " << (imp.isBuiltin ? std::string("aura_rt::") + imp.path : imp.nsName) << ";\n";
             // bug-207：别名同样要写进 header。
             //   头文件里的函数/方法签名对「别名 import 的导入类型」生成的是 `alias::X`
             //   （mapType 的 namespacePrefix 分支，:240-259；含别名 == 模块名 = `import as mod`），
             //   而此前别名只在 impl 发射、且 impl 的别名行排在 `#include "...h"` 之后 ⇒
             //   头文件被用户 TU 或 aura.meta.cpp include 时 `alias` 尚未声明（g++ 'lib' has
             //   not been declared）。位置：本循环在 include 块 + `#pragma once` 之后、打开模块
             //   命名空间之前 ⇒ test_codegen_meta.cpp:483-485 的「首行 = aura.meta.h」前缀不动。
             //   非别名 import 不发（header 侧一律用真实 nsName；保持既有 header 逐字节不变）。
             header << "namespace " << imp.alias
                    << " = " << (imp.isBuiltin ? std::string("aura_rt::") + imp.path : imp.nsName) << ";\n";
             importNsNames_.insert(imp.alias);
         }
     }
     if (!imports.empty()) impl << "\n";

    // 打开命名空间（若有）— header 和 impl 都需要
    if (!nsName.empty()) {
        header << "namespace " << nsName << " {\n\n";
        impl << "namespace " << nsName << " {\n\n";
    }

    // 第一遍：注册所有类型名和接口名
    for (auto& d : program.decls) {
        if (!d) continue;
        if (isComptimeDecl(*d)) continue;   // feature-21：`#fun`/`#` 方法不注册运行期名
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get())) {
            // enum 是【值类型】：形态 1/2 都生成同一个「壳 struct」（`enum class _Tag` +
            // `_tag` 身份字段 + 静态变体单例 + operator==/!=；形态 1 无关联值）——§4.4-⑨ 改动 4
            // ⇒ isHeap 必须为 false（否则 mapNamedType 产出 "Color*"、isValueType 判错）
            const bool isEnum = dynamic_cast<const EnumTypeExpr*>(t->type.get()) != nullptr;
            registerTypeName(t->name, !isEnum);
            // 🔴 R-1：**已声明的 enum** 的 AST 侧真源（本遍顺带收集）。用途**仅一个**：
            //   `genMethodDecl` 的生成期硬失败——「该接收者是已声明的 enum 却查不到
            //   `enumTypes_`」⇒ 装填时序错，直接 error。它**不参与任何生成决策**，
            //   只看**声明级类型名**（`decl.receiverType` 恒是类型名，不是值名）⇒ 无静默错生成面。
            // 🔴 E-1：这里**不登记**任何「enum 名字集合」用于表达式级变体访问判定——
            //   `EnumName.VariantName` 的生成判定由 Sema 置位的 AST 标记承担
            //   （MemberAccessExpr::enumVariantAccess，§4.4-② 改动 3 / §4.4-⑪ 改动 1）。
            // 🔴 Step 0（gate）：enum 的 SemType 真源装填（§4.4-⑨「SemType 获取约定」）。
            //   批 3 实施口径（报红 B3-1）：CodeGen 侧无 SemAnalyzer/symtab 通路（`generate()`
            //   形参被 feature-18 锁定）⇒ Sema 已把同一个 `EnumSemType` 回填到
            //   `TypeDecl::inferredType`，第一遍据此装填（对象身份 = `Symbol::type`）。
            //   **必须在第一遍结束前装满**（下方准入 gate 断言兜底）。
            if (isEnum) {
                declaredEnumNames_.insert(t->name);
                if (auto* en = enumTypeOf(*t)) enumTypes_[t->name] = en;
            }
        }
        if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))
            interfaceNames_.insert(i->name);
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            registerTypeName(f->name, false);
            // feature-06（阶段 B）：具名函数直呼快路径判别集合（B3a）
            declaredFunNames_.insert(f->name == "main" ? "aura_main" : f->name);
        }
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (m->isConstructor)
                registerTypeName(m->receiverType, true);
            // 适配器默认方法转发判定数据：record 非构造方法名集合
            if (!m->isConstructor && !m->receiverType.empty())
                recordMethods_[m->receiverType].insert(m->name);
            // 显式 impl 组合收集：record 方法声明 → (receiverType, 接口名 → 类型实参)
            // 接口实现必须显式 impl（无结构匹配）；只收集非泛型 record
            // （receiverTypeArgs 为空）——泛型 record 的 C++ 类型名是 "Stack<T>"（含模板参数），
            // 适配器类型名无法对应。v1 泛型 record 接接口 → Sema 报错
            if (!m->implInterface.empty() && m->receiverTypeArgs.empty()) {
                std::vector<std::string> argCpp;
                for (auto& ta : m->implTypeArgs)
                    argCpp.push_back(ta ? mapType(*ta) : "???");
                interfaceImplementations_[m->receiverType][m->implInterface] = std::move(argCpp);
                // bug-171（2026-12-13，业主定稿 out.md §3.2）：方法名 → 接口名。
                //   **调用点分派的唯一来源**：命中即表示「这个 impl 方法的方法体住在适配器里」
                //   ⇒ 直接调用发 `Adapter::methodImpl(recv, args)`（零分配），
                //     方法值发「装箱 + methodFn」。
                //   键归一与上一行 `interfaceImplementations_` **逐字同源**（同一 receiverType）。
                //   只登记**有方法体**的 `MethodDecl`：跨模块 impl 的方法名导出属 S3。
                recordMethodIface_[m->receiverType][m->name] = m->implInterface;
            }
        }
    }

    // ---- bug-145：合入各 import 的显式 impl（跨模块 `impl Stringer/Comparable` 可见性）----
    //   必须在第一遍（本模块 impl 收集）之后：同一 record 键下本模块的条目已经是
    //   canonicalName 形态，跨模块条目按 alias 前缀归一后与之同键或独立键，互不覆盖
    //   （跨模块 record 不可能在本模块再声明一次）。
    collectImportedImpls();
    // bug-159：跨模块函数的接口形参表（导入侧数据源 = ModuleExports::funcIfaceParams）
    collectImportedFnIfaceParams(program);
    // bug-160：跨模块**方法**的接口形参表（方法侧同款缺口）
    collectImportedMethodIfaceParams(program);

    // ============================================================
    // 🔴 批 6（B2）：**跨模块（导入）enum** 的第一遍装填（change.md §4.9.4-L18）
    // ------------------------------------------------------------
    // 上面那遍只看**本单元 AST 的 `TypeDecl`** ⇒ 导入 enum 不在其中（依赖模块的
    //   `TypeDecl` 归它自己的编译单元，`importExports` 只注入符号）。
    // 真源 = Sema 回填在**类型标注节点**上的 `EnumSemType`（TypeResolver.cpp 的 enum 回填，
    //   与 `TypeDecl::inferredType` 同款一跳）⇒ 本遍扫各 decl 的类型标注装填
    //   `enumTypes_` / `declaredEnumNames_` / `importedEnumNames_`（键 = 源码限定名 `a.Color`）。
    // 必须在本遍内完成：`mapType`（类型名映射）与 `collectTParams`（泛型形参收集）在生成期
    //   读 `importedEnumNames_`，晚一步 ⇒ 导入 enum 仍被当**堆类型**（补 `*`）与**泛型形参**。
    // ⚠️ 函数体内的 `let x: a.Color = …` 标注不在本遍可达范围内（体在生成期才遍历）⇒
    //   那条路径由 `mapType` 的**惰性装填**兜底（同一函数，幂等）。
    // ============================================================
    for (auto& d : program.decls) {
        if (!d) continue;
        if (isComptimeDecl(*d)) continue;   // feature-21：编译期声明不参与导入 enum 标注装填
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            for (auto& p : f->params) registerImportedEnumAnnotations(p.type.get());
            registerImportedEnumAnnotations(f->returnType.get());
        } else if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            for (auto& p : m->params) registerImportedEnumAnnotations(p.type.get());
            registerImportedEnumAnnotations(m->returnType.get());
        } else if (auto* t = dynamic_cast<const TypeDecl*>(d.get())) {
            registerImportedEnumAnnotations(t->type.get());
        }
    }

    // ============================================================
    // 🔴 Step 0（准入 gate；change.md §4.8 Step 0 / R-1）：`enumTypes_` 装填时序最小验证
    // ------------------------------------------------------------
    // 判据：遍历 `program.decls`，凡 `TypeDecl` 且 `dynamic_cast<const EnumTypeExpr*>`
    //   非空者，断言 `enumTypes_.count(t->name) == 1`。缺失 ⇒ **装填晚于第一遍** ⇒
    //   四项依赖同时失效（①值接收者窄守卫 a/b/d ②`emitPendingMethodDecls` 的 isEnumRecv
    //   const ③`genEnumDecl` 取 variant 表 ④`enumUnderlyingType` 底层宽度）。
    //   ⇒ 硬报错（不静默、不产坏 C++）；生成期硬失败兜底另见 `DeclFun::genMethodDecl`（R-1）。
    // ============================================================
    for (auto& d : program.decls) {
        if (!d) continue;
        auto* t = dynamic_cast<const TypeDecl*>(d.get());
        if (!t || !t->type) continue;
        if (!dynamic_cast<const EnumTypeExpr*>(t->type.get())) continue;
        if (!enumTypes_.contains(t->name))
            error(*t, "enum '" + t->name + "' SemType is missing at the end of the first pass "
                  "(enumTypes_ not filled before generation; internal ordering bug - "
                  "see change.md §4.8 Step 0)");
    }

    // 适配器生成需遍历的接口集合 = 用户接口 + 内置接口（interfaces.aurai：Stringer/Comparable/Iterator）
    allIfaces_.clear();
    for (auto& d : program.decls) {
        if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))
            allIfaces_.push_back(i);
    }
    for (auto& i : BuiltinRegistry::get().auraiInterfaces())
        allIfaces_.push_back(i.get());

    // bug-210（批 G）：跨模块 impl 方法直调分派表（判据 ifaceMethodHasAdapterImpl 要读
    //   allIfaces_，故必须在本处之后收集；见函数注释）。
    collectImportedImplAdapters();

    // 第二遍：协程判定（固定点迭代，bug-02）
    // decideCoro 单调：直接挂起点（io.xxx 异步 / channel send-receive）或调用已标协程者
    // 即判 Coroutine，且 coroutineFunctions_ 只增不减 → 反复扫描直至一轮无新增即收敛。
    // 这使判定与声明顺序无关：外层函数/方法调用「后置声明」的协程函数/方法时，后续轮会
    // 补标（原单遍 for 按声明顺序扫描，外层先扫时后置者不在集合 → 判 Plain → 调用点不
    // co_await → task 立即析构 → 协程体静默不执行）。已标协程者判定单调、重扫结果不变，
    // 跳过仅优化性能；kMax 截断理论不可达（有限集合单调必收敛），仅作防死循环保险。
    constexpr int kMaxCoroPasses = 16;
    bool changed = true;
    for (int pass = 0; pass < kMaxCoroPasses && changed; ++pass) {
        changed = false;
        for (auto& d : program.decls) {
            if (!d) continue;
            if (isComptimeDecl(*d)) continue;   // feature-21：`#fun` 不参与协程判定
            if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
                if (coroutineFunctions_.contains(f->name)) continue;
                if (decideCoro(*f) == CoroDecision::Coroutine) {
                    coroutineFunctions_.insert(f->name);
                    changed = true;
                }
            }
            if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
                std::string key = m->receiverType + "." + m->name;
                if (coroutineFunctions_.contains(key)) continue;
                if (decideCoro(*m) == CoroDecision::Coroutine) {
                    // 方法键 = "ReceiverType.methodName"（与 methodDefaultArgs_/methodParamCppTypes_
                    // 同键格式）：避免同名方法跨不同 receiver 互相污染协程判定。
                    coroutineFunctions_.insert(key);
                    changed = true;
                }
            }
        }
        // feature-12 批次 3 · 5.1b（2026-09-16）：接口默认方法协程登记。
        // 接口默认方法在视图 struct 内生成成员函数，体内若含 sync/spawn
        // （生成产物含 co_await）→ 必须协程化（返回 aura_rt::task<R>），
        // 否则非协程函数内 co_await → 坏 C++。
        // 键格式与调用点（ExprMethodCall 的 recvTypeKey 推导）、声明侧
        //（methodDefaultArgs_/methodParamCppTypes_ 的 "接口名.methodName"）同源。
        // 登记后才能向外传染：实现方（record impl）体内调用该视图方法时
        // 本身也被标协程 → 调用点才会加 co_await 解包。
        for (auto* iface : allIfaces_) {
            if (!iface) continue;
            for (auto& im : iface->methods) {
                if (!im.defaultBody) continue;
                std::string key = iface->name + "." + im.name;
                if (coroutineFunctions_.contains(key)) continue;
                if (decideCoro(*im.defaultBody)) {
                    coroutineFunctions_.insert(key);
                    changed = true;
                }
            }
        }
    }

    // ============================================================
    // feature-18 收窄批 A1（2026-10-02）：填充「可抛性索引」`fnThrows_`
    // ------------------------------------------------------------
    // 与 coroutineFunctions_ 同为「名字 → 属性」范式，但**无需固定点迭代**：
    //   `throws` 是声明自带的静态属性，不传染（调用者是否 throws 由 Sema 检查，
    //   CodeGen 只关心「被调者是否可抛」）。
    // 键格式必须与 coroutineFunctions_ / frameSeqOf_ 严格同源，否则查不到 ⇒ 退化为
    //   「未知 ⇒ 注入」—— 不报错但白付性能（收窄失效）。
    // ⚠️ 同名多载取**并集**（任一可抛 ⇒ 可抛）：保守，宁多注入不漏注入。
    fnThrows_.clear();
    for (auto& d : program.decls) {
        if (!d) continue;
        if (isComptimeDecl(*d)) continue;   // feature-21：`#fun` throws 不污染同名运行期函数
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            bool& slot = fnThrows_[f->name];
            slot = slot || f->throws;
        } else if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (m->isConstructor) continue;   // 与 genDecl 的符号收集面一致（构造器不入）
            bool& slot = fnThrows_[m->receiverType + "." + m->name];
            slot = slot || m->throws;
        }
    }

    // 第三遍：生成代码
    // Phase 3-⑤：pendingMethods_ 收集（方法签名 mapType 映射）之前，先对所有函数/
    // 联合/命名类型别名执行 genTypeDecl（DeclGen.cpp:37）的 registerTypeName(name,
    // false) 覆盖，消除「别名在收集时为堆、在 genTypeDecl A 遍后才覆盖为非堆」的
    // 时序窗口——否则声明侧（genRecordStruct 内嵌方法签名）元素多 '*' 而定义侧
    // （genMethodDecl 第三遍 B）无 '*' → g++ no declaration matches。record 类型
    // 恒堆（genTypeDecl RecordType 分支不覆盖），跳过。
    for (auto& d : program.decls) {
        if (!d) continue;
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get())) {
            if (!t->type) continue;
            if (!dynamic_cast<const RecordType*>(t->type.get()))
                registerTypeName(t->name, false);
        }
    }
    // Phase 3-⑤b：pendingMethods_ 收集前预填充 typeAliasTemplateParams_（与
    // genTypeDecl 相同的模板参数扫描）——否则 struct 内嵌方法声明的 isFuncAliasRet
    // 判定（返回泛型函数类型别名 → auto，M1）在收集时因 typeAliasTemplateParams_
    // 尚未填充（第三遍 A 的 genTypeDecl 才填充）而失效。
    for (auto& d : program.decls) {
        if (!d) continue;
        auto* t = dynamic_cast<const TypeDecl*>(d.get());
        if (!t || !t->type) continue;
        std::vector<std::string> tp = t->typeParams;
        if (tp.empty()) {
            if (auto* rec = dynamic_cast<const RecordType*>(t->type.get())) {
                for (auto& f : rec->fields)
                    if (f.type && dynamic_cast<const GenericTypeRef*>(f.type.get()))
                        tp.push_back(dynamic_cast<const GenericTypeRef*>(f.type.get())->name);
            } else {
                std::set<std::string> tpSet;
                collectTParams(*t->type, tpSet);
                tp.assign(tpSet.begin(), tpSet.end());
            }
        }
        if (!tp.empty())
            typeAliasTemplateParams_[t->name] = tp;
    }
    // 先收集方法信息（供 genRecordStruct 嵌入声明）
    pendingMethods_.clear();
    for (auto& d : program.decls) {
        if (isComptimeDecl(*d)) continue;   // feature-21：`#` 接收者方法不进 record 生成
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (!m->isConstructor) {
                PendingMethod pm;
                pm.receiverType  = m->receiverType;
                pm.methodName    = m->name;
                // 批 5（T3）：方法声明位置（`fun` 处）—— 生成期诊断（壳保留名冲突）用；
                //   为 0 时消费方回退到宿主 TypeDecl 的行列（见 DeclEnum.cpp）。
                pm.declLine      = m->line;
                pm.declCol       = m->col;
                pm.returnTypeStr = m->returnType ? mapType(*m->returnType) : "void";
                // M1/M5：返回泛型函数类型别名（Mapper<A,U>）或直接写泛型函数类型
                // （fun(U,T)->U，含"未在方法模板参数中的闭包自身泛型"）→ struct 内声明
                // 写 auto（闭包自身泛型 U/T 未在方法模板参数中，显式写
                // std::function<U(U,T)> 会 'U' was not declared；auto 由方法定义体推导，
                // 与 genMethodDecl 一致）。返回泛型均在方法模板参数中的（如
                // Box<T>::identity() -> fun(T)->T）保持显式返回类型。
                if (m->returnType && isFuncAliasRet(m->returnType.get()))
                    pm.returnTypeStr = "auto";
                else if (m->returnType
                         && dynamic_cast<const FunctionType*>(m->returnType.get())) {
                    auto mtp = collectMethodTParams(*m);
                    std::set<std::string> retGen;
                    collectTParams(*m->returnType, retGen);
                    for (auto& g : retGen)
                        if (std::ranges::find(mtp, g) == mtp.end()) {
                            pm.returnTypeStr = "auto";
                            break;
                        }
                }
                // 方法 NoneType 返回 → void（无条件，与定义侧 genMethodDecl 统一；否则
                // struct 内声明 `aura_rt::NoneType zero();` 与类外定义 `void Point::zero()`
                // 返回类型不匹配 → C++ 编译错误）。task<void> 有 return_void、
                // task<NoneType> 没有 → 协程分支直接包已映射的 void。
                if (pm.returnTypeStr == "aura_rt::NoneType")
                    pm.returnTypeStr = "void";
                // 方法协程化：体内含异步操作（sync/spawn/io/channel）的方法 → struct 内
                // 声明包 aura_rt::task<ret>（与定义侧 genMethodDecl 对称）。auto 返回
                // （泛型闭包）保持 auto（无法表达 task<auto>，声明/定义两侧一致）。
                if (coroutineFunctions_.contains(m->receiverType + "." + m->name)
                    && pm.returnTypeStr != "auto") {
                    pm.returnTypeStr = "aura_rt::task<" + pm.returnTypeStr + ">";
                }
                for (auto& p : m->params) {
                    pm.paramTypes.push_back(p.type ? mapType(*p.type) : "auto");
                    pm.paramNames.push_back(p.name);
                }
                // bug-07：struct 内方法声明的模板前缀参数 = collectMethodTParams 中
                // 非 receiver 泛型部分（receiver 泛型已在 struct 模板作用域内）。方法
                // 自身裸泛型（apply(f: fun(U)->U) 的 U）须声明为类内函数模板。
                {
                    std::vector<std::string> mtp = collectMethodTParams(*m);
                    std::set<std::string> recvGen(m->receiverTypeArgs.begin(),
                                                  m->receiverTypeArgs.end());
                    for (auto& g : mtp)
                        if (!recvGen.contains(g)) pm.templateParams.push_back(g);
                }
                pendingMethods_.push_back(std::move(pm));
            }
        }
    }

    // 内置接口（interfaces.aurai：Stringer/Comparable/Iterator）不在 program.decls 中。
    // 此遍历仍必须在第三遍 A（函数前向声明）之前：genInterfaceDecl 的 A 遍会注册
    // 接口方法形参 C++ 类型（methodParamCppTypes_ / methodInterfaceParams_），调用点
    // 可能先于接口声明生成。
    // 注（bug-85 方案 B3）：自 Iterator/Stringer/Comparable 的 C++ 视图定义移入
    // runtime 公共头（via #include "aura_rt.h"）后，本处对这些内置接口不再产出
    // struct 文本（见 genInterfaceDecl 的内置接口 return），产物中亦不再有
    // 「先声明否则模板实参未声明」问题（P1-2 由 runtime 头承接）。
    for (auto& i : BuiltinRegistry::get().auraiInterfaces())
        genInterfaceDecl(header, *i);

    // feature-12 批次 1（方案 F）：泛型闭包 struct 的 header 插入点——
    // 这里已经过“类型/接口声明”且命名空间已打开、函数声明/定义
    // 尚未写入。闭包 struct 必须落在【函数定义之前】（否则
    // 函数内 return [&]() -> __GcUClosure_N* ... 引用未声明类型）。
    const size_t closureSplicePos = header.tellp() >= 0
        ? static_cast<size_t>(header.tellp()) : 0;

    // 第三遍 A：先生成所有声明（避免前向引用问题）
    // A2（bug 5.1）：**按需发射**的 AdapterRef 接口集合 —— 必须在适配器生成（下面两圈）
    //   **之前**填好：只有被泛型 `where { ... impl I }` 引用的接口才发 trait，
    //   否则含适配器的既有产物会因多出 trait 文本而全量漂移（md5 红线）。
    for (auto& d : program.decls) {
        if (!d) continue;
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) collectAdapterRefNeeded(*f);
        else if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) collectAdapterRefNeeded(*m);
    }
    for (auto& d : program.decls) {
        if (!d) continue;
        if (diag_.errorCount() > 10) break;  // 错误过多，停止生成
        genDecl(header, impl, *d, unit, true);
    }

    // 接口适配器收尾（第三遍 A 之后）：为所有 record × 接口组合生成适配器——
    // 此时所有 record struct 已完整定义，适配器内联方法体可安全解引用 record 方法
    // 🔴 跨模块缺陷族 145（本批补的必要窄门）：`interfaceImplementations_` 现在**也含**
    //   各 import 的跨模块 impl（`collectImportedImpls`）——那些 record 的适配器由
    //   **它自己的模块**生成（impl 声明所在单元），本单元只做**查询**（str/比较/for-in
    //   的判定）绝不能重复生成：否则本模块 header 里出现 `struct lib::PtStringer`
    //   （本单元的 .h 没有 `namespace lib = …`，别名只在 .cpp 里）⇒ g++ 直接崩。
    //   判据 =`registeredTypes_` 只登记**本模块**声明的类型（第一遍 registerTypeName）。
    for (auto* i : allIfaces_) {
        for (auto& [rec, ifaces] : interfaceImplementations_) {
            if (!ifaces.contains(i->name)) continue;
            // bug-171（2026-12-13）：归属守卫必须把「记录在**本模块**的 impl」也算进来。
            //   改前只认 `registeredTypes_`（本模块**声明**的类型）⇒ 171 场景
            //   （导入 record `Pt` + 本模块 impl `LocalShape`）被误跳过 ⇒ 适配器从未生成
            //   ⇒ g++ `'PtLocalShape' has not been declared`（171 的 ③ 号损坏的后半）。
            //   判据：本模块有该 record 的 impl **方法体**（`recordMethodIface_` 有键）
            //   ⇒ 适配器由本单元生成（out.md「适配器归属 = impl 声明所在模块」）。
            if (!registeredTypes_.contains(rec) && !recordMethodIface_.contains(rec)) continue;
            std::string key = rec + i->name;
            if (ifaceAdapterCache_.contains(key)) continue;
            ifaceAdapterCache_.insert(key);
            genIfaceAdapter(header, rec, *i);
        }
    }

    // bug-170（2026-12-13，外审 BUG-P）：本地 record impl **导入接口**。
    //   上面那圈只看 `allIfaces_`（本模块 AST 接口 + 内置接口），导入接口不在其中
    //   ⇒ `genIfaceAdapter` 永不调用 ⇒ `CircShape` 未定义，而调用点照样发射
    //   `gcConstruct<CircShape>`。这里补一圈，数据源 = `imports_` 的
    //   `exports->types` 里的 `InterfaceSemType` 条目（与 bug-168 的 `importedEnumNs`、
    //   bug-147 的接口导入同一张表）。
    //   ⚠️ 归属判据**不变**：只处理**本模块声明的 record**（`registeredTypes_`）——
    //      导入 record 的适配器由它自己的模块生成；否则本单元 header 会写出
    //      `struct lib::PtShape`（而 `.h` 里没有 `namespace lib = …`）⇒ g++ 直接崩。
    //   ⚠️ 重复生成由 `ifaceAdapterCache_` 挡住：本地同名接口在上面那圈已占键。
    for (auto& [rec, ifaces] : interfaceImplementations_) {
        if (!registeredTypes_.contains(rec)) continue;      // 导入 record：归它自己的模块
        for (auto& [ifaceName, ifaceArgs] : ifaces) {
            // bug-209（批 G）：别名 import 的接口在本表里是源码限定名 `lib.Shape`
            //   （Parser 保留点号链 / recordMethodIface_ 同值），而导出表的键是裸名 `Shape`。
            //   拆出模块段与裸名再查表；非别名（无点）逐字回到原形态。
            std::string ifaceMod, ifaceBare = ifaceName;
            if (const auto dot = ifaceName.rfind('.'); dot != std::string::npos) {
                ifaceMod = ifaceName.substr(0, dot);
                ifaceBare = ifaceName.substr(dot + 1);
            }
            if (ifaceAdapterCache_.contains(rec + ifaceBare)) continue;
            for (const auto& imp : imports_) {
                if (imp.isBuiltin || !imp.exports) continue;
                if (!ifaceMod.empty() && imp.alias != ifaceMod) continue;
                auto tIt = imp.exports->types.find(ifaceBare);
                if (tIt == imp.exports->types.end() || !tIt->second) continue;
                auto* ifaceSem = dynamic_cast<const InterfaceSemType*>(tIt->second.get());
                if (!ifaceSem) continue;
                ifaceAdapterCache_.insert(rec + ifaceBare);
                std::vector<std::string> tparams;
                if (auto pIt = imp.exports->typeParams.find(ifaceBare);
                    pIt != imp.exports->typeParams.end())
                    tparams = pIt->second;
                if (!ifaceMod.empty()) {
                    // 别名形态：导出侧接口名是裸名 ⇒ mapSemType 走 importedTypeCppName 时
                    //   不认别名 import（那里只认非别名）。克隆并限定成 `lib.Shape`（与 Sema
                    //   qualifyRecordTypes 的 InterfaceSemType::name 同形）⇒ mapSemType 产
                    //   `lib::Shape`，与 genRecordToViewIIFE 的视图类型一致。
                    auto qualified = ifaceSem->clone();
                    if (auto* qi = dynamic_cast<InterfaceSemType*>(qualified.get())) {
                        qi->name = ifaceName;
                        genIfaceAdapterFromSemType(header, rec, *qi, tparams);
                    }
                } else {
                    genIfaceAdapterFromSemType(header, rec, *ifaceSem, tparams);
                }
                break;
            }
        }
    }

    // 第三遍 B：再生成所有定义
    if (diag_.errorCount() <= 10) {
        for (auto& d : program.decls) {
            if (!d) continue;
            if (diag_.errorCount() > 10) break;
            genDecl(header, impl, *d, unit, false);
        }
    }

    // ============================================================
    // feature-18 P3 §3.5(d)：`materialize` thunk 生成
    //  ⚠️ 必须在 impl 段的 namespace 块内（B13：`:193` 开 → 下方 `}` 闭），且落在其引用的
    //     record/fun 的**声明之后**（V3 位置试验：位置 P1 rc=1；本 splice 点在 B 遍定义之后 ⇒ P2/P3 形态）。
    //  ⚠️ 严格按 V3 实测的三行模板 + §9-V3-a 的 save/restore 权威清单。
    // ============================================================
    if (metaCollector_) {
        // 🔴 O41-(g)（批 3）：**实际生成的 thunk 名字集合** —— 循环内每发射一个 thunk 就登记，
        //   循环之后用它剪枝 `symbols_`（见下方 `pruneUnmaterialized` 调用点）。
        //   ⚠️ 只在**确实写出签名行之后**才登记 ⇒ 与产物严格一一对应（由产物驱动，不可能分叉）。
        std::set<std::string> emittedThunkNames;
        // 局部：声明侧 TypeExpr → SemType（供签名构造）。
        // ⚠️ 实测差异（见回报 §6）：Sema **不**把**形参** TypeExpr 的解析结果写回
        //   `TypeExpr::inferredType`（全仓仅**返回类型**写回：`BodyChecker.cpp:144`/`:225`；
        //   形参走 `DeclChecker.cpp:423` 的 `resolvedType → SymParam`，与 AST 节点无关）
        //   ⇒ 形参在 CodeGen 侧**没有现成 SemType 可取**。此处 inferredType 优先；缺失时
        //   只兜底 NamedType 的基础类型名；仍不可得 ⇒ nullptr（该符号**不生成 thunk**）。
        auto semTypeOfDeclType = [](const TypeExpr* t) -> std::unique_ptr<SemType> {
            if (!t) return nullptr;
            if (t->inferredType) return t->inferredType->clone();
            if (auto* nt = dynamic_cast<const NamedType*>(t)) {
                if (nt->name == "int")   return std::make_unique<PrimSemType>(PrimSemType::Int);
                if (nt->name == "float") return std::make_unique<PrimSemType>(PrimSemType::Float);
                if (nt->name == "bool")  return std::make_unique<PrimSemType>(PrimSemType::Bool);
            }
            return nullptr;
        };

        // 🔴 O1：遍历**本地 collector**（线程私有）—— 不遍历共享容器、不依赖全局 index。
        FunctionGenContext metaCtx;   // 终态 A：meta 发射阶段的上下文（仅透传，无词法状态）
        for (const MetaSymbolRec& rec : metaCollector_->symbols()) {   // 🔴 O6：引用（非指针）
            // ---- 反查该记录对应的 AST 声明（取 C++ 侧信息：函数名 / 接收者类型 / 方法名）----
            const FunDecl*    fd = nullptr;
            const MethodDecl* md = nullptr;
            for (auto& d : program.decls) {
                if (!d) continue;
                if (isComptimeDecl(*d)) continue;   // feature-21：meta 符号反查不命中 `#fun`/`#` 方法
                if (rec.kind == 0) {
                    if (auto* ff = dynamic_cast<const FunDecl*>(d.get()))
                        if (ff->name == rec.name) { fd = ff; break; }
                } else if (rec.kind == 1) {
                    if (auto* mm = dynamic_cast<const MethodDecl*>(d.get()))
                        if (!mm->isConstructor
                            && (mm->receiverType + "." + mm->name) == rec.name) { md = mm; break; }
                }
            }
            if (!fd && !md) continue;
            if (md && !md->receiverTypeArgs.empty()) continue;   // 泛型接收者的 C++ 类型含裸 T ⇒ 跳过
            // 🔴 feature-20 批 3（报红 B3-2）：**enum 接收者是值类型**（壳 struct 值，非 GcObject*）
            //   ⇒ 不可走「方法物化 thunk」模板——该模板逐字假定接收者是指针：
            //     `static_cast<Color>(static_cast<aura_rt::GcObject*>(recv->v.p))`（值转指针）、
            //     `auto* __rv_0 = (__mat_recv)`（值取指针）、`cap_recv->member()`（值用 `->`）
            //     ⇒ 三处对 enum 全是坏 C++（实测见报告 §报红 B3-2）。
            //   语言侧 v1 本就不支持 enum 的方法值一等化（§4.9.4-L7）⇒ **跳过**（不发 thunk）：
            //   表项随后被 `pruneUnmaterialized` 降级（`thunkName` 清空 ⇒ 渲染 `nullptr`、
            //   且不发 thunk 前置声明），与 `main` 同款 ⇒ 无悬空、无坏 C++。
            if (md && enumTypes_.contains(md->receiverType)) continue;

            // ---- 构造签名（两个生成器共用的 `spec.sig`）----
            auto sig = std::make_unique<FuncSemType>();
            bool sigOk = true;
            const std::vector<Param>& params = fd ? fd->params : md->params;
            const TypeExpr* retT = fd ? fd->returnType.get() : md->returnType.get();
            for (const Param& p : params) {
                auto st = semTypeOfDeclType(p.type.get());
                if (!st) { sigOk = false; break; }
                sig->paramTypes.push_back(std::move(st));
            }
            if (sigOk && retT) {
                auto rt = semTypeOfDeclType(retT);
                if (!rt) sigOk = false; else sig->returnType = std::move(rt);
            }
            if (!sigOk) continue;   // 签名不可静态构造 ⇒ 跳过（详见回报 §6）

            // 🔴 bug-141（方案甲）：**纯值变体 union 的返回值** ⇒ 不可走「函数值物化 thunk」模板。
            //   与上方 enum 接收者门**同构**：thunk 的 erased 适配器把返回值一律按 GC 指针打包 ——
            //   `ExprClosureArgs.cpp:64-67 erasedRetToCallArg` 对非白名单类型生成
            //   `static_cast<aura_rt::GcObject*>(...)`；而纯值 union 映射到
            //   `aura_rt::ValueVariant<...>`（值类型、**非** GcObject 派生）⇒ 必报
            //   `invalid static_cast from 'ValueVariant<...>' to 'GcObject*'`
            //   （实测：scripts/_bug14x_probe/p141_ret_union.cpp:112）。
            //   ⚠️ **不要**改 `erasedIsPtrCpp` 补判据：那只会把它改判成标量，生成
            //      `(int64_t)(ValueVariant)` 同样非法；且 `CallArg` 只有 I64/F64/Ptr 三槽
            //      （callable.h:122-124），`ValueVariant` 的 sizeof ≥ 12（index_ + storage_，
            //      variant.h:137-139）塞不进 I64 ⇒ 必须在**上层**决定不发 thunk。
            //   语言侧：纯值 union 返回值的函数暂不支持一等化（与 enum 方法值同款限制，§4.9.4-L7）；
            //   表项随后被 `pruneUnmaterialized` 降级（`thunkName` 清空 ⇒ 渲染 `nullptr`、
            //   不发 thunk 前置声明）⇒ 无悬空、无坏 C++。
            //   判据：优先语义（`UnionSemType` 且**所有**变体都 `!isUnionHeapVariant`
            //   = 非堆 / 非接口视图 / 非 Any）；语义类型缺失时退化为 `mapSemType` 结果串前缀 ——
            //   与 mapSemType 的「值 union → ValueVariant / 含堆 → Variant*」分流**同源**，
            //   避免引入第二套判据造成分歧。
            //   ✅ **已由 Scheme B 批 1 解除**（本批）：`CallArg` 补了 16 字节内联槽
            //      （`Kind::Inline` + `buf[16]`），纯值变体 union 现在可作为 erased 媒介传递
            //      ⇒ 满足 `isErasedInlineU`（变体全在 Prim/Enum/None 白名单 ⇒ 尺寸 ≤16）的
            //      类型重新发 thunk；只有**尺寸不可静态判定**的仍走本门。
            //      上段「不可走 thunk」对**不可内联**的那部分依然成立。
            {
                // ---- Scheme B 批 1（本批）：纯值变体 union 现在**可以**走 thunk ----
                //   erased 媒介补了 `CallArg::Inline` 槽（16B 内联拷贝，`ValueVariant`
                //   无 GC 指针 ⇒ 无需根，见 runtime/builtin/callable.h 的论证）。
                //   gate 由「一律跳过」收窄为「**不可内联**的纯值 union 才跳过」：
                //     · 可内联（`isErasedInlineU`：变体全在 Prim/Enum/None 白名单 ⇒ 尺寸 ≤16）
                //       ⇒ 正常发 thunk（`ExprClosureArgs.cpp` 的 helpers 用**同一判据**生成
                //       Inline 槽的装/拆箱）；
                //     · 不可内联（尺寸不可静态判定，如含未绑定泛型）⇒ 仍 `continue`，
                //       随后被 `pruneUnmaterialized` 降级为 nullptr（渐进放开，绝不生成坏 C++）。
                //   ⚠️ 判据唯一来源 = `isPureValueUnionType` / `isErasedInlineU`（ExprGen.cpp）：
                //      发不发 thunk 与生成哪种 CallArg 槽必须同源，否则一边发 thunk、一边按
                //      Ptr 槽打包 ⇒ kind 校验运行期报错或坏 C++。
                const SemType* rtSem = sig->returnType.get();
                if (isPureValueUnionType(rtSem) && !isErasedInlineU(rtSem)) continue;
            }

            // ---- ① save（§9-V3-a 权威清单）----
            //  · feature-15 S2-3：原 save/restore 的「闭包基类」信号（cppBase / cppBaseIsCoro）
            //    已随信号族成员一并删除。**历史理由（保留）**：该信号的写点（`ExprClosureArgs.cpp`
            //    的值包装）**无条件覆写、从不还原**，而消费点 `StmtLet.cpp:698` 缺
            //    `initIsNewClosure` 守卫 ⇒ 曾污染后续 `let f = <fun 值>` 的类型推导，
            //    故当年必须在此 save/restore 抑制副作用外溢。
            //    S2-3 起消费端只读 `ClosureProps`（初值表达式局部量），不再有跨调用的成员外溢。
            //  · ⚠️⚠️ **绝不能** restore：`erasedCounter_`（V3 实测**非幂等**：两次调用产物文本不同）
            //    —— restore 会让同一 thunk 体内两次调用产出**同名函数局部类 ⇒ 重定义**。必须保持单调。

            // ⚠️ 实测差异（见回报 §6）：change.md §3.5(d) 的代码块写 `cpp <<` —— 但**本函数
            //   （`generate()`）里 impl 流叫 `impl`**（`std::ostringstream header, impl;`），
            //   `cpp` 是 `genDecl`/各 gen* 的形参名 ⇒ 照抄**编不过**。此处一律写 `impl`。
            impl << MetaEmit::thunkSignature(unit.nsName, rec.thunkName)   // 🔴 O17 唯一拼法；O40-(b) 只出签名行
                 << " {\n";                                                // splice 点已在 namespace 块内
            // 🔴 O41-(g)：**以产物为准**登记 —— 签名行已写出 ⇒ 本符号的 thunk 真实存在
            //   （后面所有 `continue` 都在此点之前 ⇒ 集合与产物一一对应）。
            emittedThunkNames.insert(rec.thunkName);
            indentLevel_++;
            std::string prod;   // ② 生成器产物（IIFE）
            if (md) {
                // ① 接收者绑定（仅方法形态；契约 §0.4-③：非空 ⇒ 接收者在 recvOrNull[0]）
                const std::string recvCpp = mapNamedType(md->receiverType);
                impl << indentStr() << recvCpp << " __mat_recv = static_cast<" << recvCpp
                     << ">(static_cast<aura_rt::GcObject*>(recv->v.p));\n";
                ErasedWrapSpec sp;
                sp.kind        = 3;                  // 方法值 → cap_recv 槽派生
                sp.sig         = sig.get();
                sp.expr        = "__mat_recv";
                sp.recvCppType = recvCpp;
                sp.member      = md->name;
                prod = genCallableObjValueWrap(sp);  // ExprClosureArgs.cpp:281
            } else {
                Identifier id;                        // 合成「函数名引用」节点（genFnRefCallableObjValue 的入参形态）
                id.name = fd->name;
                id.inferredType = sig.get();
                prod = genFnRefCallableObjValue(id, metaCtx);  // ExprClosureArgs.cpp:493
            }
            if (!prod.empty()) {
                impl << indentStr() << "auto* __o = " << prod << ";\n";
                // ③ ⚠️ **必需**：产物是 `CallableObj<sig>*`，**不是** `CallableErased*`（V3-②，
                //    裸 `return` ⇒ `cannot convert`）⇒ 必须再经 `genErasedWrap(kind=0)` 复合。
                ErasedWrapSpec sp0;
                sp0.kind = 0;
                sp0.sig  = sig.get();
                sp0.expr = "__o";
                impl << indentStr() << "return " << genErasedWrap(sp0) << ";\n";
            } else {
                // 生成器判该符号不可静态物化（签名含未绑定泛型等）⇒ 保底返回空指针（不产出坏 C++）。
                impl << indentStr() << "(void)recv;\n";
                impl << indentStr() << "return nullptr;\n";
            }
            indentLevel_--;
            impl << "}\n";

            // ---- ② restore（**不含** `erasedCounter_` —— 见上方禁令）----
            // feature-15 S2-3：闭包基类信号的 restore 已删除（理由见上方 ① 注释）。
        }

        // ============================================================
        // 🔴🔴 O41-(g) 修复（批 3，第一优先）：**后置剪枝**
        //
        // 问题：上面循环对「签名不可静态构造」的符号是 `continue`（**不发 thunk**），
        //   但 A 遍 `genDecl` **已经**把表项登记进 `symbols_`（`materialize = &_aura_mat_x_y`）
        //   ⇒ 表项**悬空** ⇒ 链接期 `undefined reference`。
        // 裁定：**由实际产物驱动**（不是「两处同一判定」）—— 用本循环**实际生成的** thunk
        //   名字集合过滤 `symbols_`：没有 thunk 的符号从表里删掉。
        //   ⇒ **不变量：`kSymbolTable` 每条记录的 `materialize` 都指向真实 thunk 或 `nullptr`（降级占位）。**
        //     ⚠️ feature-18 P4a 批 1（A1b-③，change.md §8.1 A1b / R3）：原文只写「都指向本 TU 内真实存在的
        //        thunk」—— **已不成立**：A1 的「降级不删」会让未发射 thunk 的帧记录**留在表里**并把
        //        `thunkName` 清空（如 `main`，`isFrame == true` 恒在收集面）⇒ 该记录的物化列必须是
        //        `nullptr`（由 `MetaEmit.cpp` 的 A1b 渲染，见 `renderTables` 的符号表段）。
        // ⚠️ **必须在 `finalize()` 之前**（下方 §3.5(e) 才 addModule + finalize；此刻全局 index
        //   尚未分配 ⇒ 剪枝不影响索引确定性）；且**只动本模块的 collector**（线程私有，零共享）。
        // ============================================================
        metaCollector_->pruneUnmaterialized(emittedThunkNames);
    }

    // 关闭命名空间（若有）
    if (!nsName.empty()) {
        header << "} // namespace " << nsName << "\n";
        impl << "} // namespace " << nsName << "\n";
    }

    // 检测 main 函数并生成入口（必须在命名空间之外）
    for (auto& d : program.decls) {
        if (isComptimeDecl(*d)) continue;   // feature-21：`#fun main` 不得生成运行期入口
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            if (f->name == "main") {
                unit.hasMain = true;
                std::ostringstream footerStream;
                genMainEntry(footerStream, *f, nsName);
                unit.footer = footerStream.str();
                break;
            }
        }
    }

    // feature-12 批次 1（方案 F）：泛型闭包的文件作用域 struct 定义落盘
    //（必须在 impl 使用点之前——它们是 B 遍生成函数体时收集的）
    // 位置：插入 header 的 closureSplicePos（函数声明/定义之前）。
    { 
        std::string hstr = header.str();
        header.str(std::string());
        header.seekp(0);
        std::string block;
        {
            std::ostringstream tmp;
            flushClosureHeader(tmp);
            block = tmp.str();
        }
        if (!block.empty()) {
            size_t pos = closureSplicePos <= hstr.size() ? closureSplicePos : hstr.size();
            header << hstr.substr(0, pos) << block << hstr.substr(pos);
        } else {
            header << hstr;
        }
    }

    // ============================================================
    // feature-18 P3 §3.5(e)：类型收集（🔴 O8 补落点）+ `unit.metaImpl` 的生产点（🔴 O3 补）
    // ============================================================
    if (metaCollector_) {
        // ⚠️ 时机必须在 B 遍之后（`registeredTypes_` 会被 A/B 两遍填充）；此处即 generate() 末尾。
        // 🔴 **批 2 实测（见回报 §6）**：`registeredTypes_` **混装了函数名**——
        //   `generate()` 的第一遍对每个 `FunDecl` 调 `registerTypeName(f->name, false)`
        //   （`CodeGen.cpp:203-206`，语义 =「非堆的具名值」）⇒ 直接遍历会把 `main` / `probe_fn`
        //   当成类型写进 `kTypeTable`（实测产物：`{ main, TypeKindBits::Record, ... }`）。
        //   而 §3.5(c)/O8 明确要求「`kTypeTable` 本阶段**只含用户声明类型**」⇒ 必须过滤。
        std::set<std::string> fnNames;
        for (auto& d : program.decls) {
            if (!d) continue;
            if (isComptimeDecl(*d)) continue;   // feature-21：`#fun` 名不得剔除同名用户类型
            if (auto* ff = dynamic_cast<const FunDecl*>(d.get())) fnNames.insert(ff->name);
        }
        // 🔴 O27：`registeredTypes_` 实为 `std::unordered_map<std::string,bool>`（CodeGen.h:845）⇒
        //   必须结构化绑定遍历（原写 `for (const auto* t : registeredTypes_)` **编不过**）。
        for (const auto& [name, isHeap] : registeredTypes_) {
            if (fnNames.contains(name)) continue;   // 函数名不是类型（见上方注释）
            MetaTypeRec trec;
            trec.name = name;
            // 历史说明（保留可读性）：`kTypeRecord` / `kTypeHeap` 在本仓**不存在**（§3.1 的枚举是
            //   `TypeKindBits::Record = 1u << 0` 这类位值，且**没有 "Heap" 位**）⇒ 不得照抄。
            //   本循环的 kind 取值 =「enum 身份 ? Enum 位 : Record 位」（见下方分支）。
            //   `registeredTypes_` 的 value 语义 ≈「是否堆类型」（`DeclFun.cpp:35`/`:143-144` 消费），
            //   但 `meta::TypeKindBits` **无 Heap 位** ⇒ 本阶段无处落（不臆造位），故下方显式丢弃。
            (void)isHeap;   // isHeap 仍不参与 kind 判定：本循环只回填「用户声明类型」
            // enum 身份判据容器 = enumTypes_（第一遍 :257-260 装填；缺失由 Step 0 gate
            //   :323-332 与 DeclFun::genMethodDecl 的硬失败兜底，见 v1 change.md:2311）。
            //   ⚠️ 不得用 isHeap 判：它在上一行被显式丢弃，且 enum 与 record 的 isHeap 语义不同源。
            trec.kind = enumTypes_.contains(name) ? (1u << 9)    // TypeKindBits::Enum（meta.h:33）
                                              : (1u << 0);   // TypeKindBits::Record
            trec.nsName = nsName_;
            trec.descSymbol = "";      // 🔴 O11：基础投影阶段 desc 恒为空串（不解析 `_desc` 列）
            // feature-21 P8（B1/D11）：Aura 限定名 = 文件 stem + "." + 类型名（与编译期
            //   Evaluator.cpp:56-58 的 moduleNameOf 同口径：stem，不是 moduleName，不是别名）。
            trec.auraQualifiedName = std::filesystem::path(sourceFile_).stem().string() + "." + name;
            // feature-21 P8（D10）：泛型**声明**级 fields/methods/typeParams 全 0（布局随实参变化）。
            trec.isGeneric = typeAliasTemplateParams_.contains(name);
            if (!trec.isGeneric) {
                auto fit = recordFieldsOf_.find(name);
                if (fit != recordFieldsOf_.end()) trec.fields = fit->second;
            }
            // ⚠️ 范围说明：`kTypeTable` 本阶段只含**用户声明类型**（内建/容器类型不收集 ——
            //   它们的 desc 是手写的，见 §1.1-B3）。
            metaCollector_->collectType(std::move(trec));

            // ============================================================
            // feature-21 P8（D6，change.md 阶段 3 第 3.4 步）：enum 变体收集（形态 1/2）
            //
            // 收集条件（F34/P1-新3）：**只遍历 `registeredTypes_`** ⇒ 导入 enum **不在**其中
            //   （F34）⇒ 本模块不产导入 enum 的行（行由声明模块产，F33 探针实证 / D6）。
            // 形态 1：tag = intValue，无 payload（valueKind = 0）。
            // 形态 2：tag = 变体下标；关联值按 design §5.1 五行表分派（fillVariantPayload）。
            // ============================================================
            if (auto et = enumTypes_.find(name); et != enumTypes_.end()) {
                const EnumSemType& en = *et->second;
                for (size_t i = 0; i < en.variants.size(); ++i) {
                    const EnumVariantSem& v = en.variants[i];
                    EnumVariantRec vr;
                    vr.enumName = name;
                    vr.name = v.name;
                    if (en.plainInt) {
                        vr.tag = static_cast<uint32_t>(v.intValue);
                        vr.valueKind = 0;
                        vr.scalar = 0;
                    } else {
                        vr.tag = static_cast<uint32_t>(i);
                        // 取值口径（design §5.1 五行表）：
                        //   绑定 int/bool → kind 1、scalar=值
                        //   绑定 float   → kind 2、scalar=位模式
                        //   绑定 string/record → kind 3、getter
                        //   绑定 enum 壳/None（值语义）→ kind 1、scalar=_Tag 整数值
                        fillVariantPayload(vr, v, static_cast<uint32_t>(i));
                    }
                    // 3.5 的 `_valgetter_<V>` 定义落在本模块命名空间内（多文件 ⇒ 非空）。
                    vr.getterNs = nsName_;
                    metaCollector_->collectEnumVariant(std::move(vr));
                }
            }
        }
    }

    // ============================================================
    // feature-21 P8（2.9）：容器/组合/泛型实例的 TypeInfo 行（kContainerTypeTable 的生产者）
    // ⚠️ 顺序（§2.9）：类型收集（上方 registeredTypes_）→ collectContainerTypes_() →
    //   collectAnnotations → finalize()（容器行必须参与 finalize 的下标分配）。
    //   本函数只在本模块的 CodeGenerator 内跑 ⇒ 仍是无锁的线程私有收集。
    // ============================================================
    collectContainerTypes_();

    // ============================================================
    // 🔵 feature-21 Phase 5（P5-6，change.md §8.3 / M14）：注解配对
    //
    // ⚠️ **M14 时序写死**：A 遍符号收集（`:859-` 的 `collectSymbol`）+ 类型收集（上方
    //    `registeredTypes_` 循环）**之后**、`finalize()` **之前** —— 单文件 `finalize()` 在下方
    //    Inline 块内（`single.finalize()`），多文件在 `main.cpp` 主线程的汇总段。
    //    此刻 `MetaSymbolRec::index` / `MetaTypeRec::index` **仍未分配**（`collectAnnotations`
    //    只追加 `annotations`）；`renderTables` 之后才读 `index` 渲染 `kAnnotTable`。
    // ⚠️ 顺序错（放到 `finalize()` 之后）**不会崩**，但 `kAnnotTable` 的 index 会与
    //    `kSymbolTable` / `kTypeTable` 错位（静默错条目）。
    // ⚠️ 线程：per-module collector 是本模块线程私有 ⇒ 仍无锁（多文件并行安全）。
    // ============================================================
    if (metaCollector_)
        metaCollector_->collectAnnotations(metaCollector_->moduleKey(), config.annotations);

    // §3.5(e)：Inline 模式且注入了 collector ⇒ 生产 metaImpl（复用 MetaMerger 的**单模块形态**，
    //   这样 emitTablesInline 只需一套签名 —— O1 的类设计天然支持）。
    if (metaMode_ == CodeGenConfig::MetaMode::Inline && metaCollector_) {
        MetaMerger single;
        single.addModule(*metaCollector_);
        single.finalize();
        // 🔵 P5-6（M13）：`reflectUsed_` 下传（本模块的 gate；多文件走 main.cpp 的 emitMetaImpl）
        unit.metaImpl = MetaEmit::emitTablesInline(single, reflectUsed_);   // 表定义段（自含 include + thunk 前置声明）
    }
    // External 模式：metaImpl 留空（表由 aura.meta.cpp 承载，见 §3.6b）

    unit.header = header.str();
    unit.impl   = impl.str();
    return unit;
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
void CodeGenerator::fillVariantPayload(EnumVariantRec& r, const EnumVariantSem& v,
                                       uint32_t variantIndex) {
    r.name = v.name;
    r.tag  = v.hasExplicitValue ? static_cast<uint32_t>(v.intValue) : variantIndex;
    const ASTNode* ve = v.valueExpr;
    if (!ve) { r.valueKind = 0; r.scalar = 0; return; }          // 形态 1：无 payload
    r.valueTypeName = v.valueType ? anyTypeNameOf(*v.valueType) : std::string();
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
        r.getterName = "_valgetter_" + safeName(v.name);          // 与 §2 3.5 的生成名同源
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
std::string CodeGenerator::auraTypeNameOf(const TypeExpr& t) {
    if (auto* n = dynamic_cast<const NamedType*>(&t)) {
        std::string s;
        for (const auto& p : n->namespacePrefix) s += p + ".";
        s += n->name;
        if (!n->typeArgs.empty()) {
            s += "<";
            for (size_t i = 0; i < n->typeArgs.size(); ++i) {
                if (i) s += ", ";
                s += n->typeArgs[i] ? auraTypeNameOf(*n->typeArgs[i]) : std::string("?");
            }
            s += ">";
        }
        return s;
    }
    if (auto* l = dynamic_cast<const ListType*>(&t))
        return "Array<" + (l->elementType ? auraTypeNameOf(*l->elementType) : std::string("?")) + ">";
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&t))
        return g->name;
    return "";
}

void CodeGenerator::genDecl(std::ostream& h, std::ostream& cpp,
                             const Decl& decl, CompileUnit& /*unit*/,
                             bool declarationsOnly) {
    // ============================================================
    // 🔵 feature-21 Phase 5（P5-6，change.md §8.5 / M10 / K2）：`#type` 合成 `MetaTypeRec`
    //
    // ⚠️ **M10 插入点写死**：必须在下面 `if (isComptimeDecl(decl)) return;` **之前** ——
    //    `isComptimeDecl` 对 `MetaTypeDecl` 直接返回 true（`AST/Stmt.h:687`），放它之后
    //    ⇒ `#type` 永远到不了插入点（v4 的「`isComptimeDecl` 特判处」是错的）。
    // ⚠️ 门控（审查 🔴-6）：仅 **A 遍**（`declarationsOnly`）+ 仅 **`reflectUsed_`** + 仅 **`pub`**
    //    + `metaCollector_` 非空 —— 四项缺一不收集（零成本：无 import reflect 时产物逐字节不变）。
    // ⚠️ **K2：与同名 `type E` 不去重**（允许两条）：
    //    · `#type` 走本分支（`kind` 带 bit10 = CompileTime，`typeByName` 第一轮只认 bit10 ⇒ D31 优先）；
    //    · 普通 `type E` 仍走 `generate()` 末尾按 `registeredTypes_` 的收集（kind = Record/Enum）。
    //    多一条普通记录对 `kTypeCount` 无害（索引稳定、`#type` 在前），B7' 期望 `kind()=="type"`。
    // ⚠️ `kind` 写**等值字面量** `(1u << 10)` 而非 `aura_rt::meta::TypeKindBits::CompileTime`：
    //    `src/` **不 include runtime 头**（全仓零命中）⇒ 照 §8.5 的写法会「未声明」编不过；
    //    与下方 `rec.flags` 的 `1u << 0` / `1u << 1` 同款既有惯例（Y4 的位值见 `runtime/meta.h`）。
    // ============================================================
    if (auto* md = dynamic_cast<const MetaTypeDecl*>(&decl)) {
        // 仅 A 遍 + 仅 reflectUsed + 仅 pub + metaCollector_ 非空（审查 🔴-6）
        if (declarationsOnly && reflectUsed_ && md->isPublic && metaCollector_) {
            MetaTypeRec rec;
            rec.name = md->name;
            rec.kind = static_cast<uint32_t>(1u << 10);   // TypeKindBits::CompileTime（Y4：全限定枚举在 runtime/meta.h）
            rec.nsName = "";     // Y6：`#type` 无 C++ `_desc`（纯编译期声明）⇒ nsName 空；kTypeTable 的 desc = nullptr，GC 不追踪
            metaCollector_->collectType(std::move(rec));
        }
        return;                                   // 其余 #type 仍跳过
    }
    // feature-21：编译期声明一律不生成（`#fun` / `#` 接收者方法 / `#type` / `#const`）
    if (isComptimeDecl(decl)) return;
    if (auto* t = dynamic_cast<const TypeDecl*>(&decl)) {
        // 类型声明在 A 遍生成（B 遍跳过，避免重复）
        if (declarationsOnly)
            { genTypeDecl(h, cpp, *t); return; }
        return;
    }
    if (auto* i = dynamic_cast<const InterfaceDecl*>(&decl)) {
        // 接口声明在 A 遍生成；适配器在第三遍 A 之后统一生成
        // （需 record struct 已完整定义，见 genDecl 后的 iface 收尾循环）
        if (declarationsOnly)
            { genInterfaceDecl(h, *i); return; }
        return;
    }
    if (auto* f = dynamic_cast<const FunDecl*>(&decl)) {
        // ---- feature-18 P3 §3.5(c)：收集挂钩（**仅 A 遍** —— B 遍会重复；
        //      现成范式：类型声明在 A 遍生成、B 遍跳过，`CodeGen.cpp:487-489`）----
        // ⚠️ P3 原排除 `main` 的理由（**历史，已被 P4a 批 1 推翻**）：其 C++ 名是 `aura_main`
        //    （`namedFnCppName` 不做该映射、`declaredFunNames_` 存的是 "aura_main"）⇒ 物化 thunk
        //    会生成对 `main` 的错误直呼；且 main 不是一等函数值。
        // 🔴 feature-18 P4a 批 1（A2，change.md §3.1.2 修法B / CP1c）：**main 也收集** ——
        //    理由：`genFunDecl` **会**为 main 走生成路径（`CodeGen.cpp:592-602` 还要据它产入口）
        //    ⇒ 若 main 无 seq，P4a 的 `FrameGuard` 注入（批 2）在 `frameSeqOf_` 里**查不到编号**
        //    ⇒ 帧表缺 main 行、且其后编号整体错位（`kModuleBase + seq` 与全局 index 不再恒等）。
        //    · `isFrame = true`（帧表**要**有 main 行）；
        //    · `materialize` 列**走空占位**、**不生成 thunk**：main 的形参是 `io: Io`（非
        //      int/float/bool）⇒ 下方 thunk 生成循环在 `sigOk` 判负处 `continue`（`:509`）
        //      ⇒ 本记录被 `pruneUnmaterialized` **降级**（A1：`thunkName` 清空 ⇒ 表项渲染
        //      `nullptr`，A1b）⇒ 既不会「错误直呼 main」，也不产生悬空表项；
        //    · `name` 用 **"main"**（用户可见名，change.md §9-N3）；**不是** `aura_main`；
        //    · 构造器不动（`!m->isConstructor` 保留 —— change.md §3.1.2 缺口 D：构造器走
        //      `genConstructor` 早退，P4a 既不收集也不注入，留 P4b）。
        if (declarationsOnly && metaCollector_) {
            MetaSymbolRec rec;
            rec.name    = f->name;                              // 裁定②：函数 = 裸名
            rec.file    = sourceFile_;                          // 与 Error.file 同源
            rec.defLine = static_cast<uint32_t>(decl.line);     // §9-V1：ASTNode::line
            rec.kind    = 0;                                    // SymbolKind::Fn
            // flags：本阶段只定义两位（余位恒 0 —— §3.5(c)/O26-②）。
            // ⚠️ 实测差异（见回报 §6）：change.md §3.5(c) 直接写 `kSymThrows` / `kSymCoroutine`，
            //   但这两个枚举量定义在 `runtime/meta.h` 的 `aura_rt::meta` 中，而 `src/`
            //   **从不 include runtime 头**（全仓零命中）⇒ 照抄**编不过**。故此处写等值字面量
            //   （bit0 = throws、bit1 = coroutine，与 runtime/meta.h 的 SymbolFlags 对齐）。
            rec.flags   = (f->throws ? (1u << 0) : 0u)
                        | (coroutineFunctions_.contains(f->name) ? (1u << 1) : 0u);
            rec.ownerName = "";                                 // 函数无 owner
            rec.nsName    = nsName_;                            // 🔴 O26-①：genDecl 内 `unit` 被注释掉（B9）
            rec.isFrame   = true;                               // §3.2.2：函数/方法恒进帧表
            // feature-21 P8（B1）：返回类型 + 形参表
            rec.returnTypeName = f->returnType ? auraTypeNameOf(*f->returnType) : std::string();
            for (const auto& p : f->params) {
                ParamRec pr;
                pr.name = p.name;
                pr.typeName = p.type ? auraTypeNameOf(*p.type) : std::string();
                if (p.type) {
                    const std::string ct = mapParamType(*p.type);
                    pr.isGc = isGcPointerType(ct);      // 与 DeclGen.cpp:102 同判据（'*' 结尾）
                }
                pr.hasDefault = (p.defaultExpr != nullptr);
                rec.params.push_back(std::move(pr));
            }
            // 🔴 feature-18 P4a 批 1（A3，change.md §3.1.3）：把本模块 seq 记进 `frameSeqOf_`（B 遍注入查）。
            //   ⚠️ 键**必须**在 `std::move(rec)` **之前**取 —— `collectSymbol` 是**按值收**，
            //     move 之后调用方这份 `rec.name` 已是空串（而 `rec.seqInModule` 也仍是默认 0，
            //     **不能**用它代替返回值）。本键 == `rec.name` == `f->name`（函数 = 裸名）。
            const std::string symKey = rec.name;
            frameSeqOf_[symKey] = metaCollector_->collectSymbol(std::move(rec));
        }
        genFunDecl(h, cpp, *f, declarationsOnly);
        return;
    }
    if (auto* m = dynamic_cast<const MethodDecl*>(&decl)) {
        // ---- feature-18 P3 §3.5(c)：收集挂钩（仅 A 遍）----
        // ⚠️ 构造器不收集：其物化形态是 `kind=2`（`genCallableObjValueWrap` 的 `_ctor` 转发），
        //    与本批的 kind=0/1 模板不同；`change.md §3.5(c)` 未覆盖该形态（本批不涉及）。
        if (declarationsOnly && metaCollector_ && !m->isConstructor) {
            MetaSymbolRec rec;
            rec.name    = m->receiverType + "." + m->name;      // 裁定②：方法 = ReceiverType.method
            rec.file    = sourceFile_;
            rec.defLine = static_cast<uint32_t>(decl.line);
            rec.kind    = 1;                                    // SymbolKind::Method
            rec.flags   = (m->throws ? (1u << 0) : 0u)
                        | (coroutineFunctions_.contains(m->receiverType + "." + m->name)
                               ? (1u << 1) : 0u);
            rec.ownerName = m->receiverType;
            rec.nsName    = nsName_;
            rec.isFrame   = true;
            // feature-21 P8（B1）：方法同样带返回类型与形参表（kMethodTable 行要用）
            rec.returnTypeName = m->returnType ? auraTypeNameOf(*m->returnType) : std::string();
            for (const auto& p : m->params) {
                ParamRec pr;
                pr.name = p.name;
                pr.typeName = p.type ? auraTypeNameOf(*p.type) : std::string();
                if (p.type) pr.isGc = isGcPointerType(mapParamType(*p.type));
                pr.hasDefault = (p.defaultExpr != nullptr);
                rec.params.push_back(std::move(pr));
            }
            // 🔴 feature-18 P4a 批 1（A3，change.md §3.1.3）：同函数侧 —— 键 = `rec.name`
            //   （= `ReceiverType.method`）；同样必须在 `std::move(rec)` 之前取。
            const std::string symKey = rec.name;
            frameSeqOf_[symKey] = metaCollector_->collectSymbol(std::move(rec));
        }
        genMethodDecl(h, cpp, *m, declarationsOnly);
        return;
    }
}

// ============================================================
// 输出辅助
// ============================================================

void CodeGenerator::newline(std::ostream& os) { os << '\n'; }

void CodeGenerator::indent(std::ostream& os) const {
    for (int i = 0; i < indentLevel_; ++i) os << "    ";
}

void CodeGenerator::dedent(std::ostream&) { /* no-op */ }

void CodeGenerator::writeLine(std::ostream& os, const std::string& line) {
    // #31：语句写出前先落盘待写 outer 前缀（保证 auto _aX_Y 声明先于引用它的语句）。
    // C++ 参数求值先序于函数体：调用 writeLine(genExpr(...)) 时实参 genExpr 先执行
    //（outer 进缓冲）→ 进入函数体 flush 先落盘 → 语句后输出——机制性保证顺序。
    flushHoistPrefix(os);
    indent(os);
    os << line << '\n';
}

void CodeGenerator::flushHoistPrefix(std::ostream& os) {
    if (hoistPrefixPending_.empty()) return;
    // 逐行补缩进落盘（outer 语句生成时未带 indent，保持与函数体缩进风格一致）
    std::istringstream iss(hoistPrefixPending_);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty()) indent(os);
        os << line << '\n';
    }
    hoistPrefixPending_.clear();
}

// feature-12 批次 1（方案 F）：把闭包 struct 定义写入 header（文件作用域）。
// 调用时机：unit.header = header.str() 之前、命名空间已打开、B 遍已跑完。
// 拼接顺序：closureHeaderStack_ 里每层是「该层收集到的定义（子先父后已就序）」，
//           按栈序（外层在前）拼接即可——因为每层内部已保证子定义在其之前。
void CodeGenerator::flushClosureHeader(std::ostream& header) {
        if (closureHeaderStream_.empty()) return;
    header << "\n    // ==== feature-12：泛型闭包（多态值形态）文件作用域定义 ====\n";
    header << closureHeaderStream_;
    if (closureHeaderStream_.back() != '\n') header << '\n';
    closureHeaderStream_.clear();
    closureHeaderStack_.clear();
}

std::string CodeGenerator::indentStr() const {
    return std::string(static_cast<size_t>(indentLevel_) * 4, ' ');
}

std::string CodeGenerator::safeName(const std::string& name) {
    // C++ 关键字/保留字冲突保护 — 编译器遇到冲突变量名时加后缀 _
    static const std::unordered_set<std::string> cppKeywords = {
        "class", "template", "typename", "auto", "const", "new",
        "delete", "virtual", "override", "default", "static", "enum",
        "double", "float", "int", "bool", "char", "short", "long",
        "void", "switch", "case", "break", "continue", "return",
        "if", "else", "for", "while", "do", "goto", "try", "catch",
        "throw", "namespace", "using", "public", "private", "protected",
        "struct", "union", "operator", "sizeof", "this", "true", "false",
        "nullptr", "noexcept", "mutable", "explicit", "export",
        "volatile", "register", "extern", "inline", "typedef",
        "friend", "constexpr", "consteval", "constinit", "decltype",
        "concept", "requires", "co_await", "co_return", "co_yield",
        "alignas", "alignof", "and", "and_eq", "bitand", "bitor",
        "compl", "not", "not_eq", "or", "or_eq", "xor", "xor_eq"
    };
    if (cppKeywords.contains(name)) return name + "_";
    return name;
}

// ============================================================
// 错误
// ============================================================

void CodeGenerator::error(const ASTNode& node, const std::string& msg) const {
    diag_.error(node, "codegen: " + msg);
}

// ============================================================
// feature-18 P4a 批 2（A7）：函数/方法体入口帧注入
// ============================================================

void CodeGenerator::emitEntryFrame(std::ostream& out, const std::string& symKey,
                                   uint32_t defLine, const ASTNode& node) {
    // 🔴 **P4a 修正（2026-10-02，主 Agent 定位）：帧注入必须随 meta 收集门控。**
    //    根因：`frameSeqOf_` 只在 A 遍「`declarationsOnly && metaCollector_`」时填充
    //    （`CodeGen.cpp:737/767`）⇒ **`metaCollector_ == nullptr` 时它恒为空**。
    //    而本函数原先**无条件**查表并 `error(...)` ⇒ 在「不注入 collector」的编译路径上
    //    （`test/framework/test_helpers.h:135` 的 `compileSource` 用默认 `CodeGenConfig{}`）
    //    **每个函数都报错** ⇒ 实测 **416 个单测转红**（全量 `1419 / 1003 passed / 416 failed`）。
    //    ⚠️ `aurac` CLI 恒注入 collector ⇒ **掩盖了该缺陷**（批 2/3 的端到端验证因此未发现）。
    //    ✅ 语义：无元数据表 ⇒ 无 `kModuleBase`/`kSymbolTable` ⇒ **无帧编号可言** ⇒ 不注入
    //       （与 P3 §4.4 的「门控」语义一致：本特性随元数据表启用）。
    if (!metaCollector_) return;

    auto it = frameSeqOf_.find(symKey);
    if (it == frameSeqOf_.end()) {
        // 🔴 R5（简报 §2）：**禁止静默跳过**。静默 = 该函数无帧 ⇒ Error.stack traceback
        //   断链，且「缺帧」不改变任何可观测行为 ⇒ **批 4 的单测无法发现**。
        //   此处记诊断错误 ⇒ main.cpp 的 `diag.hasErrors()` 判负 ⇒ 编译以非 0 退出。
        error(node, "feature-18 frame injection: frameSeqOf_ has no seqInModule for symbol '"
                    + symKey + "'（A 遍收集钩子未登记该符号）—— 帧注入失败，禁止静默继续");
        return;
    }
    // ⚠️ 命名空间必须写全 `aura_rt::meta::symbolIndexAt`（**不是** `aura_rt::symbolIndexAt`）：
    //    symbolIndexAt 定义在 aura_rt::meta（runtime/meta.h:19 开命名空间、:99 定义）⇒ 写错编不过。
    // 变量名含定义行号 ⇒ 同一作用域唯一（P4a 每个函数/方法体恒 1 处注入；P4b 的 lambda 另有其行号）。
    // 编号二元组 (moduleIdx, seqInModule) 为编译期常量，运行期由 symbolIndexAt 换算成全局 index
    //   （= kModuleBase[moduleIdx] + seqInModule，runtime/meta.h:99-101）。
    out << "  aura_rt::FrameGuard _lsg_" << defLine
        << "(aura_rt::meta::symbolIndexAt(" << throwSiteModuleIdx_ << "u, "
        << it->second << "u), " << defLine << "u);\n";
}

// ============================================================
// 🔵 feature-18 P4b-1 B5：协程上下文 lambda 的**匿名帧**注入
//   change.md：裁定④（四处）/ 裁定⑧（两级帧区）/ §3.1.2 缺口 C / §8.2 B0b / §6.2 C6–C8
// ============================================================
void CodeGenerator::emitAnonFrame(std::ostream& out, const std::string& kindName,
                                  uint32_t defLine, const ASTNode& node) {
    // 🔴 **门控（R7 / change.md §0.2 判据②，P4a 的血泪）**：`NullMetadata` ⇒ **零注入**。
    //   与 `emitEntryFrame`（:905）/ `StmtGen` 的 `setFrameLine` 门控**同源**：
    //   无元数据表 ⇒ 无 `kFrameTable` / `kAnonFrameBase` ⇒ 编号无从谈起 ⇒ 不发守卫。
    //   ⚠️ 门控必须**同时**覆盖「登记」与「发射」两件事 —— 只 gate 一侧会留下
    //      「登记了匿名帧却没有对应 kFrameCount 增量」或反之的错位。
    (void)node;
    if (!metaCollector_) return;

    // 登记 + 取号（**同源**：同一个 `seq` 既进表、又进注入文本）
    const uint32_t seq = metaCollector_->collectAnonFrame(
        MetaAnonFrameRec{ "<" + kindName + "@" + std::to_string(defLine) + ">",
                          sourceFile_, defLine });
    ++anonFrameSeq_;   // 仅作本模块计数自证（登记序号以 collector 返回值为准）

    // 注入形态（§3.1.4 N12 的运行时表达式形态 —— 匿名帧走**另一个区**的换算函数）：
    //     aura_rt::FrameGuard _lsga_<line>_<seq>(
    //         aura_rt::meta::anonFrameIndexAt(<moduleIdx>u, <seq>u), <line>u);
    // ⚠️ 命名空间必须写全 `aura_rt::meta::`（同 `symbolIndexAt`，见 :916 的教训）。
    // ⚠️ RAII：构造 pushFrame、析构 popFrame（异常路径亦配平）—— 与函数帧守卫同一机制。
    out << indentStr() << "aura_rt::FrameGuard _lsga_" << defLine << "_" << seq
        << "(aura_rt::meta::anonFrameIndexAt(" << throwSiteModuleIdx_ << "u, "
        << seq << "u), " << defLine << "u);\n";
}

// ============================================================
// feature-15 S6：帧级根表
//
// feature-15 S9-C7：旧轨开关（整程序关闭 + 逐组选择）已删除 ⇒ 帧根表是
//   **唯一**路径，本函数无条件分配帧 id 并发声明（原 `frameRoots_`/`rootGroups_` 门控已移除）。
// ============================================================

void CodeGenerator::emitRootFrame(std::ostream& out) {
    currentFrameId_ = nextFrameSeq_++;     // 分配新 id（由 FrameIdGuard 的析构负责恢复外层）
    frameEmitted_   = true;
    out << "  aura_rt::RootFrame _rf_" << currentFrameId_ << ";\n";
}

CodeGenerator::FrameIdGuard::FrameIdGuard(CodeGenerator& g, std::ostream& out) : g_(g) {
    // ① 保存外层帧上下文
    g_.frameIdStack_.push_back(g_.currentFrameId_);
    g_.frameEmittedStack_.push_back(g_.frameEmitted_ ? 1u : 0u);
    // ② 进入本帧：分配新 id 并发射声明（开关关闭 / 未选组时 emitRootFrame 置 frameEmitted_=false）
    g_.emitRootFrame(out);
}

CodeGenerator::FrameIdGuard::~FrameIdGuard() {
    // ③ 恢复外层帧上下文（**必须**；否则外层后续 genBlock 会引用闭包内的 _rf_）
    g_.currentFrameId_ = g_.frameIdStack_.back();           g_.frameIdStack_.pop_back();
    g_.frameEmitted_   = g_.frameEmittedStack_.back() != 0; g_.frameEmittedStack_.pop_back();
    // ⚠️ nextBlockId_ 与 nextFrameSeq_ **不复原**：全局唯一，便于读产物（P2-1）
}

// ============================================================
// feature-15 S7-B0：IIFE 清理守卫
//   IIFE 的 lambda 体是独立 C++ 作用域，但生成时**完全不经 `genBlock`**（各生成点是手拼
//   `"[&]() -> X* {"`），因此没有块级 `RootFrame::Scope`。若在里面 `_rf_.add(...)`，槽在 IIFE
//   返回后仍留在外层帧 ⇒ 表达式位于循环中时每次求值累积一个槽 + 保住一个死对象。
//   · 注入条件与 genBlock 守卫同款：本帧已发 `_rf_<id>`（frameEmitted_）；
//     否则返回空串 ⇒ 无帧上下文时不生成裸 `_rf_` 引用。
//   · 帧归属：挂 `currentFrameId_`。IIFE 在闭包/spawn 体内时该值已由 FrameIdGuard 切到
//     它自己的帧；在外层函数体内时就是外层帧 —— 两种情形都正确。
//   · 语义等价性：IIFE 返回时 Scope 析构清槽 ⇒ `return _raw;` 返回的指针「返回后无根」。
//     旧路径（`GcRootHandle` 在 IIFE 体内析构）同样如此 ⇒ 不是本批引入的新风险。
// ============================================================
std::string CodeGenerator::iifeScopeGuardStmt(const std::string& indent) {
    // S9-C7: unconditional (the old G2 gate is gone; frameEmitted_ still decides).
    if (!frameEmitted_) return "";
    return indent + "aura_rt::RootFrame::Scope _rfScope_iife_"
         + std::to_string(nextBlockId_++) + "(_rf_"
         + std::to_string(currentFrameId_) + ");\n";
}

// ============================================================
// feature-15 S7-B5（方案 E）：值持有型根的声明文本（帧槽薄句柄 / GcRootHandle）
//
// 7 个发射点（#28/#30/#33/#34/#38/#39/#41）的旧轨形态**统一**是
//   `GcRootHandle<T> name(initExpr, GcRootScope::ThreadLocal)`   ← Value 模式
// （值拷进句柄的 `val_`，GC compact 原位重写 `val_`，`name.get()` 读 `val_`）。
// `FrameSlot<T> name(_rf_<id>, initExpr)` 在语义上与之**逐项对齐**：
//   拷贝进 `value_` ↔ 拷贝进 `val_`；登记 `&value_` 到帧 ↔ 注册 `val_` 到线程局部链；
//   `get()` 返回 `value_` ↔ `get()` 返回 `val_`。
// ⇒ 产物侧唯一变化是**声明文本**：所有 `name.get()`、捕获槽类型串（`gcRootTypes_`）、
//   spawn 的 Global 句柄转换、`StmtLet.cpp:916` 的「是否已根」判定**全部不变**。
//
// ⚠️ 模板实参必须与旧轨**同串**：`#28/#30/#38` 传的是 `decltype(<raw裸名>)`（如
//   `decltype(s_raw)`），切到 FrameSlot 后 `<raw裸名>` 仍是那个 `_raw` 变量（声明照旧
//   保留）⇒ 类型完整、不引用不存在的名字。**不要**换成源码名。
// ⚠️ `#41` 的 initExpr 是调用侧已有的 `const_cast<T&>(<raw>)` —— 与旧轨同款，
//   FrameSlot 自身不处理 const（`T` 恒为非 const 指针类型）。
// ============================================================
std::string CodeGenerator::rootHandleDeclText(const std::string& cppType,
                                              const std::string& name,
                                              const std::string& initExpr) const {
    // S9-C7: the FrameSlot branch is the only one left. The `frameEmitted_` test is kept
    // because a frame-less context (rare, e.g. codegen without a RootFrame skeleton) still
    // must not reference an undeclared `_rf_N`.
    if (frameEmitted_) {
        return "aura_rt::FrameSlot<" + cppType + "> " + name + "(_rf_"
             + std::to_string(currentFrameId_) + ", " + initExpr + ")";
    }
    return "aura_rt::GcRootHandle<" + cppType + "> " + name + "(" + initExpr
         + ", aura_rt::GcRootScope::ThreadLocal)";
}

// ============================================================
// feature-15 S8（G4 跨线程，帧级 Global）
//
// 目标：把「每变量一个 Global 句柄」降为「每 lambda 一帧 + 每变量一个帧槽」。
// 旧轨（未选 G4）：`[x = GcRootHandle<T>(x.get(), Global)]` —— Global 根节点每个变量一个。
// 新轨（选 G4）：  `[_sp_cap_x = x.get()]` + body 首行
//                  `aura_rt::FrameSlot<decltype(_sp_cap_x)> x(_rf_N, _sp_cap_x);`
//                  —— 捕获项只是**裸值**（不注册根），真正的根是 lambda 体内的**栈局部**帧槽。
//
// ⚠️ 三个硬约束（违反即引入悬垂，见 scripts/f15_s9_s8_step1_survey.md §2/§3）：
//   ① **绝不能** `add(&this->cap_x)`：捕获值在 lambda 对象 / GC 堆闭包里，地址会被
//      compact 搬移 ⇒ 必须先复制到 lambda 体的**栈局部**再登记（下方 slotDecls 正是这条）。
//   ② 类型串用 `decltype(<捕获项>)`（lambda 体内可见）；不能用 `gcRootTypes_` 的
//      `decltype(<raw>)`（`<raw>` 是外层变量，lambda 体内不可见 ⇒ 坏 C++）。
//   ③ 只在捕获源**确为 GC 根**时生效：自由变量看 `gcRootTypes_`；receiver 看
//      `receiverSourceIsRooted()`（裸 `this` 的接口默认方法/视图上下文**保留 Global**）；
//      viewRoot（复合偏移语义）与显式堆实参（临时值无外层变量持有）**保留 Global**。
// ============================================================
bool CodeGenerator::g4Enabled() const {
    // S9-C7: the G4 group bit is gone; gating is now just "we are inside a frame".
    return frameEmitted_;
}

std::string CodeGenerator::crossThreadCapName(const std::string& name) const {
    return "_sp_cap_" + safeName(name);
}

bool CodeGenerator::g4SlotVar(const std::string& name) const {
    // feature-15 S9-C3（判据迁移）：判据统一到类型表 `gcRootTypes_`（原独立名字集已删）——
    //   两者登记范围逐点一致（S9-C3 阶段 1 门禁实证：6 样本 × 两轨产物 md5 全同）。
    return g4Enabled() && gcRootTypes_.count(safeName(name)) > 0;
}

std::string CodeGenerator::crossThreadSlotDecls(const std::vector<std::string>& names) const {
    if (!g4Enabled()) return "";
    std::string out;
    for (auto& n : names) {
        const std::string cn = safeName(n);
        // 只有真 GC 根（外层 FrameSlot / GcRootHandle 持根）才帧槽化；
        // viewRoot 走 viewRootVarNames_（不在类型表）⇒ 自动跳过，保留 Global。
        // feature-15 S9-C3：判据统一到类型表（原名字集已删，登记范围逐点一致）。
        if (gcRootTypes_.count(cn) == 0) continue;
        out += indentStr() + "aura_rt::FrameSlot<decltype(" + crossThreadCapName(cn) + ")> " + cn
             + "(_rf_" + std::to_string(currentFrameId_) + ", " + crossThreadCapName(cn) + ");\n";
    }
    return out;
}

bool CodeGenerator::receiverSourceIsRooted(const FunctionGenContext& c) const {
    // receiverThisSourceExpr 三分支：① 闭包/spawn 物化句柄 `.get()`（有根）；
    // ② 方法入口句柄 `_this`（G1 裸针 + 外层帧槽）/`_this.get()`（有根）；
    // ③ 裸 `this` —— 接口默认方法 / 视图 this 上下文：`this` 是成员函数隐式指针，
    //    **没有任何句柄/帧槽持有它** ⇒ 窗口内无根 ⇒ 该上下文保留 Global。
    return !currentClosureThisHandle_.empty() || !c.methodThisHandle.empty();
}

std::string CodeGenerator::spawnThisCaptureItem(const FunctionGenContext& c) const {
    if (g4Enabled() && receiverSourceIsRooted(c))
        return "_sp_this_raw = " + receiverThisSourceExpr(c);
    return "_sp_this = aura_rt::GcRootHandle<" + c.receiverCppType + "*>("
         + receiverThisSourceExpr(c) + ", aura_rt::GcRootScope::Global)";
}

std::string CodeGenerator::spawnThisSlotDecl(const FunctionGenContext& c) const {
    if (g4Enabled() && receiverSourceIsRooted(c))
        return "aura_rt::FrameSlot<decltype(_sp_this_raw)> _sp_this_f(_rf_"
             + std::to_string(currentFrameId_) + ", _sp_this_raw);";
    return "aura_rt::GcRootHandle<" + c.receiverCppType + "*> _sp_this_f(_sp_this.get(), "
           "aura_rt::GcRootScope::Global);";
}

std::string CodeGenerator::spawnThisHandleName(const FunctionGenContext& c) const {
    // 线程形态旧轨直接用 init-capture 的 `_sp_this` 句柄；G4 新轨捕获的是裸值
    // `_sp_this_raw`（无 `.get()`）⇒ 必须物化出 `_sp_this_f` 帧槽供体内映射。
    if (g4Enabled() && receiverSourceIsRooted(c)) return "_sp_this_f";
    return "_sp_this";
}

} // namespace Aura

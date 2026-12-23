// src/CodeGen/CgPipeline.cpp — feature-24 批 10-B（P5-2）：代码生成管线编排
//   `CodeGenerator::Impl::generate`：原 CodeGen.cpp 的 `CodeGenerator::generate` 函数体逐字搬入
//   （唯一机械改动：`env_.initFromSummary(moduleView, C)` → `env.initFromSummary(moduleView, C)`）。
//   顺序：配置/状态装填 → 类型名/接口/枚举第一遍 → 唯一派生点 env.initFromSummary →
//   pendingMethods 收集 → 第三遍 A/B → thunk 物化 → main 入口 → 泛型闭包 struct 拼接 →
//   元数据收集/表发射（Inline/External）。
#include "CgImpl.h"
#include "../Sema/BuiltinRegistry.h"   // BuiltinRegistry::get().auraiInterfaces()
#include "../Sema/SemType.h"           // SemType 层级完整定义（PrimSemType/InterfaceSemType/EnumSemType...）
#include "MetaCollect.h"
#include "MetaEmit.h"
#include <algorithm>
#include <filesystem>
#include <functional>
#include <set>
#include <sstream>
#include <unordered_map>

namespace Aura {

// feature-24 批 4：从导入模块 summary 合成 InterfaceSemType（替代旧 `exports->types`
//   的 InterfaceSemType 条目；用于 `genIfaceAdapterFromSemType` 的本地 impl 导入接口适配器）。
//   方法事实走 summary.methodsOf(ifaceKey)（P0-1：接口方法 flags 由 MethodFact 承载）。
namespace {
std::unique_ptr<InterfaceSemType> ifaceSemTypeFromSummary(const meta::ModuleSummary& dm,
                                                           const std::string& ifaceBare,
                                                           const std::string& viewName) {
    auto out = std::make_unique<InterfaceSemType>();
    out->name = viewName;
    for (const meta::MethodFact* mf :
         dm.methodsOf(meta::SymbolKey{dm.id.path, ifaceBare})) {
        if (!mf) continue;
        InterfaceSemType::MethodSig ms;
        ms.name = mf->sig.name;
        for (const auto& pt : mf->sig.params)
            ms.paramTypes.push_back(pt.type ? pt.type->clone() : nullptr);
        ms.returnType = mf->sig.returnType ? mf->sig.returnType->clone() : nullptr;
        ms.throws = mf->sig.throws;
        ms.hasDefault = mf->hasDefaultBody;
        ms.hasCppImpl = mf->hasCppImpl;
        ms.defaultCount = mf->defaultCount;
        ms.where = nullptr;   // 接口方法 where 恒 nullptr（既有事实）
        out->methods.push_back(std::move(ms));
    }
    return out;
}
} // namespace

// feature-24 批 4：原 `collectImportedFnIfaceParams` / `collectImportedMethodIfaceParams`
//   已删除 —— 导入函数/方法接口形参表由 `CgModuleEnv::initFromSummary` 从导入 summary 派生。
CompileUnit CodeGenerator::Impl::generate(const Program& program, const GenerateOptions& opts) {
    const std::string& moduleName = opts.moduleName;
    const std::vector<CodeGenImport>& imports = opts.imports;
    const std::string& nsName = opts.nsName;
    const CodeGenConfig& config = opts.config;
    const std::string& sourcePath = opts.sourcePath;
    MetadataSink metaCollector = opts.metaCollector;
    C.mod.xmod_ = opts.xmod;

    // feature-24 批 4：GenerateOptions 必须带 xmod（summary 是 CodeGen 唯一事实来源）。
    if (!C.mod.xmod_) {
        C.diag.error(0, 0, "internal error: GenerateOptions::xmod is required "
                          "(feature-24 batch 4: CodeGen derives module facts from ModuleSummary)");
        return CompileUnit{};
    }
    // self 路径：优先显式 selfPath（测试过渡用），否则 sourcePath（生产两条路径两者同值）。
    const std::string selfPath = !opts.selfPath.empty() ? opts.selfPath : sourcePath;
    if (!C.mod.xmod_->summary(selfPath)) {
        C.diag.error(0, 0, "internal error: module summary is missing for '" + selfPath +
                          "' (feature-24 batch 4: Sema must publish the self summary before CodeGen)");
        return CompileUnit{};
    }
    meta::ModuleView moduleView(*C.mod.xmod_, selfPath);

    C.mod.sourceFile_ = sourcePath;     // feature-18 P2：Error.file 的真实来源
    // ---- feature-18 P3 §3.5(a)：与 C.mod.sourceFile_ 同处赋值 ----
    C.mod.nsName_          = nsName;    // §3.4(c)/V2：缓存的命名空间（genDecl 分派内没有 `unit`，只能用成员）
    C.mod.metaCollector_   = metaCollector;  // per-module 收集目标（线程私有）；NullMetadata = 本趟不收集 ⇒ 不注入帧/行号（§11.11 门控）
    C.mod.metaMode_        = config.metaMode;  // 🔴 O5：CodeGenerator 逐字段拷贝配置，**没有** config_ 成员
    C.mod.reflectUsed_     = config.reflectUsed;   // 🔵 feature-21 P5-6（§10）：运行期注解表 gate（显式成员，M13）
    // feature-24 批 5：io 同步由函数级 `#Io{ sync = true }` 事实驱动（genFunDecl /
    //   genMethodDecl 按声明 RAII 设置）；配置不再有 ioSync 旋钮。
    C.mod.ioSync_ = false;
    // feature-15 S6：帧级根表（逐字段拷贝；O5：无 config_ 成员）
    //   S9-C7：组位掩码已删，只剩恒真的总开关。
    C.mod.frameRoots_ = config.frameRoots;
    // 跨模块缺陷族 145/146/147：缓存本单元的 import 表（含 `exports` 只读指针）。
    //   `imports` 是形参，A 遍之后不再可达；三处修复点（ExprCall 的裸名归属、
    //   ExprMethodCall 的别名构造、本文件末尾的跨模块 impl 合入）都要查它。
    C.mod.imports_ = imports;

    CompileUnit unit;
    unit.moduleName = moduleName;
    unit.nsName     = nsName;

    std::ostringstream header, impl;
    C.out.headerStream_ = &header;
    C.out.implStream_   = &impl;

    // ---- feature-18 P3 §3.5(b)：External（多文件）模式注入 aura.meta.h ----
    // 🔴 O5：用成员 `C.mod.metaMode_`（`config_` **不存在** —— CodeGenerator 逐字段拷贝配置）。
    // ⚠️ 置于 `aura_rt.h` **之前**：§4.1-③ 断言「External ⇒ unit.header 以 aura.meta.h 开头」。
    // ⚠️ **P3 原记「单文件 unit.header 逐字不变」的红线已于 P4a 批 2 作废**（见下方 P4a 段）：
    //    A7 的帧注入对**泛型函数**（体入 header，`DeclFun.cpp:190 needsHeader = !tparams.empty()`）
    //    必然改写单文件 header ⇒ 该「逐字不变」前提**本身已被 P4a 打破**，与 include 无关。
    //    ⇒ 现有效红线为：`test_codegen_meta.cpp` 的 **② InlineModeHeaderUnchanged**
    //      （「注入 collector」vs「不注入」两侧 header **逐字节一致**）——
    //      新增的 include 按 `C.mod.metaMode_` 分支加 ⇒ **两侧同加 ⇒ 该断言仍成立**（批 2 已核）。
    if (C.mod.metaMode_ == CodeGenConfig::MetaMode::External) {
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
    if (C.mod.metaMode_ != CodeGenConfig::MetaMode::External) {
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
             C.mod.importNsNames_.insert(imp.modName);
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
             C.mod.importNsNames_.insert(imp.alias);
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
            C.typeSys->registerTypeName(t->name, !isEnum);
            // 🔴 R-1：**已声明的 enum** 的 AST 侧真源（本遍顺带收集）。用途**仅一个**：
            //   `genMethodDecl` 的生成期硬失败——「该接收者是已声明的 enum 却查不到
            //   `C.types.enumTypes_`」⇒ 装填时序错，直接 error。它**不参与任何生成决策**，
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
                C.types.declaredEnumNames_.insert(t->name);
                if (auto* en = CgDeclEmitter::enumTypeOf(*t)) C.types.enumTypes_[t->name] = en;
            }
        }
        if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))
            C.types.interfaceNames_.insert(i->name);
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            C.typeSys->registerTypeName(f->name, false);
        }
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (m->isConstructor)
                C.typeSys->registerTypeName(m->receiverType, true);
        }
    }

    // feature-24 批 4：旧表 1–19（含 recordMethods_ / interfaceImplementations_ /
    //   recordMethodIface_ / C.mod.declaredFunNames_ / coroutineFunctions_ / fnThrows_ 等）
    //   不再在本遍或后续 AST 扫描中填充 —— 统一由 `C.env->initFromSummary`（唯一派生点）
    //   从本模块 summary + 导入 summary 派生（见下方调用点）。

    // ============================================================
    // 🔴 批 6（B2）：**跨模块（导入）enum** 的第一遍装填（change.md §4.9.4-L18）
    // ------------------------------------------------------------
    // 上面那遍只看**本单元 AST 的 `TypeDecl`** ⇒ 导入 enum 不在其中（依赖模块的
    //   `TypeDecl` 归它自己的编译单元，`importExports` 只注入符号）。
    // 真源 = Sema 回填在**类型标注节点**上的 `EnumSemType`（TypeResolver.cpp 的 enum 回填，
    //   与 `TypeDecl::inferredType` 同款一跳）⇒ 本遍扫各 decl 的类型标注装填
    //   `C.types.enumTypes_` / `C.types.declaredEnumNames_` / `importedEnumNames_`（键 = 源码限定名 `a.Color`）。
    // 必须在本遍内完成：`mapType`（类型名映射）与 `collectTParams`（泛型形参收集）在生成期
    //   读 `importedEnumNames_`，晚一步 ⇒ 导入 enum 仍被当**堆类型**（补 `*`）与**泛型形参**。
    // ⚠️ 函数体内的 `let x: a.Color = …` 标注不在本遍可达范围内（体在生成期才遍历）⇒
    //   那条路径由 `mapType` 的**惰性装填**兜底（同一函数，幂等）。
    // ============================================================
    for (auto& d : program.decls) {
        if (!d) continue;
        if (isComptimeDecl(*d)) continue;   // feature-21：编译期声明不参与导入 enum 标注装填
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            for (auto& p : f->params) C.decls->registerImportedEnumAnnotations(p.type.get());
            C.decls->registerImportedEnumAnnotations(f->returnType.get());
        } else if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            for (auto& p : m->params) C.decls->registerImportedEnumAnnotations(p.type.get());
            C.decls->registerImportedEnumAnnotations(m->returnType.get());
        } else if (auto* t = dynamic_cast<const TypeDecl*>(d.get())) {
            C.decls->registerImportedEnumAnnotations(t->type.get());
        }
    }

    // ============================================================
    // 🔴 Step 0（准入 gate；change.md §4.8 Step 0 / R-1）：`C.types.enumTypes_` 装填时序最小验证
    // ------------------------------------------------------------
    // 判据：遍历 `program.decls`，凡 `TypeDecl` 且 `dynamic_cast<const EnumTypeExpr*>`
    //   非空者，断言 `C.types.enumTypes_.count(t->name) == 1`。缺失 ⇒ **装填晚于第一遍** ⇒
    //   四项依赖同时失效（①值接收者窄守卫 a/b/d ②`emitPendingMethodDecls` 的 isEnumRecv
    //   const ③`genEnumDecl` 取 variant 表 ④`enumUnderlyingType` 底层宽度）。
    //   ⇒ 硬报错（不静默、不产坏 C++）；生成期硬失败兜底另见 `DeclFun::genMethodDecl`（R-1）。
    // ============================================================
    for (auto& d : program.decls) {
        if (!d) continue;
        auto* t = dynamic_cast<const TypeDecl*>(d.get());
        if (!t || !t->type) continue;
        if (!dynamic_cast<const EnumTypeExpr*>(t->type.get())) continue;
        if (!C.types.enumTypes_.contains(t->name))
            C.error(*t, "enum '" + t->name + "' SemType is missing at the end of the first pass "
                  "(C.types.enumTypes_ not filled before generation; internal ordering bug - "
                  "see change.md §4.8 Step 0)");
    }

    // 适配器生成需遍历的接口集合 = 用户接口 + 内置接口（interfaces.aurai：Stringer/Comparable/Iterator）
    C.types.allIfaces_.clear();
    for (auto& d : program.decls) {
        if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get()))
            C.types.allIfaces_.push_back(i);
    }
    for (auto& i : BuiltinRegistry::get().auraiInterfaces())
        C.types.allIfaces_.push_back(i.get());

    // feature-24 批 4：第二遍「协程判定固定点」、`fnThrows_` 填表与
    //   collectImportedImplAdapters 调用全部删除 —— 旧表 1–19 统一由下方
    //   `C.env->initFromSummary`（唯一派生点）从 summary 派生（协程事实来自
    //   CoroAnalysis 写入的 sig.isCoroutine；可抛性来自 sig.throws；导入 impl 表来自
    //   ImplFact + adapterOwner/ifaceMethodHasAdapterImpl）。

    // 第三遍：生成代码
    // Phase 3-⑤：C.types.pendingMethods_ 收集（方法签名 mapType 映射）之前，先对所有函数/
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
                C.typeSys->registerTypeName(t->name, false);
        }
    }
    // ============================================================
    // feature-24 批 4：旧表 1–19 的**唯一派生点**（change.md §5.1.1）
    // ------------------------------------------------------------
    // 位置：第一遍类型名/接口名/枚举已注册、C.types.allIfaces_ 已装填（row 14/19 判据用）、
    //   第三遍 A/B 与 C.types.pendingMethods_ 收集之前。清空并重建全部旧表；生成期状态不动。
    // G3（FC4-4，N-35）：提前到 typeAliasTemplateParams_ 预填充**之前**——预填充里的
    //   collectTParams 依赖 `C.env->isKnownTypeName`（view_ 已绑定）识别「引用了已知类型」；
    //   若 view_ 未就绪，联合别名 `type U = A | B` 的成员 A/B 会被误当模板泛型参数 ⇒
    //   `typeAliasTemplateParams_["U"]` 误登记 ⇒ 返回 U 的函数退化成 `auto` + 体入头
    //   （multiple definition）。同一个派生点，仅提前绑定视角。
    // ============================================================
    env.initFromSummary(moduleView, C);

    // Phase 3-⑤b：C.types.pendingMethods_ 收集前预填充 C.types.typeAliasTemplateParams_（与
    // genTypeDecl 相同的模板参数扫描）——否则 struct 内嵌方法声明的 isFuncAliasRet
    // 判定（返回泛型函数类型别名 → auto，M1）在收集时因 C.types.typeAliasTemplateParams_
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
                C.typeSys->collectTParams(*t->type, tpSet);
                tp.assign(tpSet.begin(), tpSet.end());
            }
        }
        if (!tp.empty())
            C.types.typeAliasTemplateParams_[t->name] = tp;
    }
    // （feature-24 批 4 唯一派生点 env.initFromSummary 已在上方 typeAliasTemplateParams_
    //   预填充之前调用，见 G3/FC4-4 注释；此处不再重复调用。）

    // feature-24 批 5：旧 ioSync/decideCoro 固定点整块删除 —— 协程判定由 Sema 侧
    //   CoroAnalysis（按每函数 `sig.ioSync` 事实）写进 summary；CodeGen 只读
    //   `C.env->isCoroutineFn/Method`。

    // 先收集方法信息（供 genRecordStruct 嵌入声明）
    C.types.pendingMethods_.clear();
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
                pm.returnTypeStr = m->returnType ? C.typeSys->mapType(*m->returnType) : "void";
                // M1/M5：返回泛型函数类型别名（Mapper<A,U>）或直接写泛型函数类型
                // （fun(U,T)->U，含"未在方法模板参数中的闭包自身泛型"）→ struct 内声明
                // 写 auto（闭包自身泛型 U/T 未在方法模板参数中，显式写
                // std::function<U(U,T)> 会 'U' was not declared；auto 由方法定义体推导，
                // 与 genMethodDecl 一致）。返回泛型均在方法模板参数中的（如
                // Box<T>::identity() -> fun(T)->T）保持显式返回类型。
                if (m->returnType && C.typeSys->isFuncAliasRet(m->returnType.get()))
                    pm.returnTypeStr = "auto";
                else if (m->returnType
                         && dynamic_cast<const FunctionType*>(m->returnType.get())) {
                    auto mtp = C.typeSys->collectMethodTParams(*m);
                    std::set<std::string> retGen;
                    C.typeSys->collectTParams(*m->returnType, retGen);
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
                if (C.env->isCoroutineMethod(m->receiverType, m->name)
                    && pm.returnTypeStr != "auto") {
                    pm.returnTypeStr = "aura_rt::task<" + pm.returnTypeStr + ">";
                }
                for (auto& p : m->params) {
                    pm.paramTypes.push_back(p.type ? C.typeSys->mapType(*p.type) : "auto");
                    pm.paramNames.push_back(p.name);
                }
                // bug-07：struct 内方法声明的模板前缀参数 = collectMethodTParams 中
                // 非 receiver 泛型部分（receiver 泛型已在 struct 模板作用域内）。方法
                // 自身裸泛型（apply(f: fun(U)->U) 的 U）须声明为类内函数模板。
                {
                    std::vector<std::string> mtp = C.typeSys->collectMethodTParams(*m);
                    std::set<std::string> recvGen(m->receiverTypeArgs.begin(),
                                                  m->receiverTypeArgs.end());
                    for (auto& g : mtp)
                        if (!recvGen.contains(g)) pm.templateParams.push_back(g);
                }
                C.types.pendingMethods_.push_back(std::move(pm));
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
        C.decls->genInterfaceDecl(header, *i);

    // FC4-7b（N-36）：类型前向引用的 C++ 前向声明（**按需发射，既有产物零漂移**）。
    //   Sema 两遍类型收集已允许「字段/别名/函数签名引用声明在其后的本模块 record」；
    //   C++ 侧 record struct 按声明序输出（第三遍 A），前向引用需先有 `struct Name;`。
    //   仅当引用目标确实是**声明在其后**的本模块堆 record 才发射；既有合法源码不存在这种
    //   前向引用 ⇒ fwdRecords 为空、不写任何字节（档 A 零漂移）。
    //   泛型 record 输出模板前向声明（参数列表取自 typeAliasTemplateParams_，与
    //   emitIfaceRecordForwardDecls 同口径）。别名/enum 不能只靠前向声明（using 别名与值
    //   语义 enum 壳需要完整定义）⇒ 被前向引用的后置别名/enum 整段提前发射（依赖优先），
    //   原 A 遍位置跳过（preEmittedTypeNames）。
    std::set<std::string> preEmittedTypeNames;
    {
        std::unordered_map<std::string, size_t> typeDeclOrder;
        std::unordered_map<std::string, const TypeDecl*> typeDeclByName;
        for (size_t i = 0; i < program.decls.size(); ++i) {
            auto* t = dynamic_cast<const TypeDecl*>(program.decls[i].get());
            if (!t) continue;
            typeDeclOrder.emplace(t->name, i);
            typeDeclByName.emplace(t->name, t);
        }
        auto collectRefs = [](const TypeExpr* te, std::set<std::string>& out, auto&& self) -> void {
            if (!te) return;
            if (auto* n = dynamic_cast<const NamedType*>(te)) {
                if (n->namespacePrefix.empty()) out.insert(n->name);
                for (auto& a : n->typeArgs)
                    if (a) self(a.get(), out, self);
                return;
            }
            if (auto* l = dynamic_cast<const ListType*>(te)) {
                self(l->elementType.get(), out, self);
                return;
            }
            if (auto* r = dynamic_cast<const RecordType*>(te)) {
                for (auto& f : r->fields)
                    if (f.type) self(f.type.get(), out, self);
                return;
            }
            if (auto* u = dynamic_cast<const UnionType*>(te)) {
                for (auto& v : u->types)
                    if (v) self(v.get(), out, self);
                return;
            }
            if (auto* fnT = dynamic_cast<const FunctionType*>(te)) {
                for (auto& p : fnT->paramTypes)
                    if (p) self(p.get(), out, self);
                if (fnT->returnType) self(fnT->returnType.get(), out, self);
                return;
            }
            if (auto* tp = dynamic_cast<const TupleTypeExpr*>(te)) {
                for (auto& e : tp->elementTypes)
                    if (e) self(e.get(), out, self);
                return;
            }
            if (auto* en = dynamic_cast<const EnumTypeExpr*>(te)) {
                for (auto& b : en->bindingTypes)
                    if (b) self(b.get(), out, self);
            }
        };
        std::set<std::string> fwdRecords;
        std::set<std::string> earlyTypeNames;   // 后置的别名/enum：整段提前发射
        for (size_t i = 0; i < program.decls.size(); ++i) {
            const Decl* d = program.decls[i].get();
            if (!d || isComptimeDecl(*d)) continue;
            std::set<std::string> refs;
            if (auto* t = dynamic_cast<const TypeDecl*>(d)) {
                if (t->type) collectRefs(t->type.get(), refs, collectRefs);
            } else if (auto* f = dynamic_cast<const FunDecl*>(d)) {
                for (auto& p : f->params)
                    if (p.type) collectRefs(p.type.get(), refs, collectRefs);
                if (f->returnType) collectRefs(f->returnType.get(), refs, collectRefs);
            }
            for (auto& name : refs) {
                auto it = typeDeclOrder.find(name);
                if (it == typeDeclOrder.end() || it->second <= i) continue;
                auto* target = typeDeclByName[name];
                if (!target || !target->type) continue;
                if (dynamic_cast<const RecordType*>(target->type.get())) {
                    auto rt = C.types.registeredTypes_.find(name);
                    if (rt != C.types.registeredTypes_.end() && rt->second)
                        fwdRecords.insert(name);
                } else {
                    // 别名 / enum 不能靠前向声明（using 别名与值语义 enum 壳都需要完整定义）
                    earlyTypeNames.insert(name);
                }
            }
        }
        if (!fwdRecords.empty()) {
            for (auto& name : fwdRecords) {
                auto tp = C.types.typeAliasTemplateParams_.find(name);
                if (tp != C.types.typeAliasTemplateParams_.end() && !tp->second.empty()) {
                    header << "template<";
                    for (size_t k = 0; k < tp->second.size(); ++k) {
                        if (k) header << ", ";
                        header << "typename " << tp->second[k];
                    }
                    header << ">\n";
                }
                header << "struct " << name << ";\n";
            }
            header << "\n";
        }
        // 提前发射被前向引用的别名/enum（依赖的非 record TypeDecl 一并提前，DFS 依赖优先）。
        std::set<std::string> emittedEarly;
        std::function<void(const TypeDecl*)> emitEarly = [&](const TypeDecl* t) {
            if (!t || !t->type || emittedEarly.contains(t->name)) return;
            emittedEarly.insert(t->name);   // 防环（循环别名本身非法，不重复发射）
            std::set<std::string> refs;
            collectRefs(t->type.get(), refs, collectRefs);
            for (auto& rn : refs) {
                auto it = typeDeclByName.find(rn);
                if (it == typeDeclByName.end() || !it->second || !it->second->type) continue;
                const TypeDecl* dep = it->second;
                if (dynamic_cast<const RecordType*>(dep->type.get())) continue;
                emitEarly(dep);
            }
            C.decls->genTypeDecl(header, impl, *t);
        };
        for (auto& d : program.decls) {
            auto* t = dynamic_cast<const TypeDecl*>(d.get());
            if (!t || isComptimeDecl(*d)) continue;
            if (!earlyTypeNames.contains(t->name)) continue;
            emitEarly(t);
        }
        preEmittedTypeNames = emittedEarly;
    }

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
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) C.decls->collectAdapterRefNeeded(*f);
        else if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) C.decls->collectAdapterRefNeeded(*m);
    }
    for (auto& d : program.decls) {
        if (!d) continue;
        if (C.diag.errorCount() > 10) break;  // 错误过多，停止生成
        // FC4-7b（N-36）：被前向引用的别名/enum 已在前向声明块提前发射，原位置跳过
        if (auto* t = dynamic_cast<const TypeDecl*>(d.get());
            t && preEmittedTypeNames.contains(t->name)) continue;
        C.decls->genDecl(header, impl, *d, unit, true);
    }

    // 接口适配器收尾（第三遍 A 之后）：为所有 record × 接口组合生成适配器——
    // 此时所有 record struct 已完整定义，适配器内联方法体可安全解引用 record 方法
    // 🔴 跨模块缺陷族 145（本批补的必要窄门）：`interfaceImplementations_` 现在**也含**
    //   各 import 的跨模块 impl（`collectImportedImpls`）——那些 record 的适配器由
    //   **它自己的模块**生成（impl 声明所在单元），本单元只做**查询**（str/比较/for-in
    //   的判定）绝不能重复生成：否则本模块 header 里出现 `struct lib::PtStringer`
    //   （本单元的 .h 没有 `namespace lib = …`，别名只在 .cpp 里）⇒ g++ 直接崩。
    //   判据 =`C.types.registeredTypes_` 只登记**本模块**声明的类型（第一遍 registerTypeName）。
    // feature-24 批 6（D2）：旧 `interfaceImplementations_` / `recordMethodIface_` 已删 ——
    //   按需从 summary 派生（与旧表同键拼写、同 map 遍历序）。
    const auto implEntries = C.env->implEntries();
    for (auto* i : C.types.allIfaces_) {
        for (const auto& ie : implEntries) {
            if (ie.ifaceSpelling != i->name) continue;
            const std::string& rec = ie.recordKey;
            // feature-24 批 5（A5）：适配器归属统一由 `C.env->adapterRef`（adapterOwner =
            //   impl 声明所在模块）判定；解析失败时回退旧判据（只影响无法解析的键）。
            const auto aref = C.env->adapterRef(rec, i->name, "", false);
            const bool ownedHere = aref.resolved
                ? aref.ownedHere
                : (C.types.registeredTypes_.contains(rec) || C.env->localRecordHasImpl(rec));
            if (!ownedHere) continue;
            // bug-215 ①：去重键 = {record, 接口身份}（不再用 record + 裸接口名——同裸名
            //   不同模块的接口会被错误去重，第二个适配器永不生成）。
            const std::string key = C.env->adapterCacheKey(rec, i->name);
            if (C.types.ifaceAdapterCache_.contains(key)) continue;
            C.types.ifaceAdapterCache_.insert(key);
            C.decls->genIfaceAdapter(header, rec, *i);
        }
    }

    // bug-170（2026-12-13，外审 BUG-P）：本地 record impl **导入接口**。
    //   上面那圈只看 `C.types.allIfaces_`（本模块 AST 接口 + 内置接口），导入接口不在其中
    //   ⇒ `genIfaceAdapter` 永不调用 ⇒ `CircShape` 未定义，而调用点照样发射
    //   `gcConstruct<CircShape>`。这里补一圈，数据源 = `C.mod.imports_` 的
    //   `exports->types` 里的 `InterfaceSemType` 条目（与 bug-168 的 `importedEnumNs`、
    //   bug-147 的接口导入同一张表）。
    //   ⚠️ 归属判据**不变**：只处理**本模块声明的 record**（`C.types.registeredTypes_`）——
    //      导入 record 的适配器由它自己的模块生成；否则本单元 header 会写出
    //      `struct lib::PtShape`（而 `.h` 里没有 `namespace lib = …`）⇒ g++ 直接崩。
    //   ⚠️ 重复生成由 `C.types.ifaceAdapterCache_` 挡住：本地同名接口在上面那圈已占键。
    for (const auto& ie : implEntries) {
        const std::string& rec = ie.recordKey;
        const std::string& ifaceName = ie.ifaceSpelling;
        // feature-24 批 5（A5）：归属 = impl 声明所在模块（adapterOwner）。这里补的是
        //   「导入接口」适配器：本地 record + 导入接口（bug-170）与 **导入 record +
        //   本地 impl + 导入接口**（A5 缺口）都由本模块生成；导入 record 的跨模块 impl
        //   仍归它自己的模块。解析失败时回退旧判据。
        const auto aref = C.env->adapterRef(rec, ifaceName, "", false);
        const bool ownedHere = aref.resolved
            ? aref.ownedHere
            : (C.types.registeredTypes_.contains(rec) || C.env->localRecordHasImpl(rec));
        if (!ownedHere) continue;
        // bug-209（批 G）：别名 import 的接口在本表里是源码限定名 `lib.Shape`
        //   （Parser 保留点号链），而 summary 的键是裸名 `Shape`。
        //   拆出模块段与裸名再查表；非别名（无点）逐字回到原形态。
        std::string ifaceMod, ifaceBare = ifaceName;
        if (const auto dot = ifaceName.rfind('.'); dot != std::string::npos) {
            ifaceMod = ifaceName.substr(0, dot);
            ifaceBare = ifaceName.substr(dot + 1);
        }
        // bug-215 ①：去重键与上面的本地接口循环同源（含接口身份）——本地同名接口 + 导入
        //   同名接口、以及两个不同模块的同名接口都互不吞掉；同一接口的别名重复只生成一次。
        const std::string adapterKey = C.env->adapterCacheKey(rec, ifaceName);
        if (C.types.ifaceAdapterCache_.contains(adapterKey)) continue;
        for (const auto& imp : C.mod.imports_) {
            if (imp.isBuiltin) continue;
            // 非限定拼写（无点）只匹配非别名导入（别名 import 的接口源码拼写必带别名前缀）
            if (ifaceMod.empty() && !imp.alias.empty()) continue;
            if (!ifaceMod.empty() && imp.alias != ifaceMod) continue;
            // feature-24 批 4：从导入 summary 合成 InterfaceSemType（替代旧
            //   `exports->types` 的 InterfaceSemType 条目；方法事实走 summary.methodsOf）。
            const meta::ModuleSummary* dm = C.env->summaryOfPath(imp.path);
            if (!dm) continue;
            const meta::TypeFact* tf = C.env->exportedTypeFromPath(imp.path, ifaceBare);
            if (!tf) continue;
            const bool ifaceFact = tf->kind == meta::TypeFact::Kind::Interface
                || (tf->type
                    && dynamic_cast<const InterfaceSemType*>(tf->type.get()) != nullptr);
            if (!ifaceFact) continue;
            C.types.ifaceAdapterCache_.insert(adapterKey);
            // 别名形态：SemType name = `lib.Shape`（与 Sema qualifyRecordTypes 同形，
            //   mapSemType 产 `lib::Shape`）；非别名形态 = 裸名。
            const std::string viewName = ifaceMod.empty() ? ifaceBare : ifaceName;
            auto ifaceSem = ifaceSemTypeFromSummary(*dm, ifaceBare, viewName);
            C.decls->genIfaceAdapterFromSemType(header, rec, *ifaceSem, tf->typeParams);
            break;
        }
    }

    // FC4-5（N-06）：跨模块 impl 的 AdapterRef trait 特化——where 界接口在本 TU 需要
    //   trait（adapterRefNeededIfaces_），但 impl 适配器生成在依赖模块（ownedHere=false）
    //   ⇒ 本 TU 只发 trait 特化（primary + 特化），转发到依赖模块 header 里的适配器
    //   `methodImpl`（例：main `where { T impl w.Named<int> }` + lib 的 record impl）。
    for (const auto& [ifaceKey, ifaceBareName] : C.types.adapterRefNeededIfaces_) {
        (void)ifaceBareName;
        for (const auto& ie : implEntries) {
            const std::string& recKey = ie.recordKey;
            // 导入接口拼写可能来自依赖模块自身视角（裸名）；按 recordKey 的别名前缀补全。
            std::string ifaceSpelling = ie.ifaceSpelling;
            std::string ident = C.env->ifaceIdentityKey(ifaceSpelling);
            if (ident != ifaceKey) {
                const auto pos = recKey.rfind("::");
                if (pos != std::string::npos) {
                    const std::string alt = recKey.substr(0, pos) + "." + ie.ifaceSpelling;
                    if (C.env->ifaceIdentityKey(alt) == ifaceKey) {
                        ifaceSpelling = alt;
                        ident = ifaceKey;
                    }
                }
            }
            if (ident != ifaceKey) continue;
            const auto aref = C.env->adapterRef(recKey, ifaceSpelling, "", false);
            if (!aref.hasOwner || aref.ownedHere || aref.cppName.empty()) continue;
            // record C++ 全名（import 命名空间前缀）；别名前缀经 recordNsOf 翻成真实 nsName。
            std::string bareRec = recKey;
            if (const auto pos = bareRec.rfind("::"); pos != std::string::npos)
                bareRec = bareRec.substr(pos + 2);
            const std::string recNs = C.env->recordNsOf(recKey);
            const std::string recCpp = recNs.empty()
                ? C.env->recordClassName(meta::AuraNames::safeName(bareRec))
                : (recNs + "::" + meta::AuraNames::safeName(bareRec));
            const std::vector<std::string> methods = C.env->adapterImplMethodsOf(ifaceSpelling);
            if (methods.empty()) continue;
            C.decls->emitIfaceAdapterRefTrait(header, ifaceSpelling, recCpp, aref.cppName, methods);
        }
    }

    // 第三遍 B：再生成所有定义
    if (C.diag.errorCount() <= 10) {
        for (auto& d : program.decls) {
            if (!d) continue;
            if (C.diag.errorCount() > 10) break;
            C.decls->genDecl(header, impl, *d, unit, false);
        }
    }

    // ============================================================
    // feature-18 P3 §3.5(d)：`materialize` thunk 生成
    //  ⚠️ 必须在 impl 段的 namespace 块内（B13：`:193` 开 → 下方 `}` 闭），且落在其引用的
    //     record/fun 的**声明之后**（V3 位置试验：位置 P1 rc=1；本 splice 点在 B 遍定义之后 ⇒ P2/P3 形态）。
    //  ⚠️ 严格按 V3 实测的三行模板 + §9-V3-a 的 save/restore 权威清单。
    // ============================================================
    if (C.mod.metaCollector_) {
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
        for (const MetaSymbolRec& rec : C.mod.metaCollector_->symbols()) {   // 🔴 O6：引用（非指针）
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
            if (md && C.types.enumTypes_.contains(md->receiverType)) continue;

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
                if (C.exprs->isPureValueUnionType(rtSem) && !C.exprs->isErasedInlineU(rtSem)) continue;
            }

            // ---- ① save（§9-V3-a 权威清单）----
            //  · feature-15 S2-3：原 save/restore 的「闭包基类」信号（cppBase / cppBaseIsCoro）
            //    已随信号族成员一并删除。**历史理由（保留）**：该信号的写点（`ExprClosureArgs.cpp`
            //    的值包装）**无条件覆写、从不还原**，而消费点 `StmtLet.cpp:698` 缺
            //    `initIsNewClosure` 守卫 ⇒ 曾污染后续 `let f = <fun 值>` 的类型推导，
            //    故当年必须在此 save/restore 抑制副作用外溢。
            //    S2-3 起消费端只读 `ClosureProps`（初值表达式局部量），不再有跨调用的成员外溢。
            //  · ⚠️⚠️ **绝不能** restore：`C.fn.erasedCounter_`（V3 实测**非幂等**：两次调用产物文本不同）
            //    —— restore 会让同一 thunk 体内两次调用产出**同名函数局部类 ⇒ 重定义**。必须保持单调。

            // ⚠️ 实测差异（见回报 §6）：change.md §3.5(d) 的代码块写 `cpp <<` —— 但**本函数
            //   （`generate()`）里 impl 流叫 `impl`**（`std::ostringstream header, impl;`），
            //   `cpp` 是 `genDecl`/各 gen* 的形参名 ⇒ 照抄**编不过**。此处一律写 `impl`。
            impl << MetaEmit::thunkSignature(unit.nsName, rec.thunkName)   // 🔴 O17 唯一拼法；O40-(b) 只出签名行
                 << " {\n";                                                // splice 点已在 namespace 块内
            // 🔴 O41-(g)：**以产物为准**登记 —— 签名行已写出 ⇒ 本符号的 thunk 真实存在
            //   （后面所有 `continue` 都在此点之前 ⇒ 集合与产物一一对应）。
            emittedThunkNames.insert(rec.thunkName);
            C.out.indentLevel_++;
            std::string prod;   // ② 生成器产物（IIFE）
            if (md) {
                // ① 接收者绑定（仅方法形态；契约 §0.4-③：非空 ⇒ 接收者在 recvOrNull[0]）
                const std::string recvCpp = C.typeSys->mapNamedType(md->receiverType);
                impl << C.indentStr() << recvCpp << " __mat_recv = static_cast<" << recvCpp
                     << ">(static_cast<aura_rt::GcObject*>(recv->v.p));\n";
                ErasedWrapSpec sp;
                sp.kind        = 3;                  // 方法值 → cap_recv 槽派生
                sp.sig         = sig.get();
                sp.expr        = "__mat_recv";
                sp.recvCppType = recvCpp;
                sp.member      = md->name;
                prod = C.exprs->genCallableObjValueWrap(sp);  // ExprClosureArgs.cpp:281
            } else {
                Identifier id;                        // 合成「函数名引用」节点（genFnRefCallableObjValue 的入参形态）
                id.name = fd->name;
                id.inferredType = sig.get();
                prod = C.exprs->genFnRefCallableObjValue(id, metaCtx);  // ExprClosureArgs.cpp:493
            }
            if (!prod.empty()) {
                impl << C.indentStr() << "auto* __o = " << prod << ";\n";
                // ③ ⚠️ **必需**：产物是 `CallableObj<sig>*`，**不是** `CallableErased*`（V3-②，
                //    裸 `return` ⇒ `cannot convert`）⇒ 必须再经 `genErasedWrap(kind=0)` 复合。
                ErasedWrapSpec sp0;
                sp0.kind = 0;
                sp0.sig  = sig.get();
                sp0.expr = "__o";
                impl << C.indentStr() << "return " << C.exprs->genErasedWrap(sp0) << ";\n";
            } else {
                // 生成器判该符号不可静态物化（签名含未绑定泛型等）⇒ 保底返回空指针（不产出坏 C++）。
                impl << C.indentStr() << "(void)recv;\n";
                impl << C.indentStr() << "return nullptr;\n";
            }
            C.out.indentLevel_--;
            impl << "}\n";

            // ---- ② restore（**不含** `C.fn.erasedCounter_` —— 见上方禁令）----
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
        C.mod.metaCollector_->pruneUnmaterialized(emittedThunkNames);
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
                C.decls->genMainEntry(footerStream, *f, nsName);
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
            C.flushClosureHeader(tmp);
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
    if (C.mod.metaCollector_) {
        // ⚠️ 时机必须在 B 遍之后（`C.types.registeredTypes_` 会被 A/B 两遍填充）；此处即 generate() 末尾。
        // 🔴 **批 2 实测（见回报 §6）**：`C.types.registeredTypes_` **混装了函数名**——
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
        // 🔴 O27：`C.types.registeredTypes_` 实为 `std::unordered_map<std::string,bool>`（CodeGen.h:845）⇒
        //   必须结构化绑定遍历（原写 `for (const auto* t : C.types.registeredTypes_)` **编不过**）。
        for (const auto& [name, isHeap] : C.types.registeredTypes_) {
            if (fnNames.contains(name)) continue;   // 函数名不是类型（见上方注释）
            MetaTypeRec trec;
            trec.name = name;
            // 历史说明（保留可读性）：`kTypeRecord` / `kTypeHeap` 在本仓**不存在**（§3.1 的枚举是
            //   `TypeKindBits::Record = 1u << 0` 这类位值，且**没有 "Heap" 位**）⇒ 不得照抄。
            //   本循环的 kind 取值 =「enum 身份 ? Enum 位 : Record 位」（见下方分支）。
            //   `C.types.registeredTypes_` 的 value 语义 ≈「是否堆类型」（`DeclFun.cpp:35`/`:143-144` 消费），
            //   但 `meta::TypeKindBits` **无 Heap 位** ⇒ 本阶段无处落（不臆造位），故下方显式丢弃。
            (void)isHeap;   // isHeap 仍不参与 kind 判定：本循环只回填「用户声明类型」
            // enum 身份判据容器 = C.types.enumTypes_（第一遍 :257-260 装填；缺失由 Step 0 gate
            //   :323-332 与 DeclFun::genMethodDecl 的硬失败兜底，见 v1 change.md:2311）。
            //   ⚠️ 不得用 isHeap 判：它在上一行被显式丢弃，且 enum 与 record 的 isHeap 语义不同源。
            trec.kind = C.types.enumTypes_.contains(name) ? (1u << 9)    // TypeKindBits::Enum（meta.h:33）
                                              : (1u << 0);   // TypeKindBits::Record
            trec.nsName = C.mod.nsName_;
            trec.descSymbol = "";      // 🔴 O11：基础投影阶段 desc 恒为空串（不解析 `_desc` 列）
            // feature-21 P8（B1/D11）：Aura 限定名 = 文件 stem + "." + 类型名（与编译期
            //   Evaluator.cpp:56-58 的 moduleNameOf 同口径：stem，不是 moduleName，不是别名）。
            trec.auraQualifiedName = std::filesystem::path(C.mod.sourceFile_).stem().string() + "." + name;
            // feature-21 P8（D10）：泛型**声明**级 fields/methods/typeParams 全 0（布局随实参变化）。
            trec.isGeneric = C.types.typeAliasTemplateParams_.contains(name);
            if (!trec.isGeneric) {
                auto fit = C.types.recordFieldsOf_.find(name);
                if (fit != C.types.recordFieldsOf_.end()) trec.fields = fit->second;
            }
            // ⚠️ 范围说明：`kTypeTable` 本阶段只含**用户声明类型**（内建/容器类型不收集 ——
            //   它们的 desc 是手写的，见 §1.1-B3）。
            C.mod.metaCollector_->collectType(std::move(trec));

            // ============================================================
            // feature-21 P8（D6，change.md 阶段 3 第 3.4 步）：enum 变体收集（形态 1/2）
            //
            // 收集条件（F34/P1-新3）：**只遍历 `C.types.registeredTypes_`** ⇒ 导入 enum **不在**其中
            //   （F34）⇒ 本模块不产导入 enum 的行（行由声明模块产，F33 探针实证 / D6）。
            // 形态 1：tag = intValue，无 payload（valueKind = 0）。
            // 形态 2：tag = 变体下标；关联值按 design §5.1 五行表分派（fillVariantPayload）。
            // ============================================================
            if (auto et = C.types.enumTypes_.find(name); et != C.types.enumTypes_.end()) {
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
                        C.decls->fillVariantPayload(vr, v, static_cast<uint32_t>(i));
                    }
                    // 3.5 的 `_valgetter_<V>` 定义落在本模块命名空间内（多文件 ⇒ 非空）。
                    vr.getterNs = C.mod.nsName_;
                    C.mod.metaCollector_->collectEnumVariant(std::move(vr));
                }
            }
        }
    }

    // ============================================================
    // feature-21 P8（2.9）：容器/组合/泛型实例的 TypeInfo 行（kContainerTypeTable 的生产者）
    // ⚠️ 顺序（§2.9）：类型收集（上方 C.types.registeredTypes_）→ collectContainerTypes_() →
    //   collectAnnotations → finalize()（容器行必须参与 finalize 的下标分配）。
    //   本函数只在本模块的 CodeGenerator 内跑 ⇒ 仍是无锁的线程私有收集。
    // ============================================================
    C.exprs->collectContainerTypes_();

    // ============================================================
    // 🔵 feature-21 Phase 5（P5-6，change.md §8.3 / M14）：注解配对
    //
    // ⚠️ **M14 时序写死**：A 遍符号收集（`:859-` 的 `collectSymbol`）+ 类型收集（上方
    //    `C.types.registeredTypes_` 循环）**之后**、`finalize()` **之前** —— 单文件 `finalize()` 在下方
    //    Inline 块内（`single.finalize()`），多文件在 `main.cpp` 主线程的汇总段。
    //    此刻 `MetaSymbolRec::index` / `MetaTypeRec::index` **仍未分配**（`collectAnnotations`
    //    只追加 `annotations`）；`renderTables` 之后才读 `index` 渲染 `kAnnotTable`。
    // ⚠️ 顺序错（放到 `finalize()` 之后）**不会崩**，但 `kAnnotTable` 的 index 会与
    //    `kSymbolTable` / `kTypeTable` 错位（静默错条目）。
    // ⚠️ 线程：per-module collector 是本模块线程私有 ⇒ 仍无锁（多文件并行安全）。
    // ============================================================
    if (C.mod.metaCollector_)
        C.mod.metaCollector_->collectAnnotations(C.mod.metaCollector_->moduleKey(), config.annotations);

    // §3.5(e)：Inline 模式且注入了 collector ⇒ 生产 metaImpl（复用 MetaMerger 的**单模块形态**，
    //   这样 emitTablesInline 只需一套签名 —— O1 的类设计天然支持）。
    if (C.mod.metaMode_ == CodeGenConfig::MetaMode::Inline && C.mod.metaCollector_) {
        MetaMerger single;
        single.addModule(*C.mod.metaCollector_);
        single.finalize(C.mod.xmod_);   // feature-24 批 7（D5）：typeId 取统一 context（与 CT Type.id() 同源）
        // 🔵 P5-6（M13）：`C.mod.reflectUsed_` 下传（本模块的 gate；多文件走 main.cpp 的 emitMetaImpl）
        unit.metaImpl = MetaEmit::emitTablesInline(single, C.mod.reflectUsed_);   // 表定义段（自含 include + thunk 前置声明）
    }
    // External 模式：metaImpl 留空（表由 aura.meta.cpp 承载，见 §3.6b）

    unit.header = header.str();
    unit.impl   = impl.str();
    return unit;
}

} // namespace Aura

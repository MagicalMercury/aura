#pragma once
// ============================================================
// CodeGen.h — feature-24 批 10-B（P5-2，plan §6.2/§6.4）：CodeGenerator 薄门面
//
// 公开 API + `struct Impl` 前向 + `std::unique_ptr<Impl> impl_`；私有状态全部迁入
// `CodeGenerator::Impl`（CgImpl.h）：`CgContext C` + `CgModuleEnv env` + 5 子系统实例
// （CgTypeSystem / CgNameScopes / CgDeclEmitter / CgStmtEmitter / CgExprEmitter）。
//   · ctor/dtor/move/assign 与公开 API 定义在 CgImpl.cpp（`Impl` 完整类型可见处）；
//   · `generate()` 管线编排实现见 CgPipeline.cpp；
//   · `xmod_` 在 `CgState.h` 的 `CgModuleState`（C.mod.xmod_）；子系统/守卫均持 `CgContext&`。
// ============================================================
#include "CgTypes.h"       // CompileUnit / GenerateOptions / CodeGenConfig / CodeGenImport / MetadataSink 等纯数据类型（含 MetaCollect.h）
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Aura {

class DiagnosticEngine;
struct BlockStmt;
struct Program;

class CodeGenerator {
public:
    explicit CodeGenerator(DiagnosticEngine& diag);
    ~CodeGenerator();
    CodeGenerator(CodeGenerator&& o) noexcept;
    CodeGenerator& operator=(CodeGenerator&& o) noexcept;
    CodeGenerator(const CodeGenerator&) = delete;
    CodeGenerator& operator=(const CodeGenerator&) = delete;

    // -- 主入口（feature-24 批 6：GenerateOptions 成为唯一签名；旧 9 参重载已删除）--
    //   · `opts.xmod` 提供 `CrossModuleContext`（CodeGen 从 ModuleSummary/ModuleView 取数）；
    //   · `opts.metaCollector` 走 `MetadataSink`（`NullMetadata` = 不收集元数据，合法模式；
    //     裸 `nullptr` 不编译；门控契约见 CgTypes.h）。
    [[nodiscard]] CompileUnit generate(const Program& program, const GenerateOptions& opts);

    // -- 协程判定入口 --
    // feature-24 批 6：旧 `decideCoro(FunDecl/MethodDecl/BlockStmt)` 与 `CoroDecision` 已删除；
    //   具名函数/方法协程事实来自 ModuleSummary（`C.env->isCoroutineFn/Method`）。
    // bug-78：闭包体挂起点扫描入口——复用 CoroScanner（io.async / channel send|receive /
    // 协程函数与协程闭包调用 / 嵌套闭包穿透），替代原 IoDetector 的「仅 io.xxx 语句」
    // 启发式，消除「调用其它协程闭包」「纯挂起表达式（无 io.xxx）」两类漏判。
    [[nodiscard]] bool closureBodyIsCoro(const BlockStmt& body) const;

    // -- 错误 --
    const std::vector<std::string>& errors() const;

    // feature-18 P2：把 ExprGen.cpp 原 file-static 的转义函数提升为成员（先例：isHeapSemType）。
    // 用途：`C.mod.sourceFile_` 是真实文件路径（Windows 含 `\`），必须转义后才能拼进生成的 C++
    //       字符串字面量，否则 GCC unknown escape sequence 丢弃反斜杠 ⇒ Error.file 失真。
    // 🔴 feature-18 P3（O40-(a) 裁定，2026-10-01）：本声明由 `private:` 段（本文件原 `:428`）
    //   **移入 `public:` 段** —— 依据：`MetaEmit` 的 4 个自由函数**无 friend 关系**、也不是
    //   成员，原本**够不着**它；而 `kSymbolTable[].file` 的渲染必须与 `C.mod.sourceFile_` 用**同一份**
    //   转义规则（E1 的血泪教训：转义规则只能有一份）。**只移动声明（含注释），签名与函数体不动。**
    // feature-24 批 10-B：定义迁入 CgImpl.cpp（转发到 `meta::AuraNames::escapeStringLiteral`）。
    static std::string escapeStringLiteral(const std::string& s);

    // feature-21 P8（B1）：标识符转义（safeName）必须与 record 字段/方法声明**同源**——
    //   `kFieldTable` 的 `offsetof(<record>, <member>)` 成员名由 `MetaEmit` 拼出，
    //   必须与 `DeclGen.cpp:97` 的 `safeName(f.name)` 逐字一致（禁止手写拼名）。
    //   ⚠️ 实测修正（change.md 1.9 注称「public 段声明」：实际原在 `private:` 段，MetaEmit 够不着）
    //   ⇒ **只移动声明到 public**（签名与函数体不动；先例 escapeStringLiteral，见上）。
    // feature-24 批 10-B：定义迁入 CgImpl.cpp（转发到 `meta::AuraNames::safeName`）。
    static std::string safeName(const std::string& name);

    // feature-18 P3 §3.9：throwSite 的**模块序号**（多文件 = `orderedModules` 下标；单文件 = 0）。
    // ⚠️ 实测差异（见回报 §6）：change.md §3.9 要求 `moduleIdx` 在 `genThrowStmt` 内可用，并说
    //   「作为 `generate()` 的入参（或随 collector 的构造参数组一起传入）」 —— 但 §3.4(d) 把
    //   `generate()` 签名锁死为「末尾只追加 `MetaCollector*`」、§3.4(c) 又声明 `moduleIdx_`
    //   成员**已删**，且简报 T4 把 collector 的构造锁死为**两参** ⇒ **该值没有任何载体**。
    //   本批取**最小侵入**：新增一个显式 setter（既有签名/collector 构造均不变）。
    // feature-24 批 10-B：定义迁入 CgImpl.cpp（写 `C.fn.throwSiteModuleIdx_`）。
    void setThrowSiteModuleIdx(uint32_t idx);

    // feature-24 批 10-A（P5-2）：子系统（CgStmtEmitter::genThrowStmt）需要该常量；
    //   原为 private，现移入 public（仅访问权限变化，值/语义不变；10-B 起门面仅剩公开 API）。
    static constexpr uint32_t kSlotsPerModule = 256;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Aura

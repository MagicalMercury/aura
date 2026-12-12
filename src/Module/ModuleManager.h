#pragma once
// ============================================================
// ModuleManager — Aura 多文件模块管理器
//
// plan7 & plan8:
//   依赖扫描 → 循环检测 → 拓扑分层 → 按层编译
//
// 每个 .aura 文件为一个模块，解析后 AST 常驻内存。
// 内置模块（import path）不加载源文件，仅记录。
// ============================================================

#include "../AST/Stmt.h"
#include "../Diag/DiagnosticEngine.h"
#include "../Sema/ImplRec.h"   // feature-21 P8（P1-8）：ModuleExports::impls 的载体
#include "../Sema/SemType.h"
#include "../Sema/Symbol.h"

#include <memory>
#include <filesystem>   // bug-109：fsPath / pathString 桥（非 ASCII 路径）
#include <string>
#include <unordered_map>
#include <vector>

namespace Aura {

// ============================================================
// FuncExport — 一个导出函数的签名
// ============================================================
struct FuncExport {
    std::vector<SymParam> params;
    std::unique_ptr<SemType> returnType;
    bool throws = false;
    const struct WhereClause* where = nullptr;   // feature-21 Phase 7：跨模块函数的泛型约束
};

// ============================================================
// ModuleExports — 一个模块的导出表
// ============================================================
struct ModuleExports {
    std::string nsName;                                            // C++ 命名空间
    std::unordered_map<std::string, std::unique_ptr<SemType>> types; // 类型名 → SemType
    std::unordered_map<std::string, FuncExport> funcs;             // 函数名 → 签名
    std::unordered_map<std::string, FuncExport> ctors;             // 构造函数名 → 签名
    // record 方法导出：record canonicalName（本地未限定）→ 方法签名。
    // 供导入模块合入方法表（importedMethods_），否则跨模块 record 方法调用在
    // Sema 查不到方法 → 被 bug-01 的 E013 误伤（跨模块已注册方法调用必须放行）。
    std::unordered_map<std::string, std::vector<InterfaceSemType::MethodSig>> methods;
    // ---- feature-21 P8（P1-8）：跨模块泛型 type 的 where + 显式 impl ----
    // `typeWhere`：类型名 → 泛型约束（指针指向依赖模块 AST，编译期常驻；只读安全）。
    std::unordered_map<std::string, const WhereClause*> typeWhere;
    // `typeParams`：类型名 → 泛型形参表（跨模块 `Grid<Q>` 的 applyTypeArgs/where 检查
    // 依赖它；缺此字段时导入侧 Symbol::typeParams 为空 ⇒ 实参不替换、where 静默跳过）。
    std::unordered_map<std::string, std::vector<std::string>> typeParams;
    // `impls`：recordKey → 显式 impl（ImplRec 只存 AST 指针）。
    std::unordered_map<std::string, std::vector<ImplRec>> impls;
    // ---- bug-159（2026-12-12）：函数名 → [(形参下标, 接口名)] ----
    // 调用点据此把 **record 实参**装箱成该接口的视图（`<ns>::<Rec><Iface>::view(...)`）。
    // 口径与 CodeGen 的本地填充 `DeclFun.cpp` 的 `fnInterfaceParams_` 逐字同构：
    // 形参声明类型是接口（用户接口 ∪ `interfaces.aurai` 内置接口）时登记。
    // ⚠️ **纯新增字段**：既有字段语义与填充点一律不动（同模块填充仍在 DeclFun，
    //    本字段只补「跨模块函数从来进不了那张表」的缺口）。
    std::unordered_map<std::string, std::vector<std::pair<size_t, std::string>>> funcIfaceParams;
    // ---- bug-160（2026-12-12）：**方法**侧的同款表 ----
    // 键 = `<Rec canonicalName>.<methodName>`（导出侧 record 名不含模块前缀，导入侧按别名归一）。
    // 口径与 CodeGen 本地填充 `DeclFun.cpp` 的 `regIface(methodInterfaceParams_,
    // decl.receiverType + "." + decl.name)` 逐字同构（形参类型是用户接口 ∪ 内置接口）。
    // ⚠️ 纯新增字段；`funcIfaceParams` 与它互不替代（函数 / 方法两条调用链）。
    std::unordered_map<std::string, std::vector<std::pair<size_t, std::string>>> methodIfaceParams;
};

// ============================================================
// ImportInfo — 一条 import 语句的解析结果
// ============================================================
struct ImportInfo {
    std::string path;        // 导入路径
    std::string alias;       // as 别名（空 = 无别名）
    bool        isBuiltin;   // 内置模块 / 外部包
};

// ============================================================
// feature-13 C2（2026-09-17）：声明级扫描产物（DeclUnit）
//
// 由 ModuleManager::scanDeclarations() 从单个 .aura 文件的【声明级扫描】产出：
// 只含符号骨架（类型/接口/函数签名 + import 图 + hasMain），不含任何函数体。
//
// 定位：C2 只提供能力，不接入主流程（接入是 C4）。C3 的汇总段将把若干
// DeclUnit 合并为 GlobalSymbolTable；本结构即「每单元的收集形态」。
//
// ⚠️ deps 语义与 parseModule 一致（ModuleManager.cpp）：内置模块【只进 imports、
//     不进 deps】；deps 只装解析后的用户模块绝对路径。
// ============================================================

// 一个类型/接口声明的骨架
struct DeclSkeleton {
    std::string name;                      // 类型/接口名
    std::vector<std::string> typeParams;   // 泛型形参名（如 "T", "U"）
    bool isInterface = false;              // true = interface 声明
    bool isPublic = false;
    bool hasBody = false;                  // type X = ... 是否有右侧类型表达式
};

// 一个函数/方法声明的骨架
struct FuncSkeleton {
    std::string name;                      // 函数名（含 .aurai 的 "path.new" 形态）
    std::vector<std::string> paramTypes;   // 参数类型串（尽力而为：取不到类型时为空串）
    std::string returnType;                // 返回类型串（尽力而为；无返回类型 = 空串）
    bool throws = false;
    bool isPublic = false;
    bool hasBody = false;                  // 是否有实体 body（.aurai 的桥接标记 -> false）
    bool hasCppImpl = false;               // 桥接标记（三连点）
    std::string receiverType;              // 方法：接收者类型名（普通函数 = 空串）
};

// 一个编译单元的声明骨架（= scanDeclarations 的返回值）
struct DeclUnit {
    std::string sourcePath;                // .aura 源文件绝对路径
    std::string moduleName;                // module 声明优先 / 文件 stem 兜底（C0 逻辑）
    bool hasExplicitModule = false;        // 是否有显式 module 声明
    std::vector<ImportInfo> imports;       // 复用既有 ImportInfo（与 parseModule 同语义）
    std::vector<std::string> deps;         // 解析后的绝对路径（仅用户模块；内置不进）
    bool hasMain = false;                  // 是否定义 fun main(io: Io)
    std::vector<DeclSkeleton> types;
    std::vector<FuncSkeleton> funcs;
};
// ============================================================
// ModuleInfo — 一个模块的元信息
// ============================================================
struct ModuleInfo {
    std::string sourcePath;              // .aura 源文件绝对路径
    std::string moduleName;              // 模块名（去扩展名，用于命名空间生成）
    std::string nsName;                  // C++ 命名空间（如 aura_mod_utils_math）
    std::string cppPath;                 // 生成 .gen.cpp 的路径
    std::string hdrPath;                 // 生成 .h 的路径（多文件模式）
    int         layer = -1;              // 拓扑层号
    bool        isBuiltin = false;       // 内置模块（不编译，仅 #include）
    bool         hasMain = false;         // 是否定义了 fun main(io: Io) 函数
    // feature-13 C0（2026-09-17）：本模块是否带显式 `module <name>` 声明。
    // 判定用：显式 → nsName 统一无哈希（同 module 多文件共享 namespace）；
    //         隐式 → stem 派生 + 目录哈希防撞（见 pathToNs / C3 冲突检测）。
    bool         hasExplicitModule = false;

    // 依赖：本模块 import 的用户模块 sourcePath 列表
    std::vector<std::string> deps;

    // import 信息列表（用于生成 #include 和命名空间别名）
    std::vector<ImportInfo> imports;

    // AST 常驻内存（§4.1 一次解析，编译阶段直接使用）
    std::unique_ptr<Program> ast;

    // 本模块的导出表（SemAnalyzer 分析后填充）
    ModuleExports exports;
};

// ============================================================
// feature-13 汇总段：GlobalSymbolTable（v1 收敛形态，D-C1）
//
// 若干 DeclUnit 经 scanAll 合并为一张全局表。v1 只承载
// 「依赖图 / 入口验证 / module 冲突」——环检测 / 拓扑分层 /
// 入口验证 / 冲突判定全部直接读 units（每单元的 deps/hasMain/
// moduleName 已由 C2 扫描对齐）。
//
// ⚠️ depGraph / symbols（完整 SymbolEntry 索引）按 D-C1 不建：
//   「符号表取代 exports」+ 完整符号索引留 v2 / feature-10。
// ============================================================
struct GlobalSymbolTable {
    std::unordered_map<std::string, DeclUnit> units;   // sourcePath → DeclUnit
};

// ============================================================
// ModuleManager — 模块管理器
// ============================================================
class ModuleManager {
public:
    ModuleManager(DiagnosticEngine& diag);

    // 从入口文件开始，递归加载所有依赖模块
    bool loadAll(const std::string& entryPath);

    // feature-13 C2（2026-09-17）：声明级扫描单个 .aura 文件 -> DeclUnit。
    // 与 parseModule 的关键差异：
    //   - 用 Parser::parseDeclarationsOnly()（跳过所有函数体，不建 body 节点）
    //   - 不把 AST 常驻（本方法只产出骨架；A2 决策：扫描只出符号，AST 丢弃）
    //   - 不触发 loadAuraiFile（内置 .aurai 的按需加载是 parseModule 的职责）
    // 不接入主流程（接入是 C4）；不修改 parseModule 行为（C2 零回归前提）。
    DeclUnit scanDeclarations(const std::string& sourcePath) const;

    // feature-13 C3（2026-09-17）：声明级【递归发现】全部依赖 -> 汇总表 scanUnits_。
    // 与 loadAll 的关系：loadAll = 完整解析 + 依赖发现（现状主流程）；
    // scanAll = 只用声明级扫描完成依赖发现（f13 真增量：不需要完整解析即可
    // 得到依赖图 / 入口 / module 冲突）。scanAll 不触发 loadAuraiFile、
    // 不填充 modules_（modules_ 的填充是 C4 的第二段 loadAllScanned 职责）。
    bool scanAll(const std::string& entryPath);
    const GlobalSymbolTable& globalTable() const { return scanUnits_; }

    // feature-18 P3（批 2）：🔴 `sanitizeId` 由 `private:` 段**移入 `public:` 段** ——
    //   依据：`main.cpp` 构造 `MetaCollector` 需 `Aura::ModuleManager::sanitizeId(stem)` 生成
    //   thunk 的 `nsStem`（change.md §3.6a/§3.6b 的写法），而原声明位于 `private:`（本文件 `:215` 起）
    //   ⇒ 外部**够不着**。这与 O40-(a)（`escapeStringLiteral`）**同族**：**「名字存在 ≠ 你能调」**。
    //   ⚠️ 只移动声明：签名不变、函数体不变、既有调用点语义不变。
    static std::string sanitizeId(const std::string& path);
    // ---- bug-94：多文件模块身份键（产物命名 + thunk 前缀 + 依赖 #include 名）----
    //   默认 = 裸 stem（产物名逐字节向后兼容）；仅当工程内出现 stem 撞车时，
    //   撞车组改用「相对入口文件目录、去扩展名」的稳定 slug（sanitizeId 归一）。
    //   返回：sourcePath（绝对）→ 身份键。确定性：与模块调度序无关。
    std::unordered_map<std::string, std::string>
    computeModuleKeys(const std::string& entryPath) const;

    // 路径 → 稳定标识符 slug（相对 baseDir 去扩展名 → sanitizeId）。
    //   不在 baseDir 之下 / 路径解析失败 ⇒ 回落文件名。
    static std::string identityKeyOf(const std::string& baseDir,
                                     const std::string& sourcePath);
    // 非 const 访问（C4 主流程第二段写入需要）
    std::unordered_map<std::string, ModuleInfo>& modulesInternal() { return modules_; }
    ModuleInfo* moduleAt(const std::string& sourcePath) {
        auto it = modules_.find(sourcePath);
        return it == modules_.end() ? nullptr : &it->second;
    }

    // feature-13 C3：基于扫描表（scanUnits_）的环检测 / 拓扑 / 入口 / 冲突。
    // 与 hasCycle / topologicalLayers / validateEntry 的区别：读扫描表而非
    // modules_（依赖图在【完整解析之前】就可判定——f13 真增量）。
    // ⚠️ 不改动既有三方法（零回归）；C4 主流程切换后既有三方法若无消费方
    //    再由后续批次收口（本批不删）。
    bool checkModuleConflicts() const;                       // D12 两分判定
    bool hasCycleOn() const;                                 // DFS 三色（扫描表）
    std::vector<std::vector<std::string>> topologicalLayersOn() const;  // Kahn（返回 path 分组）
    bool validateEntryOn(std::string& outEntry) const;       // main(io: Io) 唯一性

    // feature-13 C4：第二段完整解析——对扫描表每个单元 parseModule 填充 modules_。
    // 依赖发现已由 scanAll 完成；本方法不再递归（A2：第二段重新完整解析）。
    // modules_ 填充顺序与调度序无关（runSemaModule 按拓扑层消费）。
    bool loadAllScanned();

    // ============================================================
    // feature-21 Phase 2 §3.6：`#const` 驱动的接线面（由 CompilationDriver 消费）
    // ============================================================

    // 按绝对路径加载单个源文件（宏生成 import 的按需加载）：parseModule → modules_
    // 与 scanUnits_（deps/imports/hasMain 取自 AST 顶层）。已加载 ⇒ 直接返回 true。
    bool ensureModuleLoaded(const std::string& absPath);

    // R-11 / N-7：用**展开后的 AST** 重建每个模块的 imports / deps / hasMain。
    // deps 与 imports.path 同一契约：一律绝对路径（相对 import 在此解析）。
    void refreshDeclUnitsFromAst();

    // 宏生成 import 的解析入口（§3.4.5 R-6/D7）：与 ModuleManager::resolveImportPath 同语义，
    // 供 ExpandConst 的 unquote 阶段按「定义处目录」解析（D-4）。
    std::string resolveImportPathFrom(const std::string& importPath,
                                      const std::string& baseDir) const
    { return resolveImportPath(importPath, baseDir); }

    // 同 checkModuleConflicts()，但把诊断写到调用者给的引擎（驱动器每轮加载新模块后复查）。
    bool checkModuleConflicts(DiagnosticEngine& diag) const;

    // §3.6.1：Parser 不知道文件路径 ⇒ 解析成功后由本函数递归写入 HashConstDecl::originFile
    // （含块内 / 函数体 / 引述体）。必须在建表与展开**之前**调用。
    static void stampOriginFile(const Program& program, const std::string& filePath);

    // 加载 builtins/ 下的 .aurai 文件（始终加载：io.aurai）
    static void loadBuiltinAurai();

    // 按需加载单个 .aurai 文件（如 import path → loadAuraiFile("path.aurai")）
    static void loadAuraiFile(const std::string& baseName);

    // 循环依赖检测（Tarjan 算法）
    bool hasCycle();

    // 拓扑分层（Kahn BFS）
    // 返回：按层排列的 ModuleInfo 指针，同层的可并行编译
    std::vector<std::vector<ModuleInfo*>> topologicalLayers();

    // 入口点验证：确保有且仅有一个模块含 fun main(io: Io)
    bool validateEntry(std::string& outEntryModule);

    // 获取所有模块信息
    const std::unordered_map<std::string, ModuleInfo>& modules() const { return modules_; }

    // 获取错误信息
    const std::vector<std::string>& errors() const { return diag_.errorMessages(); }

private:
    // 解析单个 .aura 文件，返回 ModuleInfo（AST 常驻）
    // sourcePath 是文件路径，relativeTo 是导入者的目录（用于相对路径解析）
    ModuleInfo parseModule(const std::string& sourcePath) const;

    // 将模块路径转为 C++ 命名空间
    static std::string pathToNs(const std::string& path);

    // （feature-18 P3：`sanitizeId` 声明已移入 public 段 —— 见彼处注释）

    // 解析 import 语句的路径为绝对路径
    static std::string resolveImportPath(const std::string& importPath,
                                         const std::string& importerDir);

    // feature-21 Phase 2 §3.6：用 AST 顶层重建单个 DeclUnit（ensureModuleLoaded /
    // refreshDeclUnitsFromAst 共用）。只改 imports / deps / hasMain（骨架字段不动）。
    static void rebuildDeclUnit(const std::string& absPath, const Program& ast, DeclUnit& u);

    // 内置模块白名单
    static bool isKnownBuiltin(const std::string& name);

    std::unordered_map<std::string, ModuleInfo> modules_;
    // feature-13 C3：声明级扫描的汇总表（scanAll 填充；种族检测/拓扑/入口/冲突读它）
    GlobalSymbolTable scanUnits_;
    DiagnosticEngine& diag_;
};

// ============================================================
// 工具：读取文件内容
// ============================================================
std::string readFile(const std::string& path);
void writeFile(const std::string& path, const std::string& content);
std::string stemOf(const std::string& path);

// ============================================================
// bug-109：非 ASCII 路径的安全桥（详见 ModuleManager.cpp 顶部注释）
//
//   fsPath(s)      ：窄字节（进程本地 ANSI 代码页，Windows = CP_ACP）→ std::filesystem::path
//   pathString(p)  ：std::filesystem::path → 同口径窄字节
//
// 用途：凡「窄字符串 ↔ path」的边界一律走此二函数，**禁止**再用
//   `std::filesystem::path(narrow)` / `.string()` 的隐式转换（libstdc++ 在
//   Windows 上按 C locale 做该转换 ⇒ 非 ASCII 字节抛 filesystem_error）。
// ============================================================
std::filesystem::path fsPath(const std::string& s);
std::filesystem::path fsPathUtf8(const std::string& s);   // 供 UTF-8 源码内容里的文件名（bug-109 case ④）
std::string pathString(const std::filesystem::path& p);

} // namespace Aura

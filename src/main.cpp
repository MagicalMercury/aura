// ============================================================
// Aura Compiler — main entry
//
// Usage:
//   aurac <input.aura> --cpp <file>        # single-file: C++ output path
//   aurac <input.aura> --cpp <dir>         # multi-file:  output directory for .cpp/.h
//   aurac <input.aura> --ast <file>        # output AST only
//   aurac <input.aura> -G0                  # compile with -g -O0 (default)
//   aurac <input.aura> -G1                  # compile with -O2 (optimized)
//   aurac <input.aura> -s                   # compile with -Os (size, overrides -G)
//
// Options:
//   --ast <path>     Write AST dump to file
//   --cpp <path>     Single-file: write C++ file. Multi-file: output directory for .cpp/.h
//   -S               Stop after generating .cpp (no g++ compile)
//   -o <dir>         Output directory (default: same as input)
//   -G0              g++ flags: -g -O0 (debug, default)
//   -G1              g++ flags: -O2 (optimized)
//   -s               g++ flags: -Os (size-optimized, overrides -G)
// ============================================================

#include "Lexer.h"
#include "Parser.h"
// #include "ASTPrinter.h"  // DEPRECATED
#include "Sema/SemAnalyzer.h"
#include "CodeGen/CodeGen.h"
#include "CodeGen/MetaCollect.h"   // feature-18 P3：MetaCollector（**完整定义** —— CgResult 需值语义）/ MetaMerger
#include "CodeGen/MetaEmit.h"      // feature-18 P3：emitMetaHeader / emitMetaImpl
#include "Module/ModuleManager.h"
#include "Metadata/CrossModuleContext.h"   // feature-24 批 2（P2-1）：跨模块元数据（影子）
#include "Metadata/BuiltinModules.h"      // feature-24 批 7（D4）：builtin 伪模块条目
#include "Metadata/MetadataDiag.h"          // feature-24 批 3（D1）：reportOrigin（重复 impl 诊断）
#include "Module/CompilationDriver.h"   // feature-21 Phase 2 S5：`#const` 展开驱动
#include "CompileTime/EvalPass.h"      // feature-21 Phase 3 S5：`#(...)` / `#{...}` 求值回写
#include "CompileTime/AnnotatePass.h"  // feature-21 Phase 6（B2）：注解器织入 + 语句位 `#c` 注入
#include "CompileTime/MetaRegistry.h"  // feature-21 Phase 4a：`#type` 登记表
#include "CompileTime/MountTable.h"    // feature-21 Phase 4a：元数据挂载表
#include "CompileTime/TypeIndex.h"     // feature-21 Phase 5（P5-8a）：类型索引（`#reflect.type(#T)`）
#include "Diag/DiagnosticEngine.h"

#include <algorithm>  // feature-18 P3：std::sort（flattenLayersDeterministic 的同层字典序）
#include <cstdlib>
#include <filesystem>
#include <future>     // std::async / std::future
#include <iostream>
#include <map>        // moduleSemas / moduleDiags / cgResults
#include <memory>     // std::unique_ptr
#include <sstream>
#include <string>
#include <string_view>
#include <thread>     // hardware_concurrency
#include <unordered_map>  // feature-18 P3：moduleIdxOf
#include <vector>

// ============================================================
// 编译器可执行文件 —— 从环境变量读取
//
// 优先级：`AURA_CXX` > `CXX` > `"g++"`
//   用于生成链接/编译命令（`<cxx> -std=gnu++20 -fcoroutines ...`），
//   允许用户指定绝对路径或其它兼容编译器，而不必改源码。
//   路径可能含空格，调用处统一加引号包裹。
// ============================================================
static std::string cxxCompiler() {
    if (const char* e = std::getenv("AURA_CXX"); e && *e) return e;
    if (const char* e = std::getenv("CXX"); e && *e) return e;
    return "g++";
}

// ============================================================
// 命令行参数解析
// ============================================================
struct CliOptions {
    std::string inputPath;       // 输入 .aura 文件
    // std::string astOutput;       // AST 输出路径  // DEPRECATED
    std::string cppOutput;       // C++ 翻译输出路径（单文件=文件，多文件=目录）
    std::string outputDir;       // 输出目录（-o，多文件模式下是 .cpp/.h 输出目录）
    std::string exeOutput;       // exe 输出路径（多文件模式下由 -o 指定）
    bool        stopAfterCpp = false; // -S：只生成 cpp 不编译
    int         gLevel       = 0;     // -G0（默认 debug）或 -G1（release）
    bool        sizeOptimize = false; // -s：-Os 体积优化
    int         jobs         = 0;     // -j N：并行任务数（0 = 自动）
    // feature-15 S9-C7：帧根表的双轨开关已删除（整程序关闭 + 逐组选择），帧根表恒开。
    //   帧根表是唯一路径。
};

CliOptions parseArgs(const std::vector<std::string_view>& args) {
    CliOptions opts;
    for (size_t i = 0; i < args.size(); ++i) {
        std::string_view arg = args[i];
        if (arg == "-o" && i + 1 < args.size()) {
            opts.exeOutput = args[++i];
        } else if (false /* DEPRECATED: --ast */ && arg == "--ast" && i + 1 < args.size()) {
            // opts.astOutput = args[++i];  // DEPRECATED
        } else if (arg == "--cpp" && i + 1 < args.size()) {
            opts.cppOutput = args[++i];
        } else if (arg == "-S") {
            opts.stopAfterCpp = true;
        } else if (arg == "-G0") {
            opts.gLevel = 0;
        } else if (arg == "-G1") {
            opts.gLevel = 1;
        } else if (arg == "-s") {
            opts.sizeOptimize = true;
        } else if (arg == "-j" && i + 1 < args.size()) {
            opts.jobs = std::atoi(args[++i].data());
        } else if (!arg.empty() && arg[0] != '-') {
            opts.inputPath = arg;
        }
    }
    return opts;
}

// ============================================================
// 编译 g++ 参数
// ============================================================
std::string gccFlags(const CliOptions& opts) {
    if (opts.sizeOptimize) return "-Os";
    if (opts.gLevel == 0)  return "-g -O0";
    return "-O2";
}

// ============================================================
// 批 D（D4，2026-12-14，缺陷 8.11）：生成 exe 的线程栈保留大小（Windows）
// ------------------------------------------------------------
// 实测（Windows / MSYS2 UCRT64 g++，PE SizeOfStackReserve = 0x200000 = 2MB）：
//   `deep` 递归 n=14000 正常、n=15000 → 0xC00000FD（SIGSEGV 类），无任何诊断。
//   而运行期调用深度守卫（runtime/logical_stack.h 的 CallDepthGuard，默认阈值
//   kDefaultMaxCallDepth=100000）在 2MB 栈下**来不及触发**（守卫在 10 万层才抛）。
//   ⇒ 把生成 exe 的栈保留抬到 32MB（仅虚拟地址保留、按需提交；`std::thread`
//   创建的 worker 线程在 Windows 上也继承该默认值）：
//   n=50000 正常、n=100000/200000 在阈值处抛 RuntimeError（实测）。
//   Linux 默认 8MB 栈且 ld 不认 `--stack` ⇒ 仅 _WIN32 加该参数。
// ============================================================
static const char* linkStackFlag() {
#ifdef _WIN32
    return " -Wl,--stack,33554432";
#else
    return "";
#endif
}

// ============================================================
// 并行度计算：-j 指定 / 硬件并发，与任务数取 min；任务数 <2 → 1（串行）
// ============================================================
static int parallelJobs(const CliOptions& opts, size_t taskCount) {
    int n = opts.jobs > 0 ? opts.jobs
            : (int)std::thread::hardware_concurrency();
    if (n < 1) n = 1;
    if ((size_t)n > taskCount) n = (int)taskCount;
    return n;
}

// ============================================================
// feature-18 P3 §3.6(b)（O19）：拓扑层 → **确定性** 模块路径序
//
// 层序（`topologicalLayersOn`）× **同层内按模块路径字典序** —— 后者是红线②
// （「索引在汇总段统一分配」）的**唯一确定性来源**：同层模块是**真并行**执行的，
// 到达序不定 ⇒ 必须按路径重排后才能作为 `MetaMerger::addModule` 的序。
// ⚠️ `O19`：change.md 要求「必须自己实现」（AGENTS.md 硬要求：不留 placeholder）。
// ============================================================
static std::vector<std::string> flattenLayersDeterministic(
        const std::vector<std::vector<std::string>>& layers) {
    std::vector<std::string> out;
    for (const auto& layer : layers) {
        std::vector<std::string> sorted = layer;
        std::sort(sorted.begin(), sorted.end());
        out.insert(out.end(), sorted.begin(), sorted.end());
    }
    return out;
}

// ============================================================
// 🔵 feature-21 Phase 5（P5-6，change.md §10）：运行期注解表 gate 的判据
//
// `import reflect`（内置模块）出现 ⇒ 打开运行期注解表；否则 `reflectUsed = false`
//   ⇒ CodeGen 不发射任何注解数组 / `kAnnotTable`（**零成本 gate**，产物逐字节不变）。
// 单文件直接扫本程序；多文件见 `compileMultiFile` 内「任一模块 import」的扫描。
// ============================================================
static bool programImportsReflect(const Aura::Program& program) {
    for (auto& d : program.decls) {
        if (!d) continue;
        if (auto* imp = dynamic_cast<const Aura::ImportDecl*>(d.get()))
            if (imp->isBuiltin && imp->path == "reflect") return true;
    }
    return false;
}

// ============================================================
// 单文件编译（原有逻辑，无 import 或仅内置模块）
// ============================================================
int compileSingleFile(const CliOptions& opts, Aura::DiagnosticEngine& diag) {
    // 0. 加载内置 .aurai（始终加载 io.aurai）
    Aura::ModuleManager mgr(diag);
    mgr.loadBuiltinAurai();

    std::string source = Aura::readFile(opts.inputPath);
    diag.setSourceView(source);
    diag.reset();
    std::string moduleName = Aura::stemOf(opts.inputPath);
    // N-15（FC4-6）：单文件模式也使用「用户声明命名空间」——与多文件无 module 声明路径
    //   逐字同口径（`ModuleManager::pathToNs` = `aura_mod_` + sanitizeId(stem)）。
    //   用户函数/类型全部落在该命名空间内，不再暴露于全局作用域 ⇒ 与 libc 符号
    //   （`::div` / `::abs` 等）不再冲突；`main` 入口仍由 genMainEntry 在全局生成
    //   （调用 `<ns>::aura_main`）。多文件模式 `gopts.nsName = mod->nsName` 同理。
    const std::string singleNsName = "aura_mod_" + Aura::ModuleManager::sanitizeId(moduleName);

    // 词法 + 语法
    Aura::Lexer lexer(source);
    auto tokens = lexer.scanAll();
    Aura::Parser parser(std::move(tokens), diag);
    auto program = parser.parse();

    if (!program) {
        std::cerr << "Error: failed to parse program.\n";
        return 1;
    }

    // ---- feature-21 Phase 2 §3.7.1（R-4）：`#const` 展开 ----
    // 位置语义：解析成功之后、内置 .aurai 扫描 / Sema **之前**（单文件入口第一步会 stamp
    // originFile，宏生成 import 在单文件模式下报 requires multi-file compilation）。
    {
        Aura::CompilationDriver driver(diag);
        if (!driver.expandSingleFile(*program, opts.inputPath, mgr)) {
            std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
            diag.print(std::cerr);
            return 1;
        }
    }

    // ---- feature-24 批 7（P4-1）：单文件 xmod 提前到 `#const` 展开之后、CT **之前** ----
    //   builtin 伪模块（builtin:interfaces / builtin:builtin / builtin:io，固定序在前）+
    //   self 声明级符号（DeclSymbols）与 imports；CT 索引的可见性/typeId 与 Sema/CodeGen 共用
    //   同一 context。self path = opts.inputPath（与 CT 索引/挂载表同键）。
    Aura::meta::CrossModuleContext xmod;
    {
        std::vector<Aura::meta::ModuleEntry> entries;
        Aura::meta::ModuleEntry e;
        e.id.path = opts.inputPath;
        e.id.moduleName = moduleName;
        e.id.nsName = singleNsName;   // N-15（FC4-6）：与生成码命名空间同源
        e.id.order = 0;
        for (auto& d : program->decls) {
            auto* imp = dynamic_cast<Aura::ImportDecl*>(d.get());
            if (!imp) continue;
            Aura::meta::ImportEdge ie;
            ie.alias = imp->alias;
            ie.isBuiltin = imp->isBuiltin;
            if (imp->isBuiltin) ie.builtinName = imp->path;
            else {
                ie.targetPath = imp->path;
                ie.moduleName = imp->path;
            }
            e.imports.push_back(std::move(ie));
        }
        e.decls = Aura::meta::collectDeclSymbols(e.id, *program);
        e.source = source;
        entries.push_back(std::move(e));
        Aura::meta::prependBuiltinModuleEntries(entries);
        xmod.buildDecls(std::move(entries));
    }

    // ---- feature-21 Phase 5（P5-8a，change.md §10）：类型索引（`#reflect.type(#T)`）----
    // 位置语义：`#const` 展开之后（`#type` 声明在展开后仍在）、EvalPass **之前** ——
    //   Evaluator 按 (name, modulePath) 查条目 id（`Evaluator.cpp:874/:1059`）。
    // modulePath 与下方 `DeclIndex::addModule` / `EvalPass(diag, ctIndex, …)` /
    //   `MetaRegistry::addModule` / `serializeMounts` **同一个字符串** `opts.inputPath`。
    Aura::ct::TypeIndex typeIndex;
    typeIndex.setContext(&xmod);                 // feature-24 批 7（D3）：统一可见性/typeId
    typeIndex.addModule(opts.inputPath, *program);
    // feature-21 Phase 7（S3）：`DeclIndex` 提到函数级（Sema 的 `by #f` 查询要用；
    // 原先只在下面的求值块内，Sema 阶段已析构）。
    Aura::ct::DeclIndex ctIndex;
    ctIndex.setContext(&xmod);                   // feature-24 批 7（D3）：统一可见性
    ctIndex.addModule(opts.inputPath, *program);

    // ---- feature-21 Phase 4a §5.2：`#type` 登记 + 挂载表（单文件）----
    // 位置语义：`#const` 展开之后、EvalPass 之前（`evalMetaConstruct` 需要 registry）。
    // `metaReg` / `mounts` 必须活到 Sema 之后（Sema 只读消费挂载表）⇒ 块外持有。
    Aura::ct::MetaRegistry metaReg;
    metaReg.setContext(&xmod);                   // feature-24 批 7（D3）：统一可见性
    Aura::ct::MountTable mounts;
    {
        std::vector<std::string> metaErrors;
        metaReg.addModule(opts.inputPath, *program, metaErrors);
        for (const auto& e : metaErrors) {
            std::cerr << "error: " << e << "\n";
            return 1;
        }
    }

    // ---- feature-21 Phase 3 §4.10：编译期求值（`#(...)` / `#{...}` / `#f(...)`）----
    // 位置语义：`#const` 展开之后、内置 `.aurai` 扫描与 Sema **之前**；
    // 只有全部表达式位求值成功才继续，否则按诊断退出。
    // feature-21 Phase 6（B2，change.md §2.16(b)）：拆成 A+B（`runMetadata`）→
    //   AnnotatePass（注解器织入 + 语句位 `#c` 注入）→ C（`runExpressions`）。
    {
        auto failFast = [&]() {
            std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
            diag.print(std::cerr);
            return 1;
        };
        // A+B：元数据求值 + 挂载表（`#X{...}` 与 `by #f` 谓词）。
        Aura::ct::EvalPass evalA(diag, ctIndex, opts.inputPath);
        evalA.setMetaDeps(&metaReg, &mounts);
        // P5-8a：类型索引注入（`ensureEvaluator` 内 `evaluator_->setTypeIndex(typeIndex_)`，
        //   `EvalPass.cpp:90`）—— 同一 `opts.inputPath` 键。
        evalA.setTypeIndex(&typeIndex);
        if (!evalA.runMetadata(*program)) return failFast();
        // feature-24 批 8（C2）：`by #f` 谓词后置 —— A+B（挂载表入表）之后、AnnotatePass 之前
        //   单文件求值一次（谓词结果只写 byResults；谓词失败仍由 Sema 报）。
        if (!evalA.evaluatePredicatesForModule(opts.inputPath)) return failFast();

        // feature-21 Phase 6（B2）：注解器应用 + 织入（A+B 之后、C 之前）。
        Aura::ct::AnnotatePass ann(diag, ctIndex, opts.inputPath, &metaReg, &mounts, &typeIndex);
        if (!ann.run(*program)) return failFast();

        // C：普通表达式 / `#reflect.collect`（此时挂载表与织入产物都已就绪）。
        Aura::ct::EvalPass evalC(diag, ctIndex, opts.inputPath);
        evalC.setMetaDeps(&metaReg, &mounts);
        evalC.setTypeIndex(&typeIndex);
        if (!evalC.runExpressions(*program)) return failFast();
    }

    // 按需加载 import 声明的内置模块 .aurai（如 import path → 加载 path.aurai）
    // 单文件模式下不会走 compileMultiFile 的 parseModule 流程，
    // 因此必须在此显式扫描 ImportDecl 并加载对应 .aurai，否则 Sema 找不到命名空间
    for (auto& d : program->decls) {
        if (auto* imp = dynamic_cast<Aura::ImportDecl*>(d.get())) {
            if (imp->isBuiltin) {
                mgr.loadAuraiFile(imp->path + ".aurai");
            }
        }
    }

    // 语义分析（尽力模式：Parser 有非致命错误也继续）
    Aura::SemAnalyzer sema(diag);
    sema.setMetaContext(&metaReg, &mounts, opts.inputPath);
    // feature-21 Phase 7（S3）：`by #f` 的编译期依赖（终审 P0-3：三参数 + 取地址）。
    sema.setComptimeDeps(&ctIndex, &typeIndex, opts.inputPath);
    // feature-24 批 4：注入跨模块元数据上下文（单文件 self entry 已建好；导入由 analyze 内投影）
    sema.setCrossModule(&xmod, opts.inputPath);
    (void)sema.analyze(*program);

    // 收集 builtin import（如 import path），传递给 CodeGen 生成命名空间别名
    // 单文件模式下不会走 compileMultiFile 的 import 收集流程，
    // 因此必须在此显式构建 CodeGenImport 列表，否则 CodeGen 不生成 `namespace path = aura_rt::path;`
    std::vector<Aura::CodeGenImport> cgImports;
    for (auto& d : program->decls) {
        if (auto* imp = dynamic_cast<Aura::ImportDecl*>(d.get())) {
            if (imp->isBuiltin) {
                Aura::CodeGenImport ci;
                ci.path      = imp->path;
                ci.alias     = imp->alias;
                ci.isBuiltin = true;
                ci.modName   = imp->path;  // 内置模块名即命名空间键
                cgImports.push_back(ci);
            }
        }
    }

    // C++ 代码生成（仅在无错误时生成可用代码）
    if (!diag.hasErrors()) {
        // feature-24 批 4：单文件 self summary 构建并发布（CodeGen 的唯一事实来源）
        auto selfSummary = sema.buildSummary(*program);
        if (!selfSummary) {
            diag.error(0, 0, "internal error: failed to build module summary for single-file CodeGen");
        } else if (!xmod.publish(std::move(selfSummary))) {
            diag.error(0, 0, "internal error: failed to publish module summary for single-file CodeGen");
        }
        Aura::CodeGenerator cg(diag);
        Aura::CodeGenConfig cfg;
        // feature-24 批 5：旧 `setConfig(sema)`（只赋 ioSync）已删除；io 同步由函数级
        //   `#Io{ sync = true }` 事实（summary）驱动。
        // feature-15 S9-C7：双轨开关已删除，帧根表恒开（cfg.frameRoots 默认即 true）。
        // ---- 🔵 feature-21 Phase 5（P5-6，change.md §10）：注解通道 + 运行期表 gate ----
        // M8：`serializeMounts(mounts, modulePath)` 是**唯一签名**：单文件传 `opts.inputPath`
        //   （与 `MetaRegistry::addModule` / `MountRecord.modulePath` 同键）。
        cfg.annotations = Aura::serializeMounts(mounts, opts.inputPath);
        cfg.reflectUsed = programImportsReflect(*program);
        // ---- feature-18 P3 §3.6(a)：单文件（Inline 模式）----
        //  ① 🔴 O1：**本地 collector**（线程私有；单文件虽无线程竞争，但与多文件**同一形态** ⇒ 少一套分支）
        //  ② 🔴 O7：模块身份**构造时传入**（不依赖 `unit.nsName` —— 单文件 `nsName=""` ⇒ 会得到空 stem）
        //     🔴 O24：`sanitizeId` 是 **`ModuleManager` 的 static 成员**（**不是** `Aura::` 下的自由函数）
        Aura::MetaCollector metaCollector(opts.inputPath,
                                          Aura::ModuleManager::sanitizeId(moduleName));
        cfg.metaMode = Aura::CodeGenConfig::MetaMode::Inline;
        // feature-18 P2：sourcePath 传真实输入路径（opts.inputPath），供 Error.file 使用
        // feature-24 批 4：改走 GenerateOptions（xmod = 单文件 self summary；过渡字段为空）
        Aura::GenerateOptions gopts;
        gopts.moduleName = moduleName;
        gopts.imports = cgImports;
        gopts.nsName = singleNsName;   // N-15（FC4-6）：单文件用户声明统一进模块命名空间
        gopts.config = cfg;
        gopts.sourcePath = opts.inputPath;
        gopts.metaCollector = Aura::MetadataSink::collect(metaCollector);
        gopts.xmod = &xmod;
        auto unit = cg.generate(*program, gopts);
        // 🔴 O3：`unit.metaImpl` 由 **generate() 内部**生产（§3.5(e)），此处**只消费**
        if (diag.hasErrors()) {
            std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
            diag.print(std::cerr);
            return 1;
        }
        // 成功路径：输出警告（不阻塞编译）
        if (diag.hasWarnings()) diag.print(std::cerr);

        // 确定 cpp 输出路径
        std::string cppPath = opts.cppOutput;
        if (cppPath.empty()) {
            std::string dir = opts.outputDir.empty()
                ? Aura::pathString(Aura::fsPath(opts.inputPath).parent_path())
                : opts.outputDir;
            cppPath = dir.empty() ? (moduleName + ".gen.cpp")
                                  : (dir + "/" + moduleName + ".gen.cpp");
        }

        // 写出
        {
            std::ostringstream fullCpp;
            fullCpp << unit.header;
            fullCpp << "// ============================================================\n";
            fullCpp << "// " << moduleName << ".aura → C++20 translation\n";
            fullCpp << "// ============================================================\n\n";
            // ---- feature-18 P3 §3.6(a)/O19：metaImpl **插在 impl 之前**（表必须先于使用点；
            //      ⚠️ O37：`CompileUnit` **没有 banner 字段** ⇒ 用上面 `:189-191` 的实际横幅字面量）----
            if (!unit.metaImpl.empty()) fullCpp << unit.metaImpl;
            fullCpp << unit.impl;
            if (!unit.footer.empty()) fullCpp << "\n" << unit.footer;
            Aura::writeFile(cppPath, fullCpp.str());
        }

        if (opts.stopAfterCpp) return 0;

        // 编译
        std::string exePath = Aura::pathString(Aura::fsPath(cppPath).replace_extension(".exe"));
        std::ostringstream compileCmd;
        compileCmd << cxxCompiler() << " -std=gnu++20 -fcoroutines " << gccFlags(opts)
                   << linkStackFlag()          // 批 D（D4）：Windows 栈保留 32MB（见上）
                   << " -w -I runtime"
                   << " \"" << cppPath << "\""
                   << " build/runtime/libaura_rt.a"
                   << " -o \"" << exePath << "\""
                   << " 2>&1";

        int compileRet = std::system(compileCmd.str().c_str());
        if (compileRet != 0) {
            std::cerr << "Compilation failed.\n";
            return 1;
        }

        if (opts.cppOutput.empty())
            std::filesystem::remove(Aura::fsPath(cppPath));

        return 0;
    }

    // 有错误 → 统一报告
    std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
    diag.print(std::cerr);
    return 1;
}

// ============================================================
// 多文件编译（有用户模块 import）
// keepIntermediate: true = 保留 .cpp/.h 中间文件
// ============================================================
int compileMultiFile(const CliOptions& opts, bool keepIntermediate, Aura::DiagnosticEngine& diag) {
    diag.reset();
    Aura::ModuleManager mgr(diag);

    // 每模块独立的 SemAnalyzer / DiagnosticEngine（P0 生命周期修复）：
    // moduleSemas 持有各模块 SemAnalyzer 直至本函数结束，保证模块 AST 节点
    // inferredType 引用的 typeStore_ 对象存活到 CodeGen 阶段（原循环局部对象导致悬垂崩溃）
    std::map<std::string, std::unique_ptr<Aura::DiagnosticEngine>> moduleDiags;  // key = mod->sourcePath
    std::map<std::string, std::unique_ptr<Aura::SemAnalyzer>>     moduleSemas;

    // 0. 加载内置 .aurai 接口声明（始终加载 io.aurai）
    mgr.loadBuiltinAurai();

    // 1. 声明级扫描（feature-13 C3/C4：依赖发现在完整解析【之前】完成——f13 真增量）
    //    替代旧 loadAll：scanAll 只做声明级扫描（跳过函数体），产出扫描表 scanUnits_。
    if (!mgr.scanAll(opts.inputPath)) {
        std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
        diag.print(std::cerr);
        return 1;
    }

    // 2. 汇总段（全部读扫描表，不需完整解析）：
    //    module 名冲突（D12）+ 环检测 + 入口验证
    if (mgr.checkModuleConflicts()) {
        diag.print(std::cerr);
        return 1;
    }
    if (mgr.hasCycleOn()) {
        diag.print(std::cerr);
        return 1;
    }
    // 3. 第二段：完整解析扫描表中的每个单元 → modules_（C4 loadAllScanned；A2 决策）
    if (!mgr.loadAllScanned()) {
        std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
        diag.print(std::cerr);
        return 1;
    }
    // ---- feature-21 Phase 2 §3.7.2：`#const` 展开（epoch 不动点）----
    // 位置语义：`loadAllScanned()` 之后、`topologicalLayersOn()` **之前** —— 拓扑分层要读
    // 展开后的 deps（宏生成的 import 会把新模块补进扫描表）。
    {
        Aura::CompilationDriver driver(diag);
        if (!driver.run(mgr)) {
            std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
            diag.print(std::cerr);
            return 1;
        }
    }

    // ---- feature-24 批 7（D6/C1）：拓扑分层 + 确定性模块序提到 CT 之前 ----
    //  CT 段（索引登记/求值/注解）从批 7 起即需要确定序与统一的 xmod（可见性/typeId）。
    //  · `orderedModules`：层序 × 同层路径字典序 —— 红线②（索引统一分配）的确定性来源，
    //    同时是 `MetaMerger::addModule` 的调用序。
    //  · `moduleIdxOf`：throwSite 的 `moduleIdx`（🔴 O25：此刻即可定，**不依赖收集**；
    //    取值**不看 merger**，与 merger 的序一致是因为两者用**同一个 orderedModules**）。
    auto layers = mgr.topologicalLayersOn();
    std::vector<std::string> orderedModules = flattenLayersDeterministic(layers);
    std::unordered_map<std::string, uint32_t> moduleIdxOf;   // path → orderedModules 下标
    for (uint32_t i = 0; i < orderedModules.size(); ++i)
        moduleIdxOf[orderedModules[i]] = i;

    // ============================================================
    // feature-24 批 7（D1/D3/D4）：跨模块元数据上下文（xmod）——
    //   `driver.run` 之后、CT **之前**按 orderedModules 建 entries（builtin 伪模块固定序在前 +
    //   用户模块 decls/imports/source）；CT 索引的可见性/typeId 与 Sema/CodeGen 共用同一 context。
    //   Sema 成功后仍向同一 xmod publish `ModuleSummary`（见下方）。
    // ============================================================
    Aura::meta::CrossModuleContext xmod;
    {
        std::vector<Aura::meta::ModuleEntry> entries;
        entries.reserve(orderedModules.size());
        for (std::size_t i = 0; i < orderedModules.size(); ++i) {
            const std::string& p = orderedModules[i];
            auto* mod = mgr.moduleAt(p);
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            Aura::meta::ModuleEntry e;
            e.id.path = mod->sourcePath;
            e.id.moduleName = mod->moduleName;
            e.id.nsName = mod->nsName;
            e.id.order = static_cast<uint32_t>(i);
            for (const auto& imp : mod->imports) {
                Aura::meta::ImportEdge ie;
                ie.alias = imp.alias;
                ie.isBuiltin = imp.isBuiltin;
                if (imp.isBuiltin) {
                    ie.builtinName = imp.path;
                } else {
                    ie.targetPath = imp.path;
                    auto it = mgr.modules().find(imp.path);
                    if (it != mgr.modules().end()) {
                        ie.nsName = it->second.nsName;
                        ie.moduleName = it->second.moduleName;
                    }
                }
                e.imports.push_back(std::move(ie));
            }
            e.decls = Aura::meta::collectDeclSymbols(e.id, *mod->ast);
            e.source = Aura::readFile(mod->sourcePath);
            entries.push_back(std::move(e));
        }
        Aura::meta::prependBuiltinModuleEntries(entries);
        xmod.buildDecls(std::move(entries));
    }

    // ---- feature-21 Phase 4a §5.2：`#type` 登记 + 挂载表（多文件两遍）----
    // 两遍的必要性（plan §4.3）：C 阶段的 `#reflect.collect` 读全局挂载表 —— 若每个模块的
    // C 紧跟自己的 B，模块 1 的 collect 会早于模块 2 的 B，结果依赖模块顺序。
    //   第一遍：全模块登记 + A+B（元数据求值 + 挂载表追加）；
    //   第二遍：全模块 C（普通表达式 / collect，此时全局表完整）。
    // `metaReg` / `mounts` 必须活到 Sema 之后（Sema 只读消费）⇒ 块外持有。
    Aura::ct::MetaRegistry metaReg;
    metaReg.setContext(&xmod);                   // feature-24 批 7（D3）：统一可见性
    Aura::ct::MountTable mounts;
    // ---- feature-21 Phase 5（P5-8a，change.md §10）：类型索引（多文件全局构建）----
    // 两遍 EvalPass（A+B / C）共用同一索引；必须在任一 `EvalPass` 运行之前填满。
    // modulePath 与 `DeclIndex` / `MetaRegistry` / `EvalPass` 构造用的 `path` **完全同一字符串**
    //   （`modules_` 的键 == `mod->sourcePath`，见 `ModuleManager::scanAll:784-798` +
    //   `parseModule:449`）。
    Aura::ct::TypeIndex typeIndex;
    typeIndex.setContext(&xmod);                 // feature-24 批 7（D3）：统一可见性/typeId
    // feature-21 Phase 7（S3）：`DeclIndex` 提到函数级（Sema 的 `by #f` 查询要用；
    // 原先只在下面的求值块内，Sema 阶段已析构）。
    Aura::ct::DeclIndex ctIndex;
    ctIndex.setContext(&xmod);                   // feature-24 批 7（D3）：统一可见性
    {
        // feature-24 批 7（D6/C1）：CT 段所有遍历一律按 orderedModules 确定序（原 modulesInternal 无序）。
        for (const std::string& path : orderedModules) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            ctIndex.addModule(path, *mod->ast);
        }

        // P5-8a：类型索引按模块累积（内置模块无用户类型，跳过 —— 与上两行同口径）
        for (const std::string& path : orderedModules) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            typeIndex.addModule(path, *mod->ast);
        }

        std::vector<std::string> metaErrors;
        for (const std::string& path : orderedModules) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            metaReg.addModule(path, *mod->ast, metaErrors);
        }
        for (const auto& e : metaErrors) {
            std::cerr << "error: " << e << "\n";
            return 1;
        }

        // 第一遍：A+B（元数据求值 + 挂载表）
        for (const std::string& path : orderedModules) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            Aura::ct::EvalPass ev(diag, ctIndex, path);
            ev.setMetaDeps(&metaReg, &mounts);
            ev.setTypeIndex(&typeIndex);   // P5-8a：同一 `path` 键
            if (!ev.runMetadata(*mod->ast)) {
                std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
                diag.print(std::cerr);
                return 1;
            }
        }
        // ---- feature-24 批 8（C2）：`by #f` 谓词后置 ----
        // 全部模块 A+B（挂载表入表）完成后，按 orderedModules 逐模块求值谓词；结果只写
        // `MountRecord::byResults`（谓词失败仍由 Sema checkBound 统一报）。确定性顺序。
        for (const std::string& path : orderedModules) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            Aura::ct::EvalPass ev(diag, ctIndex, path);
            ev.setMetaDeps(&metaReg, &mounts);
            ev.setTypeIndex(&typeIndex);   // P5-8a：同一 `path` 键
            if (!ev.evaluatePredicatesForModule(path)) {
                std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
                diag.print(std::cerr);
                return 1;
            }
        }
        // ---- feature-21 Phase 6（B2）：注解器应用 + 织入（A+B 之后、C 之前）----
        for (const std::string& path : orderedModules) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            Aura::ct::AnnotatePass ann(diag, ctIndex, path, &metaReg, &mounts, &typeIndex);
            if (!ann.run(*mod->ast)) {
                std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
                diag.print(std::cerr);
                return 1;
            }
        }
        // 第二遍：C（普通表达式 / collect）
        for (const std::string& path : orderedModules) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin || !mod->ast) continue;
            Aura::ct::EvalPass ev(diag, ctIndex, path);
            ev.setMetaDeps(&metaReg, &mounts);
            ev.setTypeIndex(&typeIndex);   // P5-8a：同一 `path` 键
            if (!ev.runExpressions(*mod->ast)) {
                std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
                diag.print(std::cerr);
                return 1;
            }
        }
    }

    // ---- bug-94：per-source-file 身份键（产物名 + thunk 前缀 + 依赖 include 名）----
    //  默认 = 裸 stem；仅 stem 撞车组改「相对入口目录 slug」⇒ 非撞车工程零变化。
    std::unordered_map<std::string, std::string> moduleKeyOf =
        mgr.computeModuleKeys(opts.inputPath);
    auto moduleKeyOfPath = [&](const std::string& p) -> std::string {
        auto it = moduleKeyOf.find(p);
        return it != moduleKeyOf.end() ? it->second : Aura::stemOf(p);
    };

    // ============================================================
    // 🔵 feature-21 Phase 5（P5-6，change.md §10）：运行期注解表 gate（多文件口径）
    //   §10：「`reflectUsed` **任一模块** import」⇒ 全局一个 bool（表是全局的：`aura.meta.cpp`
    //   由主线程统一发射）。**不按模块各算**：模块 B 未 import reflect 但它的 `#type`/挂载
    //   仍属于全局表的一员（`serializeMounts` 已按模块过滤，见下方 runCgModule）。
    //   完全无 import ⇒ false ⇒ 产物不含 `kAnnotTable`（零成本 gate，B6' 分支①）。
    // ============================================================
    bool reflectUsed = false;
    for (const auto& modPath : orderedModules) {
        auto it = mgr.modules().find(modPath);
        if (it == mgr.modules().end()) continue;
        for (const auto& imp : it->second.imports) {
            if (imp.isBuiltin && imp.path == "reflect") { reflectUsed = true; break; }
        }
        if (reflectUsed) break;
    }

    // 入口点验证（扫描表 hasMain）
    std::string entryModulePath;
    if (!mgr.validateEntryOn(entryModulePath)) {
        diag.print(std::cerr);
        return 1;
    }

    // 5. 语义分析各模块（按拓扑层；同层并行，层间串行）
    //    - 每模块独立 SemAnalyzer + 独立 DiagnosticEngine（任务线程零共享写，无锁）
    //    - 主线程按层内顺序 merge 诊断（错误输出顺序确定）
    //    - runSemaModule 返回 unique_ptr：moduleSemas 的 map 写入只在主线程进行（修复并行 data race）
    auto runSemaModule = [&](Aura::ModuleInfo* mod, Aura::DiagnosticEngine& modDiag)
        -> std::unique_ptr<Aura::SemAnalyzer> {
        auto sema = std::make_unique<Aura::SemAnalyzer>(modDiag);
        // feature-21 Phase 4a §5.2：注入元数据上下文（只读共享；按模块路径过滤记录）
        sema->setMetaContext(&metaReg, &mounts, mod->sourcePath);
        // feature-21 Phase 7（S3）：`by #f` 的编译期依赖（索引只读共享；Evaluator 每模块一个）。
        sema->setComptimeDeps(&ctIndex, &typeIndex, mod->sourcePath);
        // feature-24 批 3（T5）：注入跨模块元数据上下文；导入由 analyze() 内的
        //   installImports() 从 ModuleSummary 投影（旧 importExports 循环已删除）。
        sema->setCrossModule(&xmod, mod->sourcePath);
        const bool ok = sema->analyze(*mod->ast);
        (void)ok;   // 成功模块的 summary 由主线程在 Sema 后 buildSummary/publish（见下方）
        return sema;   // 交回主线程统一存入 moduleSemas
    };

    // feature-24 批 3.5（裁定 ③，A15 尽力模式）：Sema 失败状态机（Pending/Ok/Failed/Skipped）
    //   · 只有「任一直接依赖最终状态为 Failed/Skipped」的模块才 Skipped（一条 dependency 诊断）；
    //   · 没有坏直接依赖的模块（无论他人是否失败）都照常跑 Sema —— 不再有全局层短路。
    enum class SemaModState { Pending, Ok, Failed, Skipped };
    std::map<std::string, SemaModState> semaState;

    // 找 mod 中对应 depPath 的 ImportDecl 节点（mod->imports 与 AST ImportDecl 同序；供诊断定位）
    auto findImportDeclForPath = [&](Aura::ModuleInfo* mod,
                                     const std::string& depPath) -> const Aura::ASTNode* {
        if (!mod || !mod->ast) return nullptr;
        std::size_t want = 0;
        bool found = false;
        for (const auto& imp : mod->imports) {
            if (imp.path == depPath) { found = true; break; }
            ++want;
        }
        if (!found) return nullptr;
        std::size_t k = 0;
        for (const auto& d : mod->ast->decls) {
            if (!d) continue;
            auto* id = dynamic_cast<const Aura::ImportDecl*>(d.get());
            if (!id) continue;
            if (k == want) return id;
            ++k;
        }
        return nullptr;
    };

    for (auto& layer : layers) {
        // 收集本层任务（非 builtin 且 AST 非空）；每模块独立 diag 并绑定源码视图
        std::vector<Aura::ModuleInfo*> tasks;
        for (auto& path : layer) {
            auto* mod = mgr.moduleAt(path);
            if (!mod) continue;
            if (mod->isBuiltin) continue;
            if (!mod->ast) continue;
            tasks.push_back(mod);
            auto modDiag = std::make_unique<Aura::DiagnosticEngine>();
            modDiag->setSourceView(Aura::readFile(mod->sourcePath));
            modDiag->setFileName(mod->sourcePath);
            moduleDiags[mod->sourcePath] = std::move(modDiag);
        }

        // ---- A15（尽力模式）第 1 步：评估跳过集合 ----
        //   · 任一**直接**依赖最终状态为 Failed/Skipped ⇒ Skipped + 一条诊断（取第一个坏依赖）；
        //   · 其余（没有坏直接依赖）无论别的模块是否失败 → 照常 Sema（Pending → runTasks）。
        std::vector<Aura::ModuleInfo*> runTasks;
        for (auto* mod : tasks) {
            const std::string& p = mod->sourcePath;
            std::string badDepPath;
            for (const auto& depPath : mod->deps) {
                auto st = semaState.find(depPath);
                if (st != semaState.end()
                    && (st->second == SemaModState::Failed
                        || st->second == SemaModState::Skipped)) {
                    badDepPath = depPath;
                    break;
                }
            }
            if (!badDepPath.empty()) {
                semaState[p] = SemaModState::Skipped;
                std::string depName = badDepPath;
                if (auto* depMod = mgr.moduleAt(badDepPath)) depName = depMod->moduleName;
                const std::string msg = "dependency '" + depName + "' failed to analyze";
                Aura::DiagnosticEngine& md = *moduleDiags[p];
                if (const Aura::ASTNode* impNode = findImportDeclForPath(mod, badDepPath))
                    md.error(*impNode, msg);
                else
                    md.error(0, 0, msg);
                continue;
            }
            semaState[p] = SemaModState::Pending;
            runTasks.push_back(mod);
        }

        // ---- A15 第 2 步：其余任务照常并行 Sema（跳过的模块不跑 Sema）----
        int n = parallelJobs(opts, runTasks.size());
        if (n < 2) {
            // 串行路径（等价于原逻辑）；moduleSemas 写入在主线程
            for (auto* mod : runTasks)
                moduleSemas[mod->sourcePath] = runSemaModule(mod, *moduleDiags[mod->sourcePath]);
        } else {
            std::vector<std::future<std::unique_ptr<Aura::SemAnalyzer>>> futs;
            for (auto* mod : runTasks) {
                // 主线程先绑定 diag 引用，任务体内不再触碰 moduleDiags（map 只读也避免）
                Aura::DiagnosticEngine& modDiag = *moduleDiags[mod->sourcePath];
                futs.push_back(std::async(std::launch::async,
                    [&, mod] { return runSemaModule(mod, modDiag); }));
            }
            // 主线程按任务序取结果写入 moduleSemas（map 写仅发生在主线程，无 data race）
            for (size_t i = 0; i < futs.size(); ++i)
                moduleSemas[runTasks[i]->sourcePath] = futs[i].get();   // 异常在此重抛
        }

        // ---- A15（尽力模式）第 3 步：主线程按层内任务序收尾状态 + build/publish summary ----
        //   · analyze 失败（modDiag 有错）→ Failed，不 publish；
        //   · buildSummary / publish 失败按 Failed 处理（补一条内部错误诊断并回报）；
        //   · 成功 → Ok，summary 发布供后续层依赖模块投影。
        for (auto* mod : tasks) {
            const std::string& p = mod->sourcePath;
            if (semaState[p] != SemaModState::Pending) continue;
            Aura::DiagnosticEngine& md = *moduleDiags[p];
            if (md.hasErrors()) {
                semaState[p] = SemaModState::Failed;
                continue;
            }
            auto semaIt = moduleSemas.find(p);
            std::unique_ptr<Aura::meta::ModuleSummary> summary;
            if (semaIt != moduleSemas.end() && semaIt->second && mod->ast)
                summary = semaIt->second->buildSummary(*mod->ast);
            if (summary && xmod.publish(std::move(summary))) {
                semaState[p] = SemaModState::Ok;
            } else {
                md.error(0, 0, "internal error: failed to publish module summary for '" + p + "'");
                semaState[p] = SemaModState::Failed;
            }
        }

        // ---- A15 第 4 步：主线程按层内顺序合并诊断（总数守恒，不截断；含 Skipped 单条）----
        for (auto* mod : tasks) diag.mergeFrom(*moduleDiags[mod->sourcePath]);
    }

    // ---- A15（尽力模式）：有任何错误（Failed/Skipped 诊断/其它）⇒ 打印诊断并 return 1（不进 CodeGen）----
    //   注：每个 Skipped 模块都带一条 dependency 诊断、每个 Failed 模块带其 Sema 错误 ⇒
    //   diag.hasErrors() 覆盖全部失败形态（无全局 semaFailed 短路标志）。
    if (diag.hasErrors()) {
        std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
        diag.print(std::cerr);
        return 1;
    }

    // ---- P1-5：跨模块重复 impl 拒绝（全部 summary 发布后、CodeGen 之前）----
    //   同一 {record, iface} 在本模块内多方法合法；多模块各有 ImplFact ⇒ 各 origin 报一条
    //   `duplicate impl of '<I>' for '<R>'`，有错 return 1（不进 CodeGen）。
    {
        const auto conflicts = xmod.findImplConflicts();
        auto conflictName = [&](const Aura::meta::SymbolKey& k) {
            const auto* ent = xmod.entry(k.modulePath);
            const std::string mn = ent ? ent->id.moduleName : std::string();
            return Aura::meta::SymbolSpeller::diagnostic(mn, k.name);
        };
        for (const auto& c : conflicts) {
            const std::string msg = "duplicate impl of '" + conflictName(c.iface)
                                  + "' for '" + conflictName(c.record) + "'";
            for (const auto& o : c.origins) Aura::meta::reportOrigin(diag, xmod, o, msg);
        }
    }
    if (diag.hasErrors()) {
        std::cerr << "Compilation failed with " << diag.errorCount() << " error(s):\n";
        diag.print(std::cerr);
        return 1;
    }

    // 6. 确定输出目录
    std::string outDir = opts.outputDir;
    if (outDir.empty()) {
        outDir = Aura::pathString(std::filesystem::absolute(Aura::fsPath(opts.inputPath)).parent_path());
    }
    // 确保目录存在
    std::filesystem::create_directories(Aura::fsPath(outDir));

    // 7. 收集所有生成的 .cpp 文件路径
    std::vector<std::string> allCppPaths;

    // 7. 并行生成各模块 C++（无层间依赖；CodeGen 只读自身 AST + 依赖命名空间信息）
    struct CgResult {
        std::string cppPath;
        std::unique_ptr<Aura::DiagnosticEngine> diag;
        // ---- feature-18 P3 §3.6(b)：per-module 本地 collector（**线程私有 ⇒ 零共享**）----
        //  随 CgResult 返回、在**主线程**被 MetaMerger 消费。
        //  ⚠️ 实测差异（见回报 §6）：change.md 写 `MetaCollector meta;` **值字段** —— 但
        //     `MetaCollector` **没有默认构造函数**（`MetaCollect.h:72` 的构造须 moduleKey + nsStem）
        //     ⇒ 值字段会让 `CgResult res;` / `std::map::operator[]` **编不过**。此处用
        //     `unique_ptr`（仍是「构造在本模块线程、move/交回主线程」的语义，零共享不变）。
        std::unique_ptr<Aura::MetaCollector> meta;
    };

    // 单个模块的 CodeGen 任务（含写 .h/.cpp；路径互异，无写竞争）
    auto runCgModule = [&](Aura::ModuleInfo* mod) -> CgResult {
        CgResult res;
        auto modDiag = std::make_unique<Aura::DiagnosticEngine>();
        modDiag->setSourceView(Aura::readFile(mod->sourcePath));
        modDiag->setFileName(mod->sourcePath);

        // 构建 import 信息列表（只读 mgr.modules()，并发读安全）
        std::vector<Aura::CodeGenImport> cgImports;
        for (auto& imp : mod->imports) {
            Aura::CodeGenImport ci;
            ci.path      = imp.path;
            ci.alias     = imp.alias;
            ci.isBuiltin = imp.isBuiltin;
            if (!imp.isBuiltin) {
                auto it = mgr.modules().find(imp.path);
                if (it != mgr.modules().end()) {
                    ci.nsName   = it->second.nsName;
                    ci.modName  = it->second.moduleName;
                    ci.artifactKey = moduleKeyOfPath(it->second.sourcePath);   // bug-94
                    // feature-24 批 4：导入项不再携带旧导出表指针（CodeGen 改从
                    //   xmod/ModuleSummary 取数；self/依赖的 summary 在 Sema 后已发布、只读安全）。
                }
            } else {
                ci.modName = imp.path; // 内置模块名即命名空间键
            }
            cgImports.push_back(ci);
        }

        // feature-24 批 5：`crossDefaults` / `crossParamSemTypes` 过渡表已删除 ——
        //   跨模块函数默认值/形参类型由 CodeGen 经 env_（ModuleView）从 summary 查询。
        // ---- feature-18 P3 §3.6(b)：per-module 本地 collector（**在本模块线程内构造**）----
        //  🔴 O1 关键：**零共享** —— 每模块一个实例、随 `CgResult` move 回主线程；
        //     汇总合并只在主线程（下方 cgResults 回收之后）。判据：`main.cpp` 的既有明文原则
        //     「任务线程零共享写，无锁」。
        //  🔴 O24：`sanitizeId` 是 `ModuleManager` 的 static 成员（批 2 已移入 public 段）。
        // bug-94：thunk 前缀 = 本源文件的身份键（撞车工程下为相对路径 slug ⇒ 不重名）
        // P0-新2：第 3 参必须是**未 sanitize** 的原始 stem —— 模块头文件名就是它
        // （main.cpp:708-709 的 `<stem>.aura.h`），而第 2 参是 sanitize 过的 thunk 前缀。
        Aura::MetaCollector localMeta(mod->sourcePath,
                                      Aura::ModuleManager::sanitizeId(moduleKeyOfPath(mod->sourcePath)),
                                      moduleKeyOfPath(mod->sourcePath));

        // 代码生成
        Aura::CodeGenerator cg(*modDiag);
        // feature-18 P3 §3.9：throwSite 的模块序号（`orderedModules` 下标；**不依赖收集** ⇒ 此刻可定）
        cg.setThrowSiteModuleIdx(moduleIdxOf.count(mod->sourcePath)
                                     ? moduleIdxOf[mod->sourcePath] : 0u);
        // feature-18 P3 §3.6(b)/B16：**不能**再用临时默认对象 —— 需显式构造并置 External
        Aura::CodeGenConfig cfg;
        cfg.metaMode = Aura::CodeGenConfig::MetaMode::External;
        // feature-15 S9-C7：双轨开关已删除，多文件同样恒开帧根表。
        // ---- 🔵 feature-21 Phase 5（P5-6，change.md §10）：注解通道（按模块裁剪）+ gate ----
        // M8：`serializeMounts(mounts, modulePath)` —— 多文件**按模块循环、各传该模块的 path**；
        //   下游 `collectAnnotations` 只按「本模块已入表的 name」配对（§8.3）。
        // `mounts` 在 Sema 之后已只读 ⇒ 并行任务里并发读安全（无写者）。
        cfg.annotations = Aura::serializeMounts(mounts, mod->sourcePath);
        cfg.reflectUsed = reflectUsed;
        // feature-24 批 4/5：改走 GenerateOptions（xmod = 全部模块 summary；过渡字段已删）
        Aura::GenerateOptions gopts;
        gopts.moduleName = mod->moduleName;
        gopts.imports = cgImports;
        gopts.nsName = mod->nsName;
        gopts.config = cfg;
        gopts.sourcePath = mod->sourcePath;
        gopts.metaCollector = Aura::MetadataSink::collect(localMeta);
        gopts.xmod = &xmod;
        auto unit = cg.generate(*mod->ast, gopts);

        // 写出头文件（feature-13 C4：文件名用源文件 stem——同 module 多文件产物互不覆盖；
        // 无 module 声明时 moduleName==stem，文件名与旧路径逐字一致（存量零变化））
        std::string modStem = moduleKeyOfPath(mod->sourcePath);   // bug-94：身份键（默认 = stem）
        std::string hdrPath = outDir + "/" + modStem + ".aura.h";
        {
            std::ostringstream hdr;
            hdr << unit.header;
            Aura::writeFile(hdrPath, hdr.str());
        }
        // 写出实现文件
        std::string cppPath = outDir + "/" + modStem + ".aura.cpp";
        {
            std::ostringstream implCpp;
            implCpp << "#include \"" << modStem << ".aura.h\"\n";
            implCpp << unit.impl;
            if (!unit.footer.empty()) implCpp << "\n" << unit.footer;
            Aura::writeFile(cppPath, implCpp.str());
        }
        res.cppPath = cppPath;
        res.diag = std::move(modDiag);
        // feature-18 P3 §3.6(b)：collector move 回主线程（本模块线程的收集到此结束）
        res.meta = std::make_unique<Aura::MetaCollector>(std::move(localMeta));
        return res;
    };

    // 收集所有非内置模块任务（feature-13 C4：按扫描表 path 层）
    std::vector<Aura::ModuleInfo*> cgTasks;
    for (auto& layer : layers) {
        for (auto& path : layer) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin) continue;
            cgTasks.push_back(mod);
        }
    }

    std::map<std::string, CgResult> cgResults;  // key = mod->sourcePath
    int cgN = parallelJobs(opts, cgTasks.size());
    if (cgN < 2) {
        for (auto* mod : cgTasks) cgResults[mod->sourcePath] = runCgModule(mod);
    } else {
        std::vector<std::future<CgResult>> futs;
        for (auto* mod : cgTasks)
            futs.push_back(std::async(std::launch::async,
                [&, mod] { return runCgModule(mod); }));
        for (size_t i = 0; i < futs.size(); ++i)
            cgResults[cgTasks[i]->sourcePath] = futs[i].get();
    }

    // 主线程按"层序 + 层内序"收集 cppPath + 汇总诊断 + 打印（顺序确定）
    for (auto& layer : layers) {
        for (auto& path : layer) {
            auto* mod = mgr.moduleAt(path);
            if (!mod || mod->isBuiltin) continue;
            auto& res = cgResults[mod->sourcePath];
            diag.mergeFrom(*res.diag);
            if (!res.cppPath.empty()) allCppPaths.push_back(res.cppPath);
            std::cerr << "  compiled: " << mod->moduleName << ".aura\n";
        }
    }
    if (diag.hasErrors()) {
        std::cerr << "CodeGen errors:\n";
        diag.print(std::cerr);
        return 1;
    }

    // ==== feature-18 P3 §3.6(b)：**主线程单线程**合并 + `aura.meta.h/.cpp` 产出 ====
    //  ⚠️ M1：合并 + emit **必须在全部 CgResult 回收之后**（此处）—— 原案的 `:269` / `:421-435`
    //     都是错的（那时各模块的 generate() 还没跑 / 还在并行段内）。
    //  ⚠️ O1：**合并只在主线程**（无锁）；collector 是各模块线程私有的，此处只**读**。
    //  ⚠️ O15：`stopAfterCpp` 的早退（下方）**直接 return** ⇒ 该路径不执行 `:513-522` 的清理，
    //     `aura.meta.h/.cpp` 留盘（与其它中间件行为一致，无害）。
    {
        Aura::MetaMerger merger;
        for (const auto& modPath : orderedModules) {        // 顺序确定 ⇒ 索引确定（红线②）
            auto it = cgResults.find(modPath);
            if (it == cgResults.end() || !it->second.meta) continue;   // 内置模块 / 无 collector
            merger.addModule(*it->second.meta);
        }
        merger.finalize(&xmod);   // 一次性写回 index（= xmod.typeId）+ 建映射（单线程，无锁）

        const std::string metaHdrPath = outDir + "/aura.meta.h";
        const std::string metaCppPath = outDir + "/aura.meta.cpp";
        Aura::writeFile(metaHdrPath, Aura::MetaEmit::emitMetaHeader(merger));
        // 🔵 P5-6（M13）：`reflectUsed` 下传（本批新增；`emitMetaHeader` **不改** ——
        //   `kAnnotTable` 的 extern 声明随 `runtime/meta.h` 走，§8.1）
        Aura::writeFile(metaCppPath, Aura::MetaEmit::emitMetaImpl(merger, reflectUsed));
        allCppPaths.push_back(metaCppPath);                 // 元数据 TU 参与链接（🔴 O19：补定义）
    }

    // 入口模块总是在最后一层或接近最后一层
    std::string entryModuleName = Aura::stemOf(entryModulePath);
    // -o 指定 exe，否则用入口模块名
    std::string exePath = opts.exeOutput;
    if (exePath.empty()) {
        exePath = outDir + "/" + entryModuleName + ".exe";
    }

    if (opts.stopAfterCpp) {
        std::cerr << "Output: " << outDir << "\n";
        return 0;
    }

    // 8. 链接
    std::ostringstream compileCmd;
    compileCmd << cxxCompiler() << " -std=gnu++20 -fcoroutines " << gccFlags(opts)
               << linkStackFlag()          // 批 D（D4）：Windows 栈保留 32MB（见上）
               << " -w -I " << outDir
               << " -I runtime";
    for (auto& cpp : allCppPaths)
        compileCmd << " \"" << cpp << "\"";
    compileCmd << " build/runtime/libaura_rt.a"
               << " -o \"" << exePath << "\""
               << " 2>&1";

    int compileRet = std::system(compileCmd.str().c_str());
    if (compileRet != 0) {
        std::cerr << "Compilation failed.\n";
        return 1;
    }

    // 清理中间文件（feature-13 C4：与落盘一致——按源文件 stem）
    if (!keepIntermediate) {
        for (auto& cpp : allCppPaths)
            std::filesystem::remove(Aura::fsPath(cpp));
        for (auto& [path, info] : mgr.modules()) {
            if (!info.isBuiltin) {
                // bug-94：与 :489 的产物命名同键（否则撞车工程清错/残留）
                std::string hdr = outDir + "/" + moduleKeyOfPath(info.sourcePath) + ".aura.h";
                std::filesystem::remove(Aura::fsPath(hdr));
            }
        }
        // feature-18 P3 §3.6(b)（O15）：`aura.meta.h` **不在**上面的模块头清理循环内 ⇒ 单独删，
        //   与 `aura.meta.cpp`（经 allCppPaths 免费清理）成对。（`stopAfterCpp` 早退路径不执行本段。）
        std::filesystem::remove(Aura::fsPath(outDir + "/aura.meta.h"));
    }

    std::cerr << "Output: " << exePath << "\n";
    return 0;
}

// ============================================================
// 主函数
// ============================================================
// bug-109：实际逻辑在 runMain；main 只做**兜底 catch** —— 任何残留的
//   std::filesystem::filesystem_error（畸形/不可表示路径）都转成干净诊断，
//   杜绝 "terminate called after throwing an instance of ..."（rc=127）。
static int runMain(int argc, char* argv[]) {
    // 1. 解析命令行
    std::vector<std::string_view> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    auto opts = parseArgs(args);

    if (opts.inputPath.empty()) {
        std::cerr << "Usage:\n";
        std::cerr << "  aurac <input.aura>                     # parse → cpp → compile\n";
        std::cerr << "  aurac <input.aura> --cpp <file>        # single-file: C++ output path\n";
        std::cerr << "  aurac <input.aura> --cpp <dir>         # multi-file:  output directory for .cpp/.h\n";
        std::cerr << "  aurac <input.aura> --ast <file>        # output AST only\n";
        std::cerr << "\nOptions:\n";
        std::cerr << "  --ast <path>     Write AST dump to file\n";
        std::cerr << "  --cpp <path>     Single-file: write C++ file. Multi-file: output directory for .cpp/.h\n";
        std::cerr << "  -S               Stop after generating .cpp (no g++ compile)\n";
        std::cerr << "  -o <dir>         Output directory (default: same as input)\n";
        std::cerr << "  -G0              g++ flags: -g -O0 (debug, default)\n";
        std::cerr << "  -G1              g++ flags: -O3 (optimized)\n";
        std::cerr << "  -s               g++ flags: -Os (size-optimized, overrides -G)\n";
        return 1;
    }

    Aura::DiagnosticEngine diag;
    diag.setFileName(opts.inputPath);

    // 2. 快速检查入口文件是否有 import 用户模块
    {
        std::string source = Aura::readFile(opts.inputPath);
        diag.setSourceView(source);
        Aura::Lexer lexer(source);
        auto tokens = lexer.scanAll();
        Aura::Parser parser(std::move(tokens), diag);
        auto program = parser.parse();

        if (program) {
            bool hasUserImport = false;
            for (auto& d : program->decls) {
                if (auto* imp = dynamic_cast<Aura::ImportDecl*>(d.get())) {
                    if (!imp->isBuiltin) {
                        hasUserImport = true;
                        break;
                    }
                }
            }
            if (hasUserImport) {
                // 多文件模式：--cpp 是 .cpp/.h 输出目录，-o 是最终 exe 路径
                opts.outputDir = opts.cppOutput;  // --cpp 指定的目录
                diag.reset();  // 清除快速检查产生的错误
                return compileMultiFile(opts, !opts.cppOutput.empty(), diag);
            }
        }
    }

    // 3. 无用户模块 import → 单文件模式
    diag.reset();  // 清除快速检查产生的错误
    return compileSingleFile(opts, diag);
}

// ============================================================
// bug-109 兜底：未捕获的 filesystem_error ⇒ 干净诊断（不 terminate）
// ============================================================
int main(int argc, char* argv[]) {
    try {
        return runMain(argc, argv);
    } catch (const std::filesystem::filesystem_error& e) {
        std::cerr << "Error: filesystem operation failed: " << e.what() << "\n";
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
}

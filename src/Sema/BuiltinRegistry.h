#pragma once
// ============================================================
// BuiltinRegistry — 内置类型/方法/函数集中注册表
//
// 单例，全内联在 .h 中。
// 数据来源：
//   init() C++ 硬编码 — 基础类型 + string/[T] 方法 + range
//   builtin/*.aurai（Phase 4）— Io/Path 模块接口声明
// ============================================================

#include "../AST/Stmt.h"
#include "../AST/Type.h"
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Aura {

// ============================================================
// 数据结构
// ============================================================

enum class BuiltinPrim : uint8_t { Int, Float, Bool, String, None_, Other };

// Io 方法白名单：同步方法（不产生 hasAsync），其余 Io 方法默认异步
// A6（bugprone-throwing-static-initialization）：原形态是
//   `inline const std::set<std::string_view> kSyncIoMethods = {"file_exists", "cwd"};`
//   std::set 构造要分配内存，而静态初始化期抛出的异常无法被捕获 ⇒ 直接 std::terminate。
//   元素只有 2 个 ⇒ 改为**零分配**的 constexpr 数组 + 线性查找（无动态初始化，
//   也不再有静态析构顺序问题）。语义词表不变，元素集逐字相同。
inline constexpr std::string_view kSyncIoMethods[] = {"file_exists", "cwd"};
inline bool isSyncIoMethod(std::string_view name) {
    for (const std::string_view m : kSyncIoMethods)
        if (m == name) return true;
    return false;
}

struct BuiltinTypeInfo {
    std::string name;           // Aura 类型名
    bool        isHeap;         // 堆指针类型（GcString*, Array<T>*）
    bool        isBuiltin;      // 内置类型 vs 用户 type 别名
    BuiltinPrim primKind;       // 基础类型标记
    std::string cppType;        // 映射到的 C++ 类型（如 "int32_t"）
};

struct ParamInfo {
    std::string name;
    std::string typeName;       // 参数类型名（"int", "[T]", "string", "Path" 等）
    // bug-165（2026-12-13，外审 BUG-M）：C++ 侧形参的**声明形态**（可选）。
    //
    // 为空 = CodeGen 按 typeName 推出的 GC 指针/值原样传递（既有全部形参的约定）。
    // 非空 = 该形参在 runtime 侧按这个 C++ 形态接收，实参发射必须据此调适。
    //   现存唯一用途：`GcString* concat(const GcString& other) const`
    //   （runtime/builtin/string.h:54）——引用形参拿不到 GC 指针，CodeGen 须解引用，
    //   否则 g++ `cannot convert 'aura_rt::GcString*' to 'const aura_rt::GcString&'`。
    //
    // ⚠️ 这**不是**按方法名打特例：判据在**声明处**（本注册行）单源给出，CodeGen 只按
    //   「末尾是 &」这条通用规则处理；将来新增同形态的内置方法只需在此标注一行。
    std::string cppDecl;

    // 构造函数（显式给出，而不是聚合初始化）：使既有 `{"name","type"}` 两元写法
    // 不再触发 -Wmissing-field-initializers（新增第三个字段曾让全仓 TU 刷出数百条告警）。
    ParamInfo() = default;
    ParamInfo(std::string n, std::string t)
        : name(std::move(n)), typeName(std::move(t)) {}
    ParamInfo(std::string n, std::string t, std::string cpp)
        : name(std::move(n)), typeName(std::move(t)), cppDecl(std::move(cpp)) {}
};

struct ReturnTypeInfo {
    enum class Kind { Named, Generic, None, Generator, Optional, Iterator };
    Kind kind;
    std::string typeName;       // Named 时 / Generic fallback / Generator 元素类型 / Optional 元素类型占位 / Iterator 元素类型
    int  genericParamIdx = 0;   // Generic 时：引用第几个参数的类型（0-based）

    static ReturnTypeInfo Named(const std::string& tn)    { return {Kind::Named, tn, 0}; }
    static ReturnTypeInfo Generic(int idx, const std::string& fb) { return {Kind::Generic, fb, idx}; }
    static ReturnTypeInfo None()                          { return {Kind::None, "", 0}; }
    static ReturnTypeInfo Generator(const std::string& el){ return {Kind::Generator, el, 0}; }
    // Iterator(elemType)：元素类型固定（如 range → Iterator<int>）
    static ReturnTypeInfo Iterator(const std::string& el) { return {Kind::Iterator, el, 0}; }
    // Optional: 元素类型由 objType 推断（ typeName 是占位 "T"，semTypeFromBuiltinReturn 用 objType->clone() ）
    static ReturnTypeInfo Optional(const std::string& elemType) { return {Kind::Optional, elemType, 0}; }
};

struct BuiltinGlobalFn {
    std::string name;
    std::vector<ParamInfo> params;   // 按参数数量区分重载
    ReturnTypeInfo  returns;
    bool throws = false;
    int  defaultCount = 0;   // 尾部默认参数个数（C3.1 保证连续）
};

struct BuiltinMethod {
    std::string typeName;       // "string", "[T]", "Io", "Path"
    std::string methodName;
    std::vector<ParamInfo> params;
    ReturnTypeInfo  returns;
    bool throws  = false;       // 是否标记 throws
    bool hasAsync = false;      // 是否有异步版本（用于协程判定，Io 方法特有）
    int  defaultCount = 0;      // 尾部默认参数个数
};

// ============================================================
// BuiltinRegistry — 单例注册表
// ============================================================

class BuiltinRegistry {
public:
    static BuiltinRegistry& get() {
        static BuiltinRegistry instance;
        return instance;
    }

    // ----- 类型查询 -----
    const BuiltinTypeInfo* findType(const std::string& name) const {
        auto it = types_.find(name);
        return it != types_.end() ? &it->second : nullptr;
    }

    // 反向查找：C++ 类型名 → 注册条目（如 "int32_t" → int，供 semTypeFromCppName 使用）
    const BuiltinTypeInfo* findByCppType(const std::string& cppType) const {
        for (auto& [name, ti] : types_)
            if (ti.cppType == cppType) return &ti;
        return nullptr;
    }

    bool isHeapType(const std::string& name) const {
        auto* ti = findType(name);
        return ti && ti->isHeap;
    }

    // ----- 方法查询（按 typeName + methodName + 参数数量）-----
    const BuiltinMethod* findMethod(const std::string& typeName,
                                     const std::string& methodName,
                                     int argCount) const {
        for (auto& m : methods_) {
            if (m.typeName == typeName && m.methodName == methodName
                && (int)m.params.size() - m.defaultCount <= argCount
                && argCount <= (int)m.params.size())
                return &m;
        }
        return nullptr;
    }

    // ----- 方法名是否存在（不检查参数数量，用于错误提示）-----
    bool hasMethodName(const std::string& typeName,
                       const std::string& methodName) const {
        for (auto& m : methods_)
            if (m.typeName == typeName && m.methodName == methodName)
                return true;
        return false;
    }

    // ----- 某方法是否有异步版本（用于协程判定）-----
    bool methodHasAsync(const std::string& typeName,
                        const std::string& methodName) const {
        for (auto& m : methods_)
            if (m.typeName == typeName && m.methodName == methodName && m.hasAsync)
                return true;
        return false;
    }

    // ----- 列出某类型的所有方法名 -----
    std::vector<const BuiltinMethod*> listMethods(const std::string& typeName) const {
        std::vector<const BuiltinMethod*> result;
        for (auto& m : methods_)
            if (m.typeName == typeName)
                result.push_back(&m);
        return result;
    }

    std::vector<std::string> listMethodNames(const std::string& typeName) const {
        std::vector<std::string> names;
        for (auto& m : methods_)
            if (m.typeName == typeName)
                names.push_back(m.methodName);
        return names;
    }

    // ----- 全局函数查询 -----
    // 是否存在同名全局函数（不检查参数数量；用于闭包捕获/错误提示排除内置名）
    bool hasFunctionName(const std::string& name) const {
        for (auto& f : functions_)
            if (f.name == name) return true;
        return false;
    }

    const BuiltinGlobalFn* findFunction(const std::string& name, int argCount) const {
        for (auto& f : functions_) {
            if (f.name == name
                && (int)f.params.size() - f.defaultCount <= argCount
                && argCount <= (int)f.params.size())
                return &f;
        }
        return nullptr;
    }

    // ============================================================
    // .aurai 加载（Phase 4）
    //
    // 将已解析的 .aurai AST 加载到注册表中。
    // 单例保证：同一 .aurai 文件只加载一次。
    // ============================================================
    bool tryLoadAurai(const std::string& baseName, const Program& ast) {
        // 防重复：同一 .aurai 只加载一次
        if (loadedAurai_.count(baseName)) return false;
        loadedAurai_.insert(baseName);
        doLoadAurai(baseName, ast);
        return true;
    }

    // feature-24 批 7（D4）：按 .aurai 模块名（"io"/"builtin"/"interfaces"）保留原始声明的
    //   指针序列（按 AST 声明序）。接口与 `#type` 指向 auraiInterfaces_/auraiMetaTypes_ 的
    //   **同一对象**（MetaMountChecker 的 Io 指针身份契约；Sema 接口身份同源），其余声明
    //   由本结构持有克隆。
    struct AuraiModuleDecls {
        std::vector<const Decl*> ordered;
        std::vector<std::unique_ptr<Decl>> owned;
    };
    const AuraiModuleDecls* auraiModuleDecls(const std::string& moduleName) const {
        const auto it = auraiModules_.find(moduleName);
        return it != auraiModules_.end() ? &it->second : nullptr;
    }

    // 列出已加载的 .aurai 文件（用于调试）
    const std::set<std::string>& loadedAurai() const { return loadedAurai_; }

    // feature-13 C0-5 (2026-09-17): builtin module alias support.
    // Reports whether `prefix` is a loaded builtin module name, i.e. some
    // .aurai declaration registered a function literally named
    // "<prefix>.<name>" (see doLoadAurai).
    // Used by Sema to resolve the alias of `import path as p` back to the
    // real module name `path`. Does not depend on ModuleManager: the .aurai
    // loading path already injects module functions by literal name.
    bool hasModulePrefix(const std::string& prefix) const {
        if (prefix.empty()) return false;
        const std::string dot = prefix + ".";
        for (auto& f : functions_)
            if (f.name.compare(0, dot.size(), dot) == 0) return true;
        return false;
    }

    // bug-154：按**全名**列出所有重载条目（不按实参个数过滤）。
    //   为什么需要：`findFunction` 必须给 argCount 才能选重载，而「内置函数作为值」
    //   （`let f = math.sqrt`）没有实参 ⇒ 需要先拿到候选全集，再由调用方判「唯一」。
    std::vector<const BuiltinGlobalFn*> listFunctions(const std::string& name) const {
        std::vector<const BuiltinGlobalFn*> out;
        for (auto& f : functions_)
            if (f.name == name) out.push_back(&f);
        return out;
    }

    // 内置接口声明（interfaces.aurai），SemAnalyzer::declareTopLevel 注册符号用
    const std::vector<std::unique_ptr<InterfaceDecl>>& auraiInterfaces() const {
        return auraiInterfaces_;
    }

    // feature-24 批 5：内置 `.aurai` 的 `#type` 声明（如 io.aurai 的 `#type Io`）。
    //   克隆保存（生命周期到进程结束）；`MetaRegistry::find` 在用户模块无同名 `#type`
    //   时回退；Sema 只认「同一指针」为内置 Io（防用户同名 `#type Io` 误判）。
    const MetaTypeDecl* auraiMetaType(const std::string& name) const {
        for (const auto& mt : auraiMetaTypes_)
            if (mt && mt->name == name) return mt.get();
        return nullptr;
    }

private:
    static std::string auraiModuleKey(const std::string& baseName) {
        const std::string suf = ".aurai";
        if (baseName.size() > suf.size()
            && baseName.compare(baseName.size() - suf.size(), suf.size(), suf) == 0)
            return baseName.substr(0, baseName.size() - suf.size());
        return baseName;
    }

    void doLoadAurai(const std::string& baseName, const Program& ast) {
        AuraiModuleDecls& mod = auraiModules_[auraiModuleKey(baseName)];
        for (auto& d : ast.decls) {
            if (!d) continue;
            // feature-24 批 5：内置 `#type`（编译期声明）——克隆保存后继续跳过
            //   （必须先于 isComptimeDecl 跳过；用户模块的 `#type` 不进本注册表）。
            if (auto* md = dynamic_cast<const MetaTypeDecl*>(d.get())) {
                auraiMetaTypes_.emplace_back(
                    static_cast<MetaTypeDecl*>(md->clone().release()));
                mod.ordered.push_back(auraiMetaTypes_.back().get());   // 同对象（指针身份）
                continue;
            }
            if (isComptimeDecl(*d)) continue;   // feature-21：编译期声明不进内置注册表
            // feature-24 批 7（D4）：其余声明克隆一份由本模块持有（`clone()` 返回
            //   `unique_ptr<ASTNode>` ⇒ 转回 `unique_ptr<Decl>`），并按 AST 声明序进 ordered。
            auto ownDecl = [&mod](const Decl* d) -> void {
                std::unique_ptr<Decl> p(static_cast<Decl*>(d->clone().release()));
                mod.ordered.push_back(p.get());
                mod.owned.push_back(std::move(p));
            };
            if (auto* td = dynamic_cast<const TypeDecl*>(d.get())) {
                ownDecl(td);
                // .aurai 中的 type Name 是前向声明 — 不覆盖已有类型
                if (types_.count(td->name)) continue;
                BuiltinTypeInfo ti;
                ti.name      = td->name;
                ti.isHeap    = false;
                ti.isBuiltin = true;
                ti.primKind  = BuiltinPrim::Other;
                ti.cppType   = "";
                types_[td->name] = ti;
            } else if (auto* md = dynamic_cast<const MethodDecl*>(d.get())) {
                ownDecl(md);
                BuiltinMethod bm;
                bm.typeName  = md->receiverType;
                bm.methodName = md->name;
                bm.throws    = md->throws;
                for (auto& p : md->params) {
                    bm.params.push_back({p.name, typeExprToName(p.type.get())});
                }
                bm.returns = extractReturnType(md->returnType.get());
                // Io 方法根据名称判断 hasAsync（白名单方法为同步）
                if (bm.typeName == "Io" && !isSyncIoMethod(md->name))
                    bm.hasAsync = true;
                methods_.push_back(std::move(bm));
            } else if (auto* fn = dynamic_cast<const FunDecl*>(d.get())) {
                ownDecl(fn);
                BuiltinGlobalFn gf;
                gf.name   = fn->name;
                gf.throws = fn->throws;
                for (auto& p : fn->params) {
                    gf.params.push_back({p.name, typeExprToName(p.type.get())});
                }
                // 默认参数计数（尾部连续，aurai 声明侧同样遵守 C3.1）
                for (auto it = fn->params.rbegin(); it != fn->params.rend() && it->defaultExpr; ++it)
                    ++gf.defaultCount;
                gf.returns = extractReturnType(fn->returnType.get());
                functions_.push_back(std::move(gf));
            } else if (auto* i = dynamic_cast<const InterfaceDecl*>(d.get())) {
                // 内置接口（interfaces.aurai：Stringer/Comparable/Iterator）：
                // 保存 AST 拷贝，由 SemAnalyzer::declareTopLevel 注册为 Interface 符号
                auraiInterfaces_.push_back(
                    std::unique_ptr<InterfaceDecl>(
                        static_cast<InterfaceDecl*>(i->clone().release())));
                mod.ordered.push_back(auraiInterfaces_.back().get());   // 同对象（指针身份）
            }
        }
    }

    BuiltinRegistry() { init(); }

    void init() {
        // ============================================================
        // 类型（始终 C++ 硬编码）
        // ============================================================
        types_ = {
            {"int",    {"int",    false, true, BuiltinPrim::Int,    "int32_t"}},
            {"float",  {"float",  false, true, BuiltinPrim::Float,  "double"}},
            {"bool",   {"bool",   false, true, BuiltinPrim::Bool,   "bool"}},
            {"string", {"string", true,  true, BuiltinPrim::String, "aura_rt::GcString*"}},
            {"None",   {"None",   false, true, BuiltinPrim::None_,  "aura_rt::NoneType"}},
            {"Io",     {"Io",     false, true, BuiltinPrim::Other,    "aura_rt::Io"}},
            {"Path",   {"Path",   false, true, BuiltinPrim::Other,    "aura_rt::Path"}},
            {"channel",{"channel",true,  true, BuiltinPrim::Other,    "aura_rt::Channel*"}},
            {"Mutex",  {"Mutex",  true,  true, BuiltinPrim::Other,     "aura_rt::Mutex*"}},
            // v1.1: RWMutex / Once（堆对象，可分配在 GC 堆）
            {"RWMutex", {"RWMutex", true, true, BuiltinPrim::Other,     "aura_rt::RWMutex*"}},
            {"Once",    {"Once",    true, true, BuiltinPrim::Other,     "aura_rt::Once*"}},
            // sync.Channel<T>：sync thread 跨线程通信通道（堆对象）
            // Aura 暴露名 sync.Channel，C++ Runtime 仍叫 ThreadChannel<T> 以与协程 Channel<T> 区分
            {"sync.Channel", {"sync.Channel", true, true, BuiltinPrim::Other, "aura_rt::ThreadChannel*"}},
            // Optional<T>：T | None 联合类型的 GC 安全封装（堆对象）
            {"Optional", {"Optional", true, true, BuiltinPrim::Other, "aura_rt::Optional*"}},
            // Iterator<T>：内置迭代器（map/filter/collect/from 为 C++ 桥接方法）
            {"Iterator", {"Iterator", true, true, BuiltinPrim::Other, "aura_rt::Iterator*"}},
            // 虚拟类型：r()/w() 返回的锁视图，仅用于 Sema 类型推断和 L1 检查
            // 不是堆类型，用户不能直接声明
            {"RWMutexReadView",  {"RWMutexReadView",  false, false, BuiltinPrim::Other, "aura_rt::RWMutex::ReadGuard"}},
            {"RWMutexWriteView", {"RWMutexWriteView", false, false, BuiltinPrim::Other, "aura_rt::RWMutex::WriteGuard"}},
            // feature-06（阶段 C）：裸 Callable（origins 溯源签名集的 erased 边界）。
            // C++ 形态 = aura_rt::CallableErased*（GC 堆包装，desc 追踪被包装对象；
            // isHeap=true 使 let/实参按堆保护）。Sema 侧 semTypeFromAuraName 特判为
            // CallableSemType（非 GenericSemType）；CodeGen mapNamedType 经 findType
            // 命中本条目输出 CallableErased*。
            {"Callable", {"Callable", true, true, BuiltinPrim::Other, "aura_rt::CallableErased*"}},
            // feature-21 Phase 5（P5-7，change.md §2.3a）：reflect 模块值类型。
            // isHeap=false（与 "Path" 同款）；cppType 精确指向 C++ 值类型（mapNamedType 直接输出）。
            {"Type",   {"Type",   false, true, BuiltinPrim::Other, "aura_rt::reflect::Type"}},
            {"Field",  {"Field",  false, true, BuiltinPrim::Other, "aura_rt::reflect::Field"}},
            {"Method", {"Method", false, true, BuiltinPrim::Other, "aura_rt::reflect::Method"}},
            {"Entry",  {"Entry",  false, true, BuiltinPrim::Other, "aura_rt::reflect::Entry"}},
            {"Any",    {"Any",    false, true, BuiltinPrim::Other, "aura_rt::reflect::Any"}},
            {"Config", {"Config", false, true, BuiltinPrim::Other, "aura_rt::reflect::Config"}},
            // feature-21 P8 阶段 3（D3，change.md 第 3.7 步）：VariantSpec 句柄视图
            // （不透明值类型，同 Type/Field/Method/Entry）。cppType 必须在 C++ 侧精确指向
            //   `aura_rt::reflect::VariantSpec`（否则 CodeGen 产空类型 / 坏 C++）；
            //   `builtins/reflect.aurai` 的 `type VariantSpec` 同批声明（Sema 找类型名），
            //   但 init() 先跑 ⇒ `types_.count` 命中 ⇒ doLoadAurai 不覆盖 cppType。
            {"VariantSpec", {"VariantSpec", false, true, BuiltinPrim::Other, "aura_rt::reflect::VariantSpec"}},
        };

        // ============================================================
        // 方法（始终 C++ 硬编码）
        // ============================================================
        methods_ = {
            // --- string 方法 ---
            {"string", "len",    {},                           ReturnTypeInfo::Named("int")},
            {"string", "concat", {{"other", "string", "const aura_rt::GcString&"}}, ReturnTypeInfo::Generic(0, "string")},
            {"string", "append", {{"other", "string"}},        ReturnTypeInfo::Named("string")},
            {"string", "append", {{"i", "int"}},               ReturnTypeInfo::Named("string")},
            {"string", "append", {{"f", "float"}},             ReturnTypeInfo::Named("string")},
            {"string", "append", {{"b", "bool"}},              ReturnTypeInfo::Named("string")},
            {"string", "slice",  {{"start", "int"}, {"len", "int"}}, ReturnTypeInfo::Named("string")},

            // --- [T] 方法（13 个）---
            {"[T]", "len",       {},                                ReturnTypeInfo::Named("int")},
            {"[T]", "size",      {},                                ReturnTypeInfo::Named("int")},
            {"[T]", "empty",     {},                                ReturnTypeInfo::Named("bool")},
            {"[T]", "capacity",  {},                                ReturnTypeInfo::Named("int")},
            {"[T]", "front",     {},                                ReturnTypeInfo::Generic(0, "T")},
            {"[T]", "back",      {},                                ReturnTypeInfo::Generic(0, "T")},
            {"[T]", "append",    {{"value", "T"}},                  ReturnTypeInfo::None()},
            {"[T]", "pop",       {},                                ReturnTypeInfo::Generic(0, "T")},
            {"[T]", "pop",       {{"idx", "int"}},                  ReturnTypeInfo::Generic(0, "T")},
            {"[T]", "remove",    {{"idx", "int"}},                  ReturnTypeInfo::Generic(0, "T")},
            {"[T]", "insert",    {{"idx", "int"}, {"value", "T"}},  ReturnTypeInfo::None()},
            {"[T]", "clear",     {},                                ReturnTypeInfo::None()},
            {"[T]", "reserve",   {{"cap", "int"}},                  ReturnTypeInfo::None()},
            {"[T]", "slice",     {{"start", "int"}, {"len", "int"}}, ReturnTypeInfo::Generic(0, "[T]")},
            // Io / Path 方法不再硬编码，由 builtins/*.aurai 加载

            // --- channel<T> 方法 ---
            // N-26（2026-12-23）：receive() 返回 Optional<T>（与 sync.Channel 对齐）——
            //   未关闭且空挂起；关闭且空立即 none()；关闭但缓冲非空继续 some(value)。
            {"channel", "send",    {{"value", "T"}},  ReturnTypeInfo::None()},
            {"channel", "receive", {},                  ReturnTypeInfo::Optional("T")},
            {"channel", "close",   {},                  ReturnTypeInfo::None()},

            // --- RWMutex 方法：r()/w() 返回锁视图（无参数）---
            {"RWMutex", "r", {}, ReturnTypeInfo::Named("RWMutexReadView")},
            {"RWMutex", "w", {}, ReturnTypeInfo::Named("RWMutexWriteView")},

            // --- sync.Channel<T> 方法（Aura 暴露名；C++ Runtime: ThreadChannel<T>）---
            // send(v: T)：满时阻塞；关闭后 send 抛 RuntimeError
            {"sync.Channel", "send",    {{"v", "T"}},  ReturnTypeInfo::None()},
            // receive()：空时阻塞；关闭且空时返回 None（Optional<T>）
            {"sync.Channel", "receive", {},             ReturnTypeInfo::Optional("T")},
            {"sync.Channel", "close",   {},             ReturnTypeInfo::None()},
            {"sync.Channel", "is_done", {},             ReturnTypeInfo::Named("bool")},

            // --- Optional<T> 方法 ---
            {"Optional", "is_none", {}, ReturnTypeInfo::Named("bool")},
            {"Optional", "unwrap",  {}, ReturnTypeInfo::Generic(0, "T")},

            // --- feature-21 P8 阶段 3（D3/D6）：enum 变体句柄视图 ---
            // 与 builtins/reflect.aurai 的同名声明**同源**（`.aurai` 也会登记一遍；本处硬编码
            //   保证「未 import reflect 也能在 Sema 查表」并锁死 C++ 桥接签名）。
            // `value()` 返回 `Optional<Any>`（Any 已由阶段 2 登记为值类型）。
            {"VariantSpec", "name",  {}, ReturnTypeInfo::Named("string")},
            {"VariantSpec", "tag",   {}, ReturnTypeInfo::Named("int")},
            {"VariantSpec", "value", {}, ReturnTypeInfo::Optional("Any")},
            {"Type",        "variants", {}, ReturnTypeInfo::Named("[VariantSpec]")},
        };

        // ============================================================
        // 全局函数（始终 C++ 硬编码）
        // ============================================================
        functions_ = {
            {"range", {{"end", "int"}},                                      ReturnTypeInfo::Iterator("int")},
            {"range", {{"start", "int"}, {"end", "int"}},                    ReturnTypeInfo::Iterator("int")},
            {"range", {{"start", "int"}, {"end", "int"}, {"step", "int"}},   ReturnTypeInfo::Iterator("int")},
            // Optional 构造：some(v) 返回 Optional<T>（T 从实参推导，inferCall 特判）；none() 返回 Optional（元素类型调用点推断）
            {"some", {{"v", "T"}}, ReturnTypeInfo::None()},
            {"none", {},           ReturnTypeInfo::None()},
            // path.new / path.join 不再硬编码，由 builtins/path.aurai 按需加载
            // channel 构造函数
            {"channel", {{"cap", "int"}},  ReturnTypeInfo::Named("channel")},
            // sync.Mutex 构造函数（无参数，返回 Mutex*）
            {"sync.Mutex", {}, ReturnTypeInfo::Named("Mutex")},
            // v1.1: sync.RWMutex / sync.Once 构造函数
            {"sync.RWMutex", {}, ReturnTypeInfo::Named("RWMutex")},
            {"sync.Once",    {}, ReturnTypeInfo::Named("Once")},
            // sync.Channel 构造函数（带 cap 参数）
            {"sync.Channel", {{"cap", "int"}}, ReturnTypeInfo::Named("sync.Channel")},
            // sync.Channel 无参构造（cap=0，视为 cap=1，近似无缓冲）
            {"sync.Channel", {},                ReturnTypeInfo::Named("sync.Channel")},
            // GC 内建函数已迁移至 builtin.aurai（gc_force/gc_stats）
            // int/float/str 转换函数亦在 builtin.aurai（CodeGen 映射 C++ 关键字）
        };
    }

    std::unordered_map<std::string, BuiltinTypeInfo> types_;
    std::vector<BuiltinMethod>                       methods_;
    std::vector<BuiltinGlobalFn>                     functions_;
    std::set<std::string>                            loadedAurai_;  // 已加载的 .aurai 文件名
    // 内置接口声明（interfaces.aurai），由 SemAnalyzer 注册为符号表 Interface 条目
    std::vector<std::unique_ptr<InterfaceDecl>>      auraiInterfaces_;
    // feature-24 批 5：内置 `.aurai` 的 `#type` 声明（MetaTypeDecl 克隆，按加载序）
    std::vector<std::unique_ptr<MetaTypeDecl>>       auraiMetaTypes_;
    // feature-24 批 7（D4）：按 .aurai 模块保留声明序列（供 builtin 伪模块 decls/summary）
    std::map<std::string, AuraiModuleDecls>          auraiModules_;

    // ============================================================
    // AuraiLoader 辅助
    // ============================================================
    static std::string typeExprToName(const TypeExpr* t) {
        if (!t) return "";
        if (auto* nt = dynamic_cast<const NamedType*>(t)) return nt->name;
        if (auto* gt = dynamic_cast<const GenericTypeRef*>(t)) return gt->name;
        if (auto* lt = dynamic_cast<const ListType*>(t)) {
            std::string inner = typeExprToName(lt->elementType.get());
            return "[" + inner + "]";
        }
        return "";
    }

    static ReturnTypeInfo extractReturnType(const TypeExpr* t) {
        if (!t) return ReturnTypeInfo::None();
        if (auto* nt = dynamic_cast<const NamedType*>(t)) {
            // feature-21 Phase 5（P5-7）：aurai 的 `Optional<X>` 返回类型必须保留元素实参
            // （`reflect.type -> Optional<Type>`）。旧实现只取基名 "Optional" ⇒
            // semTypeFromBuiltinReturn 拿不到元素、CodeGen 退化成 BuiltinRegistry 的
            // `aura_rt::Optional*`（缺模板实参，坏 C++）。typeName 复用 Optional 元素槽。
            if (nt->name == "Optional" && nt->typeArgs.size() == 1)
                return ReturnTypeInfo::Optional(typeExprToName(nt->typeArgs[0].get()));
            return ReturnTypeInfo::Named(nt->name);
        }
        if (auto* lt = dynamic_cast<const ListType*>(t)) {
            std::string inner = typeExprToName(lt->elementType.get());
            return ReturnTypeInfo::Named("[" + inner + "]");
        }
        return ReturnTypeInfo::None();
    }
};

// ============================================================
// 单点谓词：「该名字是 registry 注册的**内置具体（非泛型）类型**」
//
// 为什么需要它（bug-136）：`Io` / `Path` / `Mutex` / `VariantSpec` 等内置类型在 Sema 里的
//   类型对象是 `GenericSemType{name, resolvedName=""}`（唯一产生点
//   `SemTypeUtils.cpp:114-118` 的 `BuiltinPrim::Other` 分支）—— 与「真·未绑定泛型参数」
//   （`SemTypeUtils.cpp:467-471`）**形态完全相同**，下游只能靠名字区分。
//   本谓词是该事实的**唯一真源**：Sema / CodeGen 的消费点必须调用它，
//   不得再手写名单（feature-15「single-point predicates」原则）。
//
// 判据与 `TypeResolution.cpp:250-251` 的既有口径一致：只认 `BuiltinPrim::Other`。
//   基础类型（int/float/bool/string）走 `PrimSemType`、`None` 走 `NoneSemType`、
//   `Any`/`Callable` 有专属载体（`AnySemType`/`CallableSemType`），都不会进
//   `GenericSemType` 分支 ⇒ 若把判据放宽成 `findType(name) != nullptr`，
//   「内置具体具名类型」的语义就不精确了（未来容易误用）。
// ============================================================
inline bool isBuiltinConcreteTypeName(const std::string& name) {
    const BuiltinTypeInfo* ti = BuiltinRegistry::get().findType(name);
    return ti != nullptr && ti->primKind == BuiltinPrim::Other;
}

} // namespace Aura

#include "Sema/SemAnalyzer.h"
#include <functional>
#include <algorithm>

namespace Aura {

// ============================================================
// 联合变体 GC 安全性判定（P0 防崩，见 plan/联合类型GC安全问题.md §4.1）
// 返回 true → 该变体不能放进 std::variant（内部 GC 指针对 GC 不可见）。
// 注意：与 CodeGen isHeapSemType（ExprGen.cpp）判定目的不同——
// isHeapSemType 判"该值是否为 GC 堆对象、需要 GcRootHandle 包装"（function/接口为 false）；
// 本函数判"该值放 std::variant 内部是否 GC 可达"（闭包可捕获 GC 指针、接口对象可持
// 堆字段，而 variant 内部存储对 GC 不可见）→ function/接口返回 true。结论相反是正确的。
// 当前仅用于 P3a 折叠判定（`T | None` 中另一变体为堆类型才折叠为 Optional）。
// ============================================================
bool SemAnalyzer::unionVariantGcUnsafe(const SemType& t) {
    if (auto* p = dynamic_cast<const PrimSemType*>(&t))
        return p->kind == PrimSemType::String;
    if (dynamic_cast<const NoneSemType*>(&t))  return false;
    if (dynamic_cast<const ErrorSemType*>(&t)) return false;
    if (dynamic_cast<const ListSemType*>(&t))  return true;    // Array<T>* 堆
    if (dynamic_cast<const OptionalSemType*>(&t)) return true; // Optional<T>* 堆
    if (dynamic_cast<const RecordSemType*>(&t))   return true; // 用户 record → Name* 堆对象
    if (dynamic_cast<const FuncSemType*>(&t))     return true; // std::function 捕获 GC 指针，GC 不可见
    // 接口视图（值视图 { 方法Fn, self }）：P1-2 Option B 不折叠，走 Variant 路径
    // （与 Iterator<T>|None 一致）。Variant 对接口视图变体由 descForI is_iface_view_v
    // 子偏移（storage_ + offsetof(T,self)）+ ViewRoot 保护，GC 安全（见 variant.h:74-78）。
    if (dynamic_cast<const InterfaceSemType*>(&t)) return false;
    if (auto* u = dynamic_cast<const UnionSemType*>(&t))
        for (auto& v : u->variants)
            if (v && unionVariantGcUnsafe(*v)) return true;
    if (dynamic_cast<const GenericSemType*>(&t)) return false; // 未实例化放行，实例化时二次检查（P3c）
    return true;
}

// ============================================================
// 变体能否安全存入 aura_rt::Variant<T...> storage_（P3b 收窄后的声明期 P0 判定，
// 2026-09-05 bug-65 从 TypeResolver.cpp 匿名 static 提升为公共成员——P3c
// （substitute 泛型实例化二次检查，GenericSubstitution.cpp）须与声明期 P0 复用
// 同一判定，避免泛型/非泛型形态行为分叉）：
// 仅 function（std::function 值对象非指针，descForI 不可追踪）、嵌套 union
// （未扁平化）不可存；其余含堆变体（string/record/list/optional/接口视图）已由
// aura_rt::Variant 支持——descForI 按 is_pointer_v 扫描激活变体指针、
// is_iface_view_v 按 self 子偏移扫描 + ViewRoot 保护（variant.h L57-74）。
// ============================================================
bool SemAnalyzer::variantStorageUnsafe(const SemType& t) {
    if (dynamic_cast<const FuncSemType*>(&t))     return true;
    if (dynamic_cast<const UnionSemType*>(&t))    return true;
    // 内置 Iterator（GenericSemType "Iterator"）联合变体：P0.4 起编译期拦截；
    // B+W 值视图化后 descForI is_iface_view_v 子偏移 + 装箱/match ViewRoot 保护
    // 已使其 GC 安全（2026-08-10 评估放开，见 plan/评估放开内置Iterator联合变体拦截实施方案.md）。
    return false;
}

// ============================================================
// 辅助：遍历 TypeExpr 树，对每个泛型类型引用回调 fn(name)
// （统一 collectGenericRefs / registerGenericParams 的 6 分支遍历）
// ============================================================
void SemAnalyzer::forEachGenericRef(const TypeExpr& type,
                                    const std::function<void(const std::string&)>& fn) {
    if (auto* g = dynamic_cast<const GenericTypeRef*>(&type)) { fn(g->name); return; }
    if (auto* n = dynamic_cast<const NamedType*>(&type)) {
        for (auto& arg : n->typeArgs)
            if (arg) forEachGenericRef(*arg, fn);
        return;
    }
    if (auto* l = dynamic_cast<const ListType*>(&type)) {
        if (l->elementType) forEachGenericRef(*l->elementType, fn);
        return;
    }
    if (auto* r = dynamic_cast<const RecordType*>(&type)) {
        for (auto& f : r->fields)
            if (f.type) forEachGenericRef(*f.type, fn);
        return;
    }
    if (auto* u = dynamic_cast<const UnionType*>(&type)) {
        for (auto& v : u->types)
            if (v) forEachGenericRef(*v, fn);
        return;
    }
    if (auto* fnT = dynamic_cast<const FunctionType*>(&type)) {
        for (auto& p : fnT->paramTypes)
            if (p) forEachGenericRef(*p, fn);
        if (fnT->returnType) forEachGenericRef(*fnT->returnType, fn);
    }
    if (auto* tp = dynamic_cast<const TupleTypeExpr*>(&type)) {
        for (auto& e : tp->elementTypes)
            if (e) forEachGenericRef(*e, fn);
    }
}

// 注册 TypeExpr 中所有泛型引用为 GenericParam 符号（checkFunBody/checkMethodBody 复用）
void SemAnalyzer::registerTypeGenerics(SymbolTable& symtab, const TypeExpr& type) {
    forEachGenericRef(type, [&](const std::string& g) {
        Symbol sym;
        sym.kind = SymKind::GenericParam;
        sym.name = g;
        symtab.define(std::move(sym));
    });
}

// M5 + bug-07：注册 FunctionType 中的"裸泛型名"（未声明的 NamedType）为 GenericParam。
// 直接写泛型函数类型（`fun makeU() -> fun(U) -> U` 返回 / `f: fun(U) -> U` 参数）时，
// T/U 是裸 NamedType（解析器仅将 <T> 尖括号形式解析为 GenericTypeRef）；forEachGenericRef
// 对 NamedType 只遍历 typeArgs、不收集裸名 → resolveType 报 undefined type 'U'。此处仿
// registerTypeGenerics 在类型解析前注册：仅注册"未声明（非 builtin、非 TypeAlias/Interface/
// GenericParam）且无实参的裸类型名"，已声明类型名（如 Point）不受影响。对已注册的
// GenericParam（接口泛型 T）跳过（幂等，防遮蔽）。
void SemAnalyzer::registerFuncTypeGenerics(SymbolTable& symtab, const TypeExpr& type) {
    auto visit = [&](const TypeExpr* t, auto&& self) -> void {
        if (!t) return;
        if (auto* fn = dynamic_cast<const FunctionType*>(t)) {
            for (auto& p : fn->paramTypes)
                if (p) self(p.get(), self);
            self(fn->returnType.get(), self);
            return;
        }
        if (auto* n = dynamic_cast<const NamedType*>(t)) {
            // 带实参的命名类型（Mapper<T,U>/Tree<int>）→ 递归实参中的裸泛型
            if (!n->typeArgs.empty()) {
                for (auto& a : n->typeArgs)
                    if (a) self(a.get(), self);
                return;
            }
            // 命名空间限定（sync.Mutex 等）不可能是隐式泛型
            if (!n->namespacePrefix.empty()) return;
            // 内置类型名（int/float/string/None/Io/...）非泛型
            if (BuiltinRegistry::get().findType(n->name)) return;
            // 已声明为类型/接口/泛型参数 → 不重复注册（已声明类型按原样解析）
            auto* sym = symtab.lookup(n->name);
            if (sym && (sym->kind == SymKind::TypeAlias || sym->kind == SymKind::Interface
                        || sym->kind == SymKind::GenericParam))
                return;
            Symbol tp;
            tp.kind = SymKind::GenericParam;
            tp.name = n->name;
            symtab.define(std::move(tp));
            return;
        }
        if (auto* l = dynamic_cast<const ListType*>(t)) {
            self(l->elementType.get(), self);
            return;
        }
        if (auto* u = dynamic_cast<const UnionType*>(t)) {
            for (auto& v : u->types)
                if (v) self(v.get(), self);
            return;
        }
        if (auto* r = dynamic_cast<const RecordType*>(t)) {
            for (auto& f : r->fields)
                if (f.type) self(f.type.get(), self);
            return;
        }
        if (auto* tp = dynamic_cast<const TupleTypeExpr*>(t)) {
            for (auto& e : tp->elementTypes)
                if (e) self(e.get(), self);
            return;
        }
    };
    // 仅当返回类型是 FunctionType（泛型函数类型）时才遍历其内部裸泛型并隐式注册；
    // 裸 NamedType 顶层返回（`fun bad() -> T`）不隐式引入（UnintroducedTInReturnRejected
    // 回归：未引入的 T 必须保持 undefined 报错）
    if (dynamic_cast<const FunctionType*>(&type))
        visit(&type, visit);
}

// ============================================================
// 第 1 遍：声明顶层符号
// ============================================================

// receiverType 规范名：查符号表 RecordSemType.canonicalName（与 isAssignable 查询一致）
std::string SemAnalyzer::recordTypeKey(const std::string& receiverType) const {
    auto* sym = symtab_.lookup(receiverType);
    if (sym && sym->kind == SymKind::TypeAlias && sym->type) {
        if (auto* rec = dynamic_cast<const RecordSemType*>(sym->type.get()))
            return rec->canonicalName;   // 空 = 匿名 record（无法实现接口）
        // enum（§4.4-④）：键 = 类型名。
        // 🔴 不改此处 ⇒ buildTypeMethods（:187 if (key.empty()) continue;）继续跳过、
        //    findRecordMethod 查不到 ⇒ enum 方法 / impl / 跨模块方法导出【全线静默失效】
        if (auto* en = dynamic_cast<const EnumSemType*>(sym->type.get())) {
            // 批 11-FIX：导入 enum 的 declModule 带模块限定（非别名 nsName / 别名 alias）——
            //   方法表/impl 键须带同一限定，否则本地同名 enum 的方法会按裸 canonicalName
            //   串到导入值上（identity 泄漏）。本模块 enum declModule 空 ⇒ 仍裸名。
            if (!en->declModule.empty() && en->canonicalName.find("::") == std::string::npos)
                return en->declModule + "::" + en->canonicalName;
            return en->canonicalName;
        }
    }
    return "";   // 非 record 接收者（v1 接口仅支持 record 实现）
}

// E3（批 E / CT_R3 §5.3，裁定 ③(b)）：receiverType 解析到底层 record/enum 的**导入类型**
//   定义名时返回该名；本地类型（含本地别名、本地泛型、本地遮蔽同名导入类型）或非 record/enum
//   receiver（未知类型、接口 —— recordTypeKey 返回 ""）返回 ""。
//   定义名 = `recordTypeKey` 返回的 canonicalName 剥掉别名 import 的 `alias::` 前缀
//   与泛型实参（`alias::Box<T>` → `Box`），再与本模块本地 TypeDecl 名集合比对。
//   这是 E3 判据的**单一来源**（declareDecl 防构造器覆盖 + buildTypeMethods 报诊断共用）。
std::string SemAnalyzer::importedReceiverDefName(const std::string& receiverType) const {
    if (receiverType.empty()) return "";
    std::string defName = recordTypeKey(receiverType);
    if (defName.empty()) return "";
    if (auto sc = defName.rfind("::"); sc != std::string::npos)
        defName = defName.substr(sc + 2);
    if (auto lt = defName.find('<'); lt != std::string::npos)
        defName = defName.substr(0, lt);
    if (defName.empty() || localTypeDeclNames_.contains(defName)) return "";
    return defName;
}

// 构建 receiverType → 方法签名映射（接口结构匹配数据源）
void SemAnalyzer::buildTypeMethods(const Program& program) {
    typeMethods_.clear();
    // bug-194（批 12）：`recordMethodNames_` **不再 clear** —— 它是一张**纯累积**的查重表，
    //   跨模块已存在的方法名由 `importExports` 在 **analyze 之前**注入（见 SemAnalyzer.cpp
    //   的 `for (auto& [key, sigs] : exports.methods)` 循环），这里一清就把导入名全丢了
    //   ⇒ 主模块给导入类型再声明同名方法时 Sema 静默，漏到 g++
    //     `definition of 'int32_t aura_mod_xlib::Pair::dup()' is not in namespace enclosing
    //      'aura_mod_xlib::Pair' [-fpermissive]`
    //   —— 那条错比「重名」晦涩得多，用户根本猜不到病因。
    //
    // ⚠️ 与 `recordImplIfaces_`（本文件 :258-261）**完全同款**的既有设计：
    //   「**不 clear** + 依赖 importExports 在 analyze 前注入」。
    //   前提是「**每模块一个 SemAnalyzer 实例、analyze 只调用一次**」——
    //   该前提由 main.cpp:553-575 的 runSemaModule 保证（每模块 make_unique + 单次 analyze）。
    //   ⇒ 不存在「同一模块被 analyze 两次 ⇒ 自己和自己重名误报」的路径。
    // ⚠️ 与 `typeMethods_` 的 clear **不同**：后者只装本模块声明、供接口结构匹配，
    //   跨模块的方法签名走 `importedMethods_`（另有 findRecordMethod 的回退链），清了才对。
    for (auto& d : program.decls) {
        if (isComptimeDecl(*d)) continue;   // feature-21：`#` 接收者方法不进接口结构匹配数据
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            // ============================================================
            // E3（批 E / CT_R3 §5.3，裁定 ③(b)）：**不能给导入类型定义裸方法 / 构造函数**。
            //   · 裸方法 `fun (self P) bump()`：Sema 放行后 CodeGen 把方法当成员函数发射进
            //     **别的模块**的 struct ⇒ `aura_mod_lib::P* aura_mod_lib::P::bump()` ⇒ g++
            //     `is not in namespace enclosing 'aura_mod_lib::P'` + `P has no member 'bump'`（坏 C++）。
            //   · 构造函数 `fun (self P) P(...)`（bug-211）：Sema 放行后 `Scope::define`
            //     （SymbolTable.cpp:17-24）把**导入符号原有的构造器签名覆盖掉**（e3k 实测
            //     `Q(7)` 变成 `expects 2 arguments`），CodeGen 又在**本模块命名空间**发射
            //     未限定的 `P* P_ctor(...)` / `gc_alloc<P>` ⇒ g++ `'P' does not name a type`。
            //   裁定：扩展方法/给导入类型加构造函数都是语言特性，需独立设计 ⇒ 先 Sema
            //   明确拒绝、文案指向归属模块（e3f/e3k 修后出本条、不再落到 g++）。
            //   判据（实读口径）：见本文件 importedReceiverDefName —— receiver 解析到底层
            //   record / enum 的**定义名**（canonicalName 剥掉别名 import 的 `alias::` 前缀
            //   与泛型实参），不在本模块本地 TypeDecl 名集合（`localTypeDeclNames_`）里
            //   ⇒ 该类型来自 import。这样同时盖住「本地类型别名指向导入 record/enum」的
            //   形态（实测探针 `e3h.aura`/`e3i.aura`：`type MyP = P` / `type MyColor = Color`
            //   后定义方法同样生成坏 C++）；而本地 record/enum（含本地别名、本地泛型）在
            //   TypeDecl 集合里有定义名 ⇒ 放行。
            //   🔴 不能只用 `recvSym->isImported`：本地 `type P = { ... }` 遮蔽同名导入类型
            //     时（实测 `e3j.aura` 合法可跑），导入符号被就地改写成本地类型但 isImported
            //     残留 true ⇒ 误杀本地 record 方法。
            //   🔴 只放行「**导入 record** + 本地 `impl`」这一种接口适配器方法
            //     （`m->implInterface` 非空）：`fun (self P impl I)` 是既有合法跨模块形态
            //     （bug-171，发射成本模块适配器 `PDesc::describeImpl(aura_mod_lib::P*)`，
            //     不会往 P 里塞成员；实测 `e3c.aura` 实跑 `p=5`）。
            //     ⚠️ **导入 enum** 的 impl 方法不放行（bug-212，E5 收尾）：enum 没有跨模块
            //     适配器路径，`fun (self Color impl Stringer)` 同样生成坏 C++（e5k）⇒ 同判据
            //     拒绝（含内置 Stringer）；见下方 else 分支。
            //   🔴 只拒**本模块的声明**：导入构造器的**调用**（别名 `a.C(7)` / 非别名
            //     `Q(7)`）不走这边（program.decls 无导入模块声明），零影响（e3n/e3o 探针验证）。
            //   ⚠️ 放在 `m->isConstructor` 早退**之前**（构造函数此前跳过全部接收者校验）；
            //     接口 receiver 的 `recordTypeKey` 返回 ""（接口符号 type 为空）⇒ 自然落到
            //     下方 bug-196「不能给接口定义方法」诊断，不叠加；未知 receiver 同理留给
            //     bug-195。位置也在 bug-199/197 之前：导入泛型类型即便实参写法有误，根本
            //     病因仍是「不能给导入类型定义方法」，同一源码只报一条。
            //   ⚠️ bug-211（构造函数）另在 declareDecl 里拦截「并入导入符号」这一步：否则
            //     `Scope::define` 的 ctor 合并会先把导入构造器签名覆盖掉 ⇒ e3k 的调用点
            //     `Q(7)` 会连带误报 `expects 2 arguments`（见 DeclChecker.cpp 的 MethodDecl
            //     分支注释）。
            // ============================================================
            if (m->isConstructor || m->implInterface.empty()) {
                const std::string importedType = importedReceiverDefName(m->receiverType);
                if (!importedType.empty()) {
                    error(*m, std::string(m->isConstructor ? "cannot define a constructor"
                                                             : "cannot define a method")
                              + " on an imported type '" + importedType
                              + "'; define it in the type's own module");
                    continue;
                }
            } else {
                // ============================================================
                // bug-212（E5 收尾，Lead 裁定方向 A）：**导入 enum 的 impl 方法同 E3 判据拒绝**。
                //   E3 的 `implInterface` 放行原本只给「导入 record + 本地 impl」的合法跨模块
                //   形态（bug-171：发射本模块适配器 `PDesc::describeImpl(aura_mod_lib::P*)`，
                //   e3c 实测 `p=5`）；**导入 enum 没有跨模块适配器路径** ⇒ CodeGen 往
                //   `aura_mod_e5lib::Color` 上塞成员/适配器 owner 错位 ⇒ g++ 坏 C++
                //   （e5k 实测：`'const struct aura_mod_e5lib::Color' has no member named
                //   'to_string'` + `cannot convert 'aura_mod_e5lib::Color' to
                //   'aura_mod_e5k::Color*'`）。含内置 Stringer（e5k）一视同仁拒绝。
                //   判据与文案**沿用 E3**（importedReceiverDefName，不造第二套）。
                //   ⚠️ 此处只报诊断、**不 continue**：E3 裸方法的 continue 会丢方法注册
                //   ⇒ 调用点 E013 级联；Lead 要求 e5k = 1 条 E3 文案（其 `Color.Red.to_string()`
                //   直调不得级联），故方法仍登记进 typeMethods_（编译已红，不影响 CodeGen）。
                //   ⚠️ E5 判据对「导入 enum」跳过（已由本条覆盖）⇒ e5l 只报 1 条（E3 文案）。
                // ============================================================
                const Symbol* recvSymE3 = symtab_.lookup(m->receiverType);
                const bool recvIsEnum = recvSymE3 && recvSymE3->kind == SymKind::TypeAlias
                    && recvSymE3->type
                    && dynamic_cast<const EnumSemType*>(recvSymE3->type.get()) != nullptr;
                if (recvIsEnum) {
                    const std::string importedType = importedReceiverDefName(m->receiverType);
                    if (!importedType.empty()) {
                        error(*m, "cannot define a method on an imported type '" + importedType
                                  + "'; define it in the type's own module");
                    }
                }
            }
            if (m->isConstructor || m->receiverType.empty()) continue;
            // ============================================================
            // bug-195（批 13）：receiver 类型的**存在性**校验。
            //
            // 病因：`declareDecl` 的方法分支只登记裸名、**从不解析 `receiverType`**，而
            //   `recordTypeKey()` 找不到时返回 "" 然后 `if (key.empty()) continue;` **静默跳过**
            //   ⇒ `fun (self NoSuchType) m()` 一路生成 C++ 字面类型名，g++ 才炸：
            //     `'struct ...::__mv_0' has no member named 'cap_recv'`
            //     `'X' does not name a type` / `__mat_recv was not declared`
            //   —— 用户完全猜不到病因。
            //
            // 🔴 **判据不能写成「recordTypeKey 返回空就报」**：合法的**泛型 receiver**
            //   （`fun (self Box<T>) make`、`fun (self Pair<A, B>) Pair(...)`）天然让
            //   `lookup("Box<T>")` 失败 ⇒ 会大面积误伤（存量单测/example 里就有四处）。
            //   ⇒ 正确判据 = **剥掉类型实参、只查基础名**（`Box<T>` → `Box`）。
            //
            // 🔴 **也不能用「本模块里是否声明过同名类型」的静态判断**：同一个 `Pair`
            //   在**无 alias** 导入下裸名可见（不该报）、在 **alias** 导入下不可见（该报）
            //   ⇒ 必须走 `symtab_.lookup` 的**真实可见性**（由 `importExports` 决定）。
            //
            // 三条放行面：
            //   ① `symtab_.lookup(base)` 命中 —— 本模块声明 / 跨模块无 alias 导入的类型或接口；
            //   ② 内置接口（`Stringer` / `Comparable` / `Iterator` …）：它们不进 `symtab_`
            //      （只在 `BuiltinRegistry::auraiInterfaces()`），漏了这条会误报；
            //   ③ receiver 为空 ⇒ 上面的 `continue` 已提前挡掉。
            // ⚠️ 命中失败时 `continue`（不报重名、不进 typeMethods_）—— 一条源码只报**一条**
            //   最恰当的诊断（与 bug-194 的 duplicate 不叠加；alias 场景从此报本条，
            //   而不再是「重名」或漏到 g++）。
            // ============================================================
            const std::string recvBase = [&m] {
                const auto lt = m->receiverType.find('<');
                return lt == std::string::npos ? m->receiverType
                                               : m->receiverType.substr(0, lt);
            }();
            bool recvKnown = !recvBase.empty() && symtab_.lookup(recvBase) != nullptr;
            bool recvBuiltinIface = false;     // 批 15（bug-196）：兜底命中的是内置接口视图名
            if (!recvKnown) {
                // ② 内置接口视图名（Stringer / Comparable / Iterator …）不是 symtab_ 符号
                for (auto& bi : BuiltinRegistry::get().auraiInterfaces()) {
                    if (bi->name == recvBase) { recvKnown = true; recvBuiltinIface = true; break; }
                }
            }
            if (!recvKnown) {
                error(*m, "unknown receiver type '" + m->receiverType
                          + "' in method declaration; declare the type or fix the import");
                continue;
            }
            // ============================================================
            // 批 15（bug-196 / bug-197）：receiver 的两种**非法形态**。
            //   批 13 的存在性校验对它们是**放行**的（前者走内置接口兜底、后者基础名命中），
            //   但流到 CodeGen 必炸：
            //     · bug-196 `fun (self Stringer) describe()`
            //         ⇒ `aura_rt::GcString* Stringer::describe()` —— 缺 `aura_rt::` 限定，
            //           且接收者被当 GC 指针 `static_cast<aura_rt::Stringer>(GcObject*)`（值视图不对）
            //     · bug-197 `fun (self Stack<int>) peekInt()`
            //         ⇒ `template<typename int>` —— CodeGen 把实参名当模板形参名
            //   ⇒ 语义上都不应支持，按**拒绝 + 精确诊断**（简报路线 A）：
            //     · 接口是抽象类型，默认方法体写在 `interface { ... }` **内部**，
            //       外部的 `fun (self I) m()` 没有对应语义（接口不是一等实现）；
            //     · 泛型方法应写 `Stack<T>`；给某个特化单独定义方法，Aura 无此设计
            //       （C++ 的模板特化成员是另一套机制，CodeGen 也没这条路）。
            //   ⚠️ 顺序：必须放在 `recordTypeKey` / 重名检查**之前**并 `continue` ⇒
            //     一条源码只报最贴切的一条（不与 duplicate / 泛型路径叠加）。
            //   📋 §2.1 全仓扫描（test/example/builtins/scripts，按 TEST 块粒度判名字归属，
            //     避免不同用例复用同名 P/Box）：
            //       接口作 receiver 仅 2 处 —— `scripts/_tmp/b13/{boundary5,recv_builtin_iface}.aura`，
            //         两者都是批 13 的探针，**无既有合法用例**；
            //       `fun (self <接口名> impl J)` 0 处；
            //       泛型 receiver 的实参全部是声明形参（Box<T>/Box<A>/Pair<A,B>/ListBox<T>…），
            //         唯一具体类型形态就是 bug-197 的探针 `Stack<int>`。
            // ============================================================
            const Symbol* recvSym = symtab_.lookup(recvBase);
            // ---- bug-196：接口作 receiver（用户接口看 SymKind，内置接口看兜底命中）----
            if ((recvSym && recvSym->kind == SymKind::Interface) || recvBuiltinIface) {
                error(*m, "cannot define a method on interface '" + recvBase
                          + "'; declare it inside the interface as a default method instead");
                continue;
            }
            // ---- bug-199（批 17）：泛型类型的方法**省略**了 receiver 实参 ----
            //   `type Pair<A, B>` + `fun (self Pair) plain()` ⇒ 修前 Sema 零诊断，
            //   CodeGen 生成缺模板实参的 `Pair::plain()` ⇒ g++ 13+ 条。
            //   与 bug-197 严格区分（两条**互不吞并**、各报一条）：
            //     · 实参**一个都没写** ⇒ 本条（199）
            //     · 实参非空但含非形参名 ⇒ 197
            //   判定顺序写死：196（接口）→ 199（为空）→ 197（有错名）。
            //   文案必须给出正确写法（用户 99% 只是漏了尖括号，与 bug-198 同一取向）。
            //   ⚠️ 形参表拿不到（内置 `channel<T>` 之类，`Symbol::typeParams` 为空）⇒ 保守不报，
            //     延续批 15「形参表拿不到就放行」的铁律。
            if (m->receiverTypeArgs.empty() && recvSym && !recvSym->typeParams.empty()) {
                std::string paramList;
                for (std::size_t k = 0; k < recvSym->typeParams.size(); ++k) {
                    if (k) paramList += ", ";
                    paramList += recvSym->typeParams[k];
                }
                error(*m, "method receiver '" + recvBase + "' is generic; specify its type "
                          "parameters explicitly (e.g. 'fun (self " + recvBase + "<"
                          + paramList + ">) ...')");
                continue;
            }
            // ---- bug-197：泛型**实例化**作 receiver ----
            // `receiverType` 是裸名（Parser 只存 `recvType.lexeme`），实参名单独在
            // `receiverTypeArgs`（Parser 只收 Identifier ⇒ 嵌套实参 `Stack<Array<int>>`
            // 在 Parser 阶段就报 "expected '>' after type parameters"，到不了这里）。
            // 判据：每个实参名必须是该接收者**类型声明的形参**（`Symbol::typeParams`）。
            // 形参表拿不到（内置类型如 `channel<T>` 的符号无 typeParams）⇒ 无法判定，保守放行。
            if (!m->receiverTypeArgs.empty() && recvSym && !recvSym->typeParams.empty()) {
                std::string badArg;
                for (const auto& a : m->receiverTypeArgs) {
                    bool isParam = false;
                    for (const auto& tp : recvSym->typeParams)
                        if (tp == a) { isParam = true; break; }
                    if (!isParam) { badArg = a; break; }
                }
                if (!badArg.empty()) {
                    std::string paramList;
                    for (std::size_t k = 0; k < recvSym->typeParams.size(); ++k) {
                        if (k) paramList += ", ";
                        paramList += recvSym->typeParams[k];
                    }
                    error(*m, "method receiver must be a generic type declaration ('"
                              + recvBase + "<" + paramList + ">'), not an instantiation ('"
                              + recvBase + "<" + badArg + ">')");
                    continue;
                }
            }
            std::string key = recordTypeKey(m->receiverType);
            if (key.empty()) continue;
            // ============================================================
            // 批 8 T4（L3）：同一 receiver 上同一方法名声明两次 ⇒ 报诊断。
            //   bug-182（批 5）给 let/const/fun 加了同层重名检查，方法位**刻意跳过**
            //   （那时理由是「方法符号按裸名登记，不同 receiver 同名合法」）—— 但真正的
            //   「同一 receiver 两个同名方法」因此查不出来，一路生成坏 C++。
            //   判据见 SemAnalyzer.h 里 recordMethodNames_ 的长注释：
            //   · 键用 recordTypeKey 规范名（跨模块/泛型实例化后仍同一键）；
            //   · 不同 receiver 同名照旧合法（表按 receiver 分隔）；
            //   · 方法不支持重载 ⇒ 同名不同参数也报（两者共用一个方法名槽，后者静默失效）。
            //   落点选在 buildTypeMethods 而不是 declareDecl：这里跑在**第 1 遍末尾**，
            //   所有类型都已声明 ⇒ recordTypeKey 一定拿得到规范名（declareDecl 是在
            //   第一遍中途逐个走的，那时本文件后面的类型可能还没占位）。
            // ============================================================
            if (!recordMethodNames_[key].insert(m->name).second) {
                error(*m, "duplicate method '" + m->name + "' on type '" + m->receiverType
                          + "'; a record can declare a method name only once "
                            "(methods do not support overloading)");
            }
            InterfaceSemType::MethodSig sig;
            sig.name = m->name;
            // 签名直接 resolveType 解析（第 1 遍末尾所有类型已声明，resolveType 安全）
            // 注：不从符号表 lookup(m->name) 取——不同 record 的同名方法会取错符号
            // M5：方法返回类型直接写泛型函数类型（`-> fun(U,T) throws -> U`）时，U/T 是
            // 裸 NamedType 全局未注册，需临时 Function scope 提前注册再解析，否则报 undefined
            symtab_.enterScope(ScopeKind::Function);
            if (m->returnType) registerFuncTypeGenerics(symtab_, *m->returnType);
            for (auto& p : m->params) {
                // bug-07：方法参数直接写泛型函数类型（`f: fun(U) -> U`）时 U 是裸
                // NamedType，registerTypeGenerics 不收集；此处仿返回侧提前注册
                if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
                if (p.type) sig.paramTypes.push_back(resolveType(*p.type));
                else        sig.paramTypes.push_back(ErrorSemType::make());
            }
            if (m->returnType) sig.returnType = resolveType(*m->returnType);
            symtab_.exitScope();
            sig.throws = m->throws;
            // 尾部默认参数个数（checkCallArgs 参数数量检查用，C3.1 保证连续）
            for (auto& p : m->params)
                if (p.defaultExpr) ++sig.defaultCount;
            sig.where = m->where.get();   // feature-21 Phase 7：方法 own 的 where 约束
            typeMethods_[key].push_back(std::move(sig));
        }
    }
}

void SemAnalyzer::declareTopLevel(const Program& program) {
    // 内置接口先注册（interfaces.aurai：Stringer/Comparable/Iterator），
    // 用户 decls 可引用内置接口（如 impl Comparable<Point>）
    for (auto& i : BuiltinRegistry::get().auraiInterfaces())
        declareInterface(*i);
    // FC4-7b（N-36）：两遍类型收集（第 1 遍前置）—— 先给所有 TypeDecl（含 enum / 泛型参数）
    //   在符号表登记前向占位（复用 Symbol::forwardPending，不造第二套身份表），再按原
    //   声明顺序解析字段；被后置类型引用的字段先拿 GenericSemType 占位。
    declareTypeForwardDecls(program);
    for (auto& d : program.decls) {
        if (d) declareDecl(*d);
    }
    // FC4-7b（N-36）：第 1 遍解析结束后，对实际消费了前向占位的 TypeDecl 做二次解析
    //   （此时所有类型已注册 → 字段/类型拿到完整 SemType），并封口互引环路中的残留占位。
    //   须在 finalizeInterfaceSignatures（接口签名二次解析）/ buildTypeMethods（按已解析
    //   类型建方法表）之前。
    resolveForwardTypeRefs(program);
    // 接口方法签名二次解析 + 前向引用校验（problem.txt「接口声明中引用后置类型」）：
    // 接口方法签名引用后置 record/别名/泛型 record 时第一遍做前向占位注册，此处
    // 所有类型已声明 → 占位覆盖为完整类型；真 undefined 在此报错。须在
    // buildTypeMethods / verifyImplCompleteness（依赖完整接口方法集）之前。
    finalizeInterfaceSignatures(program);
    // 第 1 遍末尾统一构建 typeMethods_：此时所有 record/interface/方法符号已注册，
    // recordTypeKey 的 resolveType 安全（declareDecl 阶段前向/自引用类型可能未注册）
    buildTypeMethods(program);
    // 显式 impl 收集（第 1 遍末尾，record 类型已全部注册，recordTypeKey 安全）
    // feature-21 P8（B8/6.4）：**不 clear** —— `importExports` 在 `analyze` 之前已把依赖
    //   模块的 impls 注入本表（键 = `alias::recordKey`）。旧代码在此 clear 会把跨模块
    //   impl 关系全部丢弃 ⇒ 导入方 `where { T impl I }` 对依赖模块类型误报。
    //   每模块一个 SemAnalyzer 且 analyze 只调用一次（main.cpp:536-557）⇒ 无需清空。
    for (auto& d : program.decls) {
        if (isComptimeDecl(*d)) continue;   // feature-21：`#` 方法的 impl 不污染 recordImplIfaces_
        if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            if (m->implInterface.empty() || m->receiverType.empty()) continue;
            // feature-24 批 3（A14）：键 = 接收者 SymbolKey；先经 recordTypeKey 取底层规范名
            auto recKey = resolveImplRecordKey(m->receiverType);
            if (!recKey) continue;   // 未知/接口 receiver：由既有诊断路径处理
            auto ifaceKey = resolveTypeKey(m->implInterface);
            // 接口名解析失败 → 回退本地键（名字原文）；不匹配任何已解析接口键 → 视为未实现
            const meta::SymbolKey ik = ifaceKey
                ? *ifaceKey
                : meta::SymbolKey{modulePath_, m->implInterface};
            recordImplIfaces_[*recKey].push_back(ImplRef{ik, m});   // P8：保留 AST 节点
        }
    }
    // 显式 impl 完整性验证：record 声明 impl 接口 → 接口所有非默认方法必须已实现
    verifyImplCompleteness(program);
}

// ============================================================
// FC4-7b（N-36）：类型前向引用 —— 两遍类型收集（复用符号表，不造第二套身份表）
// ------------------------------------------------------------
// 方案选择依据（元数据表评估结论见 scripts/fc4_7_result.md）：
//   · ModuleSummary 只在 Sema 成功之后由 SemAnalyzer 构建（main.cpp 的
//     `if (!diag.hasErrors()) sema.buildSummary(*program)`，builder 直接读 sema.symtab_），
//     不可能在字段解析阶段提供类型名；
//   · DeclSymbols（collectDeclSymbols）是 Sema 之前的 AST 声明索引（只有名字/类别，无
//     已解析的 SemType / 字段事实），且 Sema 的 resolveType 不消费它；
//   ⇒ 采用 (a) 两遍类型收集：第 1 遍前置在现有符号表里给全部 TypeDecl 登记前向占位
//     （Symbol::forwardPending = true，复用 TypeAlias 条目），第 1 遍按声明序解析时被引用
//     的后置类型返回 GenericSemType{name} 占位（不报 undefined）；第 1 遍结束后对真正
//     消费了前向占位的 TypeDecl / 函数/方法/构造器符号做二次解析（此时全部类型已注册 →
//     完整 SemType），互引环路中的回边由 sealForwardPlaceholders 封口为 resolvedName。
// ============================================================

// 第 1 遍前置：为所有顶层 TypeDecl 登记前向占位。
//   · 非 enum 先注册泛型参数 GenericParam（与 declareDecl 旧循环同款）；
//   · record / 别名 / enum 统一占位 TypeAlias{type=ErrorSemType, forwardPending=true}；
//   · 同名已有符号（导入符号/同名重复声明）时 defineGlobal 失败 → 不占位（保持旧遮蔽/
//     报错行为，不覆盖导入符号）。
void SemAnalyzer::declareTypeForwardDecls(const Program& program) {
    for (auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
        auto* t = dynamic_cast<const TypeDecl*>(d.get());
        if (!t) continue;
        const bool isEnum = t->type && dynamic_cast<const EnumTypeExpr*>(t->type.get()) != nullptr;
        if (!isEnum) {
            for (auto& tp : t->typeParams) {
                Symbol tpSym;
                tpSym.kind = SymKind::GenericParam;
                tpSym.name = tp;
                symtab_.defineGlobal(std::move(tpSym));
            }
        }
        Symbol fwd;
        fwd.kind = SymKind::TypeAlias;
        fwd.name = t->name;
        fwd.isPublic = t->isPublic;
        if (!isEnum) {
            fwd.typeParams = t->typeParams;
            fwd.where = t->where.get();
        }
        fwd.type = ErrorSemType::make();
        fwd.forwardPending = true;
        if (symtab_.defineGlobal(std::move(fwd)))
            predeclaredTypeNames_.insert(t->name);
    }
}

// 递归判定：类型树里是否残留「未封口」的前向占位（GenericSemType 且 resolvedName 为空、
// 名字属于本项目预注册的 TypeDecl）。excludeName 非空时忽略该名字（自引用回边）。
bool SemAnalyzer::hasUnsealedForwardPlaceholder(const SemType& t,
                                                const std::string& excludeName) const {
    if (auto* g = dynamic_cast<const GenericSemType*>(&t))
        return g->resolvedName.empty() && predeclaredTypeNames_.contains(g->name)
               && g->name != excludeName;
    if (auto* r = dynamic_cast<const RecordSemType*>(&t)) {
        for (auto& f : r->fields)
            if (f.type && hasUnsealedForwardPlaceholder(*f.type, excludeName)) return true;
        return false;
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&t))
        return l->elementType && hasUnsealedForwardPlaceholder(*l->elementType, excludeName);
    if (auto* u = dynamic_cast<const UnionSemType*>(&t)) {
        for (auto& v : u->variants)
            if (v && hasUnsealedForwardPlaceholder(*v, excludeName)) return true;
        return false;
    }
    if (auto* o = dynamic_cast<const OptionalSemType*>(&t))
        return o->elementType && hasUnsealedForwardPlaceholder(*o->elementType, excludeName);
    if (auto* f = dynamic_cast<const FuncSemType*>(&t)) {
        for (auto& p : f->paramTypes)
            if (p && hasUnsealedForwardPlaceholder(*p, excludeName)) return true;
        return f->returnType && hasUnsealedForwardPlaceholder(*f->returnType, excludeName);
    }
    if (auto* it = dynamic_cast<const IterSemType*>(&t))
        return it->elementType && hasUnsealedForwardPlaceholder(*it->elementType, excludeName);
    if (auto* a = dynamic_cast<const AnySemType*>(&t))
        return a->inner && hasUnsealedForwardPlaceholder(*a->inner, excludeName);
    return false;
}

// 把残留未封口的前向占位封口为目标的 C++ 名（resolvedName）。用于互引环路/克隆深拷贝的
// 回边：CodeGen mapSemType 对带 resolvedName 的 GenericSemType 能生成正确 C++ 类型名
// （record → `Name*`），而不是未绑定泛型回退的 `auto`。
void SemAnalyzer::sealForwardPlaceholders(SemType& node) {
    if (auto* g = dynamic_cast<GenericSemType*>(&node)) {
        if (!g->resolvedName.empty() || !predeclaredTypeNames_.contains(g->name)) return;
        std::string sealed = g->name;
        if (auto* sym = symtab_.lookupGlobal(g->name); sym && sym->type) {
            if (auto* rec = dynamic_cast<const RecordSemType*>(sym->type.get());
                rec && !rec->canonicalName.empty())
                sealed = rec->canonicalName;
            else if (auto* en = dynamic_cast<const EnumSemType*>(sym->type.get());
                     en && !en->canonicalName.empty())
                sealed = en->canonicalName;
            else if (auto* gs = dynamic_cast<const GenericSemType*>(sym->type.get());
                     gs && !gs->resolvedName.empty())
                sealed = gs->resolvedName;
        }
        g->resolvedName = sealed;
        return;
    }
    if (auto* r = dynamic_cast<RecordSemType*>(&node)) {
        for (auto& f : r->fields)
            if (f.type) sealForwardPlaceholders(*f.type);
        return;
    }
    if (auto* l = dynamic_cast<const ListSemType*>(&node)) {
        if (l->elementType) sealForwardPlaceholders(*l->elementType);
        return;
    }
    if (auto* u = dynamic_cast<UnionSemType*>(&node)) {
        for (auto& v : u->variants)
            if (v) sealForwardPlaceholders(*v);
        return;
    }
    if (auto* o = dynamic_cast<OptionalSemType*>(&node)) {
        if (o->elementType) sealForwardPlaceholders(*o->elementType);
        return;
    }
    if (auto* f = dynamic_cast<FuncSemType*>(&node)) {
        for (auto& p : f->paramTypes)
            if (p) sealForwardPlaceholders(*p);
        if (f->returnType) sealForwardPlaceholders(*f->returnType);
        return;
    }
    if (auto* it = dynamic_cast<IterSemType*>(&node)) {
        if (it->elementType) sealForwardPlaceholders(*it->elementType);
        return;
    }
    if (auto* a = dynamic_cast<AnySemType*>(&node)) {
        if (a->inner) sealForwardPlaceholders(*a->inner);
        return;
    }
}

// 第 1 遍结束后二次解析：所有 TypeDecl/函数/方法/构造器符号此时都在符号表里。
//   (1) TypeDecl：实际消费了前向占位（forwardRefTypeDecls_）或含「非自身」未封口占位的
//       类型，按 AST 重新 resolveType（完整类型）；记录类型重新 sealSelfRefs /
//       foldSelfRefOptionalUnions（与 declareDecl 首次解析同款）。
//   (2) 封口 TypeDecl 类型树中残留的环路回边占位（互引 / 克隆自其它类型）。
//   (3) 函数 / 方法 / 构造器签名引用后置类型：按 AST 重新解析符号签名类型。
//   (4) 封口上述签名类型树中残留的环路回边占位。
void SemAnalyzer::resolveForwardTypeRefs(const Program& program) {
    // ---- (1) TypeDecl 二次解析 ----
    for (auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
        auto* t = dynamic_cast<const TypeDecl*>(d.get());
        if (!t || !t->type) continue;
        if (dynamic_cast<const EnumTypeExpr*>(t->type.get())) continue;
        auto* sym = symtab_.lookupGlobal(t->name);
        if (!sym || sym->kind != SymKind::TypeAlias || !sym->type) continue;
        const bool consumed = forwardRefTypeDecls_.contains(t->name);
        const bool residual = hasUnsealedForwardPlaceholder(*sym->type, t->name);
        if (!consumed && !residual) continue;
        resolvingTypes_.insert(t->name);
        const std::string savedDeclType = currentDeclTypeName_;
        currentDeclTypeName_ = t->name;
        auto resolved = resolveType(*t->type);
        currentDeclTypeName_ = savedDeclType;
        resolvingTypes_.erase(t->name);
        if (auto* rec = dynamic_cast<RecordSemType*>(resolved.get())) {
            if (dynamic_cast<const RecordType*>(t->type.get()))
                rec->canonicalName = t->name;
            if (t->typeParams.empty()) {
                sealSelfRefs(resolved, t->name, t->name);
                foldSelfRefOptionalUnions(resolved);
            }
        }
        sym->type = std::move(resolved);
    }
    // ---- (2) 封口 TypeDecl 残留占位 ----
    for (auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
        auto* t = dynamic_cast<const TypeDecl*>(d.get());
        if (!t) continue;
        auto* sym = symtab_.lookupGlobal(t->name);
        if (sym && sym->kind == SymKind::TypeAlias && sym->type)
            sealForwardPlaceholders(*sym->type);
    }
    // ---- (3) 函数 / 方法 / 构造器签名二次解析 ----
    for (auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            auto* sym = symtab_.lookupGlobal(f->name);
            if (!sym || sym->kind != SymKind::Function) continue;
            bool need = sym->type && hasUnsealedForwardPlaceholder(*sym->type);
            for (auto& sp : sym->params)
                if (!need && sp.type && hasUnsealedForwardPlaceholder(*sp.type)) need = true;
            if (!need) continue;
            symtab_.enterScope(ScopeKind::Function);
            for (const std::string& tp : f->typeParams) {
                Symbol g;
                g.kind = SymKind::GenericParam;
                g.name = tp;
                symtab_.define(std::move(g));
            }
            for (auto& p : f->params) {
                if (p.type) registerTypeGenerics(symtab_, *p.type);
                if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
            }
            if (f->returnType) registerTypeGenerics(symtab_, *f->returnType);
            if (f->returnType) registerFuncTypeGenerics(symtab_, *f->returnType);
            for (size_t i = 0; i < f->params.size() && i < sym->params.size(); ++i) {
                if (f->params[i].type)
                    sym->params[i].type = resolveType(*f->params[i].type);
            }
            sym->type = f->returnType ? resolveType(*f->returnType) : nullptr;
            symtab_.exitScope();
        } else if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            // 构造器签名挂在 TypeAlias 符号的 ctorParams/ctorReturnType 上（Scope::define 合并）；
            // 非构造器方法签名挂在 Method 符号上（同名方法只保留首个）。方法表/接口匹配用的
            // typeMethods_ 由本函数之后运行的 buildTypeMethods 按 AST 重新 resolve（已完整）。
            auto* sym = symtab_.lookupGlobal(m->name);
            if (!sym) continue;
            auto reResolveParams = [&](std::vector<SymParam>& dst) {
                symtab_.enterScope(ScopeKind::Function);
                for (const std::string& tp : m->typeParams) {
                    Symbol g;
                    g.kind = SymKind::GenericParam;
                    g.name = tp;
                    symtab_.define(std::move(g));
                }
                if (m->returnType) registerFuncTypeGenerics(symtab_, *m->returnType);
                for (auto& p : m->params)
                    if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
                for (size_t i = 0; i < m->params.size() && i < dst.size(); ++i)
                    if (m->params[i].type) dst[i].type = resolveType(*m->params[i].type);
                auto ret = m->returnType ? resolveType(*m->returnType) : nullptr;
                symtab_.exitScope();
                return ret;
            };
            if (m->isConstructor) {
                if (sym->kind != SymKind::TypeAlias || !sym->ctorDeclared) continue;
                bool need = sym->ctorReturnType &&
                            hasUnsealedForwardPlaceholder(*sym->ctorReturnType);
                for (auto& sp : sym->ctorParams)
                    if (!need && sp.type && hasUnsealedForwardPlaceholder(*sp.type)) need = true;
                if (!need) continue;
                sym->ctorReturnType = reResolveParams(sym->ctorParams);
            } else {
                if (sym->kind != SymKind::Method) continue;
                bool need = sym->type && hasUnsealedForwardPlaceholder(*sym->type);
                for (auto& sp : sym->params)
                    if (!need && sp.type && hasUnsealedForwardPlaceholder(*sp.type)) need = true;
                if (!need) continue;
                sym->type = reResolveParams(sym->params);
            }
        }
    }
    // ---- (4) 封口签名类型残留占位 ----
    for (auto& d : program.decls) {
        if (!d || isComptimeDecl(*d)) continue;
        if (auto* f = dynamic_cast<const FunDecl*>(d.get())) {
            if (auto* sym = symtab_.lookupGlobal(f->name);
                sym && sym->kind == SymKind::Function) {
                for (auto& sp : sym->params)
                    if (sp.type) sealForwardPlaceholders(*sp.type);
                if (sym->type) sealForwardPlaceholders(*sym->type);
            }
        } else if (auto* m = dynamic_cast<const MethodDecl*>(d.get())) {
            auto* sym = symtab_.lookupGlobal(m->name);
            if (!sym) continue;
            if (m->isConstructor && sym->kind == SymKind::TypeAlias && sym->ctorDeclared) {
                for (auto& sp : sym->ctorParams)
                    if (sp.type) sealForwardPlaceholders(*sp.type);
                if (sym->ctorReturnType) sealForwardPlaceholders(*sym->ctorReturnType);
            } else if (!m->isConstructor && sym->kind == SymKind::Method) {
                for (auto& sp : sym->params)
                    if (sp.type) sealForwardPlaceholders(*sp.type);
                if (sym->type) sealForwardPlaceholders(*sym->type);
            }
        }
    }
    forwardRefTypeDecls_.clear();
}

// ============================================================
// 显式 impl 完整性验证（第 1 遍末尾）
// ============================================================
void SemAnalyzer::verifyImplCompleteness(const Program& program) {
    for (auto& [recKey, recs] : recordImplIfaces_) {
        // feature-21 P8（B8/6.4）+ bug-147 遗留：跨模块**借来的** impl 由依赖模块自己完成
        //   完整性验证（本模块 typeMethods_ 不含其方法 ⇒ 在此重验会误报）。
        // feature-24 批 3：importedImplKeys_ 已迁为 SymbolKey 集合（与键形态无关）。
        if (importedImplKeys_.contains(recKey)) continue;
        const std::string recDisplay = displayTypeKey(recKey, /*dotSep=*/false);
        for (const ImplRef& rec : recs) {
            const std::string ifaceName = rec.implDecl ? rec.implDecl->implInterface : std::string();
            auto* sym = symtab_.lookup(ifaceName);
            if (!sym || sym->kind != SymKind::Interface) continue;  // 未找到接口 → 已报错
            // 本地 impl 的接收者规范名 = recordTypeKey(receiverType)（类型别名取底层名）
            auto tmIt = typeMethods_.find(recKey.name);
            if (tmIt == typeMethods_.end()) {
                // 批 11-FIX：本地给**导入 record** 声明 impl 时，recordTypeKey 返回导入投影的
                //   规范名（非别名 `aura_mod_x::Pt` / 别名 `a::Pt`）⇒ typeMethods_ 的键带模块
                //   前缀，与 recKey.name（本地名）字面不等 ⇒ 按身份键回退查找。
                for (auto it = typeMethods_.begin(); it != typeMethods_.end(); ++it) {
                    if (it->first.empty()) continue;
                    std::string base = it->first;
                    if (const auto lt = base.find('<'); lt != std::string::npos)
                        base = base.substr(0, lt);
                    const auto k = resolveTypeKey(base);
                    if (k && *k == recKey) { tmIt = it; break; }
                }
            }
            for (auto& m : sym->interfaceMethods) {
                if (m.hasDefault || m.hasCppImpl) continue;  // 默认方法 / C++ 桥接豁免
                bool found = false;
                if (tmIt != typeMethods_.end()) {
                    // 泛型接口签名代换（与 checkInterfaceImpl 一致）：用 impl 的类型实参
                    // 替换接口签名中的形参（如 Iterator<T> 的 next() -> Optional<T> → int），
                    // 否则 Optional<T> 与 Optional<int32_t> 经 P0.5 equals 精确比较不等 → 误报"未实现"
                    const MethodDecl* argAnchor = nullptr;
                    for (auto& d : program.decls) {
                        if (auto* md = dynamic_cast<const MethodDecl*>(d.get())) {
                            if (md->implInterface == ifaceName && !md->receiverType.empty()
                                && resolveImplRecordKey(md->receiverType) == recKey) {
                                argAnchor = md;
                                break;
                            }
                        }
                    }
                    auto substIface = [&](const SemType& t) -> std::unique_ptr<SemType> {
                        std::unique_ptr<SemType> cur = t.clone();
                        if (!argAnchor) return cur;
                        for (size_t k = 0; k < sym->typeParams.size()
                                          && k < argAnchor->implTypeArgs.size(); ++k) {
                            auto concrete = resolveType(*argAnchor->implTypeArgs[k]);
                            cur = substitute(*cur, sym->typeParams[k], *concrete);
                        }
                        return cur;
                    };
                    for (auto& rm : tmIt->second) {
                        if (rm.name != m.name) continue;
                        std::vector<std::unique_ptr<SemType>> ifaceParams;
                        for (auto& p : m.paramTypes)
                            ifaceParams.push_back(p ? substIface(*p) : nullptr);
                        auto ifaceRet = m.returnType ? substIface(*m.returnType) : nullptr;
                        found = matchFuncSig(ifaceParams, ifaceRet.get(), m.throws,
                                             rm.paramTypes, rm.returnType.get(), rm.throws);
                        break;
                    }
                }
                if (!found) {
                    // 定位报错节点：该 record 任意一个带 impl 的方法声明
                    const MethodDecl* anchor = nullptr;
                    for (auto& d : program.decls) {
                        if (auto* md = dynamic_cast<const MethodDecl*>(d.get())) {
                            if (md->implInterface == ifaceName && !md->receiverType.empty()
                                && resolveImplRecordKey(md->receiverType) == recKey) {
                                anchor = md;
                                break;
                            }
                        }
                    }
                    if (anchor) {
                        error(*anchor,
                              "type '" + recDisplay + "' implements interface '" + ifaceName +
                              "' but does not implement required method '" + m.name + "'");
                    } else {
                        error(0, 0, "type '" + recDisplay + "' implements interface '" + ifaceName +
                              "' but does not implement required method '" + m.name + "'");
                    }
                }
            }
        }
    }
}

void SemAnalyzer::declareDecl(const Decl& decl) {
    // feature-21：编译期声明不注册运行期符号
    if (isComptimeDecl(decl)) return;
    // 模块级 pub 策略：pub 仅可修饰声明（type/fun/方法/构造函数）
    // pub import 为错误（C6-3）；config 指令已在 feature-21 S1 废弃
    if (decl.isPublic && dynamic_cast<const ImportDecl*>(&decl)) {
        error(decl, "pub cannot be applied to import declarations");
    } else if (decl.isPublic) {
        hasAnyPub_ = true;
    }
    if (auto* t = dynamic_cast<const TypeDecl*>(&decl)) {
        // enum（方案 B：TypeDecl + EnumTypeExpr）走独立注册/校验路径（§4.4-④⑤）
        if (dynamic_cast<const EnumTypeExpr*>(t->type.get())) {
            declareEnumDecl(*t);
            return;
        }
        // 注册类型泛型参数（如 type Stack<T> 中的 T）
        for (auto& tp : t->typeParams) {
            Symbol tpSym;
            tpSym.kind = SymKind::GenericParam;
            tpSym.name = tp;
            symtab_.defineGlobal(std::move(tpSym));
        }

        // FC4-7b（N-36）：前向占位已在 declareTypeForwardDecls 预注册（同一全局符号，
        //   复用符号表、不另造身份表）—— 此处复用并清除 forwardPending 标记。
        //   若同名符号是导入符号/既有声明（预注册 defineGlobal 失败、未写占位），保持旧行为
        //   （旧代码此处 defineGlobal 同样失败）。自引用类型（如 Tree<T>）由 resolvingTypes_
        //   标记打破无限递归，仍有效。
        if (auto* fwdSym = symtab_.lookupGlobal(t->name);
            fwdSym && fwdSym->kind == SymKind::TypeAlias && fwdSym->forwardPending) {
            fwdSym->forwardPending = false;
            fwdSym->isPublic = t->isPublic;
            fwdSym->typeParams = t->typeParams;
            fwdSym->where = t->where.get();
        }
        resolvingTypes_.insert(t->name);
        // 当前正在解析字段的 TypeDecl（resolveNamedType 在此上下文消费前向占位时记入
        // forwardRefTypeDecls_，供 declareTopLevel 末尾精确二次解析）
        const std::string savedDeclType = currentDeclTypeName_;
        currentDeclTypeName_ = t->name;

        if (t->type) {
            // 检查类型表达式中使用的泛型参数是否都已声明
            std::set<std::string> usedGenerics;
            forEachGenericRef(*t->type, [&](const std::string& g) { usedGenerics.insert(g); });
            for (const std::string& g : usedGenerics) {
                bool declared = false;
                for (const std::string& tp : t->typeParams) {
                    if (g == tp) { declared = true; break; }
                }
                if (!declared) {
                    error(*t->type, "undefined type parameter '" + g + "' in type '" + t->name + "'; declare it with type " + t->name + "<" + g + ">");
                }
            }

            auto resolved = resolveType(*t->type);
            // 记录类型的规范名（如 "Tree"），供 CodeGen 映射 C++ 类型。
            // #5：仅直接 record 定义（type Point = { ... }，t->type 为 RecordType）
            // 用自身名作 canonicalName；别名指向 record（type MyPoint = Point，
            // t->type 为 NamedType）保持 resolveType 返回的底层 record 名——C++
            // 层只有底层 record 类（struct Point），用别名名会生成
            // gc_alloc<MyPoint> 坏 C++（problem.txt「type 别名（指向 record）作
            // let 类型标注」独立缺陷 + #5 具名 record 字面量别名形态）
            if (auto* rec = dynamic_cast<RecordSemType*>(resolved.get())) {
                if (dynamic_cast<const RecordType*>(t->type.get()))
                    rec->canonicalName = t->name;
                // 非泛型自引用类型（如 type IntTree = { children: [IntTree] }）：
                // resolveType 在解析自引用字段时返回 GenericSemType(name="IntTree")
                // 但 resolvedName 为空。sealSelfRefs 将 resolvedName 设为类型名，
                // 使 CodeGen 的 mapSemType 能正确映射为 C++ 类型名（而非 "auto"）
                // 泛型类型的 sealSelfRefs 在 materializeCanonicalName 中调用
                if (t->typeParams.empty()) {
                    sealSelfRefs(resolved, t->name, t->name);
                    // #4：自引用 `Node | None` 字段解析期为 GenericSemType 占位不折叠，
                    // 与 mapType 声明侧折叠（Optional）不一致 → 在此补折叠对齐
                    foldSelfRefOptionalUnions(resolved);
                }
            }
            // 用完整类型更新占位符
            auto* existing = symtab_.lookupGlobal(t->name);
            if (existing && existing->isImported) {
                // 批 11-FIX：本地 TypeDecl 遮蔽同名导入类型（非别名 import）——全局层同名只留
                //   一个符号 ⇒ 整体替换本地符号（isImported=false / isPublic / where 本地），
                //   否则本模块 summary 会把本地类型当导入项跳过（builder 跳过 isImported）。
                Symbol local;
                local.kind = SymKind::TypeAlias;
                local.name = t->name;
                local.isPublic = t->isPublic;
                local.where = t->where.get();
                local.typeParams = t->typeParams;
                local.type = std::move(resolved);
                *existing = std::move(local);
                existing = symtab_.lookupGlobal(t->name);
            } else if (existing) {
                existing->type = std::move(resolved);
                // 泛型参数列表同步：接口方法签名前向占位注册的同名 TypeAlias（见
                // TypeResolver.cpp forwardRegisterIfaceType）无 typeParams，此处补全，
                // 否则 Box2<T> 等后置泛型 record 的实例化（applyTypeArgs）失效。
                existing->typeParams = t->typeParams;
            }
        }

        resolvingTypes_.erase(t->name);
        currentDeclTypeName_ = savedDeclType;
        return;
    }
    if (auto* i = dynamic_cast<const InterfaceDecl*>(&decl)) {
        declareInterface(*i);
        return;
    }
    if (auto* f = dynamic_cast<const FunDecl*>(&decl)) {
        Symbol sym;
        sym.kind   = SymKind::Function;
        sym.name   = f->name;
        sym.throws = f->throws;
        sym.isPublic = f->isPublic;  // Phase B

        // 先注册泛型参数（从参数类型中提取 <T>/<U> 等），
        // 再解析参数类型和返回类型，这样 Tree<U> 中的 U 才能正确解析。
        symtab_.enterScope(ScopeKind::Function);
        // feature-21 Phase 3（L1）：显式泛型表 `fun f<T, U>` 先注册为 GenericParam，
        // 再解析参数/返回类型（否则标注里的 T 会被当作未定义类型）。与旧式 `<T>` 的
        // registerTypeGenerics 用同一 SymKind ⇒ Sema 泛型机制不变；旧式声明
        // typeParams 为空 ⇒ 本循环不执行（零行为变化）。
        for (const std::string& tp : f->typeParams) {
            Symbol g;
            g.kind = SymKind::GenericParam;
            g.name = tp;
            symtab_.define(std::move(g));
        }
        for (auto& p : f->params) {
            if (p.type) registerTypeGenerics(symtab_, *p.type);
            // bug-07：参数直接写泛型函数类型（`f: fun(U) -> U`）时 U 是裸 NamedType，
            // registerTypeGenerics 不收集；仿返回侧 M5 提前注册（仅顶层 FunctionType）
            if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
        }
        if (f->returnType) registerTypeGenerics(symtab_, *f->returnType);
        // M5：返回类型直接写泛型函数类型（`-> fun(U) -> U`）时，U 是裸 NamedType，
        // registerTypeGenerics 不收集；第 1 遍声明阶段也要解析返回类型，需同样提前注册
        if (f->returnType) registerFuncTypeGenerics(symtab_, *f->returnType);

        for (auto& p : f->params) {
            SymParam sp;
            sp.name = p.name;
            sp.type = p.type ? resolveType(*p.type) : ErrorSemType::make();
            // bug-141 Scheme B 残余（形参侧，方案 B′）：把 Sema 已解析的形参语义类型回写到
            // 注解 TypeExpr，供 CodeGen 生成 thunk 签名时读取（单一信息源，CodeGen 只消费）。
            // 排除两类「没有可直接映射的实体类型信息」的注解：
            //   · NamedType —— 其路径由 semTypeOfDeclType 的既有分支负责，回写会与既有
            //     行为重复判定；
            //   · 含未绑定泛型的任意类型（`<T>` / `[T]` / `T | None` / `fun(T) -> T` …）——
            //     判据 = Sema 侧唯一权威谓词 containsUnboundGenericParam（ExprInfer.cpp:813，
            //     递归覆盖 Generic/List/Optional/Union/Func/Record/Any），**不逐个类型枚举**。
            //     实测（scripts/_bug14x_probe/b141p_{list,union,fun,opt}.aura）：
            //       · 只按「非 NamedType 且非 GenericTypeRef」放行时，`<T>` 会产出**恒返回
            //         nullptr 的占位 thunk**，把 reflect 的「symbol is not materializable」
            //         漂移成「materialize returned null」；`[T]` / `fun(T) -> T` 同样产占位
            //         thunk；`T | None` 更直接产出**坏 C++**（`Variant<auto, NoneType>*`——
            //         未绑定泛型在 mapSemType 里渲染成字面量 `auto`）；
            //       · 换成 containsUnboundGenericParam 后四种形态全部与基线一致（无 thunk），
            //         且它同时覆盖 `<T>`（解析为裸 GenericSemType ⇒ 谓词为真，实测零漂移）。
            if (p.type && sp.type && !dynamic_cast<const NamedType*>(p.type.get())
                && !containsUnboundGenericParam(sp.type.get())) {
                typeStore_.push_back(sp.type->clone());
                const_cast<TypeExpr*>(p.type.get())->inferredType = typeStore_.back().get();
            }
            if (p.defaultExpr) { sp.defaultExpr = p.defaultExpr->clone(); sp.hasDefault = true; }
            sym.params.push_back(std::move(sp));
        }
        sym.type = f->returnType ? resolveType(*f->returnType) : nullptr;
        // feature-21 Phase 3（L1）：调用位显式类型实参（`f<int>(...)`）按本表位置绑定
        //（CallInfer 消费）。显式声明优先；为空时按签名首次出现顺序收集旧式 `<T>`
        // 泛型名 —— 旧式声明的行为与 L1 前逐字一致（此前 typeParams 恒为空 ⇒
        // 调用位显式实参只落在构造器分支）。
        sym.typeParams = f->typeParams;
        if (sym.typeParams.empty()) {
            auto addUnique = [&](const TypeExpr* t) {
                if (!t) return;
                forEachGenericRef(*t, [&](const std::string& g) {
                    if (std::find(sym.typeParams.begin(), sym.typeParams.end(), g)
                        == sym.typeParams.end())
                        sym.typeParams.push_back(g);
                });
            };
            for (const auto& p : f->params) addUnique(p.type.get());
            addUnique(f->returnType.get());
        }
        symtab_.exitScope();

        sym.where = f->where.get();   // feature-21 Phase 7：泛型约束载体
        // bug-177：同名函数重复声明 ⇒ 报诊断（`defineGlobal` 的 false 此前被静默忽略
        //   ⇒ 两个同名 `fun g` 都进 CodeGen ⇒ g++ `redefinition of 'int32_t g()'`）。
        //   引述声明位展开两次（`#D` `#D`）走的正是这条注册。
        //   ⚠️ 只对**函数**加：方法符号以裸名登记、不同 receiver 的同名方法合法
        //      （Scope::define 对同种类直接 false）⇒ 方法位加查重会误杀，不在本条范围。
        //   ⚠️ bug-182 起**不再**只限引述产物：同模块同名函数（用户手写或引述展开）
        //      一律报错 —— 它们都会生成 `redefinition` 坏 C++。
        if (!symtab_.defineGlobal(std::move(sym)))
            error(*f, "duplicate function '" + f->name
                  + "' in the same module; rename one of them");
        return;
    }
    if (auto* m = dynamic_cast<const MethodDecl*>(&decl)) {
        Symbol sym;
        sym.kind   = SymKind::Method;
        sym.name   = m->name;
        sym.throws = m->throws;
        sym.isPublic = m->isPublic;  // Phase B
        // M5：方法返回类型直接写泛型函数类型（`-> fun(U,T) throws -> U`）时，U/T 是
        // 裸 NamedType（非 receiver 泛型，全局未注册），需临时 Function scope 提前注册，
        // 使第 1 遍参数/返回类型解析不报 undefined type
        symtab_.enterScope(ScopeKind::Function);
        // bug-161：**方法自己**的显式类型参数（`fun (self Box) m<T>(...)`）进作用域。
        //   与接收者泛型（`receiverTypeArgs`，如 `fun (self Stack<T>)`）**并存**——两个独立集合：
        //   `fun (self Stack<T>) m<U>` 里 T 来自接收者、U 来自方法，参数/返回/体内都要能解析。
        //   注册顺序照抄函数侧（本文件 FunDecl 分支）：先泛型名，再返回/参数类型解析。
        for (const std::string& tp : m->typeParams) {
            Symbol g;
            g.kind = SymKind::GenericParam;
            g.name = tp;
            symtab_.define(std::move(g));
        }
        if (m->returnType) registerFuncTypeGenerics(symtab_, *m->returnType);
        for (auto& p : m->params) {
            // bug-07：方法参数直接写泛型函数类型（`f: fun(U) -> U`）时 U 是裸 NamedType，
            // registerTypeGenerics 不收集；仿返回侧提前注册（仅顶层 FunctionType）
            if (p.type) registerFuncTypeGenerics(symtab_, *p.type);
            SymParam sp;
            sp.name = p.name;
            sp.type = p.type ? resolveType(*p.type) : ErrorSemType::make();
            // bug-141 Scheme B 残余（形参侧，方案 B′）：同 FunDecl —— 排除 NamedType /
            // 含未绑定泛型的类型后回写（判据与理由见 FunDecl 处注释）
            if (p.type && sp.type && !dynamic_cast<const NamedType*>(p.type.get())
                && !containsUnboundGenericParam(sp.type.get())) {
                typeStore_.push_back(sp.type->clone());
                const_cast<TypeExpr*>(p.type.get())->inferredType = typeStore_.back().get();
            }
            if (p.defaultExpr) { sp.defaultExpr = p.defaultExpr->clone(); sp.hasDefault = true; }
            sym.params.push_back(std::move(sp));
        }
        sym.type = m->returnType ? resolveType(*m->returnType) : nullptr;
        // bug-161：方法签名同样携带显式类型参数（调用点按位置绑定显式类型实参 / 推导用）
        sym.typeParams = m->typeParams;
        symtab_.exitScope();
        sym.where = m->where.get();   // feature-21 Phase 7：泛型约束载体
        // E3（bug-211）：给导入类型声明构造函数 ⇒ 由 buildTypeMethods 统一报诊断（E3 判据），
        //   此处**不再并入**导入的 TypeAlias 符号。原因：`Scope::define` 的构造器合并分支
        //   （SymbolTable.cpp:17-24）会把导入符号上原有的 ctorParams/ctorReturnType 覆盖掉
        //   （e3k 实测：导入 `Q(v)`，本地再写 `Q(v,w)` 后 `Q(7)` 变 `expects 2 arguments`）——
        //   既污染调用点诊断（误伤「导入 ctor 的调用用导入签名」），也让被拒的本地声明仍然
        //   生效。裸方法（非构造）同名不同 kind 时 `Scope::define` 本就拒收、不会覆盖导入
        //   符号，故只对构造器做这一步。本地类型（含本地遮蔽同名导入类型，e3j/e3q 探针）不在
        //   此列；导入类型判定用 E3 唯一判据 importedReceiverDefName。
        if (m->isConstructor && !importedReceiverDefName(m->receiverType).empty())
            return;
        symtab_.defineGlobal(std::move(sym));
        return;
    }
}

// ============================================================
// enum 声明的注册与校验（change.md §4.4-④ 改动 4 / §4.4-⑤）
// ============================================================

// enum 声明的注册与校验（形态 1 / 形态 2；形态 3 明确报错）
// 两段式与 TypeDecl 同款：先前向占位（解决自引用），解析后回填 existing->type
void SemAnalyzer::declareEnumDecl(const TypeDecl& t) {
    const auto* et = dynamic_cast<const EnumTypeExpr*>(t.type.get());
    if (!et) return;
    // FC4-7b（N-36）：前向占位已在 declareTypeForwardDecls 预注册；进入 enum 解析即清除
    //   forwardPending（绑定类型解析期不把它当作待解析占位——旧行为下绑定类型只能引用
    //   已声明类型）。占位符号本身在下方 (2) 回填为 EnumSemType（或错误路径保留）。
    if (auto* pre = symtab_.lookupGlobal(t.name);
        pre && pre->kind == SymKind::TypeAlias && pre->forwardPending) {
        pre->forwardPending = false;
    }

    // ---- (0) 形态 3（泛型绑定）拦截：v1 不做，不留半实现 ----
    if (et->bindingTypes.size() > 1) {
        error(t, "enum type supports at most one type binding; "
                 "generic enum type binding (spectrum 3) is not supported in v1");
        return;
    }
    std::unique_ptr<SemType> binding;
    if (et->bindingTypes.size() == 1) {
        // N-14（FC4-6）：形态 3（泛型绑定 `<T>`）提前报 README §3.2 承诺的专属文案。
        //   此前直接 resolveType ⇒ 先级联一条 `undefined type 'T'`，再加本专属文案
        //   （探针 e2 两条错误）。判据：绑定 AST 是裸 NamedType 且名字未解析为任何
        //   已知类型（用不报诊断的 resolveNamedType 探测——内建/已声明的具体类型会命中，
        //   泛型形参名不会）⇒ 不调用 resolveType、不再级联 undefined type。
        if (auto* bt = dynamic_cast<const NamedType*>(et->bindingTypes[0].get());
            bt && bt->namespacePrefix.empty() && bt->typeArgs.empty()) {
            auto probe = resolveNamedType(bt->name);
            if (dynamic_cast<const ErrorSemType*>(probe.get())) {
                error(*bt,
                      "generic enum type binding (spectrum 3) is not supported in v1; "
                      "bind a concrete type instead (e.g. enum type Code<string>)");
                return;
            }
        }
        binding = resolveType(*et->bindingTypes[0]);
        if (dynamic_cast<const ErrorSemType*>(binding.get())) {
            // 非裸名绑定形态的解析失败（嵌套错误类型等）：已有 resolveType 诊断，不再叠加
            return;
        }
    }

    // ---- (1) 前向占位（与 TypeDecl 分支同款）----
    Symbol fwd;
    fwd.kind = SymKind::TypeAlias;
    fwd.name = t.name;
    fwd.isPublic = t.isPublic;
    fwd.type = ErrorSemType::make();
    symtab_.defineGlobal(std::move(fwd));

    auto es = std::make_unique<EnumSemType>();
    es->name = t.name;
    es->canonicalName = t.name;
    es->declModule = "";     // F-1：本模块声明 ⇒ 限定名留空；跨模块导入副本由
                             //      qualifyRecordTypes（SemAnalyzer.cpp:52–75）填成别名
    es->plainInt = !binding;
    es->bindingType = binding ? binding->clone() : nullptr;

    checkEnumVariants(t, *et, *es);     // ← §4.4-⑤（约束与常量求值）

    // ---- (2) 回填 ----
    auto* existing = symtab_.lookupGlobal(t.name);
    if (existing && existing->isImported) {
        // 批 11-FIX：本地 enum 遮蔽同名导入 enum（非别名 import）⇒ 整体替换为本地符号。
        Symbol local;
        local.kind = SymKind::TypeAlias;
        local.name = t.name;
        local.isPublic = t.isPublic;
        local.where = t.where.get();
        local.typeParams = t.typeParams;
        local.type = std::move(es);
        *existing = std::move(local);
    } else if (existing) {
        existing->type = std::move(es);
    }
    // 🔴 feature-20 批 3（报红 B3-1）：把 `EnumSemType` 真源**回填到 AST**。
    //   CodeGen 侧**没有** SemAnalyzer / symtab 通路（`CodeGenerator::generate()` 的形参被
    //   feature-18 锁定、不含 SemAnalyzer；`symtab_` 是 SemAnalyzer 的 private 成员），
    //   因此「CodeGen 从 `Symbol::type` 自行装填 `enumTypes_`」只能经此一跳落地：
    //   回填的指针**就是** `Symbol::type` 的同一对象 ⇒ CodeGen 第一遍据此装填
    //   `enumTypes_`（§4.4-⑨「SemType 获取约定」(a) 的主路径 / §4.8 Step 0 准入 gate）。
    //   仓内既有写法用 `const_cast` 写回语义标注（先例：ExprInferMisc.cpp 的
    //   `const_cast<MemberAccessExpr&>(e).enumVariantAccess = true`）。
    if (existing && existing->type)
        const_cast<TypeDecl&>(t).inferredType = existing->type.get();
}

// 「编译期常量」白名单判定（v1 最小实现；无常量求值器，故只认这几类 AST 形态）
// 返回 true = 编译期常量；false 时 why 写入可读原因（逐条给出反例提示）
bool SemAnalyzer::isCompileTimeConstant(const ASTNode& e, const EnumSemType& curEnum,
                                       std::string& why) const {
    if (dynamic_cast<const IntLiteral*>(&e) ||
        dynamic_cast<const FloatLiteral*>(&e) ||
        dynamic_cast<const BoolLiteral*>(&e) ||
        dynamic_cast<const StringLiteral*>(&e) ||
        dynamic_cast<const NoneLiteral*>(&e)) {
        return true;
    }
    // 另一 enum 的变体（EnumName.Variant）——跨声明引用；恒量（variant 身份）
    if (auto* ma = dynamic_cast<const MemberAccessExpr*>(&e)) {
        if (auto* id = dynamic_cast<const Identifier*>(ma->object.get())) {
            auto* sym = symtab_.lookup(id->name);
            if (sym && sym->kind == SymKind::TypeAlias && sym->type) {
                if (auto* en2 = dynamic_cast<const EnumSemType*>(sym->type.get())) {
                    for (auto& v : en2->variants) if (v.name == ma->member) return true;
                    why = "enum type '" + en2->name + "' has no variant '" + ma->member + "'";
                    return false;
                }
            }
        }
        (void)curEnum;
    }
    // record / 元组构造（Player{...}）：Sema 只做类型检查，不产生值（S3 §5 推论 4）
    // ⇒ v1 允许其作为关联值，实际构造交给 CodeGen（§4.4-⑩ 批 B）
    // 注：仓内该节点统一为 RecordExpr（`e.typeName` 非空即具名字面量；不存在独立的
    //     NamedRecordExpr 类型 —— 实施批 2 最小修正，见报告 §报红 B2-2）
    if (dynamic_cast<const RecordExpr*>(&e)) {
        return true;
    }
    why = "expression is not a compile-time constant (v1 allows literals, "
          "enum variants and record/tuple literals)";
    return false;
}

// variant 约束校验（形态 1 / 形态 2）
void SemAnalyzer::checkEnumVariants(const TypeDecl& t, const EnumTypeExpr& et, EnumSemType& es) {
    std::set<std::string> seenNames;
    std::set<int64_t>     seenInts;     // 裁定 B：显式值必须互不相同
    int64_t nextAuto = 0;               // 未写值 ⇒ 自增（首个从 0 起）

    for (const auto& v : et.variants) {
        // (a) variant 名唯一
        if (!seenNames.insert(v.name).second) {
            error(v.line, v.col, "duplicate enum variant '" + v.name + "' in enum '" + t.name + "'");
            continue;
        }
        // (a2) 壳保留名（§4.4-⑨ 改动 4）：生成的壳自带 `_Tag`（嵌套 `enum class`）与
        //      `_tag`（身份字段）⇒ 变体名撞这两个名字会让 `Color::_Tag` 一词两义
        //      （既是嵌套类型名、又要做静态单例名）⇒ 直接报错，不留坏 C++、不做半实现。
        if (v.name == "_Tag" || v.name == "_tag") {
            error(v.line, v.col, "'" + v.name + "' is reserved for the generated enum shell "
                  "(the shell has a nested 'enum class _Tag' and a '_tag' identity field); "
                  "rename this variant");
            continue;
        }
        EnumVariantSem sv;
        sv.name = v.name;

        if (es.plainInt) {
            // ---- 形态 1 ----
            if (v.value) {
                auto* i = dynamic_cast<const IntLiteral*>(v.value.get());
                if (!i) {
                    error(v.line, v.col, "explicit enum variant value must be an integer constant "
                          "(spectrum 1); got a non-integer expression");
                    continue;
                }
                if (i->value < 0) {
                    error(v.line, v.col, "explicit enum variant value must be non-negative "
                          "(int-backed enum, spectrum 1)");
                    continue;
                }
                if (!seenInts.insert(i->value).second) {
                    error(v.line, v.col, "duplicate explicit enum value " + std::to_string(i->value)
                          + "; each explicit value may appear only once (it would break "
                            "identity-based equality)");
                    continue;
                }
                sv.hasExplicitValue = true;
                sv.intValue = i->value;
                nextAuto = i->value + 1;      // 后续未写值继续自增
            } else {
                sv.intValue = nextAuto++;
            }
        } else {
            // ---- 形态 2 ----
            if (!v.value) {
                error(v.line, v.col, "enum variant of a type-bound enum must have an explicit value "
                      "(e.g. " + v.name + " = <constant>)");
                continue;
            }
            std::string why;
            if (!isCompileTimeConstant(*v.value, es, why)) {
                error(v.line, v.col, "enum variant value must be a compile-time constant: " + why);
                continue;
            }
            auto vt = inferExpr(*v.value);       // 复用既有推断（含 record 字面量类型检查）
            if (es.bindingType && !isAssignable(*es.bindingType, *vt)) {
                error(v.line, v.col, "enum variant value type '" + vt->toString()
                      + "' does not match enum binding type '" + es.bindingType->toString() + "'");
                continue;
            }
            sv.valueType = std::move(vt);
            sv.valueExpr = v.value.get();
        }
        es.variants.push_back(std::move(sv));
    }
    // (b) 底层类型选择所需信息（CodeGen 用；此处仅记录最大值/数量，见 §4.4-⑨）
    //     空 enum（0 variant）合法：不选底层宽度以外的任何值语义
}

} // namespace Aura

#include "Sema/SemAnalyzer.h"
#include "../BuiltinRegistry.h"
#include "Metadata/TypeIdentity.h"

namespace Aura {

std::unique_ptr<SemType> SemAnalyzer::inferMemberAccess(const MemberAccessExpr& e) {
    // 尽力模式防御：`().x` 等 object 解析失败（同 inferMethodCall）→ 干净报错而非崩溃
    if (!e.object) {
        error(e, "expected expression before member access");
        return ErrorSemType::make();
    }
    // enum 变体访问（EnumName.VariantName）：object 是【类型名】，先于 inferExpr(object) 拦截。
    // 🔴 顺序不可倒：inferIdentifier 对 TypeAlias 会先报 "cannot use type 'X' as a value"
    //    （src/Sema/Checker/ExprInfer.cpp:88–101）⇒ 不倒序则【任何】enum 变体访问都产生误导错误
    // 🔴 E-1（不许纯名字判据）：判定必须走**符号表的 kind**（作用域敏感），
    //    而非「名字在某个 enum 名字集合里」。影子变量 `let Color = {...}` 之后，
    //    symtab_.lookup("Color") 命中【变量】符号 ⇒ 本分支不进入 ⇒ 按值语义继续（不误生成 `Color::x`）。
    //   ⚠️ bug-151：类型名有两种书写形态，**都要**认，否则变体访问退化成通用成员访问：
    //      ① 裸名 `Color.Red`（本模块 / 非别名 import）—— 走下面的 Identifier 分支；
    //      ② 限定名 `lib.Color.Red`（**别名** import）—— object 是 `MemberAccess(lib.Color)`，
    //         必须解析「别名 + 类型名」这条二级路径（真源同为符号表：`lib.Color` 是
    //         importExports 注册的 TypeAlias 符号）。
    //      置位后 CodeGen 只读标记并按 object 的 AST 形态拼前缀（见 ExprAccess.cpp 的变体分支）。
    const EnumSemType* variantEnum = nullptr;   // 命中的 enum 类型（两种形态共用）
    std::string variantEnumRawName;             // 变体名的撞壳检查用（裸类型名）
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        auto* sym = symtab_.lookup(id->name);
        if (sym && sym->kind == SymKind::TypeAlias && sym->type) {
            if (auto* en = dynamic_cast<const EnumSemType*>(sym->type.get())) {
                variantEnum = en;
                variantEnumRawName = id->name;
            }
        }
    } else if (auto* objMa = dynamic_cast<const MemberAccessExpr*>(e.object.get())) {
        // `lib.Color`：别名符号（belongsToModule 非空）+ `lookupGlobal(alias + "." + member)`
        // 命中 TypeAlias + EnumSemType —— 与 inferMethodCall 的 import 命名空间调用**同源**判据。
        if (auto* oid = dynamic_cast<const Identifier*>(objMa->object.get())) {
            auto* aliasSym = symtab_.lookup(oid->name);
            if (aliasSym && !aliasSym->belongsToModule.empty()) {
                auto* tsym = symtab_.lookupGlobal(oid->name + "." + objMa->member);
                if (tsym && tsym->kind == SymKind::TypeAlias && tsym->type) {
                    if (auto* en = dynamic_cast<const EnumSemType*>(tsym->type.get())) {
                        variantEnum = en;
                        variantEnumRawName = objMa->member;
                    }
                }
            }
        }
    }
    if (variantEnum) {
        for (auto& v : variantEnum->variants) {
            if (v.name != e.member) continue;
            // ★ Sema 定夺的结论写进 AST：CodeGen 只读标记（§4.4-⑪ 改动 1）。
            //   本函数签名是 const&，仓内既有写法用 const_cast 写回语义标注
            //   （先例：src/Sema/Checker/StmtChecker.cpp:306 一带 const_cast<ConstDecl&>）。
            const_cast<MemberAccessExpr&>(e).enumVariantAccess = true;
            // 形态 1/2 的值本身都是「该 enum 类型的单例」⇒ 返回 enum 类型
            // （裁定 D：v1 无关联值读取语法；备选取 v.valueType，见 §4.9-未定-4）
            // 跨模块 enum 的限定名在 `declModule`（F-1：canonicalName 不含模块前缀），
            // 因此 `let c: lib.Color = lib.Color.Red` 的赋值兼容性按名字身份比较仍然成立。
            auto ty = variantEnum->clone();
            return ty;
        }
        error(e, "enum type '" + variantEnum->name + "' has no variant '" + e.member + "'");
        return ErrorSemType::make();
    }
    // ---- bug-154：**内置模块**的成员作为值（`let f = math.sqrt` / `let f = m.sqrt`）----
    //   内置模块名/别名**不在符号表**（`importExports` 只管用户模块；builtin 的解析在
    //   inferMethodCall 里直接查 BuiltinRegistry，见 CallInfer.cpp:597-631）⇒ 若不管，
    //   `inferExpr(object)` 会先报 `undefined identifier 'math'` —— 而模块明明导入了，
    //   这条文案纯属误导。
    //   ⇒ 在 object 推断**之前**拦截，把成员解析成 builtin 全局函数的 `FuncSemType`
    //   （CodeGen 侧的转发名与调用形态**同源**：`<模块或别名>::<member>`，
    //   即 `.cpp` 顶部的 `namespace math = aura_rt::math;`）。
    //   ⚠️ 只支持「参数/返回类型全具体」的**唯一**条目：
    //     · builtin 注册表按 (全名, 实参个数) 选重载，而「作为值」没有实参 ⇒ 重载无法消歧；
    //     · 泛型参数（`[T]` / `T`）无法物化成具体签名 ⇒ CodeGen 侧也包装不了。
    //   两种情况都直接报**准确**诊断（不静默、不生成坏 C++），这正是本缺陷的兜底边界。
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        std::string builtinMod;
        if (auto aliasIt = builtinModuleAliases_.find(id->name);
            aliasIt != builtinModuleAliases_.end())
            builtinMod = aliasIt->second;
        else if (BuiltinRegistry::get().hasModulePrefix(id->name))
            builtinMod = id->name;
        if (!builtinMod.empty()) {
            const std::string fq = builtinMod + "." + e.member;
            const auto cands = BuiltinRegistry::get().listFunctions(fq);
            if (cands.empty()) {
                error(e, "module '" + builtinMod + "' has no exported symbol '"
                         + e.member + "'");
                return ErrorSemType::make();
            }
            if (cands.size() > 1) {
                // FC4-7a（N-18）：`let ch = sync.Channel<int>(4)` 这种「带类型实参的构造调用」
                //   在 Parser 侧只有 Identifier 形态才支持显式类型实参（ExprParser.cpp 的
                //   `B<int>(...)` 分支），MemberAccess 形态 `sync.Channel<int>(4)` 会被拆成
                //   比较链 `(sync.Channel < int) > (4)`，Sema 先在此把它当作「内置函数作为值」
                //   拦下。对 `sync.Channel` 特判给出用户想要的写法提示（只改诊断，不改语义；
                //   合法调用 `sync.Channel(cap)` 与 `let ch: sync.Channel<int> = sync.Channel(cap)`
                //   不经过本分支）。
                if (fq == "sync.Channel") {
                    error(e, "builtin function 'sync.Channel' is overloaded; its value form is "
                             "not supported — write 'let ch: sync.Channel<int> = sync.Channel(cap)' "
                             "(put type arguments on the annotation and call it directly)");
                } else {
                    error(e, "builtin function '" + fq + "' is overloaded; its value form is "
                             "not supported — call it directly");
                }
                return ErrorSemType::make();
            }
            const auto* fn = cands.front();
            auto ft = std::make_unique<FuncSemType>();
            bool concrete = true;
            for (auto& p : fn->params) {
                auto pt = semTypeFromAuraName(p.typeName);
                if (dynamic_cast<const ErrorSemType*>(pt.get())) concrete = false;
                ft->paramTypes.push_back(std::move(pt));
            }
            auto rt = semTypeFromBuiltinReturn(fn->returns);
            if (dynamic_cast<const ErrorSemType*>(rt.get())) concrete = false;
            ft->returnType = std::move(rt);
            ft->throws = fn->throws;
            if (!concrete) {
                error(e, "builtin function '" + fq + "' has a generic parameter; its value "
                         "form is not supported — call it directly");
                return ErrorSemType::make();
            }
            return ft;
        }
    }
    // ---- bug-149：别名 import 的**命名空间成员作为值**取用（`let f = lib.double`）----
    //   🔴 为什么此前完全缺失：调用形态 `lib.double(3)` 是 MethodCallExpr，走
    //      inferMethodCall 的 import 命名空间分支（CallInfer.cpp:566-595，直接
    //      `lookupGlobal("lib.double")` 并校验实参），**从不经过本函数**；而 MemberAccess
    //      形态此前没有任何分支认「导入别名」——object 是 importExports 注册的占位符号
    //      （`kind=Variable` + `belongsToModule=alias` + `type=ErrorSemType`，
    //      SemAnalyzer.cpp:404-411）⇒ 一路落到本函数末尾「接口类型或其他」的静默
    //      `ErrorSemType` ⇒ 被 let 的 containsErrorElement 提交点拦截，报出 bug-123 的
    //      **列表**兜底文案（`[int] = []`，与函数值毫无关系，极具误导性）。
    //   🔴 判据同源：`belongsToModule` 只由 importExports 的别名注册写入（全仓唯一写入点
    //      SemAnalyzer.cpp:408），且 inferMethodCall 的调用形态用**同一句**判据
    //      （CallInfer.cpp:569）⇒ 取值面与调用面口径一致。作用域敏感：局部影子
    //      `let lib = ...` 时 lookup 先命中局部符号（belongsToModule 为空）⇒ 不进本分支。
    //   ⚠️ 只处理**函数/方法**（含「ctor 的 Function 符号确实存在」的形态）。别名 ctor 当前
    //      被 types 段的同名 TypeAlias 抢占、Function 符号并未注册成功（独立缺陷 bug-152），
    //      所以 `let k = lib.Box` 仍走本分支之外的静默路径 —— 不在本缺陷范围。
    //      类型名成员（`lib.Pt`）**故意不动**：跨模块 enum 变体访问 `lib.Color.Red` 的
    //      object 正是 `lib.Color`，此处置干净报错会把一个**合法写法**判死
    //      （该形态当前由 CodeGen 侧缺陷影响，属独立议题，见 bug-151）。
    if (auto* id = dynamic_cast<const Identifier*>(e.object.get())) {
        auto* objSym = symtab_.lookup(id->name);
        if (objSym && !objSym->belongsToModule.empty()) {
            auto* imported = symtab_.lookupGlobal(id->name + "." + e.member);
            if (imported && (imported->kind == SymKind::Function
                             || imported->kind == SymKind::Method)) {
                // 与 inferIdentifier 的 Function 分支同构（ExprInfer.cpp:167-174）：
                // 符号表里已有完整签名 ⇒ 直接物化 FuncSemType 供一等化消费。
                auto ft = std::make_unique<FuncSemType>();
                for (auto& p : imported->params)
                    ft->paramTypes.push_back(p.type ? p.type->clone() : ErrorSemType::make());
                ft->returnType = imported->type ? imported->type->clone() : NoneSemType::make();
                ft->throws = imported->throws;
                return ft;
            }
            if (!imported) {
                // 拼错的成员：与调用形态同款文案（CallInfer.cpp:592），不再静默
                // 漏到「列表元素类型」兜底（那是本缺陷最误导的一面）。
                error(e, "module '" + id->name + "' has no exported symbol '"
                         + e.member + "'");
                return ErrorSemType::make();
            }
            // ---- bug-152：别名 import 的**构造函数**作为值（`let k = lib.Box`）----
            //   别名 ctor 在符号表里的形态是「TypeAlias + ctorDeclared」（`importExports`
            //   的 ctor 段与 types 段共用同一个 TypeAlias 符号，见 SemAnalyzer.cpp 的
            //   ctorSymName 合并）⇒ 与 `inferIdentifier` 的 TypeAlias 分支
            //   （ExprInfer.cpp:179-192）**同构**地物化 ctor 签名的 FuncSemType。
            //   非 ctor 的普通类型名**不在此列**（继续走下面的静默路径，理由见下方注释）。
            if (imported->kind == SymKind::TypeAlias && imported->ctorDeclared) {
                auto ft = std::make_unique<FuncSemType>();
                for (auto& p : imported->ctorParams)
                    ft->paramTypes.push_back(p.type ? p.type->clone() : ErrorSemType::make());
                const SemType* ret = imported->ctorReturnType ? imported->ctorReturnType.get()
                                                             : imported->type.get();
                ft->returnType = ret ? ret->clone() : NoneSemType::make();
                ft->throws = imported->throws;
                return ft;
            }
            // bug-219（2026-12-20 裁定 (a)）：别名导入的**非构造器类型名**作值
            //   （`let c: Callable = lib.Pair`，Pair 为无显式 ctor 的字段 record）此前静默
            //   落到末尾 ErrorSemType（Sema 放行）⇒ CodeGen 生成 `lib->Pair` 坏 C++。
            //   与本地 `inferIdentifier` 对 TypeAlias 作值的诊断对齐（ExprInfer.cpp:190），
            //   报同款干净诊断。合法值位置（enum 变体 `lib.Color.Red` 的外层 `lib.Color`）
            //   已在函数开头 variantEnum 分支拦截，不进本分支；接口（kind=Interface）不在
            //   本条件内，保持既有静默路径不变。
            if (imported->kind == SymKind::TypeAlias && !imported->ctorDeclared) {
                error(e, "cannot use type '" + e.member + "' as a value");
                return ErrorSemType::make();
            }
            // 其余种类（Interface 类型名等）保持既有静默路径：
            // 由下游（类型位置）自行判定，本缺陷不介入。
        }
    }
    auto objType = inferExpr(*e.object);
    if (auto* rec = dynamic_cast<const RecordSemType*>(objType.get())) {
        for (auto& f : rec->fields) {
            if (f.name == e.member) {
                return f.type ? f.type->clone() : ErrorSemType::make();
            }
        }
        // feature-06（阶段 C）：字段未命中 → 查方法表（方法值一等化 p.next）。
        // 方法值 FuncSemType 供非调用位置引用（let h = p.next; h()）；
        // 调用形态 p.next(...) 是 MethodCallExpr（独立 AST 节点，走 inferMethodCall，
        // 不经本函数）→ 既有调用路径零影响。CodeGen 对方法值 MemberAccess 生成
        // __mv_N 包装（cap_recv 槽），见 genMemberAccess。
        if (auto* m = findRecordMethod(rec->canonicalName, e.member)) {
            auto ft = std::make_unique<FuncSemType>();
            for (auto& pt : m->paramTypes)
                ft->paramTypes.push_back(pt ? pt->clone() : nullptr);
            ft->returnType = m->returnType ? m->returnType->clone() : NoneSemType::make();
            ft->throws = m->throws;
            return ft;
        }
        error(e, "record type " + rec->toString() + " has no field '" + e.member + "'");
        return ErrorSemType::make();
    }
    // 内置无字段类型（string / [T]）：属性集合为空，任何 .xxx 属性访问都报干净错误。
    // 修复 `.length` 意外暴露——此前 Sema 静默放行 + CodeGen 无脑生成 obj->xxx +
    // C++ 运行时字段同名（GcString::length / Array<T>::length）三层巧合使 .length 可用。
    std::string typeKey;
    if (auto* p = dynamic_cast<const PrimSemType*>(objType.get())) {
        // bug-40：int/float/bool 也设 typeKey → 报 "has no member" 干净错误，
        // 不再静默放行生成 x->foo 坏 C++（与 bug-08 方法调用修复同源）。
        switch (p->kind) {
            case PrimSemType::String: typeKey = "string"; break;
            case PrimSemType::Int:    typeKey = "int";    break;
            case PrimSemType::Float:  typeKey = "float";  break;
            case PrimSemType::Bool:   typeKey = "bool";   break;
        }
    } else if (dynamic_cast<const ListSemType*>(objType.get())) {
        typeKey = "[T]";
    }
    if (!typeKey.empty()) {
        std::string typeName = (typeKey == "[T]") ? "array" : typeKey;
        // "use 'len()' instead" 提示仅对拥有 len() 的 string/[T] 有意义；
        // int/float/bool 无任何成员，报错主体已足够定位。
        std::string msg = "type '" + typeName + "' has no member '"
                          + std::string(e.member) + "'";
        if (typeKey == "string" || typeKey == "[T]")
            msg += "; use 'len()' instead";
        error(e, msg);
        return ErrorSemType::make();
    }
    // bug-68：Union receiver 字段直访（h.v.x，v: int | Point）——按「任一 record
    // 变体含该字段」校验字段存在性；命中的变体字段类型合并返回（单命中即该类型，
    // 多命中并集，同 inferIndexExpr 的联合合并语义）。字段不存在 → 干净报错引导
    // 用户先 match 提取（此前静默放行 → CodeGen 生成 Variant<...>.x 坏 C++）。
    if (auto* u = dynamic_cast<const UnionSemType*>(objType.get())) {
        std::vector<std::unique_ptr<SemType>> hitTypes;
        for (auto& v : u->variants) {
            if (!v) continue;
            auto* rec = dynamic_cast<const RecordSemType*>(v.get());
            if (!rec) continue;
            for (auto& f : rec->fields) {
                if (f.name == e.member) {
                    hitTypes.push_back(f.type ? f.type->clone() : ErrorSemType::make());
                    break;
                }
            }
        }
        if (hitTypes.empty()) {
            error(e, "union type " + u->toString() + " has no field '"
                     + std::string(e.member) + "' (extract the variant first with 'match')");
            return ErrorSemType::make();
        }
        if (hitTypes.size() == 1) return hitTypes[0]->clone();
        auto ures = std::make_unique<UnionSemType>();
        auto push = [&](std::unique_ptr<SemType>&& t) {
            for (auto& v : ures->variants)
                if (v && v->equals(*t)) return;
            ures->variants.push_back(std::move(t));
        };
        for (auto& t : hitTypes) push(std::move(t));
        // 去重后仅剩一个变体（如 Point.x / Other.x 同为 int）→ 直接返回该类型，
        // 否则会得到单变体 UnionSemType（toString 与 PrimSemType 同名但不等价，
        // 后续赋值兼容性判定失败）。
        if (ures->variants.size() == 1) return ures->variants[0]->clone();
        return ures;
    }
    // enum v1.1（L-4 / T5-C2）：enum 值的成员访问没有合法面（enum 方法走 MethodCallExpr /
    //   inferMethodCall，不经本函数）⇒ 显式报错，取代此前的静默 ErrorSemType。
    //   静默吞错会让下游 `let` 的 containsErrorElement 级联（StmtChecker.cpp:168 一带）
    //   抢在真正的错误之前 ⇒ 首条错误指向无关语句。此处置为报错后，级联的
    //   `!diag_.hasErrors()` 守卫自动不再触发（§6 Step 8 / §8 T5）。
    if (auto* en = dynamic_cast<const EnumSemType*>(objType.get())) {
        error(e, "enum value of type '" +
                 (en->canonicalName.empty() ? en->name : en->canonicalName) +
                 "' has no member '" + e.member + "'");
        return ErrorSemType::make();
    }
    // 接口类型或其他：允许成员访问（编译时无法确定）
    return ErrorSemType::make();
}

std::unique_ptr<SemType> SemAnalyzer::inferIndexExpr(const IndexExpr& e) {
    // 尽力模式防御：`()[0]` 等 object 解析失败（同 inferMethodCall）→ 干净报错而非崩溃
    if (!e.object) {
        error(e, "expected expression before index");
        return ErrorSemType::make();
    }
    auto objType = inferExpr(*e.object);
    if (auto* list = dynamic_cast<const ListSemType*>(objType.get())) {
        if (e.index) (void)inferExpr(*e.index);
        return list->elementType ? list->elementType->clone() : ErrorSemType::make();
    }
    // bug-41：int/float/bool 值类型不可索引 → 干净报错，不再静默放行生成
    // `(*x)[0]` 坏 C++（与 bug-08/bug-40 值类型成员/方法修复同源）。
    if (auto* p = dynamic_cast<const PrimSemType*>(objType.get())) {
        if (e.index) (void)inferExpr(*e.index);
        // bug-164：`string` 同样不可索引。READMEs/ 全库**从未承诺**字符串索引
        // （字符串章节列出的操作是 `+` / `.slice(a,b)` / `.len()` / `==` / `str()`）；
        // 此前在这里对 String 静默放行 ⇒ CodeGen 发射 `(*s.get())[0]`，而 GcString 没有
        // `operator[]` ⇒ 到 g++ 才报 `no match for 'operator[]'`。
        // 修法口径（Lead 裁定）：Sema 拒绝，**不**给 GcString 补 operator[]——那等于凭空
        // 增加语言能力，且与 `.len()` 的字节口径、for-in（bug-163）的码点口径都会打架。
        if (p->kind == PrimSemType::String) {
            error(e, "'string' does not support indexing; use '.slice(i, i+1)'");
            return ErrorSemType::make();
        }
        error(e, "type '" + p->toString() + "' is not indexable");
        return ErrorSemType::make();
    }
    // P4：联合接收者索引——各 ListSemType 变体的元素类型并集（与 inferMethodCallOnVariant 合并一致）
    if (auto* u = dynamic_cast<const UnionSemType*>(objType.get())) {
        if (e.index) (void)inferExpr(*e.index);
        std::vector<std::unique_ptr<SemType>> elems;
        for (auto& v : u->variants) {
            if (!v) continue;
            if (auto* ls = dynamic_cast<const ListSemType*>(v.get())) {
                if (ls->elementType) elems.push_back(ls->elementType->clone());
            }
        }
        if (elems.empty()) return ErrorSemType::make();
        if (elems.size() == 1) return elems[0]->clone();
        auto ures = std::make_unique<UnionSemType>();
        auto push = [&](std::unique_ptr<SemType>&& t) {
            for (auto& v : ures->variants)
                if (v && v->equals(*t)) return;
            ures->variants.push_back(std::move(t));
        };
        for (auto& t : elems) push(std::move(t));
        return ures;
    }
    // 泛型或其他：编译时无法确定元素类型
    return ErrorSemType::make();
}

// target / 初始值表达式的【根 Identifier】：沿 MemberAccessExpr / IndexExpr 链回溯
const Identifier* SemAnalyzer::rootIdentifierOf(const ASTNode& e) const {
    const ASTNode* cur = &e;
    while (cur) {
        if (auto* id = dynamic_cast<const Identifier*>(cur)) return id;
        if (auto* ma = dynamic_cast<const MemberAccessExpr*>(cur)) { cur = ma->object.get(); continue; }
        if (auto* ix = dynamic_cast<const IndexExpr*>(cur))        { cur = ix->object.get(); continue; }
        return nullptr;   // 调用/字面量/构造 ⇒ 无根（返回值逃逸见 §4.9-已知限制-3）
    }
    return nullptr;
}

// 表达式是否「根来源是 enum 变体值」（用于 readOnly 传播与写检查）
bool SemAnalyzer::enumValueRootOf(const ASTNode* e) const {
    if (!e) return false;
    auto* root = rootIdentifierOf(*e);
    if (!root) return false;
    auto* sym = symtab_.lookup(root->name);
    if (!sym) return false;
    if (sym->readOnly) return true;                       // 别名传播
    return sym->type && dynamic_cast<const EnumSemType*>(sym->type.get()) != nullptr;
}

std::unique_ptr<SemType> SemAnalyzer::inferAssign(const AssignExpr& e) {
    // const 绑定不可重新赋值
    if (e.target) {
        if (auto* id = dynamic_cast<const Identifier*>(e.target.get())) {
            if (auto* sym = symtab_.lookup(id->name)) {
                if (sym->isConst) {
                    error(e, DiagCode::E015_ConstReassign,
                          "cannot reassign to const binding '" + id->name + "'",
                          "use 'let' instead of 'const' if you need to reassign");
                }
            }
        }
        // enum 深只读（§4.4-⑥）：写【值图】一律编译期错误。
        // 规则：target 不是裸 Identifier（即 MemberAccessExpr / IndexExpr 形态）且其根来源
        //       是 enum 变体值 ⇒ 报错；裸 Identifier 的重绑定按既有 isConst 规则（let 语义不变）。
        //       目标自身直接是 enum 值表达式（如 `Color.Red.x = 1`）同样拦截。
        if (!dynamic_cast<const Identifier*>(e.target.get())) {
            if (enumValueRootOf(e.target.get())) {
                error(e, "cannot modify a read-only value derived from an enum variant "
                         "(enum variant values are deeply read-only, including nested "
                         "records and arrays)");
            }
        }
    }
    // 尽力模式防御：`x = match 5` 等赋值 RHS parseExpr 失败（parseExprStmt L409
    // 不检查 parseExpr 返回值）→ value 为 null → 干净报错而非空指针崩溃
    if (!e.target) {
        error(e, "expected expression as assignment target");
        return ErrorSemType::make();
    }
    if (!e.value) {
        error(e, "expected expression after '='");
        return ErrorSemType::make();
    }
    auto targetTy = inferExpr(*e.target);
    // 期望类型 = 目标变量类型：空列表 / none() 可从目标类型反推元素（如 xs: [int]; xs = []）
    auto valueTy  = inferExpr(*e.value, targetTy.get());
    // #1（决策 A）：record 字面量赋值 RHS（含数组下标目标 pts[i] = {..}）——期望
    // targetTy 已传入做字段反推，但 canonicalName 需 propagateCanonicalName 写入，
    // 否则 genRecordExpr 读不到具体类型退化为 designated init
    if (targetTy && isRecordLiteralArg(*e.value)) {
        typeStore_.push_back(targetTy->clone());
        propagateCanonicalName(*e.value, typeStore_.back().get());
    }
    // bug-66：赋值 RHS 为 None 返回调用（推断纯 NoneSemType 且非显式 none()/None 值）
    // → None 返回 = void 语义无值可绑。目标含 None 变体（int|None / Optional<T>）时
    // isAssignable 放行 → CodeGen void 表达式赋 variant 坏 C++ → 干净报错（与 #63
    // let/const 声明拒同源）。显式 none()/None（isNoneValueInitializer）为 NoneType
    // 值语义仍放行；目标不含 None（isAssignable false）走下方既有 type mismatch；
    // 目标为 error（undefined 标识符等已有诊断）不叠加。
    const bool noneReturnValue = !dynamic_cast<const ErrorSemType*>(targetTy.get())
        && !isNoneValueInitializer(e.value.get())
        && dynamic_cast<const NoneSemType*>(valueTy.get());
    if (noneReturnValue && isAssignable(*targetTy, *valueTy)) {
        error(e, "cannot bind 'None' return value in assignment; use a union annotation like 'int | None'");
    } else if (!isAssignable(*targetTy, *valueTy)) {
        // UX（bug-80 结案）：联合类型值赋给非联合目标（同 let/const 声明的收窄场景）
        // 追加 match 提取指引；普通不匹配保持原样。仅改诊断文本，判定不动。
        if (dynamic_cast<const UnionSemType*>(valueTy.get())) {
            error(e, "assignment type mismatch: cannot assign '" + valueTy->toString() + "' to '" + targetTy->toString() + "'",
                  "the value has a union type; extract the desired variant first with a 'match' expression");
        } else {
            error(e, "assignment type mismatch: cannot assign '" + valueTy->toString() + "' to '" + targetTy->toString() + "'");
        }
    } else if (!diag_.hasErrors()
               && rejectPolymorphicCallableInit(*targetTy, *valueTy, *e.value)) {
        // feature-21 P8 收口（s6-fix3 T2，方案 B）：把**多态函数值**（签名含自由泛型）
        // 赋给已有的 `Callable` 变量（`c = make_mapper()`）与 let 标注同语义 ⇒
        // 编译期拒绝（判据/文案与 checkLetDecl 同源：rejectPolymorphicCallableInit）。
        // 本分支恒已报错；下方 origins 传播点有 `!diag_.hasErrors()` 守卫，不会再 join。
        // 不误伤：`c = single`（具体签名）/ `c = c1`（Callable 拷贝）不命中判据②③。
    }
    // 目标类型有效但值仍含不可解析元素（如赋值目标自身类型错误时目标为 error 类型，
    // 此时由目标的 undefined identifier 等错误主导，不再叠加）→ 干净报错拦截 error_type 泄漏
    // （!diag_.hasErrors() 守卫：value 自身已报错（如 s.length 报无成员）时不再叠加）
    if (!dynamic_cast<const ErrorSemType*>(targetTy.get())
        && !diag_.hasErrors()
        && containsErrorElement(valueTy.get())) {
        error(e, "cannot infer element type from assignment; add explicit type annotation (e.g. let xs: [int] = []; xs = [])");
    }

    // feature-06（阶段 C）传播点 3：Callable 变量重赋值 → 符号类型 origins = 旧 ∪ 新
    //（流不敏感近似，恒有限——同变量多次赋不同签名逐步并集）。CodeGen 调用 c(1) 的
    // 静态检查/包装按并集进行。
    if (!diag_.hasErrors() && targetTy
        && !dynamic_cast<const ErrorSemType*>(targetTy.get())) {
        if (auto* id = dynamic_cast<const Identifier*>(e.target.get())) {
            if (auto* sym = symtab_.lookup(id->name)) {
                if (auto* ct = dynamic_cast<const CallableSemType*>(sym->type.get())) {
                    // 🔴 修复（s6-fix2）：旧 `sym->type` 可能已被**裸指针**引用——
                    //   `checkLetDecl` 的 `propagateCanonicalName(*decl.initializer, sym->type.get())`
                    //   会把初始化器节点的 `inferredType` 直接指向它（CanonicalPropagation 叶节点
                    //   兜底 `expr.inferredType = type`）。若在此直接 `sym->type = ...` 覆盖释放旧
                    //   对象，`decl.initializer->inferredType` 变悬垂 ⇒ CodeGen
                    //   `genErasedInitValue` 读 vtable 即 SIGSEGV（实测 0xC0000005；
                    //   ASAN: heap-use-after-free，释放点即本行，使用点 genErasedInitValue）。
                    //   ⇒ 把旧对象的所有权移入 typeStore_（与其它「保活」点同源，寿命到
                    //   SemAnalyzer 析构），`ct` 仍有效可继续读 origins。
                    typeStore_.push_back(std::move(sym->type));
                    auto eff = std::make_unique<CallableSemType>();
                    eff->origins = ct->origins;
                    auto os = callableOriginsFromType(*valueTy);
                    joinOrigins(eff->origins, os);
                    sym->type = std::move(eff);
                }
            }
        }
    }

    return valueTy->clone();
}

std::unique_ptr<SemType> SemAnalyzer::inferErrorPropagation(const ErrorPropagationExpr& e) {
    if (!currentFunctionThrows_ && insideTry_ == 0) {
        // 批 F（F5 / CT_R3 §9.8）：与 checkThrowStmt 同口径 —— spawn 体内给三条出路 help，
        //   其它位置给通用的 throws/try-catch 出路（原文案不变，兼容既有断言）。
        if (insideSpawnBody()) {
            error(e, "'!' used in non-throwing function", spawnTaskBodyThrowsHint());
        } else {
            error(e, "'!' used in non-throwing function",
                  "add 'throws' to the function signature or wrap the expression in 'try { ... } catch (e) { ... }'");
        }
    }
    // 尽力模式防御：`!` 前无合法表达式（parseExpr 失败，parseCall 返回 null 被
    // ErrorPropagationExpr 包装）→ 干净报错而非空指针崩溃
    if (!e.expr) {
        error(e, "expected expression before '!'");
        return ErrorSemType::make();
    }
    return inferExpr(*e.expr);
}

std::unique_ptr<SemType> SemAnalyzer::inferPipe(const PipeExpr& e) {
    // 批 B（B4，2026-12-14）：裁定 (b) —— **`|>` 语义未实现，Sema 明确拒绝**。
    //   原实现 `a |> f` 只推断两侧并返回 right 的类型（左边的求值结果被静默丢弃）
    //   ⇒ 语义错误却零诊断。Parser 的 parsePipe 保留（语法已解析、语义未实现）。
    //   报错后仍推断两侧（让子表达式自身诊断照常报出），返回 ErrorSemType 向上传播，
    //   防止上层把 `|>` 表达式当正常值继续做类型推断（不静默继续）。
    error(e, "'|>' is not supported yet");
    (void)inferExpr(*e.left);
    (void)inferExpr(*e.right);
    return ErrorSemType::make();
}

std::unique_ptr<SemType> SemAnalyzer::inferConditional(const ConditionalExpr& e,
                                                       const SemType* expected) {
    // cond / elseBranch 由 parseConditional 保证非空（L60/L67）；thenBranch 由
    // L64 parseExpr() 不检查 null（`a ? : b` / `a ? }` 场景可为 null）→ 尽力模式防御
    if (!e.thenBranch) {
        error(e, "expected expression after '?'");
        return ErrorSemType::make();
    }
    auto condTy = inferExpr(*e.cond);
    if (!isAssignable(*boolType(), *condTy)) {
        error(*e.cond, "condition of '?:' must be bool, got '" + condTy->toString() + "'");
    }
    // #1（决策 A）：期望类型传播到两分支（`let p: Point = flag ? {..} : {..}`、
    // 字段值/实参等表达式上下文）——否则分支 record 无上下文报错、canonicalName 空
    auto thenTy = inferExpr(*e.thenBranch, expected);
    auto elseTy = inferExpr(*e.elseBranch, expected);
    // #1：分支 record 字面量 canonicalName 写入（inferRecordExpr 只按期望反推字段、
    // 不写 canonicalName；propagateCanonicalName 分支下钻兜底）
    if (expected) {
        typeStore_.push_back(expected->clone());
        const SemType* expStored = typeStore_.back().get();
        if (isRecordLiteralArg(*e.thenBranch))
            propagateCanonicalName(*e.thenBranch, expStored);
        if (isRecordLiteralArg(*e.elseBranch))
            propagateCanonicalName(*e.elseBranch, expStored);
    }
    // 单向兼容（Java JLS 15.25）：else 可赋给 then → 返回 then；否则 then 可赋给 else → 返回 else
    // bool 两分支互转成立 → 返回 bool（通用逻辑覆盖）
    // 数值提升自动生效：isAssignable(float, int)=true → `cond ? 1 : 2.0` 经
    // 第二分支返回 float；`cond ? 2.0 : 1` 经第一分支返回 float（两分支数值混合必走对侧提升）
    if (isAssignable(*thenTy, *elseTy)) return thenTy->clone();
    if (isAssignable(*elseTy, *thenTy)) return elseTy->clone();
    error(*e.thenBranch, "incompatible '?:' branches: '" + thenTy->toString() +
          "' vs '" + elseTy->toString() + "'");
    return ErrorSemType::make();
}

// ============================================================
// 闭包表达式类型推断
// ============================================================

std::unique_ptr<SemType> SemAnalyzer::inferFunExpr(const FunExpr& e,
                                                   const SemType* expected) {
    // 1. 构建参数类型列表（支持从期望 FuncSemType 反推）
    const auto* eft = dynamic_cast<const FuncSemType*>(expected);
    std::vector<std::unique_ptr<SemType>> paramTypes;
    for (size_t i = 0; i < e.params.size(); ++i) {
        auto& p = e.params[i];
        if (p.type) {
            paramTypes.push_back(resolveType(*p.type));
        } else if (eft && i < eft->paramTypes.size() && eft->paramTypes[i]) {
            paramTypes.push_back(eft->paramTypes[i]->clone());   // 从期望类型反推
        } else {
            error(e, "closure parameter '" + p.name + "' requires an explicit type annotation");
            paramTypes.push_back(ErrorSemType::make());
        }
    }

    // 2. 获取返回类型：标注 > 期望返回类型 > None
    std::unique_ptr<SemType> returnType;
    if (e.returnType) {
        returnType = resolveType(*e.returnType);
        // P1-2：保存解析后的闭包返回类型到 returnType->inferredType（typeStore_ 保活），
        // 供 CodeGen genFunExpr 读取（currentReturnVariantCppTypes_ / HasNoneVariant_ 装箱）
        typeStore_.push_back(returnType->clone());
        const_cast<FunExpr&>(e).returnType->inferredType = typeStore_.back().get();
    } else if (eft && eft->returnType) {
        returnType = eft->returnType->clone();
    } else {
        returnType = NoneSemType::make();
    }

    // 3. 推入新作用域并检查函数体 —— 参数符号必须用推断后的 paramTypes[i]
    symtab_.enterScope(ScopeKind::Function);
    // G4：收集闭包签名引用的泛型参数名（含从期望反推的类型），压入泛型函数栈——
    // 栈保留外层泛型函数签名（闭包继承），闭包体内 containsUnresolvedGeneric 据此
    // 判定 T 可引用（如 compose 返回闭包内 t(current) 的 T，由外层调用者绑定 int）
    std::vector<std::string> fnGenerics;
    for (auto& pt : paramTypes) collectGenericNames(pt.get(), fnGenerics);
    collectGenericNames(returnType.get(), fnGenerics);
    fnGenericStack_.push_back(std::move(fnGenerics));
    for (size_t i = 0; i < e.params.size(); ++i) {
        Symbol sym;
        sym.kind = SymKind::Parameter;
        sym.name = e.params[i].name;
        sym.type = paramTypes[i]->clone();
        symtab_.define(std::move(sym));
    }
    if (e.body) {
        // 用 FnCtxGuard 保存/恢复外层上下文（闭包体内 return 检查使用闭包自身返回类型）
        FnCtxGuard fc(*this, returnType->clone(), e.throws);
        checkBlock(*e.body);
        // 漏 return 检查：非 None 返回类型闭包必须所有路径显式 return
        // （与 checkFunBody/checkMethodBody 对齐；否则 CodeGen 生成 no-return
        //  lambda → g++ 插 ud2，运行时崩溃）
        if (!dynamic_cast<const NoneSemType*>(returnType.get())
            && !dynamic_cast<const ErrorSemType*>(returnType.get())
            && !blockAllPathsReturn(*e.body)) {
            error(e, "closure must return a value on all paths (missing explicit return)");
        }
    }
    fnGenericStack_.pop_back();
    symtab_.exitScope();

    // 4. 构造并返回 FuncSemType
    auto fst = std::make_unique<FuncSemType>();
    fst->paramTypes = std::move(paramTypes);
    fst->returnType = std::move(returnType);
    fst->throws = e.throws;
    return fst;
}

// ============================================================
// match 穷尽性检查
// ============================================================

// `lib.Color.Red` / `Color.Red` / `Red`（ConstantPattern{MemberAccessExpr}）→ 变体名；
//   G3（FC4-4，N-34）：统一走 meta::enumVariantNameOfAccess（与 CodeGen StmtMatch 常量分支
//   同一 helper）——enum 身份按 SymbolKey（经 resolveTypeKey → 本地表 / CrossModuleContext）
//   比对，alias.Name / ns::Name / 裸名由 SymbolKey 归一，不再只认 `Color.Red` 的 Identifier 形态。
std::string SemAnalyzer::enumVariantNameOfAccess(const ASTNode* e, const EnumSemType& en) const {
    return meta::enumVariantNameOfAccess(en, e, [this](const std::string& sp) {
        return resolveTypeKey(sp);
    });
}

// 名是否是当前 enum 的变体（判据唯一真源 = enumHasVariant，SemType.h）
bool SemAnalyzer::isEnumVariant(const EnumSemType& en, const std::string& name) const {
    return enumHasVariant(en, name);
}

// 名是否是【已声明】的类型名（内置类型名 / None / 符号表命中 TypeAlias / Interface / GenericParam）。
// 判据刻意【不调用 resolveNamedType】（它会 clone 类型并可能触发自引用占位逻辑）——
// 只回答「这个名字是否已被声明为类型」，供 §4.4-⑧ 的裸名定向解析使用。
bool SemAnalyzer::isDeclaredTypeName(const std::string& name) const {
    if (name == "None") return true;
    // 内置类型名（int / string / Io / Path / Iterator …）：与 resolveNamedType 前两步同口径
    auto builtin = semTypeFromAuraName(name);
    if (!dynamic_cast<const ErrorSemType*>(builtin.get())) return true;
    auto* sym = symtab_.lookup(name);
    if (sym && (sym->kind == SymKind::TypeAlias || sym->kind == SymKind::Interface ||
                sym->kind == SymKind::GenericParam))
        return true;
    return false;
}

bool SemAnalyzer::isMatchExhaustive(const SemType& matchedType,
                                     const std::vector<MatchCase>& cases) {
    // 联合类型：每个 variant 必须在 cases 中被覆盖
    if (auto* u = dynamic_cast<const UnionSemType*>(&matchedType)) {
        for (auto& variant : u->variants) {
            if (!variant) continue;
            bool covered = false;
            // G3（FC4-4，N-33）：变体身份 = SymbolKey（Sema 侧 resolveTypeKey 与 CodeGen
            //   CgModuleEnv::resolveTypeIdentity 同源落 CrossModuleContext）；跨模块 lib.U
            //   的 A/B 与模式拼写（裸名 / alias.Name / alias::Name）按身份比对。
            const auto variantKey = meta::typeIdentityOfSemType(
                *variant, [this](const std::string& sp) { return resolveTypeKey(sp); });
            for (auto& c : cases) {
                if (auto* tp = dynamic_cast<const TypePattern*>(c.pattern.get())) {
                    const auto patKey = resolveTypeKey(tp->typeName);
                    if (variantKey && patKey && *variantKey == *patKey) {
                        covered = true;
                        break;
                    }
                    // 任一侧无法解析为符号身份（匿名 record / 未绑定泛型等）⇒ 保留既有
                    //   SemType 等价兜底（不参与跨模块身份判定）。
                    if (!variantKey || !patKey) {
                        auto resolved = resolveNamedType(tp->typeName);
                        if (resolved && resolved->equals(*variant)) {
                            covered = true;
                            break;
                        }
                    }
                }
                if (auto* cp = dynamic_cast<const ConstantPattern*>(c.pattern.get())) {
                    if (cp->value) {
                        // None literal
                        if (dynamic_cast<const NoneLiteral*>(cp->value.get()) &&
                            dynamic_cast<const NoneSemType*>(variant.get())) {
                            covered = true;
                            break;
                        }
                    }
                }
                // P5：`|` 分组视为单个 case，递归检查各 alt（仅常量，Parser 已拦类型模式）
                if (auto* gp = dynamic_cast<const GroupPattern*>(c.pattern.get())) {
                    for (auto& alt : gp->alts) {
                        auto* acp = dynamic_cast<const ConstantPattern*>(alt.get());
                        if (acp && acp->value &&
                            dynamic_cast<const NoneLiteral*>(acp->value.get()) &&
                            dynamic_cast<const NoneSemType*>(variant.get())) {
                            covered = true;
                            break;
                        }
                    }
                    if (covered) break;
                }
                if (dynamic_cast<const WildcardPattern*>(c.pattern.get())) {
                    covered = true;
                    break;
                }
            }
            if (!covered) return false;
        }
        return true;
    }
    // enum：每个 variant 必须被覆盖（§4.4-⑧）；不改动下方「非联合类型：默认穷尽」契约
    if (auto* en = dynamic_cast<const EnumSemType*>(&matchedType)) {
        for (auto& v : en->variants) {
            bool covered = false;
            for (auto& c : cases) {
                // `_` 兜底
                if (dynamic_cast<const WildcardPattern*>(c.pattern.get())) { covered = true; break; }
                // 裸名（Parser 侧为 TypePattern；定向解析见 checkMatchStmt）
                if (auto* tp = dynamic_cast<const TypePattern*>(c.pattern.get())) {
                    // 🔴 bug-107（三处同源之②）：**先查变体表**（resolveBareEnumPattern，SemType.h 唯一真源）。
                    //   同名变体（`enum type Foo = { Foo, Bar }` 的裸名臂 `Foo`）旧代码先命中
                    //   「typeName == 枚举名 ⇒ covered」⇒ 判全覆盖 ⇒ 漏臂也不报（静默的另一半）。
                    //   ① `Color v`（varName 非空）⇒ 整型兜底（吞掉全部变体）
                    //   ② 纯裸名命中变体表        ⇒ 只覆盖同名变体
                    //   ③ 裸枚举名 / 其他        ⇒ 裸枚举名 = 整型兜底；其他不覆盖（既有行为）
                    const BareEnumPatternKind kind =
                        resolveBareEnumPattern(*en, tp->typeName, !tp->varName.empty());
                    if (kind == BareEnumPatternKind::TypeAll) { covered = true; break; }
                    if (kind == BareEnumPatternKind::Variant && tp->typeName == v.name) {
                        covered = true; break;
                    }
                }
                // 限定名 `Color.Red`（ConstantPattern{MemberAccessExpr}）
                if (auto* cp = dynamic_cast<const ConstantPattern*>(c.pattern.get())) {
                    if (enumVariantNameOfAccess(cp->value.get(), *en) == v.name) { covered = true; break; }
                }
                // `|` 分组（Parser 只允许常量模式分组；限定名与裸名都可能出现）
                if (auto* gp = dynamic_cast<const GroupPattern*>(c.pattern.get())) {
                    for (auto& alt : gp->alts) {
                        if (auto* acp = dynamic_cast<const ConstantPattern*>(alt.get())) {
                            if (enumVariantNameOfAccess(acp->value.get(), *en) == v.name) {
                                covered = true; break;
                            }
                        }
                        if (auto* atp = dynamic_cast<const TypePattern*>(alt.get())) {
                            // bug-107 同源：分组内的裸名/类型模式按同一判定顺序（resolveBareEnumPattern）
                            const BareEnumPatternKind gkind =
                                resolveBareEnumPattern(*en, atp->typeName, !atp->varName.empty());
                            if (gkind == BareEnumPatternKind::TypeAll ||
                                (gkind == BareEnumPatternKind::Variant && atp->typeName == v.name)) {
                                covered = true; break;
                            }
                        }
                    }
                    if (covered) break;
                }
            }
            if (!covered) return false;
        }
        return true;
    }
    // 批 D（D2，2026-12-14）：Optional 也参与穷尽检查（§9.4：缺 None 分支原来静默落空，
    //   编译通过、运行只走 some 分支，none 被跳过）。口径与 union/enum 一致：
    //   Some / None 两个变体都必须被覆盖。
    //   · 双形态识别：OptionalSemType（`T | None` 堆类型折叠）+ GenericSemType{name=="Optional"}
    //     （显式 `Optional<T>` 注解物化，见 test_sema_optional.cpp:647-651）。
    //   · None 覆盖：None 常量（`|` 分组内含亦可）/ `_` 通配符。
    //   · Some 覆盖：TypePattern（CodeGen StmtMatch.cpp:265-266 对 Optional 的类型模式
    //     cond 恒为 `!is_none()`，即吞掉整个 some）/ `_` 通配符；常量模式（如 `5 =>`）
    //     只命中 `unwrap()==5`，不覆盖整个 some。
    //   · `_` 同时覆盖两个变体（test_sema_optional.cpp:761 `int v / _` 不误红）。
    bool optionalMatched = dynamic_cast<const OptionalSemType*>(&matchedType) != nullptr;
    if (!optionalMatched) {
        if (auto* g = dynamic_cast<const GenericSemType*>(&matchedType))
            optionalMatched = g->name == "Optional";
    }
    if (optionalMatched) {
        bool noneCovered = false;
        bool someCovered = false;
        for (auto& c : cases) {
            // `_` 通配符兜底：两个变体一并覆盖
            if (dynamic_cast<const WildcardPattern*>(c.pattern.get())) {
                noneCovered = true;
                someCovered = true;
                break;
            }
            auto coverOf = [&](const Pattern* p) {
                if (!p) return;
                if (auto* cp = dynamic_cast<const ConstantPattern*>(p)) {
                    if (cp->value && dynamic_cast<const NoneLiteral*>(cp->value.get()))
                        noneCovered = true;
                } else if (dynamic_cast<const TypePattern*>(p)) {
                    someCovered = true;
                }
            };
            coverOf(c.pattern.get());
            if (auto* gp = dynamic_cast<const GroupPattern*>(c.pattern.get()))
                for (auto& alt : gp->alts) coverOf(alt.get());
        }
        return noneCovered && someCovered;
    }
    // 非联合类型：默认穷尽
    return true;
}

} // namespace Aura

---
type: review_report
kind: plan_review
plan_file: plan/n26_channel_receive_optional_plan.md
reviewer:
  - f24-b6-scout
status:
  - approved
severity:
  - minor
review_date: 2026-12-23
tags:
  - plan_review
  - code_audit
  - dependency_check
  - Sema
  - CodeGen
  - Runtime
  - GC
---

# 【N-26 协程 channel.receive() → Optional<T>】[x] **Plan 审查报告（v2 复审）：approved**

> **一句话摘要**：v2 已逐条落实 v1 的 C1–C9（Runtime 显式 alloc+写 value、Any kind 根、rt 确定性 GC 用例、test/rt 六文件、生成码断言重基线、A/B 单 DIFF 预期、旧探针历史化、非视图 for-in 缺口收窄、`optional.h` 自包含、链式 unwrap compile+run、文档分批）；v1 的 correctness/编译 blocker 均已消除。**裁决：approved**。下列「非阻塞实现注意」请在实施时顺手遵守，无需再改 plan。

## 1. 复审范围

- 复审对象：`plan/n26_channel_receive_optional_plan.md`（v2，全文 139 行）
- 核对代码：当前 HEAD `4622c64` 的 `runtime/builtin/{channel,optional,thread_channel,variant,reflect}.h`、`runtime/aura_rt.h`、`runtime/gc/{alloc,compact,handles,root_frame,gc}.h/.cpp`、`runtime/task.h`、`src/Sema/{BuiltinRegistry.h,SemTypeUtils.cpp,Checker/CallInfer.cpp,Checker/StmtFlow.cpp,Checker/ExprInfer.cpp}`、`src/CodeGen/{ExprMethodCall,ExprClosure,StmtControl,StmtLet,UnionBoxing,StmtMatch,TypeMap,ExprGen}.cpp`、`test/rt/*`、`test/codegen/*`、`test/sema/*`、`example/used/{5,test_channel}.aura`、`scripts/fc4_repro/*`、`scripts/_tmp/b11_gen.py` 与基线目录。
- 本轮仅只读核对并更新本审查报告；未修改 plan/源码，未提交 git。

## 2. C1–C9 逐条核对

| 编号 | v2 落点 | 核对结果 |
|:---|:---|:---|
| **C1** Runtime GC 分配窗口 | §3.1 L45–L57、§3.4 L107、§5 L130 | ✅ 已落实 |
| **C2** `test/rt/` 六文件 + grep | §1 L25–L28、§3.4 L89/L96–L102、§5 L131 | ✅ 已落实 |
| **C3** 生成码断言/编号重基线 | §3.3 L82–L85、§5 L132 | ✅ 已落实 |
| **C4** A/B 单 DIFF 预期 | §4 L123–L124、§5 L133 | ✅ 已落实 |
| **C5** 旧探针历史 + 新目录 | §1 L30、§3.4 L110–L113、§4 L122、§5 L134 | ✅ 已落实 |
| **C6** 非视图 for-in 缺口收窄 | §2 L41（§2.8）、§3.3 L80、§3.4 L108、§5 L135 | ✅ 已落实 |
| **C7** `channel.h` include `optional.h` | §1 L18、§3.1 L45、§5 L136 | ✅ 已落实 |
| **C8** 链式 unwrap + 拼接 grep | §3.2 L64、§3.4 L89/L104、§5 L137 | ✅ 已落实 |
| **C9** 文档分批 | §1 L10–L11、§3.4 L114–L117、§5 L138 | ✅ 已落实 |

### C1 复核要点（关键设计）

1. **不再调用按值 `make_optional`**：v2 §3.1 L47 明确 `alloc` 前按 T 形态根化、`alloc` 后才写 `o->has_value_/o->value_`；并声明不改 `runtime/builtin/optional.h`（L56），与 v1 的 UAF 根因（`optional.h:92-98` 的 `T v` 栈拷贝不被 compact 更新）正面对上。
2. **四形态根覆盖 `try_flush + alloc`**：
   - 指针 T：`GcRootHandle<T> resultRoot(result, GcRootScope::ThreadLocal)`，alloc 后取 `resultRoot.get()`（L48）——Value 根在 compact 时更新 `val_`，不依赖 stale 的 `result`；
   - 接口视图 T：`GcRootHandle<GcObject*> resultRoot(result.self)`（Ref 根，`result.self` 原地更新），alloc 后 `o->value_ = result`（L49）；
   - Any T：`RootFrame` 仅在 `result.kind == Any::Kind::Ptr` 时登记 `&result.v.p`（L50）——修正了既有无条件根 Any union 的误扫风险；
   - GcPtrLayout 值类型：`RootFrame` 按 `offsets()` 逐偏移登记（L51）；
   - 纯值 T：`try_flush → alloc → move`（L52）。
3. **根生命周期**：L53 要求所有根句柄/`RootFrame` 在 `await_resume()` 返回前析构，恰好满足 `test/rt/test_fc4_channel_root.cpp:234` 等 `threadRootCount()` 断言；返还的 `Optional<T>*` 无 GC 点直到调用方帧槽/临时根化。
4. **`else` 分支**：L54 把 `len_ == 0` 标为 `closed_` 下的 none 返回，并要求注释保留「未关闭空通道不会到达此分支」的不变量；与 `channel.h:345-405` 的 `await_ready/suspend/try_flush` 协议一致。
5. **确定性 GC 测试**：L107 要求用 `fillGarbagePages`/`armForceGcOnNextAlloc` 在 `await_resume()` 前武装「下一次 alloc 触发 GC/compact」，覆盖 `channel<GcString*>`、接口视图、Any（含非 Ptr kind 不误扫）、`TwoGcValue`；这补上了 v1 指出的「Aura 层 receive 后再 gc_force 测不到内部 alloc 窗口」的缺口。所需 helper 已在 `test/rt/test_fc4_channel_root.cpp:111-126`、`test_fc4_gc_value_root.cpp:72-90` 存在。
6. **不改 gc/*、不用 compact guard**：L56–L57 符合 `runtime/gc/gc.h:183-192` 硬规矩。

### C2–C9 复核要点

- **C2**：L28 完整列出 `test_channel_send_closed.cpp:84-92`（含 r3 关闭空改 `is_none()`）、`test_coro_snapshot_wiring_p4b2.cpp:63`、`test_fc4_channel_awaiter_gate.cpp`、`test_fc4_channel_root.cpp`、`test_fc4_coro_param_root.cpp:89-91`、`test_fc4_gc_value_root.cpp:236-257`；L25/L89 改用 `receive\s*\(`，不再漏 `->receive`。`test_thread_channel_gc.cpp` 明确不受影响。
- **C3**：L83 点名 `SpawnClosureForInCoroChannelCoAwaitReceive`（当前 `:309` 断言 `ch->is_done()) break`、`:311` 断言 NOT `is_none()) break`）要改为新形态；L84 点名 Batch11/59 的 `cb(ch.receive().unwrap())` 及 `_a*` 编号重基线且不弱化；与源码现状吻合。
- **C4**：L124 明确 `b11_gen.py` 扫整个 `example/`、基线含 `used__test_channel.aura.cpp`，预期**恰好 1 个 DIFF**，`5.aura` 与其余零漂移；L123 另单独编译运行 `test_channel.aura` 比对输出；与 `example/used/test_channel.aura:4,16`、`example/used/5.aura`（全 sync.Channel）一致。
- **C5**：L30 将 26 与 01 组三个文件列为历史只读/不再可编译（准确：`str(Optional)` 被 Sema 拒；`string + Optional` 过 Sema 后在 g++ concat 模板失败）；L111–L113 新探针放新目录 `scripts/fc4_repro/26_coro_receive_optional/`，纯 for-in 旧探针列回归对照。
- **C6**：§2.8（L41）明确非视图 for-in 元素 GC 根化为既有缺口、N-26 不在本批扩展；L80 明确 `_opt` 只用于 `is_none()/unwrap()` 两步且无 GC 点、非视图不扩展；L108 明确 Aura 层只测 `channel<string>`/接口视图 receive+gc_force，`for-in` 仅 int/view 既有覆盖——与 v1 要求一致，不再有「伪装已修复」。
- **C7**：L45 在 `channel.h` 自包含 `optional.h`（放 error.h 后）；已核对 `optional.h → types.h/gc.h/ptr_layout.h/variant.h/error.h` 无环，且 `aura_rt.h:18/20/21` 的 include 顺序需要该自包含。
- **C8**：L104 新测试含 `ch.receive().unwrap()` 直接链式 compile+run；L64 说明 `str(Optional)` 被 Sema 拒但 `string + Optional` 只会在 g++ 暴露，L89 要求 grep 全部 `+`/`str` 拼接——已覆盖 v1 的盲区。
- **C9**：L114–L117 按「必须改/已正确」分组：必须改 `READMEs/11:119,700`、检查 §11.2、`03-types:194`、`builtins/channel.aurai`；已正确项明确列出不再误改。

## 3. 非阻塞实现注意（approved 附注，不要求再改 plan）

以下不构成 blocker，但实施时请顺手核对：

1. **Any kind 判定的可见性**：plan L50 以 `result.kind == Any::Kind::Ptr` 描述条件；`runtime/builtin/channel.h` 当前不包含 `reflect.h`，且 `aura_rt.h:18`（channel）早于 `:21`（reflect）。若在 `channel.h` 直接写未限定的 `Any::Kind::Ptr` 会因未声明而编译失败。请在 `if constexpr (detail::isCoroutineParamAny<T>::value)` 内用依赖写法（如 `T::Kind::Ptr`/`decltype(result)::Kind::Ptr`）或显式包含 `reflect.h` 并确认无环；不要把 `Any` 名称泄漏到非 Any 分支。
2. **确定性 GC 测试要确保武装的 GC 落在 Optional alloc 上**：`await_resume()` 先 `try_flush()` 再 `alloc`；若测试在 `Channel` 里放了待唤醒 receiver/sender（`RootTask evil` 之类），`try_flush()` 的嵌套 resume 可能先分配并消费 `armForceGcOnNextAlloc`。请用无挂起队列的白盒通道做「alloc 窗口」用例（或另设 try_flush 用例），避免假阳性。
3. **GcPtrLayout 偏移写法**：L51 的 `&result.<field>` 是概念写法；泛型 `T` 没有具名字段，按既有 `channel.h:391-395` 的 `reinterpret_cast<char*>(&result) + GcPtrLayout<T>::offsets()[i]` 登记即可，不要尝试 `result.<name>`。
4. **`test_channel.aura` 期望输出**：L123 列出的期望行遗漏了源码第 2 行的 `=== channel test ===`；按 L123 要求「与旧基线输出逐行比对」即可，若手工核对请把这行也纳入。
5. **`len_ == 0 && !closed_` 不变量**：L54 已要求注释说明；实现时可加 `assert(ch.get()->closed_)`（仅调试）或至少保持清晰注释，避免未来 spurious resume 静默返回 none。
6. **既有协议边界**：L58 记录的 `close()` 在 `senders_` 非空时不会唤醒已挂起 receiver，是 N-26 前既有行为；新增「关闭唤醒」测试按 L58 避免构造该形态即可，不需在本批改 `try_flush`。
7. **`_opt` 名字**：for-in 生成 `auto _opt = ...`；若用户循环变量恰为 `_opt` 存在同名遮蔽风险（sync.Channel 旧分支同样使用 `_opt`，非本批新引入）。如顺手可考虑唯一化生成名，但不是本批验收项。

## 4. 结论

**approved**。v2 已消除 v1 的全部阻塞项（尤其是 C1 的 `make_optional` 按值拷贝 UAF 与 C2 的 `test/rt` 遗漏）。请按 v2 实施；实施后按 §4 验证（全量、used 1..6 + `test_channel.aura` 输出、A/B 单 DIFF 解释、§3.4 确定性 GC/rt 用例）复核。无需再次修改 plan 后送审；若实施中发现与 v2 不同的阻塞问题再回报。

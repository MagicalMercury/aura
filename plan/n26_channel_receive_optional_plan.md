# N-26 实施计划：协程 `channel.receive()` 返回 `Optional<T>`

> 状态：v2（独立审查 `issues/review/n26_channel_receive_optional_plan_review.md` 已 approved；2026-12-23 已按本计划实施并由 Lead 复核：全量 2473/2473/0/0，A/B 仅 `used__test_channel.aura.cpp` 1 个预期 DIFF）  
> 依据：业主裁定（§4 ②，2026-12-22）：`(a) 改返回 Optional<T>`，在 FC4 结束后另立 feature/批做；本次（2026-12-23，FC4 已结束）开工。  
> 目标：让协程 `channel<T>.receive()` 的 Aura 类型/文档/运行时语义统一为 `Optional<T>`，与 `sync.Channel<T>.receive()` 对齐；**通道关闭且缓冲为空返回 `none()`，还有数据则返回 `some(value)`，空但未关闭仍挂起**。

## 1. 现状（代码事实）
- 文档/声明：
  - `builtins/channel.aurai:8,20`：`ch.receive() -> T`（注释“缓冲区空时挂起”）；同文件 `sync.Channel.receive() -> Optional<T>`。
  - `READMEs/11-concurrency.md:119,700`：协程 channel 与 sync.Channel 的 receive 语义对照仍写 `T`（关闭返回默认值）vs `Optional<T>`；`:129` 已经写 `v: Optional<int>`，`:721/:778/:821/:832/:854` 的 `Optional` 示例都属于 sync.Channel 且本身正确。§11.2 示例需核对是否残留“关闭返回默认值”。
  - `READMEs/03-types.md:194` 只写 `sync.Channel<T>.receive()`（可补协程 `channel<T>`）；`:197` 已写 Optional 语义、`:129` 通用示例已成立。`READMEs/05-functions.md:210` 只是挂起判定，无类型承诺。
- Sema：
  - `src/Sema/BuiltinRegistry.h:435`：`{"channel","receive",{}, ReturnTypeInfo::Generic(0,"channel")}` → 返回元素类型 `T`；
  - `:446`：`sync.Channel.receive` 已是 `ReturnTypeInfo::Optional("T")`（对照目标）。
  - `src/Sema/SemTypeUtils.cpp:640-670`：`ReturnTypeInfo::Optional` 的 `"T"` 会经 `elemTypeOf(objType)` 得到 `Optional<elem>`；`Generic` fallback `"channel"` 回元素类型。
- Runtime：
  - `runtime/builtin/channel.h:343-405`：`recv_awaiter` 持 `T result{}`，`await_ready` 在 `len_>0 || closed_` 时 ready，`await_resume()` 返回 `T`（无数据时返回默认值 `T{}`；关闭且空也是默认值），`await_suspend` 在空且未关闭时挂起；FC4 已加入 `GcRootHandle<Channel<T>*>`、result 在 `try_flush` 期间的 GC 根化（指针/接口视图/Any/多 GC 字段值类型）。
  - `runtime/builtin/channel.h:20-32` 的 include 列表尚无 `optional.h`；`runtime/aura_rt.h:18` 的 `channel.h` 早于 `:20` 的 `optional.h`，本批必须让 `channel.h` 自包含。
  - `runtime/builtin/optional.h:92-98` 的 `make_optional(T v)` 是**按值形参**；在 `alloc` 触发 compact 时形参副本不被根更新（`compact.cpp` 明确跳过 stackRoots 保守扫描）。`runtime/builtin/thread_channel.h:144-168` 是“先根住 out → alloc → 写 o->value_”的正确先例。本批不改 `make_optional` 全局实现（影响 iterator/reflect 等既有调用者），只在 `channel.h` 显式 alloc + 赋值。
  - `receive()` 返回 `recv_awaiter`；发送/关闭/唤醒协议在 `try_flush`、`closed_`、`len_` 上。
- CodeGen：
  - `src/CodeGen/ExprMethodCall.cpp:497-592`：协程 channel 的 send/receive 在协程上下文加 `co_await`；无特殊返回转换。
  - `src/CodeGen/StmtControl.cpp:770-781`：协程 channel 的 `for-in` 生成 `while(true){ if(ch->is_done()) break; auto var = co_await ch->receive(); ... }`；sync.Channel 分支 `:722-768` 已生成 `auto _opt = ch->receive(); if (_opt->is_none()) break; ... _opt->unwrap()`（对照目标）。
  - `StmtLet.cpp:472` / `UnionBoxing.cpp` 已把 `channel.receive()` 当 Optional 可能的来源处理（sync.Channel 先例）。
- 现有使用（需迁移语义；grep 用 `receive\s*\(`，`.` 形态会漏 `->receive` / `co_await`）：
  - `test/codegen/`：`test_codegen_closure.cpp:1534`、`test_codegen_coro.cpp:134`、`test_codegen_concurrency_gc.cpp:1041,1088,1178,1224`、`test_codegen_fc4_channel_root.cpp:31`、`test_codegen_fc4_n01.cpp:70-71`、`test_codegen_fc4_xfail.cpp:92`。
  - `test/sema/`：`test_sema_channel.cpp`（多处以 `let v = ch.receive()` 为输入）、`test_sema_concurrency.cpp:318`。
  - **`test/rt/` 六个 C++ 运行时单测（v2 补齐）**：`test_channel_send_closed.cpp:84-92`（:90-92 还断言旧语义关闭空=0，须改 `is_none()`）、`test_coro_snapshot_wiring_p4b2.cpp:63`、`test_fc4_channel_awaiter_gate.cpp:246-248/292-313/342-344/424-426/467-471`、`test_fc4_channel_root.cpp:152-156/183-185/215-242/247-270/275-298`、`test_fc4_coro_param_root.cpp:89-91`、`test_fc4_gc_value_root.cpp:236-257`。`test_thread_channel_gc.cpp` 是 sync.Channel/ThreadChannel，已经是 Optional，不受影响。
  - `example/used/test_channel.aura:4,16` 是协程 `channel<int>` 的 for-in（不是直接 `.receive()`），生成码会变；`example/used/5.aura` 的 `.receive()` 都是 `sync.Channel`，本批不动；`example/test.aura` 无 receive。
  - 旧探针（历史只读、不再作为验收门）：`scripts/fc4_repro/26_coro_receive_default/r1.aura`，以及 `scripts/fc4_repro/01_channel_awaiter_crash/{r1,x_g1_chan_awaiter,x_g2_chan_string_gc}.aura`（直接 `str(receive())` 或 `"a="+receive()`）。新契约下 `str(Optional)` 被 Sema 明确拒绝；`string + Optional` 被 `ExprInfer.cpp:669-676` 放行但 CodeGen 生成 `concat` 后在 g++ 模板处失败。因此这些旧探针是**不再可编译**，不是“运行输出变 0”。纯 for-in 探针（`08_channel_iface_view/{c1,c6}.aura`、`09_channel_union/c5.aura`、`01.../p8.aura` 等）保持回归对照。

## 2. 目标语义（唯一契约）
对协程 `Channel<T>`（Aura 类型 `channel<T>`）：
1. `receive()` 的 Aura 类型 = `Optional<T>`（C++ `aura_rt::Optional<T>*`）。
2. 通道未关闭 && 缓冲空：挂起等待（与现状一致）；被 send 唤醒后返回 `some(value)`。
3. 通道未关闭 && 缓冲非空：立即返回 `some(value)`。
4. 通道已关闭 && 缓冲非空：返回 `some(value)`（继续排空）；排空后再 receive 返回 `none()`。
5. 通道已关闭 && 缓冲空：立即返回 `none()`（不挂起）。
6. `send`/`close`/发送者-接收者唤醒/try_flush/容量行为不变；`for val in ch` 仍然逐个产生元素 `T` 并在“关闭且空”时结束（内部消费 Optional，不再对用户暴露转换）。
7. `sync.Channel<T>.receive()` 保持既有 `Optional<T>` 行为不变。
8. **本批不新增** for-in 非视图元素（`channel<string>`/union/Any/GcPtrLayout 值类型）在循环体内跨 GC 的额外根化承诺：这是 N-26 之前就存在的栈/协程帧裸值缺口，N-26 保持既有行为，不在本批修复；接口视图元素的既有 `ViewRoot` 路径保持。该既有缺口登记为后续跟进项，不在本批测试中伪装成已修复。

## 3. 实施方案（按层）
### 3.1 Runtime：`runtime/builtin/channel.h`
- include：在 `channel.h` 自身 include `optional.h`（放在 `error.h` 之后；已确认 `optional.h` 只依赖 types.h/gc.h/ptr_layout.h/variant.h/error.h，无环）。
- `recv_awaiter::await_resume()` 返回类型改为 `Optional<T>*`：
  - `len_ > 0` 分支先 `result = pop_buffer()`，按 T 形态**显式**把根同时覆盖 `try_flush()` 与随后 `GcHeap::instance().alloc(sizeof(Optional<T>), &Optional<T>::desc())` 的分配窗口（`alloc` 可能 safepoint/触发 GC/compact），**alloc 之后**再写 `o->has_value_ = true; o->value_ = ...`；不调用按值传参的 `make_optional`：
    - GC 指针 T：`GcRootHandle<T> resultRoot(result, GcRootScope::ThreadLocal)` → `try_flush()` → `alloc` → `o->value_ = resultRoot.get()`；
    - 接口视图 T：`GcRootHandle<GcObject*> resultRoot(result.self)` → `try_flush()` → `alloc` → `o->value_ = result`（self 已被原地更新）；
    - Any T：`RootFrame` 仅在 `result.kind == Any::Kind::Ptr` 时登记 `&result.v.p`（非指针 kind 不登记，避免误扫 union）→ `try_flush()` → `alloc` → `o->value_ = result`；
    - GcPtrLayout 多 GC 字段值类型：`RootFrame` 按 `GcPtrLayout<T>::offsets()` 逐偏移登记 `&result.<field>` → `try_flush()` → `alloc` → `o->value_ = result`；
    - 纯值 T：`try_flush()` → `alloc` → `o->value_ = std::move(result)`。
  - 所有根句柄/`RootFrame` 在 `await_resume()` 返回前析构（**必须注销**，否则 rt 的 threadRootCount/globalRootCount 断言会红），返回的 `Optional<T>*` 在写出字段/返回之间无 GC 点；调用方须立刻把返回值放入帧槽（`let`/`match`/表达式临时根化）。
  - `else` 分支（`len_ == 0`）：在 `closed_` 下 `return make_none<T>()`；正常挂起唤醒不会在“未关闭且空”到达此分支，保留注释说明该不变量，不把未来 spurious wake 静默转成 none。
  - `await_ready`/`await_suspend`/`try_flush`/`close` 协议不变；`send_awaiter` 不动。
  - 不修改 `runtime/builtin/optional.h` 的 `make_optional` 全局行为；不改 `runtime/gc/*`。
  - 不引入 `GcCompactSuspendGuard` 等禁用 compact 的规避；遵守 `runtime/gc/gc.h:183-192` 的硬规矩。
- 既有协议边界记录：`close()` 的接收者唤醒条件为 `closed_ && senders_.empty() && len_ == 0`（`channel.h:229-234`），若关闭时 `senders_` 非空，已挂起的 receiver 不会被唤醒；这是 N-26 之前的协议，本批不改。新增“关闭唤醒”测试不要构造该形态。

### 3.2 Sema / 内置声明
- `src/Sema/BuiltinRegistry.h`：`channel.receive` 改为 `ReturnTypeInfo::Optional("T")`（与 sync.Channel 同款；确认 `SemTypeUtils` 的 Optional 分支对 `channel<T>` 返回 `Optional<T>`，`elemTypeOf` 仍能取到 T）。
- `builtins/channel.aurai`：更新注释与声明：`fun (self channel<T>) receive() -> Optional<T>`；补充关闭/空语义说明。
- 检查返回类型推断调用点：`let v = ch.receive()` 应推为 `Optional<T>`；`for-in` 的元素类型推断仍为 `T`（`elemTypeOf` 不因 receive 返回类型改变）；检查 `StmtFlow`/`CallInfer`/`StmtLet`/`UnionBoxing` 中对 `channel.receive` 的既有 Optional 假定（sync.Channel 先例，勿破坏）。
- 负向：`str(ch.receive())` 被 Sema 拒（正确）；但 `string + ch.receive()` 被 Sema 放行、到 g++ 才失败（`ExprInfer.cpp:669-676`），迁移时必须 grep 所有拼接；不本批修改 Sema 的 `+` 规则。
- `needsElem` 仍拦未标注的 `channel`，不破坏报错。

### 3.3 CodeGen
- 直接调用 `ch.receive()`：`ExprMethodCall.cpp` 的 `needAwait`/`co_await` 路径保持（协程 channel receive 仍 `co_await`）；C++ 返回类型随 runtime 变为 `Optional<T>*`，与 Aura `Optional<T>` 映射一致。`let v = ch.receive()` 走既有 Optional 目标/帧槽根化（`StmtLet.cpp:269-277,956-961`、`UnionBoxing.cpp:85-107,500-553`），不二次装箱。
- **协程 channel 的 for-in**（`StmtControl.cpp:770+`）：改为与 sync.Channel 同构的 Optional 解包：
  ```
  while (true) {
      auto _opt = co_await ch->receive();
      if (_opt->is_none()) break;
      // 元素绑定：_opt->unwrap()（沿用现有 chanElemIsIfaceView 的 var_raw + ViewRoot 等处理）
      ...
      aura_rt::gc_safepoint();
  }
  ```
  - 移除原先的 `if (ch->is_done()) break;`（终止改由 none 表达；关闭且缓冲非空继续排空）。
  - `_opt` 只作 `is_none()`/`unwrap()` 两步使用：两者均不分配、两步之间与之后不得插入 GC 点/挂起；接口视图元素沿用 `var_raw` + `ViewRoot`（N-08 成立）；非视图元素根化按 §2.8 明确不在本批扩展。
  - `sync.Channel` for-in 分支（`:722-768`）不动；thread channel 不动。
- 生成码断言（v2 补齐）：
  - `test/codegen/test_codegen_concurrency_gc.cpp:285-312` 的 `SpawnClosureForInCoroChannelCoAwaitReceive` 当前断言 `ch->is_done()) break` 且 NOT `is_none()) break`，必须更新为新形态（保留 `co_await ch->receive`、`_opt->is_none()`、`_opt->unwrap()` 与协程/sync 区分，不删反向约束）。
  - `:1031-1077`（Batch11CoroOuterHoistBeforeLetReturn）、`:1079-1100`、`:1165-1212`、`:1214-1243`（Batch59）源码 `cb(ch.receive())` 改 `cb(ch.receive().unwrap())`；新增 `unwrap()` 会引入 `genGcRootedArgs` 提升点，`_a*` 编号可能位移，须按新的生成形态重基线断言且不弱化。
  - `test_codegen_coro.cpp:343-364`（sync.Channel 对照）与 `:380-447`（协程 for-in）实施后确认；`test_codegen_fc4_g4/g6` 的输出断言保持相同输出。
- 检查 `StmtControl` 接口视图/union channel 路径的 `emitRecvDecl`/`cleanupChanElem` 适配 Optional 结果；保持 N-08/N-09 测试通过。

### 3.4 测试与样例迁移（不弱化语义）
- 全仓 grep 使用 `receive\s*\(`（覆盖 `.receive`、`->receive`、`co_await ...receive`），并额外 grep `receive\(\)` 的 `+`/`str` 拼接。
- CodeGen/Sema：
  - `test/codegen/test_codegen_closure.cpp:1534`（`let got = ch.receive()` 后续 `str(got)`）→ `str(got.unwrap())` 或按新契约断言 `is_none`；
  - `test/codegen/test_codegen_coro.cpp:134` → `str(v.unwrap())`；
  - `test/codegen/test_codegen_concurrency_gc.cpp:1041,1088,1178,1224` → `cb(ch.receive().unwrap())`（按 GC/compact 语义验证）；
  - `test/codegen/test_codegen_fc4_channel_root.cpp:31`、`test_codegen_fc4_n01.cpp:70-71`（`"N01_a=" + ch.receive()` 改 `ch.receive().unwrap()`，并补齐 `is_none` 场景）、`test_codegen_fc4_xfail.cpp:92`；
  - `test/sema/test_sema_channel.cpp`、`test/sema/test_sema_concurrency.cpp:318` 的期望按 Optional 更新（若只断言无错误则保持；增加 `let v: Optional<int> = ch.receive()` 通过、把 receive 当 int 用应报错的用例）。
- **`test/rt/` 六个文件逐处迁移（v2 补齐）**：
  - `test_channel_send_closed.cpp:84-92`：r1/r2 改 `Optional*` + `unwrap`，r3（关闭且空）改 `is_none()==true`（不改回旧默认值断言）；
  - `test_coro_snapshot_wiring_p4b2.cpp:63`：`int v = co_await g_ch->receive()` → 先接 `Optional<int>*` 再 `unwrap()`（仅在确认非 none 后）；
  - `test_fc4_channel_awaiter_gate.cpp:246-248,292-313,342-344,424-426,467-471`：保持 await_ready/suspend/生命周期验证，结果改对 `Optional*` 的 `is_none()/unwrap()` 断言；
  - `test_fc4_channel_root.cpp:152-156,183-185,215-242,247-270,275-298`：字符串/接口视图/Any/多 GC 字段检查保留，改为对 `unwrap()` 结果断言；根计数断言保持，要求 alloc 窗口根在返回前注销；
  - `test_fc4_coro_param_root.cpp:89-91`、`test_fc4_gc_value_root.cpp:236-257`：同样改 `Optional*` + `unwrap()`，不弱化根化检查。
  - 逐处确认没有用 `ASSERT` 之外的方式绕过 `none`；`test_thread_channel_gc.cpp` 不动。
- **新增测试**（普通 TEST；避免新增重型 compile+run，必要时 1-2 个）：
  1. Sema/CodeGen 类型：`let v: Optional<int> = ch.receive()` 通过；`v + 1`/`str(v)` 按新契约报错；`ch.receive().unwrap()` 直接链式 compile+run；
  2. 运行语义：open 空通道 receive 阻塞直到 send → some；close 且空 → `is_none()==true`；close 前排空（some…最后 none）；`unwrap()` 在 some 上等于值；`match` 用法；
  3. for-in：关闭时排空并终止、空关闭不循环、与旧输出一致（sum/count）；
  4. **GC 确定性窗口（v2 补齐，test/rt）**：用 `fillGarbagePages` / `armForceGcOnNextAlloc`（参考 `test_fc4_gc_value_root.cpp:233-278`）在 `await_resume()` 的 alloc 前武装“下一次 alloc 触发 GC/compact”，分别覆盖 `channel<GcString*>`、接口视图、`Any`（含非 Ptr kind 不误扫）、`TwoGcValue`；断言 alloc 后 `unwrap()` 内容正确、根计数回落到基线；
  5. GC/compact 的 Aura 层：`channel<string>`/`channel<interface view>` receive 后 `gc_force()` 再 `unwrap()`；`for-in` 仅做 int/view 既有覆盖（不做 §2.8 未承诺的 string/union 元素体内 GC 用例，除非后续另立修复）；
  6. `sync.Channel.receive()` 回归（既有 K18/K19/K22/K23 used 示例/单测仍通过）。
- 探针：
  - 旧 `scripts/fc4_repro/26_coro_receive_default/r1.aura` 与 01 组三个文件保持只读，报告注明“旧 API 下可编译，N-26 后不再可编译”；不覆盖旧证据、不把它们作为验收门；
  - 新语义探针放新目录 `scripts/fc4_repro/26_coro_receive_optional/`（不覆盖旧目录），至少：closed-empty `is_none=true`、send(42)+receive `some(42)`/`unwrap=42`、drain some→none、for-in 终止、`receive().unwrap()` 链式；
  - 纯 for-in 旧探针（08/09/01 p8 等）作回归对照，确认仍可运行、输出一致。
- 文档（v2 按“必须改/已正确”分组）：
  - 必须改：`READMEs/11-concurrency.md:119`（补返回 `Optional<T>` 与关闭/空/排空语义）、`:700` 对照表（协程 `receive` 由 `T`/默认值改为 `Optional<T>`/none），并检查 §11.2 是否残留“关闭返回默认值”；`READMEs/03-types.md:194` 补协程 `channel<T>.receive()`（若合适）；`builtins/channel.aurai` 同步；
  - 已正确无需改：`READMEs/11:129`（已 Optional）、`:721/:778/:821/:832/:854`（sync.Channel 示例）、`READMEs/03-types.md:197`、`READMEs/05-functions.md:210`；
  - `example/used/5.aura`（仅 sync.Channel）不改；`example/used/test_channel.aura` 保持源码不变（for-in 由 CodeGen 自动迁移），若输出与基线不一致需回报裁定。

## 4. 验证与验收
- 构建：`cmake --build build`、`test/build`、`runtime/build`（build 工具一条一条，不接管道）。
- 全量测试：后台跑 `.\test\build\aura_tests.exe`（不接管道），记录 `tests/passed/failed/xfailed/xpassed/EXIT`、`total elapsed`、Top5；目标 0 failed/0 xpassed；当前基线 2463/2463/0/0/0（N-26 后预计增加新测试，数字如实记录）。
- 探针/语义验证：open-block→some、closed-empty→none、drain some→none、for-in 结束、`receive().unwrap()` 链式、GC/compact 安全、sync.Channel 回归；旧 26/01 探针记录为不再可编译（历史只读）。
- used：`scripts/f15_used_regression.ps1` 的 1..6 输出不变（5.aura 是 sync.Channel）；另外单独编译运行 `example/used/test_channel.aura`，与旧基线输出逐行比对（期望 `Consumer started`、5×`Received value`、`Consumer done`、`ALL CHANNEL TESTS PASSED`）；`example/test.aura` md5 保持 `5f1760a5a360f4139d176434775abddd` 不变。
- A/B（v2 修正）：`python scripts/_tmp/b11_gen.py gen scripts/_tmp/n26_ab` 与 `scripts/_tmp/fc4_b6_ab`/`fc4_b1b_ab` 比对；`b11_gen.py` 扫整个 `example/` 且基线含 `used__test_channel.aura.cpp`，因此**预期恰好 1 个 DIFF：`used__test_channel.aura.cpp`**（for-in 由 `is_done` 改为 `_opt` 解包），`5.aura` 与其余 example 零漂移；不得擅自改基线目录；若出现额外漂移逐文件解释。
- `git status` 仅本任务文件；不碰 `AGENTS.md`（业主改动）、9 个 `D plan/*.md`、`runtime/gc/*`、既有 guard 注释；提交由 Lead 复核后进行。
- 风险/回滚：公开 API 语义变更（`receive()` 由 T→Optional<T>），旧代码必须 `.unwrap()`/`match`；GC 根化窗口与 `test/rt` 迁移是本任务最高风险，必须用 §3.4 的确定性测试验证。

## 5. 独立审查门（v2 复审清单）
实施前把本 plan 交回独立子 Agent 复审，逐条核对：
- [ ] C1：`await_resume` 的按 T 形态根覆盖 `try_flush + alloc`，alloc 后写 `o->value_`（不调用按值 `make_optional`）；Any 按 kind 根；新增 rt 确定性“next alloc 触发 GC/compact”用例（string/view/Any/TwoGcValue）；
- [ ] C2：`test/rt/` 六文件逐处迁移（含 `test_channel_send_closed.cpp:90-92` 改 none）；grep 用 `receive\s*\(` 兼容所有形态；
- [ ] C3：`SpawnClosureForInCoroChannelCoAwaitReceive` 改断言；Batch11/59 精确编号断言重基线且不弱化；
- [ ] C4：A/B 预期改为 `used__test_channel.aura.cpp` 1 个 DIFF 并解释；`5.aura` 与其余零漂移；used 1..6 输出不变；
- [ ] C5：旧 26 与 01 组探针标为历史/不再可编译；新探针新目录；纯 for-in 探针列回归对照；
- [ ] C6：明确 §2.8 非视图 for-in 元素根化为既有缺口、不在本批扩展，并同步收窄测试/承诺；
- [ ] C7：`channel.h` 增加 `#include "optional.h"`；
- [ ] C8：补 `ch.receive().unwrap()` compile+run 用例；迁移时 grep 所有 `+ receive()`/`str(...receive())`；
- [ ] C9：文档按“必须改/已正确”分组，改 `READMEs/11:119,700`，核对 §11.2 与 `03-types:194`。
- 审查输出：`issues/review/n26_channel_receive_optional_plan_review.md` 更新（或新报告）含 approved/changes_requested + 具体文件:行号意见；changes_requested 时再次修订 plan 后复审，通过后才实施。

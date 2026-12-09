// ============================================================
// aura_rt/gc/compact.cpp ─ Compacting GC
//
// 内容：shouldCompact、compact、computeForwardingAddresses、
//       copyObjectsToNewLocations、rebuildPageList、updateAllReferences、
//       updateObjectFields、updateInlineArrayElements。
// 拆分自原 runtime/gc.cpp（L929-1340）。
// ============================================================

#include "gc.h"
#include "../builtin/string.h"
#include "../builtin/reflect.h"   // feature-21 P8（D13）：Any 槽的 kind-aware 重写
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

#ifdef _WIN32
  #include <windows.h>
#else
  #include <sys/mman.h>
#endif

namespace aura_rt {

// ============================================================
// Compacting GC
// ============================================================

bool GcHeap::shouldCompact(CompactScope scope) {
    size_t pageCount = 0;
    for (Page* p = headPage_; p; p = p->next) pageCount++;

    size_t totalPageBytes = pageCount * kPageSize;
    // 碎片率口径修正：分子分母必须同口径——只统计小页对象的字节。
    // 原实现用 youngBytes_ + oldBytes_（含中页/大页/LOS 对象），当这些对象
    // 存在时 usedBytes 恒 > totalPageBytes → fragmentation 恒 0 → compact 永不触发
    size_t smallPageBytes = 0;
    for (auto* obj : youngObjects_) {
        if (los_.contains(obj)) continue;       // LOS 对象跳过
        if (findMediumPage(obj)) continue;       // 中页对象跳过
        if (findLargePage(obj)) continue;        // 大页对象跳过
        smallPageBytes += obj->allocSize();
    }
    for (auto* obj : oldObjects_) {
        if (los_.contains(obj)) continue;
        if (findMediumPage(obj)) continue;
        if (findLargePage(obj)) continue;
        smallPageBytes += obj->allocSize();
    }
    size_t fragmentation = (totalPageBytes > smallPageBytes)
                          ? (totalPageBytes - smallPageBytes) * 100 / totalPageBytes
                          : 0;

    if (scope == CompactScope::Young) {
        if (pageCount <= kMinPagesForMinorCompact) return false;
        return fragmentation > kMinorCompactFragmentationThreshold;
    } else {
        return fragmentation > kMajorCompactFragmentationThreshold;
    }
}

// ============================================================
// bug-111：compact() 入口不变量自检的实现
//
// 真正的不变量（bug-111 归因订正后的表述）：
//   **所有线程**的 TLAB 都已 flush。判据取 Tlab 的两个字段
//   （curPage != nullptr || !localYoung.empty()），不是代理指标。
// 必须遍历 tlabList_：只查本线程 tlab_ 会漏掉其它 mutator 线程
// （E7 真实情形之一）。GC 自己的 mark worker 不注册 TLAB ⇒ 不会误报；
// 但**空闲的池 worker 也会持有脏 TLAB**（上次分配后没人替它 flush），
// 那确实是不安全状态 ⇒ 命中即报错是正确的，不是误报。
//
// 并发说明：tlabList_ 的增删在 tlabList_m_ 内（ensureTlab/releaseTlab），故指针
// 不会因并发注销而悬垂；但 Tlab 的 curPage/localYoung 由**拥有者线程**无锁修改
// （alloc 快路径 / flushTlab 内持 allocM_）。此处只做「指针是否为空」「begin==end」
// 这类**比较、不解引用**，最坏是漏报/误报，不会 UB——作为契约自检（诊断）足够。
// 刻意不去抢 allocM_：flushTlab 持 allocM_，再加 tlabList_m_ 会与
// ensureTlab 的 tlabList_m_ 形成锁序纠缠。
// ============================================================
bool GcHeap::hasDirtyTlabs() {
    std::lock_guard<std::mutex> lk(tlabList_m_);
    for (const Tlab* t : tlabList_) {
        if (!t) continue;
        // curPage 先查（短路径）：仍在分配中的 TLAB 一定有 curPage，
        // 此时不必触碰 localYoung（它由拥有者线程无锁 push，见下方说明）。
        if (t->curPage != nullptr || !t->localYoung.empty()) return true;
    }
    return false;
}

// ============================================================
// compact() — 紧凑化（小页滑动 + 全局引用重定位）
//
// **前置契约（[FIX-BUG111] 改正；原表述「必须在标记/清扫之后调用」是错误的）**：
//   · 要求：**所有线程**的 TLAB 已 flush（safepoint.cpp:127 的 flushTlab() 即此保证；
//     forceGc() 首行同样 flush）；
//   · **不要求**先跑过 mark/sweep —— compact 不依赖 marked 标志，可独立执行；
//     safepoint.cpp:177-186 的 needCompactOnly 路径就是**合法**的 compact-only 调用。
//
// 违反「已 flush」的后果（bug-111 实测链条）：TLAB 快路径对象只进 tlab->localYoung
// （alloc.cpp:96-97），未 flush ⇒ 不在 youngObjects_ ⇒ 不进 compactEntries_
// ⇒ setForwardingPtr 从未调用 ⇒ 不被搬运；而 rebuildPageList(All)（:238-262）
// **无条件**释放整条页链 ⇒ 这些对象所在页被 VirtualFree 解除映射 ⇒ 指向它们的
// 根槽/字段/oomError_ 立刻悬垂 ⇒ 下一轮 GC 解引用即 AV（帧随堆布局漂移：
// 实测 mark_sweep.cpp:131 与 :486 两种）。故入口自检、命中即**明确报错终止**。
//
// 注：**不**在此自动 flushTlab()（只覆盖调用线程，多线程仍不安全，属于把危险面
// 缩小而非消除），**不**自动 markPhase()（会引入「mark 了没 sweep」的新中间态）。
// ============================================================
void GcHeap::compact(CompactScope scope) {
    // [FIX-BUG111] 契约自检：所有 TLAB 必须已 flush。命中 ⇒ 立即报错终止，
    // 而不是让下一轮 GC 在漂移的帧上神秘崩溃。
    if (hasDirtyTlabs()) {
        std::fprintf(stderr,
            "[GC] *** COMPACT CONTRACT VIOLATION ***: "
            "compact requires all TLABs flushed (call flushTlab() before compact).\n");
        std::abort();
    }
    computeForwardingAddresses(scope);
    if (compactEntries_.empty()) return;

    updateAllReferences(scope);
    copyObjectsToNewLocations(scope);   // 内部不再 clear（compactEntries_ 供 relocateGlobalRootPtrs 做地址映射）
    relocateGlobalRootPtrs();           // 重定位堆内 globalRoots rootPtr + 对象内 ptr_ref_ 槽位（方案 P）
    savedDescs_.clear();
    compactEntries_.clear();
    rebuildPageList(scope);             // 释放旧页
    // [FIX-B86-2] compact 完成之后再次作废 L1 intern 缓存。
    // 根因：safepoint() 入口的 clear_intern_cache()（L128）在 compact **之前**执行，
    // 线程若在该次 bump 之后、compact 之前填充过缓存，其 cache.gen 就等于当时的全局代次，
    // 于是 compact 搬走对象 + rebuildPageList() MEM_RELEASE 卸载旧页之后，该缓存
    // 仍"代次相符"而逃过作废 → 命中已卸载页 → concat_multi SIGSEGV（bug-86 形态②）。
    // 在 compact 真正完成之后补一次全局代次自增，使所有线程的缓存在下次查找时作废。
    clear_intern_cache();
}

void GcHeap::computeForwardingAddresses(CompactScope scope) {
    // 构建待压缩对象列表
    std::vector<GcObject*> toCompact;
    toCompact.reserve(youngObjects_.size() + (scope == CompactScope::All ? oldObjects_.size() : 0));

    if (scope == CompactScope::All) {
        // 仅小页对象参与 compact
        // 中页对象走 compactMediumPages，大页对象仅 mark-sweep，LOS 对象不 compact
        for (auto* obj : youngObjects_) {
            if (los_.contains(obj)) continue;       // LOS 跳过
            if (findMediumPage(obj)) continue;       // 中页跳过（单独 compact）
            if (findLargePage(obj)) continue;        // 大页跳过
            toCompact.push_back(obj);
        }
        for (auto* obj : oldObjects_) {
            if (los_.contains(obj)) continue;
            if (findMediumPage(obj)) continue;
            if (findLargePage(obj)) continue;
            toCompact.push_back(obj);
        }
    } else {
        // Young 模式：跳过 mixed 页中的 young 对象（页上还有 old 对象，不能整页释放）
        // 建立 page.data → page 的索引
        std::map<const char*, Page*> pageByData;
        for (Page* p = headPage_; p; p = p->next)
            pageByData[p->data] = p;

        auto findPage = [&](GcObject* obj) -> Page* {
            const char* ptr = reinterpret_cast<const char*>(obj);
            auto it = pageByData.upper_bound(ptr);
            if (it == pageByData.begin()) return nullptr;
            --it;
            Page* p = it->second;
            if (ptr >= p->data && ptr < p->data + kPageSize) return p;
            return nullptr;
        };

        // 标记 mixed 页
        std::set<Page*> mixedPages;
        for (auto* oldObj : oldObjects_) {
            Page* p = findPage(oldObj);
            if (p) mixedPages.insert(p);
        }

        // 只 compact 非 mixed 页上的 young 对象
        // 显式过滤 LOS / 中页 / 大页对象
        for (auto* obj : youngObjects_) {
            if (los_.contains(obj)) continue;       // LOS 对象跳过
            if (findMediumPage(obj)) continue;       // 中页跳过
            if (findLargePage(obj)) continue;        // 大页跳过
            Page* p = findPage(obj);
            if (p && !mixedPages.count(p)) toCompact.push_back(obj);
        }
    }

    if (toCompact.empty()) return;

    // 按地址升序排序
    std::sort(toCompact.begin(), toCompact.end());

    // 分配新页（拷贝式压缩：存活对象搬到新页，旧页释放）
    Page* newHead = nullptr;
    Page* newTail = nullptr;
    Page* curPage = nullptr;
    char* dest = nullptr;
    char* destEnd = nullptr;

    auto ensureSpace = [&](size_t size) -> bool {
        if (!curPage || dest + size > destEnd) {
            // 换页前记录当前页的 bumpOffset
            if (curPage) curPage->bumpOffset = dest - curPage->data;

            Page* np = allocPage();
            if (!np) return false;  // OOM：放弃 compact
            np->next = nullptr;
            if (!newHead) { newHead = newTail = np; }
            else { newTail->next = np; newTail = np; }
            curPage = np;
            dest = np->data;
            destEnd = np->data + kPageSize;
        }
        return true;
    };

    compactEntries_.clear();
    savedDescs_.clear();

    for (auto* obj : toCompact) {
        size_t size = obj->allocSize();
        if (!ensureSpace(size)) {
            // 内存不足，放弃 compact
            compactEntries_.clear();
            savedDescs_.clear();
            // 释放已分配的新页
            Page* p = newHead;
            while (p) {
                Page* next = p->next;
#ifdef _WIN32
                VirtualFree(p, 0, MEM_RELEASE);
#else
                munmap(p, sizeof(Page));
#endif
                p = next;
            }
            newPages_ = nullptr;
            return;
        }

        // 备份 desc 和对象头部（memcpy 后恢复用）
        savedDescs_[obj] = obj->desc;

        // 设置转发指针（供 updateAllReferences 使用）
        GcObject* newAddr = reinterpret_cast<GcObject*>(dest);
        obj->setForwardingPtr(newAddr);

        compactEntries_.push_back({
            obj, newAddr, size,
            savedDescs_[obj], obj->allocSize_, obj->flags_
        });

        dest += size;
        dest = reinterpret_cast<char*>((reinterpret_cast<uintptr_t>(dest) + 7) & ~uintptr_t(7));
    }

    // 保存新页链表，并设置最后一页的 bumpOffset
    if (curPage) curPage->bumpOffset = dest - curPage->data;
    newPages_ = newHead;
}

void GcHeap::copyObjectsToNewLocations(CompactScope /*scope*/) {
    // 拷贝式压缩：从旧地址 memcpy 到新地址（新页与旧页不重叠，无覆盖风险）
    // 并行化：compactEntries_ 每条 entry 独立（不同 entry 写不同 newAddr），只读遍历安全
    size_t total = compactEntries_.size();
    parallelFor(total, kParallelCopyThreshold,
        [this](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                const auto& entry = compactEntries_[i];
                std::memcpy(entry.newAddr, entry.oldAddr, entry.size);

                // 恢复完整头部（从备份，不依赖可能已被 overwrite 的源内存）
                entry.newAddr->desc = entry.desc;
                entry.newAddr->allocSize_ = entry.allocSize;
                entry.newAddr->flags_ = entry.flags;
                entry.newAddr->setForwarded(false);
            }
        });
    // 注：compactEntries_/savedDescs_ 的清理移交 compact() 主流程
    //（relocateGlobalRootPtrs 需 compactEntries_ 的 oldAddr→newAddr→size 映射）
}

void GcHeap::rebuildPageList(CompactScope scope) {
    // 释放旧页，保留 newPages_ 链表 + 仍存活对象的旧页

    if (scope == CompactScope::All) {
        // All 模式：所有存活小页对象已搬到 newPages_，释放全部旧小页
        // Bug 1 修复：不能调用 freeAllPages()！它会一并释放中页/大页，
        // 但中页/大页对象未参与本次 compact（由 compactMediumPages/sweepLargePages 单独处理），
        // 释放会导致 youngObjects_/oldObjects_ 中的中页/大页对象悬垂。
        // 改为仅遍历并释放小页链表 headPage_。
        Page* page = headPage_;
        while (page) {
            Page* next = page->next;
#ifdef _WIN32
            VirtualFree(page, 0, MEM_RELEASE);
#else
            munmap(page, sizeof(Page));
#endif
            page = next;
        }
        headPage_ = newPages_;
        currentPage_ = nullptr;
        for (Page* np = newPages_; np; np = np->next) currentPage_ = np;
        newPages_ = nullptr;
        return;
    }

    // Young 模式：部分 young 对象已搬到 newPages_，
    // old 对象和 mixed 页的 young 对象仍在旧页上，需保留

    // 建立 page.data → page 索引
    std::map<const char*, Page*> pageByData;
    for (Page* p = headPage_; p; p = p->next)
        pageByData[p->data] = p;

    auto findPage = [&](GcObject* obj) -> Page* {
        const char* ptr = reinterpret_cast<const char*>(obj);
        auto it = pageByData.upper_bound(ptr);
        if (it == pageByData.begin()) return nullptr;
        --it;
        Page* p = it->second;
        if (ptr >= p->data && ptr < p->data + kPageSize) return p;
        return nullptr;
    };

    // 收集仍被引用的页（old 对象 + 未移动的 young 对象）
    std::set<Page*> keepPages;

    for (auto* obj : youngObjects_) {
        Page* p = findPage(obj);
        if (p) keepPages.insert(p);
    }
    for (auto* obj : oldObjects_) {
        Page* p = findPage(obj);
        if (p) keepPages.insert(p);
    }
    // 注：已移动到 newPages_ 的对象，findPage 可能找到 newPages_ 中的页
    // 这些页不在 headPage_ 链中，不影响后续释放逻辑

    // 遍历旧页链表：保留 keepPages 中的页，释放其余
    Page* page = headPage_;
    Page* keptHead = nullptr;
    Page* keptTail = nullptr;

    while (page) {
        Page* next = page->next;
        if (keepPages.count(page)) {
            page->next = nullptr;
            if (!keptHead) { keptHead = keptTail = page; }
            else { keptTail->next = page; keptTail = page; }
        } else {
#ifdef _WIN32
            VirtualFree(page, 0, MEM_RELEASE);
#else
            munmap(page, sizeof(Page));
#endif
        }
        page = next;
    }

    // 将 newPages_ 追加到保留页链表末尾
    if (newPages_) {
        if (!keptHead) {
            keptHead = newPages_;
        } else {
            keptTail->next = newPages_;
        }
        // 找 newPages_ 末尾
        for (Page* np = newPages_; np; np = np->next) keptTail = np;
    }

    headPage_ = keptHead;
    currentPage_ = keptTail;
    newPages_ = nullptr;
}

void GcHeap::updateAllReferences(CompactScope scope) {
    auto updatePtr = [](GcObject*& ref) {
        if (ref && ref->forwarded()) {
            ref = ref->forwardingPtr();
        }
    };

    // 1. 更新所有线程的 GcRootHandle 链表
    //    ptr_ref_ 指向用户栈上 GC 指针变量地址，更新其指向搬运后的新地址
    for (auto* list : threadRootLists_) {
        for (GcRootHandleBase* node = list->head; node; node = node->next_) {
            GcObject** fieldPtr = node->ptr_ref_;
            // bug-79 L2（对称加固）：页外/悬垂槽值跳过——与 scanRootsOnly 同款防御。
            // updatePtr 对 *fieldPtr 直接调用 forwarded()，脏值（0x1 等）即未定义行为。
            if (fieldPtr && *fieldPtr && isGCAddress(*fieldPtr)) {
                updatePtr(*fieldPtr);
            }
        }
    }

    // 1.5 feature-15 S5：帧级根表写回（精确槽）
    //   · 与步骤 1 同款 isGCAddress 防御（并存期；S9 后可去掉）
    //   · 与步骤 3（globalRoots_）的锁相互独立（无嵌套）⇒ 无锁序问题
    //   · ⚠️ 读与写都必须 memcpy（与 :414/:420 的既定标准一致）
    {
        std::lock_guard<std::mutex> lk(frameRootsM_);
        for (RootFrame* f = frameRootsHead_; f; f = f->next_) {
            const uint32_t n = f->count();
            for (uint32_t i = 0; i < n; ++i) {
                GcObject** slot = f->slot(i);
                if (!slot) continue;
                GcObject* obj = nullptr;
                std::memcpy(&obj, slot, sizeof(GcObject*));
                if (!obj) continue;
                if (isGCAddress(obj) && obj->forwarded()) {
                    GcObject* fwd = obj->forwardingPtr();
                    std::memcpy(slot, &fwd, sizeof(GcObject*));   // 不直接写 *slot
                }
            }
        }
    }

    // 2. 跳过 stackRoots_ 保守扫描
    //    协程帧内的 GC 指针已通过 GcRootHandle 注册到 roots_（步骤 1 已更新）

    // 3. 更新 globalRoots_（使用 memcpy 避免 strict-aliasing 问题：
    //    globalRoots_ 实际指向 GcString* 等派生类型，不能通过 GcObject** 直接写入）
    {
        std::lock_guard<std::mutex> lk(globalRoots_m_);
        for (auto* rootPtr : globalRoots_) {
            GcObject* obj;
            std::memcpy(&obj, rootPtr, sizeof(GcObject*));
            // [FIX-BUG89] 与步骤 1（:341，bug-79 L2）对称加固：globalRoots_ 槽值
            // 可能因任何悬垂来源成为脏值（0x1 等），此时 obj->forwarded() 读任意
            // 地址即未定义行为。isGCAddress 只做页区间比较、不解引用 ⇒ 对任意值安全。
            if (obj && isGCAddress(obj) && obj->forwarded()) {
                GcObject* newPtr = obj->forwardingPtr();
                std::memcpy(rootPtr, &newPtr, sizeof(GcObject*));
            }
        }
    }

    // 4+5. 更新对象字段 + 内联数组元素（合并单次遍历 + 分片并行）
    // Bug 3 修复语义保持：统一扫描所有 young + old 对象，而非仅 rememberedSet_。
    // 写屏障仅覆盖显式 gc_write_barrier 调用，存在遗漏路径（如 flatten 设置 flat_cache_
    // 在 Bug 4 修复前无写屏障；promoteToOld 晋升时未扫描字段在 Bug 5 修复前未扫描）。
    // 遗漏的 old→young 引用若仅扫 rememberedSet_，young 对象移动后不会被更新 → 悬垂指针。
    {
        size_t youngTotal = youngObjects_.size();
        size_t total = youngTotal + oldObjects_.size();
        parallelFor(total, kParallelUpdateThreshold,
            [this, youngTotal](size_t begin, size_t end) {
                for (size_t i = begin; i < end; ++i) {
                    GcObject* obj = (i < youngTotal) ? youngObjects_[i]
                                                     : oldObjects_[i - youngTotal];
                    updateObjectAllFields(obj);
                }
            });
    }

    // 6. 更新 weakHandles_
    {
        std::lock_guard<std::mutex> lk(weakHandles_m_);
        for (auto* wh : weakHandles_) {
            updatePtr(wh->ptr_);
        }
    }

    // 7. 更新 oomError_（Error 对象的 kind/message 是 GcString*，可能被移动）
    if (oomError_.kind) {
        GcObject* tmp = static_cast<GcObject*>(oomError_.kind);
        updatePtr(tmp);
        oomError_.kind = static_cast<GcString*>(tmp);
    }
    if (oomError_.message) {
        GcObject* tmp = static_cast<GcObject*>(oomError_.message);
        updatePtr(tmp);
        oomError_.message = static_cast<GcString*>(tmp);
    }
    if (oomError_.file) {
        GcObject* tmp = static_cast<GcObject*>(oomError_.file);
        updatePtr(tmp);
        oomError_.file = static_cast<GcString*>(tmp);
    }
    if (oomError_.stack) {
        GcObject* tmp = reinterpret_cast<GcObject*>(oomError_.stack);
        updatePtr(tmp);
        oomError_.stack = reinterpret_cast<Array<uint64_t>*>(tmp);
    }

    // 8. 重建 rememberedSet_（All 模式 old 对象可能移动）
    if (scope == CompactScope::All) {
        std::set<GcObject*> newRemembered;
        for (auto* obj : rememberedSet_) {
            if (obj && obj->forwarded()) {
                newRemembered.insert(obj->forwardingPtr());
            } else {
                newRemembered.insert(obj);
            }
        }
        rememberedSet_ = std::move(newRemembered);
    }
    // Young 模式：old 对象未移动，rememberSet_ 无需重建

    // 9. 更新 youngObjects_ / oldObjects_ vector 元素（对象已 forwarded，需指向新地址）
    if (scope == CompactScope::All) {
        for (auto& obj : youngObjects_) updatePtr(obj);
        for (auto& obj : oldObjects_)   updatePtr(obj);
    } else {
        for (auto& obj : youngObjects_) updatePtr(obj);
    }
}

// ============================================================
// 全局根地址重定位（方案 P）
//
// 背景：闭包捕获的 GcRootHandle（ValueGlobal 模式）被存进 GC 堆对象（如
// MapIter::fn_ 内 lambda），globalRoots_ 记录的 rootPtr = &val_ 指向堆内。
// compact 搬运对象后旧 &val_ 地址悬垂，只更新 *rootPtr 值不够，还必须：
//   1) 重定位 globalRoots_ 容器中的 rootPtr（旧 &val_ → 新 &val_）；
//   2) 同步改写对象内 GcRootHandle::ptr_ref_ 槽位值——否则对象回收时
//      ~GcRootHandle 用旧地址 unregisterGlobalRoot（std::find 精确匹配）
//      失败 → globalRoots_ 残留悬垂 → 下轮 GC 崩溃。
// 布局依据：GcRootHandleBase{next_(0) prev_(8) ptr_ref_(16)} 24B +
//           GcRootHandle<T>{union{ptr_,val_}(24) mode_(32)} → ptr_ref_ 槽位
//           恒在 val_ 槽位前 sizeof(void*) 字节（T 恒为指针类型）。
// ============================================================
static constexpr size_t kGcHandlePtrRefValDelta = sizeof(void*);

void GcHeap::relocateGlobalRootPtrs() {
    if (compactEntries_.empty()) return;
    std::lock_guard<std::mutex> lk(globalRoots_m_);
    for (auto*& rootPtr : globalRoots_) {   // 引用形式：直接改写容器元素（元素类型 GcObject**）
        const char* p = reinterpret_cast<const char*>(rootPtr);
        // compactEntries_ 按 oldAddr 升序（computeForwardingAddresses 已 sort），二分定位
        auto it = std::upper_bound(
            compactEntries_.begin(), compactEntries_.end(), p,
            [](const char* addr, const CompactEntry& e) {
                return addr < reinterpret_cast<const char*>(e.oldAddr);
            });
        if (it == compactEntries_.begin()) continue;
        --it;
        const char* old = reinterpret_cast<const char*>(it->oldAddr);
        if (p >= old && p < old + it->size) {
            const size_t off = static_cast<size_t>(p - old);       // val_ 槽位在对象内偏移
            GcObject** newValPtr = reinterpret_cast<GcObject**>(
                reinterpret_cast<char*>(it->newAddr) + off);       // 新 val_ 槽位地址
            rootPtr = newValPtr;                                    // 1) 重定位 globalRoots_ 元素
            if (off >= kGcHandlePtrRefValDelta) {
                // 2) 同步对象内 ptr_ref_ 槽位（memcpy 后新对象内 off-8 处仍为旧 &val_，
                //    改写为 newValPtr，保证 ~GcRootHandle 注销时 std::find 命中）
                //    槽位内容类型为 GcObject**（GcRootHandleBase::ptr_ref_）
                *reinterpret_cast<GcObject***>(
                    reinterpret_cast<char*>(it->newAddr) + off - kGcHandlePtrRefValDelta) =
                    newValPtr;
            }
        }
    }
}

// 线性版重定位：用于中页/大页（对象数量少，遍历 forwardMap 足够）。
// 逻辑与 relocateGlobalRootPtrs 相同（含对象内 ptr_ref_ 槽位同步）。
void GcHeap::relocateRootsInForwardMap(
    const std::vector<std::tuple<GcObject*, GcObject*, size_t>>& forwardMap) {
    std::lock_guard<std::mutex> lk(globalRoots_m_);
    for (auto*& rootPtr : globalRoots_) {
        const char* p = reinterpret_cast<const char*>(rootPtr);
        for (const auto& entry : forwardMap) {
            const auto& [oldAddr, newAddr, size] = entry;
            const char* old = reinterpret_cast<const char*>(oldAddr);
            if (p >= old && p < old + size) {
                const size_t off = static_cast<size_t>(p - old);       // val_ 槽位在对象内偏移
                GcObject** newValPtr = reinterpret_cast<GcObject**>(
                    reinterpret_cast<char*>(newAddr) + off);           // 新 val_ 槽位地址
                rootPtr = newValPtr;                                    // 1) 重定位 globalRoots_ 元素
                if (off >= kGcHandlePtrRefValDelta) {
                    // 2) 同步对象内 ptr_ref_ 槽位（见 relocateGlobalRootPtrs 说明；
                    //    槽位内容类型为 GcObject**（GcRootHandleBase::ptr_ref_））
                    *reinterpret_cast<GcObject***>(
                        reinterpret_cast<char*>(newAddr) + off - kGcHandlePtrRefValDelta) =
                        newValPtr;
                }
                break;
            }
        }
    }
}

void GcHeap::updateObjectFields(GcObject* obj) {
    // 对象可能已 forwarded（desc 被覆盖为 forwardingPtr），需从 savedDescs_ 获取原始 desc
    const TypeDescriptor* desc;
    if (obj->forwarded()) {
        auto it = savedDescs_.find(obj);
        if (it == savedDescs_.end()) return;
        desc = it->second;
    } else {
        desc = obj->desc;
    }
    // P2b：动态 desc 钩子应用在 desc 恢复之后（dynamicDesc 依赖运行时字段如 index_）
    if (desc && desc->dynamicDesc) desc = desc->dynamicDesc(obj);

    if (!desc || (desc->ptrFieldCount == 0 && desc->anySlotCount == 0)) return;

    char* base = reinterpret_cast<char*>(obj);
    for (size_t i = 0; i < desc->ptrFieldCount; ++i) {
        GcObject** fieldPtr = reinterpret_cast<GcObject**>(base + desc->ptrFieldOffsets[i]);
        if (*fieldPtr && (*fieldPtr)->forwarded()) {
            *fieldPtr = (*fieldPtr)->forwardingPtr();
        }
    }
    // feature-21 P8（D13）：Any 槽 —— kind==Ptr 且 v.p 已转发才重写；I64/F64 原样保留
    for (size_t i = 0; i < desc->anySlotCount; ++i) {
        auto* a = reinterpret_cast<reflect::Any*>(base + desc->anySlotOffsets[i]);
        if (a->kind == reflect::Any::Kind::Ptr && a->v.p && a->v.p->forwarded()) {
            a->v.p = a->v.p->forwardingPtr();
        }
    }
}

void GcHeap::updateInlineArrayElements(GcObject* obj) {
    const TypeDescriptor* desc;
    if (obj->forwarded()) {
        auto it = savedDescs_.find(obj);
        if (it == savedDescs_.end()) return;
        desc = it->second;
    } else {
        desc = obj->desc;
    }
    // P2b：钩子应用在 desc 恢复之后
    if (desc && desc->dynamicDesc) desc = desc->dynamicDesc(obj);

    if (!desc || desc->inlineArrayFieldCount == 0 || !desc->inlineArrayFields) return;

    char* base = reinterpret_cast<char*>(obj);
    for (size_t i = 0; i < desc->inlineArrayFieldCount; ++i) {
        const InlineArrayField& iaf = desc->inlineArrayFields[i];
        // #7：无 GC 引用的值数组跳过；D13：Any 元素数组走第三分支
        if (!iaf.isPtrArray && iaf.elemGCOffset < 0 && iaf.elemAnyKindOffset < 0) continue;

        int32_t count = *reinterpret_cast<int32_t*>(base + iaf.lengthOffset);
        if (iaf.elemAnyKindOffset >= 0) {
            // feature-21 P8（D13）：Array<Any> —— kind==Ptr 才按 forwarded 重写 v.p
            char* elemBase = base + iaf.offset;
            for (int32_t j = 0; j < count; ++j) {
                auto* a = reinterpret_cast<reflect::Any*>(
                    elemBase + static_cast<size_t>(j) * iaf.elemStride);
                if (a->kind == reflect::Any::Kind::Ptr && a->v.p && a->v.p->forwarded()) {
                    a->v.p = a->v.p->forwardingPtr();
                }
            }
        } else if (iaf.isPtrArray) {
            GcObject** elems = reinterpret_cast<GcObject**>(base + iaf.offset);
            for (int32_t j = 0; j < count; ++j) {
                if (elems[j] && elems[j]->forwarded()) {
                    elems[j] = elems[j]->forwardingPtr();
                }
            }
        } else {
            // #7：接口视图元素——重写元素内 self 子偏移（适配器 compact 移动后
            // 更新为新地址），否则 self 悬垂 → 访问崩溃
            char* elemBase = base + iaf.offset;
            for (int32_t j = 0; j < count; ++j) {
                GcObject** selfPtr = reinterpret_cast<GcObject**>(
                    elemBase + static_cast<size_t>(j) * iaf.elemStride + iaf.elemGCOffset);
                if (*selfPtr && (*selfPtr)->forwarded()) {
                    *selfPtr = (*selfPtr)->forwardingPtr();
                }
            }
        }
    }
}

// 合并的字段 + 内联数组更新（单次遍历，desc 解析一次——缓存友好）。
// updateAllReferences 并行分片路径使用；中页/大页路径（updateMediumPageReferences）
// 仍用上面两个分立函数。
void GcHeap::updateObjectAllFields(GcObject* obj) {
    // 对象可能已 forwarded（desc 被覆盖为 forwardingPtr），需从 savedDescs_ 获取原始 desc
    const TypeDescriptor* desc;
    if (obj->forwarded()) {
        auto it = savedDescs_.find(obj);
        if (it == savedDescs_.end()) return;
        desc = it->second;
    } else {
        desc = obj->desc;
    }
    // P2b：动态 desc 钩子应用在 desc 恢复之后（dynamicDesc 依赖运行时字段如 index_）
    if (desc && desc->dynamicDesc) desc = desc->dynamicDesc(obj);
    if (!desc) return;

    char* base = reinterpret_cast<char*>(obj);
    // 指针字段
    for (size_t i = 0; i < desc->ptrFieldCount; ++i) {
        GcObject** fieldPtr = reinterpret_cast<GcObject**>(base + desc->ptrFieldOffsets[i]);
        if (*fieldPtr && (*fieldPtr)->forwarded()) {
            *fieldPtr = (*fieldPtr)->forwardingPtr();
        }
    }
    // feature-21 P8（D13）：Any 槽（与 updateObjectFields 同口径）
    for (size_t i = 0; i < desc->anySlotCount; ++i) {
        auto* a = reinterpret_cast<reflect::Any*>(base + desc->anySlotOffsets[i]);
        if (a->kind == reflect::Any::Kind::Ptr && a->v.p && a->v.p->forwarded()) {
            a->v.p = a->v.p->forwardingPtr();
        }
    }
    // 内联数组元素
    if (desc->inlineArrayFieldCount && desc->inlineArrayFields) {
        for (size_t i = 0; i < desc->inlineArrayFieldCount; ++i) {
            const InlineArrayField& iaf = desc->inlineArrayFields[i];
            // #7：无 GC 引用的值数组跳过；D13：Any 元素数组走第三分支
            if (!iaf.isPtrArray && iaf.elemGCOffset < 0 && iaf.elemAnyKindOffset < 0) continue;
            int32_t count = *reinterpret_cast<int32_t*>(base + iaf.lengthOffset);
            if (iaf.elemAnyKindOffset >= 0) {
                // feature-21 P8（D13）：Array<Any> —— kind==Ptr 才重写 v.p
                char* elemBase = base + iaf.offset;
                for (int32_t j = 0; j < count; ++j) {
                    auto* a = reinterpret_cast<reflect::Any*>(
                        elemBase + static_cast<size_t>(j) * iaf.elemStride);
                    if (a->kind == reflect::Any::Kind::Ptr && a->v.p && a->v.p->forwarded()) {
                        a->v.p = a->v.p->forwardingPtr();
                    }
                }
            } else if (iaf.isPtrArray) {
                GcObject** elems = reinterpret_cast<GcObject**>(base + iaf.offset);
                for (int32_t j = 0; j < count; ++j) {
                    if (elems[j] && elems[j]->forwarded()) {
                        elems[j] = elems[j]->forwardingPtr();
                    }
                }
            } else {
                // #7：接口视图元素——重写元素内 self 子偏移（见 updateInlineArrayElements）
                char* elemBase = base + iaf.offset;
                for (int32_t j = 0; j < count; ++j) {
                    GcObject** selfPtr = reinterpret_cast<GcObject**>(
                        elemBase + static_cast<size_t>(j) * iaf.elemStride + iaf.elemGCOffset);
                    if (*selfPtr && (*selfPtr)->forwarded()) {
                        *selfPtr = (*selfPtr)->forwardingPtr();
                    }
                }
            }
        }
    }
}

// ============================================================
// 阶段 2：地址反查
// ============================================================

MediumPage* GcHeap::findMediumPage(GcObject* obj) const {
    const char* ptr = reinterpret_cast<const char*>(obj);
    for (MediumPage* p = mediumPages_; p; p = p->next) {
        if (ptr >= p->data && ptr < p->data + MediumPage::kSize) {
            return p;
        }
    }
    return nullptr;
}

LargePage* GcHeap::findLargePage(GcObject* obj) const {
    const char* ptr = reinterpret_cast<const char*>(obj);
    for (LargePage* p = largePages_; p; p = p->next) {
        if (ptr >= p->data && ptr < p->data + LargePage::kSize) {
            return p;
        }
    }
    return nullptr;
}

PageClass GcHeap::pageClassOf(GcObject* obj) const {
    if (findMediumPage(obj)) return PageClass::Medium;
    if (findLargePage(obj))  return PageClass::Large;
    return PageClass::Small;
}

bool GcHeap::isGCAddress(const void* p) const {
    const char* c = static_cast<const char*>(p);
    for (Page* pg = headPage_; pg; pg = pg->next)
        if (c >= pg->data && c < pg->data + kPageSize) return true;
    for (MediumPage* pg = mediumPages_; pg; pg = pg->next)
        if (c >= pg->data && c < pg->data + MediumPage::kSize) return true;
    for (LargePage* pg = largePages_; pg; pg = pg->next)
        if (c >= pg->data && c < pg->data + LargePage::kSize) return true;
    if (los_.contains(reinterpret_cast<GcObject*>(const_cast<void*>(p)))) return true;   // bug-79 L2：补 LOS 页（对齐栈扫描路径 los_.contains）
    return false;
}

// ============================================================
// 阶段 2：中页滑动窗口多页 compact
// ============================================================

bool GcHeap::shouldCompactMedium() {
    size_t pageCount = 0;
    for (MediumPage* p = mediumPages_; p; p = p->next) pageCount++;
    if (pageCount == 0) return false;

    size_t totalBytes = pageCount * MediumPage::kSize;
    size_t usedBytes = 0;
    for (auto* obj : youngObjects_) {
        if (findMediumPage(obj)) usedBytes += obj->allocSize();
    }
    for (auto* obj : oldObjects_) {
        if (findMediumPage(obj)) usedBytes += obj->allocSize();
    }

    size_t fragmentation = (totalBytes > usedBytes)
                          ? (totalBytes - usedBytes) * 100 / totalBytes
                          : 0;
    return fragmentation > kMediumCompactFragmentationThreshold;
}

void GcHeap::compactMediumPages() {
    // 收集中页上的存活对象
    std::vector<GcObject*> toCompact;
    for (auto* obj : youngObjects_) {
        if (findMediumPage(obj)) toCompact.push_back(obj);
    }
    for (auto* obj : oldObjects_) {
        if (findMediumPage(obj)) toCompact.push_back(obj);
    }

    if (toCompact.empty()) {
        // 无存活对象，释放所有中页到 freeMediumPages_
        for (MediumPage* p = mediumPages_; p; ) {
            MediumPage* next = p->next;
            p->bumpOffset = 0;
            p->next = nullptr;
            freeMediumPages_.push_back(p);
            p = next;
        }
        mediumPages_ = nullptr;
        currentMediumPage_ = nullptr;
        return;
    }

    // 按地址升序排序（提高缓存局部性）
    std::sort(toCompact.begin(), toCompact.end());

    // 滑动窗口搬运：取空闲中页作目标，bump 分配存活对象
    // 三元组 {oldAddr, newAddr, size}：size 供 globalRoots_ 重定位做区间判定
    //（旧页释放后不能回读 oldAddr->allocSize()，故 push 时记录）
    std::vector<std::tuple<GcObject*, GcObject*, size_t>> forwardMap;
    MediumPage* newHead = nullptr;
    MediumPage* newTail = nullptr;
    MediumPage* curPage = nullptr;

    auto ensureMediumSpace = [&](size_t size) -> bool {
        if (!curPage || !curPage->canFit(size)) {
            if (!freeMediumPages_.empty()) {
                curPage = freeMediumPages_.back();
                freeMediumPages_.pop_back();
                curPage->bumpOffset = 0;
                curPage->next = nullptr;
            } else {
                curPage = allocMediumPage();
                if (!curPage) return false;
            }
            if (!newHead) { newHead = newTail = curPage; }
            else { newTail->next = curPage; newTail = curPage; }
        }
        return true;
    };

    savedDescs_.clear();

    for (auto* obj : toCompact) {
        size_t size = obj->allocSize();
        if (!ensureMediumSpace(size)) {
            // OOM：放弃 compact，保留原有中页布局
            for (MediumPage* p = newHead; p; ) {
                MediumPage* next = p->next;
                freeMediumPage(p);
                p = next;
            }
            savedDescs_.clear();
            return;
        }

        char* dest = curPage->data + curPage->bumpOffset;
        // 8 字节对齐
        dest = reinterpret_cast<char*>((reinterpret_cast<uintptr_t>(dest) + 7) & ~uintptr_t(7));
        curPage->bumpOffset = (dest - curPage->data) + size;

        GcObject* newAddr = reinterpret_cast<GcObject*>(dest);
        savedDescs_[obj] = obj->desc;
        obj->setForwardingPtr(newAddr);
        forwardMap.push_back({obj, newAddr, size});
    }

    // 拷贝对象到新位置
    for (auto& [oldAddr, newAddr, size] : forwardMap) {
        std::memcpy(newAddr, oldAddr, size);
        newAddr->desc = savedDescs_[oldAddr];
        newAddr->setForwarded(false);
    }

    // 释放旧中页到 freeMediumPages_
    for (MediumPage* p = mediumPages_; p; ) {
        MediumPage* next = p->next;
        p->bumpOffset = 0;
        p->next = nullptr;
        freeMediumPages_.push_back(p);
        p = next;
    }

    // 更新中页链表
    mediumPages_ = newHead;
    currentMediumPage_ = newTail;

    // 更新 youngObjects_ / oldObjects_ 中的引用
    for (auto& [oldAddr, newAddr, size] : forwardMap) {
        for (auto& obj : youngObjects_) if (obj == oldAddr) obj = newAddr;
        for (auto& obj : oldObjects_)   if (obj == oldAddr) obj = newAddr;
    }

    // 注：字段引用更新（updateMediumPageReferences）与高水位归还
    // 已移至调用方统一执行（sweepPhaseAll/mixedGc 等）——中页 compact 与
    // 大页 sweep 同时执行时避免重复全量遍历；高水位归还必须在引用更新之后
    //（旧中页数据区仍存有 forwardingPtr，先 munmap 再读会段错误）

    // 重定位位于中页对象内部的 globalRoots_ rootPtr（对象被搬运后 &val_ 悬垂，
    // 见 relocateGlobalRootPtrs 方案 P 说明；旧中页已进 freeMediumPages_，只做地址运算）
    relocateRootsInForwardMap(forwardMap);

    savedDescs_.clear();
}

void GcHeap::updateMediumPageReferences() {
    auto updatePtr = [](GcObject*& ref) {
        if (ref && ref->forwarded()) {
            ref = ref->forwardingPtr();
        }
    };

    // 更新所有线程的 GcRootHandle 链表
    for (auto* list : threadRootLists_) {
        for (GcRootHandleBase* node = list->head; node; node = node->next_) {
            GcObject** fieldPtr = node->ptr_ref_;
            if (fieldPtr && *fieldPtr) updatePtr(*fieldPtr);
        }
    }

    // 更新 globalRoots_
    {
        std::lock_guard<std::mutex> lk(globalRoots_m_);
        for (auto* rootPtr : globalRoots_) {
            GcObject* obj;
            std::memcpy(&obj, rootPtr, sizeof(GcObject*));
            // [FIX-BUG110] 与 bug-89 在 :359（小页路径·步骤 3）的加固同源同判据：
            //   中页路径这一份是 bug-89 未覆盖的同族副本，脏/悬垂槽值直接
            //   obj->forwarded() 即 UB。isGCAddress 只做区间比较、不解引用。
            if (obj && isGCAddress(obj) && obj->forwarded()) {
                GcObject* newPtr = obj->forwardingPtr();
                std::memcpy(rootPtr, &newPtr, sizeof(GcObject*));
            }
        }
    }

    // 更新对象字段 + 内联数组元素（原 4 趟串行合并为 1 趟并行，
    // 复用 updateObjectAllFields：desc 只解析一次，缓存友好）
    {
        size_t youngTotal = youngObjects_.size();
        size_t total = youngTotal + oldObjects_.size();
        parallelFor(total, kParallelUpdateThreshold,
            [this, youngTotal](size_t begin, size_t end) {
                for (size_t i = begin; i < end; ++i) {
                    GcObject* obj = (i < youngTotal) ? youngObjects_[i]
                                                     : oldObjects_[i - youngTotal];
                    updateObjectAllFields(obj);
                }
            });
    }

    // 更新 weakHandles_
    {
        std::lock_guard<std::mutex> lk(weakHandles_m_);
        for (auto* wh : weakHandles_) updatePtr(wh->ptr_);
    }

    // 更新 oomError_
    if (oomError_.kind) {
        GcObject* tmp = static_cast<GcObject*>(oomError_.kind);
        updatePtr(tmp);
        oomError_.kind = static_cast<GcString*>(tmp);
    }
    if (oomError_.message) {
        GcObject* tmp = static_cast<GcObject*>(oomError_.message);
        updatePtr(tmp);
        oomError_.message = static_cast<GcString*>(tmp);
    }
    if (oomError_.file) {
        GcObject* tmp = static_cast<GcObject*>(oomError_.file);
        updatePtr(tmp);
        oomError_.file = static_cast<GcString*>(tmp);
    }
    if (oomError_.stack) {
        GcObject* tmp = reinterpret_cast<GcObject*>(oomError_.stack);
        updatePtr(tmp);
        oomError_.stack = reinterpret_cast<Array<uint64_t>*>(tmp);
    }

    // 更新 rememberedSet_
    {
        std::set<GcObject*> newRemembered;
        for (auto* obj : rememberedSet_) {
            if (obj && obj->forwarded()) {
                newRemembered.insert(obj->forwardingPtr());
            } else {
                newRemembered.insert(obj);
            }
        }
        rememberedSet_ = std::move(newRemembered);
    }
}

// 中页高水位归还：若 freeMediumPages_ > usedMediumPages_ / 4，归还多余页给 OS。
// 时序约束：必须在 updateMediumPageReferences() 之后调用——旧中页数据区仍存有
// 对象的 forwardingPtr（字段引用更新需读取），先 munmap 再读会段错误。
// （原位于 compactMediumPages 末尾；引用更新移至调用方后一并迁出）
void GcHeap::reclaimExcessMediumPages() {
    size_t usedCount = 0;
    for (MediumPage* p = mediumPages_; p; p = p->next) usedCount++;
    size_t freeCount = freeMediumPages_.size();
    if (freeCount * kFreeMediumHighWatermarkRatio > usedCount) {
        size_t keepCount = usedCount / kFreeMediumHighWatermarkRatio;
        while (freeMediumPages_.size() > keepCount) {
            MediumPage* p = freeMediumPages_.back();
            freeMediumPages_.pop_back();
            freeMediumPage(p);
        }
    }
}

// ============================================================
// 阶段 2：大页 mark-sweep（不 compact，仅回收未标记对象空间）
// ============================================================

bool GcHeap::shouldSweepLargePages() {
    if (largePageAllocAttempts_ == 0) return false;
    size_t failRate = largePageAllocFails_ * 100 / largePageAllocAttempts_;
    return failRate > kLargeSweepAllocFailThreshold;
}

void GcHeap::sweepLargePages() {
    // 大页对象通过 youngObjects_/oldObjects_ 索引
    // mark-sweep：未标记的对象被丢弃（不释放页，仅重置 bumpOffset 准备复用）
    // 简化策略：扫描所有大页对象，识别未标记的，记录其占用范围
    // 当前实现：完全重排所有大页上的存活对象
    //   1. 收集所有大页上的存活对象
    //   2. 清空大页链表的 bumpOffset
    //   3. 重新 bump 分配存活对象到新位置
    //   4. 更新引用

    std::vector<GcObject*> toKeep;
    for (auto* obj : youngObjects_) {
        if (findLargePage(obj) && obj->marked()) toKeep.push_back(obj);
    }
    for (auto* obj : oldObjects_) {
        if (findLargePage(obj) && obj->marked()) toKeep.push_back(obj);
    }

    if (toKeep.empty()) {
        // 无存活对象，重置所有大页 bumpOffset
        for (LargePage* p = largePages_; p; p = p->next) {
            p->bumpOffset = 0;
        }
        currentLargePage_ = largePages_;
        largePageAllocFails_ = 0;
        largePageAllocAttempts_ = 0;
        return;
    }

    // 按地址排序
    std::sort(toKeep.begin(), toKeep.end());

    // 重新 bump 分配到第一个大页
    LargePage* curPage = largePages_;
    if (!curPage) {
        currentLargePage_ = nullptr;
        return;
    }
    curPage->bumpOffset = 0;

    // 三元组 {oldAddr, newAddr, size}：size 供 globalRoots_ 重定位做区间判定
    //（旧页释放/复用后不能回读 oldAddr->allocSize()，故 push 时记录）
    std::vector<std::tuple<GcObject*, GcObject*, size_t>> forwardMap;
    savedDescs_.clear();

    for (auto* obj : toKeep) {
        size_t size = obj->allocSize();
        size_t alignedSize = (size + 7) & ~size_t(7);

        if (!curPage || !curPage->canFit(alignedSize)) {
            curPage = curPage ? curPage->next : nullptr;
            if (!curPage) {
                // 大页空间不足，申请新大页
                LargePage* newPage = allocLargePage();
                if (!newPage) break;  // OOM：放弃 sweep
                newPage->next = largePages_;
                largePages_ = newPage;
                curPage = newPage;
            }
            curPage->bumpOffset = 0;
        }

        char* dest = curPage->data + curPage->bumpOffset;
        curPage->bumpOffset += alignedSize;

        GcObject* newAddr = reinterpret_cast<GcObject*>(dest);
        savedDescs_[obj] = obj->desc;
        obj->setForwardingPtr(newAddr);
        forwardMap.push_back({obj, newAddr, size});
    }

    // 拷贝对象
    for (auto& [oldAddr, newAddr, size] : forwardMap) {
        std::memcpy(newAddr, oldAddr, size);
        newAddr->desc = savedDescs_[oldAddr];
        newAddr->setForwarded(false);
    }

    // 注：字段引用更新（updateMediumPageReferences）已移至调用方统一执行
    //（sweepPhaseAll/mixedGc 等）——中页 compact 与大页 sweep 同时执行时避免重复全量遍历

    // 重定位位于大页对象内部的 globalRoots_ rootPtr（大页 sweep 同样搬运对象，
    // 见 relocateGlobalRootPtrs 方案 P 说明；只做地址运算，不 deref 旧地址）
    relocateRootsInForwardMap(forwardMap);

    // 更新 youngObjects_ / oldObjects_ 中的引用
    for (auto& [oldAddr, newAddr, size] : forwardMap) {
        for (auto& obj : youngObjects_) if (obj == oldAddr) obj = newAddr;
        for (auto& obj : oldObjects_)   if (obj == oldAddr) obj = newAddr;
    }

    savedDescs_.clear();

    // 重置分配失败统计
    largePageAllocFails_ = 0;
    largePageAllocAttempts_ = 0;
}

} // namespace aura_rt

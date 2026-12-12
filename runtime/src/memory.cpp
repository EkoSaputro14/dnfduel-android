// Guest address space on the host: fixed reserved ranges, commit on demand, and a Horizon-style memory map
// for svcQueryMemory.
#include <algorithm>
#include <cstdio>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include <nx/runtime.h>

#include "platform.h"

namespace nx {

namespace {

std::mutex g_vm_lock;
std::map<uint64_t, VmInfo> g_vm;  // start -> block (non-overlapping; gaps are free)
uint64_t g_kernel_next = kKernelBase;

void reserve(uint64_t addr, uint64_t size, const char* what) {
    if (!plat::reserve(addr, size))
        fatal("cannot reserve %s at %llx (+%llx): the range is in use", what, (unsigned long long)addr,
              (unsigned long long)size);
}

#if defined(__ANDROID__)
bool overlaps_module_guard(uint64_t addr, uint64_t size) {
    // Keep the module arena and the 2 MiB below kModuleBase free for NCE's early stub pool.
    constexpr uint64_t kGuardLo = kModuleBase - 0x200000ull;
    constexpr uint64_t kGuardHi = kModuleBase + 0x20000000ull;
    return addr < kGuardHi && addr + size > kGuardLo;
}

std::vector<std::pair<uint64_t, uint64_t>> find_free_android_gaps(uint64_t min_base) {
    std::vector<std::pair<uint64_t, uint64_t>> busy;
    constexpr uint64_t kGuardLo = kModuleBase - 0x200000ull;
    constexpr uint64_t kGuardHi = kModuleBase + 0x20000000ull;
    busy.emplace_back(kGuardLo, kGuardHi);
    if (std::FILE* f = std::fopen("/proc/self/maps", "r")) {
        char line[512];
        while (std::fgets(line, sizeof line, f)) {
            unsigned long long s = 0, e = 0;
            if (std::sscanf(line, "%llx-%llx", &s, &e) == 2 && e > s)
                busy.emplace_back(uint64_t(s), uint64_t(e));
        }
        std::fclose(f);
    }
    std::sort(busy.begin(), busy.end());
    std::vector<std::pair<uint64_t, uint64_t>> gaps;
    constexpr uint64_t kAlign = 0x4000000ull;  // 64 MiB alignment
    uint64_t cur = (min_base + kAlign - 1) & ~(kAlign - 1);
    const uint64_t limit = (kAddressSpaceBase + kAddressSpaceSize) & ~(kAlign - 1);
    for (const auto& [s, e] : busy) {
        if (e <= cur) continue;
        if (s >= limit) break;
        if (s > cur) {
            uint64_t gap_end = s & ~(kAlign - 1);
            if (gap_end > cur) gaps.emplace_back(cur, gap_end - cur);
        }
        if (e > cur) cur = (e + kAlign - 1) & ~(kAlign - 1);
        if (cur >= limit) break;
    }
    if (cur < limit) gaps.emplace_back(cur, limit - cur);
    std::sort(gaps.begin(), gaps.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return gaps;
}

void reserve_stack_android() {
    if (plat::reserve(kStackBase, kStackSize)) return;
    const uint64_t orig = kStackBase;
    static const uint64_t kStackFallback[] = {0x6C00000000ull, 0x6400000000ull, 0x5800000000ull, 0x4800000000ull,
                                              0x3800000000ull, 0x2800000000ull, 0x1800000000ull};
    for (uint64_t cand : kStackFallback) {
        if (overlaps_module_guard(cand, kStackSize)) continue;
        if (plat::reserve(cand, kStackSize)) {
            log("memory: stack range %llx (+%llx) is in use on this device: using %llx",
                (unsigned long long)orig, (unsigned long long)kStackSize, (unsigned long long)cand);
            kStackBase = cand;
            return;
        }
    }
    for (const auto& [base, len] : find_free_android_gaps(0x0400000000ull)) {
        if (len < kStackSize) break;
        if (plat::reserve(base, kStackSize)) {
            log("memory: stack range %llx (+%llx) is in use on this device: using %llx",
                (unsigned long long)orig, (unsigned long long)kStackSize, (unsigned long long)base);
            kStackBase = base;
            return;
        }
    }
    fatal("cannot reserve stack at %llx (+%llx): the range is in use", (unsigned long long)orig,
          (unsigned long long)kStackSize);
}

void reserve_alias_android() {
    if (plat::reserve(kAliasBase, kAliasSize)) return;
    const uint64_t orig_base = kAliasBase;
    const uint64_t orig_size = kAliasSize;
    const uint64_t as_end = kAddressSpaceBase + kAddressSpaceSize;
    static const uint64_t kAliasSizes[] = {0x1000000000ull, 0x800000000ull, 0x400000000ull};
    static const uint64_t kAliasCandidates[] = {0x2000000000ull, 0x1000000000ull, 0x3000000000ull, 0x5800000000ull,
                                                0x0800000000ull, 0x4800000000ull, 0x7000000000ull, 0x2800000000ull,
                                                0x1800000000ull, 0x3800000000ull};
    for (uint64_t sz : kAliasSizes) {
        for (uint64_t cand : kAliasCandidates) {
            if (cand + sz > as_end || overlaps_module_guard(cand, sz)) continue;
            if (plat::reserve(cand, sz)) {
                log("memory: alias range %llx (+%llx) is in use on this device: using %llx (+%llx)",
                    (unsigned long long)orig_base, (unsigned long long)orig_size, (unsigned long long)cand,
                    (unsigned long long)sz);
                kAliasBase = cand;
                kAliasSize = sz;
                return;
            }
        }
    }
    // Fragmented 39-bit address space (e.g. Android 15/16 ASLR): pick the largest free gap in /proc/self/maps.
    for (uint64_t min_base : {uint64_t(0x0400000000ull), kAddressSpaceBase}) {
        for (const auto& [base, len] : find_free_android_gaps(min_base)) {
            uint64_t sz = std::min(len, orig_size);
            while (sz >= 0x40000000ull) {  // down to 1 GiB minimum
                if (!overlaps_module_guard(base, sz) && plat::reserve(base, sz)) {
                    log("memory: alias range %llx (+%llx) is in use on this device: using %llx (+%llx)",
                        (unsigned long long)orig_base, (unsigned long long)orig_size, (unsigned long long)base,
                        (unsigned long long)sz);
                    kAliasBase = base;
                    kAliasSize = sz;
                    return;
                }
                sz = (sz / 2) & ~0xFFFull;
            }
        }
    }
    fatal("cannot reserve alias at %llx (+%llx): the range is in use", (unsigned long long)orig_base,
          (unsigned long long)orig_size);
}
#endif

}  // namespace

void memory_init() {
    reserve(kModuleBase, 0x20000000, "modules");
    reserve(kHeapBase, kHeapMax, "heap");
    reserve(kKernelBase, kKernelSize, "kernel");
    // The thunk range only names HLE functions: calls to it are dispatched by address (loader.cpp) and nothing is ever
    // mapped, read or run there, so a host mapping already in it is harmless. On a POCO F6 (Android 15, Adreno 735,
    // Xiaomi 24069PC21G) something sat at 0x6F00000000 and this was fatal: the app closed as soon as the game started.
#if NX_NCE
    // Native execution: the thunks are real code there (a stub per 16 bytes, nce.cpp), and their common code after.
    bool thunks_ok = plat::reserve(kThunkBase, kThunkSize + 0x10000);
#if defined(__ANDROID__)
    // If that address is taken on this device, use another free one (the thunks are called by absolute address from
    // the GOT and from hooks far from the modules, so any range far from them works). All before the first thunk is handed out.
    static const uint64_t kThunkFallback[] = {0x4800000000ull, 0x3800000000ull, 0x6E00000000ull,
                                              0x6D00000000ull, 0x6C00000000ull, 0x6F00000000ull};
    for (size_t i = 0; !thunks_ok && i < sizeof kThunkFallback / sizeof *kThunkFallback; i++) {
        if (!plat::reserve(kThunkFallback[i], kThunkSize + 0x10000)) continue;
        log("memory: the HLE range %llx is in use on this device: using %llx", (unsigned long long)kThunkBase,
            (unsigned long long)kThunkFallback[i]);
        kThunkBase = kThunkFallback[i];
        thunks_ok = true;
    }
#endif
    if (!thunks_ok)
        fatal("cannot reserve the HLE range at %llx: the range is in use on this device", (unsigned long long)kThunkBase);
#else
    if (!plat::reserve(kThunkBase, kThunkSize))
        log("memory: thunk range %llx (+%llx) already in use on this device: not reserved (only an address range for "
            "HLE calls, never mapped)", (unsigned long long)kThunkBase, (unsigned long long)kThunkSize);
#endif
#if defined(__ANDROID__)
    reserve_stack_android();
    reserve_alias_android();
#else
    reserve(kAliasBase, kAliasSize, "alias");
    reserve(kStackBase, kStackSize, "stack");
#endif
    // Only the alias and stack regions are free for the guest to pick addresses in (nn::os maps shared memory,
    // transfer memory and thread stacks at random free addresses); everything else is reported inaccessible.
    vm_set(kAddressSpaceBase, kAddressSpaceSize, kMemInaccessible, 0);
    vm_set(kAliasBase, kAliasSize, kMemFree, 0);
    vm_set(kStackBase, kStackSize, kMemFree, 0);
}

bool commit(uint64_t addr, uint64_t size) {
    return plat::commit(addr, size);
}

void decommit(uint64_t addr, uint64_t size) {
    plat::decommit(addr, size);
}

uint64_t kernel_alloc(uint64_t size, uint64_t align) {
    std::lock_guard lk(g_vm_lock);
    uint64_t a = (g_kernel_next + align - 1) & ~(align - 1);
    size = (size + 0xFFF) & ~0xFFFull;
    if (a + size > kKernelBase + kKernelSize) fatal("kernel region exhausted");
    g_kernel_next = a + size;
    if (!commit(a, size)) fatal("kernel_alloc commit failed");
    return a;
}

void vm_set(uint64_t addr, uint64_t size, uint32_t state, uint32_t perm) {
    std::lock_guard lk(g_vm_lock);
    uint64_t end = addr + size;
    // Cut overlapping blocks.
    auto it = g_vm.lower_bound(addr);
    if (it != g_vm.begin()) {
        auto p = std::prev(it);
        if (p->second.addr + p->second.size > addr) it = p;
    }
    while (it != g_vm.end() && it->second.addr < end) {
        VmInfo b = it->second;
        it = g_vm.erase(it);
        if (b.addr < addr) g_vm[b.addr] = {b.addr, addr - b.addr, b.state, b.perm};
        if (b.addr + b.size > end) g_vm[end] = {end, b.addr + b.size - end, b.state, b.perm};
    }
    if (state != kMemFree) g_vm[addr] = {addr, size, state, perm};
}

VmInfo vm_query(uint64_t addr) {
    std::lock_guard lk(g_vm_lock);
    auto it = g_vm.upper_bound(addr);
    uint64_t gap_end = it == g_vm.end() ? kAddressSpaceBase + kAddressSpaceSize : it->first;
    if (it != g_vm.begin()) {
        auto p = std::prev(it);
        if (addr < p->second.addr + p->second.size) return p->second;
        uint64_t gap_start = p->second.addr + p->second.size;
        return {gap_start, gap_end - gap_start, kMemFree, 0};
    }
    uint64_t gap_start = addr < kAddressSpaceBase ? 0 : kAddressSpaceBase;
    if (addr < kAddressSpaceBase) gap_end = kAddressSpaceBase;
    return {gap_start, gap_end - gap_start, kMemFree, 0};
}

}  // namespace nx

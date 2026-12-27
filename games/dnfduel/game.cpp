// DNF Duel (0100380017D3E000, BID 7E3B875A3F823346 v1.0.1 / 96C3649FD053BFC7 v1.8.1): Unreal Engine 4 (RED) + NVN.
#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <nx/game.h>
#include <nx/runtime.h>
#include "platform.h"

namespace fs = std::filesystem;

namespace nx {

fs::path resolve_guest_path(const std::string& guest);  // hle_fs.cpp

const game::Info game::kInfo = {"dnfduel", "DNF Duel", 0x0100380017D3E000ull, "io.github.dnfduelrecomp",
                                "private/dnfduel", 0x5000000 /* main.npdm META +0x14 */,
                                "7E3B875A3F823346", true /* vamm_enabled */};

namespace {

void zero_stub(CPU& c) { c.x[0] = 0; }
void noop_stub(CPU&) {}
extern "C" void dnf_spin_sleep_us() {
    struct timespec ts{0, 500'000};
    nanosleep(&ts, nullptr);
}

// ---- POSIX stdio / fd / dir bridge for Switch mount paths ("rom:/...", "save:/...") ----
constexpr uint64_t kFileTagBase = 0x4600000000ull;
constexpr uint64_t kFileTagMask = 0xFF00000000ull;
constexpr uint64_t kDirTagBase  = 0x4700000000ull;
constexpr int      kFdBase      = 0x400000;

std::mutex g_posix_lock;
uint64_t g_next_file = 1, g_next_dir = 1;
int g_next_fd = kFdBase;
std::unordered_map<uint64_t, FILE*> g_files;
std::unordered_map<int, int> g_fds;
struct DirWrap {
    DIR* d = nullptr;
    uint64_t dirent_guest = 0;
};
std::unordered_map<uint64_t, DirWrap> g_dirs;

uint64_t g_real_fopen = 0, g_real_fclose = 0, g_real_fread = 0, g_real_fwrite = 0, g_real_fseek = 0,
         g_real_ftell = 0, g_real_fflush = 0, g_real_fgets = 0;
uint64_t g_real_open = 0, g_real_close = 0, g_real_read = 0, g_real_write = 0, g_real_lseek = 0,
         g_real_stat = 0, g_real_fstat = 0, g_real_mkdir = 0, g_real_rmdir = 0, g_real_unlink = 0,
         g_real_rename = 0, g_real_opendir = 0, g_real_readdir = 0, g_real_closedir = 0;
uint64_t g_real_vabort = 0;
uint64_t g_real_query_mem = 0, g_real_alloc_region = 0, g_real_set_heap = 0, g_real_alloc_block = 0;
std::string read_utf16(uint64_t ptr, int max_chars = 128) {
    if (ptr < 0x4000000000ull || ptr >= 0x8000000000ull || (ptr & 1)) return {};
    std::string out;
    out.reserve(size_t(max_chars));
    for (int i = 0; i < max_chars; ++i) {
        uint16_t ch = ld<uint16_t>(ptr + uint64_t(i) * 2);
        if (!ch) break;
        out.push_back(ch < 128 ? char(ch) : '?');
    }
    return out;
}

uint64_t g_real_pak_read_req = 0, g_real_bulk_req = 0, g_real_open_async_read = 0, g_main_base = 0;
uint64_t g_pak_async_vtable = 0x6c68208ull;
uint64_t g_name_none_off = 0x805bb40ull;

struct BulkStreamCtx {
    bool active = false;
    bool in_redirect = false;
    uint32_t flags = 0;
    int64_t req_off = 0;
    int64_t req_sz = 0;
    uint64_t uexp_handle = 0;
    int64_t uasset_size = 0;
};
thread_local BulkStreamCtx g_bulk_ctx;

void hle_open_async_read(CPU& c) {
    const uint64_t plat_file = c.x[0];
    const uint64_t fname_ptr = c.x[1];
    call(c, g_real_open_async_read);
    const uint64_t h = c.x[0];
    if (!g_bulk_ctx.active || g_bulk_ctx.in_redirect || !h || !g_main_base) return;
    if (g_bulk_ctx.flags & 0x100u) return;

    const uint64_t vt = ld<uint64_t>(h);
    if (vt != g_main_base + g_pak_async_vtable) return;  // FPakAsyncReadFileHandle vtable

    const uint64_t uasset_sz = ld<uint64_t>(h + 0x28);
    if (uasset_sz == 0) return;
    if (g_bulk_ctx.req_off < int64_t(uasset_sz) && g_bulk_ctx.req_off + g_bulk_ctx.req_sz <= int64_t(uasset_sz)) return;

    // FUntypedBulkData without flags&0x100 registered the .uasset extension (0x80601f0) while passing an
    // archive-combined offset (TotalHeaderSize + offset_in_uexp). Redirect to the sibling .uexp file.
    if (fname_ptr < 0x4000000000ull || fname_ptr >= 0x8000000000ull || (fname_ptr & 1)) return;
    std::vector<uint16_t> u16;
    u16.reserve(256);
    for (int i = 0; i < 512; ++i) {
        uint16_t ch = ld<uint16_t>(fname_ptr + uint64_t(i) * 2);
        if (!ch) break;
        u16.push_back(ch);
    }
    if (u16.size() < 7) return;
    static const char kUasset[] = ".uasset";
    for (int i = 0; i < 7; ++i) {
        uint16_t ch = u16[u16.size() - 7 + i];
        if (ch >= 128 || std::tolower(static_cast<unsigned char>(ch)) != kUasset[i]) return;
    }
    u16.resize(u16.size() - 7);
    static const char kUexp[] = ".uexp";
    for (int i = 0; i < 5; ++i) u16.push_back(uint16_t(kUexp[i]));
    u16.push_back(0);

    g_bulk_ctx.in_redirect = true;
    c.x[0] = plat_file;
    c.x[1] = reinterpret_cast<uint64_t>(u16.data());
    call(c, g_real_open_async_read);
    g_bulk_ctx.in_redirect = false;

    const uint64_t h_uexp = c.x[0];
    if (h_uexp) {
        const uint64_t dtor = ld<uint64_t>(vt + 0x08);  // deleting destructor (~FPakAsyncReadFileHandle + free)
        if (dtor) {
            c.x[0] = h;
            call(c, dtor);
        }
        g_bulk_ctx.uexp_handle = h_uexp;
        g_bulk_ctx.uasset_size = int64_t(uasset_sz);
        static std::atomic<int> redir_logged{0};
        if (redir_logged.fetch_add(1) < 25) {
            std::string ascii;
            for (size_t i = 0; i + 1 < u16.size(); ++i) ascii.push_back(u16[i] < 128 ? char(u16[i]) : '?');
            log("dnfduel: uexp redirect '%s' uasset=%llu uexp=%llu off=%lld->%lld sz=%lld",
                ascii.c_str(), (unsigned long long)uasset_sz,
                (unsigned long long)ld<uint64_t>(h_uexp + 0x28),
                (long long)g_bulk_ctx.req_off,
                (long long)(g_bulk_ctx.req_off - int64_t(uasset_sz)),
                (long long)g_bulk_ctx.req_sz);
        }
        c.x[0] = h_uexp;
        return;
    }

    static std::atomic<int> fail_logged{0};
    if (fail_logged.fetch_add(1) < 10) {
        std::string ascii;
        for (size_t i = 0; i + 1 < u16.size(); ++i) ascii.push_back(u16[i] < 128 ? char(u16[i]) : '?');
        log("dnfduel: uexp redirect miss '%s' uasset=%llu off=%lld sz=%lld",
            ascii.c_str(), (unsigned long long)uasset_sz,
            (long long)g_bulk_ctx.req_off, (long long)g_bulk_ctx.req_sz);
    }
    c.x[0] = h;
}

void hle_bulk_req(CPU& c) {
    const uint64_t bulk = c.x[0];
    const int64_t off = int64_t(c.x[1]);
    const int64_t sz = int64_t(c.x[2]);
    const BulkStreamCtx prev = g_bulk_ctx;
    if (bulk) {
        const uint64_t base_off = ld<uint64_t>(bulk + 0x18);
        const uint32_t flags = ld<uint32_t>(bulk + 0x20);
        g_bulk_ctx = {true, false, flags, int64_t(base_off) + off, sz, 0, 0};
        static std::atomic<int> bulk_logged{0};
        const int limit = 20;
        if (bulk_logged.load() < limit && bulk_logged.fetch_add(1) < limit) {
            log("dnfduel: bulk_req bulk=%llx key=%llx base=%llu flags=%x off=%lld sz=%lld lr=%s",
                (unsigned long long)bulk, (unsigned long long)ld<uint64_t>(bulk),
                (unsigned long long)base_off, flags, (long long)off, (long long)sz,
                describe(c.x[30]).c_str());
        }
    }
    if (g_real_bulk_req) call(c, g_real_bulk_req);
    g_bulk_ctx = prev;
}

void hle_pak_read_req(CPU& c) {
    const uint64_t handle = c.x[0];
    int64_t offset = int64_t(c.x[1]);
    const int64_t size = int64_t(c.x[2]);
    if (handle) {
        if (g_bulk_ctx.active && handle == g_bulk_ctx.uexp_handle && g_bulk_ctx.uasset_size > 0) {
            const int64_t adj = offset - g_bulk_ctx.uasset_size;
            if (adj >= 0) {
                c.x[1] = uint64_t(adj);
                offset = adj;
            }
            g_bulk_ctx.uexp_handle = 0;
        }
        const uint64_t f10 = ld<uint64_t>(handle + 0x10);
        const uint64_t f18 = ld<uint64_t>(handle + 0x18);
        const uint64_t f20 = ld<uint64_t>(handle + 0x20);
        const uint64_t file_size = ld<uint64_t>(handle + 0x28);
        const int32_t comp_num = ld<int32_t>(handle + 0x68);
        const uint32_t block_size = ld<uint32_t>(handle + 0x70);
        const uint64_t blocks_ptr = ld<uint64_t>(handle + 0xd0);
        const int32_t blocks_num = ld<int32_t>(handle + 0xd8);
        const int32_t m1 = ld<int32_t>(handle + 0x144);
        const int32_t m2 = ld<int32_t>(handle + 0x148);
        const uint32_t none_idx = g_main_base ? ld<uint32_t>(g_main_base + g_name_none_off) : 0u;
        const bool is_none = (m2 == 0) && (m1 == int32_t(none_idx) || m1 == 0);
        const bool is_compressed = !is_none;
        int64_t max_bytes = 0;
        if (is_compressed && blocks_num > 0 && block_size > 0)
            max_bytes = int64_t(blocks_num) * int64_t(block_size);
        else if (!is_compressed && file_size > 0)
            max_bytes = int64_t(file_size);
        if (max_bytes > 0) {
            const int64_t eff_size = (size == 0x7fffffffffffffffLL) ? (int64_t(file_size) - offset) : size;
            if (offset < 0 || eff_size < 0 || offset + eff_size > max_bytes) {
                auto read_fstring = [&](uint64_t addr) -> std::string {
                    if (addr < 0x4000000000ull || addr >= 0x8000000000ull || (addr & 7)) return {};
                    uint64_t data = ld<uint64_t>(addr);
                    int32_t num = ld<int32_t>(addr + 8);
                    int32_t cap = ld<int32_t>(addr + 12);
                    if (num <= 1 || num > 260 || cap < num || cap > 4096) return {};
                    std::string s = read_utf16(data, num - 1);
                    return (s.size() >= 3) ? s : std::string{};
                };
                // FPakFile::PakFilename sits at pak + 0x18 (FString); also scan handle for any asset path FString.
                std::string pak_name = read_fstring(f10 + 0x18);
                if (pak_name.empty()) pak_name = read_fstring(f10 + 0x10);
                if (pak_name.empty()) pak_name = "?";
                std::string asset_name;
                for (uint64_t o = 0x10; o <= 0x130 && asset_name.empty(); o += 8) {
                    std::string s = read_fstring(handle + o);
                    if (s.find('/') != std::string::npos || s.find('.') != std::string::npos) asset_name = s;
                }
                const uint64_t b0s = blocks_ptr ? ld<uint64_t>(blocks_ptr) : 0;
                const uint64_t b0e = blocks_ptr ? ld<uint64_t>(blocks_ptr + 8) : 0;
                static std::atomic<int> logged{0};
                if (logged.fetch_add(1) < 25) {
                    log("dnfduel: pak ReadRequest OOB pak='%s' asset='%s' none=%x off=%lld size=%lld file=%llu base=%llx:%llx blk=%u comp=%d blocks=%d b0=%llx..%llx m=%x:%x lr=%s",
                        pak_name.c_str(), asset_name.c_str(), none_idx, (long long)offset, (long long)size,
                        (unsigned long long)file_size, (unsigned long long)f18, (unsigned long long)f20,
                        block_size, comp_num, blocks_num, (unsigned long long)b0s, (unsigned long long)b0e,
                        m1, m2, describe(c.x[30]).c_str());
                }
                if (offset < 0 || offset >= max_bytes || eff_size <= 0) {
                    c.x[1] = 0;
                    c.x[2] = 0;
                } else {
                    c.x[2] = uint64_t(max_bytes - offset);
                }
            }
        }
    }
    if (g_real_pak_read_req) call(c, g_real_pak_read_req);
}

void hle_query_mem(CPU& c) {
    uint64_t out = c.x[0];
    if (g_real_query_mem) call(c, g_real_query_mem);
    auto* p = reinterpret_cast<const uint64_t*>(out);
    log("dnfduel QueryMemoryInfo: avail=%llx used=%llx free=%llx heap=%llx",
        (unsigned long long)p[0], (unsigned long long)p[1],
        (unsigned long long)(p[0] > p[1] ? p[0] - p[1] : 0), (unsigned long long)p[2]);
}

void hle_alloc_region(CPU& c) {
    uint64_t out = c.x[0], size = c.x[1];
    void* p = mmap(nullptr, size_t(size), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        log("dnfduel AllocateAddressRegion(size=%llx) FAILED errno=%d", (unsigned long long)size, errno);
        c.x[0] = 0xD001;
        return;
    }
    if (out) *reinterpret_cast<uint64_t*>(out) = reinterpret_cast<uint64_t>(p);
    log("dnfduel AllocateAddressRegion(size=%llx) -> 0 addr=%p", (unsigned long long)size, p);
    c.x[0] = 0;
}

void hle_set_heap(CPU& c) {
    uint64_t size = c.x[0];
    uint32_t rc = set_heap_size(size);
    log("dnfduel SetMemoryHeapSize(size=%llx) -> rc=%x", (unsigned long long)size, rc);
    c.x[0] = rc;
}

void hle_alloc_block(CPU& c) {
    uint64_t out = c.x[0], size = c.x[1];
    void* p = mmap(nullptr, size_t(size), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        log("dnfduel AllocateMemoryBlock(size=%llx) FAILED errno=%d", (unsigned long long)size, errno);
        c.x[0] = 0xD001;
        return;
    }
    if (out) *reinterpret_cast<uint64_t*>(out) = reinterpret_cast<uint64_t>(p);
    log("dnfduel AllocateMemoryBlock(size=%llx) -> 0 addr=%p", (unsigned long long)size, p);
    c.x[0] = 0;
}

void hle_alloc_pages(CPU& c) {
    uint64_t addr = c.x[0], size = c.x[1];
    int rc = mprotect(reinterpret_cast<void*>(addr), size_t(size), PROT_READ | PROT_WRITE);
    c.x[0] = rc == 0 ? 0 : 0xD001;
}

void hle_free_pages(CPU& c) {
    uint64_t addr = c.x[0], size = c.x[1];
    madvise(reinterpret_cast<void*>(addr), size_t(size), MADV_DONTNEED);
    mprotect(reinterpret_cast<void*>(addr), size_t(size), PROT_NONE);
    c.x[0] = 0;
}

void hle_vabort(CPU& c) {
    const char* expr = reinterpret_cast<const char*>(c.x[0]);
    const char* func = reinterpret_cast<const char*>(c.x[1]);
    const char* file = reinterpret_cast<const char*>(c.x[2]);
    int line = int(c.x[3]);
    const char* fmt = reinterpret_cast<const char*>(c.x[6]);
    log("dnfduel AbortImpl: expr='%s' func='%s' file='%s:%d' fmt='%s'",
        expr ? expr : "", func ? func : "", file ? file : "", line, fmt ? fmt : "");
    if (g_real_vabort) call(c, g_real_vabort);
}

bool is_tagged_file(uint64_t p) { return (p & kFileTagMask) == kFileTagBase; }
bool is_tagged_dir(uint64_t p) { return (p & kFileTagMask) == kDirTagBase; }

FILE* get_file(uint64_t p) {
    std::lock_guard lk(g_posix_lock);
    auto it = g_files.find(p);
    return it == g_files.end() ? nullptr : it->second;
}

int get_fd(int fd) {
    std::lock_guard lk(g_posix_lock);
    auto it = g_fds.find(fd);
    return it == g_fds.end() ? -1 : it->second;
}

std::string resolve_if_mounted(const char* s) {
    if (!s) return {};
    if (const char* colon = std::strchr(s, ':')) {
        if (colon != s) {
            fs::path p = resolve_guest_path(s);
            if (!p.empty()) return p.string();
        }
    }
    return {};
}

void hle_fopen(CPU& c) {
    const char* path = reinterpret_cast<const char*>(c.x[0]);
    const char* mode = reinterpret_cast<const char*>(c.x[1]);
    std::string host = resolve_if_mounted(path);
    if (!host.empty()) {
        FILE* f = std::fopen(host.c_str(), mode ? mode : "rb");
        log("dnfduel: fopen(%s) -> host '%s' = %p", path ? path : "", host.c_str(), f);
        if (!f) {
            c.x[0] = 0;
            return;
        }
        std::lock_guard lk(g_posix_lock);
        uint64_t tag = kFileTagBase + g_next_file++;
        g_files[tag] = f;
        c.x[0] = tag;
        return;
    }
    if (g_real_fopen) call(c, g_real_fopen);
    else c.x[0] = 0;
}

void hle_fclose(CPU& c) {
    if (is_tagged_file(c.x[0])) {
        FILE* f = nullptr;
        {
            std::lock_guard lk(g_posix_lock);
            auto it = g_files.find(c.x[0]);
            if (it != g_files.end()) {
                f = it->second;
                g_files.erase(it);
            }
        }
        c.x[0] = f ? uint64_t(std::fclose(f)) : uint64_t(-1);
        return;
    }
    if (g_real_fclose) call(c, g_real_fclose);
    else c.x[0] = 0;
}

void hle_fread(CPU& c) {
    if (is_tagged_file(c.x[3])) {
        FILE* f = get_file(c.x[3]);
        c.x[0] = f ? std::fread(reinterpret_cast<void*>(c.x[0]), size_t(c.x[1]), size_t(c.x[2]), f) : 0;
        return;
    }
    if (g_real_fread) call(c, g_real_fread);
    else c.x[0] = 0;
}

void hle_fwrite(CPU& c) {
    if (is_tagged_file(c.x[3])) {
        FILE* f = get_file(c.x[3]);
        c.x[0] = f ? std::fwrite(reinterpret_cast<const void*>(c.x[0]), size_t(c.x[1]), size_t(c.x[2]), f) : 0;
        return;
    }
    if (g_real_fwrite) call(c, g_real_fwrite);
    else c.x[0] = 0;
}

void hle_fseek(CPU& c) {
    if (is_tagged_file(c.x[0])) {
        FILE* f = get_file(c.x[0]);
        c.x[0] = f ? uint64_t(fseeko(f, off_t(int64_t(c.x[1])), int(c.x[2]))) : uint64_t(-1);
        return;
    }
    if (g_real_fseek) call(c, g_real_fseek);
    else c.x[0] = uint64_t(-1);
}

void hle_ftell(CPU& c) {
    if (is_tagged_file(c.x[0])) {
        FILE* f = get_file(c.x[0]);
        c.x[0] = f ? uint64_t(ftello(f)) : uint64_t(-1);
        return;
    }
    if (g_real_ftell) call(c, g_real_ftell);
    else c.x[0] = uint64_t(-1);
}

void hle_fflush(CPU& c) {
    if (c.x[0] && is_tagged_file(c.x[0])) {
        FILE* f = get_file(c.x[0]);
        c.x[0] = f ? uint64_t(std::fflush(f)) : 0;
        return;
    }
    if (g_real_fflush) call(c, g_real_fflush);
    else c.x[0] = 0;
}

void hle_fgets(CPU& c) {
    if (is_tagged_file(c.x[2])) {
        FILE* f = get_file(c.x[2]);
        char* r = f ? std::fgets(reinterpret_cast<char*>(c.x[0]), int(c.x[1]), f) : nullptr;
        c.x[0] = reinterpret_cast<uint64_t>(r);
        return;
    }
    if (g_real_fgets) call(c, g_real_fgets);
    else c.x[0] = 0;
}

void hle_open(CPU& c) {
    const char* path = reinterpret_cast<const char*>(c.x[0]);
    std::string host = resolve_if_mounted(path);
    if (!host.empty()) {
        int flags = int(c.x[1]);
        mode_t mode = mode_t(c.x[2]);
        int hfd = ::open(host.c_str(), flags, mode ? mode : 0644);
        log("dnfduel: open(%s) -> host '%s' = %d", path ? path : "", host.c_str(), hfd);
        if (hfd < 0) {
            c.x[0] = uint64_t(-1);
            return;
        }
        std::lock_guard lk(g_posix_lock);
        int gfd = g_next_fd++;
        g_fds[gfd] = hfd;
        c.x[0] = uint64_t(gfd);
        return;
    }
    if (g_real_open) call(c, g_real_open);
    else c.x[0] = uint64_t(-1);
}

void hle_close(CPU& c) {
    int gfd = int(c.x[0]);
    if (gfd >= kFdBase) {
        int hfd = -1;
        {
            std::lock_guard lk(g_posix_lock);
            auto it = g_fds.find(gfd);
            if (it != g_fds.end()) {
                hfd = it->second;
                g_fds.erase(it);
            }
        }
        c.x[0] = hfd >= 0 ? uint64_t(::close(hfd)) : uint64_t(-1);
        return;
    }
    if (g_real_close) call(c, g_real_close);
    else c.x[0] = uint64_t(-1);
}

void hle_read(CPU& c) {
    int gfd = int(c.x[0]);
    if (gfd >= kFdBase) {
        int hfd = get_fd(gfd);
        c.x[0] = hfd >= 0 ? uint64_t(::read(hfd, reinterpret_cast<void*>(c.x[1]), size_t(c.x[2]))) : uint64_t(-1);
        return;
    }
    if (g_real_read) call(c, g_real_read);
    else c.x[0] = uint64_t(-1);
}

void hle_write(CPU& c) {
    int gfd = int(c.x[0]);
    if (gfd >= kFdBase) {
        int hfd = get_fd(gfd);
        c.x[0] = hfd >= 0 ? uint64_t(::write(hfd, reinterpret_cast<const void*>(c.x[1]), size_t(c.x[2]))) : uint64_t(-1);
        return;
    }
    if (g_real_write) call(c, g_real_write);
    else c.x[0] = uint64_t(-1);
}

void hle_lseek(CPU& c) {
    int gfd = int(c.x[0]);
    if (gfd >= kFdBase) {
        int hfd = get_fd(gfd);
        c.x[0] = hfd >= 0 ? uint64_t(::lseek(hfd, off_t(int64_t(c.x[1])), int(c.x[2]))) : uint64_t(-1);
        return;
    }
    if (g_real_lseek) call(c, g_real_lseek);
    else c.x[0] = uint64_t(-1);
}

void fill_guest_stat(uint64_t dst, const struct stat& st_host) {
    std::memset(reinterpret_cast<void*>(dst), 0, 128);
    st<uint32_t>(dst + 0x10, st_host.st_mode);
    st<int64_t>(dst + 0x30, st_host.st_size);
}

void hle_stat(CPU& c) {
    const char* path = reinterpret_cast<const char*>(c.x[0]);
    std::string host = resolve_if_mounted(path);
    if (!host.empty()) {
        struct stat s{};
        if (::stat(host.c_str(), &s) != 0) {
            c.x[0] = uint64_t(-1);
            return;
        }
        if (c.x[1]) fill_guest_stat(c.x[1], s);
        c.x[0] = 0;
        return;
    }
    if (g_real_stat) call(c, g_real_stat);
    else c.x[0] = uint64_t(-1);
}

void hle_fstat(CPU& c) {
    int gfd = int(c.x[0]);
    if (gfd >= kFdBase) {
        int hfd = get_fd(gfd);
        struct stat s{};
        if (hfd < 0 || ::fstat(hfd, &s) != 0) {
            c.x[0] = uint64_t(-1);
            return;
        }
        if (c.x[1]) fill_guest_stat(c.x[1], s);
        c.x[0] = 0;
        return;
    }
    if (g_real_fstat) call(c, g_real_fstat);
    else c.x[0] = uint64_t(-1);
}

void hle_mkdir(CPU& c) {
    std::string host = resolve_if_mounted(reinterpret_cast<const char*>(c.x[0]));
    if (!host.empty()) {
        std::error_code ec;
        fs::create_directories(host, ec);
        c.x[0] = ec ? uint64_t(-1) : 0;
        return;
    }
    if (g_real_mkdir) call(c, g_real_mkdir);
    else c.x[0] = uint64_t(-1);
}

void hle_rmdir(CPU& c) {
    std::string host = resolve_if_mounted(reinterpret_cast<const char*>(c.x[0]));
    if (!host.empty()) {
        c.x[0] = uint64_t(::rmdir(host.c_str()));
        return;
    }
    if (g_real_rmdir) call(c, g_real_rmdir);
    else c.x[0] = uint64_t(-1);
}

void hle_unlink(CPU& c) {
    std::string host = resolve_if_mounted(reinterpret_cast<const char*>(c.x[0]));
    if (!host.empty()) {
        c.x[0] = uint64_t(::unlink(host.c_str()));
        return;
    }
    if (g_real_unlink) call(c, g_real_unlink);
    else c.x[0] = uint64_t(-1);
}

void hle_rename(CPU& c) {
    std::string a = resolve_if_mounted(reinterpret_cast<const char*>(c.x[0]));
    std::string b = resolve_if_mounted(reinterpret_cast<const char*>(c.x[1]));
    if (!a.empty() && !b.empty()) {
        c.x[0] = uint64_t(std::rename(a.c_str(), b.c_str()));
        return;
    }
    if (g_real_rename) call(c, g_real_rename);
    else c.x[0] = uint64_t(-1);
}

void hle_opendir(CPU& c) {
    std::string host = resolve_if_mounted(reinterpret_cast<const char*>(c.x[0]));
    if (!host.empty()) {
        DIR* d = ::opendir(host.c_str());
        if (!d) {
            c.x[0] = 0;
            return;
        }
        std::lock_guard lk(g_posix_lock);
        uint64_t tag = kDirTagBase + g_next_dir++;
        g_dirs[tag] = {d, kernel_alloc(0x1000)};
        c.x[0] = tag;
        return;
    }
    if (g_real_opendir) call(c, g_real_opendir);
    else c.x[0] = 0;
}

void hle_readdir(CPU& c) {
    if (is_tagged_dir(c.x[0])) {
        DirWrap dw;
        {
            std::lock_guard lk(g_posix_lock);
            auto it = g_dirs.find(c.x[0]);
            if (it != g_dirs.end()) dw = it->second;
        }
        struct dirent* e = dw.d ? ::readdir(dw.d) : nullptr;
        if (!e || !dw.dirent_guest) {
            c.x[0] = 0;
            return;
        }
        std::memset(reinterpret_cast<void*>(dw.dirent_guest), 0, 280);
        st<uint64_t>(dw.dirent_guest + 0x00, e->d_ino);
        st<int64_t>(dw.dirent_guest + 0x08, e->d_off);
        st<uint16_t>(dw.dirent_guest + 0x10, 280);
        st<uint8_t>(dw.dirent_guest + 0x12, e->d_type);
        std::strncpy(reinterpret_cast<char*>(dw.dirent_guest + 0x13), e->d_name, 255);
        c.x[0] = dw.dirent_guest;
        return;
    }
    if (g_real_readdir) call(c, g_real_readdir);
    else c.x[0] = 0;
}

void hle_closedir(CPU& c) {
    if (is_tagged_dir(c.x[0])) {
        DIR* d = nullptr;
        {
            std::lock_guard lk(g_posix_lock);
            auto it = g_dirs.find(c.x[0]);
            if (it != g_dirs.end()) {
                d = it->second.d;
                g_dirs.erase(it);
            }
        }
        c.x[0] = d ? uint64_t(::closedir(d)) : uint64_t(-1);
        return;
    }
    if (g_real_closedir) call(c, g_real_closedir);
    else c.x[0] = uint64_t(-1);
}

}  // namespace

NX_HLE("nnProfilerInitialize", zero_stub);
NX_HLE("nnProfilerRecordHeartbeat", zero_stub);
NX_HLE("_ZTH15gDeferredAction", noop_stub);
NX_HLE("_ZTHN14ThreadJobIndex15gActiveJobIndexE", noop_stub);
NX_HLE("_ZTHN9profiling8Profiler19s_PerThreadProfilerE", noop_stub);

NX_HLE("_ZN2nn2os21AllocateAddressRegionEPmm", hle_alloc_region);
NX_HLE("_ZN2nn2os17SetMemoryHeapSizeEm", hle_set_heap);
NX_HLE("_ZN2nn2os19AllocateMemoryBlockEPmm", hle_alloc_block);
NX_HLE("_ZN2nn2os19AllocateMemoryPagesEmm", hle_alloc_pages);
NX_HLE("_ZN2nn2os15FreeMemoryPagesEmm", hle_free_pages);

NX_HLE("fopen", hle_fopen);
NX_HLE("fclose", hle_fclose);
NX_HLE("fread", hle_fread);
NX_HLE("fwrite", hle_fwrite);
NX_HLE("fseek", hle_fseek);
NX_HLE("ftell", hle_ftell);
NX_HLE("fflush", hle_fflush);
NX_HLE("fgets", hle_fgets);
NX_HLE("open", hle_open);
NX_HLE("close", hle_close);
NX_HLE("read", hle_read);
NX_HLE("write", hle_write);
NX_HLE("lseek", hle_lseek);
NX_HLE("stat", hle_stat);
NX_HLE("fstat", hle_fstat);
NX_HLE("mkdir", hle_mkdir);
NX_HLE("rmdir", hle_rmdir);
NX_HLE("unlink", hle_unlink);
NX_HLE("rename", hle_rename);
NX_HLE("opendir", hle_opendir);
NX_HLE("readdir", hle_readdir);
NX_HLE("closedir", hle_closedir);

void game::renderer_start() {}
void game::first_frame() {}

void game::after_init() {
    const char* dyn_env = std::getenv("NX_GFX_DYN_RES");
    const char* time_feed_val = (dyn_env && (dyn_env[0] == '1' || dyn_env[0] == '2')) ? "1" : "0";
#if defined(_WIN32)
    if (!std::getenv("NX_GPU_TIME_FEED")) _putenv_s("NX_GPU_TIME_FEED", time_feed_val);
    if (!std::getenv("NX_TRACE_FS")) _putenv_s("NX_TRACE_FS", "1");
#else
    setenv("NX_GPU_TIME_FEED", time_feed_val, 0);
    setenv("NX_TRACE_FS", "1", 0);
#endif
    const char* perf_env = std::getenv("NX_UE4_PERF");
    const bool ue4_perf_off = (perf_env && perf_env[0] == '0');
    int target_screen_pct = 100;
    int target_dyn_res = 0;
    {
        auto load_virtual_ini = [](const char* host_name, const char* const* guest_paths, size_t count) -> bool {
            const std::string ini_path = plat::data_root() + "/" + host_name;
            FILE* f = plat::fopen_utf8(ini_path, "rb");
            if (!f) return false;
            std::string ini_data;
            char buf[4096];
            size_t n;
            while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) ini_data.append(buf, n);
            std::fclose(f);
            if (ini_data.empty()) return false;
            if (ini_data.find('[') == std::string::npos) {
                log("dnfduel: ignoring malformed custom %s (missing [Section] header)", host_name);
                return false;
            }
            for (size_t i = 0; i < count; ++i) add_virtual_file(guest_paths[i], ini_data);
            log("dnfduel: loaded custom %s override (%zu bytes)", host_name, ini_data.size());
            return true;
        };
        static const char* const kEnginePaths[] = {
            "red/saved/config/switch/engine.ini",
            "red/config/userengine.ini",
            "red/platforms/switch/config/switchengine.ini",
        };
        static const char* const kGusPaths[] = {
            "red/saved/config/switch/gameusersettings.ini",
            "red/config/usergameusersettings.ini",
            "red/platforms/switch/config/switchgameusersettings.ini",
        };
        static const char* const kDpPaths[] = {
            "red/saved/config/switch/deviceprofiles.ini",
            "red/config/userdeviceprofiles.ini",
        };
        static const char* const kScalabilityPaths[] = {
            "red/saved/config/switch/scalability.ini",
            "red/config/userscalability.ini",
            "red/platforms/switch/config/switchscalability.ini",
        };
        const bool has_engine = load_virtual_ini("Engine.ini", kEnginePaths, std::size(kEnginePaths));
        const bool has_gus = load_virtual_ini("GameUserSettings.ini", kGusPaths, std::size(kGusPaths));
        const bool has_dp = load_virtual_ini("DeviceProfiles.ini", kDpPaths, std::size(kDpPaths));
        load_virtual_ini("Scalability.ini", kScalabilityPaths, std::size(kScalabilityPaths));

        if (!ue4_perf_off) {
            const char* gfx_env = std::getenv("NX_GFX_PRESET");
            if (!gfx_env || !*gfx_env) gfx_env = std::getenv("GRAPHICS");
            const std::string preset = (gfx_env && *gfx_env) ? gfx_env : "low";

            int screen_pct = 100;
            int dyn_res = 0;
            int shadows = 0;
            int aa = 0;
            int textures = 2;
            int effects = 0;
            int postprocess = 0;
            int bloom = 0;
            int motion_blur = 0;
            int char_quality = 2;
            int env_quality = 1;

            if (preset == "medium") {
                shadows = 1; aa = 1; textures = 2; effects = 1; postprocess = 1;
                bloom = 1; motion_blur = 0; char_quality = 2; env_quality = 2;
            } else if (preset == "high") {
                shadows = 3; aa = 2; textures = 3; effects = 3; postprocess = 2;
                bloom = 3; motion_blur = 1; char_quality = 2; env_quality = 3;
            }

            auto env_int = [](const char* name, int cur, int lo, int hi) {
                const char* e = std::getenv(name);
                if (!e || !*e) return cur;
                int v = std::atoi(e);
                if (v < lo) v = lo;
                if (v > hi) v = hi;
                return v;
            };
            screen_pct = env_int("NX_GFX_SCREEN_PCT", screen_pct, 40, 150);  // 40/50%: weak-GPU (small Mali) scales
            dyn_res = env_int("NX_GFX_DYN_RES", dyn_res, 0, 2);
            target_screen_pct = screen_pct;
            target_dyn_res = dyn_res;
            shadows = env_int("NX_GFX_SHADOWS", shadows, 0, 3);
            aa = env_int("NX_GFX_AA", aa, 0, 2);
            textures = env_int("NX_GFX_TEXTURES", textures, 0, 3);
            effects = env_int("NX_GFX_EFFECTS", effects, 0, 3);
            postprocess = env_int("NX_GFX_POSTPROCESS", postprocess, 0, 2);
            bloom = env_int("NX_GFX_BLOOM", bloom, 0, 3);
            motion_blur = env_int("NX_GFX_MOTION_BLUR", motion_blur, 0, 1);
            char_quality = env_int("NX_GFX_CHAR_QUALITY", char_quality, 0, 2);
            env_quality = env_int("NX_GFX_ENV_QUALITY", env_quality, 0, 3);

            std::string body;
            char line[128];
            auto add_cvar = [&](const char* k, int v) {
                std::snprintf(line, sizeof line, "%s=%d\n", k, v);
                body += line;
            };
            auto add_cvar_s = [&](const char* k, const char* v) {
                std::snprintf(line, sizeof line, "%s=%s\n", k, v);
                body += line;
            };

            // Resolution & dynamic resolution
            add_cvar("r.ScreenPercentage", screen_pct);
            add_cvar("r.DynamicRes.OperationMode", dyn_res ? 2 : 0);
            add_cvar("r.DynamicRes.MinScreenPercentage", dyn_res ? (screen_pct < 65 ? screen_pct : 65) : screen_pct);
            add_cvar("r.DynamicRes.MaxScreenPercentage", screen_pct);
            add_cvar("r.SecondaryScreenPercentage.GameViewport", 100);

            // Shadows (0..3)
            static const int kShadowRes[] = {0, 512, 1024, 2048};
            add_cvar("r.ShadowQuality", shadows);
            add_cvar("r.Shadow.CSM.MaxCascades", shadows);
            if (shadows > 0) add_cvar("r.Shadow.MaxResolution", kShadowRes[shadows]);

            // Anti-Aliasing (0=Off, 1=FXAA, 2=TAA)
            static const int kPostAA[] = {0, 2, 4};
            static const int kSgAA[] = {0, 1, 3};
            add_cvar("r.PostProcessAAQuality", kPostAA[aa]);

            // Textures (0..3)
            const int tex_mip_bias = (textures == 0) ? 2 : (textures == 1 ? 1 : 0);
            add_cvar("r.Streaming.MipBias", tex_mip_bias);
            add_cvar("r.Streaming.PoolSize", textures >= 2 ? 1000 : (textures == 1 ? 512 : 256));
            add_cvar("r.Streaming.MaxEffectiveScreenSize", 0);
            add_cvar("r.Streaming.Boost", textures >= 2 ? 2 : 1);

            // Effects (0..3)
            static const int kParticleBias[] = {2, 1, 0, 0};
            static const char* kSpawnScale[] = {"0.5", "0.75", "1.0", "1.0"};
            static const int kTransDim[] = {16, 32, 48, 64};
            static const int kRefract[] = {0, 1, 2, 2};
            static const int kSepTrans[] = {0, 0, 1, 1};
            add_cvar("r.ParticleLODBias", kParticleBias[effects]);
            add_cvar_s("r.EmitterSpawnRateScale", kSpawnScale[effects]);
            add_cvar("r.TranslucencyLightingVolumeDim", kTransDim[effects]);
            add_cvar("r.RefractionQuality", kRefract[effects]);
            add_cvar("r.SeparateTranslucency", kSepTrans[effects]);

            // Post-Processing (0..2)
            static const int kAo[] = {0, 0, 2};
            static const int kSsr[] = {0, 0, 2};
            static const int kFog[] = {0, 1, 1};
            static const int kLens[] = {0, 0, 2};
            static const int kSgPp[] = {0, 1, 3};
            add_cvar("r.AmbientOcclusionLevels", kAo[postprocess]);
            add_cvar("r.SSR.Quality", kSsr[postprocess]);
            add_cvar("r.Fog", kFog[postprocess]);
            add_cvar("r.LensFlareQuality", kLens[postprocess]);

            // Bloom (0..3)
            static const int kBloomQ[] = {0, 1, 3, 5};
            add_cvar("r.BloomQuality", kBloomQ[bloom]);

            // Motion Blur & Depth of Field (0..1)
            add_cvar("r.MotionBlurQuality", motion_blur ? 2 : 0);
            add_cvar("r.DepthOfFieldQuality", motion_blur ? 2 : 0);

            // Character Quality (3D fighters: 0=Low, 1=Medium, 2=High/HD)
            static const int kSkelBias[] = {1, 0, 0};
            static const int kMatQual[] = {0, 2, 1};  // UE4 EMaterialQualityLevel: 0=Low, 2=Medium, 1=High
            static const int kSgShading[] = {0, 1, 3};
            add_cvar("r.SkeletalMeshLODBias", kSkelBias[char_quality]);
            add_cvar("r.MaterialQualityLevel", kMatQual[char_quality]);

            // Environment / Stage Detail (0=Very Low, 1=Low, 2=Medium, 3=High)
            static const int kDetail[] = {0, 0, 1, 2};
            static const char* kViewDist[] = {"0.4", "0.6", "0.8", "1.0"};
            static const char* kStaticLod[] = {"2.0", "1.5", "1.0", "1.0"};
            static const int kSgView[] = {0, 0, 1, 3};
            static const int kSgFoliage[] = {0, 0, 1, 2};
            add_cvar("r.DetailMode", kDetail[env_quality]);
            add_cvar_s("r.ViewDistanceScale", kViewDist[env_quality]);
            add_cvar_s("r.StaticMeshLODDistanceScale", kStaticLod[env_quality]);

            if (!has_engine) {
                std::string engine_ini = "[/Script/Engine.RendererSettings]\n";
                std::snprintf(line, sizeof line, "r.DefaultFeature.Bloom=%s\n", bloom ? "True" : "False");
                engine_ini += line;
                std::snprintf(line, sizeof line, "r.DefaultFeature.AmbientOcclusion=%s\n", postprocess >= 2 ? "True" : "False");
                engine_ini += line;
                std::snprintf(line, sizeof line, "r.DefaultFeature.MotionBlur=%s\n", motion_blur ? "True" : "False");
                engine_ini += line;
                std::snprintf(line, sizeof line, "r.DefaultFeature.AntiAliasing=%d\n\n", aa);
                engine_ini += line;
                engine_ini += "[SystemSettings]\n";
                engine_ini += body;
                engine_ini += "\n[ConsoleVariables]\n";
                engine_ini += body;
                for (const char* p : kEnginePaths) add_virtual_file(p, engine_ini);
            }
            if (!has_gus) {
                char gus_ini[512];
                std::snprintf(gus_ini, sizeof gus_ini,
                    "[ScalabilityGroups]\nsg.ResolutionQuality=%d.000000\nsg.ViewDistanceQuality=%d\n"
                    "sg.AntiAliasingQuality=%d\nsg.ShadowQuality=%d\nsg.PostProcessQuality=%d\n"
                    "sg.TextureQuality=%d\nsg.EffectsQuality=%d\nsg.FoliageQuality=%d\nsg.ShadingQuality=%d\n",
                    screen_pct, kSgView[env_quality], kSgAA[aa], shadows, kSgPp[postprocess],
                    textures, effects, kSgFoliage[env_quality], kSgShading[char_quality]);
                for (const char* p : kGusPaths) add_virtual_file(p, gus_ini);
            }
            if (!has_dp) {
                std::string dp_cvars;
                const char* start = body.c_str();
                while (*start) {
                    const char* nl = std::strchr(start, '\n');
                    size_t len = nl ? size_t(nl - start) : std::strlen(start);
                    if (len > 0) {
                        dp_cvars += "+CVars=";
                        dp_cvars.append(start, len);
                        dp_cvars.push_back('\n');
                    }
                    if (!nl) break;
                    start = nl + 1;
                }
                std::string dp_ini;
                for (const char* hdr : {"[Switch DeviceProfile]\n", "[Switch_Handheld DeviceProfile]\n",
                                        "[Switch_Console DeviceProfile]\n", "[SwitchHandheld DeviceProfile]\n",
                                        "[SwitchConsole DeviceProfile]\n", "[SwitchDocked DeviceProfile]\n",
                                        "[Switch_Docked DeviceProfile]\n"}) {
                    dp_ini += hdr;
                    dp_ini += dp_cvars;
                    dp_ini.push_back('\n');
                }
                for (const char* p : kDpPaths) add_virtual_file(p, dp_ini);
            }
            log("dnfduel: UE4 gfx preset=%s scale=%d%% dynres=%d char=%d env=%d shadow=%d aa=%d tex=%d fx=%d pp=%d bloom=%d blur=%d",
                preset.c_str(), screen_pct, dyn_res ? 2 : 0, char_quality, env_quality, shadows, aa, textures,
                effects, postprocess, bloom, motion_blur);
        }
    }
    auto hook_sdk = [&](const char* name, HleFn fn) -> uint64_t {
        uint64_t addr = find_symbol(name);
        if (!addr) return 0;
        uint64_t orig = hook_function(addr, fn);
        return orig ? orig : addr;
    };
    g_real_fopen = hook_sdk("fopen", hle_fopen);
    g_real_fclose = hook_sdk("fclose", hle_fclose);
    g_real_fread = hook_sdk("fread", hle_fread);
    g_real_fwrite = hook_sdk("fwrite", hle_fwrite);
    g_real_fseek = hook_sdk("fseek", hle_fseek);
    g_real_ftell = hook_sdk("ftell", hle_ftell);
    g_real_fflush = hook_sdk("fflush", hle_fflush);
    g_real_fgets = hook_sdk("fgets", hle_fgets);
    g_real_open = hook_sdk("open", hle_open);
    g_real_close = hook_sdk("close", hle_close);
    g_real_read = hook_sdk("read", hle_read);
    g_real_write = hook_sdk("write", hle_write);
    g_real_lseek = hook_sdk("lseek", hle_lseek);
    g_real_stat = hook_sdk("stat", hle_stat);
    g_real_fstat = hook_sdk("fstat", hle_fstat);
    g_real_mkdir = hook_sdk("mkdir", hle_mkdir);
    g_real_rmdir = hook_sdk("rmdir", hle_rmdir);
    g_real_unlink = hook_sdk("unlink", hle_unlink);
    g_real_rename = hook_sdk("rename", hle_rename);
    g_real_opendir = hook_sdk("opendir", hle_opendir);
    g_real_readdir = hook_sdk("readdir", hle_readdir);
    g_real_closedir = hook_sdk("closedir", hle_closedir);
    g_real_vabort = hook_sdk("_ZN2nn4diag6detail10VAbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_RSt9__va_list", hle_vabort);
    g_real_query_mem = hook_sdk("_ZN2nn2os15QueryMemoryInfoEPNS0_10MemoryInfoE", hle_query_mem);
    g_real_alloc_region = hook_sdk("_ZN2nn2os21AllocateAddressRegionEPmm", hle_alloc_region);
    g_real_set_heap = hook_sdk("_ZN2nn2os17SetMemoryHeapSizeEm", hle_set_heap);
    g_real_alloc_block = hook_sdk("_ZN2nn2os19AllocateMemoryBlockEPmm", hle_alloc_block);

    if (const LoadedModule* sdk = module_at(find_symbol("nninitInitializeSdkModule"))) {
        size_t hooked = 0;
        for (size_t k = 0; k < sdk->info->symbol_count; k++) {
            const Symbol& s = sdk->info->symbols[k];
            if (s.imported || !s.name || std::strncmp(s.name, "_ZN2nn2fs", 9) != 0) continue;
            if (HleFn fn = hle_lookup(s.name)) {
                if (hook_function(sdk->base + s.value, fn)) hooked++;
            }
        }
        log("dnfduel: hooked %zu sdk nn::fs functions", hooked);
    }

    if (const LoadedModule* main_mod = module_at(find_symbol("nnMain"))) {
        g_main_base = main_mod->base;
        auto install_tramp = [](uint64_t site, const uint32_t expected[4], void* cave, size_t cave_bytes) -> bool {
            if (std::memcmp(reinterpret_cast<const void*>(site), expected, 16) != 0) return false;
            mprotect(cave, 4096, PROT_READ | PROT_EXEC);
            __builtin___clear_cache(static_cast<char*>(cave), static_cast<char*>(cave) + cave_bytes);
            const uintptr_t pg = uintptr_t(site) & ~uintptr_t(4095);
            const size_t pg_len = ((uintptr_t(site) + 16) - pg + 4095) & ~size_t(4095);
            if (mprotect(reinterpret_cast<void*>(pg), pg_len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
                mprotect(reinterpret_cast<void*>(pg), pg_len, PROT_READ | PROT_WRITE);
            uint32_t tramp[4] = {0x58000050u, 0xd61f0200u, 0, 0};
            *reinterpret_cast<uint64_t*>(tramp + 2) = reinterpret_cast<uint64_t>(cave);
            std::memcpy(reinterpret_cast<void*>(site), tramp, sizeof(tramp));
            mprotect(reinterpret_cast<void*>(pg), pg_len, PROT_READ | PROT_EXEC);
            __builtin___clear_cache(reinterpret_cast<char*>(site), reinterpret_cast<char*>(site) + 16);
            return true;
        };

        struct BuildProfile {
            const char* version;
            const char* build_id;
            uint64_t null_guard1;
            uint64_t null_guard2;
            uint64_t g_black_texture;
            uint64_t pak_async_vtable;
            uint64_t name_none;
            uint64_t open_async_read;
            uint64_t bulk_req;
            uint64_t pak_read_req;
            uint64_t busy_spin;
            uint64_t res_site1;
            uint32_t res_site1_exp[4];
            uint64_t res_site2;
            uint32_t res_site2_exp[4];
            uint64_t screen_pct_cvar;
            uint64_t res_clamp;
            uint64_t media_open;
            uint64_t media_tick;
        };
        static const uint32_t kNullGuard1Exp[4] = {0xf9403d08u, 0xf9400908u, 0xf907e268u, 0xb9433a88u};
        static const uint32_t kNullGuard2Exp[4] = {0x292b2bb4u, 0x292c2fa9u, 0xf9418908u, 0xf9403d08u};
        static const BuildProfile kBuildProfiles[] = {
            {
                "v1.0.1", "7E3B875A3F823346",
                0xbbcbd0ull, 0xbe54ccull, 0x87c0fc0ull,
                0x6c68208ull, 0x805bb40ull,
                0xc3601cull, 0xf0fa48ull, 0xc6a8e8ull,
                0x19f92c8ull,
                0xcecfc0ull, {0xbd400560u, 0x1e22c000u, 0x90036fe8u, 0xf946d114u},
                0x1269c50ull, {0xbd400540u, 0x1e22c000u, 0xf00343e8u, 0xf946d114u},
                0x7ae8da0ull, 0x180eb00ull,
                0x1962878ull, 0x1700f08ull,
            },
            {
                "v1.8.1", "96C3649FD053BFC7",
                0xbec400ull, 0xc14cfcull, 0x87f8fe0ull,
                0x6c9f230ull, 0x80933c0ull,
                0xc6584cull, 0xf3e498ull, 0xc9a118ull,
                0x19d29a8ull,
                0xd20980ull, {0xbd400560u, 0x1e22c000u, 0x90037008u, 0xf9427914u},
                0x1260cf0ull, {0xbd400540u, 0x1e22c000u, 0x90034608u, 0xf9427914u},
                0x7b204f0ull, 0x17e5f90ull,
                0x19410d8ull, 0x16d57e8ull,
            },
        };

        const BuildProfile* prof = nullptr;
        for (const auto& p : kBuildProfiles) {
            if (std::memcmp(reinterpret_cast<const void*>(main_mod->base + p.null_guard1), kNullGuard1Exp, 16) == 0 &&
                std::memcmp(reinterpret_cast<const void*>(main_mod->base + p.null_guard2), kNullGuard2Exp, 16) == 0) {
                prof = &p;
                break;
            }
        }
        if (!prof) {
            log("dnfduel: skipping raw-offset hooks (unrecognized main build; supported: v1.0.1 7E3B875A3F823346, v1.8.1 96C3649FD053BFC7)");
            return;
        }
        g_pak_async_vtable = prof->pak_async_vtable;
        g_name_none_off = prof->name_none;
        log("dnfduel: matched build profile %s (%s)", prof->version, prof->build_id);

        // 1. Guard FViewInfo::SetupUniformBufferParameters ([GEngine+0x6e0]+0x78) against NULL,
        // falling back to GBlackTexture->TextureRHI (main+prof->g_black_texture -> +0x10).
        {
            const uint64_t site = main_mod->base + prof->null_guard1;
            void* cave = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (cave != MAP_FAILED) {
                auto* w = static_cast<uint32_t*>(cave);
                w[0] = 0xf9403d08u;  // ldr x8, [x8, #0x78]
                w[1] = 0xb5000088u;  // cbnz x8, +0x10 (w[5])
                w[2] = 0x58000148u;  // ldr x8, +0x28 (w[12]: &GBlackTexture)
                w[3] = 0xf9400108u;  // ldr x8, [x8]
                w[4] = 0xb4000048u;  // cbz x8, +0x08 (w[6])
                w[5] = 0xf9400908u;  // ldr x8, [x8, #0x10]
                w[6] = 0xf907e268u;  // str x8, [x19, #0xfc0]
                w[7] = 0xb9433a88u;  // ldr w8, [x20, #0x338]
                w[8] = 0x58000050u;  // ldr x16, +0x08 (w[10]: resume)
                w[9] = 0xd61f0200u;  // br x16
                *reinterpret_cast<uint64_t*>(w + 10) = site + 16;
                *reinterpret_cast<uint64_t*>(w + 12) = main_mod->base + prof->g_black_texture;
                if (install_tramp(site, kNullGuard1Exp, cave, 64)) {
                    log("dnfduel: patched null guard at main+%llx -> %p", (unsigned long long)prof->null_guard1, cave);
                } else {
                    munmap(cave, 4096);
                    log("dnfduel: main+%llx signature mismatch", (unsigned long long)prof->null_guard1);
                }
            }
        }

        // 2. Guard Tonemap ([GEngine+0x310]+0x78) against NULL, falling back to GBlackTexture.
        {
            const uint64_t site = main_mod->base + prof->null_guard2;
            void* cave = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (cave != MAP_FAILED) {
                auto* w = static_cast<uint32_t*>(cave);
                w[0] = 0x292b2bb4u;  // stp w20, w9, [x21, #0x158]
                w[1] = 0x292c2fa9u;  // stp w9, w10, [x21, #0x160]
                w[2] = 0xf9418908u;  // ldr x8, [x8, #0x310]
                w[3] = 0xb4000068u;  // cbz x8, +0x0c (w[6])
                w[4] = 0xf9403d08u;  // ldr x8, [x8, #0x78]
                w[5] = 0xb5000068u;  // cbnz x8, +0x0c (w[8])
                w[6] = 0x580000c8u;  // ldr x8, +0x18 (w[12]: &GBlackTexture)
                w[7] = 0xf9400108u;  // ldr x8, [x8]
                w[8] = 0x58000050u;  // ldr x16, +0x08 (w[10]: resume at site + 16)
                w[9] = 0xd61f0200u;  // br x16
                *reinterpret_cast<uint64_t*>(w + 10) = site + 16;
                *reinterpret_cast<uint64_t*>(w + 12) = main_mod->base + prof->g_black_texture;
                if (install_tramp(site, kNullGuard2Exp, cave, 64)) {
                    log("dnfduel: patched null guard at main+%llx -> %p", (unsigned long long)prof->null_guard2, cave);
                } else {
                    munmap(cave, 4096);
                    log("dnfduel: main+%llx signature mismatch", (unsigned long long)prof->null_guard2);
                }
            }
        }

        // 3. Redirect .uasset BulkData streaming requests that cross into .uexp & guard OOB ReadRequests.
        g_real_open_async_read = hook_function(main_mod->base + prof->open_async_read, hle_open_async_read);
        g_real_bulk_req = hook_function(main_mod->base + prof->bulk_req, hle_bulk_req);
        g_real_pak_read_req = hook_function(main_mod->base + prof->pak_read_req, hle_pak_read_req);
        log("dnfduel: hooked main+%llx -> %llx, main+%llx -> %llx, main+%llx -> %llx",
            (unsigned long long)prof->open_async_read, (unsigned long long)g_real_open_async_read,
            (unsigned long long)prof->bulk_req, (unsigned long long)g_real_bulk_req,
            (unsigned long long)prof->pak_read_req, (unsigned long long)g_real_pak_read_req);

        // 3b. Mitigate UE4 background worker busy-spin at prof->busy_spin (32% total CPU on idle poll).
        // Keep fast-path queue checks in registers and only nanosleep(500 us) when all queues & exit flag are idle.
        if (!(std::getenv("NX_NO_SPIN_FIX") && std::getenv("NX_NO_SPIN_FIX")[0] == '1')) {
            const uint64_t site = main_mod->base + prof->busy_spin;
            const uint32_t expected[4] = {0xf9406668u, 0xb50000e8u, 0xf9407268u, 0xb5000428u};
            void* cave = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (cave != MAP_FAILED) {
                auto* w = static_cast<uint32_t*>(cave);
                w[0] = 0xf9406668u; w[1] = 0xb50004e8u; w[2] = 0xf9407268u; w[3] = 0xb5000528u;
                w[4] = 0xb9400a68u; w[5] = 0x7100091fu; w[6] = 0x54000540u; w[7] = 0xd10483ffu;
                w[8] = 0xa90007e0u; w[9] = 0xa9010fe2u; w[10] = 0xa90217e4u; w[11] = 0xa9031fe6u;
                w[12] = 0xa90427e8u; w[13] = 0xa9052feau; w[14] = 0xa90637ecu; w[15] = 0xa9073feeu;
                w[16] = 0xa90847f0u; w[17] = 0xa9097bfdu; w[18] = 0xad0507e0u; w[19] = 0xad060fe2u;
                w[20] = 0xad0717e4u; w[21] = 0xad081fe6u; w[22] = 0x580003d0u; w[23] = 0xd63f0200u;
                w[24] = 0xad4507e0u; w[25] = 0xad460fe2u; w[26] = 0xad4717e4u; w[27] = 0xad481fe6u;
                w[28] = 0xa94007e0u; w[29] = 0xa9410fe2u; w[30] = 0xa94217e4u; w[31] = 0xa9431fe6u;
                w[32] = 0xa94427e8u; w[33] = 0xa9452feau; w[34] = 0xa94637ecu; w[35] = 0xa9473feeu;
                w[36] = 0xa94847f0u; w[37] = 0xa9497bfdu; w[38] = 0x910483ffu; w[39] = 0x17ffffd9u;
                w[40] = 0x58000050u; w[41] = 0xd61f0200u;
                *reinterpret_cast<uint64_t*>(w + 42) = site + 0x20;
                w[44] = 0x58000050u; w[45] = 0xd61f0200u;
                *reinterpret_cast<uint64_t*>(w + 46) = site + 0x90;
                w[48] = 0x58000050u; w[49] = 0xd61f0200u;
                *reinterpret_cast<uint64_t*>(w + 50) = site + 0x170;
                *reinterpret_cast<uint64_t*>(w + 52) = reinterpret_cast<uint64_t>(&dnf_spin_sleep_us);
                if (install_tramp(site, expected, cave, 256)) {
                    log("dnfduel: patched busy-spin wait at main+%llx -> %p", (unsigned long long)prof->busy_spin, cave);
                } else {
                    munmap(cave, 4096);
                    log("dnfduel: main+%llx signature mismatch", (unsigned long long)prof->busy_spin);
                }
            }
        }

        // 3c. Override ArcSys UREDScreenPercentageManager dynamic scene downscaling (480x270 in 720p battle,
        // 1152x648 in 1080p battle) when Dynamic Resolution is Off so Render Scale locks at target_screen_pct%.
        if (!ue4_perf_off && target_dyn_res == 0 && !(std::getenv("NX_NO_RES_FIX") && std::getenv("NX_NO_RES_FIX")[0] == '1')) {
            const float pct_f = float(target_screen_pct);
            uint32_t pct_bits = 0;
            std::memcpy(&pct_bits, &pct_f, 4);
            const uint16_t hi16 = uint16_t(pct_bits >> 16);
            const uint32_t movz_w8 = 0x52a00008u | (uint32_t(hi16) << 5);  // movz w8, #hi16, lsl #16

            struct ResPatchSite {
                uint64_t off;
                const uint32_t* expected;
            };
            const ResPatchSite kResSites[] = {
                {prof->res_site1, prof->res_site1_exp},
                {prof->res_site2, prof->res_site2_exp},
            };
            for (const auto& rs : kResSites) {
                const uint64_t site = main_mod->base + rs.off;
                void* cave = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (cave != MAP_FAILED) {
                    auto* w = static_cast<uint32_t*>(cave);
                    w[0] = movz_w8;      // movz w8, #hi16, lsl #16
                    w[1] = 0x1e270100u;  // fmov s0, w8
                    w[2] = 0x1e22c000u;  // fcvt d0, s0
                    w[3] = 0x580000a8u;  // ldr x8, +0x14 (w[8]: CVar ScreenPercentage ptr)
                    w[4] = 0xf9400114u;  // ldr x20, [x8]
                    w[5] = 0x580000b0u;  // ldr x16, +0x14 (w[10]: site + 16)
                    w[6] = 0xd61f0200u;  // br x16
                    w[7] = 0xd503201fu;  // nop
                    *reinterpret_cast<uint64_t*>(w + 8) = main_mod->base + prof->screen_pct_cvar;
                    *reinterpret_cast<uint64_t*>(w + 10) = site + 16;
                    if (install_tramp(site, rs.expected, cave, 64)) {
                        log("dnfduel: patched ScreenPercentage %d%% at main+%llx -> %p",
                            target_screen_pct, (unsigned long long)rs.off, cave);
                    } else {
                        munmap(cave, 4096);
                        log("dnfduel: main+%llx signature mismatch", (unsigned long long)rs.off);
                    }
                }
            }

            const uint64_t site3 = main_mod->base + prof->res_clamp;
            const uint32_t exp3[4] = {0x52a85908u, 0x1e270101u, 0x1e249002u, 0x1e222000u};
            if (std::memcmp(reinterpret_cast<const void*>(site3), exp3, sizeof(exp3)) == 0) {
                const uintptr_t pg = site3 & ~4095ull;
                const size_t pg_len = ((site3 & 4095ull) > 4080ull) ? 8192 : 4096;
                mprotect(reinterpret_cast<void*>(pg), pg_len, PROT_READ | PROT_WRITE | PROT_EXEC);
                auto* w3 = reinterpret_cast<uint32_t*>(site3);
                w3[0] = movz_w8;      // movz w8, #hi16, lsl #16 (loads s1 = pct)
                w3[2] = 0x1e204022u;  // fmov s2, s1 (forces clamp output = pct)
                mprotect(reinterpret_cast<void*>(pg), pg_len, PROT_READ | PROT_EXEC);
                __builtin___clear_cache(reinterpret_cast<char*>(site3), reinterpret_cast<char*>(site3) + 16);
                log("dnfduel: patched SetScreenPercentage clamp %d%% at main+%llx",
                    target_screen_pct, (unsigned long long)prof->res_clamp);
            } else {
                log("dnfduel: main+%llx signature mismatch", (unsigned long long)prof->res_clamp);
            }
        }

        // 4. Unblock FSwitchMediaPlayer::Open (prof->media_open) when movies cannot open: signal MediaOpened ->
        // PlaybackEndReached on TickFetch (prof->media_tick) so UE4 transitions past pre-rendered intro movies.
        static uint64_t real_media_open = 0, real_media_tick = 0;
        static uint64_t g_stub_player = 0;
        static int g_play_ticks = 0;
        static auto emit_media_event = +[](CPU& c, uint64_t sink, uint32_t ev) {
            if (!sink) return;
            uint64_t vt = ld<uint64_t>(sink);
            uint64_t fn = vt ? ld<uint64_t>(vt) : 0;
            if (!fn) return;
            c.x[0] = sink;
            c.x[1] = ev;
            call(c, fn);
        };
        real_media_open = hook_function(main_mod->base + prof->media_open, +[](CPU& c) {
            uint64_t self = c.x[0], url_str = c.x[1], caller = c.x[30];
            std::string url = url_str ? read_utf16(ld<uint64_t>(url_str), 200) : "";
            call(c, real_media_open);
            uint64_t ok = c.x[0] & 0xff;
            uint64_t sink = self ? ld<uint64_t>(self + 0x38) : 0;
            uint32_t state = self ? ld<uint32_t>(self + 0x20) : 0;
            log("dnfduel: MediaPlayer::Open(%s) -> %llu state=%u sink=%llx from %s",
                url.c_str(), (unsigned long long)ok, state, (unsigned long long)sink, describe(caller).c_str());
            if (!ok && self && sink) {
                g_stub_player = self;
                g_play_ticks = 0;
                st<uint32_t>(self + 0x20, 5);  // Ready/Stopped
                emit_media_event(c, sink, 9);   // TracksChanged
                emit_media_event(c, sink, 3);   // MediaOpened
                c.x[0] = 1;
            }
        });
        real_media_tick = hook_function(main_mod->base + prof->media_tick, +[](CPU& c) {
            uint64_t self = c.x[0];
            if (self && self == g_stub_player) {
                uint32_t state = ld<uint32_t>(self + 0x20);
                uint64_t sink = ld<uint64_t>(self + 0x38);
                if (state == 3) {
                    ++g_play_ticks;
                    if (g_play_ticks == 1) {
                        emit_media_event(c, sink, 6);  // PlaybackResumed
                    }
                    if (g_play_ticks >= 35) {
                        log("dnfduel: MediaPlayer::TickFetch (%d) state=%u -> emitting EndReached", g_play_ticks, state);
                        st<uint32_t>(self + 0x20, 5);
                        emit_media_event(c, sink, 5);  // PlaybackEndReached
                        g_stub_player = 0;
                    }
                }
                return;
            }
            call(c, real_media_tick);
        });
    }
}

}  // namespace nx

#include "sakura_shaders.h"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace sakura {

namespace {

constexpr uint32_t kCtrlMagic = 0x98761234u;
constexpr uint32_t kCodeMagicGfx = 0x12345678u;
constexpr uint32_t kCodeMagicCmp = 0x12345679u;
constexpr size_t kCtrlSize = 0x880;

uint16_t be16(const uint8_t* p) { return uint16_t(p[0]) << 8 | p[1]; }
uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }
uint16_t le16(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(p[1]) << 8; }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::string sha1_16(const uint8_t* data, size_t n) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    auto rol = [](uint32_t x, int s) { return (x << s) | (x >> (32 - s)); };
    auto block = [&](const uint8_t* p) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) w[i] = be32(p + 4 * i);
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
            else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
            else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
            else f = b ^ c ^ d, k = 0xCA62C1D6;
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d, d = c, c = rol(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    };
    size_t i = 0;
    for (; i + 64 <= n; i += 64) block(data + i);
    uint8_t tail[128] = {};
    size_t rest = n - i;
    std::memcpy(tail, data + i, rest);
    tail[rest] = 0x80;
    size_t len = rest + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = uint64_t(n) * 8;
    for (int j = 0; j < 8; j++) tail[len - 1 - j] = uint8_t(bits >> (8 * j));
    block(tail);
    if (len == 128) block(tail + 64);
    char out[41];
    for (int j = 0; j < 5; j++) std::snprintf(out + 8 * j, 9, "%08x", h[j]);
    return std::string(out, 16);
}

bool lz4_decompress(const uint8_t* in, size_t in_size, uint8_t* out, size_t out_size) {
    size_t ip = 0, op = 0;
    while (ip < in_size) {
        const uint8_t token = in[ip++];
        size_t lit = token >> 4;
        if (lit == 15) {
            uint8_t b;
            do {
                if (ip >= in_size) return false;
                b = in[ip++];
                lit += b;
            } while (b == 255);
        }
        if (ip + lit > in_size || op + lit > out_size) return false;
        std::memcpy(out + op, in + ip, lit);
        ip += lit, op += lit;
        if (ip >= in_size) break;
        if (ip + 2 > in_size) return false;
        const size_t offset = size_t(in[ip]) | size_t(in[ip + 1]) << 8;
        ip += 2;
        if (!offset || offset > op) return false;
        size_t len = token & 15;
        if (len == 15) {
            uint8_t b;
            do {
                if (ip >= in_size) return false;
                b = in[ip++];
                len += b;
            } while (b == 255);
        }
        len += 4;
        if (op + len > out_size) return false;
        for (size_t k = 0; k < len; k++, op++) out[op] = out[op - offset];
    }
    return op == out_size;
}

void make_dirs(const std::string& p) {
    for (size_t i = 1; i < p.size(); i++) {
        if (p[i] == '/') mkdir(p.substr(0, i).c_str(), 0755);
    }
    mkdir(p.c_str(), 0755);
}

bool read_file(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        std::fclose(f);
        out.clear();
        return sz == 0;
    }
    out.resize(size_t(sz));
    bool ok = std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

bool write_file_bin(const std::string& path, const uint8_t* data, size_t size) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data, 1, size, f) == size;
    std::fclose(f);
    return ok;
}

void collect_files(const std::string& dir, std::vector<std::string>& out) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        std::string p = dir + "/" + n;
        struct stat st{};
        if (stat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            collect_files(p, out);
        } else if (S_ISREG(st.st_mode)) {
            // Skip .resS / .resource / audio / metadata / json
            if (n.size() >= 5 && n.compare(n.size() - 5, 5, ".resS") == 0) continue;
            if (n.size() >= 9 && n.compare(n.size() - 9, 9, ".resource") == 0) continue;
            if (n.size() >= 4 && n.compare(n.size() - 4, 4, ".wem") == 0) continue;
            if (n.size() >= 4 && n.compare(n.size() - 4, 4, ".bnk") == 0) continue;
            if (n.size() >= 4 && n.compare(n.size() - 4, 4, ".dat") == 0) continue;
            if (n.size() >= 5 && n.compare(n.size() - 5, 5, ".json") == 0) continue;
            out.push_back(p);
        }
    }
    closedir(d);
}

struct Extractor {
    std::string group_dir;
    FILE* manifest = nullptr;
    std::set<std::string> seen_hashes;
    long count = 0;

    void emit(const uint8_t* code, uint32_t code_size, const uint8_t* ctrl, const char* src_tag) {
        std::string h = sha1_16(code, code_size);
        if (!seen_hashes.insert(h).second) return;
        std::string code_name = "code_" + h + ".bin";
        std::string ctrl_name = "ctrl_" + h + ".bin";
        write_file_bin(group_dir + "/" + code_name, code, code_size);
        write_file_bin(group_dir + "/" + ctrl_name, ctrl, kCtrlSize);
        uint32_t code_magic = le32(code);
        const char* stage = (code_magic == kCodeMagicCmp) ? "compute" : "graphics";
        std::fprintf(manifest, "%s\t%s\t%s\t0\t0\t%s\t0\t0\t%u\t0\t%s\t%s\t%s\n",
                     src_tag, h.c_str(), stage, stage, code_size, h.c_str(), code_name.c_str(), ctrl_name.c_str());
        count++;
    }

    void scan_raw_nvn(const uint8_t* data, size_t size, const char* tag) {
        if (size < kCtrlSize + 0x40) return;
        for (size_t i = 0; i + kCtrlSize + 0x40 <= size; i++) {
            if (data[i] != 0x34 || data[i + 1] != 0x12 || data[i + 2] != 0x76 || data[i + 3] != 0x98) continue;
            const uint8_t* ctrl = data + i;
            uint32_t const_size = le32(ctrl + 0x6fc);
            uint32_t const_off = le32(ctrl + 0x700);
            uint32_t code_size = le32(ctrl + 0x704);
            uint32_t prog_start = le32(ctrl + 0x708);
            if (code_size < 0x40 || code_size > (16u << 20)) continue;
            if (prog_start >= code_size) continue;
            if (uint64_t(const_off) + const_size > code_size) continue;
            if (i + kCtrlSize + code_size > size) continue;
            const uint8_t* code = ctrl + kCtrlSize;
            uint32_t magic = le32(code);
            if (magic != kCodeMagicGfx && magic != kCodeMagicCmp) continue;
            emit(code, code_size, ctrl, tag);
            i += kCtrlSize + code_size - 1;
        }
    }

    void scan_unity_blobs(const uint8_t* data, size_t size, const char* tag) {
        scan_raw_nvn(data, size, tag);
        if (size < 16) return;
        // Look for Unity Shader LZ4-compressed subprograms:
        // Pattern A (single segment): [u32 count=1][u32 decomp_len][u32 comp_len][lz4_blob]
        // Pattern B (multi segment):  [u32 count][u32 comp[count]][u32 count][u32 decomp[count]][u32 blob_len][lz4_blob]
        // We locate 0x98761234 occurrences that were NOT raw NVN and probe backwards for valid LZ4 headers.
        std::vector<uint8_t> decomp;
        size_t last_blob_end = 0;
        for (size_t i = 8; i + 4 <= size; i++) {
            if (data[i] != 0x34 || data[i + 1] != 0x12 || data[i + 2] != 0x76 || data[i + 3] != 0x98) continue;
            if (i < last_blob_end) continue;
            // Check if this was already a raw ctrl
            if (i + kCtrlSize + 4 <= size) {
                uint32_t m = le32(data + i + kCtrlSize);
                if (m == kCodeMagicGfx || m == kCodeMagicCmp) continue;
            }
            size_t min_start = i > 512 ? i - 512 : 8;
            bool found = false;
            for (size_t s = i; s >= min_start && !found; s--) {
                uint32_t comp_len = le32(data + s - 4);
                uint32_t decomp_len = le32(data + s - 8);
                if (comp_len >= 64 && comp_len <= (16u << 20) && decomp_len >= kCtrlSize + 64 &&
                    decomp_len <= (32u << 20) && s + comp_len <= size && i < s + comp_len) {
                    decomp.resize(decomp_len);
                    if (lz4_decompress(data + s, comp_len, decomp.data(), decomp_len)) {
                        scan_raw_nvn(decomp.data(), decomp.size(), tag);
                        last_blob_end = s + comp_len;
                        found = true;
                        break;
                    }
                }
                if (s == 8) break;
            }
            if (!found) {
                // Multi-segment Unity Shader blob: [u32 count] [comp_len[0..count-1]] [u32 count] [decomp_len[0..count-1]] [u32 total_blob_len] [blob...]
                size_t search_lo = i > 4096 ? i - 4096 : 4;
                for (size_t s = i; s >= search_lo && !found; s--) {
                    uint32_t blob_len = le32(data + s - 4);
                    if (blob_len < 64 || blob_len > (32u << 20) || s + blob_len > size || i >= s + blob_len) {
                        if (s == 4) break;
                        continue;
                    }
                    // Try count = 1..64
                    for (uint32_t cnt = 1; cnt <= 64; cnt++) {
                        size_t hdr_bytes = 4 + size_t(cnt) * 4 + 4 + size_t(cnt) * 4 + 4;
                        if (s < hdr_bytes) break;
                        size_t h = s - hdr_bytes;
                        if (le32(data + h) != cnt || le32(data + h + 4 + size_t(cnt) * 4) != cnt) continue;
                        size_t pos = 0;
                        bool ok = true;
                        for (uint32_t k = 0; k < cnt; k++) {
                            uint32_t cl = le32(data + h + 4 + k * 4);
                            uint32_t dl = le32(data + h + 8 + cnt * 4 + k * 4);
                            if (cl == 0 || dl == 0 || dl > (32u << 20) || pos + cl > blob_len) {
                                ok = false;
                                break;
                            }
                            if (s + pos <= i && i < s + pos + cl) {
                                decomp.resize(dl);
                                if (lz4_decompress(data + s + pos, cl, decomp.data(), dl)) {
                                    scan_raw_nvn(decomp.data(), decomp.size(), tag);
                                }
                            }
                            pos += cl;
                        }
                        if (ok && pos == blob_len) {
                            // Decompress all segments in this blob
                            pos = 0;
                            for (uint32_t k = 0; k < cnt; k++) {
                                uint32_t cl = le32(data + h + 4 + k * 4);
                                uint32_t dl = le32(data + h + 8 + cnt * 4 + k * 4);
                                decomp.resize(dl);
                                if (lz4_decompress(data + s + pos, cl, decomp.data(), dl)) {
                                    scan_raw_nvn(decomp.data(), decomp.size(), tag);
                                }
                                pos += cl;
                            }
                            last_blob_end = s + blob_len;
                            found = true;
                            break;
                        }
                    }
                    if (s == 4) break;
                }
            }
        }
    }

    void scan_unityfs(const uint8_t* data, size_t size, const char* tag) {
        if (size < 32 || std::memcmp(data, "UnityFS\0", 8) != 0) return;
        size_t pos = 8;
        uint32_t fmt = be32(data + pos);
        pos += 4;
        while (pos < size && data[pos] != 0) pos++;
        pos++;
        while (pos < size && data[pos] != 0) pos++;
        pos++;
        if (pos + 20 > size) return;
        uint32_t comp_sz = be32(data + pos + 8);
        uint32_t uncomp_sz = be32(data + pos + 12);
        uint32_t flags = be32(data + pos + 16);
        pos += 20;
        if (uncomp_sz > (32u << 20) || comp_sz > size) return;
        size_t bi_off = (flags & 0x80u) ? (size - comp_sz) : ((fmt >= 7) ? ((pos + 15) & ~size_t(15)) : pos);
        if (bi_off + comp_sz > size) return;
        std::vector<uint8_t> bi;
        uint32_t ct = flags & 0x3fu;
        if (ct == 2 || ct == 3) {
            bi.resize(uncomp_sz);
            if (!lz4_decompress(data + bi_off, comp_sz, bi.data(), uncomp_sz)) return;
        } else if (ct == 0) {
            bi.assign(data + bi_off, data + bi_off + comp_sz);
        } else {
            return;
        }
        if (bi.size() < 20) return;
        uint32_t bc = be32(bi.data() + 16);
        size_t p2 = 20;
        if (p2 + size_t(bc) * 10 > bi.size()) return;
        struct Block {
            uint32_t us, cs;
            uint16_t bf;
        };
        std::vector<Block> blocks(bc);
        size_t total_uncomp = 0;
        for (uint32_t i = 0; i < bc; i++) {
            blocks[i] = {be32(bi.data() + p2), be32(bi.data() + p2 + 4), be16(bi.data() + p2 + 8)};
            p2 += 10;
            total_uncomp += blocks[i].us;
        }
        if (total_uncomp > (256u << 20)) return;
        size_t data_off = (flags & 0x80u) ? ((fmt >= 7) ? ((pos + 15) & ~size_t(15)) : pos)
                                          : ((fmt >= 7) ? ((bi_off + comp_sz + 15) & ~size_t(15)) : (bi_off + comp_sz));
        std::vector<uint8_t> full;
        full.reserve(total_uncomp);
        size_t cur = data_off;
        for (const auto& b : blocks) {
            if (cur + b.cs > size) return;
            uint16_t bct = b.bf & 0x3fu;
            if (bct == 2 || bct == 3) {
                size_t old = full.size();
                full.resize(old + b.us);
                if (!lz4_decompress(data + cur, b.cs, full.data() + old, b.us)) return;
            } else if (bct == 0) {
                full.insert(full.end(), data + cur, data + cur + b.cs);
            } else {
                return;
            }
            cur += b.cs;
        }
        scan_unity_blobs(full.data(), full.size(), tag);
    }
};

}  // namespace

long extract_shaders(const std::string& romfs_data_dir, const std::string& out_dir,
                     const std::function<void(int, int)>& progress, std::string& error) {
    std::vector<std::string> files;
    collect_files(romfs_data_dir, files);
    if (files.empty()) {
        error = "no files found under " + romfs_data_dir;
        return -1;
    }
    std::sort(files.begin(), files.end());

    Extractor ex;
    ex.group_dir = out_dir + "/sakura";
    make_dirs(ex.group_dir);
    std::string man_path = ex.group_dir + "/manifest.tsv";
    ex.manifest = std::fopen(man_path.c_str(), "w");
    if (!ex.manifest) {
        error = "cannot write " + man_path;
        return -1;
    }
    std::fprintf(ex.manifest, "source\tid\tstage\tname\tprogram\tkind\tidx\tvar\tsize\tconst\thash\tcode\tctrl\n");

    std::vector<uint8_t> buf;
    int total = int(files.size());
    for (int i = 0; i < total; i++) {
        if (progress && (i % 16 == 0 || i + 1 == total)) progress(i + 1, total);
        if (!read_file(files[i], buf) || buf.size() < 32) continue;
        std::string base = files[i];
        size_t sl = base.find_last_of('/');
        if (sl != std::string::npos) base = base.substr(sl + 1);
        if (buf.size() >= 8 && std::memcmp(buf.data(), "UnityFS\0", 8) == 0) {
            ex.scan_unityfs(buf.data(), buf.size(), base.c_str());
        } else {
            ex.scan_unity_blobs(buf.data(), buf.size(), base.c_str());
        }
    }
    std::fclose(ex.manifest);
    return ex.count;
}

}  // namespace sakura

// Small services that only need to answer "yes, fine": parental controls, add-on content, logging, power.
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include "ipc.h"
#include "paths_cfg.h"
#include "platform.h"
#include <nx/cpu.h>
#include <nx/runtime.h>

namespace nx {

namespace fs = std::filesystem;

namespace {

std::shared_ptr<Service> make(const char* name, std::function<void(Service&)> setup = {}) {
    auto s = std::make_shared<Service>(name);
    if (setup) setup(*s);
    return s;
}

std::shared_ptr<Service> parental_control() {
    return make("IParentalControlService", [](Service& s) {
        s.cmds[1403] = [](IpcCtx& c) { c.push<uint8_t>(0); return 0u; };  // IsRestrictionEnabled
        s.cmds[1001] = [](IpcCtx&) { return 0u; };                          // CheckFreeCommunicationPermission
    });
}

void pctl(Service& s) {
    s.cmds[0] = [](IpcCtx& c) { c.push_object(parental_control()); return 0u; };  // CreateService
    s.cmds[1] = [](IpcCtx& c) { c.push_object(parental_control()); return 0u; };  // CreateServiceWithoutInitialize
}

ServiceRegistrar r_pctl("pctl", [] { return make("pctl", pctl); });
ServiceRegistrar r_pctl_s("pctl:s", [] { return make("pctl:s", pctl); });
ServiceRegistrar r_pctl_a("pctl:a", [] { return make("pctl:a", pctl); });
ServiceRegistrar r_pctl_r("pctl:r", [] { return make("pctl:r", pctl); });

ServiceRegistrar r_lm("lm", [] {
    return make("lm", [](Service& s) {
        s.cmds[0] = [](IpcCtx& c) {  // OpenLogger
            auto logger = make("ILogger");
            logger->cmds[0] = [](IpcCtx& lc) {  // Log
                Buffer b = lc.in_buf(0);
                if (b.addr && b.size > 0 && b.size <= 0x10000) {
                    const auto* p = reinterpret_cast<const uint8_t*>(b.addr);
                    std::string text;
                    for (size_t i = 0; i < b.size; i++) {
                        uint8_t ch = p[i];
                        if (ch >= 0x20 && ch < 0x7f) text.push_back(char(ch));
                        else if (!text.empty() && text.back() != ' ') text.push_back(' ');
                    }
                    if (!text.empty()) log("lm: %s", text.c_str());
                }
                return 0u;
            };
            c.push_object(std::move(logger));
            return 0u;
        };
    });
});

ServiceRegistrar r_apm("apm", [] {
    return make("apm", [](Service& s) {
        s.cmds[0] = [](IpcCtx& c) { c.push_object(make("ISession")); return 0u; };  // OpenSession
        s.cmds[1] = [](IpcCtx& c) {  // GetPerformanceMode: boost (docked), normal with NX_HANDHELD (svc_am.cpp)
            c.push<uint32_t>(std::getenv("NX_HANDHELD") ? 0 : 1);
            return 0u;
        };
    });
});

ServiceRegistrar r_aoc("aoc:u", [] {
    return make("aoc:u", [](Service& s) {
        auto list_aoc = []() -> std::vector<uint32_t> {
            std::vector<uint32_t> out;
            std::error_code ec;
            fs::path aoc = fs::path(plat::data_root()) / "aoc";
            if (fs::is_directory(aoc, ec)) {
                for (const auto& e : fs::directory_iterator(aoc, ec)) {
                    if (!e.is_directory(ec)) continue;
                    char* end = nullptr;
                    std::string n = e.path().filename().string();
                    long v = std::strtol(n.c_str(), &end, 10);
                    if (end != n.c_str() && *end == '\0' && v > 0 && v < 4096) out.push_back(uint32_t(v));
                }
            }
            if (out.empty()) {
                std::string custom = read_custom_path(plat::data_root(), "dlc");
                fs::path dlc = custom.empty() ? (fs::path(plat::data_root()) / "dlc_romfs") : fs::u8path(custom);
                if (fs::is_directory(dlc, ec)) {
                    for (const auto& e : fs::directory_iterator(dlc, ec)) {
                        (void)e;
                        out.push_back(1u);
                        break;
                    }
                }
            }
            std::sort(out.begin(), out.end());
            return out;
        };
        s.cmds[2] = [list_aoc](IpcCtx& c) { c.push<uint32_t>(uint32_t(list_aoc().size())); return 0u; };  // CountAddOnContent (old)
        s.cmds[3] = [list_aoc](IpcCtx& c) {                                                               // ListAddOnContent (old)
            auto all = list_aoc();
            uint32_t offset = c.arg<uint32_t>(0), count = c.arg<uint32_t>(4);
            auto out = c.out_buf(0);
            uint32_t max_out = out.addr ? uint32_t(out.size / 4) : 0u;
            uint32_t limit = std::min(count, max_out);
            uint32_t written = 0;
            for (uint32_t k = offset; k < uint32_t(all.size()) && written < limit; k++, written++)
                st<uint32_t>(out.addr + uint64_t(written) * 4, all[k]);
            c.push<uint32_t>(written);
            return 0u;
        };
        s.cmds[7] = [list_aoc](IpcCtx& c) { c.push<uint32_t>(uint32_t(list_aoc().size())); return 0u; };  // CountAddOnContent
        s.cmds[8] = [](IpcCtx& c) {                                                                       // GetAddOnContentListChangedEvent
            auto e = std::make_shared<KEvent>();
            e->state = std::make_shared<EventState>();
            c.out_copy.push_back(handle_add(e));
            return 0u;
        };
        s.cmds[10] = s.cmds[8];                                           // GetAddOnContentListChangedEventWithModuleId
        s.cmds[50] = [](IpcCtx&) { return 0u; };                          // CheckAddOnContentMountStatus
    });
});

ServiceRegistrar r_ngc("ngc:u", [] {
    return make("ngc:u", [](Service& s) {
        s.cmds[0] = [](IpcCtx& c) { c.push<uint32_t>(1); return 0u; };  // GetContentVersion
        s.cmds[1] = [](IpcCtx& c) { c.push<uint32_t>(0); return 0u; };  // Check (0 = no profanity)
        s.cmds[2] = [](IpcCtx& c) {                                      // Mask (0 masked words)
            c.push<uint32_t>(0);
            auto in = c.in_buf(0), out = c.out_buf(0);
            if (in.addr && out.addr && in.addr != out.addr) {
                std::memcpy(reinterpret_cast<void*>(out.addr),
                            reinterpret_cast<const void*>(in.addr),
                            std::min(in.size, out.size));
            }
            return 0u;
        };
        s.cmds[3] = [](IpcCtx&) { return 0u; };                          // Reload
    });
});

ServiceRegistrar r_ngct("ngct:u", [] {
    return make("ngct:u", [](Service& s) {
        s.cmds[0] = [](IpcCtx& c) { c.push<uint8_t>(0); return 0u; };  // Match (false = clean)
        s.cmds[1] = [](IpcCtx& c) {                                     // Filter
            auto in = c.in_buf(0), out = c.out_buf(0);
            if (in.addr && out.addr && in.addr != out.addr) {
                std::memcpy(reinterpret_cast<void*>(out.addr),
                            reinterpret_cast<const void*>(in.addr),
                            std::min(in.size, out.size));
            }
            return 0u;
        };
    });
});

ServiceRegistrar r_fspsrv("fsp-srv", [] {
    return make("fsp-srv", [](Service& s) {
        s.cmds[1] = [](IpcCtx&) { return 0u; };  // Initialize / SetCurrentProcess
        s.cmds[200] = [](IpcCtx& c) {            // OpenDataStorageByCurrentProcess
            auto storage = make("IStorage", [](Service& st) {
                st.cmds[0] = [](IpcCtx& c) {     // Read(s64 offset, s64 size)
                    auto out = c.out_buf(0);
                    if (out.addr && out.size) std::memset(reinterpret_cast<void*>(out.addr), 0, out.size);
                    return 0u;
                };
                st.cmds[4] = [](IpcCtx& c) { c.push<int64_t>(0x10000); return 0u; };  // GetSize
            });
            c.push_object(storage);
            return 0u;
        };
        s.cmds[202] = [](IpcCtx& c) {            // OpenDataStorageBySystemDataId
            auto storage = make("IStorage", [](Service& st) {
                st.cmds[0] = [](IpcCtx& c) {     // Read(s64 offset, s64 size)
                    auto out = c.out_buf(0);
                    if (out.addr && out.size) std::memset(reinterpret_cast<void*>(out.addr), 0, out.size);
                    return 0u;
                };
                st.cmds[4] = [](IpcCtx& c) { c.push<int64_t>(0x10000); return 0u; };  // GetSize
            });
            c.push_object(storage);
            return 0u;
        };
    });
});

void hid_service(Service& s) {
    s.cmds[0] = [](IpcCtx& c) {
        c.push_object(make("IAppletResource", [](Service& a) {
            a.cmds[82] = [](IpcCtx& c) { c.push<uint8_t>(1); return 0u; };
        }));
        return 0u;
    };
    // nn::hid::IHidServer cmd 82: IsSixAxisSensorAtRest (sixAxisSensorHandle, appletResourceUserId) -> isAtRest (bool)
    s.cmds[82] = [](IpcCtx& c) {
        c.push<uint8_t>(1);  // 1 = true (sensor at rest, prevents phantom motion-evade/dash)
        return 0u;
    };
}

ServiceRegistrar r_hid("hid", [] { return make("hid", hid_service); });
ServiceRegistrar r_hid_sys("hid:sys", [] { return make("hid:sys", hid_service); });
ServiceRegistrar r_hid_dbg("hid:dbg", [] { return make("hid:dbg", hid_service); });
ServiceRegistrar r_hid_tmp("hid:tmp", [] { return make("hid:tmp", hid_service); });

void NgcOk(CPU& c) { c.x[0] = 0; }

void NgcGetContentVersion(CPU& c) {
    if (c.x[1]) st<uint32_t>(c.x[1], 1u);
    c.x[0] = 0;
}

void NgcCheckProfanityWords(CPU& c) {
    // nn::Result ProfanityFilter::CheckProfanityWords(u32* outCheckResults, const CharT* const* words, size_t wordCount, ...)
    // Note: In some overloads wordCount is in x[2], in others words is in x[2] and wordCount is in x[3].
    // Check both x[2] and x[3]: if x[2] <= 64, count = x[2]; else if x[3] <= 64, count = x[3].
    uint64_t out_ptr = c.x[1];
    uint64_t count = (c.x[2] > 0 && c.x[2] <= 64) ? c.x[2] : ((c.x[3] > 0 && c.x[3] <= 64) ? c.x[3] : 1);
    if (out_ptr) {
        for (uint64_t i = 0; i < count; i++)
            st<uint32_t>(out_ptr + i * 4, 0u);
    }
    c.x[0] = 0;
}

void NgcMaskProfanityWordsInText(CPU& c) {
    // nn::Result ProfanityFilter::MaskProfanityWordsInText(int* outProfanityWordCount, CharT* inOutText, ...)
    // x[0] = this, x[1] = int* outProfanityWordCount (optional, can be nullptr!), x[2] = CharT* inOutText
    // Only write 0 to x[1] if x[1] is a valid pointer and NOT the text buffer itself
    if (c.x[1] && c.x[1] != c.x[2]) st<int32_t>(c.x[1], 0);
    c.x[0] = 0;
}

void NgcCountNumbers(CPU& c) {
    c.x[0] = 0;
}

void FsQueryMountSystemDataCacheSize(CPU& c) {
    // nn::Result nn::fs::QueryMountSystemDataCacheSize(size_t* outSize, nn::ncm::SystemDataId id)
    if (c.x[0]) st<uint64_t>(c.x[0], 0x1000ull);
    c.x[0] = 0;
}

NX_HLE("_ZN2nn3ngc15ProfanityFilterC1Ev", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilterC2Ev", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilterC1Eb", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilterC2Eb", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilterD1Ev", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilterD2Ev", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilterD0Ev", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter10InitializeEPvmb", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter10InitializeEPvj", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter10InitializeEPvjb", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter10InitializeEPvmPKc", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter10InitializeEPvjPKc", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter8FinalizeEv", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter17GetContentVersionEPj", NgcGetContentVersion);
NX_HLE("_ZN2nn3ngc15ProfanityFilter17GetContentVersionEPm", NgcGetContentVersion);
NX_HLE("_ZN2nn3ngc15ProfanityFilter11SetMaskModeENS1_8MaskModeE", NgcOk);
NX_HLE("_ZN2nn3ngc15ProfanityFilter11SetSkipModeENS1_19SkipAtSignCheckModeE", NgcOk);

// ContentsReader & MountSystemData safety guards
NX_HLE("_ZN2nn3ngc6detail14ContentsReader10InitializeEPvm", NgcOk);
NX_HLE("_ZN2nn3ngc6detail14ContentsReader13MountContentsEPvm", NgcOk);
NX_HLE("_ZN2nn3ngc6detail14ContentsReader13MountContentsEPvj", NgcOk);
NX_HLE("_ZN2nn3ngc6detail14ContentsReader15UnmountContentsEv", NgcOk);
NX_HLE("_ZN2nn3ngc6detail14ContentsReader8FinalizeEv", NgcOk);
NX_HLE("_ZN2nn2fs29QueryMountSystemDataCacheSizeEPmNS_3ncm12SystemDataIdE", FsQueryMountSystemDataCacheSize);
NX_HLE("_ZN2nn2fs15MountSystemDataEPKcNS_3ncm12SystemDataIdEPvm", NgcOk);

NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKcj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKcm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKcjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKcjm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKcmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKcmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPmPKPKcmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKcj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKcm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKcjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKcmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKcmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKtj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKtm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKtjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKtjm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKtmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKtmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKtj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKtm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKtjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKtmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKtmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKtj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKtm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKtjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKtmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKtmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKtj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKtm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKtmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKtmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKDsj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKDsm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKDsjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKDsjm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKDsmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKDsmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKDsj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKDsm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKDsjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKDsmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKDsmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKDsj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKDsm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKDsjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKDsmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjPKPKPKDsmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKDsj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKDsm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKDsjj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKDsmj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPiPKPKPKDsmm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKcj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKtj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjjPPKDsj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjmPPKcm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPjmPPKDsm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPijPPKcm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPijPPKcj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPijPPKDsm", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter19CheckProfanityWordsEPijPPKDsj", NgcCheckProfanityWords);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPc", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcjj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcjm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPcmm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPcj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPcm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPcmm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPcj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPcm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPcjj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPcmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPt", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtjj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtjm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPtmm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPtj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPtm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPtmm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPtj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPtm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPtjj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPtmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDs", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsjj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsjm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPDsmm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPDsj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPDsm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPlPDsmm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPDsj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPDsm", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPDsjj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPjPDsmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPjPKcmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPjPKtmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc15ProfanityFilter24MaskProfanityWordsInTextEPiPjPKDsmj", NgcMaskProfanityWordsInText);
NX_HLE("_ZN2nn3ngc12CountNumbersEPKc", NgcCountNumbers);
NX_HLE("_ZN2nn3ngc12CountNumbersEPKt", NgcCountNumbers);
NX_HLE("_ZN2nn3ngc12CountNumbersEPKDs", NgcCountNumbers);

}  // namespace

}  // namespace nx

// Eternal Palace Sakura (0100BC402704C000, update 1.0.1, BID DA9E18B82606D9B7): Unity 6000.0.75f1 IL2CPP + NVN.
#include <cstdlib>

#include <nx/game.h>
#include <nx/runtime.h>

namespace nx {

const game::Info game::kInfo = {"sakura", "Eternal Palace Sakura", 0x0100BC402704C000ull, "io.github.sakurarecomp",
                                "private/sakura", 0x1000000 /* main.npdm META +0x14 */,
                                "DA9E18B82606D9B7" /* 1.0.1 */};

namespace {

void zero_stub(CPU& c) { c.x[0] = 0; }
void noop_stub(CPU&) {}

}  // namespace

NX_HLE("nnProfilerInitialize", zero_stub);
NX_HLE("nnProfilerRecordHeartbeat", zero_stub);
NX_HLE("_ZTH15gDeferredAction", noop_stub);
NX_HLE("_ZTHN14ThreadJobIndex15gActiveJobIndexE", noop_stub);
NX_HLE("_ZTHN9profiling8Profiler19s_PerThreadProfilerE", noop_stub);

void game::renderer_start() {}
void game::first_frame() {}

void game::after_init() {
#if defined(_WIN32)
    if (!std::getenv("NX_GPU_TIME_FEED")) _putenv_s("NX_GPU_TIME_FEED", "1");
#else
    setenv("NX_GPU_TIME_FEED", "1", 0);
#endif
}

}  // namespace nx

// TEMPORARY diagnostic for the climb let-go freeze (CLAUDE.md, 2026-11-29). The freeze is inside
// TtSCS::castAabb (04132780), called from 0404ecc0 (main thread or WorkerSupport), walking static terrain leaves
// in TtAabbCastQuery::processLeaf (04136658). Freeze 3 showed sane-looking arguments, so this times each call
// from 0404ecc0 and counts its processLeaf calls; slow calls are logged with their arguments.
// Remove once the cause is known.
#include <atomic>
#include <chrono>
#include <cstring>

#include "hooks.h"
#include "../log.h"
#include "../mem.h"

namespace {
using clk = std::chrono::steady_clock;
struct Call {
    bool active = false;
    clk::time_point t0;
    uint64_t leaves = 0;
    uint32_t r[5]{};
    double f1 = 0;
    float v[4][4]{};
    uint32_t h[4][4]{};
};
thread_local Call t_call;
std::atomic<int> g_logged{0};

void vec4(uint32_t p, float out[4]) {
    bool ok = p >= 0x10000000u && mem::readable(p, 16);
    for (int i = 0; i < 4; i++) out[i] = ok ? mem::rf32(p + 4 * i) : 0.0f;
}
}  // namespace

BOTW_HOOK(0x0404ecc0) {  // bl TtSCS::castAabb
    Call& k = t_call;
    k.active = true;
    k.leaves = 0;
    for (int i = 0; i < 5; i++) k.r[i] = c->r[3 + i];
    k.f1 = c->f[1];
    for (int i = 0; i < 4; i++) {
        vec4(c->r[4 + i], k.v[i]);
        for (int j = 0; j < 4; j++) memcpy(&k.h[i][j], &k.v[i][j], 4);
    }
    k.t0 = clk::now();
}

BOTW_HOOK(0x04136658) {  // TtAabbCastQuery::processLeaf entry
    (void)c;
    t_call.leaves++;
}

BOTW_HOOK(0x0404ecc4) {  // return from castAabb
    (void)c;
    Call& k = t_call;
    if (!k.active) return;
    k.active = false;
    double ms = std::chrono::duration<double, std::milli>(clk::now() - k.t0).count();
    if (ms < 30.0 || g_logged.fetch_add(1) >= 60) return;
    LOG("freeze probe: castAabb %.0f ms, %llu leaves, f1 %g, r3 %08x", ms, (unsigned long long)k.leaves, k.f1, k.r[0]);
    for (int i = 0; i < 4; i++)
        LOG("  r%d %08x: %g %g %g %g (hex %08x %08x %08x %08x)", 4 + i, k.r[1 + i], k.v[i][0], k.v[i][1], k.v[i][2],
            k.v[i][3], k.h[i][0], k.h[i][1], k.h[i][2], k.h[i][3]);
}

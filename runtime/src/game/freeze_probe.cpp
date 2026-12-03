// TEMPORARY diagnostic for the climb let-go freeze (CLAUDE.md, 2026-11-29). The freeze is inside
// TtSCS::castAabb (04132780), called from 0404ecc0 (main thread or WorkerSupport), walking static terrain leaves
// in TtAabbCastQuery::processLeaf (04136658). Freeze 3 showed sane-looking arguments, so this times each call
// from 0404ecc0 and counts its processLeaf calls; slow calls are logged with their arguments.
// Probe 3 also counts per-call entries of the per-leaf mesh code: f_0404d080 (TtSphereTri), f_040ef924
// (hkcdStaticMeshTree.inl) and f_040fe074.
// Probe 4 checks the cast vector (r6) for NaN before the call, counts those calls and their time, and logs the
// inputs the caller (f_0404ebb4) built it from: first 20 NaN calls, first 3 good ones.
// Probe 5 (end of the file) looks for where that NaN starts: it watches the camera object's pose vectors around
// the camera collision check (f_02c07c84).
// Remove once the cause is known.
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>

#include "hooks.h"
#include "../log.h"
#include "../mem.h"

extern std::atomic<const char*> g_pce_camera_name;  // pc_camera.cpp: last camera with mouse support that updated

namespace {
using clk = std::chrono::steady_clock;
// Hot path: no system calls. Argument pointers are kept raw and only dereferenced when a line is logged.
struct Call {
    bool active = false, nan = false;
    clk::time_point t0;
    uint64_t leaves = 0, tri = 0, tree = 0, fe = 0;
    uint32_t r[5]{};
    double f1 = 0;
};
thread_local Call t_call;
std::atomic<int> g_logged{0}, g_sec_logged{0};
// Totals over the current second (all threads).
std::atomic<uint64_t> g_calls{0}, g_us{0}, g_leaves{0}, g_max_us{0}, g_tri{0}, g_tree{0}, g_fe{0}, g_nan_calls{0}, g_nan_us{0};
std::atomic<int> g_nan_logged{0}, g_good_logged{0};
std::atomic<int64_t> g_sec_start{0};

void log_vec4(const char* label, uint32_t p) {
    if (!mem::readable(p, 16)) { LOG("  %s %08x: (not readable)", label, p); return; }
    float v[4]; uint32_t h[4];
    for (int i = 0; i < 4; i++) { h[i] = mem::r32(p + 4 * i); memcpy(&v[i], &h[i], 4); }
    LOG("  %s %08x: %g %g %g %g (hex %08x %08x %08x %08x)", label, p, v[0], v[1], v[2], v[3], h[0], h[1], h[2], h[3]);
}

// x, y or z is NaN (w is ignored: it need not be meaningful). Plain guest reads, safe on the hot path.
bool xyz_nan(uint32_t p) {
    for (int i = 0; i < 3; i++)
        if ((mem::r32(p + 4 * i) & 0x7fffffffu) > 0x7f800000u) return true;
    return false;
}

// Register meanings are those inside f_0404ebb4 at the call: r26-r28 = its args r3-r5, r25 = *(r26+8).
void log_cast_inputs(const PPCContext* c, bool nan) {
    uint32_t r25 = c->r[25], r28 = c->r[28], sp = c->r[1];
    LOG("freeze probe: %s cast r26 %08x r27 %08x r28 %08x r25 %08x, f1 (r28+12) %g, lr of f_0404ebb4 %08x",
        nan ? "NaN" : "good", c->r[26], c->r[27], r28, r25, c->f[1], mem::r32(mem::r32(sp) + 4));
    log_vec4("r25+48 ", r25 + 48);
    log_vec4("r25+56 ", r25 + 56);
    log_vec4("r28+80 ", r28 + 80);
    log_vec4("r28+88 ", r28 + 88);
    log_vec4("sp+64  ", sp + 64);
    log_vec4("sp+80  ", sp + 80);
    log_vec4("sp+96  ", sp + 96);
    log_vec4("sp+112 ", sp + 112);
    log_vec4("r6     ", c->r[6]);
}

void second_stats(clk::time_point now) {
    int64_t t = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    int64_t s = g_sec_start.load(std::memory_order_relaxed);
    if (t - s < 1000 || !g_sec_start.compare_exchange_strong(s, t)) return;
    uint64_t n = g_calls.exchange(0), us = g_us.exchange(0), lv = g_leaves.exchange(0), mx = g_max_us.exchange(0);
    uint64_t tri = g_tri.exchange(0), tree = g_tree.exchange(0), fe = g_fe.exchange(0);
    uint64_t nn = g_nan_calls.exchange(0), nus = g_nan_us.exchange(0);
    // Only log busy seconds (>= 100 ms of casts), at most 120 lines.
    if (s == 0 || us < 100000 || g_sec_logged.fetch_add(1) >= 120) return;
    LOG("freeze probe: last %lld ms: %llu castAabb calls, %.0f ms total, max %.1f ms, %llu leaves (%.0f per call), "
        "tri %llu, tree %llu, fe %llu, nan %llu (%.0f ms)",
        (long long)(t - s), (unsigned long long)n, us / 1000.0, mx / 1000.0, (unsigned long long)lv,
        n ? (double)lv / n : 0.0, (unsigned long long)tri, (unsigned long long)tree, (unsigned long long)fe,
        (unsigned long long)nn, nus / 1000.0);
}
}  // namespace

BOTW_HOOK(0x0404ecbc) {  // last store before "bl TtSCS::castAabb" (hooks run after their instruction)
    static std::atomic<bool> s_armed{false};
    if (!s_armed.load(std::memory_order_relaxed) && !s_armed.exchange(true))
        LOG("freeze probe: armed (first castAabb call from 0404ecc0)");
    Call& k = t_call;
    k.active = true;
    k.leaves = k.tri = k.tree = k.fe = 0;
    for (int i = 0; i < 5; i++) k.r[i] = c->r[3 + i];
    k.f1 = c->f[1];
    k.nan = xyz_nan(c->r[6]);
    if (k.nan ? g_nan_logged.load(std::memory_order_relaxed) < 20 && g_nan_logged.fetch_add(1) < 20
              : g_good_logged.load(std::memory_order_relaxed) < 3 && g_good_logged.fetch_add(1) < 3)
        log_cast_inputs(c, k.nan);
    k.t0 = clk::now();  // after logging, so it is not timed
}

BOTW_HOOK(0x04136658) {  // TtAabbCastQuery::processLeaf entry
    (void)c;
    t_call.leaves++;
}

// Entries of the per-leaf mesh code. Each hook sits on the function's first instruction (mr r11, r1).
BOTW_HOOK(0x0404d080) {  // f_0404d080 TtSphereTri
    (void)c;
    t_call.tri++;
}

BOTW_HOOK(0x040ef924) {  // f_040ef924 hkcdStaticMeshTree.inl
    (void)c;
    t_call.tree++;
}

BOTW_HOOK(0x040fe074) {  // f_040fe074
    (void)c;
    t_call.fe++;
}

BOTW_HOOK(0x0404ecc0) {  // right after castAabb returns
    (void)c;
    Call& k = t_call;
    if (!k.active) return;
    k.active = false;
    auto now = clk::now();
    uint64_t us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(now - k.t0).count();
    g_calls.fetch_add(1, std::memory_order_relaxed);
    g_us.fetch_add(us, std::memory_order_relaxed);
    g_leaves.fetch_add(k.leaves, std::memory_order_relaxed);
    g_tri.fetch_add(k.tri, std::memory_order_relaxed);
    g_tree.fetch_add(k.tree, std::memory_order_relaxed);
    g_fe.fetch_add(k.fe, std::memory_order_relaxed);
    if (k.nan) {
        g_nan_calls.fetch_add(1, std::memory_order_relaxed);
        g_nan_us.fetch_add(us, std::memory_order_relaxed);
    }
    uint64_t mx = g_max_us.load(std::memory_order_relaxed);
    while (us > mx && !g_max_us.compare_exchange_weak(mx, us)) {}
    second_stats(now);
    if (us < 30000 || g_logged.fetch_add(1) >= 60) return;
    LOG("freeze probe: castAabb %.0f ms, nan %d, %llu leaves, tri %llu, tree %llu, fe %llu, f1 %g, r3 %08x", us / 1000.0,
        (int)k.nan,
        (unsigned long long)k.leaves, (unsigned long long)k.tri, (unsigned long long)k.tree, (unsigned long long)k.fe,
        k.f1, k.r[0]);
    static const char* const kArgs[4] = {"r4", "r5", "r6", "r7"};
    for (int i = 0; i < 4; i++) log_vec4(kArgs[i], k.r[1 + i]);
}

// ---- probe 5: where the camera position first turns NaN / infinite ----
// The object of f_02c07c84 (vtable 101bfa3c) holds poses at +1360, +1472 and +1584. They are checked at four
// points of each camera calc; when a field turns non-finite, the last snapshots are logged.
namespace {
struct Field { const char* name; uint32_t off; int n; };
constexpr Field kFields[] = {
    {"+1360 eye", 1360, 3}, {"+1372 at", 1372, 3}, {"+1384", 1384, 3},
    {"+1472 eye", 1472, 3}, {"+1484 at", 1484, 3}, {"+1496", 1496, 3},
    {"+1584 eye", 1584, 3}, {"+1596 at", 1596, 3}, {"+1608", 1608, 3},
    {"+1768 dir", 1768, 3}, {"+1780 dirn", 1780, 3}, {"+1792", 1792, 2}, {"+1804", 1804, 1},
    {"+2004 link", 2004, 3},
};
constexpr int kNumFields = sizeof(kFields) / sizeof(kFields[0]);
constexpr const char* kPoints[4] = {"entry", "after vcall 1", "after vcall 2", "return"};

struct Snap {
    uint64_t calc = 0;  // camera calc number of this object
    int point = 0;
    uint32_t mask = 0;  // bit per field: some component is not finite
    const char* cam = "";
    uint32_t v[kNumFields][3]{};
};
constexpr int kRing = 8;  // two camera calcs
struct Watch {
    uint32_t obj = 0, mask = 0;
    uint64_t calc = 0, taken = 0;
    Snap ring[kRing];
};
std::mutex g_watch_lock;  // 4 uncontended locks per camera calc
Watch g_watch[4];
int g_dumps = 0, g_changes = 0;

void log_snap(const Snap& s) {
    LOG("  calc %llu, %s, camera '%s', bad %04x", (unsigned long long)s.calc, kPoints[s.point], s.cam, s.mask);
    for (int i = 0; i < kNumFields; i++) {
        float f[3]{};
        memcpy(f, s.v[i], 4 * kFields[i].n);
        LOG("    %-11s %.9g %.9g %.9g (hex %08x %08x %08x)", kFields[i].name, f[0], f[1], f[2], s.v[i][0], s.v[i][1],
            s.v[i][2]);
    }
}

void watch_camera(uint32_t obj, int point) {
    std::lock_guard<std::mutex> lock(g_watch_lock);
    Watch* w = nullptr;
    for (Watch& x : g_watch) {
        if (x.obj == obj || x.obj == 0) {
            w = &x;
            break;
        }
    }
    if (!w) return;
    const bool first = w->obj == 0;
    w->obj = obj;
    if (point == 0) w->calc++;
    Snap& s = w->ring[w->taken % kRing];
    s.calc = w->calc;
    s.point = point;
    s.cam = g_pce_camera_name.load(std::memory_order_relaxed);
    s.mask = 0;
    for (int i = 0; i < kNumFields; i++) {
        for (int k = 0; k < kFields[i].n; k++) {
            s.v[i][k] = mem::r32(obj + kFields[i].off + 4 * k);
            if ((s.v[i][k] & 0x7fffffffu) >= 0x7f800000u) s.mask |= 1u << i;
        }
    }
    w->taken++;
    const uint32_t before = w->mask;
    w->mask = s.mask;
    if (first) {
        LOG("camera probe: watching object %08x, bad %04x", obj, s.mask);
        return;
    }
    if (s.mask == before) return;
    if ((s.mask & ~before) && g_dumps < 3) {
        g_dumps++;
        LOG("camera probe: BAD VALUE on %08x, bad %04x -> %04x at %s, calc %llu; last snapshots, oldest first:", obj, before,
            s.mask, kPoints[point], (unsigned long long)s.calc);
        for (uint64_t i = w->taken > kRing ? w->taken - kRing : 0; i < w->taken; i++) log_snap(w->ring[i % kRing]);
    } else if (g_changes < 60) {
        g_changes++;
        LOG("camera probe: %08x bad %04x -> %04x at %s, calc %llu, camera '%s'", obj, before, s.mask, kPoints[point],
            (unsigned long long)s.calc, s.cam);
    }
}
}  // namespace

BOTW_HOOK(0x02c07c84) { watch_camera(c->r[3], 0); }   // f_02c07c84 entry, after stwu: r3 = camera object
BOTW_HOOK(0x02c07cd8) { watch_camera(c->r[31], 1); }  // lwz r11,232(r31): after the first virtual call
BOTW_HOOK(0x02c07cec) { watch_camera(c->r[31], 2); }  // lwz r0,3396(r31): after the second virtual call
BOTW_HOOK(0x02c08e0c) { watch_camera(c->r[31], 3); }  // li r0,0 in f_02c08de8: f_02c07c84 returned

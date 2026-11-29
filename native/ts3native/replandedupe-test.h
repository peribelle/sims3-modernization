// [RouteAsync] ReplanDedupe (replandedupe.cpp, docs/150 §13): selftest. Included by selftest.cpp after tailunlock-test.h.
// Fake route handle table, route object (follower, options, destination set with one destination, empty path list), follower
// position and a fake IC that writes a result and the route fields Route_PlanCommon resets; the [RouteSnap] change counters
// are bumped by hand. Checks: repeat bands and classes, the observe-mode equivalence counters, serving (no plan, same bytes,
// +0x1F4 bumped), and every refusal: route state, static writes, footprint writes with BlockedByPeople, result 18, world not
// quiet, age > 500 ms, start moved, goal changed, success results, no key.
static __declspec(align(16)) u8 g_rdtRoute[0x200];
static u8 g_rdtDs[0x60], g_rdtDest[0x40], g_rdtRm[16];
static DWORD g_rdtType = 16, g_rdtPlans, g_rdtPosRet = 1;
static float g_rdtPos[3] = {10, 0, 20};
static bool g_rdtNoRoute;
static u8* __fastcall RdtRoute(const void* rm, void*, DWORD handle) {
    return rm == g_rdtRm && handle == 0x25000001 && !g_rdtNoRoute ? g_rdtRoute : NULL;
}
static DWORD __fastcall RdtFollowerPos(void* route, void*, float* p, float* d, DWORD* ids) {
    assert(route == g_rdtRoute && ((uintptr_t)p & 15) == 0 && ((uintptr_t)d & 15) == 0 && ids);
    memcpy(p, g_rdtPos, 12), p[3] = 1;
    return g_rdtPosRet;
}
static u8* RdtIc(int, u8* out, DWORD handle, const float*) {
    assert(handle == 0x25000001);
    g_rdtPlans++;
    memset(out, 0, 0x48);
    *(DWORD*)out = g_rdtType;
    *(DWORD*)(out + 0x38) = 3;  // candidate count
    *(DWORD*)(out + 0x44) = g_rdtPlans;  // stale stack: not part of the answer
    *(DWORD*)(g_rdtRoute + 0xF0) = 0xFFFFFFFF;  // what PlanCommon resets
    *(float*)(g_rdtRoute + 0xA4) = 0;
    return out;
}

static u8 g_rdtLotBuf[0x60];
static u64 g_rdtLotId;
static u8* __fastcall RdtLotAt(u8*, void*, float, float) {
    if (!g_rdtLotId) return NULL;
    *(u64*)(g_rdtLotBuf + 0x48) = g_rdtLotId;
    return g_rdtLotBuf;
}

static void TestReplanDedupeCore() {
    // 1. RdLotStamps: cross-lot non-invalidation, same-lot invalidation, global & unknown-lot invalidation
    RdLotStamps st = {};
    const uint64_t lotA = 0x1000000000001111ull;
    const uint64_t lotB = 0x1000000000002222ull;
    assert(RdLotSlot64(lotA) != RdLotSlot64(lotB));
    const RdLotGen gA = RdLotGenOf(&st, lotA);
    const RdLotGen gB = RdLotGenOf(&st, lotB);
    const RdLotGen g0 = RdLotGenOf(&st, 0);
    assert(!RdLotGenStale(&st, gA.global, gA.lot, gA.slot));
    assert(!RdLotGenStale(&st, gB.global, gB.lot, gB.slot));
    // Bump lotB only: lotA stays valid, lotB is stale (2 = lot stale)
    RdLotBumpLot(&st, lotB);
    assert(RdLotGenStale(&st, gA.global, gA.lot, gA.slot) == 0);
    assert(RdLotGenStale(&st, gB.global, gB.lot, gB.slot) == 2);
    // Bump lotA: lotA is now stale (2 = lot stale)
    RdLotBumpLot(&st, lotA);
    assert(RdLotGenStale(&st, gA.global, gA.lot, gA.slot) == 2);
    // Fresh snapshot on lotA, then global bump invalidates everything (1 = global stale)
    const RdLotGen gA2 = RdLotGenOf(&st, lotA);
    assert(RdLotGenStale(&st, gA2.global, gA2.lot, gA2.slot) == 0);
    RdLotBumpGlobal(&st);
    assert(RdLotGenStale(&st, gA2.global, gA2.lot, gA2.slot) == 1);
    assert(RdLotGenStale(&st, g0.global, g0.lot, g0.slot) == 1);
    // Unknown lot bump (lotId == 0) bumps global (1 = global stale)
    const RdLotGen gA3 = RdLotGenOf(&st, lotA);
    RdLotBumpLot(&st, 0);
    assert(RdLotGenStale(&st, gA3.global, gA3.lot, gA3.slot) == 1);

    // 2. RdFailBreaker: 2-strike trip, cooldown expiry, window reset, lot/global/sver/success reset, strict household exemption
    RdFailBreaker fb = {};
    RdLotStamps st2 = {};
    const RdLotGen genA = RdLotGenOf(&st2, lotA);
    const RdFbKey keyA = {42, 0, 0xABCDEF0123456789ull, genA.slot};
    uint8_t failRes[RD_FB_RES_BYTES] = {};
    failRes[0] = 16;  // FailedBecauseNoPath
    failRes[0x38] = 7;
    uint8_t outRes[RD_FB_RES_BYTES] = {};
    uint32_t sver = 10;

    // 1st failure: does not trip
    assert(RdFbRecord(&fb, &keyA, &genA, sver, 1000, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 0);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 1200, 0, outRes) == RD_FB_PASS);
    // 2nd failure outside window (> 5000 ms): resets streak to 1, does not trip
    assert(RdFbRecord(&fb, &keyA, &genA, sver, 7000, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 0);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 7100, 0, outRes) == RD_FB_PASS);
    // 2nd consecutive failure within window: trips!
    assert(RdFbRecord(&fb, &keyA, &genA, sver, 7500, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 1);
    // 3rd failure while already open: does NOT extend openUntilMs (still expires at 7500 + 2500 = 10000)
    assert(RdFbRecord(&fb, &keyA, &genA, sver, 9000, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 2);
    // Unseen (!hhExempt): RD_FB_OPEN and exact result bytes returned
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 7600, 0, outRes) == RD_FB_OPEN);
    assert(outRes[0] == 16 && outRes[0x38] == 7);
    // Strict household exemption: hhExempt=1 NEVER returns RD_FB_OPEN
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 7600, 1, outRes) == RD_FB_EXEMPT);
    // Cross-lot bump (lotB) does NOT reset lotA's breaker
    RdLotBumpLot(&st2, lotB);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 8000, 0, outRes) == RD_FB_OPEN);
    // Still open 1 ms before expiry, expires at original openUntilMs (10000, not extended to 11500)
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 9999, 0, outRes) == RD_FB_OPEN);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 10000, 0, outRes) == RD_FB_PASS);
    // After expiry, needs 2 fresh strikes to trip again
    assert(RdFbRecord(&fb, &keyA, &genA, sver, 10100, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 0);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 10200, 0, outRes) == RD_FB_PASS);
    assert(RdFbRecord(&fb, &keyA, &genA, sver, 10300, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 1);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 10400, 0, outRes) == RD_FB_OPEN);
    // Static routing write (sver change) immediately resets breaker
    sver++;
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 10450, 0, outRes) == RD_FB_STALE_RESET);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 10451, 0, outRes) == RD_FB_PASS);
    // Trip again under new sver, then same-lot bump resets it
    assert(RdFbRecord(&fb, &keyA, &genA, sver, 10460, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 0);
    assert(RdFbRecord(&fb, &keyA, &genA, sver, 10470, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 1);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 10480, 0, outRes) == RD_FB_OPEN);
    RdLotBumpLot(&st2, lotA);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 10500, 0, outRes) == RD_FB_STALE_RESET);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 10501, 0, outRes) == RD_FB_PASS);
    // Trip again under new lotA gen, then global bump resets it
    const RdLotGen genA2 = RdLotGenOf(&st2, lotA);
    assert(RdFbRecord(&fb, &keyA, &genA2, sver, 11000, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 0);
    assert(RdFbRecord(&fb, &keyA, &genA2, sver, 11100, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 1);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 11200, 0, outRes) == RD_FB_OPEN);
    RdLotBumpGlobal(&st2);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 11300, 0, outRes) == RD_FB_STALE_RESET);
    // Trip again, then a succeeding plan immediately clears it
    const RdLotGen genA3 = RdLotGenOf(&st2, lotA);
    assert(RdFbRecord(&fb, &keyA, &genA3, sver, 12000, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 0);
    assert(RdFbRecord(&fb, &keyA, &genA3, sver, 12100, 1, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 1);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 12200, 0, outRes) == RD_FB_OPEN);
    assert(RdFbRecord(&fb, &keyA, &genA3, sver, 12300, 0, failRes, RD_FB_WINDOW_MS, RD_FB_COOLDOWN_MS) == 0);
    assert(RdFbCheck(&fb, &keyA, &st2, sver, 12400, 0, outRes) == RD_FB_PASS);
}

static void TestReplanDedupe() {
    TestReplanDedupeCore();
#ifndef REPLANDEDUPE_HOST_TEST
    static_assert(offsetof(Ts3nCounters, rdMode) == 0x38FC && offsetof(Ts3nCounters, rdReady) == 0x3900 &&
                      offsetof(Ts3nCounters, rdCalls) == 0x3904 && offsetof(Ts3nCounters, rdUs) == 0x390C &&
                      offsetof(Ts3nCounters, rdNoKey) == 0x3914 && offsetof(Ts3nCounters, rdFails) == 0x3918 &&
                      offsetof(Ts3nCounters, rdRepN) == 0x3920 && offsetof(Ts3nCounters, rdRepUs) == 0x3944 &&
                      offsetof(Ts3nCounters, rdInval) == 0x3968 && offsetof(Ts3nCounters, rdWould) == 0x3978 &&
                      offsetof(Ts3nCounters, rdWouldSame) == 0x3980 && offsetof(Ts3nCounters, rdWouldDiff) == 0x3988 &&
                      offsetof(Ts3nCounters, rdServed) == 0x3990 && offsetof(Ts3nCounters, rdServedUs) == 0x3994 &&
                      sizeof(Ts3nCounters) == 6894 * 4,
                  "counters v90 layout after v88 (docs/registry.md)");
#endif
    Ts3nCounters& k = ts3native_counters;
#ifndef REPLANDEDUPE_HOST_TEST
    assert(k.version == 912);
#endif
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    // fakes and a quiet world
    u8* const* rmSlot = g_orRmSlot;
    const OrRouteFn route0 = g_orRoute;
    const RdFollowerPosFn pos0 = g_rdFollowerPos;
    static u8* rmPtr = g_rdtRm;
    g_orRmSlot = &rmPtr;
    g_orRoute = RdtRoute;
    g_rdFollowerPos = RdtFollowerPos;
    static u8 world[0xA00], planner[0x200], wm[0x200];
    *(u8**)(world + 0x95C) = planner;
    *(u8**)(world + 0x964) = wm;
    void* const lock0 = g_rgLock;
    const LONG snReady0 = k.snReady, p4On0 = g_p4On;
    g_rgLock = world + 0x918;
    k.snReady = 5;
    g_p4On = 0;
    // route: follower 7, options, destination set with one destination (node at destination + 4), empty path list
    *(DWORD*)(g_rdtRoute + 0x40) = 7;
    *(u8**)(g_rdtRoute + 0xE0) = g_rdtRoute + 0xE0, *(u8**)(g_rdtRoute + 0xE4) = g_rdtRoute + 0xE0;
    *(u8**)(g_rdtRoute + 0x144) = g_rdtDs;
    *(u8**)(g_rdtDs + 0x18) = g_rdtDest + 4;
    *(u8**)(g_rdtDest + 4) = g_rdtDs + 0x18;
    *(float*)(g_rdtDest + 0x10) = 33;  // the goal
    memset(g_rdTab, 0, sizeof(g_rdTab));
    const Ts3nCounters b = k;
    const float pt[3] = {1, 2, 3}, ptNear[3] = {1.05f, 2, 3}, ptFar[3] = {1.2f, 2, 3};
    u8 out[0x48], first[0x48];
    auto run = [&](int kind, const float* p) { return RdRun(kind, out, 0x25000001, p, RdtIc); };
    auto fresh = [&] { for (RdEntry& e : g_rdTab) e.ms = e.ms ? e.ms - 2000 : 0; };  // every entry out of every window

    // 1. observe: a failure, then its repeat (start 5 cm away) is eligible, planned, same answer
    k.rdMode = 0;
    DWORD plans = g_rdtPlans;
    assert(run(3, pt) == out && g_rdtPlans == plans + 1 && k.rdCalls[1] == b.rdCalls[1] + 1 && k.rdFails[1] == b.rdFails[1] + 1);
    memcpy(first, out, sizeof(out));
    run(3, ptNear);
    assert(g_rdtPlans == plans + 2 && k.rdRepN[0][0] == b.rdRepN[0][0] + 1 && k.rdRepN[2][0] == b.rdRepN[2][0] + 1);
    assert(k.rdWould[0] == b.rdWould[0] + 1 && k.rdWouldSame[0] == b.rdWouldSame[0] + 1 && k.rdWouldDiff[0] == b.rdWouldDiff[0]);
    // 2. serve: no plan, the cached bytes, the IC's replan count bumped
    k.rdMode = 1;
    const DWORD cnt = *(DWORD*)(g_rdtRoute + 0x1F4);
    memset(out, 0xCC, sizeof(out));
    run(3, pt);
    assert(g_rdtPlans == plans + 2 && k.rdServed == b.rdServed + 1 && *(DWORD*)(g_rdtRoute + 0x1F4) == cnt + 1);
    assert(memcmp(out, first, 0x44) == 0 && k.rdCalls[1] == b.rdCalls[1] + 3);
    // 3. a static routing write since the plan: planned (rdInval[2]); then eligible again
    k.snIc[0]++;
    run(3, pt);
    assert(g_rdtPlans == plans + 3 && k.rdInval[2] == b.rdInval[2] + 1);
    run(3, pt);
    assert(g_rdtPlans == plans + 3 && k.rdServed == b.rdServed + 2);
    // 4. footprint writes only: served for a route not blocked by people ...
    k.snLeaf[SL_W1][0]++;
    run(3, pt);
    assert(g_rdtPlans == plans + 3 && k.rdServed == b.rdServed + 3);
    // ... planned with BlockedByPeople (the option itself changes the state: first rdInval[0], then the footprint case)
    *(DWORD*)(g_rdtRoute + 0x158 + 0x28) |= 4;
    run(3, pt);
    assert(g_rdtPlans == plans + 4 && k.rdInval[0] == b.rdInval[0] + 1);
    k.snLeaf[SL_W1][0]++;
    run(3, pt);
    assert(g_rdtPlans == plans + 5 && k.rdInval[1] == b.rdInval[1] + 1);
    *(DWORD*)(g_rdtRoute + 0x158 + 0x28) &= ~4u;
    run(3, pt);  // state changed back: planned
    assert(g_rdtPlans == plans + 6);
    // 5. a route field changed since the plan (a setter or follow): planned
    *(float*)(g_rdtRoute + 0xA4) = 5;
    run(3, pt);
    assert(g_rdtPlans == plans + 7 && k.rdInval[0] == b.rdInval[0] + 3);
    // 6. world not quiet (pending lot updates) and P4: planned, rdInval[3]
    planner[0x10E] = 1;
    run(3, pt);
    planner[0x10E] = 0;
    g_p4On = 1;
    run(3, pt);
    g_p4On = 0;
    assert(g_rdtPlans == plans + 9 && k.rdInval[3] == b.rdInval[3] + 2);
    // 7. older than 500 ms: a repeat in the 1000 ms band only, planned
    for (RdEntry& e : g_rdTab) if (e.ms) e.ms -= 600;
    const LONG r1 = k.rdRepN[1][0], r2 = k.rdRepN[2][0];
    run(3, pt);
    assert(g_rdtPlans == plans + 10 && k.rdRepN[1][0] == r1 && k.rdRepN[2][0] == r2 + 1);
    // 8. start 20 cm away, then another goal: no repeat
    const LONG reps = k.rdRepN[2][0] + k.rdRepN[2][1] + k.rdRepN[2][2];
    run(3, ptFar);
    *(float*)(g_rdtDest + 0x10) = 34;
    run(3, ptFar);
    assert(g_rdtPlans == plans + 12 && k.rdRepN[2][0] + k.rdRepN[2][1] + k.rdRepN[2][2] == reps);
    // 9. result 18 is never served
    g_rdtType = 18;
    fresh();
    run(3, pt);
    run(3, pt);
    assert(g_rdtPlans == plans + 14 && k.rdInval[3] == b.rdInval[3] + 3);
    // 10. successes repeat (class 1), never served
    g_rdtType = 1;
    fresh();
    const LONG s1 = k.rdRepN[0][1], served = k.rdServed;
    run(3, pt);
    run(3, pt);
    assert(g_rdtPlans == plans + 16 && k.rdRepN[0][1] == s1 + 1 && k.rdServed == served);
    // 11. another answer after a failure: class 2 (rdWould in observe mode counts it as a difference)
    k.rdMode = 0;
    g_rdtType = 16;
    fresh();
    run(3, pt);
    g_rdtType = 10;
    const LONG d2 = k.rdRepN[0][2];
    run(3, pt);
    assert(k.rdRepN[0][2] == d2 + 1 && k.rdWouldDiff[0] == b.rdWouldDiff[0] + 1);
    // 12. Replan: the follower position is the start; no follower position = no key, planned
    k.rdMode = 1;
    g_rdtType = 16;
    run(1, NULL);
    plans = g_rdtPlans;
    run(1, NULL);
    assert(g_rdtPlans == plans && k.rdCalls[0] == b.rdCalls[0] + 2);
    g_rdtPos[0] += 0.5f;
    run(1, NULL);
    assert(g_rdtPlans == plans + 1);
    g_rdtPosRet = 5;
    run(1, NULL);
    g_rdtPosRet = 1;
    g_rdtNoRoute = true;
    run(1, NULL);
    g_rdtNoRoute = false;
    assert(g_rdtPlans == plans + 3 && k.rdNoKey == b.rdNoKey + 2);
    // 13. Replan and ReplanFromPosition keep separate entries; no world version = never served
    k.snReady = 1;
    fresh();
    run(3, pt);
    run(3, pt);
    assert(g_rdtPlans == plans + 5 && k.rdInval[3] == b.rdInval[3] + 4);
    // 14. the follower's other entries do not leak: 4 probes, the oldest evicted
    for (DWORD f = 100; f < 100 + 3 * RD_N; f++) {
        *(DWORD*)(g_rdtRoute + 0x40) = f;
        run(3, pt);
    }
    // 15. docs/249: footprint writes only with KdExemptSeen on and scope answers: a route not known unseen is planned (kdRdHeld),
    // a route known unseen is served as before
    {
        const LONG em0 = k.kdExMode, sn0 = k.kdScopeN, held0 = k.kdRdHeld;
        *(DWORD*)(g_rdtRoute + 0x40) = 7;
        k.snReady = 5, g_rdtType = 16, k.rdMode = 1, k.kdExMode = 1, k.kdScopeN = 1;
        fresh();
        const DWORD p0 = g_rdtPlans;
        run(3, pt);  // the failure is planned and remembered
        assert(g_rdtPlans == p0 + 1);
        k.snLeaf[SL_W1][0]++;  // footprint writes only
        run(3, pt);
        assert(g_rdtPlans == p0 + 2 && k.kdRdHeld == held0 + 1);  // not known unseen: planned, held
        k.snLeaf[SL_W1][0]++;
        KdScopeSet(0x25000001, 2);  // known unseen
        run(3, pt);
        assert(g_rdtPlans == p0 + 2 && k.kdRdHeld == held0 + 1);  // served as before, no hold
        KdScopeClear(0x25000001);
        k.kdExMode = em0, k.kdScopeN = sn0;
    }
    // 16. docs/872: switches off (0) -> zero behavior change (Design A drops on any lhLotGen bump, breaker does nothing)
    {
        Ts3nReplanDedupeExt& ext = ts3native_replandedupe_ext;
        const RdLotAtFn lotAt0 = g_rdLotAt;
        const LONG lhReady0 = k.lhReady, lhGen0 = k.lhLotGen, laRdLot0 = g_laRdLot;
        const Ts3nReplanDedupeExt ext0 = ext;
        g_rdLotAt = RdtLotAt;
        g_rdtLotId = 0x1000000000001111ull;
        const u64 lotA = 0x1000000000001111ull, lotB = 0x1000000000002222ull;
        k.snReady = 5, g_rdtType = 16, k.rdMode = 1, k.lhReady = 3, g_laRdLot = 1;
        ext.perLotMode = 0, ext.fbMode = 0;
        memset(&g_rdStamps, 0, sizeof(g_rdStamps));
        memset(&g_rdFb, 0, sizeof(g_rdFb));
        *(DWORD*)(g_rdtRoute + 0x40) = 7;
        fresh();
        DWORD p0 = g_rdtPlans;
        run(3, pt);  // cached on lotA
        assert(g_rdtPlans == p0 + 1);
        k.lhLotGen++;
        RdOnLotEvent(lotB);  // perLotMode=0, fbMode=0 -> ignored by RdOnLotEvent
        assert(ext.lotBumps == ext0.lotBumps);
        run(3, pt);  // Design A drops on any lhLotGen bump -> re-planned
        assert(g_rdtPlans == p0 + 2 && ext.fbTripped == ext0.fbTripped && ext.fbWould == ext0.fbWould);

        // 17. Design B (ReplanDedupePerLot=1): cross-lot event does NOT invalidate; same-lot and global DO
        ext.perLotMode = 1;
        fresh();
        p0 = g_rdtPlans;
        const LONG hits0 = ext.perLotHits, saved0 = ext.perLotSaved, sLot0 = ext.perLotStaleLot, sGlob0 = ext.perLotStaleGlobal;
        run(3, pt);  // plan on lotA
        assert(g_rdtPlans == p0 + 1);
        k.lhLotGen++;
        RdOnLotEvent(lotB);  // unrelated lot B
        run(3, pt);  // Design B keeps lotA's row valid and serves it!
        assert(g_rdtPlans == p0 + 1 && ext.perLotHits == hits0 + 1 && ext.perLotSaved == saved0 + 1);
        k.lhLotGen++;
        RdOnLotEvent(lotA);  // same lot A -> stale!
        run(3, pt);
        assert(g_rdtPlans == p0 + 2 && ext.perLotStaleLot == sLot0 + 1);
        RdOnWorldEvent();  // world/global event -> stale!
        run(3, pt);
        assert(g_rdtPlans == p0 + 3 && ext.perLotStaleGlobal == sGlob0 + 1);

        // 18. ReplanFailBreaker=2 (serve): 2-strike unseen fast-fail, strict household exemption, lot-gen & type-18 rules
        ext.perLotMode = 1, ext.fbMode = 2, ext.fbCooldownMs = 2500, ext.fbWindowMs = 5000;
        memset(&g_rdFb, 0, sizeof(g_rdFb));
        KdScopeSet(0x25000001, 2);  // unseen
        fresh();
        p0 = g_rdtPlans;
        const LONG trip0 = ext.fbTripped, would0 = ext.fbWould, serv0 = ext.fbServed, ex0 = ext.fbExempt, rGen0 = ext.fbResetGen;
        run(3, pt);  // strike 1
        assert(g_rdtPlans == p0 + 1 && ext.fbTripped == trip0);
        fresh();  // bypass 500 ms exact dedupe so the retry reaches the circuit breaker
        run(3, pt);  // strike 2 -> trips!
        assert(g_rdtPlans == p0 + 2 && ext.fbTripped == trip0 + 1);
        fresh();
        const DWORD cnt0 = *(DWORD*)(g_rdtRoute + 0x1F4);
        memset(out, 0xCC, sizeof(out));
        run(3, pt);  // unseen retry -> fast-failed without running RdtIc!
        assert(g_rdtPlans == p0 + 2 && ext.fbWould == would0 + 1 && ext.fbServed == serv0 + 1);
        assert(*(DWORD*)out == 16 && *(DWORD*)(g_rdtRoute + 0x1F4) == cnt0 + 1);
        // Strict household exemption: household (1), unknown (0), seen NPC (3), and worker-thread unknown (t_hcJob!=0, t_hcScope==0)
        // MUST NEVER be fast-failed
        KdScopeSet(0x25000001, 1);
        fresh();
        run(3, pt);
        assert(g_rdtPlans == p0 + 3 && ext.fbExempt == ex0 + 1 && ext.fbServed == serv0 + 1);
        KdScopeClear(0x25000001);  // scope 0 = unknown
        fresh();
        run(3, pt);
        assert(g_rdtPlans == p0 + 4 && ext.fbExempt == ex0 + 2 && ext.fbServed == serv0 + 1);
        KdScopeSet(0x25000001, 3);  // seen NPC
        fresh();
        run(3, pt);
        assert(g_rdtPlans == p0 + 5 && ext.fbExempt == ex0 + 3 && ext.fbServed == serv0 + 1);
        // Worker thread (t_hcJob != 0) with t_hcScope == 0 MUST stay exempt even when sim-thread KdScopeSet(handle, 2) is set!
        {
            const LONG job0 = t_hcJob, sc0 = t_hcScope;
            KdScopeSet(0x25000001, 2);
            t_hcJob = 1, t_hcScope = 0;
            fresh();
            run(3, pt);
            assert(g_rdtPlans == p0 + 6 && ext.fbExempt == ex0 + 4 && ext.fbServed == serv0 + 1);
            t_hcJob = job0, t_hcScope = sc0;
        }
        // Safety gates: world not quiet, P4 active, or Route not in safe post-failure state -> MUST NOT fast-fail
        KdScopeSet(0x25000001, 2);
        planner[0x10E] = 1;
        fresh(); run(3, pt);
        planner[0x10E] = 0;
        assert(g_rdtPlans == p0 + 7 && ext.fbServed == serv0 + 1);
        g_p4On = 1;
        fresh(); run(3, pt);
        g_p4On = 0;
        assert(g_rdtPlans == p0 + 8 && ext.fbServed == serv0 + 1);
        *(DWORD*)(g_rdtRoute + 0xF0) = 0;  // valid path index (not post-failure)
        fresh(); run(3, pt);
        assert(g_rdtPlans == p0 + 9 && ext.fbServed == serv0 + 1);
        // Static routing write (sver change) resets breaker immediately
        k.snIc[0]++;
        fresh(); run(3, pt);  // stale-reset, runs vanilla plan (strike 1 under new sver)
        assert(g_rdtPlans == p0 + 10 && ext.fbResetGen == rGen0 + 1 && ext.fbServed == serv0 + 1);
        // Re-trip under new sver, then same-lot bump resets breaker immediately
        fresh(); run(3, pt);  // strike 2 -> trips again
        assert(g_rdtPlans == p0 + 11);
        RdOnLotEvent(lotA);
        fresh();
        run(3, pt);  // stale-reset, runs vanilla plan (strike 1 under new gen)
        assert(g_rdtPlans == p0 + 12 && ext.fbResetGen == rGen0 + 2 && ext.fbServed == serv0 + 1);
        // Exempt Sims failing twice MUST NOT record or trip the breaker
        memset(&g_rdFb, 0, sizeof(g_rdFb));
        KdScopeSet(0x25000001, 1);  // household
        const LONG tripEx = ext.fbTripped;
        fresh(); run(3, pt);
        fresh(); run(3, pt);
        assert(ext.fbTripped == tripEx);
        // Result type 18 (FailedBecauseDestinationPortalLocked) never trips breaker
        KdScopeSet(0x25000001, 2);
        memset(&g_rdFb, 0, sizeof(g_rdFb));
        g_rdtType = 18;
        const LONG trip18 = ext.fbTripped;
        fresh(); run(3, pt);
        fresh(); run(3, pt);
        fresh(); run(3, pt);
        assert(ext.fbTripped == trip18);
        g_rdtType = 16;

        // 19. ReplanFailBreaker=1 (shadow): records fbWould, fbAgree (vanilla fails), fbDisagree (vanilla succeeds + clears)
        ext.fbMode = 1;
        memset(&g_rdFb, 0, sizeof(g_rdFb));
        KdScopeSet(0x25000001, 2);
        const LONG ag0 = ext.fbAgree, dis0 = ext.fbDisagree, rSuc0 = ext.fbResetSuccess, wSh0 = ext.fbWould, sSh0 = ext.fbServed;
        p0 = g_rdtPlans;
        fresh(); run(3, pt);  // strike 1
        fresh(); run(3, pt);  // strike 2 -> trips
        assert(g_rdtPlans == p0 + 2);
        fresh(); run(3, pt);  // shadow hit, vanilla also fails -> fbWould++, fbAgree++, NOT served
        assert(g_rdtPlans == p0 + 3 && ext.fbWould == wSh0 + 1 && ext.fbAgree == ag0 + 1 && ext.fbServed == sSh0);
        g_rdtType = 1;  // vanilla succeeds!
        fresh(); run(3, pt);  // shadow hit, vanilla succeeds -> fbWould++, fbDisagree++, fbResetSuccess++
        assert(g_rdtPlans == p0 + 4 && ext.fbWould == wSh0 + 2 && ext.fbDisagree == dis0 + 1 && ext.fbResetSuccess == rSuc0 + 1);
        g_rdtType = 16;
        fresh(); run(3, pt);  // breaker was cleared by success -> no fbWould
        assert(g_rdtPlans == p0 + 5 && ext.fbWould == wSh0 + 2);

        // Restore
        KdScopeClear(0x25000001);
        g_rdLotAt = lotAt0;
        g_rdtLotId = 0;
        k.lhReady = lhReady0, k.lhLotGen = lhGen0, g_laRdLot = laRdLot0;
        memset(&g_rdStamps, 0, sizeof(g_rdStamps));
        memset(&g_rdFb, 0, sizeof(g_rdFb));
        ext = ext0;
    }
    printf("ReplanDedupe: v90 counters; repeats by band and class, observe check (would/same/diff), served bytes and +0x1F4, "
           "refusals (state, static writes, footprints with BlockedByPeople, 18, not quiet, P4, age, start, goal, success, no key, "
           "no version), Design B per-lot invalidation & unseen fail breaker ok\n");
    *(DWORD*)(g_rdtRoute + 0x40) = 7;
    k.snReady = snReady0;
    g_p4On = p4On0;
    g_rgLock = lock0;
    g_orRmSlot = rmSlot;
    g_orRoute = route0;
    g_rdFollowerPos = pos0;
    k.rdMode = 0;
}

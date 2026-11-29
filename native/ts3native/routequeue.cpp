// docs/874: [RouteAsync] PriorityLanes + PriorityBurst (routequeue-core.h wrapper).
// Included by ts3native.cpp and routequeue-host-test.cpp (Linux 32-bit freestanding test).
//
// Modes ([RouteAsync] PriorityLanes, default 0):
//   0 = off: vanilla order in ServeAsync (zero overhead, zero behavior change).
//   1 = shadow: ServeAsync runs vanilla selection (including PlayerFirst) untouched while observing wouldPromote/wouldPrune.
//   2 = active: 3 priority lanes (HIGH: household/selected/unknown/PlayerFirst, NORMAL: seen NPC,
//       LOW: unseen NPC) with fair aging (PriorityBurst, default 4) and canceled-head pruning before lock acquisition.
#include "routequeue-core.h"

struct RouteQueueCounters {
    volatile LONG mode;           // +0x00: 0 off, 1 shadow, 2 active
    LONG ready;                   // +0x04: 1 = initialized
    LONG maxBurst;                // +0x08: [RouteAsync] PriorityBurst (1-64, default 4)
    LONG enqueued[RQ_LANES];      // +0x0C: enqueued per lane (HIGH, NORMAL, LOW)
    LONG dequeued[RQ_LANES];      // +0x18: dequeued per lane
    LONG fullDrops[RQ_LANES];     // +0x24: fixed-ring full fallbacks per lane
    LONG promoted;                // +0x30: active HIGH jobs served ahead of older NORMAL/LOW
    LONG aged;                    // +0x34: active lower-lane jobs served via fair aging
    LONG pruned[RQ_LANES];        // +0x38: active canceled heads pruned before lock
    LONG canceledMarks;           // +0x44: RqMarkCanceled matches
    LONG wouldPromote;            // +0x48: shadow NORMAL/LOW picks with live HIGH waiting
    LONG wouldPrune;              // +0x4C: shadow canceled heads observed
    LONG highWater[RQ_LANES];     // +0x50: max concurrent depth per lane
    LONG totalHighWater;          // +0x5C: max total queued depth
};
extern "C" __declspec(dllexport) RouteQueueCounters ts3native_routequeue = {};

static RqQueue g_rq;
#ifndef ROUTEQUEUE_HOST_TEST
static SRWLOCK g_rqLock = SRWLOCK_INIT;
static inline void RqLock() { AcquireSRWLockExclusive(&g_rqLock); }
static inline void RqUnlock() { ReleaseSRWLockExclusive(&g_rqLock); }
#else
static inline void RqLock() {}
static inline void RqUnlock() {}
#endif

static void RqSyncCountersLocked() {
    RouteQueueCounters& c = ts3native_routequeue;
    for (int i = 0; i < RQ_LANES; i++) {
        c.enqueued[i] = (LONG)g_rq.stats.enqueued[i];
        c.dequeued[i] = (LONG)g_rq.stats.dequeued[i];
        c.fullDrops[i] = (LONG)g_rq.stats.fullDrops[i];
        c.pruned[i] = (LONG)g_rq.stats.pruned[i];
        c.highWater[i] = (LONG)g_rq.stats.highWater[i];
    }
    c.promoted = (LONG)g_rq.stats.promoted;
    c.aged = (LONG)g_rq.stats.aged;
    c.canceledMarks = (LONG)g_rq.stats.canceledMarks;
    c.wouldPromote = (LONG)g_rq.stats.wouldPromote;
    c.wouldPrune = (LONG)g_rq.stats.wouldPrune;
    c.totalHighWater = (LONG)g_rq.stats.totalHighWater;
}

// Sync mode / maxBurst from ts3native_routequeue under RqLock(); clear lanes on any runtime mode transition.
static int32_t RqSyncConfigLocked() {
    const int32_t wantMode = RqClampMode((int32_t)ts3native_routequeue.mode);
    if (wantMode != g_rq.mode) {
        RqClearLanes(&g_rq);
        g_rq.mode = wantMode;
    }
    g_rq.maxBurst = RqClampBurst((int32_t)ts3native_routequeue.maxBurst);
    return g_rq.mode;
}

static void RqResetState(int32_t mode, int32_t maxBurst) {
    RqLock();
    RqInit(&g_rq, mode, maxBurst);
    ts3native_routequeue.mode = g_rq.mode;
    ts3native_routequeue.maxBurst = (LONG)g_rq.maxBurst;
    ts3native_routequeue.ready = 1;
    RqSyncCountersLocked();
    RqUnlock();
}

static void RqClear() {
    if (!ts3native_routequeue.ready) return;
    RqLock();
    RqClearLanes(&g_rq);
    RqUnlock();
}

static void ApplyRouteQueue(const wchar_t* ini) {
    const LONG mode = Clamp(GetPrivateProfileIntW(L"RouteAsync", L"PriorityLanes", 0, ini), 0, 2);
    const LONG burst = Clamp(GetPrivateProfileIntW(L"RouteAsync", L"PriorityBurst", RQ_DEFAULT_BURST, ini), RQ_MIN_BURST, RQ_MAX_BURST);
    RqResetState((int32_t)mode, (int32_t)burst);
    if (mode == RQ_MODE_OFF) {
        Log("route queue: PriorityLanes=0 (off, vanilla order)");
    } else {
        Log("OK   route queue (docs/874): PriorityLanes=%ld (%s), PriorityBurst=%ld", mode,
            mode == RQ_MODE_ACTIVE ? "active: 3 lanes + fair aging + canceled-head pruning" : "shadow: vanilla order + observe", burst);
    }
}

static bool RqOnEnqueue(DWORD handle, DWORD seq, int slot, LONG kdScope, LONG pf) {
    if (!ts3native_routequeue.ready) return false;
    if (ts3native_routequeue.mode == RQ_MODE_OFF) {
        if (g_rq.mode != RQ_MODE_OFF) { RqLock(); RqSyncConfigLocked(); RqUnlock(); }
        return false;
    }
    const int lane = RqLaneFor((int32_t)kdScope, (int32_t)pf, false);
    RqLock();
    bool ok = false;
    if (RqSyncConfigLocked() != RQ_MODE_OFF) {
        ok = RqPush(&g_rq, (uint32_t)handle, (uint32_t)seq, (int32_t)slot, lane);
        RqSyncCountersLocked();
    }
    RqUnlock();
    return ok;
}

static DWORD RqOnCancel(DWORD handle, DWORD seq) {
    if (!ts3native_routequeue.ready) return 0;
    if (ts3native_routequeue.mode == RQ_MODE_OFF) {
        if (g_rq.mode != RQ_MODE_OFF) { RqLock(); RqSyncConfigLocked(); RqUnlock(); }
        return 0;
    }
    RqLock();
    DWORD n = 0;
    if (RqSyncConfigLocked() != RQ_MODE_OFF) {
        n = (DWORD)RqMarkCanceled(&g_rq, (uint32_t)handle, (uint32_t)seq);
        RqSyncCountersLocked();
    }
    RqUnlock();
    return n;
}

static bool RqPickNext(RqCancelFn isCanceled, void* ctx, RqEntry* out) {
    if (!ts3native_routequeue.ready) return false;
    if (ts3native_routequeue.mode == RQ_MODE_OFF) {
        if (g_rq.mode != RQ_MODE_OFF) { RqLock(); RqSyncConfigLocked(); RqUnlock(); }
        return false;
    }
    RqLock();
    bool ok = false;
    if (RqSyncConfigLocked() != RQ_MODE_OFF) {
        ok = RqPop(&g_rq, isCanceled, ctx, out);
        RqSyncCountersLocked();
    }
    RqUnlock();
    return ok;
}

#ifndef ROUTEQUEUE_HOST_TEST
// Sim side (JobQueue): push into g_rq and publish J_QUEUED under RqLock() so ServeAsync() cannot claim the job
// before enqueue or pop it from g_rq before state == J_QUEUED. Zero lock overhead when PriorityLanes=0.
static void RqEnqueueAndPublish(AsyncJob* j) {
    if (!ts3native_routequeue.ready || (ts3native_routequeue.mode == RQ_MODE_OFF && g_rq.mode == RQ_MODE_OFF)) {
        InterlockedExchange(&j->state, J_QUEUED);
        return;
    }
    const int lane = RqLaneFor((int32_t)j->kdScope, (int32_t)j->pf, false);
    RqLock();
    if (RqSyncConfigLocked() != RQ_MODE_OFF) {
        RqPush(&g_rq, (uint32_t)j->handle, (uint32_t)j->seq, (int32_t)(j - g_jobs), lane);
        RqSyncCountersLocked();
    }
    InterlockedExchange(&j->state, J_QUEUED);
    RqUnlock();
}

static int RqJobCanceledCb(const RqEntry* e, void*) {
    if (!e || e->slot < 0 || e->slot >= kJobs) return 1;
    const AsyncJob* const j = &g_jobs[e->slot];
    return (j->state == J_QUEUED && j->handle == (DWORD)e->handle && j->seq == (DWORD)e->seq) ? 0 : 1;
}

// Worker side (ServeAsync): pick the next live J_QUEUED AsyncJob via priority lanes when PriorityLanes=2 (active).
// Returns NULL in off/shadow mode (preserving vanilla PfBefore/PlayerFirst) or when the ring is empty (fallback scan).
static AsyncJob* RqPickAsyncJob() {
    if (!ts3native_routequeue.ready) return NULL;
    const int32_t wantMode = RqClampMode((int32_t)ts3native_routequeue.mode);
    if (wantMode != RQ_MODE_ACTIVE) {
        if (g_rq.mode != wantMode) { RqLock(); RqSyncConfigLocked(); RqUnlock(); }
        return NULL;
    }
    RqEntry e;
    while (RqPickNext(RqJobCanceledCb, NULL, &e)) {
        if (e.slot >= 0 && e.slot < kJobs) {
            AsyncJob* const j = &g_jobs[e.slot];
            if (j->state == J_QUEUED && j->handle == (DWORD)e.handle && j->seq == (DWORD)e.seq) return j;
        }
    }
    return NULL;
}

// Worker side (ServeAsync): shadow-mode observer (PriorityLanes=1). Never alters ServeAsync's vanilla selection;
// observes the vanilla-picked job (or drains remaining canceled heads when j == NULL) against g_rq.
static void RqShadowObserve(const AsyncJob* j) {
    if (!ts3native_routequeue.ready) return;
    if (ts3native_routequeue.mode != RQ_MODE_SHADOW) {
        if (g_rq.mode == RQ_MODE_SHADOW) { RqLock(); RqSyncConfigLocked(); RqUnlock(); }
        return;
    }
    RqLock();
    if (RqSyncConfigLocked() == RQ_MODE_SHADOW) {
        RqObservePick(&g_rq, j ? (uint32_t)j->handle : 0u, j ? (uint32_t)j->seq : 0u,
                      j ? (int32_t)(j - g_jobs) : -1, RqJobCanceledCb, NULL);
        RqSyncCountersLocked();
    }
    RqUnlock();
}
#endif  // ROUTEQUEUE_HOST_TEST

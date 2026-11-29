// docs/874: pure-logic 3-lane priority queue with fair aging and canceled-head pruning for [RouteAsync] PriorityLanes.
// Zero Windows headers, zero game headers, zero dynamic allocation: fixed-capacity ring buffers per lane (RQ_CAP = 256).
// Included by routequeue.cpp, selftest.cpp, and routequeue-host-test.cpp (32-bit freestanding Linux host test).
#ifndef ROUTEQUEUE_CORE_H
#define ROUTEQUEUE_CORE_H

#include <stdint.h>

enum { RQ_LANE_HIGH = 0, RQ_LANE_NORMAL = 1, RQ_LANE_LOW = 2, RQ_LANES = 3 };
enum { RQ_MODE_OFF = 0, RQ_MODE_SHADOW = 1, RQ_MODE_ACTIVE = 2 };
enum { RQ_CAP = 256, RQ_MASK = RQ_CAP - 1 };
enum { RQ_DEFAULT_BURST = 4, RQ_MIN_BURST = 1, RQ_MAX_BURST = 64 };
enum { RQ_ENTRY_LIVE = 0, RQ_ENTRY_CANCELED = 1, RQ_ENTRY_CONSUMED = 2 };

struct RqEntry {
    uint32_t handle;
    uint32_t seq;
    int32_t  slot;      // caller payload (e.g. g_jobs[] index, or -1)
    uint8_t  lane;
    uint8_t  canceled;  // RQ_ENTRY_LIVE (0), RQ_ENTRY_CANCELED (1), RQ_ENTRY_CONSUMED (2, shadow observe)
    uint8_t  pad[2];
};

// Optional callback for canceled-head pruning before lock acquisition.
// Receives the full RqEntry (handle, seq, slot) so callers can verify slot state in O(1) without ABA.
// Returns non-zero if `entry` is known dead/canceled. Never drops RQ_LANE_HIGH entries unless explicitly marked via RqMarkCanceled.
typedef int (*RqCancelFn)(const RqEntry* entry, void* ctx);

struct RqRing {
    RqEntry  buf[RQ_CAP];
    uint32_t head;
    uint32_t tail;
    uint32_t count;
};

struct RqStats {
    uint32_t enqueued[RQ_LANES];
    uint32_t dequeued[RQ_LANES];
    uint32_t fullDrops[RQ_LANES];
    uint32_t promoted;           // active: HIGH popped ahead of an older NORMAL or LOW entry
    uint32_t aged;               // active: lower lane popped due to highBurst/normalBurst >= maxBurst
    uint32_t pruned[RQ_LANES];   // active: canceled heads dropped before lock acquisition
    uint32_t canceledMarks;      // RqMarkCanceled matches
    uint32_t wouldPromote;       // shadow: NORMAL/LOW picked while a live HIGH entry was queued
    uint32_t wouldPrune;         // shadow: canceled head observed
    uint32_t highWater[RQ_LANES];
    uint32_t totalHighWater;
};

struct RqQueue {
    RqRing   lanes[RQ_LANES];
    int32_t  mode;         // RQ_MODE_OFF (0), RQ_MODE_SHADOW (1), RQ_MODE_ACTIVE (2)
    uint32_t maxBurst;     // max consecutive HIGH (or NORMAL) dequeues before serving a lower lane
    uint32_t highBurst;    // consecutive HIGH dequeues since last NORMAL/LOW dequeue
    uint32_t normalBurst;  // consecutive NORMAL dequeues since last LOW dequeue
    RqStats  stats;
};

// Map a [RouteAsync] job to one of the 3 priority lanes.
// kdScope: 0 = unknown, 1 = household / selected / camera-visible, 2 = unseen NPC, 3 = seen NPC.
// hhExempt = true and playerFirst != 0 ALWAYS map to RQ_LANE_HIGH.
static inline int RqLaneFor(int32_t kdScope, int32_t playerFirst, bool hhExempt) {
    if (hhExempt || playerFirst != 0 || kdScope == 0 || kdScope == 1) return RQ_LANE_HIGH;
    if (kdScope == 3) return RQ_LANE_NORMAL;
    return RQ_LANE_LOW;
}

static inline uint32_t RqClampBurst(int32_t burst) {
    if (burst < RQ_MIN_BURST) return RQ_MIN_BURST;
    if (burst > RQ_MAX_BURST) return RQ_MAX_BURST;
    return (uint32_t)burst;
}

static inline int32_t RqClampMode(int32_t mode) {
    if (mode < RQ_MODE_OFF) return RQ_MODE_OFF;
    if (mode > RQ_MODE_ACTIVE) return RQ_MODE_ACTIVE;
    return mode;
}

static inline void RqZero(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    for (uint32_t i = 0; i < n; i++) b[i] = 0;
}

static inline void RqInit(RqQueue* q, int32_t mode, int32_t maxBurst) {
    RqZero(q, (uint32_t)sizeof(*q));
    q->mode = RqClampMode(mode);
    q->maxBurst = RqClampBurst(maxBurst);
}

// Clear all queued entries and aging burst counters while preserving mode, maxBurst, and cumulative stats.
static inline void RqClearLanes(RqQueue* q) {
    for (int l = 0; l < RQ_LANES; l++) {
        q->lanes[l].head = 0;
        q->lanes[l].tail = 0;
        q->lanes[l].count = 0;
    }
    q->highBurst = 0;
    q->normalBurst = 0;
}

static inline uint32_t RqTotalCount(const RqQueue* q) {
    return q->lanes[0].count + q->lanes[1].count + q->lanes[2].count;
}

static inline bool RqSeqOlder(uint32_t a, uint32_t b) {
    return (int32_t)(a - b) < 0;
}

// Push a job into `lane` (clamped to [0, RQ_LANES - 1]).
// Returns false if that lane's fixed ring buffer is full (caller falls back to vanilla scan).
static inline bool RqPush(RqQueue* q, uint32_t handle, uint32_t seq, int32_t slot, int lane) {
    if (lane < 0 || lane >= RQ_LANES) lane = RQ_LANE_HIGH;
    RqRing* r = &q->lanes[lane];
    if (r->count >= RQ_CAP) {
        q->stats.fullDrops[lane]++;
        return false;
    }
    RqEntry* e = &r->buf[r->tail];
    e->handle = handle;
    e->seq = seq;
    e->slot = slot;
    e->lane = (uint8_t)lane;
    e->canceled = RQ_ENTRY_LIVE;
    e->pad[0] = e->pad[1] = 0;
    r->tail = (r->tail + 1u) & RQ_MASK;
    r->count++;
    q->stats.enqueued[lane]++;
    if (r->count > q->stats.highWater[lane]) q->stats.highWater[lane] = r->count;
    const uint32_t tot = RqTotalCount(q);
    if (tot > q->stats.totalHighWater) q->stats.totalHighWater = tot;
    return true;
}

static inline RqEntry RqRingPop(RqRing* r) {
    const RqEntry e = r->buf[r->head];
    r->head = (r->head + 1u) & RQ_MASK;
    r->count--;
    return e;
}

// Explicitly mark any live queued entry matching `handle` (and `seq`, when non-zero) as canceled.
// Returns the number of matching entries marked.
static inline uint32_t RqMarkCanceled(RqQueue* q, uint32_t handle, uint32_t seq = 0) {
    if (!handle) return 0;
    uint32_t marked = 0;
    for (int l = 0; l < RQ_LANES; l++) {
        RqRing* r = &q->lanes[l];
        for (uint32_t i = 0; i < r->count; i++) {
            RqEntry* e = &r->buf[(r->head + i) & RQ_MASK];
            if (e->handle == handle && (seq == 0 || e->seq == seq) && e->canceled == RQ_ENTRY_LIVE) {
                e->canceled = RQ_ENTRY_CANCELED;
                marked++;
            }
        }
    }
    q->stats.canceledMarks += marked;
    return marked;
}

static inline bool RqHasLiveHigh(const RqQueue* q) {
    const RqRing* r = &q->lanes[RQ_LANE_HIGH];
    for (uint32_t i = 0; i < r->count; i++) {
        if (r->buf[(r->head + i) & RQ_MASK].canceled == RQ_ENTRY_LIVE) return true;
    }
    return false;
}

// Drop canceled heads from the front of each lane before acquiring any routing lock.
// RQ_LANE_HIGH is ONLY pruned when explicitly marked canceled via RqMarkCanceled (never by `isCanceled` alone).
// RQ_LANE_NORMAL and RQ_LANE_LOW are pruned when explicitly marked OR when `isCanceled(entry, ctx)` returns non-zero.
static inline uint32_t RqPruneHeads(RqQueue* q, RqCancelFn isCanceled, void* ctx) {
    uint32_t dropped = 0;
    for (int l = 0; l < RQ_LANES; l++) {
        RqRing* r = &q->lanes[l];
        while (r->count > 0) {
            const RqEntry* e = &r->buf[r->head];
            if (e->canceled == RQ_ENTRY_CONSUMED) {
                RqRingPop(r);
                continue;
            }
            const bool dead = (e->canceled == RQ_ENTRY_CANCELED) || (l != RQ_LANE_HIGH && isCanceled && isCanceled(e, ctx) != 0);
            if (!dead) break;
            RqRingPop(r);
            q->stats.pruned[l]++;
            dropped++;
        }
    }
    return dropped;
}

// Pick the lane whose head has the oldest `seq` (global FIFO across all 3 lanes). Returns -1 if empty.
static inline int RqOldestLane(const RqQueue* q) {
    int best = -1;
    uint32_t bestSeq = 0;
    for (int l = 0; l < RQ_LANES; l++) {
        if (q->lanes[l].count == 0) continue;
        const uint32_t s = q->lanes[l].buf[q->lanes[l].head].seq;
        if (best < 0 || RqSeqOlder(s, bestSeq)) {
            best = l;
            bestSeq = s;
        }
    }
    return best;
}

// Shadow-mode observer for ServeAsync(): does NOT alter vanilla selection (including PlayerFirst).
// Drains canceled heads (counting wouldPrune), marks/drains the vanilla-picked (handle, seq, slot) entry,
// and increments wouldPromote if a NORMAL/LOW job was picked while a live HIGH entry was queued.
// When `handle == 0` (idle drain), only drains any remaining consumed/canceled heads.
static inline void RqObservePick(RqQueue* q, uint32_t handle, uint32_t seq, int32_t slot, RqCancelFn isCanceled, void* ctx) {
    for (int l = 0; l < RQ_LANES; l++) {
        RqRing* r = &q->lanes[l];
        while (r->count > 0) {
            const RqEntry* e = &r->buf[r->head];
            if (e->canceled == RQ_ENTRY_CONSUMED) {
                RqRingPop(r);
                continue;
            }
            if (handle != 0 && e->handle == handle && e->seq == seq && e->slot == slot) break;
            const bool dead = (e->canceled == RQ_ENTRY_CANCELED) || (l != RQ_LANE_HIGH && isCanceled && isCanceled(e, ctx) != 0);
            if (!dead) break;
            RqRingPop(r);
            q->stats.wouldPrune++;
        }
    }
    if (!handle) return;

    for (int l = 0; l < RQ_LANES; l++) {
        RqRing* r = &q->lanes[l];
        for (uint32_t i = 0; i < r->count; i++) {
            RqEntry* e = &r->buf[(r->head + i) & RQ_MASK];
            if (e->canceled != RQ_ENTRY_CONSUMED && e->handle == handle && e->seq == seq && e->slot == slot) {
                const bool dead = (e->canceled == RQ_ENTRY_CANCELED) || (l != RQ_LANE_HIGH && isCanceled && isCanceled(e, ctx) != 0);
                if (dead) q->stats.wouldPrune++;
                e->canceled = RQ_ENTRY_CONSUMED;
                while (r->count > 0 && r->buf[r->head].canceled == RQ_ENTRY_CONSUMED) RqRingPop(r);
                q->stats.dequeued[l]++;
                if (l != RQ_LANE_HIGH && RqHasLiveHigh(q)) q->stats.wouldPromote++;
                return;
            }
        }
    }
}

// Pop the next job according to q->mode:
// - RQ_MODE_OFF (0): strict FIFO by seq, no pruning, no promotion, no aging, no shadow counters.
// - RQ_MODE_SHADOW (1): strict FIFO by seq, records wouldPromote (live HIGH queued behind popped NORMAL/LOW) and wouldPrune.
// - RQ_MODE_ACTIVE (2): prune canceled heads first, then serve HIGH with fair aging (after maxBurst consecutive HIGH pops
//   while NORMAL or LOW is non-empty, serve 1 from NORMAL else LOW; and after maxBurst consecutive NORMAL pops while LOW
//   is non-empty, serve 1 from LOW so sustained NORMAL traffic cannot starve LOW either).
static inline bool RqPop(RqQueue* q, RqCancelFn isCanceled, void* ctx, RqEntry* out) {
    if (q->mode == RQ_MODE_OFF) {
        const int best = RqOldestLane(q);
        if (best < 0) return false;
        const RqEntry e = RqRingPop(&q->lanes[best]);
        q->stats.dequeued[best]++;
        if (out) *out = e;
        return true;
    }

    if (q->mode == RQ_MODE_SHADOW) {
        for (int l = 0; l < RQ_LANES; l++) {
            RqRing* r = &q->lanes[l];
            while (r->count > 0 && r->buf[r->head].canceled == RQ_ENTRY_CONSUMED) RqRingPop(r);
        }
        const int best = RqOldestLane(q);
        if (best < 0) return false;
        const RqEntry e = RqRingPop(&q->lanes[best]);
        if (best != RQ_LANE_HIGH && RqHasLiveHigh(q)) q->stats.wouldPromote++;
        const bool dead = (e.canceled == RQ_ENTRY_CANCELED) || (best != RQ_LANE_HIGH && isCanceled && isCanceled(&e, ctx) != 0);
        if (dead) q->stats.wouldPrune++;
        q->stats.dequeued[best]++;
        if (out) *out = e;
        return true;
    }

    // RQ_MODE_ACTIVE
    RqPruneHeads(q, isCanceled, ctx);
    const bool hasH = q->lanes[RQ_LANE_HIGH].count > 0;
    const bool hasN = q->lanes[RQ_LANE_NORMAL].count > 0;
    const bool hasL = q->lanes[RQ_LANE_LOW].count > 0;
    if (!hasH && !hasN && !hasL) return false;

    int pick = -1;
    if (hasH) {
        if (q->highBurst >= q->maxBurst && (hasN || hasL)) {
            if (hasN && (!hasL || q->normalBurst < q->maxBurst)) {
                pick = RQ_LANE_NORMAL;
                q->normalBurst++;
            } else {
                pick = RQ_LANE_LOW;
                q->normalBurst = 0;
            }
            q->highBurst = 0;
            q->stats.aged++;
        } else {
            pick = RQ_LANE_HIGH;
            const uint32_t hSeq = q->lanes[RQ_LANE_HIGH].buf[q->lanes[RQ_LANE_HIGH].head].seq;
            const bool olderN = hasN && RqSeqOlder(q->lanes[RQ_LANE_NORMAL].buf[q->lanes[RQ_LANE_NORMAL].head].seq, hSeq);
            const bool olderL = hasL && RqSeqOlder(q->lanes[RQ_LANE_LOW].buf[q->lanes[RQ_LANE_LOW].head].seq, hSeq);
            if (olderN || olderL) q->stats.promoted++;
            q->highBurst++;
        }
    } else if (hasN) {
        if (hasL && q->normalBurst >= q->maxBurst) {
            pick = RQ_LANE_LOW;
            q->normalBurst = 0;
            q->stats.aged++;
        } else {
            pick = RQ_LANE_NORMAL;
            q->normalBurst++;
        }
        q->highBurst = 0;
    } else {
        pick = RQ_LANE_LOW;
        q->highBurst = 0;
        q->normalBurst = 0;
    }

    const RqEntry e = RqRingPop(&q->lanes[pick]);
    q->stats.dequeued[pick]++;
    if (out) *out = e;
    return true;
}

#endif  // ROUTEQUEUE_CORE_H

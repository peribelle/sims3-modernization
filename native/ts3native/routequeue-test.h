// docs/874: TestRouteQueue ([RouteAsync] PriorityLanes, routequeue.cpp + routequeue-core.h).
// Included by selftest.cpp and, as is, by routequeue-host-test.cpp (32-bit freestanding Linux host test).
#ifndef ROUTEQUEUE_TEST_H
#define ROUTEQUEUE_TEST_H

struct RqTestCancelSet {
    uint32_t handles[16];
    uint32_t seqs[16];  // 0 = match any seq for handles[i]; non-zero = require exact (handle, seq)
    int32_t  slots[16]; // -1 = match any slot; >= 0 = require exact slot
    int n;
};

static int RqTestIsCanceled(const RqEntry* e, void* ctx) {
    const RqTestCancelSet* s = (const RqTestCancelSet*)ctx;
    if (!s || !e) return 0;
    for (int i = 0; i < s->n; i++) {
        if (s->handles[i] == e->handle &&
            (s->seqs[i] == 0 || s->seqs[i] == e->seq) &&
            (s->slots[i] < 0 || s->slots[i] == e->slot)) {
            return 1;
        }
    }
    return 0;
}

static void TestRouteQueue() {
    // Save and restore global wrapper state via memcpy (avoids MSVC C5220 on volatile LONG mode).
    static RouteQueueCounters savedCounters;
    static RqQueue savedQueue;
    memcpy(&savedCounters, (const void*)&ts3native_routequeue, sizeof(savedCounters));
    savedQueue = g_rq;

    // 1. Lane classification: household / selected / unknown / HhExempt / PlayerFirst -> HIGH; seen NPC -> NORMAL; unseen NPC -> LOW
    assert(RqLaneFor(0, 0, false) == RQ_LANE_HIGH);
    assert(RqLaneFor(1, 0, false) == RQ_LANE_HIGH);
    assert(RqLaneFor(3, 0, false) == RQ_LANE_NORMAL);
    assert(RqLaneFor(2, 0, false) == RQ_LANE_LOW);
    assert(RqLaneFor(2, 1, false) == RQ_LANE_HIGH);  // PlayerFirst promotes unseen NPC to HIGH
    assert(RqLaneFor(3, 1, false) == RQ_LANE_HIGH);  // PlayerFirst promotes seen NPC to HIGH
    assert(RqLaneFor(2, 0, true) == RQ_LANE_HIGH);   // HhExempt ALWAYS maps to HIGH
    assert(RqLaneFor(3, 0, true) == RQ_LANE_HIGH);   // HhExempt ALWAYS maps to HIGH

    // Clamp helpers
    assert(RqClampBurst(0) == RQ_MIN_BURST && RqClampBurst(-5) == RQ_MIN_BURST && RqClampBurst(999) == RQ_MAX_BURST && RqClampBurst(4) == 4);
    assert(RqClampMode(-1) == RQ_MODE_OFF && RqClampMode(99) == RQ_MODE_ACTIVE && RqClampMode(1) == RQ_MODE_SHADOW);

    static RqQueue q;
    RqEntry e;

    // 2. Strict FIFO within each lane + High > Normal > Low promotion (active mode)
    RqInit(&q, RQ_MODE_ACTIVE, 4);
    assert(RqPush(&q, 0x101, 1, 0, RQ_LANE_LOW));
    assert(RqPush(&q, 0x102, 2, 1, RQ_LANE_LOW));
    assert(RqPush(&q, 0x201, 3, 2, RQ_LANE_NORMAL));
    assert(RqPush(&q, 0x202, 4, 3, RQ_LANE_NORMAL));
    assert(RqPush(&q, 0x301, 5, 4, RQ_LANE_HIGH));
    assert(RqPush(&q, 0x302, 6, 5, RQ_LANE_HIGH));
    assert(RqTotalCount(&q) == 6 && q.stats.totalHighWater == 6);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x301 && e.slot == 4 && e.lane == RQ_LANE_HIGH);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x302 && e.slot == 5 && e.lane == RQ_LANE_HIGH);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x201 && e.slot == 2 && e.lane == RQ_LANE_NORMAL);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x202 && e.slot == 3 && e.lane == RQ_LANE_NORMAL);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x101 && e.slot == 0 && e.lane == RQ_LANE_LOW);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x102 && e.slot == 1 && e.lane == RQ_LANE_LOW);
    assert(!RqPop(&q, NULL, NULL, &e));
    assert(q.stats.promoted == 2 && q.stats.aged == 0);
    assert(q.stats.dequeued[RQ_LANE_HIGH] == 2 && q.stats.dequeued[RQ_LANE_NORMAL] == 2 && q.stats.dequeued[RQ_LANE_LOW] == 2);

    // 3. Fair aging anti-starvation: highBurst prevents HIGH from starving NORMAL/LOW
    RqInit(&q, RQ_MODE_ACTIVE, 4);
    assert(RqPush(&q, 0xA01, 1, 0, RQ_LANE_LOW));
    assert(RqPush(&q, 0xA02, 2, 1, RQ_LANE_LOW));
    assert(RqPush(&q, 0xB01, 3, 2, RQ_LANE_NORMAL));
    for (uint32_t i = 0; i < 10; i++) assert(RqPush(&q, 0xC00 + i, 10 + i, (int32_t)i, RQ_LANE_HIGH));
    // 4 HIGHs -> 1 NORMAL -> 4 HIGHs -> 1 LOW -> 2 HIGHs -> 1 LOW
    for (uint32_t i = 0; i < 4; i++) {
        assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xC00 + i && e.lane == RQ_LANE_HIGH);
    }
    assert(q.highBurst == 4);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xB01 && e.lane == RQ_LANE_NORMAL && q.highBurst == 0 && q.stats.aged == 1);
    for (uint32_t i = 4; i < 8; i++) {
        assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xC00 + i && e.lane == RQ_LANE_HIGH);
    }
    assert(q.highBurst == 4);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xA01 && e.lane == RQ_LANE_LOW && q.highBurst == 0 && q.stats.aged == 2);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xC08 && e.lane == RQ_LANE_HIGH);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xC09 && e.lane == RQ_LANE_HIGH);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xA02 && e.lane == RQ_LANE_LOW && q.highBurst == 0 && q.stats.aged == 2);
    assert(!RqPop(&q, NULL, NULL, &e));

    // Fair aging: normalBurst prevents sustained NORMAL from starving LOW (no HIGH)
    RqInit(&q, RQ_MODE_ACTIVE, 2);
    for (uint32_t i = 0; i < 5; i++) assert(RqPush(&q, 0xD00 + i, 1 + i, (int32_t)i, RQ_LANE_NORMAL));
    assert(RqPush(&q, 0xE00, 10, 5, RQ_LANE_LOW));
    assert(RqPush(&q, 0xE01, 11, 6, RQ_LANE_LOW));
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xD00 && e.lane == RQ_LANE_NORMAL && q.normalBurst == 1);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xD01 && e.lane == RQ_LANE_NORMAL && q.normalBurst == 2);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xE00 && e.lane == RQ_LANE_LOW && q.normalBurst == 0 && q.stats.aged == 1);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xD02 && e.lane == RQ_LANE_NORMAL);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xD03 && e.lane == RQ_LANE_NORMAL);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xE01 && e.lane == RQ_LANE_LOW && q.normalBurst == 0 && q.stats.aged == 2);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xD04 && e.lane == RQ_LANE_NORMAL);
    assert(!RqPop(&q, NULL, NULL, &e));

    // Fair aging with burst = 1 and all 3 lanes active: H -> N -> H -> L (LOW never starved by H+N)
    RqInit(&q, RQ_MODE_ACTIVE, 1);
    assert(RqPush(&q, 1, 1, 0, RQ_LANE_HIGH) && RqPush(&q, 2, 2, 1, RQ_LANE_HIGH));
    assert(RqPush(&q, 3, 3, 2, RQ_LANE_NORMAL) && RqPush(&q, 4, 4, 3, RQ_LANE_NORMAL));
    assert(RqPush(&q, 5, 5, 4, RQ_LANE_LOW));
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 1 && e.lane == RQ_LANE_HIGH);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 3 && e.lane == RQ_LANE_NORMAL && q.stats.aged == 1);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 2 && e.lane == RQ_LANE_HIGH);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 5 && e.lane == RQ_LANE_LOW && q.stats.aged == 2);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 4 && e.lane == RQ_LANE_NORMAL);
    assert(!RqPop(&q, NULL, NULL, &e));

    // 4. Canceled-head pruning before lock acquisition + (handle, seq, slot) ABA immunity
    RqInit(&q, RQ_MODE_ACTIVE, 4);
    assert(RqPush(&q, 0x11, 1, 0, RQ_LANE_HIGH));
    assert(RqPush(&q, 0x12, 2, 1, RQ_LANE_HIGH));
    assert(RqPush(&q, 0x21, 3, 2, RQ_LANE_NORMAL));
    assert(RqPush(&q, 0x22, 4, 3, RQ_LANE_NORMAL));
    assert(RqPush(&q, 0x31, 5, 4, RQ_LANE_LOW));
    assert(RqPush(&q, 0x32, 6, 5, RQ_LANE_LOW));
    assert(RqPush(&q, 0x33, 7, 6, RQ_LANE_LOW));
    // Callback flags 0x11 (HIGH), 0x21 (NORMAL), 0x31 & 0x32 (LOW).
    // Rule: NEVER drop HIGH from callback alone; only explicit RqMarkCanceled drops HIGH!
    RqTestCancelSet cset = {{0x11, 0x21, 0x31, 0x32}, {0, 0, 0, 0}, {-1, -1, -1, -1}, 4};
    assert(RqPop(&q, RqTestIsCanceled, &cset, &e) && e.handle == 0x11 && e.lane == RQ_LANE_HIGH);
    assert(q.stats.pruned[RQ_LANE_HIGH] == 0 && q.stats.pruned[RQ_LANE_NORMAL] == 1 && q.stats.pruned[RQ_LANE_LOW] == 2);
    // Explicitly mark HIGH 0x12 (seq 2) as canceled: now HIGH IS pruned before lock
    assert(RqMarkCanceled(&q, 0x12, 99) == 0);  // wrong seq does not match!
    assert(RqMarkCanceled(&q, 0x12, 2) == 1 && q.stats.canceledMarks == 1);
    assert(RqMarkCanceled(&q, 0x12, 2) == 0);   // idempotent
    assert(RqPop(&q, RqTestIsCanceled, &cset, &e) && e.handle == 0x22 && e.lane == RQ_LANE_NORMAL);
    assert(q.stats.pruned[RQ_LANE_HIGH] == 1);
    assert(RqPop(&q, RqTestIsCanceled, &cset, &e) && e.handle == 0x33 && e.lane == RQ_LANE_LOW);
    assert(!RqPop(&q, RqTestIsCanceled, &cset, &e));

    // ABA test: same (handle, slot) re-enqueued with a new seq; canceling old seq must NOT cancel new seq
    RqInit(&q, RQ_MODE_ACTIVE, 4);
    assert(RqPush(&q, 0xAA, 10, 0, RQ_LANE_LOW));
    assert(RqPush(&q, 0xAA, 11, 0, RQ_LANE_LOW));
    assert(RqMarkCanceled(&q, 0xAA, 10) == 1);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0xAA && e.seq == 11 && e.slot == 0);
    assert(q.stats.pruned[RQ_LANE_LOW] == 1);
    // Callback ABA test: callback checks exact (handle, seq, slot)
    assert(RqPush(&q, 0xBB, 20, 1, RQ_LANE_LOW));
    assert(RqPush(&q, 0xBB, 21, 1, RQ_LANE_LOW));
    RqTestCancelSet abaSet = {{0xBB}, {20}, {1}, 1};
    assert(RqPop(&q, RqTestIsCanceled, &abaSet, &e) && e.handle == 0xBB && e.seq == 21 && e.slot == 1);
    assert(q.stats.pruned[RQ_LANE_LOW] == 2);

    // All-canceled queue returns false after pruning
    RqInit(&q, RQ_MODE_ACTIVE, 4);
    assert(RqPush(&q, 0x41, 1, 0, RQ_LANE_LOW) && RqPush(&q, 0x42, 2, 1, RQ_LANE_NORMAL));
    assert(RqMarkCanceled(&q, 0x41, 1) == 1 && RqMarkCanceled(&q, 0x42, 2) == 1);
    assert(!RqPop(&q, NULL, NULL, &e) && q.stats.pruned[RQ_LANE_LOW] == 1 && q.stats.pruned[RQ_LANE_NORMAL] == 1);

    // 5. Ring-buffer wraparound & full-queue fallback
    RqInit(&q, RQ_MODE_ACTIVE, 4);
    for (uint32_t i = 0; i < 200; i++) {
        assert(RqPush(&q, 0x1000 + i, i + 1, (int32_t)i, RQ_LANE_LOW));
        assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x1000 + i);
    }
    assert(q.lanes[RQ_LANE_LOW].head == 200 && q.lanes[RQ_LANE_LOW].tail == 200 && q.lanes[RQ_LANE_LOW].count == 0);
    // Fill to exact capacity RQ_CAP (256), wrapping past index 255 -> 0..199
    for (uint32_t i = 0; i < RQ_CAP; i++) {
        assert(RqPush(&q, 0x2000 + i, 1000 + i, (int32_t)i, RQ_LANE_LOW));
    }
    assert(q.lanes[RQ_LANE_LOW].count == RQ_CAP && q.stats.highWater[RQ_LANE_LOW] == RQ_CAP);
    // Overflow returns false and counts fullDrops without corrupting existing entries
    assert(!RqPush(&q, 0x9999, 9999, 0, RQ_LANE_LOW) && q.stats.fullDrops[RQ_LANE_LOW] == 1);
    for (uint32_t i = 0; i < RQ_CAP; i++) {
        assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x2000 + i && e.slot == (int32_t)i);
    }
    assert(!RqPop(&q, NULL, NULL, &e) && q.lanes[RQ_LANE_LOW].count == 0);

    // 6. Shadow mode (PriorityLanes=1): strict FIFO in RqPop, canceled HIGH must NOT inflate wouldPromote
    RqInit(&q, RQ_MODE_SHADOW, 4);
    assert(RqPush(&q, 0x501, 0xFFFFFFFEu, 0, RQ_LANE_LOW));
    assert(RqPush(&q, 0x502, 0xFFFFFFFFu, 1, RQ_LANE_LOW));
    assert(RqPush(&q, 0x503, 0x00000000u, 2, RQ_LANE_HIGH));
    assert(RqPush(&q, 0x504, 0x00000001u, 3, RQ_LANE_NORMAL));
    RqTestCancelSet shCancel = {{0x501}, {0}, {-1}, 1};
    assert(RqMarkCanceled(&q, 0x504, 0x00000001u) == 1);
    // Must dequeue in exact seq wraparound FIFO order
    assert(RqPop(&q, RqTestIsCanceled, &shCancel, &e) && e.handle == 0x501);
    assert(RqPop(&q, RqTestIsCanceled, &shCancel, &e) && e.handle == 0x502);
    assert(RqPop(&q, RqTestIsCanceled, &shCancel, &e) && e.handle == 0x503);
    assert(RqPop(&q, RqTestIsCanceled, &shCancel, &e) && e.handle == 0x504);
    assert(!RqPop(&q, RqTestIsCanceled, &shCancel, &e));
    assert(q.stats.wouldPromote == 2 && q.stats.wouldPrune == 2);
    assert(q.stats.promoted == 0 && q.stats.aged == 0);
    assert(q.stats.pruned[0] == 0 && q.stats.pruned[1] == 0 && q.stats.pruned[2] == 0);

    // Shadow mode: canceled HIGH entry must NOT increment wouldPromote
    RqInit(&q, RQ_MODE_SHADOW, 4);
    assert(RqPush(&q, 0x511, 1, 0, RQ_LANE_LOW));
    assert(RqPush(&q, 0x512, 2, 1, RQ_LANE_HIGH));
    assert(RqMarkCanceled(&q, 0x512, 2) == 1);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x511);
    assert(q.stats.wouldPromote == 0);
    assert(RqPop(&q, NULL, NULL, &e) && e.handle == 0x512);
    assert(q.stats.wouldPrune == 1);

    // Shadow mode RqObservePick: vanilla PlayerFirst picks out-of-order HIGH behind unmarked HIGH + drains canceled heads
    RqInit(&q, RQ_MODE_SHADOW, 4);
    assert(RqPush(&q, 0x521, 1, 0, RQ_LANE_LOW));    // canceled head
    assert(RqPush(&q, 0x522, 2, 1, RQ_LANE_LOW));    // live LOW
    assert(RqPush(&q, 0x523, 3, 2, RQ_LANE_HIGH));   // unmarked HIGH
    assert(RqPush(&q, 0x524, 4, 3, RQ_LANE_HIGH));   // PlayerFirst HIGH picked first by vanilla PfBefore
    assert(RqMarkCanceled(&q, 0x521, 1) == 1);
    RqObservePick(&q, 0x524, 4, 3, NULL, NULL);      // vanilla picked 0x524 (HIGH); drains 0x521 (wouldPrune=1), no wouldPromote
    assert(q.stats.wouldPrune == 1 && q.stats.wouldPromote == 0 && q.stats.dequeued[RQ_LANE_HIGH] == 1);
    RqObservePick(&q, 0x522, 2, 1, NULL, NULL);      // vanilla picked 0x522 (LOW) while live HIGH 0x523 waits -> wouldPromote=1
    assert(q.stats.wouldPromote == 1 && q.stats.dequeued[RQ_LANE_LOW] == 1);
    RqObservePick(&q, 0x523, 3, 2, NULL, NULL);      // vanilla picked 0x523 (HIGH); also drains consumed 0x524 behind it
    assert(RqTotalCount(&q) == 0 && q.stats.dequeued[RQ_LANE_HIGH] == 2);

    // 7. Off mode (PriorityLanes=0): strict FIFO, zero shadow/active counters, zero pruning
    RqInit(&q, RQ_MODE_OFF, 4);
    assert(RqPush(&q, 0x601, 10, 0, RQ_LANE_LOW));
    assert(RqPush(&q, 0x602, 11, 1, RQ_LANE_HIGH));
    assert(RqMarkCanceled(&q, 0x601, 10) == 1);
    assert(RqPop(&q, RqTestIsCanceled, &shCancel, &e) && e.handle == 0x601);
    assert(RqPop(&q, RqTestIsCanceled, &shCancel, &e) && e.handle == 0x602);
    assert(q.stats.promoted == 0 && q.stats.aged == 0 && q.stats.wouldPromote == 0 && q.stats.wouldPrune == 0);
    assert(q.stats.pruned[0] == 0 && q.stats.pruned[1] == 0 && q.stats.pruned[2] == 0);

    // 8. Native wrapper (routequeue.cpp): PriorityLanes=0 has zero behavior change
    ApplyRouteQueue(L"");  // defaults: PriorityLanes=0, PriorityBurst=4
    assert(ts3native_routequeue.ready == 1 && ts3native_routequeue.mode == RQ_MODE_OFF && ts3native_routequeue.maxBurst == 4);
    assert(!RqOnEnqueue(0x701, 1, 0, 2, 0));
    assert(RqOnCancel(0x701, 1) == 0);
    assert(!RqPickNext(NULL, NULL, &e));
    assert(ts3native_routequeue.enqueued[0] == 0 && ts3native_routequeue.enqueued[1] == 0 && ts3native_routequeue.enqueued[2] == 0);

    // 9. Native wrapper end-to-end in active mode (burst = 2) + exported ts3native_routequeue counters
    RqResetState(RQ_MODE_ACTIVE, 2);
    assert(ts3native_routequeue.mode == RQ_MODE_ACTIVE && ts3native_routequeue.maxBurst == 2);
    assert(RqOnEnqueue(0x801, 1, 0, 2, 0));  // unseen NPC -> LOW
    assert(RqOnEnqueue(0x802, 2, 1, 3, 0));  // seen NPC -> NORMAL
    assert(RqOnEnqueue(0x803, 3, 2, 1, 0));  // household -> HIGH
    assert(RqOnEnqueue(0x804, 4, 3, 0, 0));  // unknown -> HIGH
    assert(RqOnEnqueue(0x805, 5, 4, 2, 1));  // PlayerFirst -> HIGH
    assert(ts3native_routequeue.enqueued[RQ_LANE_HIGH] == 3);
    assert(ts3native_routequeue.enqueued[RQ_LANE_NORMAL] == 1);
    assert(ts3native_routequeue.enqueued[RQ_LANE_LOW] == 1);
    assert(ts3native_routequeue.totalHighWater == 5);
    assert(RqPickNext(NULL, NULL, &e) && e.handle == 0x803);
    assert(RqPickNext(NULL, NULL, &e) && e.handle == 0x804);
    // burst == 2 reached -> fair aging serves NORMAL (0x802) before HIGH (0x805)
    assert(RqPickNext(NULL, NULL, &e) && e.handle == 0x802);
    assert(RqOnCancel(0x801, 1) == 1);
    assert(RqPickNext(NULL, NULL, &e) && e.handle == 0x805);
    // 0x801 was canceled -> pruned before returning false
    assert(!RqPickNext(NULL, NULL, &e));
    assert(ts3native_routequeue.promoted == 2 && ts3native_routequeue.aged == 1);
    assert(ts3native_routequeue.pruned[RQ_LANE_LOW] == 1 && ts3native_routequeue.canceledMarks == 1);

    // 10. RqClear() and runtime mode transitions drop stale entries cleanly
    assert(RqOnEnqueue(0x901, 1, 0, 1, 0));
    assert(RqOnEnqueue(0x902, 2, 1, 2, 0));
    assert(RqTotalCount(&g_rq) == 2);
    RqClear();
    assert(RqTotalCount(&g_rq) == 0 && g_rq.highBurst == 0 && g_rq.normalBurst == 0);
    // Runtime mode toggle ACTIVE -> OFF -> ACTIVE must not resurrect stale entries
    assert(RqOnEnqueue(0x903, 3, 0, 1, 0));
    ts3native_routequeue.mode = RQ_MODE_OFF;
    assert(!RqPickNext(NULL, NULL, &e));
    assert(RqTotalCount(&g_rq) == 0 && g_rq.mode == RQ_MODE_OFF);
    ts3native_routequeue.mode = RQ_MODE_ACTIVE;
    assert(!RqPickNext(NULL, NULL, &e));
    assert(g_rq.mode == RQ_MODE_ACTIVE);

#ifndef ROUTEQUEUE_HOST_TEST
    // 11. Windows selftest: RqEnqueueAndPublish, RqJobCanceledCb, RqPickAsyncJob, RqShadowObserve, and slot reuse ABA
    AsyncJob savedJobs[4];
    for (int i = 0; i < 4; i++) memcpy(&savedJobs[i], (const void*)&g_jobs[i], sizeof(AsyncJob));
    for (int i = 0; i < 4; i++) memset((void*)&g_jobs[i], 0, sizeof(AsyncJob));

    RqResetState(RQ_MODE_ACTIVE, 4);
    g_jobs[0].handle = 0x1101; g_jobs[0].seq = 101; g_jobs[0].kdScope = 2; g_jobs[0].pf = 0; g_jobs[0].state = J_FREE;
    g_jobs[1].handle = 0x1102; g_jobs[1].seq = 102; g_jobs[1].kdScope = 1; g_jobs[1].pf = 0; g_jobs[1].state = J_FREE;
    RqEnqueueAndPublish(&g_jobs[0]);
    RqEnqueueAndPublish(&g_jobs[1]);
    assert(g_jobs[0].state == J_QUEUED && g_jobs[1].state == J_QUEUED);

    // O(1) RqJobCanceledCb: exact (slot, handle, seq) match is live; reused slot with new seq is canceled
    RqEntry probeLive = {0x1101, 101, 0, RQ_LANE_LOW, RQ_ENTRY_LIVE, {0, 0}};
    RqEntry probeOldSeq = {0x1101, 99, 0, RQ_LANE_LOW, RQ_ENTRY_LIVE, {0, 0}};
    RqEntry probeBadSlot = {0x1101, 101, -1, RQ_LANE_LOW, RQ_ENTRY_LIVE, {0, 0}};
    assert(RqJobCanceledCb(&probeLive, NULL) == 0);
    assert(RqJobCanceledCb(&probeOldSeq, NULL) == 1);
    assert(RqJobCanceledCb(&probeBadSlot, NULL) == 1);

    // Active RqPickAsyncJob promotes HIGH (slot 1) ahead of LOW (slot 0)
    assert(RqPickAsyncJob() == &g_jobs[1]);
    g_jobs[1].state = J_FREE;
    // Simulate slot 0 reused with a newer seq before old entry is popped: RqPickAsyncJob skips stale entry
    g_jobs[0].seq = 200;
    assert(RqPickAsyncJob() == NULL);

    // Shadow mode: RqPickAsyncJob returns NULL (vanilla selection preserved), RqShadowObserve updates counters
    RqResetState(RQ_MODE_SHADOW, 4);
    g_jobs[0].handle = 0x1201; g_jobs[0].seq = 301; g_jobs[0].kdScope = 2; g_jobs[0].pf = 0; g_jobs[0].state = J_FREE;
    g_jobs[1].handle = 0x1202; g_jobs[1].seq = 302; g_jobs[1].kdScope = 1; g_jobs[1].pf = 0; g_jobs[1].state = J_FREE;
    RqEnqueueAndPublish(&g_jobs[0]);
    RqEnqueueAndPublish(&g_jobs[1]);
    assert(RqPickAsyncJob() == NULL);
    RqShadowObserve(&g_jobs[0]);  // vanilla picked LOW while live HIGH waits
    assert(ts3native_routequeue.wouldPromote == 1);
    RqShadowObserve(&g_jobs[1]);
    assert(RqTotalCount(&g_rq) == 0);

    for (int i = 0; i < 4; i++) memcpy((void*)&g_jobs[i], &savedJobs[i], sizeof(AsyncJob));
#endif  // ROUTEQUEUE_HOST_TEST

    // Restore global state via memcpy (avoids MSVC C5220 on volatile LONG mode)
    g_rq = savedQueue;
    memcpy((void*)&ts3native_routequeue, &savedCounters, sizeof(savedCounters));
}

#endif  // ROUTEQUEUE_TEST_H

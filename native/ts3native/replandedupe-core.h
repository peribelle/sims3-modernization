// docs/872: pure logic for [LaneA] ReplanDedupePerLot (Design B per-lot generation table) and
// [LaneA] ReplanFailBreaker (unseen-only 2-strike failed-plan circuit breaker).
// Zero Windows, zero game headers, zero clock calls: replandedupe-host-test.cpp and selftest.cpp run it as is.
#ifndef REPLANDEDUPE_CORE_H
#define REPLANDEDUPE_CORE_H

#include <stdint.h>

enum {
    RD_LOTS = 256,           // power of two, matching DsStamps.lot[256]
    RD_FB_SETS = 64,         // 64 sets x 4 ways = 256 fixed entries
    RD_FB_WAYS = 4,
    RD_FB_N = RD_FB_SETS * RD_FB_WAYS,
    RD_FB_STRIKES = 2,       // consecutive failed plans to trip the breaker
    RD_FB_WINDOW_MS = 5000,  // strike window (ms)
    RD_FB_COOLDOWN_MS = 2500,// default open cooldown (ms)
    RD_FB_RES_BYTES = 0x48   // RouteResult size returned by Replan / ReplanFromPosition / Plan
};

// RdFbCheck return codes
enum {
    RD_FB_PASS = 0,         // breaker closed, no entry, or cooldown expired
    RD_FB_OPEN = 1,         // breaker open, stamps unchanged, !hhExempt -> would fast-fail
    RD_FB_EXEMPT = 2,       // breaker open, but hhExempt -> NEVER fast-fail
    RD_FB_STALE_RESET = 3   // entry cleared because globalGen or lotGen moved
};

// FNV-1a word mix (same constant as DsMix in doorshare-core.h)
static inline uint32_t RdMix(uint32_t h, uint32_t v) { return (h ^ v) * 0x01000193u; }

// --- Design B: Per-Lot Generation Table (RdLotStamps) ---
struct RdLotStamps {
    int32_t global;
    int32_t lot[RD_LOTS];
};

struct RdLotGen {
    int32_t global;
    int32_t lot;
    uint32_t slot;
};

static inline uint32_t RdLotSlot(uint32_t lotLo, uint32_t lotHi) {
    if (!(lotLo | lotHi)) return 0;
    uint32_t h = RdMix(RdMix(0x811C9DC5u, lotLo), lotHi);
    h ^= h >> 15;
    return h & (RD_LOTS - 1);
}

static inline uint32_t RdLotSlot64(uint64_t lotId) {
    return RdLotSlot((uint32_t)lotId, (uint32_t)(lotId >> 32));
}

// Returns the stamp to bump for a lot event: lot[slot] when lotId != 0, else global (unknown lot).
static inline int32_t* RdLotStampPtr(RdLotStamps* s, uint64_t lotId) {
    return lotId ? &s->lot[RdLotSlot64(lotId)] : &s->global;
}

static inline void RdLotBumpLot(RdLotStamps* s, uint64_t lotId) {
    (*RdLotStampPtr(s, lotId))++;
}

static inline void RdLotBumpGlobal(RdLotStamps* s) {
    s->global++;
}

static inline int32_t RdReadStamp(const int32_t* p) {
    return *(const volatile int32_t*)p;
}

static inline RdLotGen RdLotGenOf(const RdLotStamps* s, uint64_t lotId) {
    RdLotGen g;
    g.global = RdReadStamp(&s->global);
    g.slot = RdLotSlot64(lotId);
    g.lot = RdReadStamp(&s->lot[g.slot]);
    return g;
}

// Returns 0 = fresh, 1 = global stamp moved, 2 = row's own lot slot stamp moved.
static inline int RdLotGenStale(const RdLotStamps* s, int32_t globalGen, int32_t lotGen, uint32_t lotSlot) {
    if (globalGen != RdReadStamp(&s->global)) return 1;
    if (lotGen != RdReadStamp(&s->lot[lotSlot & (RD_LOTS - 1)])) return 2;
    return 0;
}

// --- Unseen Failed-Plan Circuit Breaker (RdFailBreaker) ---
struct RdFbKey {
    uint32_t simLo;
    uint32_t simHi;
    uint64_t goalHash;
    uint32_t lotSlot;
};

struct RdFbEntry {
    uint32_t simLo;
    uint32_t simHi;
    uint64_t goalHash;
    uint32_t lotSlot;
    int32_t globalGen;
    int32_t lotGen;
    uint32_t sver;
    uint64_t firstFailMs;
    uint64_t lastFailMs;
    uint64_t openUntilMs;
    uint32_t failCount;
    uint8_t used;
    uint8_t lastRes[RD_FB_RES_BYTES];
};

struct RdFailBreaker {
    RdFbEntry e[RD_FB_N];
};

static inline uint32_t RdFbHash(const RdFbKey* k) {
    uint32_t h = 0x811C9DC5u;
    h = RdMix(h, k->simLo);
    h = RdMix(h, k->simHi);
    h = RdMix(h, (uint32_t)k->goalHash);
    h = RdMix(h, (uint32_t)(k->goalHash >> 32));
    h = RdMix(h, k->lotSlot);
    return h ^ (h >> 15);
}

static inline int RdFbSameKey(const RdFbEntry* e, const RdFbKey* k) {
    return e->used && e->simLo == k->simLo && e->simHi == k->simHi && e->goalHash == k->goalHash && e->lotSlot == k->lotSlot;
}

static inline RdFbEntry* RdFbSet(RdFailBreaker* fb, const RdFbKey* k) {
    return &fb->e[(RdFbHash(k) & (RD_FB_SETS - 1)) * RD_FB_WAYS];
}

static inline RdFbEntry* RdFbFind(RdFailBreaker* fb, const RdFbKey* k) {
    RdFbEntry* s = RdFbSet(fb, k);
    for (int i = 0; i < RD_FB_WAYS; i++)
        if (RdFbSameKey(&s[i], k)) return &s[i];
    return 0;
}

static inline void RdFbClearEntry(RdFbEntry* e) {
    e->used = 0;
    e->failCount = 0;
    e->openUntilMs = 0;
}

static inline int RdFbClear(RdFailBreaker* fb, const RdFbKey* k) {
    RdFbEntry* e = RdFbFind(fb, k);
    if (!e) return 0;
    RdFbClearEntry(e);
    return 1;
}

static inline void RdFbCopyBytes(uint8_t* dst, const uint8_t* src, int n) {
    for (int i = 0; i < n; i++) dst[i] = src[i];
}

// Check whether the circuit breaker is open for key k at nowMs.
// hhExempt != 0 (household, selected, unknown, or seen scope): NEVER returns RD_FB_OPEN.
// Any lot/global stamp bump or static routing version (sver) change resets the entry immediately.
static inline int RdFbCheck(RdFailBreaker* fb, const RdFbKey* k, const RdLotStamps* stamps, uint32_t sver, uint64_t nowMs,
                            int hhExempt, uint8_t* outRes) {
    RdFbEntry* e = RdFbFind(fb, k);
    if (!e) return RD_FB_PASS;
    if (RdLotGenStale(stamps, e->globalGen, e->lotGen, e->lotSlot) || e->sver != sver) {
        RdFbClearEntry(e);
        return RD_FB_STALE_RESET;
    }
    if (!e->openUntilMs || e->failCount < RD_FB_STRIKES) return RD_FB_PASS;
    if (nowMs >= e->openUntilMs) {
        RdFbClearEntry(e);
        return RD_FB_PASS;
    }
    if (hhExempt) return RD_FB_EXEMPT;
    if (outRes) RdFbCopyBytes(outRes, e->lastRes, RD_FB_RES_BYTES);
    return RD_FB_OPEN;
}

// Record a completed plan outcome.
// genBefore / sver: stamps snapshotted before the plan ran (a lot or static routing change during the plan invalidates on next check).
// Returns: 0 = not tripped / cleared, 1 = newly tripped (closed -> open), 2 = already open (not extended).
static inline int RdFbRecord(RdFailBreaker* fb, const RdFbKey* k, const RdLotGen* genBefore, uint32_t sver, uint64_t nowMs,
                             int failed, const uint8_t* resBytes, uint64_t windowMs, uint64_t cooldownMs) {
    if (!failed) {
        RdFbClear(fb, k);
        return 0;
    }
    RdFbEntry* e = RdFbFind(fb, k);
    if (!e) {
        RdFbEntry* s = RdFbSet(fb, k);
        for (int i = 0; i < RD_FB_WAYS && !e; i++)
            if (!s[i].used) e = &s[i];
        if (!e) {
            e = &s[0];
            for (int i = 1; i < RD_FB_WAYS; i++)
                if (s[i].lastFailMs < e->lastFailMs) e = &s[i];
        }
        e->used = 1;
        e->simLo = k->simLo;
        e->simHi = k->simHi;
        e->goalHash = k->goalHash;
        e->lotSlot = k->lotSlot;
        e->globalGen = genBefore->global;
        e->lotGen = genBefore->lot;
        e->sver = sver;
        e->firstFailMs = nowMs;
        e->lastFailMs = nowMs;
        e->openUntilMs = 0;
        e->failCount = 1;
        if (resBytes) RdFbCopyBytes(e->lastRes, resBytes, RD_FB_RES_BYTES);
        return 0;
    }
    if (e->globalGen != genBefore->global || e->lotGen != genBefore->lot || e->sver != sver || nowMs < e->firstFailMs ||
        nowMs - e->firstFailMs > windowMs) {
        e->globalGen = genBefore->global;
        e->lotGen = genBefore->lot;
        e->sver = sver;
        e->firstFailMs = nowMs;
        e->lastFailMs = nowMs;
        e->openUntilMs = 0;
        e->failCount = 1;
        if (resBytes) RdFbCopyBytes(e->lastRes, resBytes, RD_FB_RES_BYTES);
        return 0;
    }
    const int wasOpen = e->openUntilMs != 0;
    e->failCount++;
    e->lastFailMs = nowMs;
    if (e->failCount >= RD_FB_STRIKES && !wasOpen) e->openUntilMs = nowMs + cooldownMs;
    if (resBytes) RdFbCopyBytes(e->lastRes, resBytes, RD_FB_RES_BYTES);
    return e->openUntilMs ? (wasOpen ? 2 : 1) : 0;
}

#endif

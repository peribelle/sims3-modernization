# 872 — ReplanDedupe Per-Lot Invalidation (Design B) & Unseen Failed-Plan Circuit Breaker

Status: built (pure-logic header + native integration + 32-bit Linux freestanding host tests passing), **default off** (`[LaneA] ReplanDedupePerLot=0`, `[LaneA] ReplanFailBreaker=0`). MSVC Windows build and live Windows A/B harness runs pending.

## 1. Motivation

`[RouteAsync] ReplanDedupe` (docs/150 §13) caches recent failed replans for 500 ms so identical retries do not re-run the planner. Under `[LaneA] ReplanDedupeLot=1` (docs/321 §11.2, Design A), any lot add/remove event anywhere in the world bumps the single global `lhLotGen` counter and invalidates every cached row, including rows on unrelated lots.

In addition, unseen NPCs stuck in repeated failed-plan loops can retry past the 500 ms exact-dedupe window (or after minor route-state resets) on an unchanged lot, repeatedly burning route-planner CPU.

This change adds two opt-in, default-off extensions piggybacking strictly on the existing hooks in `replandedupe.cpp` and `lanea.cpp` (zero new binary patch sites, zero changes to `ts3native_counters` offsets or `TS3NATIVE_VERSION`):

1. **Design B Per-Lot Invalidation (`[LaneA] ReplanDedupePerLot=0`)**
2. **Unseen Failed-Plan Circuit Breaker (`[LaneA] ReplanFailBreaker=0`)**

## 2. Design

### 2.1 Pure Core (`native/ts3native/replandedupe-core.h`)

Zero Windows or game headers; shared verbatim by `replandedupe.cpp`, `selftest.cpp`, and the 32-bit Linux freestanding host test `replandedupe-host-test.cpp`.

- **`RdLotStamps`:** `{ int32_t global; int32_t lot[256]; }`, indexed by FNV-1a mixed `lotId & 255` (same pattern as `DsStamps.lot[256]` in `doorshare-core.h`), with volatile reads (`RdReadStamp`) across threads.
  - A lot-specific event (`LH_ADD` / `LH_REMOVE` with `lotId != 0`) bumps only `lot[slot]`.
  - A world event (`LH_WORLD_LOAD` / `LH_WORLD_QUIT`) or unknown-lot event (`lotId == 0`) bumps `global`.
  - `RdLotGenStale` returns `0` (fresh), `1` (global stamp moved), or `2` (row's own lot slot stamp moved) in a single pass.
  - Hash collisions (1/256) cause conservative extra invalidation, never stale answers.
- **`RdFailBreaker`:** Fixed-size 256-entry (64 sets × 4 ways, LRU eviction by `lastFailMs`) table keyed by `(simLo, simHi, goalHash, lotSlot)`.
  - Tracks consecutive failed plans within `fbWindowMs` (default `5000 ms`) under unchanged `(globalGen, lotGen, sver)` for non-exempt (unseen) Sims only.
  - On the 2nd consecutive failure (`RD_FB_STRIKES = 2`), opens a cooldown of `fbCooldownMs` (default `2500 ms`) and stores the 0x48-byte `RouteResult` plus the pre-plan static routing version `sver`.
  - Any lot-slot bump, global bump, or static routing write (`sver` change, e.g., Build-Buy / door unlock) immediately clears the entry (`RD_FB_STALE_RESET`), as does any succeeding plan (`fbResetSuccess`).
  - Result type `18` (`FailedBecauseDestinationPortalLocked`) never trips the breaker (preserves `LockedDoorsDuringPlan` side-effect safety).
  - Once `nowMs >= openUntilMs`, the entry clears and requires 2 fresh failures to trip again; shadow-mode hits never extend `openUntilMs`.

### 2.2 Lot Resolution & Hooks

- `RdResolveLot` resolves `(pt[0], pt[2])` via `World_LotLookup 0xC68990` only when `perLotMode != 0 || fbMode != 0`, `wm != NULL`, and the lot-index dirty byte `wm[0x1CC] == 0` (read-only path, docs/100 §14.2), inside its own `__try`.
- `lanea.cpp` `LaHub` passes `*(const u64*)(lot + 0x48)` into `RdOnLotEvent(id)` on `LH_ADD` / `LH_REMOVE`, and calls `RdOnWorldEvent()` on `LH_WORLD_LOAD` / `LH_WORLD_QUIT` (which bumps `global` and clears `g_rdFb`).

### 2.3 Strict Household Exemption & Safety Gates

- `RdFbIsExempt(handle)` checks `t_hcJob ? t_hcScope : (t_hcScope ? t_hcScope : KdScopePeek(handle))` and returns `true` for every scope except `2` (known unseen). On the worker thread (`t_hcJob != 0`), it never reads sim-thread `KdScopePeek`. Household (`1`), selected (`1`), unknown (`0`), and seen NPC (`3`) routes are **never** fast-failed or recorded into `g_rdFb` (and `HouseholdToo` does not lift it).
- `RdRun` gates the circuit breaker on `verOk && !g_p4On && g_rgLock && RtQuietWorld(g_rgLock)` (never skipping when lot updates are pending, world version is unavailable, or P4 is active), and verifies `RdRoutePostFailSafe(key.route)` (empty path list at `+0xE0` and `+0xF0 == 0xFFFFFFFF`) before skipping `Route_PlanCommon` (or counting `fbWould`).
- `ApplyLaneA` skips activating `ReplanDedupePerLot` / `ReplanFailBreaker` and logs `SKIP ... RdRun inactive` if neither `[RouteAsync] ReplanDedupe` (`g_rdOn`) nor `[RouteAsync] FailMemo` (`g_fmOn`) is active.

### 2.4 Shadow vs Serve Mode

- `[LaneA] ReplanFailBreaker=1` (shadow): runs `RdFbCheck`, increments `fbWould`, lets the vanilla plan run, and records `fbAgree` (vanilla also failed) vs `fbDisagree` (vanilla succeeded, clearing the entry).
- `[LaneA] ReplanFailBreaker=2` (serve): fast-fails unseen-only retries within cooldown by copying the stored 0x48-byte failed `RouteResult`, bumping `route+0x1F4` (for replan ICs), and incrementing `fbServed`.

## 3. INI Switches (all default `0`)

| Section | Key | Default | Values |
|---|---|---|---|
| `[LaneA]` | `ReplanDedupePerLot` | `0` | `0` = Design A global `lhLotGen`, `1` = Design B 256-slot per-lot table |
| `[LaneA]` | `ReplanFailBreaker` | `0` | `0` = off, `1` = shadow observe (`fbWould`/`fbAgree`/`fbDisagree`), `2` = serve unseen-only fast-fail |
| `[LaneA]` | `ReplanFailBreakerCooldownMs` | `2500` | Cooldown duration in ms (`250..30000`) |
| `[LaneA]` | `ReplanFailBreakerWindowMs` | `5000` | Consecutive-failure window in ms (`500..60000`) |

Both switches require the CP-1 lot hub (`lhReady != 0`); when `0`, behavior is identical to baseline.

## 4. Counters Export (`ts3native_replandedupe_ext`)

Standalone `extern "C" __declspec(dllexport) Ts3nReplanDedupeExt ts3native_replandedupe_ext` (`version = 1`):

- Per-lot: `perLotMode`, `perLotHits`, `perLotSaved` (kept valid after global `lhLotGen` moved), `perLotStaleLot`, `perLotStaleGlobal`, `lotBumps`, `globalBumps`.
- Breaker: `fbMode`, `fbCooldownMs`, `fbWindowMs`, `fbTripped`, `fbWould`, `fbAgree`, `fbDisagree`, `fbServed`, `fbExempt`, `fbResetGen`, `fbResetSuccess`.

## 5. Verification

- **Offline 32-bit Linux freestanding host test** (`native/ts3native/replandedupe-host-test.cpp` + `replandedupe-test.h`): passed. Covers pure `RdLotStamps` / `RdFailBreaker` invariants, Design A vs Design B cross-lot non-invalidation, same-lot & global invalidation, 2-strike trip + deterministic cooldown expiry, immediate reset on lot gen bump or success, strict household/unknown/seen exemption, shadow agree/disagree tracking, type-18 exemption, and zero behavior change when switches are `0`.
- **Windows MSVC build (`build.cmd`) & live Windows A/B harness run:** pending.

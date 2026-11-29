# 874. Priority Lanes With Fair Aging and Canceled-Head Pruning for `[RouteAsync]`

**Status:** Implemented + Linux 32-bit freestanding host self-test passing; MSVC build + Windows A/B harness run pending. Default **OFF** (`PriorityLanes=0`).

## 1. Problem

When `[RouteAsync]` runs with `FallbackAsync=1` (up to 32 queued route slots in `g_jobs[]`), `ServeAsync()` picks the next queued job by oldest `seq` (with `[RouteAsync] PlayerFirst=1` promoting only jobs explicitly marked via UserDiag op 37). Under heavy town routing bursts (see `docs/667`, where household routes account for ~2.0% of slow plans vs ~74.5% unseen background NPCs):

1. **Head-of-line blocking:** Household, selected, unknown-scope, and seen-NPC route plans can wait behind queued unseen-NPC background plans even when they were not individually marked by `PlayerFirst`.
2. **Stale / canceled unseen heads:** Canceled or dead unseen jobs still occupy scan work or reach claim time before being discarded.
3. **Starvation risk of naive strict priority:** Pure strict priority without aging could starve `NORMAL` or `LOW` background NPCs during sustained `HIGH` or `NORMAL` bursts.

## 2. Design

### 2.1 Three Priority Lanes (`routequeue-core.h`)

`routequeue-core.h` implements a zero-allocation, fixed-capacity (`RQ_CAP = 256` per lane) 3-lane priority ring buffer with no Windows or game headers:

| Lane | Value | Who maps here |
| --- | --- | --- |
| `RQ_LANE_HIGH` | `0` | Household / selected / camera-visible (`kdScope == 1`), unknown scope (`kdScope == 0`), `PlayerFirst` (`pf != 0`), and any `hhExempt` job (unconditional: `RqOnEnqueue` / `RqEnqueueAndPublish` never call `HhExempt(true)`, so `hhTooLift` is untouched) |
| `RQ_LANE_NORMAL` | `1` | Seen NPCs (`kdScope == 3`) |
| `RQ_LANE_LOW` | `2` | Unseen background NPCs (`kdScope == 2`) |

Within each lane, jobs stay strictly FIFO by enqueue order.

### 2.2 Two-Level Fair Aging (`PriorityBurst`)

In active mode (`PriorityLanes=2`), the queue tracks both `highBurst` (consecutive `HIGH` dequeues since the last `NORMAL`/`LOW` dequeue) and `normalBurst` (consecutive `NORMAL` dequeues since the last `LOW` dequeue):

- When `HIGH` is non-empty and `highBurst < maxBurst` (default `4`, clamped `1..64`), dequeue from `HIGH` and increment `highBurst`.
- When `HIGH` is non-empty and `highBurst >= maxBurst` and (`NORMAL` or `LOW` is non-empty), serve `NORMAL` (if non-empty and either `LOW` is empty or `normalBurst < maxBurst`, incrementing `normalBurst`) else `LOW` (resetting `normalBurst = 0`), reset `highBurst = 0`, and increment `aged`.
- When `HIGH` is empty and `NORMAL` is non-empty: if `LOW` is non-empty and `normalBurst >= maxBurst`, serve `LOW`, reset `normalBurst = 0`, and increment `aged`; else serve `NORMAL` and increment `normalBurst`.

This gives household and visible Sims immediate front-of-line latency while guaranteeing bounded wait and zero starvation for both `NORMAL` and `LOW` lanes even under continuous traffic.

### 2.3 Canceled-Head Pruning (Before Lock Acquisition)

Before choosing a lane in active mode (`PriorityLanes=2`), `RqPruneHeads` drops dead heads from the front of each lane before `ServeAsync()` claims a slot or acquires the native routing lock (`world+0x918`):

- **`RQ_LANE_NORMAL` and `RQ_LANE_LOW`:** Pruned if explicitly marked via `RqMarkCanceled(q, handle, seq)` (wired from `DropJob`) **or** if `RqJobCanceledCb(entry, ctx)` reports `g_jobs[entry->slot]` is no longer `J_QUEUED` with matching `(handle, seq)` (O(1) slot check, ABA-safe).
- **`RQ_LANE_HIGH`:** Never dropped from `RqJobCanceledCb` alone; pruned **only** when explicitly marked canceled via `RqMarkCanceled(q, handle, seq)` (`DropJob`).

### 2.4 Concurrency, Lifecycle, and Shadow/Off Modes

- **Synchronization (`SRWLOCK`):** `g_rq` is protected by a statically initialized `SRWLOCK g_rqLock = SRWLOCK_INIT` (zero lazy-init race). `RqEnqueueAndPublish(j)` pushes into `g_rq` and executes `InterlockedExchange(&j->state, J_QUEUED)` under `RqLock()` so `ServeAsync()` can neither claim `j` before enqueue nor pop `j` before `J_QUEUED` is published (and takes a lock-free fast path when `PriorityLanes=0`).
- **Lifecycle reset (`RqClear`):** Clears all 3 lane rings plus `highBurst`/`normalBurst` under `RqLock()` on `DropAllJobs()`, world teardown (`RT_TEARDOWN`), world closing (`RT_CLOSING`), and any runtime `ts3native_routequeue.mode` transition.
- **`PriorityLanes=0` (default):** Zero behavior change and zero lock overhead. `ServeAsync()` runs its vanilla `g_jobs[]` scan untouched.
- **`PriorityLanes=1` (shadow):** `RqPickAsyncJob()` returns `NULL` so `ServeAsync()` runs its exact vanilla `PfBefore()` selection and `PlayerFirst=1` (`g_pfJumps`/`g_pfAhead`) logging completely untouched. `RqShadowObserve(j)` then observes the vanilla-picked job against `g_rq`, recording `wouldPromote` (only when a live non-canceled `HIGH` entry is queued) and `wouldPrune`, while draining consumed/canceled entries.
- **`PriorityLanes=2` (active):** Runs 3-lane priority + two-level fair aging + canceled-head pruning. If a lane ring ever reaches `RQ_CAP` (`fullDrops` incremented) or is empty, `ServeAsync()` falls back to its vanilla `g_jobs[]` scan so no queued job can ever be lost.

## 3. Configuration (`ts3native.ini`)

```ini
[RouteAsync]
PriorityLanes=0
PriorityBurst=4
```

- `PriorityLanes`: `0` = off (vanilla order, default), `1` = shadow (vanilla order + observe counters), `2` = active (priority lanes + fair aging + canceled-head pruning).
- `PriorityBurst`: `1..64` (default `4`), maximum consecutive `HIGH` (or `NORMAL`) dequeues before aging to a lower lane.

## 4. Counters (`ts3native_routequeue`)

Exported as a standalone symbol `ts3native_routequeue` (does not alter `ts3native_counters` offsets or `TS3NATIVE_VERSION`):

- `mode`, `ready`, `maxBurst`
- `enqueued[3]`, `dequeued[3]`, `fullDrops[3]`
- `promoted`, `aged`
- `pruned[3]`, `canceledMarks`
- `wouldPromote`, `wouldPrune`
- `highWater[3]`, `totalHighWater`

## 5. Files

- `native/ts3native/routequeue-core.h`: pure-logic 3-lane ring buffers, two-level fair aging (`highBurst`/`normalBurst`), ABA-safe canceled-head pruning, shadow observer (`RqObservePick`).
- `native/ts3native/routequeue.cpp`: `SRWLOCK`-guarded wrapper, INI read (`ApplyRouteQueue`), exported `ts3native_routequeue`, `RqEnqueueAndPublish`, `RqPickAsyncJob`, `RqShadowObserve`, `RqClear`.
- `native/ts3native/routequeue-test.h`: deterministic unit test suite (`TestRouteQueue`), included in both `selftest.cpp` and `routequeue-host-test.cpp`.
- `native/ts3native/routequeue-host-test.cpp`: Linux 32-bit freestanding host test.
- `native/ts3native/ts3native.cpp`, `native/ts3native/rtsites.cpp`, `native/ts3native/selftest.cpp`: minimal wiring (`#include`, `ApplyRouteQueue`, `RqEnqueueAndPublish`, `RqOnCancel`, `RqPickAsyncJob`, `RqShadowObserve`, `RqClear`, `TestRouteQueue`).

## 6. Verification

Offline Linux 32-bit freestanding host test:

```sh
clang++ -m32 -O1 -ffreestanding -nostdlib -fno-exceptions -fno-rtti -fno-stack-protector -static -Wno-everything \
  -o /tmp/rq-host-pr4 native/ts3native/routequeue-host-test.cpp && /tmp/rq-host-pr4 && rm -f /tmp/rq-host-pr4
```

Pending on Windows: MSVC build (`native/ts3native/build.cmd`) + `selftest.exe` + A/B harness run comparing `PriorityLanes=0` vs `1` vs `2`.

# 873. alibiindoor: unseen dormant-lot indoor exit shortcut ("alibi generation" indoors)

Status: built 2026-11-29, default off (`alibiindoor`). Offline C# self-tests passed (`tools/selftest/alibiindoor`); Windows `csc.exe` build + live A/B harness run pending.

## 1. Motivation

Phase 2 Tier-2 counterpart to `alibiwalk` (docs/691). When an unseen human NPC is indoors on a dormant, non-camera land lot and begins a route that exits the building to the outside or another lot, EA's normal indoor locomotion walks room-by-room through interior doors, stairs, and hallways even though nobody can see the lot. `alibiindoor` replaces that unseen indoor exit walk with a realistic simulated-time sleep followed by placement at the lot's exterior portal (`lot.EntryPoint()` via `SafeSpot`) and a normal `Route.Replan()`, preserving living-world arrival timing while avoiding interior locomotion churn.

## 2. Design

`mods/ts3fixes/src/AlibiIndoor.cs` (thin hook) and `mods/ts3fixes/src/AlibiIndoorCore.cs` (game-independent pure logic, offline selftest `tools/selftest/alibiindoor`). Zero save data, zero native detours.

- **Hook point:** `SimRoutingComponent.DoRoute` with a successful plan, through BlockedUse's existing `BuRouteHook.AlwRoute` (called before `AlwBefore` / `RouteOrig`). Only routes that are about to be followed are inspected, so reachability-only plans never move a Sim.
- **Strict household exemption:** `HouseholdExempt(sim) || IsPlayerSim(sim) || sim == PlumbBob.SelectedActor` is evaluated first. Household, selected, selectable, and unknown-scope Sims are always rejected (`kExempt`, counter `4963`) and never counted as `would` or `done`.
- **Observe mode when off:** When `alibiindoor` is `false` (default), qualifying unseen indoor exits still run the eligibility gate and increment `kAliWould` (`4961`) without sleeping or moving the Sim.
- **Actor scope (`AlibiIndoorCore.ActorEligible`):** Human NPC currently indoors (`!sim.IsOutside` and `!LotManager.RoomIdIsOutside(sim.RoomId)`), whose planned route ends outside or on another lot, on foot and alone (rejects pets, horses, held / carrying toddlers or pets / riding / in-vehicle via `UfHeld`, followers, and `GoHereWith` groups).
- **Dormant land-lot scope (`AlibiIndoorCore.LotEligible`):** Dormant, non-camera land lot above ground (`level >= 0`) with no player/household Sim present. Rejects world lot, active lot, active household lot, player-focused or seen lots (`UfLotSeen`), houseboats (`IsHouseboatLot()`), resorts (`ResortManager != null`), tombs (`TombRoomManager != null` or `TombRoomManager.IsObjectInATombRoom`), and basements (`level < 0`).
- **Room connectivity:** Verifies `HrReachesOutside(lot, sim.RoomId, sim, out visited) == true` (read-only portal BFS from `HiddenRoom.cs`) so a Sim in a truly walled-in or disconnected room is never teleported out (`kDisconnected`, counter `4966`).
- **Camera safety:** Checks both the Sim's current position and the target exterior portal / route end through `UcOnScreen` and `CamSafe` (`CsDecide`).
- **Realistic walk-time sleep (`AlibiIndoorCore.EstimateWalkSeconds`):** Sleeps `clamp(distM / kAlibiIndoorWalkSpeedMps, kAlibiIndoorMinSec, kAlibiIndoorMaxSec)` in 15-tick (`0.5` sim-minute) chunks rather than instant zero-time teleportation.
- **Post-sleep guardrails (`AlibiIndoorCore.GuardrailRecheck`):** Re-checks switch state, Sim destruction / exit reason (`HasExitReason()`), household exemption, `CamSafe`, and lot dormancy on every sleep chunk and again after resolving `SafeSpot` near `lot.EntryPoint()`. If the camera approaches or the interaction cancels during the sleep, the shortcut aborts cleanly (`kAliAbort`, counter `4968`) and falls back to normal EA routing. If `r.Replan()` fails after placement, the Sim is placed back at its original indoor position and replanned cleanly.

## 3. Tunables, counters, check

| Tunable | Default | Meaning |
|---|---|---|
| `kAlibiIndoor` | `false` | switch `alibiindoor` (runtime toggleable via `ag.mjs patches '{"alibiindoor":true}'`) |
| `kAlibiIndoorMinM` | `4` | shortest indoor distance to exterior portal (m) eligible for shortcut |
| `kAlibiIndoorWalkSpeedMps` | `1.5` | assumed indoor walk speed (m/s) for realistic walk-time sleep |
| `kAlibiIndoorMinSec` | `2` | minimum simulated walk-time sleep (1x-seconds / sim-minutes) |
| `kAlibiIndoorMaxSec` | `30` | maximum simulated walk-time sleep (1x-seconds / sim-minutes) |

Counters `4960-4969` (`docs/registry.md`, `kCounterSlots` bumped `4960 -> 4970`):

- `4960`: indoor exit routes checked
- `4961`: eligible indoor exits in observe mode (`alibiindoor=false`)
- `4962`: indoor shortcuts committed
- `4963`: rejected by household / selected / unknown-scope exemption
- `4964`: rejected by on-screen / `CamSafe`
- `4965`: rejected by lot eligibility or actor scope
- `4966`: rejected by room connectivity (walled-in / disconnected room)
- `4967`: rejected by short/invalid distance or no safe exterior spot
- `4968`: aborted during/after sleep or failed exterior replan (fell back to EA routing)
- `4969`: caught errors

`AlibiIndoorCheck "result"` prints counters and last action/error; `AlibiIndoorCheck "run"` evaluates `AlibiIndoorCore` rules.

## 4. Verification

- Offline C# self-test: `tools/selftest/alibiindoor/run.ts` (`AlibiIndoorTest.cs` + `AlibiIndoorCore.cs`) — covers `Decide`, `LotEligible`, `ActorEligible`, `EstimateWalkSeconds`, and `GuardrailRecheck`.
- Pending: Windows `.NET Framework csc.exe` package build (`tools/setup/build-fixes.ts`) and live in-game A/B harness verification (`alibiindoor=false` vs `alibiindoor=true`).

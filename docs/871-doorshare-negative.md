# 871. DoorShare negative ("locked") class-shared caching

Written 2026-11-29. Extends `[RouteSnap] DoorShare` (`docs/674`) so class-wide `"locked"` (`PortalLockedCallbackResults.PortalLocked == 1`) answers can share the existing 256×4 `DsTable` and `DsStamps` with zero new binary patch sites. Default OFF (`DoorShareNeg=0`, `kDoorShareNeg=false`).

## 1. Motivation & Design

`docs/674` caches only `"unlocked"` (`2`) answers because a `"locked"` (`1`) answer appends the door to `SimRoutingComponent.LockedDoorsDuringPlan` per plan (`docs/159 §4.1`). For unseen and seen NPCs (scope 2/3, never household/selected/unknown scope), a large fraction of remaining live host calls are repeated locked-door asks (`liveLocked`, `docs/674 §8`).

### 1.1 Row representation & wire protocol
- `DsRow` adds `int32_t ans` (`DS_ANS_UNLOCKED = 2`, `DS_ANS_LOCKED = 1`), keeping the existing 256×4 table (`DS_SETS = 256`, `DS_WAYS = 4`) and 7-word key `(lot, portalOwner, roomFrom, roomTo, initialLocked)`.
- UserDiag op 41 carries `DS_NOTE_LOCKED = 0x100` (`DoorShareCore.kNoteLocked`) in the high byte of its 16-bit payload `hi` (`kind = hi & 0xFF`). Older `ts3fixes` packages leave bit `0x100` clear (`0` = unlocked).
- `HcDoorEnter` (`hostcalls.cpp`) returns `ds.ans` instead of hardcoding `2`.

### 1.2 Which locked answers are class-wide (`DoorShareCore.KindNeg`)
An ask that returned `PortalLocked (1)` is marked shareable only when `Lot.mOnPortalPathPlanHandler` is `Sim.OnPortalPathPlan` alone, `World.mOnPortalLocked_Delegate` is `LotManager.PortalLockedCallback` alone, and:
- **No-actor router** (`actor == null`, `DS_KIND_NOACTOR`): `Sim.OnPortalPathPlan` does nothing; locked came purely from `initialLocked` (in the key).
- **Non-household ordinary Sim** (`DshWhy(actor) == 0`, `!IsPlayerSim(actor)`):
  - **Inert portal** (`!special && !isDoor && initialLocked`, `DS_KIND_INERT`): handler names no rule; locked came purely from `initialLocked`.
  - **Plain `Door` with `CommonDoor.IsAllowedThrough`** (`!special && isDoor && commonRule`, `DS_KIND_DOOR`):
    - `initialLocked == true`: locked in `Sim.OnPortalPathPlan` before `IsAllowedThrough`.
    - `lot.IsRoomHidden(from) || lot.IsRoomHidden(to)`: checked before fire and lock type; cleared by `DS_SRC_HIDDEN` (`lot` stamp).
    - `door.LockType == CommonDoor.tLock.Anybody`: the only remaining locked cause is `mOneWayDestinationRoomId`, checked before fire; cleared by `DS_SRC_LOCK` (`owner` stamp).
    - `!fireOnLot && (lockNobody || lockActiveHh)`: `CommonDoor.tLock.Nobody` locks every ordinary Sim; `SelectedHousehold` / `SelectedActor` whose `LockOwner.Household == Household.ActiveHousehold` locks every non-household ordinary Sim (scope 2/3).
  - Never marked: `OwnerList`, `VIPRoom`, `Pets`, NPC-household `SelectedHousehold`/`SelectedActor`, custom `IsAllowedThrough` (`DoorSingleGender`, `Turnstile`), special portals (`FirefighterPole`, `IBoxStall`, `IHorseJump`, `ElevatorDoors`, `DivingBoard`, `Ladder`), inert portals with `initialLocked == false`, or any lock-type-dependent door while `lot.IsFireOnLot()` is true.
  - **No-actor class isolation (`DsKindForAns`):** a `DS_KIND_DOOR` locked row speaks only for `DS_CLS_ORDINARY`, never for `DS_CLS_NOACTOR` (since `Sim.OnPortalPathPlan` does not run for no-actor routers, a door locked by `CommonDoor.IsAllowedThrough` is still unlocked for a no-actor router when `initialLocked == 0`). No-actor routers may consume `DS_KIND_NOACTOR` and `DS_KIND_INERT` locked rows only.

### 1.3 Strict Household Exemption & Overrides
- `DsMayTakeAns` forces `household = 0` for `DS_ANS_LOCKED` rows: scope `0` (unknown) and scope `1` (household/selected) **never** receive a cached negative answer, even when `DoorShareHousehold=1` or `[Experimental] HouseholdToo=1`.
- Household/selected Sims never emit negative notes (`DshNoteNeg`), never write negative rows, and passing their own `SelectedHousehold` door neither counts as `negDisagree` nor drops the NPC negative row.
- Player commands (`DS_C_COMMAND`) and non-ordinary overrides (`DS_WHY_IGNORELOCKS`, `DS_WHY_SERVICE`, `DS_WHY_PROPRIETOR`, `DS_WHY_STRAY`, `DS_WHY_HORSE`, `DS_WHY_MUMMY`, `DS_WHY_NODESC`, `DS_WHY_NOOP`) are never served from a negative row.
- **Side-effect note:** When `DoorShareNeg=2` serves a cached locked answer to an NPC, `SimRoutingComponent.LockedDoorsDuringPlan.Add(door)` is skipped for that ask (household/selected Sims are strictly exempt).

### 1.4 Invalidation
Reuses 100% of `DsStamps` (`owner[2048]`, `lot[256]`, `global`):
- `DS_SRC_LOCK`, `DS_SRC_OWNERLIST`, portal ICs 4–11 -> `owner` stamp.
- `DS_SRC_LOTHANDLER`, `DS_SRC_HIDDEN`, IC 14 -> `lot` stamp.
- World events (5, 7, 9, 0x0A, 0x0D, 0x0E), `OnExitBuildBuy` (IC 22), unknown sources -> `global` stamp.
- `DsSrcScopeNeg`: when `negMode != 0`, `DS_SRC_FIRE`, `DS_SRC_FIREBUFF`, and `DS_SRC_HOUSEHOLD` also bump `global` (when `negMode == 0`, they remain `DS_SC_NONE` for zero behavior change).
- **Active household switches (`DoorShare.cs`):** `DshCheckActiveHh()` tracks `sDshLastActiveHh` (reset on world load) in `DshRouteSend` and `DshNoteNeg` and calls `DoorGenBump(kSrcHousehold, 0)` whenever `Household.ActiveHousehold` changes.
- **Runtime A/B toggle (`doorshare.cpp`):** `g_dsNegLast` tracks the last observed `negMode` (and clears on fire/household bumps while `negMode == 0`); any `0 -> nonzero` transition increments `g_dsStamps.global` before `DsGenOf`/`DsFind` so rows cached before an off window cannot survive stale across a `2 -> 0 -> 2` toggle.

## 2. Switches & Counters

| Switch | Default | Values |
|---|---|---|
| `[RouteSnap] DoorShareNeg` (`ts3native.ini`) | `0` | `0` off (zero behavior change), `1` shadow (`negWould` / `negAgree` / `negDisagree`, never serves), `2` serve locked (`1`) for NPCs (1-in-`DoorShareCheck` sampled re-ask; any mismatch turns `negMode = 0`) |
| `doorshareneg` (`Instantiator.kDoorShareNeg`, `ts3fixes`) | `false` | runtime toggleable; requires `doorgen` and `doorshare` |

Appended to `ts3native_doorshare` (`DoorShareCounters`, no change to `ts3native_counters` or `TS3NATIVE_VERSION`):
`negMode`, `negHits`, `negWould`, `negAgree`, `negDisagree`, `negPuts[DS_KINDS]`, `negNoTake[DS_TAKE_WHYS]`.

## 3. Verification Status
- **Offline self-tests (passed):**
  - 32-bit freestanding Linux host test (`native/ts3native/doorshare-host-test.cpp` + `doorshare-test.h`): unlocked/locked separation, strict household exemption (including with `DoorShareHousehold=1`), `DS_C_COMMAND` & `DS_WHY_*` overrides, shadow agree/disagree, serve mode & mismatch self-disable, stamp invalidation (`owner`, `lot`, `global`, `fire`, `household`), zero behavior change at `DoorShareNeg=0`.
  - C# self-test (`tools/selftest/doorshare/run.ts`): `kNoteLocked` wire constant and `DoorShareCore.KindNeg` positive/negative controls.
- **Pending:** MSVC 32-bit DLL build and Windows live A/B shadow + serve harness run.

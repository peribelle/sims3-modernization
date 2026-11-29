using System;
using System.Collections.Generic;
using Sims3.Gameplay;
using Sims3.Gameplay.Actors;
using Sims3.Gameplay.CAS;
using Sims3.Gameplay.Controllers;
using Sims3.Gameplay.Core;
using Sims3.Gameplay.Interactions;
using Sims3.Gameplay.Interfaces;
using Sims3.Gameplay.Utilities;
using Sims3.SimIFace;

namespace Ts3Fixes
{
    // docs/873 alibiindoor / alibiindoorlog: unseen dormant-lot indoor exit shortcut (Phase 2 Tier-2 counterpart to alibiwalk, docs/691).
    // At SimRoutingComponent.DoRoute with a successful plan (through BuRouteHook.AlwRoute in BlockedUse.cs): when an unseen
    // human NPC is indoors on a dormant, non-camera land lot (never active/player lot, houseboat, resort, tomb, apartment/shell, or basement)
    // and its planned route exits to the exterior, verify room connectivity to the outside (HrReachesOutside), sleep a
    // realistic clamped indoor walk duration in short chunks (re-checking CamSafe, HouseholdExempt, cancellation, world/travel,
    // Sim state, and lot dormancy), then place the Sim at a safe exterior spot near lot.EntryPoint() and replan the remainder
    // of the route. If the camera approaches or the interaction cancels during the sleep, abort cleanly and fall back to normal EA routing.
    // Default OFF (alibiindoor=false, alibiindoorlog=false): early-returns with zero work or CamSafe counter mutation when both
    // switches are off. With alibiindoorlog=true alone, runs observe mode (counts qualifying exits in kAliWould). Zero save data,
    // zero native detours. Counters 4960-4969. AlibiIndoorCheck result | run.
    public static partial class Fixes
    {
        const int kAliChecks = 4960, kAliWould = 4961, kAliDone = 4962, kAliExempt = 4963, kAliSeen = 4964,
            kAliLotOrScope = 4965, kAliDisconnected = 4966, kAliShort = 4967, kAliAbort = 4968, kAliErrors = 4969;
        const uint kAliSleepChunkTicks = 15u;  // 0.5 sim-min chunks so camera approach / cancel aborts promptly
        static string sAliLast = "", sAliLastError = "";
        static int sAliUndoFailLog;

        static void AliError(Exception e)
        {
            sAliLastError = e.GetType().Name + ": " + e.Message;
            if (PatchCounters()[kAliErrors]++ < 5) DiagLine("alibiindoor: error " + sAliLastError + " " + e.StackTrace);
        }

        // Strict household/selected/unknown-scope exemption (both HouseholdExempt and IsPlayerSim so HouseholdToo never lifts a teleport).
        static bool AliExempt(Sim sim)
        {
            return sim == null || HouseholdExempt(sim) || IsPlayerSim(sim) || sim == PlumbBob.SelectedActor;
        }

        // Dormant land-lot check: unseen lot with no player/household Sim present on it.
        static bool AliLotDormant(Lot lot)
        {
            if (lot == null || lot.IsWorldLot || lot.IsActive || AlwActiveLot(lot)) return false;
            Household act = Household.ActiveHousehold;
            if (act != null && (lot.Household == act || lot == act.LotHome)) return false;
            if (UfLotSeen(lot)) return false;
            List<Sim> sims = lot.GetAllActors();
            for (int i = 0; i < sims.Count; i++)
            {
                Sim s = sims[i];
                if (s == null || s.HasBeenDestroyed) continue;
                if (AliExempt(s)) return false;
            }
            return true;
        }

        static bool AliLotOk(Sim sim, Lot lot)
        {
            if (lot == null || lot.IsWorldLot) return false;
            bool activeOrPlayer = AlwActiveLot(lot) || lot.IsActive || (Household.ActiveHousehold != null && lot.Household == Household.ActiveHousehold);
            bool dormant = !activeOrPlayer && AliLotDormant(lot);
            bool houseboat = lot.IsHouseboatLot();
            bool resort = lot.ResortManager != null;
            bool tomb = lot.TombRoomManager != null || TombRoomManager.IsObjectInATombRoom(sim);
            bool apartmentOrShell = lot.IsApartmentLot || (lot.BuildableShells != null && lot.BuildableShells.Length > 0);
            return AlibiIndoorCore.LotEligible(!lot.IsWorldLot, activeOrPlayer, dormant, houseboat, resort, tomb, apartmentOrShell, sim.Level);
        }

        static int AliRecheck(Sim sim, Lot lot, Route r, Vector3 portal, Vector3 end)
        {
            bool enabled = ShortcutOn("alibiindoor");
            bool gone = sim == null || sim.HasBeenDestroyed || sim.HasExitReason() || sim.LotCurrent != lot
                || WorldGone() || GameStates.IsTravelling || sim.IsOutside || LotManager.RoomIdIsOutside(sim.RoomId) || UfHeld(sim);
            if (gone || !enabled)
                return AlibiIndoorCore.GuardrailRecheck(enabled, gone, false, false, false, false);
            bool exempt = AliExempt(sim);
            bool onScreen = UcOnScreen(sim);
            bool camSafe = !onScreen && CsDecide(sim, false, r != null ? r.DestObj as IHasScriptProxy : null, portal, end);
            bool lotOk = AliLotOk(sim, lot);
            return AlibiIndoorCore.GuardrailRecheck(enabled, false, exempt, onScreen, camSafe, lotOk);
        }

        // Called by BuRouteHook.AlwRoute (BlockedUse.cs) before AlwBefore / RouteOrig for a successful plan.
        internal static void AliBefore(Sim sim, Route r)
        {
            bool enabled = ShortcutOn("alibiindoor");
            if (!enabled && !ShortcutOn("alibiindoorlog")) return;
            int[] c = PatchCounters();
            Vector3 from = Vector3.Invalid, fwd = Vector3.Invalid;
            bool moved = false;
            try
            {
                if (sim == null || sim.HasBeenDestroyed || r == null || !sim.IsHuman) return;
                Lot lot = sim.LotCurrent;
                if (lot == null || lot.IsWorldLot || sim.IsOutside || LotManager.RoomIdIsOutside(sim.RoomId)) return;
                uint n = r.GetNumPaths();
                if (n == 0 || n > 64) return;
                Vector3 end = Vector3.Invalid;
                r.GetPathEndPoint(n - 1, ref end);
                if (!BuValid(end)) return;
                Lot endLot = LotManager.GetLotAtPoint(end);
                bool exitsToExterior = (endLot != lot) || LotManager.RoomIdIsOutside(World.GetRoomId(end));
                if (!exitsToExterior) return;

                c[kAliChecks]++;
                bool exempt = AliExempt(sim);
                if (exempt) { c[kAliExempt]++; return; }

                InteractionInstance inst = sim.CurrentInteraction;
                string name = inst != null ? inst.GetType().Name : "(none)";
                List<Sim> fol = inst is Sims3.Gameplay.Abstracts.RabbitHole.IRabbitHoleFollowers ? ((Sims3.Gameplay.Abstracts.RabbitHole.IRabbitHoleFollowers)inst).SimFollowers
                    : inst is GoHome ? ((GoHome)inst).SimFollowers : inst is GoToLot ? ((GoToLot)inst).Followers : null;
                bool held = UfHeld(sim);
                bool hasGroup = (fol != null && fol.Count > 0) || (inst != null && inst.PartOfGoHereSituation)
                    || sim.Autonomy == null || sim.Autonomy.SituationComponent == null
                    || sim.Autonomy.SituationComponent.InSituationOfType(typeof(Sims3.Gameplay.Objects.Vehicles.GoHereWithSituation));
                bool actorOk = AlibiIndoorCore.ActorEligible(sim.IsHuman, !sim.IsOutside, exitsToExterior, held, hasGroup);
                bool lotOk = actorOk && AliLotOk(sim, lot);

                bool roomsConnected = false;
                if (actorOk && lotOk)
                {
                    int visited;
                    roomsConnected = HrReachesOutside(lot, sim.RoomId, sim, out visited) == true;
                }

                Vector3 portal = lot.EntryPoint();
                bool portalOk = BuValid(portal) && LotManager.RoomIdIsOutside(World.GetRoomId(portal));
                float distM = portalOk ? (portal - sim.Position).Length() : 0f;

                bool onScreen = false;
                bool camSafe = false;
                if (actorOk && lotOk && roomsConnected && portalOk && distM >= Instantiator.kAlibiIndoorMinM)
                {
                    onScreen = UcOnScreen(sim);
                    camSafe = !onScreen && CsDecide(sim, false, r.DestObj as IHasScriptProxy, portal, end);
                }

                int v = AlibiIndoorCore.Decide(enabled, exempt, actorOk, lotOk, roomsConnected, distM, Instantiator.kAlibiIndoorMinM, onScreen, camSafe);
                if (v == AlibiIndoorCore.kExempt) { c[kAliExempt]++; return; }
                if (v == AlibiIndoorCore.kScope || v == AlibiIndoorCore.kLot) { c[kAliLotOrScope]++; return; }
                if (v == AlibiIndoorCore.kDisconnected) { c[kAliDisconnected]++; return; }
                if (v == AlibiIndoorCore.kShort) { c[kAliShort]++; return; }
                if (v == AlibiIndoorCore.kSeen) { c[kAliSeen]++; return; }
                if (v == AlibiIndoorCore.kWould) { c[kAliWould]++; return; }
                if (v != AlibiIndoorCore.kAct) return;

                // Realistic indoor walk-time sleep (in short chunks so camera approach / cancellation aborts promptly).
                float walkSec = AlibiIndoorCore.EstimateWalkSeconds(distM, Instantiator.kAlibiIndoorWalkSpeedMps, Instantiator.kAlibiIndoorMinSec, Instantiator.kAlibiIndoorMaxSec);
                long totalTicks = SimClock.ConvertToTicks(walkSec, TimeUnit.Minutes);
                if (totalTicks < 1L) totalTicks = 1L;
                long slept = 0L;
                while (slept < totalTicks)
                {
                    long rem = totalTicks - slept;
                    uint step = rem > kAliSleepChunkTicks ? kAliSleepChunkTicks : (uint)rem;
                    if (step == 0u) step = 1u;
                    Simulator.Sleep(step);
                    slept += step;
                    if (AliRecheck(sim, lot, r, portal, end) != AlibiIndoorCore.kCommit)
                    {
                        c[kAliAbort]++;
                        return;
                    }
                }

                // Resolve a safe exterior placement spot near lot.EntryPoint() and run final guardrail recheck.
                Vector3 pos, placeFwd;
                if (!SafeSpot(sim, lot, portal, out pos, out placeFwd, "alibiindoor", true)
                    || !BuValid(pos) || !LotManager.RoomIdIsOutside(World.GetRoomId(pos)))
                {
                    c[kAliShort]++;
                    return;
                }
                if (AliRecheck(sim, lot, r, pos, end) != AlibiIndoorCore.kCommit)
                {
                    c[kAliAbort]++;
                    return;
                }

                from = sim.Position; fwd = sim.ForwardVector;
                Vector3 dir = end - pos;
                dir.y = 0f;
                if (dir.LengthSqr() < 1e-4f) dir = placeFwd;
                PlaceSim(sim, pos, dir, "alibiindoor " + name);
                moved = true;
                RoutePlanResult res = r.Replan();
                if (res.Succeeded())
                {
                    c[kAliDone]++;
                    sAliLast = sim.FullName + " " + name + ": " + distM.ToString("0.0") + " m indoor exit (" + walkSec.ToString("0.0") + "s) to " + BuAt(pos);
                    return;
                }

                // Replan from exterior portal failed: undo cleanly and let normal EA routing run.
                c[kAliAbort]++;
                PlaceSim(sim, from, fwd, "alibiindoor undo " + name);
                moved = false;
                RoutePlanResult undoRes = r.Replan();
                if (!undoRes.Succeeded())
                {
                    if (sAliUndoFailLog++ < 5)
                        DiagLine("alibiindoor: undo replan failed " + sim.FullName + " " + name + ": exterior " + res.mType + ", undo " + undoRes.mType);
                    sAliLast = sim.FullName + " " + name + ": exterior replan " + res.mType + ", undo replan failed (" + undoRes.mType + ")";
                }
                else
                {
                    sAliLast = sim.FullName + " " + name + ": exterior replan " + res.mType + ", undone";
                }
            }
            catch (ResetException) { throw; }
            catch (Exception e)
            {
                AliError(e);
                if (moved && from != Vector3.Invalid)
                {
                    try
                    {
                        PlaceSim(sim, from, fwd, "alibiindoor undo");
                        RoutePlanResult undoRes = r.Replan();
                        if (!undoRes.Succeeded() && sAliUndoFailLog++ < 5)
                            DiagLine("alibiindoor: catch undo replan failed " + sim.FullName + ": " + undoRes.mType);
                    }
                    catch (ResetException) { throw; }
                    catch (Exception) { }
                }
            }
        }

        // AlibiIndoorCheck: "result" prints counters and last action/error; "run" evaluates AlibiIndoorCore (no game state).
        public static object AlibiIndoorCheck(string what)
        {
            try
            {
                int[] c = PatchCounters();
                string sw = "alibiindoor " + (ShortcutOn("alibiindoor") ? "on" : "off")
                    + ", alibiindoorlog " + (ShortcutOn("alibiindoorlog") ? "on" : "off")
                    + ", camsafe " + (ShortcutOn("camsafe") ? "on" : "off")
                    + ", min " + Instantiator.kAlibiIndoorMinM + " m, speed " + Instantiator.kAlibiIndoorWalkSpeedMps + " m/s"
                    + ", clamp " + Instantiator.kAlibiIndoorMinSec + "-" + Instantiator.kAlibiIndoorMaxSec + " s";
                string counts = "checks " + c[kAliChecks] + ", would " + c[kAliWould] + ", done " + c[kAliDone]
                    + ", exempt " + c[kAliExempt] + ", seen " + c[kAliSeen] + ", lot/scope " + c[kAliLotOrScope]
                    + ", disconnected " + c[kAliDisconnected] + ", short/nospot " + c[kAliShort]
                    + ", aborted " + c[kAliAbort] + ", errors " + c[kAliErrors];
                if (what == "result")
                    return "alibiindoor result (" + sw + "): " + counts
                        + (sAliLast.Length > 0 ? "; last " + sAliLast : "")
                        + (sAliLastError.Length > 0 ? "; error " + sAliLastError : "");
                bool ok = AlibiIndoorCore.Decide(true, false, true, true, true, 12f, 4f, false, true) == AlibiIndoorCore.kAct
                    && AlibiIndoorCore.Decide(false, false, true, true, true, 12f, 4f, false, true) == AlibiIndoorCore.kWould
                    && AlibiIndoorCore.Decide(true, true, true, true, true, 12f, 4f, false, true) == AlibiIndoorCore.kExempt
                    && AlibiIndoorCore.Decide(true, false, true, true, false, 12f, 4f, false, true) == AlibiIndoorCore.kDisconnected
                    && AlibiIndoorCore.Decide(true, false, true, true, true, 12f, 4f, false, false) == AlibiIndoorCore.kSeen
                    && AlibiIndoorCore.EstimateWalkSeconds(15f, 1.5f, 2f, 30f) == 10f
                    && AlibiIndoorCore.GuardrailRecheck(true, false, false, false, false, true) == AlibiIndoorCore.kAbortSeen;
                return "alibiindoor check (" + sw + "): rules " + (ok ? "ok" : "BAD") + "; " + counts;
            }
            catch (Exception e) { return "AlibiIndoorCheck: " + e.GetType().Name + ": " + e.Message; }
        }
    }
}

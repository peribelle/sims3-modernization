using System;
using Ts3Fixes;

// Offline checks of AlibiIndoorCore (alibiindoor, docs/873): eligibility gate, strict household exemption,
// lot/actor/room-connectivity filters, realistic walk-time clamping, and post-sleep guardrail recheck.
static class AlibiIndoorTest
{
    static int sFail, sRun;

    static void Check(bool ok, string what)
    {
        sRun++;
        if (!ok) { sFail++; Console.WriteLine("FAIL " + what); }
    }

    static bool Near(float a, float b) { return Math.Abs(a - b) < 1e-4f; }

    static int Main()
    {
        // 1. Decide: enabled vs observe mode (disabled)
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, 15f, 4f, false, true) == AlibiIndoorCore.kAct, "eligible & enabled: act");
        Check(AlibiIndoorCore.Decide(false, false, true, true, true, 15f, 4f, false, true) == AlibiIndoorCore.kWould, "eligible & disabled: would (observe mode)");
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, 4f, 4f, false, true) == AlibiIndoorCore.kAct, "exact minDistM boundary: act");

        // 2. Strict household/selected/unknown-scope exemption (evaluated first, even when disabled)
        Check(AlibiIndoorCore.Decide(true, true, true, true, true, 15f, 4f, false, true) == AlibiIndoorCore.kExempt, "household exempt when enabled");
        Check(AlibiIndoorCore.Decide(false, true, true, true, true, 15f, 4f, false, true) == AlibiIndoorCore.kExempt, "household exempt when disabled (never counts as would)");
        Check(AlibiIndoorCore.Decide(true, true, false, false, false, 0f, 4f, true, false) == AlibiIndoorCore.kExempt, "household exempt takes precedence over other rejections");

        // 3. Camera visibility & CamSafe guard-band rejections
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, 15f, 4f, true, true) == AlibiIndoorCore.kSeen, "onScreen rejected");
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, 15f, 4f, false, false) == AlibiIndoorCore.kSeen, "camSafe false rejected");
        Check(AlibiIndoorCore.Decide(false, false, true, true, true, 15f, 4f, false, false) == AlibiIndoorCore.kSeen, "seen rejected before observe-mode would");

        // 4. Room connectivity (never teleport out of a walled-in / disconnected room)
        Check(AlibiIndoorCore.Decide(true, false, true, true, false, 15f, 4f, false, true) == AlibiIndoorCore.kDisconnected, "disconnected room rejected");
        Check(AlibiIndoorCore.Decide(false, false, true, true, false, 15f, 4f, false, true) == AlibiIndoorCore.kDisconnected, "disconnected room not counted as would");

        // 5. Distance validation
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, 3.99f, 4f, false, true) == AlibiIndoorCore.kShort, "below minDistM rejected");
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, 0f, 4f, false, true) == AlibiIndoorCore.kShort, "zero distance rejected");
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, -5f, 4f, false, true) == AlibiIndoorCore.kShort, "negative distance rejected");
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, float.NaN, 4f, false, true) == AlibiIndoorCore.kShort, "NaN distance rejected");
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, float.PositiveInfinity, 4f, false, true) == AlibiIndoorCore.kShort, "Infinity distance rejected");
        Check(AlibiIndoorCore.Decide(true, false, true, true, true, 10f, 0f, false, true) == AlibiIndoorCore.kShort, "non-positive minDistM rejected");

        // 6. Lot eligibility predicate (dormant land lot only; reject active/player, world, houseboat, resort, tomb, apartment/shell, basement)
        Check(AlibiIndoorCore.LotEligible(true, false, true, false, false, false, false, 0), "dormant ground-floor land lot: ok");
        Check(AlibiIndoorCore.LotEligible(true, false, true, false, false, false, false, 2), "dormant upper-floor land lot: ok");
        Check(!AlibiIndoorCore.LotEligible(false, false, true, false, false, false, false, 0), "world lot rejected");
        Check(!AlibiIndoorCore.LotEligible(true, true, true, false, false, false, false, 0), "active/player lot rejected");
        Check(!AlibiIndoorCore.LotEligible(true, false, false, false, false, false, false, 0), "non-dormant lot rejected");
        Check(!AlibiIndoorCore.LotEligible(true, false, true, true, false, false, false, 0), "houseboat rejected");
        Check(!AlibiIndoorCore.LotEligible(true, false, true, false, true, false, false, 0), "resort rejected");
        Check(!AlibiIndoorCore.LotEligible(true, false, true, false, false, true, false, 0), "tomb rejected");
        Check(!AlibiIndoorCore.LotEligible(true, false, true, false, false, false, true, 0), "apartment / high-rise shell rejected");
        Check(!AlibiIndoorCore.LotEligible(true, false, true, false, false, false, false, -1), "basement (level < 0) rejected");
        Check(AlibiIndoorCore.Decide(true, false, true, false, true, 15f, 4f, false, true) == AlibiIndoorCore.kLot, "ineligible lot returns kLot");

        // 7. Actor eligibility predicate (human, indoors, exiting, not held/carrying/riding, no followers/group)
        Check(AlibiIndoorCore.ActorEligible(true, true, true, false, false), "human NPC indoors exiting alone: ok");
        Check(!AlibiIndoorCore.ActorEligible(false, true, true, false, false), "non-human (pet/horse) rejected");
        Check(!AlibiIndoorCore.ActorEligible(true, false, true, false, false), "already outside rejected");
        Check(!AlibiIndoorCore.ActorEligible(true, true, false, false, false), "indoor-to-indoor route rejected");
        Check(!AlibiIndoorCore.ActorEligible(true, true, true, true, false), "carrying toddler/pet or riding mount rejected");
        Check(!AlibiIndoorCore.ActorEligible(true, true, true, false, true), "followers / group walk rejected");
        Check(AlibiIndoorCore.Decide(true, false, false, true, true, 15f, 4f, false, true) == AlibiIndoorCore.kScope, "ineligible actor returns kScope");

        // 8. Realistic walk-time calculator (EstimateWalkSeconds)
        Check(Near(AlibiIndoorCore.EstimateWalkSeconds(15f, 1.5f, 2f, 30f), 10f), "15m at 1.5 m/s = 10s");
        Check(Near(AlibiIndoorCore.EstimateWalkSeconds(1f, 1.5f, 2f, 30f), 2f), "short distance clamped to minSec (never instant 0s)");
        Check(Near(AlibiIndoorCore.EstimateWalkSeconds(100f, 1.5f, 2f, 30f), 30f), "long distance clamped to maxSec");
        Check(Near(AlibiIndoorCore.EstimateWalkSeconds(0f, 1.5f, 2f, 30f), 2f), "zero distance returns minSec");
        Check(Near(AlibiIndoorCore.EstimateWalkSeconds(float.NaN, 1.5f, 2f, 30f), 2f), "NaN distance returns minSec");
        Check(Near(AlibiIndoorCore.EstimateWalkSeconds(15f, 0f, 2f, 30f), 30f), "zero speed safely clamps to maxSec");
        Check(Near(AlibiIndoorCore.EstimateWalkSeconds(15f, -2f, 2f, 30f), 30f), "negative speed safely clamps to maxSec");
        Check(Near(AlibiIndoorCore.EstimateWalkSeconds(15f, 1.5f, 10f, 5f), 10f), "inverted bounds normalize maxSec to minSec");

        // 9. Post-sleep guardrail recheck
        Check(AlibiIndoorCore.GuardrailRecheck(true, false, false, false, true, true) == AlibiIndoorCore.kCommit, "all guardrails hold: commit");
        Check(AlibiIndoorCore.GuardrailRecheck(false, false, false, false, true, true) == AlibiIndoorCore.kAbortCancelled, "switch turned off mid-sleep: abort");
        Check(AlibiIndoorCore.GuardrailRecheck(true, true, false, false, true, true) == AlibiIndoorCore.kAbortCancelled, "interaction cancelled / Sim destroyed mid-sleep: abort");
        Check(AlibiIndoorCore.GuardrailRecheck(true, false, true, false, true, true) == AlibiIndoorCore.kAbortExempt, "became household/selected mid-sleep: abort");
        Check(AlibiIndoorCore.GuardrailRecheck(true, false, false, true, true, true) == AlibiIndoorCore.kAbortSeen, "Sim came on screen mid-sleep: abort");
        Check(AlibiIndoorCore.GuardrailRecheck(true, false, false, false, false, true) == AlibiIndoorCore.kAbortSeen, "camera entered CamSafe margin mid-sleep: abort");
        Check(AlibiIndoorCore.GuardrailRecheck(true, false, false, false, true, false) == AlibiIndoorCore.kAbortLot, "lot became active/non-dormant mid-sleep: abort");

        Console.WriteLine("alibiindoor selftest: " + (sRun - sFail) + "/" + sRun + " passed");
        return sFail == 0 ? 0 : 1;
    }
}

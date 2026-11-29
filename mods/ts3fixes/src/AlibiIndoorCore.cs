using System;

namespace Ts3Fixes
{
    // Game-independent rules of alibiindoor (AlibiIndoor.cs, docs/873): unseen NPC indoor-to-exterior exit shortcut
    // on dormant land lots, with realistic simulated walk-time sleep and post-sleep guardrails.
    // Offline selftest: tools/selftest/alibiindoor.
    public static class AlibiIndoorCore
    {
        // Decide(...) verdicts
        public const int kAct = 0;          // eligible & enabled: sleep realistic walk time, recheck guardrails, place at exterior portal
        public const int kWould = 1;        // eligible, but switch disabled (observe mode)
        public const int kExempt = 2;       // household, selected, or unknown-scope Sim (strictly exempt)
        public const int kSeen = 3;         // Sim or target exterior portal is on screen or inside CamSafe margin/hold
        public const int kLot = 4;          // active/player lot, non-land/non-dormant lot, houseboat, resort, tomb, apartment/shell, or basement
        public const int kScope = 5;        // actor out of scope (non-human, not indoors, not exiting, held/carrying/riding, followers/group)
        public const int kDisconnected = 6; // Sim's room has no open portal path to the outside (walled-in / disconnected room)
        public const int kShort = 7;        // distance invalid or shorter than minDistM

        // GuardrailRecheck(...) verdicts after (or during) the realistic walk-time sleep
        public const int kCommit = 0;          // still unseen, eligible, and active: commit exterior placement
        public const int kAbortCancelled = 1;  // switch turned off, Sim destroyed, or interaction cancelled/exit reason
        public const int kAbortExempt = 2;     // Sim became household/selected/unknown scope
        public const int kAbortSeen = 3;       // camera approached or Sim/portal became seen/unsafe
        public const int kAbortLot = 4;        // lot became active, non-dormant, or otherwise ineligible

        // Pure lot eligibility predicate: must be a dormant, non-active/non-player land lot above ground (level >= 0),
        // excluding houseboats, resorts, tombs, and Late Night apartment / high-rise shell lots.
        public static bool LotEligible(bool isLandLot, bool isActiveOrPlayerLot, bool isDormant, bool isHouseboat, bool isResort, bool isTomb, bool isApartmentOrShell, int level)
        {
            return isLandLot && !isActiveOrPlayerLot && isDormant && !isHouseboat && !isResort && !isTomb && !isApartmentOrShell && level >= 0;
        }

        // Pure actor eligibility predicate: human NPC currently indoors on a route exiting to the exterior,
        // on foot and alone (not held/carrying toddlers/pets/ridden mounts, no followers or group walk).
        public static bool ActorEligible(bool isHuman, bool isIndoors, bool exitsToExterior, bool heldOrCarryingOrRiding, bool hasFollowersOrGroup)
        {
            return isHuman && isIndoors && exitsToExterior && !heldOrCarryingOrRiding && !hasFollowersOrGroup;
        }

        // Primary eligibility gate. Strict household exemption is evaluated first so household/selected/unknown Sims
        // never count as kWould or kAct. When !enabled, qualifying unseen indoor exits return kWould (observe mode).
        public static int Decide(
            bool enabled,
            bool householdOrSelected,
            bool actorEligible,
            bool lotEligible,
            bool roomsConnected,
            float distM,
            float minDistM,
            bool onScreen,
            bool camSafe)
        {
            if (householdOrSelected) return kExempt;
            if (!actorEligible) return kScope;
            if (!lotEligible) return kLot;
            if (!roomsConnected) return kDisconnected;
            if (float.IsNaN(distM) || float.IsInfinity(distM) || float.IsNaN(minDistM) || float.IsInfinity(minDistM) || minDistM <= 0f || distM < minDistM)
                return kShort;
            if (onScreen || !camSafe) return kSeen;
            if (!enabled) return kWould;
            return kAct;
        }

        // Realistic indoor walk duration in 1x-speed seconds (sim-minutes in TS3), clamped to [minSec, maxSec].
        // Preserves living-world timing so an unseen NPC never teleports out in zero time.
        public static float EstimateWalkSeconds(float distM, float walkSpeedMps, float minSec, float maxSec)
        {
            if (float.IsNaN(minSec) || float.IsInfinity(minSec) || minSec < 0f) minSec = 0f;
            if (float.IsNaN(maxSec) || float.IsInfinity(maxSec) || maxSec < minSec) maxSec = minSec;
            if (float.IsNaN(distM) || float.IsInfinity(distM) || distM <= 0f) return minSec;
            if (float.IsNaN(walkSpeedMps) || float.IsInfinity(walkSpeedMps) || walkSpeedMps <= 0.01f) return maxSec;
            float sec = distM / walkSpeedMps;
            if (sec < minSec) return minSec;
            if (sec > maxSec) return maxSec;
            return sec;
        }

        // Re-check guardrails during/after the realistic sleep before placing at the exterior portal.
        // Any abort falls back cleanly to normal EA routing without moving the Sim.
        public static int GuardrailRecheck(bool enabled, bool destroyedOrCancelled, bool householdOrSelected, bool onScreen, bool camSafe, bool lotStillEligible)
        {
            if (!enabled || destroyedOrCancelled) return kAbortCancelled;
            if (householdOrSelected) return kAbortExempt;
            if (onScreen || !camSafe) return kAbortSeen;
            if (!lotStillEligible) return kAbortLot;
            return kCommit;
        }
    }
}

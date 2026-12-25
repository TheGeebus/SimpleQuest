// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/QuestPhase.h"


class UQuestStateSubsystem;
class UWorldStateSubsystem;


/**
 * Per-leaf and compound predicates over a quest's WorldState lifecycle facts. Centralizes the
 * FQuestTagComposer::ResolveStateFactTag + UWorldStateSubsystem::HasFact pattern so every site that asks
 * "is this state asserted?" routes through a single named predicate rather than hand-rolling the two-step
 * resolve+probe at the call site.
 *
 * Predicates are side-effect-free - no per-call logging and no tag registration. Null WS or
 * invalid ContextualTag returns false (defensive default for early-shutdown / late-construction call sites).
 *
 * Distinct from FQuestActivationGuard, which evaluates compound activation policy (the diamond + giver-gate
 * + Block decision). These primitives answer the "is this state asserted?" question for callers regardless
 * of whether they're computing an activation guard, a catch-up branch, a designer query, or a deactivation
 * precondition.
 */
namespace FQuestLifecycleQuery
{
    /** True if QuestState.<Tag>.Live is asserted in WS. */
    SIMPLEQUEST_API bool IsLive(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

    /**
	 * True if QuestState.<Tag>.Started is asserted in WS. The append-only "has gone Live at least once" anchor -
	 * unlike Live it is never cleared, so it stays true across inner-node limbo and completion, and is restored
	 * from a save. Answers "has this quest ever begun in the current session?" independent of whether it's still running.
	 */
    SIMPLEQUEST_API bool IsStarted(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

    /** True if QuestState.<Tag>.Completed is asserted in WS. Survives across loop iterations on re-resolvable quests. */
    SIMPLEQUEST_API bool IsCompleted(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

    /** True if QuestState.<Tag>.PendingGiver is asserted in WS - the giver-side waypoint between Activated and Live. */
    SIMPLEQUEST_API bool IsPendingGiver(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

    /** True if QuestState.<Tag>.Deactivated is asserted in WS. Cleared when the node re-enters via its Activate input. */
    SIMPLEQUEST_API bool IsDeactivated(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

    /** True if QuestState.<Tag>.Blocked is asserted in WS. ClearBlocked is the only path back. */
	SIMPLEQUEST_API bool IsBlocked(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

	/**
	 * True when an advancement hold is active on this exact tag. Does NOT walk ancestors - a Step inside a held
	 * container answers false here, because the fact is written on the tag the hold names.
	 *
	 * For "would an activation of this node be held", ask the manager instead: it evaluates ancestry across every tag
	 * perspective the node answers to, which is the question the cascade actually needs answered.
	 */
	SIMPLEQUEST_API bool IsHeld(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

	/**
	 * The placements of a quest that wait for a giver now. A questline that is placed more than once has a copy of each quest inside
	 * it per placement, and the copies share a tag that a giver can name. For a tag that only one quest has, that quest is the only
	 * candidate.
	 */
	SIMPLEQUEST_API TArray<FGameplayTag> GetOfferedPlacements(const UWorldStateSubsystem* WS, const UQuestStateSubsystem* QSS, FGameplayTag QuestTag);

	/** The offered placements that a give would start: their prerequisites are met, and they aren't Blocked. */
	SIMPLEQUEST_API TArray<FGameplayTag> GetEnabledPlacements(const UWorldStateSubsystem* WS, const UQuestStateSubsystem* QSS, FGameplayTag QuestTag);

	/**
	 * True when a give would succeed now: the quest waits for its giver, its prerequisites are met, and it isn't Blocked. The
	 * condition behind FQuestEnabledEvent. The prerequisite status is the one the manager keeps on QSS while a quest is offered.
	 * A tag that several placements share is Enabled while any of them is.
	 */
	SIMPLEQUEST_API bool IsEnabled(const UWorldStateSubsystem* WS, const UQuestStateSubsystem* QSS, FGameplayTag QuestTag);

    /**
     * True if the quest currently has an active lifecycle to interrupt - Live or PendingGiver. Used by
     * SetQuestDeactivated as the precondition to its cleanup work: an "active lifecycle" is the answer to
     * "is there anything here for deactivation to undo?" Correctly handles loopable quests where Completed
     * may co-exist with a freshly-set Live.
     */
    SIMPLEQUEST_API bool HasActiveLifecycle(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

    /**
     * True if the quest is in a terminal state - Completed or Deactivated. This alone doesn't say that the quest is over: one that
     * loops stays Completed while it runs again. Ask HasActiveLifecycle whether it is running now.
     */
	SIMPLEQUEST_API bool IsTerminal(const UWorldStateSubsystem* WS, FGameplayTag QuestTag);

	/**
	 * The single-value read of a node's lifecycle - phase plus coexisting flags - assembled from the WorldState facts and,
	 * when QSS is supplied, the prerequisite cache (bEnabled) and the resolution registry (LatestOutcome). Precedence is
	 * documented on EQuestPhase. Null WS or an invalid tag returns NotReached with every flag false; null QSS leaves
	 * bEnabled false and LatestOutcome empty. Advancement holds are not part of a phase - ask the manager through
	 * IsQuestAdvancementHeld, which walks ancestors; this reads one tag.
	 *
	 * THE ONE PLACE the phase is derived. UQuestStateSubsystem::GetQuestPhase hands it to designers; the catch-up pass
	 * (FQuestCatchUpFanout::ReconstructTag) replays events from it. A new lifecycle fact lands here once.
	 */
	SIMPLEQUEST_API FQuestPhaseSnapshot GetPhase(const UWorldStateSubsystem* WS, const UQuestStateSubsystem* QSS, FGameplayTag QuestTag);
}


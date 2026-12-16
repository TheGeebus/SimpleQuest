// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "Quests/Types/QuestEntryRecord.h"
#include "Quests/Types/QuestObjectiveRuntimeContext.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Quests/Types/SimpleQuestObjectiveSaveState.h"
#include "SimpleQuestSaveSnapshot.generated.h"

USTRUCT()
struct SIMPLEQUEST_API FSimpleQuestDeferredEntryQueue
{
	GENERATED_BODY()

	UPROPERTY(SaveGame)
	TArray<FQuestObjectiveRuntimeContext> Activations;
};

USTRUCT()
struct SIMPLEQUEST_API FSimpleQuestGateForwardHistory
{
	GENERATED_BODY()

	UPROPERTY(SaveGame)
	TSet<FOriginatingEventID> ForwardedEvents;
};

/** A Step has accepted completion and is waiting for its prerequisite before advancing the graph. */
USTRUCT()
struct SIMPLEQUEST_API FSimpleQuestDeferredCompletionState
{
	GENERATED_BODY()

	UPROPERTY(SaveGame)
	FGameplayTag OutcomeTag;

	UPROPERTY(SaveGame)
	FName PathIdentity = NAME_None;

	UPROPERTY(SaveGame)
	FQuestObjectiveTriggerContext CompletionContext;

	UPROPERTY(SaveGame)
	FQuestObjectiveActivationParams ForwardParams;

	/** Live object references in the contexts are cleared before capture. Resolve these paths in the restored world. */
	UPROPERTY(SaveGame)
	TSoftObjectPtr<AActor> CompletionInstigator;

	UPROPERTY(SaveGame)
	TSoftObjectPtr<AActor> TriggeredActor;

	UPROPERTY(SaveGame)
	TSoftObjectPtr<UActorComponent> TriggerComponent;

	UPROPERTY(SaveGame)
	TSoftObjectPtr<AActor> ForwardInstigator;
};

/**
 * Serializable snapshot of all SimpleQuest runtime state, captured via UQuestStateSubsystem::CaptureSnapshot
 * and restored via ApplySnapshot. Consumers embed this in their own USaveGame (a monolithic game save or a
 * dedicated quest one) - the plugin ships no USaveGame subclass. Fields here carry the SaveGame flag to record
 * what is meant to persist; note that the engine's default save path writes every non-transient property whether
 * or not the flag is present, so it cannot be used to keep something out of a save.
 *
 * Layers captured: WorldState facts (the primary state store) and the QSS resolution + entry history registries,
 * including each entry's ActivationParamsSnapshot. The parallel lookup indices (ResolvedOutcomesByQuest, etc.)
 * are NOT stored - they rebuild from the histories on apply.
 */
USTRUCT()
struct SIMPLEQUEST_API FQuestSavedPlacement
{
	GENERATED_BODY()
	UPROPERTY(SaveGame) FSoftObjectPath Root;
	UPROPERTY(SaveGame) FGuid Placement;
	UPROPERTY(SaveGame) FName Route;
	UPROPERTY(SaveGame) FSoftClassPath NodeClass;
	UPROPERTY(SaveGame) FSoftClassPath ObjectiveClass;
	// Version 3. This is the accepted input, independent of alias history.
	UPROPERTY(SaveGame) FQuestObjectiveRuntimeContext Input;
	UPROPERTY(SaveGame) TSoftObjectPtr<AActor> Instigator;
	UPROPERTY(SaveGame) bool bGiverGated = false;
	UPROPERTY(SaveGame) bool bRequiresProgress = false;
	UPROPERTY(SaveGame) bool bLive = false;
	UPROPERTY(SaveGame) bool bOffered = false;
	UPROPERTY(SaveGame) bool bWaiting = false;
	UPROPERTY(SaveGame) bool bCompleting = false;
};

USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FSimpleQuestSaveSnapshot
{
	GENERATED_BODY()

	/** Current schema version. Bump on incompatible layout changes; ApplySnapshot branches on Version. */
	static constexpr int32 CurrentVersion = 3;
	static constexpr bool SupportsVersion(int32 Schema) { return Schema >= 1 && Schema <= CurrentVersion; }
	static constexpr int32 InvalidVersion = -1;

	UPROPERTY(SaveGame)
	// UE omits properties equal to the save object's defaults. Original v1 files
	// may contain no Version tag. CaptureSnapshot explicitly stamps CurrentVersion.
	int32 Version = 1;

	/**
	 * Seconds of play at capture, on the quest clock (UQuestStateSubsystem::GetQuestTime): continuous across level changes
	 * and saved games, pauses excluded. Apply continues the clock from this value. Additive with a zero default, so a
	 * snapshot from before the clock existed restarts it at zero - its recorded timestamps were world-relative and are
	 * no more comparable than they already were.
	 */
	UPROPERTY(SaveGame)
	double PlayTime = 0.0;

	/**
	 * Next value UQuestStateSubsystem will stamp onto FQuestEntryArrival::EntrySequence. Carried so the counter keeps
	 * climbing across a save: restarted at 1 it would hand out numbers the restored history already holds, and two
	 * arrivals sharing a sequence have no order between them. Zero on a snapshot from before this field existed - apply
	 * clamps to 1, and that save's own entries carry no sequence to collide with.
	 */
	UPROPERTY(SaveGame)
	int32 NextEntrySequence = 1;

	/** Layer 1 - UWorldStateSubsystem fact map (running facts, completion, blocked, prereq satisfaction, …). */
	UPROPERTY(SaveGame)
	TMap<FGameplayTag, int32> WorldFacts;

	/** Layer 2 - QSS resolution registry (per-quest outcome history). Outcome/path indices rebuilt on apply. */
	UPROPERTY(SaveGame)
	TMap<FGameplayTag, FQuestResolutionRecord> Resolutions;

	/** Layer 2 - QSS entry registry (per-quest start history). Outcome index rebuilt on apply. */
	UPROPERTY(SaveGame)
	TMap<FGameplayTag, FQuestEntryRecord> Entries;
	
	/**
	 * Soft paths of the questline graphs that were in play when this snapshot was captured. Makes the save self-
	 * describing about what to restore: RestoreQuestState walks this list and restores each graph, so the caller never
	 * has to enumerate graph assets on load. Captured from the manager's registered + reachability-warmed set (a safe
	 * superset - a dormant graph restores to a no-op). Empty for snapshots captured before this field existed; such a
	 * save still applies its facts + history, the caller just drives graph restore itself via RestoreQuestline.
	 */
	UPROPERTY(SaveGame)
	TArray<FSoftObjectPath> ActiveGraphs;
	
	/**
	 * Nodes that were armed and WAITING on a prerequisite at capture time - a prereq-deferred activation that hasn't
	 * fired yet (a chapter gated on the previous one, a standalone Prereq Gate, etc.). Keyed by the root asset path and placement GUID, with support for older saves keyed by the placement GUID alone.
	 * Valid for content nodes and tag-less utility nodes alike, mapping to the runtime context to
	 * activate with. This "waiting" state is transient runtime state, not a fact, so without it a deferred node never
	 * wakes on restore even when its prereq later satisfies. RestoreQuestlineGraph replays Activate for each entry,
	 * which re-defers (or fires if the prereq is already met).
	 */
	UPROPERTY(SaveGame)
	TMap<FGuid, FQuestObjectiveRuntimeContext> DeferredActivations;

	/**
	 * Per-instance objective progress (e.g. a counting objective's CurrentElements), keyed by the owning Step's
	 * QuestContentGuid (the per-placement key combined with its root asset path). Captured from each live objective's CaptureObjectiveState; re-applied after
	 * the objective is rebuilt on load. Only objectives that contributed state appear here.
	 */
	UPROPERTY(SaveGame)
	TMap<FGuid, FSimpleQuestObjectiveSaveState> ObjectiveStates;

	/** Extended v1 saved by existing game integrations. Read only. */
	UPROPERTY(SaveGame)
	TMap<FGuid, FName> RequiredSteps;

	/** Includes stateless live steps, offers, pending work and owners of reversible placement flags.
	 * A flag-only record attaches its graph without executing an entry node. */
	UPROPERTY(SaveGame)
	TMap<FGuid, FQuestSavedPlacement> RequiredPlacements;

	/** Revocable contributions of individual placements, independent of active work. */
	UPROPERTY(SaveGame) TSet<FGuid> BlockedPlacements;
	UPROPERTY(SaveGame) TSet<FGuid> DeactivatedPlacements;

	/** Ordered arrivals on deferred containers and forwarding gates, sharing the key in DeferredActivations. */
	UPROPERTY(SaveGame)
	TMap<FGuid, FSimpleQuestDeferredEntryQueue> DeferredEntryQueues;

	/** Accepted Step completions keyed by the root asset and placement, independent of live objectives. */
	UPROPERTY(SaveGame)
	TMap<FGuid, FSimpleQuestDeferredCompletionState> DeferredCompletions;

	/** Accepted cascades per Prerequisite Gate placement. Delayed copies may arrive after restore. */
	UPROPERTY(SaveGame)
	TMap<FGuid, FSimpleQuestGateForwardHistory> GateForwardHistory;
};

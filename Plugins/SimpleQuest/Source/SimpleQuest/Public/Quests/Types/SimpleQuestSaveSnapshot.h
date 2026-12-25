// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/QuestDeferredCompletion.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "Quests/Types/QuestEntryRecord.h"
#include "Quests/Types/QuestObjectiveRuntimeContext.h"
#include "Quests/Types/QuestToDo.h"
#include "Quests/Types/SimpleQuestObjectiveSaveState.h"
#include "SimpleQuestSaveSnapshot.generated.h"

/**
 * Serializable snapshot of all SimpleQuest runtime state, captured via UQuestStateSubsystem::CaptureSnapshot
 * and restored via ApplySnapshot. Consumers embed this in their own USaveGame (a monolithic game save or a
 * dedicated quest one) - the plugin ships no USaveGame subclass. Fields here carry the SaveGame flag to record
 * what is meant to persist; note that the engine's default save path writes every non-transient property whether
 * or not the flag is present, so it cannot be used to keep something out of a save.
 *
 * Layers captured: WorldState facts (the primary state store) and the QSS resolution + entry history registries,
 * including each entry's ActivationParamsSnapshot. The parallel lookup indices (ResolvedOutcomesByQuest, etc.)
 * are NOT stored - they rebuild from the histories on apply. USimpleQuestBlueprintLibrary::CaptureQuestState adds what
 * neither layer records: which graphs to rebuild, which quests are running, objective progress, and whatever is still
 * waiting (an activation on its prerequisites, or an outcome on its quest).
 */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FSimpleQuestSaveSnapshot
{
	GENERATED_BODY()

	/** Current schema version. Bump on incompatible layout changes; ApplySnapshot branches on Version. */
	static constexpr int32 CurrentVersion = 1;

	UPROPERTY(SaveGame)
	int32 Version = CurrentVersion;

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
	 * fired yet (a chapter gated on the previous one, a standalone Prereq Gate, etc.). Keyed by QuestContentGuid (the
	 * per-placement save key - see its contract on UQuestNodeBase; resolved to nodes via the compiled graph, not by
	 * inverting the GUID), valid for content nodes AND tag-less utility nodes alike, mapping to the runtime context to
	 * activate with. This "waiting" state is transient runtime state, not a fact, so without it a deferred node never
	 * wakes on restore even when its prereq later satisfies. RestoreQuestlineGraph arms each
	 * of them again, and starts any whose prerequisites are met by now.
	 */
	UPROPERTY(SaveGame)
	TMap<FGuid, FQuestObjectiveRuntimeContext> DeferredActivations;
	
	/**
	 * Per-instance objective progress (e.g. a counting objective's CurrentElements), keyed by the owning Step's
	 * QuestContentGuid (the per-placement save key - see its contract on UQuestNodeBase; resolved via the compiled
	 * graph, not by inverting the GUID). Captured from each live objective's CaptureObjectiveState; re-applied after
	 * the objective is rebuilt on load. Only objectives that contributed state appear here.
	 */
	UPROPERTY(SaveGame)
	TMap<FGuid, FSimpleQuestObjectiveSaveState> ObjectiveStates;

	/**
	 * Outcomes that were already decided for quests that couldn't complete yet, by quest tag. Either Resolve Quest was called before anything
	 * activated the quest, or the quest's prerequisites were unmet. Empty in a save made before this field existed.
	 */
	UPROPERTY(SaveGame)
	TMap<FGameplayTag, FQuestDeferredCompletion> StoredOutcomes;

	/**
	 * Quests and questlines that had started and not finished. The Live fact can't say: it is only there while a Step inside is active.
	 * Without this, a Quest whose content was still waiting on a prerequisite would load as one that isn't running. Empty in a save made
	 * before this field existed.
	 */
	UPROPERTY(SaveGame)
	TSet<FGameplayTag> UnfinishedRuns;

	/**
	 * What was still to come if the game was saved while a quest event was being published, such as the rest of the events of a completion,
	 * and the quests it leads to. Once the questlines are restored, they carry on from there. Empty in a save made before this field
	 * existed.
	 */
	UPROPERTY(SaveGame)
	FQuestToDoList ToDo;
};


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Quests/Types/QuestActivationProvenance.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "QuestEntryRecord.generated.h"

/**
 * Single entry event in a quest's start history. One entry appended per RecordEntry call. Append-only;
 * never modified after creation. Designers walking the History array see the full chronological story of
 * every start into this quest - cascade-driven (SourceQuestTag valid), giver-driven (Provenance=GiverGate
 * with ActivationParamsSnapshot.Instigator populated), external-API-driven, or initial-entry-fired.
 *
 * The ActivationParamsSnapshot field is a by-value copy of the caller's runtime input to the activation - what the
 * game's record of the Step keeps as FQuestToDoNodeState::Received: instigator, custom data, lineage (origin tag / chain /
 * event ID), and any config the caller contributed (target classes / actors, required count, config asset). The
 * Step's own authored config is NOT snapshotted - it re-derives from the Step on replay. Preserved by-value so the
 * entry stays valid after the Step is deactivated and the record's copy is cleared. Empty
 * default-constructed for non-Step starts (containers have no objective; nothing to snapshot).
 */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestEntryArrival
{
	GENERATED_BODY()

	/** The upstream quest tag that triggered this entry: the source whose resolution outcome routed into this destination. Invalid for non-cascade starts (giver / external / initial-entry). */
	UPROPERTY(BlueprintReadOnly, SaveGame)
	FGameplayTag SourceQuestTag;

	/** The outcome route that fired: the OutcomeTag on the upstream source's resolution that activated this destination. Invalid for non-cascade starts. */
	UPROPERTY(BlueprintReadOnly, SaveGame)
	FGameplayTag IncomingOutcomeTag;

	/** Quest time at this specific entry - see UQuestStateSubsystem::GetQuestTime. */
	UPROPERTY(BlueprintReadOnly, SaveGame)
	double EntryTime = 0.0;

	/**
	 * Tiebreak for EntryTime: a counter that climbs for the life of the save, stamped once per start and shared by every
	 * tag perspective of that one start. Exists because the quest clock is sampled per frame, so two starts in the same
	 * frame carry a bitwise-identical stamp and cannot be told apart - which is exactly the case that decides how two
	 * questlines started one node after another are presented.
	 *
	 * INDEX_NONE on an entry from a save written before this field existed. Those all tie here and fall back to ordering
	 * by EntryTime alone, which is what they did when they were written.
	 */
	UPROPERTY(BlueprintReadOnly, SaveGame)
	int32 EntrySequence = INDEX_NONE;

	/** How this start was initiated. Stamped explicitly at every start site so the registry doesn't infer from sibling-field validity. */
	UPROPERTY(BlueprintReadOnly, SaveGame)
	EQuestActivationProvenance Provenance = EQuestActivationProvenance::Unknown;

	/**
	 * By-value snapshot of the caller's runtime input to this start (FQuestToDoNodeState::Received on the game's record of the Step):
	 * instigator, custom data, lineage, and any config the caller contributed. The Step's authored config is not captured
	 * (it re-derives from the Step). Empty default-constructed for non-Step starts. Consumed by save/load to reconstitute
	 * the runtime half of live questline state.
	 */
	UPROPERTY(BlueprintReadOnly, SaveGame)
	FQuestObjectiveActivationParams ActivationParamsSnapshot;

	/**
	 * Save-stable attribution: the actor credited with this start, as a soft reference - the giver for a give, the completer
	 * of the source for a cascade. Captured at RecordEntry from the snapshot's live (weak) Instigator and resolved lazily on
	 * read, so it survives a save/load where the actor streams in after the snapshot is applied. GetLastInstigatorActor reads
	 * this for any start; GetLastGiverActor reads it only when Provenance is GiverGate. Unset when the start had no
	 * instigator. A runtime-spawned instigator with no stable path resolves in-session but not across a save - that's UE's
	 * actor model, not a quest caveat.
	 */
	UPROPERTY(BlueprintReadOnly, SaveGame)
	TSoftObjectPtr<AActor> InstigatorRef;

	/**
	 * Per-source routing identity: the IncomingSourceTag arg threaded through ActivateNodeByTag for duplicate-path disambiguation
	 * on Quest entry filtering. NAME_None for entry-tag fires and any start that didn't carry per-source routing.
	 */
	UPROPERTY(BlueprintReadOnly, SaveGame)
	FName PathIdentity = NAME_None;
};

/**
 * Rich-record layer for "what starts have entered this quest, and how." Per-start identity is preserved:
 * cascade source tags, giver actor (via ActivationParamsSnapshot.Instigator), provenance, and the caller's
 * runtime input delivered to the objective. Save/load (0.5.0) consumes this directly to reconstitute
 * live questline state.
 *
 * Owned by UQuestStateSubsystem as a TMap<FGameplayTag, FQuestEntryRecord> keyed by destination quest
 * tag. Written via friend access from UQuestManagerSubsystem::HandleOnNodeStarted. Append-only.
 */
USTRUCT(BlueprintType)
struct SIMPLEQUEST_API FQuestEntryRecord
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, SaveGame)
	TArray<FQuestEntryArrival> History;

	/**
	 * Where in History the current run begins. A Quest with Resettable Replay on moves it to the end when it starts over, so a prerequisite
	 * on one of its Start pins waits for the new run. History itself keeps every entry.
	 */
	UPROPERTY(SaveGame)
	int32 CurrentRunStart = 0;

	int32 GetCount() const { return History.Num(); }
	const FQuestEntryArrival* GetLatest() const { return History.IsEmpty() ? nullptr : &History.Last(); }
};


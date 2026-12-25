// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "Events/QuestEventBase.h"
#include "Quests/Types/QuestResolutionRecord.h"
#include "Quests/Types/OriginatingEventID.h"
#include "QuestResolutionRecordedEvent.generated.h"

/**
 * Broadcast on UQuestStateSubsystem::RecordResolution, on the resolved quest's tag channel, after the resolution entry has been appended to
 * history and before the FQuestEndedEvent for the same completion. It fires however the quest completed, through the graph or by Resolve
 * Quest. Loading a save doesn't fire it, because that replaces the whole history at once.
 *
 * Primary subscribers: prereq enablement-watch and deferred-completion subscriptions for outcome-typed and
 * path-typed leaves. Outcome-typed leaves filter on OutcomeTag; path-typed leaves filter on PathIdentity.
 * Plain "I want to know when any quest resolves" consumers should keep using FQuestEndedEvent - same
 * ContextualTag channel, but with full FQuestEventPayload attached.
 */
USTRUCT(BlueprintType)
struct FQuestResolutionRecordedEvent : public FQuestEventBase
{
	GENERATED_BODY()

	FQuestResolutionRecordedEvent() = default;

	/**
	 * Back-compat constructor - PathIdentity defaults to NAME_None, meaning "resolved without a specific path". New construction sites
	 * should prefer the 5-arg form to preserve graph-authored path identity.
	 */
	FQuestResolutionRecordedEvent(const FGameplayTag InQuestTag, const FGameplayTag InOutcomeTag,
		double InResolutionTime, EQuestResolutionSource InSource)
		: FQuestEventBase(InQuestTag), OutcomeTag(InOutcomeTag), ResolutionTime(InResolutionTime), Source(InSource) {}

	FQuestResolutionRecordedEvent(const FGameplayTag InQuestTag, const FGameplayTag InOutcomeTag,
		FName InPathIdentity, double InResolutionTime, EQuestResolutionSource InSource)
		: FQuestEventBase(InQuestTag), OutcomeTag(InOutcomeTag), PathIdentity(InPathIdentity),
		  ResolutionTime(InResolutionTime), Source(InSource) {}
	
	/**
	 * Full constructor including the originating cascade's event ID. Cascade-driven RecordResolution call sites
	 * should prefer this form so downstream subscribers (notably the Prereq Gate's per-event-ID dedupe) see the
	 * same OriginatingEventID across both the prereq-subscription wake-up path and the cascade-arrival path.
	 */
	FQuestResolutionRecordedEvent(const FGameplayTag InQuestTag, const FGameplayTag InOutcomeTag,
		FName InPathIdentity, double InResolutionTime, EQuestResolutionSource InSource,
		const FOriginatingEventID& InOriginatingEventID)
		: FQuestEventBase(InQuestTag), OutcomeTag(InOutcomeTag), PathIdentity(InPathIdentity),
		  ResolutionTime(InResolutionTime), Source(InSource), OriginatingEventID(InOriginatingEventID) {}

	UPROPERTY(BlueprintReadOnly)
	FGameplayTag OutcomeTag;

	/**
	 * The specific authored path the resolution fired through. Matches the source content node's output pin name (the pin's PathIdentity).
	 * Resolve Quest and an Exit both use the outcome's own path. NAME_None for a resolution without an outcome, and for a quest whose
	 * questline isn't loaded. Path-keyed prereq subscribers filter on this field; outcome-keyed prereq subscribers can ignore it and
	 * read OutcomeTag.
	 */
	UPROPERTY(BlueprintReadOnly)
	FName PathIdentity = NAME_None;

	UPROPERTY(BlueprintReadOnly)
	double ResolutionTime = 0.0;

	UPROPERTY(BlueprintReadOnly)
	EQuestResolutionSource Source = EQuestResolutionSource::Graph;
	
	/**
	 * The completion this resolution belongs to, shared by everything that completion reaches. Resolve Quest's completions have one too.
	 * Invalid for a questline's own resolution, and for one that Resolve Quest forced while no loaded questline had the tag. Read by
	 * per-event-ID deduplication paths - most importantly the Prereq Gate's ActivateInternal, which dedupes against the same
	 * OriginatingEventID arriving via both the prereq-subscription wake-up and the direct cascade arrival.
	 */
	UPROPERTY(BlueprintReadOnly)
	FOriginatingEventID OriginatingEventID;
};
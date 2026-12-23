// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Events/QuestActivatedEvent.h"
#include "Events/QuestActivationFailedEvent.h"
#include "Events/QuestBlockedEvent.h"
#include "Events/QuestDisabledEvent.h"
#include "Events/QuestEnabledEvent.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestGiveBlockedEvent.h"
#include "Events/QuestPrereqStatusFlippedEvent.h"
#include "Events/QuestProgressEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Objectives/CountingQuestObjective.h"
#include "Objectives/QuestObjective.h"
#include "QuestStepGateTestTypes.generated.h"

/**
 * The objective every Step in the step-gate tests runs unless a test asks for the counter below. It never completes on a unit of
 * input - it counts the units that get past the Step's gate and reach it - and completes only when a test calls CompleteNow,
 * which is the shape of an objective that takes its input from a signal, a fact, or a timer rather than a Trigger component.
 *
 * HideDropdown keeps it out of every Step's objective picker, and NotBlueprintable out of the Blueprint parent list. Not
 * wrapped in WITH_DEV_AUTOMATION_TESTS, because UnrealHeaderTool does not evaluate that symbol.
 */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestObjective : public UQuestObjective
{
	GENERATED_BODY()

public:
	void CompleteNow(const FGameplayTag OutcomeTag) { CompleteObjectiveWithOutcome(OutcomeTag); }
	void ReportNow()                                { ReportProgress(FQuestObjectiveTriggerContext()); }
	bool RequestNow()                               { return RequestProgress(FQuestObjectiveTriggerContext()); }

	/** Units that got past every gate and reached this objective: trigger fires, and its own input through RequestNow. */
	int32 FiresReceived = 0;

protected:
	virtual void TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext& InContext) override { ++FiresReceived; }
};

/** The shipped counting objective, with its counting opened up to the tests. Completes with DoneTag once its Step's count is reached. */
UCLASS(HideDropdown, NotBlueprintable)
class UQuestStepGateTestCounter : public UCountingQuestObjective
{
	GENERATED_BODY()

public:
	/** Counts one unit straight away, as an objective that calls Add Progress from its own event does. */
	bool CountNow() { return AddProgress(FQuestObjectiveTriggerContext(), DoneTag); }

	/** Sends one unit through the Step's gate, which counts it if it passes. */
	bool RequestNow(const FQuestObjectiveTriggerContext& InContext) { return RequestProgress(InContext); }

	FGameplayTag DoneTag;

protected:
	virtual void TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext& InContext) override { AddProgress(InContext, DoneTag); }
};

/**
 * Records what the bus tells one Step's subscribers, in the order it arrives. The bus holds listeners as weak UObject
 * pointers, so this has to be a UObject; its handlers need no UFUNCTION. The fixture subscribes the handlers every test
 * needs; a test that listens for more subscribes them itself, so the sequence the other tests assert stays as it was.
 */
UCLASS()
class UQuestStepGateTestListener : public UObject
{
	GENERATED_BODY()

public:
	void OnProgressRefused(FGameplayTag Channel, const FQuestProgressRefusedEvent& Event)
	{
		for (const FQuestActivationBlocker& Blocker : Event.Blockers) { RefusalReasons.Add(Blocker.Reason); }
		Sequence.Add(TEXT("ProgressRefused"));
	}
	void OnActivationFailed(FGameplayTag Channel, const FQuestActivationFailedEvent& Event)
	{
		ActivationFailureReasons.Add(Event.Reason);
		Sequence.Add(TEXT("ActivationFailed"));
	}
	void OnGiveBlocked(FGameplayTag Channel, const FQuestGiveBlockedEvent& Event)
	{
		for (const FQuestActivationBlocker& Blocker : Event.Blockers) { GiveRefusalReasons.Add(Blocker.Reason); }
		Sequence.Add(TEXT("GiveBlocked"));
	}
	void OnActivated(FGameplayTag Channel, const FQuestActivatedEvent& Event)
	{
		ActivatedStatuses.Add(Event.PrereqStatus);
		Sequence.Add(TEXT("Activated"));
		if (AnswerActivated) { AnswerActivated(); }
	}
	void OnProgress(FGameplayTag Channel, const FQuestProgressEvent& Event)
	{
		ProgressTriggers.Add(Event.Payload.CompletionTrigger.OriginatingTriggerComponent);
		Sequence.Add(TEXT("Progress"));
		if (AnswerProgress) { AnswerProgress(); }
	}
	void OnPrereqStatusFlipped(FGameplayTag Channel, const FQuestPrereqStatusFlippedEvent& Event)
	{
		Sequence.Add(Event.PrereqStatus.bSatisfied ? TEXT("PrereqsMet") : TEXT("PrereqsUnmet"));
	}
	void OnEnabled(FGameplayTag Channel, const FQuestEnabledEvent& Event)     { Sequence.Add(TEXT("Enabled")); }
	void OnDisabled(FGameplayTag Channel, const FQuestDisabledEvent& Event)   { Sequence.Add(TEXT("Disabled")); }
	void OnStarted(FGameplayTag Channel, const FQuestStartedEvent& Event)     { Sequence.Add(TEXT("Started")); }
	void OnBlocked(FGameplayTag Channel, const FQuestBlockedEvent& Event)     { Sequence.Add(TEXT("Blocked")); }
	void OnUnblocked(FGameplayTag Channel, const FQuestUnblockedEvent& Event) { Sequence.Add(TEXT("Unblocked")); }
	void OnEnded(FGameplayTag Channel, const FQuestEndedEvent& Event)         { Sequence.Add(TEXT("Ended")); }

	int32 RefusalsFor(const EQuestActivationBlocker Reason) const           { return CountOf(RefusalReasons, Reason); }
	int32 GiveRefusalsFor(const EQuestActivationBlocker Reason) const       { return CountOf(GiveRefusalReasons, Reason); }
	int32 ActivationFailuresFor(const EQuestActivationBlocker Reason) const { return CountOf(ActivationFailureReasons, Reason); }

	int32 Count(const TCHAR* EventName) const
	{
		int32 Total = 0;
		for (const FString& Each : Sequence) { if (Each == EventName) { ++Total; } }
		return Total;
	}

	FString SequenceText() const { return FString::Join(Sequence, TEXT(", ")); }

	TArray<EQuestActivationBlocker> RefusalReasons;
	TArray<EQuestActivationBlocker> GiveRefusalReasons;
	TArray<EQuestActivationBlocker> ActivationFailureReasons;
	TArray<FString> Sequence;

	/** The prerequisite status each ACTIVATED carried, in the order they arrived. */
	TArray<FQuestPrereqStatus> ActivatedStatuses;

	/** Runs inside the ACTIVATED callback, for a test that answers the offer on the spot. */
	TFunction<void()> AnswerActivated;

	/** The Trigger component each PROGRESS credits, in the order they arrived. Null when the objective's own input made it. */
	TArray<TWeakObjectPtr<UActorComponent>> ProgressTriggers;

	/** Runs inside the PROGRESS callback, for a test that acts before the objective goes on to complete. */
	TFunction<void()> AnswerProgress;

private:
	static int32 CountOf(const TArray<EQuestActivationBlocker>& Reasons, const EQuestActivationBlocker Reason)
	{
		int32 Total = 0;
		for (const EQuestActivationBlocker Each : Reasons) { if (Each == Reason) { ++Total; } }
		return Total;
	}
};


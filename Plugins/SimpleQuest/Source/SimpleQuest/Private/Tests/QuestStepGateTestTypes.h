// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Objectives/QuestObjective.h"
#include "QuestStepGateTestTypes.generated.h"

/**
 * The objective every Step in the step-gate tests runs. It never completes on a trigger fire - it counts the fires that get
 * past the manager's gates and reach it - and completes only when a test calls CompleteNow, which is the shape of an
 * objective that takes its input from a signal, a fact, or a timer rather than a Trigger component.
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

	/** Trigger fires that got past every gate and reached this objective. */
	int32 FiresReceived = 0;

protected:
	virtual void TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext& InContext) override { ++FiresReceived; }
};

/**
 * Records what the bus tells one Step's subscribers, in the order it arrives. The bus holds listeners as weak UObject
 * pointers, so this has to be a UObject; its handlers need no UFUNCTION.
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
	void OnUnblocked(FGameplayTag Channel, const FQuestUnblockedEvent& Event) { Sequence.Add(TEXT("Unblocked")); }
	void OnEnded(FGameplayTag Channel, const FQuestEndedEvent& Event)         { Sequence.Add(TEXT("Ended")); }

	int32 RefusalsFor(const EQuestActivationBlocker Reason) const
	{
		int32 Total = 0;
		for (const EQuestActivationBlocker Each : RefusalReasons) { if (Each == Reason) { ++Total; } }
		return Total;
	}

	int32 Count(const TCHAR* EventName) const
	{
		int32 Total = 0;
		for (const FString& Each : Sequence) { if (Each == EventName) { ++Total; } }
		return Total;
	}

	FString SequenceText() const { return FString::Join(Sequence, TEXT(", ")); }

	TArray<EQuestActivationBlocker> RefusalReasons;
	TArray<FString> Sequence;
};


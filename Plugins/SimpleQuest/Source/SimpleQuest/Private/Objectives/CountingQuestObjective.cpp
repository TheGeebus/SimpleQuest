// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Objectives/CountingQuestObjective.h"
#include "SimpleQuestLog.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"


UCountingQuestObjective::UCountingQuestObjective(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    ProgressPolicy = EQuestProgressPolicy::Required;
}

void UCountingQuestObjective::OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime)
{
	Super::OnObjectiveActivated_Implementation(Authored, Runtime);
	MaxElements = Authored.NumElementsRequired + Runtime.IncomingParams.Config.NumElementsRequired;
	CurrentElements = 0;
}

bool UCountingQuestObjective::AddProgress(const FQuestObjectiveTriggerContext& InContext, FGameplayTag OutcomeTag, int32 Amount)
{
	if (!CanWriteProgress()) return false;
	const auto Updating = GuardQuestStateChange();
	CurrentElements = FMath::Clamp(CurrentElements + Amount, 0, MaxElements);

	FQuestObjectiveTriggerContext OutContext = InContext;
	OutContext.CurrentCount = CurrentElements;
	OutContext.RequiredCount = MaxElements;
	ReportProgress(OutContext);
	
	if (CurrentElements >= MaxElements)
	{
		CompleteObjectiveWithOutcome(OutcomeTag, NAME_None, OutContext);
		return true;
	}
	return false;
}

void UCountingQuestObjective::AssignCounterField(int32& Field, int32 Value)
{
    // A silent K2 property write has the same owner as an explicit progress update.
    if (!CanWriteProgress() || Field == Value) return;
    const auto Updating = GuardQuestStateChange();
    Field = Value;
}

void UCountingQuestObjective::AssignMaxElements(int32 Value)
{
    AssignCounterField(MaxElements, Value);
}

void UCountingQuestObjective::AssignCurrentElements(int32 Value)
{
    AssignCounterField(CurrentElements, Value);
}

void UCountingQuestObjective::SetCurrentElements(const int32 NewAmount)
{
	if (CanWriteProgress() && CurrentElements != NewAmount && NewAmount <= MaxElements)
	{
		const auto Updating = GuardQuestStateChange();
		CurrentElements = NewAmount;
		FQuestObjectiveTriggerContext ProgressContext;
		ProgressContext.CurrentCount = CurrentElements;
		ProgressContext.RequiredCount = MaxElements;
		ReportProgress(ProgressContext);
	}
}

FSimpleQuestObjectiveSaveState UCountingQuestObjective::CaptureObjectiveState_Implementation() const
{
	FSimpleQuestObjectiveSaveState State;
	State.bHasState = true;
	State.CurrentElements = CurrentElements;
	State.MaxElements = MaxElements;
	return State;
}

void UCountingQuestObjective::RestoreObjectiveState_Implementation(const FSimpleQuestObjectiveSaveState& State)
{
	// Re-apply saved progress DIRECTLY (not via SetCurrentElements) so restore stays silent — no ReportProgress fires on
	// load. MaxElements was already re-derived by OnObjectiveActivated during the rebuild; clamp against the current
	// value so a graph edit that lowered the threshold since save can't leave CurrentElements above Max.
	// A manager-only counter would use:
	// if (ConsumeRestore()) CurrentElements = FMath::Clamp(State.CurrentElements, 0, MaxElements);
	// Existing Blueprint adapters also restore an active counter directly.
	if (!CanWriteProgress()) return;
	const auto Updating = GuardQuestStateChange();
	CurrentElements = FMath::Clamp(State.CurrentElements, 0, MaxElements);
}

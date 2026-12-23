// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Objectives/CountingQuestObjective.h"
#include "SimpleQuestLog.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"


void UCountingQuestObjective::OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime)
{
	Super::OnObjectiveActivated_Implementation(Authored, Runtime);
	MaxElements = Authored.NumElementsRequired + Runtime.IncomingParams.Config.NumElementsRequired;
	CurrentElements = 0;
}

bool UCountingQuestObjective::AddProgress(const FQuestObjectiveTriggerContext& InContext, FGameplayTag OutcomeTag, int32 Amount)
{
	// Ask before counting, or a refused unit would still move the count. When TryCompleteObjective calls this, the Step has
	// already said yes to the unit and says it again; the question matters when an objective calls this from its own input.
	if (!PassesProgressGate(EQuestProgressRequest::Input, InContext)) return false;

	CurrentElements = FMath::Clamp(CurrentElements + Amount, 0, MaxElements);

	FQuestObjectiveTriggerContext OutContext = InContext;
	OutContext.CurrentCount = CurrentElements;
	OutContext.RequiredCount = MaxElements;
	ReportProgress(OutContext);

	if (CurrentElements >= MaxElements)
	{
		CompleteObjectiveWithOutcome(OutcomeTag, NAME_None, OutContext);
		// Not always true: a subscriber to the PROGRESS above can block the Step, which refuses the completion. The count stays
		// at the threshold, so the next unit tries again.
		return HasCompleted();
	}
	return false;
}

void UCountingQuestObjective::SetCurrentElements(const int32 NewAmount)
{
	if (CurrentElements != NewAmount && NewAmount <= MaxElements)
	{
		if (!PassesProgressGate(EQuestProgressRequest::Report, FQuestObjectiveTriggerContext())) return;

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
	// Re-apply saved progress DIRECTLY (not via SetCurrentElements) so restore stays silent - no ReportProgress fires on
	// load. MaxElements was already re-derived by OnObjectiveActivated during the rebuild; clamp against the current
	// value so a graph edit that lowered the threshold since save can't leave CurrentElements above Max.
	CurrentElements = FMath::Clamp(State.CurrentElements, 0, MaxElements);
}

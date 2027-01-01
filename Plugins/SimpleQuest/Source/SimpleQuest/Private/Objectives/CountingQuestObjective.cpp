// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Objectives/CountingQuestObjective.h"
#include "SimpleQuestLog.h"
#include "Quests/QuestStep.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Subsystems/QuestManagerSubsystem.h"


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

	const bool bReachedCount = CurrentElements >= MaxElements;
	{
		// Loading a save made from inside PROGRESS completes the objective from there, if this was the last unit. The objective belongs to
		// its game's quest manager, which finds the Step it runs for by the Step's tag.
		const UGameInstance* GameInstance = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
		UQuestManagerSubsystem* Manager = bReachedCount && GameInstance ? GameInstance->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
		UQuestNodeBase* Step = Manager ? const_cast<UQuestNodeBase*>(Manager->FindNodeInstance(GetOwningStepTag())) : nullptr;
		if (!Step) Manager = nullptr;
		FQuestToDo Rest(EQuestToDoKind::FinishCount, Step, Manager ? Manager->StartsAndEndingsSoFar : 0);
		Rest.Completion.OutcomeTag = OutcomeTag;
		Rest.Payload.CompletionTrigger = OutContext;
		const FScopedQuestToDo Remember(Manager, Rest);
		ReportProgress(OutContext);
	}

	// Not always completed after this, even at the threshold: a subscriber to the PROGRESS above can block the Step, which refuses the
	// completion. The count stays where it is, so the next unit tries again.
	FinishCount(OutcomeTag, OutContext);
	return HasCompleted();
}

void UCountingQuestObjective::FinishCount(const FGameplayTag OutcomeTag, const FQuestObjectiveTriggerContext& Context)
{
	if (CurrentElements >= MaxElements) CompleteObjectiveWithOutcome(OutcomeTag, NAME_None, Context);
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

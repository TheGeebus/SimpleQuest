// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/QuestStep.h"

#include "Subsystems/QuestStateSubsystem.h"
#include "Engine/GameInstance.h"
#include "SimpleQuestLog.h"
#include "TimerManager.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Objectives/QuestObjective.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestObjectiveAuthoredConfig.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	UQuestStateSubsystem* ObjectiveRegistry(const UQuestStep& Step)
	{
		auto* World = Step.GetWorld();
		auto* Game = World ? World->GetGameInstance() : nullptr;
		return Game ? Game->GetSubsystem<UQuestStateSubsystem>() : nullptr;
	}
}

void UQuestStep::Activate(FGameplayTag InContextualTag)
{
	LastIncomingEventID = PendingActivationContext.IncomingParams.OriginatingEventID;
	if (IsGiverGated())
	{
		// Giver semantics: prerequisites gate activation, same as base class.
		Super::Activate(InContextualTag);
		return;
	}

	// No giver: activate immediately and let prerequisites gate progression or completion according to PrerequisiteGateMode.
	ExecuteActivation(InContextualTag);
}

void UQuestStep::ActivateInternal(FGameplayTag InContextualTag)
{
	// Pack the authored config from this Step's UPROPERTYs and take the caller's input verbatim as the runtime context -
	// no merge. The objective composes the two however it wants (see UQuestObjective::OnObjectiveActivated), with full
	// provenance over which values are authored vs caller-supplied. ReceivedRuntimeContext (the runtime half) is set
	// BEFORE Super::ActivateInternal so OnNodeStarted's handler reads a populated snapshot for the registry's start record.
	const FQuestObjectiveAuthoredConfig Authored = BuildAuthoredConfig();
	const FQuestObjectiveRuntimeContext Runtime = ExecutingActivation ? *ExecutingActivation : PendingActivationContext;
	const uint64 Run = ++ActivationSerial;

	ReceivedRuntimeContext = Runtime;

	// Now fire OnNodeStarted (via Super::ActivateInternal). HandleOnNodeStarted runs SetQuestLive, publishes
	// FQuestStartedEvent, and captures the Step-side entry record using the snapshot above. AssembleEventContext reads
	// PendingActivationContext during that call, so clear it only after Super returns.
	Super::ActivateInternal(InContextualTag);

	// Started listeners can interrupt or replace this run before its objective exists.
	if (Run != ActivationSerial) return;
	PendingActivationContext = {};

	InstantiateLiveObjective(Authored, Runtime, InContextualTag);
}

FQuestObjectiveAuthoredConfig UQuestStep::BuildAuthoredConfig() const
{
	FQuestObjectiveAuthoredConfig Authored;
	Authored.TargetClasses = TargetClasses;
	Authored.TargetActors = TargetActors;
	Authored.NumElementsRequired = NumberOfElements;
	Authored.ConfigAsset = ConfigAsset;
	return Authored;
}

void UQuestStep::InstantiateLiveObjective(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InContextualTag)
{
	const uint64 Run = ActivationSerial;
	UClass* ObjClass = QuestObjective.LoadSynchronous();
	if (!ObjClass || Run != ActivationSerial) return;

	// A prior objective can still be here: a completion releases at the end of its frame, and a chain that loops back
	// to this Step lands inside that frame. Release it properly rather than overwriting the pointer and leaving it
	// holding our bindings with nothing left to release it.
	ReleaseLiveObjective();
	// Releasing a target can synchronously consume the new run's own cancellation.
	if (Run != ActivationSerial || LiveObjective) return;

	LiveObjective = NewObject<UQuestObjective>(this, ObjClass);
	LiveObjective->BindStepSignals();

	if (auto* State = ObjectiveRegistry(*this))
	{
		// An asset alias can also be the exact address of another running step.
		// Only claim our own slot. Alias resolution belongs to the read side.
		State->RegisterActiveObjective(LiveObjective, {InContextualTag});
	}
	LiveObjective->DispatchOnObjectiveActivated(Authored, Runtime, InContextualTag);
}

void UQuestStep::RestoreObjective(const FQuestObjectiveActivationParams& IncomingParams, FGameplayTag InContextualTag)
{
	FQuestObjectiveRuntimeContext Runtime;
	Runtime.IncomingParams = IncomingParams;
	Runtime.Provenance = EQuestActivationProvenance::Restored;
	RestoreObjectiveRuntime(Runtime, InContextualTag);
}

bool UQuestStep::RestoreObjectiveRuntime(const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InContextualTag)
{
	const uint64 Run = ++ActivationSerial;
	// Rebuild the runtime context from the saved snapshot: the caller's incoming half, plus a Restored provenance stamp
	// so the objective can suppress first-activation side effects. The authored half re-derives from this Step.
	ReceivedRuntimeContext = Runtime;
	LastIncomingEventID = Runtime.IncomingParams.OriginatingEventID;

	InstantiateLiveObjective(BuildAuthoredConfig(), Runtime, InContextualTag);
	return Run == ActivationSerial;
}

void UQuestStep::DeactivateInternal(FGameplayTag InContextualTag)
{
	const uint64 Run = ++ActivationSerial;
	// *** ONLY THE INTERRUPTION PATH RELEASES HERE. *** A completed objective was already dispatched and unregistered
	// at completion and is already queued for release at the end of that frame. Deactivation can arrive inside the
	// same frame - a completion whose cascade tears this step down - and releasing here would undo the very boundary
	// that makes post-completion work legal. Re-firing the hook would also tell a subclass it was Interrupted
	// immediately after telling it it Completed.
	if (LiveObjective && !LiveObjective->HasCompleted()) InterruptLiveObjective();
	if (Run != ActivationSerial) return;
	ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{};
	CompletionForwardParams = FQuestObjectiveActivationParams{};
	Super::DeactivateInternal(InContextualTag);
}

void UQuestStep::ResetTransientState()
{
	++ActivationSerial;
	Super::ResetTransientState();
	
	// Never revoke a duplicated template's reference into another run.
	if (IsValid(LiveObjective) && LiveObjective->GetOuter() == this) ReleaseLiveObjective();
	else LiveObjective = nullptr;
	CompletionContext = FQuestObjectiveTriggerContext{};
	ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{};
	CompletionForwardParams = FQuestObjectiveActivationParams{};
}

void UQuestStep::EndRun()
{
	const uint64 Run = ++ActivationSerial;
	if (LiveObjective && LiveObjective->HasCompleted())
	{
		ReleaseLiveObjective();
	}
	else InterruptLiveObjective();
	if (Run != ActivationSerial) return;
	CompletionContext = FQuestObjectiveTriggerContext{};
	ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{};
	CompletionForwardParams = FQuestObjectiveActivationParams{};
	Super::EndRun();
}

void UQuestStep::OnObjectiveComplete(FGameplayTag OutcomeTag, FName PathIdentity)
{
	UQuestObjective* const CompletingObjective = LiveObjective;
	if (!CompletingObjective) return;

	const uint64 Run = ActivationSerial;
	// The deactivation hook can inspect the completion data before the Step consumes it. It can also end or
	// replace this run, in which case the old objective has already been released by its owner.
	CompletingObjective->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Completed);
	if (LiveObjective != CompletingObjective) return;

	const bool bCurrentRun = Run == ActivationSerial;
	if (bCurrentRun)
	{
		CompletionContext = CompletingObjective->TakeCompletionContext();
		CompletionForwardParams = CompletingObjective->TakeForwardActivationParams();
	}
	// Keep the live association through the rest of this frame so Blueprint work after Complete Objective still reaches the Step.
	ScheduleCompletedObjectiveRelease();
	if (bCurrentRun)
	{
		EmitOutput(OwnerOnNodeCompleted, OnNodeCompleted, this, OutcomeTag, PathIdentity);
	}
}

void UQuestStep::OnObjectiveProgress(FQuestObjectiveTriggerContext ProgressContext)
{
	EmitOutput(OwnerOnNodeProgress, OnNodeProgress, this, ProgressContext);
}

void UQuestStep::OnObjectiveRefused(FGameplayTag RefusalReason, FQuestObjectiveTriggerContext TriggerContext)
{
	EmitOutput(OwnerOnNodeRefused, OnNodeRefused, this, RefusalReason, TriggerContext);
}

void UQuestStep::OnObjectiveTriggerDeactivation(FGameplayTag OutcomeTag, FQuestObjectiveTriggerContext FinalContext)
{
	EmitOutput(OwnerOnNodeTriggerDeactivation, OnNodeTriggerDeactivation, this, OutcomeTag, FinalContext);
}

void UQuestStep::OnObjectiveTriggerSatisfied(FQuestObjectiveTriggerContext Context)
{
	EmitOutput(OwnerOnNodeTriggerSatisfied, OnNodeTriggerSatisfied, this, Context);
}

void UQuestStep::ReleaseLiveObjective()
{
	if (!LiveObjective) return;
	const TStrongObjectPtr<UQuestObjective> Finished(LiveObjective.Get());
	LiveObjective = nullptr;
	Finished->MarkReleased();
}

void UQuestStep::InterruptLiveObjective()
{
	if (!LiveObjective) return;
	const TStrongObjectPtr<UQuestObjective> Objective(LiveObjective.Get());
	// Claim the old objective before calling author code. Its targets remain valid during the hook, and its
	// Step delegates cannot mistake a late notification for progress from a replacement objective.
	LiveObjective = nullptr;
	Objective->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Interrupted);
}

void UQuestStep::ScheduleCompletedObjectiveRelease()
{
	if (!LiveObjective) return;

	UWorld* World = GetWorld();
	if (!World)
	{
		// Nothing to schedule against, and no frame for post-completion work to run in either. Release now.
		ReleaseLiveObjective();
		return;
	}

	// End of the completing frame, not the moment of completion: the Blueprint chain that called Complete is still
	// running, and so is the manager's entire resolution cascade. The world's timer manager ticks after every actor
	// tick group, so a completion raised from gameplay releases late in that SAME frame; one raised after that point
	// (a tickable object, a latent resume) releases on the next. Both land after the synchronous chain, which is the
	// guarantee. The timer is world-owned, so PIE teardown drops it for free; a paused game defers to the unpause.
	TWeakObjectPtr<UQuestStep> WeakStep(this);
	TWeakObjectPtr<UQuestObjective> WeakObjective(LiveObjective);
	World->GetTimerManager().SetTimerForNextTick([WeakStep, WeakObjective]()
	{
		UQuestStep* Step = WeakStep.Get();

		// Release ONLY the objective that completed. A re-activation inside the same frame installs a replacement,
		// and releasing that one would unbind a step that has only just started.
		if (Step && WeakObjective.IsValid() && Step->LiveObjective == WeakObjective.Get())
		{
			Step->ReleaseLiveObjective();
		}
	});
}

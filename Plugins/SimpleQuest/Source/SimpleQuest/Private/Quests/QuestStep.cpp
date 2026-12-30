// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/QuestStep.h"

#include "SimpleQuestLog.h"
#include "TimerManager.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Objectives/QuestObjective.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestObjectiveAuthoredConfig.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"

void UQuestStep::Activate(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
	if (IsGiverGated())
	{
		// Giver semantics: prerequisites gate activation, same as base class.
		Super::Activate(Call, InContextualTag);
		return;
	}

	// No giver: activate immediately and let prerequisites gate progression or completion according to PrerequisiteGateMode.
	ActivateInternal(Call, InContextualTag);
}

void UQuestStep::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
	// The caller's input, with what the manager stamped on it. Taken before the start is reported, because the manager's start record reads it, and
	// because a subscriber to the Step's events can activate this Step again.
	ReceivedRuntimeContext = PendingActivationContext;
	PendingActivationContext = FQuestObjectiveRuntimeContext{};

	// The manager starts the objective, once it has written the Step's state and published ACTIVATED and STARTED. A subscriber to either can
	// end the Step, or call Resolve Quest on it, and then this start gets no objective.
	if (Call.GetManager()) Super::ActivateInternal(Call, InContextualTag);
	else                   StartObjective(Call, ReceivedRuntimeContext, InContextualTag);
}

void UQuestStep::StartObjective(const FQuestNodeCall& Call, const FQuestObjectiveRuntimeContext& Runtime, const FGameplayTag InContextualTag)
{
	// The authored half comes from this Step, and the caller's half goes in as it is. The objective composes the two however it wants (see
	// UQuestObjective::OnObjectiveActivated), and can tell which values are authored and which the caller supplied.
	ReceivedRuntimeContext = Runtime;
	InstantiateLiveObjective(Call, BuildAuthoredConfig(), Runtime, InContextualTag);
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

void UQuestStep::InstantiateLiveObjective(const FQuestNodeCall& Call, const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InContextualTag)
{
	UClass* ObjClass = QuestObjective.LoadSynchronous();
	if (!ObjClass) return;

	// A prior objective can still be here: a completion releases at the end of its frame, and a chain that loops back
	// to this Step lands inside that frame. Release it properly rather than overwriting the pointer and leaving it
	// holding our bindings with nothing left to release it.
	ReleaseLiveObjective(Call);

	LiveObjective = NewObject<UQuestObjective>(this, ObjClass);

	LiveObjective->OnQuestObjectiveComplete.AddDynamic(this, &UQuestStep::OnObjectiveComplete);
	LiveObjective->OnQuestObjectiveProgress.AddDynamic(this, &UQuestStep::OnObjectiveProgress);
	LiveObjective->OnQuestObjectiveRefused.AddDynamic(this, &UQuestStep::OnObjectiveRefused);
	LiveObjective->OnQuestObjectiveTriggerDeactivation.AddDynamic(this, &UQuestStep::OnObjectiveTriggerDeactivation);
	LiveObjective->OnQuestObjectiveTriggerSatisfied.AddDynamic(this, &UQuestStep::OnObjectiveTriggerSatisfied);
	// ReleaseLiveObjective leaves this one bound. A subscriber to PROGRESS REFUSED can end the Step, and the release then runs
	// while this delegate is still answering. A released objective stops asking anyway.
	LiveObjective->ProgressGate.BindUObject(this, &UQuestStep::AllowObjectiveProgress);

	if (const UGameInstance* GI = Call.GetGame())
	{
		if (UQuestStateSubsystem* StateSubsystem = GI->GetSubsystem<UQuestStateSubsystem>())
		{
			TArray<FGameplayTag> ObjectiveKeys;
			ObjectiveKeys.Add(InContextualTag);
			for (const FGameplayTag& Alias : AssetScopedAliasTags)
			{
				if (Alias.IsValid()) ObjectiveKeys.AddUnique(Alias);
			}
			StateSubsystem->RegisterActiveObjective(LiveObjective, ObjectiveKeys);
		}
	}

	LiveObjective->DispatchOnObjectiveActivated(Authored, Runtime, InContextualTag);
}

void UQuestStep::RestoreObjective(const FQuestNodeCall& Call, const FQuestObjectiveActivationParams& IncomingParams, FGameplayTag InContextualTag)
{
	// Rebuild the runtime context from the saved snapshot: the caller's incoming half, plus a Restored provenance stamp
	// so the objective can suppress first-activation side effects. The authored half re-derives from this Step.
	FQuestObjectiveRuntimeContext Runtime;
	Runtime.IncomingParams = IncomingParams;
	Runtime.Provenance = EQuestActivationProvenance::Restored;

	// Mirror onto the Step so post-restore reads (completion chaining, AssembleEventContext) see the context a live
	// activation would have left behind. No Super::ActivateInternal here - SetQuestLive / lifecycle events / the entry
	// record all fired at the original start and were restored in bulk; re-firing them would double-count.
	ReceivedRuntimeContext = Runtime;

	InstantiateLiveObjective(Call, BuildAuthoredConfig(), Runtime, InContextualTag);
}

void UQuestStep::InterruptObjective(const FQuestNodeCall& Call)
{
	++TimesInterrupted;   // even with no objective to interrupt: the Step may still be starting, or its objective may be finishing

	// *** ONLY AN UNFINISHED OBJECTIVE IS RELEASED HERE. *** A completed objective was already dispatched and unregistered
	// at completion and is already queued for release at the end of that frame. Deactivation can arrive inside the
	// same frame - a completion whose cascade tears this step down - and releasing here would undo the very boundary
	// that makes post-completion work legal. Re-firing the hook would also tell a subclass it was Interrupted
	// immediately after telling it it Completed.
	UQuestObjective* Objective = LiveObjective;
	if (!Objective || Objective->HasCompleted()) return;

	// Its hook is running further up the stack, and ended this Step from inside. That call does the rest.
	if (Objective->GetDeactivationReason() != EQuestObjectiveDeactivationReason::Unspecified) return;

	// Symmetric to OnObjectiveActivated: fire the deactivation hook BEFORE the unbind so subclass overrides
	// (universal-adapter pattern: subscribed to game-system events in OnObjectiveActivated) can still inspect
	// targets / objective state and explicitly unsubscribe.
	Objective->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Interrupted);
	UnregisterObjectiveFromQuestStateSubsystem(Objective, Call.GetWorld());

	// The hook can end this Step's run, or start the Step again. Either way the Step no longer holds this objective.
	if (LiveObjective == Objective) ReleaseLiveObjective(Call);
}

void UQuestStep::DeactivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
	InterruptObjective(Call);
	ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{};
	CompletionForwardParams = FQuestObjectiveActivationParams{};
	Super::DeactivateInternal(Call, InContextualTag);
}

void UQuestStep::ResetTransientState()
{
	Super::ResetTransientState();
	
	// LiveObjective was a weak tie to the prior PIE's world - don't touch it (GC cleaned up the UObject), just
	// drop the reference. CompletionContext + params are pure value types; reset to empty. QSS unregister:
	// ActiveObjectivesByTag uses TWeakObjectPtr - stale entries become invalid on dereference and queries skip them.
	// Explicit cleanup belongs in the manager's PIE-reset path if/when needed.
	LiveObjective = nullptr;
	CompletionContext = FQuestObjectiveTriggerContext{};
	ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{};
	CompletionForwardParams = FQuestObjectiveActivationParams{};
}

void UQuestStep::EndRun(const FQuestNodeCall& Call)
{
	// An objective still held here belongs to the run that is ending. A running one is interrupted, so an adapter that
	// subscribed to game systems unsubscribes now, while those systems still exist. A completed one is only waiting for its
	// end-of-frame release and already heard its Completed hook, so it is released without a second one.
	InterruptObjective(Call);
	ReleaseLiveObjective(Call);
	CompletionContext = FQuestObjectiveTriggerContext{};
	ReceivedRuntimeContext = FQuestObjectiveRuntimeContext{};
	CompletionForwardParams = FQuestObjectiveActivationParams{};
	Super::EndRun(Call);
}

void UQuestStep::OnObjectiveComplete(FGameplayTag OutcomeTag, FName PathIdentity)
{
	const FQuestNodeCall Call = CallFromCachedGame();   // an objective's delegate carries no game
	if (UQuestObjective* Objective = LiveObjective)
	{
		// Fire the deactivation hook FIRST, before TakeCompletionContext / TakeForwardActivationParams move
		// data out of the objective, so the subclass override can read CompletionContext / ForwardActivation-
		// Params if it needs them. The objective is still live (we're inside its OnQuestObjectiveComplete
		// broadcast).
		const int32 InterruptionsBefore = TimesInterrupted;
		{
			// Loading a save made from inside that hook completes the Step without the objective, which has finished.
			UQuestManagerSubsystem* Manager = Call.GetManager();
			FQuestToDo Rest(EQuestToDoKind::FinishObjective, this, Manager ? Manager->EndingsSoFar : 0);
			Rest.Context = ReceivedRuntimeContext;
			Rest.TimesInterrupted = TimesInterrupted;
			Rest.Completion.OutcomeTag = OutcomeTag;
			Rest.Completion.PathIdentity = PathIdentity;
			Rest.Completion.CallerParams = Objective->GetForwardActivationParams();
			Rest.Payload.CompletionTrigger = Objective->GetCompletionContext();
			const FScopedQuestToDo Remember(Manager, Rest);
			Objective->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Completed);
		}
		UnregisterObjectiveFromQuestStateSubsystem(Objective, Call.GetWorld());

		// That hook is game code, and it can end this Step or the Quest around it, or call Resolve Quest on the Step. Then that is how
		// the Step ends, and the objective's own completion has nothing left to do. The Step may not even hold the objective anymore.
		if (TimesInterrupted != InterruptionsBefore)
		{
			UE_LOG(LogSimpleQuestActivation, Log,
				TEXT("UQuestStep::OnObjectiveComplete : '%s' was ended by its objective's own cleanup, so outcome '%s' doesn't complete it."),
				*GetContextualTag().ToString(), *OutcomeTag.ToString());
			if (LiveObjective == Objective) ScheduleCompletedObjectiveRelease(Call);
			return;
		}

		CompletionContext = Objective->TakeCompletionContext();
		CompletionForwardParams = Objective->TakeForwardActivationParams();

		// *** BINDINGS STAY UP FOR THE REST OF THIS FRAME. *** We are inside the objective's own completion
		// broadcast and the Blueprint chain that called Complete is still running - unbinding here would silently
		// orphan whatever it does next (a PublishTriggerSatisfied, a cleanup publish). So the Step keeps listening
		// and schedules the release for the end of the frame instead: post-completion work is a supported pattern
		// with a definite end, rather than an objective that lives on until the step happens to be deactivated -
		// which, for a step that simply completes, never happens. A second completion cannot slip through; the
		// objective refuses it at the source.
		ScheduleCompletedObjectiveRelease(Call);
	}
	if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->HandleOnNodeCompleted(this, OutcomeTag, PathIdentity);
}

void UQuestStep::FinishAs(const FQuestNodeCall& Call, const FQuestObjectiveRuntimeContext& Received, const FQuestObjectiveTriggerContext& Context, const FQuestObjectiveActivationParams& ForwardParams, const FGameplayTag OutcomeTag, const FName PathIdentity)
{
	ReceivedRuntimeContext = Received;
	CompletionContext = Context;
	CompletionForwardParams = ForwardParams;
	if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->HandleOnNodeCompleted(this, OutcomeTag, PathIdentity);
}

// The live objective's delegates come in through the next five functions, and a delegate carries no game. So each asks the game this Step
// remembers, until the manager is the one an objective tells.
void UQuestStep::OnObjectiveProgress(FQuestObjectiveTriggerContext ProgressContext)
{
	if (UQuestManagerSubsystem* Manager = CallFromCachedGame().GetManager()) Manager->HandleOnNodeProgress(this, ProgressContext);
}

void UQuestStep::OnObjectiveRefused(FGameplayTag RefusalReason, FQuestObjectiveTriggerContext TriggerContext)
{
	if (UQuestManagerSubsystem* Manager = CallFromCachedGame().GetManager()) Manager->HandleOnNodeRefused(this, RefusalReason, TriggerContext);
}

void UQuestStep::OnObjectiveTriggerDeactivation(FGameplayTag OutcomeTag, FQuestObjectiveTriggerContext FinalContext)
{
	if (UQuestManagerSubsystem* Manager = CallFromCachedGame().GetManager()) Manager->HandleOnNodeTriggerDeactivation(this, OutcomeTag, FinalContext);
}

void UQuestStep::OnObjectiveTriggerSatisfied(FQuestObjectiveTriggerContext Context)
{
	if (UQuestManagerSubsystem* Manager = CallFromCachedGame().GetManager()) Manager->HandleOnNodeTriggerSatisfied(this, Context);
}

bool UQuestStep::AllowObjectiveProgress(const EQuestProgressRequest Request, const FQuestObjectiveTriggerContext& Context)
{
	UQuestManagerSubsystem* Manager = CallFromCachedGame().GetManager();
	return !Manager || Manager->AllowStepProgress(this, Request, Context);
}

void UQuestStep::ReleaseLiveObjective(const FQuestNodeCall& Call)
{
	if (!LiveObjective) return;

	LiveObjective->OnQuestObjectiveComplete.RemoveDynamic(this, &UQuestStep::OnObjectiveComplete);
	LiveObjective->OnQuestObjectiveProgress.RemoveDynamic(this, &UQuestStep::OnObjectiveProgress);
	LiveObjective->OnQuestObjectiveRefused.RemoveDynamic(this, &UQuestStep::OnObjectiveRefused);
	LiveObjective->OnQuestObjectiveTriggerDeactivation.RemoveDynamic(this, &UQuestStep::OnObjectiveTriggerDeactivation);
	LiveObjective->OnQuestObjectiveTriggerSatisfied.RemoveDynamic(this, &UQuestStep::OnObjectiveTriggerSatisfied);
	LiveObjective->MarkReleased();

	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestStep::ReleaseLiveObjective : '%s' released '%s'"),
		*GetContextualTag().ToString(), *LiveObjective->GetName());

	LiveObjective = nullptr;
}

void UQuestStep::ScheduleCompletedObjectiveRelease(const FQuestNodeCall& Call)
{
	if (!LiveObjective) return;

	UWorld* World = Call.GetWorld();
	if (!World)
	{
		// Nothing to schedule against, and no frame for post-completion work to run in either. Release now.
		ReleaseLiveObjective(Call);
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
			Step->ReleaseLiveObjective(Step->CallFromCachedGame());   // a timer carries no game
		}
	});
}

void UQuestStep::UnregisterObjectiveFromQuestStateSubsystem(UQuestObjective* Objective, const UWorld* World)
{
	if (!Objective || !World) return;
	if (const UGameInstance* GI = World->GetGameInstance())
	{
		if (UQuestStateSubsystem* StateSubsystem = GI->GetSubsystem<UQuestStateSubsystem>())
		{
			StateSubsystem->UnregisterActiveObjective(Objective);
		}
	}
}

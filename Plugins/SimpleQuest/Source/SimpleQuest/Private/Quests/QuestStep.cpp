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

void UQuestStep::Activate(const FQuestNodeCall& Call, FGameplayTag InContextualTag, const bool bBypassPrerequisites) const
{
	// Whether this game offered the Step through a giver is on this game's record of it.
	const UQuestManagerSubsystem* Manager = Call.GetManager();
	if (Manager && Manager->ReadRecord(*this).bWasGiverGated)
	{
		// Giver semantics: prerequisites gate activation, same as base class.
		Super::Activate(Call, InContextualTag, bBypassPrerequisites);
		return;
	}

	// No giver: activate immediately and let prerequisites gate progression or completion according to PrerequisiteGateMode.
	ActivateInternal(Call, InContextualTag);
}

void UQuestStep::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
	// What the manager stamped for this activation becomes what the Step was started with, on this game's record of the Step. Taken before
	// the start is reported, because the manager's start record reads it, and because a subscriber to the Step's events can activate this
	// Step again.
	if (UQuestManagerSubsystem* Manager = Call.GetManager())
	{
		FQuestToDoNodeState& Record = Manager->RecordOf(*this);
		Record.Received = Record.Pending;
		Record.Pending = FQuestObjectiveRuntimeContext{};
	}

	// The manager starts the objective, once it has written the Step's state and published ACTIVATED and STARTED. A subscriber to either can
	// end the Step, or call Resolve Quest on it, and then this start gets no objective.
	Super::ActivateInternal(Call, InContextualTag);
}

void UQuestStep::StartObjective(const FQuestNodeCall& Call, const FQuestObjectiveRuntimeContext& Runtime, const FGameplayTag InContextualTag) const
{
	// The authored half comes from this Step, and the caller's half goes in as it is. The objective composes the two however it wants (see
	// UQuestObjective::OnObjectiveActivated), and can tell which values are authored and which the caller supplied.
	if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->RecordOf(*this).Received = Runtime;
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

void UQuestStep::InstantiateLiveObjective(const FQuestNodeCall& Call, const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InContextualTag) const
{
	// The objective is kept on the record that the call's game has of this Step, so a Step that no game's quest manager runs gets none.
	UQuestManagerSubsystem* Manager = Call.GetManager();
	UClass* ObjClass = Manager ? QuestObjective.LoadSynchronous() : nullptr;

	// The compiler refuses both of these, so this is a questline compiled before it did, or a class deleted since the last compile.
	if (Manager && (!ObjClass || ObjClass->HasAnyClassFlags(CLASS_Abstract)))
	{
		UE_LOG(LogSimpleQuestActivation, Error,
			TEXT("UQuestStep::InstantiateLiveObjective : '%s' has started with no objective, because its Objective Class '%s' %s. ")
			TEXT("Nothing can complete this Step. Pick its Objective Class again and compile the questline."),
			*InContextualTag.ToString(), *QuestObjective.ToString(),
			ObjClass ? TEXT("is abstract") : TEXT("could not be loaded (deleted, renamed, or moved)"));
		return;
	}
	if (!ObjClass) return;

	// A prior objective can still be here: a completion releases at the end of its frame, and a chain that loops back
	// to this Step lands inside that frame. Release it properly rather than overwriting the pointer and leaving it
	// holding our bindings with nothing left to release it.
	ReleaseLiveObjective(Call);

	// The objective belongs to the game that starts it. This Step is shared by every game that runs the questline, so that game's quest
	// manager is the objective's outer, that game's record of the Step holds it, and the objective is what knows its world.
	UQuestObjective* Objective = NewObject<UQuestObjective>(Manager, ObjClass);
	Objective->SetOwningGame(Call.GetGame());
	Manager->RecordOf(*this).Objective = Objective;

	// What the objective reports goes to the game that is starting it, so that game's manager is the one that listens.
	Manager->ListenToObjective(this, Objective);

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
			StateSubsystem->RegisterActiveObjective(Objective, ObjectiveKeys);
		}
	}

	Objective->DispatchOnObjectiveActivated(Authored, Runtime, InContextualTag);
}

void UQuestStep::RestoreObjective(const FQuestNodeCall& Call, const FQuestObjectiveActivationParams& IncomingParams, FGameplayTag InContextualTag) const
{
	// Rebuild the runtime context from the saved snapshot: the caller's incoming half, plus a Restored provenance stamp
	// so the objective can suppress first-activation side effects. The authored half re-derives from this Step.
	FQuestObjectiveRuntimeContext Runtime;
	Runtime.IncomingParams = IncomingParams;
	Runtime.Provenance = EQuestActivationProvenance::Restored;

	// Kept on this game's record of the Step, so post-restore reads (completion chaining, AssembleEventContext) see the context a live
	// activation would have left behind. No Super::ActivateInternal here - SetQuestLive / lifecycle events / the entry
	// record all fired at the original start and were restored in bulk; re-firing them would double-count.
	if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->RecordOf(*this).Received = Runtime;

	InstantiateLiveObjective(Call, BuildAuthoredConfig(), Runtime, InContextualTag);
}

void UQuestStep::InterruptObjective(const FQuestNodeCall& Call) const
{
	// The count and the objective are on the record that the call's game has of this Step.
	UQuestManagerSubsystem* Manager = Call.GetManager();
	if (!Manager) return;
	FQuestToDoNodeState& Record = Manager->RecordOf(*this);
	++Record.TimesInterrupted;   // even with no objective to interrupt: the Step may still be starting, or its objective may be finishing

	// *** ONLY AN UNFINISHED OBJECTIVE IS RELEASED HERE. *** A completed objective was already dispatched and unregistered
	// at completion and is already queued for release at the end of that frame. Deactivation can arrive inside the
	// same frame - a completion whose cascade tears this step down - and releasing here would undo the very boundary
	// that makes post-completion work legal. Re-firing the hook would also tell a subclass it was Interrupted
	// immediately after telling it it Completed.
	UQuestObjective* Objective = Record.Objective;   // Record is not used past here: the hook below can make the manager add records
	if (!Objective || Objective->HasCompleted()) return;

	// Its hook is running further up the stack, and ended this Step from inside. That call does the rest.
	if (Objective->GetDeactivationReason() != EQuestObjectiveDeactivationReason::Unspecified) return;

	// Symmetric to OnObjectiveActivated: fire the deactivation hook BEFORE the unbind so subclass overrides
	// (universal-adapter pattern: subscribed to game-system events in OnObjectiveActivated) can still inspect
	// targets / objective state and explicitly unsubscribe.
	Objective->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Interrupted);
	UnregisterObjectiveFromQuestStateSubsystem(Objective, Call.GetWorld());

	// The hook can end this Step's run, or start the Step again. Either way this game no longer holds this objective for the Step.
	if (Manager->ReadRecord(*this).Objective == Objective) ReleaseLiveObjective(Call);
}

void UQuestStep::DeactivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
	InterruptObjective(Call);
	if (UQuestManagerSubsystem* Manager = Call.GetManager())
	{
		FQuestToDoNodeState& Record = Manager->RecordOf(*this);
		Record.Received = FQuestObjectiveRuntimeContext{};
		Record.ForwardParams = FQuestObjectiveActivationParams{};
	}
	Super::DeactivateInternal(Call, InContextualTag);
}

void UQuestStep::EndRun(const FQuestNodeCall& Call) const
{
	// An objective this game still holds for the Step belongs to the run that is ending. A running one is interrupted, so an adapter
	// that subscribed to game systems unsubscribes now, while those systems still exist. A completed one is only waiting for its
	// end-of-frame release and already heard its Completed hook, so it is released without a second one.
	InterruptObjective(Call);
	ReleaseLiveObjective(Call);
	if (UQuestManagerSubsystem* Manager = Call.GetManager())
	{
		FQuestToDoNodeState& Record = Manager->RecordOf(*this);
		Record.CompletionContext = FQuestObjectiveTriggerContext{};
		Record.Received = FQuestObjectiveRuntimeContext{};
		Record.ForwardParams = FQuestObjectiveActivationParams{};
	}
	Super::EndRun(Call);
}

void UQuestStep::OnObjectiveComplete(const FQuestNodeCall& Call, FGameplayTag OutcomeTag, FName PathIdentity) const
{
	// Which objective completed, what the Step was started with, and how many times it has been interrupted are all on the record that
	// the call's game has of this Step. The record is read afresh after each hook: game code runs there, and can add records.
	UQuestManagerSubsystem* Manager = Call.GetManager();
	if (!Manager) return;
	if (UQuestObjective* Objective = Manager->ReadRecord(*this).Objective)
	{
		// Fire the deactivation hook FIRST, before TakeCompletionContext / TakeForwardActivationParams move
		// data out of the objective, so the subclass override can read CompletionContext / ForwardActivation-
		// Params if it needs them. The objective is still live (we're inside its OnQuestObjectiveComplete
		// broadcast).
		const int32 InterruptionsBefore = Manager->ReadRecord(*this).TimesInterrupted;
		{
			// Loading a save made from inside that hook completes the Step without the objective, which has finished.
			FQuestToDo Rest(EQuestToDoKind::FinishObjective, this, Manager->StartsAndEndingsSoFar);
			Rest.Context = Manager->ReadRecord(*this).Received;
			Rest.TimesInterrupted = InterruptionsBefore;
			Rest.Completion.OutcomeTag = OutcomeTag;
			Rest.Completion.PathIdentity = PathIdentity;
			Rest.Completion.CallerParams = Objective->GetForwardActivationParams();
			Rest.Payload.CompletionTrigger = Objective->GetCompletionContext();
			const FScopedQuestToDo Remember(Manager, Rest);
			Objective->DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason::Completed);
		}
		UnregisterObjectiveFromQuestStateSubsystem(Objective, Call.GetWorld());

		// That hook is game code, and it can end this Step or the Quest around it, or call Resolve Quest on the Step. Then that is how
		// the Step ends, and the objective's own completion has nothing left to do. The game may not even hold the objective anymore.
		if (Manager->ReadRecord(*this).TimesInterrupted != InterruptionsBefore)
		{
			UE_LOG(LogSimpleQuestActivation, Log,
				TEXT("UQuestStep::OnObjectiveComplete : '%s' was ended by its objective's own cleanup, so outcome '%s' doesn't complete it."),
				*GetContextualTag().ToString(), *OutcomeTag.ToString());
			if (Manager->ReadRecord(*this).Objective == Objective) ScheduleCompletedObjectiveRelease(Call);
			return;
		}

		FQuestToDoNodeState& Record = Manager->RecordOf(*this);
		Record.CompletionContext = Objective->TakeCompletionContext();
		Record.ForwardParams = Objective->TakeForwardActivationParams();

		// *** BINDINGS STAY UP FOR THE REST OF THIS FRAME. *** We are inside the objective's own completion
		// broadcast and the Blueprint chain that called Complete is still running - unbinding here would silently
		// orphan whatever it does next (a PublishTriggerSatisfied, a cleanup publish). So the manager keeps listening
		// and the Step schedules the release for the end of the frame instead: post-completion work is a supported pattern
		// with a definite end, rather than an objective that lives on until the step happens to be deactivated -
		// which, for a step that simply completes, never happens. A second completion cannot slip through; the
		// objective refuses it at the source.
		ScheduleCompletedObjectiveRelease(Call);
	}
	Manager->HandleOnNodeCompleted(this, OutcomeTag, PathIdentity);
}

void UQuestStep::FinishAs(const FQuestNodeCall& Call, const FQuestObjectiveRuntimeContext& Received, const FQuestObjectiveTriggerContext& Context, const FQuestObjectiveActivationParams& ForwardParams, const FGameplayTag OutcomeTag, const FName PathIdentity) const
{
	UQuestManagerSubsystem* Manager = Call.GetManager();
	if (!Manager) return;
	FQuestToDoNodeState& Record = Manager->RecordOf(*this);
	Record.Received = Received;
	Record.CompletionContext = Context;
	Record.ForwardParams = ForwardParams;
	Manager->HandleOnNodeCompleted(this, OutcomeTag, PathIdentity);
}

void UQuestStep::ReleaseLiveObjective(const FQuestNodeCall& Call) const
{
	UQuestManagerSubsystem* Manager = Call.GetManager();
	UQuestObjective* Objective = Manager ? Manager->ReadRecord(*this).Objective.Get() : nullptr;
	if (!Objective) return;

	Manager->StopListeningToObjective(Objective);
	Objective->MarkReleased();

	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestStep::ReleaseLiveObjective : '%s' released '%s'"),
		*GetContextualTag().ToString(), *Objective->GetName());

	Manager->RecordOf(*this).Objective = nullptr;
}

void UQuestStep::ScheduleCompletedObjectiveRelease(const FQuestNodeCall& Call) const
{
	const UQuestManagerSubsystem* Manager = Call.GetManager();
	UQuestObjective* Objective = Manager ? Manager->ReadRecord(*this).Objective.Get() : nullptr;
	if (!Objective) return;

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
	//
	// The timer takes the call along: it belongs to the call's world, so it never outlives the game the call names.
	TWeakObjectPtr<const UQuestStep> WeakStep(this);
	TWeakObjectPtr<UQuestObjective> WeakObjective(Objective);
	World->GetTimerManager().SetTimerForNextTick([WeakStep, WeakObjective, Call]()
	{
		const UQuestStep* Step = WeakStep.Get();
		const UQuestManagerSubsystem* Manager = Call.GetManager();

		// Release ONLY the objective that completed. A re-activation inside the same frame installs a replacement,
		// and releasing that one would unbind a step that has only just started.
		if (Step && Manager && WeakObjective.IsValid() && Manager->ReadRecord(*Step).Objective == WeakObjective.Get())
		{
			Step->ReleaseLiveObjective(Call);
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

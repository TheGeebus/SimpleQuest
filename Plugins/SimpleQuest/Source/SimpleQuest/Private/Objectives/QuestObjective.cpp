// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT


#include "Objectives/QuestObjective.h"
#include "Quests/QuestStep.h"
#include "Engine/GameInstance.h"
#include "GameplayTagContainer.h"
#include "SimpleQuestLog.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestOutcomeTags.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"


namespace
{
	UQuestStateSubsystem* ObjectiveState(const UQuestObjective& Objective)
	{
		auto* World = Objective.GetWorld();
		auto* Instance = World ? World->GetGameInstance() : nullptr;
		return Instance ? Instance->GetSubsystem<UQuestStateSubsystem>() : nullptr;
	}

	// The delivery domain can outlive its subsystem across a nested teardown.
	struct FObjectiveCleanupScope
	{
		explicit FObjectiveCleanupScope(TSharedPtr<FSignalDeliveryDomain> Domain)
			: Lifetime(MoveTemp(Domain))
		{
			if (Lifetime) Cleanup.Emplace(Lifetime->bCleanupOnly, true);
		}

		TSharedPtr<FSignalDeliveryDomain> Lifetime;
		TOptional<TGuardValue<bool>> Cleanup;
	};
}

void UQuestObjective::TryCompleteObjective_Implementation(const FQuestObjectiveTriggerContext& InContext)
{
	/*----------------------------------------------------------------------------------------------------------------*
	 * Set fields on an FQuestObjectiveTriggerContext and pass it to CompleteObjectiveWithOutcome.
	 * Common fields:
	 *   InContext can be forwarded directly for pass-through, or build a new one:
	 *   FQuestObjectiveTriggerContext OutContext;
	 *   OutContext.TriggeredActor = InContext.TriggeredActor;
	 *   OutContext.Instigator = InContext.Instigator;
	 * Game-specific extension - any desired struct type, such as example user-defined struct FMyKillData:
	 *   OutContext.CustomData = FInstancedStruct::Make<FMyKillData>(Target->GetFName(), DamageType, ...);
	 *----------------------------------------------------------------------------------------------------------------*/

	UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Called parent UQuestObjective::TryCompleteObjective. Override this event to provide quest completion logic."));
}

void UQuestObjective::OnObjectiveActivated_Implementation(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime)
{
	// Default composition: authored target classes; authored actors unioned with the caller's runtime actors.
	// Subclasses override to compose differently - they have both halves with full provenance.
	TargetClasses = Authored.TargetClasses;
	TargetActors = Authored.TargetActors;
	TargetActors.Append(Runtime.IncomingParams.Config.TargetActors);
}

void UQuestObjective::DispatchOnObjectiveActivated(const FQuestObjectiveAuthoredConfig& Authored, const FQuestObjectiveRuntimeContext& Runtime, FGameplayTag InOwningStepTag)
{
	// Detached objects are also used for authoring previews. A live step initializes its instance once.
	if (!CanWriteProgress() || OwningStepTag.IsValid()) return;
	if (auto* Parent = GetTypedOuter<UQuestObjective>()) Parent->Parts.AddUnique(this);
	DeactivationHook = EHook::Available;
	OwningStepTag = InOwningStepTag;
	OnObjectiveActivated(Authored, Runtime);
}

UQuestObjective::FActivation UQuestObjective::Activation() const
{
	// A composite can forward work into its tree, but only the actual root
	// can report to a step. Recheck the chain after any call into user code.
	if (bIsReleased) return {};
	const UQuestObjective* Root = this;
	for (auto* Outer = GetOuter(); Outer; Outer = Outer->GetOuter())
	{
		if (auto* Step = Cast<UQuestStep>(Outer))
		{
			if (Step->GetLiveObjective() != Root) return {};
			// A direct reference to a replacement objective grants no more authority
			// than a command sent through the manager during the same callback.
			const auto* State = ObjectiveState(*this);
			if (State && State->Delivery && State->Delivery->bCleanupOnly) return {EAccess::ReadOnly};
			return {EAccess::Gameplay, Root == this ? Step : nullptr};
		}
		if (const auto* Parent = Cast<UQuestObjective>(Outer))
		{
			if (Parent->bIsReleased || Parent->bHasCompleted) return {};
			Root = Parent;
		}
	}
	return {EAccess::Gameplay};
}

UQuestStep* UQuestObjective::LiveOwner() const
{
	const FActivation Scope = Activation();
	return Scope.RootStep;
}

bool UQuestObjective::CanWriteProgress() const
{
	return !bHasCompleted && Activation().CanMutate();
}

void UQuestObjective::Deliver(FDeliveryKey, const FQuestObjectiveTriggerContext& Trigger)
{
	ExecuteTrigger(Trigger);
}

void UQuestObjective::Deliver(FDeliveryKey, const FSimpleQuestObjectiveSaveState& Progress)
{
	if (!CanWriteProgress()) return;
	const TGuardValue<bool> Scope(bRestoringProgress, true);
	RestoreObjectiveState(Progress);
}

bool UQuestObjective::ConsumeRestore()
{
	if (!CanWriteProgress()) return false;
	if (!LiveOwner()) return true;
	return std::exchange(bRestoringProgress, false);
}

void UQuestObjective::DispatchTryCompleteObjective(const FQuestObjectiveTriggerContext& InContext)
{
	const FActivation Scope = Activation();
	if (bHasCompleted || !Scope.CanMutate()) return;
	if (auto* Step = Scope.RootStep)
	{
		auto* GI = Step->GetWorld() ? Step->GetWorld()->GetGameInstance() : nullptr;
		if (auto* Manager = GI ? GI->GetSubsystem<UQuestManagerSubsystem>() : nullptr)
			Manager->TriggerObjective(*this, InContext);
		return;
	}
	ExecuteTrigger(InContext);
}

void UQuestObjective::ExecuteTrigger(const FQuestObjectiveTriggerContext& InContext)
{
	const auto Updating = GuardQuestStateChange();
	// Nested calls borrow the current context. The outer attempt owns the delayed response.
	if (!ActiveTrigger) LastTriggerContext = InContext;
	const TGuardValue<const FQuestObjectiveTriggerContext*> Attempt(ActiveTrigger, &InContext);
	TryCompleteObjective(InContext);
}

FQuestStateChange UQuestObjective::GuardQuestStateChange() const
{
	// Local notifications from an old objective do not advance the new run's revision.
	const UWorld* World = Activation().CanMutate() ? GetWorld() : nullptr;
	const UGameInstance* Instance = World ? World->GetGameInstance() : nullptr;
	return FQuestStateChange(Instance ? Instance->GetSubsystem<UQuestManagerSubsystem>() : nullptr);
}

FQuestObjectiveTriggerContext UQuestObjective::ResolveTriggerContext(const FQuestObjectiveTriggerContext& AdopterContext) const
{
	const FQuestObjectiveTriggerContext& Origin = ActiveTrigger ? *ActiveTrigger : LastTriggerContext;
	FQuestObjectiveTriggerContext Out = AdopterContext;
	if (!Out.TriggeredActor) Out.TriggeredActor = Origin.TriggeredActor;
	if (!Out.Instigator.IsValid()) Out.Instigator = Origin.Instigator;
	if (!Out.CustomData.IsValid()) Out.CustomData = Origin.CustomData;
	if (!Out.CustomTag.IsValid()) Out.CustomTag = Origin.CustomTag;
	if (Origin.OriginatingTriggerComponent.IsValid()) Out.OriginatingTriggerComponent = Origin.OriginatingTriggerComponent;
	return Out;
}

void UQuestObjective::DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason Reason)
{
	if (DeactivationHook == EHook::InCallback || DeactivationHook == EHook::Delivered) return;
	if (Activation().Access == EAccess::ReadOnly) return;
	const bool bInterrupted = Reason == EQuestObjectiveDeactivationReason::Interrupted;
	if (DeactivationHook == EHook::Available || (bInterrupted && !bIsReleased))
	{
		if (!bIsReleased) StopTree(Reason);
		return;
	}

	// Claim before entering user code. An explicitly forwarded completion may
	// outlive its run if the parent ended it inside its own callback.
	const bool bRetired = bIsReleased && DeactivationHook == EHook::Optional;
	DeactivationHook = bRetired ? EHook::Delivered : EHook::InCallback;
	const auto* State = bRetired ? ObjectiveState(*this) : nullptr;
	const FObjectiveCleanupScope Cleanup(State ? State->Delivery : nullptr);
	const TGuardValue<EQuestObjectiveDeactivationReason> Scope(DeactivationReason, Reason);
	OnObjectiveDeactivated();
	DeactivationHook = EHook::Delivered;
	OwningStepTag = FGameplayTag();
}

void UQuestObjective::RestoreObjectiveState_Implementation(const FSimpleQuestObjectiveSaveState& State)
{
}

FSimpleQuestObjectiveSaveState UQuestObjective::CaptureObjectiveState_Implementation() const
{
	return FSimpleQuestObjectiveSaveState{};
}

void UQuestObjective::OnObjectiveDeactivated_Implementation()
{
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::OnObjectiveDeactivated_Implementation - base no-op. Override in "
		"subclass to unsubscribe from external event sources, tear down UI handles, release timers, etc. (%s)"), *GetFullName());
}

TArray<FGameplayTag> UQuestObjective::GetPossibleOutcomes() const
{
	return {};
}

bool UQuestObjective::WarnIfReleased(const TCHAR* EntryPoint) const
{
	if (Activation().Access != EAccess::Retired) return false;

	UE_LOG(LogSimpleQuestActivation, Warning,
		TEXT("%s: '%s' was released by its owning Step. The step no longer receives this call. ")
		TEXT("Publish before yielding, or move the work into the next Step."),
		EntryPoint, *GetFullName());
	return true;
}

void UQuestObjective::BindStepSignals()
{
	OnQuestObjectiveComplete.AddDynamic(this, &UQuestObjective::ForwardComplete);
	OnQuestObjectiveProgress.AddDynamic(this, &UQuestObjective::ForwardProgress);
	OnQuestObjectiveRefused.AddDynamic(this, &UQuestObjective::ForwardRefused);
	OnQuestObjectiveTriggerDeactivation.AddDynamic(this, &UQuestObjective::ForwardTriggerDeactivation);
	OnQuestObjectiveTriggerSatisfied.AddDynamic(this, &UQuestObjective::ForwardTriggerSatisfied);
}

void UQuestObjective::ForwardComplete(FGameplayTag OutcomeTag, FName PathIdentity)
{
	if (bHasCompleted || !LiveOwner()) return;
	FinishObjective(OutcomeTag, PathIdentity, {}, {}, NAME_None);
}

void UQuestObjective::ForwardProgress(FQuestObjectiveTriggerContext Context)
{
	if (!LiveOwner()) return;
	const auto Updating = GuardQuestStateChange();
	PublishObservation(TEXT("OnQuestObjectiveProgress"), &UQuestStep::OnObjectiveProgress,
		NAME_None, OnQuestObjectiveProgress, Context);
}

void UQuestObjective::ForwardRefused(FGameplayTag Reason, FQuestObjectiveTriggerContext Context)
{
	if (!LiveOwner()) return;
	const auto Updating = GuardQuestStateChange();
	PublishObservation(TEXT("OnQuestObjectiveRefused"), &UQuestStep::OnObjectiveRefused,
		NAME_None, OnQuestObjectiveRefused, Reason, Context);
}

void UQuestObjective::ForwardTriggerDeactivation(FGameplayTag OutcomeTag, FQuestObjectiveTriggerContext Context)
{
	if (!LiveOwner()) return;
	const auto Updating = GuardQuestStateChange();
	PublishObservation(TEXT("OnQuestObjectiveTriggerDeactivation"), &UQuestStep::OnObjectiveTriggerDeactivation,
		NAME_None, OnQuestObjectiveTriggerDeactivation, OutcomeTag, Context);
}

void UQuestObjective::ForwardTriggerSatisfied(FQuestObjectiveTriggerContext Context)
{
	if (!LiveOwner()) return;
	const auto Updating = GuardQuestStateChange();
	PublishObservation(TEXT("OnQuestObjectiveTriggerSatisfied"), &UQuestStep::OnObjectiveTriggerSatisfied,
		NAME_None, OnQuestObjectiveTriggerSatisfied, Context);
}

void UQuestObjective::CompleteObjectiveWithOutcome(FGameplayTag OutcomeTag, FName PathIdentity, const FQuestObjectiveTriggerContext& InCompletionContext, const FQuestObjectiveActivationParams& InForwardParams)
{
	FinishObjective(OutcomeTag, PathIdentity, InCompletionContext, InForwardParams,
		GET_FUNCTION_NAME_CHECKED(UQuestObjective, ForwardComplete));
}

void UQuestObjective::FinishObjective(FGameplayTag OutcomeTag, FName PathIdentity, const FQuestObjectiveTriggerContext& InCompletionContext,
	const FQuestObjectiveActivationParams& InForwardParams, FName Forwarder)
{
	// *** ONE COMPLETION PER ACTIVATION. *** Set before the broadcast, not after, so a re-entrant call from inside
	// the cascade is refused too. This is the same rule RefuseOverlappingExitAttribution enforces at compile time
	// for the graph - a single activation resolving twice breaks resolution history, Grant Once, and any
	// prerequisite that counts completions - stated here so Blueprint cannot do what the compiler forbids.
	if (bHasCompleted)
	{
		UE_LOG(LogSimpleQuestActivation, Warning,
			TEXT("CompleteObjectiveWithOutcome: '%s' has already completed; refusing a second completion with outcome '%s'. ")
			TEXT("A Step resolves once per activation. Work placed after a Complete Objective node is supported, but a ")
			TEXT("second completion is not - put mutually exclusive completions on separate branches instead."),
			*GetFullName(), *OutcomeTag.ToString());
		return;
	}

	// Any Outcome is a property of a WIRE, not a value a Step can end on. Completing with it resolves the Step on a
	// path nothing can match, so downstream prerequisites and OutcomeFilters silently never fire while the routing
	// still appears to work. Refused rather than warned: there is no legitimate use.
	if (OutcomeTag == TAG_Outcome_AnyOutcome)
	{
		UE_LOG(LogSimpleQuestActivation, Warning,
			TEXT("CompleteObjectiveWithOutcome: '%s' tried to complete with Any Outcome. Any Outcome describes a pin that ")
			TEXT("fires regardless of outcome - it is not an outcome. Pick one this Objective's class declares."),
			*GetFullName());
		return;
	}

	// A released Objective can still reach here with bHasCompleted false - it was interrupted rather than completed.
	// Refused rather than warned-and-continued like the pure publishes below: this one MUTATES state, and letting it
	// set bHasCompleted / CompletionContext on an Objective nobody is bound to resolves nothing while making a later
	// legitimate completion impossible.
	if (!CanWriteProgress())
	{
		WarnIfReleased(TEXT("CompleteObjectiveWithOutcome"));
		return;
	}

	const auto Updating = GuardQuestStateChange();
	bHasCompleted = true;
	
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(InCompletionContext);
	CompletionContext = Effective;
	ForwardActivationParams = InForwardParams;
	
	// Carry the completer's attribution downstream when the caller supplied no forward params of its own, so rewards
	// (and any downstream node) see who/what completed this. Lineage (Origin*) is set by the chain, not here.
	if (!ForwardActivationParams.Instigator.IsValid()) ForwardActivationParams.Instigator = Effective.Instigator;
	if (!ForwardActivationParams.CustomData.IsValid()) ForwardActivationParams.CustomData = Effective.CustomData;
	if (!ForwardActivationParams.CustomTag.IsValid())  ForwardActivationParams.CustomTag  = Effective.CustomTag;
	
	// Auto-derive PathIdentity from OutcomeTag.GetTagName() when caller didn't supply one explicitly. Static K2
	// placements supply NAME_None and depend on this fallback for back-compat; dynamic K2 placements supply an
	// explicit PathIdentity from the node's authored PathName.
	const FName ResolvedPath = PathIdentity.IsNone() ? OutcomeTag.GetTagName() : PathIdentity;
	// Acceptance above is final. A synchronous stop can revoke subsequent
	// commands, but it cannot cancel the direct notification already owed.
	PublishObservation(TEXT("CompleteObjectiveWithOutcome"), &UQuestStep::OnObjectiveComplete,
		Forwarder, OnQuestObjectiveComplete, OutcomeTag, ResolvedPath);

	// No forced teardown. The Step releases its reference at the end of THIS frame (UQuestStep::ScheduleCompletedObjectiveRelease) -
	// which is what keeps the rest of this execution chain working - and garbage collection takes the objective once
	// that last reference goes.
}

template <typename TOwnerHandler, typename TDelegate, typename... TArgs>
void UQuestObjective::PublishObservation(const TCHAR* EntryPoint, TOwnerHandler Handler, FName Forwarder, TDelegate& Direct, const TArgs&... Args)
{
	// The step may stop the run, replace it and collect garbage inside its handler.
	const TStrongObjectPtr<UQuestObjective> KeepAlive(this);
	const FActivation Source = Activation();
	if (Source.Access == EAccess::ReadOnly) return;
	// Pin the owner as well. An Ended listener can replace the registry and
	// collect garbage before the owner's original delegate call unwinds.
	const TStrongObjectPtr<UQuestStep> Owner(Source.RootStep);
	const auto* State = ObjectiveState(*this);
	const auto Domain = State ? State->Delivery : nullptr;
	if (Owner.IsValid()) (Owner.Get()->*Handler)(Args...);
	else if (Source.Access == EAccess::Retired) WarnIfReleased(EntryPoint);

	// A native Broadcast is already delivering to the other subscribers.
	if (Forwarder.IsNone()) return;

	// Helpers deliver to the owner even if the delegate was cleared. Omit
	// only our forwarding binding from the observer snapshot. Keep the live
	// delegate intact in case a listener publishes again synchronously.
	TDelegate Observers = Direct;
	Observers.Remove(this, Forwarder);

	// A retired sender still owes its observers the notification. It cannot
	// lend them permission to issue commands against a replacement activation.
	const FObjectiveCleanupScope LocalOnly(Activation().CanMutate() ? nullptr : Domain);
	Observers.Broadcast(Args...);
}

void UQuestObjective::ReportProgress(const FQuestObjectiveTriggerContext& ProgressContext)
{
	const auto Updating = GuardQuestStateChange();
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(ProgressContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ReportProgress: %d/%d - %s"), Effective.CurrentCount, Effective.RequiredCount, *GetFullName());
	PublishObservation(TEXT("ReportProgress"), &UQuestStep::OnObjectiveProgress,
		GET_FUNCTION_NAME_CHECKED(UQuestObjective, ForwardProgress), OnQuestObjectiveProgress, Effective);
}

void UQuestObjective::RefuseTrigger(FGameplayTag RefusalReason, const FQuestObjectiveTriggerContext& TriggerContext)
{
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(TriggerContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::RefuseTrigger : Reason=%s, TriggeredActor=%s - %s"),
		*RefusalReason.ToString(),
		Effective.TriggeredActor ? *Effective.TriggeredActor->GetName() : TEXT("(none)"),
		*GetFullName());
	PublishObservation(TEXT("RefuseTrigger"), &UQuestStep::OnObjectiveRefused,
		GET_FUNCTION_NAME_CHECKED(UQuestObjective, ForwardRefused), OnQuestObjectiveRefused, RefusalReason, Effective);
}

void UQuestObjective::PublishTriggerDeactivation(FGameplayTag OutcomeTag, const FQuestObjectiveTriggerContext& FinalContext)
{
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(FinalContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::PublishTriggerDeactivation : Outcome=%s - %s"),
		*OutcomeTag.ToString(),
		*GetFullName());
	PublishObservation(TEXT("PublishTriggerDeactivation"), &UQuestStep::OnObjectiveTriggerDeactivation,
		GET_FUNCTION_NAME_CHECKED(UQuestObjective, ForwardTriggerDeactivation), OnQuestObjectiveTriggerDeactivation, OutcomeTag, Effective);
}

void UQuestObjective::PublishTriggerSatisfied(const FQuestObjectiveTriggerContext& TriggerContext)
{
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(TriggerContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::PublishTriggerSatisfied : actor=%s - %s"),
		Effective.TriggeredActor ? *Effective.TriggeredActor->GetName() : TEXT("null"),
		*GetFullName());
	PublishObservation(TEXT("PublishTriggerSatisfied"), &UQuestStep::OnObjectiveTriggerSatisfied,
		GET_FUNCTION_NAME_CHECKED(UQuestObjective, ForwardTriggerSatisfied), OnQuestObjectiveTriggerSatisfied, Effective);
}

void UQuestObjective::MarkReleased()
{
	if (!bIsReleased && Activation().Access != EAccess::ReadOnly) StopTree({});
}

void UQuestObjective::StopTree(TOptional<EQuestObjectiveDeactivationReason> Reason)
{
	// A missing reason means silent release, including end-of-frame teardown.
	// A normal completion keeps its link to the step until that boundary.
	const bool bInterrupted = Reason == EQuestObjectiveDeactivationReason::Interrupted;
	const bool bRelease = !Reason.IsSet() || bInterrupted;
	auto* State = bRelease ? ObjectiveState(*this) : nullptr;
	const FObjectiveCleanupScope Cleanup(State ? State->Delivery : nullptr);

	// Pin every live part before an extension can drop references or run GC.
	// Revocation must not consume a hook the parent is still forwarding.
	TArray<TStrongObjectPtr<UQuestObjective>, TInlineAllocator<4>> Tree;
	TArray<UQuestObjective*, TInlineAllocator<4>> OpenedHere;
	Tree.Emplace(this);
	if (bRelease)
	{
		// A part may stop independently. The traversal now owns its cleanup.
		if (auto* Parent = GetTypedOuter<UQuestObjective>()) Parent->Parts.RemoveSingle(this);
	}
	for (int32 Index = 0; Index < Tree.Num(); ++Index)
	{
		auto* Objective = Tree[Index].Get();
		for (UQuestObjective* Child : Objective->Parts)
		{
			if (IsValid(Child) && !Child->bIsReleased) Tree.Emplace(Child);
		}
		auto& Hook = Objective->DeactivationHook;
		if (bInterrupted && (Hook == EHook::Available || Hook == EHook::Optional))
			Hook = EHook::Required;
		else if (!bRelease && Hook == EHook::Available)
		{
			Hook = EHook::Optional;
			OpenedHere.Add(Objective);
		}
		if (bRelease)
		{
			Objective->bIsReleased = true;
			if (Hook == EHook::InCallback) Hook = EHook::Delivered;
			Objective->Parts.Reset();
			if (State) State->UnregisterActiveObjective(Objective);
		}
	}

	if (bInterrupted)
	{
		// An explicit delivery wins. The fallback must respect a part's own result
		// even when the parent was still waiting for another part.
		for (const auto& Objective : Tree)
		{
			if (Objective->DeactivationHook != EHook::Required) continue;
			const bool bFinishedPart = Objective.Get() != this && Objective->HasCompleted();
			Objective->DispatchOnObjectiveDeactivated(bFinishedPart ? EQuestObjectiveDeactivationReason::Completed : *Reason);
		}
	}
	else if (Reason.IsSet())
	{
		// Only the author knows which parts succeeded. Never invent a child outcome.
		DispatchOnObjectiveDeactivated(*Reason);
		// A child can finish its parent while still forwarding its own callback.
		// Close only this invocation's outstanding deliveries. Tree pins the objects.
		for (auto* Objective : OpenedHere)
			if (Objective->DeactivationHook == EHook::Optional) Objective->DeactivationHook = EHook::Available;
	}
	if (State)
	{
		for (const auto& Objective : Tree) State->ReleaseTargets(*Objective.Get());
	}
}

void UQuestObjective::EnableTargetObject(UObject* Target, bool bIsTargetEnabled) const
{
	if (!IsValid(Target)) return;
	// Interruption revokes gameplay before cleanup. A completion hook can instead
	// lose its owner mid-call, for example by replacing the run.
	const auto Access = Activation().Access;
	if (Access == EAccess::ReadOnly) return;
	if (Access == EAccess::Retired && (bIsTargetEnabled || DeactivationHook != EHook::InCallback)) return;
	if (auto* State = ObjectiveState(*this))
		State->UpdateTarget(*this, Target, bIsTargetEnabled);
	else
		OnEnableTarget.Broadcast(Target, bIsTargetEnabled);
}

void UQuestObjective::EnableQuestTargetActors(bool bIsTargetEnabled)
{
	for (const auto Target : TargetActors)
	{
		if (AActor* TargetActor = Target.LoadSynchronous())
		{
			UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::EnableQuestTargetActor : enabling target actor: %s"), *TargetActor->GetFName().ToString());
			EnableTargetObject(TargetActor, bIsTargetEnabled);
		}
	}
}

void UQuestObjective::EnableQuestTargetClasses(bool bIsTargetEnabled) const
{
	for (const TSoftClassPtr<AActor>& SoftClass  : TargetClasses)
	{
		// Synchronous load at use time - designer authored a soft ref, hard UClass is only needed here.
		if (UClass* Loaded = SoftClass.LoadSynchronous())
		{
			EnableTargetObject(Loaded, bIsTargetEnabled);
		}
	}
}

TArray<FGameplayTag> UQuestObjective::GetOwningStepAliasTags() const
{
	if (!OwningStepTag.IsValid()) return {};
	const UWorld* World = GetWorld();
	if (!World) return {};
	const UGameInstance* GI = World->GetGameInstance();
	if (!GI) return {};
	const UQuestStateSubsystem* QSS = GI->GetSubsystem<UQuestStateSubsystem>();
	if (!QSS) return {};
	return QSS->GetAssetScopedAliasTagsForCanonical(OwningStepTag);
}

TArray<FQuestRoleSourceInfo> UQuestObjective::GetTriggersTargetingThisStep() const
{
	if (!OwningStepTag.IsValid()) return {};
	const UWorld* World = GetWorld();
	if (!World) return {};
	const UGameInstance* GI = World->GetGameInstance();
	if (!GI) return {};
	const UQuestStateSubsystem* QSS = GI->GetSubsystem<UQuestStateSubsystem>();
	return QSS ? QSS->GetActiveTriggersForTag(OwningStepTag) : TArray<FQuestRoleSourceInfo>{};
}

TArray<FQuestRoleSourceInfo> UQuestObjective::GetGiversTargetingThisStep() const
{
	if (!OwningStepTag.IsValid()) return {};
	const UWorld* World = GetWorld();
	if (!World) return {};
	const UGameInstance* GI = World->GetGameInstance();
	if (!GI) return {};
	const UQuestStateSubsystem* QSS = GI->GetSubsystem<UQuestStateSubsystem>();
	return QSS ? QSS->GetActiveGiversForTag(OwningStepTag) : TArray<FQuestRoleSourceInfo>{};
}


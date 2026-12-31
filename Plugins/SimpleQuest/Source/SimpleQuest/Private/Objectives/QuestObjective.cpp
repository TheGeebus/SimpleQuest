// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT


#include "Objectives/QuestObjective.h"
#include "GameplayTagContainer.h"
#include "SimpleQuestLog.h"
#include "Engine/GameInstance.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestOutcomeTags.h"
#include "Subsystems/QuestStateSubsystem.h"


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
	OwningStepTag = InOwningStepTag;
	OnObjectiveActivated(Authored, Runtime);
}

void UQuestObjective::DispatchTryCompleteObjective(const FQuestObjectiveTriggerContext& InContext)
{
	LastTriggerContext = InContext;
	TryCompleteObjective(InContext);
}

bool UQuestObjective::RequestProgress(const FQuestObjectiveTriggerContext& InContext)
{
	if (WarnIfReleased(TEXT("RequestProgress"))) return false;
	if (bHasCompleted)
	{
		UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("RequestProgress: '%s' has already completed; nothing counted"), *GetFullName());
		return false;
	}

	// No Trigger component sent this, but a context saved from an earlier fire still names the one that sent that. Left in, the
	// response to this unit would go to that component.
	FQuestObjectiveTriggerContext Context = InContext;
	Context.OriginatingTriggerComponent = nullptr;

	if (!PassesProgressGate(EQuestProgressRequest::Input, Context)) return false;

	DispatchTryCompleteObjective(Context);
	return true;
}

FQuestObjectiveTriggerContext UQuestObjective::ResolveTriggerContext(const FQuestObjectiveTriggerContext& AdopterContext) const
{
	FQuestObjectiveTriggerContext Out = AdopterContext;
	if (!Out.TriggeredActor) Out.TriggeredActor = LastTriggerContext.TriggeredActor;
	if (!Out.Instigator.IsValid()) Out.Instigator = LastTriggerContext.Instigator;
	if (!Out.CustomData.IsValid()) Out.CustomData = LastTriggerContext.CustomData;
	if (!Out.CustomTag.IsValid()) Out.CustomTag = LastTriggerContext.CustomTag;
	Out.OriginatingTriggerComponent = LastTriggerContext.OriginatingTriggerComponent;
	return Out;
}

void UQuestObjective::DispatchOnObjectiveDeactivated(EQuestObjectiveDeactivationReason Reason)
{
	DeactivationReason = Reason;
	OnObjectiveDeactivated();
	// Clear cached identity after the subclass override has had its last chance to read it - keeps GetOwningStepTag()
	// and GetDeactivationReason() honest after the Step releases this Objective. The Step also calls
	// UnregisterActiveObjective on the QSS (see UQuestStep::DeactivateInternal / OnObjectiveComplete) so the
	// live-objective registry stays in sync.
	DeactivationReason = EQuestObjectiveDeactivationReason::Unspecified;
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

UWorld* UQuestObjective::GetWorld() const
{
	if (const UGameInstance* Game = OwningGame.Get()) return Game->GetWorld();

	// No game: the class default object, or an objective no Step created. UObject's own GetWorld finds none either, and going on to
	// it keeps the Blueprint editor reading this class as it always has, since it asks the default object.
	return Super::GetWorld();
}

bool UQuestObjective::WarnIfReleased(const TCHAR* EntryPoint) const
{
	if (!bIsReleased) return false;

	UE_LOG(LogSimpleQuestActivation, Warning,
		TEXT("%s: '%s' was released by its owning Step, so nothing in the framework is listening any more. Work placed ")
		TEXT("after a Complete Objective node runs for the rest of that frame - this call arrived later, from a timer, a ")
		TEXT("Delay, or an async callback. Publish before yielding, or move the work into the next Step."),
		EntryPoint, *GetFullName());
	return true;
}

void UQuestObjective::CompleteObjectiveWithOutcome(FGameplayTag OutcomeTag, FName PathIdentity, const FQuestObjectiveTriggerContext& InCompletionContext, const FQuestObjectiveActivationParams& InForwardParams)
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
	if (WarnIfReleased(TEXT("CompleteObjectiveWithOutcome"))) return;

	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(InCompletionContext);

	// *** ASK BEFORE bHasCompleted IS SET. *** A Blocked Step refuses, and this objective must be able to complete later. Once
	// the flag is set it can't: every later attempt is turned away at the top of this function, and the Step lets the objective
	// go at the end of the frame. Unmet prerequisites are not a refusal; the Step takes the completion and holds it.
	if (!PassesProgressGate(EQuestProgressRequest::Completion, Effective)) return;

	bHasCompleted = true;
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
	OnQuestObjectiveComplete.Broadcast(OutcomeTag, ResolvedPath);

	// No forced teardown. The Step releases its reference at the end of THIS frame (UQuestStep::ScheduleCompletedObjectiveRelease) -
	// which is what keeps the rest of this execution chain working - and garbage collection takes the objective once
	// that last reference goes.
}

void UQuestObjective::ReportProgress(const FQuestObjectiveTriggerContext& ProgressContext)
{
	WarnIfReleased(TEXT("ReportProgress"));
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(ProgressContext);
	if (!PassesProgressGate(EQuestProgressRequest::Report, Effective)) return;

	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ReportProgress: %d/%d - %s"), Effective.CurrentCount, Effective.RequiredCount, *GetFullName());
	OnQuestObjectiveProgress.Broadcast(Effective);
}

bool UQuestObjective::PassesProgressGate(const EQuestProgressRequest Request, const FQuestObjectiveTriggerContext& Context) const
{
	// A released objective has no Step to answer for it any more. The publish functions have already warned about that.
	return bIsReleased || !ProgressGate.IsBound() || ProgressGate.Execute(Request, Context);
}

void UQuestObjective::RefuseTrigger(FGameplayTag RefusalReason, const FQuestObjectiveTriggerContext& TriggerContext)
{
	WarnIfReleased(TEXT("RefuseTrigger"));
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(TriggerContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::RefuseTrigger : Reason=%s, TriggeredActor=%s - %s"),
		*RefusalReason.ToString(),
		Effective.TriggeredActor ? *Effective.TriggeredActor->GetName() : TEXT("(none)"),
		*GetFullName());
	OnQuestObjectiveRefused.Broadcast(RefusalReason, Effective);
}

void UQuestObjective::PublishTriggerDeactivation(FGameplayTag OutcomeTag, const FQuestObjectiveTriggerContext& FinalContext)
{
	WarnIfReleased(TEXT("PublishTriggerDeactivation"));
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(FinalContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::PublishTriggerDeactivation : Outcome=%s - %s"),
		*OutcomeTag.ToString(),
		*GetFullName());
	OnQuestObjectiveTriggerDeactivation.Broadcast(OutcomeTag, Effective);
}

void UQuestObjective::PublishTriggerSatisfied(const FQuestObjectiveTriggerContext& TriggerContext)
{
	WarnIfReleased(TEXT("PublishTriggerSatisfied"));
	const FQuestObjectiveTriggerContext Effective = ResolveTriggerContext(TriggerContext);
	UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestObjective::PublishTriggerSatisfied : actor=%s - %s"),
		Effective.TriggeredActor ? *Effective.TriggeredActor->GetName() : TEXT("null"),
		*GetFullName());
	OnQuestObjectiveTriggerSatisfied.Broadcast(Effective);
}

void UQuestObjective::EnableTargetObject(UObject* Target, bool bIsTargetEnabled) const
{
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
			OnEnableTarget.Broadcast(Loaded, bIsTargetEnabled);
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


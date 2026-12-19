// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Components/QuestTriggerComponent.h"
#include "Objectives/QuestObjective.h"
#include "SimpleQuestLog.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/QuestTagComposer.h"

UQuestTriggerComponent::UQuestTriggerComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
}

void UQuestTriggerComponent::PerformDeferredRegistration()
{
    Super::PerformDeferredRegistration();
    if (!SignalSubsystem) return;

    for (const FGameplayTag& StepTag : StepTagsToTrigger)
    {
        SubscribeTriggerStep(StepTag);
    }
    for (const FGameplayTag& StepTag : GetRegisteredStepTagsToTrigger())
    {
        TriggerCatchUpForStep(StepTag);
    }
}

void UQuestTriggerComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    // The base already cancels the deferred timer and bulk-unsubscribes this listener from the bus. What it cannot
    // reach is SimpleQuest's role registry: weak pointers would auto-skip a dead component on query, but explicit
    // removal keeps the registry compact across repeated activate/end cycles - PIE bounce, level streaming.
    if (const UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
    {
        if (UQuestStateSubsystem* StateSubsystem = GI->GetSubsystem<UQuestStateSubsystem>())
        {
            StateSubsystem->UnregisterAllRoleSources(this);
        }
    }
    SubscriptionHandlesByTag.Empty();
    Super::EndPlay(EndPlayReason);
}

void UQuestTriggerComponent::SubscribeTriggerStep(FGameplayTag StepTag)
{
    if (!SignalSubsystem || !StepTag.IsValid()) return;

    if (!FQuestTagComposer::IsTagRegisteredInRuntime(StepTag))
    {
        UE_LOG(LogSimpleQuestSubscription, Warning,
            TEXT("UQuestTriggerComponent::SubscribeTriggerStep : '%s' holds stale step tag '%s' - skipping subscribe. ")
            TEXT("Use Stale Quest Tags (Window → Developer Tools → Debug) to clean up."),
            GetOwner() ? *GetOwner()->GetActorNameOrLabel() : TEXT("unknown"), *StepTag.ToString());
        return;
    }

    // Trigger-side subscriptions, captured into this component's own per-tag handle map so RemoveTagsFromTrigger
    // unsubscribes them selectively. Same five subs the bulk path used.
    TArray<FDelegateHandle>& Handles = SubscriptionHandlesByTag.FindOrAdd(StepTag);
    Handles.Add(SignalSubsystem->SubscribeMessage<FQuestStartedEvent>(StepTag, this, &UQuestTriggerComponent::OnTriggerActivated, FSignalRoutingDefaults::ExactOnly));
    Handles.Add(SignalSubsystem->SubscribeMessage<FQuestTriggerResponseEvent>(StepTag, this, &UQuestTriggerComponent::HandleQuestTriggerResponse, FSignalRoutingDefaults::ExactOnly));
    Handles.Add(SignalSubsystem->SubscribeMessage<FQuestProgressRefusedEvent>(StepTag, this, &UQuestTriggerComponent::HandleQuestTriggerBlocked, FSignalRoutingDefaults::ExactOnly));
    Handles.Add(SignalSubsystem->SubscribeMessage<FQuestTriggerDeactivatedEvent>(StepTag, this, &UQuestTriggerComponent::HandleQuestTriggerDeactivated, FSignalRoutingDefaults::ExactOnly));
    Handles.Add(SignalSubsystem->SubscribeMessage<FQuestTriggerSatisfiedEvent>(StepTag, this, &UQuestTriggerComponent::HandleQuestTriggerSatisfied, FSignalRoutingDefaults::ExactOnly));

    if (UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
    {
        if (UQuestStateSubsystem* StateSubsystem = GI->GetSubsystem<UQuestStateSubsystem>())
        {
            StateSubsystem->RegisterTriggerSource(this, FGameplayTagContainer(StepTag));  // per-tag, additive
        }
    }
}

void UQuestTriggerComponent::TriggerCatchUpForStep(FGameplayTag StepTag)
{
    UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
    UWorldStateSubsystem* WorldState = GI ? GI->GetSubsystem<UWorldStateSubsystem>() : nullptr;
    UQuestStateSubsystem* StateSubsystem = GI ? GI->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!WorldState) return;

    const FGameplayTag LiveFact = FQuestTagComposer::ResolveStateFactTag(StepTag, EQuestStateLeaf::Live);
    if (!LiveFact.IsValid() || !WorldState->HasFact(LiveFact)) return;

    // Spawned/added into an already-Live step - replay the activation path. OnTriggerActivated's dup-guard keeps it
    // idempotent against the live path.
    FQuestEventPayload Payload;
    Payload.NodeInfo.QuestTag = StepTag;
    AActor* RecoveredGiver = StateSubsystem ? StateSubsystem->GetLastGiverActor(StepTag) : nullptr;
    OnTriggerActivated(StepTag, FQuestStartedEvent(StepTag, Payload, RecoveredGiver));
}

void UQuestTriggerComponent::OnTriggerActivated(FGameplayTag Channel, const FQuestStartedEvent& Event)
{
    if (!SignalSubsystem) return;
    
    // Guard: the delivering channel must be one of the authored Step tags. HasTag accepts an entry or one of its ancestors,
    // never a descendant, which is consistent with the exact routing on the subscriptions above.
    if (!StepTagsToTrigger.HasTag(Channel))
    {
        UE_LOG(LogSimpleQuestSubscription, Warning,
            TEXT("UQuestTriggerComponent::OnTriggerActivated : '%s' on '%s' - channel tag is not one of the "
                 "watched Step tags. Check StepTagsToTrigger."),
            *Channel.ToString(),
            *GetOwner()->GetActorNameOrLabel());
        return;
    }

    // Track active subscription by the canonical ContextualTag from Event.Context - invariant across multi-publish
    // channels (Channel varies by which publish chain the bus dispatched through; Context.NodeInfo.QuestTag is the
    // Step's canonical identity, set by AssembleEventContext to ContextualTag). This serves two ends:
    //   (1) Dedupe when StepTagsToTrigger contains both ContextualTag and alias forms for the same logical Step -
    //       multi-publish would otherwise hit both subscriptions and double-activate.
    //   (2) Route trigger publishes (SendTriggerEvent) on ContextualTag, which is what the manager's per-step
    //       FQuestTriggerFiredEvent subscription is bound to - closing the cross-asset trigger flow that
    //       otherwise stalls when a target is bound through an alias only.
    // Falls back to Channel if Context isn't populated (defensive - preserves behavior for any publish path that
    // hasn't been routed through FQuestPublish::OnAllNodeTags yet).
    const FGameplayTag CanonicalTag = Event.Payload.NodeInfo.QuestTag.IsValid()
        ? Event.Payload.NodeInfo.QuestTag
        : Channel;

	if (!WatchPlacement(CanonicalTag)) return;

    UE_LOG(LogSimpleQuestSubscription, VeryVerbose, TEXT("UQuestTriggerComponent::OnTriggerActivated : Channel: %s, Canonical: %s : Owner: %s"),
        *Channel.ToString(), *CanonicalTag.ToString(), *GetOwner()->GetClass()->GetFName().ToString());

    if (OnQuestTriggerActivated.IsBound()) OnQuestTriggerActivated.Broadcast(Event.QuestTag, Channel, Event);
}

bool UQuestTriggerComponent::WatchPlacement(FGameplayTag CanonicalTag)
{
    // Guard against duplicate activation for the same step
    if (!SignalSubsystem || ActiveStepEndHandles.Contains(CanonicalTag)) return false;

    // Subscribe to BOTH end-event types - completion and deactivation are independent signal paths and either
    // should end the target's active state. ActiveStepEndHandles tracks the completion-side handle (one slot
    // per Channel); the deactivation-side handle is tracked separately so each can be unsubscribed cleanly
    // when its corresponding event fires.
    FDelegateHandle EndedHandle = SignalSubsystem->SubscribeMessage<FQuestEndedEvent>(CanonicalTag, this, &UQuestTriggerComponent::OnTriggerStepCompleted);
    FDelegateHandle DeactivatedHandle = SignalSubsystem->SubscribeMessage<FQuestDeactivatedEvent>(CanonicalTag, this, &UQuestTriggerComponent::OnTriggerStepDeactivated);
    ActiveStepEndHandles.Add(CanonicalTag, EndedHandle);
    ActiveStepDeactivatedHandles.Add(CanonicalTag, DeactivatedHandle);

	return true;
}

void UQuestTriggerComponent::RebuildProjection(const UQuestStateSubsystem& Registry)
{
	TArray<FGameplayTag> Old;
	ActiveStepEndHandles.GetKeys(Old);
	for (const auto Tag : Old) OnTriggerStepEnded(Tag);
	SatisfiedStepChannels.Reset();
	for (const auto Watched : StepTagsToTrigger)
		for (const auto Tag : Registry.GetActiveObjectivePlacements(Watched))
		{
			WatchPlacement(Tag);
			const auto* Objective = Registry.GetObjectiveAtPlacement(Tag);
			if (Objective && Objective->IsSatisfiedFor(GetOwner())) SatisfiedStepChannels.Add(Tag);
		}
}

void UQuestTriggerComponent::OnTriggerStepCompleted(FGameplayTag Channel, const FQuestEndedEvent& Event)
{
    OnTriggerStepEnded(Channel);
}

void UQuestTriggerComponent::OnTriggerStepDeactivated(FGameplayTag Channel, const FQuestDeactivatedEvent& Event)
{
    OnTriggerStepEnded(Channel);
}

void UQuestTriggerComponent::OnTriggerStepEnded(FGameplayTag Channel)
{
    if (SignalSubsystem)
    {
        if (FDelegateHandle* Handle = ActiveStepEndHandles.Find(Channel))
        {
            SignalSubsystem->UnsubscribeMessage(Channel, *Handle);
        }
        if (FDelegateHandle* Handle = ActiveStepDeactivatedHandles.Find(Channel))
        {
            SignalSubsystem->UnsubscribeMessage(Channel, *Handle);
        }
        ActiveStepEndHandles.Remove(Channel);
        ActiveStepDeactivatedHandles.Remove(Channel);
    }
    SatisfiedStepChannels.Remove(Channel);

    UE_LOG(LogSimpleQuestSubscription, VeryVerbose, TEXT("UQuestTriggerComponent::OnTriggerStepEnded : Channel: %s : Owner: %s"),
        *Channel.ToString(),
        *GetOwner()->GetClass()->GetFName().ToString());
}

int32 UQuestTriggerComponent::RemoveTags(const TArray<FGameplayTag>& TagsToRemove)
{
    int32 Count = Super::RemoveTags(TagsToRemove);   // the base clears its own fact entries first
    for (const FGameplayTag& Tag : TagsToRemove)
    {
        if (StepTagsToTrigger.HasTagExact(Tag))
        {
            if (Count == 0) Modify();
            StepTagsToTrigger.RemoveTag(Tag);
            ++Count;
        }
    }
    if (Count > 0 && GetOwner())
    {
        GetOwner()->MarkPackageDirty();
    }
    return Count;
}

void UQuestTriggerComponent::SendTriggerEvent(const FQuestObjectiveTriggerContext& Context)
{
    if (!SignalSubsystem) return;

    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestTriggerComponent_SendTriggerEvent);

    // Default TriggeredActor to the owning actor when the caller didn't supply one. "What was triggered" is almost
    // always this trigger's owner - most external callers won't bother to set it explicitly.
    AActor* OwnerActor = GetOwner();
    UObject* TriggeredActor = Context.TriggeredActor ? Context.TriggeredActor.Get() : Cast<UObject>(OwnerActor);
    UObject* Instigator = Context.Instigator.IsValid() ? Context.Instigator.Get() : nullptr;

    // Echo context for Blocked publishes - TriggeredActor populated as a convenience; OriginatingTriggerComponent
    // is the framework-owned identity subscriber-side filters key on. The Live-path uses FQuestTriggerFiredEvent
    // which takes the raw fields directly.
    FQuestObjectiveTriggerContext EchoContext = Context;
    if (!EchoContext.TriggeredActor) EchoContext.TriggeredActor = OwnerActor;
    EchoContext.OriginatingTriggerComponent = this;

    UQuestStateSubsystem* StateSubsystem = GetWorld() && GetWorld()->GetGameInstance()
        ? GetWorld()->GetGameInstance()->GetSubsystem<UQuestStateSubsystem>()
        : nullptr;

    auto* Manager = GetWorld() && GetWorld()->GetGameInstance()
        ? GetWorld()->GetGameInstance()->GetSubsystem<UQuestManagerSubsystem>() : nullptr;
    const FQuestStateChange Updating(Manager);
    const FGameplayTagContainer Registered = GetRegisteredStepTagsToTrigger();
    UE_LOG(LogSimpleQuestSubscription, Verbose, TEXT("UQuestTriggerComponent::SendTriggerEvent : '%s' fired by '%s' against %d watched step(s); CustomData %s"),
        TriggeredActor ? *TriggeredActor->GetName() : TEXT("(none)"),
        Instigator ? *Instigator->GetName() : TEXT("(none)"),
        Registered.Num(),
        Context.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"));

    // Two passes, and the split is the point. A fire that completes a live step activates that step's successors
    // synchronously, inside the publish - and a successor this trigger also watches would then be reached by the
    // SAME fire, as a step that cannot progress yet, and refused for an action the player took before it existed.
    // So every watched step's fate is decided first, against the state as it stood when the fire happened, and only
    // then is anything published. A step that becomes active during the publish waits for the next fire.
    struct FStepDispatch
    {
        TArray<FGameplayTag> Channels;
        TArray<FQuestActivationBlocker> StructuralBlockers;
    };
    TArray<FStepDispatch> Dispatches;
    Dispatches.Reserve(Registered.Num());
    const uint64 Session = Manager ? Manager->GetSessionGeneration() : 0;
    TArray<FGameplayTag> LiveChannels;

    for (const FGameplayTag& StepTag : Registered)
    {
        // Branch per-step on state. Use the activation-blocker query as the single source of truth: AlreadyLive
        // in the result means route to objective for per-fire Response; Blocked / PrereqUnmet (without AlreadyLive)
        // means publish Blocked for adopter UI feedback; anything else (Idle, Completed, unknown) means silent -
        // a trigger fire against a step the runtime hasn't activated isn't the trigger's concern.
        TArray<FQuestActivationBlocker> Blockers;
        if (StateSubsystem) Blockers = StateSubsystem->QueryQuestActivationBlockers(StepTag);

        FStepDispatch Dispatch;
        const bool bIsLive = Blockers.ContainsByPredicate([](const FQuestActivationBlocker& Blocker)
        {
            return Blocker.Reason == EQuestActivationBlocker::AlreadyLive;
        });

        // Resolve watched-tag perspective to canonical + all aliases. The designer's authored StepTagsToTrigger may
        // hold any perspective form (canonical on standalone content; alias on LinkedQuestline content); the
        // manager's FQuestTriggerFiredEvent subscription installs on canonical (Node->GetContextualTag()), and other
        // Trigger Components watching the same step may bind on different perspectives. Multi-publish on the full
        // channel set matches the FQuestPublish::OnAllNodeTags model so any-perspective subscriber receives via the
        // bus's per-subscription dedupe.
        if (StateSubsystem)
        {
            for (const FGameplayTag& Canonical : StateSubsystem->ResolveCanonicalTags(StepTag))
            {
                Dispatch.Channels.AddUnique(Canonical);
                if (bIsLive && Manager) continue;
                for (const FGameplayTag& Alias : StateSubsystem->GetAssetScopedAliasTagsForCanonical(Canonical))
                {
                    Dispatch.Channels.AddUnique(Alias);
                }
            }
        }
        if (Dispatch.Channels.IsEmpty()) Dispatch.Channels.Add(StepTag);

        if (bIsLive)
        {
            for (auto Channel : Dispatch.Channels) LiveChannels.AddUnique(Channel);
            continue;
        }
        Dispatch.StructuralBlockers = Blockers.FilterByPredicate([](const FQuestActivationBlocker& B)
        {
            return B.Reason == EQuestActivationBlocker::Blocked || B.Reason == EQuestActivationBlocker::PrereqUnmet;
        });
        if (!Dispatch.StructuralBlockers.IsEmpty()) Dispatches.Add(MoveTemp(Dispatch));
    }

    if (!LiveChannels.IsEmpty())
    {
        const FQuestTriggerFiredEvent Event(TriggeredActor, Instigator, Context.CustomData, this, Context.CustomTag);
        if (Manager) Manager->Trigger(UQuestManagerSubsystem::FRoleCommand{}, MoveTemp(LiveChannels), FInstancedStruct::Make<FQuestTriggerFiredEvent>(Event));
        else SignalSubsystem->PublishMessageOnChannels(MoveTemp(LiveChannels), Event);
    }
    for (FStepDispatch& Dispatch : Dispatches)
    {
        if (Manager && Session != Manager->GetSessionGeneration()) return;
        const FGameplayTag IdentityTag = Dispatch.Channels[0];
        SignalSubsystem->PublishMessageOnChannels(MoveTemp(Dispatch.Channels),
            FQuestProgressRefusedEvent(IdentityTag, Dispatch.StructuralBlockers, EchoContext));
    }
}

void UQuestTriggerComponent::AddTagsToTrigger(const FGameplayTagContainer& Tags)
{
    for (const FGameplayTag& Tag : Tags)
    {
        if (!Tag.IsValid() || StepTagsToTrigger.HasTagExact(Tag)) continue;  // skip invalid + already-watched (idempotent)
        StepTagsToTrigger.AddTag(Tag);

        if (bRegistered)
        {
            // Trigger side only. A watched step is not an observed tag, so arming one at runtime leaves the Observer
            // delegates reporting exactly what ObservedTags lists. SubscribeTriggerStep registers this component as a
            // trigger source for the step, which is the claim that is actually true of it.
            SubscribeTriggerStep(Tag);
            TriggerCatchUpForStep(Tag);
        }
    }
}

void UQuestTriggerComponent::RemoveTagsFromTrigger(const FGameplayTagContainer& Tags)
{
    const TArray<FGameplayTag> RemovedTags = Tags.GetGameplayTagArray();
    for (const FGameplayTag& Tag : RemovedTags)
    {
        if (!StepTagsToTrigger.HasTagExact(Tag)) continue;
        StepTagsToTrigger.RemoveTag(Tag);

        if (bRegistered)
        {
            // Finish detaching before a listener can register a new watch for the same step.
            const bool bWasActive = ActiveStepEndHandles.Contains(Tag);
            UnsubscribeHandlesForTag(SubscriptionHandlesByTag, Tag);

            if (UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
            {
                if (UQuestStateSubsystem* StateSubsystem = GI->GetSubsystem<UQuestStateSubsystem>())
                {
                    StateSubsystem->UnregisterTriggerSource(this, Tag);
                }
            }
            OnTriggerStepEnded(Tag);
            if (bWasActive)
            {
                OnQuestTriggerDeactivated.Broadcast(Tag, Tag,
                    FQuestTriggerDeactivatedEvent(Tag, EQuestTriggerEndReason::Manual, FGameplayTag(), FQuestObjectiveTriggerContext()));
            }
        }
    }
}

void UQuestTriggerComponent::HandleQuestTriggerResponse(FGameplayTag Channel, const FQuestTriggerResponseEvent& Event)
{
    if (Event.TriggerContext.OriginatingTriggerComponent.Get() != this) return;

    UE_LOG(LogSimpleQuestSubscription, VeryVerbose, TEXT("UQuestTriggerComponent::HandleQuestTriggerResponse : '%s' resolution=%d outcome='%s' refusal='%s'"),
        *Event.QuestTag.ToString(),
        static_cast<int32>(Event.Resolution),
        *Event.OutcomeTag.ToString(),
        *Event.RefusalReason.ToString());

    OnQuestTriggerResponded.Broadcast(Event.QuestTag, Channel, Event);
}

void UQuestTriggerComponent::HandleQuestTriggerBlocked(FGameplayTag Channel, const FQuestProgressRefusedEvent& Event)
{
    if (Event.TriggerContext.OriginatingTriggerComponent.Get() != this) return;

    UE_LOG(LogSimpleQuestSubscription, VeryVerbose, TEXT("UQuestTriggerComponent::HandleQuestTriggerBlocked : '%s' %d blocker(s)"),
        *Event.QuestTag.ToString(), Event.Blockers.Num());

    OnQuestTriggerBlocked.Broadcast(Event.QuestTag, Channel, Event);
}

void UQuestTriggerComponent::HandleQuestTriggerDeactivated(FGameplayTag Channel, const FQuestTriggerDeactivatedEvent& Event)
{
    UE_LOG(LogSimpleQuestSubscription, VeryVerbose, TEXT("UQuestTriggerComponent::HandleQuestTriggerDeactivated : '%s' reason=%d outcome='%s'"),
        *Event.QuestTag.ToString(),
        static_cast<int32>(Event.EndReason),
        *Event.OutcomeTag.ToString());

    OnQuestTriggerDeactivated.Broadcast(Event.QuestTag, Channel, Event);
}

void UQuestTriggerComponent::HandleQuestTriggerSatisfied(FGameplayTag Channel, const FQuestTriggerSatisfiedEvent& Event)
{
    // Own-fire filter - only react when this component's owner is the satisfied actor.
    if (Event.SatisfiedActor.Get() != GetOwner()) return;

    SatisfiedStepChannels.Add(Channel);

    UE_LOG(LogSimpleQuestSubscription, Verbose,
        TEXT("UQuestTriggerComponent::HandleQuestTriggerSatisfied : actor='%s' satisfied on channel='%s'"),
        *GetOwner()->GetActorNameOrLabel(), *Channel.ToString());

    if (OnQuestTriggerSatisfied.IsBound()) OnQuestTriggerSatisfied.Broadcast(Event.GetQuestTag(), Channel, Event);
}

FGameplayTagContainer UQuestTriggerComponent::GetRegisteredStepTagsToTrigger() const
{
    return FQuestTagComposer::FilterToRegisteredTags(
        StepTagsToTrigger,
        FString::Printf(TEXT("UQuestTriggerComponent::GetRegisteredStepTagsToTrigger ('%s')"),
            GetOwner() ? *GetOwner()->GetActorNameOrLabel() : TEXT("unknown")));
}


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Components/QuestTriggerComponent.h"
#include "SimpleQuestLog.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/QuestTagComposer.h"

UQuestTriggerComponent::UQuestTriggerComponent()
{
    PrimaryComponentTick.bCanEverTick = false;
}

void UQuestTriggerComponent::PerformDeferredRegistration()
{
    Super::PerformDeferredRegistration();
    if (!SignalSubsystem || !HasBegunPlay()) return;   // a handler told about a fact may have destroyed the owner

    for (const FGameplayTag& StepTag : StepTagsToTrigger)
    {
        SubscribeTriggerStep(StepTag);
    }
    for (const FGameplayTag& StepTag : GetRegisteredStepTagsToTrigger())
    {
        // A handler told about an earlier Step may have removed this one, or ended this component.
        if (!SubscriptionHandlesByTag.Contains(StepTag)) continue;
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
            TEXT("Use Stale Quest Tags (Tools → Debug) to clean up."),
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

    // Guard against duplicate activation for the same step
    if (ActiveStepEndHandles.Contains(CanonicalTag)) return;

    // Subscribe to BOTH end-event types - completion and deactivation are independent signal paths and either
    // should end the target's active state. ActiveStepEndHandles tracks the completion-side handle (one slot
    // per Channel); the deactivation-side handle is tracked separately so each can be unsubscribed cleanly
    // when its corresponding event fires.
    FDelegateHandle EndedHandle = SignalSubsystem->SubscribeMessage<FQuestEndedEvent>(CanonicalTag, this, &UQuestTriggerComponent::OnTriggerStepCompleted);
    FDelegateHandle DeactivatedHandle = SignalSubsystem->SubscribeMessage<FQuestDeactivatedEvent>(CanonicalTag, this, &UQuestTriggerComponent::OnTriggerStepDeactivated);
    ActiveStepEndHandles.Add(CanonicalTag, EndedHandle);
    ActiveStepDeactivatedHandles.Add(CanonicalTag, DeactivatedHandle);

    UE_LOG(LogSimpleQuestSubscription, VeryVerbose, TEXT("UQuestTriggerComponent::OnTriggerActivated : Channel: %s, Canonical: %s : Owner: %s"),
        *Channel.ToString(), *CanonicalTag.ToString(), *GetOwner()->GetClass()->GetFName().ToString());

    if (OnQuestTriggerActivated.IsBound()) OnQuestTriggerActivated.Broadcast(Event.QuestTag, Channel, Event);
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

    const UGameInstance* GameInstance = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
    UQuestStateSubsystem* StateSubsystem = GameInstance ? GameInstance->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    const UWorldStateSubsystem* WorldState = GameInstance ? GameInstance->GetSubsystem<UWorldStateSubsystem>() : nullptr;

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
        bool bIsLive = false;
        TArray<FQuestActivationBlocker> StructuralBlockers;

        /** A quest the fire is aimed at: how many times it had started when the fire happened, and the other tags that name it. */
        struct FFiredAt
        {
            FGameplayTag Step;
            int32 Starts = 0;
            TArray<FGameplayTag> Aliases;
        };
        TArray<FFiredAt> FiredAt;
    };
    TArray<FStepDispatch> Dispatches;
    Dispatches.Reserve(Registered.Num());

    for (const FGameplayTag& StepTag : Registered)
    {
        // Branch per-step on state. A fire goes to a running step's objective, which answers it. For a step that isn't running,
        // Blocked and PrereqUnmet are published as a refusal, for adopter UI feedback. Anything else (Idle, Completed, unknown) is
        // silent - a trigger fire against a step the runtime hasn't activated isn't the trigger's concern.
        FStepDispatch Dispatch;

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
                Dispatch.bIsLive |= FQuestLifecycleQuery::IsLive(WorldState, Canonical) && !StateSubsystem->IsContainerTag(Canonical);
                Dispatch.Channels.AddUnique(Canonical);
                FStepDispatch::FFiredAt& FiredAt = Dispatch.FiredAt.AddDefaulted_GetRef();
                FiredAt.Step = Canonical;
                FiredAt.Starts = StateSubsystem->GetEntryCount(Canonical);
                FiredAt.Aliases = StateSubsystem->GetAssetScopedAliasTagsForCanonical(Canonical);
                for (const FGameplayTag& Alias : FiredAt.Aliases) Dispatch.Channels.AddUnique(Alias);
            }
        }
        if (Dispatch.Channels.IsEmpty()) Dispatch.Channels.Add(StepTag);

        // Filter to structural blockers - the user-actionable subset. Other reasons (NotPendingGiver, UnknownQuest)
        // mean the step isn't yet activated; trigger fires against those aren't surfaced.
        if (!Dispatch.bIsLive && StateSubsystem)
        {
            Dispatch.StructuralBlockers = StateSubsystem->QueryQuestActivationBlockers(StepTag).FilterByPredicate([](const FQuestActivationBlocker& B)
            {
                return B.Reason == EQuestActivationBlocker::Blocked || B.Reason == EQuestActivationBlocker::PrereqUnmet;
            });
        }
        Dispatches.Add(MoveTemp(Dispatch));
    }

    for (FStepDispatch& Dispatch : Dispatches)
    {
        if (Dispatch.bIsLive)
        {
            // *** A FIRE REACHES THE RUN IT WAS FIRED AT. *** Publishing it to one Step can end another Step's run and start a new one,
            // and that run began after the fire. Its objective waits for the next fire, as a Step that first starts during the publish
            // does. So each Step is asked again just before its turn, and one that has started since is left out, with the other tags
            // that name it.
            //
            // *** ONE PUBLISH FOR EACH STEP. *** One watched tag can name several Steps, as a tag a Linked Questline gives what it
            // places does. The bus calls a listener once for a publish however many of its channels the listener is on, and the quest
            // manager listens for every running Step, so one publish for them all would reach one Step's objective and no other. No
            // tag carries the fire twice: one that several of the Steps share goes with the first of them, and the watched tag itself
            // is the first entry here.
            TArray<FGameplayTag> Sent;
            for (const FStepDispatch::FFiredAt& FiredAt : Dispatch.FiredAt)
            {
                if (StateSubsystem->GetEntryCount(FiredAt.Step) != FiredAt.Starts)
                {
                    UE_LOG(LogSimpleQuestSubscription, Verbose,
                        TEXT("UQuestTriggerComponent::SendTriggerEvent : '%s' started a new run while this fire was being delivered, ")
                        TEXT("so the fire is not sent to it"), *FiredAt.Step.ToString());
                    continue;
                }
                TArray<FGameplayTag> Channels;
                const auto Send = [&Sent, &Channels](const FGameplayTag& Tag)
                {
                    if (Sent.Contains(Tag)) return;

                    Sent.Add(Tag);
                    Channels.Add(Tag);
                };
                Send(FiredAt.Step);
                for (const FGameplayTag& Alias : FiredAt.Aliases) Send(Alias);
                SignalSubsystem->PublishMessageOnChannels(MoveTemp(Channels), FQuestTriggerFiredEvent(TriggeredActor, Instigator, Context.CustomData, this, Context.CustomTag));
            }
            continue;
        }
        if (!Dispatch.StructuralBlockers.IsEmpty())
        {
            // Canonical identity for the event payload - first channel in the set after resolve, matches
            // FQuestPublish::OnAllNodeTags semantics where Event.QuestTag is set to the canonical ContextualTag.
            const FGameplayTag IdentityTag = Dispatch.Channels[0];
            SignalSubsystem->PublishMessageOnChannels(MoveTemp(Dispatch.Channels), FQuestProgressRefusedEvent(IdentityTag, Dispatch.StructuralBlockers, EchoContext));
        }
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
    for (const FGameplayTag& Tag : FGameplayTagContainer(Tags))   // a copy, because Tags may be this trigger's own list
    {
        if (!StepTagsToTrigger.HasTagExact(Tag)) continue;
        StepTagsToTrigger.RemoveTag(Tag);

        if (bRegistered)
        {
            // If this trigger is currently active for the step (OnTriggerActivated fired and the step-end tracking is
            // live), fire the closing half of the pair so adopters bound to OnQuestTriggerDeactivated tear down -
            // un-watching mid-activation must not strand the trigger visually "on". Manual reason = step lifecycle
            // untouched, trigger audience only; local broadcast, so other components watching the step are unaffected.
            if (ActiveStepEndHandles.Contains(Tag) && OnQuestTriggerDeactivated.IsBound())
            {
                OnQuestTriggerDeactivated.Broadcast(Tag, Tag,
                    FQuestTriggerDeactivatedEvent(Tag, EQuestTriggerEndReason::Manual, FGameplayTag(), FQuestObjectiveTriggerContext()));
            }

            // Releases the five trigger subscriptions recorded against this Step. There is no observer source or
            // lifecycle bookkeeping to clear anymore - a Trigger holds neither.
            UnsubscribeHandlesForTag(SubscriptionHandlesByTag, Tag);

            if (UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
            {
                if (UQuestStateSubsystem* StateSubsystem = GI->GetSubsystem<UQuestStateSubsystem>())
                {
                    StateSubsystem->UnregisterTriggerSource(this, Tag);
                }
            }
            OnTriggerStepEnded(Tag);  // clears the live step-end state (keyed by canonical; correct for the common case)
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


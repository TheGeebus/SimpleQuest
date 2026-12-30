// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/QuestNodeBase.h"
#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"
#include "Quests/Types/PrereqLeafSubscription.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Events/QuestEntryRecordedEvent.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Utilities/QuestLifecycleQuery.h"


UWorld* UQuestNodeBase::GetWorld() const
{
    return CachedGameInstance.IsValid() ? CachedGameInstance->GetWorld() : nullptr;
}

void UQuestNodeBase::Activate(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
    // Stash the cascade's event ID so subclasses (UPrereqGateNode) can read it during ActivateInternal for
    // per-event-ID dedupe. PendingActivationContext was populated by the manager before Activate runs.
    LastIncomingEventID = PendingActivationContext.IncomingParams.OriginatingEventID;
    
    // Prerequisite bypass - a caller asked to activate ignoring prereqs (a deliberate jump / unlock / replay press).
    // Consume the one-shot flag and, crucially, cancel any deferral this instance is still holding from an earlier
    // armed activation. Without the cancel, that lingering subscription would fire a SECOND ActivateInternal later
    // when the skipped prereq belatedly satisfies (player jumps ahead, then finishes the chapter they skipped).
    if (bBypassPrerequisitesOnce)
    {
        bBypassPrerequisitesOnce = false;
        CancelDeferredActivation(Call);
        ActivateInternal(Call, InContextualTag);
        return;
    }

    UWorldStateSubsystem* WorldState = Call.GetWorldState();
    UQuestStateSubsystem* StateSubsystem = Call.GetQuestState();
    const bool bSatisfied = PrerequisiteExpression.IsAlways() || PrerequisiteExpression.Evaluate(WorldState, StateSubsystem);

    // The manager refuses to activate a Blocked quest before it gets here. One that comes back from a save was already waiting when it was
    // Blocked, so it goes on waiting, as it does in TryActivateDeferred.
    const bool bBlocked = FQuestLifecycleQuery::IsBlocked(WorldState, GetContextualTag());
    if (bSatisfied && !bBlocked)
    {
        ActivateInternal(Call, InContextualTag);
        return;
    }
    
    // Named at Verbose so a "nothing happened on activate" symptom (with no authored prereq in view - e.g. a compiler-injected
    // chapter-chain gate) surfaces the responsible node.
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestNodeBase::Activate : '%s' deferring - %s"),
        *InContextualTag.ToString(),
        bSatisfied ? TEXT("it is Blocked") : TEXT("prerequisite unsatisfied (bBypassPrerequisites would force it Live)"));
    
    // Waiting comes first, so a subscriber that meets the prerequisite on the spot is heard.
    DeferActivation(Call, InContextualTag);
    if (!bSatisfied)
    {
        if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->HandleOnNodeActivationRefused(this, InContextualTag);
    }
}

void UQuestNodeBase::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
    if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->HandleOnNodeStarted(this, InContextualTag);
}

void UQuestNodeBase::DeactivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
    // Cancel any deferred prereq subscriptions that are still live
    CancelDeferredActivation(Call);
}

void UQuestNodeBase::ForwardActivation(const FQuestNodeCall& Call)
{
    if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->HandleOnNodeForwardActivated(this);
}

void UQuestNodeBase::WorkThenForward(const FQuestNodeCall& Call, const int32 Pieces)
{
    UQuestManagerSubsystem* Manager = Call.GetManager();
    if (!Manager)
    {
        for (int32 Index = 0; Index < Pieces; ++Index) DoWork(Call, Index);
        ForwardActivation(Call);
        return;
    }

    FQuestToDo Item(EQuestToDoKind::UtilityWork, this, ActingSince != INDEX_NONE ? ActingSince : Manager->EndingsSoFar);
    Item.Count = Pieces;
    Item.Context = PendingActivationContext;
    Manager->WorkThrough({ Item });
}

void UQuestNodeBase::ResetTransientState()
{
    // Handles reference a SignalSubsystem from the previous PIE session - now dead. Clearing the map without
    // unsubscribing is safe: the owning subsystem is gone, there's nothing left to unsubscribe from.
    PrereqSubscriptionHandles.Reset();
    DeferredContextualTag = FGameplayTag::EmptyTag;
    bWasGiverGated = false;
    bBypassPrerequisitesOnce = false;
    PendingActivationContext = FQuestObjectiveRuntimeContext{};
    LastIncomingEventID = FOriginatingEventID{};

    // The manager counts from zero in every session.
    EndedAt = 0;
    RunEndedAt = 0;
}

bool UQuestNodeBase::CancelDeferredActivation(const FQuestNodeCall& Call)
{
    DeferredContextualTag = FGameplayTag::EmptyTag;
    if (!IsAwaitingPrerequisite()) return false;

    const int32 Channels = PrereqSubscriptionHandles.Num();
    USignalSubsystem* Signals = CachedGameInstance.IsValid() ? CachedGameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
    FPrereqLeafSubscription::UnsubscribeAll(Signals, PrereqSubscriptionHandles);

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestNodeBase::CancelDeferredActivation : '%s' disarmed - released %d prerequisite channel(s)"),
        GetContextualTag().IsValid() ? *GetContextualTag().ToString() : *GetName(),
        Channels);
    return true;
}

void UQuestNodeBase::EndRun(const FQuestNodeCall& Call)
{
    CancelDeferredActivation(Call);
    bWasGiverGated = false;
    bBypassPrerequisitesOnce = false;
    LastIncomingEventID = FOriginatingEventID{};

    // A utility node can end its own run: a subscriber to REWARD GRANTED resolves the Quest, say. It still passes its activation on after
    // that, so it keeps the context until something activates it again.
    const bool bIsUtilityStillActing = ActingSince != INDEX_NONE && !IsStepNode() && !IsContainerNode();
    if (!bIsUtilityStillActing) PendingActivationContext = FQuestObjectiveRuntimeContext{};
}

void UQuestNodeBase::DeferActivation(const FQuestNodeCall& Call, FGameplayTag InContextualTag)
{
    // *** THESE SUBSCRIPTIONS ARE STILL ON THE REMEMBERED GAME'S BUS, NOT THE CALL'S. *** FPrereqLeafSubscription finds the bus through
    // GetWorld(), so every release of the handles asks the remembered game too: here, CancelDeferredActivation, and TryActivateDeferred.
    // A handle released on another game's bus is not released, and the subscription it names is left behind. The call's bus takes over
    // when the manager makes these subscriptions.
    // Cancel any prior deferred subscriptions before re-subscribing. Re-defer means "the cascade is asking us to
    // wait on prereqs again - latest takes precedence." Without this, the subscribe helper's MergeSlot overwrites
    // tracked handles in PrereqSubscriptionHandles with the new ones, orphaning the originals (still firing in the
    // SignalSubsystem, no longer tracked here, can't be cleaned up via UnsubscribeAll). The orphan would call
    // OnPrereq*Handler on future fact events, hitting TryActivateDeferred with a cleared DeferredContextualTag and
    // producing a spurious ActivateInternal(EmptyTag) → spurious Forward. Mirrors DeactivateInternal's cleanup idiom.
    USignalSubsystem* Signals = CachedGameInstance.IsValid() ? CachedGameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
    FPrereqLeafSubscription::UnsubscribeAll(Signals, PrereqSubscriptionHandles);

    DeferredContextualTag = InContextualTag;
    if (UseSymmetricPrereqSubscription())
    {
        // Symmetric path: Fact leaves get the Removed handler too, so NOT(Fact) wakes when the fact is removed.
        // Path / Resolution / Entry / Outcome leaves are append-only by registry shape - no corresponding "removed"
        // channel exists for them, so the symmetric overload degenerates to monotonic for those leaf kinds.
        FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
            PrerequisiteExpression,
            this,
            &UQuestNodeBase::OnPrereqFactAdded,
            &UQuestNodeBase::OnPrereqFactRemoved,
            &UQuestNodeBase::OnPrereqResolutionRecorded,
            &UQuestNodeBase::OnPrereqEntryRecorded,
            PrereqSubscriptionHandles);
    }
    else
    {
        FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
            PrerequisiteExpression,
            this,
            &UQuestNodeBase::OnPrereqFactAdded,
            &UQuestNodeBase::OnPrereqResolutionRecorded,
            &UQuestNodeBase::OnPrereqEntryRecorded,
            PrereqSubscriptionHandles);
    }
}

void UQuestNodeBase::OnPrereqFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event)
{
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnPrereqFactAdded: subscriber='%s' wokeOnChannel='%s' eventFactTag='%s'"),
    DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
    *Channel.ToString(),
    *Event.StateTag.ToString());

    // A WorldState fact-added event carries no quest event identity, so recover the identity of the resolution that
    // wrote this prerequisite's mirror fact from the quest state registry. The resolution and entry wake-paths take
    // this identity directly from their events; the fact wake-path is the only one that must look it up. Without it,
    // a Prerequisite Gate woken by this fact fires under a stale identity and fails to recognize the same resolution
    // arriving through its direct Enter wire, resolving its wrapper twice for a single completion.
    if (CachedGameInstance.IsValid())
    {
        if (UQuestStateSubsystem* StateSubsystem = CachedGameInstance->GetSubsystem<UQuestStateSubsystem>())
        {
            const FOriginatingEventID FactEventID = StateSubsystem->GetPathFactWriteEventID(Event.StateTag);
            if (FactEventID.IsValid())
            {
                LastIncomingEventID = FactEventID;
            }
        }
    }

    TryActivateDeferred(CallFromCachedGame());
}

void UQuestNodeBase::OnPrereqFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event)
{
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnPrereqFactRemoved: subscriber='%s' wokeOnChannel='%s' eventFactTag='%s'"),
    DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
    *Channel.ToString(),
    *Event.StateTag.ToString());
    TryActivateDeferred(CallFromCachedGame());
}

void UQuestNodeBase::OnPrereqResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event)
{
    LastIncomingEventID = Event.OriginatingEventID;
    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("OnPrereqResolutionRecorded: subscriber='%s' wokeOnChannel='%s' eventQuestTag='%s' eventGuid=%s"),
        DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
        *Channel.ToString(),
        *Event.GetQuestTag().ToString(),
        Event.OriginatingEventID.IsValid() ? *Event.OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short) : TEXT("(invalid)"));
    TryActivateDeferred(CallFromCachedGame());
}

void UQuestNodeBase::OnPrereqEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event)
{
    LastIncomingEventID = Event.OriginatingEventID;
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnPrereqEntryRecorded: subscriber='%s' wokeOnChannel='%s' eventQuestTag='%s'"),
        DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
        *Channel.ToString(),
        *Event.GetQuestTag().ToString());
    TryActivateDeferred(CallFromCachedGame());
}

void UQuestNodeBase::TryActivateDeferred(const FQuestNodeCall& Call)
{
    UWorldStateSubsystem* WorldState = Call.GetWorldState();
    UQuestStateSubsystem* StateSubsystem = Call.GetQuestState();
    if (!WorldState || !StateSubsystem) return;

    // Hold-aware from here down. A held leaf source reads as Indeterminate, which falls through the same door as
    // unsatisfied: do not activate, do not unsubscribe, keep waiting. A deferred node already knows how to wait, so a
    // hold only changes WHEN it stops waiting, never how.
    UQuestManagerSubsystem* Manager = Call.GetManager();
    const auto IsSourceHeld = [Manager](FGameplayTag Source) { return Manager && Manager->IsQuestAdvancementHeld(Source); };
    const bool bSatisfied = PrerequisiteExpression.EvaluateWithHolds(WorldState, StateSubsystem, IsSourceHeld) == EPrereqTriState::Satisfied;
    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("TryActivateDeferred: subscriber='%s' expression %s - handles=%d"),
        DeferredContextualTag.IsValid() ? *DeferredContextualTag.ToString() : TEXT("(utility)"),
        bSatisfied ? TEXT("SATISFIED, will activate") : TEXT("UNSATISFIED, staying deferred"),
        PrereqSubscriptionHandles.Num());

    if (!bSatisfied)
    {
        if (Manager) Manager->HandleOnNodeActivationRefused(this, DeferredContextualTag);
        return;
    }

    // Its activation was accepted before it was Blocked, and nothing will ask again, so it waits out the block. Clearing the block brings it
    // back here.
    if (FQuestLifecycleQuery::IsBlocked(WorldState, GetContextualTag()))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("TryActivateDeferred: '%s' is Blocked, staying deferred until the block is cleared"),
            *GetContextualTag().ToString());
        return;
    }

    // Released on the bus they were made on. See DeferActivation.
    USignalSubsystem* Signals = CachedGameInstance.IsValid() ? CachedGameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
    FPrereqLeafSubscription::UnsubscribeAll(Signals, PrereqSubscriptionHandles);

    const FGameplayTag TagToActivate = DeferredContextualTag;
    DeferredContextualTag = FGameplayTag::EmptyTag;
    ActivateInternal(Call, TagToActivate);
}

void UQuestNodeBase::ResolveContextualTag(FName TagName)
{
    ContextualTag = UGameplayTagsManager::Get().RequestGameplayTag(TagName, false);
    NodeInfo.QuestTag = ContextualTag;
    if (!ContextualTag.IsValid())
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("ResolveContextualTag: '%s' is not registered in the runtime tag manager - stale compiled node, skipping. ")
            TEXT("Recompile the owning questline to refresh; if the problem persists, use Stale Quest Tags (Tools → Debug)."),
            *TagName.ToString());
        return;
    }
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ResolveContextualTag: %s → DisplayName='%s'"), *ContextualTag.ToString(), *NodeInfo.DisplayName.ToString());
}

void UQuestNodeBase::ResolveAssetScopedAliasTags(const TArray<FName>& TagNames)
{
    AssetScopedAliasTags.Reset();
    AssetScopedAliasTags.Reserve(TagNames.Num());

    UGameplayTagsManager& Manager = UGameplayTagsManager::Get();
    for (const FName& TagName : TagNames)
    {
        const FGameplayTag Resolved = Manager.RequestGameplayTag(TagName, false);
        if (!Resolved.IsValid())
        {
            UE_LOG(LogSimpleQuestActivation, Warning,
                TEXT("ResolveAssetScopedAliasTags: '%s' is not registered in the runtime tag manager - stale compiled alias, skipping. ")
                TEXT("Recompile the owning questline to refresh; if the problem persists, use Stale Quest Tags (Tools → Debug)."),
                *TagName.ToString());
            continue;
        }
        AssetScopedAliasTags.Add(Resolved);
    }

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ResolveAssetScopedAliasTags: %d alias(es) resolved for '%s'"),
        AssetScopedAliasTags.Num(),
        *ContextualTag.ToString());
}

FQuestPrereqStatus UQuestNodeBase::GetPrerequisiteStatus(const UWorldStateSubsystem* WorldState, const UQuestStateSubsystem* QuestState) const
{
    return PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestState);
}

const TArray<FName>* UQuestNodeBase::GetNextNodesForPath(FName PathIdentity) const
{
    const FQuestPathNodeList* List = NextNodesByPath.Find(PathIdentity);
    return List ? &List->NodeTags : nullptr;
}

// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Quests/QuestNodeBase.h"
#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Utilities/QuestLifecycleQuery.h"


void UQuestNodeBase::Activate(const FQuestNodeCall& Call, FGameplayTag InContextualTag, const bool bBypassPrerequisites) const
{
    // The completion this activation came from goes on this game's record of the node, where a subclass that passes one completion on
    // once (UPrereqGateNode) reads it in ActivateInternal. The manager put what the node is activated with on the record before it
    // called this.
    UQuestManagerSubsystem* Manager = Call.GetManager();
    if (Manager)
    {
        FQuestToDoNodeState& Record = Manager->RecordOf(*this);
        Record.LastIncomingEventID = Record.Pending.IncomingParams.OriginatingEventID;
    }
    
    // Prerequisite bypass - a caller asked to activate ignoring prereqs (a deliberate jump / unlock / replay press). Cancel any
    // deferral this game is still holding for the node from an earlier activation. Without the cancel, that lingering subscription
    // would fire a SECOND ActivateInternal later when the skipped prereq belatedly satisfies (player jumps ahead, then finishes the
    // chapter they skipped).
    if (bBypassPrerequisites)
    {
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
        // An earlier activation may have left this node waiting, and nothing woke it: a Quest that waits on a fact being absent
        // does not hear the fact go away. It starts now, so it stops waiting first, as the bypass above does.
        CancelDeferredActivation(Call);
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
    if (!bSatisfied && Manager) Manager->HandleOnNodeActivationRefused(this, InContextualTag);
}

void UQuestNodeBase::ActivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
    if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->HandleOnNodeStarted(this, InContextualTag);
}

void UQuestNodeBase::DeactivateInternal(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
    // If it was still waiting on its prerequisite, it stops waiting.
    CancelDeferredActivation(Call);
}

void UQuestNodeBase::ForwardActivation(const FQuestNodeCall& Call) const
{
    if (UQuestManagerSubsystem* Manager = Call.GetManager()) Manager->HandleOnNodeForwardActivated(this);
}

void UQuestNodeBase::WorkThenForward(const FQuestNodeCall& Call, const int32 Pieces) const
{
    UQuestManagerSubsystem* Manager = Call.GetManager();
    if (!Manager)
    {
        for (int32 Index = 0; Index < Pieces; ++Index) DoWork(Call, Index);
        ForwardActivation(Call);
        return;
    }

    // What it was activated with and the moment it goes by are on this game's record of the node. Both are copied into the item.
    const FQuestToDoNodeState& Record = Manager->ReadRecord(*this);
    FQuestToDo Item(EQuestToDoKind::UtilityWork, this, Record.ActingSince != INDEX_NONE ? Record.ActingSince : Manager->StartsAndEndingsSoFar);
    Item.Count = Pieces;
    Item.Context = Record.Pending;
    Manager->WorkThrough({ Item });
}

FQuestObjectiveRuntimeContext UQuestNodeBase::GetPendingActivationContext(const FQuestNodeCall& Call) const
{
    const UQuestManagerSubsystem* Manager = Call.GetManager();
    return Manager ? Manager->ReadRecord(*this).Pending : FQuestObjectiveRuntimeContext();
}

int32 UQuestNodeBase::GetActingSince(const FQuestNodeCall& Call) const
{
    const UQuestManagerSubsystem* Manager = Call.GetManager();
    return Manager ? Manager->ReadRecord(*this).ActingSince : INDEX_NONE;
}

bool UQuestNodeBase::CancelDeferredActivation(const FQuestNodeCall& Call) const
{
    // Zero channels means the call's game wasn't waiting on this node.
    UQuestManagerSubsystem* Manager = Call.GetManager();
    const int32 Channels = Manager ? Manager->StopListeningForPrerequisite(this) : 0;
    if (Manager) Manager->RecordOf(*this).DeferredTag = FGameplayTag::EmptyTag;
    if (Channels == 0) return false;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestNodeBase::CancelDeferredActivation : '%s' disarmed - released %d prerequisite channel(s)"),
        GetContextualTag().IsValid() ? *GetContextualTag().ToString() : *GetName(),
        Channels);
    return true;
}

void UQuestNodeBase::EndRun(const FQuestNodeCall& Call) const
{
    CancelDeferredActivation(Call);

    // What this game's record keeps for one run goes with the run. An activation that was queued for a waiting Quest belongs to the
    // run that is ending: left in place, the next run's first activation would start that run's entries as well.
    if (UQuestManagerSubsystem* Manager = Call.GetManager())
    {
        FQuestToDoNodeState& Record = Manager->RecordOf(*this);
        Record.bWasGiverGated = false;
        Record.LastIncomingEventID = FOriginatingEventID{};
        Record.Arrivals.Reset();
        Record.HandledEvents.Reset();

        // A utility node can end its own run: a subscriber to REWARD GRANTED resolves the Quest, say. It still passes its activation on
        // after that, so it keeps what it was activated with until something activates it again.
        const bool bIsUtilityStillActing = Record.ActingSince != INDEX_NONE && !IsStepNode() && !IsContainerNode();
        if (!bIsUtilityStillActing) Record.Pending = FQuestObjectiveRuntimeContext{};
    }
}

void UQuestNodeBase::DeferActivation(const FQuestNodeCall& Call, FGameplayTag InContextualTag) const
{
    UQuestManagerSubsystem* Manager = Call.GetManager();
    if (!Manager) return;

    // The call's quest manager listens on its own bus on this node's behalf, and calls TryActivateDeferred whenever something the
    // prerequisite reads changes in its game. Asking again replaces whatever it was listening to for this node: a re-defer means "the
    // cascade is asking us to wait on prereqs again - latest takes precedence." The tag to start under is on that game's record of
    // the node, so another game can wait on the same node at the same time.
    //
    // A Prerequisite Gate has it hear a fact being removed too, so NOT(Fact) wakes when the fact goes away.
    Manager->RecordOf(*this).DeferredTag = InContextualTag;
    Manager->ListenForPrerequisite(this, UseSymmetricPrereqSubscription());
}

void UQuestNodeBase::TryActivateDeferred(const FQuestNodeCall& Call) const
{
    UWorldStateSubsystem* WorldState = Call.GetWorldState();
    UQuestStateSubsystem* StateSubsystem = Call.GetQuestState();
    UQuestManagerSubsystem* Manager = Call.GetManager();
    if (!WorldState || !StateSubsystem || !Manager) return;

    // The tag this node was activated by when it began to wait, from this game's record of it. A utility node waits with none.
    const FGameplayTag DeferredTag = Manager->ReadRecord(*this).DeferredTag;

    // Hold-aware from here down. A held leaf source reads as Indeterminate, which falls through the same door as
    // unsatisfied: do not activate, do not unsubscribe, keep waiting. A deferred node already knows how to wait, so a
    // hold only changes WHEN it stops waiting, never how.
    const auto IsSourceHeld = [Manager](FGameplayTag Source) { return Manager->IsQuestAdvancementHeld(Source); };
    const bool bSatisfied = PrerequisiteExpression.EvaluateWithHolds(WorldState, StateSubsystem, IsSourceHeld) == EPrereqTriState::Satisfied;
    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("TryActivateDeferred: subscriber='%s' expression %s"),
        DeferredTag.IsValid() ? *DeferredTag.ToString() : TEXT("(utility)"),
        bSatisfied ? TEXT("SATISFIED, will activate") : TEXT("UNSATISFIED, staying deferred"));

    if (!bSatisfied)
    {
        Manager->HandleOnNodeActivationRefused(this, DeferredTag);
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

    // The manager stops listening before the node starts, so nothing that starting it changes can wake it a second time.
    Manager->StopListeningForPrerequisite(this);
    Manager->RecordOf(*this).DeferredTag = FGameplayTag::EmptyTag;
    ActivateInternal(Call, DeferredTag);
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

// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Subsystems/QuestManagerSubsystem.h"
#include "Components/QuestGiverComponent.h"
#include "Components/QuestRewardRecipientComponent.h"
#include "Components/QuestTriggerComponent.h"
#include "Components/QuestObserverComponent.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "TimerManager.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "Quests/QuestPrereqRuleNode.h"
#include "Quests/ActivationGroupListenerNode.h"
#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
#include "Display/QuestDisplayData.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "BlueprintFunctionLibs/SimpleQuestBlueprintLibrary.h"
#include "Events/QuestProgressEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestEnabledEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestActivatedEvent.h"
#include "Events/QuestActivationRequestEvent.h"
#include "Events/QuestActivationFailedEvent.h"
#include "Events/QuestBlockRequestEvent.h"
#include "Events/QuestClearBlockRequestEvent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Events/QuestDisabledEvent.h"
#include "Events/QuestGiveBlockedEvent.h"
#include "Events/QuestGivenEvent.h"
#include "Events/QuestGiverRegisteredEvent.h"
#include "Events/QuestlineStartRequestEvent.h"
#include "Events/QuestResolveRequestEvent.h"
#include "Events/QuestResolutionRecordedEvent.h"
#include "Events/QuestEntryRecordedEvent.h"
#include "Events/QuestBlockedEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Events/QuestTriggerResponseEvent.h"
#include "Events/QuestTriggerSatisfiedEvent.h"
#include "Objectives/QuestObjective.h"
#include "Objectives/CountingQuestObjective.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Quests/Quest.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestRewardNode.h"
#include "Quests/QuestStep.h"
#include "Quests/PrereqGateNode.h"
#include "Quests/Types/PrereqLeafSubscription.h"
#include "Quests/Types/QuestEventPayload.h"
#include "Quests/Types/QuestObjectiveTriggerContext.h"
#include "Quests/Types/QuestOutcomeTags.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "Settings/SimpleQuestSettings.h"
#include "StructUtils/InstancedStruct.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/QuestTagComposer.h"
#include "Utilities/QuestActivationGuard.h"
#include "Utilities/QuestLifecycleQuery.h"
#include "Utilities/QuestPublish.h"
#include "UObject/StrongObjectPtr.h"
#include "Misc/ScopeExit.h"
#include "Quests/Types/QuestRewardActivationContext.h"
#include "Rewards/QuestRewardBase.h"
#include "Events/QuestRewardGrantedEvent.h"
#include "Algo/AnyOf.h"
#include "Algo/Reverse.h"

namespace
{
    FGuid MakeNodeSaveKey(const FSoftObjectPath& GraphPath, const FGuid& PlacementGuid)
    {
        if (GraphPath.IsNull() || !PlacementGuid.IsValid()) return PlacementGuid;
        const FString Key = FString::Printf(TEXT("SimpleQuest/SaveNode/%s/%s"),
            *GraphPath.ToString().ToLower(), *PlacementGuid.ToString(EGuidFormats::Digits));
        return FGuid::NewDeterministicGuid(Key);
    }

    // Adapt legacy overrides at capture only. On-disk v3 data must already have scoped keys.
    template<class StateType>
    bool ScopeCapturedKeys(TMap<FGuid, StateType>& States, const TMap<FGuid, FQuestSavedPlacement>& Work)
    {
        TMap<FGuid, FGuid> ByPlacement;
        TArray<TPair<FGuid, FGuid>> Remap;
        for (const auto& Record : States)
        {
            if (Work.Contains(Record.Key)) continue;
            if (ByPlacement.IsEmpty())
            {
                for (const auto& [Scoped, Owner] : Work)
                {
                    if (FGuid* Existing = ByPlacement.Find(Owner.Placement)) Existing->Invalidate();
                    else ByPlacement.Add(Owner.Placement, Scoped);
                }
            }
            const FGuid* Scoped = ByPlacement.Find(Record.Key);
            if (!Scoped || !Scoped->IsValid() || States.Contains(*Scoped))
            {
                UE_LOG(LogSimpleQuestActivation, Warning,
                    TEXT("No unique capture owner for legacy placement %s."), *Record.Key.ToString());
                return false;
            }
            Remap.Emplace(Record.Key, *Scoped);
        }
        for (const auto& [Placement, Scoped] : Remap)
        {
            States.Add(Scoped, States.FindAndRemoveChecked(Placement));
        }
        return true;
    }

    template<class StateType>
    FGuid FindSavedNodeKey(const TMap<FGuid, StateType>& States, FGuid PlacementGuid, FGuid ScopedKey, bool bOwnsLegacyKey)
    {
        if (ScopedKey != PlacementGuid && States.Contains(ScopedKey)) return ScopedKey;
        return bOwnsLegacyKey ? PlacementGuid : FGuid();
    }

    /**
     * Overlay a caller-supplied attribution payload onto a framework-assembled context. Returns Base with
     * Overlay's populated FQuestContextBase fields layered on top - NodeInfo (graph identity) stays from
     * Base; Instigator / CustomData / OriginTag / OriginChain from Overlay win where populated. Used at
     * request-handler boundaries to let BP callers' attribution data carry through into lifecycle event
     * payloads without losing the framework's node-perspective metadata.
     */
    FQuestEventPayload OverlayCallerContext(const FQuestEventPayload& Base, const FQuestEventPayload& Overlay)
    {
        FQuestEventPayload Result = Base;
        if (Overlay.Instigator.IsValid())   Result.Instigator = Overlay.Instigator;
        if (Overlay.CustomData.IsValid())   Result.CustomData = Overlay.CustomData;
        if (Overlay.OriginTag.IsValid())    Result.OriginTag = Overlay.OriginTag;
        if (!Overlay.OriginChain.IsEmpty()) Result.OriginChain = Overlay.OriginChain;
        return Result;
    }

    /**
     * Resolve the publish anchor for a Reason=UnknownQuest activation failure. Returns the input tag itself when
     * registered (state-vs-cache desync - tag known, no loaded instance). Otherwise walks up the input FName by
     * string parsing to find the first registered ancestor (covers stale tags whose FName is preserved across BP
     * serialization but whose registry entry has been removed). Returns invalid if no registered ancestor exists
     * in the input's name lineage.
     *
     * Without the walk-up, publishes on loose tags fire the bus trace but reach no subscribers - RequestDirect-
     * Parent returns invalid for unregistered tags, so the bus's per-publish parent walk exits before climbing
     * to any registered ancestor.
     */
    FGameplayTag ResolveActivationFailurePublishAnchor(FName InputName)
    {
        UGameplayTagsManager& TagManager = UGameplayTagsManager::Get();
        FGameplayTag Anchor = TagManager.RequestGameplayTag(InputName, false);
        if (Anchor.IsValid()) return Anchor;

        FString NameStr = InputName.ToString();
        while (true)
        {
            int32 LastDot;
            if (!NameStr.FindLastChar(TEXT('.'), LastDot)) break;
            NameStr.LeftInline(LastDot);
            FGameplayTag Candidate = TagManager.RequestGameplayTag(FName(*NameStr), false);
            if (Candidate.IsValid()) return Candidate;
        }
        return FGameplayTag();
    }

    /**
     * Publish a Reason=UnknownQuest FQuestActivationFailedEvent on the resolved publish anchor for the given
     * input FName. When the anchor is a loaded UQuestNodeBase, fans out across its alias perspectives so
     * subscribers bound to any perspective receive. When the anchor is a non-node tag (e.g. a Questline category),
     * single-publish on that tag - the bus's parent walk handles ancestor subscribers.
     *
     * Event.QuestTag is set to the input tag when registered (state-vs-cache desync) and strict-invalid when the
     * input is unregistered (stale-tag activation - the FName lives only in the caller's Warning log per the
     * one-state UnknownQuest contract).
     */
    void PublishUnknownQuestFailure(USignalSubsystem* Signals,
        const TMap<FName, TObjectPtr<UQuestNodeBase>>& LoadedNodeInstances,
        FName InputName, const FQuestEventPayload& Payload)
    {
        if (!Signals) return;

        const FGameplayTag PublishAnchor = ResolveActivationFailurePublishAnchor(InputName);
        if (!PublishAnchor.IsValid()) return;  // No registered ancestor; warning log alone surfaces the failure.

        // InputTag is strict-invalid for unregistered inputs (RequestGameplayTag returns EmptyTag), valid for the
        // state-vs-cache desync case. Either way it's the right value for Event.QuestTag's one-state contract.
        const FGameplayTag InputTag = UGameplayTagsManager::Get().RequestGameplayTag(InputName, false);

        TArray<FGameplayTag> Channels;
        Channels.Add(PublishAnchor);
        if (const TObjectPtr<UQuestNodeBase>* AnchorPtr = LoadedNodeInstances.Find(PublishAnchor.GetTagName()))
        {
            if (UQuestNodeBase* AnchorInstance = *AnchorPtr)
            {
                for (const FGameplayTag& Alias : AnchorInstance->GetAssetScopedAliasTags())
                {
                    if (Alias.IsValid()) Channels.Add(Alias);
                }
            }
        }

        Signals->PublishMessageOnChannels(MoveTemp(Channels), FQuestActivationFailedEvent(InputTag, InputName, EQuestActivationBlocker::UnknownQuest, Payload));
    }
}

FQuestStateChange::FQuestStateChange(UQuestManagerSubsystem* InManager) : Manager(InManager)
{
    if (Manager)
    {
        ++Manager->OperationDepth;
        ++Manager->StateRevision;
    }
}

FQuestStateChange::~FQuestStateChange()
{
    if (Manager) --Manager->OperationDepth;
}

void UQuestManagerSubsystem::RegisterRecipient(UQuestRewardRecipientComponent& Component, bool bListening)
{
    if (!bListening) Recipients.Remove(&Component);
    else if (Component.GetWorld() == GetWorld() && Component.IsRegistered()) Recipients.Add(&Component);
}

EQuestGrantResult UQuestManagerSubsystem::DeliverReward(FRewardAuthority, FQuestRewardContext& Grant, bool bRequired)
{
    const auto Session = GetSessionGeneration();
    const auto Current = [&] { return Session == GetSessionGeneration() && AllowsGameplayCommand(); };
    if (!Current()) return EQuestGrantResult::Superseded;
    Grant.DeliveryId = FGuid::NewGuid();
    const auto Failure = [&](EQuestGrantResult Reason)
    {
        OnRewardFailed.Broadcast(Grant, Reason);
        return Reason;
    };
    if (!Grant.RewardType.IsValid())
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Reward %s at %s produced a grant without a type."),
            *Grant.RewardGuid.ToString(), *Grant.OriginTag.ToString());
        return bRequired ? Failure(EQuestGrantResult::InvalidRewardType) : EQuestGrantResult::Skipped;
    }
    FRewardPublication Publication{Grant.DeliveryId, Session, {}};
    auto& Observers = Publication.Recipients;
    TWeakObjectPtr<UQuestRewardRecipientComponent> Handler;
    const auto Present = [&](const TWeakObjectPtr<UQuestRewardRecipientComponent>& Candidate)
    {
        return Candidate.IsValid() && Candidate->IsRegistered() && Candidate->GetWorld() == GetWorld()
            && Recipients.Contains(Candidate) && Candidate->ListensTo(Grant.RewardType);
    };
    // Match once. A Blueprint predicate may unregister a peer or replace the session.
    for (const auto& Candidate : Recipients.Array())
    {
        if (!Present(Candidate)) continue;
        const bool Matches = Candidate->DoesRewardTargetMe(Grant);
        if (!Current()) return EQuestGrantResult::Superseded;
        if (Matches && Present(Candidate)) Observers.Add(Candidate);
    }
    if (bRequired)
    {
        for (const auto& Candidate : Observers)
        {
            if (!Present(Candidate) || !Candidate->bAppliesRewards) continue;
            if (Handler.IsValid()) return Failure(EQuestGrantResult::MultipleHandlers);
            Handler = Candidate;
        }
        if (!Handler.IsValid()) return Failure(EQuestGrantResult::MissingHandler);
        const bool Accepted = Handler->ApplyQuestReward(Grant);
        if (!Current()) return EQuestGrantResult::Superseded;
        if (!Accepted) return Failure(EQuestGrantResult::Rejected);
    }
    // The effect is complete. Every observer, including the original component API,
    // now sees the same public notification. A nested grant has its own audience.
    TGuardValue<const FRewardPublication*> Scope(PublishingReward, &Publication);
    QuestSignalSubsystem->PublishMessage(Grant.RewardType, FQuestRewardGrantedEvent(Grant));
    if (!Current()) return EQuestGrantResult::Superseded;
    return bRequired ? EQuestGrantResult::Applied : EQuestGrantResult::Notified;
}

FQuestRunToken UQuestManagerSubsystem::ObservePlacement(FGameplayTag Address) const
{
    auto* Node = LoadedNodeInstances.FindRef(Address.GetTagName()).Get();
    return CaptureRun(Node ? GetRunRoot(*Node) : LiveGraphsByIdentity.FindRef(Address).Get(), Node);
}

FQuestRunToken UQuestManagerSubsystem::ReadExecution(const UQuestNodeBase* Node) const
{
    if (!Node) return CaptureRun(nullptr); // Independent input, with no node identity.
    auto* Root = GetRunRoot(*Node);
    return Root ? CaptureRun(Root) : FQuestRunToken{};
}

void UQuestManagerSubsystem::Give(FRoleCommand, UQuestGiverComponent& Giver, const FQuestObjectiveActivationParams& Context)
{
    GiveEnabledQuests(Giver, Context);
}

bool UQuestManagerSubsystem::FireGroup(FRoleCommand, const UQuestNodeBase& Setter, const FQuestActivationGroupTriggeredEvent& Event)
{
    return PublishActivationGroup(Setter, Event);
}

void UQuestManagerSubsystem::Trigger(FRoleCommand, TArray<FGameplayTag> Channels, FInstancedStruct Payload)
{
    PublishTriggerToLiveSteps(MoveTemp(Channels), MoveTemp(Payload));
}

bool UQuestManagerSubsystem::AllowsGameplayCommand(const FQuestEventPayload* Origin) const
{
    if (!AllowsReplacement() || !Restore.Failed.IsEmpty() || !Restore.Failure.IsEmpty()) return false;
    // An external request without an issuer is a fresh SimpleQuest command. A callback that
    // forwards an issued context still belongs to its original activation, even on SimpleCore.
    if (!Origin || !Origin->Cancellation.IsValid()) return true;
    const auto* Source = IssuedActions.Find(Origin->Cancellation.Id);
    return Source && IsCurrentRun(Source->Lifetime);
}

bool UQuestManagerSubsystem::AllowsReplacement() const
{
    const auto* State = QuestStateSubsystem.Get();
    // Local advancement holds are also valid on a detached manager. A bound state must own its projection.
    return !State || (State->ProjectionKey.IsValid() && !State->bApplyingSnapshot && !(State->Delivery && State->Delivery->bCleanupOnly));
}

FQuestCommandTicket UQuestManagerSubsystem::Issue(FIssuedAction Action)
{
    FQuestCommandTicket Ticket;
    if (!QuestStateSubsystem || !AllowsGameplayCommand()) return Ticket;
    for (auto It = IssuedActions.CreateIterator(); It; ++It)
        if (!IsCurrentRun(It.Value().Lifetime)) It.RemoveCurrent();
    Ticket.Id = FGuid::NewGuid();
    IssuedActions.Add(Ticket.Id, MoveTemp(Action));
    return Ticket;
}

FQuestCommandTicket UQuestManagerSubsystem::PrepareRestart(TSoftObjectPtr<UQuestlineGraph> Root)
{
    if (Root.IsNull()) return {};
    return Issue({CaptureRun(nullptr), {}, Root});
}

FQuestCommandTicket UQuestManagerSubsystem::PrepareCancellation(FGameplayTag Address)
{
    auto* Node = LoadedNodeInstances.FindRef(Address.GetTagName()).Get();
    if (!Node || !HasPlacementWork(Address)) return {};
    return Issue({CaptureRun(GetRunRoot(*Node), Node), Address, {}});
}

void UQuestManagerSubsystem::ForgetReply(FQuestCommandTicket Ticket)
{
    IssuedActions.Remove(Ticket.Id);
}

bool UQuestManagerSubsystem::SubmitReply(FQuestCommandTicket Ticket)
{
    return ConsumeReply(Ticket, nullptr);
}

bool UQuestManagerSubsystem::ConsumeReply(FQuestCommandTicket Ticket, const FQuestDeactivateRequestEvent* Request)
{
    // Only a cancellation for its original target can consume the ticket. Keep the
    // request intact so the resulting notification carries the caller's attribution.
    if (Request)
    {
        const auto* Permit = IssuedActions.Find(Ticket.Id);
        if (!Permit || !Permit->Target.IsValid() || Permit->Target != Request->GetQuestTag()) return false;
    }
    // A snapshot can temporarily refuse input without changing the run. Spend the
    // ticket after this barrier and before calling into any reentrant game code.
    if (!QuestStateSubsystem || QuestStateSubsystem->bApplyingSnapshot || QuestStateSubsystem->bCapturingSnapshot) return false;
    FIssuedAction Action;
    if (!IssuedActions.RemoveAndCopyValue(Ticket.Id, Action) || !IsCurrentRun(Action.Lifetime)) return false;
    // A signed, one-shot game request may replace a run from within cancellation.
    // The ambient cleanup callback still cannot issue a new command.
    auto Domain = QuestStateSubsystem->Delivery;
    if (!Domain) return false;
    const TGuardValue<bool> Permit(Domain->bCleanupOnly, false);
    if (!AllowsGameplayCommand()) return false;
    if (Action.Target.IsValid())
    {
        if (!HasPlacementWork(Action.Target)) return false;
        if (Request) SetQuestDeactivated(Action.Target, Request->Source, Request->Context);
        else SetQuestDeactivated(Action.Target, EDeactivationSource::External);
        return true;
    }
    if (Action.Restart.IsNull() || !QuestSignalSubsystem) return false;
    ResetQuestState();
    if (IsCurrentRun(Action.Lifetime)) return false;
    QuestSignalSubsystem->PublishMessage(Tag_Channel_QuestlineStartRequest, FQuestlineStartRequestEvent(Action.Restart, false));
    return true;
}

FGameplayTag UQuestManagerSubsystem::ResolveDeactivationTarget(const FQuestDeactivateRequestEvent& Request) const
{
    // The activation's own ticket already names an exact placement even if
    // the same public tag is also an alias for a different linked instance.
    if (Request.PublishedTag == Request.GetQuestTag() && Request.BoundPlacement.IsValid())
        return ResolveSingleCanonicalForMutation(Request.BoundPlacement, EMutationScope::ExactPlacement);
    const FGameplayTag Tag = Request.GetQuestTag();
    const auto* Origin = IssuedActions.Find(Request.Context.Cancellation.Id);
    const bool bExact = Request.bExactPlacement || (Origin && Origin->Target == Tag);
    return ResolveSingleCanonicalForMutation(Tag, bExact ? EMutationScope::ExactPlacement : EMutationScope::RegisteredTarget);
}

void UQuestManagerSubsystem::RequestDeactivation(FGameplayTag Tag, const FQuestEventPayload& Payload)
{
    if (!QuestSignalSubsystem || !AllowsGameplayCommand(&Payload)) return;
    FQuestDeactivateRequestEvent Request(Tag, EDeactivationSource::External, Payload);
    Request.BoundPlacement = ResolveDeactivationTarget(Request);
    if (!Request.BoundPlacement.IsValid()) return;
    Request.PublishedTag = Tag;
    Request.Run = ObservePlacement(Request.BoundPlacement);
    QuestSignalSubsystem->PublishMessage(Tag_Channel_QuestDeactivateRequest, Request);
}

void UQuestManagerSubsystem::RequestReplayReset(FGameplayTag Tag)
{
    RequestReset(Tag, EMutationScope::RegisteredTarget);
}

void UQuestManagerSubsystem::RequestPlacementReplayReset(FGameplayTag PlacementTag)
{
    RequestReset(PlacementTag, EMutationScope::ExactPlacement);
}

void UQuestManagerSubsystem::RequestReset(FGameplayTag Tag, EMutationScope Scope)
{
    if (!AllowsGameplayCommand()) return;
    if (const FGameplayTag Address = ResolveSingleCanonicalForMutation(Tag, Scope); Address.IsValid())
        ResetQuestRunState(Address);
}

void UQuestManagerSubsystem::StopQuestline(TSoftObjectPtr<UQuestlineGraph> Asset)
{
    if (!AllowsGameplayCommand()) return;
    PendingQuestlineStarts.Remove(Asset.ToSoftObjectPath());
    if (auto* Graph = Asset.Get()) EndQuestlineRun(Graph);
}

bool UQuestManagerSubsystem::HasOutstandingAdvancement() const
{
    return !ActiveHolds.IsEmpty() || !ParkedActivations.IsEmpty() || !ReplayingActivations.IsEmpty();
}

namespace
{
    // A placement can publish to its own address, aliases of a linked asset,
    // and the identity of an inner graph. Each distinct fact counts once.
    struct FPlacementView
    {
        FGameplayTag Address;
        TConstArrayView<FGameplayTag> Aliases;
        FGameplayTag Inner;

        TArray<FGameplayTag> Facts(EQuestStateLeaf Leaf) const
        {
            TArray<FGameplayTag> Result;
            auto Append = [&](FGameplayTag Tag)
            {
                if (!Tag.IsValid()) return;
                const auto Fact = FQuestTagComposer::ResolveStateFactTag(Tag, Leaf);
                if (Fact.IsValid()) Result.AddUnique(Fact);
            };
            Append(Address);
            for (const auto Alias : Aliases) Append(Alias);
            if (Leaf != EQuestStateLeaf::Completed) Append(Inner);
            return Result;
        }
    };

    struct FPlacementContributions
    {
        TMap<FGameplayTag, int32> Counts;
        TSet<FGameplayTag> Exact;
        TMap<FGameplayTag, FGuid> Sources;

        // A known canonical address also needs a zero when a flag was lost.
        // An alias alone does not establish ownership: a block may predate registration.
        bool AddFlag(const FPlacementView& View, const FGuid& Key, EQuestStateLeaf Leaf, bool Present)
        {
            if (!View.Address.IsValid()) return !Present;
            const auto Own = FQuestTagComposer::ResolveStateFactTag(View.Address, Leaf);
            if (!Own.IsValid()) return !Present;
            Exact.Add(Own);
            Counts.FindOrAdd(Own);
            Sources.FindOrAdd(Own, Key);
            if (Present)
                for (const auto Fact : View.Facts(Leaf))
                {
                    ++Counts.FindOrAdd(Fact);
                    Sources.FindOrAdd(Fact, Key);
                }
            return true;
        }

        bool AddFlags(const FPlacementView& View, const FGuid& Key, bool Blocked, bool Deactivated)
        {
            return AddFlag(View, Key, EQuestStateLeaf::Blocked, Blocked)
                && AddFlag(View, Key, EQuestStateLeaf::Deactivated, Deactivated);
        }

        bool AddLifecycle(const FPlacementView& View, const FGuid& Key, const FQuestSavedPlacement& Work)
        {
            if (!Work.bLive && !Work.bOffered) return true;
            const auto Leaf = Work.bLive ? EQuestStateLeaf::Live : EQuestStateLeaf::PendingGiver;
            if (!View.Address.IsValid() || !FQuestTagComposer::ResolveStateFactTag(View.Address, Leaf).IsValid()) return false;
            for (const auto Fact : View.Facts(Leaf))
            {
                ++Counts.FindOrAdd(Fact);
                Exact.Add(Fact);
                Sources.FindOrAdd(Fact, Key);
            }
            return true;
        }

        FString Check(const FSimpleQuestSaveSnapshot& Snapshot, const TMap<FGameplayTag, int32>& Facts) const
        {
            for (const auto& [Fact, Count] : Counts)
            {
                const int32 Actual = Facts.FindRef(Fact);
                if (Actual >= Count && (!Exact.Contains(Fact) || Actual == Count)) continue;
                const auto& Work = Snapshot.RequiredPlacements.FindChecked(Sources.FindChecked(Fact));
                return FString::Printf(TEXT("Inconsistent %s in %s, placement %s: expected %d, found %d"),
                    *Fact.ToString(), *Work.Root.ToString(), *Work.Placement.ToString(), Count, Actual);
            }
            return {};
        }
    };

    // A moved Blueprint can keep a valid redirector. Resolve only when the
    // serialized paths differ. An ancestor or a replacement class is not the owner.
    bool SameSavedClass(const FSoftClassPath& Saved, const FSoftClassPath& Current)
    {
        if (Saved == Current) return true;
        if (Saved.IsNull() || Current.IsNull()) return false;
        UClass* Definition = Current.TryLoadClass<UObject>();
        return Definition && Definition == Saved.TryLoadClass<UObject>();
    }

    // One definition check, used before replacing any state and again at attachment
    // (the loaded asset may have changed during travel). No subscriptions or writes.
    struct FQuestDefinitionIndex
    {
        TMap<FGuid, const UQuestNodeBase*> Nodes;
        TMap<FGuid, FName> Names;
        TMap<FName, TArray<FGameplayTag>> Aliases;

        FPlacementView View(FName Name, const UQuestNodeBase& Node) const
        {
            const auto* List = Aliases.Find(Name);
            return {FGameplayTag::RequestGameplayTag(Name, false),
                List ? TConstArrayView<FGameplayTag>(*List) : TConstArrayView<FGameplayTag>(),
                Node.GetLinkedInnerIdentityTag()};
        }

        FPlacementView View(const FGuid& Key) const
        {
            return View(Names.FindChecked(Key), *Nodes.FindChecked(Key));
        }

        FString Check(const UQuestlineGraph& Definition, const FSoftObjectPath& Path,
                      const TMap<FGuid, FQuestSavedPlacement>& Required, const TMap<FGuid, FName>& Legacy)
        {
            auto Error = [&](const FGuid& Key, const TCHAR* Reason)
            {
                return FString::Printf(TEXT("%s in %s, placement %s"), Reason, *Path.ToString(), *Key.ToString());
            };
            for (const auto& Pair : Definition.GetCompiledNodes())
            {
                if (!Pair.Value || !Pair.Value->GetQuestGuid().IsValid()) continue;
                const auto Key = MakeNodeSaveKey(Path, Pair.Value->GetQuestGuid());
                if (Nodes.Contains(Key) && (Required.Contains(Key) || Legacy.Contains(Key)))
                    return Error(Key, TEXT("Ambiguous placement"));
                Nodes.Add(Key, Pair.Value.Get());
                Names.Add(Key, Pair.Key);
                if (Legacy.Contains(Key) && !Pair.Value->IsA<UQuestStep>())
                    return Error(Key, TEXT("Incompatible legacy step"));
            }
            for (const auto& Alias : Definition.GetCompiledNodeAliases())
                Aliases.FindOrAdd(Alias.ContextualFName).Add(FGameplayTag::RequestGameplayTag(Alias.AliasFName, false));
            for (const auto& [Key, Work] : Required)
            {
                if (Work.Root != Path) continue;
                const auto* Node = Nodes.FindRef(Key);
                if (!Node || Node->GetQuestGuid() != Work.Placement)
                    return Error(Key, TEXT("Missing required placement"));
                if (!SameSavedClass(Work.NodeClass, FSoftClassPath(Node->GetClass())))
                    return Error(Key, TEXT("Incompatible node type"));
                if (const auto* Step = Cast<UQuestStep>(Node))
                {
                    const auto Type = Step->GetQuestObjective();
                    if (Work.bLive && !Work.bCompleting && Type.IsNull())
                        return Error(Key, *FString::Printf(TEXT("Cannot restore live objective '%s'"), *Work.Route.ToString()));
                    if (!SameSavedClass(Work.ObjectiveClass, FSoftClassPath(Type.ToSoftObjectPath().ToString())))
                        return Error(Key, TEXT("Incompatible objective type"));
                }
            }
            return {};
        }
    };

    // A wrapper's Live flag is a projection, not saved work. Account for all owners
    // first: a contextual address can also be an alias of a different live placement.
    struct FContainerProjection
    {
        struct FClaim
        {
            FGameplayTag Address;
            TArray<FGameplayTag> Facts;
        };

        TMap<FGameplayTag, int32> Owned;
        TArray<FClaim> Published;
        TSet<FGameplayTag> Identities;

        void Add(const FPlacementView& View, bool bActive, const TMap<FGameplayTag, int32>& Facts)
        {
            const auto Address = FQuestTagComposer::ResolveStateFactTag(View.Address, EQuestStateLeaf::Live);
            if (!Address.IsValid() || (!bActive && !Facts.Contains(Address))) return;
            auto Tags = View.Facts(EQuestStateLeaf::Live);
            if (bActive)
                for (const auto Fact : Tags) ++Owned.FindOrAdd(Fact);
            if (View.Inner.IsValid()) Identities.Add(View.Inner);
            Published.Add({Address, MoveTemp(Tags)});
        }

        void Reconcile(FQuestRestoreBindings& Bindings)
        {
            auto& Facts = Bindings.SavedFacts;
            // Each linked level adds a perspective. Resolve the most specific address
            // first, so an alias that is itself a wrapper cannot retire the same claim twice.
            Published.Sort([](const FClaim& A, const FClaim& B) { return A.Facts.Num() > B.Facts.Num(); });
            // Retire only a surplus proven at a wrapper's own address. Never infer
            // a stale placement merely from a shared graph or clear a sibling's share.
            for (const FClaim& Claim : Published)
            {
                const int32 Excess = Facts.FindRef(Claim.Address) - Owned.FindRef(Claim.Address);
                if (Excess <= 0) continue;
                for (const auto Fact : Claim.Facts)
                {
                    int32* Count = Facts.Find(Fact);
                    const int32 Reserved = Owned.FindRef(Fact);
                    if (!Count || *Count <= Reserved) continue;
                    *Count = FMath::Max(Reserved, *Count - Excess);
                    if (!*Count) Facts.Remove(Fact);
                }
            }
            // The balance belongs to a standalone run, which can be waiting before its first step.
            for (const auto Identity : Identities)
            {
                const auto Fact = FQuestTagComposer::ResolveStateFactTag(Identity, EQuestStateLeaf::Live);
                Bindings.StandaloneLive.Add(Identity, Facts.FindRef(Fact) - Owned.FindRef(Fact));
            }
        }
    };

    void IndexLiveOwners(const UQuestlineGraph& Graph, const FQuestDefinitionIndex& Index,
                         const TMap<FGuid, FQuestSavedPlacement>& Required, const TMap<FGameplayTag, int32>& Facts,
                         FContainerProjection& Projection)
    {
        if (const auto Identity = Graph.GetIdentityTag(); Identity.IsValid()) Projection.Identities.Add(Identity);
        TSet<FGameplayTag> ActiveSteps;
        for (const auto& [Key, Node] : Index.Nodes)
        {
            if (!Node->IsStepNode()) continue;
            const auto* Work = Required.Find(Key);
            if (Work && (Work->bLive || Work->bOffered)) ActiveSteps.Add(Index.View(Key).Address);
        }
        for (const auto& Pair : Graph.GetCompiledNodes())
        {
            const auto* Container = Cast<UQuest>(Pair.Value);
            if (!Container) continue;
            Projection.Add(Index.View(Pair.Key, *Container), Algo::AnyOf(Container->GetInnerStepTags(),
                [&](FGameplayTag Tag) { return ActiveSteps.Contains(Tag); }), Facts);
        }
    }

    // An interrupted hand-off may leave a root with a nested Live fact but no saved
    // step. Use the published identity to avoid loading unrelated passive listeners.
    void IncludeRootsWithLiveChildren(const FSimpleQuestSaveSnapshot& Data, const TMap<FGameplayTag, int32>& Facts,
                                     TSet<FSoftObjectPath>& Paths)
    {
        FGameplayTagContainer Parents;
        const FName Live(*FQuestTagComposer::LeafToString(EQuestStateLeaf::Live));
        for (const auto& Pair : Facts)
        {
            if (Pair.Key.GetTagLeafName() != Live || !FQuestTagComposer::IsStateTag(Pair.Key.GetTagName())) continue;
            // State.Root.Wrapper.Live contributes to State.Root. State.Root.Live does not.
            Parents.AddTag(Pair.Key.RequestDirectParent().RequestDirectParent());
        }
        if (Parents.IsEmpty()) return;
        for (const auto& Path : Data.ActiveGraphs)
        {
            if (Path.IsNull() || Paths.Contains(Path)) continue;
            FGameplayTag Identity;
            if (const auto* Graph = Cast<UQuestlineGraph>(Path.ResolveObject())) Identity = Graph->GetIdentityTag();
            else
            {
                FString Name;
                auto& Registry = FAssetRegistryModule::GetRegistry();
                const auto Asset = Registry.GetAssetByObjectPath(Registry.GetRedirectedObjectPath(Path));
                if (Asset.GetTagValue(TEXT("CompiledIdentityTag"), Name))
                    Identity = FGameplayTag::RequestGameplayTag(FName(*Name), false);
            }
            if (!Identity.IsValid()) continue;
            const auto Root = FQuestTagComposer::ResolveStateFactTag(Identity, EQuestStateLeaf::Live);
            if (Root.IsValid() && Parents.HasTag(Root.RequestDirectParent())) Paths.Add(Path);
        }
    }

    FString PrepareDefinitions(const FSimpleQuestSaveSnapshot& Data,
                               TArray<TStrongObjectPtr<UQuestlineGraph>>& Pins, FQuestRestoreBindings& Bindings)
    {
        const auto& Facts = Bindings.SavedFacts;
        FPlacementContributions Contributions;
        FContainerProjection Containers;
        TSet<FSoftObjectPath> Paths;
        for (const auto& Pair : Data.RequiredPlacements) Paths.Add(Pair.Value.Root);
        if (!Data.RequiredSteps.IsEmpty()) for (const auto& Path : Data.ActiveGraphs) Paths.Add(Path);
        if (Data.Version >= 2) IncludeRootsWithLiveChildren(Data, Facts, Paths);
        TSet<FGuid> Missing;
        for (const auto& Pair : Data.RequiredSteps) Missing.Add(Pair.Key);
        for (const auto& Path : Paths)
        {
            auto* Graph = TSoftObjectPtr<UQuestlineGraph>(Path).LoadSynchronous();
            if (!Graph) return TEXT("Missing required definition ") + Path.ToString();
            Pins.Emplace(Graph);
            const FSoftObjectPath Current(Graph);
            if (!Bindings.Bind(Current, Path)) return TEXT("Multiple saved roots resolve to ") + Current.ToString();
            FQuestDefinitionIndex Index;
            auto Error = Index.Check(*Graph, Path, Data.RequiredPlacements, Data.RequiredSteps);
            if (!Error.IsEmpty()) return Error;
            if (Data.Version >= 2) IndexLiveOwners(*Graph, Index, Data.RequiredPlacements, Facts, Containers);
            for (const auto& Node : Index.Nodes) Missing.Remove(Node.Key);
            for (const auto& [Key, Work] : Data.RequiredPlacements)
            {
                if (Work.Root != Path) continue;
                const auto View = Index.View(Key);
                if (!Contributions.AddLifecycle(View, Key, Work) ||
                    (Data.Version >= 3 && !Contributions.AddFlags(View, Key,
                        Data.BlockedPlacements.Contains(Key), Data.DeactivatedPlacements.Contains(Key))))
                    return TEXT("Missing state fact for placement ") + Work.Placement.ToString();
            }
        }
        // A selector may also keep a passive listener. Resolve its redirect without
        // loading the asset just to match a future manual restore by its new path.
        for (const auto& Path : Data.ActiveGraphs)
        {
            if (Paths.Contains(Path) || Path.IsNull()) continue;
            FSoftObjectPath Current = Path;
            Current.FixupCoreRedirects();
            if (const auto* Loaded = Current.ResolveObject()) Current = FSoftObjectPath(Loaded);
            else Current = FAssetRegistryModule::GetRegistry().GetRedirectedObjectPath(Current);
            if (!Current.IsNull() && !Bindings.Bind(Current, Path))
                return TEXT("Multiple saved roots resolve to ") + Current.ToString();
        }
        if (!Missing.IsEmpty()) return TEXT("Missing legacy placement ") + Missing.CreateConstIterator()->ToString();
        Containers.Reconcile(Bindings);
        return Contributions.Check(Data, Facts);
    }
}

FString UQuestManagerSubsystem::CheckEnvelope(const FSimpleQuestSaveSnapshot& Candidate)
{
    if (!FSimpleQuestSaveSnapshot::SupportsVersion(Candidate.Version)) return TEXT("Unsupported quest snapshot version");
    for (const auto& Pair : Candidate.ObjectiveStates)
    {
        if (!Pair.Key.IsValid()) return TEXT("Invalid objective progress key");
        if (!Pair.Value.bHasState)
            return TEXT("Missing objective state marker at placement ") + Pair.Key.ToString();
    }
    if (Candidate.Version < 3) return {};
    for (const auto* Flags : {&Candidate.BlockedPlacements, &Candidate.DeactivatedPlacements})
        for (const FGuid& Key : *Flags)
            if (!Candidate.RequiredPlacements.Contains(Key))
                return TEXT("Unowned saved flag at placement ") + Key.ToString();
    for (const auto& Pair : Candidate.RequiredPlacements)
    {
        const auto& Work = Pair.Value;
        const auto Missing = [&](const TCHAR* Kind)
        {
            return FString::Printf(TEXT("%s in %s, placement %s"), Kind, *Work.Root.ToString(), *Pair.Key.ToString());
        };
        if (!Work.Placement.IsValid() || !Candidate.ActiveGraphs.Contains(Work.Root) ||
            Pair.Key != MakeNodeSaveKey(Work.Root, Work.Placement)) return Missing(TEXT("Invalid placement identity"));
        if (Work.bLive && Work.bOffered) return Missing(TEXT("Conflicting lifecycle"));
        if (Work.bRequiresProgress && (!Work.bLive || !Candidate.ObjectiveStates.Contains(Pair.Key) ||
            !Candidate.ObjectiveStates.FindChecked(Pair.Key).bHasState)) return Missing(TEXT("Missing required objective progress"));
        if (Work.bWaiting != Candidate.DeferredActivations.Contains(Pair.Key) ||
            Work.bCompleting != Candidate.DeferredCompletions.Contains(Pair.Key)) return Missing(TEXT("Inconsistent pending work"));
    }
    // Both ingress and egress use this exact relation. Components can omit optional data,
    // but no payload can attach to an undeclared placement or to the wrong phase.
    const auto Unowned = [&Candidate](const auto& Records, auto Phase) -> TOptional<FGuid>
    {
        for (const auto& Pair : Records)
        {
            const auto* Owner = Candidate.RequiredPlacements.Find(Pair.Key);
            if (!Owner || !(Owner->*Phase)) return Pair.Key;
        }
        return {};
    };
    for (const auto& Unexpected : {
            Unowned(Candidate.ObjectiveStates, &FQuestSavedPlacement::bLive),
            Unowned(Candidate.DeferredActivations, &FQuestSavedPlacement::bWaiting),
            Unowned(Candidate.DeferredEntryQueues, &FQuestSavedPlacement::bWaiting),
            Unowned(Candidate.DeferredCompletions, &FQuestSavedPlacement::bCompleting)})
    {
        if (Unexpected.IsSet())
            return FString::Printf(TEXT("Unowned saved work at placement %s"), *Unexpected.GetValue().ToString());
    }
    return {};
}

bool UQuestManagerSubsystem::ApplySession(const FSimpleQuestSaveSnapshot& Source, bool OnTravel)
{
    if (!AllowsReplacement() || !QuestStateSubsystem || QuestStateSubsystem->bCapturingSnapshot) return false;
    // Reject malformed work before disarming the live run. Actual bindings remain a world-dependent check.
    const uint64 Preparing = GetSessionGeneration();
    FSimpleQuestSaveSnapshot Snapshot = Source;
    // v1/v2 writers only inserted rows with bHasState. SaveGame archives
    // omitted the bit, even for a real counter at zero. v3 has two writers
    // with different layouts and no discriminator, so never infer it there.
    if (Snapshot.Version == 1 || Snapshot.Version == 2)
        for (auto& Pair : Snapshot.ObjectiveStates)
            Pair.Value.bHasState = true;
    TArray<TStrongObjectPtr<UQuestlineGraph>> Definitions;
    FQuestRestoreBindings Bindings;
    FString Error = CheckEnvelope(Snapshot);
    if (Error.IsEmpty())
    {
        Bindings.SavedFacts = UQuestStateSubsystem::ResolveSavedFacts(Snapshot);
        Error = PrepareDefinitions(Snapshot, Definitions, Bindings);
    }
    if (!QuestStateSubsystem || Preparing != GetSessionGeneration() || !AllowsReplacement()) return false;
    if (!Error.IsEmpty())
    {
        // A failed previous restore has no playable state. Revoke its partial runs
        // on retry, while leaving a running, healthy session completely intact.
        if (!Restore.IsBusy() && (!Restore.Failed.IsEmpty() || !Restore.Failure.IsEmpty()))
            EndAllQuestlineRuns();
        // No slot identity reaches this API. All capture paths must fail closed, even for an intact session.
        // Alternative once every adapter owns destination protection: record the rejected logical slot
        // and all physical aliases there, then let an intact session write elsewhere. A partial restore
        // must still block the whole session until recovery.
        RejectedSnapshot = Error;
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Quest snapshot rejected: %s"), *Error);
        return false;
    }
    if (Snapshot.Version >= 2) Snapshot.WorldFacts = Bindings.SavedFacts;
    if (!QuestStateSubsystem->ReplaceRegistry(Snapshot)) return false;
    RejectedSnapshot.Reset();
    const auto Generation = GetSessionGeneration();
    if (!StageRestore(Snapshot, MoveTemp(Bindings))) return false;
    if (OnTravel) ArmRestoreOnNextLevelLoad();
    return Generation == GetSessionGeneration();
}

bool UQuestManagerSubsystem::IsRestoreComplete() const
{
    return SnapshotReadiness() == EQuestSnapshotCaptureResult::Captured;
}

EQuestSnapshotCaptureResult UQuestManagerSubsystem::SnapshotReadiness(bool bAllowHeld) const
{
    if (!QuestStateSubsystem || !QuestStateSubsystem->ProjectionKey.IsValid() || !RejectedSnapshot.IsEmpty() || !Restore.Failed.IsEmpty()) return EQuestSnapshotCaptureResult::Unavailable;
    if (QuestStateSubsystem->bApplyingSnapshot || RestoreDraft || OperationDepth || bReplayingParkedActivations
        || !DeactivationCascades.IsEmpty() || !ChainRecursionTags.IsEmpty() || Restore.IsBusy() || !PendingQuestlineStarts.IsEmpty())
        return EQuestSnapshotCaptureResult::Busy;
    if (Restore.HasUnclaimedWork() || !Restore.Failure.IsEmpty()) return EQuestSnapshotCaptureResult::Unavailable;
    if (bRestoreArmed || (!bAllowHeld && (!ActiveHolds.IsEmpty() || !ParkedActivations.IsEmpty())))
        return EQuestSnapshotCaptureResult::Busy;
    return EQuestSnapshotCaptureResult::Captured;
}

EQuestSnapshotCaptureResult UQuestManagerSubsystem::TryCaptureState(FSimpleQuestSaveSnapshot& OutSnapshot, bool bAdvanceHeld)
{
    OutSnapshot = {};
    OutSnapshot.Version = FSimpleQuestSaveSnapshot::InvalidVersion;
    return ReadForSave(bAdvanceHeld, [&OutSnapshot](FSimpleQuestSaveSnapshot&& Snapshot)
    {
        OutSnapshot = MoveTemp(Snapshot);
        return true;
    });
}

EQuestSnapshotCaptureResult UQuestManagerSubsystem::TryPrepareSave(TFunctionRef<bool(FSimpleQuestSaveSnapshot&&)> Prepare)
{
    return ReadForSave(false, Prepare);
}

// Pre-existing Blueprint bytecode and native property writers can bypass a setter.
// Observe the built-in values without running an adopter's serializer a second time.
struct UQuestManagerSubsystem::FCounterRead
{
    TWeakObjectPtr<const UCountingQuestObjective> Owner;
    int32 Current;
    int32 Max;

    explicit FCounterRead(const UCountingQuestObjective* Objective)
        : Owner(Objective), Current(Objective->GetCurrentElements()), Max(Objective->GetMaxElements()) {}

    bool Changed() const
    {
        const auto* Live = Owner.Get();
        return !Live || Current != Live->GetCurrentElements() || Max != Live->GetMaxElements();
    }
};

EQuestSnapshotCaptureResult UQuestManagerSubsystem::ReadForSave(bool bAdvanceHeld, TFunctionRef<bool(FSimpleQuestSaveSnapshot&&)> Prepare)
{
    using EResult = EQuestSnapshotCaptureResult;
    if (const auto Status = SnapshotReadiness(bAdvanceHeld); Status != EResult::Captured) return Status;
    if (QuestStateSubsystem->bCapturingSnapshot) return EResult::Busy;

    const TStrongObjectPtr<UQuestStateSubsystem> Registry(QuestStateSubsystem.Get());
    const TStrongObjectPtr<UWorldStateSubsystem> Facts(WorldState.Get());
    const TGuardValue<bool> Capturing(Registry->bCapturingSnapshot, true);
    const uint64 Session = GetSessionGeneration();
    // Replaying a held action can start or restore other graphs synchronously or asynchronously.
    if (bAdvanceHeld) DrainAdvancementHoldsForCapture();
    if (const auto Status = SnapshotReadiness(); Status != EResult::Captured) return Status;
    if (Session != GetSessionGeneration()) return EResult::Busy;

    // A synchronous objective serializer can mutate a different system and return to the
    // same session with depth zero. Fence the entire read, after any intentional advancement.
    const uint64 Revision = StateRevision;
    auto MarkDirty = [this]() { ++StateRevision; };
    const auto RegistryHandle = Registry->OnAnyRegistryChanged.AddLambda(MarkDirty);
    const auto FactHandle = Facts.IsValid() ? Facts->OnAnyFactChanged.AddLambda(MarkDirty) : FDelegateHandle();
    ON_SCOPE_EXIT
    {
        Registry->OnAnyRegistryChanged.Remove(RegistryHandle);
        if (Facts.IsValid()) Facts->OnAnyFactChanged.Remove(FactHandle);
    };

    TArray<FCounterRead> Counters;
    const auto CheckRead = [&]()
    {
        if (QuestStateSubsystem != Registry.Get() || WorldState != Facts.Get() || Session != GetSessionGeneration())
            return EResult::Unavailable;
        if (const auto Status = SnapshotReadiness(bAdvanceHeld); Status != EResult::Captured) return Status;
        if (Revision != StateRevision || Counters.ContainsByPredicate([](const FCounterRead& Read) { return Read.Changed(); }))
            return EResult::Busy;
        return EResult::Captured;
    };
    auto Candidate = Registry->ReadRegistry();
    if (!CaptureObligations(Candidate, Counters)) return EResult::Unavailable;
    {
        const TGuardValue<const FCaptureWork*> Scope(ActiveCaptureWork, &Candidate.RequiredPlacements);
        Candidate.DeferredActivations = CaptureDeferredActivations();
        if (const auto Status = CheckRead(); Status != EResult::Captured) return Status;
        if (!ScopeCapturedKeys(Candidate.DeferredActivations, Candidate.RequiredPlacements)) return EResult::Unavailable;
        CaptureDeferredQuestState(Candidate);
        Candidate.ObjectiveStates = CaptureObjectiveStates();
    }
    if (const auto Status = CheckRead(); Status != EResult::Captured) return Status;
    if (!ScopeCapturedKeys(Candidate.ObjectiveStates, Candidate.RequiredPlacements)) return EResult::Unavailable;
    if (!CheckEnvelope(Candidate).IsEmpty()) return EResult::Unavailable;

    // The callback owns its buffer, never the right to commit. Keep the revision
    // observers alive, but let a nested load report its normal rejection or replacement.
    const TGuardValue<bool> AllowReplacement(Registry->bCapturingSnapshot, false);
    if (!Prepare(MoveTemp(Candidate))) return EResult::Unavailable;
    return CheckRead();
}

void UQuestManagerSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
    Super::Initialize(Collection);

    // Force-init dependencies before any GetSubsystem<T> lookup further down. UE's subsystem collection
    // initializes registered subsystems in arbitrary order; without this, downstream GetSubsystem calls can
    // return null (or a partially-initialized instance) when our Initialize fires before theirs in the
    // collection's iteration order. With these calls, the dependencies are guaranteed fully initialized
    // before we cache their pointers or call into them.
    Collection.InitializeDependency<UWorldStateSubsystem>();
    Collection.InitializeDependency<UQuestStateSubsystem>();
    Collection.InitializeDependency<USignalSubsystem>();
    
    if (UGameInstance* GameInstance = GetGameInstance())
    {
        WorldState = GameInstance->GetSubsystem<UWorldStateSubsystem>();
        QuestStateSubsystem = GameInstance->GetSubsystem<UQuestStateSubsystem>();
        if (!QuestStateSubsystem || !QuestStateSubsystem->ProjectionKey.IsValid()) return;
        QuestSignalSubsystem = GameInstance->GetSubsystem<USignalSubsystem>();
        if (QuestStateSubsystem)
        {
            // A snapshot replaces the session, it doesn't merge into it: end every run before the facts are swapped, and let
            // standing claims re-check once they have been.
            SnapshotApplyingHandle = QuestStateSubsystem->OnSnapshotApplying.AddUObject(this, &UQuestManagerSubsystem::HandleSnapshotApplying);
            SnapshotAppliedHandle = QuestStateSubsystem->OnSnapshotApplied.AddUObject(this, &UQuestManagerSubsystem::HandleSnapshotApplied);
        }
        if (QuestSignalSubsystem)
        {
            GivenDelegateHandle = QuestSignalSubsystem->SubscribeMessage<FQuestGivenEvent>(Tag_Channel_QuestGiven, this, &UQuestManagerSubsystem::HandleGiveQuestEvent);
            GiverRegisteredDelegateHandle = QuestSignalSubsystem->SubscribeMessage<FQuestGiverRegisteredEvent>(Tag_Channel_QuestGiverRegistered, this, &UQuestManagerSubsystem::HandleGiverRegisteredEvent);
            DeactivateEventDelegateHandle = QuestSignalSubsystem->SubscribeMessage<FQuestDeactivateRequestEvent>(Tag_Channel_QuestDeactivateRequest, this, &UQuestManagerSubsystem::HandleNodeDeactivationRequest);
            ActivationRequestDelegateHandle = QuestSignalSubsystem->SubscribeMessage<FQuestActivationRequestEvent>(Tag_Channel_QuestActivationRequest, this, &UQuestManagerSubsystem::HandleActivationRequest);
            BlockRequestDelegateHandle = QuestSignalSubsystem->SubscribeMessage<FQuestBlockRequestEvent>(Tag_Channel_QuestBlockRequest, this, &UQuestManagerSubsystem::HandleBlockRequest);
            ClearBlockRequestDelegateHandle = QuestSignalSubsystem->SubscribeMessage<FQuestClearBlockRequestEvent>(Tag_Channel_QuestClearBlockRequest, this, &UQuestManagerSubsystem::HandleClearBlockRequest);
            ResolveRequestDelegateHandle = QuestSignalSubsystem->SubscribeMessage<FQuestResolveRequestEvent>(Tag_Channel_QuestResolveRequest, this, &UQuestManagerSubsystem::HandleResolveRequest);
            QuestlineStartRequestDelegateHandle = QuestSignalSubsystem->SubscribeMessage<FQuestlineStartRequestEvent>(Tag_Channel_QuestlineStartRequest, this, &UQuestManagerSubsystem::HandleQuestlineStartRequest);
            
            // IdentityNamespace carries a trailing dot for concatenation ("SimpleQuest.Questline."), which is not a
            // valid tag. Trim it to get the root every node tag descends from.
            const FString RefusalRoot = FQuestTagComposer::IdentityNamespace.LeftChop(1);
            ProgressRefusedRecordHandle = QuestSignalSubsystem->SubscribeMessage<FQuestProgressRefusedEvent>(FGameplayTag::RequestGameplayTag(FName(*RefusalRoot), false), this, &UQuestManagerSubsystem::HandleProgressRefusedForRecord);
            GiveBlockedRecordHandle = QuestSignalSubsystem->SubscribeMessage<FQuestGiveBlockedEvent>(FGameplayTag::RequestGameplayTag(FName(*RefusalRoot), false), this, &UQuestManagerSubsystem::HandleGiveBlockedForRecord);
        }
    }

    RegisterGiversFromAssetRegistry();
    
    // Display index from the compiled ini - file read + small asset loads, no AR wait, so display names/DisplayData
    // resolve for cold BeginPlay queries (nameplates, sidebars) before anything activates.
    LoadCompiledDisplayIni();
    
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("UQuestManagerSubsystem::Initialize : Initializing: %s"), *GetFullName());

    // Build the GroupTag → listener-graphs inverted index from AR metadata. Async-loading itself is deferred to
    // reachability walks during RegisterQuestlineGraph - no graph gets loaded at this point unless something else
    // (e.g. BP_QuestPlayerExample::BeginPlay → StartQuestline) explicitly activates it, which then cascades through
    // WarmReachableGraphs as its outward setters identify further reachable listener graphs.
    IAssetRegistry& AR = FAssetRegistryModule::GetRegistry();
    if (AR.IsLoadingAssets())
    {
        AR.OnFilesLoaded().AddUObject(this, &UQuestManagerSubsystem::OnAssetRegistryReady);
    }
    else
    {
        OnAssetRegistryReady();
    }
}

bool UQuestManagerSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
    if (!Super::ShouldCreateSubsystem(Outer)) return false;

    // Only the class designated in project settings gets instantiated. Every other concrete UQuestManagerSubsystem
    // subclass discovered by UE is skipped here. InitializeDependency in the initializer force-loads the designated
    // class; this gate suppresses the rest.
    const USimpleQuestSettings* Settings = GetDefault<USimpleQuestSettings>();
    UClass* DesignatedClass = Settings ? Settings->QuestManagerClass.LoadSynchronous() : nullptr;

    // No designated class in settings - fall back to the base class only, so the system still functions out of the box.
    if (!DesignatedClass) return GetClass() == UQuestManagerSubsystem::StaticClass();

    return GetClass() == DesignatedClass;
}

void UQuestManagerSubsystem::Deinitialize()
{
    ReleaseRegistrations();
    if (QuestSignalSubsystem)
    {
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestGiven, GivenDelegateHandle);
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestGiverRegistered, GiverRegisteredDelegateHandle);
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestDeactivateRequest, DeactivateEventDelegateHandle);
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestTrigger, ClassBridgeHandle);
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestActivationRequest, ActivationRequestDelegateHandle);
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestBlockRequest, BlockRequestDelegateHandle);
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestClearBlockRequest, ClearBlockRequestDelegateHandle);
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestResolveRequest, ResolveRequestDelegateHandle);
        QuestSignalSubsystem->UnsubscribeMessage(Tag_Channel_QuestlineStartRequest, QuestlineStartRequestDelegateHandle);

        for (auto& Pair : DeferredCompletionPrereqHandles)
        {
            FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, Pair.Value);
        }
        DeferredCompletionPrereqHandles.Reset();

        for (auto& Pair : EnablementWatchHandles)
        {
            FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, Pair.Value);
        }
        EnablementWatchHandles.Reset();
        EnablementWatches.Reset();
    }
    if (QuestStateSubsystem)
    {
        QuestStateSubsystem->OnSnapshotApplying.Remove(SnapshotApplyingHandle);
        QuestStateSubsystem->OnSnapshotApplied.Remove(SnapshotAppliedHandle);
    }
    DisarmRestoreOnNextLevelLoad();
    QuestStateSubsystem = nullptr;
    Super::Deinitialize();
}

bool UQuestManagerSubsystem::IsCurrentTriggerRecipient(FGameplayTag Tag) const
{
    // Legacy SimpleCore triggers carry no run token. The binding belongs to one activation.
    const auto* Handle = LiveStepTriggerHandles.Find(Tag);
    return Handle && QuestSignalSubsystem && QuestSignalSubsystem->IsCurrentRecipient(Tag, *Handle);
}

void UQuestManagerSubsystem::CheckQuestObjectives(FGameplayTag Channel, const FInstancedStruct& RawEvent)
{
    const FQuestTriggerFiredEvent* Event = RawEvent.GetPtr<FQuestTriggerFiredEvent>();
    if (!Event) return;
    const FQuestStateChange Updating(this);
    // The bus delivers a multi-channel publication once per subscriber. The manager is one
    // subscriber for all placements, so the captured recipients, not the first channel, own delivery.
    if (Event->AcceptedTargets)
    {
        VisitCurrentTargets(*Event->AcceptedTargets, [this, Event](FGameplayTag Tag, const FQuestRunToken&)
        {
            CheckQuestObjective(Tag, *Event);
        });
        return;
    }
    // The unguarded path is safe only if every sender captures AcceptedTargets before publishing.
    // CheckQuestObjective(Channel, *Event);
    if (IsCurrentTriggerRecipient(Channel)) CheckQuestObjective(Channel, *Event);
}

void UQuestManagerSubsystem::CheckQuestObjective(FGameplayTag Channel, const FQuestTriggerFiredEvent& Event)
{
    TObjectPtr<UQuestNodeBase>* NodePtr = LoadedNodeInstances.Find(Channel.GetTagName());
    if (!NodePtr) return;

    UQuestStep* Step = Cast<UQuestStep>(*NodePtr);
    if (!Step || !Step->GetLiveObjective() || Step->GetLiveObjective()->HasCompleted()) return;

    // Build the trigger context - reused by both refusal-feedback publishes below and the completion dispatch.
    FQuestObjectiveTriggerContext Context;
    Context.TriggeredActor = Cast<AActor>(Event.TriggeredActor);
    Context.Instigator = Cast<AActor>(Event.Instigator);
    Context.CustomData = Event.CustomData;
    Context.CustomTag = Event.CustomTag;
    Context.OriginatingTriggerComponent = Event.OriginatingTriggerComponent;

    TriggerObjective(*Step->GetLiveObjective(), Context);
}

void UQuestManagerSubsystem::TriggerObjective(UQuestObjective& Objective, const FQuestObjectiveTriggerContext& Context)
{
    if (!AllowsGameplayCommand() || Objective.IsReleased() || Objective.HasCompleted()) return;
    auto* Step = Objective.GetTypedOuter<UQuestStep>();
    if (!Step || !RegisteredNodeOwners.Contains(Step) || Step->GetLiveObjective() != &Objective) return;
    const FQuestStateChange Updating(this);
    const auto Lifetime = CaptureRun(GetRunRoot(*Step), Step);
    // Manual Block gate - a Blocked step refuses trigger-driven progress. Block leaves the trigger active so the player
    // can poke it for feedback (Block doesn't disable targets - that's Deactivate's job), but it can't advance until
    // ClearBlocked. Distinct from the prerequisite gate below: this is the SetBlocked / SetQuestBlocked fact, not a
    // prereq expression. Publishes ProgressRefused with Reason=Blocked so consumers can tell the two refusals apart.
    if (HasPlacementFact(Step->GetContextualTag(), EQuestStateLeaf::Blocked))
    {
        FQuestActivationBlocker Blocker;
        Blocker.Reason = EQuestActivationBlocker::Blocked;
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("CheckQuestObjectives: '%s' refused a trigger - the step is Blocked. ClearBlocked lets it advance."),
            *Step->GetContextualTag().ToString());
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestProgressRefusedEvent(Step->GetContextualTag(), { Blocker }, Context));
        return;
    }

    if (Step->GetPrerequisiteGateMode() == EPrerequisiteGateMode::GatesProgression
        && !Step->IsGiverGated()
        && !Step->PrerequisiteExpression.IsAlways())
    {
        // Leaf status is still built for the refusal payload - subscribers report WHICH leaves are unsatisfied. The
        // gate decision comes from the hold-aware evaluation instead, so a held source keeps the step gated even
        // though every leaf now reads as satisfied.
        const FQuestPrereqStatus PrereqStatus = Step->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem);
        const auto IsSourceHeld = [this](FGameplayTag Source) { return IsQuestAdvancementHeld(Source); };
        const EPrereqTriState GateState = Step->PrerequisiteExpression.EvaluateWithHolds(WorldState, QuestStateSubsystem, IsSourceHeld);
        if (GateState != EPrereqTriState::Satisfied)
        {
            // Trigger-side per-fire feedback for the GatesProgression case. Multichannel publish via
            // FQuestPublish::OnAllNodeTags so subscribers on any perspective receive the refusal.
            //
            // THE REASON DISTINGUISHES TWO SITUATIONS THAT USED TO LOOK IDENTICAL and want opposite responses from a
            // player: Unsatisfied means "go do the thing this depends on", Indeterminate means "everything is done,
            // wait a moment." Reporting the second as PrereqUnmet also shipped an EMPTY UnsatisfiedLeafTags, because
            // every leaf really is satisfied - so a UI listing what remains would have shown nothing at all.
            FQuestActivationBlocker Blocker;
            Blocker.Reason = (GateState == EPrereqTriState::Indeterminate)
                ? EQuestActivationBlocker::HeldForAdvancement
                : EQuestActivationBlocker::PrereqUnmet;

            for (const FQuestPrereqLeafStatus& Leaf : PrereqStatus.Leaves)
            {
                if (!Leaf.bSatisfied) Blocker.UnsatisfiedLeafTags.Add(Leaf.LeafTag);
            }

            if (UE_LOG_ACTIVE(LogSimpleQuestActivation, Verbose))
            {
                const FString Unsatisfied = Blocker.UnsatisfiedLeafTags.IsEmpty()
                    ? FString(TEXT("none - every leaf reads satisfied, so this is a hold rather than a missing condition"))
                    : FString::JoinBy(Blocker.UnsatisfiedLeafTags, TEXT(", "), [](const FGameplayTag& Tag) { return Tag.ToString(); });
                UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("CheckQuestObjectives: '%s' refused a trigger - prerequisite gate %s. Unsatisfied leaves: [%s]"),
                    *Step->GetContextualTag().ToString(),
                    GateState == EPrereqTriState::Indeterminate ? TEXT("is held for advancement") : TEXT("is unmet"), *Unsatisfied);
            }
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestProgressRefusedEvent(Step->GetContextualTag(), { Blocker }, Context));
            return;
        }
    }

    if (IsCurrentRun(Lifetime) && Step->GetLiveObjective() == &Objective)
        Objective.Deliver(UQuestObjective::FDeliveryKey{}, Context);
}

namespace
{
    // Check the union of independently compiled roots before installing any of the new listeners.
    // Kahn's algorithm also rejects a self-loop, without relying on the C++ recursion limit.
    template<class TNodes, class TExisting>
    bool AcyclicDerivedFacts(const TNodes& Incoming, const TExisting& Existing)
    {
        TMap<FGameplayTag, TArray<FGameplayTag>> Dependencies;
        const auto Include = [&Dependencies](const auto& Nodes)
        {
            for (const auto& Pair : Nodes)
                if (const auto* Rule = Cast<UQuestPrereqRuleNode>(Pair.Value.Get()))
                    Rule->CollectFactInputs(Dependencies.FindOrAdd(Rule->GetDerivedFact()));
        };
        Include(Incoming);
        if (!Dependencies.Num()) return true;
        Include(Existing);

        TMap<FGameplayTag, TArray<FGameplayTag>> Users;
        TMap<FGameplayTag, int32> Remaining;
        TArray<FGameplayTag> Ready;
        for (const auto& Pair : Dependencies)
        {
            auto& Count = Remaining.Add(Pair.Key, 0);
            for (auto Input : Pair.Value)
                if (Dependencies.Contains(Input))
                {
                    Users.FindOrAdd(Input).Add(Pair.Key);
                    ++Count;
                }
            if (!Count) Ready.Add(Pair.Key);
        }
        while (!Ready.IsEmpty())
        {
            const auto Fact = Ready.Pop(EAllowShrinking::No);
            Remaining.Remove(Fact);
            if (const auto* Next = Users.Find(Fact))
                for (const auto User : *Next)
                    if (--Remaining.FindChecked(User) == 0) Ready.Add(User);
        }
        return Remaining.IsEmpty();
    }
}

void UQuestManagerSubsystem::RegisterQuestlineGraph(UQuestlineGraph* Graph)
{
    if (!Graph || RegisteredQuestlines.Contains(Graph)) return;

    const FGameplayTag Identity = Graph->GetIdentityTag();
    if (!Identity.IsValid() && Graph->GetCompiledNodes().IsEmpty()) return;
    if (!AcyclicDerivedFacts(Graph->GetCompiledNodes(), LoadedNodeInstances))
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Derived fact cycle in %s. Registration rejected."), *Graph->GetPathName());
        return;
    }

    // Preflight the entire definition before publishing the first identity.
    if (Identity.IsValid() && LiveGraphsByIdentity.FindRef(Identity).IsValid())
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Conflicting questline identity '%s'."), *Identity.ToString());
        return;
    }
    TSet<FName> SharedRules;
    TSet<FGuid> Placements;
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        // A legacy node with no authored ID has only a runtime route. Combining its
        // missing ID with a parent GUID does not create a persistent identity.
        const FGuid Placement = Pair.Value && Pair.Value->GetAuthoredNodeGuid().IsValid()
            ? Pair.Value->GetQuestGuid() : FGuid{};
        // A rule publishes one fact for the session. A step belongs to its individual placement.
        const auto* Existing = LoadedNodeInstances.Find(Pair.Key);
        if (Existing)
        {
            const auto* Installed = Cast<UQuestPrereqRuleNode>(Existing->Get());
            const auto* Incoming = Cast<UQuestPrereqRuleNode>(Pair.Value.Get());
            if (Installed && Incoming && Installed->SharesDefinitionWith(*Incoming))
            {
                SharedRules.Add(Pair.Key);
                continue;
            }
        }
        if (Existing || (Placement.IsValid() && Placements.Contains(Placement)))
        {
            UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Conflicting placement '%s' in '%s'."), *Pair.Key.ToString(), *Graph->GetPathName());
            return;
        }
        if (Placement.IsValid()) Placements.Add(Placement);
    }

    // A running game instance keeps the version it registered, even after the editor replaces the compiled asset.
    // RegisterQuestTag broadcasts synchronously. A listener can replace the entire registry
    // while metadata is being published. Never resume registration into a different session.
    const uint64 Session = GetSessionGeneration();
    RegisteredDefinitions.Add(Graph);
    FQuestlineRegistration& Registration = RegisteredQuestlines.Add(Graph);
    Registration.Identity = Identity;
    Registration.bReplay = Graph->IsCompiledResettableReplay();
    Registration.EntryTags = Graph->GetEntryNodeTags();
    Registration.EntryDeactivateTags = Graph->GetEntryDeactivateNodeTags();
    Registration.EntryDeactivatedActivateTags = Graph->GetEntryDeactivatedActivateTags();
    Registration.EntryDeactivatedDeactivateTags = Graph->GetEntryDeactivatedDeactivateTags();

    // Register this graph under its identity tag so questline-level reward delivery (PublishGraphResolutions) can resolve
    // a resolution's GraphTag back to the asset and read its QuestlineRewards. Read the identity the compiler stamped
    // rather than recomposing it: the old composition used the RAW QuestlineID, so a questline relying on the documented
    // empty-ID asset-name fallback composed "SimpleQuest.Questline." and never registered here at all.
    if (Identity.IsValid())
    {
        LiveGraphsByIdentity.Add(Identity, Graph);
    }

    const FName RootIdentity = Identity.IsValid() ? Identity.GetTagName() : FName(*Graph->GetPathName());
    const FSoftObjectPath RootPath(Graph);
    auto& Rewards = RegisteredQuestlineRewards.Add(RootIdentity).ByIdentity;
    Rewards = Graph->GetCompiledQuestlineRewards();
    // Duplicate the runtime forest only. Nodes own their instanced children, whereas
    // outcome rewards are siblings under the definition. Rewire references between roots.
    // The archive needs a raw remap. Registration owns the entire batch until
    // publication finishes or aborts: even the first tag listener can collect garbage.
    TMap<UObject*, UObject*> Instances;
    TArray<TStrongObjectPtr<UObject>, TInlineAllocator<8>> Batch;
    Batch.Reserve(Graph->GetCompiledNodes().Num());
    auto Materialize = [this, &Instances, &Batch](auto* Template)
    {
        using T = std::remove_pointer_t<decltype(Template)>;
        if (!Template) return static_cast<T*>(nullptr);
        if (UObject** Found = Instances.Find(Template)) return CastChecked<T>(*Found);
        auto* Copy = DuplicateObject<T>(Template, this, MakeUniqueObjectName(this, Template->GetClass()));
        Batch.Emplace(Copy);
        Copy->SetFlags(RF_Transient);
        Instances.Add(Template, Copy);
        return Copy;
    };
    for (auto& Group : Rewards)
        for (auto& Outcome : Group.Value.RewardsByOutcome)
            for (auto& Reward : Outcome.Value.Rewards) Reward = Materialize(Reward.Get());
    for (const auto& Pair : Graph->GetCompiledNodes())
        if (!SharedRules.Contains(Pair.Key)) Materialize(Pair.Value.Get());
    for (const auto& Pair : Instances)
        FArchiveReplaceObjectRef<UObject>(Pair.Value, Instances, EArchiveReplaceObjectFlags::IgnoreOuterRef);

    // Build a contextual-FName to alias-FNames lookup from the graph's persisted alias pairs, so each instance can
    // resolve its own AssetScopedAliasTags at registration (the class-channel perspectives it publishes on). This
    // makes explicit the alias resolution the old AuthoredNodeGuid merge performed as a side effect - each placement
    // now resolves its aliases independently, with no dependence on a duplicate registration to merge against.
    TMap<FName, TArray<FName>> AliasFNamesByContextual;
    for (const FQuestCompiledNodeAlias& Alias : Graph->GetCompiledNodeAliases())
    {
        AliasFNamesByContextual.FindOrAdd(Alias.ContextualFName).Add(Alias.AliasFName);
    }

    int32 NewlyRegistered = 0;
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        if (UQuestNodeBase* Instance = Cast<UQuestNodeBase>(Instances.FindRef(Pair.Value.Get())))
        {
            // Per-placement registration: every compiled placement is its own runtime instance, keyed in
            // LoadedNodeInstances by its ContextualTag alone. The same authored sub-questline placed N times (or
            // compiled standalone and inlined elsewhere) yields N independent instances with independent progress -
            // they do not merge. Cross-asset observers reach all placements of a class through the shared
            // AssetScopedAliasTag at publish time (see GetAssetScopedAliasTags and the multi-channel publish), not
            // through merged LoadedNodeInstances keys. Util_ keys remain per-context by design.
            const bool bIsUtilityKey = Pair.Key.ToString().StartsWith(TEXT("Util_"));

            // The template is never registered, reset, or bound to the running world.
            Instance->ResetTransientState();

            if (!bIsUtilityKey)
            {
                Instance->ResolveContextualTag(Pair.Key);
                if (const TArray<FName>* Aliases = AliasFNamesByContextual.Find(Pair.Key))
                {
                    Instance->ResolveAssetScopedAliasTags(*Aliases);
                }
            }
            RegisterLoadedNodeInstance(Pair.Key, Instance);
            RegisteredQuestlines.FindChecked(Graph).NodeKeys.Add(Pair.Key);
            RegisteredNodeOwners.Add(Instance, {RootIdentity, RootPath, Graph});
            AdoptPlacementBlock(*Instance);
            if (Session != GetSessionGeneration()) return;
            Instance->RegisterWithGameInstance(GetGameInstance());
            // Subscriptions are installed after indexing the whole placement.
            Instance->OwnerOnNodeCompleted.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeCompleted);
            if (!Instance->OnNodeCompleted.IsBound()) Instance->OnNodeCompleted = Instance->OwnerOnNodeCompleted;
            Instance->OwnerOnNodeStarted.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeStarted);
            if (!Instance->OnNodeStarted.IsBound()) Instance->OnNodeStarted = Instance->OwnerOnNodeStarted;
            Instance->OwnerOnNodeActivationRefused.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeActivationRefused);
            if (!Instance->OnNodeActivationRefused.IsBound()) Instance->OnNodeActivationRefused = Instance->OwnerOnNodeActivationRefused;
            Instance->OwnerOnNodeForwardActivated.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeForwardActivated);
            if (!Instance->OnNodeForwardActivated.IsBound()) Instance->OnNodeForwardActivated = Instance->OwnerOnNodeForwardActivated;
            const FGameplayTag ResolvedTag = Instance->GetContextualTag();
            if (UQuestStep* Step = Cast<UQuestStep>(Instance))
            {
                Step->OwnerOnNodeProgress.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeProgress);
                if (!Step->OnNodeProgress.IsBound()) Step->OnNodeProgress = Step->OwnerOnNodeProgress;
                Step->OwnerOnNodeRefused.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeRefused);
                if (!Step->OnNodeRefused.IsBound()) Step->OnNodeRefused = Step->OwnerOnNodeRefused;
                Step->OwnerOnNodeTriggerDeactivation.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeTriggerDeactivation);
                if (!Step->OnNodeTriggerDeactivation.IsBound()) Step->OnNodeTriggerDeactivation = Step->OwnerOnNodeTriggerDeactivation;
                Step->OwnerOnNodeTriggerSatisfied.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeTriggerSatisfied);
                if (!Step->OnNodeTriggerSatisfied.IsBound()) Step->OnNodeTriggerSatisfied = Step->OwnerOnNodeTriggerSatisfied;
                
                // Pre-warm target classes so HandleOnNodeStarted's hot-path .Get() skips the LoadSynchronous
                // stall when the step activates. The engine's loaded-asset cache keeps async-loaded UClasses
                // resident - the completion callback is a no-op because the load itself is the side effect we
                // care about. Cold fallback at HandleOnNodeStarted handles the edge case where activation
                // outraces the pre-warm (rare with normal graph activation cadence).
                for (const TSoftClassPtr<AActor>& SoftClass : Step->GetTargetClasses())
                {
                    if (!SoftClass.IsNull() && SoftClass.Get() == nullptr)
                    {
                        AsyncLoadAndActivateClass<AActor>(this, SoftClass, [](UClass* Loaded) {});
                    }
                }
            }

            // Push structural info to the state subsystem. Single lookup serves both the KnownQuests registration
            // (every valid quest tag - answers GetQuestTagsUnderPrefix for hierarchical catch-up subscribers and
            // IsKnownQuestTag for runtime-instance presence) and the container classification (drives the blocker
            // query's AlreadyLive split). Mirrors the existing record-pushes pattern (RecordResolution / RecordEntry /
            // UpdateQuestPrereqStatus) - manager pushes structural info; state subsystem owns the public read surface.
            if (ResolvedTag.IsValid())
            {
                // Centralized: KnownQuests + alias mapping + container classification + display data, for canonical
                // and every AssetScopedAliasTag the instance carries. The helper handles all perspective bookkeeping
                // so this site doesn't have to mirror it.
                RegisterAllNodePerspectives(Instance);
                if (Session != GetSessionGeneration()) return;
            }
            ++NewlyRegistered;
        }
    }

    // Asset-level display data - RegisterAllNodePerspectives writes per-NODE display data, but the
    // questline ASSET (UQuestlineGraph) carries its own DisplayName / Description / DisplayData fields that need
    // their own write to QSS under the questline's own tag. Without this, adopters querying GetDisplayName /
    // GetDisplayDescription / GetDisplayData on the questline tag get an empty record (or a stale leftover from
    // some unrelated registry write); the asset's authored fields are silently dropped.
    if (UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr)
    {
        const FGameplayTag QuestlineTag = Graph->GetIdentityTag();
        if (QuestlineTag.IsValid())
        {
            StateSubsystem->RegisterQuestTag(QuestlineTag, true);
            if (Session != GetSessionGeneration()) return;
            StateSubsystem->RegisterDisplayData(QuestlineTag, Graph->GetAuthoredDisplayName(), Graph->GetDescription(), Graph->GetDisplayData());
            // No ordering keys: a questline started on its own is nobody's node, so it has no place in anybody's
            // authored walk, and it carries no bias either - two assets that never refer to each other have no
            // authored relationship to express. Roots order by when they started, which FQuestOrdering reads from the
            // entry registry. The unregistered-tag answers (bias 0, position INDEX_NONE) are already correct here.
        }
        else
        {
            UE_LOG(LogSimpleQuestActivation, Warning,
                TEXT("RegisterQuestlineGraph: '%s' - no compiled identity tag for questline ID '%s'; recompile the asset if that is "
                     "unexpected. Asset-level display data not stored; adopters querying display data on this tag receive empty."),
                     *Graph->GetName(), *Graph->GetEffectiveID());
        }
    }
    
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("RegisterQuestlineGraph: '%s' - registered %d new node instance(s); skipped %d already registered (FName)"),
        *Graph->GetName(),
        NewlyRegistered,
        SharedRules.Num());

    // Reachability walk: identify listener-graphs reachable from this graph's outward setters and async-load them.
    // Cascade-naturally: each newly-loaded graph's RegisterQuestlineGraph triggers its own WarmReachableGraphs, fan-
    // ning out until the closure is reached. KnownLoadedGraphPaths gates cycles + parallel-fan-in.
    if (Session != GetSessionGeneration()) return;
    const auto NodeKeys = RegisteredQuestlines.FindChecked(Graph).NodeKeys;
    for (FName Key : NodeKeys)
    {
        if (Session != GetSessionGeneration()) return;
        if (auto* Node = LoadedNodeInstances.FindRef(Key).Get()) Node->OnRegisteredWithManager();
    }
    if (Session == GetSessionGeneration()) WarmReachableGraphs(Graph);
}

FGameplayTag UQuestManagerSubsystem::ResolveToCanonicalTag(FGameplayTag InputTag) const
{
    if (!InputTag.IsValid()) return FGameplayTag();

    if (TObjectPtr<UQuestNodeBase> const* InstancePtr = LoadedNodeInstances.Find(InputTag.GetTagName()))
    {
        if (*InstancePtr)
        {
            const FGameplayTag Canonical = (*InstancePtr)->GetContextualTag();
            if (Canonical.IsValid()) return Canonical;
        }
    }
    return InputTag;
}

bool UQuestManagerSubsystem::QueryObjectiveAt(FGameplayTag Address, UQuestObjective*& Out) const
{
    const auto* Node = LoadedNodeInstances.FindRef(Address.GetTagName()).Get();
    const auto* Step = Cast<UQuestStep>(Node);
    UQuestObjective* Objective = Step ? Step->GetLiveObjective() : nullptr;
    Out = IsValid(Objective) && !Objective->HasCompleted() ? Objective : nullptr;
    return Node != nullptr;
}

FGameplayTag UQuestManagerSubsystem::ResolveSingleCanonicalForMutation(FGameplayTag InputTag, EMutationScope Scope) const
{
    if (!InputTag.IsValid() || !QuestStateSubsystem) return FGameplayTag();

    const auto Registered = [this](FGameplayTag Tag)
    {
        return LoadedNodeInstances.Contains(Tag.GetTagName()) || LiveGraphsByIdentity.Contains(Tag);
    };
    if (Scope == EMutationScope::ExactPlacement)
        return Registered(InputTag) ? InputTag : FGameplayTag();

    // The catalog includes the query tag itself and aliases from unloaded graphs.
    // Only registered placements can compete for a single-target operation.
    FGameplayTag Recipient;
    for (const auto Address : QuestStateSubsystem->ResolveCanonicalTags(InputTag))
    {
        if (!Registered(Address)) continue;
        if (Recipient.IsValid())
        {
            UE_LOG(LogSimpleQuestActivation, Warning,
                TEXT("Mutation request on '%s' resolves to multiple placements ('%s', '%s'). Use an exact contextual tag."),
                *InputTag.ToString(), *Recipient.ToString(), *Address.ToString());
            return {};
        }
        Recipient = Address;
    }
    // A durable command can arrive before its owner. Loading a related graph
    // must not redirect a repeated command (or its inverse) to that graph.
    if (Scope == EMutationScope::PersistentAddress) return InputTag;
    return Recipient.IsValid() ? Recipient : InputTag;
}

bool UQuestManagerSubsystem::HasUnclaimedBlock(FGameplayTag Address) const
{
    if (!WorldState || !Address.IsValid()) return false;
    const auto Fact = FQuestTagComposer::ResolveStateFactTag(Address, EQuestStateLeaf::Blocked);
    int32 Count = Fact.IsValid() ? WorldState->GetFactValue(Fact) : 0;
    if (Count <= 0) return false;

    // A pre-registration write contributes only at its exact address. Every
    // registered placement can also contribute one unit there via an alias.
    for (const auto& Pair : RegisteredNodeOwners)
    {
        if (!Pair.Value.bBlocked) continue;
        const auto* Other = Pair.Key.Get();
        if (Other && (Other->GetContextualTag() == Address || Other->GetAssetScopedAliasTags().Contains(Address)
            || Other->GetLinkedInnerIdentityTag() == Address))
        {
            if (--Count == 0) return false;
        }
    }
    return true;
}

void UQuestManagerSubsystem::AdoptPlacementBlock(const UQuestNodeBase& Node)
{
    auto& Owner = RegisteredNodeOwners.FindChecked(&Node);
    const auto Tag = Node.GetContextualTag();
    const auto Source = Restore.Bindings.SourceFor(Owner.SaveRoot);
    if (Restore.Schema >= 3 && Restore.Roots.Contains(Source))
    {
        // All perspectives of saved owners have already been restored together.
        Owner.bBlocked = Restore.BlockedPlacements.Contains(MakeNodeSaveKey(Source, Node.GetQuestGuid()));
        return;
    }
    if (!HasUnclaimedBlock(Tag)) return;
    Owner.bBlocked = true;
    auto Additional = GetStateFactsAcrossPerspectives(Tag, EQuestStateLeaf::Blocked);
    Additional.Remove(FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Blocked));
    if (!Additional.IsEmpty())
        WorldState->CommitProjection(QuestStateSubsystem->ProjectionKey, Additional, 1);
}

TArray<FGameplayTag> UQuestManagerSubsystem::GetStateFactsAcrossPerspectives(FGameplayTag CanonicalTag, EQuestStateLeaf Leaf) const
{
    FPlacementView View{CanonicalTag, {}, {}};
    if (const auto* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()).Get())
    {
        View.Aliases = Instance->GetAssetScopedAliasTags();
        View.Inner = Instance->GetLinkedInnerIdentityTag();
    }
    return View.Facts(Leaf);
}

// The public tag may also name one or more linked copies. Only this
// registration can release the contribution it actually published.
bool* UQuestManagerSubsystem::PlacementContribution(FGameplayTag Tag, EQuestStateLeaf Leaf)
{
    if (auto* Node = LoadedNodeInstances.FindRef(Tag.GetTagName()).Get())
    {
        if (auto* Owner = RegisteredNodeOwners.Find(Node))
        {
            if (Leaf == EQuestStateLeaf::Live && (Node->IsStepNode() || Node->IsContainerNode())) return &Owner->bLive;
            if (Leaf == EQuestStateLeaf::Blocked) return &Owner->bBlocked;
            if (Leaf == EQuestStateLeaf::Deactivated) return &Owner->bDeactivated;
            if (Leaf == EQuestStateLeaf::PendingGiver) return &Owner->bOffered;
        }
    }
    if (Leaf == EQuestStateLeaf::Live)
        if (auto* Registration = RegisteredQuestlines.Find(LiveGraphsByIdentity.FindRef(Tag))) return &Registration->bLive;
    return nullptr;
}

bool UQuestManagerSubsystem::HasPlacementFact(FGameplayTag Tag, EQuestStateLeaf Leaf) const
{
    if (const auto* Local = const_cast<UQuestManagerSubsystem*>(this)->PlacementContribution(Tag, Leaf)) return *Local;
    if (Leaf == EQuestStateLeaf::Blocked) return HasUnclaimedBlock(Tag);
    return FQuestLifecycleQuery::ProbeLeaf(WorldState, Tag, Leaf);
}

bool UQuestManagerSubsystem::HasPlacementWork(FGameplayTag Tag) const
{
    return HasPlacementFact(Tag, EQuestStateLeaf::Live) || HasPlacementFact(Tag, EQuestStateLeaf::PendingGiver);
}

bool UQuestManagerSubsystem::AddStateFactAcrossPerspectives(FGameplayTag InputTag, EQuestStateLeaf Leaf)
{
    if (!WorldState || !InputTag.IsValid()) return false;
    const FGameplayTag CanonicalTag = ResolveToCanonicalTag(InputTag);
    if (!CanonicalTag.IsValid()) return false;
    const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName());
    // Started and Completed are durable history. All other facts are owned by this lifecycle.
    if (bool* Local = PlacementContribution(CanonicalTag, Leaf))
    {
        if (*Local) return true;
        *Local = true;
    }
    const bool bRunScoped = Leaf != EQuestStateLeaf::Started && Leaf != EQuestStateLeaf::Completed;
    const FQuestRunToken Run = CaptureRun(bRunScoped
        ? (Instance ? GetRunRoot(*Instance) : LiveGraphsByIdentity.FindRef(CanonicalTag).Get()) : nullptr);
    if (!QuestStateSubsystem) return false;
    WorldState->CommitProjection(QuestStateSubsystem->ProjectionKey, GetStateFactsAcrossPerspectives(CanonicalTag, Leaf), 1);
    if (!IsCurrentRun(Run)) return false;
    const bool* Local = PlacementContribution(CanonicalTag, Leaf);
    return !Local || *Local;
}

void UQuestManagerSubsystem::RemoveStateFactAcrossPerspectives(FGameplayTag InputTag, EQuestStateLeaf Leaf)
{
    if (!WorldState || !InputTag.IsValid()) return;
    const FGameplayTag CanonicalTag = ResolveToCanonicalTag(InputTag);
    if (!CanonicalTag.IsValid()) return;

    if (bool* Local = PlacementContribution(CanonicalTag, Leaf))
    {
        if (!*Local) return;
        *Local = false;
    }
    const auto Fact = FQuestTagComposer::ResolveStateFactTag(CanonicalTag, Leaf);
    if (!QuestStateSubsystem || !Fact.IsValid() || !WorldState->HasFact(Fact)) return;
    WorldState->CommitProjection(QuestStateSubsystem->ProjectionKey, GetStateFactsAcrossPerspectives(CanonicalTag, Leaf), -1);
}

void UQuestManagerSubsystem::MarkQuestStarted(FGameplayTag QuestTag)
{
    if (!WorldState || !QuestTag.IsValid()) return;

    // Append-only "has gone Live at least once" anchor - the past-tense sibling of the transient Live fact. Live is
    // re-derived away when a container's last active child finishes; Started is never removed, so catch-up can still
    // reconstruct this node's Started/Activated after a save taken in that limbo. Guarded to a boolean anchor: added
    // once so repeat live transitions don't inflate the ref-count (unlike Completed, whose count is meaningful). The
    // perspectives move in lockstep, so a canonical-presence check gates the whole multi-perspective write.
    const FGameplayTag CanonicalTag = ResolveToCanonicalTag(QuestTag);
    if (!CanonicalTag.IsValid()) return;

    const FGameplayTag StartedFact = FQuestTagComposer::ResolveStateFactTag(CanonicalTag, EQuestStateLeaf::Started);
    if (StartedFact.IsValid() && WorldState->HasFact(StartedFact)) return;   // already anchored - keep it boolean

    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Started);
}

void UQuestManagerSubsystem::AddPathFactAcrossPerspectives(FGameplayTag InputTag, FName PathIdentity, const FOriginatingEventID& OriginatingEventID)
{
    if (!WorldState || !InputTag.IsValid() || PathIdentity.IsNone()) return;

    const FGameplayTag CanonicalTag = ResolveToCanonicalTag(InputTag);
    if (!CanonicalTag.IsValid()) return;
    const auto* Node = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()).Get();
    const FQuestRunToken Run = CaptureRun(Node ? GetRunRoot(*Node) : LiveGraphsByIdentity.FindRef(CanonicalTag).Get());

    // The state registry holds the identity of the resolution that wrote each mirror fact, so a node woken by one
    // can recover it. Stamp before AddFact: AddFact broadcasts synchronously, so the woken node must be able to read
    // the identity the instant it fires.
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;

    const FGameplayTag CanonicalFact = FQuestTagComposer::ResolvePathFactTag(CanonicalTag, PathIdentity);
    if (!CanonicalFact.IsValid())
    {
        // Silent failure here cost most of a debugging session: an unregistered path fact composes a valid NAME, gets
        // an invalid tag back from RequestGameplayTag, and the write vanishes with nothing to read. Say so.
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("AddPathFactAcrossPerspectives: '%s' path '%s' composes an UNREGISTERED fact tag - write skipped. "
                 "Recompile the owning questline so the compiler registers it."),
            *CanonicalTag.ToString(), *PathIdentity.ToString());
    }
    TArray<FGameplayTag> Facts;
    if (CanonicalFact.IsValid())
    {
        if (StateSubsystem) StateSubsystem->StampPathFactWriteEventID(CanonicalFact, OriginatingEventID);
        Facts.Add(CanonicalFact);
    }
    if (!IsCurrentRun(Run)) return;

    if (UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()))
    {
        for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
        {
            if (AliasTag.IsValid() && AliasTag != CanonicalTag)
            {
                const FGameplayTag AliasFact = FQuestTagComposer::ResolvePathFactTag(AliasTag, PathIdentity);
                if (AliasFact.IsValid())
                {
                    if (StateSubsystem) StateSubsystem->StampPathFactWriteEventID(AliasFact, OriginatingEventID);
                    Facts.AddUnique(AliasFact);
                    if (!IsCurrentRun(Run)) return;
                }
            }
        }
    }
    if (StateSubsystem && IsCurrentRun(Run))
        WorldState->CommitProjection(StateSubsystem->ProjectionKey, Facts, 1);
}

void UQuestManagerSubsystem::ClearPathFactAcrossPerspectives(FGameplayTag InputTag, FName PathIdentity)
{
    if (!WorldState || !InputTag.IsValid() || PathIdentity.IsNone()) return;

    const FGameplayTag CanonicalTag = ResolveToCanonicalTag(InputTag);
    if (!CanonicalTag.IsValid()) return;
    UQuestNodeBase* const Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName());
    const FQuestRunToken Run = CaptureRun(Instance ? GetRunRoot(*Instance) : LiveGraphsByIdentity.FindRef(CanonicalTag).Get());

    // Drop the recorded write-identity alongside the fact so the map doesn't retain a stale entry after a reset.
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;

    const FGameplayTag CanonicalFact = FQuestTagComposer::ResolvePathFactTag(CanonicalTag, PathIdentity);
    if (!CanonicalFact.IsValid()) return;

    // An asset can run directly AND be the projection of several placements. Only release
    // this run's contribution. The saved fact counts already contain the necessary ledger.
    int32 Owned = WorldState->GetFactValue(CanonicalFact);
    if (StateSubsystem)
    {
        for (const FGameplayTag Context : StateSubsystem->ResolveCanonicalTags(CanonicalTag))
        {
            if (Context != CanonicalTag)
                Owned -= WorldState->GetFactValue(FQuestTagComposer::ResolvePathFactTag(Context, PathIdentity));
        }
    }
    if (Owned <= 0) return;

    TArray<FGameplayTag> Facts;
    auto Release = [&](FGameplayTag Fact)
    {
        if (!Fact.IsValid()) return;
        if (StateSubsystem && WorldState->GetFactValue(Fact) <= Owned)
            StateSubsystem->ClearPathFactWriteEventID(Fact);
        Facts.AddUnique(Fact);
    };
    Release(CanonicalFact);
    if (Instance) for (const FGameplayTag Alias : Instance->GetAssetScopedAliasTags())
    {
        if (Alias.IsValid() && Alias != CanonicalTag)
            Release(FQuestTagComposer::ResolvePathFactTag(Alias, PathIdentity));
        if (!IsCurrentRun(Run)) return;
    }
    if (StateSubsystem && IsCurrentRun(Run))
        WorldState->CommitProjection(StateSubsystem->ProjectionKey, Facts, -Owned);
}

const UQuestNodeBase* UQuestManagerSubsystem::FindNodeInstanceByAuthoredGuid(const FGuid& AuthoredNodeGuid) const
{
    if (!AuthoredNodeGuid.IsValid()) return nullptr;
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        if (Pair.Value && Pair.Value->GetAuthoredNodeGuid() == AuthoredNodeGuid) return Pair.Value;
    }
    return nullptr;
}

TArray<FGameplayTag> UQuestManagerSubsystem::FindPlacementsOfAsset(FGameplayTag AssetIdentityTag) const
{
    TArray<FGameplayTag> Placements;
    if (!AssetIdentityTag.IsValid()) return Placements;

    // The registry is keyed per perspective, so one instance is visited once per tag it answers to - dedupe on the contextual
    // tag, which is the one name a placement has regardless of how many spellings reach it.
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        const UQuestNodeBase* Instance = Pair.Value;
        if (!Instance || Instance->GetLinkedInnerIdentityTag() != AssetIdentityTag) continue;

        const FGameplayTag ContextualTag = Instance->GetContextualTag();
        if (ContextualTag.IsValid()) Placements.AddUnique(ContextualTag);
    }

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("FindPlacementsOfAsset: '%s' - %d placement(s) registered"),
        *AssetIdentityTag.ToString(),
        Placements.Num());

    return Placements;
}

void UQuestManagerSubsystem::ResetQuestRunState(FGameplayTag QuestTag)
{
    // Internal callers have already resolved the route. External commands
    // cannot turn an aggregate tag into a multi-placement reset.
    if (!QuestTag.IsValid() || !WorldState)
    {
        return;
    }

    // Never wipe an in-flight run's mirrors: a currently-Live quest is mid-progress and its mirrors are load-bearing.
    const FGameplayTag LiveFact = FQuestTagComposer::ResolveStateFactTag(QuestTag, EQuestStateLeaf::Live);
    if (LiveFact.IsValid() && HasPlacementFact(QuestTag, EQuestStateLeaf::Live))
    {
        return;
    }

    UGameInstance* GI = GetGameInstance();
    UQuestStateSubsystem* Registry = GI ? GI->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!Registry)
    {
        return;
    }

    const FQuestStateChange Updating(this);
    // Clear the clearable projection for every distinct path this quest has resolved through. The append-only
    // resolution registry and the Completed anchor are never touched - only the mirror that resettable gates read.
    UQuestNodeBase* const Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    const FQuestRunToken Run = CaptureRun(Node ? GetRunRoot(*Node) : LiveGraphsByIdentity.FindRef(QuestTag).Get());
    TArray<FName> Paths;
    for (const FQuestResolutionEntry& Entry : Registry->GetResolutionHistory(QuestTag))
    {
        if (!Entry.PathIdentity.IsNone()) Paths.AddUnique(Entry.PathIdentity);
    }
    for (FName Path : Paths)
    {
        if (!IsCurrentRun(Run)) return;
        ClearPathFactAcrossPerspectives(QuestTag, Path);
    }
}

void UQuestManagerSubsystem::EndQuestlineRun(UQuestlineGraph* Graph)
{
    if (!Graph) return;
    const uint64 Session = GetSessionGeneration();
    if (const uint64* EndingSession = EndingQuestlineSessions.Find(Graph); EndingSession && *EndingSession == Session) return;

    // Yield to a pending save restore, exactly as ActivateQuestlineGraph does. A level change caused by a load runs the old
    // level's EndPlay AFTER the snapshot was applied, so the state here is the save's, not this level's run - and ending it
    // would undo the load the player just asked for.
    const FSoftObjectPath GraphPath(Graph);
    PendingQuestlineStarts.Remove(GraphPath);
    if (Restore.Awaits(GraphPath))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("EndQuestlineRun: '%s' is pending a save restore - its state belongs to the save, not to a run. Skipped."),
            *Graph->GetName());
        return;
    }

    FQuestlineRegistration* Registration = RegisteredQuestlines.Find(Graph);
    TArray<UQuestNodeBase*> Instances;
    if (Registration)
    {
        ++Registration->RunGeneration;
        for (const FName Tag : Registration->NodeKeys)
        {
            if (UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(Tag)) Instances.AddUnique(Instance);
        }
    }
    if (Instances.IsEmpty())
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("EndQuestlineRun: '%s' was never registered this session - there is no run to end."),
            *Graph->GetName());
        return;
    }

    const FGameplayTag IdentityTag = Registration->Identity;
    const bool bReplay = Registration->bReplay;
    TArray<FGameplayTag> IdentityTags;
    if (IdentityTag.IsValid()) IdentityTags.Add(IdentityTag);

    EndingQuestlineSessions.Add(Graph, Session);
    ON_SCOPE_EXIT
    {
        if (const uint64* EndingSession = EndingQuestlineSessions.Find(Graph); EndingSession && *EndingSession == Session)
            EndingQuestlineSessions.Remove(Graph);
    };
    const FQuestRunToken Run = CaptureRun(Graph);
    const FQuestRunTeardownTally Tally = TearDownRun(Instances, IdentityTags, true);
    if (!IsCurrentRun(Run)) return;
    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("EndQuestlineRun: '%s' - ended %d lifecycle(s), released %d objective(s), disarmed %d armed node(s), dropped %d parked ")
        TEXT("activation(s) and %d hold(s), cleared %d leftover fact(s). History kept: Started, Completed, and the resolution registry."),
        *Graph->GetName(),
        Tally.EndedLifecycles,
        Tally.ReleasedObjectives,
        Tally.DisarmedNodes,
        Tally.DroppedParked,
        Tally.DroppedHolds,
        Tally.ClearedFacts);

    // The run is over; whether the questline can START again is its own setting, not this call's. Said here, where the
    // designer acted, and not only in the skip line a later Start Questline prints.
    if (!bReplay && FQuestLifecycleQuery::IsStarted(WorldState, IdentityTag))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("EndQuestlineRun: '%s' has Resettable Replay off, so a later Start Questline will skip it as already started. ")
            TEXT("Turn Resettable Replay on and compile the questline if it is meant to run again."),
            *Graph->GetName());
    }
}

void UQuestManagerSubsystem::EndAllQuestlineRuns()
{
    for (auto& [Root, Registration] : RegisteredQuestlines) ++Registration.RunGeneration;
    // Every registered instance, once each - alias keys share an instance.
    TSet<UQuestNodeBase*> Unique;
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        if (Pair.Value) Unique.Add(Pair.Value.Get());
    }
    const TArray<UQuestNodeBase*> Instances = Unique.Array();

    TArray<FGameplayTag> IdentityTags;
    LiveGraphsByIdentity.GetKeys(IdentityTags);

    const FQuestRunTeardownTally Tally = TearDownRun(Instances, IdentityTags, false);
    if (Tally.ReleasedObjectives + Tally.DisarmedNodes + Tally.DroppedParked + Tally.DroppedHolds > 0)
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("EndAllQuestlineRuns: a snapshot is replacing the session - released %d objective(s), disarmed %d armed node(s), ")
            TEXT("dropped %d parked activation(s) and %d hold(s) across %d instance(s)."),
            Tally.ReleasedObjectives,
            Tally.DisarmedNodes,
            Tally.DroppedParked,
            Tally.DroppedHolds,
            Instances.Num());
    }
    else
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("EndAllQuestlineRuns: a snapshot is replacing the session - nothing was running (%d instance(s))."),
            Instances.Num());
    }
}

void UQuestManagerSubsystem::ResetQuestState()
{
    // New Game includes shared gameplay facts. For an isolated restart,
    // use ResetQuestsOnly() instead of changing this virtual contract.
    ResetState(true);
}

void UQuestManagerSubsystem::ResetQuestsOnly()
{
    ResetState(false);
}

void UQuestManagerSubsystem::ResetState(bool bClearSharedFacts)
{
    if (!AllowsReplacement()) return;
    if (!QuestStateSubsystem)
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("ResetQuestState: no QuestStateSubsystem - nothing reset."));
        return;
    }

    // A deliberate New Game keeps the current environment's passive listeners. Loading a
    // slot instead acquires listeners from that slot's graph roots and reachable groups.
    if (QuestStateSubsystem->bCapturingSnapshot || QuestStateSubsystem->bApplyingSnapshot) return;
    {
        // Only this replacement owns the reset batch. A stash hook below may load another slot.
        const TGuardValue<decltype(RestartListeners)> Batch(RestartListeners, RegisteredDefinitions.Array());
        using EScope = UQuestStateSubsystem::EFactScope;
        const auto Scope = bClearSharedFacts ? EScope::QuestsAndShared : EScope::Quests;
        if (!QuestStateSubsystem->ReplaceRegistry(FSimpleQuestSaveSnapshot(), Scope)) return;
    }

    // And nothing is left staged to restore over it on the next level load.
    RejectedSnapshot.Reset();
    if (!StageRestore(FSimpleQuestSaveSnapshot{})) return;

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("ResetQuestState: SimpleQuest is at a new game - no quest facts, no history, quest time zero, no restore staged."));
}

void UQuestManagerSubsystem::HandleSnapshotApplying()
{
    // Reset may warm listeners during OnSnapshotApplied, before the new snapshot is staged.
    // They must not see the previous generation's saved owners.
    DisarmRestoreOnNextLevelLoad();
    Restore = FQuestRestoreOperation{};
    Admission.Reset();
    IssuedActions.Reset();
    PendingQuestlineStarts.Reset();
    // A snapshot REPLACES the session. Every live objective, armed node, parked activation, and hold was built from the
    // state about to be swapped out, so end them first; the restore rebuilds whatever the snapshot says is live.
    EndAllQuestlineRuns();
    ReleaseRegistrations();
}

void UQuestManagerSubsystem::ReleaseRegistrations()
{
    if (QuestSignalSubsystem)
    {

        for (const auto& Pair : LoadedNodeInstances)
            if (Pair.Value) QuestSignalSubsystem->UnsubscribeListener(Pair.Value.Get());
    }
    RegisteredNodeOwners.Reset();
    LoadedNodeInstances.Reset();
    LiveGraphsByIdentity.Reset();
    RegisteredQuestlines.Reset();
    RegisteredDefinitions.Reset();
    SessionRoots.Reset();
    RegisteredQuestlineRewards.Reset();
    KnownLoadedGraphPaths.Reset();
    EnvironmentPaths.Reset();
    CapturePaths.Reset();
    WarmingListenerPaths.Reset();
}

uint64 UQuestManagerSubsystem::GetSessionGeneration() const
{
    return QuestStateSubsystem ? QuestStateSubsystem->GetSessionGeneration() : 0;
}

void UQuestManagerSubsystem::FinishRestoringRoles()
{
    if (!QuestStateSubsystem || !WorldState || Restore.IsBusy() || !Restore.Failed.IsEmpty() || Restore.HasUnclaimedWork()) return;
    const FQuestStateChange Updating(this);
    const auto Session = GetSessionGeneration();
    if (!Restore.bRefreshedNodes)
    {
        Restore.bRefreshedNodes = true;
        // Release both sides of the accounting together, before public callbacks.
        if (Restore.Validated.Num() == Restore.Roots.Num())
        {
            Restore.Bindings.SavedFacts.Empty();
            Restore.Contributions.Empty();
            Restore.ExactContributions.Empty();
        }
        TSet<TWeakObjectPtr<UQuestNodeBase>> Pending;
        for (const auto& Pair : LoadedNodeInstances)
            if (Pair.Value) Pending.Add(Pair.Value.Get());
        for (const auto& Weak : Pending)
        {
            if (auto* Node = Weak.Get(); Node && RegisteredNodeOwners.Contains(Node))
                Node->OnQuestStateReplaced();
            if (Session != GetSessionGeneration()) return;
        }
    }
    auto Collect = [this](const auto& Sources)
    {
        TSet<TWeakObjectPtr<UActorComponent>> Unique;
        for (const auto& Pair : Sources)
            for (auto Component : Pair.Value)
                if (Component.IsValid() && Component->GetWorld() == GetWorld()) Unique.Add(Component);
        return Unique;
    };
    for (auto Weak : Collect(QuestStateSubsystem->TriggerSourcesByTag))
        if (auto* Trigger = Cast<UQuestTriggerComponent>(Weak.Get())) Trigger->RebuildProjection(*QuestStateSubsystem);
    for (auto Weak : Collect(QuestStateSubsystem->ObserverSourcesByTag))
        if (auto* Observer = Cast<UQuestObserverComponent>(Weak.Get())) Observer->RebuildProjection(WorldState,QuestStateSubsystem);

    struct FDelta
    {
        TWeakObjectPtr<UQuestGiverComponent> NPC;
        FGameplayTagContainer Activated, Enabled;
    };
    TArray<FDelta> Changes;
    for (auto Weak : Collect(QuestStateSubsystem->GiverSourcesByTag))
    {
        auto* Giver = Cast<UQuestGiverComponent>(Weak.Get());
        if (!Giver) continue;
        FDelta Prior{Giver,Giver->ActivatedQuestTags,Giver->EnabledQuestTags};
        Giver->ActivatedQuestTags.Reset();
        Giver->EnabledQuestTags.Reset();
        Giver->GivenQuestTags.Reset();
        for (auto Tag : Giver->GetQuestTagsToGive())
        {
            Giver->UnsubscribePendingGiveBlocked(Tag);
            Giver->GiverCatchUpForQuest(Tag);
        }
        if (Prior.Activated != Giver->ActivatedQuestTags || Prior.Enabled != Giver->EnabledQuestTags)
            Changes.Add(MoveTemp(Prior));
    }
    // All projections are consistent before a widget can query another NPC.
    for (const auto& Delta : Changes)
    {
        if (Session != GetSessionGeneration()) return;
        if (auto* Giver = Delta.NPC.Get())
            Giver->BroadcastAvailabilityChange(Delta.Activated,Delta.Enabled,EGiveAvailabilityChangeReason::Restored);
    }
}

void UQuestManagerSubsystem::HandleSnapshotApplied()
{
    // Reset owns the entire batch until ReplaceRegistry returns. Callbacks may
    // collect garbage before the next definition enters RegisteredDefinitions.
    for (const auto& Graph : RestartListeners) RegisterQuestlineGraph(Graph);
    if (!RestartListeners.IsEmpty()) EnvironmentPaths = KnownLoadedGraphPaths;
}

UQuestManagerSubsystem::FQuestRunTeardownTally UQuestManagerSubsystem::TearDownRun(const TArray<UQuestNodeBase*>& Instances, const TArray<FGameplayTag>& IdentityTags, const bool bPublish)
{
    const FQuestStateChange Updating(this);
    FQuestRunTeardownTally Tally;
    const uint64 Session = GetSessionGeneration();

    TSet<const UQuestNodeBase*> RunInstances;
    for (const UQuestNodeBase* Instance : Instances)
    {
        if (Instance) RunInstances.Add(Instance);
    }

    // 1. PARKED ACTIVATIONS FIRST. Dropping a hold replays the whole parked queue (step 6), so an activation parked on this
    // run's content would otherwise be replayed into the run that is ending.
    const auto TargetsRun = [this, &RunInstances](const FQuestActivationRequest& Request)
    {
        return RunInstances.Contains(LoadedNodeInstances.FindRef(Request.NodeTagName).Get());
    };
    Tally.DroppedParked = ParkedActivations.RemoveAll(TargetsRun) + ReplayingActivations.RemoveAll(TargetsRun);

    // 2. SNAPSHOT WHAT IS ACTIVE BEFORE ANYTHING ENDS. A container's Live and a standalone questline's are derived from their
    // Steps, so they read inactive the moment the last Step goes - and would never be told the run ended.
    TArray<FGameplayTag> ActiveSteps;
    TArray<FGameplayTag> ActiveDerived;
    for (const UQuestNodeBase* Instance : RunInstances)
    {
        if (const UQuestStep* Step = Cast<UQuestStep>(Instance); Step && Step->GetLiveObjective()) ++Tally.ReleasedObjectives;
        if (Instance->IsAwaitingPrerequisite()) ++Tally.DisarmedNodes;

        const FGameplayTag Tag = Instance->GetContextualTag();
        if (bPublish && HasPlacementWork(Tag))
        {
            (Instance->IsStepNode() ? ActiveSteps : ActiveDerived).AddUnique(Tag);
        }
    }
    if (bPublish)
    {
        for (const FGameplayTag& IdentityTag : IdentityTags)
        {
            if (HasPlacementWork(IdentityTag)) ActiveDerived.AddUnique(IdentityTag);
        }
    }

    // 3. END EVERY ACTIVE LIFECYCLE, INNER-FIRST - the order a completion runs in. Steps own their state; containers and the
    // questline derive theirs from it, so deepest-first ends each one after everything inside it. RunEnded is what keeps this
    // a teardown: SetQuestDeactivated relays nothing and HandleNodeDeactivatedEvent fires no Deactivated output, while
    // observers still hear that the run ended.
    for (const FGameplayTag& StepTag : ActiveSteps)
    {
        SetQuestDeactivated(StepTag, EDeactivationSource::RunEnded);
        if (Session != GetSessionGeneration()) return Tally;
        ++Tally.EndedLifecycles;
    }

    const auto TagDepth = [](const FGameplayTag& Tag)
    {
        int32 Depth = 0;
        for (const TCHAR Char : Tag.ToString()) { if (Char == TEXT('.')) ++Depth; }
        return Depth;
    };
    ActiveDerived.Sort([&TagDepth](const FGameplayTag& A, const FGameplayTag& B) { return TagDepth(A) > TagDepth(B); });
    for (const FGameplayTag& Tag : ActiveDerived)
    {
        // A listener can end the run between releasing PendingGiver and starting the step.
        // In that gap no active step remains to walk its ancestors. Reconcile the wrapper
        // before deciding which deactivation to publish, just as a normal step exit does.
        DeriveContainerLive(Tag);
        if (Session != GetSessionGeneration()) return Tally;
        if (HasPlacementWork(Tag))
        {
            // Still active on its own account - a container waiting on a giver.
            SetQuestDeactivated(Tag, EDeactivationSource::RunEnded);
        }
        else
        {
            // Its Steps ending derived it inactive, which writes no Deactivated and tells nobody. Say it ended anyway.
            MarkQuestDeactivated(Tag, LoadedNodeInstances.FindRef(Tag.GetTagName()), EDeactivationSource::RunEnded, FQuestEventPayload());
        }
        if (Session != GetSessionGeneration()) return Tally;
        ++Tally.EndedLifecycles;
    }

    // 4. EVERY INSTANCE, BOTH MODES: drop what the manager holds for it, then let the node end its own part - release a live
    // objective (its deactivation hook fires), disarm a deferred activation, clear per-run scratch.
    for (UQuestNodeBase* Instance : Instances)
    {
        if (!Instance) continue;
        if (const FGameplayTag Tag = Instance->GetContextualTag(); Tag.IsValid())
        {
            if (!RetireWaits(Tag, CaptureRun(GetRunRoot(*Instance), Instance))) return Tally;
        }
        if (QuestStateSubsystem && Instance->IsA<UPrereqGateNode>())
        {
            QuestStateSubsystem->GateForwardHistory.Remove(GetNodeSaveKey(*Instance));
        }
        Instance->EndRun();
        if (Session != GetSessionGeneration()) return Tally;
    }

    // 5. PUBLISH MODE: WHAT THE RUN LEAVES BEHIND. Step 3 wrote Deactivated so each broadcast matched the facts, but a run that
    // has ended is not "deactivated", it is over. So are Blocked, a Deactivated left from earlier in the run on a node the next
    // run may never reach, and the run's path mirrors.
    if (bPublish && WorldState)
    {
        TArray<FGameplayTag> RunTags = IdentityTags;
        for (const UQuestNodeBase* Instance : RunInstances)
        {
            if (const FGameplayTag Tag = Instance->GetContextualTag(); Tag.IsValid()) RunTags.AddUnique(Tag);
        }

        for (const FGameplayTag& Tag : RunTags)
        {
            // Nothing should still be active. If something is, the teardown missed a lifecycle - report it, don't paper over
            // it. A container's Live is never cleared by hand: it derives from its Steps, and the Warning is the useful part.
            if (HasPlacementWork(Tag))
            {
                UE_LOG(LogSimpleQuestActivation, Warning,
                    TEXT("TearDownRun: '%s' is still Live or waiting on a giver after its run ended - something outside this run ")
                    TEXT("is holding it active. A later Start Questline will see it as running."),
                    *Tag.ToString());
            }
            if (HasPlacementFact(Tag, EQuestStateLeaf::Blocked))
            {
                RemoveStateFactAcrossPerspectives(Tag, EQuestStateLeaf::Blocked);
                if (Session != GetSessionGeneration()) return Tally;
                FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, Tag, LoadedNodeInstances,
                    FQuestUnblockedEvent(Tag, EDeactivationSource::RunEnded, FQuestEventPayload()));
                if (Session != GetSessionGeneration()) return Tally;
                ++Tally.ClearedFacts;
            }
            if (HasPlacementFact(Tag, EQuestStateLeaf::Deactivated))
            {
                RemoveStateFactAcrossPerspectives(Tag, EQuestStateLeaf::Deactivated);
                if (Session != GetSessionGeneration()) return Tally;
                ++Tally.ClearedFacts;
            }
            ResetQuestRunState(Tag);
            if (Session != GetSessionGeneration()) return Tally;
        }
    }

    // 6. HOLDS, LAST: everything they could replay into is gone. Publish mode drops the holds on this run's tags, warning per
    // hold, as a completion does. Silent mode is ending every run, so every hold goes without a warning: a snapshot replacing
    // the session is not game code forgetting to release.
    const int32 HoldsBefore = ActiveHolds.Num();
    if (bPublish)
    {
        TSet<FGameplayTag> HoldTags;
        HoldTags.Append(IdentityTags);
        for (const UQuestNodeBase* Instance : RunInstances)
        {
            HoldTags.Add(Instance->GetContextualTag());
            // Alias and inner-identity holds belong to the group. Keep them
            // while another root still contributes to that group.
            auto KeepIfExclusive = [&](FGameplayTag Alias)
            {
                if (!Alias.IsValid()) return;
                for (const auto& Pair : LoadedNodeInstances)
                {
                    const auto* Other = Pair.Value.Get();
                    if (!Other || RunInstances.Contains(Other)) continue;
                    if ((Other->GetContextualTag() == Alias || Other->GetAssetScopedAliasTags().Contains(Alias)
                        || Other->GetLinkedInnerIdentityTag() == Alias) && HasPlacementWork(Other->GetContextualTag())) return;
                }
                HoldTags.Add(Alias);
            };
            for (auto Alias : Instance->GetAssetScopedAliasTags()) KeepIfExclusive(Alias);
            KeepIfExclusive(Instance->GetLinkedInnerIdentityTag());
        }
        for (const FGameplayTag& Tag : HoldTags)
        {
            if (Tag.IsValid()) ClearHoldsForEndedQuest(Tag);
            if (Session != GetSessionGeneration()) return Tally;
        }
    }
    else
    {
        ReleaseAllQuestAdvancementHolds();
    }
    Tally.DroppedHolds = HoldsBefore - ActiveHolds.Num();

    return Tally;
}

void UQuestManagerSubsystem::RegisterLoadedNodeInstance(FName Key, UQuestNodeBase* Instance)
{
    if (Key.IsNone() || !Instance) return;

    if (TObjectPtr<UQuestNodeBase>* ExistingPtr = LoadedNodeInstances.Find(Key))
    {
        if (*ExistingPtr != Instance)
        {
            UE_LOG(LogSimpleQuestActivation, Warning,
                TEXT("RegisterLoadedNodeInstance: key '%s' already maps to a different Instance ('%s' vs incoming '%s') - ")
                TEXT("alias keys must be unique per Instance for dedupe-by-pointer to work correctly. Preserving existing mapping."),
                *Key.ToString(),
                ExistingPtr->Get() ? *ExistingPtr->Get()->GetName() : TEXT("<null>"),
                *Instance->GetName());
        }
        return;
    }
    LoadedNodeInstances.Add(Key, Instance);
}

void UQuestManagerSubsystem::RegisterAllNodePerspectives(const UQuestNodeBase* Instance) const
{
    if (!Instance) return;

    const FGameplayTag Canonical = Instance->GetContextualTag();
    if (!Canonical.IsValid()) return;

    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!StateSubsystem) return;

    const bool bIsContainer = Instance->IsContainerNode();
    const FText& InDisplayName = Instance->GetDisplayName();
    const FText& InDescription = Instance->GetDescription();
    UQuestDisplayData* InDisplayData = Instance->GetDisplayData();
    
    // Canonical: register directly as a node instance. RegisterAlias would bail on equal tags so we use RegisterQuestTag
    // explicitly, and this is the site that promotes a preloaded spelling to a node.
    const uint64 RegistrationSession = GetSessionGeneration();
    StateSubsystem->RegisterQuestTag(Canonical, true);
    if (RegistrationSession != GetSessionGeneration()) return;
    if (bIsContainer)
    {
        StateSubsystem->RegisterContainerTag(Canonical);
    }

    // A LinkedQuestline placement speaks for the asset it placed: its identity gets the wrapper's mirrored facts and rides
    // the wrapper's publishes as a channel. Tell the registry, so catch-up treats the identity as this wrapper's
    // perspective rather than as a node of its own.
    if (const FGameplayTag InnerIdentity = Instance->GetLinkedInnerIdentityTag(); InnerIdentity.IsValid())
    {
        StateSubsystem->RegisterPlacementIdentity(InnerIdentity, Canonical);
    }
    StateSubsystem->RegisterDisplayData(Canonical, InDisplayName, InDescription, InDisplayData);
    // Every perspective of a node carries the same bias - a node is one thing however it is spelled, and the
    // comparator may be handed any spelling.
    StateSubsystem->RegisterOrderingKeys(Canonical, Instance->NodeInfo.OrderBias, Instance->NodeInfo.AuthoredPosition, Instance->NodeInfo.AuthoredSubtreeEnd);

    // Aliases: register each as a perspective of Canonical. RegisterAlias folds in RegisterQuestTag internally.
    for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
    {
        if (!AliasTag.IsValid()) continue;
        StateSubsystem->RegisterAlias(AliasTag, Canonical);
        if (RegistrationSession != GetSessionGeneration()) return;
        if (bIsContainer)
        {
            StateSubsystem->RegisterContainerTag(AliasTag);
        }
        StateSubsystem->RegisterDisplayData(AliasTag, InDisplayName, InDescription, InDisplayData);
        StateSubsystem->RegisterOrderingKeys(AliasTag, Instance->NodeInfo.OrderBias, Instance->NodeInfo.AuthoredPosition, Instance->NodeInfo.AuthoredSubtreeEnd);
    }
}

// A continuation owns the lifetime of its source and, for forwarded work, the caller.
// Native or Blueprint listeners may replace the session, the run, or just one live objective.
struct UQuestManagerSubsystem::FContinuation
{
    UQuestManagerSubsystem& Manager;
    FQuestRunToken Owner;
    TOptional<FQuestRunToken> Caller{};

    bool IsCurrent() const
    {
        return Manager.IsCurrentRun(Owner) && (!Caller || Manager.IsCurrentRun(*Caller));
    }

    template <typename Range, typename Action>
    bool Visit(const Range& Targets, Action&& Invoke) const
    {
        if (!IsCurrent()) return false;
        for (const auto& Target : Targets)
        {
            Invoke(Target);
            if (!IsCurrent()) return false;
        }
        return true;
    }

    template <typename Range>
    bool Deactivate(const Range& Targets, EDeactivationSource Source = EDeactivationSource::Internal) const
    {
        return Visit(Targets, [&](FName Target)
        {
            const auto Canonical = Manager.ResolveToCanonicalTag(FGameplayTag::RequestGameplayTag(Target, false));
            if (Canonical.IsValid()) Manager.SetQuestDeactivated(Canonical, Source);
            else UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("Unresolved deactivation target '%s'"), *Target.ToString());
        });
    }
};

void UQuestManagerSubsystem::ActivateQuestlineGraph(UQuestlineGraph* Graph, const FQuestObjectiveActivationParams& Params)
{
    if (!AllowsGameplayCommand()) return;
    if (!Graph) return;
    const FQuestStateChange Updating(this);
    const uint64 Session = GetSessionGeneration();

    // Resolve the questline's own identity tag up front - used by the idempotency gate here and the asset-level lifecycle
    // publish further down. *** THE GATE BELOW FAILS OPEN ON AN INVALID TAG, *** so this has to be the identity the
    // compiler actually stamped: recomposing it dropped the empty-ID fallback, and a questline that composed an invalid
    // tag skipped the Started check entirely and restarted over its own restored save on every BeginPlay.
    const FQuestlineRegistration* Existing = RegisteredQuestlines.Find(Graph);
    const FGameplayTag QuestlineTag = Existing ? Existing->Identity : Graph->GetIdentityTag();

    // Idempotent start - a fresh activation on a questline that has already begun in this session would clobber it,
    // whether it's still running or was restored from a save. The append-only Started anchor is the signal: written on
    // first activation, never cleared (so it survives inner-node limbo and completion), and restored by ApplyQuestSnapshot
    // BEFORE the level reloads - so it reads true whether Start Questline fires at level BeginPlay (before the restore
    // flush) or later from a debug key / interaction (after it). A new game leaves it unset, so the first start proceeds.
    // Net effect: Start Questline is safe to call unconditionally; it starts a questline once and won't fight a load.
    // THE EXCEPTION IS AN AUTHORED REPLAY. A questline whose own Resettable Replay is On is content meant to run more
    // than once, so a second start is the point rather than a mistake. Both things this gate protects are still
    // protected: a questline that is currently Live is never restarted out from under itself, and the pending-restore
    // check below still owns the save-race case. Without the exception a Start Questline node inside replayable content
    // fires exactly once per session and then stops, with only this log line to say so.
    const bool bAlreadyStarted = SessionRoots.Contains(FSoftObjectPath(Graph)) && QuestlineTag.IsValid() && FQuestLifecycleQuery::IsStarted(WorldState, QuestlineTag);
    const bool bCurrentlyLive  = QuestlineTag.IsValid() && HasPlacementFact(QuestlineTag, EQuestStateLeaf::Live);
    const bool bPublishedReplay = Existing ? Existing->bReplay : Graph->IsCompiledResettableReplay();

    if (bAlreadyStarted && !(bPublishedReplay && !bCurrentlyLive))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("ActivateQuestlineGraph: '%s' already started (running or restored from a save) - skipping fresh activation. ")
            TEXT("Turn Resettable Replay on and compile the questline if it is meant to run again."),
            *Graph->GetName());
        return;
    }

    const FSoftObjectPath GraphPath(Graph);

    // Restore deferral - if a save restore is going to reconstruct this graph on the current level load, skip the fresh
    // activation so it can't race (and clobber) the restore. ApplyQuestSnapshot stashes Restore.Pending BEFORE
    // OpenLevel; RestorePendingGraphs consumes it a tick AFTER the reloaded world's BeginPlay - so a StartQuestline call
    // in a pawn/level BeginPlay fires inside that window, sees the graph still pending here, and yields. New game (no
    // snapshot applied) leaves the set empty, so activation proceeds normally. Net effect: StartQuestline is safe to call
    // unconditionally on level start - it either starts fresh or defers to the restore, with no branching at the caller.
    if (Restore.Awaits(GraphPath))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("ActivateQuestlineGraph: '%s' is pending a save restore this level load - skipping fresh activation; the restore reconstructs it."),
            *Graph->GetName());
        return;
    }
    
    // Cycle break - if this graph is already inside an in-flight activation cascade, skip to prevent the loop.
    // Catches both direct self-reference (Start Questline node in graph X targeting X) and indirect cycles
    // (A → B → A or longer). The set is keyed by soft path so it stays valid across async-load boundaries.
    if (ActivatingGraphPaths.Contains(GraphPath))
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("ActivateQuestlineGraph: cycle detected - graph '%s' is already inside an activation cascade. ")
            TEXT("Skipping to break the loop. Likely a self-referencing Start Questline node or a multi-graph cycle (e.g., A→B→A)."),
            *Graph->GetName());
        return;
    }

    // Replay of a questline that has already run: clear the per-run mirrors on the asset identity before it
    // runs again so gates wired from it re-gate honestly. Inner nodes need no explicit walk - each resets itself as the
    // inward cascade reaches it, exactly as ActivateNodeByTag does. The append-only Started and Completed anchors are
    // never touched; only the clearable projection. ResetQuestRunState no-ops on a Live quest as a second guard.
    if (bAlreadyStarted && bPublishedReplay)
    {
        const uint64 Generation = GetRunGeneration(Graph);
        ResetQuestRunState(QuestlineTag);
        if (Generation != GetRunGeneration(Graph) || Session != GetSessionGeneration()) return;
        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("[Resettable] ActivateQuestlineGraph: '%s' replaying - cleared run-state mirrors on the asset identity."),
            *Graph->GetName());
    }

    ActivatingGraphPaths.Add(GraphPath);
    ON_SCOPE_EXIT { ActivatingGraphPaths.Remove(GraphPath); };

    // Registration can call author code synchronously. Capture the expected generation before it does.
    FQuestRunToken Expected = CaptureRun(Graph);
    Expected.Session = Session;
    if (!Expected.Run) Expected.Run = FQuestlineRegistration::InitialRunGeneration;
    const FContinuation Operation{*this, Expected};
    RegisterQuestlineGraph(Graph);
    if (!Operation.IsCurrent() || !RegisteredQuestlines.Contains(Graph)) return;
    SessionRoots.Add(FSoftObjectPath(Graph));
    const FQuestlineRegistration& Registration = RegisteredQuestlines.FindChecked(Graph);
    const TArray<FName> EntryTags = Registration.EntryTags;
    const TArray<FName> EntryDeactivateTags = Registration.EntryDeactivateTags;

    // Asset-level activation publish on the questline's own tag channel. Symmetric with PublishGraphResolutions's
    // close-out publish. Payload carries the questline's identity + forwards Instigator / CustomData from the caller's
    // activation params so adopters can attribute "who started this questline." PrereqStatus is default-constructed:
    // asset-level activation doesn't have a prereq concept (gating lives on individual content nodes inside the graph).
    if (QuestSignalSubsystem)
    {
        if (QuestlineTag.IsValid())
        {
            FQuestEventPayload Payload;
            Payload.NodeInfo.QuestTag = QuestlineTag;
            Payload.Instigator = Params.Instigator;
            Payload.CustomData = Params.CustomData;
            QuestSignalSubsystem->PublishMessage<FQuestActivatedEvent>(
                QuestlineTag,
                FQuestActivatedEvent(QuestlineTag, Payload, FQuestPrereqStatus{}));
            if (!Operation.IsCurrent()) return;

            // Asset-level Started publish - parallel to the Activated above. For asset-level, scope entry IS the
            // Live transition (assets don't go through a giver gate), so Activated and Started fire together
            // here. Adopters who bind to OnStarted on the questline tag (triggers, mission-active UI, etc.) get
            // the asset-level Live signal alongside subscribers bound to OnActivated.
            QuestSignalSubsystem->PublishMessage<FQuestStartedEvent>(
                QuestlineTag,
                FQuestStartedEvent(QuestlineTag, Payload, nullptr));
            if (!Operation.IsCurrent()) return;

            // Clear a stale Deactivated before writing Live, mirroring what ActivateNodeByTag does for nodes: a
            // questline that was torn down and is being started again is re-entering, not resuming. Without this the
            // identity carries Live AND Deactivated at once, and the NEXT teardown takes SetQuestDeactivated's
            // inconsistent-state branch - which clears the facts but skips the FQuestDeactivatedEvent re-publish on
            // the grounds that subscribers already saw the transition. They saw the PREVIOUS run's. Anything driven
            // by the event rather than by polling the fact (the quest sidebar, for one) then never hears that the
            // questline ended, so its row survives every run after the first.
            if (WorldState)
            {
                RemoveStateFactAcrossPerspectives(QuestlineTag, EQuestStateLeaf::Deactivated);
                if (!Operation.IsCurrent()) return;
            }

            // Asset-level Live fact write - symmetric with PublishGraphResolutions's Completed fact write at
            // resolution. Persists past the transient publishes above so late subscribers reconstruct
            // Activated + Started via UQuestLifecycleObserver's catch-up. Uses AddStateFactAcrossPerspectives
            // (matching the close-out pattern) to handle alias forms; for top-level asset tags this is
            // effectively a single-tag write.
            AddStateFactAcrossPerspectives(QuestlineTag, EQuestStateLeaf::Live);
            if (!Operation.IsCurrent()) return;
            MarkQuestStarted(QuestlineTag);
            if (!Operation.IsCurrent()) return;

            // Asset-level ENTRY record - the registry twin of the Started anchor written just above. A questline
            // started on its own is entered exactly as a node is, at a time and by somebody, and until this existed
            // the registry had no row for it: every other RecordEntry call site passes a NODE's contextual tag, so
            // "when was this questline entered" had no answer and a Leaf_Entry prereq on a questline tag could never
            // satisfy.
            //
            // *** THIS IS WHAT ORDERS SEPARATELY-STARTED QUESTLINES. *** FQuestOrdering reads its keys where two tags
            // DIVERGE, and for content in two different assets that point is the two asset identity tags - so an
            // identity with no row has no arrival to compare and falls through to its own name. QL_Shortcut sorted
            // above QuickStart.Chapter_9 on the 'L' in "QL_", whatever order the player actually saw.
            //
            // Recorded BEFORE the entry-tag loop below, so a questline's own arrival precedes its content's - which is
            // the causal truth and keeps the sequence monotonic down the hierarchy. A restore does not reach here
            // (Restore.Pending skips this whole function and the snapshot carries the rows), so there is no
            // double-record and the restored arrival is the original one.
            //
            // SourceQuestTag carries the launching node when a Start Questline node did it, and is invalid for an
            // external start - the same distinction it draws for nodes. ExternalAPI rather than InitialEntry or
            // ChainCascade: no entry tag fired and no outcome routed here. From the target graph's perspective the
            // start came from outside it, whichever side of the API boundary the caller sat on.
            if (QuestStateSubsystem)
            {
                QuestStateSubsystem->RecordEntry(
                    QuestlineTag,
                    Params.OriginTag,
                    FGameplayTag(),
                    QuestNow(),
                    EQuestActivationProvenance::ExternalAPI,
                    Params,
                    NAME_None,
                    Params.OriginatingEventID);
            }
        }
        else
        {
            UE_LOG(LogSimpleQuestActivation, Warning,
                TEXT("ActivateQuestlineGraph: '%s' - no compiled identity tag for questline ID '%s'; recompile the asset if that is "
                     "unexpected. Asset-level Activated publish skipped; adopters bound on the questline tag won't receive a start signal."),
                *Graph->GetName(),
                *Graph->GetEffectiveID());
        }
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("ActivateQuestlineGraph: '%s' - firing %d entry tag(s) (CustomData %s, Instigator %s)"),
        *Graph->GetName(),
        EntryTags.Num(),
        Params.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"),
        Params.Instigator.IsValid() ? *Params.Instigator->GetName() : TEXT("null"));

    if (!Operation.Deactivate(EntryDeactivateTags)) return;
    Operation.Visit(EntryTags, [&](FName EntryTagName)
    {
        FQuestObjectiveRuntimeContext Context;
        Context.IncomingParams = Params;
        ActivateWithContext(EntryTagName, EQuestActivationProvenance::InitialEntry, MoveTemp(Context));
    });
}

UQuestlineGraph* UQuestManagerSubsystem::GetRunRoot(const UQuestNodeBase& Node) const
{
    const FRegisteredNodeOwner* Owner = RegisteredNodeOwners.Find(&Node);
    return Owner ? Owner->RunRoot.Get() : nullptr;
}

uint64 UQuestManagerSubsystem::GetRunGeneration(UQuestlineGraph* Root) const
{
    const FQuestlineRegistration* Registered = Root ? RegisteredQuestlines.Find(Root) : nullptr;
    return Registered ? Registered->RunGeneration : 0;
}

FQuestRunToken UQuestManagerSubsystem::CaptureRun(UQuestlineGraph* Root, UQuestNodeBase* ActiveNode) const
{
    FQuestRunToken Token;
    Token.Root = Root;
    Token.Run = GetRunGeneration(Root);
    Token.Session = GetSessionGeneration();
    Token.Issuer = const_cast<UQuestManagerSubsystem*>(this);
    Token.Node = ActiveNode;
    Token.Activation = ActiveNode ? ActiveNode->ActivationSerial : 0;
    return Token;
}

bool UQuestManagerSubsystem::IsCurrentRun(const FQuestRunToken& Token) const
{
    return Token.Issuer.Get() == this && (Token.Session == GetSessionGeneration()
        && !Token.Root.IsStale() && Token.Run == GetRunGeneration(Token.Root.Get())
        && !Token.Node.IsStale() && (!Token.Node.IsValid() || Token.Node->ActivationSerial == Token.Activation));
}

FGuid UQuestManagerSubsystem::GetNodeSaveKey(const UQuestNodeBase& Node) const
{
    const FRegisteredNodeOwner* Owner = RegisteredNodeOwners.Find(&Node);
    return Owner ? MakeNodeSaveKey(Owner->SaveRoot, Node.GetQuestGuid()) : Node.GetQuestGuid();
}

// Independent C++ readers need placement identity and activity, even when
// there is no full save in progress. Selection and whole-snapshot validation
// belong to the writer, after this common enumeration.
bool UQuestManagerSubsystem::CollectPlacementWork(FCaptureWork& WorkSet) const
{
    for (const auto& Pair : LoadedNodeInstances)
    {
        const auto* Node = Pair.Value.Get();
        if (!Node) continue;
        const FGameplayTag Tag = Node->GetContextualTag();
        const auto* Step = Cast<UQuestStep>(Node);
        const bool Live = Step && Tag.IsValid() && HasPlacementFact(Tag, EQuestStateLeaf::Live);
        const bool Offered = Tag.IsValid() && HasPlacementFact(Tag, EQuestStateLeaf::PendingGiver);
        const bool Pending = Node->IsAwaitingPrerequisite();
        const bool Completing = Tag.IsValid() && DeferredCompletions.Contains(Tag);
        const auto* Owner = RegisteredNodeOwners.Find(Node);
        // A reversible flag is itself a restore obligation. Its owner may be a warmed listener
        // without any active objective, pending operation or entry in SessionRoots.
        const bool HasFlags = Owner && (Owner->bBlocked || Owner->bDeactivated);
        const bool HasWork = Live || Offered || Pending || Completing;
        if (!HasWork && !HasFlags) continue;
        const auto Key = GetNodeSaveKey(*Node);
        if (!Owner || !Key.IsValid() || WorkSet.Contains(Key))
        {
            UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Cannot identify active placement %s (%s)."), *Pair.Key.ToString(), *Key.ToString());
            return false;
        }
        auto& Work = WorkSet.Add(Key);
        Work.Root = Owner->SaveRoot;
        Work.Placement = Node->GetQuestGuid();
        Work.Route = Pair.Key;
        Work.NodeClass = FSoftClassPath(Node->GetClass());
        if (Step) Work.ObjectiveClass = FSoftClassPath(Step->GetQuestObjective().ToSoftObjectPath().ToString());
        // Dormant owners carry only their identity. Never replay input from a retired activation.
        if (!HasWork) continue;
        Work.Input = Live && Step ? Step->GetReceivedRuntimeContext() : Node->PendingActivationContext;
        Work.Instigator = Work.Input.IncomingParams.Instigator.Get();
        Work.Input.IncomingParams.Instigator.Reset();
        Work.bGiverGated = Node->IsGiverGated();
        Work.bLive = Live;
        Work.bOffered = Offered;
        Work.bWaiting = Pending;
        Work.bCompleting = Completing;
    }
    return true;
}

bool UQuestManagerSubsystem::CaptureObligations(FSimpleQuestSaveSnapshot& Out, TArray<FCounterRead>& Counters) const
{
    // Initial registration includes passive graphs. New Game may also have reinstalled
    // listeners inherited from the old environment. Promote them on first use.
    FPlacementContributions Contributions;
    TSet<FSoftObjectPath> Roots = KnownLoadedGraphPaths.Difference(EnvironmentPaths);
    Roots.Append(SessionRoots);
    if (!CollectPlacementWork(Out.RequiredPlacements)) return false;
    for (auto& [Key, Work] : Out.RequiredPlacements)
    {
        const auto* Node = LoadedNodeInstances.FindRef(Work.Route).Get();
        if (!Node) return false;
        const auto* Owner = RegisteredNodeOwners.Find(Node);
        if (!Owner) return false;
        Roots.Add(Work.Root);
        if (!Contributions.AddFlags({Node->GetContextualTag(), Node->GetAssetScopedAliasTags(), Node->GetLinkedInnerIdentityTag()},
            Key, Owner->bBlocked, Owner->bDeactivated)) return false;
        if (Owner->bBlocked) Out.BlockedPlacements.Add(Key);
        if (Owner->bDeactivated) Out.DeactivatedPlacements.Add(Key);
        if (!Work.bLive || Work.bCompleting) continue;
        const auto* Step = Cast<UQuestStep>(Node);
        const auto* Objective = Step ? Step->GetLiveObjective() : nullptr;
        if (!Objective) return false;
        if (const auto* Counter = Cast<UCountingQuestObjective>(Objective)) Counters.Emplace(Counter);
        const EQuestProgressPolicy Policy = Objective->GetProgressPolicy();
        if (Policy == EQuestProgressPolicy::BlockCapture) return false;
        Work.bRequiresProgress = Policy == EQuestProgressPolicy::Required;
    }
    if (const auto Error = Contributions.Check(Out, Out.WorldFacts); !Error.IsEmpty())
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Cannot capture: %s"), *Error);
        return false;
    }
    // The virtual contract chooses the roots. Only live obligations restrict that choice.
    CapturePaths = MoveTemp(Roots);
    const TGuardValue<bool> CaptureScope(bSelectingSnapshot, true);
    const TSet<FSoftObjectPath> Selected = GetKnownLoadedGraphPaths();
    for (const auto& Required : Out.RequiredPlacements)
        if (!Selected.Contains(Required.Value.Root)) return false;
    Out.ActiveGraphs = Selected.Array();
    Out.ActiveGraphs.Sort([](const FSoftObjectPath& A, const FSoftObjectPath& B){ return A.ToString() < B.ToString(); });
    return true;
}

bool UQuestManagerSubsystem::ValidateObligations(const UQuestlineGraph& Definition, const FSoftObjectPath& Path)
{
    const FSoftObjectPath Current(&Definition);
    if (!Restore.Bindings.Bind(Current, Path))
    {
        Restore.Failed.Add(Path);
        Restore.Failure = TEXT("Multiple saved roots resolve to ") + Current.ToString();
        return false;
    }
    if (Restore.Validated.Contains(Path)) return !Restore.Failed.Contains(Path);
    auto Fail = [&](FGuid Key, const TCHAR* Reason)
    {
        Restore.Failed.Add(Path);
        Restore.Failure = FString::Printf(TEXT("%s in %s, placement %s"), Reason, *Path.ToString(), *Key.ToString());
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("%s"), *Restore.Failure);
        return false;
    };

    FQuestDefinitionIndex Index;
    if (const auto Error = Index.Check(Definition, Path, Restore.Required, Restore.LegacySteps); !Error.IsEmpty())
        return Fail({}, *Error);
    // Manual requests can include a linked asset that has no standalone saved run.
    // Validate its definition, but only the snapshot's roots own its fact counts.
    if (Restore.bExactPlacements && !Restore.Roots.Contains(Path))
    {
        for (const auto& Item : Restore.Required)
            if (Item.Value.Root == Path) return Fail(Item.Key, TEXT("Missing saved root"));
        return true;
    }
    const auto& ByPlacement = Index.Nodes;
    FPlacementContributions Contributions;
    // Seed the full domain even when a save lost the final owner of a live fact.
    if (Restore.Schema >= 3)
    {
        for (const auto& Pair : Definition.GetCompiledNodes())
        {
            if (!Pair.Value || !Pair.Value->IsStepNode()) continue;
            const auto Tag = FGameplayTag::RequestGameplayTag(Pair.Key, false);
            if (!Tag.IsValid()) continue;
            for (auto Leaf : {EQuestStateLeaf::Live, EQuestStateLeaf::PendingGiver})
            {
                const auto Fact = FQuestTagComposer::ResolveStateFactTag(Tag, Leaf);
                if (Fact.IsValid())
                {
                    Contributions.Counts.FindOrAdd(Fact);
                    Contributions.Exact.Add(Fact);
                }
            }
        }
    }
    for (const auto& Item : Restore.Required)
    {
        const auto& Saved = Item.Value;
        if (Saved.Root != Path) continue;
        const auto View = Index.View(Item.Key);
        if (Saved.bRequiresProgress && !Restore.Objectives.Contains(Item.Key))
            return Fail(Item.Key, TEXT("Missing required objective progress"));
        if ((Saved.bWaiting && !Restore.Activations.Contains(Item.Key)) ||
            (Saved.bCompleting && !Restore.Completions.Contains(Item.Key)))
            return Fail(Item.Key, TEXT("Missing pending work"));
        if (Restore.Schema >= 3 && !Contributions.AddFlags(View, Item.Key,
            Restore.BlockedPlacements.Contains(Item.Key), Restore.DeactivatedPlacements.Contains(Item.Key)))
            return Fail(Item.Key, TEXT("Missing placement state fact"));
        if (!Contributions.AddLifecycle(View, Item.Key, Saved))
            return Fail(Item.Key, TEXT("Invalid saved lifecycle"));
    }
    for (const auto& [Fact, Count] : Contributions.Counts)
    {
        const int32 Required = Count + Restore.Contributions.FindRef(Fact);
        // A previous manual attachment may already have finished a placement.
        const int32 Actual = Restore.Bindings.SavedFacts.FindRef(Fact);
        if (Required > Actual)
            return Fail(Contributions.Sources.FindRef(Fact), *FString::Printf(TEXT("%s needs %d contributions, found %d"),
                *Fact.ToString(), Required, Actual));
    }
    for (const auto& Pair : ByPlacement)
    {
        if (!Restore.LegacySteps.Contains(Pair.Key)) continue;
        Restore.LegacySteps.Remove(Pair.Key);
    }
    for (const auto& Pair : Contributions.Counts) Restore.Contributions.FindOrAdd(Pair.Key) += Pair.Value;
    Restore.ExactContributions.Append(Contributions.Exact);
    Restore.Validated.Add(Path);
    if (Restore.bExactPlacements && Restore.Validated.Num() == Restore.Roots.Num())
    {
        for (const auto& Pair : Restore.Contributions)
        {
            if (Restore.ExactContributions.Contains(Pair.Key) && Restore.Bindings.SavedFacts.FindRef(Pair.Key) != Pair.Value)
                return Fail({}, *FString::Printf(TEXT("Unowned contribution to %s"), *Pair.Key.ToString()));
        }
    }
    if (Restore.Failed.IsEmpty()) Restore.Failure.Reset();
    return true;
}

FString UQuestManagerSubsystem::GetRestoreFailure() const
{
    if (QuestStateSubsystem && QuestStateSubsystem->bApplyingSnapshot) return {};
    if (!RejectedSnapshot.IsEmpty()) return RejectedSnapshot;
    if (!Restore.Failure.IsEmpty()) return Restore.Failure;
    if (!Restore.Failed.IsEmpty())
        return TEXT("Could not restore questline ") + Restore.Failed.CreateConstIterator()->ToString();
    if (Restore.IsBusy() || bRestoreArmed) return {};
    auto Unclaimed = [](const auto& Records)
    {
        return TEXT("Missing saved placement ") + Records.CreateConstIterator().Key().ToString();
    };
    for (const auto& Pair : Restore.Required)
        if (!Restore.Applied.Contains(Pair.Value.Root)) return TEXT("Unclaimed placement ") + Pair.Key.ToString();
    if (!Restore.LegacySteps.IsEmpty()) return Unclaimed(Restore.LegacySteps);
    if (!Restore.Activations.IsEmpty()) return Unclaimed(Restore.Activations);
    if (!Restore.Queues.IsEmpty()) return Unclaimed(Restore.Queues);
    if (!Restore.Completions.IsEmpty()) return Unclaimed(Restore.Completions);
    if (!Restore.Objectives.IsEmpty()) return Unclaimed(Restore.Objectives);
    return {};
}

void UQuestManagerSubsystem::RestoreQuestlineFromSavePath(UQuestlineGraph* Graph, const FSoftObjectPath& SavedPath)
{
    if (Restore.Applied.Contains(SavedPath) || Restore.Applying.Contains(SavedPath)) return;
    const uint64 Operation = GetSessionGeneration();
    Restore.Applying.Add(SavedPath);
    ON_SCOPE_EXIT { if (Operation == GetSessionGeneration()) Restore.Applying.Remove(SavedPath); };
    if (Restore.Validated.Contains(SavedPath) && Restore.Failed.Contains(SavedPath)) return;
    Restore.Failed.Remove(SavedPath);
    if (!ValidateObligations(*Graph, SavedPath)) return;
    const uint64 Session = GetSessionGeneration();
    SessionRoots.Add(FSoftObjectPath(Graph));
    RestoreQuestlineGraph(Graph);
    if (Session == GetSessionGeneration() && !Restore.Failed.Contains(SavedPath) && RegisteredQuestlines.Contains(Graph))
    {
        Restore.Applied.Add(SavedPath);
    }
    if (Session == GetSessionGeneration() && !RegisteredQuestlines.Contains(Graph))
    {
        Restore.Failed.Add(SavedPath);
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Cannot register saved questline '%s'."), *SavedPath.ToString());
    }
}

bool UQuestManagerSubsystem::HasLegacyState(FGuid PlacementGuid) const
{
    return PlacementGuid.IsValid() && (Restore.Activations.Contains(PlacementGuid) || Restore.Objectives.Contains(PlacementGuid));
}

void UQuestManagerSubsystem::IndexLegacySaveOwners(const UQuestlineGraph& Graph, const FSoftObjectPath& Path,
    TMap<FGuid, FSoftObjectPath>& Owners) const
{
    for (const auto& Pair : Graph.GetCompiledNodes())
    {
        if (!Pair.Value || !HasLegacyState(Pair.Value->GetQuestGuid())) continue;
        const FGuid Guid = Pair.Value->GetQuestGuid();
        FSoftObjectPath& Owner = Owners.FindOrAdd(Guid, Path);
        if (!Owner.IsNull() && Owner != Path)
        {
            UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Legacy quest save entry '%s' names multiple questlines and cannot be restored safely."), *Guid.ToString());
            Owner.Reset();
        }
    }
}

void UQuestManagerSubsystem::RestoreQuestlineGraph(UQuestlineGraph* Graph)
{
    if (!Graph) return;
    const FQuestStateChange Updating(this);

    const uint64 Generation = GetSessionGeneration();
    const FSoftObjectPath SavedPath = Restore.Bindings.SourceFor(FSoftObjectPath(Graph));
    if (!Restore.bIndexed && Algo::AnyOf(Graph->GetCompiledNodes(), [this](const auto& Pair)
        { return Pair.Value && HasLegacyState(Pair.Value->GetQuestGuid()); }))
    {
        // Manual restore also knows the full snapshot. Resolve legacy claims before handing any of them to the first graph.
        TMap<FGuid, FSoftObjectPath> Owners;
        const TArray<FSoftObjectPath> RootPaths = Restore.Roots;
        for (const FSoftObjectPath& RootPath : RootPaths)
        {
            if (!Restore.Failed.IsEmpty()) break;
            const auto* Root = RootPath == SavedPath ? Graph : TSoftObjectPtr<UQuestlineGraph>(RootPath).LoadSynchronous();
            if (Generation != GetSessionGeneration()) return;
            if (!Root)
            {
                UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Cannot confirm legacy save ownership while '%s' is unavailable."), *RootPath.ToString());
                Owners.Reset();
                break;
            }
            IndexLegacySaveOwners(*Root, RootPath, Owners);
        }
        for (const auto& Pair : Owners)
        {
            if (!Pair.Value.IsNull()) continue;
            Restore.Failure = TEXT("Ambiguous legacy placement ") + Pair.Key.ToString() + TEXT(" in ") + SavedPath.ToString();
            Restore.Failed.Add(SavedPath);
        }
        Restore.LegacyOwners = MoveTemp(Owners);
        Restore.bIndexed = true;
    }
    RegisterQuestlineGraph(Graph);
    if (Generation != GetSessionGeneration()) return;
    const FQuestRunToken Run = CaptureRun(Graph);
    const FQuestlineRegistration* Registration = RegisteredQuestlines.Find(Graph);
    if (!Registration) return;
    const TArray<FName> NodeKeys = Registration->NodeKeys;
    // Adopt the saved contributions before running user callbacks. WorldState
    // already contains their aggregate, so do not publish another AddFact.
    bool OwnsActiveStep = false;
    for (const FName Key : NodeKeys)
    {
        auto* Node = LoadedNodeInstances.FindRef(Key).Get();
        auto* Owner = RegisteredNodeOwners.Find(Node);
        if (!Node || !Owner) continue;
        const auto Address = MakeNodeSaveKey(SavedPath,Node->GetQuestGuid());
        const auto* Work = Restore.Required.Find(Address);
        Owner->bBlocked = Restore.Schema >= 3 ? Restore.BlockedPlacements.Contains(Address) :
            FQuestLifecycleQuery::IsBlocked(WorldState, Node->GetContextualTag());
        Owner->bDeactivated = Restore.Schema >= 3 ? Restore.DeactivatedPlacements.Contains(Address) :
            FQuestLifecycleQuery::IsDeactivated(WorldState, Node->GetContextualTag());
        if (Work && Restore.Schema >= 3)
        {
            Node->bWasGiverGated = Work->bGiverGated;
            Node->PendingActivationContext = Work->Input;
            auto* Actor = Work->Instigator.Get();
            Node->PendingActivationContext.IncomingParams.Instigator = Actor && Actor->GetWorld() == GetWorld() ? Actor : nullptr;
        }
        const auto Tag = Node->GetContextualTag();
        Owner->bOffered = Restore.bExactPlacements ? Work && Work->bOffered : FQuestLifecycleQuery::IsPendingGiver(WorldState,Tag);
        Owner->bLive = Node->IsStepNode() && (Restore.bExactPlacements ? Work && Work->bLive : FQuestLifecycleQuery::IsLive(WorldState,Tag));
        OwnsActiveStep |= Node->IsStepNode() && (Owner->bOffered || Owner->bLive);
    }
    for (const FName NodeKey : NodeKeys)
    {
        const auto* Container = Cast<UQuest>(LoadedNodeInstances.FindRef(NodeKey).Get());
        if (!Container) continue;
        if (auto* Owner = RegisteredNodeOwners.Find(Container))
            Owner->bLive = HasActiveInnerStep(*Container);
    }
    auto& Root = RegisteredQuestlines.FindChecked(Graph);
    if (const int32* Count = Restore.Bindings.StandaloneLive.Find(Root.Identity))
        Root.bLive = *Count > 0;
    else
        Root.bLive = OwnsActiveStep || (Restore.Roots.Contains(SavedPath) && FQuestLifecycleQuery::IsLive(WorldState, Root.Identity));

    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;

    if (StateSubsystem && SavedPath != FSoftObjectPath(Graph))
    {
        // Use the saved asset path for lookups through a redirect, then keep future events under the live root.
        for (FName Key : NodeKeys)
        {
            const UPrereqGateNode* Gate = Cast<UPrereqGateNode>(LoadedNodeInstances.FindRef(Key));
            if (!Gate || !Gate->GetQuestGuid().IsValid()) continue;
            FSimpleQuestGateForwardHistory History;
            if (StateSubsystem->GateForwardHistory.RemoveAndCopyValue(MakeNodeSaveKey(SavedPath, Gate->GetQuestGuid()), History))
            {
                StateSubsystem->GateForwardHistory.FindOrAdd(GetNodeSaveKey(*Gate)).ForwardedEvents.Append(History.ForwardedEvents);
            }
        }
    }

    int32 RestoredCount = 0;
    int32 RearmedCount = 0;
    for (FName Key : NodeKeys)
    {
        UQuestNodeBase* Node = LoadedNodeInstances.FindRef(Key);
        if (!Node) continue;

        // Re-arm a prereq-deferred activation - keyed by QuestContentGuid so it covers TAG-LESS utility nodes (a Prereq
        // Gate defers with an invalid contextual tag) as well as content nodes. Restore the pending context, then replay
        // Activate: it re-evaluates the prereq against the restored facts and re-defers (or fires if already satisfied).
        // Activate takes the node's contextual tag - valid for content, invalid-but-harmless for a gate (it just forwards).
        const FGuid NodeGuid = Node->GetQuestGuid();
        const FGuid ScopedKey = MakeNodeSaveKey(SavedPath, NodeGuid);
        const bool bOwnsLegacyKey = !SavedPath.IsNull() && Restore.LegacyOwners.FindRef(NodeGuid) == SavedPath;
        const FGuid DeferredKey = FindSavedNodeKey(Restore.Activations, NodeGuid, ScopedKey, bOwnsLegacyKey);
        if (DeferredKey.IsValid())
        {
            if (const FQuestObjectiveRuntimeContext* DeferredCtx = Restore.Activations.Find(DeferredKey))
            {
                Node->PendingActivationContext = *DeferredCtx;
                if (Node->QueuesActivations())
                {
                    FSimpleQuestDeferredEntryQueue Queue;
                    if (Restore.Queues.RemoveAndCopyValue(DeferredKey, Queue))
                        Node->PendingEntryActivations = MoveTemp(Queue.Activations);
                    else
                        Node->PendingEntryActivations = {*DeferredCtx};
                }
                Restore.Activations.Remove(DeferredKey);
                Node->Activate(Node->GetContextualTag());
                if (!IsCurrentRun(Run)) return;
                ++RearmedCount;
                UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - re-armed deferred activation for '%s'"),
                    *Graph->GetName(),
                    Node->GetContextualTag().IsValid() ? *Node->GetContextualTag().ToString() : *NodeGuid.ToString(EGuidFormats::Short));
                continue;
            }
        }

        // Rebuild the live objective on Steps the restored WorldState marks Live.
        const auto OfferTag = Node->GetContextualTag();
        if (OfferTag.IsValid() && HasPlacementFact(OfferTag,EQuestStateLeaf::PendingGiver))
        {
            Node->bWasGiverGated = true;
            ++Node->ActivationSerial;
            ObserveOffer(*Node, OfferTag);
            if (!IsCurrentRun(Run)) return;
            continue;
        }

        UQuestStep* Step = Cast<UQuestStep>(Node);
        if (!Step) continue;   // Only Steps own a live objective; container Live derives from inner Step state.

        const FGameplayTag NodeTag = Node->GetContextualTag();
        if (!NodeTag.IsValid()) continue;

        const FGameplayTag LiveFact = FQuestTagComposer::ResolveStateFactTag(NodeTag, EQuestStateLeaf::Live);
        if (!LiveFact.IsValid() || !HasPlacementFact(NodeTag,EQuestStateLeaf::Live)) continue;

        // Resolve legacy history only for old formats. V3 never infers input from a tag.
        FQuestObjectiveRuntimeContext Input = Node->PendingActivationContext;
        if (Restore.Schema < 3 && StateSubsystem)
        {
            const auto Entry = StateSubsystem->GetLatestEntry(NodeTag);
            Input.IncomingParams = Entry.ActivationParamsSnapshot;
            auto* Actor = Entry.InstigatorRef.Get();
            Input.IncomingParams.Instigator = Actor && Actor->GetWorld() == GetWorld() ? Actor : nullptr;
            Input.IncomingOutcomeTag = Entry.IncomingOutcomeTag;
        }
        Input.Provenance = EQuestActivationProvenance::Restored;
        FSimpleQuestDeferredCompletionState DeferredCompletion;
        if (Restore.Completions.RemoveAndCopyValue(ScopedKey, DeferredCompletion))
        {
            Step->ReceivedRuntimeContext = Input;
            RestoreDeferredCompletion(*Step, MoveTemp(DeferredCompletion));
            if (!IsCurrentRun(Run)) return;
            continue;
        }
        if (DeferredCompletions.Contains(NodeTag)) continue;

        if (Step->GetLiveObjective())
        {
            UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("RestoreQuestlineGraph: '%s' - Step '%s' already has a live objective; skipping"),
                *Graph->GetName(), *NodeTag.ToString());
            continue;
        }

        const bool bSameActivation = Step->RestoreObjectiveRuntime(Input, NodeTag);
        if (!IsCurrentRun(Run)) return;
        if (!bSameActivation)
        {
            // The callback replaced this activation in-place. Its successor owns its own progress.
            Restore.Objectives.Remove(FindSavedNodeKey(Restore.Objectives, NodeGuid, ScopedKey, bOwnsLegacyKey));
            continue;
        }
        UQuestObjective* Objective = Step->GetLiveObjective();
        if (!Objective || Objective->HasCompleted())
        {
            if (WorldState->HasFact(LiveFact) && !DeferredCompletions.Contains(NodeTag))
            {
                Restore.Failed.Add(SavedPath);
                UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Cannot restore live objective '%s' in '%s'."), *NodeTag.ToString(), *SavedPath.ToString());
            }
            continue;
        }

        const FGuid ObjectiveKey = FindSavedNodeKey(Restore.Objectives, NodeGuid, ScopedKey, bOwnsLegacyKey);
        FSimpleQuestObjectiveSaveState ObjectiveState;
        const auto* Progress = Restore.Objectives.Find(ObjectiveKey);
        if ((Progress && !Objective->AcceptsProgress(*Progress)) ||
            (Restore.Schema >= 3 && !Progress && Objective->GetProgressPolicy() == EQuestProgressPolicy::Required))
        {
            Restore.Failed.Add(SavedPath);
            Restore.Failure = TEXT("Incompatible progress for ") + NodeTag.ToString();
            return;
        }
        if (ObjectiveKey.IsValid() && Restore.Objectives.RemoveAndCopyValue(ObjectiveKey, ObjectiveState))
        {
            const auto Activation = CaptureRun(Graph, Step);
            Objective->Deliver(UQuestObjective::FDeliveryKey{}, ObjectiveState);
            if (!IsCurrentRun(Run)) return;
            if (!IsCurrentRun(Activation) || Objective->HasCompleted()) continue;
        }

        WireStepTriggerSubscriptions(Step);
        if (!IsCurrentRun(Run)) return;
        ++RestoredCount;

        UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - restored live objective for Step '%s'"),
            *Graph->GetName(), *NodeTag.ToString());
    }
    TryFireAllDeferredCompletions();

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - reconstituted %d live objective(s), re-armed %d deferred activation(s)"),
        *Graph->GetName(), RestoredCount, RearmedCount);
}

void UQuestManagerSubsystem::RestorePendingGraphs()
{
    if (!AllowsReplacement()) return;
    const TArray<FSoftObjectPath> Paths = ConsumePendingRestoreGraphs();
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestorePendingGraphs: restoring %d stashed graph(s)."), Paths.Num());
    if (Paths.IsEmpty()) return;
    Restore.bBatchInFlight = true;

    struct FRestoreBatch
    {
        TArray<TPair<FSoftObjectPath, TStrongObjectPtr<UQuestlineGraph>>> Assets;
        int32 Remaining = 0;
    };
    const auto Batch = MakeShared<FRestoreBatch>();
    Batch->Remaining = Paths.Num();
    const uint64 Generation = GetSessionGeneration();

    for (const FSoftObjectPath& Path : Paths)
    {
        LoadGraphForSession(Generation, TSoftObjectPtr<UQuestlineGraph>(Path),
            [this, Path, Batch, Generation](UQuestlineGraph* Graph)
            {
                if (Graph) Batch->Assets.Emplace(Path, TStrongObjectPtr<UQuestlineGraph>(Graph));
                else
                {
                    Restore.Failed.Add(Path);
                    Restore.Failure = TEXT("Missing questline ") + Path.ToString();
                    UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Could not restore questline '%s'."), *Path.ToString());
                }
                if (--Batch->Remaining != 0) return;

                // Manual and batched restores share the index of the entire snapshot. A later
            // batch contains only outstanding roots and cannot establish unique ownership.
            // Validate every root and all shared counts before the first objective is resumed.
            bool bValidBatch = true;
            for (const auto& Asset : Batch->Assets)
            {
                if (Generation != GetSessionGeneration()) return;
                if (!ValidateObligations(*Asset.Value.Get(), Asset.Key))
                {
                    bValidBatch = false;
                    break;
                }
            }
            if (!bValidBatch)
            {
                Restore.bBatchInFlight = false;
                return;
            }
            for (const auto& Asset : Batch->Assets)
                {
                    if (Generation != GetSessionGeneration()) return;
                    RestoreQuestlineFromSavePath(Asset.Value.Get(), Asset.Key);
                }
                if (Generation == GetSessionGeneration())
                {
                    Restore.bBatchInFlight = false;
                    TryFireAllDeferredCompletions();
                if (Generation == GetSessionGeneration()) FinishRestoringRoles();
                }
            });
    }
}

void UQuestManagerSubsystem::ArmRestoreOnNextLevelLoad()
{
    if (bRestoreArmed) return;   // idempotent - a second Apply(true) before a load re-uses the existing arm
    bRestoreArmed = true;
    ArmedFromWorld = GetGameInstance() ? GetGameInstance()->GetWorld() : nullptr;
    PostWorldInitHandle = FWorldDelegates::OnPostWorldInitialization.AddUObject(this, &UQuestManagerSubsystem::HandleWorldInitForRestore);
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("ArmRestoreOnNextLevelLoad: armed - pending restore flushes when the next game world initializes."));
}

void UQuestManagerSubsystem::DisarmRestoreOnNextLevelLoad()
{
    if (PostWorldInitHandle.IsValid())
    {
        FWorldDelegates::OnPostWorldInitialization.Remove(PostWorldInitHandle);
        PostWorldInitHandle.Reset();
    }
    bRestoreArmed = false;
    ArmedFromWorld = nullptr;
}

void UQuestManagerSubsystem::HandleWorldInitForRestore(UWorld* World, const UWorld::InitializationValues IVS)
{
    if (!bRestoreArmed || !World) return;

    // Target the GAME/PIE world only (skip editor/preview/inactive), and skip the world we armed IN - its init already
    // fired before we armed, so the next fresh game-world init is the OpenLevel target.
    if (World->WorldType != EWorldType::Game && World->WorldType != EWorldType::PIE) return;
    if (World == ArmedFromWorld.Get() || World->GetGameInstance() != GetGameInstance()) return;

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleWorldInitForRestore: target world '%s' initialized - flushing pending restore next tick."),
        *World->GetName());

    DisarmRestoreOnNextLevelLoad();   // one-shot

    // Defer one tick so the loaded world is fully current before objectives rebuild in it - a hot-loaded graph would
    // otherwise restore synchronously during world init, before the game instance's world pointer settles.
    FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this,
        [this, Generation = GetSessionGeneration(), Target = TWeakObjectPtr<UWorld>(World)](float)
        {
            if (Generation == GetSessionGeneration() && Target.IsValid() && Target.Get() == GetWorld()) RestorePendingGraphs();
            return false;
        }));
}

const UQuestManagerSubsystem::FCaptureWork& UQuestManagerSubsystem::CaptureWorkOrBuild(FCaptureWork& Standalone) const
{
    if (ActiveCaptureWork) return *ActiveCaptureWork;
    if (!CollectPlacementWork(Standalone)) Standalone.Reset();
    return Standalone;
}

TMap<FGuid, FQuestObjectiveRuntimeContext> UQuestManagerSubsystem::CaptureDeferredActivations() const
{
    TMap<FGuid, FQuestObjectiveRuntimeContext> Out;
    FCaptureWork Standalone;
    for (const auto& [Key, Work] : CaptureWorkOrBuild(Standalone))
    {
        if (!Work.bWaiting) continue;
        if (const auto* Node = LoadedNodeInstances.FindRef(Work.Route).Get())
            Out.Add(Key, Node->PendingActivationContext);
    }
    return Out;
}

void UQuestManagerSubsystem::CaptureDeferredQuestState(FSimpleQuestSaveSnapshot& Snapshot) const
{
    Snapshot.DeferredEntryQueues.Reset();
    Snapshot.DeferredCompletions.Reset();
    FCaptureWork Standalone;
    for (const auto& [Key, Work] : CaptureWorkOrBuild(Standalone))
    {
        const auto* Node = LoadedNodeInstances.FindRef(Work.Route).Get();
        if (!Node) continue;
        if (Work.bWaiting && !Node->PendingEntryActivations.IsEmpty() && Snapshot.DeferredActivations.Contains(Key))
            Snapshot.DeferredEntryQueues.Add(Key).Activations = Node->PendingEntryActivations;
        if (!Work.bCompleting) continue;
        const auto* Step = Cast<UQuestStep>(Node);
        if (!Step) continue;
        const auto& Pending = DeferredCompletions.FindChecked(Step->GetContextualTag());
        auto& Saved = Snapshot.DeferredCompletions.Add(Key);
        Saved.OutcomeTag = Pending.OutcomeTag;
        Saved.PathIdentity = Pending.PathIdentity;
        Saved.ForwardParams = Step->GetCompletionForwardParams();
        Saved.CompletionContext = Step->GetCompletionContext();
        Saved.ForwardInstigator = Saved.ForwardParams.Instigator.Get();
        Saved.CompletionInstigator = Saved.CompletionContext.Instigator.Get();
        Saved.TriggeredActor = Saved.CompletionContext.TriggeredActor.Get();
        Saved.TriggerComponent = Saved.CompletionContext.OriginatingTriggerComponent.Get();
        Saved.ForwardParams.Instigator.Reset();
        Saved.CompletionContext.Instigator.Reset();
        Saved.CompletionContext.TriggeredActor = nullptr;
        Saved.CompletionContext.OriginatingTriggerComponent.Reset();
    }
}

bool UQuestManagerSubsystem::StageRestore(const FSimpleQuestSaveSnapshot& Snapshot, FQuestRestoreBindings Bindings)
{
    // Each invocation has its own destination, even if an override resets or
    // loads the world before calling Super. Only the surviving operation commits.
    const auto Session = GetSessionGeneration();
    FQuestRestoreOperation Draft;
    {
        TGuardValue<FQuestRestoreOperation*> Scope(RestoreDraft, &Draft);
        StashPendingRestore(Snapshot.ActiveGraphs, Snapshot.DeferredActivations, Snapshot.ObjectiveStates);
    }
    if (Session != GetSessionGeneration()) return false;
    DisarmRestoreOnNextLevelLoad();
    Restore = MoveTemp(Draft);
    Restore.Bindings = MoveTemp(Bindings);
    Restore.Schema = Snapshot.Version;
    Restore.Required = Snapshot.RequiredPlacements;
    Restore.BlockedPlacements = Snapshot.BlockedPlacements;
    Restore.DeactivatedPlacements = Snapshot.DeactivatedPlacements;
    Restore.bExactPlacements = Snapshot.Version >= 2;
    Restore.LegacySteps = Snapshot.RequiredSteps;
    Restore.Queues = Snapshot.DeferredEntryQueues;
    Restore.Completions = Snapshot.DeferredCompletions;
    if (Restore.Pending.IsEmpty()) FinishRestoringRoles();
    return Session == GetSessionGeneration();
}

TMap<FGuid, FSimpleQuestObjectiveSaveState> UQuestManagerSubsystem::CaptureObjectiveStates() const
{
    TMap<FGuid, FSimpleQuestObjectiveSaveState> Out;
    FCaptureWork Standalone;
    const uint64 Revision = StateRevision;
    for (const auto& [Key, Work] : CaptureWorkOrBuild(Standalone))
    {
        if (!Work.bLive) continue;
        auto* Step = Cast<UQuestStep>(LoadedNodeInstances.FindRef(Work.Route));
        auto* Objective = Step ? Step->GetLiveObjective() : nullptr;
        if (!Objective || Objective->HasCompleted()) continue;
        const auto State = Objective->CaptureObjectiveState();
        if (Revision != StateRevision) return {};
        if (State.bHasState && Objective->AcceptsProgress(State)) Out.Add(Key, State);
    }
    return Out;
}

FQuestEventPayload UQuestManagerSubsystem::AssembleEventContext(const UQuestNodeBase* Node, const FQuestObjectiveTriggerContext& InCompletionTrigger,
    const FQuestObjectiveActivationParams* AttemptParams) const
{
    FQuestEventPayload Context;
    Context.NodeInfo = Node->GetNodeInfo();
    Context.CompletionTrigger = InCompletionTrigger;

    // Forward the FQuestContextBase fields from the Step's merged activation context - without this, the
    // outbound payload arrives with empty Instigator / CustomData / OriginTag / OriginChain even when
    // ActivateQuest / GiveQuest / etc. passed populated Params. UQuestStep::ActivateInternal stamps the
    // merged context into ReceivedRuntimeContext before Super fires OnNodeStarted, so by the time this
    // helper runs on the publish path the data is ready to forward. Closes the read-from half of the
    // bidirectional adopter pipeline for attribution data.
    if (!AttemptParams)
    {
        if (const UQuestStep* Step = Cast<UQuestStep>(Node))
        {
            const auto& Runtime = Step->GetLiveObjective() ? Step->GetReceivedRuntimeContext() : Step->PendingActivationContext;
            AttemptParams = &Runtime.IncomingParams;
        }
        else
        {
            AttemptParams = &Node->PendingActivationContext.IncomingParams;
        }
    }
    static_cast<FQuestContextBase&>(Context) = *AttemptParams;

    // Completion / progress events attribute to whoever completed or advanced the node (the trigger), not who activated
    // it. Only those events pass a populated CompletionTrigger; activation-side events pass an empty one and keep the
    // activation attribution above. Lineage (Origin*) stays activation-sourced.
    if (Context.CompletionTrigger.TriggeredActor
        || Context.CompletionTrigger.Instigator.IsValid()
        || Context.CompletionTrigger.CustomData.IsValid()
        || Context.CompletionTrigger.CustomTag.IsValid())
    {
        Context.Instigator = Context.CompletionTrigger.Instigator;
        Context.CustomData = Context.CompletionTrigger.CustomData;
        Context.CustomTag  = Context.CompletionTrigger.CustomTag;
    }
    
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("AssembleEventContext: '%s' DisplayName='%s' CompletionContext=%s Instigator=%s CustomData=%s"),
        *Context.NodeInfo.QuestTag.ToString(),
        *Context.NodeInfo.DisplayName.ToString(),
        Context.CompletionTrigger.TriggeredActor ? TEXT("set") : TEXT("empty"),
        Context.Instigator.IsValid() ? *Context.Instigator->GetName() : TEXT("none"),
        Context.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"));

    return Context;
}

void UQuestManagerSubsystem::HandleOnNodeCompleted(UQuestNodeBase* Node, FGameplayTag OutcomeTag, FName PathIdentity)
{
    if (!Node || !GetRunRoot(*Node)) return;
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleOnNodeCompleted: '%s' outcome='%s' path='%s'"),
        *Node->GetContextualTag().ToString(),
        *OutcomeTag.ToString(),
        *PathIdentity.ToString());

    UQuestStep* Step = Cast<UQuestStep>(Node);
    // Anything other than Satisfied defers the chain. Indeterminate means a leaf's source is held - the completion is
    // real and its fact is written, but its consequences have not been released, so this step's chain waits with it.
    const auto IsSourceHeld = [this](FGameplayTag Source) { return IsQuestAdvancementHeld(Source); };
    if (Step
        && !Step->IsGiverGated()
        && Step->GetPrerequisiteGateMode() == EPrerequisiteGateMode::GatesCompletion
        && !Step->PrerequisiteExpression.IsAlways()
        && Step->PrerequisiteExpression.EvaluateWithHolds(WorldState, QuestStateSubsystem, IsSourceHeld) != EPrereqTriState::Satisfied)
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeCompleted: '%s' - prereqs unmet, deferring chain"), *Node->GetContextualTag().ToString());
        DeferChainToNextNodes(Step, OutcomeTag, PathIdentity);
        return;
    }

    ChainToNextNodes(Node, OutcomeTag, PathIdentity, MakeOriginatingEventID(Node));
}

FOriginatingEventID UQuestManagerSubsystem::MakeOriginatingEventID(const UQuestNodeBase* Node) const
{
    FOriginatingEventID Event;
    if (Node) Event.AuthoredNodeGuid = Node->GetAuthoredNodeGuid();
    Event.ResolutionTimestamp = QuestNow();
    Event.CompletionGuid = FGuid::NewGuid();
    return Event;
}

void UQuestManagerSubsystem::HandleOnNodeProgress(UQuestStep* Step, FQuestObjectiveTriggerContext ProgressData)
{
    if (!Step || !GetRunRoot(*Step)) return;
    if (!QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeProgress: '%s' - %d/%d"),
        *Step->GetContextualTag().ToString(),
        ProgressData.CurrentCount,
        ProgressData.RequiredCount);

    const auto Run = CaptureRun(GetRunRoot(*Step), Step);
    FQuestEventPayload Context = AssembleEventContext(Step, ProgressData);
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestProgressEvent(Step->GetContextualTag(), Context));
    if (!IsCurrentRun(Run)) return;

    // Trigger-side per-fire Response. Echoes the originating trigger fire's TriggerContext so UQuestTriggerComponent's
    // own-fire filter (TriggeredActor == GetOwner()) resolves. Empty ProgressData (objective called ReportProgress
    // outside a fire context) still publishes - adopters who care filter; those who don't pay only the publishing cost.
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerResponseEvent(Step->GetContextualTag(), EQuestTriggerResolution::Progress, ProgressData));
}

void UQuestManagerSubsystem::HandleOnNodeRefused(UQuestStep* Step, FGameplayTag RefusalReason, FQuestObjectiveTriggerContext TriggerContext)
{
    if (!Step || !GetRunRoot(*Step)) return;
    if (!QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeRefused: '%s' reason='%s' triggered='%s'"),
        *Step->GetContextualTag().ToString(),
        *RefusalReason.ToString(),
        TriggerContext.TriggeredActor ? *TriggerContext.TriggeredActor->GetName() : TEXT("(none)"));

    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerResponseEvent(
        Step->GetContextualTag(), EQuestTriggerResolution::Refused, FGameplayTag(), RefusalReason, TriggerContext));
}

void UQuestManagerSubsystem::HandleOnNodeTriggerDeactivation(UQuestStep* Step, FGameplayTag OutcomeTag, FQuestObjectiveTriggerContext FinalContext)
{
    if (!Step || !GetRunRoot(*Step)) return;
    if (!QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeTriggerDeactivation: '%s' outcome='%s'"),
        *Step->GetContextualTag().ToString(),
        *OutcomeTag.ToString());

    // Manual is the only reason that can reach this handler - Completed and Interrupted publish at their own
    // auto-publish sites in PublishQuestEndedEvent / SetQuestDeactivated. Hardcoded here rather than threaded
    // through the chain so the BP-callable's surface stays honest ("the manual way to do this").
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerDeactivatedEvent(
        Step->GetContextualTag(), EQuestTriggerEndReason::Manual, OutcomeTag, FinalContext));
}

void UQuestManagerSubsystem::HandleOnNodeTriggerSatisfied(UQuestStep* Step, FQuestObjectiveTriggerContext Context)
{
    if (!Step || !GetRunRoot(*Step)) return;
    if (!QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeTriggerSatisfied: '%s' satisfiedActor='%s'"),
        *Step->GetContextualTag().ToString(),
        Context.TriggeredActor ? *Context.TriggeredActor->GetName() : TEXT("null"));

    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerSatisfiedEvent(Step->GetContextualTag(), Context.TriggeredActor.Get(), Context));
}

void UQuestManagerSubsystem::WireStepTriggerSubscriptions(UQuestStep* Step)
{
    if (!Step || !QuestSignalSubsystem) return;

    const FGameplayTag StepTag = Step->GetContextualTag();
    if (!StepTag.IsValid()) return;

    UnwireStepTriggerSubscriptions(StepTag);
    FDelegateHandle Handle = QuestSignalSubsystem->SubscribeRawMessage<FQuestTriggerFiredEvent>(StepTag, this, &UQuestManagerSubsystem::CheckQuestObjectives);
    LiveStepTriggerHandles.Add(StepTag, Handle);

    if (!Step->GetTargetClasses().IsEmpty())
    {
        for (const TSoftClassPtr<AActor>& SoftClass : Step->GetTargetClasses())
        {
            // Hot path: target class was pre-warmed at RegisterQuestlineGraph time via AsyncLoadAndActivateClass, so
            // .Get() typically returns the loaded class without stalling the frame. Cold fallback covers the edge case
            // where the step activates before the pre-warm completes; verbose log makes pre-warm gaps visible in traces.
            UClass* Loaded = SoftClass.Get();
            if (!Loaded)
            {
                UE_LOG(LogSimpleQuestActivation, Verbose,
                    TEXT("WireStepTriggerSubscriptions: '%s' target class '%s' not pre-warmed; falling back to LoadSynchronous"),
                    *StepTag.ToString(),
                    *SoftClass.ToSoftObjectPath().ToString());
                Loaded = SoftClass.LoadSynchronous();
            }
            if (Loaded)
            {
                // AddUnique: a Step activates again on a replay or a loop-back, and a duplicate pair forwards each matching
                // trigger once per copy. UnwireStepTriggerSubscriptions removes them when the live phase ends.
                ClassFilteredSteps.AddUnique(StepTag, Loaded);
            }
        }

        // Subscribe once to the global trigger channel if this is the first class-filtered step.
        if (!ClassBridgeHandle.IsValid())
        {
            ClassBridgeHandle = QuestSignalSubsystem->SubscribeRawMessage<FQuestTriggerFiredEvent>(Tag_Channel_QuestTrigger, this, &UQuestManagerSubsystem::CheckClassObjectives);
        }
    }
}

bool UQuestManagerSubsystem::RetireWaits(FGameplayTag QuestTag, const FQuestRunToken& Owner)
{
    if (!IsCurrentRun(Owner)) return false;
    UnwireStepTriggerSubscriptions(QuestTag);
    if (auto* Handles = DeferredCompletionPrereqHandles.Find(QuestTag))
    {
        FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, *Handles);
        DeferredCompletionPrereqHandles.Remove(QuestTag);
    }
    DeferredCompletions.Remove(QuestTag);
    ClearEnablementWatch(QuestTag);
    return IsCurrentRun(Owner);
}

void UQuestManagerSubsystem::UnwireStepTriggerSubscriptions(FGameplayTag StepTag)
{
    if (!StepTag.IsValid()) return;

    if (FDelegateHandle* Handle = LiveStepTriggerHandles.Find(StepTag))
    {
        if (QuestSignalSubsystem) QuestSignalSubsystem->UnsubscribeMessage(StepTag, *Handle);
        LiveStepTriggerHandles.Remove(StepTag);
    }

    // The bridge subscription itself stays: every class-filtered Step shares it, and it costs nothing with no filters.
    if (const int32 Removed = ClassFilteredSteps.Remove(StepTag); Removed > 0)
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UnwireStepTriggerSubscriptions: '%s' - dropped %d target-class filter(s)"),
            *StepTag.ToString(),
            Removed);
    }
}

void UQuestManagerSubsystem::HandleOnNodeStarted(UQuestNodeBase* Node, FGameplayTag InContextualTag)
{
    if (!Node || !GetRunRoot(*Node)) return;
    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestManagerSubsystem_HandleOnNodeStarted);

    UQuest* QuestNode = Cast<UQuest>(Node);
    UQuestStep* Step = Cast<UQuestStep>(Node);
    const FContinuation Operation{*this, CaptureRun(GetRunRoot(*Node), Step)};
    TArray<FQuestObjectiveRuntimeContext> DrainedCascades;
    if (QuestNode)
    {
        // Detach accepted arrivals before any observer can deliver a new, possibly deferred activation.
        DrainedCascades = QuestNode->DrainPendingActivations();
        if (DrainedCascades.IsEmpty()) return;
    }

    if (Node->GetContextualTag().IsValid() && Step)
    {
        // Only Steps own a direct Live fact; containers' Live state is derived from inner Step state by
        // DeriveContainerLive (triggered by the Step's SetQuestLive ancestor walk). Containers still publish
        // FQuestStartedEvent below so subscribers see the activation, just without an accompanying intrinsic Live
        // fact write. The Live fact arrives later when an inner Step activates and walks up.
        Admission.Revoke(Node);
        SetQuestLive(Node->GetContextualTag());
        if (!Operation.IsCurrent()) return;
    }
    if (QuestSignalSubsystem)
    {
        const auto* AcceptedParams = QuestNode ? &DrainedCascades.Last().IncomingParams : nullptr;
        FQuestEventPayload Context = AssembleEventContext(Node, FQuestObjectiveTriggerContext(), AcceptedParams);
        const auto* Origin = Step ? &Step->GetReceivedRuntimeContext() : (QuestNode ? &DrainedCascades.Last() : nullptr);
        const auto Giver = Origin ? Origin->Giver : TWeakObjectPtr<AActor>{};
        const auto RequestId = Origin ? Origin->GiveRequestId : FGuid{};

        // Suppress lifecycle-transition events for wrappers re-entering while already Live (loop-back wires,
        // fan-in re-entry, GiverGateSkipPathAware / ContainerReentry decisions). Both QuestActivatedEvent
        // ("entered scope") and QuestStartedEvent ("transitioned to Live") name TRANSITIONS - firing them on
        // a no-op re-entry signals false transitions to subscribers, breaking state machines that pair them
        // as scope/lifecycle markers. For real first-time activation the wrapper isn't yet Live at this point
        // (DeriveContainerLive's ancestor walk runs later in the same call stack), so the guard below
        // correctly publishes. Steps don't need this guard: their RefuseStepAlreadyLive decision returns
        // early in ActivateNodeByTag before reaching HandleOnNodeStarted. Re-entry awareness for designer
        // observation lives in the entry-record events (FQuestEntryRecordedEvent), which still fire below.
        const bool bIsWrapperReentry = Node->IsContainerNode() && HasPlacementFact(Node->GetContextualTag(), EQuestStateLeaf::Live);
        if (!bIsWrapperReentry)
        {
            // FQuestActivatedEvent - "this quest is now in scope." Originally fired only at the giver-gate
            // path (where scope means PendingGiver state); broadened so adopters get a universal entry-point
            // signal at every cascade waypoint. Giver-gated paths still fire Activated earlier at the
            // GiverGateFire decision (with the actual evaluated PrereqStatus); skipping the publish here
            // when bWasGiverGated avoids the double-fire. Non-gated paths get Activated alongside Started in
            // the same call - adopters who care about the giver-gating distinction branch on the instance's
            // bWasGiverGated flag or check PrereqStatus.bIsAlways.
            if (!Node->bWasGiverGated)
            {
                // Non-gated paths reach HandleOnNodeStarted only after upstream prereq deferral cleared
                // (DeferActivation gating). By definition prereqs are satisfied here; default-constructed
                // PrereqStatus carries the satisfied = true semantics. Adopters can still call
                // QuestStateSubsystem::QueryQuestActivationBlockers if they want the live snapshot.
                FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestActivatedEvent(Node->GetContextualTag(), Context, FQuestPrereqStatus{}));
                if (!Operation.IsCurrent()) return;
            }
            if (Step) Context.Cancellation = PrepareCancellation(Node->GetContextualTag());
			FQuestStartedEvent Started(Node->GetContextualTag(), Context, Giver.Get());
            Started.GiveRequestId = RequestId;
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, Started);
            if (!Operation.IsCurrent()) return;
            
            // Durable Started anchor on scope entry. Writing the anchor here - where the Started event already fires -
            // lets catch-up (which keys Activated/Started replay on Started) reconstruct an entered-but-never-Live
            // container. Idempotent: SetQuestLive's later call no-ops on it.
            MarkQuestStarted(Node->GetContextualTag());
            if (!Operation.IsCurrent()) return;
        }
        else
        {
            UE_LOG(LogSimpleQuestActivation, Verbose,
                TEXT("HandleOnNodeStarted: '%s' re-entering while already Live - suppressing QuestActivatedEvent + QuestStartedEvent (no-op re-activation)"),
                *Node->GetContextualTag().ToString());
        }
        
        if (Step)
        {
            if (!Operation.IsCurrent()) return;
            // Wire the trigger→objective bridge (step-tag + class-filtered target subscriptions). Factored so save
            // restore re-establishes the identical wiring for a rebuilt objective (see WireStepTriggerSubscriptions).
            WireStepTriggerSubscriptions(Step);

            // Step-side entry record. Captures every Step start with the merged final params snapshot delivered to the
            // live objective (Step->ReceivedRuntimeContext). Mirrors the wrapper-side per-cascade RecordEntry in the
            // UQuest branch below - wrapper records "this wrapper was entered by these cascades," Step records "this Step
            // was activated with these merged params." SourceQuestTag / IncomingOutcomeTag come from the snapshot's cascade
            // fields (invalid for non-cascade-driven Step starts). PathIdentity is NAME_None because Steps don't have
            // per-source routing.
            if (QuestStateSubsystem && Node->GetContextualTag().IsValid())
            {
                const FQuestObjectiveRuntimeContext& Snapshot = Step->GetReceivedRuntimeContext();
                const double Now = QuestNow();
                QuestStateSubsystem->RecordEntry(
                    Node->GetContextualTag(),
                    Snapshot.IncomingParams.OriginTag,
                    Snapshot.IncomingOutcomeTag,
                    Now,
                    Snapshot.Provenance,
                    Snapshot.IncomingParams,
                    NAME_None,
                    Snapshot.IncomingParams.OriginatingEventID, Snapshot.Giver.Get());
                UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeStarted: recorded Step entry for '%s' provenance=%s giver='%s'"),
                    *Node->GetContextualTag().ToString(),
                    *UEnum::GetValueAsString(Snapshot.Provenance),
                    Snapshot.IncomingParams.Instigator.IsValid() ? *Snapshot.IncomingParams.Instigator->GetName() : TEXT("null"));
            }
        }
    }
    // UQuest inner-entry activation. When Activate defers due to unmet prereqs, this branch doesn't run; when prereqs
    // satisfy (immediately or via TryActivateDeferred firing), ActivateInternal runs, OnNodeStarted fires, this branch
    // runs and drains the per-cascade queue populated by ActivateNodeByTag.
    if (QuestNode)
    {
        // Use the first cascade's params for Any-Outcome entries (these fire ONCE per OnNodeStarted, not per
        // cascade - they're unconditional "Quest started" entries). Matches pre-queue behavior where the first
        // cascade's stamping won via diamond convergence on subsequent calls.
        const FQuestObjectiveRuntimeContext& FirstCascade = DrainedCascades[0];
        TArray<FGameplayTag> AnyOutcomeChain = FirstCascade.IncomingParams.OriginChain;
        if (QuestNode->GetContextualTag().IsValid())
        {
            AnyOutcomeChain.Add(QuestNode->GetContextualTag());
        }

        auto ActivateInner = [this, QuestNode](FName Destination,
            const FQuestObjectiveRuntimeContext& Params, const TArray<FGameplayTag>& Chain)
        {
            FQuestObjectiveRuntimeContext Context = Params;
            Context.IncomingOutcomeTag = FGameplayTag();
            Context.IncomingParams.OriginTag = QuestNode->GetContextualTag();
            Context.IncomingParams.OriginChain = Chain;
            const auto Provenance = Params.Provenance == EQuestActivationProvenance::DeactivationCascade
                ? EQuestActivationProvenance::DeactivationCascade : EQuestActivationProvenance::ChainCascade;
            ActivateWithContext(Destination, Provenance, MoveTemp(Context),
                QuestNode->GetContextualTag().GetTagName());
        };

        // Always-activate Any-Outcome entries. Fire ONCE per OnNodeStarted, not per cascade.
        if (!Operation.Deactivate(QuestNode->GetEntryDeactivateTags())) return;
        if (!Operation.Visit(QuestNode->GetEntryStepTags(), [&](FName StepTag)
        {
            ActivateInner(StepTag, FirstCascade, AnyOutcomeChain);
        })) return;

        // Per-cascade outcome-specific routing. Each queued cascade fires its own entry routes - this is the
        // path that fan-in convergence patterns rely on (Q1's Victory and Q2's Defeat both routing into separate
        // inner steps when the Quest's prereq finally satisfies).
        for (const FQuestObjectiveRuntimeContext& CascadeContext : DrainedCascades)
        {
            if (!Operation.IsCurrent()) return;
            const bool bDeactivation = CascadeContext.Provenance == EQuestActivationProvenance::DeactivationCascade;
            const FGameplayTag IncomingOutcomeTag = bDeactivation ? FGameplayTag() : CascadeContext.IncomingOutcomeTag;
            const FName IncomingSourceTag = CascadeContext.GetEntrySource();
            const FGameplayTag Source = IncomingSourceTag.IsNone() ? FGameplayTag()
                : FGameplayTag::RequestGameplayTag(IncomingSourceTag, false);

            // Record this cascade's per-source entry into the QuestStateSubsystem entry registry. Parallel to
            // the resolution registry pattern from item 2: appends an FQuestEntryArrival to the destination's
            // FQuestEntryRecord and broadcasts FQuestEntryRecordedEvent on the destination's tag channel.
            // Inner-graph Leaf_Entry prereqs subscribe to that event via FPrereqLeafSubscription and re-evaluate.
            //
            // NOT gated on the incoming outcome. A container is started in four ways and only one of them carries
            // one: a wired cascade brings an outcome, while a prerequisite gate satisfying, an external Activate
            // call, and a Start Questline node all arrive with none. Gating the record on the outcome recorded the
            // first and silently dropped the other three - so a gated chapter, an API-started Quest, and an
            // independently started questline left no trace of having been entered at all, and the Entries tab
            // could not answer the one question it exists to answer. Provenance already distinguishes the four
            // (ActivateNodeByTag stamps it before queueing this context), so the record is the honest place to
            // tell them apart. Outcome-specific ROUTING below stays gated - an absent outcome routes nothing.
            if (QuestStateSubsystem && QuestNode->GetContextualTag().IsValid())
            {
                const double Now = QuestNow();
                QuestStateSubsystem->RecordEntry(
                    QuestNode->GetContextualTag(),
                    Source,
                    IncomingOutcomeTag,
                    Now,
                    CascadeContext.Provenance,
                    CascadeContext.IncomingParams,
                    IncomingSourceTag,
                    CascadeContext.IncomingParams.OriginatingEventID, CascadeContext.Giver.Get());
                UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeStarted: recorded entry for '%s' source='%s' outcome='%s' provenance=%s path='%s'"),
                    *QuestNode->GetContextualTag().ToString(),
                    *Source.ToString(),
                    *IncomingOutcomeTag.ToString(),
                    *UEnum::GetValueAsString(CascadeContext.Provenance),
                    *IncomingSourceTag.ToString());
            }

            // Build chain for this cascade.
            TArray<FGameplayTag> InnerForwardChain = CascadeContext.IncomingParams.OriginChain;
            if (QuestNode->GetContextualTag().IsValid())
            {
                InnerForwardChain.Add(QuestNode->GetContextualTag());
            }

            // Both routes belong to this arrival. A shared destination runs once per placement and arrival.
            TArray<FName> ActivateTargets;
            TArray<FName> TargetsToDeactivate;
            QuestNode->CollectEntryTargets(IncomingOutcomeTag, IncomingSourceTag, ActivateTargets, TargetsToDeactivate);

            if (!Operation.Deactivate(TargetsToDeactivate)) return;
            if (!Operation.Visit(ActivateTargets, [&](FName Target)
            {
                ActivateInner(Target, CascadeContext, InnerForwardChain);
            })) return;
        }
    }
}

void UQuestManagerSubsystem::HandleOnNodeActivationRefused(UQuestNodeBase* Node, FGameplayTag InContextualTag)
{
    if (!Node || !GetRunRoot(*Node)) return;
    // Recorded, not published. A deferral is normal gating rather than a failure, so raising FQuestActivationFailedEvent
    // for it would tell observers something went wrong when nothing did. The record answers "did an activation just reach
    // this node and stop here", which is the question with no other source.
    if (QuestStateSubsystem && Node && InContextualTag.IsValid())
    {
        const auto GateState = Node->EvaluateActivationPrerequisites();
        const auto Reason = GateState == EPrereqTriState::Indeterminate
            ? EQuestActivationBlocker::HeldForAdvancement : EQuestActivationBlocker::PrereqUnmet;
        QuestStateSubsystem->RecordActivationRefusal(InContextualTag, Reason, QuestNow());
    }
}

void UQuestManagerSubsystem::HandleGiveBlockedForRecord(FGameplayTag Channel, const FQuestGiveBlockedEvent& Event)
{
    if (!QuestStateSubsystem || Event.Blockers.Num() == 0 || !Event.QuestTag.IsValid()) return;

    QuestStateSubsystem->RecordActivationRefusal(Event.QuestTag, Event.Blockers[0].Reason, QuestNow());
}

void UQuestManagerSubsystem::HandleProgressRefusedForRecord(FGameplayTag Channel, const FQuestProgressRefusedEvent& Event)
{
    if (!QuestStateSubsystem || Event.Blockers.Num() == 0 || !Event.QuestTag.IsValid()) return;

    QuestStateSubsystem->RecordActivationRefusal(Event.QuestTag, Event.Blockers[0].Reason, QuestNow());
}

void UQuestManagerSubsystem::HandleOnNodeForwardActivated(UQuestNodeBase* Node)
{
    if (!Node || !GetRunRoot(*Node)) return;

    const FContinuation Operation{*this, CaptureRun(GetRunRoot(*Node)), Node->OutputRun()};
    if (!Operation.IsCurrent()) return;

    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("HandleOnNodeForwardActivated: '%s' - %d boundary completion(s), %d resolved graph(s), %d next node(s), %d to deactivate"),
        *Node->GetContextualTag().ToString(),
        Node->GetBoundaryCompletionsOnForward().Num(),
        Node->GetResolvedGraphsOnForward().Num(),
        Node->GetNextNodesOnForward().Num(),
        Node->GetNextNodesToDeactivateOnForward().Num());
    
    const FQuestObjectiveRuntimeContext ForwardContext = Node->ExecutingActivation
        ? *Node->ExecutingActivation : Node->PendingActivationContext;
    const FOriginatingEventID& InheritedEventID = ForwardContext.IncomingParams.OriginatingEventID;

    if (QuestStateSubsystem && Node->IsA<UPrereqGateNode>() && InheritedEventID.IsValid())
    {
        const FGuid Key = GetNodeSaveKey(*Node);
        if (Key.IsValid())
        {
            // Record before any downstream observer can send another copy back through this Gate.
            bool bAlreadyForwarded = false;
            QuestStateSubsystem->GateForwardHistory.FindOrAdd(Key).ForwardedEvents.Add(InheritedEventID, &bAlreadyForwarded);
            if (bAlreadyForwarded) return;
        }
    }

    // Fire questline-asset resolutions for any Exit/Outcome terminals the utility's Forward output reaches at
    // asset root scope. Done before boundary completions + downstream chaining so the asset's resolution
    // record + bus event land before any cascade off the utility's other forward destinations.
    if (!Node->GetResolvedGraphsOnForward().IsEmpty())
    {
        PublishGraphResolutions(*Node, Node->GetResolvedGraphsOnForward(), EQuestResolutionSource::Graph,
            ForwardContext.IncomingParams);
    }
    
    // Complete wrappers before evaluating downstream prerequisites. Deactivate before activating.
    if (!Operation.Visit(Node->GetBoundaryCompletionsOnForward(), [&](const FQuestBoundaryCompletion& BC)
    {
        FireWrapperBoundaryCompletion(BC, InheritedEventID, ForwardContext.IncomingParams);
    })) return;
    if (!Operation.Deactivate(Node->GetNextNodesToDeactivateOnForward())) return;

    const auto Provenance = ForwardContext.Provenance == EQuestActivationProvenance::DeactivationCascade
        ? EQuestActivationProvenance::DeactivationCascade : EQuestActivationProvenance::ChainCascade;
    Operation.Visit(Node->GetNextNodesOnForward(), [&](FName Tag)
    {
        ActivateWithContext(Tag, Provenance, ForwardContext, ForwardContext.GetForwardSource());
    });
}

// -------------------------------------------------------------------------------------------------
// Advancement holds
// -------------------------------------------------------------------------------------------------


// How often the abandonment check runs while any hold is active. NOT the threshold - only the resolution at which the
// threshold gets noticed, and cheap enough at this cadence to not be worth configuring.
static constexpr float AbandonedHoldCheckIntervalSeconds = 5.f;

FQuestAdvancementHold UQuestManagerSubsystem::HoldQuestAdvancement(FGameplayTag QuestTag, FName Reason, bool bHoldDeactivation)
{
    FQuestAdvancementHold Handle;
    if (!AllowsGameplayCommand() || bDrainingAdvancementHoldsForCapture) return Handle;
    if (!QuestTag.IsValid())
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HoldQuestAdvancement: refused - invalid QuestTag (reason '%s')"), *Reason.ToString());
        return Handle;
    }

    const FQuestStateChange Updating(this);
    const bool bFirstHoldForTag = !HasDirectAdvancementHold(QuestTag);
    Handle.Id = NextHoldId++;
    FQuestHoldRecord& Record = ActiveHolds.Add(Handle.Id);
    Record.Authority = Handle.Authority.Value = FGuid::NewGuid();
    Record.QuestTag          = QuestTag;
    Record.Reason            = Reason;
    Record.bHoldDeactivation = bHoldDeactivation;
    Record.PlacedAtSeconds   = QuestNow();

    // Started here and nowhere else; an idle game pays nothing for this net because the timer does not exist until
    // something is actually held.
    if (!AbandonedHoldTimer.IsValid())
    {
        if (UWorld* World = GetWorld())
        {
            World->GetTimerManager().SetTimer(AbandonedHoldTimer, this, &UQuestManagerSubsystem::CheckForAbandonedHolds, AbandonedHoldCheckIntervalSeconds, true);
        }
    }

    if (bFirstHoldForTag) AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Held);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HoldQuestAdvancement: '%s' (id=%d, reason='%s', deactivation=%s) - %d hold(s) active"),
        *QuestTag.ToString(), Handle.Id, *Reason.ToString(), bHoldDeactivation ? TEXT("held") : TEXT("allowed"), ActiveHolds.Num());

    return Handle;
}

void UQuestManagerSubsystem::ReleaseQuestAdvancement(const FQuestAdvancementHold& Hold)
{
    if (!Hold.IsValid() || !AllowsGameplayCommand()) return;
    const auto* Issued = ActiveHolds.Find(Hold.Id);
    if (!Issued || Hold.Authority.Value != Issued->Authority) return;

    FQuestHoldRecord Removed;
    if (!ActiveHolds.RemoveAndCopyValue(Hold.Id, Removed))
    {
        // Releasing twice is not an error. A holder that cannot tell whether it already released should be able to
        // just call this, rather than tracking state the manager already tracks.
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ReleaseQuestAdvancement: id=%d is not active - already released"), Hold.Id);
        return;
    }

    const FQuestStateChange Updating(this);
    RefreshHeldFact(Removed.QuestTag);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("ReleaseQuestAdvancement: '%s' (id=%d, reason='%s') - %d hold(s) remain, %d parked"),
        *Removed.QuestTag.ToString(), Hold.Id, *Removed.Reason.ToString(), ActiveHolds.Num(), ParkedActivations.Num());

    ReplayParkedActivations();
    RetryDeferredActivations();
    TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::CheckForAbandonedHolds()
{
    // *** STOPS ITSELF RATHER THAN BEING STOPPED. *** Holds leave ActiveHolds in three places - a single release, the
    // bulk drop a save capture performs (ReleaseAllQuestAdvancementHolds), and ClearHoldsForEndedQuest - and a stop
    // condition spread across three sites is one a fourth site added later will forget, leaking a repeating timer.
    if (ActiveHolds.IsEmpty())
    {
        if (UWorld* World = GetWorld())
        {
            World->GetTimerManager().ClearTimer(AbandonedHoldTimer);
        }
        AbandonedHoldTimer.Invalidate();
        return;
    }
    WarnOnHoldsOlderThan(QuestNow());
}

void UQuestManagerSubsystem::WarnOnHoldsOlderThan(double Now)
{
    const float Threshold = GetDefault<USimpleQuestSettings>()->AbandonedHoldWarningSeconds;
    if (Threshold <= 0.f) return;

    for (TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds)
    {
        FQuestHoldRecord& Record = Pair.Value;
        if (Record.bWarned) continue;

        const double Elapsed = Now - Record.PlacedAtSeconds;
        if (Elapsed < Threshold) continue;
        
        // Once per hold. A hold this old is stuck for the rest of the session, and repeating the warning every few
        // seconds would bury the thing it exists to surface.
        Record.bWarned = true;
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("Advancement hold '%s' on '%s' has been active for %.0f seconds and is still holding. Whatever placed it "
                 "has most likely gone away without releasing - the questline will not advance until something does. Holds "
                 "are never released automatically, because that would hide this rather than report it."),
            *Record.Reason.ToString(),
            *Record.QuestTag.ToString(),
            Elapsed);
    }
}

bool UQuestManagerSubsystem::IsQuestAdvancementHeld(FGameplayTag QuestTag) const
{
    if (!QuestTag.IsValid() || ActiveHolds.Num() == 0) return false;

    const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    for (const TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds)
    {
        if (NodeMatchesHoldTag(Instance, QuestTag.GetTagName(), Pair.Value.QuestTag)) return true;
    }
    return false;
}

TArray<FName> UQuestManagerSubsystem::GetActiveHoldReasons(FGameplayTag QuestTag) const
{
    TArray<FName> Reasons;
    if (!QuestTag.IsValid()) return Reasons;

    const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    for (const TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds)
    {
        if (NodeMatchesHoldTag(Instance, QuestTag.GetTagName(), Pair.Value.QuestTag))
        {
            Reasons.AddUnique(Pair.Value.Reason);
        }
    }
    return Reasons;
}

int32 UQuestManagerSubsystem::ReleaseAllQuestAdvancementHolds()
{
    if (ActiveHolds.Num() == 0 && ParkedActivations.Num() == 0) return 0;
    const FQuestStateChange Updating(this);

    const int32 Dropped = ActiveHolds.Num();

    // Collect the tags before emptying, so the Held facts can be cleared afterwards. Clearing them first would leave
    // a window where the registry disagrees with the facts.
    TArray<FGameplayTag> HeldTags;
    for (const TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds) HeldTags.AddUnique(Pair.Value.QuestTag);

    ActiveHolds.Reset();
    for (const FGameplayTag& Tag : HeldTags) RemoveStateFactAcrossPerspectives(Tag, EQuestStateLeaf::Held);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("ReleaseAllQuestAdvancementHolds: dropped %d hold(s), replaying %d parked activation(s)"),
        Dropped,
        ParkedActivations.Num());

    ReplayParkedActivations();
    RetryDeferredActivations();
    TryFireAllDeferredCompletions();
    return Dropped;
}

int32 UQuestManagerSubsystem::DrainAdvancementHoldsForCapture()
{
    // Capture settles pacing before collecting durable state. Callbacks during replay can request another hold.
    const TGuardValue<bool> Guard(bDrainingAdvancementHoldsForCapture, true);
    return ReleaseAllQuestAdvancementHolds();
}

bool UQuestManagerSubsystem::NodeMatchesHoldTag(const UQuestNodeBase* Instance, FName NodeTagName, FGameplayTag HoldTag) const
{
    if (!HoldTag.IsValid()) return false;

    // The lookup spelling first. For a tag that is not a node at all - a questline's identity tag, a container - it is
    // the only spelling there is, and MatchesTag gives exact-or-descendant against the hold.
    const FGameplayTag LookupTag = UGameplayTagsManager::Get().RequestGameplayTag(NodeTagName, false);
    if (LookupTag.IsValid() && LookupTag.MatchesTag(HoldTag)) return true;

    if (!Instance) return false;

    if (Instance->GetContextualTag().IsValid() && Instance->GetContextualTag().MatchesTag(HoldTag)) return true;

    // Every other perspective the node answers to. A hold authored against a questline's standalone spelling has to
    // reach the same node running under a parent, or the hold silently does nothing and the cascade that failed to
    // pause is undebuggable. Same reasoning that made DeriveContainerLive write across perspectives.
    for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
    {
        if (AliasTag.IsValid() && AliasTag.MatchesTag(HoldTag)) return true;
    }
    return false;
}

bool UQuestManagerSubsystem::ShouldHoldActivation(const UQuestNodeBase* Instance, FName NodeTagName, EQuestActivationProvenance Provenance, FName IncomingSourceTag) const
{
    if (ActiveHolds.Num() == 0) return false;

    // Cascade provenances only. A give, an external activation request, or an initial entry is a deliberate act by
    // something outside the chain, and pacing the chain is not a reason to refuse it.
    const bool bIsDeactivation = (Provenance == EQuestActivationProvenance::DeactivationCascade);
    if (Provenance != EQuestActivationProvenance::ChainCascade && !bIsDeactivation) return false;

    // A hold on X pauses anything going INTO X and anything coming OUT OF X. The second direction is the one the
    // feature exists for: game code pacing a completion knows what just finished, not what follows it, so requiring
    // it to name the destination would mean encoding the graph's topology at every call site - and re-encoding it
    // every time someone rewires the graph.
    const UQuestNodeBase* SourceInstance = LoadedNodeInstances.FindRef(IncomingSourceTag);
    for (const TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds)
    {
        if (bIsDeactivation && !Pair.Value.bHoldDeactivation) continue;
        // SOURCE ONLY. A hold names the node whose downstream flow is paused - it does not pause the node itself.
        // Matching the destination as well is what made holding a chapter freeze the step the player was standing in
        // front of: correct by the rule, wrong by every intuition, and the wrong feature entirely. Refusing a player
        // is what Block is for.
        if (!IncomingSourceTag.IsNone() && NodeMatchesHoldTag(SourceInstance, IncomingSourceTag, Pair.Value.QuestTag)) return true;
    }
    return false;
}

void UQuestManagerSubsystem::RefreshHeldFact(FGameplayTag QuestTag)
{
    if (!QuestTag.IsValid()) return;
    if (!HasDirectAdvancementHold(QuestTag)) RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Held);
}

bool UQuestManagerSubsystem::HasDirectAdvancementHold(FGameplayTag QuestTag) const
{
    // Another hold may still name this exact tag. The fact is per-tag, not per-hold, so it survives until the last one.
    for (const TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds)
    {
        if (Pair.Value.QuestTag == QuestTag) return true;
    }
    return false;
}

void UQuestManagerSubsystem::ReplayParkedActivations()
{
    if (bReplayingParkedActivations)
    {
        bReplayRequested = true;
        return;
    }

    TGuardValue<bool> Guard(bReplayingParkedActivations, true);
    do
    {
        bReplayRequested = false;
        // A callback can end a run or release another hold. Keep undispatched entries visible to teardown and
        // let newly parked requests wait for the next pass.
        Swap(ReplayingActivations, ParkedActivations);
        Algo::Reverse(ReplayingActivations);
        while (!ReplayingActivations.IsEmpty())
        {
            FQuestActivationRequest Entry = ReplayingActivations.Pop(EAllowShrinking::No);
            if (!IsCurrentRun(Entry.Destination)) continue;
            const auto Provenance = Entry.Context.Provenance;
            ActivateWithContext(Entry.NodeTagName, Provenance, MoveTemp(Entry.Context), Entry.SourceTagName,
                Entry.bBypassGiverGate, Entry.bBypassPrerequisites);
        }
    }
    while (bReplayRequested && !ParkedActivations.IsEmpty());
}

void UQuestManagerSubsystem::RetryDeferredActivations()
{
    // Nodes waiting on a prerequisite are NOT parked - they were never activated in the first place, so there is no
    // call to replay. They are sitting in their own deferral, subscribed to the facts they need. A hold makes them
    // treat "satisfied" as "not yet", so when it clears they have to be told to look again.
    //
    // DELIBERATELY RE-EVALUATES RATHER THAN REMEMBERING. A waiting node is nothing but conditions, and those can
    // change while a hold is in force - the prerequisite that satisfied during the pause may not still be satisfied
    // when it lifts. Asking again is what a waiting node already does; the hold only delayed when it asks.
    TArray<TPair<FQuestRunToken, uint64>> Waiting;
    for (const auto& [Tag, Node] : LoadedNodeInstances)
        if (Node && Node->IsAwaitingPrerequisite())
            Waiting.Emplace(CaptureRun(GetRunRoot(*Node), Node), Node->PrerequisiteWaitSerial);

    int32 Retried = 0;
    for (const auto& Ticket : Waiting)
    {
        auto* Node = Ticket.Key.Node.Get();
        if (!Node || !IsCurrentRun(Ticket.Key) || Ticket.Value != Node->PrerequisiteWaitSerial) continue;
        if (!Node->IsAwaitingPrerequisite()) continue;
        Node->TryActivateDeferred();
        ++Retried;
    }
    if (Retried > 0)
    {
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("RetryDeferredActivations: re-evaluated %d deferred node(s) after a hold change"), Retried);
    }
}

void UQuestManagerSubsystem::ClearHoldsForEndedQuest(FGameplayTag QuestTag)
{
    if (!QuestTag.IsValid() || ActiveHolds.Num() == 0) return;

    TArray<int32> Doomed;
    for (const TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds)
    {
        if (Pair.Value.QuestTag == QuestTag) Doomed.Add(Pair.Key);
    }
    if (Doomed.Num() == 0) return;

    for (const int32 Id : Doomed)
    {
        const FQuestHoldRecord Record = ActiveHolds.FindChecked(Id);
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("ClearHoldsForEndedQuest: '%s' went away while hold id=%d (reason='%s') was still active - dropping it. ")
            TEXT("Game code placed a hold and never released it before the quest it names was torn down."),
            *QuestTag.ToString(), Id, *Record.Reason.ToString());
        ActiveHolds.Remove(Id);
    }

    RefreshHeldFact(QuestTag);
    ReplayParkedActivations();
    RetryDeferredActivations();
    TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::ActivateWithContext(FName NodeTagName, EQuestActivationProvenance Provenance,
    FQuestObjectiveRuntimeContext Context, FName SourceTagName, bool bBypassGiverGate, bool bBypassPrerequisites)
{
    Context.Provenance = Provenance;
    UQuestNodeBase* Target = LoadedNodeInstances.FindRef(NodeTagName);
    const FQuestActivationRequest Request{NodeTagName, MoveTemp(Context), SourceTagName, bBypassGiverGate,
        bBypassPrerequisites, CaptureRun(Target ? GetRunRoot(*Target) : nullptr, Target)};
    TGuardValue<const FQuestActivationRequest*> Dispatch(DispatchingActivation, &Request);
    ActivateNodeByTag(NodeTagName, Provenance, Request.Context.IncomingOutcomeTag, SourceTagName,
        bBypassGiverGate, bBypassPrerequisites);
}

uint64 UQuestManagerSubsystem::FStepAdmission::Begin(const UQuestNodeBase* Node)
{
    if (Pending.Contains(Node)) return 0;
    Pending.Add(Node, ++Serial);
    return Serial;
}

bool UQuestManagerSubsystem::FStepAdmission::Owns(const UQuestNodeBase* Node, uint64 Id) const
{
    return Id != 0 && Pending.FindRef(Node) == Id;
}

void UQuestManagerSubsystem::FStepAdmission::Release(const UQuestNodeBase* Node, uint64 Id)
{
    if (Owns(Node, Id)) Revoke(Node);
}

void UQuestManagerSubsystem::FStepAdmission::Revoke(const UQuestNodeBase* Node)
{
    Pending.Remove(Node);
}

void UQuestManagerSubsystem::ActivateNodeByTag(FName NodeTagName, EQuestActivationProvenance Provenance, FGameplayTag IncomingOutcomeTag, FName IncomingSourceTag, bool bBypassGiverGate, bool bBypassPrerequisites)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestManagerSubsystem_ActivateNodeByTag);
    const FQuestStateChange Updating(this);

    TObjectPtr<UQuestNodeBase>* InstancePtr = LoadedNodeInstances.Find(NodeTagName);
    if (!InstancePtr || !*InstancePtr)
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("UQuestManagerSubsystem::ActivateNodeByTag : no instance found for tag name '%s'"), *NodeTagName.ToString());
        PublishUnknownQuestFailure(QuestSignalSubsystem, LoadedNodeInstances, NodeTagName, FQuestEventPayload());
        return;
    }

    UQuestNodeBase* Instance = *InstancePtr;
    const FQuestRunToken Run = CaptureRun(GetRunRoot(*Instance));

    const FQuestActivationRequest* Dispatched = DispatchingActivation;
    // Super may receive new routing arguments from an override. Only the destination
    // and the lifetime of the original call determine who owns its input payload.
    const bool bMatchesDispatch = Dispatched && Dispatched->NodeTagName == NodeTagName;
    const bool bInheritContext = bMatchesDispatch && Dispatched->Destination.Node.Get() == Instance
        && IsCurrentRun(Dispatched->Destination);
    FQuestObjectiveRuntimeContext Context = bInheritContext ? Dispatched->Context : FQuestObjectiveRuntimeContext{};
    TGuardValue<const FQuestActivationRequest*> ClearDispatch(DispatchingActivation, bMatchesDispatch ? nullptr : Dispatched);
    Context.Provenance = Provenance;
    Context.IncomingOutcomeTag = IncomingOutcomeTag;
    Context.bHasEntrySource = Provenance == EQuestActivationProvenance::ChainCascade;
    Context.EntrySource = Context.bHasEntrySource ? IncomingSourceTag : NAME_None;

    if (!IncomingSourceTag.IsNone() && Context.IncomingParams.OriginChain.IsEmpty())
    {
        const FGameplayTag SourceTag = FGameplayTag::RequestGameplayTag(IncomingSourceTag, false);
        if (SourceTag.IsValid())
        {
            Context.IncomingParams.OriginTag = SourceTag;
            Context.IncomingParams.OriginChain.Add(SourceTag);
        }
    }

    if (ShouldHoldActivation(Instance, NodeTagName, Provenance, IncomingSourceTag))
    {
        ParkedActivations.Add({NodeTagName, MoveTemp(Context), IncomingSourceTag, bBypassGiverGate, bBypassPrerequisites, Run});
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("ActivateNodeByTag: '%s' HELD - parked, queue depth %d"),
            *NodeTagName.ToString(), ParkedActivations.Num());
        return;
    }

    const FGameplayTag NodeTag = FGameplayTag::RequestGameplayTag(NodeTagName, false);

    // Route the diamond + giver-gate + Block-gate decision through the centralized policy evaluator. ActivateNodeByTag
    // becomes a switch over the decision; existing handlers (logging, SetQuestPendingGiver + event publishes + watch
    // registration, the Deactivated clear, the cascade-origin / IncomingOutcomeTag / PendingEntryActivations side effects,
    // the Activate call) stay verbatim, just relocated under their decision case. See FQuestActivationGuard for the
    // policy logic and EQuestActivationGuardDecision for the case enumeration.

    // Multi-tag aware giver-presence check. A giver actor authored against a step's standalone-perspective tag (the
    // natural authoring form) registers under that tag in RegisteredGiverQuestTags. The same step can be reached
    // via three different tag forms at activation time:
    //   1. NodeTag - the FName key the caller used to look up the instance. May be the instance's ContextualTag
    //      OR an alias key (since LoadedNodeInstances is populated under both the canonical key and each alias).
    //   2. Instance->GetContextualTag() - the canonical form of the instance itself, which may differ from
    //      NodeTag when the lookup resolved via an alias key.
    //   3. Instance->GetAssetScopedAliasTags() - every other perspective the instance carries.
    // The giver could have been authored against any of these, depending on which asset's content the designer
    // was working in. All three need to be checked or inlined-step givers silently miss the gate. Pre-AuthoredGuid-
    // deduplicate this loop got away with checking just (1) + (3) because (1) matched the instance's ContextualTag in
    // practice; post-deduplication the canonical instance may sit under an alias-key lookup and (1) ≠ ContextualTag.
    bool bHasRegisteredGiver = NodeTag.IsValid() && RegisteredGiverQuestTags.Contains(NodeTag);
    if (!bHasRegisteredGiver)
    {
        const FGameplayTag ContextualTag = Instance->GetContextualTag();
        if (ContextualTag.IsValid() && RegisteredGiverQuestTags.Contains(ContextualTag))
        {
            bHasRegisteredGiver = true;
        }
    }
    if (!bHasRegisteredGiver)
    {
        for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
        {
            if (AliasTag.IsValid() && RegisteredGiverQuestTags.Contains(AliasTag))
            {
                bHasRegisteredGiver = true;
                break;
            }
        }
    }
    const bool bDeactivation = Provenance == EQuestActivationProvenance::DeactivationCascade;
    const EQuestActivationGuardDecision Decision = FQuestActivationGuard::EvaluatePlacement(WorldState, Instance, NodeTag,
        bDeactivation ? FGameplayTag() : IncomingOutcomeTag, bBypassGiverGate, bHasRegisteredGiver,
        bDeactivation ? NAME_None : IncomingSourceTag,
        [this](auto Tag, auto Leaf) { return HasPlacementFact(Tag, Leaf); });

    // All refusals use the same publication boundary. A listener may start another run.
    const auto Refuse = [&](EQuestActivationBlocker Reason)
    {
        if (!QuestSignalSubsystem) return;
        const auto Attempt = AssembleEventContext(Instance, FQuestObjectiveTriggerContext(), &Context.IncomingParams);
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestActivationFailedEvent(NodeTag, NodeTagName, Reason, Attempt));
        if (IsCurrentRun(Run) && QuestStateSubsystem) QuestStateSubsystem->RecordActivationRefusal(NodeTag, Reason, QuestNow());
    };
    // Duplicate step activations leave Deactivated intact. Blocked activations clear it first.
    if (Decision == EQuestActivationGuardDecision::RefuseStepAlreadyLive) return Refuse(EQuestActivationBlocker::AlreadyLive);
    if (Decision == EQuestActivationGuardDecision::RefuseStepAlreadyPendingGiver) return Refuse(EQuestActivationBlocker::AlreadyPendingGiver);

    // Containers can queue more than one arrival. An ordinary step claims the
    // right to prepare exactly once, before removing facts or calling observers.
    const bool bExclusive = Instance->IsStepNode() && Decision != EQuestActivationGuardDecision::RefuseBlocked;
    const uint64 Ticket = bExclusive ? Admission.Begin(Instance) : 0;
    if (bExclusive && !Ticket) return;
    ON_SCOPE_EXIT { if (Ticket) Admission.Release(Instance, Ticket); };
    const auto StillPreparing = [&] { return IsCurrentRun(Run) && (!Ticket || Admission.Owns(Instance, Ticket)); };

    // Clear Deactivated for any non-Step-refusal path. Matches the original behavior where ANY Activate-input pulse
    // clears Deactivated, even if downstream guards (Block) ultimately refuse the activation. A deactivated node is
    // allowed to re-enter via its Activate input. Multi-perspective remove keeps the alias-perspective Deactivated
    // facts in sync with the canonical clear - without this, a re-entered node could remain visibly Deactivated
    // under aliases while its canonical reads as active.
    if (NodeTag.IsValid() && WorldState)
    {
        RemoveStateFactAcrossPerspectives(NodeTag, EQuestStateLeaf::Deactivated);
        if (!StillPreparing()) return;
    }

    // Resettable-replay reset. A resettable-scoped node that (re-)activates after having completed - or via an
    // explicit prerequisite bypass - begins a fresh run, so clear its per-run path mirror(s) before it runs so
    // gates wired from it re-gate honestly. The append-only resolution registry and the Completed anchor are NEVER
    // touched; only the clearable projection (ClearFact, count-agnostic). Guards: the activation must proceed (a
    // Block-refused activation doesn't re-run), and the node must not already be Live (a no-op mid-run re-entry must
    // not wipe in-flight mirrors). Mirrors to clear come from the node's own resolution history (the registry knows
    // the paths).
    //
    // *** A CONTAINER'S REPLAY ALSO RESETS ITS DESCENDANTS, EAGERLY. *** This used to be left to the inward cascade,
    // on the theory that each descendant resets itself as the cascade re-enters it and any branch the replay does not
    // re-enter keeps its mirror "correctly". That reasoning has a hole: a branch the replay has not re-entered YET is
    // indistinguishable from one it never will, and its mirror is last run's answer either way. Content activated
    // out of band - a room manager calling Activate Quest on containers deliberately left unwired from Start - is
    // never reached by the cascade at all, so a gate across those containers read two of three as already true on
    // the first beat of the second run and resolved the whole chapter. A per-run mirror surviving into the next run
    // is stale by definition; clearing it up front is what makes it per-run. ResetQuestRunState still refuses to
    // touch anything Live, so a descendant that is genuinely mid-flight keeps its state.
    if (Decision != EQuestActivationGuardDecision::RefuseBlocked && Instance->IsResettableReplay() && NodeTag.IsValid() && WorldState)
    {
        const FGameplayTag CompletedFact = FQuestTagComposer::ResolveStateFactTag(NodeTag, EQuestStateLeaf::Completed);
        const FGameplayTag LiveFact = FQuestTagComposer::ResolveStateFactTag(NodeTag, EQuestStateLeaf::Live);
        const bool bWasCompleted = CompletedFact.IsValid() && WorldState->HasFact(CompletedFact);
        const bool bCurrentlyLive = LiveFact.IsValid() && HasPlacementFact(NodeTag, EQuestStateLeaf::Live);
        if (!bCurrentlyLive && (bWasCompleted || bBypassPrerequisites))
        {
            ResetQuestRunState(NodeTag);
            if (!StillPreparing()) return;
            UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("[Resettable] reset path mirrors for '%s' (completed=%d bypass=%d)"),
                *NodeTag.ToString(),
                bWasCompleted,
                bBypassPrerequisites);

            if (Instance->IsContainerNode())
            {
                TArray<FGameplayTag> Descendants;
                for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Loaded : LoadedNodeInstances)
                {
                    const UQuestNodeBase* Descendant = Loaded.Value;
                    if (!Descendant || !Descendant->IsResettableReplay()) continue;

                    // MatchesTag is "this tag is the argument or a descendant of it"; exclude the container itself.
                    const FGameplayTag DescendantTag = Descendant->GetContextualTag();
                    if (!DescendantTag.IsValid() || DescendantTag == NodeTag || !DescendantTag.MatchesTag(NodeTag)) continue;

                    Descendants.AddUnique(DescendantTag);
                }
                for (FGameplayTag Descendant : Descendants)
                {
                    ResetQuestRunState(Descendant);
                    if (!StillPreparing()) return;
                }
                UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("[Resettable] '%s' replay reset %d descendant(s) eagerly"),
                    *NodeTag.ToString(), Descendants.Num());
            }
        }
    }

    switch (Decision)
    {
    case EQuestActivationGuardDecision::RefuseBlocked:
        // Block gate - orthogonal to lifecycle. Block intentionally allows the giver-gate fire (so the giver stays
        // visible and the player can attempt to interact) but refuses the actual SetQuestLive transition. This mirrors
        // HandleGiveQuestEvent's blocker check at the give step: gives on Blocked quests are refused with FQuestGive-
        // BlockedEvent, and direct/cascade activations on Blocked quests are refused here. Together these make Block a
        // pure re-initiation gate that doesn't disable targets/givers (those are SetQuestDeactivated's job).
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ActivateNodeByTag: '%s' skipped - Blocked (re-initiation refused, giver/targets untouched)"),
            *NodeTagName.ToString());

        return Refuse(EQuestActivationBlocker::Blocked);

    case EQuestActivationGuardDecision::GiverGateFire:
    {
        // Giver gate - sets PendingGiver state, publishes FQuestActivatedEvent (always) plus FQuestEnabledEvent if
        // prereqs are already satisfied, and registers an EnablementWatch when prereqs are non-Always so the gate can
        // re-publish Enabled when leaves satisfy mid-PendingGiver. Block is intentionally NOT pre-checked - Block-on-
        // giver-gated quests still publishes the activation events so the giver stays visible/interactive.
        //
        // State writes and watch registrations route the cascade's NodeTag through ResolveToCanonicalTag so every
        // call below targets the canonical ContextualTag the state subsystem's queries alias-walk to. Under
        // AuthoredGuid-dedupe the cascade's NodeTag may be an alias-key form; writing under that form leaves the
        // canonical fact missing and QueryQuestActivationBlockers returns NotPendingGiver despite the gate having
        // fired. Matches the canonical-resolution pattern used by the request-side BP handlers (HandleResolveRequest,
        // HandleNodeDeactivationRequest, etc.) and the Node->GetContextualTag() convention used by SetQuestLive /
        // SetQuestResolved at their respective call sites.
        const FGameplayTag CanonicalTag = ResolveToCanonicalTag(NodeTag);
        const FName CanonicalTagName = CanonicalTag.GetTagName();

        Instance->PendingActivationContext = Context;
        Instance->bWasGiverGated = true;
        // The pending offer itself is an activation, even before its objective exists.
        ++Instance->ActivationSerial;
        const auto Offer = CaptureRun(GetRunRoot(*Instance), Instance);
        const auto PrereqStatus = ObserveOffer(*Instance, CanonicalTag);
        if (!IsCurrentRun(Offer)) return;
        Admission.Revoke(Instance);
        SetQuestPendingGiver(CanonicalTag);
        if (!IsCurrentRun(Offer)) return;

        if (QuestSignalSubsystem)
        {
            FQuestEventPayload Attempt = AssembleEventContext(Instance, FQuestObjectiveTriggerContext(), &Context.IncomingParams);
            if (!IsCurrentRun(Offer)) return;
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestActivatedEvent(CanonicalTag, Attempt, PrereqStatus));
            if (!IsCurrentRun(Offer)) return;

            if (PrereqStatus.bSatisfied)
            {
                FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestEnabledEvent(CanonicalTag, Attempt));
                if (!IsCurrentRun(Offer)) return;
            }

            UE_LOG(LogSimpleQuestActivation, Log, TEXT("ActivateNodeByTag: '%s' (canonical '%s') gated by giver - Activated published, prereqs %s"),
                *NodeTagName.ToString(),
                *CanonicalTagName.ToString(),
                PrereqStatus.bSatisfied ? TEXT("satisfied (Enabled fired)") : TEXT("unmet (watching for satisfy)"));
        }
        return;
    }

    case EQuestActivationGuardDecision::ContainerReentry:
        // Container reentry - containers don't directly write the Live fact; their Live state derives from inner Step
        // state. Re-activating while already Live falls through to the full activation flow so HandleOnNodeStarted's
        // container branch processes Any-Outcome and per-path entries, records entry to UQuestStateSubsystem, and re-
        // publishes FQuestStartedEvent. Loop-back wires (own outer outcome → own Activate) and external fan-in both
        // route through here equivalently. Inner Step diamond guards handle idempotency for already-Live Steps.
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ActivateNodeByTag: '%s' re-activating container while %s"),
            *NodeTagName.ToString(),
            FQuestLifecycleQuery::IsLive(WorldState, NodeTag) ? TEXT("live") : TEXT("pending giver"));
        break;

    case EQuestActivationGuardDecision::GiverGateSkipPathAware:
        // Path-aware giver-gate skip - for containers, all Steps reachable from the entered Activate pin (compile-time
        // populated by ComputeContainerReachability into UQuest::ReachableStepsByActivatePin) are already Live. There's
        // no work for the giver to enable, so skip the gate and fall through to normal activation. Covers loop-back
        // wires, fan-in re-entry, and any case where the entered path's targets are already running - preventing the
        // giver from spuriously re-firing each iteration.
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ActivateNodeByTag: '%s' giver-gate skipped - all reachable Steps from pin '%s' already Live"),
            *NodeTagName.ToString(),
            IncomingOutcomeTag.IsValid() ? *IncomingOutcomeTag.GetTagName().ToString() : TEXT("AnyOutcome"));
        break;

    case EQuestActivationGuardDecision::Proceed:
        // No diamond hit, no giver gate, not blocked - normal forward activation.
        break;

    case EQuestActivationGuardDecision::RefuseStepAlreadyLive:
    case EQuestActivationGuardDecision::RefuseStepAlreadyPendingGiver:
        // Unreachable - handled by the early-return block above. Listed explicitly so future enum additions force a
        // compiler -Wswitch warning if someone forgets to handle a new decision case.
        return;
    }

    Instance->PendingActivationContext = MoveTemp(Context);
    Instance->bBypassPrerequisitesOnce = bBypassPrerequisites;

    if (Instance->QueuesActivations())
    {
        Instance->PendingEntryActivations.Add(Instance->PendingActivationContext);
    }

    Instance->Activate(NodeTag);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("ActivateNodeByTag: '%s' activated (source '%s', outcome '%s')"),
        *NodeTagName.ToString(),
        *IncomingSourceTag.ToString(),
        *IncomingOutcomeTag.ToString());
}

void UQuestManagerSubsystem::LoadCompiledDisplayIni() const
{
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!StateSubsystem) return;

    // Path mirrors FSimpleQuestEditor::GetCompiledDisplayIniPath - worth factoring to a shared constant so write + read can't drift.
    const FString IniPath = FPaths::ConvertRelativePathToFull(FPaths::ProjectConfigDir() / TEXT("SimpleQuest/SimpleQuestCompiledDisplay.ini"));
    FString Content;
    if (!FFileHelper::LoadFileToString(Content, *IniPath))
    {
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("LoadCompiledDisplayIni: none at %s (first run / not yet compiled)"), *IniPath);
        return;
    }

    int32 Registered = 0, Loaded = 0;
    TArray<FString> Lines;
    Content.ParseIntoArrayLines(Lines);
    for (const FString& Line : Lines)
    {
        if (Line.IsEmpty() || Line[0] == TEXT(';') || Line[0] == TEXT('[')) continue;   // comment / section header

        int32 EqualsIdx;
        if (!Line.FindChar(TEXT('='), EqualsIdx)) continue;
        const FGameplayTag Tag = UGameplayTagsManager::Get().RequestGameplayTag(FName(*Line.Left(EqualsIdx)), false);
        if (!Tag.IsValid()) continue;

        // ReadFromBuffer consumes one whole FText literal (quoted or NSLOCTEXT - even if its source contains '|'),
        // returning the cursor just past it. Fields are pipe-separated; the remainder is the DisplayData soft path.
        const TCHAR* Cursor = *Line + EqualsIdx + 1;
        FText DisplayName, Description;
        Cursor = FTextStringHelper::ReadFromBuffer(Cursor, DisplayName, nullptr, /*PackageNamespace*/ nullptr, /*bRequiresQuotes*/ true);
        if (!Cursor || *Cursor != TEXT('|')) continue;
        Cursor = FTextStringHelper::ReadFromBuffer(Cursor + 1, Description, nullptr, nullptr, /*bRequiresQuotes*/ true);
        if (!Cursor || *Cursor != TEXT('|')) continue;
        const FString DataPath(Cursor + 1);   // remainder (may be empty)

        UQuestDisplayData* DisplayData = nullptr;
        if (!DataPath.IsEmpty())
        {
            DisplayData = Cast<UQuestDisplayData>(FSoftObjectPath(DataPath).TryLoad());   // eager sync; assets are small index leaves
            if (DisplayData) ++Loaded;
        }

        StateSubsystem->RegisterQuestTag(Tag);
        StateSubsystem->RegisterDisplayData(Tag, DisplayName, Description, DisplayData);
        ++Registered;
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("LoadCompiledDisplayIni: %d record(s), %d DisplayData asset(s) from %s"), Registered, Loaded, *IniPath);
}

double UQuestManagerSubsystem::QuestNow() const
{
    return QuestStateSubsystem ? QuestStateSubsystem->GetQuestTime() : 0.0;
}

void UQuestManagerSubsystem::ChainToNextNodes(UQuestNodeBase* Node, FGameplayTag OutcomeTag, FName PathIdentity, const FOriginatingEventID& OriginatingEventID, const FQuestObjectiveActivationParams& InheritedForward)
{
    if (!Node) return;

    const FContinuation Operation{*this, CaptureRun(GetRunRoot(*Node), Cast<UQuestStep>(Node))};

    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestManagerSubsystem_ChainToNextNodes);

    // Cycle guard: refuses recursive re-entry on the same node tag within a single synchronous chain.
    // Required because FireBoundaryCompletion now routes wrapper resolutions back through ChainToNextNodes
    // so wrapper outcome wires actually fire (closing the gap that broke outer-Quest-loops-on-itself topologies).
    // Without this guard, a degenerate authoring path - e.g., ActivationGroup wired entry→exit with no gating
    // step between, then the exit loops the parent wrapper - would stack-overflow because every iteration
    // synchronously re-enters the wrapper. Legitimate nested-wrapper recursion always climbs to outer tags
    // (Step → wrapper → grandparent), never revisits an in-flight tag, so this guard has no false positives.
    const FName NodeTagName = Node->GetContextualTag().GetTagName();
    if (ChainRecursionTags.Contains(NodeTagName))
    {
        UE_LOG(LogSimpleQuestActivation, Error,
            TEXT("ChainToNextNodes: synchronous cycle detected on '%s' outcome='%s' - aborting recursive re-entry. ")
            TEXT("This means a single chain iteration completed without yielding to an external trigger and looped ")
            TEXT("back to the same node. Common causes: (a) ActivationGroup wired entry→exit with no gating step ")
            TEXT("between, then the exit loops the parent's Activate; (b) an Objective that calls CompleteObjective ")
            TEXT("synchronously during initialization on a Step that loops on itself; (c) any equivalent topology ")
            TEXT("where one loop iteration runs to completion within a single call stack. Authoring fix: ensure ")
            TEXT("each iteration includes at least one node that waits for an external trigger (player input, ")
            TEXT("world event, timer) so the synchronous call stack breaks between iterations."),
            *NodeTagName.ToString(), *OutcomeTag.ToString());
        return;
    }
    ChainRecursionTags.Add(NodeTagName);
    ON_SCOPE_EXIT { ChainRecursionTags.Remove(NodeTagName); };

    // Auto-derive PathIdentity from OutcomeTag when caller passes NAME_None. Preserves back-compat for any
    // direct C++ caller that hasn't been updated to thread PathIdentity through. Static K2 placements always
    // produce a PathIdentity matching OutcomeTag.GetTagName(), so this path is a no-op for them.
    const FName ResolvedPath = PathIdentity.IsNone() ? OutcomeTag.GetTagName() : PathIdentity;
    const TArray<FName>* PathNodes = Node->GetNextNodesForPath(ResolvedPath);
    const int32 PathCount = PathNodes ? PathNodes->Num() : 0;
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("ChainToNextNodes: '%s' outcome='%s' path='%s' - %d path + %d any-outcome downstream node(s)"),
        *Node->GetContextualTag().ToString(),
        *OutcomeTag.ToString(),
        *ResolvedPath.ToString(),
        PathCount,
        Node->GetNextNodesOnAnyOutcome().Num());

    if (Node->GetContextualTag().IsValid())
    {
        // Retire the completing activation before resolution can synchronously start its successor.
        if (!RetireWaits(Node->GetContextualTag(), Operation.Owner) || !Operation.IsCurrent()) return;
        SetQuestResolved(Operation.Owner, Node->GetContextualTag(), OutcomeTag, ResolvedPath, EQuestResolutionSource::Graph,
            OriginatingEventID, Node->IsContainerNode());
    }

    if (!Operation.IsCurrent()) return;
    PublishQuestEndedEvent(Node, OutcomeTag, EQuestResolutionSource::Graph, FQuestEventPayload(), InheritedForward);
    if (!Operation.IsCurrent()) return;

    /**
     * Thread this node's compiled ContextualTag (as FName) forward as IncomingSourceTag so any Quest destination in the next layer
     * can filter its source-qualified entries against the originator of this outcome.
     */
    const FName SourceTagName = Node->GetContextualTag().GetTagName();

    // Gather forward params from the completing step (designer-supplied via CompleteObjectiveWithOutcome)
    // and build the OriginChain extension (received chain + this step's tag) so downstream steps see the full history.
    // Seed forward parameters (activation context) from the inherited payload instead of default-constructing.
    FQuestObjectiveActivationParams ForwardPayload = InheritedForward;
    TArray<FGameplayTag> ForwardChain = InheritedForward.OriginChain;
    
    // A step still overrides with its own params.
    if (const UQuestStep* CompletingStep = Cast<UQuestStep>(Node))
    {
        ForwardPayload = CompletingStep->GetCompletionForwardParams();
        ForwardChain = CompletingStep->GetReceivedRuntimeContext().IncomingParams.OriginChain;
    }
    if (Node->GetContextualTag().IsValid())
    {
        ForwardChain.Add(Node->GetContextualTag());
    }
    ForwardPayload.OriginTag = Node->GetContextualTag();
    ForwardPayload.OriginChain = ForwardChain;
    ForwardPayload.OriginatingEventID = OriginatingEventID;

    // *** ONE ACTIVATION PER DESTINATION PER COMPLETION. *** A destination reachable from BOTH the resolved path and
    // the Any-Outcome route appears in both lists below, and each loop activates unconditionally - so a Grant Rewards
    // node wired to an outcome pin AND to Any Outcome was reached twice and paid twice. Wiring two routes into one node
    // asks for one arrival, not two. Scoped to this call, so a later completion activates the same destination again as
    // normal - this dedupes a single cascade, not the node's lifetime.
    TSet<FName> ActivatedThisCompletion;

    auto StampAndActivate = [this, &ForwardPayload, &ForwardChain, OutcomeTag, SourceTagName, &Node, &OriginatingEventID, &ActivatedThisCompletion](const FName& DestTagName)
    {
        bool bAlreadyActivated = false;
        ActivatedThisCompletion.Add(DestTagName, &bAlreadyActivated);
        if (bAlreadyActivated)
        {
            UE_LOG(LogSimpleQuestActivation, Verbose,
                TEXT("ChainToNextNodes: '%s' is reachable from both the resolved path and Any-Outcome - activating once."),
                *DestTagName.ToString());
            return;
        }

        FQuestObjectiveRuntimeContext Context;
        Context.IncomingOutcomeTag = OutcomeTag;
        Context.IncomingParams = ForwardPayload;
        Context.IncomingParams.OriginTag = Node->GetContextualTag();
        Context.IncomingParams.OriginChain = ForwardChain;
        Context.IncomingParams.OriginatingEventID = OriginatingEventID;
        ActivateWithContext(DestTagName, EQuestActivationProvenance::ChainCascade, MoveTemp(Context), SourceTagName);
    };

    // *** DEACTIVATIONS RUN BEFORE ACTIVATIONS. *** An outcome pin wired to a Deactivate input means "when this
    // resolves, stop that node." Ordered ahead of the chain below so a completion that closes one branch and opens
    // another leaves the board clear before the new content arrives. SetQuestDeactivated's cascade-visited guard
    // makes a destination named by both the path and the Any-Outcome route a no-op the second time.
    if (const FQuestNodeTagList* PathDeactivations = Node->GetNextNodesToDeactivateByPath().Find(ResolvedPath))
    {
        if (!Operation.Deactivate(PathDeactivations->NodeTags)) return;
    }
    if (!Operation.Deactivate(Node->GetNextNodesToDeactivateOnAnyOutcome())) return;

    // Named-outcome path. PublishGraphResolutions fires unconditionally for the path's ExitedGraphTags - the
    // earlier BC-empty gate was based on the premise that the wrapper's alias-publish would cover the inner
    // asset's identity, but LinkedQuestline wrappers carry no alias to the inner asset identity in the current
    // compile model (the wrapper sits at the outer compile level with empty AssetScopedAliasPrefixes). Each
    // ChainToNextNodes layer publishes its own compile-context asset identity (Step → inner asset, wrapper →
    // outer asset); the inner-first cascade ordering invariant is preserved by the natural top-down call order.
    // Boundary completions fire next so wrapper Path facts exist before destination prereq evaluation runs;
    // direct downstream destinations activate last.
    const auto Dispatch = [&](const auto& Resolutions, const auto& Boundaries, const auto& Targets)
    {
        if (!Operation.IsCurrent()) return;
        PublishGraphResolutions(*Node, Resolutions, EQuestResolutionSource::Graph, ForwardPayload);
        if (!Operation.Visit(Boundaries, [&](const FQuestBoundaryCompletion& BC)
        {
            FireWrapperBoundaryCompletion(BC, OriginatingEventID, ForwardPayload);
        })) return;
        Operation.Visit(Targets, StampAndActivate);
    };
    if (const auto* Path = Node->GetNextNodesByPath().Find(ResolvedPath))
        Dispatch(Path->ResolvedGraphs, Path->BoundaryCompletions, Path->NodeTags);
    Dispatch(Node->GetResolvedGraphsOnAnyOutcome(), Node->GetBoundaryCompletionsOnAnyOutcome(), Node->GetNextNodesOnAnyOutcome());
}

TArray<FQuestRewardPreview> UQuestManagerSubsystem::ResolveAdvertisedRewards(FGameplayTag ContentTag, FName PathIdentity, AActor* Viewer, bool bIncludeAnyOutcome) const
{
    const UQuestNodeBase* Owner = LoadedNodeInstances.FindRef(ContentTag.GetTagName());
    if (!Owner)
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ResolveAdvertisedRewards: no loaded node for tag '%s'"), *ContentTag.ToString());
        return {};
    }

    TArray<FQuestRewardPreview> Previews = UQuestRewardNode::ResolveAdvertisedFromManifest(
        Owner->GetReachableRewardsByPath(), LoadedNodeInstances, PathIdentity, Viewer, bIncludeAnyOutcome, ContentTag);

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ResolveAdvertisedRewards: tag '%s' path '%s' (merge=%d) -> %d preview(s)"),
        *ContentTag.ToString(), *PathIdentity.ToString(), bIncludeAnyOutcome ? 1 : 0, Previews.Num());

    return Previews;
}

const FQuestCompiledQuestlineRewards* UQuestManagerSubsystem::FindRegisteredQuestlineRewards(FName RootIdentity, FName RewardIdentity) const
{
    const FQuestRegisteredRewards* Registered = RegisteredQuestlineRewards.Find(RootIdentity);
    return Registered ? Registered->ByIdentity.Find(RewardIdentity) : nullptr;
}

TMap<FGameplayTag, FQuestRewardPreviewList> UQuestManagerSubsystem::ResolveQuestlineRewards(FGameplayTag QuestlineTag, AActor* Viewer) const
{
    TMap<FGameplayTag, FQuestRewardPreviewList> Out;

    FGameplayTag IdentityTag = QuestlineTag;
    const FQuestCompiledQuestlineRewards* Compiled = nullptr;
    if (const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestlineTag.GetTagName());
        Node && Node->LinkedInnerIdentityTag.IsValid())
    {
        IdentityTag = Node->LinkedInnerIdentityTag;
        Compiled = FindRegisteredQuestlineRewards(RegisteredNodeOwners.FindRef(Node).RewardRoot, IdentityTag.GetTagName());
    }
    else if (LiveGraphsByIdentity.Contains(QuestlineTag))
    {
        Compiled = FindRegisteredQuestlineRewards(QuestlineTag.GetTagName(), QuestlineTag.GetTagName());
    }
    else
    {
        // An asset identity without a standalone instance can identify one embedded version only.
        for (const auto& Root : RegisteredQuestlineRewards)
        {
            if (const FQuestCompiledQuestlineRewards* Candidate = Root.Value.ByIdentity.Find(QuestlineTag.GetTagName()))
            {
                if (Compiled)
                {
                    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("Query rewards by placement for '%s' to choose the registered version."),
                        *QuestlineTag.ToString());
                    return Out;
                }
                Compiled = Candidate;
            }
        }
    }

    if (!Compiled) return Out;

    for (const TPair<FGameplayTag, FQuestRewardSet>& Pair : Compiled->RewardsByOutcome)
    {
        FQuestRewardPreviewList List;
        for (const TObjectPtr<UQuestRewardBase>& Reward : Pair.Value.Rewards)
        {
            if (Reward) List.Previews.Append(Reward->DispatchDescribeReward(Viewer, IdentityTag));
        }
        if (List.Previews.Num() > 0) Out.Add(Pair.Key, MoveTemp(List));
    }
    return Out;
}

TMap<FGameplayTag, FQuestRewardPreviewList> UQuestManagerSubsystem::ResolveAllRewards(FGameplayTag Tag, AActor* Viewer) const
{
    TMap<FGameplayTag, FQuestRewardPreviewList> Out;

    // ── Channel 1: rewards wired into nodes, from this tag's reachability manifest ──
    if (const UQuestNodeBase* Owner = LoadedNodeInstances.FindRef(Tag.GetTagName()))
    {
        UGameplayTagsManager& TagManager = UGameplayTagsManager::Get();
        for (const TPair<FName, FQuestReachableRewards>& Pair : Owner->GetReachableRewardsByPath())
        {
            // *** THE ANY-OUTCOME BUCKET IS A KEY NOW, NOT SOMETHING FOLDED INTO THE NAMED ONES. *** Delivery treats
            // the two as disjoint sets that BOTH fire - PublishGraphResolutions grants the resolved outcome's set and
            // the Any-Outcome set in separate calls - so a query that duplicated one into the other would report a
            // total no completion ever pays. It also matches how questline-level rewards have always been keyed.
            const FGameplayTag OutcomeTag = Pair.Key.IsNone()
                ? TAG_Outcome_AnyOutcome.GetTag()
                : TagManager.RequestGameplayTag(Pair.Key, false);
            if (!OutcomeTag.IsValid()) continue;   // dynamic PathName - no author-time outcome tag to key on

            TArray<FQuestRewardPreview> Previews = UQuestRewardNode::ResolveAdvertisedFromManifest(
                Owner->GetReachableRewardsByPath(), LoadedNodeInstances, Pair.Key, Viewer, false, Tag);
            if (Previews.Num() > 0) Out.FindOrAdd(OutcomeTag).Previews.Append(MoveTemp(Previews));
        }
    }

    // ── Channel 2: the questline's own completion rewards ──
    // Delegated rather than reimplemented: ResolveQuestlineRewards already resolves a linked placement's CONTEXTUAL
    // tag to the inner asset IDENTITY through LinkedInnerIdentityTag. That bridge is the thing this merge exists to
    // hide from callers, and there is no reason for two copies of it.
    TMap<FGameplayTag, FQuestRewardPreviewList> QuestlineLevel = ResolveQuestlineRewards(Tag, Viewer);
    for (TPair<FGameplayTag, FQuestRewardPreviewList>& Pair : QuestlineLevel)
    {
        Out.FindOrAdd(Pair.Key).Previews.Append(MoveTemp(Pair.Value.Previews));
    }

    // One line rather than silence: an empty result has several causes and they are indistinguishable to a caller.
    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("ResolveAllRewards: '%s' -> %d outcome(s)%s"),
        *Tag.ToString(), Out.Num(),
        Out.IsEmpty() && !LoadedNodeInstances.Contains(Tag.GetTagName())
            ? TEXT(" (no loaded node for this tag - is the questline running?)") : TEXT(""));

    return Out;
}

TMap<FGameplayTag, FQuestRewardPreviewList> UQuestManagerSubsystem::ResolveAllAdvertisedRewardsByOutcome(FGameplayTag ContentTag, AActor* Viewer) const
{
    TMap<FGameplayTag, FQuestRewardPreviewList> Out;

    const UQuestNodeBase* Owner = LoadedNodeInstances.FindRef(ContentTag.GetTagName());
    if (!Owner) return Out;

    UGameplayTagsManager& TagManager = UGameplayTagsManager::Get();

    // One entry per STATIC-outcome path; each gets that path's rewards + the any-outcome bucket merged in (any-outcome
    // fires on every completion). Dynamic PathNames (PathIdentity not a registered tag) and NAME_None itself are skipped
    // as map keys - see the boundary-approach caveat on the header.
    for (const TPair<FName, FQuestReachableRewards>& Pair : Owner->GetReachableRewardsByPath())
    {
        if (Pair.Key.IsNone()) continue;   // the any-outcome bucket is merged INTO each outcome below, not a key itself

        const FGameplayTag OutcomeTag = TagManager.RequestGameplayTag(Pair.Key, false);
        if (!OutcomeTag.IsValid()) continue;   // dynamic PathName - no outcome tag, not BP-previewable

        // Same shared walk the point queries use: this outcome's path + the any-outcome bucket (merge=true).
        TArray<FQuestRewardPreview> Previews = UQuestRewardNode::ResolveAdvertisedFromManifest(
            Owner->GetReachableRewardsByPath(), LoadedNodeInstances, Pair.Key, Viewer, true, ContentTag);

        if (Previews.Num() > 0)
        {
            FQuestRewardPreviewList List;
            List.Previews = MoveTemp(Previews);
            Out.Add(OutcomeTag, MoveTemp(List));
        }
    }
    return Out;
}

void UQuestManagerSubsystem::SetQuestDeactivated(FGameplayTag QuestTag, EDeactivationSource Source, const FQuestEventPayload& Context)
{
    if (!QuestTag.IsValid() || !WorldState) return;
    UQuestNodeBase* const Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    UQuestlineGraph* const Root = Node ? GetRunRoot(*Node) : LiveGraphsByIdentity.FindRef(QuestTag).Get();
    FQuestRunToken Run = CaptureRun(Root, Cast<UQuestStep>(Node));

    // A teardown can supersede a gameplay transition from inside the objective callback. It has no graph fan-out.
    Admission.Revoke(Node);
    const bool bCascades = Source != EDeactivationSource::RunEnded;
    if (bCascades)
    {
        FDeactivationCascade& Cascade = DeactivationCascades.FindOrAdd(Run.Session);
        if (Cascade.Visited.Contains(QuestTag)) return;
        Cascade.Visited.Add(QuestTag);
        ++Cascade.Depth;
    }
    ON_SCOPE_EXIT
    {
        if (bCascades && --DeactivationCascades.FindChecked(Run.Session).Depth == 0) DeactivationCascades.Remove(Run.Session);
    };

    // Pass-through: no Live/PendingGiver lifecycle of our own to interrupt, but still relay the teardown to
    // wired-downstream nodes. No fact write, no FQuestDeactivatedEvent, no activate-on-deactivation - an inactive
    // node forwards the cascade without claiming a transition it never made.
    if (!HasPlacementWork(QuestTag))
    {
        if (Node && Node->IsAwaitingPrerequisite())
        {
            if (UQuest* Quest = Cast<UQuest>(Node)) Quest->DeactivateInternal(QuestTag);
            else Node->CancelDeferredActivation();
        }
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestDeactivated: '%s' not active - forwarding deactivate cascade only (pass-through)"), *QuestTag.ToString());
        // A run ending relays nothing: its teardown reaches every node of the run itself.
        if (bCascades && IsCurrentRun(Run)) CascadeDeactivation(QuestTag, Source);
        return;
    }

    // Snapshot Deactivated state before doing the cleanup work. Live/PendingGiver + Deactivated co-occurring is an
    // inconsistent state - normal flow has ActivateNodeByTag clearing Deactivated before SetQuestLive runs, so the
    // two should never be both asserted. If they are (manual fact write, save/load round-trip, race in a callback),
    // we still need to clear Live / PendingGiver - that's the actual point of deactivation. We just skip
    // re-asserting Deactivated (would bump the WorldState ref-count, leaving Deactivated pinned past a future
    // ClearBlocked / similar) and the FQuestDeactivatedEvent re-publish (subscribers already saw the original
    // transition).
    const bool bWasAlreadyDeactivated = HasPlacementFact(QuestTag, EQuestStateLeaf::Deactivated);
    if (bWasAlreadyDeactivated)
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("SetQuestDeactivated: '%s' had Live or PendingGiver AND Deactivated asserted simultaneously - inconsistent state; clearing active facts, skipping Deactivated fact-write + event re-publish"),
            *QuestTag.ToString());
    }
    
    
	UE_LOG(LogSimpleQuestActivation, Log, TEXT("SetQuestDeactivated: '%s' source=%s"),
		*QuestTag.ToString(),
		LexToString(Source));

    // PendingGiver cleanup. Don't mutate RegisteredGiverQuestTags - it's the structural "this quest has a giver"
    // set, sticky across the session. After deactivation, the next activation re-engages the giver gate
    // normally because the tag is still in the set.
    if (HasPlacementFact(QuestTag, EQuestStateLeaf::PendingGiver))
    {
        Run = ClearQuestPendingGiver(QuestTag);
        if (!IsCurrentRun(Run)) return;
    }

    // Enablement watch cleanup: Defensive against entry persisting after deactivation.
    ClearEnablementWatch(QuestTag);
    if (!IsCurrentRun(Run)) return;

    // Active node cleanup: Use Node instead of redundant lookup
    if (HasPlacementFact(QuestTag, EQuestStateLeaf::Live))
    {
        // Release the outgoing activation's handles before user code may rearm this step.
        if (!RetireWaits(QuestTag, Run)) return;

        if (Node)
        {
            // DeactivateInternal invalidates the old activation. Own only its teardown, never
            // a new activation created by an interruption callback or a fact listener.
            const auto GraphRun = CaptureRun(Root);
            Node->DeactivateInternal(QuestTag);
            if (!IsCurrentRun(GraphRun)) return;
            auto* Step = Cast<UQuestStep>(Node);
            if (Step && Step->GetLiveObjective() && !Step->GetLiveObjective()->HasCompleted()) return;
            Run = CaptureRun(Root, Step);
        }

        // Only Steps clear the Live fact directly. Containers' Live is derived from inner Step state; the cascading
        // deactivation routed through NextNodesToDeactivateOnDeactivation will eventually deactivate inner Steps, and
        // each Step's SetQuestDeactivated walks its ancestors to re-derive container Live. Skipping the direct removal
        // here preserves the invariant that container Live always reflects inner Step state, even briefly between this
        // method and the inner-Step cascade.
        if (!Node || !Node->IsContainerNode())
        {
            RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Live);
            if (!IsCurrentRun(Run)) return;
        }
    }

    // Live and PendingGiver both contribute to container liveness. Recompute once after cancellation.
    if (auto* Step = Cast<UQuestStep>(Node))
    {
        DeriveAllAncestorContainersForStep(Step);
        if (!IsCurrentRun(Run)) return;
    }

    // Skip the Deactivated fact write + event publish if Deactivated was already asserted (the ref-count bump
    // would prevent a future ClearBlocked from fully clearing Deactivated; the event re-publish would deliver a
    // duplicate signal). Live / PendingGiver cleanup above ran unconditionally - that's the actual point of this
    // function.
    if (!bWasAlreadyDeactivated)
    {
        MarkQuestDeactivated(QuestTag, Node, Source, Context);
    }

    // Relay the teardown downstream after our own deactivation. Same call the pass-through branch makes, so active
    // and inactive nodes forward identically - moved off the bus event so the no-publish path still cascades. A run
    // ending relays nothing: its teardown reaches every node of the run itself.
    if (bCascades && IsCurrentRun(Run))
    {
        CascadeDeactivation(QuestTag, Source);
    }
}

void UQuestManagerSubsystem::MarkQuestDeactivated(FGameplayTag QuestTag, UQuestNodeBase* Node, EDeactivationSource Source, const FQuestEventPayload& Context)
{
    const FQuestRunToken Run = CaptureRun(Node ? GetRunRoot(*Node) : LiveGraphsByIdentity.FindRef(QuestTag).Get(), Node);
    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Deactivated);
    if (!QuestSignalSubsystem || !IsCurrentRun(Run)) return;

    // Publish with context. Caller-supplied Context (from BP request) overlays onto the framework-assembled
    // context when a Node is loaded - Instigator / CustomData / lineage from the request layer in; NodeInfo
    // stays from assembly. No-Node fallback path uses the request Context directly (nothing else to merge).
    if (Node)
    {
        FQuestEventPayload EffectiveContext = OverlayCallerContext(AssembleEventContext(Node, FQuestObjectiveTriggerContext()), Context);
        if (Source != EDeactivationSource::RunEnded) EffectiveContext.OriginatingEventID = MakeOriginatingEventID(Node);
        FQuestDeactivatedEvent Event(QuestTag, Source, EffectiveContext);
        Event.Run = Run;
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, Event);
        // The observer event is never an instruction to execute the graph.
        if (IsCurrentRun(Run)) HandleNodeDeactivatedEvent(QuestTag, Event);

        // Trigger-side wrap on interruption. Steps only - containers don't host trigger components. FinalContext
        // empty because deactivation has no specific fire driving it; OutcomeTag invalid for the same reason.
        if (IsCurrentRun(Run) && Node->IsStepNode())
        {
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestTriggerDeactivatedEvent(
                QuestTag, EQuestTriggerEndReason::Interrupted, FGameplayTag(), FQuestObjectiveTriggerContext()));
        }
    }
    else
    {
        // Fallback - no instance loaded under this tag. Single publish preserves observability.
        FQuestDeactivatedEvent Event(QuestTag, Source, Context);
        Event.Run = Run;
        QuestSignalSubsystem->PublishMessage(QuestTag, Event);
    }
}

void UQuestManagerSubsystem::CascadeDeactivation(FGameplayTag QuestTag, EDeactivationSource Source)
{
    UQuestNodeBase* const Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    UQuestlineGraph* const Graph = Node ? GetRunRoot(*Node) : LiveGraphsByIdentity.FindRef(QuestTag).Get();
    const FContinuation Operation{*this, CaptureRun(Graph)};

    if (Node)
    {
        Operation.Deactivate(Node->GetNextNodesToDeactivateOnDeactivation(), Source);
        return;
    }

    // No instance at this tag, which is the top-level questline case: UQuestlineNode_Entry mints no runtime node, so
    // an asset's identity tag has facts and publishes but nothing to dispatch through. Its Entry routing lives on the
    // asset instead, reachable through the by-identity registry RegisterQuestlineGraph already maintains.
    // BOTH halves run here. The activate half has nowhere else to go either - HandleNodeDeactivatedEvent is
    // subscribed per node, and an identity tag has no subscription to deliver to.
    const FQuestlineRegistration* Registration = Graph ? RegisteredQuestlines.Find(Graph) : nullptr;
    if (!Registration) return;

    const TArray<FName> ActivateTags = Registration->EntryDeactivatedActivateTags;
    const TArray<FName> DeactivateTags = Registration->EntryDeactivatedDeactivateTags;
    const int32 ActivateCount = ActivateTags.Num();
    const int32 DeactivateCount = DeactivateTags.Num();
    if (ActivateCount == 0 && DeactivateCount == 0) return;

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("CascadeDeactivation: questline '%s' - activating %d, cascading deactivation to %d"),
        *QuestTag.ToString(), ActivateCount, DeactivateCount);

    FQuestObjectiveRuntimeContext Context;
    Context.IncomingParams.OriginatingEventID = MakeOriginatingEventID(nullptr);
    if (!Operation.Visit(ActivateTags, [&](FName Tag)
    {
        ActivateWithContext(Tag, EQuestActivationProvenance::DeactivationCascade, Context, QuestTag.GetTagName());
    })) return;
    Operation.Deactivate(DeactivateTags, Source);
}

void UQuestManagerSubsystem::HandleNodeDeactivatedEvent(FGameplayTag Channel, const FQuestDeactivatedEvent& Event)
{
    // This private transition is only entered from the accepted cancellation.
    const FName TagName = Channel.GetTagName();
    TObjectPtr<UQuestNodeBase>* NodePtr = LoadedNodeInstances.Find(TagName);
    if (!NodePtr) return;

    UQuestNodeBase* Node = *NodePtr;
    const FQuestRunToken Run = CaptureRun(GetRunRoot(*Node), Cast<UQuestStep>(Node));
    
    // A run ending is a teardown, not a gameplay transition: nothing wired to Deactivated → Activate fires for it.
    if (Event.Source == EDeactivationSource::RunEnded)
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleNodeDeactivatedEvent: '%s' - run ended, %d activate-on-deactivation route(s) not fired"),
            *Channel.ToString(),
            Node->GetNextNodesOnDeactivation().Num());
        return;
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleNodeDeactivatedEvent: '%s' - activating %d, cascading deactivation to %d"),
        *Channel.ToString(),
        Node->GetNextNodesOnDeactivation().Num(),
        Node->GetNextNodesToDeactivateOnDeactivation().Num());
    
    // Activate-on-deactivation only (Deactivated → Activate). This stays event-driven and therefore transition-only:
    // the FQuestDeactivatedEvent that lands here is published solely for nodes that actually deactivated, so a
    // pass-through node never fires a spurious handoff-activation. The Deactivated → Deactivate cascade moved to
    // SetQuestDeactivated (CascadeDeactivation) so it forwards on the pass-through path too.
    for (const FName& Tag : Node->GetNextNodesOnDeactivation())
    {
        if (!IsCurrentRun(Run)) return;
        FQuestObjectiveRuntimeContext Context;
        static_cast<FQuestContextBase&>(Context.IncomingParams) = Event.Payload;
        const FGameplayTag Source = Node->GetContextualTag();
        Context.IncomingParams.OriginTag = Source;
        if (Source.IsValid()) Context.IncomingParams.OriginChain.Add(Source);
        ActivateWithContext(Tag, EQuestActivationProvenance::DeactivationCascade, MoveTemp(Context), Source.GetTagName());
    }
}

void UQuestManagerSubsystem::PublishQuestEndedEvent(const UQuestNodeBase* Node, FGameplayTag OutcomeTag, EQuestResolutionSource Source, const FQuestEventPayload& ExternalContext, const FQuestObjectiveActivationParams& CompleterContext) const
{
    if (!QuestSignalSubsystem || !Node->GetContextualTag().IsValid()) return;

    FQuestObjectiveTriggerContext CompletionCtx;
    const FQuestObjectiveActivationParams* ActivationParams = nullptr;
    if (const UQuestStep* Step = Cast<UQuestStep>(Node))
    {
        CompletionCtx = Step->GetCompletionContext();
        if (Source == EQuestResolutionSource::Graph)
        {
            ActivationParams = &Step->GetReceivedRuntimeContext().IncomingParams;
        }
    }
    else
    {
        // Container end: no step-side completion context. Copy the attribution the ended event reads, from the completer
        // threaded across the boundary. TriggeredActor has no single-actor analog for a container, so it stays empty.
        CompletionCtx.Instigator = CompleterContext.Instigator;
        CompletionCtx.CustomData = CompleterContext.CustomData;
        CompletionCtx.CustomTag  = CompleterContext.CustomTag;
    }

    FQuestEventPayload Context = OverlayCallerContext(AssembleEventContext(Node, CompletionCtx, ActivationParams), ExternalContext);
    const auto Ending = CaptureRun(GetRunRoot(*Node), Cast<UQuestStep>(const_cast<UQuestNodeBase*>(Node)));
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestEndedEvent(Node->GetContextualTag(), OutcomeTag, Source, Context));

    // Trigger-side completion: per-fire Response(Completed) + per-lifecycle Deactivated(Completed). Steps only - containers
    // don't host trigger components. CompletionCtx echoes the fire context the objective drove completion with so trigger
    // subscribers' own-fire filter (TriggeredActor == GetOwner()) resolves on the round trip.
    if (IsCurrentRun(Ending) && Node->IsStepNode())
    {
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestTriggerResponseEvent(Node->GetContextualTag(), EQuestTriggerResolution::Completed, OutcomeTag, FGameplayTag(), CompletionCtx));
        if (!IsCurrentRun(Ending)) return;
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestTriggerDeactivatedEvent(Node->GetContextualTag(), EQuestTriggerEndReason::Completed, OutcomeTag, CompletionCtx));
    }
}

FQuestDispatchTargets
UQuestManagerSubsystem::CaptureActivationTargets(TConstArrayView<FGameplayTag> CanonicalTags, ETargetScope Scope) const
{
    // Aliases of one runtime instance are one target. Separate placements keep independent run tokens.
    TSet<UQuestNodeBase*> SeenInstances;
    FQuestDispatchTargets Targets;
    for (FGameplayTag Tag : CanonicalTags)
    {
        if (!Tag.IsValid()) continue;
        UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(Tag.GetTagName());
        if (!Instance || SeenInstances.Contains(Instance)) continue;
        // Commands addressed to an activation expire with that activation, even if the root stays live.
        if (Scope == ETargetScope::LiveObjective)
        {
            const auto* Step = Cast<UQuestStep>(Instance);
            if (!Step || !Step->GetLiveObjective() || Step->GetLiveObjective()->HasCompleted()) continue;
            Tag = Instance->GetContextualTag();
        }
        if (Scope == ETargetScope::PendingOffer && !HasPlacementFact(Tag, EQuestStateLeaf::PendingGiver)) continue;
        SeenInstances.Add(Instance);
        Targets.Emplace(Tag, CaptureRun(GetRunRoot(*Instance), Scope == ETargetScope::Run ? nullptr : Instance));
    }
    return Targets;
}

bool UQuestManagerSubsystem::IsOfferReady(FGameplayTag Tag) const
{
    if (!HasPlacementFact(Tag, EQuestStateLeaf::PendingGiver) || !QuestStateSubsystem) return false;
    const auto* Prepared = QuestStateSubsystem->CachedPrereqStatus.Find(Tag);
    return Prepared && Prepared->bSatisfied;
}

FQuestDispatchTargets UQuestManagerSubsystem::CaptureGiveTargets(FGameplayTag QuestTag) const
{
    const auto Canonical = QuestStateSubsystem ? QuestStateSubsystem->ResolveCanonicalTags(QuestTag) : TArray<FGameplayTag>{QuestTag};
    return CaptureActivationTargets(Canonical, ETargetScope::PendingOffer);
}

bool UQuestManagerSubsystem::HasCurrentActivationTarget(const FQuestDispatchTargets& Targets) const
{
    return Targets.ContainsByPredicate([this](const auto& Target) { return IsCurrentRun(Target.Value); });
}

void UQuestManagerSubsystem::VisitCurrentTargets(const FQuestDispatchTargets& Targets,
    TFunctionRef<void(FGameplayTag, const FQuestRunToken&)> Action) const
{
    for (const auto& [Tag, Run] : Targets)
        if (IsCurrentRun(Run)) Action(Tag, Run);
}

void UQuestManagerSubsystem::GiveEnabledQuests(UQuestGiverComponent& Giver, const FQuestObjectiveActivationParams& Context)
{
    if (!AllowsGameplayCommand()) return;
    // A listener on the request channel can run after our per-grant handler while this interaction is still advancing.
    const FQuestStateChange Updating(this);
    TArray<FQuestGivenEvent> Requests;
    TSet<FGameplayTag> Seen;
    for (FGameplayTag QuestTag : Giver.GetOfferOrder())
    {
        if (!QuestTag.IsValid() || Seen.Contains(QuestTag)) continue;
        Seen.Add(QuestTag);
        auto Targets = CaptureGiveTargets(QuestTag);
        Targets.RemoveAll([this](const auto& Target) { return !IsOfferReady(Target.Key); });
        if (Targets.IsEmpty()) continue;
        auto& Request = Requests.Emplace_GetRef(QuestTag, Context);
        Request.AcceptedTargets.Emplace(MoveTemp(Targets));
    }

    // Earlier callbacks can change eligibility. Only deliver to placements that still belong to this interaction.
    for (auto& Request : Requests)
    {
        const FGameplayTag QuestTag = Request.GetQuestTag();
        if (Giver.GetQuestTagsToGive().HasTagExact(QuestTag) && QuestStateSubsystem && QuestStateSubsystem->QueryQuestActivationBlockers(QuestTag).IsEmpty()
            && Request.AcceptedTargets->ContainsByPredicate([this](const auto& Target)
            {
                return IsCurrentRun(Target.Value) && IsOfferReady(Target.Key);
            }))
        {
            Giver.SubmitGiveRequest(MoveTemp(Request));
        }
    }
}

void UQuestManagerSubsystem::HandleGiveQuestEvent(FGameplayTag Channel, const FQuestGivenEvent& Event)
{
    if (!AllowsGameplayCommand()) return;
    const FGameplayTag QuestTag = Event.GetQuestTag();
    if (!QuestTag.IsValid()) return;
    if (Event.AcceptedTargets.IsSet() && !HasCurrentActivationTarget(*Event.AcceptedTargets)) return;

    const FQuestStateChange Updating(this);
    // Blocker gate - quest-level identity check, evaluated against the input tag (the standalone-perspective form
    // the giver actor authored against). State subsystem owns blocker computation; we read its result. Refused
    // gives don't disrupt the quest's PendingGiver state.
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    TArray<FQuestActivationBlocker> Blockers;
    if (StateSubsystem)
    {
        Blockers = StateSubsystem->QueryQuestActivationBlockers(QuestTag);
    }
    if (!Blockers.IsEmpty())
    {
        FQuestGiveBlockedEvent Blocked(QuestTag, Blockers, Event.RequestId.IsValid() ? Event.Giver.Get() : Event.Params.Instigator.Get());
        Blocked.GiveRequestId = Event.RequestId;
        FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, QuestTag, LoadedNodeInstances, Blocked);

        // Build the debug warning message, showing each blocker in a bulleted list, with sub-bullets for specific unmet prereq leaves
        FString Message = FString::Printf(TEXT("HandleGiveQuestEvent: '%s' refused - %d blocker%s:"),
            *QuestTag.ToString(),
            Blockers.Num(),
            Blockers.Num() == 1 ? TEXT("") : TEXT("s"));

        // Bullet per blocker
        const UEnum* BlockerEnum = StaticEnum<EQuestActivationBlocker>();
        for (const FQuestActivationBlocker& Blocker : Blockers)
        {
            const FString ReasonName = BlockerEnum
                ? BlockerEnum->GetNameStringByValue(static_cast<int64>(Blocker.Reason)) // drop the scope identifier with GetNameStringByValue
                : FString::FromInt(static_cast<int32>(Blocker.Reason));                 // fallback to the numeric index if lookup fails
            Message += FString::Printf(TEXT("\n  • %s"), *ReasonName);

            // Build sub-bullets for unmet prereqs
            if (Blocker.Reason == EQuestActivationBlocker::PrereqUnmet && !Blocker.UnsatisfiedLeafTags.IsEmpty())
            {
                for (const FGameplayTag& LeafTag : Blocker.UnsatisfiedLeafTags)
                {
                    Message += FString::Printf(TEXT("\n      - %s"), *LeafTag.ToString());
                }
            }
        }
        // Log it.
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("%s"), *Message);
        return;
    }

    // Resolve canonical tags so each placement (standalone + every aliased contextual) gets the give-completion
    // side effects independently. Single-instance case (no LinkedQuestline placements) collapses to one iteration.
    // Without this, a giver firing for a quest reached via a LinkedQuestline would only target the standalone
    // placement and leave the inlined contextual stuck in PendingGiver. RegisteredGiverQuestTags is the structural
    // "this quest has a giver" set, populated at startup and never mutated at runtime; bBypassGiverGate=true on the
    // ActivateNodeByTag below routes past the gate without re-entering PendingGiver while leaving the set intact
    // for the next loop iteration / external re-activation.
    const auto Targets = Event.AcceptedTargets.IsSet() ? *Event.AcceptedTargets : CaptureGiveTargets(QuestTag);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleGiveQuestEvent: '%s' - clearing PendingGiver, activating %d placement(s) (CustomData %s, Instigator %s)"),
        *QuestTag.ToString(),
        Targets.Num(),
        Event.Params.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"),
        Event.Params.Instigator.IsValid() ? *Event.Params.Instigator->GetName() : TEXT("null"));

    VisitCurrentTargets(Targets, [&](FGameplayTag CanonicalTag, const FQuestRunToken&)
    {
        const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName());
        if (!Instance || !IsOfferReady(CanonicalTag)) return;

        const auto Grant = ClearQuestPendingGiver(CanonicalTag);
        if (!IsCurrentRun(Grant)) return;

        FQuestObjectiveRuntimeContext Context;
        Context.IncomingParams = Event.Params;
        Context.Giver = Event.RequestId.IsValid() ? Event.Giver : Event.Params.Instigator;
        Context.GiveRequestId = Event.RequestId;
        ActivateWithContext(CanonicalTag.GetTagName(), EQuestActivationProvenance::GiverGate, MoveTemp(Context), NAME_None, true);
    });
}

void UQuestManagerSubsystem::HandleActivationRequest(FGameplayTag Channel, const FQuestActivationRequestEvent& Event)
{
    if (!AllowsGameplayCommand()) return;
    const FGameplayTag QuestTag = Event.GetQuestTag();
    if (!QuestTag.IsValid()) return;

    const FQuestStateChange Updating(this);
    // Resolve canonical tags so a request authored against the standalone-perspective form (the natural BP-side
    // authoring tag) reaches every active placement - standalone + every aliased contextual. Without this, an
    // external RequestActivation against an alias-form tag only targets the standalone placement and leaves
    // inlined contextual placements stranded. Single-instance / non-aliased case collapses to one iteration.
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    TArray<FGameplayTag> CanonicalTags = StateSubsystem ? StateSubsystem->ResolveCanonicalTags(QuestTag) : TArray<FGameplayTag>{ QuestTag };

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleActivationRequest: '%s' - resolved to %d canonical(s) to try (CustomData %s)"),
        *QuestTag.ToString(),
        CanonicalTags.Num(),
        Event.Params.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"));

    const auto Targets = CaptureActivationTargets(CanonicalTags);
    VisitCurrentTargets(Targets, [&](FGameplayTag Target, const FQuestRunToken&)
    {
        FQuestObjectiveRuntimeContext Context;
        Context.IncomingParams = Event.Params;
        ActivateWithContext(Target.GetTagName(), EQuestActivationProvenance::ExternalAPI, MoveTemp(Context),
            NAME_None, false, Event.bBypassPrerequisites);
    });
    
    if (Targets.IsEmpty() && QuestSignalSubsystem)
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HandleActivationRequest: '%s' - no placements reached an activation (zero loaded instances among %d canonical(s))"),
            *QuestTag.ToString(), CanonicalTags.Num());

        FQuestEventPayload Payload;
        Payload.Instigator = Event.Params.Instigator;
        Payload.CustomData = Event.Params.CustomData;
        Payload.OriginTag = Event.Params.OriginTag;
        Payload.OriginChain = Event.Params.OriginChain;
        Payload.OriginatingEventID = Event.Params.OriginatingEventID;
        // Payload.NodeInfo stays default (no node identity to forward for UnknownQuest).

        PublishUnknownQuestFailure(QuestSignalSubsystem, LoadedNodeInstances, QuestTag.GetTagName(), Payload);
    }
}

void UQuestManagerSubsystem::HandleBlockRequest(FGameplayTag Channel, const FQuestBlockRequestEvent& Event)
{
    if (!AllowsGameplayCommand(&Event.Context)) return;
    // Bind the target once, before publishing any events that may replace the running objective.
    const FGameplayTag QuestTag = ResolveSingleCanonicalForMutation(Event.GetQuestTag(),
        Event.bExactPlacement ? EMutationScope::ExactPlacement : EMutationScope::PersistentAddress);
    if (!QuestTag.IsValid() || !WorldState) return;
    const FQuestRunToken Run = ObservePlacement(QuestTag);

    const FQuestStateChange Updating(this);
    // Block-side: idempotency guard at canonical perspective. Symmetric with the already-deactivated guard in
    // SetQuestDeactivated. Spamming a block request on an already-blocked quest would otherwise bump the
    // WorldState ref-count without reflecting a genuine state transition. Also gates FQuestBlockedEvent
    // broadcast so already-blocked re-applications stay silent at the event layer.
    if (HasPlacementFact(QuestTag, EQuestStateLeaf::Blocked))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleBlockRequest: '%s' skipped - already blocked"), *QuestTag.ToString());
    }
    else
    {
        if (!AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Blocked) || !IsCurrentRun(Run)) return;
        FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, QuestTag, LoadedNodeInstances, FQuestBlockedEvent(QuestTag, Event.Source, Event.Context));
        if (!IsCurrentRun(Run)) return;

        UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleBlockRequest: '%s' - Blocked fact added, FQuestBlockedEvent published (source=%s)"),
            *QuestTag.ToString(),
            Event.Source == EDeactivationSource::External ? TEXT("External") : TEXT("Internal"));
    }

    // A live target can still be interrupted if it was already blocked. Both phases belong to the same run.
    if (Event.bAlsoDeactivate && QuestSignalSubsystem && (Run.Node.IsValid() || Run.Root.IsValid()))
    {
        FQuestDeactivateRequestEvent Request(QuestTag, Event.Source, Event.Context);
        // A follow-up continues the original command, including its target and activation lifetime.
        Request.bExactPlacement = true;
        Request.Run = Run;
        QuestSignalSubsystem->PublishMessage(Tag_Channel_QuestDeactivateRequest, Request);
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleBlockRequest: '%s' - bAlsoDeactivate=true → published DeactivateRequest"),
            *QuestTag.ToString());
    }
}

void UQuestManagerSubsystem::HandleClearBlockRequest(FGameplayTag Channel, const FQuestClearBlockRequestEvent& Event)
{
    if (!AllowsGameplayCommand(&Event.Context)) return;
    // Resolve input to canonical so the Blocked-fact clear lands at the perspective the write went to.
    const FGameplayTag QuestTag = ResolveSingleCanonicalForMutation(Event.GetQuestTag(),
        Event.bExactPlacement ? EMutationScope::ExactPlacement : EMutationScope::PersistentAddress);
    if (!QuestTag.IsValid() || !WorldState) return;

    // Symmetric with the already-blocked guard in HandleBlockRequest. Also gates FQuestUnblockedEvent broadcast
    // so clear-on-already-unblocked stays silent at the event layer.
    if (!HasPlacementFact(QuestTag, EQuestStateLeaf::Blocked))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleClearBlockRequest: '%s' skipped - not currently blocked"), *QuestTag.ToString());
        return;
    }

    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    const FQuestRunToken Run = CaptureRun(Node ? GetRunRoot(*Node) : LiveGraphsByIdentity.FindRef(QuestTag).Get());
    const FQuestStateChange Updating(this);
    RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Blocked);
    if (!IsCurrentRun(Run)) return;
    // Deactivated intentionally not cleared: the target's Activate input clears it on re-entry.

    // Multi-channel publish - mirrors HandleBlockRequest's OnAllTagsForRequest path so subscribers on any
    // perspective of this Step (ContextualTag or any AssetScopedAliasTag) receive one callback via the
    // bus's per-subscriber dedupe. Without this, an observer subscribed via one perspective misses unblock
    // events published on a sibling perspective's canonical.
    FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, QuestTag, LoadedNodeInstances, FQuestUnblockedEvent(QuestTag, Event.Source, Event.Context));

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleClearBlockRequest: '%s' - Blocked fact cleared, FQuestUnblockedEvent published (source=%s)"),
        *QuestTag.ToString(),
        Event.Source == EDeactivationSource::External ? TEXT("External") : TEXT("Internal"));
}

void UQuestManagerSubsystem::HandleResolveRequest(FGameplayTag Channel, const FQuestResolveRequestEvent& Event)
{
    if (!AllowsGameplayCommand(&Event.Context)) return;
    // Resolve input to canonical so IsTerminal and SetQuestResolved target the perspective state facts live at.
    const FGameplayTag QuestTag = ResolveSingleCanonicalForMutation(Event.GetQuestTag());
    if (!QuestTag.IsValid() || !WorldState) return;

    // Override guard - skip if already in a terminal state unless designer explicitly opts in. Default-false
    // protects against accidental double-broadcast; opt-in true appends additively (never removes prior facts).
    if (!Event.bOverrideExisting && FQuestLifecycleQuery::IsTerminal(WorldState, QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("HandleResolveRequest: '%s' skipped - already in terminal state. Pass bOverrideExisting=true to append a new resolution entry additively."),
            *QuestTag.ToString());
        return;
    }
    
    const FQuestStateChange Updating(this);
    UQuestNodeBase* ResolvedNode = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    UQuestlineGraph* Root = ResolvedNode ? GetRunRoot(*ResolvedNode) : LiveGraphsByIdentity.FindRef(QuestTag).Get();
    const auto Owner = CaptureRun(Root);
    // EndRun retires the objective without the graph's Deactivated exit.
    if (!RetireWaits(QuestTag, CaptureRun(Root, ResolvedNode))) return;
    if (ResolvedNode)
    {
        ResolvedNode->EndRun();
        if (!IsCurrentRun(Owner)) return;
        if (auto* Step = Cast<UQuestStep>(ResolvedNode); Step && Step->GetLiveObjective()) return;
    }
    const auto Run = CaptureRun(Root, ResolvedNode);
    SetQuestResolved(Run, QuestTag, Event.OutcomeTag, NAME_None, EQuestResolutionSource::External);
    if (!IsCurrentRun(Run)) return;

    if (QuestSignalSubsystem)
    {
        if (UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName()))
        {
            PublishQuestEndedEvent(Node, Event.OutcomeTag, EQuestResolutionSource::External, Event.Context);
        }
        else
        {
            // Fully-dynamic flow - no node instance. Publish a minimal event without assembled Context.
            QuestSignalSubsystem->PublishMessage(QuestTag, FQuestEndedEvent(QuestTag, Event.OutcomeTag, EQuestResolutionSource::External, Event.Context));
        }
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleResolveRequest: '%s' resolved with outcome='%s' (override=%d)"),
        *QuestTag.ToString(), *Event.OutcomeTag.ToString(), Event.bOverrideExisting ? 1 : 0);
}

void UQuestManagerSubsystem::HandleQuestlineStartRequest(FGameplayTag Channel, const FQuestlineStartRequestEvent& Event)
{
    if (!Event.bRestoreFromSave && !AllowsGameplayCommand()) return;
    if (Event.Graph.IsNull())
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HandleQuestlineStartRequest: null graph reference, skipping"));
        return;
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleQuestlineStartRequest: '%s' - load and %s"),
        *Event.Graph.ToString(), Event.bRestoreFromSave ? TEXT("restore") : TEXT("activate"));

    const uint64 Generation = GetSessionGeneration();
    const FSoftObjectPath Requested = Event.Graph.ToSoftObjectPath();
    const FSoftObjectPath Path = Event.bRestoreFromSave ? Restore.Bindings.SourceFor(Requested) : Requested;
    uint64 StartGeneration = 0;
    if (Event.bRestoreFromSave)
    {
        ++Restore.ManualInFlight;
    }
    else
    {
        FPendingQuestlineStart& Start = PendingQuestlineStarts.FindOrAdd(Path);
        if (Start.Outstanding++ == 0) Start.Generation = ++NextStartGeneration;
        StartGeneration = Start.Generation;
    }
    LoadGraphForSession(Generation, Event.Graph,
        [this, Params = Event.Params, bRestore = Event.bRestoreFromSave, Path, Generation, StartGeneration](UQuestlineGraph* Graph)
        {
            if (!bRestore)
            {
                const FPendingQuestlineStart* Start = PendingQuestlineStarts.Find(Path);
                if (!Start || Start->Generation != StartGeneration) return;
            }
            ON_SCOPE_EXIT
            {
                if (Generation == GetSessionGeneration() && bRestore)
                {
                    --Restore.ManualInFlight;
                    Restore.Pending.Remove(Path);
                    if (!Graph) Restore.Failed.Add(Path);
                    TryFireAllDeferredCompletions();
                if (Generation == GetSessionGeneration()) FinishRestoringRoles();
                }
                else if (!bRestore)
                {
                    FPendingQuestlineStart* Start = PendingQuestlineStarts.Find(Path);
                    if (Start && Start->Generation == StartGeneration && --Start->Outstanding == 0)
                        PendingQuestlineStarts.Remove(Path);
                }
            };
            if (!Graph)
            {
                UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HandleQuestlineStartRequest: could not load graph '%s'."), *Path.ToString());
                return;
            }
            if (bRestore)
            {
                UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleQuestlineStartRequest: restoring '%s'"), *Graph->GetName());
                RestoreQuestlineFromSavePath(Graph, Path);
            }
            else
            {
                UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleQuestlineStartRequest: activating '%s'"), *Graph->GetName());
                ActivateQuestlineGraph(Graph, Params);
            }
        });
}

void UQuestManagerSubsystem::RegisterGiversFromAssetRegistry()
{
#if WITH_EDITOR
    for (TObjectIterator<UBlueprint> It; It; ++It)
    {
        const UBlueprint* Blueprint = *It;
        if (!Blueprint->GeneratedClass) continue;

        const AActor* CDO = Cast<AActor>(Blueprint->GeneratedClass->GetDefaultObject());
        if (!CDO) continue;

        const UQuestGiverComponent* GiverComp = CDO->FindComponentByClass<UQuestGiverComponent>();
        if (!GiverComp) continue;

        for (const FGameplayTag& Tag : GiverComp->GetQuestTagsToGive())
        {
            if (!Tag.IsValid()) continue;
            RegisteredGiverQuestTags.Add(Tag);
            UE_LOG(LogSimpleQuestActivation, Verbose,
                TEXT("UQuestManagerSubsystem::RegisterGiversFromAssetRegistry : registered giver for '%s' from '%s' (in-memory)"),
                *Tag.ToString(), *Blueprint->GetName());
        }
    }
#else
    IAssetRegistry& AR = FAssetRegistryModule::GetRegistry();

    FARFilter Filter;
    Filter.ClassPaths.Add(FTopLevelAssetPath(TEXT("/Script/Engine"), TEXT("Blueprint")));
    Filter.bRecursiveClasses = true;

    TArray<FAssetData> Blueprints;
    AR.GetAssets(Filter, Blueprints);

    for (const FAssetData& Asset : Blueprints)
    {
        FString TagValue;
        if (!Asset.GetTagValue(TEXT("QuestTagsToGive"), TagValue) || TagValue.IsEmpty())
            continue;

        TArray<FString> TagStrings;
        TagValue.ParseIntoArray(TagStrings, TEXT(","));

        for (const FString& TagStr : TagStrings)
        {
            const FGameplayTag ContextualTag = UGameplayTagsManager::Get().RequestGameplayTag(FName(*TagStr), false);
            if (!ContextualTag.IsValid())
            {
                UE_LOG(LogSimpleQuestActivation, Warning,
                    TEXT("UQuestManagerSubsystem::RegisterGiversFromAssetRegistry : tag '%s' is not registered - has the questline been compiled?"),
                    *TagStr);
                continue;
            }
            RegisteredGiverQuestTags.Add(ContextualTag);
            UE_LOG(LogSimpleQuestActivation, Verbose,
                TEXT("UQuestManagerSubsystem::RegisterGiversFromAssetRegistry : registered giver for '%s' from '%s' (asset registry)"),
                *ContextualTag.ToString(), *Asset.AssetName.ToString());
        }
    }
#endif
}

void UQuestManagerSubsystem::BuildListenerGroupIndex()
{
    IAssetRegistry& AR = FAssetRegistryModule::GetRegistry();

    FARFilter Filter;
    Filter.ClassPaths.Add(UQuestlineGraph::StaticClass()->GetClassPathName());
    Filter.bRecursiveClasses = true;

    TArray<FAssetData> Assets;
    AR.GetAssets(Filter, Assets);

    int32 IndexedAssetCount = 0;
    int32 IndexedTagCount = 0;
    for (const FAssetData& Asset : Assets)
    {
        FString TagValue;
        if (!Asset.GetTagValue(TEXT("ListenerGroupTags"), TagValue) || TagValue.IsEmpty()) continue;

        const FSoftObjectPath AssetPath(Asset.GetSoftObjectPath());

        TArray<FString> TagStrings;
        TagValue.ParseIntoArray(TagStrings, TEXT("|"), true);

        for (const FString& TagStr : TagStrings)
        {
            const FGameplayTag GroupTag = UGameplayTagsManager::Get().RequestGameplayTag(FName(*TagStr), false);
            if (!GroupTag.IsValid()) continue;

            GraphsByListenerGroupTag.FindOrAdd(GroupTag).AddUnique(AssetPath);
            ++IndexedTagCount;
        }
        ++IndexedAssetCount;
    }

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("BuildListenerGroupIndex: scanned %d UQuestlineGraph asset(s); indexed %d listener-bearing graph(s) under %d (GroupTag, graph) entries"),
        Assets.Num(),
        IndexedAssetCount,
        IndexedTagCount);
    bListenerGroupIndexReady = true;
}

void UQuestManagerSubsystem::OnAssetRegistryReady()
{
    if (bListenerGroupIndexReady) return;
    BuildListenerGroupIndex();
    PreloadCompiledRelations();
}

void UQuestManagerSubsystem::PreloadCompiledRelations()
{
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!StateSubsystem) return;

    IAssetRegistry& AR = FAssetRegistryModule::GetRegistry();
    FARFilter Filter;
    Filter.ClassPaths.Add(UQuestlineGraph::StaticClass()->GetClassPathName());
    Filter.bRecursiveClasses = true;
    TArray<FAssetData> Assets;
    AR.GetAssets(Filter, Assets);

    // Both tags are pipe-separated "Contextual=Other" pairs written by UQuestlineGraph::GetAssetRegistryTags at save. A pair
    // naming a tag that is no longer registered (an asset compiled against tags since removed) is skipped and counted.
    int32 Skipped = 0;
    auto ForEachPair = [&Skipped](const FAssetData& Asset, const TCHAR* TagKey, TFunctionRef<void(FGameplayTag, FGameplayTag)> Op)
    {
        FString Value;
        if (!Asset.GetTagValue(TagKey, Value) || Value.IsEmpty()) return;
        TArray<FString> Pairs;
        Value.ParseIntoArray(Pairs, TEXT("|"), true);
        for (const FString& PairStr : Pairs)
        {
            FString Left, Right;
            if (!PairStr.Split(TEXT("="), &Left, &Right)) { ++Skipped; continue; }
            const FGameplayTag Contextual = UGameplayTagsManager::Get().RequestGameplayTag(FName(*Left), false);
            const FGameplayTag Other      = UGameplayTagsManager::Get().RequestGameplayTag(FName(*Right), false);
            if (!Contextual.IsValid() || !Other.IsValid()) { ++Skipped; continue; }
            Op(Contextual, Other);
        }
    };

    // Pass 1 - every identity some asset places. Those assets' own compiles never run while they are placed, so their pairs
    // must not contribute: they would name spellings that are aliases in the root compile that does run.
    TSet<FName> PlacedIdentities;
    for (const FAssetData& Asset : Assets)
    {
        ForEachPair(Asset, TEXT("CompiledPlacementIdentities"), [&PlacedIdentities](FGameplayTag, FGameplayTag Identity)
        {
            PlacedIdentities.Add(Identity.GetTagName());
        });
    }

    // Pass 2 - relations from root assets only.
    int32 RootAssets = 0, AliasPairs = 0, IdentityPairs = 0;
    for (const FAssetData& Asset : Assets)
    {
        // An asset with no compiled identity has never been compiled and has nothing to preload; one that some other
        // asset places is not a root - its own compile never runs while it is placed.
        FString IdentityString;
        if (!Asset.GetTagValue(TEXT("CompiledIdentityTag"), IdentityString) || IdentityString.IsEmpty()) continue;
        if (PlacedIdentities.Contains(FName(*IdentityString))) continue;
        ++RootAssets;

        ForEachPair(Asset, TEXT("CompiledNodeAliases"), [&](FGameplayTag Contextual, FGameplayTag Alias)
        {
            StateSubsystem->RegisterAlias(Alias, Contextual);
            ++AliasPairs;
        });
        ForEachPair(Asset, TEXT("CompiledPlacementIdentities"), [&](FGameplayTag Contextual, FGameplayTag Identity)
        {
            StateSubsystem->RegisterPlacementIdentity(Identity, Contextual);
            ++IdentityPairs;
        });
    }

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("PreloadCompiledRelations: %d root asset(s) of %d scanned - %d alias pair(s), %d placement identit(y/ies) registered, %d pair(s) skipped (unregistered tag)"),
        RootAssets, Assets.Num(), AliasPairs, IdentityPairs, Skipped);
}

void UQuestManagerSubsystem::LoadGraphForSession(uint64 Session, const TSoftObjectPtr<UQuestlineGraph>& Graph,
    TFunction<void(UQuestlineGraph*)> Complete)
{
    if (!QuestStateSubsystem || Session != GetSessionGeneration()) return;
    auto Deliver = [this, Session, Graph, Complete = MoveTemp(Complete)]() mutable
    {
        auto Reply = [Owner = TWeakObjectPtr<UQuestManagerSubsystem>(this), Session, Graph, Complete = MoveTemp(Complete)]()
        {
            if (Owner.IsValid() && Owner->QuestStateSubsystem && Session == Owner->GetSessionGeneration()) Complete(Graph.Get());
        };
#if WITH_DEV_AUTOMATION_TESTS
        if (HoldLoadResponse)
        {
            auto Hold = MoveTemp(HoldLoadResponse);
            Hold(MoveTemp(Reply));
            return;
        }
#endif
        Reply();
    };
    if (Graph.Get() || Graph.IsNull()) { Deliver(); return; }
    UAssetManager::GetStreamableManager().RequestAsyncLoad(Graph.ToSoftObjectPath(),
        FStreamableDelegate::CreateWeakLambda(this, MoveTemp(Deliver)));
}

void UQuestManagerSubsystem::WarmReachableGraphs(UQuestlineGraph* Graph)
{
    if (!Graph) return;

    const uint64 Session = GetSessionGeneration();
    KnownLoadedGraphPaths.Add(FSoftObjectPath(Graph));

    TArray<FSoftObjectPath> ListenerPaths;
    for (const FGameplayTag& SetterTag : Graph->OutwardSetterGroupTags)
    {
        GetActivationGroupListeners(SetterTag, ListenerPaths);
    }
    for (const FSoftObjectPath& ListenerPath : ListenerPaths)
    {
        if (Session != GetSessionGeneration()) return;
        if (KnownLoadedGraphPaths.Contains(ListenerPath) || WarmingListenerPaths.Contains(ListenerPath)) continue;
        WarmingListenerPaths.Add(ListenerPath);
        LoadGraphForSession(Session, TSoftObjectPtr<UQuestlineGraph>(ListenerPath),
            [this, ListenerPath](UQuestlineGraph* ListenerGraph)
            {
                WarmingListenerPaths.Remove(ListenerPath);
                RegisterQuestlineGraph(ListenerGraph);
            });
    }
}

void UQuestManagerSubsystem::GetActivationGroupListeners(FGameplayTag GroupTag, TArray<FSoftObjectPath>& Paths) const
{
    // The signal bus delivers to the exact group and subscribers on its ancestors.
    for (FGameplayTag Channel = GroupTag; Channel.IsValid(); Channel = Channel.RequestDirectParent())
    {
        if (const auto* ListenerGraphs = GraphsByListenerGroupTag.Find(Channel))
        {
            for (const FSoftObjectPath& Path : *ListenerGraphs) Paths.AddUnique(Path);
        }
    }
}

bool UQuestManagerSubsystem::PublishActivationGroup(const UQuestNodeBase& Setter, FQuestActivationGroupTriggeredEvent Event)
{
    if (!AllowsGameplayCommand()) return false;
    Event.Run = CaptureRun(GetRunRoot(Setter));
    const auto IsCurrent = [this, &Event] { return IsCurrentRun(Event.Run); };
    const FQuestStateChange Updating(this);
    if (!bListenerGroupIndexReady)
    {
        FAssetRegistryModule::GetRegistry().WaitForCompletion();
        OnAssetRegistryReady();
        if (!IsCurrent()) return false;
    }
    TArray<FSoftObjectPath> ListenerPaths;
    GetActivationGroupListeners(Event.GroupTag, ListenerPaths);
    for (const FSoftObjectPath& Path : ListenerPaths)
    {
        if (KnownLoadedGraphPaths.Contains(Path)) continue;
        // Join a pending warmup, or load the matching graph now. Publish is synchronous and must see its subscribers.
        UQuestlineGraph* Listener = TSoftObjectPtr<UQuestlineGraph>(Path).LoadSynchronous();
        if (!IsCurrent()) return false;
        if (Listener) RegisterQuestlineGraph(Listener);
        else UE_LOG(LogSimpleQuestActivation, Warning, TEXT("Could not load activation group listener graph '%s'"), *Path.ToString());
        if (!IsCurrent()) return false;
    }
    if (QuestSignalSubsystem) QuestSignalSubsystem->PublishMessage(Event.GroupTag, Event);
    return IsCurrent();
}

void UQuestManagerSubsystem::CheckClassObjectives(FGameplayTag Channel, const FInstancedStruct& RawEvent)
{
    const FQuestTriggerFiredEvent* Event = RawEvent.GetPtr<FQuestTriggerFiredEvent>();
    if (!Event || !Event->TriggeredActor || !QuestSignalSubsystem) return;

    const FQuestStateChange Updating(this);
    TArray<FGameplayTag> Matches;
    for (const auto& [Tag, Class] : ClassFilteredSteps)
        // A persistent class bridge must check each candidate before issuing a new targeted command.
        // if (Event->TriggeredActor->IsA(Class)) Matches.AddUnique(Tag);
        if (IsCurrentTriggerRecipient(Tag) && Event->TriggeredActor->IsA(Class)) Matches.AddUnique(Tag);

    if (!Matches.IsEmpty()) PublishTriggerToLiveSteps(MoveTemp(Matches), RawEvent);
}

void UQuestManagerSubsystem::PublishTriggerToLiveSteps(TArray<FGameplayTag> Channels, FInstancedStruct Payload)
{
    if (!AllowsGameplayCommand()) return;
    if (!QuestSignalSubsystem || Channels.IsEmpty()) return;
    auto Targets = CaptureActivationTargets(Channels, ETargetScope::LiveObjective);
    if (Targets.IsEmpty()) return;

    // Aliases notify other observers, but cannot add recipients to this command.
    if (QuestStateSubsystem)
    {
        for (const auto& Target : Targets)
            for (FGameplayTag Alias : QuestStateSubsystem->GetAssetScopedAliasTagsForCanonical(Target.Key))
                Channels.AddUnique(Alias);
    }
    // Keep derived payloads intact. The bus deduplicates handlers across channels and the
    // manager visits each captured activation once, rechecking its lifetime before delivery.
    Payload.GetMutable<FQuestTriggerFiredEvent>().AcceptedTargets.Emplace(MoveTemp(Targets));
    QuestSignalSubsystem->PublishMessageOnChannelsRaw(MoveTemp(Channels), Payload);
}

void UQuestManagerSubsystem::DeferChainToNextNodes(UQuestStep* Step, FGameplayTag OutcomeTag, FName PathIdentity)
{
    const FGameplayTag StepTag = Step->GetContextualTag();
    DeferredCompletions.Add(StepTag, FQuestDeferredCompletion{ OutcomeTag, PathIdentity, ++NextWait, CaptureRun(GetRunRoot(*Step), Step) });

    TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>& Handles = DeferredCompletionPrereqHandles.FindOrAdd(StepTag);
    FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
        Step->PrerequisiteExpression,
        this,
        &UQuestManagerSubsystem::OnDeferredCompletionPrereqAdded,
        &UQuestManagerSubsystem::OnDeferredCompletionPrereqRemoved,
        &UQuestManagerSubsystem::OnDeferredCompletionPrereqResolutionRecorded,
        &UQuestManagerSubsystem::OnDeferredCompletionPrereqEntryRecorded,
        Handles);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("DeferChainToNextNodes: '%s' outcome='%s' path='%s' - subscribed to %d prereq channel(s)"),
        *StepTag.ToString(),
        *OutcomeTag.ToString(),
        *PathIdentity.ToString(),
        Handles.Num());
}

void UQuestManagerSubsystem::OnDeferredCompletionPrereqRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event)
{
    TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::OnDeferredCompletionPrereqAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event)
{
    TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::RestoreDeferredCompletion(UQuestStep& Step, FSimpleQuestDeferredCompletionState&& Saved)
{
    const auto ResolveInWorld = [World = GetWorld()](const auto& Reference)
    {
        auto* Object = Reference.Get();
        return Object && Object->GetWorld() == World ? Object : nullptr;
    };
    Saved.CompletionContext.Instigator = ResolveInWorld(Saved.CompletionInstigator);
    Saved.CompletionContext.TriggeredActor = ResolveInWorld(Saved.TriggeredActor);
    Saved.CompletionContext.OriginatingTriggerComponent = ResolveInWorld(Saved.TriggerComponent);
    Saved.ForwardParams.Instigator = ResolveInWorld(Saved.ForwardInstigator);
    Step.CompletionContext = MoveTemp(Saved.CompletionContext);
    Step.CompletionForwardParams = MoveTemp(Saved.ForwardParams);
    DeferChainToNextNodes(&Step, Saved.OutcomeTag, Saved.PathIdentity);
}

void UQuestManagerSubsystem::OnDeferredCompletionPrereqResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event)
{
    TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::OnDeferredCompletionPrereqEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event)
{
    TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::TryFireAllDeferredCompletions()
{
    if (Restore.IsBusy()) return;
    // Try every deferred step: the event that just fired (a fact arrival or a resolution recording) could
    // satisfy any of them; per-step Evaluate inside TryFireDeferredCompletion makes the determination.
    TArray<TPair<FGameplayTag, uint64>> Tickets;
    for (const auto& Pair : DeferredCompletions) Tickets.Emplace(Pair.Key, Pair.Value.Wait);
    for (const auto& Ticket : Tickets)
    {
        const auto* Work = DeferredCompletions.Find(Ticket.Key);
        if (Work && Work->Wait == Ticket.Value && IsCurrentRun(Work->Owner))
            TryFireDeferredCompletion(Ticket.Key);
    }
}

void UQuestManagerSubsystem::TryFireDeferredCompletion(FGameplayTag StepTag)
{
    TObjectPtr<UQuestNodeBase>* NodePtr = LoadedNodeInstances.Find(StepTag.GetTagName());
    if (!NodePtr) return;

    UQuestStep* Step = Cast<UQuestStep>(*NodePtr);
    if (!Step || Step->EvaluateActivationPrerequisites() != EPrereqTriState::Satisfied) return;

    FQuestDeferredCompletion Pending;
    if (!DeferredCompletions.RemoveAndCopyValue(StepTag, Pending)) return;

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("TryFireDeferredCompletion: '%s' - prereqs satisfied, resuming chain"), *StepTag.ToString());

    // Clean up subscriptions
    if (TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>* Handles = DeferredCompletionPrereqHandles.Find(StepTag))
    {
        FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, *Handles);
        DeferredCompletionPrereqHandles.Remove(StepTag);
    }

    ChainToNextNodes(Step, Pending.OutcomeTag, Pending.PathIdentity, MakeOriginatingEventID(Step));
}

void UQuestManagerSubsystem::HandleGiverRegisteredEvent(FGameplayTag Channel, const FQuestGiverRegisteredEvent& Event)
{
    const FGameplayTag QuestTag = Event.GetQuestTag();
    if (!QuestTag.IsValid()) return;

    RegisteredGiverQuestTags.Add(QuestTag);
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestManagerSubsystem::HandleGiverRegisteredEvent : giver registered for '%s'"), *QuestTag.ToString());

    if (HasPlacementFact(QuestTag, EQuestStateLeaf::Live))
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("UQuestManagerSubsystem::HandleGiverRegisteredEvent : giver for '%s' registered after the quest was already Live - gate not applied. Placed givers gate correctly via their InitializeComponent declaration; this is a runtime-spawned or late-streamed giver, which can't be gated retroactively."),
            *QuestTag.ToString());
    }
}

void UQuestManagerSubsystem::HandleNodeDeactivationRequest(FGameplayTag Channel, const FQuestDeactivateRequestEvent& Event)
{
    if (!AllowsGameplayCommand(&Event.Context)) return;
    if (Event.Run.HasIssuer() && !IsCurrentRun(Event.Run)) return;
    const FGameplayTag CanonicalTag = ResolveDeactivationTarget(Event);
    if (!CanonicalTag.IsValid()) return;

    // The payload names the origin. Only a request addressed back to that same
    // activation is a reply. A command to a different placement keeps attribution
    // without spending the source's ticket. Expired origins fail at admission above.
    if (Event.Context.Cancellation.IsValid())
    {
        const auto* Origin = IssuedActions.Find(Event.Context.Cancellation.Id);
        if (!Origin || !Origin->Target.IsValid()) return;
        if (Origin->Target == CanonicalTag)
        {
            const FQuestDeactivateRequestEvent Reply(CanonicalTag, Event.Source, Event.Context);
            ConsumeReply(Event.Context.Cancellation, &Reply);
            return;
        }
    }
    SetQuestDeactivated(CanonicalTag, Event.Source, Event.Context);
}

int32 UQuestManagerSubsystem::GetQuestCompletionCount(FGameplayTag QuestTag) const
{
    if (const UGameInstance* GI = GetGameInstance())
    {
        if (const UQuestStateSubsystem* ResolutionSubsystem = GI->GetSubsystem<UQuestStateSubsystem>())
        {
            return ResolutionSubsystem->GetResolutionCount(QuestTag);
        }
    }
    return 0;
}

void UQuestManagerSubsystem::SetQuestLive(FGameplayTag QuestTag)
{
    if (!WorldState || !QuestTag.IsValid()) return;

    // Idempotency guard at canonical perspective: symmetric with SetQuestBlocked / SetQuestDeactivated. Fan-in
    // convergence on a single quest (two upstream paths activating the same node, especially when both arrive while
    // an inner prereq defers) calls through here once per cascade and would otherwise bump the WorldState ref-count
    // past 1. Canonical-only guard is sufficient because all perspectives' ref-counts move in lockstep through the
    // multi-perspective Add/Remove helpers.
    if (HasPlacementFact(QuestTag, EQuestStateLeaf::Live))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestLive: '%s' already live, skipping (convergence)"), *QuestTag.ToString());
        return;
    }

    UQuestNodeBase* const Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    const FQuestRunToken Run = CaptureRun(Node ? GetRunRoot(*Node) : nullptr);
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestLive: '%s'"), *QuestTag.ToString());
    if (!AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Live) || !IsCurrentRun(Run)) return;
    MarkQuestStarted(QuestTag);
    if (!IsCurrentRun(Run)) return;

    // Ancestor walk for Steps. Containers' Live state is derived from inner Step state, so a Step
    // transitioning to Live propagates upward: each ancestor container re-derives its Live fact based on whether
    // any of its inner Steps is now Live. Innermost-first ordering means the immediate parent derives first;
    // outer ancestors derive against the now-up-to-date inner state. Non-Step callers (containers passed in by
    // misuse, future node kinds) skip the walk - there's no ancestor chain to traverse for them.
    if (Node && Node->IsStepNode())
    {
        DeriveAllAncestorContainersForStep(Cast<UQuestStep>(Node));
    }
}

bool UQuestManagerSubsystem::HasActiveInnerStep(const UQuest& Container) const
{
    return Algo::AnyOf(Container.GetInnerStepTags(), [this](FGameplayTag Inner)
    {
        return HasPlacementWork(ResolveToCanonicalTag(Inner));
    });
}

void UQuestManagerSubsystem::DeriveContainerLive(FGameplayTag ContainerTag)
{
    if (!WorldState || !ContainerTag.IsValid()) return;

    UQuest* Container = Cast<UQuest>(LoadedNodeInstances.FindRef(ContainerTag.GetTagName()));
    if (!Container) return;  // not a container - nothing to derive

    // A container is Live whenever any inner Step at any depth has an active lifecycle (Live or PendingGiver) -
    // a giver-gated inner Step keeps its container visibly in-progress because the player can interact with the
    // giver to advance. InnerStepTags is compile-time populated by ComputeContainerReachability and bounded by
    // the number of Steps inside this wrapper (typically a handful), so the linear scan is cheap. Short-circuits
    // on the first active inner Step.
    //
    // InnerStepTags reflect the WRAPPER's compile perspective, which may differ from the canonical perspective
    // post-AuthoredGuid dedupe (the wrapper unique to one asset references inlined Steps whose canonicals were
    // registered first by another asset). HasActiveLifecycle is a direct WorldState->HasFact probe with no alias
    // walk, so without canonicalizing the query tag, an outer-asset wrapper sees its inner Steps as inactive
    // even when the canonical Live fact is set. ResolveToCanonicalTag resolves each entry to the perspective
    // queries hit.
    const bool bAnyInnerLive = HasActiveInnerStep(*Container);

    const FGameplayTag ContainerLiveFact = FQuestTagComposer::ResolveStateFactTag(ContainerTag, EQuestStateLeaf::Live);
    if (!ContainerLiveFact.IsValid()) return;

    const bool bCurrentlyLive = HasPlacementFact(ContainerTag, EQuestStateLeaf::Live);
    if (bAnyInnerLive && !bCurrentlyLive)
    {
        // Across perspectives, like every other lifecycle write: a container queried through an alias spelling must
        // read Live the same as through its canonical, or observers bound on that perspective never see it start.
        const FQuestRunToken Run = CaptureRun(GetRunRoot(*Container));
        AddStateFactAcrossPerspectives(ContainerTag, EQuestStateLeaf::Live);
        if (!IsCurrentRun(Run)) return;
        MarkQuestStarted(ContainerTag);
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("DeriveContainerLive: '%s' → Live (inner Step now active)"), *ContainerTag.ToString());
    }
    else if (!bAnyInnerLive && bCurrentlyLive)
    {
        RemoveStateFactAcrossPerspectives(ContainerTag, EQuestStateLeaf::Live);
        // ResolvedByEvents is intentionally NOT cleared here. Under multi-tag fanout, a single logical gameplay
        // event can produce two sequential cascades (one per per-context Step), and the first cascade's resolution
        // causes this branch to fire mid-event - clearing the set here would empty it before the second cascade
        // arrives at the wrapper, defeating the gate. The set is kept bounded by the prune-on-add logic in
        // FireWrapperBoundaryCompletion's gate (entries with strictly earlier timestamps are pruned when a
        // new event lands), so growth is naturally limited to events from the current tick.
        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("DeriveContainerLive: '%s' → not Live (no inner Steps active)"),
            *ContainerTag.ToString());
    }
    // else: container's Live state already matches what's derived - no action needed.
}

void UQuestManagerSubsystem::DeriveGraphLive(const FGameplayTag& IdentityTag)
{
    if (!WorldState || !IdentityTag.IsValid()) return;

    // Cheap pre-filter only. IsIdentityTag classifies by NAMESPACE, so every tag under "SimpleQuest.Questline."
    // answers true regardless of depth - a wrapper path like QuickStart.Chapter_9 included.
    if (!FQuestTagComposer::IsIdentityTag(IdentityTag.GetTagName())) return;

    // *** ONLY THE STANDALONE CASE IS DERIVED. *** An embedded questline's identity is written directly by each
    // placement through the perspective helpers, which is what keeps its count equal to the number of live
    // placements; deriving would flatten that to a presence flag. A graph started directly has no placement to speak
    // for it and took a direct Live write at activation that nothing else can clear, so it needs this. The lookup
    // failing is also what stops a wrapper path from being answered for - its Live belongs to DeriveContainerLive,
    // and asserting absence here would clear what that just set.
    UQuestlineGraph* Graph = LiveGraphsByIdentity.FindRef(IdentityTag).Get();
    const FQuestlineRegistration* Registration = Graph ? RegisteredQuestlines.Find(Graph) : nullptr;
    if (!Registration) return;

    bool bAnyStepLive = false;
    for (FName Key : Registration->NodeKeys)
    {
        const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(Key);
        if (!Node || !Node->IsStepNode()) continue;

        if (HasPlacementWork(ResolveToCanonicalTag(Node->GetContextualTag())))
        {
            bAnyStepLive = true;
            break;
        }
    }

    const bool bCurrentlyLive = HasPlacementFact(IdentityTag, EQuestStateLeaf::Live);
    if (bAnyStepLive && !bCurrentlyLive)
    {
        const FQuestRunToken Run = CaptureRun(Graph);
        AddStateFactAcrossPerspectives(IdentityTag, EQuestStateLeaf::Live);
        if (!IsCurrentRun(Run)) return;
        MarkQuestStarted(IdentityTag);
        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("DeriveGraphLive: '%s' → Live (a Step of this asset is active)"), *IdentityTag.ToString());
    }
    else if (!bAnyStepLive && bCurrentlyLive)
    {
        RemoveStateFactAcrossPerspectives(IdentityTag, EQuestStateLeaf::Live);
        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("DeriveGraphLive: '%s' → not Live (no Step of this asset active)"), *IdentityTag.ToString());
    }
}

void UQuestManagerSubsystem::DeriveAllAncestorContainersForStep(UQuestStep* Step)
{
    if (!Step) return;
    const FQuestRunToken Run = CaptureRun(GetRunRoot(*Step));

    // Pass 1: own-compile-perspective ancestors. The canonical Step's compile data covers wrappers in the
    // asset that registered this instance first.
    for (const FGameplayTag& AncestorTag : Step->GetAncestorContainerTags())
    {
        DeriveContainerLive(AncestorTag);
        if (!IsCurrentRun(Run)) return;
    }

    // Pass 2: the owning ASSET identity. Passes 1 and 3 only ever reach container NODES - pass 3 skips asset roots by
    // design - so a questline started as a graph takes a direct Live write at activation that nothing in this walk can
    // ever clear, and it stays Live alongside its own Completed forever. The identity is a prefix of the Step's tag and
    // of each alias; DeriveGraphLive no-ops on any prefix that is not a registered graph, so an asset that only appears
    // as a LinkedQuestline placement keeps deriving through its container node exactly as before.
    // Placed ahead of the QuestStateSubsystem guard below because none of this needs the registry.
    TArray<FGameplayTag> IdentityWalkRoots;
    IdentityWalkRoots.Add(Step->GetContextualTag());
    IdentityWalkRoots.Append(Step->GetAssetScopedAliasTags());
    for (const FGameplayTag& RootTag : IdentityWalkRoots)
    {
        FGameplayTag PrefixTag = RootTag.IsValid() ? RootTag.RequestDirectParent() : FGameplayTag();
        while (PrefixTag.IsValid())
        {
            DeriveGraphLive(PrefixTag);
            if (!IsCurrentRun(Run)) return;
            PrefixTag = PrefixTag.RequestDirectParent();
        }
    }

    // Pass 3: foreign-compile-perspective ancestors derived from each alias's parent prefix chain. Bounded
    // by IsContainerTag so non-wrapper prefixes (asset roots, "SimpleQuest.Questline") are skipped without
    // requiring a runtime check at every prefix level.
    if (!QuestStateSubsystem) return;
    for (const FGameplayTag& AliasTag : Step->GetAssetScopedAliasTags())
    {
        if (!AliasTag.IsValid()) continue;
        FGameplayTag PrefixTag = AliasTag.RequestDirectParent();
        while (PrefixTag.IsValid())
        {
            if (QuestStateSubsystem->IsContainerTag(PrefixTag))
            {
                DeriveContainerLive(PrefixTag);
                if (!IsCurrentRun(Run)) return;
            }
            PrefixTag = PrefixTag.RequestDirectParent();
        }
    }
}

void UQuestManagerSubsystem::SetQuestResolved(const FQuestRunToken& Run, FGameplayTag QuestTag, FGameplayTag OutcomeTag, FName PathIdentity, EQuestResolutionSource Source, const
                                              FOriginatingEventID& OriginatingEventID, bool bWrapperCompletion)
{
    if (!IsCurrentRun(Run) || !WorldState || !QuestTag.IsValid()) return;
    if (!QuestStateSubsystem) return;
    UWorldStateSubsystem::FProjectionBatch Commit(WorldState, QuestStateSubsystem->ProjectionKey);

    // Layer 1: WorldState boolean-fact layer. State facts are semantically boolean ("has X been asserted?") so each
    // AddFact is guarded against ref-count duplication on convergent or repeat-resolution paths. The resolution
    // registry below (Layer 2) and any downstream chain dispatch driven by the caller are NOT gated here. Quests
    // are allowed to resolve multiple times (stays-Live-after-completion, or deactivate > reactivate > re-resolve), and
    // each fire should append to history and propagate signals normally.
    //
    // Only Steps own a direct Live fact, so only Steps clear it here. For containers, Live is derived from inner
    // Step state by DeriveContainerLive; the container's Live transitions to false naturally when the last inner Step
    // transitions out of Live (Phase 5 wires that path symmetrically on SetQuestDeactivated and the Step-side resolution).
    // Skipping the RemoveFact here for containers also gives loopable wrappers correct semantics - the wrapper stays Live
    // across loop iterations as long as inner Steps remain Live, instead of flickering false on each outer outcome's chain
    // processing.
    UQuestNodeBase* const Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    UQuestStep* const Step = Cast<UQuestStep>(Node);
    const bool bIsContainer = Node && Node->IsContainerNode();
    const bool bMirrorPath = Node && Node->IsResettableReplay() && !PathIdentity.IsNone();

    if (!bIsContainer)
    {
        RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Live);
        if (!IsCurrentRun(Run)) return;

        // Step's Live just transitioned out, so its ancestor containers re-derive their Live state. Containers
        // skip this branch (they don't own a Live fact directly; their Live tracks inner Step state via the Step-side
        // ancestor walks). Wrappers being resolved as part of chain boundary processing route through this method but
        // with bIsContainer=true and don't trigger derivation.
        if (Step && IsCurrentRun(Run))
        {
            DeriveAllAncestorContainersForStep(Step);
            if (!IsCurrentRun(Run)) return;
        }
    }
    if (IsCurrentRun(Run))
    {
        RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::PendingGiver);
        if (!IsCurrentRun(Run)) return;
    }

    // Each SetQuestResolved call appends to the resolution registry (Layer 2 below) and bumps the WorldState
    // Completed fact's ref-count. Pre-multi-resolution this site guarded against double-add via an !IsCompleted
    // check - that guard predates the explicit "quests resolve multiple times" semantic documented in the layer
    // comment above and erased the per-resolution count the ref-count is meant to carry. Removing the guard
    // restores the count semantic: ref-count == number of resolutions in the current session for this canonical
    // (matches Layer 2's resolution record count).
    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Completed);
    if (!IsCurrentRun(Run)) return;

    // The blanket path-fact-to-WorldState write was removed in the Outcome/Path data-layer migration - the
    // resolution registry (UQuestStateSubsystem, Layer 2 below) is the canonical, append-only source of truth for
    // outcome/path queries (HasResolvedWith / HasResolvedAtPath), and subscribers watch FQuestResolutionRecorded-
    // Event on the ContextualTag channel (see RegisterEnablementWatch / DeferChainToNextNodes).
    //
    // Re-introduced NARROWLY here as the per-run resettable mirror: when the resolving node is resettable-replay
    // scoped, project this path resolution to a clearable WorldState fact - the same MakeNodePathFact tag pin-wired
    // prereqs carry - so a replay reset can clear it and the gate re-gates honestly. The registry record is never
    // touched by a reset; only this projection is. Non-resettable nodes keep the registry-only behavior.
    if (bMirrorPath && IsCurrentRun(Run))
    {
        AddPathFactAcrossPerspectives(QuestTag, PathIdentity, OriginatingEventID);
        if (!IsCurrentRun(Run)) return;
    }

    // Layer 2: rich-record registry. Friend access only; external code can't mutate the registry,
    // but the manager writes it atomically with its own fact updates so the two layers stay consistent.
    // Append-only history: every resolution call records, supporting multi-outcome lifetimes per quest.
    if (UGameInstance* GI = GetGameInstance())
    {
        if (UQuestStateSubsystem* Registry = GI->GetSubsystem<UQuestStateSubsystem>())
        {
            const double Now = QuestNow();
            Registry->RecordResolution(QuestTag, OutcomeTag, PathIdentity, Now, Source, OriginatingEventID,
                bWrapperCompletion ? QuestTag.GetTagName() : NAME_None, bWrapperCompletion);
        }
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("SetQuestResolved: '%s' outcome='%s' source=%s"),
        *QuestTag.ToString(),
        *OutcomeTag.ToString(),
        Source == EQuestResolutionSource::External ? TEXT("External") : TEXT("Graph"));
}

void UQuestManagerSubsystem::SetQuestPendingGiver(FGameplayTag QuestTag)
{
    if (!WorldState || !QuestTag.IsValid()) return;

    // Idempotency guard at canonical perspective, symmetric with SetQuestLive / SetQuestBlocked /
    // SetQuestDeactivated. The ActivateNodeByTag short-circuit already intercepts a second cascade arriving
    // while PendingGiver is asserted, so this is belt-and-braces; keeping the Set* methods uniformly idempotent
    // means any future caller reaching here can't accidentally bump the ref-count past 1 on a state that's
    // semantically a boolean.
    if (HasPlacementFact(QuestTag, EQuestStateLeaf::PendingGiver))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestPendingGiver: '%s' already pending, skipping"), *QuestTag.ToString());
        return;
    }

    UQuestNodeBase* const Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    const FQuestRunToken Run = CaptureRun(Node ? GetRunRoot(*Node) : nullptr, Node);
    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::PendingGiver);
    if (!IsCurrentRun(Run)) return;
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestPendingGiver: '%s'"), *QuestTag.ToString());

    // Ancestor walk for Steps. Container Live derives off any-inner-step-active (Live or PendingGiver), so a Step
    // entering PendingGiver propagates upward: each ancestor container re-derives its Live fact based on whether
    // any inner Step is now active. Mirrors SetQuestLive's pattern. Without this walk, a giver-gated inner Step's
    // ancestor containers stay incorrectly inactive in debug surfaces (halos, prereq examiner) until a Step
    // transitions all the way to Live. A container's own offer is separate from its children's liveness.
    if (Node && Node->IsStepNode())
    {
        DeriveAllAncestorContainersForStep(Cast<UQuestStep>(Node));
    }
}

FQuestRunToken UQuestManagerSubsystem::ClearQuestPendingGiver(FGameplayTag QuestTag)
{
    // Retire the offer before the first synchronous notification. The continuation owns the
    // transition only until a listener reoffers the step, ends the root or replaces the world.
    UQuestNodeBase* const Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    if (Node) ++Node->ActivationSerial;
    const auto Transition = CaptureRun(Node ? GetRunRoot(*Node) : nullptr, Node);
    ClearEnablementWatch(QuestTag);
    if (!IsCurrentRun(Transition)) return Transition;
    if (WorldState && QuestTag.IsValid())
    {
        RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::PendingGiver);
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ClearQuestPendingGiver: '%s'"), *QuestTag.ToString());
    }
    return Transition;
}

void UQuestManagerSubsystem::FireWrapperBoundaryCompletion(const FQuestBoundaryCompletion& BC, const FOriginatingEventID& OriginatingEventID, const FQuestObjectiveActivationParams& InheritedForward)
{
    const FGameplayTag WrapperTag = UGameplayTagsManager::Get().RequestGameplayTag(BC.WrapperTagName, false);
    if (!WrapperTag.IsValid()) return;

    const bool bHasDurableIdentity = QuestStateSubsystem && OriginatingEventID.CompletionGuid.IsValid();
    if (bHasDurableIdentity && !QuestStateSubsystem->TryClaimCompletion(WrapperTag, FGameplayTag(), WrapperTag.GetTagName(), OriginatingEventID)) return;

    if (UQuestNodeBase* WrapperNode = LoadedNodeInstances.FindRef(BC.WrapperTagName))
    {
        // Event-keyed dedupe gate: a single gameplay event (Step resolution → cascade → wrapper completion)
        // can reach the same wrapper through multiple paths under multi-tag fanout - e.g., both this
        // context's Listener and another context's Listener forwarding their BoundaryCompletions to this
        // wrapper after their respective Setters publish on the shared GroupTag channel. Without this gate,
        // the wrapper resolves once per arriving cascade, doubling (or N-tupling) records for one logical event.
        // With the gate, the second arrival with a matching event ID is recognized as already-handled and
        // skipped; loops that re-resolve at a later moment (different timestamp) or multi-resolution within
        // a single Live phase from a different originating Step (different authored GUID) produce distinct
        // event IDs and proceed normally. Invalid event IDs (default-constructed - non-cascade origin like
        // direct external API resolution) skip the dedupe logic entirely so non-cascade paths aren't filtered.
        if (UQuest* WrapperContainer = Cast<UQuest>(WrapperNode); WrapperContainer && !bHasDurableIdentity && OriginatingEventID.IsValid())
        {
            if (WrapperContainer->ResolvedByEvents.Contains(OriginatingEventID))
            {
                UE_LOG(LogSimpleQuestActivation, Verbose,
                    TEXT("FireWrapperBoundaryCompletion: skipping '%s' outcome='%s' - already resolved by event guid=%s ts=%.3f"),
                    *WrapperTag.ToString(), *BC.OutcomeTag.ToString(),
                    *OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short),
                    OriginatingEventID.ResolutionTimestamp);
                return;
            }
            
            // Prune entries with strictly earlier timestamps before adding the new one. Within one logical
            // event's multi-tag fanout every cascade shares the same ResolutionTimestamp; entries with older
            // timestamps belong to events from prior ticks that cannot recur (the same authored Step at the
            // same world time would produce an identical entry already in the set, caught by the Contains
            // check above). Keeps the set bounded to events from the current tick - typically 1 entry,
            // occasionally a few for multi-resolution scenarios. No unbounded growth across session length.
            for (auto It = WrapperContainer->ResolvedByEvents.CreateIterator(); It; ++It)
            {
                if (It->ResolutionTimestamp < OriginatingEventID.ResolutionTimestamp)
                {
                    It.RemoveCurrent();
                }
            }
            WrapperContainer->ResolvedByEvents.Add(OriginatingEventID);
        }

        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("FireWrapperBoundaryCompletion: routing '%s' outcome='%s' through wrapper's ChainToNextNodes (eventGuid=%s)"),
            *WrapperTag.ToString(), *BC.OutcomeTag.ToString(),
            *OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short));
        ChainToNextNodes(WrapperNode, BC.OutcomeTag, BC.OutcomeTag.GetTagName(), OriginatingEventID, InheritedForward);
    }
    else
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("FireWrapperBoundaryCompletion: wrapper '%s' instance not loaded - falling back to direct SetQuestResolved + publish"),
            *WrapperTag.ToString());
        SetQuestResolved(CaptureRun(LiveGraphsByIdentity.FindRef(WrapperTag).Get()), WrapperTag, BC.OutcomeTag, NAME_None, EQuestResolutionSource::Graph, OriginatingEventID, true);
    }
}

void UQuestManagerSubsystem::PublishGraphResolutions(const UQuestNodeBase& CompletingNode, const TArray<FQuestGraphResolution>& Resolutions,
    EQuestResolutionSource Source, const FQuestObjectiveActivationParams& CompleterContext)
{
    if (Resolutions.IsEmpty()) return;

    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!StateSubsystem) return;

    const FName RootIdentity = RegisteredNodeOwners.FindRef(&CompletingNode).RewardRoot;
    const FQuestRunToken Run = CaptureRun(GetRunRoot(CompletingNode));
    const double ResolutionTime = QuestNow();
    // All inputs below may be invalidated by the first synchronous listener.
    const auto Decisions = Resolutions;
    const auto Context = CompleterContext;
    for (const FQuestGraphResolution& Resolution : Decisions)
    {
        if (!IsCurrentRun(Run)) return;
        if (!Resolution.GraphTag.IsValid() || !Resolution.OutcomeTag.IsValid()) continue;
        const auto Scope = Resolution.PlacementTagName.IsNone() ? RootIdentity : Resolution.PlacementTagName;
        if (!StateSubsystem->TryClaimCompletion(Resolution.GraphTag, Resolution.OutcomeTag, Scope, Context.OriginatingEventID)) continue;

        const bool Standalone = RootIdentity == Resolution.GraphTag.GetTagName();
        auto* Graph = Standalone ? LiveGraphsByIdentity.FindRef(Resolution.GraphTag).Get() : nullptr;
        const auto* Registration = Graph ? RegisteredQuestlines.Find(Graph) : nullptr;
        TArray<TObjectPtr<UQuestRewardBase>> Rewards;
        TArray<TStrongObjectPtr<UQuestRewardBase>> Retained;
        if (const auto* Compiled = FindRegisteredQuestlineRewards(RootIdentity, Resolution.GraphTag.GetTagName()))
        {
            for (FGameplayTag Key : {Resolution.OutcomeTag, TAG_Outcome_AnyOutcome.GetTag()})
                if (const auto* Set = Compiled->RewardsByOutcome.Find(Key)) Rewards.Append(Set->Rewards);
            for (auto& Reward : Rewards) Retained.Emplace(Reward.Get());
        }

        UWorldStateSubsystem::FProjectionBatch Commit(WorldState, StateSubsystem->ProjectionKey);
        const FName Path = Resolution.OutcomeTag.GetTagName();
        AddStateFactAcrossPerspectives(Resolution.GraphTag, EQuestStateLeaf::Completed);
        if (Registration && Registration->bReplay)
            AddPathFactAcrossPerspectives(Resolution.GraphTag, Path, Context.OriginatingEventID);
        StateSubsystem->RecordResolution(Resolution.GraphTag, Resolution.OutcomeTag, Path, ResolutionTime, Source,
            Context.OriginatingEventID, Scope);
        Commit.Finish();

        // EndRun revokes continuations. Only replacement of the accepting session revokes this delivery.
        if (Run.Session != GetSessionGeneration()) return;
        if (QuestSignalSubsystem && Standalone)
        {
            FQuestEventPayload Payload;
            Payload.NodeInfo.QuestTag = Resolution.GraphTag;
            QuestSignalSubsystem->PublishMessage<FQuestEndedEvent>(Resolution.GraphTag,
                FQuestEndedEvent(Resolution.GraphTag, Resolution.OutcomeTag, Source, Payload));
        }
        if (Run.Session != GetSessionGeneration()) return;
        if (Rewards.IsEmpty()) continue;
        FQuestRewardActivationContext Incoming;
        static_cast<FQuestContextBase&>(Incoming) = Context;
        Incoming.IncomingOutcomeTag = Resolution.OutcomeTag;
        Incoming.ResolvingQuestTag = Resolution.GraphTag;
        UQuestRewardNode::GrantRewardSet(Rewards, Incoming, QuestSignalSubsystem);
    }
}

FQuestPrereqStatus UQuestManagerSubsystem::ObserveOffer(UQuestNodeBase& Node, FGameplayTag Tag)
{
    const auto& Expression = Node.GetPrerequisiteExpression();
    const auto Status = Expression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem);
    if (!Expression.IsAlways() && !EnablementWatches.Contains(Tag))
        RegisterEnablementWatch(Tag, Tag.GetTagName(), Expression, Status.bSatisfied);
    if (QuestStateSubsystem) QuestStateSubsystem->UpdateQuestPrereqStatus(Tag, Status);
    return Status;
}

void UQuestManagerSubsystem::RegisterEnablementWatch(FGameplayTag QuestTag, FName NodeTagName, const FPrerequisiteExpression& Expr, bool bInitialSatisfied)
{
    if (!QuestSignalSubsystem) return;

    FEnablementWatch& Watch = EnablementWatches.FindOrAdd(QuestTag);
    Watch.Revision = ++NextWatchRevision;
    Watch.NodeTagName = NodeTagName;
    Watch.bLastKnownSatisfied = bInitialSatisfied;

    TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>& Handles = EnablementWatchHandles.FindOrAdd(QuestTag);
    FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
        Expr,
        this,
        &UQuestManagerSubsystem::OnEnablementLeafFactAdded,
        &UQuestManagerSubsystem::OnEnablementLeafFactRemoved,
        &UQuestManagerSubsystem::OnEnablementLeafResolutionRecorded,
        &UQuestManagerSubsystem::OnEnablementLeafEntryRecorded,
        Handles);

    UE_LOG(LogSimpleQuestSubscription, Verbose, TEXT("RegisterEnablementWatch: '%s' subscribed to %d channel(s), initial satisfied=%d"),
        *QuestTag.ToString(),
        Handles.Num(),
        bInitialSatisfied ? 1 : 0);
}

void UQuestManagerSubsystem::OnEnablementLeafFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event)
{
    ReevaluateAllEnablementWatches();
}

void UQuestManagerSubsystem::OnEnablementLeafFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event)
{
    ReevaluateAllEnablementWatches();
}

void UQuestManagerSubsystem::OnEnablementLeafResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event)
{
    ReevaluateAllEnablementWatches();
}

void UQuestManagerSubsystem::OnEnablementLeafEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event)
{
    ReevaluateAllEnablementWatches();
}

void UQuestManagerSubsystem::ReevaluateAllEnablementWatches()
{
    // A registry notification may remove or replace any watch, including the one being evaluated.
    const auto Batch = EnablementWatches;
    for (const auto& Pair : Batch)
    {
        const auto* Current = EnablementWatches.Find(Pair.Key);
        if (Current && Current->Revision == Pair.Value.Revision)
            ReevaluateEnablementWatch(Pair.Key);
    }
}

void UQuestManagerSubsystem::ReevaluateEnablementWatch(FGameplayTag QuestTag)
{
    FEnablementWatch* Watch = EnablementWatches.Find(QuestTag);
    if (!Watch) return;

    UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(Watch->NodeTagName);
    if (!Instance) return;
    const uint64 Revision = Watch->Revision = ++NextWatchRevision;
    const FContinuation Owner{*this, CaptureRun(GetRunRoot(*Instance), Instance)};

    // Compute full status (with leaf detail) - we both push it to the state subsystem and use the bSatisfied
    // bit for the transition check.
    const FQuestPrereqStatus NewStatus = Instance->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem);

    // Push to state subsystem regardless of transition - the cache should always reflect current evaluation
    // even on no-transition leaf changes (e.g., a NOT clause's leaf flipping when the overall result happens
    // to stay the same).
    if (UQuestStateSubsystem* StateSubsystem = GetGameInstance()
        ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr)
    {
        StateSubsystem->UpdateQuestPrereqStatus(QuestTag, NewStatus);
    }

    Watch = EnablementWatches.Find(QuestTag);
    if (!Owner.IsCurrent() || !Watch || Watch->Revision != Revision) return;
    if (NewStatus.bSatisfied == Watch->bLastKnownSatisfied) return;  // no transition

    Watch->bLastKnownSatisfied = NewStatus.bSatisfied;

    if (!QuestSignalSubsystem) return;
    FQuestEventPayload Context = AssembleEventContext(Instance, FQuestObjectiveTriggerContext());

    if (NewStatus.bSatisfied)
    {
        UE_LOG(LogSimpleQuestSubscription, Log, TEXT("ReevaluateEnablementWatch: '%s' - prereqs satisfied, publishing Enabled"),
            *QuestTag.ToString());
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestEnabledEvent(QuestTag, Context));
    }
    else
    {
        UE_LOG(LogSimpleQuestSubscription, Log, TEXT("ReevaluateEnablementWatch: '%s' - prereqs no longer satisfied, publishing Disabled"),
            *QuestTag.ToString());
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestDisabledEvent(QuestTag, Context));
    }
}

void UQuestManagerSubsystem::ClearEnablementWatch(FGameplayTag QuestTag)
{
    if (TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>* Handles = EnablementWatchHandles.Find(QuestTag))
    {
        FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, *Handles);
        EnablementWatchHandles.Remove(QuestTag);
    }
    EnablementWatches.Remove(QuestTag);

    // Clear cached prereq status. The quest is leaving giver state, the cache entry is no longer relevant.
    if (UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr)
    {
        StateSubsystem->ClearQuestPrereqStatus(QuestTag);
    }
}

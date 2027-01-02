// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Subsystems/QuestManagerSubsystem.h"
#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Display/QuestDisplayData.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestTriggerFiredEvent.h"
#include "Events/QuestProgressEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestEnabledEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestActivatedEvent.h"
#include "Events/QuestActivationGroupTriggeredEvent.h"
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
#include "Events/QuestPrereqStatusFlippedEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Events/QuestTriggerDeactivatedEvent.h"
#include "Events/QuestTriggerResponseEvent.h"
#include "Events/QuestTriggerSatisfiedEvent.h"
#include "Objectives/QuestObjective.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Quests/ActivationGroupListenerNode.h"
#include "Quests/Quest.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/QuestNodeBase.h"
#include "Quests/QuestPrereqRuleNode.h"
#include "Quests/QuestRewardNode.h"
#include "Quests/QuestStep.h"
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
#include "Misc/ScopeExit.h"
#include "Quests/Types/QuestRewardActivationContext.h"
#include "Rewards/QuestRewardBase.h"
#if WITH_EDITOR
#include "Components/QuestGiverComponent.h"
#endif

namespace
{
    /**
     * Overlay a caller-supplied attribution payload onto a framework-assembled context. Returns Base with
     * Overlay's populated FQuestContextBase fields layered on top - NodeInfo (graph identity) stays from
     * Base; Instigator / CustomData / CustomTag / OriginTag / OriginChain from Overlay win where populated. Used at
     * request-handler boundaries to let BP callers' attribution data carry through into lifecycle event
     * payloads without losing the framework's node-perspective metadata.
     */
    FQuestEventPayload OverlayCallerContext(const FQuestEventPayload& Base, const FQuestEventPayload& Overlay)
    {
        FQuestEventPayload Result = Base;
        if (Overlay.Instigator.IsValid())   Result.Instigator = Overlay.Instigator;
        if (Overlay.CustomData.IsValid())   Result.CustomData = Overlay.CustomData;
        if (Overlay.CustomTag.IsValid())    Result.CustomTag = Overlay.CustomTag;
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
        const TMap<FName, TObjectPtr<const UQuestNodeBase>>& LoadedNodeInstances,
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
        if (const TObjectPtr<const UQuestNodeBase>* AnchorPtr = LoadedNodeInstances.Find(PublishAnchor.GetTagName()))
        {
            if (const UQuestNodeBase* AnchorInstance = *AnchorPtr)
            {
                for (const FGameplayTag& Alias : AnchorInstance->GetAssetScopedAliasTags())
                {
                    if (Alias.IsValid()) Channels.Add(Alias);
                }
            }
        }

        Signals->PublishMessageOnChannels(MoveTemp(Channels), FQuestActivationFailedEvent(InputTag, InputName, EQuestActivationBlocker::UnknownQuest, Payload));
    }

    /** A utility node, such as Add Fact or a Prereq Gate, sits under a key that starts with Util_ and is not a gameplay tag. */
    bool IsUtilityNodeKey(FName Key)
    {
        return Key.ToString().StartsWith(TEXT("Util_"));
    }

    /**
     * A questline's compiled alias pairs, grouped by the contextual key each alias spells. Registration and description both
     * read a node's aliases from here, so the two can't disagree about which spellings a node has.
     */
    TMap<FName, TArray<FName>> GroupCompiledAliasesByContextual(const UQuestlineGraph& Graph)
    {
        TMap<FName, TArray<FName>> AliasFNamesByContextual;
        for (const FQuestCompiledNodeAlias& Alias : Graph.GetCompiledNodeAliases())
        {
            AliasFNamesByContextual.FindOrAdd(Alias.ContextualFName).Add(Alias.AliasFName);
        }
        return AliasFNamesByContextual;
    }

    /**
     * Calls Op for each pipe-separated "Contextual=Other" pair in one of a questline asset's registry tags, written by
     * UQuestlineGraph::GetAssetRegistryTags at save. A pair naming a tag that is no longer registered (an asset compiled
     * against tags since removed) is skipped and counted in OutSkipped.
     */
    void ForEachCompiledTagPair(const FAssetData& Asset, const TCHAR* TagKey, int32& OutSkipped, TFunctionRef<void(FGameplayTag, FGameplayTag)> Op)
    {
        FString Value;
        if (!Asset.GetTagValue(TagKey, Value) || Value.IsEmpty()) return;
        TArray<FString> Pairs;
        Value.ParseIntoArray(Pairs, TEXT("|"), true);
        for (const FString& PairStr : Pairs)
        {
            FString Left, Right;
            if (!PairStr.Split(TEXT("="), &Left, &Right)) { ++OutSkipped; continue; }
            const FGameplayTag Contextual = UGameplayTagsManager::Get().RequestGameplayTag(FName(*Left), false);
            const FGameplayTag Other      = UGameplayTagsManager::Get().RequestGameplayTag(FName(*Right), false);
            if (!Contextual.IsValid() || !Other.IsValid()) { ++OutSkipped; continue; }
            Op(Contextual, Other);
        }
    }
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
        RecentGiverActors.Reset();

        // What it was listening to on behalf of its nodes.
        for (auto& Pair : PrerequisiteWaitHandles)
        {
            FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, Pair.Value);
        }
        PrerequisiteWaitHandles.Reset();

        for (auto& Pair : PrerequisiteRuleHandles)
        {
            FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, Pair.Value);
        }
        PrerequisiteRuleHandles.Reset();

        for (const auto& Pair : ActivationGroupListening)
        {
            QuestSignalSubsystem->UnsubscribeMessage(Pair.Value.GroupTag, Pair.Value.Handle);
        }
        ActivationGroupListening.Reset();
    }
    if (QuestStateSubsystem)
    {
        QuestStateSubsystem->OnSnapshotApplying.Remove(SnapshotApplyingHandle);
        QuestStateSubsystem->OnSnapshotApplied.Remove(SnapshotAppliedHandle);
    }
    DisarmRestoreOnNextLevelLoad();
    Super::Deinitialize();
}

void UQuestManagerSubsystem::CheckQuestObjectives(FGameplayTag Channel, const FInstancedStruct& RawEvent)
{
    const FQuestTriggerFiredEvent* Event = RawEvent.GetPtr<FQuestTriggerFiredEvent>();
    if (!Event) return;

    TObjectPtr<const UQuestNodeBase>* NodePtr = LoadedNodeInstances.Find(Channel.GetTagName());
    if (!NodePtr) return;

    const UQuestStep* Step = Cast<UQuestStep>(*NodePtr);
    UQuestObjective* Objective = Step ? ReadRecord(*Step).Objective.Get() : nullptr;
    if (!Objective) return;

    // An objective that has completed takes no more input. While its completion is held the Step is still running, so the fire is
    // refused with what the completion waits on.
    const bool bCompletionHeld = Objective->HasCompleted() && DeferredCompletions.Contains(Step->GetContextualTag());
    if (Objective->HasCompleted() && !bCompletionHeld) return;

    // Build the trigger context - the gate echoes it on a refusal, and the objective gets it otherwise.
    FQuestObjectiveTriggerContext Context;
    Context.TriggeredActor = Cast<AActor>(Event->TriggeredActor);
    Context.Instigator = Cast<AActor>(Event->Instigator);
    Context.CustomData = Event->CustomData;
    Context.CustomTag = Event->CustomTag;
    Context.OriginatingTriggerComponent = Event->OriginatingTriggerComponent;

    if (!AllowStepProgress(Step, EQuestProgressRequest::Input, Context, bCompletionHeld)) return;
    if (bCompletionHeld)
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("CheckQuestObjectives: '%s' holds its completion and nothing stands in its way right now - the fire is dropped"),
            *Step->GetContextualTag().ToString());
        return;
    }

    Objective->DispatchTryCompleteObjective(Context);
}

bool UQuestManagerSubsystem::AllowStepProgress(const UQuestStep* Step, const EQuestProgressRequest Request, const FQuestObjectiveTriggerContext& Context,
    const bool bCompletionHeld)
{
    const FGameplayTag StepTag = Step->GetContextualTag();
    const TCHAR* RequestName = Request == EQuestProgressRequest::Input  ? TEXT("a unit of input")
                             : Request == EQuestProgressRequest::Report ? TEXT("a progress report")
                                                                        : TEXT("a completion");

    // Manual Block gate - a Blocked step refuses all progress. Block leaves the trigger active so the player can poke it
    // for feedback (Block doesn't disable targets - that's Deactivate's job), but nothing advances until ClearBlocked.
    // Distinct from the prerequisite gate below: this is the SetBlocked / SetQuestBlocked fact, not a prereq expression.
    // Publishes ProgressRefused with Reason=Blocked so consumers can tell the two refusals apart.
    if (FQuestLifecycleQuery::IsBlocked(WorldState, StepTag))
    {
        FQuestActivationBlocker Blocker;
        Blocker.Reason = EQuestActivationBlocker::Blocked;
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("AllowStepProgress: '%s' refused %s - the Step is Blocked. ClearBlocked lets it advance."),
            *StepTag.ToString(), RequestName);
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestProgressRefusedEvent(StepTag, { Blocker }, Context));
        return false;
    }

    // Prerequisites refuse only input here, and only under Gate Progression. A given Step is checked too: the give checked
    // prerequisites once, but they can stop holding while the Step runs. A held completion waits on them under either setting.
    const bool bPrerequisitesGateThis = bCompletionHeld
        || (Request == EQuestProgressRequest::Input && Step->GetPrerequisiteGateMode() == EPrerequisiteGateMode::GatesProgression);
    if (!bPrerequisitesGateThis || Step->PrerequisiteExpression.IsAlways())
    {
        return true;
    }

    // Leaf status is still built for the refusal payload - subscribers report WHICH leaves are unsatisfied. The gate decision
    // comes from the hold-aware evaluation instead, so a held source keeps the step gated even though every leaf now reads as
    // satisfied.
    const FQuestPrereqStatus PrereqStatus = Step->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem);
    const auto IsSourceHeld = [this](FGameplayTag Source) { return IsQuestAdvancementHeld(Source); };
    const EPrereqTriState GateState = Step->PrerequisiteExpression.EvaluateWithHolds(WorldState, QuestStateSubsystem, IsSourceHeld);
    if (GateState == EPrereqTriState::Satisfied) return true;

    // THE REASON DISTINGUISHES TWO SITUATIONS THAT USED TO LOOK IDENTICAL and want opposite responses from a player:
    // Unsatisfied means "go do the thing this depends on", Indeterminate means "everything is done, wait a moment." Reporting
    // the second as PrereqUnmet also shipped an EMPTY UnsatisfiedLeafTags, because every leaf really is satisfied - so a UI
    // listing what remains would have shown nothing at all.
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
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("AllowStepProgress: '%s' refused %s - prerequisite gate %s. Unsatisfied leaves: [%s]"),
            *StepTag.ToString(), RequestName,
            GateState == EPrereqTriState::Indeterminate ? TEXT("is held for advancement") : TEXT("is unmet"), *Unsatisfied);
    }

    // Published on every perspective of the Step, so a subscriber on any of them hears the refusal.
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestProgressRefusedEvent(StepTag, { Blocker }, Context));
    return false;
}

void UQuestManagerSubsystem::RegisterQuestlineGraph(UQuestlineGraph* Graph)
{
    if (!Graph) return;

    // Register this graph under its identity tag so questline-level reward delivery (CompleteQuestline) can resolve
    // a resolution's GraphTag back to the asset and read its QuestlineRewards. Read the identity the compiler stamped
    // rather than recomposing it: the old composition used the RAW QuestlineID, so a questline relying on the documented
    // empty-ID asset-name fallback composed "SimpleQuest.Questline." and never registered here at all.
    if (const FGameplayTag IdentityTag = Graph->GetIdentityTag(); IdentityTag.IsValid())
    {
        LiveGraphsByIdentity.Add(IdentityTag, Graph);
    }

    // Flatten this graph's compiled questline-level rewards (its own + any linked questlines inlined into it) into the
    // by-identity lookup, so delivery and reward queries resolve an embedded questline's rewards without its source
    // asset (which is never loaded at runtime). Keyed by the same identity tag name the compiler attributes resolutions to.
    for (const TPair<FName, FQuestCompiledQuestlineRewards>& Entry : Graph->CompiledQuestlineRewards)
    {
        LiveQuestlineRewardsByIdentity.Add(Entry.Key, Entry.Value);
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("RegisterQuestlineGraph: '%s' - compiled questline rewards for identity '%s' (%d outcome set(s))"),
            *Graph->GetName(),
            *Entry.Key.ToString(),
            Entry.Value.RewardsByOutcome.Num());
    }

    // Build a contextual-FName to alias-FNames lookup from the graph's persisted alias pairs, so each instance can
    // resolve its own AssetScopedAliasTags at registration (the class-channel perspectives it publishes on). This
    // makes explicit the alias resolution the old AuthoredNodeGuid merge performed as a side effect - each placement
    // now resolves its aliases independently, with no dependence on a duplicate registration to merge against.
    const TMap<FName, TArray<FName>> AliasFNamesByContextual = GroupCompiledAliasesByContextual(*Graph);

    int32 NewlyRegistered = 0;
    int32 SkippedAlreadyRegistered = 0;
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        // Compiled is the one node pointer the manager can write through. Registration finishes what the compile left: it resolves the
        // node's tags against the tags this process has registered, and every game that registers the questline writes the same values.
        // After that the manager holds the node as const, here and in LoadedNodeInstances, and nothing a game does writes to it.
        if (UQuestNodeBase* Compiled = Pair.Value)
        {
            // PrereqRule monitors are singleton-per-rule by design - the same RuleTagName key is emitted by every
            // compile context that references the rule (each emits its own Monitor instance with its own
            // Expression compiled against that context's leaves). This deduplication keeps the first-registered
            // Monitor and skips the rest so the rule has exactly one wired-up evaluator + subscription set in
            // LoadedNodeInstances. The skipped Monitor instances stay dormant in their owning graph's
            // CompiledNodes but never get OnRegisteredWithManager called.
            if (LoadedNodeInstances.Contains(Pair.Key))
            {
                ++SkippedAlreadyRegistered;
                continue;
            }

            // Per-placement registration: every compiled placement is its own runtime instance, keyed in
            // LoadedNodeInstances by its ContextualTag alone. The same authored sub-questline placed N times (or
            // compiled standalone and inlined elsewhere) yields N independent instances with independent progress -
            // they do not merge. Cross-asset observers reach all placements of a class through the shared
            // AssetScopedAliasTag at publish time (see GetAssetScopedAliasTags and the multi-channel publish), not
            // through merged LoadedNodeInstances keys. Util_ keys remain per-context by design.
            const bool bIsUtilityKey = IsUtilityNodeKey(Pair.Key);

            if (!bIsUtilityKey)
            {
                Compiled->ResolveContextualTag(Pair.Key);
                if (const TArray<FName>* Aliases = AliasFNamesByContextual.Find(Pair.Key))
                {
                    Compiled->ResolveAssetScopedAliasTags(*Aliases);
                }
            }
            // A save finds a node by its ID. Older versions compiled Activation Group nodes without one, so those get one from their key.
            if (!Compiled->QuestContentGuid.IsValid()) Compiled->QuestContentGuid = FGuid::NewDeterministicGuid(Pair.Key.ToString());

            const UQuestNodeBase* Instance = Compiled;
            RegisterLoadedNodeInstance(Pair.Key, Instance);
            Instance->OnRegisteredWithManager(MakeNodeCall());
            if (const UQuestStep* Step = Cast<UQuestStep>(Instance))
            {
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
            if (Instance->GetContextualTag().IsValid())
            {
                // Centralized: KnownQuests + alias mapping + container classification + display data, for canonical
                // and every AssetScopedAliasTag the instance carries. The helper handles all perspective bookkeeping
                // so this site doesn't have to mirror it.
                RegisterAllNodePerspectives(*Instance, Instance->GetContextualTag(), Instance->GetAssetScopedAliasTags());
            }
            ++NewlyRegistered;
        }
    }

    // Asset-level display data, under the questline's own tag. RegisterAllNodePerspectives covered the nodes.
    RegisterQuestlineAssetDisplay(*Graph);
    
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("RegisterQuestlineGraph: '%s' - registered %d new node instance(s); skipped %d already registered (FName)"),
        *Graph->GetName(),
        NewlyRegistered,
        SkippedAlreadyRegistered);

    // Resolve Quest or Set Quest Blocked may have been given a linked questline's own tag before anything that places it was loaded. Now that
    // tag has a placement to stand for. If it has several, the outcome or the block is dropped, and ResolvePlacedQuestline says so.
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        const FGameplayTag IdentityTag = Pair.Value ? Pair.Value->GetLinkedInnerIdentityTag() : FGameplayTag();
        if (!IdentityTag.IsValid()) continue;

        FQuestDeferredCompletion Completion;
        const bool bStored = StoredOutcomes.RemoveAndCopyValue(IdentityTag, Completion);

        // The questline's own tag also reads Blocked while one of its placements is. That block already has its placement.
        const TArray<FGameplayTag>* Placements = QuestStateSubsystem ? QuestStateSubsystem->PlacementsByIdentity.Find(IdentityTag) : nullptr;
        const auto IsPlacementBlocked = [this](const FGameplayTag& Placement) { return FQuestLifecycleQuery::IsBlocked(WorldState, Placement); };
        const bool bBlocked = FQuestLifecycleQuery::IsBlocked(WorldState, IdentityTag)
            && !(Placements && Placements->ContainsByPredicate(IsPlacementBlocked));
        if (!bStored && !bBlocked) continue;

        const FGameplayTag PlacementTag = ResolvePlacedQuestline(IdentityTag);
        if (bStored && PlacementTag.IsValid()) StoredOutcomes.Add(PlacementTag, Completion);
        if (bBlocked)
        {
            RemoveStateFactAcrossPerspectives(IdentityTag, EQuestStateLeaf::Blocked);
            AddStateFactAcrossPerspectives(PlacementTag, EQuestStateLeaf::Blocked);
        }
    }

    // Reachability walk: identify listener-graphs reachable from this graph's outward setters and async-load them.
    // Cascade-naturally: each newly-loaded graph's RegisterQuestlineGraph triggers its own WarmReachableGraphs, fan-
    // ning out until the closure is reached. KnownLoadedGraphPaths gates cycles + parallel-fan-in.
    WarmReachableGraphs(Graph);
}

FGameplayTag UQuestManagerSubsystem::ResolveToCanonicalTag(FGameplayTag InputTag) const
{
    if (!InputTag.IsValid()) return FGameplayTag();

    if (TObjectPtr<const UQuestNodeBase> const* InstancePtr = LoadedNodeInstances.Find(InputTag.GetTagName()))
    {
        if (*InstancePtr)
        {
            const FGameplayTag Canonical = (*InstancePtr)->GetContextualTag();
            if (Canonical.IsValid()) return Canonical;
        }
    }
    return InputTag;
}

FGameplayTag UQuestManagerSubsystem::ResolveSingleCanonicalForMutation(FGameplayTag InputTag) const
{
    if (!InputTag.IsValid() || !QuestStateSubsystem) return FGameplayTag();

    TArray<FGameplayTag> Canonicals = QuestStateSubsystem->ResolveCanonicalTags(InputTag);

    // The list always starts with the tag that was asked about. A tag that is only a second name for what is placed is no placement
    // itself: nothing is loaded under it. Counted, it made one placement read as two.
    if (Canonicals.Num() > 1 && !LoadedNodeInstances.Contains(InputTag.GetTagName())) Canonicals.RemoveAt(0);
    if (Canonicals.Num() == 1) return Canonicals[0];

    UE_LOG(LogSimpleQuestActivation, Warning,
        TEXT("Mutation request on '%s' resolves to %d placements - class-channel mutations are instance-specific; "
             "address a single placement by its contextual tag. Request ignored."),
        *InputTag.ToString(),
        Canonicals.Num());
    return FGameplayTag();
}

FGameplayTag UQuestManagerSubsystem::ResolvePlacedQuestline(const FGameplayTag QuestTag) const
{
    if (!QuestTag.IsValid() || !QuestStateSubsystem) return QuestTag;

    // Started on its own and still running, so its tag means that run, whether or not it is placed anywhere.
    if (UnfinishedRuns.Contains(QuestTag)) return QuestTag;

    TArray<FGameplayTag> Placements;
    if (const TArray<FGameplayTag>* Known = QuestStateSubsystem->PlacementsByIdentity.Find(QuestTag))
    {
        for (const FGameplayTag& Placement : *Known)
        {
            if (LoadedNodeInstances.Contains(Placement.GetTagName())) Placements.Add(Placement);
        }
    }
    if (Placements.IsEmpty()) return QuestTag;
    if (Placements.Num() == 1) return Placements[0];

    UE_LOG(LogSimpleQuestActivation, Warning,
        TEXT("'%s' is placed %d times (%s), so its own tag doesn't say which one to act on. Use the tag of the placement instead. Request ignored."),
        *QuestTag.ToString(),
        Placements.Num(),
        *FString::JoinBy(Placements, TEXT(", "), [](const FGameplayTag& Placement) { return Placement.ToString(); }));
    return FGameplayTag();
}

void UQuestManagerSubsystem::AddStateFactAcrossPerspectives(FGameplayTag InputTag, EQuestStateLeaf Leaf)
{
    if (!WorldState || !InputTag.IsValid()) return;

    const FGameplayTag CanonicalTag = ResolveToCanonicalTag(InputTag);
    if (!CanonicalTag.IsValid()) return;

    // Written under every one of the quest's tags before anyone hears of it under the first.
    const FScopedFactChanges Together(WorldState);

    const FGameplayTag CanonicalFact = FQuestTagComposer::ResolveStateFactTag(CanonicalTag, Leaf);
    if (CanonicalFact.IsValid()) WorldState->AddFact(CanonicalFact);

    if (const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()))
    {
        for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
        {
            if (AliasTag.IsValid() && AliasTag != CanonicalTag)
            {
                const FGameplayTag AliasFact = FQuestTagComposer::ResolveStateFactTag(AliasTag, Leaf);
                if (AliasFact.IsValid()) WorldState->AddFact(AliasFact);
            }
        }

        // A LinkedQuestline placement also speaks for the ASSET it placed. That identity is not in the node's alias
        // set - aliases are minted for content INSIDE a linked asset, never for the placement sitting in the outer
        // graph - so without this an embedded questline's identity receives no lifecycle state at all. Written here
        // rather than derived so the COUNT stays meaningful: two placements of one route leave the identity at 2,
        // matching what its inner Steps' aliases already read, and each release decrements it symmetrically.
        // COMPLETED IS EXCLUDED: CompleteQuestline already writes it at the inner identity when the questline's
        // own Exit resolves, which happens once per placement. Fanning it out here as well double-counts - a route
        // placed twice read 4 instead of 2. The identity's Completed is a statement about the QUESTLINE resolving and
        // belongs to the resolution path; the transient leaves below have no other writer at an identity.
        const bool bLeafOwnedByGraphResolution = (Leaf == EQuestStateLeaf::Completed);
        if (const FGameplayTag InnerIdentity = Instance->GetLinkedInnerIdentityTag();
            InnerIdentity.IsValid() && !bLeafOwnedByGraphResolution)
        {
            const FGameplayTag IdentityFact = FQuestTagComposer::ResolveStateFactTag(InnerIdentity, Leaf);
            if (IdentityFact.IsValid()) WorldState->AddFact(IdentityFact);
        }
    }
}

void UQuestManagerSubsystem::RemoveStateFactAcrossPerspectives(FGameplayTag InputTag, EQuestStateLeaf Leaf)
{
    if (!WorldState || !InputTag.IsValid()) return;

    const FGameplayTag CanonicalTag = ResolveToCanonicalTag(InputTag);
    if (!CanonicalTag.IsValid()) return;

    // *** A PLACEMENT TAKES BACK ONLY WHAT IT PUT THERE. *** The tags it shares count every placement that has this fact, so one that doesn't
    // have it would take away another's.
    const FGameplayTag CanonicalFact = FQuestTagComposer::ResolveStateFactTag(CanonicalTag, Leaf);
    if (CanonicalFact.IsValid() && !WorldState->HasFact(CanonicalFact)) return;

    // Written under every one of the quest's tags before anyone hears of it under the first.
    const FScopedFactChanges Together(WorldState);
    if (CanonicalFact.IsValid()) WorldState->RemoveFact(CanonicalFact);

    if (const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()))
    {
        for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
        {
            if (AliasTag.IsValid() && AliasTag != CanonicalTag)
            {
                const FGameplayTag AliasFact = FQuestTagComposer::ResolveStateFactTag(AliasTag, Leaf);
                if (AliasFact.IsValid()) WorldState->RemoveFact(AliasFact);
            }
        }

        // Symmetric partner to the placement-identity write in AddStateFactAcrossPerspectives. Every add must have
        // exactly one matching remove or the shared identity's count never returns to zero.
        // Same exclusion as the add side, so the pairing stays exact. Completed is append-only and never reaches
        // here in practice, but leaving it out keeps the two helpers symmetric by construction rather than by luck.
        const bool bLeafOwnedByGraphResolution = (Leaf == EQuestStateLeaf::Completed);
        if (const FGameplayTag InnerIdentity = Instance->GetLinkedInnerIdentityTag();
            InnerIdentity.IsValid() && !bLeafOwnedByGraphResolution)
        {
            const FGameplayTag IdentityFact = FQuestTagComposer::ResolveStateFactTag(InnerIdentity, Leaf);
            if (IdentityFact.IsValid()) WorldState->RemoveFact(IdentityFact);
        }
    }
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

    // The state registry holds the identity of the resolution that wrote each mirror fact, so a node woken by one
    // can recover it. Stamp before AddFact: AddFact broadcasts synchronously, so the woken node must be able to read
    // the identity the instant it fires.
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;

    const FScopedFactChanges Together(WorldState);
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
    if (CanonicalFact.IsValid())
    {
        if (StateSubsystem) StateSubsystem->StampPathFactWriteEventID(CanonicalFact, OriginatingEventID);
        WorldState->AddFact(CanonicalFact);
    }

    if (const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()))
    {
        for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
        {
            if (AliasTag.IsValid() && AliasTag != CanonicalTag)
            {
                const FGameplayTag AliasFact = FQuestTagComposer::ResolvePathFactTag(AliasTag, PathIdentity);
                if (AliasFact.IsValid())
                {
                    if (StateSubsystem) StateSubsystem->StampPathFactWriteEventID(AliasFact, OriginatingEventID);
                    WorldState->AddFact(AliasFact);
                }
            }
        }
    }
}

void UQuestManagerSubsystem::ClearPathFactAcrossPerspectives(FGameplayTag InputTag, FName PathIdentity)
{
    if (!WorldState || !InputTag.IsValid() || PathIdentity.IsNone()) return;

    const FGameplayTag CanonicalTag = ResolveToCanonicalTag(InputTag);
    if (!CanonicalTag.IsValid()) return;

    // Drop the recorded write-identity alongside the fact so the map doesn't retain a stale entry after a reset.
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;

    const FScopedFactChanges Together(WorldState);
    const FGameplayTag CanonicalFact = FQuestTagComposer::ResolvePathFactTag(CanonicalTag, PathIdentity);
    if (CanonicalFact.IsValid())
    {
        if (StateSubsystem) StateSubsystem->ClearPathFactWriteEventID(CanonicalFact);
        WorldState->ClearFact(CanonicalFact);
    }

    if (const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()))
    {
        for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
        {
            if (AliasTag.IsValid() && AliasTag != CanonicalTag)
            {
                const FGameplayTag AliasFact = FQuestTagComposer::ResolvePathFactTag(AliasTag, PathIdentity);
                if (AliasFact.IsValid())
                {
                    if (StateSubsystem) StateSubsystem->ClearPathFactWriteEventID(AliasFact);
                    WorldState->ClearFact(AliasFact);
                }
            }
        }
    }
}

const UQuestNodeBase* UQuestManagerSubsystem::FindNodeInstanceByAuthoredGuid(const FGuid& AuthoredNodeGuid) const
{
    if (!AuthoredNodeGuid.IsValid()) return nullptr;
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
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
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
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
    if (!QuestTag.IsValid() || !WorldState)
    {
        return;
    }

    // Never wipe an in-flight run's mirrors: a currently-Live quest is mid-progress and its mirrors are load-bearing.
    const FGameplayTag LiveFact = FQuestTagComposer::ResolveStateFactTag(QuestTag, EQuestStateLeaf::Live);
    if (LiveFact.IsValid() && WorldState->HasFact(LiveFact))
    {
        return;
    }

    UGameInstance* GI = GetGameInstance();
    UQuestStateSubsystem* Registry = GI ? GI->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!Registry)
    {
        return;
    }

    // Clear the clearable projection for every distinct path this quest has resolved through. The append-only
    // resolution registry and the Completed anchor are never touched - only the mirror that resettable gates read.
    const FScopedFactChanges Together(WorldState);
    TSet<FName> ClearedPaths;
    for (const FQuestResolutionEntry& Entry : Registry->GetResolutionHistory(QuestTag))
    {
        if (!Entry.PathIdentity.IsNone() && !ClearedPaths.Contains(Entry.PathIdentity))
        {
            ClearPathFactAcrossPerspectives(QuestTag, Entry.PathIdentity);
            ClearedPaths.Add(Entry.PathIdentity);
        }
    }
    if (FQuestLifecycleQuery::IsDeactivated(WorldState, QuestTag)) RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Deactivated);

    // A prerequisite on a Start pin goes by what has led into the Quest or questline, which is no fact, so forgetting it publishes no event.
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    const UQuestlineGraph* Graph = Node ? nullptr : LiveGraphsByIdentity.FindRef(QuestTag).Get();
    const bool bForgetsEntries = Node ? Node->IsContainerNode() && Node->IsResettableReplay() : Graph && Graph->IsCompiledResettableReplay();
    if (bForgetsEntries && Registry->StartEntriesOver(Node ? Node->GetContextualTag() : QuestTag)) RecheckPrerequisiteRules();
}

TArray<const UQuestNodeBase*> UQuestManagerSubsystem::GatherRegisteredNodes(const UQuestlineGraph* Graph) const
{
    TArray<const UQuestNodeBase*> Registered;
    if (!Graph) return Registered;

    // A key registered to a different instance belongs to whichever graph registered it first (a rule monitor shared across
    // graphs), so it is that graph's to end.
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : Graph->GetCompiledNodes())
    {
        if (Pair.Value && LoadedNodeInstances.FindRef(Pair.Key) == Pair.Value)
        {
            Registered.AddUnique(Pair.Value.Get());
        }
    }
    return Registered;
}

TArray<const UQuestNodeBase*> UQuestManagerSubsystem::GatherNodesInside(const FGameplayTag ContainerTag) const
{
    // A utility node has no tag of its own, but the compiler ends its key with where it is: Util_<id>__<path>.
    const FString ContainerPath = ContainerTag.ToString().RightChop(FQuestTagComposer::IdentityNamespace.Len());

    TArray<const UQuestNodeBase*> Inside;
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        const UQuestNodeBase* Node = Pair.Value.Get();
        if (!Node) continue;

        const FGameplayTag NodeTag = Node->GetContextualTag();
        if (NodeTag.IsValid())
        {
            if (NodeTag != ContainerTag && NodeTag.MatchesTag(ContainerTag)) Inside.AddUnique(Node);
            continue;
        }

        FString Id, Path;
        if (Pair.Key.ToString().Split(TEXT("__"), &Id, &Path) && (Path == ContainerPath || Path.StartsWith(ContainerPath + TEXT("."))))
        {
            Inside.AddUnique(Node);
        }
    }
    return Inside;
}

TArray<const UQuestNodeBase*> UQuestManagerSubsystem::GatherEverythingInside(const FGameplayTag QuestTag) const
{
    return LoadedNodeInstances.Contains(QuestTag.GetTagName())
        ? GatherNodesInside(QuestTag)
        : GatherRegisteredNodes(LiveGraphsByIdentity.FindRef(QuestTag).Get());
}

TArray<FGameplayTag> UQuestManagerSubsystem::GatherBlockTargets(const FGameplayTag QuestTag, const bool bInnerGraphs) const
{
    TArray<FGameplayTag> Targets{ QuestTag };
    if (!bInnerGraphs) return Targets;

    // A utility node has no tag, so nothing can Block it. What it leads to is Blocked, and that is what refuses.
    for (const UQuestNodeBase* Node : GatherEverythingInside(QuestTag))
    {
        if (const FGameplayTag NodeTag = Node->GetContextualTag(); NodeTag.IsValid()) Targets.AddUnique(NodeTag);
    }
    return Targets;
}

void UQuestManagerSubsystem::EndQuestlineRun(UQuestlineGraph* Graph)
{
    if (!Graph) return;

    // Yield to a pending save restore, exactly as ActivateQuestlineGraph does. A level change caused by a load runs the old
    // level's EndPlay AFTER the snapshot was applied, so the state here is the save's, not this level's run - and ending it
    // would undo the load the player just asked for.
    if (PendingRestoreGraphs.Contains(FSoftObjectPath(Graph)))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("EndQuestlineRun: '%s' is pending a save restore - its state belongs to the save, not to a run. Skipped."),
            *Graph->GetName());
        return;
    }

    const TArray<const UQuestNodeBase*> Instances = GatherRegisteredNodes(Graph);
    if (Instances.IsEmpty())
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("EndQuestlineRun: '%s' was never registered this session - there is no run to end."),
            *Graph->GetName());
        return;
    }

    const FGameplayTag IdentityTag = Graph->GetIdentityTag();
    TArray<FGameplayTag> IdentityTags;
    if (IdentityTag.IsValid()) IdentityTags.Add(IdentityTag);

    // Loading a save made in the middle of this ends whatever is still running then.
    FQuestToDo Item(EQuestToDoKind::EndQuestlineRun, nullptr, StartsAndEndingsSoFar);
    Item.Graph = Graph;
    Item.Tag = IdentityTag;
    const FScopedQuestToDo Rest(this, Item);

    const FQuestRunTeardownTally Tally = TearDownRun(Instances, IdentityTags, true);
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
    if (Graph->GetResettableReplay() != EResettableReplay::Enabled && FQuestLifecycleQuery::IsStarted(WorldState, IdentityTag))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("EndQuestlineRun: '%s' has Resettable Replay off, so a later Start Questline will skip it as already started. ")
            TEXT("Turn Resettable Replay on at the questline level if it is meant to run again."),
            *Graph->GetName());
    }
}

void UQuestManagerSubsystem::EndAllQuestlineRuns()
{
    // Every registered instance, once each - alias keys share an instance.
    TSet<const UQuestNodeBase*> Unique;
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        if (Pair.Value) Unique.Add(Pair.Value.Get());
    }
    const TArray<const UQuestNodeBase*> Instances = Unique.Array();

    TArray<FGameplayTag> IdentityTags;
    LiveGraphsByIdentity.GetKeys(IdentityTags);

    const TGuardValue<bool> ReplacingGuard(bReplacingState, true);
    const FQuestRunTeardownTally Tally = TearDownRun(Instances, IdentityTags, false);
    StateReplacedAt = ++StartsAndEndingsSoFar;

    // Both can also name questlines that aren't loaded, which the teardown can't reach.
    UnfinishedRuns.Reset();
    StoredOutcomes.Reset();
    PendingToDo = FQuestToDoList();
    GraphsBeingRestored.Reset();
    NodesToRestore.Reset();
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
    if (!QuestStateSubsystem)
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("ResetQuestState: no QuestStateSubsystem - nothing reset."));
        return;
    }

    // A new game is a load with nothing in it. Applying the empty snapshot ends every run first (HandleSnapshotApplying),
    // then clears every fact and all history and restarts quest time at zero.
    QuestStateSubsystem->ApplySnapshot(FSimpleQuestSaveSnapshot());

    // And nothing is left staged to restore over it on the next level load.
    StashPendingRestore({}, {}, {});
    DisarmRestoreOnNextLevelLoad();

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("ResetQuestState: SimpleQuest is at a new game - no facts, no history, quest time zero, no restore staged."));
}

void UQuestManagerSubsystem::HandleSnapshotApplying()
{
    // A snapshot REPLACES the session. Every live objective, armed node, parked activation, and hold was built from the
    // state about to be swapped out, so end them first; the restore rebuilds whatever the snapshot says is live.
    EndAllQuestlineRuns();
}

void UQuestManagerSubsystem::HandleSnapshotApplied()
{
    // WorldState took the snapshot's facts in one bulk swap, which publishes no per-fact events, so nothing subscribed to a
    // fact channel woke for it. Let standing claims (prerequisite rules) re-check against what just arrived.
    RecheckPrerequisiteRules();
}

void UQuestManagerSubsystem::RecheckPrerequisiteRules()
{
    TSet<const UQuestNodeBase*> Visited;
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        const UQuestNodeBase* Node = Pair.Value;
        if (!Node || Visited.Contains(Node)) continue;
        Visited.Add(Node);
        Node->OnQuestStateReplaced(MakeNodeCall());
    }
}

FQuestToDoNodeState& UQuestManagerSubsystem::RecordOf(const UQuestNodeBase& Node)
{
    return NodeRecords.FindOrAdd(Node.GetQuestGuid());
}

const FQuestToDoNodeState& UQuestManagerSubsystem::ReadRecord(const UQuestNodeBase& Node) const
{
    static const FQuestToDoNodeState Empty;
    const FQuestToDoNodeState* Record = NodeRecords.Find(Node.GetQuestGuid());
    return Record ? *Record : Empty;
}

int32 UQuestManagerSubsystem::NoteStarted(const UQuestNodeBase& Node)
{
    const int32 Now = ++StartsAndEndingsSoFar;
    RecordOf(Node).StartedAt = Now;
    return Now;
}

int32 UQuestManagerSubsystem::NoteEnded(const FGameplayTag QuestTag)
{
    const int32 Now = ++StartsAndEndingsSoFar;
    if (const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName())) RecordOf(*Node).EndedAt = Now;
    else QuestlineEndedAt.Add(QuestTag, Now);
    return Now;
}

bool UQuestManagerSubsystem::RunEndedSince(const int32 Since, const UQuestNodeBase* Node, const FGameplayTag QuestlineTag) const
{
    return (Node ? ReadRecord(*Node).RunEndedAt : QuestlineEndedAt.FindRef(QuestlineTag)) > Since;
}

void UQuestManagerSubsystem::EndLifecycles(const TArray<const UQuestNodeBase*>& Instances, const TArray<FGameplayTag>& IdentityTags, const bool bPublish, FQuestRunTeardownTally& Tally)
{
    TSet<const UQuestNodeBase*> RunInstances;
    for (const UQuestNodeBase* Instance : Instances)
    {
        if (Instance) RunInstances.Add(Instance);
    }

    // *** NOTHING HERE STARTS AGAIN UNTIL ALL OF IT HAS ENDED. *** Objectives clean up and subscribers hear DEACTIVATED in the middle
    // of this, and either can complete a Step, activate one, or resolve a Quest. Whatever that started would outlive the run, so
    // ActivateNodeByTag, the exits, and Resolve Quest all check these two sets first.
    TSet<FGameplayTag> Questlines = EndingQuestlines;
    Questlines.Append(IdentityTags);
    for (const UQuestNodeBase* Instance : RunInstances) Questlines.Add(Instance->GetLinkedInnerIdentityTag());
    const TGuardValue<TSet<const UQuestNodeBase*>> NodesGuard(EndingNodes, EndingNodes.Union(RunInstances));
    const TGuardValue<TSet<FGameplayTag>> QuestlinesGuard(EndingQuestlines, Questlines);

    // Anything still starting or completing further up the call stack finds out from these that its run is over.
    const int32 Now = ++StartsAndEndingsSoFar;
    for (const UQuestNodeBase* Instance : RunInstances)
    {
        FQuestToDoNodeState& Record = RecordOf(*Instance);
        Record.EndedAt = Now;
        Record.RunEndedAt = Now;
    }
    for (const FGameplayTag& IdentityTag : IdentityTags) QuestlineEndedAt.Add(IdentityTag, Now);

    // 1. PARKED ACTIVATIONS FIRST. Dropping or releasing a hold replays the whole parked queue, so an activation parked on this
    // content would otherwise be replayed into it after it has ended.
    Tally.DroppedParked = ParkedActivations.RemoveAll([&RunInstances](const FQuestToDo& Parked) { return RunInstances.Contains(Parked.Node); });

    // 2. SNAPSHOT WHAT IS ACTIVE BEFORE ANYTHING ENDS. A container's Live and a standalone questline's are derived from their
    // Steps, so they read inactive the moment the last Step goes - and would never be told the run ended. One that has started but
    // has nothing running inside it yet isn't Live either, and is told as well.
    TArray<FGameplayTag> ActiveSteps;
    TArray<FGameplayTag> ActiveDerived;
    for (const UQuestNodeBase* Instance : RunInstances)
    {
        if (const UQuestStep* Step = Cast<UQuestStep>(Instance); Step && ReadRecord(*Step).Objective) ++Tally.ReleasedObjectives;

        // Now, not in step 4 with the rest: a Step ending below can be what meets this node's prerequisite, and it would start.
        if (Instance->CancelDeferredActivation(MakeNodeCall())) ++Tally.DisarmedNodes;

        const FGameplayTag Tag = Instance->GetContextualTag();
        if (bPublish && (FQuestLifecycleQuery::HasActiveLifecycle(WorldState, Tag) || UnfinishedRuns.Contains(Tag)))
        {
            (Instance->IsStepNode() ? ActiveSteps : ActiveDerived).AddUnique(Tag);
        }
    }
    if (bPublish)
    {
        for (const FGameplayTag& IdentityTag : IdentityTags)
        {
            if (FQuestLifecycleQuery::HasActiveLifecycle(WorldState, IdentityTag) || UnfinishedRuns.Contains(IdentityTag))
            {
                ActiveDerived.AddUnique(IdentityTag);
            }
        }
    }

    // 3. END EVERY ACTIVE LIFECYCLE, INNER-FIRST - the order a completion runs in. Steps own their state; containers and the
    // questline derive theirs from it, so deepest-first ends each one after everything inside it. RunEnded is what keeps this
    // a teardown: nothing wired to a Deactivated output happens, while observers still hear that the run ended.
    for (const FGameplayTag& StepTag : ActiveSteps)
    {
        SetQuestDeactivated(StepTag, EDeactivationSource::RunEnded);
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
        if (FQuestLifecycleQuery::HasActiveLifecycle(WorldState, Tag))
        {
            // Still active on its own account - a container waiting on a giver.
            SetQuestDeactivated(Tag, EDeactivationSource::RunEnded);
        }
        else if (FQuestLifecycleQuery::IsDeactivated(WorldState, Tag))
        {
            continue;   // something deactivated it in the meantime, an objective's cleanup for one, and that already told everyone
        }
        else
        {
            // Its Steps ending derived it inactive, which writes no Deactivated and tells nobody. Say it ended anyway.
            MarkQuestDeactivated(Tag, EDeactivationSource::RunEnded, FQuestEventPayload(), Now);
        }
        ++Tally.EndedLifecycles;
    }

    // 4. EVERY INSTANCE, BOTH MODES: drop what the manager holds for it, then let the node end its own part - release a live
    // objective (its deactivation hook fires), disarm a deferred activation, clear per-run scratch.
    for (const UQuestNodeBase* Instance : Instances)
    {
        if (!Instance) continue;
        if (const FGameplayTag Tag = Instance->GetContextualTag(); Tag.IsValid())
        {
            UnwireStepTriggerSubscriptions(Tag);
            DropDeferredCompletion(Tag);
            ClearEnablementWatch(Tag);
            RecentGiverActors.Remove(Tag);
            UnfinishedRuns.Remove(Tag);
            StoredOutcomes.Remove(Tag);
        }
        Instance->EndRun(MakeNodeCall());
    }
    for (const FGameplayTag& IdentityTag : IdentityTags)
    {
        DropDeferredCompletion(IdentityTag);
        UnfinishedRuns.Remove(IdentityTag);
        StoredOutcomes.Remove(IdentityTag);
    }
}

UQuestManagerSubsystem::FQuestRunTeardownTally UQuestManagerSubsystem::TearDownRun(const TArray<const UQuestNodeBase*>& Instances, const TArray<FGameplayTag>& IdentityTags, const bool bPublish)
{
    FQuestRunTeardownTally Tally;
    EndLifecycles(Instances, IdentityTags, bPublish, Tally);

    // 1. PUBLISH MODE: WHAT THE RUN LEAVES BEHIND. EndLifecycles wrote Deactivated so each broadcast matched the facts, but a run
    // that has ended is not "deactivated", it is over. So are Blocked, a Deactivated left from earlier in the run on a node the next
    // run may never reach, and the run's path mirrors.
    if (bPublish && WorldState)
    {
        TArray<FGameplayTag> RunTags = IdentityTags;
        for (const UQuestNodeBase* Instance : Instances)
        {
            if (!Instance) continue;
            if (const FGameplayTag Tag = Instance->GetContextualTag(); Tag.IsValid()) RunTags.AddUnique(Tag);
        }

        for (const FGameplayTag& Tag : RunTags)
        {
            // Nothing should still be active. If something is, the teardown missed a lifecycle - report it, don't paper over
            // it. A container's Live is never cleared by hand: it derives from its Steps, and the Warning is the useful part.
            // Not while a deactivation is still under way further up the call stack, as when an objective's cleanup ends the run its
            // Step is in. That Step stays Live until its deactivation finishes, and so does the Quest it is in.
            if (DeactivationCascadeDepth == 0 && FQuestLifecycleQuery::HasActiveLifecycle(WorldState, Tag))
            {
                UE_LOG(LogSimpleQuestActivation, Warning,
                    TEXT("TearDownRun: '%s' is still Live or waiting on a giver after its run ended - something outside this run ")
                    TEXT("is holding it active. A later Start Questline will see it as running."),
                    *Tag.ToString());
            }
            if (FQuestLifecycleQuery::IsBlocked(WorldState, Tag))
            {
                RemoveStateFactAcrossPerspectives(Tag, EQuestStateLeaf::Blocked);
                FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, Tag, LoadedNodeInstances,
                    FQuestUnblockedEvent(Tag, EDeactivationSource::RunEnded, FQuestEventPayload()));
                ++Tally.ClearedFacts;
            }
            if (FQuestLifecycleQuery::IsDeactivated(WorldState, Tag))
            {
                RemoveStateFactAcrossPerspectives(Tag, EQuestStateLeaf::Deactivated);
                ++Tally.ClearedFacts;
            }
            ResetQuestRunState(Tag);
        }
    }

    // 2. HOLDS, LAST: everything they could replay into is gone. Publish mode drops the holds on this run's tags with a Warning for
    // each. Silent mode is ending every run, so every hold goes without a warning: a snapshot replacing the session is not game
    // code forgetting to release.
    const int32 HoldsBefore = ActiveHolds.Num();
    if (bPublish)
    {
        TSet<FGameplayTag> HoldTags;
        HoldTags.Append(IdentityTags);
        for (const UQuestNodeBase* Instance : Instances)
        {
            if (!Instance) continue;
            HoldTags.Add(Instance->GetContextualTag());
            HoldTags.Append(Instance->GetAssetScopedAliasTags());
            HoldTags.Add(Instance->GetLinkedInnerIdentityTag());
        }
        for (const FGameplayTag& Tag : HoldTags)
        {
            if (Tag.IsValid()) ClearHoldsForEndedQuest(Tag);
        }
    }
    else
    {
        ReleaseAllQuestAdvancementHolds();
    }
    Tally.DroppedHolds = HoldsBefore - ActiveHolds.Num();

    return Tally;
}

void UQuestManagerSubsystem::RegisterLoadedNodeInstance(FName Key, const UQuestNodeBase* Instance)
{
    if (Key.IsNone() || !Instance) return;

    if (TObjectPtr<const UQuestNodeBase>* ExistingPtr = LoadedNodeInstances.Find(Key))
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

void UQuestManagerSubsystem::RegisterAllNodePerspectives(const UQuestNodeBase& Node, FGameplayTag Canonical,
    TConstArrayView<FGameplayTag> AliasTags) const
{
    if (!Canonical.IsValid()) return;

    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!StateSubsystem) return;

    const bool bIsContainer = Node.IsContainerNode();
    const FText& InDisplayName = Node.GetDisplayName();
    const FText& InDescription = Node.GetDescription();
    UQuestDisplayData* InDisplayData = Node.GetDisplayData();

    // Canonical: register directly as a node instance. RegisterAlias would bail on equal tags so we use RegisterQuestTag
    // explicitly, and this is the site that promotes a preloaded spelling to a node.
    StateSubsystem->RegisterQuestTag(Canonical, true);
    if (bIsContainer)
    {
        StateSubsystem->RegisterContainerTag(Canonical);
    }

    // A LinkedQuestline placement speaks for the asset it placed: its identity gets the wrapper's mirrored facts and rides
    // the wrapper's publishes as a channel. Tell the registry, so catch-up treats the identity as this wrapper's
    // perspective rather than as a node of its own.
    if (const FGameplayTag InnerIdentity = Node.GetLinkedInnerIdentityTag(); InnerIdentity.IsValid())
    {
        StateSubsystem->RegisterPlacementIdentity(InnerIdentity, Canonical);
    }
    StateSubsystem->RegisterDisplayData(Canonical, InDisplayName, InDescription, InDisplayData);
    // Every perspective of a node carries the same bias - a node is one thing however it is spelled, and the
    // comparator may be handed any spelling.
    StateSubsystem->RegisterOrderingKeys(Canonical, Node.NodeInfo.OrderBias, Node.NodeInfo.AuthoredPosition, Node.NodeInfo.AuthoredSubtreeEnd);

    // Aliases: register each as a perspective of Canonical. RegisterAlias folds in RegisterQuestTag internally.
    for (const FGameplayTag& AliasTag : AliasTags)
    {
        if (!AliasTag.IsValid()) continue;
        StateSubsystem->RegisterAlias(AliasTag, Canonical);
        if (bIsContainer)
        {
            StateSubsystem->RegisterContainerTag(AliasTag);
        }
        StateSubsystem->RegisterDisplayData(AliasTag, InDisplayName, InDescription, InDisplayData);
        StateSubsystem->RegisterOrderingKeys(AliasTag, Node.NodeInfo.OrderBias, Node.NodeInfo.AuthoredPosition, Node.NodeInfo.AuthoredSubtreeEnd);
    }
}

void UQuestManagerSubsystem::RegisterQuestlineAssetDisplay(const UQuestlineGraph& Graph) const
{
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!StateSubsystem) return;

    // The questline ASSET carries its own DisplayName / Description / DisplayData fields, which need their own write under the
    // questline's own tag. Without this, adopters querying GetDisplayName / GetDisplayDescription / GetDisplayData on the
    // questline tag get an empty record (or a stale leftover from some unrelated registry write); the asset's authored fields
    // are silently dropped.
    const FGameplayTag QuestlineTag = Graph.GetIdentityTag();
    if (!QuestlineTag.IsValid())
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("RegisterQuestlineAssetDisplay: '%s' - no compiled identity tag for questline ID '%s'; recompile the asset if that is "
                 "unexpected. Asset-level display data not stored; adopters querying display data on this tag receive empty."),
            *Graph.GetName(), *Graph.GetEffectiveID());
        return;
    }
    StateSubsystem->RegisterQuestTag(QuestlineTag, true);
    StateSubsystem->RegisterDisplayData(QuestlineTag, Graph.GetAuthoredDisplayName(), Graph.GetDescription(), Graph.GetDisplayData());
    // No ordering keys: a questline started on its own is nobody's node, so it has no place in anybody's
    // authored walk, and it carries no bias either - two assets that never refer to each other have no
    // authored relationship to express. Roots order by when they started, which FQuestOrdering reads from the
    // entry registry. The unregistered-tag answers (bias 0, position INDEX_NONE) are already correct here.
}

void UQuestManagerSubsystem::DescribeQuestlineGraph(const UQuestlineGraph* Graph) const
{
    if (!Graph) return;

    // The keys RegisterQuestlineGraph resolves its nodes' tags from, resolved here without writing anything onto the nodes:
    // they belong to the asset, and in PIE the server's game instance runs the very same objects.
    const TMap<FName, TArray<FName>> AliasFNamesByContextual = GroupCompiledAliasesByContextual(*Graph);
    UGameplayTagsManager& TagManager = UGameplayTagsManager::Get();

    int32 Described = 0;
    int32 Unregistered = 0;
    TArray<FGameplayTag> AliasTags;
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        // Registration gives a utility node no tag, so it has no perspective to describe.
        const UQuestNodeBase* Node = Pair.Value;
        if (!Node || IsUtilityNodeKey(Pair.Key)) continue;

        const FGameplayTag Canonical = TagManager.RequestGameplayTag(Pair.Key, false);
        if (!Canonical.IsValid())
        {
            ++Unregistered;
            continue;
        }

        AliasTags.Reset();
        if (const TArray<FName>* AliasNames = AliasFNamesByContextual.Find(Pair.Key))
        {
            for (const FName& AliasName : *AliasNames)
            {
                if (const FGameplayTag AliasTag = TagManager.RequestGameplayTag(AliasName, false); AliasTag.IsValid())
                {
                    AliasTags.Add(AliasTag);
                }
                else
                {
                    ++Unregistered;
                }
            }
        }
        RegisterAllNodePerspectives(*Node, Canonical, AliasTags);
        ++Described;
    }
    RegisterQuestlineAssetDisplay(*Graph);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("DescribeQuestlineGraph: '%s' - described %d node(s) into the catalog; no node registered or run"),
        *Graph->GetName(), Described);
    if (Unregistered > 0)
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("DescribeQuestlineGraph: '%s' - skipped %d compiled tag(s) not registered in the runtime tag manager. Recompile the "
                 "questline to refresh; if the problem persists, use Stale Quest Tags (Tools → Debug)."),
            *Graph->GetName(), Unregistered);
    }
}

void UQuestManagerSubsystem::ActivateQuestlineGraph(UQuestlineGraph* Graph, const FQuestObjectiveActivationParams& Params)
{
    if (!Graph) return;

    // Resolve the questline's own identity tag up front - used by the idempotency gate here and the asset-level lifecycle
    // publish further down. *** THE GATE BELOW FAILS OPEN ON AN INVALID TAG, *** so this has to be the identity the
    // compiler actually stamped: recomposing it dropped the empty-ID fallback, and a questline that composed an invalid
    // tag skipped the Started check entirely and restarted over its own restored save on every BeginPlay.
    const FGameplayTag QuestlineTag = Graph->GetIdentityTag();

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
    const bool bAlreadyStarted = QuestlineTag.IsValid() && FQuestLifecycleQuery::IsStarted(WorldState, QuestlineTag);
    const bool bCurrentlyLive  = QuestlineTag.IsValid() && FQuestLifecycleQuery::IsLive(WorldState, QuestlineTag);
    const bool bAuthoredReplay = Graph->GetResettableReplay() == EResettableReplay::Enabled;

    if (bAlreadyStarted && !(bAuthoredReplay && !bCurrentlyLive))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("ActivateQuestlineGraph: '%s' already started (running or restored from a save) - skipping fresh activation. ")
            TEXT("Set Resettable Replay to On at the questline level if this graph is meant to run again."),
            *Graph->GetName());
        return;
    }

    const FSoftObjectPath GraphPath(Graph);

    // Restore deferral - if a save restore is going to reconstruct this graph on the current level load, skip the fresh
    // activation so it can't race (and clobber) the restore. ApplyQuestSnapshot stashes PendingRestoreGraphs BEFORE
    // OpenLevel; RestorePendingGraphs consumes it a tick AFTER the reloaded world's BeginPlay - so a StartQuestline call
    // in a pawn/level BeginPlay fires inside that window, sees the graph still pending here, and yields. New game (no
    // snapshot applied) leaves the set empty, so activation proceeds normally. Net effect: StartQuestline is safe to call
    // unconditionally on level start - it either starts fresh or defers to the restore, with no branching at the caller.
    if (PendingRestoreGraphs.Contains(GraphPath))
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

    // *** A BLOCKED QUESTLINE REFUSES ITS START, *** as a Blocked Quest refuses its activation, and clearing the block doesn't replay it.
    // The questline can be Blocked before it is loaded, when nothing inside it exists to be Blocked, so its own tag is what is asked.
    if (FQuestLifecycleQuery::IsBlocked(WorldState, QuestlineTag))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("ActivateQuestlineGraph: '%s' refused - it is Blocked. Clear the block, then start it again."), *QuestlineTag.ToString());

        FQuestEventPayload Payload;
        Payload.NodeInfo.QuestTag = QuestlineTag;
        Payload.Instigator = Params.Instigator;
        Payload.CustomData = Params.CustomData;
        Payload.CustomTag = Params.CustomTag;
        if (QuestStateSubsystem) QuestStateSubsystem->RecordActivationRefusal(QuestlineTag, EQuestActivationBlocker::Blocked, QuestNow());
        if (QuestSignalSubsystem)
        {
            QuestSignalSubsystem->PublishMessage<FQuestActivationFailedEvent>(QuestlineTag,
                FQuestActivationFailedEvent(QuestlineTag, QuestlineTag.GetTagName(), EQuestActivationBlocker::Blocked, Payload));
        }
        return;
    }

    ActivatingGraphPaths.Add(GraphPath);
    ON_SCOPE_EXIT { ActivatingGraphPaths.Remove(GraphPath); };

    RegisterQuestlineGraph(Graph);

    // Authored replay of a questline that has already run: clear what its last run left, on the questline and on everything inside it, so
    // whatever reads it waits for this run. After a load the questline is only registered now, so this can't come any earlier. The
    // append-only Started and Completed anchors are never touched.
    if (bAlreadyStarted && bAuthoredReplay)
    {
        ResetQuestRunState(QuestlineTag);
        ResetInsideForReplay(QuestlineTag);
    }

    FQuestToDo Item(EQuestToDoKind::StartQuestline, nullptr, StartsAndEndingsSoFar);
    Item.Tag = QuestlineTag;
    Item.Time = QuestNow();
    Item.Graph = Graph;
    Item.Context.IncomingParams = Params;
    Item.Payload.NodeInfo.QuestTag = QuestlineTag;
    Item.Payload.Instigator = Params.Instigator;
    Item.Payload.CustomData = Params.CustomData;
    Item.Payload.CustomTag = Params.CustomTag;

    if (QuestlineTag.IsValid())
    {
        UnfinishedRuns.Add(QuestlineTag);

        // The questline's own ENTRY row, written before anything is published, as a node's is (HandleOnNodeStarted). It says when the
        // questline was entered and by whom, so a prerequisite on that can be met.
        //
        // *** THIS IS WHAT ORDERS SEPARATELY-STARTED QUESTLINES. *** FQuestOrdering compares two tags where they part, and for content in
        // two different assets that is at the two questlines. One without a row has no arrival to compare and falls back to its name.
        //
        // OriginTag is the launching node when a Start Questline node did it, and empty for a call from game code. The provenance is
        // ExternalAPI for both, because from inside the questline the start came from outside.
        if (QuestStateSubsystem)
        {
            QuestStateSubsystem->RecordEntry(QuestlineTag, Params.OriginTag, FGameplayTag(), Item.Time, EQuestActivationProvenance::ExternalAPI, Params,
                NAME_None, Params.OriginatingEventID);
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

    WorkThrough({ Item });
}

void UQuestManagerSubsystem::RestoreQuestlineGraph(UQuestlineGraph* Graph)
{
    if (!Graph) return;

    RegisterQuestlineGraph(Graph);

    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;

    // What has to happen now that nothing is running yet, before the rest of what the save says was still to come.
    TArray<FQuestToDo> First;
    const auto DoFirst = [this, &First](const EQuestToDoKind Kind, const UQuestNodeBase* Node, const FGameplayTag Tag)
    {
        First.Emplace_GetRef(Kind, Node, StartsAndEndingsSoFar).Tag = Tag;
    };

    // From here it goes node by node. Bringing an objective back runs game code, which can save, and it can even load another save.
    const int32 LoadedAt = StateReplacedAt;
    const FSoftObjectPath Path(Graph);
    PendingRestoreGraphs.Remove(Path);
    GraphsBeingRestored.Remove(Path);
    PendingToDo.Graphs.Remove(Path);
    for (const auto& Pair : Graph->GetCompiledNodes()) { if (Pair.Value) NodesToRestore.Add(Pair.Value); }

    int32 RestoredCount = 0;
    int32 RearmedCount = 0;
    TArray<FGameplayTag> OffersBack;   // the quests in this questline that the save has waiting for a giver
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        const UQuestNodeBase* Node = Pair.Value;
        if (!Node) continue;
        NodesToRestore.Remove(Node);

        const FGuid NodeGuid = Node->GetQuestGuid();
        const FQuestToDoNodeState Saved = TakeSavedState(Node);
        FSimpleQuestObjectiveSaveState ObjectiveState;
        const bool bHasObjectiveState = PendingObjectiveStates.RemoveAndCopyValue(NodeGuid, ObjectiveState);

        // A node that was waiting on its prerequisites goes back to waiting. Found by QuestContentGuid, which utility nodes have as well: a
        // Prereq Gate waits like any quest, and has no tag.
        FQuestObjectiveRuntimeContext Deferred;
        if (NodeGuid.IsValid() && PendingDeferredActivations.RemoveAndCopyValue(NodeGuid, Deferred))
        {
            {
                FQuestToDoNodeState& Record = RecordOf(*Node);
                Record.Pending = Deferred;
                Record.LastIncomingEventID = Deferred.IncomingParams.OriginatingEventID;
                if (Node->IsA<UQuest>())
                {
                    Record.Arrivals = Saved.Arrivals;
                    if (Record.Arrivals.IsEmpty()) Record.Arrivals.Add(Deferred);   // an older save has only the last one
                }
            }
            Node->DeferActivation(MakeNodeCall(), Node->GetContextualTag());
            DoFirst(EQuestToDoKind::Wake, Node, Node->GetContextualTag());
            ++RearmedCount;
            UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - re-armed deferred activation for '%s'"),
                *Graph->GetName(),
                Node->GetContextualTag().IsValid() ? *Node->GetContextualTag().ToString() : *NodeGuid.ToString(EGuidFormats::Short));
            continue;
        }

        const FGameplayTag NodeTag = Node->GetContextualTag();
        if (!NodeTag.IsValid()) continue;

        // Goes on reporting about the node's prerequisites, from what subscribers were last told.
        const auto WatchAgain = [&](const FQuestToDoNodeState& State, const bool bSatisfied, const bool bEnabled)
        {
            if (State.bNotWatched) return;   // its start or its offer is still on the list, and does that
            RegisterEnablementWatch(NodeTag, NodeTag.GetTagName(), Node->PrerequisiteExpression,
                State.bTellsLater ? State.bToldSatisfied : bSatisfied, State.bTellsLater ? State.bToldEnabled : bEnabled);
            if (State.bTellsLater && State.bToldSatisfied != bSatisfied) DoFirst(EQuestToDoKind::TellPrerequisites, Node, NodeTag);
        };

        // A node waiting for its giver. Its facts came back with the save, but what the offer is waiting on isn't saved: the
        // prerequisite status a give is checked against, and the watch that reports it changing and publishes ENABLED and
        // DISABLED. Without them every restored offer reads as ready. Nothing is published here. A subscriber that registers
        // later catches up when it registers, and a Giver that is registered already is told at the end of this function.
        if (StateSubsystem && FQuestLifecycleQuery::IsPendingGiver(WorldState, NodeTag))
        {
            RecordOf(*Node).bWasGiverGated = true;
            OffersBack.Add(NodeTag);
            const FQuestPrereqStatus PrereqStatus = Node->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, StateSubsystem);
            StateSubsystem->UpdateQuestPrereqStatus(NodeTag, PrereqStatus);
            const bool bEnabled = FQuestLifecycleQuery::IsEnabled(WorldState, StateSubsystem, NodeTag);
            WatchAgain(Saved, PrereqStatus.bSatisfied, bEnabled);
            if (!Saved.Arrivals.IsEmpty()) RecordOf(*Node).Pending = Saved.Arrivals.Last();
            UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - '%s' is still waiting for its giver (enabled=%d)"),
                *Graph->GetName(), *NodeTag.ToString(), bEnabled ? 1 : 0);
        }

        // Rebuild the live objective on Steps the restored WorldState marks Live.
        const UQuestStep* Step = Cast<UQuestStep>(Node);
        if (!Step) continue;   // Only Steps own a live objective; container Live derives from inner Step state.

        const FGameplayTag LiveFact = FQuestTagComposer::ResolveStateFactTag(NodeTag, EQuestStateLeaf::Live);
        if (!LiveFact.IsValid() || !WorldState || !WorldState->HasFact(LiveFact)) continue;

        if (ReadRecord(*Step).Objective)
        {
            UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("RestoreQuestlineGraph: '%s' - Step '%s' already has a live objective; skipping"),
                *Graph->GetName(), *NodeTag.ToString());
            continue;
        }

        // Where a running Step's prerequisites stand isn't saved either, so work it out from the restored facts and go on
        // reporting from there. As with an offer above, nothing is published here.
        if (StateSubsystem && !Step->PrerequisiteExpression.IsAlways())
        {
            const FQuestPrereqStatus PrereqStatus = Step->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, StateSubsystem);
            StateSubsystem->UpdateQuestPrereqStatus(NodeTag, PrereqStatus);
            WatchAgain(Saved, PrereqStatus.bSatisfied, false);
            UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - '%s' is still running (prereqs satisfied=%d)"),
                *Graph->GetName(), *NodeTag.ToString(), PrereqStatus.bSatisfied ? 1 : 0);
        }

        FQuestObjectiveActivationParams IncomingParams;
        if (StateSubsystem)
        {
            IncomingParams = StateSubsystem->GetLatestEntry(NodeTag).ActivationParamsSnapshot;
        }

        // Its start is still on the list, and creates the objective, or the objective had finished and the Step's completion is on its way.
        if (Saved.bNoObjective)
        {
            RecordOf(*Step).Received.IncomingParams = IncomingParams;
            WireStepTriggerSubscriptions(Step);
            continue;
        }

        // The objective only gets its progress back once it has started, so until then a save takes it from here.
        if (bHasObjectiveState) PendingObjectiveStates.Add(NodeGuid, ObjectiveState);
        Step->RestoreObjective(MakeNodeCall(), IncomingParams, NodeTag);
        UQuestObjective* Objective = bHasObjectiveState && StateReplacedAt == LoadedAt ? ReadRecord(*Step).Objective.Get() : nullptr;
        if (Objective) Objective->RestoreObjectiveState(ObjectiveState);
        if (StateReplacedAt != LoadedAt) return;
        PendingObjectiveStates.Remove(NodeGuid);

        WireStepTriggerSubscriptions(Step);
        ++RestoredCount;

        UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - restored live objective for Step '%s'"),
            *Graph->GetName(), *NodeTag.ToString());
    }

    // An outcome that was waiting with an active quest goes back to waiting with it. If Resolve Quest was called after the load and before
    // this, the quest completes right here, so this comes last. A quest that is still starting comes to its outcome by itself.
    const auto UsesOutcome = [this](const FGameplayTag Tag)
    {
        return StoredOutcomes.Contains(Tag) && !PendingToDo.Items.ContainsByPredicate([Tag](const FQuestToDo& Item)
        {
            return Item.Tag == Tag && (Item.Kind == EQuestToDoKind::Start || Item.Kind == EQuestToDoKind::Offer || Item.Kind == EQuestToDoKind::StartQuestline);
        });
    };
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        const UQuestNodeBase* Node = Pair.Value;
        const FGameplayTag NodeTag = Node ? Node->GetContextualTag() : FGameplayTag();
        if (!UsesOutcome(NodeTag)) continue;

        const bool bRunning = Node->IsStepNode() ? FQuestLifecycleQuery::IsLive(WorldState, NodeTag) : UnfinishedRuns.Contains(NodeTag);
        if (bRunning || FQuestLifecycleQuery::IsPendingGiver(WorldState, NodeTag)) DoFirst(EQuestToDoKind::UseOutcome, Node, NodeTag);
    }
    const FGameplayTag QuestlineTag = Graph->GetIdentityTag();
    if (UnfinishedRuns.Contains(QuestlineTag) && UsesOutcome(QuestlineTag)) DoFirst(EQuestToDoKind::UseOutcome, nullptr, QuestlineTag);

    for (int32 i = First.Num() - 1; i >= 0; --i) PendingToDo.Items.Add(First[i]);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - reconstituted %d live objective(s), re-armed %d deferred activation(s)"),
        *Graph->GetName(), RestoredCount, RearmedCount);
    CarryOnIfRestored();

    // No event said that these offers came back, so a Giver that registered before the load is told here. Last, when the questline
    // is whole, so a game that gives a quest the moment it hears of one gives a quest that is ready. One of them may have been given
    // on the way here, which is why a Giver reads the facts instead of taking this list as its answer. Not told if a new game or
    // another load has replaced this one.
    if (StateSubsystem && StateReplacedAt == LoadedAt && !OffersBack.IsEmpty())
    {
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - telling Givers that %d quest(s) are waiting for one again"),
            *Graph->GetName(), OffersBack.Num());
        StateSubsystem->OnOffersRestored.Broadcast(OffersBack);
    }
}

void UQuestManagerSubsystem::RestorePendingGraphs()
{
    const int32 LoadedAt = StateReplacedAt;
    const TArray<FSoftObjectPath> Graphs = ConsumePendingRestoreGraphs();
    GraphsBeingRestored.Append(Graphs);
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestorePendingGraphs: restoring %d stashed graph(s)."), Graphs.Num());
    for (const FSoftObjectPath& Path : Graphs)
    {
        AsyncLoadAndActivate<UQuestlineGraph>(this, TSoftObjectPtr<UQuestlineGraph>(Path),
            [this, Path, LoadedAt](UQuestlineGraph* Graph)
            {
                if (StateReplacedAt != LoadedAt) return;   // a new game or another load has replaced this one

                // By the path the save has. An asset that was renamed since loads under another one.
                GraphsBeingRestored.Remove(Path);
                PendingToDo.Graphs.Remove(Path);
                if (Graph)
                {
                    RestoreQuestlineGraph(Graph);
                }
                else
                {
                    UE_LOG(LogSimpleQuestActivation, Warning, TEXT("RestorePendingGraphs: a stashed graph failed to load; skipped."));
                    CarryOnIfRestored();
                }
            });
    }
    if (StateReplacedAt == LoadedAt) CarryOnIfRestored();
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
    if (World == ArmedFromWorld.Get()) return;

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleWorldInitForRestore: target world '%s' initialized - flushing pending restore next tick."),
        *World->GetName());

    DisarmRestoreOnNextLevelLoad();   // one-shot

    // Defer one tick so the loaded world is fully current before objectives rebuild in it - a hot-loaded graph would
    // otherwise restore synchronously during world init, before the game instance's world pointer settles.
    FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(this,
        [this](float) { RestorePendingGraphs(); return false; }));
}

void UQuestManagerSubsystem::CaptureRunState(FSimpleQuestSaveSnapshot& Snapshot) const
{
    Snapshot.UnfinishedRuns = UnfinishedRuns;
    Snapshot.StoredOutcomes = StoredOutcomes;

    // One that waits with an active quest is saved with the rest. RestoreQuestlineGraph puts it back where it was.
    Snapshot.StoredOutcomes.Append(DeferredCompletions);

    CaptureToDo(Snapshot.ToDo);

    // A hold isn't saved, so nor is the fact that says there is one. What it was holding back is, and goes ahead when the save is loaded.
    for (const TPair<int32, FQuestHoldRecord>& Hold : ActiveHolds)
    {
        const FGameplayTag HeldTag = ResolveToCanonicalTag(Hold.Value.QuestTag);
        TArray<FGameplayTag> Tags = { HeldTag };
        if (const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(HeldTag.GetTagName()))
        {
            Tags.Append(Node->GetAssetScopedAliasTags());
            Tags.Add(Node->GetLinkedInnerIdentityTag());
        }
        for (const FGameplayTag& Tag : Tags) Snapshot.WorldFacts.Remove(FQuestTagComposer::ResolveStateFactTag(Tag, EQuestStateLeaf::Held));
    }
    UE_LOG(LogSimpleQuestState, Verbose, TEXT("CaptureRunState: %d quest(s) running, %d outcome(s) waiting to be used, %d thing(s) still to come"),
        Snapshot.UnfinishedRuns.Num(), Snapshot.StoredOutcomes.Num(), Snapshot.ToDo.Items.Num());
}

void UQuestManagerSubsystem::RestoreRunState(const FSimpleQuestSaveSnapshot& Snapshot)
{
    UnfinishedRuns = Snapshot.UnfinishedRuns;
    StoredOutcomes = Snapshot.StoredOutcomes;

    // The save counts from zero. Here the count goes on from where this session has got to.
    PendingToDo = Snapshot.ToDo;
    const int32 Before = StartsAndEndingsSoFar;
    StartsAndEndingsSoFar += PendingToDo.StartsAndEndingsSoFar;
    for (FQuestToDo& Item : PendingToDo.Items) Item.Since += Before;
    for (TPair<FGuid, FQuestToDoNodeState>& Node : PendingToDo.Nodes)
    {
        if (Node.Value.StartedAt > 0) Node.Value.StartedAt += Before;
        if (Node.Value.EndedAt > 0) Node.Value.EndedAt += Before;
        if (Node.Value.RunEndedAt > 0) Node.Value.RunEndedAt += Before;
    }
    for (const TPair<FGameplayTag, int32>& Questline : PendingToDo.QuestlineEndedAt) QuestlineEndedAt.Add(Questline.Key, Questline.Value + Before);
    PendingToDo.QuestlineEndedAt.Reset();

    UE_LOG(LogSimpleQuestState, Log, TEXT("RestoreRunState: %d quest(s) running, %d outcome(s) waiting to be used, %d thing(s) still to come"),
        UnfinishedRuns.Num(), StoredOutcomes.Num(), PendingToDo.Items.Num());
}

TMap<FGuid, FQuestObjectiveRuntimeContext> UQuestManagerSubsystem::CaptureDeferredActivations() const
{
    TMap<FGuid, FQuestObjectiveRuntimeContext> Out;
    TSet<const UQuestNodeBase*> Seen;
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        const UQuestNodeBase* Node = Pair.Value;
        if (!Node || Seen.Contains(Node)) continue;   // alias-duplicate keys; visit each node once
        Seen.Add(Node);
        if (IsWaitingForRestore(Node)) continue;

        // Armed-and-waiting on a prereq - the reliable signal for BOTH content and tag-less utility nodes (a Prereq Gate
        // waits under no tag at all, which the old tag check missed).
        if (!IsAwaitingPrerequisite(Node)) continue;

        const FGuid NodeGuid = Node->GetQuestGuid();
        if (!NodeGuid.IsValid()) continue;   // stable per-placement save key (now set on util nodes too)
        Out.FindOrAdd(NodeGuid) = ReadRecord(*Node).Pending;
    }
    Out.Append(PendingDeferredActivations);   // from a load that hasn't been restored yet
    return Out;
}

TMap<FGuid, FSimpleQuestObjectiveSaveState> UQuestManagerSubsystem::CaptureObjectiveStates() const
{
    TMap<FGuid, FSimpleQuestObjectiveSaveState> Out;
    TSet<const UQuestNodeBase*> Seen;
    int32 WithObjective = 0;
    int32 SkippedCompleted = 0;
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        const UQuestStep* Step = Cast<UQuestStep>(Pair.Value);
        if (!Step || Seen.Contains(Step)) continue;   // alias-duplicate keys; visit each Step once
        Seen.Add(Step);
        if (IsWaitingForRestore(Step)) continue;

        // A completed objective now outlives its completion so post-completion work can publish, but it has nothing
        // worth persisting - restore only re-instantiates objectives for steps that are Live. Capturing it would
        // grow the snapshot with entries that can never be applied.
        UQuestObjective* Objective = ReadRecord(*Step).Objective;
        if (!Objective) continue;
        ++WithObjective;
        if (Objective->HasCompleted()) { ++SkippedCompleted; continue; }

        const FSimpleQuestObjectiveSaveState State = Objective->CaptureObjectiveState();
        if (State.bHasState && Step->GetQuestGuid().IsValid())
        {
            Out.Add(Step->GetQuestGuid(), State);
        }
    }
    Out.Append(PendingObjectiveStates);   // from a load that hasn't been restored yet

    // Objective state is written blind - this map goes straight into a binary save with nothing that reads it back
    // at editor time. This is the only place its size is observable, and the number carries meaning: it should
    // track how many steps are LIVE, never how many have been COMPLETED. A count that climbs across a playthrough
    // means completed objectives are being persisted for a restore path that can never apply them.
    UE_LOG(LogSimpleQuestState, Verbose,
        TEXT("CaptureObjectiveStates: %d step(s) loaded, %d holding an objective, %d skipped as completed, %d contributed state"),
        Seen.Num(),
        WithObjective,
        SkippedCompleted,
        Out.Num());
    
    return Out;
}

FQuestEventPayload UQuestManagerSubsystem::AssembleEventContext(const UQuestNodeBase* Node, const FQuestObjectiveTriggerContext& InCompletionTrigger) const
{
    FQuestEventPayload Context;
    Context.NodeInfo = Node->GetNodeInfo();
    Context.CompletionTrigger = InCompletionTrigger;

    // Forward the FQuestContextBase fields from the Step's merged activation context - without this, the
    // outbound payload arrives with empty Instigator / CustomData / OriginTag / OriginChain even when
    // ActivateQuest / GiveQuest / etc. passed populated Params. UQuestStep::ActivateInternal puts the
    // merged context on this game's record of the Step before Super reports the start, so by the time this
    // helper runs on the publish path the data is ready to forward. Closes the read-from half of the
    // bidirectional adopter pipeline for attribution data.
    if (const UQuestStep* Step = Cast<UQuestStep>(Node))
    {
        // Two places on this game's record of the Step can hold it. Pending has it from the moment something activates the Step until
        // the Step starts. For an offered Step that is the whole wait for a give, and ACTIVATED, ENABLED, and DISABLED go out during it.
        // UQuestStep::ActivateInternal then moves it to Received before anything else is published, so every later
        // event finds it there.
        const FQuestToDoNodeState& Record = ReadRecord(*Step);
        const FQuestObjectiveRuntimeContext& Pending = Record.Pending;
        const bool bPendingHasData = Pending.IncomingParams.Instigator.IsValid()
            || Pending.IncomingParams.CustomData.IsValid()
            || Pending.IncomingParams.CustomTag.IsValid()
            || Pending.IncomingParams.OriginTag.IsValid()
            || !Pending.IncomingParams.OriginChain.IsEmpty();

        const FQuestObjectiveRuntimeContext& Source = bPendingHasData ? Pending : Record.Received;

        // Every field the two share, the custom tag among them. A field added to FQuestContextBase later is passed on without a line here.
        static_cast<FQuestContextBase&>(Context) = Source.IncomingParams;
    }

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

void UQuestManagerSubsystem::HandleOnNodeCompleted(const UQuestNodeBase* Node, FGameplayTag OutcomeTag, FName PathIdentity)
{
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleOnNodeCompleted: '%s' outcome='%s' path='%s'"),
        *Node->GetContextualTag().ToString(),
        *OutcomeTag.ToString(),
        *PathIdentity.ToString());

    const UQuestStep* Step = Cast<UQuestStep>(Node);
    // *** A STEP NEVER COMPLETES WHILE IT IS BLOCKED OR ITS PREREQUISITES ARE UNMET - under either gate mode, and whether or
    // not a Giver gave it. *** The two stop it differently. Block refuses: the objective asks AllowStepProgress before it
    // completes, is told no, and keeps running, so that completion never gets here. Unmet prerequisites hold: the completion is
    // accepted here and goes through the moment they're met. Gate Progression also refuses input while they're unmet, but an
    // objective can complete without asking for input, and prerequisites can stop holding after the last unit was counted, so
    // this check can't be left to it. A given Step is checked too: the give checked once.
    //
    // GetCompletionHoldReason checks Block as well. It can still land here, between the objective asking and this call, because
    // OnObjectiveDeactivated runs in between. That objective is already done, so its completion waits out the block.
    //
    // A held completion writes nothing yet: the Completed fact and the COMPLETED event both go out from ChainToNextNodes,
    // which runs when TryFireDeferredCompletion releases it - on a prerequisite leaf change, a released advancement hold,
    // or the block being cleared. Only a Step's objective brings a completion here. A Quest completes through its exits.
    if (const TCHAR* HoldReason = Step ? GetCompletionHoldReason(Step->GetContextualTag()) : nullptr)
    {
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleOnNodeCompleted: '%s' - %s, holding the completion (%s)"),
            *Node->GetContextualTag().ToString(), HoldReason, *UEnum::GetValueAsString(Step->GetPrerequisiteGateMode()));
        FQuestDeferredCompletion Completion;
        Completion.OutcomeTag = OutcomeTag;
        Completion.PathIdentity = PathIdentity;
        DeferChainToNextNodes(Step->GetContextualTag(), Completion);
        return;
    }

    ChainToNextNodes(Node, OutcomeTag, PathIdentity, MintCascadeEventID(Node));
}

FOriginatingEventID UQuestManagerSubsystem::MintCascadeEventID(const UQuestNodeBase* Node) const
{
    // Multi-tag-stable AuthoredNodeGuid (same authored Step in two compile contexts shares it) + per-tick-stable timestamp
    // distinguishes cascades from genuinely different gameplay events. Threaded through ChainToNextNodes onto every
    // destination's Pending, on this game's record of it, and into every FireWrapperBoundaryCompletion call.
    FOriginatingEventID EventID;
    EventID.AuthoredNodeGuid = Node->GetAuthoredNodeGuid();
    EventID.ResolutionTimestamp = QuestNow();
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("MintCascadeEventID: '%s' - guid=%s ts=%.3f"),
        *Node->GetContextualTag().ToString(),
        *EventID.AuthoredNodeGuid.ToString(EGuidFormats::Short),
        EventID.ResolutionTimestamp);
    return EventID;
}

void UQuestManagerSubsystem::HandleOnNodeProgress(const UQuestStep* Step, FQuestObjectiveTriggerContext ProgressData)
{
    if (!Step || !QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeProgress: '%s' - %d/%d"),
        *Step->GetContextualTag().ToString(),
        ProgressData.CurrentCount,
        ProgressData.RequiredCount);

    FQuestEventPayload Context = AssembleEventContext(Step, ProgressData);
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestProgressEvent(Step->GetContextualTag(), Context));

    // Trigger-side per-fire Response. Echoes the originating trigger fire's TriggerContext so UQuestTriggerComponent's
    // own-fire filter (TriggeredActor == GetOwner()) resolves. Empty ProgressData (objective called ReportProgress
    // outside a fire context) still publishes - adopters who care filter; those who don't pay only the publishing cost.
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerResponseEvent(Step->GetContextualTag(), EQuestTriggerResolution::Progress, ProgressData));
}

void UQuestManagerSubsystem::HandleOnNodeRefused(const UQuestStep* Step, FGameplayTag RefusalReason, FQuestObjectiveTriggerContext TriggerContext)
{
    if (!Step || !QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeRefused: '%s' reason='%s' triggered='%s'"),
        *Step->GetContextualTag().ToString(),
        *RefusalReason.ToString(),
        TriggerContext.TriggeredActor ? *TriggerContext.TriggeredActor->GetName() : TEXT("(none)"));

    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerResponseEvent(
        Step->GetContextualTag(), EQuestTriggerResolution::Refused, FGameplayTag(), RefusalReason, TriggerContext));
}

void UQuestManagerSubsystem::HandleOnNodeTriggerDeactivation(const UQuestStep* Step, FGameplayTag OutcomeTag, FQuestObjectiveTriggerContext FinalContext)
{
    if (!Step || !QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeTriggerDeactivation: '%s' outcome='%s'"),
        *Step->GetContextualTag().ToString(),
        *OutcomeTag.ToString());

    // Manual is the only reason that can reach this handler - Completed and Interrupted publish at their own
    // auto-publish sites in DoComplete / DoDeactivate. Hardcoded here rather than threaded
    // through the chain so the BP-callable's surface stays honest ("the manual way to do this").
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerDeactivatedEvent(
        Step->GetContextualTag(), EQuestTriggerEndReason::Manual, OutcomeTag, FinalContext));
}

void UQuestManagerSubsystem::HandleOnNodeTriggerSatisfied(const UQuestStep* Step, FQuestObjectiveTriggerContext Context)
{
    if (!Step || !QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeTriggerSatisfied: '%s' satisfiedActor='%s'"),
        *Step->GetContextualTag().ToString(),
        Context.TriggeredActor ? *Context.TriggeredActor->GetName() : TEXT("null"));

    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerSatisfiedEvent(Step->GetContextualTag(), Context.TriggeredActor.Get(), Context));
}

void UQuestManagerSubsystem::WireStepTriggerSubscriptions(const UQuestStep* Step)
{
    if (!Step || !QuestSignalSubsystem) return;

    const FGameplayTag StepTag = Step->GetContextualTag();
    if (!StepTag.IsValid() || LiveStepTriggerHandles.Contains(StepTag)) return;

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

void UQuestManagerSubsystem::RecordArrival(const UQuestNodeBase& Node, const FQuestObjectiveRuntimeContext& Arrival, const double EntryTime)
{
    if (!QuestStateSubsystem || !Node.GetContextualTag().IsValid()) return;

    // PathIdentity is what a Quest's entries are filtered by. A Step has no per-source routing, so its is NAME_None.
    const FQuestObjectiveActivationParams& Params = Arrival.IncomingParams;
    const FName PathIdentity = Node.IsContainerNode() && Params.OriginTag.IsValid() ? Params.OriginTag.GetTagName() : NAME_None;
    QuestStateSubsystem->RecordEntry(Node.GetContextualTag(), Params.OriginTag, Arrival.IncomingOutcomeTag, EntryTime, Arrival.Provenance, Params,
        PathIdentity, Params.OriginatingEventID);
}

void UQuestManagerSubsystem::HandleOnNodeStarted(const UQuestNodeBase* Node, FGameplayTag InContextualTag)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestManagerSubsystem_HandleOnNodeStarted);

    const FGameplayTag NodeTag = Node->GetContextualTag();
    const bool bIsContainer = Node->IsContainerNode();
    const UQuestStep* Step = Cast<UQuestStep>(Node);
    const UQuest* QuestNode = Cast<UQuest>(Node);
    if (!NodeTag.IsValid() || (!Step && !QuestNode)) return;

    // *** A START IS COUNTED. *** A quest that completes is ended by nothing from outside, so no ending is noted for it, and something
    // made for that run can still be on its way when the quest starts again. The count is how that is told from the new run: see
    // EndedSince. A Quest that is reached while it runs has not started again. That is one more way into the run it is in.
    const bool bJoinsItsRun = bIsContainer && (UnfinishedRuns.Contains(NodeTag) || FQuestLifecycleQuery::IsLive(WorldState, NodeTag));
    FQuestToDo Item(EQuestToDoKind::Start, Node, bJoinsItsRun ? StartsAndEndingsSoFar : NoteStarted(*Node));
    Item.Tag = NodeTag;
    Item.Time = QuestNow();

    // Before anything is published, so a Quest counts as running from its own ACTIVATED on.
    if (bIsContainer) UnfinishedRuns.Add(NodeTag);

    // What is starting it. A Step has the one activation it was just given. A Quest has everything that arrived while it waited on its
    // prerequisites, and each arrival fires its own entry routes, so fan-in from several outcomes routes correctly.
    if (Step)
    {
        const FQuestToDoNodeState& Record = ReadRecord(*Step);
        Item.Arrivals.Add(Record.Received);
        Item.TimesInterrupted = Record.TimesInterrupted;
    }
    else
    {
        FQuestToDoNodeState& Record = RecordOf(*Node);
        Swap(Item.Arrivals, Record.Arrivals);
        Record.Pending = FQuestObjectiveRuntimeContext{};
        if (Item.Arrivals.IsEmpty()) Item.Arrivals.AddDefaulted();   // a direct Activate call queues nothing, and Any-Outcome entries still fire
    }

    // *** THE HISTORY COMES FIRST. *** A subscriber that asks for the latest start from inside one of its events gets this one, and a
    // start that is called off is on record.
    //
    // Every arrival gets a row, whether or not an outcome brought it. A prerequisite gate satisfying, an external Activate call, and a
    // Start Questline node all arrive with none, and Provenance tells them apart.
    for (const FQuestObjectiveRuntimeContext& Arrival : Item.Arrivals) RecordArrival(*Node, Arrival, Item.Time);

    // With an outcome stored by Resolve Quest, this run was never offered, so ACTIVATED still has to go out, even if a Giver gave the
    // quest in an earlier one.
    if (StoredOutcomes.Contains(NodeTag)) RecordOf(*Node).bWasGiverGated = false;
    Item.bWasOffered = ReadRecord(*Node).bWasGiverGated;

    Item.Payload = AssembleEventContext(Node, FQuestObjectiveTriggerContext());
    TWeakObjectPtr<AActor> GiverActor;
    if (RecentGiverActors.RemoveAndCopyValue(NodeTag, GiverActor)) Item.Giver = GiverActor.Get();

    // ACTIVATED and STARTED both name a change, so a Quest that is entered again while it is Live, by a wire that loops back or a second
    // one that leads in, publishes neither. Nor does one that is entered again while the start of the run it is in is still being worked
    // through: a Quest is Live only once something inside it is, and a subscriber to its ACTIVATED or STARTED can activate it before
    // then. One that was ended from inside its own start and is starting over is a new run, and publishes both. ENTRY RECORDED still
    // goes out for a Quest that is entered again. A Step that is already Live never gets here.
    FQuestToDo* Starting = !bJoinsItsRun ? nullptr : ToDo.FindByPredicate([this, Node](const FQuestToDo& Each)
    {
        return Each.Kind == EQuestToDoKind::Start && Each.Node == Node && Each.Since >= StateReplacedAt;
    });
    Item.bIsReentry = bIsContainer && (FQuestLifecycleQuery::IsLive(WorldState, NodeTag) || Starting);
    if (Item.bIsReentry)
    {
        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("HandleOnNodeStarted: '%s' re-entering while Live or still starting - it publishes no ACTIVATED and no STARTED"),
            *NodeTag.ToString());
    }

    // *** ACTIVATION FLOWS IN: A QUEST'S STARTED GOES OUT BEFORE ANYTHING INSIDE IT STARTS. *** A start that has not made its entries yet
    // takes this arrival in with its own, so what the arrival leads to starts where the rest does, after STARTED. Stage 5 of DoStart
    // is the one that makes a Quest's entries. Past it, the arrival starts what it leads to now.
    if (Starting && Starting->Stage <= 5)
    {
        Starting->Arrivals.Append(Item.Arrivals);
        return;
    }

    WorkThrough({ Item });
}

void UQuestManagerSubsystem::HandleOnNodeActivationRefused(const UQuestNodeBase* Node, FGameplayTag InContextualTag)
{
    // Recorded, not published. A deferral is normal gating rather than a failure, so raising FQuestActivationFailedEvent
    // for it would tell observers something went wrong when nothing did. The record answers "did an activation just reach
    // this node and stop here", which is the question with no other source.
    if (QuestStateSubsystem && InContextualTag.IsValid())
    {
        QuestStateSubsystem->RecordActivationRefusal(InContextualTag, EQuestActivationBlocker::PrereqUnmet, QuestNow());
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

void UQuestManagerSubsystem::HandleOnNodeForwardActivated(const UQuestNodeBase* Node)
{
    if (!Node) return;

    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("HandleOnNodeForwardActivated: '%s' - %d boundary completion(s), %d resolved graph(s), %d next node(s), %d to deactivate"),
        *Node->GetContextualTag().ToString(),
        Node->GetBoundaryCompletionsOnForward().Num(),
        Node->GetResolvedGraphsOnForward().Num(),
        Node->GetNextNodesOnForward().Num(),
        Node->GetNextNodesToDeactivateOnForward().Num());
    
    // What the utility node was activated with, whether a wire brought it or an Activation Group did. All of it is passed on, so the
    // origin and the OriginatingEventID reach whatever comes next, and a Quest that completes here can tell one gameplay event from two.
    // A copy, because what follows can activate this node again.
    const FQuestObjectiveRuntimeContext Context = ReadRecord(*Node).Pending;

    // From when it was activated, not from now: what it did in between can have ended the run, as a subscriber to REWARD GRANTED can.
    // ChainToNextNodes says what still happens then.
    const int32 ActingSince = ReadRecord(*Node).ActingSince;
    const int32 Since = ActingSince != INDEX_NONE ? ActingSince : StartsAndEndingsSoFar;

    // Exits come first, as they do for a completion, so a Quest that completes here has its facts written before the prerequisites of
    // whatever starts next are checked.
    TArray<FQuestToDo> Followers;
    MakeExits(Node, Since, Node->GetResolvedGraphsOnForward(), Node->GetBoundaryCompletionsOnForward(), Context.IncomingParams.OriginatingEventID,
        Context.IncomingParams, Followers);

    // *** DEACTIVATIONS BEFORE ACTIVATIONS, *** as for a completion. A utility node that closes one route and opens another, like an
    // Activation Group Exit, means the opening to be what is left standing, and a deactivation can reach nodes that are about to start.
    MakeDeactivations(Node->GetNextNodesToDeactivateOnForward().Array(), Node, Node->GetContextualTag(), EDeactivationSource::Internal, Since, Followers);

    for (const FName& Tag : Node->GetNextNodesOnForward())
    {
        FQuestToDo& Next = Followers.Add_GetRef(MakeFollowWire(Tag, Node, Since, EQuestActivationProvenance::ChainCascade));
        Next.bStamps = true;
        Next.Context.IncomingParams = Context.IncomingParams;
    }
    WorkThrough(Followers);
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
    if (!QuestTag.IsValid())
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HoldQuestAdvancement: refused - invalid QuestTag (reason '%s')"), *Reason.ToString());
        return Handle;
    }

    Handle.Id = NextHoldId++;
    FQuestHoldRecord& Record = ActiveHolds.Add(Handle.Id);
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

    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Held);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HoldQuestAdvancement: '%s' (id=%d, reason='%s', deactivation=%s) - %d hold(s) active"),
        *QuestTag.ToString(), Handle.Id, *Reason.ToString(), bHoldDeactivation ? TEXT("held") : TEXT("allowed"), ActiveHolds.Num());

    return Handle;
}

void UQuestManagerSubsystem::ReleaseQuestAdvancement(const FQuestAdvancementHold& Hold)
{
    if (!Hold.IsValid()) return;

    FQuestHoldRecord Removed;
    if (!ActiveHolds.RemoveAndCopyValue(Hold.Id, Removed))
    {
        // Releasing twice is not an error. A holder that cannot tell whether it already released should be able to
        // just call this, rather than tracking state the manager already tracks.
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ReleaseQuestAdvancement: id=%d is not active - already released"), Hold.Id);
        return;
    }

    RefreshHeldFact(Removed.QuestTag);

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("ReleaseQuestAdvancement: '%s' (id=%d, reason='%s') - %d hold(s) remain, %d parked, %d held completion(s)"),
        *Removed.QuestTag.ToString(), Hold.Id, *Removed.Reason.ToString(), ActiveHolds.Num(), ParkedActivations.Num(), DeferredCompletions.Num());

    ReplayParkedActivations();
    RetryDeferredActivations();

    // A completion held only because a prerequisite's source was held has no leaf event coming - every leaf already reads
    // satisfied - so this release is the one thing that can tell it to look again. Re-evaluates rather than releasing
    // blindly, for the reason RetryDeferredActivations gives: the prerequisites may have changed during the hold.
    TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::CheckForAbandonedHolds()
{
    // *** STOPS ITSELF RATHER THAN BEING STOPPED. *** Holds leave ActiveHolds in three places - a single release, the
    // bulk release of a teardown (ReleaseAllQuestAdvancementHolds), and ClearHoldsForEndedQuest - and a stop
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
    return Dropped;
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

    // A hold on X pauses anything coming OUT OF X, or out of anything inside X. Game code pacing a completion knows
    // what just finished, not what follows it, so requiring it to name the destination would mean encoding the graph's
    // topology at every call site - and re-encoding it every time someone rewires the graph.
    const UQuestNodeBase* SourceInstance = LoadedNodeInstances.FindRef(IncomingSourceTag);
    for (const TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds)
    {
        if (bIsDeactivation && !Pair.Value.bHoldDeactivation) continue;
        // SOURCE ONLY. A hold names the node whose downstream flow is paused - it does not pause the node itself.
        // Matching the destination as well is what made holding a chapter freeze the step the player was standing in
        // front of: correct by the rule, wrong by every intuition, and the wrong feature entirely. Refusing a player
        // is what Block is for.
        if (IncomingSourceTag.IsNone() || !NodeMatchesHoldTag(SourceInstance, IncomingSourceTag, Pair.Value.QuestTag)) continue;
        if (IncomingSourceTag != ForcedThroughHolds) return true;

        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("ShouldHoldActivation: '%s' goes ahead through the hold on '%s' - '%s' was completed with Force Forward Activation"),
            *NodeTagName.ToString(), *Pair.Value.QuestTag.ToString(), *IncomingSourceTag.ToString());
        return false;
    }
    return false;
}

void UQuestManagerSubsystem::RefreshHeldFact(FGameplayTag QuestTag)
{
    if (!QuestTag.IsValid()) return;

    // Another hold may still name this exact tag. The fact is per-tag, not per-hold, so it survives until the last one.
    for (const TPair<int32, FQuestHoldRecord>& Pair : ActiveHolds)
    {
        if (Pair.Value.QuestTag == QuestTag) return;
    }
    RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Held);
}

void UQuestManagerSubsystem::ReplayParkedActivations()
{
    // Taken off the queue first. One that is still held by another hold parks itself again when it gets to ActivateNodeByTag, so the ones
    // that stay keep their order.
    const TArray<FQuestToDo> Pending = MoveTemp(ParkedActivations);
    ParkedActivations.Reset();
    WorkThrough(Pending);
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
    int32 Retried = 0;
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        const UQuestNodeBase* Node = Pair.Value;
        // IsAwaitingPrerequisite, not the contextual tag: a Prerequisite Gate defers with an invalid one and was never asked.
        if (Node && IsAwaitingPrerequisite(Node))
        {
            Node->TryActivateDeferred(MakeNodeCall());
            ++Retried;
        }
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
}

bool UQuestManagerSubsystem::FinishesAtOnce(const UQuestNodeBase& Node) const
{
    return !Node.IsStepNode() && !Node.IsContainerNode() && Node.PrerequisiteExpression.Evaluate(WorldState, QuestStateSubsystem);
}

void UQuestManagerSubsystem::ActivateNodeByTag(FName NodeTagName, EQuestActivationProvenance Provenance, FGameplayTag IncomingOutcomeTag, FName IncomingSourceTag, bool bBypassGiverGate, bool bBypassPrerequisites)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestManagerSubsystem_ActivateNodeByTag);

    TObjectPtr<const UQuestNodeBase>* InstancePtr = LoadedNodeInstances.Find(NodeTagName);
    if (!InstancePtr || !*InstancePtr)
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("UQuestManagerSubsystem::ActivateNodeByTag : no instance found for tag name '%s'"), *NodeTagName.ToString());
        PublishUnknownQuestFailure(QuestSignalSubsystem, LoadedNodeInstances, NodeTagName, FQuestEventPayload());
        return;
    }

    const UQuestNodeBase* Instance = *InstancePtr;

    // While a run is being ended, an objective's cleanup or a subscriber to DEACTIVATED can try to start something in it. Whatever
    // started now would go on running in a Quest or a questline that is over. A reward or a fact doesn't go on, and it may be due: that
    // same cleanup can complete another Step. Only a new game or a load refuses those too.
    if (EndingNodes.Contains(Instance) && (bReplacingState || !FinishesAtOnce(*Instance)))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("ActivateNodeByTag: '%s' not started - the run it belongs to is being ended"), *NodeTagName.ToString());
        return;
    }

    // Advancement hold, checked before the node's state changes, so a replayed activation is just like one that was never held.
    if (ShouldHoldActivation(Instance, NodeTagName, Provenance, IncomingSourceTag))
    {
        // Ending a run drops everything a hold was keeping back in it. What only gets here once the run is over, or while it is being
        // ended, is dropped as well, so releasing the hold afterwards does nothing either way.
        const int32 ActingSince = ReadRecord(*Instance).ActingSince;
        const int32 Since = ActingSince != INDEX_NONE ? ActingSince : StartsAndEndingsSoFar;
        if (EndingNodes.Contains(Instance) || RunEndedSince(Since, Instance))
        {
            UE_LOG(LogSimpleQuestActivation, Log,
                TEXT("ActivateNodeByTag: '%s' dropped - it is held, and the run it belongs to is over"), *NodeTagName.ToString());
            return;
        }

        // It keeps its own copy of what it came with, because another activation can reach the node before this one is replayed.
        FQuestToDo& Parked = ParkedActivations.Add_GetRef(MakeFollowWire(NodeTagName, nullptr, Since, Provenance));
        Parked.bStamps = true;
        Parked.Context = ReadRecord(*Instance).Pending;
        Parked.Context.Provenance = Provenance;
        Parked.Context.IncomingOutcomeTag = IncomingOutcomeTag;
        Parked.SourceTagName = IncomingSourceTag;
        Parked.bBypassGiverGate = bBypassGiverGate;
        Parked.bBypassPrerequisites = bBypassPrerequisites;

        UE_LOG(LogSimpleQuestActivation, Log, TEXT("ActivateNodeByTag: '%s' HELD - parked, queue depth %d"),
            *NodeTagName.ToString(), ParkedActivations.Num());
        return;
    }

    const FGameplayTag NodeTag = UGameplayTagsManager::Get().RequestGameplayTag(NodeTagName, false);

    // A Step that is already active turns the activation away, and nothing about it changes. It owns its state directly, so starting it
    // again would start its objective twice.
    const EQuestActivationGuardDecision Decision = DecideActivation(*Instance, NodeTag, IncomingOutcomeTag, bBypassGiverGate);
    if (Decision == EQuestActivationGuardDecision::RefuseStepAlreadyLive)
    {
        RefuseActivation(*Instance, NodeTag, NodeTagName, EQuestActivationBlocker::AlreadyLive);
        return;
    }
    if (Decision == EQuestActivationGuardDecision::RefuseStepAlreadyPendingGiver)
    {
        RefuseActivation(*Instance, NodeTag, NodeTagName, EQuestActivationBlocker::AlreadyPendingGiver);
        return;
    }

    const FQuestToDoNodeState& Reached = ReadRecord(*Instance);
    FQuestToDo Item(EQuestToDoKind::Activate, Instance, Reached.ActingSince != INDEX_NONE ? Reached.ActingSince : StartsAndEndingsSoFar);
    Item.NodeTagName = NodeTagName;
    Item.Tag = NodeTag;
    Item.Context = Reached.Pending;
    Item.Context.Provenance = Provenance;
    Item.Completion.OutcomeTag = IncomingOutcomeTag;
    Item.SourceTagName = IncomingSourceTag;
    Item.bBypassGiverGate = bBypassGiverGate;
    Item.bBypassPrerequisites = bBypassPrerequisites;
    WorkThrough({ Item });
}

EQuestActivationGuardDecision UQuestManagerSubsystem::DecideActivation(const UQuestNodeBase& Node, const FGameplayTag NodeTag, const FGameplayTag IncomingOutcomeTag, const bool bBypassGiverGate) const
{
    // Multi-tag aware giver-presence check. A giver actor authored against a step's standalone-perspective tag (the
    // natural authoring form) registers under that tag in RegisteredGiverQuestTags. The same step can be reached
    // via three different tag forms at activation time:
    //   1. NodeTag - the FName key the caller used to look up the instance. May be the instance's ContextualTag
    //      OR an alias key (since LoadedNodeInstances is populated under both the canonical key and each alias).
    //   2. Node.GetContextualTag() - the canonical form of the instance itself, which may differ from
    //      NodeTag when the lookup resolved via an alias key.
    //   3. Node.GetAssetScopedAliasTags() - every other perspective the instance carries.
    // The giver could have been authored against any of these, depending on which asset's content the designer
    // was working in. All three need to be checked or inlined-step givers silently miss the gate. Pre-AuthoredGuid-
    // deduplicate this loop got away with checking just (1) + (3) because (1) matched the instance's ContextualTag in
    // practice; post-deduplication the canonical instance may sit under an alias-key lookup and (1) ≠ ContextualTag.
    bool bHasRegisteredGiver = NodeTag.IsValid() && RegisteredGiverQuestTags.Contains(NodeTag);
    if (!bHasRegisteredGiver)
    {
        const FGameplayTag ContextualTag = Node.GetContextualTag();
        if (ContextualTag.IsValid() && RegisteredGiverQuestTags.Contains(ContextualTag))
        {
            bHasRegisteredGiver = true;
        }
    }
    if (!bHasRegisteredGiver)
    {
        for (const FGameplayTag& AliasTag : Node.GetAssetScopedAliasTags())
        {
            if (AliasTag.IsValid() && RegisteredGiverQuestTags.Contains(AliasTag))
            {
                bHasRegisteredGiver = true;
                break;
            }
        }
    }
    // An outcome that Resolve Quest stored completes the quest as soon as it is activated, so there is nothing to offer. If the quest is
    // Blocked or its prerequisites are unmet, it is offered as usual, and the outcome waits with the offer.
    const bool bUsesStoredOutcome = StoredOutcomes.Contains(Node.GetContextualTag())
        && !FQuestLifecycleQuery::IsBlocked(WorldState, Node.GetContextualTag())
        && !GetPrerequisiteHoldReason(Node);
    return FQuestActivationGuard::Evaluate(WorldState, &Node, NodeTag, IncomingOutcomeTag, bBypassGiverGate || bUsesStoredOutcome, bHasRegisteredGiver);
}

void UQuestManagerSubsystem::RefuseActivation(const UQuestNodeBase& Node, const FGameplayTag NodeTag, const FName NodeTagName, const EQuestActivationBlocker Reason)
{
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("RefuseActivation: '%s' not activated (%s)"),
        *NodeTagName.ToString(), *UEnum::GetValueAsString(Reason));
    if (QuestStateSubsystem) QuestStateSubsystem->RecordActivationRefusal(NodeTag, Reason, QuestNow());
    if (QuestSignalSubsystem)
    {
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, &Node,
            FQuestActivationFailedEvent(NodeTag, NodeTagName, Reason, AssembleEventContext(&Node, FQuestObjectiveTriggerContext())));
    }
}

void UQuestManagerSubsystem::ResetForReplay(const UQuestNodeBase& Node, const FGameplayTag NodeTag, const bool bBypassPrerequisites)
{
    // Starting a quest over with Resettable Replay on clears what its last run left, so whatever waits on it waits for the new run. Only the
    // facts go. Its history stays, and says which facts there are. A quest that is Live is left alone, because its facts are from the run it
    // is in. A Quest clears what is inside it too.
    if (!Node.IsResettableReplay() || !WorldState) return;

    const bool bWasOver = FQuestLifecycleQuery::IsTerminal(WorldState, NodeTag);
    if (!FQuestLifecycleQuery::IsLive(WorldState, NodeTag) && (bWasOver || bBypassPrerequisites))
    {
        ResetQuestRunState(NodeTag);
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("[Resettable] reset path mirrors for '%s' (over=%d bypass=%d)"),
            *NodeTag.ToString(),
            bWasOver,
            bBypassPrerequisites);

        if (Node.IsContainerNode()) ResetInsideForReplay(NodeTag);
    }
}

void UQuestManagerSubsystem::ResetInsideForReplay(const FGameplayTag QuestTag)
{
    // *** A REPLAY RESETS EVERYTHING INSIDE UP FRONT, *** rather than leaving each quest to be reset when it is activated again. Until then
    // it would go on answering for the last run, and a prerequisite can ask at any time. Something activated from outside the questline
    // may not come up until much later, or at all.
    int32 QuestsReset = 0;
    for (const TPair<FName, TObjectPtr<const UQuestNodeBase>>& Loaded : LoadedNodeInstances)
    {
        const UQuestNodeBase* Inner = Loaded.Value;
        if (!Inner || !Inner->IsResettableReplay()) continue;

        // MatchesTag is "this tag is the argument or a descendant of it"; exclude the argument itself.
        const FGameplayTag InnerTag = Inner->GetContextualTag();
        if (!InnerTag.IsValid() || InnerTag == QuestTag || !InnerTag.MatchesTag(QuestTag)) continue;

        ResetQuestRunState(InnerTag);
        ++QuestsReset;
    }
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("[Resettable] '%s' starts over - reset %d quest(s) inside it"), *QuestTag.ToString(), QuestsReset);
}

void UQuestManagerSubsystem::ActOnActivation(const FQuestToDo& Item)
{
    const UQuestNodeBase* Node = Item.Node;
    const FName NodeTagName = Item.NodeTagName;
    const FGameplayTag IncomingOutcomeTag = Item.Completion.OutcomeTag;

    switch (DecideActivation(*Node, Item.Tag, IncomingOutcomeTag, Item.bBypassGiverGate))
    {
    // A subscriber to one of the facts that was just cleared can have started the Step.
    case EQuestActivationGuardDecision::RefuseStepAlreadyLive:
        RefuseActivation(*Node, Item.Tag, NodeTagName, EQuestActivationBlocker::AlreadyLive);
        return;
    case EQuestActivationGuardDecision::RefuseStepAlreadyPendingGiver:
        RefuseActivation(*Node, Item.Tag, NodeTagName, EQuestActivationBlocker::AlreadyPendingGiver);
        return;

    case EQuestActivationGuardDecision::RefuseBlocked:
        // Block gate - orthogonal to lifecycle. Block refuses and never defers: clearing it replays nothing, and the next
        // activation to arrive is a fresh request. A Blocked node with a giver is still offered (GiverGateFire below), and the
        // give is what gets refused, with FQuestGiveBlockedEvent in HandleGiveQuestEvent. Block tears nothing down - a node
        // already running stays up, with its Trigger fires refused; stopping it is SetQuestDeactivated's job.
        RefuseActivation(*Node, Item.Tag, NodeTagName, EQuestActivationBlocker::Blocked);
        return;

    case EQuestActivationGuardDecision::GiverGateFire:
    {
        // The quest is offered: PendingGiver, then ACTIVATED, then ENABLED once a give would succeed. A Blocked quest is offered like any
        // other, so the player can reach its giver, and HandleGiveQuestEvent refuses the give.
        //
        // Everything about the offer uses the canonical tag, because that is what the state queries look under, and NodeTag can be any
        // of the node's tags.
        FQuestToDo Offer(EQuestToDoKind::Offer, Node, Item.Since);
        Offer.Tag = ResolveToCanonicalTag(Item.Tag);
        Offer.Context = ReadRecord(*Node).Pending;
        Offer.Payload = AssembleEventContext(Node, FQuestObjectiveTriggerContext());
        DoNext({ Offer });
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
            FQuestLifecycleQuery::IsLive(WorldState, Item.Tag) ? TEXT("live") : TEXT("pending giver"));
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

    }

    // Cascade origin fallback: ChainToNextNodes pre-stamps OriginTag and OriginChain for every cascade destination, so
    // this block is effectively a no-op on the normal cascade path. Retained as a safety net for any direct caller that
    // passes a source without pre-stamping. Guard on empty OriginChain so the chain propagation built by
    // ChainToNextNodes isn't stomped with a double-append.
    if (Item.SourceTagName != NAME_None)
    {
        FQuestObjectiveActivationParams& Incoming = RecordOf(*Node).Pending.IncomingParams;
        if (Incoming.OriginChain.Num() == 0)
        {
            const FGameplayTag SourceTag = UGameplayTagsManager::Get().RequestGameplayTag(Item.SourceTagName, false);
            if (SourceTag.IsValid())
            {
                Incoming.OriginTag = SourceTag;
                Incoming.OriginChain.Add(SourceTag);
            }
        }
    }

    // Stash the incoming outcome on this game's record of the node so HandleOnNodeStarted's UQuest branch can route inner entries
    // post-prereq-gate. UQuest's inner-entry activation used to run inline below this Activate call (pre-fix),
    // bypassing UQuestNodeBase::Activate's deferred-prereq path. Routing it through HandleOnNodeStarted ensures
    // inner entries activate only after ActivateInternal actually fires - synchronously when prereqs are satisfied
    // immediately, or later via TryActivateDeferred when a leaf fact arrives.
    FQuestToDoNodeState& Reached = RecordOf(*Node);
    Reached.Pending.IncomingOutcomeTag = IncomingOutcomeTag;

    // For UQuest containers, snapshot this cascade's params into the queue on this game's record of the Quest. HandleOnNodeStarted
    // takes the queue and fires entry routes for each cascade - necessary so fan-in convergence patterns (multiple upstream
    // outcomes converging at a single deferred Quest) all route correctly when the prereq satisfies. Without this
    // snapshot, only the most-recently-stamped IncomingOutcomeTag would survive, dropping earlier cascades.
    if (Node->IsA<UQuest>()) Reached.Arrivals.Add(Reached.Pending);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("ActOnActivation: '%s' activating (source '%s', outcome '%s')"),
        *NodeTagName.ToString(),
        *Item.SourceTagName.ToString(),
        *IncomingOutcomeTag.ToString());

    Node->Activate(MakeNodeCall(), Item.Tag, Item.bBypassPrerequisites);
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

void UQuestManagerSubsystem::ChainToNextNodes(const UQuestNodeBase* Node, FGameplayTag OutcomeTag, FName PathIdentity, const FOriginatingEventID& OriginatingEventID, const FQuestObjectiveActivationParams& InheritedForward, const EQuestResolutionSource Source)
{
    if (!Node) return;

    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestManagerSubsystem_ChainToNextNodes);

    // Cycle guard: refuses recursive re-entry on the same node tag within a single synchronous chain.
    // Required because FireBoundaryCompletion now routes wrapper resolutions back through ChainToNextNodes
    // so wrapper outcome wires actually fire (closing the gap that broke outer-Quest-loops-on-itself topologies).
    // Without this guard, a degenerate authoring path - e.g., ActivationGroup wired entry→exit with no gating
    // step between, then the exit loops the parent wrapper - would stack-overflow because every iteration
    // synchronously re-enters the wrapper. Legitimate nested-wrapper recursion always climbs to outer tags
    // (Step → wrapper → grandparent), never revisits an in-flight tag, so this guard has no false positives.
    const FGameplayTag NodeTag = Node->GetContextualTag();
    const FName NodeTagName = NodeTag.GetTagName();
    if (HasToDo(Node, EQuestToDoKind::Complete))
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

    // *** WHAT A COMPLETION LEADS TO STILL HAPPENS IF ITS RUN ENDS. *** Everything below runs game code on the spot, and that can end the
    // Quest or the questline this node is in. The rewards, facts, and other questlines this outcome leads to are still due, but nothing
    // starts, stops, or completes in a run that is over. A new game or a loaded save gets none of it. Each item on the list checks for both.
    FQuestToDo Item(EQuestToDoKind::Complete, Node, StartsAndEndingsSoFar);
    Item.Tag = NodeTag;
    Item.EventID = OriginatingEventID;
    Item.Completion.OutcomeTag = OutcomeTag;
    Item.Completion.PathIdentity = ResolvedPath;
    Item.Completion.Source = Source;
    Item.Completion.bForced = ForcedThroughHolds == NodeTagName && !NodeTagName.IsNone();

    // What it passes on, and what its events carry. Gathered before anything is published, because a run that ends clears both from this
    // game's record of the Step. A Step that its own objective completed passes on what the objective did. One completed from outside
    // passes on what that caller gave, which InheritedForward already holds. The origin chain is the Step's either way.
    Item.Completion.CallerParams = InheritedForward;
    FQuestObjectiveTriggerContext Trigger;
    const UQuestStep* CompletingStep = Cast<UQuestStep>(Node);
    if (CompletingStep && Source == EQuestResolutionSource::Graph)
    {
        const FQuestToDoNodeState& Record = ReadRecord(*CompletingStep);
        Item.Completion.CallerParams = Record.ForwardParams;
        Trigger = Record.CompletionContext;
    }
    else
    {
        // A container, or a Step completed from outside. Neither has an objective's completion to read, and what a Step still
        // has is left from an earlier one. Copy the attribution the ended event reads from the completer passed in.
        // TriggeredActor names the single actor behind a trigger fire, so it stays empty.
        Trigger.Instigator = InheritedForward.Instigator;
        Trigger.CustomData = InheritedForward.CustomData;
        Trigger.CustomTag  = InheritedForward.CustomTag;
    }
    if (CompletingStep) Item.Chain = ReadRecord(*CompletingStep).Received.IncomingParams.OriginChain;
    if (NodeTag.IsValid()) Item.Chain.Add(NodeTag);

    // An outside caller's own origin tag and chain show in the event too, when it gave any.
    FQuestEventPayload CallerContext;
    if (Source == EQuestResolutionSource::External)
    {
        static_cast<FQuestContextBase&>(CallerContext) = InheritedForward;
    }
    Item.Payload = OverlayCallerContext(AssembleEventContext(Node, Trigger), CallerContext);

    WorkThrough({ Item });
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

TMap<FGameplayTag, FQuestRewardPreviewList> UQuestManagerSubsystem::ResolveQuestlineRewards(FGameplayTag QuestlineTag, AActor* Viewer) const
{
    TMap<FGameplayTag, FQuestRewardPreviewList> Out;

    // Resolve the query tag to a reward-map identity. A caller may pass either a questline's own IDENTITY tag (standalone
    // or the harvested inner identity) or a linked placement's CONTEXTUAL tag. For the latter, the wrapper node carries
    // LinkedInnerIdentityTag - the bridge to the inner asset's identity, under which its rewards were harvested. Resolve
    // through it so a placement tag isn't a dead end to the identity-keyed reward map.
    FName IdentityName = QuestlineTag.GetTagName();
    FGameplayTag IdentityTag = QuestlineTag;
    if (const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestlineTag.GetTagName()))
    {
        if (Node->LinkedInnerIdentityTag.IsValid())
        {
            IdentityName = Node->LinkedInnerIdentityTag.GetTagName();
            IdentityTag  = Node->LinkedInnerIdentityTag;
        }
    }

    const FQuestCompiledQuestlineRewards* Compiled = LiveQuestlineRewardsByIdentity.Find(IdentityName);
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
            // the two as disjoint sets that BOTH fire - DoCompleteQuestline grants the resolved outcome's set and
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

void UQuestManagerSubsystem::SetQuestDeactivated(FGameplayTag QuestTag, EDeactivationSource Source, const FQuestEventPayload& Context, const bool bInnerGraphs)
{
    if (!QuestTag.IsValid() || !WorldState) return;

    // Cycle/fan-in guard. Now that deactivation passes THROUGH inactive nodes (below), the old "not active → return"
    // no longer terminates the cascade - cyclic or fan-in Deactivated→Deactivate wiring would re-forward forever.
    // Visited set is per-cascade; it clears when the root call unwinds (depth back to 0).
    if (DeactivationCascadeVisited.Contains(QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestDeactivated: '%s' already in this deactivation cascade - skipping"), *QuestTag.ToString());
        return;
    }
    DeactivationCascadeVisited.Add(QuestTag);
    ++DeactivationCascadeDepth;
    ON_SCOPE_EXIT { if (--DeactivationCascadeDepth == 0) { DeactivationCascadeVisited.Reset(); } };

    // Pass-through: no Live/PendingGiver lifecycle of our own to interrupt, but still relay the teardown to
    // wired-downstream nodes. No fact write, no FQuestDeactivatedEvent, no activate-on-deactivation - an inactive
    // node forwards the cascade without claiming a transition it never made.
    // A Blocked Quest whose exit was reached is still active, even with nothing left running inside it: it completes once it's unblocked.
    // So is a Quest or a questline that has started and not finished, while nothing inside it is running.
    if (!FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag) && !DeferredCompletions.Contains(QuestTag) && !UnfinishedRuns.Contains(QuestTag))
    {
        // A Quest that waits on its prerequisites has started nothing, so nobody is told and it is not marked Deactivated. It stops waiting.
        const UQuestNodeBase* Waiting = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
        if (Waiting && Waiting->CancelDeferredActivation(MakeNodeCall()))
        {
            UE_LOG(LogSimpleQuestActivation, Log, TEXT("SetQuestDeactivated: '%s' was waiting on its prerequisites - it no longer is"), *QuestTag.ToString());
        }
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestDeactivated: '%s' not active - forwarding deactivate cascade only (pass-through)"), *QuestTag.ToString());
        // A run ending relays nothing: its teardown reaches every node of the run itself. Neither does a deactivation that ends the
        // inside of a Quest, which follows no Deactivated output.
        if (Source != EDeactivationSource::RunEnded && !bInnerGraphs) WorkThrough(MakeDeactivationFollowers(QuestTag, Source, StartsAndEndingsSoFar, false));
        return;
    }

    // *** A QUEST IS ONLY AS ACTIVE AS WHAT IS INSIDE IT, SO ITS GRAPH DECIDES WHAT DEACTIVATING IT ENDS. *** Its Deactivated output is
    // followed first, and it is deactivated only if nothing inside is Live then (DoDeactivate). So it isn't noted as ended yet: it may
    // not end. bInnerGraphs is the caller's way past the graph: everything inside is ended, and no Deactivated output is followed.
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    const bool bHoldsOthers = (Node ? Node->IsContainerNode() : LiveGraphsByIdentity.Contains(QuestTag)) && Source != EDeactivationSource::RunEnded;
    const bool bEndsInside = bHoldsOthers && bInnerGraphs;
    const bool bWiresDecide = bHoldsOthers && !bInnerGraphs;

    // Noted before anything runs game code.
    MarkQuestDeactivated(QuestTag, Source, Context, bWiresDecide ? StartsAndEndingsSoFar : NoteEnded(QuestTag), bEndsInside, bWiresDecide);
}

void UQuestManagerSubsystem::MarkQuestDeactivated(const FGameplayTag QuestTag, const EDeactivationSource Source, const FQuestEventPayload& Context, const int32 Since,
    const bool bEndsInside, const bool bWiresDecide)
{
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());

    FQuestToDo Item(EQuestToDoKind::Deactivate, Node, Since);
    Item.Tag = QuestTag;
    Item.DeactivationSource = Source;
    Item.bEndsInside = bEndsInside;
    Item.bWiresDecide = bWiresDecide;

    // What the caller passed goes over what the manager knows about the node.
    Item.Payload = Node ? OverlayCallerContext(AssembleEventContext(Node, FQuestObjectiveTriggerContext()), Context) : Context;

    // An activation clears Deactivated, so an active quest normally doesn't have it. If one does, from a fact written by hand or an old save,
    // it still has to end. But the fact isn't written twice, which would take two activations to clear, and nobody is told twice.
    Item.bSaysNothing = FQuestLifecycleQuery::IsDeactivated(WorldState, QuestTag);
    if (Item.bSaysNothing)
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("MarkQuestDeactivated: '%s' had Live or PendingGiver AND Deactivated asserted simultaneously - inconsistent state; clearing active facts, skipping Deactivated fact-write + event re-publish"),
            *QuestTag.ToString());
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("MarkQuestDeactivated: '%s' source=%s%s"), *QuestTag.ToString(), LexToString(Source),
        bEndsInside ? TEXT(", ending everything inside") : bWiresDecide ? TEXT(", if nothing inside is running once its Deactivated output is followed") : TEXT(""));
    if (!bWiresDecide)   // DoDeactivate does these for a Quest whose graph decides, once it is known to end
    {
        RecentGiverActors.Remove(QuestTag);
        ClearEnablementWatch(QuestTag);   // an offered quest has one, and so does a running Step with prerequisites
    }
    WorkThrough({ Item });
}

void UQuestManagerSubsystem::HandleGiveQuestEvent(FGameplayTag Channel, const FQuestGivenEvent& Event)
{
    const FGameplayTag QuestTag = Event.GetQuestTag();
    if (!QuestTag.IsValid()) return;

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
        FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, QuestTag, LoadedNodeInstances, FQuestGiveBlockedEvent(QuestTag, Blockers, Event.Params.Instigator.Get()));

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

    // *** A GIVE STARTS WHAT IS OFFERED, *** and nothing else. The giver may have named a tag that several placements of the quest share.
    // One that is running, finished, or not reached yet stays as it is, and one that is offered but not ready stays offered.
    TArray<FQuestToDo> Items;
    for (const FGameplayTag& Placement : FQuestLifecycleQuery::GetEnabledPlacements(WorldState, StateSubsystem, QuestTag))
    {
        const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(Placement.GetTagName());
        if (!Instance) continue;

        FQuestToDo& Item = Items.Emplace_GetRef(EQuestToDoKind::Give, Instance, StartsAndEndingsSoFar);
        Item.Tag = Placement;
        Item.Giver = Event.Params.Instigator.Get();

        // What the giver passed goes to a Step, where it is merged with the Step's own settings.
        Item.Context = ReadRecord(*Instance).Pending;
        if (Instance->IsStepNode()) Item.Context.IncomingParams = Event.Params;
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleGiveQuestEvent: '%s' - clearing PendingGiver, activating %d placement(s) (CustomData %s, Instigator %s)"),
        *QuestTag.ToString(),
        Items.Num(),
        Event.Params.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"),
        Event.Params.Instigator.IsValid() ? *Event.Params.Instigator->GetName() : TEXT("null"));
    WorkThrough(Items);
}

void UQuestManagerSubsystem::HandleActivationRequest(FGameplayTag Channel, const FQuestActivationRequestEvent& Event)
{
    const FGameplayTag QuestTag = Event.GetQuestTag();
    if (!QuestTag.IsValid()) return;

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

    // Deduplication by Instance pointer. ResolveCanonicalTags returns multiple entries when the input tag is registered
    // as an alias (input + every canonical the alias represents). For multi-PLACEMENT scenarios (standalone +
    // LinkedQuestline inlined contextual placements) these resolve to distinct Instances and each iteration
    // dispatches a real, distinct activation. For multi-alias-of-single-Instance scenarios the entries all
    // resolve to the same pointer; without deduplication, ActivateNodeByTag is called once per redundant alias, hitting
    // the diamond / Block guards on subsequent iterations and producing duplicate FQuestActivationFailedEvent
    // publishes - one per over-iteration. Deduplication by pointer collapses those into a single dispatch.
    TSet<const UQuestNodeBase*> SeenInstances;
    TArray<FQuestToDo> Items;
    for (const FGameplayTag& CanonicalTag : CanonicalTags)
    {
        if (!CanonicalTag.IsValid()) continue;

        const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName());
        if (!Instance) continue;
        if (SeenInstances.Contains(Instance)) continue;
        SeenInstances.Add(Instance);

        FQuestToDo& Item = Items.Add_GetRef(
            MakeFollowWire(CanonicalTag.GetTagName(), nullptr, StartsAndEndingsSoFar, EQuestActivationProvenance::ExternalAPI));
        Item.bStamps = Instance->IsStepNode();
        Item.Context.IncomingParams = Event.Params;
        Item.bBypassPrerequisites = Event.bBypassPrerequisites;
    }
    WorkThrough(Items);

    if (Items.IsEmpty() && QuestSignalSubsystem)
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HandleActivationRequest: '%s' - no placements reached an activation (zero loaded instances among %d canonical(s))"),
            *QuestTag.ToString(), CanonicalTags.Num());

        FQuestEventPayload Payload;
        static_cast<FQuestContextBase&>(Payload) = Event.Params;   // what the caller passed, the custom tag among it
        // Payload.NodeInfo stays default (no node identity to forward for UnknownQuest).

        PublishUnknownQuestFailure(QuestSignalSubsystem, LoadedNodeInstances, QuestTag.GetTagName(), Payload);
    }
}

void UQuestManagerSubsystem::HandleBlockRequest(FGameplayTag Channel, const FQuestBlockRequestEvent& Event)
{
    // Resolve input to canonical so the Blocked fact is written at the perspective queries alias-walk to find.
    // Without this, an alias-form input writes State.<alias>.Blocked which no query touches, and the quest
    // appears unblocked everywhere despite the request succeeding. A linked questline's own tag stands for its placement.
    const FGameplayTag QuestTag = ResolvePlacedQuestline(ResolveSingleCanonicalForMutation(Event.GetQuestTag()));
    if (!QuestTag.IsValid() || !WorldState) return;

    FQuestToDo Item(EQuestToDoKind::Block, nullptr, StartsAndEndingsSoFar);
    Item.Tag = QuestTag;
    Item.DeactivationSource = Event.Source;
    Item.Payload = Event.Context;
    Item.bBlocks = true;
    Item.bAlsoDeactivates = Event.bAlsoDeactivate;
    Item.bEndsInside = Event.bAlsoDeactivate && Event.bBlockInnerGraphs;   // the deactivation reaches as far as the block does

    // One that is Blocked already is left alone: writing the fact twice would take two clears to undo, and BLOCKED says that something
    // changed.
    for (const FGameplayTag& Target : GatherBlockTargets(QuestTag, Event.bBlockInnerGraphs))
    {
        if (!FQuestLifecycleQuery::IsBlocked(WorldState, Target)) Item.Targets.AddUnique(Target);
        else UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleBlockRequest: '%s' skipped - already blocked"), *Target.ToString());
    }
    WorkThrough({ Item });
}

void UQuestManagerSubsystem::HandleClearBlockRequest(FGameplayTag Channel, const FQuestClearBlockRequestEvent& Event)
{
    // Resolve input to canonical so the Blocked-fact clear lands at the perspective the write went to. A linked questline's own tag
    // stands for its placement.
    const FGameplayTag QuestTag = ResolvePlacedQuestline(ResolveSingleCanonicalForMutation(Event.GetQuestTag()));
    if (!QuestTag.IsValid() || !WorldState) return;

    FQuestToDo Item(EQuestToDoKind::Block, nullptr, StartsAndEndingsSoFar);
    Item.Tag = QuestTag;
    Item.DeactivationSource = Event.Source;
    Item.Payload = Event.Context;

    // One that isn't Blocked is left alone, but what is inside a Quest is cleared even if the Quest itself was open.
    for (const FGameplayTag& Target : GatherBlockTargets(QuestTag, Event.bUnblockInnerGraphs))
    {
        if (FQuestLifecycleQuery::IsBlocked(WorldState, Target)) Item.Targets.AddUnique(Target);
        else UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleClearBlockRequest: '%s' skipped - not currently blocked"), *Target.ToString());
    }
    WorkThrough({ Item });
}

void UQuestManagerSubsystem::HandleResolveRequest(FGameplayTag Channel, const FQuestResolveRequestEvent& Event)
{
    // Resolve input to canonical so every check and write below targets the perspective state facts live at. A linked questline's
    // own tag stands for its placement.
    const FGameplayTag QuestTag = ResolvePlacedQuestline(ResolveSingleCanonicalForMutation(Event.GetQuestTag()));
    if (!QuestTag.IsValid() || !WorldState) return;

    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());

    // The call came from an objective's cleanup, or from a subscriber to DEACTIVATED, while this quest was being ended.
    if (EndingNodes.Contains(Node) || EndingQuestlines.Contains(QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("HandleResolveRequest: '%s' outcome='%s' ignored - it is being ended, and whatever is ending it decides how."),
            *QuestTag.ToString(), *Event.OutcomeTag.ToString());
        return;
    }

    // Block refuses, whatever state the quest is in, and Force Forward Activation doesn't change that. A running Step also publishes
    // PROGRESS REFUSED, as it does when its own objective is turned away. Anything else has no progress to refuse yet.
    if (FQuestLifecycleQuery::IsBlocked(WorldState, QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("HandleResolveRequest: '%s' refused - it is Blocked. Clear the block first; Force Forward Activation doesn't skip it."),
            *QuestTag.ToString());
        const UQuestStep* Step = Cast<UQuestStep>(Node);
        if (Step && FQuestLifecycleQuery::IsLive(WorldState, QuestTag))
        {
            FQuestObjectiveTriggerContext CallerContext;
            static_cast<FQuestContextBase&>(CallerContext) = Event.Context;
            AllowStepProgress(Step, EQuestProgressRequest::Completion, CallerContext);
        }
        return;
    }

    FQuestDeferredCompletion Completion;
    Completion.OutcomeTag = Event.OutcomeTag;
    Completion.Source = EQuestResolutionSource::External;
    Completion.bForced = Event.bForceForwardActivation;
    static_cast<FQuestContextBase&>(Completion.CallerParams) = Event.Context;

    // A Quest can finish while something inside it still runs. It has finished all the same, so completing it again takes Force Forward
    // Activation, which ends what still runs first.
    const bool bHasContent = Node || LiveGraphsByIdentity.FindRef(QuestTag).IsValid();
    const bool bActive = bHasContent
        && (HasUnfinishedRun(QuestTag) || (Completion.bForced && FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag)));

    if (!bActive && !Completion.bForced)
    {
        if (HasFinished(QuestTag))
        {
            UE_LOG(LogSimpleQuestActivation, Warning,
                TEXT("HandleResolveRequest: '%s' skipped - it has already finished. Check Force Forward Activation to complete it again."),
                *QuestTag.ToString());
            return;
        }

        StoredOutcomes.Add(QuestTag, Completion);
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("HandleResolveRequest: '%s' isn't active, so outcome='%s' is stored until something activates it%s"),
            *QuestTag.ToString(),
            *Completion.OutcomeTag.ToString(),
            bHasContent ? TEXT("") : TEXT(" (nothing with this tag is loaded yet)"));
        return;
    }

    StoredOutcomes.Remove(QuestTag);   // this call takes the place of an earlier one
    if (bHasContent)
    {
        if (bActive)                    ResolveActiveQuest(QuestTag, Completion);
        else if (HasFinished(QuestTag)) CompleteFromOutside(QuestTag, Completion.OutcomeTag, Completion.CallerParams, true);
        else                            ActivateAndComplete(QuestTag, Completion);
        return;
    }

    // No questline that is loaded has this tag, so there is no graph to run. Record the outcome and tell whoever listens.
    FQuestToDo Item(EQuestToDoKind::Complete, nullptr, StartsAndEndingsSoFar);
    Item.Tag = QuestTag;
    Item.Completion = Completion;
    Item.Payload = Event.Context;
    WorkThrough({ Item });
    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("HandleResolveRequest: '%s' - nothing with this tag is loaded, so outcome='%s' was recorded and led to nothing else (forced=%d)"),
        *QuestTag.ToString(), *Completion.OutcomeTag.ToString(), Completion.bForced ? 1 : 0);
}

bool UQuestManagerSubsystem::HasUnfinishedRun(const FGameplayTag QuestTag) const
{
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    if (Node && Node->IsStepNode()) return FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag);

    // The last check is for a Quest that is Live only because something inside it was started directly.
    return UnfinishedRuns.Contains(QuestTag)
        || FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag)
        || (FQuestLifecycleQuery::IsLive(WorldState, QuestTag) && !FQuestLifecycleQuery::IsTerminal(WorldState, QuestTag));
}

bool UQuestManagerSubsystem::HasFinished(const FGameplayTag QuestTag) const
{
    if (FQuestLifecycleQuery::IsDeactivated(WorldState, QuestTag)) return true;

    const bool bCompleted = FQuestLifecycleQuery::IsCompleted(WorldState, QuestTag);
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    if (!bCompleted || !Node || !Node->IsResettableReplay()) return bCompleted;

    // With Resettable Replay on, completing leaves a fact for the path it took. That fact goes away when the Quest it is in starts over.
    const FName LastPath = QuestStateSubsystem ? QuestStateSubsystem->GetLatestResolution(QuestTag).PathIdentity : FName();
    const FGameplayTag PathFact = FQuestTagComposer::ResolvePathFactTag(QuestTag, LastPath);
    return !PathFact.IsValid() || WorldState->HasFact(PathFact);
}

void UQuestManagerSubsystem::UseStoredOutcome(const UQuestNodeBase* Node)
{
    FQuestDeferredCompletion Completion;
    if (!StoredOutcomes.RemoveAndCopyValue(Node->GetContextualTag(), Completion)) return;

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("UseStoredOutcome: '%s' is active now, using the outcome='%s' that was stored for it"),
        *Node->GetContextualTag().ToString(), *Completion.OutcomeTag.ToString());
    ResolveActiveQuest(Node->GetContextualTag(), Completion);
}

void UQuestManagerSubsystem::ActivateAndComplete(const FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion)
{
    // Its activation finds this the way it finds an outcome that was stored earlier. What the caller passed also goes in as it does with
    // Activate Quest and Start Questline.
    StoredOutcomes.Add(QuestTag, Completion);

    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    if (!Node)
    {
        ActivateQuestlineGraph(LiveGraphsByIdentity.FindRef(QuestTag).Get(), Completion.CallerParams);
        return;
    }

    FQuestObjectiveRuntimeContext Activation;
    Activation.IncomingParams = Completion.CallerParams;
    Activation.Provenance = EQuestActivationProvenance::ExternalAPI;
    RecordOf(*Node).Pending = Activation;
    if (Node->IsA<UQuest>()) RecordOf(*Node).Arrivals.Add(Activation);

    // Not through ActivateNodeByTag, where its Giver, its prerequisites, or a hold would stop it. An earlier activation may still be waiting
    // on those prerequisites, and must not start the quest later.
    Node->CancelDeferredActivation(MakeNodeCall());
    Node->ActivateInternal(MakeNodeCall(), QuestTag);
}

void UQuestManagerSubsystem::ResolveActiveQuest(const FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion)
{
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());   // null for a questline that was started on its own
    const UQuestStep* Step = Cast<UQuestStep>(Node);

    const TCHAR* HoldReason = Completion.bForced ? nullptr : GetCompletionHoldReason(QuestTag);
    if (!HoldReason)
    {
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("ResolveActiveQuest: '%s' completing now with outcome='%s' (forced=%d)"),
            *QuestTag.ToString(),
            *Completion.OutcomeTag.ToString(),
            Completion.bForced ? 1 : 0);
        CompleteFromOutside(QuestTag, Completion.OutcomeTag, Completion.CallerParams, Completion.bForced);
        return;
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("ResolveActiveQuest: '%s' - %s, holding the completion with outcome='%s'"),
        *QuestTag.ToString(), HoldReason, *Completion.OutcomeTag.ToString());

    // Held before the objective is told, so its cleanup can already be what meets the prerequisites. This replaces any completion the quest
    // already holds.
    DeferChainToNextNodes(QuestTag, Completion);

    // The completion is accepted, so a Step's objective has no more work to do, as when it finishes with prerequisites unmet. A Quest is
    // held here while it waits for its Giver, when nothing inside it is running, or after a load, when it was Blocked at its exit.
    if (Step)
    {
        Step->InterruptObjective(MakeNodeCall());
        if (!FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag)) return;   // that cleanup ended the Step, or completed it
    }

    TryFireDeferredCompletion(QuestTag);
}

void UQuestManagerSubsystem::CompleteFromOutside(const FGameplayTag QuestTag, const FGameplayTag OutcomeTag, const FQuestObjectiveActivationParams& CallerParams, const bool bForced)
{
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());

    // Noted first, because everything after this can run game code.
    FQuestToDo Item(EQuestToDoKind::CompleteFromOutside, Node, NoteEnded(QuestTag));
    Item.Tag = QuestTag;
    Item.Time = QuestNow();
    Item.bWasActive = FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag);
    Item.Completion.OutcomeTag = OutcomeTag;
    Item.Completion.Source = EQuestResolutionSource::External;
    Item.Completion.bForced = bForced;
    Item.Completion.CallerParams = CallerParams;

    const UQuestStep* Step = Cast<UQuestStep>(Node);
    if (Node && FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag))
    {
        // An offered quest never started, so its history doesn't say yet that it was activated.
        Item.Arrivals.Add(ReadRecord(*Node).Pending);
        RecordArrival(*Node, Item.Arrivals[0], Item.Time);

        // What activated an offered Step is still waiting for a start that isn't coming. Take it in here. The completion passes its
        // origin chain on, and the Step's next activation must not find it.
        if (Step)
        {
            FQuestToDoNodeState& StepRecord = RecordOf(*Step);
            StepRecord.Received = StepRecord.Pending;
            StepRecord.Pending = FQuestObjectiveRuntimeContext{};
        }
    }
    if (Step) Item.Context = ReadRecord(*Step).Received;
    WorkThrough({ Item });
}

void UQuestManagerSubsystem::CompleteNow(const FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion, const int32 Since)
{
    FQuestToDo Item(EQuestToDoKind::CompleteNow, LoadedNodeInstances.FindRef(QuestTag.GetTagName()), Since);
    Item.Tag = QuestTag;
    Item.Completion = Completion;
    WorkThrough({ Item });
}

void UQuestManagerSubsystem::EndEverythingInside(const FGameplayTag QuestTag)
{
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    const TArray<const UQuestNodeBase*> Inside = GatherEverythingInside(QuestTag);

    // The Quest counts as being ended too, so nothing inside can complete it through an exit or start it again in the meantime.
    // EndLifecycles does the same for everything inside.
    TSet<const UQuestNodeBase*> Nodes = EndingNodes;
    if (Node) Nodes.Add(Node);
    TSet<FGameplayTag> Questlines = EndingQuestlines;
    Questlines.Add(Node ? Node->GetLinkedInnerIdentityTag() : QuestTag);   // an invalid tag, from an ordinary Quest, matches nothing
    const TGuardValue<TSet<const UQuestNodeBase*>> NodesGuard(EndingNodes, Nodes);
    const TGuardValue<TSet<FGameplayTag>> QuestlinesGuard(EndingQuestlines, Questlines);

    FQuestRunTeardownTally Tally;
    EndLifecycles(Inside, {}, true, Tally);

    // The Quest's own loose ends. It may have been activated again and be waiting on a prerequisite, which would start it after it
    // completes. A questline's Live was written when it started, so nothing clears it if nothing in it was active.
    if (Node) Node->EndRun(MakeNodeCall());
    else      DeriveGraphLive(QuestTag);

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("EndEverythingInside: '%s' - of %d node(s) inside, ended %d lifecycle(s), released %d objective(s), and disarmed %d waiting node(s)"),
        *QuestTag.ToString(), Inside.Num(), Tally.EndedLifecycles, Tally.ReleasedObjectives, Tally.DisarmedNodes);
}

void UQuestManagerSubsystem::HandleQuestlineStartRequest(FGameplayTag Channel, const FQuestlineStartRequestEvent& Event)
{
    if (Event.Graph.IsNull())
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HandleQuestlineStartRequest: null graph reference, skipping"));
        return;
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleQuestlineStartRequest: '%s' - load and %s"),
        *Event.Graph.ToString(), Event.bRestoreFromSave ? TEXT("restore") : TEXT("activate"));

    if (!Event.bRestoreFromSave)
    {
        FQuestToDo Item(EQuestToDoKind::LoadQuestline, nullptr, StartsAndEndingsSoFar);
        Item.Graph = Event.Graph;
        Item.Context.IncomingParams = Event.Params;
        LoadAndStartQuestline(Item);
        return;
    }

    AsyncLoadAndActivate<UQuestlineGraph>(this, Event.Graph, [this](UQuestlineGraph* Graph)
    {
        if (!Graph)
        {
            UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HandleQuestlineStartRequest: load completed but graph still null"));
            return;
        }
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleQuestlineStartRequest: restoring '%s'"), *Graph->GetName());
        RestoreQuestlineGraph(Graph);
    });
}

void UQuestManagerSubsystem::LoadAndStartQuestline(const FQuestToDo& Item)
{
    // Kept while the asset loads, so a save made in the meantime asks for the questline again.
    const int32 Id = ++LastLoadId;
    LoadingQuestlines.Add(Id, Item);

    AsyncLoadAndActivate<UQuestlineGraph>(this, Item.Graph, [this, Id, Params = Item.Context.IncomingParams](UQuestlineGraph* Graph)
    {
        LoadingQuestlines.Remove(Id);
        if (!Graph)
        {
            UE_LOG(LogSimpleQuestActivation, Warning, TEXT("LoadAndStartQuestline: load completed but graph still null"));
            return;
        }
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("LoadAndStartQuestline: activating '%s'"), *Graph->GetName());
        ActivateQuestlineGraph(Graph, Params);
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
}

void UQuestManagerSubsystem::OnAssetRegistryReady()
{
    BuildListenerGroupIndex();
    PreloadCompiledRelations();
}

TArray<FAssetData> UQuestManagerSubsystem::GetRootQuestlineAssets() const
{
    IAssetRegistry& AR = FAssetRegistryModule::GetRegistry();
    FARFilter Filter;
    Filter.ClassPaths.Add(UQuestlineGraph::StaticClass()->GetClassPathName());
    Filter.bRecursiveClasses = true;
    TArray<FAssetData> Assets;
    AR.GetAssets(Filter, Assets);

    // Every identity some asset places. Those assets' own compiles never run while they are placed, so they are not roots.
    TSet<FName> PlacedIdentities;
    int32 Skipped = 0;
    for (const FAssetData& Asset : Assets)
    {
        ForEachCompiledTagPair(Asset, TEXT("CompiledPlacementIdentities"), Skipped, [&PlacedIdentities](FGameplayTag, FGameplayTag Identity)
        {
            PlacedIdentities.Add(Identity.GetTagName());
        });
    }

    TArray<FAssetData> Roots;
    for (const FAssetData& Asset : Assets)
    {
        // An asset with no compiled identity has never been compiled and has nothing to offer.
        FString IdentityString;
        if (!Asset.GetTagValue(TEXT("CompiledIdentityTag"), IdentityString) || IdentityString.IsEmpty()) continue;
        if (PlacedIdentities.Contains(FName(*IdentityString))) continue;
        Roots.Add(Asset);
    }

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("GetRootQuestlineAssets: %d root asset(s) of %d scanned, %d placement pair(s) skipped (unregistered tag)"),
        Roots.Num(), Assets.Num(), Skipped);
    return Roots;
}

void UQuestManagerSubsystem::PreloadCompiledRelations()
{
    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!StateSubsystem) return;

    // Relations from root assets only: a placed asset's pairs would name spellings that are aliases in the root compile that
    // does run.
    const TArray<FAssetData> Roots = GetRootQuestlineAssets();
    int32 AliasPairs = 0, IdentityPairs = 0, Skipped = 0;
    for (const FAssetData& Asset : Roots)
    {
        ForEachCompiledTagPair(Asset, TEXT("CompiledNodeAliases"), Skipped, [&](FGameplayTag Contextual, FGameplayTag Alias)
        {
            StateSubsystem->RegisterAlias(Alias, Contextual);
            ++AliasPairs;
        });
        ForEachCompiledTagPair(Asset, TEXT("CompiledPlacementIdentities"), Skipped, [&](FGameplayTag Contextual, FGameplayTag Identity)
        {
            StateSubsystem->RegisterPlacementIdentity(Identity, Contextual);
            ++IdentityPairs;
        });
    }

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("PreloadCompiledRelations: %d root asset(s) - %d alias pair(s), %d placement identit(y/ies) registered, %d pair(s) skipped (unregistered tag)"),
        Roots.Num(), AliasPairs, IdentityPairs, Skipped);
}

void UQuestManagerSubsystem::WarmReachableGraphs(UQuestlineGraph* Graph)
{
    if (!Graph) return;

    // Mark this graph as loaded BEFORE walking - guards against the (rare) case where a listener graph's own setters
    // loop back to this graph, which would otherwise re-trigger an async-load for an already-resident asset.
    KnownLoadedGraphPaths.Add(FSoftObjectPath(Graph));

    for (const FGameplayTag& SetterTag : Graph->OutwardSetterGroupTags)
    {
        const TArray<FSoftObjectPath>* ListenerGraphs = GraphsByListenerGroupTag.Find(SetterTag);
        if (!ListenerGraphs) continue;

        for (const FSoftObjectPath& ListenerPath : *ListenerGraphs)
        {
            if (KnownLoadedGraphPaths.Contains(ListenerPath)) continue;

            // Pre-mark to prevent a parallel fan-in (multiple WarmReachableGraphs invocations during the same cascade
            // tick triggering N async-loads for the same target). The actual load + RegisterQuestlineGraph happens in
            // the completion callback; subsequent WarmReachableGraphs walks see the path already in the set and skip.
            KnownLoadedGraphPaths.Add(ListenerPath);

            UE_LOG(LogSimpleQuestActivation, Log,
                TEXT("WarmReachableGraphs: '%s' setter on '%s' targets listener graph '%s' - async-loading"),
                *Graph->GetName(),
                *SetterTag.ToString(),
                *ListenerPath.ToString());

            const TSoftObjectPtr<UQuestlineGraph> SoftListener(ListenerPath);
            AsyncLoadAndActivate<UQuestlineGraph>(this, SoftListener,
                [this, ListenerPath](UQuestlineGraph* ListenerGraph)
                {
                    if (ListenerGraph)
                    {
                        UE_LOG(LogSimpleQuestActivation, Log,
                            TEXT("WarmReachableGraphs: load complete for '%s' - registering"),
                            *ListenerGraph->GetName());
                        RegisterQuestlineGraph(ListenerGraph);  // Recursively cascades via its own WarmReachableGraphs.
                    }
                    else
                    {
                        UE_LOG(LogSimpleQuestActivation, Warning,
                            TEXT("WarmReachableGraphs: load returned null for '%s'"),
                            *ListenerPath.ToString());
                    }
                });
        }
    }
}

void UQuestManagerSubsystem::CheckClassObjectives(FGameplayTag Channel, const FInstancedStruct& RawEvent)
{
    const FQuestTriggerFiredEvent* Event = RawEvent.GetPtr<FQuestTriggerFiredEvent>();
    if (!Event || !Event->TriggeredActor || !QuestSignalSubsystem) return;

    for (const auto& Pair : ClassFilteredSteps)
    {
        if (Event->TriggeredActor->IsA(Pair.Value))
        {
            UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("CheckClassObjectives: actor '%s' (%s) matches class filter - forwarding to step '%s'"),
                *Event->TriggeredActor->GetName(),
                *Pair.Value->GetName(),
                *Pair.Key.ToString());

            // Re-publish on the step's channel, preserving the full derived struct
            QuestSignalSubsystem->PublishRawMessage(Pair.Key, RawEvent);
        }
    }
}

/*------------------------------------------------------------------------------------------------------------------
 * Listening on behalf of nodes
 *----------------------------------------------------------------------------------------------------------------*/

namespace
{
    /** What a log line calls a node: its tag, or its object name for a utility node, which has no tag. */
    FString NameForLog(const UQuestNodeBase* Node)
    {
        return Node->GetContextualTag().IsValid() ? Node->GetContextualTag().ToString() : Node->GetName();
    }
}

void UQuestManagerSubsystem::ListenForPrerequisite(const UQuestNodeBase* Node, const bool bAlsoWhenAFactIsRemoved)
{
    if (!Node) return;

    // Whatever was being listened to for this node goes first: the latest activation is the one that waits. Left in place, the old
    // subscriptions would stay on the bus with nothing keeping their handles, so nothing could release them.
    StopListeningForPrerequisite(Node);

    // Path, Resolution, Entry, and Outcome leaves are append-only, so there is no "removed" event to hear for them either way.
    TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles> Handles;
    FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
        QuestSignalSubsystem,
        Node->GetPrerequisiteExpression(),
        this,
        &UQuestManagerSubsystem::OnAwaitedFactAdded,
        bAlsoWhenAFactIsRemoved ? &UQuestManagerSubsystem::OnAwaitedFactRemoved : nullptr,
        &UQuestManagerSubsystem::OnAwaitedResolutionRecorded,
        &UQuestManagerSubsystem::OnAwaitedEntryRecorded,
        Node,
        Handles);

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ListenForPrerequisite: '%s' waits on %d prerequisite channel(s)%s"),
        *NameForLog(Node), Handles.Num(), bAlsoWhenAFactIsRemoved ? TEXT(", and hears a fact being removed") : TEXT(""));

    // A prerequisite with nothing to listen for leaves no entry, so its node doesn't count as waiting.
    if (!Handles.IsEmpty()) PrerequisiteWaitHandles.Add(Node, MoveTemp(Handles));
}

int32 UQuestManagerSubsystem::StopListeningForPrerequisite(const UQuestNodeBase* Node)
{
    // The entry goes before the subscriptions do, so the node reads as not waiting from here on. See OnAwaitedFactAdded.
    TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles> Handles;
    if (!PrerequisiteWaitHandles.RemoveAndCopyValue(Node, Handles)) return 0;

    const int32 Channels = Handles.Num();
    FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, Handles);
    return Channels;
}

bool UQuestManagerSubsystem::IsAwaitingPrerequisite(const UQuestNodeBase* Node) const
{
    return PrerequisiteWaitHandles.Contains(Node);
}

void UQuestManagerSubsystem::OnAwaitedFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event, const UQuestNodeBase* Node)
{
    // The bus still calls a subscription that was released while the same event was going out, as when an earlier subscriber to that
    // event ended this node's run. So this and the three below check the node is still waiting before they do anything.
    if (!IsAwaitingPrerequisite(Node)) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnAwaitedFactAdded: waiting='%s' wokeOnChannel='%s' eventFactTag='%s'"),
        *NameForLog(Node), *Channel.ToString(), *Event.StateTag.ToString());

    // A WorldState fact-added event carries no quest event identity, so recover the identity of the resolution that
    // wrote this prerequisite's mirror fact from the quest state registry. The resolution and entry wake-paths take
    // this identity directly from their events; the fact wake-path is the only one that must look it up. Without it,
    // a Prerequisite Gate woken by this fact fires under a stale identity and fails to recognize the same resolution
    // arriving through its direct Enter wire, resolving its wrapper twice for a single completion.
    if (QuestStateSubsystem)
    {
        const FOriginatingEventID FactEventID = QuestStateSubsystem->GetPathFactWriteEventID(Event.StateTag);
        if (FactEventID.IsValid()) RecordOf(*Node).LastIncomingEventID = FactEventID;
    }

    Node->TryActivateDeferred(MakeNodeCall());
}

void UQuestManagerSubsystem::OnAwaitedFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event, const UQuestNodeBase* Node)
{
    if (!IsAwaitingPrerequisite(Node)) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnAwaitedFactRemoved: waiting='%s' wokeOnChannel='%s' eventFactTag='%s'"),
        *NameForLog(Node), *Channel.ToString(), *Event.StateTag.ToString());

    Node->TryActivateDeferred(MakeNodeCall());
}

void UQuestManagerSubsystem::OnAwaitedResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event, const UQuestNodeBase* Node)
{
    if (!IsAwaitingPrerequisite(Node)) return;

    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("OnAwaitedResolutionRecorded: waiting='%s' wokeOnChannel='%s' eventQuestTag='%s' eventGuid=%s"),
        *NameForLog(Node), *Channel.ToString(), *Event.GetQuestTag().ToString(),
        Event.OriginatingEventID.IsValid() ? *Event.OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short) : TEXT("(invalid)"));

    RecordOf(*Node).LastIncomingEventID = Event.OriginatingEventID;
    Node->TryActivateDeferred(MakeNodeCall());
}

void UQuestManagerSubsystem::OnAwaitedEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event, const UQuestNodeBase* Node)
{
    if (!IsAwaitingPrerequisite(Node)) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("OnAwaitedEntryRecorded: waiting='%s' wokeOnChannel='%s' eventQuestTag='%s'"),
        *NameForLog(Node), *Channel.ToString(), *Event.GetQuestTag().ToString());

    RecordOf(*Node).LastIncomingEventID = Event.OriginatingEventID;
    Node->TryActivateDeferred(MakeNodeCall());
}

void UQuestManagerSubsystem::ListenForRule(const UQuestPrereqRuleNode* Rule, const FPrerequisiteExpression& Checks)
{
    if (!Rule) return;

    // Registering a rule twice replaces what is listened to for it. A second set of subscriptions would only check it twice.
    TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>& Handles = PrerequisiteRuleHandles.FindOrAdd(Rule);
    FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, Handles);
    FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
        QuestSignalSubsystem,
        Checks,
        this,
        &UQuestManagerSubsystem::OnRuleFactAdded,
        &UQuestManagerSubsystem::OnRuleFactRemoved,
        &UQuestManagerSubsystem::OnRuleResolutionRecorded,
        &UQuestManagerSubsystem::OnRuleEntryRecorded,
        Rule,
        Handles);

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ListenForRule: '%s' is checked again on %d channel(s)"), *Rule->GetName(), Handles.Num());
}

void UQuestManagerSubsystem::OnRuleFactAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event, const UQuestPrereqRuleNode* Rule)
{
    Rule->TryPublishRule(MakeNodeCall());
}

void UQuestManagerSubsystem::OnRuleFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event, const UQuestPrereqRuleNode* Rule)
{
    Rule->TryPublishRule(MakeNodeCall());
}

void UQuestManagerSubsystem::OnRuleResolutionRecorded(FGameplayTag Channel, const FQuestResolutionRecordedEvent& Event, const UQuestPrereqRuleNode* Rule)
{
    Rule->TryPublishRule(MakeNodeCall());
}

void UQuestManagerSubsystem::OnRuleEntryRecorded(FGameplayTag Channel, const FQuestEntryRecordedEvent& Event, const UQuestPrereqRuleNode* Rule)
{
    Rule->TryPublishRule(MakeNodeCall());
}

void UQuestManagerSubsystem::ListenForActivationGroup(const UActivationGroupListenerNode* Listener, const FGameplayTag GroupTag)
{
    if (!Listener || !GroupTag.IsValid() || !QuestSignalSubsystem) return;

    // Registering a listener twice replaces its subscription. A second one would pass every activation on twice.
    FActivationGroupListening& Listening = ActivationGroupListening.FindOrAdd(Listener);
    if (Listening.Handle.IsValid()) QuestSignalSubsystem->UnsubscribeMessage(Listening.GroupTag, Listening.Handle);
    Listening.GroupTag = GroupTag;
    Listening.Handle = QuestSignalSubsystem->SubscribeMessage<FQuestActivationGroupTriggeredEvent>(GroupTag, this, &UQuestManagerSubsystem::OnActivationGroupTriggered, Listener);

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ActivationGroupListener subscribed to '%s'"), *GroupTag.ToString());
}

void UQuestManagerSubsystem::OnActivationGroupTriggered(FGameplayTag Channel, const FQuestActivationGroupTriggeredEvent& Event, const UActivationGroupListenerNode* Listener)
{
    // What the Listener leads to belongs to whatever activated the Setter, and goes by the moment that began. It gets what the Setter was
    // activated with: a group adds nothing to the chain, and passes the OriginatingEventID on, so a Quest that completes further down
    // recognizes the same gameplay event. SourceTag is only for information.
    FQuestToDo Item(EQuestToDoKind::UtilityWork, Listener, Event.Since != INDEX_NONE ? Event.Since : StartsAndEndingsSoFar);
    Item.Context.IncomingParams = Event.ForwardParams;
    Item.Context.IncomingParams.OriginChain = Event.OriginChain;
    Item.Context.IncomingParams.OriginatingEventID = Event.OriginatingEventID;

    UE_LOG(LogSimpleQuestActivation, Verbose,
        TEXT("ActivationGroupListener '%s' received signal - source='%s' chain-depth=%d eventGuid=%s"),
        *Event.GroupTag.ToString(),
        *Event.SourceTag.ToString(),
        Event.OriginChain.Num(),
        *Event.OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short));

    ForwardFromGroup(Item);
}

void UQuestManagerSubsystem::ListenToObjective(const UQuestStep* Step, UQuestObjective* Objective)
{
    if (!Step || !Objective) return;

    // An objective's delegates say nothing about which game it runs in or which Step it belongs to. Each binding here is this game's
    // manager's, and carries the Step.
    const TWeakObjectPtr<const UQuestStep> WeakStep(Step);
    Objective->OnQuestObjectiveComplete.AddWeakLambda(this, [this, WeakStep](const FGameplayTag OutcomeTag, const FName PathIdentity)
    {
        if (const UQuestStep* Reporting = WeakStep.Get()) Reporting->OnObjectiveComplete(MakeNodeCall(), OutcomeTag, PathIdentity);
    });
    Objective->OnQuestObjectiveProgress.AddWeakLambda(this, [this, WeakStep](const FQuestObjectiveTriggerContext& Context)
    {
        if (const UQuestStep* Reporting = WeakStep.Get()) HandleOnNodeProgress(Reporting, Context);
    });
    Objective->OnQuestObjectiveRefused.AddWeakLambda(this, [this, WeakStep](const FGameplayTag Reason, const FQuestObjectiveTriggerContext& Context)
    {
        if (const UQuestStep* Reporting = WeakStep.Get()) HandleOnNodeRefused(Reporting, Reason, Context);
    });
    Objective->OnQuestObjectiveTriggerDeactivation.AddWeakLambda(this,
        [this, WeakStep](const FGameplayTag Outcome, const FQuestObjectiveTriggerContext& Context)
    {
        if (const UQuestStep* Reporting = WeakStep.Get()) HandleOnNodeTriggerDeactivation(Reporting, Outcome, Context);
    });
    Objective->OnQuestObjectiveTriggerSatisfied.AddWeakLambda(this, [this, WeakStep](const FQuestObjectiveTriggerContext& Context)
    {
        if (const UQuestStep* Reporting = WeakStep.Get()) HandleOnNodeTriggerSatisfied(Reporting, Context);
    });

    // The gate asks before the objective counts anything. With the Step gone there is nothing left to gate.
    Objective->ProgressGate.BindWeakLambda(this, [this, WeakStep](const EQuestProgressRequest Request, const FQuestObjectiveTriggerContext& Context)
    {
        const UQuestStep* Asking = WeakStep.Get();
        return !Asking || AllowStepProgress(Asking, Request, Context);
    });

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ListenToObjective: listening to '%s' for '%s'"), *Objective->GetName(), *NameForLog(Step));
}

void UQuestManagerSubsystem::StopListeningToObjective(UQuestObjective* Objective)
{
    if (!Objective) return;

    Objective->OnQuestObjectiveComplete.RemoveAll(this);
    Objective->OnQuestObjectiveProgress.RemoveAll(this);
    Objective->OnQuestObjectiveRefused.RemoveAll(this);
    Objective->OnQuestObjectiveTriggerDeactivation.RemoveAll(this);
    Objective->OnQuestObjectiveTriggerSatisfied.RemoveAll(this);

    // The progress gate stays bound. A subscriber to PROGRESS REFUSED can end the Step, and the Step then lets go of the objective
    // while that delegate is still answering. A released objective stops asking anyway.
}


/*------------------------------------------------------------------------------------------------------------------
 * Deferred Completion
 *----------------------------------------------------------------------------------------------------------------*/

void UQuestManagerSubsystem::DeferChainToNextNodes(const FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion)
{
    DropDeferredCompletion(QuestTag);   // the newest completion wins, and the prerequisites are listened to once
    DeferredCompletions.Add(QuestTag, Completion);

    // Both directions. Under a NOT, a fact going AWAY is what meets the prerequisite, so this hears a fact being removed too.
    // A completion held by the block alone has no leaves, subscribes to nothing, and is woken by HandleClearBlockRequest instead.
    TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>& Handles = DeferredCompletionPrereqHandles.FindOrAdd(QuestTag);
    if (const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName()))
    {
        FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
            Node->PrerequisiteExpression,
            this,
            &UQuestManagerSubsystem::OnDeferredCompletionPrereqAdded,
            &UQuestManagerSubsystem::OnDeferredCompletionPrereqRemoved,
            &UQuestManagerSubsystem::OnDeferredCompletionPrereqResolutionRecorded,
            &UQuestManagerSubsystem::OnDeferredCompletionPrereqEntryRecorded,
            Handles);
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("DeferChainToNextNodes: '%s' outcome='%s' path='%s' source=%s - subscribed to %d prereq channel(s)"),
        *QuestTag.ToString(),
        *Completion.OutcomeTag.ToString(),
        *Completion.PathIdentity.ToString(),
        Completion.Source == EQuestResolutionSource::External ? TEXT("External") : TEXT("Graph"),
        Handles.Num());
}

void UQuestManagerSubsystem::DropDeferredCompletion(const FGameplayTag StepTag)
{
    if (TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>* Handles = DeferredCompletionPrereqHandles.Find(StepTag))
    {
        FPrereqLeafSubscription::UnsubscribeAll(QuestSignalSubsystem, *Handles);
        DeferredCompletionPrereqHandles.Remove(StepTag);
    }
    DeferredCompletions.Remove(StepTag);
}

void UQuestManagerSubsystem::OnDeferredCompletionPrereqAdded(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event)
{
    TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::OnDeferredCompletionPrereqRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event)
{
    TryFireAllDeferredCompletions();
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
    // Try every deferred step: the event that just fired (a fact arrival or a resolution recording) could
    // satisfy any of them; per-step Evaluate inside TryFireDeferredCompletion makes the determination.
    TArray<FGameplayTag> StepTags;
    DeferredCompletions.GetKeys(StepTags);
    for (const FGameplayTag& StepTag : StepTags)
    {
        TryFireDeferredCompletion(StepTag);
    }
}

const TCHAR* UQuestManagerSubsystem::GetCompletionHoldReason(const FGameplayTag QuestTag) const
{
    // *** BLOCKED MEANS NO PROGRESS, COMPLETION INCLUDED. *** A Blocked Step's objective is refused before it can complete
    // (AllowStepProgress), and so is Resolve Quest, so this is about a completion that was already accepted: one that was waiting
    // on prerequisites when the quest was Blocked, or a Quest whose exit was reached. Whatever asked for it won't ask again, so it
    // waits out the block too. Checked first so the log names the block, which only ClearBlocked lifts, rather than a prerequisite
    // that may already be met.
    if (FQuestLifecycleQuery::IsBlocked(WorldState, QuestTag)) return TEXT("it is Blocked");

    // A Step's prerequisites hold its completion for as long as it runs. A Quest's only decide whether it starts, so once it has
    // started they hold nothing. A questline that was started on its own has no node, and no prerequisites.
    const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    if (!Node || (!Node->IsStepNode() && !FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag))) return nullptr;

    return GetPrerequisiteHoldReason(*Node);
}

const TCHAR* UQuestManagerSubsystem::GetPrerequisiteHoldReason(const UQuestNodeBase& Node) const
{
    if (Node.PrerequisiteExpression.IsAlways()) return nullptr;

    // Hold-aware: the plain Evaluate reads a held source's leaf as satisfied, which would release a completion a hold is
    // keeping. Indeterminate means a leaf's source is held, so this quest's chain waits with it.
    const auto IsSourceHeld = [this](FGameplayTag Source) { return IsQuestAdvancementHeld(Source); };
    switch (Node.PrerequisiteExpression.EvaluateWithHolds(WorldState, QuestStateSubsystem, IsSourceHeld))
    {
    case EPrereqTriState::Satisfied:     return nullptr;
    case EPrereqTriState::Indeterminate: return TEXT("prerequisites held for advancement");
    default:                             return TEXT("prerequisites unmet");
    }
}

void UQuestManagerSubsystem::TryFireDeferredCompletion(FGameplayTag QuestTag)
{
    // *** CHECK THE ENTRY FIRST. *** TryFireAllDeferredCompletions walks a snapshot of the held completions, and firing one can
    // deactivate or resolve another quest, which drops that quest's held completion. Without this check the walk still reaches
    // it, finds nothing to copy, and runs ChainToNextNodes with an empty outcome for a quest that already ended.
    if (!DeferredCompletions.Contains(QuestTag)) return;

    // The same question that was asked when it was held. A leaf change, a released hold, or a cleared block wakes every held completion,
    // so most wakes end here with this one still held.
    if (const TCHAR* HoldReason = GetCompletionHoldReason(QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("TryFireDeferredCompletion: '%s' - still holding: %s"), *QuestTag.ToString(), HoldReason);
        return;
    }

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("TryFireDeferredCompletion: '%s' - nothing holds it now, resuming chain"), *QuestTag.ToString());

    const FQuestDeferredCompletion Completion = DeferredCompletions.FindChecked(QuestTag);
    DropDeferredCompletion(QuestTag);

    if (Completion.Source == EQuestResolutionSource::External)
    {
        CompleteFromOutside(QuestTag, Completion.OutcomeTag, Completion.CallerParams, false);   // a forced one never waits
        return;
    }

    // The event ID is minted now, not when the objective finished, because now is when the player sees the Step complete.
    CompleteNow(QuestTag, Completion, StartsAndEndingsSoFar);
}

void UQuestManagerSubsystem::HandleGiverRegisteredEvent(FGameplayTag Channel, const FQuestGiverRegisteredEvent& Event)
{
    const FGameplayTag QuestTag = Event.GetQuestTag();
    if (!QuestTag.IsValid()) return;

    RegisteredGiverQuestTags.Add(QuestTag);
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("UQuestManagerSubsystem::HandleGiverRegisteredEvent : giver registered for '%s'"), *QuestTag.ToString());

    if (FQuestLifecycleQuery::IsLive(WorldState, QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("UQuestManagerSubsystem::HandleGiverRegisteredEvent : giver for '%s' registered after the quest was already Live - gate not applied. Placed givers gate correctly via their InitializeComponent declaration; this is a runtime-spawned or late-streamed giver, which can't be gated retroactively."),
            *QuestTag.ToString());
    }
}

void UQuestManagerSubsystem::HandleNodeDeactivationRequest(FGameplayTag Channel, const FQuestDeactivateRequestEvent& Event)
{
    // Resolve input to canonical so SetQuestDeactivated's IsActiveLifecycle / fact-write paths target the
    // perspective state facts were actually written under. BP callers (DeactivateQuest helper) may pass any
    // perspective form; state lives at the canonical ContextualTag of the underlying instance. A linked questline's own tag stands for
    // its placement.
    const FGameplayTag CanonicalTag = ResolvePlacedQuestline(ResolveSingleCanonicalForMutation(Event.GetQuestTag()));
    if (CanonicalTag.IsValid()) SetQuestDeactivated(CanonicalTag, Event.Source, Event.Context, Event.bDeactivateInnerGraphs);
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
    if (FQuestLifecycleQuery::IsLive(WorldState, QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestLive: '%s' already live, skipping (convergence)"), *QuestTag.ToString());
        return;
    }

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestLive: '%s'"), *QuestTag.ToString());
    const FScopedFactChanges Together(WorldState);
    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Live);
    MarkQuestStarted(QuestTag);

    // Ancestor walk for Steps. Containers' Live state is derived from inner Step state, so a Step
    // transitioning to Live propagates upward: each ancestor container re-derives its Live fact based on whether
    // any of its inner Steps is now Live. Innermost-first ordering means the immediate parent derives first;
    // outer ancestors derive against the now-up-to-date inner state. Non-Step callers (containers passed in by
    // misuse, future node kinds) skip the walk - there's no ancestor chain to traverse for them.
    if (const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName()))
    {
        if (Node->IsStepNode())
        {
            DeriveAllAncestorContainersForStep(Cast<UQuestStep>(Node));
        }
    }
}

void UQuestManagerSubsystem::DeriveContainerLive(FGameplayTag ContainerTag)
{
    if (!WorldState || !ContainerTag.IsValid()) return;

    const UQuest* Container = Cast<UQuest>(LoadedNodeInstances.FindRef(ContainerTag.GetTagName()));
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
    bool bAnyInnerLive = false;
    for (const FGameplayTag& InnerStepTag : Container->GetInnerStepTags())
    {
        const FGameplayTag CanonicalInner = ResolveToCanonicalTag(InnerStepTag);
        if (FQuestLifecycleQuery::HasActiveLifecycle(WorldState, CanonicalInner))
        {
            bAnyInnerLive = true;
            break;
        }
    }

    const FGameplayTag ContainerLiveFact = FQuestTagComposer::ResolveStateFactTag(ContainerTag, EQuestStateLeaf::Live);
    if (!ContainerLiveFact.IsValid()) return;

    const bool bCurrentlyLive = FQuestLifecycleQuery::IsLive(WorldState, ContainerTag);
    if (bAnyInnerLive && !bCurrentlyLive)
    {
        // Across perspectives, like every other lifecycle write: a container queried through an alias spelling must
        // read Live the same as through its canonical, or observers bound on that perspective never see it start.
        // Deactivated can be left from before: a Step inside was started by itself, or by the Quest's own Deactivated output.
        if (FQuestLifecycleQuery::IsDeactivated(WorldState, ContainerTag)) RemoveStateFactAcrossPerspectives(ContainerTag, EQuestStateLeaf::Deactivated);
        AddStateFactAcrossPerspectives(ContainerTag, EQuestStateLeaf::Live);
        MarkQuestStarted(ContainerTag);
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("DeriveContainerLive: '%s' → Live (inner Step now active)"), *ContainerTag.ToString());
    }
    else if (!bAnyInnerLive && bCurrentlyLive)
    {
        RemoveStateFactAcrossPerspectives(ContainerTag, EQuestStateLeaf::Live);
        // The record's HandledEvents is intentionally NOT cleared here. Under multi-tag fanout, a single logical gameplay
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
    const UQuestlineGraph* Graph = LiveGraphsByIdentity.FindRef(IdentityTag).Get();
    if (!Graph) return;

    bool bAnyStepLive = false;
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Compiled : Graph->GetCompiledNodes())
    {
        const UQuestNodeBase* Node = Compiled.Value;
        if (!Node || !Node->IsStepNode()) continue;

        if (FQuestLifecycleQuery::HasActiveLifecycle(WorldState, ResolveToCanonicalTag(Node->GetContextualTag())))
        {
            bAnyStepLive = true;
            break;
        }
    }

    const bool bCurrentlyLive = FQuestLifecycleQuery::IsLive(WorldState, IdentityTag);
    if (bAnyStepLive && !bCurrentlyLive)
    {
        if (FQuestLifecycleQuery::IsDeactivated(WorldState, IdentityTag)) RemoveStateFactAcrossPerspectives(IdentityTag, EQuestStateLeaf::Deactivated);
        AddStateFactAcrossPerspectives(IdentityTag, EQuestStateLeaf::Live);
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

void UQuestManagerSubsystem::DeriveAllAncestorContainersForStep(const UQuestStep* Step)
{
    if (!Step) return;

    const FScopedFactChanges Together(WorldState);

    // Pass 1: own-compile-perspective ancestors. The canonical Step's compile data covers wrappers in the
    // asset that registered this instance first.
    for (const FGameplayTag& AncestorTag : Step->GetAncestorContainerTags())
    {
        DeriveContainerLive(AncestorTag);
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
            }
            PrefixTag = PrefixTag.RequestDirectParent();
        }
    }
}

void UQuestManagerSubsystem::WriteCompleted(const FGameplayTag QuestTag, const UQuestNodeBase* Node, const FName PathIdentity, const FOriginatingEventID& OriginatingEventID)
{
    if (!WorldState || !QuestTag.IsValid()) return;

    // Only Steps own a direct Live fact, so only Steps clear it here. For containers, Live is derived from inner
    // Step state by DeriveContainerLive; the container's Live transitions to false naturally when the last inner Step
    // transitions out of Live, whether that Step completed or was deactivated. Skipping the RemoveFact here for containers
    // also gives loopable wrappers correct semantics - the wrapper stays Live
    // across loop iterations as long as inner Steps remain Live, instead of flickering false on each outer outcome's chain
    // processing.
    const FScopedFactChanges Together(WorldState);
    const bool bIsContainer = Node && Node->IsContainerNode();

    // Before the ancestor walk below, which counts an offered Step as active. After it, an offered Step that completed without
    // being given would leave its containers and its questline Live.
    RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::PendingGiver);
    UnfinishedRuns.Remove(QuestTag);

    if (!bIsContainer)
    {
        RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Live);

        // Step's Live just transitioned out, so its ancestor containers re-derive their Live state. Containers
        // skip this branch (they don't own a Live fact directly; their Live tracks inner Step state via the Step-side
        // ancestor walks). Wrappers being resolved as part of chain boundary processing route through this method but
        // with bIsContainer=true and don't trigger derivation.
        if (Node && Node->IsStepNode())
        {
            DeriveAllAncestorContainersForStep(Cast<UQuestStep>(Node));
        }
    }

    // Unguarded, because a quest can complete more than once, and the fact's count says how many times it has. The history that goes with
    // it is recorded next (DoComplete).
    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Completed);

    // The blanket path-fact-to-WorldState write was removed in the Outcome/Path data-layer migration - the
    // resolution registry (UQuestStateSubsystem, Layer 2 below) is the canonical, append-only source of truth for
    // outcome/path queries (HasResolvedWith / HasResolvedAtPath), and subscribers watch FQuestResolutionRecorded-
    // Event on the ContextualTag channel (see RegisterEnablementWatch / DeferChainToNextNodes).
    //
    // Re-introduced NARROWLY here as the per-run resettable mirror: when the resolving node is resettable-replay
    // scoped, project this path resolution to a clearable WorldState fact - the same MakeNodePathFact tag pin-wired
    // prereqs carry - so a replay reset can clear it and the gate re-gates honestly. The registry record is never
    // touched by a reset; only this projection is. Non-resettable nodes keep the registry-only behavior.
    if (Node && Node->IsResettableReplay() && !PathIdentity.IsNone())
    {
        AddPathFactAcrossPerspectives(QuestTag, PathIdentity, OriginatingEventID);
    }
}

void UQuestManagerSubsystem::SetQuestPendingGiver(FGameplayTag QuestTag)
{
    if (!WorldState || !QuestTag.IsValid()) return;

    // Idempotency guard at canonical perspective, symmetric with SetQuestLive / SetQuestBlocked /
    // SetQuestDeactivated. The ActivateNodeByTag short-circuit already intercepts a second cascade arriving
    // while PendingGiver is asserted, so this is belt-and-braces; keeping the Set* methods uniformly idempotent
    // means any future caller reaching here can't accidentally bump the ref-count past 1 on a state that's
    // semantically a boolean.
    if (FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestPendingGiver: '%s' already pending, skipping"), *QuestTag.ToString());
        return;
    }

    const FScopedFactChanges Together(WorldState);
    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::PendingGiver);
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestPendingGiver: '%s'"), *QuestTag.ToString());

    // Ancestor walk for Steps. Container Live derives off any-inner-step-active (Live or PendingGiver), so a Step
    // entering PendingGiver propagates upward: each ancestor container re-derives its Live fact based on whether
    // any inner Step is now active. Mirrors SetQuestLive's pattern. Without this walk, a giver-gated inner Step's
    // ancestor containers stay incorrectly inactive in debug surfaces (halos, prereq examiner) until a Step
    // transitions all the way to Live. Containers don't reach here themselves; they don't own a PendingGiver fact.
    if (const UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName()))
    {
        if (Node->IsStepNode())
        {
            DeriveAllAncestorContainersForStep(Cast<UQuestStep>(Node));
        }
    }
}

void UQuestManagerSubsystem::ClearQuestPendingGiver(FGameplayTag QuestTag)
{
    if (WorldState && QuestTag.IsValid())
    {
        RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::PendingGiver);
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ClearQuestPendingGiver: '%s'"), *QuestTag.ToString());
    }
}

bool UQuestManagerSubsystem::HoldExitWhileBlocked(const FGameplayTag QuestTag, const FGameplayTag OutcomeTag, const FQuestObjectiveActivationParams& Forward)
{
    if (!FQuestLifecycleQuery::IsBlocked(WorldState, QuestTag)) return false;

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("HoldExitWhileBlocked: '%s' reached an exit with outcome='%s' while Blocked - it completes once the block is cleared"),
        *QuestTag.ToString(), *OutcomeTag.ToString());

    FQuestDeferredCompletion Completion;
    Completion.OutcomeTag = OutcomeTag;
    Completion.PathIdentity = OutcomeTag.GetTagName();
    Completion.CallerParams = Forward;
    DeferChainToNextNodes(QuestTag, Completion);
    return true;
}

void UQuestManagerSubsystem::FireWrapperBoundaryCompletion(const UQuestNodeBase* WrapperNode, const FGameplayTag WrapperTag, const FGameplayTag OutcomeTag, const FOriginatingEventID& OriginatingEventID, const FQuestObjectiveActivationParams& InheritedForward)
{
    if (WrapperNode)
    {
        // An objective's cleanup can reach one of the Quest's exits while the Quest is being ended. Whatever is ending it decides
        // how it ends, so the exit doesn't complete it.
        if (EndingNodes.Contains(WrapperNode))
        {
            UE_LOG(LogSimpleQuestActivation, Log,
                TEXT("FireWrapperBoundaryCompletion: '%s' outcome='%s' ignored - the Quest is being ended, and whatever is ending it decides how."),
                *WrapperTag.ToString(), *OutcomeTag.ToString());
            return;
        }
        if (HoldExitWhileBlocked(WrapperNode->GetContextualTag(), OutcomeTag, InheritedForward)) return;

        // Event-keyed dedupe gate: a single gameplay event (Step resolution → cascade → wrapper completion)
        // can reach the same wrapper through multiple paths under multi-tag fanout - e.g., both this
        // context's Listener and another context's Listener forwarding their BoundaryCompletions to this
        // wrapper after their respective Setters publish on the shared GroupTag channel. Without this gate,
        // the wrapper resolves once per arriving cascade, doubling (or N-tupling) records for one logical event.
        // With the gate, the second arrival with a matching event ID is recognized as already-handled and
        // skipped; loops that re-resolve at a later moment (different timestamp) or multi-resolution within
        // a single Live phase from a different originating Step (different authored GUID) produce distinct
        // event IDs and proceed normally. Invalid event IDs (default-constructed, when no completion led here) skip
        // the dedupe logic entirely so non-cascade paths aren't filtered.
        if (WrapperNode->IsA<UQuest>() && OriginatingEventID.IsValid())
        {
            // On this game's record of the Quest: the Quest itself is shared with every other game that runs the questline.
            TArray<FOriginatingEventID>& Answered = RecordOf(*WrapperNode).HandledEvents;
            if (Answered.Contains(OriginatingEventID))
            {
                UE_LOG(LogSimpleQuestActivation, Verbose,
                    TEXT("FireWrapperBoundaryCompletion: skipping '%s' outcome='%s' - already resolved by event guid=%s ts=%.3f"),
                    *WrapperTag.ToString(), *OutcomeTag.ToString(),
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
            Answered.RemoveAll([&OriginatingEventID](const FOriginatingEventID& Earlier)
            {
                return Earlier.ResolutionTimestamp < OriginatingEventID.ResolutionTimestamp;
            });
            Answered.Add(OriginatingEventID);
        }

        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("FireWrapperBoundaryCompletion: routing '%s' outcome='%s' through wrapper's ChainToNextNodes (eventGuid=%s)"),
            *WrapperTag.ToString(), *OutcomeTag.ToString(),
            *OriginatingEventID.AuthoredNodeGuid.ToString(EGuidFormats::Short));
        ChainToNextNodes(WrapperNode, OutcomeTag, OutcomeTag.GetTagName(), OriginatingEventID, InheritedForward);
    }
    else
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("FireWrapperBoundaryCompletion: wrapper '%s' instance not loaded - recording the outcome and nothing else"),
            *WrapperTag.ToString());
        FQuestToDo Item(EQuestToDoKind::Complete, nullptr, StartsAndEndingsSoFar);
        Item.Tag = WrapperTag;
        Item.EventID = OriginatingEventID;
        Item.Completion.OutcomeTag = OutcomeTag;
        Item.bSaysNothing = true;
        WorkThrough({ Item });
    }
}

void UQuestManagerSubsystem::RegisterEnablementWatch(FGameplayTag QuestTag, FName NodeTagName, const FPrerequisiteExpression& Expr,
    bool bInitialSatisfied, bool bInitialEnabled)
{
    if (!QuestSignalSubsystem) return;

    FEnablementWatch& Watch = EnablementWatches.FindOrAdd(QuestTag);
    Watch.NodeTagName = NodeTagName;
    Watch.bLastKnownSatisfied = bInitialSatisfied;
    Watch.bLastKnownEnabled = bInitialEnabled;

    TMap<FGameplayTag, FPrereqLeafSubscription::FPrereqLeafHandles>& Handles = EnablementWatchHandles.FindOrAdd(QuestTag);
    FPrereqLeafSubscription::SubscribeLeavesForReevaluation(
        Expr,
        this,
        &UQuestManagerSubsystem::OnEnablementLeafFactAdded,
        &UQuestManagerSubsystem::OnEnablementLeafFactRemoved,
        &UQuestManagerSubsystem::OnEnablementLeafResolutionRecorded,
        &UQuestManagerSubsystem::OnEnablementLeafEntryRecorded,
        Handles);

    UE_LOG(LogSimpleQuestSubscription, Verbose, TEXT("RegisterEnablementWatch: '%s' subscribed to %d channel(s), initial satisfied=%d enabled=%d"),
        *QuestTag.ToString(),
        Handles.Num(),
        bInitialSatisfied ? 1 : 0,
        bInitialEnabled ? 1 : 0);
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
    // Iterate every active watch; each re-evaluation is cheap and avoids needing an inverse channel-to-watch
    // map. Called from all three OnEnablementLeaf*** handlers (FactAdded / FactRemoved / ResolutionRecorded).
    TArray<FGameplayTag> Keys;
    EnablementWatches.GetKeys(Keys);
    for (const FGameplayTag& QuestTag : Keys)
    {
        ReevaluateEnablementWatch(QuestTag);
    }
}

void UQuestManagerSubsystem::ReevaluateEnablementWatch(FGameplayTag QuestTag)
{
    FEnablementWatch* Watch = EnablementWatches.Find(QuestTag);
    if (!Watch) return;

    // Only a quest that is waiting for its giver or running has anything to report. An ending one loses that state a moment
    // before its watch is cleared, and the facts written in between can land here.
    if (!FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag)) return;

    const UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(Watch->NodeTagName);
    if (!Instance) return;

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

    if (!QuestSignalSubsystem) return;

    // The prerequisites flipped, for an offer and a running Step alike. This goes out ahead of ENABLED and DISABLED, so
    // subscribers hear the cause before its effect.
    if (NewStatus.bSatisfied != Watch->bLastKnownSatisfied)
    {
        Watch->bLastKnownSatisfied = NewStatus.bSatisfied;

        UE_LOG(LogSimpleQuestSubscription, Log, TEXT("ReevaluateEnablementWatch: '%s' - prereqs %s, publishing PrereqStatusFlipped"),
            *QuestTag.ToString(),
            NewStatus.bSatisfied ? TEXT("now satisfied") : TEXT("no longer satisfied"));
        {
            // ENABLED or DISABLED can still be to come.
            FQuestToDo Rest(EQuestToDoKind::TellPrerequisites, Instance, StartsAndEndingsSoFar);
            Rest.Tag = QuestTag;
            const FScopedQuestToDo Remember(this, Rest);
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestPrereqStatusFlippedEvent(QuestTag,
                AssembleEventContext(Instance, FQuestObjectiveTriggerContext()), NewStatus));
        }

        // A subscriber may have given, blocked, or ended the quest on the spot, or flipped the prerequisites back. Any of those
        // can remove the watch or replace it, so find it again and ask everything below afresh.
        Watch = EnablementWatches.Find(QuestTag);
        if (!Watch) return;
    }

    // ENABLED and DISABLED say whether a give would succeed, so they are only for a quest waiting for its giver. A running Step
    // stops here.
    if (!FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag)) return;

    const bool bEnabled = FQuestLifecycleQuery::IsEnabled(WorldState, QuestStateSubsystem, QuestTag);
    if (bEnabled == Watch->bLastKnownEnabled) return;  // no transition

    Watch->bLastKnownEnabled = bEnabled;
    FQuestEventPayload Context = AssembleEventContext(Instance, FQuestObjectiveTriggerContext());

    if (bEnabled)
    {
        UE_LOG(LogSimpleQuestSubscription, Log, TEXT("ReevaluateEnablementWatch: '%s' - prereqs satisfied and not Blocked, publishing Enabled"),
            *QuestTag.ToString());
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestEnabledEvent(QuestTag, Context));
    }
    else
    {
        UE_LOG(LogSimpleQuestSubscription, Log, TEXT("ReevaluateEnablementWatch: '%s' - %s, publishing Disabled"),
            *QuestTag.ToString(),
            FQuestLifecycleQuery::IsBlocked(WorldState, QuestTag) ? TEXT("Blocked") : TEXT("prereqs no longer satisfied"));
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

    // Clear the cached prereq status with it. The quest was given or has ended, and a Step that was just given caches a fresh
    // one as it starts (HandleOnNodeStarted).
    if (UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr)
    {
        StateSubsystem->ClearQuestPrereqStatus(QuestTag);
    }
}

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
#include "Quests/Quest.h"
#include "Quests/QuestlineGraph.h"
#include "Quests/QuestNodeBase.h"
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

        for (auto& Pair : DeactivationSubscriptionHandles)
        {
            QuestSignalSubsystem->UnsubscribeMessage(Pair.Key, Pair.Value);
        }
        DeactivationSubscriptionHandles.Reset();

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

    TObjectPtr<UQuestNodeBase>* NodePtr = LoadedNodeInstances.Find(Channel.GetTagName());
    if (!NodePtr) return;

    UQuestStep* Step = Cast<UQuestStep>(*NodePtr);
    if (!Step || !Step->GetLiveObjective() || Step->GetLiveObjective()->HasCompleted()) return;

    // Build the trigger context - the gate echoes it on a refusal, and the objective gets it otherwise.
    FQuestObjectiveTriggerContext Context;
    Context.TriggeredActor = Cast<AActor>(Event->TriggeredActor);
    Context.Instigator = Cast<AActor>(Event->Instigator);
    Context.CustomData = Event->CustomData;
    Context.CustomTag = Event->CustomTag;
    Context.OriginatingTriggerComponent = Event->OriginatingTriggerComponent;

    if (!AllowStepProgress(Step, EQuestProgressRequest::Input, Context)) return;

    Step->GetLiveObjective()->DispatchTryCompleteObjective(Context);
}

bool UQuestManagerSubsystem::AllowStepProgress(UQuestStep* Step, const EQuestProgressRequest Request, const FQuestObjectiveTriggerContext& Context)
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
    // prerequisites once, but they can stop holding while the Step runs.
    if (Request != EQuestProgressRequest::Input
        || Step->GetPrerequisiteGateMode() != EPrerequisiteGateMode::GatesProgression
        || Step->PrerequisiteExpression.IsAlways())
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

    // Register this graph under its identity tag so questline-level reward delivery (PublishGraphResolutions) can resolve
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
    TMap<FName, TArray<FName>> AliasFNamesByContextual;
    for (const FQuestCompiledNodeAlias& Alias : Graph->GetCompiledNodeAliases())
    {
        AliasFNamesByContextual.FindOrAdd(Alias.ContextualFName).Add(Alias.AliasFName);
    }

    int32 NewlyRegistered = 0;
    int32 SkippedAlreadyRegistered = 0;
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        if (UQuestNodeBase* Instance = Pair.Value)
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
            const bool bIsUtilityKey = Pair.Key.ToString().StartsWith(TEXT("Util_"));

            // Compiled node instances live on the UQuestlineGraph asset and persist across PIE sessions. Wipe any
            // state the prior session left on them - subscription handles to a dead SignalSubsystem, deferred
            // contextual tags, activation scratch, completion snapshots - so this session starts clean.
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
            Instance->RegisterWithGameInstance(GetGameInstance());
            Instance->OnRegisteredWithManager();
            Instance->OnNodeCompleted.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeCompleted);
            Instance->OnNodeStarted.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeStarted);
            Instance->OnNodeActivationRefused.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeActivationRefused);
            Instance->OnNodeForwardActivated.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeForwardActivated);
            const FGameplayTag ResolvedTag = Instance->GetContextualTag();
            if (ResolvedTag.IsValid() && QuestSignalSubsystem)
            {
                // ONE SUBSCRIPTION PER CONTEXTUAL TAG. The handle map is keyed by tag, so a second subscribe on the same
                // tag would overwrite the stored handle and orphan the first on the bus - still delivering, with nothing
                // left holding the handle Deinitialize needs to reach it. Whether one tag can arrive here twice depends
                // on how LoadedNodeInstances is keyed, and the two comments describing that (this function's, and
                // ActivateNodeByTag's) currently disagree - so name the collision rather than assume it can't happen.
                if (DeactivationSubscriptionHandles.Contains(ResolvedTag))
                {
                    UE_LOG(LogSimpleQuestActivation, Warning,
                        TEXT("ActivateQuestlineGraph: '%s' already holds a deactivation subscription; instance '%s' in graph '%s' would "
                             "orphan it. Skipping the duplicate subscribe - investigate why two instances share this ContextualTag."),
                        *ResolvedTag.ToString(), *Instance->GetName(), *Graph->GetName());
                }
                else
                {
                    // *** EXACT CHANNEL ONLY. *** The default Descendants routing would also deliver every INNER node's
                    // deactivation to this subscription, because an inner Step's tag is a descendant of its container's.
                    // The handler resolves its node from the delivered channel, so those extra deliveries don't do
                    // container work - they redo the STEP's work, activating NextNodesOnDeactivation once per ancestor
                    // container. A node's own deactivation still publishes on its own tag, so container behavior is
                    // unaffected. This is the case ESignalRoutingMode::ExactMatch was added for.
                    FDelegateHandle Handle = QuestSignalSubsystem->SubscribeMessage<FQuestDeactivatedEvent>(ResolvedTag, this, &UQuestManagerSubsystem::HandleNodeDeactivatedEvent, FSignalRoutingDefaults::ExactOnly);
                    DeactivationSubscriptionHandles.Add(ResolvedTag, Handle);
                }
            }
            if (UQuestStep* Step = Cast<UQuestStep>(Instance))
            {
                Step->OnNodeProgress.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeProgress);
                Step->OnNodeRefused.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeRefused);
                Step->OnNodeProgressRequested.BindUObject(this, &UQuestManagerSubsystem::AllowStepProgress);
                Step->OnNodeTriggerDeactivation.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeTriggerDeactivation);
                Step->OnNodeTriggerSatisfied.BindDynamic(this, &UQuestManagerSubsystem::HandleOnNodeTriggerSatisfied);
                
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

FGameplayTag UQuestManagerSubsystem::ResolveSingleCanonicalForMutation(FGameplayTag InputTag) const
{
    if (!InputTag.IsValid() || !QuestStateSubsystem) return FGameplayTag();

    const TArray<FGameplayTag> Canonicals = QuestStateSubsystem->ResolveCanonicalTags(InputTag);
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

    const FGameplayTag CanonicalFact = FQuestTagComposer::ResolveStateFactTag(CanonicalTag, Leaf);
    if (CanonicalFact.IsValid()) WorldState->AddFact(CanonicalFact);

    if (UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()))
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
        // COMPLETED IS EXCLUDED: PublishGraphResolutions already writes it at the inner identity when the questline's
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

    const FGameplayTag CanonicalFact = FQuestTagComposer::ResolveStateFactTag(CanonicalTag, Leaf);
    if (CanonicalFact.IsValid()) WorldState->RemoveFact(CanonicalFact);

    if (UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()))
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

    const FGameplayTag CanonicalFact = FQuestTagComposer::ResolvePathFactTag(CanonicalTag, PathIdentity);
    if (CanonicalFact.IsValid())
    {
        if (StateSubsystem) StateSubsystem->ClearPathFactWriteEventID(CanonicalFact);
        WorldState->ClearFact(CanonicalFact);
    }

    if (UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName()))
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
    TSet<FName> ClearedPaths;
    for (const FQuestResolutionEntry& Entry : Registry->GetResolutionHistory(QuestTag))
    {
        if (!Entry.PathIdentity.IsNone() && !ClearedPaths.Contains(Entry.PathIdentity))
        {
            ClearPathFactAcrossPerspectives(QuestTag, Entry.PathIdentity);
            ClearedPaths.Add(Entry.PathIdentity);
        }
    }
}

TArray<UQuestNodeBase*> UQuestManagerSubsystem::GatherRegisteredNodes(const UQuestlineGraph* Graph) const
{
    TArray<UQuestNodeBase*> Registered;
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

TArray<UQuestNodeBase*> UQuestManagerSubsystem::GatherNodesInside(const FGameplayTag ContainerTag) const
{
    // A utility node has no tag of its own, but the compiler ends its key with where it is: Util_<id>__<path>.
    const FString ContainerPath = ContainerTag.ToString().RightChop(FQuestTagComposer::IdentityNamespace.Len());

    TArray<UQuestNodeBase*> Inside;
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        UQuestNodeBase* Node = Pair.Value.Get();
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

TArray<UQuestNodeBase*> UQuestManagerSubsystem::GatherEverythingInside(const FGameplayTag QuestTag) const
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

    const TArray<UQuestNodeBase*> Instances = GatherRegisteredNodes(Graph);
    if (Instances.IsEmpty())
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("EndQuestlineRun: '%s' was never registered this session - there is no run to end."),
            *Graph->GetName());
        return;
    }

    const FGameplayTag IdentityTag = Graph->GetIdentityTag();
    TArray<FGameplayTag> IdentityTags;
    if (IdentityTag.IsValid()) IdentityTags.Add(IdentityTag);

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
    TSet<UQuestNodeBase*> Unique;
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        if (Pair.Value) Unique.Add(Pair.Value.Get());
    }
    const TArray<UQuestNodeBase*> Instances = Unique.Array();

    TArray<FGameplayTag> IdentityTags;
    LiveGraphsByIdentity.GetKeys(IdentityTags);

    const TGuardValue<bool> ReplacingGuard(bReplacingState, true);
    const FQuestRunTeardownTally Tally = TearDownRun(Instances, IdentityTags, false);
    StateReplacedAt = ++EndingsSoFar;

    // Both can also name questlines that aren't loaded, which the teardown can't reach.
    UnfinishedRuns.Reset();
    StoredOutcomes.Reset();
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
    TSet<UQuestNodeBase*> Visited;
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        UQuestNodeBase* Node = Pair.Value;
        if (!Node || Visited.Contains(Node)) continue;
        Visited.Add(Node);
        Node->OnQuestStateReplaced();
    }
}

int32 UQuestManagerSubsystem::NoteEnded(const FGameplayTag QuestTag)
{
    const int32 Now = ++EndingsSoFar;
    if (UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName())) Node->EndedAt = Now;
    else QuestlineEndedAt.Add(QuestTag, Now);
    return Now;
}

bool UQuestManagerSubsystem::RunEndedSince(const int32 Since, const UQuestNodeBase* Node, const FGameplayTag QuestlineTag) const
{
    return (Node ? Node->RunEndedAt : QuestlineEndedAt.FindRef(QuestlineTag)) > Since;
}

void UQuestManagerSubsystem::EndLifecycles(const TArray<UQuestNodeBase*>& Instances, const TArray<FGameplayTag>& IdentityTags, const bool bPublish, FQuestRunTeardownTally& Tally)
{
    TSet<UQuestNodeBase*> RunInstances;
    for (UQuestNodeBase* Instance : Instances)
    {
        if (Instance) RunInstances.Add(Instance);
    }

    // *** NOTHING HERE STARTS AGAIN UNTIL ALL OF IT HAS ENDED. *** Objectives clean up and subscribers hear DEACTIVATED in the middle
    // of this, and either can complete a Step, activate one, or resolve a Quest. Whatever that started would outlive the run, so
    // ActivateNodeByTag, the exits, and Resolve Quest all check these two sets first.
    TSet<FGameplayTag> Questlines = EndingQuestlines;
    Questlines.Append(IdentityTags);
    for (const UQuestNodeBase* Instance : RunInstances) Questlines.Add(Instance->GetLinkedInnerIdentityTag());
    const TGuardValue<TSet<UQuestNodeBase*>> NodesGuard(EndingNodes, EndingNodes.Union(RunInstances));
    const TGuardValue<TSet<FGameplayTag>> QuestlinesGuard(EndingQuestlines, Questlines);

    // Anything still starting or completing further up the call stack finds out from these that its run is over.
    const int32 Now = ++EndingsSoFar;
    for (UQuestNodeBase* Instance : RunInstances)
    {
        Instance->EndedAt = Now;
        Instance->RunEndedAt = Now;
    }
    for (const FGameplayTag& IdentityTag : IdentityTags) QuestlineEndedAt.Add(IdentityTag, Now);

    // 1. PARKED ACTIVATIONS FIRST. Dropping or releasing a hold replays the whole parked queue, so an activation parked on this
    // content would otherwise be replayed into it after it has ended.
    Tally.DroppedParked = ParkedActivations.RemoveAll([this, &RunInstances](const FQuestParkedActivation& Parked)
    {
        return RunInstances.Contains(LoadedNodeInstances.FindRef(Parked.NodeTagName).Get());
    });

    // 2. SNAPSHOT WHAT IS ACTIVE BEFORE ANYTHING ENDS. A container's Live and a standalone questline's are derived from their
    // Steps, so they read inactive the moment the last Step goes - and would never be told the run ended. One that has started but
    // has nothing running inside it yet isn't Live either, and is told as well.
    TArray<FGameplayTag> ActiveSteps;
    TArray<FGameplayTag> ActiveDerived;
    for (UQuestNodeBase* Instance : RunInstances)
    {
        if (const UQuestStep* Step = Cast<UQuestStep>(Instance); Step && Step->GetLiveObjective()) ++Tally.ReleasedObjectives;

        // Now, not in step 4 with the rest: a Step ending below can be what meets this node's prerequisite, and it would start.
        if (Instance->CancelDeferredActivation()) ++Tally.DisarmedNodes;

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
    // a teardown: SetQuestDeactivated relays nothing and HandleNodeDeactivatedEvent fires no Deactivated output, while
    // observers still hear that the run ended.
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
            MarkQuestDeactivated(Tag, LoadedNodeInstances.FindRef(Tag.GetTagName()), EDeactivationSource::RunEnded, FQuestEventPayload());
        }
        ++Tally.EndedLifecycles;
    }

    // 4. EVERY INSTANCE, BOTH MODES: drop what the manager holds for it, then let the node end its own part - release a live
    // objective (its deactivation hook fires), disarm a deferred activation, clear per-run scratch.
    for (UQuestNodeBase* Instance : Instances)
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
        Instance->EndRun();
    }
    for (const FGameplayTag& IdentityTag : IdentityTags)
    {
        DropDeferredCompletion(IdentityTag);
        UnfinishedRuns.Remove(IdentityTag);
        StoredOutcomes.Remove(IdentityTag);
    }
}

UQuestManagerSubsystem::FQuestRunTeardownTally UQuestManagerSubsystem::TearDownRun(const TArray<UQuestNodeBase*>& Instances, const TArray<FGameplayTag>& IdentityTags, const bool bPublish)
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
    StateSubsystem->RegisterQuestTag(Canonical, true);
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
        if (bIsContainer)
        {
            StateSubsystem->RegisterContainerTag(AliasTag);
        }
        StateSubsystem->RegisterDisplayData(AliasTag, InDisplayName, InDescription, InDisplayData);
        StateSubsystem->RegisterOrderingKeys(AliasTag, Instance->NodeInfo.OrderBias, Instance->NodeInfo.AuthoredPosition, Instance->NodeInfo.AuthoredSubtreeEnd);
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
        if (QuestStateSubsystem) QuestStateSubsystem->RecordActivationRefusal(QuestlineTag, EQuestActivationBlocker::Blocked, QuestNow());
        if (QuestSignalSubsystem)
        {
            QuestSignalSubsystem->PublishMessage<FQuestActivationFailedEvent>(QuestlineTag,
                FQuestActivationFailedEvent(QuestlineTag, QuestlineTag.GetTagName(), EQuestActivationBlocker::Blocked, Payload));
        }
        return;
    }

    // Authored replay of a questline that has already run: clear the per-run mirrors on the asset identity before it
    // runs again so gates wired from it re-gate honestly. Inner nodes need no explicit walk - each resets itself as the
    // inward cascade reaches it, exactly as ActivateNodeByTag does. The append-only Started and Completed anchors are
    // never touched; only the clearable projection. ResetQuestRunState no-ops on a Live quest as a second guard.
    if (bAlreadyStarted && bAuthoredReplay)
    {
        ResetQuestRunState(QuestlineTag);
        UE_LOG(LogSimpleQuestActivation, Verbose,
            TEXT("[Resettable] ActivateQuestlineGraph: '%s' replaying - cleared run-state mirrors on the asset identity."),
            *Graph->GetName());
    }

    ActivatingGraphPaths.Add(GraphPath);
    ON_SCOPE_EXIT { ActivatingGraphPaths.Remove(GraphPath); };

    RegisterQuestlineGraph(Graph);
    if (QuestlineTag.IsValid()) UnfinishedRuns.Add(QuestlineTag);

    // A questline's start can be called off like a Quest's: see HandleOnNodeStarted.
    const int32 Since = EndingsSoFar;
    const auto CalledOff = [this, QuestlineTag, Since]() { return QuestlineEndedAt.FindRef(QuestlineTag) > Since; };

    // Asset-level activation publish on the questline's own tag channel. Symmetric with PublishGraphResolutions's
    // close-out publish. Payload carries the questline's identity + forwards Instigator / CustomData from the caller's
    // activation params so adopters can attribute "who started this questline." PrereqStatus is default-constructed:
    // asset-level activation doesn't have a prereq concept (gating lives on individual content nodes inside the graph).
    if (QuestSignalSubsystem)
    {
        if (QuestlineTag.IsValid())
        {
            // Asset-level ENTRY record - the registry twin of the Started anchor below. A questline started on its own is entered
            // exactly as a node is, at a time and by somebody, so "when was this questline entered" has an answer and a Leaf_Entry
            // prereq on a questline tag can be met. Written before anything is published, as a node's is: see HandleOnNodeStarted.
            //
            // *** THIS IS WHAT ORDERS SEPARATELY-STARTED QUESTLINES. *** FQuestOrdering reads its keys where two tags
            // DIVERGE, and for content in two different assets that point is the two asset identity tags - so an
            // identity with no row has no arrival to compare and falls through to its own name. QL_Shortcut sorted
            // above QuickStart.Chapter_9 on the 'L' in "QL_", whatever order the player actually saw.
            //
            // It also comes before the entry-tag loop below, so a questline's own arrival precedes its content's - which is
            // the causal truth and keeps the sequence monotonic down the hierarchy. A restore does not reach here
            // (PendingRestoreGraphs skips this whole function and the snapshot carries the rows), so there is no
            // double-record and the restored arrival is the original one.
            //
            // SourceQuestTag carries the launching node when a Start Questline node did it, and is invalid for an
            // external start - the same distinction it draws for nodes. ExternalAPI rather than InitialEntry or
            // ChainCascade: no entry tag fired and no outcome routed here. From the target graph's perspective the
            // start came from outside it, whichever side of the API boundary the caller sat on.
            const double EntryTime = QuestNow();
            if (QuestStateSubsystem)
            {
                QuestStateSubsystem->RecordEntry(
                    QuestlineTag,
                    Params.OriginTag,
                    FGameplayTag(),
                    EntryTime,
                    EQuestActivationProvenance::ExternalAPI,
                    Params,
                    NAME_None,
                    Params.OriginatingEventID);
            }

            FQuestEventPayload Payload;
            Payload.NodeInfo.QuestTag = QuestlineTag;
            Payload.Instigator = Params.Instigator;
            Payload.CustomData = Params.CustomData;
            QuestSignalSubsystem->PublishMessage<FQuestActivatedEvent>(
                QuestlineTag,
                FQuestActivatedEvent(QuestlineTag, Payload, FQuestPrereqStatus{}));
            if (StateReplacedAt > Since) return;   // the questline never started in the new state, so it can be started there

            // It started, even if a subscriber to ACTIVATED ended it, so a later Start Questline skips it like any other.
            MarkQuestStarted(QuestlineTag);

            // Asset-level Started publish - parallel to the Activated above. For asset-level, scope entry IS the
            // Live transition (assets don't go through a giver gate), so Activated and Started fire together
            // here. Adopters who bind to OnStarted on the questline tag (triggers, mission-active UI, etc.) get
            // the asset-level Live signal alongside subscribers bound to OnActivated.
            //
            // An outcome that Resolve Quest stored before the questline was started completes it below instead, and nothing in it runs.
            if (!CalledOff() && !StoredOutcomes.Contains(QuestlineTag))
            {
                QuestSignalSubsystem->PublishMessage<FQuestStartedEvent>(
                    QuestlineTag,
                    FQuestStartedEvent(QuestlineTag, Payload, nullptr));
            }
            if (StateReplacedAt > Since) return;

            if (!CalledOff())
            {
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
                }

                // Asset-level Live fact write - symmetric with PublishGraphResolutions's Completed fact write at
                // resolution. Persists past the transient publishes above so late subscribers reconstruct
                // Activated + Started via UQuestLifecycleObserver's catch-up. Uses AddStateFactAcrossPerspectives
                // (matching the close-out pattern) to handle alias forms; for top-level asset tags this is
                // effectively a single-tag write.
                AddStateFactAcrossPerspectives(QuestlineTag, EQuestStateLeaf::Live);
            }
            else
            {
                UE_LOG(LogSimpleQuestActivation, Log,
                    TEXT("ActivateQuestlineGraph: '%s' was ended while it was starting, so that start goes no further."), *QuestlineTag.ToString());
            }

            if (QuestStateSubsystem) QuestStateSubsystem->PublishEntryRecorded(QuestlineTag, Params.OriginTag, FGameplayTag(), EntryTime);

            FQuestDeferredCompletion Stored;
            if (StoredOutcomes.RemoveAndCopyValue(QuestlineTag, Stored))
            {
                CompleteFromOutside(QuestlineTag, Stored.OutcomeTag, Stored.CallerParams, Stored.bForced);
                return;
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
        Graph->GetEntryNodeTags().Num(),
        Params.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"),
        Params.Instigator.IsValid() ? *Params.Instigator->GetName() : TEXT("null"));

    for (const FName& EntryTagName : Graph->GetEntryNodeTags())
    {
        // Deactivate Quest stops the rest of the start, as it does for a Quest: see StartEntry in HandleOnNodeStarted.
        if (CalledOff() && !RunEndedSince(Since, LoadedNodeInstances.FindRef(EntryTagName))) continue;

        // Mirror of HandleActivationRequest / HandleGiveQuestEvent: stash Params on each entry Step's
        // PendingActivationContext before activation, so ActivateInternal merges them with the Step's authored
        // defaults. Empty Params stamps cleanly; ActivateInternal's additive merge preserves authored defaults
        // in that case. Container entry nodes don't carry an activation context themselves - Params propagates
        // to the first Step reached on the inward cascade.
        FollowWire(EntryTagName, Since, EQuestActivationProvenance::InitialEntry, [&Params](UQuestNodeBase& Dest)
        {
            if (Dest.IsStepNode()) Dest.PendingActivationContext.IncomingParams = Params;
        });
    }
}

void UQuestManagerSubsystem::RestoreQuestlineGraph(UQuestlineGraph* Graph)
{
    if (!Graph) return;

    RegisterQuestlineGraph(Graph);

    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;

    int32 RestoredCount = 0;
    int32 RearmedCount = 0;
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        UQuestNodeBase* Node = Pair.Value;
        if (!Node) continue;

        // Re-arm a prereq-deferred activation - keyed by QuestContentGuid so it covers TAG-LESS utility nodes (a Prereq
        // Gate defers with an invalid contextual tag) as well as content nodes. Restore the pending context, then replay
        // Activate: it re-evaluates the prereq against the restored facts and re-defers (or fires if already satisfied).
        // Activate takes the node's contextual tag - valid for content, invalid-but-harmless for a gate (it just forwards).
        const FGuid NodeGuid = Node->GetQuestGuid();
        if (NodeGuid.IsValid())
        {
            if (const FQuestObjectiveRuntimeContext* DeferredCtx = PendingDeferredActivations.Find(NodeGuid))
            {
                Node->PendingActivationContext = *DeferredCtx;
                PendingDeferredActivations.Remove(NodeGuid);
                Node->Activate(Node->GetContextualTag());
                ++RearmedCount;
                UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - re-armed deferred activation for '%s'"),
                    *Graph->GetName(),
                    Node->GetContextualTag().IsValid() ? *Node->GetContextualTag().ToString() : *NodeGuid.ToString(EGuidFormats::Short));
                continue;
            }
        }

        const FGameplayTag NodeTag = Node->GetContextualTag();
        if (!NodeTag.IsValid()) continue;

        // A node waiting for its giver. Its facts came back with the save, but what the offer is waiting on isn't saved: the
        // prerequisite status a give is checked against, and the watch that reports it changing and publishes ENABLED and
        // DISABLED. Without them every restored offer reads as ready. Nothing is published here; catch-up tells late subscribers
        // where the offer stands.
        if (StateSubsystem && FQuestLifecycleQuery::IsPendingGiver(WorldState, NodeTag))
        {
            Node->bWasGiverGated = true;
            const FQuestPrereqStatus PrereqStatus = Node->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, StateSubsystem);
            StateSubsystem->UpdateQuestPrereqStatus(NodeTag, PrereqStatus);
            const bool bEnabled = FQuestLifecycleQuery::IsEnabled(WorldState, StateSubsystem, NodeTag);
            RegisterEnablementWatch(NodeTag, NodeTag.GetTagName(), Node->PrerequisiteExpression, PrereqStatus.bSatisfied, bEnabled);
            UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - '%s' is still waiting for its giver (enabled=%d)"),
                *Graph->GetName(), *NodeTag.ToString(), bEnabled ? 1 : 0);
        }

        // Rebuild the live objective on Steps the restored WorldState marks Live.
        UQuestStep* Step = Cast<UQuestStep>(Node);
        if (!Step) continue;   // Only Steps own a live objective; container Live derives from inner Step state.

        const FGameplayTag LiveFact = FQuestTagComposer::ResolveStateFactTag(NodeTag, EQuestStateLeaf::Live);
        if (!LiveFact.IsValid() || !WorldState || !WorldState->HasFact(LiveFact)) continue;

        if (Step->GetLiveObjective())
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
            RegisterEnablementWatch(NodeTag, NodeTag.GetTagName(), Step->PrerequisiteExpression, PrereqStatus.bSatisfied, false);
            UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - '%s' is still running (prereqs satisfied=%d)"),
                *Graph->GetName(), *NodeTag.ToString(), PrereqStatus.bSatisfied ? 1 : 0);
        }

        FQuestObjectiveActivationParams IncomingParams;
        if (StateSubsystem)
        {
            IncomingParams = StateSubsystem->GetLatestEntry(NodeTag).ActivationParamsSnapshot;
        }

        Step->RestoreObjective(IncomingParams, NodeTag);

        if (const FSimpleQuestObjectiveSaveState* ObjState = PendingObjectiveStates.Find(Step->GetQuestGuid()))
        {
            if (UQuestObjective* Objective = Step->GetLiveObjective())
            {
                Objective->RestoreObjectiveState(*ObjState);
            }
            PendingObjectiveStates.Remove(Step->GetQuestGuid());
        }

        WireStepTriggerSubscriptions(Step);
        ++RestoredCount;

        UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - restored live objective for Step '%s'"),
            *Graph->GetName(), *NodeTag.ToString());
    }

    // An outcome that was waiting with an active quest goes back to waiting with it. If Resolve Quest was called after the load and before
    // this, the quest completes right here, so this comes last.
    for (const auto& Pair : Graph->GetCompiledNodes())
    {
        UQuestNodeBase* Node = Pair.Value;
        const FGameplayTag NodeTag = Node ? Node->GetContextualTag() : FGameplayTag();
        if (!StoredOutcomes.Contains(NodeTag)) continue;

        const bool bRunning = Node->IsStepNode() ? FQuestLifecycleQuery::IsLive(WorldState, NodeTag) : UnfinishedRuns.Contains(NodeTag);
        if (bRunning || FQuestLifecycleQuery::IsPendingGiver(WorldState, NodeTag)) UseStoredOutcome(Node);
    }
    const FGameplayTag QuestlineTag = Graph->GetIdentityTag();
    FQuestDeferredCompletion Stored;
    if (UnfinishedRuns.Contains(QuestlineTag) && StoredOutcomes.RemoveAndCopyValue(QuestlineTag, Stored)) ResolveActiveQuest(QuestlineTag, Stored);

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestoreQuestlineGraph: '%s' - reconstituted %d live objective(s), re-armed %d deferred activation(s)"),
        *Graph->GetName(), RestoredCount, RearmedCount);
}

void UQuestManagerSubsystem::RestorePendingGraphs()
{
    const TArray<FSoftObjectPath> Graphs = ConsumePendingRestoreGraphs();
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("RestorePendingGraphs: restoring %d stashed graph(s)."), Graphs.Num());
    for (const FSoftObjectPath& Path : Graphs)
    {
        AsyncLoadAndActivate<UQuestlineGraph>(this, TSoftObjectPtr<UQuestlineGraph>(Path),
            [this](UQuestlineGraph* Graph)
            {
                if (Graph)
                {
                    RestoreQuestlineGraph(Graph);
                }
                else
                {
                    UE_LOG(LogSimpleQuestActivation, Warning, TEXT("RestorePendingGraphs: a stashed graph failed to load; skipped."));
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
    UE_LOG(LogSimpleQuestState, Verbose, TEXT("CaptureRunState: %d quest(s) running, %d outcome(s) waiting to be used"),
        Snapshot.UnfinishedRuns.Num(), Snapshot.StoredOutcomes.Num());
}

void UQuestManagerSubsystem::RestoreRunState(const FSimpleQuestSaveSnapshot& Snapshot)
{
    UnfinishedRuns = Snapshot.UnfinishedRuns;
    StoredOutcomes = Snapshot.StoredOutcomes;
    UE_LOG(LogSimpleQuestState, Log, TEXT("RestoreRunState: %d quest(s) running, %d outcome(s) waiting to be used"),
        UnfinishedRuns.Num(), StoredOutcomes.Num());
}

TMap<FGuid, FQuestObjectiveRuntimeContext> UQuestManagerSubsystem::CaptureDeferredActivations() const
{
    TMap<FGuid, FQuestObjectiveRuntimeContext> Out;
    TSet<const UQuestNodeBase*> Seen;
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        UQuestNodeBase* Node = Pair.Value;
        if (!Node || Seen.Contains(Node)) continue;   // alias-duplicate keys; visit each node once
        Seen.Add(Node);

        // Armed-and-waiting on a prereq - the reliable signal for BOTH content and tag-less utility nodes (a Prereq Gate
        // defers with an invalid DeferredContextualTag, which the old tag check missed).
        if (!Node->IsAwaitingPrerequisite()) continue;

        const FGuid NodeGuid = Node->GetQuestGuid();
        if (!NodeGuid.IsValid()) continue;   // stable per-placement save key (now set on util nodes too)
        Out.FindOrAdd(NodeGuid) = Node->PendingActivationContext;
    }
    return Out;
}

TMap<FGuid, FSimpleQuestObjectiveSaveState> UQuestManagerSubsystem::CaptureObjectiveStates() const
{
    TMap<FGuid, FSimpleQuestObjectiveSaveState> Out;
    TSet<const UQuestNodeBase*> Seen;
    int32 WithObjective = 0;
    int32 SkippedCompleted = 0;
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        UQuestStep* Step = Cast<UQuestStep>(Pair.Value);
        if (!Step || Seen.Contains(Step)) continue;   // alias-duplicate keys; visit each Step once
        Seen.Add(Step);

        // A completed objective now outlives its completion so post-completion work can publish, but it has nothing
        // worth persisting - restore only re-instantiates objectives for steps that are Live. Capturing it would
        // grow the snapshot with entries that can never be applied.
        UQuestObjective* Objective = Step->GetLiveObjective();
        if (!Objective) continue;
        ++WithObjective;
        if (Objective->HasCompleted()) { ++SkippedCompleted; continue; }

        const FSimpleQuestObjectiveSaveState State = Objective->CaptureObjectiveState();
        if (State.bHasState && Step->GetQuestGuid().IsValid())
        {
            Out.Add(Step->GetQuestGuid(), State);
        }
    }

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
    // ActivateQuest / GiveQuest / etc. passed populated Params. UQuestStep::ActivateInternal stamps the
    // merged context into ReceivedRuntimeContext before Super fires OnNodeStarted, so by the time this
    // helper runs on the publish path the data is ready to forward. Closes the read-from half of the
    // bidirectional adopter pipeline for attribution data.
    if (const UQuestStep* Step = Cast<UQuestStep>(Node))
    {
        // Two places can hold it. PendingActivationContext has it from the moment something activates the Step until the Step
        // starts. For an offered Step that is the whole wait for a give, and ACTIVATED, ENABLED, and DISABLED go out during it.
        // UQuestStep::ActivateInternal then moves it to ReceivedRuntimeContext before anything else is published, so every later
        // event finds it there. PendingActivationContext is protected; the manager has friend access.
        const FQuestObjectiveRuntimeContext& Pending = Step->PendingActivationContext;
        const bool bPendingHasData = Pending.IncomingParams.Instigator.IsValid()
            || Pending.IncomingParams.CustomData.IsValid()
            || Pending.IncomingParams.OriginTag.IsValid()
            || !Pending.IncomingParams.OriginChain.IsEmpty();

        const FQuestObjectiveRuntimeContext& Source = bPendingHasData ? Pending : Step->GetReceivedRuntimeContext();

        Context.Instigator = Source.IncomingParams.Instigator;
        Context.CustomData = Source.IncomingParams.CustomData;
        Context.OriginTag = Source.IncomingParams.OriginTag;
        Context.OriginChain = Source.IncomingParams.OriginChain;
        Context.OriginatingEventID = Source.IncomingParams.OriginatingEventID;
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

void UQuestManagerSubsystem::HandleOnNodeCompleted(UQuestNodeBase* Node, FGameplayTag OutcomeTag, FName PathIdentity)
{
    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleOnNodeCompleted: '%s' outcome='%s' path='%s'"),
        *Node->GetContextualTag().ToString(),
        *OutcomeTag.ToString(),
        *PathIdentity.ToString());

    UQuestStep* Step = Cast<UQuestStep>(Node);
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
    // destination's PendingActivationContext and into every FireWrapperBoundaryCompletion call.
    FOriginatingEventID EventID;
    EventID.AuthoredNodeGuid = Node->GetAuthoredNodeGuid();
    EventID.ResolutionTimestamp = QuestNow();
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("MintCascadeEventID: '%s' - guid=%s ts=%.3f"),
        *Node->GetContextualTag().ToString(),
        *EventID.AuthoredNodeGuid.ToString(EGuidFormats::Short),
        EventID.ResolutionTimestamp);
    return EventID;
}

void UQuestManagerSubsystem::HandleOnNodeProgress(UQuestStep* Step, FQuestObjectiveTriggerContext ProgressData)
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

void UQuestManagerSubsystem::HandleOnNodeRefused(UQuestStep* Step, FGameplayTag RefusalReason, FQuestObjectiveTriggerContext TriggerContext)
{
    if (!Step || !QuestSignalSubsystem) return;

    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleOnNodeRefused: '%s' reason='%s' triggered='%s'"),
        *Step->GetContextualTag().ToString(),
        *RefusalReason.ToString(),
        TriggerContext.TriggeredActor ? *TriggerContext.TriggeredActor->GetName() : TEXT("(none)"));

    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Step, FQuestTriggerResponseEvent(
        Step->GetContextualTag(), EQuestTriggerResolution::Refused, FGameplayTag(), RefusalReason, TriggerContext));
}

void UQuestManagerSubsystem::HandleOnNodeTriggerDeactivation(UQuestStep* Step, FGameplayTag OutcomeTag, FQuestObjectiveTriggerContext FinalContext)
{
    if (!Step || !QuestSignalSubsystem) return;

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
    if (!Step || !QuestSignalSubsystem) return;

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

void UQuestManagerSubsystem::HandleOnNodeStarted(UQuestNodeBase* Node, FGameplayTag InContextualTag)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestManagerSubsystem_HandleOnNodeStarted);

    const FGameplayTag NodeTag = Node->GetContextualTag();

    // Before anything is published, so a Quest counts as running from its own ACTIVATED on.
    if (Node->IsContainerNode() && NodeTag.IsValid()) UnfinishedRuns.Add(NodeTag);

    // *** A START CAN BE CALLED OFF. *** Each event below runs its subscribers on the spot, and one of them can end this node, or end it
    // and start it again. This start goes no further then: STARTED doesn't go out, and a Step gets no objective (its ActivateInternal
    // checks for that itself). It is in the quest's history all the same. If a new game or a load is what ended it, nothing of it is left.
    const int32 Since = EndingsSoFar;
    const auto CalledOff = [Node, Since]() { return Node->EndedAt > Since; };

    // What is starting it. A Step has the one activation it was just given. A Quest has everything that arrived while it waited on its
    // prerequisites, and each arrival fires its own entry routes, so fan-in from several outcomes routes correctly.
    UQuestStep* Step = Cast<UQuestStep>(Node);
    UQuest* QuestNode = Cast<UQuest>(Node);
    TArray<FQuestObjectiveRuntimeContext> Arrivals;
    if (Step)
    {
        Arrivals.Add(Step->GetReceivedRuntimeContext());
    }
    if (QuestNode)
    {
        Swap(Arrivals, QuestNode->PendingEntryActivations);
        QuestNode->PendingActivationContext = FQuestObjectiveRuntimeContext{};
        if (Arrivals.IsEmpty()) Arrivals.AddDefaulted();   // a direct Activate call queues nothing, and Any-Outcome entries still fire
    }

    // *** THE HISTORY COMES FIRST. *** A subscriber that asks for the latest start from inside one of the events below gets this one, and
    // a start that is called off is on record.
    //
    // Every arrival gets a row, whether or not an outcome brought it. A prerequisite gate satisfying, an external Activate call, and a
    // Start Questline node all arrive with none, and Provenance tells them apart.
    const double EntryTime = QuestNow();
    for (const FQuestObjectiveRuntimeContext& Arrival : Arrivals) RecordArrival(*Node, Arrival, EntryTime);

    // ENTRY RECORDED goes out after the quest's own events. For a Quest, each arrival's goes out just before the entries it routes to start.
    const auto AnnounceArrival = [this, NodeTag, EntryTime](const FQuestObjectiveRuntimeContext& Arrival)
    {
        if (!QuestStateSubsystem || !NodeTag.IsValid()) return;
        QuestStateSubsystem->PublishEntryRecorded(NodeTag, Arrival.IncomingParams.OriginTag, Arrival.IncomingOutcomeTag, EntryTime);
    };

    // Resolve Quest was called before the quest was active, and nothing holds that outcome back now. The quest goes from ACTIVATED straight to
    // COMPLETED and never starts. If a Step's prerequisites are unmet, it starts as usual and the outcome waits for them.
    const auto CompletesAtOnce = [this, NodeTag]()
    {
        const FQuestDeferredCompletion* Stored = StoredOutcomes.Find(NodeTag);
        return Stored && (Stored->bForced || !GetCompletionHoldReason(NodeTag));
    };

    // Then this run was never offered, so ACTIVATED still has to go out below, even if a Giver gave the quest in an earlier one.
    if (StoredOutcomes.Contains(NodeTag)) Node->bWasGiverGated = false;

    if (Node->GetContextualTag().IsValid() && Node->IsStepNode())
    {
        // Only Steps own a direct Live fact; containers' Live state is derived from inner Step state by
        // DeriveContainerLive (triggered by the Step's SetQuestLive ancestor walk). Containers still publish
        // FQuestStartedEvent below so subscribers see the activation, just without an accompanying intrinsic Live
        // fact write. The Live fact arrives later when an inner Step activates and walks up.
        SetQuestLive(Node->GetContextualTag());
    }
    if (QuestSignalSubsystem)
    {
        FQuestEventPayload Context = AssembleEventContext(Node, FQuestObjectiveTriggerContext());
        AActor* GiverActor = nullptr;
        
        if (TWeakObjectPtr<AActor>* Found = RecentGiverActors.Find(Node->GetContextualTag()))
        {
            GiverActor = Found->Get();
            RecentGiverActors.Remove(Node->GetContextualTag());
        }

        // Suppress lifecycle-transition events for wrappers re-entering while already Live (loop-back wires,
        // fan-in re-entry, GiverGateSkipPathAware / ContainerReentry decisions). Both QuestActivatedEvent
        // ("entered scope") and QuestStartedEvent ("transitioned to Live") name TRANSITIONS - firing them on
        // a no-op re-entry signals false transitions to subscribers, breaking state machines that pair them
        // as scope/lifecycle markers. For real first-time activation the wrapper isn't yet Live at this point
        // (DeriveContainerLive's ancestor walk runs later in the same call stack), so the guard below
        // correctly publishes. Steps don't need this guard: their RefuseStepAlreadyLive decision returns
        // early in ActivateNodeByTag before reaching HandleOnNodeStarted. Re-entry awareness for designer
        // observation lives in the entry-record events (FQuestEntryRecordedEvent), which still fire below.
        const bool bIsWrapperReentry = Node->IsContainerNode() && FQuestLifecycleQuery::IsLive(WorldState, Node->GetContextualTag());
        if (!bIsWrapperReentry)
        {
            // Where the prerequisites stand as the quest starts. Evaluated rather than assumed met: a Step with no giver starts
            // whatever they say and lets them gate its progress or completion instead, and an activation can bypass them.
            const FQuestPrereqStatus PrereqStatus = Node->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem);

            // A Step's prerequisites go on mattering while it runs, so a Step that has any keeps its status current and reports
            // every flip. A container's only decide whether it starts. Cached before anything is published, so a subscriber that
            // asks for the status from inside ACTIVATED gets the one the event carries.
            const bool bReportsFlips = Node->IsStepNode() && !PrereqStatus.bIsAlways;
            if (bReportsFlips && QuestStateSubsystem) QuestStateSubsystem->UpdateQuestPrereqStatus(NodeTag, PrereqStatus);

            // FQuestActivatedEvent - "this quest is now in scope." A giver-gated quest published it when it was offered (the
            // GiverGateFire decision), so it isn't published twice. Everything else publishes it here, alongside Started.
            if (!Node->bWasGiverGated)
            {
                FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestActivatedEvent(NodeTag, Context, PrereqStatus));
            }
            if (StateReplacedAt > Since) return;

            // Durable Started anchor on scope entry. Catch-up keys Activated/Started replay on it, so an entered-but-never-Live
            // container can be reconstructed. Written before STARTED goes out, so a component that registers from inside that event
            // catches up on it, and written even if a subscriber to ACTIVATED ended the quest, because it did start. Idempotent: for a
            // Step, SetQuestLive already wrote it.
            MarkQuestStarted(NodeTag);

            // Watch from what subscribers were last told: the status above or, for a given Step, that its prerequisites were met,
            // since a give is refused otherwise. ReevaluateEnablementWatch then reports what changed since, even from inside
            // ACTIVATED. A subscriber may also have ended the Step there, and an ended Step reports nothing.
            if (bReportsFlips && !CalledOff())
            {
                const bool bLastToldSatisfied = Node->bWasGiverGated || PrereqStatus.bSatisfied;
                RegisterEnablementWatch(NodeTag, NodeTag.GetTagName(), Node->PrerequisiteExpression, bLastToldSatisfied, false);
                ReevaluateEnablementWatch(NodeTag);
            }
            if (!CalledOff() && !CompletesAtOnce())
            {
                FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestStartedEvent(NodeTag, Context, GiverActor));
            }
            if (StateReplacedAt > Since) return;

            if (CalledOff())
            {
                UE_LOG(LogSimpleQuestActivation, Log,
                    TEXT("HandleOnNodeStarted: '%s' was ended while it was starting, so that start goes no further."), *NodeTag.ToString());
            }
        }
        else
        {
            UE_LOG(LogSimpleQuestActivation, Verbose,
                TEXT("HandleOnNodeStarted: '%s' re-entering while already Live - suppressing QuestActivatedEvent + QuestStartedEvent (no-op re-activation)"),
                *Node->GetContextualTag().ToString());
        }
        
        if (Step)
        {
            // Wire the trigger→objective bridge (step-tag + class-filtered target subscriptions). Factored so save
            // restore re-establishes the identical wiring for a rebuilt objective (see WireStepTriggerSubscriptions).
            if (!CalledOff()) WireStepTriggerSubscriptions(Step);
            AnnounceArrival(Arrivals[0]);
            UseStoredOutcome(Step);   // and the Step gets no objective
        }
    }

    // A Quest completes in place of starting what is inside it.
    if (QuestNode && StoredOutcomes.Contains(NodeTag))
    {
        for (const FQuestObjectiveRuntimeContext& Arrival : Arrivals) AnnounceArrival(Arrival);
        UseStoredOutcome(QuestNode);
        return;
    }
    // UQuest inner-entry activation. When Activate defers due to unmet prereqs, this branch doesn't run; when prereqs
    // satisfy (immediately or via TryActivateDeferred firing), ActivateInternal runs, OnNodeStarted fires, and this branch
    // starts what is inside, once for every arrival gathered above.
    if (QuestNode)
    {
        // Use the first cascade's params for Any-Outcome entries (these fire ONCE per OnNodeStarted, not per
        // cascade - they're unconditional "Quest started" entries). Matches pre-queue behavior where the first
        // cascade's stamping won via diamond convergence on subsequent calls.
        const FQuestObjectiveRuntimeContext& FirstCascade = Arrivals[0];
        TArray<FGameplayTag> AnyOutcomeChain = FirstCascade.IncomingParams.OriginChain;
        if (QuestNode->GetContextualTag().IsValid())
        {
            AnyOutcomeChain.Add(QuestNode->GetContextualTag());
        }

        auto StartEntry = [this, NodeTag, Since, &CalledOff](const FName& DestTagName,
            const FQuestObjectiveRuntimeContext& Params, const TArray<FGameplayTag>& Chain)
        {
            // Deactivate Quest leaves what runs inside the Quest alone, so stopping the rest of this start is up to us. Everything else that
            // ends the Quest ends what is inside it too, and FollowWire knows what still happens then.
            if (CalledOff() && !RunEndedSince(Since, LoadedNodeInstances.FindRef(DestTagName))) return;

            FollowWire(DestTagName, Since, EQuestActivationProvenance::ChainCascade, [&](UQuestNodeBase& Dest)
            {
                Dest.PendingActivationContext = Params;
                Dest.PendingActivationContext.IncomingParams.OriginTag = NodeTag;
                Dest.PendingActivationContext.IncomingParams.OriginChain = Chain;
            });
        };

        // Always-activate Any-Outcome entries. Fire ONCE per OnNodeStarted, not per cascade.
        for (const FName& StepTag : QuestNode->GetEntryStepTags())
        {
            StartEntry(StepTag, FirstCascade, AnyOutcomeChain);
        }

        // Per-cascade outcome-specific routing. Each queued cascade fires its own entry routes - this is the
        // path that fan-in convergence patterns rely on (Q1's Victory and Q2's Defeat both routing into separate
        // inner steps when the Quest's prereq finally satisfies).
        for (const FQuestObjectiveRuntimeContext& CascadeContext : Arrivals)
        {
            if (StateReplacedAt > Since) return;

            const FGameplayTag IncomingOutcomeTag = CascadeContext.IncomingOutcomeTag;
            const FName IncomingSourceTag = CascadeContext.IncomingParams.OriginTag.IsValid() ? CascadeContext.IncomingParams.OriginTag.GetTagName() : NAME_None;

            // ENTRY RECORDED. Inner-graph Leaf_Entry prereqs subscribe to it via FPrereqLeafSubscription and re-evaluate.
            AnnounceArrival(CascadeContext);

            // Build chain for this cascade.
            TArray<FGameplayTag> InnerForwardChain = CascadeContext.IncomingParams.OriginChain;
            if (QuestNode->GetContextualTag().IsValid())
            {
                InnerForwardChain.Add(QuestNode->GetContextualTag());
            }

            // Outcome-specific, source-filtered entries.
            if (IncomingOutcomeTag.IsValid())
            {
                if (const FQuestEntryRouteList* RouteList = QuestNode->GetEntryStepTagsByPath().Find(IncomingOutcomeTag.GetTagName()))
                {
                    for (const FQuestEntryDestination& Entry : RouteList->Destinations)
                    {
                        if (Entry.SourceFilter == IncomingSourceTag)
                        {
                            StartEntry(Entry.DestTag, CascadeContext, InnerForwardChain);
                        }
                    }
                }
            }

            // Any-outcome-from-source entries - bucket keyed by invalid FGameplayTag. Fires when the incoming
            // source matches, regardless of which specific outcome triggered entry.
            if (IncomingSourceTag != NAME_None)
            {
                if (const FQuestEntryRouteList* AnyRouteList = QuestNode->GetEntryStepTagsByPath().Find(NAME_None))
                {
                    for (const FQuestEntryDestination& Entry : AnyRouteList->Destinations)
                    {
                        if (Entry.SourceFilter == IncomingSourceTag)
                        {
                            StartEntry(Entry.DestTag, CascadeContext, InnerForwardChain);
                        }
                    }
                }
            }
        }
    }
}

void UQuestManagerSubsystem::HandleOnNodeActivationRefused(UQuestNodeBase* Node, FGameplayTag InContextualTag)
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

void UQuestManagerSubsystem::HandleOnNodeForwardActivated(UQuestNodeBase* Node)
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
    const FQuestObjectiveRuntimeContext Context = Node->PendingActivationContext;

    // From when it was activated, not from now: what it did in between can have ended the run, as a subscriber to REWARD GRANTED can.
    // ChainToNextNodes says what still happens then.
    const int32 Since = Node->ActingSince != INDEX_NONE ? Node->ActingSince : EndingsSoFar;

    // Exits come first, as they do for a completion, so a Quest that completes here has its facts written before the prerequisites of
    // whatever starts next are checked.
    ReachExits(Node, Since, Node->GetResolvedGraphsOnForward(), Node->GetBoundaryCompletionsOnForward(), Context.IncomingParams.OriginatingEventID,
        Context.IncomingParams);

    // Forward-path teardown, and it runs BEFORE the activation loop below on purpose. A utility that closes one
    // route and opens another - the Activation Group Exit case - means the opening to be the end state, and a
    // deactivation cascade (NextNodesToDeactivateOnDeactivation on each target) can reach nodes the activation
    // loop is about to start. Tearing down first and starting second leaves what the author drew; the other order
    // can silently undo the activation and leave the graph with nothing live.
    // Mirrors CascadeDeactivation's DeactivateEach: each compile-time FName is in the source node's compile
    // perspective, so it resolves to canonical before SetQuestDeactivated, whose visited guard breaks cycles.
    for (const FName& Tag : Node->GetNextNodesToDeactivateOnForward())
    {
        if (RunEndedSince(Since, Node)) break;   // which ended all of these. One that is active again is in a new run

        const FGameplayTag TargetTag = UGameplayTagsManager::Get().RequestGameplayTag(Tag, false);
        const FGameplayTag CanonicalTarget = ResolveToCanonicalTag(TargetTag);
        if (!CanonicalTarget.IsValid())
        {
            UE_LOG(LogSimpleQuestActivation, Warning,
                TEXT("HandleOnNodeForwardActivated: '%s' - forward deactivation target '%s' resolved to no canonical tag; skipped"),
                *Node->GetContextualTag().ToString(), *Tag.ToString());
            continue;
        }
        UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleOnNodeForwardActivated: '%s' deactivating '%s'"),
            *Node->GetContextualTag().ToString(), *CanonicalTarget.ToString());
        SetQuestDeactivated(CanonicalTarget, EDeactivationSource::Internal);
    }

    for (const FName& Tag : Node->GetNextNodesOnForward())
    {
        FollowWire(Tag, Since, EQuestActivationProvenance::ChainCascade, [&Context](UQuestNodeBase& Dest)
        {
            Dest.PendingActivationContext = Context;
        });
    }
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
    if (bReplayingParkedActivations || ParkedActivations.Num() == 0) return;

    TGuardValue<bool> Guard(bReplayingParkedActivations, true);

    // Take the queue rather than iterating it. Anything still held by a REMAINING hold re-parks itself when it
    // re-enters ActivateNodeByTag, which preserves arrival order for the entries that stay and avoids a second
    // matching pass here. Entries added during the replay wait for the next release - the guard stops a released
    // activation that completes and releases another hold from recursing into this function mid-drain.
    TArray<FQuestParkedActivation> Pending = MoveTemp(ParkedActivations);
    ParkedActivations.Reset();

    for (const FQuestParkedActivation& Entry : Pending)
    {
        // Through FollowWire, because an entry before this one can end the run, and ending it no longer finds the rest of them parked.
        FollowWire(Entry.NodeTagName, Entry.Since, Entry.Provenance, [](UQuestNodeBase&) {}, Entry.IncomingOutcomeTag, Entry.IncomingSourceTag,
            Entry.bBypassGiverGate, Entry.bBypassPrerequisites);
    }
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
    for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Pair : LoadedNodeInstances)
    {
        UQuestNodeBase* Node = Pair.Value;
        // IsAwaitingPrerequisite, not the contextual tag: a Prerequisite Gate defers with an invalid one and was never asked.
        if (Node && Node->IsAwaitingPrerequisite())
        {
            Node->TryActivateDeferred();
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

void UQuestManagerSubsystem::FollowWire(FName DestTagName, const int32 Since, EQuestActivationProvenance Provenance, const TFunctionRef<void(UQuestNodeBase&)> Stamp, FGameplayTag IncomingOutcomeTag, FName IncomingSourceTag, bool bBypassGiverGate, bool bBypassPrerequisites)
{
    if (StateReplacedAt > Since) return;

    UQuestNodeBase* Dest = LoadedNodeInstances.FindRef(DestTagName);
    if (!Dest)
    {
        ActivateNodeByTag(DestTagName, Provenance, IncomingOutcomeTag, IncomingSourceTag, bBypassGiverGate, bBypassPrerequisites);   // reports it
        return;
    }

    // Before Stamp, so a node that isn't started keeps the context of an activation it may still be waiting on.
    if (Dest->RunEndedAt > Since && !FinishesAtOnce(*Dest))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("FollowWire: '%s' not started - the run it belongs to ended while what leads to it was still under way"), *DestTagName.ToString());
        return;
    }

    Stamp(*Dest);
    const TGuardValue<int32> ActingGuard(Dest->ActingSince, Since);
    ActivateNodeByTag(DestTagName, Provenance, IncomingOutcomeTag, IncomingSourceTag, bBypassGiverGate, bBypassPrerequisites);
}

void UQuestManagerSubsystem::ActivateNodeByTag(FName NodeTagName, EQuestActivationProvenance Provenance, FGameplayTag IncomingOutcomeTag, FName IncomingSourceTag, bool bBypassGiverGate, bool bBypassPrerequisites)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(UQuestManagerSubsystem_ActivateNodeByTag);

    TObjectPtr<UQuestNodeBase>* InstancePtr = LoadedNodeInstances.Find(NodeTagName);
    if (!InstancePtr || !*InstancePtr)
    {
        UE_LOG(LogSimpleQuestActivation, Warning, TEXT("UQuestManagerSubsystem::ActivateNodeByTag : no instance found for tag name '%s'"), *NodeTagName.ToString());
        PublishUnknownQuestFailure(QuestSignalSubsystem, LoadedNodeInstances, NodeTagName, FQuestEventPayload());
        return;
    }

    UQuestNodeBase* Instance = *InstancePtr;

    // While a run is being ended, an objective's cleanup or a subscriber to DEACTIVATED can try to start something in it. Whatever
    // started now would go on running in a Quest or a questline that is over. A reward or a fact doesn't go on, and it may be due: that
    // same cleanup can complete another Step. Only a new game or a load refuses those too.
    if (EndingNodes.Contains(Instance) && (bReplacingState || !FinishesAtOnce(*Instance)))
    {
        UE_LOG(LogSimpleQuestActivation, Log,
            TEXT("ActivateNodeByTag: '%s' not started - the run it belongs to is being ended"), *NodeTagName.ToString());
        return;
    }

    // Advancement hold, checked BEFORE anything is written to the destination node. Parking here means the node was
    // never touched, so a replayed activation is indistinguishable from one that was never held - no provenance to
    // re-stamp, no one-shot bypass flag to un-set, no half-configured instance to reason about.
    if (ShouldHoldActivation(Instance, NodeTagName, Provenance, IncomingSourceTag))
    {
        // Ending a run drops everything a hold was keeping back in it. What only gets here once the run is over, or while it is being
        // ended, is dropped as well, so releasing the hold afterwards does nothing either way.
        const int32 Since = Instance->ActingSince != INDEX_NONE ? Instance->ActingSince : EndingsSoFar;
        if (EndingNodes.Contains(Instance) || RunEndedSince(Since, Instance))
        {
            UE_LOG(LogSimpleQuestActivation, Log,
                TEXT("ActivateNodeByTag: '%s' dropped - it is held, and the run it belongs to is over"), *NodeTagName.ToString());
            return;
        }

        FQuestParkedActivation& Parked = ParkedActivations.AddDefaulted_GetRef();
        Parked.NodeTagName          = NodeTagName;
        Parked.Provenance           = Provenance;
        Parked.IncomingOutcomeTag   = IncomingOutcomeTag;
        Parked.IncomingSourceTag    = IncomingSourceTag;
        Parked.bBypassGiverGate     = bBypassGiverGate;
        Parked.bBypassPrerequisites = bBypassPrerequisites;
        Parked.Since                = Since;

        UE_LOG(LogSimpleQuestActivation, Log, TEXT("ActivateNodeByTag: '%s' HELD - parked, queue depth %d"),
            *NodeTagName.ToString(), ParkedActivations.Num());
        return;
    }

    // Stamp activation provenance on the destination's PendingActivationContext. ActivateInternal merges this into
    // ReceivedRuntimeContext, and HandleOnNodeStarted's Step-side RecordEntry reads the snapshot's Provenance into
    // FQuestEntryArrival. Stamped after lookup, before the rest of ActivateNodeByTag's flow touches PendingActivation-
    // Params, so this value rides through the merge regardless of whether the caller pre-stamped other fields on the struct.
    Instance->PendingActivationContext.Provenance = Provenance;
    
    // One-shot prereq-bypass directive for this activation, consumed in UQuestNodeBase::Activate. Re-stamped on every
    // ActivateNodeByTag call (organic cascade activations pass false), so a true value can't leak into a later call.
    Instance->bBypassPrerequisitesOnce = bBypassPrerequisites;

    const FGameplayTag NodeTag = UGameplayTagsManager::Get().RequestGameplayTag(NodeTagName, false);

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
    // An outcome that Resolve Quest stored completes the quest as soon as it is activated, so there is nothing to offer. If the quest is
    // Blocked or its prerequisites are unmet, it is offered as usual, and the outcome waits with the offer.
    const bool bUsesStoredOutcome = StoredOutcomes.Contains(Instance->GetContextualTag())
        && !FQuestLifecycleQuery::IsBlocked(WorldState, Instance->GetContextualTag())
        && !GetPrerequisiteHoldReason(*Instance);
    const EQuestActivationGuardDecision Decision = FQuestActivationGuard::Evaluate(WorldState, Instance, NodeTag, IncomingOutcomeTag,
        bBypassGiverGate || bUsesStoredOutcome, bHasRegisteredGiver);

    // Step diamond refusal - early out BEFORE the Deactivated clear (matches original behavior where Step refusal
    // returned before reaching the clear). Steps own their state directly; re-firing would corrupt lifecycle invariants
    // and double-publish FQuestStartedEvent.
    if (Decision == EQuestActivationGuardDecision::RefuseStepAlreadyLive)
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ActivateNodeByTag: '%s' skipped (already live)"),
            *NodeTagName.ToString());
        
        if (QuestSignalSubsystem)
        {
            FQuestEventPayload Context = AssembleEventContext(Instance, FQuestObjectiveTriggerContext());
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestActivationFailedEvent(NodeTag, NodeTagName, EQuestActivationBlocker::AlreadyLive, Context));
            if (QuestStateSubsystem)
            {
                QuestStateSubsystem->RecordActivationRefusal(NodeTag, EQuestActivationBlocker::AlreadyLive, QuestNow());
            }
        }
        return;
    }
    if (Decision == EQuestActivationGuardDecision::RefuseStepAlreadyPendingGiver)
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ActivateNodeByTag: '%s' skipped (already pending giver)"),
            *NodeTagName.ToString());

        if (QuestSignalSubsystem)
        {
            FQuestEventPayload Context = AssembleEventContext(Instance, FQuestObjectiveTriggerContext());
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestActivationFailedEvent(NodeTag, NodeTagName, EQuestActivationBlocker::AlreadyPendingGiver, Context));
            if (QuestStateSubsystem)
            {
                QuestStateSubsystem->RecordActivationRefusal(NodeTag, EQuestActivationBlocker::AlreadyPendingGiver, QuestNow());
            }
        }
        return;
    }

    // Clear Deactivated for any non-Step-refusal path. Matches the original behavior where ANY Activate-input pulse
    // clears Deactivated, even if downstream guards (Block) ultimately refuse the activation. A deactivated node is
    // allowed to re-enter via its Activate input. Multi-perspective remove keeps the alias-perspective Deactivated
    // facts in sync with the canonical clear - without this, a re-entered node could remain visibly Deactivated
    // under aliases while its canonical reads as active.
    if (NodeTag.IsValid() && WorldState)
    {
        RemoveStateFactAcrossPerspectives(NodeTag, EQuestStateLeaf::Deactivated);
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
        const bool bCurrentlyLive = LiveFact.IsValid() && WorldState->HasFact(LiveFact);
        if (!bCurrentlyLive && (bWasCompleted || bBypassPrerequisites))
        {
            ResetQuestRunState(NodeTag);
            UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("[Resettable] reset path mirrors for '%s' (completed=%d bypass=%d)"),
                *NodeTag.ToString(),
                bWasCompleted,
                bBypassPrerequisites);

            if (Instance->IsContainerNode())
            {
                int32 DescendantsReset = 0;
                for (const TPair<FName, TObjectPtr<UQuestNodeBase>>& Loaded : LoadedNodeInstances)
                {
                    const UQuestNodeBase* Descendant = Loaded.Value;
                    if (!Descendant || !Descendant->IsResettableReplay()) continue;

                    // MatchesTag is "this tag is the argument or a descendant of it"; exclude the container itself.
                    const FGameplayTag DescendantTag = Descendant->GetContextualTag();
                    if (!DescendantTag.IsValid() || DescendantTag == NodeTag || !DescendantTag.MatchesTag(NodeTag)) continue;

                    ResetQuestRunState(DescendantTag);
                    ++DescendantsReset;
                }
                UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("[Resettable] '%s' replay reset %d descendant(s) eagerly"),
                    *NodeTag.ToString(), DescendantsReset);
            }
        }
    }

    switch (Decision)
    {
    case EQuestActivationGuardDecision::RefuseBlocked:
        // Block gate - orthogonal to lifecycle. Block refuses and never defers: clearing it replays nothing, and the next
        // activation to arrive is a fresh request. A Blocked node with a giver is still offered (GiverGateFire below), and the
        // give is what gets refused, with FQuestGiveBlockedEvent in HandleGiveQuestEvent. Block tears nothing down - a node
        // already running stays up, with its Trigger fires refused; stopping it is SetQuestDeactivated's job.
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("ActivateNodeByTag: '%s' skipped - Blocked (clearing the block won't replay it)"),
            *NodeTagName.ToString());

        if (QuestSignalSubsystem)
        {
            FQuestEventPayload Context = AssembleEventContext(Instance, FQuestObjectiveTriggerContext());
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestActivationFailedEvent(NodeTag, NodeTagName, EQuestActivationBlocker::Blocked, Context));
            if (QuestStateSubsystem)
            {
                QuestStateSubsystem->RecordActivationRefusal(NodeTag, EQuestActivationBlocker::Blocked, QuestNow());
            }
        }
        return;

    case EQuestActivationGuardDecision::GiverGateFire:
    {
        // Giver gate - sets PendingGiver state, publishes FQuestActivatedEvent (always), and registers an EnablementWatch,
        // which publishes FQuestEnabledEvent once a give would succeed: at once, if prereqs are satisfied and the quest isn't
        // Blocked. A Blocked quest is offered like any other, so the player can reach its giver; HandleGiveQuestEvent refuses
        // the give.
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

        Instance->bWasGiverGated = true;
        SetQuestPendingGiver(CanonicalTag);

        if (QuestSignalSubsystem)
        {
            FQuestEventPayload Context = AssembleEventContext(Instance, FQuestObjectiveTriggerContext());
            const FQuestPrereqStatus PrereqStatus = Instance->PrerequisiteExpression.EvaluateWithLeafStatus(WorldState, QuestStateSubsystem);

            // Push the prereq status to the state subsystem before publishing events. The state subsystem's
            // QueryQuestActivationBlockers reads this cache; subsequent designer queries (or our own
            // HandleGiveQuestEvent acceptance gate) will see the correct PrereqUnmet status.
            if (UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr)
            {
                StateSubsystem->UpdateQuestPrereqStatus(CanonicalTag, PrereqStatus);
            }

            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestActivatedEvent(CanonicalTag, Context, PrereqStatus));

            // A subscriber may have answered ACTIVATED on the spot, by giving the quest or blocking it, so look again rather than
            // trust the status read above. A quest that was given has left PendingGiver and needs no watch. One still waiting is
            // watched from what ACTIVATED just told everyone, and starts out not Enabled. ReevaluateEnablementWatch reports what
            // changed since, then publishes ENABLED: now, or once nothing stands in the way.
            const TCHAR* Detail = TEXT("not watched (a subscriber answered Activated on the spot)");
            if (FQuestLifecycleQuery::IsPendingGiver(WorldState, CanonicalTag))
            {
                Detail = !PrereqStatus.bSatisfied ? TEXT("unmet (watching for satisfy)")
                    : FQuestLifecycleQuery::IsBlocked(WorldState, CanonicalTag) ? TEXT("satisfied, but Blocked (watching for the unblock)")
                    : TEXT("satisfied (Enabled fired)");
                RegisterEnablementWatch(CanonicalTag, CanonicalTagName, Instance->PrerequisiteExpression, PrereqStatus.bSatisfied, false);
                ReevaluateEnablementWatch(CanonicalTag);
            }

            UE_LOG(LogSimpleQuestActivation, Log, TEXT("ActivateNodeByTag: '%s' (canonical '%s') gated by giver - Activated published, prereqs %s"),
                *NodeTagName.ToString(),
                *CanonicalTagName.ToString(),
                Detail);
        }

        // One that couldn't take the place of the offer, because it has to wait: see bUsesStoredOutcome above.
        if (FQuestLifecycleQuery::IsPendingGiver(WorldState, CanonicalTag)) UseStoredOutcome(Instance);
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

    // Cascade origin fallback: ChainToNextNodes pre-stamps OriginTag and OriginChain for every cascade destination, so
    // this block is effectively a no-op on the normal cascade path. Retained as a safety net for any direct caller that
    // passes IncomingSourceTag without pre-stamping. Guard on empty OriginChain so the chain propagation built by
    // ChainToNextNodes isn't stomped with a double-append.
    if (IncomingSourceTag != NAME_None)
    {
        if (Instance->PendingActivationContext.IncomingParams.OriginChain.Num() == 0)
        {
            const FGameplayTag SourceTag = UGameplayTagsManager::Get().RequestGameplayTag(IncomingSourceTag, false);
            if (SourceTag.IsValid())
            {
                Instance->PendingActivationContext.IncomingParams.OriginTag = SourceTag;
                Instance->PendingActivationContext.IncomingParams.OriginChain.Add(SourceTag);
            }
        }
    }

    // Stash the incoming outcome on the instance so HandleOnNodeStarted's UQuest branch can route inner entries
    // post-prereq-gate. UQuest's inner-entry activation used to run inline below this Activate call (pre-fix),
    // bypassing UQuestNodeBase::Activate's deferred-prereq path. Routing it through HandleOnNodeStarted ensures
    // inner entries activate only after ActivateInternal actually fires - synchronously when prereqs are satisfied
    // immediately, or later via TryActivateDeferred when a leaf fact arrives.
    Instance->PendingActivationContext.IncomingOutcomeTag = IncomingOutcomeTag;

    // For UQuest containers, snapshot this cascade's params into the per-cascade queue. HandleOnNodeStarted drains the
    // queue and fires entry routes for each cascade - necessary so fan-in convergence patterns (multiple upstream
    // outcomes converging at a single deferred Quest) all route correctly when the prereq satisfies. Without this
    // snapshot, only the most-recently-stamped IncomingOutcomeTag would survive, dropping earlier cascades.
    if (UQuest* QuestNode = Cast<UQuest>(Instance))
    {
        QuestNode->PendingEntryActivations.Add(QuestNode->PendingActivationContext);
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

void UQuestManagerSubsystem::ChainToNextNodes(UQuestNodeBase* Node, FGameplayTag OutcomeTag, FName PathIdentity, const FOriginatingEventID& OriginatingEventID, const FQuestObjectiveActivationParams& InheritedForward, const EQuestResolutionSource Source)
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

    // *** WHAT A COMPLETION LEADS TO STILL HAPPENS IF ITS RUN ENDS. *** Everything below runs game code on the spot, and that can end the
    // Quest or the questline this node is in. The rewards, facts, and other questlines this outcome leads to are still due, but nothing
    // starts, stops, or completes in a run that is over. A new game or a loaded save gets none of it. Each step below checks for both.
    const int32 Since = EndingsSoFar;

    // Gather forward params from the completing step (designer-supplied via CompleteObjectiveWithOutcome)
    // and build the OriginChain extension (received chain + this step's tag) so downstream steps see the full history.
    // Seed forward parameters (activation context) from the inherited payload instead of default-constructing.
    // Gathered before anything is published, because a run that ends clears both from the Step.
    FQuestObjectiveActivationParams ForwardPayload = InheritedForward;
    TArray<FGameplayTag> ForwardChain;

    // A Step that its own objective completed passes on what the objective did. One completed from outside passes on what that
    // caller gave, which InheritedForward already holds. The origin chain is the Step's either way.
    if (const UQuestStep* CompletingStep = Cast<UQuestStep>(Node))
    {
        if (Source == EQuestResolutionSource::Graph)
        {
            ForwardPayload = CompletingStep->GetCompletionForwardParams();
        }
        ForwardChain = CompletingStep->GetReceivedRuntimeContext().IncomingParams.OriginChain;
    }
    if (Node->GetContextualTag().IsValid())
    {
        ForwardChain.Add(Node->GetContextualTag());
    }

    if (Node->GetContextualTag().IsValid())
    {
        SetQuestResolved(Node->GetContextualTag(), OutcomeTag, ResolvedPath, Source, OriginatingEventID);
        UnwireStepTriggerSubscriptions(Node->GetContextualTag());
        ClearEnablementWatch(Node->GetContextualTag());   // it ended, so there is nothing left to report about its prerequisites
    }
    if (StateReplacedAt > Since) return;

    // An outside caller's own origin tag and chain show in the event too, when it gave any.
    FQuestEventPayload CallerContext;
    if (Source == EQuestResolutionSource::External)
    {
        static_cast<FQuestContextBase&>(CallerContext) = InheritedForward;
    }
    PublishQuestEndedEvent(Node, OutcomeTag, Source, CallerContext, InheritedForward);
    
    // Thread this node's compiled ContextualTag (as FName) forward as IncomingSourceTag so any Quest destination in the next layer
    // can filter its source-qualified entries against the originator of this outcome.     
    const FName SourceTagName = Node->GetContextualTag().GetTagName();

    // *** ONE ACTIVATION PER DESTINATION PER COMPLETION. *** A destination reachable from BOTH the resolved path and
    // the Any-Outcome route appears in both lists below, and each loop activates unconditionally - so a Grant Rewards
    // node wired to an outcome pin AND to Any Outcome was reached twice and paid twice. Wiring two routes into one node
    // asks for one arrival, not two. Scoped to this call, so a later completion activates the same destination again as
    // normal - this dedupes a single cascade, not the node's lifetime.
    TSet<FName> ActivatedThisCompletion;

    auto StampAndActivate = [&](const FName& DestTagName)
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

        FollowWire(DestTagName, Since, EQuestActivationProvenance::ChainCascade, [&](UQuestNodeBase& Dest)
        {
            Dest.PendingActivationContext.IncomingParams = ForwardPayload;
            Dest.PendingActivationContext.IncomingParams.OriginTag = Node->GetContextualTag();
            Dest.PendingActivationContext.IncomingParams.OriginChain = ForwardChain;
            Dest.PendingActivationContext.IncomingParams.OriginatingEventID = OriginatingEventID;
        }, OutcomeTag, SourceTagName);
    };

    // *** DEACTIVATIONS RUN BEFORE ACTIVATIONS. *** An outcome pin wired to a Deactivate input means "when this
    // resolves, stop that node." Ordered ahead of the chain below so a completion that closes one branch and opens
    // another leaves the board clear before the new content arrives. SetQuestDeactivated's cascade-visited guard
    // makes a destination named by both the path and the Any-Outcome route a no-op the second time.
    auto DeactivateEach = [this, Node, Since](const auto& TagNames)
    {
        for (const FName& Tag : TagNames)
        {
            if (RunEndedSince(Since, Node)) return;   // which ended all of these. One that is active again is in a new run

            const FGameplayTag TargetTag = UGameplayTagsManager::Get().RequestGameplayTag(Tag, false);
            const FGameplayTag CanonicalTarget = ResolveToCanonicalTag(TargetTag);
            if (CanonicalTarget.IsValid()) SetQuestDeactivated(CanonicalTarget, EDeactivationSource::Internal);
        }
    };

    if (const FQuestNodeTagList* PathDeactivations = Node->GetNextNodesToDeactivateByPath().Find(ResolvedPath))
    {
        DeactivateEach(PathDeactivations->NodeTags);
    }
    DeactivateEach(Node->GetNextNodesToDeactivateOnAnyOutcome());

    // Named-outcome path first, then Any Outcome. In each, the exits come before the nodes, so a Quest that completes here has its
    // facts written before the prerequisites of whatever starts next are checked. An exit publishes only what it belongs to: a
    // Step's reaches the questline it was compiled in, and a Linked Questline's reaches the one around that.
    if (const FQuestPathNodeList* PathList = Node->GetNextNodesByPath().Find(ResolvedPath))
    {
        ReachExits(Node, Since, PathList->ResolvedGraphs, PathList->BoundaryCompletions, OriginatingEventID, ForwardPayload);
        for (const FName& Tag : PathList->NodeTags)
        {
            StampAndActivate(Tag);
        }
    }

    ReachExits(Node, Since, Node->GetResolvedGraphsOnAnyOutcome(), Node->GetBoundaryCompletionsOnAnyOutcome(), OriginatingEventID, ForwardPayload);
    for (const FName& Tag : Node->GetNextNodesOnAnyOutcome())
    {
        StampAndActivate(Tag);
    }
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
    if (!FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag) && !DeferredCompletions.Contains(QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestDeactivated: '%s' not active - forwarding deactivate cascade only (pass-through)"), *QuestTag.ToString());
        // A run ending relays nothing: its teardown reaches every node of the run itself.
        if (Source != EDeactivationSource::RunEnded) CascadeDeactivation(QuestTag, Source, EndingsSoFar);
        return;
    }

    // Snapshot Deactivated state before doing the cleanup work. Live/PendingGiver + Deactivated co-occurring is an
    // inconsistent state - normal flow has ActivateNodeByTag clearing Deactivated before SetQuestLive runs, so the
    // two should never be both asserted. If they are (manual fact write, save/load round-trip, race in a callback),
    // we still need to clear Live / PendingGiver - that's the actual point of deactivation. We just skip
    // re-asserting Deactivated (would bump the WorldState ref-count, leaving Deactivated pinned past a future
    // ClearBlocked / similar) and the FQuestDeactivatedEvent re-publish (subscribers already saw the original
    // transition).
    const bool bWasAlreadyDeactivated = FQuestLifecycleQuery::IsDeactivated(WorldState, QuestTag);
    if (bWasAlreadyDeactivated)
    {
        UE_LOG(LogSimpleQuestActivation, Warning,
            TEXT("SetQuestDeactivated: '%s' had Live or PendingGiver AND Deactivated asserted simultaneously - inconsistent state; clearing active facts, skipping Deactivated fact-write + event re-publish"),
            *QuestTag.ToString());
    }
    
    RecentGiverActors.Remove(QuestTag);
    
	const FName TagName = QuestTag.GetTagName();

	UE_LOG(LogSimpleQuestActivation, Log, TEXT("SetQuestDeactivated: '%s' source=%s"),
		*QuestTag.ToString(),
		LexToString(Source));

    const int32 Since = NoteEnded(QuestTag);   // before anything below runs game code

    // Look up node instance early. Needed for DeactivateInternal and context assembly.
    UQuestNodeBase* Node = nullptr;
    if (TObjectPtr<UQuestNodeBase>* NodePtr = LoadedNodeInstances.Find(TagName))
    {
        Node = *NodePtr;
    }

    // PendingGiver cleanup. Don't mutate RegisteredGiverQuestTags - it's the structural "this quest has a giver"
    // set, sticky across the session. After deactivation, the next activation re-engages the giver gate
    // normally because the tag is still in the set.
    if (FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag))
    {
        ClearQuestPendingGiver(QuestTag);
    }

    // Enablement watch cleanup: an offered quest has one, and so does a running Step with prerequisites.
    ClearEnablementWatch(QuestTag);

    // Active node cleanup: Use Node instead of redundant lookup
    if (FQuestLifecycleQuery::IsLive(WorldState, QuestTag))
    {
        if (Node)
        {
            Node->DeactivateInternal(QuestTag);
        }

        // Only Steps clear the Live fact directly. Containers' Live is derived from inner Step state; the cascading
        // deactivation routed through NextNodesToDeactivateOnDeactivation will eventually deactivate inner Steps, and
        // each Step's SetQuestDeactivated walks its ancestors to re-derive container Live. Skipping the direct removal
        // here preserves the invariant that container Live always reflects inner Step state, even briefly between this
        // method and the inner-Step cascade.
        if (!Node || !Node->IsContainerNode())
        {
            RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Live);
        }
        UnwireStepTriggerSubscriptions(QuestTag);
    }

    // Outside the Live check, because an offered Step can hold a completion too, and it keeps its containers and its questline
    // Live just as a running one does. Containers skip the walk - they don't own a Live fact directly to walk away from.
    DropDeferredCompletion(QuestTag);
    StoredOutcomes.Remove(QuestTag);   // its activation was about to use this
    if (Node && Node->IsStepNode())
    {
        DeriveAllAncestorContainersForStep(Cast<UQuestStep>(Node));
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
    if (Source != EDeactivationSource::RunEnded)
    {
        CascadeDeactivation(QuestTag, Source, Since);
    }
}

void UQuestManagerSubsystem::MarkQuestDeactivated(FGameplayTag QuestTag, UQuestNodeBase* Node, EDeactivationSource Source, const FQuestEventPayload& Context)
{
    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Deactivated);
    UnfinishedRuns.Remove(QuestTag);
    if (!QuestSignalSubsystem) return;

    // Publish with context. Caller-supplied Context (from BP request) overlays onto the framework-assembled
    // context when a Node is loaded - Instigator / CustomData / lineage from the request layer in; NodeInfo
    // stays from assembly. No-Node fallback path uses the request Context directly (nothing else to merge).
    if (Node)
    {
        // The manager hears this event as well, and follows the Deactivated output from there (HandleNodeDeactivatedEvent).
        const TGuardValue<int32> ActingGuard(Node->ActingSince, EndingsSoFar);

        FQuestEventPayload EffectiveContext = OverlayCallerContext(AssembleEventContext(Node, FQuestObjectiveTriggerContext()), Context);
        FQuestDeactivatedEvent Event(QuestTag, Source, EffectiveContext);
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, Event);

        // Trigger-side wrap on interruption. Steps only - containers don't host trigger components. FinalContext
        // empty because deactivation has no specific fire driving it; OutcomeTag invalid for the same reason.
        if (Node->IsStepNode())
        {
            FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestTriggerDeactivatedEvent(
                QuestTag, EQuestTriggerEndReason::Interrupted, FGameplayTag(), FQuestObjectiveTriggerContext()));
        }
    }
    else
    {
        // Fallback - no instance loaded under this tag. Single publish preserves observability.
        QuestSignalSubsystem->PublishMessage(QuestTag, FQuestDeactivatedEvent(QuestTag, Source, Context));
    }
}

void UQuestManagerSubsystem::CascadeDeactivation(FGameplayTag QuestTag, EDeactivationSource Source, const int32 Since)
{
    UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());

    // Each compile-time FName is in the source node's compile-context perspective; ResolveToCanonicalTag converts to
    // the perspective IsDeactivated lookups use. Recurses into SetQuestDeactivated, whose visited guard breaks cycles.
    auto DeactivateEach = [this, QuestTag, Source, Since, Node](const auto& TagNames)
    {
        for (const FName& Tag : TagNames)
        {
            if (RunEndedSince(Since, Node, QuestTag)) return;   // which ended all of these. One that is active again is in a new run

            const FGameplayTag TargetTag = UGameplayTagsManager::Get().RequestGameplayTag(Tag, false);
            const FGameplayTag CanonicalTarget = ResolveToCanonicalTag(TargetTag);
            if (CanonicalTarget.IsValid()) SetQuestDeactivated(CanonicalTarget, Source);
        }
    };

    if (Node)
    {
        DeactivateEach(Node->GetNextNodesToDeactivateOnDeactivation());
        return;
    }

    // No instance at this tag, which is the top-level questline case: UQuestlineNode_Entry mints no runtime node, so
    // an asset's identity tag has facts and publishes but nothing to dispatch through. Its Entry routing lives on the
    // asset instead, reachable through the by-identity registry RegisterQuestlineGraph already maintains.
    // BOTH halves run here. The activate half has nowhere else to go either - HandleNodeDeactivatedEvent is
    // subscribed per node, and an identity tag has no subscription to deliver to.
    const TWeakObjectPtr<UQuestlineGraph>* GraphPtr = LiveGraphsByIdentity.Find(QuestTag);
    UQuestlineGraph* Graph = GraphPtr ? GraphPtr->Get() : nullptr;
    if (!Graph) return;

    const int32 ActivateCount = Graph->GetEntryDeactivatedActivateTags().Num();
    const int32 DeactivateCount = Graph->GetEntryDeactivatedDeactivateTags().Num();
    if (ActivateCount == 0 && DeactivateCount == 0) return;

    UE_LOG(LogSimpleQuestActivation, Log,
        TEXT("CascadeDeactivation: questline '%s' - activating %d, cascading deactivation to %d"),
        *QuestTag.ToString(), ActivateCount, DeactivateCount);

    for (const FName& Tag : Graph->GetEntryDeactivatedActivateTags())
    {
        FollowWire(Tag, Since, EQuestActivationProvenance::DeactivationCascade);
    }
    DeactivateEach(Graph->GetEntryDeactivatedDeactivateTags());
}

void UQuestManagerSubsystem::HandleNodeDeactivatedEvent(FGameplayTag Channel, const FQuestDeactivatedEvent& Event)
{
    const FName TagName = Channel.GetTagName();
    TObjectPtr<UQuestNodeBase>* NodePtr = LoadedNodeInstances.Find(TagName);
    if (!NodePtr) return;

    UQuestNodeBase* Node = *NodePtr;
    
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
    // Another subscriber may have heard this event first and ended the run. MarkQuestDeactivated noted when it went out.
    const int32 Since = Node->ActingSince != INDEX_NONE ? Node->ActingSince : EndingsSoFar;
    for (const FName& Tag : Node->GetNextNodesOnDeactivation())
    {
        FollowWire(Tag, Since, EQuestActivationProvenance::DeactivationCascade);
    }
}

void UQuestManagerSubsystem::PublishQuestEndedEvent(const UQuestNodeBase* Node, FGameplayTag OutcomeTag, EQuestResolutionSource Source, const FQuestEventPayload& ExternalContext, const FQuestObjectiveActivationParams& CompleterContext) const
{
    if (!QuestSignalSubsystem || !Node->GetContextualTag().IsValid()) return;

    FQuestObjectiveTriggerContext CompletionCtx;
    if (const UQuestStep* Step = Cast<UQuestStep>(Node); Step && Source == EQuestResolutionSource::Graph)
    {
        CompletionCtx = Step->GetCompletionContext();
    }
    else
    {
        // A container, or a Step completed from outside. Neither has an objective's completion to read, and what a Step still
        // has is left from an earlier one. Copy the attribution the ended event reads from the completer passed in.
        // TriggeredActor names the single actor behind a trigger fire, so it stays empty.
        CompletionCtx.Instigator = CompleterContext.Instigator;
        CompletionCtx.CustomData = CompleterContext.CustomData;
        CompletionCtx.CustomTag  = CompleterContext.CustomTag;
    }

    FQuestEventPayload Context = OverlayCallerContext(AssembleEventContext(Node, CompletionCtx), ExternalContext);
    FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestEndedEvent(Node->GetContextualTag(), OutcomeTag, Source, Context));

    // Trigger-side completion: per-fire Response(Completed) + per-lifecycle Deactivated(Completed). Steps only - containers
    // don't host trigger components. CompletionCtx echoes the fire context the objective drove completion with so trigger
    // subscribers' own-fire filter (TriggeredActor == GetOwner()) resolves on the round trip.
    if (Node->IsStepNode())
    {
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestTriggerResponseEvent(Node->GetContextualTag(), EQuestTriggerResolution::Completed, OutcomeTag, FGameplayTag(), CompletionCtx));
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Node, FQuestTriggerDeactivatedEvent(Node->GetContextualTag(), EQuestTriggerEndReason::Completed, OutcomeTag, CompletionCtx));
    }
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

    // Resolve canonical tags so each placement (standalone + every aliased contextual) gets the give-completion
    // side effects independently. Single-instance case (no LinkedQuestline placements) collapses to one iteration.
    // Without this, a giver firing for a quest reached via a LinkedQuestline would only target the standalone
    // placement and leave the inlined contextual stuck in PendingGiver. RegisteredGiverQuestTags is the structural
    // "this quest has a giver" set, populated at startup and never mutated at runtime; bBypassGiverGate=true on the
    // ActivateNodeByTag below routes past the gate without re-entering PendingGiver while leaving the set intact
    // for the next loop iteration / external re-activation.
    TArray<FGameplayTag> CanonicalTags = StateSubsystem ? StateSubsystem->ResolveCanonicalTags(QuestTag) : TArray<FGameplayTag>{ QuestTag };

    UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleGiveQuestEvent: '%s' - clearing PendingGiver, activating %d placement(s) (CustomData %s, Instigator %s)"),
        *QuestTag.ToString(),
        CanonicalTags.Num(),
        Event.Params.CustomData.IsValid() ? TEXT("populated") : TEXT("empty"),
        Event.Params.Instigator.IsValid() ? *Event.Params.Instigator->GetName() : TEXT("null"));

    // Deduplication by Instance pointer - same rationale as HandleActivationRequest's loop. ResolveCanonicalTags returns
    // multiple entries when input is an alias; for multi-alias-of-single-Instance scenarios all entries resolve
    // to the same pointer and the per-canonical work would be redundantly applied to the same Instance. State
    // writes (ClearQuestPendingGiver) already fan out across perspectives via RemoveStateFactAcrossPerspectives;
    // the attribution block already iterates Instance.GetAssetScopedAliasTags so all perspectives are covered in
    // one iteration. Deduplication keeps multi-PLACEMENT iterations distinct since their pointers genuinely differ.
    TSet<UQuestNodeBase*> SeenInstances;
    for (const FGameplayTag& CanonicalTag : CanonicalTags)
    {
        if (!CanonicalTag.IsValid()) continue;

        UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName());
        if (!Instance) continue;  // Skip canonicals with no loaded instance - avoids ActivateNodeByTag's noisy warning.
        if (SeenInstances.Contains(Instance)) continue;
        SeenInstances.Add(Instance);

        if (Event.Params.Instigator.IsValid())
        {
            // Multi-perspective attribution: a give issued against one perspective tag must attribute the
            // GiverActor regardless of which perspective HandleOnNodeStarted later sees as Node->GetContextual-
            // Tag(). The same logical Step can have a ContextualTag from one graph perspective and aliases from
            // others; ResolveCanonicalTags returns the perspective the give was authored against, which isn't
            // necessarily the Instance's own ContextualTag. Write the giver to every tag the Instance is known
            // by so the lookup hits regardless of which perspective surfaces at the FQuestStartedEvent publish.
            RecentGiverActors.Add(CanonicalTag, Event.Params.Instigator);

            const FGameplayTag InstanceContextualTag = Instance->GetContextualTag();
            if (InstanceContextualTag.IsValid() && InstanceContextualTag != CanonicalTag)
            {
                RecentGiverActors.Add(InstanceContextualTag, Event.Params.Instigator);
            }
            for (const FGameplayTag& AliasTag : Instance->GetAssetScopedAliasTags())
            {
                if (AliasTag.IsValid() && AliasTag != CanonicalTag && AliasTag != InstanceContextualTag)
                {
                    RecentGiverActors.Add(AliasTag, Event.Params.Instigator);
                }
            }
        }

        ClearQuestPendingGiver(CanonicalTag);
        ClearEnablementWatch(CanonicalTag);

        // Mirror of HandleActivationRequest: stash the giver-authored params on the target step so ActivateInternal
        // merges them with the step's authored defaults. Empty Params stamps cleanly. Additive merge preserves the
        // step's defaults in that case.
        if (UQuestStep* Step = Cast<UQuestStep>(Instance))
        {
            Step->PendingActivationContext.IncomingParams = Event.Params;
        }

        ActivateNodeByTag(CanonicalTag.GetTagName(), EQuestActivationProvenance::GiverGate, FGameplayTag(), NAME_None, true);
    }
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
    TSet<UQuestNodeBase*> SeenInstances;
    int32 SuccessfulDispatches = 0;
    for (const FGameplayTag& CanonicalTag : CanonicalTags)
    {
        if (!CanonicalTag.IsValid()) continue;

        UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(CanonicalTag.GetTagName());
        if (!Instance) continue;
        if (SeenInstances.Contains(Instance)) continue;
        SeenInstances.Add(Instance);

        if (UQuestStep* Step = Cast<UQuestStep>(Instance))
        {
            Step->PendingActivationContext.IncomingParams = Event.Params;
        }

        ActivateNodeByTag(CanonicalTag.GetTagName(), EQuestActivationProvenance::ExternalAPI, FGameplayTag(), NAME_None, false, Event.bBypassPrerequisites);
        ++SuccessfulDispatches;
    }
    
    if (SuccessfulDispatches == 0 && QuestSignalSubsystem)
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
    // Resolve input to canonical so the Blocked fact is written at the perspective queries alias-walk to find.
    // Without this, an alias-form input writes State.<alias>.Blocked which no query touches, and the quest
    // appears unblocked everywhere despite the request succeeding. A linked questline's own tag stands for its placement.
    const FGameplayTag QuestTag = ResolvePlacedQuestline(ResolveSingleCanonicalForMutation(Event.GetQuestTag()));
    if (!QuestTag.IsValid() || !WorldState) return;

    // *** EVERY BLOCK IS WRITTEN BEFORE ANY OF THEM IS PUBLISHED. *** A subscriber to the first BLOCKED then finds everything Blocked. One
    // that is Blocked already is left alone: writing the fact twice would take two clears to undo, and BLOCKED says that something changed.
    TArray<FGameplayTag> NewlyBlocked;
    for (const FGameplayTag& Target : GatherBlockTargets(QuestTag, Event.bBlockInnerGraphs))
    {
        if (FQuestLifecycleQuery::IsBlocked(WorldState, Target))
        {
            UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleBlockRequest: '%s' skipped - already blocked"), *Target.ToString());
            continue;
        }
        AddStateFactAcrossPerspectives(Target, EQuestStateLeaf::Blocked);
        NewlyBlocked.Add(Target);
    }

    for (const FGameplayTag& Target : NewlyBlocked)
    {
        if (!FQuestLifecycleQuery::IsBlocked(WorldState, Target)) continue;   // a subscriber to an earlier BLOCKED has cleared this one

        FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, Target, LoadedNodeInstances, FQuestBlockedEvent(Target, Event.Source, Event.Context));

        UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleBlockRequest: '%s' - Blocked fact added, FQuestBlockedEvent published (source=%s)"),
            *Target.ToString(),
            Event.Source == EDeactivationSource::External ? TEXT("External") : TEXT("Internal"));

        // An offered quest can't be given while Blocked, so it stops being Enabled. Subscribers hear BLOCKED, then DISABLED.
        ReevaluateEnablementWatch(Target);
    }

    // Deactivate-side: independent of block-idempotency outcome. Matches USetBlockedNode's "publish both events;
    // each handler's own idempotency decides" pattern, giving graph-driven and event-driven paths parity.
    // HandleDeactivateRequest applies its own already-deactivated guard, so a no-op block + no-op deactivate
    // combination stays silent at both event layers.
    if (Event.bAlsoDeactivate && QuestSignalSubsystem)
    {
        QuestSignalSubsystem->PublishMessage(Tag_Channel_QuestDeactivateRequest,
            FQuestDeactivateRequestEvent(QuestTag, Event.Source, Event.Context));
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleBlockRequest: '%s' - bAlsoDeactivate=true → published DeactivateRequest"),
            *QuestTag.ToString());
    }
}

void UQuestManagerSubsystem::HandleClearBlockRequest(FGameplayTag Channel, const FQuestClearBlockRequestEvent& Event)
{
    // Resolve input to canonical so the Blocked-fact clear lands at the perspective the write went to. A linked questline's own tag
    // stands for its placement.
    const FGameplayTag QuestTag = ResolvePlacedQuestline(ResolveSingleCanonicalForMutation(Event.GetQuestTag()));
    if (!QuestTag.IsValid() || !WorldState) return;

    // *** EVERY BLOCK IS CLEARED BEFORE ANYTHING REACTS TO IT. *** Clearing one Step can complete it on the spot, and what comes next
    // starts right then. If that were still Blocked, it would refuse for good, because Block never defers. One that isn't Blocked is
    // left alone, but what is inside a Quest is cleared even if the Quest itself was open.
    // Deactivated intentionally not cleared: the target's Activate input clears it on re-entry.
    TArray<FGameplayTag> NewlyCleared;
    for (const FGameplayTag& Target : GatherBlockTargets(QuestTag, Event.bUnblockInnerGraphs))
    {
        if (!FQuestLifecycleQuery::IsBlocked(WorldState, Target))
        {
            UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("HandleClearBlockRequest: '%s' skipped - not currently blocked"), *Target.ToString());
            continue;
        }
        RemoveStateFactAcrossPerspectives(Target, EQuestStateLeaf::Blocked);
        NewlyCleared.Add(Target);
    }

    // Multi-channel publish - mirrors HandleBlockRequest's OnAllTagsForRequest path so subscribers on any
    // perspective of this Step (ContextualTag or any AssetScopedAliasTag) receive one callback via the
    // bus's per-subscriber dedupe. Without this, an observer subscribed via one perspective misses unblock
    // events published on a sibling perspective's canonical.
    for (const FGameplayTag& Target : NewlyCleared)
    {
        if (FQuestLifecycleQuery::IsBlocked(WorldState, Target)) continue;   // a subscriber to an earlier UNBLOCKED has Blocked this one again

        FQuestPublish::OnAllTagsForRequest(QuestSignalSubsystem, Target, LoadedNodeInstances, FQuestUnblockedEvent(Target, Event.Source, Event.Context));

        UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleClearBlockRequest: '%s' - Blocked fact cleared, FQuestUnblockedEvent published (source=%s)"),
            *Target.ToString(),
            Event.Source == EDeactivationSource::External ? TEXT("External") : TEXT("Internal"));
    }

    // Now whatever the block was the last thing holding back, which nothing else is coming to wake. Each of these checks the block again
    // for itself, so it doesn't matter if a subscriber above has Blocked something.
    for (const FGameplayTag& Target : NewlyCleared)
    {
        // An offered quest can be given again: ENABLED. Publishes nothing for a running Step, whose prerequisites a block never changes.
        ReevaluateEnablementWatch(Target);

        // A Quest whose prerequisites were met while it was Blocked starts now.
        UQuestNodeBase* Node = LoadedNodeInstances.FindRef(Target.GetTagName());
        if (Node && Node->IsAwaitingPrerequisite()) Node->TryActivateDeferred();
    }

    // A completion that had already been accepted goes through, if its prerequisites hold too.
    if (!NewlyCleared.IsEmpty()) TryFireAllDeferredCompletions();
}

void UQuestManagerSubsystem::HandleResolveRequest(FGameplayTag Channel, const FQuestResolveRequestEvent& Event)
{
    // Resolve input to canonical so every check and write below targets the perspective state facts live at. A linked questline's
    // own tag stands for its placement.
    const FGameplayTag QuestTag = ResolvePlacedQuestline(ResolveSingleCanonicalForMutation(Event.GetQuestTag()));
    if (!QuestTag.IsValid() || !WorldState) return;

    UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());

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
        UQuestStep* Step = Cast<UQuestStep>(Node);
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
    SetQuestResolved(QuestTag, Completion.OutcomeTag, NAME_None, EQuestResolutionSource::External);
    if (QuestSignalSubsystem)
    {
        QuestSignalSubsystem->PublishMessage(QuestTag,
            FQuestEndedEvent(QuestTag, Completion.OutcomeTag, EQuestResolutionSource::External, Event.Context));
    }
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

void UQuestManagerSubsystem::UseStoredOutcome(UQuestNodeBase* Node)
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

    UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    if (!Node)
    {
        ActivateQuestlineGraph(LiveGraphsByIdentity.FindRef(QuestTag).Get(), Completion.CallerParams);
        return;
    }

    FQuestObjectiveRuntimeContext Activation;
    Activation.IncomingParams = Completion.CallerParams;
    Activation.Provenance = EQuestActivationProvenance::ExternalAPI;
    Node->PendingActivationContext = Activation;
    if (UQuest* Quest = Cast<UQuest>(Node)) Quest->PendingEntryActivations.Add(Activation);

    // Not through ActivateNodeByTag, where its Giver, its prerequisites, or a hold would stop it. An earlier activation may still be waiting
    // on those prerequisites, and must not start the quest later.
    Node->CancelDeferredActivation();
    Node->ActivateInternal(QuestTag);
}

void UQuestManagerSubsystem::ResolveActiveQuest(const FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion)
{
    UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());   // null for a questline that was started on its own
    UQuestStep* Step = Cast<UQuestStep>(Node);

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

    // The completion is accepted, so a Step's objective has no more work to do, as when it finishes with prerequisites unmet. A Quest is
    // held here while it waits for its Giver, when nothing inside it is running, or after a load, when it was Blocked at its exit.
    if (Step)
    {
        Step->InterruptObjective();
        if (!FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag)) return;   // the objective's own cleanup ended the Step
    }

    // Replaces any completion it already holds. Asked again straight away, because that cleanup can also be what meets the
    // prerequisites.
    DeferChainToNextNodes(QuestTag, Completion);
    TryFireDeferredCompletion(QuestTag);
}

void UQuestManagerSubsystem::CompleteFromOutside(const FGameplayTag QuestTag, const FGameplayTag OutcomeTag, const FQuestObjectiveActivationParams& CallerParams, const bool bForced)
{
    const int32 Since = NoteEnded(QuestTag);   // first, because everything below can run game code

    UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());

    // A quest that is forced to complete can still say Deactivated from an earlier run. That is over now. For a Quest, finding it again
    // below can then only mean something inside deactivated the Quest just now.
    if (FQuestLifecycleQuery::IsDeactivated(WorldState, QuestTag))
    {
        RemoveStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Deactivated);
    }

    // An offered quest never started, so its history doesn't say yet that it was activated.
    const bool bWasActive = FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag);
    if (Node && QuestStateSubsystem && FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag))
    {
        const FQuestObjectiveRuntimeContext Arrival = Node->PendingActivationContext;
        const double EntryTime = QuestNow();
        RecordArrival(*Node, Arrival, EntryTime);
        QuestStateSubsystem->PublishEntryRecorded(QuestTag, Arrival.IncomingParams.OriginTag, Arrival.IncomingOutcomeTag, EntryTime);
    }

    if (UQuestStep* Step = Cast<UQuestStep>(Node))
    {
        // What activated an offered Step is still waiting for a start that isn't coming. Take it in here. The completion passes its
        // origin chain on, and the Step's next activation must not find it.
        if (FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag))
        {
            Step->ReceivedRuntimeContext = Step->PendingActivationContext;
            Step->PendingActivationContext = FQuestObjectiveRuntimeContext{};
        }

        // A finished Step that is forced to complete again wasn't active. Any other has to be still, after its objective's own cleanup.
        Step->InterruptObjective();
        if (bWasActive && !FQuestLifecycleQuery::HasActiveLifecycle(WorldState, QuestTag)) return;
    }
    else
    {
        EndEverythingInside(QuestTag);
        if (FQuestLifecycleQuery::IsDeactivated(WorldState, QuestTag))
        {
            UE_LOG(LogSimpleQuestActivation, Log,
                TEXT("CompleteFromOutside: '%s' was deactivated by something inside it while that was being ended, so it doesn't complete."),
                *QuestTag.ToString());
            return;
        }
    }

    // The same cleanup can end the run this quest is in, start a new game, or load a save. There is nothing left to complete then.
    if (RunEndedSince(Since, Node, QuestTag)) return;

    // Gone before the quest ends, or a completion it was holding would complete it a second time once its prerequisites are met.
    DropDeferredCompletion(QuestTag);

    FQuestDeferredCompletion Completion;
    Completion.OutcomeTag = OutcomeTag;
    Completion.Source = EQuestResolutionSource::External;
    Completion.bForced = bForced;
    Completion.CallerParams = CallerParams;
    CompleteNow(QuestTag, Completion, Since);
}

void UQuestManagerSubsystem::CompleteNow(const FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion, const int32 Since)
{
    UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());

    // The questline that a Linked Questline places completes with it, and first, as it does when one of that questline's own exits
    // is reached. A questline that was started on its own has no node, so this is all of its completion.
    const FGameplayTag IdentityTag = Node ? Node->GetLinkedInnerIdentityTag() : QuestTag;
    if (IdentityTag.IsValid())
    {
        FQuestGraphResolution Resolution;
        Resolution.GraphTag = IdentityTag;
        Resolution.OutcomeTag = Completion.OutcomeTag;
        PublishGraphResolutions({ Resolution }, Completion.Source, Completion.CallerParams);
    }

    if (Node && !RunEndedSince(Since, Node))
    {
        const TGuardValue<FName> HoldGuard(ForcedThroughHolds, Completion.bForced ? Node->GetContextualTag().GetTagName() : FName());
        ChainToNextNodes(Node, Completion.OutcomeTag, Completion.PathIdentity, MintCascadeEventID(Node), Completion.CallerParams, Completion.Source);
    }
}

void UQuestManagerSubsystem::EndEverythingInside(const FGameplayTag QuestTag)
{
    UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
    const TArray<UQuestNodeBase*> Inside = GatherEverythingInside(QuestTag);

    // The Quest counts as being ended too, so nothing inside can complete it through an exit or start it again in the meantime.
    // EndLifecycles does the same for everything inside.
    TSet<UQuestNodeBase*> Nodes = EndingNodes;
    if (Node) Nodes.Add(Node);
    TSet<FGameplayTag> Questlines = EndingQuestlines;
    Questlines.Add(Node ? Node->GetLinkedInnerIdentityTag() : QuestTag);   // an invalid tag, from an ordinary Quest, matches nothing
    const TGuardValue<TSet<UQuestNodeBase*>> NodesGuard(EndingNodes, Nodes);
    const TGuardValue<TSet<FGameplayTag>> QuestlinesGuard(EndingQuestlines, Questlines);

    FQuestRunTeardownTally Tally;
    EndLifecycles(Inside, {}, true, Tally);

    // The Quest's own loose ends. It may have been activated again and be waiting on a prerequisite, which would start it after it
    // completes. A questline's Live was written when it started, so nothing clears it if nothing in it was active.
    if (Node) Node->EndRun();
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

    AsyncLoadAndActivate<UQuestlineGraph>(this, Event.Graph,
        [this, Params = Event.Params, bRestore = Event.bRestoreFromSave](UQuestlineGraph* Graph)
        {
            if (!Graph)
            {
                UE_LOG(LogSimpleQuestActivation, Warning, TEXT("HandleQuestlineStartRequest: load completed but graph still null"));
                return;
            }
            if (bRestore)
            {
                UE_LOG(LogSimpleQuestActivation, Log, TEXT("HandleQuestlineStartRequest: restoring '%s'"), *Graph->GetName());
                RestoreQuestlineGraph(Graph);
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
}

void UQuestManagerSubsystem::OnAssetRegistryReady()
{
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

void UQuestManagerSubsystem::DeferChainToNextNodes(const FGameplayTag QuestTag, const FQuestDeferredCompletion& Completion)
{
    DropDeferredCompletion(QuestTag);   // the newest completion wins, and the prerequisites are listened to once
    DeferredCompletions.Add(QuestTag, Completion);

    // Both directions. Under a NOT, a fact going AWAY is what meets the prerequisite, and the one-way overload never hears it.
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
    CompleteNow(QuestTag, Completion, EndingsSoFar);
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
    if (CanonicalTag.IsValid()) SetQuestDeactivated(CanonicalTag, Event.Source, Event.Context);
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
    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::Live);
    MarkQuestStarted(QuestTag);

    // Ancestor walk for Steps. Containers' Live state is derived from inner Step state, so a Step
    // transitioning to Live propagates upward: each ancestor container re-derives its Live fact based on whether
    // any of its inner Steps is now Live. Innermost-first ordering means the immediate parent derives first;
    // outer ancestors derive against the now-up-to-date inner state. Non-Step callers (containers passed in by
    // misuse, future node kinds) skip the walk - there's no ancestor chain to traverse for them.
    if (UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName()))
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
        AddStateFactAcrossPerspectives(ContainerTag, EQuestStateLeaf::Live);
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

void UQuestManagerSubsystem::DeriveAllAncestorContainersForStep(UQuestStep* Step)
{
    if (!Step) return;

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

void UQuestManagerSubsystem::SetQuestResolved(FGameplayTag QuestTag, FGameplayTag OutcomeTag, FName PathIdentity, EQuestResolutionSource Source, const
                                              FOriginatingEventID& OriginatingEventID)
{
    if (!WorldState || !QuestTag.IsValid()) return;

    // Layer 1: WorldState boolean-fact layer. State facts are semantically boolean ("has X been asserted?") so each
    // AddFact is guarded against ref-count duplication on convergent or repeat-resolution paths. The resolution
    // registry below (Layer 2) and any downstream chain dispatch driven by the caller are NOT gated here. Quests
    // are allowed to resolve multiple times (stays-Live-after-completion, or deactivate > reactivate > re-resolve), and
    // each fire should append to history and propagate signals normally.
    //
    // Only Steps own a direct Live fact, so only Steps clear it here. For containers, Live is derived from inner
    // Step state by DeriveContainerLive; the container's Live transitions to false naturally when the last inner Step
    // transitions out of Live, whether that Step completed or was deactivated. Skipping the RemoveFact here for containers
    // also gives loopable wrappers correct semantics - the wrapper stays Live
    // across loop iterations as long as inner Steps remain Live, instead of flickering false on each outer outcome's chain
    // processing.
    UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName());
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

    // Each SetQuestResolved call appends to the resolution registry (Layer 2 below) and bumps the WorldState
    // Completed fact's ref-count. Pre-multi-resolution this site guarded against double-add via an !IsCompleted
    // check - that guard predates the explicit "quests resolve multiple times" semantic documented in the layer
    // comment above and erased the per-resolution count the ref-count is meant to carry. Removing the guard
    // restores the count semantic: ref-count == number of resolutions in the current session for this canonical
    // (matches Layer 2's resolution record count).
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

    // Layer 2: rich-record registry. Friend access only; external code can't mutate the registry,
    // but the manager writes it atomically with its own fact updates so the two layers stay consistent.
    // Append-only history: every resolution call records, supporting multi-outcome lifetimes per quest.
    if (UGameInstance* GI = GetGameInstance())
    {
        if (UQuestStateSubsystem* Registry = GI->GetSubsystem<UQuestStateSubsystem>())
        {
            const double Now = QuestNow();
            Registry->RecordResolution(QuestTag, OutcomeTag, PathIdentity, Now, Source, OriginatingEventID);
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
    if (FQuestLifecycleQuery::IsPendingGiver(WorldState, QuestTag))
    {
        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestPendingGiver: '%s' already pending, skipping"), *QuestTag.ToString());
        return;
    }

    AddStateFactAcrossPerspectives(QuestTag, EQuestStateLeaf::PendingGiver);
    UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("SetQuestPendingGiver: '%s'"), *QuestTag.ToString());

    // Ancestor walk for Steps. Container Live derives off any-inner-step-active (Live or PendingGiver), so a Step
    // entering PendingGiver propagates upward: each ancestor container re-derives its Live fact based on whether
    // any inner Step is now active. Mirrors SetQuestLive's pattern. Without this walk, a giver-gated inner Step's
    // ancestor containers stay incorrectly inactive in debug surfaces (halos, prereq examiner) until a Step
    // transitions all the way to Live. Containers don't reach here themselves; they don't own a PendingGiver fact.
    if (UQuestNodeBase* Node = LoadedNodeInstances.FindRef(QuestTag.GetTagName()))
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

void UQuestManagerSubsystem::ReachExits(const UQuestNodeBase* Node, const int32 Since, const TArray<FQuestGraphResolution>& Questlines, const TArray<FQuestBoundaryCompletion>& Quests, const FOriginatingEventID& OriginatingEventID, const FQuestObjectiveActivationParams& Forward)
{
    // Each of these publishes COMPLETED for whatever the exit belongs to, so the run is checked again before each one.
    for (const FQuestGraphResolution& Exit : Questlines)
    {
        if (RunEndedSince(Since, Node)) return;

        // A linked questline completes together with the node that places it, so if that node is Blocked, they wait together. The loop
        // below holds both. One that was started on its own has only its own tag to be Blocked.
        const UQuestNodeBase* Placement = nullptr;
        for (const FQuestBoundaryCompletion& Quest : Quests)
        {
            const UQuestNodeBase* QuestNode = LoadedNodeInstances.FindRef(Quest.WrapperTagName);
            if (QuestNode && QuestNode->GetLinkedInnerIdentityTag() == Exit.GraphTag) Placement = QuestNode;
        }
        const bool bWaits = Placement
            ? FQuestLifecycleQuery::IsBlocked(WorldState, Placement->GetContextualTag())
            : HoldExitWhileBlocked(Exit.GraphTag, Exit.OutcomeTag, Forward);
        if (!bWaits) PublishGraphResolutions({ Exit }, EQuestResolutionSource::Graph, Forward);
    }
    for (const FQuestBoundaryCompletion& Exit : Quests)
    {
        if (RunEndedSince(Since, Node)) return;
        FireWrapperBoundaryCompletion(Exit, OriginatingEventID, Forward);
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

void UQuestManagerSubsystem::FireWrapperBoundaryCompletion(const FQuestBoundaryCompletion& BC, const FOriginatingEventID& OriginatingEventID, const FQuestObjectiveActivationParams& InheritedForward)
{
    const FGameplayTag WrapperTag = UGameplayTagsManager::Get().RequestGameplayTag(BC.WrapperTagName, false);
    if (!WrapperTag.IsValid()) return;

    if (UQuestNodeBase* WrapperNode = LoadedNodeInstances.FindRef(BC.WrapperTagName))
    {
        // An objective's cleanup can reach one of the Quest's exits while the Quest is being ended. Whatever is ending it decides
        // how it ends, so the exit doesn't complete it.
        if (EndingNodes.Contains(WrapperNode))
        {
            UE_LOG(LogSimpleQuestActivation, Log,
                TEXT("FireWrapperBoundaryCompletion: '%s' outcome='%s' ignored - the Quest is being ended, and whatever is ending it decides how."),
                *WrapperTag.ToString(), *BC.OutcomeTag.ToString());
            return;
        }
        if (HoldExitWhileBlocked(WrapperNode->GetContextualTag(), BC.OutcomeTag, InheritedForward)) return;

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
        if (UQuest* WrapperContainer = Cast<UQuest>(WrapperNode); WrapperContainer && OriginatingEventID.IsValid())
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
        SetQuestResolved(WrapperTag, BC.OutcomeTag, NAME_None, EQuestResolutionSource::Graph, OriginatingEventID);
    }
}

void UQuestManagerSubsystem::PublishGraphResolutions(const TArray<FQuestGraphResolution>& Resolutions, EQuestResolutionSource Source, const FQuestObjectiveActivationParams& CompleterContext)
{
    if (Resolutions.IsEmpty()) return;

    UQuestStateSubsystem* StateSubsystem = GetGameInstance() ? GetGameInstance()->GetSubsystem<UQuestStateSubsystem>() : nullptr;
    if (!StateSubsystem) return;

    const int32 Since = EndingsSoFar;
    const double ResolutionTime = QuestNow();
    for (const FQuestGraphResolution& Resolution : Resolutions)
    {
        // An Exit always has an outcome. Resolve Quest can be called without one, and then only the Any Outcome rewards are granted.
        if (!Resolution.GraphTag.IsValid() || (!Resolution.OutcomeTag.IsValid() && Source == EQuestResolutionSource::Graph)) continue;

        // An objective's cleanup can reach an Exit while its questline is being ended. Whatever is ending it decides how it ends.
        if (EndingQuestlines.Contains(Resolution.GraphTag))
        {
            UE_LOG(LogSimpleQuestActivation, Log,
                TEXT("PublishGraphResolutions: '%s' outcome='%s' ignored - the questline is being ended, and whatever is ending it decides how."),
                *Resolution.GraphTag.ToString(), *Resolution.OutcomeTag.ToString());
            continue;
        }

        UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("PublishGraphResolutions: '%s' outcome='%s'"),
            *Resolution.GraphTag.ToString(),
            *Resolution.OutcomeTag.ToString());

        // QSV layer: rich-record registry entry using the Exit's authored OutcomeTag (what the questline
        // resolves WITH), not any upstream cascading path outcome. The outcome doubles as the path identity, the
        // same way a node's resolving pin name does - passing NAME_None here left every questline-level resolution
        // unqueryable by path, so HasResolvedAtPath could answer for a Step but never for the questline holding it.
        const FName GraphPathIdentity = Resolution.OutcomeTag.GetTagName();
        StateSubsystem->RecordResolution(Resolution.GraphTag, Resolution.OutcomeTag, GraphPathIdentity, ResolutionTime, Source);
        if (StateReplacedAt > Since) return;   // a subscriber to RESOLUTION RECORDED started a new game or loaded a save

        // WSV layer: Completed fact write at the asset identity. Asset identities aren't aliased in the
        // current compile model, but AddStateFactAcrossPerspectives handles single-canonical uniformly.
        AddStateFactAcrossPerspectives(Resolution.GraphTag, EQuestStateLeaf::Completed);
        UnfinishedRuns.Remove(Resolution.GraphTag);

        // Per-run resettable mirror, on the same terms SetQuestResolved applies to a node: a resettable-scoped
        // resolution projects its path to a clearable fact so a replay reset can clear it and anything gated on the
        // questline's outcome re-gates honestly. Non-resettable scopes keep registry-only behavior. Without this a
        // questline is the one resolvable thing in the system whose outcome no pin-wired prereq can read.
        //
        // Scope comes from the GRAPH's compile-resolved flag, not from the resolving node. A questline's resolution is
        // published by a utility node (the Exit), and utility instances never receive the per-node bResettableReplay
        // stamp - asking the node here reads false for every questline in the project. Nor can the graph's authored
        // tri-state be read directly: Inherit is the common value and resolving it is a compile-time job.
        const UQuestlineGraph* ResolvedGraph = LiveGraphsByIdentity.FindRef(Resolution.GraphTag).Get();
        if (ResolvedGraph && ResolvedGraph->IsCompiledResettableReplay() && !GraphPathIdentity.IsNone())
        {
            AddPathFactAcrossPerspectives(Resolution.GraphTag, GraphPathIdentity, CompleterContext.OriginatingEventID);
        }
        else if (!ResolvedGraph)
        {
            UE_LOG(LogSimpleQuestActivation, Verbose, TEXT("PublishGraphResolutions: '%s' not in LiveGraphsByIdentity - path mirror skipped."), *Resolution.GraphTag.ToString());
        }

        // Bus publish at the questline asset's tag channel so questline-tag subscribers (Hierarchical or
        // ExactMatch) receive a direct questline-level Ended event. Closes the gap that previously forced
        // questline-tag observers to rely on ancestor-walk delivery from Step-tag publishes (which the
        // ExactMatch routing mode correctly filters out). Payload is minimal - questline-level resolutions
        // don't have a specific completing node to attribute beyond the asset identity itself; adopters
        // who need per-Step context subscribe to Step-tag FQuestEndedEvent (still published via the
        // PublishQuestEndedEvent path on the completing Step's channel).
        //
        // *** ONLY FOR A QUESTLINE NOBODY ELSE ANNOUNCES. *** An EMBEDDED questline is announced by its placement,
        // whose publish now carries the inner identity as one of its channels (FQuestPublish::OnAllNodeTags). Firing
        // again here made two publishes of one completion, and the bus cannot dedupe across publishes - so every
        // subscriber bound at a broad ancestor received a chapter's completion twice, one delivery per publish.
        // LiveGraphsByIdentity holds exactly the graphs activated in their own right, which is exactly the set with
        // no placement to speak for them.
        const bool bStandaloneQuestline = LiveGraphsByIdentity.Contains(Resolution.GraphTag);
        if (QuestSignalSubsystem && bStandaloneQuestline)
        {
            FQuestEventPayload Payload;
            // Resolve Quest's caller may have passed details of its own. An Exit has none to add.
            if (Source == EQuestResolutionSource::External) static_cast<FQuestContextBase&>(Payload) = CompleterContext;
            Payload.NodeInfo.QuestTag = Resolution.GraphTag;
            QuestSignalSubsystem->PublishMessage<FQuestEndedEvent>(
                Resolution.GraphTag,
                FQuestEndedEvent(Resolution.GraphTag, Resolution.OutcomeTag, Source, Payload));
            if (StateReplacedAt > Since) return;
        }
        
        // Questline-level rewards: read the questline's compiled reward map by its identity tag and grant, for this
        // completion, BOTH the set keyed to the resolved outcome AND the Any-Outcome set (which fires regardless of
        // which outcome resolved - the resolution never carries the Any-Outcome tag itself, so it must be consulted
        // explicitly, mirroring how a Grant Rewards node on the Any-Outcome pin fires on every path). Completer forward
        // attribution matches a wired reward node's. The map is keyed by identity FName and flattened from every
        // registered graph's CompiledQuestlineRewards, so a linked questline's rewards resolve here without its source
        // asset (never loaded at runtime) - the one place a questline's whole-questline rewards fire, standalone or embedded.
        if (const FQuestCompiledQuestlineRewards* Compiled = LiveQuestlineRewardsByIdentity.Find(Resolution.GraphTag.GetTagName()))
        {
            FQuestRewardActivationContext RewardIncoming;
            static_cast<FQuestContextBase&>(RewardIncoming) = CompleterContext;
            RewardIncoming.IncomingOutcomeTag = Resolution.OutcomeTag;
            // The QUESTLINE's identity, not the completing Step's - the base copy above brought the Step's lineage across,
            // and a questline reachable through two Exits resolves a second time via a Step on its first.
            RewardIncoming.ResolvingQuestTag = Resolution.GraphTag;

            if (const FQuestRewardSet* Set = Compiled->RewardsByOutcome.Find(Resolution.OutcomeTag); Set && !Set->Rewards.IsEmpty())
            {
                UQuestRewardNode::GrantRewardSet(Set->Rewards, RewardIncoming, QuestSignalSubsystem);
            }
            if (const FQuestRewardSet* AnySet = Compiled->RewardsByOutcome.Find(TAG_Outcome_AnyOutcome.GetTag()); AnySet && !AnySet->Rewards.IsEmpty())
            {
                UQuestRewardNode::GrantRewardSet(AnySet->Rewards, RewardIncoming, QuestSignalSubsystem);
            }
        }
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

    UQuestNodeBase* Instance = LoadedNodeInstances.FindRef(Watch->NodeTagName);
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
        FQuestPublish::OnAllNodeTags(QuestSignalSubsystem, Instance, FQuestPrereqStatusFlippedEvent(QuestTag,
            AssembleEventContext(Instance, FQuestObjectiveTriggerContext()), NewStatus));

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

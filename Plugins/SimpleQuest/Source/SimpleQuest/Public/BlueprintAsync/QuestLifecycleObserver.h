// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Signals/Types/SignalRoutingFlags.h"
#include "Kismet/BlueprintAsyncActionBase.h"
#include "Quests/Types/QuestEventPayload.h"
#include "Quests/Types/QuestEventTypes.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "QuestLifecycleObserver.generated.h"

struct FQuestGiveBlockedEvent;
struct FQuestDisabledEvent;
struct FQuestActivatedEvent;
struct FQuestActivationFailedEvent;
struct FQuestProgressRefusedEvent;
struct FQuestObjectiveTriggerContext;
struct FQuestEnabledEvent;
struct FQuestStartedEvent;
struct FQuestPrereqStatusFlippedEvent;
struct FQuestEndedEvent;
struct FQuestDeactivatedEvent;
struct FQuestBlockedEvent;
struct FQuestUnblockedEvent;
struct FQuestGivenEvent;
struct FQuestProgressEvent;

class USignalSubsystem;
class UWorldStateSubsystem;


/**
 * BP-facing delegate for quest lifecycle events other than completion. Matches the UQuestObserverComponent pattern
 * but carries the full FQuestEventPayload so designers reach TriggeredActor, Instigator, NodeInfo, CustomData
 * without a separate lookup.
 *
 * Linking Questline graphs means that a single node may broadcast events on several tagged channels
 * that each refer to its address in a different graph hierarchy. Subscribers can listen for any
 * ancestor tag in any of those graphs to receive an event broadcast. Both the true event origin and
 * the signal pathway that resulted in event delivery are provided as separate gameplay tags.
 *
 * QuestTag is the canonical event identity (publishing instance's ContextualTag / Stack[0]). It is
 * the address of the event as seen from the perspective of the graph asset instance responsible for
 * originating the event. It may not be a direct descendant of the bound tag.
 *  - It answers: what graph asset and node sent me this event?
 *
 * MatchedChannel is delivery metadata - the channel from this publish set most specific to this
 * subscription's bound tag (longest descendant where the bound tag is a prefix). Guaranteed to be either
 * the bound tag or a descendant of the bound tag.
 *  - It answers: what's the address of this event in the context I cared about?
 *
 * In single-channel publishes the two are equal; in multi-channel publishes (e.g., a Step inlined
 * under multiple LinkedQuestline contexts) they diverge - QuestTag stays canonical across all
 * subscribers, MatchedChannel reflects each subscriber's own perspective. Branch on QuestTag for "what quest
 * instance sent me this"; branch on MatchedChannel for "how was this relevant to my subscription"
 * Mirrors UQuestObserverComponent's delegate contract; same shape, same semantics.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FQuestSubscriptionLifecycleDelegate,
    FGameplayTag, QuestTag, FGameplayTag, MatchedChannel, FQuestEventPayload, Context);

/**
 * Completion variant - adds the OutcomeTag. Designers typically branch on OutcomeTag with a Switch or equality
 * check rather than filtering at subscription time, matching the observer's post-Piece-C pattern. See the
 * lifecycle-delegate doc comment above for the QuestTag vs MatchedChannel contract.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FQuestSubscriptionCompletedDelegate,
    FGameplayTag, QuestTag, FGameplayTag, MatchedChannel, FGameplayTag, OutcomeTag, FQuestEventPayload, Context);

/**
 * Activated variant, shared by OnActivated and OnPrerequisiteStatusFlipped - adds the PrereqStatus payload so designers
 * don't need to query separately. See the lifecycle-delegate doc comment for the QuestTag vs MatchedChannel contract.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FQuestSubscriptionActivatedDelegate,
    FGameplayTag, QuestTag, FGameplayTag, MatchedChannel, FQuestEventPayload, Context, FQuestPrereqStatus, PrereqStatus);

/**
 * Started variant - adds the GiverActor payload. Populated when the quest was given via a giver; null when
 * the quest started from a non-giver activation path. See the lifecycle-delegate doc comment for the QuestTag
 * vs MatchedChannel contract.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FQuestSubscriptionStartedDelegate,
    FGameplayTag, QuestTag, FGameplayTag, MatchedChannel, FQuestEventPayload, Context, AActor*, GiverActor);

/**
 * Give-blocked variant - carries the structured blocker array and the giver actor that initiated the refused
 * attempt. AActor* (raw pointer) for BP friendliness; the underlying TWeakObjectPtr is resolved in the handler
 * before broadcast. See the lifecycle-delegate doc comment for the QuestTag vs MatchedChannel contract.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FQuestSubscriptionGiveBlockedDelegate,
    FGameplayTag, QuestTag, FGameplayTag, MatchedChannel, const TArray<FQuestActivationBlocker>&, Blockers, AActor*, GiverActor);

/**
 * Activation-failed variant - an activation attempt against this quest was refused. Reason carries the
 * EQuestActivationBlocker (UnknownQuest / AlreadyLive / AlreadyPendingGiver / Blocked). AttemptedTagName is the raw
 * FName of the attempted tag and is populated even when QuestTag is invalid, which is the stale-tag UnknownQuest
 * case - read it when you need to report what was asked for rather than what resolved. See the lifecycle-delegate
 * doc comment for the QuestTag vs MatchedChannel contract.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FiveParams(FQuestSubscriptionActivationFailedDelegate,
    FGameplayTag, QuestTag, FGameplayTag, MatchedChannel, FName, AttemptedTagName, EQuestActivationBlocker, Reason,
    FQuestEventPayload, Context);

/**
 * Progress-refused variant - a trigger fire, or the objective's own input, reached a Live quest whose gate isn't open. Blockers
 * carries one entry per distinct blocking condition; TriggerContext identifies what attempted the progress. Partner to
 * GiveBlocked at the run phase, and it shares the Blockers parameter name with it by design. See the lifecycle-delegate doc
 * comment for the QuestTag vs MatchedChannel contract.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_FourParams(FQuestSubscriptionProgressRefusedDelegate,
    FGameplayTag, QuestTag, FGameplayTag, MatchedChannel, const TArray<FQuestActivationBlocker>&, Blockers,
    const FQuestObjectiveTriggerContext&, TriggerContext);

/**
 * Async BP action - "Observe Quest Lifecycle". Subscribes to the lifecycle channels selected via the K2 node's
 * Details-panel checkboxes (or the factory's ExposedEvents bitmask) on the given tag and stays bound until
 * Cancel() is called or the GameInstance is torn down.
 *
 * Because USignalSubsystem publishes hierarchically, subscribing on a parent tag (e.g., "SimpleQuest.Questline.MyLine")
 * receives events from every descendant quest tag - each child's lifecycle will fire this action's output pins.
 * Pins fire once per matching live event, not one-shot.
 *
 * Catch-up: on Activate(), any quest-state fact already asserted for QuestTag at subscription time fires the
 * corresponding pin immediately (mirrors UQuestObserverComponent::RegisterQuestObserver). Catch-up runs once;
 * subsequent events flow through the live subscriptions. Catch-up is also gated by ExposedEventsMask - phases
 * the K2 node didn't expose are skipped.
 *
 * Designers who want tighter lifetime (cancel on BP actor destruction, etc.) should call Cancel() explicitly from
 * EndPlay or equivalent. Otherwise the action lives for the GameInstance's lifetime.
 */
UCLASS(BlueprintType, meta = (ExposedAsyncProxy = "Subscription"))
class SIMPLEQUEST_API UQuestLifecycleObserver : public UBlueprintAsyncActionBase
{
    GENERATED_BODY()

public:
    // ── Offer Phase ───────────────────────────────────────────────────────────────────────────────
    /**
     * Fires when an activation reaches the quest, with or without a giver. PrereqStatus lists its prerequisites; it doesn't
     * cover Block, so for "can be given now", bind OnEnabled.
     */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionActivatedDelegate OnActivated;

    /** Fires when a quest waiting for its giver can be given: its prerequisites are met and it isn't Blocked. */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionLifecycleDelegate OnEnabled;

    /**
     * Fires when an offered quest can no longer be given: a prerequisite stopped being met, or the quest was Blocked.
     * Symmetric partner to OnEnabled.
     */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionLifecycleDelegate OnDisabled;

    /**
     * Fires when a give attempt was refused. Carries blocker array + the giver actor that initiated
     * the attempt. Always-subscribed (not per-attempt one-shot like the giver component's path) - this
     * is the global / observer subscription point for refused gives.
     */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionGiveBlockedDelegate OnGiveBlocked;

    /**
     * Fires when an activation attempt against this quest was refused. Debug-leaning by default; useful for
     * lock-feedback / refusal-fanfare gameplay. Transient - no catch-up, refusals are interaction events rather
     * than recoverable state.
     */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionActivationFailedDelegate OnActivationFailed;

    // ── Run Phase ─────────────────────────────────────────────────────────────────────────────────
    /** Fires when the subscribed quest enters the Live state. Its objectives are bound. */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionStartedDelegate  OnStarted;

    /**
     * Fires when an offered quest's or a running Step's prereqs become met, or stop being met. PrereqStatus says which. No
     * catch-up; OnActivated carries where they stand to start with, and its catch-up carries where they stand now.
     */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionActivatedDelegate OnPrerequisiteStatusFlipped;

    /** Fires on objective progress ticks during the Live phase. Transient: no catch-up. */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionLifecycleDelegate OnProgress;

    /**
     * Fires when a trigger fire, or the objective's own input, reached a Live quest whose gate isn't open (prereq unsatisfied,
     * Blocked state, etc.). The run-phase partner to OnGiveBlocked. Transient - no catch-up.
     */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionProgressRefusedDelegate OnProgressRefused;

    // ── End Phase ─────────────────────────────────────────────────────────────────────────────────
    /** Fires when the subscribed quest resolves with an outcome. */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionCompletedDelegate OnCompleted;

    /** Fires when the subscribed quest is deactivated before completing. */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionLifecycleDelegate OnDeactivated;

    /**
     * Fires when the quest's Blocked state fact transitions from absent to present (SetBlocked utility node activation
     * or BP-driven SetQuestBlocked call). Idempotent: already-blocked re-applications don't fire.
     */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionLifecycleDelegate OnBlocked;

    /**
     * Fires when the quest's Blocked state fact transitions from present to absent (ClearBlocked utility node activation
     * or BP-driven ClearQuestBlocked call). Symmetric partner to OnBlocked. Idempotent: clear-on-already-unblocked
     * doesn't fire. Transient transition; no catch-up.
     */
    UPROPERTY(BlueprintAssignable)
    FQuestSubscriptionLifecycleDelegate OnUnblocked;

    /**
     * Plain C++ initializer used by the BP library's factory wrapper. Not a UFUNCTION - the library owns the
     * BP-facing entry point so UK2Node_AsyncAction's subclass iteration doesn't auto-register a duplicate
     * palette entry for us.
     */
    void InitFromFactory(UObject* InWorldContextObject, FGameplayTag InQuestTag, int32 InExposedEventsMask, ESignalRoutingMode InRouting)
    {
        WorldContextObjectWeak = InWorldContextObject;
        QuestTag = InQuestTag;
        ExposedEventsMask = InExposedEventsMask;
        Routing = InRouting;
    }

    /** Unbind from all channels and mark the action ready to destroy. Safe no-op if already cancelled. */
    UFUNCTION(BlueprintCallable, Category = "Quest|Events")
    void Cancel();

    virtual void Activate() override;

private:
    UPROPERTY() TWeakObjectPtr<UObject> WorldContextObjectWeak;
    FGameplayTag QuestTag;
    int32 ExposedEventsMask = 0;
    /**
     * Per-subscription routing mode applied to every internal SubscribeMessage call. Defaults to
     * Descendants (hierarchical - preserves the prior per-quest-event behavior). Designers narrow via
     * the ObserveQuestLifecycle K2 node's Routing pin when ancestor-walk delivery is noise.
     */
    ESignalRoutingMode Routing = ESignalRoutingMode::Descendants;

    FDelegateHandle ActivatedHandle;
    FDelegateHandle EnabledHandle;
    FDelegateHandle DisabledHandle;
    FDelegateHandle GiveBlockedHandle;
    FDelegateHandle ActivationFailedHandle;
    FDelegateHandle StartedHandle;
    FDelegateHandle PrerequisiteStatusFlippedHandle;
    FDelegateHandle ProgressHandle;
    FDelegateHandle ProgressRefusedHandle;
    FDelegateHandle EndedHandle;
    FDelegateHandle DeactivatedHandle;
    FDelegateHandle BlockedHandle;
    FDelegateHandle UnblockedHandle;

    bool bCancelled = false;

    /**
     * Per-phase "we already broadcast this lifecycle live" guards, keyed by publish-tag (Event.GetQuestTag()
     * - the descendant tag the event published on, not necessarily the QuestTag the subscription was bound to).
     * Catch-up skips any phase that already fired live for a given tag during the one-tick deferral window.
     *
     * Per-tag tracking matters under hierarchical / parent-prefix subscriptions: catch-up fans out across every
     * known descendant via FQuestCatchUpFanout::EnumerateTagsForCatchUp. Without per-tag dedupe, a single
     * descendant firing live during the deferral window would suppress catch-up for every other descendant in
     * the fan-out - under-firing the historical recovery the §1.1 fix exists to deliver.
     *
     * No sets for Disabled / GiveBlocked / Given / PrerequisiteStatusFlipped / Progress / Unblocked - those are transient
     * or don't have catch-up semantics.
     */
    TSet<FGameplayTag> TagsWithLiveActivatedSeen;
    TSet<FGameplayTag> TagsWithLiveEnabledSeen;
    TSet<FGameplayTag> TagsWithLiveStartedSeen;
    TSet<FGameplayTag> TagsWithLiveCompletedSeen;
    TSet<FGameplayTag> TagsWithLiveDeactivatedSeen;
    TSet<FGameplayTag> TagsWithLiveBlockedSeen;

    void HandleActivated(FGameplayTag Channel, const FQuestActivatedEvent& Event);
    void HandleEnabled(FGameplayTag Channel, const FQuestEnabledEvent& Event);
    void HandleDisabled(FGameplayTag Channel, const FQuestDisabledEvent& Event);
    void HandleGiveBlocked(FGameplayTag Channel, const FQuestGiveBlockedEvent& Event);
    void HandleActivationFailed(FGameplayTag Channel, const FQuestActivationFailedEvent& Event);
    void HandleStarted(FGameplayTag Channel, const FQuestStartedEvent& Event);
    void HandlePrerequisiteStatusFlipped(FGameplayTag Channel, const FQuestPrereqStatusFlippedEvent& Event);
    void HandleProgress(FGameplayTag Channel, const FQuestProgressEvent& Event);
    void HandleProgressRefused(FGameplayTag Channel, const FQuestProgressRefusedEvent& Event);
    void HandleEnded(FGameplayTag Channel, const FQuestEndedEvent& Event);
    void HandleDeactivated(FGameplayTag Channel, const FQuestDeactivatedEvent& Event);
    void HandleBlocked(FGameplayTag Channel, const FQuestBlockedEvent& Event);
    void HandleUnblocked(FGameplayTag Channel, const FQuestUnblockedEvent& Event);

    void UnbindAll();
    void RunCatchUp(USignalSubsystem* Signals, UWorldStateSubsystem* WorldState);

    /** Convenience: is the given event flag set in the exposure mask? */
    FORCEINLINE bool IsExposed(EQuestEventTypes Flag) const
    {
        return (ExposedEventsMask & static_cast<int32>(Flag)) != 0;
    }

    USignalSubsystem* ResolveSignalSubsystem() const;
    UWorldStateSubsystem* ResolveWorldStateSubsystem() const;
    UQuestStateSubsystem* ResolveQuestStateSubsystem() const;
};
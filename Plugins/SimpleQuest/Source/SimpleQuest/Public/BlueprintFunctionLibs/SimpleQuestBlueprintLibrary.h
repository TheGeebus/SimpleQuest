// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Events/QuestEventBase.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Quests/Types/QuestEventPayload.h"
#include "Quests/Types/QuestObjectiveActivationParams.h"
#include "Quests/Types/QuestPhase.h"
#include "Quests/Types/QuestRewardPreview.h"
#include "Quests/Types/QuestRoleSourceInfo.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "Settings/SimpleQuestSettings.h"
#include "Subsystems/SignalSubsystem.h"
#include "Utilities/QuestTagComposer.h"
#include "SimpleQuestBlueprintLibrary.generated.h"

class UQuestDisplayData;
class UQuestStateSubsystem;
class UQuestObjective;
class UQuestLifecycleObserver;
class UQuestlineGraph;
class UQuestManagerSubsystem;
class UWorldStateSubsystem;

/**
 * Severity for LogSimpleQuestMessage - the levels a Blueprint actually wants to emit at. A deliberately small subset
 * of ELogVerbosity: no Off (a non-logging "log" call is meaningless) and no Fatal (a Blueprint shouldn't be able to
 * assert the game down). For configuring per-category log thresholds, see EQuestLogVerbosity in SimpleQuestSettings.
 */
UENUM(BlueprintType)
enum class EQuestLogLevel : uint8
{
    Error   UMETA(DisplayName = "Error"),
    Warning UMETA(DisplayName = "Warning"),
    Display UMETA(DisplayName = "Display"),
    Verbose UMETA(DisplayName = "Verbose"),
};

UCLASS()
class SIMPLEQUEST_API USimpleQuestBlueprintLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()
    
public:
    
    /**
     * Subscribe to a quest's lifecycle events. Configure which exec pins to expose via the checkboxes in
     * the Details panel - defaults to On Enabled / On Started / On Completed; opt in to others as needed.
     *
     * Available events organized by phase:
     *
     *  Offer phase:
     *   - On Activated - an activation reached the quest, with or without a giver. Prereq Status lists its prereqs.
     *   - On Enabled - a quest waiting for its giver can be given: its prereqs are met and it isn't Blocked.
     *   - On Disabled - an offered quest can no longer be given: a prereq stopped being met, or the quest was Blocked.
     *   - On Give Blocked - a give attempt was refused. Blockers carries the structured reasons.
     *   - On Activation Failed - an activation attempt was refused. Reason says why; Attempted Tag Name is
     *     populated even when Quest Tag is empty, which is the stale-tag Unknown Quest case.
     *
     *  Run phase:
     *   - On Started - quest entered Live state; objectives are bound and ticking.
     *   - On Prerequisite Status Flipped - the prereqs became met, or stopped being met. Prereq Status says which. Covers
     *     an offered quest too, from On Activated until it is given, and a running Step until it ends.
     *   - On Progress - objective progress tick.
     *   - On Progress Refused - a trigger fire, or the objective's own input, reached a Live quest whose gate isn't open.
     *     Run-phase partner to On Give Blocked, and it shares the same Blockers pin.
     *
     *  End phase:
     *   - On Completed - quest resolved with an outcome. Outcome Tag tells you which (Victory / Defeat / etc.). It can come
     *     without On Started, because Resolve Quest can complete a quest that never started.
     *   - On Deactivated - quest was interrupted before completing.
     *   - On Blocked - Blocked-state fact transitioned absent → present (SetBlocked utility node fired).
     *   - On Unblocked - Blocked-state fact transitioned present → absent (ClearBlocked utility node fired).
     *
     * Subscribe at any tag - pass a leaf to watch one quest, or a parent like SimpleQuest.Questline.MyLine to
     * receive events from every descendant under it. With LinkedQuestline graphs you can also subscribe at
     * any of an inlined node's perspectives (its standalone form OR any inlining context's form). Quest Tag
     * output gives the canonical event identity (where the event originated); Matched Channel output gives
     * the address relative to what you subscribed to.
     *
     * Catch-up: if the quest already reached one of these STATES before you subscribed, the matching pin fires
     * immediately on bind, so late binders aren't left waiting on something that already happened. This covers
     * On Activated, On Enabled, On Started, On Completed, On Deactivated and On Blocked - the events backed by
     * a state fact that can be read back. The rest are transient: On Disabled, On Give Blocked, On Activation
     * Failed, On Prerequisite Status Flipped, On Progress, On Progress Refused, and On Unblocked describe a moment
     * rather than a state, so there is nothing to replay and they only ever fire live. The replayed On Activated
     * carries where the prereqs stand now in Prereq Status.
     *
     * Context output carries the full event payload - Triggered Actor, Instigator, Node Info, Custom Data -
     * so you don't need a separate lookup for who triggered the event or what payload came with it.
     *
     * The subscription persists until you call Cancel on the returned node or the Game Instance tears down.
     * Typical pattern: bind in Begin Play, wire pins, optionally call Cancel from End Play for per-actor lifetime.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Events",
    meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject",
            HidePin = "WorldContextObject,ExposedEvents", DefaultToSelf = "WorldContextObject",
            DisplayName = "Observe Quest Lifecycle"))
    static UQuestLifecycleObserver* ObserveQuestLifecycle(
        UObject* WorldContextObject,
        UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag,        
        UPARAM(meta = (Bitmask, BitmaskEnum = "/Script/SimpleQuest.EQuestEventTypes")) int32 ExposedEvents = 0,
        ESignalRoutingMode Routing = ESignalRoutingMode::Descendants);

    /**
     * C++ one-liner for subscribing to a quest event. Resolves the SignalSubsystem from the world context, subscribes
     * the listener/callback on QuestTag, returns the FDelegateHandle for explicit unbind. Returns an invalid handle if
     * the subsystem can't be resolved or the tag isn't registered. Same silent-failure contract as the BP async action.
     *
     * Unlike the BP async action, it doesn't catch up. The callback hears what is published after you subscribe, so if you
     * can subscribe late, ask for the quest's current state as well.
     *
     * TEvent is constrained by the CQuestEvent concept to any FQuestEventBase-derived struct published on the quest's
     * tag channel: FQuestStartedEvent, FQuestEndedEvent, FQuestEnabledEvent, FQuestDeactivatedEvent, etc. Passing an
     * unrelated type fails to compile with a clear concept-violation diagnostic.
     */
    template<CQuestEvent TEvent, typename TObject>
    static FDelegateHandle SubscribeToQuestEvent(UObject* WorldContextObject, const FGameplayTag& QuestTag, TObject* Listener, void (TObject::* Callback)(FGameplayTag, const TEvent&))
    {
        if (!FQuestTagComposer::IsTagRegisteredInRuntime(QuestTag)) return FDelegateHandle();
        if (USignalSubsystem* Signals = GetSignalSubsystem(WorldContextObject))
        {
            return Signals->SubscribeMessage<TEvent>(QuestTag, Listener, Callback);
        }
        return FDelegateHandle();
    }
    
    /** Companion unbind: pairs with SubscribeToQuestEvent's returned handle. Safe no-op if the handle is invalid. */
    static void UnsubscribeFromQuestEvent(UObject* WorldContextObject, const FGameplayTag& QuestTag, FDelegateHandle Handle);

    // -------------------------------------------------------------------------------------------------------------
    // Quest state queries: read directly from WorldState and/or QuestState
    // -------------------------------------------------------------------------------------------------------------

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static bool IsQuestLive(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static bool IsQuestCompleted(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static bool IsQuestPendingGiver(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag);

    /** True when any hold currently reaches QuestTag, whether placed on it or on a container above it. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static bool IsQuestAdvancementHeld(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag);

    /** Reasons for every hold reaching QuestTag. For UI, and for finding out why a pause will not end. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static TArray<FName> GetActiveHoldReasons(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag);
    
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static bool IsQuestBlocked(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static bool IsQuestResolvedWith(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag, UPARAM(meta = (Categories = "SimpleQuest.Outcome"))FGameplayTag OutcomeTag);

    // -------------------------------------------------------------------------------------------------------------
    // Ordering - one answer to "which of these comes first", shared by every surface that shows quest content.
    // -------------------------------------------------------------------------------------------------------------

    /**
     * True when A should be shown before B. The same rule every other surface uses: an ancestor precedes its
     * descendants; otherwise the two ancestors where the tags diverge decide, by Order Bias first, then by where the
     * graph puts them, then by name read with numbers as numbers so Chapter_10 follows Chapter_9.
     *
     * Use this to keep a list SORTED rather than in arrival order. A display that appends as events land is showing
     * the order the player happened to reach things, which is not the order the content was authored in - and the
     * two visibly disagree after a save is reloaded, because a restore delivers everything at once.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Ordering", meta = (WorldContext = "WorldContext", DisplayName = "Sorts Before"))
    static bool QuestSortsBefore(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag A, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag B);

    /**
     * Where NewTag belongs in a list that is already in this order - 0 for the front, OrderedTags.Num() for the end.
     * Hand it the tags of the rows you already have, top to bottom, and insert the new row at the index it returns.
     *
     * Exists so a display does not have to write the comparison loop in Blueprint. It assumes OrderedTags is already
     * sorted; feed it an unsorted list and the result is meaningless rather than wrong-but-close.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Ordering", meta = (WorldContext = "WorldContext", DisplayName = "Find Sorted Insert Index"))
    static int32 FindSortedInsertIndex(const UObject* WorldContext, const TArray<FGameplayTag>& OrderedTags, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag NewTag);
    
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static int32 GetQuestCompletionCount(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag);

    /**
     * Where QuestTag is in its lifecycle right now: the phase (Not Reached / Activated / Started / Deactivated / Completed) plus
     * the flags that coexist with it - Enabled, Blocked, has started, has resolved, latest outcome. The same read the catch-up
     * pass makes for a late observer, so a status line built from this and one built from events agree. Prefer it to composing
     * Is Quest Live / Is Quest Completed / Is Quest Pending Giver by hand.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static FQuestPhaseSnapshot GetQuestPhase(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag);

    /**
     * The known quest tags exactly one level below Parent Tag, one per node, in canonical spelling, in authored order: a
     * container's steps, a questline's top-level nodes, a linked placement's inner content. Authored order is the order Is
     * Quest Before uses: the graph's own progression, with Order Bias applied. Registration, not state - a child that has
     * never been reached is listed all the same; ask Get Quest Phase for its state. Empty for an unknown parent or a leaf.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static TArray<FGameplayTag> GetChildQuestTags(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag ParentTag);

    /**
     * Seconds of play on the quest clock: continuous across level changes and saved games, zero at a new game, not
     * advancing while paused. Every timestamp the framework records is in this domain, so "how long ago" is this minus
     * the stamp - across a save as well as within a session.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|State", meta = (WorldContext = "WorldContext"))
    static double GetQuestTime(const UObject* WorldContext);
    
    // -------------------------------------------------------------------------------------------------------------
    // Source registry queries - find "which Giver / Trigger / Observer in the world handles this?" without maintaining a
    // parallel tag → actor registry. Queries alias-walk via the existing QuestStateSubsystem canonical-resolution
    // infrastructure - a result surfaces regardless of whether the query was authored against the canonical or an alias form.
    // -------------------------------------------------------------------------------------------------------------

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Source", meta = (WorldContext = "WorldContext"))
    static TArray<FQuestRoleSourceInfo> GetActiveTriggersForTag(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QueryTag);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Source", meta = (WorldContext = "WorldContext"))
    static TArray<FQuestRoleSourceInfo> GetActiveGiversForTag(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QueryTag);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Source", meta = (WorldContext = "WorldContext"))
    static TArray<FQuestRoleSourceInfo> GetActiveObserversForTag(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QueryTag);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Source", meta = (WorldContext = "WorldContext"))
    static UQuestObjective* GetActiveObjectiveForTag(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QueryTag);
    
    // -------------------------------------------------------------------------------------------------------------
    // Quest Rewards
    // -------------------------------------------------------------------------------------------------------------

    /**
     * Cold twin of GetAdvertisedRewards - everything a tag pays, both channels, read off a questline ASSET with no
     * running game. For catalog UI (quest-giver hub, bounty board) showing what a quest pays before it is accepted.
     * Viewer-dependent rewards compute off the compiled template; a cold catalog may pass null.
     *
     * *** RETURN TYPE CHANGED IN 0.8.1 *** from a flat array to the same outcome-keyed map the live query returns.
     * Blueprints calling the old form fail on a pin type mismatch rather than quietly receiving a different shape.
     */
    UFUNCTION(BlueprintCallable, Category = "Quest|Rewards")
    static TMap<FGameplayTag, FQuestRewardPreviewList> GetAdvertisedRewardsFromAsset(const UQuestlineGraph* Questline, FGameplayTag Tag, AActor* Viewer);

    /**
     * Everything a tag pays on completion, keyed by outcome - rewards wired into the graph AND the questline's own
     * completion rewards, in one answer. Pass a Step, a container, a linked placement, or a questline identity; the
     * framework resolves which channels apply.
     *
     * SimpleQuest.Outcome.AnyOutcome is a key in its own right, NOT duplicated into the named outcomes: completing with
     * outcome X pays X's list PLUS the Any-Outcome list, which is exactly how delivery grants them. Summing one
     * outcome's list with the Any-Outcome list is the total for that completion; summing the whole map is not a total
     * anyone receives.
     *
     * Each preview carries SourceTag, so a merged list can still be traced back to what pays it.
     */
    UFUNCTION(BlueprintCallable, Category = "Quest|Rewards", meta = (WorldContext = "WorldContext"))
    static TMap<FGameplayTag, FQuestRewardPreviewList> GetAdvertisedRewards(const UObject* WorldContext, FGameplayTag Tag, AActor* Viewer);
    
    /**
     * The rewards a completing node advertises for a specific outcome - the rewards on that outcome's path, plus (unless
     * bIncludeAnyOutcome is false) the any-outcome rewards, since the any-outcome route fires on every completion.
     * Computes each preview live; querying never grants.
     * 
     * @param WorldContext      world context for resolving the quest system
     * @param ContentTag        the Step or container whose advertised rewards you want
     * @param OutcomeTag        the outcome to preview (a registered outcome tag; static-outcome paths only)
     */
    UFUNCTION(BlueprintCallable, Category = "Quest|Rewards", meta = (WorldContext = "WorldContext"))
    static TArray<FQuestRewardPreview> GetAdvertisedRewardsForOutcome(const UObject* WorldContext, FGameplayTag ContentTag, FGameplayTag OutcomeTag, AActor* Viewer, bool bIncludeAnyOutcome = true);

    // -------------------------------------------------------------------------------------------------------------
    // Display data queries - lookup the display data associated with a given quest tag.
    // -------------------------------------------------------------------------------------------------------------

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Display", meta = (WorldContext = "WorldContext"))
    static FText GetQuestDisplayNameText(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QueryTag);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Display", meta = (WorldContext = "WorldContext"))
    static FText GetQuestDescriptionText(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QueryTag);

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleQuest|Display", meta = (WorldContext = "WorldContext"))
    static UQuestDisplayData* GetQuestDisplayDataAsset(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QueryTag);
    
    // -------------------------------------------------------------------------------------------------------------
    // Quest actions: publish to the signal bus; designer never touches the bus
    //
    // Each action accepts an optional payload - Context (FQuestEventPayload) for lifecycle-control ops carries
    // attribution data (Instigator / CustomData / OriginTag / OriginChain) that the manager threads through into
    // the resulting lifecycle event's Payload field; Params (FQuestObjectiveActivationParams) for activation-side
    // ops carries Authored override + Dynamic context stamped onto the destination Step's activation. BP pins are
    // optional via AutoCreateRefTerm; callers that don't supply one publish with an empty payload.
    // -------------------------------------------------------------------------------------------------------------

    /**
     * Ends a quest that is running or offered by a giver, without completing it. A running objective is told it was Interrupted,
     * observers hear On Deactivated, and whatever the quest's Deactivated output is wired to happens. The quest can be activated
     * again later. On a quest that isn't active, only the Deactivate inputs wired after it are followed.
     *
     * A Quest, or a questline, is only as active as what is inside it, and by default its graph decides what deactivating it ends: the
     * deactivation goes to whatever its Deactivated output is wired to, on the Quest node and on the Start node inside it. If anything
     * inside is still running after that, the Quest is not deactivated: nobody hears On Deactivated for it, and the log says what kept
     * it running.
     *
     * @param QuestTag                 The quest to end. For a Linked Questline, the questline's own tag works too, if it is placed only once.
     * @param Payload                  Extra details for whoever hears that the quest was deactivated.
     * @param bDeactivateInnerGraphs   For a Quest or a questline: end everything inside it first, whatever its graph is wired to do. Each
     *                                 thing that was running publishes On Deactivated, then the Quest does, and nothing wired to a
     *                                 Deactivated output happens for any of them. Makes no difference for a Step.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext", AutoCreateRefTerm = "Payload", AdvancedDisplay = "bDeactivateInnerGraphs"))
    static void DeactivateQuest(const UObject* WorldContext,
        UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag,
        const FQuestEventPayload& Payload = FQuestEventPayload(),
        bool bDeactivateInnerGraphs = false);

    /**
     * Accepts a quest that a giver is offering, and starts it. If the quest isn't being offered, is Blocked, or has prerequisites that
     * aren't met, the give is refused: observers hear On Give Blocked with the reasons, and the offer stays open.
     *
     * @param QuestTag   The quest to give.
     * @param Params     Extra details for the quest's objective, such as who gave it (Instigator).
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext", AutoCreateRefTerm = "Params"))
    static void GiveQuest(const UObject* WorldContext,
        UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag,
        const FQuestObjectiveActivationParams& Params = FQuestObjectiveActivationParams());

    /**
     * Activates a Step or a Quest directly, as if the graph had reached it. One that has a giver is offered instead of started. A Quest
     * whose prerequisites aren't met starts once they are. If the quest is Blocked or already active, observers hear On Activation
     * Failed. Its questline has to be loaded, so use Start Questline to begin one.
     *
     * @param QuestTag               The Step or Quest to activate.
     * @param Params                 Extra details for the quest's objective, such as who caused this (Instigator).
     * @param bBypassPrerequisites   Start a Quest even if its prerequisites aren't met. Makes no difference for a Step, which starts
     *                               either way, because its prerequisites gate its progress instead.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext", AutoCreateRefTerm = "Params"))
    static void ActivateQuest(const UObject* WorldContext,
        UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag,
        const FQuestObjectiveActivationParams& Params = FQuestObjectiveActivationParams(),
        bool bBypassPrerequisites = false);

    /**
     * Locks a Step, a Quest, or a questline until Clear Quest Blocked unlocks it. While it is Blocked, nothing can start it or give it,
     * and if it is running, it stays running but can't progress or complete. Whatever the block refuses isn't tried again when the block
     * is cleared. To pause what comes next and then let it go on, use Hold Quest Advancement instead.
     *
     * @param QuestTag            The quest to block. For a Linked Questline, the questline's own tag works too, if it is placed only once.
     * @param Payload             Extra details for whoever hears that the quest was blocked.
     * @param bAlsoDeactivate     Also end the quest if it is running or offered, as Deactivate Quest does. For a Quest, that reaches as
     *                            far as the block: with Block Inner Graphs checked, everything inside is ended too. Unchecked, the Quest's
     *                            graph decides, and a Quest with something still running inside is not deactivated.
     * @param bBlockInnerGraphs   Also block every Step and Quest inside this one, at any depth. When unchecked, what is already running
     *                            inside goes on, but the Quest can't start again, and it doesn't complete until the block is cleared.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext", AutoCreateRefTerm = "Payload"))
    static void SetQuestBlocked(const UObject* WorldContext,
        UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag,
        const FQuestEventPayload& Payload = FQuestEventPayload(),
        bool bAlsoDeactivate = false,
        bool bBlockInnerGraphs = true);

    /**
     * Unlocks a quest that was Blocked. A give that the block was refusing works again, and a completion that had already been accepted
     * goes through. Nothing that was refused while the quest was Blocked is tried again.
     *
     * @param QuestTag              The quest to unblock. For a Linked Questline, the questline's own tag works too, if it is placed only once.
     * @param Payload               Extra details for whoever hears that the quest was unblocked.
     * @param bUnblockInnerGraphs   Also unblock every Step and Quest inside this one, at any depth, even one that was blocked on its own.
     *                              To lock a Step in a way that survives this, give it a prerequisite instead.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext", AutoCreateRefTerm = "Payload"))
    static void ClearQuestBlocked(const UObject* WorldContext,
        UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag,
        const FQuestEventPayload& Payload = FQuestEventPayload(),
        bool bUnblockInnerGraphs = true);

    /**
     * Makes prerequisites forget how a quest finished, and which of its Start node's pins have fired, so that content waiting on either is
     * locked again until it happens once more. Only prerequisites on content with Resettable Replay turned on are affected. The quest's
     * history and completion count are kept, and nothing happens while the quest is running.
     *
     * @param QuestTag   The Step, Quest, or questline to forget. What is inside a Quest isn't touched.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext"))
    static void ResetQuestRunState(const UObject* WorldContext,
        UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag);

    /**
     * Completes a Step, a Quest, or a questline with the outcome you pass, as if it had finished on its own: its rewards are granted
     * and what comes next starts. What happens depends on how far the quest has got:
     *   - Running, or offered by a giver: it completes now. A running objective is told it was Interrupted, and everything still
     *     active inside a Quest is deactivated first.
     *   - Not activated yet: the outcome is stored. When something activates the quest, it completes with that outcome right away.
     *     Saves keep the stored outcome.
     *   - Already finished: nothing happens, and the log shows a Warning.
     *
     * If the quest's prerequisites still gate it, the completion waits until they're met. If the quest is Blocked, the call is
     * refused, so clear the block first. A hold on the quest delays what comes next.
     *
     * @param QuestTag                  The quest to complete.
     * @param OutcomeTag                The outcome it completes with. If you leave it empty, only what is wired to Any Outcome happens.
     * @param bForceForwardActivation   Complete the quest now, without waiting for prerequisites or a hold. A quest that was never
     *                                  activated is activated first, and a finished one completes again, rewards included. A Blocked
     *                                  quest still refuses.
     * @param Payload                   Extra details for whoever hears that the quest completed, and for whatever starts next.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext", AutoCreateRefTerm = "Payload"))
    static void ResolveQuest(const UObject* WorldContext,
        UPARAM(meta = (Categories = "SimpleQuest.Questline")) FGameplayTag QuestTag,
        UPARAM(meta = (Categories = "SimpleQuest.Outcome")) FGameplayTag OutcomeTag,
        bool bForceForwardActivation = false,
        const FQuestEventPayload& Payload = FQuestEventPayload());

    /**
     * Starts a questline from its Start node, loading it first if it isn't loaded. One that has already run starts again only if its
     * Resettable Replay is on. A Blocked questline refuses to start, and observers hear On Activation Failed.
     *
     * @param QuestlineGraph   The questline to start.
     * @param Params           Extra details for the objectives it starts with, such as who caused this (Instigator).
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext", AutoCreateRefTerm = "Params"))
    static void StartQuestline(const UObject* WorldContext, TSoftObjectPtr<UQuestlineGraph> QuestlineGraph,
        const FQuestObjectiveActivationParams& Params = FQuestObjectiveActivationParams());
    
    /**
     * End a questline's current run and keep its history. Everything the run has in progress is torn down: objectives in
     * play, steps waiting on a giver or a prerequisite, held advancement, and any outcome that Resolve Quest stored for
     * later. Nothing wired to a Deactivated output fires, and observers hear a Deactivated event whose Source is Run
     * Ended. What the run already did stays done - Started,
     * Completed, and its resolution history are untouched, so anything you derive from them (a level unlock, say) survives.
     *
     * For a questline that lives entirely inside one level: call this from that level's End Play, while the level's actors
     * still exist, once for each questline the level owns. Whether the questline can START again afterward is its own
     * Resettable Replay setting, so turn that on for content meant to run more than once. A questline that isn't loaded has
     * no run, so calling this on one does nothing; while a loaded save is waiting to restore, it is skipped.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext"))
    static void EndQuestlineRun(const UObject* WorldContext, TSoftObjectPtr<UQuestlineGraph> QuestlineGraph);
    
    /**
     * Restore a questline from a loaded save. Call AFTER Apply Snapshot (on the Quest State subsystem) has restored the
     * quest facts and history - this rebuilds the objectives the save recorded as in-progress, without re-running the
     * questline from its start. Safe to call on every questline graph in your game on load; graphs that weren't in
     * progress simply stay dormant. The load-time counterpart to Start Questline.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Actions", meta = (WorldContext = "WorldContext"))
    static void RestoreQuestline(const UObject* WorldContext, TSoftObjectPtr<UQuestlineGraph> QuestlineGraph);

    /**
     * Capture all SimpleQuest runtime state into a snapshot ready to embed in your save. Records the quest facts,
     * history, which questline graphs are in play, AND what is still waiting, such as an outcome that Resolve Quest
     * stored - so Restore Quest State can rebuild everything without you listing assets. Embed the returned struct in
     * your USaveGame and write it with Save Game to Slot.
     *
     * Call it whenever you like, even from inside a quest event. If more was about to happen, such as the quests that a
     * completion leads to, the game you load carries on from there. Only SimpleQuest's own work carries on. Anything
     * your own handler does after this call isn't part of the save.
     *
     * Holds aren't saved. The game you are playing keeps them, but in the one you load, whatever they delayed goes ahead.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Save Load", meta = (WorldContext = "WorldContext"))
    static FSimpleQuestSaveSnapshot CaptureQuestState(const UObject* WorldContext);

    /**
     * Restore SimpleQuest from a snapshot loaded out of your save. Applies the saved facts + history, then rebuilds the
     * in-progress objectives for every questline graph the snapshot recorded - no need to know which assets were active.
     * Call on load (after Load Game from Slot); it replaces starting your questlines fresh.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Save Load", meta = (WorldContext = "WorldContext"))
    static void RestoreQuestState(const UObject* WorldContext, const FSimpleQuestSaveSnapshot& Snapshot);

    /**
     * Restore the quest DATA from a snapshot (facts + history) and remember which graphs to rebuild. Call on load BEFORE
     * you open your gameplay level, so the level's actors register against restored data and re-sync for free. Then either
     * let bRestoreOnNextLevelLoad rebuild the questlines automatically when your level opens, or call Restore Quest Graphs
     * yourself once it's up. (For an in-place quick-load with no level change, use Restore Quest State instead.)
     *
     * @param Snapshot                  The data to apply to the World State and Quest State Subsystems: typically an
     *                                  FSimpleQuestSaveSnapshot struct embedded in a custom save game object.
     * @param bRestoreOnNextLevelLoad   When true, the questlines rebuild automatically the moment your next level finishes
     *                                  loading - no Restore Quest Graphs node needed anywhere. Leave false to drive it yourself.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Save Load", meta = (WorldContext = "WorldContext"))
    static void ApplyQuestSnapshot(const UObject* WorldContext, const FSimpleQuestSaveSnapshot& Snapshot, bool bRestoreOnNextLevelLoad = false);

    /**
     * Rebuild the in-progress questlines remembered by the most recent Apply Quest Snapshot - call this in your gameplay
     * level's startup, in the same place a new game would start its questlines. Takes no arguments: the save already
     * recorded which graphs were active, so you never enumerate them.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Save Load", meta = (WorldContext = "WorldContext"))
    static void RestoreQuestGraphs(const UObject* WorldContext);
    
    /**
     * Return SimpleQuest to a new game without restarting the application: every questline's run ends, and all quest facts,
     * quest history, and quest time are cleared. Call it when the player starts a new game from your menus, before starting
     * any questline. Game facts you keep in World State are cleared with the rest, so restore anything meant to outlive a
     * playthrough (a profile's unlocks, say) from its own save afterward. Like loading a save, this replaces state without
     * announcing each change, so refresh any UI that outlives the level change.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Save Load", meta = (WorldContext = "WorldContext"))
    static void ResetQuestState(const UObject* WorldContext);
    
    /**
     * Pauses quest advancement under QuestTag until every hold on it is released. Holding a container holds everything
     * inside it; holding a questline's identity tag holds the whole questline.
     *
     * CALL THIS FROM THE COMPLETION EVENT ITSELF, not from something the completion event schedules. The hold has to
     * exist before the cascade activates the next node, and both happen in the same synchronous call. A Delay, a
     * timer, or an async callback all return control first - by then the next node is already live.
     * The usual shape is: hold on the completion event, start the audio, release in the audio's finished callback.
     * The hold is what makes that second yield safe.
     *
     * Resolve Quest gets past a hold if you check Force Forward Activation: what the quest it completes leads to starts
     * at once. The hold stays on, and still delays everything else.
     *
     * SERVER-SIDE. In a networked game a client sees the completion only after the server has already advanced.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Advancement", meta = (WorldContext = "WorldContext"))
    static FQuestAdvancementHold HoldQuestAdvancement(const UObject* WorldContext, UPARAM(meta = (Categories = "SimpleQuest.Questline"))FGameplayTag QuestTag, FName Reason, bool bHoldDeactivation = true);

    /** Releases one hold. Advancement resumes only when the last hold on a tag clears. Releasing twice is harmless. */
    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Advancement", meta = (WorldContext = "WorldContext"))
    static void ReleaseQuestAdvancement(const UObject* WorldContext, const FQuestAdvancementHold& Hold);

    // -------------------------------------------------------------------------------------------------------------
    // Logging - write into SimpleQuest's "Module" log category from Blueprints at a chosen verbosity. Print String is
    // fixed at Display; this lets BP diagnostics surface as Warning/Error and honor the per-category verbosity set in
    // Project Settings → Simple Quest → Logging.
    // -------------------------------------------------------------------------------------------------------------

    UFUNCTION(BlueprintCallable, Category = "SimpleQuest|Debug", meta = (DisplayName = "Log Simple Quest Message"))
    static void LogSimpleQuestMessage(const FString& Message, EQuestLogLevel Level = EQuestLogLevel::Warning);

private:
    static UWorldStateSubsystem* GetWorldStateSubsystem(const UObject* WorldContext);
    static USignalSubsystem* GetSignalSubsystem(const UObject* WorldContext);
    static UQuestManagerSubsystem* GetQuestManagerSubsystem(const UObject* WorldContext);
    static UQuestStateSubsystem* GetQuestStateSubsystem(const UObject* WorldContext);    
};

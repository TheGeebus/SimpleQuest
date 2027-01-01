// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "Events/SignalEventBase.h"
#include "WorldStateSubsystem.generated.h"

UENUM(BlueprintType)
enum class EFactBroadcastMode : uint8
{
    /** default - fire only on 0→1 or 1→0 */
    BoundaryOnly    UMETA(DisplayName = "Boundary Only"),
    /** fire on every call regardless of count */
    Always          UMETA(DisplayName = "Always"),
    /** never fire, even at boundary */
    Suppress        UMETA(DisplayName = "Suppress"),        
};

USTRUCT(BlueprintType)
struct SIMPLECORE_API FWorldStateFactAddedEvent : public FSignalEventBase
{
    GENERATED_BODY()

    FWorldStateFactAddedEvent() = default;

    explicit FWorldStateFactAddedEvent(const FGameplayTag InStateTag, const bool bInCatchUp = false)
        : StateTag(InStateTag)
        , bCatchUp(bInCatchUp)
    {}

    UPROPERTY(BlueprintReadWrite, Category="Facts")
    FGameplayTag StateTag;

    /**
     * True when this delivery is a replay of a fact that was ALREADY true when the subscriber arrived, rather than a
     * live transition. Only SubscribeToFactAdded produces these, and only to the subscriber that just arrived - a
     * replay is never broadcast to anyone else.
     *
     * Read it as "this is already true", not "this just happened". A handler that plays a one-shot - a sound, a
     * flourish, a popup - should skip a catch-up delivery; a handler that sets state should run either way.
     */
    UPROPERTY(BlueprintReadOnly, Category="Facts")
    bool bCatchUp = false;
};

USTRUCT(BlueprintType)
struct SIMPLECORE_API FWorldStateFactRemovedEvent : public FSignalEventBase
{
    GENERATED_BODY()

    FWorldStateFactRemovedEvent() = default;

    explicit FWorldStateFactRemovedEvent(const FGameplayTag InStateTag)
        : StateTag(InStateTag)
    {}

    UPROPERTY(BlueprintReadWrite, Category="Facts")
    FGameplayTag StateTag;
};

/** Multicast fired after any mutation to WorldFacts. See UWorldStateSubsystem::OnAnyFactChanged for semantics. */
DECLARE_MULTICAST_DELEGATE(FOnAnyFactChanged);

/** Fired for each change to a fact's count, as it is made. See UWorldStateSubsystem::OnFactWritten. */
DECLARE_MULTICAST_DELEGATE_ThreeParams(FOnFactWritten, FGameplayTag /*Tag*/, int32 /*NewCount*/, bool /*bPublishes*/);

/**
 * The events Blueprint's Subscribe To Fact Added and Subscribe To Fact Removed nodes call. They carry what the Observer
 * component's On Fact Added and On Fact Removed carry, so a graph reads the fact's tag and Catch Up from the event's pins.
 */
DECLARE_DYNAMIC_DELEGATE_TwoParams(FOnWorldStateFactAdded, FGameplayTag, FactTag, bool, bCatchUp);
DECLARE_DYNAMIC_DELEGATE_OneParam(FOnWorldStateFactRemoved, FGameplayTag, FactTag);

/**
 * Makes several fact changes as one. While one of these is in scope, AddFact, RemoveFact, and ClearFact change the facts right away and
 * publish nothing. When the outermost one goes out of scope, every event that is due is published, in the order the changes were made.
 * So nobody hears about the first change before the last one has been made.
 *
 * Give it no more than the changes that belong together. Code inside the scope can read the new facts, but no subscriber has heard of
 * them yet.
 */
struct SIMPLECORE_API FScopedFactChanges
{
    explicit FScopedFactChanges(class UWorldStateSubsystem* InWorldState);
    ~FScopedFactChanges();
    UE_NONCOPYABLE(FScopedFactChanges);

private:
    class UWorldStateSubsystem* WorldState;
};

UCLASS()
class SIMPLECORE_API UWorldStateSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    /**
     * Increments the fact's count. Publishes FWorldStateFactAddedEvent only on the 0-to-1 transition by default.
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::AddFact, which handles the
     * WorldContext → World → GameInstance → Subsystem resolution.
     */
    void AddFact(FGameplayTag Tag, EFactBroadcastMode BroadcastMode = EFactBroadcastMode::BoundaryOnly);

    /**
     * Decrements the fact's count. Publishes FWorldStateFactRemovedEvent and removes the entry only on 1-to-0 transition
     * by default.
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::RemoveFact.
     */
    void RemoveFact(FGameplayTag Tag, EFactBroadcastMode BroadcastMode = EFactBroadcastMode::BoundaryOnly);

    /**
     * Removes the fact entirely regardless of count. Publishes FWorldStateFactRemovedEvent if the fact was present. Use
     * for hard resets; prefer RemoveFact for paired add/remove patterns.
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::ClearFact.
     */
    void ClearFact(FGameplayTag Tag, bool bSuppressBroadcast = false);

    /**
     * Removes every fact, whatever its count. For a new game, or a return to the main menu: the store belongs to the game
     * instance, so its facts outlive a level change and stay until something removes them.
     *
     * Publishes FWorldStateFactRemovedEvent for each fact that was present, in tag order, once all of them are gone, so no
     * subscriber is told about one while the rest are still true. Pass bSuppressBroadcast to publish nothing.
     *
     * The store doesn't record who added a fact, so this removes every system's facts, not only the caller's.
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::ClearAllFacts.
     */
    void ClearAllFacts(bool bSuppressBroadcast = false);
    
    /**
     * Returns true if the fact's count is greater than zero.
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::HasFact.
     */
    bool HasFact(FGameplayTag Tag) const;

    /**
     * Returns the raw count for this fact. Returns 0 if the fact has never been added or has been fully removed. Suitable
     * for querying how many times a repeatable fact has been asserted.
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::GetFactValue.
     */
    int32 GetFactValue(FGameplayTag Tag) const;

    /**
     * Read-only view of all current facts. Intended for debug / inspection surfaces (editor panels during PIE, save-game
     * serializers). Returns a const reference to the internal map - no copy, no allocation. Callers must not mutate;
     * fact mutation always goes through AddFact / RemoveFact / ClearFact to keep broadcast semantics intact.
     *
     * BP code gets a copy via USimpleCoreBlueprintLibrary::GetAllFacts.
     */
    const TMap<FGameplayTag, int32>& GetAllFacts() const { return WorldFacts; }

    /**
     * Every fact currently true at or under Channel, honoring the same routing rule the bus uses on delivery, sorted
     * so the order is stable from run to run. This is the enumeration behind SubscribeToFactAdded's catch-up.
     *
     * Returns a snapshot by value on purpose - a handler is free to add or remove facts while consuming it, and
     * iterating WorldFacts directly across that would be undefined.
     */
    void GetFactsMatching(FGameplayTag Channel, ESignalRoutingMode Routing, TArray<FGameplayTag>& OutFacts) const;

    /**
     * Subscribe to a fact becoming true - and be told immediately about the facts that are true already.
     *
     * The ordinary bus subscription only ever hears what happens next, so a component that spawns into a world where
     * the power is already on hears nothing and has to go and ask. This asks on its behalf: it subscribes, and
     * delivers every matching fact that is already true, flagged bCatchUp, before the call returns.
     *
     * A handler is told once about each fact, as it is for live events. If the same function on the same object already
     * watches Power, subscribing it to Power.On as well doesn't tell it again that Power.On is true.
     *
     * A handler can unsubscribe while it is being caught up, and then hears no more. To do that with the handle, pass a
     * member as OutHandle. It is set before the first delivery, and the return value only arrives after the last one.
     *
     * A catch-up delivery goes only to the arriving subscriber - nothing is published and no other subscriber on the
     * channel sees anything. The callback's channel argument is the specific fact's tag, exactly as it would be on a
     * live delivery to a subscriber bound further up the hierarchy.
     *
     * Removals are not replayed. See SubscribeToFactRemoved, which is where that rule and its reasoning live.
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::SubscribeToFactAdded.
     */
    template<typename ListenerType>
    FDelegateHandle SubscribeToFactAdded(
        FGameplayTag Channel, 
        ListenerType* Listener, 
        void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactAddedEvent&), 
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe,
        FDelegateHandle* OutHandle = nullptr);
    
    /**
     * SubscribeToFactAdded with a bound value: one extra value, given here, that is handed back to Function as its third
     * argument on every delivery, catch-up and live alike. It is for an object that watches facts on behalf of many things it
     * keeps as data, such as rows in a table or records in a store. Subscribe once per thing and bind the thing's key, and each
     * delivery says which thing it is for.
     *
     * *** EACH BOUND VALUE IS ITS OWN HANDLER, AND IS CAUGHT UP ON ITS OWN. *** Subscribing a second value tells that value
     * every matching fact that is already true, whatever the first was told. Several subscriptions with the same value are
     * still told once about each fact.
     *
     * The kinds of value that can be bound, and what is done with one, are as for the form of USignalSubsystem::SubscribeMessage
     * that takes a bound value. Everything else is as for SubscribeToFactAdded without one.
     */
    template<typename ListenerType, typename BoundType>
    FDelegateHandle SubscribeToFactAdded(
        FGameplayTag Channel,
        ListenerType* Listener,
        void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactAddedEvent&, BoundType),
        TIdentity_T<BoundType> BoundValue,
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe,
        FDelegateHandle* OutHandle = nullptr);

    /**
     * SubscribeToFactAdded for a Blueprint event, with the same catch-up. The event is handed the fact's tag and whether
     * this is a catch-up. Blueprint reaches this via USimpleCoreBlueprintLibrary::SubscribeToFactAdded. Prefer the
     * templated form in C++.
     *
     * Subscribed while a readiness hold is in place, the event is subscribed when this returns, hears nothing until the
     * last hold is released, and is caught up then, in the order the waiting subscriptions were made.
     */
    FDelegateHandle SubscribeToFactAddedDynamic(
        FGameplayTag Channel,
        FOnWorldStateFactAdded Delegate,
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);

    /**
     * Subscribe to a fact becoming false. The counterpart to SubscribeToFactAdded, and deliberately the simpler of
     * the pair: there is no catch-up, because there is nothing coherent to replay.
     *
     * A fact store answers one question - is this true NOW. Absence is the condition of nearly every tag that could
     * exist, so "already removed" is not a state a subscriber can be caught up on; it is the default. And a removal
     * that has already happened is a moment that has passed, so delivering it late would assert that something just
     * happened when it did not.
     *
     * If "this was true once" is what you need, that is a different question and it needs its own fact: write one
     * when the thing happens and subscribe to THAT with SubscribeToFactAdded, which does replay. Decide which one a
     * fact of yours is: a record of something that happened, or a description of how things are right now. It matters
     * for saves too - a "game is paused" fact restored from a save would load a game that looks stuck.
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::SubscribeToFactRemoved.
     */
    template<typename ListenerType>
    FDelegateHandle SubscribeToFactRemoved(
        FGameplayTag Channel,
        ListenerType* Listener,
        void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactRemovedEvent&),
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);

    /**
     * SubscribeToFactRemoved with a bound value, which is handed back to Function as its third argument on every delivery.
     * Each bound value is its own handler, as in the form of SubscribeToFactAdded that takes one, and there is no catch-up
     * here either.
     */
    template<typename ListenerType, typename BoundType>
    FDelegateHandle SubscribeToFactRemoved(
        FGameplayTag Channel,
        ListenerType* Listener,
        void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactRemovedEvent&, BoundType),
        TIdentity_T<BoundType> BoundValue,
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);

    /**
     * SubscribeToFactRemoved for a Blueprint event, which is handed the fact's tag. Blueprint reaches this via
     * USimpleCoreBlueprintLibrary::SubscribeToFactRemoved. Prefer the templated form in C++.
     *
     * Subscribed while a readiness hold is in place, the event hears nothing until the last hold is released.
     */
    FDelegateHandle SubscribeToFactRemovedDynamic(
        FGameplayTag Channel,
        FOnWorldStateFactRemoved Delegate,
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);

    /**
     * Bulk-overwrites the entire fact map - the save-restore counterpart to GetAllFacts. Replaces all current
     * facts in one shot and fires OnAnyFactChanged once; per-tag FWorldStateFactAdded/RemovedEvents are NOT
     * published, since restore is a bulk state swap, not a sequence of gameplay transitions (post-load
     * subscribers re-read via the late-registration catch-up).
     *
     * An entry with no tag, or a count below one, is not a fact. It is left out, and a Warning names it.
     *
     * BP code reaches this via USimpleCoreBlueprintLibrary::RestoreFacts.
     */
    void RestoreFacts(const TMap<FGameplayTag, int32>& InFacts);

    /** 
     * Multicast fired after any mutation to WorldFacts (AddFact, RemoveFact, or ClearFact), regardless of the
     * per-call broadcast mode. Distinct from the per-tag FWorldStateFactAdded/RemovedEvent publishes - this
     * is a "registry mutated, refresh if you care about the whole map" signal for inspection surfaces (Facts
     * panel, future telemetry tools). Fires synchronously inside the mutation method, after the per-tag
     * publish (if any), and once for all the changes in an FScopedFactChanges. FSimpleMulticastDelegate semantics - bind via AddRaw, unbind via Remove. 
     */
    FOnAnyFactChanged OnAnyFactChanged;

    /**
     * Called for every change to a fact's count, at the moment it is made: once for each AddFact, RemoveFact, or ClearFact that
     * changes something, and once per fact for ClearAllFacts. Inside an FScopedFactChanges it is still called for each change
     * right away, where the fact events and OnAnyFactChanged wait for the scope to end. So it hears every write, in the order
     * the writes were made, which is what a tool that records or mirrors the store needs.
     *
     * NewCount is the fact's count after the change, and zero when the fact is gone. bPublishes says whether the store publishes
     * a fact added or fact removed event for this change. The call comes before that event.
     *
     * RestoreFacts replaces the whole store in one step. It calls this once for each fact whose count is different afterward, in
     * tag order, with bPublishes false.
     *
     * Don't change a fact from a handler. Handlers bound after yours would hear of your change before the one that caused it.
     */
    FOnFactWritten OnFactWritten;

    // ── Readiness holds ──────────────────────────────────────────────────────────────────────────────────────────
    //
    // Most stores are complete when play begins. One that is filled from elsewhere afterwards - a network client whose
    // facts come from the server, a save loaded asynchronously - is not, and a surface that catches up against it too
    // early replays nothing and then hears only what changes next. A hold says "not complete yet": surfaces that catch
    // up when they register wait for the last hold to be released, then register against the complete store. Nothing
    // in SimpleCore takes a hold, so a store nobody fills from elsewhere is ready from the start.
    //
    // Who waits: the Observer component, and a Blueprint event bound with SubscribeToFactAddedDynamic or
    // SubscribeToFactRemovedDynamic. The templated SubscribeToFactAdded and SubscribeToFactRemoved don't, so C++ that
    // subscribes while a hold may be in place does it inside CallWhenStateReady.
    //
    // BP code reaches AddReadinessHold, ReleaseReadinessHold, and IsStateReady via USimpleCoreBlueprintLibrary.

    /**
     * Marks the store as still being filled. Holder names who is filling it, for the log and for the release: one name
     * per holder. Taking a name that is already held does nothing - it is one hold, released once.
     */
    void AddReadinessHold(FName Holder);

    /**
     * Releases Holder's hold. When it was the last one, every callback waiting in CallWhenStateReady runs now, in the
     * order it asked. Releasing a name that isn't held does nothing.
     */
    void ReleaseReadinessHold(FName Holder);

    /** True when no hold is in place. */
    bool IsStateReady() const { return ReadinessHolds.IsEmpty(); }

    /**
     * Runs Callback once the store is ready: inside this call when no hold is in place, returning an invalid handle;
     * otherwise when the last hold is released, returning a handle for CancelWhenStateReady. Owner is required and held
     * weakly - a callback whose owner is gone by then is skipped. An owner that ends without being destroyed, such as a
     * component in EndPlay, must cancel, or the callback still runs on it.
     */
    FDelegateHandle CallWhenStateReady(const UObject* Owner, TFunction<void()> Callback);

    /** Drops a callback still waiting in CallWhenStateReady. An invalid handle, or one whose callback already ran, does nothing. */
    void CancelWhenStateReady(FDelegateHandle Handle);

private:
    /** 
     * Live game world state. Keys are gameplay tags; values are assertion counts. A fact is considered present when its
     * count > 0. Use AddFact/RemoveFact for paired patterns; ClearFact for hard resets.
     */
    UPROPERTY()
    TMap<FGameplayTag, int32> WorldFacts;

    friend struct FScopedFactChanges;

    struct FUnpublishedChange
    {
        FGameplayTag Tag;
        bool bAdded = false;
    };

    /** Changes that have been made and not published yet, oldest first. */
    TArray<FUnpublishedChange> UnpublishedChanges;

    /** How many FScopedFactChanges are in scope. Nothing is published until it is back to zero. */
    int32 OpenChangeScopes = 0;

    /** Set by any change, published or not, until OnAnyFactChanged has fired for it. */
    bool bAnyFactChanged = false;

    /**
     * Every change to a fact ends here, once it has been made. Reports it to OnFactWritten, then publishes it now or leaves that
     * to the scope it was made in.
     */
    void NoteChange(FGameplayTag Tag, int32 NewCount, bool bAdded, bool bPublish);
    void PublishChanges();

    /** Who is still filling the store - see AddReadinessHold. Empty means ready. */
    TSet<FName> ReadinessHolds;

    /** A callback waiting in CallWhenStateReady: the handle that cancels it, and the owner whose loss skips it. */
    struct FWaitingForReady
    {
        FDelegateHandle Handle;
        TWeakObjectPtr<const UObject> Owner;
        TFunction<void()> Callback;
    };

    /** In the order they asked. Run front to back, and emptied, when the last hold is released. */
    TArray<FWaitingForReady> WaitingForReady;

    /**
     * The signal subsystem facts are published on and subscribed through, or null with no game instance. Defined in the .cpp
     * so this header, which every fact subscriber includes, can leave UGameInstance forward-declared.
     */
    USignalSubsystem* GetSignalSubsystem() const;

    /**
     * The catch-up itself, shared by both forms of SubscribeToFactAdded. Subscribe makes the live subscription, and Tell
     * delivers one already-true fact to the handler. OutHandle, when there is one, is set between the two.
     */
    FDelegateHandle SubscribeWithCatchUp(FGameplayTag Channel, ESignalRoutingMode Routing, const UObject* Listener, uint64 HandlerKey,
        TFunctionRef<FDelegateHandle(USignalSubsystem&)> Subscribe, TFunctionRef<void(FGameplayTag)> Tell, FDelegateHandle* OutHandle);

    /**
     * Subscribes a Blueprint fact event. Call unpacks the payload and runs the event, and returns false when the payload isn't
     * the kind of event it is for. The handler is the listener and its function's name, as for the bus's own Blueprint
     * subscriptions, so an event bound twice is still told once.
     */
    FDelegateHandle SubscribeFactDelegate(USignalSubsystem& Signals, FGameplayTag Channel, ESignalRoutingMode Routing, UObject* Listener,
        FName FunctionName, TFunction<bool(const FInstancedStruct&)> Call);
};


template<typename ListenerType>
FDelegateHandle UWorldStateSubsystem::SubscribeToFactAdded(
    const FGameplayTag Channel, 
    ListenerType* Listener, 
    void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactAddedEvent&), 
    const ESignalRoutingMode Routing,
    FDelegateHandle* OutHandle)
{
    if (!Listener || !Function) return FDelegateHandle();

    return SubscribeWithCatchUp(Channel, Routing, Listener, USignalSubsystem::MakeHandlerKey(Listener, Function),
        [&](USignalSubsystem& Signals)
        {
            return Signals.SubscribeMessage<FWorldStateFactAddedEvent>(Channel, Listener, Function, Routing);
        },
        [&](const FGameplayTag FactTag)
        {
            (Listener->*Function)(FactTag, FWorldStateFactAddedEvent(FactTag, true));
        },
        OutHandle);
}

template<typename ListenerType>
FDelegateHandle UWorldStateSubsystem::SubscribeToFactRemoved(
    const FGameplayTag Channel,
    ListenerType* Listener,
    void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactRemovedEvent&),
    const ESignalRoutingMode Routing)
{
    USignalSubsystem* Signals = GetSignalSubsystem();
    if (!Signals || !Listener || !Channel.IsValid() || !Function) return FDelegateHandle();

    // With no replay this is a plain subscribe, and it exists anyway: without it, anyone who found the Added
    // variant first would read the gap as "removal is not observable" and go looking in the bus instead.
    return Signals->SubscribeMessage<FWorldStateFactRemovedEvent>(Channel, Listener, Function, Routing);
}

template<typename ListenerType, typename BoundType>
FDelegateHandle UWorldStateSubsystem::SubscribeToFactAdded(
    const FGameplayTag Channel,
    ListenerType* Listener,
    void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactAddedEvent&, BoundType),
    TIdentity_T<BoundType> BoundValue,
    const ESignalRoutingMode Routing,
    FDelegateHandle* OutHandle)
{
    if (!Listener || !Function) return FDelegateHandle();

    // One copy, for the catch-up below. The bus takes its own for the live subscription. The handler's identity counts the
    // value in, which is what has each bound value caught up on its own.
    const std::decay_t<BoundType> KeptValue = BoundValue;

    return SubscribeWithCatchUp(Channel, Routing, Listener, USignalSubsystem::MakeBoundHandlerKey(Listener, Function, KeptValue),
        [&](USignalSubsystem& Signals)
        {
            return Signals.SubscribeMessage<FWorldStateFactAddedEvent>(Channel, Listener, Function, KeptValue, Routing);
        },
        [&](const FGameplayTag FactTag)
        {
            (Listener->*Function)(FactTag, FWorldStateFactAddedEvent(FactTag, true), KeptValue);
        },
        OutHandle);
}

template<typename ListenerType, typename BoundType>
FDelegateHandle UWorldStateSubsystem::SubscribeToFactRemoved(
    const FGameplayTag Channel,
    ListenerType* Listener,
    void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactRemovedEvent&, BoundType),
    TIdentity_T<BoundType> BoundValue,
    const ESignalRoutingMode Routing)
{
    USignalSubsystem* Signals = GetSignalSubsystem();
    if (!Signals || !Listener || !Channel.IsValid() || !Function) return FDelegateHandle();

    return Signals->SubscribeMessage<FWorldStateFactRemovedEvent>(Channel, Listener, Function, BoundValue, Routing);
}


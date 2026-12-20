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

    UPROPERTY(BlueprintReadWrite)
    FGameplayTag StateTag;

    /**
     * True when this delivery is a replay of a fact that was ALREADY true when the subscriber arrived, rather than a
     * live transition. Only SubscribeToFactAdded produces these, and only to the subscriber that just arrived - a
     * replay is never broadcast to anyone else.
     *
     * Read it as "this is already true", not "this just happened". A handler that plays a one-shot - a sound, a
     * flourish, a popup - should skip a catch-up delivery; a handler that sets state should run either way.
     */
    UPROPERTY(BlueprintReadOnly)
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

    UPROPERTY(BlueprintReadWrite)
    FGameplayTag StateTag;
};

/** Multicast fired after any mutation to WorldFacts. See UWorldStateSubsystem::OnAnyFactChanged for semantics. */
DECLARE_MULTICAST_DELEGATE(FOnAnyFactChanged);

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
     */
    const TMap<FGameplayTag, int32>& GetAllFacts() const { return WorldFacts; }

    /**
     * Every fact currently true at or under Channel, honoring the same routing rule the bus uses on delivery, sorted
     * so the order is stable from run to run. This is the enumeration behind SubscribeToFactAdded's catch-up; it is
     * public because the Blueprint path needs the identical list and must not re-derive it.
     *
     * Returns a snapshot by value on purpose - a handler is free to add or remove facts while consuming it, and
     * iterating WorldFacts directly across that would be undefined.
     */
    void GetFactsMatching(FGameplayTag Channel, ESignalRoutingMode Routing, TArray<FGameplayTag>& OutFacts) const;

    /**
     * Subscribe to a fact becoming true - and be told immediately about the facts that are true already.
     *
     * The ordinary bus subscription only ever hears what happens next, so a component that spawns into a world where
     * the power is already on hears nothing and has to go and ask. This asks on its behalf: every matching fact that
     * is already true is delivered first, flagged bCatchUp, then the live subscription is wired. Both happen inside
     * this call, so no publish can land between them and be seen twice.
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
     * when the thing happens and subscribe to THAT with SubscribeToFactAdded, which does replay. SimpleQuest's
     * append-only Started anchor is that pattern - and its Held leaf is the deliberate counter-example, drained
     * before every save, because persisting a pause would restore a game that looks stuck. Decide which one a fact
     * of yours is: a record of something that happened, or a description of how things are right now.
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
     * Bulk-overwrites the entire fact map - the save-restore counterpart to GetAllFacts. Replaces all current
     * facts in one shot and fires OnAnyFactChanged once; per-tag FWorldStateFactAdded/RemovedEvents are NOT
     * published, since restore is a bulk state swap, not a sequence of gameplay transitions (post-load
     * subscribers re-read via the late-registration catch-up).
     */
    void RestoreFacts(const TMap<FGameplayTag, int32>& InFacts);

    /** 
     * Multicast fired after any mutation to WorldFacts (AddFact, RemoveFact, or ClearFact), regardless of the
     * per-call broadcast mode. Distinct from the per-tag FWorldStateFactAdded/RemovedEvent publishes - this
     * is a "registry mutated, refresh if you care about the whole map" signal for inspection surfaces (Facts
     * panel, future telemetry tools). Fires synchronously inside the mutation method, after the per-tag
     * publish (if any). FSimpleMulticastDelegate semantics - bind via AddRaw, unbind via Remove. 
     */
    FOnAnyFactChanged OnAnyFactChanged;

    // ── Readiness holds ──────────────────────────────────────────────────────────────────────────────────────────
    //
    // Most stores are complete when play begins. One that is filled from elsewhere afterwards - a network client whose
    // facts come from the server, a save loaded asynchronously - is not, and a surface that catches up against it too
    // early replays nothing and then hears only what changes next. A hold says "not complete yet": surfaces that catch
    // up when they register wait for the last hold to be released, then register against the complete store. Nothing
    // in SimpleCore takes a hold, so a store nobody fills from elsewhere is ready from the start.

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
};


template<typename ListenerType>
FDelegateHandle UWorldStateSubsystem::SubscribeToFactAdded(
    const FGameplayTag Channel, 
    ListenerType* Listener, 
    void(ListenerType::* Function)(FGameplayTag, const FWorldStateFactAddedEvent&), 
    const ESignalRoutingMode Routing)
{
    USignalSubsystem* Signals = GetSignalSubsystem();
    if (!Signals || !Listener || !Channel.IsValid() || !Function) return FDelegateHandle();

    TArray<FGameplayTag> AlreadyTrue;
    GetFactsMatching(Channel, Routing, AlreadyTrue);

    // Catch-up runs BEFORE the subscription is wired. Wire-first would let a publish landing between the two steps
    // reach the listener twice - once live, once in the replay. Nothing can interleave here: one synchronous call,
    // no tick boundary. A handler is still free to re-enter, which is why the list above is a snapshot and why the
    // listener is re-checked each time round.
    TWeakObjectPtr<ListenerType> WeakListener(Listener);
    for (const FGameplayTag& FactTag : AlreadyTrue)
    {
        if (!WeakListener.IsValid()) break;
        (WeakListener.Get()->*Function)(FactTag, FWorldStateFactAddedEvent(FactTag, true));
    }

    return Signals->SubscribeMessage<FWorldStateFactAddedEvent>(Channel, Listener, Function, Routing);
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


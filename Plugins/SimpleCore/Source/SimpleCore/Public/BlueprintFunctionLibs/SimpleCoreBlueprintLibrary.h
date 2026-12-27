// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "StructUtils/InstancedStruct.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Subsystems/SignalSubsystem.h"
#include "SimpleCoreBlueprintLibrary.generated.h"

class FOnSignalReceived;


/**
 * SimpleCore's Blueprint nodes. Each one finds the right subsystem for you and forwards the call, so a graph never
 * has to go through Get Game Instance and Get Subsystem first. The subsystems themselves have no Blueprint functions.
 *
 * A node called from something that isn't part of a running game has nothing to act on. It does nothing and logs a
 * Warning that names the node and the object. The same goes for a game instance's Init event, which runs before the
 * game instance has made its subsystems.
 *
 * C++ has typed versions of the publish and subscribe calls on USignalSubsystem. Those are templates, which Blueprint
 * can't call, so the nodes here carry the payload as an FInstancedStruct instead.
 */
UCLASS()
class SIMPLECORE_API USimpleCoreBlueprintLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    // ── Signals ────────────────────────────────────────────────────────────────────────────────────

    /**
     * Publish an event payload on a single tag channel. The bus walks Channel's hierarchy and delivers to
     * subscribers at the channel itself or any ancestor. Payload is any USTRUCT, packed into an
     * FInstancedStruct - no base class required.
     *
     * Channels route; payloads identify. The channel a handler receives says how the event reached it. If
     * handlers need to know exactly what the event is about, put that in the payload.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|Signals",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static void PublishMessage(UObject* WorldContextObject, FGameplayTag Channel, const FInstancedStruct& Payload);

    /**
     * Publish one event on several tag channels at once. By default a listener's event runs once, however many of
     * the channels reach it, and its Matched Channel is the published channel most specific to the tag it
     * subscribed to (if two are equally specific, the first in the array).
     *
     * Use when one event answers to several addresses - for example, a storm that is both Weather.Storm and
     * Region.North.Weather. Every subscriber gets the same payload; only the matched channel varies.
     *
     * bAllChannels=true opts out of dedupe: the bus fires once per channel as a naive sibling-publish would.
     * Use for debug auditing, observability surfaces, or genuinely-distinct-scope publishes where every
     * channel must reach its own subscribers.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|Signals",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject",
            DisplayName = "Publish Message On Channels"))
    static void PublishMessageOnChannels(UObject* WorldContextObject, const TArray<FGameplayTag>& Channels,
        const FInstancedStruct& Payload, bool bAllChannels = false);

    /**
     * Subscribe to messages published on Channel. Default Routing receives events on Channel or any of its
     * descendant tags. Set Routing to Exact Match to receive only events published on this exact Channel -
     * for example, to hear Weather itself and not Weather.Storm.
     *
     * The bound handler receives the original published tag plus the payload as an FInstancedStruct - use
     * UE's "Get FInstancedStruct Value" or typed-extraction nodes inside the handler to read the concrete
     * payload type.
     *
     * Listener identity comes from the bound delegate's UObject (typically the calling Blueprint actor or
     * component). For cleanup, call UnsubscribeListener(self) from your EndPlay or BeginDestroy - it clears
     * every subscription this listener owns across all channels in one call. Per-handle tracking is unnecessary
     * for the typical BP use case.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|Signals",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject", AutoCreateRefTerm = "OnSignalReceived"))
    static void SubscribeMessage(
        UObject* WorldContextObject,
        FGameplayTag Channel,
        const FOnSignalReceived& OnSignalReceived,
        ESignalRoutingMode Routing = ESignalRoutingMode::Descendants);

    /**
     * Typed-filter variant of SubscribeMessage. Same delivery shape - handler receives the matched channel
     * plus the payload as an FInstancedStruct - but only events whose payload is PayloadType (or a USTRUCT
     * derived from it) actually fire the handler. Removes the "is this the event I care about?" branch each
     * handler otherwise needs with the untyped subscribe.
     *
     * The Payload Type picker lists only structs derived from FSignalEventBase, so derive your own event
     * structs from it to see them here. World state's own fact events are listed too. Listener identity,
     * cleanup, and Routing work as they do on Subscribe Message.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|Signals",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject", AutoCreateRefTerm = "OnSignalReceived"))
    static void SubscribeMessageOfType(
        UObject* WorldContextObject,
        FGameplayTag Channel,
        UPARAM(meta = (MetaStruct = "/Script/SimpleCore.SignalEventBase")) UScriptStruct* PayloadType,
        const FOnSignalReceived& OnSignalReceived,
        ESignalRoutingMode Routing = ESignalRoutingMode::Descendants);

    /**
     * Remove every signal-bus subscription whose listener is the given object. Single-call cleanup for actors /
     * components with many subscriptions across many channels - call from EndPlay or BeginDestroy. Compares raw UObject
     * pointers, so subclasses and unrelated objects are not affected. Defaults to self; wire the pin only to unsubscribe
     * some other object.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|Signals",
        meta = (DefaultToSelf = "Listener"))
    static void UnsubscribeListener(UObject* Listener);
    
    /**
     * Stop this listener hearing ONE channel, leaving its other subscriptions alone. Blueprint has no per-binding
     * handle to unsubscribe with - and should not want one, since a lost handle leaks a subscription silently - so a
     * channel is the finest unit available here, and the one a graph thinks in anyway.
     *
     * It drops EVERY event this listener has bound to the channel. A graph with two events on the same channel loses
     * both, which is what stopping a channel means. Returns how many were removed, so you can tell "nothing was
     * listening" from "something was".
     *
     * Listener doubles as the world context and defaults to self, so the common case needs no pin wired at all -
     * wire it only to unsubscribe some other object.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|Signals",
        meta = (DefaultToSelf = "Listener", DisplayName = "Unsubscribe From Channel"))
    static int32 UnsubscribeFromChannel(FGameplayTag Channel, UObject* Listener);
    

    // ── World State ────────────────────────────────────────────────────────────────────────────────

    /**
     * Increments the fact's assertion count for Tag. Publishes FWorldStateFactAddedEvent on the 0→1
     * transition by default. Use BroadcastMode to opt into different semantics:
     *   BoundaryOnly (default) - fire only on 0→1 transitions.
     *   Always - fire on every call regardless of count.
     *   Suppress - never fire, even at the boundary.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static void AddFact(UObject* WorldContextObject, FGameplayTag Tag,
        EFactBroadcastMode BroadcastMode = EFactBroadcastMode::BoundaryOnly);

    /**
     * Decrements the fact's assertion count for Tag. Publishes FWorldStateFactRemovedEvent on the 1→0
     * transition by default and removes the entry from the map at that boundary. Use BroadcastMode to
     * opt into different semantics; see AddFact's doc.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static void RemoveFact(UObject* WorldContextObject, FGameplayTag Tag,
        EFactBroadcastMode BroadcastMode = EFactBroadcastMode::BoundaryOnly);

    /**
     * Removes the fact entirely regardless of count. Publishes FWorldStateFactRemovedEvent if the fact was
     * present (unless bSuppressBroadcast=true). Use for hard resets; prefer RemoveFact for paired
     * add/remove patterns where reference-count semantics matter.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static void ClearFact(UObject* WorldContextObject, FGameplayTag Tag, bool bSuppressBroadcast = false);

    /**
     * Removes every fact. Use it when a new game starts or the player goes back to the main menu: facts belong to the
     * game instance, so they are still there after a level change.
     *
     * Events bound with Subscribe To Fact Removed, and the Observer component's On Fact Removed, fire for each fact that
     * was removed, once all of them are gone. Tick Suppress Broadcast to remove them without telling anyone.
     *
     * This removes every fact in the store, whichever plugin or graph added it.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static void ClearAllFacts(UObject* WorldContextObject, bool bSuppressBroadcast = false);

    /** Returns true if the fact's count is greater than zero. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static bool HasFact(UObject* WorldContextObject, FGameplayTag Tag);

    /**
     * Returns the raw count for this fact. Returns 0 if the fact has never been added or has been fully
     * removed. Suitable for querying how many times a repeatable fact has been asserted.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static int32 GetFactValue(UObject* WorldContextObject, FGameplayTag Tag);

    /**
     * Subscribe to a fact becoming true - and be told immediately about the facts that are true already.
     *
     * An ordinary subscription only ever hears what happens next, so an actor that spawns into a world where the power
     * is already on hears nothing and has to go and ask. This asks on its behalf: your event fires for every matching
     * fact that is already true, before this node finishes, and then for each one that becomes true later.
     *
     * Your event is told once about each fact. If it already watches Power, subscribing it to Power.On as well doesn't
     * tell it again that Power.On is true.
     *
     * Your event has two pins. Fact Tag is the fact that is true - the specific one, even when you subscribed to a parent
     * tag. Catch Up is true when the fact was already true as you subscribed. Read that as "this is already true", not
     * "this just happened": skip one-shots like a sound or a popup, and run state-setting logic either way.
     *
     * Removals are not replayed. See Subscribe To Fact Removed, which is where that rule and its reasoning live.
     *
     * While a readiness hold is in place the facts are still being filled in, so your event waits. It hears nothing until
     * the last hold is released, and is then told every matching fact that is true, with Catch Up set.
     *
     * Clean up with Unsubscribe From Channel for this one fact, or Unsubscribe Listener for everything at teardown.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject",
            AutoCreateRefTerm = "OnFactAdded", DisplayName = "Subscribe To Fact Added"))
    static void SubscribeToFactAdded(
        UObject* WorldContextObject,
        FGameplayTag Channel,
        const FOnWorldStateFactAdded& OnFactAdded,
        ESignalRoutingMode Routing = ESignalRoutingMode::Descendants);
    
    /**
     * Subscribe to a fact becoming false. Your event's Fact Tag pin is the fact that was removed. The counterpart to
     * Subscribe To Fact Added, and simpler: facts already removed are not replayed, and that is deliberate rather than
     * missing.
     *
     * A fact store answers one question - is this true NOW. Nearly every tag that could exist is absent, so
     * "already removed" is not a state you can be caught up on; it is the default. And a removal that already
     * happened is a moment that has passed, so delivering it late would claim something just happened when it did not.
     *
     * If "this was true once" is what your graph needs, that is a different question and it needs its own fact.
     * Write one when the thing happens and subscribe to that with Subscribe To Fact Added, which does replay.
     *
     * While a readiness hold is in place, a newly bound event hears nothing. It starts when the last hold is released.
     *
     * Clean up with Unsubscribe From Channel for this one fact, or Unsubscribe Listener for everything at teardown.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject",
            AutoCreateRefTerm = "OnFactRemoved", DisplayName = "Subscribe To Fact Removed"))
    static void SubscribeToFactRemoved(
        UObject* WorldContextObject,
        FGameplayTag Channel,
        const FOnWorldStateFactRemoved& OnFactRemoved,
        ESignalRoutingMode Routing = ESignalRoutingMode::Descendants);

    /**
     * Returns a copy of every fact and its count, for saving. Keep the map in your Save Game object and hand it to
     * Restore Facts after loading. The copy doesn't change when the facts do.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static TMap<FGameplayTag, int32> GetAllFacts(UObject* WorldContextObject);

    /**
     * Replaces every fact with the ones in Facts, for loading a save made with Get All Facts.
     *
     * No fact events fire: loading swaps the whole store, and nothing in the game just happened. Anything that subscribes
     * afterward is told what is true as it subscribes. Anything already subscribed is not told, so restore before the
     * things that watch facts start watching. Observer components register on the tick after Begin Play, so a restore
     * done in a Begin Play as the level starts is in time for them.
     *
     * An entry with no tag, or a count below one, is left out, and a Warning in the log names it.
     *
     * A game instance's Init event is too early: there this node does nothing and logs a Warning.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static void RestoreFacts(UObject* WorldContextObject, const TMap<FGameplayTag, int32>& Facts);

    /**
     * Says the facts are still being filled in - by a save that loads over several frames, say, or from a server. While
     * any hold is in place, nothing that starts watching facts catches up on a store that is half full: Observer components
     * wait to register, and an event bound with Subscribe To Fact Added or Subscribe To Fact Removed hears nothing.
     *
     * Holder is a name of your choosing, and the same name releases the hold. Taking a name that is already held does
     * nothing. What was already watching before the hold was taken carries on as it was.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static void AddReadinessHold(UObject* WorldContextObject, FName Holder);

    /**
     * Releases the hold taken with this name. When the last hold is released, every component and event that was waiting
     * catches up on the facts that are true, in the order it asked. Releasing a name that isn't held does nothing.
     */
    UFUNCTION(BlueprintCallable, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static void ReleaseReadinessHold(UObject* WorldContextObject, FName Holder);

    /** True when no readiness hold is in place. Also true when there is no running game to ask. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleCore|World State",
        meta = (WorldContext = "WorldContextObject", HidePin = "WorldContextObject", DefaultToSelf = "WorldContextObject"))
    static bool IsStateReady(UObject* WorldContextObject);

    // ── Gameplay Tags ──────────────────────────────────────────────────────────────────────────────

    /**
     * Returns the direct parent of the given gameplay tag (e.g., "X.Y.Z" → "X.Y"). Returns an invalid
     * (empty) tag if the input has no parent (root-level tag) or is itself invalid. Wraps the C++-only
     * FGameplayTag::RequestDirectParent() so a graph can walk up a tag hierarchy one level at a time.
     */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "SimpleCore|Tags")
    static FGameplayTag GetDirectParentTag(FGameplayTag Tag);
};


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "StructUtils/InstancedStruct.h"
#include "GameplayTagContainer.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Signals/Types/SignalRoutingFlags.h"
#include "Templates/Identity.h"
#include "Utilities/SimpleCoreLog.h"
#include <type_traits>
#include "SignalSubsystem.generated.h"

/**
 * One record per Subscribe* call. Handle is the unique unsubscribe key; Listener is the GC-safe back-reference used
 * to skip stale subscribers without invoking; Dispatcher is the typed unpack closure built at subscription time.
 *
 * HandlerKey is the DEDUPLICATION discriminator, and it is deliberately not the Handle. One object can hold several
 * subscriptions whose channels overlap - a component watching Weather AND Weather.Storm, say - and those are
 * several handles but ONE handler. Keyed by handle, that object is called once per subscription and sees the same
 * event two or three times; keyed by (listener, handler) it is called once, which is what the publish contract has
 * always said. Two subscriptions on one object bound to DIFFERENT functions stay distinct, because they are two
 * genuine handlers. So do two on one function with different bound values - see the form of SubscribeMessage that
 * takes one.
 */
struct FSignalSubscriberRecord
{
    TWeakObjectPtr<UObject> Listener;
    FDelegateHandle Handle;

    /** (listener, function) identity, with the bound value counted in when there is one. Zero means "fall back to Handle" - see MakeHandlerKey. */
    uint64 HandlerKey = 0;
    
    /**
     * Calls the handler, and returns whether it did. False means this subscription's type filter turned the payload away (or
     * its listener is gone), and the publish then doesn't count the handler as having heard the event.
     */
    TFunction<bool(FGameplayTag, const FInstancedStruct&)> Dispatcher;
    
    /**
     * How far down the tag hierarchy this subscription listens. Defaults to Descendants: the channel itself and every
     * tag beneath it.
     */
    ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe;

    /**
     * True while the handler has been told about every true fact this subscription matches: the ones already true when it
     * subscribed, and each one published since. The world state sets it, and reads it so that a handler's next overlapping
     * subscription doesn't tell it the same facts again. An ordinary subscription never has it.
     */
    bool bCaughtUp = false;

    /** Which subscription this is, counting from the first one made. A publish skips those made after it began. */
    uint64 Number = 0;
};

/**
 * Dynamic delegate type for Blueprint-callable subscriptions. Matches the bus's typed-payload dispatch shape
 * but receives FInstancedStruct on the BP side so the handler can branch on payload type via UE's
 * GetInstancedStructValue / typed-extraction nodes. C++ subscribers should keep using the templated
 * SubscribeMessage<T> for compile-time payload typing; this surface is for BP.
 */
DECLARE_DYNAMIC_DELEGATE_TwoParams(FOnSignalReceived, FGameplayTag, MatchedChannel, FInstancedStruct, Payload);

/** What USignalSubsystem::OnMessagePublished calls. Channels is only good for the length of the call, so a handler that must keep it should copy it. */
DECLARE_MULTICAST_DELEGATE_ThreeParams(FOnSignalPublished, TConstArrayView<FGameplayTag> /*Channels*/, const FInstancedStruct& /*Payload*/, bool /*bAllChannels*/);

UCLASS()
class SIMPLECORE_API USignalSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Deinitialize() override;

    /**
     * Publish a message on Channel. Walks the tag hierarchy from Channel up to root, notifying all subscribers on each ancestor.
     * Visited-set deduplication prevents double-firing at convergence points. Subscribers always receive the original published
     * tag, not the ancestor being walked, so a subscriber on a parent tag, like Weather, knows exactly which descendant fired.
     */
    template<typename T>
    void PublishMessage(FGameplayTag Channel, const T& Payload);

    /**
     * Publish a pre-packed FInstancedStruct on Channel. Same tag-hierarchy walk as PublishMessage. Use when forwarding an event
     * received from another subscription without re-packing (avoids type-slicing).
     *
     * Public C++ surface only - BP code reaches this via USimpleCoreBlueprintLibrary::PublishMessage, which handles the
     * WorldContext → World → GameInstance → Subsystem resolution.
     */
    void PublishRawMessage(FGameplayTag Channel, const FInstancedStruct& Payload);
    
    /**
     * Publish Event on a set of channels treating the call as one logical event instance. The bus walks each channel's
     * hierarchy independently, and by default each handler (a function on an object, or that function with one bound value)
     * is called once, however many of the channels or of its own subscriptions reach it. The callback's first arg is the
     * channel from the publishing set most specific to that subscriber's bound tag (longest channel where the subscriber's
     * tag is an ancestor or equal; tie-break by input array order).
     *
     * Channels route, payloads decide. The payload is packed once and delivered identically across all subscribers - no
     * per-channel mutation, no payload divergence. Identity that subscribers must reliably branch on belongs in the payload
     * (e.g., a publisher-set canonical identity field); the callback's first arg is delivery metadata, not event identity.
     *
     * bAllChannels=true opts out of dedupe: bus fires once per channel as a naive sibling-publish would. Payload still
     * identical across deliveries; only the dedupe guarantee is dropped. Use for debug tools, observability surfaces, or
     * genuinely-distinct-scope publishes where every channel must reach its own subscribers.
     *
     * Single-channel sets (Channels.Num() == 1) collapse to PublishRawMessage, which does its own (listener, handler)
     * deduplication down the ancestor walk - cheaper than this path's, but not absent.
     */
    template<typename T>
    void PublishMessageOnChannels(TArray<FGameplayTag> Channels, const T& Event, bool bAllChannels = false);

    /**
     * Raw FInstancedStruct multichannel publish. Same semantics as the templated form; use when forwarding a payload
     * received from another subscription without re-packing (avoids type-slicing).
     */
    void PublishMessageOnChannelsRaw(TArray<FGameplayTag> Channels, const FInstancedStruct& Payload, bool bAllChannels = false);
    
    /**
     * Subscribe to messages published on Channel or any of its descendant tags. Callback receives the original published tag
     * and the typed payload. ListenerType must be a UObject subclass (held as TWeakObjectPtr - no manual lifetime management).
     *
     * It hears what is published from now on. A handler that subscribes something while a message is being delivered is too
     * late for that message, whichever tag it subscribes to. This goes for every Subscribe function here.
     */
    template<typename T, typename ListenerType>
    FDelegateHandle SubscribeMessage(
        FGameplayTag Channel,
        ListenerType* Listener,
        void(ListenerType::* Function)(FGameplayTag, const T&),
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);

    /**
     * SubscribeMessage with a bound value: one extra value, given here, that the bus hands back to Function as its third
     * argument on every delivery. It is for an object that listens on behalf of many things it keeps as data, such as rows in a
     * table or records in a store. Subscribe once per thing and bind the thing's key, and each delivery says which thing it is for.
     *
     * *** EACH BOUND VALUE IS ITS OWN HANDLER. *** A publish calls Function once for each bound value that has a subscription
     * the publish reaches. Several subscriptions with the same bound value are still one call, as overlapping subscriptions
     * are everywhere else.
     *
     * BoundType is read from Function's third parameter, which takes the value by value or by const reference. It has to be a
     * kind the bus can tell apart exactly: a pointer, an integer, an enum, an FGuid, an FName, or an FGameplayTag. Any other
     * kind fails to compile. The bus keeps a copy and does nothing else with it. A bound pointer is not kept alive and not
     * checked, so unsubscribe before what it points to goes away.
     *
     * UnsubscribeListener and UnsubscribeFromChannel go by the listener alone, so they remove its subscriptions for every bound
     * value. To remove one thing's subscriptions, keep their handles and call UnsubscribeMessage.
     */
    template<typename T, typename ListenerType, typename BoundType>
    FDelegateHandle SubscribeMessage(
        FGameplayTag Channel,
        ListenerType* Listener,
        void(ListenerType::* Function)(FGameplayTag, const T&, BoundType),
        TIdentity_T<BoundType> BoundValue,
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);

    /**
     * Subscribe to messages on Channel where the payload IS-A T. Callback receives the original FInstancedStruct preserving the
     * concrete derived type. Use when the subscriber needs access to subclass fields without knowing the concrete type at compile time.
     */
    template<typename T, typename ListenerType>
    FDelegateHandle SubscribeRawMessage(
        FGameplayTag Channel,
        ListenerType* Listener,
        void(ListenerType::* Function)(FGameplayTag, const FInstancedStruct&),
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);
    
    /** Remove a subscription by the handle returned from SubscribeMessage. */
    void UnsubscribeMessage(FGameplayTag Channel, FDelegateHandle Handle);

    /**
     * Blueprint-friendly subscribe path. Listener is taken from the delegate's bound UObject (FScriptDelegate's
     * GetUObject), so the bus's stale-listener guard works correctly without an explicit Listener parameter.
     * Returns the handle for the rare case that wants per-(channel, handle) cleanup; most callers should rely
     * on UnsubscribeListener(this) at teardown rather than tracking handles.
     *
     * Blueprint reaches this via USimpleCoreBlueprintLibrary::SubscribeMessage. Direct C++ use is supported
     * but the templated SubscribeMessage<T> / SubscribeRawMessage<T> path is preferred for compile-time payload
     * typing.
     */
    FDelegateHandle SubscribeMessageDynamic(
        FGameplayTag Channel,
        FOnSignalReceived Delegate,
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);

    /**
     * Typed-filter variant of SubscribeMessageDynamic. The bound handler only fires when the incoming
     * payload's UScriptStruct matches PayloadType or derives from it - same semantic as the C++ template
     * SubscribeMessage<T>. Use when the BP handler only wants events carrying a specific payload type
     * without per-handler FInstancedStruct-extraction branches in every callback body.
     *
     * PayloadType must be non-null; null is treated as "no filter passes" and the subscription silently
     * delivers nothing (defensive - prevents a spuriously-null type from acting as a wildcard).
     */
    FDelegateHandle SubscribeMessageOfType(
        FGameplayTag Channel,
        UScriptStruct* PayloadType,
        FOnSignalReceived Delegate,
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe);

    /**
     * Remove every subscription on every channel whose Listener is the given object. Single-call cleanup intended for
     * EndPlay / BeginDestroy on subscriber objects with many subscriptions across many channels - avoids the
     * per-(Channel, Handle) bookkeeping that UnsubscribeMessage requires. Compares raw UObject pointers
     * (TWeakObjectPtr::Get() == Listener), so subclasses and unrelated objects are not affected. No-op if Listener is
     * nullptr (refuses the call rather than incidentally purging stale records). Safe to call from inside a publishing
     * walk - the walker snapshots the per-channel array before iterating, so removals only affect subsequent publishes.
     *
     * Preserves subscriber insertion order in each affected channel - the broadcast-ordering contract that
     * state-before-broadcast subscribers depend on continues to hold for surviving subscribers.
     */
    void UnsubscribeListener(UObject* Listener);
    
    /**
     * Remove this listener's subscriptions on ONE channel, leaving everything it hears elsewhere intact. The middle
     * ground between UnsubscribeMessage, which needs the handle from a specific Subscribe* call, and
     * UnsubscribeListener, which drops every channel the object is on.
     *
     * *** IT DROPS EVERY BINDING THE LISTENER HAS ON THAT CHANNEL, not one of them. *** An object with two handlers
     * bound to the same channel loses both, because the channel is the unit this one works in - that is what a caller
     * asking to stop hearing a channel means. Reach for UnsubscribeMessage when one specific binding is the subject.
     *
     * Returns how many subscriptions were removed, so a caller can tell "nothing was listening" from "something was,
     * and now is not". Preserves subscriber insertion order among survivors, same as UnsubscribeListener, so the
     * broadcast-ordering contract that state-before-broadcast subscribers depend on keeps holding.
     */
    int32 UnsubscribeFromChannel(FGameplayTag Channel, UObject* Listener);

    /**
     * Called once for every publish, before any subscriber hears it and whether or not anyone is subscribed. For a tool that
     * writes down or passes on what the bus carries, such as a log, a replay, or a network mirror. Gameplay code subscribes to
     * a channel instead.
     *
     * Channels is the channel the event went out on, or the whole set for a publish on several, with invalid tags and repeats
     * already dropped. bAllChannels is as the publisher passed it, and false for a publish on one channel. Calling
     * PublishMessageOnChannelsRaw with the same three reaches the same handlers the same number of times.
     *
     * A publish made by a subscriber is reported when it is made, partway through the publish that called the subscriber.
     * Nothing is reported for a publish with no valid channel, or once the game is shutting down.
     */
    FOnSignalPublished OnMessagePublished;

    /**
     * Identity for "this object, called through this function" - the deduplication key for a publish. See
     * FSignalSubscriberRecord::HandlerKey for why the listener alone is not enough.
     *
     * A pointer-to-member is not a plain address; on MSVC it widens once multiple or virtual inheritance is in play,
     * so it is hashed by its bytes rather than cast. That representation is stable for the life of the process, which
     * is all this needs - the key is compared only against other keys inside a single publish, and is never stored,
     * serialized, or compared across runs.
     */
    template<typename ListenerType, typename FuncType>
    static uint64 MakeHandlerKey(const ListenerType* Listener, FuncType Function)
    {
        uint64 Key = 1469598103934665603ULL;                       // FNV-1a offset basis
        auto Fold = [&Key](const uint8* Bytes, const int32 Count)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                Key = (Key ^ Bytes[Index]) * 1099511628211ULL;     // FNV-1a prime
            }
        };

        const UPTRINT ListenerBits = reinterpret_cast<UPTRINT>(Listener);
        Fold(reinterpret_cast<const uint8*>(&ListenerBits), sizeof(ListenerBits));

        // ONLY THE LEADING WORD OF THE MEMBER POINTER. Its first pointer-sized field is the function address and is
        // the part that actually identifies the handler; anything after it is adjustment data the compiler may leave
        // partly uninitialized, so folding the whole object makes one handler hash differently from one call site to
        // the next - the same handler subscribed in two separate passes then looks like two handlers and neither
        // deduplicates against the other.
        static_assert(sizeof(Function) >= sizeof(void*), "member pointer narrower than a code address");
        Fold(reinterpret_cast<const uint8*>(&Function), sizeof(void*));

        return Key == 0 ? 1 : Key;                                 // 0 is reserved for "no key"
    }

    /** The dynamic-delegate counterpart: a UFunction name is already a stable identity, so no byte-hashing. */
    static uint64 MakeDynamicHandlerKey(const UObject* Listener, const FName FunctionName)
    {
        const uint64 Key = HashCombineFast(::PointerHash(Listener), GetTypeHash(FunctionName));
        return Key == 0 ? 1 : Key;
    }

    /**
     * MakeHandlerKey for a subscription with a bound value: the same identity with the value counted in, so one function on
     * one object is a separate handler for each value it is bound with. BoundType is one of the kinds the bound-value form
     * of SubscribeMessage lists.
     */
    template<typename ListenerType, typename FuncType, typename BoundType>
    static uint64 MakeBoundHandlerKey(const ListenerType* Listener, FuncType Function, const BoundType& BoundValue)
    {
        uint64 Key = MakeHandlerKey(Listener, Function);
        auto Fold = [&Key](const void* Bytes, const int32 Count)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                Key = (Key ^ static_cast<const uint8*>(Bytes)[Index]) * 1099511628211ULL;     // FNV-1a prime, as in MakeHandlerKey
            }
        };

        // What is folded in has to be the same bytes exactly when two values are equal. A pointer's, an integer's, and an
        // enum's own bytes are. A struct's may not be, because it can hold padding or compare by less than all of itself,
        // so each kind of struct below is folded by the parts it compares with.
        if constexpr (std::is_pointer_v<BoundType> || std::is_integral_v<BoundType> || std::is_enum_v<BoundType>)
        {
            Fold(&BoundValue, sizeof(BoundType));
        }
        else if constexpr (std::is_same_v<BoundType, FGuid>)
        {
            const uint32 Parts[] = { BoundValue.A, BoundValue.B, BoundValue.C, BoundValue.D };
            Fold(Parts, sizeof(Parts));
        }
        else if constexpr (std::is_same_v<BoundType, FName>)
        {
            // Not the name's own bytes: in the editor those also hold how the name was capitalized, and two equal names can differ in that.
            const uint64 NameBits = BoundValue.ToUnstableInt();
            Fold(&NameBits, sizeof(NameBits));
        }
        else if constexpr (std::is_same_v<BoundType, FGameplayTag>)
        {
            const uint64 NameBits = BoundValue.GetTagName().ToUnstableInt();
            Fold(&NameBits, sizeof(NameBits));
        }
        else
        {
            static_assert(sizeof(BoundType) == 0, "A bound value must be a pointer, an integer, an enum, an FGuid, an FName, or an FGameplayTag.");
        }

        return Key == 0 ? 1 : Key;                                 // 0 is reserved for "no key"
    }

private:
    /**
     * Internal dispatcher for multichannel publishes. Channels assumed valid and deduplicated upstream, which
     * PublishMessageOnChannelsRaw enforces. Implements the deduplication-on / sibling-publish split based on bAllChannels.
     */
    void DispatchOnChannels(const TArray<FGameplayTag>& Channels, const FInstancedStruct& Payload, bool bAllChannels);

    /** Every Subscribe function ends here. Numbers the record, stores it, and returns its handle. */
    FDelegateHandle AddSubscription(FGameplayTag Channel, FSignalSubscriberRecord&& Record);

    // The four below are the world state's bookkeeping for catching a subscriber up. It lives here because it has to end when
    // the subscription does.
    friend class UWorldStateSubsystem;

    /** False once the subscription has been removed, or its listener is gone. */
    bool IsSubscribed(FGameplayTag Channel, FDelegateHandle Handle) const;

    /** Marks one subscription as caught up. */
    void MarkCaughtUp(FGameplayTag Channel, FDelegateHandle Handle);

    /** True when this handler has a caught-up subscription that a publish on Tag would reach. */
    bool IsCaughtUpOn(const UObject* Listener, uint64 HandlerKey, FGameplayTag Tag) const;

    /** Unmarks every subscription a publish on Tag would reach. For a fact that became true without being published. */
    void ClearCaughtUpOn(FGameplayTag Tag);

    TMap<FGameplayTag, TArray<FSignalSubscriberRecord>> ChannelSubscribers;

    /** How many subscriptions have ever been made. The newest one's Number. */
    uint64 SubscriptionsMade = 0;

    bool bIsShuttingDown = false;
};

template<typename T>
void USignalSubsystem::PublishMessage(const FGameplayTag Channel, const T& Payload)
{
    if (bIsShuttingDown) return;

    UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::Publish: channel='%s' type='%s'"),
        *Channel.ToString(),
        *T::StaticStruct()->GetName());

    PublishRawMessage(Channel, FInstancedStruct::Make<T>(Payload));
}

template<typename T, typename ListenerType>
FDelegateHandle USignalSubsystem::SubscribeMessage(const FGameplayTag Channel, ListenerType* Listener, void(ListenerType::* Function)(FGameplayTag, const T&), ESignalRoutingMode Routing)
{
    check(IsInGameThread());

    UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::Subscribe: channel='%s' listener='%s'(%p) key=%llu"),
        *Channel.ToString(),
        Listener ? *Listener->GetName() : TEXT("null"),
        Listener,
        MakeHandlerKey(Listener, Function));

    FSignalSubscriberRecord Record;
    Record.Listener = TWeakObjectPtr<UObject>(Listener);
    Record.Handle = FDelegateHandle{FDelegateHandle::EGenerateNewHandleType::GenerateNewHandle};
    Record.Routing = Routing;
    Record.HandlerKey = MakeHandlerKey(Listener, Function);
    Record.Dispatcher = [WeakListener = TWeakObjectPtr<ListenerType>(Listener), Function]
        (const FGameplayTag ActualChannel, const FInstancedStruct& Struct)
        {
            if (!WeakListener.IsValid()) return false;
            const T* Typed = Struct.GetPtr<T>();
            if (!Typed) return false;
            (WeakListener.Get()->*Function)(ActualChannel, *Typed);
            return true;
        };

    return AddSubscription(Channel, MoveTemp(Record));
}

template<typename T, typename ListenerType, typename BoundType>
FDelegateHandle USignalSubsystem::SubscribeMessage(const FGameplayTag Channel, ListenerType* Listener, void(ListenerType::* Function)(FGameplayTag, const T&, BoundType), TIdentity_T<BoundType> BoundValue, ESignalRoutingMode Routing)
{
    static_assert(!std::is_reference_v<BoundType> || std::is_const_v<std::remove_reference_t<BoundType>>, "A handler takes its bound value by value or by const reference.");
    check(IsInGameThread());

    // The subscription's own copy, whichever way Function takes it.
    const std::decay_t<BoundType> KeptValue = BoundValue;
    const uint64 Key = MakeBoundHandlerKey(Listener, Function, KeptValue);

    UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::Subscribe: channel='%s' listener='%s'(%p) key=%llu (with a bound value)"),
        *Channel.ToString(),
        Listener ? *Listener->GetName() : TEXT("null"),
        Listener,
        Key);

    FSignalSubscriberRecord Record;
    Record.Listener = TWeakObjectPtr<UObject>(Listener);
    Record.Handle = FDelegateHandle{FDelegateHandle::EGenerateNewHandleType::GenerateNewHandle};
    Record.Routing = Routing;
    Record.HandlerKey = Key;
    Record.Dispatcher = [WeakListener = TWeakObjectPtr<ListenerType>(Listener), Function, KeptValue]
        (const FGameplayTag ActualChannel, const FInstancedStruct& Struct)
        {
            if (!WeakListener.IsValid()) return false;
            const T* Typed = Struct.GetPtr<T>();
            if (!Typed) return false;
            (WeakListener.Get()->*Function)(ActualChannel, *Typed, KeptValue);
            return true;
        };

    return AddSubscription(Channel, MoveTemp(Record));
}

template<typename T, typename ListenerType>
FDelegateHandle USignalSubsystem::SubscribeRawMessage(const FGameplayTag Channel, ListenerType* Listener, void(ListenerType::* Function)(FGameplayTag, const FInstancedStruct&), ESignalRoutingMode Routing)
{
    check(IsInGameThread());

    UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::SubscribeRaw: channel='%s' filter='%s' listener='%s'"),
        *Channel.ToString(),
        *T::StaticStruct()->GetName(),
        Listener ? *Listener->GetName() : TEXT("null"));

    FSignalSubscriberRecord Record;
    Record.Listener = TWeakObjectPtr<UObject>(Listener);
    Record.Handle = FDelegateHandle{FDelegateHandle::EGenerateNewHandleType::GenerateNewHandle};
    Record.Routing = Routing;
    Record.HandlerKey = MakeHandlerKey(Listener, Function);
    Record.Dispatcher = [WeakListener = TWeakObjectPtr<ListenerType>(Listener), Function]
        (const FGameplayTag ActualChannel, const FInstancedStruct& Struct)
        {
            if (!WeakListener.IsValid()) return false;
            if (!Struct.GetPtr<T>()) return false;
            (WeakListener.Get()->*Function)(ActualChannel, Struct);
            return true;
        };

    return AddSubscription(Channel, MoveTemp(Record));
}

template<typename T>
void USignalSubsystem::PublishMessageOnChannels(TArray<FGameplayTag> Channels, const T& Event, bool bAllChannels)
{
    if (bIsShuttingDown) return;

    UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::PublishOnChannels: channelCount=%d type='%s' bAllChannels=%s"),
        Channels.Num(),
        *T::StaticStruct()->GetName(),
        bAllChannels ? TEXT("true") : TEXT("false"));

    PublishMessageOnChannelsRaw(MoveTemp(Channels), FInstancedStruct::Make<T>(Event), bAllChannels);
}


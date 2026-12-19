// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "StructUtils/InstancedStruct.h"
#include "GameplayTagContainer.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Signals/Types/SignalRoutingFlags.h"
#include "Utilities/SimpleCoreLog.h"
#include "SignalSubsystem.generated.h"

// A feature owns the lifetime. SimpleCore knows nothing about quests.
struct FSignalDeliveryDomain
{
	uint64 Generation = 0;
	bool bCleanupOnly = false;
};

/**
 * One record per Subscribe* call. Handle is the unique unsubscribe key; Listener is the GC-safe back-reference used
 * to skip stale subscribers without invoking; Dispatcher is the typed unpack closure built at subscription time.
 *
 * HandlerKey is the DEDUPLICATION discriminator, and it is deliberately not the Handle. One object can hold several
 * subscriptions whose channels overlap - a component watching a questline AND one of its Steps, say - and those are
 * several handles but ONE handler. Keyed by handle, that object is called once per subscription and sees the same
 * event two or three times; keyed by (listener, handler) it is called once, which is what the publish contract has
 * always said. Two subscriptions on one object bound to DIFFERENT functions stay distinct, because they are two
 * genuine handlers.
 */
struct FSignalSubscriberRecord
{
    TWeakObjectPtr<UObject> Listener;
    FDelegateHandle Handle;

    /** (listener, bound function) identity. Zero means "fall back to Handle" - see MakeHandlerKey. */
    uint64 HandlerKey = 0;
    TFunction<void(FGameplayTag, const FInstancedStruct&)> Dispatcher;
    /**
     * Per-subscription routing mode. Picks which directional walks this subscription participates in. Defaults
     * to Descendants - receive on the exact channel OR any descendant (the bus's hierarchical-delivery default).
     */
    ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe;

    FName Role;
    TFunction<bool(const FInstancedStruct&)> Accepts;
    bool bHasArguments = false;
    uint64 Registration = 0;
};

/**
 * Dynamic delegate type for Blueprint-callable subscriptions. Matches the bus's typed-payload dispatch shape
 * but receives FInstancedStruct on the BP side so the handler can branch on payload type via UE's
 * GetInstancedStructValue / typed-extraction nodes. C++ subscribers should keep using the templated
 * SubscribeMessage<T> for compile-time payload typing; this surface is for BP.
 */
DECLARE_DYNAMIC_DELEGATE_TwoParams(FOnSignalReceived, FGameplayTag, MatchedChannel, FInstancedStruct, Payload);

UCLASS()
class SIMPLECORE_API USignalSubsystem : public UGameInstanceSubsystem
{
    GENERATED_BODY()

public:
    virtual void Deinitialize() override;

    /**
     * Publish a message on Channel. Walks the tag hierarchy from Channel up to root, notifying all subscribers on each ancestor.
     * Visited-set deduplication prevents double-firing at convergence points. Subscribers always receive the original published
     * tag, not the ancestor being walked, so a subscriber on a parent tag, like Quest.Questline1, knows exactly which descendant fired.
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
     * hierarchy independently. A handler fires once per listener and role (by handle if the handler is unknown), with the callback's first arg set to the channel from the publishing set most specific to that
     * subscriber's bound tag (longest channel where the subscriber's tag is an ancestor or equal; tie-break by input
     * array order).
     *
     * Channels route, payloads decide. The payload is packed once and delivered identically across all subscribers - no
     * per-channel mutation, no payload divergence. Identity that subscribers must reliably branch on belongs in the payload
     * (e.g., a publisher-set canonical identity field); the callback's first arg is delivery metadata, not event identity.
     *
     * bAllChannels=true opts out of dedupe: bus fires once per channel as a naive sibling-publish would. Payload still
     * identical across deliveries; only the dedupe guarantee is dropped. Use for debug tools, observability surfaces, or
     * genuinely-distinct-scope publishes where every channel must reach its own subscribers.
     *
     * Single and multiple channels use the same dispatcher. Each visited channel gets its own listener snapshot.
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
     */
    template<typename T, typename ListenerType, typename... PayloadTypes>
    FDelegateHandle SubscribeMessage(
        FGameplayTag Channel,
        ListenerType* Listener,
        void(ListenerType::* Function)(FGameplayTag, const T&, PayloadTypes...),
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe,
        PayloadTypes... Payload);

    // Different roles opt in to distinct deliveries to the same method.
    template<typename T, typename ListenerType, typename... PayloadTypes>
    FDelegateHandle SubscribeMessageForRole(FName Role, FGameplayTag Channel, ListenerType* Listener,
        void(ListenerType::* Function)(FGameplayTag, const T&, PayloadTypes...),
        ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe, PayloadTypes... Payload);

    /** Would this channel reach any of these live subscriptions, before payload filtering? */
    bool HasChannelRoute(FGameplayTag Channel, const TSet<FDelegateHandle>& Handles) const;
    bool IsSubscribed(FGameplayTag Channel, FDelegateHandle Handle) const;

    /** For command owners only. Is this exact binding still live and older than the current publication?
     *  Ordinary observers instead receive the snapshot taken on entry to their channel. */
    bool IsCurrentRecipient(FGameplayTag Channel, FDelegateHandle Handle) const;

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
     * Returns the handle for the rare adopter case that wants per-(channel, handle) cleanup; most BP callers
     * should rely on UnsubscribeListener(this) at teardown rather than tracking handles.
     *
     * BP adopters consume this via USimpleCoreBlueprintLibrary::SubscribeMessage. Direct C++ use is supported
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
     * walk - the walker snapshots the per-channel array before iterating, so a removal takes effect on the next visit to that
     * channel. A parent that has not yet been visited sees the change in the current publication.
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

	void BindLifetime(const UScriptStruct* Family, const TSharedRef<FSignalDeliveryDomain>& Lifetime)
	{
		Lifetimes.Add(Family, Lifetime);
	}

private:
	TMap<const UScriptStruct*, TWeakPtr<FSignalDeliveryDomain>> Lifetimes;
    /**
     * Internal dispatcher for multichannel publishes. Channels assumed valid and deduplicated upstream, which
     * PublishMessageOnChannelsRaw enforces. Implements the deduplication-on / sibling-publish split based on bAllChannels.
     */
	friend class UWorldStateSubsystem;
    void DispatchOnChannels(const TArray<FGameplayTag>& Channels, const FInstancedStruct& Payload, bool bAllChannels,
		TFunctionRef<bool()> IsCurrent = [] { return true; });

    FDelegateHandle RegisterListener(FGameplayTag Channel, FSignalSubscriberRecord&& Record);
    uint64 LastRegistration = 0;
    uint64 AudienceLimit = 0;
    void VisitChannelRoutes(FGameplayTag Actual, TFunctionRef<void(FGameplayTag, const TArray<FSignalSubscriberRecord>&)> Visit) const;
    TMap<FGameplayTag, TArray<FSignalSubscriberRecord>> ChannelSubscribers;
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

template<typename T, typename ListenerType, typename... PayloadTypes>
FDelegateHandle USignalSubsystem::SubscribeMessage(const FGameplayTag Channel, ListenerType* Listener,
    void(ListenerType::* Function)(FGameplayTag, const T&, PayloadTypes...), ESignalRoutingMode Routing, PayloadTypes... Payload)
{
    check(IsInGameThread());

    return SubscribeMessageForRole<T>(NAME_None, Channel, Listener, Function, Routing, MoveTemp(Payload)...);
}

template<typename T, typename ListenerType, typename... PayloadTypes>
FDelegateHandle USignalSubsystem::SubscribeMessageForRole(FName Role, FGameplayTag Channel, ListenerType* Listener,
    void(ListenerType::* Function)(FGameplayTag, const T&, PayloadTypes...), ESignalRoutingMode Routing, PayloadTypes... Payload)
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
    Record.Accepts = [](const FInstancedStruct& Value){ return Value.GetPtr<T>() != nullptr; };
    Record.Role = Role;
    Record.bHasArguments = sizeof...(PayloadTypes) > 0;
    Record.Dispatcher = [WeakListener = TWeakObjectPtr<ListenerType>(Listener), Function,
        BoundPayload = MakeTuple(MoveTemp(Payload)...)]
        (const FGameplayTag ActualChannel, const FInstancedStruct& Struct)
        {
            if (ListenerType* Target = WeakListener.Get())
            {
                if (const T* Typed = Struct.GetPtr<T>()) BoundPayload.ApplyAfter(Function, Target, ActualChannel, *Typed);
            }
        };

    return RegisterListener(Channel, MoveTemp(Record));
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
    Record.Accepts = [](const FInstancedStruct& Value){ return Value.GetPtr<T>() != nullptr; };
    Record.Dispatcher = [WeakListener = TWeakObjectPtr<ListenerType>(Listener), Function]
        (const FGameplayTag ActualChannel, const FInstancedStruct& Struct)
        {
            if (!WeakListener.IsValid()) return;
            if (Struct.GetPtr<T>())
            {
                (WeakListener.Get()->*Function)(ActualChannel, Struct);
            }
        };

    return RegisterListener(Channel, MoveTemp(Record));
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


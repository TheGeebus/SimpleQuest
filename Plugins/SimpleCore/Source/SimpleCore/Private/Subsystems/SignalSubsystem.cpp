// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Subsystems/SignalSubsystem.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Utilities/SignalChannelUtils.h"


void USignalSubsystem::Deinitialize()
{
    bIsShuttingDown = true;
    ChannelSubscribers.Empty();
    Super::Deinitialize();
}

void USignalSubsystem::PublishRawMessage(const FGameplayTag Channel, const FInstancedStruct& Payload)
{
    if (bIsShuttingDown) return;

    if (Channel.IsValid()) DispatchOnChannels({Channel}, Payload, false);
}

FDelegateHandle USignalSubsystem::RegisterListener(FGameplayTag Channel, FSignalSubscriberRecord&& Record)
{
    Record.Registration = ++LastRegistration;
    const FDelegateHandle Handle = Record.Handle;
    ChannelSubscribers.FindOrAdd(Channel).Add(MoveTemp(Record));
    return Handle;
}

bool USignalSubsystem::IsCurrentRecipient(FGameplayTag Channel, FDelegateHandle Handle) const
{
    const auto* Records = ChannelSubscribers.Find(Channel);
    return Records && Records->ContainsByPredicate([&](const FSignalSubscriberRecord& Record)
    {
        return Record.Handle == Handle && Record.Registration <= AudienceLimit && Record.Listener.IsValid();
    });
}

bool USignalSubsystem::IsSubscribed(FGameplayTag Channel, FDelegateHandle Handle) const
{
    const auto* Records = ChannelSubscribers.Find(Channel);
    return Records && Records->ContainsByPredicate([Handle](const FSignalSubscriberRecord& Record)
        { return Record.Handle == Handle && Record.Listener.IsValid(); });
}

void USignalSubsystem::UnsubscribeMessage(const FGameplayTag Channel, const FDelegateHandle Handle)
{
    if (TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(Channel))
    {
        // Handles are unique per Subscribe* call (UE's atomic ID counter), so at most one record
        // can match - IndexOfByPredicate's first-match semantic is correct and faster than RemoveAll.
        const int32 FoundIndex = Records->IndexOfByPredicate(
            [Handle](const FSignalSubscriberRecord& R) { return R.Handle == Handle; });
        if (FoundIndex != INDEX_NONE)
        {
            Records->RemoveAt(FoundIndex, 1, EAllowShrinking::No);
            UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::Unsubscribe: channel='%s'"), *Channel.ToString());
        }
        if (Records->IsEmpty())
        {
            ChannelSubscribers.Remove(Channel);
        }
    }
}

FDelegateHandle USignalSubsystem::SubscribeMessageDynamic(FGameplayTag Channel, FOnSignalReceived Delegate, ESignalRoutingMode Routing)
{
    check(IsInGameThread());

    UObject* Listener = Delegate.GetUObject();
    if (!Listener)
    {
        UE_LOG(LogSimpleCore, Warning, TEXT("Signal::SubscribeDynamic: channel='%s' rejected - delegate has no bound UObject"),
            *Channel.ToString());
        return FDelegateHandle();
    }

    UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::SubscribeDynamic: channel='%s' listener='%s'"),
        *Channel.ToString(), *Listener->GetName());

    FSignalSubscriberRecord Record;
    Record.Listener = TWeakObjectPtr<UObject>(Listener);
    Record.Handle = FDelegateHandle{FDelegateHandle::EGenerateNewHandleType::GenerateNewHandle};
    Record.Routing = Routing;
    // Same (listener, handler) identity the templated paths use - see FSignalSubscriberRecord::HandlerKey. A dynamic
    // delegate names its function, so the pair is available directly and needs no byte-hashing.
    Record.HandlerKey = USignalSubsystem::MakeDynamicHandlerKey(Listener, Delegate.GetFunctionName());
    Record.Dispatcher = [WeakListener = TWeakObjectPtr<UObject>(Listener), Delegate]
        (const FGameplayTag ActualChannel, const FInstancedStruct& Struct)
    {
        if (!WeakListener.IsValid()) return;
        if (Delegate.IsBound())
        {
            Delegate.Execute(ActualChannel, Struct);
        }
    };

    return RegisterListener(Channel, MoveTemp(Record));
}

FDelegateHandle USignalSubsystem::SubscribeMessageOfType(FGameplayTag Channel, UScriptStruct* PayloadType, FOnSignalReceived Delegate, ESignalRoutingMode Routing)
{
    check(IsInGameThread());

    UObject* Listener = Delegate.GetUObject();
    if (!Listener)
    {
        UE_LOG(LogSimpleCore, Warning, TEXT("Signal::SubscribeOfType: channel='%s' rejected - delegate has no bound UObject"),
            *Channel.ToString());
        return FDelegateHandle();
    }

    UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::SubscribeOfType: channel='%s' type='%s' listener='%s'"),
        *Channel.ToString(),
        PayloadType ? *PayloadType->GetName() : TEXT("<null>"),
        *Listener->GetName());

    FSignalSubscriberRecord Record;
    Record.Listener = TWeakObjectPtr<UObject>(Listener);
    Record.Handle = FDelegateHandle{FDelegateHandle::EGenerateNewHandleType::GenerateNewHandle};
    Record.Routing = Routing;
    // Same (listener, handler) identity the templated paths use - see FSignalSubscriberRecord::HandlerKey. A dynamic
    // delegate names its function, so the pair is available directly and needs no byte-hashing.
    Record.HandlerKey = USignalSubsystem::MakeDynamicHandlerKey(Listener, Delegate.GetFunctionName());
    Record.Accepts = [Type = TWeakObjectPtr<UScriptStruct>(PayloadType)](const FInstancedStruct& Value)
    {
        const auto* Actual = Value.GetScriptStruct();
        return Type.IsValid() && Actual && Actual->IsChildOf(Type.Get());
    };
    Record.Dispatcher = [WeakListener = TWeakObjectPtr<UObject>(Listener), PayloadType, Delegate]
        (const FGameplayTag ActualChannel, const FInstancedStruct& Struct)
    {
        if (!WeakListener.IsValid()) return;
        if (!PayloadType) return;
        const UScriptStruct* ActualType = Struct.GetScriptStruct();
        if (!ActualType || !ActualType->IsChildOf(PayloadType)) return;
        if (Delegate.IsBound())
        {
            Delegate.Execute(ActualChannel, Struct);
        }
    };

    return RegisterListener(Channel, MoveTemp(Record));
}

void USignalSubsystem::UnsubscribeListener(UObject* Listener)
{
    if (!Listener || bIsShuttingDown) return;

    int32 RemovedCount = 0;
    int32 CompactedChannels = 0;

    // Map-iterator-with-RemoveCurrent is the safe idiom for "iterate and conditionally drop entries"; we can't collect
    // channels-to-remove and apply post-loop because the inner per-channel mutation is what creates the empty arrays.
    for (auto It = ChannelSubscribers.CreateIterator(); It; ++It)
    {
        TArray<FSignalSubscriberRecord>& Records = It.Value();
        RemovedCount += Records.RemoveAll([Listener](const FSignalSubscriberRecord& R) { return R.Listener.Get() == Listener; });
        if (Records.IsEmpty())
        {
            It.RemoveCurrent();
            ++CompactedChannels;
        }
    }

    if (RemovedCount > 0)
    {
        UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::UnsubscribeListener: listener='%s' removed=%d compacted=%d"),
            *Listener->GetName(), RemovedCount, CompactedChannels);
    }
}

int32 USignalSubsystem::UnsubscribeFromChannel(const FGameplayTag Channel, UObject* Listener)
{
    if (!Listener || !Channel.IsValid() || bIsShuttingDown) return 0;

    TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(Channel);
    if (!Records) return 0;

    // RemoveAll rather than IndexOfByPredicate's first match: one object may hold several bindings on a channel, and
    // the channel is the unit here. Survivors keep their relative order, which is the broadcast-ordering contract.
    const int32 RemovedCount = Records->RemoveAll([Listener](const FSignalSubscriberRecord& R) { return R.Listener.Get() == Listener; });

    if (Records->IsEmpty())
    {
        ChannelSubscribers.Remove(Channel);  // invalidates Records - nothing reads it past here
    }

    if (RemovedCount > 0)
    {
        UE_LOG(LogSimpleCore, Verbose, TEXT("Signal::UnsubscribeFromChannel: channel='%s' listener='%s' removed=%d"),
            *Channel.ToString(),
            *Listener->GetName(),
            RemovedCount);
    }
    return RemovedCount;
}

void USignalSubsystem::PublishMessageOnChannelsRaw(TArray<FGameplayTag> Channels, const FInstancedStruct& Payload, bool bAllChannels)
{
    if (bIsShuttingDown) return;

    TRACE_CPUPROFILER_EVENT_SCOPE(USignalSubsystem_PublishMessageOnChannelsRaw);

    // Drop invalid tags and de-duplicate the channel set up front. Subscriber deduplication downstream depends on each channel
    // being walked at most once; trusting caller-side cleanliness would couple bus correctness to consumer discipline.
    TArray<FGameplayTag> CleanChannels;
    CleanChannels.Reserve(Channels.Num());
    TSet<FGameplayTag> ChannelSet;
    ChannelSet.Reserve(Channels.Num());
    for (const FGameplayTag& C : Channels)
    {
        if (C.IsValid() && !ChannelSet.Contains(C))
        {
            ChannelSet.Add(C);
            CleanChannels.Add(C);
        }
    }
    if (CleanChannels.IsEmpty()) return;

    DispatchOnChannels(CleanChannels, Payload, bAllChannels);
}

void USignalSubsystem::VisitChannelRoutes(FGameplayTag Actual,
    TFunctionRef<void(FGameplayTag, const TArray<FSignalSubscriberRecord>&)> Visit) const
{
    for (auto Bound = Actual; Bound.IsValid(); Bound = Bound.RequestDirectParent())
        if (const auto* Records = ChannelSubscribers.Find(Bound)) Visit(Bound, *Records);
}

namespace
{
    bool MatchesRoute(FGameplayTag Actual, FGameplayTag Bound, const FSignalSubscriberRecord& Entry)
    {
        return Entry.Listener.IsValid() && (Bound == Actual || FSignalRoutingDefaults::IncludesDescendants(Entry.Routing));
    }
}

bool USignalSubsystem::HasChannelRoute(FGameplayTag Channel, const TSet<FDelegateHandle>& Handles) const
{
    bool bFound = false;
    VisitChannelRoutes(Channel, [&](FGameplayTag Bound, const TArray<FSignalSubscriberRecord>& Records)
    {
        bFound |= Records.ContainsByPredicate([&](const FSignalSubscriberRecord& Entry)
        { return MatchesRoute(Channel, Bound, Entry) && Handles.Contains(Entry.Handle); });
    });
    return bFound;
}

void USignalSubsystem::DispatchOnChannels(const TArray<FGameplayTag>& Channels, const FInstancedStruct& Payload, bool bAllChannels,
		TFunctionRef<bool()> IsCurrent)
{
    // Command owners may use this cut-off to reject a replacement binding. A nested
    // publication gets a fresh cut-off and restores the outer one when it returns.
    const TGuardValue<uint64> Scope(AudienceLimit, LastRegistration);
    TSharedPtr<FSignalDeliveryDomain> Lifetime;
	for (auto* Type = Payload.GetScriptStruct(); Type; Type = Cast<UScriptStruct>(Type->GetSuperStruct()))
	{
		if (const auto* Bound = Lifetimes.Find(Type))
		{
			Lifetime = Bound->Pin();
			if (!Lifetime || Lifetime->bCleanupOnly) return;
			break;
		}
	}
	const uint64 Generation = Lifetime ? Lifetime->Generation : 0;
    // Rank channels without looking at their listeners. Exact-only records always see their own channel.
    TMap<FGameplayTag, FGameplayTag> Best;
    if (!bAllChannels && Channels.Num() > 1)
    {
        TMap<FGameplayTag, int32> Depths;
        for (const auto Actual : Channels)
        {
            int32 Depth = 0;
            for (auto Tag = Actual; Tag.IsValid(); Tag = Tag.RequestDirectParent()) ++Depth;
            for (auto Tag = Actual; Tag.IsValid(); Tag = Tag.RequestDirectParent())
            {
                int32& Deepest = Depths.FindOrAdd(Tag);
                if (Depth <= Deepest) continue;
                Deepest = Depth;
                Best.Add(Tag, Actual);
            }
        }
    }

    struct FDelivery
    {
        FGameplayTag Actual;
        TWeakObjectPtr<UObject> Listener;
        uint64 Handler;
        FName Role;
        FDelegateHandle Handle;
        bool bHasArguments;
    };
    TArray<FDelivery, TInlineAllocator<8>> Delivered;
    const auto CanContinue = [&]
    {
        return !bIsShuttingDown && IsCurrent() && (!Lifetime || Lifetime->Generation == Generation);
    };
    for (const auto Actual : Channels)
    {
        VisitChannelRoutes(Actual, [&](FGameplayTag Bound, const TArray<FSignalSubscriberRecord>& Records)
        {
            if (!CanContinue()) return;
            // Callbacks can remove this channel or add a listener on an unvisited ancestor.
            const auto Snapshot = Records;
            for (const auto& Entry : Snapshot)
            {
                if (!CanContinue()) return;
                if (!MatchesRoute(Actual, Bound, Entry) || (Entry.Accepts && !Entry.Accepts(Payload))) continue;
                const auto* Prior = Delivered.FindByPredicate([&](const FDelivery& Other)
                {
                    if (bAllChannels && Actual != Other.Actual) return false;
                    return Entry.HandlerKey ? Other.Listener == Entry.Listener && Other.Handler == Entry.HandlerKey
                        && Other.Role == Entry.Role : Other.Handle == Entry.Handle;
                });
                if (Prior)
                {
                    if (Prior->Handle != Entry.Handle && (Entry.bHasArguments || Prior->bHasArguments))
                        UE_LOG(LogSimpleCore, Verbose, TEXT("Overlapping bound subscriptions for %s. Give independent deliveries different roles."), *Entry.Listener->GetName());
                    continue;
                }
                Delivered.Add({Actual, Entry.Listener, Entry.HandlerKey, Entry.Role, Entry.Handle, Entry.bHasArguments});
                const auto* Preferred = FSignalRoutingDefaults::IncludesDescendants(Entry.Routing) ? Best.Find(Bound) : nullptr;
                Entry.Dispatcher(Preferred ? *Preferred : Actual, Payload);
            }
        });
    }
}

// Alternative for a separate, revocable command bus. Freeze the whole audience before callbacks
// and revoke undelivered commands on unsubscribe. Applying this to ordinary signals also revokes
// notifications already promised to a live subscriber and hides changes on unvisited parents.
// Original DispatchOnChannels body after resolving Lifetime and Generation:
// 	struct FDelivery
// 	{
//         FGameplayTag Bound;
//         FGameplayTag Actual;
//         FSignalSubscriberRecord Record;
//         int32 Depth;
//     };
//     TArray<FDelivery, TInlineAllocator<8>> Pending;
//     for (const FGameplayTag Actual : Channels)
//     {
//         int32 Depth = 0;
//         for (auto Tag = Actual; Tag.IsValid(); Tag = Tag.RequestDirectParent()) ++Depth;
//         VisitChannelRoutes(Actual, [&](FGameplayTag Bound, const FSignalSubscriberRecord& Entry)
//         {
//             if (!Entry.Accepts || Entry.Accepts(Payload)) Pending.Add({Bound, Actual, Entry, Depth});
//         });
//     }
//     // A handler claims its first eligible registration in publication order.
//     // Specificity only resolves several matches of that same subscription.
//     const auto SameRoute = [bAllChannels](const FDelivery& A, const FDelivery& B)
//     {
//         if (bAllChannels && A.Actual != B.Actual) return false;
//         const auto& L = A.Record;
//         const auto& R = B.Record;
//         return L.HandlerKey ? R.Listener == L.Listener && R.HandlerKey == L.HandlerKey && R.Role == L.Role
//             : R.Handle == L.Handle;
//     };
//     TArray<const FDelivery*, TInlineAllocator<8>> Delivered;
//     for (const FDelivery& Item : Pending)
//     {
//         const auto& Entry = Item.Record;
//         if (bIsShuttingDown || !IsCurrent() || (Lifetime && Lifetime->Generation != Generation)) break;
//         if (!IsSubscribed(Item.Bound, Entry.Handle)) continue;
//         const auto* Prior = Delivered.FindByPredicate([&](const FDelivery* Other) { return SameRoute(Item, *Other); });
//         if (Prior)
//         {
//             if ((*Prior)->Record.Handle != Entry.Handle && (Entry.bHasArguments || (*Prior)->Record.bHasArguments))
//                 UE_LOG(LogSimpleCore, Verbose, TEXT("Overlapping bound subscriptions for %s. Give independent deliveries different roles."), *Entry.Listener->GetName());
//             continue;
//         }
//         const FDelivery* Match = &Item;
//         if (!bAllChannels)
//             for (const auto& Candidate : Pending)
//                 if (Candidate.Record.Handle == Entry.Handle && Candidate.Depth > Match->Depth
//                     && IsSubscribed(Candidate.Bound, Candidate.Record.Handle))
//                     Match = &Candidate;
//         Delivered.Add(Match);
//         Match->Record.Dispatcher(Match->Actual, Payload);
//     }

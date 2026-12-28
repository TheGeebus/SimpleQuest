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

    TRACE_CPUPROFILER_EVENT_SCOPE(USignalSubsystem_PublishRawMessage);

    if (Channel.IsValid()) { OnMessagePublished.Broadcast(MakeArrayView(&Channel, 1), Payload, false); }

    TSet<FGameplayTag> VisitedTags;
    FGameplayTag CurrentTag = Channel;
    int32 LevelsFired = 0;

    // (listener, handler) keys already delivered on this publish. VisitedTags stops us revisiting a TAG; this stops us
    // calling one HANDLER twice, which is a different thing: a component watching Weather with Descendants and also
    // Weather.Storm is matched at two levels of this one walk, and a function subscribed twice to one tag is matched
    // twice at the same level.
    //
    // Inline storage and a linear scan, which beats a TSet's hashing at these counts.
    TArray<uint64, TInlineAllocator<8>> DeliveredKeys;

    // Each tag's subscribers are read when the walk gets there, so a handler may have added some by then. They are too late for
    // this event, and one that caught up on a fact as it subscribed has already been told what this event says.
    const uint64 NewestSubscription = SubscriptionsMade;

    while (CurrentTag.IsValid())
    {
        if (VisitedTags.Contains(CurrentTag)) break;
        VisitedTags.Add(CurrentTag);

        if (TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(CurrentTag))
        {
            // Subscribers always receive events on their exact channel. Past the exact channel (walking up the
            // ancestor chain), only subscribers who opted into Descendants want delivery - from their perspective,
            // the published channel is a descendant of their subscribed tag.
            const bool bAtExactChannel = (CurrentTag == Channel);

            TArray<FSignalSubscriberRecord> RecordsSnapshot = *Records;
            for (const FSignalSubscriberRecord& Record : RecordsSnapshot)
            {
                if (Record.Number > NewestSubscription || !Record.Listener.IsValid()) continue;
                if (!bAtExactChannel && !FSignalRoutingDefaults::IncludesDescendants(Record.Routing)) continue;

                const uint64 Key = Record.HandlerKey;
                if (Key != 0 && DeliveredKeys.Contains(Key)) continue;

                // Recorded only when the handler was called. A subscription whose type filter turned the event away must
                // not stop the same handler from hearing it through another subscription further up.
                if (Record.Dispatcher(Channel, Payload) && Key != 0) { DeliveredKeys.Add(Key); }
            }
            ++LevelsFired;
        }
        CurrentTag = CurrentTag.RequestDirectParent();
    }

    UE_LOG(LogSimpleCore, VeryVerbose, TEXT("Signal::Publish: channel='%s' payload='%s' levelsFired=%d"),
        *Channel.ToString(),
        Payload.GetScriptStruct() ? *Payload.GetScriptStruct()->GetName() : TEXT("<empty>"),
        LevelsFired);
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
        if (!WeakListener.IsValid()) return false;
        if (!Delegate.IsBound()) return false;
        Delegate.Execute(ActualChannel, Struct);
        return true;
    };

    return AddSubscription(Channel, MoveTemp(Record));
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
    Record.Dispatcher = [WeakListener = TWeakObjectPtr<UObject>(Listener), PayloadType, Delegate]
        (const FGameplayTag ActualChannel, const FInstancedStruct& Struct)
    {
        if (!WeakListener.IsValid()) return false;
        if (!PayloadType) return false;
        const UScriptStruct* ActualType = Struct.GetScriptStruct();
        if (!ActualType || !ActualType->IsChildOf(PayloadType)) return false;
        if (!Delegate.IsBound()) return false;
        Delegate.Execute(ActualChannel, Struct);
        return true;
    };

    return AddSubscription(Channel, MoveTemp(Record));
}

FDelegateHandle USignalSubsystem::AddSubscription(const FGameplayTag Channel, FSignalSubscriberRecord&& Record)
{
    Record.Number = ++SubscriptionsMade;
    const FDelegateHandle Handle = Record.Handle;
    ChannelSubscribers.FindOrAdd(Channel).Add(MoveTemp(Record));
    return Handle;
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

bool USignalSubsystem::IsSubscribed(const FGameplayTag Channel, const FDelegateHandle Handle) const
{
    const TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(Channel);
    return Records && Records->ContainsByPredicate([Handle](const FSignalSubscriberRecord& R) { return R.Handle == Handle && R.Listener.IsValid(); });
}

void USignalSubsystem::MarkCaughtUp(const FGameplayTag Channel, const FDelegateHandle Handle)
{
    TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(Channel);
    if (!Records) return;
    if (FSignalSubscriberRecord* Record = Records->FindByPredicate([Handle](const FSignalSubscriberRecord& R) { return R.Handle == Handle; }))
    {
        Record->bCaughtUp = true;
    }
}

bool USignalSubsystem::IsCaughtUpOn(const UObject* Listener, const uint64 HandlerKey, const FGameplayTag Tag) const
{
    // The same walk a publish on Tag takes, asking the same routing question at each level.
    for (FGameplayTag Current = Tag; Current.IsValid(); Current = Current.RequestDirectParent())
    {
        const TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(Current);
        if (!Records) continue;
        for (const FSignalSubscriberRecord& Record : *Records)
        {
            if (!Record.bCaughtUp || Record.HandlerKey != HandlerKey) continue;
            // The key is built from an address, and a new object can be given a dead one's. The weak pointer tells them apart.
            if (Record.Listener.Get() != Listener) continue;
            if (Current == Tag || FSignalRoutingDefaults::IncludesDescendants(Record.Routing)) return true;
        }
    }
    return false;
}

void USignalSubsystem::ClearCaughtUpOn(const FGameplayTag Tag)
{
    for (FGameplayTag Current = Tag; Current.IsValid(); Current = Current.RequestDirectParent())
    {
        TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(Current);
        if (!Records) continue;
        for (FSignalSubscriberRecord& Record : *Records)
        {
            if (Current == Tag || FSignalRoutingDefaults::IncludesDescendants(Record.Routing)) { Record.bCaughtUp = false; }
        }
    }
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

    OnMessagePublished.Broadcast(CleanChannels, Payload, bAllChannels);

    DispatchOnChannels(CleanChannels, Payload, bAllChannels);
}

void USignalSubsystem::DispatchOnChannels(const TArray<FGameplayTag>& Channels, const FInstancedStruct& Payload, bool bAllChannels)
{
    int32 LevelsFired = 0;
    int32 DedupedSkipped = 0;
    const uint64 NewestSubscription = SubscriptionsMade;   // as in PublishRawMessage: later ones are too late for this event

    if (bAllChannels)
    {
        // Sibling-publish - each channel walks its own hierarchy independently. Subscribers at common ancestors across
        // channels fire once per channel hit. Visited-set still prevents re-walking the same ancestor TAG within a
        // single channel's walk, but does NOT deduplicate the same SUBSCRIBER across channels.
        for (const FGameplayTag& Channel : Channels)
        {
            TSet<FGameplayTag> VisitedTags;
            FGameplayTag CurrentTag = Channel;
            while (CurrentTag.IsValid())
            {
                if (VisitedTags.Contains(CurrentTag)) break;
                VisitedTags.Add(CurrentTag);

                if (TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(CurrentTag))
                {
                    // bAtExactChannel = "is CurrentTag one of the explicitly published channels?" Subscribers receive
                    // exact-channel deliveries regardless of routing; ancestor-walk deliveries require the Descendants flag.
                    const bool bAtExactChannel = Channels.Contains(CurrentTag);

                    TArray<FSignalSubscriberRecord> RecordsSnapshot = *Records;
                    for (const FSignalSubscriberRecord& Record : RecordsSnapshot)
                    {
                        if (Record.Number > NewestSubscription || !Record.Listener.IsValid()) continue;
                        if (!bAtExactChannel && !FSignalRoutingDefaults::IncludesDescendants(Record.Routing)) continue;
                        Record.Dispatcher(Channel, Payload);
                    }
                    ++LevelsFired;
                }
                CurrentTag = CurrentTag.RequestDirectParent();
            }
        }
    }
    else
    {
        // Default deduplication on. Walk every channel's hierarchy; deduplicate by (listener, handler) rather than by
        // handle, so an object holding several overlapping subscriptions is still called once - see
        // FSignalSubscriberRecord::HandlerKey. Each subscriber fires once with the best-match channel from the
        // publishing set as the callback's first arg.
        TSet<uint64> Delivered;
        TSet<FDelegateHandle> DeliveredUnkeyed;                // subscriptions predating HandlerKey, or built without one

        for (const FGameplayTag& Channel : Channels)
        {
            TSet<FGameplayTag> VisitedTags;
            FGameplayTag CurrentTag = Channel;
            while (CurrentTag.IsValid())
            {
                if (VisitedTags.Contains(CurrentTag)) break;
                VisitedTags.Add(CurrentTag);

                if (TArray<FSignalSubscriberRecord>* Records = ChannelSubscribers.Find(CurrentTag))
                {
                    // Same routing filter as single-channel + bAllChannels paths: subscribers receive exact-channel
                    // deliveries unconditionally; ancestor-walk deliveries require the Descendants flag. "Exact channel"
                    // here means CurrentTag is one of the explicitly published channels, not just any walk position.
                    const bool bAtExactChannel = Channels.Contains(CurrentTag);

                    TArray<FSignalSubscriberRecord> RecordsSnapshot = *Records;
                    bool bAnyFiredAtThisLevel = false;
                    for (const FSignalSubscriberRecord& Record : RecordsSnapshot)
                    {
                        const bool bSeen = Record.HandlerKey != 0
                            ? Delivered.Contains(Record.HandlerKey)
                            : DeliveredUnkeyed.Contains(Record.Handle);
                        if (bSeen) { ++DedupedSkipped; continue; }
                        if (Record.Number > NewestSubscription || !Record.Listener.IsValid()) continue;
                        if (!bAtExactChannel && !FSignalRoutingDefaults::IncludesDescendants(Record.Routing)) continue;

                        const FGameplayTag MatchedChannel = FSignalChannelUtils::PickBestMatchChannel(Channels, CurrentTag);
                        if (!Record.Dispatcher(MatchedChannel, Payload)) continue;  // wrong payload type: not a delivery
                        if (Record.HandlerKey != 0) { Delivered.Add(Record.HandlerKey); }
                        else                        { DeliveredUnkeyed.Add(Record.Handle); }
                        bAnyFiredAtThisLevel = true;
                    }
                    if (bAnyFiredAtThisLevel) ++LevelsFired;
                }
                CurrentTag = CurrentTag.RequestDirectParent();
            }
        }
    }

    UE_LOG(LogSimpleCore, VeryVerbose,
        TEXT("Signal::PublishOnChannels: channels=%d payload='%s' bAllChannels=%s levelsFired=%d dedupedSkipped=%d"),
        Channels.Num(),
        Payload.GetScriptStruct() ? *Payload.GetScriptStruct()->GetName() : TEXT("<empty>"),
        bAllChannels ? TEXT("true") : TEXT("false"),
        LevelsFired,
        DedupedSkipped);
}


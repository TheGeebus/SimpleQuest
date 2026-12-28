// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#include "Subsystems/WorldStateSubsystem.h"
#include "Engine/GameInstance.h"
#include "Subsystems/SignalSubsystem.h"
#include "Utilities/SimpleCoreLog.h"


USignalSubsystem* UWorldStateSubsystem::GetSignalSubsystem() const
{
	const UGameInstance* GameInstance = GetGameInstance();
	return GameInstance ? GameInstance->GetSubsystem<USignalSubsystem>() : nullptr;
}

void UWorldStateSubsystem::AddFact(const FGameplayTag Tag, const EFactBroadcastMode BroadcastMode)
{
	if (!Tag.IsValid()) return;

	const int32 NewCount = ++WorldFacts.FindOrAdd(Tag);

	const bool bShouldBroadcast = BroadcastMode == EFactBroadcastMode::Always || (BroadcastMode == EFactBroadcastMode::BoundaryOnly && NewCount == 1);
	if (!bShouldBroadcast && NewCount == 1)
	{
		// True now, and nobody was told. A handler that subscribes again has to hear of it.
		if (USignalSubsystem* Signals = GetSignalSubsystem()) { Signals->ClearCaughtUpOn(Tag); }
	}

	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::AddFact: '%s' count=%d broadcast=%s"),
		*Tag.ToString(),
		NewCount,
		bShouldBroadcast ? TEXT("yes") : TEXT("no"));

	NoteChange(Tag, NewCount, true, bShouldBroadcast);
}

void UWorldStateSubsystem::RemoveFact(const FGameplayTag Tag, const EFactBroadcastMode BroadcastMode)
{
	int32* Count = WorldFacts.Find(Tag);
	if (!Count || *Count <= 0) return;

	const int32 Remaining = --(*Count);
	const bool bReachedZero = Remaining == 0;
	if (bReachedZero) WorldFacts.Remove(Tag);

	const bool bShouldBroadcast = BroadcastMode == EFactBroadcastMode::Always || (BroadcastMode == EFactBroadcastMode::BoundaryOnly && bReachedZero);

	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::RemoveFact: '%s' remaining=%d broadcast=%s"),
		*Tag.ToString(),
		Remaining,
		bShouldBroadcast ? TEXT("yes") : TEXT("no"));

	NoteChange(Tag, Remaining, false, bShouldBroadcast);
}

void UWorldStateSubsystem::ClearFact(const FGameplayTag Tag, const bool bSuppressBroadcast)
{
	if (!WorldFacts.Contains(Tag)) return;
	WorldFacts.Remove(Tag);

	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::ClearFact: '%s' broadcast=%s"),
		*Tag.ToString(),
		bSuppressBroadcast ? TEXT("no") : TEXT("yes"));

	NoteChange(Tag, 0, false, !bSuppressBroadcast);
}

void UWorldStateSubsystem::ClearAllFacts(const bool bSuppressBroadcast)
{
	// In tag order, as catch-up is, so the same game tells its subscribers the same way every run.
	TArray<FGameplayTag> Tags;
	WorldFacts.GenerateKeyArray(Tags);
	Tags.Sort([](const FGameplayTag& A, const FGameplayTag& B) { return A.GetTagName().LexicalLess(B.GetTagName()); });

	UE_LOG(LogSimpleCore, Log, TEXT("WorldState::ClearAllFacts: removing %d fact(s) broadcast=%s"),
		Tags.Num(),
		bSuppressBroadcast ? TEXT("no") : TEXT("yes"));

	// One change. Every event goes out after the last fact is gone, so no subscriber is told about one while the rest are still true.
	const FScopedFactChanges Together(this);
	for (const FGameplayTag& Tag : Tags) { ClearFact(Tag, bSuppressBroadcast); }
}

FScopedFactChanges::FScopedFactChanges(UWorldStateSubsystem* InWorldState) : WorldState(InWorldState)
{
	if (WorldState) { ++WorldState->OpenChangeScopes; }
}

FScopedFactChanges::~FScopedFactChanges()
{
	if (!WorldState || --WorldState->OpenChangeScopes > 0) return;
	WorldState->PublishChanges();
}

void UWorldStateSubsystem::NoteChange(const FGameplayTag Tag, const int32 NewCount, const bool bAdded, const bool bPublish)
{
	if (bPublish) { UnpublishedChanges.Add({ Tag, bAdded }); }
	bAnyFactChanged = true;

	// Before anything is published, so whoever is bound hears of the write ahead of the event it causes.
	OnFactWritten.Broadcast(Tag, NewCount, bPublish);
	if (OpenChangeScopes == 0) { PublishChanges(); }
}

void UWorldStateSubsystem::PublishChanges()
{
	// Each one leaves the list before it is published. A subscriber that changes a fact comes back through here, which publishes
	// what is left and then its own change, so events go out in the order the changes were made and its call is done when it returns.
	while (!UnpublishedChanges.IsEmpty())
	{
		const FUnpublishedChange Change = UnpublishedChanges[0];
		UnpublishedChanges.RemoveAt(0);

		USignalSubsystem* Signals = GetSignalSubsystem();
		if (!Signals) continue;
		if (Change.bAdded) { Signals->PublishMessage(Change.Tag, FWorldStateFactAddedEvent(Change.Tag)); }
		else { Signals->PublishMessage(Change.Tag, FWorldStateFactRemovedEvent(Change.Tag)); }
	}

	// Fires for every change, including those no per-tag event was published for.
	if (bAnyFactChanged)
	{
		bAnyFactChanged = false;
		OnAnyFactChanged.Broadcast();
	}
}

bool UWorldStateSubsystem::HasFact(const FGameplayTag Tag) const
{
	const int32* Count = WorldFacts.Find(Tag);
	return Count && *Count > 0;
}

int32 UWorldStateSubsystem::GetFactValue(const FGameplayTag Tag) const
{
	const int32* Count = WorldFacts.Find(Tag);
	return Count ? *Count : 0;
}

void UWorldStateSubsystem::GetFactsMatching(const FGameplayTag Channel, const ESignalRoutingMode Routing, TArray<FGameplayTag>& OutFacts) const
{
	OutFacts.Reset();
	if (!Channel.IsValid()) return;

	// Match the bus's own delivery rule so catch-up covers exactly what a live publish would have reached: an exact
	// subscriber hears only its own tag, a descendants subscriber also hears everything beneath it. MatchesTag is
	// true when the fact IS the channel or sits under it.
	const bool bIncludeDescendants = FSignalRoutingDefaults::IncludesDescendants(Routing);
	for (const TPair<FGameplayTag, int32>& Fact : WorldFacts)
	{
		if (Fact.Value <= 0) continue;
		if (bIncludeDescendants ? Fact.Key.MatchesTag(Channel) : Fact.Key == Channel)
		{
			OutFacts.Add(Fact.Key);
		}
	}

	// TMap iteration order is not stable, so an unsorted replay would vary between runs of the same scenario and
	// hide ordering bugs until somebody else found them. Sorting costs nothing at this size and makes catch-up
	// reproducible.
	OutFacts.Sort([](const FGameplayTag& A, const FGameplayTag& B) { return A.GetTagName().LexicalLess(B.GetTagName()); });

	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::GetFactsMatching: channel='%s' routing=%s matched %d fact(s)"),
		*Channel.ToString(),
		bIncludeDescendants ? TEXT("descendants") : TEXT("exact"),
		OutFacts.Num());
}

FDelegateHandle UWorldStateSubsystem::SubscribeToFactAddedDynamic(const FGameplayTag Channel, FOnWorldStateFactAdded Delegate, const ESignalRoutingMode Routing)
{
	USignalSubsystem* Signals = GetSignalSubsystem();
	UObject* Listener = Delegate.GetUObject();
	if (!Signals || !Listener || !Channel.IsValid() || !Delegate.IsBound()) return FDelegateHandle();

	// Subscribed while a hold is in place, the event hears nothing until the last hold is released, and is caught up then. The
	// store is still being filled: a catch-up now would be on part of it, and what changes meanwhile hasn't just happened.
	const TSharedRef<bool> Waiting = MakeShared<bool>(!IsStateReady());
	const FName FunctionName = Delegate.GetFunctionName();
	const uint64 HandlerKey = USignalSubsystem::MakeDynamicHandlerKey(Listener, FunctionName);

	const auto Subscribe = [&](USignalSubsystem& Bus)
	{
		return SubscribeFactDelegate(Bus, Channel, Routing, Listener, FunctionName, [Delegate, Waiting](const FInstancedStruct& Payload)
		{
			const FWorldStateFactAddedEvent* Event = Payload.GetPtr<FWorldStateFactAddedEvent>();
			if (*Waiting || !Event || !Delegate.IsBound()) return false;
			Delegate.Execute(Event->StateTag, Event->bCatchUp);
			return true;
		});
	};
	const auto Tell = [Delegate](const FGameplayTag FactTag) { Delegate.ExecuteIfBound(FactTag, true); };

	if (!*Waiting) return SubscribeWithCatchUp(Channel, Routing, Listener, HandlerKey, Subscribe, Tell, nullptr);

	// The subscription is made now, so it is in place when this returns and anything that unsubscribes the listener ends it.
	// Only the catch-up waits.
	const FDelegateHandle Handle = Subscribe(*Signals);
	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::SubscribeToFactAdded: channel='%s' listener='%s' subscribed during a readiness hold - "
		"quiet until the last hold is released, then caught up"), *Channel.ToString(), *Listener->GetName());

	CallWhenStateReady(Listener, [this, Channel, Routing, WeakListener = TWeakObjectPtr<UObject>(Listener), HandlerKey, Handle, Waiting, Tell]()
	{
		const USignalSubsystem* Bus = GetSignalSubsystem();
		if (!Bus || !WeakListener.IsValid() || !Bus->IsSubscribed(Channel, Handle)) return;   // unsubscribed while it waited
		SubscribeWithCatchUp(Channel, Routing, WeakListener.Get(), HandlerKey,
			[&](USignalSubsystem&)
			{
				*Waiting = false;
				return Handle;
			},
			Tell, nullptr);
	});
	return Handle;
}

FDelegateHandle UWorldStateSubsystem::SubscribeToFactRemovedDynamic(const FGameplayTag Channel, FOnWorldStateFactRemoved Delegate, const ESignalRoutingMode Routing)
{
	USignalSubsystem* Signals = GetSignalSubsystem();
	UObject* Listener = Delegate.GetUObject();
	if (!Signals || !Listener || !Channel.IsValid() || !Delegate.IsBound()) return FDelegateHandle();

	// Quiet while a hold is in place, as the Added form is: a removal made while the store is being filled isn't one the game made.
	const TSharedRef<bool> Waiting = MakeShared<bool>(!IsStateReady());
	if (*Waiting)
	{
		UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::SubscribeToFactRemoved: channel='%s' listener='%s' subscribed during a readiness hold - "
			"quiet until the last hold is released"), *Channel.ToString(), *Listener->GetName());
		CallWhenStateReady(Listener, [Waiting]() { *Waiting = false; });
	}

	// No store lookup here, unlike the Added form: with nothing to replay there is no snapshot to take.
	return SubscribeFactDelegate(*Signals, Channel, Routing, Listener, Delegate.GetFunctionName(), [Delegate, Waiting](const FInstancedStruct& Payload)
	{
		const FWorldStateFactRemovedEvent* Event = Payload.GetPtr<FWorldStateFactRemovedEvent>();
		if (*Waiting || !Event || !Delegate.IsBound()) return false;
		Delegate.Execute(Event->StateTag);
		return true;
	});
}

FDelegateHandle UWorldStateSubsystem::SubscribeFactDelegate(USignalSubsystem& Signals, const FGameplayTag Channel, const ESignalRoutingMode Routing,
	UObject* Listener, const FName FunctionName, TFunction<bool(const FInstancedStruct&)> Call)
{
	check(IsInGameThread());

	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::SubscribeFactDelegate: channel='%s' listener='%s' function='%s'"),
		*Channel.ToString(),
		*Listener->GetName(),
		*FunctionName.ToString());

	FSignalSubscriberRecord Record;
	Record.Listener = Listener;
	Record.Handle = FDelegateHandle(FDelegateHandle::GenerateNewHandle);
	Record.Routing = Routing;
	Record.HandlerKey = USignalSubsystem::MakeDynamicHandlerKey(Listener, FunctionName);
	Record.Dispatcher = [WeakListener = TWeakObjectPtr<UObject>(Listener), Call = MoveTemp(Call)](const FGameplayTag, const FInstancedStruct& Payload)
	{
		return WeakListener.IsValid() && Call(Payload);
	};
	return Signals.AddSubscription(Channel, MoveTemp(Record));
}

FDelegateHandle UWorldStateSubsystem::SubscribeWithCatchUp(const FGameplayTag Channel, const ESignalRoutingMode Routing, const UObject* Listener,
	const uint64 HandlerKey, const TFunctionRef<FDelegateHandle(USignalSubsystem&)> Subscribe, const TFunctionRef<void(FGameplayTag)> Tell,
	FDelegateHandle* OutHandle)
{
	USignalSubsystem* Signals = GetSignalSubsystem();
	if (!Signals || !Listener || !Channel.IsValid()) return FDelegateHandle();

	// The list is taken before subscribing, so a fact is either on it or arrives live, never both. It leaves out what this
	// handler has already heard through another subscription.
	TArray<FGameplayTag> ToTell;
	GetFactsMatching(Channel, Routing, ToTell);
	ToTell.RemoveAll([this](const FGameplayTag& FactTag)
	{
		return UnpublishedChanges.ContainsByPredicate([&FactTag](const FUnpublishedChange& Change) { return Change.bAdded && Change.Tag == FactTag; });
	});
	const int32 AlreadyTold = ToTell.RemoveAll([Signals, Listener, HandlerKey](const FGameplayTag& FactTag)
	{
		return Signals->IsCaughtUpOn(Listener, HandlerKey, FactTag);
	});

	// Subscribed before the first delivery, because a handler is free to change the store while it is being caught up. A fact
	// it adds reaches it live, and a fact it removes is no longer true when its turn comes.
	const FDelegateHandle Handle = Subscribe(*Signals);
	Signals->MarkCaughtUp(Channel, Handle);
	if (OutHandle) { *OutHandle = Handle; }

	for (const FGameplayTag& FactTag : ToTell)
	{
		// The last delivery may have unsubscribed the handler, or destroyed its object. That ends the catch-up as well.
		if (!Signals->IsSubscribed(Channel, Handle)) break;
		if (HasFact(FactTag)) { Tell(FactTag); }
	}

	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::SubscribeToFactAdded: channel='%s' caught up on %d fact(s), skipped %d already told"),
		*Channel.ToString(), ToTell.Num(), AlreadyTold);
	return Handle;
}

void UWorldStateSubsystem::RestoreFacts(const TMap<FGameplayTag, int32>& InFacts)
{
	// The store holds only what is true: a tag with a count of one or more. A map built by hand can carry other entries, and
	// they are left out. Kept, one would be listed with the facts and announced as removed by ClearFact without ever having been
	// true, and a negative count would swallow the adds that follow it.
	TMap<FGameplayTag, int32> Restored;
	Restored.Reserve(InFacts.Num());
	TArray<FString> LeftOut;
	for (const TPair<FGameplayTag, int32>& Fact : InFacts)
	{
		if (Fact.Key.IsValid() && Fact.Value > 0) { Restored.Add(Fact.Key, Fact.Value); }
		else if (Fact.Key.IsValid()) { LeftOut.Add(FString::Printf(TEXT("'%s' with a count of %d"), *Fact.Key.ToString(), Fact.Value)); }
		else { LeftOut.Add(TEXT("an entry with no tag")); }
	}
	if (LeftOut.Num() > 0)
	{
		UE_LOG(LogSimpleCore, Warning, TEXT("WorldState::RestoreFacts: left out %d of %d entries that can't be facts: %s. A fact has a tag "
			"and a count of one or more."), LeftOut.Num(), InFacts.Num(), *FString::Join(LeftOut, TEXT(", ")));
	}

	const TMap<FGameplayTag, int32> Before = WorldFacts;
	WorldFacts = MoveTemp(Restored);

	// Nothing is published here, so whoever is subscribed hasn't been told about the facts that just became true. Nor about one
	// added a moment ago, if its event was still waiting to go out: that event is dropped below.
	if (USignalSubsystem* Signals = GetSignalSubsystem())
	{
		for (const FUnpublishedChange& Change : UnpublishedChanges)
		{
			if (Change.bAdded) { Signals->ClearCaughtUpOn(Change.Tag); }
		}
		for (const TPair<FGameplayTag, int32>& Fact : WorldFacts)
		{
			if (Fact.Value > 0 && Before.FindRef(Fact.Key) <= 0) { Signals->ClearCaughtUpOn(Fact.Key); }
		}
	}
	UnpublishedChanges.Reset();

	UE_LOG(LogSimpleCore, Log, TEXT("WorldState::RestoreFacts: %d fact(s) restored, replacing %d"), WorldFacts.Num(), Before.Num());

	// One step for the store, and one report for each fact whose count it changed. In tag order, so the same restore is reported
	// the same way every time.
	if (OnFactWritten.IsBound())
	{
		TArray<FGameplayTag> Changed;
		for (const TPair<FGameplayTag, int32>& Fact : Before)
		{
			if (WorldFacts.FindRef(Fact.Key) != Fact.Value) { Changed.Add(Fact.Key); }
		}
		for (const TPair<FGameplayTag, int32>& Fact : WorldFacts)
		{
			if (!Before.Contains(Fact.Key)) { Changed.Add(Fact.Key); }
		}
		Changed.Sort([](const FGameplayTag& A, const FGameplayTag& B) { return A.GetTagName().LexicalLess(B.GetTagName()); });
		for (const FGameplayTag& Tag : Changed) { OnFactWritten.Broadcast(Tag, WorldFacts.FindRef(Tag), false); }
	}
	OnAnyFactChanged.Broadcast();
}

void UWorldStateSubsystem::AddReadinessHold(const FName Holder)
{
	if (Holder.IsNone()) return;
	bool bAlreadyHeld = false;
	ReadinessHolds.Add(Holder, &bAlreadyHeld);
	if (bAlreadyHeld) return;

	UE_LOG(LogSimpleCore, Log, TEXT("WorldState: readiness hold '%s' taken - registration that catches up waits for it (%d hold(s))"),
		*Holder.ToString(), ReadinessHolds.Num());
}

void UWorldStateSubsystem::ReleaseReadinessHold(const FName Holder)
{
	if (ReadinessHolds.Remove(Holder) == 0) return;
	if (!IsStateReady())
	{
		UE_LOG(LogSimpleCore, Log, TEXT("WorldState: readiness hold '%s' released - %d hold(s) remain"), *Holder.ToString(), ReadinessHolds.Num());
		return;
	}

	// One at a time from the front, re-reading the list each time: a callback may cancel another that is still waiting (an
	// actor destroyed by someone else's registration) or take a new hold, and either has to be honored mid-run. A callback
	// that asks again runs at once, since the store is ready.
	int32 Ran = 0;
	int32 Skipped = 0;
	while (WaitingForReady.Num() > 0 && IsStateReady())
	{
		FWaitingForReady Next = MoveTemp(WaitingForReady[0]);
		WaitingForReady.RemoveAt(0);
		if (!Next.Owner.IsValid())
		{
			++Skipped;
			continue;
		}
		Next.Callback();
		++Ran;
	}

	UE_LOG(LogSimpleCore, Log, TEXT("WorldState: readiness hold '%s' released - state ready; ran %d waiting callback(s), skipped %d whose owner was gone"),
		*Holder.ToString(), Ran, Skipped);
}

FDelegateHandle UWorldStateSubsystem::CallWhenStateReady(const UObject* Owner, TFunction<void()> Callback)
{
	if (!Owner || !Callback)
	{
		UE_LOG(LogSimpleCore, Warning, TEXT("WorldState::CallWhenStateReady: needs an owner and a callback - nothing will run"));
		return FDelegateHandle();
	}
	if (IsStateReady())
	{
		Callback();
		return FDelegateHandle();
	}

	FWaitingForReady& Waiting = WaitingForReady.AddDefaulted_GetRef();
	Waiting.Handle = FDelegateHandle(FDelegateHandle::GenerateNewHandle);
	Waiting.Owner = Owner;
	Waiting.Callback = MoveTemp(Callback);
	UE_LOG(LogSimpleCore, Verbose, TEXT("WorldState::CallWhenStateReady: '%s' waits for %d hold(s)"), *Owner->GetPathName(), ReadinessHolds.Num());
	return Waiting.Handle;
}

void UWorldStateSubsystem::CancelWhenStateReady(const FDelegateHandle Handle)
{
	if (!Handle.IsValid()) return;
	WaitingForReady.RemoveAll([&Handle](const FWaitingForReady& Waiting) { return Waiting.Handle == Handle; });
}


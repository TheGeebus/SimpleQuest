// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT


#include "Components/SimpleCoreObserverComponent.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "TimerManager.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Utilities/SimpleCoreLog.h"


USimpleCoreObserverComponent::USimpleCoreObserverComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
}

void USimpleCoreObserverComponent::BeginPlay()
{
	Super::BeginPlay();

	if (const UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
	{
		SignalSubsystem = GI->GetSubsystem<USignalSubsystem>();
	}
	ensureMsgf(SignalSubsystem, TEXT("%s: the signal bus is unavailable, so nothing on this component will fire."), *GetPathName());

	// Deferred to the next tick so the owning actor finishes its own BeginPlay - creating state, binding these
	// delegates - before anything reaches it. A component's BeginPlay runs AHEAD of its actor's, and registration
	// replays every already-true fact synchronously, so registering here would fire catch-up at a half-built owner.
	// An actor's BeginPlay is synchronous within the frame, so one tick is guaranteed to land after it.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().SetTimerForNextTick(this, &USimpleCoreObserverComponent::RegisterWhenStateReady);
	}
}

void USimpleCoreObserverComponent::PerformDeferredRegistration()
{
	RegisterFactObserver();
}

void USimpleCoreObserverComponent::RegisterWhenStateReady()
{
	UWorldStateSubsystem* WorldState = GetWorldState();
	if (!WorldState)
	{
		// Registration reports the missing subsystem itself.
		PerformDeferredRegistration();
		return;
	}
	if (!WorldState->IsStateReady())
	{
		UE_LOG(LogSimpleCore, Verbose, TEXT("Observer::Register: '%s' waits for the world state to be ready"), *GetPathName());
	}

	// Runs inside this call when nothing holds the store, which is every single-player game.
	StateReadyHandle = WorldState->CallWhenStateReady(this, [this]()
	{
		StateReadyHandle.Reset();
		PerformDeferredRegistration();
	});
}

void USimpleCoreObserverComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Cancel a still-pending deferred registration so it cannot fire onto a torn-down component - the next-tick timer, or a
	// wait for the world state to be ready.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearAllTimersForObject(this);
	}
	if (StateReadyHandle.IsValid())
	{
		if (UWorldStateSubsystem* WorldState = GetWorldState())
		{
			WorldState->CancelWhenStateReady(StateReadyHandle);
		}
		StateReadyHandle.Reset();
	}
	if (SignalSubsystem)
	{
		SignalSubsystem->UnsubscribeListener(this);
	}
	SubscriptionHandlesByFact.Empty();
	bRegistered = false;
	Super::EndPlay(EndPlayReason);
}

void USimpleCoreObserverComponent::RegisterFactObserver()
{
	if (!GetWorldState())
	{
		UE_LOG(LogSimpleCore, Warning, TEXT("FactObserver::Register: '%s' found no world state subsystem - its %d entries will never fire"),
			*GetPathName(), ObservedFacts.Num());
		return;
	}

	// bRegistered flips BEFORE the empty-set early-out, so a component authored with no entries still takes runtime
	// adds. Starting empty and filling the map from Blueprint is a supported shape, not an oversight.
	bRegistered = true;
	if (ObservedFacts.IsEmpty()) return;

	// Snapshot before iterating. Subscribing replays already-true facts straight into owner handlers, and one of
	// those is free to call AddObservedFact or RemoveObservedFact - which would rehash the map under the loop.
	TArray<FGameplayTag> FactTags;
	ObservedFacts.GenerateKeyArray(FactTags);

	// Everything is released before anything subscribes. A fact is told once per handler, and every entry shares one, so on a
	// second call an entry not yet released would count as having told what an overlapping one is about to.
	for (const FGameplayTag& FactTag : FactTags)
	{
		UnregisterSingleObservedFact(FactTag);
	}
	for (const FGameplayTag& FactTag : FactTags)
	{
		// The entries before this one may have called a handler that ended this component, removed this entry, or added it again,
		// which already registered it.
		if (!bRegistered) break;
		const FObservedFactSettings* Settings = ObservedFacts.Find(FactTag);
		if (!Settings || SubscriptionHandlesByFact.Contains(FactTag)) continue;
		RegisterSingleObservedFact(FactTag, FObservedFactSettings(*Settings));
	}
	UE_LOG(LogSimpleCore, Verbose, TEXT("FactObserver::Register: '%s' watching %d fact entries"), *GetPathName(), ObservedFacts.Num());
}

void USimpleCoreObserverComponent::RegisterSingleObservedFact(const FGameplayTag& FactTag, const FObservedFactSettings& Settings)
{
	UWorldStateSubsystem* WorldState = GetWorldState();
	if (!WorldState) return;
	if (!FactTag.IsValid())
	{
		UE_LOG(LogSimpleCore, Warning, TEXT("FactObserver::Subscribe: '%s' skipped an invalid fact tag"), *GetPathName());
		return;
	}
	// Drop anything already wired for this tag first. Re-registering without it would leave the old subscription live, with
	// its old settings and nothing holding its handle.
	UnregisterSingleObservedFact(FactTag);

	UE_LOG(LogSimpleCore, Verbose, TEXT("FactObserver::Subscribe: '%s' tag='%s' added=%s removed=%s routing=%d"),
		*GetPathName(), *FactTag.ToString(),
		Settings.bObserveAdded ? TEXT("yes") : TEXT("no"),
		Settings.bObserveRemoved ? TEXT("yes") : TEXT("no"),
		static_cast<int32>(Settings.Routing));

	// Added comes last, because it calls owner handlers before it returns, and one of them may remove this entry, change it, or
	// end this component. By then both handles are recorded, so each of those finds something to unsubscribe. A handler that
	// removes the fact it is being told about hears that too.
	if (Settings.bObserveRemoved)
	{
		const FDelegateHandle Handle = WorldState->SubscribeToFactRemoved(FactTag, this, &USimpleCoreObserverComponent::HandleFactRemoved, Settings.Routing);
		SubscriptionHandlesByFact.FindOrAdd(FactTag).Add(Handle);
	}
	if (Settings.bObserveAdded)
	{
		// Also tells this component, and nobody else, every matching fact that is already true and that another entry
		// hasn't told it.
		FDelegateHandle& Handle = SubscriptionHandlesByFact.FindOrAdd(FactTag).AddDefaulted_GetRef();
		WorldState->SubscribeToFactAdded(FactTag, this, &USimpleCoreObserverComponent::HandleFactAdded, Settings.Routing, &Handle);
	}
}

void USimpleCoreObserverComponent::UnregisterSingleObservedFact(const FGameplayTag& FactTag)
{
	UnsubscribeHandlesForTag(SubscriptionHandlesByFact, FactTag);
}

int32 USimpleCoreObserverComponent::UnsubscribeHandlesForTag(TMap<FGameplayTag, TArray<FDelegateHandle>>& Registry, const FGameplayTag& Tag)
{
	TArray<FDelegateHandle> Handles;
	if (!Registry.RemoveAndCopyValue(Tag, Handles)) return 0;

	if (SignalSubsystem)
	{
		for (const FDelegateHandle& Handle : Handles)
		{
			SignalSubsystem->UnsubscribeMessage(Tag, Handle);
		}
	}
	UE_LOG(LogSimpleCore, Verbose, TEXT("Observer::Unsubscribe: '%s' tag='%s' handles=%d"),
		*GetPathName(), *Tag.ToString(), Handles.Num());
	return Handles.Num();
}

void USimpleCoreObserverComponent::HandleFactAdded(const FGameplayTag Channel, const FWorldStateFactAddedEvent& Event)
{
	// Channel goes unused on purpose. A fact is published on one channel, so for every delivery here - live or
	// replayed - it already equals Event.StateTag. The two differ only when one event is published on several channels.
	if (OnFactAdded.IsBound())
	{
		OnFactAdded.Broadcast(Event.StateTag, Event.bCatchUp);
	}
}

void USimpleCoreObserverComponent::HandleFactRemoved(const FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event)
{
	if (OnFactRemoved.IsBound())
	{
		OnFactRemoved.Broadcast(Event.StateTag);
	}
}

void USimpleCoreObserverComponent::AddObservedFact(const FGameplayTag FactTag, const FObservedFactSettings Settings)
{
	if (!FactTag.IsValid())
	{
		UE_LOG(LogSimpleCore, Warning, TEXT("FactObserver::AddObservedFact: '%s' refused an invalid tag"), *GetPathName());
		return;
	}

	ObservedFacts.Add(FactTag, Settings);
	if (bRegistered)
	{
		RegisterSingleObservedFact(FactTag, Settings);
	}
	else
	{
		UE_LOG(LogSimpleCore, Verbose, TEXT("FactObserver::AddObservedFact: '%s' tag='%s' stored - registration has not run yet"),
			*GetPathName(), *FactTag.ToString());
	}
}

void USimpleCoreObserverComponent::RemoveObservedFact(const FGameplayTag FactTag)
{
	if (ObservedFacts.Remove(FactTag) == 0) return;

	if (bRegistered)
	{
		UnregisterSingleObservedFact(FactTag);
	}
}

int32 USimpleCoreObserverComponent::ApplyTagRenames(const TMap<FName, FName>& Renames)
{
	// ObservedFacts has FGameplayTag KEYS, which the editor's reflection sweep cannot address: TMap does not permit
	// in-place key mutation, so the rewrite is remove-then-readd.
	int32 Count = 0;
	for (const TPair<FName, FName>& Rename : Renames)
	{
		FGameplayTag FoundKey;
		for (const TPair<FGameplayTag, FObservedFactSettings>& Entry : ObservedFacts)
		{
			if (Entry.Key.GetTagName() == Rename.Key)
			{
				FoundKey = Entry.Key;
				break;
			}
		}
		if (!FoundKey.IsValid()) continue;

		const FGameplayTag NewTag = FGameplayTag::RequestGameplayTag(Rename.Value, false);
		if (!NewTag.IsValid()) continue;

		FObservedFactSettings Moved = MoveTemp(ObservedFacts[FoundKey]);
		ObservedFacts.Remove(FoundKey);
		ObservedFacts.Add(NewTag, MoveTemp(Moved));
		++Count;
		UE_LOG(LogSimpleCore, Verbose, TEXT("FactObserver::ApplyTagRenames: '%s' '%s' -> '%s'"),
			*GetPathName(), *FoundKey.ToString(), *NewTag.ToString());
	}
	return Count;
}

int32 USimpleCoreObserverComponent::RemoveTags(const TArray<FGameplayTag>& TagsToRemove)
{
	int32 Count = 0;
	for (const FGameplayTag& Tag : TagsToRemove)
	{
		const int32 Removed = ObservedFacts.Remove(Tag);
		if (Removed > 0)
		{
			if (Count == 0) Modify();                  // dirty the owner once, on the first actual removal
			Count += Removed;
			UE_LOG(LogSimpleCore, Verbose, TEXT("FactObserver::RemoveTags: '%s' dropped '%s'"), *GetPathName(), *Tag.ToString());
		}
	}
	return Count;
}

UWorldStateSubsystem* USimpleCoreObserverComponent::GetWorldState() const
{
	const UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
	return GI ? GI->GetSubsystem<UWorldStateSubsystem>() : nullptr;
}


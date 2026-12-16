// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT


#include "Components/SimpleCoreObserverComponent.h"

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
		World->GetTimerManager().SetTimerForNextTick(this, &USimpleCoreObserverComponent::PerformDeferredRegistration);
	}
}

void USimpleCoreObserverComponent::PerformDeferredRegistration()
{
	RegisterFactObserver();
}

void USimpleCoreObserverComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Cancel a still-pending deferred registration so it cannot fire onto a torn-down component.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearAllTimersForObject(this);
	}
	if (SignalSubsystem)
	{
		SignalSubsystem->UnsubscribeListener(this);
	}
	SubscriptionHandlesByFact.Empty();
	InstalledFacts.Reset();
	++FactPass.Generation;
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
	TArray<FGameplayTag> Keys;
	ObservedFacts.GetKeys(Keys);
	ReconcileObservers(FactPass, Keys, ObservedFacts, InstalledFacts, SubscriptionHandlesByFact,
		[this](auto Key) { UnregisterSingleObservedFact(Key); },
		[this](auto Key, auto Settings) { SubscribeObservedFact(Key,Settings,false); },
		[this](auto Key, auto Settings, auto Handle) { ReplayFact(Key,Settings,Handle); });
}

void USimpleCoreObserverComponent::RegisterSingleObservedFact(const FGameplayTag& FactTag, const FObservedFactSettings& Settings)
{
	SubscribeObservedFact(FactTag, Settings, true);
}

void USimpleCoreObserverComponent::SubscribeObservedFact(const FGameplayTag& FactTag, const FObservedFactSettings& Settings, bool Replay)
{
	UWorldStateSubsystem* WorldState = GetWorldState();
	if (!WorldState) return;
	// Explicit registration is also legal before BeginPlay (restored or newly spawned components).
	if (!SignalSubsystem) SignalSubsystem = WorldState->GetGameInstance()->GetSubsystem<USignalSubsystem>();
	if (!FactTag.IsValid())
	{
		UE_LOG(LogSimpleCore, Warning, TEXT("FactObserver::Subscribe: '%s' skipped an invalid fact tag"), *GetPathName());
		return;
	}

	// Drop anything already wired for this tag first. Re-registering without it would leave two live subscriptions
	// on one entry and deliver every change twice.
	UnregisterSingleObservedFact(FactTag);
	if (!SignalSubsystem || (!Settings.bObserveAdded && !Settings.bObserveRemoved)) return;
	const auto Routing = Settings.Routing;
	InstalledFacts.Add(FactTag, Settings);
	auto& Handles = SubscriptionHandlesByFact.Add(FactTag);
	if (Settings.bObserveRemoved)
		Handles.Add(WorldState->SubscribeToFactRemoved(FactTag, this, &USimpleCoreObserverComponent::HandleFactRemoved, Routing));
	if (!Settings.bObserveAdded) return;
	const auto Added = SignalSubsystem->SubscribeMessage<FWorldStateFactAddedEvent>(
		FactTag, this, &USimpleCoreObserverComponent::HandleFactAdded, Routing);
	Handles.Add(Added);
	// Both handles are owned before replay. A handler may remove or replace this registration.
	if (Replay) ReplayFact(FactTag,Settings,Added);
}

void USimpleCoreObserverComponent::ReplayFact(const FGameplayTag& FactTag, const FObservedFactSettings& Settings, FDelegateHandle Added)
{
	auto* WorldState = GetWorldState();
	if (!WorldState || !Settings.bObserveAdded) return;
	WorldState->ReplayFacts(FactTag, Settings.Routing, Added, [this, Generation = FactPass.Generation](FGameplayTag Tag)
	{
		if (Generation == FactPass.Generation && (!FactPass.Delivered || !FactPass.Delivered->Contains(Tag)))
			HandleFactAdded(Tag, FWorldStateFactAddedEvent(Tag, true));
	});
}

void USimpleCoreObserverComponent::UnregisterSingleObservedFact(const FGameplayTag& FactTag)
{
	InstalledFacts.Remove(FactTag);
	UnsubscribeHandlesForTag(SubscriptionHandlesByFact, FactTag);
}

bool USimpleCoreObserverComponent::HasLiveSubscriptions(FGameplayTag Key, const TArray<FDelegateHandle>* Handles) const
{
	if (!SignalSubsystem || !Handles) return false;
	for (const auto Handle : *Handles)
		if (!SignalSubsystem->IsSubscribed(Key, Handle)) return false;
	return true;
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
	// replayed - it already equals Event.StateTag. The quest side carries both because a multi-channel publish makes
	// them diverge; a fact publish cannot.
	if (!Event.bCatchUp) FactPass.MarkLive(Event.StateTag);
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

bool USimpleCoreObserverComponent::FindTagRenameConflict(const TMap<FName, FName>& Renames,
	FObservedTagRenameConflict& OutConflict) const
{
	return FindTagRenameConflictIn(ObservedFacts, Renames,
		GET_MEMBER_NAME_CHECKED(USimpleCoreObserverComponent, ObservedFacts), OutConflict);
}

int32 USimpleCoreObserverComponent::ApplyTagRenames(const TMap<FName, FName>& Renames)
{
	TMap<FName, FName> RegisteredRenames;
	for (const auto& [Old, New] : Renames)
	{
		if (Old != New && FGameplayTag::RequestGameplayTag(New, false).IsValid()) RegisteredRenames.Add(Old, New);
	}
	if (RegisteredRenames.IsEmpty()) return 0;
	FObservedTagRenameConflict Conflict;
	if (FindTagRenameConflict(RegisteredRenames, Conflict))
	{
		UE_LOG(LogSimpleCore, Warning, TEXT("Cannot rename %s on '%s': '%s' and '%s' would both use '%s'."),
			*Conflict.Property.ToString(), *GetPathName(), *Conflict.First.ToString(), *Conflict.Second.ToString(), *Conflict.Target.ToString());
		return 0;
	}
	bool bModified = false;
	return ApplyValidatedTagRenames(RegisteredRenames, bModified);
}

int32 USimpleCoreObserverComponent::ApplyValidatedTagRenames(const TMap<FName, FName>& Renames, bool& bModified)
{
	return RekeyObservedTags(ObservedFacts, Renames, bModified);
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


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT


#include "Components/QuestObserverComponent.h"

#include "GameplayTagsManager.h"
#include "SimpleQuestLog.h"
#include "Events/QuestActivatedEvent.h"
#include "Events/QuestActivationFailedEvent.h"
#include "Events/QuestBlockedEvent.h"
#include "Events/QuestDeactivatedEvent.h"
#include "Events/QuestDisabledEvent.h"
#include "Events/QuestEnabledEvent.h"
#include "Events/QuestEndedEvent.h"
#include "Events/QuestGiveBlockedEvent.h"
#include "Events/QuestProgressEvent.h"
#include "Events/QuestProgressRefusedEvent.h"
#include "Events/QuestStartedEvent.h"
#include "Events/QuestUnblockedEvent.h"
#include "Subsystems/SignalSubsystem.h"
#include "Subsystems/QuestStateSubsystem.h"
#include "Subsystems/QuestManagerSubsystem.h"
#include "Utilities/QuestCatchUpFanout.h"
#include "Utilities/QuestTagComposer.h"
#include "Subsystems/WorldStateSubsystem.h"


UQuestObserverComponent::UQuestObserverComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
}

void UQuestObserverComponent::PerformDeferredRegistration()
{
	Super::PerformDeferredRegistration();   // the base registers its fact entries; this class adds the quest half
	RegisterQuestObserver();
}

void UQuestObserverComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Cancel a still-pending deferred registration so it can't fire onto a torn-down component.
	if (UWorld* World = GetWorld())
	{
		World->GetTimerManager().ClearAllTimersForObject(this);
	}
	// Bulk-clear every channel subscription this component (and any derived subclass - Trigger, Giver) registered with the bus.
	if (SignalSubsystem)
	{
		SignalSubsystem->UnsubscribeListener(this);
	}
	// Strip every per-role source-registry entry pointing at this component. Weak pointers would auto-skip on query, but
	// explicit removal keeps the registry compact across repeated activate/end cycles (PIE bounce, level-streaming).
	// Single call covers all three role maps.
	if (const UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
	{
		if (UQuestStateSubsystem* StateSubsystem = GI->GetSubsystem<UQuestStateSubsystem>())
		{
			StateSubsystem->UnregisterAllRoleSources(this);
		}
	}
	++QuestPass.Generation;
	InstalledQuests.Reset();
	SubscriptionHandlesByTag.Reset();
	bRegistered = false;
	Super::EndPlay(EndPlayReason);
}

void UQuestObserverComponent::HandleQuestActivated(FGameplayTag Channel, const FQuestActivatedEvent& Event)
{
	QuestPass.MarkLive(Event.GetQuestTag());
	if (OnQuestActivated.IsBound())
	{
		OnQuestActivated.Broadcast(Event.GetQuestTag(), Channel, Event.Payload, Event.PrereqStatus);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Activated, Event.Payload);
}

void UQuestObserverComponent::HandleQuestActivationFailed(FGameplayTag Channel, const FQuestActivationFailedEvent& Event)
{
	if (OnQuestActivationFailed.IsBound())
	{
		OnQuestActivationFailed.Broadcast(Event.GetQuestTag(), Event.AttemptedTagName, Channel, Event.Reason, Event.Payload);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::ActivationFailed, Event.Payload);
}

void UQuestObserverComponent::HandleQuestEnabled(FGameplayTag Channel, const FQuestEnabledEvent& Event)
{
	QuestPass.MarkLive(Event.GetQuestTag());
	ActiveQuestTags.AddTag(Event.GetQuestTag());
	if (OnQuestEnabled.IsBound())
	{
		OnQuestEnabled.Broadcast(Event.GetQuestTag(), Channel, Event.Payload);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Enabled, Event.Payload);
}

void UQuestObserverComponent::HandleQuestDisabled(FGameplayTag Channel, const FQuestDisabledEvent& Event)
{
	if (OnQuestDisabled.IsBound())
	{
		OnQuestDisabled.Broadcast(Event.GetQuestTag(), Channel, Event.Payload);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Disabled, Event.Payload);
}

void UQuestObserverComponent::HandleQuestGiveBlocked(FGameplayTag Channel, const FQuestGiveBlockedEvent& Event)
{
	if (OnQuestGiveBlocked.IsBound())
	{
		OnQuestGiveBlocked.Broadcast(Event.GetQuestTag(), Channel, Event.Blockers, Event.GiverActor.Get());
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::GiveBlocked, Event.Payload, FGameplayTag(), Event.GiverActor.Get());
}

void UQuestObserverComponent::HandleQuestStarted(FGameplayTag Channel, const FQuestStartedEvent& Event)
{
	QuestPass.MarkLive(Event.GetQuestTag());
	ActiveQuestTags.AddTag(Event.GetQuestTag());
	if (OnQuestStarted.IsBound())
	{
		OnQuestStarted.Broadcast(Event.GetQuestTag(), Channel, Event.Payload, Event.GiverActor.Get());
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Started, Event.Payload, FGameplayTag(), Event.GiverActor.Get());
}

void UQuestObserverComponent::HandleQuestProgress(FGameplayTag Channel, const FQuestProgressEvent& Event)
{
	if (OnQuestProgress.IsBound())
	{
		OnQuestProgress.Broadcast(Event.GetQuestTag(), Channel, Event.Payload);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Progress, Event.Payload);
}

void UQuestObserverComponent::HandleQuestCompleted(FGameplayTag Channel, const FQuestEndedEvent& Event)
{
	QuestPass.MarkLive(Event.GetQuestTag());
	ActiveQuestTags.RemoveTag(Event.GetQuestTag());
	CompletedQuestTags.AddTag(Event.GetQuestTag());

	// Find the most-specific watched entry whose key is an ancestor of (or equals) Channel - that's the
	// authored binding this delivery corresponds to. Direct ObservedTags.Find(Channel) was the prior shape,
	// which silently bypassed the outcome filter for parent-prefix subscriptions: a observer authored at
	// SimpleQuest.Questline.MyLine receiving an event published on SimpleQuest.Questline.MyLine.Step1 has Channel
	// = the descendant, but ObservedTags is keyed by the authored ancestor - direct lookup returned null
	// and the filter never applied. Walk the entries instead, picking the longest matching ancestor (most
	// specific authored binding wins when multiple match - typical case is one authored binding per event).
	const FObservedQuestEventSettings* MatchingSettings = nullptr;
	int32 BestKeyDepth = -1;
	for (const TPair<FGameplayTag, FObservedQuestEventSettings>& Pair : ObservedTags)
	{
		if (!Channel.MatchesTag(Pair.Key)) continue;  // Pair.Key must be ancestor of (or equal) Channel

		int32 KeyDepth = 0;
		FGameplayTag Walker = Pair.Key;
		while (Walker.IsValid())
		{
			++KeyDepth;
			Walker = Walker.RequestDirectParent();
		}
		if (KeyDepth > BestKeyDepth)
		{
			MatchingSettings = &Pair.Value;
			BestKeyDepth = KeyDepth;
		}
	}

	// Apply outcome filter from the most-specific matching authored binding. If no entries match (defensive -
	// shouldn't happen since this callback only fires for subscriptions made from ObservedTags), fall through
	// to broadcast unfiltered.
	if (MatchingSettings && !MatchingSettings->OutcomeFilter.IsEmpty()
		&& !MatchingSettings->OutcomeFilter.HasTagExact(Event.OutcomeTag))
	{
		UE_LOG(LogSimpleQuestSubscription, Verbose, TEXT("QuestObserver: quest '%s' completed with outcome '%s' - filtered out, skipping broadcast"),
			*Event.GetQuestTag().ToString(),
			*Event.OutcomeTag.ToString());
		return;
	}

	if (OnQuestCompleted.IsBound())
	{
		OnQuestCompleted.Broadcast(Event.GetQuestTag(), Channel, Event.OutcomeTag, Event.Payload);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Completed, Event.Payload, Event.OutcomeTag);
}

void UQuestObserverComponent::HandleQuestDeactivated(FGameplayTag Channel, const FQuestDeactivatedEvent& Event)
{
	QuestPass.MarkLive(Event.GetQuestTag());
	ActiveQuestTags.RemoveTag(Event.GetQuestTag());
	if (OnQuestDeactivated.IsBound())
	{
		OnQuestDeactivated.Broadcast(Event.GetQuestTag(), Channel, Event.Payload);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Deactivated, Event.Payload);
}

void UQuestObserverComponent::HandleQuestBlocked(FGameplayTag Channel, const FQuestBlockedEvent& Event)
{
	QuestPass.MarkLive(Event.GetQuestTag());
	if (OnQuestBlocked.IsBound())
	{
		OnQuestBlocked.Broadcast(Event.GetQuestTag(), Channel, Event.Payload);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Blocked, Event.Payload);
}

void UQuestObserverComponent::HandleQuestUnblocked(FGameplayTag Channel, const FQuestUnblockedEvent& Event)
{
	if (OnQuestUnblocked.IsBound())
	{
		OnQuestUnblocked.Broadcast(Event.GetQuestTag(), Channel, Event.Payload);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::Unblocked, Event.Payload);
}

void UQuestObserverComponent::HandleQuestProgressRefused(FGameplayTag Channel, const FQuestProgressRefusedEvent& Event)
{
	if (OnQuestProgressRefused.IsBound())
	{
		OnQuestProgressRefused.Broadcast(Event.GetQuestTag(), Channel, Event.Blockers, Event.TriggerContext);
	}
	BroadcastAnyQuestEvent(Event.GetQuestTag(), Channel, EQuestLifecycleEventType::ProgressRefused, Event.Payload, FGameplayTag(), Event.TriggerContext.TriggeredActor.Get());
}

void UQuestObserverComponent::BroadcastAnyQuestEvent(FGameplayTag QuestTag, FGameplayTag MatchedChannel, EQuestLifecycleEventType EventType, const FQuestEventPayload& Payload, FGameplayTag OutcomeTag, AActor* GiverActor)
{
	UE_LOG(LogSimpleQuestSubscription, Verbose,
		TEXT("Observer::BroadcastAny : comp=%s(%p) tag='%s' type=%s channel='%s'"),
		*GetName(), this, *QuestTag.ToString(), *UEnum::GetValueAsString(EventType), *MatchedChannel.ToString());
	
	if (!OnAnyQuestEvent.IsBound()) return;
	FQuestLifecycleEventReport Report;
	Report.QuestTag = QuestTag;
	Report.MatchedChannel = MatchedChannel;
	Report.EventType = EventType;
	Report.Payload = Payload;
	Report.OutcomeTag = OutcomeTag;
	Report.GiverActor = GiverActor;
	OnAnyQuestEvent.Broadcast(Report);
}

bool UQuestObserverComponent::FindTagRenameConflict(const TMap<FName, FName>& Renames,
	FObservedTagRenameConflict& OutConflict) const
{
	return Super::FindTagRenameConflict(Renames, OutConflict) || FindTagRenameConflictIn(ObservedTags, Renames,
		GET_MEMBER_NAME_CHECKED(UQuestObserverComponent, ObservedTags), OutConflict);
}

int32 UQuestObserverComponent::ApplyValidatedTagRenames(const TMap<FName, FName>& Renames, bool& bModified)
{
	const int32 BaseCount = Super::ApplyValidatedTagRenames(Renames, bModified);
	return BaseCount + RekeyObservedTags(ObservedTags, Renames, bModified);
}

int32 UQuestObserverComponent::RemoveTags(const TArray<FGameplayTag>& TagsToRemove)
{
	int32 Count = Super::RemoveTags(TagsToRemove);   // the base clears its own fact entries first
	for (const FGameplayTag& Tag : TagsToRemove)
	{
		const int32 MapRemoved = ObservedTags.Remove(Tag);
		if (MapRemoved > 0)
		{
			if (Count == 0) Modify();
			Count += MapRemoved;
		}
	}
	if (Count > 0 && GetOwner())
	{
		GetOwner()->MarkPackageDirty();
	}
	return Count;
}

static TArray<FGameplayTag> OrderedQuestKeys(const TMap<FGameplayTag,FObservedQuestEventSettings>& Entries)
{
	TArray<FGameplayTag> Keys;
	Entries.GetKeys(Keys);
	Keys.Sort([](FGameplayTag A, FGameplayTag B)
	{
		return A.GetGameplayTagParents().Num() > B.GetGameplayTagParents().Num();
	});
	return Keys;
}

void UQuestObserverComponent::RebuildProjection(UWorldStateSubsystem* Facts, UQuestStateSubsystem* Registry)
{
	ActiveQuestTags.Reset();
	CompletedQuestTags.Reset();
	TSet<FGameplayTag> Seen;
	for (auto Key : OrderedQuestKeys(InstalledQuests))
		ReplayTag(Key, InstalledQuests.FindChecked(Key), Facts, Registry, &Seen, false);
}

void UQuestObserverComponent::RegisterQuestObserver()
{
	if (!SignalSubsystem)
	{
		UE_LOG(LogSimpleQuestSubscription, Error, TEXT("UQuestObserverComponent::RegisterQuestObserver : QuestSignalSubsystem is null, aborting."));
		return;
	}

	bRegistered = true;
	TRACE_CPUPROFILER_EVENT_SCOPE(UQuestObserverComponent_RegisterQuestObserver);
	const auto Ordered = OrderedQuestKeys(ObservedTags);
	ReconcileObservers(QuestPass, Ordered, ObservedTags, InstalledQuests, SubscriptionHandlesByTag,
		[this](auto Key) { UnregisterSingleObservedTag(Key); },
		[this](auto Key, auto Settings) { SubscribeObservedTag(Key,Settings,false); },
		[this](auto Key, auto Settings, auto)
		{
			auto* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
			if (GI) CatchUpSingleTag(Key, Settings, GI->GetSubsystem<UWorldStateSubsystem>(),
				GI->GetSubsystem<UQuestStateSubsystem>(), QuestPass.Delivered);
		});
}

void UQuestObserverComponent::AddObservedTag(FGameplayTag QuestTag, FObservedQuestEventSettings Settings)
{
	if (!QuestTag.IsValid()) return;

	ObservedTags.Add(QuestTag, Settings);  // TMap::Add overwrites - updates settings if the tag was already present

	if (bRegistered)
	{
		// If this tag is already live, drop its old subscriptions first so we neither double-subscribe nor strand
		// stale Settings, then (re-)subscribe + catch up with the current settings.
		if (SubscriptionHandlesByTag.Contains(QuestTag))
		{
			UnregisterSingleObservedTag(QuestTag);
		}
		RegisterSingleObservedTag(QuestTag, Settings);
	}
}

void UQuestObserverComponent::RemoveObservedTag(FGameplayTag QuestTag)
{
	ObservedTags.Remove(QuestTag);

	if (bRegistered)
	{
		UnregisterSingleObservedTag(QuestTag);
	}
}

void UQuestObserverComponent::RegisterSingleObservedTag(const FGameplayTag& QuestTag, const FObservedQuestEventSettings& Settings, TSet<FGameplayTag>* CaughtUpThisPass)
{
	SubscribeObservedTag(QuestTag, Settings, true, CaughtUpThisPass);
}

void UQuestObserverComponent::SubscribeObservedTag(const FGameplayTag& QuestTag, const FObservedQuestEventSettings& Settings, bool Replay, TSet<FGameplayTag>* CaughtUpThisPass)
{
	if (!SignalSubsystem || !QuestTag.IsValid()) return;

	if (!FQuestTagComposer::IsTagRegisteredInRuntime(QuestTag))
	{
		UE_LOG(LogSimpleQuestSubscription, Warning,
			TEXT("UQuestObserverComponent::RegisterSingleObservedTag : '%s' holds stale tag '%s' - skipping subscribe. ")
			TEXT("Use Stale Quest Tags (Window → Developer Tools → Debug) to clean up."),
			GetOwner() ? *GetOwner()->GetActorNameOrLabel() : TEXT("unknown"), *QuestTag.ToString());
		return;
	}

	UGameInstance* GameInstance = GetWorld() ? GetWorld()->GetGameInstance() : nullptr;
	UWorldStateSubsystem* WorldState = GameInstance ? GameInstance->GetSubsystem<UWorldStateSubsystem>() : nullptr;
	UQuestStateSubsystem* StateSubsystem = GameInstance ? GameInstance->GetSubsystem<UQuestStateSubsystem>() : nullptr;

	// Per-tag observer-source registration (additive - RegisterRoleSource only touches this tag's bucket).
	if (StateSubsystem)
	{
		StateSubsystem->RegisterObserverSource(this, FGameplayTagContainer(QuestTag));
	}

	// Live subscriptions - one per opted-in event type - capturing each handle for selective unsubscribe later.
	InstalledQuests.Add(QuestTag,Settings);
	TArray<FDelegateHandle>& Handles = SubscriptionHandlesByTag.FindOrAdd(QuestTag);
	if (Settings.bObserveActivated)        Handles.Add(SignalSubsystem->SubscribeMessage<FQuestActivatedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestActivated, Settings.Routing));
	if (Settings.bObserveActivationFailed) Handles.Add(SignalSubsystem->SubscribeMessage<FQuestActivationFailedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestActivationFailed, Settings.Routing));
	if (Settings.bObserveEnabled)          Handles.Add(SignalSubsystem->SubscribeMessage<FQuestEnabledEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestEnabled, Settings.Routing));
	if (Settings.bObserveDisabled)         Handles.Add(SignalSubsystem->SubscribeMessage<FQuestDisabledEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestDisabled, Settings.Routing));
	if (Settings.bObserveGiveBlocked)      Handles.Add(SignalSubsystem->SubscribeMessage<FQuestGiveBlockedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestGiveBlocked, Settings.Routing));
	if (Settings.bObserveStarted)          Handles.Add(SignalSubsystem->SubscribeMessage<FQuestStartedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestStarted, Settings.Routing));
	if (Settings.bObserveProgress)         Handles.Add(SignalSubsystem->SubscribeMessage<FQuestProgressEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestProgress, Settings.Routing));
	if (Settings.bObserveCompleted)        Handles.Add(SignalSubsystem->SubscribeMessage<FQuestEndedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestCompleted, Settings.Routing));
	if (Settings.bObserveDeactivated)      Handles.Add(SignalSubsystem->SubscribeMessage<FQuestDeactivatedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestDeactivated, Settings.Routing));
	if (Settings.bObserveBlocked)          Handles.Add(SignalSubsystem->SubscribeMessage<FQuestBlockedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestBlocked, Settings.Routing));
	if (Settings.bObserveUnblocked)        Handles.Add(SignalSubsystem->SubscribeMessage<FQuestUnblockedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestUnblocked, Settings.Routing));
	if (Settings.bObserveProgressRefused)  Handles.Add(SignalSubsystem->SubscribeMessage<FQuestProgressRefusedEvent>(QuestTag, this, &UQuestObserverComponent::HandleQuestProgressRefused, Settings.Routing));

	if (Replay) CatchUpSingleTag(QuestTag, Settings, WorldState, StateSubsystem, CaughtUpThisPass);
}

void UQuestObserverComponent::CatchUpSingleTag(const FGameplayTag& QuestTag, const FObservedQuestEventSettings& Settings, UWorldStateSubsystem* WorldState, UQuestStateSubsystem* QuestState, TSet<FGameplayTag>* CaughtUpThisPass)
{
	ReplayTag(QuestTag,Settings,WorldState,QuestState,CaughtUpThisPass,true);
}

void UQuestObserverComponent::ReplayTag(FGameplayTag QuestTag, const FObservedQuestEventSettings& Settings,
	UWorldStateSubsystem* WorldState, UQuestStateSubsystem* QuestState, TSet<FGameplayTag>* CaughtUpThisPass, bool Publish)
{
	if (!WorldState) return;

	// Catch-up: fire delegates immediately for state already present at subscription time. For an exact-tag
	// observer this fires per-pin if a matching state fact is set for QuestTag itself; for a parent-prefix
	// observer (subscribed tag is an unknown namespace OR a known wrapper container) it fans out to every
	// known descendant via FQuestCatchUpFanout and probes each one in turn, mirroring the signal bus's
	// hierarchical broadcast on the live side. Per-tag reconstruction (matched channel, rehydrated payload,
	// which lifecycle events the state supports) is delegated to FQuestCatchUpFanout::ReconstructTag, shared
	// with UQuestLifecycleObserver so both surfaces replay identically. Only emission + this surface's gating
	// (observe flags, outcome filter, ActiveQuestTags bookkeeping) live here.
	//
	// No per-tag deduplication against live events here (unlike UQuestLifecycleObserver): subscription and catch-up
	// happen together in this call, so there's no window where the component is subscribed but not yet caught up -
	// a live event can't slip in mid-pass and need deduplication. This call is itself deferred one tick past BeginPlay
	// (PerformDeferredRegistration) so the owning actor initializes first, but subscribe + catch-up stay atomic within it.
	const auto* Current = SubscriptionHandlesByTag.Find(QuestTag);
	if (!Current) return;
	const auto Ticket = *Current;
	const auto Generation = QuestPass.Generation;
	const auto Session = QuestState ? QuestState->GetSessionGeneration() : 0;
	const auto StillBound = [&]
	{
		const auto* Active = SubscriptionHandlesByTag.Find(QuestTag);
		return Generation == QuestPass.Generation && Active && *Active == Ticket && (!QuestState || QuestState->GetSessionGeneration() == Session);
	};
	const TArray<FGameplayTag> CatchUpTags = FQuestCatchUpFanout::EnumerateTagsForCatchUp(QuestTag, QuestState, Settings.Routing);

	for (const FGameplayTag& EachTag : CatchUpTags)
	{
		// RemoveObservedTag is BlueprintCallable, so a handler on any pin below can unregister this tag mid-fan-out.
		// SubscriptionHandlesByTag is written just before catch-up runs and cleared by UnregisterSingleObservedTag,
		// which makes its absence the honest "we were stopped" signal. Settings is a reference into the caller's
		// local EffectiveObserved copy, so returning here strands nothing.
		if (!StillBound()) return;

		// Another entry in this same registration pass already reported this tag - see RegisterQuestObserver. Marked
		// before the reconstruction rather than after, so a tag with nothing to replay is still only considered once.

		if (CaughtUpThisPass && CaughtUpThisPass->Contains(EachTag)) continue;

		const FQuestCatchUpFanout::FTagReconstruction R = FQuestCatchUpFanout::ReconstructTag(EachTag, QuestTag, WorldState, QuestState);

		const auto Outdated = [&] { return !R.IsCurrent() || (CaughtUpThisPass && CaughtUpThisPass->Contains(EachTag)); };
		for (const FQuestCatchUpFanout::FReconstructedEvent& Event : R.Events)
		{
			if (!StillBound()) return;
			if (Outdated()) break;

			switch (Event.EventType)
			{
			case EQuestLifecycleEventType::Activated:
				if (Settings.bObserveActivated)
				{
					ActiveQuestTags.AddTag(EachTag);
					if (!Publish) break;
					if (OnQuestActivated.IsBound()) OnQuestActivated.Broadcast(EachTag, R.MatchedChannel, R.Payload, R.PrereqStatus);
					if (!StillBound()) return;
			if (Outdated()) break;
					BroadcastAnyQuestEvent(EachTag, R.MatchedChannel, EQuestLifecycleEventType::Activated, R.Payload);
				}
				break;

			case EQuestLifecycleEventType::Enabled:
				if (Settings.bObserveEnabled)
				{
					ActiveQuestTags.AddTag(EachTag);
					if (!Publish) break;
					if (OnQuestEnabled.IsBound()) OnQuestEnabled.Broadcast(EachTag, R.MatchedChannel, R.Payload);
					if (!StillBound()) return;
			if (Outdated()) break;
					BroadcastAnyQuestEvent(EachTag, R.MatchedChannel, EQuestLifecycleEventType::Enabled, R.Payload);
				}
				break;

			case EQuestLifecycleEventType::Started:
				if (Settings.bObserveStarted)
				{
					ActiveQuestTags.AddTag(EachTag);
					if (!Publish) break;
					if (OnQuestStarted.IsBound()) OnQuestStarted.Broadcast(EachTag, R.MatchedChannel, R.Payload, Event.RecoveredGiver);
					if (!StillBound()) return;
			if (Outdated()) break;
					BroadcastAnyQuestEvent(EachTag, R.MatchedChannel, EQuestLifecycleEventType::Started, R.Payload, FGameplayTag(), Event.RecoveredGiver);
				}
				break;

			case EQuestLifecycleEventType::Completed:
				if (Settings.bObserveCompleted)
				{
					ActiveQuestTags.RemoveTag(EachTag);
					CompletedQuestTags.AddTag(EachTag);
					if (!Settings.OutcomeFilter.IsEmpty() && !Settings.OutcomeFilter.HasTagExact(Event.OutcomeTag))
					{
						UE_LOG(LogSimpleQuestSubscription, Verbose, TEXT("QuestObserver: catch-up for '%s' recovered outcome '%s' - filtered out, skipping broadcast"),
							*EachTag.ToString(), *Event.OutcomeTag.ToString());
					}
					else
					{
						UE_LOG(LogSimpleQuestSubscription, Verbose, TEXT("QuestObserver: catch-up for '%s' - recovered outcome '%s' from registry"),
							*EachTag.ToString(), *Event.OutcomeTag.ToString());
						if (!Publish) break;
						if (OnQuestCompleted.IsBound()) OnQuestCompleted.Broadcast(EachTag, R.MatchedChannel, Event.OutcomeTag, R.Payload);
						if (!StillBound()) return;
			if (Outdated()) break;
						BroadcastAnyQuestEvent(EachTag, R.MatchedChannel, EQuestLifecycleEventType::Completed, R.Payload, Event.OutcomeTag);
					}
				}
				break;

			case EQuestLifecycleEventType::Deactivated:
				if (Settings.bObserveDeactivated)
				{
					ActiveQuestTags.RemoveTag(EachTag);
					if (!Publish) break;
					if (OnQuestDeactivated.IsBound()) OnQuestDeactivated.Broadcast(EachTag, R.MatchedChannel, R.Payload);
					if (!StillBound()) return;
			if (Outdated()) break;
					BroadcastAnyQuestEvent(EachTag, R.MatchedChannel, EQuestLifecycleEventType::Deactivated, R.Payload);
				}
				break;

			case EQuestLifecycleEventType::Blocked:
				if (Settings.bObserveBlocked)
				{
					if (!Publish) break;
					if (OnQuestBlocked.IsBound()) OnQuestBlocked.Broadcast(EachTag, R.MatchedChannel, R.Payload);
					if (!StillBound()) return;
			if (Outdated()) break;
					BroadcastAnyQuestEvent(EachTag, R.MatchedChannel, EQuestLifecycleEventType::Blocked, R.Payload);
				}
				break;

			default:
				break;
			}
		}
		if (CaughtUpThisPass) CaughtUpThisPass->Add(EachTag);
	}
}

void UQuestObserverComponent::UnregisterSingleObservedTag(const FGameplayTag& QuestTag)
{
	if (SignalSubsystem)
	{
		if (const TArray<FDelegateHandle>* Handles = SubscriptionHandlesByTag.Find(QuestTag))
		{
			for (const FDelegateHandle& Handle : *Handles)
			{
				SignalSubsystem->UnsubscribeMessage(QuestTag, Handle);
			}
		}
	}
	InstalledQuests.Remove(QuestTag);
	SubscriptionHandlesByTag.Remove(QuestTag);

	if (UGameInstance* GameInstance = GetWorld() ? GetWorld()->GetGameInstance() : nullptr)
	{
		if (UQuestStateSubsystem* StateSubsystem = GameInstance->GetSubsystem<UQuestStateSubsystem>())
		{
			StateSubsystem->UnregisterObserverSource(this, QuestTag);
		}
	}

	ActiveQuestTags.RemoveTag(QuestTag);
	CompletedQuestTags.RemoveTag(QuestTag);
}

FGameplayTagContainer UQuestObserverComponent::GetRegisteredWatchedQuestKeys() const
{
	FGameplayTagContainer KeysContainer;
	for (const auto& Pair : ObservedTags) KeysContainer.AddTag(Pair.Key);
	return FQuestTagComposer::FilterToRegisteredTags(
		KeysContainer,
		FString::Printf(TEXT("UQuestObserverComponent::GetRegisteredWatchedQuestKeys ('%s')"),
			GetOwner() ? *GetOwner()->GetActorNameOrLabel() : TEXT("unknown")));
}


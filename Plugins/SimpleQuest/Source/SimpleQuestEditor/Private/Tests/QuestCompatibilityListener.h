// SPDX-License-Identifier: MIT
#pragma once

#include "Components/QuestObserverComponent.h"
#include "Events/QuestDeactivateRequestEvent.h"
#include "Tests/QuestOperationTestObjects.h"
#include "GameFramework/SaveGame.h"
#include "Quests/Types/SimpleQuestSaveSnapshot.h"
#include "QuestCompatibilityListener.generated.h"

UCLASS()
class UQuestCompatibilitySave : public USaveGame
{
	GENERATED_BODY()
public:
	UPROPERTY(SaveGame) FSimpleQuestSaveSnapshot Snapshot;
};

struct FQuestEntryRecordedEvent;

// Old clients explicitly specialize SubscribeLeavesForReevaluation on the
// concrete listener and reuse native handlers inherited from their base.
UCLASS(Transient)
class UQuestInheritedLeafListener : public UQuestEditingStartObserver
{
	GENERATED_BODY()
public:
	void ObserveEntry(FGameplayTag, const FQuestEntryRecordedEvent&) {}
	void BoundAdded(FGameplayTag Tag, const FWorldStateFactAddedEvent& Event, uint64 Value)
	{
		if (Value == 0) ObserveFact(Tag, Event);
	}
	void BoundRemoved(FGameplayTag Tag, const FWorldStateFactRemovedEvent& Event, uint64 Value)
	{
		if (Value == 0) ObserveFactRemoved(Tag, Event);
	}
	void BoundResolution(FGameplayTag, const FQuestResolutionRecordedEvent&, uint64) {}
	void BoundEntry(FGameplayTag, const FQuestEntryRecordedEvent&, uint64) {}
};

/** A Blueprint subscriber records both pins, including a subscription replaced inside the first callback. */
UCLASS(Transient)
class UQuestCompatibilityListener : public UObject
{
	GENERATED_BODY()
public:
	TFunction<void()> OnFirstActivation;
	TFunction<void(const FQuestDeactivateRequestEvent&)> Forward;
	void Receive(FGameplayTag, const FQuestDeactivateRequestEvent& Request) { Forward(Request); }
	TArray<FGameplayTag> Started, Aggregate;

	UFUNCTION()
	void OnActivation(FGameplayTag Tag, FGameplayTag Channel, FQuestEventPayload Payload, FQuestPrereqStatus Status)
	{
		auto Callback = MoveTemp(OnFirstActivation);
		if (Callback) Callback();
	}

	UFUNCTION()
	void OnStart(FGameplayTag Tag, FGameplayTag Channel, FQuestEventPayload Payload, AActor* Giver)
	{
		Started.Add(Tag);
	}

	UFUNCTION()
	void OnReport(FQuestLifecycleEventReport Report)
	{
		if (Report.EventType == EQuestLifecycleEventType::Started) Aggregate.Add(Report.QuestTag);
	}
};

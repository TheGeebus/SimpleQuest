// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "Components/QuestGiverComponent.h"
#include "Events/QuestStartedEvent.h"
#include "Quests/Types/QuestEventTypes.h"
#include "QuestObserverDedupeTestTypes.generated.h"

/**
 * Counts what an observer broadcasts. The component's delegates are dynamic multicasts, so a sink has to be a UObject
 * with a UFUNCTION - which is why this lives in a header rather than beside the tests, and why it is not wrapped in
 * WITH_DEV_AUTOMATION_TESTS: UnrealHeaderTool does not evaluate that symbol.
 */
UCLASS()
class UQuestObserverDedupeSink : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION()
	void OnAny(FQuestLifecycleEventReport Report)
	{
		++Total;
		Reports.Add(Report);
		if (OnTold) { OnTold(Report.QuestTag); }
	}

	/** For the fact half of an Observer, which catches up before the quest half registers. */
	UFUNCTION()
	void OnFact(FGameplayTag FactTag, bool bCatchUp)
	{
		if (OnFactTold) { OnFactTold(); }
	}

	UFUNCTION()
	void OnTriggerActivated(FGameplayTag QuestTag, FGameplayTag MatchedChannel, FQuestStartedEvent Event)
	{
		++TriggersActivated;
		if (OnTold) { OnTold(QuestTag); }
	}

	UFUNCTION()
	void OnAvailabilityChanged(FGiveAvailabilityChange Change) { ++AvailabilityChanges; }

	/** How many times one tag was reported with one event type - the number the duplicate bug inflated. */
	int32 CountFor(const FGameplayTag Tag, const EQuestLifecycleEventType Type) const
	{
		int32 Count = 0;
		for (const FQuestLifecycleEventReport& Report : Reports)
		{
			if (Report.QuestTag == Tag && Report.EventType == Type) { ++Count; }
		}
		return Count;
	}

	int32 Total = 0;
	TArray<FQuestLifecycleEventReport> Reports;
	int32 TriggersActivated = 0;
	int32 AvailabilityChanges = 0;

	/** Run inside the handlers above, for a handler that changes what is being watched. */
	TFunction<void(FGameplayTag)> OnTold;
	TFunction<void()> OnFactTold;
};


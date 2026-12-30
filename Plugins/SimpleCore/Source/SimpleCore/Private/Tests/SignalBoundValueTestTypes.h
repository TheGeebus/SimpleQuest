// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Tests/SignalDedupeTestListener.h"
#include "SignalBoundValueTestTypes.generated.h"

/** A kind of row, for binding an enum. */
enum class ESignalBoundValueTestRow : uint8
{
	First,
	Second,
};

/**
 * Fixture type for SignalBoundValueTests. It stands for the kind of object a bound value is for: one manager that keeps
 * many rows as data and listens for all of them. It has a handler for each kind of value that can be bound, and each
 * writes down the value it was handed.
 *
 * In a header, and not wrapped in WITH_DEV_AUTOMATION_TESTS, for the reasons SignalDedupeTestListener.h gives.
 */
UCLASS()
class USignalBoundValueTestManager : public UObject
{
	GENERATED_BODY()

public:
	void OnRowEvent(FGameplayTag Channel, const FSignalDedupeTestEvent& Event, int32 Row)
	{
		Rows.Add(Row);
		Channels.Add(Channel);
		LastEventValue = Event.Value;
		if (OnRow) { OnRow(Row); }
	}

	/** A second function taking the same kind of value, so one object can hold two handlers bound to one value. */
	void OnRowEventToo(FGameplayTag Channel, const FSignalDedupeTestEvent& Event, int32 Row) { RowsToo.Add(Row); }

	void OnObjectEvent(FGameplayTag Channel, const FSignalDedupeTestEvent& Event, UObject* Row) { Objects.Add(Row); }
	void OnEnumEvent(FGameplayTag Channel, const FSignalDedupeTestEvent& Event, ESignalBoundValueTestRow Row) { Enums.Add(Row); }

	/** By const reference, the other way a handler may take its bound value. */
	void OnGuidEvent(FGameplayTag Channel, const FSignalDedupeTestEvent& Event, const FGuid& Row) { Guids.Add(Row); }

	void OnNameEvent(FGameplayTag Channel, const FSignalDedupeTestEvent& Event, FName Row) { Names.Add(Row); }
	void OnTagEvent(FGameplayTag Channel, const FSignalDedupeTestEvent& Event, FGameplayTag Row) { Tags.Add(Row); }

	/** A handler with no bound value, so one object can hold both kinds. */
	void OnAnyEvent(FGameplayTag Channel, const FSignalDedupeTestEvent& Event) { ++CallsWithNoValue; }

	int32 TimesCalledFor(const int32 Row) const
	{
		return Rows.FilterByPredicate([Row](const int32 Told) { return Told == Row; }).Num();
	}

	/** The channel the handler was handed the last time it was called for Row. */
	FGameplayTag ChannelFor(const int32 Row) const
	{
		const int32 Index = Rows.FindLast(Row);
		return Index == INDEX_NONE ? FGameplayTag() : Channels[Index];
	}

	/** Every row OnRowEvent was called for, in order, and the channel it was handed each time. */
	TArray<int32> Rows;
	TArray<FGameplayTag> Channels;

	TArray<int32> RowsToo;
	TArray<UObject*> Objects;
	TArray<ESignalBoundValueTestRow> Enums;
	TArray<FGuid> Guids;
	TArray<FName> Names;
	TArray<FGameplayTag> Tags;
	int32 CallsWithNoValue = 0;
	int32 LastEventValue = 0;

	/** Runs inside OnRowEvent, for a handler that subscribes or unsubscribes something while an event is going out. */
	TFunction<void(int32)> OnRow;
};

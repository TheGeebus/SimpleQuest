// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Events/SignalEventBase.h"
#include "StructUtils/InstancedStruct.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "SignalDedupeTestListener.generated.h"

/**
 * Fixture types for SignalDedupeTests and WorldStateCatchUpTests. They live in a header rather than beside the tests because a bus subscriber must
 * be a UObject with real member functions - the dispatcher stores a weak pointer and calls through a pointer-to-member -
 * and UnrealHeaderTool only generates reflection for types it finds in headers.
 *
 * NOT wrapped in WITH_DEV_AUTOMATION_TESTS: UHT does not evaluate that symbol, so guarding the UCLASS would leave the
 * generated code referencing a type the compiler had removed. The cost is a few small unused types in the shipped module.
 */
USTRUCT()
struct FSignalDedupeTestEvent : public FSignalEventBase
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;
};

/** A second payload type that is not a kind of the first, so a subscription filtered to one turns the other away. */
USTRUCT()
struct FSignalDedupeUnrelatedTestEvent : public FSignalEventBase
{
	GENERATED_BODY()
};

UCLASS()
class USignalDedupeTestListener : public UObject
{
	GENERATED_BODY()

public:
	/** Two handlers with identical signatures. Their SEPARATENESS is the thing under test: one object binding both is
	 *  two genuine handlers and must be called twice, where one object binding ONE handler twice must be called once. */
	void HandlerA(FGameplayTag MatchedChannel, const FSignalDedupeTestEvent& Event)
	{
		++CallsA;
		LastChannelA = MatchedChannel;
		if (OnA) { OnA(); }
	}
	void HandlerB(FGameplayTag MatchedChannel, const FSignalDedupeTestEvent& Event) { ++CallsB; }

	/** The two handler shapes that can be bound for more than one payload type: SubscribeRawMessage's, and the Blueprint
	 *  nodes', which bind by name and so need a UFUNCTION. */
	void HandlerRaw(FGameplayTag MatchedChannel, const FInstancedStruct& Payload) { ++CallsRaw; }

	UFUNCTION()
	void HandlerDynamic(FGameplayTag MatchedChannel, FInstancedStruct Payload) { ++CallsDynamic; }

	int32 CallsA = 0;
	int32 CallsB = 0;
	int32 CallsRaw = 0;
	int32 CallsDynamic = 0;
	FGameplayTag LastChannelA;

	/** Runs inside HandlerA, for a handler that subscribes something while an event is going out. */
	TFunction<void()> OnA;
};

/** Writes down every fact it is told about, through each of the three ways a fact handler can be bound. */
UCLASS()
class UFactCatchUpTestListener : public UObject
{
	GENERATED_BODY()

public:
	void HandleFact(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event) { Record(Event.StateTag, Event.bCatchUp); }

	/** A second function, so one object can hold two handlers. */
	void HandleFactToo(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event) { ++CallsToo; }

	/** For SubscribeToFactRemoved. */
	void HandleFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event) { RecordRemoved(Event.StateTag); }

	/**
	 * For the forms that take a bound value. The listener stands for an object that watches facts for many rows it keeps as
	 * data. A row here is a number.
	 */
	void HandleRowFact(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event, int32 Row)
	{
		RowsTold.Add(Row);
		RowFacts.Add(Event.StateTag);
		RowChannels.Add(Channel);
		if (Event.bCatchUp) { ++RowCatchUps; }
		if (OnRowTold) { OnRowTold(Row, Event.StateTag); }
	}

	/** By const reference, the other way a handler may take its bound value. */
	void HandleGuidFact(FGameplayTag Channel, const FWorldStateFactAddedEvent& Event, const FGuid& Row) { GuidsTold.Add(Row); }

	void HandleRowFactRemoved(FGameplayTag Channel, const FWorldStateFactRemovedEvent& Event, int32 Row)
	{
		RowsToldRemoved.Add(Row);
		RowFactsRemoved.Add(Event.StateTag);
	}

	/** For the Observer component's On Fact Added, and for Blueprint's Subscribe To Fact Added, which binds by name. */
	UFUNCTION()
	void HandleObservedFact(FGameplayTag FactTag, bool bCatchUp) { Record(FactTag, bCatchUp); }

	/** For the Observer component's On Fact Removed, and for Blueprint's Subscribe To Fact Removed. */
	UFUNCTION()
	void HandleObservedFactRemoved(FGameplayTag FactTag) { RecordRemoved(FactTag); }

	int32 TimesTold(const FGameplayTag& FactTag) const
	{
		return Told.FilterByPredicate([&FactTag](const FGameplayTag& Tag) { return Tag == FactTag; }).Num();
	}

	/** How many times HandleRowFact was called for Row about FactTag. */
	int32 TimesRowTold(const int32 Row, const FGameplayTag& FactTag) const { return CountPairs(RowsTold, RowFacts, Row, FactTag); }

	/** How many times HandleRowFactRemoved was called for Row about FactTag. */
	int32 TimesRowToldRemoved(const int32 Row, const FGameplayTag& FactTag) const
	{
		return CountPairs(RowsToldRemoved, RowFactsRemoved, Row, FactTag);
	}

	TArray<FGameplayTag> Told;
	TArray<FGameplayTag> ToldRemoved;
	int32 CatchUps = 0;
	int32 CallsToo = 0;

	/** Every call to HandleRowFact, in order: the row, the fact, and the tag the handler was handed. */
	TArray<int32> RowsTold;
	TArray<FGameplayTag> RowFacts;
	TArray<FGameplayTag> RowChannels;
	int32 RowCatchUps = 0;

	/** Every call to HandleRowFactRemoved, in order: the row and the fact. */
	TArray<int32> RowsToldRemoved;
	TArray<FGameplayTag> RowFactsRemoved;

	TArray<FGuid> GuidsTold;

	/** Runs inside HandleRowFact, for a row that ends its own subscription while it is being caught up. */
	TFunction<void(int32, FGameplayTag)> OnRowTold;

	/** Runs inside each delivery, for a handler that changes something while it is being caught up. */
	TFunction<void(FGameplayTag)> OnTold;

	/** Runs inside each removal, for a handler that looks at the store while it is being told. */
	TFunction<void(FGameplayTag)> OnToldRemoved;

private:
	static int32 CountPairs(const TArray<int32>& Rows, const TArray<FGameplayTag>& Facts, const int32 Row, const FGameplayTag& FactTag)
	{
		int32 Count = 0;
		for (int32 Index = 0; Index < Rows.Num(); ++Index)
		{
			if (Rows[Index] == Row && Facts[Index] == FactTag) { ++Count; }
		}
		return Count;
	}

	void Record(const FGameplayTag& FactTag, const bool bCatchUp)
	{
		Told.Add(FactTag);
		if (bCatchUp) { ++CatchUps; }
		if (OnTold) { OnTold(FactTag); }
	}

	void RecordRemoved(const FGameplayTag& FactTag)
	{
		ToldRemoved.Add(FactTag);
		if (OnToldRemoved) { OnToldRemoved(FactTag); }
	}
};


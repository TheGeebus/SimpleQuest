// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/GameInstance.h"
#include "Misc/AutomationTest.h"
#include "Subsystems/SignalSubsystem.h"
#include "Tests/SignalBoundValueTestTypes.h"
#include "UObject/GCObjectScopeGuard.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

namespace
{
	/** A parent and two children, so a row can be subscribed above the tag an event goes out on. */
	FGameplayTag TAG_BoundFixture_Root;
	FGameplayTag TAG_BoundFixture_Child;
	FGameplayTag TAG_BoundFixture_Other;

	/** Outside that subtree, for the second tag of an event that goes out on two. */
	FGameplayTag TAG_BoundElsewhere;

	/**
	 * Registers all four for as long as it lives. FBoundFixture opens one, so outside a test none of them exist and no
	 * project's tag pickers list them.
	 */
	struct FBoundFixtureTags : FScopedFixtureGameplayTags
	{
		FBoundFixtureTags() : FScopedFixtureGameplayTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ TAG_BoundFixture_Root,  TEXT("SimpleCore.BoundFixture") },
			{ TAG_BoundFixture_Child, TEXT("SimpleCore.BoundFixture.Child") },
			{ TAG_BoundFixture_Other, TEXT("SimpleCore.BoundFixture.Other") },
			{ TAG_BoundElsewhere,     TEXT("SimpleCore.BoundElsewhere") } })
		{
		}
	};

	constexpr EAutomationTestFlags BoundValueTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/**
	 * A bus with no subsystem collection behind it, as in the other SimpleCore tests, and one manager to listen on it for
	 * every row. A row here is a number: the manager keeps nothing else about it, which is the point.
	 */
	struct FBoundFixture
	{
		FBoundFixtureTags Tags;   // first, so the tags exist before anything else in the fixture is built
		UGameInstance* GameInstance = nullptr;
		USignalSubsystem* Signals = nullptr;
		USignalBoundValueTestManager* Manager = nullptr;

		FBoundFixture()
		{
			GameInstance = NewObject<UGameInstance>(GetTransientPackage(), UGameInstance::StaticClass());
			Signals = NewObject<USignalSubsystem>(GameInstance);
			Manager = NewObject<USignalBoundValueTestManager>(GameInstance);
		}

		bool IsValid() const { return GameInstance && Signals && Manager; }

		/** Subscribes the manager for one row. */
		FDelegateHandle Watch(const FGameplayTag Tag, const int32 Row, const ESignalRoutingMode Routing = FSignalRoutingDefaults::HierarchicalSubscribe)
		{
			return Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnRowEvent, Row, Routing);
		}

		void Publish(const FGameplayTag Tag, const int32 Value = 0)
		{
			FSignalDedupeTestEvent Event;
			Event.Value = Value;
			Signals->PublishMessage<FSignalDedupeTestEvent>(Tag, Event);
		}
	};

	/** Overwrites the stack a shallow call would be using. See SignalDedupeTests.cpp for why a key is taken across it. */
	FORCENOINLINE void ScribbleOverTheStack()
	{
		volatile uint8 Scratch[512];
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Scratch); ++Index) { Scratch[Index] = static_cast<uint8>(0x5A ^ Index); }
	}

	/** Takes the key one frame deeper than the caller, over stack this helper has just scribbled on. */
	FORCENOINLINE uint64 BoundKeyFromADeeperFrame(USignalBoundValueTestManager* Manager, const int32 Row)
	{
		ScribbleOverTheStack();
		return USignalSubsystem::MakeBoundHandlerKey(Manager, &USignalBoundValueTestManager::OnRowEvent, Row);
	}
}

// -------------------------------------------------------------------------------------------------
// The key itself, with no bus involved. Delivery below depends on it, so a failure here says the key is
// wrong, not that delivery is.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_TheKeyCountsTheBoundValue,
	"SimpleCore.Signal.BoundValue.TheKeyCountsTheBoundValue", BoundValueTestFlags)
bool FSignalBoundValue_TheKeyCountsTheBoundValue::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	USignalBoundValueTestManager* Other = NewObject<USignalBoundValueTestManager>(Fixture.GameInstance);
	FGCObjectScopeGuard OtherGuard(Other);

	const uint64 RowOne      = USignalSubsystem::MakeBoundHandlerKey(Fixture.Manager, &USignalBoundValueTestManager::OnRowEvent, 1);
	const uint64 RowOneAgain = USignalSubsystem::MakeBoundHandlerKey(Fixture.Manager, &USignalBoundValueTestManager::OnRowEvent, 1);
	const uint64 RowTwo      = USignalSubsystem::MakeBoundHandlerKey(Fixture.Manager, &USignalBoundValueTestManager::OnRowEvent, 2);
	const uint64 RowOneToo   = USignalSubsystem::MakeBoundHandlerKey(Fixture.Manager, &USignalBoundValueTestManager::OnRowEventToo, 1);
	const uint64 OtherRowOne = USignalSubsystem::MakeBoundHandlerKey(Other, &USignalBoundValueTestManager::OnRowEvent, 1);

	TestEqual(TEXT("one object, one function, and one value key identically"), RowOne, RowOneAgain);
	TestNotEqual(TEXT("one function bound with two values is two handlers"), RowOne, RowTwo);
	TestNotEqual(TEXT("two functions bound with one value are two handlers"), RowOne, RowOneToo);
	TestNotEqual(TEXT("one function and one value on two objects is two handlers"), RowOne, OtherRowOne);
	TestNotEqual(TEXT("a key is never zero, which is reserved for 'unkeyed'"), RowOne, static_cast<uint64>(0));

	ScribbleOverTheStack();
	TestEqual(TEXT("the key however and whenever it is taken"), BoundKeyFromADeeperFrame(Fixture.Manager, 1), RowOne);

	// Two names that are equal are one value, even when they were spelled in different cases. Two that differ only in their number are two.
	const uint64 Name      = USignalSubsystem::MakeBoundHandlerKey(Fixture.Manager, &USignalBoundValueTestManager::OnNameEvent, FName(TEXT("BoundRow")));
	const uint64 NameAgain = USignalSubsystem::MakeBoundHandlerKey(Fixture.Manager, &USignalBoundValueTestManager::OnNameEvent, FName(TEXT("BOUNDROW")));
	const uint64 NameFive  = USignalSubsystem::MakeBoundHandlerKey(Fixture.Manager, &USignalBoundValueTestManager::OnNameEvent, FName(TEXT("BoundRow"), 5));
	TestEqual(TEXT("the key of a name spelled in another case"), NameAgain, Name);
	TestNotEqual(TEXT("the key of a name with another number"), NameFive, Name);

	return true;
}

// -------------------------------------------------------------------------------------------------
// The value comes back: the handler is handed the tag, the event, and the row it was subscribed for.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_AHandlerIsHandedTheValueItWasSubscribedWith,
	"SimpleCore.Signal.BoundValue.AHandlerIsHandedTheValueItWasSubscribedWith", BoundValueTestFlags)
bool FSignalBoundValue_AHandlerIsHandedTheValueItWasSubscribedWith::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Watch(TAG_BoundFixture_Child, 7);
	Fixture.Publish(TAG_BoundFixture_Child, 3);

	if (!TestEqual(TEXT("calls from one event"), Fixture.Manager->Rows.Num(), 1)) return false;
	TestEqual(TEXT("the row the handler was handed"), Fixture.Manager->Rows[0], 7);
	TestEqual(TEXT("the tag the handler was handed"), Fixture.Manager->Channels[0], TAG_BoundFixture_Child);
	TestEqual(TEXT("the event's value as the handler read it"), Fixture.Manager->LastEventValue, 3);
	return true;
}

// -------------------------------------------------------------------------------------------------
// One object, one function, two rows on one tag. With no bound value that is one handler and one call.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_EachRowOnOneTagIsCalledOnce,
	"SimpleCore.Signal.BoundValue.EachRowOnOneTagIsCalledOnce", BoundValueTestFlags)
bool FSignalBoundValue_EachRowOnOneTagIsCalledOnce::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Watch(TAG_BoundFixture_Child, 1);
	Fixture.Watch(TAG_BoundFixture_Child, 2);
	Fixture.Publish(TAG_BoundFixture_Child);

	TestEqual(TEXT("calls for the first row"), Fixture.Manager->TimesCalledFor(1), 1);
	TestEqual(TEXT("calls for the second row"), Fixture.Manager->TimesCalledFor(2), 1);
	TestEqual(TEXT("calls in all"), Fixture.Manager->Rows.Num(), 2);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The rule every other subscription follows still holds inside one row: however many of a row's
// subscriptions an event reaches, the row is told once.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_OverlappingSubscriptionsForOneRowAreOneCall,
	"SimpleCore.Signal.BoundValue.OverlappingSubscriptionsForOneRowAreOneCall", BoundValueTestFlags)
bool FSignalBoundValue_OverlappingSubscriptionsForOneRowAreOneCall::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	// The first row three ways: on the parent, on the tag itself, and on the tag itself a second time.
	Fixture.Watch(TAG_BoundFixture_Root, 1);
	Fixture.Watch(TAG_BoundFixture_Child, 1, FSignalRoutingDefaults::ExactOnly);
	Fixture.Watch(TAG_BoundFixture_Child, 1);
	Fixture.Watch(TAG_BoundFixture_Root, 2);
	Fixture.Publish(TAG_BoundFixture_Child);

	TestEqual(TEXT("calls for the row with three subscriptions the event reaches"), Fixture.Manager->TimesCalledFor(1), 1);
	TestEqual(TEXT("calls for the row with one"), Fixture.Manager->TimesCalledFor(2), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// *** THE CASE A BOUND VALUE EXISTS FOR. *** An event that goes out on two tags calls one handler once
// and hands it one of the two. A manager listening for many rows through one function therefore hears of
// the rows on one tag and never of the rows on the other. Bound, each row is its own handler.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_AnEventOnSeveralTagsCallsEachRowOnce,
	"SimpleCore.Signal.BoundValue.AnEventOnSeveralTagsCallsEachRowOnce", BoundValueTestFlags)
bool FSignalBoundValue_AnEventOnSeveralTagsCallsEachRowOnce::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Watch(TAG_BoundFixture_Child, 1);
	Fixture.Watch(TAG_BoundElsewhere, 2);
	Fixture.Watch(TAG_BoundFixture_Child, 3);
	Fixture.Watch(TAG_BoundElsewhere, 3);

	// The same two tags with no bound value, to show what the manager would have been told without one.
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_BoundFixture_Child, Fixture.Manager, &USignalBoundValueTestManager::OnAnyEvent);
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_BoundElsewhere, Fixture.Manager, &USignalBoundValueTestManager::OnAnyEvent);

	Fixture.Signals->PublishMessageOnChannels<FSignalDedupeTestEvent>({ TAG_BoundFixture_Child, TAG_BoundElsewhere }, FSignalDedupeTestEvent());

	TestEqual(TEXT("calls for the row on the first tag"), Fixture.Manager->TimesCalledFor(1), 1);
	TestEqual(TEXT("calls for the row on the second tag"), Fixture.Manager->TimesCalledFor(2), 1);
	TestEqual(TEXT("calls for the row on both tags"), Fixture.Manager->TimesCalledFor(3), 1);
	TestEqual(TEXT("the tag handed over for the row on the first tag"), Fixture.Manager->ChannelFor(1), TAG_BoundFixture_Child);
	TestEqual(TEXT("the tag handed over for the row on the second tag"), Fixture.Manager->ChannelFor(2), TAG_BoundElsewhere);
	TestEqual(TEXT("calls to the handler with no bound value, subscribed on both tags"), Fixture.Manager->CallsWithNoValue, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// A row hears only what its own subscriptions reach, though the same object and function hear the event
// for another row.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_ARowOnAnotherTagIsNotCalled,
	"SimpleCore.Signal.BoundValue.ARowOnAnotherTagIsNotCalled", BoundValueTestFlags)
bool FSignalBoundValue_ARowOnAnotherTagIsNotCalled::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Watch(TAG_BoundFixture_Child, 1);
	Fixture.Watch(TAG_BoundFixture_Other, 2);
	Fixture.Watch(TAG_BoundElsewhere, 3);
	Fixture.Publish(TAG_BoundFixture_Child);

	TestEqual(TEXT("calls for the row on the tag that was published"), Fixture.Manager->TimesCalledFor(1), 1);
	TestEqual(TEXT("calls for the row on a sibling tag"), Fixture.Manager->TimesCalledFor(2), 0);
	TestEqual(TEXT("calls for the row on an unrelated tag"), Fixture.Manager->TimesCalledFor(3), 0);
	return true;
}

// -------------------------------------------------------------------------------------------------
// Each kind of value that can be bound: two different values are two handlers, and a value equal to one
// already bound is the same handler. Three subscriptions on one tag, two calls.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_EveryKindOfValueTellsItsValuesApart,
	"SimpleCore.Signal.BoundValue.EveryKindOfValueTellsItsValuesApart", BoundValueTestFlags)
bool FSignalBoundValue_EveryKindOfValueTellsItsValuesApart::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);
	USignalSubsystem* Signals = Fixture.Signals;
	USignalBoundValueTestManager* Manager = Fixture.Manager;
	const FGameplayTag Tag = TAG_BoundFixture_Child;

	// Pointers. They are passed as their own class, and the handler takes a UObject.
	USignalBoundValueTestManager* FirstObject = NewObject<USignalBoundValueTestManager>(Fixture.GameInstance);
	USignalBoundValueTestManager* SecondObject = NewObject<USignalBoundValueTestManager>(Fixture.GameInstance);
	FGCObjectScopeGuard FirstObjectGuard(FirstObject);
	FGCObjectScopeGuard SecondObjectGuard(SecondObject);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnObjectEvent, FirstObject);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnObjectEvent, SecondObject);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnObjectEvent, FirstObject);

	// Enums.
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnEnumEvent, ESignalBoundValueTestRow::First);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnEnumEvent, ESignalBoundValueTestRow::Second);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnEnumEvent, ESignalBoundValueTestRow::First);

	// GUIDs, which this handler takes by const reference. The two differ in their last part only.
	const FGuid FirstGuid(1, 2, 3, 4);
	const FGuid SecondGuid(1, 2, 3, 5);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnGuidEvent, FirstGuid);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnGuidEvent, SecondGuid);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnGuidEvent, FGuid(1, 2, 3, 4));

	// Names. The third is the first in another case, which is the same name; the second differs in its number only.
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnNameEvent, FName(TEXT("BoundRow")));
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnNameEvent, FName(TEXT("BoundRow"), 5));
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnNameEvent, FName(TEXT("BOUNDROW")));

	// Tags.
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnTagEvent, TAG_BoundFixture_Other);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnTagEvent, TAG_BoundElsewhere);
	Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Manager, &USignalBoundValueTestManager::OnTagEvent, FGameplayTag(TAG_BoundFixture_Other));

	Fixture.Publish(Tag);

	TestEqual(TEXT("calls for two objects, one of them bound twice"), Manager->Objects.Num(), 2);
	TestTrue(TEXT("the first object was handed back"), Manager->Objects.Contains(FirstObject));
	TestTrue(TEXT("the second object was handed back"), Manager->Objects.Contains(SecondObject));

	TestEqual(TEXT("calls for two enum values, one of them bound twice"), Manager->Enums.Num(), 2);
	TestTrue(TEXT("the first enum value was handed back"), Manager->Enums.Contains(ESignalBoundValueTestRow::First));
	TestTrue(TEXT("the second enum value was handed back"), Manager->Enums.Contains(ESignalBoundValueTestRow::Second));

	TestEqual(TEXT("calls for two GUIDs, one of them bound twice"), Manager->Guids.Num(), 2);
	TestTrue(TEXT("the first GUID was handed back"), Manager->Guids.Contains(FirstGuid));
	TestTrue(TEXT("the second GUID was handed back"), Manager->Guids.Contains(SecondGuid));

	TestEqual(TEXT("calls for two names, one of them bound twice in two cases"), Manager->Names.Num(), 2);
	TestTrue(TEXT("the first name was handed back"), Manager->Names.Contains(FName(TEXT("BoundRow"))));
	TestTrue(TEXT("the name with a number was handed back"), Manager->Names.Contains(FName(TEXT("BoundRow"), 5)));

	TestEqual(TEXT("calls for two tags, one of them bound twice"), Manager->Tags.Num(), 2);
	TestTrue(TEXT("the first tag was handed back"), Manager->Tags.Contains(TAG_BoundFixture_Other));
	TestTrue(TEXT("the second tag was handed back"), Manager->Tags.Contains(TAG_BoundElsewhere));
	return true;
}

// -------------------------------------------------------------------------------------------------
// A handle belongs to one row's subscription, so it is how a manager stops listening for one row and
// goes on listening for the rest.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_OneRowsHandleUnsubscribesOnlyThatRow,
	"SimpleCore.Signal.BoundValue.OneRowsHandleUnsubscribesOnlyThatRow", BoundValueTestFlags)
bool FSignalBoundValue_OneRowsHandleUnsubscribesOnlyThatRow::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	const FDelegateHandle FirstRow = Fixture.Watch(TAG_BoundFixture_Child, 1);
	Fixture.Watch(TAG_BoundFixture_Child, 2);
	Fixture.Signals->UnsubscribeMessage(TAG_BoundFixture_Child, FirstRow);
	Fixture.Publish(TAG_BoundFixture_Child);

	TestEqual(TEXT("calls for the row whose handle was unsubscribed"), Fixture.Manager->TimesCalledFor(1), 0);
	TestEqual(TEXT("calls for the other row"), Fixture.Manager->TimesCalledFor(2), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// Unsubscribing by listener goes by the object alone, so it takes every row on the tag with it. Pinned
// because a manager that reaches for it to drop one row would drop them all.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_UnsubscribingTheListenerFromATagRemovesEveryRowOnIt,
	"SimpleCore.Signal.BoundValue.UnsubscribingTheListenerFromATagRemovesEveryRowOnIt", BoundValueTestFlags)
bool FSignalBoundValue_UnsubscribingTheListenerFromATagRemovesEveryRowOnIt::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Watch(TAG_BoundFixture_Child, 1);
	Fixture.Watch(TAG_BoundFixture_Child, 2);
	Fixture.Watch(TAG_BoundFixture_Other, 3);

	TestEqual(TEXT("subscriptions removed from the tag"), Fixture.Signals->UnsubscribeFromChannel(TAG_BoundFixture_Child, Fixture.Manager), 2);

	Fixture.Publish(TAG_BoundFixture_Child);
	TestEqual(TEXT("calls from an event on the tag the listener was unsubscribed from"), Fixture.Manager->Rows.Num(), 0);

	Fixture.Publish(TAG_BoundFixture_Other);
	TestEqual(TEXT("calls for the row on another tag"), Fixture.Manager->TimesCalledFor(3), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// One object can hold handlers of both kinds on one tag, and two functions bound with the same value.
// Each is its own handler.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_AHandlerWithAValueAndOneWithoutAreBothCalled,
	"SimpleCore.Signal.BoundValue.AHandlerWithAValueAndOneWithoutAreBothCalled", BoundValueTestFlags)
bool FSignalBoundValue_AHandlerWithAValueAndOneWithoutAreBothCalled::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_BoundFixture_Child, Fixture.Manager, &USignalBoundValueTestManager::OnAnyEvent);
	Fixture.Watch(TAG_BoundFixture_Child, 1);
	Fixture.Watch(TAG_BoundFixture_Child, 2);
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_BoundFixture_Child, Fixture.Manager, &USignalBoundValueTestManager::OnRowEventToo, 1);
	Fixture.Publish(TAG_BoundFixture_Child);

	TestEqual(TEXT("calls to the handler with no bound value"), Fixture.Manager->CallsWithNoValue, 1);
	TestEqual(TEXT("calls for the first row"), Fixture.Manager->TimesCalledFor(1), 1);
	TestEqual(TEXT("calls for the second row"), Fixture.Manager->TimesCalledFor(2), 1);
	TestEqual(TEXT("calls to the second function bound with the first row"), Fixture.Manager->RowsToo.Num(), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The payload type is still a filter: a row subscribed for one kind of event is not told of another kind
// published on its tag.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_AnEventOfAnotherTypeIsNotDelivered,
	"SimpleCore.Signal.BoundValue.AnEventOfAnotherTypeIsNotDelivered", BoundValueTestFlags)
bool FSignalBoundValue_AnEventOfAnotherTypeIsNotDelivered::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Watch(TAG_BoundFixture_Child, 1);

	Fixture.Signals->PublishMessage<FSignalDedupeUnrelatedTestEvent>(TAG_BoundFixture_Child, FSignalDedupeUnrelatedTestEvent());
	TestEqual(TEXT("calls from an event of another type"), Fixture.Manager->Rows.Num(), 0);

	Fixture.Publish(TAG_BoundFixture_Child);
	TestEqual(TEXT("calls from an event of the type subscribed for"), Fixture.Manager->Rows.Num(), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// A manager adds and drops rows while it is being told about another, so the two rules about that are
// pinned for bound values: a row subscribed during an event waits for the next one, and a row
// unsubscribed during an event it was already in line for is still told of it.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_ARowSubscribedDuringAnEventWaitsForTheNext,
	"SimpleCore.Signal.BoundValue.ARowSubscribedDuringAnEventWaitsForTheNext", BoundValueTestFlags)
bool FSignalBoundValue_ARowSubscribedDuringAnEventWaitsForTheNext::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Watch(TAG_BoundFixture_Child, 1);
	bool bAdded = false;
	Fixture.Manager->OnRow = [&Fixture, &bAdded](const int32 Row)
	{
		if (bAdded) return;
		bAdded = true;
		Fixture.Watch(TAG_BoundFixture_Root, 2);   // on the parent, which the event has yet to reach
	};

	Fixture.Publish(TAG_BoundFixture_Child);
	TestEqual(TEXT("calls for the new row from the event it was subscribed during"), Fixture.Manager->TimesCalledFor(2), 0);

	Fixture.Publish(TAG_BoundFixture_Child);
	TestEqual(TEXT("calls for the new row from the next event"), Fixture.Manager->TimesCalledFor(2), 1);
	TestEqual(TEXT("calls for the first row from both events"), Fixture.Manager->TimesCalledFor(1), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalBoundValue_ARowUnsubscribedDuringAnEventIsStillToldOfIt,
	"SimpleCore.Signal.BoundValue.ARowUnsubscribedDuringAnEventIsStillToldOfIt", BoundValueTestFlags)
bool FSignalBoundValue_ARowUnsubscribedDuringAnEventIsStillToldOfIt::RunTest(const FString& Parameters)
{
	FBoundFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ManagerGuard(Fixture.Manager);

	Fixture.Watch(TAG_BoundFixture_Child, 1);
	const FDelegateHandle SecondRow = Fixture.Watch(TAG_BoundFixture_Child, 2);
	Fixture.Manager->OnRow = [&Fixture, SecondRow](const int32 Row)
	{
		if (Row == 1) { Fixture.Signals->UnsubscribeMessage(TAG_BoundFixture_Child, SecondRow); }
	};

	Fixture.Publish(TAG_BoundFixture_Child);
	TestEqual(TEXT("calls for the second row from the event it was unsubscribed during"), Fixture.Manager->TimesCalledFor(2), 1);

	Fixture.Publish(TAG_BoundFixture_Child);
	TestEqual(TEXT("calls for the second row once the next event has gone out"), Fixture.Manager->TimesCalledFor(2), 1);
	return true;
}

#endif

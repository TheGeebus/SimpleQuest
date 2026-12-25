// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/GameInstance.h"
#include "Misc/AutomationTest.h"
#include "Subsystems/SignalSubsystem.h"
#include "Tests/SignalDedupeTestListener.h"
#include "UObject/GCObjectScopeGuard.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

namespace
{
	/** A parent and two children, so one subscriber can hold an ancestor subscription and a descendant one at once. */
	FGameplayTag TAG_DedupeFixture_Root;
	FGameplayTag TAG_DedupeFixture_Child;
	FGameplayTag TAG_DedupeFixture_Other;

	/**
	 * OUTSIDE that subtree, for background traffic that must reach nothing under test. The three tags above are
	 * all heard by a hierarchical subscription on the root - that is what they exist for - which makes every one
	 * of them useless as "unrelated".
	 */
	FGameplayTag TAG_DedupeBystander;

	/**
	 * Registers all four for as long as it lives. FDedupeFixture opens one, so outside a test none of them exist and no
	 * project's tag pickers list them.
	 */
	struct FDedupeFixtureTags : FScopedFixtureGameplayTags
	{
		FDedupeFixtureTags() : FScopedFixtureGameplayTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ TAG_DedupeFixture_Root,  TEXT("SimpleCore.DedupeFixture") },
			{ TAG_DedupeFixture_Child, TEXT("SimpleCore.DedupeFixture.Child") },
			{ TAG_DedupeFixture_Other, TEXT("SimpleCore.DedupeFixture.Other") },
			{ TAG_DedupeBystander,     TEXT("SimpleCore.DedupeBystander") } })
		{
		}
	};
}

namespace
{
	constexpr EAutomationTestFlags DedupeTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/**
	 * A bus with no subsystem collection behind it, matching the fixture style of the other SimpleCore tests.
	 * Nothing here needs the collection: subscribe and publish are called straight on the subsystem.
	 */
	struct FDedupeFixture
	{
		FDedupeFixtureTags Tags;   // first, so the tags exist before anything else in the fixture is built
		UGameInstance* GameInstance = nullptr;
		USignalSubsystem* Signals = nullptr;
		USignalDedupeTestListener* Listener = nullptr;

		FDedupeFixture()
		{
			GameInstance = NewObject<UGameInstance>(GetTransientPackage(), UGameInstance::StaticClass());
			Signals = NewObject<USignalSubsystem>(GameInstance);
			Listener = NewObject<USignalDedupeTestListener>(GameInstance);
		}

		bool IsValid() const { return GameInstance && Signals && Listener; }
	};

	/**
	 * Overwrites the stack a shallow call would be using. Handler identity is built from a pointer-to-member, and on
	 * MSVC that can be wider than a code address with trailing bytes nobody initialized - so two copies of the SAME
	 * handler can key differently depending on what was underneath them. Taking both keys back to back in one frame
	 * reuses the same bytes and agrees with itself, which proves nothing. These helpers put real distance between the
	 * two, matching what an adopter meets when one subscription comes from registration and the next from a runtime
	 * Add Observed Tag seconds later.
	 */
	FORCENOINLINE void DirtyTheStack()
	{
		volatile uint8 Scratch[512];
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Scratch); ++Index) { Scratch[Index] = static_cast<uint8>(0xA5 ^ Index); }
	}

	/** Takes the key one frame deeper than the caller, over stack this helper has just scribbled on. */
	FORCENOINLINE uint64 KeyFromADeeperFrame(USignalDedupeTestListener* Listener)
	{
		DirtyTheStack();
		return USignalSubsystem::MakeHandlerKey(Listener, &USignalDedupeTestListener::HandlerA);
	}

	/** Subscribes from one frame deeper, for the same reason. */
	FORCENOINLINE void SubscribeFromADeeperFrame(USignalSubsystem* Signals, USignalDedupeTestListener* Listener, FGameplayTag Tag)
	{
		DirtyTheStack();
		Signals->SubscribeMessage<FSignalDedupeTestEvent>(Tag, Listener, &USignalDedupeTestListener::HandlerA,
			FSignalRoutingDefaults::ExactOnly);
	}
}

// -------------------------------------------------------------------------------------------------
// The key itself, with no bus involved. Everything below depends on these three properties holding, so
// they are worth pinning separately - a failure here says the key is wrong, not that delivery is.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_KeyDiscriminates,
	"SimpleCore.Signal.Dedupe.KeyDiscriminates", DedupeTestFlags)
bool FSignalDedupe_KeyDiscriminates::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	USignalDedupeTestListener* Other = NewObject<USignalDedupeTestListener>(Fixture.GameInstance);
	FGCObjectScopeGuard OtherGuard(Other);

	const uint64 A1 = USignalSubsystem::MakeHandlerKey(Fixture.Listener, &USignalDedupeTestListener::HandlerA);
	const uint64 A2 = USignalSubsystem::MakeHandlerKey(Fixture.Listener, &USignalDedupeTestListener::HandlerA);
	const uint64 B  = USignalSubsystem::MakeHandlerKey(Fixture.Listener, &USignalDedupeTestListener::HandlerB);
	const uint64 OtherA = USignalSubsystem::MakeHandlerKey(Other, &USignalDedupeTestListener::HandlerA);

	TestEqual(TEXT("the same object and the same function key identically"), A1, A2);
	TestNotEqual(TEXT("two different functions on one object are two handlers"), A1, B);
	TestNotEqual(TEXT("the same function on two objects is two handlers"), A1, OtherA);
	TestNotEqual(TEXT("a key is never zero, which is reserved for 'unkeyed'"), A1, static_cast<uint64>(0));

	return true;
}

// -------------------------------------------------------------------------------------------------
// The defect this whole change exists for, on the SINGLE-CHANNEL path - the one most publishes take.
// A component watching a parent tag with Descendants AND a tag beneath it is matched at two levels of
// one ancestor walk, and used to be called at both.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_OverlappingSubscriptionsDeliverOnce,
	"SimpleCore.Signal.Dedupe.OverlappingSubscriptionsDeliverOnce", DedupeTestFlags)
bool FSignalDedupe_OverlappingSubscriptionsDeliverOnce::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	// One handler, two overlapping subscriptions: the ancestor hears descendants, the child hears only itself.
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, Fixture.Listener,
		&USignalDedupeTestListener::HandlerA, FSignalRoutingDefaults::HierarchicalSubscribe);
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener,
		&USignalDedupeTestListener::HandlerA, FSignalRoutingDefaults::ExactOnly);

	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, FSignalDedupeTestEvent());

	TestEqual(TEXT("one subscriber, one delivery, however many subscriptions matched"), Fixture.Listener->CallsA, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The same rule with no hierarchy involved: one function subscribed twice to one tag is matched twice at a
// single level of the walk. Easy to reach from a Blueprint that runs its Subscribe node a second time.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_SameTagTwiceDeliversOnce,
	"SimpleCore.Signal.Dedupe.SameTagTwiceDeliversOnce", DedupeTestFlags)
bool FSignalDedupe_SameTagTwiceDeliversOnce::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener, &USignalDedupeTestListener::HandlerA);
	}

	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, FSignalDedupeTestEvent());
	TestEqual(TEXT("calls from a publish on the tag itself"), Fixture.Listener->CallsA, 1);

	// Heard from the parent tag, the two subscriptions still sit side by side on one level.
	USignalDedupeTestListener* ParentListener = NewObject<USignalDedupeTestListener>(Fixture.GameInstance);
	FGCObjectScopeGuard ParentListenerGuard(ParentListener);
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, ParentListener, &USignalDedupeTestListener::HandlerA);
	}
	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Other, FSignalDedupeTestEvent());
	TestEqual(TEXT("calls from a publish on a tag below"), ParentListener->CallsA, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// *** THE SABOTAGE CHECK. *** Collapsing the key to the listener alone would make the test above pass
// and this one fail. It is not hypothetical: a component that inherits an observer's subscriptions can
// bind handlers of its own on the same tags, and both are meant to fire.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_DistinctHandlersBothDeliver,
	"SimpleCore.Signal.Dedupe.DistinctHandlersBothDeliver", DedupeTestFlags)
bool FSignalDedupe_DistinctHandlersBothDeliver::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, Fixture.Listener,
		&USignalDedupeTestListener::HandlerA, FSignalRoutingDefaults::HierarchicalSubscribe);
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener,
		&USignalDedupeTestListener::HandlerB, FSignalRoutingDefaults::ExactOnly);

	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, FSignalDedupeTestEvent());

	TestEqual(TEXT("the ancestor handler fired"), Fixture.Listener->CallsA, 1);
	TestEqual(TEXT("the second, different handler fired too - two handlers are not a duplicate"), Fixture.Listener->CallsB, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The multichannel walk is a separate code path from the single-channel one and needs its own proof.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_MultiChannelPublishDeliversOnce,
	"SimpleCore.Signal.Dedupe.MultiChannelPublishDeliversOnce", DedupeTestFlags)
bool FSignalDedupe_MultiChannelPublishDeliversOnce::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, Fixture.Listener,
		&USignalDedupeTestListener::HandlerA, FSignalRoutingDefaults::HierarchicalSubscribe);
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener,
		&USignalDedupeTestListener::HandlerA, FSignalRoutingDefaults::ExactOnly);

	// Two channels, both of which reach the ancestor subscription, plus one that also hits the child's.
	const TArray<FGameplayTag> Channels = { TAG_DedupeFixture_Child, TAG_DedupeFixture_Other };
	Fixture.Signals->PublishMessageOnChannels<FSignalDedupeTestEvent>(Channels, FSignalDedupeTestEvent());

	TestEqual(TEXT("one delivery across the whole channel set"), Fixture.Listener->CallsA, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// bAllChannels is the documented opt-out - "fire once per channel as a naive sibling-publish would."
// Pinned so that nobody later reads the duplicates as the same bug and deduplicates the opt-out away.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_AllChannelsOptsOutOfDedupe,
	"SimpleCore.Signal.Dedupe.AllChannelsOptsOutOfDedupe", DedupeTestFlags)
bool FSignalDedupe_AllChannelsOptsOutOfDedupe::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, Fixture.Listener,
		&USignalDedupeTestListener::HandlerA, FSignalRoutingDefaults::HierarchicalSubscribe);

	const TArray<FGameplayTag> Channels = { TAG_DedupeFixture_Child, TAG_DedupeFixture_Other };
	Fixture.Signals->PublishMessageOnChannels<FSignalDedupeTestEvent>(Channels, FSignalDedupeTestEvent(), /*bAllChannels*/ true);

	TestEqual(TEXT("the opt-out fires once per channel, deliberately"), Fixture.Listener->CallsA, 2);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The routing filter has to survive the new key. An Exact subscriber must still hear nothing when the
// publish lands on its ANCESTOR - the key decides who is a duplicate, never who is eligible.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_ExactStillIgnoresAncestorPublish,
	"SimpleCore.Signal.Dedupe.ExactStillIgnoresAncestorPublish", DedupeTestFlags)
bool FSignalDedupe_ExactStillIgnoresAncestorPublish::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener,
		&USignalDedupeTestListener::HandlerA, FSignalRoutingDefaults::ExactOnly);

	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, FSignalDedupeTestEvent());

	TestEqual(TEXT("an exact subscriber hears nothing from a publish on its ancestor"), Fixture.Listener->CallsA, 0);
	return true;
}

// -------------------------------------------------------------------------------------------------
// *** THE REGRESSION THAT MATTERS, AND THE ONE THIS FILE ORIGINALLY MISSED. *** Handler identity has
// to survive TIME, not merely differ by argument. Every test above binds its two subscriptions back to
// back inside one frame, which is precisely the arrangement that let an unstable key pass as stable.
//
// The first test below asserts the property and is the one to trust. The second asserts the behavior
// and is a belt - stack contents are not a test's to control, so it CAN pass with the defect present.
// It cannot pass with the defect present while the first test is also green.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_KeyIsStableAcrossFrames,
	"SimpleCore.Signal.Dedupe.KeyIsStableAcrossFrames", DedupeTestFlags)
bool FSignalDedupe_KeyIsStableAcrossFrames::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	const uint64 Early = USignalSubsystem::MakeHandlerKey(Fixture.Listener, &USignalDedupeTestListener::HandlerA);
	DirtyTheStack();
	const uint64 Later = KeyFromADeeperFrame(Fixture.Listener);

	TestEqual(TEXT("one handler keys identically however and whenever the key is taken"), Early, Later);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_SubscriptionsSeparatedInTimeDeliverOnce,
	"SimpleCore.Signal.Dedupe.SubscriptionsSeparatedInTimeDeliverOnce", DedupeTestFlags)
bool FSignalDedupe_SubscriptionsSeparatedInTimeDeliverOnce::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	// The authored subscription, as a component takes it at registration.
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, Fixture.Listener,
		&USignalDedupeTestListener::HandlerA, FSignalRoutingDefaults::HierarchicalSubscribe);

	// Unrelated work in between: another subscriber arrives, events flow, the stack moves on. The tag has to sit
	// OUTSIDE the fixture subtree - everything under the root is heard by the hierarchical subscription taken
	// above, so a sibling tag here scores a legitimate delivery and the count at the end reads it as a repeat.
	USignalDedupeTestListener* Bystander = NewObject<USignalDedupeTestListener>(Fixture.GameInstance);
	FGCObjectScopeGuard BystanderGuard(Bystander);
	Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeBystander, Bystander,
		&USignalDedupeTestListener::HandlerB, FSignalRoutingDefaults::ExactOnly);
	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeBystander, FSignalDedupeTestEvent());
	DirtyTheStack();

	// Pins the mistake this test was first written with, so the count at the end can only mean what it says.
	TestEqual(TEXT("the background traffic reached nothing under test"), Fixture.Listener->CallsA, 0);

	// The runtime subscription, as Add Observed Tag takes it much later. Overlaps the first one on Child.
	SubscribeFromADeeperFrame(Fixture.Signals, Fixture.Listener, TAG_DedupeFixture_Child);

	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, FSignalDedupeTestEvent());

	TestEqual(TEXT("one delivery, though the two subscriptions were taken at different moments"), Fixture.Listener->CallsA, 1);
	TestEqual(TEXT("the bystander's unrelated handler was undisturbed"), Bystander->CallsB, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// A type filter that turns an event away has not delivered it. One function bound for two payload types is
// one handler with two subscriptions, and the subscription whose type doesn't match must not use up the
// handler's one delivery. Only the two typed kinds can filter: Subscribe Message Of Type, and
// SubscribeRawMessage<T> in C++. Each publish path keeps its own record of deliveries, so each has a test.
// -------------------------------------------------------------------------------------------------
namespace
{
	/** The listener's reflected handler as a delegate, which is how a Blueprint node binds one. */
	FOnSignalReceived BindDedupeDynamicHandler(USignalDedupeTestListener* Listener)
	{
		FOnSignalReceived Delegate;
		Delegate.BindUFunction(Listener, GET_FUNCTION_NAME_CHECKED(USignalDedupeTestListener, HandlerDynamic));
		return Delegate;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_FilteredSubscriptionIsNotADelivery,
	"SimpleCore.Signal.Dedupe.FilteredSubscriptionIsNotADelivery", DedupeTestFlags)
bool FSignalDedupe_FilteredSubscriptionIsNotADelivery::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	// The walk starts at the child, so the subscription that turns the event away is always reached first.
	Fixture.Signals->SubscribeMessageOfType(TAG_DedupeFixture_Child, FSignalDedupeUnrelatedTestEvent::StaticStruct(),
		BindDedupeDynamicHandler(Fixture.Listener), FSignalRoutingDefaults::ExactOnly);
	Fixture.Signals->SubscribeMessageOfType(TAG_DedupeFixture_Root, FSignalDedupeTestEvent::StaticStruct(),
		BindDedupeDynamicHandler(Fixture.Listener), FSignalRoutingDefaults::HierarchicalSubscribe);

	Fixture.Signals->SubscribeRawMessage<FSignalDedupeUnrelatedTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener,
		&USignalDedupeTestListener::HandlerRaw, FSignalRoutingDefaults::ExactOnly);
	Fixture.Signals->SubscribeRawMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, Fixture.Listener,
		&USignalDedupeTestListener::HandlerRaw, FSignalRoutingDefaults::HierarchicalSubscribe);

	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, FSignalDedupeTestEvent());

	TestEqual(TEXT("calls to the Subscribe Message Of Type handler"), Fixture.Listener->CallsDynamic, 1);
	TestEqual(TEXT("calls to the SubscribeRawMessage handler"), Fixture.Listener->CallsRaw, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_FilteredSubscriptionIsNotADeliveryMultiChannel,
	"SimpleCore.Signal.Dedupe.FilteredSubscriptionIsNotADeliveryMultiChannel", DedupeTestFlags)
bool FSignalDedupe_FilteredSubscriptionIsNotADeliveryMultiChannel::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	// Both on ONE tag, which is how a Blueprint watching one tag for two kinds of event is wired. Subscribers on
	// a tag are called in the order they subscribed, so the one that turns the event away goes in first.
	Fixture.Signals->SubscribeMessageOfType(TAG_DedupeFixture_Child, FSignalDedupeUnrelatedTestEvent::StaticStruct(),
		BindDedupeDynamicHandler(Fixture.Listener));
	Fixture.Signals->SubscribeMessageOfType(TAG_DedupeFixture_Child, FSignalDedupeTestEvent::StaticStruct(),
		BindDedupeDynamicHandler(Fixture.Listener));

	Fixture.Signals->SubscribeRawMessage<FSignalDedupeUnrelatedTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener,
		&USignalDedupeTestListener::HandlerRaw);
	Fixture.Signals->SubscribeRawMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener,
		&USignalDedupeTestListener::HandlerRaw);

	const TArray<FGameplayTag> Channels = { TAG_DedupeFixture_Child, TAG_DedupeFixture_Other };
	Fixture.Signals->PublishMessageOnChannels<FSignalDedupeTestEvent>(Channels, FSignalDedupeTestEvent());

	TestEqual(TEXT("calls to the Subscribe Message Of Type handler"), Fixture.Listener->CallsDynamic, 1);
	TestEqual(TEXT("calls to the SubscribeRawMessage handler"), Fixture.Listener->CallsRaw, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The other direction. Each kind of subscription reports for itself whether it called its handler, and one
// that forgot to say so would be called again at the next level. The tests at the top of this file cover
// SubscribeMessage<T>; this one covers the other three kinds, on both publish paths.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDedupe_EveryKindOfSubscriptionDeliversOnce,
	"SimpleCore.Signal.Dedupe.EveryKindOfSubscriptionDeliversOnce", DedupeTestFlags)
bool FSignalDedupe_EveryKindOfSubscriptionDeliversOnce::RunTest(const FString& Parameters)
{
	FDedupeFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard ListenerGuard(Fixture.Listener);

	// Subscribe Message and Subscribe Message Of Type share a handler function here, so they need separate listeners.
	USignalDedupeTestListener* TypedListener = NewObject<USignalDedupeTestListener>(Fixture.GameInstance);
	FGCObjectScopeGuard TypedListenerGuard(TypedListener);

	// Every kind subscribes twice, and a publish on the child reaches both subscriptions.
	const FGameplayTag OverlappingTags[] = { TAG_DedupeFixture_Child, TAG_DedupeFixture_Root };
	for (const FGameplayTag& Tag : OverlappingTags)
	{
		Fixture.Signals->SubscribeMessageDynamic(Tag, BindDedupeDynamicHandler(Fixture.Listener));
		Fixture.Signals->SubscribeMessageOfType(Tag, FSignalDedupeTestEvent::StaticStruct(), BindDedupeDynamicHandler(TypedListener));
		Fixture.Signals->SubscribeRawMessage<FSignalDedupeTestEvent>(Tag, Fixture.Listener, &USignalDedupeTestListener::HandlerRaw);
	}

	Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, FSignalDedupeTestEvent());

	const int32 DynamicCalls = Fixture.Listener->CallsDynamic;
	const int32 TypedCalls = TypedListener->CallsDynamic;
	const int32 RawCalls = Fixture.Listener->CallsRaw;
	TestEqual(TEXT("one channel: calls to the Subscribe Message handler"), DynamicCalls, 1);
	TestEqual(TEXT("one channel: calls to the Subscribe Message Of Type handler"), TypedCalls, 1);
	TestEqual(TEXT("one channel: calls to the SubscribeRawMessage handler"), RawCalls, 1);

	const TArray<FGameplayTag> Channels = { TAG_DedupeFixture_Child, TAG_DedupeFixture_Other };
	Fixture.Signals->PublishMessageOnChannels<FSignalDedupeTestEvent>(Channels, FSignalDedupeTestEvent());

	TestEqual(TEXT("two channels: calls to the Subscribe Message handler"), Fixture.Listener->CallsDynamic - DynamicCalls, 1);
	TestEqual(TEXT("two channels: calls to the Subscribe Message Of Type handler"), TypedListener->CallsDynamic - TypedCalls, 1);
	TestEqual(TEXT("two channels: calls to the SubscribeRawMessage handler"), Fixture.Listener->CallsRaw - RawCalls, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// A subscriber hears what is published after it subscribes. One that a handler adds while an event is still
// going out is too late for that event, even on a parent tag the event has yet to reach.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSignalDelivery_NewSubscriberWaitsForTheNextEvent,
	"SimpleCore.Signal.Delivery.NewSubscriberWaitsForTheNextEvent", DedupeTestFlags)
bool FSignalDelivery_NewSubscriberWaitsForTheNextEvent::RunTest(const FString& Parameters)
{
	const TArray<FString> Kinds = { TEXT("one channel"), TEXT("two channels"), TEXT("every channel on its own") };
	const int32 CallsFromTheNextEvent[] = { 1, 1, 2 };   // the last kind calls a parent's subscriber once per channel
	for (int32 Kind = 0; Kind < Kinds.Num(); ++Kind)
	{
		FDedupeFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
		FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
		FGCObjectScopeGuard ListenerGuard(Fixture.Listener);
		USignalDedupeTestListener* Newcomer = NewObject<USignalDedupeTestListener>(Fixture.GameInstance);
		FGCObjectScopeGuard NewcomerGuard(Newcomer);

		Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, Fixture.Listener, &USignalDedupeTestListener::HandlerA);
		Fixture.Listener->OnA = [&Fixture, Newcomer]()
		{
			Fixture.Listener->OnA = nullptr;
			Fixture.Signals->SubscribeMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Root, Newcomer, &USignalDedupeTestListener::HandlerA);
		};

		auto Publish = [&Fixture, Kind]()
		{
			if (Kind == 0) { Fixture.Signals->PublishMessage<FSignalDedupeTestEvent>(TAG_DedupeFixture_Child, FSignalDedupeTestEvent()); return; }
			Fixture.Signals->PublishMessageOnChannels<FSignalDedupeTestEvent>({ TAG_DedupeFixture_Child, TAG_DedupeFixture_Other }, FSignalDedupeTestEvent(), Kind == 2);
		};
		Publish();
		TestEqual(FString::Printf(TEXT("%s: calls from the event it subscribed during"), *Kinds[Kind]), Newcomer->CallsA, 0);
		Newcomer->CallsA = 0;
		Publish();
		TestEqual(FString::Printf(TEXT("%s: calls from the next event"), *Kinds[Kind]), Newcomer->CallsA, CallsFromTheNextEvent[Kind]);
	}
	return true;
}

#endif


// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#if WITH_DEV_AUTOMATION_TESTS

#include "BlueprintFunctionLibs/SimpleCoreBlueprintLibrary.h"
#include "Components/SimpleCoreObserverComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Subsystems/WorldStateSubsystem.h"
#include "Tests/SignalDedupeTestListener.h"
#include "UObject/GCObjectScopeGuard.h"
#include "UObject/StrongObjectPtr.h"
#include "Utilities/ScopedFixtureGameplayTags.h"

/**
 * A channel with a child, a grandchild under a second child, and a sibling that shares the channel's text prefix without
 * being under it. FCatchUpFixture registers all five for each test, so outside a test none of them exist and no project's
 * tag pickers list them.
 */
namespace
{
	FGameplayTag TAG_CatchUpFixture_Root;
	FGameplayTag TAG_CatchUpFixture_Alpha;
	FGameplayTag TAG_CatchUpFixture_Bravo;
	FGameplayTag TAG_CatchUpFixture_Deep;
	FGameplayTag TAG_CatchUpFixture_Unrelated;

	struct FCatchUpFixtureTags : FScopedFixtureGameplayTags
	{
		FCatchUpFixtureTags() : FScopedFixtureGameplayTags(UE_PLUGIN_NAME, UE_MODULE_NAME, {
			{ TAG_CatchUpFixture_Root,      TEXT("SimpleCore.CatchUpFixture") },
			{ TAG_CatchUpFixture_Alpha,     TEXT("SimpleCore.CatchUpFixture.Alpha") },
			{ TAG_CatchUpFixture_Bravo,     TEXT("SimpleCore.CatchUpFixture.Bravo") },
			{ TAG_CatchUpFixture_Deep,      TEXT("SimpleCore.CatchUpFixture.Bravo.Deep") },
			{ TAG_CatchUpFixture_Unrelated, TEXT("SimpleCore.CatchUpFixtureOther") } })
		{
		}
	};
}

namespace
{
	constexpr EAutomationTestFlags CatchUpTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/**
	 * A WorldState with no subsystem collection behind it, matching the fixture style of the other SimpleCore tests.
	 * The signal subsystem is therefore unreachable, so AddFact records the fact and silently skips its publish - which
	 * is exactly what these tests want, and is stated here so a later reader does not mistake them for coverage of the
	 * DELIVERY half. GetFactsMatching reads nothing but the fact map, so it is fully exercised. The
	 * tests of delivery use FLiveCatchUpFixture, further down.
	 *
	 * The game instance must be the subsystem's outer: AddFact reaches the bus through GetGameInstance(), and a
	 * different outer would make that null.
	 */
	struct FCatchUpFixture
	{
		FCatchUpFixtureTags Tags;   // first, so the tags exist before anything else in the fixture is built
		UGameInstance* GameInstance = nullptr;
		UWorldStateSubsystem* WorldState = nullptr;

		FCatchUpFixture()
		{
			GameInstance = NewObject<UGameInstance>(GetTransientPackage(), UGameInstance::StaticClass());
			WorldState = NewObject<UWorldStateSubsystem>(GameInstance);
		}

		bool IsValid() const { return GameInstance != nullptr && WorldState != nullptr; }
	};

	/** Joins a match list into one string so a failure message names what came back, not just how many. */
	FString Describe(const TArray<FGameplayTag>& Tags)
	{
		FString Out;
		for (const FGameplayTag& Tag : Tags)
		{
			if (!Out.IsEmpty()) Out += TEXT(", ");
			Out += Tag.ToString();
		}
		return Out.IsEmpty() ? TEXT("(none)") : Out;
	}
}


// -------------------------------------------------------------------------------------------------
// Exact routing must not leak descendants. A subscriber that asked for one tag hears one tag live, so
// its catch-up has to match that or the replay says more than the subscription ever would.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_ExactIgnoresDescendants,
	"SimpleCore.WorldState.CatchUp.ExactIgnoresDescendants", CatchUpTestFlags)
bool FWorldStateCatchUp_ExactIgnoresDescendants::RunTest(const FString& Parameters)
{
	FCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Root);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);

	TArray<FGameplayTag> Matches;
	Fixture.WorldState->GetFactsMatching(TAG_CatchUpFixture_Root, ESignalRoutingMode::ExactMatch, Matches);

	TestEqual(*FString::Printf(TEXT("exact match returns only the channel itself - got [%s]"), *Describe(Matches)),
		Matches.Num(), 1);
	if (Matches.Num() == 1)
	{
		TestTrue(TEXT("the one match is the channel"), Matches[0] == TAG_CatchUpFixture_Root);
	}
	return true;
}


// -------------------------------------------------------------------------------------------------
// Descendants routing must reach any depth, not just direct children - the bus's own delivery walks the
// whole hierarchy, so a one-level match would quietly under-report on nested tags.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_DescendantsReachAnyDepth,
	"SimpleCore.WorldState.CatchUp.DescendantsReachAnyDepth", CatchUpTestFlags)
bool FWorldStateCatchUp_DescendantsReachAnyDepth::RunTest(const FString& Parameters)
{
	FCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Root);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);       // two levels under the channel
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Unrelated);  // shares a text prefix but is NOT a descendant

	TArray<FGameplayTag> Matches;
	Fixture.WorldState->GetFactsMatching(TAG_CatchUpFixture_Root, ESignalRoutingMode::Descendants, Matches);

	TestEqual(*FString::Printf(TEXT("channel + every descendant at any depth - got [%s]"), *Describe(Matches)),
		Matches.Num(), 3);
	TestTrue(TEXT("includes the channel itself"), Matches.Contains(TAG_CatchUpFixture_Root));
	TestTrue(TEXT("includes the direct child"),   Matches.Contains(TAG_CatchUpFixture_Alpha));
	TestTrue(TEXT("includes the grandchild"),     Matches.Contains(TAG_CatchUpFixture_Deep));
	// "SimpleCore.CatchUpFixtureOther" starts with the channel's string but is a sibling, not a descendant. A
	// string-prefix implementation would wrongly include it; tag matching will not.
	TestFalse(TEXT("includes the prefix-sharing sibling"), Matches.Contains(TAG_CatchUpFixture_Unrelated));
	return true;
}


// -------------------------------------------------------------------------------------------------
// Replay order has to be stable. TMap iteration order is not, so without the sort this passes by luck for
// a long time and then reorders on an unrelated change - which is the worst possible failure mode.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_ResultsAreSorted,
	"SimpleCore.WorldState.CatchUp.ResultsAreSorted", CatchUpTestFlags)
bool FWorldStateCatchUp_ResultsAreSorted::RunTest(const FString& Parameters)
{
	FCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	// Added deliberately out of order so a pass cannot come from insertion order happening to be sorted.
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Root);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);

	TArray<FGameplayTag> Matches;
	Fixture.WorldState->GetFactsMatching(TAG_CatchUpFixture_Root, ESignalRoutingMode::Descendants, Matches);

	bool bSorted = true;
	for (int32 Index = 1; Index < Matches.Num(); ++Index)
	{
		if (!Matches[Index - 1].GetTagName().LexicalLess(Matches[Index].GetTagName()))
		{
			bSorted = false;
			break;
		}
	}
	TestTrue(*FString::Printf(TEXT("matches come back in lexical order - got [%s]"), *Describe(Matches)), bSorted);
	TestEqual(TEXT("all four are present"), Matches.Num(), 4);
	return true;
}


// -------------------------------------------------------------------------------------------------
// A fact removed back to zero is absent, not present-with-zero. Replaying it would tell a late subscriber
// something is true that is not.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_RemovedFactIsExcluded,
	"SimpleCore.WorldState.CatchUp.RemovedFactIsExcluded", CatchUpTestFlags)
bool FWorldStateCatchUp_RemovedFactIsExcluded::RunTest(const FString& Parameters)
{
	FCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);

	TArray<FGameplayTag> Matches;
	Fixture.WorldState->GetFactsMatching(TAG_CatchUpFixture_Root, ESignalRoutingMode::Descendants, Matches);

	TestFalse(*FString::Printf(TEXT("the removed fact still matches - got [%s]"), *Describe(Matches)),
		Matches.Contains(TAG_CatchUpFixture_Alpha));
	TestTrue(TEXT("the surviving fact is still there"), Matches.Contains(TAG_CatchUpFixture_Bravo));
	return true;
}


// -------------------------------------------------------------------------------------------------
// A refcounted fact asserted twice is still ONE thing being true. Catch-up mirrors the 0-to-1 boundary
// event the subscriber would have seen, so it owes exactly one delivery regardless of count.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_CountDoesNotDuplicate,
	"SimpleCore.WorldState.CatchUp.CountDoesNotDuplicate", CatchUpTestFlags)
bool FWorldStateCatchUp_CountDoesNotDuplicate::RunTest(const FString& Parameters)
{
	FCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("precondition: the fact really is counted three times"),
		Fixture.WorldState->GetFactValue(TAG_CatchUpFixture_Alpha), 3);

	TArray<FGameplayTag> Matches;
	Fixture.WorldState->GetFactsMatching(TAG_CatchUpFixture_Alpha, ESignalRoutingMode::ExactMatch, Matches);

	TestEqual(*FString::Printf(TEXT("one entry, not one per assertion - got [%s]"), *Describe(Matches)),
		Matches.Num(), 1);
	return true;
}


// -------------------------------------------------------------------------------------------------
// Degenerate inputs return empty rather than misbehaving: an invalid channel, and a channel with nothing
// held under it. The out-array is also reset on entry, so a caller reusing one does not accumulate.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_EmptyCasesReturnNothing,
	"SimpleCore.WorldState.CatchUp.EmptyCasesReturnNothing", CatchUpTestFlags)
bool FWorldStateCatchUp_EmptyCasesReturnNothing::RunTest(const FString& Parameters)
{
	FCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Unrelated);

	// Pre-seeded on purpose: GetFactsMatching must clear what it was handed, not append to it.
	TArray<FGameplayTag> Matches;
	Matches.Add(TAG_CatchUpFixture_Alpha);

	Fixture.WorldState->GetFactsMatching(TAG_CatchUpFixture_Root, ESignalRoutingMode::Descendants, Matches);
	TestEqual(*FString::Printf(TEXT("nothing held under the channel, and the stale entry was cleared - got [%s]"),
		*Describe(Matches)), Matches.Num(), 0);

	Matches.Add(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->GetFactsMatching(FGameplayTag(), ESignalRoutingMode::Descendants, Matches);
	TestEqual(TEXT("an invalid channel returns empty and does not crash"), Matches.Num(), 0);
	return true;
}


// -------------------------------------------------------------------------------------------------
// Delivery. One handler is told once about each fact that is already true, however many of its
// subscriptions match, which is the rule the bus keeps for live events. Skipping a fact is only right when
// the handler really has been told, so most of these check the cases where it has not.
// -------------------------------------------------------------------------------------------------
namespace
{
	/** A game instance that is really initialized, because delivery needs the store and the bus to find each other. */
	struct FLiveCatchUpFixture
	{
		FCatchUpFixtureTags Tags;   // first, so the tags exist before anything else in the fixture is built
		TStrongObjectPtr<UGameInstance> GameInstance;
		TStrongObjectPtr<UFactCatchUpTestListener> Listener;
		UWorldStateSubsystem* WorldState = nullptr;
		USignalSubsystem* Signals = nullptr;

		FLiveCatchUpFixture()
			: GameInstance(NewObject<UGameInstance>(GEngine, UGameInstance::StaticClass()))
			, Listener(NewObject<UFactCatchUpTestListener>())
		{
			GameInstance->InitializeStandalone();
			WorldState = GameInstance->GetSubsystem<UWorldStateSubsystem>();
			Signals = GameInstance->GetSubsystem<USignalSubsystem>();
		}

		~FLiveCatchUpFixture()
		{
			UWorld* World = GameInstance->GetWorld();
			GameInstance->Shutdown();
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}

		bool IsValid() const { return WorldState && Signals; }

		FDelegateHandle Watch(const FGameplayTag Tag, UFactCatchUpTestListener* Who = nullptr) const
		{
			return WorldState->SubscribeToFactAdded(Tag, Who ? Who : Listener.Get(), &UFactCatchUpTestListener::HandleFact);
		}

		/** An Observer component that tells the fixture's listener. Its actor has begun play, and it hasn't registered yet. */
		USimpleCoreObserverComponent* MakeObserver() const
		{
			AActor* Owner = GameInstance->GetWorld()->SpawnActor<AActor>();
			USimpleCoreObserverComponent* Observer = NewObject<USimpleCoreObserverComponent>(Owner);
			Observer->RegisterComponent();
			Observer->OnFactAdded.AddDynamic(Listener.Get(), &UFactCatchUpTestListener::HandleObservedFact);
			Observer->OnFactRemoved.AddDynamic(Listener.Get(), &UFactCatchUpTestListener::HandleObservedFactRemoved);
			Owner->DispatchBeginPlay();   // finds the bus; registration itself waits a tick that never comes here
			return Observer;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_OverlappingSubscriptionsCatchUpOnce,
	"SimpleCore.WorldState.CatchUp.OverlappingSubscriptionsCatchUpOnce", CatchUpTestFlags)
bool FWorldStateCatchUp_OverlappingSubscriptionsCatchUpOnce::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);

	// Wide first, then narrow: the second subscription has nothing new to say.
	Fixture.Watch(TAG_CatchUpFixture_Root);
	Fixture.Watch(TAG_CatchUpFixture_Bravo);
	TestEqual(TEXT("wide then narrow: times told about the fact both match"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("wide then narrow: times told about the fact one matches"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Alpha), 1);

	// Narrow first, then wide: the second still has to bring the facts the first couldn't match.
	TStrongObjectPtr<UFactCatchUpTestListener> Reverse(NewObject<UFactCatchUpTestListener>());
	Fixture.Watch(TAG_CatchUpFixture_Bravo, Reverse.Get());
	Fixture.Watch(TAG_CatchUpFixture_Root, Reverse.Get());
	TestEqual(TEXT("narrow then wide: times told about the fact both match"), Reverse->TimesTold(TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("narrow then wide: times told about the fact one matches"), Reverse->TimesTold(TAG_CatchUpFixture_Alpha), 1);

	// The Blueprint node, which binds by name and so identifies its handler a different way.
	TStrongObjectPtr<UFactCatchUpTestListener> Dynamic(NewObject<UFactCatchUpTestListener>(Fixture.GameInstance.Get()));
	FOnSignalReceived Delegate;
	Delegate.BindUFunction(Dynamic.Get(), GET_FUNCTION_NAME_CHECKED(UFactCatchUpTestListener, HandleFactDynamic));
	USimpleCoreBlueprintLibrary::SubscribeToFactAdded(Dynamic.Get(), TAG_CatchUpFixture_Root, Delegate);
	USimpleCoreBlueprintLibrary::SubscribeToFactAdded(Dynamic.Get(), TAG_CatchUpFixture_Bravo, Delegate);
	TestEqual(TEXT("Blueprint node: times told about the fact both match"), Dynamic->TimesTold(TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("Blueprint node: times told about the fact one matches"), Dynamic->TimesTold(TAG_CatchUpFixture_Alpha), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_SeparateHandlersEachCatchUp,
	"SimpleCore.WorldState.CatchUp.SeparateHandlersEachCatchUp", CatchUpTestFlags)
bool FWorldStateCatchUp_SeparateHandlersEachCatchUp::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.Watch(TAG_CatchUpFixture_Root);

	TStrongObjectPtr<UFactCatchUpTestListener> Other(NewObject<UFactCatchUpTestListener>());
	Fixture.Watch(TAG_CatchUpFixture_Root, Other.Get());
	TestEqual(TEXT("times a second object was told, through the same function"), Other->TimesTold(TAG_CatchUpFixture_Alpha), 1);

	Fixture.WorldState->SubscribeToFactAdded(TAG_CatchUpFixture_Root, Fixture.Listener.Get(), &UFactCatchUpTestListener::HandleFactToo);
	TestEqual(TEXT("times a second function on the first object was told"), Fixture.Listener->CallsToo, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The subscriptions that don't prove a handler was told: one that ended, one that never caught up, and one
// that was in place when the fact became true without being published.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_UntoldFactsStillCatchUp,
	"SimpleCore.WorldState.CatchUp.UntoldFactsStillCatchUp", CatchUpTestFlags)
bool FWorldStateCatchUp_UntoldFactsStillCatchUp::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	const FDelegateHandle First = Fixture.Watch(TAG_CatchUpFixture_Root);
	Fixture.Signals->UnsubscribeMessage(TAG_CatchUpFixture_Root, First);
	Fixture.Watch(TAG_CatchUpFixture_Root);
	TestEqual(TEXT("times told after unsubscribing and subscribing again"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Alpha), 2);

	TStrongObjectPtr<UFactCatchUpTestListener> Plain(NewObject<UFactCatchUpTestListener>());
	Fixture.Signals->SubscribeMessage<FWorldStateFactAddedEvent>(TAG_CatchUpFixture_Root, Plain.Get(), &UFactCatchUpTestListener::HandleFact);
	Fixture.Watch(TAG_CatchUpFixture_Root, Plain.Get());
	TestEqual(TEXT("times told when the earlier subscription was a plain one"), Plain->TimesTold(TAG_CatchUpFixture_Alpha), 1);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep, EFactBroadcastMode::Suppress);
	Fixture.Watch(TAG_CatchUpFixture_Bravo);
	TestEqual(TEXT("times told about a fact added with Suppress"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Deep), 1);

	TMap<FGameplayTag, int32> Saved = Fixture.WorldState->GetAllFacts();
	Saved.Add(TAG_CatchUpFixture_Unrelated, 1);
	TStrongObjectPtr<UFactCatchUpTestListener> Loaded(NewObject<UFactCatchUpTestListener>());
	Fixture.Watch(TAG_CatchUpFixture_Unrelated, Loaded.Get());
	Fixture.WorldState->RestoreFacts(Saved);
	Fixture.Watch(TAG_CatchUpFixture_Unrelated, Loaded.Get());
	TestEqual(TEXT("times told about a fact that came from a save"), Loaded->TimesTold(TAG_CatchUpFixture_Unrelated), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// A handler may change the store while it is being caught up. A fact it adds under the tag it is
// subscribing to must reach it, and a fact it removes must not be reported as true afterward.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_ChangesDuringCatchUpAreHeard,
	"SimpleCore.WorldState.CatchUp.ChangesDuringCatchUpAreHeard", CatchUpTestFlags)
bool FWorldStateCatchUp_ChangesDuringCatchUpAreHeard::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	Fixture.Listener->OnTold = [&Fixture](const FGameplayTag FactTag)
	{
		if (FactTag != TAG_CatchUpFixture_Alpha) return;   // told first: facts are replayed in name order
		Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Bravo);
		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
	};
	Fixture.Watch(TAG_CatchUpFixture_Root);

	TestEqual(TEXT("times told about the fact that was there throughout"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Alpha), 1);
	TestEqual(TEXT("times told about the fact added meanwhile"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Deep), 1);
	TestEqual(TEXT("times told about the fact removed meanwhile"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Bravo), 0);
	TestEqual(TEXT("deliveries marked as catch-up"), Fixture.Listener->CatchUps, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// The Observer component, whose entries all share one handler. Registering again is how an owner asks to be
// told afresh, so its own earlier subscriptions must not count against it.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_ObserverEntriesCatchUpOnce,
	"SimpleCore.WorldState.CatchUp.ObserverEntriesCatchUpOnce", CatchUpTestFlags)
bool FWorldStateCatchUp_ObserverEntriesCatchUpOnce::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);

	AActor* Owner = Fixture.GameInstance->GetWorld()->SpawnActor<AActor>();
	if (!TestNotNull(TEXT("the owning actor"), Owner)) return false;
	USimpleCoreObserverComponent* Observer = NewObject<USimpleCoreObserverComponent>(Owner);
	Observer->RegisterComponent();
	Observer->OnFactAdded.AddDynamic(Fixture.Listener.Get(), &UFactCatchUpTestListener::HandleObservedFact);
	Observer->AddObservedFact(TAG_CatchUpFixture_Root, FObservedFactSettings());
	Observer->AddObservedFact(TAG_CatchUpFixture_Bravo, FObservedFactSettings());
	Owner->DispatchBeginPlay();   // finds the bus; registration itself waits a tick that never comes here
	TestEqual(TEXT("times told before registering"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Deep), 0);

	Observer->RegisterFactObserver();
	TestEqual(TEXT("times told after registering"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Deep), 1);

	Observer->RegisterFactObserver();
	TestEqual(TEXT("times told after registering again"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Deep), 2);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("times told about a fact added live"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Alpha), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// "Tell me once, then stop." A handler may drop the very subscription it is being caught up through, and that
// is the end of it: nothing more from the catch-up, and nothing live.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_UnsubscribingEndsTheCatchUp,
	"SimpleCore.WorldState.CatchUp.UnsubscribingEndsTheCatchUp", CatchUpTestFlags)
bool FWorldStateCatchUp_UnsubscribingEndsTheCatchUp::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	Fixture.Listener->OnTold = [&Fixture](const FGameplayTag)
	{
		Fixture.Signals->UnsubscribeFromChannel(TAG_CatchUpFixture_Root, Fixture.Listener.Get());
	};
	Fixture.Watch(TAG_CatchUpFixture_Root);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
	TestEqual(TEXT("facts told"), Fixture.Listener->Told.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_ObserverEntryRemovesItself,
	"SimpleCore.WorldState.CatchUp.ObserverEntryRemovesItself", CatchUpTestFlags)
bool FWorldStateCatchUp_ObserverEntryRemovesItself::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	USimpleCoreObserverComponent* Observer = Fixture.MakeObserver();
	Observer->AddObservedFact(TAG_CatchUpFixture_Root, FObservedFactSettings());
	Fixture.Listener->OnTold = [Observer](const FGameplayTag) { Observer->RemoveObservedFact(TAG_CatchUpFixture_Root); };
	Observer->RegisterFactObserver();
	TestEqual(TEXT("facts told by the catch-up"), Fixture.Listener->Told.Num(), 1);

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
	Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("facts told once a new one was added"), Fixture.Listener->Told.Num(), 1);
	TestEqual(TEXT("removals told"), Fixture.Listener->ToldRemoved.Num(), 0);
	return true;
}

// -------------------------------------------------------------------------------------------------
// Registration takes the entries one at a time, and catching up on one can call a handler that edits the list.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_ObserverListChangesDuringCatchUp,
	"SimpleCore.WorldState.CatchUp.ObserverListChangesDuringCatchUp", CatchUpTestFlags)
bool FWorldStateCatchUp_ObserverListChangesDuringCatchUp::RunTest(const FString& Parameters)
{
	{
		FLiveCatchUpFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Unrelated);
		USimpleCoreObserverComponent* Observer = Fixture.MakeObserver();
		Observer->AddObservedFact(TAG_CatchUpFixture_Alpha, FObservedFactSettings());
		Observer->AddObservedFact(TAG_CatchUpFixture_Unrelated, FObservedFactSettings());
		Fixture.Listener->OnTold = [Observer](const FGameplayTag) { Observer->RemoveObservedFact(TAG_CatchUpFixture_Unrelated); };
		Observer->RegisterFactObserver();
		TestEqual(TEXT("a later entry, removed: times told"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Unrelated), 0);
	}
	{
		FLiveCatchUpFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Unrelated);
		USimpleCoreObserverComponent* Observer = Fixture.MakeObserver();
		Observer->AddObservedFact(TAG_CatchUpFixture_Alpha, FObservedFactSettings());
		Observer->AddObservedFact(TAG_CatchUpFixture_Unrelated, FObservedFactSettings());
		Fixture.Listener->OnTold = [Observer](const FGameplayTag FactTag)
		{
			if (FactTag == TAG_CatchUpFixture_Alpha) { Observer->AddObservedFact(TAG_CatchUpFixture_Unrelated, FObservedFactSettings()); }
		};
		Observer->RegisterFactObserver();
		TestEqual(TEXT("a later entry, added again: times told"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Unrelated), 1);
	}
	{
		FLiveCatchUpFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		USimpleCoreObserverComponent* Observer = Fixture.MakeObserver();
		Observer->AddObservedFact(TAG_CatchUpFixture_Root, FObservedFactSettings());
		Fixture.Listener->OnTold = [Observer](const FGameplayTag)
		{
			FObservedFactSettings ExactOnly;
			ExactOnly.Routing = ESignalRoutingMode::ExactMatch;
			Observer->AddObservedFact(TAG_CatchUpFixture_Root, ExactOnly);
		};
		Observer->RegisterFactObserver();
		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep);
		TestEqual(TEXT("its own entry, narrowed to the exact tag: times told about a fact below it"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Deep), 0);
	}
	{
		FLiveCatchUpFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		USimpleCoreObserverComponent* Observer = Fixture.MakeObserver();
		Observer->AddObservedFact(TAG_CatchUpFixture_Alpha, FObservedFactSettings());
		Fixture.Listener->OnTold = [&Fixture](const FGameplayTag) { Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha); };
		Observer->RegisterFactObserver();
		TestEqual(TEXT("the fact itself, removed: times told it was removed"), Fixture.Listener->ToldRemoved.Num(), 1);
	}
	{
		FLiveCatchUpFixture Fixture;
		if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Unrelated);
		USimpleCoreObserverComponent* Observer = Fixture.MakeObserver();
		Observer->AddObservedFact(TAG_CatchUpFixture_Alpha, FObservedFactSettings());
		Observer->AddObservedFact(TAG_CatchUpFixture_Unrelated, FObservedFactSettings());
		Observer->GetOwner()->PostInitializeComponents();   // this world never does it, and without it the actor's end of play is skipped
		Fixture.Listener->OnTold = [Observer](const FGameplayTag) { Observer->GetOwner()->RouteEndPlay(EEndPlayReason::RemovedFromWorld); };
		Observer->RegisterFactObserver();
		Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Alpha);
		TestEqual(TEXT("the component, ended: facts told"), Fixture.Listener->Told.Num(), 1);
		TestEqual(TEXT("the component, ended: removals told"), Fixture.Listener->ToldRemoved.Num(), 0);
	}
	return true;
}

// -------------------------------------------------------------------------------------------------
// A fact is already stored while its event goes out, so a subscription made in the middle finds it by
// catching up. The event may still be on its way to that tag, and must not tell the handler again.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_SubscribingWhileAFactGoesOut,
	"SimpleCore.WorldState.CatchUp.SubscribingWhileAFactGoesOut", CatchUpTestFlags)
bool FWorldStateCatchUp_SubscribingWhileAFactGoesOut::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	TStrongObjectPtr<UFactCatchUpTestListener> Newcomer(NewObject<UFactCatchUpTestListener>());
	Fixture.Listener->OnTold = [&Fixture, &Newcomer](const FGameplayTag) { Fixture.Watch(TAG_CatchUpFixture_Root, Newcomer.Get()); };
	Fixture.Watch(TAG_CatchUpFixture_Alpha);
	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
	TestEqual(TEXT("times told"), Newcomer->TimesTold(TAG_CatchUpFixture_Alpha), 1);
	TestEqual(TEXT("times told by catching up"), Newcomer->CatchUps, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// Loading replaces every fact, so an event still waiting to go out is dropped. Its fact may be in the save as
// well, and then nobody has been told about it. Subscribing again has to.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateCatchUp_LoadingDuringAChangeStillCatchesUp,
	"SimpleCore.WorldState.CatchUp.LoadingDuringAChangeStillCatchesUp", CatchUpTestFlags)
bool FWorldStateCatchUp_LoadingDuringAChangeStillCatchesUp::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.Watch(TAG_CatchUpFixture_Root);
	{
		const FScopedFactChanges Together(Fixture.WorldState);
		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		const TMap<FGameplayTag, int32> Saved = Fixture.WorldState->GetAllFacts();
		Fixture.WorldState->RestoreFacts(Saved);
	}
	TestEqual(TEXT("times told by the load"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Alpha), 0);
	Fixture.Watch(TAG_CatchUpFixture_Root);
	TestEqual(TEXT("times told after subscribing again"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Alpha), 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// Several changes made as one. Inside an FScopedFactChanges the facts change at once and nobody is told; when
// the outermost one ends, the events go out in the order the changes were made.
// -------------------------------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateChanges_ScopePublishesWhenItEnds,
	"SimpleCore.WorldState.Changes.ScopePublishesWhenItEnds", CatchUpTestFlags)
bool FWorldStateChanges_ScopePublishesWhenItEnds::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Unrelated);
	Fixture.Watch(TAG_CatchUpFixture_Root);
	bool bOldFactStillThere = false;
	Fixture.Listener->OnTold = [&Fixture, &bOldFactStillThere](const FGameplayTag FactTag)
	{
		bOldFactStillThere |= Fixture.WorldState->HasFact(TAG_CatchUpFixture_Unrelated);
		if (FactTag == TAG_CatchUpFixture_Bravo) { Fixture.WorldState->AddFact(TAG_CatchUpFixture_Deep); }
	};
	int32 Refreshes = 0;
	const FDelegateHandle Refresh = Fixture.WorldState->OnAnyFactChanged.AddLambda([&Refreshes]() { ++Refreshes; });
	{
		const FScopedFactChanges Outer(Fixture.WorldState);
		{
			const FScopedFactChanges Inner(Fixture.WorldState);
			Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
			Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		}
		TestEqual(TEXT("facts told when the inner scope ends"), Fixture.Listener->Told.Num(), 0);
		TestTrue(TEXT("the store has the new fact already"), Fixture.WorldState->HasFact(TAG_CatchUpFixture_Alpha));
		Fixture.WorldState->RemoveFact(TAG_CatchUpFixture_Unrelated);
		TestEqual(TEXT("refreshes inside the scope"), Refreshes, 0);
	}
	Fixture.WorldState->OnAnyFactChanged.Remove(Refresh);

	// Deep was added by the handler that was told about Bravo, so it is the last change made.
	const TArray<FGameplayTag> InOrder = { TAG_CatchUpFixture_Bravo, TAG_CatchUpFixture_Alpha, TAG_CatchUpFixture_Deep };
	TestTrue(TEXT("facts told in the order they were added"), Fixture.Listener->Told == InOrder);
	TestFalse(TEXT("a handler found the old fact still there"), bOldFactStillThere);
	TestEqual(TEXT("refreshes"), Refreshes, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateChanges_SubscribingInsideAScope,
	"SimpleCore.WorldState.Changes.SubscribingInsideAScope", CatchUpTestFlags)
bool FWorldStateChanges_SubscribingInsideAScope::RunTest(const FString& Parameters)
{
	FLiveCatchUpFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;

	Fixture.WorldState->AddFact(TAG_CatchUpFixture_Bravo);
	{
		const FScopedFactChanges Together(Fixture.WorldState);
		Fixture.WorldState->AddFact(TAG_CatchUpFixture_Alpha);
		Fixture.Watch(TAG_CatchUpFixture_Root);
		TestEqual(TEXT("times told about the older fact by the subscribe call"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Bravo), 1);
		TestEqual(TEXT("times told about the new one before the scope ends"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Alpha), 0);
	}
	TestEqual(TEXT("times told about the new one"), Fixture.Listener->TimesTold(TAG_CatchUpFixture_Alpha), 1);
	TestEqual(TEXT("deliveries marked as catch-up"), Fixture.Listener->CatchUps, 1);
	return true;
}

// -------------------------------------------------------------------------------------------------
// Readiness holds. A store filled from elsewhere after BeginPlay (a network client's facts, an async
// load) holds itself not ready, and registration that catches up waits for the last hold to go. These
// check the waiting itself; the components that use it are checked in PIE.
// -------------------------------------------------------------------------------------------------
namespace
{
	/** A bare game instance and world state, as in FCatchUpFixture, without the fixture tags these tests don't use. */
	struct FReadinessFixture
	{
		UGameInstance* GameInstance = nullptr;
		UWorldStateSubsystem* WorldState = nullptr;

		FReadinessFixture()
		{
			GameInstance = NewObject<UGameInstance>(GetTransientPackage(), UGameInstance::StaticClass());
			WorldState = NewObject<UWorldStateSubsystem>(GameInstance);
		}

		bool IsValid() const { return GameInstance != nullptr && WorldState != nullptr; }
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateReadiness_NoHoldRunsAtOnce,
	"SimpleCore.WorldState.ReadinessHold.NoHoldRunsAtOnce", CatchUpTestFlags)
bool FWorldStateReadiness_NoHoldRunsAtOnce::RunTest(const FString& Parameters)
{
	FReadinessFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	TestTrue(TEXT("a store with no holds reports ready"), Fixture.WorldState->IsStateReady());

	int32 Runs = 0;
	const FDelegateHandle Handle = Fixture.WorldState->CallWhenStateReady(Fixture.GameInstance, [&Runs]() { ++Runs; });
	TestEqual(TEXT("runs of the callback, counted as the call returns"), Runs, 1);
	TestFalse(TEXT("the handle returned for a callback that already ran is valid"), Handle.IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateReadiness_WaitsForLastRelease,
	"SimpleCore.WorldState.ReadinessHold.WaitsForLastRelease", CatchUpTestFlags)
bool FWorldStateReadiness_WaitsForLastRelease::RunTest(const FString& Parameters)
{
	FReadinessFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	const FName HoldA(TEXT("ReadinessTestHoldA"));
	const FName HoldB(TEXT("ReadinessTestHoldB"));
	Fixture.WorldState->AddReadinessHold(HoldA);
	Fixture.WorldState->AddReadinessHold(HoldA);   // the same name again is still one hold, released once
	Fixture.WorldState->AddReadinessHold(HoldB);
	TestFalse(TEXT("the store reports ready while two holds are in place"), Fixture.WorldState->IsStateReady());

	int32 Runs = 0;
	const FDelegateHandle Handle = Fixture.WorldState->CallWhenStateReady(Fixture.GameInstance, [&Runs]() { ++Runs; });
	TestTrue(TEXT("the handle returned for a waiting callback is valid"), Handle.IsValid());
	TestEqual(TEXT("runs while both holds are in place"), Runs, 0);

	Fixture.WorldState->ReleaseReadinessHold(HoldA);
	TestEqual(TEXT("runs after the first of two holds is released"), Runs, 0);

	Fixture.WorldState->ReleaseReadinessHold(HoldB);
	TestTrue(TEXT("the store reports ready once the last hold is released"), Fixture.WorldState->IsStateReady());
	TestEqual(TEXT("runs after the last hold is released"), Runs, 1);

	Fixture.WorldState->ReleaseReadinessHold(HoldA);
	TestEqual(TEXT("runs after releasing a hold that is no longer held"), Runs, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateReadiness_CancelledNeverRuns,
	"SimpleCore.WorldState.ReadinessHold.CancelledNeverRuns", CatchUpTestFlags)
bool FWorldStateReadiness_CancelledNeverRuns::RunTest(const FString& Parameters)
{
	FReadinessFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	const FName Hold(TEXT("ReadinessTestHold"));
	Fixture.WorldState->AddReadinessHold(Hold);

	int32 CancelledRuns = 0;
	int32 KeptRuns = 0;
	const FDelegateHandle Cancelled = Fixture.WorldState->CallWhenStateReady(Fixture.GameInstance, [&CancelledRuns]() { ++CancelledRuns; });
	Fixture.WorldState->CallWhenStateReady(Fixture.GameInstance, [&KeptRuns]() { ++KeptRuns; });
	Fixture.WorldState->CancelWhenStateReady(Cancelled);
	Fixture.WorldState->ReleaseReadinessHold(Hold);

	TestEqual(TEXT("runs of the cancelled callback"), CancelledRuns, 0);
	TestEqual(TEXT("runs of the callback left waiting"), KeptRuns, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FWorldStateReadiness_GoneOwnerIsSkipped,
	"SimpleCore.WorldState.ReadinessHold.GoneOwnerIsSkipped", CatchUpTestFlags)
bool FWorldStateReadiness_GoneOwnerIsSkipped::RunTest(const FString& Parameters)
{
	FReadinessFixture Fixture;
	if (!TestTrue(TEXT("Fixture builds"), Fixture.IsValid())) return false;
	FGCObjectScopeGuard InstanceGuard(Fixture.GameInstance);
	FGCObjectScopeGuard WorldStateGuard(Fixture.WorldState);

	const FName Hold(TEXT("ReadinessTestHold"));
	Fixture.WorldState->AddReadinessHold(Hold);

	// An owner nothing references, collected for real while its callback waits - the shape of an actor destroyed on a client
	// before its facts arrive.
	UGameInstance* Owner = NewObject<UGameInstance>(GetTransientPackage(), UGameInstance::StaticClass());
	const TWeakObjectPtr<UGameInstance> WeakOwner(Owner);
	int32 Runs = 0;
	Fixture.WorldState->CallWhenStateReady(Owner, [&Runs]() { ++Runs; });
	Owner = nullptr;
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	if (!TestFalse(TEXT("the unreferenced owner survived garbage collection"), WeakOwner.IsValid())) return false;

	Fixture.WorldState->ReleaseReadinessHold(Hold);
	TestEqual(TEXT("runs of a callback whose owner was collected"), Runs, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS

